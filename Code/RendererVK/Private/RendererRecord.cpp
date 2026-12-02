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

// Renderer: COMMAND BUFFER RECORDING. The cached secondaries (one record*() per pass), THE scene
// stage table (buildSceneStages - see RendererState.ixx) and the two primaries that execute them, desktop
// and VR. recordCommandBuffers is the per-frame entry point.

vk::CommandBuffer RendererState::beginComputeSecondary(CommandBuffer& cb)
{
    vk::CommandBufferInheritanceInfo inheritance;
    return cb.begin(false, &inheritance);
}

vk::CommandBuffer RendererState::beginScenePassSecondary(uint32 frameIdx, CommandBuffer& cb, bool opaque)
{
    // The depth-writing stages execute in the opaque family (+ the motion target), the layered ones not.
    const SceneColor& sceneColor = m_perFrameData[frameIdx].sceneColor;
    vk::CommandBufferInheritanceInfo inheritance{ .renderPass = opaque ? sceneColor.getOpaqueRenderPass() : sceneColor.getRenderPass() };
    return cb.begin(false, &inheritance);
}

// The scene passes: the render rect in the render-size targets.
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

    // All cascades render in a single multiview render pass; gl_ViewIndex selects the layer.
    const vk::Extent2D shadowExtent{ shadowMap.getResolution(), shadowMap.getResolution() };
    const float shadowRes = (float)shadowMap.getResolution();
    const vk::Viewport viewport{ .x = 0.0f, .y = 0.0f, .width = shadowRes, .height = shadowRes, .minDepth = 0.0f, .maxDepth = 1.0f };
    const vk::Rect2D scissor{ .offset = vk::Offset2D{ 0, 0 }, .extent = shadowExtent };
    vkCb.setViewport(0, { viewport });
    vkCb.setScissor(0, { scissor });

    ShadowMapGraphicsPipeline::RecordParams params{
        .descriptorSet = frameData.shadowDrawDescriptorSet,
        .ubo = frameData.ubo,
        // The main cull's buffers, written by the shadow cull (it runs first; see recordPrimaryPreScene).
        .meshInstanceBuffer = m_indirectCullComputePipeline.getOutMeshInstancesBuffer(),
        .vertexBuffer = Globals::meshDataManager.getVertexBuffer(),
        .indexBuffer = Globals::meshDataManager.getIndexBuffer(),
        .indirectCommandBuffer = m_indirectCullComputePipeline.getIndirectCommandBuffer(frameIdx),
        .drawCountBuffer = m_shadowCullComputePipeline.getDrawCountBuffer(frameIdx),
        .preprocessBuffer = m_staticMeshGraphicsPipeline.getOpaquePreprocessBuffer(frameIdx),
        .voxelCommandBuffer = m_indirectCullComputePipeline.getTreeVoxelCommandBuffer(frameIdx),
    };
    // The far shadow casters (recorded in the primary before the shadow cull; emptied when off).
    const TreeVoxelFarPipeline::Draw farShadow = m_treeVoxelFar.getShadowDraw(frameIdx);
    params.farInstances = farShadow.instances;
    params.farCommands = farShadow.commands;
    params.farMaxDraws = TreeVoxelFarPipeline::MAX_BUCKETS;
    m_shadowMapGraphicsPipeline.record(cb, params);
    cb.end();
}

// The NEAR GRASS CASCADE: the blades and the clutter within its reach into its own one-layer map (its pass begun in the
// primary after the cascades' pass). Desktop only.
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
    // The ground clutter in the same cascade (its draws are empty while it is off: recordClear).
    m_clutterPipeline.recordNearShadow(cb, frameIdx, frameData.ubo, Globals::meshDataManager.getVertexBuffer(), noiseView);
    cb.end();
}

// After the GI step (this frame's TLAS is built and visible to compute), both primaries, on the site map's tick only: the
// snow site map (Snow.md). The scene's readers sample it after this; the pre-scene ones (the culls, the wetness) read the
// window it held before (u_snow_siteReadOrigin).
void RendererState::recordSnowSite(vk::CommandBuffer primary, uint32 frameIdx)
{
    // THE INVALIDATIONS due now (invalidateSnowSite), into the class before the trace; while the map is off they go (the
    // next activation traces everything).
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
            // Clipped to the window the map holds (a slot outside it is another place; what scrolls in is traced fresh).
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
                else // the union with the last: never more dispatches than the cap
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
    m_snowSitePipeline.record(primary, frameIdx, m_snowSiteTick, params); // commits the traced window (a skipped tick retries)
    m_gpuProfiler.endScope(primary);
}

bool RendererState::snowCapsLive() const
{
    const WeatherSettings& w = Globals::settings.weather;
    return m_sceneViewCount == 1 && w.caps && w.snowDepth && snowActive() && m_snowSiteTick.active && m_snowSitePipeline.hasTrace();
}

// Desktop, right after the site trace (Snow.md "The caps"): the prepare over the window the site map HOLDS (its last
// recorded trace), or empty draws.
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

// Inline in the primary before the culls and the scene (Snow.md "The deformation"): the stamps the frame claimed
// (addSnowTrack / addSnowCrater, settled by the submission flush) and, on a window step, the maintenance. The site map is
// the one before this frame's trace (it runs after the GI step).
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

// After the GI step (this frame's TLAS is built and visible to compute), both primaries: the weather volume's rain
// occlusion trace - only while the UBO this frame was built with asks for it (buildUboRainOcclusion), so the trace
// and the sim's shelter test always agree - then the particle sim, which reads THIS frame's map.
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
    // The depth-writing scene stages are done: flush their writes and park the depth in its sampled /
    // read-only-attachment layout for the rest of the frame (AO, force march, the later scene stages,
    // TAA) and for next frame's readers; the motion target (their second colour attachment) goes to
    // SHADER_READ_ONLY for TAA and the AO temporal pass.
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

// The voxel march pass's draws as a cached secondary (desktop): it inherits SceneColor's voxel march pass.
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

// One phase of the static meshes' draws (StaticMeshGraphicsPipeline::RecordPhase) into a command buffer that is inside
// that phase's render pass. The Opaque phase writes the eye's descriptor set: it records first.
void RendererState::recordStaticMeshPhase(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex, int phase)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);
    FrameSubmission::FrameSlot& submission = m_submission.slot(frameIdx);
    setFullViewport(cb.getCommandBuffer());
    GrassPipeline::Draw grassDraw = m_grassPipeline.getDraw(frameIdx);
    // The far rings' slots (level-major): the simple fragment shader. A tweak that moves the split re-records.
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
        .grass = m_sceneViewCount == 1 ? &grassDraw : nullptr, // desktop only (the count is 0 while grass is off)
        .clutter = m_sceneViewCount == 1 ? &clutterDraw : nullptr, // the same (its draws are empty while it is off)
        .treeVoxelFar = m_sceneViewCount == 1 ? &treeVoxelFarDraw : nullptr, // the same
        .snowCaps = m_sceneViewCount == 1 ? &snowCapDraw : nullptr,          // the same (no draws while the caps are off)
        .voxelHitView = frameData.sceneColor.getVoxelHitView(),
        .voxelHitSampler = frameData.sceneColor.getDepthSampler(), // nearest: an integer target
    };
    // Each eye has its own descriptor set (per-eye AO + last frame's depth), so both eyes write their own.
    m_staticMeshGraphicsPipeline.record(cb, frameIdx, drawParams, (StaticMeshGraphicsPipeline::RecordPhase)phase);
}

