# TerrainGenV3 — the diffusion generator

> Part of the Procedural documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

Where the terrain's heights and climate come from: the ONNX diffusion models, the tile caches (RAM and disk), model loading and the cache-only
state, the seed's world origin, the playable area's bounds and pre-generation, the lobby preview, the world scale, the crag detail noise and the
regional fog.

**Code:** `Code/Procedural/Private/Diffusion/` (`GeneratorV3.ixx` / `.cpp`, `WorldPipeline`, `InfiniteTensor`, `Onnx`), `Noise.ixx` / `.cpp`,
`TerrainPreview.ixx` (`TerrainPreview`, `TerrainSeeder`). Tweaks: "Terrain" and "Terrain/V3" (`Settings.Terrain`).

**See also:** [CONTEXT.md](CONTEXT.md) (`ITerrainSampler`, `ESampleDetail`, climate encoding), [TerrainStreamer.md](TerrainStreamer.md) (the mesh
made from it), [RiverSampler.md](RiverSampler.md) (the wrapper that carves the rivers in).

## The generator: tiles, the inference lock, model loading

`:GeneratorV3`, `Private/Diffusion/`. An ONNX Runtime + DirectML pipeline behind `ITerrainSampler`. On Linux it runs
on CUDA with smaller batches and its own runtime lifetime: "Diffusion terrain on CUDA" and "Global teardown" in
[`Docs/Context/Linux/CONTEXT.md`](../Linux/CONTEXT.md).

**Why the class looks the way it does:** an `ITerrainSampler` looks like a pure function of (x, z),
but this one generates **256×256-pixel TILES through three ONNX models.**

* **Sampling a point means bilinearly reading a resident tile.** A miss BLOCKS the caller while the
  tile is generated — **~1.5 s cold, ~0 once resident.**
* **All inference is serialized onto one lock.** *Required, not a convenience*: the tile store is not
  thread-safe, and the sampler is called from the terrain streamer's pumps, the tree record pumps, the collider AND
  the height-map baker. The lock is a fiber-parking `JobMutex` (`m_pipelineMutex`,
  [GeneratorV3.cpp:769](../../../Code/Procedural/Private/Diffusion/GeneratorV3.cpp#L769)) so a ~1.5 s cold-tile wait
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

## The tile caches (RAM and disk)

Tiles cache to disk under `Assets/Local/Diffusion/<seed>/` (zstd), and in an LRU in RAM: "Terrain/V3/Resident tiles"
(64 by default; a full tile is ~1.1 MB there - four float planes of 258²). The working set is small because the tree
chunks follow the terrain nodes (see "World records" in [TreeWorld.md](TreeWorld.md)). "Terrain/V3/Log tile stats" logs the
RAM cache's hits, disk loads and generations (`TerrainGenV3::tileStats`): far more misses than distinct tiles = the
budget is under the working set.

Each plane is quantized, delta-coded and zstd'd (the format notes are at `TILE_CACHE_VERSION`). **`decodePlane` is the ONE dequantization** (AVX2: the running sum and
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

`:TerrainPreview`, owned by the App's `Session` (a stack local in main), not a global. `request(seed,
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
