# Spatial: visibility stamps, culling and occlusion

What is visible this frame: the stamp passes (Main, Near, Shadow, the SIM LOD tiers), the parallel traversal that writes them,
the visible-set hand-over to the World and the terrain streamer, the culling tweaks, and the CPU software occlusion.

**Code:** `Code/Spatial/Private/Query.cpp` (`SpatialIndexState::update`, `markVisibleSet`, `traverseParallel`, `queryUpdateTiers`),
`Code/Spatial/Private/SpatialIndexState.ixx`, `Code/Spatial/Private/Occlusion.cpp` / `Code/Spatial/Private/OcclusionState.ixx`; tweaks `Spatial/Culling`, `Spatial/Occlusion`, `Spatial/Stats`
(`Code/Settings/Private/Spatial.cpp`).

**See also:** [CONTEXT.md](CONTEXT.md) (the order of the update call, the kick/join window, layers, the spawn guard),
[CellBlocks.md](CellBlocks.md) (the hierarchy and the testers), [Entity SimLod](../Entity/SimLod.md) (what the World does with the tiers).

## Visibility stamps

Eight stamp passes (`ESpatialPass`), each with its own stamp generation. **Each `markVisible*` call
invalidates that pass's previous generation — one consumer per pass by design.**

| Pass | Meaning |
|---|---|
| `Main` | The camera frustum, occlusion-testable. |
| `Near` | A camera ball that keeps off-screen ray-traced geometry (and its shadows) alive. |
| `Shadow` | The Main frustum swept toward the sun by `shadowReach`: off-screen sun shadow casters. |
| `UpdateTier0/1/2` | The World's SIM LOD selection. **Not rendering.** |
| `UpdateRoot` / `VisibleRoot` | The World's ROOT-DEDUPE stamps: "this root is in the current periodic selection result" (advances with the selection job) / "already queued from this frame's visible set" (advances every pass). No visibility meaning — read with the exact accessors only. |

### The stamp storage

* **Stamps are 16-bit** (`SpatialStamp`): a generation counts 1..65534, and `advanceStamp` sweeps the
  pass's pool column back to `SpatialStamp_Indexed` when it wraps, so a stale value can never read as
  current again.
* **The 8 pass stamps of an entry sit together** (`RecordPool::stamps`, one 16-byte
  `PassStamps` per entry, not one array per pass): `getPassMask` / `getPassMaskExact` are one
  `__m128i` load compared against the 8 current generations (`m_visibleQueryId`, 16-aligned) with
  `_mm_cmpeq_epi16`, the spawn guard one more compare against 0 — one cache line per call instead of
  one per pass.
* The pool's other rows: `storeIdx` stays 32-bit (block * 8 + lane) and `gen` stays 32-bit so a stale handle can never match
  a reused slot.

### The index-time stamp

**The index-time spawn-guard stamp covers Main, Near and Shadow ONLY.** The tier passes get `SpatialStamp_Indexed`
and the root passes stay 0 when the entry is indexed: their generations advance with the World's periodic selection, so a
"current" stamp made here would read as a real tier 0 (or "root already held") for frames.

### Reading the stamps

