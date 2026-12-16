# Cloud passes: march, temporal, apply, clouds in the fog

How the clouds get on the screen: the ray march (steps, empty-space skipping, lighting, the air in front of a cloud), its
noise and cost, the temporal accumulation, the upsample / apply, and what the clouds do to the volumetric fog (god rays,
shaft haze).

**Code:** `Assets/Shaders/Sky/cloud_march.cs.glsl`, `cloud_raymarch.inc.glsl`, `cloud_temporal.cs.glsl`,
`cloud_upsample.inc.glsl`, `cloud_apply.fs.glsl`, `vol_apply.fs.glsl`, `vol_scatter.cs.glsl`, `vol_fog.inc.glsl`;
`Code/RendererVK/Private/Pipeline/CloudPipeline.cpp`, `Code/RendererVK/Private/Pipeline/VolumetricFogPipeline.cpp`. Tweaks: "Sky/Clouds/Quality",
"Sky/Clouds/Lighting", "Fog/Sun scatter", "Fog/Shaft haze".

**See also:** [Clouds.md](Clouds.md) (the density model, the defines, **the register rules**, the debug mode; read it
first), [CloudShadows.md](CloudShadows.md) (the shadow map), [CloudVortex.md](CloudVortex.md) (the eye light in the march),
[Atmosphere.md](Atmosphere.md) (the air).

**Three passes per eye:** the march (compute, half res, EVERY pixel EVERY frame — a fly-through has parallax at every
depth, so a 1-in-16 update would smear), the temporal accumulation, and the apply.

## The march

`cloud_march.cs.glsl`; the loop is `cloudRaymarch` in `cloud_raymarch.inc.glsl`, shared with the sky clouds. It goes up to
the FARTHEST scene surface of the pixel's 2x2 block.

Output: in-scatter + transmittance, and log2 distances (first hit, transmittance-weighted, march limit).

### Step schedule

Steps are `max(near step, g * t)`, and **g is SOLVED PER RAY** so the ray takes **"Steps per ray"** (130: with the step
filter below the noise is read at the step's own scale, so 130 looks as 180 did - mean image difference 0.1 % - for 13 to
17 % less march time; capped at 75 % of "Max steps") over its shell span `[tStart, tEnd]` (a fixed-point solve of
`N(g) = max(0, n/g - tStart)/n + ln(tEnd / max(tStart, n/g))/g`): short steps near the camera, faster growth far away. A
fixed growth made the quality follow the layer's top / bottom RATIO.

* **The near step scales with the span:** `clamp(span / target, "Min step (m)", "Near step (m)")`, so a short span (up
  through a thin layer) still takes `target` steps.
* **THE NEAR RAMP ("Near step growth", 0.1):** a ray that starts INSIDE the shell takes steps of that share of the
  distance, from "Min step" up to the near step - with the full near step (90 m) at the camera a wisp a few metres wide got
  one jittered sample or none: speckles on every near cloud edge. A ray that enters the shell far out is past the ramp.
* **With the upper layer on, the solve span is the MAIN band's** (`sStart` / `sEnd`): over the union shell the target was
  spread over the gap and the upper band. The upper layer takes its steps on top at the same growth; a ray that misses the
  main band solves over the shell.
* The uniform floor (distance left / steps left) is only a safety net: as the rule it made a long ray's EVERY step long (a
  grainy band at the camera's altitude).

### Empty-space skipping

In clear air it takes 3x steps (`CLOUD_COARSE_MULT`) that test only the cheap shape (weather + base); the detail only
erodes that shape, so a zero there is a zero of the full density. A hit backs up and marches finely; `CLOUD_COARSE_AFTER`
(4) empty fine steps return it to coarse.

Tried a skip structure that trims the ray's segments to the stretches that can hold cloud before the march (a 3D distance
grid of the cheap shape with mips, a polar top grid, 2D coverage distance fields, a test inside the loop): dropped, no time
gain in any view - the coarse steps are as long as the clear distances such a structure finds, and a nearly clear sky costs
0.135 ms in all.

### Detail distance

**Past "Detail distance (km)"** the detail fetches are skipped (the weight fades over the last 20 %; `cloudDensity` takes a
detail WEIGHT) and the view samples erode by the detail's MEAN instead (`CLOUD_DETAIL_MEAN_ERODE` 0.5; a weight up to
`CLOUD_DETAIL_FETCH_MIN` = the mean alone, as `d * x - y` from `u_clouds_meanErosion`, multiplied out on the CPU). Without
it the far clouds were uneroded and thinned as the camera came near.

