module;

#include <intrin.h> // __rdtsc for the inline scope hot path
#include <cstdint>

export module Core.Profiler;

// Core.OcSTL, not Core: Core.ixx re-exports this module.
import Core.OcSTL;

// Category of a scope. Wait = parked or blocked time.
export enum class EProfileCategory : uint8_t
{
    App, Core, Entity, Script, Animation, Physics, Audio, Particle, Force, Spatial,
    Threading, Procedural, Network, File, Renderer, GPU, UI, Input, Game, Wait, Other,
    Count
};

export constexpr const char* profileCategoryName(EProfileCategory category)
{
    constexpr const char* names[(uint32_t)EProfileCategory::Count] = {
        "App", "Core", "Entity", "Script", "Animation", "Physics", "Audio", "Particle", "Force", "Spatial",
        "Threading", "Procedural", "Network", "File", "Renderer", "GPU", "UI", "Input", "Game", "Wait", "Other",
    };
    return names[(uint32_t)category];
}

// Packed ABGR (ImU32 layout).
export constexpr uint32_t profileCategoryColor(EProfileCategory category)
{
    constexpr uint32_t colors[(uint32_t)EProfileCategory::Count] = {
        0xFFB0B0B0,
        0xFF505050,
        0xFF3C96E8,
        0xFFE86BA4,
        0xFFB46BE8,
        0xFF5B5BE8,
        0xFFB4C83C,
        0xFF3CD4E8,
        0xFFE8B446,
        0xFF64C864,
        0xFF2878C8,
        0xFF46B4A0,
        0xFFE8785A,
        0xFF5080A0,
        0xFFDCA050,
        0xFF78DC46,
        0xFFC850C8,
        0xFF50DC8C,
        0xFF40A0F0,
        0xFF706860,
        0xFF909090,
    };
    return colors[(uint32_t)category];
}

// One completed scope, written at scope exit (records are ordered by END time). name must be a string literal.
export struct ProfileRecord
{
    uint64_t start = 0; // profiler ticks (Profiler::tick domain)
    uint64_t end = 0;
    const char* name = nullptr;
    uint16_t depth = 0;
    uint8_t category = 0; // EProfileCategory
    uint8_t _pad0 = 0;
    uint32_t _pad1 = 0;
};
static_assert(sizeof(ProfileRecord) == 32);

// Pause freezes the recorded data: while set, ring pushes and frame marks drop. Scope bookkeeping keeps running.
export inline oc::atomic<bool> g_profilerPaused = false;

// Single-writer, many-reader ring of ProfileRecords. A track is never written by two threads at once.
export class ProfileTrack final
{
public:
    // Default 1 MiB per track; capacity is a power of two.
    static constexpr uint32_t CAPACITY = 1 << 15;

    void initialize(const char* name, uint32_t threadId, uint32_t sortKey, uint32_t capacity = CAPACITY)
    {
        assert((capacity & (capacity - 1)) == 0 && "ProfileTrack capacity must be a power of two");
        m_capacity = capacity;
        m_records = oc::make_unique<ProfileRecord[]>(capacity);
        setName(name);
        m_threadId = threadId;
        m_sortKey = sortKey;
    }

    void push(uint64_t start, uint64_t end, const char* name, uint16_t depth, EProfileCategory category)
    {
        if (g_profilerPaused.load(oc::memory_order_relaxed)) [[unlikely]]
            return;
        const uint64_t idx = m_cursor.load(oc::memory_order_relaxed);
        ProfileRecord& record = m_records[idx & (m_capacity - 1)];
        record.start = start;
        record.end = end;
        record.name = name;
        record.depth = depth;
        record.category = (uint8_t)category;
        m_cursor.store(idx + 1, oc::memory_order_release);
    }

