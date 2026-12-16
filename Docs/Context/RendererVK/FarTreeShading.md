# Far-tree volume: the march, its light and the apply

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

How the far-tree volume is drawn: the ray march and its lighting (sun, sky light, transmission, snow, faction tint), its cost rules, the max-floor
skip, "Far pixel skip", "Far half res", the composite with fog and clouds, and the hand-over from the voxel trees.

**Code:** `Assets/Shaders/Trees/tree_volume_march.cs.glsl`, `tree_volume_floor_max.cs.glsl`, `tree_volume_upsample.cs.glsl`,
`tree_volume_apply.fs.glsl`, `Sky/cloud_temporal.cs.glsl` (`TREE_TEMPORAL`), `vol_apply.fs`, `cloud_apply.fs`; `TreeVolumePipeline`,
`Renderer::farTreesStart` (`Code/RendererVK/Private/RendererTrees.cpp`); tweaks "Trees/Far ..." (`FarTreeParams`).

**See also:** [FarTrees.md](FarTrees.md) - the volume itself: polar layout, tree floors, storage, records, rocks, the bake and its hand-over
cross-fade. [CloudPasses.md](CloudPasses.md) - the cloud passes it shares. [TreeShading.md](TreeShading.md) - the voxel trees before it.

## The hand-over from the voxel trees

* **It follows the camera's HEIGHT** (`Renderer::farTreesStart`): `sqrt(start² + h²)`, h = the camera's
  height above the ground under it (`setCameraGround`, fed by TerrainStreamer from the terrain sampler; the baked sea
  level while unset) — the 3D distance of a ground tree at horizontal `start`. The tree cull's volume start
  (`u_present_treeVolumeStart`, + overlap) and the march's start both use it, so from the air the hand-over stays at
  horizontal "Far start", where the ring begins (with the 3D `start` alone, the trees vanished under a high camera
  with no volume there). **Tried and dropped:** shrinking the RING with the height instead (`sqrt(start² − h²)`) - it
  spread the log mapping's radial texels and smeared the crowns into stripes, also with an asinh mapping.
* The tree cull gets `u_present_treeVolumeStart` = `farTreesStart()` + "Far overlap": a tree whose CENTRE
  lies past it drops its mesh AND its voxels from MAIN (the shadow billboard stays the shadow caster). Over the overlap
  band both draw while the volume fades in — an overlap, not a seam; the voxel trees switch off at its end (a dithered
  fade-out over the band was tried and removed). A type WITHOUT a far representation (a rock) drops its mesh at the
  same distance (`treeCullMainPiece`); its mesh stays the shadow caster.

## The ray

`vol_apply`'s `fogRay`: `u_rayFromNdc`, from `u_mvp`'s x / y / w rows (**not `u_invMvp`**, whose float32 error re-rolls every
frame — kilometres out it moved the blobs) through this frame's TAA-JITTERED sub-pixel position, as every raster pass samples
(an unjittered ray had TAA un-jitter content that never was jittered); the scene distance from `viewRelFromDepth` at the
jittered uv.

## The march (`tree_volume_march.cs`)

Full res, every pixel: from "Far start" (camera distance; at least the ring's entry, exact circle roots; a vertical ray never
enters) to the scene surface or "Far end", at most "Far max steps".

### Steps

* "Far blob shrink" (0.75, 1/m) comes off the baked extinction, so a blob shrinks toward its dense core.
* Steps of one cell × "Far step scale" (so they grow like the cells) × (r / "Far start") ^ "Far step distance exponent"
  (`farStepScaleAt`; 0.8 / 0.4 - 0 = off: > 0 makes them finer near the start and coarser far out; from the step's radial uv,
  which already holds log(r): one exp2 per step, none at exponent 0), each capped so its VERTICAL travel stays <= "Far height"
  (`layerStepT`: one sample at least through the layer - a steep ray from high up crossed the 30 m layer in ~1 cell of its
  length; a shallow ray never reaches the cap; the max-floor skip and the jump above the layer are not capped, so the empty air
  stays fast).
* The WHOLE ray is shifted by a per-pixel, per-frame fraction of its first step (TAA averages it — jittering only the first
  sample left the rest on a grid sliding with the camera, and the blobs shimmered) - as the FIRST STEP'S LENGTH: the first
  sample stays exactly at "Far start" and covers that partial step (skipping it moved the volume's front edge by up to a step
  per pixel per frame: crowns across the start cut at a random depth - noise, worse with the pixel skip), the height gap above
  the volume's top.
