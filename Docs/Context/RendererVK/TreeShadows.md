# Tree shadows: billboard, voxel and far casters

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

What a tree CASTS (the three-card shadow billboard and its written depth, the optional voxel shadow casters, the far ring's casters),
how a ray that hits a billboard shades it, and where the trees look up their own cascade shadow.

**Code:** `Code/RendererVK/Private/Pipeline/ShadowMapGraphicsPipeline.ixx`, `Code/RendererVK/Private/Pipeline/ShadowMapGraphicsPipeline.cpp`, `Code/RendererVK/Private/Pipeline/ShadowCullComputePipeline.ixx`, `Code/RendererVK/Private/Pipeline/ShadowCullComputePipeline.cpp`, `Code/RendererVK/Private/Pipeline/TreeVoxelFarPipeline.ixx`, `Code/RendererVK/Private/Pipeline/TreeVoxelFarPipeline.cpp`; shaders
`Assets/Shaders/Trees/`: `tree_shadow_depth.vs/.fs.glsl`, `tree_shadow_far.vs.glsl`, `tree_card.inc.glsl`,
`Mesh/shadow_depth.fs.glsl`; tweaks "Trees/Voxel shadow...", "Trees/Foliage shadow cascade margin (m)".

**See also:** [TreeShading.md](TreeShading.md) (the leaves' sun self-shadow, the ray masks), [TreeRecords.md](TreeRecords.md) (which record
casts in which pass), [SunShadows.md](SunShadows.md) (the cascades and the shadow draw's cost), Procedural
[TreeImpostors.md](../Procedural/TreeImpostors.md) (how the billboard is made).

## The shadow billboard (`MATERIAL_FLAG_BILLBOARD`)

Bit 26: a tree's **SHADOW BILLBOARD** (Procedural TreeSystem; `RenderTreeSet::Type::
shadowBillboard`) - three crossed cards that stand for the tree in the SHADOW passes, the rain shelter and the TLAS.
**Never in the main pass: no lit variant draws it**, and it has no albedo and no normal map.

* **Its albedo slot is a TWO-CHANNEL MASK** (BC5 / RG8): the mask in red, the caster's depth in green ("The billboard's depth"
  below). `addTextureMaterial` shows a mask albedo's red in `.b` and `.a` too (the image view's
  component mapping, `Texture::initialize`'s `redAsAlpha`; a ONE-channel albedo - BC4 / R8, the voxel opacity atlas -
  shows it in all four), so every alpha reader -
  `shadow_depth.fs`, the far shadow casters, `rtsCandidateBlocks` - reads it through `.a` as any texture's.
* **The value is the COVER up to `TREE_CARD_BARK`** (0.75, Layout.ixx, a shader define), so the 0.5 test runs on a cover the
  texture filter blended, as on any alpha; from there to 1 - a texel that is solid for certain - it is the BARK SHARE
  (`TREE_CARD_BARK` = leaves only .. 1 = bark only). **No step may sit AT the test**: with a solid texel stored at its
  kind's value (cover 0.51 -> 1), the filtered test was solid over most of the way to a neighbour of cover 0.45 - a
  speckled, too dense caster that flickered with every sub-texel move (the wind, the sun), and PCSS's fixed per-pixel
  disc turned the speckle into grain.
* The shadow cull knows it by the flag (bit 7 of the packed word: the list of the casters that write their depth); the TLAS writer
  gives it the mask `RT_MASK_TREE_CARD` (no RTAO ray hits it, "The ray masks" in [TreeShading.md](TreeShading.md)).
* **No per-leaf pixel depth offset** in the main caster FS (`gl_FragDepth` in `shadow_depth.fs`): it
  cost ~15 % of the shadow draw - the billboards write theirs in the depth-caster pipeline's FS (`tree_shadow_depth.fs.glsl`), on
  their own list. `OutShadowMeshInstance` keeps its 48-byte stride with pads.

### A ray that shades a billboard hit (`tree_card.inc.glsl`)

* **Its normal slot is a 2 x 1 texture of its two colours**, bark then leaves, as their square roots. A ray that
  SHADES a hit (`gi_probe_trace`, `water_scene.inc`, `terrain_film.fs`) tests the flag and calls `treeCardAlbedo`
  (`tree_card.inc.glsl`): one tap at u = 0.75 - 0.5 x the bark share, squared. An EMPTY or thin texel takes the leaf
  colour - those rays run with the opaque flag, so the whole card is solid to them - and a filtered tap between leaves
  and a gap stays below `TREE_CARD_BARK`: a crown's edge never reads as bark.
* **A shaded hit's NORMAL is the CROWN SHAPE's, not the card's** (`treeCardNormal`): three flat cards shade as three
  planes (one faces the sun, the next is edge-on to it). The normal is the shape's where the RAY enters it (the ray in
  object space, from the ray query), so it depends on the ray alone and the three cards agree. The shape: an ellipsoid
  above its centre, a vertical cylinder below (a trunk and a crown's lower half face sideways, not down); a ray that
  passes the shape takes its closest point (the silhouette). Centre = the card mesh's bound centre (`InMeshInfo::
  center`, on the trunk axis), radii = the cards' half extents, which ride every card vertex's TANGENT (Procedural
  `billboardMesh`; a card has no normal map). The normal faces the ray, so **a card hit is never a backface** for the
  GI probes' embedded test.

### The billboard's depth (`tree_shadow_depth.vs/.fs.glsl`)

A near-set SHADOW BILLBOARD casts from where the tree's surface is, not from its flat
card. Its mask's green holds how far the surface stands off the card's plane, 0..1 of the card's DEPTH RANGE (the
length of the card's vertex normal, in metres; Procedural [TreeImpostors.md](../Procedural/TreeImpostors.md), "The shadow
billboard"). The shadow cull routes a billboard into the SECOND list too (`writesDepth` = a voxel caster or a billboard), so **every
other caster keeps the depth-only FS**. The depth-caster pipeline's VS (`tree_shadow_depth.vs.glsl`, bit 7 of the packed word:
`CASTER_BILLBOARD`) draws the card its whole range x the tree's scale x |N.L| toward the sun (after the trunk bend) and marks it with
`out_voxelStepLod.x` < 0; the FS takes ONE tap for the alpha test and the depth, and writes
`gl_FragCoord.z + (range - lift)` in depth units (`depth_greater` holds: lift ≤ range).

* **lift = min(depth x range, the way out of the tree's box) - `CARD_SHADOW_BIAS`** (0.2 m), at least 0.
* **Exact with the sun along the card's normal; the |N.L| weight makes it fall to the flat card as the sun grazes
  the card.** A card's depth is measured along its own normal: along a grazing light it says nothing, the nearest
  of the three cards wins in the map, and an unweighted lift would pass a round crown's surface.
* **The way out of the box**: the tree's own leaves look the cascades up where the sun path leaves their box, so
  the lift must not pass it - on a flat-sided crown it would shade the sunlit side. The VS builds the box about the
  trunk axis from the card (its tangent = the half extents; its top = a vertical card's upper edge or the horizontal
  card's height + its range) and outputs, per axis, the way along the sun to the box face (linear over the card);
  the FS takes the minimum.
* **The bias**: a trunk's own texels lift to about its sun side; 0.2 m short of it, the trunk and the outermost
  leaves do not shade themselves.
* A receiver that looks the cascades up AT its own position - the bark, a leaf without the self-shadow - is shaded
  by its tree's crown from the sun side now (the branches inside a crown), not by the card at the trunk axis.
* THE FAR SHADOW CASTERS keep the flat card (the main FS): a crown's depth is far below what a far cascade resolves.

## The voxel shadow casters ("Trees/Voxel shadows", off)

**OFF COSTS NOTHING: `u_foliage_voxelShadows` is a
LOCKABLE UBO value**, a constant while its tweak row is locked, and the depth-caster pipeline - which draws every
shadow billboard - then compiles with no voxel caster in it: `tree_shadow_depth.fs` 16 registers / 0.9 KB (40 / 6.1 KB
with it: its march set the count), its VS 19.7 KB (35.8 KB), the fragment's inputs 10 (15), and the shadow cull has
no voxel branch. The row unlocked, it is a uniform and both paths compile. ("Shadow draw" itself did not move in a
forest view, 0.60 ms: that pass is not bound by this shader.)

### The lists and the pipeline

On: the shadow cull's slot 2 takes the type's voxel record
instead of its billboard (`treeCullShadowFar`), at every distance, and routes it into a SECOND list - the main
cull's voxel list, borrowed (the shadow cull + draw run first), count `[1]` of the shadow cull's two. Its alpha index is
the grid's opacity atlas (its header names the brick index). `ShadowMapGraphicsPipeline`'s depth-caster pipeline
(`Trees/tree_shadow_depth.vs/.fs`, plain `drawIndexedIndirectCount` after the DGC execute: it writes FragDepth).

### The rectangle in the cascade's clip space

**NO BOX IS DRAWN here either**: the shadow
cull emits the box mesh's first quad (6 indices), and the VS places it on the RECTANGLE around the box in the
cascade's clip space, at the box's depth nearest to the light (never in front of the near plane). A cascade is
orthographic, so every pixel's light ray has the tree's one direction and its point on the rectangle is linear over
it: the VS takes the box's minimum corner and its three edges into clip space - the rectangle = the corner + the
edges' negative / positive parts, and the INVERSE of the three clip-space edges maps a clip offset to the grid
(the rectangle's point; its z column x the depth per metre = the light's direction in the grid). The FS intersects
that ray with the unit box (a pixel beside the box discards before any fetch) and marches from the entry.

**The trunk's bend is ONE SHEAR PER TREE** about half the box top's height (`treeVoxelBoxShear`), folded into the corner
and the edges: affine, so it costs nothing per pixel; off the mesh's bend by a quarter of the top's bend at the
base and at the top.

The pipeline culls FRONT faces as the main shadow pipeline (the billboards are two-faced
cards): the bottom quad with its grid x / z as clip x / y is clockwise in the framebuffer (no flipped viewport in
the shadow pass) = a back face, so the rectangle stays.

### The march along the light

The FS marches along the light at the level whose voxel is about
a cascade texel + "Voxel shadow LOD bias" (+1: the near cascade's texels are a few cm, so every caster marched the
finest level there and the shadow draw cost exploded; ONE fetch per step, the nearest slice -
`voxelOpacityNearest`: the threshold is binary), to where the coverage
reaches "Voxel shadow coverage" (0.5; a FIXED threshold: a shadow map gets no TAA), and writes that depth +
0.15 m (`layout (depth_greater)`; the rasterizer's bias does not reach a written depth). The TLAS
keeps the billboard.

## The far shadow casters (`TreeVoxelFarPipeline`, `FAR_SHADOW`)

The far record chunks ("The far voxel trees" in [TreeVoxels.md](TreeVoxels.md)) within the cascades' reach (horizontally from the scene
focus: the shadow distance + "Foliage shadow cascade margin" + "Far height") cast as their SHADOW BILLBOARDS, with the sun cascades on
(not under RT sun shadow). No GI or RT.

* The same three passes (cull, prefix, scatter) into their own buffers (`Lists m_shadow`, `MAX_SHADOW_INSTANCES`
  2^19), the CULL with `FAR_SHADOW`: per tree its type's billboard bucket (`FarTypeGpu::shadowBucket`, one per
  billboard mesh, `TreeInstanceSet::farShadowBuckets`) and alpha mask (`shadowTex`), the cascade mask of the shadow
  cull's tree rule (`farCascadeMask`: each cascade's planes + its split + the margin) instead of the view's distance test.
* **ONLY THE CASTERS THE VIEW CAN SEE THE SHADOW OF**: the
  cascades lie all around the scene focus, so most of the ring's trees stand beside or behind the camera. A caster is
  kept inside the VIEW FRUSTUM grown by its shadow's length (2 x its radius x the sun's cotangent, at most
  `FAR_SHADOW_MAX_LENGTH` 400 m) - the shadow draw 1.09 -> 0.72 ms and this cull 0.10 -> 0.06 ms in a forest view.
  The main shadow cull does the same for every other caster ("Sun shadow draw cost" in [SunShadows.md](SunShadows.md)).
* Inline in the primary BEFORE the shadow cull ("Far tree shadows");
  `ShadowMapGraphicsPipeline`'s FAR pipeline (`Trees/tree_shadow_far.vs.glsl`: the record instance-rate at
  binding 1 - its cascades, its mask, its yaw and its trunk bend - with the main alpha-test FS, `shadow_depth.fs.glsl`)
  draws them with `drawIndexedIndirect` over the 64 buckets after the voxel casters. Billboards also with "Voxel shadows"
  on (the near set only casts voxels).

## How a tree receives the cascade shadow

* **The trees' cascade shadow is taken at full strength**, as any surface's. The tree's own flat caster does not shade
  its crown: a leaf with the self-shadow looks the cascades up past its tree's box ("The mesh leaves' sun self-shadow"
  in [TreeShading.md](TreeShading.md)), as the voxel tier does. The voxel tier takes ONE hard shadow tap (`LIT_SUN_SHADOW_HARD`,
  no blocker search), with the constant depth bias only (`SHADOW_FOLIAGE_BIAS` / `g_shadowFoliage`: no slope scaling and no normal
  offset - a voxel hit lies a small depth step from its own caster). (A fade of a leaf's shadow with the gap to its blocker,
  "Leaf shadow length", was dropped: the self-shadow march does that work.)
* **A swaying point of LitTree takes its sun shadow at its position BEFORE THE SWAY.** The shadow casters bend by the
  trunk alone (`treeWindTrunkOffset`), so a leaf that sways would move through its own tree's shadow. The LitTree VS
  (`instanced_indirect.vs.glsl` with `TREE_ORIGIN`) outputs `out_windSway` at location 10: the wind's offset
  without the trunk's part (`treeWindVertex`'s `outSway`) - the branch sway + the leaf flutter.
  `sunShadowFirstTree` looks the shadow up at
  `pos - in_windSway`. **The trunk's bend stays in the lookup**: the casters have it too. Nothing else uses the rest
  position (the shading, the fog, the GI stay on the swayed point).
* **The near bark (LitOpaque) takes its shadow where
  it is**: the sway on the generic lit variant was 3 interpolated components of every lit mesh (lit FS 23 -> 20
  inputs) for a bark whose sway is small beside the leaves'.
