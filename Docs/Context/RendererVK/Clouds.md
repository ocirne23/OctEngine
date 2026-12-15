# Volumetric clouds: layers, coverage, shape, noise, the clouds in the sky map

The cloud MODEL: where clouds are (the shell, the two layers, coverage), what shape they have (profile, tops, erosion,
noise), the clouds in the reflections and the ambient (the sky clouds), the sky seen from the camera's altitude, and the
baked shader defines with the register rules. A SANDBOX feature: full 3D clouds that the camera flies through.

**Code:** `Assets/Shaders/Sky/clouds.inc.glsl` (the density model), `cloud_noise.cs.glsl`, `cloud_sky.cs.glsl`,
`sky.fs.glsl`; `Code/RendererVK/Private/Pipeline/CloudPipeline.cpp`; `RendererState::buildUboClouds`
(`Code/RendererVK/Private/RendererUbo.cpp`); `CloudParams` (`Code/Settings/Public/Render.ixx`). Tweaks: "Sky/Clouds".

**See also:** read [CONTEXT.md](CONTEXT.md) first.

| To change | Read |
|---|---|
| The march, its steps and lighting, the noise / grain, the temporal pass, the apply, clouds in the fog | [CloudPasses.md](CloudPasses.md) |
| The cloud shadow map, who reads it, the GI under cloud shadows | [CloudShadows.md](CloudShadows.md) |
| The hurricane: eye, arms, tornado, wobble, spin, eye light | [CloudVortex.md](CloudVortex.md) |
| The air and the haze, the multiple-scattering light | [Atmosphere.md](Atmosphere.md) |
| The sky map that the sky clouds go into | [GIVolume.md](GIVolume.md) |

## On and off

The game turns the clouds off (`setCloudsSuppressed`, `GameMatch` ctor/dtor) without touching the user's `Enabled`
tweak. The sky variant (`sky.fs.glsl`) draws NO clouds.

## The shell

Altitudes `[Bottom, Top]` above world Y 0 on a sphere of `CLOUD_R` = Earth's radius / "Sky/Clouds/Curvature"
(`u_clouds_shellRadius`, 1..10; the terrain is flat, so this is the only horizon the far clouds sink under) whose centre
lies straight under the camera. Only the shell's geometry uses it; the air (`cloudAerialScatter`, the sun's
transmittance) keeps `ATMOS_R_PLANET`. The max of 10 keeps `cloudAltitude`'s first-order `r + R` within 1.4 % at 150 km.

All cloud math is CAMERA-RELATIVE. **Precision:** `cloudAltitude` forms `(r² - R²) / (r + R)` and `cloudRaySphere` the
stable quadratic, because float differences of two ~6.4e6 values are metres off.

## The two layers (main and upper)

`cloudDensity` = the MAIN layer + the optional UPPER layer. Both share `cloudLayerShape` (the noise threshold + detail
erosion).

* **The MAIN layer:** "Bottom (m)" / "Top (m)", `u_clouds_mainBottom` / `mainInvHeight`.
* **The UPPER layer** ("Sky/Clouds/Upper layer"): its own band, coverage, type, density and height variation; default on,
  6000-7500 m, type 0.1, density 0.1 = thin high sheets.
  * Its "Coverage" and "Density" are MULTIPLIERS on the main layer's: the CPU sends `upperCoverage x coverage` (clamped
    0..1) in `u_clouds_upperCoverage`.
  * Its own column LIFT ("Height variation", `u_clouds_upperHeightVariation`) uses the tower field NEGATED and offset at
    mip 2; its weather is the same map rotated -90° and offset (scale 1: still tiles), so its gaps do not follow the main
    layer's.
* **The SHELL** (`u_clouds_shellBottom` / `shellTop`, what the march covers) is the union of the bands; the gap between
  them is crossed by the coarse empty-space steps.
* **Why two bands:** one tall shell stretched every column's profile into a peak - a taller "Top" made the towers thinner,
  not the sky layered.
* **The upper layer does not cost the main layer quality:** the SHADOW MAP marches the MAIN band only
  (`cloudMainIntervals`, `cloudMainDensity`; the upper layer casts no map shadow), and the view march solves its step
  growth over the main band's span (see "Step schedule" in [CloudPasses.md](CloudPasses.md)).

## Coverage

### Coverage 0 is clear (`cloudColumnCoverage`, both layers)

A column's coverage is the base coverage + (weather.r - 0.5) x "Coverage variation", the variation faded in over the first
`CLOUD_VARIATION_RAMP` (0.25) of the base coverage. With a constant spread the weather map's peaks stayed clouds at
coverage 0. The upper layer ramps on its own effective coverage (upper x main).

