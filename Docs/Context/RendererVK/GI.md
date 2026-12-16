# GI probes: grid, update schedule, temporal blend, visibility, records

The ray-traced global illumination probes (the DDGI-like clipmap): the grid's shape, which probes trace when, how a visit
blends, the Chebyshev visibility test against light leaks, the sun / sky rescale at dawn and dusk, sky visibility, what a
gather ray does at a hit and a miss, the debug views, and the two command records with the TLAS build.

**Code:** `Assets/Shaders/GI/gi_probe_trace.cs.glsl`, `gi_probe.inc.glsl`, `gi_direct.inc.glsl`, `gi_tlas_instances.cs.glsl`,
`gi_probe_debug.*.glsl`; `Code/RendererVK/Private/Pipeline/GIProbePipeline.cpp`, `Code/RendererVK/Private/Objects/AccelerationStructure.cpp`,
`Code/RendererVK/Private/RendererSettings.cpp`. Tweaks: "GI", "RT" (`Globals::settings.gi`).

**See also:** [GIVolume.md](GIVolume.md) (the sky map, the irradiance volume, **the lookup that a shading pass calls**),
[CloudShadows.md](CloudShadows.md) (GI under cloud shadows), [Lighting.md](Lighting.md) (the scene focus, RTAO).

## The grid

### Shape (a baked define)

**GI grid shape** ("GI/Cascades", "Probes X/Y/Z (log2)", "Focus Y offset (m)") is `Globals::settings.gi.grid`
(`GiGridConfig`, Settings.Render), injected into EVERY shader compile as `GI_NUM_CASCADES`, `GI_PROBE_DIM_X/Y/Z` and
`GI_FOCUS_Y_OFFSET` (Shader.cpp `buildLayoutPreamble`), so the toroidal addressing stays constant-folded. Dims are powers of
two (the `lc & (DIM-1)` mask) and every dim ≥ 4 keeps the probe count a multiple of 64 (the trace's sky workgroup). A
positive Y offset lifts the grid centre so more probes sit above the ground than below.

A change runs the Renderer's listener (`Renderer::attachSettingsListeners`, RendererSettings.cpp): GPU idle →
`resizeGrid()` (SH buffer re-allocated, clear scheduled; the consumers rebind it at their next record) →
`Renderer::reloadShaders()`. Every setting registers (main, `Settings::register*`) BEFORE the Renderer initializes, so a
`--tweak` override is live for every shader and for the buffer `GIProbePipeline::initialize` allocates.

**Every reload listener in `Renderer` returns while `!m_initialized`** (state the pipelines read at creation is handed over
before that test): a Saved or override value can fire the listener before the device and the pipelines exist, and a reload
there crashes.

The cascades centre on the scene focus (`giCascadeOrigin(c, u_sceneFocus.xyz)`), see [Lighting.md](Lighting.md).

### A wave is a 4x4x4 probe block

The id -> lattice mapping is in the trace's `main`; storage is addressed by lattice coord, so the mapping is free. A per-wave
exit only saves time when the whole wave exits, and a block is what is spatially coherent.

**The blocks are WORLD-aligned (`lc >> 2`, `giWaveMin`), NOT window-relative** — the id enumerates toroidal SLOT space, whose
4x4x4 blocks are world blocks because every dim is a multiple of 4. Window-relative blocks re-partition every probe each time
the window scrolls a cell: a probe being walked AWAY from could land in a nearer block and speed UP. The one block per axis
that straddles the wrap seam has its halves on opposite window faces; `giWaveMin` folds it so all 64 lanes agree.

### The cross-cascade fade (`giCascadeFade`)

Continuous in the sample point, measured from the UNSNAPPED focus as a box of `DIM/2 - 2` cells (the snapped window always
holds that box, so fade > 0 implies the stencil fits), smoothstepped. A fade from the integer cell index or the snapped
window steps along the seam on every scroll. Past the box a finer cascade is NOT sampled.

The two cascades blend as UNCLAMPED irradiance (`giSampleCascade` returns `giEvalSHLinear` against `giIrradianceBasis(n)`)
and are clamped once — identical to blending the SH coefficients, because everything before the `max(0)` is linear in them,
but 3 live floats per cascade instead of 12. The outermost cascade's coverage fade (shading and `giEvalBounce`) uses the same
function with a 0.2 band.

## The update schedule

### The interval is one product (`giWaveUpdateInterval`)

**THE update interval of a wave is ONE product** (gi_probe.inc.glsl): "GI/Update Interval Mult" (the global factor — **NOT a
frame count on its own**) x the priority factor x the covered factor, floored ONCE (so it moves in single frames) and at ONE
frame: **a close block's priority factor < 1 cancels the multiplier, down to every frame.** The 1e6-frame ceiling is numeric
safety for the uint conversion only. A wave traces every that many frames, interleaved per WORKGROUP (whole waves exit).
Fresh (just scrolled-in) probes always trace.

### Update priority (`giWavePriority`)

A float factor with NO bounds: `(focusDist / priorityDist) ^ falloff / viewBoost`.

* **"GI/Priority Falloff"** is how hard the rate drops with distance: 1 = interval proportional to distance, 2 = to its
  square (the far field all but stops), 0.5 = gentle, 0 = no distance term. The curve pivots on `priorityDist`, so CLOSER
  than it a higher falloff is a FASTER rate.
* `focusDist` is measured from **`u_sceneFocus`**, not the camera, **to the block's bounding sphere: centre distance MINUS
  the block radius** (3.6 spacings: 7 m in cascade 0, 58 m in cascade 3, the same radius the frustum test uses). So a coarse
  block counts as nearer, and updates faster, than a fine block at the same centre distance.
* **"GI/Priority Distance (m)"** = the NOMINAL-RATE distance of a block OUT of view: a block there has factor 1 and traces at
  exactly the interval multiplier, whatever the falloff.
* **`viewBoost` = "GI/Priority Frustum Weight" (>= 1) for a block IN `u_frustumPlanes`** — its interval is divided by it —
  **fading to 1 over `priorityDist` metres outside the frustum** (a block just off screen keeps most of it). The weight acts
  on the VISIBLE blocks on purpose: the debug colours can show it, and it is the big lever in first person, where most of the
  near cascades is out of view.
* Defaults: 8 m / falloff 1.5 / weight 5, interval mult 16, 17 rays, temporal alpha 0.025. In view the interval is
  `16 x (d / 8)^1.5 / 5` frames — every frame within ~3.7 m, 3 at 8 m, 12 at 20 m, 50 at 50 m; out of view, 5x that. The
  values ride `u_rt_giIntervalMult` / `giPriorityDist` / `giPriorityFalloff` / `giPriorityFrustumWeight`.

### Covered waves (hollow cascades)

The priority distance is in CELLS, so the centre of every coarse cascade — the 1/8 under the next finer window, which no
lookup reads — would have that cascade's highest rate. `giWaveCovered` (gi_probe.inc.glsl) is true when the block plus one
spacing of trilinear support sits inside the finer cascade's fade == 1 box (minus half a finer cell for the normal-bias
difference); `giWaveUpdateInterval` then multiplies by `GI_COVERED_INTERVAL` (16).

