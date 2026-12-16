export module RendererVK:SkinnedMeshRegistry;

import Core;
import Core.glm;
import :Layout;
import :MeshLodRegistry; // IndexRangeFreeList
import :AccelerationStructure;
import :SlotAlloc;

// CPU side of skinning, owned by the Renderer: skinning jobs and their skinned-BLAS entries, the bone palette store,
// the per-container source table, and the BUNDLES tying one skinned node's allocations together.
// A bundle is PARKED, not freed, when its node dies: its job and BLAS entries keep their positions and go inert
// (vertexCount 0, indexCount 0), so a respawn of the same container reuses them. Palette regions recycle on an exact
// boneCount match (the store is a bump allocator). present() uploads only the bundles the frame pushed.
// NOT internally locked: mutators run under the spawn mutex, except queuePark (lock-free; drainParks parks under the lock).
export class SkinnedMeshRegistry final
{
public:
    // Everything one spawnSkinnedNode allocated, recycled as a unit.
    struct Bundle
    {
        uint32 sourceKey;    // owning container's base SkinnedMeshSource index (free-list key)
        uint32 baseMeshIdx;  // first MeshInfo of the per-instance range (level 0s; LOD levels follow)
        uint32 paletteHandle;
        uint32 firstJob;     // first entry of the contiguous SkinningJob/SkinnedBlasBuild range
        uint32 numMeshes;
        oc::vector<uint32> lodGroupForMesh; // per mesh: MeshLodGroup idx (UINT32_MAX = no chain)
        oc::vector<uint32> blasIndexCounts; // per mesh: the skinned BLAS's index count (the RT level's, restored on unpark)
    };

    // Growth callbacks: wait for the GPU, resize the skinning buffer, re-record.
    void initialize(oc::function<void(uint32)> onPaletteGrown, oc::function<void(uint32)> onJobsGrown)
    {
        m_onPaletteGrown = oc::move(onPaletteGrown);
        m_onJobsGrown = oc::move(onJobsGrown);
    }

    // ---- Sources (per container, CPU-only) ----
    uint32 addSources(const oc::vector<RendererVKLayout::SkinnedMeshSource>& sources);
    const RendererVKLayout::SkinnedMeshSource& getSource(uint32 idx) const { return m_sources[idx]; }
    void releaseSources(uint32 base, uint32 count) { m_freeSourceSlots.release(base, count); }

    // ---- Bone palettes ----
    uint32 allocatePalette(uint32 boneCount);
    // Writes one bundle's palette, clamped to its region (the caller has the node's bundle handle).
    void setPalette(uint32 bundleHandle, oc::span<const glm::mat4> palette);
    uint32 getPaletteOffset(uint32 paletteHandle) const { return m_paletteRegions[paletteHandle].offset; }

    // ---- Job / BLAS ranges ----
    // One contiguous block per bundle, from the free list when one fits. setInstance fills it per mesh.
    uint32 allocateJobRange(uint32 count);
    void setInstance(uint32 jobIdx, uint32 baseVertexOffset, uint32 skinVertexOffset, uint32 outVertexOffset,
        uint32 vertexCount, uint32 paletteHandle, uint32 meshIdx, uint32 firstIndex, uint32 indexCount);
    uint32 getJobOutVertexOffset(uint32 jobIdx) const { return m_jobs[jobIdx].outVertexOffset; }

    // ---- Bundles ----
    uint32 registerBundle(const Bundle& bundle);
    // Node destroyed, lock-free: the handle joins a pending stack. Entries stay live until drainParks.
    void queuePark(uint32 bundleHandle)
    {
        m_pendingParks.push(bundleHandle, [this](uint32 h) -> oc::atomic<uint32>& { return m_parkLinks[h]; });
    }
    // Caller holds the spawn mutex: parks every queued bundle.
    void drainParks();
    uint32 acquireBundle(uint32 sourceKey);            // reactivates a parked bundle; UINT32_MAX if none
    const Bundle& getBundle(uint32 handle) const { return m_bundles[handle]; }
    // Parked bundles of one container; the Renderer frees their MeshInfos and LOD groups before recycleBundle().
    oc::span<const uint32> getParkedBundles(uint32 sourceKey) const;
    void clearParkedBundles(uint32 sourceKey) { m_parkedBundles.erase(sourceKey); }
    // Releases this class's slots. The caller has freed the MeshInfos, output vertices, LOD groups and RT job slots.
    void recycleBundle(uint32 bundleHandle);

