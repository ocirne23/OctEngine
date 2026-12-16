# Water surface: the ocean's rendering, river and lake water

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

The renderer's side of the open water: the ocean's shader variants and ray rules (reflection, refraction, the underside), the ocean FFT
simulation and its map layers, the ocean spray, and the river / lake surface with its inland water map and mist.

**Code:** `Code/RendererVK/Private/Pipeline/OceanSimulationPipeline.ixx` / `Code/RendererVK/Private/Pipeline/OceanSimulationPipeline.cpp`, `Code/RendererVK/Private/Pipeline/ParticlePipeline.ixx` / `Code/RendererVK/Private/Pipeline/ParticlePipeline.cpp` (the GPU spawn path, the river mist),
`Code/RendererVK/Private/Pipeline/StaticMeshGraphicsPipeline.cpp`, `Code/RendererVK/Private/RendererUbo.cpp` (under `Code/RendererVK/Private/`); `Assets/Shaders/Ocean/`,
`Assets/Shaders/River/`. Tweaks: "Ocean", "Terrain/Rivers/Surface".

**See also:**

* [Ocean.md](../Procedural/Ocean.md): the clipmap, its sectors, buoyancy, wind, and links to the near-field shading, the foam and the wake
  field.
* [Rivers.md](../Procedural/Rivers.md): `RiverSystem`, which builds the river and lake meshes.
* [TerrainWetness.md](TerrainWetness.md): the water film on the ground and its hand-over to the ocean (the ocean's edge fade).
* [Terrain.md](Terrain.md): the ocean's land cull fence (`setTerrainParams`), the terrain ray march that every water ray uses.

## Ocean shader variants (`setOceanParams`)

**`setOceanParams`** — flipping `hitLighting` (`OCEAN_HIT_LIGHTS`), `rtReflections` (`OCEAN_RT_REFLECTIONS`, the scene mirror ray;
"Ocean/RT/Reflections") or `debugMode` (`OCEAN_DEBUG_MODE`, "Ocean/Debug mode"; the mode legend is at the top of `ocean.fs.glsl`) rebuilds
the ocean fragment variant (GPU idle + shader reload). The River variant gets the same defines minus the debug mode.

`setOceanWaveTrough` sizes the waterline band the fog scatter samples for the underwater fog boundary.

**The Ocean variant is BACK-FACE CULLED.** The clipmap carries every triangle in both windings (see Sectors in
[`Docs/Context/Procedural/Ocean.md`](../Procedural/Ocean.md)), so the underside draws from under water and the scene depth holds the
nearest face from either side. Do not switch it to cull none: every wave crossing along an underwater ray would be rasterized, and shaded
until a nearer one lands (there is no prepass early-Z to reject them). The underside shading (Snell's window, TIR,
"Ocean/Shading/Underside transmission", `u_ocean_undersideTransmission`) lives in `ocean.fs.glsl`.

## Ocean ray rules: refraction, mirror, underside, reflection fog

Shared by the terrain film where it applies.

* **Every scene ray is gated on its VISIBLE weight (2%)**, resolved before it is traced: the ocean's refraction on
  `(1 - F)(1 - milk)(1 - foam)`, its mirror on `F (1 - reflBlur)(1 - foam)`, the film's shadowed light walk on coverage x `(1 - foam)`, the
  underside's mirror (+ its sun shadow ray) on `1 - window transmission`, and an underside pixel the water path has absorbed to 0.1%
  traces nothing.
* **The UNDERSIDE traces the scene above the water** through Snell's window (the refracted ray into the air; same define, "Reflection
  range (m)" and cutoff as the mirror ray, gated on the window's transmission > 2%); a miss keeps the sky + sun glitter. Hit and sky are
  both fogged over the LITERAL path (`applyRayFog` / `applyRayFogSky`): the mirror rule below needs a directly visible source, which an
  underwater viewer does not have. **The underside wears the surface FOAM too**: the foam terms are resolved before the side split (the
  stuck foam's edge takes screen derivatives), a foam patch is laid over the window + mirror as a backlit diffuse sheet, and it scales both
  underside rays' weights.
* **Mirror rays are fogged, hits AND the reflected sky** (`reflection_fog.inc.glsl`, ocean + film). **THE RULE: a reflection carries the
  fog its SOURCE carries when seen directly** - `tau(camera -> what the ray shows) - tau(camera -> the water point)`, the second term being
  what the screen-space fog pass lays over the water pixel afterwards. NOT the literal path from the water point: height fog is densest at
  its base, so a grazing mirror ray stays in the densest metre while the camera's ray to the same shore runs a camera height above it - the
  literal path buried every reflection and no single fudge factor fit two fog settings. Closed form (`volAnalyticOpticalDepthLinear`),
  near medium, capped at the fog range, no fetch; terrain follow is approximated from the origin's and the hit's own height above sea
  level (half of it). No regional climate, no noise, unshadowed; lit like the far field (HG sun + the GI sky probe). "Ocean/RT/Reflection
  fog" (`u_ocean_rtReflectionFog`): 1 = the source's fog, 0 = off.
* The mirror ray's "Reflection max rough" gate reads the roughness WITHOUT "Micro roughness" — that term is a constant floor, so inside
  the gate it would switch the mirror off on every pixel.

## THE OCEAN SIMULATION (`OceanSimulationPipeline::record`)

GPU scope "Ocean sim"; `OCEAN_FFT_SIZE` N = 512, `OCEAN_CASCADES` = 3, `OCEAN_FOAM_LEVELS` = 3. A cached secondary: every input is in the
frame UBO. Five steps, three compute barriers.

### 1. Spectrum (`ocean_spectrum.cs.glsl`)

The TMA spectrum + time evolution, 8 real signals as 4 complex ones = 2 RGBA16F layers per cascade. **Only the band is worked out and
stored**: a cascade keeps k < HALF its Nyquist (the band split; the 2x oversampling is what lets a bilinear tap rebuild the waves), so the
lattice outside |m| < N/4 is zero. The pass runs on that (N/2)² block. The wave at +k and the wave at -k share the radial part of the
spectrum (the spreading at -k is `((1 - cos θ) / 2)^s`, no `atan`); JONSWAP's alpha, its peak frequency and the spreading exponent are
per-frame terms of the wind and the fetch, in the UBO (`u_ocean_spectrumShape`).

### 2. Row FFT, column FFT (`ocean_fft.cs.glsl`)

The column pass is its `OCEAN_FFT_COLUMNS` variant. Radix-2, in place in shared memory, one workgroup per line per cascade (both layers of
the cascade: one twiddle serves four complex values). The band makes three things free: a thread loads ONE texel per layer, not two (the
other is zero); the first stage is that load; and the row pass runs on the block's N/2 rows only (a zero row stays zero), into an N x N/2
image. The last stage writes its pair straight to the image. So `log2(N) - 2` = 7 stages go through shared memory.

### 3. The map layers (written by the column pass)

**The column pass writes the maps** (mip 0) in the layout the samplers read - there is no assemble pass:

| Layer | Content | Read by |
|---|---|---|
| `c` | Dx, h, Dz, - | the geometry (ocean VS, river VS, the fog's wave taps, the wetness pass, the CPU readback) |
| `OCEAN_CASCADES + c` | dh/dx, dh/dz, and their squares (the LEAN second moments) | a normal |
| `2 * OCEAN_CASCADES + c` | dDx/dx, dDz/dz, dDx/dz (the fold Jacobian's terms), the vertical acceleration | a fold / foam test |
| `3 * OCEAN_CASCADES + l` | the foam field's level `l` | `oceanSampleFoamField` |
| `3 * OCEAN_CASCADES + OCEAN_FOAM_LEVELS + l` | the wake field's level `l`: the height to add, its slope, the churn | `oceanWakeAt` |

**One layer per use**: the foam pass, the spray and the caustics take ONE tap per cascade, the ocean FS and the film two. A new signal goes
into the layer of the readers that need it, not into a free channel elsewhere.

**The acceleration has no FFT signal**: `d2h/dt2` transforms `-w² h~ = -g k tanh(kD) h~`, and `dDx/dx + dDz/dz` transforms `-k h~`, so the
pass stores `g (dDx/dx + dDz/dz)`. Exact in deep water; too strong by `1 / tanh(kD)` for a wave longer than ~2x "Depth" (3 % at 3x the
depth), and such a wave has next to no acceleration. A ninth signal would cost a third layer through both FFT passes.

**THE WAKE FIELD's step** (`ocean_wake.cs.glsl`: the waves and the depression of the bodies in the water) runs beside the column pass, with
no barrier between them, and writes its own layers of the maps. Its frame is a buffer per frame slot, by device address; an idle frame
returns at its first read. See The wake field in [OceanWake.md](../Procedural/OceanWake.md).

### 4. Foam field, mip chain, readback; 5. spray

* **Foam field** (`ocean_foam.cs.glsl`, see [OceanShading.md](../Procedural/OceanShading.md)), then the **mip chain** (blits) and the
  **CPU readback**.
* **CPU readback** (buoyancy): the displacement layers' mip 2 (`READBACK_MIP`, RGBA16F, `READBACK_RES`² per cascade) is copied into
  the frame slot's host-visible buffer. The data is frame N-2's ocean. Read the current slot only after `beginFrame`'s fence wait,
  and only until that slot resubmits.
* **Spray** (below) is the fifth step.

### Cost, registers, what was tried

* Work per frame: 0.2 M spectrum texels, 2,304 FFT workgroups of 256 threads x 8 butterfly stages, 9 map layers written once.
* Registers: spectrum 35, FFT 33 (rows) / 34 (columns), foam 30, spray 40, the wake step 39 (6.0 KB).
* **The foam pass reads the wake's churn FIRST** (one value across the cascades' taps and the last-state branch): read after the taps it
  was 34 registers, with the last state loaded first 38.
* **Tried and dropped:** one store per layer inside the spectrum's band branch (2 registers more than two stores after it); one layer per
  thread in the FFT (24 registers, but twice the threads and no shared twiddle).
* **Not done on purpose:** a slow cascade at half rate. The large cascade's waves travel ~0.2 m per frame at 60 fps, so a held frame shows
  as judder on near crests; it needs two snapshots and a blend in every reader.

## Ocean spray and the particle GPU spawn path

**The spawn path:** `ParticlePipeline` keeps one shared spawn-request buffer (`MAX_PARTICLE_GPU_SPAWNS` × `ParticleSpawnRequestGpu`) and a
request counter in its counters block; a producer compute pass that runs BEFORE "Particle sim" binds both (`getCountersBuffer` /
`getSpawnRequestBuffer`) and appends through `particle_spawn.inc.glsl` (the contract is in [Particle](../Particle/CONTEXT.md)). The second
producer is the river mist (below).

**The spray:** `ocean_spray.cs.glsl` is the last step of `OceanSimulationPipeline::record` (after the mip chain; the maps' final barrier
includes compute): an `OCEAN_SPRAY_GRID`² (128²) world grid around `u_sceneFocus` ("Ocean/Spray radius"), per cell the fold Jacobian +
crest acceleration at explicit LOD (compute has no derivatives) through the water shader's own `oceanInstantFoam`, land skipped through the
shore data (binding 2, the fog terrain map, UPDATE_AFTER_BIND + refreshed per frame like the wetness pass), and a hashed dice at "Spray
rate" × cell area × dt × breaking.

The emitter slot arrives through `setOceanSprayEmitter` (the Particle system's `Effects/ocean_spray.pfx` instance) in
`u_ocean_sprayEmitter`; `UINT32_MAX` switches the step off in-shader, so the cached CB records once. Tweaks "Ocean/Spray rate / radius /
threshold / kick / speed / forward offset / height offset"; "Particles/Ocean spray" switches it.

## River and lake water (`EPipelineIndex::River`, variant 13; "Terrain/Rivers/Surface")

Procedural's `RiverSystem` ([Rivers.md](../Procedural/Rivers.md)) builds ONE `RenderMesh` per river unit - a ribbon per perennial segment
at the carved water surface and a quad per lake row run at the lake's level - on the River pipeline's one material
(`RenderMaterial::createForMesh(River, false)`: not in the TLAS), main pass only (`PASS_MAIN`), pushed every frame like the ocean sectors.

**The ocean is NOT extended for inland water** (a user decision): the river has its own shaders, `River/river.vs.glsl` + `river.fs.glsl`,
whose shading follows `ocean.fs.glsl` without the waves.

**The scene side is SHARED** through `Ocean/water_scene.inc.glsl` (the common bindings, the BRDF terms, the sky lookups, `traceScene` /
`shadeHit`); each includer defines `WATER_ABSORPTION` and its own bed hook `waterBedAlbedo` (the ocean returns the calm level from its
terrain fetch; the river keeps its own surface as the column) - Fresnel (F0 0.02), the RT refraction to the bed (Beer-Lambert both ways,
`u_river_absorption`; the bed is the terrain splat with the river bed's beach layer, the baked height map where the TLAS cannot answer), the
RT mirror (sky fallback, reflection fog), the GGX glint, the light-grid lights. **Its RT toggles and ranges are the ocean's**: the variant
gets the ocean's `OCEAN_RT_REFLECTIONS` / `OCEAN_HIT_LIGHTS` defines (not its debug mode) and reads `u_ocean_rt*`.

UBO section "Rivers" (`river_*`, RendererUbo.cpp), lock section "Rivers" (`c_uboLockSections`: the "Terrain/Rivers/Surface" rows;
`river_nearCovered` is `UboLive`).

### River vertex, waves and near geometry

* **The vertex** (river.vs.glsl): `positionU.w` = across the ribbon (-1..1; **2 = a lake**), `normalV.w` = the distance along the river (m),
  `tangent` = (flow x speed (m/s) in x / z, the whitewater amount in y). No displacement on the light ribbons.
* **THE WAVES are the OCEAN's FFT field** (`River/river_wave.inc.glsl`; the ocean always runs with the rivers - its maps, binding 7, are
  never stale while a river draws): per cascade the height (layer c) and slope (layer OCEAN_CASCADES + c) at "Wave tiling" x the ocean's
  frequency and "Wave height" x its height (x (1 + "Wave rapids" x the whitewater)), DRAGGED DOWNSTREAM by the vertex flow with a two-phase
  flow map (period 2 s, the second phase elsewhere in the field). The FS normal is that slope everywhere (far ribbons and lakes too, lakes x
  "Lake ripple") plus the noise ripples (below) as finer detail.
* **Geometry, the DENSE near cells**: the dense near-cell ribbons (the vertex normal's x = 1; RiverSystem, within "Near radius (m)") are
  displaced by the same height in the VS, faded out over the last 30 % of the radius and the outer 40 % of the width to each bank, a TROUGH
  soft-limited to 70 % of the water column under the vertex (the normal's z: the channel's cross-section depth, 1e4 on a lake) so a shallow
  stream never shows its bed through the troughs; the dense LAKE grids take the same waves with the lakes' slow drift x "Lake ripple", to the
  shore.
* **Geometry, the LIGHT ribbons** and flat lake quads sink "Near drop (m)" out to the radius + 2 near cells (`RIVER_NEAR_CELL` 64 m =
  RiverSystem's `c_nearCell`, **keep in step**) and rise back over one more; and **inside `u_river_nearCovered` they DISCARD**
  (`Renderer::setRiverNearCovered`, live: RiverSystem's distance around the camera within which every near cell is built) - sunk alone, a
  camera inside a deep channel saw the flat ribbon below as a second water layer. Where a cell is not built yet the sunk light surface still
  shows (no hole). The VS passes the dense mark as `out_dense` (location 3).
* **THE WAKE FIELD** (the bodies in the water: The wake field in [OceanWake.md](../Procedural/OceanWake.md)): the dense ribbons and lake
  grids add its height in the VS (out to the dense waves' range, up to the banks; a trough keeps the waves' floor), and the FS adds its slope
  everywhere a wake window reaches.

### River look: small rivers, ripples, turbulence

* **SMALL RIVERS**: the vertex normal's y carries the channel's centre depth (engine m, lakes 1e4); size = it / "Full size depth (m)" (at
  most 1). The waves scale by size (the VS height and the FS slope, `out_waveSize`, location 4: a fading stream head has none), the flow by
  mix("Small river flow", 1, size) (the ripples' drift and the waves' drag), and the TURBULENCE by size too (a trickle has too little water
  to churn, whatever its slope). From the full-size depth up a river behaves as set.
* **The ripples**: a two-phase FLOW MAP over the terrain noise texture's R / G gradient fBms (`u_terrain_noiseTex`), dragged downstream by
  the vertex flow ("Flow speed"), two scales, "Ripple size (m)" / "Ripple strength"; a lake drifts slowly in one direction and ripples at
  "Lake ripple".
* **TURBULENCE is a smooth gradient from calm water, not a kind of water** (a user decision): turb = the vertex whitewater amount
  (Procedural: a smooth function of the water's slope, blurred along the river) x "Foam strength" x size. As it rises: rougher (+0.12 x turb
  in alpha^2), a milkier body (aeration 0.6 x turb mixes the in-scatter toward the foam colour and the traced bed toward that in-scatter) and
  higher waves ("Wave rapids"). **No foam layer on top** (noise-threshold foam streaks were tried and removed).

### River compositing, the edge fade, the body trace

* **In the transparent family** (`PIPELINE_TRANSPARENT_MASK`), composited DUAL-SOURCE like the ocean (`dualSourceAlpha`, depth write on, no
  back-face cull): a ribbon fades out over its last "Edge softness" of half-width, a lake over its last "Lake edge fade (m)" of water column
  (the baked height map) - **inside the NEAR data cascade only** (`nearMapWeight`, = `terrainNearWeight` in `terrain_height.inc.glsl`, the
  ocean's edge fade uses it too): the far cascade is the generator's coarse stage, uncarved and smoothed, standing above most lakes; out there
  the lake is opaque and the terrain mesh cuts its shore (the body trace's height-map fallback is near-only too).
* **Writes alpha 0** - TAA's animated-surface flag, as the ocean (the ripples move without motion vectors).
* **The body trace starts 1 m BACK along the refracted ray** (`traceRiverBody`; the water path counts from the surface): in a shallow stream
  the marched bed (a coarser terrain LOD) can lie at or just above the drawn surface, and a ray from the surface misses it - a bright band
  along the banks.

### The inland water map (`setRiverWaterMap`)

**THE INLAND WATER MAP** (`Renderer::setRiverWaterMap`, `RiverWaterMapGpu`: `RIVER_WATER_MAP_DIM`² texels of `RIVER_WATER_MAP_TEXEL` m around
the camera, the river / lake surface Y per texel, `RIVER_WATER_NONE` elsewhere; dim 0 = no map). Baked by RiverSystem, copied into a
per-frame-slot host-visible SSBO (`m_riverWaterMaps`). The terrain-data map's water channel is the sea's only, so the two consumers that need
inland water read this:

* **the underwater fog** (`vol_scatter.cs.glsl`, binding 14, `riverWaterAt`, nearest texel): where the inland surface lies above the sea's, it
  is the froxel's underwater boundary (no ocean wave taps there), with `u_river_scatterColor` as the albedo, "Fog/Lake underwater density" in
  place of "Fog/Underwater density" (lakes and rivers), x "Fog/River underwater scale" under a river (the map carries the kind in the height's
  LOWEST MANTISSA BIT: 1 = a river channel, 0 = a lake - one float step), and the calm surface for the light shafts;
* **the terrain wetness** (`terrain_wetness.cs.glsl`, binding 4): a wetness texel under inland water OR one map texel from it (the bank band)
  targets "Terrain/Rivers/Surface/Wetness" (`u_river_wetness`, default 0.6) at the base decay; the pass's sideways diffusion carries the wet
  fringe up the banks, so the terrain film forms there with no river-specific film code.

### The river mist producer (`River/river_mist.cs.glsl`)

**THE RIVER MIST PRODUCER**: the GPU spawn path's second producer, recorded by `ParticlePipeline::recordSim` at its HEAD (before the begin
pass, which latches the spawn count; a compute barrier between).

* **Its input** is `setRiverMistSources` (RiverSystem: up to `MAX_RIVER_MIST_SOURCES` whitewater stretches near the camera,
  `RiverMistSourceGpu` = surface point + half-width, flow velocity + whitewater x the river's size + the stretch's length), copied in present
  into a per-frame-slot host-visible SSBO (`m_riverMistBuffers`).
* **One thread per source slot**: a hashed dice at `u_river_mistRate` x the stretch's area x dt x pow(smoothstep(threshold, 1, whitewater),
  `u_river_mistCurve`); hits spawn over the stretch (across it at |u|^(1 + `u_river_mistCentering`) x the half-width: gathered toward the
  centre line), drifting downstream ("Mist speed" x the flow) and kicked up ("Mist kick (m/s)").
* UBO-gated by `u_river_mistEmitter` (`setRiverMistEmitter`, the Particle system's `Effects/river_mist.pfx`; `UINT32_MAX` = off), so the
  cached CB records once. Its tweaks are "Terrain/Rivers/Surface/Mist ..." (the "Rivers" lock section); "Particles/River mist" switches it.
* A NEGATIVE half-width marks a fall's plunge pool: it takes `u_river_plunge{Centering,Speed,Kick,Height}` ("Plunge mist ...") in place of the
  whitewater's four.
