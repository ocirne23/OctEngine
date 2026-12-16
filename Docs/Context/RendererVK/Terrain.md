# Terrain: the draw, the geometry, the ray march, tessellation

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

How the renderer draws the streamed terrain mesh: the world-scale params that Procedural pushes in, the 12-byte terrain vertex, the
height-field ray march that stands in for a terrain BLAS, and the near-camera tessellation. What the ground LOOKS like and the water
on it are in the docs below.

**Code:** `Code/RendererVK/Private/Data/TerrainResources.ixx` / `Code/RendererVK/Private/Data/TerrainResources.cpp`, `Code/RendererVK/Private/Pipeline/StaticMeshGraphicsPipeline.ixx` / `Code/RendererVK/Private/Pipeline/StaticMeshGraphicsPipeline.cpp`, `Code/RendererVK/Private/RendererUbo.cpp`,
`Code/RendererVK/Private/RendererSettings.cpp` (under `Code/RendererVK/Private/`); `Assets/Shaders/Terrain/`: `instanced_indirect_terrain.vs.glsl` / `.fs.glsl`,
`terrain_tess.tcs.glsl` / `.tes.glsl`, `terrain_ray.inc.glsl`, `terrain_height.inc.glsl`; `Code/Settings/Public/Terrain.ixx`.
Tweaks: "Terrain/Tessellation", "Shadows/Debug mode" (the march's step view).

**See also:**

| Doc | What is in it |
|---|---|
| [TerrainMaterial.md](TerrainMaterial.md) | The ground's surface: splat materials, climate boxes, beach / river bed, biplanar rock, the noise texture, macro variation, parallax, anisotropy; the rock material (rocks, dead wood, cactus) |
| [FactionMap.md](FactionMap.md) | The faction map: the tint of enemy / player land on ground, grass, trees, rocks and fog |
| [TerrainWetness.md](TerrainWetness.md) | Terrain surface water: the wetness clipmap, the film (puddles), wet ground, glints; the rain occlusion map |
| [WaterSurface.md](WaterSurface.md) | The ocean's shading rules and its FFT simulation, the spray; the river and lake water |
| [TerrainStreamer.md](../Procedural/TerrainStreamer.md) | The CPU side: the quadtree, node memory, edge stitching |

## Terrain params and settings (`setTerrainParams`)

Procedural pushes the world-scale params in; the terrain state lives in `TerrainResources`
(`Data/TerrainResources.ixx`). The "Terrain/Water", "Terrain/Textures" and "Terrain/Tessellation" tweaks are
`Globals::settings.terrain` (`TerrainSettings`, Settings.Terrain), read by the UBO build every frame.

**`setTerrainParams(meshRadius, seaLevel, lapseRate)`:**

* `meshRadius` is the radius inside which streamed chunks are guaranteed resident — **the fence for the ocean's land cull, and
  CPU-side ocean culling must fence on the SAME value its vertex shaders do**, or it deletes water the VS would have drawn
  (`getTerrainMeshRadius()`).
* **The VS land cull (`oceanVertexCulled`, "Ocean/Shore/Cull margin (m)") runs only where a vertex's whole footprint reads the NEAR
  data cascade at full weight**: the far cascade is not the drawn mesh (tried: a far cull with a flat error allowance - it removed
  water along distant shores).
* `lapseRate` is the other half of the temperature reconstruction: the map bakes the SEA-LEVEL baseline and the shaders multiply this
  by the height THEY shade (`terrainTemperatureAt`) — **ONE value for the world, so no consumer can disagree with another.**

## The terrain vertex

`RendererVKLayout::TerrainVertex`, 12 B; GLSL `mesh_vertex.inc.glsl`: the height, an octahedral normal (two snorm14; a height field's
normal has y > 0, so no fold) with the under-water bit and the node's LOD in one word, and 4 bytes - river influence, flow speed
(/ `TERRAIN_VERTEX_SPEED_MAX`), grid column, grid row.

**X/Z are not stored**: `terrainVertexXZ` = the grid position x LOD0's quad size (`u_terrain_stitchBands.w`) x 2^lod. Eight bits of
grid position cap "LOD0 resolution" at 128.

**It sits in the MeshVertex mega-buffer**, at a vertex offset in its own units (`VERTEX_BUCKET_BYTES` is a multiple of both strides),
so nothing rebinds a buffer inside the DGC executes:

* The terrain VS and the shadow VS read it from a storage block by `gl_VertexIndex`, with no vertex attributes. The terrain variants
  share the execution set's MeshVertex vertex input and do not consume it. **The shadow pipeline has no vertex attributes at all**:
  its ONE multiview pipeline draws both formats (bit 8 of the instance's packed word, without bit 15 = a terrain node). A second
  block on the buffer's binding (`in_terrainVertices`) names the format.
* **Every node of one `lod0Res` draws ONE index range** (`RenderMeshIndices`, held by TerrainStreamer; `RenderMesh::m_numIndices`
  0 = not the mesh's to free): the indices are relative to the vertex offset.
* **A mesh on TerrainLit must be a `createTerrainMesh` mesh.** An `ObjectContainer` material override to TerrainLit would draw a
  48-byte mesh with this VS; `.oc` files cannot select it (`parsePipeline`).

## THE TERRAIN RAY MARCH (`terrain_ray.inc.glsl`)

**The terrain has no BLAS and is not in the TLAS** (`createTerrainMesh`: not raytraced): every ray walks the node vertices as a height
field, then traces the TLAS up to the march's hit (`terrainRayMarch(o, d, tMin, tMax)` returns tMax for a miss). An any-hit ray that
hits the terrain traces nothing.

In: `rtShadowVisibility` (so the GI's and the lit core's shadow rays), the RTAO, `volRayVisibility`, the rain occlusion, the GI
gather, `traceScene`, the film's mirror.

### The march loop, the bricks and the blocks

* **One flat loop, four levels**: a base chunk (with the height range of the node over it), a block (4 x 4 bricks, 64 m at LOD0:
  `TERRAIN_BLOCK_SHIFT`; a low-sun ray over a chunk with a hill in it would otherwise step brick by brick), a brick (8 x 8 cells:
  `TERRAIN_BRICK_SHIFT`), a cell (its two triangles, with the mesh's diagonal). Each step takes the coarsest level that rules the ray
  out up to where the ray leaves it.
* A cell's height is linear in t on each side of the diagonal, so the hit is exact. Between steps only the ray's side of the surface
  survives, and a side change between two steps is a hit: so a ray across a T-junction at a LOD edge cannot leak.
* Stops at 256 steps (a miss). Both sides of a triangle hit, like a ray query, so a hit normal with y > 0 facing away is still the
  GI's backface.
* **The bricks and blocks**: min and max height per brick, then per block, in the node's vertex allocation, after its
  `(lod0Res + 1)²` vertices (`generateChunk`; about 2 KB per node, `RenderTerrainMeshData::vertices` holds them in whole vertices).

### The table (`TerrainRayFrameGpu`)

* One host-visible buffer per frame slot, `uploadTerrainRayFrame` in present: the base chunks around the scene focus out to "RT/TLAS
  Range" + a chunk, at most 65 per axis, each with the finest drawn node over it (`setTerrainRayNodes`, every frame from
  `TerrainStreamer::update`; a frame without a call marches nothing). A ray past it misses, as past the TLAS range.
  A LOD hand-over keeps two resident nodes over a chunk: the table takes the finer one.
* **No descriptor**: a device address, `u_present_terrainRay.xy` (the preamble enables `GL_EXT_buffer_reference` and `_uvec2` in every
  shader); `pc_terrainRay` in the rain occlusion, which binds no frame UBO (`#define TERRAIN_RAY_TABLE`). The table holds the vertex
  mega-buffer's address, and reads through it are not bounds-checked: the march clamps every index.
* **The node grid is baked**: `u_terrain_rayChunkSize`, `u_terrain_rayLod0Res`, `u_terrain_rayLod0Quad` (lockable UBO values), so the
  march's sizes fold and do not stay live across its loop (this took the tessellated ground FS from 72 to 64 registers). The rain
  occlusion has no frame UBO and reads the same values from the table.

### A hit's normal and albedo

* **A hit's normal** = `terrainRayNormal(hitPos)`, the interpolated vertex normals (a second lookup after the march, so the march keeps
  nothing but t); `terrainRayRiver(hitPos)` reads the vertices' river influence the same way.
* **A hit's albedo**: `TERRAIN_RAY_ALBEDO` (the material's white fallback) in the GI and the film's mirror, `waterBedAlbedo` (the
  splat) in `traceScene`.
