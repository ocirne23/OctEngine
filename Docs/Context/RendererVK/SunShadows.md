# Sun shadows: the cascade map, its draw cost, long-range shadows

The sun's shadow on geometry: the shadow map (four cascades in one multiview pass), which casters are drawn, the terrain's
shadow LOD, what the pass costs and what did not help, and the terrain height march that takes over past the cascades.

**Code:** `Code/RendererVK/Private/Objects/ShadowMap.cpp`, `Code/RendererVK/Private/Pipeline/ShadowMapGraphicsPipeline.cpp`,
`Code/RendererVK/Private/Pipeline/ShadowCullComputePipeline.cpp`; `Assets/Shaders/Mesh/instanced_indirect_shadow.cs.glsl`, `shadow_depth.*.glsl`,
`Assets/Shaders/Lighting/shadows.inc.glsl`, `Assets/Shaders/Terrain/terrain_height.inc.glsl`. Tweaks: "Shadows"
(`ShadowParams`).

**See also:** [Lighting.md](Lighting.md) (the scene focus that the cascades centre on, the `shadowParams` preset),
[CloudShadows.md](CloudShadows.md) (the clouds' shadow), [Atmosphere.md](Atmosphere.md) (the terrain shadow in the air).

## Long-range sun shadows (the terrain march)

"Shadows/Terrain march start (m) / bias (m) / spread". Past the PCSS "Max distance (m)" and "RT/TLAS Range", distant pixels
cone-march the baked terrain height cascades (`terrainSunVisibility` in `terrain_height.inc.glsl`) and take `min` with the
shadow term.

**The march fades in inside cascade range, so the handover is seamless.** Steps double from "Terrain march bias", which is
also the self-shadow bias. **Deterministic — no jitter, no temporal integration.**

## The shadow map

`SHADOW_MAP_RESOLUTION` (Layout.ixx) 4096² **D16** x `NUM_SHADOW_CASCADES` (4) layers - 128 MiB (D32: 256), ONE copy
(`RendererState::m_shadowMap`, not per frame slot; the near grass cascade's map too).

* **One copy, the pass dependency.** Only the GPU writes and reads it, all inside one frame (the lit passes, ocean, river:
  fragment; the fog scatter and the GI probe trace: compute), the frames run in order on one queue, and the pass's EXTERNAL
  dependency (ShadowMap.cpp) waits for every earlier fragment / compute read before it writes - the previous frame's included.
  **A reader in another stage must join that dependency's source stages.** A copy per frame slot cost 272 MiB more (the two
  maps) and bought nothing.
* **D16:** the cascades are orthographic, so the depth is linear - one step = the slab / 65536, and every slab carries the
  4000 m "Caster pad": ~6 cm per step in each cascade, under the texel past the first one. The rasterizer's constant bias
  (1.25 steps, ShadowMapGraphicsPipeline) covers the step; first in line if acne or detached contact shadows show near the
  camera.
* The cascades are ONE MULTIVIEW pass over ONE caster list (the cull packs each caster's cascade mask; the VS makes the
  triangles of the other cascades degenerate).

## Draw cost

The pass is nearly all TERRAIN, and it is VERTEX-bound, not raster-bound: with every terrain triangle made degenerate it
still cost ~70% of its time (sandbox, 1440p).

### The terrain's shadow LOD

"Shadows/Terrain half-res from (m)" 300, "Terrain quarter-res from (m)" 1000; the node's near side from the focus: the shadow
cull gives a far node a coarser shared index range over the same vertices, every 2nd or every 4th (`terrainNodeIndices`
stride, `setTerrainShadowIndices`, `u_terrain_shadowIndices`), so only those vertices run. By distance and not by the cascade
mask: a near cascade's box reaches far up-sun and takes in distant nodes. A coarse caster differs from the surface it shades,
so a value too low shows as false self-shadow on slopes.

### Only the casters the view can see the shadow of (`casterShadowInView`)

In instanced_indirect_shadow.cs.glsl; the far ring's trees likewise in tree_voxel_far.cs.glsl, THE FAR SHADOW CASTERS (see
[TreeShading.md](TreeShading.md)). The cascades lie all around the scene focus, but only what the view draws reads them: the
lit pixels, the fog's froxels, the water. **The GI's sun is RAY TRACED** (`sunVisibility` in gi_probe_trace.cs.glsl), so no
off-screen reader exists.

A caster's shadow volume is its sphere swept along the light's travel for its REACH (`casterShadowReach`): down to the lowest
ground a shadow can be seen on (`SHADOW_LOW_GROUND` 200 m below the sea level, or below the camera where that is lower), at
most three times the cascades' range; a tree, which stands on the ground it shades, at most 6 x its radius x the sun's
cotangent + 20 m. Outside one view-frustum plane with both ends of that sweep = culled.

A view over a dense forest, 13:00: the shadow draw 1.08 -> 0.47 ms (far ring 0.36, the near trees and the terrain 0.35).
Checked at 07:00 and 18:18 against the uncut pass: the same picture.

### In a forest

**The trees are the other half of the UNCUT pass** (1.10 ms; 0.49 ms with no trees). With EVERY caster made degenerate that
pass still costs 0.56 ms: the vertex work again. The alpha test of the trees' shadow billboards is 0.13 ms, their raster
0.31 ms. The casters' vertex MATH is not the cost: the far casters' shader without the wind bend (a third of its code) took
the same time. Bushes and rocks cost nothing here.

### Tried, and what is left

* **Tried and REVERTED: one draw list + one single-view pass per cascade.** Slower (the shadow draw and the cull both went
  up): on this hardware the multiview views SHARE the vertex work, so per-cascade lists only multiplied it.
* No effect either: a smaller "Shadows/Caster pad (m)", dropping terrain chunks from the coarser cascades where a finer one
  covers them (the masks change, the vertex work does not), and column-strip chunk indices for better post-transform reuse
  (vertex reuse is not the limit).
* What is left: caching the static casters' cascades.
