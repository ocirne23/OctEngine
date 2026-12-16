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

// ---- Command buffer recording ----

vk::CommandBuffer RendererState::beginComputeSecondary(CommandBuffer& cb)
{
    vk::CommandBufferInheritanceInfo inheritance;
    return cb.begin(false, &inheritance);
}

vk::CommandBuffer RendererState::beginScenePassSecondary(uint32 frameIdx, CommandBuffer& cb, bool opaque)
{
    const SceneColor& sceneColor = m_perFrameData[frameIdx].sceneColor;
    vk::CommandBufferInheritanceInfo inheritance{ .renderPass = opaque ? sceneColor.getOpaqueRenderPass() : sceneColor.getRenderPass() };
    return cb.begin(false, &inheritance);
}

void RendererState::setFullViewport(vk::CommandBuffer vkCb) const
{
    const glm::ivec2 vpSize = m_renderRect.getSize();
    const vk::Viewport viewport{ .x = (float)m_renderRect.min.x, .y = (float)m_renderRect.max.y,
        .width = (float)vpSize.x, .height = -((float)vpSize.y), .minDepth = 0.0f, .maxDepth = 1.0f };
    const vk::Rect2D scissor{ .offset = vk::Offset2D{ 0, 0 }, .extent = renderExtent() };
    vkCb.setViewport(0, { viewport });
    vkCb.setScissor(0, { scissor });
}

void RendererState::recordIndirectCull(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);
    CommandBuffer& cb = frameData.indirectCullCommandBuffer;
    beginComputeSecondary(cb);
    IndirectCullComputePipeline::RecordParams cullParams
    {
        .descriptorSet = frameData.indirectCullPipelineDescriptorSet,
        .ubo = frameData.ubo,
        .inRenderNodeTransformsBuffer = instances.transforms,
        .inMeshInstancesBuffer = instances.meshInstances,
        .inMeshInstanceOffsetsBuffer = m_instanceOffsets.getBuffer(),
        .inMeshInfoBuffer = m_meshInfos.getBuffer(),
        .inFirstInstancesBuffer = instances.firstInstances,
        .inNodeStatesBuffer = instances.nodeStates,
        .inMeshLodGroupIdxBuffer = m_meshLods.getGroupIdxBuffer(),
        .inMeshLodGroupsBuffer = m_meshLods.getGroupsBuffer(),
        .lodLevelStateBuffer = m_meshLods.getStateBuffer(),
        .outLodStatsBuffer = frameData.lodStatsBuffer,
        .meshCountBuffer = instances.meshCount,
        .inPrevRenderNodeTransformsBuffer = m_instances.getPrevTransforms(),
        .inPrevNodeStatesBuffer = m_instances.getPrevNodeStates(),
        .treePiecesBuffer = treeCullPieces(),
        .treeTypesBuffer = treeCullTypes(),
        .treeListBuffer = treeCullList(frameIdx),
    };
    m_indirectCullComputePipeline.record(cb, frameIdx, cullParams);
    cb.end();
}


void RendererState::recordSkinning(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.skinningCommandBuffer;
    beginComputeSecondary(cb);
    SkinningComputePipeline::RecordParams params{
        .descriptorSet = frameData.skinningDescriptorSet,
        .vertexBuffer = Globals::meshDataManager.getVertexBuffer(),
        .skinningBuffer = Globals::meshDataManager.getSkinningBuffer(),
    };
    m_skinningComputePipeline.record(cb, frameIdx, params);
    cb.end();
}

void RendererState::recordOceanSim(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.oceanSimCommandBuffer;
    beginComputeSecondary(cb);
    const OceanSimulationPipeline::SprayParams spray{
        .particleCounters = &m_particlePipeline.getCountersBuffer(),
        .particleRequests = &m_particlePipeline.getSpawnRequestBuffer(),
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
    };
    m_oceanSimPipeline.record(cb, frameIdx, frameData.ubo, spray);
    cb.end();
}

void RendererState::recordTerrainWetness(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.terrainWetnessCommandBuffer;
    beginComputeSecondary(cb);
    const TerrainWetnessPipeline::RecordParams params{
        .ubo = &frameData.ubo,
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
        .oceanMapsView = m_oceanSimPipeline.getMapsView(),
        .oceanMapsSampler = m_oceanSimPipeline.getMapsSampler(),
        .riverWaterMap = &m_riverWaterMaps[frameIdx],
        .snowSiteTopView = m_snowSitePipeline.topView(),
        .snowSitePassView = m_snowSitePipeline.passView(),
        .snowSiteSampler = m_snowSitePipeline.sampler(),
    };
    m_terrainWetnessPipeline.record(cb, frameIdx, params);
    cb.end();
}

void RendererState::recordGrassCull(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.grassCullCommandBuffer;
    beginComputeSecondary(cb);
    const GrassPipeline::RecordParams params{
        .ubo = &frameData.ubo,
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
        .vertexBuffer = &Globals::meshDataManager.getVertexBuffer(),
        .clutterFrame = &m_clutterPipeline.frameBuffer(frameIdx),
        .noiseView = Globals::textureManager.getViewForDescriptor(m_terrain.getNoiseTexture()),
        .snowSiteTopView = m_snowSitePipeline.topView(),
        .snowSitePassView = m_snowSitePipeline.passView(),
        .snowSiteSampler = m_snowSitePipeline.sampler(),
    };
    m_grassPipeline.record(cb, frameIdx, params);
    cb.end();
}

void RendererState::recordClutterCull(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.clutterCullCommandBuffer;
    beginComputeSecondary(cb);
    const ClutterPipeline::RecordParams params{
        .ubo = &frameData.ubo,
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
        .vertexBuffer = &Globals::meshDataManager.getVertexBuffer(),
        .groundTable = &m_grassPipeline.frameBuffer(frameIdx),
    };
    m_clutterPipeline.record(cb, frameIdx, params);
    cb.end();
}

void RendererState::recordLightGrid(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    FrameSubmission::FrameSlot& submission = m_submission.slot(frameIdx);
    CommandBuffer& cb = frameData.lightGridCommandBuffer;
    beginComputeSecondary(cb);
    LightGridComputePipeline::RecordParams params
    {
        .descriptorSet = frameData.lightGridPipelineDescriptorSet,
        .ubo = frameData.ubo,
        .outLightGridBuffer = submission.lightGrids,
    };
    m_lightGridComputePipeline.record(cb, frameIdx, params);
    cb.end();
}

void RendererState::recordShadowCull(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);
    CommandBuffer& cb = frameData.shadowCullCommandBuffer;
    beginComputeSecondary(cb);

    ShadowCullComputePipeline::RecordParams params{
        .descriptorSet = frameData.shadowCullDescriptorSet,
        .ubo = frameData.ubo,
        .dispatchIndirectBuffer = m_indirectCullComputePipeline.getDispatchIndirectBuffer(frameIdx),
        .inRenderNodeTransformsBuffer = instances.transforms,
        .inMeshInstancesBuffer = instances.meshInstances,
        .inMeshInstanceOffsetsBuffer = m_instanceOffsets.getBuffer(),
        .inMeshInfoBuffer = m_meshInfos.getBuffer(),
        .inFirstInstancesBuffer = instances.firstInstances,
        .outMeshInstancesBuffer = m_indirectCullComputePipeline.getOutMeshInstancesBuffer(),
        .outIndirectCommandBuffer = m_indirectCullComputePipeline.getIndirectCommandBuffer(frameIdx),
        .inMaterialInfoBuffer = m_materials.getBuffer(),
        .inNodeStatesBuffer = instances.nodeStates,
        .inMeshLodGroupIdxBuffer = m_meshLods.getGroupIdxBuffer(),
        .inMeshLodGroupsBuffer = m_meshLods.getGroupsBuffer(),
        .meshCountBuffer = instances.meshCount,
        .treePiecesBuffer = treeCullPieces(),
        .treeTypesBuffer = treeCullTypes(),
        .treeListBuffer = treeCullList(frameIdx),
        .outVoxelCommandBuffer = m_indirectCullComputePipeline.getTreeVoxelCommandBuffer(frameIdx),
    };
    m_shadowCullComputePipeline.record(cb, frameIdx, params);
    cb.end();
}

void RendererState::recordShadowDraw(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    ShadowMap& shadowMap = m_shadowMap;
    vk::CommandBufferInheritanceInfo inheritance{ .renderPass = shadowMap.getRenderPass() };
    CommandBuffer& cb = frameData.shadowDrawCommandBuffer;
    vk::CommandBuffer vkCb = cb.begin(false, &inheritance);

    // All cascades render in one multiview render pass (gl_ViewIndex selects the layer).
    const vk::Extent2D shadowExtent{ shadowMap.getResolution(), shadowMap.getResolution() };
    const float shadowRes = (float)shadowMap.getResolution();
    const vk::Viewport viewport{ .x = 0.0f, .y = 0.0f, .width = shadowRes, .height = shadowRes, .minDepth = 0.0f, .maxDepth = 1.0f };
    const vk::Rect2D scissor{ .offset = vk::Offset2D{ 0, 0 }, .extent = shadowExtent };
    vkCb.setViewport(0, { viewport });
    vkCb.setScissor(0, { scissor });

    ShadowMapGraphicsPipeline::RecordParams params{
        .descriptorSet = frameData.shadowDrawDescriptorSet,
        .ubo = frameData.ubo,
        .meshInstanceBuffer = m_indirectCullComputePipeline.getOutMeshInstancesBuffer(),
        .vertexBuffer = Globals::meshDataManager.getVertexBuffer(),
        .indexBuffer = Globals::meshDataManager.getIndexBuffer(),
        .indirectCommandBuffer = m_indirectCullComputePipeline.getIndirectCommandBuffer(frameIdx),
        .drawCountBuffer = m_shadowCullComputePipeline.getDrawCountBuffer(frameIdx),
        .preprocessBuffer = m_staticMeshGraphicsPipeline.getOpaquePreprocessBuffer(frameIdx),
        .voxelCommandBuffer = m_indirectCullComputePipeline.getTreeVoxelCommandBuffer(frameIdx),
    };
    // Far shadow casters, recorded in the primary before the shadow cull (empty when off).
    const TreeVoxelFarPipeline::Draw farShadow = m_treeVoxelFar.getShadowDraw(frameIdx);
    params.farInstances = farShadow.instances;
    params.farCommands = farShadow.commands;
    params.farMaxDraws = TreeVoxelFarPipeline::MAX_BUCKETS;
    m_shadowMapGraphicsPipeline.record(cb, params);
    cb.end();
}

// ---- Near grass cascade (desktop only) ----
void RendererState::recordGrassNearShadow(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    ShadowMap& shadowMap = m_grassNearShadowMap;
    vk::CommandBufferInheritanceInfo inheritance{ .renderPass = shadowMap.getRenderPass() };
    CommandBuffer& cb = frameData.grassNearShadowCommandBuffer;
    vk::CommandBuffer vkCb = cb.begin(false, &inheritance);
    const float res = (float)shadowMap.getResolution();
    vkCb.setViewport(0, { vk::Viewport{ .x = 0.0f, .y = 0.0f, .width = res, .height = res, .minDepth = 0.0f, .maxDepth = 1.0f } });
    vkCb.setScissor(0, { vk::Rect2D{ .offset = vk::Offset2D{ 0, 0 }, .extent = vk::Extent2D{ shadowMap.getResolution(), shadowMap.getResolution() } } });
    const vk::ImageView noiseView = Globals::textureManager.getViewForDescriptor(m_terrain.getNoiseTexture());
    m_grassPipeline.recordNearShadow(cb, frameIdx, frameData.ubo, Globals::meshDataManager.getVertexBuffer(), noiseView);
    // Ground clutter in the same cascade (its draws are empty while off).
    m_clutterPipeline.recordNearShadow(cb, frameIdx, frameData.ubo, Globals::meshDataManager.getVertexBuffer(), noiseView);
    cb.end();
}

// ---- Snow site map ----
// Recorded after the GI step, on the site map's tick only (SnowShelter.md). The pre-scene readers see the previous window.
void RendererState::recordSnowSite(vk::CommandBuffer primary, uint32 frameIdx)
{
    m_snowSiteDue.clear();
    {
        const double now = Globals::time.getElapsedSec();
        const std::lock_guard<std::mutex> lock(m_snowSiteMutex);
        for (size_t i = 0; i < m_snowSitePending.size();)
        {
            const SnowSiteInvalidation& r = m_snowSitePending[i];
            if (m_snowSiteTick.active && r.due > now)
            {
                ++i;
                continue;
            }
            // Clip to the window the map holds; cells that scroll in are traced fresh.
            const glm::ivec2 winLo = m_snowSitePipeline.committedOrigin();
            const glm::ivec2 winHi = winLo + glm::ivec2((int)RendererVKLayout::SNOW_SITE_RES) - 1;
            const float texel = RendererVKLayout::SNOW_SITE_TEXEL;
            const glm::ivec2 lo = glm::max(glm::ivec2(glm::floor(r.minXZ / texel)), winLo);
            const glm::ivec2 hi = glm::min(glm::ivec2(glm::floor(r.maxXZ / texel)), winHi);
            if (m_snowSiteTick.active && m_snowSitePipeline.hasTrace() && lo.x <= hi.x && lo.y <= hi.y)
            {
                SnowSitePipeline::Invalidation rect{ lo, hi - lo + 1, r.bits };
                if (m_snowSiteDue.size() < RendererVKLayout::MAX_SNOW_SITE_INVALIDATIONS)
                    m_snowSiteDue.push_back(rect);
                else // over the cap: merge into the last rect
                {
                    SnowSitePipeline::Invalidation& last = m_snowSiteDue.back();
                    const glm::ivec2 lastHi = last.min + last.size;
                    last.min = glm::min(last.min, rect.min);
                    last.size = glm::max(lastHi, rect.min + rect.size) - last.min;
                    last.bits |= rect.bits;
                }
            }
            m_snowSitePending[i] = m_snowSitePending.back();
            m_snowSitePending.pop_back();
        }
    }
    if (!m_snowSiteDue.empty())
    {
        m_gpuProfiler.beginScope(primary, "Snow site invalidate");
        m_snowSitePipeline.recordInvalidate(primary, m_snowSiteDue);
        m_gpuProfiler.endScope(primary);
    }

    if (!m_snowSiteTick.tracing || !m_snowSitePipeline.isBuilt())
        return;
    const vk::AccelerationStructureKHR tlas = m_rt.accel().getTlas(frameIdx);
    if (!tlas)
        return;
    const SnowSitePipeline::RecordParams params{
        .tlas = tlas,
        .terrainRay = m_terrainRayFrames[frameIdx].getDeviceAddress(),
        .vertices = Globals::meshDataManager.getVertexBuffer().getBuffer(),
        .indices = Globals::meshDataManager.getIndexBuffer().getBuffer(),
        .meshInfos = m_meshInfos.getBuffer().getBuffer(),
        .instances = m_instances.slot(frameIdx).meshInstances.getBuffer(),
        .materials = m_materials.getBuffer().getBuffer(),
        .ubo = m_perFrameData[frameIdx].ubo.getBuffer(),
    };
    m_gpuProfiler.beginScope(primary, "Snow site");
    m_snowSitePipeline.record(primary, frameIdx, m_snowSiteTick, params); // commits the window; a skipped tick retries
    m_gpuProfiler.endScope(primary);
}