**"Coverage floor"** (0 = off; `u_clouds_coverageFloor`): a column under it is CLEAR, the rest is rescaled to 0..1 - no
thin puffs over the low-coverage areas.

### "Coverage" is the user's, always; the day variation; `coverageOverride`

Nothing writes the tweak "Sky/Clouds/Coverage". The renderer draws `CloudParams::coverageNow(sky)` (RendererUbo
`cloudCoverage`): the coverage + THE DAY VARIATION ("Sky/Clouds/Day variation", all live; `dayCoverage`):

* "Low sun coverage" (0.15) with the sun at the horizon, gone at "Low sun span (deg)" (20) of elevation above or below it
  (smoothstep) - more clouds at sunrise and sunset;
* + "Drift" (0.05) x three harmonics of the 24 h day (periods 8, 4.8 and 3.4 h), so it joins at midnight and is the same
  each day.

Both at 0: the coverage alone. With the sun cycle off it is the coverage alone too; coverage 0 stays clear.

**The co-op game sets `coverageOverride`** (no tweak; >= 0 = the coverage in use) for its night shroud
(`GameMatch::tickBeacon`): `dayCoverage()` by day, going to the shroud's coverage by night; -1 again at the end.

Tried: a "Day cycle" switch that wrote the "Coverage" tweak from a "Base coverage" every frame - dropped: the coverage
tweak did nothing while it was on.

### Macro coverage

"Macro size (km)" 100, "Macro variation" 1; `cloudColumnCoverage`: the weather map's coverage channel read over its OWN,
much larger period (rotated, mip `CLOUD_MACRO_LOD` 2), added to the column coverage with the variation's ramp: whole
regions clear or overcast. The weather period's features are the clouds' own size, so alone they scattered the clouds
evenly everywhere.

Its origin is world - wind (+ seed, axes swapped) wrapped by the macro period on the CPU, passed as `u_clouds_macroShift` =
macro origin - noise origin, so the shader forms `(nxz + shift) / period` with one add (the eye offset included). Taking
the origin and the eye offset separately cost the march 64 -> 72 registers.

### Far coverage

