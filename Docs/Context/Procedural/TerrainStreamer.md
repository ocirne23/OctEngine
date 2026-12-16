# TerrainStreamer: the terrain quadtree

> Part of the Procedural documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

The streaming of the terrain mesh around the camera: the quadtree of nodes and its LOD bands, generation, upload, residency and LOD swaps, culling
and the render push, the vegetation and grass that stand on the nodes, crack-free edges between LODs, and THE world datum (sea level, the climate
maps).

**Code:** `Code/Procedural/Private/TerrainStreamer.ixx` / `Code/Procedural/Private/TerrainStreamer.cpp`, `Code/Procedural/Private/TerrainGenerator.ixx` / `Code/Procedural/Private/TerrainGenerator.cpp` (`generateChunk`), `Code/Procedural/Private/TerrainChunk.ixx`. Shader
side: `Assets/Shaders/Terrain/instanced_indirect_terrain.vs.glsl`. Tweaks: "Terrain" (`Settings.Terrain`).

**See also:**

* [TerrainDataMap.md](TerrainDataMap.md) — the baked height / climate map (`HeightMapBaker`), the splat texture bake, the "Terrain/Water" tweaks.
* [Generator.md](Generator.md) — the heights themselves. [TerrainCollider.md](TerrainCollider.md) — the physics tiles.
* [RendererVK Terrain.md](../RendererVK/Terrain.md) — how the nodes are drawn.

## The quadtree: nodes, leaf rule, wanted set

"Terrain*" tweaks. Render-only streaming of a **QUADTREE** of terrain nodes.

* A node `(lod, coord at that lod)` covers 2^lod x 2^lod BASE chunks (`chunkSize` 256 m) with the SAME `lod0Res` (128) grid, so each level doubles the
  quad size.
* **The leaf rule** (`Ring::leafLodAt`, mirrored by the terrain VS): descend from `maxLod` (6) and stop at the first node whose band
  (`ringLodAt(nodeEdgeDist)`: `lodStep` 1.1 chunks for the LOD0 band, each next band twice as wide, `fullResDist` 0.7) reaches its lod.
* **The wanted set** (`rebuildWanted`, on main when the ring moves): the leaves touching the (2R+1)^2 base chunks around the camera's chunk
  (`ringRadius` 128 = 32 km) and the generated bounds - **~100-200 nodes**, so every per-frame decision walks them directly on main (no scan jobs). A
  far node only changes when the camera crosses its own grid. A big node sticks out of the ring by up to its own size: the far terrain-data cascade
  grows to cover it (`m_wantedHalfExtent`).
* No skirts: edge stitching (below).
* A per-chunk LOD scheme (one fixed-size chunk per coordinate, regenerated whenever its band moved) could not keep up with fast flight; the quadtree
  regenerates a node only when its own grid moves.
* **A node is ONE `RenderMesh` + its `RenderNode`, no `ObjectContainer`** (see "Single meshes" in [Scene.md](../RendererVK/Scene.md)): no per-node
  material (every node shares `m_material`, `RenderMaterial::createForMesh(TerrainLit)`), names or node tables, and no LOD chain (the quadtree IS the
  LOD). A `Resident` declares its `mesh` FIRST so it is destroyed AFTER the `node` that draws it; a retired node frees its mega-buffer ranges and
  MeshInfo slot, **so residency stays bounded across a session.**

## Generation (the pump jobs)

* **Requests:** when the ring moved (or a request ended without a resident: `m_wantedDirty`), every wanted leaf neither resident nor pending is
  appended to the pump pool, after publishing the ring the pump judges staleness by (`m_pumpRing`: no longer a wanted leaf = dropped at dequeue;
  nearest = smallest node edge distance).
* Generated on up to "Gen jobs" **self-continuing Low-priority pump jobs** (`"terrainChunkPump"`; `kickPump` CAS-claim + exit-recheck protocol,
  nearest-first). **`generateChunk` writes the upload layout (`TerrainVertex`) IN the pump** and `Renderer::createTerrainMesh` runs on the upload job
  (below), **so warm-tile mesh builds overlap cold V3 waits, which park fibers.**
