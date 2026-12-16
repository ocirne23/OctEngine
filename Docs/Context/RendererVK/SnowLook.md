# The snow's look: relief, material, sun BRDF, glints

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first, then
> [Snow.md](Snow.md) (the snowpack and its state per cell, which the material reads).

How snow is shaded: the generated relief texture, the colour from grain size / meltwater / grime, the snow's own sun BRDF (forward
sheen, soft terminator), the sparkle glints, the shading inside the tracks, and wet snow melting into wet ground.

**Code:** `Assets/Shaders/Lighting/snow_brdf.inc.glsl`, the material in `Assets/Shaders/Terrain/snow.inc.glsl`, `SnowRelief`
(`Code/Procedural/Private/SnowRelief.ixx`, `Code/Procedural/Private/SnowRelief.cpp`), `SnowPack::surfaceAlbedo` / `grimeAbsorption`. Tweaks "Weather/Snow": "Grain
roughness", "Wet snow roughness", "Grime *", "Soft terminator", "Forward scattering", "Sparkle *", "Cavity bounces (per 10 cm)", "Track
sun shadow", "Wall glow", "Wet snow reflection", "Melt wetting (1/s)".

**See also:** [SnowTracks.md](SnowTracks.md) (the tracks' geometry and normal), [SnowObjects.md](SnowObjects.md) (the object layer and
the caps that use this material), [TerrainWetness.md](TerrainWetness.md) (the wet ground under the snow).

## One material for every path

The snow has its OWN material and sun BRDF in every path (the terrain splat, the rocks, the object layer, the caps): no photo
texture. One set of functions, so a cap's rim, the roof's layer under it and the ground next to it match.

**The slope rule** thins the pack's DEPTH everywhere (the ground, the rocks, the object layer, the caps): cover = smoothstep of depth
x holds, so a cap's rim matches the roof's layer on a steep roof.

## The relief (`SnowRelief`)

`Procedural/Private/SnowRelief.ixx/.cpp`: the splat's snow slot is GENERATED - a spectral synthesis on the torus (integer cycles per
tile: every band tiles; a fixed seed) of 2048^2 over one snow tile (10 m at the default "Terrain/Textures/Snow uv scale" 0.1, 4.9 mm
texels):

* lumps (2.5 .. 0.8 m, a falling spectrum);
* wind ripples (14 .. 10 cm, across a 30-degree wind, sharp crests) in patches;
* ridged sastrugi along the wind in wind-crust patches (no ripples there);
* grain (3 .. 1 cm) and 600 small pits.

`ensureSources` writes the PNG sources into `Local/TerrainTex/Gen/` once (the recipe's version is in the stem `snow_relief_v1`: bump it
with the recipe), at the start of the terrain texture bake (TerrainStreamer), which bakes them like any set.

* The normals come from the FLOAT height at the slope the bake's displacement gives it ((h - 0.5) x `HEIGHT_SCALE` 0.3 x the default
  ground depth 0.6 m: a few cm of relief); R = world +X, G = world +Z.
* The set has no ARM map (`noArm`: the roughness alpha a constant, the AO 1) and a flat 16^2 albedo. So the snow reads 2 textures on the
  terrain and the rocks (nor + hao), 1 in the object layer and the caps (nor) - the TES, POM, the height blend and the relief readers are
  unchanged.
* `snowNormalOn(baseN, xy)` is the ONE decode (the splat's).

## The material from the pack's state (`snowAlbedo`, `snowAlpha`)

From the pack's STATE (`snowStateAt` / `snowStateFrom`; the climate's permanent snow and every path with the pack off read the fresh
state):

