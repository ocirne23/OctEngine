# Rivers

> Part of the Procedural documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

The rivers and lakes: the overview, the coarse drainage network (where rivers run, runoff, lakes, salt pans) and the drawn water
(`RiverSystem`: ribbons, lake quads, the near wave cells, waterfall mist, the inland water map for fog and buoyancy).

**Code:** `Code/Procedural/Private/Rivers/` (`RiverNetwork`, `RiverRouting`, `RiverSystem`, plus `RiverUnits` and `RiverTerrain` for the two
files below). Shaders: `Assets/Shaders/River/`. Tweaks: "Terrain/Rivers" and "Terrain/Rivers/Surface" (`Settings.Terrain`, `river*`).

**See also:**

* [RiverUnits.md](RiverUnits.md) — the units: edge crossings, channels, the profile, meanders, waterfalls, end lakes, the `.rvu` cache.
* [RiverSampler.md](RiverSampler.md) — `RiverTerrain`: the carve into the terrain, lake beds, what a terrain sample says about water.
* [WaterSurface.md](../RendererVK/WaterSurface.md) (RendererVK) — how the river and lake water is shaded.

## The three levels and the units of measure

The COARSE network decides where water crosses tile edges, the UNITS route it at native resolution, and the SAMPLER (`RiverTerrain`) carves
it into the terrain. `RiverSystem` draws the water.

River config values are MODEL-frame: model metres (/ 6 in the world at mpp 5), native px, real m3/s.

## The coarse network (`:RiverNetwork`)

**One coarse pixel IS one full tile** (256 native px each), so a coarse flow direction is the direction water leaves a full tile.

`CoarseRiverNetwork(generator, RiverConfig)` → `tile(ti, tj)`: per coarse tile a `CoarseRiverTile` (D4 receiver, outflow Q in m3/s, catchment
in coarse pixels, filled height, `ERiverWater` Land / Sea / Lake / TerminalLake / Pan, lake level, `runoff`). **Each tile is routed over its
OWN domain** (the `(2R+1)^2` coarse tiles centred on it, "Coarse domain (tiles)"), so the result never depends on the order tiles were asked
for; neighbours can disagree only on rivers whose catchment is bigger than the margin.

### The routing steps (`RiverNetwork.cpp`)

* **Sea** = deeper than "Sea depth (m)", plus below-zero ground connected to it - V3's -0.05 m film is land.
* **Priority-flood** (with the FIFO pit queue for flats) from the coast and the domain edge: a D4 receiver and a filled height per pixel; the
  pop order is downstream-first.
* **Runoff** = rain - evaporation on the Budyko (Fu) curve ("Evaporation curve", "Evaporation per C (mm/yr)"), from the tile planes
  (`fetchCoarseTilePlanes`: raw precip mm/yr, tempSea + the config's lapse and temperature offset, the humidity offset as a precip offset -
  the climate the biomes show).
* **Depressions** become lakes or let the water through (next section).
* A lake gathers its inflow and releases at its exits when the last one is in: full (spills inflow + own rain - open-water evaporation, "Lake
  evaporation"), terminal (the lowest cells that evaporate exactly the inflow, no outflow) or a salt pan (under one cell).
* Dry land loses channel water by aridity ("Dry channel loss": `loss x (PET/P - 1) x km x sqrt(Q)`).

### Which depressions are lakes: size limit and edge cap

* **Depressions** deeper than "Breach depth (m)" and at least "Lake min cells" are lakes - and so is ANY depression deeper than 2 x the breach
  depth, however small (a pond; the units apply the same rule with their "Unit" values). **Cutting through a deep small basin makes a gorge
  tens of metres deep** that floats or canyons across the unit edge. The rest pass water through.
* **THE SIZE LIMIT** (units only, "Unit lake max cells", default 20000, 0 = none): the level goes between the basin's LOWEST that many pixels
  and the next (a terminal lake's hypsometry), and of the pools under it the LARGEST is the lake; the other pools and everything above are
  land again - the water runs over them as channels, and the outflow's breach profile cuts down through the rim to the lower level.
  **The basin's drain tree is rebuilt** (`capDepression`): ONE path leaves (from the lake's lowest pixel, from where it last leaves the lake)
  and every other basin pixel drains into the lake or onto it (a priority flood from the path, lowest first). The flood's original tree, run
  from the spill through the whole basin, gave rivers that started and ended in the same lake. The basin keeps its rank slots, reassigned in
  the new tree's order.
* **THE EDGE CAP** (units, `edgeHoldsNoLake`): the neighbour unit cannot see a unit's lake, so a lake over or beside a grid-edge pixel (the
  unit's edge or a missing tile's) would stand in the air where the neighbour's ground falls away. Its level stays 0.1 model m under the
  lowest such pixel; only the pixels under that stay lake, through the same `capDepression` (none left = no lake, the river runs through the
  basin).

