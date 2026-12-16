module RendererVK;

import :VK;
import :Device;
import :Allocator;
import :CommandBuffer;

namespace
{
    bool createImage(vk::Device vkDevice, uint32 w, uint32 h, vk::Format format, vk::ImageUsageFlags usage,
        uint32 arrayLayers, vk::Image& outImage, VmaAllocation& outMemory, const char* name)
    {
        vk::ImageCreateInfo info{
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = { w, h, 1 },
            .mipLevels = 1,
            .arrayLayers = arrayLayers,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = usage,
            .sharingMode = vk::SharingMode::eExclusive,
            .initialLayout = vk::ImageLayout::eUndefined,
        };
        if (!Globals::gpuAllocator.createImage(info, outImage, outMemory, name)) { assert(false && "scenecolor image"); return false; }
        return true;
    }

    bool createView(vk::Device vkDevice, vk::Image image, vk::Format format, vk::ImageAspectFlags aspect,
        vk::ImageViewType viewType, uint32 baseLayer, uint32 layerCount, vk::ImageView& outView, const char* name)
    {
        vk::ImageViewCreateInfo info{
            .image = image,
            .viewType = viewType,
            .format = format,
            .subresourceRange = { .aspectMask = aspect, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = baseLayer, .layerCount = layerCount },
        };
        auto result = vkDevice.createImageView(info);
        if (result.result != vk::Result::eSuccess) { assert(false && "scenecolor view"); return false; }
        outView = result.value;
        Globals::device.setDebugName(outView, name);
        return true;
    }
}

SceneColor::SceneColor() {}
SceneColor::~SceneColor() { destroy(); }

void SceneColor::destroy()
{
    vk::Device vkDevice = Globals::device.getDevice();
    if (m_sampler)      vkDevice.destroySampler(m_sampler);
    if (m_depthSampler) vkDevice.destroySampler(m_depthSampler);
    for (vk::Framebuffer& fb : m_framebuffers) { if (fb) vkDevice.destroyFramebuffer(fb); fb = nullptr; }
    for (vk::Framebuffer& fb : m_opaqueFramebuffers) { if (fb) vkDevice.destroyFramebuffer(fb); fb = nullptr; }
    for (vk::Framebuffer& fb : m_voxelMarchFramebuffers) { if (fb) vkDevice.destroyFramebuffer(fb); fb = nullptr; }
    if (m_voxelMarchRenderPass) vkDevice.destroyRenderPass(m_voxelMarchRenderPass);
    m_voxelMarchRenderPass = nullptr;
    if (m_renderPass)   vkDevice.destroyRenderPass(m_renderPass);
    if (m_opaqueRenderPass) vkDevice.destroyRenderPass(m_opaqueRenderPass);
    for (vk::RenderPass& rp : m_stagePasses) { if (rp) vkDevice.destroyRenderPass(rp); rp = nullptr; }
    for (vk::ImageView& v : m_depthLayerViews) { if (v) vkDevice.destroyImageView(v); v = nullptr; }
    Globals::gpuAllocator.destroyImage(m_depthImage, m_depthMemory);
    // The shared targets (colour, motion, voxel hit) only by their owner: a borrower just forgets them.
    if (m_ownsTargets)
    {
        if (m_voxelHitView) vkDevice.destroyImageView(m_voxelHitView);
        Globals::gpuAllocator.destroyImage(m_voxelHitImage, m_voxelHitMemory);
        for (vk::ImageView& v : m_colorLayerViews) { if (v) vkDevice.destroyImageView(v); }
        for (vk::ImageView& v : m_motionLayerViews) { if (v) vkDevice.destroyImageView(v); }
        Globals::gpuAllocator.destroyImage(m_colorImage, m_colorMemory);
        Globals::gpuAllocator.destroyImage(m_motionImage, m_motionMemory);
    }
    m_voxelHitView = nullptr; m_voxelHitImage = nullptr; m_voxelHitMemory = nullptr;
    m_colorLayerViews = {};
    m_motionLayerViews = {};
    m_sampler = nullptr; m_depthSampler = nullptr; m_renderPass = nullptr; m_opaqueRenderPass = nullptr;
    m_colorImage = nullptr; m_depthImage = nullptr; m_motionImage = nullptr;
    m_colorMemory = nullptr; m_depthMemory = nullptr; m_motionMemory = nullptr;
}

