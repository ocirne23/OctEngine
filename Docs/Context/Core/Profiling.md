# Profiling: the CPU + GPU scope profiler, its report and `Tools/profile.ps1`

How to add and register profile scopes, how GPU passes are timed, how to take a performance measurement unattended (the text report,
`Tools/profile.ps1`, the game scenario), and what the UI "Profiler" panel shows.

**Code:** `Code/Core/Public/Profiler.ixx` (`Globals::profiler`), `Code/Core/Private/Profiler.cpp`,
`Code/RendererVK/Private/Objects/GpuProfiler.ixx`, `Code/UI/Private/ProfilerPanel/`, `Tools/profile.ps1`.

**See also:** [App's CommandLine.md](../App/CommandLine.md) (every flag), [App's CONTEXT.md](../App/CONTEXT.md) (the report writer),
[Game](../Game/CONTEXT.md) (saves and scenarios), [Memory.md](Memory.md) (allocations by profile scope).

`Core.Profiler` is re-exported from `Core.ixx`. **Its interface must not import Core back** — it imports `Core.OcSTL` (plus
`<intrin.h>` / `<cstdint>` in the GMF).

---

## Measuring: `Tools/profile.ps1`

> **ALWAYS PROFILE `-Config RelWithDebInfo`.** Debug timings are not results; the user rejected them.

```
Tools/profile.ps1 [-Config RelWithDebInfo] [-After 10] [-QuitAfter After+0.5] [-Seconds 5]
                  [-Out Local/profile.txt] [-Game] [-Scenario Scenarios/march-64-units.txt] [-ScenarioAt 1]
                  [-Server] [-Port 27999] [-VSync] [-Fullscreen] [-Workers] [-NoBuild]
                  [-Tweak "..."] [-Tweaks Scenarios/cpu-profile.tweaks]
                  [-Show 80] [-TimeoutSec 300] [-AppArgs "..."]
```

Builds App (`--target App`, unless `-NoBuild`), runs it, waits for the exit (kills it after
`-TimeoutSec`) and prints the first `-Show` lines of the report. **THE loop for Claude to measure →
change → re-measure without looking at the screen.** It always overrides `Time/Max FPS=0`, passes
`--no-vsync` unless `-VSync`, and `--profile-workers` with `-Workers`. `-Out` and `-Tweaks` are
`Assets/`-relative; the `-Tweaks` file goes first, so single `-Tweak` values win over it.

Seconds are formatted InvariantCulture — a Dutch locale would print "10,5".

### GPU work

* **GPU work: `-Fullscreen`** (App `--fullscreen`: a borderless desktop-size window, the editor panels hidden) -
  the user's display is 1440p, and the default 1920x1080 window with docked panels renders a far smaller viewport.
* **Sandbox GPU timings: `-Fullscreen -After 20`** - the terrain + tree streaming has settled by then (a forest view
  reads the same at 20 s and at 45 s). Rendering work is the sandbox (`--sandbox` in `-AppArgs`: with no mode flag
  App opens the main menu; `-Game` is PvP).
* **PIN THE SUN for a GPU comparison:** `-Tweak "Sky/Sun cycle paused=1","Sky/Time of day (h)=13"` (an array
  works when the script is called directly, not through `powershell -File`). The cycle starts before sunrise (5.40 h),
  where the sun moves fast: the shadow draw and every shadow lookup then cost a different amount in each run. Pinned,
  three runs of one build agree within ~0.03 ms on "Static meshes".
* `--camera x y z dx dy dz` (in `-AppArgs`, with `--sandbox`) puts the view where a HUD line reported it.
* **Nothing else may run meanwhile** (no build, no other tool window): a run that shares the machine reads up to 40 %
  slower in single passes ("Shadow draw" 0.97 against 0.68 ms).
* **Run-to-run noise is large:** some runs are ~10-40 % slower in EVERY pass (GPU clock state), and the
  tree-related passes (Static meshes, Far trees, Shadow draw) vary by ~15 % on their own between runs. Run each case
  twice and compare the minimum; for terrain / sky work `-Tweak "Trees/Enabled=0"` removes the tree noise.
* Only ONE `-Tweak` works through `powershell -File` (an array does not parse) - more overrides go in a `-Tweaks` file.

### The game scenario

`--scenario <save|default> [--scenario-at 1]` (needs `--game`).

Script side: `-Scenario` only applies with `-Game`; `""` = none, `"default"` = F10's `Local/gamesave.txt`.
`-Scenario` defaults to `Scenarios/march-64-units.txt`, **which is no longer in `Assets/Scenarios/`** (the
only checked-in save is `coop-base.txt`, a co-op sandbox-world save: add `-AppArgs "--coop"`) — pass `-Scenario`
explicitly. `-Server` = `--server --port 27999`,
so the networking path is live without colliding with a manually running instance on 27888.

It calls `GameMatch::runScenario` on the authority (single player or server):

