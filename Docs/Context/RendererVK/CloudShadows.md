# Cloud shadows: the cloud shadow map and the GI under it

The shadows that the clouds cast on the ground, the water, the fog, the particles and on themselves: the Beer shadow map (two
cascades, snapshots rendered a tile per frame, the lookup, the low sun), the list of its readers, and how the GI is dimmed
under a cloud.

**Code:** `Assets/Shaders/Sky/cloud_shadow.cs.glsl` (writes), `cloud_shadow.inc.glsl` (reads), `Assets/Shaders/GI/gi_probe.inc.glsl`;
`RendererState::buildUboClouds` + `CloudShadowSnapshot`, `CloudPipeline::ShadowDraw`
(`Code/RendererVK/Private/Pipeline/CloudPipeline.ixx`). Tweaks: "Sky/Clouds/Shadows".

**See also:** [Clouds.md](Clouds.md) (the density model, the defines), [CloudPasses.md](CloudPasses.md) (the clouds'
self-shadow, the fog's shafts), [GI.md](GI.md) (the probes), [SunShadows.md](SunShadows.md) (the sun shadow of geometry).

## The map: layout and cost

A Beer shadow map: `cloud_shadow.cs.glsl` writes, `cloud_shadow.inc.glsl` reads. Two ortho cascades ("Sky/Clouds/Shadows":
"Near cascade (km)" 2, "Far cascade (km)" 40) in ONE 4-layer RGBA16F array (`SHADOW_RESOLUTION` 512, two layers per
cascade: 8 MB; the front ~1 m steps at 2 km, clamped to +-60000, "no cloud" = -60000 - finite: a bilinear fetch across an
infinity can make a NaN), recorded straight into the primary after the pre-scene stages (before GI, fog and the scene).

**Cloud shadows are large and soft: the pass is built to cost little, not to be exact.**

* **Steps per cascade** ("Near steps", "Far steps": 16 each).
* **The map is ONE image, not per frame slot.** It is cleared to "no cloud" at creation and stays bound while the clouds
  are off (`u_clouds_shadowRendered = 0` makes the lookup return 1).
* **The detail:** the near cascade fetches it (its texels show the lumps, and the clouds' own self-shadow reads them); the
  far cascade erodes by the detail's MEAN (`CLOUD_DETAIL_FETCH_MIN`: no curl or detail fetches) - at its texel size the
  detail mip is near that mean. With no erosion at all the far cascade shadows darker and its border shows as a box.

## The map is a horizontal grid fixed to the clouds

A texel is a column of NOISE space (world - the wind) at the main layer's middle, on whole texels (4 m near, 78 m far - on
the ground too, at any sun height). Its LINE runs through that point along the snapshot's sun, through the MAIN layer's
band (not the union shell): x = the along-light coordinate of the first cloud coming from the sun (0 at the grid point), y =
the mean extinction to the last cloud, z = the whole optical depth. A receiver's optical depth is
`min(y * max(x - a, 0), z)`, so ONE fetch serves the ground, a mountain or fog froxel inside a cloud, and the clouds' own
samples.

* **Every snapshot samples the SAME columns of the cloud field**, so a swap changes only what really changed (the clouds'
  shape, the sun's tilt of the lines). A grid on a plane across the sun, centred on the camera without a snap, was a new
  sampling of the clouds in every snapshot: with 78 m texels the far shadows shifted at each swap.
* The map drifts with the wind by itself: a tile is rendered where its columns lie NOW (the push block's centre), and the
  lookup takes the wind out of a point's place. No time is frozen: tiles rendered many frames apart fit, because the clouds
  only move in noise space by the detail's vertical drift (metres over a snapshot's life).

## Snapshots, a tile per frame

`RendererState::buildUboClouds`, `CloudShadowSnapshot`. The consumers read a cascade's FRONT snapshot; its BACK one is
rendered ONE TILE per frame (`CloudPipeline::ShadowDraw`) in the cascade's other layer, and becomes the front with its last
tile - the pass runs ahead of every reader, so the swap is in the same frame. A map is 4^split tiles: "Near update split"
(default 1/16: 128 x 128 texels a frame), "Far update split" (default 1/64: 64 x 64), up to 1/256.

**The cost is small and the same every frame, whatever moves** - the sun cycle included. A whole map in one frame happens
only for the first snapshot (also after a sunrise), a changed extent, and a camera that left the front (below).

* **The snapshot's own frame rides the push block** (where the map lies now, its sun, the texel size): the UBO holds the
  FRONT's lookup and today's sun.
* **A TILE, not an interleaved pattern:** a workgroup's threads are neighbours, so over clear sky all of them leave the
  density at its coverage test (most of the map at a low coverage) and in a cloud's core all end at the opaque test
  (`odOpaque`, a transmittance of e^-10). Interleaved texels were hundreds of metres apart: every warp paid for its one
  cloudy column. The snapshots make the order invisible.
* **Tried and replaced: one buffer with a frozen centre** (1/N of the texels a frame, interleaved, in the map the consumers
  read). Every change of the mapping rendered the whole cascade at once - a re-centre, and ANY change of the sun: with the
  sun cycle on that was both whole cascades in every frame.

## The lookup

### Three planes per cascade

Over a point p relative to the centre view's camera (`cloudShadowUV` / `cloudShadowAlong`; the CPU builds them in double,
so none of this costs a shader anything):

* `u_clouds_shadowU` / `V`: the map's uv = `dot(p, xyz) + w` - the grid point where **TODAY's sun ray** from p meets the
  layer's middle (p.xz + the sun's slope x p's depth below the middle), the wind taken out; w = the CAMERA's own uv. So the
  shadows follow the wind and the sun every frame, between snapshots too - on the ground and inside the clouds alike (a
  point at the layer's height gets no shift). Exact for a thin layer;
* `u_clouds_shadowA`: the along-light coordinate = p's height over the middle along the SNAPSHOT's sun.

### The window is around the camera, not the map

`u_clouds_shadowWindow`: x = the front's layer, y = the window's half size, z = 1 / its fade band; the weight is over the
distance from the camera's own uv. The map is larger than the window by a MARGIN (150 m + 2 % of the extent, at most 20 %:
near 190 m, far 950 m), and the camera moves inside it. A window at the map's border moved in a step at every swap - the
border between the sharp near cascade and the coarse far one snapped while flying.

* **A new snapshot is centred AHEAD of the camera**: the camera's place in the map (its sun ray's point at the layer's
  middle) + its speed there x 1.5 build times, at most the margin. The speed is the map place's own (the camera, the wind,
  the sun), not `m_cameraVelocity` (that one is 0 above 200 m/s).