bool SceneColor::initialize(vk::Format colorFormat, uint32 width, uint32 height, uint32 viewCount, const SceneColor* shareTargets)
{
    vk::Device vkDevice = Globals::device.getDevice();
    destroy();
    m_width = width;
    m_height = height;
    m_viewCount = viewCount;
    m_colorFormat = colorFormat;
    m_ownsTargets = shareTargets == nullptr;
    assert(!shareTargets || (shareTargets->m_width == width && shareTargets->m_height == height && shareTargets->m_viewCount == viewCount));

    // One layer per eye, each rendered by its own non-multiview pass. The depth is always this instance's own.
    if (!createImage(vkDevice, width, height, SCENE_DEPTH_FORMAT, DEPTH_USAGE, viewCount, m_depthImage, m_depthMemory, "SceneColor.depth")) return false;
    if (m_ownsTargets)
    {
        if (!createImage(vkDevice, width, height, colorFormat, COLOR_USAGE,
            viewCount, m_colorImage, m_colorMemory, "SceneColor.color")) return false;
        // The motion target: written by the depth-writing stages, sampled by TAA and the AO temporal pass.
        if (!createImage(vkDevice, width, height, SCENE_MOTION_FORMAT,
            vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled, viewCount, m_motionImage, m_motionMemory, "SceneColor.motion")) return false;
        // The voxel march's hit target (see SCENE_VOXEL_HIT_FORMAT).
        if (!createImage(vkDevice, width, height, SCENE_VOXEL_HIT_FORMAT, vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
            1, m_voxelHitImage, m_voxelHitMemory, "SceneColor.voxelHit")) return false;
        if (!createView(vkDevice, m_voxelHitImage, SCENE_VOXEL_HIT_FORMAT, vk::ImageAspectFlagBits::eColor, vk::ImageViewType::e2D, 0, 1, m_voxelHitView,
            "SceneColor.voxelHit")) return false;
    }
    else
    {
        // Borrowed (see initialize in the .ixx): the owner's images AND views - a view serves any number of framebuffers.
        m_colorImage = shareTargets->m_colorImage;
        m_colorLayerViews = shareTargets->m_colorLayerViews;
        m_motionImage = shareTargets->m_motionImage;
        m_motionLayerViews = shareTargets->m_motionLayerViews;
        m_voxelHitImage = shareTargets->m_voxelHitImage;
        m_voxelHitView = shareTargets->m_voxelHitView;
    }

    for (uint32 i = 0; i < viewCount; ++i)
    {
        if (m_ownsTargets && !createView(vkDevice, m_colorImage, colorFormat, vk::ImageAspectFlagBits::eColor, vk::ImageViewType::e2D, i, 1, m_colorLayerViews[i],
            oc::format("SceneColor.color[{}]", i).c_str())) return false;
        if (!createView(vkDevice, m_depthImage, SCENE_DEPTH_FORMAT, vk::ImageAspectFlagBits::eDepth, vk::ImageViewType::e2D, i, 1, m_depthLayerViews[i],
            oc::format("SceneColor.depth[{}]", i).c_str())) return false;
        if (m_ownsTargets && !createView(vkDevice, m_motionImage, SCENE_MOTION_FORMAT, vk::ImageAspectFlagBits::eColor, vk::ImageViewType::e2D, i, 1, m_motionLayerViews[i],
            oc::format("SceneColor.motion[{}]", i).c_str())) return false;
    }

    // ---- BASE render pass (never begun) ----
    oc::array<vk::AttachmentDescription2, 2> attachments{
        vk::AttachmentDescription2{ // 0: scene colour
            .format = colorFormat,
            .samples = vk::SampleCountFlagBits::e1,
            .loadOp = vk::AttachmentLoadOp::eClear,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .initialLayout = vk::ImageLayout::eUndefined,
            .finalLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        },
        vk::AttachmentDescription2{ // 1: depth
            .format = SCENE_DEPTH_FORMAT,
            .samples = vk::SampleCountFlagBits::e1,
            .loadOp = vk::AttachmentLoadOp::eClear,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .initialLayout = vk::ImageLayout::eUndefined,
            .finalLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal,
        },
    };
    vk::AttachmentReference2 colorRef{ .attachment = 0, .layout = vk::ImageLayout::eColorAttachmentOptimal, .aspectMask = vk::ImageAspectFlagBits::eColor };
    vk::AttachmentReference2 depthRef{ .attachment = 1, .layout = vk::ImageLayout::eDepthStencilAttachmentOptimal, .aspectMask = vk::ImageAspectFlagBits::eDepth };
    vk::SubpassDescription2 subpass{
        .pipelineBindPoint = vk::PipelineBindPoint::eGraphics,
        // Non-multiview: the DGC execution set needs viewMask 0.
        .colorAttachmentCount = 1,
        .pColorAttachments = &colorRef,
        .pDepthStencilAttachment = &depthRef,
    };
    // The external -> 0 dependencies MUST match RenderPass.cpp's (render-pass compatibility). The 0 -> EXTERNAL one is not part
    // of compatibility: it resolves the colour's SHADER_READ_ONLY transition for TAA.
    const vk::PipelineStageFlags depthStages = vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests;
    oc::array<vk::SubpassDependency2, 3> dependencies{
        vk::SubpassDependency2{
            .srcSubpass = vk::SubpassExternal,
            .dstSubpass = 0,
            .srcStageMask = depthStages,
            .dstStageMask = depthStages,
            .srcAccessMask = vk::AccessFlagBits::eDepthStencilAttachmentWrite,
            .dstAccessMask = vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
        },
        vk::SubpassDependency2{
            .srcSubpass = vk::SubpassExternal,
            .dstSubpass = 0,
            .srcStageMask = vk::PipelineStageFlagBits::eColorAttachmentOutput,
            .dstStageMask = vk::PipelineStageFlagBits::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlags(),
            .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
        },
        vk::SubpassDependency2{ // colour finalLayout transition -> TAA/eye-adapt compute sampled read
            .srcSubpass = 0,
            .dstSubpass = vk::SubpassExternal,
            .srcStageMask = vk::PipelineStageFlagBits::eColorAttachmentOutput,
            .dstStageMask = vk::PipelineStageFlagBits::eComputeShader,
            .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
            .dstAccessMask = vk::AccessFlagBits::eShaderRead,
        },
    };
    vk::RenderPassCreateInfo2 rpInfo{
        .attachmentCount = (uint32)attachments.size(),
        .pAttachments = attachments.data(),
        .subpassCount = 1,
        .pSubpasses = &subpass,
        .dependencyCount = (uint32)dependencies.size(),
        .pDependencies = dependencies.data(),
    };
    auto rpResult = vkDevice.createRenderPass2(rpInfo);
    if (rpResult.result != vk::Result::eSuccess) { assert(false && "scenecolor renderpass"); return false; }
    m_renderPass = rpResult.value;
    Globals::device.setDebugName(m_renderPass, "SceneColor.base");

    // ---- OPAQUE base pass (never begun): colour, depth and the motion target ----
    constexpr vk::ImageLayout colorAttLayout = vk::ImageLayout::eColorAttachmentOptimal;
    const auto motionDesc = [&](bool first)
    {
        return vk::AttachmentDescription2{
            .format = SCENE_MOTION_FORMAT,
            .samples = vk::SampleCountFlagBits::e1,
            .loadOp = first ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .initialLayout = first ? vk::ImageLayout::eUndefined : colorAttLayout,
            .finalLayout = colorAttLayout,
        };
    };
    const oc::array<vk::AttachmentReference2, 2> opaqueColorRefs{
        colorRef,
        vk::AttachmentReference2{ .attachment = 2, .layout = colorAttLayout, .aspectMask = vk::ImageAspectFlagBits::eColor },
    };
    const vk::SubpassDescription2 opaqueSubpass{
        .pipelineBindPoint = vk::PipelineBindPoint::eGraphics,
        .colorAttachmentCount = (uint32)opaqueColorRefs.size(),
        .pColorAttachments = opaqueColorRefs.data(),
        .pDepthStencilAttachment = &depthRef,
    };
    {
        const oc::array<vk::AttachmentDescription2, 3> opaqueAttachments{ attachments[0], attachments[1], motionDesc(true) };
        const vk::RenderPassCreateInfo2 info{
            .attachmentCount = (uint32)opaqueAttachments.size(),
            .pAttachments = opaqueAttachments.data(),
            .subpassCount = 1,
            .pSubpasses = &opaqueSubpass,
            .dependencyCount = (uint32)dependencies.size(),
            .pDependencies = dependencies.data(),
        };
        auto result = vkDevice.createRenderPass2(info);
        if (result.result != vk::Result::eSuccess) { assert(false && "scenecolor opaque renderpass"); return false; }
        m_opaqueRenderPass = result.value;
        Globals::device.setDebugName(m_opaqueRenderPass, "SceneColor.opaque");
    }

    for (uint32 i = 0; i < viewCount; ++i)
    {
        oc::array<vk::ImageView, 2> fbViews{ m_colorLayerViews[i], m_depthLayerViews[i] };
        vk::FramebufferCreateInfo fbInfo{
            .renderPass = m_renderPass,
            .attachmentCount = (uint32)fbViews.size(),
            .pAttachments = fbViews.data(),
            .width = width,
            .height = height,
            .layers = 1,
        };
        auto fbResult = vkDevice.createFramebuffer(fbInfo);
        if (fbResult.result != vk::Result::eSuccess) { assert(false && "scenecolor framebuffer"); return false; }
        m_framebuffers[i] = fbResult.value;
        Globals::device.setDebugName(m_framebuffers[i], oc::format("SceneColor[{}]", i).c_str());

        oc::array<vk::ImageView, 3> opaqueViews{ m_colorLayerViews[i], m_depthLayerViews[i], m_motionLayerViews[i] };
        fbInfo.renderPass = m_opaqueRenderPass;
        fbInfo.attachmentCount = (uint32)opaqueViews.size();
        fbInfo.pAttachments = opaqueViews.data();
        fbResult = vkDevice.createFramebuffer(fbInfo);
        if (fbResult.result != vk::Result::eSuccess) { assert(false && "scenecolor opaque framebuffer"); return false; }
        m_opaqueFramebuffers[i] = fbResult.value;
        Globals::device.setDebugName(m_opaqueFramebuffers[i], oc::format("SceneColor.opaque[{}]", i).c_str());
    }

    // ---- VOXEL MARCH PASS: the hit target, then the depth loaded and written ----
    {
        const oc::array<vk::AttachmentDescription2, 2> marchAttachments{
            vk::AttachmentDescription2{ // 0: the hit target
                .format = SCENE_VOXEL_HIT_FORMAT,
                .samples = vk::SampleCountFlagBits::e1,
                .loadOp = vk::AttachmentLoadOp::eClear,
                .storeOp = vk::AttachmentStoreOp::eStore,
                .initialLayout = vk::ImageLayout::eUndefined,
                .finalLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            },
            vk::AttachmentDescription2{ // 1: the scene depth
                .format = SCENE_DEPTH_FORMAT,
                .samples = vk::SampleCountFlagBits::e1,
                .loadOp = vk::AttachmentLoadOp::eLoad,
                .storeOp = vk::AttachmentStoreOp::eStore,
                .initialLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal,
                .finalLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal,
            },
        };
        const vk::SubpassDescription2 marchSubpass{
            .pipelineBindPoint = vk::PipelineBindPoint::eGraphics,
            .colorAttachmentCount = 1,
            .pColorAttachments = &colorRef,
            .pDepthStencilAttachment = &depthRef,
        };
        const oc::array<vk::SubpassDependency2, 3> marchDependencies{
            dependencies[0],
            vk::SubpassDependency2{ // the hit target's last reader: the previous use's voxel lighting
                .srcSubpass = vk::SubpassExternal,
                .dstSubpass = 0,
                .srcStageMask = vk::PipelineStageFlagBits::eFragmentShader | vk::PipelineStageFlagBits::eColorAttachmentOutput,
                .dstStageMask = vk::PipelineStageFlagBits::eColorAttachmentOutput,
                .srcAccessMask = vk::AccessFlagBits::eShaderRead,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
            },
            vk::SubpassDependency2{ // -> the voxel lighting's fetch
                .srcSubpass = 0,
                .dstSubpass = vk::SubpassExternal,
                .srcStageMask = vk::PipelineStageFlagBits::eColorAttachmentOutput,
                .dstStageMask = vk::PipelineStageFlagBits::eFragmentShader,
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eShaderRead,
            },
        };
        const vk::RenderPassCreateInfo2 info{
            .attachmentCount = (uint32)marchAttachments.size(),
            .pAttachments = marchAttachments.data(),
            .subpassCount = 1,
            .pSubpasses = &marchSubpass,
            .dependencyCount = (uint32)marchDependencies.size(),
            .pDependencies = marchDependencies.data(),
        };
        auto result = vkDevice.createRenderPass2(info);
        if (result.result != vk::Result::eSuccess) { assert(false && "scenecolor voxel march renderpass"); return false; }
        m_voxelMarchRenderPass = result.value;
        Globals::device.setDebugName(m_voxelMarchRenderPass, "SceneColor.voxelMarch");
        for (uint32 i = 0; i < viewCount; ++i)
        {
            const oc::array<vk::ImageView, 2> views{ m_voxelHitView, m_depthLayerViews[i] };
            const vk::FramebufferCreateInfo fbInfo{
                .renderPass = m_voxelMarchRenderPass,
                .attachmentCount = (uint32)views.size(),
                .pAttachments = views.data(),
                .width = width,
                .height = height,
                .layers = 1,
            };
            auto fbResult = vkDevice.createFramebuffer(fbInfo);
            if (fbResult.result != vk::Result::eSuccess) { assert(false && "scenecolor voxel march framebuffer"); return false; }
            m_voxelMarchFramebuffers[i] = fbResult.value;
            Globals::device.setDebugName(m_voxelMarchFramebuffers[i], oc::format("SceneColor.voxelMarch[{}]", i).c_str());
        }
    }

    // ---- STAGE variants (see getStageRenderPass) ----
    // Only load/store ops and layouts differ. The dependency array is carried verbatim (compatibility), so the
    // inter-instance hazards are Renderer barriers. A read-only depth may be sampled by its own pass: no writes to it there.
    {
        const auto makePass = [&](oc::span<const vk::AttachmentDescription2> atts,
            const vk::SubpassDescription2& sp, vk::RenderPass& out)
        {
            const vk::RenderPassCreateInfo2 info{
                .attachmentCount = (uint32)atts.size(),
                .pAttachments = atts.data(),
                .subpassCount = 1,
                .pSubpasses = &sp,
                .dependencyCount = (uint32)dependencies.size(),
                .pDependencies = dependencies.data(),
            };
            auto result = vkDevice.createRenderPass2(info);
            if (result.result != vk::Result::eSuccess) { assert(false && "scenecolor split renderpass"); return false; }
            out = result.value;
            return true;
        };
        const auto colorDesc = [&](vk::AttachmentLoadOp load, vk::ImageLayout initial, vk::ImageLayout final)
        {
            return vk::AttachmentDescription2{
                .format = colorFormat,
                .samples = vk::SampleCountFlagBits::e1,
                .loadOp = load,
                .storeOp = vk::AttachmentStoreOp::eStore,
                .initialLayout = initial,
                .finalLayout = final,
            };
        };
        const auto depthDesc = [&](vk::AttachmentLoadOp load, vk::AttachmentStoreOp store,
            vk::ImageLayout initial, vk::ImageLayout final)
        {
            return vk::AttachmentDescription2{
                .format = SCENE_DEPTH_FORMAT,
                .samples = vk::SampleCountFlagBits::e1,
                .loadOp = load,
                .storeOp = store,
                .initialLayout = initial,
                .finalLayout = final,
            };
        };
        constexpr vk::ImageLayout colorAtt = vk::ImageLayout::eColorAttachmentOptimal;
        constexpr vk::ImageLayout depthAtt = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        constexpr vk::ImageLayout depthRo = vk::ImageLayout::eDepthStencilReadOnlyOptimal;
        constexpr vk::ImageLayout colorRead = vk::ImageLayout::eShaderReadOnlyOptimal; // -> TAA
        const vk::AttachmentReference2 readOnlyDepthRef{ .attachment = 1, .layout = depthRo, .aspectMask = vk::ImageAspectFlagBits::eDepth };
        const vk::SubpassDescription2 readOnlySubpass{
            .pipelineBindPoint = vk::PipelineBindPoint::eGraphics,
            .colorAttachmentCount = 1,
            .pColorAttachments = &colorRef,
            .pDepthStencilAttachment = &readOnlyDepthRef,
        };
        for (uint32 i = 0; i < (uint32)m_stagePasses.size(); ++i)
        {
            const bool first = (i & 1) != 0, last = (i & 2) != 0, readOnly = (i & 4) != 0;
            const vk::AttachmentDescription2 color = colorDesc(first ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
                first ? vk::ImageLayout::eUndefined : colorAtt, last ? colorRead : colorAtt);
            // The depth is always STORED: it outlives the pass (TAA, and next frame's readers).
            const vk::AttachmentDescription2 depth = readOnly
                ? depthDesc(vk::AttachmentLoadOp::eLoad, vk::AttachmentStoreOp::eStore, depthRo, depthRo)
                : first ? depthDesc(vk::AttachmentLoadOp::eClear, vk::AttachmentStoreOp::eStore, vk::ImageLayout::eUndefined, depthAtt)
                        : depthDesc(vk::AttachmentLoadOp::eLoad, vk::AttachmentStoreOp::eStore, depthAtt, depthAtt);
            // A depth-writing variant is of the opaque family: + the motion target (cleared by the first).
            const oc::array<vk::AttachmentDescription2, 3> atts{ color, depth, motionDesc(first) };
            if (!makePass(oc::span<const vk::AttachmentDescription2>(atts.data(), readOnly ? 2 : 3),
                readOnly ? readOnlySubpass : opaqueSubpass, m_stagePasses[i])) return false;
            Globals::device.setDebugName(m_stagePasses[i], oc::format("SceneColor.stage{}{}{}",
                first ? " first" : "", last ? " last" : "", readOnly ? " depthRO" : "").c_str());
        }
    }

    vk::SamplerCreateInfo samplerInfo{
        .magFilter = vk::Filter::eLinear,
        .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eNearest,
        .addressModeU = vk::SamplerAddressMode::eClampToEdge,
        .addressModeV = vk::SamplerAddressMode::eClampToEdge,
        .addressModeW = vk::SamplerAddressMode::eClampToEdge,
        .anisotropyEnable = vk::False,
        .compareEnable = vk::False,
        .minLod = 0.0f,
        .maxLod = 0.0f,
        .borderColor = vk::BorderColor::eFloatOpaqueBlack,
        .unnormalizedCoordinates = vk::False,
    };
    auto samplerResult = vkDevice.createSampler(samplerInfo);
    if (samplerResult.result != vk::Result::eSuccess) { assert(false && "scenecolor sampler"); return false; }
    m_sampler = samplerResult.value;
    Globals::device.setDebugName(m_sampler, "SceneColor.sampler");

    samplerInfo.magFilter = vk::Filter::eNearest;
    samplerInfo.minFilter = vk::Filter::eNearest;
    auto depthSamplerResult = vkDevice.createSampler(samplerInfo);
    if (depthSamplerResult.result != vk::Result::eSuccess) { assert(false && "scenecolor depth sampler"); return false; }
    m_depthSampler = depthSamplerResult.value;
    Globals::device.setDebugName(m_depthSampler, "SceneColor.depthSampler");

    // One-time init to SHADER_READ_ONLY: a target sampled before its first draw needs a legal layout.
    // The depth is cleared to the far plane (reversed-Z 0) and parked in its sampled layout the same way.
    {
        CommandBuffer init;
        init.initialize(vk::CommandBufferLevel::ePrimary, "SceneColor.init");
        vk::CommandBuffer cmd = init.begin(true);
        const vk::ImageSubresourceRange depthRange{ vk::ImageAspectFlagBits::eDepth, 0, 1, 0, viewCount };
        vk::ImageMemoryBarrier2 depthToClear{
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .image = m_depthImage,
            .subresourceRange = depthRange,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &depthToClear });
        const vk::ClearDepthStencilValue farPlane{ 0.0f, 0 };
        cmd.clearDepthStencilImage(m_depthImage, vk::ImageLayout::eTransferDstOptimal, &farPlane, 1, &depthRange);
        vk::ImageMemoryBarrier2 depthToSampled{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = SCENE_DEPTH_SAMPLED_LAYOUT,
            .image = m_depthImage,
            .subresourceRange = depthRange,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &depthToSampled });
        vk::ImageMemoryBarrier2 bars[3]{
            {
                .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
                .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
                .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                .image = m_colorImage,
                .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, viewCount },
            },
        };
        bars[1] = bars[0];
        bars[1].image = m_motionImage;
        bars[2] = bars[0];
        bars[2].image = m_voxelHitImage; // one layer
        bars[2].subresourceRange.layerCount = 1;
        if (m_ownsTargets) // a borrower's targets are the owner's, already in their layout
            cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 3, .pImageMemoryBarriers = bars });
        init.end();
        init.submitGraphics();
        (void)Globals::device.graphicsQueueWaitIdle();
    }

    return true;
}
