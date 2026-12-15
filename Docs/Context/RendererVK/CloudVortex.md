# The cloud vortex (hurricane, tornado, eye light)

The hurricane-like cloud pattern around a world-fixed eye: the eye, the spiral arms, the eyewall, the tornado column, the
wobble, the spin, the noise twist and the light in the eye. The co-op game uses it as the hole in the clouds over the Base.

**Code:** `cloudVortexCoverage` / `cloudVortexWall` / `cloudVortexTwist` in `Assets/Shaders/Sky/clouds.inc.glsl`; the eye
light in `cloud_raymarch.inc.glsl`; `RendererState::buildUboClouds`. Tweaks: "Sky/Clouds/Vortex" (+ "/Tornado"), default
off.

**See also:** [Clouds.md](Clouds.md) (the cloud model it works on; read it first), [CloudPasses.md](CloudPasses.md) (the
march), [CloudShadows.md](CloudShadows.md) (the shadow map), [CoopLight.md](../Game/CoopLight.md) (the beacon).

## Where it acts

A hurricane-like pattern around a WORLD-FIXED eye ("Centre X / Z (km)"; `u_clouds_vortexCentre` = the centre relative to
the camera, so the wind does not carry it away). It is in `cloudColumnCoverage`, before the far coverage, so the shadow
map, the sky clouds and the air's cloud shadow all see it.

* **The MAIN layer only:** the upper layer keeps its own clouds and is only CLEARED over the eye ("Upper clear radius (x
  eye)" x "Eye radius", soft over its outer half; `cloudVortexUpperClear`, the `upper` argument of `cloudColumnCoverage`) -
  the spiral in a stratiform deck read wrong.
* **The co-op game drives it as the beacon's cloud hole** (the centre on the Base, the strength and the spin from the
  Base's power; the beacon in [`Docs/Context/Game/CoopLight.md`](../Game/CoopLight.md)).
* `u_clouds_vortexEnabled` is a lockable UBO value: locked and off (the default), the branches compile out.

## The weight (strength and falloff)

`cloudVortexWeight`: "Strength" (0 = the normal clouds, 1 = the full vortex; a Runtime row, so it stays live under the
lock) x a smoothstep from 1 at the eye to 0 at "Falloff (km)" (`u_clouds_vortexOuterRadius`, the vortex's ONE size; at
least the eye + 4 eyewall widths; the falloff alone = `cloudVortexFalloff`). A separate full-strength radius before the
falloff did the same job twice and was dropped.

It blends the pattern, the noise shear and the eyewall; the upper clearing takes the strength alone. So the whole vortex
fades in and out smoothly, in time and toward its edge.

## The pattern: eye, arms, eyewall

Out from the centre, ONE shape:

* the clear EYE (its edge a quarter "Eyewall width" wide);
* soft log-spiral ARMS from the eye's edge outward: phase = arms x angle + "Spiral tightness" x ln(r / outer radius) -
  `u_clouds_vortexPhase`; an arm is where cos(phase) passes cos(pi x "Band width") (a wide ramp of +-0.6 around it), at
  the NORMAL coverage, and between the arms the normal coverage x "Gap coverage";
* over "Eyewall width" toward the eye the arms widen and CLOSE into the EYEWALL (`cloudVortexMerge`; in the main layer it
  also pulls the type to cumulonimbus and the column top to the layer top).

A separate eyewall ring with a clear moat was tried and dropped: it read as a lone circle cut off from the arms.

### The spiral detail (band breakup, fine bands)

Inside the vortex the main layer reads its WEATHER map in the twisted frame too (the noise shear below), so the coverage
variation, the types and the towers streak along the spiral.

* **"Band breakup"**: the band edge moves by (weather type channel - 0.5) x this, so an arm thins and swells along its
  length.
* **"Fine bands"** (0..1; "Fine arms", "Fine winding"): a second spiral of more, thinner bands, carved into the arms and
  the gaps (not the eyewall): its tightness = tightness x fine arms / arms x winding (1 = parallel to the arms, else they
  cross), its phase = fine arms x the spin angle (the same rigid turn), its edge also moved by the breakup value.

### Eye shape and size

* **"Eye shape"** (`cloudVortexEyeAt`): the eye radius over the main layer's height (hf within the moved band) = "Eye
  radius" x max(1 + shape x (2 hf - 1), 0): -1 = a cone (2x at the base, closed at the top), 0 = a cylinder, 1 = an
  inverted cone (closed at the base, 2x at the top). The eye cut, the merge and the eyewall all take this radius; the noise
  shear's floor and the air's cloud shadow (`cloudAirSunVis`) take the plain one.
* **"Eye size scale"** (a Runtime row, so `u_clouds_vortexEyeRadius` and `u_clouds_vortexUpperClearRadius` are LIVE): x the
  eye radius as the shader cuts it (10 m at least; `cloudVortexEyeScaled`), so the hole can grow without a re-bake. The
  outer radius ("Falloff") and the eyewall width keep the unscaled eye.

## Band offsets (bottom / top)

**"Bottom offset (m)" / "Top offset (m)"** (`cloudVortexBandOffset`): the main layer's bottom and top move up (+) or down
(-) by these x the weight - both the same = the layer moves, bottom up + top down = a thinner vortex. The column and the
noise it thresholds squash / stretch with the band (`alt` is mapped to the same height fraction of the unmoved layer), kept
`CLOUD_VORTEX_MIN_THICKNESS` (100 m) thick at least.

