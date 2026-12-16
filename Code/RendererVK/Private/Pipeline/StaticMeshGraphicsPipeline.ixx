export module RendererVK:StaticMeshGraphicsPipeline;

import Core;

import :VK;
import :Buffer;
import :Layout;
import :GraphicsPipeline;
import :IndirectExecutionSet;
import :IndirectCommandsLayout;
import :DescriptorSet;
import :Texture;
import :Sampler;
import :GIProbePipeline;
import :GrassPipeline;
import :ClutterPipeline;
import :TreeVoxelFarPipeline;
import :SnowCapPipeline;

class CommandBuffer;
OC_FWD_ATTACH class ObjectContainer;

export class StaticMeshGraphicsPipeline final
{
public:
    StaticMeshGraphicsPipeline();
    ~StaticMeshGraphicsPipeline();
    StaticMeshGraphicsPipeline(const StaticMeshGraphicsPipeline&) = delete;

    struct RecordParams
    {
        DescriptorSet& descriptorSet;
        Buffer& ubo;
        Buffer& vertexBuffer;
        Buffer& indexBuffer;
        Buffer& materialInfoBuffer;
        Buffer& meshInstanceBuffer; // the cull's OutMeshInstance, at each draw slot (read by gl_InstanceIndex)
        Buffer& treeTypesBuffer;    // the bound tree set's type table (LitTree: the leaves' voxel grid)
        Buffer& indirectCommandBuffer;            // opaque draw sequences
        Buffer& transparentIndirectCommandBuffer; // transparent draw sequences
        Buffer& terrainTessCommandBuffer;         // tessellated terrain ground sequences (plain indirect draws)
        Buffer& terrainFilmCommandBuffer;         // terrain film sequences (plain indirect draws)
        Buffer& treeVoxelCommandBuffer;           // the trees' voxel-tier sequences (plain indirect draws: FragDepth)
        Buffer& drawCountBuffer;                  // the cull's compacted counts: [0] opaque, [1] transparent, [2] tess ground, [3] film, [4] tree voxels
        bool drawSky;                             // "Sky/Atmosphere/Enabled": one fullscreen triangle on the far plane

        Buffer& lightInfosBuffer;
		Buffer& lightGridsBuffer;
		Buffer& lightTableBuffer;

		Buffer& giGridDataBuffer;    // GI probe clipmap SH volume (read in the fragment shader)
		GiVolumeDescriptors giVolume; // the baked irradiance volume + sky SH (binding 21); empty = off

		Buffer& meshInfoBuffer;        // shadow-ray alpha test (firstIndex/vertexOffset per mesh)
		Buffer& rtMeshInstancesBuffer; // the unculled instance list the TLAS records index into

		vk::ImageView shadowMapView;       // sun cascaded shadow map (e2DArray depth)
		vk::Sampler shadowMapSampler;      // comparison sampler for PCF
		vk::Sampler shadowMapDepthSampler; // non-comparison sampler for the PCSS blocker search
		vk::ImageView grassNearShadowView; // the near grass cascade (one-layer e2DArray depth)
		vk::Sampler grassNearShadowSampler; // its comparison sampler

		vk::ImageView prevDepthView;       // LAST frame's full-res depth (edge weights of the reprojected AO upsample)
		vk::Sampler prevDepthSampler;

		vk::ImageView oceanMapsView;       // FFT ocean displacement/gradient array (VS displacement + FS shading)
		vk::Sampler oceanMapsSampler;

		uint32 viewIndex = 0; // selects u_views[viewIndex] via push constant (0 = centre/desktop, 1/2 = eyes)

		// The grass blades (GrassPipeline's cull outputs + the blade index buffer); null = none (VR).
		const GrassPipeline::Draw* grass = nullptr;
		// The ground clutter (ClutterPipeline's sorted records + draws, the rigid meshes); null = none (VR).
		const ClutterPipeline::Draw* clutter = nullptr;
		// The far voxel trees (TreeVoxelFarPipeline's sorted records + one draw per voxel mesh); null = none (VR).
		const TreeVoxelFarPipeline::Draw* treeVoxelFar = nullptr;
		// The snow caps (SnowCapPipeline's draws: one per LOD); null = none (VR).
		const SnowCapPipeline::Draw* snowCaps = nullptr;

		// The voxel hit target (SceneColor; nearest): the voxel march pass writes it, the late phase's lighting reads it.
		vk::ImageView voxelHitView;
		vk::Sampler voxelHitSampler;
    };

    // Each phase is its own render-pass instance: Opaque (the opaque set, tess ground, grass, clutter), VoxelMarch
    // (the voxel tier's march), Late (voxel lighting, terrain film, sky, transparent set).
    enum class RecordPhase { Opaque, VoxelMarch, Late };

