module RendererVK;

import Core;
import Core.glm;
import Settings;
import Settings.Tweaks;

import :VK;
import :Layout;

OC_FWD_ATTACH_BEGIN

static_assert(oc::size(ForceFieldParams{}.teamColors) == RendererVKLayout::MAX_FORCE_TEAMS, "ForceFieldParams::teamColors must cover MAX_FORCE_TEAMS (Settings.Render cannot import :Layout)");
static_assert(GrassParams::MAX_BLADES == (int)RendererVKLayout::GRASS_MAX_BLADES, "GrassParams::MAX_BLADES (the \"Blades per patch\" range) must match GRASS_MAX_BLADES");
static_assert(GrassParams::TYPES == (int)RendererVKLayout::GRASS_TYPES, "GrassParams::TYPES must match GRASS_TYPES");

RendererState::RendererState()
    : m_farTreeParams(Globals::settings.farTree)
    , m_grassParams(Globals::settings.grass)
    , m_rockParams(Globals::settings.rock)
    , m_clutterParams(Globals::settings.clutter)
    , m_skyParams(Globals::settings.sky)
    , m_windParams(Globals::settings.wind)
    , m_shadowParams(Globals::settings.shadow)
    , m_foliageParams(Globals::settings.foliage)
    , m_fogParams(Globals::settings.fog)
    , m_cloudParams(Globals::settings.clouds)
    , m_postParams(Globals::settings.post)
    , m_rtParams(Globals::settings.rt)
    , m_rtaoParams(Globals::settings.rtao)
    , m_lightGridParams(Globals::settings.lightGrid)
    , m_taaParams(Globals::settings.taa)
    , m_dlssParams(Globals::settings.dlss)
    , m_motionBlurParams(Globals::settings.motionBlur)
    , m_bloomParams(Globals::settings.bloom)
    , m_lodParams(Globals::settings.lod)
{
}

float Renderer::getOceanWorldScale() const { return oceanWorldScaled(Globals::settings.ocean).s; }
float RendererState::getOceanSwashAmp() const { return glm::clamp(Globals::settings.ocean.swashAmp, 0.04f, 4.0f); } // the tweak min: the reach is >= 0.01
float RendererState::getOceanBubbleDepth() const { return glm::max(oceanWorldScaled(Globals::settings.ocean).bubbleDepth, 0.0f); }
float RendererState::getOceanBubbleBrightness() const { return glm::max(Globals::settings.ocean.bubbleBrightness, 0.0f); }

void Renderer::setAmbientLight(const glm::vec3& color, float intensity) { m_skyParams.ambientColor = color; m_skyParams.ambientIntensity = intensity; }
void Renderer::setSkyRadiance(const glm::vec3& color, float intensity) { m_skyParams.skyRadianceColor = color; m_skyParams.skyRadianceIntensity = intensity; m_uboLocksDirty = true; }
void Renderer::setSkyParams(const SkyParams& sky) { m_skyParams = sky; m_uboLocksDirty = true; }
void Renderer::setFogParams(const FogParams& fog) { m_fogParams = fog; m_uboLocksDirty = true; }
void Renderer::setPostParams(const PostParams& post) { m_postParams = post; setHaveToRecordCommandBuffers(); m_uboLocksDirty = true; }
void Renderer::setShadowParams(const ShadowParams& params) { m_shadowParams = params; m_uboLocksDirty = true; }
bool Renderer::isVSyncEnabled() const { return Globals::settings.renderer.vsync; }

