export module RendererVK:DebugLinePipeline;

import Core;
import Core.glm;
import Threading;

import :VK;
import :Buffer;
import :CommandBuffer;
import :GraphicsPipeline;
import :DescriptorSet;
import :Layout;

// ---- World-space debug lines (Renderer::addDebugLine) ----
// Depth-tested, no depth writes. GPU buffers are created on first use.
export class DebugLinePipeline final
{
public:
    struct LineVertex
    {
        glm::vec3 pos;
        uint32 color; // packed RGBA8, R in the low byte (GLSL unpackUnorm4x8)
    };

    void initialize(vk::RenderPass renderPass);
    void reloadShaders(vk::RenderPass renderPass);

    // Copies every worker's staged vertices into the slot's mapped buffer and clears them. Call after the slot's fence wait
    // (from present()). Returns true when the GPU buffers were just created (the caller re-records).
    bool upload(uint32 frameIdx, PerWorker<oc::vector<LineVertex>>& workerVerts);

    bool hasBuffers() const { return m_buffersReady; }
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo);

private:
    void buildLayout(GraphicsPipelineLayout& layout);

    GraphicsPipeline m_pipeline;
    vk::RenderPass m_renderPass;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_vertexBuffers;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_indirectBuffers;
    oc::array<oc::span<LineVertex>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedVerts;
    oc::array<oc::span<uint32>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedIndirect; // vk::DrawIndirectCommand as 4 uints
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_sets;
    bool m_buffersReady = false;
    bool m_overflowWarned = false;
};
