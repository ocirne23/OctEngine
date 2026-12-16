# Lighting: overview, scene focus, RTAO, sun cycle, beam lights

The overview of the lighting docs, plus: the scene focus (the point that every distance falloff measures from), ray-traced
ambient occlusion and the depth-derived normals, the sun cycle (time of day), and beam lights (light tubes, beacon columns,
beam cards).

**Code:** `Code/RendererVK/Public/Renderer.ixx` (`setSceneFocus`), `Code/RendererVK/Public/Light.ixx` (`BeamLight`),
`Code/RendererVK/Private/RendererUbo.cpp` (`advanceSunCycle`), `Code/RendererVK/Private/Util/LightingUtils.ixx`, `Code/RendererVK/Private/Pipeline/RTAOPipeline.cpp`,
`Code/RendererVK/Private/Pipeline/BeamCardPipeline.cpp`, `Code/RendererVK/Private/Pipeline/LightGridComputePipeline.cpp`; `Assets/Shaders/Lighting/rtao.cs.glsl`, `ao_temporal.cs.glsl`,
`ao_spatial.cs.glsl`, `local_lights.inc.glsl`, `Assets/Shaders/Sky/beam_glow.inc.glsl`. Tweaks: "Sky", "Sky/Sun", "RTAO",
"Editor/Freeze scene focus".

**See also:** read [CONTEXT.md](CONTEXT.md) first.

| To change | Read |
|---|---|
| GI probes: update rate, temporal blend, visibility test, sun / sky rescale, sky visibility, the TLAS record | [GI.md](GI.md) |
| The sky map, the GI irradiance volume, the GI lookup in a shader, the forward set's binding numbers | [GIVolume.md](GIVolume.md) |
| Sun shadow cascades' cost and casters, the terrain sun march (long-range shadows) | [SunShadows.md](SunShadows.md) |
| The atmosphere (haze, humidity, ozone, multiple scattering), aerial perspective | [Atmosphere.md](Atmosphere.md) |
| Cloud shadows | [CloudShadows.md](CloudShadows.md) |
| How the local lights are binned (the light grid) | [LightGrid.md](LightGrid.md) |

## The scene focus

`Renderer::setSceneFocus(worldPos)` / `clearSceneFocus()` set the world point every DISTANCE-BASED QUALITY FALLOFF measures
from; it reaches the shaders as `u_sceneFocus`. The game sets its PLAYER every windowed frame, so the top-down camera
hanging in empty sky shapes none of these.

**Anything new that fades or early-outs by distance measures from `u_sceneFocus`, never `u_viewPos`** (view-ray geometry is
the exception).

**Cleared, it is the GROUND under the camera** (`defaultSceneFocus`): the camera's x / z at min(its height, the surface
height there) - the App feeds `setFocusGround` every frame before the begin-frame kick from
`TerrainStreamer::surfaceHeightAt` (max(ground, water level) of the terrain-data bake's CPU copy, near cascade else far;
`clearFocusGround` without a bake = the camera itself). So from high up the sun cascades (a real focus: spheres, not the
camera-frustum slices), the GI window, RTAO and the TLAS range stay on the terrain below, not in empty sky.

**"Editor/Freeze scene focus"** holds the focus it had when switched on (captured in `beginFrame` next to `m_cameraPos`), so
the camera can fly away and look at the falloffs from outside.

### What measures from it

* **Sun cascades** (`computeSunCascades`). Focused: cascade c is the SPHERE of radius `splits[c + 1]` around the focus
  (nested), and `getSunCascade` (PCSS), `giSunShadow` (GI) and the debug overlay pick by distance to `u_sceneFocus`, so
  "Shadows/Max distance (m)" and the split lambda are metres from the point. Cleared: the classic camera-frustum slices.
