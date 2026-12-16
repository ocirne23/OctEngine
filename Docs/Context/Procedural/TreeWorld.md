# Tree world: where the trees and rocks stand

World placement of trees, bushes and rocks: `TreeWorld`'s 4-byte records per terrain chunk (climate, density, grasslands, forest types,
spacing, the rocks' ground rules), their generation jobs and GPU pool, and the world mode of `TreeSystem` (the near chunks expanded into
drawn trees, the trunk and rock colliders, the hand-over to the far-tree volume).

**Code:** `Code/Procedural/Private/TreeWorld.cpp` / `Code/Procedural/Private/TreeWorld.ixx` (records), `Code/Procedural/Private/TreeSystem.cpp` / `Code/Procedural/Private/TreeSystem.ixx` (world mode); the GPU pool
`Code/RendererVK/Private/Data/TreeRecordPool.cpp`; the shader mirror `Assets/Shaders/Trees/tree_record.inc.glsl`. Tweaks: "Trees/World",
"Trees/World/Colliders" (`Code/Settings/Private/Trees.cpp`), "Rocks/World".

**See also:**
* [TreeSpecies.md](TreeSpecies.md) / [Rocks.md](Rocks.md) - the `Placement` blocks of trees and rocks.
* [TreeSpeciesList.md](TreeSpeciesList.md) - the ideal climates of the trees.
* [Trees.md](Trees.md) - the tree set that the near chunks go into.
* [TerrainStreamer.md](TerrainStreamer.md) - the node hook and the render walk.
* RendererVK: [TreeRecords.md](../RendererVK/TreeRecords.md) (the records on the GPU), [FarTrees.md](../RendererVK/FarTrees.md) (the far-tree volume).

## World records (`TreeWorld`, "Trees/World" tweaks)

Every tree of the terrain ring as a **4-byte record per terrain chunk** (`TreeRecord`: x, z 12 bits each, chunk-local on a
`TREE_RECORD_STEPS` = 4096 lattice; the type 8 bits = its index in the NAME-SORTED `.tree` list, then the `.rock` list). No height (the
terrain's), no variant / scale / yaw: `treeRecordSeed(seed, chunk, record)` hashes the chunk and the QUANTIZED position, never the record's
index, so a change elsewhere in the chunk leaves a tree as it was. **Mirrored in `Assets/Shaders/Trees/tree_record.inc.glsl` - keep in step.**
A member of TreeSystem, updated before its `Enabled` check: it runs with "Trees/Enabled" off.

### The ring

The terrain's (`ringRadius()`, `chunkSize()`, `generatedBounds()`), but **no farther than the far-tree volume draws** ("Trees/Far end", 15 km,
+ one chunk: a record past it serves nothing - the terrain's ring reaches ~33 km, ~7x the chunks) and at least one past the keep radius; one
chunk of hysteresis on eviction. A "Far end" change is a ring change: a restart. On a camera chunk change the missing chunks are requested; Low
pump jobs (`Gen jobs`; 0, the default = one per job worker - `pumpCap`; they yield at every preemption point, so they only fill idle workers)
take the front of the READY queue, with lazy staleness as the terrain pumps.

### THE CHUNKS FOLLOW THE TERRAIN NODES (`TerrainStreamer::setNodeHook`)

* The hook is set in `initialize`. A requested chunk WAITS (`m_waiting`) for the terrain node over it. Right after the terrain pump generates a
  node it calls the hook (`onTerrainNode`, on that pump): the node's waiting chunks move to the ready queue together, row by row - the pumps
  then place them while the node's tiles are still in the RAM cache, so the tile working set is a node's area, not the whole perimeter of the
  ring (the nearest-first order sweeps it).
* A LOD0 node places its chunk AT ONCE on its own pump, reading the node's 2 m sample grid for the 8 m placement grid's points it holds
  (`sampleField`: every 4th sample; the halo in up to four strips) instead of sampling them again. That reuse is exact - whole-metre lattices,
  the very doubles the full grid would sample, the samplers pure functions of position - so a chunk gives the same records however it was placed
  (a keep-radius regeneration must match the records the GPU holds).
* A chunk goes straight to the ready queue when its node was generated already (`TerrainStreamer::nodeGenerated`: the streamer records a node's
  base chunks BEFORE calling the hook, and TreeWorld checks under its lock, so no chunk falls between) or when it is a keep-radius regeneration
  (`Request::regenerate`).
* **The waiting ones left when the terrain pumps go idle become ready too** (`promoteWaiting`, nearest first, in the bookkeeping job): a node
  that stays resident is not generated again.
* The hook is guarded by a token (`HookToken`): the procedural globals' teardown order is undefined.

### The jobs: bookkeeping and pool

* **THE BOOKKEEPING JOB** (`"TreeWorld update"`, Normal, `m_updateCounter`): merging the pumps' results, the ring rescan (a walk of every chunk +
  the (2R+1)² ring) and the next upload pick run OFF main. main.cpp kicks it (`TreeSystem::kickWorldUpdate`) right after `clutter.update` - the
  LAST reader of the records this frame (`cpuRecords`) - and the next `TreeWorld::update` joins it first, **so nothing reads the chunks while it
  runs**. It queues `m_pendingRemoves` (handles of the chunks that left the ring) and `m_pendingUploads` (picked chunk keys).