    void setName(const char* name)
    {
        uint32_t i = 0;
        for (; name[i] != 0 && i < sizeof(m_name) - 1; ++i)
            m_name[i] = name[i];
        m_name[i] = 0;
    }
    void setSortKey(uint32_t sortKey) { m_sortKey = sortKey; }

    const char* getName() const { return m_name; }
    uint32_t getThreadId() const { return m_threadId; }
    uint32_t getSortKey() const { return m_sortKey; }
    uint64_t getCursor() const { return m_cursor.load(oc::memory_order_acquire); }
    uint32_t getCapacity() const { return m_capacity; }
    const ProfileRecord& getRecord(uint64_t absIdx) const { return m_records[absIdx & (m_capacity - 1)]; }

    uint32_t m_openDepth = 0; // owner thread only

    // The open scope stack, owner thread only. The Memory hook reads it to attribute allocations. Entries past
    // MAX_OPEN_DEPTH are timed but not attributable and cannot migrate with a parked fiber.
    static constexpr uint32_t MAX_OPEN_DEPTH = 32;
    const char* m_openNames[MAX_OPEN_DEPTH] = {};
    uint8_t m_openCategories[MAX_OPEN_DEPTH] = {};
    uint64_t m_openStarts[MAX_OPEN_DEPTH] = {};

private:

    oc::unique_ptr<ProfileRecord[]> m_records;
    uint32_t m_capacity = CAPACITY;
    oc::atomic<uint64_t> m_cursor = 0;
    char m_name[48] = {};
    uint32_t m_threadId = 0;
    uint32_t m_sortKey = 2; // display order: Profiler::SORT_KEY_* (main, GPU, workers by index, lazy threads last)
};

// Open-scope stack a parked fiber carries between threads (see Profiler::suspendScopes).
export struct ProfileScopeStack
{
    const char* names[ProfileTrack::MAX_OPEN_DEPTH] = {};
    uint8_t categories[ProfileTrack::MAX_OPEN_DEPTH] = {};
    uint32_t depth = 0;
};

// What Profiler::buildReport aggregates. Frames are the last completed frames, clamped to FRAME_HISTORY and to the
// stretch since the last pause gap.
export struct ProfileReportOptions
{
    uint32_t frames = 256;         // frames to aggregate (per-frame figures divide by the count actually covered)
    double minMsPerFrame = 0.0025;   // tree/flat rows below this fold into a "(+N more)" line
    uint32_t maxChildren = 24;     // tree: children printed per node (the rest fold)
    uint32_t maxDepth = 14;        // tree: deepest level printed
    uint32_t flatRows = 30;        // flat per-track table rows
    uint32_t topRows = 40;         // global "top self time" rows
    bool perWorkerTrees = false;   // false: all JobWorker tracks merge into one "Workers (merged)" tree
};

// Global CPU (+ GPU track) profiler. Per-thread lock-free rings. All read APIs are main-thread.
struct ProfileReportState; // a report's aggregate (Profiler.cpp)

export class Profiler final
{
public:
    static constexpr uint32_t MAX_TRACKS = 64;
    static constexpr uint32_t FRAME_HISTORY = 512;

    // Constructed at static init, right after the allocator: registers the calling thread as "Main".
    Profiler();
    ~Profiler();

    void endFrame();   // once per frame, after present

    // Resuming lays down a gap pseudo-frame so the paused time does not pollute the next real frame.
    void setPaused(bool paused);
    bool isPaused() const { return g_profilerPaused.load(oc::memory_order_relaxed); }

    // Call FIRST in main(). Closes the "Static init" scope the constructor opened.
    void endStaticInit();

    // ---- Fiber scope migration ----
    // Called by the JobSystem around every fiber park/resume. Open scopes move with the fiber to its next thread.
    // suspendScopes runs on the parking thread before the switch; resumeScopes runs on the resuming thread.
    void suspendScopes(ProfileScopeStack& out, uint32_t baseDepth);
    uint32_t resumeScopes(const ProfileScopeStack& saved);