* **GI clipmap + TLAS range.** `giCascadeOrigin(c, u_sceneFocus.xyz)` centres every probe cascade on the focus (sample,
  trace and debug sides alike), the trace's previous-window freshness test uses the focus of the last frame whose trace RAN
  (`m_giTracedFocus`, published as `u_gi_prevFocus`), and the TLAS instance range bound ("RT/TLAS Range",
  `u_rt_giTlasRange`) is measured from `u_sceneFocus` too, so the ray-traced set is the geometry around the player. The
  grid's shape, its warm-up and the frames on which the trace runs: [GI.md](GI.md).
* **RTAO** "Fade Start" / "Max Distance": the fade and the trace early-out in `rtao.cs.glsl`, and the forward pass's
  upsample-skip gate, all measure from `u_sceneFocus`. The ray-origin distance bias stays on the CAMERA distance — it
  compensates a depth-reconstruction error that lies along the view ray, and so do the upsample's depth weights.

### Shadow presets (`shadowParams`)

`shadowParams()` / `setShadowParams()` expose the same `ShadowParams` block the "Shadows" tweaks edit, so a mode can install
a preset that stays live in the panel (the game's match ctor/dtor; the dtor keeps the current `debugMode`, which is a baked
define).

## RTAO and normals

### The RTAO passes (`RTAOPipeline`)

Three half-res compute passes, all images GENERAL: **trace** (ray query on the GI TLAS from the scene depth, raw AO),
**temporal** (reprojects last frame's accumulated AO by `prevMvp`, rejects disocclusions, blends; this frame's result is the next
history, ping-ponged like the GI grid), **spatial** (depth / plane-aware bilateral blur to the final AO). The output is `rgb` = the
bent normal (world space, average unoccluded direction) and `a` = AO. A zero bent normal means none.

### The forward pass reads last frame's AO

`sampleAOBilateral` (instanced_indirect_lit.inc.glsl) reprojects the fragment in clip space (`fragPrevClip` off
`gl_FragCoord`: the camera through `u_reprojClip` plus the point's own motion, `MOTION_WORLD_DELTA` - see "Motion vectors"
([PostProcess.md](PostProcess.md))), samples the PREVIOUS slot's AO image (binding 13) and weights the 2x2 taps by their
world distance to where the point WAS, reconstructed from the PREVIOUS slot's depth (binding 12, `u_prevDepth`,
`u_prevInvMvp`, last frame's jitter).

* No input comes from this frame, so the trace has NO ordering constraint against the forward pass (this is what allows no
  depth prepass).
* Static geometry is exact under camera motion, and a moving object reads its own AO from where it was (the terrain has no
  `MOTION_WORLD_DELTA`: it compiles the camera-only path).
* No valid tap (disocclusion, off-screen) = `(0, 0, 0, 1)`: no occlusion, no bent normal.
* **All eight fetches (4 depth + 4 AO, `textureLod`, AO held half) are issued first, then the weights** - one
  texture-latency wait instead of each AO tap sitting behind its own depth test.

### Normals come from depth

**THERE IS NO NORMAL CONSUMER LEFT BUT TAA's OCEAN FLAG.** RTAO, its spatial blur, the decals and the particle collision
derive a GEOMETRIC normal from depth: `normalFromDepth` (shared.inc.glsl) — per axis the neighbour with the closer depth,
built on `viewRelFromDepth`, the CAMERA-RELATIVE reconstruction (`worldPosFromDepth` rounds at the scale of the world
coordinate, which is a pixel footprint near the camera: fine for a position, noise for a difference of neighbours). The
blur's crease edge-stop is the tap's distance off the centre's tangent plane (sigma = one AO texel's world footprint), not a
per-tap normal compare.

**A ZERO bent normal in the AO image means "none"** (past the max distance, fully occluded, background): the lit shader then
keeps its own shading normal, so the depth-derived facets never reach the GI lookup.

### Grass, clutter and tree leaves are holes in the AO

