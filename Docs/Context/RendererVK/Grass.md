# Procedural grass: placement, rings, blades, culling

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

The blades of grass: where they stand, the rings and LODs, tufts, grass types, seed stalks, the blade model and its vertex shader, the geomorph,
the roots on the terrain and the GPU cull.

**Code:** `GrassPipeline` (`Code/RendererVK/Private/Pipeline/GrassPipeline.ixx` / `Code/RendererVK/Private/Pipeline/GrassPipeline.cpp`), `Assets/Shaders/Terrain/grass.inc.glsl`,
`grass_blade.inc.glsl`, `grass_wind.inc.glsl`, `grass.vs.glsl`, `grass_cull.cs.glsl`; `RendererState::grassRingLayout` / `uploadGrassFrame` /
`buildUboGrass`; `RendererVKLayout::GRASS_*`; tweaks "Grass" (`GrassParams`).

**See also:**
* [GrassShading.md](GrassShading.md) - the draw, the fragment shader, shadows, the FAR TIER (the terrain's grass look), the near grass cascade.
* [Vegetation.md](Vegetation.md) - the wind, the canopy map. [GroundClutter.md](GroundClutter.md) - the flowers and pebbles in the grass.
* [Snow.md](Snow.md) - the snow on the grass, and the snow that buries it.

## Overview

Desktop only (no VR). Blades near the camera ("Range (m)", default 300 m, "Range fade (m)" 100; 1024 blades per 1 m base cell,
1.25 m blades 0.025 m wide). Past the range the terrain shading carries the look, with THE FAR TIER
([GrassShading.md](GrassShading.md)) where grass grows.

## Ranked blades in base cells, drawn in ring cells

* THE BLADES belong to the BASE CELLS of a world grid (`grass.inc.glsl`; "Patch size (m)", 1 m - `grassPatchSize`
  takes it to the nearest power of two, 1 .. 16 m: every ring cell must lie in ONE terrain chunk, 256 m). A base
  cell has "Blades per patch" blades (1024; up to `GRASS_MAX_BLADES` = 4096) in RANK order, their places and looks
  hashed from the cell's coordinates: world-fixed.
* THEY ARE DRAWN IN RINGS around the camera (`RendererVKLayout::GRASS_RING_*`, `RendererState::grassRingLayout`,
  `uploadGrassFrame`): up to 7 LEVELS (as many as the range needs), level k a block of 16 x 16 cells of 2^k base
  cells a side, without the part the finer level covers - so the cells grow with the distance (1, 2, 4 .. 64 m; the
  borders at about 8, 16, 32, 64, 128, 256 m) and there are at most 1792 of them (256 + 6 x 192 drawn). A block's
  centre is the camera SNAPPED TO TWO OF ITS CELLS: its edges then lie on the next level's grid, so that level's cells
  are all inside it (not drawn) or all outside - no gap, no overlap. The blocks move in steps; the blades do not, so a
  step shows nothing.
* A ring cell draws the SAME blades as its base cells would: a blade's index in the cell = its rank x the cell's
  base cells + its base cell (`grassBaseCell`, grass_blade.inc.glsl), so the first K blades are the lowest ranks of
  all its base cells - evenly spread, as a base cell's own prefix.

### One LOD per ring, and the blade mesh

* ONE LOD PER RING (8 / 4 / 2 / 1 segments - they NEST, for the geomorph): the "LOD 1/2/3 distance (m)" tweaks
  (8 / 32 / 64 m) at the ring's inner border (half a block of the finer level: 0, 8, 16, 32, 64, 128, 256 m -> LOD 0,
  1, 1, 2, 3, 3, 3), at most one step a ring. So the LOD borders are the ring borders, not the tweaks' circles.
* THE BLADE MESH has ONE SECTION PER LOD, sized for THE WORST CASE of the rings that use it
  (`GrassPipeline::setMesh` / `buildIndices`): the most blades a cell of ring k draws = its base cells x the ranks
  kept at the ring's NEAREST point (the thinning and the range fade there, 3.5 of its cells from the camera), capped
  at 16 MB of indices a section. The cull clamps every draw to it. With the defaults: 1024 / 4096 / 16 384 / ~33 000
  / ~55 000 / ~93 000 / ~139 000 blades a cell by ring, about 1.1 M indices (4.4 MB) in all.