// THE VOXEL MARCH PASS in the primary: begun and ended here (a secondary cannot begin one), between two opaque scene
// stage instances. inlineCb (VR: the primary's wrapper): the draws are recorded into it here; null (desktop): the cached
// secondary executes.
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

// AO trace+denoise for one eye (compute, no render pass); reads that eye's scene depth - so it runs
// AFTER the depth-writing scene stages - and writes that eye's AO, which NEXT frame's forward pass reads.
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

// Fog apply draw for one eye, inside the eye's scene-colour render pass (viewport set by the caller).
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

// Cloud march + temporal for one eye (compute, no render pass): reads this frame's scene depth, so it runs
// after the depth-writing stages; its result is composited by the "Cloud apply" scene stage.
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

// Desktop: the march and the temporal pass as two cached secondaries (recordPostSceneCompute interleaves them).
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

// Cloud apply draw for one eye, inside the eye's scene-colour render pass (the fog apply's viewport setup).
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

// The smoke apply draw (desktop). Recorded on every invalidation, so it is empty while the pipeline has no images (the
// stage is not executed then; ensureImages invalidates when it makes them).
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

// TAA resolve for one eye (compute, no render pass); reads that eye's scene colour + depth, writes its history.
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

// Particle GPU sim (begin/emit/simulate compute chain), its own secondary outside any render pass;
// executed right after the GI step (the TLAS build) and the rain occlusion trace. Reads LAST frame's scene depth for
// depth collision.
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

// Particle billboard draw for one eye, inside the eye's scene-colour render pass (after the cloud / fog apply: the
// particles fog themselves).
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

// Projected decal draw for one eye, inside the eye's scene-colour render pass right after the opaque
// forward draw (so particles/fog layer on top).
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

// Forcefield shell draw for one eye, inside the eye's scene-colour render pass after the debug
// overlays (so particles/fog layer on top of the bubbles). part splits the proxy draw and the
// union march into their own scene stages on desktop (see recordForceField); VR records Both.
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

// Force grid build + per-emitter force / point-query dispatches (outside any render pass, after the
// light grid). All dispatches ride mapped indirect buffers, so emitter/query changes never re-record.
void RendererState::recordForceCompute(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& cb = frameData.forceComputeCommandBuffer;
    beginComputeSecondary(cb);
    m_forceFieldPipeline.recordCompute(cb, frameIdx, frameData.ubo);
    cb.end();
}

// The union march's interval pass + the HALF-RES march itself (each its own render pass, executed
// before the scene stages on desktop): the analytic-tier proxies MIN-blend their ray intervals at
// half res, the march walks each covered half-res pixel once, and the "Force union blend" scene
// stage upsamples the result depth-aware into scene color. The render passes themselves begin and
// end in the PRIMARY (a secondary cannot begin one); these two render-pass-continue secondaries hold
// the draws, one per pass so the GPU profiler scopes them separately. Cached: every input is a
// per-slot handle (UBO, emitter/grid/indirect buffers, interval target, scene depth), the
// half-res toggle and the resizes already force a re-record, and the draws are indirect.
// Viewport/scissor are HALVED to match the targets (the FS maps uv back with x2). The march samples
// THIS frame's scene depth, so both passes run after the depth-writing scene stages.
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
    if (halfRes) // full-res mode has no march target (the secondary is then never executed)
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
    // One secondary per phase (recordPostSceneCompute interleaves them), every one begun and ended: a phase the frame
    // does not use (RT off, the blur off) is an empty secondary.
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

    // Fullscreen triangle in full-render-target UV space (like the composite), scissored to the viewport.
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
        // The fused motion blur (DLAA: motionBlurEnabled() is off while upscaling): this pass writes its velocity +
        // sub-tiles, as TAA does.
        .mbVelocityView = m_motionBlurPipeline.getVelocityView(),
        .mbSubTileView = m_motionBlurPipeline.getSubTileView(),
        .mbEnabled = motionBlurEnabled(),
    };
    m_dlssPipeline.record(cb, frameIdx, params);
    cb.end();
}

// The DLSS resolve, in the primary (Streamline records straight into it, every frame: the constants and the
// frame token are per frame): the motion vectors, then the upscale into TAA's resolved image, which the post
// chain reads as if TAA had written it.
void RendererState::recordDlssEvaluate(uint32 frameIdx, vk::CommandBuffer primary)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    const SceneColor& sceneColor = frameData.sceneColor;
    executeScoped(primary, "DLSS mvec", frameData.dlssCommandBuffer.getCommandBuffer());
    m_gpuProfiler.beginScope(primary, "DLSS");
    m_taaPipeline.beginExternalWrite(primary, frameIdx);

    // A viewport that does not fit the swapchain (the editor layout before it adapts to the window) is cropped
    // everywhere else, but DLSS cannot take it: its output would not fit, the render rect is clamped below the
    // feature's dynamic range (NGX InvalidParameter), and the output copy would run out of bounds (device lost -
    // slEvaluateFeature still returns OK when NGX fails inside it). Skip the upscale on such frames.
    // Nor a render or output size under NGX's minimum (a startup frame, a collapsed panel): skipped quietly, the output
    // keeps its last image - a logged failure would also hide a later real one (m_dlssFailed logs once).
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
    // The engine's NDC jitter in render pixels, y down (the viewport's y flip). Verified on screen (2026-09-28):
    // the opposite sign on either axis (the UE convention) wobbles and softens the image.
    const glm::vec2 jitterNdc(m_taaJitter);
    const glm::vec2 jitterPx(jitterNdc.x * (float)renderSize.x * 0.5f, -jitterNdc.y * (float)renderSize.y * 0.5f);

    // SL never enables NGX's output subrects: DLSS writes at (0, 0) only. A viewport at the origin (the game,
    // fullscreen) takes it straight into the resolved image; elsewhere (the editor panel) it lands in DLSS's own
    // output image and one copy moves it into place.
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

// Motion blur's own small passes: TAA wrote the velocity + sub-tiles (with TAA off, the velocity pass here does);
// the neighbour max; the composite gathers.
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
    // No resolve (TAA off, no DLSS): the pass is not recorded or executed at all (see recordCommandBuffers), so
    // the post chain reads this frame's scene colour directly instead of TAA's resolved image.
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

// The bloom chain (level 0 was written by the eye-adaptation histogram); the composite mixes level 0 in.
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