They are in the depth image but not in the TLAS, and they read no RTAO (`LIT_NO_RTAO`; the tree FS, which also draws the
bark, skips the read per fragment: `LIT_RTAO_SKIP` - "RTAO AND THE TREES" in [TreeShading.md](TreeShading.md)). A trace from
their depth is a near-random normal a few cm above the ground, its history fails under the wind, and the ground between the
blades upsamples it: grain at range, worse at a lower DLSS render resolution.

So their fragments write the NO-AO flag into the motion target (`motionVectorNoAo`, see "Motion vectors"
([PostProcess.md](PostProcess.md))); the trace reads it (binding 1) and writes a HOLE (a = -1) without rays, the temporal
pass keeps the hole and rejects hole history taps, and the spatial pass fills a hole like the background (Gaussian over the
traced texels around, `(0, 0, 0, 1)` with none), and skips holes in the blur. The final image holds no hole.

## The sun cycle (time of day)

The tweaks at the top of "Sky" hold the cycle: "Sun cycle", "Sun cycle paused", "Time of day (h)", "Sun cycle speed (x real
time)", "Latitude (deg)", "Day of year". "Sky/Sun" holds the sun and its light: "Sun Direction", "Sun Color", "Ambient",
"Sky Radiance", "Night sky radiance", "Ground Albedo", "Ground Horizon", "Sun Angle Cos", "Sun Glow". The sky draw's switch
is "Sky/Atmosphere/Enabled".

On by default, starting at 5 h (before a sunrise); "Sun cycle paused" holds the time (the direction still follows a dragged
time / latitude).

While "Sun cycle" is on, `Renderer::advanceSunCycle` (main, in `kickBeginFrameJob`, before the begin-frame job reads the
sky) advances "Time of day (h)" by the SIM delta x "Sun cycle speed (x real time)" (1 = real time, 60 = a day in 24 minutes;
the pause holds the sun), wraps it at 24 h and WRITES the "Sun Direction" tweak every frame (`SkyParams::cycleSunDirection`,
in Settings so the game reads the same sun through `SkyParams::sunHeight`: the declination from "Day of year", the hour
angle 15 degrees per hour from noon, "Latitude (deg)"; east +X, up +Y, north -Z) - a hand edit of the direction is
overwritten while it runs, a dragged time / latitude shows at once even at speed 0.

**Sky Radiance** follows the day: `skyRadianceNow` scales the UBO's `sky_radiance` by a smooth step over the sun's height (x
"Night sky radiance" with the sun down, x 1 from ~15 degrees up); the "Sky Radiance" tweak keeps its value. The cycle tweaks
are Runtime, and they are `sky_radiance`'s sources: that entry stays a LIVE uniform (never baked under the "Sky" lock).

## Beam lights (`BeamLight`, Light.ixx)

