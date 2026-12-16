# Grass shading: the draw, shadows, the far tier

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

How the grass is lit: the draw and its two fragment variants, root occlusion, the ground under the blades, THE FAR TIER (the terrain's own grass
look out to the horizon: stripes, type colours, blade light) and the near grass shadow cascade.

**Code:** `Assets/Shaders/Terrain/grass.fs.glsl`, `grass.inc.glsl` (`grassFar*`, `grassGroundCanopy`, `grassRayAlbedo`, `grassNearShadow`),
`instanced_indirect_terrain.fs.glsl`; `StaticMeshGraphicsPipeline` (`m_grassPipeline`, `m_grassSimplePipeline`),
`GrassPipeline::recordNearShadow`, `Renderer::buildUboGrass` (`Code/RendererVK/Private/RendererUbo.cpp`); tweaks "Grass/Look", "Grass/Shadows", "Grass/Far", "Grass/LOD".

**See also:** [Grass.md](Grass.md) - where the blades stand, their geometry, normals, types and the cull.
[SunShadows.md](SunShadows.md) - the sun cascades. [WaterSurface.md](WaterSurface.md) - the reflections that read `grassRayAlbedo`.

## The draw

`m_grassPipeline` in `StaticMeshGraphicsPipeline` (built from the main layout like the tess terrain, so the SAME descriptor
set binds: the lit core), `drawIndexedIndirectCount` after the tessellated ground and before the film; the record is an
INSTANCE-RATE vertex attribute (binding 0). Two-sided, no discard (early depth), opaque family, writes motion.

## The fragment shader (`grass.fs.glsl`)

The lit core's `computeLitColor` **without RTAO** (`LIT_NO_RTAO` compiles the AO read out: traced from the depth image, a
blade is a near-random normal a few cm over the ground, not in the TLAS - heavy noise; the root occlusion stands in).

Both variants also take:
* `LIT_DIELECTRIC` (a blade is never metal);
* `LIT_NO_UNDERWATER` (the grass cover ends at the water: no water-level fetch);
* `LIT_EXTRA_LIGHT`: the sun through the blade goes into `g_litExtraLight`, added right after the lit core's sun, so no
  value of it is live across the light loop (with it held outside, the FS had 32 B of local memory; now 16 B).

Rules and facts:
* ALL THE LIGHTING is per fragment. Near the camera the shadow needs it: the near grass cascade draws blade shadows
  across blades, and a blade there is tens of pixels long.
* THE FULL VARIANT'S REGISTER PEAK is the local lights' shadow ray: the view vector and the roughness were live
  across it (64 registers; the hard sun tap alone changed nothing). `LIT_LIGHTS_ROUGHNESS` (the includer's roughness
  as an expression of frame constants; here `u_grass_roughness`) makes the light loop form the view vector and read
  the roughness again per light: 56 registers with the highlights kept, the local memory 32 B (64 / 16 without).
* The sun shadow is looked up from the blade's sun side, moved toward the sun by "Shadow bias (m)" (0.5 m at the
  root, none at the tip): the sunk root sits under the ground's own shadow-map surface (a dark band at every
  blade's foot otherwise).
* THE FRAGMENTS' SHADOW SEARCH is lighter than the scene's: `grass.fs.glsl` defines `PCSS_BLOCKER_GATHERS` 4 and
  `PCSS_FILTER_SAMPLES` 8 before the lit core (the scene: 6 and 12). The search is the FS's largest cost, and a blade
  is a thin, moving surface that TAA resolves: the coarser penumbra grain does not show on it.
* The normal blends toward the ground's with distance - linearly, to "Ground normal blend" (0.3) at the grass range
  ("Grass/Range (m)", `u_grass_range`) - with NO minimum N·V (the bright grazing light is wanted; clamps were tried and
  removed).

### Simple shading for the far rings ("LOD/Simple shading distance (m)", 32; `GRASS_SIMPLE`)

`m_grassSimplePipeline`: the rings are ranges of the draw list (the slots are level-major), so the rings whose inner
border is at or past the distance (`GrassRingLayout::firstSimpleLevel`; ring 3 on, with the default) draw with a SECOND
pipeline - the same vertex shader, `grass.fs.glsl` with the define. A far blade is a pixel or two wide and the thin
triangles shade whole 2 x 2 pixel blocks, so these fragments are most of the grass's cost.

