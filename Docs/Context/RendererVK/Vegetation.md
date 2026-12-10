# Vegetation: grass, clutter, wind, far trees

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

## Procedural grass (`GrassPipeline`, "Grass" tweaks, `GrassParams`)

Desktop only (no VR). Blades near the camera ("Range (m)", default 300 m, "Range fade (m)" 100; 1024 blades per 1 m base cell,
1.25 m blades 0.025 m wide). Past the range the terrain shading carries the look, with THE FAR TIER (below) where grass grows.

* **RANKED blades in BASE CELLS, drawn in RING CELLS:**
  * THE BLADES belong to the BASE CELLS of a world grid (`grass.inc.glsl`; "Patch size (m)", 1 m - `grassPatchSize`
    takes it to the nearest power of two, 1 .. 16 m: every ring cell must lie in ONE terrain chunk, 256 m). A base
    cell has "Blades per patch" blades (1024; up to `GRASS_MAX_BLADES` = 4096) in RANK order, their places and looks
    hashed from the cell's coordinates: world-fixed.
  * THEY ARE DRAWN IN RINGS around the camera (`RendererVKLayout::GRASS_RING_*`, `RendererState::grassRingLayout`,
    `uploadGrassFrame`): up to 7 LEVELS (as many as the range needs), level k a block of 16 x 16 cells of 2^k base
    cells a side, without the part the finer level covers - so the cells grow with the distance (1, 2, 4 .. 64 m; the
    borders at about 8, 16, 32, 64, 128, 256 m) and there are at most 1792 of them (256 + 6 x 192 drawn). A block's centre is the camera SNAPPED TO TWO
    OF ITS CELLS: its edges then lie on the next level's grid, so that level's cells are all inside it (not drawn) or
    all outside - no gap, no overlap. The blocks move in steps; the blades do not, so a step shows nothing.
  * A ring cell draws the SAME blades as its base cells would: a blade's index in the cell = its rank x the cell's
    base cells + its base cell (`grassBaseCell`, grass_blade.inc.glsl), so the first K blades are the lowest ranks of
    all its base cells - evenly spread, as a base cell's own prefix.
  * ONE LOD PER RING (8 / 4 / 2 / 1 segments - they NEST, for the geomorph): the "LOD 1/2/3 distance (m)" tweaks
    (8 / 32 / 64 m) at the ring's inner border (half a block of the finer level: 0, 8, 16, 32, 64, 128, 256 m -> LOD 0,
    1, 1, 2, 3, 3, 3), at most one step a ring. So the LOD borders are the ring borders, not the tweaks' circles.
  * THE BLADE MESH has ONE SECTION PER LOD, sized for THE WORST CASE of the rings that use it
    (`GrassPipeline::setMesh` / `buildIndices`): the most blades a cell of ring k draws = its base cells x the ranks
    kept at the ring's NEAREST point (the thinning and the range fade there, 3.5 of its cells from the camera), capped
    at 16 MB of indices a section. The cull clamps every draw to it. With the defaults: 1024 / 4096 / 16 384 / ~33 000
    / ~55 000 / ~93 000 / ~139 000 blades a cell by ring, about 1.1 M indices (4.4 MB) in all. The sections follow "Blades per patch",
    "Patch size", the range, the thinning and the LOD distances: a change of one of them rebuilds the buffer (GPU idle
    + re-record).
  * Rank k stands in TUFT k % T, the tufts at the points of an R2 low-discrepancy sequence over the base cell (offset
    per cell), so EVERY PREFIX of the ranks is evenly spread over the tufts (see TUFTS below). The vertex shader keeps rank k where
  `(k + 0.5) / N < density x thinning` and shrinks it into the ground over the "Cover/Grow band" below that: ONE rule
  thins by density (climate, slope) AND by distance (`(Thinning start / d)^exponent`, faded to none over
  "Range fade (m)"), so a blade fades by shrinking, never pops. Where the COVER fades (the corner densities: climate,
  slope, water, snow) the blades are also shorter by it ("Size by cover"), not only fewer: fewer
  full-size blades read as sparse long stalks. Their WIDTH goes the other way (`grassWidthSize`, "Width by height",
  0.5): x (the size by cover)^-that, floored at 0.05 and capped at 4 - short grass gets
  wider blades (1 = the same blade area, 0 = one width). The far tier's extinctions take the same factor (the
  blade area is width x height). THE PATCHES in the grass are the GRASS TYPES' (below): areas of taller, broader or
  seeding grass. Tried: a clump noise on the density and the height (bare / thin spots, "Patchiness"), also gating the
  seed stalks; dropped because the type patches did the same job and looked better. The kept blades widen by `(1 / kept)^Width compensation` (capped by "Max width scale") and are never
  narrower than "Min pixel width".
* **TUFTS, not an even carpet** ("Grass/Tufts"; grass.vs.glsl): a patch holds `u_grass_tufts` = round(blades / "Blades
  per tuft" (12)) tufts at the R2 points (jittered), and the ranks are DEALT to them in turn - blade k is member k / T of
  tuft k % T - so a thinning prefix keeps every tuft and takes its OUTER members first (a far tuft is its core). Member m
  stands on a spiral out from the root (the golden angle; ring sqrt((m + 0.5) / members) x "Tuft radius (m)" (0.07)),
  inner members first. "Fan out" (0.6, x how far out the member stands): an outer blade faces across its way out and
  leans out along it; the inner ones keep a random facing and lean. A tuft is up to "Tuft size variation" (0.35)
  smaller. A member may stand just outside its patch: the cull's box reaches out by the radius too, its ground is the
  root's along the facet's slope (the root is in the patch), and the cover's bilinear weights clamp to the patch.
* **GRASS TYPES** ("Grass/Types/Type 1..4", `GRASS_TYPES`): each TUFT is one type (`grassType`, at its root): two value
  noises of "Type patch size (m)" (32; stretched toward an even spread) make four corner weights, one per type
  (`grassTypeCorners`, grass.inc.glsl), x its "Share": the type's SCORE (`grassTypeScores`) - one type rules an area,
  any two can meet. "TYPE BLENDING" (0 .. 1, default 1) turns the scores into the tuft's type. At 0 the highest score
  takes every tuft: a hard border. Above 0 the border is a ZONE where the tufts of two types stand mixed: each tuft
  DRAWS its type by the scores' shares - the scores to the power 1 / blending (`u_grass_typeBlendPower`, the CPU's; 0 = no blending), so the zone
  widens with the tweak, and at 1 the shares are the scores themselves: a blend all the way between two peaks. Where
  the pattern is at one type's peak (both noises at an end: the other scores are 0) the grass stays that one type.
  The far tier's weights are the same shares (`u_grass_typeFarPower`: the power capped at 6, its stand-in for the hard
  pick). Tried: a random
  score per type mixed into the pattern's ("Type mixing"), with the hard pick - it dithered the borders a little and
  put other types into the peaks at high values; and a power curve on the noises - it only moved the hard borders.
  Both dropped for the draw. THE DRY PATCHES (`grassDryness`, "Look/Dry amount") are about
  2.7 x that size. A type scales the blade tweaks ("Height", "Width", "Curvature") and tints the root / tip colours ("Tint" x
  "Brightness"). UBO: `u_grass_typeShape[4]` (height, width, curvature, share / all shares) and `u_grass_typeTint[4]`
  (linear tint, seed stalk share) - live arrays; `u_grass_typeShares` (the four shares as one vec4, for the scores);
  the far tier's finished colours per type, `u_grass_typeFarBlade[4]` (tip x tint x "Far/Brightness") and
  `u_grass_typeFarStalk[4]` (0.35 seed colour + 0.325 (the type's tip colour + the dry colour)): `grassFarColor` only
  weights them. The defaults: fine grass, a broad deep-green arching one, a tall
  yellowish SEEDING one, a short dense one.
  * The LAYER sees their share-weighted means (RendererUbo `grassTypeStats`): the layer's height x
    `u_grass_meanHeightScale`, the far tier's extinctions x the mean width, a ray hit's tip colour x
    `u_grass_meanTint`. The cull's bounds take the tallest (`u_grass_maxHeightScale`: x "Seed stalks/Height"
    for a type with stalks).
  * THE FAR TIER's COLOUR follows the SAME patches (`grassFarColor`, see The far tier): a type's area keeps its tint
    and its seed heads' colour where its blades thin out and past them.
* **SEED STALKS** ("Grass/Seed stalks"; a type's "Seed stalks" share of its blades, so they stand in that type's
  patches): "Height" (1.1) x taller, "Width"
  (0.35) x the blade width, a third of the lean; `grassBladeWidth`: the stalk keeps most of its width to its SEED HEAD -
  the top "Seed head length" (0.3), swelling to "Seed head width" (5) x the stalk and coming to a point. The width is not
  linear in t there, so the geomorph morphs the width to its neighbours' mean on its own (a blade's is its own value).
  The FS: the stalk half straw, the seed head in "Seed colour".
  * PAST THE LODs THAT HOLD THE HEAD (`grassStalkCoarse`, grass.inc.glsl): from "LOD 2 distance" a blade is 2 segments
    or one triangle, so no row is left for the head's swell - the stalk was a thin sliver with its seed-coloured top at
    the tip, under a pixel wide, and the seeding patches lost their colour at mid distance (the blades hide the far tier
    there at a low view). Over the last "LOD morph band" before that distance (as the head's rows morph away) the stalk
    becomes a SPEAR that carries the head's area: `GRASS_STALK_COARSE_WIDTH` (0.7) of a blade's width and twice the
    pixel floor (`grassBuildBlade`), seed-coloured over its top `GRASS_STALK_COARSE_HEAD` (0.65; grass.fs.glsl - a
    triangle's top 65 % of the length is 42 % of its area, the head's share of a stalk).
  * FROM LOD 2 TO LOD 3 THE STALKS' COLOUR GOES ON ALL THE TYPE'S BLADES: a LOD 3 stalk is one triangle a pixel or two
    wide that tapers to nothing where its head is, so even the spear does not show. `grassBuildBlade` gives every
    blade that is not a stalk the stalks' cover of the view (`grassStalkCover`: the type's `u_grass_typeSeedFar` x
    "Seed stalks/Far blade colour" (0.65) x the tangent of the view's angle off the facet normal) x the normal's LOD 2 -> 3 blend, as a unorm8
    in the look bits (<< 8). In the FS that share of the blade (less at the root) SHOWS AS STALKS: it takes their
    colour (half "Seed colour", half "Dry colour" - none of the type's green, which the blade's root and the other
    blades bring), and it loses the root occlusion, because the stalks stand above the blades -
    as bright as the seed heads near the camera. The far tier uses `grassStalkCover` too (its colour:
    `u_grass_typeFarStalk`, with the type's green in it - its layer is closed).
* **THE BLADE's DETAIL** (grass.fs.glsl; the flat look bits: type | stalk << 2): "Midrib" (0.2): a line along the
  blade's middle (`out_blade.y` = across, -1 .. 1), brighter (or darker if negative), fading up the blade and where the
  blade is a few pixels wide (fwidth of the across coordinate).
* **THE BLADE MODEL** (`grass_blade.inc.glsl`), in three steps: `grassTuft` (the root, the type, the size, the ground at
  the root - height + facet normal -, the distance, the relief sink), `grassBuildBlade` (into `g_blade`: the place in
  the spiral, the density test, the curve - a quadratic Bezier from the root, control point above the root at the
  tip's height, tip pushed by a random lean + THE wind at the tuft's root with the blade's own sway phase,
  `grassWindPushAt`; see "The wind" - its width, its normals' terms, its look), `grassVertex` (a row and side of it,
  the geomorph, the normal). A blade's ground is its tuft's, followed along the facet's slope; the distance-driven
  terms (thinning, LODs, wind fade, pixel floor) take the TUFT's distance, the cover the blade's own place. The wind
  code is `grass_wind.inc.glsl` (`grassBezier` / `grassWind` / `grassWindPushAt` / `grassWindRipple` + `grassWindPushWith` / `grassTip` / `grassTipOffset`),
  shared with the clutter flowers. The random values come two per hash (`grassUnit2`: the 16-bit halves).
  * **THE ORDER IN `grassBuildBlade` KEEPS THE VERTEX SHADER'S REGISTERS DOWN** (56 - 53 before the blades' snow, the
    same allocation granule -, the near casters 44; with the
    wind and the dry patch sampled per tuft and every flat value packed at the end it took 64):
    * a blade that is not drawn returns before any of the work below;
    * each part of the flat output (`out_flat`, declared by the includer before the file) is WRITTEN when it is
      known - an output costs no register, a value held to the end does;
    * the wind comes LAST, when little but the finished blade is held: both frames' pushes first, then both tips (a
      push held across the other frame's sample is 2 values, a tip 3). `grassWindPushAt` takes the wind VECTOR
      (`vegetationWindVector`): no direction + speed pair, no length, no divide.
    * WHAT HOLDS THE REST: last frame's push is the peak - about 8 registers; `grassVertex` is not (stubbed: no
      change). Tried: the waves' phases formed once for both frames (2 more), a polynomial sine (6 more).
    * LAST FRAME'S PUSH TAKES THIS FRAME'S RIPPLE TAP (`grassWindRipple` once, `grassWindPushWith` twice): one
      texture tap less per vertex. The motion vectors leave out the ripple's travel in one frame - far below a pixel
      but right at the camera. The register count did not follow (55).
    * The count moves by 2 with unrelated statement changes (the compiler's allocation): a change that gains 2 or
      less is not a result.
  * **THE VERTEX MATH IS SCALAR** (`GrassBlade`): the blade holds its root and the tip's OFFSET from it
    (`grassTipOffset`), no control point - the point at t is `root + (t^2 tip.x, (2t - t^2) tip.y, t^2 tip.z)`, and
    last frame's point is that + the same weights x `tipPrevDelta` (the root and the width do not move), so no second
    curve. Every normal (without the edge tilt) lies in the plane of n0 = `cross(up, side)` and up -
    `cross(a, side) = a.y n0 - dot(a.xz, n0.xz) up` - so the normals are `vec2`s in that plane from two scalars, the
    tip's rise and `turn` (the tip offset across the blade's face): no cross product, no 3D normalize per vertex.
  * No integer division (a GPU emulates it): blade / T is a float division (exact: the values are below 2^16).