### Caching and the preview

Not disk-cached: the input coarse tiles are, and a domain routes in milliseconds. The planes are cached per network object.
**`TerrainPreview` draws it** ("Show on preview": rivers by Q, lakes, brackish terminal lakes, pans, dry beds), and a "Terrain/Rivers" change
re-colours the published map from its stored samples, with the map kept up.

### `:RiverRouting`, the router both levels run

`routeDrainage` over a `DrainageGrid`: optional mask, D4 or D8, caller seeds, inlet injections; `markSea`; `riverPixelClimate`. A masked region
no seed reaches drains to its own lowest pixel. The coarse level runs it D4 (a coarse link is a tile edge); the units D8.

## `RiverSystem` — the water (`:RiverSystem`)

A TerrainStreamer MEMBER (no global): `rebuildMaps` hands it the live `RiverTerrain` (`setTerrain`), and `update` runs right after
`updateTerrainTextures` (after beginFrame: it pushes nodes). One Low job (`"RiverSystem::pullUnit"`) pulls the nearest missing unit inside
max("Surface/Radius (m)" while the water is on, "Debug radius (m)" while the lines are) from the sampler's store (built there if not
resident); units past 1.5 x the radius go. A "Chunk size" change or toggling "Surface/Enabled" re-pulls the units.

### The water meshes (`buildSurfaceMeshes`)

Pure, on the pull job: one WATER TILE per terrain BASE CHUNK the unit has water in (a ribbon quad goes to its midpoint's chunk, a lake run is
cut at the chunk columns):

* a RIBBON per perennial segment at the carved water surface (`RiverCarveConfig::surface`), 1.2 x the channel's half-width (`c_ribbonWiden`;
  the carved bank hides the rest);
* a QUAD per lake row run at the lake's level, one pixel wider all round (the ground cuts the shoreline; pans have none).

Main uploads each tile (`createMesh`, no BLAS) and spawns its node at the unit's origin at sea level, `PASS_MAIN` (0 while the tile is past
"Radius"). Material `RenderMaterial::createForMesh(River, false)`: not in the TLAS. Drawn by RendererVK's River variant ("River and lake
water" in [WaterSurface.md](../RendererVK/WaterSurface.md)).

### Surface, speed and whitewater per point (`segmentWater`)

Shared by the ribbons and the near cells, so the two lie on one another: per water point the carved surface, the half-width, the flow and the
WHITEWATER.

* Flow speed: Manning-like (capped at 6 m/s); on a fall-steep piece blended toward 0.7 x the free-fall speed sqrt(2 g h) over its drop, up to
  9 m/s; each point raised toward any faster water downstream within 30 m (water speeds up toward a lip); then smoothed along the river by
  DISTANCE (Gaussian, sigma 20 m), only ever raising (an average gives a fall's short sheet the calm water's speed).
* Whitewater: a smooth measure of how steep the carved water runs (0 below half "Rapids slope", 1 at "Fall slope", eased; blurred along the
  river) - not the rapids / fall flags, which only colour the debug lines.
* **At a JUNCTION** the river flowed into stands lower (its bigger Q: a deeper channel and valley sink), so a segment ending there EASES DOWN
  to that river's surface over its last 3 x the main half-width (at least 20 m), and its flow direction, speed and whitewater blend into that
  river's first piece's. A clearly smaller one (under 0.6 x the main half-width: a tributary) STOPS 0.85 x the main half-width before the
  junction, just inside the main water. **The LARGEST arriving branch is only eased, never cut** (it is the main river's continuation; cutting
  both of two similar streams leaves the junction's upstream side dry).

### Culling: it rides the terrain's

**IT RIDES THE TERRAIN'S CULLING** - no spatial entry of its own (one multi-km mesh per unit is never culled). The tiles are listed per base
chunk (`m_tilesByChunk`); TerrainStreamer's hand-over walk lists every node it drew in the main pass (live: entry valid; `firstBase` + span
2^lod) and at its end calls `RiverSystem::drawChunks` ON ITS WORKER, which pushes the tiles over them (once each: a LOD handover's two
residents). Water is drawn exactly where its ground is. The tiles only change in `update`, which TerrainStreamer calls after joining the walk,
so nothing is retired. With culling off `update` pushes every tile itself.

