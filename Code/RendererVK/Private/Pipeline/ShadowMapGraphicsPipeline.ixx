export module RendererVK:ShadowMapGraphicsPipeline;

import Core;

import :VK;
import :Buffer;
import :Layout;
import :GraphicsPipeline;
import :IndirectCommandsLayout;
import :DescriptorSet;
import :Sampler;
import :ShadowMap;

class CommandBuffer;

// Depth-only shadow pipeline. All cascades render in one multiview pass (gl_ViewIndex picks the cascade matrix).
// Multiview forbids an Indirect Execution Set, so DGC binds the single pipeline directly.
export class ShadowMapGraphicsPipeline final
{
public:
    ShadowMapGraphicsPipeline();
    ~ShadowMapGraphicsPipeline();
    ShadowMapGraphicsPipeline(const ShadowMapGraphicsPipeline&) = delete;

    struct RecordParams
    {
        DescriptorSet& descriptorSet;
        Buffer& ubo;                   // 0 - main UBO (holds cascadeViewProj[]; cascade chosen by gl_ViewIndex)
        // The main cull's buffers, as the shadow cull wrote them this frame (it runs before the main cull).
        Buffer& meshInstanceBuffer;    // 1 - OutShadowMeshInstance per draw slot (gl_InstanceIndex; carries the alpha-mask tex idx)
        Buffer& vertexBuffer;
        Buffer& indexBuffer;
        Buffer& indirectCommandBuffer; // the IndirectDrawSequence list (the opaque one)
        Buffer& drawCountBuffer;       // the cull's compacted counts: [0] the DGC list (sequenceCountAddress), [1] the voxel casters
        Buffer& preprocessBuffer;      // the DGC scratch: the static mesh pass's opaque one, borrowed (sized for both)
        Buffer& voxelCommandBuffer;    // the trees' VOXEL casters (plain indexed indirect draws: they write FragDepth)
        // Far ring's tree billboards (TreeVoxelFarPipeline::getShadowDraw). Null: none.
        Buffer* farInstances = nullptr;
        Buffer* farCommands = nullptr;
        uint32 farMaxDraws = 0;
    };

    void initialize(ShadowMap& shadowMap, uint32 maxUniqueMeshes, uint32 maxTextures);
    void reloadShaders(uint32 maxTextures);
    void record(CommandBuffer& commandBuffer, RecordParams& params);
    // Rewrites one slot of the texture array (binding 7) with a streamed texture's current view.
    void updateTextureDescriptor(vk::DescriptorSet descriptorSet, uint32 slotIdx, vk::ImageView view);
    // Asks the DGC preprocess requirement again for a grown unique-mesh capacity.
    void resizeMeshCapacity(uint32 maxUniqueMeshes);
    // What the scratch it borrows must hold (StaticMeshGraphicsPipeline::reserveOpaquePreprocess). Grow-only.
    vk::DeviceSize getPreprocessRequirement() const { return m_preprocessSize; }

    vk::DescriptorSetLayout getDescriptorSetLayout() const { return m_graphicsPipeline.getDescriptorSetLayout(); }

private:

    void buildPipelineLayout(GraphicsPipelineLayout& layout, uint32 maxTextures);
    // Tree casters that write their depth (shadow billboards, voxel casters): tree_shadow_depth.vs/.fs.
    void buildDepthCasterLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& caster);
    // Far trees' shadow billboards: tree_shadow_far.vs with the main FS.
    void buildFarLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& far);
    void buildIndirectState(uint32 maxUniqueMeshes);
    void queryPreprocessSize(uint32 maxUniqueMeshes);

    GraphicsPipeline m_graphicsPipeline;
    GraphicsPipeline m_depthCasterPipeline;
    bool m_depthCasterBuilt = false;
    GraphicsPipeline m_farPipeline;
    bool m_farBuilt = false;
    IndirectCommandsLayout m_indirectCommandsLayout;
    Sampler m_sampler; // for the diffuse texture array used by the alpha-mask discard
    vk::RenderPass m_renderPass;

    vk::DeviceSize m_preprocessSize = 0;
    uint32 m_maxUniqueMeshes = 0;
};
