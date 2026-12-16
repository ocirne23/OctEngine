# Snow on objects: the layer, the rock shell, the caps

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first, then
> [Snow.md](Snow.md) (the snowpack, where the snow shows).

Snow on everything that is not the ground: the white texture layer on structures, props, bark and leaves (`snowApply`), the swelling
of rocks and dead wood (the rock shell), and the snow's real volume on roofs, walls and props (the caps).

**Code:** `Assets/Shaders/Terrain/snow.inc.glsl` (`SNOW_OBJECTS`, `snowApply`, `snowRockShell`),
`Assets/Shaders/Terrain/instanced_indirect_rock.vs.glsl` / `.fs.glsl`, `Assets/Shaders/Trees/tree_leaf_sun.inc.glsl`,
`SnowCapPipeline` (`Code/RendererVK/Private/Pipeline/SnowCapPipeline.ixx`, `Code/RendererVK/Private/Pipeline/SnowCapPipeline.cpp`), `Assets/Shaders/Terrain/snow_cap_prepare.cs.glsl`,
`snow_cap.vs.glsl` / `snow_cap.fs.glsl`. Tweaks "Weather/Snow": "Objects", "Leaf snow", "Voxel crown snow depth", "Rock shell *",
"Cap*".

**See also:** [SnowShelter.md](SnowShelter.md) (the site map: the catch, the class, the invalidation),
[SnowTracks.md](SnowTracks.md) (the deformation maps that press the shell and the caps), [SnowLook.md](SnowLook.md) (the material and
the sun BRDF).

| On | Geometry | White |
|---|---|---|
| Structures, props, near bark, leaves, voxel trees | none (caps on wide static tops) | the objects' layer |
| Rocks, dead wood, cacti | the rock shell | the rock FS's own copy of the ground rule ([Snow.md](Snow.md)) |
| Roofs, walls, props (static, 0.75 m or wider) | the caps | the caps' FS |
| Units, players | none | the objects' layer, as a crate |

## The objects' layer (`snowApply`, snow.inc.glsl with `SNOW_OBJECTS`)

Called just BEFORE `computeLitColor` (nothing new is live across the light loop) in the lit FS (structures, props, the near bark; not
the blended variant - no snow on glass), the tree FS (bark and leaves) and the voxel trees' lighting FS.

