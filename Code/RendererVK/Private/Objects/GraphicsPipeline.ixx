export module RendererVK:GraphicsPipeline;

import Core;
import :VK;
import :Layout;
import :Shader;

class RenderPass;

export struct VertexLayoutInfo
{
    oc::vector<vk::VertexInputBindingDescription> bindingDescriptions;
    oc::vector<vk::VertexInputAttributeDescription> attributeDescriptions;
};

export struct ShaderSource
{
    oc::string text;
    oc::string debugFilePath;
    oc::vector<ShaderDefine> defines;
    oc::string pushDeclaration; // served as "push.generated.glsl" (PushBlock::declaration)
};

export struct PipelineVariant
{
    // Per-variant shader overrides (empty = the layout default). Tess overrides only where the layout has tessellation.
    ShaderSource vertexShader;
    ShaderSource fragmentShader;
    ShaderSource tessEvalShader;
    // Per-variant state. Transparent variants blend and skip depth writes; opaque ones (the default) do not blend.
    bool blendEnable = false;
    // DUAL-SOURCE composite (out = src0 + dst * src1): index 0 is the added colour, index 1 the dst multiplier.
    bool dualSourceBlend = false;
    // With dualSourceBlend the alpha composites too (out.a = src0.a + dst.a * src1.a): for the surface that owns TAA's flag.
    bool dualSourceAlpha = false;
    bool depthWrite = true;
    // Gizmo/overlay variants disable the depth test; the rest keep the layout's depthTestEnable.
    bool depthTest = true;
    // GREATER_OR_EQUAL (reversed-Z) for a variant drawn ON an existing surface: its VS must give bit-identical depth (`invariant gl_Position`).
    bool depthGreaterOrEqual = false;
    // With GraphicsPipelineLayout::motionTarget: writes the motion target (fragment location 1). Off = masked.
    bool writeMotion = false;
    // Wireframe variants set eLine.
    vk::PolygonMode polygonMode = vk::PolygonMode::eFill;
    // Per-variant culling: eFront or eNone for inverted or double-sided variants.
    vk::CullModeFlags cullMode = vk::CullModeFlagBits::eBack;
};

export struct GraphicsPipelineLayout
{
    ShaderSource vertexShader;
    ShaderSource fragmentShader;
    // Optional TESSELLATION for every variant (bit-identical positions): patch-list topology, LOWER_LEFT domain origin.
    ShaderSource tessControlShader;
    ShaderSource tessEvalShader;
    uint32 patchControlPoints = 3;
    // INDIRECT_BINDABLE (DGC execution sets). Off for a pipeline drawn only by plain commands.
    bool indirectBindable = true;
    // VRS as dynamic state (vkCmdSetFragmentShadingRateKHR before each draw) when the device supports it.
    bool dynamicShadingRate = false;
    VertexLayoutInfo vertexLayoutInfo;
    oc::vector<vk::DescriptorSetLayoutBinding> descriptorSetLayoutBindings;
    // Optional, parallel to descriptorSetLayoutBindings: makes the set layout UPDATE_AFTER_BIND-capable.
    oc::vector<vk::DescriptorBindingFlags> descriptorBindingFlags;
    oc::vector<vk::PushConstantRange> pushConstantRanges;

    // Depth-only passes (shadow maps): no fragment shader, no colour attachments. depthBias is slope-scaled.
    bool depthOnly = false;
    bool depthBiasEnable = false;
    float depthBiasConstantFactor = 0.0f;
    float depthBiasSlopeFactor = 0.0f;
    vk::CullModeFlags cullMode = vk::CullModeFlagBits::eBack;

    // Variant-0 polygon mode; the wireframe toggle sets eLine.
    vk::PolygonMode polygonMode = vk::PolygonMode::eFill;

    // Primitive topology for every variant (debug line passes set eLineList).
    vk::PrimitiveTopology topology = vk::PrimitiveTopology::eTriangleList;

    // Variant-0 blend/depth state for fullscreen overlays (the fog apply: src.rgb + dst.rgb * src.a, depth ignored).
    bool blendEnable = false;
    vk::BlendFactor srcColorBlendFactor = vk::BlendFactor::eSrcAlpha;
    vk::BlendFactor dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
    // eMin/eMax ignore the factors (the force-shell interval pass MIN-blends its ray interval).
    vk::BlendOp colorBlendOp = vk::BlendOp::eAdd;
    // false = RGB only, every variant: the scene alpha is TAA's flag (taa.cs.glsl), so layers over the scene must leave it alone.
    bool colorWriteAlpha = true;
    // Built against SceneColor::getOpaqueRenderPass, whose subpass has the motion target as attachment 1: every variant has a second blend state.
    bool motionTarget = false;
    bool writeMotion = false;
    bool depthTestEnable = true;
    bool depthWriteEnable = true;
    // The main view is REVERSED-Z (closer = greater). Shadow maps keep standard-Z and override this with eLess.
    vk::CompareOp depthCompareOp = vk::CompareOp::eGreater;

    // Extra variants for DGC execution set selection. Variant 0 always uses the layout defaults.
    oc::vector<PipelineVariant> additionalVariants;
};

export class GraphicsPipeline final
{
public:
    GraphicsPipeline();
    ~GraphicsPipeline();
    GraphicsPipeline(const GraphicsPipeline&) = delete;

    bool initialize(const RenderPass& renderPass, GraphicsPipelineLayout& layout);
    bool reloadShaders(const RenderPass& renderPass, GraphicsPipelineLayout& layout);
    // Overloads for passes that own a raw vk::RenderPass (e.g. the depth-only shadow pass).
    bool initialize(vk::RenderPass renderPass, GraphicsPipelineLayout& layout);
    bool reloadShaders(vk::RenderPass renderPass, GraphicsPipelineLayout& layout);

    vk::Pipeline getPipeline() const { return m_pipelines[0]; }
    vk::Pipeline getPipelineVariant(uint32 variantIdx) const { return m_pipelines[variantIdx]; }
    uint32 getPipelineVariantCount() const { return (uint32)m_pipelines.size(); }
    vk::PipelineLayout getPipelineLayout() const { return m_pipelineLayout; }
    vk::DescriptorSetLayout getDescriptorSetLayout() const { return m_descriptorSetLayout; }

private:

    bool createPipelines(vk::RenderPass renderPass, GraphicsPipelineLayout& layout, oc::vector<vk::Pipeline>& outPipelines, oc::vector<ShaderStamp>& outStamps,
        bool assertOnFailure);
    bool isCurrent(vk::RenderPass renderPass, const GraphicsPipelineLayout& layout) const;

    oc::vector<vk::Pipeline> m_pipelines;
    // What m_pipelines were built from: a stamp per compiled stage (in compile order) and the fixed-function state.
    oc::vector<ShaderStamp> m_stamps;
    uint64 m_stateHash = 0;
    vk::PipelineCache m_pipelineCache;
    vk::PipelineLayout m_pipelineLayout;
    vk::DescriptorSetLayout m_descriptorSetLayout;
};