bool RendererState::snowCapsLive() const
{
    const WeatherSettings& w = Globals::settings.weather;
    return m_sceneViewCount == 1 && w.caps && w.snowDepth && snowActive() && m_snowSiteTick.active && m_snowSitePipeline.hasTrace();
}

// Desktop only. The caps prepare runs over the window the site map holds (SnowObjects.md).
void RendererState::recordSnowCaps(vk::CommandBuffer primary, uint32 frameIdx)
{
    if (!snowCapsLive())
    {
        m_snowCapPipeline.recordClear(primary, frameIdx);
        return;
    }
    const SnowCapPipeline::RecordParams params{
        .ubo = m_perFrameData[frameIdx].ubo.getBuffer(),
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
        .siteTopView = m_snowSitePipeline.topView(),
        .sitePassView = m_snowSitePipeline.passView(),
        .siteClassView = m_snowSitePipeline.classView(),
        .siteSampler = m_snowSitePipeline.sampler(),
        .deformCoarseView = m_snowDeformPipeline.coarseSampledView(),
        .siteOrigin = m_snowSitePipeline.committedOrigin(),
    };
    m_gpuProfiler.beginScope(primary, "Snow caps");
    m_snowCapPipeline.record(primary, frameIdx, params);
    m_gpuProfiler.endScope(primary);
}

// Inline in the primary before the culls and the scene: this frame's claimed stamps, and the maintenance on a window
// step (SnowTracks.md). It reads the site map from before this frame's trace.
void RendererState::recordSnowDeform(vk::CommandBuffer primary, uint32 frameIdx)
{
    if (!m_snowDeformTick.active)
        return;
    const SnowDeformPipeline::RecordParams params{
        .ubo = m_perFrameData[frameIdx].ubo.getBuffer(),
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
        .siteTopView = m_snowSitePipeline.topView(),
        .sitePassView = m_snowSitePipeline.passView(),
        .siteSampler = m_snowSitePipeline.sampler(),
        .deformers = m_submission.slot(frameIdx).snowDeformers.getDeviceAddress(),
        .deformerCount = m_submission.getSnowDeformerCount(),
    };
    m_gpuProfiler.beginScope(primary, "Snow tracks");
    m_snowDeformPipeline.record(primary, frameIdx, m_snowDeformTick, params); // commits the windows
    m_gpuProfiler.endScope(primary);
}

// After the GI step. The rain occlusion trace runs only when this frame's UBO asks for it (buildUboRainOcclusion), so the
// trace and the sim's shelter test agree. The particle sim then reads this frame's map.
void RendererState::recordRainAndParticleSim(vk::CommandBuffer primary, uint32 frameIdx)
{
    if (!m_particles.isEnabled())
        return;
    if (m_rainOcclusion.present && m_rainOcclusionPipeline.isActive())
        if (const vk::AccelerationStructureKHR tlas = m_rt.accel().getTlas(frameIdx))
        {
            m_gpuProfiler.beginScope(primary, "Rain occlusion");
            m_rainOcclusionPipeline.record(primary, frameIdx, tlas, m_rainOcclusion.viewProj, m_terrainRayFrames[frameIdx].getDeviceAddress());
            m_gpuProfiler.endScope(primary);
        }
    executeScoped(primary, "Particle sim", m_perFrameData[frameIdx].particleSimCommandBuffer.getCommandBuffer());
}

void RendererState::recordSceneOpaqueToSampled(vk::CommandBuffer cb, const SceneColor& sceneColor, uint32 eyeIndex)
{
    // The depth-writing scene stages are done: park depth in its sampled layout for the rest of the frame and the next;
    // the motion target goes to SHADER_READ_ONLY.
    const vk::ImageMemoryBarrier2 barriers[2]{
        {
            .srcStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
            .srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests
                | vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal,
            .newLayout = SCENE_DEPTH_SAMPLED_LAYOUT,
            .image = sceneColor.getDepthImage(),
            .subresourceRange = { vk::ImageAspectFlagBits::eDepth, 0, 1, eyeIndex, 1 },
        },
        {
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = sceneColor.getMotionImage(),
            .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, eyeIndex, 1 },
        },
    };
    cb.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 2, .pImageMemoryBarriers = barriers });
}

void RendererState::recordStaticMesh(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].staticMeshCommandBuffer;
    beginScenePassSecondary(frameIdx, cb, true);
    recordStaticMeshInto(cb, frameIdx, 0);
    cb.end();
}

void RendererState::recordStaticMeshLate(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].staticMeshLateCommandBuffer;
    beginScenePassSecondary(frameIdx, cb, true);
    recordStaticMeshLateInto(cb, frameIdx, 0);
    cb.end();
}

void RendererState::recordTreeVoxelMarch(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].treeVoxelMarchCommandBuffer;
    vk::CommandBufferInheritanceInfo inheritance{ .renderPass = m_perFrameData[frameIdx].sceneColor.getVoxelMarchRenderPass() };
    cb.begin(false, &inheritance);
    recordStaticMeshPhase(cb, frameIdx, 0, (int)StaticMeshGraphicsPipeline::RecordPhase::VoxelMarch);
    cb.end();
}

void RendererState::recordStaticMeshInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    recordStaticMeshPhase(cb, frameIdx, eyeIndex, (int)StaticMeshGraphicsPipeline::RecordPhase::Opaque);
}

void RendererState::recordStaticMeshLateInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    recordStaticMeshPhase(cb, frameIdx, eyeIndex, (int)StaticMeshGraphicsPipeline::RecordPhase::Late);
}

// One phase of the static mesh draws, into a command buffer inside that phase's render pass.
// Opaque writes the eye's descriptor set, so it records first.
void RendererState::recordStaticMeshPhase(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex, int phase)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);
    FrameSubmission::FrameSlot& submission = m_submission.slot(frameIdx);
    setFullViewport(cb.getCommandBuffer());
    GrassPipeline::Draw grassDraw = m_grassPipeline.getDraw(frameIdx);
    // Far ring slots (level-major) take the simple fragment shader; moving the split re-records.
    grassDraw.simpleFirst = grassRingLayout().firstSimpleLevel * RendererVKLayout::GRASS_RING_CELLS * RendererVKLayout::GRASS_RING_CELLS;
    const ClutterPipeline::Draw clutterDraw = m_clutterPipeline.getDraw(frameIdx);
    const TreeVoxelFarPipeline::Draw treeVoxelFarDraw = m_treeVoxelFar.getDraw(frameIdx);
    const SnowCapPipeline::Draw snowCapDraw = m_snowCapPipeline.getDraw(frameIdx);
    StaticMeshGraphicsPipeline::RecordParams drawParams
    {
        .descriptorSet = frameData.staticMeshPipelineDescriptorSet[eyeIndex],
        .ubo = frameData.ubo,
        .vertexBuffer = Globals::meshDataManager.getVertexBuffer(),
        .indexBuffer = Globals::meshDataManager.getIndexBuffer(),
        .materialInfoBuffer = m_materials.getBuffer(),
        .meshInstanceBuffer = m_indirectCullComputePipeline.getOutMeshInstancesBuffer(),
        .treeTypesBuffer = treeCullTypes(),
        .indirectCommandBuffer = m_indirectCullComputePipeline.getIndirectCommandBuffer(frameIdx),
        .transparentIndirectCommandBuffer = m_indirectCullComputePipeline.getTransparentIndirectCommandBuffer(frameIdx),
        .terrainTessCommandBuffer = m_indirectCullComputePipeline.getTerrainTessCommandBuffer(frameIdx),
        .terrainFilmCommandBuffer = m_indirectCullComputePipeline.getTerrainFilmCommandBuffer(frameIdx),
        .treeVoxelCommandBuffer = m_indirectCullComputePipeline.getTreeVoxelCommandBuffer(frameIdx),
        .drawCountBuffer = m_indirectCullComputePipeline.getDrawCountBuffer(frameIdx),
        .drawSky = Globals::settings.sky.enabled,
        .lightInfosBuffer = submission.lightInfos,
        .lightGridsBuffer = submission.lightGrids,
        .lightTableBuffer = submission.lightTable,
        .giGridDataBuffer = m_giProbePipeline.getGiGridDataBuffer(),
        .giVolume = m_giProbePipeline.getVolumeDescriptors(),
        .meshInfoBuffer = m_meshInfos.getBuffer(),
        .rtMeshInstancesBuffer = instances.meshInstances,
        .shadowMapView = m_shadowMap.getSampleView(),
        .shadowMapSampler = m_shadowMap.getSampler(),
        .shadowMapDepthSampler = m_shadowMap.getDepthSampler(),
        .grassNearShadowView = m_grassNearShadowMap.getSampleView(),
        .grassNearShadowSampler = m_grassNearShadowMap.getSampler(),
        .prevDepthView = m_perFrameData[(frameIdx + 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT].sceneColor.getDepthView(eyeIndex),
        .prevDepthSampler = frameData.sceneColor.getDepthSampler(),
        .oceanMapsView = m_oceanSimPipeline.getMapsView(),
        .oceanMapsSampler = m_oceanSimPipeline.getMapsSampler(),
        .viewIndex = RendererVKLayout::eyeToViewIndex(eyeIndex, m_sceneViewCount),
        // Desktop only (the draws are empty while each is off).
        .grass = m_sceneViewCount == 1 ? &grassDraw : nullptr,
        .clutter = m_sceneViewCount == 1 ? &clutterDraw : nullptr,
        .treeVoxelFar = m_sceneViewCount == 1 ? &treeVoxelFarDraw : nullptr,
        .snowCaps = m_sceneViewCount == 1 ? &snowCapDraw : nullptr,
        .voxelHitView = frameData.sceneColor.getVoxelHitView(),
        .voxelHitSampler = frameData.sceneColor.getDepthSampler(), // nearest: integer target
    };
    m_staticMeshGraphicsPipeline.record(cb, frameIdx, drawParams, (StaticMeshGraphicsPipeline::RecordPhase)phase);
}

// ---- Tree voxel march pass ----
// Begun and ended in the primary (a secondary cannot begin it). inlineCb (VR) gets the draws; null (desktop) executes the cached secondary.
void RendererState::recordTreeVoxelMarchPass(vk::CommandBuffer vkPrimary, uint32 frameIdx, uint32 eyeIndex, CommandBuffer* inlineCb)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    const SceneColor& sceneColor = frameData.sceneColor;
    // [0] the hit target: 0 = no voxel tree. [1] the depth: loaded.
    const oc::array<vk::ClearValue, 2> clears{ vk::ClearColorValue{ std::array<uint32, 4>{ 0u, 0u, 0u, 0u } }, vk::ClearDepthStencilValue{ 0.0f, 0 } };
    const vk::RenderPassBeginInfo begin{
        .renderPass = sceneColor.getVoxelMarchRenderPass(),
        .framebuffer = sceneColor.getVoxelMarchFramebuffer(eyeIndex),
        .renderArea = vk::Rect2D{ .offset = vk::Offset2D{ m_renderRect.min.x, m_renderRect.min.y },
            .extent = vk::Extent2D{ sceneColor.getWidth() - m_renderRect.min.x, sceneColor.getHeight() - m_renderRect.min.y } },
        .clearValueCount = (uint32)clears.size(),
        .pClearValues = clears.data(),
    };
    m_gpuProfiler.beginScope(vkPrimary, "Tree voxel march");
    vkPrimary.beginRenderPass(begin, inlineCb ? vk::SubpassContents::eInline : vk::SubpassContents::eSecondaryCommandBuffers);
    if (inlineCb)
        recordStaticMeshPhase(*inlineCb, frameIdx, eyeIndex, (int)StaticMeshGraphicsPipeline::RecordPhase::VoxelMarch);
    else
    {
        const vk::CommandBuffer marchCb = frameData.treeVoxelMarchCommandBuffer.getCommandBuffer();
        vkPrimary.executeCommands(1, &marchCb);
    }
    vkPrimary.endRenderPass();
    m_gpuProfiler.endScope(vkPrimary);
}

// AO trace and denoise for one eye (compute, no render pass). Runs after the depth-writing scene stages; next frame's forward pass reads the AO.
void RendererState::recordAOInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);
    const vk::AccelerationStructureKHR tlas = m_rt.accel().getTlas(frameIdx);
    if (!m_rtParams.enabled || m_meshInfos.count() == 0 || !tlas) // RT off: tlas is stale, don't trace it
        return;
    const uint32 prevFrameIdx = (frameIdx + 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT;
    RTAOPipeline::RecordParams aoParams{
        .ubo = frameData.ubo,
        .sceneDepthView = frameData.sceneColor.getDepthView(eyeIndex),
        .prevSceneDepthView = m_perFrameData[prevFrameIdx].sceneColor.getDepthView(eyeIndex),
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .motionView = frameData.sceneColor.getMotionView(eyeIndex),
        .tlas = tlas,
        .vertexBuffer = Globals::meshDataManager.getVertexBuffer(),
        .indexBuffer = Globals::meshDataManager.getIndexBuffer(),
        .meshInfos = m_meshInfos.getBuffer(),
        .meshInstances = instances.meshInstances,
        .materialInfos = m_materials.getBuffer(),
    };
    m_rtaoPipeline.record(cb, frameIdx, eyeIndex, aoParams);
}

// Fog apply draw for one eye, inside the eye's scene-colour render pass.
void RendererState::recordFogApplyInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    vk::CommandBuffer vkCb = cb.getCommandBuffer();
    const vk::Extent2D extent = renderExtent();
    const glm::ivec2 vpMin = m_renderRect.min;
    const glm::ivec2 vpSize = m_renderRect.getSize();
    vkCb.setViewport(0, vk::Viewport{ .x = 0.0f, .y = 0.0f, .width = (float)extent.width, .height = (float)extent.height, .minDepth = 0.0f, .maxDepth = 1.0f });
    vkCb.setScissor(0, vk::Rect2D{ .offset = vk::Offset2D{ vpMin.x, vpMin.y }, .extent = vk::Extent2D{ (uint32)vpSize.x, (uint32)vpSize.y } });
    VolumetricFogPipeline::ApplyParams params{
        .ubo = frameData.ubo,
        .giGridDataBuffer = m_giProbePipeline.getGiGridDataBuffer(),
        .giVolume = m_giProbePipeline.getVolumeDescriptors(),
        .sceneDepthView = frameData.sceneColor.getDepthView(eyeIndex),
        .sceneDepthLayout = SCENE_DEPTH_SAMPLED_LAYOUT, // also this stage's read-only depth attachment
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .cloudColorView = m_cloudPipeline.getAccumColorView(frameIdx, eyeIndex),
        .cloudDepthView = m_cloudPipeline.getAccumDepthView(frameIdx, eyeIndex),
        .cloudSampler = m_cloudPipeline.getLinearSampler(),
        .cloudShadowView = m_cloudPipeline.getShadowView(),
        .cloudShadowSampler = m_cloudPipeline.getShadowSampler(),
        .farTreesColorView = m_treeVolume.getOutView(frameIdx), // desktop only: VR never sets the UBO flag
        .farTreesDepthView = m_treeVolume.getOutDepthView(frameIdx),
        .farTreesSampler = m_treeVolume.getSampler(),
    };
    m_volumetricFogPipeline.recordApply(cb, frameIdx, eyeIndex, params);
}

