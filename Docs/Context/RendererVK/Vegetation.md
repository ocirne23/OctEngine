# Vegetation: overview, the canopy map, the wind, tree wind

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

The index of the vegetation docs, and what the plants share: the canopy map (sky occlusion under the trees), THE wind (one wind for grass, trees,
weather, fog, clouds, ocean) and the procedural trees' wind sway.

**Code:** `Assets/Shaders/Trees/canopy_occlusion.inc.glsl`, `Trees/tree_wind.inc.glsl`, `Common/wind.inc.glsl`,
`Terrain/grass_wind.inc.glsl`, `Mesh/instanced_indirect.cs.glsl` (writes the tree's wind); tweaks "Trees/Canopy sky occlusion", "Sky/Wind"
(`WindParams`), "Trees/Wind" (`FoliageParams` wind*).

## The vegetation docs: to change X, read Y

| To change | Read |
|---|---|
| Grass placement, rings, LODs, tufts, grass types, seed stalks, blade geometry, the grass cull | [Grass.md](Grass.md) |
| Grass colour and light, root occlusion, blade shadows (the near grass cascade), the far grass on the terrain | [GrassShading.md](GrassShading.md) |
| Pebbles, branches, mushrooms, cacti, flowers: the GPU placement and the draws | [GroundClutter.md](GroundClutter.md) |
| The far-tree volume: the layout, tree floors, what is baked, the bake over frames | [FarTrees.md](FarTrees.md) |
| The far-tree volume: the march, its light, pixel skip, half res, fog and cloud composite, the hand-over distance | [FarTreeShading.md](FarTreeShading.md) |
| The canopy map, the wind, the trees' sway | this file |
| Tree and leaf materials, the voxel trees | [TreeShading.md](TreeShading.md) |
| The tree species, pieces and world records (CPU) | [Procedural Trees.md](../Procedural/Trees.md) |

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
  under the crowns blends toward it ("Weather/Snow/Canopy snow blend"; the site map in [SnowShelter.md](SnowShelter.md)).
* **The height** is the includer's `LIT_CANOPY_HEIGHT`: `0.0` for what lies on the ground (the terrain, the grass, the
  clutter), the fragment's height over the tree's origin for LitTree (the origin read from the tree's instance record
  there, not interpolated), the hit's height up the box for the voxel tier. Without the define (generic meshes, the near
  bark on LitOpaque, rocks): the world height minus the terrain height map's, fetched ONLY under a canopy (cover > 0).
* **What it is for:** the GI probes carry the same occlusion at their spacing (2 m at the scene focus, x 2 per
  cascade), which cannot tell one crown from the next tens of metres out. **Both act on the same light**: under a
  closed canopy the probes are darker already, so the tweak is a share, not a physical value.
* **What it cannot do:** it is top-down. A crown gets a vertical gradient (its lower leaves under the canopy above
  them) and a short tree under tall ones goes dark, but two crowns of the same height side by side do not shade each
  other, and a crown's top never changes.
* The map's sampler repeats: nothing is read past the square, and the term fades out over its outer 5 %.

## The wind (`WindParams`, "Sky/Wind", `u_weather`)

ONE wind for everything that moves with it: "Speed (m/s)" (default 2), "Direction (deg)" (the direction the wind blows
TOWARDS, from +X around +Y; default 250), "Gust strength (m/s)" and "Gust size (m)".

**No reader keeps its own speed or direction**: a new wind-driven effect reads `u_weather` (or `getWindParams()` on
the CPU) and scales it. Its readers:

| Reader | How |
|---|---|
| Weather particles (rain, snow) | `weatherWindAt` (particle.inc.glsl) + the rain's own "Particles/Wind sheet *" |
| Trees, grass, flowers | `vegetationWind` (`wind.inc.glsl`; the flower stems through the grass's `grass_wind.inc.glsl`): the mean + a 2D GUST VECTOR, each component two analytic waves travelling downwind (1.2 / 0.46 x the gust size long). The gusts turn the wind rather than cancel it (a signed gust along the mean left many trees still at a low mean). Grass adds its small-scale ripple (value noise moving with the mean wind), both "per m/s" ("Grass/Wind/Bend (per m/s)", "Ripple (per m/s)"), in blade heights x h² / (h² + "Stiff height (m)"²) (`grassTip`, 0.2 m: a short blade is stiffer - without it a 5 cm blade bent as flat as a tall one) |
| Fog | the noise drifts along the direction at the speed (`u_weather_windSpeed`), world - drift: WITH the wind |
| Clouds | direction, speed x "Sky/Clouds/Wind speed scale" (3.5) |
| Ocean (Procedural) | `Renderer::getWindParams()`: speed x "Ocean/Waves/Wind speed scale" (2.5) = the U10, the heading + π (the spectrum's convention) |

## Tree wind (`tree_wind.inc.glsl`, "Trees/Wind" tweaks, `FoliageParams` wind*, `u_foliage_wind*`)

Vertex-shader sway of the procedural trees in THE wind (above). **No textures, no per-tree or
per-vertex memory**: the gusts are `wind.inc.glsl`'s, and the per-vertex data rides the free MAGNITUDE of the
tangent's w (RenderMeshData: texCoords.z in (1, 2) = a tree mesh vertex's payload; >= 2 = the voxel box (2.5,
Procedural `TREE_VOXEL_BOX_WIND_CODE`), which means "tree" too; 1 = no wind).

### The layers

* **Trunk** - lean ("Bend" x speed²) + sway, x (local height / "Reference height (m)")², the vertex dropping so the
  tree keeps its length. From the mesh-local height alone, so the mesh and the voxel box bend alike (the crossfade
  stays aligned: the box has rings up its height for the curve, and its march ray takes the bend as a shear - "THE
  TRUNK'S BEND MATCHES THE MESH'S" in [TreeShading.md](TreeShading.md)). The shadow billboard's cards have no vertex
  between their bottom and top: they shear straight. The only VERTEX layer of the voxel box, and the only layer of the
  shadow pass.
* **Branch** - meshes: the module bends with the placement's phase, the level-1 sub-branch on top with its own (both
  weights 0 at their root: continuous joints).
* **Leaf** - the leaf cards' tip vertices along the card normal, a phase per card.
* **No layer fades with the distance**: a mesh tree ends where its voxels start, and every layer runs wherever it is drawn.
* **The voxel tier's own** - not a vertex layer: "Voxel sway" (one offset per march ray, the crown moving in clumps;
  "Voxel sway gain per 100 m" adds more on the far trees). See the crown's sway in [TreeVoxelMarch.md](TreeVoxelMarch.md).