* The sections follow "Blades per patch", "Patch size", the range, the thinning and the LOD distances: a change of one
  of them rebuilds the buffer (GPU idle + re-record). Everything else is UBO-live (`u_grass*`).

### Thinning: one rule for density and distance

* Rank k stands in TUFT k % T, the tufts at the points of an R2 low-discrepancy sequence over the base cell (offset
  per cell), so EVERY PREFIX of the ranks is evenly spread over the tufts (see [Tufts](#tufts-grasstufts)).
* The vertex shader keeps rank k where `(k + 0.5) / N < density x thinning` and shrinks it into the ground over the
  "Cover/Grow band" below that: ONE rule thins by density (climate, slope) AND by distance
  (`(Thinning start / d)^exponent`, faded to none over "Range fade (m)"), so a blade fades by shrinking, never pops.
* Where the COVER fades (the corner densities: climate, slope, water, snow) the blades are also shorter by it ("Size by
  cover"), not only fewer: fewer full-size blades read as sparse long stalks. Their WIDTH goes the other way
  (`grassWidthSize`, "Width by height", 0.5): x (the size by cover)^-that, floored at 0.05 and capped at 4 - short
  grass gets wider blades (1 = the same blade area, 0 = one width). The far tier's extinctions take the same factor
  (the blade area is width x height).
* The kept blades widen by `(1 / kept)^Width compensation` (capped by "Max width scale") and are never narrower than
  "Min pixel width".
* THE PATCHES in the grass are the GRASS TYPES' (below): areas of taller, broader or seeding grass. Tried: a clump
  noise on the density and the height (bare / thin spots, "Patchiness"), also gating the seed stalks; dropped because
  the type patches did the same job and looked better.

## Tufts ("Grass/Tufts")

TUFTS, not an even carpet (grass.vs.glsl): a patch holds `u_grass_tufts` = round(blades / "Blades per tuft" (12)) tufts
at the R2 points (jittered), and the ranks are DEALT to them in turn - blade k is member k / T of tuft k % T - so a
thinning prefix keeps every tuft and takes its OUTER members first (a far tuft is its core).

* Member m stands on a spiral out from the root (the golden angle; ring sqrt((m + 0.5) / members) x "Tuft radius (m)"
  (0.07)), inner members first.
* "Fan out" (0.6, x how far out the member stands): an outer blade faces across its way out and leans out along it; the
  inner ones keep a random facing and lean. A tuft is up to "Tuft size variation" (0.35) smaller.
* A member may stand just outside its patch: the cull's box reaches out by the radius too, its ground is the root's
  along the facet's slope (the root is in the patch), and the cover's bilinear weights clamp to the patch.

## Grass types ("Grass/Types/Type 1..4", `GRASS_TYPES`)

Each TUFT is one type (`grassType`, at its root): two value noises of "Type patch size (m)" (32; stretched toward an
even spread) make four corner weights, one per type (`grassTypeCorners`, grass.inc.glsl), x its "Share": the type's
SCORE (`grassTypeScores`) - one type rules an area, any two can meet.

* **"TYPE BLENDING"** (0 .. 1, default 1) turns the scores into the tuft's type. At 0 the highest score takes every
  tuft: a hard border. Above 0 the border is a ZONE where the tufts of two types stand mixed: each tuft DRAWS its type
  by the scores' shares - the scores to the power 1 / blending (`u_grass_typeBlendPower`, the CPU's; 0 = no blending),
  so the zone widens with the tweak, and at 1 the shares are the scores themselves: a blend all the way between two
  peaks. Where the pattern is at one type's peak (both noises at an end: the other scores are 0) the grass stays that
  one type. The far tier's weights are the same shares (`u_grass_typeFarPower`: the power capped at 6, its stand-in for
  the hard pick).
  * Tried: a random score per type mixed into the pattern's ("Type mixing"), with the hard pick - it dithered the
    borders a little and put other types into the peaks at high values; and a power curve on the noises - it only moved
    the hard borders. Both dropped for the draw.
* **THE DRY PATCHES** (`grassDryness`, "Look/Dry amount") are about 2.7 x that size.
* **What a type changes:** it scales the blade tweaks ("Height", "Width", "Curvature") and tints the root / tip colours
  ("Tint" x "Brightness"). The defaults: fine grass, a broad deep-green arching one, a tall yellowish SEEDING one, a
  short dense one.
* **UBO:** `u_grass_typeShape[4]` (height, width, curvature, share / all shares) and `u_grass_typeTint[4]`
  (linear tint, seed stalk share) - live arrays; `u_grass_typeShares` (the four shares as one vec4, for the scores);
  the far tier's finished colours per type, `u_grass_typeFarBlade[4]` (tip x tint x "Far/Brightness") and
  `u_grass_typeFarStalk[4]` (0.35 seed colour + 0.325 (the type's tip colour + the dry colour)): `grassFarColor` only
  weights them.
* The LAYER sees their share-weighted means (RendererUbo `grassTypeStats`): the layer's height x
  `u_grass_meanHeightScale`, the far tier's extinctions x the mean width, a ray hit's tip colour x
  `u_grass_meanTint`. The cull's bounds take the tallest (`u_grass_maxHeightScale`: x "Seed stalks/Height"
  for a type with stalks).
* THE FAR TIER's COLOUR follows the SAME patches (`grassFarColor`, see "The types' colour" in
  [GrassShading.md](GrassShading.md)): a type's area keeps its tint and its seed heads' colour where its blades thin
  out and past them.

## Seed stalks ("Grass/Seed stalks")

A type's "Seed stalks" share of its blades, so they stand in that type's patches: "Height" (1.1) x taller, "Width"
(0.35) x the blade width, a third of the lean; `grassBladeWidth`: the stalk keeps most of its width to its SEED HEAD -
the top "Seed head length" (0.3), swelling to "Seed head width" (5) x the stalk and coming to a point. The width is not
linear in t there, so the geomorph morphs the width to its neighbours' mean on its own (a blade's is its own value).
The FS: the stalk half straw, the seed head in "Seed colour".