1. `loadGame(path)`.
2. **Co-op (`--coop`): nothing else** — the session is measured as saved, with no order.
3. PvP: `issueScenarioOrder` RETRIES each update (up to 600) until three things are ready — own-team
   units exist (`NpcSystem::queryAllUnits`, a walk of the World's root list), the enemy Base is in
   `StructureSystem`'s per-frame view (refreshed later in the update), and `navSystem.raster()` is
   published.
4. Then it selects EVERY live own-team unit and issues `moveOrderAt(pointOutsideFootprint(base))` — THE
   RMB move order, so locked targets plus one seeded lane. **The push-out matters: the Base CENTRE is
   blocked cells, where the A\* fails** and every unit's own plan request fails too.

It logs `Scenario: N units ordered to (x, z) after F frames, lane plan queued|NOT queued (no raster yet)`.

---

## The text report

`Profiler::buildReport(ProfileReportOptions)` → `oc::string`. **Core does no IO**, so
`Profiler::writeReport(path, options)` writes it through the writer main injects (`setReportWriter`:
FileSystem with main-thread IO allowed for that one write).

Contents — the last N completed frames, never across a pause gap:

* frame-time percentiles
* per-track busy/wait % over depth-0 scopes
* a global "top self time across CPU tracks" table
* per track, an aggregated CALL TREE: ms/frame inclusive, self, calls/frame, max call; children
  sorted by inclusive, and rows under `minMsPerFrame` folded into "(+N more)"
* a flat by-self table

JobWorker tracks MERGE into one "Workers (merged)" tree, or one each with `perWorkerTrees`. Parent =
the last record one level up that CONTAINS the record, by time. Records are per on-thread SEGMENT, so
a fiber-parked scope counts once per resume. **A "RING LAPPED" note flags a track whose ring no longer
covered the window.**

### Triggers

* **Interactive** — key F7 (the mean over the NEXT `--profile-seconds`, written when they are over), or the panel's
  "Dump" button (the last 256 frames at once: also of a paused history); both write `Assets/Local/profile.txt`.
* **THE WINDOW IS SECONDS, NOT FRAMES** (`--profile-seconds`, default 5): one run's numbers are steady. The rings and the
  frame marks do not hold that long, so the app's dumps use the profiler's CAPTURE (`beginCapture` / `updateCapture` every
  frame after `endFrame` / `writeCapture`): the report's aggregate (`ProfileReportState`) takes the completed frames a
  stretch of 192 at a time. The frame an add runs in carries the add's cost: it is left out. `buildReport` (one stretch:
  the last `ProfileReportOptions::frames`) prints from the same aggregate.
* **Unattended**:

```
App.exe --profile-after <sec> [--profile-seconds S] [--profile-out path] [--profile-workers]
        [--quit-after <sec>] [--no-vsync] [--tweak "Cat/Name=v"] [--tweaks <file>]
```

**TIMES ARE SECONDS of engine time since the loop start** — frame counts would shift with the frame
rate. The report covers the `--profile-seconds` (5) BEFORE `--profile-after` (the capture starts that much earlier; a
dump sooner than that into the run covers the run so far). `--no-vsync` is the override
`Time/VSync=0`.

Each trigger is a one-shot `Timer` returning `Timer::DONE`, armed before the loop, **so it fires from
`Time::update()` at the frame boundary** — after the previous frame's mark and before the "main loop"
scope opens, which is exactly where the report (completed frames only) and its IO belong.

> main() re-bases the clock with ONE `Globals::time.update()` right before arming them. **Keep it:**
> nothing calls `update()` during init, so without it the clock stands at static-init time, every timed
> trigger fires on frame 1 when init outlasts its seconds, and the first frame's delta is the whole init.

Any unattended flag (`--profile-after`, `--quit-after`, the screenshot trigger) also makes the window
count as FOCUSED — otherwise the "Inactive max FPS" cap is what gets measured.

---

## `ProfileScope`

```cpp
ProfileScope scope("Name", EProfileCategory::Physics);
```

RAII, and **the name MUST be a string literal** — records store it by pointer. About 15 ns on the hot
path: two rdtsc plus one 32-byte store into the calling thread's lock-free single-writer ring.

`ProfileTrack::CAPACITY` = 32K records (1 MiB per track), overwrite-on-wrap; `registerThread` takes a
per-track capacity (a power of two) and **the Main track gets 4x (128K records, 4 MiB)**: the main loop
emits ~170 scopes a frame in a co-op session, which laps 32K inside the default 256-frame report window.
`MAX_TRACKS` = 64, `FRAME_HISTORY` = 512, `MAX_OPEN_DEPTH` = 32.

`stop()` exists for the cases where a scope must end early; the destructor is then a no-op.

### Categories

`EProfileCategory`: App, Core, Entity, Script, Animation, Physics, Audio, Particle, Force, Spatial,
Threading, Procedural, Network, File, Renderer, GPU, UI, Input, Game, Wait, Other.

The enum plus two POSITIONAL tables — `profileCategoryName` and `profileCategoryColor` (packed ABGR,
directly usable as an ImGui `ImU32`) — **must be edited together.**

`Wait` is for parked or blocked time; `GPU` for renderer GPU passes.

### Entity scopes are opt-in

