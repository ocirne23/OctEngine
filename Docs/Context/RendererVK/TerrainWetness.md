# Terrain wetness: surface water, puddles, wet ground, rain occlusion

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

Water on the ground: the wetness clipmap, the water film (rain puddles, the swash at the shore) and its hand-over to the ocean, the wet
ground's darkening, gloss, drying islands and glints. Plus the rain occlusion map, the ray-traced shelter that stops rain and snow
particles under roofs and trees.

**Code:** `Code/RendererVK/Private/Pipeline/TerrainWetnessPipeline.ixx` / `Code/RendererVK/Private/Pipeline/TerrainWetnessPipeline.cpp`, `Code/RendererVK/Private/Pipeline/RainOcclusionPipeline.ixx` / `Code/RendererVK/Private/Pipeline/RainOcclusionPipeline.cpp`, `Code/RendererVK/Private/Data/TerrainResources.cpp`
(`advanceWetness`), `Code/RendererVK/Private/Pipeline/StaticMeshGraphicsPipeline.cpp` (the overlay draw), under `Code/RendererVK/Private/`;
`Assets/Shaders/Terrain/`: `terrain_wetness.cs.glsl` / `.inc.glsl`, `terrain_film.fs.glsl`, `terrain_common.inc.glsl`,
`instanced_indirect_terrain.vs.glsl` / `.fs.glsl`; `Assets/Shaders/Sky/rain_occlusion.cs.glsl`. Tweaks: "Terrain/Water", "Particles/Rain
occlusion".

