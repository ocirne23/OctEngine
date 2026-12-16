# The update pass: the per-entity visit, spatial entries, CullMode, the parallel batches

> Part of the Entity documentation ([`Docs/Context/Entity/CONTEXT.md`](CONTEXT.md)) — read that first.

How every entity is updated each frame: the order inside one visit (`Entity::updateSelf`), how an entity registers in the
spatial index and is culled (`CullMode`), and how `World::update` runs the visits as parallel batch jobs (batches, cost
budget, frame arena, what is safe to write).

**Code:** `Code/Entity/Private/Entity.cpp` (the visit), `Code/Entity/Private/EntityState.ixx`,
`Code/Entity/Private/World.cpp` + `Code/Entity/Private/WorldState.ixx` (the pass).

**See also:**

* [SimLod.md](SimLod.md) — which entities are visited, and the delta each one gets.
* [Spawning.md](Spawning.md) — parallel spawn and destruction (never during this pass).
* [Spatial](../Spatial/CONTEXT.md) — the index itself: layers, visibility stamps, the kick / join window.

## The per-entity visit

`Entity::update` is a thin serial recursive wrapper around **`Entity::updateSelf`, the ONE hot
per-entity visit**:

```
not frozen / paused:  [sim step] GameUnit → GameStructure → GameProjectile → Script
                      → Network → [sim step] Animator → Physics → [sim step] HumanoidAnimator
  ([sim step] = only when delta > 0)
  → compose world transform
  → RenderComponent::place, then the culling tail: refresh the SpatialIndex entry (RootOnly root:
    cached subtree bounds; else the node bounds; no node: the entity position, radius 0),
    push the RenderNode under the pass mask (own getPassMask when Spatial culling mode >= Cull,
    or the mask inherited from a RootOnly ancestor — see CullMode). A node whose OWN pass mask is 0
    (`RenderNode::setPassMask(0)`: its owner hid the mesh, e.g. a building that is rubble) is not pushed)
  → HumanoidAnimator::place → Audio → Particle (not frozen) → Force → Light → emit children
```

