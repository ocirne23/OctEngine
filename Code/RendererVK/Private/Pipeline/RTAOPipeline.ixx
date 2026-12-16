export module RendererVK:RTAOPipeline;

import Core;
import :VK;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :ComputePipeline;
import :DescriptorSet;
import :Sampler;
import :Layout;
import :RenderParams;
import Settings.fwd;

// Ray-traced AO: trace, temporal and spatial passes at half resolution. Passes and rules: Lighting.md ("RTAO and normals").
// DEPTH IS THE ONLY GEOMETRY INPUT: the normal is derived from it (normalFromDepth, shared.inc.glsl).
export class RTAOPipeline final
{
public:
    RTAOPipeline() = default;
    ~RTAOPipeline();
    RTAOPipeline(const RTAOPipeline&) = delete;

    // viewCount > 1 (VR): a separate AO image set and history per eye. maxTextures: the fixed layout cap.
    // numTextureDescriptors: the live count of the variable-count texture array.
    void initialize(const RTAOParams* pParams, uint32 fullWidth, uint32 fullHeight, uint32 maxTextures, uint32 numTextureDescriptors, uint32 viewCount = 1);
    void recreateImages(uint32 fullWidth, uint32 fullHeight);
    void resizeTextureDescriptors(uint32 numTextureDescriptors);
    void reloadShaders();

    struct RecordParams
    {
        Buffer& ubo;
        vk::ImageView sceneDepthView;        // this frame (the trace + blur derive the normal from it)
        vk::ImageView prevSceneDepthView;    // previous frame (disocclusion)
        vk::Sampler   sceneDepthSampler;
        vk::ImageView motionView;            // this frame's motion target (SHADER_READ_ONLY): the temporal pass's reprojection
        vk::AccelerationStructureKHR tlas;
        // Geometry + materials for the alpha-masked candidate test (only consulted when RTAOParams::alphaTest).
        Buffer& vertexBuffer;
        Buffer& indexBuffer;
        Buffer& meshInfos;
        Buffer& meshInstances;
        Buffer& materialInfos;
    };
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const RecordParams& params);
    // Phases 0 trace, 1 temporal, 2 blur, with no barriers: the caller orders them (desktop post-scene group). record() adds barriers (VR).
    uint32 numPhases() const { return 3u; }
    void recordPhase(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const RecordParams& params, uint32 phase);
    // Rewrites one slot of the trace sets' texture array (binding 10, all eyes) with a streamed texture's current view.
    void updateTextureDescriptor(uint32 frameIdx, uint32 slotIdx, vk::ImageView view);

    // Final denoised AO (half-res) for an eye. The forward pass samples the PREVIOUS slot's, via getAOSampler().
    vk::ImageView getAOView(uint32 frameIdx, uint32 eye) const { return m_final.view[slot(frameIdx, eye)]; }
    vk::Sampler   getAOSampler() const { return m_aoSampler; }
    uint32 getWidth() const  { return m_width; }
    uint32 getHeight() const { return m_height; }

private:
    static constexpr uint32 MAX_VIEWS = 2;
    static constexpr uint32 SLOTS = RendererVKLayout::NUM_FRAMES_IN_FLIGHT * MAX_VIEWS;
    static uint32 slot(uint32 frameIdx, uint32 eye) { return frameIdx * MAX_VIEWS + eye; }

    struct ImageSet
    {
        oc::array<vk::Image, SLOTS> image{};
        oc::array<VmaAllocation, SLOTS> memory{};
        oc::array<vk::ImageView, SLOTS> view{};
        oc::array<bool, SLOTS> initialized{};
    };

    void buildTraceLayout(ComputePipelineLayout& layout, uint32 maxTextures);
    void buildTemporalLayout(ComputePipelineLayout& layout);
    void buildSpatialLayout(ComputePipelineLayout& layout);
    void createImageSet(ImageSet& set, const char* debugName);
    void destroyImageSet(ImageSet& set);
    void transitionToGeneral(vk::CommandBuffer cmd, ImageSet& set, uint32 slotIdx, bool forWrite);

    uint32 m_viewCount = 1;
    ComputePipeline m_tracePipeline;
    ComputePipeline m_temporalPipeline;
    ComputePipeline m_spatialPipeline;
    oc::array<DescriptorSet, SLOTS> m_traceSets;
    oc::array<DescriptorSet, SLOTS> m_temporalSets;
    oc::array<DescriptorSet, SLOTS> m_spatialSets;

    const RTAOParams* m_pParams = nullptr;
    uint32 m_maxTextures = 0;
    Sampler m_textureSampler;

    uint32 m_width = 0;
    uint32 m_height = 0;
    ImageSet m_raw;
    ImageSet m_accum;
    ImageSet m_final;
    vk::Sampler m_aoSampler;
};
