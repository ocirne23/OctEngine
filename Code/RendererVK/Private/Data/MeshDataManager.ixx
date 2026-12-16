export module RendererVK:MeshDataManager;

import Core;
import Core.BitRangeAllocator;
import :VK;
import :Layout;
import :Buffer;
#ifndef _MSC_VER
import :Device;    // Linux: InitSeg.h's order as imports
import :Allocator;
#endif

#ifndef _MSC_VER // clang: the friend lines below would otherwise introduce module-attached names (RendererVK.fwd has extern "C++" ones)
export OC_FWD_ATTACH class ObjectContainer;
export OC_FWD_ATTACH class Renderer;
export OC_FWD_ATTACH class ObjectContainerState;
export OC_FWD_ATTACH class RendererState;
#endif

export class MeshDataManager final
{
public:

    MeshDataManager();
    ~MeshDataManager();
    MeshDataManager(const MeshDataManager&) = delete;

    bool initialize(size_t vertexBufSize, size_t indexBufSize);

    Buffer& getVertexBuffer() { return m_vertex.buffer; }
    Buffer& getIndexBuffer() { return m_index.buffer; }
    Buffer& getSkinningBuffer() { return m_skinning.buffer; }

    size_t getVertexBufSize() const { return m_vertex.bufSize; }
    size_t getIndexBufSize() const { return m_index.bufSize; }

    size_t getVertexBufUsed() const { return m_vertex.bytesAllocated.load(oc::memory_order_relaxed); }
    size_t getIndexBufUsed() const { return m_index.bytesAllocated.load(oc::memory_order_relaxed); }

    // ---- Memory tags: the VRAM view's split of the pools by asset (GpuUploads.md) ----
    static constexpr uint32 MAX_MEM_TAGS = 4096;
    enum EPool : uint32 { PoolVertex, PoolIndex, PoolSkinning, PoolCount };
    // Interned: the same name gives the same tag. Thread-safe; take it once per asset, not per range. 0 = "<untagged>".
    uint16 memTag(oc::string_view name);
    // Every tag with bytes in `pool`: its name (valid for the manager's life) and its bytes. Any thread, no lock.
    using MemTagVisit = void (*)(void* ctx, const char* name, uint64 bytes);
    void forEachMemTag(EPool pool, MemTagVisit visit, void* ctx) const;
    // The pool's buffer debug name ("MeshVertex", "MeshIndex", "MeshSkinning"): the VRAM visit's match.
    static const char* poolName(EPool pool);

    // Bumped on every mega-buffer reallocation; the Renderer re-records when it changes.
    uint32 getGeneration() const { return m_generation.load(oc::memory_order_acquire); }

    // Keeps the mega-buffers as they are while alive (a grow waits). The holder must not allocate or free mesh data,
    // not even in a job it helps inside a wait (see GpuUploads.md). allocate / release assert it.
    class BufferHold
    {
    public:
        explicit BufferHold(MeshDataManager& owner) : m_owner(&owner), m_lock(owner.m_growMutex)
        {
            owner.m_holder.store(std::this_thread::get_id(), oc::memory_order_relaxed);
        }
        ~BufferHold() { release(); }
        BufferHold(const BufferHold&) = delete;
        BufferHold& operator=(const BufferHold&) = delete;
        void release()
        {
            if (!m_lock.owns_lock())
                return;
            m_owner->m_holder.store(std::thread::id(), oc::memory_order_relaxed);
            m_lock.unlock();
        }
    private:
        MeshDataManager* m_owner;
        std::shared_lock<std::shared_mutex> m_lock;
    };

private:

    friend class ObjectContainer;
    friend class ObjectContainerState; // initializeMeshes uploads
    friend class MeshStreamer;
    friend class Renderer;      // createMesh uploads
    friend class RendererState; // container teardown frees ranges recorded by the container/its skinned bundles
    size_t uploadVertexData(const void* pData, size_t size, uint16 tag);
    size_t uploadIndexData(const void* pData, size_t size, uint16 tag);
    size_t uploadSkinningData(const void* pData, size_t size, uint16 tag);
    // Reserves uninitialized vertex space for a skinned output region; returns the byte offset.
    size_t reserveVertexData(size_t size, uint16 tag);

    // offset/size must match a prior upload or reserve. Nothing in flight may still read the range
    // (MeshStreamer defers frees by NUM_FRAMES_IN_FLIGHT).
    void freeVertexData(size_t offset, size_t size);
    void freeIndexData(size_t offset, size_t size);
    void freeSkinningData(size_t offset, size_t size);

    struct Pool
    {
        Buffer buffer;
        size_t bufSize = 0;
        BitRangeAllocator<true> allocator{ 0 };
        oc::atomic<size_t> bytesAllocated{ 0 };
        EPool id = PoolVertex;
        oc::vector<uint16> bucketTag; // per bucket: the tag of the range that starts there
    };

    // Grows the buffer to fit neededSize, copying the used range. Under m_growMutex EXCLUSIVE.
    void growBuffer(Buffer& buffer, size_t& bufSize, size_t usedSize, size_t neededSize, size_t bucketBytes, vk::BufferUsageFlags2 usage);

    // Bucket-aligned range allocation; offsets stay multiples of the element size. pData nullptr = reserve only.
    // Returns the byte offset, SIZE_MAX on failure.
    size_t allocate(Pool& pool, size_t bucketBytes, vk::BufferUsageFlags2 usage, size_t size, const void* pData, uint16 tag);
    void release(Pool& pool, size_t bucketBytes, size_t offset, size_t size);
    uint32 largestFreeRun(const Pool& pool) const; // in buckets; under the grow lock, exclusive

private:

    // Bucket sizes must be multiples of the element size.
    static constexpr size_t VERTEX_BUCKET_BYTES = 65 * sizeof(RendererVKLayout::MeshVertex);
    static_assert(VERTEX_BUCKET_BYTES % sizeof(RendererVKLayout::TerrainVertex) == 0);
    static constexpr size_t INDEX_BUCKET_BYTES = 256 * sizeof(RendererVKLayout::MeshIndex);
    static constexpr size_t SKINNING_BUCKET_BYTES = 64 * sizeof(RendererVKLayout::SkinningVertex);

    Pool m_vertex;
    Pool m_index;
    Pool m_skinning;
    oc::atomic<uint32> m_generation{ 0 };

    // Allocation is lock-free; this lock fences only a grow (see GpuUploads.md). Lock order: grow -> staging -> queue.
    std::shared_mutex m_growMutex;
    oc::atomic<std::thread::id> m_holder{}; // the thread inside a BufferHold (one at a time: present)

    std::mutex m_tagMutex; // guards m_tagIds; m_tagNames are published by m_numTags
    oc::unordered_map<oc::string, uint16> m_tagIds;
    oc::array<oc::string, MAX_MEM_TAGS> m_tagNames;
    oc::atomic<uint32> m_numTags{ 1 };
    oc::array<oc::atomic<int64>, MAX_MEM_TAGS * PoolCount> m_tagBytes{};
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_VK_DATA)
    MeshDataManager meshDataManager;
}