**Not a skip:** the probes stay warm for the all-dead fall-through and for the moment the finer window scrolls off them. The
test reads `GI_CASCADE_FADE_BAND` (0.1 of the narrowest dim, shared with `evalProbeCoverage`) — **widen the band and fewer
blocks are covered; the two cannot drift apart because both read the define.**

### Dead-probe skipping and the embedded fraction

A probe whose stored backface fraction is past `GI_BACKFACE_DEAD_MAX` (under the terrain, inside a wall — the lookup rejects
it anyway) traces only every `GI_DEAD_INTERVAL` (8) regular visits, enough for the escape relocation and the wake-up; an
escape visit pins the stored fraction to exactly DEAD_MAX so the next visit is not skipped.

**The stored fraction is the EMBEDDED fraction:** the backface-hit fraction × the enclosure, a smoothstep of the backface
share of the hits (front hits counted within the depth cap) over `GI_ENCLOSED_SHARE_MIN` 0.6 .. `_MAX` 0.85. Inside a closed
solid every hit is a backface (share ≈ 1); among double-sided geometry — a tree canopy's leaf diamonds and opaque-traced
cards — about half are, and the raw fraction relocated canopy probes on every visit and marked them dead. The escape, the
dead skip/rejection and the just-escaped flush all read the weighted value.

### Does GI run in this frame

