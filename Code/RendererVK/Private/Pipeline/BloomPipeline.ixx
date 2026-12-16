export module RendererVK:BloomPipeline;

import Core;
import Core.glm;
import :VK;
import :Allocator;
import :CommandBuffer;
import :ComputePipeline;
import :DescriptorSet;
import :Layout;

// ---- Bloom (Post/Bloom), desktop only ----
// Level 0 is written by the eye-adaptation histogram pass: record() must run after it.
export class BloomPipeline final
{
public:
    static constexpr uint32 MAX_LEVELS = 7;

    BloomPipeline() = default;
    ~BloomPipeline();
    BloomPipeline(const BloomPipeline&) = delete;

    void initialize(uint32 width, uint32 height);
    void recreateImages(uint32 width, uint32 height);
    void reloadShaders();

    // Viewport in px. radius (0..1) weighs the levels: higher = the wide levels count more.
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, glm::ivec2 viewportSize, uint32 levels, float radius);
    // 1 / the sum of the level weights (the composite's scale).
    float getNormalize(uint32 levels, float radius) const;

    // Written by the histogram pass, sampled by the composite; GENERAL for life.
    vk::ImageView getLevel0View() const { return m_levelViews[0]; }
    vk::Sampler   getSampler() const { return m_sampler; }
    uint32 clampLevels(uint32 levels) const { return oc::clamp(levels, 1u, m_levelCount); }
    // Full-frame uv -> level 0's viewport region (u_bloomUv).
    glm::vec4 getUvTransform(glm::ivec2 viewportMin, glm::ivec2 viewportSize) const;

private:
    void buildLayouts(ComputePipelineLayout& down, ComputePipelineLayout& up);
    void destroyImages();
    glm::ivec2 levelSize(uint32 level) const;
    static float levelWeight(uint32 level, float radius);

    ComputePipeline m_downPipeline;
    ComputePipeline m_upPipeline;
    // [slot][level]: the downsample into level + 1, the upsample into level.
    oc::array<oc::array<DescriptorSet, MAX_LEVELS - 1>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_downSets;
    oc::array<oc::array<DescriptorSet, MAX_LEVELS - 1>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_upSets;

    uint32 m_width = 0;
    uint32 m_height = 0;
    uint32 m_levelCount = 0;
    vk::Image m_image;
    VmaAllocation m_memory = nullptr;
    oc::array<vk::ImageView, MAX_LEVELS> m_levelViews{};
    vk::Sampler m_sampler;
};
