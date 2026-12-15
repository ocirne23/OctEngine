# Tree materials and foliage shading

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

How a near tree (its bark and leaf MESHES) is shaded: the tree pipeline variants, the leaf look (roughness, specular, patches, sky wrap),
the light through the leaves (transmission), the leaves' sun self-shadow, RTAO on trees and the ray masks, and the distance fade.

**Code:** `Assets/Shaders/Mesh/instanced_indirect_tree.fs.glsl`, `Mesh/instanced_indirect.vs.glsl` (`TREE_ORIGIN`),
`Assets/Shaders/Trees/`: `leaf_look.inc.glsl`, `tree_leaf_sun.inc.glsl`, `tree_fade.inc.glsl`, `tree_type.inc.glsl`; tweaks "Trees"
(`FoliageParams`, Settings.Render).

**See also:**

| File | Content |
|---|---|
| [TreeVoxels.md](TreeVoxels.md) | The voxel tier: the two passes, its lighting, the far voxel trees |
| [TreeVoxelMarch.md](TreeVoxelMarch.md) | The voxel march: the rectangle, the ray, the sway, the cost, what was tried |
| [TreeShadows.md](TreeShadows.md) | What a tree casts: the shadow billboard, the voxel casters, the far casters, the shadow lookup |
| [TreeRecords.md](TreeRecords.md) | The tree set: records, types, the culls, the TLAS |
| [Vegetation.md](Vegetation.md) | The canopy map and the tree wind |

## The tree variants (`LitTree`, `LitTreeVoxel`)

The tree code lives in its own fragment shaders, so it never sets the register count of
LitOpaque / LitMasked (instanced_indirect.fs.glsl, which has no tree code at all). A tree draws as its MESHES or as its
VOXELS - two variants:

* **`LitTree`** (variant 14,
  `instanced_indirect_tree.fs.glsl`, the lit VS with `ALPHA_MASK` + `TREE_ORIGIN`): the procedural tree MESHES
  (TreeSystem: the leaf clusters and every bark / leaf crossfade copy) - LitMasked's path + the distance fade + the leaf
  terms (below).
* **`LitTreeVoxel`** (variant 15, `instanced_indirect_tree_voxel.fs.glsl` on the sky's full-screen
  VS): the LIGHTING of the VOXEL TIER ([TreeVoxels.md](TreeVoxels.md)), whose march draws in a pass of its own.

The distance fade is shared
(`tree_fade.inc.glsl`); **keep the leaf terms of the two `main()`s in step.** All their values live in
`Globals::settings.foliage` (`FoliageParams`, Settings.Render; registered
by `Settings::registerFoliage` as the "Foliage ...", "Leaf ..." and "Voxel ..." rows in the "Trees" tweak category) and
ride `u_foliage_*`. A tree's SHADOW BILLBOARD is no lit variant: it draws in the shadow passes only
(`MATERIAL_FLAG_BILLBOARD` in [TreeShadows.md](TreeShadows.md)).

## The leaf look (`leaf_look.inc.glsl`)

The LitTree leaves and the voxel tier:

* **Roughness and normal**: the LitTree leaves take `Trees/Leaf
  roughness` (0.35, a waxy sheen; the cluster normal map gives every leaf its own facing, its slope x `Trees/Leaf
  normal strength` (1; 0 = flat cards)) instead of 0.65.
* **Patches**: both
  variants tint the leaf colour by world-space PATCHES (`leafPatchTint`: two value noises at `Leaf patch size (m)`, 1 -
  ONE lattice, `leafValueNoise2`: each corner hash's low / high 16 bits, 8 hashes, not 16 -
  brightness x 1 -+ 0.6 x `Leaf patch variation` (1), and toward a yellow-green or a deeper blue-green by it): a crown
  in groups of lighter / yellower and darker / greener leaves. No per-card data reaches the FS, so it is world space.
