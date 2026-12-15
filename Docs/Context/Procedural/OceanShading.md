# Ocean shading: near-field detail, wave march, foam and bubbles

> Part of the Procedural documentation ([`Docs/Context/Procedural/CONTEXT.md`](CONTEXT.md)) — read that first, then
> [Ocean.md](Ocean.md) (the ocean's scale, mesh, shore weight and buoyancy mirror).

How the sea looks up close: the small-scale ripples and roughness, waves that shadow and mirror each other and glow at the crests
(SSS), whitecaps, stuck foam, surf foam and the turquoise bubble cloud.

**Code:** `Assets/Shaders/Ocean/ocean.fs.glsl`, `ocean_wave.inc.glsl` (`oceanSampleSurface`, `oceanDetailSlope`, `oceanWaveMarch`),
`ocean_foam.cs.glsl`, `ocean_foam_field.inc.glsl`, `ocean_bubbles.inc.glsl`, `Assets/Shaders/Terrain/terrain_film.fs.glsl` (the film's
foam), `OceanSimulationPipeline` (RendererVK), `pushOceanParams` (`Code/Procedural/Private/OceanGenerator.cpp`). Tweaks
"Ocean/Shading", "Ocean/Foam", "Ocean/Shore", "Ocean/RT" (they budget per-pixel scene rays).

**See also:** [OceanWake.md](OceanWake.md) (the wake's slope and churn, read here), [WaterSurface.md](../RendererVK/WaterSurface.md) (the ocean
simulation passes, the map layout).

## Near-field detail: three shading knobs

The FFT band ends at the finest cascade's Nyquist, and the mesh band-limits the displacement well above that, so what is left near the
camera is a normal map on a smooth surface — the "plastic" look.

The first two knobs are dimensionless (a variance and a slope ratio) and so is the detail strength, scale and rotation — only "Detail
fade (m)" rides the world scale.

### "Micro roughness"

**"Ocean/Shading/Micro roughness"** — the slope variance of everything BELOW the last detail octave (the capillary band), added straight
into the GGX `alpha²` as `2σ²`. **The LEAN term cannot cover it**: LEAN returns the variance the MIP CHAIN removed, which is exactly 0 at
mip 0. Deliberately **not** scaled by "Glint filtering": that knob trades away filtered variance, and this band was never in the spectrum
to filter. 0 = a mirror where the detail is resolved.

### "Crest slope limit"

**"Ocean/Shading/Crest slope limit"** — `k` in the shading slope's soft limit `s /= 1 + k·|s|` (`oceanSampleSurface`). It keeps the
near-fold division from exploding into dark creases, but it compresses exactly the steep crest faces, so **lower = sharper crests**, 0 =
no limit. Only the SHADING slope: `oceanSampleDisplacement` has no such limit, so the CPU buoyancy mirror is untouched by this knob.

### "Detail strength / scale / octaves / rotation" (`oceanDetailSlope`)

**"Ocean/Shading/Detail strength / scale / octaves / rotation (rad)"** — `oceanDetailSlope`: the FINEST cascade's own slope field
re-sampled at `scale ×` its patch size and added to the shading slope. Wave statistics at a shorter wavelength than the FFT band holds,
for **one fetch per octave — no extra memory, no extra FFT**. "Detail octaves" (1..3, default 3): octave `o` applies the scale and the
rotation `o + 1` times (`u_ocean_detailOctaves[o]` = cos, sin, 1 / patch, on; the frame's trig is in the UBO).

* The domain is **rotated**, because an unrotated copy is the same field scaled: its crest lines run parallel to the parent's at every
  point and read as a fractal repeat rather than as ripples. The slope is rotated back before `oceanFlowToWorld`.
* It is **shading only** — never in `oceanSampleDisplacement` — so geometry and the CPU buoyancy mirror are untouched, and the
  shader/mirror rule is not broken.
* Implicit LOD: a smaller patch makes the uv derivatives correspondingly larger, so the mip chain filters this band the way it filters the
  cascades. **What the mips remove comes back as roughness**: the slopes' layer holds their second moments too, so each octave's tap
  returns its own lost variance (LEAN), added to `slopeVar`. No distance fade in the ocean.
* **The terrain film has its own copy: the FIRST octave only**, with "Detail fade (m)" and no variance (`terrain_film.fs.glsl`).
* It is scaled by the shore surface weight, so it dies into the beach with every other wave term.

## The wave march (`oceanWaveMarch`)

ocean_wave.inc.glsl; "Ocean/Shading/Wave *", "Reflection occlusion", "SSS *".

The water is not in the TLAS, so no scene ray sees a wave. The ocean FS marches the cascades' HEIGHT FIELD itself, twice per pixel, and
that is where the surface gets its depth: without it every wave is lit and mirrors the sky as if it stood alone (the "sheet" look).

* **Cost**: 2 x (steps + 1) x 3 trilinear taps per ocean pixel inside the distance. Done before the half-float block, where only its three
  results stay live: the ocean FS's registers did not change (96, local 64).
* The top side only (after the underside's early return and the edge fade).

### The march and its rules

From the pixel's rest position along a direction, "Wave march steps" (8) steps that grow quadratically, up to where the ray is above the
highest crest (`u_ocean_waveExcursion`) or "Wave march range (m)". Each step reads the three displacement layers (Dx, h, Dz: one tap per
cascade). It returns three values: the soft visibility along the ray ("Wave march softness" = the penumbra cone), the METRES OF WATER on
the ray, and how steeply the ray starts into the water (0 on a face turned to the direction).

* **EVERY OUTPUT MUST BE CONTINUOUS in the samples.** A value that jumps between two neighbouring pixels draws a line on the water, and a
  value that takes only a few levels draws bands. Check a new term from a HIGH camera looking down and from a low grazing one.
* The origin's height is the sampled field's, not the mesh's band-limited height.
* **ONE mip per cascade for every sample, the origin's too** (the first step's length, never finer than the pixel). Tried and dropped: a
  mip per step. The origin and the first step then read two different fields, and that difference alone, over the first step's
  centimetres of tolerance, puts the ray "under water" in hard-edged patches.
* **The path is ALL the water on the ray, integrated exactly**: per step, the part of the step where the surface is above the ray, with
  the surface taken as linear between the two samples. Tried and dropped, each for a visible artifact:
  * a sum of whole steps (a few values: bands);
  * a soft "still inside the first wave" weight (a short path at the trough edge of a back face, where the true one is the longest: a
    glowing outline);
  * the distance to the FIRST exit (it jumps where one ray comes out of the water for a sample and its neighbour does not: a hard edge
    across a back face).
* Water of ANOTHER wave counts in the path. The start weight (below) is what keeps a point that is only shadowed by another wave dark.
* **The start weight is a WIDE ramp** (`OCEAN_MARCH_START_SLOPE`, 0.35: the surface's slope past the ray's at which it is full), not the
  visibility's narrow cone: over that one it switched on at once and the trough edge of each back face showed as a line. A face that is
  only just turned from the sun gets almost no glow, which is also the physics: light that enters at a grazing angle refracts steeply
  down, it does not cross the wave.
* A step's rest coordinate = its world XZ minus the choppy offset of the step before.
* The pixel-footprint floor on the mip makes the occlusion fade out by itself where the waves go below a pixel; "Wave march distance (m)"
  (1000) only saves the taps past it. In the far field the BRDF's own masking term stands in.

### Toward the sun: "Wave shadow"

"Wave shadow" (0..1): the visibility multiplies the scene's sun visibility, so the glint, the foam's sun and the bubble cloud's sun go
dark behind a wave. The body's in-scatter does not take it (it is lit over metres of water, not at the surface point).

### Toward the sun: the crest SSS ("SSS strength / power / falloff")

"SSS strength" 4, "SSS power" 2, "SSS falloff (1/m)" 0.5: on a face turned FROM the sun, its light comes through the pixel's own wave:
scatter colour x sun x `exp(-(absorption + falloff) x path) x (1 - exp(-4 path)) x start` x a forward lobe `(V . -L)^power`.

* The result is a soft glow on the steep shadow side of a crest, seen when looking toward the sun: zero on the crest line (no water on the
  ray), brightest at ~0.3 m of water, dark at the foot of the wave, and close to nothing from above (the lobe). A lower falloff widens it
  down the face; a higher power narrows the views that show it.
* A point that another wave only shadows (its own face is turned to the sun: start = 0) gets NO glow: the light that reaches it through
  that wave is refracted away (without the start weight every shadowed trough was a teal patch).
* It replaced a height x back-slope estimate (no thickness: every tall wave glowed alike).

### Along the mirror ray: "Reflection occlusion"

"Reflection occlusion" (0..1): a mirror ray that meets another wave shows THAT WAVE as the ray sees it - a face turned to the ray at a
grazing angle: 35 % the sky above the horizon (the blur's lobe), the rest its body colour. The body colour alone drew dark lines: the
other wave mirrors the sky too. It scales the traced mirror's weight and the blurred sky share. The ray takes the normal WITHOUT the
sub-band detail: the march's field does not hold those ripples, and a ripple facet's own ray tests a surface it is not on (thin
streaks).

## Foam and bubbles

### The bubble cloud ("Bubble depth / brightness / blur", `ocean_bubbles.inc.glsl`)

**"Ocean/Foam/Bubble depth (m) / Bubble brightness / Bubble blur (m)"** — the entrained-bubble cloud. Its coverage IS the foam field's
amount (clamped; it also adds roughness, amount × 0.35). The cloud is a high-albedo layer "Bubble depth" UNDER the surface, so the water
over it absorbs the red both ways and it reads **turquoise, not grey** (a mix toward a whitewater colour reads grey).

* The ocean reads its coverage where the refracted view ray reaches that depth (one parallax tap); the terrain film uses the same function
  with the depth capped at its own water, so the hand-over keeps one colour.
* "Bubble depth" is a metre (× s); the brightness is a scale (a separate turbidity scale would be redundant with it).
* The bubble cloud reads the amount BLURRED ("Bubble blur (m)", default 2, × s): a diffuse volume, so the separate breaking events merge
  into clouds instead of texel-sized spots. That read picks a coarse mip and reconstructs it with two mips' B-splines (8 taps); a
  magnified coarse mip read bilinearly shows its texels as diamonds.

### The surf band ("Shore foam depth / max", "Foam wind full")

* **The surf band scales with the WIND** ("Ocean/Foam/Foam wind full (m/s)", `pushOceanParams`): its width "Ocean/Shore/Shore foam depth
  (m)" × smoothstep(0, full, MODEL U10) - off in a calm, full from "full" up. Its cap ("Shore foam max") scales only in a near-calm:
  × smoothstep(0.5, 2 m/s, model U10). The fold / breaking thresholds do not scale (shifting them with the wind was tried and dropped).
* **The surf band's cap** ("Ocean/Shore/Shore foam max") is a soft knee NORMALISED so full lace reaches the cap (ocean + film); the bare
  knee `fm (1 − e^(−x/fm))` stops at ≈ 0.63 even at cap 1 and reads as a grey veil beside the fully covering stuck foam.
* The band's TARGET (nearShore × bore, the waterline term) fades the lace in through its fold THRESHOLD only,
  `b = mix(Fold bias − 0.8, 1.45, target) + Shore foam bias`, **never as a coverage multiplier** (multiplied, the band's fade is a
  half-transparent veil). At target → 0 only folds 0.8 past "Fold bias" foam, a subset of the crest foam, so the hand-over has no seam.
* The film keeps `shore` (the land gate) as a multiplier: inland its raw Jacobian is still the full open-sea fold field.

### The world-space foam field (`ocean_foam.cs.glsl`)

`ocean_foam.cs.glsl`, `ocean_foam_field.inc.glsl`, `OceanSimulationPipeline::advanceFoamField`. A turbulence term stashed in a cascade's
moments is too coarse (metre texels over a km patch) and only shows by relaxing the live fold threshold, so aged foam stays on the
crests; this field replaces it.

* `OCEAN_FOAM_LEVELS` (3) camera-centred clipmap levels of 512², texel "Foam texel (m)" × 4^level (default 0.4 / 1.6 / 6.4 model m: ~205 m
  / 820 m / 3.3 km). They are the ocean MAPS' last layers (`3 × CASCADES + level`, mipped by the blit), so any maps sampler reads them - no
  new binding. Ping/pong state: an R16F image, layer = level × 2 + slot.
* ONE channel: the FOAM AMOUNT (`max(prev × "Foam decay", instant)`, no spread), injected by `oceanInstantFoam`. Above "Foam threshold"
  (its density, below) it draws white foam; the same amount is the bubble cloud and the roughness. So decaying foam fades into the
  turquoise glow. (A second turbulence channel with its own decay / spread, and a turbulence-relaxed fold threshold, were redundant and
  are gone.)
* Indexed in DRIFTED REST coordinates, q = rest XZ − drift. The rest (undisplaced) lattice is where a parcel sits between orbits, so foam
  on it rides the waves and STAYS as a crest passes on. The drift ("Foam drift (% wind)", along the swell's travel, over the SIM delta)
  moves the whole frame, never resamples, so it never blurs.
* The CPU state scrolls each level by whole texels (the UBO's `zw` = the compute's read offset). A texel change or a frame with the ocean
  off resets the field.
* **A texel that SCROLLS IN starts from the next coarser level's last-frame state** (bilinear), not empty: at a long "Foam decay" an empty
  strip takes seconds to fill and shows each level's edge as a line trailing the camera. The outermost level starts empty (it fades out
  anyway).
* Not shore-weighted: injection is open-ocean math, so the stuck foam and the milk can show in the calm shallows where the waves were
  damped.

### How the foam field draws: coverage ("Foam threshold", "Foam edge")

* The ocean draws `max(crest foam, surface foam × "Surface foam")`; the film does the same inside its shore gate. The film samples at its
  own position (near the shore it is within a displacement of the rest lattice).
* **Coverage is DATA-DRIVEN** (`oceanStuckFoamDensity` / `oceanStuckFoamCoverage`): a threshold ("Foam threshold", "Foam edge") on the
  stuck foam's surface density, `amount / J`. The live fold Jacobian J is the displaced area per rest area, so the foam packs where the
  water converges and tears where it stretches. Every cascade is in J, so the edges get detail down to centimetres with no pattern.
* The ocean widens the edge by `fwidth(density)` (AA); the film has no derivatives there and relies on its mip-filtered Jacobian taps.
* The J it reads is `foamJacobian` (`oceanSampleSurface`): the finest cascade scaled by "Foam fine waves" (0.5) - at full weight its
  sub-second waves reshape the foam every frame. The film's crest fold and shoreline lace read the same damped sums.
* **No procedural foam pattern** (a ridged-noise lace was rejected: the foam must be data-driven).
* The field is read through a cubic B-spline where magnified (`oceanFoamBicubic`).

### The foam's lighting normal ("Foam flatten", "Foam detail")

* Ocean: its own slope, `macro × (1 − "Foam flatten") + detail × "Foam detail"`. `oceanSampleSurface` returns the sub-band detail slope
  separately for this. The flatten eases only the large waves, whose bent crest facets otherwise go dark, and the detail keeps the foam's
  relief below the geometry (a bump from a lace gradient was rejected).
* **The film's whitewater is the ocean's exact formula** on the same slope rule (`foamSlope` in `terrain_film.fs.glsl`, at the OCEAN's
  normal strength, not the film's normal scale or waviness) with `sunSurfaceRadiance()` as the sun, so the two foams meet in one tone.

## The underside (`OceanParams::cameraUnderwater`)

**`OceanParams::cameraUnderwater`** (`u_ocean_cameraUnderwater`) — set each frame in `pushOceanParams` from `sampleWaterHeight` at the
camera. `ocean.fs.glsl` takes its UNDERSIDE path only while it is set: a back face seen from above is a FOLD (high "Choppiness" overturns
the sheet), and it must shade as the top side, not as the underside with "foam from below".
