# The light grid

> Part of the RendererVK documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

How the local lights (point, spot, area, beam) are culled into a world-space hash grid: the CPU claim on the adding thread, the
merge job, the GPU gather, the per-cell and large-light caps, the distance LOD, the debug heat view.

**Code:** `Code/RendererVK/Private/Pipeline/LightGridComputePipeline.ixx` / `Code/RendererVK/Private/Pipeline/LightGridComputePipeline.cpp`, `Code/RendererVK/Private/Util/GridClaim.ixx`,
`Code/RendererVK/Private/Data/FrameSubmission.ixx` / `Code/RendererVK/Private/Data/FrameSubmission.cpp`; `Assets/Shaders/Lighting/light_grid.cs.glsl`, `light_grid.inc.glsl`,
`local_lights.inc.glsl`; "LOD/Light grid" tweaks.

**See also:** [Lighting.md](Lighting.md) (beam lights), [HalfFloats.md](HalfFloats.md) (the light loop's fp16 BRDF),
[ShaderCost.md](ShaderCost.md) (one light shadow trace), [Force](../Force/CONTEXT.md) (the force grid, the same contract).

## The build is split CPU / GPU

The CPU part is NOT on the main thread (`LightGridComputePipeline`).

### 1. Inline in `addLightInfo`, on the adding thread (`addLight`)

* The light's per-type bounds (point/spot sphere, spot cone sector, area front-half box, beam capsule) → its cull record.
* Input guard (`Renderer::addLightInfo`): a zero or non-finite radius lights nothing (dropped). A tube's or area's size is
  floored at 0.1 mm, because the shaders have no degenerate-size guards.
* Every 64^3 grid the box covers is claimed in a lock-free CPU hash table (the same `getPositionHash` as the shaders, bit
  for bit; bump-allocated slots, CAS on the table entry, a slot that loses the race for a grid stays DEAD with
  `cellSize 0`), the grid's distance-LOD cell size is picked at the claim, the grid's cell/large count is bumped
  (`atomic_ref`), and one (slot, light) touch is appended to a bounded array (one `fetch_add` per light for its whole
  block).
* **LARGE light:** a light with a reach over `GRID_SIZE / 2` (32 m) or spanning more than **"LOD/Light grid/Per-cell budget
  (cells)"** (32768: a whole 2 m grid, so by default only the reach decides) cells inside a grid is that grid's LARGE light
  (one entry evaluated by EVERY pixel of the grid, far from it too; `MAX_LARGE_LIGHTS_PER_GRID` 30 a grid, the rest
  DROPPED).
* **Per-cell light:** any other, evaluated only in the cells its range touches (`MAX_LIGHTCELL_LIGHTS` 24 a cell, the rest
  dropped).
* A light whose block or grid claim does not fit goes to an overflow list; the touch array grows for the next frame.

**THE SIZES FOLLOW THE GAME'S LIGHTS** (reaches of 4 - 46 m, most 8 - 25 m: unit hurt flashes 4 - 8, turret and
cannon flashes 8 - 18, the cannon shell 14, the staff cone 18 - 22, field lights 2 x the field radius, the
player 20, the Searchlight 46). Tried 32 m grids with 1 m cells and a 1024-cell budget: every light over ~5 m was
LARGE, so a grid in a fight passed its 14 large-light slots and lights went dark at random.

### 2. The merge job (`build`)

Kicked by `Renderer::kickGridBuilds` from the App loop right after the force update — the frame's
last light source; `present()` kicks as a fallback. It re-walks the overflow lights serially (reading the mapped,
write-combined light buffer — a non-goal path), prefix-sums the per-slot counts into per-grid list ranges, data
offsets and workgroup counts, scatters the touches (claim order, a thread race — it only matters past the per-cell
cap, a non-goal), lays out the workgroups, and — when the capacity fits — `upload`s. O(grids + touches).

**A light added after the kick is missed for that frame.** New light sources go before `kickGridBuilds` in the App loop.

### 3. `joinGridBuilds` and growth

**`joinGridBuilds`** (present, before the staging update) is the ONLY main-thread part: the wait, plus the rare
exact-fit growth (`FrameSubmission::applyLightGridGrowth`: GPU idle, table / data / host buffers recreated,
re-record, then the upload on the main thread for that frame). The `Demand` counts FAILED claims too, so the growth
fits an overflowed burst. No frame drops a light except an overflow light that ALSO meets an exhausted grid
capacity in the re-walk.

The force grid follows the same contract (`ForceFieldPipeline::buildGrid`, its own job on
the same counter, `growGridBuffers`; the claim table + touch array live in `Util/GridClaim.ixx`, shared by both).

### 4. `upload`: the claim table is the GPU table

**`upload`** writes the grid jobs, the workgroup list (one per 64 cells of a grid), the light list, the hash table
(header `{numGrids, gridDataCounter, tableSize}` + slots) and the indirect dispatch.

**THE CLAIM TABLE IS THE GPU TABLE** (light and force alike): same hash, same linear probing, no deletions, SAME
SIZE — so the light upload is one sequential pass writing `claim[i] == EMPTY ? EMPTY : dataOffset[claim[i]]` (grid
data sizes vary with the LOD), and the force upload is a plain `memcpy`: its records are fixed-size, one per slot,
so the table keeps SLOT indices and `forceFindCell` does `slot * FORCE_CELL_UINTS`. No hashing, no probing, no read
of the mapped memory.

That is why the table entry count is tied to the claim capacity (`getTableEntries()` = 4 x
grid capacity; the renderer's `m_lightTableEntries` follows it on growth; the force pipeline's claim capacity is
`m_tableEntries / 4`), and why `GridClaim::resize` REHASHES the live slots: a growth lands between a build and its
upload.

### 5. The GPU gather (`light_grid.cs.glsl`)

One thread per cell loops its grid's candidate list (box test + the range
sphere for point/spot) and writes the cell's count + packed ids in one go. No atomics, no spin, no clear: every
header and cell of every grid is written. Counts are written CAPPED (the debug heat view shows the cap as
saturation). `light_grid.inc.glsl` is read-only API; the table wrappers need `TABLE_SIZE_NAME` +
`GRID_TABLE_NAME`, the gather shader does without them.

## The distance LOD (`LightGridParams`, "LOD/Light grid")

Read by the CPU build every frame (no reload):
`level = floor(pow(max(dist - start, 0) / step, power))`, `cellSize = clamp(minCell << level, minCell, maxCell)` in
world units per cell (`dist` = to the grid's CENTRE). Min == max pins one resolution everywhere; the defaults
(48 m, 32 m, 0.5, min 1, max 3): 2 m cells (32^3, 1.7 MB) in the grid the camera is in - its centre is up to 55 m
away - then 4 m and 8 m. The tweak's minimum is 1 (2 m): 1 m cells make a 64 m grid 13.6 MB.

## Constants mirrored in C++

The three grid constants (`GRID_SIZE`, the two caps) and the header layout are mirrored in
`LightGridComputePipeline.cpp`: **change both.**

## The debug view ("LOD/Light grid/Debug mode")

`LightGridParams::debugMode`, a named list, is BAKED as the `LIGHT_GRID_DEBUG` define on the lit fragments (its own
listener; at Off every debug branch folds away; the debug-define rule is in [Shaders.md](Shaders.md)) and overlays the forward
pass's `computeLitColor` (`instanced_indirect_lit.inc.glsl`): Grids (a random colour per 64 m grid), Light count heat (the
lights a point evaluates, its grid's LARGE lights included: green → red at the cell cap of 24, magenta = the point's
grid is missing from the hash table), Light ranges (a step of blue per covering light). Not saved.
