# The terrain-data map and `HeightMapBaker`

> Part of the Procedural documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

The camera-centred bake of height, water level, climate and fog that the GPU and the CPU read (two cascades), the baker that makes it
(quick pass, cancellation, the ocean-reach rule, the flow directions), the baked splat textures and the "Terrain/Water" tweak list.

**Code:** `Code/Procedural/Private/HeightMapBaker.ixx` (`HeightMapBaker`, `BakedTerrainData`, `packTerrainDataGpu`, `applyWaterReach`,
`applyFlowField`), `Code/Procedural/Private/TerrainStreamer.ixx` / `Code/Procedural/Private/TerrainStreamer.cpp` (the hand-over, `updateTerrainTextures`, `kickTexBake`), `Code/Procedural/Private/SnowRelief.ixx` / `Code/Procedural/Private/SnowRelief.cpp`. Shader
side: `Assets/Shaders/Terrain/terrain_height.inc.glsl`. Tweaks: "Terrain" ("Data map ...", "Ocean reach ..."), "Terrain/Textures",
"Terrain/Water".

**See also:** [TerrainStreamer.md](TerrainStreamer.md) (who owns and hands out the map: `activeTerrainData()`, `activeWaterReach()`),
[CONTEXT.md](CONTEXT.md) (climate encoding, `ESampleDetail`, the lapse rate), [TerrainMaterial.md](../RendererVK/TerrainMaterial.md) (the splat
shading), [TerrainWetness.md](../RendererVK/TerrainWetness.md) (the wetness clipmap).

## The terrain-data map

Baked around the camera and shipped to the GPU through `Renderer::setTerrainDataMap` - a PAIR of images (RendererVK `BakedWorldMap`): the bake is
copied into the inactive one and goes live, with its new centre, at the next frame's UBO (built in the begin-frame job, before the upload).
Tried: ONE image - every re-centre showed one frame of the new texels under the old centre (a flicker of the biome borders).

Consumed by fog terrain-follow, ocean depth/level (GPU through `terrain_height.inc.glsl` plus the CPU copy), terrain colouring and the terrain
sun march.

### The two cascades and their ranges

**Two cascades**, "Data map range (m)" (4096) near, "Data map far range (m)" (8192) far, same texel count (1024², `TERRAIN_DATA_RES`). The far
range is a FLOOR: it is raised to cover the mesh ring, and then rounded up to a whole number of near ranges (102.4 km at the defaults: 4 m near
and 100 m far texels).

> **THE FAR RANGE IS THE RING'S BOUND FOR THE SETTINGS, NEVER THIS FRAME'S WANTED SET** (`(R + 2^ringLodAt(R) + 1)` chunks each way). A leaf
> touching the ring sticks out past it by up to its own span (64 chunks at Max LOD 6), and how far changes with every chunk the camera crosses. A
> range that followed the wanted set changed about every second in fast flight: each change gave a new far texel size and lattice, so the far
> climate was re-sampled at new points and every distant biome border shifted. **The far texel is a whole number of near texels**, so the shared
> centre (snapped to the far lattice) is on the near lattice too: a re-bake re-samples the same world points in BOTH cascades.

