module;

#include "ImguiGmf.h"

module RendererVK;

import RendererVK.fwd;

import Core;
import Core.fwd;
import Core.glm;
import Core.Window;
import Core.Frustum;
import Core.imgui;
import Core.Camera;
import Settings;
import Settings.Tweaks;
import Core.Time;
import Core.Log;

import File;

import :RenderNode;
import :VK;
import :GpuProfiler;
import :Allocator;
import :StagingManager;
import :TextureManager;
import :TextureStreamer;
import :MeshStreamer;
import :MeshDataManager;
import :glslang;
import :Layout;
import :ObjectContainer;
import :LightingUtils;

OC_FWD_ATTACH_BEGIN

// Renderer: THE SCENE THE OUTSIDE OWNS - everything it hands the renderer and takes back, in two halves.
//
// RESIDENCY (loaded and unloaded): object containers, render nodes and their transforms, the
// mesh/material/instance-offset tables, skinned bundles and skinning palettes, the capacity growths
// they trigger, and the bindless texture descriptor upkeep.
//
// SUBMISSION (pushed every frame, mostly from JOBS - see the bottom of this file): lights, fog volumes
// and decals as lock-free bump claims, plus the persistent particle / force emitter and point-query
// slot registries, which take the spawn mutex instead. Each is a thin delegate into the object that
// owns the state; the contracts live there.
//
// Nothing here records; see RendererRecord.cpp.

// ---- The push ----
// Renderer::renderNode pushes one node: its own claim and copy. RenderBatch gathers a job's pushes and flushes them as one claim, one copy and one
// count add per distinct mesh. Both share the per-node half (writeNodePush).

bool RendererState::canPushNode(const RenderNode& node, uint32 numInstances) const
{
    if (node.m_transformIdx >= m_instances.getMaxRenderNodes())
        return false; // spawned past the node buffers this frame: skipped until the capacity grows at the next beginFrame
    if (node.m_lodStateBase != UINT32_MAX && node.m_lodStateBase + numInstances > m_meshLods.getStateCapacity())
        return false; // the same for its LOD state range (MeshLodRegistry::growStateToPendingDemand)
    return true;
}

void RendererState::writeNodePush(const RenderNode& node, uint32 passMask, const Sphere* worldBounds, InstanceStream::FrameSlot& slot)
{
    noteInstanceUse(node, passMask, worldBounds);
    if (node.m_skinnedBundleHandle != UINT32_MAX)
        m_skinned.notePush(node.m_skinnedBundleHandle, m_frameCounter); // present() skins only the pushed bundles

    // Sparse transform upload: copy only when this slot has not seen the node's latest transform.
    const uint32 frameIdx = m_swapChain.getCurrentFrameIndex();
    const uint8 generation = m_instances.getBufferGeneration();
    if ((node.m_transformUploadState >> RendererVKLayout::NUM_FRAMES_IN_FLIGHT) != generation)
        node.m_transformUploadState = uint8((generation << RendererVKLayout::NUM_FRAMES_IN_FLIGHT) | RenderNode::ALL_FRAMES_DIRTY);
    const uint8 frameBit = uint8(1u << frameIdx);
    if (node.m_transformUploadState & frameBit)
    {
        memcpy(&slot.mappedTransforms[node.m_transformIdx], &m_instances.getTransform(node.m_transformIdx), sizeof(Transform));
        node.m_transformUploadState &= uint8(~frameBit);
    }
    if (node.m_lodStateBase == UINT32_MAX)
        slot.mappedNodeStates[node.m_transformIdx].passMask = InstanceStream::stampedPassMask(passMask, m_uboFrameIndex); // the push frame: see InstanceStream
}

void Renderer::renderNode(const RenderNode& node, uint32 passMask)
{
    const uint32 numInstances = (uint32)node.m_meshInstances.size();
    if (numInstances == 0 || passMask == 0)
        return; // destroyed (freeRenderNode clears the instances), empty, or masked out by its owner
    passMask |= node.m_pushFlags; // after the test: a flag alone never pushes
    if (!canPushNode(node, numInstances))
        return;
    const uint32 startIdx = m_instances.claimInstances(numInstances);
    if (startIdx == UINT32_MAX)
        return; // did not fit this frame: the node is dropped and the capacity grows at the next beginFrame

    InstanceStream::FrameSlot& slot = m_instances.slot(m_swapChain.getCurrentFrameIndex());
    writeNodePush(node, passMask, nullptr, slot);
    memcpy(slot.mappedMeshInstances.data() + startIdx, node.m_meshInstances.data(), numInstances * sizeof(node.m_meshInstances[0]));
    // The cull's hysteresis-state addressing for this node (stateSlot = instanceIdx + bias), in one write with the mask.
    if (node.m_lodStateBase != UINT32_MAX)
        slot.mappedNodeStates[node.m_transformIdx] = { InstanceStream::stampedPassMask(passMask, m_uboFrameIndex), (int32)node.m_lodStateBase - (int32)startIdx };

    // One count add per run of one mesh (a node's instances of one mesh are usually neighbours).
    uint16 runMesh = node.m_meshInstances[0].meshIdx;
    uint32 runLength = 0;
    for (const RendererVKLayout::InMeshInstance& instance : node.m_meshInstances)
    {
        if (instance.meshIdx != runMesh)
        {
            m_instances.noteMeshInstances(runMesh, runLength);
            runMesh = instance.meshIdx;
            runLength = 0;
        }
        ++runLength;
    }
    m_instances.noteMeshInstances(runMesh, runLength);
}

void RendererState::batchPush(RenderBatch& batch, const RenderNode& node, uint32 passMask, const Sphere* worldBounds)
{
    const uint32 numInstances = (uint32)node.m_meshInstances.size();
    if (numInstances == 0 || passMask == 0)
        return; // see renderNode
    passMask |= node.m_pushFlags;
    if (numInstances > RenderBatch::MAX_INSTANCES)
    {
        self().renderNode(node, passMask);
        return;
    }
    if (!canPushNode(node, numInstances))
        return;
    const bool hasLodChain = node.m_lodStateBase != UINT32_MAX;
    if (batch.m_numInstances + numInstances > RenderBatch::MAX_INSTANCES || (hasLodChain && batch.m_numLodNodes == RenderBatch::MAX_LOD_NODES))
        flushBatch(batch);

    writeNodePush(node, passMask, worldBounds, m_instances.slot(m_swapChain.getCurrentFrameIndex()));
    if (hasLodChain)
        batch.m_lodNodes[batch.m_numLodNodes++] = { node.m_transformIdx, InstanceStream::stampedPassMask(passMask, m_uboFrameIndex), node.m_lodStateBase,
            batch.m_numInstances };
    memcpy(batch.m_instances.data() + batch.m_numInstances, node.m_meshInstances.data(), numInstances * sizeof(node.m_meshInstances[0]));
    batch.m_numInstances += numInstances;

    for (const RendererVKLayout::InMeshInstance& instance : node.m_meshInstances)
    {
        const uint16 key = uint16(instance.meshIdx + 1); // meshIdx < USHRT_MAX (addMeshInfos)
        uint32 entry = (uint32(instance.meshIdx) * 2654435761u) >> (32 - 6);
        static_assert(RenderBatch::MESH_SLOTS == 1u << 6);
        bool counted = false;
        for (uint32 probe = 0; probe < RenderBatch::MESH_PROBES; ++probe, entry = (entry + 1) & (RenderBatch::MESH_SLOTS - 1))
        {
            if (batch.m_meshKeys[entry] == key)
            {
                ++batch.m_meshCounts[entry];
                counted = true;
                break;
            }
            if (batch.m_meshKeys[entry] == 0)
            {
                batch.m_meshKeys[entry] = key;
                batch.m_meshCounts[entry] = 1;
                counted = true;
                break;
            }
        }
        if (!counted)
            m_instances.noteMeshInstances(instance.meshIdx, 1); // a crowded table: straight in (if the flush's claim fails, a bucket is one too big)
    }
}

void RendererState::flushBatch(RenderBatch& batch)
{
    if (batch.m_numInstances == 0)
        return;
    const uint32 startIdx = m_instances.claimInstances(batch.m_numInstances);
    if (startIdx != UINT32_MAX)
    {
        InstanceStream::FrameSlot& slot = m_instances.slot(m_swapChain.getCurrentFrameIndex());
        memcpy(slot.mappedMeshInstances.data() + startIdx, batch.m_instances.data(), batch.m_numInstances * sizeof(batch.m_instances[0]));
        for (uint32 i = 0; i < batch.m_numLodNodes; ++i)
        {
            const RenderBatch::LodNode& lodNode = batch.m_lodNodes[i];
            slot.mappedNodeStates[lodNode.transformIdx] = { lodNode.stampedPassMask, (int32)lodNode.lodStateBase - (int32)(startIdx + lodNode.firstInstance) };
        }
        for (uint32 i = 0; i < RenderBatch::MESH_SLOTS; ++i)
            if (batch.m_meshKeys[i] != 0)
                m_instances.noteMeshInstances(uint16(batch.m_meshKeys[i] - 1), batch.m_meshCounts[i]);
    }
    // else: did not fit this frame - the nodes are dropped and the capacity grows at the next beginFrame. A dropped node without a LOD chain has its
    // pass mask stamped already: harmless, it has no instances to cull.
    batch.m_numInstances = 0;
    batch.m_numLodNodes = 0;
    batch.m_meshKeys.fill(0);
}

void RenderBatch::push(const RenderNode& node, uint32 passMask)
{
    static_cast<RendererState&>(m_renderer).batchPush(*this, node, passMask, nullptr);
}

void RenderBatch::push(const RenderNode& node, uint32 passMask, const Sphere& worldBounds)
{
    static_cast<RendererState&>(m_renderer).batchPush(*this, node, passMask, &worldBounds);
}

void RenderBatch::flush()
{
    static_cast<RendererState&>(m_renderer).flushBatch(*this);
}

void RendererState::noteInstanceUse(const RenderNode& node, uint32 passMask, const Sphere* worldBounds)
{
    const bool streamTextures = Globals::textureStreamer.isStreamingEnabled();
    float log2P = 0.0f;
    if (streamTextures)
    {
        const Sphere bounds = worldBounds ? *worldBounds : node.getWorldBounds();
        const float dist = oc::max(0.01f, glm::length(bounds.pos - m_cameraPos) - bounds.radius);
        const float projPixels = bounds.radius * m_mipPixelScale / dist;
        log2P = std::log2(oc::max(1.0f, projPixels));
        if (!(passMask & RendererVKLayout::PASS_MAIN))
            log2P -= 2.0f; // off-screen (shadow/GI-only) nodes tolerate two mips coarser
    }

    const bool hasLodChain = node.m_lodStateBase != UINT32_MAX; // allocated at spawn only when the node has a LOD chain
    const oc::span<const RendererVKLayout::MaterialInfo> materials =
        m_materials.getBuffer().getBackingStoreAs<RendererVKLayout::MaterialInfo>();
    uint32 lastMaterialIdx = UINT32_MAX;
    for (const RendererVKLayout::InMeshInstance& instance : node.m_meshInstances)
    {
        Globals::meshStreamer.noteUse(instance.meshIdx);

        // The GPU cull picks each instance's level, so every level of a referenced chain must stay warm in
        // the mesh streamer. Only AUTHORED chains (no error data) need this: their levels are independent
        // mesh sets, and a cold one would draw nothing while it re-streams. Generated chains share LOD0's
        // set, which the noteUse above already touched. Stamped once per group per frame;
        // races on the stamp are benign: both threads write the same frame value, worst case double-noting.
        const uint32 groupIdx = hasLodChain ? m_meshLods.getGroupIdxForMesh(instance.meshIdx) : UINT32_MAX; // the instance references the chain's LOD0 mesh
        if (groupIdx != UINT32_MAX)
        {
            MeshLodGroup& group = m_meshLods.getGroup(groupIdx);
            if (group.errors[1] == 0.0f && oc::atomic_ref<uint32>(group.lastUseFrame).load(oc::memory_order_relaxed) != m_frameCounter)
            {
                oc::atomic_ref<uint32>(group.lastUseFrame).store(m_frameCounter, oc::memory_order_relaxed);
                for (uint8 k = 1; k < group.numLods; ++k)
                    Globals::meshStreamer.noteUse(group.meshIdx[k]);
            }
        }

        if (streamTextures && instance.materialIdx != lastMaterialIdx) // the same material again notes the same textures at the same size
        {
            lastMaterialIdx = instance.materialIdx;
            const RendererVKLayout::MaterialInfo& material = materials[instance.materialIdx];
            Globals::textureStreamer.noteUse(material.diffuseTexIdx, log2P);
            Globals::textureStreamer.noteUse(material.normalTexIdx, log2P);
            Globals::textureStreamer.noteUse(material.metalRoughnessTexIdx, log2P);
        }
    }
}

