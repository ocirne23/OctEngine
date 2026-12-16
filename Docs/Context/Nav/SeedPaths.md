# Goal fields and seed paths (lanes)

> Part of the Nav documentation ([`Docs/Context/Nav/CONTEXT.md`](CONTEXT.md)) — read that first.

How an order becomes a way to walk: goal fields (one destination, used by the player's right-click move order), and seed
paths: one A* plan written as a lane that a whole crowd follows, with the rate limiter that makes per-unit requests cheap and
the list of who asks for a lane.

**Code:** `Code/Nav/Private/System.cpp` + `Code/Nav/Private/System.ixx` (`setGoal`, `seedPath`, `requestSeedPath`, `applySeedPlans`),
`Code/Nav/Private/Field.cpp` (`findPath`), `Code/Nav/Private/Density.cpp` (the lane and trough writes). Tweaks: "Nav" (Seed
area / cooldown / max/frame / trough / trough squeeze / range), table in [CONTEXT.md](CONTEXT.md).

**See also:** [Steering.md](Steering.md) — how a unit uses the lanes, and the request / lane tweaks of "Game/Nav".

## Goal fields

**Keyed by `uint64`, not slot index.**

```cpp
setGoal(key, dest, radius);   clearGoal(key);   goalField(key) -> const TeamField*
static constexpr uint64 GoalKeyPlayer = 1;
static uint64 goalKeyRoute(structureId, waypoint);   // declared, no current caller
static constexpr uint32 GoalExpireFrames = 60;
```

* The SAME `TeamField` with ONE source (kind 2, a destination), **non-periodic**: rebuilt only when
  the destination moves more than half a cell or the raster changes. Radius is per goal (min 10 m).
* **`setGoal` every frame the goal is wanted** — a key not set for `GoalExpireFrames` is dropped
  (only when idle; a building slot waits its turn).
* `GoalKeyPlayer` is the local player's RMB move order. `GamePlayer::tickMovement` sets it each frame
  while an order stands, walks straight while the destination is in line of sight, follows the
  field's `steerPoint` when something stands in between, goes straight line until the field is
  built, and clears on arrival (`Code/Game/Private/Player.cpp`).
* **Works on CLIENTS too** — the nav feed runs there with obstacles only, so the goal field is local.

## Seed paths: one A\*, one lane, the whole crowd

The single most important idea here: **nothing per-unit plans. One A\* writes a lane, and the crowd
follows it.**

`seedPath(team, from, to, speed, laneWidth, clearance)`
(`Code/Nav/Private/System.ixx:67`) plans ONE route with A* over the raster
(`TeamField::findPath` — straight-shot test first, then octile A*, string-pulled by `lineOfSight`),
then writes it in TWO places.

> `laneWidth` is how wide the lane is PAINTED; `clearance` is the **planning** width — how much room
> the planned route keeps from walls. They are separate knobs.

### The A\* is a job; the write is main

`seedPath` returns as soon as it has QUEUED a `SeedPlan` (`m_seedPlans`, heap-owned — the plan
holds a `JobCounter`; applied plans return to `m_seedPlanPool` and are reused with their path
capacity, so the steady state allocates no plans) and submitted the `"Nav seed path"` job (Normal
priority). `TeamField::rasterizeObstacles` likewise keeps its clearance-ring work lists as members
(`m_ringChunks` / `m_ringKeys`), so a rebuild allocates nothing either.

The job touches only the
plan and the raster, and **holds its own `shared_ptr` to that raster**, so a publish on main during
the search cannot free it. It also applies the "Seed range" cut. `findPath` never waits, so the
job's `thread_local` `PathScratch`, pinned by a `ThreadLocalScope` over the call, is valid for the
whole search. **The scratch is allocation-free in steady state:** the cell → node index is
`AStarIndex`, a flat open-addressing table cleared by a generation stamp (never a node-based hash
map, which frees and re-allocates one node per discovered cell on every search), and the node /
open / cells vectors keep their capacity. Only a search larger than any before it on that thread
grows the arrays.

The NEXT `update` whose plan counter is done writes the lane and the trough — on main, outside the
pass, against the CURRENT raster. The only other writer of those buffers is the field-step job,
which runs in the post-update window. **Cost: one or two frames from order to lane,** invisible
next to the step's own frame of staleness. `seedPath`'s `true` therefore means "queued", not "a
route exists" (`false` = no raster yet): a failed search is dropped silently at apply time.
`waitAll` (`clear`, the dtor) joins in-flight plans before dropping them.

### 1 — Into the team's flow as a lane (`FlowField::seedPath`)

* **Max-magnitude into BOTH buffers**, so it is visible to units immediately and survives the next
  decay step.
* The written VECTORS blend between the two segments meeting at each junction, so a 90° corner reads
  as an arc while the polyline stays put — a rounded path could cut a wall corner.
* Blocked lateral cells hand their share to the surviving ones, so **a lane squeezing past a wall
  FOCUSES on its centre instead of thinning**.
* **Constriction boost**: a cell between two blocked lateral cells is written 1.6x harder, since no surrounding
  flow supports it.
* **Never a vector aimed at a wall**: at a one-cell gap the junction blend points at the wall beside the opening.
  The write falls back to the segment direction, then to the straight line to the segment's end.
* The `raster` argument is REQUIRED: a wide lane beside a building would otherwise write flow into
  cells nothing can stand in.

### 2 — As a NEGATIVE-pressure TROUGH (`PressureField::seedPath`)

* **Pressure is where ATTRACTION lives.** Everything reads pressure as "go the other way", so a
  trough pulls units in AND the pressure→flow push sucks the surrounding flow into it — instead of
  the lane only existing where it was drawn.
* `squeezeGain` deepens the trough per BLOCKED cell of the 8-neighbourhood: **a narrow channel is
  where a crowd most needs to be pulled in, and where the flow has no surrounding cells to support
  it**, so a gap ends up several times more attractive than the open stretches of the same route.
* **Min semantics**, so re-seeding the same route is idempotent instead of digging deeper each time.

### The seed range

Only the first "Seed range (m)" metres of a plan are WRITTEN. The A* still runs to the real
destination — a truncated search would pick the wrong way round an obstacle — but a lane far ahead
of the group is stale by the time anyone gets there.

## `requestSeedPath` — the rate limiter

`Code/Nav/Private/System.ixx:75`. **This is what makes a per-unit request affordable.**

* It refuses a plan when one of the same team was already made within "Seed area" of BOTH its start
  and its destination inside "Seed cooldown", and caps plan jobs queued at "Seed max/frame".
* **The test is a DISTANCE, not a bucket test** — two units either side of a bucket border are one
  request — but the candidates come from a hash of recent plans **BUCKETED BY START at exactly the
  dedup radius**, so only the 3×3 bucket neighbourhood is scanned. Constant cost per request, no
  matter how many units ask or how many plans are alive.
* Stamps retire through an **EXPIRY QUEUE**: one global FIFO of `(time, bucket)`. Stamps are made in
  time order and each bucket is append-only at the back, so `update` pops exactly what expired and
  **never walks the map** — usually nothing at all.

## Who asks for a lane

| Caller | Where |
|---|---|
| A fresh RMB move order for the selected units, started at the centroid of their LARGEST CLUSTER (single-linkage flood fill at "Group cluster radius" 12 m — a straggler must not drag the lane's origin off the bulk) | `GameMatch::orderSelectedUnits`, `Code/Game/Private/MatchInput.cpp` |
| Every barracks route change, leg by leg | `GameMatch::seedRouteLane`, `Code/Game/Private/MatchInput.cpp` |
| Each co-op wave, once, at `queueWave` (and again when a save with a pending wave loads) | `Code/Game/Private/MatchCoop.cpp` |
| **EVERY unit on its own jittered timer**, while it walks a ROUTE or a MOVE ORDER (never on a wander) — a unit chasing a HUNTED enemy (nav field / local search / engage) requests one only on `GameUnitParams::huntSeedTeam` (the co-op AI team; -1 = none), so friendly units never carve lanes toward enemies | `SeedRequest` in `Code/Entity/Private/Components/Game/GameUnitComponent.cpp`, drained by `NpcSystem::service` in `Code/Game/Private/Npc.cpp` |

The unit path queues a `SeedRequest{from, to, team, stuck}` every "Seed request interval (s)"
(×0.75–1.25 jitter, random phase at spawn). **The due time is on the SIM CLOCK** (`m_seedDue` against
`Time::getSimElapsedSec`), not a countdown of the tick delta — a throttled tick's delta is clipped by
"Max catch-up", so a countdown runs slow whenever the cap bites. The cadence is therefore independent
of the SIM LOD tier; the tier only bounds it below by its tick rate (1 s at tier 2). Requests are
drained on the main thread by `NpcSystem::service` into `requestSeedPath` at "Order lane speed" — or
"Stuck lane speed" when the unit is stalled past "Unstick after (s)".

**A crowd walking the same way therefore costs ONE plan, and the group's lane keeps up with the group
as it advances without anyone tracking the group.** There is no group re-seed timer.