> **THE TWO CASCADES ARE TWO DIFFERENT SURFACES.** The near one is the mesh's own field (Full detail, 4 m texels). The far one is the generator's
> COARSE stage (one coarse pixel = 256 x "Meters per pixel" = 1.28 km at the defaults): no shoreline, river or peak of the mesh is in it. It
> serves what is km-scale (the fog, the climate, the far sun march, the waves' depth). **A consumer that needs the DRAWN ground scales its use by
> `terrainNearWeight`** (`terrain_height.inc.glsl`): the ocean's edge fade and land cull, the lakes' edge fade. The near cascade's edge is 700 m to
> 2.7 km from the camera (the map re-centres after a drift of range / 4).

### The two forms: CPU copy and GPU block

**The bake job writes TWO forms:**

* **The CPU copy** (`BakedTerrainData`, 32 MB): RGBA32F, cascade-major - the ocean's buoyancy and wind votes, `surfaceHeightAt`, the game's
  ground. Its channels:

  | CPU channel | Contents |
  |---|---|
  | R | terrain height (world Y) |
  | G | water surface level |
  | B | 4×8 packed bits — fog thickness, flow direction (bits 8–15), sea-level temperature, humidity. **Bit-cast, never float arithmetic** (some packs are NaN bit patterns) |
  | A | macro altitude |

* **The GPU block** (`packTerrainDataGpu`, `HeightMapBaker.ixx`; `terrain_height.inc.glsl` mirrors it): RGBA16 UNORM, THREE layers - near (height,
  water level, fog thickness, macro altitude), far (the same), climate (near sea-level temperature + humidity, far temperature + humidity). 24 MB
  per image, 48 MB for the pair, a 24 MB claim in the staging ring per bake.
  * **The heights and the altitude map through the cascade's OWN range** (min .. max of the bake; the decode `(near lo, near scale, far lo, far
    scale)` rides the flip into `u_terrain_mapDecode`), so 16 bits are ~3 cm steps near and ~15 cm far.
  * Every channel is a plain number: the hardware filters all of them (one climate fetch per cascade, where the bit-cast pack took four
    `texelFetch`es).
  * **The flow bits are not in it**: no shader reads them.
  * Tried as fp16 instead of a range: fp16 has 2 m steps at 2-4 km of altitude, and the snow's and the wetness's 1 m gradients read that as slope
    noise on exactly the mountains where the snow lies.

## `HeightMapBaker`

The async snapshot bake driver: **ONE Low job in flight** (JobCounter-polled), re-baking on camera drift past range/4 or a config change —
**configs carry `operator==` so tweaks stay live**.

* **Two passes for a NEW sampler.** The near cascade at Full detail is every full-detail tile under the near range — at 4 km and sub-metre mpp
  ~1000 V3 tiles, ~1.5 s each cold, serialised on the one inference lock — and the map ships all-or-nothing. A sampler the baker has not shipped
  yet (first map, reseed, config rebuild) therefore gets a **quick pass first — both cascades at Coarse detail, seconds** — then a Full-near
  re-bake at the same centre replaces it. Coarse and Full share the fitted climate baseline, so the textures land with the quick pass; only the
  near heights refine later. A drift or rule change on a known sampler goes straight to Full (its tiles are what the mesh streamed).
* **A bake whose inputs go stale while it runs is cancelled** (an atomic checked between 16-row bands of `sampleGrid`, so at most one band of tile
  fetches is wasted), and teardown cancels before it waits.
* **Centres snap to the COARSEST cascade's texel lattice**, so no cascade's features ever swim as the camera moves.
* **The water-level channel bakes EXACTLY what the sampler reports** (no land-burial dive): the ocean clipmap's coarse outer rings vertex-sample
  it, and a triangle bridging a flat water texel to a sunk land texel sags the far sea.

### `applyWaterReach`: where the ocean can reach

> **"Sea level everywhere is a lie the ocean believes."** A generator that models no lakes (V3) reports the ocean's level at EVERY point on the
> planet, so every scrap of terrain within a metre of it — an inland hollow, a river flat — reads as shoreline and the ocean runs swash up it.

**The swash already has the right gate**: it fades where the baked water level departs from sea level, which is how landlocked water is meant to be
excluded. **So the fix is not a new rule, it is telling the truth** — a chamfer distance-to-ocean pass sinks the baked water level under any ground
the ocean cannot reach ("Ocean reach (m)", "Ocean reach feather (m)", "Ocean reach drop (m)", "Ocean swash depth"), and the existing gate does the
rest. The terrain shader's beach overlay keys on the same field, so inland sand goes with it.

* **"Can reach" is a DISTANCE question, and the bake is the only place it is cheap**: it owns the whole camera-centred height grid, so one chamfer
  pass gives every texel its distance to real ocean in world metres. A per-point generator query would have to search its own field per sample, and
  the Coarse level has no fine elevation to search at all.
* **It applies to SUBMERGED ground as much as dry land.** A plateau at −0.05 m is under water by definition, so a land-only rule could never drain
  one — and those are exactly what V3 produces, kilometres of sea-level film with no ocean in reach. The clipmap rides the baked level, so sinking
  it here **actually removes the water** rather than merely muting its swash.
* **A real shelving bay is kept wet by the RADIUS**: its apron is too shallow to seed itself, but it sits close to water that does. A radius shorter
  than the apron makes the sea retreat off it.
* **LAKES are never touched** — a lake's surface already differs from sea level.
* **On a COARSE cascade** (the far one, and both in the quick pass) the texels are ~100 m, so with the 4 m radius every texel that is not a seed
  (coarse depth under "Ocean swash depth") takes the full drop. This agrees with the near rule on a gentle shelf, which the near rule also drains
  past radius + feather of deep water; it is wrong only where the coarse stage's "deep water" line is off the mesh's (up to a coarse pixel, 256 x
  "Meters per pixel"). Tried and dropped: a wider radius on a coarse cascade (one coarse pixel) - every distant shallow shelf then held water that
  the near cascade drains.

### `applyFlowField`: the flow directions

The 8-bit per-texel flow direction: **toward land through the surf zone, downhill elsewhere**, eased back into the offshore `windAngle` the app
pushes in each frame (`setFlowWindAngle`).

**It runs AFTER `applyWaterReach` on purpose** — reach decides what is water at all. Baked into both maps' flow bits, and handed out through
`activeFlowField()` so the ocean's shore map bakes the SAME directions: otherwise the wave travel direction would turn where one map hands over to
the other.

## The baked splat textures (`Assets/Local/TerrainTex`)

The streamer also bakes the splat textures, PACKED into THREE per set (one texture fetch fewer per splat layer than the four sources):

| File | Contents |
|---|---|
| `diffr` (BC3) | albedo + ROUGHNESS in the alpha (the ARM's G; floored to >= 3/255 in every mip - **the splat shader relies on it**, no GPU floor). The floor is in the file name, `<stem>_diffr_f3.dds`, so a change re-bakes, and a bake deletes the unfloored `<stem>_diffr.dds` |
| `nor` (BC5) | the normal |
| `hao` (BC5) | HEIGHT (the `disp` source's R, 0.5 = flat without one) + AO (the ARM's R). The height is the terrain relief's input: the parallax + height blend in "Terrain/Textures", the displacement in "Terrain/Tessellation"; see [RendererVK Terrain.md](../RendererVK/Terrain.md) and [TerrainMaterial.md](../RendererVK/TerrainMaterial.md) |

* A set's `heightScale` (`TerrainTexSource`, default 1) scales its baked height about 0.5 - the relief of that set alone (Moss002: 0.25); the scale
  is part of the file name (`<stem>_hao_h25.dds`), so a change re-bakes.
* The hao keeps at most 1024 texels per axis (`TERRAIN_HAO_MAX_SIZE`; the 2k sources lose their top mip, `TextureConvert::convertChannelsToDds`'s
  `maxSize`): 4 MB of VRAM less per set, and the cap is in the name too (`<stem>_hao_h25_s1024.dds`; a bake deletes the uncapped file). Every
  terrain hao fetch (`texture` / `textureGrad`) takes its LOD from the texture's own size, so the smaller map needs no shader change; a fetch at a
  FIXED LOD (the ocean's seabed `textureLod`) would read it one level blurrier.
* The ARM's metalness is dropped (terrain is never metallic). A packed output is stale when EITHER of its sources is newer.
* **The SNOW set is generated, not a photo**: `SnowRelief::ensureSources` writes its PNG sources into `Local/TerrainTex/Gen/` at the start of the
  bake (once; see The look in [SnowLook.md](../RendererVK/SnowLook.md)), and its entry has `noArm` (no ARM source: the diffr alpha a constant 153,
  the hao AO 255 - the shaders take the snow state's roughness).
* Compressed to `Assets/Local/TerrainTex` — a background job kicked ONCE, at startup while the terrain is enabled or from `updateTerrainTextures`
  when it is enabled later (`kickTexBake`; a disabled terrain never reads the source image sets); **the TERRAIN shader falls back to flat colours
  until that bake finishes.**
* Each entry's climate box registers with its textures (`TerrainSplatMaterial::climate`: temperature as t01, precipitation in mm/yr); the renderer
  divides the precipitation by the live "Terrain/V3/Precip for full humidity" (`buildUboTerrain`).
* Each GROUND entry also carries a `.grass` amount (0..1, `TerrainSplatMaterial::grass`): the grass grows where the splat draws that texture, by
  that amount ("Procedural grass", [Grass.md](../RendererVK/Grass.md)).

## The "Terrain/Water" tweaks

The streamer also registers the **"Terrain/Water" tweaks** - ONE wetness field (rain, the ocean's swash, submersion) driving ONE water surface:

* the field: texel size, update rate, diffusion, rain, dry time + temperature sensitivity, wet-in, slope drain;
* the surface: fill start / full / curve = how far the wetness fills the splat relief, the film max slope + slope fade that sink it on slopes, the
  film flow speed + min slope + cycle (ripples running downhill), edge fade;
* the hand-over to the ocean: ocean blend = the film fading into the ocean's water, ocean edge fade = the ocean blending out at its edge over the
  film;
* the look: waviness, normal scale, wind ripples, water (film) / wet ground / underwater ground roughness, wet darkening, darkening / roughness
  thresholds, wet normal scale, glint size / coverage / roughness, the drying pattern = dry islands from a world fBm: strength, darkening /
  roughness edge, size, relief share, contrast.

**The renderer reads them straight from `Globals::settings.terrain`**; the streamer pushes only `setTerrainCragScale` (V3's world scale) from
`updateTerrainTextures`. The clipmap itself - swash injection, decay, the toroidal window - is the renderer's (`TerrainWetnessPipeline`; see Terrain
surface water in [TerrainWetness.md](../RendererVK/TerrainWetness.md)).