**See also:** [Terrain.md](Terrain.md) (tessellation: the relief the film fills), [TerrainMaterial.md](TerrainMaterial.md) (the splat),
[WaterSurface.md](WaterSurface.md) (the ocean, rivers, the inland water map that wets the banks), [Snow.md](Snow.md) (the weather's rain).

## Terrain surface water

ONE wetness field feeds ONE water surface ("Terrain/Water" tweaks, `Globals::settings.terrain.wet*`, `u_terrainWater_*` /
`u_terrain_wet*`). It is both the rain puddles on the ground and the continuation of the ocean onto the sand, so the two can never
disagree.

**The field** is the wetness clipmap (`TerrainWetnessPipeline`, next section): rain everywhere, 1 under the live ocean surface (its swash
tongue included), decaying back with "Dry time (s)" and spreading with "Diffusion (1/s)". "Slope drain" applies on both sides: the compute
pass divides wet-in and rain by it (map gradient), the terrain FS raises the decay by it per pixel (mesh normal).

## The wetness clipmap (`TerrainWetnessPipeline`)

`terrain_wetness.cs.glsl` / `.inc.glsl`; the tick state is `TerrainResources::advanceWetness`.

* **The image:** ONE persistent R16F image, `TERRAIN_WET_RES`² (1024²) texels of "Texel size (m)", stored **toroidally around the scene
  focus** exactly like the GI probe clipmap (slot = lattice & (RES−1); the CPU packs this tick's and the last tick's window origin into
  `u_terrain_wetOrigin` / `wetPrevOrigin`, and a texel whose coord was outside the last window starts dry).
* **The pass** decays `exp(−dt/dryTime)` (sharpened on warm ground from the map's own climate, "Dry temp sensitivity"), then **sets ground
  under the LIVE ocean surface to 1** — the same calm-depth + swash residual predicate the lit core uses for underwater sunlight, so the
  wet tongue is where the water was drawn, and permanently submerged seabed stays 1 until a drawdown exposes it — plus the rain (a uniform
  term, "Rain (1/s)", and the WEATHER's where it falls as rain at the texel's air temperature: "Weather/Rain wetting", see
  [Snow.md](Snow.md)) and the inland water target (The inland water map in [WaterSurface.md](WaterSurface.md)).
* GENERAL for life, two layers ping/ponged (the diffusion tent reads neighbours; "Terrain/Water/Diffusion on" is the baked `WET_DIFFUSION`
  define).
* The TERRAIN fragment shader (binding 18, UPDATE_AFTER_BIND) manual-bilinears it (never across the wrap seam) and derives everything in
  this doc's surface-water sections from it.
* **Disabled = the pass is skipped and the presence flag is 0**; re-enabling parks the previous origin out of range so nothing stale shows.
* **The pass runs on a FIXED TICK** ("Terrain/Water/Update rate (Hz)", default 20), not per frame: the UBO build accumulates the sim delta
  and ticks when it reaches the interval, integrating the whole accumulated delta at once; the primary executes the pass (before the forward
  pass) on tick frames only (`isWetnessTicking`). **Why:** the image is R16F, whose step is ~0.0005 at wetness 0.5 — a per-frame change at
  165 fps is below half a step and ROUNDS AWAY in `imageStore`, so rain and drying stalled and wetness depended on the framerate. A tick
  writes the ping/pong layer the last tick did not (`m_wetLayer`, NOT the frame-slot parity); between ticks the UBO keeps naming that layer
  and the last tick's window origin, so the reader stays consistent with the data. The origin therefore scrolls per tick.

## The water film (puddles)

### The level (`terrainPoolLevel`)

**The LEVEL** (`terrainPoolLevel`, `terrain_wetness.inc.glsl`) is how far that wetness fills the splat RELIEF - the same height composite the
tessellation displaces by: 0 = the relief's low points, 1 = its top. "Fill start" / "Fill full" bracket it in wetness, "Fill curve" shapes
the rise.

**The SLOPE sinks it** ("Film max slope (deg)" / "Film slope fade (deg)", `u_terrainWater_slopeCut` / `slopeFull` as smooth-normal y): full
below max - fade, 0 at the max, so a pool on a steepening slope recedes into the relief's low points instead of alpha-fading. The live-ocean
part of the film is NOT slope-limited. Clamped to 1: the level is a height INSIDE the relief, and an unclamped one lifts the film off the
ground.

### The surface (never tessellated) and the vertex lift

**The SURFACE: the film is NEVER tessellated** (a user decision: it follows the water level, not the relief). The terrain VS under
`TERRAIN_OVERLAY_PASS` lifts each vertex along the normal to `max(level, live ocean surface)` in the relief band (`terrainFilmLevel`), inside
the tessellation range only, with the TES's own distance fade and slope gate and the GROUND relief depth (the rock's is a per-pixel
coverage). A pool's surface is flat across a crevice, and at the waterline the film rides the ocean's own live displaced surface (the baked
water level + `underwaterLiveWaveY`). Capped at the relief top - above that the ocean draws its own surface and a film lifted to the same
height would z-fight it. Elsewhere (and with tessellation off) there is no lift.

* **Depth test GREATER_OR_EQUAL** (`PipelineVariant::depthGreaterOrEqual`): with no lift the film is bit-identical to the flat ground
  (`invariant gl_Position`), and the displaced ground hides it where it stands higher.
* The VS hands the lift on (`out_meshLift`, location 3, one float): the film FS rebuilds the mesh point from it (`TERRAIN_LIT_POS`) and
  lights and measures the relief from there. The wetness clipmap (18), the ocean maps (7) and the terrain data (19) are bound to the vertex
  stage for this.

### The coverage

**The COVERAGE** is how much water stands over a pixel: `(level - relief height) x relief depth` METRES (or the live ocean over the ground
where deeper, see the hand-over below), faded over the last "Edge fade (m)". The film therefore always dies exactly where its surface meets
the terrain, per pixel and shaped by the texture relief - not on the geometry's per-triangle outline or the clipmap's texel contour, both of
which pop in blocky.

### The flow

**The FLOW** ("Film flow speed (m/s)" `u_terrainWater_flowSpeed`, "Film flow min slope (deg)" `u_terrainWater_flowSlopeHalfTan` /
`flowSlopeTan`, "Film flow cycle (s)" `flowCycle`; `terrainFilmSurface`): the inland ripples run DOWNHILL.

* Direction: `+N.xz` of the smooth mesh normal (a normal leans toward the DOWNHILL side), exact per pixel. The bake's flow bits are CPU-only
  (not in the GPU block), and their 8-bit angles on 4 m texels would step anyway.
* Speed: the tweak (at 45 degrees) x sqrt(tan slope), x a slope GATE: none below half of "Film flow min slope", full from it (smoothstep on
  tan; default 8 degrees), so pools and flats lie still. sqrt(tan) alone moved gentle beaches too much; a tan^2 curve stilled them but slowed
  the moderate slopes with them. Off the shore only (x (1 - shore)): the shore band carries the ocean's own waves.
* A two-phase flow map on the finest cascade's slope tap and the detail tap. Each is sampled again half a cycle apart and crossfaded by a
  triangle, so neither phase's reset shows. The finest cascade's phase 1 is one slope-only tap after the cascade loop. The Jacobian (shore
  foam) does not flow; the LEAN moments ride the slopes' layer, so the finest cascade's travel with its phase-0 slope.

### The look

* **The LOOK** is the ocean's own (`terrainFilmSurface` / `terrainFilmShade`): "Waviness", "Normal scale", "Wind ripples". The film's
  Beer-Lambert TINT runs on the SAME water depth as the coverage - a puddle deepens toward its middle.
* **The film reflects the SKY only** (the baked mirror sky, fogged). Its scene mirror ray (`terrainFilmMirror`, the ocean's ray under the
  ocean's gates) is DISABLED behind `TERRAIN_FILM_RT_MIRROR` (a `constexpr false` in StaticMeshGraphicsPipeline): a ray query sets the film's
  register allocation for every pixel.
* **The film's base normal is the LEVEL water plane, not the ground normal** (sun, sky and lights match the ocean on sloped ground); it eases
  to the ground normal as the view flattens onto the plane (`V.y` 0.35 -> 0.05), because a hard switch drew a line at eye height.
* **Inland** (above the swash run-up, where the FFT depth weight is 0) the film takes wind ripples: the finest cascade keeps a slope weight of
  its own there ("Terrain/Water/Wind ripples", `u_terrainWater_rippleStrength`) - the film loop's existing taps, no extra fetch. The film also
  carries the ocean's sub-band DETAIL slope (the `oceanDetailSlope` math inlined, "Ocean/Shading/Detail ...", one extra tap), its crest foam
  (`oceanInstantFoam` inlined, shore-gated) and its own normal knob ("Normal scale", `u_terrainWater_normalScale`, x the ocean's normal
  strength); no foam inland, and the amplitude follows the ocean wind through the spectrum.

## The film's pass: the terrain overlay (`EPipelineIndex::TerrainOverlay`, variant 11)

**The film is the TERRAIN OVERLAY pass**: the terrain chunks overlapping the wetness clipmap drawn a SECOND time over the ground - the main
cull (`instanced_indirect.cs.glsl`) emits it for `TerrainLit` instances into its OWN list (binding 17, draw count [3]; same instance list,
count raised with `atomicMax` so every overlapping instance is inside the drawn range). `record()` draws it with `drawIndexedIndirectCount`
and variant 11 bound normally (it stays in the transparent execution set but is never routed there).

**Draw order: opaque execute → tessellated ground → grass → clutter → film → sky → transparent execute** (ocean, river, blended meshes), so
the ocean always blends over the film.

* The film re-draws the chunk's whole index range (the chunks have no skirts - "Edge stitching" in
  [`Docs/Context/Procedural/TerrainStreamer.md`](../Procedural/TerrainStreamer.md)).
* **The film has its own FS, `terrain_film.fs.glsl`**; the part it shares with the ground's `instanced_indirect_terrain.fs.glsl` (the wetness,
  the mirror sky, the splat include, `terrainFields`, `terrainWetness`) is `terrain_common.inc.glsl`. The pipeline's terrain define loops (lit
  debug, `LIT_RT_*`, `TERRAIN_POM`) match both FS paths (`isTerrainFragment`).
