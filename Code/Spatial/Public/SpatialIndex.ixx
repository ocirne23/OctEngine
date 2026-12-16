module;

#include <immintrin.h>

export module Spatial:SpatialIndex;

import Core;
import Core.glm;
import Core.Camera;
import Core.Frustum;
import :SpatialTypes;
import :Types;
import :RecordPool;
import :SpatialIndexState;

// THE SPATIAL INDEX (Globals::spatialIndex). Threading contract: Spatial CONTEXT.md.
export class SpatialIndex final : public SpatialIndexState
{
public:

    void initialize(const SpatialIndexDesc& desc = {});

    // ---- Entries ----

    // Wrap the handle in a SpatialEntry. spawnVisible: see CONTEXT.md "spawnVisible".
    SpatialHandle registerEntry(const glm::dvec3& pos, float radius, uint64 userData, uint32 layerMask = 1, bool spawnVisible = true);
    void updateEntry(SpatialHandle handle, const glm::dvec3& pos, float radius);
    void commitFrame(); // headless: in place of the cull job
    bool isAlive(SpatialHandle handle) const { return m_pool.isValidAlive(handle); }
    uint64 userData(SpatialHandle handle) const { return m_pool.isValidAlive(handle) ? m_pool.userData[handle.idx] : 0; }

    // ---- The frame ----

    // The High "Spatial cull" job. Nothing may touch the index between kick and join.
    void kickUpdateJob(const CullView& view);
    void joinUpdateJob();
    const SpatialCullingConfig& getCullingConfig() const { return m_culling; }

    // ---- Queries (read-only, valid between commits) ----

    uint32 querySphere(const glm::dvec3& center, float radius, uint32 layerMask, oc::vector<uint64>& outUserData) const;
    uint32 queryAABB(const glm::dvec3& boxMin, const glm::dvec3& boxMax, uint32 layerMask, oc::vector<uint64>& outUserData) const;
    uint32 queryFrustum(const Frustum& frustumRelCamera, const glm::dvec3& cameraPos, float maxDist, uint32 layerMask, oc::vector<uint64>& outUserData, IOcclusionTester* occlusion = nullptr) const;
    uint32 queryRay(const glm::dvec3& origin, const glm::dvec3& dir, double maxDist, uint32 layerMask, oc::vector<uint64>& outUserData) const; // broadphase: entries whose bounds cross the segment
    uint64 queryNearest(const glm::dvec3& pos, float maxRadius, uint32 layerMask, uint64 excludeUserData = 0) const;

    // emit(userData) per hit, straight out of the traversal. Never wait inside emit. A bool emit returning false stops the traversal.
    template<typename Func>
    void forEachInSphere(const glm::dvec3& center, float radius, uint32 layerMask, Func&& emit, uint32 skipStampedIn = 0) const;
    template<typename Func>
    void forEachInFrustum(const Frustum& frustumRelCamera, const glm::dvec3& cameraPos, float maxDist, uint32 layerMask, Func&& emit, IOcclusionTester* occlusion = nullptr) const;

    // ---- Visibility stamps ----

    bool isVisible(SpatialHandle handle) const;
    uint32 getPassMask(SpatialHandle handle) const; // SpatialPassBit_* bits; spawn guard as in isVisible
    void advanceStamp(ESpatialPass pass);           // opens a new generation for one pass

    // ---- The visible set hand-over ----

    // Main-pass hits per collect slot (0 = World handles, 1 = terrain / ocean userData). Valid from joinUpdateJob to the next kick.
    static constexpr uint32 NumVisibleCollectSlots = SpatialIndexState::NumVisibleCollectSlots;
    using ECollect = SpatialIndexState::ECollect; // an alias, not a using-declaration: MSVC keeps the base's access on the nested enum's name
    void setVisibleCollect(uint32 layerMask, uint32 slot = 0, ECollect what = ECollect::Handles)
    {
        m_visibleCollectLayers[slot] = layerMask;
        m_visibleCollectWhat[slot] = what;
    }
    const oc::vector<SpatialHandle>& visibleHandles(uint32 slot = 0) const { return m_visibleCollected[slot]; }
    const oc::vector<uint64>& visibleUserData(uint32 slot) const { return m_visibleCollectedUserData[slot]; }
    // A retired userData address is safe to free once this moves past its value at retirement.
    uint32 visibleCollectGeneration() const { return m_visibleCollectGeneration; }

    // ---- SIM LOD (the World's selection job) ----

