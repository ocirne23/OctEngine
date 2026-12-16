# Rivers: the sampler (`:RiverTerrain`)

> Part of the Procedural documentation ([CONTEXT.md](CONTEXT.md)) and of the rivers ([Rivers.md](Rivers.md)) — read those first.

How the river units are carved into the terrain: the unit store, the preparation of a loaded unit (inlet match, open ends, lake levels),
the channel / floodplain / valley cross-section, waterfall cliffs and plunge gorges, lake beds and rims, what a sample reports about inland
water (kind, level, speed, influence, humidity), and who reads it.

**Code:** `Code/Procedural/Private/Rivers/RiverTerrain.ixx` / `Code/Procedural/Private/Rivers/RiverTerrain.cpp` (`RiverTerrain`, `RiverCarveConfig`, `PreparedRiverUnit`). Tweaks:
"Terrain/Rivers" (`Settings.Terrain`, `river*`).

**See also:** [RiverUnits.md](RiverUnits.md) (how a unit and its W profile are built), [Rivers.md](Rivers.md) (the drawn water),
[CONTEXT.md](CONTEXT.md) (`ITerrainSampler`, `sampleRiverGrid`).

**`RiverTerrain` is an `ITerrainSampler` that WRAPS the `TerrainGenV3`** - a wrapper, not a part of the generator, because the units are
built from the generator's tiles. `rebuildMaps` publishes it as THE maps when "Terrain/Rivers/Enabled" (default on), so the nodes, the
collider, both bakes and the tree / rock / clutter records sample the carved terrain with no change of their own. Every river tweak except
the preview / debug ones is a streamer config-dirty listener (a rebuild; the units then reload from disk).

## The unit store

`unit(ui, uj)` builds (or loads) on first touch, BLOCKING like a tile miss; concurrent requesters park on the unit's `JobEvent`, one
builds; FIFO-evicted past 256 (`c_maxUnits`). `resolve` takes every unit within the carve reach of the query rect ONCE (sampleGrid: per
unit, not per point), skipping units with no tile in the generated bounds.

## Preparing a unit on load (`prepare`)

On a COPY - the store's unit and the disk cache stay as built. In this order:

1. **THE INLET MATCH** (`matchInlets`)
2. **THE OPEN ENDS** (`fadeOpenEnds`)
3. **The piece grid** and the sections
4. **SUNK UNDER THE OTHER RIVERS' CARVES** (`sinkUnderCarves`)
5. **THE LAKE LEVELS** (`meetLakeLevels`)
6. **THE PIECE CONSTANTS**

### 1. The inlet match (`matchInlets`)

A segment starting on the unit's border looks up the upstream unit's segment ending at the same boundary point in its EDGE SUMMARY
(`unitEdges`: per unit only its outlet ends - position, level, half-width, depth, q - from its raw unit as built; units build
independently, so this never chains. Building a summary builds the raw unit, which waits in a small HAND-OFF (16 units) for that unit's own
`unit` call, so it is built once).

* It holds its water, and the segments it flows on into, at or below that level: where the upstream water arrives lower than the
  crossing's level (the edge reroute's gorge), the gorge continues downstream and the carve cuts it out until the ground falls under it -
  no step at the unit edge, no water climbing. At most 2 x "Unit breach depth" lower (deeper carves a canyon for kilometres).
* An UNBACKED inlet (the upstream unit present, but none of its rivers ends at that point) GROWS IN: width and depth from 0 over its first
  200 px (`c_growInPx`), the surface kept. An UNDERSIZED one (the arriving river under half its width) grows from that width. An OVERSIZED
  one (the arriving river wider) is WIDENED to the arriving q / half-width / depth, and so are the segments it flows on into.
* Every inlet starts a channel along its drain path, even under "Channel min Q"; such a segment is `needsUpstream` and is dropped (count 0)
  unless an upstream river arrives there.

### 2. The open ends (`fadeOpenEnds`)