* **PAST THE LODs THAT HOLD THE HEAD** (`grassStalkCoarse`, grass.inc.glsl): from "LOD 2 distance" a blade is 2 segments
  or one triangle, so no row is left for the head's swell - the stalk was a thin sliver with its seed-coloured top at
  the tip, under a pixel wide, and the seeding patches lost their colour at mid distance (the blades hide the far tier
  there at a low view). Over the last "LOD morph band" before that distance (as the head's rows morph away) the stalk
  becomes a SPEAR that carries the head's area: `GRASS_STALK_COARSE_WIDTH` (0.7) of a blade's width and twice the
  pixel floor (`grassBuildBlade`), seed-coloured over its top `GRASS_STALK_COARSE_HEAD` (0.65; grass.fs.glsl - a
  triangle's top 65 % of the length is 42 % of its area, the head's share of a stalk).
* **FROM LOD 2 TO LOD 3 THE STALKS' COLOUR GOES ON ALL THE TYPE'S BLADES:** a LOD 3 stalk is one triangle a pixel or two
  wide that tapers to nothing where its head is, so even the spear does not show. `grassBuildBlade` gives every
  blade that is not a stalk the stalks' cover of the view (`grassStalkCover`: the type's `u_grass_typeSeedFar` x
  "Seed stalks/Far blade colour" (0.65) x the tangent of the view's angle off the facet normal) x the normal's
  LOD 2 -> 3 blend, as a unorm8 in the look bits (<< 8).
  * In the FS that share of the blade (less at the root) SHOWS AS STALKS: it takes their colour (half "Seed colour",
    half "Dry colour" - none of the type's green, which the blade's root and the other blades bring), and it loses the
    root occlusion, because the stalks stand above the blades - as bright as the seed heads near the camera.
  * The far tier uses `grassStalkCover` too (its colour: `u_grass_typeFarStalk`, with the type's green in it - its
    layer is closed).

## The blade's detail: the midrib

grass.fs.glsl; the flat look bits: type | stalk << 2. "Midrib" (0.2): a line along the blade's middle (`out_blade.y` =
across, -1 .. 1), brighter (or darker if negative), fading up the blade and where the blade is a few pixels wide (fwidth
of the across coordinate).

