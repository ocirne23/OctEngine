# OceanGenerator

> Part of the Procedural documentation ([`Docs/Context/Procedural/CONTEXT.md`](CONTEXT.md)) — read that first.

## `OceanGenerator`

"Ocean*" tweaks. The CPU side of the FFT/Tessendorf water.

### World scale

**"Ocean/World scale" is the ocean's `metersPerPixel`**: every metre-valued ocean tweak is a MODEL
metre, and the sea is drawn at model × scale (1 = the model sea and **the default**; tuned by eye rather than tied
to the terrain's "Meters per pixel"). Applied in ONE place, `pushOceanParams` (with `oceanWorldScaled` in
Settings.Ocean), which fills the scaled `m_params` the renderer gets — **and the CPU buoyancy mirror reads `m_params`,
never the tweak members**, so the two cannot disagree about the scale.

| Quantity | Scaling | Why |
|---|---|---|
| fetch, depth, cascade patch sizes | × s | Froude similarity: with gravity untouched this is the ONE scaling of the JONSWAP/TMA inputs under which wavelengths AND heights both come out × s — the scaled sea is a shrunk copy, not the full-size spectrum aliased into small patches. |
| wind speed | × √s | The velocity half of the same similarity (`U²/(F g)` and the wave-age ratio stay invariant). |
| every other metre (shore depths, cull slack, RT ranges, the wave march's range / distance, horizon offset, steer range, bubble depth / blur, foam texel, **ring cell**) and the foam drift speed | × s | Same world, fewer metres. The ring cell shrinking keeps the clipmap's detail per wavelength and its reach per model kilometre. |
| absorption, "SSS falloff" (per metre) | ÷ s | The same water column in fewer metres, so deep water stays deep-coloured. |
| dimensionless ratios (amplitude, choppiness, the approach-band fraction, swash amplitude, foam thresholds) | — | The break acceleration is a fraction of g, invariant under Froude scaling. |
| sea level | — | The world datum, owned by the terrain. |
| **outside the ocean tweaks:** the "Ocean/Spray *" metres and m/s, the spray `.pfx` size / gravity / turbulence and "Fog/Caustic shore fade (m)" | × s (spray rate per m² ÷ s², "Fog/Caustic depth fade" per m ÷ s) | The renderer reads `OceanParams::worldScale` (`Renderer::getOceanWorldScale`): the sea keeps its model PERIODS, so a speed or an acceleration scales like a length. Applied in the UBO value list (`Renderer::registerUboValues`, RendererUbo.cpp) and, for the emitter, in `ParticleSystem::update`. The underwater fog boundary's offset is NOT a scaled tweak: "Fog/Underwater wave offset" (a ratio) lowers it by × the deepest LIVE wave trough (`getWaveTrough`, world metres already): a higher sea needs a lower boundary, or the murk peeks through the troughs the fog's coarse froxels miss. |

**The periods stay the model sea's.** Froude scaling alone shortens them by √s, and a miniature sea at
real-sea speed reads as racing. So `OceanParams::timeScale` = √s slows the spectrum's clock
(`ocean_spectrum.cs.glsl`, the `e^{iωt}` evolution only) back to the model periods: the sea is the model
sea in slow motion, shrunk. The breaking-crest acceleration stays in spectrum time on purpose, so the
foam criterion (a fraction of g) keeps the model look at every scale.

### The geometry clipmap

Concentric square rings ("Ring cell (m)", "Ring resolution", "Rings"), **each with a FIXED world-space cell size that
doubles per ring.**

> Because a ring's cell size is constant, every world position inside it samples the displacement maps
> at a **FIXED mip regardless of camera distance — wave shapes do not morph with camera motion.** A radially graded
> grid, whose per-vertex mip follows distance, does.

**Ring transitions use a CDLOD-style vertex morph baked per vertex** (texcoord = ring cell size + morph
weight): over each ring's outer band, odd vertices collapse onto the next ring's coarser lattice and
the sampled mip blends +1, **so the boundary matches the next ring exactly — seamless by
construction.**

A FLAT "Horizon band" ring extends to the far plane so the sea always meets the horizon.

### Sectors

The clipmap splits terrain-node style: ring 0 whole, each outer ring as 8 rectangular blocks around
its hole, the horizon band as its 4 sides. **Each is ONE `RenderMesh` + node (no `ObjectContainer`;
every sector shares `m_material`, `RenderMaterial::createForMesh(Ocean, rayTraced = false)`, no LOD chain — the
clipmap is its own LOD) with its own SpatialIndex entry** (`SpatialLayer_Terrain`, userData =
`&sector.node | SpatialTerrainTag_Ocean`, `spawnVisible = false`), so the CPU visibility gate and the
GPU per-instance frustum cull drop off-screen water **instead of vertex-shading the whole multi-km
disc every frame.**

* **A grid never moves in memory while a list may name it.** The entries register only after
  `rebuildGrid` has built the whole vector (no more reallocation). A replaced or released grid is
  RETIRED (`retireGrid`: entries, nodes, meshes released at once; the vector kept in `m_retiredGrids`
  until `visibleCollectGeneration` moves past its value, freed at the top of `update`).
* All sectors share ONE transform, **snapped to a lattice multiple (8 cells) so vertices re-land on the same
  world positions** as the camera moves.
* **Both culls pad their bounds by `displacementExtent()` every frame.** The mesh they were built from
  is the UNDISPLACED lattice; the vertex shader then moves each vertex by the wave height and by the
  CHOPPY horizontal displacement, which scales with "Choppiness". A sector's bounding sphere absorbs
  some of that incidentally — its XZ half-diagonal exceeds its half-width — and **that spare slack is
  what a high choppiness runs out of**, dropping sectors with their crests still on screen. It shows at
  the SCREEN EDGES, where the frustum planes cut closest to a sector's own sphere.
  * `estimateWaveExtents` (the sparse readback re-scan, every 16th frame, F16C-decoded) also returns the
    crest and the largest RAW horizontal displacement. **Raw on purpose**: the maps store Dx/Dz before
    the choppiness lambda, so the live tweak scales the padding with no re-scan.
  * The CPU side re-registers `baseRadius + extent`; the GPU per-instance cull gets the same
    number through `u_ocean_displacementExtent` and adds it for `PIPELINE_IDX_OCEAN` instances
    (`instanced_indirect.cs.glsl`) — **frustum test only**, so LOD selection still sees real bounds.
* **Sector borders duplicate identical vertices, so splitting cannot open seams.**
* **Every triangle is emitted in BOTH windings** (`pushTri`), so the back-face-culled Ocean pipeline
  draws the surface from either side and the scene depth holds the nearest face from below too. (A
  cull-none variant shades every wave crossing along an underwater ray — stacked "water planes".)
  Only the index count doubles. **So `gl_FrontFacing` is always true on the water**; the ocean shader takes the side
  from the triangle's plane instead.
* The Spatial Main gate skips off-screen sectors (ocean is `PASS_MAIN` only), and "Ocean/Shore/Dry sector cull"
  skips sectors fully buried AND inside the streamed-mesh radius. Its grid is the map's COARSEST cascade (the coarse
  generator stage), so "buried" is the vertex cull's margin + swash reach + `DRY_COARSE_ERROR` (20 m); a narrow inlet
  between hills higher than that can still lose a sector. **The dry test is the node's pass
  mask**, set per sector every `update` on main (`PASS_MAIN`, or 0 = the push skips it), so whoever
  pushes the node needs no ocean logic.
