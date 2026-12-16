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

Renderer& RendererState::self() { return static_cast<Renderer&>(*this); }

RendererState::~RendererState()
{
    // A headless server never initializes the renderer: nothing to wait on or shut down (the Vulkan loader aborts on a
    // wait on the null queue, and ImGui_ImplVulkan_Shutdown dereferences a backend that was never created).
    if (!m_initialized)
        return;
    auto waitResult = Globals::device.graphicsQueueWaitIdle();
    if (waitResult != vk::Result::eSuccess)
    {
        assert(false && "Failed to wait for device idle in RendererVK::~RendererVK");
    }
    // Pending texture frees are not processed here: ~TextureManager destroys every texture wholesale (init_seg XCU4).
    Globals::textureStreamer.shutdown(); // stop the disk worker + retire swapped-out images while the device is idle
    Globals::meshStreamer.shutdown();
    m_vrEyes.destroy();
    m_gpuProfiler.destroy();
    ImGui_ImplVulkan_Shutdown();
}

bool Renderer::initialize(Window& window, EValidation validation, EVr vr)
{
    ProfileScope scope("Renderer::initialize", EProfileCategory::Renderer);

    // Disable layers we don't care about for now to eliminate potential issues
    _putenv("DISABLE_LAYER_NV_OPTIMUS_1=True");
    _putenv("DISABLE_VULKAN_OW_OVERLAY_LAYER=True");
    _putenv("DISABLE_VULKAN_OW_OBS_CAPTURE=True");
    _putenv("DISABLE_VULKAN_OBS_CAPTURE=True");

    // Per-worker staging for the lock-free submission surface (requires the JobSystem first).
    assert(Globals::jobSystem.getNumContexts() != 0 && "initialize the JobSystem before the Renderer");
    m_debugLineVerts.initialize();
    m_particles.initialize();
    m_force.initialize([this]() { waitForGpuAndFlushStaging(); }, [this]() { setHaveToRecordCommandBuffers(); });

    // Settings are registered (main) before this: a Saved value is live when the swapchain and pipelines are made.
    attachSettingsListeners();
    registerUboLocks();
    // Aftermath's GPU crash dumps BEFORE the Vulkan device exists: enabled after it, a device lost writes no dump.
    m_gpuCrashTracker.Initialize(false);
    if (!initDeviceAndSwapchain(window, validation, vr))
        return false;
    initPipelines();
    initPerFrameResources();
    initSharedBuffers();

    m_initialized = true; // headless server mode never calls initialize; renderer-touching paths gate on this
    return true;
}

bool RendererState::initDeviceAndSwapchain(Window& window, EValidation validation, EVr vr)
{
    Globals::meshStreamer.initialize();

    glslang::InitializeProcess();
    const bool enableValidationLayers = (validation == EValidation::ENABLED);
    if (enableValidationLayers)
    {
        _putenv("VK_LAYER_PRINTF_ENABLE=1");
        _putenv("VK_LAYER_PRINTF_TO_STDOUT=0");
    }
    if (vr == EVr::ENABLED)
    {
        m_taaParams.taaFeedback *= 0.5f; // Reduce blur for VR
        Globals::openXR.initInstanceAndSystem();
    }

    // Streamline (desktop only) loads before the instance and device, which take its requirements. No sl.log: messages go to the engine log.
    if (vr != EVr::ENABLED)
        Streamline::load(oc::string(), m_dlssParams.verboseLog);

    Globals::instance.initialize(window, enableValidationLayers);
    Globals::instance.setBreakOnValidationLayerError(enableValidationLayers);
    Globals::device.initialize();

    if (Globals::openXR.isEnabled())
    {
        if (!Globals::openXR.createSession(Globals::instance.getInstance(), Globals::device.getPhysicalDevice(),
            Globals::device.getDevice(), Globals::device.getGraphicsQueueIndex(), 0))
        {
            printf("Renderer: failed to create OpenXR session, continuing without VR.\n");
            Globals::openXR.destroy(); // clears isEnabled()
        }
    }

    window.getWindowSize(m_windowSize);
    m_surface.initialize(window);
    assert(m_surface.deviceSupportsSurface());

    m_swapChain.initialize(m_surface, RendererVKLayout::NUM_FRAMES_IN_FLIGHT, Globals::settings.renderer.vsync);
    m_viewportRect.max = glm::ivec2(m_swapChain.getLayout().extent.width, m_swapChain.getLayout().extent.height);
    updateRenderExtent();
    updateRenderRect();
    m_staticMeshGraphicsPipeline.setMipLodBias(dlssMipBias());

    m_gpuProfiler.initialize();

    Globals::stagingManager.initialize();
    Globals::textureStreamer.initialize();
    Globals::meshDataManager.initialize(RendererVKLayout::INITIAL_VERTEX_DATA, RendererVKLayout::INITIAL_INDEX_DATA);

    m_renderPass.initialize(m_swapChain);
    m_framebuffers.initialize(m_renderPass, m_swapChain);

    initImgui(window);
    return true;
}

void RendererState::initPipelines()
{
    const vk::Extent2D ext = m_swapChain.getLayout().extent; // the post chain (after the TAA / DLSS resolve)
    const vk::Extent2D renderExt = renderExtent();          // the scene's render-size targets

    // Every shader includes the UBO declaration. Nothing is baked yet: a locked field bakes once a frame is built.
    setUboDeclaration();
    initBindlessTextures(); // the layout cap the pipelines below bake in comes from here

    // Instance stream and scene tables first: every pipeline below is sized from their capacities.
    m_instances.initialize(RendererVKLayout::INITIAL_UNIQUE_MESHES,
        [this]() { waitForGpuAndFlushStaging(); }, [this]() { setHaveToRecordCommandBuffers(); },
        [this](uint32 maxInstances) { m_indirectCullComputePipeline.resizeInstanceBuffers(maxInstances); }); // the shadow cull's too

    m_submission.initialize([this]() { waitForGpuAndFlushStaging(); }, [this]() { setHaveToRecordCommandBuffers(); });

    // Growth: GPU idle, the table re-creates its buffer, then onGrown resizes what depends on the capacity.
    const auto onGpuIdle = [this]() { waitForGpuAndFlushStaging(); };
    constexpr vk::BufferUsageFlags2 tableUsage = vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eTransferDst;
    m_meshInfos.initialize("MeshInfos", RendererVKLayout::INITIAL_UNIQUE_MESHES, RendererVKLayout::MESH_MATERIAL_INDEX_LIMIT,
        tableUsage, onGpuIdle, [this](uint32 capacity) { onUniqueMeshCapacityGrown(capacity); });
    m_materials.initialize("MaterialInfos", RendererVKLayout::INITIAL_UNIQUE_MATERIALS, RendererVKLayout::MESH_MATERIAL_INDEX_LIMIT,
        tableUsage, onGpuIdle, [this](uint32 capacity) { setHaveToRecordCommandBuffers(); printf("Renderer: grew material capacity to %u\n", capacity); });
    m_instanceOffsets.initialize("InstanceOffsets", RendererVKLayout::INITIAL_INSTANCE_OFFSETS, UINT32_MAX,
        tableUsage, onGpuIdle, [this](uint32 capacity) { setHaveToRecordCommandBuffers(); printf("Renderer: grew instance offset capacity to %u\n", capacity); });

    m_sceneViewCount = Globals::openXR.isEnabled() ? 2u : 1u;

    initSceneColors(renderExt);
    const vk::RenderPass sceneRenderPass = m_perFrameData[0].sceneColor.getRenderPass();
    // The depth-writing stages' pipelines: the opaque family, with the motion target (SceneColor).
    const vk::RenderPass opaqueRenderPass = m_perFrameData[0].sceneColor.getOpaqueRenderPass();

    m_staticMeshGraphicsPipeline.initialize(opaqueRenderPass, m_perFrameData[0].sceneColor.getVoxelMarchRenderPass(), m_meshInfos.capacity(),
        m_textures.getLayoutCap(), m_sceneViewCount > 1);
    m_rtaoPipeline.initialize(&m_rtaoParams, renderExt.width, renderExt.height, m_textures.getLayoutCap(), m_textures.getDescriptorCount(), m_sceneViewCount);
    m_oceanSimPipeline.initialize();

    m_terrainWetnessPipeline.initialize();
    m_snowDeformPipeline.initialize();
    m_snowCapPipeline.initialize();
    m_grassPipeline.initialize((uint32)m_grassParams.bladesPerPatch, grassRingLayout().lodBlades);
    m_clutterPipeline.initialize(m_textures.getLayoutCap(), m_textures.getDescriptorCount());
    m_treeVoxelFar.initialize();
    m_volumetricFogPipeline.initialize();
    m_volumetricFogPipeline.initializeApply(sceneRenderPass, m_sceneViewCount);
    m_cloudPipeline.initialize(renderExt.width, renderExt.height, sceneRenderPass, m_sceneViewCount);
    m_smokePipeline.initialize(sceneRenderPass);
    m_smokePipeline.setRenderSize(renderExt.width, renderExt.height);
    m_treeVolume.initialize(renderExt.width, renderExt.height, sceneRenderPass);
    m_terrain.initialize();
    m_taaPipeline.initialize(ext.width, ext.height, m_sceneViewCount, taaFrameSlots());
    m_dlssPipeline.initialize(renderExt.width, renderExt.height, ext.width, ext.height);
    m_motionBlurPipeline.initialize(ext.width, ext.height);
    m_bloomPipeline.initialize(ext.width, ext.height);
    m_eyeAdaptationPipeline.initialize();
    m_compositePipeline.initialize(m_renderPass);
    m_indirectCullComputePipeline.initialize(m_instances.getMaxInstances(), m_meshInfos.capacity());
    m_skinningComputePipeline.initialize(m_skinned.getMaxPaletteEntries(), m_skinned.getMaxJobs());
    m_skinned.initialize(
        [this](uint32 entries) { waitForGpuAndFlushStaging(); m_skinningComputePipeline.resizePaletteBuffer(entries);
            setHaveToRecordCommandBuffers(); printf("Renderer: grew skinning palette capacity to %u\n", entries); },
        [this](uint32 jobs) { waitForGpuAndFlushStaging(); m_skinningComputePipeline.resizeJobBuffer(jobs);
            setHaveToRecordCommandBuffers(); printf("Renderer: grew skinning job capacity to %u\n", jobs); });
    m_lightGridComputePipeline.initialize(m_submission.getLightTableEntries());
    m_rt.initialize(m_meshInfos.capacity(), [this]() { waitForGpuAndFlushStaging(); },
        [this](uint32 maxInstances)
        {
            m_giProbePipeline.resizeTlasInstanceBuffers(maxInstances);
            setHaveToRecordCommandBuffers(); // the cached GI secondary bakes the instance buffers + dispatch size
        });
    m_giProbePipeline.initialize(m_rt.getMaxTlasInstances(), m_textures.getLayoutCap(), m_textures.getDescriptorCount());
    m_giProbePipeline.initializeDebug(opaqueRenderPass);
    m_debugLinePipeline.initialize(sceneRenderPass);
    m_beamCardPipeline.initialize(sceneRenderPass, m_sceneViewCount);
    m_particlePipeline.initialize(sceneRenderPass, m_textures.getLayoutCap(), m_textures.getDescriptorCount(), m_sceneViewCount);
    m_treeCullDummy.initialize(sizeof(glm::vec4) * 16, vk::BufferUsageFlagBits2::eStorageBuffer, vk::MemoryPropertyFlagBits::eDeviceLocal,
        false, "TreeCullDummy");
    m_decalPipeline.initialize(sceneRenderPass, m_textures.getLayoutCap(), m_textures.getDescriptorCount(), m_sceneViewCount);
    m_forceFieldPipeline.initialize(sceneRenderPass, m_sceneViewCount);
    m_forceFieldPipeline.resizeIntervalTarget(renderExt.width, renderExt.height); // the union march's target

    m_shadowCullComputePipeline.initialize(); // writes the main cull's out buffers (it runs first)
    // The near grass cascade's own one-layer map (the lit set's binding 23).
    m_shadowMap.initialize("ShadowMap", RendererVKLayout::SHADOW_MAP_RESOLUTION, RendererVKLayout::NUM_SHADOW_CASCADES);
    m_grassNearShadowMap.initialize("GrassNearShadowMap", RendererVKLayout::GRASS_NEAR_SHADOW_RESOLUTION, 1);
    m_shadowMapGraphicsPipeline.initialize(m_shadowMap, m_meshInfos.capacity(), m_textures.getLayoutCap());
    m_staticMeshGraphicsPipeline.reserveOpaquePreprocess(m_shadowMapGraphicsPipeline.getPreprocessRequirement());
    m_grassPipeline.initializeNearShadow(m_grassNearShadowMap.getRenderPass());
    m_clutterPipeline.initializeNearShadow(m_grassNearShadowMap.getRenderPass());
    // Rain occlusion: allocated while a rain or snow volume asks for it (present); here the sampler and 1x1 placeholders.
    m_rainOcclusionPipeline.initialize();
}

