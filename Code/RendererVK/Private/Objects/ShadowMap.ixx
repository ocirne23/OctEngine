export module RendererVK:ShadowMap;

import Core;
import :VK;
import :Allocator;
import :Layout;

// Cascaded shadow map: a depth array (one layer per cascade), a multiview depth pass, and comparison and raw depth samplers.
export class ShadowMap final
{
public:
    ShadowMap();
    ~ShadowMap();
    ShadowMap(const ShadowMap&) = delete;

    bool initialize(const char* debugName, uint32 resolution = RendererVKLayout::SHADOW_MAP_RESOLUTION, uint32 numCascades = RendererVKLayout::NUM_SHADOW_CASCADES);

    vk::RenderPass getRenderPass() const { return m_renderPass; }
    vk::Framebuffer getFramebuffer() const { return m_framebuffer; } // single layered framebuffer (multiview)
    vk::ImageView getSampleView() const  { return m_sampleView; }
    vk::Sampler getSampler() const       { return m_sampler; }      // comparison sampler (hardware PCF)
    vk::Sampler getDepthSampler() const  { return m_depthSampler; } // non-comparison (raw depth for PCSS blocker search)
    vk::Image getImage() const           { return m_image; }
    uint32 getResolution() const         { return m_resolution; }
    uint32 getNumCascades() const        { return m_numCascades; }

private:

    void destroy();

    uint32 m_resolution = 0;
    uint32 m_numCascades = 0;
    vk::Image m_image;
    VmaAllocation m_imageMemory = nullptr;
    vk::ImageView m_sampleView; // e2DArray over all cascades; the render target and the sampled view
    vk::Framebuffer m_framebuffer;
    vk::RenderPass m_renderPass;
    vk::Sampler m_sampler;     // comparison sampler for hardware PCF
    vk::Sampler m_depthSampler; // non-comparison sampler for raw-depth blocker search
};