The entity pass carries a scope only for entities flagged `EEntityFlag_Profiled`, a one-way
`setProfiled()` latch. Animator sets it at spawn; machine structures (barracks, medic, turret) latch
it in update, since `machineKind` is stamped post-spawn. **Units, scripts and force emitters carry NO
scope**: a co-op session runs thousands of unit updates per frame, which would lap the 32K-record
rings within ~60 frames. Static scenery stays scope-free for the same reason.

### Thread registration is explicit-only

Every profiling thread calls `registerThread(name, sortKey)` at startup. **A `ProfileScope` on an
unregistered thread debug-asserts and no-ops.** Named tracks with no thread (the GPU track) come from
`createNamedTrack`.

Sort keys drive display order: `SORT_KEY_MAIN` 0, `SORT_KEY_NAMED` 1 (the GPU track),
`SORT_KEY_WORKER` 2 + index, `SORT_KEY_BACKGROUND` 100 + offset (streamers, timer, loaders).

* **Registered:** Main (in the profiler's static-init ctor), JobWorkerNN (in `workerMain`), Window,
  TexStream, MeshStreamer, V3 Loader, JobTimer; plus the named GPU track.
* **Deliberately unregistered:** transient startup pools and stress-test threads — tracks are
  permanent at 1 MiB each — and miniaudio's thread.

### Scopes across a job wait

Scopes MAY span a JobSystem `wait()`: **the open-scope stack MIGRATES with the parking fiber.**
`suspendScopes` (on the parking thread, before the switch) closes the on-thread segments, and
`resumeScopes` replays them on whichever thread resumes.

Timing is the sum of on-thread segments — **parked time is not counted** — and memory attribution
follows the fiber. `ProfileScope` caches NO track pointer: construction and destruction each address
the CURRENT thread's track. Max migrating depth 32.

### Frames and the clock

Records push at scope END, so rings are naturally ordered by end time — which the snapshot's early-out
relies on.

The tick domain is `__rdtsc` (invariant TSC), **calibrated against QPC every `endFrame`** so GPU
timestamps (which calibrate against QPC) and millisecond conversions stay accurate. The ratio is
estimated over the whole run and converges; the anchor is refreshed every frame so conversions never
extrapolate far.

`endFrame()` — main loop, after present — pushes a frame mark into the 512-frame ring.

The profiler **self-initializes at static init** (init_seg right after the allocator), which is what
makes a `ProfileScope` valid from any static initializer. `endStaticInit()` FIRST THING in `main()`
closes the synthetic `"Static init"` scope, so static-init allocations attribute there.

**Recording is always on.** The panel's PAUSE freezes the data, not the bookkeeping (`setPaused`:
ring pushes and frame marks drop, while open/close keeps running so migration and Memory attribution
stay live). Resume lays a GAP pseudo-frame (`isFrameGap`) whose duration is meaningless.

---

## GPU pass timings (`GpuProfiler`)

`GpuProfiler` (RendererVK `Objects/`, a member of Renderer) writes timestamp pairs in the primary CB
around each pass — **outside render passes only**, since multiview would replicate them and a
SECONDARY_COMMAND_BUFFERS subpass admits no other primary commands.

That is why the desktop forward pass records **one render-pass instance per stage** — see the frame order in
[`Docs/Context/RendererVK/Frame.md`](../RendererVK/Frame.md).

One query pool per frame slot; a `collect` job kicked in `Renderer::beginFrame` after the slot's fence
reads the results and pushes them into the named "GPU" track. Alignment uses
`VK_KHR_calibrated_timestamps` (host domain: QPC on Windows, `CLOCK_MONOTONIC` on Linux - the clock the
`Core.Windows` QPC shim reads), with fallback submit-tick anchoring. The calibrated anchor is sampled after the frame ran, so
deltas are negative: timestamps with under 64 valid bits are subtracted in the masked domain and sign-extended.

---

## The "Profiler" panel (`UI:ProfilerPanel`)

Frame bar graph (click = pause + inspect; Space = pause), per-track flame graphs (zoom / pan / fit), a
sortable stats table, and an **UNCAPPED fps readout** in the toolbar. What its prepare job computes (and the Stats tab's
"Smooth" window): "The prepare / render split" in the [UI CONTEXT](../UI/CONTEXT.md).

The readout is `max("main loop", "GPU Frame")` of the displayed frame — what the frame would run at
without the vsync/fence throttle, since **the main-loop scope EXCLUDES the fence wait by design.**
Per track it takes the depth-0 record with the largest overlap with the frame window and uses its
full duration, since the GPU frame straddles the marks. Live is a 0.9/0.1 EMA fed once per displayed
frame; paused is exact. Tagged CPU-bound / GPU-bound.

The live view shows `frameCount − 3`, so CPU and GPU data are complete.

**Auto pause** tests only frames up to `frameCount − 3`: pausing freezes the rings, and the spike frame's GPU records land
when its slot's fence is next waited. Its `prepare()` runs on the widget-pass job, and `selectFrame` there only sets paused.

**Lane count** per track (`m_trackMaxDepth`) is monotonic, so the tracks do not shift vertically frame to frame; folding a
track resets it.
