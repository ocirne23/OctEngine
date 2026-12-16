export module RendererVK:MeshStreamer;

import Core;
import :Layout;
import Settings.fwd;
#ifndef _MSC_VER
import :Device;    // Linux: InitSeg.h's order as imports
import :Allocator;
#endif

// Mesh data streaming for cooked scenes (see Streaming.md). Skinned, procedural and non-cooked meshes never register.
export class MeshStreamer final
{
public:

    struct LevelDesc
    {
        uint16 meshInfoIdx = UINT16_MAX; // global MeshInfo index of this level
        uint64 indexByteOffset = 0;      // current allocation in the index mega-buffer
        uint32 indexCount = 0;
        uint64 srcIndicesOffset = 0;     // byte offset of the level's uint32 index array in the cache file
    };

    struct MeshSetDesc
    {
        oc::string_view filePath;         // cooked cache file
        uint16 memTag = 0;                // the owning container's memory tag (MeshDataManager::memTag)
        uint32 numVertices = 0;
        uint64 vertexByteOffset = 0;       // current allocation in the vertex mega-buffer (all levels share it)
        uint64 srcAttributeOffsets[5] = {};// positions/normals/tangents/bitangents/texCoords (glm::vec3 arrays)
        uint32 numLevels = 0;              // 1 (just the source mesh) + generated LOD levels
        LevelDesc levels[RendererVKLayout::MAX_MESH_LODS];
    };

    MeshStreamer();
    bool initialize(); // starts the disk worker; called from Renderer::initialize
    ~MeshStreamer();
    void shutdown();  // stops the worker; from Renderer teardown (after its waitIdle)
    void onGpuIdle(); // device known idle (growth/reload/swapchain recreate): release deferred frees now

    void registerMeshSet(const MeshSetDesc& desc);

    // ObjectContainer teardown: unregisters the sets whose MeshInfos fall in the range. Resident ranges are freed from
    // their CURRENT offsets (re-streams move them), not the load-time ones.
    void unregisterSets(uint32 firstMeshInfoIdx, uint32 count);

    // Per instance (and per selected LOD): keeps the owning set warm. Thread-safe; loads before storing, so a
    // crowd of one mesh does not bounce the cache line between cores.
    void noteUse(uint16 meshInfoIdx)
    {
        if (meshInfoIdx < m_setForMeshInfo.size())
        {
            const uint32 setIdx = m_setForMeshInfo[meshInfoIdx];
            if (setIdx == UINT32_MAX)
                return;
            const oc::atomic_ref<uint32> lastSeen(m_sets[setIdx].lastSeenFrame);
            if (lastSeen.load(oc::memory_order_relaxed) != m_frameCounter)
                lastSeen.store(m_frameCounter, oc::memory_order_relaxed);
        }
    }

    // True when the set has its data resident, or the mesh is unregistered (pinned).
    bool isResident(uint16 meshInfoIdx) const
    {
        if (meshInfoIdx >= m_setForMeshInfo.size())
            return true;
        const uint32 setIdx = m_setForMeshInfo[meshInfoIdx];
        return setIdx == UINT32_MAX || m_sets[setIdx].state == EState::Resident;
    }

    // Once per frame from Renderer::present(), BEFORE stagingManager.update() so restored data joins this frame's batch.
    void update();

    struct Stats
    {
        uint64 budgetBytes;
        uint64 streamableBytes; // total registered (resident or not)
        uint64 residentBytes;   // currently in VRAM
        uint64 coldBytes;       // resident but unseen for >= coldFrames
        uint32 numSets;
        uint32 numEvictedSets;  // evicted or currently streaming back in
    };
    Stats getStats() const { return m_stats; }

private:

    enum class EState : uint8 { Resident, Evicted, StreamingIn };

    struct MeshSet
    {
        uint16 fileId = 0;
        uint16 numLevels = 0;
        uint16 memTag = 0;
        EState state = EState::Resident;
        uint32 numVertices = 0;
        uint64 vertexByteOffset = 0;
        uint64 srcAttributeOffsets[5] = {};
        LevelDesc levels[RendererVKLayout::MAX_MESH_LODS];
        uint32 lastSeenFrame = 0;
        uint64 totalBytes = 0; // vertex + all levels' index bytes
        bool failed = false;   // re-stream failed (cache gone/changed): stay evicted, don't retry
        bool removed = false;  // unregistered (container destroyed): inert until the slot recycles
    };

    struct StreamInRequest
    {
        uint32 setIdx = 0;
        oc::unique_ptr<const char[]> filePath; // owned copy: the worker must not touch m_files
        uint32 numVertices = 0;
        uint64 srcAttributeOffsets[5] = {};
        uint32 numLevels = 0;
        struct { uint64 srcIndicesOffset; uint32 indexCount; } levels[RendererVKLayout::MAX_MESH_LODS] = {};
    };

    struct StreamInCompletion
    {
        uint32 setIdx = 0;
        bool ok = false;
        oc::unique_ptr<uint8[]> vertexData;
        oc::unique_ptr<uint8[]> indexData[RendererVKLayout::MAX_MESH_LODS];
    };

    struct DeferredFree
    {
        uint64 offset;
        uint64 size;
        uint32 frame;
        bool isVertex;
    };

    void workerRun(std::stop_token stopToken);
    void drainCompletions();
    void processDeferredFrees(bool releaseAll);
    void issueStreamIns();
    void evictSet(uint32 setIdx);
    void solveEvictions();
    uint16 getFileId(oc::string_view path);

    oc::vector<oc::string> m_files;
    oc::vector<MeshSet> m_sets;
    oc::vector<uint32> m_setForMeshInfo; // global MeshInfo idx -> set idx (UINT32_MAX = pinned)
    oc::vector<uint32> m_freeSetSlots;   // removed sets, recycled by registerMeshSet
    oc::vector<DeferredFree> m_deferredFrees;
    uint32 m_frameCounter = 0;
    uint32 m_opsInFlight = 0;
    Stats m_stats = {};

    std::jthread m_worker;
    std::mutex m_requestMutex;
    std::condition_variable_any m_requestCv;
    oc::deque<StreamInRequest> m_requests;      // guarded by m_requestMutex
    std::mutex m_completionMutex;
    oc::deque<StreamInCompletion> m_completions; // guarded by m_completionMutex
    oc::deque<StreamInCompletion> m_completionScratch; // drainCompletions swaps the queue into this (kept)
    oc::vector<uint32> m_evictCandidates;

    const MeshStreamingSettings& m_settings; // "Mesh Streaming" tweaks
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_VK_DATA)
    MeshStreamer meshStreamer;
}