* Depth test GREATER_OR_EQUAL / write off, `early_fragment_tests`; uncovered pixels discard, DRY pixels EARLY - before the layer walk and the
  relief taps, from the raw wetness's pool level and the live ocean depth at the deepest relief (an exact bound). The FS composites DUAL-SOURCE
  (`PipelineVariant::dualSourceBlend`: out = K + ground * factor per channel, the film being linear in the ground colour) - it never reads the
  scene colour. The overlay resolves its own sun visibility: ONE hard shadow tap (one ray with the RT sun), as the ocean.
* **Why a separate pass:** the film set the terrain FS's register allocation for every pixel, filmed or not. **The overlay is meant to grow**
  (snow, deformation, other surface layers): any layer that is a K + factor composite fits as is; deformation would need displaced geometry and
  depth writes, which it does not do.
* The overlay runs the film in two stages (`terrainFilmSurface`, `terrainFilmShade` -> K + ground factor) with its OWN grid-light walk
  (specular only, full light shapes); the ground's wet gloss is off under it. (Merging the film's lights into the lit core's loop was tried and
  dropped, see "Tried and dropped" in [RegisterCounts.md](RegisterCounts.md).)

## The hand-over to the ocean

Two tweaks, so the seam is neither the film's nor the ocean's hard edge.