uint16 RendererState::getOrCreateSolidColorMaterial(const glm::vec3& color, float emissive)
{
    const glm::vec3 c = glm::clamp(color, 0.0f, 1.0f);
    // The emissive strength is part of the key, in sixteenths (0 = a plain colour): 8 bits over the 24 of the colour.
    const uint32 strength = (uint32)glm::clamp(emissive * 16.0f + 0.5f, 0.0f, 255.0f);
    const uint32 key = uint32(c.x * 255.0f + 0.5f) | (uint32(c.y * 255.0f + 0.5f) << 8)
        | (uint32(c.z * 255.0f + 0.5f) << 16) | (strength << 24);
    // Lock-free hit (every spawn of a tinted entity after the colour's first): linear probe until an empty entry.
    const uint32 home = (key * 2654435761u) >> 22; // 10 bits: SOLID_COLOR_TABLE_SIZE
    static_assert(SOLID_COLOR_TABLE_SIZE == 1024);
    for (uint32 i = 0; i < SOLID_COLOR_TABLE_SIZE; ++i)
    {
        const uint64 entry = m_solidColorTable[(home + i) & (SOLID_COLOR_TABLE_SIZE - 1)].load(oc::memory_order_acquire);
        if (entry == 0)
            break;
        if ((entry >> 16) == (uint64)key + 1)
            return (uint16)entry;
    }

    // A new colour: its OWN mutex, not m_spawnMutex - the texture upload below (TextureManager + staging) must
    // not stall the spawn paths that need the spawn mutex. addMaterialInfos takes that one briefly inside
    // (order: m_solidColorMutex -> m_spawnMutex; no spawn-mutex holder calls this).
    const std::lock_guard lock(m_solidColorMutex);
    if (const auto it = m_solidColorMaterials.find(key); it != m_solidColorMaterials.end())
        return it->second;

    struct SolidColorTexture final : public ITextureData
    {
        Pixel pixel{};
        const char* getFileName() const override { return "solid_color"; }
        const Pixel* getPixels() const override { return &pixel; }
        uint32 getWidth() const override { return 1; }
        uint32 getHeight() const override { return 1; }
        const char* getFormatInfo() const override { return "rgba8888"; }
    };
    SolidColorTexture texture;
    texture.pixel = { uint8(key & 0xFF), uint8((key >> 8) & 0xFF), uint8((key >> 16) & 0xFF), 0xFF };
    const uint16 texIdx = Globals::textureManager.upload(texture, false, true);

    // A PLAIN tint has no MATERIAL_FLAG_NO_RAYTRACING: the flag also drops the instance from the sun shadow caster
    // cull, and every tinted game entity (units, structures, the player) went shadowless. Tints cast shadows and sit
    // in the TLAS like any lit material.
    // An EMISSIVE one (the unlit shader reads the strength from `opacity`, EAlphaMode::Emissive) is OUT OF RAY TRACING, as
    // its container is (gemsGlow / eyes: ExcludeFromRayTracing, which this tint replaces): a glowing piece is a look, not
    // geometry. A light at its centre (the cannon shell's) otherwise had every shadow ray toward it hit the piece itself.
    // ONE initializer, every field decided in it: written as `material.flags |= NO_RAYTRACING` inside an `if` after the
    // plain fields, the flag never reached the table in the RelWithDebInfo build (the alpha mode and the strength set in
    // the same `if` did) - unless something read `material.flags` before the add.
    const bool glows = strength > 0;
    const RendererVKLayout::MaterialInfo material{
        .flags = glows ? RendererVKLayout::MATERIAL_FLAG_NO_RAYTRACING : 0u,
        .opacity = glows ? (float)strength / 16.0f : 1.0f,
        .diffuseTexIdx = texIdx,
        .normalTexIdx = RendererVKLayout::FALLBACK_NORMAL_TEX_IDX,
        .metalRoughnessTexIdx = 0xFFFF, // lit shading's "no texture": metal 0, roughness 0.65
        .alphaMode = glows ? (uint16)RendererVKLayout::EAlphaMode::Emissive : (uint16)0,
    };
    const uint16 materialIdx = (uint16)addMaterialInfos({ material });
    m_solidColorMaterials.emplace(key, materialIdx);
    // Publish to the lock-free mirror (inserts only happen here, under the lock). A full mirror just leaves
    // the colour on the locked path.
    for (uint32 i = 0; i < SOLID_COLOR_TABLE_SIZE; ++i)
    {
        oc::atomic<uint64>& entry = m_solidColorTable[(home + i) & (SOLID_COLOR_TABLE_SIZE - 1)];
        if (entry.load(oc::memory_order_relaxed) == 0)
        {
            entry.store((((uint64)key + 1) << 16) | materialIdx, oc::memory_order_release);
            break;
        }
    }
    // No re-record: the texture upload queued the slot's bindless write for every consuming set
    // (TextureManager::upload -> TextureStreamer::queueDescriptorWrite), and the material row is a
    // shared-buffer upload. Capacity growth (textures or materials) invalidates on its own.
    return materialIdx;
}

uint16 RendererState::addMeshMaterial(RendererVKLayout::EPipelineIndex pipeline, bool rayTraced)
{
    // What ObjectContainer builds for a textureless procedural scene with a pipeline override.
    RendererVKLayout::MaterialInfo material{};
    material.flags = 0;
    material.opacity = 1.0f;
    material.diffuseTexIdx = RendererVKLayout::FALLBACK_DIFFUSE_TEX_IDX;
    material.normalTexIdx = RendererVKLayout::FALLBACK_NORMAL_TEX_IDX;
    material.metalRoughnessTexIdx = UINT16_MAX;
    material.alphaMode = (uint16)RendererVKLayout::EAlphaMode::Opaque;
    if (!rayTraced)
        material.flags |= RendererVKLayout::MATERIAL_FLAG_NO_RAYTRACING;
    if (pipeline == RendererVKLayout::EPipelineIndex::Ocean)
        material.flags |= RendererVKLayout::MATERIAL_FLAG_OCEAN;
    if (pipeline == RendererVKLayout::EPipelineIndex::TerrainLit)
        material.flags |= RendererVKLayout::MATERIAL_FLAG_TERRAIN;
    const vk::Format normalFormat = Globals::textureManager.getTexture(material.normalTexIdx).getFormat();
    if (normalFormat == vk::Format::eBc5UnormBlock || normalFormat == vk::Format::eBc5SnormBlock)
        material.flags |= RendererVKLayout::MATERIAL_FLAG_BC5_NORMAL;
    return (uint16)addMaterialInfos({ material });
}

namespace
{
    vk::Format toFormat(RenderMaterial::ETextureEncoding encoding, bool sRGB)
    {
        using ETextureEncoding = RenderMaterial::ETextureEncoding;
        switch (encoding)
        {
        case ETextureEncoding::BC1: return sRGB ? vk::Format::eBc1RgbaSrgbBlock : vk::Format::eBc1RgbaUnormBlock;
        case ETextureEncoding::BC3: return sRGB ? vk::Format::eBc3SrgbBlock : vk::Format::eBc3UnormBlock;
        case ETextureEncoding::BC5: return vk::Format::eBc5UnormBlock;
        case ETextureEncoding::BC4: return vk::Format::eBc4UnormBlock;
        case ETextureEncoding::R8:  return vk::Format::eR8Unorm;
        case ETextureEncoding::Rg8: return vk::Format::eR8G8Unorm;
        default:                  return sRGB ? vk::Format::eR8G8B8A8Srgb : vk::Format::eR8G8B8A8Unorm;
        }
    }
}

uint16 RendererState::addTextureMaterial(const RenderMaterial::TextureDesc& desc)
{
    assert(desc.albedoMips && "RenderMaterial::TextureDesc needs albedoMips");
    // "<debugName>/albedo" and "/normal": the VRAM view (MemoryPanel) splits a name on '/', so each material is a
    // folder of its textures - and a caller that names materials "<group>/<item>" gets one box per item.
    // A ONE-CHANNEL albedo (BC4 / R8) is a mask: its channel reads as alpha too, so the alpha readers (the shadow
    // casters, the ray queries) take it as any texture's. The voxel tier's opacity atlas reads its red as before.
    // A TWO-CHANNEL albedo (BC5 / Rg8) is a mask with a second value in its green (the shadow billboards' depth).
    using ETextureEncoding = RenderMaterial::ETextureEncoding;
    const bool mask = desc.albedoEncoding == ETextureEncoding::BC4 || desc.albedoEncoding == ETextureEncoding::R8
        || desc.albedoEncoding == ETextureEncoding::BC5 || desc.albedoEncoding == ETextureEncoding::Rg8;
    const uint16 texIdx = Globals::textureManager.uploadMips(desc.width, desc.height, toFormat(desc.albedoEncoding, true), *desc.albedoMips,
        oc::format("{}/albedo", desc.debugName).c_str(), mask);
    RendererVKLayout::MaterialInfo material{};
    material.flags = desc.extraFlags;
    material.diffuseTexIdx = texIdx;
    material.normalTexIdx = desc.normalMips
        ? Globals::textureManager.uploadMips(desc.normalWidth ? desc.normalWidth : desc.width, desc.normalHeight ? desc.normalHeight : desc.height,
            toFormat(desc.normalEncoding, false), *desc.normalMips, oc::format("{}/normal", desc.debugName).c_str())
        : RendererVKLayout::FALLBACK_NORMAL_TEX_IDX;
    material.metalRoughnessTexIdx = UINT16_MAX;
    if (desc.alphaCutoff > 0.0f)
    {
        material.alphaMode = (uint16)RendererVKLayout::EAlphaMode::Mask;
        material.opacity = desc.alphaCutoff; // the Mask discard compares against opacity
    }
    else
    {
        material.alphaMode = (uint16)RendererVKLayout::EAlphaMode::Opaque;
        material.opacity = 1.0f;
    }
    const vk::Format normalFormat = Globals::textureManager.getTexture(material.normalTexIdx).getFormat();
    if (normalFormat == vk::Format::eBc5UnormBlock || normalFormat == vk::Format::eBc5SnormBlock)
        material.flags |= RendererVKLayout::MATERIAL_FLAG_BC5_NORMAL;
    // No re-record, like getOrCreateSolidColorMaterial: the upload queued its bindless write.
    return (uint16)addMaterialInfos({ material });
}

uint16 RendererState::addTexture(uint32 width, uint32 height, const oc::vector<oc::span<uint8>>& mips, const char* debugName,
                                 RenderMaterial::ETextureEncoding encoding, bool sRGB)
{
    // No re-record: the upload queued its bindless write (as addTextureMaterial's).
    return Globals::textureManager.uploadMips(width, height, toFormat(encoding, sRGB), mips, debugName);
}

void RendererState::releaseTexture(uint16 texIdx)
{
    m_textures.queueFree(oc::span<const uint16>(&texIdx, 1));
}

void RendererState::destroyTextureMaterial(uint16 materialIdx)
{
    // Like removeObjectContainer: the image retires once no frame in flight can sample it, the slot recycles.
    const RendererVKLayout::MaterialInfo& material = m_materials.items()[materialIdx];
    m_textures.queueFree(oc::span<const uint16>(&material.diffuseTexIdx, 1));
    if (material.normalTexIdx != RendererVKLayout::FALLBACK_NORMAL_TEX_IDX)
        m_textures.queueFree(oc::span<const uint16>(&material.normalTexIdx, 1));
    const std::lock_guard lock(m_spawnMutex); // see freeMeshInfoRange
    m_materials.release(materialIdx, 1);
}

uint16 RendererState::addDerivedMaterial(uint16 source, uint32 extraFlags)
{
    RendererVKLayout::MaterialInfo material = m_materials.items()[source];
    material.flags |= extraFlags;
    return (uint16)addMaterialInfos({ material });
}

uint16 RendererState::getMaterialAlbedoTexture(uint16 materialIdx)
{
    return m_materials.items()[materialIdx].diffuseTexIdx;
}

void RendererState::releaseMaterial(uint16 materialIdx)
{
    const std::lock_guard lock(m_spawnMutex); // see freeMeshInfoRange
    m_materials.release(materialIdx, 1);
}

uint32 RendererState::getMaterialFlags(uint16 materialIdx)
{
    return m_materials.items()[materialIdx].flags;
}

void RendererState::setMaterialFlags(uint16 materialIdx, uint32 flags)
{
    m_materials.items()[materialIdx].flags = flags;
    m_materials.upload(materialIdx, 1);
}

RenderMesh Renderer::createMesh(const RenderMeshData& data, oc::string_view memTag, bool raytraced)
{
    const RenderMeshData* level = &data;
    return createMesh(oc::span<const RenderMeshData* const>(&level, 1), {}, memTag, raytraced);
}