* **The game's harvest survey** reads the chunks in the same window, right before the kick: `TreeSystem::surveyHarvest` - one visit per tree and
  rock within a circle, with its world position, its wood and its stone, by `FloorType::harvest`; no answer when the CPU does not hold a chunk
  the circle touches.
* **THE POOL JOB** (`"TreeWorld pool"`, Normal, `m_poolCounter`): the next `update` kicks it - the record POOL's removes and adds (`applyGpu`),
  then `updateTreeRecords`. The pool takes one thread at a time between beginFrame and `present`, which reads it: **main.cpp joins it before
  `present` (`TreeSystem::joinWorldPool`), TreeSystem before `setTreeRecordTypes`, and `kickUpdate` before the next bookkeeping job.** It writes
  `Chunk::gpu` ONLY, so TreeSystem and the clutter read the records beside it; the bookkeeping job drops the uploaded chunks' ground (and their
  CPU records outside the keep radius) first thing (`finishUploads`). One frame between a pick and its upload.
* **Main keeps** only the rare parts: the config check, a restart (it resets the pool), `loadSpecies` (IO), and the job inputs (camera chunk,
  ring radius, keep radius, upload budget) `update` snapshots.

### GPU pool, keep radius, regeneration, stats

* **GPU:** each merged chunk joins an upload queue; `Upload KB per frame` (1024) of records per frame go to the renderer's pool
  (`Renderer::addTreeRecordChunk`, RendererVK "WORLD TREE RECORDS"; `GPU pool (MB)`, 48 - the sandbox's full ring of 14641 chunks and 2 M trees
  fills ~18 MB -, fixed - a full pool refuses chunks and warns once; a change drains the GPU and regenerates), each with its GROUND: `placeChunk`
  also writes the chunk's `TREE_RECORD_GROUND_RES`² = 17² heights (16 m at 256 m chunks, bilinear in its Full 8 m grid, 16-bit above the minimum
  - TreeRecordPool's encoding), the ground the far volume stands the records' trees on (the camera-centred height map's far cascade is too
  coarse: it buried them on every peak). Every chunk uploads, trees or not. An evicted chunk's GPU range is freed (deferred reuse). Disabling
  frees the pool; a ring radius change restarts (the pool's chunk map is sized by it).
* **CPU keep radius (chunks)** (4; at least the world mode's near radius + 1, `requireKeepRadius`): the CPU keeps a chunk's records only inside
  it (world mode's expansion and the clutter's floor map read them). Beyond it they are dropped once uploaded; a chunk coming back inside is
  generated again (same records - nothing re-uploads).
* **A new generation** (everything dropped, every chunk regenerated) on: Enabled / Seed / cell / density / climate / grassland / forest type
  tweaks, `Reload species`, a new sampler, a chunk size or bounds change, a rock change (`setRocks`). The generation counter is monotonic, so a
  late pump result of an old config never merges.
* `Log stats`: chunks (in flight, queued, to upload), trees, per chunk average / max; CPU and GPU MB; per species of the CPU-held records.

## Where the trees go (`placeChunk`)

**Pure function** (`placeChunk`): one `sampleGrid` at Full detail, 8 m step + halo, then one candidate per cell of a `Candidate cell (m)` (5)
lattice, jittered over the cell. A tree's undergrowth bushes are not stored. No tree, bush or rock where the river influence is above
"Terrain/Rivers/Vegetation clear" (except rock rules with a River term, below).

### Climate fit and density

* Per species (`Placement`) its CLIMATE FIT: 1 inside its IDEAL box (`Temperature` / `Precipitation` min max, normalized by `temperatureTo01` /
  `precipTo01`), outside a Gaussian of the distance to the box (per axis, sigma `ClimateWidth`), faded to 0 between `Climate fade start` and `end`
  (0.10 / 0.25 of the peak), 0 outside its slope / altitude band. (A box, not an attractor point: a point thinned every climate around its peak.)
* Each species' density at the candidate: Density x fit x its cluster fbm x (fit / the BEST fit there) ^ `Climate sharpness` (4). The candidate
  exists with probability (the densities' SELF-WEIGHTED MEAN: sum d^2 / sum d) x the cell's hectares x `Density scale` (so at most one tree per
  cell: 400 / ha at 5 m); its species is picked by share.
* **OVERLAPS KEEP THE DENSITY**: one species alone keeps its own, two fitting boxes about their mean (an oak-birch band no longer grows ~2x the
  trees), and a rare species in a dense one's box (Willow, 1 / ha, in Oak's 90) takes almost nothing away from it - the dense one's density
  dominates the mean. (The SUM doubled the trees in every overlap; picking by Density x fit let a dense species' tail outnumber a sparse one's
  core; normalizing by the sum halved an equal-fit species.)

### GRASSLANDS ("Grassland share", "Grassland size (m)", "Grassland trees")

* ("Grassland share", 0.5; "Grassland size (m)", 800): a world fbm (3 octaves at that scale, its own seed) below a threshold is open land - every
  species' density x 0 there, x 1 elsewhere over a narrow edge (+-0.02 of the noise) - so whatever the climate there are open plains, and the
  forests between them keep their FULL density (lowering the density thinned every forest instead).
* In the open, "Grassland trees" (t, 0.5) keeps the largest of: COPSES (a second fbm at 1/8 of the size above `0.8 - 0.15 t`: small groves at 0.7
  of the forest's density), the FOREST EDGE thinning out (0.4 t at the edge, to 0 over 0.1 of the noise into the open) and LONE TREES (0.05 t
  everywhere) - the climate still picks their species.
* The threshold `0.5 + 0.3 x (share - 0.5)` assumes the noise spreads about +-0.15: the share is approximate. In `speciesWeights`, so the rocks'
  FOREST term sees the plains too.

### SPACING (`Placement Spacing`)

Every CANDIDATE (the existence roll and the species pick - a pure function of the seed, the chunk and the cell, `candidateAt`) gets a priority
(hash 6); a candidate gives way to one of higher priority within max(both spacings). Decided on the candidates, not on the surviving trees, so
nothing chains: a chunk evaluates the neighbours' candidates within `ceil(max spacing / cell)` cells of it exactly as they do, and both sides of a
border agree. The field and river grids widen their halo to that reach (the same world points: no value inside changes). Placeholders: Elm 11,
Cedar 9, Acacia 6, Oak / Willow 5, Pine / Birch 3 m; without any spacing the chunks place what they did before.

### FOREST TYPES ("Forest type size (m)", "Forest minority")

("Forest type size (m)", 600; "Forest minority", 0.05): one species DOMINATES a stand - each species has a large-scale noise (its own seed, 2
octaves at that size); of the COMPETING species at a point (those with at least 0.25 x the densest one's density there) the highest noise wins,
the others x the minority factor (fully once 0.06 of the noise behind the winner: a soft border between stands), then the competitors rescaled to
their own total - which trees grow changes, not how many (birch forests among the oaks' and pines' edges, not every species in every wood; 1 =
off). A RARE species (Willow, 1 / ha, among Oak's 90) does not compete: it keeps its own density everywhere (competing, a won willow stand cut the
oaks to the minority, and the rescale made ~1 tree in 6 a willow).

### THE BUSHES ON THEIR OWN (a `Kind Bush` species with a `Placement` block)

* The desert's `Agave` / `Aloe`: records of their own, from a pass AFTER the trees on their own chunk lattice (`BUSH_CELL` 3 m, at most one per
  cell, hash salt 0xB054), their densities ADDED (independent ground covers; one picked by share).
* Each one's climate fit is a tree's (the box, the Gaussian outside it, the fade) x its `Cluster` patches, gated by `MaxSlope` and `Altitude` -
  but NONE of the trees' grassland mask, sharpening or forest types: a bush needs no forest.
* Out of the rocks' footprints (the trees' test) and `BUSH_TREE_CLEAR` (2 m) from this chunk's trees (a tree's undergrowth is its own).
* The record expands to the bush alone (`expandChunk`: a bush species has no undergrowth); its floor type is a tree's (kind 1: its crown and
  trunk radius).

