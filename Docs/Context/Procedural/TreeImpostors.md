# Tree impostors: the voxel tier, the shadow billboard, the crossfade

What stands for a tree where its meshes do not: the baked voxel grid that the main pass draws past a distance (far trees, LOD), the crossed
cards with a mask that cast its shadow and that the rays see, and the mesh <-> voxels fade band.

**Code:** `Code/Procedural/Private/TreeImpostor.cpp` / `Code/Procedural/Private/TreeImpostor.ixx` (the bakes, the layouts), `Code/Procedural/Private/TreeSystem.cpp` (`buildFarTier`, `uploadSpecies`,
`createBillboardMaterial`, `createVoxelMaterial`, `applyFadeBands`); shaders `Assets/Shaders/Trees/tree_voxel.inc.glsl`, `tree_card.inc.glsl`,
`tree_fade.inc.glsl`. Tweaks: "Trees" (`Voxel ...`, `Far distance scale`, `Fade width scale`, `Force far`), in
`Code/Settings/Private/Trees.cpp` (the shading ones in `Code/Settings/Private/Render.cpp`).

**See also:**
* [TreeSpecies.md](TreeSpecies.md) - the `Billboard` block.
* [TreeShading.md](../RendererVK/TreeShading.md) - the renderer's side: "THE VOXEL TIER", the far voxel trees, the leaves' self-shadow.
* [TreeShadows.md](../RendererVK/TreeShadows.md) - the shadow casters, "THE BILLBOARD'S DEPTH".
* [FarTrees.md](../RendererVK/FarTrees.md) - the far-tree volume, past the voxels.

## Far representations (which one draws where)

A tree draws as its MESHES or as its VOXELS, nothing else. A species with a `Billboard Distance` (> 0) gives every baked variant two things
for where its meshes do not stand (`buildFarTier`, on the species job):