A straight line of light of any length: a lamp tube, or a column kilometres tall (the co-op Base's beacon). The record is
the former tube light's (`radius < 0`, `width` = the core radius, `direction` x the full length, `pos` = the CENTRE).

### Which call to use

| Call | Light on surfaces | Glow in the air |
|---|---|---|
| `addLightInfo(light)` | yes (a light record in the grid) | a column, only with the fog on |
| `addLightInfo(light, false)` | yes | no column |
| `Renderer::addBeamColumn` | no light record | a column slot; costs EVERY pixel of the screen |
| `Renderer::addBeamCard` | no light record | a beam card, also with the fog off; costs the card's pixels |

### Light on surfaces, and its shadow

* **Surfaces** (`doBeamLight`, local_lights.inc.glsl): the closest point on the line drives the falloff over the light's
  range; the specular is the representative point.
* **The shadow is ONE ray at a FIXED point** (`beamLightVisibility`): the closest point on the line, moved along the axis by
  the distance to the line (the ray leaves at 45 degrees, over what stands at the beam's foot), clamped to the line. A point
  BELOW the beam's start measures from the start (`max(along, 0)`), so ground lower than a beacon still aims well up the
  beam and not into the building under it. No jitter, so no noise: a jittered point over a line this long never converges
  under TAA.

### The light grid

It bins a beam over at most 2048 m of its height from its lower end (`MAX_GRIDS_PER_AXIS`): surfaces above that get no light
from it. **A tall beam with a wide range does not belong in the grid:** the grid holds every 64 m grid in the light's bound
(the range on all sides), 1.7 MB each at 2 m cells (26 KB at 8 m), so the count grows with range^3 (a 300 m range = ~1000
grids). `Renderer::addBeamColumn` adds the glow in the air ALONE (a column slot, no light record), and
`addLightInfo(light, false)` a beam with no column: the co-op beacon is a tall column plus a short surface beam at its foot.
The fog froxels, GI and particles see a beam as a point at its centre.

### The glow in the air (`beamGlow`)

**It is closed form** (`beamGlow`, Sky/beam_glow.inc.glsl - the fog apply's `beamColumns` and the beam cards below both call
it): along the view ray the squared distance to the line is a quadratic, and two profiles integrate exactly over it - a tight
core `r^3 / (d^2 + r^2)^2` and a weak halo `r / (d^2 + r^2)` (`BEAM_HALO`) that ends at the light's range.

* **The halo's ends are ROUND:** its fade takes the distance to the beam as a capsule (from the point where the ray passes
  the beam to the SEGMENT), and its ray part reaches the range past each end plane; cut on the end planes it showed a flat
  bottom and top. Past an end the profile's own distance is the capsule's too (`qh`: + the distance past the end, squared) -
  with the line's distance alone the halo drew a thin dim beam going on past the tip.
* The core is cut to the beam's length, both to the scene depth; a cloud in front dims it by the cloud's transmittance; the
  fog and the far trees do not dim it. No march, no shadow ray. **Only with the fog on** (the cloud apply draws none).
* **THE TIP FADE** (`BeamLight`'s `tipFade`, m; it rides in the record's `rotation`, which a beam does not use;
  `u_present_beamFade[i].x`): the glow (core and halo) x a smoothstep over that length toward the end the direction points
  at, by where the view ray passes the beam - a short beam ends soft. 0 = a hard end (the default). The light on surfaces
  does not fade.

### Beam columns

**The frame's first `RendererState::MAX_BEAM_COLUMNS` (32, `BEAM_COLUMNS` in the shader: change both) beams** get a column:
`addLightInfo` claims a slot (lock-free, reset in the begin-frame job), and they ride the UBO's PRESENT values
(`u_present_beamCount` / `beamFoot` / `beamAxis` / `beamColor`) - lights are added after the begin-frame build.

**A column costs EVERY pixel of the screen** (the fog apply walks all the frame's columns per pixel), so the count is small.

### Beam cards (`BeamCardPipeline`)

**`Renderer::addBeamCard` draws the same glow as a BEAM CARD** (`BeamCardPipeline`, Sky/beam_card.*.glsl; no light record, no
column slot): one camera-facing quad per beam around the capsule its glow reaches (the segment + the range on every side;
each end offset in the plane that faces the camera there, so a beam seen end-on is a square around each end), whose fragment
shader runs `beamGlow` for that one beam - cut at the scene depth and dimmed by a cloud in front as the columns are.

* **The cost is the card's pixels.** With the camera within 1.5 x the range of the segment the card is the whole render rect
  (one column's cost).
* Additive (ONE, ONE), alpha masked, no depth test. The scene stage "Beam cards" right after "Fog apply" (VR: per eye
  inline), gated on the frame's count.
* The cards are claimed lock-free like the columns (`m_beamCards`, reset in the begin-frame job, the first
  `BeamCardPipeline::MAX_CARDS` = 256), copied into a mapped per-slot buffer in `present` and drawn with one indirect call (6
  vertices per card, the count in a mapped indirect buffer: the cached secondary never re-records for it).
* **Unlike the columns they draw with the fog off.** The game's light links use them ("Drawn" in Game's
  [BeamLight.md](../Game/BeamLight.md)).