// The PER-FRAME half of GI: the work whose content changes frame to frame - one-shot static BLAS builds
// for meshes added since last frame, compaction copies whose size queries matured, the skinned BLAS rebuild
// from this frame's deformed vertices, the TLAS over this frame's live instance count, and the one-time
// probe-volume clear. Executed by the primary right before the cached GI secondary (recordGlobalIllum),
// which traces.
void RendererState::recordGlobalIllumPrep(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    CommandBuffer& prepCommandBuffer = frameData.giPrepCommandBuffer;
    vk::CommandBuffer vkPrepCommandBuffer = beginComputeSecondary(prepCommandBuffer);

    // RT master toggle off: nothing is built (no acceleration-structure churn - diagnostic A/B); the
    // cached secondary then holds only the sky map bake.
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

    // The skinning compute (executed earlier in the primary) wrote the deformed vertices that both the
    // one-time static build (for skinned output regions) and the per-frame skinned rebuild read.
    if (!m_skinned.getBlasBuilds().empty())
        fullBarrier(vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageWrite,
            vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR, vk::AccessFlagBits2::eShaderRead);

    // 1. Build BLASes for meshes added since last frame (one-time per mesh; LOD levels alias their
    // chain's RT-level BLAS and build nothing) plus any re-streamed meshes queued for a rebuild.
    if (m_rt.hasPendingBuilds(m_meshInfos.count()))
    {
        // Skinned output regions never build static BLASes, and a recycled slot below the watermark
        // had its build queued at addMeshInfos time; takeBuildList handles both and moves the watermark.
        const oc::vector<uint32> buildList = m_rt.takeBuildList(m_meshInfos.count());
        m_rt.accel().recordBuildBlas(frameIdx, vkPrepCommandBuffer, Globals::meshDataManager.getVertexBuffer(), Globals::meshDataManager.getIndexBuffer(),
            m_meshInfos.getBuffer().getBackingStoreAs<RendererVKLayout::MeshInfo>().data(), m_rt.getVertexCounts(), buildList,
            m_rtParams.blasCompaction);
        // No GI clear here: new meshes (terrain streaming!) leave the persistent probe volume intact.
        // Stale irradiance around new geometry self-corrects - embedded probes relocate out the next
        // frame (with a fast history re-sync), the rest re-converge at the temporal blend rate.
    }

    // 1a. Copy-compact BLASes whose size queries matured, and retire replaced originals.
    m_rt.accel().recordCompaction(frameIdx, vkPrepCommandBuffer);

    // Publish this frame slot's pending static BLAS-address changes (build/compaction/eviction) into its
    // own fenced address buffer. BEFORE the skinned rebuild, so a slot reused static->skinned keeps the
    // skinned per-slot address (written next), not a stale static value. Other slots pick up their copies
    // in their own frames -- static slots are never written here while they may be in flight.
    m_rt.accel().syncFrameAddresses(frameIdx);

    // 1b. Rebuild skinned meshes' BLASes every frame from this frame's deformed vertices, into this frame's
    // double-buffered slot (the other slot may still be referenced by the previous frame's in-flight TLAS).
    if (!m_skinned.getBlasBuilds().empty())
    {
        m_rt.accel().recordBuildSkinnedBlas(vkPrepCommandBuffer, frameIdx,
            Globals::meshDataManager.getVertexBuffer(), Globals::meshDataManager.getIndexBuffer(), m_skinned.getBlasBuilds());
        // Skinned BLAS builds -> the TLAS build below reads them.
        fullBarrier(vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR, vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
            vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR, vk::AccessFlagBits2::eAccelerationStructureReadKHR);
    }

    // 1c. This frame's TLAS over the LIVE instance count only (present() set it before this record): the
    // instance write and the build. PER FRAME because a build's primitive count is a recorded CPU value -
    // cached, it had to cover the whole capacity, which only ever doubles, so the build read and filtered
    // every slot of the largest scene seen. Always recorded, even at count 0 (an empty TLAS): a skipped
    // build would leave last frame's records, which may reference freed BLASes.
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

        // Instance write -> TLAS build. The build reads the instance buffer as SHADER_READ (AS_READ covers
        // the source acceleration structures, not the instance data); the static BLAS builds and compaction
        // above end in their own build -> build barriers.
        fullBarrier(vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageWrite,
            vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
            vk::AccessFlagBits2::eAccelerationStructureReadKHR | vk::AccessFlagBits2::eShaderRead);

        m_rt.accel().recordBuildTlas(vkPrepCommandBuffer, frameIdx, m_giProbePipeline.getTlasInstanceBuffer(frameIdx), liveCount);

        // TLAS build -> ray-query reads (the GI trace and RTAO compute, the forward fragment pass).
        fullBarrier(vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR, vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
            vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
            vk::AccessFlagBits2::eAccelerationStructureReadKHR | vk::AccessFlagBits2::eShaderStorageRead);
    }

    // 2. One-time clear of the persistent probe table/SH (it accumulates across frames thereafter).
    if (m_rtParams.giEnabled && m_giProbePipeline.needsClear())
    {
        m_giProbePipeline.recordClearPersistent(prepCommandBuffer);
        m_giProbePipeline.markCleared();
    }
    prepCommandBuffer.end();
}

// The CACHED half of GI (recorded only on invalidation frames, with the scene secondaries): the sky map
// bake and the probe trace (the TLAS it traces is built per frame, in recordGlobalIllumPrep). Everything
// per-frame rides the UBO (u_rt_gi*, u_gi, u_frameIndex, u_sceneFocus); the TLAS handle and the instance
// buffers are stable per slot between invalidations (ensureTlasCapacity / the instance-capacity growth
// both invalidate), and the RT / GI toggles re-record through their tweak callbacks.
void RendererState::recordGlobalIllum(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);
    FrameSubmission::FrameSlot& submission = m_submission.slot(frameIdx);
    CommandBuffer& globalIllumCommandBuffer = frameData.globalIllumCommandBuffer;
    frameData.giTraceRecorded = false;
    vk::CommandBufferInheritanceInfo globalIllumInheritanceInfo;
    vk::CommandBuffer vkGlobalIllumCommandBuffer = globalIllumCommandBuffer.begin(false, &globalIllumInheritanceInfo);

    // The sky map (GI miss rays + the ocean / terrain-film mirror rays + the skyRadiance(up) ambient in the
    // forward pass) is baked on EVERY frame, ahead of the RT toggle: the forward shaders sample it whether
    // or not anything is ray traced. Its own barriers order last frame's reads before the write and the
    // write before this frame's compute + fragment reads.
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

    // Make prior writes visible to the GI compute passes:
    //  - the light grid (compute storage writes) that the trace reuses to shade hits, and
    //  - the sun cascade shadow map depth writes (late/early fragment tests) that the trace samples.
    // The shadow render pass only synchronizes its depth writes to the FRAGMENT stage (for the main
    // pass); without this the compute trace samples the depth image with no dependency, which faults
    // NVIDIA (depth-compression metadata read from the wrong stage).
    fullBarrier(vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
        vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        vk::PipelineStageFlagBits2::eComputeShader,
        vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderSampledRead);

    // (The TLAS instance write + build are per frame, in recordGlobalIllumPrep, executed right before this.)

    // 5. Trace rays per clipmap probe and temporally blend irradiance into the SH. The probe set and
    // its toroidal window are derived from the SCENE FOCUS (this frame's u_sceneFocus in the UBO - the
    // player in game mode, else the camera); probes that scrolled in since the last TRACED frame (relative
    // to u_gi_prevFocus, buildUboRayTracing) are full-replaced rather than blended.
    // Gated by the GI toggle - the TLAS built above still serves RTAO and RT shadows when GI is off.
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

    // 6. Bake the traced probes into the irradiance volume the forward lit shaders sample (no-op while the
    // volume is off). Its own barriers: trace write -> bake read, bake write -> fragment read.
    m_giProbePipeline.recordVolumeBake(globalIllumCommandBuffer, frameIdx, frameData.ubo);

    // trace (SH write) -> fragment read in the main pass + vertex read (per-particle lighting)
    fullBarrier(vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageWrite,
        vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eVertexShader, vk::AccessFlagBits2::eShaderStorageRead);
    }

    globalIllumCommandBuffer.end();
}