void RendererState::initPerFrameResources()
{
    for (PerFrameData& perFrame : m_perFrameData)
    {
        perFrame.indirectCullPipelineDescriptorSet.initialize(m_indirectCullComputePipeline.getDescriptorSetLayout(), "IndirectCull");
        perFrame.skinningDescriptorSet.initialize(m_skinningComputePipeline.getDescriptorSetLayout(), "Skinning");
        perFrame.lightGridPipelineDescriptorSet.initialize(m_lightGridComputePipeline.getDescriptorSetLayout(), "LightGrid");
        for (uint32 eye = 0; eye < m_sceneViewCount; ++eye)
            perFrame.staticMeshPipelineDescriptorSet[eye].initialize(m_staticMeshGraphicsPipeline.getDescriptorSetLayout(), "StaticMesh", m_textures.getDescriptorCount());
        perFrame.compositeDescriptorSet.initialize(m_compositePipeline.getDescriptorSetLayout(), "Composite");

        perFrame.shadowCullDescriptorSet.initialize(m_shadowCullComputePipeline.getDescriptorSetLayout(), "ShadowCull");
        perFrame.shadowDrawDescriptorSet.initialize(m_shadowMapGraphicsPipeline.getDescriptorSetLayout(), "ShadowDraw", m_textures.getDescriptorCount());

        perFrame.primaryCommandBuffer.initialize(vk::CommandBufferLevel::ePrimary, "CB.primary");
        perFrame.presentCommandBuffer.initialize(vk::CommandBufferLevel::ePrimary, "CB.present");
        perFrame.staticMeshCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.staticMesh");
        perFrame.treeVoxelMarchCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.treeVoxelMarch");
        perFrame.staticMeshLateCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.staticMeshLate");
        perFrame.aoCommandBuffers[0].initialize(vk::CommandBufferLevel::eSecondary, "CB.rtaoTrace");
        perFrame.aoCommandBuffers[1].initialize(vk::CommandBufferLevel::eSecondary, "CB.rtaoTemporal");
        perFrame.aoCommandBuffers[2].initialize(vk::CommandBufferLevel::eSecondary, "CB.rtaoBlur");
        perFrame.indirectCullCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.indirectCull");
        perFrame.skinningCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.skinning");
        perFrame.oceanSimCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.oceanSim");
        perFrame.terrainWetnessCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.terrainWetness");
        perFrame.grassCullCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.grassCull");
        perFrame.clutterCullCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.clutterCull");
        perFrame.grassNearShadowCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.grassNearShadow");
        perFrame.lightGridCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.lightGrid");
        perFrame.imguiCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.imgui");
        perFrame.shadowCullCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.shadowCull");
        perFrame.shadowDrawCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.shadowDraw");
        perFrame.globalIllumCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.gi");
        perFrame.giPrepCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.giPrep");
        perFrame.volumetricFogCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.volumetricFog");
        perFrame.fogApplyCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.fogApply");
        perFrame.beamCardCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.beamCards");
        perFrame.cloudCommandBuffers[0].initialize(vk::CommandBufferLevel::eSecondary, "CB.cloudMarch");
        perFrame.cloudCommandBuffers[1].initialize(vk::CommandBufferLevel::eSecondary, "CB.cloudTemporal");
        perFrame.cloudApplyCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.cloudApply");
        perFrame.smokeApplyCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.smokeApply");
        perFrame.farTreesApplyCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.farTreesApply");
        perFrame.giProbeDebugCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.giProbeDebug");
        perFrame.debugLineCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.debugLines");
        perFrame.particleSimCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.particleSim");
        perFrame.particleCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.particles");
        perFrame.decalCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.decals");
        perFrame.forceFieldCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.forceShells");
        perFrame.forceUnionCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.forceUnionBlend");
        perFrame.forceIntervalCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.forceIntervals");
        perFrame.forceMarchCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.forceUnionMarch");
        perFrame.forceComputeCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.forceCompute");
        perFrame.taaCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.taa");
        perFrame.dlssCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.dlss");
        perFrame.motionBlurCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.motionBlur");
        perFrame.bloomCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.bloom");
        perFrame.eyeAdaptCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.eyeAdapt");
        perFrame.compositeCommandBuffer.initialize(vk::CommandBufferLevel::eSecondary, "CB.composite");

        perFrame.ubo.initialize(RendererVKLayout::UBO_RANGE,
            vk::BufferUsageFlagBits2::eUniformBuffer | vk::BufferUsageFlagBits2::eTransferDst,
            vk::MemoryPropertyFlagBits::eDeviceLocal, false, "Ubo");

        perFrame.lodStatsBuffer.initialize(RendererVKLayout::MAX_MESH_LODS * sizeof(uint32),
            vk::BufferUsageFlagBits2::eStorageBuffer,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "LodStats");
        perFrame.mappedLodStats = perFrame.lodStatsBuffer.mapMemory<uint32>();
        memset(perFrame.mappedLodStats.data(), 0, perFrame.mappedLodStats.size_bytes());

    }

    if (m_sceneViewCount > 1)
    {
        m_vrEyes.initialize(m_compositePipeline.getDescriptorSetLayout());
        recreateVrEyeTargets();
    }
}

