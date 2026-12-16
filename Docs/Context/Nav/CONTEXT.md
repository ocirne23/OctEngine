# Nav

> Library documentation for `Code/Nav/`.
> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

Sparse per-TEAM fields for crowd pathfinding: the distance field to the nearest enemy (`TeamField`), the crowd flow lanes
(`FlowField`) and the pressure (`PressureField`), the obstacles and sources the game feeds in, the build jobs, and the
`Nav/*` tweaks. Links Threading only.

**Entity-agnostic by design.** The GAME feeds obstacles and sources — it knows footprints and teams —
and UNITS read the results from the parallel entity pass. This library knows nothing about entities.

**Code:** `Code/Nav/Private/System.cpp` + `Code/Nav/Private/System.ixx` (`NavSystem`), `Code/Nav/Private/Field.cpp` + `Code/Nav/Private/Field.ixx` (`TeamField`), `Code/Nav/Private/Density.cpp` +
`Code/Nav/Private/Density.ixx` (`FlowField`, `PressureField`), `Code/Nav/Private/Grid.ixx`, `Code/Nav/Private/ChunkMap.ixx`. The feed: `GameMatch::gatherNavFeed` in
`Code/Game/Private/Match.cpp`. Tweaks: "Nav".

`Globals::navSystem` sits in init_seg `OC_SEG_NAV` and is the first global to destruct; its dtor
waits on in-flight build and seed-path jobs.

## The documentation files — to change X, read Y

| To change | Read |
|---|---|
| What an obstacle / wall / gate / ship rail does to a field, the field builds, the flow and pressure fields, the `Nav/*` tweaks, the nav debug draw | this file |
| The player's move order (goal fields), the lanes (A* seed paths), the rate limiter, who asks for a lane | [SeedPaths.md](SeedPaths.md) |
| How a unit picks a heading, gets unstuck, follows a target; the `Game/Nav` tweaks | [Steering.md](Steering.md) |

## What it holds

| Field | Per | Mutability |
|---|---|---|
| `TeamField` | team (`MaxTeams` = 8), plus one obstacle-only **raster**, plus goal fields by key | **Immutable once built.** Built on a job, published by a pointer swap on main. |
| `FlowField` | team | Mutable. Units splat into it from the pass; the field-step job steps it. |
| `PressureField` | team | Mutable. Units inject; the field-step job diffuses. |

### Thread contract

* `setGoal` / `clearGoal` / `update` / `drawDebug` / `seedPath` / `requestSeedPath` are **MAIN
  THREAD**, outside the entity pass. `seedPath` only QUEUES: its A* runs on a `"Nav seed path"`
  job and `update` writes the finished lanes (see [SeedPaths.md](SeedPaths.md)).
* `setObstacles` / `setTeamSources` are main thread OR **the game's nav-feed POST-UPDATE job** (Sim
  batch): that batch runs from the end of the frame until the next frame's Sim join, when nothing on
  main touches Nav, and the field-step job in the same batch holds only the fields — so the
  change-detect compare and the source copy run off main. The batch joins before the next `update`.
* `teamField()` / `goalField()` / `raster()` / `flow()` / `pressure()` reads are **worker-safe during
  the pass**, because the published pointers and the goal key map only change inside `update()`.

### Scope

Server and single-player only: units gate on authority, and clients feed obstacles only.

## Inputs from the game