// THE VRAM VIEW with the mesh pools split by memory tag (MeshDataManager::memTag): each pool's one buffer becomes "<pool>/<tag>" entries (the bucket-rounded
// bytes) + "<pool>/<free>" (the rest of the buffer), so the boxes add up to the allocation. The names live for the visit call (the Memory panel and
// --vram-dump copy them).
void Renderer::forEachGpuAllocation(GpuAllocationVisit visit, void* ctx) const
{
    struct Outer { GpuAllocationVisit visit; void* ctx; };
    Outer outer{ visit, ctx };
    Globals::gpuAllocator.forEachAllocation(+[](void* p, const GpuAllocationInfo& info)
    {
        const Outer& o = *static_cast<const Outer*>(p);
        int pool = -1;
        for (uint32 k = 0; info.name != nullptr && k < MeshDataManager::PoolCount; ++k)
            if (oc::string_view(info.name) == MeshDataManager::poolName((MeshDataManager::EPool)k))
                pool = (int)k;
        if (pool < 0)
        {
            o.visit(o.ctx, info);
            return;
        }
        struct Inner { const Outer* o; const GpuAllocationInfo* info; uint64 tagged; };
        Inner in{ &o, &info, 0 };
        Globals::meshDataManager.forEachMemTag((MeshDataManager::EPool)pool, +[](void* q, const char* tagName, uint64 bytes)
        {
            Inner& in = *static_cast<Inner*>(q);
            const oc::string name = oc::format("{}/{}", in.info->name, tagName);
            GpuAllocationInfo sub = *in.info;
            sub.name = name.c_str();
            sub.bytes = bytes;
            sub.bufferSize = bytes;
            in.o->visit(in.o->ctx, sub);
            in.tagged += bytes;
        }, &in);
        const oc::string freeName = oc::format("{}/<free>", info.name);
        GpuAllocationInfo freeInfo = info;
        freeInfo.name = freeName.c_str();
        freeInfo.bytes = info.bytes > in.tagged ? info.bytes - in.tagged : 0;
        freeInfo.bufferSize = freeInfo.bytes;
        o.visit(o.ctx, freeInfo);
    }, &outer);
}

RenderMesh Renderer::createMesh(oc::span<const RenderMeshData* const> levels, oc::span<const float> errors, oc::string_view memTag, bool raytraced)
{
    assert(levels.size() <= RendererVKLayout::MAX_MESH_LODS && (levels.size() <= 1 || errors.size() >= levels.size()));
    RenderMesh mesh;
    uint32 numLevels = 0; // up to the first empty level
    uint32 numVertices = 0, numIndices = 0;
    for (; numLevels < (uint32)levels.size() && !levels[numLevels]->vertices.empty() && !levels[numLevels]->indices.empty(); ++numLevels)
    {
        numVertices += (uint32)levels[numLevels]->vertices.size();
        numIndices += (uint32)levels[numLevels]->indices.size();
    }
    if (numLevels == 0)
        return mesh;

    // ONE vertex range and ONE index range for every level (each level's MeshInfo at its own offsets): a single level uploads straight from its data.
    oc::vector<RendererVKLayout::MeshVertex> packedVertices;
    oc::vector<RendererVKLayout::MeshIndex> packedIndices;
    if (numLevels > 1)
    {
        packedVertices.reserve(numVertices);
        packedIndices.reserve(numIndices);
        for (uint32 k = 0; k < numLevels; ++k)
        {
            packedVertices.insert(packedVertices.end(), levels[k]->vertices.begin(), levels[k]->vertices.end());
            packedIndices.insert(packedIndices.end(), levels[k]->indices.begin(), levels[k]->indices.end());
        }
    }
    const RenderMeshData& base = *levels[0];
    MeshDataManager& meshDataManager = Globals::meshDataManager;
    const uint16 tag = meshDataManager.memTag(memTag);
    mesh.m_numVertices = numVertices;
    mesh.m_numIndices = numIndices;
    mesh.m_firstVertex = (uint32)(meshDataManager.uploadVertexData(numLevels > 1 ? packedVertices.data() : base.vertices.data(),
        size_t(numVertices) * sizeof(RendererVKLayout::MeshVertex), tag) / sizeof(RendererVKLayout::MeshVertex));
    mesh.m_firstIndex = (uint32)(meshDataManager.uploadIndexData(numLevels > 1 ? packedIndices.data() : base.indices.data(),
        size_t(numIndices) * sizeof(RendererVKLayout::MeshIndex), tag) / sizeof(RendererVKLayout::MeshIndex));
    mesh.m_bounds = base.bounds;
    mesh.m_numLevels = (uint8)numLevels;

    oc::vector<RendererVKLayout::MeshInfo> infos(numLevels);
    uint32 vertexCounts[RendererVKLayout::MAX_MESH_LODS];
    uint32 firstVertex = mesh.m_firstVertex, firstIndex = mesh.m_firstIndex;
    for (uint32 k = 0; k < numLevels; ++k)
    {
        const RenderMeshData& level = *levels[k];
        RendererVKLayout::MeshInfo& info = infos[k];
        info.center = level.bounds.pos;
        info.radius = level.bounds.radius;
        info.indexCount = (uint32)level.indices.size();
        info.firstIndex = firstIndex;
        info.vertexOffset = (int32)firstVertex;
        info.prevVertexDelta = 0;
        vertexCounts[k] = (uint32)level.vertices.size();
        firstVertex += vertexCounts[k];
        firstIndex += info.indexCount;
    }
    mesh.m_meshIdx = (uint16)addMeshInfos(infos, oc::span<const uint32>(vertexCounts, numLevels), false, raytraced);

    if (numLevels >= 2)
    {
        MeshLodGroup group;
        group.numLods = (uint8)numLevels;
        for (uint32 k = 0; k < numLevels; ++k)
        {
            group.meshIdx[k] = (uint16)(mesh.m_meshIdx + k);
            group.errors[k] = k == 0 ? 0.0f : oc::max(errors[k], 1e-7f); // nonzero: selects by error, not projected size
        }
        group.center = base.bounds.pos;
        group.radius = base.bounds.radius;
        mesh.m_lodGroup = addMeshLodGroup(group);
    }
    return mesh;
}

RenderMeshIndices Renderer::createMeshIndices(oc::span<const RendererVKLayout::MeshIndex> indices, oc::string_view memTag)
{
    RenderMeshIndices shared;
    if (indices.empty())
        return shared;
    shared.m_numIndices = (uint32)indices.size();
    shared.m_firstIndex = (uint32)(Globals::meshDataManager.uploadIndexData(indices.data(), indices.size_bytes(),
        Globals::meshDataManager.memTag(memTag)) / sizeof(RendererVKLayout::MeshIndex));
    return shared;
}

void Renderer::setTerrainShadowIndices(const RenderMeshIndices& half, const RenderMeshIndices& quarter)
{
    m_terrainShadowIndices = glm::uvec4(half.m_firstIndex, half.m_numIndices, quarter.m_firstIndex, quarter.m_numIndices);
}

RenderMesh Renderer::createTerrainMesh(const RenderTerrainMeshData& data, const RenderMeshIndices& indices, oc::string_view memTag)
{
    RenderMesh mesh;
    if (data.vertices.empty() || !indices.isValid())
        return mesh;
    const uint32 stride = sizeof(RendererVKLayout::TerrainVertex);
    const uint32 numVertices = (uint32)data.vertices.size();
    mesh.m_vertexStride = (uint8)stride;
    mesh.m_numVertices = numVertices;
    mesh.m_firstVertex = (uint32)(Globals::meshDataManager.uploadVertexData(data.vertices.data(), size_t(numVertices) * stride,
        Globals::meshDataManager.memTag(memTag)) / stride);
    mesh.m_firstIndex = indices.m_firstIndex;
    mesh.m_bounds = data.bounds;
    mesh.m_minHeight = data.minHeight;
    mesh.m_maxHeight = data.maxHeight;

    oc::vector<RendererVKLayout::MeshInfo> infos(1);
    RendererVKLayout::MeshInfo& info = infos[0];
    info.center = data.bounds.pos;
    info.radius = data.bounds.radius;
    info.indexCount = indices.m_numIndices;
    info.firstIndex = indices.m_firstIndex;
    info.vertexOffset = (int32)mesh.m_firstVertex;
    info.prevVertexDelta = 0;
    // Not raytraced: no BLAS, the terrain is not in the TLAS. Every ray marches it (terrain_ray.inc.glsl).
    mesh.m_meshIdx = (uint16)addMeshInfos(infos, oc::span<const uint32>(&numVertices, 1), false, false);
    return mesh;
}

RenderNode Renderer::spawnMeshNode(const RenderMesh& mesh, uint16 materialIdx, RendererVKLayout::EPipelineIndex pipeline, const Transform& transform)
{
    RenderNode node;
    if (!mesh.isValid())
        return node;
    if (m_identityInstanceOffsetIdx == UINT32_MAX)
        m_identityInstanceOffsetIdx = addMeshInstanceOffsets({ RendererVKLayout::MeshInstanceOffset{} });
    node.m_transformIdx = addRenderNodeTransform(transform);
    node.m_bounds = mesh.m_bounds;
    RendererVKLayout::InMeshInstance& instance = node.m_meshInstances.emplace_back();
    instance.renderNodeIdx = node.m_transformIdx;
    instance.instanceOffsetIdx = m_identityInstanceOffsetIdx;
    instance.meshIdx = mesh.m_meshIdx;
    instance.materialIdx = materialIdx;
    instance.pipelineIndex = (uint16)pipeline;
    instance.alphaMode = m_materials.items()[materialIdx].alphaMode; // the TLAS writer's opacity flag reads it
    if (mesh.m_lodGroup != UINT32_MAX)
        node.m_lodStateBase = allocateLodStateRange(1); // GPU hysteresis slot (a mesh with LOD levels)
    return node;
}

OC_FWD_ATTACH_END

void RenderMesh::destroy()
{
    if (m_meshIdx != UINT16_MAX)
        Globals::rendererVK.destroyMesh(*this);
}

void RenderMeshIndices::destroy()
{
    if (m_numIndices > 0)
        Globals::rendererVK.destroyMeshIndices(*this);
}

RenderMaterial RenderMaterial::createForMesh(RendererVKLayout::EPipelineIndex pipeline, bool rayTraced)
{
    RenderMaterial material;
    material.m_index = Globals::rendererVK.addMeshMaterial(pipeline, rayTraced);
    return material;
}

RenderMaterial RenderMaterial::createTextured(const TextureDesc& desc)
{
    RenderMaterial material;
    material.m_index = Globals::rendererVK.addTextureMaterial(desc);
    material.m_ownsTextures = true;
    return material;
}

RenderMaterial RenderMaterial::derive(uint16 source, uint32 extraFlags)
{
    RenderMaterial material;
    material.m_index = Globals::rendererVK.addDerivedMaterial(source, extraFlags);
    return material;
}

uint16 RenderMaterial::albedoTexture() const { return Globals::rendererVK.getMaterialAlbedoTexture(m_index); }

uint16 RenderMaterial::getOrCreateSolidColor(const glm::vec3& color, float emissive) { return Globals::rendererVK.getOrCreateSolidColorMaterial(color, emissive); }

void RenderMaterial::destroy()
{
    if (m_index == UINT16_MAX)
        return;
    if (m_ownsTextures)
        Globals::rendererVK.destroyTextureMaterial(m_index);
    else
        Globals::rendererVK.releaseMaterial(m_index);
    m_index = UINT16_MAX;
}

uint32 RenderMaterial::getFlags() const { return Globals::rendererVK.getMaterialFlags(m_index); }
void RenderMaterial::setFlags(uint32 flags) { Globals::rendererVK.setMaterialFlags(m_index, flags); }

RenderTexture RenderTexture::create(uint32 width, uint32 height, const oc::vector<oc::span<uint8>>& mips, const char* debugName,
                                    RenderMaterial::ETextureEncoding encoding, bool sRGB)
{
    RenderTexture texture;
    texture.m_index = Globals::rendererVK.addTexture(width, height, mips, debugName, encoding, sRGB);
    return texture;
}

void RenderTexture::destroy()
{
    if (m_index == UINT16_MAX)
        return;
    Globals::rendererVK.releaseTexture(m_index);
    m_index = UINT16_MAX;
}

OC_FWD_ATTACH_BEGIN

void RendererState::destroyMesh(RenderMesh& mesh)
{
    // The same free as removeObjectContainer's for an unstreamed mesh: the LOD chain (detaches the levels from the GPU
    // LOD selection), the data ranges, then the neutralized MeshInfo slots (their BLASes and side tables go with them).
    if (mesh.m_lodGroup != UINT32_MAX)
    {
        freeMeshLodGroup(mesh.m_lodGroup);
        mesh.m_lodGroup = UINT32_MAX;
    }
    Globals::meshDataManager.freeVertexData(size_t(mesh.m_firstVertex) * mesh.m_vertexStride, size_t(mesh.m_numVertices) * mesh.m_vertexStride);
    if (mesh.m_numIndices > 0)
        Globals::meshDataManager.freeIndexData(size_t(mesh.m_firstIndex) * sizeof(RendererVKLayout::MeshIndex),
            size_t(mesh.m_numIndices) * sizeof(RendererVKLayout::MeshIndex));
    freeMeshInfoRange(mesh.m_meshIdx, mesh.m_numLevels);
    mesh.m_meshIdx = UINT16_MAX;
}

