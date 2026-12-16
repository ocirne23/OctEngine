export module RendererVK:CompositePipeline;

import Core;
import Core.glm;

import :VK;
import :Buffer;
import :CommandBuffer;
import :GraphicsPipeline;
import :DescriptorSet;
import :RenderPass;

// ---- Composite: HDR -> display into the swapchain ----
// Exposure and the tonemapper run here; everything upstream is linear. Draws before ImGui in the swapchain pass.
export class CompositePipeline final
{
public:
    void initialize(const RenderPass& renderPass);
    void reloadShaders(const RenderPass& renderPass);

    struct RecordParams
    {
        DescriptorSet& descriptorSet;
        vk::ImageView resolvedView; // scene colour to tonemap (TAA-resolved, or a SceneColor eye layer in VR)
        vk::ImageLayout resolvedLayout = vk::ImageLayout::eGeneral; // GENERAL for TAA, SHADER_READ_ONLY for SceneColor
        vk::Sampler   sampler;
        vk::Buffer    exposureBuffer; // eye-adaptation { avgLum, exposure } (storage)
        // Bloom level 0 + sampler (always bound) and full-frame uv -> level 0's viewport region. Exposure and the bloom mix ride the UBO.
        vk::ImageView bloomView;
        vk::Sampler   bloomSampler;
        glm::vec4 bloomUv = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
        // Motion blur gather inputs (always bound; u_post_mbSamples 0 = off).
        vk::ImageView mbVelocityView;
        vk::ImageView mbNeighborMaxView;
        vk::ImageView mbDepthView;
        vk::Sampler   mbSampler;
        vk::Buffer ubo;
    };
    void record(CommandBuffer& commandBuffer, const RecordParams& params);

    vk::DescriptorSetLayout getDescriptorSetLayout() const { return m_graphicsPipeline.getDescriptorSetLayout(); }

private:
    void buildPipelineLayout(GraphicsPipelineLayout& layout);

    // Push constants; must match the PostPC block in composite.fs.glsl.
    struct CompositePC
    {
        glm::vec4 bloomUv;
    };
    static_assert(sizeof(CompositePC) == 16);

    GraphicsPipeline m_graphicsPipeline;
};