`GameMatch::gatherNavFeed` (`Code/Game/Private/Match.cpp`) rebuilds both lists
as a POST-UPDATE job (`EPostUpdateBatch::Sim`, joined before the next frame's entity-change drains)
and calls the setters from that job; Nav change-detects them there. The unit sweep is SLICED over
the "Rebuild interval" (`rebuildInterval()`), publishing once per cycle — sources are only ever
consumed at that cadence.

Clients run no unit sim: the feed there stages **obstacles only**, for the local player's goal field.

### `NavObstacle`: blocked, breachable, gates, walkways, edge walls

An XZ AABB plus a `cost` byte:

* **0 = Blocked**, impassable.
* **Non-zero = BREACHABLE.** Its cells stay walkable at a `(1 + cost)` step multiplier, rasterized in
  a second pass after the Blocked stamping and never overriding Blocked. So the Dijkstra routes
  THROUGH it where the detour around is longer, while steering, density and line-of-sight treat only
  Blocked as a wall — **the game's walls, which units then walk into and chew down.**
* **`openFor`** (a bit per team): the obstacle is OPEN for those teams. The field of team T is walked by the other
  teams, so `rasterizeObstacles` leaves out of it every obstacle open for a team other than T (`BuildParams::fieldTeam`,
  the slot index of a team field; a filtered copy, `m_filteredObstacles`). The raster and the goals (`fieldTeam` -1)
  keep every obstacle, so a lane's A* still pays a gate's breach cost (its line-of-sight shortcut passes it anyway).
  **The game's gates:** open for their own team.
* **`wallFor`** (a bit per team): a breachable obstacle that is a WALL (Blocked) in the fields those teams walk AND in
  the raster and the goals; only the other teams' walking keeps its breach cost. So steering, line of sight and the
  lane A* all go around it. **The game's walkways:** a wall for their own team (the enemy still routes through and
  bites them).
* **`edges`** (bit 0 +X, 1 -X, 2 +Z, 3 -Z): non-zero = no cell obstacle but EDGE WALLS - those sides of every cell it
  covers are walls (`Chunk::walls`, stamped serially in `rasterizeObstacles`; no cost). **The game's ship rails:** the
  rail tile is walked, its outer sides are never crossed. Details below.