* Ends at transmittance 0.01. Out: in-scatter + transmittance (RGBA16F) and the transmittance-weighted mean distance
  (R16F, m); the temporal variant instead writes log2 distances in `cloud_temporal`'s format (RGBA16F: x = the first
  tree, y = the mean, z = the march limit).

### The fade-in over "Far overlap"

**The volume FADES IN over "Far overlap" ON THE RESULT - of the BAND only:** the ray accumulates two segments split at the fade
end ("Far start" + "Far overlap"), the band fades as a whole by its own weighted mean distance, and the segment behind it
composites under it unfaded (an opaque band skips to the fade end unless it is already fully in). Fading each sample's DENSITY
thinned a blob's front and a half-faded tree read too dark; ONE fade for the whole ray let a band tree's blob fade out the far
trees behind it (a sky-coloured outline along the near trees' silhouettes).

## The light

### Per lit sample

* `albedo / π ×` (the sun × the Henyey-Greenstein phase ("Far forward scatter" 0.35; a rock takes none) × its transmittance
  through the crown (3 taps out to 14 m, × "Far self shadow" 0.5) × the terrain's sun visibility × the cloud shadow
  (`cloudSunTransmittanceBilinear`, binding 11) × the N·L blend + the SKY term below) + `u_ambientColor`.
* The terrain's sun visibility (`terrainSunVisibility`) is taken once per ray at the first hit, from the hit's height above its
  tree floor put on the height MAP's ground there - from the hit itself a crown in a valley started under the map's coarse,
  concave-overshooting surface and lost all sun: black patches along valleys, changing with "Data map range".
* **THE TRANSMISSION** ("Far transmission" 0.35): ADDED to that - the sun × the strength, the same from every side, no N·L (it
  lights the far side), with no self-shadow of the crown, × the terrain / cloud shadow, in the leaves' colour; rocks take none.
* "Far normal strength" (0.7): the sun term toward `max(N·L, 0)` with N = −∇density by forward differences (3 more taps
  per lit step). A crown-scale gradient blended into it was tried and removed: not worth its 3 taps.
* Tried, each dropped (its tweak stood at the value that turns it off): a scale on the baked extinction, on the sun
  term and on the leaf colour; more than one sample through the layer for a steep ray; a sky term darker toward the
  ground; a forward-only phase lobe on the transmission; an interior darkening from 6 density taps around the sample.

### The canopy's colour and sky light

* The leaf colour (linear, as `meanLeafAlbedo` decoded it, or the species' `Color Far`, then x its `Billboard FarAlbedoScale` -
  Procedural [TreeSpecies.md](../Procedural/TreeSpecies.md); LINEAR in an RGBA8 UNORM image) is mixed toward its Rec. 709
  luminance by "Far saturation scale" (0.8; 0 grey .. 1 as baked .. 2).
* The SKY term is the real sky: pi x the cosine-weighted mean radiance of GI's sky map (binding 10, layer GI - the clouds
  included) over 5 taps (the zenith 0.4, a ring 45° down 4 x 0.15: one cloud overhead does not set it alone), baked once per
  frame by the sky-map bake into `SKY_MAP_TREE_SKY_TEXEL` (one `texelFetch` per ray), + the SKY RADIANCE delta light from straight
  up (`u_sky_radiance`, "Sky/Sun/Sky Radiance": the sky map holds only its atmosphere-scattered part, the lit surfaces take the
  direct part through the GI probes' projection - on an upward surface its irradiance is `u_sky_radiance` itself), x "Far ambient"
  (0.7; 1 = physical). The sky map is baked in the GI stage, before "Far trees".

### The snow (`farTreeSnow`, snow.inc.glsl)

See [SnowObjects.md](SnowObjects.md). Once per ray at the first hit the crown's snow cover - the climate's permanent snow or the
pack at the hit's temperature, open sky (catch 1; the site map is never read, so its samplers are aliased to `u_colour`) - packed
as a half with the terrain's sun visibility in ONE register (`firstHit`, `packHalf2x16`: no register for it). Each lit step's
albedo goes toward the fresh snow's by the cover x "Weather/Snow/Leaf snow" (a rock column the full cover), after the faction
tint: the voxel crowns' outside rule, every face up.

### The faction look

The game's faction map ([FactionMap.md](FactionMap.md)): the march tints each lit step's albedo by the map at the
step's world x / z (binding 20, written with the set every frame), so the far trees agree with the tinted mesh tiers. Not baked
into the colour map: the layer changes without a re-bake.

## March cost rules

The march is 64 registers, no spill, every variant - keep it there.

* ONE polar lookup (`polarUv`: atan + log) per step, shared by the cell size, the floor and the primary sample; the
  lighting taps take their uv to FIRST ORDER around the sample's (`polarJ`, d uv / d xz - the taps lie within ~10 m
  of a sample >= ~400 m out, < ~0.1 texel off); a purely vertical tap keeps the sample's column outright
  (`densityAbove`: no lookup, no floor read); the height map only above the layer (the skip) or deeper than half a
  layer under the floor (the break); the phase, the sun / sky factors and the slice height per ray; the pixel-skip
  block loops unrolled with arithmetic schedule / neighbour offsets (arrays indexed at run time sat in local memory).
