export module RendererVK:VrEyeTargets;

import Core;
import :VK;
import :Allocator;
import :DescriptorSet;

// VR only: the two per-eye LDR composite targets (tonemap output, copied into the OpenXR eye swapchains). One pair for the
// renderer, re-created with the swapchain (create() runs again; a no-op outside VR). The shared depth is never read.
export class VrEyeTargets final
{
public:
    // Allocates the descriptor sets once, at renderer init.
    void initialize(vk::DescriptorSetLayout compositeLayout);
    // Re-creates both eyes' targets and the shared depth for `extent`. Safe on every swapchain change.
    void create(vk::RenderPass swapchainRenderPass, vk::Extent2D extent, vk::Format colorFormat);
    void destroy();

    vk::Image getColorImage(uint32 eye) const { return m_colorImage[eye]; }
    vk::Framebuffer getFramebuffer(uint32 eye) const { return m_framebuffer[eye]; }
    DescriptorSet& getCompositeSet(uint32 eye) { return m_compositeSet[eye]; }

private:
    oc::array<vk::Image, 2> m_colorImage{};
    oc::array<VmaAllocation, 2> m_colorMem{};
    oc::array<vk::ImageView, 2> m_colorView{};
    oc::array<vk::Framebuffer, 2> m_framebuffer{};
    oc::array<DescriptorSet, 2> m_compositeSet;
    vk::Image m_depthImage;
    VmaAllocation m_depthMem = nullptr;
    vk::ImageView m_depthView;
};
