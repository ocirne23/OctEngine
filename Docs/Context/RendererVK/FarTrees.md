# Far-tree volume: the volume and its bake (`TreeVolumePipeline`)

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

The FAR trees - beyond the voxel trees, "Far start (m)" to "Far end (m)" - as ONE marched volume. This file: the polar volume, the tree floors, the
storage, what is baked (world tree records, rocks, dead wood), the bake spread over frames and its hand-over to the new bake.

**Code:** `TreeVolumePipeline` (`Code/RendererVK/Private/Pipeline/TreeVolumePipeline.ixx` / `Code/RendererVK/Private/Pipeline/TreeVolumePipeline.cpp`), `TreeRecordPool` (`Code/RendererVK/Private/Data/`),
`Code/RendererVK/Private/RendererTrees.cpp`; `Assets/Shaders/Trees/tree_volume.inc.glsl`, `tree_volume_splat` / `_floor_smooth` / `_records` / `_far` / `_resolve` /
`_floor_max` / `_clear` / `_copy.cs.glsl`; tweaks "Trees/Far ..." (`FarTreeParams`).

**See also:**
* [FarTreeShading.md](FarTreeShading.md) - the march, its light, cost rules, pixel skip, half res, the apply with fog and clouds, and the
  hand-over from the voxel trees.
* [TreeShading.md](TreeShading.md) - "THE FAR VOXEL TREES", which draw the trees before the volume.
* [Procedural TreeWorld.md](../Procedural/TreeWorld.md) - the world records the bake expands.

Desktop only, on by default from "Far start" 2000 m - the far voxel trees draw the trees before it (defaults in
`FarTreeParams`).

## The volume: camera-centred and polar (`tree_volume.inc.glsl`)

Camera-centred (snapped: re-baked once the camera leaves "Far rebake distance (m)" of the bake centre, or the tree records / a
geometry setting change), **POLAR**:
* image x = the angle around the centre ("Far angular resolution"; it WRAPS — the sampler repeats u, and **every integer wrap
  goes through `tvWrapAngle`**: GLSL's `%` is UNDEFINED for a negative operand, and a `((x % n) + n) % n` wrap broke the
  columns just below 0 - streaks along world −X);
* image y = `log(r / rMin) / log(end / rMin)` ("Far radial resolution"), so nothing is stored inside the ring and the cells
  grow linearly with the distance (a constant angular size);
* image z = the height above the column's TREE FLOOR, `[0, Far height]` ("Far slices" slices).

A separable per-axis warp was tried and dropped: it must keep fine cells over the whole inner square, thousands of wasted
texels per axis.

**The ring's inner radius is a FIXED "Far start" − "Far rebake distance" − 30 m** (horizontal), around the BAKE centre: the
camera may move a rebake distance before the next bake, and the ring must still hold every tree past the hand-over.

## The tree floor

An R32UI 2D image: the base of the column's **DOMINANT** tree - the one whose tent covers it most.

* Floor pass 1 (`m_floorCover`): the largest coverage per column, atomic max; floor pass 2: the trees within 4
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

## Storage

The march's 3D extinction (1/m) `density` + an RGBA8 colour map (2D: one colour per column) + the floors; the bake's `accum`
(below). "Far slices" is 8 by default; at 3000 x 1500 x 16: density 72 MB, accum 72 MB (a slice count whose layer count is 3 costs as much: the driver
allocated accum's 3 layers at 12 slices as 4), colour 2 x 18 MB, the bake's 2D R32UI maps 54 MB (floorBake, floorCover,
rockSum: image atomics are 32-bit only; the far type rides in the colour map, below), the shown floor 9 MB.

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
  the shrink and the 0.5 scale: opaque within a few metres). Needs R8_SRGB with linear filtering (`volumeDensityR8`,
  optional in Vulkan); without it the density is R16F, decoded by the copy (`tvAccumDecode`). The march stays at 64
  registers.