* **THE NODE HOOK** (`setNodeHook`; TreeWorld's, see "World records" in [TreeWorld.md](TreeWorld.md)): right after `generateChunk` the pump records the
  node's base chunks (`nodeGenerated`, for the current sampler; cleared with `m_maps`, pruned past the ring + one maxLod node when the camera chunk
  moves) and then calls the hook with a `TerrainNodeSamples` (the sampler, the base chunks, and for a LOD0 node its own sample grid -
  `generateChunk`'s `outField`), outside every streamer lock. `pumpIdle()` = no pump running.
* **Pre-emption points** (see [Threading](../Threading/CONTEXT.md)): the pump yields to higher-priority jobs between chunks, `generateChunk` after its
  `sampleGrid` and per vertex row, and `TerrainGenV3::sampleGrid` per row. **All of them sit OUTSIDE the V3 pipeline `JobMutex`** — the Normal
  collider job samples terrain and would park on that lock behind the very job holding it, so a point under the lock deadlocks. A cold-tile inference
  itself is never interrupted; it parks the fiber anyway.

## The mesh upload job (`"terrainUpload"`)

**The mesh upload is a job too** (Normal, `m_uploadCounter`). `Renderer::createTerrainMesh` copies the node into the staging ring. Every node is
~200 KB (see [Node memory](#node-memory)), and a wrap of the 100 MB ring waits a staging fence, so uploads on main cost tens of ms.

* `update` only PICKS the batch into `m_uploads` (cap "Uploads/frame" AND "Upload MB/frame", 48 MB default; the first node always goes; the picks stay
  in `m_pending`).
* **main.cpp kicks it right AFTER `present`** (`kickUploads`), so it runs through the frame-pacing wait, and **joins it before the next frame's "Frame
  kicks"** (`joinUploads`): `createTerrainMesh` grows the MeshInfo / per-mesh tables that the begin-frame job and the entity pass's `renderNode` read.
* Everything it calls is thread-safe (the MeshDataManager alloc mutex, the staging mutex, the renderer `m_spawnMutex`), like parallel entity spawning.
* **The batch fans out across workers**: a grain-1 `parallelFor` (`"terrainUploadMesh"`), a node per task. That only pays because the staging memcpy
  runs OUTSIDE the staging mutex (RendererVK, `StagingManager`).
* The next `update` adopts the batch (`"adoptUploads"`: re-validate, `spawnMeshNode`, the vegetation stamp — all cheap, all on main; `updateResidency`
  registers). One more frame of latency. `clearResidents` joins it and drops the batch.

Everything else runs on main: the config/model polling, the terrain param setters, the fog height-map handover (the bake itself is already a job —
`HeightMapBaker::update` polls it), the wanted set, the requests, the upload pick + adopt, `updateResidency` (the retire releases GPU residency into the
renderer and unregisters the culling entry - not allowed inside the cull job's kick/join window anyway) and `RiverSystem::update`.

## Node memory

Every node is the same `lod0Res` grid: `(lod0Res+1)²` vertices, no skirt (edge stitching, below) - ~200 KB (12-byte `TerrainVertex`, height only) +
~2 KB of bricks and blocks for the ray march, no BLAS ("THE TERRAIN RAY MARCH" in [RendererVK Terrain.md](../RendererVK/Terrain.md)).

**All nodes draw ONE index range of `6·lod0Res²` indices** (`m_nodeIndices`, made before the first upload of a `lod0Res`; `terrainNodeIndices`), plus two
coarser ranges for the sun shadow pass ("Sun shadow draw cost" in [SunShadows.md](../RendererVK/SunShadows.md)).

The wanted set is roughly 25 LOD0 nodes, then ~15 per coarser level (each band is about one node wide in its own node size). A retired node's vertex range
frees at once (`retireResident` -> `RenderMesh::destroy`), so residency follows the camera; the mega-buffers never shrink - the freed ranges are holes for
later uploads.

## Residency (`updateResidency`): retire, draw camera, register

Every frame on main, after the adopt:

1. **Retire** a resident that is no longer a wanted leaf once its area is DRAWN by wanted ones - its wanted ancestor (a coarsening) or every wanted leaf
   under it (a refinement, down several levels if the bands say so), each registered and, with the culling gate, main-visible OR culled by a Main stamp
   since its registration (`registeredAt` vs `visibleCollectGeneration`: it is off screen, no hole can show there) - or when the old node is not on screen
   either; or at once when it left the ring or never drew (held). **Requiring every replacement main-visible is wrong**: one old node is replaced by many
   leaves, so a big on-screen node stayed forever, pinned the draw camera and mis-stitched every edge. While the culling is FROZEN no stamp comes and the
   old node just stays.
2. **Move the draw camera** (edge stitching, below).
3. **Register** (draw) the wanted leaves the draw camera allows. A refinement's leaves wait for their whole group - every wanted leaf under the drawn node
   they replace resident - and register together, so an old node and its replacements overlap no longer than the one-frame stamp latency. Adoption itself
   never registers.

## Culling entries and node lifetime

Each resident registers a `SpatialEntry` on `SpatialLayer_Terrain` with **`spawnVisible = false`** — nodes stream in off-screen constantly, and the guard
would pin each one in the main pass until it first entered the frustum. Its sphere is the node's bounds grown for the vegetation (a plant up to 64 m tall,
its crown up to 16 m past the node's edge).

**Its userData is the `Resident*`**, so the hand-over push needs no lookup and reaches the node AND its vegetation. That address must outlive every list
that holds it: residents are heap-held (`m_residents` maps to a `unique_ptr`), and an evicted / cleared one is **retired** (`retireResident`: culling
entry, node and mesh released at once; the memory kept in `m_retired` until `visibleCollectGeneration` moves past its value, freed at the top of
`update`). The walk meets its destroyed node and `renderNode` skips it.

## The render push (`render(renderer, ocean)`)

**The push is `render(renderer, ocean)`, not `update`.** main.cpp calls it right after `ocean.update` (which may rebuild the sector grid). It kicks
`ocean.render(gate)` first, then its own job, whose ONE walk of the hand-over pushes every value: a tagged ocean sector's `RenderNode*` or a node's
`Resident*` (its node, and its vegetation - below), each with its node's own pass mask (nodes `PASS_ALL`, sectors `PASS_MAIN` or 0 when dry). Nothing is
resolved on main. It runs with the terrain disabled too (the walk still pushes the ocean's sectors; `m_renderReady` = "update ran enabled" gates the
node-only parts).

### The two sets: main-visible, and shadow + GI

**The render push never walks the ring.** Two sets:

1. **Main-visible nodes** come from the cull job's Main stamp through the Spatial visible-set hand-over, collect slot 1
   (`setVisibleCollect(SpatialLayer_Terrain, 1, ECollect::UserData)` in `initialize`, `visibleUserData(1)` in `render`) → `PASS_ALL`. The slot holds
   userData VALUES read in the cull job (zeros dropped there), so the walk reads no pool row; a node evicted since the stamp is a retired, destroyed node,
   skipped by the push.
2. **Main-culled nodes keep shadow + GI** (the ground behind the camera must stay in the TLAS and the sun cascades), but only inside a `forEachInSphere`
   around the renderer's scene focus with radius `max(shadow maxDistance + casterPad, giTlasRange())` — the range past which the GPU shadow cull and the
   TLAS range bound drop the push anyway; farther ground gets its sun shadow from the terrain march over the baked height map. `MainOnly` skips this set; a
   main-stamped hit is skipped by the query itself (`forEachInSphere(..., SpatialPassBit_Main)`), tagged sectors and zero entries by the emit. Culling `Off`
   keeps the plain walk over every registered resident.

### The jobs

**The walk and the pushes run on workers** (`"terrainRenderPush"`, High, `m_renderCounter`); main.cpp calls `joinRender()` right before `present`, and
`update` / `clearResidents` join it before they touch `m_residents`. The job fans the hand-over list out over a High `parallelFor`
(`"terrainRenderPushChunk"`, auto-grain `m_renderPushCost`) and runs the sphere query BESIDE it as a job of its own (`"terrainRenderPushSphere"`), then
merges the vegetation and hands the main-drawn nodes to `RiverSystem::drawChunks` (see [Rivers.md](Rivers.md)).

**The two sets are disjoint** (the query skips main-stamped entries, and the list holds each entry once), which `renderNode` needs: it writes the node's
transform upload state. Culling `Off`'s walk over `m_residents` stays serial (a debug mode).

## Vegetation stored in the nodes (`setVegetation`, `restampVegetation`)

**THE VEGETATION IS STORED IN THE NODES** (`setVegetation(lookup, sink, numChunks)`, TreeSystem's GPU tree set; its chunks are the BASE chunks): every
resident holds, per base chunk it covers (4^lod atomics + a count the walk skips empty nodes by; only nodes near the camera carry any - `Trees/Near
radius`), the index of that chunk's vegetation (`lookup`, -1 = none; re-stamped on every resident by `setVegetation`, which joins the walk first).

* The walk notes them with the node's pass mask (main-stamped `PASS_ALL`, the shadow/GI sphere `PASS_SHADOW | PASS_GI`), merges a chunk drawn twice (a
  swap's old + new node: the masks OR'ed), and hands the frame's list to `sink` at its end, on the walk's worker.
* The pushes note it from several workers: each mask is OR'ed through an `atomic_ref`, and the push that first sets a chunk's mask lists it in
  `m_vegTouched` (one slot per vegetation chunk, `m_vegTouchedCount`); the list order does not matter to the tree culls.
* `vegetationRouted()` = this frame's walk carries it (the nodes draw and a sink is set); otherwise the owner submits its vegetation itself.
* **`restampVegetation(coord)`** (TreeSystem's world mode adds / removes one base chunk): re-stamps that chunk's entry in every resident node over it
  (retired ones to -1) from `lookup` WITHOUT joining the walk - the stamp is an atomic, the walk sees the old or the new index, and the owner keeps a
  removed index unused until the next frame.

## The grass ground list (`setGrassGround`)

**THE GRASS STANDS ON THE NODE MESHES** ("Procedural grass", [Grass.md](../RendererVK/Grass.md)): at the end of every enabled `update`, every BASE chunk
within `renderer.groundRange()` (a lookup per LOD each, no walk) goes to `Renderer::setGrassGround` with the finest DRAWN node over it: the chunk's first
vertex in that node's mesh and its cells per side (`lod0Res >> lod`), plus the node row stride (`lod0Res + 1`, UBO `present_groundStride`) - a base chunk
inside a bigger node is a sub-grid of it. The GPU reads their vertices. The renderer keeps the list ONE frame, so a disabled terrain simply sends none.

## Edge stitching (no skirts)

Two neighbouring nodes can be different LODs; the finer one has extra vertices along the shared edge that the coarser one does not (T-junctions: cracks).
Instead of a skirt, **the terrain VS snaps the finer side's edge onto the coarser side's straight edge**. Every node has the same grid, so a node one level
coarser has a vertex on every 2nd vertex of the finer one's edge (aligned: a node's edge starts on its coarser neighbour's lattice).

### The data and the shader (`terrainStitchedHeight`)

* **The data**: no stitch data on the vertex but the node's LOD (`TerrainVertex::normalLod`). A neighbour 1 / 2 / 3 LODs coarser has its vertices on every
  2nd / 4th / 8th of ours, at the same world points (sampled there by both nodes, so they match exactly), and draws the edge as the line between those
  heights.
* **The shader** (`instanced_indirect_terrain.vs.glsl`, `terrainStitchedHeight`): a vertex on one edge (found by its local x / z = 0 or the node size; a
  corner is on every lattice) takes the two BASE chunks on either side of it (the same pair from both nodes), computes the quadtree leaf LOD over each
  (`terrainLeafLod`, at the draw camera), and when the coarser of the two is above its own (at most 3 LODs) takes the straight line between the two vertices
  of the coarser lattice on its edge, read from the mesh relative to `gl_VertexIndex` (one vertex apart along a north / south edge, a row apart along a west
  / east edge). An interior vertex reads no neighbour.
* `terrainLeafLod` / `terrainRingLod` / `terrainNodeEdgeDist` mirror `Ring::leafLodAt` / `ringLodAt` / `nodeEdgeDist` **bit for bit** (the same float
  operations in the same order - `ringLodAt` is a threshold loop, no log2): both nodes of an edge must agree.
* UBO `terrain_stitch` (base chunk size, 0 = off; the draw camera; `lod0Res`) and `terrain_stitchBands` (`Renderer::setTerrainStitch`, every enabled
  update). Tweak `Terrain/Edge stitching` (off = the cracks, a debug view).

### The draw camera

**The DRAW CAMERA - why the shader cannot use the ring camera.** A node's drawn LOD differs from the wanted tree until its replacement lands (seconds on a
cold tile). Both sides compute the same edge LOD only if no drawn node is COARSER than the leaf the shader computes over it (a finer one has every vertex it
needs). So the streamer keeps `m_drawCam` (a `Ring`: camera + bands) with the **invariant: a resident is registered (drawn) only while it lies inside a leaf
of the draw camera's tree** (`lod <= m_drawCam.leafLodAt(firstBase)`):

* a wanted leaf too coarse for it (a coarsening behind the camera) waits unregistered (held); refinements always fit;
* a retire needs REGISTERED replacements (a held one cannot take over, on screen or off);
* the draw camera FOLLOWS the ring camera as far as the registered residents allow: `updateResidency` tries `DRAW_CAM_STEPS` (8) points from it to the ring
  camera (quarter-chunk lattice, the ring's bands) against every registered resident and takes the farthest that keeps the invariant, before registering. So
  refinement ahead is never delayed, and in fast flight the draw camera trails only by the generation lag (the pending refinements nearest the ring camera
  block the last steps) - not by the flight length.

**The UBO lags one frame** (the begin-frame job builds it before `terrain.update`), and a node registered in an update draws in the main pass only from the
next frame (its first stamp) - so this frame's drawn set always keeps the invariant for the camera the UBO carries. Culling `Off`'s walk skips held nodes.

### What is not stitched

* **Not stitched:** the shadow pass (`shadow_depth.vs`), the terrain ray march, the grass and clutter (they read the unsnapped vertices) - all off by the
  tiny T-junction error at a LOD edge.
* **Tessellation:** every edge to a coarser node is >= `fullResDist + lodStep` chunks (~460 m) away, past the tessellation fade end (75 m), so the displaced
  relief only meets LOD0 against LOD0.

## It owns THE world datum (sea level, climate maps, baked data)

Handed out, never duplicated:

| Accessor | Consumer |
|---|---|
| `seaLevel()` | **The ocean floats on this rather than owning a second copy** — the generator builds its heights around it (moving it regenerates nodes), and the swash gate compares the two, so a fork switches the swash off everywhere. Valid even while terrain is disabled. |
| `activeClimateMaps()` | The collider, the trees, the rocks, the clutter. **nullptr while terrain is disabled** — consumers treat that as "no terrain" rather than sampling a field that is not drawn. |
| `activeWaterReach()` / `activeFlowField()` | The ocean's shore bake, **so the two bakes cannot drift apart.** |
| `activeTerrainData()` | The ocean's CPU buoyancy and wind-steering votes. **A re-bake swaps in a NEW object**, so a consumer holding the old `shared_ptr` keeps a coherent snapshot. See [TerrainDataMap.md](TerrainDataMap.md). |
| `sampleInlandWaterHeight()` / `hasInlandWater()` | The App's buoyancy (rivers and lakes; see [Rivers.md](Rivers.md)). |