namespace
{
    // Reversed-Z: the far plane / "no geometry" depth is 0.0 (shadow maps stay standard, cleared 1.0). [2] = the
    // opaque family's motion target: 0 = no object motion. A pass with fewer attachments ignores the extra values.
    constexpr oc::array<vk::ClearValue, 3> s_sceneClears{ vk::ClearColorValue{ std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 1.0f } }, vk::ClearDepthStencilValue{ 0.0f, 0 },
        vk::ClearColorValue{ std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 0.0f } } };

    // Between two scene render-pass instances: the previous instance's attachment writes -> this
    // instance's loadOp reads + writes. The stage passes cannot carry it - their dependency arrays
    // must stay identical for render-pass compatibility (see SceneColor).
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

// A compute->compute barrier waits for ALL earlier compute work in the queue, not only for the resource it protects:
// with each pass behind barriers of its own, three latency-bound passes ran one after the other, the SMs draining at
// every boundary. Here every pass of the group records one PHASE at a time (no barriers inside), and the group puts ONE
// barrier between phases - the passes of a phase run side by side. The barriers are the union of the passes' own:
//   in  - the depth (parked before), the sky map and the cloud shadow (compute), the TLAS (built in the GI step), this
//         slot's images last read by their applies (fragment) / temporal passes (compute), the far march's restart clear;
//   mid - a phase's storage writes -> the next phase's reads;
//   out - the results -> the scene stages' applies (fragment) and next frame's history reads (compute).
// "Renderer/Overlap compute" off: the same barriers around each pass alone, each in its own GPU scope (per-pass timing).
void RendererState::recordPostSceneCompute(uint32 frameIdx, vk::CommandBuffer primary)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    const auto group = [&](const TreeVolumePipeline::RecordParams* treeParams)
    {
        struct Pass
        {
            const char* name;
            uint32 phases;
            const char* const* phaseNames; // one GPU scope per pass per phase
        };
        static constexpr const char* AO_PHASES[] = { "RTAO trace", "RTAO temporal", "RTAO blur" };
        static constexpr const char* CLOUD_PHASES[] = { "Cloud march", "Cloud temporal" };
        static constexpr const char* TREE_PHASES[] = { "Far trees march", "Far trees temporal", "Far trees upsample" };
        const uint32 treePhases = treeParams ? m_treeVolume.marchPrepare(primary, *treeParams) : 0u;
        const oc::array<Pass, 3> passes{
            Pass{ "RTAO", m_rtaoParams.enabled ? m_rtaoPipeline.numPhases() : 0u, AO_PHASES },
            Pass{ "Cloud march", cloudsEnabled() ? CloudPipeline::NUM_PHASES : 0u, CLOUD_PHASES },
            Pass{ "Far trees", treePhases, TREE_PHASES },
        };
        const auto recordPhase = [&](uint32 pass, uint32 phase)
        {
            if (pass == 2)
            {
                m_treeVolume.recordMarchPhase(primary, frameIdx, phase, *treeParams);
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
            // One GPU scope per PHASE (its ends sit at the barriers) and inside it one per PASS. The passes of a phase run
            // one after the other in practice (Nsight GPU Trace, 2026-10-07: the cloud march and the far march back to
            // back, no overlap), so a pass's bottom-of-pipe stamp waits for nothing but its own dispatch: exact, free.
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

// Every cached secondary, on invalidation frames only (setHaveToRecordCommandBuffers).
// THE scene stage table (see RendererState.ixx): name, gate, cached secondary and per-eye inline recorder.
// Table order is draw order - the opaque group first (it writes the depth), then the layered group.
// The GI probe impostors WRITE depth (they sort among themselves through gl_FragDepth), so they run
// with the opaque scene; the AO trace and the decals then see them as geometry (debug only).
oc::array<RendererState::SceneStage, RendererState::NUM_SCENE_STAGES> RendererState::buildSceneStages(uint32 frameIdx)
{
    PerFrameData& f = m_perFrameData[frameIdx];
    const bool force = m_force.isEnabled();
    return {
        SceneStage{ "Static meshes",     true,  true,                             false, &f.staticMeshCommandBuffer,   &RendererState::recordStaticMesh,   &RendererState::recordStaticMeshInto },
        // [1], right after the voxel march pass (recordTreeVoxelMarchPass, which both primaries run after stage [0]): the
        // voxel lighting, the terrain film, the sky and the transparent set.
        SceneStage{ "Static meshes late", true, true,                             false, &f.staticMeshLateCommandBuffer, &RendererState::recordStaticMeshLate, &RendererState::recordStaticMeshLateInto },
        SceneStage{ "GI probe debug",    true,  m_giProbePipeline.isDebugEnabled(), false, &f.giProbeDebugCommandBuffer, &RendererState::recordGiProbeDebug, nullptr },
        SceneStage{ "Decals",            false, m_decalPipeline.isEnabled(),      false, &f.decalCommandBuffer,        &RendererState::recordDecals,       &RendererState::recordDecalsInto },
        SceneStage{ "Debug lines",       false, m_debugLinePipeline.hasBuffers(), true,  &f.debugLineCommandBuffer,    &RendererState::recordDebugLines,   nullptr },
        // The far-tree volume (TreeVolumePipeline; desktop only). With the fog on, the fog apply composites it
        // itself at its own distance (like the clouds); this stage is the fog-off path.
        // Fog off: with the clouds on, the cloud apply composites the trees itself (ordered by distance).
        SceneStage{ "Far trees apply",   false, farTreesActive() && !m_fogParams.enabled && !cloudsEnabled(), false, &f.farTreesApplyCommandBuffer, &RendererState::recordFarTreesApply, nullptr },
        // With the fog on, the fog apply composites the clouds itself (inside the fog); this stage is the fog-off path.
        SceneStage{ "Cloud apply",       false, cloudsEnabled() && !m_fogParams.enabled,                false, &f.cloudApplyCommandBuffer,   &RendererState::recordCloudApply,   &RendererState::recordCloudApplyInto },
        SceneStage{ "Fog apply",         false, m_fogParams.enabled,              false, &f.fogApplyCommandBuffer,     &RendererState::recordFogApply,     &RendererState::recordFogApplyInto },
        // The smoke volumes (SmokePipeline; desktop only), over the composited clouds and fog: the smoke takes the fog in
        // front of it itself, as a particle does.
        SceneStage{ "Smoke apply",       false, smokeActive(),                    false, &f.smokeApplyCommandBuffer,   &RendererState::recordSmokeApply,   nullptr },
        // The beam cards: the glow of the beams added with addBeamCard, over the fog like the fog apply's own columns.
        // Gated on this frame's count (uploaded in present, before the record).
        SceneStage{ "Beam cards",        false, m_beamCardPipeline.count(frameIdx) > 0, false, &f.beamCardCommandBuffer, &RendererState::recordBeamCards, &RendererState::recordBeamCardsInto },
        // The particles AFTER the cloud / far-tree / fog composites: those blend (layer + scene x T) over every pixel
        // whose depth is the sky or the far terrain, and a particle writes no depth, so a drop in front of a cloud was
        // dimmed by the cloud's transmittance. Each particle fogs itself instead (the froxel volume + aerial LUT, in
        // the vertex shader); the cost: a particle BEHIND a cloud or a far-tree layer now draws over it.
        SceneStage{ "Particles",         false, m_particles.isEnabled(),         false, &f.particleCommandBuffer,     &RendererState::recordParticles,    &RendererState::recordParticlesInto },
        // The force fields LAST, over the composited clouds, far trees and fog: those volumes write no depth, so a
        // bubble drawn before them was covered by every cloud and far tree that lies in front of the terrain behind it.
        // The bubbles are near the player, so they always stand in front of both. The opaque depth test still hides
        // them behind terrain and buildings; the cost is that the fog no longer lies over a bubble.
        SceneStage{ "Force shells",      false, force,                            false, &f.forceFieldCommandBuffer,   &RendererState::recordForceShells,  &RendererState::recordForceFieldBothInto },
        SceneStage{ "Force union blend", false, force,                            false, &f.forceUnionCommandBuffer,   &RendererState::recordForceUnion,   nullptr },
    };
}

void RendererState::recordSceneSecondaries(uint32 frameIdx)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    // Recorded even with no jobs: the dispatch is indirect (CPU-written dims per frame), so skinned
    // instances spawned later run without a re-record.
    recordSkinning(frameIdx);
    recordOceanSim(frameIdx); // executed only while an ocean is active (OceanParams::enabled)
    recordIndirectCull(frameIdx);
    recordLightGrid(frameIdx);
    recordForceCompute(frameIdx); // indirect dispatches: emitter/query changes never re-record
    recordParticleSim(frameIdx); // indirect dispatches: emitter/spawn changes never re-record
    recordTerrainWetness(frameIdx); // executed only while enabled ("Terrain/Water/Enabled")
    if (m_sceneViewCount == 1)
    {
        recordGrassCull(frameIdx);       // executed only while grass is on (grassActive)
        recordClutterCull(frameIdx);     // executed only while the clutter is on (clutterActive)
        recordGrassNearShadow(frameIdx); // executed only while its cascade is on (grassNearShadowActive)
    }
    recordShadowCull(frameIdx);
    recordShadowDraw(frameIdx);
    recordVolumetricFog(frameIdx); // shared scatter/integrate (center view in VR)
    recordEyeAdaptation(frameIdx); // shared (samples the left eye's resolved colour in VR)
    // Composite secondary draws into the desktop swapchain (the left eye / TAA-resolved colour); in VR
    // it's the desktop-window mirror, so it's recorded in both modes.
    recordComposite(frameIdx);
    recordGlobalIllum(frameIdx); // the cached GI half (sky map, TLAS instances + build, trace)
    // Per-eye forward set: the PREVIOUS slot's AO view (the forward pass reads last frame's AO,
    // reprojected - see sampleAOBilateral) + this slot's TLAS (UPDATE_AFTER_BIND). Both are stable per slot
    // between re-records: every RTAO recreateImages site (and the blur-radius tweak, which switches
    // the returned view) forces a re-record, and a TLAS handle change (first build / capacity growth)
    // is caught by ensureTlasCapacity in recordCommandBuffers, which invalidates.
    for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
    {
        m_staticMeshGraphicsPipeline.updateAODescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(),
            m_rtaoPipeline.getAOView((frameIdx + 1) % RendererVKLayout::NUM_FRAMES_IN_FLIGHT, eye), m_rtaoPipeline.getAOSampler());
        if (const vk::AccelerationStructureKHR tlas = m_rt.accel().getTlas(frameIdx))
            m_staticMeshGraphicsPipeline.updateTlasDescriptor(frameData.staticMeshPipelineDescriptorSet[eye].getDescriptorSet(), tlas);
    }
    // The remaining per-eye screen-space passes (scene stages, AO, fog apply, TAA) are recorded
    // inline in the primary in VR (recordPrimaryVR); on desktop they stay cached secondaries (one eye).
    if (m_sceneViewCount == 1)
    {
        for (const SceneStage& stage : buildSceneStages(frameIdx))
            if (!stage.gateRecording || stage.enabled)
                (this->*stage.recordCached)(frameIdx);
        recordTreeVoxelMarch(frameIdx); // after "Static meshes": that stage's record writes the set this one binds
        recordForceMarch(frameIdx);
        recordAO(frameIdx);
        recordClouds(frameIdx);
        if (taaActive()) // bypassed entirely when off - nothing to record or execute
            recordTaa(frameIdx);
        if (dlssActive()) // replaces TAA: its motion vector pass (the upscale is recorded per frame)
            recordDlss(frameIdx);
        if (motionBlurEnabled()) // the same
            recordMotionBlur(frameIdx);
        if (bloomEnabled())
            recordBloom(frameIdx);
    }
}

// The primary's pre-scene stages, shared by both view modes: skinning, ocean sim, the culls, the light
// grid, force + particle compute, terrain wetness, the sun shadow cascades. Enable toggles are tested
// here (the primary is re-recorded every frame) so they take effect at once; the cached secondaries
// then just go unexecuted.
void RendererState::recordPrimaryPreScene(uint32 frameIdx, vk::CommandBuffer primary)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    // Skin first: deforms skinned meshes into their output vertex regions, which the cull / forward /
    // shadow passes then consume as ordinary static geometry.
    if (m_skinned.hasJobs())
        executeScoped(primary, "Skinning", frameData.skinningCommandBuffer.getCommandBuffer());
    // FFT ocean simulation (spectrum -> IFFT -> maps + mips); the forward ocean vertex shader and
    // the ocean fragment shader sample the maps. Skipped entirely while no ocean is active (the maps
    // rest in SHADER_READ_ONLY, so the samplers stay valid).
    if (m_oceanSimPipeline.isOceanEnabled())
        executeScoped(primary, "Ocean sim", frameData.oceanSimCommandBuffer.getCommandBuffer());
    // The sun shadow cascades FIRST: the shadow cull writes the main cull's out buffers and the shadow draw borrows the
    // static mesh pass's opaque DGC scratch, so both are free again before the main cull and the scene.
    // RT sun shadows replace the cascades entirely (forward pass traces, GI uses per-probe sun rays).
    const bool shadowCascades = !m_rtParams.effectiveSunShadow();
    // The cull output (CullOutInstances), the far voxel lists and the scene's colour / motion targets (SceneColor's shared
    // ones) are ONE copy for all frame slots: the previous frame's reads of them (the draws' vertex, tessellation and
    // fragment stages, the indirect fetch, the far scatter's compute, TAA / DLSS / eye adaptation / the composite, the VR
    // copy) finish before this frame's culls write them and its first scene stage clears the targets. Execution only
    // (write after read; the stage passes' clear from UNDEFINED chains on through their colour-output dependency). The
    // shadow cascades' pass waits for the same fragment + compute work a moment later anyway (ShadowMap's render pass).
    const vk::MemoryBarrier2 sharedOutputsBarrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eDrawIndirect | vk::PipelineStageFlagBits2::eVertexAttributeInput
            | vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eTessellationControlShader
            | vk::PipelineStageFlagBits2::eTessellationEvaluationShader | vk::PipelineStageFlagBits2::eFragmentShader
            | vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eCopy | vk::PipelineStageFlagBits2::eBlit,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eClear | vk::PipelineStageFlagBits2::eCopy
            | vk::PipelineStageFlagBits2::eColorAttachmentOutput,
    };
    primary.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &sharedOutputsBarrier });
    // The far voxel trees' and far shadow casters' inputs (only while their chunks are listed: the record pool exists).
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
        // The far shadow casters (the far ring's trees as billboards, TreeVoxelFarPipeline): inline, the chunk count
        // changes per frame. Off, their draws are emptied.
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
        // The shadow draw's reads of the shared buffers (the commands, the instance indices, the instances, the DGC
        // scratch) before the main cull's clear + writes and the scene execute's preprocess writes.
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
    // The cull has read last frame's node transforms: replace them with this frame's for next frame's cull
    // (the motion vectors; see InstanceStream). A primary command: the live node count changes per frame.
    m_instances.recordPrevCopy(primary, frameIdx, oc::min(m_instances.getNumTransforms(), m_instances.getMaxRenderNodes()));
    executeScoped(primary, "Light grid", frameData.lightGridCommandBuffer.getCommandBuffer());
    // Forcefield grid build + force/query compute (Force library readbacks land ~2 frames later).
    if (m_force.isEnabled())
        executeScoped(primary, "Force compute", frameData.forceComputeCommandBuffer.getCommandBuffer());
    // (The particle sim and the rain occlusion trace run after the GI step: recordRainAndParticleSim.)
    // Terrain wetness clipmap: decay + re-wet under this frame's live ocean surface (after the ocean
    // sim, before the forward pass samples it). Runs on tick frames only (the wetness tick, decided in
    // the UBO build that this frame carries); skipped while disabled: the shader presence flag is 0.
    if (Globals::settings.terrain.wetEnabled && m_terrain.isWetnessTicking())
        executeScoped(primary, "Terrain wetness", frameData.terrainWetnessCommandBuffer.getCommandBuffer());
    // The snow's tracks: this frame's stamps (and the windows' maintenance on a step), before every reader.
    recordSnowDeform(primary, frameIdx);
    // Grass patch cull (desktop): the draws "Static meshes" executes. Off, the count is cleared instead, so the
    // recorded draw draws nothing.
    if (m_sceneViewCount == 1)
    {
        if (grassActive())
            executeScoped(primary, "Grass cull", frameData.grassCullCommandBuffer.getCommandBuffer());
        else
            m_grassPipeline.recordClear(primary, frameIdx);
        // The ground clutter: cull + bucket layout + sort. Off (or no ground this frame), its draws are emptied.
        if (clutterActive() && m_groundTableValid)
            executeScoped(primary, "Clutter cull", frameData.clutterCullCommandBuffer.getCommandBuffer());
        else
            m_clutterPipeline.recordClear(primary, frameIdx);
        // The far voxel trees: their records expanded, culled and bucketed (inline: the chunk count changes per frame).
        // Off, their draws are emptied.
        if (m_treeVoxelFarListed)
        {
            m_gpuProfiler.beginScope(primary, "Far voxel trees");
            m_treeVoxelFar.record(primary, frameIdx, farParams());
            m_gpuProfiler.endScope(primary);
        }
        else
            m_treeVoxelFar.recordClear(primary, frameIdx);
    }
    // The NEAR GRASS CASCADE: its own map, after the grass and clutter culls. Off, the receivers do not read it
    // (u_grass_nearRange = 0).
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