void RendererState::destroyMeshIndices(RenderMeshIndices& indices)
{
    Globals::meshDataManager.freeIndexData(size_t(indices.m_firstIndex) * sizeof(RendererVKLayout::MeshIndex),
        size_t(indices.m_numIndices) * sizeof(RendererVKLayout::MeshIndex));
    indices.m_numIndices = 0;
}

uint16 Renderer::loadEffectTexture(const char* filePath, bool sRGB)
{
    const uint16 idx = Globals::textureManager.upload(filePath, true, sRGB);
    // No re-record: the upload queued the slot's bindless write for every consuming set (the
    // TextureStreamer's pending-write path, applied in recordCommandBuffers before anything records);
    // growth beyond the descriptor capacity is caught by syncTextureDescriptorCapacity.
    return idx;
}


uint32 RendererState::addRenderNodeTransform(const Transform& transform)
{
    return m_instances.allocateTransform(transform); // lock-free (TransformSlots)
}

void RenderNode::destroy()
{
    if (m_transformIdx == UINT32_MAX && m_skinnedBundleHandle == UINT32_MAX)
        return;
    Globals::rendererVK.freeRenderNode(*this);
}

// No GPU sync needed anywhere in the free path: mesh instances, skinning jobs and palettes are
// re-uploaded into per-frame buffers every frame, transforms upload sparsely on change (dirty on
// slot reuse), so frames still in flight read their own copies and frames recorded from here on
// simply never reference the freed slots.
void RendererState::freeRenderNode(RenderNode& node)
{
    if (node.m_transformIdx != UINT32_MAX)
    {
        m_instances.freeTransform(node.m_transformIdx); // lock-free (TransformSlots)
        node.m_transformIdx = UINT32_MAX;
    }
    if (node.m_skinnedBundleHandle != UINT32_MAX)
    {
        releaseSkinnedBundle(node.m_skinnedBundleHandle); // lock-free: queued, parked at the next beginFrame
        node.m_skinnedBundleHandle = UINT32_MAX;
    }
    if (node.m_lodStateBase != UINT32_MAX)
    {
        m_meshLods.releaseStateRange(node.m_lodStateBase, (uint32)node.m_meshInstances.size()); // lock-free
        node.m_lodStateBase = UINT32_MAX;
    }
    node.m_meshInstances.clear();
}

void RendererState::waitForGpuAndFlushStaging()
{
    // Drain first: some buffers being grown here (e.g. m_instanceOffsets.getBuffer()) aren't per-frame-in-flight,
    // so an already-submitted draw/dispatch may still be reading one while a queued staging copy is about
    // to write into it (WRITE_AFTER_READ - no fence/semaphore otherwise orders a fresh copy submission
    // against earlier submissions on the same queue). Flushing pending copies only after this first wait
    // means their vkCmdCopyBuffer/Image writes always land on an idle GPU.
    auto waitResult = Globals::device.graphicsQueueWaitIdle();
    assert(waitResult == vk::Result::eSuccess && "Failed to wait for device idle during capacity growth");
    Globals::stagingManager.flushPending();
    // Drain again: flushPending() just submitted those copies (targeting the buffer the caller is about to
    // destroy/recreate) as new GPU work. Without this second wait, destroy() below would race that
    // submission - "buffer currently in use by command buffer" at vkDestroyBuffer.
    waitResult = Globals::device.graphicsQueueWaitIdle();
    assert(waitResult == vk::Result::eSuccess && "Failed to wait for device idle after staging flush");
    Globals::textureStreamer.onGpuIdle();
    Globals::meshStreamer.onGpuIdle();
    m_textures.processPendingFrees(m_frameCounter, true);
}

void RendererState::onUniqueMeshCapacityGrown(uint32 maxUniqueMeshes)
{
    m_instances.onUniqueMeshCapacityGrown(maxUniqueMeshes);
    m_meshLods.onUniqueMeshCapacityGrown(maxUniqueMeshes);
    m_rt.accel().resizeBlasAddressBuffer(maxUniqueMeshes);
    m_indirectCullComputePipeline.resizeCommandBuffers(maxUniqueMeshes); // the shadow cull's too
    m_staticMeshGraphicsPipeline.resizeMeshCapacity(maxUniqueMeshes);
    m_shadowMapGraphicsPipeline.resizeMeshCapacity(maxUniqueMeshes);
    m_staticMeshGraphicsPipeline.reserveOpaquePreprocess(m_shadowMapGraphicsPipeline.getPreprocessRequirement());
    setHaveToRecordCommandBuffers();
    printf("Renderer: grew unique mesh capacity to %u\n", maxUniqueMeshes);
}

void RendererState::setSkinningPalette(const RenderNode& node, oc::span<const glm::mat4> palette)
{
    assert(node.isSkinned());
    m_skinned.setPalette(node.m_skinnedBundleHandle, palette);
}


// The consumers of the bindless arrays; BindlessTextures decides WHEN, this decides WHAT.
void RendererState::initBindlessTextures()
{
    m_textures.initialize(
        [this](uint32 count)
        {
            m_giProbePipeline.resizeTextureDescriptors(count);
            m_rtaoPipeline.resizeTextureDescriptors(count);
            m_particlePipeline.resizeTextureDescriptors(count);
            m_decalPipeline.resizeTextureDescriptors(count);
            m_clutterPipeline.resizeTextureDescriptors(count);
            m_entityPreviewPipeline.resizeTextureDescriptors(count);
            m_snowSitePipeline.resizeTextureDescriptors(count); // a no-op until its first activation
            for (PerFrameData& perFrame : m_perFrameData)
            {
                for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
                    perFrame.staticMeshPipelineDescriptorSet[eye].initialize(m_staticMeshGraphicsPipeline.getDescriptorSetLayout(), "StaticMesh", count);
                perFrame.shadowDrawDescriptorSet.initialize(m_shadowMapGraphicsPipeline.getDescriptorSetLayout(), "ShadowDraw", count);
            }
            setHaveToRecordCommandBuffers();
        },
        [this](uint32 frameIdx, uint16 texIdx, vk::ImageView view)
        {
            PerFrameData& frameData = m_perFrameData[frameIdx];
            for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
                m_staticMeshGraphicsPipeline.updateTextureDescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(), texIdx, view);
            m_shadowMapGraphicsPipeline.updateTextureDescriptor(frameData.shadowDrawDescriptorSet.getDescriptorSet(), texIdx, view);
            m_giProbePipeline.updateTextureDescriptor(frameIdx, texIdx, view);
            m_rtaoPipeline.updateTextureDescriptor(frameIdx, texIdx, view);
            m_particlePipeline.updateTextureDescriptor(frameIdx, texIdx, view);
            m_decalPipeline.updateTextureDescriptor(frameIdx, texIdx, view);
            m_clutterPipeline.updateTextureDescriptor(frameIdx, texIdx, view);
            m_entityPreviewPipeline.updateTextureDescriptor(frameIdx, texIdx, view);
            m_snowSitePipeline.updateTextureDescriptor(frameIdx, texIdx, view);
        });
}

void RendererState::addObjectContainer(ObjectContainer* pObjectContainer)
{
    m_objectContainers.push_back(pObjectContainer);
}

void RendererState::removeObjectContainer(ObjectContainer* pObjectContainer)
{
    oc::erase(m_objectContainers, pObjectContainer);
    ObjectContainer& container = *pObjectContainer;

    // Parked skinned bundles first (they free MeshInfos/output regions that reference the sources).
    // Every live RenderNode must have been destroyed before the container, so all of its bundles are
    // parked by now - after the drain, since a despawn only queues its bundle (queuePark).
    if (container.m_baseSkinnedMeshIdx != UINT32_MAX)
    {
        {
            const std::lock_guard lock(m_spawnMutex);
            m_skinned.drainParks();
        }
        const oc::span<const uint32> parked = m_skinned.getParkedBundles(container.m_baseSkinnedMeshIdx);
        // Copied: destroySkinnedBundle writes the registry's bundle table, which the span points into.
        const oc::vector<uint32> handles(parked.begin(), parked.end());
        for (const uint32 bundleHandle : handles)
            destroySkinnedBundle(bundleHandle);
        m_skinned.clearParkedBundles(container.m_baseSkinnedMeshIdx);
        m_skinned.releaseSources(container.m_baseSkinnedMeshIdx, container.m_numSkinnedMeshes);
    }

    // Streamed mesh sets own their CURRENT mega-buffer ranges (re-streams relocate them); everything
    // the container uploaded outside a stream set is freed from its own records.
    if (container.m_numMeshInfos > 0)
        Globals::meshStreamer.unregisterSets(container.m_baseMeshInfoIdx, container.m_numMeshInfos);
    for (const ObjectContainer::OwnedDataRange& range : container.m_ownedDataRanges)
    {
        switch (range.kind)
        {
        case ObjectContainer::EOwnedRange::Vertex:   Globals::meshDataManager.freeVertexData(range.offset, range.size); break;
        case ObjectContainer::EOwnedRange::Index:    Globals::meshDataManager.freeIndexData(range.offset, range.size); break;
        case ObjectContainer::EOwnedRange::Skinning: Globals::meshDataManager.freeSkinningData(range.offset, range.size); break;
        }
    }

    // The shared tables' releases under the lock their adds take (parallel entity spawning): see freeMeshInfoRange.
    const std::lock_guard lock(m_spawnMutex);
    freeMeshInfoRange(container.m_baseMeshInfoIdx, container.m_numMeshInfos);
    m_materials.release(container.m_baseMaterialInfoIdx, (uint32)container.m_materialNames.size());

    m_instanceOffsets.release(container.m_baseMeshInstanceOffsetsIdx, (uint32)container.m_meshInstanceOffsets.size());
    for (uint32 i = 0; i < (uint32)container.m_rebasedOffsetBaseForIdx.size(); ++i)
        if (container.m_rebasedOffsetBaseForIdx[i] != UINT32_MAX)
            m_instanceOffsets.release(container.m_rebasedOffsetBaseForIdx[i], container.m_nodeMeshRanges[i].numNodes);
    if (container.m_skinnedIdentityOffsetIdx != UINT32_MAX)
        m_instanceOffsets.release(container.m_skinnedIdentityOffsetIdx, 1);

    for (const uint32 groupIdx : container.m_ownedLodGroups)
        freeMeshLodGroup(groupIdx); // also detaches the member meshes from GPU LOD selection

    // The images may still be sampled by in-flight frames: present() frees the slots (rewritten to the
    // fallback at the next record) and destroys the images once no frame in flight can sample them.
    m_textures.queueFree(container.m_ownedTextures);
    // Freed mega-buffer/slot ranges may be recycled by an upload later this frame; the shared-table upload
    // drains the GPU itself before queuing, so no extra synchronization is needed here for that.
}

void RendererState::freeMeshInfoRange(uint32 baseMeshInfoIdx, uint32 count)
{
    if (count == 0)
        return;
    // The add side (addMeshInfos) runs on spawning jobs under this lock: an unlocked release raced it on the table's
    // free list (a corrupted range vector - the shutdown assert in IndexRangeFreeList::release, 2026-10-07, where
    // ~RockSystem freed its meshes on main while job workers still created meshes). Recursive: callers may hold it.
    const std::lock_guard lock(m_spawnMutex);
    // Neutralize the slots: zero indexCount makes the cull's DGC draws, the shadow pass and the TLAS
    // writer no-ops for any instance still referencing them this frame (a node pushed before the
    // container died), exactly like streamed-out meshes.
    const oc::span<RendererVKLayout::MeshInfo> infos = m_meshInfos.items();
    for (uint32 i = baseMeshInfoIdx; i < baseMeshInfoIdx + count; ++i)
        infos[i] = RendererVKLayout::MeshInfo{};
    m_meshInfos.upload(baseMeshInfoIdx, count);
    m_rt.onMeshInfoRangeFreed(baseMeshInfoIdx, count); // side tables, the BLASes/aliases, any queued build
    m_meshInfos.release(baseMeshInfoIdx, count);
}

