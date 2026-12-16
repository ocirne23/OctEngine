# Trees: overview, the model, loading and drawing

How a procedural tree is made and drawn: the piece library and the composite, the piece meshes (LODs), the load of a species on jobs, the baked
tree variants with their wind payload, and the one GPU tree set that all trees draw through. The topics around it have their own files.

> Part of the Procedural documentation ([`Docs/Context/Procedural/CONTEXT.md`](CONTEXT.md)) — read that first.

**Code:** `Code/Procedural/Private/TreeGenerator.cpp` / `Code/Procedural/Private/TreeGenerator.ixx` (the library, the composite, the meshes, the variant bake), `Code/Procedural/Private/TreeSystem.cpp` / `Code/Procedural/Private/TreeSystem.ixx`
(the load, the set), `Code/Procedural/Private/TreeSpecies.ixx`. Tweaks: "Trees" (`Code/Settings/Private/Trees.cpp`).

## Which file for which change

| To change | Read |
|---|---|
| a `.tree` file: any key and its range (trunk, crown, leaves, bark, colour, placement) | [TreeSpecies.md](TreeSpecies.md) |
| how a trunk is built: the fork, the splits, the fill, several stems, the tip | [TreeTrunks.md](TreeTrunks.md) |
| one of our species (Oak, Cedar, Elm, the bushes, the succulents): its tuning, what was tried, its climate | [TreeSpeciesList.md](TreeSpeciesList.md) |
| bark and leaf textures, shared leaf textures, leaf styles, `.tex` files, BC formats | [TreeTextures.md](TreeTextures.md) |
| the voxel tier, the shadow billboard, the mesh <-> voxels crossfade, their bakes and caches | [TreeImpostors.md](TreeImpostors.md) |
| where trees, bushes and rocks stand: the records, density, forests, the near chunks, the colliders | [TreeWorld.md](TreeWorld.md) |
| the renderer's side: the tree records' flow / the leaf and bark shading / the voxel tier / the far-tree volume / the wind | RendererVK [TreeRecords.md](../RendererVK/TreeRecords.md) / [TreeShading.md](../RendererVK/TreeShading.md) / [TreeVoxels.md](../RendererVK/TreeVoxels.md) / [FarTrees.md](../RendererVK/FarTrees.md) / [Vegetation.md](../RendererVK/Vegetation.md) |

## Overview

"Trees" tweaks. `TreeSystem` loads every `Assets/Trees/*.tree` species, generates its piece library and baked variants (through the generated-mesh
cache - "The generated-mesh cache" in [CONTEXT.md](CONTEXT.md)), and draws the WORLD: TreeWorld's records ("World mode" in
[TreeWorld.md](TreeWorld.md)). Without TreeWorld or the terrain no tree draws.

### Loading and drawing

`Trees/Enabled` loads every species (enable / `Reload species` re-reads the files — no hot reload). Bark draws with the species' bark texture on
`LitOpaque`; leaves on `LitTree` (cluster cards) or a solid colour on `LitOpaque` (`Single`). `Bush shadow distance (m)` (default 100, 0 = no limit):
bushes farther than this from the shadow cascades' centre cast no sun shadow (`RenderTreeSet::Type::shadowDistance`).

## The model: a piece library, composited per tree

A tree is NEVER generated as a whole. A species generates once into a `TreeLibrary` (`generateTreeLibrary`, TreeGenerator.cpp): **trunks** with attach
**slots**, and **branch modules** (a main branch with its sub-branch levels and leaves). `compositeTree(species, library, seed)` then picks a trunk and
fills its slots with modules: module +Y onto the slot direction, module +Z (its "up side") toward world up, a roll jitter, a scale to the slot length.
**The composite's only randomness is `treeHash` (PCG)** — keep every GPU mirror of it bit-exact and in step.

* Pieces carry a per-vertex **bone** index (piece-local; bone 0 = the piece root, each level-1 sub-branch of a module gets its own) and `TreeBone`
  pivots/axes — the wind payload's input.
