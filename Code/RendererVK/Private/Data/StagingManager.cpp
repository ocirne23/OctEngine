module RendererVK;

import :StagingManager;

import Core;
import :VK;
import :Device;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :SwapChain;

static constexpr size_t STAGING_BUFFER_SIZE = 100 * 1024 * 1024;

static vk::DeviceSize alignUp(vk::DeviceSize value, vk::DeviceSize alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

StagingManager::StagingManager()
{
}

StagingManager::~StagingManager()
{
    vk::Device vkDevice = Globals::device.getDevice();
    if (!vkDevice)
        return; // never initialized (headless): the Vulkan loader aborts on a null device
    for (int i = 0; i < NUM_STAGING_BUFFERS; i++)
    {
        vkDevice.destroyFence(m_fences[i]);
        vkDevice.destroySemaphore(m_semaphores[i]);
    }
}

bool StagingManager::initialize()
{
    vk::Device vkDevice = Globals::device.getDevice();
    for (int i = 0; i < NUM_STAGING_BUFFERS; i++)
    {
        if (!m_stagingBuffers[i].initialize(STAGING_BUFFER_SIZE, vk::BufferUsageFlagBits2::eTransferSrc, vk::MemoryPropertyFlagBits::eHostVisible, false, "Staging", BufferHostAccess::eSequentialWrite))
            return false;

        m_commandBuffers[i].initialize(vk::CommandBufferLevel::ePrimary, "CB.staging");
        auto createFenceResult = vkDevice.createFence(vk::FenceCreateInfo{ .flags = vk::FenceCreateFlagBits::eSignaled });
        if (createFenceResult.result != vk::Result::eSuccess)
        {
            assert(false && "Failed to create fence");
            return false;
        }
        m_fences[i] = createFenceResult.value;

        auto createSemaphoreResult = vkDevice.createSemaphore(vk::SemaphoreCreateInfo{});
        if (createSemaphoreResult.result != vk::Result::eSuccess)
        {
            assert(false && "Failed to create semaphore");
            return false;
        }
        m_semaphores[i] = createSemaphoreResult.value;
        Globals::device.setDebugName(m_fences[i], "Staging");
        Globals::device.setDebugName(m_semaphores[i], "Staging");
        m_mappedStagingBuffers[i] = m_stagingBuffers[i].mapMemory();
    }
    m_mappedMemory = m_mappedStagingBuffers[m_currentBuffer];

    return true;
}

vk::DeviceSize StagingManager::claimNoLock(vk::DeviceSize dataSize, vk::DeviceSize alignment)
{
    assert(dataSize <= m_mappedMemory.size());
    m_currentBufferOffset = alignUp(m_currentBufferOffset, alignment);
    if (m_currentBufferOffset + dataSize > m_mappedMemory.size())
        m_nextUpdateSemaphore = updateNoLock();

    assert(m_currentBufferOffset + dataSize <= m_mappedMemory.size());
    const vk::DeviceSize offset = m_currentBufferOffset;
    m_currentBufferOffset += dataSize;
    return offset;
}

vk::Semaphore StagingManager::copyAndUnlock(std::unique_lock<std::mutex>& lock, vk::DeviceSize offset, vk::DeviceSize dataSize, const void* data)
{
    const int buffer = beginWriteAndUnlock(lock);
    memcpy(m_mappedStagingBuffers[buffer].data() + offset, data, dataSize);
    return endWrite(buffer);
}

int StagingManager::beginWriteAndUnlock(std::unique_lock<std::mutex>& lock)
{
    const int buffer = m_currentBuffer;
    m_numWriters[buffer].fetch_add(1, oc::memory_order_relaxed);
    lock.unlock();
    return buffer;
}

vk::Semaphore StagingManager::endWrite(int buffer)
{
    if (m_numWriters[buffer].fetch_sub(1, oc::memory_order_release) == 1)
        m_numWriters[buffer].notify_all();
    return m_semaphores[buffer];
}

void StagingManager::recordImageRegionCopies(vk::CommandBuffer cmd)
{
    for (const ImageRegionCopy& copy : m_imageRegionCopies)
    {
        const ImageRegion& r = copy.region;
        const vk::ImageSubresourceRange range{ vk::ImageAspectFlagBits::eColor, 0, 1, r.baseLayer, r.layerCount };
        // Waits for earlier samples (WAR) and earlier copies into this image (WAW).
        const vk::ImageMemoryBarrier2 toDst{
            .srcStageMask = r.readStages | vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = r.keepContents ? vk::ImageLayout::eShaderReadOnlyOptimal : vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .image = r.image,
            .subresourceRange = range,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toDst });
        const vk::BufferImageCopy2 region{
            .bufferOffset = copy.bufferOffset,
            .imageSubresource = { vk::ImageAspectFlagBits::eColor, 0, r.baseLayer, r.layerCount },
            .imageOffset = r.offset,
            .imageExtent = r.extent,
        };
        cmd.copyBufferToImage2(vk::CopyBufferToImageInfo2{
            .srcBuffer = m_stagingBuffers[m_currentBuffer].getBuffer(),
            .dstImage = r.image,
            .dstImageLayout = vk::ImageLayout::eTransferDstOptimal,
            .regionCount = 1,
            .pRegions = &region,
        });
        const vk::ImageMemoryBarrier2 toSampled{
            .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = r.readStages,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = r.image,
            .subresourceRange = range,
        };
        cmd.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toSampled });
    }
}

