module;

#include <intrin.h> // _mm_pause for waitPumpDone's spin

module Core.Window;

import Core;
import Core.SDL;
import Core.Profiler;
import Core.Windows; // timeBeginPeriod (real 1 ms sleeps for the frame limiter)

OC_FWD_ATTACH_BEGIN

Window::~Window()
{
    if (!m_running.load(oc::memory_order_relaxed))
        return;
    m_running.store(false, oc::memory_order_release);
    requestPump();
    m_thread.join();
    m_windowHandle = nullptr;
}

bool Window::initialize(oc::string_view windowTitle, glm::ivec2 pos, glm::ivec2 size, bool fullscreen)
{
    ProfileScope scope("Window::initialize", EProfileCategory::Core);
    (void)pos;
    m_running.store(true, oc::memory_order_relaxed);
    m_thread = std::thread(&Window::threadMain, this, oc::string(windowTitle), size, fullscreen);
    m_ready.wait(false, oc::memory_order_acquire);
    return m_windowHandle != nullptr;
}

void Window::threadMain(oc::string title, glm::ivec2 size, bool fullscreen)
{
    // Register the profiler track first: ProfileScopes run on this thread.
    Globals::profiler.registerThread("Window", Profiler::SORT_KEY_BACKGROUND);
    timeBeginPeriod(1); // process-wide: the frame limiter's Sleep(1) steps are real milliseconds

    // SDL_Init(SDL_INIT_VIDEO) must run here: this thread is then the legal owner of the window and its SDL calls.
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
        printf("SDL_Init Error: %s\n", SDL_GetError());
    // SDL3: FULLSCREEN with no display mode set = borderless at the desktop size.
    m_windowHandle = SDL_CreateWindow(title.c_str(), size.x, size.y, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | (fullscreen ? SDL_WINDOW_FULLSCREEN : 0u));
    if (m_windowHandle == nullptr)
        printf("SDL_CreateWindow Error: %s\n", SDL_GetError());
    else
    {
        SDL_SetWindowMinimumSize((SDL_Window*)m_windowHandle, 480, 360);
        queryDisplayRefresh();
    }
    m_ready.store(true, oc::memory_order_release);
    m_ready.notify_all();

    while (m_running.load(oc::memory_order_acquire))
    {
        if (int32(m_pumpRequested.load(oc::memory_order_acquire) - m_pumpServed.load(oc::memory_order_relaxed)) > 0)
        {
            servePump();
            continue;
        }
        // Between pumps: help the job system, High priority only (a long job would delay the next pump).
        if (m_idleWork && m_idleWork())
            continue;
        if (m_idleWait)
        {
            // Park in the job system's helper eventcount. The pump check is re-run inside the park:
            // a request that landed just before the park would otherwise be a lost wake.
            m_idleWait([](const void* self)
            {
                const Window& w = *static_cast<const Window*>(self);
                return int32(w.m_pumpRequested.load(oc::memory_order_acquire) - w.m_pumpServed.load(oc::memory_order_relaxed)) > 0;
            }, this);
            continue;
        }
        // No hooks wired yet (pre-jobSystem init): park on the pump epoch alone.
        const uint32 seen = m_pumpRequested.load(oc::memory_order_acquire);
        if (int32(seen - m_pumpServed.load(oc::memory_order_relaxed)) > 0)
            continue;
        m_pumpRequested.wait(seen, oc::memory_order_acquire);
    }

    if (m_windowHandle != nullptr)
        SDL_DestroyWindow((SDL_Window*)m_windowHandle);
    timeEndPeriod(1);
}

void Window::servePump()
{
    // One serve can cover several requests, so the served epoch snaps to the observed request epoch (+1 would deadlock).
    const uint32 target = m_pumpRequested.load(oc::memory_order_acquire);
    {
        oc::vector<oc::function<void()>> ops;
        {
            const std::lock_guard<std::mutex> lock(m_opMutex);
            ops.swap(m_ops);
        }
        for (const oc::function<void()>& op : ops)
            op();
        if (!ops.empty())
        {
            m_opsDone.fetch_add(uint32(ops.size()), oc::memory_order_release);
            m_opsDone.notify_all();
        }
    }
    {
        ProfileScope pumpScope("Event pump", EProfileCategory::Input);
        SDL_PumpEvents();
        SDL_Event evt;
        const std::lock_guard<std::mutex> lock(m_eventMutex);
        while (SDL_PollEvent(&evt))
        {
            if (evt.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || evt.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED)
                queryDisplayRefresh();
            m_events.push_back(evt);
        }
    }
    m_pumpServed.store(target, oc::memory_order_release); // no notify: waitPumpDone spins
}

void Window::queryDisplayRefresh()
{
    float hz = 0.0f;
    if (const SDL_DisplayID display = SDL_GetDisplayForWindow((SDL_Window*)m_windowHandle))
        if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display))
            hz = mode->refresh_rate;
    m_displayRefreshHz.store(hz, oc::memory_order_relaxed);
}

void Window::requestPump()
{
    m_pumpRequested.fetch_add(1, oc::memory_order_release);
    m_pumpRequested.notify_all();
    if (m_wakeIdle)
        m_wakeIdle();
}

void Window::waitPumpDone()
{
    // Busy wait on purpose: the pump is usually done within microseconds, and a kernel wait costs as much as that.
    const uint32 target = m_pumpRequested.load(oc::memory_order_acquire);
    while (int32(target - m_pumpServed.load(oc::memory_order_acquire)) > 0)
        _mm_pause();
}

void Window::runOnWindowThread(oc::function<void()> op, bool wait)
{
    uint32 doneTarget;
    {
        const std::lock_guard<std::mutex> lock(m_opMutex);
        m_ops.push_back(oc::move(op));
        doneTarget = m_opsDone.load(oc::memory_order_relaxed) + uint32(m_ops.size());
    }
    if (!wait)
        return;
    requestPump();
    uint32 done = m_opsDone.load(oc::memory_order_acquire);
    while (int32(doneTarget - done) > 0)
    {
        m_opsDone.wait(done, oc::memory_order_acquire);
        done = m_opsDone.load(oc::memory_order_acquire);
    }
}

void Window::setIdleWork(oc::function<bool()> work, IdleWaitFunc wait, oc::function<void()> wake)
{
    m_wakeIdle = oc::move(wake);
    runOnWindowThread([this, w = oc::move(work), p = oc::move(wait)]() mutable
    {
        m_idleWork = oc::move(w);
        m_idleWait = oc::move(p);
    }, true);
}

void Window::setTitle(oc::string_view title)
{
    runOnWindowThread([this, t = oc::string(title)] { SDL_SetWindowTitle((SDL_Window*)m_windowHandle, t.c_str()); });
}

void Window::setRelativeMouseMode(bool enabled)
{
    runOnWindowThread([this, enabled] { SDL_SetWindowRelativeMouseMode((SDL_Window*)m_windowHandle, enabled); });
}

void Window::getWindowSize(glm::ivec2& size) const
{
    SDL_GetWindowSizeInPixels((SDL_Window*)m_windowHandle, &size.x, &size.y);
}

OC_FWD_ATTACH_END