* **THE INTERFACE** (grass.vs.glsl -> grass.fs.glsl) is SMALL: 6 interpolated components - t, across (-1 .. 1), the
  NORMAL'S Y; last frame's offset - and ONE flat `uvec4` (written part by part in `grassBuildBlade`: half2(albedo factor, dryness),
  the ground blend (float bits), the facet normal's x / z as snorm16 (its y rebuilt), the look bits | the WIDTH
  AXIS << 16: its x in 15 bits and its z's sign - the axis is unit, so the FS rebuilds |z| with one square root. An
  angle there cost an atan per blade and a sin + cos per fragment).
  * No POSITION: the FS rebuilds it from its depth (`viewRelFromDepth` at the unjittered pixel: camera-relative).
  * The NORMAL is one value: without its edge tilt it lies across the width axis (side) - `cross(tangent, side)`, the
    root's `cross(up, side)` and the tip's chord normal all do - on the upright stem's side (its dot with
    `cross(up, side)` is the tangent's rise, never negative), so the flat axis + the interpolated y rebuild it, and the
    FS adds the tilt as `side x across x Roundness x (1 - t)` (the near blades' curve normal kept the full tilt to the
    tip; the shortcut fades it).
* **THE VERTEX SHADER** (`grass.vs.glsl`): no vertex buffer - the index buffer holds vertex IDS
  (`blade << GRASS_BLADE_VERTEX_SHIFT | vertex`), the record arrives as instance-rate attributes, and every vertex runs
  the three steps (17 times for a LOD 0 blade).
  * WHERE THE TIME GOES (1440p, a field to the horizon, of ~0.65 ms for the blades): the fragments ~0.3 ms, the vertex
    work ~0.2 ms, the triangle setup + raster ~0.15 ms.
  * Tried: a MESH SHADER path (`VK_EXT_mesh_shader`, one workgroup of 32 threads per 7 - 32 blades, each thread
    building its blade alone, the tuft and the blade once per blade), then with the sun's shadow map value and the
    ambient light taken once per blade in it; dropped because the vertex shader was 1 - 2 % faster in the frame time
    in every form. A blade is a few vertices and its fragments are few past the near blades, so the work per blade
    (hidden blades included) and the workgroup's own cost ate what the mesh stage saved. An earlier form with shared
    memory between the threads cost ~3 ms.
* **VALUE NOISE** (`grassValueNoise`: the type patches, the dry spots, the wind ripple, the
  far tier's ripple, the clutter's placement and textures) is ONE bilinear tap: the lattice is the terrain noise
  texture's A channel ([Terrain](Terrain.md)), sampled at the smoothstepped fraction, so the hardware's blend is the
  noise's own. The cell wraps in the shader (`TERRAIN_NOISE_SIZE`), so the sampler never sees large UVs. Every includer
  of `grass.inc.glsl` needs the texture (`GRASS_NOISE_SAMPLER`, default `u_textures[u_terrain_noiseTex]`): the main
  set's bindless array is visible to the VERTEX stage for the grass and flower VS, and the grass cull and both
  near-shadow caster sets (grass, flowers) bind the texture alone (the cull at 9, the casters at 24).