vk::Semaphore StagingManager::upload(vk::Buffer dstBuffer, vk::DeviceSize dataSize, const void* data, vk::DeviceSize dstOffset)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    const vk::DeviceSize offset = claimNoLock(dataSize, 1);
    m_bufferCopyRegions.emplace_back(oc::pair<vk::Buffer, vk::BufferCopy>{ dstBuffer, vk::BufferCopy{ .srcOffset = offset, .dstOffset = dstOffset, .size = dataSize } });
    return copyAndUnlock(lock, offset, dataSize, data);
}

vk::Semaphore StagingManager::uploadShared(vk::Buffer dstBuffer, vk::DeviceSize dataSize, const void* data, vk::DeviceSize dstOffset)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    const vk::DeviceSize offset = claimNoLock(dataSize, 1); // the claim may submit the previous batch, so set the flag after it
    m_sharedWrite = true;
    m_bufferCopyRegions.emplace_back(oc::pair<vk::Buffer, vk::BufferCopy>{ dstBuffer, vk::BufferCopy{ .srcOffset = offset, .dstOffset = dstOffset, .size = dataSize } });
    return copyAndUnlock(lock, offset, dataSize, data);
}

vk::Semaphore StagingManager::uploadImage(vk::Image dstImage, uint32 imageWidth, uint32 imageHeight, vk::DeviceSize dataSize, const void* data, uint32 mipLevel, vk::DeviceSize dstOffset)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    const vk::DeviceSize offset = claimNoLock(dataSize, IMAGE_COPY_OFFSET_ALIGNMENT);

    vk::BufferImageCopy bufferImageCopy{
        .bufferOffset = offset,
        .imageSubresource = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .mipLevel = mipLevel,
            .baseArrayLayer = 0,
            .layerCount = 1
        },
        .imageExtent = { imageWidth, imageHeight, 1 }
    };
    m_imageCopyRegions.emplace_back(oc::pair<vk::Image, vk::BufferImageCopy>{ dstImage, bufferImageCopy });
    return copyAndUnlock(lock, offset, dataSize, data);
}

vk::Semaphore StagingManager::uploadImageAndGenerateMipMaps(vk::Image image, uint32 imageWidth, uint32 imageHeight, uint32 numMipLevels, vk::DeviceSize dataSize, const void* data, vk::DeviceSize dstOffset)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    const vk::DeviceSize offset = claimNoLock(dataSize, IMAGE_COPY_OFFSET_ALIGNMENT);

    vk::BufferImageCopy bufferImageCopy{
        .bufferOffset = offset,
        .imageSubresource = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = 1
        },
        .imageExtent = { imageWidth, imageHeight, 1 }
    };
    m_imageCopyAndMipList.emplace_back(image, bufferImageCopy, imageWidth, imageHeight, numMipLevels);
    return copyAndUnlock(lock, offset, dataSize, data);
}

vk::Semaphore StagingManager::copyImageMips(vk::Image srcImage, vk::Image dstImage, uint32 dstBaseMip, oc::vector<vk::ImageCopy>&& regions)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    assert(!regions.empty());
    m_imageMipCopyList.push_back(ImageMipCopy{ srcImage, dstImage, dstBaseMip, oc::move(regions) });
    return m_semaphores[m_currentBuffer];
}

vk::Semaphore StagingManager::update()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return updateNoLock();
}

void StagingManager::flushPending()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_nextUpdateSemaphore = updateNoLock();
}

