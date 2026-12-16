# TerrainGenV3 — the diffusion generator

> Part of the Procedural documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

Where the terrain's heights and climate come from: the ONNX diffusion models, the tile caches (RAM and disk), model loading and the cache-only
state, the seed's world origin, the playable area's bounds and pre-generation, the lobby preview, the world scale, the crag detail noise and the
regional fog.

**Code:** `Code/Procedural/Private/Diffusion/` (`GeneratorV3`, `WorldPipeline`, `InfiniteTensor`, `Onnx`, `Laplacian`, `Scheduler`, `SyntheticMap`,
`ModelAssets`, `Rng`, `Tensor`, `Json`), `Code/Procedural/Private/Noise.ixx` / `Code/Procedural/Private/Noise.cpp`,
`Code/Procedural/Private/TerrainPreview.ixx` (`TerrainPreview`, `TerrainSeeder`). Tweaks: "Terrain" and "Terrain/V3" (`Settings.Terrain`).

**See also:** [CONTEXT.md](CONTEXT.md) (`ITerrainSampler`, `ESampleDetail`, climate encoding), [TerrainStreamer.md](TerrainStreamer.md) (the mesh
made from it), [RiverSampler.md](RiverSampler.md) (the wrapper that carves the rivers in).

## The generator: tiles, the inference lock, model loading

`:GeneratorV3`, `Code/Procedural/Private/Diffusion/`. An ONNX Runtime + DirectML pipeline behind `ITerrainSampler`. On Linux it runs
on CUDA with smaller batches and its own runtime lifetime: "Diffusion terrain on CUDA" and "Global teardown" in
[`Docs/Context/Linux/CONTEXT.md`](../Linux/CONTEXT.md).

**Why the class looks the way it does:** an `ITerrainSampler` looks like a pure function of (x, z),
but this one generates **256×256-pixel TILES through three ONNX models.**

* **Sampling a point means bilinearly reading a resident tile.** A miss BLOCKS the caller while the
  tile is generated — **~1.5 s cold, ~0 once resident.**
* **All inference is serialized onto one lock.** *Required, not a convenience*: the tile store is not
  thread-safe, and the sampler is called from the terrain streamer's pumps, the tree record pumps, the collider AND
  the height-map baker. The lock is a fiber-parking `JobMutex` (`m_pipelineMutex`,
  `Code/Procedural/Private/Diffusion/GeneratorV3.cpp:769`) so a ~1.5 s cold-tile wait
  parks a FIBER rather than a pooled worker, and concurrent requesters of one tile park on its `JobEvent`.
  **The lock covers ONLY the pipeline call** (`get` / `getCoarseSlice`, plus reading the seed and
  precision it ran with): the plane assembly, the sea-level baseline recovery, the coarse lapse
  regression and the quantised zstd disk write are the tile's own CPU work and run UNLOCKED, so the
  next tile's dispatches start while they run instead of the GPU idling through every tile's tail.
* **The 2.28 GB of models load once per process and are RESEEDED, never reloaded.** So constructing a
  `TerrainGenV3` is cheap and a tweak rebuild costs nothing unless the seed actually moved. The load is
  DEFERRED until "Terrain/Enabled" — `rebuildMaps` early-outs disabled without constructing the
  generator, **and constructing it is the only load kick.** Disabling the terrain does not unload the models; only
  `unloadModels()` does (below).
* **`isReady()` is a real state.** Until the models are loaded it is false and the generator must not build
  geometry — **it would bake a flat world into the chunk cache.** TerrainStreamer polls it and rebuilds once it flips.

## The three stages and their tuning

`WorldPipeline.cpp`: **coarse** (64x64 tiles, stride 48, 20-step DPM-Solver++ via `EDMScheduler`, `Scheduler.ixx`), **latent** (64x64 tiles,
stride 32, 2 flow-matching steps) and **decoder** (256x256 tiles, stride 224, 1 step). The coarse map conditions the latent stage, the latent
stage conditions the decoder. The conditioning sketch is `SyntheticMapFactory` (`SyntheticMap.ixx`).

* Elevation is a Laplacian pair: the low band from latent channel 4 plus the decoder's high-frequency residual. `laplacianDenoise` (`Laplacian.ixx`)
  re-derives the low band from the decoded surface.
