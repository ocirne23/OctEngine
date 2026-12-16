module RendererVK;

import Core;
import Core.Log;
import Core.BitRangeAllocator;
import :StagingManager;
import :Buffer;
import :CommandBuffer;
import :Device;

namespace
{
    constexpr vk::BufferUsageFlags2 rtUsage()
    {
        return vk::BufferUsageFlagBits2::eShaderDeviceAddress
            | vk::BufferUsageFlagBits2::eAccelerationStructureBuildInputReadOnlyKHR
            | vk::BufferUsageFlagBits2::eStorageBuffer;
    }
    constexpr vk::BufferUsageFlags2 vertexBufferUsage()
    {
        return vk::BufferUsageFlagBits2::eTransferDst | vk::BufferUsageFlagBits2::eTransferSrc | vk::BufferUsageFlagBits2::eVertexBuffer | rtUsage();
    }
    constexpr vk::BufferUsageFlags2 indexBufferUsage()
    {
        return vk::BufferUsageFlagBits2::eTransferDst | vk::BufferUsageFlagBits2::eTransferSrc | vk::BufferUsageFlagBits2::eIndexBuffer | rtUsage();
    }
    constexpr vk::BufferUsageFlags2 skinningBufferUsage()
    {
        // Read-only storage in the skinning compute; transfer dst/src for upload + grow copy.
        return vk::BufferUsageFlagBits2::eTransferDst | vk::BufferUsageFlagBits2::eTransferSrc
            | vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eShaderDeviceAddress;
    }
}

MeshDataManager::MeshDataManager()
{
}

MeshDataManager::~MeshDataManager()
{
    auto waitResult = Globals::device.graphicsQueueWaitIdle();
    if (waitResult != vk::Result::eSuccess)
    {
        assert(false && "Failed to wait for device idle in MeshDataManager::~MeshDataManager");
    }
}

bool MeshDataManager::initialize(size_t vertexBufSize, size_t indexBufSize)
{
    m_vertex.bufSize = (vertexBufSize + VERTEX_BUCKET_BYTES - 1) / VERTEX_BUCKET_BYTES * VERTEX_BUCKET_BYTES;
    m_index.bufSize = (indexBufSize + INDEX_BUCKET_BYTES - 1) / INDEX_BUCKET_BYTES * INDEX_BUCKET_BYTES;
    m_vertex.allocator.resize(uint32(m_vertex.bufSize / VERTEX_BUCKET_BYTES));
    m_index.allocator.resize(uint32(m_index.bufSize / INDEX_BUCKET_BYTES));
    m_skinning.allocator.resize(uint32(RendererVKLayout::INITIAL_SKINNING_DATA / SKINNING_BUCKET_BYTES));
    m_vertex.id = PoolVertex;
    m_index.id = PoolIndex;
    m_skinning.id = PoolSkinning;
    m_vertex.bucketTag.resize(m_vertex.bufSize / VERTEX_BUCKET_BYTES, 0);
    m_index.bucketTag.resize(m_index.bufSize / INDEX_BUCKET_BYTES, 0);
    m_skinning.bucketTag.resize(RendererVKLayout::INITIAL_SKINNING_DATA / SKINNING_BUCKET_BYTES, 0);
    m_tagNames[0] = "<untagged>";

    // rtUsage: BLAS builds and the GI probe trace read these buffers; eTransferSrc carries contents over a grow.
    m_vertex.buffer.initialize(m_vertex.bufSize, vertexBufferUsage(), vk::MemoryPropertyFlagBits::eDeviceLocal, false, poolName(PoolVertex));
    m_index.buffer.initialize(m_index.bufSize, indexBufferUsage(), vk::MemoryPropertyFlagBits::eDeviceLocal, false, poolName(PoolIndex));

    m_skinning.bufSize = RendererVKLayout::INITIAL_SKINNING_DATA;
    m_skinning.buffer.initialize(m_skinning.bufSize, skinningBufferUsage(), vk::MemoryPropertyFlagBits::eDeviceLocal, false, poolName(PoolSkinning));

    return true;
}

