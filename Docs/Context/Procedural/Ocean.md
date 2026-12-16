# The ocean (`OceanGenerator`)

> Part of the Procedural documentation ([`Docs/Context/Procedural/CONTEXT.md`](CONTEXT.md)) — read that first.

The sea: its scale, the water mesh around the camera (the clipmap and its culled sectors), the shore, the height that bodies float on
(buoyancy) and the wind that drives the waves. `OceanGenerator` is the CPU side of the FFT/Tessendorf water; "Ocean*" tweaks.

**Code:** `Code/Procedural/Private/OceanGenerator.ixx` / `Code/Procedural/Private/OceanGenerator.cpp`, `Settings.Ocean` (`Code/Settings/Public/Ocean.ixx`),
`Assets/Shaders/Ocean/` (`instanced_indirect_ocean.vs.glsl`, `ocean_wave.inc.glsl`, `ocean_spectrum.cs.glsl`, `ocean_fft.cs.glsl`,
`ocean_spray.cs.glsl`), `OceanSimulationPipeline` (RendererVK). Tweaks "Ocean", "Ocean/Waves", "Ocean/Shore".

**See also:**

* [OceanShading.md](OceanShading.md) — how the water looks: near-field ripples and roughness, the wave march (wave shadow, crest SSS,
  reflection occlusion), foam, surf, bubbles, the underside.
* [OceanWake.md](OceanWake.md) — the wake field: ripples, bow waves, hull depression, splashes, `Renderer::addDisturber`.
* [WaterSurface.md](../RendererVK/WaterSurface.md) — the GPU simulation passes and the ocean draw.
* [TerrainDataMap.md](TerrainDataMap.md) — the baked map that the shore reads. [Rivers.md](Rivers.md) — the inland water.

## What runs where

`OceanGenerator` is the CPU side. Everything else is on the GPU: `OceanSimulationPipeline` (in RendererVK) simulates the spectrum and
IFFT into displacement, slope and fold maps **each frame, so every parameter is live** (the passes and the map layout: THE OCEAN
SIMULATION in [`WaterSurface.md`](../RendererVK/WaterSurface.md)); the Ocean pipeline variant displaces this mesh and shades it (RT refraction,
Beer-Lambert). Params push through `Renderer::setOceanParams`; **the mesh rebuilds only when ring params change.**

**The ocean bakes NOTHING itself** — the shore's surface weight, surf, swash and the land cull all read the streamer's terrain-data map,
and the GPU passes read the SAME bake the CPU copy comes from, **so the drawn water and the simulated water agree by construction.**

## The shore

**The shore is ONE depth weight on the raw cascade sum** (`oceanSurfaceWeight`, ocean_wave.inc.glsl): 1 in open water, easing to "Swash
amplitude" (× sea-connection × land-height fades) across an approach band sized by "Shoal depth scale". Every cascade is scaled alike, so
the wave's spectral detail is preserved into the beach; there is no per-cascade shoaling, no breaking limit and no waterline floor — the
surface is the wave, and the depth buffer cuts it against the sand. The swash weight (the same base, faded in across the band) gates only
the tongue's backflow.

> **THE FAR FIELD'S SHORELINE IS THE DEPTH TEST, NOT THE MAP.** The map's far cascade is the generator's COARSE stage (one coarse pixel =
> 256 x "Meters per pixel", on ~100 m texels): its shoreline lies hundreds of metres off the mesh's. What CUTS the water at the ground must
> not read it: the VS land cull and the edge fade (`oceanEdgeCover`) run inside the near cascade only.
>
> Past the near cascade the map gives the water LEVEL (the reach rule's drop, on the coarse data:
> [TerrainDataMap.md](TerrainDataMap.md), `applyWaterReach`) and the waves' DEPTH, **floored at "Ocean/Shore/Horizon depth (m)"**
> (`oceanEffectiveDepth`: past "Horizon depth range (m)", and wherever the far cascade answers). Without the floor, real water over coarse
> "land" (depth <= 0) is a flat mirror under full surf foam: a white sheet with the coarse contour's straight edges, which comes and goes
> as the near cascade re-centres. The same floor feeds the displacement, the shading, the surf band, the wave march and the spray. The CPU
> buoyancy mirror reads the near cascade only and has no floor.