float RendererState::grassRange() const { return grassActive() ? m_grassParams.range : 0.0f; }
bool RendererState::grassActive() const { return m_grassParams.enabled && m_sceneViewCount == 1; }
bool RendererState::grassNearShadowActive() const { return grassActive() && m_grassParams.nearShadows && !m_rtParams.effectiveSunShadow(); }
bool RendererState::clutterActive() const { return m_clutterParams.enabled && m_sceneViewCount == 1 && m_clutterPipeline.numTypes() > 0; }
float RendererState::clutterPatchSize() const { return glm::clamp(m_clutterParams.patchSize, 1.0f, 16.0f); }
bool RendererState::cloudsEnabled() const { return m_cloudParams.enabled && !m_cloudsSuppressed; }
bool RendererState::taaActive() const { return m_taaParams.taaEnabled && !dlssActive(); }
bool RendererState::motionBlurEnabled() const { return m_motionBlurParams.enabled && m_motionBlurParams.shutter > 0.0f && m_sceneViewCount == 1 && !upscaling(); }
bool RendererState::bloomEnabled() const { return m_bloomParams.enabled && m_sceneViewCount == 1; }
float RendererState::bloomMixIntensity() const { return bloomEnabled() ? glm::max(m_bloomParams.intensity, 0.005f) : 0.0f; }
float RendererState::dlssMipBias() const { return dlssActive() && m_dlssParams.mipBias && upscaling() ? glm::log2(m_renderScale.y) : 0.0f; }

bool RendererState::syncCloudDefines()
{
    const RendererVKLayout::CloudShaderConfig config{ .clouds = m_cloudParams.enabled, .shadows = m_cloudParams.shadows,
        .selfShadowFromMap = m_cloudParams.selfShadowFromMap, .powder = m_cloudParams.powder > 0.0f,
        .checkerboard = m_cloudParams.checkerboard, .debugMode = m_cloudParams.debugMode };
    if (config == RendererVKLayout::g_cloudShaders)
        return false;
    RendererVKLayout::g_cloudShaders = config;
    return true;
}

uint32 RendererState::addMeshLodGroup(const MeshLodGroup& group)
{
    const uint8 rtLevel = (uint8)oc::clamp(m_rtParams.blasLodLevel, 0, (int)group.numLods - 1);
    for (uint8 k = 0; k < group.numLods; ++k)
        m_rt.accel().setMeshAlias(group.meshIdx[k], group.meshIdx[rtLevel]);
    return m_meshLods.addGroup(group);
}