"Sky/Clouds/Far coverage", `u_clouds_farCoverage`: that column coverage (the variation's spread included) x a scale going
1 -> "Scale" over "Start" .. "End" (km, smoothstep) of the column's HORIZONTAL distance from the camera,
`length(nxz - cloudNoiseOffset())` - not the sample's `camDist`, which the sun march and the shadow map do not pass, so
the shadows and the air's cloud shadow (`cloudAirSunVis`) see the same clouds.

## The vortex

"Sky/Clouds/Vortex", default off: a hurricane-like pattern around a world-fixed eye, in `cloudColumnCoverage` before the
far coverage. See [CloudVortex.md](CloudVortex.md).

## The flashes (lightning inside the clouds)

`CloudParams::flashes` / `flashColor` / `flashRadius`, no tweak rows - the co-op game pushes them per frame, see Lightning
in [`Docs/Context/Game/CoopEvents.md`](../Game/CoopEvents.md): up to `CloudParams::MaxFlashes` (2) point lights in the
cloud volume, a WORLD position + a radiance each, one colour and one radius for all. Live UBO values
(`u_clouds_flash[2]`: camera-relative x / z, the altitude, the radiance; `u_clouds_flashColor`,
`u_clouds_flashInvRadius2`).

In `cloudRaymarch` they are a sixth per-ray colour (`sumFlash`, applied after the loop): per flash
`1 / (1 + d^2 / r^2)^2` of its radiance, d from the sample (flat: x / z and the altitude). No shadow march, no phase. Both
radiances 0 skips the term per sample. The sky clouds share the march.

## Shape (`cloudLayerShape`)

### The density model

It is `clouds.inc.glsl`, shared by every cloud pass: weather map (coverage, type, density, tower height) × height profile
per type (stratus → cumulus → cumulonimbus) × Perlin-Worley base, eroded by curl-distorted Worley detail, plus a
near-camera octave inside "Near detail radius (m)".

**The profile raises the coverage THRESHOLD** (only the strongest noise passes near the top and base, so tops round into
domes); a profile that only scaled the density against one fixed threshold cut every cloud at the same height.

### Erosion cutoff

"Quality/Erosion cutoff", `u_clouds_erosionCutoff`: the erosion's remap `(d - lo) / (1 - lo)` leaves a thin rest wherever
the detail fBm is low, which over kilometres of ray reads as haze. `cloudLayerShape` ends with `(d - cut) / (1 - cut)`:
the rest goes, the cores stay at 1. Monotonic, so the cheap shape still bounds the full one (the coarse test).

### Shelves

"Shape/Shelf count" 1-3, "Shelf strength", "Shelf thickness", "Shelf spacing"; `u_clouds_shelfCount` / `shelfStrength` /
`shelfHalfThickness` / `shelfLowest` / `shelfSpacing`: the main layer's LAYERED look - stable layers (inversions) at fixed
heights of the layer, the stack CENTRED in it (the CPU sends the lowest, `0.5 - (count - 1) / 2 x spacing`), where every
cloud that reaches one spreads out sideways into a flat tier.

The profile is raised past 1 around each shelf height (layer-relative hf, so all clouds spread at the same altitude),
lowering the coverage threshold there - only where the cloud already exists, so the tiers follow the coverage of the
clouds under them. **Tried and removed:** a MIDDLE layer - independent decks whose coverage did not follow the clouds
below.

### Tops (towers)

The weather map's tower field (alpha) is 6 cells x 2 octaves per tile (`cloud_noise.cs.glsl`): about one smooth top per
cloud. A finer field (16 cells x 4 octaves) gave every cloud several top maxima - a range of peaks. The column top lies in
`[1 - "Tower variation", 1]` of the layer. The profile shape is three 0..1 tweaks:

* **"Tower variation"**;
* **"Top roundness"** (the top ramp as a superellipse `(1 - s^p)^(1/p)`, p = 1 + 5 x roundness: a dome instead of a cone);
* **"Base sharpness"** (shortens the bottom ramp toward a flat base).

Ramp caps in metres were tried first: barely visible, awkward to tune.

**"Tower core link"** (`cloudTowerSignal`): the broad tower field alone put most clouds on a slope of it, and their tops
tilted alike ("ramps"). The link ties the top to the cloud's OWN coverage (`coverage x (0.5 + tower)`): its core rises
highest, its edges stay low. 0 = the field-only tops.

### Per-column lift (base height variation)

"Base height variation" v, `u_clouds_baseVariation`: the WHOLE column rises by up to v of the layer - the profile and the
base + detail noise with it (`noiseAlt`) - and its height shrinks to (1 - v), so each cloud keeps its own rounded base and
only sits higher. The field is a second weather fetch: the tower field ROTATED 90° (uncorrelated with the tops; scale 1
still tiles) at MIP 2, so the height drifts over kilometres. 0 = no lift (and no extra fetch).

**Tried and replaced:** a per-column BASE cut over the same profile - the cloud's low part became thin tendrils down to the
shell bottom.

## Noise

### World anchor, tiling, wind, seed

**The noise is world-anchored and tiles.** Base repeats "Base repeats" times per weather tile and detail "Detail repeats"
times per base tile — integers, so `buildUboClouds` wraps (camera − wind) by the weather period ONCE, in double, and every
texture stays continuous. The wind and the detail's vertical drift ("Evolve speed (m/s)") accumulate in double on the SIM
clock.

**A new noise lookup must use an integer multiple of these frequencies**, or it seams when the origin wraps.

**"Seed"** (0 = none) adds a fixed offset to both - a hash of it as a fraction of the weather period (x / z; base and
detail tile inside it) and of the detail period (the drift), `cloudSeedOffset` - so each seed is another cloud layout at
the same settings, at no cost.

### Base breakup

"Base breakup (km)", `u_clouds_baseBreakup`, peak to peak; `cloudLayerShape`: the base tile is only weather / "Base
repeats" wide (2.5 km at the defaults), so from altitude the same shapes stood in rows along X and Z. The base lookup is
warped by the weather map's type channel at mip `CLOUD_BREAKUP_LOD` (4), read twice at different rotations: smooth (a
gentle stretch), and it tiles with the weather period, so the wrap stays continuous. Each base tile then shows a different
part of the noise. The detail is not warped (too fine to read as rows).

