module;

#include <immintrin.h>

export module Spatial:SpatialIndexState;

import Core;
import Core.glm;
import Core.Camera;
import Core.Frustum;
import Threading;
import Settings;
import :Morton;
import :Types;
import :CellMap;
import :RecordPool;
import :BlockStore;

export class SpatialIndex; // declared before their friend lines / self()
export class SpatialEntry;
export class SpatialStressTest;

// A traversal's reference: its fine lattice cell and the float offset inside it.
struct TraversalRef
{
    __m128i fine; // not clamped to the world bound: a query volume may reach past it
    __m128 frac;
};

// The state of SpatialIndex, below its public API (SpatialIndex.ixx). Helpers reach the API through self().
export class SpatialIndexState
{
protected:

    friend class SpatialEntry;      // unregisterEntry
    friend class SpatialStressTest; // unregisterEntry, the synthetic load

    template<typename S = SpatialIndex> S& self() { return static_cast<S&>(*this); }
    template<typename S = SpatialIndex> const S& self() const { return static_cast<const S&>(*this); }

    void unregisterEntry(SpatialHandle handle); // neutralized immediately, unindexed at commit (SpatialEntry::reset)

    // The per-frame pass: commit, Main + Shadow stamps, Near. viewProjRelCamera is reversed-Z.
    void update(const Camera& camera, const Frustum& frustum, const glm::mat4& viewProjRelCamera, const glm::vec3& sunDirection);
    // Each call starts a new stamp generation. A shadowFrustum (must contain mainFrustum) is stamped in the same traversal.
    void markVisibleSet(const Frustum& mainFrustum, const glm::dvec3& cameraPos, float mainMaxDist, uint32 mainLayers, IOcclusionTester* occlusion,
                        const Frustum* shadowFrustum, float shadowMaxDist, uint32 shadowLayers);
    void markVisibleSphere(ESpatialPass pass, const glm::dvec3& center, float radius, uint32 layerMask);

    struct PendingOp
    {
        enum EType : uint8 { Index, Move, Unindex };
        uint64 newKey;
        LaneCode newCode; // the lane encoding at newLevel (BlockStore)
        uint32 idx;
        uint32 gen;
        EType type;
        uint8 newLevel;
        uint8 layerMask; // Index only: the lane's SpatialLayer_* bits
    };
    static_assert(sizeof(PendingOp) == 32);
    struct EmptyCandidate
    {
        uint64 key;
        uint32 level;
    };
    struct CompactEntry { LaneCode code; uint64 userData; uint32 poolIdx; uint8 layer; };
    // Per-traversal counters, merged into m_stats once. Counted only when SpatialStatsEnabled.
    struct TraverseStats
    {
        int cellsTested = 0;
        int cellsFullyInside = 0;
        int entityTests = 0;
        int emitted = 0;
        int emittedShadow = 0; // the second pass of a two-pass tester (Main + Shadow)
    };
    // A subtree root for the parallel fan-out, already classified (active 0 = fully inside).
    struct FrontierCell
    {
        __m128i minFine;       // the cell's min corner on the fine lattice (x, y, z, 0)
        uint64 key;
        const CellRecord* rec; // stable: the cell maps only mutate in commitFrame
        glm::vec3 cellMin;     // relative to the traversal's reference position
        uint32 level;
        uint32 active;
    };

    // One entry's 8 stamps as 16-bit lanes vs the 8 current generations; passBits packs to SpatialPassBit_*.
    __m128i stampLanes(uint32 idx) const { return _mm_load_si128(reinterpret_cast<const __m128i*>(&m_pool.stamps[idx])); }
    __m128i currentLanes(__m128i stamps) const
    {
        return _mm_cmpeq_epi16(stamps, _mm_load_si128(reinterpret_cast<const __m128i*>(m_visibleQueryId)));
    }
    static uint32 passBits(__m128i lanes) { return uint32(_mm_movemask_epi8(_mm_packs_epi16(lanes, _mm_setzero_si128()))); }

    // ---- Register / update ----

    // Clamped to the level count; the top level is out of line.
    OC_FORCEINLINE uint32 entryLevel(float radius)
    {
        const uint32 level = Morton::levelForRadius(radius);
        if (level + 1 < m_numLevels) [[likely]]
            return level;
        return entryLevelTop(radius);
    }
    uint32 entryLevelTop(float radius);
    void queueOp(const PendingOp& op);