void RendererState::initSharedBuffers()
{
    m_meshLods.initialize(m_meshInfos.capacity(),
        [this]() { waitForGpuAndFlushStaging(); }, [this]() { setHaveToRecordCommandBuffers(); });
    for (oc::atomic<uint64>& entry : m_solidColorTable)
        entry.store(0, oc::memory_order_relaxed);

	uint16 diffuseIdx = Globals::textureManager.upload(*ITextureData::createFallbackWhiteTexture(), false);
	assert(diffuseIdx == RendererVKLayout::FALLBACK_DIFFUSE_TEX_IDX);
	uint16 normalIdx = Globals::textureManager.upload(*ITextureData::createFallbackNormalTexture(), false);
	assert(normalIdx == RendererVKLayout::FALLBACK_NORMAL_TEX_IDX);
	m_terrain.createNoiseTexture(); // before the first record: the grass cull binds it directly
	m_snowSitePipeline.createImages(); // likewise (and the wetness); open sky until the first trace
	m_snowDeformPipeline.createImages(); // undisturbed until the first stamp
	for (uint32 i = 0; i < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++i)
	{
		m_terrainRayFrames[i].initialize(sizeof(RendererVKLayout::TerrainRayFrameGpu), vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eShaderDeviceAddress,
			vk::MemoryPropertyFlagBits::eHostVisible, false, "TerrainRayFrame", BufferHostAccess::eSequentialWrite);
		m_mappedTerrainRayFrames[i] = (RendererVKLayout::TerrainRayFrameGpu*)m_terrainRayFrames[i].mapMemory().data();
		m_mappedTerrainRayFrames[i]->tableDim = 0; // every march misses
		m_terrainRayFrames[i].flushMappedMemory(sizeof(RendererVKLayout::TerrainRayFrameGpu));

		// The snowpack table starts empty (no snow).
		constexpr uint32 snowBytes = RendererVKLayout::SNOW_TABLE_BYTES;
		m_snowTables[i].initialize(snowBytes, vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eShaderDeviceAddress,
			vk::MemoryPropertyFlagBits::eHostVisible, false, "SnowTable", BufferHostAccess::eSequentialWrite);
		m_mappedSnowTables[i] = (float*)m_snowTables[i].mapMemory().data();
		memset(m_mappedSnowTables[i], 0, snowBytes);
		const oc::span<const SnowPack::CellState> snowStates = m_snowPack.states();
		memcpy((uint8*)m_mappedSnowTables[i] + RendererVKLayout::SNOW_STATE_OFFSET, snowStates.data(), snowStates.size_bytes());
		m_snowTables[i].flushMappedMemory(snowBytes);
	}

    // Inland water map per slot (written in present when it changes).
    for (uint32 i = 0; i < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++i)
    {
        m_riverWaterMaps[i].initialize(sizeof(RendererVKLayout::RiverWaterMapGpu), vk::BufferUsageFlagBits2::eStorageBuffer,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "RiverWaterMap", BufferHostAccess::eSequentialWrite);
        m_mappedRiverWaterMaps[i] = (RendererVKLayout::RiverWaterMapGpu*)m_riverWaterMaps[i].mapMemory().data();
        memset(m_mappedRiverWaterMaps[i], 0, offsetof(RendererVKLayout::RiverWaterMapGpu, height)); // dim 0: no map
        m_mappedRiverWaterMaps[i]->invTexel = 1.0f / RendererVKLayout::RIVER_WATER_MAP_TEXEL; // valid even without a map
        m_riverWaterMaps[i].flushMappedMemory(offsetof(RendererVKLayout::RiverWaterMapGpu, height));

        // River mist sources, the same way.
        m_riverMistBuffers[i].initialize(sizeof(RendererVKLayout::RiverMistSourcesGpu), vk::BufferUsageFlagBits2::eStorageBuffer,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "RiverMistSources", BufferHostAccess::eSequentialWrite);
        m_mappedRiverMist[i] = (RendererVKLayout::RiverMistSourcesGpu*)m_riverMistBuffers[i].mapMemory().data();
        memset(m_mappedRiverMist[i], 0, offsetof(RendererVKLayout::RiverMistSourcesGpu, sources)); // count 0
        m_riverMistBuffers[i].flushMappedMemory(offsetof(RendererVKLayout::RiverMistSourcesGpu, sources));
    }
}

void RendererState::recreateVrEyeTargets()
{
    if (m_sceneViewCount <= 1)
        return;
    m_vrEyes.create(m_renderPass.getRenderPass(), m_swapChain.getLayout().extent, m_swapChain.getLayout().surfaceFormat.format);
}

void Renderer::recreateWindowSurface(Window& window)
{
    auto waitResult = Globals::device.graphicsQueueWaitIdle();
    if (waitResult != vk::Result::eSuccess)
    {
        assert(false && "Failed to wait for device idle in RendererVK::recreateWindowSurface");
    }
    Globals::textureStreamer.onGpuIdle();
    Globals::meshStreamer.onGpuIdle();

    window.getWindowSize(m_windowSize);
    m_swapChain.destroy();
    m_surface.initialize(window);
    m_swapChain.initialize(m_surface, RendererVKLayout::NUM_FRAMES_IN_FLIGHT, Globals::settings.renderer.vsync);
    m_framebuffers.initialize(m_renderPass, m_swapChain);

    const vk::Extent2D ext = m_swapChain.getLayout().extent;
    updateRenderExtent(); // first: the TAA slot count follows the applied DLSS mode
    m_taaPipeline.recreateImages(ext.width, ext.height, taaFrameSlots());
    m_motionBlurPipeline.recreateImages(ext.width, ext.height);
    m_bloomPipeline.recreateImages(ext.width, ext.height);
    m_dlssPipeline.recreateOutputImage(ext.width, ext.height);
    recreateRenderTargets();
    updateRenderRect();
    recreateVrEyeTargets(); // VR: resize the per-eye LDR composite targets

    // Cached secondaries embed the scene-colour render pass: re-record.
    setHaveToRecordCommandBuffers();
    auto waitResult2 = Globals::device.graphicsQueueWaitIdle();
    if (waitResult2 != vk::Result::eSuccess)
    {
        assert(false && "Failed to wait for device idle in RendererVK::recreateWindowSurface");
    }
}

void RendererState::recreateSwapchain()
{
    auto waitResult = Globals::device.graphicsQueueWaitIdle();
    if (waitResult != vk::Result::eSuccess)
    {
        assert(false && "Failed to wait for device idle in RendererVK::recreateSwapchain");
    }
    Globals::textureStreamer.onGpuIdle();
    Globals::meshStreamer.onGpuIdle();
    printf("recreateSwapchain()\n");
    m_swapChain.initialize(m_surface, RendererVKLayout::NUM_FRAMES_IN_FLIGHT, Globals::settings.renderer.vsync);
    m_framebuffers.initialize(m_renderPass, m_swapChain);
    const vk::Extent2D ext = m_swapChain.getLayout().extent;
    updateRenderExtent(); // first: the TAA slot count follows the applied DLSS mode
    m_taaPipeline.recreateImages(ext.width, ext.height, taaFrameSlots());
    m_motionBlurPipeline.recreateImages(ext.width, ext.height);
    m_bloomPipeline.recreateImages(ext.width, ext.height);
    m_dlssPipeline.recreateOutputImage(ext.width, ext.height);
    recreateRenderTargets();
    updateRenderRect();
    recreateVrEyeTargets(); // VR: resize the per-eye LDR composite targets

    setHaveToRecordCommandBuffers();
}

void Renderer::reloadShaders()
{
    auto waitResult = Globals::device.graphicsQueueWaitIdle();
    if (waitResult != vk::Result::eSuccess)
    {
        assert(false && "Failed to wait for device idle in RendererVK::reloadShaders");
        return;
    }
    Globals::textureStreamer.onGpuIdle();
    Globals::meshStreamer.onGpuIdle();

    m_staticMeshGraphicsPipeline.reloadShaders(m_perFrameData[0].sceneColor.getOpaqueRenderPass(), m_perFrameData[0].sceneColor.getVoxelMarchRenderPass(),
        m_textures.getLayoutCap());
    m_rtaoPipeline.reloadShaders();
    m_oceanSimPipeline.reloadShaders();
    m_terrainWetnessPipeline.reloadShaders();
    m_grassPipeline.reloadShaders();
    m_clutterPipeline.reloadShaders();
    m_treeVoxelFar.reloadShaders();
    m_volumetricFogPipeline.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
    m_cloudPipeline.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
    m_smokePipeline.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
    m_treeVolume.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
    m_indirectCullComputePipeline.reloadShaders();
    m_skinningComputePipeline.reloadShaders();
    m_lightGridComputePipeline.reloadShaders();
    m_shadowCullComputePipeline.reloadShaders();
    m_shadowMapGraphicsPipeline.reloadShaders(m_textures.getLayoutCap());
    m_staticMeshGraphicsPipeline.reserveOpaquePreprocess(m_shadowMapGraphicsPipeline.getPreprocessRequirement());
    m_rainOcclusionPipeline.reloadShaders();
    m_snowSitePipeline.reloadShaders(); // a no-op until its first activation (ensureBuilt)
    m_snowDeformPipeline.reloadShaders();
    m_snowCapPipeline.reloadShaders();
    m_giProbePipeline.reloadShaders(m_textures.getLayoutCap());
    m_giProbePipeline.reloadDebugShaders(m_perFrameData[0].sceneColor.getOpaqueRenderPass());
    m_debugLinePipeline.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
    m_beamCardPipeline.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
    m_entityPreviewPipeline.reloadShaders(m_textures.getLayoutCap());
    m_particlePipeline.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
    m_decalPipeline.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
    m_forceFieldPipeline.reloadShaders(m_perFrameData[0].sceneColor.getRenderPass());
    m_taaPipeline.reloadShaders();
    m_dlssPipeline.reloadShaders();
    m_motionBlurPipeline.reloadShaders();
    m_bloomPipeline.reloadShaders();
    m_eyeAdaptationPipeline.reloadShaders();
    m_compositePipeline.reloadShaders(m_renderPass);

    setHaveToRecordCommandBuffers();
    printf("Reloaded shaders\n");
}