## The blade model (`grass_blade.inc.glsl`)

Three steps:
1. `grassTuft`: the root, the type, the size, the ground at the root - height + facet normal -, the distance, the relief
   sink.
2. `grassBuildBlade` (into `g_blade`): the place in the spiral, the density test, the curve - a quadratic Bezier from the
   root, control point above the root at the tip's height, tip pushed by a random lean + THE wind at the tuft's root with
   the blade's own sway phase, `grassWindPushAt` (see "The wind" in [Vegetation.md](Vegetation.md)) - its width, its
   normals' terms, its look.
3. `grassVertex`: a row and side of it, the geomorph, the normal.

A blade's ground is its tuft's, followed along the facet's slope; the distance-driven terms (thinning, LODs, wind fade,
pixel floor) take the TUFT's distance, the cover the blade's own place. The wind code is `grass_wind.inc.glsl`
(`grassBezier` / `grassWind` / `grassWindPushAt` / `grassWindRipple` + `grassWindPushWith` / `grassTip` /
`grassTipOffset`), shared with the clutter flowers. The random values come two per hash (`grassUnit2`: the 16-bit
halves). No integer division (a GPU emulates it): blade / T is a float division (exact: the values are below 2^16).

### The order in `grassBuildBlade` keeps the vertex shader's registers down

56 registers (53 before the blades' snow, the same allocation granule), the near casters 44; with the wind and the dry
patch sampled per tuft and every flat value packed at the end it took 64.

* A blade that is not drawn returns before any of the work below.
* Each part of the flat output (`out_flat`, declared by the includer before the file) is WRITTEN when it is
  known - an output costs no register, a value held to the end does.
* The wind comes LAST, when little but the finished blade is held: both frames' pushes first, then both tips (a
  push held across the other frame's sample is 2 values, a tip 3). `grassWindPushAt` takes the wind VECTOR
  (`vegetationWindVector`): no direction + speed pair, no length, no divide.
* WHAT HOLDS THE REST: last frame's push is the peak - about 8 registers; `grassVertex` is not (stubbed: no
  change). Tried: the waves' phases formed once for both frames (2 more), a polynomial sine (6 more).
* LAST FRAME'S PUSH TAKES THIS FRAME'S RIPPLE TAP (`grassWindRipple` once, `grassWindPushWith` twice): one
  texture tap less per vertex. The motion vectors leave out the ripple's travel in one frame - far below a pixel
  but right at the camera. The register count did not follow (55).
* The count moves by 2 with unrelated statement changes (the compiler's allocation): a change that gains 2 or
  less is not a result.

### The vertex math is scalar (`GrassBlade`)

The blade holds its root and the tip's OFFSET from it (`grassTipOffset`), no control point - the point at t is
`root + (t^2 tip.x, (2t - t^2) tip.y, t^2 tip.z)`, and last frame's point is that + the same weights x `tipPrevDelta`
(the root and the width do not move), so no second curve. Every normal (without the edge tilt) lies in the plane of
n0 = `cross(up, side)` and up - `cross(a, side) = a.y n0 - dot(a.xz, n0.xz) up` - so the normals are `vec2`s in that
plane from two scalars, the tip's rise and `turn` (the tip offset across the blade's face): no cross product, no 3D
normalize per vertex.

### The interface (grass.vs.glsl -> grass.fs.glsl)

