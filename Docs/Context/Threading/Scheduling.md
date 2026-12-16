# Scheduling: how the job system runs jobs inside

For a change to the scheduler itself, or to place a pre-emption point in a long job: pre-emption (`preemptionPoint()`, yields), work
order and stealing, idle and wake, `JobGraph`, cost measurement (`JobCost`), the `JobCounter` race invariants, the window helper's
internals, and the stress harness.

**Code:** `Code/Threading/Private/JobSystem.cpp`,
`Code/Threading/Private/JobSystemState.ixx`, `Code/Threading/Private/JobGraph.ixx` /
`Code/Threading/Private/JobGraph.cpp`, `Code/Threading/Private/StealDeque.ixx`, `Code/Threading/Private/MPMCQueue.ixx`, `Code/Threading/Private/FreeStack.ixx`,
`Code/Threading/Private/Stress.cpp`. Tweaks: `Threading/Stats`, `Threading/Stress`.

**See also:** [CONTEXT.md](CONTEXT.md) (the API and the rules for job code: submit, wait, `parallelFor`, post-update jobs, `ForeignWait`).

---

## Pre-emption

**Cooperative, never asynchronous.** A fiber cannot be switched out from under a running job at an
arbitrary instruction (locks, allocator state, half-written scratch), so a higher-priority job
interrupts a lower one only at a **pre-emption point**, where the lower job declares nothing is
half-done:

| Point | Where |
|---|---|
| `preemptionPoint()` | Hand-written: call it inside a long Normal/Low job body, e.g. once per outer iteration. Returns true when something ran. |
| Between chunks of a Normal/Low `parallelFor` | Automatic, every participant (helper jobs and the calling thread alike). The time spent there is subtracted from the `JobCost` sample, so pre-emption cannot inflate the grain. |

At a point, **every ready job of a STRICTLY higher priority** (the shared High ring for a Normal job,
High plus Normal for a Low one) **runs to completion inline, nested inside the current job on its
fiber or stack**, and the point returns once those rings are empty. A High job has nothing above it
and returns at once. The cheap path — nothing higher queued — is one relaxed `wasEmpty` load per
higher ring (plus the resume queue), so a point per 25 µs chunk costs nothing measurable.

Nesting is bounded by the priority count (a nested Normal job can only reach a High one), so a fiber
needs no depth cap; on a non-fiber stack (main, the window helper) the `MaxHelpDepth` cap of
`wait()` applies. A nested job that parks parks the whole fiber, outer job included — the
interrupted job resumes only after the higher one finished. Deques are never consulted: they hold
continuations of mixed priority, and a job in another worker's deque is that worker's next pop
anyway.

### The rules at a point

The rules are those of any inline job:

* **No `ThreadLocalScope` may be alive** at a point — asserted, like `helpWait`.
* **Do not reach a point while holding a `JobMutex`** the nested job could take: the nested lock
  parks this fiber behind the very job that holds the lock.
* **`EJobFlag_ForeignWait` jobs are never run at a point.** Their wait could be for exactly the job
  suspended beneath them on this stack (the `helpWait` depth ≥ 1 deadlock). They go back to their
  **shared ring** — never the worker's deque: main's help and the window thread only see the rings,
  and a High "Begin frame job" parked in the deque of a worker mid-way through a seconds-long Low
  job would wait out that job. The next point pops it again; two ring ops per chunk.