* **THE VOXEL TIER** ([below](#the-voxel-tier-treesvoxel-impostors)): past the species' band - its distance × `Trees/Far distance scale`
  (default 1) - the MAIN pass draws the variant's voxel grid in its meshes' place. With `Trees/Voxel impostors` off the meshes draw at every
  distance. `Trees/Force far` draws every plant as its voxels.
* **THE SHADOW BILLBOARD**: three crossed cards with a mask. It is the variant's sun-shadow caster and rain shelter at EVERY distance, and
  what the rays see of it. It never draws in the main pass.

A species with `Billboard Distance 0` has neither: its meshes draw at every distance, cast their own shadow and (a tree) get a BLAS.

### The cache key (`treeBakeHash`, `BAKE_VERSION`)

`treeBakeHash` names the cache files by a bake's INPUTS: the species file's text, the variant's index, `BAKE_VERSION` and the size - **never
by the geometry**: its floats differ in their last bits between Debug and the optimized builds (`/fp:fast`), which renamed (and re-baked) the
cache at every config switch. **A generator change that moves geometry must bump `BAKE_VERSION`** (TreeImpostor.cpp), or press
`Trees/Regenerate textures`.

## The shadow billboard

### The cards (`billboardMesh`, TreeImpostor.cpp)

Two vertical cards crossed on the trunk axis - seen along X and along Z; their PLANES pass through x = 0 / z = 0, not the box centre, so the
trunk lands on the crossing - and a HORIZONTAL card across the axis at `TopCardHeight` of the box, seen from above (the shadow under a high
sun, the rain shelter). Both faces of a card read the same strip: a silhouette is the same from both sides. Plain vertices: no wind payload,
no codes (the shadow VS bends every tree caster by the trunk's sway alone).

* **Every vertex's tangent = the CROWN SHAPE's radii** (the cards' half extents): a ray that shades a hit takes its normal from an ellipsoid
  in the cards' box, not from the flat card ([TreeShading.md](../RendererVK/TreeShading.md), `MATERIAL_FLAG_BILLBOARD`).
* **Every vertex's normal = the card's, its LENGTH the card's DEPTH RANGE in metres** (`billboardDepthRanges`: what the mask's depth at 1
  stands for - a vertical card: the box's reach off the trunk axis along its normal; the horizontal card: from the card up to the box's top).
  The shadow pass reads it; no ray does.

### THE MASK (`bakeBillboardMask`)

TWO channels - no albedo, no normal. A small software rasterizer (2×2 supersampled, back faces culled, the leaf texture's alpha tested) draws
each card's view into its strip of one square texture.

**The first channel's value** (`encodeMaskLevel`): **its COVER up to `TREE_CARD_BARK`** (0.75, RendererVK Layout.ixx), and from there to 1 -
solid for certain - WHAT it is: `TREE_CARD_BARK` = leaves only .. 1 = bark only, by the leaf share of its covered subsamples. So leaves are
the cover, clamped, and bark (opaque: its cover is near 1) is about its cover too: **the value is continuous across the alpha test (0.5)**,
which the shadow pass runs on a FILTERED tap. A step at the test (cover 0.51 stored as 1) made the filtered test speckle and flicker as
the tree moved. Do not store a solid texel's kind from the test up
([TreeShading.md](../RendererVK/TreeShading.md), `MATERIAL_FLAG_BILLBOARD`). A ray hit reads the bark share (below).

**The second channel is THE DEPTH**: how far the tree's surface stands off the card's plane, 0..1 of the card's depth range, so the shadow
pass casts from where the tree is and not from the flat card ([TreeShadows.md](../RendererVK/TreeShadows.md), "THE BILLBOARD'S DEPTH"). A
vertical card is drawn from behind too (the same image, the other faces), and its depth is HALF THE THICKNESS between the two surfaces: the
sun lights either side, and one value serves both. The horizontal card: the crown's top above the card (never below it), so its bake takes
`TopCardHeight`. `dilateMaskDepth` spreads the depth 8 texels into the empty texels of each level, never across a strip: a filtered tap at the
crown's edge mixes its neighbours in, and a BC block's two ends are not spent on empty texels.

Cache: `<species>_shadowmask<v>_<hash>.tex` (`SHADOW_MASK_VERSION` in its key: bump it when the bake's output changes).

### Strip layout and mips (`billboardLayout`)

* **Strip layout**: 3 strips, each strip's height rounded DOWN to a multiple of the largest power of two p that leaves ≥ 4 px per strip at
  mip log2(p) — so every strip boundary lands on a texel boundary at every mip and no mip (and no BC block) mixes two cards. 512 / 3: p = 32,
  160 rows a strip, 32 spare rows at the bottom. Mips stop at ~4 px per strip.
* **The mips keep the cover**: a level's cover is the mean of the level below (unscaled), its test runs on that cover × a scale found by
  binary search so the SOLID share of the level equals level 0's (as the leaf clusters' mips) - a crown casts as much shadow in a far cascade
  as in a near one. A level's leaf share and its depth are cover-weighted means.

### The material (`createBillboardMaterial`)

`PieceMeshes::billboardMaterial`, `MATERIAL_FLAG_BILLBOARD`, alpha-tested at 0.5:

* The mask in the albedo slot - BC5, or RG8 without "Compress textures"; RendererVK shows a mask albedo's red in `.a` too, so every alpha
  reader (the shadow casters, the ray queries) takes it from `.a` as any texture's, and the depth stays in `.g`.
* The normal slot holds a **2 x 1 texture of the species' two colours for the rays**: the bark texture's linear mean, then the leaves'
  (× `Billboard AlbedoScale`; a leafless species: its bark for both), stored as their square roots. A ray that shades a hit (GI, the water's
  and the film's reflections) mixes the two by the mask's bark share (`tree_card.inc.glsl`; an empty or thin texel takes the leaf colour: those
  rays treat the whole card as solid).

### What the rays see (GI, RT shadows, RTAO)

**RT (GI, RT shadows, reflections) sees only the shadow billboards** of TREE species, and BUSHES have no BLAS at all (their billboard casts in
the cascades only). **RTAO sees a tree's BARK mesh instead**: a tree's bark is created WITH a BLAS (`uploadSpecies`, `barkRaytraced`) and
stands in the TLAS for RTAO's rays alone, near the scene focus ([TreeShading.md](../RendererVK/TreeShading.md), "RTAO AND THE TREES"). The leaf
meshes have none.

## The crossfade (mesh <-> voxels band)

A band `FadeWidth` × `Trees/Fade width scale` wide (default 2; clamped to 1..1023 m, the material's 10 bits; respawns - the GPU set keeps the
width per type), centred on the species' distance × `Far distance scale`.

* **`Trees/Voxel start (m)`** (default 0 = off; respawns) sets where a TREE's band STARTS, in metres, for every tree species (bushes keep
  their own): `farDistance` stores it unscaled, (start + width / 2) / `Far distance scale`, so the culls and the fade bands, which apply the
  scale, land it there - and a `Far distance scale` change respawns while it is on.
* **Inside the band** (centre distance ± the piece radius) the tree draws its meshes as `barkFade` / `leavesFade` — the same meshes on
  `LitTree` with species materials DERIVED with a distance fade-OUT (`RenderMaterial::derive`, shared textures) — plus its voxels, whose
  material fades IN over the same band. The tree FSs' dither (tree_fade.inc.glsl, RendererVK `MATERIAL_FLAG_DISTANCE_FADE`) gives each pixel
  to exactly one of them; TAA blends the per-frame dither.
* **Outside the band** only one side draws, the meshes on their normal (early-depth) materials.
* **The fade-out copies are per SPECIES** (`Species::barkFadeMaterial` / `leafFadeMaterial`: `RenderMaterial::derive`, shared textures;
  `applyFadeBands` sets their band). They are declared after their sources.
* `applyFadeBands` writes the bands into the material flags (at reload and when the distance scale changes — no reload). The shadow pass has
  no fade: the shadow billboard casts at every distance. `Force far` keeps the hard switch.

## The voxel tier (`Trees/Voxel impostors`)

On by default, for every species with a `Billboard Distance` - trees and BUSHES. Past the species' band the MAIN pass draws a baked variant's
PREFILTERED VOXEL GRID, marched per pixel (RendererVK `LitTreeVoxel`, [TreeShading.md](../RendererVK/TreeShading.md) "THE VOXEL TIER"), up to
the hand-over to the far-tree volume.

* With "Trees/Voxel shadows" (off; lockable: locked off, its caster compiles out of the shadow shaders) the grid is also the tree's sun-shadow
  caster at every distance ([TreeShadows.md](../RendererVK/TreeShadows.md) "THE VOXEL SHADOW CASTERS"); the rays keep the shadow billboard.
* Past the world set's near chunks the renderer draws the records' trees as voxels too ("Trees/Voxel far trees",
  [TreeShading.md](../RendererVK/TreeShading.md) "THE FAR VOXEL TREES"): `updateWorld` hands it the set's chunk coordinates every frame (trees
  only: `RenderTreeSet::Type::farRing` is off for a bush).
* "Trees/Voxel resolution" (32 / 64 / 128 / **256** voxels per axis at level 0 for a TREE; a BUSH takes a quarter, at least 32: it is about a
  metre, and its band starts 20-30 m out) and the toggle both reload. 256: its bake holds ~1 GB of level-0 grids on the CPU while it runs
  (16.7 M voxels, leaves and bark apart). A bake logs "Trees: '<species>' voxels <v> at <res>: <stored> of <all> bricks stored (%), MB".

### The bake (`bakeTreeVoxels`, TreeImpostor.cpp)

In `buildFarTier`, on the species job.

* **The splat:** over `treeVoxelBox` (the tree's box + 1.5 voxels each side), the LOD-0 leaves and bark splatted by PROJECTED area per point
  of a barycentric grid (half a voxel apart: up to 1024 points an edge - with a low limit the points of a large trunk triangle stand further
  apart than a voxel of the 256 grid), each point's weight x the texture's ALPHA there and its colour the texture's (linear): a leaf counts
  half its area (two-sided, random facing), the bark half too (a quarter - a convex body's mean - left the trunks see-through: a surface far
  below a voxel thick is not spread evenly through it). The leaf normals are turned out of the crown (from the leaves' box centre).
* **OPACITY** per voxel = `1 - exp(-area / crossing^2)` for one crossing (the cube root of the voxel's volume), leaves and bark alike.
* **THE BARK BODIES ARE SOLID**: that law is for a cloud of small surfaces, and one bark WALL that crosses a whole voxel gets only ~0.4 from
  it - a trunk is a hollow shell of two such walls, so a ray through it passed in ~40 % of the pixels (worst at a fine grid, where the walls
  are many voxels apart). Where a voxel's bark normals AGREE (mean length >= 0.93: a wall of a body at least ~2.5 voxels thick; around a
  thinner twig they cancel), the voxel one step BEHIND the wall, along the normal, becomes opaque (1) with the wall's colour and normal. The
  wall voxels keep their partial opacity, so the silhouette does not grow.
* **Colour and normal:** then the mean colour and the MEAN normal (short where the leaves face every way), the bark weighted by what the
  voxel's own leaves leave of it, `exp(-leaf area / crossing^2)` - by area alone the branches inside the crown greyed it (a bark-only voxel,
  the trunk under the crown, keeps the bark) - then x `Billboard AlbedoScale`. Colour and normal are dilated two rings into the empty voxels
  (the filter would pull a surface voxel toward black).
* **The INTERIOR** = the smallest optical depth to the box's side along the six axes, over the tree's largest (the voxel tier darkens its
  colour by it: "Trees/Voxel interior darkening").
* **The levels** halve down to 4 voxels: a coarse voxel's opacity is 1 - the MEAN TRANSMISSION through its children along the three axes (12
  two-voxel columns), not the mean opacity, so a dense clump keeps its cover far away; the rest opacity-weighted.

### SPARSE BRICKS: the atlases and the index

(TreeImpostor.ixx "The VOXEL tier", `tree_voxel.inc.glsl`.) The grid is NOT stored whole - most of a tree's box is air. Three textures per
variant, ONE level each (no mip chain: every level's bricks sit in the same atlases and take what they need):

* A level of n voxels is cut into **BRICKS** of 7 voxels a side, CENTRE TO CENTRE: brick k covers the voxel centres 7k .. 7k + 7 per axis, so
  it stores 8 voxels a side and a filtered sample inside it never reads another brick (the shared face is stored by both - a one-sided border,
  x 1.49; a border on both sides of 6 voxels cost x 2.37). A brick whose 8^3 voxels hold no opacity is not stored.
* **The opacity atlas** (one channel: BC4, R8 without "Compress textures"): every stored brick of every level, slot s at column s % cols, row
  s / cols, as its 8 z slices side by side (64 x 8 texels: whole BC blocks). Slot 0 is the HEADER, no brick.
* **The surface atlas** (RGBA, linear: BC3 / RGBA8), half the opacity atlas each way: per stored brick 4^3 samples over the same span (one
  every 2.33 voxels - the colour and the normal change slowly, the opacity carries the silhouette), as two tile sets side by side: RGB the mean
  colour (sRGB-ENCODED: the FS decodes it, with a cubic fit of the curve - at most 0.002 off, no pow) + A the interior, then RGB the mean normal
  x 0.5 + 0.5 + A the LEAF SHARE (the leaves' part of the voxel's seen surface: 1 = leaves only, 0 = bark only - the trunk; an empty voxel
  counts as leaves). The shader's leaf-only terms take it. A sample is the opacity-weighted mean of the voxels under a tent of the sample
  spacing.
* **The index** (RGBA8, exact): texel (0, 0) the header (log2 res, the levels, log2 cols); below it level by level its D^3 bricks (D =
  `treeVoxelBricks(n)` = ceil((n - 1) / 7)): brick (x, y, z) at (x + z D, y), RGB = its slot, 0 = EMPTY. At 256: 1369 x 76. **A = an EMPTY
  brick's REACH**: its distance in bricks (the largest of the three axes) to the nearest stored brick of its level, 1 = a neighbour is stored,
  at most 255; a stored brick's is 0. Every brick nearer than the reach is empty too, so a march jumps that whole cube of air in one step
  (RendererVK `voxelAirSkip`). Two passes over the 26 neighbours per level, exact for this distance.
  Tried, dropped: 64 occupancy bits per brick beside the slot (cells of 2 voxels, so a march reads no opacity in an empty cell): the view
  march went 2.4 -> 3.4 ms, the words held across the loop cost more than the skipped cells saved.
* **Two `.tex` files per variant:** `<species>_treevoxel<v>r<res>_<hash>.tex` (the opacity atlas as its albedo, the surface atlas as its
  normal) and `..._index.tex`, keyed as the shadow masks are plus `TREE_VOXEL_BAKE_VERSION` (bump it when the bake changes). The box is rebuilt
  from the geometry on every load.

### The material and the box mesh (`createVoxelMaterial`)

`PieceMeshes::voxelMaterial`, `MATERIAL_FLAG_LEAF`:

* The opacity atlas in the albedo slot, the surface atlas in the normal slot (`TextureDesc::normalWidth / normalHeight`: its own size); the
  index is a bare linear `RenderTexture` (`PieceMeshes::voxelIndex`).
* **The opacity atlas's header carries the index texture's bindless id** (its first two 4 x 4 blocks = the id's low and high byte, written at
  upload: a BC4 block of two equal endpoints decodes exactly): the shadow casters get ONE texture index (the cull's alpha index), and find the
  index through it (`voxelGrid`); the main pass's two shaders take both textures and the header from the tree's type (`voxelGridOfType`, no
  fetch).
* **A failed upload** of the index or the atlases (no slot, `UINT16_MAX`) logs an error and leaves the variant with NO voxel tier: the header
  would name a descriptor past the arrays (the shader has no guard, the CPU makes sure).
* It takes the band's fade-in in `applyFadeBands`.
* **The box mesh** (`treeVoxelBoxMesh`: the grid's box, 8 corners; its FIRST quad = the bottom face) has no BLAS. ONE box per variant for three
  draws - the tier that crossfades with the meshes, the far voxel trees and the voxel shadow caster - and each draws its first quad alone, as a
  rectangle around the box ([TreeShading.md](../RendererVK/TreeShading.md), "THE VOXEL TIER": the fragment shader finds the ray's entry
  itself). The other corners give the mesh its bounds (the culls) and the box (vertex 0). Keep the first quad first and keep its winding:
  the shadow pipeline culls front faces (`ShadowMapGraphicsPipeline::buildDepthCasterLayout`).
* Tried, dropped: the near box's rings FITTED to the tree's profile (9 rings, each as wide as the tree at its height; it left 69 % (Aspen) to
  92 % (Willow) of the box's side view). The pixels it saved cost less than the triangles it added (the TRAM stall of the tier went 54 -> 75 %),
  and a round crown with a low base gained little.

### A variant's voxel grid is in its type

[TreeShading.md](../RendererVK/TreeShading.md), "THE VOXEL TIER" and "THE MESH LEAVES' SUN SELF-SHADOW": the voxel tier's fragment shader takes
its box from the type, the mesh leaves march the grid for their sun self-shadow.

`uploadSpecies` keeps per variant (`PieceMeshes::voxelGrid*`) the grid's box - from the box mesh on every load, not baked - and the index
texture's header texel (log2 of the resolution, the levels, log2 of the bricks per atlas row). `buildGpuTypes` hands them on with the two
textures' indices (`voxelMaterial.albedoTexture()`, `voxelIndex.index()`) as `RenderTreeSet::Type`'s `voxelGrid*`, for every variant with a
voxel material (a type with a voxel record MUST have them). No material links a grid: every variant draws its leaves with the species' leaf
material, and only a cluster-leaf species' material (`MATERIAL_FLAG_LEAF`) takes the self-shadow.

### Voxel shading tweaks ("Trees")

* "Voxel LOD bias" (+1 = voxels twice the RENDERED pixel's size, half the steps)
* "Voxel march shading rate" (1x1 / 2x1 / 2x2, default 1x1: one march per that many pixels, the lighting per pixel -
  [TreeShading.md](../RendererVK/TreeShading.md))
* "Voxel march noise" (0 = a march with nothing random, nothing for DLSS to resolve - [TreeShading.md](../RendererVK/TreeShading.md))
* "Voxel sharp cells" (on; `u_foliage_voxelSharp`: each voxel covers its OWN cell - a sample reads the nearest voxel's texel, ONE fetch, no
  blend, in every opacity tap: the view, the self-shadow, the mesh leaves' self-shadow and the shadow casters. Off = the trilinear filter: the
  bake writes every surface point into its one voxel, and the filter spreads each voxel's opacity a voxel into its neighbours - fuller clumps
  and silhouette, and a second slice fetch a sample. **The switch is a UBO value: a constant while its tweak row is LOCKED, so only one path
  compiles**; unlocked it is a branch on a uniform)
* "Voxel thinning" (0..0.95, default 0.5: every march's sampled opacity with its extinction x (1 - this), `voxelThin` - the view, the sun
  self-shadow and the shadow casters alike; a crown fuller than its mesh thinned to match)
* "Voxel self shadow"
* "Voxel interior darkening" (the colour x 2 ^ (-2 x this x the baked interior))
* The leaf transmission through the "Foliage transmission" settings as they are (strength, glow, focus; "Foliage transmission shadow" = the
  share of the cascades' shadow AND of the voxel self-shadow the transmitted sun takes); the other "Foliage ..." leaf terms apply as on the
  mesh leaves.