* With half the window off the map (a teleport, or faster than the margin allows: about 1400 m/s near at 60 fps) the front
  is rendered whole at once; until then the weight also fades at the map's own border.

### Far cascade filter, and which function to call

**THE FAR CASCADE IS FILTERED ON THE RESULT** (`cloudShadowFarODFiltered`): its texels are tens of metres, and the OD is
non-linear in the stored terms, so the sampler's bilinear blend of (x, y, z) stays blocky. Instead it `texelFetch`es the 2x2
texels, computes each one's transmittance and blends those bilinearly (PCF-style), then returns `-log(T)`.

**"Far softness"** (`u_clouds_shadowFarSoftness`, texels) jitters the lookup per pixel and frame (a world-anchored hash:
vertex-stage consumers have no gl_FragCoord); TAA and the fog's temporal blend average it into a penumbra. The near cascade
keeps its one hardware-bilinear fetch.

* **Only SURFACES take the filter** (`cloudSunTransmittance`: lit core, terrain, ocean, film, decals).
* **`cloudSunTransmittanceBilinear`** (the far cascade's one bilinear fetch) serves what already averages over space and
  time: the fog froxels + shaft haze, the far field's jittered taps, the clouds' air term and particles.

### Past the far cascade, and the low sun

* Past the far cascade the transmittance fades to a rough mean from the coverage (`u_clouds_shadowMeanTransmittance`).
* **LOW SUN** ("Shadows/Low sun average start / end (deg)", 15 / 3): the transmittance also blends to that mean by
  `u_clouds_shadowLowSunAverage` = 1 - smoothstep over the sun's elevation (live; `cloudShadowLowSunMix`), and fully
  averaged the map is not read. A cloud's shadow lies height / tan(elevation) away (~17 km at 5 degrees for a 1.5 km cloud),
  so a slowly moving low sun (the sun cycle) swept the shadows across the world: fast flicker. The clouds' own lighting
  (`cloud_raymarch`) has its own hand-over to the sun march ("Self-shadow map min sun (deg)", see the sun march in
  [CloudPasses.md](CloudPasses.md)).

## Consumers and their bindings

They multiply their sun term by the cloud transmittance (each includer sets `CLOUD_SHADOW_BINDING`): the lit core (lit,
masked, transparent, terrain; forward set binding 22), the ocean (22; `sunTint`, so glint, body, foam and SSS), the terrain
wet film, the fog scatter (13 — the shafts through cloud gaps), the fog apply (8), LIT particles (draw set 11, vertex
stage), LIT decals (6), the far-tree volume march (11), the aerial LUT (2), the sky clouds (3) and the cloud march's
self-shadow (9; outside the map it falls back to the sun march).

**The wet film** has its own `sunTint` copy (in-scatter, reflection fog, mirror hits) AND its own sun visibility tap in
main, `g_sunVisSurface` -> `sunSurfaceRadiance()` (glint, whitewater, the bubble cloud). **`g_sunVisSurface` already HOLDS
the cloud and the eclipse, so never multiply it by `sunTint`**: that squares the cloud shadow. The tap sits at the WATER
SURFACE (`in_pos`, up normal), not the ground under it (`TERRAIN_LIT_POS`).

## GI under cloud shadows

**Dimmed at the LOOKUP, not in the trace.** The trace's gather-hit sun has NO cloud shadow (the trace does not bind the
map): cloud-shadowed hits made each probe lag a moving cloud shadow by its update interval, so the GI flashed under
shadows.