**Where the points are:** grep `preemptionPoint()` — the terrain streamer and generator, trees,
rivers, the V3 generator, the Nav builds (on top of their Low parallelFors' automatic points) and the
game's long sweeps. **Never place a point INSIDE the V3 pipeline lock** (`m_pipelineMutex`): it would
deadlock against the Normal collider job, which samples terrain.

### Yielding to a resumed fiber

**A point also YIELDS to a resumed fiber** (`yieldToResumed`). A resumed fiber runs only from a
worker's scheduler loop — never nested at a point, never on main's helping wait (no fiber) — so with
every worker deep in a long Low job, a High job parked on its own fan-out would stay parked until one
of those jobs ENDED, while main waits on it. A fiber at a point that sees the resume queue non-empty
therefore parks itself as `Yielded`; its worker's scheduler pops the resume queue first, and the
yielded fiber waits in `m_yieldQueue` — after the resumes, before any new job (it holds a fiber). Only
REAL resumes trigger a yield, never a yielded fiber, so Low jobs never ping-pong. A yield migrates the
job like a park: the point rules above already cover it.

### The "Pre-emption" profiler marker

A point that runs something opens one `"Pre-emption"` scope (Threading
category) nested inside the interrupted job's own scope, with the jobs it ran as children — so the
timeline shows WHERE a job was interrupted and by WHAT. It migrates with the fiber like any scope. It
opens at the first job that RUNS: a point that only puts a ForeignWait job back records nothing.
`getStats().numPreempted` (Threading/Stats "Pre-empted/s") counts jobs run at points, and the self
test pins a Low spinner on every worker, fires 256 High jobs and requires at least one to have run at
a point (main and the window helper legitimately take some).

---

## Queues, work order and stealing

* **Per-context Chase-Lev steal deque** (`Threading:StealDeque`) — the owner pushes and pops LIFO at
  the bottom (cache-hot continuations), thieves steal FIFO from the top. Fixed capacity instead of
  the paper's growable buffer: a full deque overflows to the shared queues, which keeps memory
  bounded and sidesteps buffer reclamation.
* **Three shared Vyukov MPMC rings** (`Threading:MPMCQueue`), one per priority, plus a resume queue
  and the yield queue.
* **`getWork` order:** own deque → High, Normal, Low rings → steal from a random victim, walking all
  contexts.
* **A worker's own continuations go to its LOCAL deque regardless of priority** — that fork/join
  locality is the point. `submitReadyBatch` is the exception: fan-out goes straight to the shared
  queues, because a local deque would serialize the start behind one steal per job.
* **Resumed fibers come first** in `workerMain` — they hold fibers and gate dependents. Then the
  yielded fibers (`m_yieldQueue`, see Pre-emption), then new work.
* **Main runs at `THREAD_PRIORITY_ABOVE_NORMAL`** (set in `initialize()`): workers + main + window
  cover every hardware thread, so any other thread preempts one of them, and when it is main — the
  critical path and the frame's main producer — it should get a core back ahead of the
  equal-priority workers, not after their quantum.
* **On pool or queue exhaustion a submit executes INLINE** with a debug assert and a
  `numInlineFallbacks` bump — out of phase, but never dropped. Raise the `JobSystemDesc` capacities.

Recycling freelists (`Threading:FreeStack`, `TaggedIndexStack`) are **LIFO Treiber stacks with a
32-bit ABA tag, NOT rings**: a preempted ring popper leaves claimed-but-unpublished cells that make
the ring look empty to everyone else, which exhausted the job pool in practice. LIFO also hands back
the cache-hottest slot. The resume and yield rings spin in `pushMust` on a transient full: the preempted popper holds the claimed cell and is running, so the spin is bounded.

### Idle and wake

* **Idle** = a short `_mm_pause` spin (~1 µs), then sleep on an eventcount (`oc::atomic::wait` →
  `WaitOnAddress`) with a Dekker announce-and-recheck against `wakeMany`. `anyWorkForWorker` also
  requires a free fiber: jobs cannot start without one, and the fiber release wakes sleepers.
* **The recheck is approximate.** `wasEmpty` reports a cell a producer has CLAIMED but not yet
  PUBLISHED as work, while `pop` reports it as empty. A producer preempted by the OS between the two
  (main, mid-submit loop) would leave every worker returning from `idle()` to spin — every core hot,
  and the OS does not hand the producer a core back until a quantum ends (15–25 ms of nothing on
  every track). So a worker counts consecutive `getWork` misses (`WorkerContext::idleStreak`); from
  the fourth on, a recheck that still says "work" turns into a **1 ms TIMED sleep** (`WaitOnAddress`
  with a timeout) instead of a return. A real push after the announce still wakes it at once through
  the epoch, and the preempted producer gets the core. The window helper does the same
  (`t_helperMissStreak` in `tryRunOneHighJob` / `externalHelperWait`).

### The window helper's own eventcount

**Its own eventcount, deliberately** (what the helper is: "The external helper" in [CONTEXT.md](CONTEXT.md)).
`m_helperEpoch` / `m_helperSleeping` are separate from the workers' `m_wakeEpoch`. On the workers' eventcount the helper would wake for a
Normal or Low job it cannot take and eat a wake a real worker needed. Only **High** submits pay the extra check
(in `Code/Threading/Private/JobSystem.cpp`).

`externalHelperWait(wakeNow, user)`: `wakeNow(user)` is the caller's own wake condition (the window's pump request), **re-checked after the
sleep is announced** — a wake that landed between the caller's check and the epoch load would otherwise be lost, and main busy-waits on
the pump forever.

---

## Cost measurement (`JobCost`, `costEmaUs`)

* **Every job's wall time** is measured (two clock reads, ~40–60 ns). `costEmaUs` is a 3/4
  EMA with a 1 µs floor. **Parked waits count** — they occupy dependency time on the critical path.
  The same graph node never runs concurrently with itself, so a plain EMA is race-free.
