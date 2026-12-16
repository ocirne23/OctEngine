# Threading

The fiber job system: how to submit and wait for jobs, `parallelFor`, post-update jobs, the rules job code must follow
(`thread_local`, `EJobFlag_ForeignWait`), worker sizing, `JobMutex` / `JobEvent` / `PerWorker`, and the window thread as a helper.

**Code:** `Code/Threading/Public/JobSystem.ixx` (`Globals::jobSystem`),
`Code/Threading/Public/JobTypes.ixx`, `Code/Threading/Public/JobSync.ixx`,
`Code/Threading/Private/JobSystem.cpp`.

> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

## The documentation files

| To do | Read |
|---|---|
| Write a job, a `parallelFor`, a post-update job; a wait; scratch memory in a job; a lock or an event between jobs; the number of workers | this file |
| Place a pre-emption point in a long job; change the queues, stealing, idle / wake, `JobGraph`, `JobCost`, `JobCounter`; the stress harness | [Scheduling.md](Scheduling.md) |
| Use a `thread_local` or a `PerWorker::local()` in job code; a function-local `static` that jobs can reach | [JobLocals.md](JobLocals.md) |
| The order of the kicks and joins in the frame | [App's CONTEXT.md](../App/CONTEXT.md) (the frame loop) |

## The one fact: jobs run on fibers

Fiber-based work-stealing job scheduler. Links Core and Settings (the stress tweaks only, in `Code/Threading/Private/Stress.cpp`): no
Threading interface imports Settings, so a settings default change does not rebuild every importer of Threading.

**Jobs run ON Win32 fibers.** A `wait()` inside a job PARKS the fiber and frees the worker thread;
the fiber resumes later on **whichever worker picks it up**, which may be a different thread.

> Everything else in this file follows from that one fact. It is also why the whole build is `/GT`:
> **never cache a `thread_local` address — `PerWorker::local()` included — across a wait.**
>
> **`ThreadLocalScope` is the runtime tripwire for that rule** (`Code/Threading/Public/JobSync.ixx`,
> debug only): declare one where thread-local state is taken and keep it alive while the state is
> used. While one is alive on a thread, a fiber park (`fiberWait`, a `JobMutex` park, a yield at a
> pre-emption point) or an inline job on that thread (`helpWait`, `tryRunOneJob`, `tryRunOneHighJob`,
> a pre-emption point) asserts. Every job-reachable `thread_local` and every `PerWorker::local()` use
> in a job should carry one.

All memory is allocated in `initialize()`. The steady-state hot paths are lock-free and allocate
nothing.

---

## Source layout: the public API split

The same split as RendererVK's ("The public API split" in [RendererVK's SourceLayout.md](../RendererVK/SourceLayout.md)): each class used
outside the library is an API file in `Public/` with only its public members, over a `<Class>State` base in `Private/` with
every data member and private helper, all `protected` (single, non-virtual inheritance; the friends go on the State class, and
a State partition declares every class it friends before the friend line). Multi-line bodies go below the class.

| File | Holds |
|---|---|
| `Code/Threading/Public/ThreadingModule.ixx` | The primary interface: exports `:JobTypes`, `:JobSystem`, `:JobSync` only. |
| `Code/Threading/Public/JobTypes.ixx` / `Code/Threading/Private/JobTypesState.ixx` | `JobProfile`, `EJobPriority`, `EJobFlag_ForeignWait`, `EPostUpdateBatch`, `JobCounter`, `JobCost`, `JobSystemDesc`, `JobSystemStats`; the state: `FiberWaitNode`, `JobCounterState`, `JobCostState`. |
| `Code/Threading/Public/JobSystem.ixx` / `Code/Threading/Private/JobSystemState.ixx` | `JobSystem` + `Globals::jobSystem`; the state: `Fiber`, `WorkerContext`, every member and helper (`buildJob`, `parallelForImpl`, the waits, the JobMutex slow paths, `tryRunOneJob`, `signalCounter`, `getWorkerIndex`, ...). |
| `Code/Threading/Public/JobSync.ixx` / `Code/Threading/Private/JobSyncState.ixx` | `JobMutex`, `JobEvent`, `PerWorker<T>`, `ThreadLocalScope`. |
| `Code/Threading/Private/Job.ixx` | The job record: `Job`, `JobFunc`, `setJobCallable`, `EJobFlag_Pooled`. |
| `Code/Threading/Private/MPMCQueue.ixx`, `Code/Threading/Private/FreeStack.ixx`, `Code/Threading/Private/StealDeque.ixx` | The scheduler's queues (not exported). |
| `Code/Threading/Private/JobGraph.ixx` | `JobGraph`, `JobGraphBuilder`, `JobId`, `JobResource` (not exported: only the stress harness uses them). |