SMALL: 6 interpolated components - t, across (-1 .. 1), the NORMAL'S Y; last frame's offset - and ONE flat `uvec4`,
written part by part in `grassBuildBlade`:
* half2(albedo factor, dryness);
* the ground blend (float bits);
* the facet normal's x / z as snorm16 (its y rebuilt);
* the look bits | the WIDTH AXIS << 16: its x in 15 bits and its z's sign - the axis is unit, so the FS rebuilds |z|
  with one square root. An angle there cost an atan per blade and a sin + cos per fragment.

What it leaves out:
* No POSITION: the FS rebuilds it from its depth (`viewRelFromDepth` at the unjittered pixel: camera-relative).
* The NORMAL is one value: without its edge tilt it lies across the width axis (side) - `cross(tangent, side)`, the
  root's `cross(up, side)` and the tip's chord normal all do - on the upright stem's side (its dot with
  `cross(up, side)` is the tangent's rise, never negative), so the flat axis + the interpolated y rebuild it, and the
  FS adds the tilt as `side x across x Roundness x (1 - t)` (the near blades' curve normal kept the full tilt to the
  tip; the shortcut fades it).

### The vertex shader (`grass.vs.glsl`), and the mesh shader that was dropped

No vertex buffer - the index buffer holds vertex IDS (`blade << GRASS_BLADE_VERTEX_SHIFT | vertex`), the record arrives
as instance-rate attributes, and every vertex runs the three steps (17 times for a LOD 0 blade).

* WHERE THE TIME GOES (1440p, a field to the horizon, of ~0.65 ms for the blades): the fragments ~0.3 ms, the vertex
  work ~0.2 ms, the triangle setup + raster ~0.15 ms.
* Tried: a MESH SHADER path (`VK_EXT_mesh_shader`, one workgroup of 32 threads per 7 - 32 blades, each thread
  building its blade alone, the tuft and the blade once per blade), then with the sun's shadow map value and the
  ambient light taken once per blade in it; dropped because the vertex shader was 1 - 2 % faster in the frame time
  in every form. A blade is a few vertices and its fragments are few past the near blades, so the work per blade
  (hidden blades included) and the workgroup's own cost ate what the mesh stage saved. An earlier form with shared
  memory between the threads cost ~3 ms.

## Value noise (`grassValueNoise`)

Used by the type patches, the dry spots, the wind ripple, the far tier's ripple, the clutter's placement and textures. It
is ONE bilinear tap: the lattice is the terrain noise texture's A channel ([TerrainMaterial.md](TerrainMaterial.md)),
sampled at the smoothstepped fraction, so the hardware's blend is the noise's own. The cell wraps in the shader
(`TERRAIN_NOISE_SIZE`), so the sampler never sees large UVs.

Every includer of `grass.inc.glsl` needs the texture (`GRASS_NOISE_SAMPLER`, default `u_textures[u_terrain_noiseTex]`):
the main set's bindless array is visible to the VERTEX stage for the grass and flower VS, and the grass cull and both
near-shadow caster sets (grass, flowers) bind the texture alone (the cull at 9, the casters at 24).

## Geomorph between the rings