* **Leaf specular curve** (`LEAF_SPEC_NORMAL` + `g_leafSpecN` / `g_leafSpecOn` in `doSunLight`, LitTree only,
  `Trees/Leaf specular curve` 3): a leaf's SUN SPECULAR comes from its own normal - the raw normal map's slope x that,
  the same edge-on bend - while the diffuse keeps the `Leaf normal strength` normal: ONE `doLightSplitH`
  (local_lights.inc.glsl: one H, one Fresnel, one GGX, the diffuse N·L from the other normal; two `doLightH` calls ran
  the GGX twice, and Fresnel with F0 = 0 is not 0 at grazing). A more curved leaf sweeps the highlight over a wider
  range, so some spot on it meets the half vector (a glint); from the shading normal it was a faint even sheen.
* **Leaf specular** (`Trees/Leaf specular` 0.06, LitTree leaves only): the leaves' F0 - the includer's `LIT_SPECULAR_F0`
  (`g_specularF0`, set before `computeLitColor`) in place of the lit core's 0.04: a waxy cuticle's brighter, white highlight.
* **The front sun on the facing card face only** (`g_sunVisMaterial` = smoothstep(0, 0.1) of the interpolated vertex
  normal . L, leaves only, as the terrain's relief gate): the seen face of a leaf lit from behind had half of every leaf
  tilted into the sun by the normal map (x the specular curve), and toward a low sun Fresnel -> 1 turned that half white.
  The back side keeps only the transmission. With `NormalBend` the gate follows the bent vertex normal (both faces lit as
  the crown's shape, as intended).
* **Leaf sky wrap** (`LEAF_SKY_WRAP` + `g_leafSkyWrap` in `computeLitColor`, `Trees/Leaf sky wrap` 0.5): a leaf whose
  (bent) normal faces DOWN takes the GI irradiance of that normal mirrored toward the sky by that much - a thin leaf
  is lit through from the sky behind it; at its own side only it read the dark ground: dark leaves all through the
  crowns. One lookup still.
* **Leaves seen edge-on:** their N is bent toward the viewer until N·V reaches `Trees/Foliage min N.V` (default 0.04,
  `u_foliage_minNoV`, 0 = off) - the leaf cards' bent normals (`Leaves NormalBend`) let N·V approach 0 with N·L > 0, and the sun's
  GGX at grazing (Fresnel → 1, the Smith term growing) lights one leaf near the sun hundreds of times brighter than its
  diffuse: a blinding spot with bloom.

## Leaf transmission (`MATERIAL_FLAG_LEAF`)

Bit 30, **LitTree / LitTreeVoxel only**; LitMasked ignores the flag:
the FS adds the sun THROUGH the leaf, tinted by its colour (formed only where light comes
through) — `saturate(-N·L)` (lit from behind) +
`saturate(V·-L)^focus × glow` (the backlit rim looking toward the sun), × `Trees/Foliage transmission`.

* On the MESH leaves also x the leaf's THICKNESS: 1 - `Leaf
  transmission centre` (0.4) at the midrib, 1 at the rim, from the leaf normal map's A (the RIM, Procedural
  TreeLeafTexture). Tried: the rim from the normal's tilt - each leaf's own random tilt cancels its cup on one half,
  which then read as all centre.
* Its visibility = `mix(1, sun shadow, Foliage transmission shadow)`: a leaf seen from
  the shaded side is in its own crown's shadow, which would leave no glow. The tree's own self-shadow (the march
  through its voxel grid) takes the same share.
* The voxel tier reads these four settings as they are: it has no
  transmission settings of its own. `u_foliage_transmission` /
  `transmissionFocus` / `transmissionGlow` / `transmissionShadow`.

### The order of the leaf terms in the shader (registers)

**The leaf terms are formed BEFORE `computeLitColor`** as one half colour: the light loop is the lit FS's register
peak, and terms formed after it keep the shadow and the surface colour live across it. The
transmitted sun (radiance) then goes IN as `g_litExtraLight` (`LIT_EXTRA_LIGHT`), added to the sum right after the
sun, before the GI and the light loop: kept live across the loop and added after it, it cost the tree FS
16 B of spill (64 / 48 -> 64 / 32). The terrain FS adds its far-grass blade light the same way
([GrassShading.md](GrassShading.md)).

LitTree's leaf and plain shadows share ONE `sunShadowVisibility` call (`sunShadowFirstTree`): two call sites inline
the shadow search twice. A LEAF pixel's shadow is looked up from its SUN side (the bias normal flipped toward the
sun) - the facing reject gives every leaf facing away from the sun 0, exactly the ones the back term lights.
LitMasked uses the plain `sunShadowFirst` (after its discard).

## The mesh leaves' sun self-shadow (`tree_leaf_sun.inc.glsl`, `treeLeafSunLog`)

**The voxel tier's march, on the same grid.** The cascades hold a tree as three flat cards, so a mesh crown had no shading of its
own depth: a LitTree LEAF fragment marches the sun through its tree's voxel grid, from the leaf to the box's side, and the result
goes through the voxel tier's own tweak - `transmittance ^ "Voxel self shadow"` on the direct sun, at `"Foliage
transmission shadow"`'s share on the transmitted sun - so a tree shades itself alike on both sides of the mesh
<-> voxels crossfade.

* **How a leaf finds its grid: THE TREE SET'S TYPE TABLE** (`RenderTreeSet::Type`'s `voxelGrid*`, written by the CPU
  into `TreeCullTypeGpu`; `tree_type.inc.glsl`): per type the grid's box in the tree's own space (min, 1 / size, the
  cube root of its volume), its two textures and its header (resolution, levels, columns). The static-mesh set binds
  the bound set's table at **binding 3** (vertex + fragment; `TREE_TYPES_BINDING`), and a tree's record names its
  type (the main cull, [TreeRecords.md](TreeRecords.md)). No shader fetches a texture to find a grid, and no material links one.
  Every type with a voxel tier has the grid; only a LEAF material's fragments (`MATERIAL_FLAG_LEAF`: the cluster leaves) march it.
* **Per VERTEX, one thing: its GRID coordinate** (`treeLeafGridCoord`, location 6: (local - min) x 1 / size; 0 for a
  type without a grid). The vertex shader reads no material and no texture.
* **Per TREE, nothing is interpolated.** The vertex shader hands on the DRAW SLOT (location 5, one flat uint), and the
  fragment reads its tree's instance record there (binding 1, visible to the fragment stage for it): the origin
  (the distance fade - only on a material that fades - and the canopy height), the rotation and the scale
  (`treeLeafSun`: the sun in grid units per metre + the cube root of the box's volume in world metres; w 0 = no
  grid). Every pixel of a tree shares those two loads. As flat interpolants they were 8 components on every triangle
  of the leaf cards - the smallest triangles of the scene (LitTree FS: 34 -> 27 inputs, with gl_FragCoord).
* **The level** is the voxel tier's (the level whose voxel is about a pixel + "Voxel self shadow coarser levels"),
  but never finer than `LEAF_SUN_MAX_VOXELS` (32 a side), at most `LEAF_SUN_MAX_STEPS` (24), starting ONE step out
  (the leaf's own voxel holds the leaf). Empty bricks are jumped, two steps a wait, as the voxel tier.
* **The cascades are looked up where the sun path LEAVES the box** (+ 0.5 m), past the tree's own caster, as the
  voxel tier does: the march darkens by the tree's own leaves already, and
  its caster would shade it a second time. The exit needs no texture, so it is worked out BEFORE the shadow search;
  the march runs after it, only for a pixel the cascades leave lit - its inputs are the grid interpolant and the two
  loads, taken again at the march (`treeLeafSun` is called at both places), so
  nothing of it is held across the search (LitTree FS 64 / 16 B, as with the flat interpolants). Its result is one
  scalar (the log of the transmittance x the strength).
* Off with "Voxel self shadow" 0, at night (`u_sunLit`), and for a tree without a grid: the leaf then takes the
  cascades at its own point, its own billboard's shadow included.

## RTAO and the trees: rays for the bark, a bake for the leaves

### The ray masks (`RT_MASK_*` / `RT_CULL_*`)

Layout.ixx, shader defines; a ray hits where its cull mask and the
instance's mask share a bit:

| Instance | Mask | Who hits it |
|---|---|---|
| the scene | `0xFB` | |
| a tree's SHADOW BILLBOARD | `0x02` | every ray but RTAO's (opaque rays would hit the whole card rectangles) |
| a tree's BARK mesh | `0x04` | RTAO's rays ONLY (its second TLAS slot, "THE BARK FOR RTAO" in [TreeRecords.md](TreeRecords.md)) |
| a MOVER (`PASS_FLAG_MOVER` on its node: `RenderNode::setMover`) | `0xF1` | every ray but the snow site map's |

RTAO traces with `RT_CULL_AO` (`0x05`), the snow site map with `RT_CULL_SNOW` (`0x0A`: the scene and the cards, not
the bark or the movers - see [SnowShelter.md](SnowShelter.md)), every other ray with `RT_CULL_SCENE` (`0xFB`). **A new ray query
takes one of the three, never a literal.**

### The bark and the leaves

* **The bark** (the trunk, the branches) is real geometry for RTAO within its range: the contact occlusion on the
  ground at the trunk, in the forks, on the bark itself. The BLAS does not sway: a thin branch in strong wind gets
  occlusion from where it stands at rest.
* **The leaves cast no rays and read no RTAO**: not in the TLAS, moving in the wind, a trace from their depth is noise
  (as the grass's). A LitTree leaf fragment writes the NO-AO flag (`motionVectorNoAo`: the trace leaves a hole, no
  ray) and skips the lit core's AO read (`LIT_RTAO_SKIP`, a bool of the includer: the bark beside it reads). The
  leaves' own occlusion terms are the canopy map on the ambient ([Vegetation.md](Vegetation.md) "The canopy map";
  its height is the fragment's height over the tree's origin, the origin read from the tree's record where it is
  used) and the sun self-shadow above. (A baked crown-interior occlusion on the AMBIENT - per vertex on the meshes, the surface
  atlas's A on the voxels - was tried and removed: it showed too little. The voxel tier darkens its COLOUR by its interior instead;
  the mesh leaves have no such value.)
* The voxel FS compiles without the AO read (`LIT_NO_RTAO`) — traced from depth, it is the occlusion of a point
  inside a crown. It writes the NO-AO flag too: no ray for its pixels.

## The distance fade (`MATERIAL_FLAG_DISTANCE_FADE`, `tree_fade.inc.glsl`)

Bit 25, LitTree / LitTreeVoxel only (+ `MATERIAL_FLAG_FADE_IN`, bit 24): a dithered fade over a camera-distance band packed into the
LOW flag bits (start m in bits 0..11, width m in 12..21; `makeDistanceFadeFlags`). Fade-out keeps `dither < 1 − f`, fade-in
`dither ≥ 1 − f`, so an out/in pair over the same band shares no pixel; interleaved gradient noise shifted per frame for TAA.

**The distance is the INSTANCE ORIGIN's** (the tree's base: the LitTree fragment measures it from its tree's instance record, and
only on a material that fades; the voxel march's fragment shader measures it from the tree's record), so a whole tree dissolves evenly over the band. By each
pixel's own distance the band's sphere cut a tree in two - the mesh on its near half, the next tier on its far half - and the voxel
tier showed its crown's dark inside along the cut. `MaterialInfo` stays 16 B (it is redeclared in ~10 shaders).