* **The latent tile stride must be `LATENT_TILE_SIZE / 2`.** Any other value silently inverts the terrain. Measured on a 3017..5708 m all-land region:
  stride 16 gives -128..1661 m (93 % land), stride 32 gives 3017..5708 m, stride 48 gives -4494..-4263 m (0 % land), stride 64 gives -4483..-3892 m.
  The overlapping windows still agree to 7 cm, so a tile-to-tile check passes. Only an absolute check against the coarse stage catches it.
* **The decoder stride (224) is a real cost dial.** 192 -> 224 cut the decoder from 401 to 347 ms and total inference from ~1300 to ~1156 ms (the
  latent stage gives back part, since wider tiles need more edge tiles). 240 and 256 gave nothing more; 224 matches the reference within ~0.1 %.
  The redundancy is 1.14x: the decoder draws the visible detail, and a too-thin blend shows as a seam that no range check detects.
* **Batch sizes (DirectML):** base 43.7 / 32.9 / 21.9 ms per item at batch 1 / 4 / 8; coarse 6.1 / 4.9 / 3.3 ms. The decoder is compute-bound and
  gets worse batched (48.8 / 59.7 / 51.9 ms), so it stays unbatched. Batch 16 and 32 cut dispatches 4x and left base time flat: the pipeline is not
  dispatch-bound. CUDA (Linux) uses batch 2 because the renderer shares the VRAM.
* The RNG (`Rng.ixx`), the window math (`Tensor.ixx`, `InfiniteTensor.ixx`) and the sampler reproduce the reference Python pipeline's arithmetic,
  float/double widths included (`/fp:precise` in the `.cpp` files). Changing any of it changes the world for every seed.

### The macro surface (`computeCoarseSurface`)

`outMacro` is the COARSE stage's surface, not the latent low band. The far terrain-data cascade (`ESampleDetail::Coarse`) runs the coarse stage
alone (~249x cheaper) and has no low band, so both cascades must measure relief against the same surface. When the near cascade used the low band,
the same mountain was measured against two surfaces: mean crag 19.5 m near vs 427.7 m far at 30 m/px, and peaks went bare on approach.
The cost: the macro is a 7.68 km surface, so high ground flatter than one coarse pixel reads as craggy.

## The tile caches (RAM and disk)

Tiles cache to disk under `Assets/Local/Diffusion/<seed>/` (zstd), and in an LRU in RAM: "Terrain/V3/Resident tiles"
(64 by default; a full tile is ~1.1 MB there - four float planes of 258²). The working set is small because the tree
chunks follow the terrain nodes (see "World records" in [TreeWorld.md](TreeWorld.md)). "Terrain/V3/Log tile stats" logs the
RAM cache's hits, disk loads and generations (`TerrainGenV3::tileStats`): far more misses than distinct tiles = the
budget is under the working set.

Each plane is quantized over its own [min, max], delta-coded (16-bit planes byte-split: all low bytes, then all high bytes) and
zstd'd at level 9; a stored plane wins when zstd cannot beat it. `elev` and `macro` are 16-bit (geometry); `tempSea` and `precip` are
8-bit (the rest of the engine already encodes them at 8 bits). The header holds magic, version, seed, ti, tj and width. **`decodePlane` is the ONE dequantization** (AVX2: the running sum and
an explicit FMA, 16 values per step): the loader decodes through it, and the writer's in-place roundtrip decodes its own
bytes through it, so RAM and disk hold bit-identical tiles (the crack-free chunk borders rest on that).

**A failed inference never reaches a cache.** A stage function returns an EMPTY tensor for a window whose model run
failed (out of memory, say); `InfiniteTensor` does not cache it, nor a window of the next stage whose input slice
misses it (`getSlice` leaves the failed window out; the dependent window then counts as failed too), and the request
that saw the failure reports it
(`WorldPipeline::get` / `getCoarseSlice` return false), so neither the full tile nor the coarse tile is kept or saved.
The next request computes the window again. Caching a failed window as zeros would let a LATER tile that reads it be
saved as real terrain, with no failure reported.

## World origin