Two coarse 2D fetches per density sample; the march stays at 64 registers, no spill. Default 0: it moves the clouds but
not the gaps (the even scatter is the coverage's scale - the macro coverage handles that).

### The noise textures

**They are generated on the GPU** (`cloud_noise.cs.glsl`) at initialize and on every shader reload, with a blit mip chain:
base 128³ R8, detail 32³ RG8, weather 512² and curl 128² RGBA8 (one generator pipeline per storage format: `NOISE_3D` 1 /
2 / none).

* **THE 3D TEXTURES HOLD FINISHED VALUES**: the base is the base SHAPE itself (the Perlin-Worley remapped by its low
  Worley fBm, as 2 x shape - 1), the detail its erosion fBm (r) and the near octave's two coarse octaves (g). The density
  reads them at every march step: against the four RGBA8 channels + the remap per sample, the view march fell 15 % from
  the ground and 2 % level inside the layer (0.41 -> 0.35 ms, 0.65 -> 0.64).
* **KEEP THE BASE REMAP'S FORM** (`cloudLayerShape`: the shape decoded, then `cloudRemap` against the coverage threshold).
  Folded into one expression, `cloud_march` compiled to 64 registers instead of 72 with more shared memory (3840 ->
  6400 B) and ran 10 to 30 % SLOWER: a lower register count is not the measure here, the time is.

## The sky clouds (clouds in the sky map: reflections, GI, ambient)

`cloud_sky.cs.glsl`, `CloudPipeline::recordSky`, in the primary after the shadow map and before GI: one invocation per
sky-map texel, `cloudRaymarch` with `SKY_CLOUD_STEPS` (64) steps, written as (in-scatter, transmittance) into a lat-long
image on the sky map's own texel grid; the sky-map bake composites it into its GI and mirror layers (the sky map itself:
[GIVolume.md](GIVolume.md)). So the ocean / wet-film reflections, the GI miss rays, the sky SH and the forward pass's sky
ambient all see the clouds (overcast darkens the ground's sky light).

### Temporal history

64 steps are far too coarse near the horizon (the ocean reflects mostly those directions), and the samples sit relative to
the camera, so a fast camera slid them through the noise. Each march takes a new jitter (per-texel hash + golden ratio)
and blends into the texel's own last value (the image is read-write, cleared to "no cloud" at creation).

The history weight is FRAME-TIME based: `u_clouds_skyHistory = exp(-3 dt / T)` with T = "Quality/Sky map history (s)"
(95 % of a change after T seconds; real time, so it still converges while the sim is paused; 0 = no history). **A FLOOR
under it** (both layers): "Sky map min samples" N (0 = time only) - the weight is at least (N - 1) / (N + 1), an average of
N marches. Time alone averaged too few marches at low frame rates, and the ocean mirrored the march noise as flicker.

### Progressive update

Each frame marches ONE texel of every 2x2 block (rotating phase, the shadow map's order;
`CloudPipeline::SKY_UPDATE_FRAMES` = 4, so the CPU's dt spans 4 frames), and only the UPPER hemisphere is dispatched (the
lower half stays "no cloud" from the clear). The pass is bound by its longest ray's serial chain, not its thread count, so
`recordSky` ends WITHOUT a barrier: the sky-map bake's input barrier (`GIProbePipeline::recordSkyMap`) orders it before its
one reader, and the GI prep's compute in between runs alongside it.

### The observer, the clear layer, the low-res GI layer

* **The observer stands on the GROUND under the camera** (`ATMOS_OBSERVE_HEIGHT`), not at the camera: every reader of the
  sky map sits under the clouds, even while the camera flies above them. The ambient reads the sky map's CLEAR layer from
  LAST frame (no feedback loop through the clouds' own image).
* **The clear layer (2) holds per-frame CONSTANTS, one texel each** (`SKY_MAP_*_TEXEL` in atmosphere.inc.glsl), written by
  invocation (0, 0, 0) of the bake, whose dispatch covers only layers 0 and 1 (`SKY_MAP_DISPATCH_LAYERS`): the clouds'
  ambient (the clear sky over the zenith + four directions at 30°, averaged) and the far trees' sky light (the GI layer,
  see the march's light in [FarTreeShading.md](FarTreeShading.md)). Each reader does one `texelFetch`.
* **TWO CLOUD LAYERS: the GI sky is AVERAGED OVER OBSERVERS** (`CloudPipeline::SKY_LAYERS`, a 2-layer array, the
  dispatch's z). From one observer the cloud overhead and the cloud in front of the sun ARE that observer's cloud shadow,
  and every GI-layer reader (sky SH -> fog / ocean / out-of-field ambient, far trees, GI misses) lit the whole world with
  it.
  * Layer 0 = from under the camera, composited into the MIRROR layer (reflections show the real clouds);
  * layer 1 = each march from a new observer in a disc around the camera (R2 over the disc per texel, uniform by area:
    "Quality/GI sky observer radius (m)", `u_clouds_giSkyObserverRadius`), its history the average over them, composited
    into the GI layer. A binary cloud / gap per march needs a longer history: "Quality/GI sky history (s)"
    (`u_clouds_giSkyHistory`).
* **THE GI LAYER IS LOW-RES:** its only readers are the sky-SH projection and the GI-off zenith ambient (terrain, ocean,
  film), so the clouds' layer 1 and the sky map's GI layer live in the `SKY_MAP_GI_WIDTH` x `SKY_MAP_GI_HEIGHT` (64x32)
  CORNER of their images, on their own lat-long grid (the rest of the dispatch's threads exit), read with
  `skyMapGISample` (atmosphere.inc.glsl: 4 `texelFetch`es, U wrapped inside the corner) - **never `textureLod` +
  `skyMapUV`**. The zenith readers take `SKY_MAP_GI_ZENITH_TEXEL`. The corner's lower half is rewritten as "no cloud" every
  pass, so a shader reload leaves no full-res texels in it.
* **THE MIRROR LAYER'S CLEAR SKY IS CACHED** (layer 3, `SKY_MAP_LAYER_MIRROR_CACHE`, `SKY_MAP_LAYERS` 4): the 12-step
  `mirrorSkyRadiance` changes only with the sun and the sky tweaks, so each frame re-marches ONE texel of every 2x2 block
  (rotating phase) into the cache and composites this frame's clouds over the cached value for the rest. A moving sun lags
  by up to 3 frames. The image is cleared to 0 at creation; alpha 0 = not baked yet, marched at once. The bake's entry
  barrier carries the RAW from last frame's cache writes.

## The visible sky (from the camera's altitude)

**The visible sky is seen from the camera altitude** (`sky.fs.glsl`, `atmosphereScatter`'s observer height): the air above
thins, and the horizon dips (`cosHorizon`). Below the dipped horizon the march ends at the ground, so the pixel is the haze
in front of it plus the lit ground through the march's transmittance; the sun disc, moon and stars are left out there.

The view optical depth is `atmosSegmentOD` / `atmosRayBegin` + `atmosRayOD` (atmosphere.inc.glsl; the per-ray form keeps
the origin's Chapman values, so a march pays one evaluation per step), stable for descending rays (a "to space" depth
through the planet is float noise). The sky MAP and every indirect path keep the ground observer. The march, the humidity
haze and the multiple-scattering light: [Atmosphere.md](Atmosphere.md).

## Shader defines (baked cloud toggles)

**The cloud toggles are BAKED defines**, injected into every shader compile by `buildLayoutPreamble` (Shader.cpp) from
`RendererVKLayout::g_cloudShaders` (`Renderer::syncCloudDefines`):

| Define | Tweak under "Sky/Clouds" |
|---|---|
| `CLOUDS` | "Sky/Clouds/Enabled" |
| `CLOUD_SHADOWS` | + "Shadows/Enabled" |
| `CLOUD_SELF_SHADOW_MAP` | + "Shadows/Self-shadow from map", on by default |
| `CLOUD_POWDER` | "Lighting/Powder" above 0 |
| `CLOUD_CHECKERBOARD` | "Quality/Checkerboard"; also sizes the march dispatch, which the reload re-records |
| `CLOUD_DEBUG_MODE` | "Quality/Debug mode": the march / temporal debug views compile out at 0 |

A change of a DEFINE waits for the GPU and reloads every shader, like the GI grid tweaks; `syncCloudDefines` returns
whether one changed.

What a define cannot hold stays a runtime UBO flag: `u_clouds_enabled` = the march ran this frame (the game suppresses it),
`u_clouds_shadowRendered` = the map was rendered this frame (suppressed, or the sun at the horizon).

## Register rules

* **The march applies its four light colours AFTER the loop** (the in-scatter is linear in them, so the loop sums three
  scalar weights), and **the fog apply folds the cloud part before the scene's fog** (4 live values across the second
  `fogTo`, not 8). Each saved 8 registers.
* The cloud lookup adds nothing to the lit, terrain, ocean, fog scatter, GI trace, particle and decal shaders.
* **The march's weights TELESCOPE:** sum(absorbed) = sum(T_before x (1 - stepT)) = 1 - T, so the weighted distance and the
  air's mean divide by 1 - T (before the `CLOUD_T_END` remap) instead of a sum of their own.

## Debug mode (march cost, density only, history rejection)

"Sky/Clouds/Quality/Debug mode": MARCH COST (every marched pixel; the ray's work in cheap density samples - a clear-air
test 1, a fine sample 1.5, a lit sample + 1 for the sky occlusion and + 0.5 for the map's shadow or the sun march's steps -
on a scale of its own ("Debug cost at red", 400: blue 0, green half of it, full red at it; lower it to spread a narrow
range), so a march setting's cost shows as a colour change; `CLOUD_COST` in cloud_raymarch.inc.glsl, compiled out of the
other modes), density only and history rejection.