A segment ending neither in water nor in another river - `Edge`, `Sink`, `Dry` - FADES OUT the same way over its last 200 px (at most half
the segment), where no end lake formed. **An UNMATCHED OUTLET fades too**: its river reaches the crossing more than 2 x "Unit breach depth"
under the crossing's level (past what the inlet match lowers), so the neighbour's inlet counts as UNBACKED and grows in from nothing.

### 3. The piece grid

A 16 px grid over the unit grown by the reach, listing the pieces (point k -> k+1) whose reach touches each cell - so a query also finds a
NEIGHBOUR unit's river near the edge - and per-row lake-run offsets. **A cell lists its pieces segment by segment** (the carve relies on
it). Also the SECTIONS (`pointSection`, see [Waterfall sections](#waterfall-sections-and-the-drops-face)). Built after 1 and 2, so the grid
sees the widths.

### 4. Sunk under the other rivers' carves (`sinkUnderCarves`)

The profile walked the UNCARVED ground, but another river's valley wall cuts the hillside down to "Valley slope", so a steep stream on a
big river's valley side stands above the carved ground. Each point's surface is held at or below the ground the other segments' carves leave
there (never below that river's own surface), non-rising downstream, two passes; the rapids / fall marks are re-derived. Only the unit's own
rivers: a neighbour unit's wall across the boundary is not seen.

### 5. The lake levels (`meetLakeLevels`)

**After** `sinkUnderCarves`, whose lake-bed carves would sink the outlet's head under the lake again.

A lake is drawn at its level, a river at `surface()` (its water less the hydraulic depth and the valley sink), so a river leaving a lake at
the level stands that much under the lake's water.

* A segment starting in a lake keeps its surface at the level (less 0.2 model m: no z-fight) to its last point in the lake, then eases down
  to each point's OWN surface over 16 px of DISTANCE FROM THE LAKE (not along the river: one leaving along the shore stands under the lake
  behind a thin bank), held non-rising by a running minimum, carried on through junctions until done.
* One ending in a lake has its surface floored at the level, and the segments flowing into it are floored at its start, through junctions.
* Only raises.

### 6. The piece constants

`PreparedRiverUnit::pieces`, `pointSurface`, from the final points: per piece its surface drop, its steepness (`pieceSteep`) and an upper
bound of its reach over the whole piece. `apply` skips a piece past that bound (and past its humidity spread) before any `pow`, and calls
`wallReach` once per piece and point. `sinkUnderCarves` cannot use them: it moves the water while it carves, so it calls `pieceSteep`
itself.

## The carve

Model frame, per piece, d = distance from the centre line; the unit's W, half-width w, depth and Q interpolated.

* **It only ever lowers** (soft min with the ground), the wall fading out as below (`pieceCarve`).
* **A pure function of (x, z), never of the grid step** - the terrain's edge stitch interpolates the finer node's own samples, so a
  step-dependent carve would crack. Inside the channel the carve replaces the ground, so the crag detail is gone there without a mask.

### Cross-section: channel, floodplain, valley wall

* **The water surface S = the unit's W minus its depth** (the profile puts W a hydraulic depth ABOVE the ground under it) **minus the valley
  incision** "Valley depth (m)" + "Valley depth per Q" x Q^0.4 (`RiverCarveConfig::surface`). The channel depth D = max(depth x "Channel
  depth scale", "Channel min depth (m)").
* **Cross-section** (`RiverCarveConfig::channelCut`):
  * the SIDES at "Channel wall slope" (rise / run) from S at d = w down to a FLAT bed at S - D, rounded at the foot (a smooth min over
    0.15 D). The depth does not steepen the sides; a deeper channel's are only longer, and where the sides would not reach D within 80 % of
    the half-width they steepen just enough to.
  * Then ONE CURVE over the bank and the floodplain (w x ("Bank factor" + "Floodplain factor") wide) rising "Bank height" x the HYDRAULIC
    depth (not D: "Channel depth scale" deepens the channel under the water only) as (x / width)^"Floodplain curve" (1 straight, 2 a bowl),
  * then the valley wall at "Valley slope".
* **The floodplain is always carved whole**: "Carve reach (m)" is how far the WALL may run past the floodplain's edge (fading out over its
  last 30 %), **scaled with the water**: the whole reach from "Carve reach Q" up, (Q / it)^"Carve reach Q exponent" of it below, x the
  channel's growth - a small stream cuts a small valley, a head none (`RiverTerrain::wallReach`); a piece's reach = its floodplain edge
  (capped at 1500 model m, the lookups' bounded margin) + that.
* All of these are carve-time only (a maps rebuild, no unit rebuild). Near the coast the incision can sink the valley floor below sea level,
  and the sea then floods it (an estuary).

### Whitewater channel and plunge gorges

* **THE WHITEWATER CHANNEL**: on rapids and falls `pieceCarve` deepens the channel up to "Whitewater channel depth" x and widens it up to
  "Whitewater channel widen" x by the piece's steepness (its own drop eased from half "Rapids slope" to "Fall slope", a plunge gorge in
  full), so the falling sheet and the rapids' waves do not dip into the bed. The widened part is a SHELF just under the waterline (5 % of
  the hydraulic depth x the steepness), not channel; cut at the channel's slope the widening lies below the water and the surface stands
  above the banks on every slope.
* **Plunge gorges** (`RiverPoint_Gorge`, interpolated along the piece): past the channel's edge the walls rise at "Gorge wall slope"
  (default 2) with no floodplain, fading back to the valley profile at the gorge's end.

### How pieces and segments combine

* **A SEGMENT carves with the 1 / d^6 blend of its pieces' carves** (`segmentWeight`: its own piece alone on the river line, a continuous
  ramp where two parts of one river meet), and the segments compose by min. **A min over every piece lets a reach steeper than "Valley
  slope" cut under its OWN upstream water; the nearest piece alone leaves cliffs where it switches.** Every piece's blend weight fades to 0
  over the last 30 % of its wall reach (cut off at full weight, plunge-gorge walls show a comb of steps).
