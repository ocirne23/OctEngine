# Entity

> Library documentation for `Code/Entity/`.
> Read [`CLAUDE.md`](../../../CLAUDE.md) first — rules, building, style, dependency direction.

The ECS, and the widest library in the engine: it links RendererVK, File, Script, Physics, Audio,
Particle, Force, Spatial, Threading, Network and Nav. This file covers what an entity is (layout, names, flags, component
bits, allocation), the `World` (spawn calls, roots, caches, the change queue, headless, contacts), assets / prefabs / tint and
the script glue.

**Code:** `Code/Entity/Public/` (the API files, see the source layout below), `Code/Entity/Private/Entity.cpp`,
`Code/Entity/Private/EntityAllocator.cpp`, `Code/Entity/Private/World.cpp`, `Code/Entity/Private/AssetRegistry.cpp`, `Code/Entity/Private/Prefab.cpp`, `Code/Entity/Private/ScriptContext.cpp`, `Code/Entity/Private/ScriptEventManager.cpp`,
`Code/Entity/Private/Components/`.

## The documentation files — to change X, read Y

| To change | Read |
|---|---|
| The order inside one entity's visit, spatial entries, `CullMode`, the parallel update batches, the cost budget, the frame arena | [UpdatePass.md](UpdatePass.md) |
| Batch spawn / destroy on workers (`spawnBatch`, `releaseBatch`), which lock protects what, script event safety at destroy | [Spawning.md](Spawning.md) |
| SIM LOD: the tweaks, focus + zones, the visit set, tiers, per-entity kinds, unstamped visits, force-bubble and buoyancy gates, the delta, dormant and wake edges, known gaps, the selection job | [SimLod.md](SimLod.md) |
| The component table, the bone models (HumanoidAnimator, the parked SceneAnimator), Light | [Components.md](Components.md) |
| `Static true`: what folds into one baked mesh, the palette, what stays an entity, the editor and the writers | [StaticBake.md](StaticBake.md) |
| The Game components (unit, structure, projectile): the unit's tick, model, colour and eyes, sound cues, authoring keys, structure stores and the transport | [GameComponents.md](GameComponents.md) |
| Multiplayer: ownership model, state layout, roles + thread contract, headless server, snapshots, spawn stream, claims, validation, client correction, remote-owned entities, teleport contract, transfer / steal / arbitration, events, session, testing, player control | [Multiplayer.md](Multiplayer.md) |
| The byte layout of every network message (channels, Snapshot / Spawn / Claim / Event records) | [WireFormat.md](WireFormat.md) |
| `PhysicsComponent` (pose, park / suspend, buoyancy, contacts) | [Physics PhysicsComponent.md](../Physics/PhysicsComponent.md) |
| How units steer and where they ask for lanes | [Nav Steering.md](../Nav/Steering.md), [Nav SeedPaths.md](../Nav/SeedPaths.md) |

## The three invariants everything else follows from

1. **`sizeof(Entity) <= 64`** — one cache line, static_asserted. Components append at
   `alignUp(sizeof(Entity), 16)` = 64. This is why the name lives outside the entity and why the
   World's scheduling state is two bytes.
2. **An entity and its components live in ONE allocation**, and a spawned prefab TREE is one
   allocator block.
3. **The entity only ever sees the delta it is handed.** All scheduling — SIM LOD tiers, catch-up,
   dormancy — is decided in World; `updateSelf` just gets a float.

## Source layout: the public API split

The same split as RendererVK's ("The public API split" in [RendererVK SourceLayout.md](../RendererVK/SourceLayout.md)): each
class used outside the library is an API file in `Public/` over a `<Class>State` base in `Private/` with every data member and
private helper, all `protected`. The primary interface `Code/Entity/Public/EntityModule.ixx` exports `:Entity`, `:Component`, `:World`,
`:NetworkManager`, `:AssetRegistry`, `:ScriptEventManager`, `:ScriptContext`, `:Prefab` - NOT `:EntityNames` / `:Allocator`
(internal).