* **`JobCost`** is a live per-item estimate for one `parallelFor` call site. Create it next to the
  loop (static or member, like a Tweak) and pass it instead of a grain size: the chunk size is
  derived from measured ns/item to hit `parallelForTargetChunkNs`, and every run feeds back into a
  7/8 EMA. The runner's sample **includes the cursor overhead**, so overhead-dominated loops drive
  the grain up. Lossy racy EMA on purpose — a heuristic, not a measurement.
* **Ad-hoc submits carry no `JobCost`** and only feed their own `costEmaUs`.

---

## `JobCounter` invariants

Each of these guards a race that was actually hit.

* **A waiter may FREE the counter the instant it observes completion.** So the whole design keeps the
  zero transition from touching counter memory after zero is observable:
  * Parked-fiber registrations live in the HIGH 8 bits (`WaiterInc`) of the same atomic as the count
    (low 24 bits, `CountMask`). The zero transition sees them in its own `fetch_sub`, and an
    outstanding registration keeps the FULL value nonzero until its owner removes it.
  * `isDone()` is **"the FULL value is zero"**, not "the count is zero".
  * The wait list is a lock-free push stack whose head the transition claims with ONE exchange of a
    **taken sentinel**; a late waiter that sees the sentinel backs its own registration out.
  * The only post-zero operation is an **address-only** `notify_all` — `WakeByAddress` keys on the
    address and never dereferences.
* Re-`add()` only after the previous batch's waits returned. `add()` also clears a consumed
  (sentinel) wait list.
* **A parked fiber's wait node lives on its stack**, valid exactly as long as the fiber is parked, so
  the signaler must read `next` before making the fiber resumable. The resumer spins on
  `switchDone`, and `runFiber` reads the fiber state BEFORE publishing `switchDone` — the instant a
  parked fiber is resumable it can be picked up, finish elsewhere, and have every field rewritten.
* A debug tripwire (`Fiber::debugRunning`) asserts a fiber never runs on two workers.
* **Do not hold a fiber wait across `shutdown()`** — asserted per fiber.

---

## `JobGraph` + `JobResource` (`Private/JobGraph.ixx`, not exported)

A reusable declared-access DAG. `addJob(name, fn).reads(a).writes(b).after(id).priority(p)`.

**Hazard edges are derived immediately, render-graph style, from declaration order:** a reader
depends on the resource's last writer; a writer depends on every reader since the last write, or on
that writer if there were none. Reads of the same resource run in parallel, and no locks are ever
taken — the schedule IS the synchronization. Edges always point earlier → later, so **cycles are
impossible by construction**.

* `compile()` once — dedupes edges and builds the CSR successor arrays, dependency counts and root
  set. Then `run()` / `wait()` (or `runAndWait()`) per frame: zero allocations, no rebuild.
* `addParallelJob(name, countFunc, grain, fn)` fans out into a `parallelFor` whose range is
  re-evaluated every run. **Its node's fiber parks at the internal join, so budget one fiber per such
  node running concurrently.**
* Callables are invoked once per run and must be re-invocable. `clear()` destroys them so the graph
  can be redeclared.
* A `JobResource` is just a process-unique id; create one at init next to the data it names and keep
  it alive.

### Critical-path promotion

`run()` walks the nodes in **reverse index order — which is reverse-topological, since edges only
point forward** — and computes `rankUs = costEmaUs + max(successor ranks)` from the last run's
measured costs (`Code/Threading/Private/JobGraph.cpp`).

Nodes in the **top quartile** of the critical path are promoted Normal → High, so the longest chain
drains first; explicit user priorities are respected. The threshold uses the PREVIOUS run's max rank,
which converges with the cost EMAs — the first run has no costs and promotes nothing. Roots are then
sorted by rank descending.

---

## Stress harness and self test

`JobSystemStress` + `Globals::jobSystemStress`, entirely inside `Code/Threading/Private/Stress.cpp` (NOT in Threading's interface),
Threading/Stress tweaks (`ThreadingSettings` = `Globals::settings.threading`, `Settings.Threading`). One measured batch
per frame in the selected mode: empty-job throughput, `parallelFor`, a 128-job hazard-checked graph, or fiber
park/resume. Timings and scheduler rates publish under Threading/Stats. **Nothing calls its `update()`** — the tweaks
show in the panel but do nothing; to drive it, export an entry point from Threading.

"Run self test" fires a one-shot correctness pass into the log: submit/wait sums, parallelFor
coverage, read/write hazard ordering, fiber waits, delayed jobs, pre-emption. The graph mode validates
hazards live — writers must be exclusive, readers must never overlap a writer — and counts violations.

The way to re-verify deeper changes here is a temporary console torture target.