### The near cells (the waves' geometry)

64 m squares (`c_nearCell` = the shader's `RIVER_NEAR_CELL` - **keep them in step**) whose centre is within "Near radius (m)" + one cell, each
ONE dense mesh of every perennial river crossing it (`buildNearCellMesh`: each segment's `segmentWater` resampled every "Near spacing (m)",
"Near across" vertices wide; a row pair belongs to the cell its first row lies in), built nearest first on their own Low job
(`"RiverSystem::buildNearCell"`) from the resident units near the cell, one node per cell at its origin, `PASS_MAIN`, drawn with its chunk as a
tile.

* A cell also holds a dense LAKE grid: every spacing a vertex where a wet lake pixel lies within one pixel, at that lake's level, a quad where
  all four corners are in - the VS gives it the lakes' waves.
* Each frame RiverSystem reports the NEAR COVERAGE (`Renderer::setRiverNearCovered`: the nearest missing cell's centre less half its diagonal,
  at most the radius); the light ribbons and flat lake quads discard inside it.
* A unit adopted or evicted bumps the unit generation: every cell goes STALE and keeps its mesh until its rebuild lands; a near-mesh setting
  change drops them.

### Debug lines

**Debug lines** ("Debug lines"): channels blue by Q, ephemeral tan, rapids orange, falls red, the channel's edges white and the carved bed's
outer edge (half-width x (1 + bank + floodplain)) dim green, outlet / inlet ticks magenta / green, lake row hatching.

### The mist sources (`updateMist`)

The unit pull job collects, with the water mesh, every water point with any whitewater (`MistPoint`: surface point, channel half-width, flow,
whitewater, channel depth, the stretch it stands for). Each frame the resident units' points within "Mist radius (m)" go to
`Renderer::setRiverMistSources` (nearest first past `MAX_RIVER_MIST_SOURCES`; re-sent after 10 m of camera motion or a unit change), their
whitewater x the river's size (depth / "Full size depth (m)", weighted by "Mist size weight"). The renderer's producer spawns
`Effects/river_mist.pfx` over them: **Procedural cannot link Particle**, so the mist goes the ocean spray's way.

**A FALL'S FOOT** mists too (the whitewater mists only over the lip's few metres): the water point under a drop of at least 2 m, steeper than
45 degrees, is a plunge source (`MistPoint::plunge` = the drop) at full whitewater, its stretch "Mist plunge" m per m of drop (0 = none),
centred a third of it downstream - applied in `updateMist`, so the tweak works live. Its half-width goes up NEGATIVE: the shader then takes
"Plunge mist centering / speed / kick (m/s) / height (m)" in place of the whitewater's four.

### The inland water map (`updateWaterMap`): fog, wetness, buoyancy

`RIVER_WATER_MAP_DIM`² texels of `RIVER_WATER_MAP_TEXEL` m around the camera, each the inland surface Y at its centre
(`RiverTerrain::sampleInlandWaterGrid`: the river's calm carved surface inside its channel, else a lake's level; units only, no terrain; the
KIND in the height's lowest mantissa bit, 1 = a river channel, for the fog's "River underwater scale"), baked on a Low job
(`"RiverSystem::bakeWaterMap"`) when the camera has moved `c_waterMapMove` (40 m) from the last bake's centre or the unit generation changed,
handed to `Renderer::setRiverWaterMap`. RendererVK's underwater fog and terrain wetness read it.

**The buoyancy reads it too**: RiverSystem keeps the last bake's heights (`sampleWaterHeight`, nearest texel, -FLT_MAX off the map or on dry
land; `TerrainStreamer::sampleInlandWaterHeight` / `hasInlandWater` forward it), swapped on main in `update` after the entity pass has joined, so
the workers' reads on the next pass are const. The App takes the higher of it and the ocean's surface. No waves - the calm carved surface / the
lake's level.
