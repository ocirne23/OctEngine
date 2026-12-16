export module RendererVK:IndirectCommandsLayout;

import Core;
import :VK;

export class IndirectCommandsLayout final
{
public:
    IndirectCommandsLayout();
    ~IndirectCommandsLayout();
    IndirectCommandsLayout(const IndirectCommandsLayout&) = delete;

    // shaderStages must cover every stage the set swaps or the draw touches. useExecutionSet false (required in a multiview pass)
    // omits the EXECUTION_SET token.
    bool initialize(const char* debugName, vk::PipelineLayout pipelineLayout, vk::ShaderStageFlags shaderStages, bool useExecutionSet = true);
    void destroy();

    vk::IndirectCommandsLayoutEXT getHandle() const { return m_layout; }
    uint32 getIndirectStride() const { return m_indirectStride; }

private:

    vk::IndirectCommandsLayoutEXT m_layout;
    uint32 m_indirectStride = 0;
};