// Cloud march and temporal for one eye (compute). Runs after the depth-writing stages; the "Cloud apply" stage composites it.
void RendererState::recordCloudsInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CloudPipeline::RecordParams params{
        .ubo = frameData.ubo,
        .sceneDepthView = frameData.sceneColor.getDepthView(eyeIndex),
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .skyMapView = m_giProbePipeline.getSkyMapView(),
        .skyMapSampler = m_giProbePipeline.getSkyMapSampler(),
    };
    m_cloudPipeline.record(cb, frameIdx, eyeIndex, params);
}

// Desktop: the march and temporal phases as two cached secondaries.
void RendererState::recordClouds(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    const CloudPipeline::RecordParams params{
        .ubo = frameData.ubo,
        .sceneDepthView = frameData.sceneColor.getDepthView(0),
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .skyMapView = m_giProbePipeline.getSkyMapView(),
        .skyMapSampler = m_giProbePipeline.getSkyMapSampler(),
    };
    static_assert(CloudPipeline::NUM_PHASES == 2, "PerFrameData::cloudCommandBuffers holds one secondary per phase");
    for (uint32 phase = 0; phase < CloudPipeline::NUM_PHASES; ++phase)
    {
        CommandBuffer& cb = frameData.cloudCommandBuffers[phase];
        beginComputeSecondary(cb);
        m_cloudPipeline.recordPhase(cb, frameIdx, 0, params, phase);
        cb.end();
    }
}

// Cloud apply draw for one eye, inside the eye's scene-colour render pass.
void RendererState::recordCloudApplyInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    vk::CommandBuffer vkCb = cb.getCommandBuffer();
    const vk::Extent2D extent = renderExtent();
    const glm::ivec2 vpMin = m_renderRect.min;
    const glm::ivec2 vpSize = m_renderRect.getSize();
    vkCb.setViewport(0, vk::Viewport{ .x = 0.0f, .y = 0.0f, .width = (float)extent.width, .height = (float)extent.height, .minDepth = 0.0f, .maxDepth = 1.0f });
    vkCb.setScissor(0, vk::Rect2D{ .offset = vk::Offset2D{ vpMin.x, vpMin.y }, .extent = vk::Extent2D{ (uint32)vpSize.x, (uint32)vpSize.y } });
    CloudPipeline::ApplyParams params{
        .ubo = frameData.ubo,
        .sceneDepthView = frameData.sceneColor.getDepthView(eyeIndex),
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .farTreesColorView = m_treeVolume.getOutView(frameIdx), // desktop only: VR never sets the UBO flag
        .farTreesDepthView = m_treeVolume.getOutDepthView(frameIdx),
        .farTreesSampler = m_treeVolume.getSampler(),
    };
    m_cloudPipeline.recordApply(cb, frameIdx, eyeIndex, params);
}

// Smoke apply (desktop). Empty while the pipeline has no images; ensureImages invalidates when it makes them.
void RendererState::recordSmokeApply(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.smokeApplyCommandBuffer;
    vk::CommandBuffer vkCb = beginScenePassSecondary(frameIdx, cb);
    if (m_smokePipeline.hasImages())
    {
        const vk::Extent2D extent = renderExtent();
        const glm::ivec2 vpMin = m_renderRect.min;
        const glm::ivec2 vpSize = m_renderRect.getSize();
        vkCb.setViewport(0, vk::Viewport{ .x = 0.0f, .y = 0.0f, .width = (float)extent.width, .height = (float)extent.height, .minDepth = 0.0f, .maxDepth = 1.0f });
        vkCb.setScissor(0, vk::Rect2D{ .offset = vk::Offset2D{ vpMin.x, vpMin.y }, .extent = vk::Extent2D{ (uint32)vpSize.x, (uint32)vpSize.y } });
        const SmokePipeline::ApplyParams params{
            .ubo = frameData.ubo,
            .sceneDepthView = frameData.sceneColor.getDepthView(0),
            .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
            .fogIntegratedView = m_volumetricFogPipeline.getIntegratedView(frameIdx),
            .fogAerialView = m_volumetricFogPipeline.getAerialView(frameIdx),
            .fogSampler = m_volumetricFogPipeline.getSampler(),
        };
        m_smokePipeline.recordApply(cb, frameIdx, params);
    }
    cb.end();
}

void RendererState::recordCloudApply(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].cloudApplyCommandBuffer;
    beginScenePassSecondary(frameIdx, cb);
    recordCloudApplyInto(cb, frameIdx, 0);
    cb.end();
}

// TAA resolve for one eye (compute, no render pass).
void RendererState::recordTaaInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    SceneColor& sceneColor = frameData.sceneColor;
    const uint32 prevFrameIdx = (frameIdx + 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT;
    TaaPipeline::RecordParams taaParams{
        .ubo = frameData.ubo,
        .currentColorView = sceneColor.getColorLayerView(eyeIndex),
        .currentColorSampler = sceneColor.getSampler(),
        .sceneDepthView = sceneColor.getDepthView(eyeIndex),
        .prevSceneDepthView = m_perFrameData[prevFrameIdx].sceneColor.getDepthView(eyeIndex),
        .sceneDepthSampler = sceneColor.getDepthSampler(),
        .motionView = sceneColor.getMotionView(eyeIndex),
        .mbVelocityView = m_motionBlurPipeline.getVelocityView(), // bound, not written: no motion blur in VR
        .mbSubTileView = m_motionBlurPipeline.getSubTileView(),
    };
    m_taaPipeline.record(cb, frameIdx, eyeIndex, taaParams);
}

void RendererState::recordGiProbeDebug(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.giProbeDebugCommandBuffer;
    setFullViewport(beginScenePassSecondary(frameIdx, cb, true)); // depth-writing: the opaque family
    m_giProbePipeline.recordDebugDraw(cb, frameIdx, frameData.ubo);
    cb.end();
}

void RendererState::recordDebugLines(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.debugLineCommandBuffer;
    setFullViewport(beginScenePassSecondary(frameIdx, cb));
    m_debugLinePipeline.record(cb, frameIdx, frameData.ubo);
    cb.end();
}

// Particle GPU sim (begin/emit/simulate compute chain), a secondary outside any render pass. Runs after the GI step and
// the rain occlusion trace. Reads LAST frame's depth for collision.
void RendererState::recordParticleSim(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.particleSimCommandBuffer;
    beginComputeSecondary(cb);
    const uint32 prevFrameIdx = (frameIdx + 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT;
    ParticlePipeline::SimParams simParams{
        .ubo = frameData.ubo,
        .prevDepthView = m_perFrameData[prevFrameIdx].sceneColor.getDepthView(),
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .rainOcclusionView = m_rainOcclusionPipeline.getView(),
        .rainOcclusionSampler = m_rainOcclusionPipeline.getSampler(),
        .oceanMapsView = m_oceanSimPipeline.getMapsView(),
        .oceanMapsSampler = m_oceanSimPipeline.getMapsSampler(),
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
        .riverMistSources = &m_riverMistBuffers[frameIdx],
    };
    m_particlePipeline.recordSim(cb, frameIdx, simParams);
    cb.end();
}

// Particle billboard draw for one eye, inside the scene-colour render pass after the cloud and fog apply.
void RendererState::recordParticlesInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    FrameSubmission::FrameSlot& submission = m_submission.slot(frameIdx);
    setFullViewport(cb.getCommandBuffer());
    ParticlePipeline::DrawParams drawParams{
        .ubo = frameData.ubo,
        .giGridDataBuffer = m_giProbePipeline.getGiGridDataBuffer(),
        .giVolume = m_giProbePipeline.getVolumeDescriptors(),
        .sceneDepthView = frameData.sceneColor.getDepthView(eyeIndex),
        .sceneDepthLayout = SCENE_DEPTH_SAMPLED_LAYOUT, // also this stage's read-only depth attachment
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .terrainView = m_terrain.getHeightMap().getView(),
        .terrainSampler = m_terrain.getHeightMap().getSampler(),
        .lightInfosBuffer = &submission.lightInfos,
        .lightGridsBuffer = &submission.lightGrids,
        .lightTableBuffer = &submission.lightTable,
        .cloudShadowView = m_cloudPipeline.getShadowView(),
        .cloudShadowSampler = m_cloudPipeline.getShadowSampler(),
        .fogIntegratedView = m_volumetricFogPipeline.getIntegratedView(frameIdx),
        .fogAerialView = m_volumetricFogPipeline.getAerialView(frameIdx),
        .fogSampler = m_volumetricFogPipeline.getSampler(),
    };
    m_particlePipeline.recordDraw(cb, frameIdx, eyeIndex, drawParams);
}

void RendererState::recordParticles(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].particleCommandBuffer;
    beginScenePassSecondary(frameIdx, cb);
    recordParticlesInto(cb, frameIdx, 0);
    cb.end();
}

// Projected decal draw for one eye, inside the scene-colour render pass after the opaque forward draw.
void RendererState::recordDecalsInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    setFullViewport(cb.getCommandBuffer());
    DecalPipeline::DrawParams drawParams{
        .ubo = frameData.ubo,
        .giGridDataBuffer = m_giProbePipeline.getGiGridDataBuffer(),
        .giVolume = m_giProbePipeline.getVolumeDescriptors(),
        .sceneDepthView = frameData.sceneColor.getDepthView(eyeIndex),
        .sceneDepthLayout = SCENE_DEPTH_SAMPLED_LAYOUT, // also this stage's read-only depth attachment
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .cloudShadowView = m_cloudPipeline.getShadowView(),
        .cloudShadowSampler = m_cloudPipeline.getShadowSampler(),
    };
    m_decalPipeline.recordDraw(cb, frameIdx, eyeIndex, drawParams);
}

void RendererState::recordDecals(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].decalCommandBuffer;
    beginScenePassSecondary(frameIdx, cb);
    recordDecalsInto(cb, frameIdx, 0);
    cb.end();
}

// Forcefield shell draw for one eye, inside the scene-colour render pass after the debug overlays.
// part picks the proxy draw or the union march; VR records Both.
void RendererState::recordForceFieldInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex,
    ForceFieldPipeline::EDrawPart part)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    setFullViewport(cb.getCommandBuffer());
    ForceFieldPipeline::DrawParams drawParams{
        .ubo = frameData.ubo,
        .sceneDepthView = frameData.sceneColor.getDepthView(eyeIndex),
        .sceneDepthLayout = SCENE_DEPTH_SAMPLED_LAYOUT, // also this stage's read-only depth attachment
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
    };
    m_forceFieldPipeline.recordDraw(cb, frameIdx, eyeIndex, drawParams, part);
}

void RendererState::recordForceShells(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].forceFieldCommandBuffer;
    beginScenePassSecondary(frameIdx, cb);
    recordForceFieldInto(cb, frameIdx, 0, ForceFieldPipeline::EDrawPart::Proxies);
    cb.end();
}

void RendererState::recordForceUnion(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].forceUnionCommandBuffer;
    beginScenePassSecondary(frameIdx, cb);
    recordForceFieldInto(cb, frameIdx, 0, ForceFieldPipeline::EDrawPart::UnionMarch);
    cb.end();
}

// Force grid build and per-emitter dispatches, outside any render pass. Mapped indirect buffers: emitter changes never re-record.
void RendererState::recordForceCompute(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.forceComputeCommandBuffer;
    beginComputeSecondary(cb);
    m_forceFieldPipeline.recordCompute(cb, frameIdx, frameData.ubo);
    cb.end();
}

// ---- Force union march ----
// The interval pass and the half-res march, each in its own render pass begun in the primary (a secondary cannot begin one).
// The "Force union blend" stage upsamples the result into scene colour. Cached; viewport and scissor are halved to match the
// targets (the FS maps uv back with x2). Both read THIS frame's depth, so they run after the depth-writing stages.
void RendererState::recordForceMarch(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    const bool halfRes = m_forceFieldPipeline.getUnionHalfRes();
    const float vpScale = halfRes ? 0.5f : 1.0f;
    const glm::ivec2 vpSize = m_renderRect.getSize();
    const vk::Viewport marchViewport{ .x = (float)m_renderRect.min.x * vpScale, .y = (float)m_renderRect.max.y * vpScale,
        .width = (float)vpSize.x * vpScale, .height = -((float)vpSize.y * vpScale), .minDepth = 0.0f, .maxDepth = 1.0f };
    const vk::Extent2D fullExtent = renderExtent();
    const vk::Rect2D marchScissor{ .offset = vk::Offset2D{ 0, 0 },
        .extent = halfRes ? vk::Extent2D{ glm::max(fullExtent.width / 2u, 1u), glm::max(fullExtent.height / 2u, 1u) } : fullExtent };
    vk::CommandBufferInheritanceInfo intervalInheritance{ .renderPass = m_forceFieldPipeline.getIntervalRenderPass(), .framebuffer = m_forceFieldPipeline.getIntervalFramebuffer() };
    CommandBuffer& intervalCb = frameData.forceIntervalCommandBuffer;
    intervalCb.begin(false, &intervalInheritance);
    m_forceFieldPipeline.recordIntervalDraw(intervalCb, frameIdx, frameData.ubo, marchViewport, marchScissor);
    intervalCb.end();
    if (halfRes) // full-res mode has no march target
    {
        vk::CommandBufferInheritanceInfo marchInheritance{ .renderPass = m_forceFieldPipeline.getMarchRenderPass(), .framebuffer = m_forceFieldPipeline.getMarchFramebuffer() };
        CommandBuffer& marchCb = frameData.forceMarchCommandBuffer;
        marchCb.begin(false, &marchInheritance);
        m_forceFieldPipeline.recordUnionMarchDraw(marchCb, frameIdx, frameData.ubo,
            marchViewport, marchScissor, frameData.sceneColor.getDepthView(0), frameData.sceneColor.getDepthSampler());
        marchCb.end();
    }
}

