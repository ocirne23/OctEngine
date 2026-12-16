# Spatial

The spatial index (`Globals::spatialIndex`): frustum culling and position lookup (radius, box, ray, nearest queries), **independent
of the entity parent/child hierarchy**. Links Threading (and Settings, for its tweaks).

**Code:** `Code/Spatial/Public/` (the API), `Code/Spatial/Private/` (the state); tweaks `Spatial/*`
(`Code/Settings/Private/Spatial.cpp`).

> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

## The documentation files

| To change... | Read |
|---|---|
| The update call, the kick/join window, registering entries, queries, the threading contract, layers, how entities register | this file |
| What counts as visible: the stamp passes (Main / Near / Shadow / SIM LOD tiers), `traverseParallel`, the visible-set hand-over, culling tweaks, CPU occlusion | [Visibility.md](Visibility.md) |
| The storage and the traversal core: Morton levels, `CellMap`, prefetching, the direct cell path, `RecordPool`, the 8-lane `CellBlock`s, commit (move / index / compact) | [CellBlocks.md](CellBlocks.md) |

## Source layout: the public API split

The same split as RendererVK's ("The public API split" in [RendererVK SourceLayout](../RendererVK/SourceLayout.md)) and Entity's
([Entity CONTEXT](../Entity/CONTEXT.md), which
adds the MSVC rules it follows: each state's `self()` is a member template in the state partition, no state member defined in
another partition). The primary interface `Code/Spatial/Public/SpatialModule.ixx` exports `:SpatialTypes`, `:SpatialIndex` and `:Occlusion` only.

| API (`Public/`) | State / internals (`Private/`) | Friends of the state |
|---|---|---|
| `Code/Spatial/Public/SpatialTypes.ixx`: `SpatialHandle`, `SpatialEntry`, the layers + `SpatialTerrainTag_Ocean`, `ESpatialPass` + `SpatialPassBit_*`, `rebaseFrustum`, `SpatialIndexDesc`; re-exports `Settings.Spatial` | `Code/Spatial/Private/Types.ixx`: `SpatialStamp`, `IOcclusionTester`, `inflateFrustum` (and it re-exports `:SpatialTypes` to every internal partition) | |
| `Code/Spatial/Public/SpatialIndex.ixx` | `Code/Spatial/Private/SpatialIndexState.ixx`: storage, commit, traversals, the cull job (`update`), `markVisibleSet` / `markVisibleSphere`, `unregisterEntry`, the hand-over buffers | SpatialEntry, SpatialStressTest |
| `Code/Spatial/Public/Occlusion.ixx`: `OccluderData`, `SpatialOccluder`, `OcclusionBuffer` | `Code/Spatial/Private/OcclusionState.ixx`: the raster, `render`, `removeOccluder`, the `IOcclusionTester` answer | SpatialOccluder, SpatialIndexState (the cull job) |
| | `Code/Spatial/Private/Morton.ixx`, `Code/Spatial/Private/CellMap.ixx`, `Code/Spatial/Private/RecordPool.ixx`, `Code/Spatial/Private/BlockStore.ixx`, `Code/Spatial/Private/Stress.ixx` | |

A nested state type the API needs is re-published with a type ALIAS (`using ECollect = SpatialIndexState::ECollect;`), not a
using-declaration: MSVC keeps the base's protected access on a nested enum named through a using-declaration.

## The one call the App makes

`SpatialIndex::update(camera, frustum, viewProjRelCamera, sunDirection)`
(`SpatialIndexState::update` in `Code/Spatial/Private/Query.cpp`) is the whole per-frame spatial step, and it
runs **as the High job "Spatial cull"**:

```cpp
Globals::spatialIndex.kickUpdateJob(Globals::rendererVK.setFrameView(camera, viewportRect));
...
Globals::spatialIndex.joinUpdateJob();
```

In order, `update` does:

1. **`commitFrame()`** — applies the cell moves queued during last frame's entity updates.
2. **`m_culling.maxDist = camera.far`** — the main-pass cull distance tracks the render camera's far
   plane, so terrain and entities stream to exactly the view distance rather than a fixed cap.
