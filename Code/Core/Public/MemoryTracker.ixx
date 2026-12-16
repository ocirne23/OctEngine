export module Core.MemoryTracker;

import Core;
import Core.Allocator;

// One node per profile-scope path that has allocated. Nodes are never destroyed; readers walk the child lists lock-free.
// selfBytes is the live memory at exactly this path.
export struct MemScopeNode
{
    const char* name = nullptr;                 // scope name literal
    MemScopeNode* parent = nullptr;
    oc::atomic<MemScopeNode*> firstChild = nullptr;
    oc::atomic<MemScopeNode*> nextSibling = nullptr;
    oc::atomic<int64> selfBytes = 0;
    oc::atomic<int64> selfCount = 0;
    oc::atomic<uint64> totalAllocBytes = 0;
    oc::atomic<uint64> totalAllocCount = 0;
    uint8 category = 0;                         // EProfileCategory of the innermost scope
};

// Attributes each allocation to the profile-scope path open on its thread, and untracks it on free. The pools
// are preallocated and leak at exit: the destructor only uninstalls the hooks, since later global dtors still free memory.
export class MemoryTracker final
{
public:
    static constexpr uint32 MAX_NODES = 4096;
    static constexpr uint32 NUM_SHARDS = 64;
    static constexpr uint32 SHARD_CAPACITY = 1 << 13; // power of two

    // Constructed at static init, then installs the allocator hooks.
    MemoryTracker();
    ~MemoryTracker();

    // Frees of already-tracked blocks always untrack, so toggling cannot corrupt the counts.
    void setEnabled(bool enabled) { m_enabled.store(enabled, oc::memory_order_relaxed); }
    bool isEnabled() const { return m_enabled.load(oc::memory_order_relaxed); }

    // Readers may run on any thread. The sums are read without the shard locks, so they can be slightly stale.
    const MemScopeNode* getRoot() const { return m_root; }
    uint64 getTrackedBytes() const;
    uint32 getTrackedCount() const;
    uint32 getNumNodes() const { return m_numNodes.load(oc::memory_order_relaxed); }
    // Allocations dropped because a shard or the node pool was full: the treemap under-reports by their size.
    uint64 getDroppedAllocs() const;

    struct MapStats
    {
        uint64 allocs = 0;        // successful inserts since start
        uint64 frees = 0;         // successful erases since start
        uint64 lockSpins = 0;     // failed shard-lock attempts since start
        uint32 peakShardCount = 0; // fullest shard's high-water mark
    };
    MapStats getMapStats() const;

    void onAlloc(void* ptr, uint64 size); // hook bodies, called by the free-function thunks
    void onFree(void* ptr);

private:

    void initialize();

    struct MapEntry
    {
        void* ptr = nullptr; // null = empty slot
        uint64 size = 0;
        MemScopeNode* node = nullptr;
    };
    // Counters are per shard, written only under `lock`, so the hooks never share a contended line.
    struct alignas(64) MapShard
    {
        oc::atomic<uint32> lock = 0;
        uint32 count = 0;
        MapEntry* entries = nullptr;
        uint64 trackedBytes = 0;
        uint64 droppedAllocs = 0;
        uint64 allocs = 0;
        uint64 frees = 0;
        uint64 lockSpins = 0;
        uint32 peakCount = 0;
    };
    static_assert(sizeof(MapShard) == 64);

    MemScopeNode* resolveCurrentNode();
    MemScopeNode* findOrAddChild(MemScopeNode* parent, const char* name, uint8 category);
    bool mapInsert(void* ptr, uint64 size, MemScopeNode* node);
    bool mapErase(void* ptr, MapEntry& out);

    MemScopeNode* m_nodePool = nullptr; // MAX_NODES, bump-allocated under m_nodeLock, never freed
    MemScopeNode* m_root = nullptr;
    oc::atomic<uint32> m_numNodes = 0;
    oc::atomic<uint32> m_nodeLock = 0;

    MapShard m_shards[NUM_SHARDS];

    oc::atomic<bool> m_enabled = true;
    bool m_initialized = false;
};

// Constructed after the allocator and profiler, and destructed last, so the hooks stay valid through teardown.
OC_INIT_SEG(OC_SEG_CORE_MEMORY_TRACKER)
export namespace Globals
{
    MemoryTracker memoryTracker;
}
