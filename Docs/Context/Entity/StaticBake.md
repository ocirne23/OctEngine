# The static bake (`Static true`)

What `Static true` on a prefab entity does: which render pieces fold into one baked mesh, how the mesh carries their colours, what
stays an entity, and how the authored tree survives the editor and the writers.

**Code:** `Code/Entity/Private/StaticBake.cpp` (`WorldState::buildStaticBake`), `Code/Entity/Private/World.cpp` (`buildTemplate`: the
`Static` key and the hook), `Code/Entity/Private/Components/RenderComponent.ixx` (`StaticBake`, `SpawnInfo::bake`),
`Code/Entity/Private/Components/RenderComponent.cpp` (the spawn), `Code/Entity/Private/Components/SceneComponent.ixx` (`ChildSpawnInfo::baked`),
`Code/Entity/Private/CollisionCache.cpp` (`appendRenderGeometry`: the CPU geometry), `Code/Entity/Private/Prefab.cpp` (the live save),
`Code/UI/Private/EntityEditor/EntityDocument.cpp`, `Code/RendererVK/Public/ObjectContainer.ixx` (`drawsOnlyOn`).

**See also:** [CONTEXT.md](CONTEXT.md) (templates, prefabs, tint), [RendererVK Scene.md](../RendererVK/Scene.md) (`RenderMesh`,
`RenderMaterial`, `spawnMeshNode`), [Game Tiers.md](../Game/Tiers.md) (the buildings' Tier groups are static).

## What it is for

A building is many small primitives, each an entity with `Component Render` + `Color`: per piece an entity visit, a spatial entry,
a render node and an instance. `Static true` on an entity makes it draw its own Render and every foldable descendant as ONE mesh
with ONE material: one node, one instance. The folded descendants are not spawned at all.

"Static" means the pieces never move RELATIVE TO EACH OTHER. The static entity itself may move, turn or switch on and off (a
turning `Head`, a structure on the airship, a Tier group the game shows and hides): its node follows it.

## What folds

The bake runs once per template, on main, when `buildTemplate` reads `Static true` (not on a headless world).

* **The entity's own Render** must be bakeable, or the key is refused with a warning and the entity spawns as authored.
* **A child folds** when its WHOLE subtree is bakeable: every entity in it has only Scene and / or Render, is enabled (at the reference
  site too), is not `Static`, `Mover` or `Global`, and every Render in it is bakeable. Otherwise the child stays an entity, whole.
* **A bakeable Render** is a static (not skinned) node with a `Color`, no `Emissive`, whose container node draws only on `LitOpaque`
  (`ObjectContainer::drawsOnlyOn`). An emissive piece, a textured piece, a skinned mesh, a Light or a Physics child stay entities.
* With no child folded and no more than one piece, nothing is baked (the plain spawn is as cheap).

**A child the game finds by name must not fold.** Mark it `Static` itself (its own bake, an entity of its own), or keep a non-render
component on it. The buildings do this for `Tier1Only` / `Tier2Only` / `Tier3Only` / `Tier2` / `Tier3`, `Head` (Searchlight,
Constructor) and `ArmPX` / `ArmNX` / `ArmPZ` / `ArmNZ` (cables, the ship rail). A child prefab whose children the game moves one by
one (`walkwayLegs*`) is never `Static`.

## The mesh and the palette

* **Geometry**: the CPU copy of each container that `CollisionCache` keeps (positions, normals, indices, the node tree;
  `ensureCollisionSource` re-imports a container once if it was loaded before). `appendRenderGeometry` takes what a render spawn of
  the node draws: no `Col_` proxies, no `Lod<N>_` levels above 0, the same root / sub-node transform rule as the renderer. Each piece
  is placed in the static entity's space by its reference transforms down the tree and its Render's own placement.
* **Colours**: one PALETTE per bake - a 1-row sRGB RGBA8 texture, one texel per distinct `Color` (quantized to RGB8 like the solid-colour
  tint), its width rounded up to a power of two, ONE mip. Every vertex of a piece has the UV of its colour's texel centre. One mip and a
  UV that is the same over a triangle give the exact colour to every reader: the forward draw, the GI probe trace and the water
  reflection hits all sample the material's diffuse at the interpolated UV, so no shader knows about the bake.
  Not a vertex-colour pipeline: `MeshVertex` has no free slot, and every albedo reader would need its own path.
* The mesh is a `RenderMesh` (ray traced, one level: no LOD chain), the material `RenderMaterial::createTextured`; both live in the
  `StaticBake` that the template owns (`RenderComponent::SpawnInfo::bake`). The spawn is `spawnMeshNode` on `LitOpaque`.
* **The tint**: `setMaterialOverride` replaces the one material (a blueprint's or a rubble tint). "Its own colours" is the palette
  material again: `bake->material.index()` (`StructureSystem::applyStructureTint`).

## The template keeps the authored tree

The Entity Editor builds its document FROM THE TEMPLATE (`EntityDocument.cpp`), so the template must still hold every authored child:

* The folded children stay in the Scene `SpawnInfo`, marked `baked`. `SceneComponent::spawn`, `getTreeAllocSize` and
  `getTreeNetworkCount` skip them; the editor and its writer see them.
* A static group with no Render of its own gets one made for the bake: a `RenderComponent::SpawnInfo` with NO container. The writers
  skip it (`writeRenderSpawnInfo` writes nothing without a container; the editor reads a Render only with a container).
* The bake keeps each folded child's source node (`foldedSources`): a live prefab save (`Prefab.cpp`) writes them back after the live
  children. `Static true` itself is written back by both writers, and the editor has a `Static` check box.

The Properties panel shows "Static bake: N pieces in one mesh" on a baked entity.

## A bake made in code

A `StaticBake` needs no `.pre`: code may build the mesh and the palette itself and put it in a COPY of a template (a Render
`SpawnInfo` with only `bake` set, inserted in component-bit order, the archetype rebuilt with `makeEntityArchetype`, the copied
cull / size caches reset), then `World::spawnTemplate` it. The copy must outlive every entity spawned from it. The game's ship
hulls are made this way (`GameShip`, [Game Ship.md](../Game/Ship.md), The look).