It is known only in `present()` (no instances = no GI at all; RT or GI off; no TLAS yet), after the UBO build. So
`buildUboRayTracing` consumes nothing: `noteGiFrameRan` (`recordCommandBuffers`, with the primary) moves the traced focus and
ends the full-bake request on the frames whose cached GI secondary holds the trace (`PerFrameData::giTraceRecorded`). A
request consumed on a frame with no GI is lost: probes that scrolled in are never replaced, and they hold the data of the
probe that scrolled out.

### The warm-up frame of a cleared buffer

**A CLEARED probe buffer (start-up, a grid change) gets one WARM-UP frame** (`u_gi_skyOnly`, `m_giWarmup`: no trace ran since
the clear). The trace projects the sky SH and the levels only, the bake copies the sky SH only (the images keep W = 0). The
frame after it has no traced focus (`GI_NO_FOCUS`), so EVERY probe is fresh and replaced, and the bake is full.

Two reasons: the misses read LAST frame's sky SH (black on the first traced frame), and a cleared probe that is not fresh
waits for its wave's regular visit - minutes in the far field, far longer under a finer cascade - while every reader takes it
for a live BLACK probe with sky visibility 0 (a black band at the outer cascades, black sky reflections on the water there).

**New geometry does NOT clear the persistent probe buffer**: stale irradiance next to it self-corrects, as embedded probes
relocate and the rest re-converge at the temporal blend rate.

## The temporal blend

### Temporal alpha

**"GI/Temporal Alpha" is the per-frame blend AT 60 FPS**: `getTraceParams0` compounds it over the WALL delta
(`u_gi_temporalAlpha` = this frame's alpha; wall, not sim, so GI converges through a pause; clamped so a hitch cannot replace
the history), which makes convergence — and the speed at which the blend's noise wanders — frame-rate independent.

The per-visit alpha compounds that over the interval, `1 - (1 - a)^interval`, capped at `GI_VISIT_ALPHA_MAX` (0.15), so
wall-time convergence holds until one visit would dominate the history; past the cap the far tiers converge slower instead of
flickering. To pay for that, **a fresh probe's replace visit traces `GI_FRESH_RAY_MULT` (4) x the rays** — its one snapshot
is the whole history until the next, rarer, visit.

### Temporal stability (visit clamp, change detection)

The blend averages the last ~1/alpha visits, so per-visit noise reads as a slow DRIFT, and ray count only buys sqrt(N):

* the per-visit shift of the ray lattice is an **R2 sequence over the wave's visit number** (integer fixed point; the
  per-probe hash only decorrelates neighbours), so the blended shifts are stratified instead of white;
* and a **visit clamp with change detection** on the irradiance blend. Each probe keeps its visits' DC luminance history in
  `GI_SUN_V4.zw`: a slow second moment (plain alpha) gives sigma around the stored luminance (floored at
  `GI_SIGMA_MIN_REL`), a fast mean (`GI_FAST_MEAN_ALPHA`) follows the recent visits. A regular visit outside stored ±
  `GI_CLAMP_SIGMA` sigma is SCALED onto the bound (all SH coefficients and the sun part: direction and sun fraction kept),
  both ways.
* A REAL change moves the fast mean, noise does not: the fast mean `GI_CHANGE_SIGMA` off and the previous one
  `GI_CHANGE_CONFIRM_SIGMA` off on the same side (two visits, so one spike cannot trigger it) blends that visit unclamped at
  `GI_CHANGE_ALPHA`.
* The moments are never clamped, so sigma widens while a change passes; a replace restarts them with `GI_SIGMA_INIT_REL` as
  sigma. Boosted visits (relocation, just escaped) skip both, and a CLEARED (all-zero) slot is replaced like a fresh one.

### Sun / sky rescale (dawn, dusk): the probes store normalized light

A visit's sun part (`GI_SUN_V4.x`: the direct sun at hits, the sunlit ground on misses, the sun share of the bounce) and sky
part (the high fp16 half of `GI_SUN_V4.y`: the rest of the misses + the sky-radiance light) are DC luminances divided by the
visit's levels — `giSunLevel()` (luma of `u_sunTransmittance × u_sunColor × u_sunVisible`) and `giSkyLevel(sky SH c0)` (its
DC minus the sunlit-ground DC) — and the SH is scaled to match. Everything after that in the trace (the visit clamp, the
change detection, the blend) sees the normalized visit, so a global dimming is neither clamped nor a "change".