3. Returns early if the mode is `Off` or `freeze` is set.
4. **Occlusion raster**, when the CPU occlusion buffer is enabled.
5. **The Main and Shadow stamps, in ONE traversal** — Main: the margin-inflated camera frustum over `SpatialLayer_Render |
   SpatialLayer_Terrain` (it also fills the visible-set hand-over lists). Shadow: that frustum swept toward the sun, over
   `SpatialLayer_Render` (see ["The Shadow pass"](Visibility.md#the-shadow-pass)).
6. **The Near stamp** — a camera ball over `SpatialLayer_Render` only, behind requery hysteresis.

The SIM LOD tier stamps are NOT made here — see ["SIM LOD hooks"](Visibility.md#sim-lod-hooks).

### The kick/join window

`Code/App/main.cpp` kicks right BEFORE `physics.update`, next to the renderer's "Begin frame" job, and joins
after the physics step, `audio.update`, `navSystem.update` and the begin-frame join
(`Code/App/main.cpp`).

> **The index must stay QUIESCENT between kick and join. NOTHING added there may touch it** — no
> registers, commits, queries or traversals.

That holds because the entity-change drains, net receive, `game.updatePlayer` and the script context
update above the kick are the last pre-pass writers, and `game.update` and the contact scripts
(`physics.dispatchContactEvents`) run only AFTER the join. The reason it matters: `commitFrame`
relinks cells.

**An INVALID view skips the whole update for that frame** — the first VR frame, where no head view
exists yet. Stamps stay a frame stale (the spawn guard keeps fresh entries visible) and the commit's
pending ops wait one frame.

**Headless** has no cull job, so `Code/App/main.cpp` calls `commitFrame()` directly
(the `else` of the join in `Code/App/main.cpp`) — every entity still registers, so radius queries (script
queries, unit targeting) work server-side.

## `Globals::spatialIndex` API

```cpp
registerEntry(pos, radius, userData, layerMask = 1, spawnVisible = true) -> SpatialHandle
updateEntry(handle, pos, radius)
commitFrame()
```

`SpatialEntry` (`Code/Spatial/Public/SpatialTypes.ixx`) is the move-only RAII wrapper: its `reset` (and its
destructor) is the only unregister - neutralized immediately, unindexed at commit.

**Indexed** = the entry has a lane in its cell's block chain, so a query can find it. `registerEntry` gives a slot and a
handle at once but the entry stays `Unindexed` (`RecordFlag_Unindexed`, no lane, `storeIdx` UINT32_MAX) until the next
`commitFrame` indexes it: the cell maps and the blocks change only there.

### Queries

Read-only and valid between commits:
`querySphere` · `queryAABB` · `queryFrustum` · `queryRay` (a **broadphase** — entries whose bounds
cross the segment) · `queryNearest`, all filling a caller's `oc::vector<uint64>` (`queryNearest`
returns one userData); plus the CALLBACK forms `forEachInSphere` / `forEachInFrustum`, which hand each
hit to a functor straight out of the traversal — **the form to use from job code**: no result buffer,
so nothing `thread_local` rides a fiber that may resume on another thread (zero-allocation type
erasure). **Do not wait inside the callback.** Every game/entity probe uses them.

**Early stop:** a callback that returns `bool`
stops the traversal with `false` (every level of it returns at once: the block loop, the child loop, the direct cells, the top
cells); a `void` callback never stops. The hits come in no distance order, so this is for "any?" searches and for a count that
is reached (the alarms' `anyEnemyUnit`, the placement block test, a bolt's pierce count). The stamp traversals
(`traverseParallel`) never stop: their emits are `void`, so the checks fold away.

A small sphere or AABB query probes its cells directly, with no descent: see "The direct cell path" in
[CellBlocks.md](CellBlocks.md).

### `spawnVisible` — the spawn guard

A never-stamped entry counts as visible **in every pass** until its first real stamp, so a fresh
spawn does not flash invisible during its index + stamp latency.

**Streamed geometry passes `false`** (`RecordFlag_NoSpawnGuard`). Appearing one frame late is
invisible for something that did not exist before, while the guard would leak never-stamped
off-screen entries into the main pass — permanently while culling is frozen. Terrain chunks and ocean
sectors both pass false.

### Threading contract

| Operation | Rule |
|---|---|
| `updateEntry` | **Callable from any job during the parallel entity pass.** A same-cell update of an indexed entry writes only its block lane (4 stores, one line; none when nothing changed); a cell change, or any update of an Unindexed entry, stages a Move into a `PerWorker` pending list. One visitor per entry. |
| `registerEntry` / `SpatialEntry::reset` | Callable from any thread **in the spawn window** (parallel entity spawning). **LOCK-FREE** (see "The record pool" in [CellBlocks.md](CellBlocks.md#the-record-pool)). |
| `query*` | **Lock-free**, also beside concurrent registrations — a spawning worker's script `OnSpawn` may query while another worker registers: the pool rows never move and the cell maps change only at commit. |
| `commitFrame` | Single-threaded, main, outside the pass. |
| `markVisible*` traversals | Lock-free. The kick/join window forbids registration **by contract**. |

The pending ops are deliberately a `PerWorker` (not owner-sliced or a shared queue): the pushes come
from ANY job with no chunk identity to slice by, the per-frame volume is unbounded, and thousands of
pushes on one shared cursor would contend.

## Layers

| Layer | Bit | Contents |
|---|---|---|
| `SpatialLayer_Render` | 0 | Entities that have a RenderComponent. **This is the gameplay-query layer.** |
| `SpatialLayer_Stress` | 1 | Synthetic stress-test entries. |
| `SpatialLayer_Terrain` | 2 | Procedural terrain chunks, ocean clipmap sectors. |
| `SpatialLayer_Entity` | 3 | EVERY registered entity. The World's update-selection layer. |

> **`SpatialLayer_Terrain` entries never carry an `Entity*`** — a terrain chunk's userData is its
> streamer `Resident*` (its node AND its vegetation, AND the river water over it: Procedural RiverSystem's tiles ride
> the chunks), an ocean sector's is its `RenderNode*` **with
> `SpatialTerrainTag_Ocean` (bit 63, above the 47-bit user address range) set**. **Gameplay
> queries must never include that layer** (`Code/Spatial/Public/SpatialTypes.ixx`).
>
> The streamer and the ocean share ONE
> hand-over list (collect slot 1), walked ONCE by `TerrainStreamer::render`'s job, which tells the two apart by the tag
> and pushes every node with its own pass mask; the tag also keeps the sectors out of the terrain's shadow ball. The
> owners keep a dead node's memory until `visibleCollectGeneration` moves on (see
> [the hand-over](Visibility.md#the-visible-set-hand-over-setvisiblecollect)).

## Entity integration

**Every entity registers at the end of `Entity::create`** — parallel-spawn safe and lock-free (see
"The record pool" in [CellBlocks.md](CellBlocks.md#the-record-pool)). The exception is the entity `CullMode` (see
[`Docs/Context/Entity/UpdatePass.md`](../Entity/UpdatePass.md)):
a `RootOnly` root registers one entry over its whole subtree and the subtree registers nothing;
`None` registers nothing.

* Layer `SpatialLayer_Entity` always, plus `SpatialLayer_Render` when the entity has a render node.
* Bounds come from `RenderNode::getWorldBounds`, skinned inflated by `skinnedRadiusScale`; otherwise
  a point at the spawn position. A tree CHILD's bounds go through its ancestors' transforms, so its
  entry is in WORLD space from the start (see Spatial entries in [Entity UpdatePass](../Entity/UpdatePass.md)).
* Headless has no render nodes, so every entry there is a point.
* `updateSelf` refreshes it every visit, and the render gate reads its pass mask.
* Update pushes per-pass masks: Main-visible entities push `PASS_ALL`, Near-only push
  `PASS_SHADOW|PASS_GI` so shadows and GI keep off-screen entities, Shadow-only push `PASS_SHADOW`.

The World's SIM LOD calls into the index (`advanceUpdateTiers`, `queryUpdateTiers`, the exact accessors) are in
["SIM LOD hooks"](Visibility.md#sim-lod-hooks).

## Stats

**Spatial/Stats is filled only in a build with `SPATIAL_STATS=1`** (`SpatialStatsEnabled` in `Code/Spatial/Private/Types.ixx`; the commented
line in `Code/Spatial/CMakeLists.txt` sets it). Otherwise every counter, the per-level loop at commit and the `Clock` reads
compile out (`if constexpr`), and the rows read 0: the counters sat on the traversal's hottest paths.

## Stress harness

`Globals::spatialStress`, Spatial/Stress tweaks: synthetic entries on `SpatialLayer_Stress`, churn,
timed queries, brute-force verification. Stats under Spatial/Stats. **Nothing calls its `update()`**
— the tweaks show in the panel but do nothing until the App drives it.

## Not yet built

* **Parallel LARGE script queries.** Only the `markVisible*` stamps and `queryUpdateTiers` fan out;
  the other `query*` / `forEachIn*` entry points traverse serially (their emit appends to one
  out-vector or runs the caller's callback, and they may run concurrently from script workers, so
  they cannot share the single `m_frontier` scratch). Small ones take the direct cell path; only a
  large ball from a script would gain.
* **Leaf-cell slicing in the fan-out**: see the end of [Visibility.md](Visibility.md).
