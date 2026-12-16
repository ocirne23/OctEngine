export module RendererVK:AccelerationStructure;

import Core;
import :VK;
import :Buffer;
import :Layout;

// One BLAS per unique mesh; one TLAS per frame slot, rebuilt every frame (see GI.md, "The BLAS").
export class AccelerationStructure final
{
public:
    AccelerationStructure();
    ~AccelerationStructure();
    AccelerationStructure(const AccelerationStructure&) = delete;

    void initialize(uint32 maxUniqueMeshes);
    // GPU must be idle.
    void resizeBlasAddressBuffer(uint32 maxUniqueMeshes);

    // An aliased mesh uses its target's BLAS (a LOD chain shares the RT level's). Grown identity-filled by setNumMeshes.
    void setNumMeshes(uint32 numMeshes);
    void setMeshAlias(uint32 meshIdx, uint32 aliasIdx);
    uint32 getMeshAlias(uint32 meshIdx) const { return meshIdx < m_numAliasMeshes ? m_meshAlias[meshIdx] : meshIdx; }
    Buffer& getMeshAliasBuffer() { return m_meshAliasBuffer; }

    // Streaming eviction: zeroes the address entries and destroys the BLAS if self-owned. Only for cold sets.
    void onMeshEvicted(uint32 meshIdx);

    // Container teardown: zeroes the entries and RETIRES the self-owned BLASes (an in-flight TLAS may use them).
    void onMeshRangeFreed(uint32 firstMeshIdx, uint32 count);

    // Retires the skinned BLASes of these job slots; they are re-created lazily on reuse.
    void freeSkinnedJobSlots(uint32 firstJob, uint32 count);

    // Records BLAS builds for the meshes into cmd. allowCompaction queues a compacted-size query for recordCompaction.
    void recordBuildBlas(uint32 frameIdx, vk::CommandBuffer cmd, Buffer& vertexBuffer, Buffer& indexBuffer,
        const RendererVKLayout::MeshInfo* meshInfos, const uint32* vertexCounts, oc::span<const uint32> meshIndices,
        bool allowCompaction);

    // Copies matured builds into right-sized BLASes. Once per frame, after the build step and before the TLAS build.
    void recordCompaction(uint32 frameIdx, vk::CommandBuffer cmd);

    // Writes this slot's pending static BLAS addresses. Only in the slot's own fenced frame.
    void syncFrameAddresses(uint32 frameIdx);

    uint64 getBlasTotalBytes() const; // static BLAS memory only
    uint64 getCompactionSavedBytes() const { return m_compactionSavedBytes; }

    // A skinned mesh's deformed output region.
    struct SkinnedBlasBuild
    {
        uint32 meshIdx;       // index into the per-mesh BLAS-address buffer
        uint32 vertexOffset;  // MeshVertex units, into the shared vertex buffer
        uint32 vertexCount;
        uint32 firstIndex;
        uint32 indexCount;
    };

    // Rebuilds the skinned BLASes in place from this frame's deformed vertices. Call after the skinning compute.
    void recordBuildSkinnedBlas(vk::CommandBuffer cmd, uint32 frameIdx, Buffer& vertexBuffer, Buffer& indexBuffer,
        oc::span<const SkinnedBlasBuild> builds);

    // CPU side, before recording: (re)creates the slot's TLAS for `capacity` instances. Returns true when the
    // handle changed; every command buffer that bakes it must then re-record.
    bool ensureTlasCapacity(uint32 frameIdx, uint32 capacity);
    // Per frame: builds over the live instance count (0 = empty TLAS).
    void recordBuildTlas(vk::CommandBuffer cmd, uint32 frameIdx, Buffer& instanceBuffer, uint32 count);

    // Mesh idx -> BLAS device address, read by the TLAS-instance shader. Per frame slot (skinned BLASes differ per slot).
    Buffer& getBlasAddressBuffer(uint32 frameIdx) { return m_blasAddressBuffers[frameIdx]; }
    uint32 getNumBlas() const { return m_numBlas; }