// ---- VR: per-eye screen-space chain (opaque scene -> AO -> layered scene stages -> TAA), recorded inline ----
// GI (TLAS build + probe trace) and fog scatter/integrate are shared (built once for the centre view);
// each eye's scene/AO/TAA then runs against its own images, then eye adaptation and the per-eye LDR
// composites. Two scene render-pass instances per eye, the same split as the desktop path: the static
// meshes WRITE the depth, then it turns read-only + sampled for the AO trace and the layered stages.
void RendererState::recordPrimaryVR(uint32 frameIdx, CommandBuffer& commandBuffer)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    vk::CommandBuffer vkCommandBuffer = commandBuffer.getCommandBuffer();
    SceneColor& sceneColor = frameData.sceneColor;
    const vk::Rect2D sceneArea{ .offset = vk::Offset2D{ m_renderRect.min.x, m_renderRect.min.y }, .extent = vk::Extent2D{ sceneColor.getWidth() - m_renderRect.min.x, sceneColor.getHeight() - m_renderRect.min.y } };

    m_gpuProfiler.beginScope(vkCommandBuffer, "GI");
    vk::CommandBuffer vkGiPrepCommandBuffer = frameData.giPrepCommandBuffer.getCommandBuffer();
    vk::CommandBuffer vkGlobalIllumCommandBuffer = frameData.globalIllumCommandBuffer.getCommandBuffer();
    executeScoped(vkCommandBuffer, "BLAS builds", vkGiPrepCommandBuffer); // per-frame BLAS work, then the cached rest
    executeScoped(vkCommandBuffer, "TLAS + probe trace", vkGlobalIllumCommandBuffer);
    m_gpuProfiler.endScope(vkCommandBuffer);
    recordSnowSite(vkCommandBuffer, frameIdx);           // traces this frame's TLAS (on its tick)
    recordRainAndParticleSim(vkCommandBuffer, frameIdx); // traces this frame's TLAS
    if (m_fogParams.enabled)
        executeScoped(vkCommandBuffer, "Volumetric fog", frameData.volumetricFogCommandBuffer.getCommandBuffer());

    // The same stage table the desktop path executes; VR records the stages inline instead, skipping
    // the ones with no inline recorder (the debug overlays).
    const oc::array<SceneStage, NUM_SCENE_STAGES> stages = buildSceneStages(frameIdx);
    bool layered = false;
    for (const SceneStage& stage : stages)
        layered = layered || (!stage.opaque && stage.enabled && stage.recordInline);

    for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
    {
        m_gpuProfiler.beginScope(vkCommandBuffer, eye == 0 ? "Eye L" : "Eye R");
        // This eye's forward set (last frame's AO view + TLAS) is written at scene-record time (recordSceneSecondaries).
        // The opaque stages write this eye's depth, in TWO instances around the voxel march pass (as the desktop path):
        // "Static meshes" (stage [0]), the march, then the other opaque stages ("Static meshes late" first).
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

        // Scene colour -> TAA compute sampled read. Explicit image barrier (not a global memory barrier -
        // see the desktop path) naming this eye's colour layer so the finalLayout transition at
        // endRenderPass is actually resolved for the compute read.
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
        recordTaaInto(commandBuffer, frameIdx, eye); // resolve into this eye's history
        m_gpuProfiler.endScope(vkCommandBuffer);
    }

    // Eye adaptation samples the left eye's resolved colour (shared exposure, no per-eye flicker).
    executeScoped(vkCommandBuffer, "Eye adaptation", frameData.eyeAdaptCommandBuffer.getCommandBuffer());

    // Tonemap each eye's TAA-resolved colour into its LDR composite target (copied into the OpenXR
    // eye swapchains in present()). TAA left the resolved images in GENERAL with a write->read barrier.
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
    m_gpuProfiler.endScope(vkCommandBuffer); // VR composite
}