* **`update` never walks the grid for the push, and mostly not at all.** The re-centering of the
  sector entries (transform + `updateEntry`, padded by `displacementExtent()`) runs only when the
  snapped position, the sea level or the pad changed, and stays on main (an `updateEntry` on a worker could race the
  pool growth by a later registration in the frame). `update` only prepares the render job's
  input (`m_cameraPos`, `m_renderReady`); **`render(culled)`**, called by `TerrainStreamer::render`,
  kicks the job. The main-visible sectors come from the Spatial hand-over, collect slot 1: the
  TERRAIN's render job walks it once and pushes the sector nodes with the terrain nodes (from that worker;
  the sectors, masks and transforms hold until the next `update`, after the pre-present joins).
  Culling `Off` makes the ocean's own job push every sector instead. **A rebuilt grid draws from the
  next real stamp on** — one frame without water after a rebuild (rare: the ring tweaks, a far-plane
  change, re-enabling; frozen culling keeps it hidden until unfrozen), accepted over a second push
  path; the walk skips the old grid's destroyed nodes meanwhile.
* **The rest is a job** (`"oceanReadback"`, High, `m_renderCounter`; the culling-Off sector push has its
  own `"oceanRender"` scope inside; it reads `m_cameraPos` and captures only whether it pushes the sectors): the
  sector pushes only with culling Off, the displacement readback copy (`m_dispTile`;
  buoyancy samples it BEFORE the kick, and the readback slot is stable until present), the sparse
  wave-extent re-scan and the camera water-surface sample. `joinRender()` — main.cpp right before
  present; also `update`, `rebuildGrid` and the dtor — applies the three renderer stores (wave
  trough, displacement extent, camera water surface).
* **The horizon band is exempt from BOTH under-terrain culls** — a negated cell size flags its
  vertices, because its huge triangles break the vertex cull's footprint assumption.

### What runs where

Everything else is on the GPU: `OceanSimulationPipeline` (in RendererVK) simulates the spectrum and
IFFT into displacement, slope and fold maps **each frame, so every parameter is live** (the passes and the map
layout: THE OCEAN SIMULATION in [`Terrain.md`](../RendererVK/Terrain.md)); the Ocean pipeline
variant displaces this mesh and shades it (RT refraction, Beer-Lambert). Params push through
`Renderer::setOceanParams`; **the mesh rebuilds only when ring params change.**