void Renderer::setOceanParams(const OceanParams& ocean)
{
    const OceanParams& prev = m_oceanSimPipeline.getOceanParams();
    const bool rebuildOceanVariant = ocean.hitLighting != prev.hitLighting
        || ocean.rtReflections != prev.rtReflections
        || ocean.debugMode != prev.debugMode;
    m_oceanSimPipeline.setOceanParams(ocean);
    if (rebuildOceanVariant)
    {
        if (Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_staticMeshGraphicsPipeline.setOceanHitLights(ocean.hitLighting);
        m_staticMeshGraphicsPipeline.setOceanRtReflections(ocean.rtReflections);
        m_staticMeshGraphicsPipeline.setOceanDebugMode(ocean.debugMode);
        m_staticMeshGraphicsPipeline.reloadShaders(m_perFrameData[0].sceneColor.getOpaqueRenderPass(), m_perFrameData[0].sceneColor.getVoxelMarchRenderPass(),
            m_textures.getLayoutCap());
        setHaveToRecordCommandBuffers();
    }
}

void Renderer::setTerrainCragScale(float scale)
{
    if (scale == m_terrainCragScale)
        return;
    m_terrainCragScale = scale;
    m_uboLocksDirty = true;
}

void Renderer::setWindowMinimized(bool minimized)
{
    m_windowMinimized = minimized;
}

void Renderer::setTerrainSplatMaterials(oc::span<const TerrainSplatMaterial> mats, const TerrainSplatCounts& counts)
{
    const TerrainResources::SplatUpload io{
        .addMaterials = [this](const oc::vector<RendererVKLayout::MaterialInfo>& infos) { return addMaterialInfos(infos); },
        .uploadTexture = [](const oc::string& path, bool sRGB) { return Globals::textureManager.upload(path.c_str(), true, sRGB); },
        .isBc5Normal = [](uint16 texIdx) {
            const vk::Format format = Globals::textureManager.getTexture(texIdx).getFormat();
            return format == vk::Format::eBc5UnormBlock || format == vk::Format::eBc5SnormBlock; },
    };
    // The retired set's images may still be sampled in flight: same deferred free path as
    // ObjectContainer teardown (BindlessTextures::processPendingFrees).
    const oc::vector<uint16> retired = m_terrain.setSplatMaterials(mats, counts, io);
    m_textures.queueFree(retired);
}

bool Renderer::waitFrameSlot(uint64 timeoutNs)
{
    // Waits this slot's fence before anything writes its host-visible per-frame buffers: the CPU must not overwrite
    // a slot that frame N-2 still reads. Runs at the loop top; the slot index advances only in present().
    if (m_frameSlotWaited)
        return true; // idempotent within a frame
    if (timeoutNs == 0)
    {
        // Status poll: no marker (it would flood the ring); a signaled poll still claims the slot.
        if (m_swapChain.waitForFrame(m_swapChain.getCurrentFrameIndex(), 0) != SwapChain::EFenceWait::Signaled)
            return false;
        m_frameSlotWaited = true;
        return true;
    }
    ProfileScope profileScope("Frame wait", EProfileCategory::Wait);
    const SwapChain::EFenceWait result = m_swapChain.waitForFrame(m_swapChain.getCurrentFrameIndex(), timeoutNs);
    if (result == SwapChain::EFenceWait::Timeout)
        return false;
    if (result == SwapChain::EFenceWait::Error)
    {
        Log::error("Renderer: failed to wait for frame, recreating swapchain");
        recreateSwapchain();
    }
    m_frameSlotWaited = true;
    return true;
}

glm::mat4 RendererState::computeCenterProjection(const Camera& camera) const
{
    const glm::ivec2 viewportSize = m_viewportRect.getSize();
    // In VR the centre view is a head-centred projection over the union of both eyes' FOV.
    return reverseZProjection(Globals::openXR.isEnabled()
        ? Globals::openXR.getCombinedProjection(camera.near, camera.far)
        : glm::perspective(glm::radians(camera.fovDeg), (float)viewportSize.x / (float)viewportSize.y, camera.near, camera.far),
        camera.near, camera.far);
}

// THE one place the centre view-projection is built. Its two callers - setFrameView before the frame
// and buildUboViews inside it - must agree bit-exactly, or the spatial cull and the GPU cull disagree.
glm::mat4 RendererState::computeCenterViewProj(const Camera& camera) const
{
    return computeCenterProjection(camera) * camera.viewMatrix;
}

// Slot 0 owns the colour, motion and voxel hit targets; the other slots borrow them and have their own depth. Slot 0 initializes first.
void RendererState::initSceneColors(const vk::Extent2D& renderExt)
{
    for (uint32 f = 0; f < RendererVKLayout::NUM_FRAMES_IN_FLIGHT; ++f)
        m_perFrameData[f].sceneColor.initialize(RendererVKLayout::SCENE_COLOR_FORMAT, renderExt.width, renderExt.height, m_sceneViewCount,
            f == 0 ? nullptr : &m_perFrameData[0].sceneColor);
}

void RendererState::updateRenderExtent()
{
    m_dlssMode = (Streamline::DlssMode)m_dlssParams.mode;
    const vk::Extent2D ext = m_swapChain.getLayout().extent;
    const glm::uvec2 display(oc::max(ext.width, 1u), oc::max(ext.height, 1u));
    glm::uvec2 render = display;
    // The DLSS ratio applies to the whole swapchain; the viewport rect scales by the same ratio.
    if (dlssActive())
        render = glm::clamp(Streamline::getDlssRenderSize(m_dlssMode, display), glm::uvec2(1u), display);
    m_renderExtent = render;
    m_renderScale = glm::vec2(render) / glm::vec2(display);
}

void RendererState::updateRenderRect()
{
    const glm::ivec2 extent(m_renderExtent);
    Rect rect;
    rect.min = glm::clamp(glm::ivec2(glm::vec2(m_viewportRect.min) * m_renderScale + 0.5f), glm::ivec2(0), extent - 1);
    // DLSS: the optimal render size for this viewport. A subrect larger than the NGX feature fails the evaluate.
    const glm::ivec2 size = dlssActive()
        ? glm::ivec2(Streamline::getDlssRenderSize(m_dlssMode, glm::uvec2(m_viewportRect.getSize())))
        : glm::ivec2(glm::vec2(m_viewportRect.max) * m_renderScale + 0.5f) - rect.min;
    rect.max = glm::clamp(rect.min + size, rect.min + 1, extent);
    if (rect != m_renderRect)
    {
        m_renderRect = rect;
        m_dlssReset = true;
    }
}

void RendererState::recreateRenderTargets()
{
    const vk::Extent2D renderExt = renderExtent();
    m_rtaoPipeline.recreateImages(renderExt.width, renderExt.height);
    m_cloudPipeline.recreateImages(renderExt.width, renderExt.height);
    m_smokePipeline.setRenderSize(renderExt.width, renderExt.height);
    m_treeVolume.recreateImages(renderExt.width, renderExt.height);
    m_dlssPipeline.recreateImages(renderExt.width, renderExt.height);
    initSceneColors(renderExt);
    m_forceFieldPipeline.resizeIntervalTarget(renderExt.width, renderExt.height);
    m_dlssReset = true;
    // The cached scene command buffers embed the re-created scene-colour render pass and the image views.
    setHaveToRecordCommandBuffers();
}

void RendererState::applyRenderResolution()
{
    Globals::textureStreamer.onGpuIdle();
    Globals::meshStreamer.onGpuIdle();
    const glm::uvec2 oldExtent = m_renderExtent;
    updateRenderExtent();
    if (m_renderExtent != oldExtent)
        recreateRenderTargets();
    if (m_taaPipeline.getFrameSlots() != taaFrameSlots()) // DLSS on / off: one resolved image or TAA's two
    {
        const vk::Extent2D ext = m_swapChain.getLayout().extent;
        m_taaPipeline.recreateImages(ext.width, ext.height, taaFrameSlots());
    }
    updateRenderRect();
    if (!dlssActive())
        Streamline::freeDlss(); // a DLSS mode keeps its feature, Off gives the memory back
    const float mipBias = dlssMipBias();
    if (mipBias != m_staticMeshGraphicsPipeline.getMipLodBias())
    {
        m_staticMeshGraphicsPipeline.setMipLodBias(mipBias);
        m_staticMeshGraphicsPipeline.recreateSampler(); // the re-record writes it into every texture slot
    }
    m_dlssReset = true;
    setHaveToRecordCommandBuffers();
}

void RendererState::beginFrame()
{
    ProfileScope beginFrameScope("Begin frame", EProfileCategory::Renderer);
    assert(m_frameViewSet && "Renderer::setFrameView() must run before the frame's begin-frame work");

    // The slot's fence is waited at the loop top (waitFrameSlot); anything that reached here without
    // it is a main-loop ordering bug - but never run unsynchronized, so wait now (asserting).
    assert(m_frameSlotWaited && "Renderer::waitFrameSlot() must run at the top of the frame, before any per-slot writes");
    self().waitFrameSlot();

    // Collect the slot's previous GPU timestamps as a job; recordCommandBuffers joins it. One in flight keeps the GPU track single-writer.
    Globals::jobSystem.wait(m_gpuCollectCounter);
    Globals::jobSystem.submit([this, collectFrameIdx = m_swapChain.getCurrentFrameIndex()] { m_gpuProfiler.collect(collectFrameIdx); },
        { "GPU timestamps collect", EProfileCategory::Renderer }, EJobPriority::Normal, &m_gpuCollectCounter);

    Camera camera = m_frameCamera;
    glm::quat vrBaseOrientation;
    applyVrHeadPose(m_frameCamera, camera, vrBaseOrientation);

    checkFrameCapacities();
    if (m_farTreeParams.enabled)
        m_treeVolume.prepare(m_farTreeParams); // a volume resolution change drains the GPU, so before any recording

    PerFrameData& frameData = m_perFrameData[m_swapChain.getCurrentFrameIndex()];
    {
        ProfileScope resetScope("Counters + LOD stats", EProfileCategory::Renderer);
        m_instances.beginFrame();
        m_treeCullBase = 0; // this frame's baked tree range is claimed by RenderTreeSet::render
        m_treeCullCount = 0;
        m_treeCullPieces = 0;
        m_treeCullRtPieces = 0;
        m_treeCullAoPieces = 0;
        m_treeCullTaken.store(false, oc::memory_order_relaxed);
        // Both read from any job during the entity pass (noteInstanceUse), so set before returning.
        m_cameraPos = camera.position; // also drives the GI probe region each frame
        if (Globals::settings.renderer.freezeSceneFocus != m_sceneFocusFrozen)
        {
            m_frozenSceneFocus = m_sceneFocusEnabled ? m_sceneFocus : defaultSceneFocus();
            m_sceneFocusFrozen = Globals::settings.renderer.freezeSceneFocus;
        }
        m_mipPixelScale = (float)oc::max(1, m_viewportRect.getSize().y) / oc::max(1e-3f, std::tan(glm::radians(camera.fovDeg) * 0.5f));
        snapshotLodStats(frameData);
    }

    buildFrameUbo(m_frameCamera, camera, vrBaseOrientation, frameData);

    m_submission.beginFrame();
    m_beamLightCount = 0;
    m_beamCardCount = 0;
    m_smokePipeline.beginFrame(); // this frame's smoke disturbers
    // The light grid's per-light phase runs inline in addLightInfo from here on. Grid jobs left by an early-returning present() finish first.
    Globals::jobSystem.wait(m_gridJobCounter);
    m_gridBuildsKicked = false;
    m_lightGridComputePipeline.beginFrame(m_swapChain.getCurrentFrameIndex(), m_lightGridParams, m_cameraPos);
    m_frameCounter++;
    // Retired emitter / query slots whose frames have drained become reusable (the tables are lock-free).
    m_particles.recycleEmitters(m_frameCounter);
    m_force.recycleSlots(m_frameCounter);
    {
        // Last frame's skinned despawns (queuePark): their jobs go inert and the bundles become reusable.
        const std::lock_guard lock(m_spawnMutex);
        m_skinned.drainParks();
    }
    if (Globals::openXR.isEnabled())
    {
        m_lastCullCamera = camera; // head-swapped: next frame's spatial cull runs on this view (see hasCullView)
        m_hasCullView = true;
    }
}

void Renderer::kickBeginFrameJob()
{
    ProfileScope scope("Begin frame kick", EProfileCategory::Renderer);
    advanceSunCycle(); // main: it writes the sky tweaks (the time, the sun direction) the job's UBO build reads
    advanceWeather();  // main: the snowpack (present uploads it) and the weather at the camera (the particles read it)
    applyUboLocks(); // main, quiescent: a lock change rebuilds the shaders before this frame records
    if (Globals::openXR.isEnabled())
    {
        m_beginFrameDeferred = true; // xrWaitFrame owns VR pacing and would pin a worker - run at the join instead
        return;
    }
    Globals::jobSystem.submit([this] { beginFrame(); },
        { "Begin frame job", EProfileCategory::Renderer }, EJobPriority::High, &m_beginFrameJobCounter,
        EJobFlag_ForeignWait); // the body waits on m_gpuCollectCounter
}

// After the frame's last light and force add (present() kicks as a fallback). Two jobs: the light grid merge and the force
// compaction + grid build. The main thread only joins (joinGridBuilds).
void Renderer::kickGridBuilds()
{
    if (m_gridBuildsKicked)
        return;
    m_gridBuildsKicked = true;
    m_submission.settleCounts(); // settle the lock-free claims (present repeats it, harmless)
    const uint32 frameIdx = m_swapChain.getCurrentFrameIndex();
    Globals::jobSystem.submit([this, frameIdx] { m_submission.buildLightGrid(m_lightGridComputePipeline, frameIdx); },
        { "Light grid job", EProfileCategory::Renderer }, EJobPriority::High, &m_gridJobCounter); // no waits inside: no ForeignWait

    // The force size-cull uses the centre view (no TAA jitter). VR is excluded: one frustum cannot serve both eyes.
    m_force.buildShellCull(!isVrEnabled(), Frustum(getCenterViewProj()), m_cameraPos,
        m_mipPixelScale * 0.5f); // pixelScale: viewportH/2 / tan(fov/2)
    Globals::jobSystem.submit([this, frameIdx] { m_force.buildGrid(m_forceFieldPipeline, frameIdx); },
        { "Force grid job", EProfileCategory::Force }, EJobPriority::High, &m_gridJobCounter); // waits only on its own parallelFor: no ForeignWait
}

void RendererState::joinGridBuilds(uint32 frameIdx, PerFrameData& frameData)
{
    self().kickGridBuilds(); // no-op when the App loop kicked
    {
        ProfileScope profileScope("Grid builds join", EProfileCategory::Wait);
        Globals::jobSystem.wait(m_gridJobCounter);
    }
    // Main-thread part: an exact-fit growth (GPU idle + re-record), then the upload the job skipped.
    m_submission.applyLightGridGrowth(m_lightGridComputePipeline, frameIdx);
    m_force.applyGridGrowth(m_forceFieldPipeline, frameIdx);
}

void Renderer::joinBeginFrameJob()
{
    if (m_beginFrameDeferred)
    {
        m_beginFrameDeferred = false;
        beginFrame(); // VR: synchronous, on the caller's (main) thread
        return;
    }
    Globals::jobSystem.wait(m_beginFrameJobCounter); // helps; near-zero when the kick-to-join work covered it
}

CullView Renderer::setFrameView(const Camera& camera, const Rect& viewportRect)
{
    ProfileScope scope("Frame view", EProfileCategory::Renderer);
    m_frameCamera = camera;
    m_frameRect = viewportRect;
    m_frameViewSet = true;
    setViewportRect(viewportRect); // before anything builds a projection from its aspect

    CullView view;
    if (!Globals::openXR.isEnabled())
    {
        // Same builder buildUboViews uses, so this frustum and the GPU cull's agree bit-exactly.
        m_centerViewProj = computeCenterViewProj(m_frameCamera);
        view.camera = m_frameCamera;
        view.frustum.fromMatrixZO(m_centerViewProj);
        view.valid = true;
    }
    else
    {
        view.camera = m_lastCullCamera;
        view.frustum = m_centerFrustum; // last frame's, matching m_lastCullCamera
        view.valid = m_hasCullView;
    }
    // The occlusion rasterizer takes camera-relative positions: the translate re-bases the reversed-z
    // center view-projection onto the cull camera.
    view.viewProjRelCamera = m_centerViewProj * glm::translate(glm::mat4(1.0f), view.camera.position);
    view.sunDirection = m_skyParams.sunDirection;
    return view;
}

// VR: poll OpenXR, begin the XR frame, and swap the camera for the tracked head pose. vrBaseOrientation feeds buildUboViews.
void RendererState::applyVrHeadPose(const Camera& cameraIn, Camera& camera, glm::quat& vrBaseOrientation)
{
    if (!Globals::openXR.isEnabled())
        return;
    ProfileScope xrScope("XR poll + begin", EProfileCategory::Renderer);
    Globals::openXR.pollEvents();

    vrBaseOrientation = glm::quat_cast(glm::inverse(cameraIn.viewMatrix)) * cameraIn.playSpaceOrientation;
    if (Globals::openXR.beginFrame())
    {
        glm::mat4 headView;
        glm::vec3 headPos;
        Globals::openXR.getHeadView(cameraIn.position, vrBaseOrientation, headView, headPos);
        camera.viewMatrix = headView;
        camera.position = headPos;
    }
}

// Reacts to last frame's overflows and generation bumps before this frame writes anything.
void RendererState::checkFrameCapacities()
{
    ProfileScope capacityScope("Capacity checks", EProfileCategory::Renderer);
    // Mesh instances overflowed mid-frame last frame
    m_instances.growToPendingDemand(m_swapChain.getCurrentFrameIndex());
    // LOD state ranges spawned past the state buffer last frame (allocateStateRange never grows mid-frame)
    m_meshLods.growStateToPendingDemand();
    // Last frame's TLAS slot count (present(): the stream + the RT trees) outgrew the GI TLAS instance buffers.
    m_rt.growTlasInstancesFor(m_giTlasDemand);
    // A mesh mega-buffer was reallocated (vertex/index data growth)
    if (Globals::meshDataManager.getGeneration() != m_meshDataGeneration)
    {
        m_meshDataGeneration = Globals::meshDataManager.getGeneration();
        setHaveToRecordCommandBuffers();
    }

    m_textures.syncCapacity([this]() { waitForGpuAndFlushStaging(); });
    // The light and force grids grow synchronously in present() (joinGridBuilds): their builds are CPU-side.
}

// Snapshots the slot's last cull LOD stats for getStats, then zeroes the mapped buffer.
void RendererState::snapshotLodStats(PerFrameData& frameData)
{
    for (uint32 i = 0; i < RendererVKLayout::MAX_MESH_LODS; ++i)
        m_lodInstanceCounts[i] = frameData.mappedLodStats[i];
    memset(frameData.mappedLodStats.data(), 0, frameData.mappedLodStats.size_bytes());
    frameData.lodStatsBuffer.flushMappedMemory(vk::WholeSize);
}

void Renderer::setSunLight(const glm::vec3& direction, const glm::vec3& color, float intensity)
{
    m_skyParams.sunDirection = glm::normalize(direction);
    m_skyParams.sunColor = color;
    m_skyParams.sunIntensity = intensity;
}

// ImGui texture uploads run here, on main, while the context is quiescent: the widget pass mutates the same texture
// objects, so the snapshot's Textures are null and the backend is not left to upload them. This is also where the
// snapshot the widget pass parked becomes the one present draws.
void Renderer::updateImGuiTextures()
{
    if (!ImGui::GetCurrentContext())
        return;
    m_imguiDrawData = m_imguiPendingDrawData.load(oc::memory_order_acquire);
    ImGuiPlatformIO& platformIo = ImGui::GetPlatformIO();
    for (ImTextureData* texture : platformIo.Textures)
        if (texture->Status != ImTextureStatus_OK)
        {
            ProfileScope scope("ImGui texture update", EProfileCategory::Renderer);
            // The backend submits on the raw graphics queue: it needs the queue mutex (a raced submit can lose its fence).
            std::lock_guard<std::mutex> queueLock(Globals::device.getGraphicsQueueMutex());
            ImGui_ImplVulkan_UpdateTexture(texture);
        }

    // Editor previews: pass N's submit is what frame N+1 draws. No submit = the panel is hidden.
    for (uint32 targetIdx = 0; targetIdx < PREVIEW_TARGET_COUNT; ++targetIdx)
    {
        PreviewSlot& slot = m_previews[targetIdx];
        slot.active = slot.hasPending.load(oc::memory_order_acquire);
        if (!slot.active)
            continue;
        {
            const std::lock_guard lock(m_entityPreviewMutex);
            oc::swap(slot.frame, slot.pending);
            slot.hasPending.store(false, oc::memory_order_release);
        }
        if (!m_entityPreviewPipeline.isInitialized())
            m_entityPreviewPipeline.initialize(m_textures.getLayoutCap(), m_textures.getDescriptorCount());
        if (!m_entityPreviewPipeline.hasTarget(targetIdx))
        {
            m_entityPreviewPipeline.createTarget(targetIdx);
            slot.imguiId = (uint64)(VkDescriptorSet)ImGui_ImplVulkan_AddTexture(m_entityPreviewPipeline.getSampler(), m_entityPreviewPipeline.getView(targetIdx),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        // A previewed mesh or texture must not go cold just because no instance of it is in the world.
        const bool streamTextures = Globals::textureStreamer.isStreamingEnabled();
        const oc::span<const RendererVKLayout::MaterialInfo> materials = m_materials.getBuffer().getBackingStoreAs<RendererVKLayout::MaterialInfo>();
        for (const EntityPreviewMesh& mesh : slot.frame.meshes)
        {
            if (mesh.meshIdx != UINT16_MAX)
                Globals::meshStreamer.noteUse(mesh.meshIdx);
            if (streamTextures && mesh.materialIdx < materials.size())
            {
                constexpr float log2AllMips = 13.0f; // the viewer zooms in close: the largest mips
                const RendererVKLayout::MaterialInfo& material = materials[mesh.materialIdx];
                Globals::textureStreamer.noteUse(material.diffuseTexIdx, log2AllMips);
                Globals::textureStreamer.noteUse(material.normalTexIdx, log2AllMips);
                Globals::textureStreamer.noteUse(material.metalRoughnessTexIdx, log2AllMips);
            }
        }
    }
}

void Renderer::submitEntityPreview(EntityPreviewFrame& frame)
{
    const uint32 targetIdx = (uint32)frame.target;
    if (targetIdx >= PREVIEW_TARGET_COUNT)
        return;
    PreviewSlot& slot = m_previews[targetIdx];
    const std::lock_guard lock(m_entityPreviewMutex);
    oc::swap(frame, slot.pending);
    slot.hasPending.store(true, oc::memory_order_release);
}

#ifndef _MSC_VER
void Renderer::releaseDriverLibraries()
{
    (void)Globals::device.graphicsQueueWaitIdle();
    Streamline::shutdown(); // ~Device's own call then finds nothing to do
}
#endif

void Renderer::present()
{
    ProfileScope presentScope("Present", EProfileCategory::Renderer);
    if(m_windowMinimized)
    {
        m_debugLineVerts.forEach([](oc::vector<DebugLinePipeline::LineVertex>& verts) { verts.clear(); });
        m_grassGround.clear(); // one frame only (setGrassGround)
        m_terrainRayNodes.clear(); // likewise (setTerrainRayNodes)
        m_submission.clearDisturbers(); // likewise (addDisturber)
        Globals::openXR.endFrame(nullptr, nullptr, {}, vk::ImageLayout::eUndefined); // balance the begun XR frame
        return;
    }
    // Swapchain out of date (resize drag): skip every frame before the acquire until the hold ends, then rebuild once at the final size.
    if (m_swapchainStale)
    {
        if (!m_resizeHold)
        {
            m_swapchainStale = false;
            recreateSwapchain();
        }
        m_debugLineVerts.forEach([](oc::vector<DebugLinePipeline::LineVertex>& verts) { verts.clear(); });
        m_grassGround.clear();
        m_terrainRayNodes.clear();
        m_submission.clearDisturbers();
        Globals::openXR.endFrame(nullptr, nullptr, {}, vk::ImageLayout::eUndefined); // balance the begun XR frame
        return;
    }

    // Settle the lock-free counters: claims past capacity never wrote, so the valid prefix ends at the smallest failed claim.
    m_instances.clampInstanceCountToOverflow();
    m_submission.settleCounts();

    const uint32 frameIdx = m_swapChain.getCurrentFrameIndex();
    PerFrameData& frameData = m_perFrameData[frameIdx];
    InstanceStream::FrameSlot& instances = m_instances.slot(frameIdx);

    assert(instances.mappedTransforms.size() >= m_instances.getMaxRenderNodes());
    assert(instances.mappedMeshInstances.size() >= m_instances.getInstanceCount());
    assert(instances.mappedFirstInstances.size() >= m_meshInfos.count());
    assert(m_instances.getNumTransforms() == 0 || Globals::textureManager.getNumTextures() > 0 && "Attempting to render object without any textures loaded!");

    ProfileScope uploadScope("Per-frame uploads", EProfileCategory::Renderer);
    // The UBO was uploaded in beginFrame, before this frame's claims: u_present is uploaded again here.
    // TLAS slots: the stream outside the tree range, one per tree of the RT section, and one more per RTAO-part tree (its bark).
    m_giTlasDemand = m_instances.getInstanceCount() - (m_treeCullCount - m_treeCullRtPieces - m_treeCullAoPieces);
    m_ubo.evaluatePresent(); // + the tree range: RenderTreeSet::render claims it after beginFrame
    Globals::stagingManager.upload(frameData.ubo.getBuffer(), m_ubo.presentSize(), m_ubo.data() + m_ubo.presentBegin(), m_ubo.presentBegin());
    uploadGrassFrame(frameIdx);   // this frame's ground table (setGrassGround ran after beginFrame)
    uploadTerrainRayFrame(frameIdx); // this frame's terrain ray table (likewise)
    uploadSnowTable(frameIdx);    // the snowpack as advanceWeather left it
    uploadClutterFrame(frameIdx); // the clutter's patch grid on it, and the floor map when it changed
    updateTreeVoxelFar(frameIdx); // the far voxel trees' chunk list (this slot's record table, the near set's chunks)
    uploadRiverWaterMap(frameIdx); // the inland water map, when it changed
    uploadRiverMist(frameIdx);     // the river mist sources, when they changed
    updateSmokeFrame(frameIdx);    // the smoke volumes' table, the debug volume, the boxes as debug lines; its share of the disturbers
    // Wake field: this slot's disturber stamps and bins.
    m_oceanSimPipeline.prepareWakeFrame(frameIdx, m_submission.getDisturbers(), (float)Globals::time.getSimDeltaSec());
    m_submission.clearDisturbers(); // both readers are done: the next add belongs to the next present
    ProfileScope bucketScope("Instance buckets + flushes", EProfileCategory::Renderer);
    // Buckets: every member of a LOD chain gets a bucket sized to the chain's instance count (instances reference LOD0);
    // other meshes get exact buckets. Grow the instance buffers when the expanded total outruns them.
    uint32 instanceCounter = 0;
    for (const uint16 meshIdx : m_instances.getTouchedMeshes())
    {
        const uint32 count = m_instances.getNumInstancesForMesh(meshIdx);
        const uint32 groupIdx = m_meshLods.getGroupIdxForMesh(meshIdx);
        if (groupIdx == UINT32_MAX)
        {
            instances.mappedFirstInstances[meshIdx] = instanceCounter;
            instanceCounter += count;
            continue;
        }
        const auto& group = m_meshLods.getGroup(groupIdx);
        if (group.meshIdx[0] != meshIdx)
            continue;
        for (uint8 k = 0; k < group.numLods; ++k)
        {
            instances.mappedFirstInstances[group.meshIdx[k]] = instanceCounter;
            instanceCounter += count;
        }
    }
    if (instanceCounter > m_instances.getMaxInstances())
        m_instances.growInstances(instanceCounter, frameIdx);

    const uint32 numNodes = oc::min(m_instances.getNumTransforms(), m_instances.getMaxRenderNodes()); // spawns past it grow next beginFrame
    instances.transforms.flushMappedMemory(numNodes * sizeof(RendererVKLayout::RenderNodeTransform));
    instances.nodeStates.flushMappedMemory(numNodes * sizeof(InstanceStream::NodeState));
    instances.meshInstances.flushMappedMemory(m_instances.getInstanceCount() * sizeof(RendererVKLayout::InMeshInstance));
    instances.firstInstances.flushMappedMemory(m_meshInfos.count() * sizeof(uint32));
    m_submission.flushFrame(frameIdx);

    instances.mappedMeshCount[0] = m_meshInfos.count(); // the mesh slots the culls' draw-list compaction walks
    instances.meshCount.flushMappedMemory(sizeof(uint32));


    bucketScope.stop();
    // First use creates the GPU buffers: re-record.
    ProfileScope debugLineScope("Debug lines upload", EProfileCategory::Renderer);
    if (m_debugLinePipeline.upload(frameIdx, m_debugLineVerts)) // drains + clears the per-worker lists
        setHaveToRecordCommandBuffers();
    debugLineScope.stop();
    // The beam cards added since beginFrame (the claims past MAX_CARDS were dropped); the count gates their scene stage.
    m_beamCardPipeline.upload(frameIdx, oc::span<const RendererVKLayout::LightInfo>(m_beamCards, oc::min(m_beamCardCount, BeamCardPipeline::MAX_CARDS)));

    // Reset the pool only on a frame that runs the sim (ParticleState); the flag clears after a successful submit.
    const bool particleResetCarried = m_particles.isResetPending() && m_particles.isEnabled() && m_instances.getInstanceCount() > 0;
    { // Particle emitter table + spawn map + decals into this slot's mapped buffers (fence waited).
        ProfileScope effectsScope("Effects upload", EProfileCategory::Renderer);
        // SIM delta, not a wall-clock difference: the GPU particle sim must freeze with the global
        // pause (present runs once per Time frame, so this is the same interval when unpaused).
        const float dt = oc::min((float)Globals::time.getSimDeltaSec(), 0.25f);
        uint32 spawnRequestTotal = 0;
        for (const auto& [slot, count] : m_particles.getSpawnRequests())
            spawnRequestTotal += count;
        m_particlePipeline.update(frameIdx, m_particles.getEmitters(), m_particles.getSpawnRequests(),
            dt * m_particles.getParams().timeScale, m_particles.getParams().collision, particleResetCarried);
        m_particles.clearSpawnRequests();
        m_decalPipeline.upload(frameIdx, m_submission.getDecalCount());

        if (m_particles.isEnabled())
        {
            const ParticlePipeline::DebugCounters counters = m_particlePipeline.getDebugCounters(frameIdx);
            if (m_particles.getParams().logStats && m_frameCounter % 120 == 0)
                printf("Particles: alive %u/%u (parity 0/1), dead %d, simGroups %u, emitters %u, spawn reqs %u, GPU spawns %u, dropped %u, broken %u, decals %u\n",
                    counters.alive[0], counters.alive[1], counters.deadCount, counters.simGroups,
                    m_particles.getNumEmitters(), spawnRequestTotal, counters.gpuSpawns,
                    counters.dropSpawns, counters.dropBroken, m_submission.getDecalCount());
            // Pool exhaustion is always logged (a full pool drops spawns silently), at most once a second.
            if (counters.dropSpawns > 0)
            {
                if (m_particles.shouldLogDrop(m_frameCounter))
                {
                    m_particles.noteDropLogged(m_frameCounter);
                    printf("Particles: POOL EXHAUSTED - dropped %u spawns this frame (alive %u, dead %d of %u, GPU spawns %u, emitters %u)\n",
                        counters.dropSpawns, counters.alive[1 - (frameIdx & 1u)], counters.deadCount,
                        RendererVKLayout::MAX_PARTICLES, counters.gpuSpawns, m_particles.getNumEmitters());
                }
            }
            else if (m_particles.wasDropping())
            {
                printf("Particles: pool recovered (dead %d of %u)\n", counters.deadCount, RendererVKLayout::MAX_PARTICLES);
                m_particles.clearDropping();
            }
            // Non-finite particles are retired by the sim; a steady count means a NaN source upstream.
            if (counters.dropBroken > 0 && m_frameCounter % 300 == 0)
                printf("Particles: retired %u non-finite particles this frame (NaN/Inf source upstream)\n", counters.dropBroken);
        }
    }

    {
        ProfileScope computeScope("Cull/skin update", EProfileCategory::Renderer);
        m_indirectCullComputePipeline.update(frameIdx, treeCullThreads()); // the cull threads (u_present_treeThreads)
        // Only the skinned nodes pushed this frame. The spawn mutex covers the tables, which grow under it.
        const std::lock_guard lock(m_spawnMutex);
        const auto skinning = m_skinned.writeFrame(m_frameCounter,
            m_skinningComputePipeline.getMappedPalettes(frameIdx), m_skinningComputePipeline.getMappedJobs(frameIdx));
        m_skinningComputePipeline.finishUpload(frameIdx, skinning.paletteEnd, skinning.numJobs, skinning.numGroups);
    }
    uploadScope.stop();

    {
        // Must run before the staging update, so stream-in uploads join this frame's batch.
        ProfileScope profileScope("Streamers", EProfileCategory::Renderer);
        Globals::textureStreamer.update();
        Globals::meshStreamer.update();
    }

    // Catch texture-array growth from containers loaded after beginFrame.
    m_textures.syncCapacity([this]() { waitForGpuAndFlushStaging(); });

    // Textures freed this frame: their slots rewrite to the fallback in recordCommandBuffers; the images live until no frame can sample them.
    m_textures.processPendingFrees(m_frameCounter);

    // The rain occlusion map exists only while the UBO asks for it: switching waits the GPU idle, allocates or frees, and re-records.
    const bool rainOcclusion = m_particles.isEnabled() && m_rainOcclusion.present;
    if (rainOcclusion != m_rainOcclusionPipeline.isActive())
    {
        ProfileScope profileScope("Rain occlusion switch", EProfileCategory::Wait);
        (void)Globals::device.graphicsQueueWaitIdle();
        const FileSystem::AllowMainThreadIO allowIo; // the first activation compiles the pipeline (rare, like F5)
        m_rainOcclusionPipeline.setActive(rainOcclusion);
        setHaveToRecordCommandBuffers();
    }
    // The snow site map's pipeline is built at its first activation (its images exist from the start).
    if (m_snowSiteTick.active && !m_snowSitePipeline.isBuilt())
    {
        const FileSystem::AllowMainThreadIO allowIo; // compiles the pipeline (once, like F5)
        m_snowSitePipeline.ensureBuilt(m_textures.getLayoutCap(), m_textures.getDescriptorCount());
    }

    joinGridBuilds(frameIdx, frameData); // before the staging update: a growth waits the GPU and flushes staging
    // Join the GPU-profiler collect here, before the mesh-buffer hold: recordCommandBuffers' join is then a no-op.
    Globals::jobSystem.wait(m_gpuCollectCounter);

    // Catch mesh buffer growth after beginFrame. HELD from here through the submit: no helping wait (JobSystem::wait)
    // and no mesh data allocation or free until the release (MeshDataManager::BufferHold).
    MeshDataManager::BufferHold meshBuffersHeld(Globals::meshDataManager);
    if (Globals::meshDataManager.getGeneration() != m_meshDataGeneration)
    {
        m_meshDataGeneration = Globals::meshDataManager.getGeneration();
        setHaveToRecordCommandBuffers();
    }

    vk::Semaphore waitSemaphore;
    {
        ProfileScope profileScope("Staging", EProfileCategory::Renderer);
        waitSemaphore = Globals::stagingManager.update();
    }
    // Two batches: the work goes to the GPU before the acquire, with no wait on the image. Only the swapchain pass
    // (recordPresentCommandBuffer) waits for it. No fence on the work batch: the present fence covers it.
    if (waitSemaphore != VK_NULL_HANDLE)
        frameData.primaryCommandBuffer.addWaitSemaphore(waitSemaphore, vk::PipelineStageFlagBits::eAllCommands); // eAllCommands (not just transfer) for GI BLAS
    waitFrameSlot(UINT64_MAX); // the slot's command buffers are re-recorded below, before the acquire (a no-op: the loop top waited it)
    {
        ProfileScope profileScope("Record command buffers", EProfileCategory::Renderer);
        recordCommandBuffers();
    }
    {
        ProfileScope profileScope("Submit work", EProfileCategory::Renderer);
        frameData.primaryCommandBuffer.submitGraphics();
    }
    {
        // Can block on the presentation engine (vsync backpressure lands here or in the fence wait).
        ProfileScope profileScope("Acquire image", EProfileCategory::Wait);
        if (!m_swapChain.acquireNextImage())
        {
            // The work batch is on the GPU with no fence and the slot does not advance: drain before the next slot writes.
            (void)Globals::device.graphicsQueueWaitIdle();
            Globals::openXR.endFrame(nullptr, nullptr, {}, vk::ImageLayout::eUndefined); // balance the begun XR frame
            // A resize drag holds the swapchain: skip this frame and rebuild once the hold ends.
            if (m_resizeHold)
                m_swapchainStale = true;
            else
                recreateSwapchain();
            return;
        }
    }
    {
        ProfileScope profileScope("Record present", EProfileCategory::Renderer);
        recordPresentCommandBuffer();
    }

    m_gpuProfiler.onSubmit(frameIdx); // CPU-time anchor for the GPU timeline fallback
    {
        ProfileScope profileScope("Submit", EProfileCategory::Renderer);
        m_swapChain.submitCommandBuffer(frameData.presentCommandBuffer);
    }
    // Submitted: a grow may replace the buffers now (it drains the GPU first; the next frame re-records).
    meshBuffersHeld.release();
    // The reset actually reached the GPU with this submission; until here any early-out above
    // (acquire failure -> recreateSwapchain return) keeps it pending for the next frame.
    if (particleResetCarried)
        m_particles.clearResetPending();
    // Latch this frame's rain occlusion request for the NEXT frame's begin-frame job (the request is
    // main-thread state written between the join and here); a frame with no request switches it off.
    m_particles.latchRainVolume();
    m_frameViewSet = false; // the next frame must publish its own view

    if (!m_screenshotPath.empty())
    {
        const oc::string path = oc::move(m_screenshotPath);
        m_screenshotPath.clear();
        captureScreenshot(path);
    }

    Globals::openXR.endFrame(m_vrEyes.getColorImage(0), m_vrEyes.getColorImage(1), m_swapChain.getLayout().extent, vk::ImageLayout::ePresentSrcKHR);

    {
        ProfileScope profileScope("Queue present", EProfileCategory::Wait);
        if (!m_swapChain.present())
        {
            if (m_resizeHold)
                m_swapchainStale = true; // rebuilt once the resize drag ends
            else
                recreateSwapchain();
        }
    }
    m_frameSlotWaited = false; // the slot advanced: next frame must wait its own fence first
}

// Screenshot: copies the swapchain image after the frame's submit, before present. Alpha is forced opaque (the scene writes TAA flags there).
void RendererState::captureScreenshot(const oc::string& path)
{
    ProfileScope profileScope("Screenshot", EProfileCategory::Renderer);
    const vk::Extent2D extent = m_swapChain.getLayout().extent;
    const vk::Format format = m_swapChain.getLayout().surfaceFormat.format;
    const bool bgra = format == vk::Format::eB8G8R8A8Unorm || format == vk::Format::eB8G8R8A8Srgb;
    const bool rgba = format == vk::Format::eR8G8B8A8Unorm || format == vk::Format::eR8G8B8A8Srgb;
    if ((!bgra && !rgba) || extent.width == 0 || extent.height == 0)
    {
        Log::warning(oc::format("Screenshot: unsupported swapchain format {} or empty extent, not written", (int)format));
        return;
    }
    const size_t bytes = (size_t)extent.width * extent.height * 4;
    Buffer readback;
    if (!readback.initialize(bytes, vk::BufferUsageFlagBits2::eTransferDst,
            vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent, false, "ScreenshotReadback"))
    {
        Log::warning("Screenshot: readback buffer allocation failed");
        return;
    }

    const vk::Image image = m_swapChain.getCurrentImage();
    const vk::ImageSubresourceRange range{ vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
    CommandBuffer copy;
    copy.initialize(vk::CommandBufferLevel::ePrimary, "Screenshot");
    vk::CommandBuffer cmd = copy.begin(true);
    const vk::ImageMemoryBarrier2 toSrc{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
        .oldLayout = vk::ImageLayout::ePresentSrcKHR,
        .newLayout = vk::ImageLayout::eTransferSrcOptimal,
        .image = image,
        .subresourceRange = range,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toSrc });
    const vk::BufferImageCopy region{
        .imageSubresource = { vk::ImageAspectFlagBits::eColor, 0, 0, 1 },
        .imageExtent = { extent.width, extent.height, 1 },
    };
    cmd.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal, readback.getBuffer(), 1, &region);
    const vk::ImageMemoryBarrier2 toPresent{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eNone,
        .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
        .newLayout = vk::ImageLayout::ePresentSrcKHR,
        .image = image,
        .subresourceRange = range,
    };
    const vk::MemoryBarrier2 toHost{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eHost,
        .dstAccessMask = vk::AccessFlagBits2::eHostRead,
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &toHost,
        .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toPresent });
    copy.end();
    copy.submitGraphics();
    (void)Globals::device.graphicsQueueWaitIdle();

    oc::vector<uint8> pixels(bytes);
    const oc::span<uint8> mapped = readback.mapMemory();
    memcpy(pixels.data(), mapped.data(), bytes);
    for (size_t i = 0; i < bytes; i += 4)
    {
        if (bgra)
            oc::swap(pixels[i], pixels[i + 2]);
        pixels[i + 3] = 255;
    }
    if (ImageIO::writePngRgba8(path, extent.width, extent.height, pixels, /*allowMainThread*/ true))
        Log::info(oc::format("Screenshot written to {} ({}x{})", path, extent.width, extent.height));
    else
        Log::warning("Screenshot: could not write " + path);
}

// ---- Clipboard relay ----
// Clipboard writes run on the window thread: from the second copy the previous owner is our own window, and a write from
// main would wait on itself until Windows gives up (5 s). A read before the pump gets the text on its way.
namespace
{
    Window* g_clipboardWindow = nullptr;
    void (*g_backendSetClipboard)(ImGuiContext*, const char*) = nullptr;
    const char* (*g_backendGetClipboard)(ImGuiContext*) = nullptr;
    std::mutex g_clipboardMutex;
    int g_clipboardWritesInFlight = 0;
    oc::string g_clipboardLatestWrite;
    oc::string g_clipboardReadBack;

    void setClipboardThroughWindowThread(ImGuiContext* ctx, const char* text)
    {
        {
            const std::lock_guard<std::mutex> lock(g_clipboardMutex);
            g_clipboardLatestWrite = text;
            ++g_clipboardWritesInFlight;
        }
        g_clipboardWindow->runOnWindowThread([ctx, copy = oc::string(text)]
        {
            g_backendSetClipboard(ctx, copy.c_str());
            const std::lock_guard<std::mutex> lock(g_clipboardMutex);
            --g_clipboardWritesInFlight;
        });
    }

    const char* getClipboardOrWriteInFlight(ImGuiContext* ctx)
    {
        {
            const std::lock_guard<std::mutex> lock(g_clipboardMutex);
            if (g_clipboardWritesInFlight > 0)
            {
                g_clipboardReadBack = g_clipboardLatestWrite;
                return g_clipboardReadBack.c_str();
            }
        }
        return g_backendGetClipboard(ctx);
    }

    void installClipboardRelay(Window& window)
    {
        ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
        g_clipboardWindow = &window;
        g_backendSetClipboard = platform.Platform_SetClipboardTextFn;
        g_backendGetClipboard = platform.Platform_GetClipboardTextFn;
        platform.Platform_SetClipboardTextFn = setClipboardThroughWindowThread;
        platform.Platform_GetClipboardTextFn = getClipboardOrWriteInFlight;
    }
}

void RendererState::initImgui(Window& window)
{
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;     // Enable Keyboard Controls
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    // No imgui.ini: ImGui would fopen() it past FileSystem.
    io.IniFilename = nullptr;

    // Creates the SDL system cursors among other window-affine work: on the window thread.
    window.runOnWindowThread([&] { ImGui_ImplSDL3_InitForVulkan((SDL_Window*)window.getWindowHandle()); }, /*wait*/ true);
    installClipboardRelay(window);
    ImGui_ImplVulkan_InitInfo init_info = {};
    init_info.ApiVersion = Globals::instance.getApiVersion();
    init_info.Instance = Globals::instance.getInstance();
    init_info.PhysicalDevice = Globals::device.getPhysicalDevice();
    init_info.Device = Globals::device.getDevice();
    init_info.QueueFamily = Globals::device.getGraphicsQueueIndex();
    init_info.Queue = Globals::device.getGraphicsQueue();
    init_info.PipelineCache = nullptr;
    init_info.DescriptorPool = nullptr;
    init_info.DescriptorPoolSize = 10;
    init_info.MinImageCount = 2;
    init_info.ImageCount = 2;
    init_info.Allocator = nullptr;
    init_info.CheckVkResultFn = imgui_check_vk_result;
    ImGui_ImplVulkan_Init(&init_info);

    ImGui_ImplVulkan_PipelineInfo pipeline_create;
    pipeline_create.RenderPass = m_renderPass.getRenderPass();
    pipeline_create.Subpass = 0;
    pipeline_create.MSAASamples = {};
    ImGui_ImplVulkan_CreateMainPipeline(&pipeline_create);
}

OC_FWD_ATTACH_END

