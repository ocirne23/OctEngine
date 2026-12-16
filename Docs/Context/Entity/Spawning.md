# Parallel entity spawning and destruction

> Part of the Entity documentation ([`Docs/Context/Entity/CONTEXT.md`](CONTEXT.md)) — read that first.

Spawning and destroying many entities at once from worker jobs: `World::spawnBatch` / `World::releaseBatch`, when it is
legal, which lock (or lock-free structure) protects each resource, and why a dying script cannot be called. The single
spawn calls, roots and caches are in [CONTEXT.md](CONTEXT.md) (`World`).

**Code:** `Code/Entity/Private/World.cpp` (`spawnBatch`, `releaseBatch`, `clearRootEntities`),
`Code/Entity/Private/Entity.cpp` (`create` / `destroy`), `Code/Entity/Private/EntityAllocator.cpp`,
`Code/Entity/Private/ScriptEventManager.cpp`.

## When it is legal

`Entity::create` / `Entity::destroy` are callable from worker jobs **CONCURRENTLY WITH EACH OTHER**,
in the same frame window where main-thread spawning is legal — the entity-change drains and
`game.update`, after the spatial/begin-frame joins. **Never during the parallel entity pass, the
physics step, or present.**

## `World::spawnBatch(span<SpawnRequest>, addRoots = true)`

The sanctioned entry. **Templates resolve on MAIN** — the template, container, clip and audio caches
are not job-safe — then a cost-grained parallelFor runs only the `Entity::create` calls (each under
a per-prefab `ProfileScope`, nested in "Spawn batch"), and roots attach serially after the join.

A request name **with an extension** resolves like `spawnAssetFile` with
`overrideDefaultTransform = true` (position replaced, rotation composed onto the authored default,
authored scale kept); a plain name resolves like `spawn()`. Results stay index-aligned with the
requests, with a null entry for an unknown prefab.

## `World::releaseBatch(vector<EntityPtr>&&)`

Fans the releases — and so the `Entity::destroy` of every last reference — over a parallelFor ("Destroy batch").

**A handle that is not the entity's LAST reference just decrements**, so callers drop every OTHER
owner they mean to (the root list through `removeRootEntity`, so its roster callback stays serial;
then rosters) **BEFORE this, on main** — only the teardown itself runs on workers.

Users:

* the EntityChange Delete drain in `handleEntityChanges` (which moves the Delete handles out
  after the serial pass, so the teardown is one parallel batch);
* the Game load path's unit + shot despawn (`NpcSystem::despawnUnitsAndShots`);
* **`World::clearRootEntities`** — the whole-world wipe (game teardown, exit-to-menu): it moves the root list out,
  clears the pending / global lists, fires NO removal notifications, and releases every root through this batch. A
  root some other holder still references survives it, so the teardowns drop their own `EntityPtr`s first.

## What makes it safe, per resource

Each seam locks ONLY create/destroy — **the parallel-pass hot paths stay lock-free.**

| Resource | Protection |
|---|---|
| EntityAllocator, `treeAllocSize` / `treeNetworkCount` caches | Already lock-free / benign-race |
| Spatial `registerEntry` / `unregisterEntry` | LOCK-FREE, and so are the `query*` beside them: the record pool's rows are `VirtualArray`s that never move (see the record pool in [Spatial CellBlocks.md](../Spatial/CellBlocks.md)). The cull kick/join window still forbids registration. |
| `OcclusionBuffer` add/remove | `m_occluderMutex` (PhysicsComponent spawn and resume) |
| box3d body create/destroy | The Physics-module `g_bodyLifecycleMutex` |
| Renderer transform slots, LOD state ranges, force / particle slots, solid-colour tint HITS, skinned despawns (queued, parked at beginFrame) | LOCK-FREE (`Code/RendererVK/Private/Util/SlotAlloc.ixx`; see "The per-entity spawn allocators" in [RendererVK Scene.md](../RendererVK/Scene.md)) |
| Renderer registries — mesh/material/instance-offset tables (adds AND releases), LOD groups, skinned bundles/palettes/job ranges | ONE RECURSIVE `Renderer::m_spawnMutex`; `spawnSkinnedNode` holds it over its bundle work |
| A NEW solid-colour material | Its own `Renderer::m_solidColorMutex` (the texture upload must not run under the spawn mutex; order `m_solidColorMutex` → `m_spawnMutex`) |
| `MeshDataManager` range alloc/free, `TextureManager` upload/free | Mutex each |
| ForceSystem create/destroy | `m_createMutex`, plus `m_emitters` / `m_queries` RESERVED at initialize so growth never reallocates under a concurrent handle resolve |
| ParticleSystem effect create/destroy/cache | Mutex held only for the map and vector work — the `.pfx` load, texture loads and renderer slot creation run outside it |
| `ScriptHost::getOrLoad` | `m_loadMutex` (cacheKey canonicalization outside) |
| ScriptEventManager listeners | A plain mutex; `fireEvent` SNAPSHOTS the dispatch list under it and invokes the scripts after releasing |
| NetworkManager registration | A recursive `m_registerMutex`, taken only for a registration that gets an id: a LOCAL-INERT one (single player, client-local content: role None, or Client outside a replicated spawn) returns before it. See below. |
| AudioSystem source list | `m_sourceMutex` over create/release/detach; the miniaudio teardown runs outside it |

### NetworkManager: contiguous netIds per tree

A replicated tree's netIds must stay CONTIGUOUS, since clients adopt
`base + cursor` in DFS order. So a SERVER tree spawn whose template carries **more than one**
NetworkComponent (the lazy `treeNetworkCount` cache) holds that mutex across the WHOLE tree through
`begin`/`endTreeRegistration` in `Entity::create`'s root overload; `registerEntity` re-locks
recursively from inside. **Single-component trees — every unit and projectile prefab — mint
atomically and spawn fully parallel even on the server.** Lock order is `m_registerMutex` BEFORE
`m_entityMutex`.

## Event safety

`Entity::destroy` FIRST calls `ScriptComponent::detachListener`, whose unregister **WAITS for
`ScriptEventManager::m_dispatching`** — `fireEvent`'s in-flight snapshot count — to drain before any
component is torn down.

A script `OnDestroy` firing a global event on one worker can therefore never reach a sibling another
worker is mid-teardown. **The wait is only ever taken on the destroy path**, never from inside a
dispatch: destroys are deferred requests, and `syncScriptDataLive`'s re-registration passes
`waitForDispatches = false` (the default).