**Per species** (`.tree` `Wind Trunk / Branch`): `TreeCullType::wind` holds the two scales (4.12 fixed point each,
`treeCullWind`); the main cull multiplies them into the tree's wind (below). The shadow cull packs the trunk
scale x 32 into bits 8..14 of `alphaTexIdxCascadeMask` (bit 7 = a tree's SHADOW BILLBOARD, for its
mask's depth; the cascade mask is the low 7 bits). Both culls grow the wind reach by the larger scale above 1. The leaf
flutter keeps the global settings.

### Who applies it

* `instanced_indirect.vs` applies it to any vertex whose payload says so (`treeWindPayload`) and adds last frame's
  offset minus this frame's (`u_foliage_windPrevTime`) to the motion vector.
* The shadow casters' vertex shaders apply the trunk layer (`treeWindTrunkOfTree` + `treeWindTrunkBend`): `shadow_depth.vs` to
  the casters the shadow cull marks as trees (bit 15 of `alphaTexIdxCascadeMask`; `shadow_caster.inc.glsl` names the bits
  `CASTER_*`), and `tree_shadow_depth.vs` / `tree_shadow_far.vs` to every caster they draw.
* Both culls grow a tree's bound by `u_foliage_windReach` (the reach at the strongest gust, from the UBO build).
* **The TLAS stays static**: RT shadows / GI / reflections see unswayed trees.

### A tree's wind is worked out per tree, not per vertex (`TreeWind`)

tree_wind.inc.glsl: everything that is the same for all of a tree's vertices - the gusts at its origin
(`vegetationWindVector`: 4 sines), the trunk's lean + sway at the reference height (`treeWindTrunk`: 2 sines), the species'
scales and the tree's phase - at this frame's time, and as the DIFFERENCE to last frame's for the motion vectors
(`treeWindOfTree`). The trees work from the wind VECTOR (the direction x the speed is the vector: no normalize, no divide).

* **The main cull writes it into the tree's record** (`treeWindPack`): a tree never moves and is never skinned, so
  the record's three "last frame" fields are free. `prevPosScale` = (the trunk vector xy, the branch amplitude, w =
  -(1 + the phase's step of 1024)); `prevQuat` = the wind and its difference, two halves each;
  `prevVertexDelta` = the trunk's difference, two halves. **w <= -1 marks a tree record** (`treeWindIsRecord`; 0 = a
  node that did not move, > 0 = last frame's scale). The differences keep their precision in a half; two absolute
  values did not. Worked out per drawn record, at the write: held across the record loop it took the cull from 51 to
  60 registers. A rock of the tree set gets "did not move" and no wind.
* **A vertex** (`treeWindVertex`) scales the trunk vector by its height's share (`treeWindTrunkShare`: (height / ref
  height)², and the drop from the vector's squared length) and adds its branch's sway (`treeWindBranch`, 3 sines a
  time) x the amplitude - no gust, no trunk sine, no distance per vertex. **The sway (`treeWindSway`:
  branch + leaf) comes FIRST and the trunk's part last**, and the sway alone goes out as `outSway` (the sun shadow's
  lookup, [TreeShading.md](TreeShading.md)): nothing of the trunk is held across the sway (the register counts:
  "Statement order" in [ShaderCost.md](ShaderCost.md)).
* **The voxel tier takes the trunk's bend alone**, from its tree's record (every instance of LitTreeVoxel is a tree
  record: no record test, no per-vertex wind path): the rectangle covers the box moved by its top's bend
  (`treeWindTrunkBend`), the fragment shaders shear their ray (`treeVoxelBoxShear`) and the lighting works out the
  motion at the hit (`treeWindTrunkVertex`). **The far voxel trees have no wind**: they stand still.
* A node with a wind payload that is no record calls `treeWindOfTree` per vertex; the shadow casters work the trunk
  vector out per vertex (`treeWindTrunkOfTree` + `treeWindTrunkBend`; the voxel caster: as one shear per tree).
