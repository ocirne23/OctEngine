# Atmosphere and aerial perspective

The sky's light model (air, haze, humidity, ozone, the glow round the sun, multiple scattering, the march through it) and the
aerial perspective: the blue haze on distant terrain and objects.

**Code:** `Assets/Shaders/Sky/atmosphere.inc.glsl`, `sky.fs.glsl`, `aerial_lut.cs.glsl`, `vol_apply.fs.glsl`;
`SkyAtmosphere`, `SkyRay`, `RendererState::buildUboSky` in `Code/RendererVK/Private/RendererUbo.cpp` (the CPU mirror);
`Code/RendererVK/Private/Pipeline/VolumetricFogPipeline.cpp`; `SkyParams` (`Code/Settings/Public/Render.ixx`). Tweaks: "Sky/Atmosphere",
"Fog/Aerial perspective".

**See also:** [Lighting.md](Lighting.md) (the sun cycle, "Sky/Sun"), [Clouds.md](Clouds.md) (the visible sky from the
camera's altitude), [CloudPasses.md](CloudPasses.md) (the air in front of a cloud), [GIVolume.md](GIVolume.md) (the sky map),
[ShaderCost.md](ShaderCost.md) (the marches' register rules).

## The atmosphere model (`atmosphere.inc.glsl`, "Sky/Atmosphere" tweaks)

ONE model for the visible sky (`sky.fs.glsl`), the sky map (GI, reflections, the clouds' ambient), the aerial perspective LUT
and the air in front of the clouds: AIR (Rayleigh) and HAZE (Mie: a layer of "Haze height" scale height + a background
share), both exponential in height, so every optical depth is closed form (Chapman: `atmosLightOpticalDepth`,
`atmosRayOD`), plus an OZONE layer high up. Three lights reach a point of it: the sun, the sky-radiance light (from straight
up) and the multiple-scattering light.

* **The CPU mirror** (`SkyAtmosphere`, `SkyRay` in RendererUbo.cpp: the same Chapman form, `atmosTau`, the haze's background
  mix, the ozone layer's path, the ray's cases) serves `u_sunTransmittance` and the multiple-scattering light. **A change of
  the GLSL model goes there too.**
* **The sun's horizon cut** (`sunTransmittance`): a smoothstep over the disc's angular radius. The Chapman depth below the
  horizon is large but finite, so without the step a dim red sun kept lighting the world after sunset.
* **"Scatter Boost"** x all the scattered light (the multiple-scattering light too), not the transmittance; 1 = physical.
* **The sky-radiance light has NO forward lobe in the haze** (`ATMOS_HAZE_DIFFUSE` in every march): it stands for a diffuse
  glow, and with the sun's lobe a thick haze drew a bright spot round the zenith at night.

### The haze's two lobes (the glow round the sun)

**THE HAZE SCATTERS IN TWO LOBES** (`atmosHazePhase`, a constant mode per march): haze is particles of two sizes, and one
Henyey-Greenstein lobe cannot hold both. The WIDE lobe ("Haze forward scatter", `u_sky_mieG`: the fine particles) is the dull
glow over a large part of the sky; the SHARP lobe ("Haze sun glow sharpness", `u_sky_hazeSharpG`, default 0.95: half its peak
~2 degrees from the sun) holds "Haze sun glow share" (`u_sky_hazeSharpShare`, 0.15) of the haze's scattering: a bright glow a
few degrees round the sun, as bright as the haze is thick (x 4.7 at the sun, x 1.4 at 5 degrees at the defaults). Past ~20
degrees the two-lobe phase is the wide lobe x (1 - share).

* `ATMOS_HAZE_SUN` (both lobes): the sky, the mirror layer, the aerial LUT (terrain toward the sun), the air in front of the
  clouds. The phase is per RAY, so it costs a march nothing per step.
* `ATMOS_HAZE_SUN_WIDE` (all of the haze in the wide lobe, the same energy): `skyRadiance` - the low-res GI sky and every
  ambient. The sharp lobe is narrower than a GI texel (5.6 degrees): a sun that moves over the texel centres would make the
  sky light pulse.
* `ATMOS_HAZE_DIFFUSE` (no lobe): the sky-radiance light (above).
* **The sky's "Sun Glow" halo is another thing** (`sky.fs.glsl`): a glare under a degree wide at a fixed strength, in the
  visible sky only.

### The haze's background share

"Haze background share", `u_sky_hazeBackground`, 0 .. 0.5: this share of the ground's haze density does not stay in the low
layer; it thins with the AIR ("Air height"). Haze above the low layer: a whiter sky from altitude, a redder low sun (at 0.05
the haze straight up is x 1.3).

**It has the air's scale height on purpose**: its density and its optical depth are a `mix` with the air's own
(`atmosDensity`, `atmosLightOpticalDepth`), with no exponential and no Chapman evaluation of its own. A real haze top (an
inversion) is still not covered.

### Humidity

**"Humidity"** (0 .. 0.9, `SkyParams::humidityHazeScale`): the haze particles take up water - "Haze scattering" x
`1 / (1 - humidity)^2` (0.5 = x 4, 0.7 = x 11, 0.8 = x 25, 0.9 = x 100). The base coefficient is very clean air (an optical
depth of 0.005 straight up); x 11 is a clear day with a soft band at the horizon, x 25 a hazy one, x 100 a white murk. The
water only scatters: `u_sky_mieExtinction` = 1 + ("Haze extinction" - 1) / the scale.

CPU only (`skyBetaMie`, `skyMieExtinction`), so `u_sunTransmittance` and every shader see the same haze: a humid low sun is
dim and red, far terrain and far clouds go into the haze.

### Ozone

**THE OZONE IS A LAYER, not a share of the air** (`atmosOzonePath`, "Ozone": 1 = Earth-like): uniform, 15 - 35 km up,
absorption only. Near the ground there is none, so a level ray gets it only on the LIGHT's way in; the layer's airmass toward
a sun at the horizon is ~11.6 (the air's is ~38), and the light that reaches the high air after sunset goes through it twice.
A layer has no Chapman form: its optical depth is a LENGTH through it, closed form for any point and direction (the ray's
coordinate along itself against the two half chords).

* **It is NOT in `atmosTau`.** A march adds it to the exponent of each sample's light (the light's way in + the view's way
  back to the origin) and to the transmittance it returns; the view transmittance its steps take from holds the air and the
  haze only, so (source / extinction) stays right.
* The aerial LUT and `cloudAerialScatter` lie far under the layer: the lights' way in only, ONE length per column / per ray,
  outside the step (`atmosOzoneZenith` for the sky-radiance light). Their view transmittance has no ozone.

### The march (`atmosMarch`)

**THE MARCH to the atmosphere's edge** (for ONE light: it returns a radiance):

* `atmosphereScatter` = from the camera altitude, with the ground;
* `atmosphereScatterCheap` = from the ground observer, any direction - the mirror layer;
* `atmosphereScatterRising` = the same for a direction above the horizon, the least work - `skyRadiance` and the sky's ground.

Two rules, both for the haze - a layer ~1 km thick on a ray 80 km (zenith) to 1000 km (horizon) long:

* the step ENDS are quadratic, `tFar x (i / steps)^2`: the first samples lie inside the haze;
* a step's light = (source / extinction) at its sample x **the transmittance the step takes away** (both transmittances
  closed form). A step of any optical thickness then scatters the right amount.

12 steps (the sky, the mirror layer) are within 1 % of the integral in every direction, 4 (the GI layer) within ~3 % (~10 %
near the sun), a thick haze included. **Tried and dropped: the midpoint rule over equal steps** - 20 % too dark at the
horizon with 12 steps and 60 % with 4, and worse the thicker the haze.

**Its form is set by the register counts** (the comments in `atmosMarch`; the measured rules in "The atmosphere marches",
[ShaderCost.md](ShaderCost.md)): ONE sum, the light colour and the "Saturation" curve applied in the step (the curve is
linear, so per step = on the sum); the taken transmittance as its two halves (`sum += through x gain`, then the next
transmittance, then `sum -= next x gain`), so the old transmittance is dead while the next one's optical depth is worked out.

### The multiple-scattering light (`atmosMultiScatter`)

`atmosMultiScatter(h)`, "Multiple scattering" = its gain, 1 = physical: the radiance the air and the haze get from the rest of
the sky and from the lit ground - every order past the first. A march adds it x the scattering at each sample: no phase
(isotropic), no light transmittance. **It is what makes a thick haze a bright, white band:** with the sun's own light alone
the horizon away from the sun gets DARKER the more haze there is (the extinction wins). At "Humidity" 0.7 it is about 60 % of
the horizon's light, at 0.9 about 90 %.

* **Computed on the CPU** (`RendererState::buildUboSky`, `skyMultiScatter`; after Hillaire 2020): the once-scattered light
  gathered over 32 directions x 12 steps of the same march, plus a diffuse ground (albedo 0.15), x `1 / (1 - the share that
  scatters again)`. Per unit light it depends only on the atmosphere and the light's height: the part for the light from
  straight up is computed when an atmosphere tweak changes, the sun's part again when the sun has moved ~0.02 degrees (~0.1 ms
  then; within 4 % of 512 directions x 64 steps).
* **Two altitudes** (`ATMOS_MS_LOW` 500 m, `ATMOS_MS_HIGH` 8000 m, mirrored in `c_skyMultiScatterHeights`), linear between:
  `u_sky_multiScatterLow` / `High` (live). Each is ALREADY a radiance: x the sun (colour, eclipse) + x the Sky Radiance, x
  "Scatter Boost" x "Multiple scattering".
* **Add it ONCE per ray, with no light colour**: `atmosMarch`'s `multiScatter` argument is true for ONE of a ray's two
  marches. **The sky and the mirror layer put it on the SKY-LIGHT march** (4 steps, unsaturated, so it runs with a Sky
  Radiance of 0 too): on their saturated sun march it cost the sky FS 56 -> 64 registers. `skyRadiance` (no saturation) has it
  on the sun march.
* **The LUT and the clouds add it in their own marches:** the LUT per substep; `cloudAerialScatter` with no step work - from
  the sky light's sums, the upward transmittance divided out at the segment's middle (within ~8 % of the integral at
  "Humidity" 0.7; see "The aerial perspective in front of the cloud" in [CloudPasses.md](CloudPasses.md)).
* The LOW value's sun part takes the clouds' mean shadow (`mix(1, 0.3, coverage)`, x "Shadows/Strength"): the haze lies under
  them. The high one does not.
* **It does not take "Saturation"** (only the sun's once-scattered light does, in the sky, the mirror layer and the LUT): it
  is the haze's white.

### Not covered

The humidity of the place (the terrain's climate does not drive it), a haze top that is not exponential (an inversion), a haze
that scatters by colour (the fine particles scatter blue: `u_sky_betaMie` is one number), the fog-off path's air.

**The clouds' air march is 8 EQUAL steps** (the midpoint rule): in a very thick haze ("Humidity" above ~0.85) the air in front
of far clouds is under-sampled - up to ~45 % too dark at 0.9, and noisy with the jitter. The "Aerial fade" hides most of it
(those clouds fade into the sky).

## The volumetric fog (`VolumetricFogPipeline`)

A froxel grid (camera-frustum-aligned, fixed size, exponential Z slices), four passes:

* **scatter**: per froxel, the media density (height fog, noise, local fog volumes) and the in-scattered light (sun through the TLAS
  or a cascade tap, the GI probe ambient, the light grid). Temporally blended with last frame's reprojected grid (ping-ponged per slot).
* **integrate**: front-to-back accumulation along Z, giving in-scatter and transmittance per slice.
* **aerial**: the atmosphere's in-scatter and transmittance over the frustum (`aerial_lut.cs.glsl`, quadratic distance slices).
* **apply**: a fullscreen blend in the scene-colour pass, before TAA: `out = inScatter + sceneColor * transmittance`, sampled at each
  pixel's depth. Past the far plane the fog is added analytically, so the volume's range is a near-field quality knob.

## Aerial perspective ("Fog/Aerial perspective" tweaks)

The blue haze on distant geometry: the SKY'S OWN Rayleigh + Mie + ozone atmosphere (atmosphere.inc.glsl) between the camera
and the scene. **Do not tint the height fog for it**: the fog is grey (one albedo, a scalar extinction) and sits on the
ground, so tinting it turns the near valley mist blue and still never matches the sky behind the mountains.

* **"Strength"** (`u_fog_aerialStrength`, default 1, min 0.05: always on) scales the air density along the VIEW ray only (the
  sun still reaches each point through the unscaled atmosphere, as in the sky).
* **"Max distance (km)"** (`u_fog_aerialMaxDistance`, default 40): the LUT's depth; past it the scene keeps the last slice.

### The LUT (`aerial_lut.cs.glsl`)

Pass 3 of `VolumetricFogPipeline::record`, so it exists only while the fog records - fog on AND RT on: `AERIAL_LUT_X x Y x Z`
(64 x 36 x 32, Layout.ixx) RGBA16F per frame slot over the CENTRE view's frustum. ONE WORKGROUP PER COLUMN, one lane per slice
(`AERIAL_SUBSTEPS` 2 steps each), and every slice written: rgb = the in-scatter (sun + the sky-radiance light + the
multiple-scattering light), a = the view ray's MEAN transmittance (the apply's blend is scalar, so the scene behind dims grey;
the blue is all in-scatter). Slice z holds the value at its far edge, `t = maxDist * ((z + 1) / Z)^2`.

**A slice is a PREFIX SUM**: every step's contribution is independent (the view optical depth is closed-form, `atmosRayOD`),
so each lane marches its own slice and a `subgroupInclusiveAdd` adds the slices in front. **The workgroup IS one subgroup:
`AERIAL_LUT_Z` = 32 = the warp - keep it there.** (One thread per column marching every step was latency-bound: too few
threads on the whole GPU.)

**Matched to sky.fs.glsl:** observer at the camera altitude along `u_skyUp`, the scatter boost, the
"Sky/Atmosphere/Saturation" curve on the sun part (`u_sky_saturation` x (2 - sun visible): more in an eclipse; the mirror sky
has it too), the multiple-scattering light past that curve (see above). A level ray far out goes to the horizon sky's own
colour. Each step's sun is cloud-shadowed (`cloudSunTransmittanceBilinear`; past the far cascade, the layer's mean). No
jitter: no temporal pass averages the LUT, and a texel covers many pixels.

### Terrain shadow in the air

**The sun part is TERRAIN-SHADOWED** ("Terrain shadow", `u_fog_aerialTerrainShadow`; binding 3 = the terrain-data cascades,
written by `updateTerrainDescriptor`): ONE `terrainSunVisibility` cone march per slice, from its middle (50 m start, 10 steps:
a 25.6 km reach). Without it the air in front of a mountain that hides the sun takes the haze's whole sun glow. A sun under
the horizon marches LEVEL (`max(L.y, 0.002)`): the planet's own shadow is the atmosphere's.

The sky-radiance light and the multiple-scattering light take no shadow (the sky-radiance light's optical depth is the column
straight above the sample, `atmosZenithOpticalDepth`: no Chapman evaluation). **Not in the sky** (`sky.fs.glsl` has no terrain
shadow: the glow above a ridge that hides the sun stays) and not in the air in front of the clouds.

### The apply

`vol_apply.fs.glsl` `aerialTo` / `withAerial`, binding 11: the air goes BEHIND the fog (`fog + fog.a x air`), on the scene and
the far-tree layer. **Not on the sky** (it holds the whole ray) **and not on the clouds** (their march has its own
`cloudAerialScatter`, with the same sun + sky-light terms; with `sameFog` the cloud folds the scene's fog BEFORE the air is
added).

Not covered: the mirror rays' reflection fog, the fog-off path (the Cloud apply / Far trees apply stages carry no air).
