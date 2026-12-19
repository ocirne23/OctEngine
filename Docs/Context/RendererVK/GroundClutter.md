# Ground clutter rendering (`ClutterPipeline`)

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

The GPU side of the ground clutter: pebbles, fallen branches, mushrooms, cacti and flowers (ferns, reeds, grains, weeds), placed on the GPU every
frame - no CPU memory per object, no CPU work per frame but the clutter frame's header. Desktop only (as the grass).

**Code:** `ClutterPipeline` (`Code/RendererVK/Private/Pipeline/ClutterPipeline.ixx` / `Code/RendererVK/Private/Pipeline/ClutterPipeline.cpp`), `Assets/Shaders/Clutter/*`
(`clutter_cull` / `_prefix` / `_scatter.cs`, `clutter.vs/fs`, `clutter_flower.vs/fs`, `clutter.inc`), `Terrain/cactus.inc.glsl`;
`uploadClutterFrame` (`Code/RendererVK/Private/RendererScene.cpp`); tweaks "Clutter" (`ClutterSettings`).

**See also:**
* [Procedural Clutter.md](../Procedural/Clutter.md) - the types, the `.clutter` grammar, the meshes and the FOREST FLOOR MAP.
* [Grass.md](Grass.md) - the ground table, the wind code and the density logic it shares. [GrassShading.md](GrassShading.md) - the near grass
  cascade. [Snow.md](Snow.md) - the snow on the clutter.

## The model: ranked points per patch (`clutter_cull.cs.glsl`)

A grid of PATCHES ("Patch size (m)", 4 m) around the camera (`uploadClutterFrame`: capped to `CLUTTER_MAX_PATCHES` = 80^2, so
the range is at most ~156 m at 4 m), ONE WORKGROUP PER PATCH, ONE THREAD PER RANK (`CLUTTER_CANDIDATES` = 256: at most
16 / m^2 per type at 4 m patches; 128 capped the dense flowers).