**The ocean bakes NOTHING itself** — the shore's surface weight, surf, swash and the land cull all read
the streamer's terrain-data map, and the GPU passes read the SAME bake the CPU copy comes from, **so
the drawn water and the simulated water agree by construction.**

> **THE FAR FIELD'S SHORELINE IS THE DEPTH TEST, NOT THE MAP.** The map's far cascade is the generator's COARSE stage
> (one coarse pixel = 256 x "Meters per pixel", on ~100 m texels): its shoreline lies hundreds of metres off the
> mesh's. What CUTS the water at the ground must not read it: the VS land cull and the edge fade (`oceanEdgeCover`) run
> inside the near cascade only. Past the near cascade the map gives the water LEVEL (the reach rule's drop, on the
> coarse data: [TerrainStreamer.md](TerrainStreamer.md), `applyWaterReach`) and the waves' DEPTH, **floored at
> "Ocean/Shore/Horizon depth (m)"** (`oceanEffectiveDepth`: past "Horizon depth range (m)", and wherever the far
> cascade answers). Without the floor, real water over coarse "land" (depth <= 0) is a flat mirror under full surf
> foam: a white sheet with the coarse contour's straight edges, which comes and goes as the near cascade re-centres.
> The same floor feeds the displacement, the shading, the surf band, the wave march and the spray. The CPU buoyancy
> mirror reads the near cascade only and has no floor.

**The shore is ONE depth weight on the raw cascade sum** (`oceanSurfaceWeight`, ocean_wave.inc.glsl):
1 in open water, easing to "Swash amplitude" (× sea-connection × land-height fades) across an approach
band sized by "Shoal depth scale". Every cascade is scaled alike, so the wave's spectral detail is
preserved into the beach; there is no per-cascade shoaling, no breaking limit and no waterline floor
— the surface is the wave, and the depth buffer cuts it against the sand. The swash weight
(the same base, faded in across the band) gates only the tongue's backflow.

### `sampleWaterHeight` — the buoyancy field

CPU-evaluated from the GPU displacement readback, and **a full CPU MIRROR of the clipmap vertex
shader**: the raw cascade sum times the shore's surface weight, plus the swash backflow. ~2 frames
latent — invisible for physics. The App wires it into `PhysicsWorld::setWaterSurface`, taking the higher of it and the
inland water (`TerrainStreamer::sampleInlandWaterHeight`, [Rivers.md](Rivers.md)).

> **The shader is what you see, the mirror is what floats on it. Changing either without the other is a
> silent bug** — bodies sink through drawn waves, or float on dry sand. (The one part of the drawn surface that is
> not in the mirror, on purpose: the wake field, below.)

It returns `-FLT_MAX` where there is no water: ocean disabled, readback not primed, or land beyond the
swash run-up band. **Inside that band it returns the live tongue surface, which SINKS BELOW the terrain
as the wave recedes — so bodies beach themselves**, and callers want a plain surface-vs-point test
rather than a separate dry check.

`hasWater()` (or `TerrainStreamer::hasInlandWater()`) is the App's global gate for the buoyancy pass, **so no water
costs physics nothing** — the pass otherwise sweeps the whole broadphase every step.

### Wind

The sea's wind is THE wind (RendererVK `WindParams`, "Sky/Wind"): its direction, and its speed x "Ocean/Waves/Wind
speed scale" (2.5) = the MODEL U10 (`windSpeed()`; the surf band, foam drift and calm cap all read it). The dominant
spectrum term travels AGAINST `windDirection`, so the sim takes the heading the wind blows FROM (`baseWindAngle()` =
"Sky/Wind" direction + π) and the swell heading is `swellTravelAngle()` = the wind's own direction. `steeredWindAngle`
slews the SIM wind toward the baked shore flow so waves roll inland ("Ocean/Waves/Flow steers wind"). The app hands
`swellTravelAngle()` to the terrain's flow bake every frame (`setFlowWindAngle`), so a wind change reaches the next bake.

> Per-pixel domain rotation is **disabled** in `ocean_wave.inc.glsl` — it creases. Read the comment
> before reviving it.

### Near-field detail: three shading knobs

The FFT band ends at the finest cascade's Nyquist, and the mesh band-limits the displacement well
above that, so what is left near the camera is a normal map on a smooth surface — the "plastic" look.

* **"Ocean/Shading/Micro roughness"** — the slope variance of everything BELOW the last detail octave (the
  capillary band), added straight into the GGX `alpha²` as `2σ²`. **The LEAN term cannot cover it**:
  LEAN returns the variance the MIP CHAIN removed, which is exactly 0 at mip 0. Deliberately **not**
  scaled by "Glint filtering": that knob trades away filtered variance, and this band was never in the spectrum to
  filter. 0 = a mirror where the detail is resolved.
* **"Ocean/Shading/Crest slope limit"** — `k` in the shading slope's soft limit `s /= 1 + k·|s|`
  (`oceanSampleSurface`). It keeps the near-fold division from exploding into dark creases, but it compresses exactly
  the steep crest faces, so **lower = sharper crests**, 0 = no limit. Only the SHADING slope: `oceanSampleDisplacement`
  has no such limit, so the CPU buoyancy mirror is untouched by this knob.