### "Ocean blend (m)": the film's side

* "Ocean blend (m)" (`u_terrainWater_oceanBlend`): `aboveLive` fades from 1 to 0 over this much LIVE water over the GROUND (`g_liveDepthBelow`
  at the tested point + that point's height over the relief ground). The film draws from its OWN list BEFORE the transparent execute (above), so
  the ocean always covers it and only the ocean's fade band shows the film. The film must still be gone before its surface sinks under the
  ocean's. **Keep the blend under the relief depth.**
* The film's coverage depth is `max(pool depth, live water over the ground)`, so the film always covers the ocean's thin edge, also where the
  wetness has not caught up yet. The Beer-Lambert tint runs on the same value.

### "Ocean edge fade (m)": the ocean's side (`oceanEdgeCover`)

"Ocean edge fade (m)" (`u_terrainWater_oceanEdgeFade`, min 0.01): **the ocean** (`ocean.fs.glsl`) fades out over this much water column, so its
mesh does not end in a hard line where it cuts the ground; the film under it carries the water.

* **A real blend:** the Ocean variant composites DUAL-SOURCE (out = ocean x a + scene x (1 - a)), and **the cull puts ocean instances in the
  TRANSPARENT sequence** so they draw after the ground. The ALPHA blends too (`PipelineVariant::dualSourceAlpha`): out.a = 0 + dst.a x
  (a > 0.5 ? 0 : 1), the TAA ocean flag where the ocean is most of the pixel. Top side only; a fully faded pixel returns before the shading.
  The band is an ease-out, cover = 1 - (1 - t)^2 with t = column / fade: always 0 at the bottom (the mesh edge stays hidden), mostly opaque
  above it.
* **The column is to the FILM's water surface**, where the ocean hands over to it: `terrainHeightAt(in_pos.xz)` + (`terrainPoolLevel(`the
  wetness clipmap`)` - 0.5) x the ground/beach relief depth, with the tessellation's distance falloff (0 past it or with tessellation off). The
  ocean therefore samples the wetness clipmap (binding 18, `terrain_wetness.inc.glsl`), at the pixel's own position, not `in_uv`'s undisplaced
  lattice point. The pool level's slope term takes the ground normal's y from the baked map's forward gradient over 4 m (two more taps). The
  whole fade is `oceanEdgeCover`.
* **NEAR DATA CASCADE ONLY** (x `terrainNearWeight`, `terrain_height.inc.glsl`): the far cascade is the generator's coarse stage, a different
  surface from the mesh. A fade from it made the ocean transparent wherever that surface stands above the sea - a band of bare seabed along
  every distant shore, which moved with "Terrain/Data map range (m)". Past the near cascade the ocean is opaque and the depth test cuts it
  against the mesh.
* **Edge foam was tried and REMOVED**: foam across the fade band made the fading edge opaque and showed the ocean's own LOD'd, clipmap-snapped
  edge stepping as the clipmap scrolls.
* **Not a dither:** an IGN discard (TAA-resolved) stayed as flickering noise, because TAA caps the history on ocean pixels.
* **Cost:** the ocean does not early-Z reject the tessellated seabed under it; that ground is shaded, then covered.