`giRescale` is the inverse at given levels: **the volume bake writes ABSOLUTE light at the REFERENCE levels**
(`GI_SKY_REF_V4`), and the probe-loop lookups (`giSampleCascade`, `giEvalBounce`, the debug view) rescale at this frame's
(`GI_SKY_LEVELS_V4`). Both live in the sky slot after the sky SH (`GI_SKY_SLOT_STRIDE`), written by the trace's sky
workgroup. The reference moves, with a full bake, when this frame's levels are more than **"GI/Light rescale step"** (default
0.02) of their sum away, so every voxel is always baked at one set of levels (a partial bake leaves no seam). So the
BRIGHTNESS follows the sun / sky at every distance at once; the colour and direction change still waits for each probe's
updates.

* **The volume has no sky channel, so the bounce's non-sun part stays absolute** ("rest", with the grid lights): a lookup
  cannot split the sky's bounce from a lamp's, and rescaling a lamp's bounce by the sky level would flash it at dawn. Only
  that second-order term lags as before.
* The levels the trace normalizes with are this frame's sun and the sky SH its misses read (last frame's copy in volume
  mode); the one-frame difference is far below the step.
* **A part normalizes only against a level that can hold it** (level > `GI_LEVEL_MIN` and part <= `GI_PART_MAX` (4) x level);
  otherwise it stays absolute in the rest. The volume's sky SH copy is ZERO before the first bake while the sky-radiance
  light is not: a part divided by a near-zero level made white GI at start-up that the far probes kept for minutes.

## The visibility test (Chebyshev, light leaks)

**It has THREE knobs, one job each** (`u_rt_giVis*`; `giVisMoments` in gi_probe.inc.glsl, shared with the debug view):

* "GI/Vis Mean Scale" (1.2) moves the occlusion THRESHOLD — it scales the DEPTH, so the second moment scales by k² and the
  variance stays consistent (**scaling the mean alone makes `mean2 - (k·mean)²` negative nearly everywhere**, and the variance
  is always the floor); a wall at m reads as k·m, so (k - 1)·m behind it leaks.
* "GI/Vis Variance Floor" (0.35 spacings) is the MINIMUM edge softness (covers the L1 mean's 0.15..0.4-spacing error toward a
  wall; under ~0.25 the ray jitter moves the edge); the measured variance widens it sideways past a wall, where the L1 mean is
  1.4..1.75x too short.
* "GI/Vis Weight Floor" (0.01) is the leak level and the all-occluded fallback.
* The exponent is the fixed `GI_VIS_CHEB_POWER` (2): near the threshold the weight is ~ 1 - p(Δ/σ)², so a power tweak only
  rescales the floor; an additive mean bias was removed too (same effect as the scale or the floor).
* **"No depth data" is tested on the DC coefficient (`d2sh.x`), never on the reconstructed mean2** — that rings to <= 0
  toward a close wall.

## Sky visibility (`giSkyVisibility`)

The low fp16 half of `GI_SUN_V4.y`, packed with the sky part by `giPackSkyVis` — only bit casts on that float, never
arithmetic: the cosine-weighted share of the upper hemisphere (about `u_skyUp`) whose rays miss, blended at the plain alpha,
baked × W into the volume tail's `.a`. `giSkyVisibility(pos, n)` reads it (one tail fetch, the next cascade where the first is
dead, open sky past the field; 1 without the volume).

It occludes the sky reflections the diffuse GI does not carry: the terrain's wet sky reflection and the film overlay's sky
mirror + blurred sky share (a puddle under a roof mirrors no sky), and the ocean's top side: its blurred sky share and the
mirror's sky fallback - a traced mirror HIT is geometry and keeps its weight. (Not on the view from below the surface.)

**Keep it register-neutral:** the trace derives the miss terms per miss in `traceMiss` (one accumulator across the ray-query
loop, the hemisphere total taken as its expectation N / 4) - holding the sun direction, up and the sums across the loop cost
the trace 96 -> 128 registers; the terrain folds its lookup into `skyReflW` before the lit core.

## What a gather ray does