// Every reload listener returns while !m_initialized: a Saved or --tweak value can fire it before the device and the
// pipelines exist. The Renderer lives until exit and never removes its listeners.
void RendererState::attachSettingsListeners()
{
    EngineSettings& s = Globals::settings;
    const auto reRecord = [this]() { setHaveToRecordCommandBuffers(); };
    const auto reloadLitShaders = [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_staticMeshGraphicsPipeline.reloadShaders(m_perFrameData[0].sceneColor.getOpaqueRenderPass(), m_perFrameData[0].sceneColor.getVoxelMarchRenderPass(),
            m_textures.getLayoutCap());
        setHaveToRecordCommandBuffers();
    };

    m_staticMeshGraphicsPipeline.setShadowDebugMode(s.shadow.debugMode);
    Tweak::onChange(s.shadow.debugMode, this, [this, reloadLitShaders]() {
        m_staticMeshGraphicsPipeline.setShadowDebugMode(m_shadowParams.debugMode);
        reloadLitShaders();
    });
    // The grass blade mesh is sized by these tweaks: GPU idle, rebuild it, re-record.
    const auto onGrassMesh = [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_grassPipeline.setMesh((uint32)m_grassParams.bladesPerPatch, grassRingLayout().lodBlades);
        setHaveToRecordCommandBuffers();
    };
    Tweak::onChange(s.grass.bladesPerPatch, this, onGrassMesh);
    for (const float* value : { &s.grass.patchSize, &s.grass.range, &s.grass.rangeFade, &s.grass.thinStart, &s.grass.thinExponent,
        &s.grass.lod1Distance, &s.grass.lod2Distance, &s.grass.lod3Distance, &s.grass.simpleShadingDistance })
        Tweak::onChange(*value, this, onGrassMesh);
    // Cloud toggles are baked defines (g_cloudShaders).
    syncCloudDefines();
    const auto onCloudDefines = [this]() {
        if (!syncCloudDefines() || !m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        self().reloadShaders();
    };
    Tweak::onChange(s.clouds.enabled, this, onCloudDefines);
    Tweak::onChange(s.clouds.shadows, this, onCloudDefines);
    Tweak::onChange(s.clouds.selfShadowFromMap, this, onCloudDefines);
    Tweak::onChange(s.clouds.checkerboard, this, onCloudDefines);
    Tweak::onChange(s.clouds.debugMode, this, onCloudDefines);
    Tweak::onChange(s.clouds.powder, this, onCloudDefines);
    // Baked relief switches: TERRAIN_POM and tessellation.
    m_staticMeshGraphicsPipeline.setTerrainRelief(s.terrain.texParallaxEnabled, s.terrain.texTessEnabled);
    m_indirectCullComputePipeline.setTerrainTess(s.terrain.texTessEnabled);
    const auto onTerrainRelief = [this]() {
        const TerrainSettings& t = Globals::settings.terrain;
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_staticMeshGraphicsPipeline.setTerrainRelief(t.texParallaxEnabled, t.texTessEnabled);
        m_staticMeshGraphicsPipeline.reloadShaders(m_perFrameData[0].sceneColor.getOpaqueRenderPass(), m_perFrameData[0].sceneColor.getVoxelMarchRenderPass(),
            m_textures.getLayoutCap());
        m_indirectCullComputePipeline.setTerrainTess(t.texTessEnabled);
        m_indirectCullComputePipeline.reloadShaders();
        setHaveToRecordCommandBuffers();
    };
    Tweak::onChange(s.terrain.texParallaxEnabled, this, onTerrainRelief);
    Tweak::onChange(s.terrain.texTessEnabled, this, onTerrainRelief);
    // The sky draw and the debug labels are in the cached static mesh secondary.
    Tweak::onChange(s.sky.enabled, this, reRecord);
    Tweak::onChange(s.renderer.labelStaticMeshDraws, this, reRecord);
    Tweak::onChange(s.foliage.voxelMarchRate, this, reRecord);
    // Baked into the cached GI secondary and the lit fragments (LIT_RT_*).
    m_staticMeshGraphicsPipeline.setRtShadows(s.rt.effectiveSunShadow(), s.rt.effectiveLightShadows());
    const auto onRtShadows = [this, reloadLitShaders]() {
        m_staticMeshGraphicsPipeline.setRtShadows(m_rtParams.effectiveSunShadow(), m_rtParams.effectiveLightShadows());
        reloadLitShaders();
    };
    Tweak::onChange(s.rt.enabled, this, onRtShadows);
    Tweak::onChange(s.rt.giEnabled, this, reRecord);
    Tweak::onChange(s.rt.rtLightShadows, this, onRtShadows);
    Tweak::onChange(s.rt.rtSunShadow, this, onRtShadows);
    // RTAO knobs are baked into the cached secondary; alphaTest reloads its pipeline.
    Tweak::onChange(s.rtao.enabled, this, reRecord);
    Tweak::onChange(s.rtao.rays, this, reRecord);
    Tweak::onChange(s.rtao.radius, this, reRecord);
    Tweak::onChange(s.rtao.power, this, reRecord);
    Tweak::onChange(s.rtao.intensity, this, reRecord);
    Tweak::onChange(s.rtao.fadeStart, this, reRecord);
    Tweak::onChange(s.rtao.maxDistance, this, reRecord);
    Tweak::onChange(s.rtao.normalBias, this, reRecord);
    Tweak::onChange(s.rtao.distanceBias, this, reRecord);
    Tweak::onChange(s.rtao.maxHistory, this, reRecord);
    Tweak::onChange(s.rtao.blurRadius, this, reRecord);
    Tweak::onChange(s.rtao.alphaTest, this, [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_rtaoPipeline.reloadShaders();
        setHaveToRecordCommandBuffers();
    });
    Tweak::onChange(s.taa.taaEnabled, this, reRecord);
    Tweak::onChange(s.taa.taaFeedback, this, reRecord);
    Tweak::onChange(s.taa.taaOceanFeedback, this, reRecord);
    // Render resolution: GPU idle, then the render-size targets are re-created.
    const auto onRenderResolution = [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        applyRenderResolution();
    };
    Tweak::onChange(s.dlss.mode, this, onRenderResolution);
    Tweak::onChange(s.dlss.preset, this, reRecord);
    Tweak::onChange(s.dlss.mipBias, this, onRenderResolution);
    Tweak::onChange(s.motionBlur.enabled, this, reRecord);
    Tweak::onChange(s.motionBlur.shutter, this, reRecord);
    Tweak::onChange(s.motionBlur.maxRadius, this, reRecord);
    Tweak::onChange(s.motionBlur.cameraScale, this, reRecord);
    Tweak::onChange(s.motionBlur.samples, this, reRecord);
    Tweak::onChange(s.bloom.enabled, this, reRecord);
    Tweak::onChange(s.bloom.intensity, this, reRecord);
    Tweak::onChange(s.bloom.threshold, this, reRecord);
    Tweak::onChange(s.bloom.knee, this, reRecord);
    Tweak::onChange(s.bloom.radius, this, reRecord);
    Tweak::onChange(s.bloom.levels, this, reRecord);
    Tweak::onChange(s.post.exposureEV, this, reRecord);
    Tweak::onChange(s.post.tonemapper, this, reRecord);
    Tweak::onChange(s.post.autoExposure, this, reRecord);
    // Debug mode is a define of the lit fragments (the LOD params are read every frame: no listener).
    m_staticMeshGraphicsPipeline.setLightGridDebugMode(s.lightGrid.debugMode);
    Tweak::onChange(s.lightGrid.debugMode, this, [this, reloadLitShaders]() {
        m_staticMeshGraphicsPipeline.setLightGridDebugMode(m_lightGridParams.debugMode);
        reloadLitShaders();
    });
    // Wireframe is baked pipeline state (polygonMode).
    Tweak::onChange(s.renderer.wireframe, this, reloadLitShaders);
    Tweak::onChange(s.renderer.anisotropyLevel, this, [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_staticMeshGraphicsPipeline.recreateSampler();
        setHaveToRecordCommandBuffers();
    });
    Tweak::onChange(s.renderer.vsync, this, [this]() { if (m_initialized) recreateSwapchain(); });
    // Baked define of the wetness compute shader.
    Tweak::onChange(s.renderer.terrainWetDiffusion, this, [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_terrainWetnessPipeline.reloadShaders();
        setHaveToRecordCommandBuffers();
    });
    // The grid shape is a #define in every probe-sampling shader: GPU idle, re-allocate the SH clipmap, reload all shaders.
    const auto onGiGrid = [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_giProbePipeline.resizeGrid();
        self().reloadShaders();
    };
    Tweak::onChange(s.gi.grid.numCascades, this, onGiGrid);
    Tweak::onChange(s.gi.grid.dimLog2X, this, onGiGrid);
    Tweak::onChange(s.gi.grid.dimLog2Y, this, onGiGrid);
    Tweak::onChange(s.gi.grid.dimLog2Z, this, onGiGrid);
    Tweak::onChange(s.gi.grid.focusOffsetY, this, onGiGrid);
    // Only the volume images and defines change; the probe history stays.
    const auto onGiVolume = [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_giProbePipeline.resizeVolume();
        self().reloadShaders();
    };
    Tweak::onChange(s.gi.grid.volume, this, onGiVolume);
    Tweak::onChange(s.gi.grid.volumeRes, this, onGiVolume);
    // Push constants of the cached debug secondary.
    Tweak::onChange(s.gi.debugMode, this, reRecord);
    Tweak::onChange(s.gi.debugRadius, this, reRecord);
}

OC_FWD_ATTACH_END
