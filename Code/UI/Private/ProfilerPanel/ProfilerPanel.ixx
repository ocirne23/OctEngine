export module UI:ProfilerPanel;

import Core;

// The Profiler window. A READER of Globals::profiler: pausing freezes the panel's snapshot, recording continues.
// prepare() is the data work (no ImGui, run on a job by UI::prepare); render() is the ImGui phase and reads what prepare built.
export class ProfilerPanel
{
public:
    void prepare(); // worker-safe, no ImGui
    void render();

private:

    struct TrackView
    {
        uint32 trackIdx = 0;
        uint32 sortKey = 0;
        const char* name = nullptr; // points at the ProfileTrack's stable name storage
        uint32 maxDepth = 0;
        double busyMs = 0.0;
        oc::vector<ProfileRecord> records;
    };
    struct StatsRow
    {
        const char* name = nullptr;
        uint8 category = 0;
        uint32 calls = 0;
        double totalMs = 0.0;
        double selfMs = 0.0;
    };
    struct SmoothedRow
    {
        double totalMs = 0.0;
        double selfMs = 0.0;
        double calls = 0.0;
        uint64 lastFrame = 0;
    };

    void refresh();
    void selectFrame(uint64 frameIdx);
    void snapshotTracks();
    void aggregateStats();
    // Adds one track's records in [windowStart, windowEnd] to m_statsRows. Records must be sorted by (start, depth).
    void accumulateStats(const oc::vector<ProfileRecord>& records, uint64 windowStart, uint64 windowEnd,
        oc::unordered_map<const char*, uint32>& rowByName);
    void drawToolbar();
    void drawFrameGraph();
    void drawTimeline();
    void drawStatsTable();

    bool m_prepared = false;     // prepare() ran for this UI frame (render clears it)
    bool m_statsVisible = false; // the Stats tab was open last frame - only then aggregate

    // ---- auto pause ----
    bool m_autoPause = false;
    float m_autoPauseMs = 33.4f;
    uint64 m_autoPauseChecked = 0; // newest frame index already tested; reset on enable/resume

    // ---- uncapped fps (see Profiling.md) ----
    double m_uncappedMainMs = 0.0;
    double m_uncappedGpuMs = 0.0;
    double m_uncappedEmaMs = 0.0;
    uint64 m_uncappedEmaFrame = 0;       // frame the EMA was last fed

    // ---- displayed window ----
    bool m_paused = false;
    uint64 m_displayedFrame = 0;
    uint64 m_windowStart = 0;            // ticks. Stats aggregate exactly this window.
    uint64 m_windowEnd = 0;
    uint64 m_snapshotStart = 0;          // ticks. Frame window expanded by the view; snapshotTracks copies this range.
    uint64 m_snapshotEnd = 0;
    oc::vector<TrackView> m_tracks;
    oc::vector<TrackView> m_trackScratch; // one slot per profiler track: the parallel snapshot's targets

    // ---- timeline view state (ms relative to m_windowStart) ----
    double m_viewMin = 0.0;
    double m_viewMax = 16.0;
    bool m_userView = false;             // user zoomed/panned; stop auto-fitting
    oc::unordered_map<uint32, bool> m_collapsed; // per trackIdx
    oc::unordered_map<uint32, uint32> m_trackMaxDepth; // per trackIdx, monotonic: lane count stays constant (Profiling.md)

    // ---- stats state ----
    int m_trackFilter = -1;              // index into m_tracks, -1 = all
    bool m_smooth = true;
    char m_nameFilter[96] = {};
    oc::unordered_map<const char*, SmoothedRow> m_smoothed;
    float m_smoothSec = 0.33f;                      // the "Smooth" window in seconds (UI CONTEXT)
    oc::vector<StatsRow> m_pausedMeanRows;          // cached per shown frame + track filter + window; before the name filter
    uint64 m_pausedMeanFrame = UINT64_MAX;          // the shown frame it was built for (UINT64_MAX = none)
    int m_pausedMeanTrackFilter = -2;
    float m_pausedMeanSec = -1.0f;
    uint32 m_pausedMeanFrameCount = 0;              // frames it averages (fewer at the history's start or a pause gap)

    // scratch, persistent to avoid per-frame allocation
    oc::vector<StatsRow> m_statsRows;
    oc::vector<uint64> m_childSumScratch;
    oc::vector<ProfileRecord> m_statsRecordScratch; // the paused mean's per-track snapshot
};