* Modules are generated in a frame where world-up is `(0, cos φ, sin φ)` for the species' mean slot angle φ, so up-attraction and leaf facing are
  world-relative after the composite.
* Slot lengths follow the crown envelope (`Crown Shape`) — the envelope sets the silhouette, modules fill it.

## Piece mesh LODs

Every piece has `TREE_PIECE_LODS` (4) mesh level slots, all from ONE skeleton: generation first records a `PiecePlan` (branch paths, stubs, leaf
placements — every random decision), then `meshPiece` meshes each level from it (`PIECE_LODS` table in TreeGenerator.cpp):

| Level | Rings / sides | Branch levels | Leaves (every Nth, scaled √N: same area) | Stubs | Error (× length × ErrorScale) |
|---|---|---|---|---|---|
| 0 | 100 % / 100 % | all | 1 | yes | 0 |
| 1 | 60 % / 60 % | all | 2 | yes | 0.001 |
| 2 | 40 % / 45 % | deepest dropped (never below level 1) | 4 | no | 0.0025 |
| 3 | 25 % / 34 % | two deepest dropped (never below level 1) | 8 | no | 0.005 |

**The GPU uses LEVEL 0 ONLY: no LOD levels for tree pieces** (`uploadLevelZero` uploads level 0 only, as a one-level `RenderMesh`, and leaves the
array's levels above empty). The trees switch through their own tiers (the voxels, the far volume); mesh LOD steps underneath popped visibly (fewer,
larger leaf cards per level, no crossfade). The generator meshes level 0 only (`MESHED_LODS` = 1 in TreeGenerator.cpp; the table stays for a return of
mesh LODs); `lodError` / `Lod ErrorScale` are unused, and RendererVK allocates no hysteresis slots for tree records.

## The species load

* `kickLoad` PARSES every `.tree` on main (small texts; the set of leaf textures follows from all of them - "Leaf textures are shared" in
  [TreeTextures.md](TreeTextures.md)).
* Then **on JOBS, one Low job per `.tree`** ("Tree species load", `loadSpecies`): the meshes (the `.treemesh` cache or generated), the bark texture
  (`.tex` or generated), the shadow billboards' masks and the voxel grids (`buildFarTier`) - everything but the GPU objects - into the job's own slot
  (`SpeciesLoad`), from a snapshot of the settings (`LoadSettings`); **and one Low job per leaf texture** ("Tree leaf texture load",
  `loadLeafTexture`).
* Each `TreeSystem::update` UPLOADS the leaf textures and then the species whose jobs finished (`pumpLoad` -> `uploadSpecies`: the baked variants'
  meshes, the materials, the shadow billboards, the voxel tier, the derived fade materials) and frees that slot's CPU data at once; once every species
  is in, the failed ones drop out of `m_species` (name order kept), the fade bands are written and the trees spawn. Nothing draws while a load runs.
* `clearAll` (a reload, a disable, the destructor) joins the jobs first (`stopLoad`).

**The CPU meshes are not kept, and the piece library is never uploaded or cached**: `Species` holds only the GPU `PieceMeshes` of its baked variants and
`volumeAlbedo`. The trunks and the modules are the variant bake's input only: `loadSpecies` generates them on a `.treemesh` miss and drops them.

## Baked tree variants (what a record expands to)

The runtime does not composite pieces per tree: at load every species bakes `Bake Variants` (3) whole trees (`bakeTreeVariant`: the composite of a seed,
all its pieces' bark merged into one mesh and all their leaves into another, PER LOD LEVEL, at scale 1; each level's error = the largest piece error × its
placement scale). A variant is a `TreePiece` like the library's (`SpeciesLoad::variants` -> `Species::variantMeshes`), with its voxel grid and its shadow
billboard ("Far representations" in [TreeImpostors.md](TreeImpostors.md)). The world places one variant per tree with a seeded variant, scale (`Scale` ×
`Size variation`: 2^±v, log-uniform, default 0.6 = ×0.66..1.52) and yaw. The library's pieces are the bake's input only: they are never uploaded, and the
`.treemesh` cache holds the variants alone.

