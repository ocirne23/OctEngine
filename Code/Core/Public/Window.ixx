export module Core.Window;

import Core;
import Core.glm;
import Core.SDL;

export import Core.fwd;

// The window thread. It creates the window (Win32 binds an HWND's message queue to its creator) and owns the OS
// message pump for the process lifetime. Engine code uses requestPump / waitPumpDone / lockEvents, and
// runOnWindowThread for window-affine SDL calls. Full design: Input's CONTEXT.md.
export OC_FWD_ATTACH class Window
{
public:

    Window() = default;
    ~Window(); // stops + joins the thread (the window is destroyed ON it)
    Window(const Window&) = delete;
    Window(const Window&&) = delete;
    Window& operator=(const Window&) = delete;
    Window& operator=(const Window&&) = delete;

    // Spawns the thread and blocks until the window exists. fullscreen = borderless at the desktop size (size ignored).
    bool initialize(oc::string_view windowTitle, glm::ivec2 pos, glm::ivec2 size, bool fullscreen = false);

    // Engine main thread, once per frame.
    void requestPump();
    void waitPumpDone();
    // The pumped event buffer, under its lock. lockEvents() does not drain: clear it when processed.
    oc::vector<SDL_Event>& lockEvents() { m_eventMutex.lock(); return m_events; }
    void unlockEvents() { m_eventMutex.unlock(); }

    // Runs at the next pump. wait = true blocks, so use it at init time only: it can stall behind a helped job.
    void runOnWindowThread(oc::function<void()> op, bool wait = false);

    // Idle hook between pumps (App wires the job system's High-priority helper). wait() MUST re-check wakeNow(user)
    // after announcing the sleep, or a pump request racing the park is lost. wake() runs on main.
    using IdleWaitFunc = oc::function<void(bool (*wakeNow)(const void*), const void* user)>;
    void setIdleWork(oc::function<bool()> work, IdleWaitFunc wait, oc::function<void()> wake);

    void* getWindowHandle() const { return m_windowHandle; }
    void setTitle(oc::string_view title); // queued op
    // Relative mouse mode (queued op). The caller sends only the edges.
    void setRelativeMouseMode(bool enabled);
    void getWindowSize(glm::ivec2& size) const;
    // Refresh rate in Hz; 0 = unknown.
    float getDisplayRefreshHz() const { return m_displayRefreshHz.load(oc::memory_order_relaxed); }

private:

    void threadMain(oc::string title, glm::ivec2 size, bool fullscreen);
    void servePump();
    void queryDisplayRefresh(); // window thread only

    void* m_windowHandle = nullptr;
    std::thread m_thread;
    oc::atomic<uint32> m_pumpRequested = 0; // epochs: requested > served = a pump is due
    oc::atomic<uint32> m_pumpServed = 0;
    oc::atomic<bool> m_running = false;
    oc::atomic<float> m_displayRefreshHz = 0.0f;
    oc::atomic<bool> m_ready = false;       // window created (or failed); initialize() waits on it
    std::mutex m_eventMutex;
    oc::vector<SDL_Event> m_events;
    std::mutex m_opMutex;
    oc::vector<oc::function<void()>> m_ops;
    oc::atomic<uint32> m_opsDone = 0;
    oc::function<bool()> m_idleWork;        // window thread only
    IdleWaitFunc m_idleWait;                // window thread only
    oc::function<void()> m_wakeIdle;        // main thread only
};