* **"Ocean/Shading/Detail strength / scale / octaves / rotation (rad)"** — `oceanDetailSlope`: the FINEST
  cascade's own slope field re-sampled at `scale ×` its patch size and added to the shading slope.
  Wave statistics at a shorter wavelength than the FFT band holds, for **one fetch per octave — no extra memory,
  no extra FFT**. "Detail octaves" (1..3, default 3): octave `o` applies the scale and the rotation `o + 1` times
  (`u_ocean_detailOctaves[o]` = cos, sin, 1 / patch, on; the frame's trig is in the UBO).
  * The domain is **rotated**, because an unrotated copy is the same field scaled: its crest lines run
    parallel to the parent's at every point and read as a fractal repeat rather than as ripples. The
    slope is rotated back before `oceanFlowToWorld`.
  * It is **shading only** — never in `oceanSampleDisplacement` — so geometry and
    the CPU buoyancy mirror are untouched, and the shader/mirror rule is not broken.
  * Implicit LOD: a smaller patch makes the uv derivatives correspondingly larger, so the mip chain
    filters this band the way it filters the cascades. **What the mips remove comes back as roughness**: the
    slopes' layer holds their second moments too, so each octave's tap returns its own lost variance (LEAN), added
    to `slopeVar`. No distance fade in the ocean.
  * **The terrain film has its own copy: the FIRST octave only**, with "Detail fade (m)" and no variance
    (`terrain_film.fs.glsl`).
  * It is scaled by the shore surface weight, so it dies into the beach with every other wave term.

The first two are dimensionless (a variance and a slope ratio) and so is the detail strength, scale and
rotation — only "Detail fade (m)" rides the world scale.

### The wave march (`oceanWaveMarch`, ocean_wave.inc.glsl; "Ocean/Shading/Wave *", "Reflection occlusion", "SSS *")

The water is not in the TLAS, so no scene ray sees a wave. The ocean FS marches the cascades' HEIGHT FIELD itself,
twice per pixel, and that is where the surface gets its depth: without it every wave is lit and mirrors the sky as if it
stood alone (the "sheet" look).

* **The march**: from the pixel's rest position along a direction, "Wave march steps" (8) steps that grow
  quadratically, up to where the ray is above the highest crest (`u_ocean_waveExcursion`) or "Wave march range (m)".
  Each step reads the three displacement layers (Dx, h, Dz: one tap per cascade). It returns three values: the soft
  visibility along the ray ("Wave march softness" = the penumbra cone), the METRES OF WATER on the ray, and how
  steeply the ray starts into the water (0 on a face turned to the direction).
  * **EVERY OUTPUT MUST BE CONTINUOUS in the samples.** A value that jumps between two neighbouring pixels draws a
    line on the water, and a value that takes only a few levels draws bands. Check a new term from a HIGH camera
    looking down and from a low grazing one.
  * The origin's height is the sampled field's, not the mesh's band-limited height.
  * **ONE mip per cascade for every sample, the origin's too** (the first step's length, never finer than the pixel).
    Tried and dropped: a mip per step. The origin and the first step then read two different fields, and that
    difference alone, over the first step's centimetres of tolerance, puts the ray "under water" in hard-edged patches.
  * **The path is ALL the water on the ray, integrated exactly**: per step, the part of the step where the surface is
    above the ray, with the surface taken as linear between the two samples. Tried and dropped, each for a visible
    artifact: a sum of whole steps (a few values: bands); a soft "still inside the first wave" weight (a short path
    at the trough edge of a back face, where the true one is the longest: a glowing outline); the distance to the
    FIRST exit (it jumps where one ray comes out of the water for a sample and its neighbour does not: a hard edge
    across a back face).
  * Water of ANOTHER wave counts in the path. The start weight (below) is what keeps a point that is only shadowed
    by another wave dark.
  * **The start weight is a WIDE ramp** (`OCEAN_MARCH_START_SLOPE`, 0.35: the surface's slope past the ray's at which
    it is full), not the visibility's narrow cone: over that one it switched on at once and the trough edge of each
    back face showed as a line. A face that is only just turned from the sun gets almost no glow, which is also the
    physics: light that enters at a grazing angle refracts steeply down, it does not cross the wave.
  * A step's rest coordinate = its world XZ minus the choppy offset of the step before.
  * The pixel-footprint floor on the mip makes the occlusion fade out by itself where the waves go below a pixel;
    "Wave march distance (m)" (1000) only saves the taps past it. In the far field the BRDF's own masking term stands
    in.
* **Toward the sun - "Wave shadow"** (0..1): the visibility multiplies the scene's sun visibility, so the glint, the
  foam's sun and the bubble cloud's sun go dark behind a wave. The body's in-scatter does not take it (it is lit over
  metres of water, not at the surface point).