A ring whose next ring is one LOD coarser (the record's morph flag): the rows the coarser LOD drops (the odd rows)
move - positions, last frame's positions and normals - onto the midpoint of their neighbours, toward the ring's OUTER
border.

* That border is its level's block edge, a square around the camera that moves in steps and is never nearer than
  (`GRASS_RING_HALF` - 1) = 7 of its cells (a Chebyshev distance): the morph runs over the last "LOD morph band"
  (fraction, 0.3) of that distance, by the tuft's own Chebyshev distance from the camera, and is complete there - a
  blade that changes ring has the coarser shape already.
* On the quadratic Bezier that midpoint is exactly the point + `h^2 (tip.x, -tip.y, tip.z)` (the curve's second
  derivative is constant; tip = the tip's offset) - `morph x h^2` added to the sideways weight and taken from the upward
  one (the width is linear in t).
* THE NORMAL morphs to the mean of its neighbours' Y VALUES (`grassBladeNormalY` at t - h and t + h): the interface
  carries the normal's y, so that mean is exactly what the coarser LOD's fragments interpolate there. ONE call site in a
  loop (1 pass, 3 while the vertex morphs): three inlined copies of the normal were 1.3 KB more of shader.
  * Tried: the mean of the neighbours' normal VECTORS, normalized - up to 5 % larger in y on a bent blade (the mean is
    shorter than 1 by the cosine of half their angle), so the highlights of a ring changed where the ring border passed,
    in jumps with every step of the ring block.

## Two shading normals

NEAR, the curve's own normal + the full edge tilt; it eases (per blade) between "LOD 2 distance" and "LOD 3 distance"
into a normal LINEAR in t (root normal -> the upper-half chord's normal, edge tilt x (1 - t)), which every LOD
interpolates the same. The curve normal spread over the single-triangle LOD made a brightness step at its switch.

The CURVE normal (`grassBladeCurveNormal`, only while the blend is below 1) is `cross(tangent, side)`, and the tangent at
the TIP is the horizontal lean + wind offset: an upright blade, or one bending along its width, makes it ~0 (noise or
NaN). Where `|across| / |tangent|` is small (0.05-0.25) it blends to the root's normal `cross(up, side)` ((1, 0) in
the normals' plane).

## The turn to the view ("Grass/Look/Turn to view", 0.85; "Turn band", 0.01)

A blade seen edge-on is a line, so its width axis turns toward the view, per blade at the root (the camera's horizontal
direction to it). Its share across the view `|a|` becomes `mix(|a|, 1, turn x smoothstep(0, band, |a|))`; the depth part
keeps its sign and the axis stays unit, so the blade keeps its width and the normals turn with it.

* The band is there because the turn MUST pass through zero width where `a` changes sign (a continuous map of the blade's
  axis angle hits every angle): the band only makes that region narrow.
* The near grass cascade's casters turn the same (the same camera).
* The motion vectors do not see the turn from camera motion (the previous position uses this frame's axis).

## Motion vectors and the wind fade

The same blade at LAST frame's time (`u_grass_prevTime`). The wind (not the lean) eases out between "Wind/Fade start (m)"
and "Fade end (m)" (100 / 200 m): far blades moving read as grain.

## Roots on the terrain mesh, the ground table (`setGrassGround`)

The blades read the chunk's own vertices from the vertex mega-buffer (binding 14) and interpolate the cell's two triangles
exactly as `TerrainGenerator.cpp` splits them (`grassGroundHeight`) - the baked height map (4 m texels) is far too coarse.

* Procedural's `TerrainStreamer::update` hands the BASE chunks within `groundRange()` + 16 m (the grass's AND the ground
  clutter's range) to `Renderer::setGrassGround` EVERY frame (coord, the chunk's first vertex in the finest drawn quadtree
  node over it, its cells per side, and the node meshes' row stride - UBO `present_groundStride`: a base chunk inside a
  bigger node is a sub-grid of it); the list lives ONE frame (a frame without it draws no grass: a disabled terrain or
  freed nodes are never read).
* `present` writes it into the slot's host-visible GROUND TABLE (`GrassFrameGpu`: the patch grid + a
  `GRASS_TABLE_DIM`^2 (16^2) chunk table around the camera, the finest resident per cell; `uploadGrassFrame`) - also with
  the grass off while the clutter is on (no patch grid then): the clutter cull reads the same table
  (`m_groundTableValid`).
* The tessellated relief (`terrain_tess.tes.glsl`) is not sampled: the root sinks by "Root sink (m)" + half the relief
  depth (the same fade and slope gate) and the blade grows by as much, so no blade floats over a displaced hollow.

## The cull (`grass_cull.cs.glsl`)

A cached compute secondary "Grass cull" before the shadow cull: one thread per CELL SLOT (`GRASS_MAX_PATCHES` = 1792 =
7 levels x 256 cells; the range is capped at what the levels reach - `grassGridRange`: 448 x the base cell), the test
against the finer level's block, range and frustum tests, the 4 corner heights and DENSITIES.

### Density: the terrain textures' own logic

* `terrainLayers` (terrain_splat.inc.glsl, included with `TERRAIN_SPLAT_HEIGHT_ONLY`), fed as the terrain VS feeds it
  (the baked fields, the temperature at the height, the SMOOTH mesh normal from the chunk's vertex normals:
  `grassGroundSmoothNormal`).
* Density = what the beach, rock and snow layers leave of the GROUND x the grass amount of its climate pick's textures
  (`u_terrain_splatGrass` per slot, `TerrainSplatMaterial::grass`, set per ground source in Procedural's
  `TERRAIN_TEX_SOURCES`; 0 for non-ground sources) x (1 - "Cover/Canopy thinning" x the FOREST FLOOR MAP's canopy (the
  ground clutter's: the clutter frame at binding 8; no map = no thinning): a closed canopy holds little grass. The
  ground's shading under the blades (`grassGroundCanopy`) does not see the thinning.
* No grass until the terrain texture set is registered (the startup bake). The splat's relief height blend is not applied
  (linear coverages).
* Corners are shared by a level's cells, so the bilinear density is continuous across them. THE DENSITY'S DETAIL IS THE
  CELL'S: a far cell (16 - 32 m) blends its 4 corners over its whole size, so a grass edge at a rock or a shore is soft
  there, and a blade's cover can change a little where its region changes ring (it grows or shrinks, by the grow band).

### Roads and buildings: the ground covers

No blade stands on a GROUND COVER (a road or a building: `Renderer::setGroundCovers`, baked into the forest floor map's occupied
channel at 255 - Procedural [Clutter.md](../Procedural/Clutter.md)). A trunk's or a rock's 128 does not count: at 1 m texels it
would cut square bare patches beside every tree.
* The cull (`grassCellCover`) samples the floor texel under the centre of each of the cell's 8 x 8 SUB-CELLS (`clutterFloorCovered`,
  point-sampled) into a 64-bit mask in the record (`GrassPatchGpu::cover`); a cell under covers alone draws nothing.
* The blade (`grassBuildBlade`) drops itself when the sub-cell under it is set - a bit test on an instance attribute (location 3),
  so the vertex shader reads no map. The near casters do the same.
* Up to 8 m cells (the four nearest levels, about 64 m out, at 1 m base cells) a sub-cell is no bigger than a texel: a road's
  edge is exact. Farther out a sub-cell takes the texel at its centre (2, 4, 8 m sub-cells).
* The map covers 384 m around the camera: no mask past it. No floor map (no TreeWorld, or the clutter off): no mask.

### Slots, records and draws

* THE SLOTS: a slot = level x 256 + the cell's place in the block's NEAR-FIRST order (`gf_cellOrder`: the cells by
  their distance from the block's centre, built once in `GrassPipeline::initialize`).
* EVERY slot writes its record (`GrassPatchGpu`, 48 B: the ground cover mask (above), + the ring's LOD, the level and the morph flag in `resLod`; the
  corners' ground white `snow`, the main pass's location 2 only - the blades' snow, "The snow on the grass" in
  [Snow.md](Snow.md)) and its two draws (`VkDrawIndexedIndirectCommand` as words; `firstInstance` = the slot - needs
  `drawIndirectFirstInstance`, enabled in Device.cpp), EMPTY where the cell is culled.
* No atomics, no counts (`GrassPipeline::record` fills the draw counts with the slots), and the lists are NEAR TO FAR in
  every view direction: the depth test rejects hidden blades before they are shaded.
* THE FRAME TABLE (`GrassFrameGpu`, std430; host-visible, written in present): the ground chunks (the clutter's cull
  reads them too), then per level the block (its min corner, its cell size), the mesh (the LOD, its section's first
  index, the ring's worst case, the morph flag) and the casters' section, and the cell order.
* Tried: the same blades in a uniform grid of 1 m patches (65 025 cells, ~12 500 draws in view, the list in the
  cull threads' finish order); dropped for the rings: fewer and larger draws, a cheaper cull, no range cap at 127 m,
  and the draw order for free.