Weight 0 = no erosion: the cheap test (it must bound the full shape) and the sun march (its first step gets the weight only
above the fetch threshold). The general remap there, or the mean on the sun march, cost the march 64 -> 72 registers.

### The end of the march

**The march ends at transmittance 0.02** (`CLOUD_T_END`), and below 0.3 (`CLOUD_T_THICK`) its fine steps double. **The
final transmittance is remapped `(T - 0.02) / 0.98`**, so the early-out level is fully opaque: the composite passes scene x
T, and a leftover 2 % let the SUN DISC shine through any cloud.

### Checkerboard

`CLOUD_CHECKERBOARD`, "Quality/Checkerboard", on: the march dispatch covers half the columns, each thread on this frame's
parity (`marchPixel`) - full warps, half the rays. The parity flips every frame and so does the frame slot, so a slot's
march image only ever holds ONE parity; the temporal pass reads only this frame's. A marched pixel clamps to its 4
diagonals; the others take the mean of their 4 side neighbours as the current value, last frame's march at the same pixel
as history, and their own march limit from the scene depth (temporal binding 7).

### Known issue, open: the darker band on far clouds

With a small step budget a darker band remains on the LIT side of far clouds at the camera's altitude - lighting only
("Density only" is clean), gone with the sun march off, a shorter "Max distance (km)", or more steps. An in-cloud step cap
of one mean free path did NOT remove it.

## Lighting per dense sample

A sun march, three Wrenninge multiple-scattering terms in closed form, a powder term ("Lighting/Powder": above 0 it bakes
`CLOUD_POWDER` - the Renderer reloads the shaders; it darkens the thin edges, `1 - exp(-6 density)`), and an ambient. (Two
more lights: the vortex's eye light in [CloudVortex.md](CloudVortex.md), the lightning flashes in [Clouds.md](Clouds.md).)

**What makes the clouds read as SOLID is the lighting, not the density:** a denser cloud only gets opaque sooner, while a
sun march that cannot see the lumps next to a sample and a sky ambient that lights every crevice like an open top shade it
as a soft blob. Hence the sun march's short first step and the sky ambient occlusion below.

### Sun phase and multiple scattering

* Octave 0 uses the HG + Draine phase (Jendersie & d'Eon 2023: a fit to Mie scattering on water droplets; the CPU turns
  "Droplet size (um)" into `u_clouds_hgG` / `draineG` / `draineAlpha` / `draineWeight`). **The HG part's g is capped by
  "Forward peak limit"**: uncapped it is the droplets' diffraction peak (g ≈ 0.995 at 20 um, a lobe the size of the sun
  disc), which clipped to white behind thin cloud.
* The multiple-scattering octaves are ISOTROPIC (a flattened droplet phase kept half the energy forward, and the side away
  from the sun went far too dark), summed over ALL octaves in CLOSED FORM: the first exactly, `a e^(-τa)`, plus the
  geometric tail `a²/(1-a) · e^(-τ a^(1+1/(1-a)))` through one effective extinction (constants per ray; per sample 2 exp, no
  loop), x "Multi-scatter strength" (non-physical above 1). With the sun BEHIND the viewer the lit side is seen near 180°,
  where the droplet phase is ~0, so its brightness is this term alone - two octaves left thick sunlit clouds gray.
* The sun at the cloud uses the atmosphere transmittance along the LOCAL up of the entry point (the sunset on distant
  clouds).

### Ambient: the sky, the ground bounce, the night ground light

The sky map's clear-sky value weighted by hf = the height within the sample's OWN LAYER (`cloudLayerHeightFraction`: main
or upper band, not the union shell; the sun's bottom / top blend uses it too), plus the ground bounce falling off
EXPONENTIALLY from below: albedo `u_clouds_groundBounceAlbedo` = the sky's "Ground Albedo" COLOUR (its hue, not its
intensity) x the cloud "Ground albedo", `exp(-h / depth)` with h = metres above the MAIN layer's base and depth = "Ground
light depth (m)" - it lights the undersides only.

**At NIGHT** the sun term is 0 and the clear sky's ambient near 0, so the ground's light gets `u_clouds_groundNightLight`
added: the night's Sky Radiance x "Lighting/Night ground light" x (1 - the day step of the sun cycle), 0 by day and with
the sun cycle off.

### Sky ambient occlusion

"Lighting/Ambient occlusion" k, "Ambient occlusion height (m)" h; `u_clouds_aoRate` = k x extinction x h x log2(e),
`u_clouds_aoHeight`: ONE cheap density sample (detail 0: weather + base, at the mip of h) straight above the sample dims
its sky ambient by exp(-k x extinction x density x h), so the ambient follows the cloud over the sample, not only its
height in the layer. k = 0 skips the sample. The ground bounce is not occluded.