Read back with `getPassMask` / `isVisible` (both apply the spawn guard), or with the exact-compare
variants of [SIM LOD hooks](#sim-lod-hooks). `SpatialPassBit_*` are the bits; `SpatialPassBits_UpdateTiers` is the tier mask.

## Multithreaded traversal (`traverseParallel`)

`markVisibleSet`, `markVisibleSphere` and `queryUpdateTiers` run `traverseParallel`
(`Code/Spatial/Private/Query.cpp`):

1. The top level is a handful of huge cells, so a **serial frontier expansion** splits the tree until
   it holds `numWorkers * 4` independent subtree roots — **4× over-partitioned so the shared
   parallelFor cursor can rebalance around expensive roots**, since the cells around the camera hold
   most of the visible world. It classifies cells and emits the upper cells' own few entries as it
   goes.
2. A **grain-1 High `parallelFor`** runs `traverseCell` per root. `"Spatial traverse chunk"` spans
   show on the worker tracks. High because the render gate waits on these stamps.

### The emits

Every emit gets the hit's lane, `(block, lane, decode, passes)`, and reads only what it needs from it: the userData
(queries), the pool slot (stamps), the layer byte (the collect lists), the position relative to the reference
(`lanePos(decode, ...)`: `queryNearest`, the tiers). `passes` is bit 0 for a one-pass tester; the Main + Shadow tester sets
bit 0 for Main and bit 1 for Shadow.

A chunk-aware emit `(block, lane, decode, passes, chunk)` gets `prepareChunks(n)`
before any emit with `chunk < n`, so a caller can keep an owner-sliced list per chunk (slot 0 = the
serial expansion, `1 + ` the chunk's first frontier index = the fan-out).

### Why it is thread-safe

* **Thread-safe by structure:** an entry lives in exactly ONE cell, so no two roots ever stamp the same
  slot; the cell maps only mutate in `commitFrame`; and the stamp is a pure store.
* A caller outside the
  kick/join window (`queryUpdateTiers`) needs no lock either: registrations never move the pool rows
  (see "The record pool" in [CellBlocks.md](CellBlocks.md#the-record-pool)).
* The `m_frontier` scratch allows ONE traverseParallel at a time: the cull
  job's, or the post-update selection's, never both in flight (the selection is joined before the
  spatial kick).
* Per-traversal
  counters (`TraverseStats`) accumulate locally and merge once, since traversals run concurrently
  (script queries on workers, the fan-out). `OcclusionBuffer`'s hidden-cell counter is atomic with a
  plain-int mirror for the tweak panel, which binds a raw `int*`.

## The visible set hand-over (`setVisibleCollect`)

The Main frustum stamp also COLLECTS: with `setVisibleCollect(layerMask, slot, what)` set, the
stamp lambda appends every hit carrying one of that slot's layers to the slot's owner-sliced
per-chunk list (list 0 for the serial expansion, 1 + the chunk's first frontier index for the
fan-out), merged once inside the job. A slot collects either **`ECollect::Handles`**
(`visibleHandles(slot)`) or **`ECollect::UserData`** (`visibleUserData(slot)`: the value is read from
the lane IN THE JOB and zeros are dropped, so neither the job nor the consumer's walk touches a pool row for it — but it
gets a value, not a live check, and must tolerate an entry that changed or died since the stamp).

**Two collect slots** (`NumVisibleCollectSlots`):

* slot 0 — the World's (`SpatialLayer_Entity`, Handles, the default arguments): entities die in the
  destroy windows between the join and the World's pass, and `userData(handle)` reads 0 for those.
* slot 1 — the terrain streamer's (`SpatialLayer_Terrain`, UserData): the `Resident*` of its chunks
  and the tagged `RenderNode*` of the ocean's sectors, pushed in ONE walk by `TerrainStreamer::render`'s
  job (a 0 userData never enters the list) — see [Procedural TerrainStreamer](../Procedural/TerrainStreamer.md).

**This is how the World selects what is on screen every frame without a traversal of its own**, and
how the streamer and the ocean push their on-screen geometry without walking it all.

### List lifetime and `visibleCollectGeneration`

The lists are valid from `joinUpdateJob` until the next kick, and a FROZEN cull keeps the last list,
like the stamps. **`visibleCollectGeneration()`** counts the list rebuilds (real Main stamps only —
not while culling is Off, frozen or the view invalid). An owner whose userData is an object ADDRESS
retires a dying object instead of freeing it: everything that draws goes at once, the memory stays
until the generation moves past the value at retirement — from then on no list can name it. The
terrain residents and the ocean grids work this way.

### `skipStampedIn`

`forEachInSphere(..., skipStampedIn)` drops hits currently stamped in any of the given passes (exact
compare, read in the traversal): the terrain's shadow ball skips what the Main set already pushed.

## The Near ball's hysteresis

The Near ball barely changes frame to frame, so it is inflated by `nearSlack` (16 m) and requeried
only once the camera has moved that far — **or every 30 frames**, which keeps off-screen MOVERS from
staying unstamped: they can enter the ball without the camera moving
(the end of `SpatialIndexState::update` in `Code/Spatial/Private/Query.cpp`).

Terrain rides the Main stamp but **skips the Near ball**: main-culled terrain keeps its shadow and GI
passes unconditionally.

## The Shadow pass

A caster shadows the visible ground when it sits UP-SUN of it, so the Near ball (centred on a camera
that may hang far above the scene) is the wrong shape for shadow relevance. `update()` therefore
stamps a third render pass every frame: **the inflated Main frustum swept toward the sun on the
horizontal plane by `shadowReach`** — the Minkowski sum with that segment, which keeps the face
normals and moves only the planes facing against the sweep (by reach × −(n·s)). The sun direction
rides in `CullView::sunDirection` (the renderer fills it in `setFrameView`); a near-vertical sun skips
the sweep (and the pass: its stamps stay as they were). No occlusion test: a caster hidden behind a wall still casts.
`Shadow`-only entries push `PASS_SHADOW` alone (Entity.cpp); Near-only still pushes `PASS_SHADOW | PASS_GI`.

**The swept frustum CONTAINS the Main one** (same planes, some moved out, a longer band), so both stamp in ONE traversal
(`DualFrustumTester`, `markVisibleSet` with a shadow frustum): one descent, one hash probe and one classify per cell instead of
two. Its active mask holds both: bits 0–6 Main, bit 7 "Main ruled out" (outside Main, or occluded - the subtree still runs for
Shadow), bits 8–14 Shadow; outside Shadow is outside both. A plane the sweep did not move gives both passes the same answer,
so `test8` and `classify8` test it once. Occlusion prunes Main only.

## Culling config (`Spatial/Culling` tweaks)

All Spatial tweaks are `SpatialSettings` = `Globals::settings.spatial` (`Settings.Spatial`, registered in
`Code/Settings/`): `culling`, `stats` (the readouts the index writes, `SPATIAL_STATS` builds only - see Stats in
[CONTEXT.md](CONTEXT.md#stats)), `occlusion`, `stress`. `Spatial:SpatialTypes`
re-exports `Settings.Spatial`, so `ESpatialCullMode` / `SpatialCullingConfig` / `SpatialStats` reach every
importer of Spatial. The index binds `m_culling` / `m_stats` as references to them.

| Field | Tweak | Default | Notes |
|---|---|---|---|
| `mode` | `Mode` | `Cull` | `Off` / `StatsOnly` / `Cull` / `MainOnly` (debug — visibly breaks off-screen shadows and GI). |
| `freeze` | `Freeze` | false | Stop re-stamping and fly around to inspect the culled set. |
| `margin` | `Margin` | 4 m | Frustum inflation masking the one-frame stamp latency. |
| `nearRadius` | `Near radius` | **0** | Ray-tracing (and RT shadow) relevance range around the camera. |
| `shadowReach` | `Shadow reach (m)` | 60 m | Shadow pass: how far the view frustum is swept toward the sun; 0 = off. |
| `nearSlack` | `Near requery slack` | 16 m | Near-ball inflation and requery threshold; 0 = every frame. |
| `maxDist` | — (not a tweak) | overwritten | Set from the camera far plane every update. |
| `skinnedRadiusScale` | `Skinned radius scale` | 1.5 | Animation can exceed the bind-pose bounds sphere. |

## SIM LOD hooks

**The SIM LOD tiers are NOT stamped by the cull job.** `update()` stamps Main, Near and Shadow only. The `UpdateTier` passes are
stamped by the World's selection job through `advanceUpdateTiers` + `queryUpdateTiers`, off the frame-critical path.

`advanceUpdateTiers()` opens a new stamp generation for the three `UpdateTier` passes and `UpdateRoot`
— the World's selection job calls it once per selection, and NOTHING else stamps those passes, so the
stamps stay current until the next selection (which may be several frames later).

`queryUpdateTiers(center, queryRadius, tierRadius[3], horizontal, layerMask)` is ONE PARALLEL
traversal of the ball (`traverseParallel`) that stamps every hit in each tier
whose radius exceeds its distance to the center (nested balls; a `tierRadius` <= 0 is never stamped
by that ball; `horizontal` = XZ distance) and returns the hits' userData as **one owner-sliced list per
traversal chunk** (`m_tierHitChunks`, some empty, valid until the next call). The World runs its
spheres IN SEQUENCE (the frontier scratch allows one traversal at a time) — **the stamps are pure
stores, so overlapping balls stamping the same entry is fine.** The distance test is
center-to-center (the entry radius only widens the query ball).

The accessors that exist purely for the World's selection logic:

| Accessor | Difference from the normal one |
|---|---|
| `getPassMaskExact` | **No spawn guard** — a never-stamped entry reads as in no pass. |
| `hasStamp` | Whether a real generation was EVER written in a pass (neither the spawn-guard 0 nor `SpatialStamp_Indexed`). For the tier passes: "the selection job placed this entry at some point" — the World derives a fresh entry's tier from the distance instead. |
| `isStampedCurrent` | Single-entry exact compare. |
| `stampCurrent` | Single-entry stamp (a pure store, job-safe); the selection job marks the ancestors of every hit with it. |
| `stampCurrentOnce` | Stamp + "was it not current before" as ONE atomic exchange: of several jobs reaching the same root exactly one gets true. The World's root dedupe. |
| `advanceStamp` | Opens a new generation for one pass (the World: `VisibleRoot`, every pass). |
| `isAlive` | Whether a root the post-update selection found still exists when the next pass uses it. |

See [`Docs/Context/Entity/SimLod.md`](../Entity/SimLod.md).

## CPU software occlusion

`Spatial:Occlusion` (+ `:OcclusionState`), `Globals::occlusionBuffer`, Spatial/Occlusion tweaks, **default off**.

The largest triangles by area of static mesh colliders — extracted by
`OcclusionBuffer::extractOccluders`, registered by PhysicsComponent through the RAII
`SpatialOccluder` — rasterize camera-relative into a **256×144** CPU depth buffer plus **8×8**
max-depth blocks. Default budget 2048 triangles (`Max occluder tris`).

It plugs into the Main stamp as `IOcclusionTester`, so occluded cells drop from the MAIN pass only.

**Everything is conservative toward "visible":** pixel-center coverage under-rasterizes occluders,
the block mip keeps the FARTHEST depth, and any near-plane crossing reports visible.

> The renderer's projection is REVERSED-Z, so `update` flips the z row back to standard orientation
> (`z' = w - z`) before handing the matrix to the rasterizer — for the rasterizer ONLY
> (the `"Occlusion raster"` scope in `Code/Spatial/Private/Query.cpp`).

`addOccluder` / `removeOccluder` take a mutex: they run concurrently from spawn jobs
(PhysicsComponent spawn and resume), while `render()` runs in the cull window where no spawn is
legal.

## Not yet built: leaf-cell slicing in the fan-out

The expansion stops at leaves: a narrow view over a few big
cells yields fewer roots than `numWorkers * 4`, and one root can hold most of the work. Splitting a
leaf's block chain (indexable by block) into slices would fill the workers for that case.