| API (`Public/`) | State (`Private/`) | Friends of the state |
|---|---|---|
| `Code/Entity/Public/Entity.ixx`: `Entity`, `EntityPtr`, `EntitySpawnTemplate`, `EntityChange`, `EComponentID`, `EEntityCullMode` | `Code/Entity/Private/EntityState.ixx`: the fields, `EEntityFlags`, `EntityUpdateNode`, the per-entity visit, the tree-allocation helpers | World(State), NetworkManager(State), EntityPtr, SceneComponent, Animator / Physics / GameUnit / GameStructure components, EngineScriptContext |
| `Code/Entity/Public/Component.ixx`: the component re-exports, `hasComponent` / `getComponent` / `getSpawnInfo<T>` | `Code/Entity/Private/ComponentLayout.ixx`: the inline layout (`inlineSizes`, offsets, `componentTypeName`) | - |
| `Code/Entity/Public/World.ixx` | `Code/Entity/Private/WorldState.ixx`: the caches, the template builders, the update pass, the SIM LOD selection | NetworkManager |
| `Code/Entity/Public/NetworkManager.ixx` (+ `ENetRole`) | `Code/Entity/Private/NetworkManagerState.ixx`: the session, the wire protocol (described there), the registry, the component-facing calls | Entity, NetworkComponent |
| `Code/Entity/Public/AssetRegistry.ixx` | `Code/Entity/Private/AssetRegistryState.ixx`: the tables, the scan, the World-only lookups | World(State) |
| `Code/Entity/Public/ScriptEventManager.ixx` | `Code/Entity/Private/ScriptEventManagerState.ixx`: the keys, the listener registry, the change queue | ScriptComponent |
| `Code/Entity/Public/ScriptContext.ixx`, `Code/Entity/Public/Prefab.ixx` | (no state) | |

Rules this library adds to the RendererVK ones (each was an MSVC failure):

* **A State member is never DEFINED in another partition.** `self()` is a member TEMPLATE in the state partition itself
  (`template<typename E = Entity> E& self()`, dependent, so it compiles where the derived class is complete); defining it in the API
  partition made every importer hit an internal compiler error on the IFC import ("base class undefined").
* **An API inline body that takes a `Renderer&` goes in a `.cpp`**: `Renderer` is the unattached `RendererVK.fwd` declaration in the
  Entity partitions, so an inline body there mangles against a different `Renderer` than its callers (an LNK2019).
* A public enum the state needs is opaque-declared there (`export enum EComponentID : uint16;`, `ENetRole`) and defined in the API file.
* `getComponent` / `hasComponent` take `EntityState*` (so the state's own members pass `this`) and read the bits through
  `Entity::getTypeBits()` - no friend templates.

## `Entity`

`Code/Entity/Public/Entity.ixx`. Fields (in `EntityState`): `pos` / `scale` / `rot` (the only public data), `parent`,
`spawnTemplate`, `spatialEntry`, `refCount`, `typeBits`, `flags`, `updateCost`, `schedTier` (2 bits), `schedTick` (14 bits). Outside the
library they are read through `getParent()`, `getSpawnTemplate()`, `getTypeBits()`, `getSpatialEntry()`. `detachFromOwner()` takes an
entity out of its parent's children (the deletion path).

### Names

A replaced or erased name's buffer goes to the profiler and stays until its markers leave the frame-history window.

**There is NO name field.** `getName` / `setName` / `hasName` forward to `Globals::entityNames`
(`EntityNameRegistry`), a pointer-keyed 64-shard mutexed map that owns each name buffer — **but
only for a name SET after the spawn.** A spawned entity's name is its template's `displayName`,
read through `spawnTemplate` (which outlives the entity: World's caches, retired lists and
`keepTemplateAlive`), so `Entity::create` makes no name allocation. A `setName` overrides it.

### Flags (`EEntityFlags`)

| Flag | Meaning |
|---|---|
| `PrefabInstance` | Root of a locked prefab instance; cleared by "unpack". |
| `Enabled` | Off prunes the subtree from update and suspends its physics bodies. Serialized as entity-level `Enabled false`. |
| `Frozen` | Scripts, animator and physics do not tick. **A SUBTREE state** written down the whole tree by `setFrozen`; `Entity::create` inherits it from the spawn parent and `reparentEntity` adopts the new parent's. Every check is a plain self `isFrozen()`, including entry points outside update (global script events, physics contacts). **Script `OnSpawn` runs even frozen.** Nothing sets it now: the Entity Editor's document is no longer an entity. |
| `RootAllocation` / `ContiguousAllocation` | See allocation below. |
| `PhysicsSuspended` | Latch so the disable walk is not repeated every frame. **`reparentEntity` clears it up the new ancestor chain** — otherwise a body joining a disabled subtree stays live and collides invisibly. |
| `Profiled` | Opt-in per-entity `ProfileScope`, one-way latch. |
| `Global` | **Root only, never inherited.** The World visits it every frame from its own list instead of finding it through the spatial index — for organisational roots whose children spread across the world (the co-op terrain root). It still registers a spatial entry; **its children are selected individually like everything else.** |

Per-component `enabled` bools are independent of all of these.

### Movers (`Mover true`)

Not a flag: `EntitySpawnTemplate::mover` + a render node bit. `EntityState::create` marks every render
node of a MOVER (`RenderNode::setMover`: the RenderComponent's node and the HumanoidAnimator's bone nodes) right after its
components spawn, before the first push. A mover is an entity with an Animator, a GameUnit, a GameProjectile or a
HumanoidAnimator, a Physics body that is not Static, or one under an ancestor that is one or that authors `Mover true` (what
the game moves without a body: the walkers, the airship and its rails, the arrows).

`markMoverTree(root)` marks a subtree later, from its next push on: the game calls it for a structure it puts on the flying
ship (`spawnShipStructure`, its rubble).

The snow site map's rays do not see a mover (a passing unit is no roof; see
[RendererVK SnowShelter.md](../RendererVK/SnowShelter.md)); every other ray does.

