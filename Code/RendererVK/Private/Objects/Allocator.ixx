module;

#pragma warning(push)
#pragma warning(disable: 5202)
// Must be declared in the global module fragment, or they are module-owned types that do not match vk_mem_alloc.h.
struct VmaAllocator_T;
struct VmaAllocation_T;
#pragma warning(pop)

export module RendererVK:Allocator;

import Core;
import :VK;
import :RenderParams;
#ifndef _MSC_VER
import :Device; // Linux: the InitSeg.h order as an import
#endif

// Opaque VMA handles; vk_mem_alloc.h stays out of this interface. The definitions live in Vma.cpp.
export using VmaAllocator = VmaAllocator_T*;
export using VmaAllocation = VmaAllocation_T*;

// How the CPU touches a host-visible buffer's mapping. Device-local buffers ignore this.
export enum class BufferHostAccess
{
    // The CPU may read the mapping (cached host memory). The safe default.
    eRandom,
    // The CPU only writes the mapping; VMA may place it write-combined or ReBAR. Never read it: WC reads are slow.
    eSequentialWrite,
};

// GpuAllocator::forEachAllocation's visit; info.name is valid only inside the call.
export using GpuAllocationVisit = void (*)(void* ctx, const GpuAllocationInfo& info);

// Wraps the VulkanMemoryAllocator: the one place GPU buffer and image memory is allocated.
// Named GpuAllocator because Core exports a global class called Allocator.
export class GpuAllocator final
{
public:
    GpuAllocator();
    ~GpuAllocator();
    GpuAllocator(const GpuAllocator&) = delete;

    bool initialize();
    void destroy();

    // debugName names the allocation for leak reports. Returns false on failure.
    bool createImage(const vk::ImageCreateInfo& info, vk::Image& outImage, VmaAllocation& outAllocation,
        const char* debugName = nullptr);
    void destroyImage(vk::Image image, VmaAllocation allocation);

    // Host-visible buffers are persistently mapped into outMappedData (nullptr when device-local).
    bool createBuffer(const vk::BufferCreateInfo& info, vk::MemoryPropertyFlags properties,
        vk::Buffer& outBuffer, VmaAllocation& outAllocation, void*& outMappedData,
        BufferHostAccess hostAccess = BufferHostAccess::eRandom, const char* debugName = nullptr);
    void destroyBuffer(vk::Buffer buffer, VmaAllocation allocation);

    // Flushes a host-visible allocation; vk::WholeSize flushes to the end.
    void flushAllocation(VmaAllocation allocation, vk::DeviceSize offset, vk::DeviceSize size);

    struct MemoryUsage
    {
        uint64 usedBytes;     // sum of live allocations (the bytes our resources actually occupy)
        uint64 reservedBytes; // memory VMA has reserved in blocks (>= usedBytes, includes free space)
        uint64 budgetBytes;   // how many bytes the process may use across device-local heaps
        uint64 deviceLocalUsageBytes; // driver-reported (VK_EXT_memory_budget): includes swapchain and driver memory
    };
    MemoryUsage getMemoryUsage() const;

    // Size of a single live allocation (0 for null).
    uint64 getAllocationSize(VmaAllocation allocation) const;

    // Visits under the registry lock: keep the visit short and never call this allocator in it.
    void forEachAllocation(GpuAllocationVisit visit, void* ctx) const;

    // The Vulkan name of a GpuAllocationInfo value ("R8G8B8A8Srgb", "Sampled | TransferDst"), into out.
    static void enumName(GpuEnum kind, uint64 value, char* out, size_t outSize);

private:
    void registerAllocation(VmaAllocation allocation, const GpuAllocationInfo& desc);
    void unregisterAllocation(VmaAllocation allocation);

    struct LiveAllocation
    {
        VmaAllocation allocation;
        GpuAllocationInfo desc;
    };

    VmaAllocator m_allocator = nullptr;
    // Every live allocation; each one's pUserData holds its index here (swap-remove on destroy).
    oc::vector<LiveAllocation> m_live;
    mutable std::mutex m_liveMutex;
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_VK_DEVICE)
    GpuAllocator gpuAllocator;
}
