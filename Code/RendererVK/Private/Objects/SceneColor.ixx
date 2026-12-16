export module RendererVK:SceneColor;

import Core;
import :VK;
import :Allocator;

// Offscreen colour + depth the lit scene renders into (TAA resolves it). THE DEPTH is the scene depth every screen-space reader
// samples: DEPTH_STENCIL_ATTACHMENT while the depth-writing stages run, SCENE_DEPTH_SAMPLED_LAYOUT otherwise. Rules: Frame.md.
export constexpr vk::ImageLayout SCENE_DEPTH_SAMPLED_LAYOUT = vk::ImageLayout::eDepthStencilReadOnlyOptimal;
export constexpr vk::Format SCENE_DEPTH_FORMAT = vk::Format::eD32Sfloat;
// Motion target: a second colour attachment of the depth-writing stages only (PostProcess.md, "Motion vectors").
export constexpr vk::Format SCENE_MOTION_FORMAT = vk::Format::eR16G16B16A16Sfloat;
// Voxel hit target: x = the hit word, y = the hit distance's bits. Written by the voxel march pass (TreeVoxels.md).
export constexpr vk::Format SCENE_VOXEL_HIT_FORMAT = vk::Format::eR32G32Uint;

export class SceneColor final
{
public:
    SceneColor();
    ~SceneColor();
    SceneColor(const SceneColor&) = delete;

    // TRANSFER_SRC: the VR copy. DLSS reads the same description.
    static constexpr vk::ImageUsageFlags COLOR_USAGE = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc;
    static constexpr vk::ImageUsageFlags DEPTH_USAGE = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;

    // viewCount > 1: an array with one single-layer framebuffer per eye. The pass stays non-multiview (the DGC set needs viewMask 0).
    // shareTargets: borrow another instance's colour, motion and voxel-hit targets. The stage passes' dependency arrays must
    // stay as they are (render pass compatibility).
    bool initialize(vk::Format colorFormat, uint32 width, uint32 height, uint32 viewCount, const SceneColor* shareTargets = nullptr);
    void destroy();

    // The BASE passes: what the scene pipelines and the cached secondaries are built against. Never begun.
    // getRenderPass = the layered stages (colour + depth); getOpaqueRenderPass = the depth-writing stages
    // (colour + motion + depth). The framebuffers follow the same split.
    vk::RenderPass  getRenderPass() const  { return m_renderPass; }
    vk::RenderPass  getOpaqueRenderPass() const { return m_opaqueRenderPass; }
    vk::Framebuffer getFramebuffer() const { return m_framebuffers[0]; }
    vk::Framebuffer getFramebuffer(uint32 eye) const { return m_framebuffers[eye]; }
    vk::Framebuffer getOpaqueFramebuffer(uint32 eye) const { return m_opaqueFramebuffers[eye]; }
    vk::Framebuffer getStageFramebuffer(uint32 eye, bool depthReadOnly) const { return depthReadOnly ? m_framebuffers[eye] : m_opaqueFramebuffers[eye]; }
    // One render-pass instance per stage (Frame.md, "The scene stages"). `first` clears the colour, `last` hands it to TAA.
    // `depthReadOnly` false = the depth-writing family (carries the motion target: getStageFramebuffer picks it).
    vk::RenderPass getStageRenderPass(bool first, bool last, bool depthReadOnly) const
    {
        return m_stagePasses[(first ? 1 : 0) | (last ? 2 : 0) | (depthReadOnly ? 4 : 0)];
    }
    vk::ImageView   getColorView() const   { return m_colorLayerViews[0]; } // 2D, layer 0 (sampling)
    vk::ImageView   getColorLayerView(uint32 layer) const { return m_colorLayerViews[layer]; }
    vk::Image       getColorImage() const  { return m_colorImage; }
    vk::ImageView   getDepthView() const   { return m_depthLayerViews[0]; }
    vk::ImageView   getDepthView(uint32 eye) const { return m_depthLayerViews[eye]; }
    vk::Image       getDepthImage() const  { return m_depthImage; }
    vk::ImageView   getMotionView(uint32 eye) const { return m_motionLayerViews[eye]; }
    vk::Image       getMotionImage() const { return m_motionImage; }
    vk::RenderPass  getVoxelMarchRenderPass() const { return m_voxelMarchRenderPass; }
    vk::Framebuffer getVoxelMarchFramebuffer(uint32 eye) const { return m_voxelMarchFramebuffers[eye]; }
    vk::ImageView   getVoxelHitView() const { return m_voxelHitView; }
    uint32          getViewCount() const   { return m_viewCount; }
    vk::Sampler     getSampler() const     { return m_sampler; } // linear, clamp
    vk::Sampler     getDepthSampler() const { return m_depthSampler; } // nearest, clamp (point sampling for reconstruction)
    uint32 getWidth() const  { return m_width; }
    uint32 getHeight() const { return m_height; }

private:
    uint32 m_width = 0;
    uint32 m_height = 0;
    uint32 m_viewCount = 1;
    vk::Format m_colorFormat = vk::Format::eUndefined;
    bool m_ownsTargets = true; // false: the colour, motion and voxel-hit targets are another instance's

    vk::Image m_colorImage;
    VmaAllocation m_colorMemory = nullptr;
    oc::array<vk::ImageView, 2> m_colorLayerViews{}; // per-eye 2D colour views; [0] also samples

    vk::Image m_depthImage;
    VmaAllocation m_depthMemory = nullptr;
    oc::array<vk::ImageView, 2> m_depthLayerViews{}; // per-eye 2D depth views (layer i)

    vk::Image m_motionImage;
    VmaAllocation m_motionMemory = nullptr;
    oc::array<vk::ImageView, 2> m_motionLayerViews{}; // per-eye 2D motion views (layer i)

    vk::Image m_voxelHitImage;
    VmaAllocation m_voxelHitMemory = nullptr;
    vk::ImageView m_voxelHitView;
    vk::RenderPass m_voxelMarchRenderPass;
    oc::array<vk::Framebuffer, 2> m_voxelMarchFramebuffers{}; // the hit target + this eye's depth layer

    vk::RenderPass m_renderPass;
    vk::RenderPass m_opaqueRenderPass;
    oc::array<vk::Framebuffer, 2> m_framebuffers{}; // one single-layer framebuffer per eye
    oc::array<vk::Framebuffer, 2> m_opaqueFramebuffers{}; // + the motion target, for the depth-writing stages
    oc::array<vk::RenderPass, 8> m_stagePasses{};   // see getStageRenderPass
    vk::Sampler m_sampler;
    vk::Sampler m_depthSampler;
};
