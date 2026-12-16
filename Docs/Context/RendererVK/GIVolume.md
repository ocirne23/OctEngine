# The sky map, the GI irradiance volume and the GI lookup

What a shading pass reads for indirect light: the sky map (the lat-long sky for GI misses, reflections and ambient), the
irradiance volume (the probes baked into 3D textures), the sky SH fallback, and `giIrradiance`, the ONE lookup of every lit
shader. Also the forward set's descriptor binding numbers.

**Code:** `Assets/Shaders/GI/gi_sky_map.cs.glsl`, `gi_volume_bake.cs.glsl`, `gi_probe.inc.glsl` (the lookups),
`Assets/Shaders/Sky/atmosphere.inc.glsl` (the sky map's mapping and layer ids);
`Code/RendererVK/Private/Pipeline/GIProbePipeline.cpp` / `Code/RendererVK/Private/Pipeline/GIProbePipeline.ixx`, `StaticMeshGraphicsPipeline`. Tweaks: "GI/Irradiance
volume", "GI/Volume voxels per probe", "GI/Strength".

**See also:** [GI.md](GI.md) (the probes that fill the volume), [Clouds.md](Clouds.md) (the sky clouds composited into the sky
map), [CloudShadows.md](CloudShadows.md) (the cloud dimming of the GI), [Atmosphere.md](Atmosphere.md) (the sky's light).

## The shading lookup (`giIrradiance`, `evalProbeCoverage`)

**ONE shading lookup, `evalProbeCoverage`**, for the probe and the volume path alike (`giLookupCascade` picks the per-cascade
sampler at compile time). **`giIrradiance(worldPos, n)`** wraps it with the sky SH fade — the lit core (`giIndirectOverPiH`),
decals, particles and the fog scatter all call that; only the trace (scales by coverage, no sky) calls `evalProbeCoverage`
itself.

* **It has NO cascade walk**: `giStartCascade` computes c from the Chebyshev focus distance (a normal-free bound, the bias
  taken at its per-axis maximum, so at most one cascade early — then c + 1, which always holds the point for probe dims >=
  16), and returns the biased point and its fade (> 0 implies the stencil fits).
* **At most TWO cascades are sampled: c, and c + 1** as either the blend partner in c's band or the fall-through when c is all
  dead; a dead c does NOT blend on from c + 1 into c + 2. Dead in both, or past the outermost box: coverage 0, and every
  caller uses only its sky fallback.
* `giEvalBounce` uses the same pick and fall-through, with no blend.
* **Every GI consumer multiplies its GI term by `u_rt_giStrength`** (GI strength, 0 with GI or RT off, where the probes and
  the sky SH are stale).

## The sky map (`gi_sky_map.cs.glsl`)

Owned by `GIProbePipeline`, `recordSkyMap` at the top of the cached `recordGlobalIllum` — ahead of the RT toggle — with its
own read→write→read barriers: a 256×128 RGBA16F lat-long array of 4 layers (`SKY_MAP_LAYERS`), GENERAL for life. Mapping +
layer ids live in atmosphere.inc.glsl (`skyMapUV` / `skyMapDir`, `SKY_MAP_LAYER_*`, `SKY_MAP_*_TEXEL`).

**Anything that would call `skyRadiance` or `atmosphereScatterCheap` per pixel samples the map instead.**

### The layers

* layer 0 = `skyRadiance` WITH the volumetric clouds, held only in a `SKY_MAP_GI_WIDTH x HEIGHT` (64×32) corner - the GI miss
  rays and the sky SH. **Read it with `skyMapGISample`, never `textureLod` / `skyMapUV`** (the corner wraps in U by hand);
* layer 1 = `mirrorSkyRadiance` WITH the clouds, full size (the ocean's and the terrain wet film's reflection-ray sky, 12-step
  march + saturation); clouds composited as `inScatter + sky * transmittance` (CloudPipeline's sky clouds, see "The sky
  clouds" in [Clouds.md](Clouds.md));
* layer 2 = per-frame CONSTANTS in single texels (`texelFetch`): `SKY_MAP_CLOUD_AMBIENT_TEXEL` (`skyRadiance` WITHOUT clouds -
  the clouds' own ambient, so they never light themselves through their image), `SKY_MAP_TREE_SKY_TEXEL` (the far trees' sky
  light), `SKY_MAP_GI_ZENITH_TEXEL` (the GI-off sky ambient);
* layer 3 = the CLEAR mirror sky, the bake's own cache: each frame re-marches one texel of every 2x2 block and composites the
  clouds over the cached rest.

### Sky ambient: the sky SH, not a zenith texel

**A single zenith texel is NOT an ambient once clouds are on:** it is the one cloud straight over the camera. The OCEAN
therefore takes its sky light (body in-scatter, whitewater, underside) as the sky SH's hemisphere average
`giEvalSkySH(up) / pi`, and the roughness blur's sky share as `giEvalSkySHH(normalize(R + up)) / pi` (the reflection's side
of the sky; NOT centred on R: a grazing reflection's lobe would be half below the horizon, where the SH holds the dark
ground); the zenith texel is only the GI-off fallback (`u_rt_giStrength` 0, stale SH). The terrain WET FILM does the same
(`terrain_film.fs.glsl`).

## The forward set's binding numbers

| Binding | What |
|---|---|
| **20** | the sky map |
| **21** | the GI irradiance volume |
| **22** | the cloud shadow map |
| **23** | the near grass cascade |
| **24** | the faction map |
| **25** | the voxel hit target |
| **26** | the far voxel trees' records |
| **27** | the smoke's sun optical-depth volume ([Smoke.md](Smoke.md)) |
| **28** | the texture array |

The texture array must stay the set's highest binding, for the variable count - a new binding takes its number and moves it
up: `StaticMeshGraphicsPipeline::TEXTURES_BINDING` and the eleven `u_textures` declarations.

## The GI irradiance volume (`gi_volume_bake.cs.glsl`)

"GI/Irradiance volume", on by default; "GI/Volume voxels per probe" 1–2, default 2 — both in `Globals::settings.gi.grid`.
Per frame, right after the trace (inside the GI toggle), `GIProbePipeline::recordVolumeBake` (`gi_volume_bake.cs.glsl`) bakes
every cascade into 3D images: the probe lattice refined `volumeRes` times per axis, stored TOROIDALLY like the probes (slot =
fine coord & (dims − 1)), so the lookup is REPEAT addressing + hardware trilinear. A voxel = the visibility-weighted blend of
its 8 probes AT THE VOXEL CENTRE (trilinear × backface-dead fade × Chebyshev).

**The price of the volume: the half-Lambert probe-direction weight needs the surface normal and is NOT baked, and the
Chebyshev test runs from the voxel centre — more leaking through geometry thinner than a voxel** (the per-pixel normal bias of
the sample point is kept).

**The two volume tweaks reload through their own listener** (`resizeVolume` + reload): they never re-allocate the probe
buffer, so the traced history survives a volume toggle.

### Formats

* **20 B per voxel, 4 images per cascade** (`RendererVKLayout::GI_VOLUME_FORMATS`): L0 × W in B10G11R11_UFLOAT (PREMULTIPLIED
  by the summed weight, so a pixel's trilinear fetch is a weight-correct blend and a dead voxel adds nothing instead of
  black), the 9 L1 terms as RATIOS to L0 scaled by 1/√3 (for a non-negative radiance every ratio is within ±√3) in 2 ×
  RGBA8_SNORM + the 9th in RGBA16F next to W (fp16, because L0 = fetch / W needs W's precision when it is small) and the sun
  fraction × W (the cloud dimming, see "GI under cloud shadows" ([CloudShadows.md](CloudShadows.md))).
* Low precision is safe because the volume is never accumulated — every bake writes a finished value from the fp32 probe
  history. The price: the ratios filter unweighted, so where L0 changes fast the direction is slightly off, and a dead voxel's
  zero ratio pulls its neighbours' L1 a little toward 0. Default grid: 8 × 32³ voxels, ~5 MB.
* `createVolume` asserts storage + linear-filter support for the formats; B10G11R11 storage needs
  `shaderStorageImageExtendedFormats`, which `Device` enables with every other supported core feature.

### Consumers and descriptors

* **EVERY probe consumer switches with the toggle** (`GI_VOLUME` define; the probe code stays for the off path;
  `GI_VOLUME_TEXTURES_NAME` makes `evalProbeCoverage` read the volume through `giLookupCascade`, 4 filtered fetches per cascade
  instead of 8 probes × 7 vec4 loads): the lit core, the ocean and the terrain's mirror hits (static-mesh set binding 21),
  decals (5), particles (10, vertex), fog scatter (12) and fog apply (5, sky only), and the TRACE's multi-bounce lookup at
  gather hits (13 — the wave stamps are 14, its texture array 15), which reads LAST frame's bake with the baked Chebyshev
  instead of `giEvalBounce`.
* **The sky SH (the out-of-field fallback)** is copied by the bake every frame, before the partial early-out, into one extra
  3×1×1 RGBA16F image at the fixed slot `GI_VOLUME_SKY_IMAGE`; in volume mode `giEvalSkySH` `texelFetch`es it. So in volume
  mode no consumer reads the probe buffer — only the trace, the bake and the probe debug view do.
* Every consumer binds `GiVolumeDescriptors` (GIProbePipeline.ixx): one sampler3D array of `GI_VOLUME_MAX_IMAGES` (8 cascades
  × 4 + the sky), partially bound, written with `fillUpdates` only while the volume exists — so no set layout changes with the
  grid. Images are GENERAL for life, cleared to zero at creation (W = 0 = no data). The bake's barriers cover fragment, vertex
  and compute readers.

### The partial bake and the full bake

**The bake is PARTIAL, on the trace's own decision:** on a wave's regular visit, trace lane 0 writes `u_frameIndex + 1` into
`GI.waveStamps` (one uint per wave = per trace workgroup, trace binding 14, bake binding 6). A voxel re-bakes only when a wave
under its 8-probe stencil carries this frame's stamp (`gi_waveStamp[giWaveWorkgroup(...)]`) or one of those probes is fresh
(`giProbeFresh` on the stencil's two corners — the trace's own test); every other voxel keeps its value.

* The bake never evaluates `giWaveUpdateInterval` itself, so it cannot drift from the schedule. The stamp is written before
  the trace's dead-probe skip, so dead waves re-bake more often than they trace (harmless).
* **A new trace skip condition before the stamp must keep the stamp exact; a fresh-probe change goes through
  `giProbeFresh`.**
* `u_gi_fullBake` = one full bake: `fullBakeDue` asks for it after `createVolume` and when a Chebyshev knob moves (the baked
  value depends on them), held until a frame whose bake ran with it (`markFullBakeDone`, from `noteGiFrameRan`).
* **The trace forces a full bake too** (`GI_SKY_REF_V4.z`) when it moves the sun / sky rescale's reference levels (see "Sun /
  sky rescale" in [GI.md](GI.md)).
