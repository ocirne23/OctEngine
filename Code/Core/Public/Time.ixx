export module Core.Time;

import Core;
import Core.Window;

// The "Time" tweaks. The instance is Globals::settings.time, bound by main with bindSettings.
export struct TimeSettings
{
    int   maxFps = 0;            // 0 = uncapped
    int   inactiveMaxFps = 30;   // 0 = no extra cap when unfocused
    float busyWaitMs = 2.5f;
    bool  stableFrameTime = true;
    bool  paused = false;        // see Time::setPaused: freezes the SIM clock, never the real one
    float pumpLeadMs = 2.0f;
};

export OC_FWD_ATTACH class Timer;
export OC_FWD_ATTACH class Time
{
public:

    // Main calls this once, before the loop. The current pause carries over.
    void bindSettings(TimeSettings& settings)
    {
        settings.paused = m_settings->paused;
        m_settings = &settings;
    }

    void update() { update(Clock::now()); }
    // `now` may be an attributed frame start, not the wall clock (see RendererVK/Frame.md, Stable frame time).
    void update(Clock::time_point now)
    {
        m_currentTime = now;
        m_deltaSec = std::chrono::duration<double>(m_currentTime - m_lastTime).count();
        m_elapsedSec = std::chrono::duration<double>(m_currentTime - m_startTime).count();
        if (m_settings->paused)
            m_pausedSec += m_deltaSec;
        m_lastTime = m_currentTime;
        processTimers();
    }

    // ONE call at the loop top: fence wait, frame-rate limit, pump kick, next frame's clock (RendererVK/Frame.md).
    // waitFence(timeoutNs) returns true once signaled, false on timeout; UINT64_MAX blocks. Either may be null.
    // displayRefreshHz = 0 when unknown.
    void beginFrame(bool windowFocused, bool vr, bool vsync, float displayRefreshHz, Window* pumpWindow, bool (*waitFence)(uint64 timeoutNs));
    // Frame-rate ceiling on top of the tweaks (0 = none). Not saved, not a tweak. Never applies in VR.
    void setFpsCeiling(int fps) { m_fpsCeiling = fps; }

    double getDeltaSec() const { return m_deltaSec; }
    double getElapsedSec() const { return m_elapsedSec; }
    Clock::time_point getCurrentTime() const { return m_currentTime; }

    // Pause: the REAL clock never stops; simulation reads the SIM pair. A zero dt alone does not stop per-call actions,
    // so the entity pass and script events also gate on isPaused(). The flag flips only on the main thread between frames.
    void setPaused(bool paused) { m_settings->paused = paused; }
    bool isPaused() const { return m_settings->paused; }
    double getSimDeltaSec() const { return m_settings->paused ? 0.0 : m_deltaSec; }
    double getSimElapsedSec() const { return m_elapsedSec - m_pausedSec; }

private:

    friend class Timer;
    static void addTimer(Timer* pTimer);
    static void removeTimer(Timer* pTimer);
    static void processTimers();

private:

    void limitFrameRate(int targetFps);
    void trackRawPeriod();

    Clock::time_point m_currentTime = Clock::now();
    double m_deltaSec = 0.0;
    double m_elapsedSec = 0.0;
    double m_pausedSec = 0.0;

    TimeSettings m_defaultSettings;
    TimeSettings* m_settings = &m_defaultSettings;
    int   m_fpsCeiling = 0;
    double m_framePeriodSec = 1.0 / 60.0;
    double m_minFramePeriodSec = 1.0 / 60.0;
    Clock::time_point m_lastRawFrameStart = Clock::now();

    const Clock::time_point m_startTime = Clock::now();
    Clock::time_point m_lastTime = Clock::now();
};

export namespace Globals
{
    Time time;
}

export OC_FWD_ATTACH class Timer
{
public:

    enum OnTrigger
    {
        REPEAT,
        DONE
    };

    Timer(Clock::duration duration, oc::function<OnTrigger(Timer&)> onTimer = nullptr)
        : m_onTimer(onTimer)
    {
        m_startTime = Globals::time.getCurrentTime();
        m_endTime = m_startTime + duration;
        assert(duration >= std::chrono::milliseconds(1) && "Timer duration < 1ms");
        Globals::time.addTimer(this);
    }

    ~Timer() { if (!m_hasTriggered) Globals::time.removeTimer(this); }

    Timer(const Timer&) = delete;
    Timer(const Timer&&) = delete;

    bool operator<(const Timer& other) const { return m_endTime < other.m_endTime; }
    bool operator>(const Timer& other) const { return m_endTime > other.m_endTime; }

    double getElapsedSec() const
    {
        return std::chrono::duration<double>(Globals::time.getCurrentTime() - m_startTime).count();
    }

    double getRemainingSec() const
    {
        return std::chrono::duration<double>(m_endTime - Globals::time.getCurrentTime()).count();
    }

    bool hasTriggered() const { return m_hasTriggered; }

    void reset(Clock::duration duration)
    {
        if (!m_hasTriggered) Globals::time.removeTimer(this);
        m_startTime = Globals::time.getCurrentTime();
        m_endTime = m_startTime + duration;
        Globals::time.addTimer(this);
    }

    Clock::time_point getStartTime() const { return m_startTime; }
    Clock::time_point getEndTime() const { return m_endTime; }

private:

    friend class Time;
    Clock::time_point m_startTime;
    Clock::time_point m_endTime;
    oc::function<OnTrigger(Timer&)> m_onTimer;
    bool m_hasTriggered = false;
};