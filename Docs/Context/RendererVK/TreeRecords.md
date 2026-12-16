# Tree records and the tree instance set (`TreeRecordPool`, `RenderTreeSet`)

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

How placed trees, bushes and world rocks reach the GPU: the pool of 4-byte world tree records per terrain chunk, and the baked tree set
whose pieces the culls and the TLAS writer turn into instances (the three slots, the type table, chunks, RT range).

**Code:** `Code/RendererVK/Private/Data/TreeRecordPool.ixx`, `Code/RendererVK/Private/Data/TreeRecordPool.cpp`, `Code/RendererVK/Public/TreeRecords.ixx`, `Code/RendererVK/Public/RenderTreeSet.ixx`, `Code/RendererVK/Private/RendererTrees.cpp`; shaders
`Assets/Shaders/Trees/`: `tree_record.inc.glsl`, `tree_cull.inc.glsl`, `tree_type.inc.glsl`; `GI/gi_tlas_instances.cs.glsl`.

**See also:** [TreeShading.md](TreeShading.md) (how a tree is shaded), [TreeVoxels.md](TreeVoxels.md) (the voxel tier and the far voxel
trees), [TreeShadows.md](TreeShadows.md) (the shadow billboard), Procedural [TreeWorld.md](../Procedural/TreeWorld.md) (who writes the
records).

## World tree records (`TreeRecordPool`)

In Data/; the API types - `TreeRecordTypeGpu`, the ground layout, `TreeRecordStats` - in
`Public/TreeRecords.ixx`; `resetTreeRecords` / `addTreeRecordChunk` / `removeTreeRecordChunk` /
`updateTreeRecords`, main thread after beginFrame; Procedural TreeWorld.

* **What it holds**: every
  terrain chunk's 4-byte tree records - right after its GROUND (`TREE_RECORD_GROUND_RES`² = 17² heights over the chunk,
  16-bit above its minimum, `TREE_RECORD_GROUND_WORDS`; every chunk has one, trees or not) - in ONE fixed-size
  HOST-VISIBLE sequential-write pool (ReBAR when the device has it; `Trees/World/GPU pool (MB)`, 48; 64-record
  blocks, best-fit `IndexRangeFreeList` + a bump top) and a TABLE of the resident chunks (`TreeRecordChunkGpu`: coord,
  first, count; host-visible per frame slot, rewritten for the current slot when changed).
* **The pool never grows**: a chunk that does not fit is refused (`stats().refused`); only a size change drains the GPU.
* A chunk's range is written once by a direct memcpy into blocks no frame reads - **NOT through the staging ring**: a full ring
  submits and waits a fence under the staging mutex, and the TreeWorld pool job runs on main whenever main helps at a join
  (spikes of tens of ms).
* A removed chunk's blocks are reused NUM_FRAMES_IN_FLIGHT frames later, when every frame whose
  table listed it is done (later while a far-volume bake that started before the removal still runs: it works from a
  table snapshot).
* The far-tree volume's bake reads them ("World tree records" in [FarTrees.md](FarTrees.md)), and the pool holds the record types
  (`setTreeRecordTypes`, drains the GPU - a world spawn).
* **The CHUNK MAP** (`TreeRecordMapGpu`, per frame slot with the table): a toroidal mapSize² grid (a power of two over the ring's
  diameter; `resetTreeRecords(bytes, ringRadius)`), indexed by the chunk coordinate & (mapSize - 1), holding the
  coordinate (checked) and its ground's pool word: any position -> its ground (`treeRecordGround`,
  tree_record.inc.glsl).

`setTreeRecordTypes` takes the world set as a `const RenderTreeSet&` (a friend of its state reads the id).