    // pos -> cell key at `level` (returned) and lane position (code x, y, z). A position within ~2e-9 m of a cell boundary may land
    // in the neighbour cell; the half-cell loose bounds cover that.
    static OC_FORCEINLINE uint64 locate(const glm::dvec3& pos, uint32 level, LaneCode& code)
    {
        const __m256d p = _mm256_insertf128_pd(_mm256_castpd128_pd256(_mm_loadu_pd(&pos.x)), _mm_load_sd(&pos.z), 1); // x, y, z, 0
        const __m256d lattice = _mm256_add_pd(p, _mm256_set1_pd(double(Morton::FineOffset) * Morton::FineCellSize));
        const __m256d cell = _mm256_floor_pd(_mm256_mul_pd(lattice, _mm256_set1_pd(Morton::InvFineCellSize)));
        assert(_mm256_movemask_pd(_mm256_or_pd(_mm256_cmp_pd(cell, _mm256_setzero_pd(), _CMP_LT_OQ),
                                               _mm256_cmp_pd(cell, _mm256_set1_pd(double(Morton::FineCoordMax)), _CMP_GT_OQ))) == 0
               && "outside the +/-8389km world bound (see SPATIAL_FINEST_CELL_SIZE)");
        // max(x, 0) returns its 2nd operand for a NaN: a NaN position clamps to 0, like an out-of-range one.
        const __m128i fine = _mm256_cvttpd_epi32(_mm256_min_pd(_mm256_max_pd(cell, _mm256_setzero_pd()),
                                                               _mm256_set1_pd(double(Morton::FineCoordMax))));
        const uint64 key = Morton::keyAtLevel(Morton::encode({ uint32(_mm_cvtsi128_si32(fine)), uint32(_mm_extract_epi32(fine, 1)),
                                                               uint32(_mm_extract_epi32(fine, 2)) }), level);
        const __m128i cellMin = _mm_and_si128(fine, _mm_set1_epi32(int32(~((1u << (2 * level)) - 1u))));
        const __m256d rel = _mm256_fnmadd_pd(_mm256_cvtepi32_pd(cellMin), _mm256_set1_pd(Morton::FineCellSize), lattice);
        const __m128i quanta = _mm256_cvttpd_epi32(_mm256_mul_pd(rel, _mm256_set1_pd(g_laneScales.level[level].posScale)));
        const uint64 packed = uint64(_mm_cvtsi128_si64(_mm_packus_epi32(quanta, quanta))); // saturated to 0..65535: x, y, z, 0
        code.x = uint16(packed);
        code.y = uint16(packed >> 16);
        code.z = uint16(packed >> 32);
        return key;
    }
    // Rounded up, saturated at LaneRadiusMax (a NaN saturates too).
    static OC_FORCEINLINE int16 quantizeRadius(float radius, uint32 level)
    {
        const __m128 scaled = _mm_min_ss(_mm_set_ss(radius * g_laneScales.level[level].radiusScale), _mm_set_ss(float(LaneRadiusMax)));
        return int16(_mm_cvtss_si32(_mm_round_ss(scaled, scaled, _MM_FROUND_TO_POS_INF | _MM_FROUND_NO_EXC)));
    }

    // updateEntry after the handle check, at a known level.
    OC_FORCEINLINE void updateEntryAt(SpatialHandle handle, const glm::dvec3& pos, float radius, uint32 level)
    {
        const uint32 idx = handle.idx;
        LaneCode code;
        const uint64 key = locate(pos, level, code);
        code.radius = quantizeRadius(radius, level);
        const uint8 flags = m_pool.flags[idx];
        if (!(flags & (RecordFlag_PendingMove | RecordFlag_Unindexed)) && key == m_pool.cellKey[idx] && level == m_pool.level[idx])
        {
            // Same cell, indexed: update the lane in place.
            const uint32 slot = m_pool.storeIdx[idx];
            CellBlock& block = m_blocks[level].blocks[BlockStore::blockOf(slot)];
            const uint32 lane = BlockStore::laneOf(slot);
            if (code.x == block.posX[lane] && code.y == block.posY[lane] && code.z == block.posZ[lane] && code.radius == block.radius[lane])
                return; // unchanged
            block.posX[lane] = code.x;
            block.posY[lane] = code.y;
            block.posZ[lane] = code.z;
            block.radius[lane] = code.radius;
            return;
        }
        // A cell change, or no lane yet (Unindexed): a Move op, applied at commit.
        m_pool.flags[idx] = uint8(flags | RecordFlag_PendingMove);
        queueOp({ .newKey = key, .newCode = code, .idx = idx, .gen = handle.gen, .type = PendingOp::Move, .newLevel = uint8(level) });
    }
    void updateEntryTop(SpatialHandle handle, const glm::dvec3& pos, float radius);

    // ---- Commit bookkeeping ----

    void commitOps(oc::vector<PendingOp>& ops, int& cellMoves); // one PerWorker slot's ops (commitFrame)
    void indexEntry(const PendingOp& op); // an Index op: the lane and the spawn-guard stamps