* **The cover** (`snowObjectCover`): 0 unless "Weather/Snow/Objects" (`u_snow_objects`, lockable: locked off, the layer compiles out)
  and a splat set with snow. On a face that holds it (the splat's "Snow slope start / full" on the NORMAL-MAPPED normal's y: up-facing
  crevices first), the climate at the point's own height (the terrain-data map, 4 fetches near), then
  `max(permanent x saturate(3 x catch), the pack at the catch x dry)`; the catch is the site map's, `dry` the ground rule's water gate
  (the data map's water level: no snow on a submerged face).
* **The material** (see [SnowLook.md](SnowLook.md)): the pack's state at the cover's catch (`snowObjectCover`'s `cell`, read past its
  early-outs) gives the albedo and the facets' roughness; the snow relief's normal on a world-XZ projection (`snowObjectRelief`, 1
  fetch) with EXPLICIT gradients (`textureGrad`) of the position taken before the per-pixel early-out (a fetch after a divergent branch
  has no defined derivatives), turned onto the surface's normal (`snowNormalOn`). It replaces the albedo, the roughness and the normal
  by the cover, and takes the metal away.
* With `LIT_SNOW` (the lit and tree FS) it also sets up the snow BRDF (`snowLitSetup`): the glints on what does not move (the lit FS:
  no world delta) and not on leaves; the tree's bark anchors them at its position before the wind's sway.
* **Movers are not told apart**: a unit or a player standing out in the snow collects it on its top faces like a crate (the FS has no
  node bit).

### Leaves and voxel crowns ("Leaf snow")

* **Leaves** (mesh and voxel tiers): no site catch (a crown is its own roof), x "Weather/Snow/Leaf snow" (0.6).
* **The voxel tier** (`snowApplyUp`) takes the crown's whole OUTSIDE as up-facing: its voxels' mean leaf normal faces up only at the
  tips, while the mesh tier's leaves face every way and the up-facing ones hold snow on the crown's bottom too: so on the crown's
  surface (the baked interior 0, x the voxel's leaf share) upN = max(N.y, outside x clamp(1 + 0.15 N.y, 0, 1)) - every face counts as
  up-facing, the faces straight down included (0.85, under the slope rule's start).
  * Deeper than "Weather/Snow/Voxel crown snow depth" (0.05 of the baked interior, 0 surface .. 1 core; faded over 0.15) the leaves hold
    none, so the crown's inside shows through its gaps.
  * It fetches the relief at mip 4 (no derivatives between its hits) and has `LIT_SNOW` without glints (`SNOW_NO_GLINTS`).
* **Mesh leaves take the voxel crowns' outer-shell rule**, so the tiers agree across their crossfade and a vertical leaf card in the
  canopy holds snow: `treeLeafCrownInterior` (tree_leaf_sun.inc.glsl) reads the voxel tier's baked interior at the leaf's grid point
  (`in_treeGrid`) - the type's voxel material's surface atlas alpha, on the level of ~16 voxels a side, 3 fetches, only where snow can
  lie; 0 without a grid or a voxel tier, or in an empty brick. On the shell upN = max(N.y, shell x clamp(1 + 0.15 N.y, 0, 1)), and the
  scale is "Leaf snow" x the shell.
* **The far-tree volume** takes the same leaf snow per ray (`farTreeSnow`, the march: see [FarTreeShading.md](FarTreeShading.md)): the fresh snow's
  albedo by the cover x "Leaf snow", every face up, open sky.

### Not covered

GI and reflection hits (they show the objects without snow), the clutter's meshes (the clutter is buried by the ground's snow
anyway), and the particles' rain shelter (still the rain occlusion map).

## The rock shell (`snowRockShell`, `instanced_indirect_rock.vs.glsl`)

Rocks, dead wood and cacti (one VS, variant LitRock) SWELL by the snow on their top: after the terrain fields (which stay the bare
rock's: the temperature at its own height, the ground for the contact band), each vertex rises STRAIGHT UP by the pack at its
temperature and catch x the ground's slope rule on its normal x the water gate, faded out over the last 20 % of "Weather/Snow/Rock
shell range (m)" (150). "Rock shell" (`u_snow_rockShell`, lockable) and "Depth" gate it.

* **Up, not along the normal**: along it the snow pushed out sideways over a top's rim (an overhang) and a dead trunk's jagged break
  (its splinters' normals every which way) folded through itself.
* **On a CUT face** (dead wood's bare wood: v = 1 + the bark cover, so 1 - bark; a break, a splinter, a sawn top) only a nearly flat
  face lifts (the slope rule tightened to ~15 .. 30 degrees), so the splinters keep their shape.
* The meshes are welded, so the shell does not crack within a level; a LOD switch only pops.
* **The tracks press it**: a foot on a rock's top stamps the deformation maps there (the stamp's ground is the site map's top), so the
  VS adds the same clamped offset as the ground (`snowDeformApply(snowDeformAt(xz), lift)` x `snowDeformFade`: only within twice "Track
  detail range", only on vertices that swell - 2 gathers each), and the rock FS tilts the snow's normal by the fine texel's analytic
  slope (`snowDeformGradient`) x the share x the same fade. A dent is as fine as the rock mesh's vertices; walking past a low rock
  (under 1 m) may press the shell's edge within the foot's radius (one map per xz).
* **The catch** is `snowRockCatch` (`snowSiteCatch` with a looser shelter test, 0.5 .. 1 m): the site map's top over a rock is its BLAS's
  level (the finest), so a coarser LOD's vertex can lie a few dm under it on its own top. The rock FS's white reads the same catch (no
  bare bulge).
* **The cull pads the frustum radius** of every LitRock instance (the tree-set rocks and the stream ones, previews) by the deepest pack
  while the shell can swell (`u_snow_rockShellPad`, instanced_indirect.cs.glsl; the LOD pick keeps the radius). The shadow VS and the
  BLAS keep the bare rock.
* No cap forms on a rock (the site map's class).

## The caps (`SnowCapPipeline`): the snow's volume on object tops

A HEIGHTFIELD over the site map's texels (0.25 m) on every object top: roofs, walls, props. Not the ship (its hull, rails and
structures are movers, landed or not: the trace never hits them). Desktop only, while "Weather/Snow/Caps" and "Depth" are on, snow
lies and the site map holds a trace (`snowCapsLive`).

### Limits

* Only the topmost surface per column (as the snow falls).
* Nothing narrower than three texels (0.75 m: both texels of a 2-wide top are edges and sink; a 3-wide top is a one-texel ridge; rails
  get the texture layer only).
* No cap on movers, masked (LitMasked) or NO_RAYTRACING parts.
* The BLAS is the finest LOD and the texels sample under a ridge, so a roof can poke through a thin cap as its white texture layer.
* Caps cast no shadow and are in no BLAS (the cascades are drawn before the trace).
* VR: none.

### The prepare (`recordSnowCaps`, `snow_cap_prepare.cs.glsl`)

Inline in the primary right after the site trace, every frame: one workgroup per 8 m TILE (32 site texels; `SNOW_CAP_TILES`^2 slots,
slot = tile & 31) of the window the map HOLDS (`committedOrigin`: a frame whose trace did not record never reads a scrolled-in strip),
within "Cap range (m)" (100, at most 105: the data ends at ~110 m) + 16 m of the centre view. It loads the tile + an 8-texel apron
(top, class) into LDS and writes ONE WORD per own texel into a 4 MB buffer (`SNOW_CAP_*`; one buffer for all slots, written after
every earlier frame's cap VS):

* **The depth** s (on every loaded object texel: the edges and the quads read the neighbours' snow) = the pack at the top's temperature
  and its catch (the pass: the top is the column's own) x the slope rule on the TOPS' normal (one-sided across a step) x the water gate,
  x the window's fade (0.38 .. 0.43 window widths from its centre, the edge at 0.5: 97 .. 110 m) and the range's (the last 20 %).
* **The edge**: an object texel whose 4-neighbour holds no cap and is not higher (a roof's edge, the window's), or holds one and lies
  LOWER than the surface's own plane (extrapolated from the opposite neighbour: a steep roof is no edge) by more than "Cap max step (m)"
  (0.3) AND that neighbour's snow (a step its snow buries is no edge).
  * A HIGHER neighbour (a wall, a chimney, a crate on the roof) ends nothing: the snow banks against it.
  * The pitch a texel may differ by on its own roof (the slope allowance): one texel x the tangent of the slope rule's steepest snowy
    slope, at most 4:1.
* **The rounding**: d = the exact distance to the nearest edge texel (a separable search, 7 texels: "Cap edge rounding (m)" at most
  1.75), the profile p = 1 - (1 - x)^2 with x = d / min(rounding, 2 s) (steep at the rim, flat inside), and the cap's height over the
  top `lift = -sink + g p (s + track + sink)`:
  * g = smoothstep("Caps from depth", twice it, s);
  * an edge texel sinks "Cap edge sink (m)" (5 cm) into the top (the texture layer covers the rim line);
  * the TRACKS press it (the coarse deformation map: the same 0.25 m lattice; roof tracks exist since the stamps take the site top as
    the ground).
  * Under 1 cm over the top a texel is not RAISED and sinks too (a track to the roof, the fade-in): no cap lies in a top's plane, so
    nothing z-fights with the texture layer.
* **The quads**: KEEP0 = the 4 corners are object texels, planar within the step (or the lowest corner's snow: a buried step) and spread
  within that + the slope allowance x sqrt 2; KEEP1 / KEEP2 = all the KEEP0 quads inside the 2x2 / 4x4 block (a coarse quad never
  bridges an alley).
* **The draw list** (thread 0): a tile with a raised texel (or a KEEP0 quad into the next tile, whose snow it carries), its 8 neighbours
  inside the window (the VS reads across its edge), in range and in the frustum (its box: the vertices' texel centres, the tops of its
  quads' corners + the highest lift or 1.5 x the deepest snow + the step) goes into its LOD's list (16 B records, by device address):
  * LOD 0 within "Cap full detail (m)" (40, at least 20) of the nearest point, LOD 1 within twice it, LOD 2 beyond - FINER where the
    coarser LOD would drop a raised quad (a narrow top: no pop).
  * Its LOD goes into the LOD TABLE (one uint per slot, reset each frame). A tile with no object texel writes zero words.

### The draw (`snow_cap.vs.glsl`)

`StaticMeshGraphicsPipeline`, the FIRST draws of the opaque phase, before the opaque set (the tops under a cap fail early depth): one
indexed indirect draw per LOD, (32 >> lod)^2 quads of 4 vertices of their own (a static uint16 index buffer), no vertex input, both
faces. The VS reads the record by gl_InstanceIndex, the 4 corners' words and tops; every vertex of a quad reads the same corners, so
they agree:

* KEPT: the LOD's KEEP bit at the quad's min corner and a raised corner;
* BANK (every LOD): the quad crosses a step UP (more than the step x the stride) - the low corners hold the cap, and the high corners
  take the low ones' highest snow where theirs is lower: the cap runs into a wall (hidden by depth) and over a buried crate's rim, and
  leaves no slit at the foot;
* else collapsed to a point.

**A corner's height** (`capCorner`) is a function of its lattice point and the LOD only, so every quad and tile agrees: the words'
height, then one of:

* **the morph** (CDLOD, LOD 0 and 1: over the last 20 % of the LOD's band a point the next LOD lacks slides to the next LOD's surface -
  the mean of its two neighbours along its odd axis, both odd: the quad's 1-2 diagonal; not across a step);
* or, on the tile's border next to a tile drawn COARSER (the LOD table), **the stitch**: the point lies on that tile's edge, between its
  two points there as it places them. A tile drawn finer than its distance (the LOD clamp) therefore never cracks.

The normal: the raw heights at +-stride, one-sided across a drop; a bank quad takes its face's.

### The FS (`snow_cap.fs.glsl`)

* The lit core (SUN_SHADOW_FIRST, LIT_DIELECTRIC, LIT_NO_UNDERWATER, LIT_SNOW; RTAO kept - the contact shade against a wall) with the
  object layer's material (the same relief tap, decode, XZ projection, state and glint lattice as the texture layer the rim sinks into:
  the state at the column's catch, as the roof reads it), the relief turned onto the cap's normal (the rounded rim shades), the snow
  share 1.
* The sun's shadow from at least 2 cm over the top (a sunk rim's rays would start inside it).
* Static: the motion target is write-masked; alpha 1.