## The wet ground

### Wet darkening and gloss

**The GROUND** under the film: albedo x "Wet darkening" and the wet gloss, each with its own wetness threshold ("Darkening threshold" 0.3,
"Roughness threshold" 1.0; `u_terrainWater_darkeningThreshold` / `roughnessThreshold`). Each amount is `smoothstep(0, threshold, wet)`: a
plateau while the ground is soaked, a smooth fade to dry below the threshold. Tried and dropped: log10 ramps with "reach" tweaks, a gain on the
wetness (a hard edge where it saturated), an exponential curve.

### The drying pattern

**THE DRYING PATTERN** (the ground pass's darkening + gloss): ground dries in metre-scale ISLANDS, not uniformly.

* P (0..1, low = holds its water longest) is a world-anchored value fBm (`terrainFbm`) of "Drying pattern size (m)" (`invDryingPatternSize`),
  stretched from its central bunching toward 0..1 by "Drying pattern contrast" (`dryingContrastHalf`, clamped: higher = stronger islands).
  "Drying pattern relief" (`dryingPatternRelief`) of `surf.height` is mixed in, for fine breakup at the island edges.
* Each wet amount (above) becomes a LEVEL through P. Ground below it is wet, and above it is a dry island. The islands grow as the ground
  dries. Darkening and gloss share P, so with a higher roughness threshold an island loses its gloss first, then its darkness.
* Each level has its own soft band: "Darkening edge" (`darkeningEdge`) and "Roughness edge" (`roughnessEdge`), both 0.5 by default (narrow =
  crisp islands). "Drying pattern" (`dryingPattern`, 0..1) mixes from uniform drying to the patterned look. The pattern fades out where its
  cells shrink below a few pixels (`fwidth`): the noise would shimmer there.
* Where the field is at 1 (under the swash), the level is above all of P: all wet.
* Tried and dropped: the relief ALONE as the pattern (it tiles at the splat texture's scale: speckle, not patches), and a faster-drying power
  on the peaks' wetness (no threshold, so no islands).

### The wet specular and the sky reflection

**The wet SPECULAR** (the ground pass, with the gloss weight `glossW`):

* The lit core has NO environment specular (diffuse GI + the lights' GGX lobes only), so wet ground with one sun highlight reads as merely
  darker. (Not an fp16 problem: the half GGX's `|N x H|^2` error at the wet alpha is ~1e-6 against a^2 = 0.0064.)
* "Wet normal scale" (`wetNormalScale`): with the gloss, the normal map's tilt off the shading base is scaled (1 = unchanged). Below 1, water
  fills the micro relief and the highlight stays sharp. Above 1, the tilt is exaggerated. It is kept on the base's side of the horizon.
* The wet SKY REFLECTION (no tweak, always on): after `computeLitColor` (past the light loop's register peak), the film's sky model: the baked
  mirror sky along R, water Fresnel (F0 0.02), the film's roughness-to-blur rule (rough wet ground mirrors nothing), the texture AO as specular
  occlusion, and the mirror fog rule (Ocean ray rules in [WaterSurface.md](WaterSurface.md)). Gated by `aboveLive` and off under the film
  (`underFilm`, below), so the two never both mirror the sky. Two sky-map fetches on reflecting pixels only.

### Glints

**GLINTS** ("Glint size (m)" `u_terrainWater_invGlintSize`, "Glint coverage" `glintCoverage` (min 0.01), "Glint roughness" `glintRoughness`):
beaded water and flat wet grains catch the sun in small sharp points.

* Sparse world-anchored patches: a single-octave `terrainValueNoise` over glint-size cells, its peaks thresholded (`smoothstep(1 - coverage,
  1 - coverage / 2, n)`). They drop the roughness to a near-mirror alpha, on the wet gloss only (x `glossW`, not under the film or the live
  ocean).
* They fade out where a cell shrinks below ~0.3-0.7 pixel (`fwidth`, shared with the drying pattern), where they would only shimmer.

### Three roughnesses

* "Water roughness" (`u_terrainWater_waterRoughness`, perceptual) is the FILM's base, in the ocean's microfacet model.
* "Wet roughness" (`wetRoughness`, GGX alpha like the splat's `rough`) is the wet ground's roughness. It is full at the "Roughness threshold"
  and is broken into islands by the drying pattern.
* "Underwater roughness" (`underwaterRoughness`, GGX alpha) is the ground's roughness under WATER: the live ocean (`1 - aboveLive`, shows
  through the ocean's edge fade) and the FILM (`underFilm`). `underFilm` is the film's own coverage recomputed in the ground pass (the pool
  level through `surf.height`, over its "Edge fade (m)", with the ground relief depth as the metres) - not a wetness gate, so the wet gloss
  stops exactly at the film's outline.
* The darkening stays under the ocean, because the ocean's traced seabed is darkened the same.

## Rain occlusion map (`RainOcclusionPipeline`)

**`setRainOcclusionVolume`** — the RAIN OCCLUSION MAP for the weather particle volumes (`PARTICLE_FLAG_OCCLUDE`, see
[Particle](../Particle/CONTEXT.md)): ONE top-down orthographic view (`u_weather_rainOcclusionViewProj`, a plain matrix), **RAY-TRACED**
(`RainOcclusionPipeline`, `rain_occlusion.cs.glsl`) into ONE R32_UINT image (`RAIN_OCCLUSION_RESOLUTION`² = 512², 1 MB, always GENERAL).

* Per texel, two ray queries from the near plane straight down against THIS frame's TLAS: SOLID (CullNoOpaque) - the closest opaque hit's ortho
  depth (t / range, standard Z; a miss = 1); FOLIAGE (CullOpaque, up to that hit, candidates never confirmed) - the alpha-masked instances' top
  depth and layer count, each layer stopping "Particles/Rain occlusion foliage block" (0.7) of the rain (no texture alpha test; in the TLAS a
  tree is its shadow billboard). Packed: bits 0..15 solid depth, 16..27 top foliage depth (1 = none), 28..31 the pass fraction ×15.
* The sim (`rainSheltered`, usampler2D, nearest, its own bounds check = open sky outside) shelters a drop below the solid surface, and one below
  the foliage top whose FIXED draw (a hash of its seed, which changes only at a restart - no compounding over frames) is at or above the pass
  fraction.
* **ONE image for both frame slots**: the trace's opening barrier (src = compute reads) covers every earlier read on the queue, the previous
  frame's sim included.
* **Allocated only while active**: `present` switches it (GPU idle, re-record) when this frame's UBO asks for the map (a rain / snow volume with
  `Occlude`, "Particles/Rain occlusion" on, RT on); the compute pipeline is built on the first activation; inactive = a 1×1 open-sky
  placeholder. Bushes (no BLAS) and anything outside "RT/TLAS Range" / "Trees/RT range (m)" do not shelter. **Do not go back to a raster depth
  pass**: a second shadow cull + depth pipeline sized its cull output for the WHOLE instance capacity (~400 MB at 4M instances) for a map a few
  metres around the camera.
* It runs in the primary right after the GI step (the TLAS build's barrier covers compute), and the PARTICLE SIM runs behind it
  (`recordRainAndParticleSim`, both primaries), so the sim samples THIS frame's map (binding 10). Needs RT: with "RT/Enable RT" off the UBO turns
  the shelter test off.
* The particle system requests the box every frame (main thread after the begin-frame join, the scene-focus pattern); `present` latches it for
  the NEXT frame's `buildUboRainOcclusion` (eye "Rain occlusion pad" m above the box top, footprint padded 25 % for the one-frame lag), and the
  primary executes the pass only when the UBO it was built with says so (`u_weather_rainOcclusionPresent`), so the pass and the sim's test never
  disagree. No request or "Particles/Rain occlusion" off = the params are zero and the sim's shelter test is off.
* Tweaks under "Particles": Rain occlusion (on by default), Rain occlusion pad, Rain occlusion bias (the depth below the surface that counts as
  sheltered), Rain occlusion foliage block.