    // A Move op: retire the old lane, re-key the pool row, insert with the old lane's layers. Op fields are copied first (a pool store may alias op).
    OC_FORCEINLINE void applyMove(const PendingOp& op)
    {
        const uint32 idx = op.idx;
        const uint64 newKey = op.newKey;
        const LaneCode code = op.newCode;
        const uint8 newLevel = op.newLevel;
        const uint32 layerMask = retireLane(idx);
        m_pool.cellKey[idx] = newKey;
        m_pool.level[idx] = newLevel;
        m_pool.flags[idx] = uint8(m_pool.flags[idx] & ~RecordFlag_PendingMove);
        insertLane(idx, newLevel, newKey, code, layerMask);
    }

    OC_FORCEINLINE void insertLane(uint32 idx, uint32 level, uint64 key, const LaneCode& code, uint32 layerMask)
    {
        bool created;
        CellRecord& rec = m_levels[level].getOrCreate(key, created);
        m_pool.storeIdx[idx] = m_blocks[level].insert(rec.head, code, layerMask, m_pool.userData[idx], idx);
        ++rec.count;
        ++m_levelEntityCount[level];
        if (created) // sets the parent bits; only sweepEmptyCells clears them
            setOccupancyBits(level, key);
    }

    // Returns the lane's layer mask (a Move re-inserts it). Idempotent over unregisterEntry's early tombstone.
    OC_FORCEINLINE uint32 retireLane(uint32 idx)
    {
        const uint32 level = m_pool.level[idx];
        BlockStore& store = m_blocks[level];
        const uint32 slot = m_pool.storeIdx[idx];
        const uint32 b = BlockStore::blockOf(slot);
        CellBlock& block = store.blocks[b];
        const uint32 lane = BlockStore::laneOf(slot);
        const uint32 layerMask = block.layer[lane];
        block.radius[lane] = CellBlock::Tombstone;
        m_pool.storeIdx[idx] = UINT32_MAX;
        --block.live;
        --m_levelEntityCount[level];
        const uint64 key = m_pool.cellKey[idx];
        CellRecord* rec = m_levels[level].find(key);
        assert(rec && rec->count);
        if (--rec->count == 0)
        {
            retireCell(level, key, *rec);
            return layerMask;
        }
        if (block.live == 0)
            unlinkBlock(store, *rec, b);
        // Compact once the dead lanes fill a whole block.
        const uint32 numBlocks = store.blocks[rec->head].chainBlocks;
        assert(numBlocks == [&]() { uint32 n = 0; for (uint32 cur = rec->head; cur != UINT32_MAX; cur = store.blocks[cur].next) ++n; return n; }());
        if (numBlocks >= 2 && numBlocks * CellBlock::Lanes - rec->count >= CellBlock::Lanes)
            compactCell(level, *rec);
        return layerMask;
    }

    void retireCell(uint32 level, uint64 key, CellRecord& rec);   // its last lane went: free the chain, let the sweep judge the cell
    void unlinkBlock(BlockStore& store, CellRecord& rec, uint32 b); // an emptied block out of a chain that keeps others
    void compactCell(uint32 level, CellRecord& rec);
    void setOccupancyBits(uint32 level, uint64 key);
    void sweepEmptyCells();

    // ---- Traversal ---- `active`: the tester's undecided bounds; 0 = fully inside.

    void forEachInSphereImpl(const glm::dvec3& center, float radius, uint32 layerMask, uint32 skipStampedIn, void* ctx, bool (*emit)(void*, uint64)) const;
    void forEachInFrustumImpl(const Frustum& frustumRelCamera, const glm::dvec3& cameraPos, float maxDist, uint32 layerMask,
                              IOcclusionTester* occlusion, void* ctx, bool (*emit)(void*, uint64)) const;

    // A bool emit returning false stops the traversal (the functions return false). traverseParallel ignores it.
    template <typename Tester, typename EmitFunc>
    void traverse(const Tester& tester, const glm::dvec3& refPos, uint32 layerMask, const EmitFunc& emit) const;

    // A cell that passed its test: emits its entries, then recurses into the passing children.
    template <typename Tester, typename EmitFunc>
    bool traverseCell(const Tester& tester, const TraversalRef& ref, uint32 layerMask,
                      uint64 key, uint32 level, const CellRecord& rec, const __m128i& minFine, const glm::vec3& cellMin, uint32 active,
                      TraverseStats& stats, const EmitFunc& emit) const;

    // Returns the cell's new active mask, or UINT32_MAX when it is culled.
    template <typename Tester>
    uint32 testCell(const Tester& tester, const glm::vec3& cellMin, float halfCell, uint32 level,
                    uint32 active, TraverseStats& stats) const;

