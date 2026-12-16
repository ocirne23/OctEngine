export module RendererVK:StagingManager;

import RendererVK.fwd;
import Core;
import :VK;
import :Buffer;
import :CommandBuffer;
#ifndef _MSC_VER
import :Device;    // Linux: InitSeg.h's order as imports
import :Allocator;
#endif

class SwapChain;

// THREAD-SAFE: upload*() may be called from jobs. Lock order: staging mutex -> queue mutex. update() fence-waits
// under the mutex, so keep bulk uploads off latency-critical threads. See GpuUploads.md.
export class StagingManager final
{
public:

    StagingManager();
    ~StagingManager();
    StagingManager(const StagingManager&) = delete;

    bool initialize();

    vk::Semaphore upload(vk::Buffer dstBuffer, vk::DeviceSize dataSize, const void* data, vk::DeviceSize dstOffset = 0);
    // For a buffer that frames in flight read (not per-frame): the batch opens with a barrier against earlier queue work.
    vk::Semaphore uploadShared(vk::Buffer dstBuffer, vk::DeviceSize dataSize, const void* data, vk::DeviceSize dstOffset = 0);
    vk::Semaphore uploadImage(vk::Image dstImage, uint32 imageWidth, uint32 imageHeight, vk::DeviceSize dataSize, const void* data, uint32 mipLevel, vk::DeviceSize dstOffset = 0);

    // A copy into an image that is sampled before and after (a map rewritten in place). Mip 0 only.
    struct ImageRegion
    {
        vk::Image image;
        uint32 baseLayer = 0;
        uint32 layerCount = 1;
        vk::Offset3D offset{};
        vk::Extent3D extent{};
        bool keepContents = false;
        vk::PipelineStageFlags2 readStages; // every stage that samples the image
    };
    // write() fills the claimed bytes (texels tightly packed, layer-major) outside the staging mutex.
    template<typename WriteFn>
    vk::Semaphore uploadImageRegion(const ImageRegion& region, vk::DeviceSize dataSize, WriteFn&& write)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        const vk::DeviceSize offset = claimNoLock(dataSize, IMAGE_COPY_OFFSET_ALIGNMENT);
        m_imageRegionCopies.push_back(ImageRegionCopy{ region, offset });
        const int buffer = beginWriteAndUnlock(lock);
        write(m_mappedStagingBuffers[buffer].subspan((size_t)offset, (size_t)dataSize));
        return endWrite(buffer);
    }
    vk::Semaphore uploadImageAndGenerateMipMaps(vk::Image image, uint32 imageWidth, uint32 imageHeight, uint32 numMipLevels, vk::DeviceSize dataSize, const void* data, vk::DeviceSize dstOffset = 0);
    // GPU image-to-image mip copies for texture streaming (src: a retired streamed image, see TextureStreamer).
    vk::Semaphore copyImageMips(vk::Image srcImage, vk::Image dstImage, uint32 dstBaseMip, oc::vector<vk::ImageCopy>&& regions);
    vk::Semaphore update();
    // Submits queued copies now, so their destination buffers can be destroyed (capacity growth).
    void flushPending();

private:

    vk::Semaphore updateNoLock(); // the body of update(); callers hold m_mutex
    vk::DeviceSize claimNoLock(vk::DeviceSize dataSize, vk::DeviceSize alignment); // the ring range to copy into
    vk::Semaphore copyAndUnlock(std::unique_lock<std::mutex>& lock, vk::DeviceSize offset, vk::DeviceSize dataSize, const void* data);
    // Writers copy outside the mutex; updateNoLock waits for the buffer's writer count to reach 0 before it submits.
    int beginWriteAndUnlock(std::unique_lock<std::mutex>& lock);
    vk::Semaphore endWrite(int buffer);
    void recordImageRegionCopies(vk::CommandBuffer cmd); // updateNoLock: m_imageRegionCopies

    // vkCmdCopyBufferToImage needs a texel-block multiple; 16 covers every format, BC included.
    static constexpr vk::DeviceSize IMAGE_COPY_OFFSET_ALIGNMENT = 16;

    SwapChain* m_swapChain = nullptr;

    static constexpr int NUM_STAGING_BUFFERS = 2;
    Buffer m_stagingBuffers[NUM_STAGING_BUFFERS];
    oc::span<uint8> m_mappedStagingBuffers[NUM_STAGING_BUFFERS];
    vk::Fence m_fences[NUM_STAGING_BUFFERS];
    vk::Semaphore m_semaphores[NUM_STAGING_BUFFERS];
    CommandBuffer m_commandBuffers[NUM_STAGING_BUFFERS];

    vk::Semaphore m_nextUpdateSemaphore = VK_NULL_HANDLE;

    int m_currentBuffer = 0;
    vk::DeviceSize m_currentBufferOffset = 0;
    oc::vector<oc::pair<vk::Buffer, vk::BufferCopy>> m_bufferCopyRegions;
    oc::vector<oc::pair<vk::Image, vk::BufferImageCopy>> m_imageCopyRegions;
    struct UploadAndMip
    {
        vk::Image image;
        vk::BufferImageCopy bufferCopy;
        uint32 width, height, numMips;
    };
    oc::vector<UploadAndMip> m_imageCopyAndMipList;
    struct ImageMipCopy
    {
        vk::Image srcImage;
        vk::Image dstImage;
        uint32 dstBaseMip;
        oc::vector<vk::ImageCopy> regions; // contiguous dst mips starting at dstBaseMip
    };
    oc::vector<ImageMipCopy> m_imageMipCopyList;
    struct ImageRegionCopy
    {
        ImageRegion region;
        vk::DeviceSize bufferOffset;
    };
    oc::vector<ImageRegionCopy> m_imageRegionCopies;
    oc::span<uint8> m_mappedMemory;

    std::mutex m_mutex;
    oc::atomic<uint32> m_numWriters[NUM_STAGING_BUFFERS]{}; // copies in flight outside m_mutex, per buffer
    bool m_sharedWrite = false; // the current batch holds an uploadShared copy (under m_mutex)
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_VK_DATA)
    StagingManager stagingManager;
}