A disabled entity returns at the top (after suspending its subtree's physics once). `updateSelf` emits its
children into a caller-supplied vector rather than recursing, which is what lets the parallel pass slice them.

## Spatial entries

**EVERY entity registers at the end of `Entity::create`** — parallel-spawn safe, since registration is
lock-free — **unless its `CullMode` says otherwise (below).**

* Layer `SpatialLayer_Entity` always, plus `SpatialLayer_Render` when it has a render node.
* Bounds come from `RenderNode::getWorldBounds`, skinned inflated by the culling config's
  `skinnedRadiusScale`; otherwise a point at the spawn position. **A tree CHILD spawns in its parent's
  space** (its node too, until its first visit places it), so `create` takes its bounds through the
  ancestors' transforms: the entry is in WORLD space from the start. A child whose entry is indexed before its
  first visit needs a real stamp to be visited (a Global root's children, `simLodSelected`), and only an
  entry at the real place gets one.
* Headless has no render nodes, so every entry there is a point.
* Gameplay queries use the Render layer; **the Entity layer is the World's update-selection layer.**
* Headless still registers and `Code/App/main.cpp` calls `commitFrame()` in place of the cull job, so radius
  queries work server-side.

### `CullMode`

Entity-level `CullMode PerEntity|RootOnly|None` in the `.pre` (`EEntityCullMode`). **It lives on
`EntitySpawnTemplate::cullMode`, not on the entity** (no room in the cache line); the entity reads it
through `spawnTemplate` (`getCullMode`).

| Mode | Registration | Render gate |
|---|---|---|
| `PerEntity` (default) | Its own entry, as above. | Its own pass mask. |
| `RootOnly` | This entity registers ONE entry over the render bounds of its whole spawned subtree. **Everything spawned under it registers nothing** (`hasRootOnlyAncestor`, by template mode — the ancestor registers after its children). | The root reads its pass mask once and hands it down in `EntityUpdateNode::cullPassMask`; a covered descendant does NO spatial work. |
| `None` | No entry. Not inherited by children. | Never culled (`PASS_ALL`). |

* **The subtree bounds are a lazy per-TEMPLATE cache** (`treeCullBounds`, root-LOCAL space, skinned
  nodes inflated; state stored last, benign race like `treeAllocSize`): measured once from the first
  spawned tree (`gatherTreeCullBounds` composes the authored local transforms — child render nodes sit
  in parent-local space at spawn), then placed by the root's world transform every visit. They are
  the REST pose: a limb swing is not added. **HumanoidAnimator BONES count as render nodes
  here** (`HumanoidAnimatorComponent::addRestBounds`). `refreshTreeCullBounds` re-measures.
* An entity WITH an entry always culls itself, also under a RootOnly ancestor (a PerEntity entity
  reparented in). An entity with no entry and no covering root renders unculled.
* **SIM LOD:** an entry-less child is always `simLodSelected` and gets the full delta, so a covered
  subtree is visited exactly when its root is. **A ROOT without an entry joins `m_globalRoots`**
  (`addRootEntity`) — no query can find it, so it is visited every frame. `World::alwaysVisited`
  (Global, or no entry) is the ONE definition of "outside the SIM LOD".
* **`Global` is not `None`:** Global is scheduling only — the entity keeps its entry, so it is still
  culled and still found by gameplay queries (every structure). `terrainroot.pre` carries both: None
  drops its useless point entry, Global keeps the children's real-stamp selection rule.
* Gameplay queries see only the root of a RootOnly tree (Render layer when any subtree node renders),
  and never a `None` entity. `renderIsVisible` goes through `Entity::getCullOwner`.
* Teleports outside the visit (`GameUnitComponent::updateFar`, the client snapshot apply) re-place
  the entry through `Entity::placeSpatialEntry`.

Demo: `Entities/Debug/CubeGuy.pre` (RootOnly — one entry for all body parts).

## The parallel update pass

`World::update(renderer, dt)` (`Code/Entity/Private/World.cpp`). Always on.

### Continuation batches — no level barrier

A batch job processes a node range from the frame arena, then **immediately slices the children it
emitted into new batch jobs** on ONE pass-wide `JobCounter` that main waits on (helping).

**The only real dependency is parent-before-CHILD**: a child reads its parent solely through the
`parentWorld` baked into its `EntityUpdateNode`, and the child's batch is submitted only after its
parent's batch body ran. Subtrees therefore descend independently — never reintroduce a per-depth barrier, which
stalls every level on the slowest batch of the previous one.

**The first budget of a batch's children runs on the SAME fiber**: `submitEntityBatches` hands the
first batch back to the calling `updateBatchJob`, which loops on it, and only the remaining batches
become jobs. A unit's few child parts are therefore updated by the job that updated the unit — one
job per subtree BUDGET, not one per level per parent (which at 40k units exhausts the job pool). The root slices
still submit every batch (they are the fan-out). The other continuations land on that worker's LIFO deque, so wide
fan-outs get stolen while the warm subtree stays put.

Batches submit at **`EJobPriority::High`** under the name `"Entity Update"` — the pass is the frame's critical
path, every batch is bounded, and High is what the window-thread helper serves between pumps.

### Cost budgeting

Every entity carries `updateCost`, a **u8 in 250 ns units, MEASURED**: 0 = unmeasured, the entity's
FIRST update is timed and becomes the cost — **no guessed initial value, the first update IS the
guess** — then a ~1/1024-per-frame random re-measure keeps it honest. Unmeasured counts as 1 so it still
partitions.

A batch fills until the summed cost reaches the budget `m_updateBudget` = `m_batchTimeUs` (200 µs) over
`m_updateCost.nsPerItem()`, clamped to 1..4096. `m_updateCost`'s EMA is fed COST UNITS as its item count, **so
`nsPerItem()` self-calibrates to "ns per cost unit".** There is no even-split term: **parallelism comes from the
fan-out itself.**

### The frame arena

`m_updateArena` is claimed with an atomic bump that is **NEVER rolled back**, is pointer-stable during
the pass, and is resized **only between passes** (jobs hold pointers into it) from last frame's use
plus overflow, doubled (minimum 4096).

A claim past the end **spills into a block of its own** (`m_updateArenaSpill`, allocated under a
mutex — the rare path, since a burst such as a wave spawn or a camera swing is what gets there),
pointer-stable like the arena and freed between passes once the arena has grown to cover it. The
pass stays parallel; do not fall back to running the overflow serially on the submitting thread (on main that
cost 20 ms on a burst frame). Batch jobs address nodes by POINTER, never by arena index, so arena and spill
batches are the same to them.

`updateSelf` emits children into `PerWorker` staging, and `submitEntityBatches` copies them into the
arena in **ONE claim BEFORE the first submit.**

> **Load-bearing, not an optimization:** a submit can execute its job INLINE on queue exhaustion, and
> an inline child batch reuses the caller's staging slot — so nothing may read the staging pointer
> once the first submit goes out.

**Neither the batch job nor `updateSelf` ever fiber-waits**, which is what makes one `PerWorker`
staging slot per worker sufficient; `updateBatchJob` holds a `ThreadLocalScope` to assert it.

### What is safe inline

A parent always finishes before its children, and all other writes land in the entity's own
components:

* scripts — DSL cross-entity access is parent → child writes and child → parent reads; **world radius
  queries are the known open hole**
* animator plus `setSkinningPalette` (disjoint regions)
* dynamic-body pose reads
* `RenderNode::setTransform` / the render push (into the batch job's own `RenderBatch`, flushed when the job
  returns; `updateSelf` takes the batch, `batch.renderer()` serves the rest)
* `SpatialIndex::updateEntry`
* audio follow, particle and force emitter slots

**The pass NEVER writes to box3d.**