void RendererState::recordAO(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);
    // One secondary per phase, all begun and ended: an unused phase (RT off, blur off) stays empty.
    for (CommandBuffer& cb : frameData.aoCommandBuffers)
        beginComputeSecondary(cb);
    const vk::AccelerationStructureKHR tlas = m_rt.accel().getTlas(frameIdx);
    if (m_rtParams.enabled && m_rtaoParams.enabled && m_meshInfos.count() > 0 && tlas)
    {
        const uint32 prevFrameIdx = (frameIdx + 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT;
        RTAOPipeline::RecordParams aoParams{
            .ubo = frameData.ubo,
            .sceneDepthView = frameData.sceneColor.getDepthView(),
            .prevSceneDepthView = m_perFrameData[prevFrameIdx].sceneColor.getDepthView(),
            .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
            .motionView = frameData.sceneColor.getMotionView(0),
            .tlas = tlas,
            .vertexBuffer = Globals::meshDataManager.getVertexBuffer(),
            .indexBuffer = Globals::meshDataManager.getIndexBuffer(),
            .meshInfos = m_meshInfos.getBuffer(),
            .meshInstances = instances.meshInstances,
            .materialInfos = m_materials.getBuffer(),
        };
        for (uint32 phase = 0; phase < m_rtaoPipeline.numPhases(); ++phase)
            m_rtaoPipeline.recordPhase(frameData.aoCommandBuffers[phase], frameIdx, 0, aoParams, phase);
    }
    for (CommandBuffer& cb : frameData.aoCommandBuffers)
        cb.end();
}

void RendererState::recordVolumetricFog(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    FrameSubmission::FrameSlot& submission = m_submission.slot(frameIdx);
    CommandBuffer& cb = frameData.volumetricFogCommandBuffer;
    beginComputeSecondary(cb);
    const vk::AccelerationStructureKHR tlas = m_rt.accel().getTlas(frameIdx);
    if (m_rtParams.enabled && m_meshInfos.count() > 0 && tlas)
    {
        VolumetricFogPipeline::RecordParams params{
            .ubo = frameData.ubo,
            .lightInfosBuffer = submission.lightInfos,
            .lightGridsBuffer = submission.lightGrids,
            .lightTableBuffer = submission.lightTable,
            .fogVolumesBuffer = submission.fogVolumes,
            .giGridDataBuffer = m_giProbePipeline.getGiGridDataBuffer(),
            .giVolume = m_giProbePipeline.getVolumeDescriptors(),
            .shadowMapView = m_shadowMap.getSampleView(),
            .shadowMapSampler = m_shadowMap.getSampler(),
            .oceanMapsView = m_oceanSimPipeline.getMapsView(),
            .oceanMapsSampler = m_oceanSimPipeline.getMapsSampler(),
            .tlas = tlas,
            .cloudShadowView = m_cloudPipeline.getShadowView(),
            .cloudShadowSampler = m_cloudPipeline.getShadowSampler(),
            .riverWaterMap = m_riverWaterMaps[frameIdx],
        };
        m_volumetricFogPipeline.record(cb, frameIdx, params);
    }
    cb.end();
}

void RendererState::recordFogApply(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.fogApplyCommandBuffer;
    vk::CommandBuffer vkCb = beginScenePassSecondary(frameIdx, cb);

    // Fullscreen triangle, scissored to the viewport.
    const vk::Extent2D extent = renderExtent();
    const glm::ivec2 vpMin = m_renderRect.min;
    const glm::ivec2 vpSize = m_renderRect.getSize();
    vkCb.setViewport(0, vk::Viewport{ .x = 0.0f, .y = 0.0f, .width = (float)extent.width, .height = (float)extent.height, .minDepth = 0.0f, .maxDepth = 1.0f });
    vkCb.setScissor(0, vk::Rect2D{ .offset = vk::Offset2D{ vpMin.x, vpMin.y }, .extent = vk::Extent2D{ (uint32)vpSize.x, (uint32)vpSize.y } });

    VolumetricFogPipeline::ApplyParams params{
        .ubo = frameData.ubo,
        .giGridDataBuffer = m_giProbePipeline.getGiGridDataBuffer(),
        .giVolume = m_giProbePipeline.getVolumeDescriptors(),
        .sceneDepthView = frameData.sceneColor.getDepthView(),
        .sceneDepthLayout = SCENE_DEPTH_SAMPLED_LAYOUT, // also this stage's read-only depth attachment
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .cloudColorView = m_cloudPipeline.getAccumColorView(frameIdx, 0),
        .cloudDepthView = m_cloudPipeline.getAccumDepthView(frameIdx, 0),
        .cloudSampler = m_cloudPipeline.getLinearSampler(),
        .cloudShadowView = m_cloudPipeline.getShadowView(),
        .cloudShadowSampler = m_cloudPipeline.getShadowSampler(),
        .farTreesColorView = m_treeVolume.getOutView(frameIdx),
        .farTreesDepthView = m_treeVolume.getOutDepthView(frameIdx),
        .farTreesSampler = m_treeVolume.getSampler(),
    };
    m_volumetricFogPipeline.recordApply(cb, frameIdx, 0, params);
    cb.end();
}

// The beam cards (BeamCardPipeline) for one eye, inside the eye's scene-colour render pass.
void RendererState::recordBeamCardsInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    setFullViewport(cb.getCommandBuffer());
    const BeamCardPipeline::RecordParams params{
        .ubo = frameData.ubo,
        .sceneDepthView = frameData.sceneColor.getDepthView(eyeIndex),
        .sceneDepthLayout = SCENE_DEPTH_SAMPLED_LAYOUT, // also this stage's read-only depth attachment
        .sceneDepthSampler = frameData.sceneColor.getDepthSampler(),
        .cloudColorView = m_cloudPipeline.getAccumColorView(frameIdx, eyeIndex),
        .cloudDepthView = m_cloudPipeline.getAccumDepthView(frameIdx, eyeIndex),
        .cloudSampler = m_cloudPipeline.getLinearSampler(),
    };
    m_beamCardPipeline.record(cb, frameIdx, eyeIndex, params);
}

void RendererState::recordBeamCards(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].beamCardCommandBuffer;
    beginScenePassSecondary(frameIdx, cb);
    recordBeamCardsInto(cb, frameIdx, 0);
    cb.end();
}

void RendererState::recordTaa(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    SceneColor& sceneColor = frameData.sceneColor;
    CommandBuffer& cb = frameData.taaCommandBuffer;
    beginComputeSecondary(cb);
    const uint32 prevFrameIdx = (frameIdx + 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT;
    TaaPipeline::RecordParams taaParams{
        .ubo = frameData.ubo,
        .currentColorView = sceneColor.getColorView(),
        .currentColorSampler = sceneColor.getSampler(),
        .sceneDepthView = sceneColor.getDepthView(),
        .prevSceneDepthView = m_perFrameData[prevFrameIdx].sceneColor.getDepthView(),
        .sceneDepthSampler = sceneColor.getDepthSampler(),
        .motionView = sceneColor.getMotionView(0),
        // The fused motion blur: TAA writes its velocity + sub-tiles.
        .mbVelocityView = m_motionBlurPipeline.getVelocityView(),
        .mbSubTileView = m_motionBlurPipeline.getSubTileView(),
        .mbEnabled = motionBlurEnabled(),
    };
    m_taaPipeline.record(cb, frameIdx, 0, taaParams);
    cb.end();
}

void RendererState::recordDlss(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.dlssCommandBuffer;
    beginComputeSecondary(cb);
    const DlssPipeline::RecordParams params{
        .ubo = frameData.ubo,
        .sceneDepthView = frameData.sceneColor.getDepthView(),
        .motionView = frameData.sceneColor.getMotionView(0),
        .sceneColorView = frameData.sceneColor.getColorLayerView(0),
        .renderOrigin = m_renderRect.min,
        .renderSize = m_renderRect.getSize(),
        // Fused motion blur (off while upscaling, DLAA only): writes velocity and sub-tiles, as TAA does.
        .mbVelocityView = m_motionBlurPipeline.getVelocityView(),
        .mbSubTileView = m_motionBlurPipeline.getSubTileView(),
        .mbEnabled = motionBlurEnabled(),
    };
    m_dlssPipeline.record(cb, frameIdx, params);
    cb.end();
}

// DLSS resolve, in the primary (Streamline records straight into it, every frame). Writes the motion vectors, then upscales
// into TAA's resolved image, which the post chain reads as if TAA had written it.
void RendererState::recordDlssEvaluate(uint32 frameIdx, vk::CommandBuffer primary)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    const SceneColor& sceneColor = frameData.sceneColor;
    executeScoped(primary, "DLSS mvec", frameData.dlssCommandBuffer.getCommandBuffer());
    m_gpuProfiler.beginScope(primary, "DLSS");
    m_taaPipeline.beginExternalWrite(primary, frameIdx);

    // Skip the upscale (and reset) when the viewport leaves the swapchain or a size is under NGX's minimum: NGX fails on
    // those, and slEvaluateFeature still returns OK.
    const vk::Extent2D swapExtent = m_swapChain.getLayout().extent;
    const glm::ivec2 minDlss((int)Streamline::MIN_DLSS_SIZE);
    if (glm::any(glm::lessThan(m_viewportRect.min, glm::ivec2(0)))
        || m_viewportRect.max.x > (int)swapExtent.width || m_viewportRect.max.y > (int)swapExtent.height
        || glm::any(glm::lessThan(m_viewportRect.getSize(), minDlss)) || glm::any(glm::lessThan(m_renderRect.getSize(), minDlss)))
    {
        m_dlssReset = true;
        TaaPipeline::endExternalWrite(primary);
        m_gpuProfiler.endScope(primary);
        return;
    }

    const glm::uvec2 renderTarget(sceneColor.getWidth(), sceneColor.getHeight());
    const glm::uvec2 renderSize(m_renderRect.getSize());
    // Jitter in render pixels, y down (the viewport's y flip). The opposite sign on either axis wobbles the image.
    const glm::vec2 jitterNdc(m_taaJitter);
    const glm::vec2 jitterPx(jitterNdc.x * (float)renderSize.x * 0.5f, -jitterNdc.y * (float)renderSize.y * 0.5f);

    // NGX output subrects are never enabled: DLSS writes at (0, 0). A viewport at the origin resolves directly; elsewhere
    // one copy moves DLSS's output into place.
    const bool direct = m_viewportRect.min == glm::ivec2(0);
    const Streamline::Image resolved{ .image = m_taaPipeline.getResolvedImage(frameIdx), .view = m_taaPipeline.getResolvedView(frameIdx, 0),
        .layout = vk::ImageLayout::eGeneral, .format = TaaPipeline::RESOLVED_FORMAT,
        .size = glm::uvec2(m_taaPipeline.getWidth(), m_taaPipeline.getHeight()), .usage = TaaPipeline::RESOLVED_USAGE };
    if (!direct)
        m_dlssPipeline.beginOutputWrite(primary);

    const Camera& camera = m_frameCamera;
    const glm::mat4 cameraToWorld = glm::inverse(camera.viewMatrix);
    const glm::ivec2 outputSize = m_viewportRect.getSize();
    const Streamline::DlssFrame frame{
        .mode = m_dlssMode,
        .preset = m_dlssParams.preset == 0 ? 0 : 9 + m_dlssParams.preset, // J = 10 ... M = 13 (sl::DLSSPreset)
        .frameIndex = m_frameCounter,
        .colorIn = { .image = sceneColor.getColorImage(), .view = sceneColor.getColorLayerView(0), .layout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .format = RendererVKLayout::SCENE_COLOR_FORMAT, .size = renderTarget, .usage = SceneColor::COLOR_USAGE },
        .colorOut = direct ? resolved : m_dlssPipeline.getOutputImage(),
        .depth = { .image = sceneColor.getDepthImage(), .view = sceneColor.getDepthView(0), .layout = SCENE_DEPTH_SAMPLED_LAYOUT,
            .format = SCENE_DEPTH_FORMAT, .size = renderTarget, .usage = SceneColor::DEPTH_USAGE, .aspect = vk::ImageAspectFlagBits::eDepth },
        .motion = m_dlssPipeline.getMotionImage(),
        .biasCurrentColor = m_dlssPipeline.getBiasImage(),
        .renderOffset = glm::uvec2(m_renderRect.min),
        .renderSize = renderSize,
        .outputOffset = glm::uvec2(0),
        .outputSize = glm::uvec2(outputSize),
        .jitterPx = jitterPx,
        .reset = m_dlssReset,
        .viewToClip = computeCenterProjection(camera),
        .clipToPrevClip = m_views[RendererVKLayout::VIEW_CENTER].reprojClip,
        .cameraPos = camera.position,
        .cameraUp = glm::vec3(cameraToWorld[1]),
        .cameraRight = glm::vec3(cameraToWorld[0]),
        .cameraFwd = -glm::vec3(cameraToWorld[2]),
        .cameraNear = camera.near,
        .cameraFar = camera.far,
        .cameraFovY = glm::radians(camera.fovDeg),
        .cameraAspect = (float)outputSize.x / (float)oc::max(outputSize.y, 1),
    };
    if (Streamline::evaluateDlss(primary, frame))
    {
        m_dlssReset = false;
        m_dlssFailed = false; // a later failure logs again
        if (!direct)
            m_dlssPipeline.recordOutputCopy(primary, resolved.image, m_viewportRect.min, glm::uvec2(outputSize));
    }
    else if (!m_dlssFailed)
    {
        m_dlssFailed = true;
        Log::error("Renderer: DLSS evaluate failed (the failing call is logged just above); the output keeps its last image");
    }
    TaaPipeline::endExternalWrite(primary);
    m_gpuProfiler.endScope(primary);
}

// Motion blur's small passes. The velocity pass runs only when TAA or DLSS did not write it.
void RendererState::recordMotionBlur(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    SceneColor& sceneColor = frameData.sceneColor;
    CommandBuffer& cb = frameData.motionBlurCommandBuffer;
    beginComputeSecondary(cb);
    const MotionBlurPipeline::RecordParams params{
        .ubo = frameData.ubo,
        .sceneDepthView = sceneColor.getDepthView(),
        .motionView = sceneColor.getMotionView(0),
        .velocityPass = !resolveActive(), // TAA or DLSS's mvec pass already wrote it
    };
    m_motionBlurPipeline.record(cb, frameIdx, params);
    cb.end();
}

void RendererState::recordEyeAdaptation(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.eyeAdaptCommandBuffer;
    beginComputeSecondary(cb);
    // Without a resolve, the post chain reads the scene colour directly (see recordCommandBuffers).
    const bool taaOn = resolveActive();
    EyeAdaptationPipeline::RecordParams params{
        .resolvedView = taaOn ? m_taaPipeline.getResolvedView(frameIdx, 0) : frameData.sceneColor.getColorLayerView(0),
        .resolvedLayout = taaOn ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal,
        .sampler = taaOn ? m_taaPipeline.getSampler() : frameData.sceneColor.getSampler(),
        .viewportMin = m_viewportRect.min,
        .viewportSize = m_viewportRect.getSize(),
        .bloomLevel0View = m_bloomPipeline.getLevel0View(),
        .bloom = bloomEnabled(), // the histogram pass writes bloom level 0 from its own read
    };
    m_eyeAdaptationPipeline.record(cb, frameIdx, params);
    cb.end();
}

// Bloom chain. Level 0 is written by the eye-adaptation histogram.
void RendererState::recordBloom(uint32 frameIdx)
{
    CommandBuffer& cb = m_perFrameData[frameIdx].bloomCommandBuffer;
    beginComputeSecondary(cb);
    m_bloomPipeline.record(cb, frameIdx, m_viewportRect.getSize(), (uint32)m_bloomParams.levels, m_bloomParams.radius);
    cb.end();
}