**Every submit goes through `buildJob`** (State): it allocates the pooled job, fills it and attaches the counter, or - pool
exhausted - runs the callable on the spot and returns nullptr. `submit`, `submitDelayed`, `submitPostUpdate` and the
`parallelFor` helpers differ only in where the job goes next.

---

## Worker sizing

Default is `cores - 2`. The `-2` is the **main thread** and the **window thread**, both scheduler
contexts of their own — main helps inside `wait()`, the window thread runs High jobs between event
pumps — so *workers + main + window* exactly covers the machine.

**Which core count `cores` means flips with machine size**, at `c_logicalWorkerCoreMax` = 16
**physical** cores (`Code/Threading/Private/JobSystem.cpp`):

| Physical cores | `cores` | Why |
|---|---|---|
| ≤ 16 | `max(logical, physical)` — every hardware thread | Too few cores to fill a parallelFor otherwise; the second thread per core is worth having even at half efficiency. |
| > 16 | `physical` only | Hyper-threads share a core's execution units, and a wide machine already holds the frame's parallel work. Logical sizing there buys scheduling pressure and cache contention, not throughput. |

Physical cores come from `GetLogicalProcessorInformationEx(RelationProcessorCore, ...)`; a failed
query falls back to `logical / 2`. `JobSystemDesc::numWorkers` overrides everything.

| Machine | Workers |
|---|---|
| 6c / 12t | 10 |
| 12c / 24t | 22 |
| 24c / 48t | 22 |

**Contexts = workers + 2**: index 0 is the main thread, `1..numWorkers` the workers, and the last
slot is reserved for the external helper. `getNumContexts()` is what sizes `PerWorker` arrays.
Contexts 0 and the helper have `isWorker = false` — they help in `wait()` but never own
continuations, so nothing lands on a deque nobody drains.

## Lifetime and capacities

* **`initialize()` must run on the main thread.** It registers the caller as helper context 0, which
  is what makes a main-thread `wait()` run jobs instead of blocking.
* There is deliberately NO `isInitialized()`. Every consumer assumes the system is up: main
  initializes it before anything that submits, and teardown users sit in init_seg sections that
  destruct before XCU5 (for example `OC_SEG_PHYSICS`).
* `shutdown()` is idempotent and runs from `~JobSystem` at init_seg `OC_SEG_JOB_SYSTEM`; atexit runs
  on the main thread, so the helper-context teardown is valid. It joins the workers and the timer
  thread, then **drops** leftover queued jobs — destroying their captures and signaling their
  counters, so nothing deadlocks — including post-update jobs whose kick never came.
* `JobSystemDesc` defaults: 64 fibers (64 KB commit / 512 KB reserve each), 65536 pooled jobs
  (8 MB), 65536 per priority ring (a whole pool fits one ring), 4096 per worker deque, 1024
  post-update slots per batch, 25 µs parallelFor target chunk. Pool, ring and deque capacities round
  up to a power of two.

---

## Submitting work

```cpp
submit(callable, JobProfile, priority = Normal, JobCounter* = nullptr, uint8 flags = 0)
submitDelayed(delaySec, callable, JobProfile, priority, counter)   // dedicated timer thread, min-heap
parallelFor(begin, end, grainSize, JobProfile, fn, priority)
parallelFor(begin, end, JobCost&, JobProfile, fn, priority)        // auto-grain
```

