# The voxel trees' march: rectangle, ray, loop, sway, cost

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

How a voxel tree becomes pixels: the screen rectangle, the ray setup and the trunk bend, the march loop and its level, the coarse shading
rate, the noise, the crown's sway - and what the march costs, with every optimization that was tried and dropped.

**Code:** `Assets/Shaders/Trees/`: `tree_voxel_march.fs.glsl`, `tree_voxel_ray.inc.glsl`, `tree_voxel_box.inc.glsl`,
`tree_voxel.inc.glsl`; the `TREE_VOXEL` VS (`Mesh/instanced_indirect.vs.glsl`); tweaks "Trees/Voxel LOD bias", "Voxel march ...",
"Voxel thinning", "Trees/Wind/Voxel sway".

**See also:** [TreeVoxels.md](TreeVoxels.md) (the two passes, the grid textures, the lighting, the far voxel trees) - read it first.

## The rectangle: no box is drawn

**ONE SCREEN RECTANGLE around the tree's box, 2 triangles a tree.** The mesh is the variant's GRID
BOX, 8 corners (normal = the corner's grid coordinate, tangent = the box size, `|tangent w|` 2.5 = the trunk bend;
Procedural `treeVoxelBoxMesh`), and **the main cull hands this tier its FIRST QUAD alone** (6 indices, the bottom
face: `out_treeVoxelCommands[].indexCount = 6`). The `TREE_VOXEL` VS (the march pass's near pipeline) projects the
box's 8 corners twice - as it stands and moved by its TOP's trunk bend (the bent tree lies between the two) - and
places the quad's four vertices (by their grid x / z) on the rectangle around them (`treeVoxelBoxRect`), at the
box's NEAREST depth; a corner behind the camera ("Trees/Force far" next to a tree) = the whole screen. No culling.
It hands on the DRAW SLOT alone.

**Why not the box:** each interpolated component is a plane equation per TRIANGLE, and the TRAM allocation was the
tier's launch limit - 85 % with the box of 5 rings and 27 components, 53 % with 14 components, 75 % with a box of 9
rings fitted to the tree's profile (twice the triangles: the fit lost more than it saved; removed), 3 % with the
rectangle.

## The ray: the fragment shaders find its entry themselves (`voxelTreeRay`)

tree_voxel_ray.inc.glsl: the camera and
the pixel's direction go into the tree's axes once, then a slab test against the box
gives where the ray enters and leaves (the camera's own place when it stands inside); a pixel of the rectangle
beside the box discards there, before the material and every fetch. **The march runs from the CAMERA along the
ray** (its t starts at the entry's distance).

### The trunk's bend matches the mesh's

**THE TRUNK'S BEND MATCHES THE MESH'S** (the two tiers crossfade)
as a SHEAR OF THE RAY about a pivot height h (`treeVoxelBoxShear`, tree_voxel_box.inc.glsl: a point at the
height y goes to point - trunk x h (2 y - h) / ref², a direction d to d - trunk x (2 h / ref²) x d.y; a tree turns
about up only, so the shear is the same in its own axes). The grid itself is not bent and the march is a straight
ray, so the bend is exact at h and off by trunk x (the height from h / ref)² along the ray.

**THE PIVOT = the height at which the ray passes the tree's AXIS** (nearest to it, ahead of the camera, inside the tree's height) -
where the crown it will hit stands - from the ray alone: two dot products and ONE slab test. A far voxel tree's
trunk vector is 0: the same code, no shear. The distances are the sheared ray's: the hit's world position lies
centimetres along the view ray from the true one (decimetres in a storm).

Tried, dropped: the pivot at the ray's ENTRY height (three slab tests: the entry needs a test first). Each test
after the first held the ray's inputs across the one before - the march shader took 8 registers more than with one test.

### Per-tree values come from the record, not from interpolants

**Everything that is ONE value per tree the fragment shaders read themselves** (the `voxelTree*` functions, by the
tree's word): the rotation, the scale, the origin, the trunk vector and the type | material from the tree's record
(the near tier: the main cull's instance at the draw slot; a far tree: `TreeVoxelFarPipeline::InstanceGpu` in the
view's sorted list, binding 26), the box
from its type (`gridMin`, `gridSize`, `gridInvSize`, `gridCbrtVolume`) - the box's world size + the cube root of
its volume (a level's step = that / the level's voxels), the SUN's direction in grid units per metre (no zero
component), the LOD scale (`log2(scale x distance x level 0's voxels)` = the level, "Voxel LOD bias" inside) and
the camera's distance to the tree's origin (the distance fade, only on a material that fades).

**A `flat` input takes a plane equation as an interpolated one does**: with the 13 flat components of the box gone the tier's TRAM
stall went 85 -> 53 % and its time about a quarter down. **The wind's motion is not interpolated either**: the
lighting works it out at its end from the hit's height over the tree's origin and the record's trunk vector
(`voxelTreePrevDelta`).

## The march loop

* **The level**: the march runs from the ray's entry along the view ray at the level whose voxel is about a RENDERED pixel
  (`u_foliage_voxelLodLog2`: log2 of a rendered pixel's size per metre of distance, + "Trees/Voxel LOD bias"; a frame
  constant; dithered between two levels per pixel), one crossing per step - the
  stored opacity's length, so a step multiplies the transmittance by `1 - opacity`. It stops where the coverage passes
  the pixel's noise threshold (STOCHASTIC coverage, resolved by TAA / DLSS) and discards when the ray leaves the box.
* **The level's pixel is the RENDERED
  pixel** (the render rect's height, not the viewport's): with the output pixel the march under DLSS was finer than the
  pixels it fills - at 4K Quality by 0.585 levels (the march 6.7 -> 5.8 ms in a forest view, 4K Quality emulated as
  1440p DLAA + the bias).
* **The marches run in the level's VOXEL coordinates** (the grid coordinate x the level's voxels: tree_voxel.inc.glsl
  takes `c`): a step is one multiply-add of a start and a direction scaled once, and it ends on ONE exit distance
  (`voxelBoxExit`), not a box test on every sample. A sample's brick and voxel are plain floors of `c - 0.5` held just
  under the last voxel centre (`voxelCentreCoord`) - no clamp after them. `VOXEL_BRICK_ORIGIN` (the lighting shader's
  define, for its sun march): a march's brick holds its place in the atlas, worked out once per brick.
* **The view march holds its brick as `VoxelRun`** (tree_voxel.inc.glsl): the centre of the voxel centres it stores + the atlas
  texel of the level's voxel (0, 0, 0) as that brick stores it - a sample is in the brick by three compares, and its texel is one
  add from its voxel. The hit lies on the pixel's own view ray, so ONE view vector serves the position and the lighting.
* **TWO STEPS A WAIT** (the view march and the sun march): where the next step's sample lies in the same stored brick,
  both first taps go out together (`voxelOpacityPairAt`) and are taken in turn - the same samples, the same result as
  one a step (the opaque pass 5.2 -> 4.7 ms in a forest view). The hit's place is formed from `t` after the loop, not
  held in it; the ray is held as the voxel CENTRE coordinate (`voxelCentreClamp`), and the end is one compare of the
  transmittance.
* **NO POW PER SAMPLE for the thinning**: the thinned transmittance of a path is the product of its
  STORED transmittances ^ the density, so every march multiplies the stored `1 - opacity` and takes the power once - of
  the value it compares with (`voxelThinInverse`: the view march, the shadow casters) or of its end value
  (`voxelThinLog`: the two sun marches). The view march 2.97 -> 2.71 ms.
* **THE HIT IS AT THE CROSSING, not at the sample**: the march finds where inside the hit sample's step (the sample
  in its middle) the transmittance, falling exponentially from its value before the sample, reached the end value,
  and writes the depth there. The hit target's y keeps the SAMPLE's distance with that place in its 6 lowest mantissa
  bits (tree_voxel_box.inc.glsl `VOXEL_HIT_FRACTION_MASK`): the lighting finds the hit voxel at the sample and puts the
  position at the crossing. Without it every hit sat on a sample and the depth stepped by whole steps across a crown.

## The coarse shading rate ("Trees/Voxel march shading rate")

**THE MARCH IS SHADED AT A COARSE RATE** (1x1, 2x1, 2x2, default 1x1; variable rate
shading, VK_KHR_fragment_shading_rate - `Device::supportsFragmentShadingRate`, which also needs the rate kept with a
shader depth write): the two march pipelines carry the shading rate as DYNAMIC state (`GraphicsPipelineLayout::
dynamicShadingRate`), set after each bind in the cached march draws (a change re-records). One march per 2 x 1 (2 x 2)
pixels; its depth, its hit word and its distance go to all of them.

* **BOTH SHADERS BUILD THE RAY THROUGH THE BLOCK'S
  CENTRE** (`voxelMarchPixel`, tree_voxel_ray.inc.glsl, from `u_foliage_voxelMarchBlock`; not a coarse fragment's
  `gl_FragCoord`, whose place in its area the shader is not told): the lighting still runs per pixel, but every pixel
  of a block lights the voxel the march hit. (Each pixel's own ray at the shared distance stood a voxel beside the hit -
  in the air or out of the box - and the sun march and the cascades from there lit it at full sun: white pixels
  flickering around the far trees.)
* The march's cost is its pixels x the trees each ray
  crosses (the rectangles + the ray setup alone: 0.4 ms of 5.8): in a forest view at 4K Quality (emulated) 5.8 ->
  3.2 ms at 2x1, 2.0 ms at 2x2; at 1440p Quality 2.5 -> 1.4 / 0.9 ms. The crowns are a little softer.
* The march's noise (interleaved gradient noise) steps once per BLOCK, not per pixel: it is made for steps of one, and over the
  pixels at 2 x 2 a row of blocks took nearly one value (horizontal bands).

## The march's noise ("Trees/Voxel march noise")

0..1, default 0: the coverage threshold, the first sample's offset
and the level dither, each scaled about 0.5. Its variance (a lit outer leaf or a shadowed inner one per pixel) is
what DLSS resolves; at a coarse march rate it comes in blocks that DLSS keeps as detail - the crowns DARKER at rest,
lighter while the camera moves. At 0 nothing is random: the threshold 0.5, the level rounded, and the samples on
fixed SHELLS about the camera (distances (k + the noise) x the step: from the box's entry they slice the crown in
box-shaped bands) - hard silhouettes and a visible line where a crown's level changes.

## THE CROWN SWAYS ("Trees/Wind/Voxel sway", `voxelRaySway`)

It has no branches and no cards: "Trees/Wind/
Voxel sway" (m per m/s of wind, both tiers; tree_voxel_ray.inc.glsl `voxelRaySway`) x (1 + "Voxel sway gain per
100 m" x the distance / 100 m: more on the far trees). Its wind is the gusts' + "Voxel idle sway (m/s)" along the
mean wind's direction: with the wind alone the crowns moved only in the gusts (between them the sway fell under a
voxel and faded out).