void RendererState::recordComposite(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    vk::CommandBufferInheritanceInfo inheritance { .renderPass = m_renderPass.getRenderPass(), };
    CommandBuffer& cb = frameData.compositeCommandBuffer;
    vk::CommandBuffer vkCb = cb.begin(false, &inheritance);

    const vk::Extent2D extent = m_swapChain.getLayout().extent;
    const glm::ivec2 vpMin = m_viewportRect.min;
    const glm::ivec2 vpSize = m_viewportRect.getSize();
    vkCb.setViewport(0, vk::Viewport{.x = 0.0f, .y = 0.0f, .width = (float)extent.width, .height = (float)extent.height, .minDepth = 0.0f, .maxDepth = 1.0f });
    vkCb.setScissor(0, vk::Rect2D{.offset = vk::Offset2D{ vpMin.x, vpMin.y }, .extent = vk::Extent2D{ (uint32)vpSize.x, (uint32)vpSize.y } });

    const bool taaOn = resolveActive(); // no resolve: tonemap the scene colour directly
    CompositePipeline::RecordParams params{
        .descriptorSet = frameData.compositeDescriptorSet,
        .resolvedView = taaOn ? m_taaPipeline.getResolvedView(frameIdx, 0) : frameData.sceneColor.getColorLayerView(0),
        .resolvedLayout = taaOn ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal,
        .sampler = taaOn ? m_taaPipeline.getSampler() : frameData.sceneColor.getSampler(),
        .exposureBuffer = m_eyeAdaptationPipeline.getExposureBuffer().getBuffer(),
        .bloomView = m_bloomPipeline.getLevel0View(),
        .bloomSampler = m_bloomPipeline.getSampler(),
        .bloomUv = m_bloomPipeline.getUvTransform(m_viewportRect.min, m_viewportRect.getSize()),
        // The motion blur gather runs in the composite (MotionBlurPipeline).
        .mbVelocityView = m_motionBlurPipeline.getVelocityView(),
        .mbNeighborMaxView = m_motionBlurPipeline.getNeighborMaxView(),
        .mbDepthView = frameData.sceneColor.getDepthView(),
        .mbSampler = m_motionBlurPipeline.getSampler(),
        .ubo = frameData.ubo.getBuffer(),
    };
    m_compositePipeline.record(cb, params);
    cb.end();
}

// ---- GI: per-frame prep ----
// BLAS builds and compaction, the skinned BLAS rebuild, the TLAS over the live instance count, and the one-time probe clear.
// The primary runs this right before the cached GI secondary (recordGlobalIllum).
void RendererState::recordGlobalIllumPrep(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& prepCommandBuffer = frameData.giPrepCommandBuffer;
    vk::CommandBuffer vkPrepCommandBuffer = beginComputeSecondary(prepCommandBuffer);

    // RT master toggle off: nothing is built.
    if (!m_rtParams.enabled)
    {
        prepCommandBuffer.end();
        return;
    }

    auto fullBarrier = [&](vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess,
        vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess)
        {
            vk::MemoryBarrier2 bar{ .srcStageMask = srcStage, .srcAccessMask = srcAccess, .dstStageMask = dstStage, .dstAccessMask = dstAccess };
            vkPrepCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &bar });
        };

    // The skinning compute wrote the deformed vertices read by the static build and the skinned rebuild.
    if (!m_skinned.getBlasBuilds().empty())
        fullBarrier(vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageWrite,
            vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR, vk::AccessFlagBits2::eShaderRead);

    // Static BLASes for meshes added since last frame (once per mesh; LOD levels alias their chain's BLAS).
    if (m_rt.hasPendingBuilds(m_meshInfos.count()))
    {
        // takeBuildList skips skinned output regions and moves the watermark.
        const oc::vector<uint32> buildList = m_rt.takeBuildList(m_meshInfos.count());
        m_rt.accel().recordBuildBlas(frameIdx, vkPrepCommandBuffer, Globals::meshDataManager.getVertexBuffer(), Globals::meshDataManager.getIndexBuffer(),
            m_meshInfos.getBuffer().getBackingStoreAs<RendererVKLayout::MeshInfo>().data(), m_rt.getVertexCounts(), buildList,
            m_rtParams.blasCompaction);
        // No GI clear here: new geometry self-corrects as its probes relocate and the rest re-converge.
    }

    // Copy-compact BLASes whose size queries matured, and retire the replaced originals.
    m_rt.accel().recordCompaction(frameIdx, vkPrepCommandBuffer);

    // Publish this slot's pending static BLAS-address changes into its own fenced buffer. Before the skinned rebuild, so a
    // slot reused static->skinned keeps its skinned address. Other slots copy in their own frames.
    m_rt.accel().syncFrameAddresses(frameIdx);

    // Rebuild skinned BLASes every frame into this frame's slot (the other slot may be in an in-flight TLAS).
    if (!m_skinned.getBlasBuilds().empty())
    {
        m_rt.accel().recordBuildSkinnedBlas(vkPrepCommandBuffer, frameIdx,
            Globals::meshDataManager.getVertexBuffer(), Globals::meshDataManager.getIndexBuffer(), m_skinned.getBlasBuilds());
        fullBarrier(vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR, vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
            vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR, vk::AccessFlagBits2::eAccelerationStructureReadKHR);
    }

    // This frame's TLAS over the LIVE instance count. Per frame, because the build's primitive count is a recorded CPU value.
    // Always recorded, even at count 0: a skipped build would keep records that may reference freed BLASes.
    if (const vk::AccelerationStructureKHR tlas = m_rt.accel().getTlas(frameIdx))
    {
        InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);
        const uint32 liveCount = giTlasLiveCount();
        GIProbePipeline::TlasInstanceParams tlasParams{
            .renderNodeTransforms = instances.transforms,
            .meshInstances = instances.meshInstances,
            .instanceOffsets = m_instanceOffsets.getBuffer(),
            .blasAddresses = m_rt.accel().getBlasAddressBuffer(frameIdx),
            .rtMeshAlias = m_rt.accel().getMeshAliasBuffer(),
            .materialInfos = m_materials.getBuffer(),
            .nodeStates = instances.nodeStates,
            .ubo = frameData.ubo,
            .treePieces = treeCullPieces(),
            .treeTypes = treeCullTypes(),
            .treeList = treeCullList(frameIdx),
            .count = liveCount,
            .treeRtPieces = m_treeCullRtPieces,
            .treeAoPieces = m_treeCullAoPieces,
        };
        m_giProbePipeline.recordTlasInstances(prepCommandBuffer, frameIdx, tlasParams);

        // The build reads the instance buffer as SHADER_READ; AS_READ covers only the source acceleration structures.
        fullBarrier(vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageWrite,
            vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
            vk::AccessFlagBits2::eAccelerationStructureReadKHR | vk::AccessFlagBits2::eShaderRead);

        m_rt.accel().recordBuildTlas(vkPrepCommandBuffer, frameIdx, m_giProbePipeline.getTlasInstanceBuffer(frameIdx), liveCount);

        fullBarrier(vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR, vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
            vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
            vk::AccessFlagBits2::eAccelerationStructureReadKHR | vk::AccessFlagBits2::eShaderStorageRead);
    }

    // One-time clear of the persistent probe table and SH.
    if (m_rtParams.giEnabled && m_giProbePipeline.needsClear())
    {
        m_giProbePipeline.recordClearPersistent(prepCommandBuffer);
        m_giProbePipeline.markCleared();
    }
    prepCommandBuffer.end();
}

// ---- GI: cached half ----
// The sky map bake and the probe trace, recorded on invalidation only. Per-frame values ride the UBO. The TLAS and instance
// buffers are stable per slot between invalidations; the RT and GI toggles re-record through their tweak callbacks.
void RendererState::recordGlobalIllum(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);
    FrameSubmission::FrameSlot& submission = m_submission.slot(frameIdx);
    CommandBuffer& globalIllumCommandBuffer = frameData.globalIllumCommandBuffer;
    frameData.giTraceRecorded = false;
    vk::CommandBufferInheritanceInfo globalIllumInheritanceInfo;
    vk::CommandBuffer vkGlobalIllumCommandBuffer = globalIllumCommandBuffer.begin(false, &globalIllumInheritanceInfo);

    // The sky map is baked every frame, ahead of the RT toggle: the forward shaders sample it either way.
    m_giProbePipeline.recordSkyMap(globalIllumCommandBuffer, frameIdx, frameData.ubo, m_cloudPipeline.getSkyCloudsView(), m_cloudPipeline.getLinearSampler());

    // RT master toggle off, or no TLAS yet (no instances when this slot last invalidated): the sky map alone.
    const vk::AccelerationStructureKHR tlas = m_rt.accel().getTlas(frameIdx);
    if (!m_rtParams.enabled || !tlas)
    {
        globalIllumCommandBuffer.end();
        return;
    }

    auto fullBarrier = [&](vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess,
        vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess)
        {
            vk::MemoryBarrier2 bar{ .srcStageMask = srcStage, .srcAccessMask = srcAccess, .dstStageMask = dstStage, .dstAccessMask = dstAccess };
            vkGlobalIllumCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &bar });
        };

    // Make the light grid and the sun shadow depth visible to the trace. The shadow pass syncs depth only to FRAGMENT;
    // without this barrier NVIDIA faults on the depth-compression metadata.
    fullBarrier(vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
        vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        vk::PipelineStageFlagBits2::eComputeShader,
        vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderSampledRead);

    // Trace rays per clipmap probe and blend irradiance into the SH. The probes follow the scene focus; probes that scrolled
    // in since the last traced frame are replaced, not blended. The GI toggle gates only this trace (RTAO uses the TLAS too).
    if (m_rtParams.giEnabled)
    {
    frameData.giTraceRecorded = true;
    GIProbePipeline::TraceParams traceParams{
        .ubo = frameData.ubo,
        .lightInfos = submission.lightInfos,
        .lightGrid = submission.lightGrids,
        .lightTable = submission.lightTable,
        .vertexBuffer = Globals::meshDataManager.getVertexBuffer(),
        .indexBuffer = Globals::meshDataManager.getIndexBuffer(),
        .meshInfos = m_meshInfos.getBuffer(),
        .meshInstances = instances.meshInstances,
        .materialInfos = m_materials.getBuffer(),
        .tlas = tlas,
        .shadowMapView = m_shadowMap.getSampleView(),
        .shadowMapSampler = m_shadowMap.getSampler(),
    };
    m_giProbePipeline.recordTrace(globalIllumCommandBuffer, frameIdx, traceParams);

    // Bake the traced probes into the irradiance volume (no-op while off).
    m_giProbePipeline.recordVolumeBake(globalIllumCommandBuffer, frameIdx, frameData.ubo);

    fullBarrier(vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageWrite,
        vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eVertexShader, vk::AccessFlagBits2::eShaderStorageRead);
    }

    globalIllumCommandBuffer.end();
}


namespace
{
    // Reversed-Z: "no geometry" depth is 0.0. [2] = the opaque family's motion target (0 = no object motion).
    constexpr oc::array<vk::ClearValue, 3> s_sceneClears{ vk::ClearColorValue{ std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 1.0f } }, vk::ClearDepthStencilValue{ 0.0f, 0 },
        vk::ClearColorValue{ std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 0.0f } } };

    // Between two scene render-pass instances. The stage passes cannot carry it: their dependency arrays must match for compatibility.
    void sceneInstanceBarrier(vk::CommandBuffer cb)
    {
        const vk::PipelineStageFlags2 attStages = vk::PipelineStageFlagBits2::eColorAttachmentOutput
            | vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests;
        vk::MemoryBarrier2 barrier{
            .srcStageMask = attStages,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite | vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
            .dstStageMask = attStages,
            .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite
                | vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        };
        cb.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &barrier });
    }
}

void RendererState::executeScoped(vk::CommandBuffer primary, const char* scope, vk::CommandBuffer secondary)
{
    m_gpuProfiler.beginScope(primary, scope);
    primary.executeCommands(1, &secondary);
    m_gpuProfiler.endScope(primary);
}

// ---- Post-scene compute group ----
// Each pass records one phase at a time, with ONE barrier between phases. "Renderer/Overlap compute" off: the barriers
// go around each pass alone (per-pass timing). The barrier sets are in Frame.md.
void RendererState::recordPostSceneCompute(uint32 frameIdx, vk::CommandBuffer primary)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    const auto group = [&](const TreeVolumePipeline::RecordParams* treeParams)
    {
        struct Pass
        {
            const char* name;
            uint32 phases;
            const char* const* phaseNames;
        };
        static constexpr const char* AO_PHASES[] = { "RTAO trace", "RTAO temporal", "RTAO blur" };
        static constexpr const char* CLOUD_PHASES[] = { "Cloud march", "Cloud temporal" };
        static constexpr const char* TREE_PHASES[] = { "Far trees march", "Far trees temporal", "Far trees upsample" };
        static constexpr const char* SMOKE_PHASES[] = { "Smoke march", "Smoke temporal" };
        const uint32 treePhases = treeParams ? m_treeVolume.marchPrepare(primary, *treeParams) : 0u;
        const oc::array<Pass, 4> passes{
            Pass{ "RTAO", m_rtaoParams.enabled ? m_rtaoPipeline.numPhases() : 0u, AO_PHASES },
            Pass{ "Cloud march", cloudsEnabled() ? CloudPipeline::NUM_PHASES : 0u, CLOUD_PHASES },
            Pass{ "Far trees", treePhases, TREE_PHASES },
            Pass{ "Smoke march", smokeActive() ? SmokePipeline::NUM_MARCH_PHASES : 0u, SMOKE_PHASES },
        };
        const auto recordPhase = [&](uint32 pass, uint32 phase)
        {
            if (pass == 2)
            {
                m_treeVolume.recordMarchPhase(primary, frameIdx, phase, *treeParams);
                return;
            }
            if (pass == 3)
            {
                recordSmokeMarch(frameIdx, phase); // straight into the primary
                return;
            }
            const vk::CommandBuffer secondary = (pass == 0 ? frameData.aoCommandBuffers[phase] : frameData.cloudCommandBuffers[phase]).getCommandBuffer();
            primary.executeCommands(1, &secondary);
        };
        const auto barrier = [&](vk::PipelineStageFlags2 srcStages, vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStages, vk::AccessFlags2 dstAccess)
        {
            const vk::MemoryBarrier2 b{ .srcStageMask = srcStages, .srcAccessMask = srcAccess, .dstStageMask = dstStages, .dstAccessMask = dstAccess };
            primary.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &b });
        };
        using S = vk::PipelineStageFlagBits2;
        using A = vk::AccessFlagBits2;
        const auto barrierIn = [&]
        {
            barrier(S::eComputeShader | S::eFragmentShader | S::eClear | S::eAccelerationStructureBuildKHR,
                A::eShaderSampledRead | A::eShaderStorageRead | A::eShaderStorageWrite | A::eTransferWrite | A::eAccelerationStructureWriteKHR,
                S::eComputeShader,
                A::eShaderSampledRead | A::eShaderStorageRead | A::eShaderStorageWrite | A::eAccelerationStructureReadKHR);
        };
        const auto barrierMid = [&]
        {
            barrier(S::eComputeShader, A::eShaderStorageWrite, S::eComputeShader, A::eShaderSampledRead | A::eShaderStorageRead);
        };
        const auto barrierOut = [&]
        {
            barrier(S::eComputeShader, A::eShaderStorageWrite, S::eComputeShader | S::eFragmentShader, A::eShaderSampledRead | A::eShaderStorageRead);
        };

        uint32 maxPhases = 0;
        for (const Pass& pass : passes)
            maxPhases = oc::max(maxPhases, pass.phases);
        if (maxPhases == 0)
            return;
        if (Globals::settings.renderer.overlapCompute)
        {
            // One GPU scope per phase, and one per pass inside it. The passes of a phase run back to back, so each stamp is exact.
            static constexpr const char* PHASE_NAMES[] = { "Trace + marches", "Temporal passes", "Blur + upsample" };
            m_gpuProfiler.beginScope(primary, "Post-scene compute");
            barrierIn();
            for (uint32 phase = 0; phase < maxPhases; ++phase)
            {
                if (phase > 0)
                    barrierMid();
                m_gpuProfiler.beginScope(primary, PHASE_NAMES[oc::min(phase, 2u)]);
                for (uint32 p = 0; p < (uint32)passes.size(); ++p)
                    if (phase < passes[p].phases)
                    {
                        m_gpuProfiler.beginScope(primary, passes[p].phaseNames[phase]);
                        recordPhase(p, phase);
                        m_gpuProfiler.endScope(primary);
                    }
                m_gpuProfiler.endScope(primary);
            }
            barrierOut();
            m_gpuProfiler.endScope(primary);
            return;
        }
        for (uint32 p = 0; p < (uint32)passes.size(); ++p)
        {
            if (passes[p].phases == 0)
                continue;
            m_gpuProfiler.beginScope(primary, passes[p].name);
            barrierIn();
            for (uint32 phase = 0; phase < passes[p].phases; ++phase)
            {
                if (phase > 0)
                    barrierMid();
                recordPhase(p, phase);
            }
            barrierOut();
            m_gpuProfiler.endScope(primary);
        }
    };
    if (farTreesActive())
        recordFarTrees(frameIdx, primary, group);
    else
        group(nullptr);
}

