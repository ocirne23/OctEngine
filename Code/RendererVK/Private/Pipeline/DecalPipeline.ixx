export module RendererVK:DecalPipeline;

import Core;
import Core.glm;

import :VK;
import :Buffer;
import :CommandBuffer;
import :GraphicsPipeline;
import :DescriptorSet;
import :Sampler;
import :Layout;
import :GIProbePipeline;

// ---- Projected box decals (Renderer::addDecal) ----
// Front faces culled, no depth test: the camera may be inside the volume. The fragment shader clips to the box.
export class DecalPipeline final
{
public:
    DecalPipeline() = default;
    ~DecalPipeline() = default;
    DecalPipeline(const DecalPipeline&) = delete;

    void initialize(vk::RenderPass sceneRenderPass, uint32 maxTextures, uint32 numTextureDescriptors, uint32 viewCount);
    void reloadShaders(vk::RenderPass sceneRenderPass);
    // "Decals/Enabled" - a per-frame stage flag the Renderer reads to gate recording the decal pass.
    bool isEnabled() const;

    // The current frame slot's mapped decal array; Renderer::addDecal writes claimed slots directly.
    oc::span<RendererVKLayout::DecalInfo> getMapped(uint32 frameIdx) { return m_mappedDecals[frameIdx]; }
    // Publishes this frame's decal count (call from present(), after the slot's fence wait).
    void upload(uint32 frameIdx, uint32 decalCount);

    struct DrawParams
    {
        Buffer& ubo;
        Buffer& giGridDataBuffer;
        GiVolumeDescriptors giVolume; // empty = the volume is off (the shader reads the probe buffer)
        vk::ImageView sceneDepthView;
        // SCENE_DEPTH_SAMPLED_LAYOUT: the scene depth is this stage's read-only attachment AND this sampled image.
        vk::ImageLayout sceneDepthLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
        vk::Sampler   sceneDepthSampler;
        vk::ImageView cloudShadowView;  // the cloud Beer shadow map (GENERAL; LIT decals)
        vk::Sampler   cloudShadowSampler;
    };
    // Inside the scene-colour render pass, viewport and scissor set. eye selects the per-eye set.
    void recordDraw(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const DrawParams& params);

    void updateTextureDescriptor(uint32 frameIdx, uint32 slotIdx, vk::ImageView view);
    void resizeTextureDescriptors(uint32 numTextureDescriptors);

private:
    void buildLayout(GraphicsPipelineLayout& layout, uint32 maxTextures);

    GraphicsPipeline m_pipeline;
    Sampler m_textureSampler;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_decalBuffers;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_indirectBuffers;
    oc::array<oc::span<RendererVKLayout::DecalInfo>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedDecals;
    oc::array<oc::span<uint32>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedIndirect; // vk::DrawIndirectCommand as 4 uints
    static constexpr uint32 MAX_VIEWS = 2;
    static uint32 drawSlot(uint32 frameIdx, uint32 eye) { return frameIdx * MAX_VIEWS + eye; }
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT * MAX_VIEWS> m_sets;
    uint32 m_viewCount = 1;
};