### Static groups (`Static true`)

Not a flag either: `EntitySpawnTemplate::isStatic`. The entity's own Render and every child subtree of plain, lit, solid-colour render
pieces draw as ONE baked mesh; those children are never spawned. The rules are in [StaticBake.md](StaticBake.md).

### Component bits and layout

`typeBits` masks 15 types in this fixed order:

```
Scene(0) Render(1) Animator(2) Physics(3) Audio(4) Particle(5) Force(6) Light(7)
Network(8) GameUnit(9) GameStructure(10) GameProjectile(11) HumanoidAnimator(12) GameWalker(13) Script(14)
```

**Script is LAST so every other component is available when it spawns.**
`getComponent<T>` / `hasComponent<T>` compute byte offsets from compile-time sizes;
`MaxInlineComponentTypes` is 15 and `ComponentAlignment` 16 (`typeBits` is 16 bits: one more type fits).

Each type is a partition under `Code/Entity/Private/Components/` — struct plus `get*SpawnInfo` /
`write*SpawnInfo` in the `.ixx`, bodies in the same-named `.cpp`. `Code/Entity/Public/Component.ixx` re-exports them all
and holds the accessors; the layout is `Code/Entity/Private/ComponentLayout.ixx`. Every `get*SpawnInfo` is `getSpawnInfo<T>(entity)`: the
template's `spawnInfos` run in component-bit order, so T's recipe is at the popcount of the bits below it.

> Per-component `.ixx`s must NOT import `:Component` (cycle). Cross-component code goes in the `.cpp`
> implementation units.

### Adding a component type

1. New `.ixx`/`.cpp` pair with a `getId()` struct.
2. `export import` from `Code/Entity/Public/Component.ixx`, and an `import` in `Code/Entity/Private/ComponentLayout.ixx`.
3. Entries in `EComponentID` (`Code/Entity/Public/Entity.ixx`), `inlineSizes` and `componentTypeName` (`Code/Entity/Private/ComponentLayout.ixx`).
4. Create/destroy switches in `Code/Entity/Private/Entity.cpp`.
5. Parse branch in `World::buildTemplate`.
6. Write branch in `Code/Entity/Private/Prefab.cpp`.
7. **Require-slot fill branch in `ScriptComponent::syncScriptData`** if the DSL can require it — the host reserves
   one pointer slot per required component at the FRONT of ScriptData in ascending bit order, so **a missing
   branch shifts every later slot (a crash).** See [`Docs/Context/Script/CONTEXT.md`](../Script/CONTEXT.md).
8. `Code/Entity/Entity.natvis` offset entry.
9. Bump `MaxInlineComponentTypes`.
10. An Entity Editor section, if authorable.

## Allocation

`EntityPtr` is an intrusive refcounted handle. The count is a plain `uint16` field accessed through
`oc::atomic_ref`, which is what keeps `Entity` inside its cache line.

`Entity::create(template, transform, initialFlags)` placement-news into `Globals::entityAllocator` —
an atomic chunk bump plus tagged per-size-class Treiber free lists, blocks ≤ 64 KB (only the rare 1 MB chunk add
takes a spinlock). `initialFlags` applies **before components spawn**, so e.g. Frozen is already visible to a
component's `spawn()`.

The tree is `SceneComponent::children` plus `Entity::parent`; `reparentEntity` moves ownership.
`parent` is linked at construction, **before components spawn, so spawn-time logic never sees a
contiguous member with a null parent.**

### Contiguous tree allocations

A tree spawn is ONE allocator block, sized from the template's cached `treeAllocSize` and carved by
the spawn recursion through a `treeCursor`.

* While intact (`RootAllocation` + `ContiguousAllocation`) the root frees the whole block in one
  call, after a refcount pre-walk (`contiguousTreeSolelyOwned`), and members skip their own free.