**How edge walls work.** No step crosses one: the flood
(`floodSolveChunk`, its boundary imports too), the descent (`sample`, `steerPoint`), the A* (`findPath`) and the line
of sight (the DDA's every cell step) - a diagonal step when any of the four edges around its corner is a wall
(`walledStep`: symmetric, so the flood's fixpoint stands). They apply in the fields the `wallFor` teams walk, in the
raster and the goals, and in every field with `wallFor` 0.

THE COST stays where the walls are: a field with none
checks nothing (`m_hasWalls`), and in one with walls only a chunk flagged `wallsNear` (it holds a cell within one cell
of a wall) does - the flood solve of any other chunk, and a `sample` / `stepWalled` from a cell in one, skip the
checks after one flag read. Steering's raster probes (`avoid`, `wallPush`, `freeDistance`) do not see them: the bodies'
colliders stop a walker there.

### `NavSource`

`pos`, `stopRadius` (footprint half; it seeds every cell it covers, so a wall is a
target too), `id`, `kind`:

| kind | Fed by |
|---|---|
| 0 | structures (alive, not the invulnerable Base; walk-through pieces — cables, crossings, solars — are excluded) |
| 1 | player capsules — our own plus every client twin |
| 2 | a goal destination (set by `setGoal`) |
| 3 | units, from the World's root list (every unit is a root) — **no spatial sweep**, and **CULLED to units with another team's unit or player within "Game/Nav/Nav unit source reach" (64 m, a coarse cell hash: reach .. 2× reach)** — a unit's field is only ever read by other teams within `navFollowRadius`, so far ambient enemies contribute nothing but flood area |

## Grid

* 2D over XZ, **2 m cells** (`CellSize`) — the same as the game's structure grid and Spatial's
  finest cell.
* **16×16-cell CHUNKS (32 m)** in `Nav::ChunkMap<T>`: open-addressed `uint64 → unique_ptr<T>`, the
  Spatial CellMap pattern. **Values are heap-owned, so growth never moves a chunk.** Chunks are
  POOLED inside the map: `reset` / `erase` park them, `getOrCreate` re-initializes a parked one, and
  `reset` keeps the table capacity — so a rebuild or an evict/regrow cycle allocates nothing once the
  peak is reached. The team fields ROTATE too (`TeamSlot::live` / `retired`): `kickBuild` rebuilds
  into the field the last publish retired unless a seed-path job still holds it.
* Chunk key = 28-bit packed chunk coords (`Nav::chunkKey`), sign-extended on the way back.
  `Nav:Grid` is pure coordinate math.
* **Storage scales with ACTIVE AREA, not world size** — several far-apart battle sites coexist and
  cost nothing at each other.

## `TeamField`

`Code/Nav/Private/Field.ixx`. Per chunk, three parallel arrays:

| Array | Meaning |
|---|---|
| `cost[256]` | u8 — 0 free, `Blocked` (255), else an extra step multiplier `(1 + cost)`. A clearance ring of `clearanceCost` hugs walls off. |
| `dist[256]` | u16 fixed-point at `DistScale` 8 units/m — **geodesic** distance to the NEAREST source of that team. u16 gives 8 km of reach. |
| `src[256]` | u16 index into `sources()` — WHICH source won. |

**One cell read therefore gives a unit of any OTHER team both "which way to the closest enemy" and
"which enemy", nearest by walking distance around walls rather than as the crow flies.**

Built by a radius-bounded multi-source Dijkstra: 8-connected, no corner cutting, seeds = every cell
of each source's footprint, stopping past the build radius. **The front CREATES chunks as it goes, so
a field is exactly as big as its reach.**

### The build is internally multithreaded

1. `rasterizeObstacles` pre-creates every reachable chunk serially, then parallelFors the Blocked
   stamping (per obstacle), the breachable stamping (per obstacle) and the clearance ring (per
   chunk) — racing writers all write the same byte value. **Which cells a box covers** (an obstacle, an edge wall, a
   source's seed square) is `cellsCovered` (`Code/Nav/Private/Grid.ixx`): the box's edges move in by up to 10 cm (at most a quarter of
   the box), so a footprint on the cell lines covers exactly its cells. Tried a 1 mm margin, dropped because far from
   the origin (11 km: a float step is ~1 mm) a 2x2 building blocked a third column of cells.
2. The flood is a **CHUNK-WAVE Dijkstra**. Each wave parallelFors `floodSolveChunk`: a 256-cell
   mini-Dijkstra to the chunk's LOCAL fixpoint, writing ONLY that chunk, with a local lazy heap of
   packed `(dist<<16|idx)` u32s.
3. A serial step turns each solve's `borderImproved` mask (8 dirs) into the next wave, creating
   chunks the front wants to enter.

**Distances only decrease and the relaxation fixpoint is unique, so the waves converge to EXACTLY
the serial Dijkstra's result.** Cross-chunk reads race benignly — aligned u16, monotone-decreasing
min — and a missed improvement just re-queues the chunk.

### The build is STEPPED across frames

`beginBuild` (raster + seeds) runs in the `"Nav build"` job together with the first chunk budget;
the front (`m_wave`/`m_nextWave` plus `m_waveCursor`) lives in the field, and `NavSystem::update`
submits one `"Nav build step"` job per frame with a CALCULATED chunk budget (`buildStepBudget`):
**the last completed build's chunk total × dt / "Build spread (s)" (0.25 = the rebuild interval),
rounded up** — so a build costs the same slice of every frame and lands just as the next rebuild is
due; a build that grew runs a few extra frames at that slice, a slot with no history (its first
build) runs in one step.

A wave is cut wherever the budget runs out and its remainder resumes next
step (the unsolved remainder keeps `waveDirty`, so it cannot be double-queued, and it reads the
improved neighbours when its turn comes — relaxation order never changes the fixpoint) — until
`isBuildDone`, then publishes. **The wave parallelFors run at LOW priority**, so the chunk solves
fill the gaps between entity batches instead of competing for workers. A dirty obstacle set still
waits for the in-flight builds to finish (bounded: no NEW build kicks while it is dirty), then
re-kicks all.

### The build is pre-emptible

A build is also **pre-emptible** (see pre-emption in [Threading Scheduling.md](../Threading/Scheduling.md)). Every
`parallelFor` in it — the three raster
phases and the waves — runs at the build's own LOW priority, so their automatic between-chunk
points yield to Normal work as well as High; explicit points sit at every raster phase boundary,
after the raster, every 64 sources of the seed loop, and after each wave's serial queueing in
`stepBuild`. Nothing is half-done at any of them — the front lives in members. The field-step job
adds one per team gather. `floodSolveChunk` and the seed-path A\* carry a `ThreadLocalScope` and
therefore have NO points inside; their granularity is the chunk / the job.

> **STANDING RULE for anything inside these jobs: gather buffers must be STACK locals or members,
> never `thread_local`** — unless the code between taking and last using it provably never waits,
> AND a `ThreadLocalScope` pins it (the chunk solve's `heap` in `floodSolveChunk` and the seed-path
> job's `PathScratch` are the only such buffers). A parallelFor wait parks the fiber, and the worker
> may pick up another team's job and clear a shared thread_local mid-use; the pin asserts at that
> park.

### Reading it

| Call | Notes |
|---|---|
| `sample(xz, seed)` | 3×3 lowest-neighbour scan crossing chunk borders → `{valid, dist, srcIndex, descentDir}`. **`seed` jitters ties** so a plateau equidistant between two sources does not stall a whole crowd on one line. `descentDir` is zero AT a source. |
| `sourceAt(i)` | Names the target. |
| `isBlocked`, `lineOfSight(a, b, radius)`, `freeDistance(a, dir, maxLen, radius)`, `wallPush(xz, range)` | Raster reads, any thread. `radius > 0` also tests the two parallel offset lines — a body, not a point. |
| `findPath(from, to, maxExpand, radius, outPath, scratch)` | A* string-pulled into a minimal polyline. **NOT for per-unit use** — this is the one-shot planner behind `seedPath` (`maxExpand` 8192 there). `scratch` is the caller's `PathScratch` working set. |
| `steerPoint` | String pull for one walker along the descent; the player's move order uses it. |
| `avoid`, `chooseSide` | Raster-only walker helpers (no current caller). `avoid` picks the nearest clear whisker (±30/60/90/120°) and carries a `side` hysteresis so a slide along a long wall does not flip-flop. `chooseSide` is deterministic from geometry, **so a whole group agrees**. |

### `CostWindow` — the per-tick raster snapshot

In `Code/Nav/Private/Field.ixx`. `snapshotCosts(centre, radiusCells, out)` fills a stack-local
window with a handful of chunk lookups and row copies.

**Why:** the chunk-hash helpers pay a `find()` PER CELL, and a steering unit makes 100+ such reads
per tick. After the snapshot every probe — whisker march, body and corner samples, wall push — is a
plain array read.

`MaxRadius` is 15 (31×31 = 961 bytes, meant for the caller's stack). **Cells outside the window read
as OPEN**, the same rule `costAt` has for absent chunks, so size the radius to cover the longest
probe.

## `NavSystem::update` (main)

Runs in the kick/join window right after `physics.update`, before the game tick and `world.update`
(`Code/App/main.cpp`). A build published here is read by the same
frame's game tick and entity pass.

1. Retire expired seed stamps and **apply the seed plans whose A\* job finished** (`applySeedPlans`:
   the lane + trough writes, in queue order).
2. **Publish** finished builds — a `shared_ptr<const TeamField>` swap — or submit the next build step
   of an unfinished one. Workers only ever read published pointers, which change only here. Then
   expire idle goals.
3. **Swap the obstacle snapshot** if dirty — but only while NO build is in flight, since every job
   shares it. A dirty obstacle set waits for the fleet to drain, then marks every field dirty.
4. **Kick one Low-priority `"Nav build"` job per due slot.** A slot is due when nothing is published,
   or when the "Rebuild interval" has elapsed AND (its sources changed — id/kind, or moved more than
   half a cell — or the raster changed, or it is periodic). **The interval gates the dirty path too:**
   thousands of moving unit sources are dirty every frame, which would chain builds back to back.
   A team with no sources publishes null and units fall back to the local search. **A rebuild of a
   published field also waits out a physics-step frame** that a step-free frame follows
   (`JobSystem::deferFromPhysicsFrame`), so the first chunk's job does not land next to the solver
   tasks; a slot with nothing published kicks at once.
5. **Queue the flow and pressure steps as ONE POST-UPDATE JOB.**

### The field steps are a post-update job

`runFieldSteps` (`Code/Nav/Private/System.cpp`), queued through
`submitPostUpdate` in the `Sim` batch, so main kicks it just before `present` and joins it before
the next frame's entity-change drains.

* That window — present, the frame mark, the fence/vsync wait, the next frame's input stretch — is
  **a stretch where no game code touches Nav**, so the job has the fields to itself. NOTHING waits on
  it during a frame and no writer can overlap it.
* **The entity pass therefore samples fields built from the PREVIOUS frame's splats and seeds** — one
  frame of staleness, bought for a step that costs main nothing.
* Teardown is safe without a fence: by the time `clear()` or `~NavSystem` runs, main has left its
  loop and done the final `joinPostUpdateJobs`, and a batch still unkicked in the queue is dropped by
  `JobSystem::shutdown` without ever being invoked.
* It runs on a JOB FIBER and its nested parallelFors park it, so **everything in it is STACK locals
  or members** per the standing rule.

**Inside, the work is PER-CHUNK across ALL teams**, two barriers total:

1. Each field's serial pre-work: `beginStep` — drain the touch queue, flip buffers, evict idle
   chunks, gather `StepItem`s, snapshot `prevActive` — stashing this step's parameters on the field
   so a `StepItem` stays small.
2. ONE `parallelFor` over **every team's** flow chunks (`"Nav flow step"`, grain 2, Low).
3. A barrier, then ONE over every team's pressure chunks (`"Nav pressure step"`).
4. `endStep` flips pressure.

One team's lone big field therefore does not serialize behind the empty ones. **The flow phase must
fully settle before the pressure phase**: the pressure→flow push splats ATOMICALLY into flow write
buffers that the flow tasks write plainly.

A chunk task writes only its own write buffer, peak and touched flags, and reads neighbours' READ
buffers. Growth requests ride the field's `TouchQueue` — a BOUNDED lock-free append (256 keys, one
atomic bump, 2 KB per field; a request past the cap is dropped and re-issued by the next splat) —
and materialize before the NEXT step; the front moves well under a cell a frame, so the delay is
invisible. The step job's gathered `StepItem` lists and the `ChunkMap`'s eviction scratch are kept
members, so a step allocates nothing.

## `FlowField`

`Code/Nav/Private/Density.ixx:53`. Fixed-point `int16` at `Scale` 1024 (±32 m/s summed per
cell), double-buffered. The seeded lanes written into it are in [SeedPaths.md](SeedPaths.md).

* `splat(xz, velocity)` is worker-safe (atomic adds). The read buffer is an **EMA of the splatted
  velocities**, so the steady state is the velocity itself, not a sum.
* Fading is **FRAME-RATE INDEPENDENT**: configured as a HALF-LIFE in seconds, not a per-frame factor,
  and the splat gain that feeds the EMA derives from the same step.
* `sample(xz, raster)` is a 3×3 mean (centre weighted double) that **leaves BLOCKED cells out of the
  average entirely instead of averaging them in as zero** — inside a one-cell gap two thirds of the
  neighbourhood is wall, and averaging it in would cut the lane's strength to a third exactly where a
  unit most needs to believe in it.
* `sampleArea(xz, radiusCells, raster)` is the same idea over `(2r+1)²` open cells: "which way is the
  crowd around here going".
* `maxSpeed` caps a cell's magnitude, because **splats SUM and a milling crowd must not out-shout a
  seeded lane**. A wall cell holds nothing.
* `clearArea(xz, radius)` zeroes both buffers. No current caller — a fresh order seeds its own lane
  instead.

## `PressureField`

`Code/Nav/Private/Density.ixx:128`. A **SIGNED** scalar: positive = jams and crowd presence,
negative = seeded lanes.

* `inject(xz, amount)` is worker-safe. `value()` and `gradient()` are worker-safe reads.
* **ONE current buffer that units read AND inject into**; the other is the step's scratch, flipped by
  `endStep`.
* Diffusion is one Jacobi step read→write per chunk, resolving its own and its 4 neighbour chunks
  ONCE PER CHUNK — after which neighbours are plain array indices, and a chunk whose own and whose
  neighbours' cells are all quiet is skipped outright (that is what `prevActive` snapshots serially,
  since during the step the neighbours' `peak`/`touched` are being rewritten by their own tasks).
* Diffusion is dt-scaled and clamped to the 0.25 Jacobi limit; decay is a half-life. A
  `propagationFloor` stops sub-floor neighbours from propagating or draining.
  > A trough that spreads without paying for it grows until the half-life catches up, and a flat
  > field has no gradient to steer by.
* **Walls are reflective (no-flux), in the diffusion AND in `gradient(xz, raster)`**, which
  substitutes the centre value for a blocked neighbour. **Pass the raster.** Without it a wall reads
  as a plain 0, which against a negative seeded trough looks like a HIGH-pressure spot — and every
  vector near a wall then pushes away from it.
* `lowestNearby(xz, radiusCells, raster, out)` finds the centre of the lowest-pressure OPEN cell
  around (no current caller).
* **The step PUSHES THE FLOW.** It hands each active cell's gradient to a callback that splats
  `-∇p · gain` into the lanes — one traversal, no second pass re-resolving neighbours through the
  hash. So a jam bends the stream upstream of it, and a seeded trough sucks the surrounding lanes in.
* Chunks grow where pressure reaches a border cell and evict once quiet.

## Tweaks: `Nav/*`

`NavSettings` = `Globals::settings.nav`, defaults and registration in `Code/Settings/` - `Settings.Nav`. The unit steering's
`Game/Nav` tweaks are in [Steering.md](Steering.md).

| Tweak | Default |
|---|---|
| Enabled | on |
| Field radius | 400 m (the 600 m co-op map, corner to corner from the Base) |
| Rebuild interval | 0.25 s |
| Build spread (s) | 0.25 — a field build is spread evenly over this (per-frame chunk budget = last build's total × dt / spread); 0 = one step |
| Clearance cost | 1 |
| Chunk keep frames | 120 |
| Flow half-life (s) | 5 |
| Flow max (m/s) | 20 |
| Pressure diffusion | 0.1 |
| Pressure floor | 1.6 |
| Pressure half-life (s) | 1 |
| Pressure flow gain 10^x | 0.3 (**the slider is the EXPONENT** — one slider spans 0.01 .. 1000 with fine control at the low end) |
| Seed area (m) | 10 |
| Seed cooldown (s) | 3 |
| Seed max/frame | 2 |
| Seed trough | 20 |
| Seed trough squeeze | 10 |
| Seed range (m) | 20 (0 = the whole path) |
| Debug draw / Debug team / Debug radius / Debug flow min (m/s) | 0 / 0 / 60 m / 0.1 |

## Debug draw

`drawDebug(focus, lineSink)` — renderer-agnostic. "Debug team" 0..7 selects a team field; **8 selects
the local player's move-order goal field**. It draws on the y = 0 plane (Nav knows no terrain): the game's sink
(`GameMatch`, `Code/Game/Private/Match.cpp`) lifts each line end by the ground under it (`groundY`, one probe per 1 m square per frame).

| Mode | Draws |
|---|---|
| 0 | off |
| 1 | Chunk outlines plus descent arrows of the selected field within "Debug radius" of the focus. |
| 2 | **Crowd FLOW arrows** (green → white, longer with strength, scaled against "Nav/Flow max (m/s)" so a reading means the same thing everywhere; hidden below "Debug flow min (m/s)" so the haze does not bury the lanes) drawn over **PRESSURE columns** — a diamond, bar and top diamond, on a **log scale** so a jam does not flatten the map. Jams rise yellow → red; seeded troughs dip in cyan → deep blue. |