* **Land above the water takes THE GRASS over that splat** (`grassRayAlbedo`, grass.inc.glsl - [GrassShading.md](GrassShading.md)
  "THE FAR TIER"): no blade is in the TLAS, so a reflected meadow was bare soil. The ocean's hook tests the hit against its column's
  calm level; the river's knows a mirror ray by its missing column, and gives such a hit **the river value of its own vertices**
  (`terrainRayRiver`, terrain_ray.inc.glsl: `terrainRayNormal`'s lookup on the data word) and no wet darkening - so a bank's and a
  lake shore's sand, the floodplain's thinning grass and the dry soil reflect as the terrain draws them. A body ray keeps river = 1
  (the bed) and the full darkening.

### Shadows, RTAO and the step view

* **The RT sun shadow marches once per pixel** (`traceSunVisibility`), on its first ray: the rays are nearly parallel, and a march
  costs up to 256 steps at low sun. A hit shadows the whole pixel; the terrain's penumbra is that ray's jitter over the frames. The
  other rays trace the TLAS only.
* **The RTAO's relief skip**: a march hit nearer than the relief depth is the underside of the flat mesh: it marches once more from
  past that hit.
* **The step view**: "Shadows/Debug mode" = Terrain march steps (`terrainMarchDebugColor`, baked as `SHADOW_DEBUG` 5) marches once
  toward the sun from every lit pixel, on the RT path or not. Bands of the step count, because tone mapping and fog move a ramp: 1..7
  blue, 8..15 cyan, 16..31 green, 32..63 yellow, 64..127 orange, 128..255 red; magenta = stopped at 256 steps.

## Terrain TESSELLATION ("Terrain/Tessellation/*", `u_terrainTess_*`)

**The on / off switch is BAKED**: "Terrain/Tessellation/Enabled" (default on) → the cull's `TERRAIN_TESS_ROUTE` 0/1, and whether
`m_terrainTessPipeline` is built and its draws recorded (the `Renderer::attachSettingsListeners` listener, RendererSettings.cpp: GPU
idle, reload, re-record; the parallax switch in [TerrainMaterial.md](TerrainMaterial.md) works the same way).

**Not tessellated:** the shadow map (a user decision: near relief casts the flat mesh's shadow), the TLAS, the collider, the film
([TerrainWetness.md](TerrainWetness.md)).

### The pipeline, the routing and the draws

* **It cannot live in the DGC execution set.** Every pipeline in an indirect execution set must have the initial pipeline's shader
  stages (VUID-vkUpdateIndirectExecutionSetPipelineEXT-11152), plus identical static state and fragment outputs. So
  `StaticMeshGraphicsPipeline` owns a second `GraphicsPipeline`, `m_terrainTessPipeline` (the ground only; the film is never
  tessellated), built by `buildTerrainTessLayout` from the main layout: the same bindings (identically defined set layout, so the SAME
  descriptor set binds), vertex input, push ranges and baked fragment defines. `indirectBindable = false`.
* **Routing (the cull):** only a `TerrainLit` chunk whose bounding sphere reaches inside "Fade end (m)" (+1 m for the VR eyes, from the
  centre view) goes to the tess draws; a chunk wholly past it is the same surface (edge factor 1, no displacement) and takes the plain
  DGC path. A routed instance still allocates its DGC slot (the bucket claim), but that sequence draws `indexCount = 0`; the real draw
  goes to `out_terrainTessCommands` (binding 16, `atomicMax(idx + 1)` like the film). Same 24 B per-mesh-slot layout. Relies on ONE
  instance per terrain mesh (one `RenderMesh` + node per chunk): the DGC entry is per mesh, the routing per instance.
* **Draws:** `record()` draws them with `drawIndexedIndirectCount` (offset 4 skips `pipelineIndex`, stride 24) right after the opaque
  execute, then rebinds everything (a generated-commands execute leaves the bound state undefined). The count is the compacted one
  (draw count [2], see Draw-list compaction ([DrawCompaction.md](DrawCompaction.md))); with tessellation off the cull routes nothing
  there.

### The shaders: edge factor, displacement, falloff

* `instanced_indirect_terrain.vs.glsl` with `TERRAIN_TESS` hands on control points (the baked fields still per vertex).
* `terrain_tess.tcs.glsl` computes an edge factor from the edge's two end points only (edge length / distance / "Target edge (px)",
  eased to 1 across the fade band by `1 - t^p`, "Factor falloff exponent"), which keeps the edges crack-free, and culls patches outside
  the frustum.
* `terrain_tess.tes.glsl` displaces along the interpolated normal by `terrainReliefAt` (splat include with
  `TERRAIN_SPLAT_HEIGHT_ONLY`), CENTRED (height 0.5 = the mesh), faded by distance ("Height falloff exponent", its OWN `1 - t^p`) and
  on slopes (`smoothstep(0.35, 0.6, N.y)`). **Keep the height falloff no slower than the factor's**: a factor dropping before the
  height leaves displaced relief on coarse triangles. The height falloff is read by the TES, the ground FS pixel normal, the film VS
  lift and the ocean's film estimate. The domain origin is LOWER_LEFT, so `ccw` follows the GL rules.
* **The TCS skips work the TES would not use:** edge factor 1 where both end points are past the slope gate
  (`TERRAIN_TESS_MIN_NORMAL_Y` 0.35: the TES displaces nothing there; per-edge and symmetric, so still crack-free); a patch whose three
  smooth corner normals all face away from the camera (`TERRAIN_TESS_BACKFACE_MARGIN` -0.3, a margin for the relief's tilt) is culled
  with the frustum cull.
* **No `precise`**: the engine's glslang crashes (access violation in `PropagateNoContraction`) on it.

### Stability: no swimming, no cracks, one level of detail for both eyes

* **No swimming near the camera:** the edge factor comes from the DISTANCE (edge length × projection scale / distance), not from
  projecting the end points: a projected length changes under a pure camera rotation, and every factor change slides the fractional
  vertices onto other heights. Closer than "Freeze distance (m)", the factor and the TES's height mip footprint hold at that distance,
  so nothing moves there.
* **Crack-free vertices:** a vertex on an edge interpolates its two corners in a fixed (lexicographic) order, and a corner is the
  control point itself. The height mip footprint is a function of the position only, not of the patch.
* **The CENTRE view decides every level of detail:** the TCS factor, the TES fade + mip footprint, the ground FS
  `terrainTessPixelNormal` and the film VS lift read `u_views_*[VIEW_CENTER]`, never the eye's `u_viewPos` / `u_mvp` - per-eye
  decisions give the two VR eyes different geometry. Only `gl_Position` projects with the eye.

### Lighting the displaced surface

* **Lighting uses the UNDISPLACED position** (`in_meshPos`, location 3; `TERRAIN_LIT_POS` in the terrain FS under `TERRAIN_TESS`). The
  shadow map and the ray march hold the flat mesh, and the centred relief puts half the surface below it: lit from the displaced
  point, that half self-shadowed in bands. The splat samples the displaced `in_pos`. **Keep it a vec3 interpolant:** one float (the
  displacement) rebuilt in the FS cost the tessellated ground FS 8 registers - the compiler kept the rebuilt point live, while a vec3
  interpolant is re-read at each use. The FILM keeps the one-float form (`in_meshLift`): there it costs no register.
* **RTAO** rebuilds its origins from that displaced depth but traces the flat TLAS, so a relief low would hit its own mesh's underside
  at once. A TERRAIN hit nearer than the relief depth, inside the tess fade, continues once past it (`rtao.cs.glsl`). The instance +
  material buffers (bindings 8, 9) are therefore declared and written in BOTH RTAO variants, not only the alpha-test one.
* **Displaced normals = the PER-PIXEL height gradient** (ground pass): `terrainTessPixelNormal` is the TES's displacement function (the
  same layers, height composite, depth and falloff, at `in_meshPos`) differentiated per pixel by forward differences over the whole
  displacement range.
  * **The step and the mip are the TES's footprint** (the target edge at `max(distance, freeze)`), not the pixel's: at a pixel step,
    mip 0 magnified the height map's texel grid and its BC4 steps into a pixelated contour pattern.
  * The 3 points come from ONE walk of the layer chain (`terrainReliefAt3`). The coverages are computed ONCE, at `in_meshPos`, and
    shared with the splat (`terrainSplatLayers`; `terrainSplat` is its wrapper for everyone else).
  * Tried and dropped: an interpolated TES normal (only roughly matched the geometry, two more height evaluations per vertex), the
    displaced facet normal (flat-shaded the coarse mid-range tessellation), and the relief's facet tilt (facets close up).
  * **The normal maps are faded to half** toward that normal at full displacement (they carry the same relief again), and **the relief
    normal gates the sun** (`reliefSunGate`): N·L <= 0 on it → no ground sun (`g_sunVisMaterial`), whatever the normal map says.
  * `in_normal` stays the SMOOTH normal (`coverN`); it drives the splat's layer coverages and the wet slope drain, so the bumps do not
    scatter rock or snow.