// ---- Scene stage table ----
// Table order is draw order: the opaque group first (it writes depth), then the layered group. The GI probe debug impostors
// write depth too, so they run with the opaque scene.
oc::array<RendererState::SceneStage, RendererState::NUM_SCENE_STAGES> RendererState::buildSceneStages(uint32 frameIdx)
{
    PerFrameData& f = m_perFrameData[frameIdx];
    const bool force = m_force.isEnabled();
    return {
        SceneStage{ "Static meshes",     true,  true,                             false, &f.staticMeshCommandBuffer,   &RendererState::recordStaticMesh,   &RendererState::recordStaticMeshInto },
        // [1] runs after the voxel march pass: voxel lighting, terrain film, sky and the transparent set.
        SceneStage{ "Static meshes late", true, true,                             false, &f.staticMeshLateCommandBuffer, &RendererState::recordStaticMeshLate, &RendererState::recordStaticMeshLateInto },
        SceneStage{ "GI probe debug",    true,  m_giProbePipeline.isDebugEnabled(), false, &f.giProbeDebugCommandBuffer, &RendererState::recordGiProbeDebug, nullptr },
        SceneStage{ "Decals",            false, m_decalPipeline.isEnabled(),      false, &f.decalCommandBuffer,        &RendererState::recordDecals,       &RendererState::recordDecalsInto },
        SceneStage{ "Debug lines",       false, m_debugLinePipeline.hasBuffers(), true,  &f.debugLineCommandBuffer,    &RendererState::recordDebugLines,   nullptr },
        // Far-tree volume, desktop only. This stage is the fog-off path (the fog or cloud apply composites it otherwise).
        SceneStage{ "Far trees apply",   false, farTreesActive() && !m_fogParams.enabled && !cloudsEnabled(), false, &f.farTreesApplyCommandBuffer, &RendererState::recordFarTreesApply, nullptr },
        // Fog-off path (with fog on, the fog apply composites the clouds).
        SceneStage{ "Cloud apply",       false, cloudsEnabled() && !m_fogParams.enabled,                false, &f.cloudApplyCommandBuffer,   &RendererState::recordCloudApply,   &RendererState::recordCloudApplyInto },
        SceneStage{ "Fog apply",         false, m_fogParams.enabled,              false, &f.fogApplyCommandBuffer,     &RendererState::recordFogApply,     &RendererState::recordFogApplyInto },
        // Smoke volumes, desktop only, over the clouds and fog.
        SceneStage{ "Smoke apply",       false, smokeActive(),                    false, &f.smokeApplyCommandBuffer,   &RendererState::recordSmokeApply,   nullptr },
        // Beam glow over the fog. Gated on this frame's count (uploaded in present, before the record).
        SceneStage{ "Beam cards",        false, m_beamCardPipeline.count(frameIdx) > 0, false, &f.beamCardCommandBuffer, &RendererState::recordBeamCards, &RendererState::recordBeamCardsInto },
        // Particles run after the cloud, far-tree and fog composites, which would otherwise dim them. Each particle fogs itself
        // in the vertex shader, so a particle behind a cloud or far-tree layer draws over it.
        SceneStage{ "Particles",         false, m_particles.isEnabled(),         false, &f.particleCommandBuffer,     &RendererState::recordParticles,    &RendererState::recordParticlesInto },
        // Force fields last: the cloud and far-tree volumes write no depth. The opaque depth test still hides them behind terrain.
        SceneStage{ "Force shells",      false, force,                            false, &f.forceFieldCommandBuffer,   &RendererState::recordForceShells,  &RendererState::recordForceFieldBothInto },
        SceneStage{ "Force union blend", false, force,                            false, &f.forceUnionCommandBuffer,   &RendererState::recordForceUnion,   nullptr },
    };
}

void RendererState::recordSceneSecondaries(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    // Recorded even with no jobs: the dispatch is indirect, so skinned instances spawned later need no re-record.
    recordSkinning(frameIdx);
    recordOceanSim(frameIdx);
    recordIndirectCull(frameIdx);
    recordLightGrid(frameIdx);
    recordForceCompute(frameIdx); // indirect dispatches: emitter/query changes never re-record
    recordParticleSim(frameIdx); // indirect dispatches: emitter/spawn changes never re-record
    recordTerrainWetness(frameIdx);
    if (m_sceneViewCount == 1)
    {
        recordGrassCull(frameIdx);
        recordClutterCull(frameIdx);
        recordGrassNearShadow(frameIdx);
    }
    recordShadowCull(frameIdx);
    recordShadowDraw(frameIdx);
    recordVolumetricFog(frameIdx); // shared scatter/integrate (center view in VR)
    recordEyeAdaptation(frameIdx); // shared (samples the left eye's resolved colour in VR)
    // Composite draws into the desktop swapchain; in VR it is the desktop-window mirror.
    recordComposite(frameIdx);
    recordGlobalIllum(frameIdx);
    // Per-eye forward set: last frame's AO view and this slot's TLAS (UPDATE_AFTER_BIND). Stable per slot between re-records:
    // RTAO recreateImages and TLAS handle changes (ensureTlasCapacity) invalidate.
    for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
    {
        m_staticMeshGraphicsPipeline.updateAODescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(),
            m_rtaoPipeline.getAOView((frameIdx + 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT, eye), m_rtaoPipeline.getAOSampler());
        if (const vk::AccelerationStructureKHR tlas = m_rt.accel().getTlas(frameIdx))
            m_staticMeshGraphicsPipeline.updateTlasDescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(), tlas);
    }
    // Desktop only: in VR these are recorded inline in the primary (recordPrimaryVR).
    if (m_sceneViewCount == 1)
    {
        for (const SceneStage& stage : buildSceneStages(frameIdx))
            if (!stage.gateRecording || stage.enabled)
                (this->*stage.recordCached)(frameIdx);
        recordTreeVoxelMarch(frameIdx); // after "Static meshes": that stage's record writes the set this one binds
        recordForceMarch(frameIdx);
        recordAO(frameIdx);
        recordClouds(frameIdx);
        if (taaActive())
            recordTaa(frameIdx);
        if (dlssActive()) // replaces TAA: its motion vector pass (the upscale is recorded per frame)
            recordDlss(frameIdx);
        if (motionBlurEnabled())
            recordMotionBlur(frameIdx);
        if (bloomEnabled())
            recordBloom(frameIdx);
    }
}

// The primary's pre-scene stages, shared by both view modes. Enable toggles are tested here (the primary is re-recorded
// every frame), so they apply at once.
void RendererState::recordPrimaryPreScene(uint32 frameIdx, vk::CommandBuffer primary)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    // Skinning first: its output regions are then read as ordinary static geometry.
    if (m_skinned.hasJobs())
        executeScoped(primary, "Skinning", frameData.skinningCommandBuffer.getCommandBuffer());
    // FFT ocean sim. Skipped while no ocean is active (the maps rest in SHADER_READ_ONLY).
    if (m_oceanSimPipeline.isOceanEnabled())
        executeScoped(primary, "Ocean sim", frameData.oceanSimCommandBuffer.getCommandBuffer());
    // Sun shadow cascades first: the shadow cull writes the main cull's out buffers. RT sun shadows replace them entirely.
    const bool shadowCascades = !m_rtParams.effectiveSunShadow();
    // The cull outputs and the scene's colour and motion targets are one copy for all slots. This barrier orders last frame's
    // reads before this frame's writes (execution only; the scene stages' clears chain on from it).
    const vk::MemoryBarrier2 sharedOutputsBarrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eDrawIndirect | vk::PipelineStageFlagBits2::eVertexAttributeInput
            | vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eTessellationControlShader
            | vk::PipelineStageFlagBits2::eTessellationEvaluationShader | vk::PipelineStageFlagBits2::eFragmentShader
            | vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eCopy | vk::PipelineStageFlagBits2::eBlit,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eClear | vk::PipelineStageFlagBits2::eCopy
            | vk::PipelineStageFlagBits2::eColorAttachmentOutput,
    };
    primary.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &sharedOutputsBarrier });
    // Far-tree record inputs (the pool exists only while chunks are listed).
    const auto farParams = [&]
    {
        return TreeVoxelFarPipeline::RecordParams{
            .ubo = frameData.ubo,
            .records = m_treeRecords.records().getDeviceAddress(),
            .map = m_treeRecords.map(frameIdx).getDeviceAddress(),
            .mapSize = m_treeRecords.mapSize(),
            .types = m_treeRecords.types().getDeviceAddress(),
            .numTypes = m_treeRecords.numTypes(),
            .worldSeed = m_treeRecordSeed,
            .chunkSize = m_treeRecordChunkSize,
            .endDistance = treeVoxelFarEnd(),
        };
    };
    if (shadowCascades)
    {
        // Far shadow casters, inline (the chunk count changes per frame).
        if (m_treeVoxelFarShadowListed)
        {
            m_gpuProfiler.beginScope(primary, "Far tree shadows");
            m_treeVoxelFar.recordShadow(primary, frameIdx, farParams());
            m_gpuProfiler.endScope(primary);
        }
        else
            m_treeVoxelFar.recordShadowClear(primary, frameIdx);
        executeScoped(primary, "Shadow cull", frameData.shadowCullCommandBuffer.getCommandBuffer());
        m_gpuProfiler.beginScope(primary, "Shadow draw");
        vk::ClearValue shadowClear;
        shadowClear.depthStencil = vk::ClearDepthStencilValue{ .depth = 1.0f, .stencil = 0 };
        const vk::RenderPassBeginInfo shadowRpBegin{
            .renderPass = m_shadowMap.getRenderPass(),
            .framebuffer = m_shadowMap.getFramebuffer(),
            .renderArea = vk::Rect2D{ .offset = vk::Offset2D{ 0, 0 }, .extent = vk::Extent2D{ m_shadowMap.getResolution(), m_shadowMap.getResolution() } },
            .clearValueCount = 1,
            .pClearValues = &shadowClear,
        };
        vk::CommandBuffer vkShadowDrawCommandBuffer = frameData.shadowDrawCommandBuffer.getCommandBuffer();
        primary.beginRenderPass(shadowRpBegin, vk::SubpassContents::eSecondaryCommandBuffers);
        primary.executeCommands(1, &vkShadowDrawCommandBuffer);
        primary.endRenderPass();
        m_gpuProfiler.endScope(primary);
        // The shadow draw's reads of the shared buffers finish before the main cull and the scene write them.
        const vk::MemoryBarrier2 sharedBuffersBarrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eDrawIndirect | vk::PipelineStageFlagBits2::eCommandPreprocessEXT
                | vk::PipelineStageFlagBits2::eVertexAttributeInput | vk::PipelineStageFlagBits2::eVertexShader,
            .srcAccessMask = vk::AccessFlagBits2::eIndirectCommandRead | vk::AccessFlagBits2::eCommandPreprocessReadEXT
                | vk::AccessFlagBits2::eCommandPreprocessWriteEXT | vk::AccessFlagBits2::eVertexAttributeRead | vk::AccessFlagBits2::eShaderStorageRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eClear | vk::PipelineStageFlagBits2::eComputeShader
                | vk::PipelineStageFlagBits2::eDrawIndirect | vk::PipelineStageFlagBits2::eCommandPreprocessEXT,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite | vk::AccessFlagBits2::eShaderStorageWrite
                | vk::AccessFlagBits2::eIndirectCommandRead | vk::AccessFlagBits2::eCommandPreprocessReadEXT | vk::AccessFlagBits2::eCommandPreprocessWriteEXT,
        };
        primary.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &sharedBuffersBarrier });
    }
    executeScoped(primary, "Indirect cull", frameData.indirectCullCommandBuffer.getCommandBuffer());
    // Copy this frame's node transforms to the previous buffers for the motion vectors (InstanceStream). A primary command: the count varies.
    m_instances.recordPrevCopy(primary, frameIdx, oc::min(m_instances.getNumTransforms(), m_instances.getMaxRenderNodes()));
    executeScoped(primary, "Light grid", frameData.lightGridCommandBuffer.getCommandBuffer());
    // Force compute. Its readbacks land about 2 frames later.
    if (m_force.isEnabled())
        executeScoped(primary, "Force compute", frameData.forceComputeCommandBuffer.getCommandBuffer());
    // Terrain wetness: decay and re-wet under this frame's ocean surface. Tick frames only; skipped while disabled.
    if (Globals::settings.terrain.wetEnabled && m_terrain.isWetnessTicking())
        executeScoped(primary, "Terrain wetness", frameData.terrainWetnessCommandBuffer.getCommandBuffer());
    // Snow tracks: this frame's stamps, before every reader.
    recordSnowDeform(primary, frameIdx);
    // Grass patch cull (desktop). Off: the count is cleared, so the draw draws nothing.
    if (m_sceneViewCount == 1)
    {
        if (grassActive())
            executeScoped(primary, "Grass cull", frameData.grassCullCommandBuffer.getCommandBuffer());
        else
            m_grassPipeline.recordClear(primary, frameIdx);
        // Ground clutter cull. Off, or no ground this frame: draws emptied.
        if (clutterActive() && m_groundTableValid)
            executeScoped(primary, "Clutter cull", frameData.clutterCullCommandBuffer.getCommandBuffer());
        else
            m_clutterPipeline.recordClear(primary, frameIdx);
        // Far voxel trees, inline (the chunk count changes per frame). Off: draws emptied.
        if (m_treeVoxelFarListed)
        {
            m_gpuProfiler.beginScope(primary, "Far voxel trees");
            m_treeVoxelFar.record(primary, frameIdx, farParams());
            m_gpuProfiler.endScope(primary);
        }
        else
            m_treeVoxelFar.recordClear(primary, frameIdx);
    }
    // Near grass cascade, after the grass and clutter culls.
    if (shadowCascades && m_sceneViewCount == 1 && grassNearShadowActive())
    {
        m_gpuProfiler.beginScope(primary, "Grass near shadow");
        ShadowMap& shadowMap = m_grassNearShadowMap;
        vk::ClearValue shadowClear;
        shadowClear.depthStencil = vk::ClearDepthStencilValue{ .depth = 1.0f, .stencil = 0 };
        const vk::RenderPassBeginInfo nearRpBegin{
            .renderPass = shadowMap.getRenderPass(),
            .framebuffer = shadowMap.getFramebuffer(),
            .renderArea = vk::Rect2D{ .offset = vk::Offset2D{ 0, 0 }, .extent = vk::Extent2D{ shadowMap.getResolution(), shadowMap.getResolution() } },
            .clearValueCount = 1,
            .pClearValues = &shadowClear,
        };
        vk::CommandBuffer vkGrassNearShadow = frameData.grassNearShadowCommandBuffer.getCommandBuffer();
        primary.beginRenderPass(nearRpBegin, vk::SubpassContents::eSecondaryCommandBuffers);
        primary.executeCommands(1, &vkGrassNearShadow);
        primary.endRenderPass();
        m_gpuProfiler.endScope(primary);
    }
}