void MeshDataManager::growBuffer(Buffer& buffer, size_t& bufSize, size_t usedSize, size_t neededSize, size_t bucketBytes,
    vk::BufferUsageFlags2 usage)
{
    size_t newSize = oc::max(neededSize, bufSize + bufSize / 10);
    newSize = (newSize + bucketBytes - 1) / bucketBytes * bucketBytes;

    // Drain first: a submitted dispatch may still read this shared buffer (see GpuUploads.md).
    auto waitResult = Globals::device.graphicsQueueWaitIdle();
    assert(waitResult == vk::Result::eSuccess && "Failed to wait for device idle in MeshDataManager::growBuffer");
    // Submit queued copies that target the old buffer, then drain again before it is destroyed.
    Globals::stagingManager.flushPending();
    waitResult = Globals::device.graphicsQueueWaitIdle();
    assert(waitResult == vk::Result::eSuccess && "Failed to wait for device idle after staging flush in MeshDataManager::growBuffer");

    Buffer oldBuffer = oc::move(buffer);
    buffer.initialize(newSize, usage, vk::MemoryPropertyFlagBits::eDeviceLocal, false, oldBuffer.getDebugName());
    if (usedSize > 0)
    {
        CommandBuffer copyCommandBuffer;
        copyCommandBuffer.initialize(vk::CommandBufferLevel::ePrimary, "CB.meshBufferGrow");
        vk::CommandBuffer vkCmd = copyCommandBuffer.begin(true);
        const vk::BufferCopy region{ .srcOffset = 0, .dstOffset = 0, .size = usedSize };
        vkCmd.copyBuffer(oldBuffer.getBuffer(), buffer.getBuffer(), 1, &region);
        copyCommandBuffer.end();
        copyCommandBuffer.submitGraphics();
        auto copyWaitResult = Globals::device.graphicsQueueWaitIdle();
        assert(copyWaitResult == vk::Result::eSuccess && "Failed to wait for grow copy in MeshDataManager::growBuffer");
    }
    bufSize = newSize;
    m_generation.fetch_add(1, oc::memory_order_release);
    Log::info(oc::format("MeshDataManager: grew {} to {:.1f} MB", buffer.getDebugName(), (double)newSize / (1024.0 * 1024.0)));
}

// Longest run of free buckets (the grow log's fragmentation figure). Under the grow lock, exclusive.
uint32 MeshDataManager::largestFreeRun(const Pool& pool) const
{
    uint32 best = 0, run = 0;
    const uint32 numBuckets = (uint32)pool.bucketTag.size(); // sized with the allocator
    for (uint32 b = 0; b < numBuckets; ++b)
    {
        if (const_cast<BitRangeAllocator<true>&>(pool.allocator).isBitSet((int)b))
            run = 0;
        else
            best = oc::max(best, ++run);
    }
    return best;
}

// Fast path: lock-free allocation under the shared grow lock. A full allocator retries under the exclusive lock, then grows.
size_t MeshDataManager::allocate(Pool& pool, size_t bucketBytes, vk::BufferUsageFlags2 usage, size_t size, const void* pData, uint16 tag)
{
    assert(m_holder.load(oc::memory_order_relaxed) != std::this_thread::get_id()
        && "mesh data allocated inside this thread's BufferHold (a job helped inside a wait?) - see MeshDataManager::BufferHold");
    const uint32 numBuckets = uint32((size + bucketBytes - 1) / bucketBytes);
    // Under the grow lock (shared or exclusive): the bucket tags are resized with the allocator.
    auto commit = [&](int bucketStart)
    {
        pool.bytesAllocated.fetch_add((size_t)numBuckets * bucketBytes, oc::memory_order_relaxed);
        pool.bucketTag[(size_t)bucketStart] = tag; // the range's own bucket: no other thread writes it
        m_tagBytes[(size_t)tag * PoolCount + pool.id].fetch_add((int64)numBuckets * (int64)bucketBytes, oc::memory_order_relaxed);
        const size_t offset = (size_t)bucketStart * bucketBytes;
        if (pData)
        {
            Globals::stagingManager.uploadShared(pool.buffer.getBuffer(), size, pData, offset);
        }
        return offset;
    };
    {
        const std::shared_lock lock(m_growMutex);
        const int bucketStart = pool.allocator.acquireRange(numBuckets);
        if (bucketStart >= 0)
            return commit(bucketStart);
    }
    const std::unique_lock lock(m_growMutex);
    int bucketStart = pool.allocator.acquireRange(numBuckets);
    if (bucketStart < 0)
    {
        // No contiguous free run: grow (the whole used range is copied, since it may be fragmented) and retry in the tail.
        constexpr double MB = 1.0 / (1024.0 * 1024.0);
        Log::info(oc::format("MeshDataManager: {} full - {:.1f} of {:.1f} MB used, largest free run {:.2f} MB, request {:.2f} MB for '{}'",
            poolName(pool.id), (double)pool.bytesAllocated.load(oc::memory_order_relaxed) * MB, (double)pool.bufSize * MB,
            (double)largestFreeRun(pool) * (double)bucketBytes * MB, (double)numBuckets * (double)bucketBytes * MB, m_tagNames[tag].c_str()));
        growBuffer(pool.buffer, pool.bufSize, pool.bufSize, pool.bufSize + (size_t)numBuckets * bucketBytes, bucketBytes, usage);
        pool.allocator.resize(uint32(pool.bufSize / bucketBytes));
        pool.bucketTag.resize(pool.bufSize / bucketBytes, 0);
        bucketStart = pool.allocator.acquireRange(numBuckets);
        assert(bucketStart >= 0 && "Mesh data allocation failed after growth");
        if (bucketStart < 0)
            return SIZE_MAX;
    }
    return commit(bucketStart);
}