### Early outs of `placeChunk` (all exact)

* **The existence roll goes FIRST** (exact, the same result): a tree candidate whose roll is above the species' summed `Density` x the cell's
  hectares, or a rock cell whose roll is above its type's bound (every rule's `Density` x its largest ground / forest / river / flow multipliers -
  every fit term is at most 1), skips its field sample and fits.
* The river grid (1 m) covers only what is read: the chunk plus the neighbours' rock reach + 2 m, not the terrain halo.
* A species (or bush) whose climate distance puts its Gaussian under "Climate fade start" skips its `exp` (`fitCut`: its fit is exactly 0 there),
  the grassland noises run only where some species fits, and the bushes' tree clearance looks up the tree per candidate cell around the bush
  (`treeAtCell`), not every tree of the chunk - all exact.

## ROCK RECORDS (`setRocks`, "Rocks/World")

`setRocks` - on with "Rocks/Enabled" + "Rocks/World/Enabled", handed over by TreeSystem every frame; a change is a new generation: the same 4-byte
records in the same chunks. The record TYPES: the `.tree` list, then every `.rock` (name-sorted) from `firstRockType()` on - TreeWorld reads the
`.rock` `Placement` blocks itself. `placeChunk` places the rocks FIRST. With rocks off the tree records are unchanged (the same hashes, the same
field interpolation). The far volume takes the rock records too: see ROCKS IN THE FAR VOLUME [below](#the-worlds-rocks).

### A rock type's lattice and the sample grid's halo

* **A rock type's lattice is in WORLD space** (`RockSpecies::cell` = 1.5 x its largest `Scale`, at least 6 m; anchored at the world origin, one
  rock per cell at most): a cell's rock is a pure function of (seed, type, cell), so a chunk computes the rocks of its NEIGHBOURS exactly as they
  do. It evaluates every cell that can put a rock within `ROCK_REACH` (11 m: half of `ROCK_MAX_SIZE`) of itself; its own rocks become records, the
  others only keep its trees out.