* **The record TYPES** (`TreeRecordTypeGpu`, mirrored in `tree_volume_splat` / `tree_volume_records` / `tree_volume_far`): how a record
  expands into the world set's volume types (variant, scale and yaw from the record's seed, its bushes), and the species' extinction per
  height for the far columns: `P(h) = mass x shape(h)`, `shape` over `TREE_RECORD_PROFILE_BINS` (32) bins integrating to 1 at the mean
  size. `mass` 0 = not in the volume. `albedo.w` = 0: a solid rock (occupancy grids, colour from the climate's bedrock).
* With the types set, the far volume takes EVERY tree from the records and none from the world set.

## Baked tree records (the `RenderTreeSet` handle)

Public, move-only RAII; `create` / `render` / destroy, its bodies the
RendererState helpers `createTreeSet` / `renderTreeSet` / `destroyTreeSet` in RendererTrees.cpp - + `tree_cull.inc.glsl`;
its value types are nested: `Rep`, `Type`, `Piece`, `ChunkDraw`.

A SET of placed procedural tree pieces sharing a table of piece
TYPES (bark / bark-fade / leaves / leaves-fade / voxel / shadow-billboard representations + the crossfade band), each
chunk uploaded ONCE to DEVICE-LOCAL buffers. Trees do not move, so nothing about them is written per frame: no render
nodes, no stream entries, no pass of their own (**do not rewrite tree records into the host-visible stream per
frame**: an expand pass that did cost ~7.5 ms of GPU).

Destroying a set drains the GPU (rare: respawn / reload), so it must die before the meshes and materials its types
name. Texture / mesh streaming notes are skipped: tree textures are pinned and `RenderMesh`es never stream.

### The piece and the type table (`TreeCullPieceGpu`, `TreeCullTypeGpu`)

* `TreeCullPieceGpu` 64 B: transform + band centre/radius + type.
* `TreeCullTypeGpu` 192 B, six 32-byte sectors, mirrored in `tree_type.inc.glsl`:
  * the six records, the distance / band and a `shadowDistance` - beyond it from
    the cascades' centre the shadow cull drops the piece from every cascade, before the transform loads: the
    bushes, a texel or less in the far cascades;
  * then the type's VOXEL GRID (its box: min, size, 1 / size, the cube
    root of its volume; its textures and header - `RenderTreeSet::Type`'s `voxelGrid*`, required with a voxel record),
    which the LitTree shaders and the voxel tier's fragment shader read;
  * then the type's LEAF COLOURS (`Type::leafColour / leafTone / leafAccent / leafTwig`, linear): a `MATERIAL_FLAG_LEAF`
    material's texture on LitTree holds NO colour (a
    tone, a shade, a twig share; the accent share in its normal map's B), so the species with one leaf shape draw ONE
    texture, and `treeLeafAlbedo` (`tree_type.inc.glsl`) forms the colour in the fragment shader - Procedural
    [TreeTextures.md](../Procedural/TreeTextures.md) "Leaf textures are shared".
* **The main cull writes a tree's TYPE into the low 16 bits of its
  record's `meshIdxMaterialIdx`** (a plain instance's mesh index; no scene shader reads a tree's): at most 65536 types
  a set.
* **`Type::farRing`** (off for a bush): only such a type gets an entry in the far voxel trees' tables
  (`farTypes` / `farBuckets`, "The far voxel trees" in [TreeVoxels.md](TreeVoxels.md)) - a bush has a voxel tier in the set, but far
  out it is a few metres tall, and its voxel boxes would use up the bucket limit.

### Chunks (`addChunk` / `removeChunk`)

**A set is split into CHUNKS** (contiguous piece ranges - Procedural: one per terrain chunk).

**The chunks change at run time** (`RenderTreeSet::create(types, capacity)` / `addChunk` / `removeChunk`, main after
beginFrame; Procedural's world mode): the types fixed, a FIXED capacity of
piece slots in blocks of 64 (no growth, no drain; a full set refuses the chunk), each chunk written once through
the staging ring (`writeTreeChunk`: RT-capable first, bucket sizes); a removed chunk's slots
are reused NUM_FRAMES_IN_FLIGHT frames later, its index from the next frame on. `m_treeSetMutex` covers the chunk
table: main adds / removes while the terrain walk lists (`render`). The far volume never splats a set's pieces: the
world's trees reach it through their records ("World tree records" above), expanded into the set's volume TYPES.

### Per frame: `bind` and `render`

* `bind()` (main, every frame) picks the set the recorded culls bind (a change re-records).
* `render(chunks, scale, forceFar)` - **ANY THREAD**, once per frame between beginFrame and
  present (Procedural calls it from the terrain's render walk) - takes the frame's drawn chunks with their PASS bits,
  writes the frame slot's host-visible LIST (`piece | passMask << 28` per listed piece, binding 22 / 15 / 11 in the
  main cull / shadow culls / TLAS writer), claims ONE instance range (3 FIXED records per LISTED piece -
  tree_cull.inc.glsl's slot layouts) and notes each listed chunk's precomputed bucket sizes (per distinct level-0
  mesh) — nothing per piece on the CPU but the list entry.
* The culls skip a listed tree without their pass bit (a
  chunk only in the shadow / GI sphere draws no main records; the TLAS writer wants `PASS_GI | PASS_SHADOW`).
* A second call in a frame asserts and is dropped (`m_treeCullTaken`). Destroying the bound set after this frame's
  claim keeps the range claimed with NO trees (`u_present_treeCount` = 0): the threads skip the range whole.
* The UBO carries the range (`u_present_treeRangeBase` / `treeRangeLength`) and `u_present_treeFarScale` /
  `treeForceFar` / `treeVolumeStart` (the far-tree volume's start, 0 = no volume): **`UboPresent` values, uploaded
  in `present()` by `evaluatePresent`**, because the UBO uploads in beginFrame, before the claim (a 0 / 0 range made
  the culls read never-written entries as instances: garbage mesh indices, out-of-bounds bucket writes).
* The buffers are bound at bindings 20/21 (main cull) and 13/14 (shadow culls) — descriptors written at RECORD
  time, so the culls bind ONE set (`m_treeCullSet`, the set rendered; changing it or destroying it re-records; a
  second set in one frame asserts). With no set, `m_treeCullDummy` is bound.

### The culls build the records, ONE THREAD PER TREE

The dispatch covers the stream below the range, one thread
per LISTED piece (`u_present_treeCount` = the list length), then the stream above it (`u_present_treeThreads` =
the thread count; `treeCullThreadInstance` maps a thread to its instance, and a tree thread through the list to
its piece and pass bits).

* A tree thread decides once — `treeCullMainPiece` (main cull: the mesh / crossfade /
  voxels / none decision from the distance to the centre view) or
  `treeCullShadowPiece` (shadow + rain-shelter culls: the SHADOW BILLBOARD is the caster at every distance; a type
  without one casts its mesh) — and runs the per-instance cull for each record in `[kBegin, kEnd)` (record k at its first
  record + k).
* ONE call site of that body (`cullInstance` / `cullCaster`, the loop serves the plain instance with
  k = 0): each call site is a full inlined copy.
* **Both culls are `local_size_x = 64`**
  (`IndirectCullComputePipeline::update` dispatches ceil(threads / 64) groups; one thread per workgroup leaves 31 of
  32 lanes idle).
* A tree whose whole sphere is off screen returns before its records.
* Tree meshes have NO LOD chains (Procedural uploads
  level 0 only): both culls skip the LOD group lookup for tree records, and no hysteresis slots are allocated;
  prev transform = none (w 0 — trees never move).

**THE THREE SLOTS**: 0 = bark, 1 = leaves, 2 = the far representation.

* MAIN pass: the meshes before the type's
  band, its VOXEL record after it, both inside it (the meshes on their fade-out materials, the voxels' material
  fades in); a type with no voxel record draws its meshes at every distance.
* SHADOW passes: slot 2 alone - the
  type's `shadowBillboard` record, or with "Trees/Voxel shadows" its voxel record; a type with neither casts slots
  0 and 1. **The shadow billboard never enters the main pass**: it has no albedo and no normals
  (`MATERIAL_FLAG_BILLBOARD` in [TreeShadows.md](TreeShadows.md)).
* Fixed slots, **no per-frame pool** (a per-frame atomic pool ran out with many trees +
  bushes, and an overflowing tree drew undithered).

**Far trees out of the near cascades:** the shadow cull keeps a tree record in cascade c only while
`distance(centre, u_sceneFocus) − radius ≤ split(c) + margin` (`Trees/Foliage shadow cascade margin (m)`, 64,
`u_present_treeShadowMargin`): a cascade's box runs far up-sun and takes in thousands of distant trees; the margin
keeps the long shadows of trees just up-sun of its range.

### A rock of the set (Procedural's world rocks)

A type with ONE mesh in the `bark` slot on `LitRock` - both
culls know it by the record's pipeline index (`PIPELINE_IDX_LIT_ROCK`, a compare on a loaded word: no extra load
for a tree record) and give it what a tree record lacks, the mesh LOD pick (STATELESS - `lodSelectLevel` with no
last level: the record has no hysteresis slot), and withhold what a tree gets: the wind (the bound's sway growth,
the shadow VS's bit 15 trunk bend). `treeCullRtPiece` and `initTreeSetTypes`' RT-capable test fall back to the
bark record for a type with neither shadow billboard nor leaves. In the main pass a rock hands over to the far-tree
volume at its start, as every type does (`treeCullMainPiece`); it keeps casting its sun shadow.

### Trees in the TLAS (GI, RTAO, RT shadows, the ocean / film reflections)

* The TLAS slots are the stream outside the
  tree range + ONE per tree of the list's **RT SECTION** (`treeCullTlasInstance`, the section length a push
  constant; `u_present_giTlasNumInstances` = stream + section, and the TLAS capacity grows by that demand,
  `m_giTlasDemand`). `writeTreeChunk` puts each chunk's RT-CAPABLE pieces first (a type whose RT
  representation has a BLAS - `RayTracingScene::hasStaticBlas`; bushes have none) with a sphere around them;
  `render` lists those of the GI / shadow chunks whose sphere reaches into `Trees/RT range (m)`
  FIRST, then everything else, which takes no TLAS slot.
* `gi_tlas_instances` (bindings 9 / 10 / 11) builds a tree's
  instance from the same static data with `treeCullRtPiece` - the shadow billboard (a type without one: its leaves only),
  off beyond **`Trees/RT range (m)`** (default 1000 m, `u_foliage_rtRange`, 0 = only "RT/TLAS Range") from the scene
  focus: every tree in the TLAS is an overlapping box every GI / shadow ray traverses. A mesh created without a
  BLAS (bushes) is inactive anyway.
* Since the range's stream entries are never written, it puts the MATERIAL in the
  custom index: **bit 23 set = a tree, bits 0..15 = its material** (a stream instance's custom index stays its
  index, below 2^23). Every ray-query consumer reads only the material from `in_instances[custom]`, so each takes it
  from the custom index when bit 23 is set (`rt_shadow.inc`, `gi_probe_trace`, `rtao`, `ocean.fs`,
  `terrain_film.fs`) - no extra binding anywhere. The geometry comes from the sbt-offset RT mesh index as for any
  instance; the billboards keep their own mask ("The ray masks" in [TreeShading.md](TreeShading.md)).
* **THE BARK FOR RTAO**: the RT section's FIRST part is the chunks
  that reach into RTAO's range ("RTAO/Max Distance" + "Radius" from the scene focus; `m_treeCullAoPieces`, a second
  push constant), and each of their trees takes a SECOND slot after the section's: its BARK mesh (`treeCullAoPiece`,
  which tests the tree itself; not for a type whose RT representation is the bark already - a rock), with the mask
  `RT_MASK_TREE_BARK`.
* The three that SHADE a hit (`gi_probe_trace`, the water's
  `water_scene.inc`, `terrain_film.fs`) take a billboard's albedo from its two colours and its normal from the crown
  shape (`tree_card.inc.glsl`, `MATERIAL_FLAG_BILLBOARD` in [TreeShadows.md](TreeShadows.md)): it has no albedo texture and no
  normals of use.