* **THE FAR-PIECE CUT** (a speed rule, not a look): per segment the nearest piece's distance is found first; a piece past 2.5x .. 3.5x it
  (weight under ~0.1 % of the nearest's, a carve about equal to its neighbours') fades out of the blend and its `pieceCarve` is skipped - but
  never inside twice the nearest piece's floodplain edge, where the sections and the drop ramp stay exact. Continuous (a fade, not a
  switch), so the carve stays a pure function of position; it moves heights by centimetres at most.

### Waterfall sections and the drop's face

* **A waterfall's lip splits a segment into SECTIONS** (`pointSection`, from the `RiverPoint_Lip` flag `shapeFalls` sets): a point blends
  only the pieces of its NEAREST piece's section, so the ground breaks at the lip instead of a rounded ramp.
  * **Only near the channel**: fully within the nearest piece's floodplain edge, fading (smoothstep) to the blend of every piece at twice it.
  * Where the section has no carve, the blend of every piece stands (never the raw ground). That wide blend nearly leaves the plunge gorges
    out (weight 0.1 %: their water stands the whole drop lower), keeping the hand-over continuous.
* **UNDER THE DROP**: a point whose nearest piece is the lip's own piece takes the section BELOW it, so the step stands at the lip's top; the
  0.6 px lip run is more than the terrain mesh's vertex spacing, so the mesh's face from that top is steeper than the sheet and lies behind
  it. The lip's OWN piece keeps 0.001 of its blend weight (it falls the whole drop over 0.6 px).
* **THE DROP'S FACE RAMPS** (a hard switch draws an oblique cliff as a comb of spikes): below the lip the ground goes from the section above
  to its own along the river, measured from the lip's line as sqrt(dAbove^2 - dBelow^2).
  * Within "Fall clearance" x the channel's half-width the face under the sheet is a smoothstep to the lip piece's foot that starts BEFORE
    the lip, as far as "Fall face slope" (rise / run) needs; there the ground is also held a channel depth under the sheet of THIS drop's
    lip, and before the lip under a line rising upstream at the face slope.
  * From the clearance out to the floodplain edge the face grows to the length that keeps it at about "Gorge wall slope" (1.5 x drop /
    slope). The fade to the wide blend runs over max(floodplain edge, 1.5 x |section - wide| / "Gorge wall slope").
  * The face's top and bottom edges still show some teeth (accepted).

