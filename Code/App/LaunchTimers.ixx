export module App.LaunchTimers;

import Core;
import Core.Log;
import Core.Time;

import App.Session;
import File;
import Game;
import RendererVK;

// --vram-dump <path>: every live GPU allocation, largest first, with totals. Main thread, at the quit timer.
void writeVramDump(const oc::string& path)
{
    struct Entry { oc::string name; uint64 bytes; bool image; bool deviceLocal; oc::string detail; };
    oc::vector<Entry> entries;
    Globals::rendererVK.forEachGpuAllocation(+[](void* ctx, const GpuAllocationInfo& info)
    {
        char format[64] = "";
        if (info.image)
            Renderer::gpuEnumName(GpuEnum::Format, info.format, format, sizeof(format));
        const oc::string detail = info.image
            ? oc::format("{} {}x{}x{} mips {} layers {}", format, info.width, info.height, info.depth, info.mips, info.layers)
            : oc::format("buffer {} B", info.bufferSize);
        static_cast<oc::vector<Entry>*>(ctx)->push_back({ info.name ? oc::string(info.name) : oc::string("<unnamed>"), info.bytes, info.image,
            info.deviceLocal, detail });
    }, &entries);
    oc::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.bytes > b.bytes; });

    uint64 total = 0, local = 0;
    oc::vector<oc::pair<oc::string, uint64>> groups;
    for (const Entry& e : entries)
    {
        total += e.bytes;
        if (e.deviceLocal)
            local += e.bytes;
        const size_t cut = e.name.find_first_of("/\\.");
        const oc::string group = cut == oc::string::npos ? e.name : e.name.substr(0, cut);
        auto it = oc::find_if(groups.begin(), groups.end(), [&](const auto& g) { return g.first == group; });
        if (it == groups.end())
            groups.push_back({ group, e.bytes });
        else
            it->second += e.bytes;
    }
    oc::sort(groups.begin(), groups.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

    constexpr double MB = 1.0 / (1024.0 * 1024.0);
    oc::string out = oc::format("VRAM: {} allocations, {:.1f} MB ({:.1f} MB device-local)\n\n== By top-level name ==\n",
        entries.size(), (double)total * MB, (double)local * MB);
    for (const auto& g : groups)
        out += oc::format("{:10.2f} MB  {}\n", (double)g.second * MB, g.first);
    out += "\n== Allocations ==\n";
    for (const Entry& e : entries)
        out += oc::format("{:10.2f} MB  {}{}  {}\n", (double)e.bytes * MB, e.deviceLocal ? "" : "(host) ", e.name, e.detail);
    if (FileSystem::writeFileStr(path, out, /*allowMainThread*/ true))
        Log::info(oc::format("VRAM dump: {}", path));
}

// The command line's timed actions: --scenario, --profile-after, --screenshot-after, --screenshot-at, --fly, --quit-after
// (and its --vram-dump). Main makes it right before the loop: the delays count from there. It must outlive the loop and
// never move (the timers register their own addresses).
export class LaunchTimers
{
public:
    LaunchTimers(const LaunchOptions& options, Session& session)
    {
        const bool headless = options.headlessServer();
        if (options.scenario)
            m_scenario.emplace(delay(options.scenarioAtSec), [&options, &session](Timer&) {
                    if (GameMatch* game = session.game(); game && game->enabled())
                    {
                        FileSystem::AllowMainThreadIO scenarioIo;
                        game->runScenario(options.scenarioSave == "default" ? oc::string_view() : oc::string_view(options.scenarioSave));
                    }
                    else
                        Log::warning("--scenario needs --game");
                    return Timer::DONE;
                });
        // --profile-after: the mean over the last --profile-seconds before it (updateCapture runs every frame).
        if (options.profileAfterSec > 0.0)
        {
            m_profileCapture.emplace(delay(oc::max(options.profileAfterSec - options.profileSeconds, 0.0)), [&options](Timer&) {
                    Globals::profiler.beginCapture(options.profileOptions.perWorkerTrees);
                    return Timer::DONE;
                });
            m_profileDump.emplace(delay(options.profileAfterSec), [&options](Timer&) {
                    Globals::profiler.writeCapture(options.profileOutPath, options.profileOptions);
                    return Timer::DONE;
                });
        }
        if (!headless)
        {
            if (options.screenshotAfterSec > 0.0)
                m_screenshots.push_back(screenshot(options.screenshotAfterSec, options.screenshotOutPath));
            for (const oc::pair<double, oc::string>& shot : options.screenshotsAt)
                m_screenshots.push_back(screenshot(shot.first, shot.second));
        }
        if (options.cameraFly)
            m_fly.emplace(delay(options.cameraFly->startSec), [&session](Timer&) {
                    session.startCameraFly();
                    return Timer::DONE;
                });
        if (options.quitAfterSec > 0.0)
            m_quit.emplace(delay(options.quitAfterSec), [&options, headless](Timer&) {
                    if (!options.vramDumpPath.empty() && !headless)
                        writeVramDump(options.vramDumpPath);
                    g_running = false;
                    return Timer::DONE;
                });
    }

    LaunchTimers(const LaunchTimers&) = delete;
    LaunchTimers& operator=(const LaunchTimers&) = delete;

private:
    static Clock::duration delay(double sec)
    {
        return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(oc::max(sec, 0.001)));
    }

    static oc::unique_ptr<Timer> screenshot(double sec, oc::string path)
    {
        return oc::make_unique<Timer>(delay(sec), [path = oc::move(path)](Timer&) {
                Globals::rendererVK.requestScreenshot(path);
                return Timer::DONE;
            });
    }

    oc::optional<Timer> m_scenario;
    oc::optional<Timer> m_profileCapture;
    oc::optional<Timer> m_profileDump;
    oc::vector<oc::unique_ptr<Timer>> m_screenshots; // --screenshot-after and every --screenshot-at
    oc::optional<Timer> m_fly;
    oc::optional<Timer> m_quit;
};