// The Renderer's half of a bundle teardown: the MeshInfo range, the output vertex data, the RT job
// slots and the LOD groups are all its own. SkinnedMeshRegistry::recycleBundle then releases the
// registry's own slots and clears the entry.
void RendererState::destroySkinnedBundle(uint32 bundleHandle)
{
    const SkinnedInstanceBundle& bundle = m_skinned.getBundle(bundleHandle);
    uint32 numMeshInfos = bundle.numMeshes; // level 0s + the LOD levels appended after them
    for (uint32 k = 0; k < bundle.numMeshes; ++k)
    {
        const RendererVKLayout::SkinnedMeshSource& src = m_skinned.getSource(bundle.sourceKey + k);
        numMeshInfos += src.numLodLevels;
        // The job entry is parked (vertexCount 0) but keeps its output offset for exactly this purpose. The
        // region is 2 x vertexCount: the deformed vertices + last frame's positions.
        Globals::meshDataManager.freeVertexData(
            (size_t)m_skinned.getJobOutVertexOffset(bundle.firstJob + k) * sizeof(RendererVKLayout::MeshVertex),
            (size_t)src.vertexCount * 2 * sizeof(RendererVKLayout::MeshVertex));
    }
    freeMeshInfoRange(bundle.baseMeshIdx, numMeshInfos);
    m_rt.accel().freeSkinnedJobSlots(bundle.firstJob, bundle.numMeshes);
    for (const uint32 groupIdx : bundle.lodGroupForMesh)
        if (groupIdx != UINT32_MAX)
            freeMeshLodGroup(groupIdx); // also detaches the member meshes from GPU LOD selection
    m_skinned.recycleBundle(bundleHandle);
}

void RendererState::setMeshStreamedOut(uint16 meshInfoIdx)
{
    m_meshInfos.items()[meshInfoIdx].indexCount = 0;
    m_meshInfos.upload(meshInfoIdx, 1);
    // The BLAS goes with the mesh data (rebuilt on re-stream); safe because eviction requires the set
    // to have been unreferenced for far longer than any in-flight TLAS.
    m_rt.onMeshEvicted(meshInfoIdx);
}

void RendererState::setMeshStreamedIn(uint16 meshInfoIdx, int32 vertexOffset, uint32 firstIndex, uint32 indexCount)
{
    RendererVKLayout::MeshInfo& info = m_meshInfos.items()[meshInfoIdx];
    info.vertexOffset = vertexOffset;
    info.firstIndex = firstIndex;
    info.indexCount = indexCount;
    m_meshInfos.upload(meshInfoIdx, 1);
    m_rt.onMeshStreamedIn(meshInfoIdx); // its BLAS rebuilds in the next recordGlobalIllum
}

// SharedTable does the slot claim, the mirror write, the upload and any capacity growth (holes are
// never compacted, so a range a destroyed container freed is reused first). The callback is the
// Renderer's own per-slot bookkeeping: the parallel CPU side tables and the BLAS build queue.
uint32 RendererState::addMeshInfos(const oc::vector<RendererVKLayout::MeshInfo>& meshInfos, oc::span<const uint32> vertexCounts, bool skinnedOutputs,
    bool raytraced)
{
    assert(vertexCounts.size() == meshInfos.size() && "one exact vertex count per MeshInfo");
    if (meshInfos.empty())
        return m_meshInfos.count();
    const std::lock_guard lock(m_spawnMutex); // parallel entity spawning

    const uint32 count = (uint32)meshInfos.size();
    const uint32 baseMeshInfoIdx = m_meshInfos.add(meshInfos, [&](uint32 base, bool reused)
    {
        if (!reused)
        {
            m_meshLods.resizeMeshMapping(base + count);
            assert(base + count < USHRT_MAX);
        }
        // The BLAS side tables and the build queue: a recycled slot below the one-time build
        // watermark needs its build queued explicitly, since the watermark scan will not reach it.
        m_rt.onMeshInfosAdded(base, count, vertexCounts, skinnedOutputs || !raytraced, reused);
        // Fresh mesh slots must read as "no LOD chain" on the GPU (device memory starts undefined;
        // addMeshLodGroup overwrites the chained ones right after). A growth re-uploads the whole
        // mapping itself, so this only has to cover the within-capacity append.
        if (!reused && base + count <= m_meshInfos.capacity())
            m_meshLods.uploadMeshMapping(base, count);
    });

    // After the capacity check: the alias buffer is grown by resizeBlasAddressBuffer inside the growth
    // callback, and setNumMeshes writes identity entries for the new range.
    m_rt.accel().setNumMeshes(m_meshInfos.count()); // identity RT aliases until a LOD group overrides

    return baseMeshInfoIdx;
}

uint32 RendererState::addMaterialInfos(const oc::vector<RendererVKLayout::MaterialInfo>& materialInfos)
{
    if (materialInfos.empty())
        return m_materials.count();
    const std::lock_guard lock(m_spawnMutex); // parallel entity spawning
    // Within capacity this is a contents-only upload: every pass binds the whole buffer and nothing
    // recorded depends on the material count, so only a growth re-records.
    return m_materials.add(materialInfos);
}

uint32 RendererState::addMeshInstanceOffsets(const oc::vector<RendererVKLayout::MeshInstanceOffset>& meshInstanceOffsets)
{
    if (meshInstanceOffsets.empty())
        return m_instanceOffsets.count();
    const std::lock_guard lock(m_spawnMutex); // parallel entity spawning
    // Within capacity this is a contents-only upload: every pass binds the whole buffer and nothing
    // recorded depends on the offset count, so only a growth re-records (rebased static spawns hit this).
    return m_instanceOffsets.add(meshInstanceOffsets);
}


// ---- The per-frame submission surface ----

// THE choke point for every light record: the light shaders read the record without degenerate-size guards.
// A zero / non-finite range lights nothing (the falloff divides by it): dropped. A tube's length and an area's
// height (the direction's magnitude) and its width / radius get a 0.1 mm floor (a zero axis becomes +Y), so the
// axis divide and the area's horizon smoothstep never see 0. A spot's |direction| (edge softness) is
// already >= 0.001 (SpotLight).
void Renderer::addLightInfo(const RendererVKLayout::LightInfo& lightIn, bool airColumn)
{
    if (!(glm::abs(lightIn.radius) > 1e-5f))
        return;
    RendererVKLayout::LightInfo light = lightIn;
    if (light.width > 0.0f)
    {
        constexpr float minSize = 1e-4f;
        const float len = glm::length(light.direction);
        if (!(len >= minSize))
            light.direction = (len > 1e-20f ? light.direction / len : glm::vec3(0.0f, 1.0f, 0.0f)) * minSize;
        light.width = glm::max(light.width, minSize);
    }
    assert(light.width >= 0.0f || glm::length(light.direction) >= 1e-3f - 1e-6f);
    if (airColumn && light.width > 0.0f && light.radius < 0.0f) // a beam: also one of the frame's air columns
        if (const uint32 slot = oc::atomic_ref<uint32>(m_beamLightCount).fetch_add(1); slot < MAX_BEAM_COLUMNS)
            m_beamLights[slot] = light;
    const uint32 idx = m_submission.addLight(m_swapChain.getCurrentFrameIndex(), light);
    if (idx != UINT32_MAX)
        m_lightGridComputePipeline.addLight(idx, light); // bounds + grid claims, right here on the adding thread
}

void Renderer::addBeamColumn(const RendererVKLayout::LightInfo& beam)
{
    if (!(beam.width > 0.0f && beam.radius < -1e-5f && glm::length(beam.direction) >= 1e-4f))
        return;
    if (const uint32 slot = oc::atomic_ref<uint32>(m_beamLightCount).fetch_add(1); slot < MAX_BEAM_COLUMNS)
        m_beamLights[slot] = beam;
}

void Renderer::addBeamCard(const RendererVKLayout::LightInfo& beam)
{
    if (!(beam.width > 0.0f && beam.radius < -1e-5f && glm::length(beam.direction) >= 1e-4f))
        return;
    if (const uint32 slot = oc::atomic_ref<uint32>(m_beamCardCount).fetch_add(1); slot < BeamCardPipeline::MAX_CARDS)
        m_beamCards[slot] = beam;
}

// vol_scatter.cs.glsl divides by halfExtents x edgeSoftness unguarded: that product is >= 1 mm per axis here.
void Renderer::addFogVolume(const RendererVKLayout::FogVolumeInfo& fogVolumeIn)
{
    RendererVKLayout::FogVolumeInfo fogVolume = fogVolumeIn;
    fogVolume.edgeSoftness = glm::clamp(fogVolume.edgeSoftness, 1e-3f, 1.0f);
    fogVolume.halfExtents = glm::max(fogVolume.halfExtents, glm::vec3(1e-3f / fogVolume.edgeSoftness));
    m_submission.addFogVolume(m_swapChain.getCurrentFrameIndex(), fogVolume);
}

void Renderer::addDecal(const RendererVKLayout::DecalInfo& decal)
{
    if (const uint32 idx = m_submission.claimDecal(); idx != UINT32_MAX)
        m_decalPipeline.getMapped(m_swapChain.getCurrentFrameIndex())[idx] = decal;
}

namespace
{
    // The fine window reaches >= 28 m from the focus, the coarse one >= 112 m (its corners ~180 m): a stamp farther than
    // this from the focus the windows were placed around this frame (Tick::centre) lands in neither.
    constexpr float SNOW_DEFORM_REACH = 150.0f;
    uint32 snowBermBits()
    {
        return (uint32)glm::round(glm::clamp(Globals::settings.weather.bermShare, 0.0f, 1.0f) * 65535.0f);
    }
}

void Renderer::addSnowTrack(const glm::vec3& fromFeet, const glm::vec3& toFeet, float radius)
{
    if (!m_snowDeformLive || !(radius > 0.01f))
        return;
    const glm::vec3 mid = 0.5f * (fromFeet + toFeet);
    const float reach = SNOW_DEFORM_REACH + radius + 0.5f * glm::distance(fromFeet, toFeet);
    if (!(glm::distance(glm::vec2(mid.x, mid.z), m_snowDeformTick.centre) < reach))
        return; // also drops NaN feet
    RendererVKLayout::SnowDeformer d;
    d.a = fromFeet;
    d.b = toFeet;
    d.radius = glm::min(radius, 4.0f);
    d.packed = snowBermBits();
    (void)m_submission.addSnowDeformer(m_swapChain.getCurrentFrameIndex(), d);
}

void Renderer::invalidateSnowSite(const glm::vec2& minXZ, const glm::vec2& maxXZ, bool hide)
{
    if (!(minXZ.x <= maxXZ.x && minXZ.y <= maxXZ.y))
        return; // also drops NaN
    const double now = Globals::time.getElapsedSec();
    using namespace RendererVKLayout;
    const SnowSiteInvalidation add[3] = {
        { minXZ, maxXZ, SNOW_SITE_RETRACE | (hide ? SNOW_SITE_STALE : 0u), now },
        { minXZ, maxXZ, SNOW_SITE_RETRACE, now + 0.5 },
        { minXZ, maxXZ, SNOW_SITE_RETRACE, now + 2.0 },
    };
    constexpr size_t c_maxPending = 256;
    const std::lock_guard<std::mutex> lock(m_snowSiteMutex);
    for (const SnowSiteInvalidation& e : add)
    {
        if (m_snowSitePending.size() < c_maxPending)
        {
            m_snowSitePending.push_back(e);
            continue;
        }
        // Full (a save loads, a wave levels a base): grown into the entry due nearest, never later than asked - nothing is lost.
        SnowSiteInvalidation* best = &m_snowSitePending[0];
        for (SnowSiteInvalidation& p : m_snowSitePending)
            if (glm::abs(p.due - e.due) < glm::abs(best->due - e.due))
                best = &p;
        best->minXZ = glm::min(best->minXZ, e.minXZ);
        best->maxXZ = glm::max(best->maxXZ, e.maxXZ);
        best->bits |= e.bits;
        best->due = glm::min(best->due, e.due);
    }
}

void Renderer::addSnowCrater(const glm::vec3& centre, float radius, float depth)
{
    if (!m_snowDeformLive || !(radius > 0.01f) || !(depth > 0.0f))
        return;
    if (!(glm::distance(glm::vec2(centre.x, centre.z), m_snowDeformTick.centre) < SNOW_DEFORM_REACH + radius))
        return;
    RendererVKLayout::SnowDeformer d;
    d.a = centre;
    d.radius = glm::min(radius, 4.0f); // one workgroup walks the footprint in the fine map: ~42k texels at 4 m
    d.b = glm::vec3(glm::min(depth, 2.0f), 0.0f, 0.0f);
    d.packed = RendererVKLayout::SNOW_DEFORMER_CRATER | snowBermBits();
    (void)m_submission.addSnowDeformer(m_swapChain.getCurrentFrameIndex(), d);
}

OC_FWD_ATTACH_END

RenderParticleEmitter RenderParticleEmitter::create(const RendererVKLayout::ParticleEmitterGpu& desc)
{
    RenderParticleEmitter emitter;
    emitter.m_slot = Globals::rendererVK.m_particles.createEmitter(desc);
    return emitter;
}