    static uint64_t tick() { return __rdtsc(); }

    // The calling thread's track, or nullptr if it never registered. There is no lazy fallback.
    ProfileTrack* threadTrack();

    // Call at THREAD STARTUP on every thread that profiles. Renames in place if already registered.
    // Returns nullptr past MAX_TRACKS; the pointer is stable for the process lifetime. capacity is a power of two.
    ProfileTrack* registerThread(const char* name, uint32_t sortKey = SORT_KEY_WORKER, uint32_t capacity = ProfileTrack::CAPACITY);

    static constexpr uint32_t SORT_KEY_MAIN = 0;
    static constexpr uint32_t SORT_KEY_NAMED = 1;        // GPU track
    static constexpr uint32_t SORT_KEY_WORKER = 2;       // + worker index
    static constexpr uint32_t SORT_KEY_BACKGROUND = 100; // + offset: service threads (streamers, timer, loaders)

    // A track not bound to a thread (the GPU timeline). Push from ONE thread, in end-time order.
    ProfileTrack* createNamedTrack(const char* name, uint32_t sortKey = 1);

    // ---- Clock conversions (valid after initialize) ----
    double getMsPerTick() const { return m_msPerTick; }
    double getTicksPerMs() const { return m_ticksPerMs; }
    uint64_t ticksFromQpc(uint64_t qpc) const // maps a QueryPerformanceCounter value into tick() domain
    {
        return m_tickAnchor + (int64_t)((double)((int64_t)qpc - (int64_t)m_qpcAnchor) * m_ticksPerQpc);
    }

    // ---- Frame history (main thread) ----
    uint64_t getFrameCount() const { return m_frameCount; } // completed endFrame calls
    uint64_t getFrameMark(uint64_t frameIdx) const { return m_frameMarks[frameIdx % FRAME_HISTORY]; } // tick at END of frame frameIdx
    // True for the pseudo-frame spanning a pause (laid down by setPaused(false)): its duration is
    // the paused wall time, not a real frame - the panel excludes it from scaling/selection.
    bool isFrameGap(uint64_t frameIdx) const { return m_frameIsGap[frameIdx % FRAME_HISTORY] != 0; }

    // ---- Track reading (main thread) ----
    uint32_t getNumTracks() const { return m_numTracks.load(oc::memory_order_acquire); }
    const ProfileTrack& getTrack(uint32_t idx) const { return m_tracks[idx]; }

    // Copies records overlapping [tMin, tMax]. Returns false (out cleared) if the writer lapped the ring mid-copy.
    bool snapshotTrack(uint32_t trackIdx, uint64_t tMin, uint64_t tMax, oc::vector<ProfileRecord>& out) const;

    // Plain-text report over the last completed frames. Core does no IO: the caller writes the string.
    oc::string buildReport(const ProfileReportOptions& options = {}) const;

    // The writer is injected from main (Core cannot touch the disk). writeReport is false when none is installed or the write fails.
    using ReportWriterFn = oc::function<bool(const oc::string& path, const oc::string& report)>;
    void setReportWriter(ReportWriterFn writer) { m_reportWriter = oc::move(writer); }
    bool writeReport(const oc::string& path, const ProfileReportOptions& options = {}) const
    {
        return m_reportWriter ? m_reportWriter(path, buildReport(options)) : false;
    }

    // A report over a stretch longer than the rings hold. updateCapture runs once per frame after endFrame.
    void beginCapture(bool perWorkerTrees = false);
    bool isCapturing() const { return m_capture != nullptr; }
    void updateCapture();
    oc::string finishCapture(const ProfileReportOptions& options = {});
    bool writeCapture(const oc::string& path, const ProfileReportOptions& options = {})
    {
        return m_reportWriter ? m_reportWriter(path, finishCapture(options)) : false;
    }

private:
    ReportWriterFn m_reportWriter;
    oc::unique_ptr<ProfileReportState> m_capture;
    void addReportFrames(ProfileReportState& state, uint64_t firstFrame, uint64_t lastFrame) const;
    oc::string printReport(const ProfileReportState& state, const ProfileReportOptions& options) const;

