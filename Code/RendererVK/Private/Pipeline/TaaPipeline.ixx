export module RendererVK:TaaPipeline;

import Core;
import :VK;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :ComputePipeline;
import :DescriptorSet;
import :Layout;

// TAA resolve: one full-resolution compute pass. Ping-ponged images per frame slot; DLSS writes one image instead. Rules: PostProcess.md.
export class TaaPipeline final
{
public:
    TaaPipeline() = default;
    ~TaaPipeline();
    TaaPipeline(const TaaPipeline&) = delete;

    // viewCount > 1 (VR): a resolved image and history per eye. frameSlots: NUM_FRAMES_IN_FLIGHT for TAA, 1 for DLSS.
    void initialize(uint32 width, uint32 height, uint32 viewCount, uint32 frameSlots);
    void recreateImages(uint32 width, uint32 height, uint32 frameSlots);
    uint32 getFrameSlots() const { return m_frameSlots; }
    void reloadShaders();

    struct RecordParams
    {
        Buffer& ubo;
        vk::ImageView currentColorView;      // this frame's scene colour (SHADER_READ_ONLY); .a = 0 on ocean pixels
        vk::Sampler   currentColorSampler;
        vk::ImageView sceneDepthView;        // this frame's scene depth (SCENE_DEPTH_SAMPLED_LAYOUT)
        vk::ImageView prevSceneDepthView;    // last frame's scene depth (SCENE_DEPTH_SAMPLED_LAYOUT)
        vk::Sampler   sceneDepthSampler;
        vk::ImageView motionView;            // this frame's motion target (SHADER_READ_ONLY), read with the depth sampler
        // Fused motion blur: this pass writes its velocity and sub-tiles. Always bound.
        vk::ImageView mbVelocityView;
        vk::ImageView mbSubTileView;
        bool  mbEnabled = false;
    };
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const RecordParams& params);

    // Resolved colour for this frame/eye; sampled by the composite pass with getSampler() (linear).
    vk::ImageView getResolvedView(uint32 frameIdx, uint32 eye) const { return m_resolved.view[slot(frameIdx, eye)]; }
    vk::Sampler   getSampler() const { return m_sampler; }
    uint32 getWidth() const  { return m_width; }
    uint32 getHeight() const { return m_height; }

    // DLSS writes the resolved image instead of record(); the barriers around it are in the DLSS path.
    static constexpr vk::Format RESOLVED_FORMAT = vk::Format::eR16G16B16A16Sfloat;
    static constexpr vk::ImageUsageFlags RESOLVED_USAGE = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
    vk::Image getResolvedImage(uint32 frameIdx) const { return m_resolved.image[slot(frameIdx, 0)]; }
    void beginExternalWrite(vk::CommandBuffer cmd, uint32 frameIdx);
    static void endExternalWrite(vk::CommandBuffer cmd);

private:
    static constexpr uint32 MAX_VIEWS = 2;
    static constexpr uint32 SLOTS = RendererVKLayout::NUM_FRAMES_IN_FLIGHT * MAX_VIEWS;
    uint32 slot(uint32 frameIdx, uint32 eye) const { return (frameIdx % m_frameSlots) * MAX_VIEWS + eye; }

    struct ImageSet
    {
        oc::array<vk::Image, SLOTS> image{};
        oc::array<VmaAllocation, SLOTS> memory{};
        oc::array<vk::ImageView, SLOTS> view{};
        oc::array<bool, SLOTS> initialized{};
    };

    void buildLayout(ComputePipelineLayout& layout);
    void createImageSet(ImageSet& set);
    void destroyImageSet(ImageSet& set);
    void transitionToGeneral(vk::CommandBuffer cmd, ImageSet& set, uint32 slotIdx, bool forWrite);

    uint32 m_viewCount = 1;
    uint32 m_frameSlots = RendererVKLayout::NUM_FRAMES_IN_FLIGHT;
    ComputePipeline m_pipeline;
    oc::array<DescriptorSet, SLOTS> m_sets;

    uint32 m_width = 0;
    uint32 m_height = 0;
    ImageSet m_resolved;
    vk::Sampler m_sampler;
};
