export module RendererVK:CloudPipeline;

import Core;
import Core.glm;
import :VK;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :ComputePipeline;
import :GraphicsPipeline;
import :DescriptorSet;
import :Layout;

// ---- Volumetric clouds and the cloud shadow map ----
// The shadow map is ONE image, not per frame slot: its tiles must survive between updates. Two layers per cascade:
// the snapshot the consumers read, and the one being rendered (swapped by RendererState::buildUboClouds).
export class CloudPipeline final
{
public:
    static constexpr uint32 SHADOW_RESOLUTION = 512;
    static constexpr uint32 SHADOW_CASCADES = 2;
    static constexpr uint32 SHADOW_LAYERS = SHADOW_CASCADES * 2; // cascade c: layers 2 c and 2 c + 1
    // A cascade's map is 4^split tiles, one per frame.
    static constexpr uint32 SHADOW_MAX_SPLIT = 4;
    static_assert((SHADOW_RESOLUTION >> SHADOW_MAX_SPLIT) % 8 == 0, "a tile is whole 8 x 8 workgroups");
    // One tile of one snapshot, this frame.
    struct ShadowDraw
    {
        glm::vec4 centre{ 0.0f }; // xyz = the map's middle relative to the centre view's camera (m), w = the texel size (m)
        glm::vec4 sun{ 0.0f };    // xyz = the snapshot's light direction
        uint32 layer = 0;
        uint32 cascade = 0;
        uint32 tileX = 0;
        uint32 tileY = 0;
        uint32 tileSize = 0;      // not pushed: the dispatch size
    };
    static constexpr uint32 SKY_UPDATE_FRAMES = 4;
    // 0 = the mirror sky (seen from the ground under the camera), 1 = the GI sky (averaged over observers).
    static constexpr uint32 SKY_LAYERS = 2;

    CloudPipeline() = default;
    ~CloudPipeline();
    CloudPipeline(const CloudPipeline&) = delete;

    // viewCount > 1 (VR): separate half-res images + history per eye.
    void initialize(uint32 fullWidth, uint32 fullHeight, vk::RenderPass sceneRenderPass, uint32 viewCount);
    void recreateImages(uint32 fullWidth, uint32 fullHeight);
    void reloadShaders(vk::RenderPass sceneRenderPass); // the caller has waited for the GPU

    struct RecordParams
    {
        Buffer& ubo;
        vk::ImageView sceneDepthView; // SCENE_DEPTH_SAMPLED_LAYOUT: this frame's, after the opaque stages
        vk::Sampler   sceneDepthSampler;
        vk::ImageView skyMapView;     // GI's sky bake (GENERAL): the ambient
        vk::Sampler   skyMapSampler;
    };
    // March + temporal for one eye (compute, no render pass).
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const RecordParams& params);
    // 0 = march, 1 = temporal. No barriers: the caller's (Renderer::recordPostSceneCompute).
    static constexpr uint32 NUM_PHASES = 2;
    void recordPhase(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const RecordParams& params, uint32 phase);

    struct ApplyParams
    {
        Buffer& ubo;
        vk::ImageView sceneDepthView;
        vk::Sampler   sceneDepthSampler;
        // GENERAL; read only while it marched (u_foliage_farMarched).
        vk::ImageView farTreesColorView;
        vk::ImageView farTreesDepthView;
        vk::Sampler   farTreesSampler;
    };
    // The fullscreen apply draw; the caller is inside the scene-colour render pass with the viewport set.
    void recordApply(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const ApplyParams& params);

    // This frame's shadow map tiles (one per cascade), recorded straight into the primary.
    void recordShadow(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo, oc::span<const ShadowDraw> draws);
    // Recorded after recordShadow and before GI's sky-map bake.
    void recordSky(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo, vk::ImageView skyMapView, vk::Sampler skyMapSampler);
    vk::ImageView getSkyCloudsView() const { return m_skyClouds.view; } // GENERAL, 2D array (SKY_LAYERS)
    vk::ImageView getShadowView() const { return m_shadow.view; } // sampler2DArray, GENERAL
    vk::Sampler getShadowSampler() const { return m_linearSampler; }
    // GENERAL. The fog apply reads them when the fog is on.
    vk::ImageView getAccumColorView(uint32 frameIdx, uint32 eye) const { return m_accumColor.view[slot(frameIdx, eye)]; }
    vk::ImageView getAccumDepthView(uint32 frameIdx, uint32 eye) const { return m_accumDepth.view[slot(frameIdx, eye)]; }
    vk::Sampler getLinearSampler() const { return m_linearSampler; }