* `snowAlbedo`: the spherical albedo of a weakly absorbing granular medium, exp(-sqrt(gamma x 13 x d_eff)) per channel - gamma the
  ice's absorption (0.31, 0.046, 0.016 /m, from its imaginary index) + grime x `u_snow_grimeAbs`, d_eff the grain x (1 + 2 x meltwater).
  Fresh 0.1 mm grains: (0.980, 0.991, 0.996); old wet grimy snow greys. C++ twin: `SnowPack::surfaceAlbedo` ("snow_freshAlbedo", the
  splat's placeholder).
* **The grime's look** (`u_snow_grimeAbs`, lockable; `SnowPack::grimeAbsorption`): the dust's absorption at full grime, (6, 8, 11) /m (it
  absorbs blue most: dirty snow goes brown), x "Grime strength" (0.4: how dark), toward a neutral grey of the same mean (8.33 /m) by
  1 - "Grime brownness" (0.4: how brown; 1 = the dust's full brown). How much grime a cell holds is the state's ("Grime (per day)",
  "Melt grime"); these two change only how it looks.
* `snowAlpha`: "Grain roughness" (0.6) toward "Wet snow roughness" (0.15) with the meltwater.
* The terrain FS replaces the splat's fresh placeholders (`snowSurfaceSample`) after the splat by the snow's share
  (`terrainSplatLayers`'s `snowShare`, the share after the height blend - exact for the linear mix); the rock FS before its mix; the object
  layer and the caps directly.

## The sun BRDF (`LIT_SNOW`, `snowSunLightH`)

`snowSunLightH` is doSunLight's ONE BRDF on every pixel of the includer (at a share of 0 it is doLightH / doLightSplitH);
`snowLitSetup` sets its inputs before `computeLitColor` (the object layer in `snowApplyUp`): the share `g_snowW`, the glint factor
`g_snowGlint` and the diffuse scalar `g_snowSunK` - three halves live into the sun, nothing across the AO or the light loop.

* **THE DIFFUSE** (`snowSunDiffuseK`, in the setup): the asymptotic radiative-transfer reflection of a snow layer,
  R0(mu0, mu, theta) x r_s^(u(mu0) u(mu) / R0) with the ice grains' phase function - about Lambert with the sun overhead, a bright
  FORWARD SHEEN with the sun ahead at grazing angles ("Forward scattering" scales the phase) - as ONE scalar K = R / the albedo
  (r_s^(e-1) to first order in the absorption, at the albedo's luminance; the phase's angle as 81 deg x sqrt(1 - cos theta), no acos), x
  the DIFFUSED incidence cosine.
  * "Soft terminator": the cosine is pulled toward the smooth base normal's by 0.114 at 1 - the terrain's base is the smooth mesh normal
    in both variants; it moves light, it adds none.
  * doSunLight forms the albedo / pi x ((1 - F) N.L (1 - share) + share x K) x the sun (its shadow, its underwater factor). A relief
    flank turned from the sun passes the facing test while K > 0; the tessellated relief's sun gate opens earlier under snow (to -0.2).
  * Tried: the diffuse inside doSunLight, or a colour (the diffusion's blue on the shaded flank) carried into it - each cost the lit FS
    16 B of spill.
* **THE ICE FACETS**: GGX at F0 0.018 x "Sparkle strength" (3: the light the grains reflect inside them, near and far alike) x the
  glints' X, capped AFTER the Fresnel term at "Sparkle max (x white)" (`u_snow_glintCap` = max / pi).
* **The mix**: with the surface's own BRDF by the share (the surface's own lobe keeps its full, uncapped value by 1 - share). The local
  lights, GI and the ambient keep Lambert + GGX with the snow's albedo; a leaf keeps its curved specular normal under thin snow (blended
  to N by the share). The voxel crowns take it too (`SNOW_NO_GLINTS`), so the tiers' crossfade keeps the snow's brightness.
* **No bright cavities**: tried, the ambient's occlusion on snow by the multi-bounce fit (a lighter, blue-white hollow) - dropped because
  every form (per channel, scalar, its share packed into texAO) cost the lit and tree FS 16 B of spill.

## The glints ("Sparkle", `snowGlint`)

"Sparkle" is lockable (locked off, compiled out). A discrete-microfacet estimate on a fixed world lattice:

* lambda = the mirror facets per cell ("Sparkle density" / grain^2, fewer once wet) x the cell's area x D x NoH x the half vectors' solid
  angle (the sun's disc / 4 HoL + the facet cone of "Sparkle spread (deg)").
* The cell the point lies in draws its count from a hash of the cell and the half vector's slope bin (offset per cell) by RANDOMIZED
  ROUNDING, floor(lambda + u) (`snowFacetCount`: mean lambda, a Poisson draw's 0 or 1 when sparse), X = the count / lambda, E[X] = 1.
* The cell (2^-10 m and up) follows the pixel's footprint (`snowFootprint`: the xz derivatives' area, floored by a quarter of the long
  axis), two levels blended, so far away the glints converge into the smooth lobe (and stop at lambda 16: no hashes).
* No frame index: a still view is a still pattern under TAA / DLSS.
* X's mean is 1 at every distance (the strength multiplies the lobe, never X's contrast: a clamped contrast gain made the near snow
  ~gain x brighter than the far).
* Not on movers, leaves and the voxel tier; only on sunlit pixels (`g_sunShadowFirst`). The bark's glints and its relief tap anchor at
  its position before the wind's sway.
* Tried: a Poisson inverse CDF and the 4 nearest cells blended per level (8 cells x 3 hashes) - with the diffuse in doSunLight they made
  the lit FS spill.

## The tracks' shading (`trackShade`)

The tessellated ground; taken in `terrainTessPixelNormal` before the splat and packed with the relief's strength in one register:

* **"Cavity bounces (per 10 cm)"** darkens the albedo to a^(1 + n) with n = bounces x the hole's depth (blue in a deep track).
* **The pressed snow** (full from 5 cm) has 0.7 fewer glints and 0.3 lower alpha.
* **The floor's OWN SUN SHADOW** ("Track sun shadow", lockable; `snowTrackSunShadow`: 4 steps toward the sun through the drawn
  deformation, 3 .. 30 cm, faded with the geometry - the shadow map and the TLAS hold no lift), on g_sunVisMaterial after the splat (POM
  sets it).
* **"Wall glow"** adds the sun through the thin wall, reddened by exp(-sigma_tr x path) (blue light) and x the sun's cosine on the floor's
  base, as g_litExtraLight after the far grass's (the path packed as p / (p + 0.5): no saturation at a low sun).

## Melt into wetness

* The terrain's own wet look lies UNDER the snow (x 1 - the share: the ground, the rocks, and the water film - no pools on the pack).
* Wet snow mirrors the sky like wet ground ("Wet snow reflection" x the meltwater, the terrain's sky reflection, with or without the
  wetness map; not on rocks, roofs and caps).
* The wetness CS adds "Melt wetting (1/s)" x the pack state's meltwater at each texel (`u_snow_meltWet`), read even when the pack is gone,
  so the ground stays wet as the snow melts out.

## Not covered

* Glints and the radiative-transfer lobe from the local lights (night snow is Lambert + GGX).
* The track shading past the tessellation range and on the caps and objects.
* The diffusion's blue on a shaded flank.
* The snow BRDF and the pack's state on the far-tree volume (it takes the fresh albedo, Lambert).
* The 10 m tile repeat of the relief (no second, rotated tap).
* The relief's height keeps only ~30 % of the 8-bit range (`HEIGHT_SCALE` is applied in the bake, before the BC5 quantization: ~77 levels
  over a few cm).