### The sun march and the self-shadow from the map

**The sun march** (`cloudLightOpticalDepth`, "Light steps") runs only where the shadow map does not cover the sample, or
with "Shadows/Self-shadow from map" off (on by default).

* **At a LOW SUN the self-shadow hands over to the march** ("Shadows/Self-shadow map min sun (deg)", 20;
  `u_clouds_selfShadowMapWeight` = smoothstep(half of it, it, sun elevation), live; x the map's coverage weight; 0 = the map
  is not read): along a low sun a map texel's line runs kilometres through the layer, its one mean extinction smeared the
  shadow, and a moving sun swept it fast across the clouds. The march costs more there.
* Its reach is PER SAMPLE: the way out of the sample's OWN layer toward the sun, `(layer top - altitude) / L.y`, capped by
  "Light distance (m)".
* **Its steps grow GEOMETRICALLY** from "Quality/Light first step (m)" (`u_clouds_lightFirstStep`, at most reach / steps) to
  the reach: at 25 m and 4 steps over 2 km the ends are 25, 108, 464, 2000 m, so the first step (the only one with the
  detail) sees the lumps right next to the sample and a small bump shadows its neighbour. 0 = the quadratic spacing (reach
  x (i / n)^2: a first step of 125 m there, which only saw the cloud's broad shape - soft, foggy shading).
* It reads each step's base noise at the mip of ITS OWN LENGTH (at least the view sample's) and stops past
  `u_clouds_sunOdCut` = 7 / min(tail extinction, ms) (every multiple-scattering octave under 0.1 %).

## The aerial perspective in front of the cloud (`cloudAerialScatter`)

An 8-step single-scatter segment from the camera altitude, x "Lighting/Aerial perspective strength"
(`u_clouds_aerialStrength`, min 0.01: scales the ADDED air light only; the dimming has its own tweak below). The air thins
with height, so a cloud gets less of it than terrain at the same distance.

### Its three lights

As the terrain's aerial LUT: the sun, the SKY LIGHT ("Sky Radiance" from the local up, not cloud-shadowed - most of the
blue; without it the air in the clouds' shadow added nothing), and the MULTIPLE-SCATTERING light (`atmosMultiScatter`: the
haze's white - see [Atmosphere.md](Atmosphere.md)). The sun's haze part has both lobes (the glow round the sun in front of
a cloud), and the ozone is on the two lights' way in only, one length per ray after the loop.

**The multiple-scattering light has no sum and no step work:** it is the sky light's two sums (the scattering along the
ray, behind the view transmittance x the transmittance toward the zenith) x `atmosMultiScatter` / the upward transmittance,
both at the segment's middle. **This loop sets cloud_sky's register count (64):** the sums are per light and per species and
coloured AFTER the loop; a sum for the multiple-scattering light, its term in the step, or the colours in the step were 72.

### Aerial dimming and aerial fade

* **"Aerial dimming"** scales the air's optical depth on the cloud's own light (per colour: warmer and darker far out; 1 =
  physical).
* **"Aerial fade"** takes the air's MEAN optical depth off the cloud's opacity (in-scatter and alpha together): far clouds
  fade into the sky behind them.
  * **In the VIEW** (`cloud_march.cs.glsl`, sky AND scene pixels) the faded opacity stays in alpha and becomes the CLEAR
    sky's colour (the mirror cache layer, no disc; read at the horizon or above, so a cloud below it fades into the horizon
    haze): the composite passes scene x transmittance, and a raised transmittance let the sun disc or the skyline through
    any cloud at any density.
  * Only the sky-map bake (`cloud_sky.cs.glsl`, composited over the clear sky) raises the transmittance.
  * `cloudRaymarch` does it itself, and the flag rides in the SIGN of `jitter` (`cloudOpaqueFadeJitter`; the march takes
    `abs(jitter)`): a second value returned past the aerial scatter, or a bool held through the march, cost cloud_march 64
    -> 72 registers.

### The air in the clouds' shadow (`cloudAirSunVis`)

**Each step is in the clouds' shadow** (`cloudAirSunVis`, `cloud_raymarch.inc.glsl`): the shadow map inside it, and PAST it
the WEATHER MAP - the coverage of the column where the sun ray from the air point crosses the main layer's middle,
`1 - smoothstep(0.35, 0.75, coverage)`.