    // onChild(childKey, childRecord, childMinFine, childMin, childActive) for each child that passes; a bool onChild stops it with false.
    template <typename Tester, typename ChildFunc>
    bool forEachChild(const Tester& tester, const TraversalRef& ref, uint64 key, uint32 level,
                      const CellRecord& rec, const __m128i& minFine, const glm::vec3& cellMin, uint32 active,
                      TraverseStats& stats, const ChildFunc& onChild) const;

    // emit(block, lane, decode, passes) per hit, 8 lanes at a time. passes: bit 0 = first tester pass, bit 1 = second.
    template <typename Tester, typename EmitFunc>
    bool emitCellEntries(const Tester& tester, const glm::vec3& cellMin, uint32 layerMask,
                         const CellRecord& rec, uint32 level, uint32 active,
                         TraverseStats& stats, const EmitFunc& emit) const;

    // Serial frontier expansion, then a parallelFor over the roots. emit must be thread-safe. One call at a time (m_frontier).
    template <typename Tester, typename EmitFunc, typename PrepareFunc>
    void traverseParallel(const Tester& tester, const glm::dvec3& refPos, uint32 layerMask,
                          TraverseStats& stats, const EmitFunc& emit, const PrepareFunc& prepareChunks);

    // markVisibleSet's traversal: the Main (+ Shadow) stamps; with `collect`, the Main hand-over lists.
    template <typename Tester>
    void stampFrustum(const Tester& tester, const glm::dvec3& cameraPos, uint32 layerMask, bool collect, TraverseStats& stats);

    // ---- Storage (the layout: CellBlocks.md) ----

    oc::array<CellMap, Morton::MaxLevels> m_levels;
    oc::array<BlockStore, Morton::MaxLevels> m_blocks;
    RecordPool m_pool;
    uint32 m_levelEntityCount[Morton::MaxLevels] = {};
    uint32 m_numLevels = Morton::MaxLevels;
    oc::atomic<float> m_topLevelMaxRadius = 0.0f; // largest clamped-oversize radius (CAS-max)
    bool m_initialized = false;

    // ---- Commit ----

    // PerWorker on purpose: pushed from any job with no chunk identity, unbounded volume.
    PerWorker<oc::vector<PendingOp>> m_pendingOps;
    oc::vector<PendingOp> m_deferredMoves; // commit scratch: Moves that reached their entry before its Index op
    oc::vector<EmptyCandidate> m_emptyCandidates;
    oc::vector<CompactEntry> m_compactScratch;

    // ---- Stamps ----

    uint32 m_frameId = 1;
    alignas(16) SpatialStamp m_visibleQueryId[uint32(ESpatialPass::Count)] = {}; // generation per pass, 0 = never; one __m128i

    // ---- Traversal scratch (main thread only) ----

    oc::vector<FrontierCell> m_frontier;
    oc::vector<FrontierCell> m_frontierNext;
    oc::vector<oc::vector<uint64>> m_tierHitChunks;

    // ---- Visible set hand-over ---- chunk list 0 = serial expansion, 1 + i = fan-out chunk i.

    static constexpr uint32 NumVisibleCollectSlots = 2;
    enum class ECollect : uint8 { Handles, UserData };
    uint32 m_visibleCollectLayers[NumVisibleCollectSlots] = {};
    ECollect m_visibleCollectWhat[NumVisibleCollectSlots] = {};
    oc::vector<oc::vector<SpatialHandle>> m_visibleCollectChunks[NumVisibleCollectSlots];
    oc::vector<SpatialHandle> m_visibleCollected[NumVisibleCollectSlots];
    oc::vector<oc::vector<uint64>> m_visibleCollectUserDataChunks[NumVisibleCollectSlots];
    oc::vector<uint64> m_visibleCollectedUserData[NumVisibleCollectSlots];
    uint32 m_visibleCollectGeneration = 0;

    // ---- The update job ---- its copy of the view (the job outlives the caller's stack).

    Camera m_updateJobCamera;
    Frustum m_updateJobFrustum;
    glm::mat4 m_updateJobViewProj = glm::mat4(1.0f);
    glm::vec3 m_updateJobSunDirection = glm::vec3(0.0f, 1.0f, 0.0f);
    JobCounter m_updateJobCounter;
    bool m_updateJobKicked = false; // false = the view was invalid, join has nothing to wait on
    // Near-ball requery hysteresis.
    glm::dvec3 m_lastNearQueryPos = glm::dvec3(1e30);
    uint32     m_framesSinceNearQuery = 0;

    // ---- Settings ----

    SpatialCullingConfig& m_culling = Globals::settings.spatial.culling;
    SpatialStats& m_stats = Globals::settings.spatial.stats;
};