private:
    static constexpr uint32 MAX_VIEWS = 2;
    static constexpr uint32 SLOTS = RendererVKLayout::NUM_FRAMES_IN_FLIGHT * MAX_VIEWS;
    static uint32 slot(uint32 frameIdx, uint32 eye) { return frameIdx * MAX_VIEWS + eye; }

    struct ImageSet
    {
        oc::array<vk::Image, SLOTS> image{};
        oc::array<VmaAllocation, SLOTS> memory{};
        oc::array<vk::ImageView, SLOTS> view{};
    };
    struct NoiseTexture
    {
        vk::Image image;
        VmaAllocation memory{};
        vk::ImageView view;        // all mips (sampled)
        vk::ImageView storageView; // mip 0 (the generator's output)
        uint32 size = 0;
        uint32 mipLevels = 1;
        bool is3D = false;
    };

    struct ShadowMapImage
    {
        vk::Image image;
        VmaAllocation memory{};
        vk::ImageView view;
    };

    void buildNoiseLayout(ComputePipelineLayout& layout, uint32 kind);
    void buildShadowLayout(ComputePipelineLayout& layout);
    void buildSkyLayout(ComputePipelineLayout& layout);
    void createShadowMap();
    void createSkyClouds();
    void buildMarchLayout(ComputePipelineLayout& layout);
    void buildTemporalLayout(ComputePipelineLayout& layout);
    void buildApplyLayout(GraphicsPipelineLayout& layout);
    void createNoiseTexture(NoiseTexture& tex, uint32 size, bool is3D, vk::Format format, const char* debugName);
    void destroyNoiseTexture(NoiseTexture& tex);
    void generateNoise();
    void createImageSet(ImageSet& set, const char* debugName);
    void destroyImageSet(ImageSet& set);
    oc::array<vk::DescriptorImageInfo, 4> noiseInfos() const;

    uint32 m_viewCount = 1;
    uint32 m_width = 0; // half-res
    uint32 m_height = 0;

    ComputePipeline m_noiseBasePipeline;   // one generator per storage format (cloud_noise.cs.glsl NOISE_3D)
    ComputePipeline m_noiseDetailPipeline;
    ComputePipeline m_noise2DPipeline;
    ComputePipeline m_shadowPipeline;
    ComputePipeline m_marchPipeline;
    ComputePipeline m_temporalPipeline;
    GraphicsPipeline m_applyPipeline;
    oc::array<DescriptorSet, 4> m_noiseSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_shadowSets;
    ShadowMapImage m_shadow;
    ComputePipeline m_skyPipeline;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_skySets;
    ShadowMapImage m_skyClouds; // lat-long RGBA16F, SKY_LAYERS layers (in-scatter, transmittance), GENERAL for life
    oc::array<DescriptorSet, SLOTS> m_marchSets;
    oc::array<DescriptorSet, SLOTS> m_temporalSets;
    oc::array<DescriptorSet, SLOTS> m_applySets;

    NoiseTexture m_base;
    NoiseTexture m_detail;
    NoiseTexture m_weather;
    NoiseTexture m_curl;
    ImageSet m_marchColor;
    ImageSet m_marchDepth;
    ImageSet m_accumColor;
    ImageSet m_accumDepth;
    vk::Sampler m_noiseSampler;  // linear, repeat, all mips
    vk::Sampler m_linearSampler; // linear, clamp (the half-res images)
};