* **Toward the sun - the crest SSS** ("SSS strength" 4, "SSS power" 2, "SSS falloff (1/m)" 0.5): on a face turned
  FROM the sun, its light comes through the pixel's own wave: scatter colour x sun x
  `exp(-(absorption + falloff) x path) x (1 - exp(-4 path)) x start` x a forward lobe `(V . -L)^power`. The result is a
  soft glow on the steep shadow side of a crest, seen when looking toward the sun: zero on the crest line (no water
  on the ray), brightest at ~0.3 m of water, dark at the foot of the wave, and close to nothing from above (the lobe).
  A lower falloff widens it down the face; a higher power narrows the views that show it. A point that another wave
  only shadows (its own face is turned to the sun: start = 0) gets NO glow: the light that reaches it through that
  wave is refracted away (without the start weight every shadowed trough was a teal patch). It replaced a
  height x back-slope estimate (no thickness: every tall wave glowed alike).
* **Along the mirror ray - "Reflection occlusion"** (0..1): a mirror ray that meets another wave shows THAT WAVE as
  the ray sees it - a face turned to the ray at a grazing angle: 35 % the sky above the horizon (the blur's lobe),
  the rest its body colour. The body colour alone drew dark lines: the other wave mirrors the sky too. It scales the
  traced mirror's weight and the blurred sky share. The ray takes the normal WITHOUT the sub-band detail: the
  march's field does not hold those ripples, and a ripple facet's own ray tests a surface it is not on (thin streaks).
* **Cost**: 2 x (steps + 1) x 3 trilinear taps per ocean pixel inside the distance. Done before the half-float block,
  where only its three results stay live: the ocean FS's registers did not change (96, local 64).
* The top side only (after the underside's early return and the edge fade).

### Foam and bubbles

* **"Ocean/Foam/Bubble depth (m) / Bubble brightness / Bubble blur (m)"** — the entrained-bubble cloud
  (`ocean_bubbles.inc.glsl`). Its coverage IS the foam field's amount (clamped; it also adds
  roughness, amount × 0.35). The cloud is a high-albedo layer "Bubble depth" UNDER the surface, so the water over it
  absorbs the red both ways and it reads **turquoise, not grey** (a mix toward a whitewater colour reads grey). The
  ocean reads its coverage where the refracted view ray reaches that depth (one parallax tap); the terrain film uses
  the same function with the depth capped at its own water, so the hand-over keeps one colour. "Bubble depth"
  is a metre (× s); the brightness is a scale (a separate turbidity scale would be redundant with it).
* **The surf band scales with the WIND** ("Ocean/Foam/Foam wind full (m/s)", `pushOceanParams`): its width
  "Ocean/Shore/Shore foam depth (m)" × smoothstep(0, full, MODEL U10) - off in a calm, full from "full" up. Its cap
  ("Shore foam max") scales only in a near-calm: × smoothstep(0.5, 2 m/s, model U10). The fold / breaking thresholds do
  not scale (shifting them with the wind was tried and dropped).
* **The WORLD-SPACE FOAM FIELD** (`ocean_foam.cs.glsl`, `ocean_foam_field.inc.glsl`,
  `OceanSimulationPipeline::advanceFoamField`). A turbulence term stashed in a cascade's moments is too coarse (metre
  texels over a km patch) and only shows by relaxing the live fold threshold, so aged foam stays on the crests; this
  field replaces it.
  * `OCEAN_FOAM_LEVELS` (3) camera-centred clipmap levels of 512², texel "Foam texel (m)" × 4^level (default 0.4 /
    1.6 / 6.4 model m: ~205 m / 820 m / 3.3 km). They are the ocean MAPS' last layers (`3 × CASCADES + level`, mipped
    by the blit), so any maps sampler reads them - no new binding. Ping/pong state: an R16F image, layer
    = level × 2 + slot.
  * ONE channel: the FOAM AMOUNT (`max(prev × "Foam decay", instant)`, no spread), injected by
    `oceanInstantFoam`. Above "Foam threshold" (its density, below) it draws white foam; the same amount is
    the bubble cloud and the roughness. So decaying foam fades into the turquoise glow. (A second turbulence channel
    with its own decay / spread, and a turbulence-relaxed fold threshold, were redundant and are gone.)
  * The bubble cloud reads the amount BLURRED ("Bubble blur (m)", default 2, × s): a diffuse volume, so
    the separate breaking events merge into clouds instead of texel-sized spots. That read picks a coarse
    mip and reconstructs it with two mips' B-splines (8 taps); a magnified coarse mip read bilinearly
    shows its texels as diamonds.
  * Indexed in DRIFTED REST coordinates, q = rest XZ − drift. The rest (undisplaced) lattice is where a
    parcel sits between orbits, so foam on it rides the waves and STAYS as a crest passes on. The drift
    ("Foam drift (% wind)", along the swell's travel, over the SIM delta) moves the whole frame, never
    resamples, so it never blurs.
  * The CPU state scrolls each level by whole texels (the UBO's `zw` = the compute's read offset). A texel
    change or a frame with the ocean off resets the field. **A texel that SCROLLS IN starts from the next
    coarser level's last-frame state** (bilinear), not empty: at a long "Foam decay" an empty strip takes
    seconds to fill and shows each level's edge as a line trailing the camera. The outermost level
    starts empty (it fades out anyway).
  * The ocean draws `max(crest foam, surface foam × "Surface foam")`; the film does the same inside its
    shore gate. The film samples at its own position (near the shore it is within a displacement of the
    rest lattice).
  * **Coverage is DATA-DRIVEN** (`oceanStuckFoamDensity` / `oceanStuckFoamCoverage`): a threshold
    ("Foam threshold", "Foam edge") on the stuck foam's surface density, `amount / J`. The live fold
    Jacobian J is the displaced area per rest area, so the foam packs where the water converges and
    tears where it stretches. Every cascade is in J, so the edges get detail down to centimetres with no
    pattern. The ocean widens the edge by `fwidth(density)` (AA); the film has no derivatives there and
    relies on its mip-filtered Jacobian taps. The J it reads is `foamJacobian` (`oceanSampleSurface`): the
    finest cascade scaled by "Foam fine waves" (0.5) - at full weight its sub-second waves reshape the foam every frame.
    The film's crest fold and shoreline lace read the same damped sums. **No procedural foam pattern** (a ridged-noise
    lace was rejected: the foam must be data-driven). The field is read through a cubic B-spline where magnified
    (`oceanFoamBicubic`).
  * **The foam's lighting normal** (ocean): its own slope, `macro × (1 − "Foam flatten") + detail ×
    "Foam detail"`. `oceanSampleSurface` returns the sub-band detail slope separately for this. The flatten
    eases only the large waves, whose bent crest facets otherwise go dark, and the detail keeps the foam's
    relief below the geometry (a bump from a lace gradient was rejected).
    **The film's whitewater is the ocean's exact formula** on the same slope rule (`foamSlope` in
    `terrain_film.fs.glsl`, at the OCEAN's normal strength, not the film's normal scale or waviness) with
    `sunSurfaceRadiance()` as the sun, so the two foams meet in one tone.
  * **The surf band's cap** ("Ocean/Shore/Shore foam max") is a soft knee NORMALISED so full lace reaches
    the cap (ocean + film); the bare knee `fm (1 − e^(−x/fm))` stops at ≈ 0.63 even at cap 1 and reads as a grey veil
    beside the fully covering stuck foam. The band's TARGET (nearShore × bore, the waterline term)
    fades the lace in through its fold THRESHOLD only, `b = mix(Fold bias − 0.8, 1.45, target) + Shore
    foam bias`, **never as a coverage multiplier** (multiplied, the band's fade is a half-transparent veil). At
    target → 0 only folds 0.8 past "Fold bias" foam, a subset of the crest foam, so the hand-over has no
    seam. The film keeps `shore` (the land gate) as a multiplier: inland its raw Jacobian is still the full
    open-sea fold field.
  * Not shore-weighted: injection is open-ocean math, so the stuck foam and the milk can show in the calm
    shallows where the waves were damped.
* **`OceanParams::cameraUnderwater`** (`u_ocean_cameraUnderwater`) — set each frame in `pushOceanParams` from
  `sampleWaterHeight` at the camera. `ocean.fs.glsl` takes its UNDERSIDE path only while it is set: a back
  face seen from above is a FOLD (high "Choppiness" overturns the sheet), and it must shade as the top side, not as the
  underside with "foam from below".

"Ocean/RT" tweaks budget per-pixel scene rays.

### The wake field ("Ocean/Wake", `ocean_wake.cs.glsl`, `ocean_wake.inc.glsl`)

What the BODIES in the water do to its surface: a walking unit's ripples, a hull's bow wave and wake, and the depression
of the surface under a hull (the water mesh itself moves; the foam field takes the churn). The ocean, the rivers and the
lakes draw it. `OceanWakeParams` = `Globals::settings.oceanWake` (Settings.Render). **WORLD metres and real gravity, not
the ocean's model units**: the bodies are the world's.

* **THE DISTURBERS** (`Renderer::addDisturber(RendererVKLayout::Disturber)`): ONE record per body per frame, shared with
  the smoke (The disturbers in [Smoke.md](../RendererVK/Smoke.md)) - the body's box (centre, half extents, yaw, corner
  radius), its velocity, `waterSurface` (the water's world Y at the body, `PhysicsWorld::sampleWaterHeight`;
  `DISTURBER_NO_WATER` = not in the water), `air` (the smoke's share), `press` (0..1: how much of its volume shows as a
  depression: a hull 1, legs 0) and `wake` (a scale on its waves). `Renderer::addWaterSplash(position, radius, depth)` is
  a ONE-SHOT disturber: a dent with a ring around it. Any thread, at any time between two presents: the list is a CPU
  array in `FrameSubmission` (`MAX_DISTURBERS` 1024, the tail drops) that present reads and then empties.
* **The feeds**:
  * `PhysicsComponent::disturbWater` (Entity): every dynamic body with buoyancy, every frame while its `wet` bit is set.
    `applyBuoyancy` sets the bit (the body's bottom under the surface, its top not sunk deeper than the body is tall), so
    a body on land pays nothing, and the SIM LOD's buoyancy gate is the disturber's gate. One water sample and two box3d
    reads per wet body per frame. A locked body (a unit, the player) has `wake` 0.4: legs, not a solid column. The edge
    dry -> wet with a fall over 1.5 m/s makes a splash.
  * `GameShip::disturbWater` ([Ship.md](../Game/Ship.md)): the hull's tiers and the keel as boxes, `press` 1.
  * `GameProjectileComponent::drawImpactLights`: an impact on the water, or on the bed under at most 3 m of it, makes a
    splash.
* **THE WINDOWS**: `OCEAN_WAKE_LEVELS` (3) levels of `OCEAN_FFT_SIZE`² texels around THE SCENE FOCUS, level l's texel =
  "Texel (m)" x 4^l (0.125 / 0.5 / 2 m: 64 m / 256 m / 1 km), on whole texels (`advanceWakeField`, in the UBO build).
  They follow the focus only while the sim clock runs: a paused simulation holds its state where it is.
* **THE LEVELS ARE BANDS, AND THE SURFACE TAKES THEIR SUM.** Each level is a wave equation on (height, vertical
  velocity) with its OWN wave speed. AT REST: a deep-water wave 8 texels long, x "Wave speed" (1.25 / 2.5 / 5 m/s). So
  short waves go slowly and long ones fast, as on real water, with a 5-tap stencil per texel. One wave speed for all
  levels gives ripples that leave a walking unit at the speed of a ship's wake.
* **A LEVEL'S WAVE SPEED FOLLOWS THE FASTEST LARGE BODY IN ITS WINDOW** ("Wave front angle (deg)", 25; `m_wakeSpeed`,
  `prepareWakeFrame`): the body's speed x the sine of the angle, never under the rest speed. A body faster than a
  level's waves leaves them behind as a V whose half angle has the sine wave speed / body speed, with all the
  pushed water on the V's front: at the rest speeds a ship at 20 m/s keeps its waves within 7 - 14 degrees of its track,
  and they are gone 20 m from the hull, inside its foam. With the speed tied to the body, its bow wave is a V of that
  angle at any speed, and it reaches 80 m and more. The body = the fastest of the ones at least half as large as the
  largest in the window (a unit that runs past a ship at rest does not count). The speed rises to a faster body's within
  half a second and falls back over several (the waves on their way keep their speed). **Its cap is the level's
  stability bound at the LONGEST step** (0.5 x texel x 30: 1.9 / 7.5 / 30 m/s), not at the frame's own step: the waves
  do not go faster at a higher frame rate. So level 0 (the finest ripples) stays slow under a ship, and past 18 m/s
  level 1's front is narrower than the angle.
* **A body is its FOOTPRINT** on the surface (a rounded rectangle) x how deep its bottom reaches under the surface
  (at most its height; a body all under the water fades out). F(R) = that depth inside the footprint with an edge R wide,
  x a volume rule (a body much smaller than R has the share (inradius / R)², not a disc of R). The softnesses are
  1.5 level-0 texels x 2^k. A level takes F at its own softness LESS F at the next level's:
  * **the depression** = that band x `press` x "Hull depression", taken off the level's height. The sum over the
    levels a point lies in is the sharpest F they hold: the hull's exact outline near the focus, a softer one far away.
  * **the source** = the band of F at twice the softness, NOW less where the body was a step ago (its velocity x dt),
    x "Strength" (1.6: a ship's bow wave is about 1.5 m high beside the hull and 1 m at 20 m), added to the height. The water a moving body pushes aside piles up ahead of it and is missing behind
    it; the wave equation carries both away: the bow wave and the wake. A body at rest makes no wave, and a stamp that
    comes or goes makes none either (no state per body). Per softness the LARGEST footprint counts, not the sum: the
    boxes of one hull overlap.
* **The step** (`OceanSimulationPipeline::record`, beside the column FFT with no barrier between them; one invocation
  per texel per level): the last state from the other ping/pong layer at xy + the texels the window moved; the stamps
  of the texel's BIN; the wave step (symplectic Euler; dt = the sim delta, at most 1/30 s: a lower frame rate
  makes the wake slower, not unstable); a soft limit at "Max height (m)" (3: h / sqrt(1 + (h / max)²)); the damping ("Damping (per wavelength)",
  0.07: short waves die sooner in time, all after the same number of wavelengths - a level-1 front falls to a third
  over about 60 m, a level-2 front over 230 m); the window's
  outer 24 texels take the waves away (no reflection). It writes the state (`RG16F`, layer = level x 2 + slot, as the
  foam's) and **the maps' wake layer** (`3 x CASCADES + FOAM_LEVELS + level`): x = the height to ADD to the surface,
  yz = its slope, w = the CHURN (below). The blit mips it with the rest, so every maps sampler reads it, with no new binding.
* **THE STEP'S COST RULES** (39 registers, 6.0 KB; 55 / 7.0 KB before them; the numbers are the pipeline statistics'):
  * **What a texel does not change is worked out on the CPU** (`WakeStamp`, `WakeLevel`): a stamp holds its amounts with
    the settings' scales in them (`press`, `push`, `hull`), its step back (velocity x dt, already in its own axes), its
    half extents less the corner radius and its inradius squared; a level holds 1 / (2 R) and 0.1 R² of its finest
    softness R (the other three softnesses are 2, 4, 8 x R: constants in the shader), the Laplacian's factor and
    0.5 / texel. The CPU guarantees the bins' counts and indices: the shader checks none.
  * **The state is read with a clamped coordinate, not a range test**: a step writes 0 to the window's outermost texels,
    so a clamp reads the rest state that a texel outside the grid must have.
  * **The stamps' loop runs BEFORE the state is loaded** (only its sums stay live across it), and a stamp whose two
    distances are both past the level's widest softness is left at once.
  * **A hull's distance gradient is taken right after the distance** (two values go on, not the footprint's terms):
    44 -> 39 registers. Tried: the hull's block before the source's with the gradient inside it (47), the step-ago half
    of the source before the hull's block (40).
  * **Tried and dropped: a first-order distance for "where the body was a step ago"** (the distance now + its gradient
    along the step, in place of a second distance function). It is wrong wherever the footprint curves, always to the
    same side: a moving body took water away under itself every step (a unit's net source was -2.3 against 0.0002).
* **The readers' cost rules** (`oceanWakeAt`): the COARSEST level first and the walk ends at the first level that gives
  nothing (the windows are nested, and a sample too wide for a level is too wide for every finer one), so water outside
  the wake costs one window test; the mip is log2(the footprint) less the level's log2(texel) from the UBO (one log2 a
  call); the window's fade is linear. The foam pass reads it first (Terrain.md, THE OCEAN SIMULATION).
* **The frame** (`prepareWakeFrame`, present): `RendererVKLayout::WakeFrame`, one host-visible buffer per frame slot,
  read by device address (the cached recording holds the slot's address: the smoke's `SmokeSimParams` pattern) - the
  constants, the stamps (the `MAX_WAKE_STAMPS` 512 disturbers in the water inside the coarsest window, the LARGEST
  first) and the BINS: per level 16 x 16 bins of 32 texels, each a count + up to 23 stamp indices (a full bin drops the
  smallest). A splash goes into ONE level (the coarsest that resolves it). Three states: a STEP; a HOLD (the sim clock
  stands: the pass only moves the state to the other slot); IDLE ("Linger (s)" after the last stamp, or "Enabled" off:
  the pass returns at its first read and the readers take no tap). The next stamp starts the field from rest.
* **The readers** (`oceanWakeAt(worldXZ, footprint)`, explicit LOD; gated by `u_ocean_wakeActive`, the weight that
  fades out over the last 5 s before idle): the ocean VS adds the height at the vertex's DISPLACED x / z, band-limited to
  the ring's cell; `ocean.fs.glsl` adds the slope at the pixel's own x / z (3 taps, folded into the slope at once);
  `river.vs.glsl` / `river.fs.glsl` the same on the dense near water (a trough keeps the waves' floor);
  `ocean_foam.cs.glsl` takes the churn as instant foam, so a wake's foam sticks, drifts and decays as a breaking
  crest's does.
* **THE CHURN** (the wake layer's w): > 0 = the foam it leaves, at most "Foam" (0.7: under a breaking crest's 1, so it
  is gone sooner and most of its life is the bubble cloud's turquoise); < 0 = the share of the foam there that GOES.
  * the water a body pushes UP per second x "Foam per speed (s/m)" (the bow's side), and a third of that where the
    water falls back behind it (the stern's side);
  * the CREST of a steep wave front (its slope over "Foam slope", where the height is above 0): the bow wave near the
    hull;
  * **none under a hull** (a body with `press`), and the foam under it goes. Without this the foam a bow makes ahead of
    itself stays in the field under the hull and comes out behind it as a solid white band as wide as the ship.
* **NOT IN THE CPU BUOYANCY MIRROR, on purpose**: `sampleWaterHeight` is the FFT field alone. A body does not float on
  its own wake (a feedback loop through a 2-frame readback), and the ship's float height reads the mirror. The cost: a
  small body does not bob in a ship's wake.
* **Not there:** the land (a wave goes on under a shore or a thin spit of land; only water draws it); the terrain film
  and the far light river ribbons; the wave march, the underwater fog boundary and the particles' water test (they
  read the FFT field alone); the culls' bounds (padded by the FFT displacement only); a body's turn within a step, and
  its pitch and roll.