* **A structural break SPLITS the allocation** (`breakContiguousAllocation`): path ancestors revert to
  per-entity freeing, and every off-path subtree — plus the departing member — is promoted to its own
  `RootAllocation` over its contiguous DFS range and keeps one-chunk freeing.
* `breakContiguousAllocationFromRoot` is the same split entered at the root, for `Entity::destroy`'s
  not-solely-owned fallback.
* Each entity otherwise frees its own exact-size slice, so **tree members are independent**: any of
  them can outlive the others or be reparented away.
* Moving within the same allocation, or grafting a whole allocation root, never breaks anything.

## `World` (`Globals::world`)

### Spawning and roots

The batch calls (`spawnBatch`, `releaseBatch`) are in [Spawning.md](Spawning.md).

* `spawn(name, transform)`, `spawnAssetFile(path, transform, overrideDefaultTransform = true)`,
  `createEmptyEntity(name)` — **archetype 0, NO components, so it cannot hold children.** A grouping
  root needs a `Component Scene` prefab, e.g. `Entities/Game/terrainroot.pre`.
* `spawnAssetFile` = `resolveAssetTemplate(path)` + `spawnTemplate(tmpl, transform, override)`.
  **A caller that spawns the same file every frame holds the template** (NpcSystem's projectile
  shells): a resolve is a lexical path normalization plus two keyed lookups — several heap strings
  per call (an absolute path, e.g. an editor drop, takes the `relativePath` route, which touches the filesystem).
  `templateGeneration()` changes on `reloadPrefabs` / `invalidatePrefab`; a holder
  re-resolves when it sees a new value. Every spawn runs inside a `ProfileScope` named by the
  template's `displayName` (the single route and the batch job alike), so the memory panel
  attributes spawn allocations per prefab.
* `addRootEntity` puts an `alwaysVisited` root (Global, or no spatial entry) on the always-visited list, and every
  other root on the pending list, visited unconditionally until a selection job could have found it (see
  [SimLod.md](SimLod.md)).
* **`removeRootEntity` notifies `m_onRootEntityRemoved` FIRST, while the entity is still alive.** The
  Game layer's rosters deregister through it, **so EVERY removal path — editor delete, script destroy
  request, network despawn — reaches them without any world-wide query.** The callback must not call
  `removeRootEntity` itself (reentrant `erase_if`); a remover that already deregistered just sees a
  no-op.

### Caches

Templates (`EntitySpawnTemplate` = archetype plus per-component `SpawnInfo` recipes), ObjectContainers,
`CollisionCache`, clip assets keyed by global clip name (`m_clipAssets`: a `.clip` parse or an `.anm`'s FBX
import), the retargeted clip sets built from them keyed by skeleton + animator name (each remembers which
global clip every set entry came from, for `reloadClipAsset`), and audio buffers keyed by path — **each
source file imported once.** A failed audio load is cached as an invalid buffer so a bad
path does not retry and re-log every spawn. A Hull/Mesh physics shape takes its geometry from the collision snapshot that the
render container's load captures (one import); a container loaded without one is re-imported once (`ensureCollisionSource`).

`reloadPrefabs` / `invalidatePrefab` for editing; retired templates stay alive for live entities
(`m_retiredTemplates`, plus `keepTemplateAlive` for ad-hoc ones). `m_buildingTemplates` is the
prefab-recursion cycle guard.

**`findLoadedContainer` is lookup-only and never imports**, which is what makes it safe from the
off-main UI pass — an import creates renderer resources.

### `EntityChange` — the deferred change queue

A variant queue applied by `handleEntityChange(change, camera, viewportRect)`:

`CreateHierarchy` · `CreateViewport` · `AddSceneEntity` · `SpawnAtPosition` · `Delete` · `Reparent` ·
`SavePrefab` · `SavePrefabText` · `SetEnabled` · `SaveAnimationClip`

* **`SpawnAtPosition`** is the script spawn (`ctx->spawnEntity`), deferred rather than spawned in the
  thunk: spawning touches the World caches, box3d and the renderer, **none of which tolerate the
  parallel entity pass running around them.**
* **`SetEnabled`** rides the queue rather than calling `Entity::setEnabled` directly, because the
  widget pass runs OFF the main thread and `setEnabled` walks the subtree suspending physics bodies —
  box3d writes, main-thread-only.
* **`SavePrefabText`** is the Entity Editor's save: its document is data, not an entity (`savePrefabText`, cycle-checked on the
  text). With `updateInstances`, `respawnPrefabInstances` replaces every live instance from the rebuilt template, in place:
  same pose, parent and sibling slot, the new one before the old one dies.