void MeshDataManager::release(Pool& pool, size_t bucketBytes, size_t offset, size_t size)
{
    assert(m_holder.load(oc::memory_order_relaxed) != std::this_thread::get_id()
        && "mesh data freed inside this thread's BufferHold - see MeshDataManager::BufferHold");
    const std::shared_lock lock(m_growMutex);
    const uint32 numBuckets = uint32((size + bucketBytes - 1) / bucketBytes);
    const uint16 tag = pool.bucketTag[offset / bucketBytes]; // before the release: a new range may start there at once
    pool.allocator.releaseRange(int(offset / bucketBytes), numBuckets);
    pool.bytesAllocated.fetch_sub((size_t)numBuckets * bucketBytes, oc::memory_order_relaxed);
    m_tagBytes[(size_t)tag * PoolCount + pool.id].fetch_sub((int64)numBuckets * (int64)bucketBytes, oc::memory_order_relaxed);
}

size_t MeshDataManager::uploadVertexData(const void* pData, size_t size, uint16 tag)
{
    return allocate(m_vertex, VERTEX_BUCKET_BYTES, vertexBufferUsage(), size, pData, tag);
}

size_t MeshDataManager::uploadIndexData(const void* pData, size_t size, uint16 tag)
{
    return allocate(m_index, INDEX_BUCKET_BYTES, indexBufferUsage(), size, pData, tag);
}

size_t MeshDataManager::uploadSkinningData(const void* pData, size_t size, uint16 tag)
{
    return allocate(m_skinning, SKINNING_BUCKET_BYTES, skinningBufferUsage(), size, pData, tag);
}

size_t MeshDataManager::reserveVertexData(size_t size, uint16 tag)
{
    return allocate(m_vertex, VERTEX_BUCKET_BYTES, vertexBufferUsage(), size, nullptr, tag);
}

uint16 MeshDataManager::memTag(oc::string_view name)
{
    const std::lock_guard lock(m_tagMutex);
    const oc::string key(name.data(), name.size());
    if (auto it = m_tagIds.find(key); it != m_tagIds.end())
        return it->second;
    const uint32 tag = m_numTags.load(oc::memory_order_relaxed);
    if (tag >= MAX_MEM_TAGS)
        return 0;
    m_tagNames[tag] = key;
    m_tagIds.emplace(key, (uint16)tag);
    m_numTags.store(tag + 1, oc::memory_order_release); // the name before the count: forEachMemTag reads without the lock
    return (uint16)tag;
}

void MeshDataManager::forEachMemTag(EPool pool, MemTagVisit visit, void* ctx) const
{
    const uint32 numTags = m_numTags.load(oc::memory_order_acquire);
    for (uint32 tag = 0; tag < numTags; ++tag)
    {
        const int64 bytes = m_tagBytes[(size_t)tag * PoolCount + pool].load(oc::memory_order_relaxed);
        if (bytes > 0)
            visit(ctx, m_tagNames[tag].c_str(), (uint64)bytes);
    }
}

const char* MeshDataManager::poolName(EPool pool)
{
    return pool == PoolVertex ? "MeshVertex" : pool == PoolIndex ? "MeshIndex" : "MeshSkinning";
}

void MeshDataManager::freeVertexData(size_t offset, size_t size)
{
    release(m_vertex, VERTEX_BUCKET_BYTES, offset, size);
}

void MeshDataManager::freeIndexData(size_t offset, size_t size)
{
    release(m_index, INDEX_BUCKET_BYTES, offset, size);
}

void MeshDataManager::freeSkinningData(size_t offset, size_t size)
{
    release(m_skinning, SKINNING_BUCKET_BYTES, offset, size);
}