    // voxelMarchPass: SceneColor::getVoxelMarchRenderPass.
    void initialize(vk::RenderPass renderPass, vk::RenderPass voxelMarchPass, uint32 maxUniqueMeshes, uint32 maxTextures, bool stereo = false);
    void reloadShaders(vk::RenderPass renderPass, vk::RenderPass voxelMarchPass, uint32 maxTextures);
    void resizeMeshCapacity(uint32 maxUniqueMeshes);
    // The opaque DGC scratch is shared with the shadow pass. Grows it to hold `size`. GPU idle.
    void reserveOpaquePreprocess(vk::DeviceSize size);
    Buffer& getOpaquePreprocessBuffer(uint32 frameIdx) { return m_preprocessBuffers[frameIdx]; }
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, RecordParams& params, RecordPhase phase);
    void updateAODescriptor(vk::DescriptorSet descriptorSet, vk::ImageView aoView, vk::Sampler aoSampler);
    void updateTlasDescriptor(vk::DescriptorSet descriptorSet, vk::AccelerationStructureKHR tlas);
    // Rewrites one slot of the texture array (TEXTURES_BINDING) with a streamed texture's current view.
    void updateTextureDescriptor(vk::DescriptorSet descriptorSet, uint32 slotIdx, vk::ImageView view);
    // Points the sky map binding (20) at GI's per-frame sky bake (GENERAL layout).
    void updateSkyMapDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView skyView, vk::Sampler skySampler);
    void updateCloudShadowDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView shadowView, vk::Sampler shadowSampler);
    void updateSmokeShadowDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView shadowView, vk::Sampler shadowSampler);
    // Points the terrain-data cascade binding (19) at the active ping-pong image (refreshed per frame).
    void updateTerrainHeightDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView terrainView, vk::Sampler terrainSampler);
    void updateFactionMapDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView factionView, vk::Sampler factionSampler);
    // Points the terrain wetness clipmap binding (18) at the wetness image (GENERAL layout).
    void updateTerrainWetnessDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView wetView, vk::Sampler wetSampler);
    void update(uint32 frameIdx, oc::vector<ObjectContainer*>& objectContainers);
    // Baked shader defines: they take effect at the next reloadShaders().
    void setOceanHitLights(bool enabled) { m_oceanHitLights = enabled; }
    void setOceanRtReflections(bool enabled) { m_oceanRtReflections = enabled; }
    void setOceanDebugMode(int mode) { m_oceanDebugMode = mode; }
    // Wireframe is baked pipeline state: GPU wait, reloadShaders() and re-record. Anisotropy: GPU wait, recreateSampler() and re-record.
    void recreateSampler();
    // Takes effect at the next recreateSampler().
    void setMipLodBias(float bias) { m_mipLodBias = bias; }
    float getMipLodBias() const { return m_mipLodBias; }
    void setShadowDebugMode(int mode) { m_shadowDebugMode = mode; }       // SHADOW_DEBUG define on the lit + terrain fragments
    void setLightGridDebugMode(int mode) { m_lightGridDebugMode = mode; } // LIGHT_GRID_DEBUG define, same shaders
    // Effective RT shadow flags (RT master AND the toggle), matching the UBO.
    void setRtShadows(bool sun, bool lights) { m_rtSunShadow = sun; m_rtLightShadows = lights; }
    // Baked: pom = TERRAIN_POM; tess = the tessellated terrain pipeline is built and recorded.
    void setTerrainRelief(bool pom, bool tess) { m_terrainPom = pom; m_terrainTess = tess; }
    bool getTerrainPom() const { return m_terrainPom; }
    bool getTerrainTess() const { return m_terrainTess; }
    vk::DescriptorSetLayout getDescriptorSetLayout() const { return m_graphicsPipeline.getDescriptorSetLayout(); }
    const IndirectExecutionSet& getIndirectExecutionSet() const { return m_indirectExecutionSet; }
    const IndirectCommandsLayout& getIndirectCommandsLayout() const { return m_indirectCommandsLayout; }