* For that the sample grid has a halo of `GRID_HALO` = 5 points (40 m: the rock's reach, the talus probe and the rugged measure's 2 cells) WHILE
  ROCK TYPES ARE PLACED (43² samples per 256 m chunk; a world without rocks keeps the 1-point halo, 35²) - plus the valley measure's coarse grid,
  21² more. Chunk-generation cost matters little; the per-frame cost is what counts - all of this is in the pump jobs.

### The rules (a rock's `Placement` blocks)

**A type has any number of RULES** (`RockSpecies::rules`: its `Placement` blocks) and **their densities ADD** - a rule for everywhere plus one for a
climate the type is common in, each with its own ground (`Slab.rock`'s second block: common in the savanna).

A rule's fit at the rock's (quantized) record position: its optional climate box (as a tree's), its `Altitude` band,

* x its `Slope` band (the slope UNDER the rock; soft edges with four values, `bandWeight`),
* x `mix(1, crag, Crag)` (the terrain shader's rock coverage - steep, or far above the macro altitude - at the terrain's DEFAULT texture tweaks:
  `CRAG_*`, a deliberate approximation),
* x `mix(1, talus, Talus)` (gentle ground with a steep slope `TALUS_PROBE` = 6 m uphill of it),
* x THE GROUND AROUND IT (below),
* x its FOREST and RIVER / FLOW terms,
* x its cluster fbm (a noise per rule).

The rock exists with probability (the rules' summed Density x fit) x the cell's hectares x "Rocks/World/Density scale". The record does not keep
the rule: what a rule cannot set (`Scale`, `Sink`, `Align`, the shape) is the type's.

**FOREST** (per rule, `Forest open forest`, for dead wood): the density x mix(open, forest, the trees' own expected density there /
`ROCK_FOREST_FULL` (60 per ha), clamped) - `speciesWeights`, the tree pass's own sum (every species' climate fit, faded, sharpened by the best fit,
x its density and cluster patches, x "Trees/World/Density scale"), evaluated at the rock. The rocks are placed before the trees, so the measure is
what the trees WILL be there, not the trees placed. `Forest 0 1`: only in forests, never in their clearings.

### THE GROUND AROUND A ROCK (`Plains`, `Rugged`, `Valley`, per rule)

The slope under the rock cannot tell a cliff's foot, a crest or a valley floor from the plains. ground = `mix(Plains, mix(Rugged high, Rugged low,
lowEnd), ruggedness)`, then - when the rule has a `Valley` - `mix(ground, Valley, valley)`: **IN A VALLEY THE MULTIPLIER IS `Valley`**, whatever the
others say (an override, not a product: Plains 0.3 x a product would need a Valley of 20 for a flat valley floor, and that x Rugged at a valley's
cliff). Three measures, each only when a rule uses it:

* `ruggedness` = smoothstep("Rocks/World/Rugged slope start", "full", the STEEPEST grid cell within `RUGGED_CELLS` = 2 cells of the rock) - 16-24 m.
  Each grid cell's slope, a separable square max (`windowRange`), read between the cell centres (`gridAt`).
* `lowEnd` = smoothstep(0.25, 0.75, how far DOWN the rock sits between the highest and the lowest grid point within the same 2 points): ~1 at a
  cliff's bottom, ~0 on its top, 0.5 on an even hillside.
* `valley` = smoothstep(`VALLEY_LOW_START` 0.5, `VALLEY_LOW_FULL` 0.9, the same over ~160 m) x smoothstep("Rocks/World/Valley relief start (m)",
  "full", that height range): LOW ground with higher ground within ~160 m - a valley's floor (flat ones too, up to ~300 m wide), the foot of a
  mountain. From its own COARSE grid (`VALLEY_STEP` 32 m, the lowest / highest point within `VALLEY_CELLS` = 5, a halo of 6: 21² Full samples; on
  the chunks' common lattice, so the neighbours agree). The sampler's macro `altitude` cannot serve: it is the coarse stage's 7.68 km / px surface.

`Plains 0` = never on flat ground (the Block). Control is PER TYPE: a world rule by rock size (large rocks off the plains) was tried and dropped.

### Overlaps and footprints

* **Rocks do not give way to each other** (boulders lie against boulders; a rejection order would chain across chunk borders).
* **The trees give way to every rock**: a tree candidate inside its FOOTPRINT is dropped - a CAPSULE along the record's yaw (hash 104, rock-local X
  turned to (cos, -sin) as the expansion turns it), its half length and radius `rockFootprint(type)` x `rockRecordScale(seed, Scale)`: a round rock's
  has no length and a radius of half its size (tree out inside 0.9 x that + 0.5 m); a lying trunk's runs along the log with its thickness (+ 0.9 m: a
  disc over a long log cleared the forest around it); a standing one's covers its base and roots. The clutter's floor map uses the same capsules
  (`FloorType::footprint`).

### Iterating on a Placement block

"Rocks/Reload types" makes TreeWorld read the Placement blocks again too (`RockSystem::typesRevision` through `setRocks`); "Trees/World/Reload
species" does it WITHOUT regenerating the rock meshes - the fast way to iterate a Placement block.

## World mode (TreeSystem)

`Trees/Enabled` + `Trees/World/Enabled` + the terrain: the trees are TreeWorld's records. Without TreeWorld or the terrain there is no set and no
tree draws (the species stay loaded). Switching it, a TreeWorld restart (its `generation()`) or the `Trees/Respawn` button builds the set again.

### The set and the near chunks (`expandChunk`)

* **One set** (RendererVK `RenderTreeSet::create`: every piece type, a fixed `Trees/World/Set capacity (pieces)` of slots, 600 k; no growth, a full
  set refuses chunks and warns once), hooked into the terrain (`hookTerrain`; chunk index capacity (2 x near + 3)² x 2).
* **`Trees/World/Near radius (chunks)`** (3, Chebyshev): every chunk inside it that TreeWorld holds CPU records for (TreeWorld's keep radius is
  raised to near + 1: `requireKeepRadius`) is EXPANDED on a Low job, nearest ring first, at most 4 in flight: per record its tree (`treeRecordSeed`:
  the variant, the scale - the species' `Scale` range x `Size variation` - and the yaw from the seed, `placeVariant`) on the ground of ONE Full
  `sampleGrid` at 2 m (the terrain's LOD 0 spacing) over the chunk plus the bushes' reach, plus its BUSHES.
* **The bushes of a tree** (its species' `Undergrowth`, else `Bushes per tree` - default 4, the fraction by chance - out to 8.25 m; 1.5 m .. the
  radius out, area-uniform; the bush species of its climate by `Weight`, with the same variant / scale / yaw rules; `ExpandSpecies::bushesPerTree` /
  `bushRadius`, `bushUndergrowth`), none in WATER (at the grid's nearest point: under a river's / lake's surface or the sea, or a river bed past
  "Terrain/Rivers/Vegetation clear"; the far volume's GPU mirror has no water data and keeps them).
* **The job reads only an immutable `ExpandContext`** (types, scales, far centre / radius per variant, the record-type -> species map by name, the
  sampler) and a copy of the records.
* `Expand per frame` (2) finished chunks join the set per frame (`addChunk`), the coordinate is mapped (`m_vegChunkOf`) and re-stamped in the terrain
  (`restampVegetation`). A chunk past near + 1 is removed (`removeChunk`, deferred reuse) and re-stamped; a pending one's result is dropped.
* A respawn joins the jobs (`stopExpansion`: the generation bumps, the results are cleared).

### THE COLLIDERS ("Trees/World/Colliders": `Enabled`, `Radius (m)` 80, `Bodies per frame` 64)

The expansion also lists per chunk what gets a STATIC body (`ExpandCollider`: the piece's transform), on layer "Vegetation":

* every TREE (not the bushes: theirs is empty) its species' trunk as an 8-sided cylinder HULL (`ExpandSpecies::colliderPoints`: the base radius with
  half the flare, from 0.3 m under the ground to the mean trunk height, at scale 1; the body's scale is the tree's),
* every ROCK its LOD chain's LAST level as a MESH (`m_rockColliderMeshes`: one BVH per variant, built by `spawnWorld` from
  `RockSystem::WorldVariant::collisionPositions` / `Indices` - TreeSystem's own copy, so RockSystem may free its meshes first).

`updateColliders` (main, at the end of `updateWorld`) creates the bodies within the radius of the NEAREST FOCUS POINT (`setColliderFocus`, up to 8 a
frame: the App passes the terrain collider's points - the co-op game's players and Base; none = the camera) (horizontal; at most `Bodies per frame`)
and destroys those 10 % past it; a chunk wholly past it drops all of its bodies, a chunk leaving the near radius takes them along, and the tweak off
drops every body. Only the near chunks' trees ever have one - millions of records, a few hundred bodies.

box3d create / destroy serialize on `g_bodyLifecycleMutex`: the terrain collider's update job may create its tiles at the same time. `destroyTreeSet`
(a respawn, RockSystem's mesh-user hook) drops the bodies before the rock meshes.

### THE WORLD'S ROCKS

* **In the set:** `spawnWorld` appends RockSystem's loaded types (`Globals::rocks.worldTypes()`) to the set - a GPU type per variant: ONE mesh, the LOD
  chain's level 0 in the `bark` slot on `LitRock`, no voxels and no shadow billboard (RendererVK: the culls pick its level, no wind) - and maps
  TreeWorld's rock record types to them by name. `expandChunk` turns a rock record into ONE piece (`placeRock`): variant and yaw from the seed as a
  tree's, the scale from `rockRecordScale`, laid ON THE GROUND by `RockSystem::groundTransform` (Rocks, "A rock on the ground" ([Rocks.md](Rocks.md)):
  it follows the ground's normal by `Align`).
* **Reloads:** the set's types are fixed, so RockSystem's `worldGeneration()` (its meshes arrived, changed or went - it loads in the background)
  respawns the set; and **before RockSystem frees its meshes it calls TreeSystem's mesh-user hook (`setMeshUser`), which destroys the set.**
* **ROCKS IN THE FAR VOLUME**: rock meshes hand over to the far-tree volume at its start as a tree's voxels (RendererVK tree_cull.inc.glsl: every type
  drops out of the main pass past `Far start` + `Far overlap`; a rock keeps casting its sun shadow). A rock GPU type carries its variant's OCCUPANCY
  grid (`RockVariant::density`: `ROCK_DENSITY_RES` = 16³ over its rock-local box, the field soft over one voxel; generated with the meshes) as the
  type's `density`, with `solid = true` and the SINK baked into the box (`densityMin/Max` - Sink x height; the volume stands a piece on the ground; the
  lean is left out). `spawnWorld` hands the renderer a `TreeRecordTypeGpu` per rock record type too (albedo.w = 0: a SOLID): its variants as the set's
  rock types (max `TREE_RECORD_MAX_VARIANTS` = 8), its Scale range with no size variation (= `rockRecordScale`), per variant its occupied volume at
  scale 1, the profile over the sunk box. **Keep `placeRock`'s variant / scale / yaw hashes and the volume's record expansion in step** (102 / 103 / 104,
  as a tree's). [FarTrees.md](../RendererVK/FarTrees.md) "Far-tree volume", ROCKS, has the volume side.

### The records in the far-tree volume

**The far-tree volume** takes EVERY tree from the RECORDS (RendererVK "WORLD TREE RECORDS", [FarTrees.md](../RendererVK/FarTrees.md)), never from the
set: within `Trees/Far record detail (m)` the GPU expands each record exactly as `expandChunk` (variant, scale, yaw, its bushes - the same hashes; the
terrain map's ground) and splats it in detail; beyond, its exact mass per column. So a chunk entering or leaving the near radius changes nothing in the
volume.

* The spawn hands the renderer the record types (`setTreeRecordTypes`: per TreeWorld type its variants as the set's types, Scale range, size variation,
  a tree's bush types in `ExpandSpecies::bushes` order (weights as repeats), its OWN bushes per tree / radius, per-variant mass, the height profile); a
  respawn clears them.
* **Keep `expandChunk` and `tree_volume_splat.cs`'s `splatRecordPlant` / `main` (and `tree_volume_records.cs`'s variant / scale) in step.**
* At most `TREE_RECORD_MAX_VARIANTS` (8) variants per species and `TREE_RECORD_MAX_BUSHES` (8) bush entries per tree (a warning past that).
* Without `Trees/Enabled` (no species meshes, so no density) the records are not in the volume. It re-bakes at most every 30 frames while record chunks
  change.