### The WIND payload

(RendererVK "Tree wind" in [Vegetation.md](../RendererVK/Vegetation.md), `tree_wind.inc.glsl` for the bit layout.) `meshPiece` writes every bark and leaf
vertex's `texCoords.z = 1 + payload / 2^22` (`windPayload`): the module weight along the module's root bone (a sub-branch's vertices take it at their bone's
pivot), the level-1 sub-branch weight along its bone, the bone's phase, a leaf card's TIP flag (corners 2 / 3; a diamond's all but the stem) - a card's
weights from its STEM, so all four corners share one phase. Trunk pieces: the wind bit only (the trunk bend). `bakeTreeVariant` ORs each module placement's
phase (3 bits) into its vertices (two placements of one module sway apart). No vertex grows: the magnitude of the tangent's w was free.

The species' `Wind` scales ride its piece TYPES (`RenderTreeSet::Type::windTrunk / windBranch`, RendererVK "Tree wind"): the cedar (large, heavy limbs in
the trunk piece) `Trunk 0.4`, `Branch 0.7`.

## The tree set (`RenderTreeSet`)

Every tree draws through ONE RendererVK tree instance set (`RenderTreeSet::create`, held in `m_treeSet`, built by `spawnWorld`; `destroyTreeSet` destroys it
before the species' meshes): a piece TYPE per baked variant (`buildGpuTypes`: its bark and leaves, their derived fade-out materials, its voxel box and the
band, its shadow billboard; `farRing` off for a bush), then CHUNKS of placed pieces (transform, far centre + radius, type), added and removed as the camera
moves ("World mode" in [TreeWorld.md](TreeWorld.md)). A chunk is uploaded once to device-local memory, and the culls make the per-piece decision and build
the records themselves, and the TLAS writer their RT instances (see "Baked tree records" in RendererVK [TreeRecords.md](../RendererVK/TreeRecords.md)).

The SHADOW BILLBOARD is the piece's only shadow / GI / RT representation at every distance: the meshes and the voxels draw in the MAIN pass only. The set is
destroyed on respawn / reload / disable.

### The set in the terrain's render walk

**The pieces live in the TERRAIN CHUNKS:** one set chunk per terrain chunk (`Globals::terrain.chunkSize()`; a chunk-size change respawns), and the set is
hooked into the terrain (`hookTerrain` -> `TerrainStreamer::setVegetation`, [TerrainStreamer.md](TerrainStreamer.md)): the terrain's render walk lists the
chunks it draws with their passes, and its sink calls `m_treeSet.render` with that list - so the culls only see the plants of the visible chunks (all passes)
and of the shadow / GI sphere's chunks (shadow + GI). **The sink runs on the walk's worker: it reads the band settings through atomics.** `update` binds the
set (`bind`, main) and submits EVERY chunk itself when the walk does not carry it (no walk this frame, or the respawn frame - the new hooks start with the
next walk). Unhooking (`destroyTreeSet`) joins the walk.

### The far-tree volume's density grid (`bakeTreeDensity`)

Every baked variant also carries its FAR-TREE VOLUME grid (`bakeTreeDensity`, `TREE_DENSITY_RES` = 32³ extinction over its box, from the LOD-0 LEAF triangles
only; cluster leaves count half opaque. No bark: a trunk's whole area in one thin voxel column draws dashed vertical streaks through the far blobs - EXCEPT for
a piece with no leaves at all (the succulents' bark blades), which splats its bark at a quarter of its surface) and the species leaf colour — the leaf
texture's cover-weighted mean in the species' colours, LINEAR (`leafClusterMean`; a Single species: its `leafColor` decoded from sRGB, `meanLeafAlbedo` - taken
as linear it reads light yellow-green; a leafless species: its BARK texture's mean) — handed to the set as the type's density / albedo (RendererVK "Far-tree
volume", [FarTrees.md](../RendererVK/FarTrees.md)).
