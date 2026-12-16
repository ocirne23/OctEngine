module RendererVK;

import Core.glm;
import Core.Log;
import Core.Window;
import :VK;
import :Device;
import :Surface;
import :CommandBuffer;
import :Streamline;

SwapChain::SwapChain() {}
SwapChain::~SwapChain()
{
    destroy();
}

void SwapChain::destroy()
{
    if (m_swapChain)
    {
        vk::Device vkDevice = Globals::device.getDevice();
        for (SyncObjects& syncObjects : m_syncObjects)
        {
            vkDevice.destroySemaphore(syncObjects.presentComplete);
            vkDevice.destroySemaphore(syncObjects.renderComplete);
            vkDevice.destroyFence(syncObjects.inFlight);
        }
        Streamline::destroySwapchain(vkDevice, m_swapChain);
        m_swapChain = VK_NULL_HANDLE;
        m_currentFrame = 0;
        m_currentImageIdx = 0;
    }
}

bool SwapChain::initialize(const Surface& surface, uint32 swapChainSize, bool vsync)
{
    vk::Device vkDevice = Globals::device.getDevice();
    if (m_swapChain)
    {
        destroy();
    }
    vk::PhysicalDevice vkPhysicalDevice = Globals::device.getPhysicalDevice();
    vk::SurfaceKHR vkSurface = surface.getSurface();

    auto surfaceCapResult = vkPhysicalDevice.getSurfaceCapabilitiesKHR(vkSurface);
    if (surfaceCapResult.result != vk::Result::eSuccess)
    {
        assert(false && "Failed to get surface capabilities");
        return false;
    }
    vk::SurfaceCapabilitiesKHR capabilities = surfaceCapResult.value;
    // currentExtent 0xFFFFFFFF (Wayland): use the window's size, within the limits.
    if (capabilities.currentExtent.width == UINT32_MAX && surface.getWindow())
    {
        glm::ivec2 size(0);
        surface.getWindow()->getWindowSize(size);
        capabilities.currentExtent = vk::Extent2D{
            glm::clamp(uint32(oc::max(size.x, 1)), capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
            glm::clamp(uint32(oc::max(size.y, 1)), capabilities.minImageExtent.height, capabilities.maxImageExtent.height) };
    }
    auto presentModesResult = vkPhysicalDevice.getSurfacePresentModesKHR(vkSurface);
    if (presentModesResult.result != vk::Result::eSuccess)
    {
        assert(false && "Failed to get surface present modes");
        return false;
    }
    oc::vector<vk::PresentModeKHR> presentModes = oc::fromStd(presentModesResult.value);
    auto surfaceFormatsResult = vkPhysicalDevice.getSurfaceFormatsKHR(vkSurface);
    if (surfaceFormatsResult.result != vk::Result::eSuccess)
    {
        assert(false && "Failed to get surface formats");
        return false;
    }
    oc::vector<vk::SurfaceFormatKHR> surfaceFormats = oc::fromStd(surfaceFormatsResult.value);

    vk::SurfaceFormatKHR surfaceFormat = surfaceFormats[0];
    for (const auto& availableFormat : surfaceFormats)
    {
        if (availableFormat.format == vk::Format::eB8G8R8A8Unorm)
        {
            surfaceFormat = availableFormat;
            break;
        }
    }
    vk::CompositeAlphaFlagBitsKHR compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;

    // Immediate is optional: mailbox next, then FIFO (always present).
    vk::PresentModeKHR presentMode = vsync ? vk::PresentModeKHR::eFifo : vk::PresentModeKHR::eImmediate;
    if (oc::find(presentModes.begin(), presentModes.end(), presentMode) == presentModes.end())
        presentMode = oc::find(presentModes.begin(), presentModes.end(), vk::PresentModeKHR::eMailbox) != presentModes.end()
            ? vk::PresentModeKHR::eMailbox : vk::PresentModeKHR::eFifo;

    const uint32 imageCount = oc::max(capabilities.minImageCount, oc::min(swapChainSize, capabilities.maxImageCount));
    m_syncObjects.resize(imageCount);
    m_syncObjects.shrink_to_fit();

    for (uint32 i = 0; i < imageCount; i++)
    {
        auto createSemaphore1 = vkDevice.createSemaphore(vk::SemaphoreCreateInfo{});
        if (createSemaphore1.result != vk::Result::eSuccess)
        {
            assert(false && "Failed to create semaphore");
            return false;
        }
        m_syncObjects[i].presentComplete = createSemaphore1.value;

        auto createSemaphore2 = vkDevice.createSemaphore(vk::SemaphoreCreateInfo{});
        if (createSemaphore2.result != vk::Result::eSuccess)
        {
            assert(false && "Failed to create semaphore");
            return false;
        }
        m_syncObjects[i].renderComplete = createSemaphore2.value;

        auto inFlightCreateFenceResult = vkDevice.createFence(vk::FenceCreateInfo{ .flags = vk::FenceCreateFlagBits::eSignaled });
        if (inFlightCreateFenceResult.result != vk::Result::eSuccess)
        {
            assert(false && "Failed to create fence");
            return false;
        }
        m_syncObjects[i].inFlight = inFlightCreateFenceResult.value;

        Globals::device.setDebugName(m_syncObjects[i].presentComplete, oc::format("SwapChain.presentComplete[{}]", i).c_str());
        Globals::device.setDebugName(m_syncObjects[i].renderComplete, oc::format("SwapChain.renderComplete[{}]", i).c_str());
        Globals::device.setDebugName(m_syncObjects[i].inFlight, oc::format("SwapChain.inFlight[{}]", i).c_str());
    }
    
    vk::SwapchainCreateInfoKHR createInfo{
        .surface = vkSurface,
        .minImageCount = imageCount,
        .imageFormat = surfaceFormat.format,
        .imageColorSpace = surfaceFormat.colorSpace,
        .imageExtent = capabilities.currentExtent,
        .imageArrayLayers = 1,
        // eTransferSrc: the VR path blits the composite into the eye swapchains.
        .imageUsage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
        .imageSharingMode = vk::SharingMode::eExclusive,
        .preTransform = capabilities.currentTransform,
        .compositeAlpha = compositeAlpha,
        .presentMode = presentMode,
        .clipped = vk::True,
    };

    m_layout.numImages = imageCount;
    m_layout.surfaceFormat = surfaceFormat;
    m_layout.extent = capabilities.currentExtent;
    m_layout.presentMode = createInfo.presentMode;

    // Streamline proxies the swapchain calls while it is loaded.
    if (Streamline::createSwapchain(vkDevice, createInfo, m_swapChain) != vk::Result::eSuccess)
    {
        assert(false && "Failed to create swap chain");
        return false;
    }
    Globals::device.setDebugName(m_swapChain, "SwapChain");

    if (Streamline::getSwapchainImages(vkDevice, m_swapChain, m_images) != vk::Result::eSuccess)
    {
        assert(false && "Failed to get swapchain images");
        return false;
    }
    for (uint32 i = 0; i < (uint32)m_images.size(); i++)
        Globals::device.setDebugName(m_images[i], oc::format("Swapchain[{}]", i).c_str());

    return true;
}

bool SwapChain::acquireNextImage()
{
    vk::Device vkDevice = Globals::device.getDevice();
    SyncObjects& syncObjects = m_syncObjects[m_currentFrame];

    vk::Result result = vkDevice.waitForFences(1, &syncObjects.inFlight, vk::True, UINT64_MAX);
    if (result != vk::Result::eSuccess)
        assert(false && "Failed to wait for fence");

    constexpr std::chrono::nanoseconds timeout = std::chrono::seconds(10);
    uint32 imageIndex = 0;
    const vk::Result acquireResult = Streamline::acquireNextImage(vkDevice, m_swapChain, timeout.count(), syncObjects.presentComplete, imageIndex);
    switch (acquireResult)
    {
    case vk::Result::eSuccess:
        break;
    case vk::Result::eSuboptimalKHR:
        // The image IS acquired and the semaphore WILL signal: render and present it, or both leak.
        break;
    case vk::Result::eErrorOutOfDateKHR:
        return false; // nothing acquired: the fence stays SIGNALED (reset below only on success)
    default:
        assert(false && "Failed to acquire next image");
        return false;
    }
    // Reset only once the frame WILL submit: a reset before a failed acquire hangs the next wait.
    result = vkDevice.resetFences(1, &syncObjects.inFlight);
    if (result != vk::Result::eSuccess)
        assert(false && "Failed to reset fence");
    m_currentImageIdx = imageIndex;
    return true;
}

SwapChain::EFenceWait SwapChain::waitForFrame(uint32 frameIdx, uint64 timeoutNs)
{
    const vk::Result result = Globals::device.getDevice().waitForFences(
        1, &m_syncObjects[frameIdx].inFlight, vk::True, timeoutNs);
    if (result == vk::Result::eSuccess)
        return EFenceWait::Signaled;
    if (result == vk::Result::eTimeout)
        return EFenceWait::Timeout;
    // DEVICE LOST: every later Vulkan call fails. GFSDK_Aftermath_Lib next to the exe writes a dump.
    Log::error(oc::format("SwapChain: waiting for the frame fence failed (VkResult {}{})", (int)result,
        result == vk::Result::eErrorDeviceLost ? ", device lost" : ""));
    assert(false && "Failed to wait for fence");
    return EFenceWait::Error;
}

void SwapChain::submitCommandBuffer(CommandBuffer& commandBuffer)
{
    SyncObjects& syncObjects = m_syncObjects[m_currentFrame];
    vk::PipelineStageFlags2 waitStage = { vk::PipelineStageFlagBits2::eColorAttachmentOutput };
    commandBuffer.setWaitStage(waitStage);
    commandBuffer.addWaitSemaphore(syncObjects.presentComplete, vk::PipelineStageFlagBits::eColorAttachmentOutput);
    commandBuffer.addSignalSemaphore(m_syncObjects[m_currentImageIdx].renderComplete);
    commandBuffer.submitGraphics(syncObjects.inFlight);
}

bool SwapChain::present()
{
    vk::PresentInfoKHR presentInfo{
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &m_syncObjects[m_currentImageIdx].renderComplete,
        .swapchainCount = 1,
        .pSwapchains = &m_swapChain,
        .pImageIndices = &m_currentImageIdx,
    };

    vk::Result result;
    {
        // Queue calls need external synchronization.
        std::lock_guard<std::mutex> lock(Globals::device.getGraphicsQueueMutex());
        result = Streamline::queuePresent(Globals::device.getGraphicsQueue(), presentInfo);
    }
    switch (result)
    {
    case vk::Result::eSuccess:
        break;
    case vk::Result::eSuboptimalKHR:
        return false;
    case vk::Result::eErrorOutOfDateKHR:
        return false;
    default:
        assert(false && "Failed to present image");
        return false;
    }
    m_currentFrame = (m_currentFrame + 1) % m_layout.numImages;
    return true;
}