    vk::AccelerationStructureKHR getTlas(uint32 frameIdx) const { return m_tlas[frameIdx]; }

private:
    void ensureScratch(Buffer& scratch, vk::DeviceAddress& outAlignedAddr, vk::DeviceSize needed);
    // Zeroes this slot's address entries from `first` on: an entry nothing wrote must read "no BLAS".
    void zeroBlasAddresses(uint32 frameIdx, size_t first);

    // Sets the CPU authoritative static address and queues it for every frame slot.
    void markStaticBlasAddr(uint32 meshIdx, uint64 addr);

    struct Blas
    {
        vk::AccelerationStructureKHR handle = nullptr;
        Buffer buffer;
        bool compacted = false; // right-sized already (or not worth it); reset on rebuild
    };
    oc::vector<Blas> m_blasList;

    // One query batch per build event, matured by recordCompaction call count.
    struct CompactionBatch
    {
        vk::QueryPool queryPool;
        oc::vector<uint32> meshIndices;
        oc::vector<vk::AccelerationStructureKHR> handles; // as recorded; a mismatch means rebuilt or evicted: skip
        uint32 frameStamp;
    };
    oc::deque<CompactionBatch> m_compactionBatches;
    struct RetiredBlas
    {
        vk::AccelerationStructureKHR handle;
        Buffer buffer;
        uint32 frameStamp;
    };
    oc::vector<RetiredBlas> m_retiredBlas;
    uint64 m_compactionSavedBytes = 0;
    uint32 m_compactionFrame = 0;
    // Per frame slot: a shared scratch could be regrown while an in-flight frame's build still reads it.
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_blasScratch;
    oc::array<vk::DeviceAddress, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_blasScratchAlignedAddr{};
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_blasAddressBuffers;
    oc::array<oc::span<uint64>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedBlasAddresses;

    // CPU authoritative static addresses; each slot drains its own dirty list in syncFrameAddresses.
    oc::vector<uint64> m_staticBlasAddr;
    oc::vector<uint8>  m_staticAddrDirtyBits;
    oc::array<oc::vector<uint32>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_staticAddrDirtyLists;
    uint32 m_numBlas = 0;

    // mesh idx -> mesh idx whose BLAS it uses (identity = owns one). SEQUENTIAL-WRITE: the CPU reads only the
    // m_meshAlias mirror; every write goes to both (writeMeshAlias).
    Buffer m_meshAliasBuffer;
    oc::span<uint32> m_mappedMeshAlias;
    oc::vector<uint32> m_meshAlias;
    void writeMeshAlias(uint32 meshIdx, uint32 aliasIdx) { m_meshAlias[meshIdx] = aliasIdx; m_mappedMeshAlias[meshIdx] = aliasIdx; }
    uint32 m_numAliasMeshes = 0;

    oc::array<oc::vector<Blas>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_skinnedBlas;
    // Per-call build arrays, kept as members so the per-frame rebuild allocates nothing.
    oc::vector<vk::AccelerationStructureGeometryKHR> m_skinnedGeoms;
    oc::vector<vk::AccelerationStructureBuildGeometryInfoKHR> m_skinnedBuildInfos;
    oc::vector<vk::AccelerationStructureBuildRangeInfoKHR> m_skinnedRanges;
    oc::vector<vk::DeviceSize> m_skinnedScratchOffsets;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_skinnedBlasScratch;
    oc::array<vk::DeviceAddress, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_skinnedBlasScratchAlignedAddr{};

    oc::array<vk::AccelerationStructureKHR, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tlas{};
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tlasBuffer;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tlasScratch;
    oc::array<vk::DeviceAddress, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tlasScratchAlignedAddr{};
    oc::array<uint32, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tlasCapacity{};

    uint32 m_scratchAlignment = 256;
};