The marches cover the moved band: `u_clouds_mainReachBottom` / `u_clouds_mainTop` and the shell are the layer widened by
the offsets (the density keeps `u_clouds_mainBottom` / `mainInvHeight`), so a downward bottom or an upward top costs march
steps everywhere while the vortex is on. The layer-height lighting (`cloudLayerHeightFraction`) does not follow the
offsets.

## The tornado

"Vortex/Tornado", `cloudVortexTornadoLift`: the bottom rises further, as a share of the layer, by a radial profile:

* 0 at the eye's edge, a smoothstep DROP up to the peak ("Lift" x strength) over "Drop width";
* then the LIFT ramp - 1 at the MIDDLE eye radius + "Drop width", a smoothstep to 0 over "Lift width" further out, raised
  to the "Lift curve" power (> 1 = low far out, steep near the wall).

So the deck climbs smoothly from the outside in and the wall hangs down to the layer bottom as a flared column; at "Lift" 1
the peak is the 100 m minimum at the layer top.

* **The drop follows the eye shape**: it starts at the eye radius of the sample's height within the band WITHOUT the
  tornado (the tornado's own lift cannot set that height; where the drop is, that lift is near 0). The lift ramp does not
  lean.
* It takes the strength, not the weight (the lift width may reach past the falloff). Only raises, so it costs no march
  reach.
* **"Drop curve"**: the drop's smoothstep raised to this power (> 1 = a slim column that flares late, < 1 = a wide skirt).

### The wobble

"Tornado/Wobble (km)", "Wobble waves"; `cloudVortexWobble`: the eye moves sideways over the height - a helix of "Wobble
waves" turns over the main layer, turned by the spin angle (`u_clouds_vortexSpinAngle`), at the UNMOVED layer height (the
band cannot set its own).

The eye cut, the merge, the eyewall and the tornado drop measure from the wobbled eye (rEye); the arms, the weight and the
lift ramp from the centre. So the eye and the wall column snake while the arms stay put. `cloudAirSunVis` and the upper
clearing take the centre.

## Spin

**The bands SPIN as ONE RIGID pattern** ("Spin (deg/min)", sim clock; the CPU accumulates the angle,
`m_cloudVortexAngle`, and sends arms x it). An angle that depends on r AND grows with time winds the bands up.

* "Reverse spin" mirrors the frame (`u_clouds_vortexHand`): the spin and the spiral's hand together, so the arms always
  trail.
* **Keep the spin slow:** the temporal pass reprojects by the wind only, and a shadow snapshot is up to 2 x its tile count
  in frames old (far: 128; the lookup follows only the wind and the sun), so a fast band motion ghosts in the clouds and
  lags in the shadows.

## The noise twist

**The noise is sheared along the spiral, STATICALLY** ("Noise twist"): the base and detail lookups turn about the eye by
`u_clouds_vortexTwist` x ln(r / outer radius) x the radial falloff (= the spiral's own winding at twist 1; 0 at the outer
radius, floored at the eye radius). It moves the lookup by the rotation of the camera-relative offset, so the noise wrap
stays continuous. The noise does not turn with the bands and still drifts with the wind: the bands sweep through it.

**The twist does NOT take the strength:** a twist x strength turned the lookup by up to several radians while "Strength"
moved, and every cloud swept round the eye. "Strength" CROSS-FADES the plain and the twisted lookups instead
(`cloudMainDensity`: the weather, the lift field and the shape each read twice and mixed), only while 0 < strength < 1
inside the falloff radius - a transition costs about a second main-layer shape there. The band offsets and the tornado lift
still scale with the strength, so the clouds move UP / DOWN while it changes.

## The eye light

"Vortex/Eye light" colour x intensity, "Eye light reach (km)", "Eye light falloff curve", "Eye light forward scatter";
Runtime rows, live: `u_clouds_vortexLight`, `u_clouds_vortexLightInvReach`, `u_clouds_vortexLightCurve`,
`u_clouds_vortexLightForward`; "Eye light shadow steps" is baked: a vertical LINE LIGHT on the eye's axis that lights the
clouds around the eye. In `cloudRaymarch` it is a fifth per-ray colour (`sumEyeLight`, applied after the loop).

Per dense sample, with d = the horizontal distance from the eye's axis (metres):

* **the reach** exp(-(d / reach)^curve): curve 1 = exponential, > 1 = it holds near the axis and falls steeply, < 1 = a
  sharp peak with a long tail; always 1/e at the reach. **Absolute distance:** the eye radius and the eye shape do not move
  the light (measured from the eye's edge, a bigger eye took the light further out). Under 1/256 the sample skips the rest.
* **the sun's scattering model toward the axis:** the droplet phase (`cloudPhase`, its g x "Eye light forward scatter": 0 =
  isotropic, 1 = the clouds' own silver lining) x exp(-od), plus the closed-form multi-scatter octaves of od. od is a
  SHADOW MARCH from the sample HORIZONTALLY to the axis (`cloudEyeOpticalDepth`: "Eye light shadow steps" quadratic steps
  over d, the first one with the detail, the sun march's early out; 0 steps = od 0). So the eyewall's face is bright, the
  clouds behind it are in its shadow, and gaps in the arms let the light through.
* `eyeNorm` scales it so an unshadowed sample with an isotropic phase gets 1: the intensity is the radiance on the axis.

**d and the direction are from the WOBBLED axis, as the density placed it:** `cloudMainDensity` writes
`g_cloudVortexEyeOffset` (XZ), and the march reads it right after its density call, before the sun march's and the shadow
march's density calls overwrite it.

It does not end with height. The sky clouds share the march, so the reflections and the GI sky see it too (and pay for the
shadow march). Intensity 0 (the default) skips the term per sample.