vk::Semaphore StagingManager::updateNoLock()
{
    if (m_bufferCopyRegions.empty() && m_imageCopyRegions.empty() && m_imageCopyAndMipList.empty() && m_imageMipCopyList.empty()
        && m_imageRegionCopies.empty())
    {
        vk::Semaphore semaphore = m_nextUpdateSemaphore;
        m_nextUpdateSemaphore = VK_NULL_HANDLE;
		return semaphore;
    }
    vk::Device vkDevice = Globals::device.getDevice();

    vk::Result result = vkDevice.waitForFences(1, &m_fences[m_currentBuffer], vk::True, UINT64_MAX);
    if (result != vk::Result::eSuccess)
        assert(false && "Failed to wait for fence");
    result = vkDevice.resetFences(1, &m_fences[m_currentBuffer]);
    if (result != vk::Result::eSuccess)
        assert(false && "Failed to reset fence");

    // Waits for every writer of this buffer (copyAndUnlock) before the flush and submit.
    oc::atomic<uint32>& writers = m_numWriters[m_currentBuffer];
    for (uint32 n = writers.load(oc::memory_order_acquire); n != 0; n = writers.load(oc::memory_order_acquire))
        writers.wait(n, oc::memory_order_acquire);

    m_stagingBuffers[m_currentBuffer].flushMappedMemory(m_currentBufferOffset);
    CommandBuffer& commandBuffer = m_commandBuffers[m_currentBuffer];
    if (m_nextUpdateSemaphore)
		commandBuffer.addWaitSemaphore(m_nextUpdateSemaphore, vk::PipelineStageFlagBits::eTransfer);
    commandBuffer.addSignalSemaphore(m_semaphores[m_currentBuffer]);
    vk::CommandBuffer vkCommandBuffer = commandBuffer.begin(true);

    // A batch holding an uploadShared copy waits for all earlier queue work (see GpuUploads.md).
    if (m_sharedWrite)
    {
        const vk::MemoryBarrier2 afterEarlierWork{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &afterEarlierWork });
        m_sharedWrite = false;
    }

    // Copies into the same bytes keep submission order: an overlap with the range written since the last barrier
    // gets a copy -> copy barrier.
    struct Written
    {
        vk::Buffer buffer;
        vk::DeviceSize lo;
        vk::DeviceSize hi;
    };
    oc::vector<Written> written;
    const vk::MemoryBarrier2 copyToCopy{
        .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
    };
    for (const auto& copyRegion : m_bufferCopyRegions)
    {
        const vk::DeviceSize lo = copyRegion.second.dstOffset, hi = lo + copyRegion.second.size;
        auto it = oc::find_if(written.begin(), written.end(), [&](const Written& w) { return w.buffer == copyRegion.first; });
        if (it != written.end() && lo < it->hi && it->lo < hi)
        {
            vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &copyToCopy });
            written.clear();
            it = written.end();
        }
        if (it == written.end())
            written.push_back(Written{ copyRegion.first, lo, hi });
        else
        {
            it->lo = oc::min(it->lo, lo);
            it->hi = oc::max(it->hi, hi);
        }
        vkCommandBuffer.copyBuffer(m_stagingBuffers[m_currentBuffer].getBuffer(), copyRegion.first, 1, &copyRegion.second);
    }

    for (const auto& [image, copyRegion] : m_imageCopyRegions)
    {
        vk::ImageMemoryBarrier2 preCopyBarrier{
            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = image,
            .subresourceRange = vk::ImageSubresourceRange
            {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = copyRegion.imageSubresource.mipLevel,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1
            }
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &preCopyBarrier });
        vkCommandBuffer.copyBufferToImage(m_stagingBuffers[m_currentBuffer].getBuffer(), image, vk::ImageLayout::eTransferDstOptimal, copyRegion);
        vk::ImageMemoryBarrier2 postCopyBarrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = image,
            .subresourceRange = vk::ImageSubresourceRange
            {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = copyRegion.imageSubresource.mipLevel,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1
            }
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &postCopyBarrier });
    }

    for (const ImageMipCopy& mipCopy : m_imageMipCopyList)
    {
        // srcStage covers earlier sampling on this queue; the source is never transitioned back (TextureStreamer destroys it).
        oc::array<vk::ImageMemoryBarrier2, 2> preCopyBarriers{
            vk::ImageMemoryBarrier2{
                .srcStageMask = vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
                .srcAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
                .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
                .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
                .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
                .image = mipCopy.srcImage,
                .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, vk::RemainingMipLevels, 0, 1 }
            },
            vk::ImageMemoryBarrier2{
                .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eTransferDstOptimal,
                .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
                .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
                .image = mipCopy.dstImage,
                .subresourceRange = { vk::ImageAspectFlagBits::eColor, mipCopy.dstBaseMip, (uint32)mipCopy.regions.size(), 0, 1 }
            },
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = (uint32)preCopyBarriers.size(), .pImageMemoryBarriers = preCopyBarriers.data() });

        vkCommandBuffer.copyImage(mipCopy.srcImage, vk::ImageLayout::eTransferSrcOptimal,
            mipCopy.dstImage, vk::ImageLayout::eTransferDstOptimal, (uint32)mipCopy.regions.size(), mipCopy.regions.data());

        vk::ImageMemoryBarrier2 postCopyBarrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = mipCopy.dstImage,
            .subresourceRange = { vk::ImageAspectFlagBits::eColor, mipCopy.dstBaseMip, (uint32)mipCopy.regions.size(), 0, 1 }
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &postCopyBarrier });
    }

    for (const UploadAndMip& mipGen : m_imageCopyAndMipList)
    {
        vk::Image image = mipGen.image;
        vk::BufferImageCopy copyRegion = mipGen.bufferCopy;
        int32 mipWidth = mipGen.width;
        int32 mipHeight = mipGen.height;
        const uint32 numMipLevels = mipGen.numMips;

        vk::ImageMemoryBarrier2 preCopyBarrier{
            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = image,
            .subresourceRange = vk::ImageSubresourceRange
            {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = copyRegion.imageSubresource.mipLevel,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1
            }
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &preCopyBarrier });
        vkCommandBuffer.copyBufferToImage(m_stagingBuffers[m_currentBuffer].getBuffer(), image, vk::ImageLayout::eTransferDstOptimal, copyRegion);

        vk::ImageMemoryBarrier2 postCopyBarrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = image,
            .subresourceRange = vk::ImageSubresourceRange
            {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1
            }
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &postCopyBarrier });

        for (uint32 i = 1; i < numMipLevels; ++i)
        {
            vk::ImageMemoryBarrier2 preBlitBarrier{
                .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .srcAccessMask = vk::AccessFlagBits2::eNone,
                .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eTransferDstOptimal,
                .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
                .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
                .image = image,
                .subresourceRange = vk::ImageSubresourceRange
                {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .baseMipLevel = i,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                }
            };

            vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &preBlitBarrier });

            vk::ImageBlit blit{
                .srcSubresource = vk::ImageSubresourceLayers{
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .mipLevel = i - 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                },
                .dstSubresource = vk::ImageSubresourceLayers{
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .mipLevel = i,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                },
            };
            blit.srcOffsets[0] = { 0,0,0 };
            blit.srcOffsets[1] = { mipWidth, mipHeight, 1 };
            blit.dstOffsets[0] = { 0,0,0 };
            blit.dstOffsets[1] = { mipWidth > 1 ? mipWidth / 2 : 1, mipHeight > 1 ? mipHeight / 2 : 1, 1 };

            vkCommandBuffer.blitImage(
                image, vk::ImageLayout::eTransferSrcOptimal,
                image, vk::ImageLayout::eTransferDstOptimal,
                1, &blit, vk::Filter::eLinear);

            vk::ImageMemoryBarrier2 postBlitBarrier{
                .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
                .oldLayout = vk::ImageLayout::eTransferDstOptimal,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
                .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
                .image = image,
                .subresourceRange = vk::ImageSubresourceRange
                {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .baseMipLevel = i,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                }
            };
            vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &postBlitBarrier });

            if (mipWidth > 1) 
                mipWidth /= 2;
            if (mipHeight > 1) 
                mipHeight /= 2;
        }
        vk::ImageMemoryBarrier2 finalTransitionBarrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = image,
            .subresourceRange = vk::ImageSubresourceRange
            {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = 0,
                .levelCount = numMipLevels,
                .baseArrayLayer = 0,
                .layerCount = 1
            }
        };
        vkCommandBuffer.pipelineBarrier2(vk::DependencyInfo{ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &finalTransitionBarrier });
    }

    recordImageRegionCopies(vkCommandBuffer);

    commandBuffer.end();
    commandBuffer.submitGraphics(m_fences[m_currentBuffer]);

    vk::Semaphore semaphore = m_semaphores[m_currentBuffer];
    m_nextUpdateSemaphore = VK_NULL_HANDLE;

    m_currentBuffer = (m_currentBuffer + 1) % NUM_STAGING_BUFFERS;
    m_currentBufferOffset = 0;
    m_bufferCopyRegions.clear();
    m_imageCopyRegions.clear();
    m_imageCopyAndMipList.clear();
    m_imageMipCopyList.clear();
    m_imageRegionCopies.clear();
    m_mappedMemory = m_mappedStagingBuffers[m_currentBuffer];

    // Wait before any write: the next upload*() memcpys into this buffer, which the previous submit may still read.
    result =vkDevice.waitForFences(1, &m_fences[m_currentBuffer], vk::True, UINT64_MAX);
    if (result != vk::Result::eSuccess)
        assert(false && "Failed to wait for fence");

    return semaphore;
}