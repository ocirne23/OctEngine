# Threading: thread-local and static rules for job code

Covers which `thread_local` values job code may use, the conditions and the pin that make it safe, the alternatives when a
wait cannot be ruled out, and the rule for function-local statics under `/Zc:threadSafeInit-`.

**Code:** `Code/Threading/Private/JobSystemState.ixx` (the debug pin, `ThreadLocalScope`), `Code/Threading/Public/JobSync.ixx` (`PerWorker`),
`Code/Force/Private/ForceSystem.cpp` (namespace-scope holders), `Code/Physics/Private/Convert.ixx` (`g_bodyLifecycleMutex`).

**See also:** [CONTEXT.md](CONTEXT.md) (the fiber fact and the job API), [`../Build/Flags.md`](../Build/Flags.md) (the `/GT` and
`/Zc:` flags), [`../Build/Teardown.md`](../Build/Teardown.md) (globals that hold EntityPtrs).

## Why a `thread_local` is risky in job code

Jobs run on FIBERS. **Any wait can park the job and resume it on ANOTHER worker thread.** A wait is any of: `jobSystem.wait`, a
nested `parallelFor`, or a JobCounter join.

A `thread_local`, or a `PerWorker::local()`, taken before the wait then points at the wrong thread's slot. Two jobs can end up
sharing one scratch buffer, or a write can land in a slot another job is reading.

## When a `thread_local` IS allowed

A `thread_local` (or a held `PerWorker::local()` reference) in job code is allowed on two conditions:

1. The code between taking it and its last use never waits.
2. A `ThreadLocalScope` (Threading, debug-only) is alive over that whole span.

The pin asserts at any fiber park or inline job on the thread. A wait added later is then caught at once, instead of
corrupting scratch.

Examples of the pattern: the Nav chunk solve's heap (`Code/Nav/Private/Field.cpp`), the entity batch job's staging
(`Code/Entity/Private/World.cpp`), every script entry point (`Code/Entity/Private/Components/ScriptComponent.cpp`), and the carriers'
road-search context in the readiness checks (`StructureSystem::t_roadContext`, `Code/Game/Private/RoadGraph.cpp`).

## When the wait cannot be ruled out

Use one of these instead:

* **Consume inline.** `SpatialIndex::forEachInSphere` and `forEachInFrustum` hand every hit to a callback straight out of the
  traversal. A probe then needs NO result buffer. Every game and entity probe works this way now.
* **Owner-sliced scratch.** Use one buffer sized for the whole problem, with each job working its own index range (the
  transport's per-run BFS queue). Or use **one slot per parallelFor CHUNK**: `JobSystem::numChunks(count, grain)` slots, indexed by
  `begin / grain` (the Force merge stagings). Memory then scales with the work, not with the number of contexts.
* **A member of the owning object**, when only one such job is in flight (the labels job's unit list).
* **`PerWorker<T>`**, when a serial phase must DRAIN every slot with `forEach` (a merge). A `thread_local` cannot be
  enumerated from another thread, so every merge staging stays PerWorker.
* **A plain local `oc::vector` or `oc::small_vector`**, when the allocation is cheap enough.

## What is unpinned by design

These cannot carry the scope, or need not:

* The JobSystem's own worker context. It is re-read after every wait.
* Core's profiler, memory-tracker, and allocator TLS. Core and File cannot link Threading, and they follow the thread on purpose.
* `FileSystem`'s main-thread IO scope. It is kept tight around the call, and never around a wait.
* A single-expression `PerWorker::local().push_back(...)`. There is no span for a wait to land in.

## `/Zc:threadSafeInit-`: function-local statics

A function-local `static` that is not constant-initialized has **NO guard**. If two workers reach it at once, that is a race:
a half-built object, or an initializer that runs twice.

**Anything job code can reach must be constant-initialized, or hoisted to namespace scope.** A namespace-scope object has no
per-access guard, and `InitSeg.h` orders it if it needs ordering.

These objects already sit at namespace scope for this reason:

* `forceReferenceBudget` and `forceSphereFold` (`Code/Force/Private/ForceSystem.cpp`), reached from the merge parallelFors.
* The `"<none>"` string of `AnimStateMachine::getCurrentStateName` (Animation), reached from a script thunk on workers.
* `layerNames()` (Physics), reached from the terrain collider's tile-build jobs.
* `g_bodyLifecycleMutex` (`Code/Physics/Private/Convert.ixx`). A `std::mutex` is constant-initialized, so static init is safe.
  It sits at namespace scope for the same reason.