* ONE OFFSET PER RAY, of the whole tree along it, from a field
  over the crown at the ray's PIVOT (where it passes nearest the tree's axis - the trunk bend's pivot too): neighbouring
  pixels' pivots lie close together, so the crown moves in pieces, its silhouette with them.
* THE PIECES ARE BRANCHES:
  cells of 1.6 m in the plane of the pivots (across the view x up), each its own oscillator (a random phase, rate 0.8 ..
  1.2 x "Branch frequency", sideways share), blended between the four nearest with a SHARPENED weight (a cell moves
  nearly as one piece; a hard edge would tear the crown). Two plane waves over the crown, tried first, read as one wave
  rolling through it.
* x the pivot's height share; faded out where its reach is under about a voxel (there it
  only flips voxels). The camera moves against it in the one slab test: no second test; the march's registers stay 48.
* NO MOTION VECTOR: under a pixel a frame, which DLSS takes as a slow change (working it out again in the lighting took
  that shader to 80 registers). The screen rectangle is not widened by it: a strong sway can clip a crown's edge.
* Tried, dropped: a SHIMMER (the lit colour x (1 +- s) per clump, the leaves turning) - the lighting FS 56 -> 64 registers
  wherever it sat.

## WHAT THE MARCH COSTS: the bricks its rays read, through the texture cache