* **Direct light at a gather hit is ray-traced-shadowed for EVERY light:** the sun through `g_sunShadowOverride`, the grid
  lights through `giLightIrradianceShadowed` (gi_direct.inc.glsl, compiled in by the trace's `GI_LIGHT_RT_SHADOWS`; one ray
  to the light's centre, only past `GI_LIGHT_SHADOW_MIN`, and only while `u_rt_lightShadows` is on). Unshadowed, a lamp lights
  every hit in its range through walls — a leak the probe visibility test cannot see. The trace includes rt_shadow.inc.glsl
  BEFORE gi_direct.inc.glsl for this.
* **Miss rays AND the virtual sky probe sample THE SKY MAP** ([GIVolume.md](GIVolume.md)) instead of marching the atmosphere,
  so the out-of-field fallback matches the misses by construction. The below-horizon misses come from the mirrored sky, so
  the "Sky/Sun" "Ground Albedo" can stay 0 without dark dots on sunlit floors.
* **Gather hits use `giEvalBounce`** (gi_probe.inc.glsl, write side; probe path only): the cheap multi-bounce lookup — no
  Chebyshev, no cross-cascade blend — because the result is temporally blended. It picks its cascade with the shading lookup's
  `giStartCascade` (not the tracing probe's own cascade, whose covered coarse probes are nearly stale) and has the same
  one-cascade dead fall-through.
* **Every ray-hit vertex fetch** (the trace, RTAO, `rt_shadow.inc.glsl`, the ocean's and the terrain's mirror hits) reads
  `MeshVertex in_vertices[]` from `mesh_vertex.inc.glsl` (plain std430; the skinning pass uses it too). **`MeshVertex` is 3 ×
  vec4 — `positionU`, `normalV`, `tangent` — with the texCoord in the two `.w`**, so every member is 16 B-aligned (one wide
  load each) and position stays at offset 0 for the BLAS build. The vertex input binds locations 0 / 1 as vec4s (a shader
  without uv declares vec3 there).
* The terrain is not in the TLAS: the trace stops at the terrain ray march's hit ("THE TERRAIN RAY MARCH" in
  [Terrain.md](Terrain.md)).
* The probe buffer is **NOT `coherent`** in the trace (each invocation writes only its own probe; stale cross-probe reads are
  by design).
* **TLAS exclusions are INACTIVE instances** (reference 0, `gi_tlas_instances.cs.glsl`), which the build skips entirely, not
  mask-0 nodes.

## The two records (prep and cached), the TLAS build

**THE GI RECORD IS SPLIT IN TWO.**

* `recordGlobalIllumPrep` is the PER-FRAME secondary (GPU scope "BLAS builds") — the work whose content changes frame to
  frame: one-shot static BLAS builds, compaction copies, the skinned BLAS rebuild, **the TLAS-instance write and the TLAS
  build over this frame's LIVE instance count**, the one-time probe clear.
* `recordGlobalIllum` is a CACHED secondary (recorded with the scene secondaries, scope "TLAS + probe trace"): the sky map,
  the probe trace and the volume bake. **Everything per-frame in it rides the UBO** — `u_rt` / `u_gi` (the trace tweaks, last
  frame's focus, the TLAS range), `u_frameIndex`, `u_sceneFocus` — so neither shader has push constants.

### The BLAS (`AccelerationStructure`)

* **One BLAS per unique mesh**, built straight from the shared vertex / index buffers with the mesh's EXACT vertex count (`maxVertex`
  must be tight: a BLAS spanning the scene degenerates its BVH). Aliased levels (a LOD chain, `setMeshAlias`) and streamed-out
  meshes (indexCount 0) build none.
* **The address entries are published per slot.** The CPU keeps the authoritative `m_staticBlasAddr`; each frame slot drains only its
  own dirty list in `syncFrameAddresses`, because writing an in-flight slot races its TLAS-instance compute.
* **Two ways a BLAS dies.** Streaming eviction (`onMeshEvicted`) destroys it at once: only for sets cold long enough that no in-flight
  TLAS holds it. Container teardown (`onMeshRangeFreed`) RETIRES it for `NUM_FRAMES_IN_FLIGHT` compaction calls instead.
* **Compaction:** a build batch's compacted-size query is read `NUM_FRAMES_IN_FLIGHT + 1` `recordCompaction` calls after the build
  (the fence of the frame that submitted it is first waited two frames later). The BLAS is then copied into a right-sized buffer.
* **Skinned BLASes** are double-buffered per frame slot and rebuilt in place each frame; a parked bundle (no primitives) keeps its slot.
* **Scratch:** one region, as large as the largest build; the builds run one after another with a barrier between each pair.

### The TLAS

* **One TLAS per frame slot.** A single shared TLAS is write-after-read raced by the next frame's rebuild (pipelined on one queue):
  device lost.
* **Why the TLAS is per frame:** a build's primitive count is a recorded CPU value, so a cached build would have to cover the
  instance buffer's whole CAPACITY. The live count is final before the record (`present()` sets `m_giTlasDemand`,
  `giTlasLiveCount()`, before `recordCommandBuffers`), and an indirect build is no option (NVIDIA offers no indirect
  acceleration-structure build). The build always runs, at count 0 too (an empty TLAS): a skipped one would keep records that
  may reference freed BLASes.