* The simple variant keeps the lit core and takes its cheap paths: ONE shadow map tap for the sun
  (`LIT_SUN_SHADOW_HARD`: hardware PCF, the cascade cross-fade dithered - 1 read where the soft search takes 13),
  no near grass cascade, no underwater light (`LIT_NO_UNDERWATER`), the local lights' diffuse alone
  (`LIT_LIGHTS_DIFFUSE`). The GI, the canopy and the clouds are the same.
* The two draws are `drawIndexedIndirectCount` over one command buffer and one count (every slot, or 0 without the cull):
  each draw's maximum cuts its share out. The split is recorded, so the tweak (and those that move the rings) re-records.
* With RT sun shadows both variants trace the ray.

### Albedo

Root -> tip + per-blade variation + dry patches (sRGB tweaks, linearised in `buildUboGrass`); "Cold darkening" scales the
albedo down as the patch's mean temperature (the cull's 4 corners, at their height; it rides the record's
`cellTemperature` half with the cell size) falls from "Warm temperature (C)" to "Cold temperature (C)".

### Root occlusion (`grassRootOcclusion`, grass.inc.glsl) and transmission

THE ROOT OCCLUSION stands in for the blades shadowing each other (they are not in the TLAS and never cast into the
scene cascades): on the ambient and the transmission, full at the root, none at the tip. TWO values, mixed by the near
grass cascade's weight at the point:
* "Look/Root occlusion" INSIDE the cascade (real blade shadows are there too);
* "Shadows/Far root occlusion" OUTSIDE it (no blade shadows: the occlusion is all there is, so the far value is ALSO on
  the direct sun - the same root-to-tip shape on the blades, x the cover on the ground under them; on the ambient alone it
  could not get dark enough). The simple variant is always outside.
  * On the sun it follows the SUN'S HEIGHT (`u_grass_farRootSun`, the CPU's): x 1 + "Far root occlusion by sun height" (1)
    with the sun at the horizon, x 1 at "Far root occlusion neutral sun angle (deg)" (25), x 1 - it overhead (linear in
    sun.y on each side).
  * "Far root occlusion" goes to 4: ABOVE 1 the light is floored at 0, so the dark part climbs the blade (at 2 the lower
    half gets none; on the ground: none from half cover) - a low sun crosses more blades on its way to a root.

"Transmission" lights a blade from behind.

## The blades' shadows on each other, and the ground under them

The blades' shadows on each other are the near grass cascade (below) and the root occlusion, nothing else. Tried: a
canopy volume ("Canopy shadow": the sun through the layer as exp(-extinction x depth), with sun flecks in a held noise
frame) - dropped: the near cascade and the two root occlusions do the work.

**THE GROUND under the blades** (`instanced_indirect_terrain.fs.glsl`, both paths): `grassGroundCanopy` from the SAME
`terrainLayers` the splat uses - the near cascade's blade shadows into `g_sunVisMaterial` (the ground's sun only;
the film keeps its own; none outside the cascade), and the root occlusion (`grassRootOcclusion`, as the blades) x
the grass cover x the range fade on the ambient. Both blend into the far tier's light by its weight. Off without
grass (`u_grass_active`). Formed right after the layers. The tessellated path packs the four values (the sun, the
ambient, the far tier's weight and its stripe scale) into ONE `packUnorm4x8` uint across the splat: four halves
live there took that FS from 64 to 72 registers.

## The far tier ("Grass/Far")

Where the blades thin and fade out, the GROUND takes the grass layer's look, out to the horizon. Its look is its OWN, apart
from the blades' tweaks:

| Tweaks | What |
|---|---|
| "Thickness" (1; 0 = off), "Canopy shadow" (1) | the cover of the view; the sun's extinction (`u_grass_farSunExtinction`: x blades per m^2 x half the blade width x the types' mean width) |
| "Brightness" (0.55), "Roughness" (0.5) | the surface |
| "Upright normal" (0.1), "Normal variation" (1), "Diffuse variation" (0.3), "Sun glint" (0.25), "Ripple lean" (1.5), "Ripple glint" (0.3) | the layer's normal |
| "Blade light" (0.5), "Transmission" (1.5), "Transmission focus" (25), "Transmission glow" (2) | the blade light |
| "Seed heads" (1) | the types' seed stalks |
| "Blade stripes" (0.2), "Stripe width" (1), "Stripe length" (0.07), "Stripe anchor step (m)" (50), "Stripe anchor fade (s)" (1) | the stripes |