## World scale

**"Ocean/World scale" is the ocean's `metersPerPixel`**: every metre-valued ocean tweak is a MODEL metre, and the sea is drawn at model ×
scale (1 = the model sea and **the default**; tuned by eye rather than tied to the terrain's "Meters per pixel"). Applied in ONE place,
`pushOceanParams` (with `oceanWorldScaled` in Settings.Ocean), which fills the scaled `m_params` the renderer gets — **and the CPU
buoyancy mirror reads `m_params`, never the tweak members**, so the two cannot disagree about the scale.

| Quantity | Scaling | Why |
|---|---|---|
| fetch, depth, cascade patch sizes | × s | Froude similarity: with gravity untouched this is the ONE scaling of the JONSWAP/TMA inputs under which wavelengths AND heights both come out × s — the scaled sea is a shrunk copy, not the full-size spectrum aliased into small patches. |
| wind speed | × √s | The velocity half of the same similarity (`U²/(F g)` and the wave-age ratio stay invariant). |
| every other metre (shore depths, cull slack, RT ranges, the wave march's range / distance, horizon offset, steer range, bubble depth / blur, foam texel, **ring cell**) and the foam drift speed | × s | Same world, fewer metres. The ring cell shrinking keeps the clipmap's detail per wavelength and its reach per model kilometre. |
| absorption, "SSS falloff" (per metre) | ÷ s | The same water column in fewer metres, so deep water stays deep-coloured. |
| dimensionless ratios (amplitude, choppiness, the approach-band fraction, swash amplitude, foam thresholds) | — | The break acceleration is a fraction of g, invariant under Froude scaling. |
| sea level | — | The world datum, owned by the terrain. |
| **outside the ocean tweaks:** the "Ocean/Spray *" metres and m/s, the spray `.pfx` size / gravity / turbulence and "Fog/Caustic shore fade (m)" | × s (spray rate per m² ÷ s², "Fog/Caustic depth fade" per m ÷ s) | The renderer reads `OceanParams::worldScale` (`Renderer::getOceanWorldScale`): the sea keeps its model PERIODS, so a speed or an acceleration scales like a length. Applied in the UBO value list (`Renderer::registerUboValues`, RendererUbo.cpp) and, for the emitter, in `ParticleSystem::update`. The underwater fog boundary's offset is NOT a scaled tweak: "Fog/Underwater wave offset" (a ratio) lowers it by × the deepest LIVE wave trough (`getWaveTrough`, world metres already): a higher sea needs a lower boundary, or the murk peeks through the troughs the fog's coarse froxels miss. |

**The periods stay the model sea's.** Froude scaling alone shortens them by √s, and a miniature sea at real-sea speed reads as racing. So
`OceanParams::timeScale` = √s slows the spectrum's clock (`ocean_spectrum.cs.glsl`, the `e^{iωt}` evolution only) back to the model
periods: the sea is the model sea in slow motion, shrunk. The breaking-crest acceleration stays in spectrum time on purpose, so the foam
criterion (a fraction of g) keeps the model look at every scale.

## The geometry clipmap

Concentric square rings ("Ring cell (m)", "Ring resolution", "Rings"), **each with a FIXED world-space cell size that doubles per ring.**

> Because a ring's cell size is constant, every world position inside it samples the displacement maps at a **FIXED mip regardless of
> camera distance — wave shapes do not morph with camera motion.** A radially graded grid, whose per-vertex mip follows distance, does.

**Ring transitions use a CDLOD-style vertex morph baked per vertex** (texcoord = ring cell size + morph weight): over each ring's outer
band, odd vertices collapse onto the next ring's coarser lattice and the sampled mip blends +1, **so the boundary matches the next ring
exactly — seamless by construction.**

A FLAT "Horizon band" ring extends to the far plane so the sea always meets the horizon.

## Sectors

The clipmap splits terrain-node style: ring 0 whole, each outer ring as 8 rectangular blocks around its hole, the horizon band as its 4
sides. **Each is ONE `RenderMesh` + node (no `ObjectContainer`; every sector shares `m_material`,
`RenderMaterial::createForMesh(Ocean, rayTraced = false)`, no LOD chain — the clipmap is its own LOD) with its own SpatialIndex entry**
(`SpatialLayer_Terrain`, userData = `&sector.node | SpatialTerrainTag_Ocean`, `spawnVisible = false`), so the CPU visibility gate and the
GPU per-instance frustum cull drop off-screen water **instead of vertex-shading the whole multi-km disc every frame.**

### The sector grid

* **A grid never moves in memory while a list may name it.** The entries register only after `rebuildGrid` has built the whole vector (no
  more reallocation). A replaced or released grid is RETIRED (`retireGrid`: entries, nodes, meshes released at once; the vector kept in
  `m_retiredGrids` until `visibleCollectGeneration` moves past its value, freed at the top of `update`).
* All sectors share ONE transform, **snapped to a lattice multiple (8 cells) so vertices re-land on the same world positions** as the
  camera moves.
* **Sector borders duplicate identical vertices, so splitting cannot open seams.**
* **Every triangle is emitted in BOTH windings** (`pushTri`), so the back-face-culled Ocean pipeline draws the surface from either side and
  the scene depth holds the nearest face from below too. (A cull-none variant shades every wave crossing along an underwater ray — stacked
  "water planes".) Only the index count doubles. **So `gl_FrontFacing` is always true on the water**; the ocean shader takes the side from
  the triangle's plane instead.

### Culling (`displacementExtent`, "Dry sector cull")

* **Both culls pad their bounds by `displacementExtent()` every frame.** The mesh they were built from is the UNDISPLACED lattice; the
  vertex shader then moves each vertex by the wave height and by the CHOPPY horizontal displacement, which scales with "Choppiness". A
  sector's bounding sphere absorbs some of that incidentally — its XZ half-diagonal exceeds its half-width — and **that spare slack is what
  a high choppiness runs out of**, dropping sectors with their crests still on screen. It shows at the SCREEN EDGES, where the frustum
  planes cut closest to a sector's own sphere.
  * `estimateWaveExtents` (the sparse readback re-scan, every 16th frame, F16C-decoded) also returns the crest and the largest RAW
    horizontal displacement. **Raw on purpose**: the maps store Dx/Dz before the choppiness lambda, so the live tweak scales the padding
    with no re-scan.
  * The CPU side re-registers `baseRadius + extent`; the GPU per-instance cull gets the same number through `u_ocean_displacementExtent` and
    adds it for `PIPELINE_IDX_OCEAN` instances (`instanced_indirect.cs.glsl`) — **frustum test only**, so LOD selection still sees real
    bounds.
* The Spatial Main gate skips off-screen sectors (ocean is `PASS_MAIN` only), and "Ocean/Shore/Dry sector cull" skips sectors fully buried
  AND inside the streamed-mesh radius. Its grid is the map's COARSEST cascade (the coarse generator stage), so "buried" is the vertex
  cull's margin + swash reach + `DRY_COARSE_ERROR` (20 m); a narrow inlet between hills higher than that can still lose a sector. **The dry
  test is the node's pass mask**, set per sector every `update` on main (`PASS_MAIN`, or 0 = the push skips it), so whoever pushes the node
  needs no ocean logic.
* **The horizon band is exempt from BOTH under-terrain culls** — a negated cell size flags its vertices, because its huge triangles break
  the vertex cull's footprint assumption.

### `update`, the push and the job (`render`, `joinRender`)

* **`update` never walks the grid for the push, and mostly not at all.** The re-centering of the sector entries (transform +
  `updateEntry`, padded by `displacementExtent()`) runs only when the snapped position, the sea level or the pad changed, and stays on main
  (an `updateEntry` on a worker could race the pool growth by a later registration in the frame). `update` only prepares the render job's
  input (`m_cameraPos`, `m_renderReady`); **`render(culled)`**, called by `TerrainStreamer::render`, kicks the job.
* The main-visible sectors come from the Spatial hand-over, collect slot 1: the TERRAIN's render job walks it once and pushes the sector
  nodes with the terrain nodes (from that worker; the sectors, masks and transforms hold until the next `update`, after the pre-present
  joins). Culling `Off` makes the ocean's own job push every sector instead.
* **A rebuilt grid draws from the next real stamp on** — one frame without water after a rebuild (rare: the ring tweaks, a far-plane change,
  re-enabling; frozen culling keeps it hidden until unfrozen), accepted over a second push path; the walk skips the old grid's destroyed
  nodes meanwhile.
* **The rest is a job** (`"oceanReadback"`, High, `m_renderCounter`; the culling-Off sector push has its own `"oceanRender"` scope inside; it
  reads `m_cameraPos` and captures only whether it pushes the sectors): the sector pushes only with culling Off, the displacement readback
  copy (`m_dispTile`; buoyancy samples it BEFORE the kick, and the readback slot is stable until present), the sparse wave-extent re-scan
  and the camera water-surface sample.
* `joinRender()` — main.cpp right before present; also `update`, `rebuildGrid` and the dtor — applies the three renderer stores (wave
  trough, displacement extent, camera water surface).

## `sampleWaterHeight` — the buoyancy field

CPU-evaluated from the GPU displacement readback, and **a full CPU MIRROR of the clipmap vertex shader**: the raw cascade sum times the
shore's surface weight, plus the swash backflow. ~2 frames latent — invisible for physics. The App wires it into
`PhysicsWorld::setWaterSurface`, taking the higher of it and the inland water (`TerrainStreamer::sampleInlandWaterHeight`,
[Rivers.md](Rivers.md)).

> **The shader is what you see, the mirror is what floats on it. Changing either without the other is a silent bug** — bodies sink through
> drawn waves, or float on dry sand. (The one part of the drawn surface that is not in the mirror, on purpose: the wake field,
> [OceanWake.md](OceanWake.md).)

Known omissions in the mirror: the ring-matched vertex mip (the readback has one fixed band limit, so the physics surface lacks the finest
detail) and the flow rotation (disabled in the shader; if `OCEAN_FLOW_SAMPLE_ROTATION` returns, it must return here too).

It returns `-FLT_MAX` where there is no water: ocean disabled, readback not primed, or land beyond the swash run-up band. **Inside that
band it returns the live tongue surface, which SINKS BELOW the terrain as the wave recedes — so bodies beach themselves**, and callers
want a plain surface-vs-point test rather than a separate dry check.

`hasWater()` (or `TerrainStreamer::hasInlandWater()`) is the App's global gate for the buoyancy pass, **so no water costs physics
nothing** — the pass otherwise sweeps the whole broadphase every step.

## Wind

The sea's wind is THE wind (RendererVK `WindParams`, "Sky/Wind"): its direction, and its speed x "Ocean/Waves/Wind speed scale" (2.5) = the
MODEL U10 (`windSpeed()`; the surf band, foam drift and calm cap all read it). The dominant spectrum term travels AGAINST
`windDirection`, so the sim takes the heading the wind blows FROM (`baseWindAngle()` = "Sky/Wind" direction + π) and the swell heading is
`swellTravelAngle()` = the wind's own direction. `steeredWindAngle` slews the SIM wind toward the baked shore flow so waves roll inland
("Ocean/Waves/Flow steers wind"). The app hands `swellTravelAngle()` to the terrain's flow bake every frame (`setFlowWindAngle`), so a
wind change reaches the next bake.

> Per-pixel domain rotation is **disabled** in `ocean_wave.inc.glsl` — it creases. Read the comment before reviving it.