    void initialize();
    // bindThread: sets the calling thread's track before its ring allocates.
    ProfileTrack* registerTrack(const char* name, uint32_t threadId, uint32_t sortKey, uint32_t capacity, bool bindThread);

    // Inline storage: the track exists before any allocation on the thread.
    oc::array<ProfileTrack, MAX_TRACKS> m_tracks;
    oc::atomic<uint32_t> m_numTracks = 0;
    oc::atomic<uint32_t> m_registerLock = 0; // registration-only spinlock

    oc::array<uint64_t, FRAME_HISTORY> m_frameMarks = {};
    oc::array<uint8_t, FRAME_HISTORY> m_frameIsGap = {}; // parallel to m_frameMarks, see isFrameGap
    uint64_t m_frameCount = 0;
    uint64_t m_staticInitStart = 0; // "Static init" scope open since the constructor; 0 once closed

    // rdtsc <-> QPC calibration, re-anchored every endFrame.
    double m_msPerTick = 0.0;
    double m_ticksPerMs = 0.0;
    double m_ticksPerQpc = 0.0;
    uint64_t m_qpcFreq = 0;
    uint64_t m_tickAnchor = 0;
    uint64_t m_qpcAnchor = 0;
    uint64_t m_tickAnchor0 = 0;
    uint64_t m_qpcAnchor0 = 0;
};

// Constructed after the allocator, so a ProfileScope in any later global's initializer is valid.
OC_INIT_SEG(OC_SEG_CORE_PROFILER)
export namespace Globals
{
    Profiler profiler;
}

// RAII scope marker. name MUST be a string literal (stored by pointer). The thread must have called registerThread.
// May span a JobSystem wait: the scope caches NO track pointer, since the fiber can resume on another thread.
export class ProfileScope final
{
public:
    ProfileScope(const char* name, EProfileCategory category)
    {
        ProfileTrack* track = Globals::profiler.threadTrack(); // never null: every thread registers at startup
        assert(track != nullptr && "ProfileScope on an unregistered thread - call Globals::profiler.registerThread() at thread startup");
        m_name = name;
        m_category = category;
        m_start = Profiler::tick();
        const uint32_t depth = track->m_openDepth++;
        if (depth < ProfileTrack::MAX_OPEN_DEPTH)
        {
            track->m_openNames[depth] = name;
            track->m_openCategories[depth] = (uint8_t)category;
            track->m_openStarts[depth] = m_start;
        }
    }
    // Ends the scope early. The destructor is then a no-op.
    void stop()
    {
        if (m_name == nullptr)
            return;
        const uint64_t end = Profiler::tick();
        ProfileTrack* track = Globals::profiler.threadTrack(); // re-fetched: the fiber may have migrated threads since construction
        const uint32_t depth = --track->m_openDepth;
        assert(depth >= ProfileTrack::MAX_OPEN_DEPTH || track->m_openNames[depth] == m_name && "unbalanced ProfileScope nesting");
        // The track's start, not m_start: a resume rewrote it, so this record covers only the
        // segment since the last resume. Beyond MAX_OPEN_DEPTH there is no slot - fall back to the
        // construction tick (such scopes cannot migrate; see suspendScopes' assert).
        const uint64_t start = depth < ProfileTrack::MAX_OPEN_DEPTH ? track->m_openStarts[depth] : m_start;
        track->push(start, end, m_name, (uint16_t)depth, m_category);
        m_name = nullptr;
    }
    ~ProfileScope() { stop(); }
    ProfileScope(const ProfileScope&) = delete;
    ProfileScope& operator=(const ProfileScope&) = delete;

private:

    const char* m_name;
    uint64_t m_start;
    EProfileCategory m_category;
};