* **A column WITHOUT a floor** inside the layer takes no sample and steps at least a whole cell: the splat floors
  every footprint plus one ring, so such a column lies 2+ columns from any density and all 4 `densityAtColumns` taps
  would read 0 (exact - **keep the ring if the floor pass changes**). It sits in the step formula and the sample's
  `hasFloor ?` - as a branch of its own it cost the march 8 registers.
* A segment's distance weights are not summed - `sum(T x alpha)` telescopes to `1 - T`, so the weighted mean is
  `distSum / (1 - T)` (an opaque segment normalises its sum before its T is zeroed).
* ONE `marchAt` call site (two inlined copies raise every warp's register count).
* The march's push block is full (128 B).

## The max-floor skip (`tree_volume_floor_max.cs`)

The bake's last step - after the far columns, the last floor writes: the bake's floor (`m_floorBake`) -> the highest floor per
block of `TV_FLOOR_MAX_BLOCK`² (16²) columns (R32F `m_floorBlock`), then that DILATED by one block each way (the angle wraps; past
the ring's ends nothing) into `m_floorMax[back]` (a front / back pair, as the colour map; march binding 12). A column without a
floor counts as `TV_FLOOR_MAX_NONE` - it holds no density.

* In the march, a point higher than its block's value + "Far height" lies above every tree within one block in
  every direction, at least `r x skipReach` away (`min(sin(16 x 2pi / angularRes), 1 - exp(-16 x logSpan /
  radialRes))`: the block's tangential width as a chord, or the inner neighbour block's radial depth), so the ray
  steps that far (a descending ray at most down to that height) before the floor read - only when that beats the
  regular step (`skip > cell`). Exact (it never steps over density).
* The grid is RG32F: y = **AHEAD**, the highest floor of the block's row and every row farther out within
  `TV_FLOOR_AHEAD_SECTORS` (4) blocks each way - a RISING ray above it + "Far height" ENDS. Valid while the ray moves
  outward (`dot(rel, dir.xz) >= 0`: past its closest approach to the bake centre, r only grows) and its polar angle
  cannot leave those sectors: from radius r a straight ray turns by at most asin(d / r), d <= the camera's distance
  from the centre, so the test needs `d < r x sin(4 blocks)`.

## Where the march runs

In the post-scene compute group (`marchPrepare` + `recordMarchPhase`; see "Barriers and overlap" in [Frame.md](Frame.md)) - its
own scope "Far trees" only with "Renderer/Overlap compute" off.

## "Far pixel skip": one marched pixel per block

Off / **1 of 2 (checkerboard), the default** / 1 of 4. It **needs no pass on its own**: one thread per BLOCK - a horizontal pair,
the marched pixel alternating per frame and row, or a 2x2 block, the marched pixel cycling through it over 4 frames - marches ONE
pixel: the first of its schedule whose surface lies FARTHER than "Far start" (a nearer pixel's result is exactly "no trees", so it
is written directly; a block with no far pixel marches nothing). Marching the scheduled pixel blindly left the alpha-tested fringe
of a near crown only leaf-side copies - a bare-sky speckle.

### The latest-march images (`m_latest` / `m_latestDepth`)

Persistent images, bindings 8 / 9: render size, not per slot - a skipped pixel was last marched up to 3 frames ago; only while the plain path skips.
The march writes into them, and COPIES the block's other pixels from them - 1 to 3 frames late under camera motion (no
reprojection).

* That lag, with a coarse step, showed as a "rolling shutter" in the first ~100 m past "Far start" while moving; finer steps
  there ("Far step distance exponent") hide it. Tried and dropped: a reprojected copy (the pixel's trees' distance back through
  `u_reprojClip`, read from last frame's marched pixel there - it did not remove the effect, two more loads per copied pixel), and
  marching every pixel of the blocks near the start (dropped for the exponent).
* A RESTART (the first frame, a resize, a mode change, a frame without the plain skip: `m_lastPlainMarchFrame` /
  `m_lastSkipMode`) clears them to "no trees, distance 0", which fails every copy test.

### The copy must fit THIS frame's surface (`copyFits`)

The TAA jitter moves silhouettes by up to a pixel per frame. With trees (T < 0.999) the surface must lie behind their mean
distance (×0.7); without, not farther than last frame's march reached (×1.5) - so the plain variant stores, for a tree-less pixel,
its march LIMIT as the distance (the scene distance, sky = 65000 m; the composites read the distance only where trees are). The
wide tolerances keep the TAA jitter on grazing terrain from counting as a border.

* **A failed test never marches** (a second march stalls the whole warp - the checkerboard then cost MORE than
  off): trees in front of a nearer surface → "no trees" (exact); a surface farther than that march reached → MORE
  DONORS through the same test: the block's marched pixel (this frame), then the 4 direct neighbours' latest marches,
  and only if none fits the marched pixel anyway. The barrier before the march also orders last frame's
  latest-image writes (and a restart's clear) before this frame's reads.
* Tried and dropped: copying this frame's NEIGHBOUR (a bright outline at every silhouette), marching the pair at
  depth edges (a warp with one edge pixel paid the double march), the previous SLOT as the copy source (one frame
  only).
* Under the temporal path the pass reconstructs instead, and 1 of 4 runs as 1 of 2 (the pass knows the checkerboard
  only).

## "Far half res" and the temporal pass

**The temporal pass runs only with "Far half res"** (off by default; `FarTreeParams::temporalPath`) — **and off costs NOTHING**: the
plain march variant writes the slot's result (R16F linear distance) directly with the original barriers, the temporal images are
freed and the temporal pipelines are compiled only at their first use.

* **On:** the `TREE_TEMPORAL_OUT` march variant writes a raw pair (log2 distances), then `cloud_temporal.cs.glsl`'s
  **`TREE_TEMPORAL` instance** (it also writes the R16F distance the fog apply reads) — the CLOUDS' pass, shared rather than
  copied: no wind, and **NO HISTORY BLEND** (its weight is the constant 0 in that instance: the pass only RECONSTRUCTS the pixels
  the march skipped). A history blend was tried and dropped: the full-res march is stable without it.
* **The scale and the parity:** the march at the temporal images' SCALE (2 = one ray per 2x2 block, its centre, to the block's
  FARTHEST surface) and/or this frame's checker parity only (the dispatch covers half the columns, as `cloud_march`). The temporal
  pass takes the scale, the checkerboard, the far end (the unmarched pixels' limit) and whether to write the R16F distance as push
  constants - the clouds keep their baked / UBO values through the same `TT_*` macros. The march's stored LIMIT is `min(scene
  distance, Far end)`, the rule the pass applies to an unmarched pixel.
* At half res the history colour is a half-res image per slot, and **`tree_volume_upsample.cs`** (`cloud_upsample`'s depth-aware 2x2
  rules, copied) writes the slot's full-res pair, so the three composites read the same images in every mode. A far crown is
  ~1.5 px at 10 km: half res softens it.
* **The scale and the pixel skip are BAKED** (`TREE_MARCH_SCALE` / `TREE_MARCH_SKIP` in the march,
  `TREE_TEMPORAL_SCALE` / `TREE_TEMPORAL_CHECKER` in the temporal pass), so the dead paths and their registers go:
  `prepare()` rebuilds a variant when its define set changes (one GPU drain per toggle; a failed rebuild keeps the
  old one), and `record()` dispatches by the BAKED values (`m_plainBakedSkip`, `m_temporalBakedScale` / `Checker`),
  never by the live settings.

## The apply: with the fog, with the clouds

* **FOG OFF:** without clouds, the "Far trees apply" scene stage: `colour + scene × T`. **With clouds, the cloud
  apply composites the trees itself** (`cloud_apply.fs`, bindings 4 / 5) - the two layers front to back by distance,
  `vol_apply`'s layering without the fog - and the tree stage is skipped (composited separately, clouds between the
  trees and the terrain drew over the trees: the volume writes no depth).
* **FOG ON: the fog apply composites the trees itself** (`vol_apply.fs`, bindings 9 / 10; `u_foliage_farMarched` = it
  marched this frame — the fog apply is a cached secondary, so the flag rides the UBO), at the march's
  transmittance-weighted MEAN DISTANCE (`exp2` of the distances' y): fog laid over the finished trees fogged them at the
  scene depth — the terrain BEHIND them — and they read much hazier than the voxel trees beside them. Trees and clouds
  are two layers composed front to back by distance (the cloud formula per layer).
* The force fields draw after every one of these applies (the last scene stages), so a far tree never covers a bubble.