* Every probe keeps its **sun DC luminance** (probe vec4 `[6].x`, `GI_SUN_V4`): the direct sun at gather hits + the sun
  share of the multi-bounce + the sunlit-ground term `skyGroundSun` of every DOWNWARD MISS (left out, random downward
  misses added undimmed sun under a cloud shadow - probe flashes at shadow borders) + its "Ground Horizon" share w on the
  UPWARD misses, blended at the SH's alpha.
* **A MISS IS THE SKY SH's RADIANCE** (`giSkySHRadiance`), not the sky map: a probe in open space then gathers exactly what
  the out-of-field fallback (`giEvalSkySHCloud`) evaluates, cloud dimming included. The miss's sun part is the STEP (G
  below, w G above), not its L1 form (negative toward the zenith for w < 0.2): only the sun's DC is kept, and both have the
  same. Volume mode reads last frame's sky SH (the bake's copy); probe mode reads the slot this dispatch rewrites.
* The bake stores the **sun fraction s × W** in the tail image's `.b` (RGBA16F), and **each cascade lookup turns it into the
  sun's SHARE AT THE NORMAL** (`giSunShare`): a probe keeps only the sun's DC, so its direction is MODELLED - the sunlit
  ground at the gather hits, light from the lower hemisphere, whose L1 irradiance is its DC term × (1 − n·up). One DC
  fraction for every normal over-dimmed up-facing ground. Sun from ABOVE (the "Ground Horizon" share of the upward misses,
  a sunlit wall overhead) is outside the model.
* `giIrradiance` returns `E × (1 − share (1 − T))` with `T = cloudSunTransmittanceSoft` — the FAR cascade only (one bilinear
  fetch): the bounce comes from tens of metres around, so the soft value fits. Indoors s ≈ 0, so a roof is not dimmed by the
  cloud above it.
* `evalProbeCoverage` stays UNDIMMED (it returns s as well): the trace's multi-bounce needs the undimmed value.
* **The dimming compiles in only when the includer has `cloud_shadow.inc.glsl` BEFORE `gi_probe.inc.glsl` and
  `CLOUD_SHADOWS` is set.**
* s is the DC fraction (not per direction) and one scalar for RGB: the warm sun bounce and the blue sky part are dimmed
  alike. It adds no registers or local memory to the pipelines that use it.