`TerrainConfigV3::originX/Z` (the streamer's `Terrain/Origin X (m)` / `Origin Z (m)` tweaks): where
in the seed's model-space world the engine's (0, 0) sits. **Applied at the ONE world → lattice mapping
every sample goes through** (`TileBlock::latticeX/Z`), so point queries and grid fills place the world
identically; the detail and climate noise stay in engine coordinates on purpose (seeded noise, not
model data). The tile caches are keyed in model space and never see it, so moving the origin
regenerates chunks and bakes but no tile already on disk. The lobby's "Seed world" pick sets it
through overrides.

## `TerrainPreview` — the lobby's world overview

`:TerrainPreview`, owned by the App's `Session` (a stack local in main), not a global; its dtor cancels and joins the bake before the job system goes. `request(seed,
mpp)` constructs a `TerrainGenV3` for the seed (which kicks the model load and RESEEDS the shared
runtime — **so the session disables a live world of another seed first**) and, once ready, runs
ONE Low job that `sampleGrid`s a **256² grid at `ESampleDetail::Coarse`, one texel per coarse pixel**
(`nativePerCoarsePixel() × metersPerPixel` world metres — 33 km across at the clamped 0.5 m/px, 1,970 km
at 30), in 32-row bands so a cancel lands within one band's tile fetches, then colours it (sea by
depth, land by humidity / altitude / temperature, a hillshade, a one-texel coastline; the coarse river network on top,
see [Rivers.md](Rivers.md)) into an immutable RGBA8 `Image` shared by pointer. `worldOffsetAt(u, v)` maps a pick on
the image to the origin offset that puts the spot at (0, 0).

## Generated bounds and the cache-only state

### Generated bounds (`setGeneratedBounds`)

`TerrainConfigV3::bounded` + `boundsMin/Max` (engine metres; the streamer's `setGeneratedBounds`, set
by the session to the seeder's tile-aligned coverage): **inside a bounded generator a FULL tile is
only fetched inside the rect** — `resolveBlock` leaves the slot null past it — **and every sample that
lands on a null slot falls back to the COARSE stage** (`sampleField`, and `sampleGrid` resolves the
coarse block once per grid). So the terrain-data bake's Full near cascade, the collider and the
tree records cost nothing past the playable area, and the streamer's wanted set skips nodes that do not
touch it. Without bounds even a small playable area pulls hundreds of tiles (the chunk ring plus the near cascade).

### The cache-only state (`unloadModels`, "Terrain/Load models")

`TerrainGenV3::unloadModels()` drops the ONNX sessions and enters the **cache-only** state: `isReady()`
(= "sampling is valid") stays true, `modelsLoaded()` (= "inference is possible") is false, a cache
miss is a null tile (coarse fallback, else sea level), and the next `TerrainGenV3` construction
reloads — through the normal not-ready → ready handover. The session unloads at a seeded match's
Start.

**"Terrain/Load models"** (off by default) is the same state as a SWITCH:
`TerrainGenV3::setModelLoadingEnabled`, applied at the top of `rebuildMaps` before any construction.
Off: models already up are unloaded, and `beginLoad` enters cache-only instead of starting the loader,
so the terrain runs entirely on the `.tile` files already under `Local/Diffusion/<seed>/`. `setPrecision`
in cache-only only switches the cache folder (and clears the RAM caches) — it never reloads. The
preview and the seeder gate on `canGenerate()`: the models are up, or loading is off and the caches
serve (a preview then shows only coarse tiles generated before). **A tile missing from disk is retried
from disk on every fetch** — cheap per call, but a camera flying far past the cached area pays one
failed read per tile per grid. Turning it on leaves the cache-only state at once (`isReady()` false), so the streamer
waits for the load and rebuilds, with no toggle of "Terrain/Enabled".

**A seed with no full tile on disk loads the models with the tweak off** (`hasFullTilesOnDisk`, coarse tiles do not
count), so a new seed generates its terrain at startup. `rebuildMaps` decides this once per seed + precision: the tiles
that load writes must not unload the models at the next rebuild. Turning the tweak on and off again clears the decision.

## `TerrainSeeder` — pre-generating the playable area's tiles

Same file (`TerrainPreview.ixx`) and ownership. `start(seed, mpp, origin, halfSize)` constructs a `TerrainGenV3` with
that origin and, once ready, runs ONE Low job over the full-detail tiles covering
`[-half, half]²` in engine space (`fullTileRange`), **nearest the origin first**: each
`prefetchFullTile` is a disk read when the tile is cached under `Local/Diffusion/<seed>/` and ~1.5 s
of inference otherwise, so a previously seeded area comes back in seconds. It only makes the TILES
exist — the mesh, the collider and the bakes stay the streamer's live work — and reports done /
total / cached plus the tile-aligned model-space rect it covers (`coverage`, the preview map's
square). The generator's `fullTileRange` / `fullTileWorldRect` / `isFullTileCached` /
`prefetchFullTile` exist for it. `TerrainStreamer::streamStatus()` remains the "how far has the mesh
ring streamed in" read.

## World scale ("Meters per pixel")

**`metersPerPixel` ("Terrain/V3/Meters per pixel") is a UNIFORM scale**: it shrinks elevation and detail by the same
factor as the horizontal, **so a compressed world keeps the model's proportions** — same slopes, shapes and climate,
just smaller and quicker to fly across.

| Value | Meaning |
|---|---|
| **30** | The model's true training scale; continents are continent-sized and peaks ~10 km. A tile is then 7.68 km. |
| **5 (the default)** | A 6× compressed world; a tile is 1.28 km. |
| 3 | A 10× compressed world; a tile is 768 m. |
| 0.3 | A 100× compressed world; a tile is 76.8 m. |

**Lowering it is quadratically more expensive** — the same view distance spans more model pixels, so
more tiles must be generated. `heightScale` is a pure vertical exaggeration ON TOP (1 = real
proportions).

## Sub-pixel detail (the crag noise)

The model resolves 30 m/px, so the diffusion field is smooth below that and a close-up hillside would
be bilinear mush.

A **slope-masked** noise layer rides on top (`:Noise` `fbm`), in two bands — coarse crags
(wavelength 220 m, amplitude 38, 4 octaves) and fine break-up (45 m / 11 / 3 octaves) — with
"Detail slope gain" 0.75 as `sf = min(1, slope * gain)`. `:Noise` picks each lattice corner's gradient from a table of
its 65536 directions built once in static init (`g_gradients`; a cos and a sin per corner were about a third of every
fbm), and `fill` evaluates the climate wander (an fbm) once per point for both temperatures.

> **Plains and seabed stay smooth; only mountain faces get crags.** Wavelengths are in MODEL metres and
> ride `metersPerPixel`, so **the OCTAVE counts are what set how far below the model's 30 m/px the
> terrain actually has anything in it** — that is the dial for "detailed at full world scale".

This is the `sampleAltitude` (macro) vs `sampleHeight` (macro + detail) split.

## The lapse rate and microclimate (`TerrainConfigV3`)

### The lapse rate

`TerrainConfigV3::lapseRate` is ONE fixed number, C per model metre: the snow-line dial. Default -0.008, the mean of what the model regresses (its
own values run -0.012..-0.004 above 1000 m). It is not per region: the model's own per-pixel rate used to be baked into the terrain-data map (8 bits)
and bought nothing measurable, since both cascades regress the same data and their disagreement was 0.15 C with or without it. The regressed rate
is still read at tile build, to recover the sea-level baseline (`FieldTile::tempSea`); the tiles carry only the baseline.

### Microclimate

The model's temperature is a function of elevation, so its climate boundaries are isotherms: grass gives way to rock at one height across a whole
range, and the snow line is a perfect ring. `climateNoise*` adds a slow wander in degrees that moves treelines and snow lines hundreds of metres
with soil, drainage and wind. It works in degrees, on the same axis as the lapse rate, so it reaches the scatter system and fog too. Keep its
wavelength LONG: it is baked into the terrain-data map (the far cascade is ~16 m per texel), and a wavelength near that aliases into near/far
disagreement.

## Regional fog (`fogThicknessOf`)

`fogThicknessOf` gives `TerrainPoint::fogThickness`, the multiplier the fog shaders put on the global density (x "Fog/Region
strength"). "Terrain/V3" tweaks; all rebuild the sampler.

* **Air near saturation first**: `wet` ramps from "Fog min humidity" (0.55) to 1, and a warm sea-level baseline (22 → 30 °C)
  takes 60 % off it. Below the threshold there is no regional fog, whatever the ground.
* **Haze** = "Humid fog" x wet²: thin and broad, only in wet climates.
* **Pooled fog** = "Valley fog" x wet x the pool x the patches:
  * the pool is land with a FLAT FLOOR (slope 0.04 → 0.2 fades it) that is a HOLLOW - below the macro surface (the coarse
    stage, ~8 km mean) by up to "Valley fog depth (m)" (model metres) - or LOW COAST (0.6, elevation under 0.4 x that depth).
    Flat ground alone does not pool fog. The Coarse path has macro == elev, so it cannot see a hollow and takes 0.15.
  * the patches: a slow 2-octave fbm (`fogPatchWavelength`, 6 km model) cut so "Fog coverage" (0.4) of the pools get fog.
    Not every valley is foggy at once.