* **`SaveAnimationClip`** is the Animation Editor's save and import: the text is parsed first (a broken clip is refused, not
  written), written, registered under the file stem (`addClipFile`), and `reloadClipAsset` rebuilds that clip in every built
  clip set IN PLACE — the `AnimationClip` objects keep their addresses, so players and blend spaces pointing at them play the
  new keys next tick.

### Headless

`setHeadless(true)` BEFORE any spawn makes `buildTemplate` emit only **Scene / Physics / Script /
Network** components. Everything renderer-touching (Render, Animator, HumanoidAnimator, Light, Particle, Force),
Audio, and the Game components (they create Force queries) are dropped at build time, **so `updateSelf` never
dereferences the uninitialized renderer and no GPU resource is ever created.**

Hull and Mesh collision still works: the Render node's container NAME is parsed textually and the
geometry comes from the renderer-free `ensureCollisionSource` import.

### Contact dispatch

`World::handleContactEvent` is the physics contact callback, passed to `dispatchContactEvents` from
main AFTER the spatial and begin-frame joins — **contact scripts query the index and can touch
renderer state.** It fires, for each side:

1. `PhysicsComponent::onContact`
2. `GameProjectileComponent::onContact` — the shared game-layer behaviour: a projectile spends itself
   on first touch and damages an enemy-team victim
3. the script's `OnPhysicsEvent` (`ScriptComponent::firePhysicsEvent`)

## Assets, prefabs and tint

* **`AssetRegistry`** (`Globals::assetRegistry`) — `scanDirectory()` (paths relative to `Assets/`) registers
  ObjectContainers (`.oc`), clips (`.anm` entries, and `.clip` files by their stem — NOT parsed at the
  scan, a `.clip` is too big to read for its name; it wins over an `.anm` entry of its name), animator
  graphs (`.apl`) and prefabs (`.pre`) by name.
* **`savePrefab(root, path)`** serializes through the per-component `write*SpawnInfo`s — **the spawn
  recipe IS the serialization.** Spawned prefabs are locked instances, unpackable in the Scene panel;
  `prefabWouldCycle` guards recursion.
* **Per-entity tint:** `Component Render` takes `Color r g b`. `RenderComponent::spawn` overrides
  every mesh instance's material through `RenderNode::setMaterialOverride` plus
  `RenderMaterial::getOrCreateSolidColor`, cached per RGB8 — a 1×1 texture and a MaterialInfo minted once
  per colour. Instances carry `materialIdx` per record, **so there are no shader or layout changes.**
  All Game prefabs author unique colours this way.

## Script glue

Lives here, not in Script.

* **`Globals::scriptContext`** — the ABI singleton plus the host thunks.
* **`ScriptEventManager`** (`Globals::scriptEvents`) — global named events. Names map to a `uint32`
  `EventKey` through a shared_mutex-guarded registry (`getEventKeyForName` interns, `findEventKey`
  looks up), so **a fire is one key lookup plus an `LPMultiMap` dispatch**, not a string compare per
  listener. Its `initialize()` must run from main before any scripted entity spawns.
* Deferred script-driven mutations — destroy, reparent, spawn requests — are a mutex-guarded
  `EntityChange` queue drained by the main loop through `takeEntityChanges()`. **At exit `~World`
  drains it** (a Delete queued after the last frame's drain): `Entity::destroy` reads the entity's
  `spawnTemplate`, which World's template maps own, and `scriptEvents` (XCU7) must outlive `~World`
  (XCU8) because dying ScriptComponents unregister from it — so the queue cannot simply die with
  its owner.

### Thunk thread-safety

Scripts tick on workers, every entry point under a `ThreadLocalScope`: **no thunk may wait.**

* `ctx->spawnEntity` queues `EntityChange::SpawnAtPosition` (`ScriptEventManager::addSpawnRequest`) and
  **returns null** — the DSL types `world.spawn` as `Entity?`, so scripts take the miss branch on the spawning frame.
* `internString` is shared_mutex and never erases, so a returned pointer lives forever. Script RNG is a `thread_local`
  `mt19937`, seeded from a fixed base per thread: a run reproduces per thread, not across threads.
* `spatialQueryRadius` writes straight into the caller's array (no scratch). `worldQueryRadius` hands out a
  generation-tagged handle into a `thread_local` ring of 8 result buffers (queries nest inside `foreach`); a handle
  older than 8 further queries reads as empty, never as another query's results.
* The DSL array registry is CHUNKED (`g_arrayChunks`, 64 × 1024, handle index = 16 bits), **so storage never
  moves and resolve is lock-free.** Only allocation and the free list take a lock.