// ---- VR primary ----
// GI and fog scatter run once for the centre view. Each eye then runs its own scene, AO, clouds and TAA inline, with two
// scene render-pass instances (the desktop split): the opaque stages write depth, then it turns read-only for the layered ones.
void RendererState::recordPrimaryVR(uint32 frameIdx, CommandBuffer& commandBuffer)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    vk::CommandBuffer vkCommandBuffer = commandBuffer.getCommandBuffer();
    SceneColor& sceneColor = frameData.sceneColor;
    const vk::Rect2D sceneArea{ .offset = vk::Offset2D{ m_renderRect.min.x, m_renderRect.min.y }, .extent = vk::Extent2D{ sceneColor.getWidth() - m_renderRect.min.x, sceneColor.getHeight() - m_renderRect.min.y } };

    m_gpuProfiler.beginScope(vkCommandBuffer, "GI");
    vk::CommandBuffer vkGiPrepCommandBuffer = frameData.giPrepCommandBuffer.getCommandBuffer();
    vk::CommandBuffer vkGlobalIllumCommandBuffer = frameData.globalIllumCommandBuffer.getCommandBuffer();
    executeScoped(vkCommandBuffer, "BLAS builds", vkGiPrepCommandBuffer);
    executeScoped(vkCommandBuffer, "TLAS + probe trace", vkGlobalIllumCommandBuffer);
    m_gpuProfiler.endScope(vkCommandBuffer);
    recordSnowSite(vkCommandBuffer, frameIdx);           // traces this frame's TLAS (on its tick)
    recordRainAndParticleSim(vkCommandBuffer, frameIdx); // traces this frame's TLAS
    if (m_fogParams.enabled)
        executeScoped(vkCommandBuffer, "Volumetric fog", frameData.volumetricFogCommandBuffer.getCommandBuffer());

    // Same stage table as desktop. Stages with no inline recorder (the debug overlays) are skipped.
    const oc::array<SceneStage, NUM_SCENE_STAGES> stages = buildSceneStages(frameIdx);
    bool layered = false;
    for (const SceneStage& stage : stages)
        layered = layered || (!stage.opaque && stage.enabled && stage.recordInline);

    for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
    {
        m_gpuProfiler.beginScope(vkCommandBuffer, eye == 0 ? "Eye L" : "Eye R");
        // The opaque stages write this eye's depth in two instances, around the voxel march pass.
        vk::RenderPassBeginInfo eyeRpBegin{
            .renderPass = sceneColor.getStageRenderPass(true, false, false),
            .framebuffer = sceneColor.getOpaqueFramebuffer(eye),
            .renderArea = sceneArea,
            .clearValueCount = (uint32)s_sceneClears.size(),
            .pClearValues = s_sceneClears.data(),
        };
        vkCommandBuffer.beginRenderPass(eyeRpBegin, vk::SubpassContents::eInline);
        (this->*stages[0].recordInline)(commandBuffer, frameIdx, eye);
        vkCommandBuffer.endRenderPass();
        sceneInstanceBarrier(vkCommandBuffer);
        recordTreeVoxelMarchPass(vkCommandBuffer, frameIdx, eye, &commandBuffer);
        sceneInstanceBarrier(vkCommandBuffer);
        eyeRpBegin.renderPass = sceneColor.getStageRenderPass(false, !layered, false);
        vkCommandBuffer.beginRenderPass(eyeRpBegin, vk::SubpassContents::eInline);
        for (uint32 s = 1; s < NUM_SCENE_STAGES; ++s)
            if (stages[s].opaque && stages[s].enabled && stages[s].recordInline)
                (this->*stages[s].recordInline)(commandBuffer, frameIdx, eye);
        vkCommandBuffer.endRenderPass();
        recordSceneOpaqueToSampled(vkCommandBuffer, sceneColor, eye);

        if (m_rtaoParams.enabled)
            recordAOInto(commandBuffer, frameIdx, eye); // compute AO for this eye (NEXT frame's forward pass reads it)
        if (cloudsEnabled())
            recordCloudsInto(commandBuffer, frameIdx, eye); // march + temporal against this eye's depth; the "Cloud apply" stage composites it

        if (layered)
        { // the stages layered over the opaque scene: read-only depth, which they also sample
            sceneInstanceBarrier(vkCommandBuffer);
            eyeRpBegin.renderPass = sceneColor.getStageRenderPass(false, true, true);
            eyeRpBegin.framebuffer = sceneColor.getFramebuffer(eye);
            vkCommandBuffer.beginRenderPass(eyeRpBegin, vk::SubpassContents::eInline);
            for (const SceneStage& stage : stages)
                if (!stage.opaque && stage.enabled && stage.recordInline)
                    (this->*stage.recordInline)(commandBuffer, frameIdx, eye);
            vkCommandBuffer.endRenderPass();
        }

        // Explicit image barrier on this eye's colour layer, so the finalLayout transition resolves for the compute read.
        vk::ImageMemoryBarrier2 colorToTaa{
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = sceneColor.getColorImage(),
            .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, eye, 1 },
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &colorToTaa });
        recordTaaInto(commandBuffer, frameIdx, eye);
        m_gpuProfiler.endScope(vkCommandBuffer);
    }

    // Eye adaptation samples the left eye's resolved colour (shared exposure, no per-eye flicker).
    executeScoped(vkCommandBuffer, "Eye adaptation", frameData.eyeAdaptCommandBuffer.getCommandBuffer());

    // Tonemap each eye's TAA-resolved colour into its LDR target (copied to the OpenXR swapchains in present()).
    m_gpuProfiler.beginScope(vkCommandBuffer, "VR composite");
    const vk::Extent2D ext = m_swapChain.getLayout().extent;
    for (uint32 eye = 0; eye < 2; ++eye)
    {
        const vk::RenderPassBeginInfo eyeCompositeBegin{
            .renderPass = m_renderPass.getRenderPass(),
            .framebuffer = m_vrEyes.getFramebuffer(eye),
            .renderArea = vk::Rect2D{ .offset = vk::Offset2D{ 0, 0 }, .extent = ext },
            .clearValueCount = (uint32)s_sceneClears.size(),
            .pClearValues = s_sceneClears.data(),
        };
        vkCommandBuffer.beginRenderPass(eyeCompositeBegin, vk::SubpassContents::eInline);
        vkCommandBuffer.setViewport(0, vk::Viewport{ .x = 0.0f, .y = 0.0f, .width = (float)ext.width, .height = (float)ext.height, .minDepth = 0.0f, .maxDepth = 1.0f });
        vkCommandBuffer.setScissor(0, vk::Rect2D{ .offset = vk::Offset2D{ 0, 0 }, .extent = ext });
        CompositePipeline::RecordParams eyeComposite{
            .descriptorSet = m_vrEyes.getCompositeSet(eye),
            .resolvedView = m_taaParams.taaEnabled ? m_taaPipeline.getResolvedView(frameIdx, eye)
                : frameData.sceneColor.getColorLayerView(eye),
            .resolvedLayout = m_taaParams.taaEnabled ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal,
            .sampler = m_taaParams.taaEnabled ? m_taaPipeline.getSampler() : frameData.sceneColor.getSampler(),
            .exposureBuffer = m_eyeAdaptationPipeline.getExposureBuffer().getBuffer(),
            .bloomView = m_bloomPipeline.getLevel0View(), // bound, unused: no bloom in VR (bloomEnabled)
            .bloomSampler = m_bloomPipeline.getSampler(),
            .mbVelocityView = m_motionBlurPipeline.getVelocityView(), // bound, unused: no motion blur in VR
            .mbNeighborMaxView = m_motionBlurPipeline.getNeighborMaxView(),
            .mbDepthView = frameData.sceneColor.getDepthView(eye),
            .mbSampler = m_motionBlurPipeline.getSampler(),
            .ubo = frameData.ubo.getBuffer(),
        };
        m_compositePipeline.record(commandBuffer, eyeComposite);
        vkCommandBuffer.endRenderPass();
    }
    m_gpuProfiler.endScope(vkCommandBuffer);
}

// ---- Desktop primary ----
// There is no depth prepass. The opaque stages write the depth, one barrier parks it read-only, and everything that
// reads this frame's depth runs after that point.
void RendererState::recordPrimaryDesktop(uint32 frameIdx, vk::CommandBuffer vkCommandBuffer)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    SceneColor& sceneColor = frameData.sceneColor;
    const vk::Rect2D sceneArea{ .offset = vk::Offset2D{ m_renderRect.min.x, m_renderRect.min.y }, .extent = vk::Extent2D{ sceneColor.getWidth() - m_renderRect.min.x, sceneColor.getHeight() - m_renderRect.min.y } };

    m_gpuProfiler.beginScope(vkCommandBuffer, "GI");
    vk::CommandBuffer vkGiPrepCommandBuffer = frameData.giPrepCommandBuffer.getCommandBuffer();
    vk::CommandBuffer vkGlobalIllumCommandBuffer = frameData.globalIllumCommandBuffer.getCommandBuffer();
    executeScoped(vkCommandBuffer, "BLAS builds", vkGiPrepCommandBuffer);
    executeScoped(vkCommandBuffer, "TLAS + probe trace", vkGlobalIllumCommandBuffer);
    m_gpuProfiler.endScope(vkCommandBuffer);
    recordSnowSite(vkCommandBuffer, frameIdx);           // traces this frame's TLAS (on its tick)
    recordSnowCaps(vkCommandBuffer, frameIdx);           // reads the map it holds now
    recordRainAndParticleSim(vkCommandBuffer, frameIdx); // traces this frame's TLAS
    if (m_fogParams.enabled)
        executeScoped(vkCommandBuffer, "Volumetric fog", frameData.volumetricFogCommandBuffer.getCommandBuffer());

    // One render-pass instance per stage (timestamps are illegal inside a secondary subpass). Inter-instance hazards get
    // an explicit barrier.
    const oc::array<SceneStage, NUM_SCENE_STAGES> stages = buildSceneStages(frameIdx);
    const SceneStage* lastStage = &stages[0]; // static meshes are always on
    for (const SceneStage& stage : stages)
        if (stage.enabled)
            lastStage = &stage;
    bool firstInstance = true;
    const auto runStage = [&](const SceneStage& stage)
    {
        if (!stage.enabled)
            return;
        if (!firstInstance)
            sceneInstanceBarrier(vkCommandBuffer);
        const vk::RenderPassBeginInfo sceneRpBegin{
            .renderPass = sceneColor.getStageRenderPass(firstInstance, &stage == lastStage, !stage.opaque),
            .framebuffer = sceneColor.getStageFramebuffer(0, !stage.opaque),
            .renderArea = sceneArea,
            .clearValueCount = (uint32)s_sceneClears.size(), // ignored by the loadOp LOAD variants
            .pClearValues = s_sceneClears.data(),
        };
        const vk::CommandBuffer stageCb = stage.cb->getCommandBuffer();
        m_gpuProfiler.beginScope(vkCommandBuffer, stage.name);
        vkCommandBuffer.beginRenderPass(sceneRpBegin, vk::SubpassContents::eSecondaryCommandBuffers);
        vkCommandBuffer.executeCommands(1, &stageCb);
        vkCommandBuffer.endRenderPass();
        m_gpuProfiler.endScope(vkCommandBuffer);
        firstInstance = false;
    };

    m_gpuProfiler.beginScope(vkCommandBuffer, "Scene opaque");
    for (const SceneStage& stage : stages)
        if (stage.opaque)
        {
            runStage(stage);
            // Voxel march pass after "Static meshes", before "Static meshes late" (its first draw lights the march's hits).
            if (&stage == &stages[0])
            {
                sceneInstanceBarrier(vkCommandBuffer);
                recordTreeVoxelMarchPass(vkCommandBuffer, frameIdx, 0, nullptr);
            }
        }
    recordSceneOpaqueToSampled(vkCommandBuffer, sceneColor, 0);
    m_gpuProfiler.endScope(vkCommandBuffer);

    // Post-scene compute: each pass reads this frame's read-only depth. The cloud, far-tree and smoke apply stages composite the results.
    recordPostSceneCompute(frameIdx, vkCommandBuffer);

    // Force interval and half-res union march passes begin here (a secondary cannot). Gated with the field: off, they would only clear.
    if (m_force.isEnabled())
    {
        vk::CommandBuffer vkForceIntervalCommandBuffer = frameData.forceIntervalCommandBuffer.getCommandBuffer();
        m_gpuProfiler.beginScope(vkCommandBuffer, "Force intervals");
        m_forceFieldPipeline.beginIntervalPass(vkCommandBuffer);
        vkCommandBuffer.executeCommands(1, &vkForceIntervalCommandBuffer);
        vkCommandBuffer.endRenderPass();
        m_gpuProfiler.endScope(vkCommandBuffer);
        if (m_forceFieldPipeline.getUnionHalfRes())
        {
            vk::CommandBuffer vkForceMarchCommandBuffer = frameData.forceMarchCommandBuffer.getCommandBuffer();
            m_gpuProfiler.beginScope(vkCommandBuffer, "Force union march");
            m_forceFieldPipeline.beginUnionMarchPass(vkCommandBuffer);
            vkCommandBuffer.executeCommands(1, &vkForceMarchCommandBuffer);
            vkCommandBuffer.endRenderPass();
            m_gpuProfiler.endScope(vkCommandBuffer);
        }
    }

    // Layered stages: the depth is their read-only attachment, which they also sample. None of their pipelines writes depth.
    m_gpuProfiler.beginScope(vkCommandBuffer, "Scene forward");
    for (const SceneStage& stage : stages)
        if (!stage.opaque)
            runStage(stage);
    m_gpuProfiler.endScope(vkCommandBuffer);

    // Explicit image barrier on the colour image: SceneColor's pass has no external dependency of its own, and a global
    // barrier did not resolve the finalLayout transition for TAA's compute read. Same layout, sync only.
    vk::ImageMemoryBarrier2 colorToTaaImg{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
        .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .image = sceneColor.getColorImage(),
        .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 },
    };
    // No resolve: eye adaptation and the composite read this image, so the read must be visible to fragment too.
    if (!resolveActive())
        colorToTaaImg.dstStageMask |= vk::PipelineStageFlagBits2::eFragmentShader;
    vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &colorToTaaImg });
    // DLSS replaces TAA and writes the same resolved image.
    if (taaActive())
        executeScoped(vkCommandBuffer, "TAA", frameData.taaCommandBuffer.getCommandBuffer());
    else if (dlssActive())
        recordDlssEvaluate(frameIdx, vkCommandBuffer);
    // Motion blur: reads the resolved colour, writes the image the composite tonemaps (its own barriers).
    if (motionBlurEnabled())
        executeScoped(vkCommandBuffer, "Motion blur", frameData.motionBlurCommandBuffer.getCommandBuffer());
    // Eye adaptation reads the resolved colour. It takes the unblurred scene: blur does not change exposure.
    executeScoped(vkCommandBuffer, "Eye adaptation", frameData.eyeAdaptCommandBuffer.getCommandBuffer());
    // Bloom chain. Its level 0 comes from the histogram pass above.
    if (bloomEnabled())
        executeScoped(vkCommandBuffer, "Bloom", frameData.bloomCommandBuffer.getCommandBuffer());
}

