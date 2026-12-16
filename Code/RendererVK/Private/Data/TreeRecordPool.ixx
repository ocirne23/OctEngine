export module RendererVK:TreeRecordPool;

import Core;
import Core.glm;

import :Buffer;
import :Layout;
import :MeshLodRegistry; // IndexRangeFreeList
import :TreeRecords;     // the API types: TreeRecordTypeGpu, the ground layout, TreeRecordStats

// World tree records on the GPU: every terrain chunk's tree records in ONE fixed-size device-local pool, plus a
// per-slot table of the resident chunks (see TreeRecords.md). The pool never grows; a removed chunk's blocks are
// reused only NUM_FRAMES_IN_FLIGHT frames after its removal.
// ONE thread at a time, after beginFrame and before present. TreeWorld's pool job drives it.
export struct TreeRecordChunkGpu // MIRRORED in tree_volume_records.cs.glsl
{
    glm::ivec2 coord{ 0 };
    uint32 first = 0;  // the first record in the pool
    uint32 count = 0;
};
static_assert(sizeof(TreeRecordChunkGpu) == 16);

// Chunk map: a toroidal grid indexed by chunk coord & (mapSize - 1), giving the chunk's ground in the pool.
export struct TreeRecordMapGpu // MIRRORED in tree_record.inc.glsl
{
    glm::ivec2 coord{ INT32_MIN };
    uint32 ground = 0; // the pool word of its ground
};
static_assert(sizeof(TreeRecordMapGpu) == 12);

export class TreeRecordPool final
{
public:
    static constexpr uint32 BLOCK_RECORDS = 64; // the allocation unit (256 bytes)

    // Drops every chunk. A size change drains the GPU. ringRadius (chunks) sizes the chunk map.
    void reset(uint64 bytes, uint64 frame, uint32 ringRadius);
    // Uploads a chunk's ground and records (0 records is fine). Returns the handle, or UINT32_MAX when the pool is full.
    uint32 add(glm::ivec2 coord, oc::span<const uint32> ground, oc::span<const uint32> records);
    void remove(uint32 handle, uint64 frame);
    // Record types for the far view (empty = none). A change drains the GPU.
    void setTypes(oc::span<const TreeRecordTypeGpu> types);
    Buffer& types() { return m_types; }
    uint32 numTypes() const { return m_numTypes; }
    // Once per frame after beginFrame. holdSince: the start frame of a running far-volume bake (UINT64_MAX: none); the
    // blocks it reads stay held until NUM_FRAMES_IN_FLIGHT frames after the bake ends.
    void update(uint32 frameSlot, uint64 frame, uint64 holdSince);
    TreeRecordStats stats() const;

    Buffer& records() { return m_records; }
    Buffer& table(uint32 frameSlot) { return m_tables[frameSlot]; }
    uint32 tableCount(uint32 frameSlot) const { return m_tableCounts[frameSlot]; }
    // CPU copy of the slot's table (the far volume picks its detail chunks from it).
    oc::span<const TreeRecordChunkGpu> tableCpu(uint32 frameSlot) const { return m_tableCpu[frameSlot]; }
    Buffer& map(uint32 frameSlot) { return m_maps[frameSlot]; }
    oc::span<const TreeRecordMapGpu> mapCpu() const { return m_mapMirror; } // the chunk map as of now
    uint32 mapSize() const { return m_mapSize; }

private:
    struct Chunk
    {
        TreeRecordChunkGpu gpu;   // first = its records (its ground lies TREE_RECORD_GROUND_WORDS before)
        uint32 firstBlock = 0;
        uint32 blocks = 0;
        uint32 dense = UINT32_MAX; // its index in m_dense (UINT32_MAX = a free handle)
    };
    struct PendingFree
    {
        uint32 firstBlock = 0;
        uint32 blocks = 0;
        uint64 readyFrame = 0;
        uint64 removedFrame = 0;
    };
    uint64 m_holdSince = UINT64_MAX; // the running bake's start (update's holdSince)

    Buffer m_records;
    uint32 m_numBlocks = 0;
    uint32 m_topBlock = 0;              // blocks below it were handed out at least once
    IndexRangeFreeList m_freeBlocks;    // below m_topBlock
    oc::vector<PendingFree> m_pending;
    oc::vector<Chunk> m_chunks;         // by handle
    oc::vector<uint32> m_freeHandles;
    oc::vector<uint32> m_dense;         // the live handles, packed (the table's order)
    uint64 m_numRecords = 0;
    uint64 m_usedBlocks = 0;
    uint32 m_refused = 0;

    Buffer m_types;
    uint32 m_numTypes = 0;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tables;
    oc::array<uint32, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tableCounts{};
    oc::array<bool, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tableDirty{};
    oc::array<oc::vector<TreeRecordChunkGpu>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tableCpu;
    // CPU mirror of the chunk map, uploaded whole with the table.
    uint32 m_mapSize = 0;
    oc::vector<TreeRecordMapGpu> m_mapMirror;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_maps;
    uint32 mapIndex(glm::ivec2 coord) const { return ((uint32)coord.x & (m_mapSize - 1)) + ((uint32)coord.y & (m_mapSize - 1)) * m_mapSize; }
};