void RenderParticleEmitter::destroy()
{
    if (m_slot == UINT32_MAX)
        return;
    Globals::rendererVK.m_particles.destroyEmitter(m_slot, Globals::rendererVK.m_frameCounter);
    m_slot = UINT32_MAX;
}

void RenderParticleEmitter::update(const RendererVKLayout::ParticleEmitterGpu& desc)
{
    Globals::rendererVK.m_particles.updateEmitter(m_slot, desc);
}

void RenderParticleEmitter::emit(uint32 count)
{
    Globals::rendererVK.m_particles.emit(m_slot, count);
}

OC_FWD_ATTACH_BEGIN
void Renderer::setRainOcclusionVolume(const glm::vec3& center, const glm::vec3& halfExtents)
{
    m_particles.requestRainVolume(center, halfExtents);
}
OC_FWD_ATTACH_END

RenderForceEmitter RenderForceEmitter::create(const RendererVKLayout::ForceEmitterGpu& desc)
{
    RenderForceEmitter emitter;
    emitter.m_slot = Globals::rendererVK.m_force.createEmitter(desc);
    return emitter;
}

void RenderForceEmitter::destroy()
{
    if (m_slot == UINT32_MAX)
        return;
    Globals::rendererVK.m_force.destroyEmitter(m_slot, Globals::rendererVK.m_frameCounter);
    m_slot = UINT32_MAX;
}

void RenderForceEmitter::update(const RendererVKLayout::ForceEmitterGpu& desc)
{
    Globals::rendererVK.m_force.updateEmitter(m_slot, desc);
}

glm::vec4 RenderForceEmitter::readback() const
{
    return Globals::rendererVK.getForceEmitterReadback(m_slot);
}

RenderForceQuery RenderForceQuery::create()
{
    RenderForceQuery query;
    query.m_slot = Globals::rendererVK.m_force.createQuery();
    return query;
}

void RenderForceQuery::destroy()
{
    if (m_slot == UINT32_MAX)
        return;
    Globals::rendererVK.m_force.destroyQuery(m_slot, Globals::rendererVK.m_frameCounter);
    m_slot = UINT32_MAX;
}

void RenderForceQuery::setPosition(const glm::vec3& pos)
{
    Globals::rendererVK.m_force.setQuery(m_slot, pos);
}

RendererVKLayout::ForceQueryResult RenderForceQuery::readback() const
{
    return Globals::rendererVK.getForceQueryReadback(m_slot);
}

OC_FWD_ATTACH_BEGIN

glm::vec4 RendererState::getForceEmitterReadback(uint32 slot) const
{
    const oc::span<const glm::vec4> forces = m_forceFieldPipeline.getForceReadback(m_swapChain.getCurrentFrameIndex());
    return slot < forces.size() ? forces[slot] : glm::vec4(0.0f);
}

RendererVKLayout::ForceBakeReadback Renderer::getForceBakeReadback() const
{
    return m_forceFieldPipeline.getBakeReadback(m_swapChain.getCurrentFrameIndex());
}

RendererVKLayout::ForceQueryResult RendererState::getForceQueryReadback(uint32 slot) const
{
    const oc::span<const RendererVKLayout::ForceQueryResult> results = m_forceFieldPipeline.getQueryReadback(m_swapChain.getCurrentFrameIndex());
    return slot < results.size() ? results[slot] : RendererVKLayout::ForceQueryResult{ RendererVKLayout::MAX_FORCE_TEAMS, 0.0f, 0.0f, 0u };
}

void Renderer::setForceFieldParams(const ForceFieldParams& params)
{
    // The grid toggle and the LIVE team count are compile-time shader defines (FORCE_GRID /
    // NUM_FORCE_TEAMS): rebuild the force pipelines, same GPU-idle + reload pattern as the ocean
    // hit-lighting tweak. A team-count change additionally remakes the team-sized bake
    // volume/buffers (setNumTeams) - a game-mode event, never per-frame.
    const uint32 numTeams = glm::clamp(params.numTeams, 2u, RendererVKLayout::MAX_FORCE_TEAMS);
    if (params.useGrid != m_forceFieldPipeline.getUseGrid()
        || params.densityView != m_forceFieldPipeline.getDensityView() // FORCE_DENSITY_VIEW: the debug overlay is a define too
        || numTeams != m_forceFieldPipeline.getNumTeams()
        || params.unionHalfRes != m_forceFieldPipeline.getUnionHalfRes()
        || params.unionJitter != m_forceFieldPipeline.getUnionJitter())
    {
        if (Globals::device.graphicsQueueWaitIdle() == vk::Result::eSuccess)
        {
            printf("ForceFieldPipeline: rebuilding force pipelines (grid %d, %u teams, union %s%s)\n",
                params.useGrid ? 1 : 0, numTeams, // loud: a silent skip here strands stale binaries
                params.unionHalfRes ? "half-res" : "full-res", params.unionJitter ? "" : ", no jitter");
            // Shader source reads from the frame loop: intentional, rare main-thread IO (a game-
            // mode switch or the grid tweak), declared so FileSystem's assert stays meaningful.
            const FileSystem::AllowMainThreadIO allowIo;
            m_forceFieldPipeline.setUseGrid(params.useGrid);
            m_forceFieldPipeline.setDensityView(params.densityView);
            m_forceFieldPipeline.setNumTeams(numTeams);
            m_forceFieldPipeline.setUnionJitter(params.unionJitter);
            if (params.unionHalfRes != m_forceFieldPipeline.getUnionHalfRes())
            {
                // The targets change size (and the march target existence) with the mode.
                m_forceFieldPipeline.setUnionHalfRes(params.unionHalfRes);
                const vk::Extent2D ext = renderExtent();
                m_forceFieldPipeline.resizeIntervalTarget(ext.width, ext.height);
            }
            m_forceFieldPipeline.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
            setHaveToRecordCommandBuffers();
        }
    }
    m_force.setParams(params);
}

// ---- Procedural grass: the ground the blades stand on ----

void Renderer::setGrassGround(float chunkSize, uint32 vertexStride, oc::span<const GrassGroundChunk> chunks)
{
    m_grassChunkSize = chunkSize;
    m_grassGroundStride = glm::max(vertexStride, 1u);
    m_grassGround.assign(chunks.begin(), chunks.end());
}

// This slot's frame table (its fence was waited): THE GRASS RINGS around the camera (grassRingLayout, from the base cell
// and the capped range: u_grass_patchSize / u_grass_range), and the terrain chunks under them - the finest per cell.
// Then the frame's chunk list is spent: the next frame draws grass only if the terrain hands it over again.
// A LEVEL's block: GRASS_RING_CELLS cells per side, its centre the camera SNAPPED TO TWO OF ITS CELLS - so its edges lie
// on the next level's grid, and the next level's cells are either all inside it (not drawn) or all outside. A block
// moves in steps; the blades do not (they belong to the base cells), so a step shows nothing.
void RendererState::uploadGrassFrame(uint32 frameIdx)
{
    using namespace RendererVKLayout;
    GrassFrameGpu& frame = m_grassPipeline.frame(frameIdx);
    frame.numLevels = 0;
    frame.tableDim = 0;
    m_groundTableValid = false;
    // The GROUND TABLE serves the grass AND the ground clutter (its cull reads the same chunks): it covers groundRange().
    if ((grassActive() || clutterActive()) && !m_grassGround.empty() && m_grassChunkSize > 0.0f)
    {
        if (grassActive())
        {
            const GrassRingLayout layout = grassRingLayout();
            const float patchSize = grassPatchSize();
            for (uint32 k = 0; k < layout.numLevels; ++k)
            {
                const float cell = patchSize * (float)(1u << k);
                const glm::vec2 centre = glm::floor(glm::vec2(m_cameraPos.x, m_cameraPos.z) / (2.0f * cell) + 0.5f) * (2.0f * cell);
                const uint32 lod = layout.lod[k], casterLod = glm::min(lod + 1, GRASS_LODS - 1);
                frame.levelBlock[k] = glm::vec4(centre - (float)GRASS_RING_HALF * cell, cell, 0.0f);
                // The mesh as the pipeline HAS it (a tweak's listener rebuilds it): never past a section.
                frame.levelMesh[k] = glm::uvec4(lod, m_grassPipeline.lodFirstIndex(lod), glm::min(layout.maxBlades[k], m_grassPipeline.lodBlades(lod)),
                    k + 1 < layout.numLevels && layout.lod[k + 1] > lod ? 1u : 0u);
                frame.levelCaster[k] = glm::uvec4(m_grassPipeline.lodFirstIndex(casterLod), glm::min(layout.maxBlades[k], m_grassPipeline.lodBlades(casterLod)), 0u, 0u);
            }
            frame.numLevels = layout.numLevels;
            frame.patchSize = patchSize;
        }

        const float range = self().groundRange() + 16.0f; // + a margin: a cell past the table gets no ground and draws nothing
        const glm::vec2 camXZ(m_cameraPos.x, m_cameraPos.z);
        const glm::ivec2 tableMin(glm::floor((camXZ - range) / m_grassChunkSize));
        const glm::ivec2 tableMax(glm::floor((camXZ + range) / m_grassChunkSize));
        const uint32 tableDim = (uint32)oc::min(oc::max(tableMax.x - tableMin.x, tableMax.y - tableMin.y) + 1, (int)GRASS_TABLE_DIM);
        frame.tableMin = tableMin;
        frame.tableDim = tableDim;
        frame.chunkSize = m_grassChunkSize;
        // Built here, then copied: the mapped table is write-combined memory (never read it back).
        oc::array<glm::uvec2, GRASS_TABLE_DIM * GRASS_TABLE_DIM> table{};
        for (const GrassGroundChunk& chunk : m_grassGround)
        {
            const glm::ivec2 cell = chunk.coord - tableMin;
            if (cell.x < 0 || cell.y < 0 || cell.x >= (int)tableDim || cell.y >= (int)tableDim || chunk.res == 0)
                continue;
            glm::uvec2& entry = table[(uint32)cell.y * tableDim + (uint32)cell.x];
            if (chunk.res > entry.y) // a LOD hand-over keeps two residents: the finer one
                entry = glm::uvec2(chunk.firstVertex, chunk.res);
        }
        memcpy(frame.chunks, table.data(), tableDim * tableDim * sizeof(glm::uvec2));
        m_groundTableValid = true;
    }
    m_grassPipeline.flushFrame(frameIdx);
    m_grassGround.clear();
}

// ---- The terrain ray march ----

void Renderer::setTerrainRayNodes(float chunkSize, uint32 lod0Res, oc::span<const TerrainRayNode> nodes)
{
    m_terrainRayChunkSize = chunkSize;
    m_terrainRayLod0Res = glm::max(lod0Res, 1u);
    m_terrainRayNodes.assign(nodes.begin(), nodes.end());
}

// This slot's table (its fence was waited; terrain_ray.inc.glsl): the base chunks around the scene focus, as far as the TLAS reaches, each with the finest drawn
// node over it. Then the frame's node list is spent.
void RendererState::uploadTerrainRayFrame(uint32 frameIdx)
{
    using namespace RendererVKLayout;
    TerrainRayFrameGpu& frame = *m_mappedTerrainRayFrames[frameIdx];
    frame.tableDim = 0;
    if (!m_terrainRayNodes.empty() && m_terrainRayChunkSize > 0.0f)
    {
        const float range = self().giTlasRange() + m_terrainRayChunkSize;
        const glm::vec3 focus = self().sceneFocusOrCamera();
        const glm::vec2 focusXZ(focus.x, focus.z);
        const glm::ivec2 tableMin(glm::floor((focusXZ - range) / m_terrainRayChunkSize));
        const glm::ivec2 tableMax(glm::floor((focusXZ + range) / m_terrainRayChunkSize));
        const int tableDim = oc::min(oc::max(tableMax.x - tableMin.x, tableMax.y - tableMin.y) + 1, (int)TERRAIN_RAY_TABLE_DIM);

        // Built here, then copied: the mapped table is write-combined memory (never read it back).
        m_terrainRayEntries.assign((size_t)tableDim * tableDim, TerrainRayEntry{});
        float minHeight = FLT_MAX, maxHeight = -FLT_MAX;
        for (const TerrainRayNode& node : m_terrainRayNodes)
        {
            const int span = 1 << node.lod;
            const glm::ivec2 lo = glm::max(node.firstBase - tableMin, glm::ivec2(0));
            const glm::ivec2 hi = glm::min(node.firstBase + span - tableMin, glm::ivec2(tableDim));
            for (int z = lo.y; z < hi.y; ++z)
            {
                for (int x = lo.x; x < hi.x; ++x)
                {
                    TerrainRayEntry& entry = m_terrainRayEntries[(size_t)z * tableDim + x];
                    if (entry.firstVertex == TERRAIN_RAY_NO_NODE || node.lod < entry.lod) // a LOD hand-over keeps two residents: the finer one
                        entry = TerrainRayEntry{ node.firstVertex, node.lod, node.minHeight, node.maxHeight };
                }
            }
            if (lo.x < hi.x && lo.y < hi.y)
            {
                minHeight = oc::min(minHeight, node.minHeight);
                maxHeight = oc::max(maxHeight, node.maxHeight);
            }
        }
        if (minHeight <= maxHeight)
        {
            frame.vertices = Globals::meshDataManager.getVertexBuffer().getDeviceAddress();
            frame.tableMin = tableMin;
            frame.tableDim = (uint32)tableDim;
            frame.chunkSize = m_terrainRayChunkSize;
            frame.lod0Quad = m_terrainRayChunkSize / (float)m_terrainRayLod0Res;
            frame.lod0Res = m_terrainRayLod0Res;
            frame.minHeight = minHeight;
            frame.maxHeight = maxHeight;
            memcpy(frame.entries, m_terrainRayEntries.data(), m_terrainRayEntries.size() * sizeof(TerrainRayEntry));
        }
    }
    m_terrainRayFrames[frameIdx].flushMappedMemory(sizeof(TerrainRayFrameGpu));
    m_terrainRayNodes.clear();
}