    void advanceUpdateTiers(); // the three tiers + UpdateRoot
    // One call at a time. Hits per traversal chunk, valid until the next call.
    const oc::vector<oc::vector<uint64>>& queryUpdateTiers(const glm::dvec3& center, float queryRadius, const float tierRadius[3], bool horizontal, uint32 layerMask);
    // Exact compares, no spawn guard.
    uint32 getPassMaskExact(SpatialHandle handle) const;
    bool hasStamp(SpatialHandle handle, ESpatialPass pass) const; // a generation was ever written in `pass` (not 0, not SpatialStamp_Indexed)
    bool isStampedCurrent(SpatialHandle handle, ESpatialPass pass) const;
    void stampCurrent(SpatialHandle handle, ESpatialPass pass);
    bool stampCurrentOnce(SpatialHandle handle, ESpatialPass pass); // stamps current; true when it was not current before (atomic: one job wins)
};

export namespace Globals
{
    SpatialIndex spatialIndex;
}

// ---- Inline bodies ----

template<typename Func>
void SpatialIndex::forEachInSphere(const glm::dvec3& center, float radius, uint32 layerMask, Func&& emit, uint32 skipStampedIn) const
{
    forEachInSphereImpl(center, radius, layerMask, skipStampedIn, &emit, [](void* ctx, uint64 userData) -> bool
    {
        auto& f = *static_cast<std::remove_reference_t<Func>*>(ctx);
        if constexpr (std::is_void_v<decltype(f(userData))>)
        {
            f(userData);
            return true;
        }
        else
            return bool(f(userData));
    });
}

template<typename Func>
void SpatialIndex::forEachInFrustum(const Frustum& frustumRelCamera, const glm::dvec3& cameraPos, float maxDist, uint32 layerMask,
                                    Func&& emit, IOcclusionTester* occlusion) const
{
    forEachInFrustumImpl(frustumRelCamera, cameraPos, maxDist, layerMask, occlusion, &emit, [](void* ctx, uint64 userData) -> bool
    {
        auto& f = *static_cast<std::remove_reference_t<Func>*>(ctx);
        if constexpr (std::is_void_v<decltype(f(userData))>)
        {
            f(userData);
            return true;
        }
        else
            return bool(f(userData));
    });
}

inline bool SpatialIndex::isVisible(SpatialHandle handle) const
{
    if (!m_pool.isValidAlive(handle))
        return false;
    const SpatialStamp stamp = m_pool.stamps[handle.idx].pass[uint32(ESpatialPass::Main)];
    return stamp == m_visibleQueryId[uint32(ESpatialPass::Main)]
        || (stamp == 0 && !(m_pool.flags[handle.idx] & RecordFlag_NoSpawnGuard));
}

inline uint32 SpatialIndex::getPassMask(SpatialHandle handle) const
{
    if (!m_pool.isValidAlive(handle))
        return 0;
    const __m128i stamps = stampLanes(handle.idx);
    __m128i lanes = currentLanes(stamps);
    if (!(m_pool.flags[handle.idx] & RecordFlag_NoSpawnGuard))
        lanes = _mm_or_si128(lanes, _mm_cmpeq_epi16(stamps, _mm_setzero_si128()));
    return passBits(lanes);
}

inline uint32 SpatialIndex::getPassMaskExact(SpatialHandle handle) const
{
    if (!m_pool.isValidAlive(handle))
        return 0;
    return passBits(currentLanes(stampLanes(handle.idx)));
}

inline bool SpatialIndex::hasStamp(SpatialHandle handle, ESpatialPass pass) const
{
    if (!m_pool.isValidAlive(handle))
        return false;
    const SpatialStamp stamp = m_pool.stamps[handle.idx].pass[uint32(pass)];
    return stamp != 0 && stamp != SpatialStamp_Indexed;
}

inline bool SpatialIndex::isStampedCurrent(SpatialHandle handle, ESpatialPass pass) const
{
    return m_pool.isValidAlive(handle) && m_pool.stamps[handle.idx].pass[uint32(pass)] == m_visibleQueryId[uint32(pass)];
}

inline void SpatialIndex::stampCurrent(SpatialHandle handle, ESpatialPass pass)
{
    if (m_pool.isValidAlive(handle))
        m_pool.stamps[handle.idx].pass[uint32(pass)] = m_visibleQueryId[uint32(pass)];
}

inline bool SpatialIndex::stampCurrentOnce(SpatialHandle handle, ESpatialPass pass)
{
    if (!m_pool.isValidAlive(handle))
        return false;
    const SpatialStamp id = m_visibleQueryId[uint32(pass)];
    return oc::atomic_ref<SpatialStamp>(m_pool.stamps[handle.idx].pass[uint32(pass)]).exchange(id, oc::memory_order_relaxed) != id;
}