* Per clutter TYPE (a `.clutter` Placement block), rank k stands at the k-th point of an R2 sequence over the patch (offset per
  patch and type), JITTERED by "Position jitter" (1) x the point spacing at the type's densest (`1 / sqrt(bound x patch
  area)`; the bare R2 points read as planted rows), and is KEPT where `k + 0.5 < density x Density scale x patch area x range
  fade` - the grass's ranked prefix: a thinning density removes objects evenly, and one near the threshold shrinks
  into the ground over "Grow band" (no pops).
* Types are INDEPENDENT lists (no type swaps for another as the camera moves; two can overlap).
* A rank past the type's bound (`ClutterTypeGpu::bound.x`: every term at its largest) never tests. **The CLIMATE fit is tested
  FIRST**, against that same bound x the fit: it needs two of the grid's measures, and a type outside its climate keeps
  almost no rank - those candidates take no other grid value and no floor-map fetch (the cull 0.18 -> 0.17 ms in a temperate
  forest).
* **The patch's setup is in two stages**: the grid's 25 HEIGHTS first (`clutterCornerHeight`), the patch's view test on their
  box, and only for a patch that passes the grid's terrain measures (`clutterCorner`: the climate walk of `terrainLayers`) -
  most of the grid around the camera is outside the view. The whole cull is ~0.19 ms; with trees over it, the clutter's draws
  are 0.17 ms more.

## The density

The density of a type at a point = Density x the climate fit (1 inside the ideal box, a Gaussian outside, as a tree's) x per
term `mix(a, b, measure)`:
* the terrain's GRASS cover, CRAG (bedrock), BEACH - a 5 x 5 grid over the patch (every 1 m at 4 m patches)
  computed by threads 0..24 into shared memory (the grass cull's `terrainLayers` feed), bilinear per candidate; the 4
  corners alone aliased the bedrock's small-scale noise into grid-aligned diamonds;
* the GRASS measure is the blades' own density: that cover x the canopy thinning; a flower also SHRINKS with the cover as a
  blade does (`grassCoverSize`, "Grass/Cover/Size by cover");
* the climate's humidity (WET), and the FOREST FLOOR MAP's CANOPY, TRUNK and ROCK proximity (the clutter frame at
  binding 4, `clutterFloorAt`, bilinear);
* x (1 - snow) x (1 - occupied) - `smoothstep(0.15, 0.35)` of the bilinear channel: a trunk's or a rock's 0.5 and a ground cover's
  1 (a road, a building) both remove it; x its cluster noise (`Cluster`) and fairy rings (`Ring`); 0 above `Slope` (the drawn
  mesh's facet under it) or below `Altitude` above the water.

## A kept object, its record (`ClutterInstanceGpu`)

* Its scale (x the grow factor), a yaw then the turn to the ground's normal by `Align` (flowers stay upright).
* ON THE DRAWN GROUND - the chunk mesh + the TESSELLATED RELIEF there (`clutterRelief`: the TES's own displacement - layers,
  fade, slope gate, depth, height mip - from the splat height maps through the bindless array at binding 11; over a rigid
  object's footprint the height lies between the mean and the lowest of 5 taps; without it the objects floated over the
  relief's hollows) -, sunk by `Sink` x its height.
* A sphere test against the frustum (or within the near grass cascade's caster reach - an object just off screen still casts).
* The LOD by its projected size ("LOD 1 size" / "LOD 2 size", radius / distance) - flowers by distance
  ("Flower LOD 1/2 distance (m)").
* The record (`ClutterInstanceGpu`, 48 B: position + scale, the quaternion in halves, type / variant / LOD / its snow (6 bits,
  "The snow on the clutter" in [Snow.md](Snow.md)) / kind, a hash, and the LOOK: both colours as rgba8 of their square root,
  the flower's stem / head / petals / open angle) goes to a flat array with a BUCKET key.

## The buckets: cull, prefix, scatter

One per (mesh, LOD), the flowers' first. Three dispatches in the "Clutter cull" secondary:
1. the CULL (atomic bucket counts + bucket-local indices);
2. the PREFIX (`clutter_prefix.cs.glsl`, ONE 1024-thread workgroup: an exclusive scan of the counts, one
   `VkDrawIndexedIndirectCommand` per bucket with `firstInstance` = its range, and the rigid draw COUNT);
3. the SCATTER (`clutter_scatter.cs.glsl`: each record to its bucket's range).

At most `CLUTTER_MAX_INSTANCES` = 131072 objects per frame.

## The draws (`StaticMeshGraphicsPipeline`)

With the grass: the main layout, so the lit core's set binds; after the grass, before the film.

* The RIGID meshes (`clutter.vs/fs.glsl`; `drawIndexedIndirectCount` over the (mesh, LOD) buckets: the meshes' own vertex /
  index buffers, `ClutterVertexGpu` at binding 0, the record instance-rate at binding 1).
* The FLOWERS (`clutter_flower.vs/fs.glsl`; `drawIndexedIndirect` of the `CLUTTER_FLOWER_BUCKETS` = 12 flower buckets -
  (textured, topology, LOD) - over the flower topology index buffer, the record at binding 0, no vertex buffer: the 6
  untextured buckets through the flower pipeline, the 6 textured ones through the TEXTURED FLOWER pipeline - the same shaders
  with `CLUTTER_TEXTURED` on the FS, the only one with a discard).
* Two-sided, the opaque family, `LIT_NO_RTAO` (not in the TLAS; no RT, no GI of their own), the near grass cascade received;
  the flowers write motion.

## The rigid objects

### The rigid material per kind

* PEBBLE - the climate's BEDROCK (the splat's rock entries, the top climate pick, triplanar at 4 x the rocks' uv scale) x the
  type's colour.
* BRANCH - bark with streaks along the wood (part 0), end grain (part 1).
* MUSHROOM - the cap (part 1) with optional SPOTS, the stem (0) and the gills (2).
* CACTUS - the skin (Color) with AREOLES (`cactusSkin`, `cactus.inc.glsl`: felt pads and spines in Color2, as the rocks'
  cactus - see "The rock material" in [TerrainMaterial.md](TerrainMaterial.md)) on a ribbed body's crests (part 0: the uv's
  (cos, sin) around x the rib count in uv.w, along in uv.z) or over a pad (part 1: the uv's lattice).

The vertex AO, and "Contact darkening" over "Contact height (m)" at the foot.

### The rigid interface shares its slots between the kinds

`clutter.vs.glsl`; 20 components on triangles of a few pixels: `fields.zw` = a pebble's temperature + humidity (only a pebble
fetches the climate) or a mushroom's local x, y (the cap's spots; its z in `uv.z`); `uv` = the other kinds' pattern
coordinates; one flat word holds the kind, the part and the object's height (a half). The world position AND the
camera-relative one stay interpolated (the lit core holds a rebuilt world position across its light loop; the bark bump's
derivatives need the relative one).

## The flowers (`clutter_flower.vs.glsl`)

The STEM is a grass blade - the same Bezier, lean and wind (`grass_wind.inc.glsl`), so a flower sways exactly as the grass
around it; motion vectors from last frame's time.

* **The HEAD** sits at the tip in a frame along the stem's upper chord: RADIAL (petals around a centre disc, tilted up by
  `Open`), SPIKE (florets spiralling up the top of the stem), UMBEL (small flat florets over a disc), BELL (florets
  hanging from the arching top), and the plants of the same path - REED, TUFT, GRAIN (a tuft of stalks with ears and
  awns), FERN (saw-toothed fronds), ROSETTE / LEAFY (weeds; `flowerLeaf`: a two-quad leaf) - see `.clutter` in
  [Procedural Clutter.md](../Procedural/Clutter.md).
* **The topology per LOD:** the stem's strip (4 / 2 / 1 segments) + `CLUTTER_FLOWER_PETALS` (16 / 8 / 4) petal quads +
  a centre quad; a slot past the flower's petal count collapses (no area), fewer slots than petals widen them. TWO
  TOPOLOGIES (`clutterFlowerTopology`): 0 for every head but the fern, 1 = the LARGE one
  (`CLUTTER_FLOWER_BIG_PETALS` 32 / 18 / 8) for a fern's fronds - in one shared topology every flower would run the
  VS for 32 slots.
* **The FS:** the grass's root -> tip colours on the stem, the type's colours on the petals and the centre,
  transmission ("Clutter/Look/Flower transmission"). Its normal is turned to the VIEWER by N.V (the VS normal is one
  face, bent, not tied to the winding - a gl_FrontFacing flip left cards facing away, N.V = 0, and the sun's GGX lit
  them very bright), then bent toward V up to the foliage's min N.V (`u_foliage_minNoV`), as the edge-on leaves.

### Textured flowers

Ferns, radial petals, grain ears, umbel / spike / bell florets: a flower type's texture is a bindless `u_textures` slot
(`RenderTexture::create`: RGBA8 sRGB with the caller's mip chain, no material). Its index + 1 rides `ClutterTypeGpu::terms5.y`
(0 = none); the cull copies it into the record's `data.x` (a flower has no quaternion) and picks a textured bucket.

* The textured part (part 1) becomes a strip of the part's full width, u across it (`out_flower.z`), v along:
  * a FERN frond (4 / 3 / 2 quads);
  * a RADIAL petal or an UMBEL / SPIKE / BELL floret (a rectangle, the outline in the texture);
  * a GRAIN ear (ONE strip over the ear and its awns, `CLUTTER_GRAIN_STRIP_WIDEN` x the ear's width for the fanning awns: the
    awn quad collapses; its stalks are `CLUTTER_GRAIN_STALK_HALF_WIDTH` x the ear's width at the top - the texture's rachis
    width - not the flower stem's width).
* The FS samples part 1 only (`textureGrad`, the derivatives outside the branch), discards alpha < 0.5, and takes mix(Color,
  Color2, G) x R (G: a grain's awns, a fern's rachis).

## Near shadows

The rigid and flower VS with `CLUTTER_NEAR_SHADOW` into the near grass cascade ([GrassShading.md](GrassShading.md)). **Nothing
casts into the scene cascades** (the user's choice).

* The cull keeps the casters within its reach (range x 1.5 + 2 m of its centre, in view or not) at the START of each bucket's
  range: they count into `bucketCounts[CLUTTER_MAX_BUCKETS + bucket]` and carry `CLUTTER_KEY_NEAR` (the key's top bit); the
  prefix writes their base and draw at `CLUTTER_MAX_BUCKETS + bucket` (the buffers are doubled), the rest's base after them.
* The near pass draws only those second-half commands. (Drawing the main commands with a distance reject in the VS ran
  the VS for every visible object out to the clutter's range.)
* No alpha test there: a textured strip casts narrowed to about its cover (a frond 0.55 x, an ear 0.6 x, a petal 0.65 x).

## Off, and the setters

* Off ("Enabled", no types, VR, or no ground table this frame): `recordClear` zeroes the counts and the flower commands.
* `setClutterAssets` (GPU idle, re-record) / `setClutterFloorMap` (each slot takes it in present: the clutter frame's floor
  part is flushed only then) are Procedural ClutterSystem's.