// ---- Desktop: GI -> fog -> scene opaque (writes the depth) -> RTAO -> force passes -> scene forward
// (the layered stages, depth read-only + sampled) -> TAA -> eye adaptation ----
// THERE IS NO DEPTH PREPASS. The opaque scene stages write THE scene depth; one barrier then parks it
// read-only, and everything that reads this frame's depth runs after that point: the AO trace (whose
// result the NEXT frame's forward pass reads), the force march, the layered scene stages and TAA.
void RendererState::recordPrimaryDesktop(uint32 frameIdx, vk::CommandBuffer vkCommandBuffer)
{
    PerFrameData& frameData = m_perFrameData[frameIdx];
    SceneColor& sceneColor = frameData.sceneColor;
    const vk::Rect2D sceneArea{ .offset = vk::Offset2D{ m_renderRect.min.x, m_renderRect.min.y }, .extent = vk::Extent2D{ sceneColor.getWidth() - m_renderRect.min.x, sceneColor.getHeight() - m_renderRect.min.y } };

    m_gpuProfiler.beginScope(vkCommandBuffer, "GI");
    vk::CommandBuffer vkGiPrepCommandBuffer = frameData.giPrepCommandBuffer.getCommandBuffer();
    vk::CommandBuffer vkGlobalIllumCommandBuffer = frameData.globalIllumCommandBuffer.getCommandBuffer();
    executeScoped(vkCommandBuffer, "BLAS builds", vkGiPrepCommandBuffer); // per-frame BLAS work, then the cached rest
    executeScoped(vkCommandBuffer, "TLAS + probe trace", vkGlobalIllumCommandBuffer);
    m_gpuProfiler.endScope(vkCommandBuffer);
    recordSnowSite(vkCommandBuffer, frameIdx);           // traces this frame's TLAS (on its tick)
    recordSnowCaps(vkCommandBuffer, frameIdx);           // reads the map it holds now
    recordRainAndParticleSim(vkCommandBuffer, frameIdx); // traces this frame's TLAS
    // Fog scatter/integrate compute (the integrated grid was cleared to "no fog" at init when disabled).
    if (m_fogParams.enabled)
        executeScoped(vkCommandBuffer, "Volumetric fog", frameData.volumetricFogCommandBuffer.getCommandBuffer());
    // The forward set's AO view (LAST frame's) + TLAS are written at scene-record time (recordSceneSecondaries).

    // The scene renders as ONE render-pass instance per stage: timestamps are illegal inside a
    // SECONDARY_COMMAND_BUFFERS subpass (so the GPU profiler needs the split), and the depth switches
    // from written to read-only between the two groups. SceneColor's stage variants - the first clears,
    // the last hands colour to TAA - are compatible with the pass the secondaries/pipelines were built
    // against, since only load/store ops and layouts differ. The deps must stay identical for that
    // compatibility, so the inter-instance attachment hazards get an explicit barrier.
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
            // THE VOXEL MARCH PASS after "Static meshes" (every other opaque draw is in the depth), before "Static meshes
            // late" (whose first draw lights the march's hits). Its own pass: the scene depth + the voxel hit target.
            if (&stage == &stages[0])
            {
                sceneInstanceBarrier(vkCommandBuffer);
                recordTreeVoxelMarchPass(vkCommandBuffer, frameIdx, 0, nullptr);
            }
        }
    recordSceneOpaqueToSampled(vkCommandBuffer, sceneColor, 0);
    m_gpuProfiler.endScope(vkCommandBuffer); // Scene opaque

    // RTAO, the cloud march + temporal and the far-tree march, interleaved: each reads this frame's (now read-only)
    // depth; the "Cloud apply" / "Far trees apply" scene stages composite the latter two.
    recordPostSceneCompute(frameIdx, vkCommandBuffer);

    // The smoke march + temporal pass: reads this frame's depth; the "Smoke apply" scene stage composites it.
    if (smokeActive())
    {
        m_gpuProfiler.beginScope(vkCommandBuffer, "Smoke march");
        recordSmokeMarch(frameIdx);
        m_gpuProfiler.endScope(vkCommandBuffer);
    }

    // The union march's interval pass + the half-res march: their render passes begin/end HERE (a
    // secondary cannot begin one), the draws are cached secondaries (recordForceMarch). Gated like the
    // force compute and the two force scene stages: with the field off the passes would only clear their
    // targets for a 0-vertex draw.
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

    // The stages layered over the opaque scene: the depth is their READ-ONLY attachment, which they
    // also sample (decals, soft particles, force shells, fog apply). None of their pipelines writes depth.
    m_gpuProfiler.beginScope(vkCommandBuffer, "Scene forward");
    for (const SceneStage& stage : stages)
        if (!stage.opaque)
            runStage(stage);
    m_gpuProfiler.endScope(vkCommandBuffer); // Scene forward

    // SceneColor's render pass has no 0->EXTERNAL dependency of its own (must stay dependency-identical
    // to the swapchain pass, see SceneColor.cpp), so its finalLayout->SHADER_READ_ONLY transition at
    // endRenderPass is only ordered by the implicit (no-access) end dependency. An explicit image
    // barrier naming the colour image is what actually resolves that transition for TAA's compute read
    // (a global vk::MemoryBarrier2 was insufficient - validation still saw it as an unsynchronized
    // layout-transition read). Same-layout SHADER_READ_ONLY->SHADER_READ_ONLY, sync-only.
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
    // No resolve: eye adaptation (compute) and the composite (fragment) sample this image
    // instead of TAA's resolved one, so the read must be visible to both stages.
    if (!resolveActive())
        colorToTaaImg.dstStageMask |= vk::PipelineStageFlagBits2::eFragmentShader;
    vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &colorToTaaImg });
    // Disabled TAA is skipped outright (it used to run a full-screen copy with feedback 0). DLSS replaces it and
    // writes the same resolved image.
    if (taaActive())
        executeScoped(vkCommandBuffer, "TAA", frameData.taaCommandBuffer.getCommandBuffer());
    else if (dlssActive())
        recordDlssEvaluate(frameIdx, vkCommandBuffer);
    // Motion blur: reads the resolved colour, writes the image the composite tonemaps (its own barriers).
    if (motionBlurEnabled())
        executeScoped(vkCommandBuffer, "Motion blur", frameData.motionBlurCommandBuffer.getCommandBuffer());
    // Eye adaptation: reads the resolved colour (TAA barrier above), writes the exposure the composite reads.
    // The unblurred one: the blur moves light around, it does not change the exposure.
    executeScoped(vkCommandBuffer, "Eye adaptation", frameData.eyeAdaptCommandBuffer.getCommandBuffer());
    // Bloom: its level 0 came out of the histogram pass above; the chain, then the composite mixes it in.
    if (bloomEnabled())
        executeScoped(vkCommandBuffer, "Bloom", frameData.bloomCommandBuffer.getCommandBuffer());
}