## What a sample reports: water, lakes, humidity (`apply`)

### River, lake and dry bed

* Inside a perennial channel `waterKind = River`, `inlandWater` = S (world; the debug lines draw S too), `flowAngle01` = the piece's
  direction; an ephemeral channel or a pan sets `dryBed`; a lake's wet pixel (nearest native pixel) sets `waterKind = Lake` + its level
  where above the ground.
* `riverSpeed` = the most influential piece's Manning speed (as `segmentWater`; 0 on a dry bed).
* `river` = 1 in the channel fading to 0 at the floodplain's edge, and 1 over a lake's wet pixels fading to 0 within "Lake shore (px)" (the
  beach on the bed and the shoreline, no grass / clutter under the water).
* **`waterLevel` stays the sea's** (`TerrainPoint`, `ETerrainWater`), so the ocean, its swash, its buoyancy and the bake's water channel
  never see inland water - no gate in the bake. Coarse queries pass straight through.

### Lake beds and the rim guard

* **The lake bed** (on that pixel's ground, before the level test): a carved end lake's dug to 3 model m under its level; then any lake's
  lowered by "Lake bed deepen (m)", growing in from the shore over "Lake bed deepen reach (px)" as a SMOOTHSTEP - flat at the waterline, so
  the shore keeps its own slope (the shore = the nearest pixel no wet run covers; touching runs of two lakes are one water, a pan is shore,
  past the unit is not).
* **THE RIM GUARD**: the carve knows nothing of lakes - an outlet's floodplain and valley wall would cut the rim away and leave the lake's
  sheet in the air. Beside a lake (within 3 px; not on its wet pixels, not inside a river's channel, which must cut through) the ground is
  kept at the nearest lake's level + 0.1 model m at the shore pixel, that floor falling at "Valley slope" farther out, never above the
  uncarved ground (only the unit the point lies in is searched).

### The water humidity (a riparian boost)

`apply` pulls `TerrainPoint::humidity` toward 1 by "Water humidity" x a factor that is 1 at a perennial river's channel edge
(x smoothstep(Q / "Water humidity full Q")) or a lake's shore, fading (smoothstep) to 0 over "Water humidity spread (m)" (engine m) - the max
over the rivers and lakes near the point.

* The sampled climate only: the units are routed from the raw tile planes, so it never feeds back into the rivers.
* Everything reading the wrapped sampler at Full detail sees it (the data map's near cascade, trees, rocks, clutter); the far cascade
  samples Coarse (no rivers), so it fades out where that takes over.
* A river reaches only as far as its pieces are listed in the cell (its carve reach); the lake search runs out to the spread.

## Consumers

* **The terrain mesh carries the river to the GPU**: `generateChunk` writes `TerrainPoint::river`, `riverSpeed` and "under river or lake
  water" as two bytes and a bit of the vertex (`TerrainVertex`, "Terrain and ocean integration" in
  [RendererVK Terrain.md](../RendererVK/Terrain.md)). The splat paints the bed with the beach layer and the grass / clutter culls read the
  same value. They are on the ground's vertices because the ground reads them: the influence reaches the floodplain's edge and dry beds,
  where no ribbon lies, and a cull finds a vertex from xz. Their resolution is the drawn node's vertex spacing (2 m at LOD0).
* TreeWorld's water term (trees AND rocks) takes `max(sea, inlandWater)` where there is inland water, so nothing places in a lake.
* **A river's bed is kept clear by its INFLUENCE instead** ("Vegetation clear": no tree or rock where `river` is above it), read from its
  OWN 1 m grid (`ITerrainSampler::sampleRiverGrid`: the influence alone, from the river units, no terrain - cheap), the MAX of the cell's
  corners. At mpp 5 most beds are 1-3 m wide: the coarser terrain grid's points miss them.