Priorities are `High` / `Normal` / `Low`, one shared ring each. A higher priority also interrupts a
lower running job at its pre-emption points — see [Pre-emption](Scheduling.md#pre-emption). What `JobCost` measures:
[Cost measurement](Scheduling.md#cost-measurement-jobcost-costemaus).

### The `JobProfile` is REQUIRED

`JobProfile{ name, EProfileCategory }`, name a **string literal** (asserted; records store it by
pointer). `execute()` opens that scope around every job body, **so a worker can never run something
invisible to the profiler**. Job bodies may open finer scopes inside it, but never a duplicate of the
job's own name.

For `parallelFor` the scope covers **each participant's WHOLE run, not each chunk**. The caller's
span starts BEFORE it submits the helpers, so the fan-out has no unscoped head; the join that
follows carries `wait()`'s own scope (named after the job, `Wait` category) as a sibling
(`parallelForImpl`, `Code/Threading/Private/JobSystemState.ixx`).

### Callables store inline

`Job::StorageSize` is 64 and `sizeof(Job)` is 128, both static_asserted, and over-aligned captures
are rejected. **Capture a pointer to bigger state.** Counters and anything captured by reference must
outlive the wait.

### `parallelFor` mechanics

Chunks are pulled from one shared atomic cursor by `min(numWorkers, numChunks - 1)` helper jobs
**plus the calling thread**. A range that fits in one grain runs inline with no submit at all. It is
nestable.

**Owner-sliced staging:** chunk k covers `[begin + k*grain, begin + (k+1)*grain)`, so a body can
index a per-chunk slot by `(chunkBegin - begin) / grain`; `JobSystem::numChunks(count, grain)` says
how many slots a pass needs (see `PerWorker<T>` below).

---

## Waiting

`wait(counter)` has three behaviours, chosen by what the caller is:

| Caller | Behaviour |
|---|---|
| A job fiber | **Parks the fiber** (`fiberWait`); the worker keeps running other jobs. |
| A registered non-worker thread (main, the window helper) | **Helps** — runs ready **High and Normal** jobs until the counter clears (`helpWait` → `getHelpWork`). **Never a Low job**: Low carries the multi-second work (V3 tiles, the terrain pumps, the collider tile builds), and one taken inside a short join holds the frame for its whole run. A stolen Low job goes back to the shared Low ring. A wait ON a Low job therefore spins/yields until a worker runs it. |
| Any unregistered thread | Blocks on the count atomic, notified on the zero transition. |

The fast path — an already-done counter — returns without opening a scope at all. Both waiting paths
open a scope in the `Wait` category **named after the job the counter last counted**
(the counter's `m_label`, set by every submit that takes a counter — so the profiler says WHICH job a
wait was for; a counter that never had a job reads `"Job wait"`); on a fiber it migrates with the
park, so the span is the true dependency time wherever the fiber resumes.

`tryRunOneJob()` (State) pumps one ready job on a registered non-worker thread: the `JobMutex` slow path burns a held lock
with it. Unlike `helpWait` it uses `getWork`, so it CAN take a Low job.

A waiter may free its `JobCounter` as soon as the wait returns; re-`add()` only after the previous batch's waits returned. Why that is
safe: ["`JobCounter` invariants"](Scheduling.md#jobcounter-invariants).

### `EJobFlag_ForeignWait` — required, and easy to miss

> **ANY new job whose body waits on a counter it did not create MUST pass `EJobFlag_ForeignWait` at
> submit.** Jobs that wait only on their own `parallelFor` children never need it, and fiber contexts
> park rather than nesting so they are immune either way.

Inline helping is depth-capped at `MaxHelpDepth` = 4. **At depth ≥ 1 it REFUSES jobs flagged
`EJobFlag_ForeignWait` and requeues them.**

A job whose body waits on a counter it did NOT create can wait on exactly the job SUSPENDED beneath
it on the same non-fiber stack, wedging the thread: the suspended job can only finish when the frames
above it return, and the frame above is waiting on it. Example: the window thread runs a UI prepare
job, its parallelFor wait helps into `UI::updateJob`, whose first act waits on the prepare counter.

Flagged: the UI widget pass (`Code/UI/Private/UI.cpp`, waits on the prepare
counter) and the renderer's begin-frame job (`Code/RendererVK/Private/Renderer.cpp`,
waits on the GPU-collect counter).

---

## Post-update jobs

`submitPostUpdate(callable, JobProfile, priority = Normal, flags = 0, batch = Frame)` does NOT run at
submit time. The job is built into a pooled `Job` and parked in an MPMC queue until the main loop
kicks the batches.

**TWO BATCHES (`EPostUpdateBatch`), kicked together, joined at DIFFERENT points of the next frame:**

| Batch | Joined | For |
|---|---|---|
| `Frame` | FIRST thing in the next frame | The UI widget pass: the ImGui context must be quiescent before the main-thread flush and the input pump. |
| `Sim` | Just before the frame's entity-change drains — the first main-thread points that destroy entities or mutate rosters (`"Post-update sim join"`) | Jobs that only READ world/roster state and write their own sim outputs: Nav's field steps, the game's nav feed and ambient wander. They run through input, the UI prepare and the controls update as well. |

| Call | Where in main.cpp |
|---|---|
| `kickPostUpdateJobs()` | After `ui.update` and the terrain collider join, right BEFORE the render joins and `Renderer::present()`. Headless kicks at the same point; it has no present, but an unkicked queue only fills up. |
| `joinPostUpdateJobs()` (= Frame) | FIRST thing in the next frame (inside the "main loop" scope), plus once after the loop for the final batch. |
| `joinPostUpdateJobs(Sim)` | Before the UI entity-change drain (windowed, after input / UI prepare / controls / escape menu, before the camera update) and before the script entity-change drain (both modes; the second is a no-op when the first ran), plus once after the loop. |

The batches therefore run during present, the frame mark and the fence/vsync wait, where the workers
are otherwise idle, so they cost nothing on the critical path.

**What that costs the caller.** The job OVERLAPS `present()` and everything after it, so it must not
touch what `present()` reads or what the next frame mutates before its join — think *"somewhere in
the present window"*, not *"before present"*. A Sim job additionally overlaps the next frame's
input, UI prepare and controls, so it must not read what THOSE mutate (nothing entity-side does).
What IS guaranteed is completion before its join point.

Users: the UI widget pass (`Code/UI/Private/UI.cpp`) on Frame; Nav's field steps
(`Code/Nav/Private/System.cpp`), the game's nav feed and ambient wander on
Sim. The wait scope of a join is named after the batch's last-queued job (the counter's `m_label`).

**Mechanics.** The kick **snapshots the queue first**, then adds the whole batch to a persistent
`JobCounter` and submits. Only the main-thread kick ever `add()`s, and always after the join emptied
the counter — so a job queued from inside a running one rides the NEXT frame's batch instead of
racing `add()` against the counter's zero transition, which `JobCounter` forbids. Nothing in flight
makes `joinPostUpdateJobs` return without even a profile record. Queue from any thread; one submit =
one run. A full queue runs the job inline, out of phase.

---

## Locks, events and per-worker data (`JobSync.ixx`)

| Type | Notes |
|---|---|
| `JobMutex` | Fiber-parking mutex. A contended `lock()` inside a job parks the fiber; main helps; unregistered threads block. **Barging, not FIFO handoff** — do not use where fairness matters. Use it for long exclusive sections, such as V3 tile inference, where a seconds-long wait must hold a fiber and not a worker. `JobMutex::Scope` is the RAII guard. |
| `JobEvent` | Manual-reset event over a `JobCounter`. `signal()` is idempotent and releases all current and future waiters until `reset()`, which is only legal between batches. The building block for "wait until that tile/bake/upload exists". |
| `PerWorker<T>` | One cacheline-aligned `T` per **context**. `local()` / `at(i)` / `forEach`. Each slot is single-writer within a parallel phase; a downstream serial node drains them with `forEach`. **Re-read `local()` after any wait**, and pin a held `local()` reference with a `ThreadLocalScope`. Pure scratch that is never drained needs no PerWorker: a pinned `thread_local` does the same (the Nav seed-path A*). **Prefer OWNER-SLICED staging over PerWorker for a parallelFor's merge output**: `JobSystem::numChunks(count, grain)` slots indexed by `(chunkBegin - begin) / grain` — memory scales with the work, not the context count, and a wait inside the body cannot mix slots (the Force merge passes). |

Both `JobMutex` and `JobEvent` are used by `Procedural`'s V3 generator — see
`Code/Procedural/Private/Diffusion/GeneratorV3.cpp`.

---

## The external helper (the window thread)

The window thread owns the SDL event pump and would otherwise idle between pumps. It claims the
reserved context and runs jobs there.

| Call | Purpose |
|---|---|
| `registerExternalHelper()` | Once, on that thread — gives it `PerWorker::local()` and profiling. |
| `tryRunOneHighJob()` | Runs ONE job **from the High ring only**. |
| `externalHelperWait(wakeNow, user)` | Parks until a High job is submitted, or `wakeExternalHelper()` fires (how a wake is never lost: [Scheduling.md](Scheduling.md#the-window-helpers-own-eventcount)). |
| `wakeExternalHelper()` | The window's pump request wires this, so a pump request always outranks the nap. |

App registers the helper on the window thread and wires the other three through `window.setIdleWork(...)`
(`Code/App/main.cpp`).

**High ONLY, deliberately.** Normal and Low carry the multi-second jobs — V3 terrain tiles, nav
builds, the UI widget pass — and one of those would stall the next frame's event pump behind it. High
jobs are short by convention: physics tasks, spatial chunks, panel prepares.

---

## The frame's physics step flag

`setFrameHasPhysicsStep(bool)` — main publishes `PhysicsWorld::willStep(dt)` at the frame top, before
any kick — records whether this frame runs the physics step, whose solver fork/join tasks land on the
workers.

* **`deferFromPhysicsFrame()`** is what optional work checks: true on a step frame whose
  PREDECESSOR did not step, i.e. a step-free frame follows, so work that can wait a frame (the World's
  periodic SIM LOD selection, the Nav field builds, the game's far NPC update) moves there and the
  workers never carry the solver and that job in one frame. **Below the step rate physics steps every
  frame**: the previous frame stepped too, waiting gains nothing, so it reads false and the work runs
  as scheduled.
* `frameHasPhysicsStep()` is the raw flag, `prevFrameHadPhysicsStep()` the previous
  frame's — `PhysicsComponent`'s buoyancy uses both to land on the first step-free frame after a step
  (or every frame below the step rate).