* **GEOMORPH** (a ring whose next ring is one LOD coarser: the record's morph flag): the rows the coarser LOD drops
  (the odd rows) move - positions, last frame's positions and normals - onto the midpoint of their neighbours, toward
  the ring's OUTER border. That border is its level's block edge, a square around the camera that moves in steps and
  is never nearer than (`GRASS_RING_HALF` - 1) = 7 of its cells (a Chebyshev distance): the morph runs over the last
  "LOD morph band" (fraction, 0.3) of that distance, by the tuft's own Chebyshev distance from the camera, and is
  complete there - a blade that changes ring has the coarser shape already. On the quadratic Bezier that midpoint is exactly the point + `h^2 (tip.x, -tip.y, tip.z)` (the curve's
  second derivative is constant; tip = the tip's offset) - `morph x h^2` added to the sideways weight and taken from
  the upward one (the width is linear in t). THE NORMAL morphs to the mean of its neighbours' Y VALUES
  (`grassBladeNormalY` at t - h and t + h): the interface carries the normal's y, so that mean is exactly what the
  coarser LOD's fragments interpolate there. ONE call site in a loop (1 pass, 3 while the vertex morphs): three
  inlined copies of the normal were 1.3 KB more of shader. Tried: the mean of the neighbours' normal VECTORS, normalized - up to 5 %
  larger in y on a bent blade (the mean is shorter than 1 by the cosine of half their angle), so the highlights of a
  ring changed where the ring border passed, in jumps with every step of the ring block.
* **Two shading normals:** NEAR, the curve's own normal + the full edge tilt; it eases (per blade) between "LOD 2
  distance" and "LOD 3 distance" into a normal LINEAR in t (root normal -> the upper-half chord's normal, edge tilt x
  (1 - t)), which every LOD interpolates the same. The curve normal spread over the single-triangle LOD made a
  brightness step at its switch. The CURVE normal (`grassBladeCurveNormal`, only while the blend is below 1) is `cross(tangent, side)`, and the tangent at
  the TIP is the horizontal lean + wind offset: an upright blade, or one bending along its width, makes it ~0 (noise or
  NaN). Where `|across| / |tangent|` is small (0.05-0.25) it blends to the root's normal `cross(up, side)` ((1, 0) in
  the normals' plane).
* **THE TURN TO THE VIEW** ("Grass/Look/Turn to view", 0.85; "Turn band", 0.01): a blade seen edge-on is a line, so
  its width axis turns toward the view, per blade at the root (the camera's horizontal direction to it). Its share
  across the view `|a|` becomes `mix(|a|, 1, turn x smoothstep(0, band, |a|))`; the depth part keeps its sign and the
  axis stays unit, so the blade keeps its width and the normals turn with it. The band is there because the turn MUST
  pass through zero width where `a` changes sign (a continuous map of the blade's axis angle hits every angle): the
  band only makes that region narrow. The near grass cascade's casters turn the same (the same camera). The motion
  vectors do not see the turn from camera motion (the previous position uses this frame's axis).
* Motion vectors: the same blade at LAST frame's time (`u_grass_prevTime`). The wind (not the lean) eases out between
  "Wind/Fade start (m)" and "Fade end (m)" (100 / 200 m): far blades moving read as grain.
* **Roots ON THE TERRAIN MESH:** the blades read the chunk's own vertices from the vertex mega-buffer (binding 14) and
  interpolate the cell's two triangles exactly as `TerrainGenerator.cpp` splits them (`grassGroundHeight`) - the baked
  height map (4 m texels) is far too coarse. Procedural's `TerrainStreamer::update` hands the BASE chunks within
  `groundRange()` + 16 m (the grass's AND the ground clutter's range) to `Renderer::setGrassGround` EVERY frame (coord,
  the chunk's first vertex in the finest drawn quadtree node over it, its cells per side, and the node meshes' row
  stride - UBO `present_groundStride`: a base chunk inside a bigger node is a sub-grid of it); the list lives ONE frame
  (a frame without it draws no grass: a disabled terrain or freed nodes are never read). `present` writes it into the
  slot's host-visible GROUND TABLE (`GrassFrameGpu`: the patch grid + a `GRASS_TABLE_DIM`^2 (16^2) chunk table around
  the camera, the finest resident per cell; `uploadGrassFrame`) - also with the grass off while the clutter is on (no
  patch grid then): the clutter cull reads the same table (`m_groundTableValid`). The tessellated relief
  (`terrain_tess.tes.glsl`) is not sampled: the root sinks by "Root sink (m)" + half the relief depth (the same fade and
  slope gate) and the blade grows by as much, so no blade floats over a displaced hollow.
* **The cull** (`grass_cull.cs.glsl`, a cached compute secondary "Grass cull" before the shadow cull): one thread per
  CELL SLOT (`GRASS_MAX_PATCHES` = 1792 = 7 levels x 256 cells; the range is capped at what the levels reach -
  `grassGridRange`: 448 x the base cell), the test against the finer level's block, range and frustum tests, the 4 corner
  heights and DENSITIES - **the terrain textures' own logic**: `terrainLayers` (terrain_splat.inc.glsl, included with
  `TERRAIN_SPLAT_HEIGHT_ONLY`), fed as the terrain VS feeds it (the baked fields, the temperature at the height, the
  SMOOTH mesh normal from the chunk's vertex normals: `grassGroundSmoothNormal`). Density = what the beach, rock and
  snow layers leave of the GROUND x the grass amount of its climate pick's textures (`u_terrain_splatGrass` per slot,
  `TerrainSplatMaterial::grass`, set per ground source in Procedural's `TERRAIN_TEX_SOURCES`; 0 for non-ground
  sources) x (1 - "Cover/Canopy thinning" x the FOREST FLOOR MAP's canopy (the ground clutter's: the clutter frame at
  binding 8; no map = no thinning): a closed canopy holds little grass. The ground's shading under the blades
  (`grassGroundCanopy`) does not see the thinning. No grass until the terrain texture set is registered (the startup
  bake). The splat's relief height blend is not applied (linear coverages). Corners are shared by a level's cells, so
  the bilinear density is continuous across them. THE DENSITY'S DETAIL IS THE CELL'S: a far cell (16 - 32 m) blends its
  4 corners over its whole size, so a grass edge at a rock or a shore is soft there, and a blade's cover can change a
  little where its region changes ring (it grows or shrinks, by the grow band).
  * THE SLOTS: a slot = level x 256 + the cell's place in the block's NEAR-FIRST order (`gf_cellOrder`: the cells by
    their distance from the block's centre, built once in `GrassPipeline::initialize`). EVERY slot writes its record
    (`GrassPatchGpu`, 40 B: + the ring's LOD, the level and the morph flag in `resLod`; the corners' ground white `snow`,
    the main pass's location 2 only - the blades' snow, The snow on the grass in [Snow.md](Snow.md)) and its two draws
    (`VkDrawIndexedIndirectCommand` as words; `firstInstance` = the slot - needs `drawIndirectFirstInstance`, enabled
    in Device.cpp), EMPTY where the cell is culled. No atomics, no counts (`GrassPipeline::record` fills the draw
    counts with the slots), and the lists are NEAR TO FAR in every view direction: the depth test rejects hidden
    blades before they are shaded.
  * THE FRAME TABLE (`GrassFrameGpu`, std430; host-visible, written in present): the ground chunks (the clutter's cull
    reads them too), then per level the block (its min corner, its cell size), the mesh (the LOD, its section's first
    index, the ring's worst case, the morph flag) and the casters' section, and the cell order.
  * Tried: the same blades in a uniform grid of 1 m patches (65 025 cells, ~12 500 draws in view, the list in the
    cull threads' finish order); dropped for the rings: fewer and larger draws, a cheaper cull, no range cap at 127 m,
    and the draw order for free.
* **The draw:** `m_grassPipeline` in `StaticMeshGraphicsPipeline` (built from the main layout like the tess terrain,
  so the SAME descriptor set binds: the lit core), `drawIndexedIndirectCount` after the tessellated ground and before
  the film; the record is an INSTANCE-RATE vertex attribute (binding 0). Two-sided, no discard (early depth), opaque
  family, writes motion. `grass.fs.glsl`: the lit core's `computeLitColor` **without RTAO** (`LIT_NO_RTAO` compiles
  the AO read out: traced from the depth image, a blade is a near-random normal a few cm over the ground, not in the
  TLAS - heavy noise; the root occlusion stands in). Both variants also take `LIT_DIELECTRIC` (a blade is never
  metal), `LIT_NO_UNDERWATER` (the grass cover ends at the water: no water-level fetch) and `LIT_EXTRA_LIGHT`: the
  sun through the blade goes into `g_litExtraLight`, added right after the lit core's sun, so no value of it is live
  across the light loop (with it held outside, the FS had 32 B of local memory; now 16 B).
  * THE FULL VARIANT'S REGISTER PEAK is the local lights' shadow ray: the view vector and the roughness were live
    across it (64 registers; the hard sun tap alone changed nothing). `LIT_LIGHTS_ROUGHNESS` (the includer's roughness
    as an expression of frame constants; here `u_grass_roughness`) makes the light loop form the view vector and read
    the roughness again per light: 56 registers with the highlights kept, the local memory 32 B (64 / 16 without).
  * The sun shadow is looked up from the blade's sun side, moved toward the sun by "Shadow bias (m)" (0.5 m at the
    root, none at the tip): the sunk root sits under the ground's own shadow-map surface (a dark band at every
    blade's foot otherwise).
  * THE FRAGMENTS' SHADOW SEARCH is lighter than the scene's: `grass.fs.glsl` defines `PCSS_BLOCKER_GATHERS` 4 and
    `PCSS_FILTER_SAMPLES` 8 before the lit core (the scene: 6 and 12). The search is the FS's largest cost, and a blade
    is a thin, moving surface that TAA resolves: the coarser penumbra grain does not show on it.
  * ALL THE LIGHTING is per fragment. Near the camera the shadow needs it: the near grass cascade draws blade shadows
    across blades, and a blade there is tens of pixels long.
  * **SIMPLE SHADING for the far rings** ("LOD/Simple shading distance (m)", 32; `GRASS_SIMPLE`,
    `m_grassSimplePipeline`): the rings are ranges of the draw list (the slots are level-major), so the rings whose
    inner border is at or past the distance (`GrassRingLayout::firstSimpleLevel`; ring 3 on, with the default) draw
    with a SECOND pipeline - the same vertex shader, `grass.fs.glsl` with the define. A far blade is a pixel or two
    wide and the thin triangles shade whole 2 x 2 pixel blocks, so these fragments are most of the grass's cost. The
    simple variant keeps the lit core and takes its cheap paths: ONE shadow map tap for the sun
    (`LIT_SUN_SHADOW_HARD`: hardware PCF, the cascade cross-fade dithered - 1 read where the soft search takes 13),
    no near grass cascade, no underwater light (`LIT_NO_UNDERWATER`), the local lights' diffuse alone
    (`LIT_LIGHTS_DIFFUSE`). The GI, the canopy and the clouds are the same. The two draws are
    `drawIndexedIndirectCount` over one command buffer and one count (every slot, or 0 without the cull): each
    draw's maximum cuts its share out. The split is recorded, so the tweak (and those that move the rings)
    re-records. With RT sun shadows both variants trace the ray.
  * Albedo root -> tip + per-blade variation + dry patches (sRGB tweaks, linearised in `buildUboGrass`); "Cold
    darkening" scales the albedo down as the patch's mean temperature (the cull's 4 corners, at their height; it rides
    the record's `cellTemperature` half with the cell size) falls from "Warm temperature (C)" to "Cold temperature
    (C)".
  * THE ROOT OCCLUSION stands in for the blades shadowing each other (they are not in the TLAS and never cast into the
    scene cascades): on the ambient and the transmission, full at the root, none at the tip. TWO values
    (`grassRootOcclusion`, grass.inc.glsl), mixed by the near grass cascade's weight at the point: "Look/Root
    occlusion" INSIDE the cascade (real blade shadows are there too), "Shadows/Far root occlusion" OUTSIDE it (no
    blade shadows: the occlusion is all there is, so the far value is ALSO on the direct sun - the same root-to-tip
    shape on the blades, x the cover on the ground under them; on the ambient alone it could not get dark enough). On the sun it follows the
    SUN'S HEIGHT (`u_grass_farRootSun`, the CPU's): x 1 + "Far root occlusion by sun height" (1) with the sun at
    the horizon, x 1 at "Far root occlusion neutral sun angle (deg)" (25), x 1 - it overhead (linear in sun.y on each
    side). "Far root occlusion" goes to 4: ABOVE 1 the light is floored at 0, so the dark part climbs the blade (at 2
    the lower half gets none; on the ground: none from half cover) - a low sun crosses more blades on its way to a root.
    The simple variant is always outside. "Transmission" lights a
    blade from behind.
  * The normal blends toward the ground's with distance - linearly, to "Ground normal blend" (0.3) at the grass range
    ("Grass/Range (m)", `u_grass_range`) - with NO minimum N·V (the bright
    grazing light is wanted; clamps were tried and removed).
  * The tweaks that size the blade mesh (above) rebuild the index buffer (GPU idle + re-record); everything else is
    UBO-live (`u_grass*`).
* **THE BLADES' SHADOWS ON EACH OTHER** are the near grass cascade (below) and the root occlusion, nothing else. Tried:
  a canopy volume ("Canopy shadow": the sun through the layer as exp(-extinction x depth), with sun flecks in a held
  noise frame) - dropped: the near cascade and the two root occlusions do the work.
  * THE GROUND under the blades (`instanced_indirect_terrain.fs.glsl`, both paths): `grassGroundCanopy` from the SAME
    `terrainLayers` the splat uses - the near cascade's blade shadows into `g_sunVisMaterial` (the ground's sun only;
    the film keeps its own; none outside the cascade), and the root occlusion (`grassRootOcclusion`, as the blades) x
    the grass cover x the range fade on the ambient. Both blend into the far tier's light by its weight. Off without
    grass (`u_grass_active`). Formed right after the layers. The tessellated path packs the four values (the sun, the
    ambient, the far tier's weight and its stripe scale) into ONE `packUnorm4x8` uint across the splat: four halves
    live there took that FS from 64 to 72 registers.
* **THE FAR TIER** ("Grass/Far" tweaks): where the blades thin and fade out, the GROUND takes the grass layer's look, out
  to the horizon. Its look is its OWN, apart from the blades' tweaks: "Thickness" (1; 0 = off), "Canopy shadow" (1;
  `u_grass_farSunExtinction`: x blades per m^2 x half the blade width x the types' mean width), "Brightness" (0.55), "Roughness" (0.5),
  "Upright normal" (0.1) + "Normal variation" (1) + "Diffuse variation" (0.3) + "Sun glint" (0.25) + "Ripple
  lean" (1.5) + "Ripple glint" (0.3), "Blade light" (0.5) + "Transmission" (1.5) + "Transmission focus" (25) +
  "Transmission glow" (2), the
  stripes below. All lockable but the two extinctions (live: the blade count). (A tuft-scale colour grain, growing with
  the distance, was tried and removed: the stripes carry the pattern. A weight cap, a root-to-tip colour pick and a
  root occlusion on the dark stripes were removed: Thickness, Brightness + Canopy shadow and the stripes did the same.
  The Sun glint share moved up and down by the wind ripple was tried and removed: it did little next to Ripple lean.)
  `grassGroundCanopy` (the same call, the same coverages) returns a third value, the weight = (1 - the cover the blades
  keep) x the view's cover:
  * The blades' cover: grass.vs.glsl's kept fraction k (the thinning `(start / d)^exponent` x the range fade), each kept
    blade widened by `(1 / k)^"Width compensation"` (capped by "Max width scale"): `min(k^(1 - compensation), k x cap)`.
    The far tier fills what the LOD takes away, so the soil between the thinned blades shows no band before the range.
  * The view's cover: `1 - exp(-tauV)`, `tauV = u_grass_farExtinction x cover x width factor x canopy height /
    N.V` (a grazing view sees grass where a view from above sees soil between the blades; N.V floored at 0.05).
    `u_grass_farExtinction` = Thickness x blades per m^2 x the mean blade width ("Canopy shadow" is the sun's, not in it).
  * THE SURFACE, right after the splat (before the wet look: wet grass darkens too), mixes by it toward
    `grassFarAlbedo` (the blades' TIP colour - a far view sees their upper part, Canopy shadow darkens the depth - x
    THE TYPES' TINT there, the blades' own dry-patch noise, the cold darkening at the ground's temperature, x
    "Brightness", x the stripes below), "Roughness", and THE LAYER'S NORMAL
    (`grassFarNormal`; the soil's normal map is under the blades - and mipped flat far away, so blending toward the
    smooth ground normal alone changed nothing): upright blades, not a surface - the smooth ground normal tilted toward
    the viewer along the ground by "Upright normal" x sin(the view's angle off the normal) (a grazing view sees the
    blades' SIDES, turned to it), plus the BLADES' lean, each stripe (`grassFarAlbedo`'s `stripe` out value, -1..1)
    tilting it by its value: "Normal variation" SIDEWAYS - across the view, along the ground; it follows the view, so
    mostly the specular (with the sun behind the view that tilt is about perpendicular to the sun: N.L hardly moves) -
    and "Diffuse variation" TOWARD / AWAY FROM THE SUN along the ground (N.L moves with it: light and dark stripes in
    the diffuse, most with a low sun). Last, "Sun glint" (0.25) is the share of the blades turned to MIRROR the sun:
    the normal mixes to the half vector (the specular's peak) by `smoothstep(e, e + 0.25, stripe)`, `e = 1 - 2 x share`
    - the brightest stripes first. Without stripes (stripe 0) it is none up to 0.5 and all from 0.625. "Ripple
    lean" (1.5; -2..2, negative = the other way) tilts the normal along the mean wind by `wave` x its value, before the
    mirror, `wave` = the WIND RIPPLE (`grassWind`'s noise at "Ripple size", moving with the wind) stretched to -1..1, x
    "Ripple" x the MEAN wind speed (capped at 1; no gusts, to save the ALU): the near blades' bend in the ripple, so
    their moving patches carry on. "Ripple glint" (0.3) is SMALL HIGHLIGHTS on single blades:
    `grassStripeAt`'s `fine` noise (the stripe noise 4x finer across, 3x along: anchored and octave-blended as the
    stripes, so stable under DLSS; computed only with this on) above `1 - 0.5 x Ripple glint x (0.5 + 0.5 x wave)` (a
    0.04 edge) mirrors the sun too, and the FS takes those pixels to 0.3 x "Roughness": a sharp, bright peak. Denser up
    the ripple, half with no wind; needs the stripes ("Blade stripes" > 0). All in the normal and the roughness, so the
    lit core does the light and no value lives across it.
  * THE TYPES' COLOUR (`grassFarColor`): per grass type, in the blades' own patches (`grassTypeCorners`: 2 noise
    taps), so a type's area keeps its look where its blades thin out and past the range. Each type's weight is the share
    of the tufts it has there, as the blades draw them: its score (`grassTypeScores`) to the power 1 / "Type
    blending", normalized. Without blending, and below 1 / 6, the power is the 6th: smooth and close to the hard pick
    (the 4th mixed the types too far into each other's areas; the 8th drew the far patches with hard outlines). WHERE A
    PIXEL COVERS A PATCH the weights fade to the types' shares (the mean), from half a cell of the finer noise
    per pixel to a whole one. The pixel's ground footprint is `2 d / u_mipPixelScale / max(N.V, 0.25)`: the floor on
    N.V keeps the patches to about 600 m at the default 5 m (gone at ~1.1 km) - a grazing view's true footprint would
    lose them a few hundred metres out, where they still show as streaks along the view. Past the fade: no taps. A ray
    hit (`grassRayAlbedo`) takes the mean tint (`u_grass_meanTint`): it has no pixel footprint.
    * A type's colour = the tip colour x its tint x "Brightness", and over it its SEED STALKS at FULL brightness (the
      layer's top; dimmed with the blades they read as brown soil): 0.35 x "Seed colour" + 0.65 x the stalk's half
      straw (the mean of the type's tip colour and "Dry colour") - matched by eye to the blades' seeding patches at
      the hand-over (the seed colour alone read too pink). The dry grass takes "Brightness" too. The
      stalks stand ABOVE the blades, so the view meets them first. Their cover = `1 - exp(-depth x tan(the view's angle
      off the ground normal))` (N.V floored at 0.05): a grazing view sees a sheet of heads, a view from above the
      blades between them - as with the real stalks. `u_grass_typeSeedFar` (a vec4, one depth per type, RendererUbo) =
      "Far/Seed heads" (1) x blades per m^2 x the type's "Seed stalks" share x the area of a stalk that shows over the
      blades: the HEAD ("Seed head length" of the stalk's height x its mean width - the stalk's x "Seed head width" x
      0.447, the mean of `grassBladeWidth`'s head profile) + the STALK under it down to 0.6 of the blades' height (they
      thin to their tips) at 0.75 of its width. "Far/Seed heads" tunes the match with the blades at the hand-over; 0 = off.
  * THE BLADES as STRIPES ("Blade stripes", 0.2; "Stripe width", 1 x the blade width; "Stripe length", 0.07 x the
    blade height), x (1 + Blade stripes x stripe) on the albedo: thin streaks VERTICAL ON SCREEN (a world noise
    compresses into horizontal streaks at a grazing view), sized as blades are. The stripe value is x
    `grassGroundCanopy`'s w, `smoothstep(0.05, 0.6, cover)`: a grazing view saturates the weight over a few
    tufts too, but sparse grass has no blade-on-blade pattern (the leans and the Sun glint share follow; "Ripple glint"
    does not):
    * Built around an ANCHOR, not the camera ("Stripe anchor step (m)", 50; "Stripe anchor fade (s)", 1): a pattern
      that follows the camera slides in the world, and DLSS / TAA's reprojection (the static terrain's: the camera's
      motion only) rejected its history in motion - brightness flicker. `Renderer::buildUboGrass` (once per built
      frame) keeps `m_grassStripeAnchor`, a stand-in EYE in 3D: it steps to the camera once the camera is a step away
      (3D distance: climbing changes the view angle too) and the last crossfade has ended; the old one crossfades out
      over the fade's REAL seconds, and at least within one step of travel (fast flight never drags it far behind); 20
      steps away (a teleport) it snaps. UBO `u_grass_stripeAnchorNew` (xyz, w = the blend) + `u_grass_stripeAnchorOld`;
      `grassStripeAt` runs once, twice only while a crossfade runs (mixed, the variance re-normalized). **EVERYTHING the
      stripe value reads comes from the anchor** - the azimuth, the distance AND the view angle that sets the stripe
      length - never from the camera, so between steps the pattern is WORLD-FIXED (with the length from the real view it
      still slid along the view while moving). The far tier starts ~100 m out, so an anchor a step from the camera turns
      the stripes a few degrees.
    * Across = the AZIMUTH around the anchor (world axes: turning leaves them in place), each stripe the width IN THE
      WORLD: `2 pi r / width` stripes around the circle at distance r. The value
      noise is WRAPPED over the circle (`grassStripeNoise`: no seam behind the camera), which needs a whole count, so two
      power-of-two counts (8 x 2^k) crossfade by the fraction of k, like mip levels (the variance re-normalized).
      **A count's noise offset follows its ABSOLUTE index, never its slot**: at a whole k the coarser count becomes the
      finer one, and an offset per slot changed its pattern there - rings around the camera.
    * Along = the ground a blade hides behind it: the length x cot(the view's angle to the GROUND normal) (long at a
      grazing view, down to the width - a dot - looking straight down; right on slopes and on hills above the camera).
      The coordinate is `log(r) x 2^j` (a cell `r / 2^j` long), `j = log2(r / length)`: two WHOLE levels crossfade by
      the fraction of j, as the counts do (`grassStripeLevels`: 2 x 2 levels, the variance re-normalized), so the length
      only sets the weights and the pattern is a function of r alone. **Do not scale the coordinate by the length
      directly** (`log(r) x r / length`): at a grazing view a gentle slope changes the length a lot, and the coordinate
      moved by hundreds of cells - blotches of squeezed, bent stripes.
    * Each COLUMN (one stripe across) has its own along offset and stretch (0.75 .. 1.25, `grassStripeColumn`), so the
      stripes start and end at different distances; a plain lattice ends a whole row of them at one r (blocks).
  * THE LIGHT is the blades', AT THE DEPTH THE VIEW REACHES, in the sun and ambient values the call already returns,
    blended by the weight. The layer's visible share at depth d is `kv e^(-kv d) / (1 - e^(-tauV))`, so a view from
    above sees the shaded roots and a grazing one the lit tops: the sun = the canopy's `exp(-ks d)` under it (ks = the
    far canopy extinction x cover x width factor / the sun's height; the flecks average out) = `tauV / (ks h +
    tauV) x (1 - e^-(ks h + tauV)) / (1 - e^-tauV)`. Without it the far grass was clearly brighter than the blades.
  * The ambient has no depth term: the dark stripes stand in for the view down between the blades. (An ambient term by
    the mean visible depth was tried: the ambient is small next to the sun, and a grazing view sees mostly tops - it did
    nothing visible.)
  * **AT A RAY HIT** (`grassRayAlbedo`; the ocean's and the river's reflection rays, their bed hook `waterBedAlbedo`):
    the terrain a ray hits takes the far tier's colour too - the tip / dry colours, the dry-patch noise, the cold
    darkening, x "Brightness" - by the VIEW'S COVER with the RAY for the view (`1 - exp(-tauV)`, N.V = |N . ray|). No
    blade cover is left out (no blade is in the TLAS: the layer stands for all of them, at any distance) and there are
    no stripes (a ray has no anchor and no pixel footprint). The colour only: the hit's light is `shadeHit`'s, with no
    canopy term. Off with the far tier ("Thickness" 0). `grass.inc.glsl` is included there with `GRASS_NO_GROUND` (no
    ground table, no terrain vertices).
  * **Kept off the register peak:** the weight is ONE more half across the splat; the colour and the normal are formed
    after it from live values (the position, the ground normal, the temperature); the colours are the
    lockable grass colours (folded when locked).
  * THE BLADE LIGHT ("Blade light", 0.5; "Transmission", 2): that share of the far layer's SUN is lit as UPRIGHT
    blades facing the viewer instead of as flat ground - a blade's face takes a low sun about face-on (cos(elevation)),
    flat ground only sin(elevation), so with a single near-up normal the far grass went dark and flat exactly when the
    blades glow (and a transmission on that normal, -N.L, stayed ~0 with the sun ahead). `grassFarBladeSun`:
    `cos(elevation) / pi x ((1 + c) / 2 + Transmission x (1 - c) / 2 + Transmission glow x (-V.L)^Transmission focus)`,
    c = the horizontal cosine between the way to the eye and the sun's (+1: the sun behind the view, faces lit in front;
    -1: ahead, lit THROUGH; the blades' azimuths spread). The FOCUS lobe ("Transmission glow", 2; "Transmission focus",
    25; as the leaves' glow) is the forward scatter: a glow under the sun that follows it - the broad back term alone
    left the grass below the sun barely brighter than beside it. The stripes' LEANS turn the faces to or from the sun:
    the whole of it x `max(1 + stripe x (Normal variation x side + Diffuse variation), 0)`, side = the sun's horizontal
    cosine ACROSS the view (grassFarNormal's sideways axis) - the change of the faces' sun cosine relative to
    cos(elevation), so the stripes also show in the back light. The FS forms it in the far block (one half across the lit core), takes `g_sunVisMaterial` (the canopy, the
    relief gate) into it and then gives the ground's sun `1 - weight x Blade light`, and adds it x `g_sunShadowFirst` x
    the albedo x the AO x the sun's radiance through `g_litExtraLight` (`LIT_EXTRA_LIGHT`, added right after the sun
    term, before the light loop). Added after `computeLitColor` instead, the albedo, AO and blade light stayed live
    across the light loop. The ambient, sky and specular keep the near-up
    normal.
* **THE NEAR GRASS CASCADE** ("Grass/Shadows/Near shadows", default ON; never under RT sun shadows): real blade
  shadows around the camera; beyond it "Far root occlusion" alone.
  * Its OWN one-layer `ShadowMap`, one copy (`m_grassNearShadowMap`, as the cascades': Sun shadow draw cost in
    [Lighting.md](Lighting.md); `GRASS_NEAR_SHADOW_RESOLUTION` = 2048), read
    through the lit set's binding 23 (`u_grassNearShadow`; the texture array is 27, the set's highest). Drawn in the primary after
    the cascades' pass ("Grass near shadow"). Tried: an extra layer of the sun array - it took the array's size, so
    the 4096 cascades made it 4096 too (4x the fill and clear for the blades).
  * Its matrix (`u_grass_shadowViewProj`, `buildUboGrass`): an ortho box of +-"Near shadow range (m)" (8 m: 0.8 cm
    texels) down the sun, the cascades' construction, texel-snapped, a 50 m up-sun slab, centred AHEAD of the camera
    (a centred box spent half its texels behind the view): where the view's bottom-centre ray meets the ground +
    range - 1 m along the horizontal view direction, so the receivers' full-weight disc starts 1 m behind the bottom of
    the frustum (the centre XZ: `u_grass_nearCentre`). **That ground point is capped at HALF the range ahead**: a low
    camera looking near the horizon meets the ground far ahead, and a larger cap slid the box forward until the near
    grass fell out. The ground is the terrain height under the camera (`Renderer::setCameraGround`, from Procedural's
    TerrainStreamer every frame; unknown: the camera's height - 2 m).
  * Casters: the cull's SECOND list (binding 7; the ring cells within range x 1.5 + 2 m of that centre, in
    view or not; the other slots' draws are empty), `grass.vs.glsl` with `GRASS_SHADOW` + `GRASS_NEAR_SHADOW`.
    `GrassPipeline::recordNearShadow` draws the list (the same records as the main draw, ONE LOD COARSER -
    `grassCasterLod`: half the segments, a blade's shadow does not show them; the cull sizes the casters' draws with
    it, from that LOD's mesh section, and `grassPatchIn` builds with it), depth only,
    the shadow pass's depth bias, both faces, its own set (UBO + vertex mega-buffer); `ClutterPipeline::recordNearShadow`
    adds the clutter in the same secondary - only the clutter cull's near casters (see Ground clutter).
  * Receivers (`grassNearShadow`, grass.inc.glsl, only where the lit core is included): the blades and the ground
    under them - also bare ground in the box - 4 bilinear PCF taps, the receiver moved toward the sun by "Near shadow
    bias (m)" and off its normal by a texel, x "Near shadow strength"; its weight fades over the box's edge (to 98 %)
    AND to 1.3 x the range from the box's centre, each over the outer "Near shadow blend" (0.4) share of that reach
    (`u_grass_nearBlendStart`) - the band where the blade shadows fade into "Far root occlusion" (the box is square in light space: on the ground it reaches
    range / sin(sun elevation) along the sun, past the casters - an empty map there would read as lit). The ground clutter reads it too (its rigid and flower fragments).
  * The blades do NOT cast into the scene cascades (removed: this cascade and the root occlusion replace it).

## Ground clutter (`ClutterPipeline`, "Clutter" tweaks, `ClutterSettings`)

Procedural CONTEXT "Ground clutter" has the types, the `.clutter` grammar and the FOREST FLOOR MAP. Pebbles, fallen
branches, mushrooms, cacti and flowers, placed on the GPU every frame - no CPU memory per object, no CPU work per frame but
the clutter frame's header. Desktop only (as the grass).

* **THE MODEL** (`clutter_cull.cs.glsl`): a grid of PATCHES ("Patch size (m)", 4 m) around the camera
  (`uploadClutterFrame`: capped to `CLUTTER_MAX_PATCHES` = 80^2, so the range is at most ~156 m at 4 m), ONE WORKGROUP
  PER PATCH, ONE THREAD PER RANK (`CLUTTER_CANDIDATES` = 256: at most 16 / m^2 per type at 4 m patches; 128 capped the
  dense flowers). Per clutter TYPE (a `.clutter` Placement block), rank k stands at the k-th point of an R2 sequence
  over the patch (offset per patch and type), JITTERED by "Position jitter" (1) x the point spacing at the type's
  densest (`1 / sqrt(bound x patch area)`; the bare R2 points read as planted rows), and is KEPT where `k + 0.5 < density x Density scale x patch area x range
  fade` - the grass's ranked prefix: a thinning density removes objects evenly, and one near the threshold shrinks
  into the ground over "Grow band" (no pops). Types are INDEPENDENT lists (no type swaps for another as the camera
  moves; two can overlap). A rank past the type's bound (`ClutterTypeGpu::bound.x`: every term at its largest) never
  tests. **The CLIMATE fit is tested FIRST**, against that same bound x the fit: it needs two of the grid's measures,
  and a type outside its climate keeps almost no rank - those candidates take no other grid value and no floor-map fetch
  (the cull 0.18 -> 0.17 ms in a temperate forest). **The patch's setup is in two stages**: the
  grid's 25 HEIGHTS first (`clutterCornerHeight`), the patch's view test on their box, and only for a patch that passes
  the grid's terrain measures (`clutterCorner`: the climate walk of `terrainLayers`) - most of the grid around the
  camera is outside the view. The whole cull is ~0.19 ms; with trees over it, the clutter's draws are 0.17 ms more.
* **THE DENSITY** of a type at a point = Density x the climate fit (1 inside the ideal box, a Gaussian outside, as a
  tree's) x per term `mix(a, b, measure)`:
  * the terrain's GRASS cover, CRAG (bedrock), BEACH - a 5 x 5 grid over the patch (every 1 m at 4 m patches)
    computed by threads 0..24 into shared memory (the grass cull's `terrainLayers` feed), bilinear per candidate; the 4
    corners alone aliased the bedrock's small-scale noise into grid-aligned diamonds;
  * the GRASS measure is the blades' own density: that cover x the canopy thinning; a flower also SHRINKS with the cover as a blade does (`grassCoverSize`, "Grass/Cover/Size by
    cover");
  * the climate's humidity (WET), and the FOREST FLOOR MAP's CANOPY, TRUNK and ROCK proximity (the clutter frame at
    binding 4, `clutterFloorAt`, bilinear);
  * x (1 - snow) x (1 - occupied); x its cluster noise (`Cluster`) and fairy rings (`Ring`); 0 above `Slope` (the drawn
    mesh's facet under it) or below `Altitude` above the water.
* **A KEPT OBJECT**: its scale (x the grow factor), a yaw then the turn to the ground's normal by `Align` (flowers stay
  upright), ON THE DRAWN GROUND - the chunk mesh + the TESSELLATED RELIEF there (`clutterRelief`: the TES's own
  displacement - layers, fade, slope gate, depth, height mip - from the splat height maps through the bindless array at
  binding 11; over a rigid object's footprint the height lies between the mean and the lowest of 5 taps; without it the
  objects floated over the relief's hollows) -, sunk by `Sink` x its height, a sphere test against the frustum (or
  within the near grass cascade's caster reach - an object just off screen still casts), the LOD by its projected
  size ("LOD 1 size" / "LOD 2 size", radius / distance) - flowers by distance ("Flower LOD 1/2 distance (m)"). The
  record (`ClutterInstanceGpu`, 48 B: position + scale, the quaternion in halves, type / variant / LOD / its snow (6 bits,
  The snow on the clutter in [Snow.md](Snow.md)) / kind, a hash,
  and the LOOK: both colours as rgba8 of their square root, the flower's stem / head / petals / open angle) goes to a
  flat array with a BUCKET key.
* **THE BUCKETS**: one per (mesh, LOD), the flowers' first. Three dispatches in the "Clutter cull" secondary: the CULL
  (atomic bucket counts + bucket-local indices), the PREFIX (`clutter_prefix.cs.glsl`, ONE 1024-thread workgroup: an
  exclusive scan of the counts, one `VkDrawIndexedIndirectCommand` per bucket with `firstInstance` = its range, and
  the rigid draw COUNT), the SCATTER (`clutter_scatter.cs.glsl`: each record to its bucket's range). At most
  `CLUTTER_MAX_INSTANCES` = 131072 objects per frame.
* **THE DRAWS** (`StaticMeshGraphicsPipeline`, with the grass: the main layout, so the lit core's set binds; after the
  grass, before the film): the RIGID meshes (`clutter.vs/fs.glsl`; `drawIndexedIndirectCount` over the (mesh, LOD)
  buckets: the meshes' own vertex / index buffers, `ClutterVertexGpu` at binding 0, the record instance-rate at
  binding 1) and the FLOWERS (`clutter_flower.vs/fs.glsl`; `drawIndexedIndirect` of the `CLUTTER_FLOWER_BUCKETS` = 12
  flower buckets - (textured, topology, LOD) - over the flower topology index buffer, the record at binding 0, no
  vertex buffer: the 6 untextured buckets through the flower pipeline, the 6 textured ones through the TEXTURED FLOWER
  pipeline - the same shaders with `CLUTTER_TEXTURED` on the FS, the only one with a discard). Two-sided, the opaque
  family, `LIT_NO_RTAO` (not in the TLAS; no RT, no GI of their own), the near grass cascade received; the flowers
  write motion.
* **THE RIGID MATERIAL** per kind: PEBBLE - the climate's BEDROCK (the splat's rock entries, the top climate pick,
  triplanar at 4 x the rocks' uv scale) x the type's colour; BRANCH - bark with streaks along the wood (part 0), end
  grain (part 1); MUSHROOM - the cap (part 1) with optional SPOTS, the stem (0) and the gills (2); CACTUS - the skin
  (Color) with AREOLES (`cactusSkin`, `cactus.inc.glsl`: felt pads and spines in Color2, as the rocks' cactus - see
  "The rock material" in [Terrain.md](Terrain.md)) on a ribbed body's crests (part 0: the uv's (cos, sin) around x the
  rib count in uv.w, along in uv.z) or over a pad (part 1: the uv's lattice). The vertex AO, and "Contact darkening"
  over "Contact height (m)" at the foot.
* **THE RIGID INTERFACE shares its slots between the kinds** (`clutter.vs.glsl`; 20 components on triangles of a few
  pixels): `fields.zw` = a pebble's temperature + humidity (only a pebble fetches the climate) or a mushroom's local
  x, y (the cap's spots; its z in `uv.z`); `uv` = the other kinds' pattern coordinates; one flat word holds the kind,
  the part and the object's height (a half). The world position AND the camera-relative one stay interpolated (the lit
  core holds a rebuilt world position across its light loop; the bark bump's derivatives need the relative one).
* **THE FLOWERS** (`clutter_flower.vs.glsl`): the STEM is a grass blade - the same Bezier, lean and wind
  (`grass_wind.inc.glsl`), so a flower sways exactly as the grass around it; motion vectors from last frame's time.
  The HEAD sits at the tip in a frame along the stem's upper chord: RADIAL (petals around a centre disc, tilted up by
  `Open`), SPIKE (florets spiralling up the top of the stem), UMBEL (small flat florets over a disc), BELL (florets
  hanging from the arching top), and the plants of the same path - REED, TUFT, GRAIN (a tuft of stalks with ears and
  awns), FERN (saw-toothed fronds), ROSETTE / LEAFY (weeds; `flowerLeaf`: a two-quad leaf) - see Procedural CONTEXT,
  `.clutter`.
  * The topology per LOD: the stem's strip (4 / 2 / 1 segments) + `CLUTTER_FLOWER_PETALS` (16 / 8 / 4) petal quads +
    a centre quad; a slot past the flower's petal count collapses (no area), fewer slots than petals widen them. TWO
    TOPOLOGIES (`clutterFlowerTopology`): 0 for every head but the fern, 1 = the LARGE one
    (`CLUTTER_FLOWER_BIG_PETALS` 32 / 18 / 8) for a fern's fronds - in one shared topology every flower would run the
    VS for 32 slots.
  * The FS: the grass's root -> tip colours on the stem, the type's colours on the petals and the centre,
    transmission ("Clutter/Look/Flower transmission"). Its normal is turned to the VIEWER by N.V (the VS normal is one
    face, bent, not tied to the winding - a gl_FrontFacing flip left cards facing away, N.V = 0, and the sun's GGX lit
    them very bright), then bent toward V up to the foliage's min N.V (`u_foliage_minNoV`), as the edge-on leaves.
* **TEXTURED FLOWERS** (ferns, radial petals, grain ears, umbel / spike / bell florets): a flower type's texture is a
  bindless `u_textures` slot (`RenderTexture::create`: RGBA8 sRGB with the caller's mip chain, no
  material). Its index + 1 rides `ClutterTypeGpu::terms5.y` (0 = none); the cull copies it into the record's `data.x`
  (a flower has no quaternion) and picks a textured bucket. The textured part (part 1) becomes a strip of the part's
  full width, u across it (`out_flower.z`), v along: a FERN frond (4 / 3 / 2 quads), a RADIAL petal or an UMBEL /
  SPIKE / BELL floret (a rectangle, the outline in the texture), a GRAIN ear (ONE strip over the ear and its awns,
  `CLUTTER_GRAIN_STRIP_WIDEN` x the ear's width for the fanning awns: the awn quad collapses; its stalks are
  `CLUTTER_GRAIN_STALK_HALF_WIDTH` x the ear's width at the top - the texture's rachis width - not the flower stem's
  width). The FS samples part 1 only (`textureGrad`, the derivatives outside the branch), discards alpha < 0.5, and
  takes mix(Color, Color2, G) x R (G: a grain's awns, a fern's rachis).
* **NEAR SHADOWS**: the rigid and flower VS with `CLUTTER_NEAR_SHADOW` into the near grass cascade. The cull keeps the
  casters within its reach (range x 1.5 + 2 m of its centre, in view or not) at the START of each bucket's range: they
  count into `bucketCounts[CLUTTER_MAX_BUCKETS + bucket]` and carry `CLUTTER_KEY_NEAR` (the key's top bit); the prefix
  writes their base and draw at `CLUTTER_MAX_BUCKETS + bucket` (the buffers are doubled), the rest's base after them.
  The near pass draws only those second-half commands. (Drawing the main commands with a distance reject in the VS ran
  the VS for every visible object out to the clutter's range.) **Nothing casts into the scene cascades** (the user's choice). No alpha test there: a textured strip
  casts narrowed to about its cover (a frond 0.55 x, an ear 0.6 x, a petal 0.65 x).
* Off ("Enabled", no types, VR, or no ground table this frame): `recordClear` zeroes the counts and the flower
  commands. `setClutterAssets` (GPU idle, re-record) / `setClutterFloorMap` (each slot takes it in present: the clutter
  frame's floor part is flushed only then) are Procedural ClutterSystem's.

## The canopy map (`canopy_occlusion.inc.glsl`, "Trees/Canopy sky occlusion", `Renderer::setCanopyMap`)

The AMBIENT's sky occlusion under the trees, for EVERY lit surface - the ground, the grass, the clutter, rocks, units,
the trunks, the lower leaves, the voxel tier. A top-down texture of all the trees near the camera (Procedural
ClutterSystem bakes it with the forest floor map: R = the blurred tree cover, G = the canopy's top over the ground /
`CANOPY_MAP_MAX_HEIGHT`), a BINDLESS texture: `u_foliage_canopyTex` is its `u_textures` index, `u_foliage_canopyOrigin` /
`u_foliage_canopyInvSize` its world square (live UBO values; inverse size 0 = no map) - no binding in any set.

* **`computeLitColor` applies it**, on the indirect + flat ambient term only, beside the RTAO and the material's AO:
  `1 - "Canopy sky occlusion" (u_foliage_canopyOcclusion, 0.8) x cover x the share of the canopy ABOVE the point`
  (`canopyCover`, then `canopySkyVisibility` with the point's height above the ground: 1 - height / top). Formed and
  used before the light loop. The sun is not touched: that is the cascades' work.
* **The snow reads it too** (`canopyTreeCover`: the raw cover, without the occlusion's tweak): the site map's shelter
  under the crowns blends toward it ("Weather/Snow/Canopy snow blend"; Snow.md, the site map).
* **The height** is the includer's `LIT_CANOPY_HEIGHT`: `0.0` for what lies on the ground (the terrain, the grass, the
  clutter), the fragment's height over the tree's origin for LitTree (the origin read from the tree's instance record
  there, not interpolated), the hit's
  height up the box for the voxel tier. Without the define (generic meshes, the near bark on LitOpaque, rocks): the world height minus
  the terrain height map's, fetched ONLY under a canopy (cover > 0).
* **What it is for:** the GI probes carry the same occlusion at their spacing (2 m at the scene focus, x 2 per
  cascade), which cannot tell one crown from the next tens of metres out. **Both act on the same light**: under a
  closed canopy the probes are darker already, so the tweak is a share, not a physical value.
* **What it cannot do:** it is top-down. A crown gets a vertical gradient (its lower leaves under the canopy above
  them) and a short tree under tall ones goes dark, but two crowns of the same height side by side do not shade each
  other, and a crown's top never changes.
* The map's sampler repeats: nothing is read past the square, and the term fades out over its outer 5 %.

## The wind (`WindParams`, "Sky/Wind", `u_weather`)

ONE wind for everything that moves with it: "Speed (m/s)" (default 2), "Direction (deg)" (the direction the wind blows
TOWARDS, from +X around +Y; default 250), "Gust strength (m/s)" and "Gust size (m)". Its readers:

| Reader | How |
|---|---|
| Weather particles (rain, snow) | `weatherWindAt` (particle.inc.glsl) + the rain's own "Particles/Wind sheet *" |
| Trees, grass, flowers | `vegetationWind` (`wind.inc.glsl`; the flower stems through the grass's `grass_wind.inc.glsl`): the mean + a 2D GUST VECTOR, each component two analytic waves travelling downwind (1.2 / 0.46 x the gust size long). The gusts turn the wind rather than cancel it (a signed gust along the mean left many trees still at a low mean). Grass adds its small-scale ripple (value noise moving with the mean wind), both "per m/s" ("Grass/Wind/Bend (per m/s)", "Ripple (per m/s)"), in blade heights x h² / (h² + "Stiff height (m)"²) (`grassTip`, 0.2 m: a short blade is stiffer - without it a 5 cm blade bent as flat as a tall one) |
| Fog | the noise drifts along the direction at the speed (`u_weather_windSpeed`), world - drift: WITH the wind |
| Clouds | direction, speed x "Sky/Clouds/Wind speed scale" (3.5) |
| Ocean (Procedural) | `Renderer::getWindParams()`: speed x "Ocean/Waves/Wind speed scale" (2.5) = the U10, the heading + π (the spectrum's convention) |

**No reader keeps its own speed or direction**: a new wind-driven effect reads `u_weather` (or `getWindParams()` on
the CPU) and scales it.

## Tree wind (`tree_wind.inc.glsl`, "Trees/Wind" tweaks, `FoliageParams` wind*, `u_foliage_wind*`)

Vertex-shader sway of the procedural trees in THE wind (see "The wind" above). **No textures, no per-tree or
per-vertex memory**: the gusts are `wind.inc.glsl`'s, and the per-vertex data rides the free MAGNITUDE of the
tangent's w (RenderMeshData: texCoords.z in (1, 2) = a tree mesh vertex's payload; >= 2 = the voxel box (2.5,
Procedural `TREE_VOXEL_BOX_WIND_CODE`), which means "tree" too; 1 = no wind). The layers:

* **Trunk** - lean ("Bend" x speed²) + sway, x (local height / "Reference height (m)")², the vertex dropping so the
  tree keeps its length. From the mesh-local height alone, so the mesh and the voxel box bend alike (the crossfade
  stays aligned: the box has rings up its height for the curve, and its march ray takes the bend as a shear - "THE
  TRUNK'S BEND MATCHES THE MESH'S" in [Scene.md](Scene.md)). The shadow billboard's cards have no vertex between their
  bottom and top: they shear straight. The only VERTEX layer of the voxel box, and the only layer of the shadow pass.
* **Branch** - meshes, faded out between "Branch fade start (m)" and "Branch fade end (m)" (40 / 70 m): the module
  bends with the placement's phase, the level-1 sub-branch on top with its own (both weights 0 at their root:
  continuous joints).
* **Leaf** - the leaf cards' tip vertices along the card normal, a phase per card, faded out by "Leaf fade end (m)".
* **The voxel tier's own** - not a vertex layer: "Voxel sway" (one offset per march ray, the crown moving in clumps;
  "Voxel sway gain per 100 m" adds more on the far trees). See "THE CROWN SWAYS" in [Scene.md](Scene.md).

**Per species** (`.tree` `Wind Trunk / Branch`): `TreeCullType::wind` holds the two scales (4.12 fixed point each,
`treeCullWind`); the main cull multiplies them into the tree's wind (below). The shadow cull packs the trunk
scale x 32 into bits 8..14 of `alphaTexIdxCascadeMask` (bit 7 = a tree's SHADOW BILLBOARD, for its
mask's depth; the cascade mask is the low 7 bits). Both culls grow the wind
reach by the larger scale above 1. The leaf flutter keeps the global settings.

`instanced_indirect.vs` applies it to any vertex whose payload says so (`treeWindPayload`) and adds last frame's
offset minus this frame's (`u_foliage_windPrevTime`) to the motion vector. The shadow casters'
vertex shaders apply the trunk layer (`treeWindTrunkOfTree` + `treeWindTrunkBend`): `shadow_depth.vs` to the casters the
shadow cull marks as trees (bit 15 of `alphaTexIdxCascadeMask`; `shadow_caster.inc.glsl` names the bits `CASTER_*`), and
`tree_shadow_depth.vs` / `tree_shadow_far.vs` to every caster they draw.

**A TREE'S WIND IS WORKED OUT PER TREE, NOT PER VERTEX** (`TreeWind`, tree_wind.inc.glsl): everything that is the same
for all of a tree's vertices - the gusts at its origin (`vegetationWindVector`: 4 sines), the trunk's lean + sway at
the reference height (`treeWindTrunk`: 2 sines), the species' scales, the trunk fade, the branch fade and the tree's
phase - at this frame's time, and as the DIFFERENCE to last frame's for the motion vectors (`treeWindOfTree`). The
trees work from the wind VECTOR (the direction x the speed is the vector: no normalize, no divide).
* **The main cull writes it into the tree's record** (`treeWindPack`): a tree never moves and is never skinned, so
  the record's three "last frame" fields are free. `prevPosScale` = (the trunk vector xy, the branch amplitude, w =
  -(1 + the branch fade + 2 x the phase's step of 1024)); `prevQuat` = the wind and its difference, two halves each;
  `prevVertexDelta` = the trunk's difference, two halves. **w <= -1 marks a tree record** (`treeWindIsRecord`; 0 = a
  node that did not move, > 0 = last frame's scale). The differences keep their precision in a half; two absolute
  values did not. Worked out per drawn record, at the write: held across the record loop it took the cull from 51 to
  60 registers. A rock of the tree set gets "did not move" and no wind.
* **A vertex** (`treeWindVertex`) scales the trunk vector by its height's share (`treeWindTrunkShare`: (height / ref
  height)², and the drop from the vector's squared length) and adds its branch's sway (`treeWindBranch`, 3 sines a
  time) x the amplitude - no gust, no trunk sine, no distance and no fade per vertex. The leaf flutter (TIP vertices
  of the card species) is the one layer that still takes the tree's distance per vertex. **The sway (`treeWindSway`:
  branch + leaf) comes FIRST and the trunk's part last**, and the sway alone goes out as `outSway` (the sun shadow's
  lookup, Scene.md): nothing of the trunk is held across the sway (the register counts: "Statement order" in
  [Shaders.md](Shaders.md)).
* **The voxel tier takes the trunk's bend alone**, from its tree's record (every instance of LitTreeVoxel is a tree
  record: no record test, no per-vertex wind path): the rectangle covers the box moved by its top's bend
  (`treeWindTrunkBend`), the fragment shaders shear their ray (`treeVoxelBoxShear`) and the lighting works out the
  motion at the hit (`treeWindTrunkVertex`). **The far voxel trees have no wind**: they stand still.
* A node with a wind payload that is no record calls `treeWindOfTree` per vertex; the shadow casters work the trunk
  vector out per vertex (`treeWindTrunkOfTree` + `treeWindTrunkBend`; the voxel caster: as one shear per tree).
Both culls grow a tree's bound by `u_foliage_windReach` (the reach at the strongest gust, from the UBO build). Beyond
"Trunk fade end (m)" (3 km, a 100 m band) the trunk vector and the amplitude are zero. **The TLAS stays static**: RT
shadows / GI / reflections see unswayed trees.

## Far-tree volume (`TreeVolumePipeline`, "Trees/Far ..." tweaks, `FarTreeParams`)

Desktop only, on by default from "Far start" 2000 m - the far voxel trees draw the trees before it ([Scene.md](Scene.md)
"THE FAR VOXEL TREES"; defaults in `FarTreeParams`). The FAR trees — beyond the voxel trees, "Far start (m)" to
"Far end (m)" — as ONE marched volume.

* **The volume:** camera-centred (snapped: re-baked once the camera leaves "Far rebake distance (m)" of the bake
  centre, or the tree records / a geometry setting change), **POLAR** (`tree_volume.inc.glsl`): image x = the angle around
  the centre ("Far angular resolution"; it WRAPS — the sampler repeats u, and **every integer wrap goes through
  `tvWrapAngle`**: GLSL's `%` is UNDEFINED for a negative operand, and a `((x % n) + n) % n` wrap broke the columns just
  below 0 - streaks along world −X), image y = `log(r / rMin) / log(end / rMin)` ("Far radial resolution"), so nothing
  is stored inside the ring and the cells grow linearly with the distance (a constant angular size). Image z = the
  height above the column's TREE FLOOR, `[0, Far height]` ("Far slices" slices). A separable per-axis warp was tried
  and dropped: it must keep fine cells over the whole inner square, thousands of wasted texels per axis.
* **The tree floor** (an R32UI 2D image) is the base of the column's **DOMINANT** tree - the one whose tent covers it
  most:
  * floor pass 1 (`m_floorCover`): the largest coverage per column, atomic max; floor pass 2: the trees within 4
    quantization steps of that coverage write their base, the lowest among them. **NOT an exact match**: the passes
    are separately compiled variants whose float math can round a tree's coverage a few bits apart, and with an exact
    match some columns got no floor (radial gaps, a moire changing with every rebake). The LOWEST base of any tree
    reaching the column instead put a cliff-top tree above the layer in its edge columns.
  * A column only the rectangle's **ring** reaches (coverage 0) keeps the lowest base there (atomic max of inverted
    order-preserving bits; 0 = no tree). The ring is needed because the march filters the density bilinearly: a
    filter-reached column without a tree floor fell back to the height map and put the leaked density tens of metres
    off. Written by the splat shader's `TREE_FLOOR_PASS` variant before the splat.
  * Then **SMOOTHED** (`tree_volume_floor_smooth.cs`, "Far floor smoothing" = the tent radius in columns, min 1:
    always dispatched; a rebake setting): a separable masked tent blur, along the angle into `floorCover` (free after
    the floor pass), then along the radius back. A column without a floor keeps none and adds nothing to its
    neighbours. Unsmoothed, the dominant tree's base jumps whole floor steps between neighbouring columns on a slope:
    faint vertical lines and a moire. A tree the smoothed floor no longer fits moves down into the layer through the
    splat's `shift`.
  * Splat and march both measure from it; a column without a tree falls back to `terrainHeightAt`. **Not the height
    map**: its far cascade's ~100 m texels put the ground tens of metres off on mountains, and trees fell out of the
    layer. A tree that would reach past the layer's top (a lower tree set the column's floor) is moved down into it,
    as far as its base allows. The march's under-ground break uses the LOWER of floor and map.
  * The march's PRIMARY sample, `densityAtColumns`, filters per column: the 4 columns around the point, each read at
    its own height above its own floor, blended bilinearly (the hardware filter put a neighbour's crown in at this
    column's height: spikes over every steep floor step). The lighting taps read the hardware filter at a height above
    the sample's SMOOTH floor - `densityAtColumns`' 4 column floors blended bilinearly (each tap's NEAREST column's
    floor made the shading jump at every column edge).
* **The snow** (`farTreeSnow`, snow.inc.glsl; Snow.md): once per ray at the first hit the crown's snow cover - the
  climate's permanent snow or the pack at the hit's temperature, open sky (catch 1; the site map is never read, so its
  samplers are aliased to `u_colour`) - packed as a half with the terrain's sun visibility in ONE register (`firstHit`,
  `packHalf2x16`: no register for it). Each lit step's albedo goes toward the fresh snow's by the cover x "Weather/Snow/Leaf
  snow" (a rock column the full cover), after the faction tint: the voxel crowns' outside rule, every face up.
* **The faction look** (the game's faction map, The faction map in [Terrain.md](Terrain.md)): the march tints each
  lit step's albedo by the map at the step's world x / z (binding 20, written with the set every frame), so the far
  trees agree with the tinted mesh tiers. Not baked into the colour map: the layer changes without a re-bake.
* **Storage:** the march's 3D extinction (1/m) `density` + an RGBA8 colour map (2D: one colour per column) + the floors;
  the bake's `accum` (below). At 3000 x 1500 x 16: density 72 MB, accum 72 MB (a slice count whose layer count is 3 costs as much: the driver allocated
  accum's 3 layers at 12 slices as 4), colour 2 x 18 MB, the bake's 2D R32UI maps
  54 MB (floorBake, floorCover, rockSum: image atomics are 32-bit only; the far type rides in the colour map, below), the
  shown floor 9 MB.
* **THE FLOORS ARE NO FRONT / BACK PAIR:** the bake writes `m_floorBake` (R32UI, an atomic max: `tvFloorEncode`), which
  the hand-over also reads as the new bake's (binding 14); the plain march reads `m_floorShown` (R16UI, binding 7:
  `tvFloorFrontEncode` - 0.2 m steps from -1000 m to ~12100 m, the model's true-scale peaks reach ~10 km; 0 = none, half
  the bytes for its 4 floor loads per sample). The copy stage converts the one into the other (with its first layer),
  while every ray reads the new bake - as it does the density.
* **`density` is R8, sRGB-ENCODED** (`tree_volume.inc.glsl` `TV_DENSITY_R8`): the resolve's sRGB code of extinction /
  `TV_ACCUM_MAX` (4 / m), copied as it is through the image's R8_UNORM view; the march samples its R8_SRGB view
  (MUTABLE_FORMAT; `VkImageViewUsageCreateInfo` sampled only, `m_densitySrgbView`) x `TV_DENSITY_DECODE`. The hardware
  decodes sRGB BEFORE the trilinear filter, so the filtering stays exact and the decode is free; the 8 bits sit where
  the relative steps are small (~2 % at the "Far blob shrink" cut, 0.75 / m); above the max it clamps (~1.6 / m after
  the shrink and the 0.5 scale: opaque within a few metres). Needs R8_SRGB with linear filtering (`volumeDensityR8`, optional in Vulkan);
  without it the density is R16F, decoded by the copy (`tvAccumDecode`). The march stays at 64 registers.
* **Bake** (`tree_volume_splat.cs` → `tree_volume_resolve.cs`): one workgroup per world tree record within the detail
  distance (WORLD TREE RECORDS below), each of its plants splatted with its volume TYPE (`RenderTreeSet::create`
  uploads `TreeVolumeTypeGpu` per type + the types' float
  extinction mip chains — `RenderTreeSet::Type::density`, box-filtered to 1³ on upload). Every texel the tree's box
  touches (+ one texel each way) samples the type volume at the mip matching the texel footprint, at the texel centre
  clamped into the box, × the tree's TENT weight horizontally (per polar axis, one cell wide each way, `tentWeight`)
  and the slice's box overlap vertically, and ADDS it. **The tent is load-bearing:** with the trilinear reconstruction
  it keeps a small tree's blob centred ON the tree whatever the grid's offset; a box-overlap splat put it at the cell
  centre, so every re-bake shifted every blob ("shaking" while flying). The splat ADDS with fixed-point
  `imageAtomicAdd` (crowns overlap → extinction sums). Past 65535 records the dispatch wraps into y. The colour column
  takes the tree type's albedo (last writer wins); a record's BUSHES add extinction but write no colour
  (`g_writeColour`: a small dark bush set the colour of the tall crown above it - far birches in their undergrowth's
  green). Neighbouring trees of two species still take turns at a stand's edge.
* **WORLD TREE RECORDS** (`RecordSource`, TreeRecordPool "WORLD TREE RECORDS"): while record types are set
  (`setTreeRecordTypes(types, chunkSize, worldSeed, volumeSet)`, from TreeSystem's world spawn), EVERY tree of the
  volume comes from the records, near and far. The world set's own pieces are never splatted (its chunk adds / removes
  do not re-bake); without record types there is no volume. **One source**: a chunk entering or leaving the set changes
  nothing in the volume (splatting the set's own chunks plus records for the rest moved the blobs at the swap and
  doubled or dropped chunks for a frame). `TreeRecordTypeGpu` per record type (TreeWorld's name-sorted species, bushes
  too) mirrors `TreeSystem::expandChunk`: the variants as the world set's volume types (max 8), the Scale range,
  `sizeVariation`, a tree's bush types in expandChunk's order (max 8), `bushesPerTree`, `bushRadius`; per variant its
  extinction integral at scale 1; the species' 32-bin height profile at the mean scale, crown radius (scale 1), leaf
  colour. Two regions by the chunk centre's distance from the bake centre against "Far record detail (m)" (a rebake
  setting):
  * **Within it** the splat (all three passes; ONE WORKGROUP PER RECORD: the bake
    picks the detail chunks on the CPU from the table's CPU copy, `TreeRecordPool::tableCpu`, with each chunk's first
    workgroup, `m_bakeDetail`, and a workgroup finds its chunk by a binary search - a workgroup per chunk ran its
    plants in sequence, far too slow): each record EXPANDS exactly as the CPU does - variant, scale, yaw from
    `treeRecordSeed`, its bushes - on its chunk's GROUND grid (`treeRecordGround`: the 17² heights TreeWorld took from
    the generator's own field; `terrainHeightAt` only where the chunk holds none) and runs the per-tree body
    (`splatPiece`) into the world set's volume types. Detailed floors as any tree.
  * **Beyond it** two passes, because every slice x every record of atomics per bake would cost tens of ms:
    * `tree_volume_records.cs`, one workgroup per chunk: each record adds its exact variant's mass x its exact scale² x
      weight / the column's area into a 2D R32UI image (`m_floorCover`'s memory - the floor passes and the smoothing
      are done with it; the stage zeroes it at its first frame - fixed point `TV_AMOUNT_SCALE`) over a TENT as wide as
      its crown (at least a cell each way, at most 8 texels; per-axis weights normalized, so the tree adds its whole
      mass - a point splat made pillars where a column is smaller than a crown); its nearest column takes its TYPE and
      COLOUR by ONE `imageAtomicMin(type << 24 | rgb)` on the back colour map's R32UI view (MUTABLE_FORMAT,
      `m_colourTypeView`; `tree_volume.inc.glsl` `tvColourType`, 255 = none: the clear's alpha 1): the LOWEST record
      type wins - a tree's before a rock's - WITH its own colour, the same every bake (as "last writer wins" the colour
      took turns between two species at a stand's edge). A rock writes the clear colour's rgb (`TV_CLEAR_RGB`). The
      resolve's column pass sets the alpha back (1, or 1 - the rock fraction). No own type map (18 MB); at most 254
      record types. No bushes.
    * `tree_volume_far.cs`, one thread per column: a column with mass, or next to one (the march's floor ring), that no
      tree floored gets the GROUND under its centre (its chunk's grid, `terrainHeightAt` where none); then mass x the
      type's profile (its mean over each slice) into the accumulation. A column without a type takes a neighbour's,
      else the first type with mass.
  * Record table changes re-bake (marked at most every 30 frames), but **only once the camera has nearly stopped** (smoothed
    horizontal speed < 2 m/s) or after 10 s (`updateBake`): while flying, a ring step's chunks arrive over frames, and the
    late ones re-baked right after the moved bake's swap - two hand-overs per move, the volume shimmering twice. The next
    moved bake takes them in (it snapshots the whole table). `farTreesActive` is true with record types alone.
* **ROCKS** (Procedural's world rocks): rock records are record types like trees' and go through the same passes. A
  rock type is a **SOLID** (`RenderTreeSet::Type::solid` -> the volume type's `albedo.w` = 0; `TreeRecordTypeGpu::albedo.w`
  = 0): its grid is OCCUPANCY (0..1), and its extinction is **"Far rock extinction (1/m)"** (a rebake setting - before
  the blob shrink) at ANY size - a crown's extinction thins with its scale (`/ scale`: its leaves
  spread over a larger volume), a rock's does not. So the far mass of a rock record is its occupied volume x scale^3 x
  that (a tree's: x scale^2).
  * **DEAD WOOD** (`solidOwnColour` -> `albedo.w` = 0.5, the record type's too): a solid's extinction and mass, but a
    TREE's colour write (its own albedo: its bark texture's mean) and no rock sum - the shaders test `w < 0.75`
    (solid) and `w < 0.25` (the climate's bedrock).
  * A rock writes NO colour: it adds its share to **`m_rockSum`** (R32UI 2D, cleared per bake), in the accumulation's
    units summed over the slices - the detail splat its voxel amounts, the far records pass mass / area / the slice
    height. **The resolve** (its column pass) turns it into the column's ROCK FRACTION (the sum / the column's
    accumulation over the slices) and mixes the CLIMATE'S BEDROCK into the colour by it: the terrain's rock splat
    materials' mean colours - each diffuse texture's smallest mip (binding 7, `ROCK_TEXTURES` = 8 combined samplers,
    a sampler with no LOD clamp; `RecordParams::rockTextures`, filled by Renderer from `TerrainResources`, the
    fallback diffuse past `numRock`) - weighted by their climate boxes at the column's climate (`terrainClimateAt` +
    the lapse at the column's floor), over EVERY rock entry. **The colour map's ALPHA is 1 - the rock fraction** (the
    clear and every tree write keep 1).
  * **The march**: by that fraction the sun term loses its phase ("Far forward scatter": a surface does not glow
    backlit) and takes the full N.L ("Far normal strength" toward 1).
  * A rock mesh leaves the main pass at the same distance as a tree (see "Hand-over" below).
* **THE BAKE IS SPREAD OVER FRAMES** ("Far bake frames"; in one frame the world records cost several ms of GPU per
  bake): `startBake` SNAPSHOTS what it reads that can change before it ends - the record table
  and the chunk map (copied into the bake's own host-visible buffers), the detail chunks - and the record pool keeps
  every chunk it saw alive until NUM_FRAMES_IN_FLIGHT frames after it ends (`bakeHoldSince` ->
  `TreeRecordPool::update`). `stepBake` runs one share per frame, EVERY stage that grows with the resolution or the
  tree count spread over its part of "Far bake frames" (`setBakeBudgets`):
  * the CLEAR ~1/8: the 2D images whole at its first frame (small), the 3D accumulation a slice range per frame
    (`tree_volume_clear.cs` - `vkCmdClearColorImage` clears a 3D image whole);
  * the three SPLAT passes (floor coverage, floor, splat) together ~1/2: each walks the detail records within the
    frame's budget (`SplatPush::wgOffset`);
  * the smoothing (2D, a frame); the RECORDS' MASS ~1/8 in chunk ranges (`RecordsPC::chunkOffset`); the FAR COLUMNS
    ~1/4 in radial-row ranges of whole 8-row groups (`FarPC::rowOffset`);
  * the RESOLVE ~1/8, IN PLACE: the column pass (the rock colour; it sums each column's fixed-point slices, so it runs
    first, `ResolvePC::columnPass`; the rock sum has its own scale, `TV_ROCK_SCALE` = 1024), then texel-layer ranges turn
    the sums into the extinctions' sRGB CODES in `accum` itself (`tvAccumEncode`, four per texel - below); then the
    max-floor grid (2D, a frame);
  * **`accum` PACKS FOUR SLICES PER TEXEL, INTERLEAVED** (`tree_volume.inc.glsl` `tvAccumAdd`, `TV_ACCUM_ADD_FUNCTION`):
    R32UI, L = `(slices + 3) / 4` layers (`m_accumDepth`), slice s in layer s % L, byte s / L (72 MB at 3000 x 1500 x 16).
    Image atomics are 32-bit only, so the four 8-bit fixed-point bytes (x `TV_ACCUM_SCALE` = 255 / `TV_ACCUM_MAX`: a step
    is 1/64 per metre) share one `imageAtomicAdd`. **The step sets how much a REBAKE changes:** the polar grid moves
    with the bake centre, so every rebake samples every tree into other texels, and each texel's rounding moves by up to
    a step. At `TV_ACCUM_MAX` 16 (1/16 per metre: 0.5-1 optical depth per far cell after the scale) every hand-over
    visibly changed all trees at once. A sum is the texel's MEAN extinction (each add weighted by the tree's
    cover of the texel: trees side by side in one cell share it by area; only crowns / rocks occupying the same space add
    fully). Two rules make 8 bits work:
    * **STOCHASTIC ROUNDING** (`tvDither`, a hash of the texel, the slice and the tree / row): a rounded small add (a
      tent's edge, a thin overlap) was lost; dithered, the sum stays right on average.
    * **SATURATING, by a COMPARE-SWAP loop:** each add raises its byte by min(amount, 255 - byte), so nothing ever
      carries into the next byte (the slice L layers up) and the sum clamps at `TV_ACCUM_MAX` exactly; a full byte returns
      without an atomic. Tried: a plain `imageAtomicAdd`, then on an overflow taking the carry back out and ORing the
      byte to 255 - not exact under concurrency (the OR is no add; a racing undo borrowed from the slice above), and
      dense crowns grew stacks of dots above them.
    The clear, the resolve and the copy walk the layers;
  * the HAND-OVER CROSS-FADE ("Far swap time (s)", REAL time - Time's unpaused clock, `handoverFade`; no GPU work of
    its own, so a time and not frames): the march's `TREE_HANDOVER` variant binds BOTH bakes - the new one through
    `accum`'s RGBA8_SRGB views (MUTABLE_FORMAT, sampled only: `m_accumFloatView` + `m_accumChannelViews`, channels 1-3
    SWIZZLED into R - `accumChannel` reads ONE value; a vec4 fetch with a dynamic channel index cost the variant 64 -> 71
    registers). **Channel 3 is the view's ALPHA, which an sRGB format never decodes:** `accumChannel` decodes it itself
    (read raw, the top quarter of the slices was ~2x too dense, and every hand-over grew the crowns upward until the swap). The hardware decodes and filters across the columns AND, the slices being interleaved, between a slice
    and the next one of the same channel: one fetch (`densityTexelNew`); only the pair that crosses into the next
    channel (layer L - 1 -> 0) takes two. Bindings 13-19 with the back floor / colour / max floor) - and per RAY a dither picks one: the new bake when the ray's FIXED, WORLD-ANCHORED threshold (`handoverPicksNew`: `tvDither` of the 6 m world cell of the scene point behind
    the ray, or of the 0.004 rad direction cell against the sky; a per-pixel threshold swam over the trees with every camera
    motion, and IGN's gradient swept the dissolve over the screen in horizontal lines) is under the UBO's fade
    (`u_foliage_handoverFade`, `handoverUbo`): a STATIC DISSOLVE, each world cell switches once. Tried: the noise stepped by
    the golden ratio per frame for TAA to average into a blend - under the 1-of-2 checkerboard a pixel takes a new pick
    only every second frame and shows a copy in between, and the noise never settled within the fade. A per-ray pick, not
    a per-sample density mix (that keeps a dense crown opaque until late in the fade). The whole ray follows its pick -
    the ring, the skip, the ahead-break - so the variant costs what the normal march does. The variant is used from the
    frame AFTER the hand-over began (that frame's UBO was built
    before the stage changed);
  * the COPY ~1/8: at fraction 1 `tree_volume_copy.cs` writes `accum` into `density` (encoded, above) in slice ranges and the
    bake floor into the shown one - nothing reads either then - and the SWAP follows. **No cross-fade** (`BakeJob::crossFade` false) for the first bake (nothing
    shown yet) and after a volume GEOMETRY change (`sameGeometry`: start, rebake distance, end, height, resolutions -
    the march reads both bakes through the SHOWN bake's ring and layer, so the new one would sample at the wrong
    radius / height): the copy then runs whole in ONE frame and the swap follows in it.
  * The bake writes the BACK `colour` / max floor (two of each), `accum` and the bake floor; the march reads the FRONT
    ones, `density` and the shown floor until the hand-over. No second density or floor: `accum` and the bake floor hold
    the new ones. **A new bake starts only
    NUM_FRAMES_IN_FLIGHT frames after the last swap OR DROP** (`m_bakeStartFrame`: the snapshots are rewritten - a
    dropped bake's dispatches may still be in flight, and a grown snapshot buffer is re-created - and after a swap the
    old front, the new back, may still be read). `markDirty` re-bakes after a running bake; `invalidate` (a set
    destroyed, the record types or the pool replaced) drops it and a geometry setting change drops it too - **except
    during the hand-over / copy** (the march already shows part of it: it finishes, and the next bake follows).
  * **The volume lags the camera by the bake's length plus "Far swap time"**: no gap shows while speed x lag < 30 m +
    "Far overlap" (the voxel trees cover the ring's hole up to there; "Far rebake distance" cancels out). The bake's part
    is in frames, so it grows in seconds at a low frame rate. **BAKE AHEAD** ("Far bake ahead", on) cancels it at a
    steady speed: `trackCamera` keeps the camera's horizontal velocity (real time, ~0.25 s smoothing; a jump past
    3000 m/s resets it), `bakeLead` = that x the LAST bake's real start -> swap time (`m_bakeDurationSec`), capped at
    "Far rebake distance" + 30 m. Both the re-bake test and the new bake's centre use camera + lead - where the camera
    will be at the swap. A wrong guess (a stop, a turn) is bounded by the cap, and the test (camera + 0 lead then)
    re-bakes at once. Without it: lower "Far bake frames" / "Far swap time" if a gap shows at the hand-over.
  * GPU scope: "Far tree bake" (`updateBake` + `recordBake`).
* **The ring's inner radius is a FIXED "Far start" − "Far rebake distance" − 30 m** (horizontal), around the BAKE
  centre: the camera may move a rebake distance before the next bake, and the ring must still hold every tree past the
  hand-over.
* **The hand-over follows the camera's HEIGHT** (`Renderer::farTreesStart`): `sqrt(start² + h²)`, h = the camera's
  height above the ground under it (`setCameraGround`, fed by TerrainStreamer from the terrain sampler; the baked sea
  level while unset) — the 3D distance of a ground tree at horizontal `start`. The tree cull's volume start
  (`u_present_treeVolumeStart`, + overlap) and the march's start both use it, so from the air the hand-over stays at
  horizontal "Far start", where the ring begins (with the 3D `start` alone, the trees vanished under a high camera
  with no volume there). **Tried and dropped:** shrinking the RING with the height instead (`sqrt(start² − h²)`) - it
  spread the log mapping's radial texels and smeared the crowns into stripes, also with an asinh mapping.
* **The ray** is `vol_apply`'s `fogRay`: `u_rayFromNdc`, from `u_mvp`'s x / y / w rows (**not `u_invMvp`**, whose
  float32 error re-rolls every frame — kilometres out it moved the blobs) through this frame's TAA-JITTERED sub-pixel
  position, as every raster pass samples (an unjittered ray had TAA un-jitter content that never was jittered); the
  scene distance from `viewRelFromDepth` at the jittered uv.
* **The canopy's colour and sky light:** the leaf colour (linear, as `meanLeafAlbedo` decoded it, or the species'
  `Color Far`, then x its `Billboard FarAlbedoScale` - Procedural Trees.md; LINEAR in an RGBA8
  UNORM image) is mixed toward its Rec. 709 luminance by "Far saturation scale" (0.8; 0 grey .. 1 as baked .. 2). The SKY term is the real sky: pi x the cosine-weighted mean radiance
  of GI's sky map (binding 10, layer GI - the clouds included) over 5 taps (the zenith 0.4, a ring 45° down 4 x 0.15:
  one cloud overhead does not set it alone), baked once per frame by the sky-map bake into `SKY_MAP_TREE_SKY_TEXEL`
  (one `texelFetch` per ray), + the SKY RADIANCE delta light from straight up (`u_sky_radiance`, "Sky/Sun/Sky Radiance":
  the sky map holds only its atmosphere-scattered part, the lit surfaces take the direct part through the GI probes'
  projection - on an upward surface its irradiance is `u_sky_radiance` itself), x "Far ambient" (0.7; 1 = physical). The sky
  map is baked in the GI stage, before "Far trees".
* **March** (`tree_volume_march.cs`, full res, every pixel): from "Far start" (camera distance; at least the ring's
  entry, exact circle roots; a vertical ray never enters) to the scene surface or "Far end", at most "Far max steps".
  * "Far blob shrink" (0.75, 1/m) comes off the baked extinction, so a blob shrinks toward its
    dense core. Steps of one cell × "Far step scale" (so they grow like the cells) × (r / "Far start") ^ "Far step
    distance exponent" (`farStepScaleAt`; 0.8 / 0.4 - 0 = off: > 0 makes them finer near the start and coarser far
    out; from the step's radial uv, which already holds log(r): one exp2 per step, none at exponent 0), each capped so its VERTICAL travel stays <= "Far height" (`layerStepT`: one sample at least through the layer - a steep ray
    from high up crossed the 30 m layer in ~1 cell of its length; a shallow ray never
    reaches the cap; the max-floor skip and the jump above the layer are not capped, so the empty air stays fast), the WHOLE ray shifted by a
    per-pixel, per-frame fraction of its first step (TAA averages it — jittering only the first sample left the rest
    on a grid sliding with the camera, and the blobs shimmered) - as the FIRST STEP'S LENGTH: the first sample stays
    exactly at "Far start" and covers that partial step (skipping it moved the volume's front edge by up to a step per
    pixel per frame: crowns across the start cut at a random depth - noise, worse with the pixel skip), the height gap
    above the volume's top.
  * Per lit sample: `albedo / π ×` (the sun × the Henyey-Greenstein phase ("Far forward scatter" 0.35; a
    rock takes none) × its transmittance through the crown (3 taps out to 14 m, × "Far self shadow" 0.5) × the terrain's
    sun visibility (`terrainSunVisibility`, once per ray at the first hit, from the hit's height above its tree floor
    put on the height MAP's ground there - from the hit itself a crown in a valley started under the map's coarse,
    concave-overshooting surface and lost all sun: black patches along valleys, changing with "Data map range") × the cloud shadow
    (`cloudSunTransmittanceBilinear`, binding 11) × the N·L blend + the SKY term above) + `u_ambientColor`.
  * **THE TRANSMISSION** ("Far transmission" 0.35): ADDED to that - the sun × the strength, the same from every side,
    no N·L (it lights the far side), with no self-shadow of the crown,
    × the terrain / cloud shadow, in the leaves' colour; rocks take none.
  * "Far normal strength" (0.7): the sun term toward `max(N·L, 0)` with N = −∇density by forward differences (3 more taps
    per lit step). A crown-scale gradient blended into it was tried and removed: not worth its 3 taps.
  * Tried, each dropped (its tweak stood at the value that turns it off): a scale on the baked extinction, on the sun
    term and on the leaf colour; more than one sample through the layer for a steep ray; a sky term darker toward the
    ground; a forward-only phase lobe on the transmission; an interior darkening from 6 density taps around the sample.
  * **The volume FADES IN over "Far overlap" ON THE RESULT - of the BAND only:** the ray accumulates two segments
    split at the fade end ("Far start" + "Far overlap"), the band fades as a whole by its own weighted mean distance,
    and the segment behind it composites under it unfaded (an opaque band skips to the fade end unless it is already
    fully in). Fading each sample's DENSITY thinned a blob's front and a half-faded tree read too dark; ONE fade for
    the whole ray let a band tree's blob fade out the far trees behind it (a sky-coloured outline along the near trees'
    silhouettes).
  * Ends at transmittance 0.01. Out: in-scatter + transmittance (RGBA16F) and the transmittance-weighted mean distance
    (R16F, m); the temporal variant instead writes log2 distances in `cloud_temporal`'s format (RGBA16F: x = the first
    tree, y = the mean, z = the march limit).
* **March cost rules** (the march is 64 registers, no spill, every variant - keep it there):
  * ONE polar lookup (`polarUv`: atan + log) per step, shared by the cell size, the floor and the primary sample; the
    lighting taps take their uv to FIRST ORDER around the sample's (`polarJ`, d uv / d xz - the taps lie within ~10 m
    of a sample >= ~400 m out, < ~0.1 texel off); a purely vertical tap keeps the sample's column outright
    (`densityAbove`: no lookup, no floor read); the height map only above the layer (the skip) or deeper than half a
    layer under the floor (the break); the phase, the sun / sky factors and the slice height per ray; the pixel-skip
    block loops unrolled with arithmetic schedule / neighbour offsets (arrays indexed at run time sat in local memory).
  * **A column WITHOUT a floor** inside the layer takes no sample and steps at least a whole cell: the splat floors
    every footprint plus one ring, so such a column lies 2+ columns from any density and all 4 `densityAtColumns` taps
    would read 0 (exact - **keep the ring if the floor pass changes**). It sits in the step formula and the sample's
    `hasFloor ?` - as a branch of its own it cost the march 8 registers.
  * A segment's distance weights are not summed - `sum(T x alpha)` telescopes to `1 - T`, so the weighted mean is
    `distSum / (1 - T)` (an opaque segment normalises its sum before its T is zeroed).
  * ONE `marchAt` call site (two inlined copies raise every warp's register count).
* **THE MAX-FLOOR SKIP** (`tree_volume_floor_max.cs`, the bake's last step - after the far columns, the last floor
  writes): the BACK floor -> the highest floor per block of `TV_FLOOR_MAX_BLOCK`² (16²) columns (R32F `m_floorBlock`),
  then that DILATED by one block each way (the angle wraps; past the ring's ends nothing) into `m_floorMax[back]`
  (front / back like the floor; march binding 12). A column without a floor counts as `TV_FLOOR_MAX_NONE` - it holds
  no density.
  * In the march, a point higher than its block's value + "Far height" lies above every tree within one block in
    every direction, at least `r x skipReach` away (`min(sin(16 x 2pi / angularRes), 1 - exp(-16 x logSpan /
    radialRes))`: the block's tangential width as a chord, or the inner neighbour block's radial depth), so the ray
    steps that far (a descending ray at most down to that height) before the floor read - only when that beats the
    regular step (`skip > cell`). Exact (it never steps over density).
  * The grid is RG32F: y = **AHEAD**, the highest floor of the block's row and every row farther out within
    `TV_FLOOR_AHEAD_SECTORS` (4) blocks each way - a RISING ray above it + "Far height" ENDS. Valid while the ray moves
    outward (`dot(rel, dir.xz) >= 0`: past its closest approach to the bake centre, r only grows) and its polar angle
    cannot leave those sectors: from radius r a straight ray turns by at most asin(d / r), d <= the camera's distance
    from the centre, so the test needs `d < r x sin(4 blocks)`.
* The march runs in the post-scene compute group (`marchPrepare` + `recordMarchPhase`; see "Barriers and overlap"
  ([CONTEXT.md](CONTEXT.md))) - its own scope "Far trees" only with "Renderer/Overlap compute" off.
* **The temporal pass runs only with "Far half res"** (off by default — **and off costs NOTHING**: the plain march
  variant writes the slot's result (R16F linear distance) directly with the original barriers, the temporal images are
  freed and the temporal pipelines are compiled only at their first use). On:
  the `TREE_TEMPORAL_OUT` march variant writes a raw pair (log2 distances), then `cloud_temporal.cs.glsl`'s
  **`TREE_TEMPORAL` instance** (it also writes the R16F distance the fog apply reads) — the
  CLOUDS' pass, shared rather than copied: no wind, and **NO HISTORY BLEND** (its weight is the constant 0 in that
  instance: the pass only RECONSTRUCTS the pixels the march skipped). A history blend was tried and dropped: the
  full-res march is stable without it.
* **"Far pixel skip"** (Off / **1 of 2 (checkerboard), the default** / 1 of 4) **needs no pass on its own**: one
  thread per BLOCK - a horizontal pair, the marched pixel alternating per frame and row, or a 2x2 block, the marched
  pixel cycling through it over 4 frames - marches ONE pixel: the first of its schedule whose surface lies FARTHER than
  "Far start" (a nearer pixel's result is exactly "no trees", so it is written directly; a block with no far pixel
  marches nothing). Marching the scheduled pixel blindly left the alpha-tested fringe of a near crown only leaf-side
  copies - a bare-sky speckle.
  * The march writes into the persistent **latest-march images** (`m_latest` / `m_latestDepth`, bindings 8 / 9: render
    size, not per slot - a skipped pixel was last marched up to 3 frames ago; only while the plain path skips), and
    COPIES the block's other pixels from them - 1 to 3 frames late under camera motion (no reprojection). That lag,
    with a coarse step, showed as a "rolling shutter" in the first ~100 m past "Far start" while moving; finer steps
    there ("Far step distance exponent") hide it. Tried and dropped: a reprojected copy (the pixel's trees' distance
    back through `u_reprojClip`, read from last frame's marched pixel there - it did not remove the effect, two more
    loads per copied pixel), and marching every pixel of the blocks near the start (dropped for the exponent). A RESTART
    (the first frame, a resize, a mode change, a frame without the plain skip: `m_lastPlainMarchFrame` /
    `m_lastSkipMode`) clears them to "no trees, distance 0", which fails every copy test.
  * **The copy must fit THIS frame's surface** (`copyFits`): the TAA jitter moves silhouettes by up to a pixel per
    frame. With trees (T < 0.999) the surface must lie behind their mean distance (×0.7); without, not farther than
    last frame's march reached (×1.5) - so the plain variant stores, for a tree-less pixel, its march LIMIT as the
    distance (the scene distance, sky = 65000 m; the composites read the distance only where trees are). The wide
    tolerances keep the TAA jitter on grazing terrain from counting as a border.
  * **A failed test never marches** (a second march stalls the whole warp - the checkerboard then cost MORE than
    off): trees in front of a nearer surface → "no trees" (exact); a surface farther than that march reached → MORE
    DONORS through the same test: the block's marched pixel (this frame), then the 4 direct neighbours' latest marches,
    and only if none fits the marched pixel anyway. The barrier before the march also orders last frame's
    latest-image writes (and a restart's clear) before this frame's reads.
  * Tried and dropped: copying this frame's NEIGHBOUR (a bright outline at every silhouette), marching the pair at
    depth edges (a warp with one edge pixel paid the double march), the previous SLOT as the copy source (one frame
    only).
  * Under the temporal path the pass reconstructs instead, and 1 of 4 runs as 1 of 2 (the pass knows the checkerboard
    only).
  * **The scale and the pixel skip are BAKED** (`TREE_MARCH_SCALE` / `TREE_MARCH_SKIP` in the march,
    `TREE_TEMPORAL_SCALE` / `TREE_TEMPORAL_CHECKER` in the temporal pass), so the dead paths and their registers go:
    `prepare()` rebuilds a variant when its define set changes (one GPU drain per toggle; a failed rebuild keeps the
    old one), and `record()` dispatches by the BAKED values (`m_plainBakedSkip`, `m_temporalBakedScale` / `Checker`),
    never by the live settings. The march's push block is full (128 B).
* **"Far half res"** (off) - or the blend - runs the temporal path (`FarTreeParams::temporalPath`): the march at the
  temporal images' SCALE (2 = one ray per 2x2 block, its centre, to the block's FARTHEST surface) and/or this frame's
  checker parity only (the dispatch covers half the columns, as `cloud_march`). The temporal pass takes the scale, the
  checkerboard, the far end (the unmarched pixels' limit) and whether to write the R16F distance as push constants -
  the clouds keep their baked / UBO values through the same `TT_*` macros. The march's stored LIMIT is `min(scene
  distance, Far end)`, the rule the pass applies to an unmarched pixel. At half res the history colour is a half-res
  image per slot, and **`tree_volume_upsample.cs`** (`cloud_upsample`'s depth-aware 2x2 rules, copied) writes the
  slot's full-res pair, so the three composites read the same images in every mode. A far crown is ~1.5 px at 10 km:
  half res softens it.
* **Apply — FOG OFF:** without clouds, the "Far trees apply" scene stage: `colour + scene × T`. **With clouds, the cloud
  apply composites the trees itself** (`cloud_apply.fs`, bindings 4 / 5) - the two layers front to back by distance,
  `vol_apply`'s layering without the fog - and the tree stage is skipped (composited separately, clouds between the
  trees and the terrain drew over the trees: the volume writes no depth).
  **FOG ON: the fog apply composites the trees itself** (`vol_apply.fs`, bindings 9 / 10; `u_foliage_farMarched` = it
  marched this frame — the fog apply is a cached secondary, so the flag rides the UBO), at the march's
  transmittance-weighted MEAN DISTANCE (`exp2` of the distances' y): fog laid over the finished trees fogged them at the
  scene depth — the terrain BEHIND them — and they read much hazier than the voxel trees beside them. Trees and clouds
  are two layers composed front to back by distance (the cloud formula per layer). The force fields draw after
  every one of these applies (the last scene stages), so a far tree never covers a bubble.
* **Hand-over:** the tree cull gets `u_present_treeVolumeStart` = `farTreesStart()` + "Far overlap": a tree whose CENTRE
  lies past it drops its mesh AND its voxels from MAIN (the shadow billboard stays the shadow caster). Over the overlap
  band both draw while the volume fades in — an overlap, not a seam; the voxel trees switch off at its end (a dithered
  fade-out over the band was tried and removed). A type WITHOUT a far representation (a rock) drops its mesh at the
  same distance (`treeCullMainPiece`); its mesh stays the shadow caster.
* Open: per-tree species colour beyond "last writer wins".