private:
    // Every stage that reads the view index push constant (VR); the tess terrain's evaluation stage projects.
    static constexpr vk::ShaderStageFlags VIEW_PUSH_STAGES = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment
        | vk::ShaderStageFlagBits::eTessellationControl | vk::ShaderStageFlagBits::eTessellationEvaluation;
    // The texture array: the set's HIGHEST binding (variable descriptor count). `binding = 27` in the shaders.
    static constexpr uint32 TEXTURES_BINDING = 28;

    void buildPipelineLayout(GraphicsPipelineLayout& layout, uint32 maxTextures);
    // Tessellated terrain: same bindings as the main layout, so the SAME set binds. Variant 0 = ground, 1 = overlay.
    void buildTerrainTessLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& tess);
    // Grass blades, from the main layout's bindings. Desktop only.
    void buildGrassLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& grass);
    // Ground clutter: rigid meshes, or flowers (the record only, built in the VS). Desktop only.
    void buildClutterLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& clutter, bool flowers);
    // Snow caps: no vertex input, both faces.
    void buildSnowCapLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& caps);
    // Voxel march pipelines, built against SceneColor's voxel march pass: the near tier and the far voxel trees (desktop only).
    void buildTreeVoxelMarchLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& march, bool far);
    void buildTreeVoxelMarch(const GraphicsPipelineLayout& main, bool reload);
    void buildDesktopExtras(const GraphicsPipelineLayout& main, bool reload); // grass + clutter + flowers + snow caps

    GraphicsPipeline m_graphicsPipeline;
    // Outside the execution set: plain indirect draws in record(), between the opaque and transparent executes.
    GraphicsPipeline m_terrainTessPipeline;
    GraphicsPipeline m_grassPipeline;
    bool m_grassBuilt = false;
    GraphicsPipeline m_grassSimplePipeline; // the far rings: grass.fs.glsl with GRASS_SIMPLE
    bool m_grassSimpleBuilt = false;
    GraphicsPipeline m_clutterPipeline;
    GraphicsPipeline m_flowerPipeline;
    GraphicsPipeline m_texturedFlowerPipeline; // the textured flower buckets: alpha-tested (CLUTTER_TEXTURED)
    bool m_clutterBuilt = false;
    bool m_flowerBuilt = false;
    bool m_texturedFlowerBuilt = false;
    GraphicsPipeline m_snowCapPipeline;
    bool m_snowCapBuilt = false;
    // Voxel march pipelines (they write FragDepth and the hit target).
    GraphicsPipeline m_treeVoxelMarchPipeline;
    bool m_treeVoxelMarchBuilt = false;
    GraphicsPipeline m_treeVoxelFarPipeline;
    bool m_treeVoxelFarBuilt = false;
    // Two sets: a set needs one fragment output interface. Opaque (colour + motion) and transparent (colour only).
    IndirectExecutionSet m_indirectExecutionSet;
    IndirectExecutionSet m_transparentExecutionSet;
    IndirectCommandsLayout m_indirectCommandsLayout;
    Sampler m_sampler;
    float m_mipLodBias = 0.0f;
    vk::RenderPass m_renderPass;
    vk::RenderPass m_voxelMarchPass;
    bool m_stereo = false;
    bool m_oceanHitLights = false; // OCEAN_HIT_LIGHTS define on the ocean fragment variant
    bool m_oceanRtReflections = true; // OCEAN_RT_REFLECTIONS define, matches OceanParams::rtReflections
    int  m_oceanDebugMode = 0;        // OceanParams::debugMode, baked as OCEAN_DEBUG_MODE (0 = no define)
    int  m_shadowDebugMode = 0;    // ShadowParams::debugMode, baked as SHADOW_DEBUG (0 = no define)
    int  m_lightGridDebugMode = 0; // LightGridParams::debugMode, baked as LIGHT_GRID_DEBUG (0 = no define)
    bool m_rtSunShadow = false;    // baked as LIT_RT_SUN_SHADOW
    bool m_rtLightShadows = true;  // baked as LIT_RT_LIGHT_SHADOWS
    // Set from Globals::settings.terrain before the pipelines are built (Renderer::attachSettingsListeners).
    bool m_terrainPom = false;     // baked as TERRAIN_POM on the terrain fragment shaders
    bool m_terrainTess = true;     // m_terrainTessPipeline built + its draws recorded
    bool m_terrainTessBuilt = false; // m_terrainTessPipeline initialized (later changes reload it)

    vk::DeviceSize m_preprocessSize = 0;         // this pipeline's own requirement (both sets)
    vk::DeviceSize m_sharedPreprocessSize = 0;   // the shadow pass's requirement (reserveOpaquePreprocess)
    vk::DeviceSize m_opaquePreprocessSize = 0;   // the opaque scratch: the larger of the two
    uint32 m_maxUniqueMeshes = 0; // what the preprocess scratch was last sized for (a shader reload asks again)
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_preprocessBuffers;            // opaque pass + the shadow pass
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_transparentPreprocessBuffers; // transparent pass

    // Grow-only: (re)creates the scratch buffers when the execution sets need more than they hold. GPU idle.
    void createPreprocessBuffers(uint32 maxUniqueMeshes);
    void recordExecuteGeneratedCommands(vk::CommandBuffer vkCommandBuffer, const IndirectExecutionSet& executionSet, Buffer& indirectCommandBuffer, Buffer& preprocessBuffer, Buffer& drawCountBuffer, uint32 countIdx);
    void createExecutionSets();
};