The steps sit at the ray's per-pixel / per-frame jitter: fixed points stamped the openings' lit air columns onto the clouds
as blobs; jittered, the temporal pass averages them into soft shafts. One visibility for the whole segment left the air
toward far cloud bases half-lit under a dense deck (a blue sheen). A ramp to the view ray's transmittance near the sun was
tried and replaced: it cut the halo's centre only. With cloud shadows off the air stays unshadowed.

### Its distance is NOT the weighted cloud distance

The loop also sums `absorbed * exp(-kAir * t)` (kAir = the ray's mean air extinction), and the haze is taken where the air
transmittance equals that in-scatter-weighted mean. A flat ray at the camera's altitude holds the fog around the camera AND
clouds tens of km out; at the weighted distance the near cloud's light was dimmed by the far cloud's air - a dark band at
the camera's altitude.

## The noise (grain of the step jitter)

The step jitter's grain; worst inside the clouds and level through the layer, where thin cloud lies at many distances and
the history test below fails per pixel. Four parts, each a "Quality" tweak; together + 3 to 4 % of the march (0.373 /
0.359 ms from the ground, 0.537 / 0.521 inside the layer):

* the near ramp (above);
* **"Step filter (mips)"** (-2; -8 = off): the base and detail noise are read at the mip of the FINE step's own length +
  this, where that is coarser than the pixel's footprint (`u_clouds_stepLodBias`). A long ray's far steps are hundreds of
  metres: at the pixel's mip each jittered sample was a random draw of the noise. The coarse test reads the same mip as the
  fine samples.
* **"Lattice jitter"** (`cloudJitter`): a lattice over the pixels that is STRATIFIED OVER THE TEMPORAL PASS'S
  NEIGHBOURHOOD, + the golden ratio per frame. Checkerboard: in the marched parity's diagonal axes u = (x + y) / 2, v = (x
  - y) / 2 the offset is (u + 2 v) / 5 - a pixel and its 4 diagonals are the 5 fifths of the step, a fill pixel's 4 sides
  are 4 of them. Else (x + 3 y) / 9: a pixel's 3 x 3 are the 9 ninths. Off = a per-pixel hash (white noise: a mean of 5
  only halves it). Tried: the R2 lattice (0.7549 x + 0.5698 y) - nearly constant along (3, -4): diagonal stripes on every
  thin edge.
* **"Spatial filter"** (0.5; the temporal pass): each marched pixel blends toward the mean of itself and its matching
  neighbours (the ones of its clamp range) before the history blend, and a pixel whose history is REJECTED takes the mean
  whole - with its raw value it was one jittered sample between settled ones. With the lattice the mean is a 5-sample
  stratified integral of the step, the same set of offsets for every pixel: no pattern is left.

The sky-map clouds keep the plain schedule and the hash (`CLOUD_RAYMARCH_PLAIN_STEPS`, `cloudJitterHash`): they have no
spatial mean, and the new code cost that pass 64 -> 72 registers.

## The march's time

1440p, coverage 0.2, sun at 13 h, 5 s means: 0.30 ms from the ground, 0.47 level inside the layer. About 70 % is the
density samples, 30 % the lighting (the self-shadow from the map; the sun march under a 20 degree sun adds ~0.15 ms). All
detail fetches together are 9 - 14 % ("Detail distance" 0.5 km against 12).

* Tried: no detail fetch in dense cores or behind a nearly opaque ray - no gain (a ray is opaque a few samples into a core,
  so few samples lie there).
* Tried: a COLUMN MAP - a 2D map around the camera in the clouds' frame with each column's coverage (macro and far coverage
  in it), type, top and lift for both layers, rebuilt a band per frame; one fetch in the view march for the weather, macro
  and lift lookups and their arithmetic. Slower at 2048² (53 m texels: + 7 to 17 % march time, + 0.026 ms to build) and no
  faster at 512² with only the map's path compiled in: those lookups are cheap already (the weather's coarse mips are tiny
  and stay in the texture cache), and a fetch from a larger map costs more.

## Temporal accumulation (`cloud_temporal.cs.glsl`)

It reprojects the weighted cloud distance minus this frame's wind displacement, rejects a history whose cloud distance lies
OUTSIDE the neighbourhood's range of this frame's distances (padded 0.2 in log2), clamps its colour to the neighbourhood
("Quality/Temporal blend"). **Not a per-pixel distance test:** a ray flat through the layer passes clouds at very different
distances, so its one weighted distance jumps with the step jitter every frame - a per-pixel test rejects the history
exactly where the raw march is noisiest.

The history is the OTHER frame slot's accumulation; all images are cleared to "no cloud" at creation, so there is no
history-valid flag.

### Silhouette rules

Each fixed a cloud- or sky-coloured outline around objects against clouds:

