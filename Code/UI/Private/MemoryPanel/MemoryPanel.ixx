export module UI:MemoryPanel;

import Core;
import Core.MemoryTracker;
import RendererVK;

// The Memory window: a squarified treemap of the MemoryTracker's attribution tree (see Memory.md). The metric selects
// live bytes, cumulative, churn rate, or VRAM (every live GPU allocation by debug name).
struct FRect { float x, y, w, h; }; // module-internal

export class MemoryPanel
{
public:
    // prepare(): the treemap snapshot. No ImGui, reader-safe on any thread; UI::prepare runs it on a job.
    // render() draws it and prepares inline if nothing ran ahead.
    void prepare();
    void render();

private:

    enum class EMetric : uint8
    {
        Live,       // live bytes at the path
        Cumulative, // total allocated since startup
        Churn,      // allocation bandwidth, bytes/sec (EMA-smoothed)
        Vram,       // live GPU allocations by debug name
    };

    enum EVramGroup : uint8 // ViewNode::category under the VRAM metric
    {
        VramRoot,
        VramImages,
        VramBuffers,
        VramHost,
        VramSlack,
        VramGroupCount,
    };

    struct ViewNode
    {
        const MemScopeNode* src = nullptr; // null under the VRAM metric
        const char* name = nullptr;
        uint64 id = 0;            // zoom identity, stable across snapshots
        uint32 parent = UINT32_MAX;
        uint8 category = 0;       // EProfileCategory, or EVramGroup under the VRAM metric
        int64 selfBytes = 0;      // selected metric, at exactly this path
        int64 inclusiveBytes = 0; // self + children
        int64 liveCount = 0;
        uint64 cumBytes = 0;
        uint64 cumCount = 0;      // VRAM: allocations in the whole subtree
        float rateBytes = 0.0f;   // smoothed self churn, bytes/sec
        float rateAllocs = 0.0f;  // smoothed self churn, allocations/sec
        // Children are m_nodes[firstChild .. firstChild + numChildren), contiguous. Reserved before the recursion.
        uint32 firstChild = 0;
        uint32 numChildren = 0;
        uint32 firstEntry = 0;    // VRAM: its own liveCount allocations are m_vramEntries[firstEntry ..)
    };

    // Per-path churn state, kept across frames. Keyed by tracker node pointer (pool nodes never die).
    struct RateState
    {
        uint64 lastBytes = 0;
        uint64 lastCount = 0;
        float bytesPerSec = 0.0f;
        float allocsPerSec = 0.0f;
        bool seeded = false; // first sample only records the baseline
    };

    // One GPU allocation of the VRAM snapshot. Its name in m_vramNames is the path with '\0' after each segment.
    struct VramEntry
    {
        uint32 nameOffset = 0;
        uint32 nameLen = 0; // without the final '\0'
        uint64 bytes = 0;
        uint8 group = 0;
        GpuAllocationInfo info; // name cleared (it dies with the visit); zero for the slack entry
    };

    void buildSnapshot(uint32 idx, const MemScopeNode* node); // fills m_nodes[idx] (already sized) + its subtree
    void buildVramSnapshot();
    void addVramEntry(uint8 group, const char* name, uint64 bytes, const GpuAllocationInfo& info); // name nullptr = the group itself
    void drawVramEntry(const VramEntry& entry) const; // the tooltip lines of one allocation
    void buildVramNode(uint32 idx, uint32 begin, uint32 end, uint32 prefixLen); // m_vramEntries[begin, end) share prefixLen name bytes
    void sortChildren(uint32 first, uint32 count);
    uint32 nodeColor(const ViewNode& view) const;
    void drawHeader();
    void drawBreadcrumb();
    void drawTreemap();
    void drawNode(uint32 nodeIdx, float x0, float y0, float x1, float y1, uint32 depth);

    oc::vector<ViewNode> m_nodes; // snapshot rebuilt every frame; index 0 = tree root
    // drawNode's layout scratch, used as stacks.
    oc::vector<double> m_areaStack;
    oc::vector<FRect> m_rectStack;
    bool m_prepared = false;       // prepare() ran for this UI frame (render clears it)
    uint64 m_zoomId = 0;           // zoom target's ViewNode::id (0 = root)
    uint32 m_zoomIdx = 0;          // its index in this frame's snapshot (root if it vanished)
    EMetric m_metric = EMetric::Live;
    EMetric m_snapshotMetric = EMetric::Live; // what m_nodes was built with (the header may switch m_metric mid-render)

    // churn-rate sampling, every prepare, so switching to Churn shows warm data
    oc::unordered_map<const MemScopeNode*, RateState> m_rates;
    double m_lastRateSampleSec = -1.0;
    double m_rateDt = 0.0;    // last folded sample interval
    float m_rateAlpha = 0.0f; // EMA blend factor for this frame's instantaneous rates
    bool m_rateFold = false;  // fold this frame's deltas (false = reseed/freeze: tracking off or long gap)

    // pointer-map health line: EMA rates of the tracker's cumulative map counters (same window as above)
    MemoryTracker::MapStats m_lastMapStats;
    bool m_mapStatsSeeded = false;
    float m_allocsPerSec = 0.0f;
    float m_freesPerSec = 0.0f;
    float m_lockSpinsPerSec = 0.0f;

    // VRAM snapshot; the names stay valid until the next prepare
    oc::vector<VramEntry> m_vramEntries;
    oc::vector<char> m_vramNames;
    uint64 m_vramUsed = 0;
    uint64 m_vramReserved = 0;
    uint64 m_vramBudget = 0;
    uint64 m_vramDriverUsage = 0;

    // per-frame draw state
    uint32 m_hoveredNode = UINT32_MAX;
    uint32 m_clickedZoom = UINT32_MAX; // snapshot index to zoom to at the end of render
    bool m_canvasHovered = false;
};