    // ---- Per-frame consumers ----
    // renderNode of a skinned node, lock-free: the bundle is skinned this frame.
    void notePush(uint32 bundleHandle, uint32 frame)
    {
        oc::atomic<uint32>& pushFrame = m_pushFrames[bundleHandle];
        if (pushFrame.load(oc::memory_order_relaxed) != frame)
            pushFrame.store(frame, oc::memory_order_relaxed);
    }
    struct FrameUpload
    {
        uint32 paletteEnd = 0; // mat4 entries up to the last palette written
        uint32 numJobs = 0;
        uint32 numGroups = 0;  // SKINNING_THREADS_PER_GROUP-vertex workgroups over all jobs
    };
    // present(): the palettes of the bundles pushed this frame, their live jobs (prevValid: skinned last frame too),
    // and this frame's BLAS build list (entries of unpushed bundles are inert).
    FrameUpload writeFrame(uint32 frame, oc::span<glm::mat4> palettes, oc::span<RendererVKLayout::SkinningJob> jobs);
    oc::span<const AccelerationStructure::SkinnedBlasBuild> getBlasBuilds() const { return m_frameBlasBuilds; }
    bool hasJobs() const { return !m_jobs.empty(); }
    uint32 getMaxPaletteEntries() const { return m_maxPaletteEntries; }
    uint32 getMaxJobs() const { return m_maxJobs; }

private:
    struct PaletteRegion { uint32 offset; uint32 boneCount; };

    void parkBundle(uint32 bundleHandle); // entries go inert, handle joins its source's park list

    oc::function<void(uint32)> m_onPaletteGrown;
    oc::function<void(uint32)> m_onJobsGrown;

    oc::vector<PaletteRegion> m_paletteRegions;
    oc::vector<glm::mat4> m_palettes;                                 // concatenated per region
    oc::vector<RendererVKLayout::SkinningJob> m_jobs;                 // one per skinned mesh instance
    oc::vector<AccelerationStructure::SkinnedBlasBuild> m_blasBuilds; // parallel to m_jobs
    oc::vector<RendererVKLayout::SkinnedMeshSource> m_sources;

    oc::vector<Bundle> m_bundles;
    oc::unordered_map<uint32, oc::vector<uint32>> m_parkedBundles; // sourceKey -> parked bundle handles
    oc::vector<uint32> m_freeBundleSlots;
    SlotStack m_pendingParks;
    PagedArray<oc::atomic<uint32>> m_parkLinks;   // per bundle handle (ensured at registerBundle)
    PagedArray<oc::atomic<uint32>> m_pushFrames;  // per bundle handle: the last frame its node was pushed (ensured at registerBundle)
    oc::vector<uint32> m_skinnedFrames;           // per bundle handle: the last frame writeFrame skinned it (UINT32_MAX = never)
    oc::vector<AccelerationStructure::SkinnedBlasBuild> m_frameBlasBuilds;
    oc::vector<uint32> m_freePaletteHandles;
    IndexRangeFreeList m_freeJobSlots;       // freed slots stay inert (vertexCount/indexCount 0)
    IndexRangeFreeList m_freeSourceSlots;

    uint32 m_maxPaletteEntries = RendererVKLayout::INITIAL_SKINNING_PALETTE;
    uint32 m_maxJobs = RendererVKLayout::INITIAL_SKINNING_JOBS;
};