* **The history's march LIMIT must match this frame's** (`LIMIT_MATCH`, 0.15 in log2): the bilinear history fetch at a
  silhouette pulls the sky neighbour's cloud over the near surface, and the feedback builds it up.
* The checkerboard fill takes its front only from neighbours that hold cloud (an empty march stores its limit as the
  front).
* The fill weights its neighbours by how well their march limit matches its own (`1 / (1 + 16·Δ)`, as the upsample), and
  the clamp range takes only neighbours within `LIMIT_MATCH` of the pixel's limit - else a "no cloud" texel over a near
  surface leaks into the sky texels beside it.
* **An ISOLATED fill pixel** (no side neighbour within `LIMIT_MATCH`: a thin leaf against the clouds, or a gap in one)
  takes the history whole (last frame marched this pixel), no clamp and no range test (the limit test stays), and its front
  is the neighbours' own cloud front, NOT clamped to its limit: a cloud behind the leaf stays behind it. Clamping it
  flickered the sky's cloud onto the leaf every other frame.

## The apply (upsample and composite)

The depth-aware 4-tap upsample is `cloud_upsample.inc.glsl` (a texel whose first cloud lies behind this pixel's surface
counts as "no cloud"), used by TWO passes:

* **Fog ON: the fog apply composites the clouds** (`vol_apply.fs.glsl`, bindings 6/7). Fog laid over finished clouds fogged
  them as if they stood at the scene depth. With the cloud (S, T) at its weighted distance tc and the fog F to the scene, C
  to tc: `out = T·F.rgb + C.a·S + (1−T)·C.rgb + scene·(T·F.a)` — exact for a cloud at one distance and linear in the scene,
  so the blend state is unchanged. `fogTo` (froxel volume + far field) runs twice on cloudy pixels - ONCE when the cloud
  and the scene both lie past the froxel volume and "Fog/Far Field/Max distance (km)" (`u_fog_farFieldMaxDistance`; the far
  field adds no fog past it): both then see the same fog.
* **Fog OFF: the "Cloud apply" scene stage** (`cloud_apply.fs.glsl`, before the fog apply slot, gated on
  `cloudsEnabled() && !fog`). `colorWriteAlpha = false`.

**Known limitation:** particles and transparents draw before the apply, so one inside a cloud gets the cloud of the opaque
pixel behind it — the fog apply has the same limitation. The force fields are the exception: they draw AFTER the applies
(the last scene stages, see Force), so a cloud never covers a bubble.

## Clouds in the fog (god rays, shaft haze)

### The fog's sun term

**It is cloud-shadowed everywhere**: the froxels per froxel (`vol_scatter.cs.glsl`), the FAR FIELD per sub-segment
(`volFarField`: 2 jittered shadow-map taps each, weighted by the sub-segment's share of the in-scatter; the apply binds the
cloud shadow map at 8).

**"Fog/Sun scatter"** (`u_fog_sunScatter`): a non-physical gain on the SUN in-scatter only (froxels, far field, reflection
fog) - sunlit fog and the shafts brighten, shadowed fog and the extinction do not: strong god rays without fogging up the
world.

### The fog's sky ambient

**The fog's sky-SH ambient is cloud-shadowed too**: the sky SH is ONE probe for every point, and holds the sunlit ground
below the horizon (`skyGroundSun`, plus the "Sky/Sun/Ground Horizon" share above it), never cloud-shadowed.
`giSkySunIrradiance` (gi_probe.inc.glsl) is that part in closed form; `giEvalSkySHCloud` subtracts its shadowed share: the
froxels' GI-off ambient, `giIrradiance`'s out-of-field fallback (its `cloudSunTransmittanceSoft`, so surfaces too), and the
far field (weighted by `sunW`, no extra taps). The sun cone in the sky (aureole) is not part of it.

### Shaft haze

**"Fog/Shaft haze"** ("Density (1/m)", min 1e-5: always on; "Height (m)"; `u_fog_hazeDensity` / `hazeInvHeight`): the fog is
a HEIGHT fog, nearly gone a few tens of metres up, so shafts from the clouds showed only after cranking the base density.
The haze is a separate thin medium reaching up to the clouds (its own scale height from the fog's height base) that adds
SUNLIT in-scatter only (x "Sun scatter"): no extinction, no ambient - non-physical on purpose.

* Froxels: per froxel (`heightFogMean`), its visibility the fog's where the fog computed one, else the clouds' alone.
* Far field (`volFarHazeStep`): per sub-segment, with the same cloud-visibility taps, behind the fog in front of it and
  bounded by its OWN extinction (a level ray to the horizon stays finite; it does not dim the scene).