* **`accum`** packs four slices per texel: see [The accumulation](#the-accumulation-accum-four-slices-per-texel).

## What is baked

### The detail splat (`tree_volume_splat.cs` → `tree_volume_resolve.cs`)

One workgroup per world tree record within the detail distance (World tree records below), each of its plants splatted with its
volume TYPE (`RenderTreeSet::create` uploads `TreeVolumeTypeGpu` per type + the types' float extinction mip chains —
`RenderTreeSet::Type::density`, box-filtered to 1³ on upload).

* Every texel the tree's box touches (+ one texel each way) samples the type volume at the mip matching the texel footprint, at
  the texel centre clamped into the box, × the tree's TENT weight horizontally (per polar axis, one cell wide each way,
  `tentWeight`) and the slice's box overlap vertically, and ADDS it.
* **The tent is load-bearing:** with the trilinear reconstruction it keeps a small tree's blob centred ON the tree whatever the
  grid's offset; a box-overlap splat put it at the cell centre, so every re-bake shifted every blob ("shaking" while flying).
* The splat ADDS in fixed point with a saturating compare-swap loop (`tvAccumAdd`, below; crowns overlap → extinction sums). Past 65535 records the dispatch wraps
  into y.
* The colour column takes the tree type's albedo (last writer wins); a record's BUSHES add extinction but write no colour
  (`g_writeColour`: a small dark bush set the colour of the tall crown above it - far birches in their undergrowth's green).
  Neighbouring trees of two species still take turns at a stand's edge. Open: per-tree species colour beyond "last writer
  wins".

### World tree records (`RecordSource`, TreeRecordPool)

While record types are set (`setTreeRecordTypes(types, chunkSize, worldSeed, volumeSet)`, from TreeSystem's world spawn), EVERY
tree of the volume comes from the records, near and far. The world set's own pieces are never splatted (its chunk adds / removes
do not re-bake); without record types there is no volume. **One source**: a chunk entering or leaving the set changes nothing in
the volume (splatting the set's own chunks plus records for the rest moved the blobs at the swap and doubled or dropped chunks
for a frame).

`TreeRecordTypeGpu` per record type (TreeWorld's name-sorted species, bushes too) mirrors `TreeSystem::expandChunk`: the
variants as the world set's volume types (max 8), the Scale range, `sizeVariation`, a tree's bush types in expandChunk's order
(max 8), `bushesPerTree`, `bushRadius`; per variant its extinction integral at scale 1; the species' 32-bin height profile at
the mean scale, crown radius (scale 1), leaf colour.

Two regions by the chunk centre's distance from the bake centre against "Far record detail (m)" (a rebake setting):

* **Within it** the splat (all three passes; ONE WORKGROUP PER RECORD: the bake picks the detail chunks on the CPU from the
  table's CPU copy, `TreeRecordPool::tableCpu`, with each chunk's first workgroup, `m_bakeDetail`, and a workgroup finds its
  chunk by a binary search - a workgroup per chunk ran its plants in sequence, far too slow): each record EXPANDS exactly as
  the CPU does - variant, scale, yaw from `treeRecordSeed`, its bushes - on its chunk's GROUND grid (`treeRecordGround`: the
  17² heights TreeWorld took from the generator's own field; `terrainHeightAt` only where the chunk holds none) and runs the
  per-tree body (`splatPiece`) into the world set's volume types. Detailed floors as any tree.
* **Beyond it** two passes, because every slice x every record of atomics per bake would cost tens of ms:
  * `tree_volume_records.cs`, one workgroup per chunk: each record adds its exact variant's mass x its exact scale² x
    weight / the column's area into a 2D R32UI image (`m_floorCover`'s memory - the floor passes and the smoothing
    are done with it; the stage zeroes it at its first frame - fixed point `TV_AMOUNT_SCALE`) over a TENT as wide as
    its crown (at least a cell each way, at most 8 texels; per-axis weights normalized, so the tree adds its whole
    mass - a point splat made pillars where a column is smaller than a crown).
    * Its nearest column takes its TYPE and COLOUR by ONE `imageAtomicMin(type << 24 | rgb)` on the back colour map's R32UI
      view (MUTABLE_FORMAT, `m_colourTypeView`; `tree_volume.inc.glsl` `tvColourType`, 255 = none: the clear's alpha 1): the
      LOWEST record type wins - a tree's before a rock's - WITH its own colour, the same every bake (as "last writer wins" the
      colour took turns between two species at a stand's edge). A rock writes the clear colour's rgb (`TV_CLEAR_RGB`). The
      resolve's column pass sets the alpha back (1, or 1 - the rock fraction).
    * No own type map (18 MB); at most 254 record types. No bushes.
  * `tree_volume_far.cs`, one thread per column: a column with mass, or next to one (the march's floor ring), that no
    tree floored gets the GROUND under its centre (its chunk's grid, `terrainHeightAt` where none); then mass x the
    type's profile (its mean over each slice) into the accumulation. A column without a type takes a neighbour's,
    else the first type with mass.

**Record table changes re-bake** (marked at most every 30 frames), but **only once the camera has nearly stopped** (smoothed
horizontal speed < 2 m/s) or after 10 s (`updateBake`): while flying, a ring step's chunks arrive over frames, and the late
ones re-baked right after the moved bake's swap - two hand-overs per move, the volume shimmering twice. The next moved bake takes
them in (it snapshots the whole table). `farTreesActive` is true with record types alone.

### Rocks and dead wood

ROCKS (Procedural's world rocks): rock records are record types like trees' and go through the same passes.

* A rock type is a **SOLID** (`RenderTreeSet::Type::solid` -> the volume type's `albedo.w` = 0; `TreeRecordTypeGpu::albedo.w`
  = 0): its grid is OCCUPANCY (0..1), and its extinction is **"Far rock extinction (1/m)"** (a rebake setting - before
  the blob shrink) at ANY size - a crown's extinction thins with its scale (`/ scale`: its leaves spread over a larger
  volume), a rock's does not. So the far mass of a rock record is its occupied volume x scale^3 x that (a tree's: x scale^2).
* **DEAD WOOD** (`solidOwnColour` -> `albedo.w` = 0.5, the record type's too): a solid's extinction and mass, but a
  TREE's colour write (its own albedo: its bark texture's mean) and no rock sum - the shaders test `w < 0.75`
  (solid) and `w < 0.25` (the climate's bedrock).
* A rock writes NO colour: it adds its share to **`m_rockSum`** (R32UI 2D, cleared per bake), in the accumulation's
  units summed over the slices - the detail splat its voxel amounts, the far records pass mass / area / the slice height.
* **The resolve** (its column pass) turns it into the column's ROCK FRACTION (the sum / the column's accumulation over the
  slices) and mixes the CLIMATE'S BEDROCK into the colour by it: the terrain's rock splat materials' mean colours - each
  diffuse texture's smallest mip (binding 7, `ROCK_TEXTURES` = 8 combined samplers, a sampler with no LOD clamp;
  `RecordParams::rockTextures`, filled by Renderer from `TerrainResources`, the fallback diffuse past `numRock`) - weighted by
  their climate boxes at the column's climate (`terrainClimateAt` + the lapse at the column's floor), over EVERY rock entry.
  **The colour map's ALPHA is 1 - the rock fraction** (the clear and every tree write keep 1).
* **The march**: by that fraction the sun term loses its phase ("Far forward scatter": a surface does not glow
  backlit) and takes the full N.L ("Far normal strength" toward 1).
* A rock mesh leaves the main pass at the same distance as a tree (see "The hand-over from the voxel trees" in
  [FarTreeShading.md](FarTreeShading.md)).

## The bake is spread over frames ("Far bake frames")

In one frame the world records cost several ms of GPU per bake. GPU scope: "Far tree bake" (`updateBake` + `recordBake`).

* `startBake` SNAPSHOTS what it reads that can change before it ends - the record table and the chunk map (copied into the
  bake's own host-visible buffers), the detail chunks - and the record pool keeps every chunk it saw alive until
  NUM_FRAMES_IN_FLIGHT frames after it ends (`bakeHoldSince` -> `TreeRecordPool::update`).
* `stepBake` runs one share per frame, EVERY stage that grows with the resolution or the tree count spread over its part of
  "Far bake frames" (`setBakeBudgets`).

### The stages, in order

1. The CLEAR ~1/8: the 2D images whole at its first frame (small), the 3D accumulation a slice range per frame
   (`tree_volume_clear.cs` - `vkCmdClearColorImage` clears a 3D image whole).
2. The three SPLAT passes (floor coverage, floor, splat) together ~1/2: each walks the detail records within the
   frame's budget (`SplatPush::wgOffset`).
3. The smoothing (2D, a frame); the RECORDS' MASS ~1/8 in chunk ranges (`RecordsPC::chunkOffset`); the FAR COLUMNS
   ~1/4 in radial-row ranges of whole 8-row groups (`FarPC::rowOffset`).
4. The RESOLVE ~1/8, IN PLACE: the column pass (the rock colour; it sums each column's fixed-point slices, so it runs
   first, `ResolvePC::columnPass`; the rock sum has its own scale, `TV_ROCK_SCALE` = 1024), then texel-layer ranges turn
   the sums into the extinctions' sRGB CODES in `accum` itself (`tvAccumEncode`, four per texel - below); then the
   max-floor grid (2D, a frame; "The max-floor skip" in [FarTreeShading.md](FarTreeShading.md)).
5. The HAND-OVER CROSS-FADE (below).
6. The COPY ~1/8: at fraction 1 `tree_volume_copy.cs` writes `accum` into `density` (encoded, above) in slice ranges and the
   bake floor into the shown one - nothing reads either then - and the SWAP follows.

### The accumulation (`accum`): four slices per texel

PACKED AND INTERLEAVED (`tree_volume.inc.glsl` `tvAccumAdd`, `TV_ACCUM_ADD_FUNCTION`): R32UI, L = `(slices + 3) / 4` layers
(`m_accumDepth`), slice s in layer s % L, byte s / L (72 MB at 3000 x 1500 x 16). Image atomics are 32-bit only, so the four
8-bit fixed-point bytes (x `TV_ACCUM_SCALE` = 255 / `TV_ACCUM_MAX`: a step is 1/64 per metre) share one texel, added by `imageAtomicCompSwap`. The
clear, the resolve and the copy walk the layers.

**The step sets how much a REBAKE changes:** the polar grid moves with the bake centre, so every rebake samples every tree into
other texels, and each texel's rounding moves by up to a step. At `TV_ACCUM_MAX` 16 (1/16 per metre: 0.5-1 optical depth per far
cell after the scale) every hand-over visibly changed all trees at once. A sum is the texel's MEAN extinction (each add weighted
by the tree's cover of the texel: trees side by side in one cell share it by area; only crowns / rocks occupying the same space
add fully).

Two rules make 8 bits work:
* **STOCHASTIC ROUNDING** (`tvDither`, a hash of the texel, the slice and the tree / row): a rounded small add (a
  tent's edge, a thin overlap) was lost; dithered, the sum stays right on average.
* **SATURATING, by a COMPARE-SWAP loop:** each add raises its byte by min(amount, 255 - byte), so nothing ever
  carries into the next byte (the slice L layers up) and the sum clamps at `TV_ACCUM_MAX` exactly; a full byte returns
  without an atomic. Tried: a plain `imageAtomicAdd`, then on an overflow taking the carry back out and ORing the
  byte to 255 - not exact under concurrency (the OR is no add; a racing undo borrowed from the slice above), and
  dense crowns grew stacks of dots above them.

### The hand-over cross-fade ("Far swap time (s)", `TREE_HANDOVER`)

REAL time - Time's unpaused clock, `handoverFade`; no GPU work of its own, so a time and not frames.

* The march's `TREE_HANDOVER` variant binds BOTH bakes - the new one through `accum`'s RGBA8_SRGB views (MUTABLE_FORMAT, sampled
  only: `m_accumFloatView` + `m_accumChannelViews`, channels 1-3 SWIZZLED into R - `accumChannel` reads ONE value; a vec4 fetch
  with a dynamic channel index cost the variant 64 -> 71 registers). **Channel 3 is the view's ALPHA, which an sRGB format never
  decodes:** `accumChannel` decodes it itself (read raw, the top quarter of the slices was ~2x too dense, and every hand-over
  grew the crowns upward until the swap).
* The hardware decodes and filters across the columns AND, the slices being interleaved, between a slice and the next one of the
  same channel: one fetch (`densityTexelNew`); only the pair that crosses into the next channel (layer L - 1 -> 0) takes two.
  Bindings 13-19 with the back floor / colour / max floor.
* Per RAY a dither picks one: the new bake when the ray's FIXED, WORLD-ANCHORED threshold (`handoverPicksNew`: `tvDither` of the
  6 m world cell of the scene point behind the ray, or of the 0.004 rad direction cell against the sky; a per-pixel threshold
  swam over the trees with every camera motion, and IGN's gradient swept the dissolve over the screen in horizontal lines) is
  under the UBO's fade (`u_foliage_handoverFade`, `handoverUbo`): a STATIC DISSOLVE, each world cell switches once.
  * Tried: the noise stepped by the golden ratio per frame for TAA to average into a blend - under the 1-of-2 checkerboard a
    pixel takes a new pick only every second frame and shows a copy in between, and the noise never settled within the fade.
* A per-ray pick, not a per-sample density mix (that keeps a dense crown opaque until late in the fade). The whole ray follows
  its pick - the ring, the skip, the ahead-break - so the variant costs what the normal march does. The variant is used from the
  frame AFTER the hand-over began (that frame's UBO was built before the stage changed).
* **No cross-fade** (`BakeJob::crossFade` false) for the first bake (nothing shown yet) and after a volume GEOMETRY change
  (`sameGeometry`: start, rebake distance, end, height, resolutions - the march reads both bakes through the SHOWN bake's ring
  and layer, so the new one would sample at the wrong radius / height): the copy then runs whole in ONE frame and the swap
  follows in it.

### What a bake writes, and when the next one starts

* The bake writes the BACK `colour` / max floor (two of each), `accum` and the bake floor; the march reads the FRONT
  ones, `density` and the shown floor until the hand-over. No second density or floor: `accum` and the bake floor hold
  the new ones.
* **A new bake starts only NUM_FRAMES_IN_FLIGHT frames after the last swap OR DROP** (`m_bakeStartFrame`: the snapshots are
  rewritten - a dropped bake's dispatches may still be in flight, and a grown snapshot buffer is re-created - and after a swap
  the old front, the new back, may still be read).
* `markDirty` re-bakes after a running bake; `invalidate` (a set destroyed, the record types or the pool replaced) drops it and a
  geometry setting change drops it too - **except during the hand-over / copy** (the march already shows part of it: it finishes,
  and the next bake follows).

### The lag, and "Far bake ahead"

* **The volume lags the camera by the bake's length plus "Far swap time"**: no gap shows while speed x lag < 30 m +
  "Far overlap" (the voxel trees cover the ring's hole up to there; "Far rebake distance" cancels out). The bake's part
  is in frames, so it grows in seconds at a low frame rate.
* **BAKE AHEAD** ("Far bake ahead", on) cancels it at a steady speed: `trackCamera` keeps the camera's horizontal velocity (real
  time, ~0.25 s smoothing; a jump past 3000 m/s resets it), `bakeLead` = that x the LAST bake's real start -> swap time
  (`m_bakeDurationSec`), capped at "Far rebake distance" + 30 m. Both the re-bake test and the new bake's centre use camera +
  lead - where the camera will be at the swap. A wrong guess (a stop, a turn) is bounded by the cap, and the test (camera + 0
  lead then) re-bakes at once. Without it: lower "Far bake frames" / "Far swap time" if a gap shows at the hand-over.
