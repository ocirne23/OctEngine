export module RendererVK:BeamCardPipeline;

import Core;
import Core.glm;

import :VK;
import :Buffer;
import :CommandBuffer;
import :GraphicsPipeline;
import :DescriptorSet;
import :Layout;

// ---- Beam cards (Renderer::addBeamCard) ----
// One descriptor set per slot and eye (the depth and the clouds are per eye).
export class BeamCardPipeline final
{
public:
    static constexpr uint32 MAX_CARDS = 256;

    void initialize(vk::RenderPass renderPass, uint32 viewCount);
    void reloadShaders(vk::RenderPass renderPass);

    // Call after the slot's fence wait (from present()).
    void upload(uint32 frameIdx, oc::span<const RendererVKLayout::LightInfo> beams);
    uint32 count(uint32 frameIdx) const { return m_counts[frameIdx]; }

    struct RecordParams
    {
        Buffer& ubo;
        vk::ImageView sceneDepthView;
        vk::ImageLayout sceneDepthLayout;
        vk::Sampler sceneDepthSampler;
        vk::ImageView cloudColorView;
        vk::ImageView cloudDepthView;
        vk::Sampler cloudSampler;
    };
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const RecordParams& params);

private:
    // Matches beam_card.vs.glsl (4 vec4).
    struct Card
    {
        glm::vec4 footRadius; // xyz = the beam's start, w = the core radius
        glm::vec4 axisLength; // xyz = the unit axis, w = the length
        glm::vec4 colorRange; // rgb = the colour x intensity, w = the halo's range
        glm::vec4 fade;       // x = the tip fade (m)
    };
    void buildLayout(GraphicsPipelineLayout& layout);
    uint32 slot(uint32 frameIdx, uint32 eye) const { return frameIdx * m_viewCount + eye; }

    GraphicsPipeline m_pipeline;
    uint32 m_viewCount = 1;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_cardBuffers;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_indirectBuffers;
    oc::array<oc::span<Card>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedCards;
    oc::array<oc::span<uint32>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedIndirect; // vk::DrawIndirectCommand as 4 uints
    oc::array<uint32, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_counts{};
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT * 2> m_sets; // [slot][eye]
};