All lockable but the two extinctions (live: the blade count).

Tried and removed:
* A tuft-scale colour grain, growing with the distance: the stripes carry the pattern.
* A weight cap, a root-to-tip colour pick and a root occlusion on the dark stripes: Thickness, Brightness + Canopy shadow
  and the stripes did the same.
* The Sun glint share moved up and down by the wind ripple: it did little next to Ripple lean.

### The weight: the cover

`grassGroundCanopy` (the same call, the same coverages) returns a third value, the weight = (1 - the cover the blades
keep) x the view's cover:
* **The blades' cover:** grass.vs.glsl's kept fraction k (the thinning `(start / d)^exponent` x the range fade), each kept
  blade widened by `(1 / k)^"Width compensation"` (capped by "Max width scale"): `min(k^(1 - compensation), k x cap)`.
  The far tier fills what the LOD takes away, so the soil between the thinned blades shows no band before the range.
* **The view's cover:** `1 - exp(-tauV)`, `tauV = u_grass_farExtinction x cover x width factor x canopy height /
  N.V` (a grazing view sees grass where a view from above sees soil between the blades; N.V floored at 0.05).
  `u_grass_farExtinction` = Thickness x blades per m^2 x the mean blade width ("Canopy shadow" is the sun's, not in it).

**Kept off the register peak:** the weight is ONE more half across the splat; the colour and the normal are formed
after it from live values (the position, the ground normal, the temperature); the colours are the lockable grass colours
(folded when locked).

### The surface and the layer's normal (`grassFarAlbedo`, `grassFarNormal`)

THE SURFACE, right after the splat (before the wet look: wet grass darkens too), mixes by the weight toward
`grassFarAlbedo`, "Roughness" and THE LAYER'S NORMAL.

**The albedo:** the blades' TIP colour (a far view sees their upper part, Canopy shadow darkens the depth) x THE TYPES' TINT
there, the blades' own dry-patch noise, the cold darkening at the ground's temperature, x "Brightness", x the stripes below.

**The normal** (`grassFarNormal`; the soil's normal map is under the blades - and mipped flat far away, so blending toward
the smooth ground normal alone changed nothing) is of upright blades, not a surface:
* "Upright normal": the smooth ground normal tilted toward the viewer along the ground by it x sin(the view's angle off the
  normal) (a grazing view sees the blades' SIDES, turned to it).
* Plus the BLADES' lean, each stripe (`grassFarAlbedo`'s `stripe` out value, -1..1) tilting it by its value:
  * "Normal variation" SIDEWAYS - across the view, along the ground; it follows the view, so mostly the specular (with the
    sun behind the view that tilt is about perpendicular to the sun: N.L hardly moves);
  * "Diffuse variation" TOWARD / AWAY FROM THE SUN along the ground (N.L moves with it: light and dark stripes in the
    diffuse, most with a low sun).
* "Ripple lean" (1.5; -2..2, negative = the other way) tilts the normal along the mean wind by `wave` x its value, before
  the mirror, `wave` = the WIND RIPPLE (`grassWind`'s noise at "Ripple size", moving with the wind) stretched to -1..1, x
  "Ripple" x the MEAN wind speed (capped at 1; no gusts, to save the ALU): the near blades' bend in the ripple, so
  their moving patches carry on.
* Last, "Sun glint" (0.25) is the share of the blades turned to MIRROR the sun: the normal mixes to the half vector (the
  specular's peak) by `smoothstep(e, e + 0.25, stripe)`, `e = 1 - 2 x share` - the brightest stripes first. Without
  stripes (stripe 0) it is none up to 0.5 and all from 0.625.
* "Ripple glint" (0.3) is SMALL HIGHLIGHTS on single blades: `grassStripeAt`'s `fine` noise (the stripe noise 4x finer
  across, 3x along: anchored and octave-blended as the stripes, so stable under DLSS; computed only with this on) above
  `1 - 0.5 x Ripple glint x (0.5 + 0.5 x wave)` (a 0.04 edge) mirrors the sun too, and the FS takes those pixels to 0.3 x
  "Roughness": a sharp, bright peak. Denser up the ripple, half with no wind; needs the stripes ("Blade stripes" > 0).

All in the normal and the roughness, so the lit core does the light and no value lives across it.

### The types' colour (`grassFarColor`) and the seed heads

Per grass type, in the blades' own patches (`grassTypeCorners`: 2 noise taps), so a type's area keeps its look where its
blades thin out and past the range.

* **The weights:** each type's weight is the share of the tufts it has there, as the blades draw them: its score
  (`grassTypeScores`) to the power 1 / "Type blending", normalized. Without blending, and below 1 / 6, the power is the
  6th: smooth and close to the hard pick (the 4th mixed the types too far into each other's areas; the 8th drew the far
  patches with hard outlines).
* **WHERE A PIXEL COVERS A PATCH** the weights fade to the types' shares (the mean), from half a cell of the finer noise
  per pixel to a whole one. The pixel's ground footprint is `2 d / u_mipPixelScale / max(N.V, 0.25)`: the floor on
  N.V keeps the patches to about 600 m at a "Type patch size (m)" of 5 (gone at ~1.1 km; both scale with the size, default 32) - a grazing view's true footprint would
  lose them a few hundred metres out, where they still show as streaks along the view. Past the fade: no taps. A ray
  hit (`grassRayAlbedo`) takes the mean tint (`u_grass_meanTint`): it has no pixel footprint.
* **A type's colour** = the tip colour x its tint x "Brightness", and over it its SEED STALKS at FULL brightness (the
  layer's top; dimmed with the blades they read as brown soil): 0.35 x "Seed colour" + 0.65 x the stalk's half
  straw (the mean of the type's tip colour and "Dry colour") - matched by eye to the blades' seeding patches at
  the hand-over (the seed colour alone read too pink). The dry grass takes "Brightness" too.
* **The stalks stand ABOVE the blades**, so the view meets them first. Their cover = `1 - exp(-depth x tan(the view's angle
  off the ground normal))` (N.V floored at 0.05): a grazing view sees a sheet of heads, a view from above the
  blades between them - as with the real stalks. `u_grass_typeSeedFar` (a vec4, one depth per type, RendererUbo) =
  "Far/Seed heads" (1) x blades per m^2 x the type's "Seed stalks" share x the area of a stalk that shows over the
  blades: the HEAD ("Seed head length" of the stalk's height x its mean width - the stalk's x "Seed head width" x
  0.447, the mean of `grassBladeWidth`'s head profile) + the STALK under it down to 0.6 of the blades' height (they
  thin to their tips) at 0.75 of its width. "Far/Seed heads" tunes the match with the blades at the hand-over; 0 = off.

### The blades as stripes (`grassStripeAt`)

"Blade stripes", 0.2; "Stripe width", 1 x the blade width; "Stripe length", 0.07 x the blade height; x (1 + Blade stripes x
stripe) on the albedo: thin streaks VERTICAL ON SCREEN (a world noise compresses into horizontal streaks at a grazing
view), sized as blades are. The stripe value is x `grassGroundCanopy`'s w, `smoothstep(0.05, 0.6, cover)`: a grazing view
saturates the weight over a few tufts too, but sparse grass has no blade-on-blade pattern (the leans and the Sun glint share
follow; "Ripple glint" does not).

* **Built around an ANCHOR, not the camera** ("Stripe anchor step (m)", 50; "Stripe anchor fade (s)", 1): a pattern
  that follows the camera slides in the world, and DLSS / TAA's reprojection (the static terrain's: the camera's
  motion only) rejected its history in motion - brightness flicker.
  * `Renderer::buildUboGrass` (once per built frame) keeps `m_grassStripeAnchor`, a stand-in EYE in 3D: it steps to the
    camera once the camera is a step away (3D distance: climbing changes the view angle too) and the last crossfade has
    ended; the old one crossfades out over the fade's REAL seconds, and at least within one step of travel (fast flight
    never drags it far behind); 20 steps away (a teleport) it snaps.
  * UBO `u_grass_stripeAnchorNew` (xyz, w = the blend) + `u_grass_stripeAnchorOld`; `grassStripeAt` runs once, twice only
    while a crossfade runs (mixed, the variance re-normalized).
  * **EVERYTHING the stripe value reads comes from the anchor** - the azimuth, the distance AND the view angle that sets
    the stripe length - never from the camera, so between steps the pattern is WORLD-FIXED (with the length from the real
    view it still slid along the view while moving). The far tier starts ~100 m out, so an anchor a step from the camera
    turns the stripes a few degrees.
* **Across** = the AZIMUTH around the anchor (world axes: turning leaves them in place), each stripe the width IN THE
  WORLD: `2 pi r / width` stripes around the circle at distance r. The value noise is WRAPPED over the circle
  (`grassStripeNoise`: no seam behind the camera), which needs a whole count, so two power-of-two counts (8 x 2^k)
  crossfade by the fraction of k, like mip levels (the variance re-normalized). **A count's noise offset follows its
  ABSOLUTE index, never its slot**: at a whole k the coarser count becomes the finer one, and an offset per slot changed
  its pattern there - rings around the camera.
* **Along** = the ground a blade hides behind it: the length x cot(the view's angle to the GROUND normal) (long at a
  grazing view, down to the width - a dot - looking straight down; right on slopes and on hills above the camera).
  The coordinate is `log(r) x 2^j` (a cell `r / 2^j` long), `j = log2(r / length)`: two WHOLE levels crossfade by
  the fraction of j, as the counts do (`grassStripeLevels`: 2 x 2 levels, the variance re-normalized), so the length
  only sets the weights and the pattern is a function of r alone. **Do not scale the coordinate by the length
  directly** (`log(r) x r / length`): at a grazing view a gentle slope changes the length a lot, and the coordinate
  moved by hundreds of cells - blotches of squeezed, bent stripes.
* Each COLUMN (one stripe across) has its own along offset and stretch (0.75 .. 1.25, `grassStripeColumn`), so the
  stripes start and end at different distances; a plain lattice ends a whole row of them at one r (blocks).

### The light at the depth the view reaches

THE LIGHT is the blades', AT THE DEPTH THE VIEW REACHES, in the sun and ambient values the call already returns, blended by
the weight. The layer's visible share at depth d is `kv e^(-kv d) / (1 - e^(-tauV))`, so a view from above sees the shaded
roots and a grazing one the lit tops: the sun = the canopy's `exp(-ks d)` under it (ks = the far canopy extinction x cover x
width factor / the sun's height; the flecks average out) = `tauV / (ks h + tauV) x (1 - e^-(ks h + tauV)) / (1 - e^-tauV)`.
Without it the far grass was clearly brighter than the blades.

The ambient has no depth term: the dark stripes stand in for the view down between the blades. (An ambient term by the mean
visible depth was tried: the ambient is small next to the sun, and a grazing view sees mostly tops - it did nothing visible.)

### The blade light (`grassFarBladeSun`)

"Blade light", 0.5; "Transmission", 1.5: that share of the far layer's SUN is lit as UPRIGHT blades facing the viewer instead
of as flat ground - a blade's face takes a low sun about face-on (cos(elevation)), flat ground only sin(elevation), so with a
single near-up normal the far grass went dark and flat exactly when the blades glow (and a transmission on that normal, -N.L,
stayed ~0 with the sun ahead).

* `grassFarBladeSun`: `cos(elevation) / pi x ((1 + c) / 2 + Transmission x (1 - c) / 2 + Transmission glow x
  (-V.L)^Transmission focus)`, c = the horizontal cosine between the way to the eye and the sun's (+1: the sun behind the
  view, faces lit in front; -1: ahead, lit THROUGH; the blades' azimuths spread).
* The FOCUS lobe ("Transmission glow", 2; "Transmission focus", 25; as the leaves' glow) is the forward scatter: a glow under
  the sun that follows it - the broad back term alone left the grass below the sun barely brighter than beside it.
* The stripes' LEANS turn the faces to or from the sun: the whole of it x `max(1 + stripe x (Normal variation x side +
  Diffuse variation), 0)`, side = the sun's horizontal cosine ACROSS the view (grassFarNormal's sideways axis) - the change
  of the faces' sun cosine relative to cos(elevation), so the stripes also show in the back light.
* The FS forms it in the far block (one half across the lit core), takes `g_sunVisMaterial` (the canopy, the relief gate)
  into it and then gives the ground's sun `1 - weight x Blade light`, and adds it x `g_sunShadowFirst` x the albedo x the AO
  x the sun's radiance through `g_litExtraLight` (`LIT_EXTRA_LIGHT`, added right after the sun term, before the light loop).
  Added after `computeLitColor` instead, the albedo, AO and blade light stayed live across the light loop. The ambient, sky
  and specular keep the near-up normal.

### At a ray hit (`grassRayAlbedo`)

The ocean's and the river's reflection rays, their bed hook `waterBedAlbedo`: the terrain a ray hits takes the far tier's
colour too - the tip / dry colours, the dry-patch noise, the cold darkening, x "Brightness" - by the VIEW'S COVER with the RAY
for the view (`1 - exp(-tauV)`, N.V = |N . ray|). No blade cover is left out (no blade is in the TLAS: the layer stands for all
of them, at any distance) and there are no stripes (a ray has no anchor and no pixel footprint). The colour only: the hit's
light is `shadeHit`'s, with no canopy term. Off with the far tier ("Thickness" 0). `grass.inc.glsl` is included there with
`GRASS_NO_GROUND` (no ground table, no terrain vertices).

## The near grass cascade ("Grass/Shadows/Near shadows")

Default ON; never under RT sun shadows: real blade shadows around the camera; beyond it "Far root occlusion" alone. **The
blades do NOT cast into the scene cascades** (removed: this cascade and the root occlusion replace it).

* **The map:** its OWN one-layer `ShadowMap`, one copy (`m_grassNearShadowMap`, as the cascades': "Sun shadow draw cost" in
  [SunShadows.md](SunShadows.md); `GRASS_NEAR_SHADOW_RESOLUTION` = 2048), read through the lit set's binding 23
  (`u_grassNearShadow`; the texture array is 27, the set's highest). Drawn in the primary after the cascades' pass ("Grass
  near shadow"). Tried: an extra layer of the sun array - it took the array's size, so the 4096 cascades made it 4096 too (4x
  the fill and clear for the blades).
* **Its matrix** (`u_grass_shadowViewProj`, `buildUboGrass`): an ortho box of +-"Near shadow range (m)" (8 m: 0.8 cm
  texels) down the sun, the cascades' construction, texel-snapped, a 50 m up-sun slab, centred AHEAD of the camera
  (a centred box spent half its texels behind the view): where the view's bottom-centre ray meets the ground +
  range - 1 m along the horizontal view direction, so the receivers' full-weight disc starts 1 m behind the bottom of
  the frustum (the centre XZ: `u_grass_nearCentre`). **That ground point is capped at HALF the range ahead**: a low
  camera looking near the horizon meets the ground far ahead, and a larger cap slid the box forward until the near
  grass fell out. The ground is the terrain height under the camera (`Renderer::setCameraGround`, from Procedural's
  TerrainStreamer every frame; unknown: the camera's height - 2 m).
* **Casters:** the cull's SECOND list (binding 7; the ring cells within range x 1.5 + 2 m of that centre, in
  view or not; the other slots' draws are empty), `grass.vs.glsl` with `GRASS_SHADOW` + `GRASS_NEAR_SHADOW`.
  `GrassPipeline::recordNearShadow` draws the list (the same records as the main draw, ONE LOD COARSER -
  `grassCasterLod`: half the segments, a blade's shadow does not show them; the cull sizes the casters' draws with
  it, from that LOD's mesh section, and `grassPatchIn` builds with it), depth only,
  the shadow pass's depth bias, both faces, its own set (UBO + vertex mega-buffer); `ClutterPipeline::recordNearShadow`
  adds the clutter in the same secondary - only the clutter cull's near casters (see [GroundClutter.md](GroundClutter.md)).
* **Receivers** (`grassNearShadow`, grass.inc.glsl, only where the lit core is included): the blades and the ground
  under them - also bare ground in the box - 4 bilinear PCF taps, the receiver moved toward the sun by "Near shadow
  bias (m)" and off its normal by a texel, x "Near shadow strength"; its weight fades over the box's edge (to 98 %)
  AND to 1.3 x the range from the box's centre, each over the outer "Near shadow blend" (0.4) share of that reach
  (`u_grass_nearBlendStart`) - the band where the blade shadows fade into "Far root occlusion" (the box is square in light
  space: on the ground it reaches range / sin(sun elevation) along the sun, past the casters - an empty map there would read
  as lit). The ground clutter reads it too (its rigid and flower fragments).