// This slot's snowpack table (its fence was waited; snow.inc.glsl): the pack's depths and states as advanceWeather left
// them. 20 KB.
void RendererState::uploadSnowTable(uint32 frameIdx)
{
    const oc::span<const float> depths = m_snowPack.depths();
    const oc::span<const SnowPack::CellState> states = m_snowPack.states();
    memcpy(m_mappedSnowTables[frameIdx], depths.data(), depths.size_bytes());
    memcpy((uint8*)m_mappedSnowTables[frameIdx] + RendererVKLayout::SNOW_STATE_OFFSET, states.data(), states.size_bytes());
    m_snowTables[frameIdx].flushMappedMemory(RendererVKLayout::SNOW_TABLE_BYTES);
}

// ---- Smoke volumes (SmokePipeline) ----

bool RendererState::smokeActive() const
{
    return m_sceneViewCount == 1 && Globals::settings.smoke.enabled && (m_smokePipeline.getCascadeCount() > 0 || m_groundFogActive) &&
        m_smokePipeline.hasImages();
}

// Any thread, at any time between two presents (FrameSubmission's CPU list: present reads it, then empties it).
void Renderer::addDisturber(const RendererVKLayout::Disturber& body)
{
    if (!m_initialized || !(glm::min(body.halfExtents.x, glm::min(body.halfExtents.y, body.halfExtents.z)) > 0.0f))
        return; // also drops NaN extents
    m_submission.addDisturber(body);
}

void Renderer::addWaterSplash(const glm::vec3& position, float radius, float depth)
{
    if (!m_initialized || !(radius > 0.01f) || !(depth > 0.0f))
        return;
    m_submission.addDisturber(RendererVKLayout::Disturber{ .centre = position, .halfExtents = glm::vec3(glm::min(radius, 16.0f), glm::min(depth, 4.0f), radius),
        .waterSurface = position.y, .air = 0.0f, .splash = 1 });
}

// Any thread, after beginFrame.
void Renderer::addSmokeSource(const glm::vec3& position, float radius, float rate, float heat)
{
    if (!m_initialized || radius <= 0.0f || (rate <= 0.0f && heat <= 0.0f))
        return;
    m_smokePipeline.addSource(m_swapChain.getCurrentFrameIndex(),
        RendererVKLayout::SmokeSource{ .pos = position, .radius = radius, .rate = glm::max(rate, 0.0f), .heat = glm::max(heat, 0.0f) });
}

// Any thread. The core is half the radius and gains 7 x its volume over the duration: 8 x the volume = twice the radius,
// so the air that was in the core then fills the sphere of `radius` (in the open; more on the ground).
void Renderer::addSmokeBlast(const glm::vec3& position, float radius, float duration)
{
    if (!m_initialized || !(radius > 0.0f))
        return;
    duration = glm::clamp(duration, 0.05f, 5.0f);
    const std::lock_guard<std::mutex> lock(m_smokeBlastMutex);
    if (m_smokeBlasts.size() < RendererVKLayout::MAX_SMOKE_BLASTS)
        m_smokeBlasts.push_back(SmokeBlastState{ .pos = position, .coreRadius = 0.5f * radius, .rate = 7.0f / duration, .duration = duration, .timeLeft = duration });
}

// The clipmap's scroll and this frame's simulation step, as SmokePipeline::prepareFrame planned them.
void RendererState::recordSmokeSim(uint32 frameIdx)
{
    m_smokePipeline.recordSim(m_perFrameData[frameIdx].primaryCommandBuffer, frameIdx, m_perFrameData[frameIdx].ubo,
        m_terrain.getHeightMap().getView(), m_terrain.getHeightMap().getSampler());
}

// The ground fog's step with this frame's cascades (buildUboSmoke). The fog's clock is the sim clock x "Time scale"; while
// it stands still the step only moves the map with the camera. A new map (the first step, a new texel size) starts at
// the thickness the formation and the evaporation hold at rest.
void RendererState::recordSmokeGroundFog(uint32 frameIdx)
{
    const SmokeParams& s = Globals::settings.smoke;
    const float texel = glm::clamp(s.groundFogTexel, 1.0f, 16.0f);
    const float maxThickness = glm::max(s.groundFogMaxThickness, 1.0f);
    const float formation = glm::max(s.groundFogFormation, 0.0f);
    const float evaporation = glm::max(s.groundFogEvaporation, 0.0f);
    const bool start = m_groundFogMapTexel != texel;
    m_groundFogMapTexel = texel;
    m_smokeFogRefill = m_smokeFogRefill || start;
    const SmokePipeline::GroundFogParams params{
        .origins = m_groundFogOrigins,
        .texel = texel,
        .dt = glm::min((float)Globals::time.getSimDeltaSec(), 0.05f) * glm::max(s.groundFogSpeed, 0.0f),
        .restart = start,
        .flow = glm::max(s.groundFogFlow, 0.0f),
        .formation = formation,
        .regional = glm::clamp(s.groundFogRegional, 0.0f, 1.0f),
        .evaporation = evaporation,
        .maxThickness = maxThickness,
        .relief = s.groundFogRelief,
        .gate = s.groundFogGate,
        .ubo = m_perFrameData[frameIdx].ubo,
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
    };
    m_smokePipeline.recordGroundFog(m_perFrameData[frameIdx].primaryCommandBuffer, frameIdx, params);
}

void RendererState::recordSmokeMarch(uint32 frameIdx, uint32 phase)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    FrameSubmission::FrameSlot& submission = m_submission.slot(frameIdx);
    const SmokePipeline::MarchParams params{
        .ubo = frameData.ubo,
        .sceneDepthView = frameData.sceneColor.getDepthView(0),
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .cloudShadowView = m_cloudPipeline.getShadowView(),
        .cloudShadowSampler = m_cloudPipeline.getShadowSampler(),
        .lightInfosBuffer = submission.lightInfos,
        .lightGridsBuffer = submission.lightGrids,
        .lightTableBuffer = submission.lightTable,
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
        .giGridDataBuffer = m_giProbePipeline.getGiGridDataBuffer(),
        .giVolume = m_giProbePipeline.getVolumeDescriptors(),
    };
    m_smokePipeline.recordMarchPhase(frameData.primaryCommandBuffer, frameIdx, phase, params);
}

void RendererState::updateSmokeFrame(uint32 frameIdx)
{
    using namespace RendererVKLayout;
    const SmokeParams& s = Globals::settings.smoke;
    // THE CLIPMAP follows its rows (a change makes the cascades again, empty) and the scene focus.
    m_smokePipeline.setClipmap(SmokePipeline::ClipmapConfig{
        .cascades = s.enabled && s.clipmap ? (uint32)oc::clamp(s.clipmapCascades, 1, (int)MAX_SMOKE_VOLUMES) : 0u,
        // At least 4: a cascade then lies a brick or more inside the next one, wherever the two snap (the blend band's room).
        .bricks = (uint32)oc::clamp(s.clipmapBricks, 4, (int)SMOKE_MAX_BRICKS),
        .heightBricks = (uint32)oc::clamp(s.clipmapHeightBricks, 2, (int)SMOKE_MAX_BRICKS),
        .firstLod = (uint32)oc::clamp(s.clipmapFirstLod, 0, (int)SMOKE_MAX_LOD),
    });
    const bool clipmap = m_smokePipeline.getCascadeCount() > 0;
    // THE DEBUG SOURCE: a point in front of the camera of the frame that turned it on (it stays in the world).
    if (s.debugSource && !m_smokeDebugSourceOn)
    {
        const glm::mat4& view = m_frameCamera.viewMatrix;
        m_smokeDebugSourcePos = m_cameraPos - glm::vec3(view[0][2], view[1][2], view[2][2]) * 6.0f; // 6 m along the view
    }
    m_smokeDebugSourceOn = s.debugSource;
    if (clipmap && s.debugSource)
        m_smokePipeline.addSource(frameIdx, SmokeSource{ .pos = m_smokeDebugSourcePos, .radius = glm::max(s.debugSourceRadius, 0.25f),
            .rate = glm::max(s.debugSourceRate, 0.0f), .heat = glm::max(s.debugSourceHeat, 0.0f) });
    // The camera as a disturber: it takes the smoke along as it moves through it.
    uint32 smokeDisturbers = 0;
    if (clipmap && s.simCameraDisturbs)
    {
        m_smokePipeline.addDisturber(frameIdx, SmokeDisturber{ .pos = m_cameraPos, .radius = glm::max(s.simCameraRadius, 0.25f), .velocity = m_cameraVelocity, .strength = 1.0f });
        ++smokeDisturbers;
    }
    // THE FRAME'S DISTURBERS (Renderer::addDisturber) that move the air: a sphere around each body, the nearest to the focus
    // first, inside the coarsest cascade's reach (its half width from the focus; the box is centred on it within a brick).
    if (clipmap)
    {
        const glm::vec3 focus = self().sceneFocusOrCamera();
        const uint32 lod = (uint32)oc::clamp(s.clipmapFirstLod, 0, (int)SMOKE_MAX_LOD) + m_smokePipeline.getCascadeCount() - 1;
        const float reach = 0.5f * (float)oc::clamp(s.clipmapBricks, 4, (int)SMOKE_MAX_BRICKS) * (float)SMOKE_BRICK_CELLS * SMOKE_CELL_SIZE * (float)(1u << oc::min(lod, SMOKE_MAX_LOD));
        struct Near { float distSq; uint32 index; };
        Near nearest[MAX_SMOKE_DISTURBERS];
        uint32 count = 0;
        const uint32 room = MAX_SMOKE_DISTURBERS - smokeDisturbers;
        const oc::span<const Disturber> bodies = m_submission.getDisturbers();
        for (uint32 i = 0; i < (uint32)bodies.size(); ++i)
        {
            const Disturber& b = bodies[i];
            if (!(b.air > 0.0f) || b.splash != 0)
                continue;
            const glm::vec3 d = b.centre - focus;
            const float distSq = glm::dot(d, d);
            if (!(glm::max(glm::abs(d.x), glm::abs(d.z)) < reach)) // also drops a NaN centre
                continue;
            uint32 at = count < room ? count++ : room; // the insertion sort's slot: past the end = it must beat the farthest
            if (at == room)
            {
                if (room == 0 || distSq >= nearest[room - 1].distSq)
                    continue;
                at = room - 1;
            }
            for (; at > 0 && nearest[at - 1].distSq > distSq; --at)
                nearest[at] = nearest[at - 1];
            nearest[at] = Near{ distSq, i };
        }
        for (uint32 i = 0; i < count; ++i)
        {
            const Disturber& b = bodies[nearest[i].index];
            m_smokePipeline.addDisturber(frameIdx, SmokeDisturber{ .pos = b.centre, .radius = glm::max(b.halfExtents.x, glm::max(b.halfExtents.y, b.halfExtents.z)),
                .velocity = b.velocity, .strength = glm::clamp(b.air, 0.0f, 1.0f) });
        }
    }

    // The step's clock: the sim clock's delta (0 while paused: no step), at most 50 ms.
    const float dt = glm::min((float)Globals::time.getSimDeltaSec(), 0.05f);
    // "Debug blast": one blast 12 m along the view, on the frame the row turns on.
    if (s.debugBlast && !m_smokeDebugBlastOn)
    {
        const glm::mat4& view = m_frameCamera.viewMatrix;
        self().addSmokeBlast(m_cameraPos - glm::vec3(view[0][2], view[1][2], view[2][2]) * 12.0f, s.debugBlastRadius, s.debugBlastDuration);
    }
    m_smokeDebugBlastOn = s.debugBlast;
    // THE BLASTS: each one's rate over this step, then its time goes down. The rate falls in a line from twice the mean to
    // 0 (its mean over the step: the integral of 2 x left / duration), so the push fades out and does not stop at once.
    // They wait while there is no step; without a clipmap they go.
    {
        const std::lock_guard<std::mutex> lock(m_smokeBlastMutex);
        if (!clipmap)
            m_smokeBlasts.clear();
        else if (s.simulate && dt > 0.0f)
        {
            for (SmokeBlastState& b : m_smokeBlasts)
            {
                const float d = glm::clamp(b.timeLeft, 0.0f, dt);
                const float rate = b.rate * d * (2.0f * b.timeLeft - d) / (b.duration * dt);
                m_smokePipeline.addBlast(frameIdx, SmokeBlast{ .pos = b.pos, .radius = b.coreRadius, .rate = rate });
                b.timeLeft -= dt;
            }
            oc::erase_if(m_smokeBlasts, [](const SmokeBlastState& b) { return b.timeLeft <= 0.0f; });
        }
    }
    // THE FOG FILLS THE CLIPMAP WHILE ITS MAP SETTLES: nothing else puts fog into cells the boxes hold, and the fog map
    // starts as the formation alone - the fog then flows into the low ground, after the boxes took their first fog. So
    // from the frame the fog comes into the clipmap, its map starts or new terrain data arrives, every cell takes the
    // fog's density for 10 x the evaporation's time on the fog's clock (at least the sim clock: a slow fog clock does not
    // hold the fill for minutes). After it the cells keep their own fog: a hole stays a hole.
    const bool fogInClipmap = m_groundFogActive && s.simulate && clipmap;
    if (!fogInClipmap)
        m_smokeFogFillLeft = 0.0f;
    else if (!m_smokeFogWasIn || m_smokeFogRefill)
        m_smokeFogFillLeft = glm::min(10.0f / glm::max(s.groundFogEvaporation, 0.005f), 2000.0f);
    m_smokeFogWasIn = fogInClipmap;
    m_smokeFogRefill = false;
    const bool fogFill = m_smokeFogFillLeft > 0.0f;
    m_smokeFogFillLeft -= dt * glm::max(s.groundFogSpeed, 1.0f);
    const glm::vec2 wind = m_windParams.direction() * (glm::max(m_windParams.speed, 0.0f) * s.simWindScale);
    m_smokePipeline.prepareFrame(frameIdx, SmokePipeline::FrameParams{
        .centre = self().sceneFocusOrCamera(), // THE scene focus: where the play is, on the ground under a high camera
        .belowCentre = glm::clamp(s.clipmapBelowFocus, 0.0f, 0.5f),
        .extinction = glm::max(s.extinction, 0.0f),
        .simulate = s.simulate,
        .wind = glm::vec3(wind.x, 0.0f, wind.y),
        .dt = dt,
        .time = (float)std::fmod(Globals::time.getSimElapsedSec(), 4096.0),
        .buoyancy = glm::max(s.simBuoyancy, 0.0f),
        .weight = glm::max(s.simWeight, 0.0f),
        .cooling = glm::max(s.simCooling, 0.0f),
        .windDrag = glm::max(s.simWindDrag, 0.0f),
        .turbulence = glm::max(s.simTurbulence, 0.0f),
        .turbulenceSize = glm::max(s.simTurbulenceSize, 0.25f),
        .dissipation = glm::max(s.simDissipation, 0.0f),
        .damping = glm::max(s.simDamping, 0.0f),
        .expansionThinning = s.simExpansionThinning,
        .sourceMinCells = s.clipmapSourceMinCells,
        // The same condition as u_groundFog_inClipmap (the readers then draw the fog itself only outside the clipmap).
        .fogInClipmap = m_groundFogActive && s.simulate,
        .fogFill = fogFill,
        .fogVariation = s.groundFogVariation,
        .fogVariationSize = s.groundFogVariationSize,    });
    // The march's half-res images, on the first frame that needs them (a GPU wait, once per render size).
    if (m_sceneViewCount == 1 && s.enabled && (clipmap || s.groundFog) && m_smokePipeline.ensureImages())
        setHaveToRecordCommandBuffers(); // the apply's cached secondary

    if (!s.showBounds)
        return;
    for (uint32 slot = 0; slot < m_smokePipeline.getCascadeCount(); ++slot)
    {
        const SmokeVolumeInfo& info = m_smokePipeline.getInfo(slot);
        const glm::vec3 size = glm::vec3(m_smokePipeline.getCells()) * info.cellSize;
        const auto corner = [&](uint32 i) { return info.boxMin + size * glm::vec3(float(i & 1), float((i >> 1) & 1), float((i >> 2) & 1)); };
        for (uint32 i = 0; i < 8; ++i)
        for (uint32 axis = 0; axis < 3; ++axis)
        {
            if ((i & (1u << axis)) == 0)
                self().addDebugLine(corner(i), corner(i | (1u << axis)), 0xFFFFC040);
        }
    }
}