void RendererState::recordCommandBuffers()
{
    const uint32 frameIdx = m_swapChain.getCurrentFrameIndex();
    PerFrameData& frameData = m_perFrameData[frameIdx];

    // Refresh swapped bindless slots before anything records against them (present() waited this slot's fence).
    ProfileScope descriptorScope("Bindless descriptor writes", EProfileCategory::Renderer);
    m_textures.applyPendingWrites(frameIdx);

    // This slot's TLAS, sized before anything records: GI, RTAO, fog and the forward set bake the handle. A change invalidates them all.
    if (m_rtParams.enabled && m_instances.getInstanceCount() > 0 && m_rt.accel().ensureTlasCapacity(frameIdx, m_rt.getMaxTlasInstances()))
        setHaveToRecordCommandBuffers();

    const bool recordScene = !frameData.updated && m_instances.getInstanceCount() > 0;

    // Terrain-data cascades: point this slot's sets at the active ping-pong image. A re-bake swaps images without re-recording.
    // Rewritten when the sets re-record or the ping-pong generation changed.
    if (recordScene || m_terrain.getDescGen(frameIdx) != m_terrain.getHeightMap().getGeneration())
    {
        m_terrain.setDescGen(frameIdx, m_terrain.getHeightMap().getGeneration());
        for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
            m_staticMeshGraphicsPipeline.updateTerrainHeightDescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(),
                m_terrain.getHeightMap().getView(), m_terrain.getHeightMap().getSampler());
        m_volumetricFogPipeline.updateTerrainDescriptor(frameIdx, m_terrain.getHeightMap().getView(), m_terrain.getHeightMap().getSampler());
        m_terrainWetnessPipeline.updateTerrainDescriptor(frameIdx, m_terrain.getHeightMap().getView(), m_terrain.getHeightMap().getSampler());
        m_grassPipeline.updateTerrainDescriptor(frameIdx, m_terrain.getHeightMap().getView(), m_terrain.getHeightMap().getSampler());
        m_clutterPipeline.updateTerrainDescriptor(frameIdx, m_terrain.getHeightMap().getView(), m_terrain.getHeightMap().getSampler());
        m_oceanSimPipeline.updateTerrainDescriptor(frameIdx, m_terrain.getHeightMap().getView(), m_terrain.getHeightMap().getSampler());
        m_particlePipeline.updateTerrainDescriptor(frameIdx, m_terrain.getHeightMap().getView(), m_terrain.getHeightMap().getSampler());
        // These handles never change; rewritten here so a recreated set gets them.
        for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
        {
            m_staticMeshGraphicsPipeline.updateTerrainWetnessDescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(),
                m_terrainWetnessPipeline.getView(), m_terrainWetnessPipeline.getSampler());
            m_staticMeshGraphicsPipeline.updateSkyMapDescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(),
                m_giProbePipeline.getSkyMapView(), m_giProbePipeline.getSkyMapSampler());
            m_staticMeshGraphicsPipeline.updateCloudShadowDescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(),
                m_cloudPipeline.getShadowView(), m_cloudPipeline.getShadowSampler());
            m_staticMeshGraphicsPipeline.updateSmokeShadowDescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(),
                m_smokePipeline.getShadowView(), m_smokePipeline.getShadowSampler());
        }
    }

    // The game's faction map (24): the same ping-pong contract as the terrain-data cascades.
    if (recordScene || m_terrain.getFactionDescGen(frameIdx) != m_terrain.getFactionMap().getGeneration())
    {
        m_terrain.setFactionDescGen(frameIdx, m_terrain.getFactionMap().getGeneration());
        for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
            m_staticMeshGraphicsPipeline.updateFactionMapDescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(),
                m_terrain.getFactionMap().getView(), m_terrain.getFactionMap().getSampler());
        m_volumetricFogPipeline.updateFactionDescriptor(frameIdx, m_terrain.getFactionMap().getView(), m_terrain.getFactionMap().getSampler());
    }

    descriptorScope.stop();

    if (recordScene)
    {
        // Only on invalidation frames (setHaveToRecordCommandBuffers) - the secondaries are cached.
        ProfileScope sceneScope("Record scene secondaries", EProfileCategory::Renderer);
        recordSceneSecondaries(frameIdx);
        frameData.updated = true;
        m_entityPreviewPipeline.invalidateTextures(frameIdx); // freed slots rewrite to the fallback here, like every other texture-array set
    }

    {
        ProfileScope giScope("Record GI", EProfileCategory::Renderer);
        if (m_instances.getInstanceCount() > 0)
            recordGlobalIllumPrep(frameIdx);
    }

    // Live tunables + delta time into the mapped params buffer (no command-buffer re-record needed).
    if (m_instances.getInstanceCount() > 0)
    {
        const Clock::time_point now = Clock::now();
        const float deltaSeconds = m_haveEyeAdaptTime ? oc::min(std::chrono::duration<float>(now - m_eyeAdaptLastTime).count(), 0.25f) : 0.0f;
        m_eyeAdaptLastTime = now;
        m_haveEyeAdaptTime = true;
        m_eyeAdaptationPipeline.updateParams(frameIdx, m_postParams, deltaSeconds);
    }

    vk::CommandBufferInheritanceInfo inheritance{ .renderPass = m_renderPass.getRenderPass() };
    ProfileScope imguiScope("Record ImGui", EProfileCategory::Renderer); // RenderDrawData copies every UI vertex
    vk::CommandBuffer vkImguiCommandBuffer = frameData.imguiCommandBuffer.begin(true, &inheritance);
    // Draw from the UI's copied snapshot, never ImGui::GetDrawData(): NewFrame mid-frame invalidates the live lists.
    if (m_imguiDrawData)
        ImGui_ImplVulkan_RenderDrawData(static_cast<ImDrawData*>(const_cast<void*>(m_imguiDrawData)), vkImguiCommandBuffer, nullptr);
    frameData.imguiCommandBuffer.end();

    imguiScope.stop();

    // The primary is re-recorded every frame: the steady-state cost of this function is here.
    ProfileScope primaryScope("Record primary", EProfileCategory::Renderer);
    CommandBuffer& commandBuffer = frameData.primaryCommandBuffer;
    vk::CommandBuffer vkCommandBuffer = commandBuffer.begin(true);
    // Timestamps live in the primary, outside render passes only. The collect job from beginFrame must be joined before
    // beginRecord resets the query pool it reads.
    Globals::jobSystem.wait(m_gpuCollectCounter);
    m_gpuProfiler.beginRecord(vkCommandBuffer, frameIdx);
    m_gpuProfiler.beginScope(vkCommandBuffer, "GPU Frame");
    { // Sync for ubo copy
        vk::MemoryBarrier2 memoryBarrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eUniformRead,
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &memoryBarrier });
    }

    // Ground fog step (this frame's cascades), before every reader of its map. A frame without it drops the map.
    if (m_groundFogActive)
    {
        m_gpuProfiler.beginScope(vkCommandBuffer, "Ground fog");
        recordSmokeGroundFog(frameIdx);
        m_gpuProfiler.endScope(vkCommandBuffer);
    }
    else
        m_groundFogMapTexel = 0.0f;
    // Smoke clipmap scroll and simulation step, before every reader.
    if (m_smokePipeline.hasSimWork())
    {
        m_gpuProfiler.beginScope(vkCommandBuffer, "Smoke sim");
        recordSmokeSim(frameIdx);
        m_gpuProfiler.endScope(vkCommandBuffer);
    }
    // Smoke sun optical-depth volume (this frame's cascades), before every reader.
    if (m_smokeShadowActive)
    {
        m_gpuProfiler.beginScope(vkCommandBuffer, "Smoke shadow");
        const SmokePipeline::ShadowParams shadowParams{
            .cascades = oc::span<const SmokePipeline::ShadowCascade>(m_smokeShadowCascades.data(), m_smokeShadowCascades.size()),
            .ubo = m_perFrameData[frameIdx].ubo,
            .terrainView = m_terrain.getHeightMap().getView(),
            .terrainSampler = m_terrain.getHeightMap().getSampler(),
        };
        m_smokePipeline.recordShadow(commandBuffer, frameIdx, shadowParams);
        m_gpuProfiler.endScope(vkCommandBuffer);
    }
    if (m_instances.getInstanceCount() > 0)
    {
        recordPrimaryPreScene(frameIdx, vkCommandBuffer);
        // Cloud shadow map, before every reader.
        if (m_cloudShadowDrawCount != 0)
        {
            m_gpuProfiler.beginScope(vkCommandBuffer, "Cloud shadow");
            m_cloudPipeline.recordShadow(commandBuffer, frameIdx, m_perFrameData[frameIdx].ubo, oc::span<const CloudPipeline::ShadowDraw>(m_cloudShadowDraws.data(), m_cloudShadowDrawCount));
            m_gpuProfiler.endScope(vkCommandBuffer);
        }
        // Clouds for the GI sky map, before GI bakes it.
        if (cloudsEnabled())
        {
            m_gpuProfiler.beginScope(vkCommandBuffer, "Cloud sky");
            m_cloudPipeline.recordSky(commandBuffer, frameIdx, m_perFrameData[frameIdx].ubo, m_giProbePipeline.getSkyMapView(), m_giProbePipeline.getSkyMapSampler());
            m_gpuProfiler.endScope(vkCommandBuffer);
        }
        if (m_sceneViewCount > 1)
            recordPrimaryVR(frameIdx, commandBuffer);
        else
            recordPrimaryDesktop(frameIdx, vkCommandBuffer);
        noteGiFrameRan(frameIdx);
    }
    // Outside the instance gate: the preview works in an empty world too.
    for (PreviewSlot& slot : m_previews)
    {
        if (!slot.active)
            continue;
        m_gpuProfiler.beginScope(vkCommandBuffer, slot.frame.target == EPreviewTarget::EntityEditor ? "Entity preview" : "Animation preview");
        m_entityPreviewPipeline.record(commandBuffer, frameIdx, slot.frame, m_meshInfos.items(), Globals::meshDataManager.getVertexBuffer(),
            Globals::meshDataManager.getIndexBuffer(), m_materials.getBuffer(), Globals::meshDataManager.getSkinningBuffer());
        m_gpuProfiler.endScope(vkCommandBuffer);
        slot.textureId.store(slot.imguiId, oc::memory_order_release);
    }
    commandBuffer.end(); // "GPU Frame" stays open: recordPresentCommandBuffer closes it
}

// ---- Swapchain pass ----
// Its own primary, the only batch that waits for the acquired image (so the work batch can start before the acquire).
// The composite reads the work batch's writes through that batch's own barriers.
void RendererState::recordPresentCommandBuffer()
{
    const uint32 frameIdx = m_swapChain.getCurrentFrameIndex();
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& commandBuffer = frameData.presentCommandBuffer;
    vk::CommandBuffer vkCommandBuffer = commandBuffer.begin(true);

    // Swapchain render pass: composite the resolved scene into the swapchain, then ImGui on top.
    constexpr oc::array<vk::ClearValue, 2> clearValues{ vk::ClearColorValue{ std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 0.0f } }, vk::ClearDepthStencilValue{ 0.0f, 0 } };
    const vk::RenderPassBeginInfo renderPassBeginInfo{
        .renderPass = m_renderPass.getRenderPass(),
        .framebuffer = m_framebuffers.getFramebuffer(m_swapChain.getCurrentImageIdx()),
        .renderArea = vk::Rect2D { .offset = vk::Offset2D { 0, 0 }, .extent = m_swapChain.getLayout().extent },
        .clearValueCount = (uint32)clearValues.size(),
        .pClearValues = clearValues.data(),
    };
    m_gpuProfiler.beginScope(vkCommandBuffer, "Composite + UI");
    vkCommandBuffer.beginRenderPass(renderPassBeginInfo, vk::SubpassContents::eSecondaryCommandBuffers);
    if (m_instances.getInstanceCount() > 0)
    {
        vk::CommandBuffer vkCompositeCommandBuffer = frameData.compositeCommandBuffer.getCommandBuffer();
        vkCommandBuffer.executeCommands(1, &vkCompositeCommandBuffer);
    }
    vk::CommandBuffer vkImguiCommandBuffer = frameData.imguiCommandBuffer.getCommandBuffer();
    vkCommandBuffer.executeCommands(1, &vkImguiCommandBuffer);
    vkCommandBuffer.endRenderPass();
    m_gpuProfiler.endScope(vkCommandBuffer);
    m_gpuProfiler.endScope(vkCommandBuffer); // GPU Frame (opened in recordCommandBuffers)
    commandBuffer.end();
}

void RendererState::setHaveToRecordCommandBuffers()
{
    for (PerFrameData& perFrame : m_perFrameData)
        perFrame.updated = false;
}

OC_FWD_ATTACH_END