* **`u_present_giTlasNumInstances` is a `UboPresent` value** (`giTlasLiveCount()`, written in `present()`), never a beginFrame
  UBO value: the live count is not known there, and a 0 count gives an empty TLAS and no ray hits anywhere (RT shadows, RTAO,
  GI, ocean rays) with no validation error.
* `AccelerationStructure::ensureTlasCapacity` (CPU, at the top of `recordCommandBuffers`) sizes each slot's TLAS to that
  capacity and invalidates on a handle change, so the GI/RTAO/fog secondaries and the forward set's TLAS descriptor all
  re-record together. Invalidation also comes from the instance-capacity growth and from the "RT/Enable RT" + "GI/Enable GI"
  tweaks (baked in). The trace set's texture array is filled at set allocation (`fillTextureDescriptors`) and kept current per
  slot by the streamer's pending-write path — the record never rewrites it.

### No allocation per record

* **`DescriptorSetUpdateInfo` holds small-buffer vectors** (`oc::small_vector<…, 2>`, CommandBuffer.ixx): the per-frame
  passes build these as temporaries with one info each; with `oc::vector` every entry was a heap allocation per record.
* **"Record GI" allocates nothing per frame.** `GIProbePipeline` keeps its `DescriptorSetUpdateInfo` lists as members
  (`buildUpdateScratch`, handles patched per record), and `AccelerationStructure::recordBuildSkinnedBlas` refills member build
  arrays. Keep it that way: a per-frame `oc::vector` temporary in that scope shows up as memory churn in the profiler.

## The probe debug view

**It draws SPHERE IMPOSTORS in every mode** (a camera-facing quad, 6 verts; the fragment shader intersects the sphere and
writes the hit's `gl_FragDepth`), so both debug bindings carry the fragment stage. The irradiance mode evaluates the SH per
pixel along the true normal, scaled by "GI/Strength" (`u_rt_giStrength`) like the scene's lookup and unshaded; the
flat-colour modes are shaded off the sphere normal. **The impostors need depth WRITES to sort among themselves** (draw order
cannot: a far fine-cascade sphere would overdraw a near coarse one), so the stage runs in the "Scene opaque" group, before the
depth turns read-only (see the frame order in [Frame.md](Frame.md)).

"GI/Debug probe colour" (key O cycles):

* **"Update priority"** shares `giWaveUpdateInterval` and shows the wave's ACTUAL interval in frames: MAGENTA = every frame (a
  hue the ramp never makes; white would be ambiguous, the ramp's yellow can clip to it through exposure / bloom), then a LOG
  ramp blue (2 frames) -> green (~22) -> yellow (~76) -> red (256 or more), dead probes dimmed.
* **"Relocation / backface"** shows the misc vec4: red = the lookup's backface-dead fade, blue = the relocation offset over
  its clamp, yellow = escaped on its last visit (the stored fraction pinned to exactly DEAD_MAX) — a probe that keeps
  returning to yellow is re-escaping, and jumps at its visit rate.
* **"Visibility"** is per pixel like irradiance: for the sphere normal n it rebuilds what `giSampleCascade`'s Chebyshev test
  sees for a surface in direction n from the probe (same mean scale, cap and variance floor): grey = mean distance over the cap
  (black = occluder at the probe, white = open), orange tint (multiplied) = deviation above the variance floor (edge softness,
  linear to cap / 2), magenta = no depth data yet, dead probes dimmed.
