export module RendererVK:Device;

import Core;
import :VK;
#ifndef _MSC_VER
import :Instance; // Linux: the InitSeg.h order as an import
#endif

export class Device final
{
public:
    Device();
    ~Device();
    Device(const Device&) = delete;

    bool initialize();
    void destroy();

    uint32 findMemoryType(uint32 typeBits, vk::MemoryPropertyFlags requirementsMask) const;

    vk::PhysicalDevice getPhysicalDevice() const { return m_physicalDevice; }
    vk::Device getDevice() const { return m_device; }
    vk::CommandPool getCommandPool() const { return m_commandPool; }
    vk::DescriptorPool getDescriptorPool() const { return m_descriptorPool; }
    uint32 getGraphicsQueueIndex() const { return m_graphicsQueueIndex; }
    vk::Queue getGraphicsQueue() const { return m_graphicsQueue; }
    // EVERY queue call takes this mutex (CommandBuffer::submitGraphics, SwapChain::present, graphicsQueueWaitIdle).
    // Never call the queue raw. Known hole: OpenXR submits at xrEndFrame on main, so the VR path stays synchronous.
    std::mutex& getGraphicsQueueMutex() { return m_graphicsQueueMutex; }
    // No queue = the device was never created (headless teardown).
    vk::Result graphicsQueueWaitIdle() { std::lock_guard<std::mutex> lock(m_graphicsQueueMutex); return m_graphicsQueue ? m_graphicsQueue.waitIdle() : vk::Result::eSuccess; }
    bool supportsExtensions(oc::vector<const char*> extensions);
    bool supportsCalibratedTimestamps() const { return m_supportsCalibratedTimestamps; }
    // VK_KHR_fragment_shading_rate (pipeline rates; the voxel march's VRS).
    bool supportsFragmentShadingRate() const { return m_supportsFragmentShadingRate; }
    vk::DeviceSize getNonCoherentAtomSize() const { return m_nonCoherentAtomSize; }
    const vk::PhysicalDeviceDeviceGeneratedCommandsPropertiesEXT& getDeviceGeneratedCommandsProperties() const { return m_deviceGeneratedCommandsProperties; }

    // VK_EXT_debug_utils: names and labels for Nsight / RenderDoc. Name an object where it is created (external sync).
    template<typename T>
    void setDebugName(T handle, const char* name) const
    {
        if (m_pfnSetDebugName && handle && name)
            setDebugName(T::objectType, reinterpret_cast<uint64>(static_cast<typename T::CType>(handle)), name);
    }
    void setDebugName(vk::ObjectType type, uint64 handle, const char* name) const;
    void beginDebugLabel(vk::CommandBuffer cmd, const char* name) const;
    void endDebugLabel(vk::CommandBuffer cmd) const;

    // VK_KHR_pipeline_executable_properties: driver statistics for "Renderer/Log pipeline stats" (see RegisterCounts.md).
    bool capturePipelineStatistics() const;
    // defines: the variant's shader defines (Shader::defineList). Variants of one file share the name.
    void logPipelineStatistics(vk::Pipeline pipeline, const char* name, const oc::string& defines);

private:

    vk::PhysicalDevice m_physicalDevice;
    vk::Device m_device;
    vk::CommandPool m_commandPool;
    vk::DescriptorPool m_descriptorPool;
    uint32 m_graphicsQueueIndex;
    vk::Queue m_graphicsQueue;
    std::mutex m_graphicsQueueMutex;
    vk::DeviceSize m_nonCoherentAtomSize;
    bool m_supportsCalibratedTimestamps = false;
    bool m_supportsFragmentShadingRate = false;
    vk::PhysicalDeviceDeviceGeneratedCommandsPropertiesEXT m_deviceGeneratedCommandsProperties;
    // Members set once in initialize (main thread), before any job runs.
    PFN_vkSetDebugUtilsObjectNameEXT m_pfnSetDebugName = nullptr;
    PFN_vkCmdBeginDebugUtilsLabelEXT m_pfnBeginDebugLabel = nullptr;
    PFN_vkCmdEndDebugUtilsLabelEXT m_pfnEndDebugLabel = nullptr;
    PFN_vkGetPipelineExecutablePropertiesKHR m_pfnGetPipelineExecutableProperties = nullptr;
    PFN_vkGetPipelineExecutableStatisticsKHR m_pfnGetPipelineExecutableStatistics = nullptr;    std::mutex m_pipelineStatsMutex;
    oc::string m_pipelineStatsText;

    oc::vector<vk::Format> m_supported2DOptimalFormats;
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_VK_DEVICE)
    Device device;
}