Measured on the march pass of a forest
view (1440p Quality, "Voxel LOD bias" -0.585, most trees on the two finest levels), one more thing per loop pass
each time:

| One more per loop pass | Cost |
|---|---|
| a fetch at a scattered place of the opacity atlas | + 42 % |
| two fetches of texels the pass has just read | + 5 % |
| a wait for a fetch that depends on the taps | + 8 % |
| 45 more operations | + 5 % |

So a fetch that misses the
cache costs about 17 of one that hits, and the math, the count of fetches and the waits are small beside it. A stored
brick a ray enters is about three such places: its index entry and two lines of its 256 bytes of opacity.

The split of
the pass (2.45 ms): the rectangles 0.04 ms, the ray setup 0.19 ms, the air before the first stored brick 0.35 ms,
the march inside the stored bricks 1.9 ms - **three quarters of its samples find NOTHING** (the air between the
leaves inside the stored bricks, within a voxel or two of cover).

**The depth removes almost nothing inside this
pass**: every rectangle is rasterized, and passes its early depth test, long before the first march returns a depth
(every hit written at its rectangle's own depth: 4 % less; the pass drawn a second time over its own final depth:
still 82 % of the first).

## Tried on the march, each dropped

* FOUR samples a wait (slower than two, about as slow as one: the taps past a hit are wasted).
* The material + the grid's header read in the vertex shader and handed over flat (no gain).
* A HALF-BRICK mask in the
  index's alpha so a march jumps the empty halves of stored bricks (+0.2 ms: the test per sample and the jump steps
  cost more than the zero samples they save).