// ---- Ground clutter (ClutterPipeline; Procedural ClutterSystem) ----

// Every mesh's levels go into one vertex / index buffer (ClutterMeshGpu: each level's range; bounds from level 0).
void Renderer::setClutterAssets(oc::span<const RendererVKLayout::ClutterTypeGpu> types, oc::span<const ClutterMesh> meshes)
{
    using namespace RendererVKLayout;
    if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
        return;
    oc::vector<ClutterMeshGpu> meshGpu;
    oc::vector<ClutterVertexGpu> vertices;
    oc::vector<uint32> indices;
    for (const ClutterMesh& mesh : meshes)
    {
        ClutterMeshGpu& gpu = meshGpu.emplace_back();
        gpu = ClutterMeshGpu{};
        float height = 0.0f;
        for (const ClutterVertexGpu& v : mesh.vertices[0])
            height = glm::max(height, v.posAo.y);
        float radius = 0.0f;
        for (const ClutterVertexGpu& v : mesh.vertices[0])
            radius = glm::max(radius, glm::length(glm::vec3(v.posAo) - glm::vec3(0.0f, 0.5f * height, 0.0f)));
        gpu.bounds = glm::vec4(radius, height, 0.0f, 0.0f);
        for (uint32 lod = 0; lod < CLUTTER_LODS; ++lod)
        {
            // A missing coarser level reuses the finer one's range, so clutter_cull's LOD pick needs no
            // step-back over empty slots.
            if (mesh.indices[lod].empty())
            {
                if (lod > 0)
                    gpu.lods[lod] = gpu.lods[lod - 1];
                continue;
            }
            gpu.lods[lod] = glm::uvec4((uint32)indices.size(), (uint32)mesh.indices[lod].size(), (uint32)vertices.size(), 0u);
            vertices.insert(vertices.end(), mesh.vertices[lod].begin(), mesh.vertices[lod].end());
            indices.insert(indices.end(), mesh.indices[lod].begin(), mesh.indices[lod].end());
        }
    }
    m_clutterMaxRange = 0.0f;
    for (const ClutterTypeGpu& type : types)
        m_clutterMaxRange = glm::max(m_clutterMaxRange, type.shape.z);
    m_clutterPipeline.setAssets(types, meshGpu, vertices, indices);
    setHaveToRecordCommandBuffers(); // the draws bind the new buffers
}

void Renderer::setRiverWaterMap(glm::vec2 origin, oc::span<const float> heights)
{
    using namespace RendererVKLayout;
    m_riverWaterOrigin = origin;
    if (heights.size() == (size_t)RIVER_WATER_MAP_DIM * RIVER_WATER_MAP_DIM)
        m_riverWater.assign(heights.begin(), heights.end());
    else
        m_riverWater.clear();
    m_riverWaterDirty.fill(true);
}

// This slot's inland water map (its fence was waited), when this slot has not taken the current one.
void RendererState::uploadRiverWaterMap(uint32 frameIdx)
{
    using namespace RendererVKLayout;
    if (!m_riverWaterDirty[frameIdx] || !m_mappedRiverWaterMaps[frameIdx])
        return;
    m_riverWaterDirty[frameIdx] = false;
    RiverWaterMapGpu& map = *m_mappedRiverWaterMaps[frameIdx];
    map.origin = m_riverWaterOrigin;
    map.invTexel = 1.0f / RIVER_WATER_MAP_TEXEL;
    map.dim = m_riverWater.empty() ? 0u : RIVER_WATER_MAP_DIM;
    if (!m_riverWater.empty())
        memcpy(map.height, m_riverWater.data(), m_riverWater.size() * sizeof(float));
    m_riverWaterMaps[frameIdx].flushMappedMemory(m_riverWater.empty() ? offsetof(RiverWaterMapGpu, height) : sizeof(RiverWaterMapGpu));
}

void Renderer::setRiverMistSources(oc::span<const RendererVKLayout::RiverMistSourceGpu> sources)
{
    const size_t n = oc::min(sources.size(), (size_t)RendererVKLayout::MAX_RIVER_MIST_SOURCES);
    m_riverMist.assign(sources.begin(), sources.begin() + (ptrdiff_t)n);
    m_riverMistDirty.fill(true);
}

// This slot's river mist sources (its fence was waited), when this slot has not taken the current ones.
void RendererState::uploadRiverMist(uint32 frameIdx)
{
    using namespace RendererVKLayout;
    if (!m_riverMistDirty[frameIdx] || !m_mappedRiverMist[frameIdx])
        return;
    m_riverMistDirty[frameIdx] = false;
    RiverMistSourcesGpu& gpu = *m_mappedRiverMist[frameIdx];
    gpu.count = (uint32)m_riverMist.size();
    if (!m_riverMist.empty())
        memcpy(gpu.sources, m_riverMist.data(), m_riverMist.size() * sizeof(RiverMistSourceGpu));
    m_riverMistBuffers[frameIdx].flushMappedMemory(offsetof(RiverMistSourcesGpu, sources) + m_riverMist.size() * sizeof(RiverMistSourceGpu));
}

void Renderer::setClutterFloorMap(glm::vec2 centre, oc::span<const uint32> texels)
{
    constexpr size_t TEXELS = (size_t)RendererVKLayout::CLUTTER_FLOOR_DIM * RendererVKLayout::CLUTTER_FLOOR_DIM;
    m_clutterFloorCentre = centre;
    if (texels.size() == TEXELS)
        m_clutterFloor.assign(texels.begin(), texels.end());
    else
        m_clutterFloor.clear();
    m_clutterFloorDirty.fill(true);
}

float RendererState::clutterRange() const
{
    if (!clutterActive())
        return 0.0f;
    const uint32 maxHalf = (uint32)std::sqrt((float)RendererVKLayout::CLUTTER_MAX_PATCHES) / 2u - 1u; // (2 half + 1)^2 patches
    return glm::min(m_clutterMaxRange * glm::max(m_clutterParams.rangeScale, 0.0f), clutterPatchSize() * (float)maxHalf);
}

// This slot's clutter frame (its fence was waited): the patch grid around the camera, the counts the cull and the
// prefix read, the flower draws' index ranges - and the floor map, when this slot has not taken the current one.
void RendererState::uploadClutterFrame(uint32 frameIdx)
{
    using namespace RendererVKLayout;
    ClutterFrameGpu& frame = m_clutterPipeline.frame(frameIdx);
    frame.gridDim = 0;
    const float range = clutterRange();
    if (range > 0.0f && m_groundTableValid)
    {
        const float patchSize = clutterPatchSize();
        const int half = (int)std::ceil(range / patchSize);
        const glm::ivec2 camCell(glm::floor(glm::vec2(m_cameraPos.x, m_cameraPos.z) / patchSize));
        frame.gridOrigin = glm::vec2(camCell - glm::ivec2(half)) * patchSize;
        frame.gridDim = (uint32)(2 * half + 1);
        frame.patchSize = patchSize;
        frame.range = range;
    }
    frame.numTypes = m_clutterPipeline.numTypes();
    frame.numMeshes = m_clutterPipeline.numMeshes();
    for (uint32 bucket = 0; bucket < CLUTTER_FLOWER_BUCKETS; ++bucket)
        frame.flowerLods[bucket] = m_clutterPipeline.flowerLods()[bucket];
    const bool floorDirty = m_clutterFloorDirty[frameIdx];
    if (floorDirty)
    {
        m_clutterFloorDirty[frameIdx] = false;
        const float size = (float)CLUTTER_FLOOR_DIM * CLUTTER_FLOOR_TEXEL;
        frame.floorOrigin = m_clutterFloorCentre - 0.5f * size;
        frame.floorInvTexel = 1.0f / CLUTTER_FLOOR_TEXEL;
        frame.floorDim = m_clutterFloor.empty() ? 0u : CLUTTER_FLOOR_DIM;
        if (!m_clutterFloor.empty())
            memcpy(frame.floor, m_clutterFloor.data(), m_clutterFloor.size() * sizeof(uint32));
    }
    m_clutterPipeline.flushFrame(frameIdx, floorDirty);
}

OC_FWD_ATTACH_END