void RendererState::recordCommandBuffers()
{
    const uint32 frameIdx = m_swapChain.getCurrentFrameIndex();
    PerFrameData& frameData = m_perFrameData[frameIdx];

    // Streamed textures: refresh swapped bindless slots in this frame slot's sets before anything
    // records against them (safe here: present() waited this slot's fence, and the texture
    // arrays are UPDATE_AFTER_BIND for the cached CBs).
    ProfileScope descriptorScope("Bindless descriptor writes", EProfileCategory::Renderer);
    m_textures.applyPendingWrites(frameIdx);

    // This slot's TLAS, sized to the instance capacity, BEFORE anything records: every secondary that bakes
    // the handle (GI, RTAO, fog) and the forward set's descriptor are written from it below, and a handle
    // change (first build / capacity growth) invalidates them all. Nothing to trace without RT or instances.
    if (m_rtParams.enabled && m_instances.getInstanceCount() > 0 && m_rt.accel().ensureTlasCapacity(frameIdx, m_rt.getMaxTlasInstances()))
        setHaveToRecordCommandBuffers();

    const bool recordScene = !frameData.updated && m_instances.getInstanceCount() > 0;

    // Baked terrain-data cascades: point this slot's sets at the active ping-pong image
    // (UPDATE_AFTER_BIND, like the AO/TLAS bindings - a re-bake swaps images without re-recording
    // anything). The ocean passes read them for water depth/level (shoaling, surf, swash, land cull).
    // Rewritten only when this slot's sets re-record (recreated sets always come with a
    // setHaveToRecordCommandBuffers) or the ping-pong flipped since this slot last wrote (generation).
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
        // The wetness clipmap, the GI sky map and the cloud shadow map never change handle; rewritten
        // alongside so a recreated set gets them.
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
        // The per-frame GI half: one-shot BLAS builds / compaction / the skinned rebuild, the live-count TLAS.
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
    // From the UI's deep-copied snapshot, never ImGui::GetDrawData(): the next widget pass (a job)
    // calls ImGui::NewFrame mid-frame, which invalidates the live draw lists. Null until the first
    // UI::render (frame 0) - the empty secondary CB still executes fine.
    if (m_imguiDrawData)
        ImGui_ImplVulkan_RenderDrawData(static_cast<ImDrawData*>(const_cast<void*>(m_imguiDrawData)), vkImguiCommandBuffer, nullptr);
    frameData.imguiCommandBuffer.end();

    imguiScope.stop();

    // The primary is re-recorded EVERY frame (timestamps, per-frame barriers, executeCommands of the
    // cached secondaries) - the steady-state cost of this function lives here.
    ProfileScope primaryScope("Record primary", EProfileCategory::Renderer);
    CommandBuffer& commandBuffer = frameData.primaryCommandBuffer;
    vk::CommandBuffer vkCommandBuffer = commandBuffer.begin(true);
    // GPU pass timings: timestamps live in the primary (re-recorded every frame) and OUTSIDE render
    // passes only; results are collected by a job kicked in beginFrame when this slot's fence is next
    // waited - join it before beginRecord resets the slot's scope list + query pool it reads.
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

    // A smoke volume's fill (a new volume; at most one per frame), before every reader of the volumes.
    if (m_smokePipeline.hasWork())
    {
        m_gpuProfiler.beginScope(vkCommandBuffer, "Smoke fill");
        m_smokePipeline.record(commandBuffer, frameIdx);
        m_gpuProfiler.endScope(vkCommandBuffer);
    }
    // The smoke simulation's step, before every reader of the volumes.
    if (smokeSimActive())
    {
        m_gpuProfiler.beginScope(vkCommandBuffer, "Smoke sim");
        recordSmokeSim(frameIdx);
        m_gpuProfiler.endScope(vkCommandBuffer);
    }
    // The ground fog's step (this frame's cascades: buildUboSmoke), before every reader of its map (the sun shadow, the
    // smoke march). A frame without it drops the map: the next step starts a new one.
    if (m_groundFogActive)
    {
        m_gpuProfiler.beginScope(vkCommandBuffer, "Ground fog");
        recordSmokeGroundFog(frameIdx);
        m_gpuProfiler.endScope(vkCommandBuffer);
    }
    else
        m_groundFogMapTexel = 0.0f;
    // The smoke's sun optical-depth volume (this frame's cascades: buildUboSmoke), before every reader (the scene, the
    // smoke march).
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
        // The cloud shadow map, before every reader (the sky clouds, fog scatter, the scene, the cloud march).
        if (m_cloudShadowDrawCount != 0)
        {
            m_gpuProfiler.beginScope(vkCommandBuffer, "Cloud shadow");
            m_cloudPipeline.recordShadow(commandBuffer, frameIdx, m_perFrameData[frameIdx].ubo, oc::span<const CloudPipeline::ShadowDraw>(m_cloudShadowDraws.data(), m_cloudShadowDrawCount));
            m_gpuProfiler.endScope(vkCommandBuffer);
        }
        // The clouds of the GI sky map (reflections, GI miss rays, sky SH), before GI bakes the sky map.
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
    // Outside the instance gate above: the preview draws nothing of the scene, so it works in an empty world too.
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

// THE SWAPCHAIN PASS, in a primary of its own (2026-10-11): the only batch that waits for the acquired image. With the
// whole frame in one primary, its batch waited on the acquire semaphore before ANY of it ran - the driver starts a batch
// only once its wait semaphores signal, whatever the stage mask - and the image is released only after the previous
// frame's present: a gap after every GPU frame. Now the work batch is submitted before the acquire (present()) and
// starts at once; this one, recorded after the acquire (it names the image's framebuffer), waits alone. The composite
// reads what the work batch wrote through the work batch's own barriers: a barrier's second scope reaches every command
// later in submission order, the next batch included.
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