* A PROBE on the next coarser level before the fine march (+0.2 ms: the
  coarse level finds cover almost at once, and the fine march then walks the same air).
* STRIDES of two voxels with the
  opacity corrected for the length (-0.44 ms, but half the rays miss a feature one voxel thick - a trunk goes half
  transparent - where the LOD bias gives the same saving from prefiltered data).
* The near set's chunks listed nearest first for early depth (no gain: the
  boxes of neighbouring trees pass through each other, so a far tree's face is rarely behind a near tree's hit).
* The index entry of the NEXT brick fetched with the taps of this one, so no step waits for the index alone (no gain
  with the fetch where it is needed, 8 % slower with one every pass).
* The brick as its exit distance along the ray, a
  sample tested against it by one compare (30 % slower: three divisions for every stored brick).
* The tree's type as a
  second flat word from the vertex shader, so the type's loads do not wait for the record's (no gain).
* The level
  dither one value per 8 x 8 pixels (-2 %) and the coverage threshold too (-9 %: the pixels of a warp then end their
  marches together - but blocks of noise).
* A ray still without a hit after 32 samples inside stored bricks goes on one
  level coarser (-8 %, the near crowns visibly softer, the shader 56 registers: the LOD bias trades better).
* 64 OCCUPANCY BITS per brick in its index entry (4^3 cells of 2 voxels, the entry 16 bytes), so a sample in an empty
  cell reads no opacity (2.43 -> 3.49 ms; with a fixed zero texel for those samples and no branch 3.41 ms; the two
  words fetched and held alone 2.92 ms at 55 registers; the wider index alone + 2 % and + 34 MB: few rays cross a
  stored brick without a set cell, so the lines of its opacity are read anyway - an exact bit per voxel would need a
  line of its own per brick, one more place read to save the opacity's on about half of the bricks).
