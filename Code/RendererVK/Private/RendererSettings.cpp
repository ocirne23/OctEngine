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

// The settings are registered (Settings::register*) before the Renderer exists as a device, so a Saved or --tweak
// value is already in Globals::settings here: the baked state the pipelines are created with is handed over below,
// up front. EVERY reload listener returns while !m_initialized (a later loadSaved / override may fire it before the
// device and the pipelines exist). The Renderer lives until exit, so it never removes its listeners.
void RendererState::attachSettingsListeners()
{
    EngineSettings& s = Globals::settings;
    const auto reRecord = [this]() { setHaveToRecordCommandBuffers(); };
    // The lit fragment variants' baked defines: GPU idle + static mesh pipeline reload + re-record.
    const auto reloadLitShaders = [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_staticMeshGraphicsPipeline.reloadShaders(m_perFrameData[0].sceneColor.getOpaqueRenderPass(), m_perFrameData[0].sceneColor.getVoxelMarchRenderPass(),
            m_textures.getLayoutCap());
        setHaveToRecordCommandBuffers();
    };

    // "Shadows/Debug mode" is the SHADOW_DEBUG define on the lit fragment variants.
    m_staticMeshGraphicsPipeline.setShadowDebugMode(s.shadow.debugMode);
    Tweak::onChange(s.shadow.debugMode, this, [this, reloadLitShaders]() {
        m_staticMeshGraphicsPipeline.setShadowDebugMode(m_shadowParams.debugMode);
        reloadLitShaders();
    });
    // THE GRASS BLADE MESH's sections are the rings' worst cases (grassRingLayout): the blades per cell, the base cell,
    // the range, the thinning and the LOD distances size them. GPU idle, rebuild where a section changed, re-record (the
    // draw binds the buffer; the same tweaks and "Simple shading distance" also move the draws' split between the two
    // grass pipelines).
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
    // The cloud toggles are baked defines (g_cloudShaders): a change reloads every shader.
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
    // The terrain relief's two BAKED switches: TERRAIN_POM (the terrain fragment shaders) and the tessellation (the
    // cull's TERRAIN_TESS_ROUTE + whether the tess pipeline exists and its draws are recorded).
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
    // The sky draw is in the cached static mesh secondary. So are its draw groups' debug labels.
    Tweak::onChange(s.sky.enabled, this, reRecord);
    Tweak::onChange(s.renderer.labelStaticMeshDraws, this, reRecord);
    Tweak::onChange(s.foliage.voxelMarchRate, this, reRecord); // the voxel march's shading rate: set in its cached draws
    // The master + GI toggles are baked into the cached GI secondary; the master, "RT Sun" and "RT Lights"
    // also into the lit fragments (LIT_RT_*).
    m_staticMeshGraphicsPipeline.setRtShadows(s.rt.effectiveSunShadow(), s.rt.effectiveLightShadows());
    const auto onRtShadows = [this, reloadLitShaders]() {
        m_staticMeshGraphicsPipeline.setRtShadows(m_rtParams.effectiveSunShadow(), m_rtParams.effectiveLightShadows());
        reloadLitShaders();
    };
    Tweak::onChange(s.rt.enabled, this, onRtShadows);
    Tweak::onChange(s.rt.giEnabled, this, reRecord);
    Tweak::onChange(s.rt.rtLightShadows, this, onRtShadows);
    Tweak::onChange(s.rt.rtSunShadow, this, onRtShadows);
    // RTAO: every knob is baked into the cached secondary; "Alpha Test" is a define of its pipeline.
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
    // The DLSS mode sets the render resolution: GPU idle + the render-size targets re-created (initDeviceAndSwapchain
    // sizes them from the registered value).
    const auto onRenderResolution = [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        applyRenderResolution();
    };
    Tweak::onChange(s.dlss.mode, this, onRenderResolution);
    Tweak::onChange(s.dlss.preset, this, reRecord);
    Tweak::onChange(s.dlss.mipBias, this, onRenderResolution);
    // Motion blur and bloom ride the cached secondaries (push constants) or gate them: every change re-records.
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
    // The composite push constants.
    Tweak::onChange(s.post.exposureEV, this, reRecord);
    Tweak::onChange(s.post.tonemapper, this, reRecord);
    Tweak::onChange(s.post.autoExposure, this, reRecord);
    // "Debug Mode" = the LIGHT_GRID_DEBUG define on the lit fragments (the LOD params are read by the CPU build
    // every frame: no listener).
    m_staticMeshGraphicsPipeline.setLightGridDebugMode(s.lightGrid.debugMode);
    Tweak::onChange(s.lightGrid.debugMode, this, [this, reloadLitShaders]() {
        m_staticMeshGraphicsPipeline.setLightGridDebugMode(m_lightGridParams.debugMode);
        reloadLitShaders();
    });
    // Wireframe is baked pipeline state (polygonMode): the lit shader reload pattern.
    Tweak::onChange(s.renderer.wireframe, this, reloadLitShaders);
    // "Anisotropy": a new scene texture sampler; the re-record writes it into every texture slot.
    Tweak::onChange(s.renderer.anisotropyLevel, this, [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_staticMeshGraphicsPipeline.recreateSampler();
        setHaveToRecordCommandBuffers();
    });
    Tweak::onChange(s.renderer.vsync, this, [this]() { if (m_initialized) recreateSwapchain(); });
    // "Terrain/Water" Diffusion is a baked define on the wetness compute shader.
    Tweak::onChange(s.renderer.terrainWetDiffusion, this, [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_terrainWetnessPipeline.reloadShaders();
        setHaveToRecordCommandBuffers();
    });
    // The GI grid shape is a #define in every probe-sampling shader: GPU idle, the SH clipmap re-allocated, EVERY
    // shader reloaded (reloadShaders waits + re-records). GIProbePipeline::initialize allocates from the registered value.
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
    // The irradiance volume: only the volume images and the defines change - the probe history stays.
    const auto onGiVolume = [this]() {
        if (!m_initialized || Globals::device.graphicsQueueWaitIdle() != vk::Result::eSuccess)
            return;
        m_giProbePipeline.resizeVolume();
        self().reloadShaders();
    };
    Tweak::onChange(s.gi.grid.volume, this, onGiVolume);
    Tweak::onChange(s.gi.grid.volumeRes, this, onGiVolume);
    // The debug probes' colour mode and radius are push constants of the cached debug secondary.
    Tweak::onChange(s.gi.debugMode, this, reRecord);
    Tweak::onChange(s.gi.debugRadius, this, reRecord);
}

OC_FWD_ATTACH_END
