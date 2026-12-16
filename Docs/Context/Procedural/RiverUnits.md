# Rivers: the units (`:RiverUnits`)

> Part of the Procedural documentation ([CONTEXT.md](CONTEXT.md)) and of the rivers ([Rivers.md](Rivers.md)) — read those first.

The native-resolution river routing: how a unit's rivers cross its edges, reach the sea or a lake, get their water budget, channel size,
profile, smoothed and meandering path, waterfalls, end lakes and sea channels, and the unit disk cache.

**Code:** `Code/Procedural/Private/Rivers/RiverUnits.ixx` / `Code/Procedural/Private/Rivers/RiverUnits.cpp` (`buildRiverUnit`), `Code/Procedural/Private/Rivers/RiverRouting.ixx` / `Code/Procedural/Private/Rivers/RiverRouting.cpp` (the router). Tweaks:
"Terrain/Rivers" (`Settings.Terrain`, `river*`).

**See also:** [Rivers.md](Rivers.md) (the coarse network that decides the crossings, and the drawn water),
[RiverSampler.md](RiverSampler.md) (what is done to a unit on load - the inlet match, the open ends - and the carve).

**A unit = N x N full tiles** ("Unit tiles", default 6) on a fixed model-space lattice, routed at native resolution by
`buildRiverUnit` (`RiverUnits.cpp`). Config values are MODEL-frame: model metres, native px, real m3/s.

## The unit edges

The coarse network decides where water crosses an edge; the fine routing decides where it goes. Every rule below exists so the two
sides of an edge agree without seeing each other.

### Crossings

* **Crossings** = the coarse links across the unit's edge (or into one of its missing tiles). The point is the low point of
  `min(this tile's border, the neighbour's border)` (box-smoothed, inside "Crossing window (px)" of the edge's middle) - **both units
  read the same two tiles, so they pick the same point**. Q = the coarse link's, water level = bed + depth(Q). Outlets are flood seeds,
  inlets inject their Q. A tile whose coarse water ends in it (dir None) with no native sea drains to its lowest pixel.
* **The two sides of a crossing MEET**: the inlet's segment starts and the outlet's segment ends on the shared point on the tile
  boundary between the two border pixels, with the crossing's Q; the outlet side blends its own fine Q into the crossing's over its
  last 24 px (`c_crossBlendPx`; width, depth and valley follow Q) - only where the fine Q is within half to twice the coarse one (from
  far off, a small stream swells into a big river at the edge, or a big one shrinks to a creek) - and ends at or below the crossing's
  level.
* **Direction**: after the path shaping, the stretch within 16 px of the crossing is pulled onto the edge's NORMAL through the boundary
  point (fully at the point, fading out by smoothstep), so both sides meet in one direction.
* **An inlet on a sea pixel starts a segment too** (`Sea` at once, with the inlet's Q, then the sea channel): the sea is marked per
  unit, so one crossing can be land upstream and sea downstream.

### Soft walls (every other edge pixel)

* **Every other edge pixel is a SOFT wall**: a seed ordered "Edge wall (m)" above its ground (`DrainageSeed::priority`), so water leaves
  there only when every way to an outlet climbs more, and its segment ends `ERiverEnd::Edge` (the neighbour does not continue it).
* **A basin that spills through a soft seed is never a lake** (`DrainageResult::root`). Hard walls fill valleys whose fine watershed
  crosses a unit edge up to the lowest pass: lakes far above the hillside, cut off at the edge.
* **No soft wall within 32 px of an inlet** (`c_inletGuardPx`), or an arriving river runs straight back out beside where it came in.

### The edge reroute

**THE EDGE REROUTE**: an OUTLET whose fine water falls under half its coarse Q takes the largest SOFT EXIT on the same unit edge within
3 tiles carrying at least 30 % of that Q: a least-climb Dijkstra inside the unit (within 48 px of the edge, off the border pixels, not
through the sea or a lake; cost = the step x (1 + 0.5 per model m above the exit's ground)) carries the exit's water on to the outlet -
receivers and outflows along it rewritten, its pixels given the exit's rank. Each exit is used once.

**Not past a rim of 2 x "Unit breach depth"** (routing never cuts deeper; there the fine and coarse drainage really disagree). The breach
keeps the exit's level through the rim (a gorge), so the water reaches the crossing LOWER than the crossing's own level; the sampler's
INLET MATCH ([RiverSampler.md](RiverSampler.md)) carries it on.

### The coast

**THE COAST**: in a tile whose COARSE pixel is sea, every pixel under 0 is sea too (`markSea` alone seeds only below "Sea depth", so a
shallow coastal tile has no sea and the fine river finds no water where the coarse one ends).

### The sea rescue

**THE SEA RESCUE**: a soft exit still carrying at least "Sea rescue min Q (m3/s)" (5; 0 = off) - water leaving where the coarse network
has no crossing, which the neighbour never carries on - is sent along the LOWEST-RIM path inside the unit to a sea or lake pixel.

* **The direction comes from the coarse network**: from the exit's tile its flow directions are followed tile by tile to a coarse Sea /
  Lake / TerminalLake tile in the unit, and the fine search keeps to that route's tiles and their 8 neighbours (a CORRIDOR). A route that
  leaves the unit or ends in a dry coarse sink means no rescue.
* **From the river's MAIN STEM, not its exit** (started at the exit, the river runs on to the border and turns back: a dead end at the
  edge). Every pixel upstream from the exit along the largest inflow (while it carries at least half the exit's water, up to the max
  length) is a start; the key is the highest ABSOLUTE ground on the way (whole model m + an offset, x 1e4, + the length, in doubles), so
  the branch is wherever the lowest ridge is reached soonest. The stem below the branch loses the branch's water.
* Never along the border or off the present tiles. A rim more than "Sea rescue max rim (m)" (300) over the BRANCH's ground, or a path
  longer than "Sea rescue max length (px)" (1500), means no rescue.
* **The path wanders**: past the ridge every way has the same key and the plain shortest one is long straight D8 runs, so a step's length
  costs x (1 + 1.5 x a value noise over 24 px cells, in global pixels).
* Receivers / outflows / ranks rewritten as for the edge reroute. Not covered: a basin that spans a unit edge (a cross-edge lake is not
  built).

## Water budget and channels

* **Each tile's land runoff is rescaled to its coarse pixel's own** (`CoarseRiverTile::runoff`), so the levels agree on the budget.
* **Channels** (Q >= "Channel min Q", outside lake basins) become segments from heads / junctions / inlets to a junction, an outlet, the
  sea, a lake basin's rim, a sink or dry (losses took the water).
* **THE GROWTH**: a channel's width and depth rise smoothly from 0 at "Channel min Q" to the hydraulic geometry ("Width a" x Q^0.5,
  "Depth c" x Q^0.4) at min Q + "Fade Q", so a stream fades in at its head and out where its water drains away - the ribbon, the carve and
  the influence all follow.
* A segment never above "Perennial Q" is ephemeral (a dry bed).
* Points carry W, half-width, depth, Q and rapids / fall flags (by the W slope).

### The water profile (W)

**The profile: UPSTREAM first, pure breach semantics.** A segment starts at the lowest of its own bed + depth, the water its tributaries
bring and (an inlet) its crossing's level, then W = min(W above, bed + depth) - it never rises, so a rim in its way is CUT (the carve's
gorge), never filled. Only the sea (0) and a lake (its level) floor it.

**Never floor a segment at the level its downstream segment starts at**: in a filled basin that is the rim, and whole rivers stand at rim
height over the basin floor. An outlet crossing's level does not floor the upstream side either, so the two units can meet at slightly
different levels at a crossing.

## Path shaping

In this order:

1. **Smoothing**: the D8 path is resampled at 1 px of arc length and Gaussian-averaged along its length ("Path smoothing (px)", sigma,
   default 10); the window shrinks symmetrically toward the ends, so junctions and crossings stay put.
2. **Meanders** (`meander`): a sideways swing, two sines over an ACCUMULATED phase.
   * Wavelength "Meander wavelength" x the channel width (it follows the width as it changes; at least 4 px), swing "Meander amplitude" x
     the width; small streams x "Meander small wavelength" / x "Meander small amplitude" at "Channel min Q", blending (log Q) to x 1 at
     "Meander full Q".
   * Phase from the segment's start in global pixels; faded to 0 within half a wavelength of each end; shrunk toward 30 % as the water
     steepens past "Meander slope"; KEPT ON THE VALLEY FLOOR (the largest of 1, 3/4, 1/2, 1/4 of the swing whose ground stands at most the
     channel's depth above the point's own).
   * **The steepness factor and that pull-back are BOX-SMOOTHED over half a meander wavelength** (8..64 px): per sample, the breach
     profile's staircase flips them and makes Z-shaped jogs.
3. Chaikin x2.
4. **THE GROUND CLAMP** (`clampToGround`): the shaping moves the path with W tied to its arc position, so W can stand in the air over
   lower ground (the carve only lowers). On the final path W <= the ground under it + the channel's depth, then a running min downstream
   again - **never under the profile's floor** (a `Lake` end's lake level, a `Sea` end's 0), or the lake's sheet stands over the river.
5. Douglas-Peucker that keeps a point when EITHER its plan offset passes 0.1 px OR its W passes 0.25 model m from the interpolation -
   **W is linear between the kept points**, so a plan-only simplify lets the water slope through the air over a drop in a plan-straight
   reach.
6. **THE WATERFALLS** (`shapeFalls`, below), on the FINAL points after the simplify, which would spread a step again.

### Waterfalls (`shapeFalls`)

A run of pieces steeper than "Fall slope", at most "Fall max length (px)" x clamp(Q at the lip / "Fall full Q"), dropping at least "Fall
min height (m)", becomes a straight drop at its TOP - the water keeps its level to the lip, drops over 0.6 px (`c_fallLipPx`, a second
point) to the run's lowest level and runs on at it to the run's end.

The lip's top point carries `RiverPoint_Lip`; the foot and the run's points but its last `RiverPoint_Gorge`, so the carve cuts a NARROW
plunge gorge back into the slope. A longer steep run stays sloped rapids - WHOLE (shortening its tail makes it fall halfway down the slope,
the gorge cut into the hillside).

## Segment ends

### End lakes

**THE END LAKES**: a perennial segment ending in a `Sink`, running `Dry`, or reaching a soft wall floods a TERMINAL LAKE at its end ("End
lake size (px per m3/s)", at most 20000 px; 0 = off). An `Edge` end is first pulled back 8 px from the border (`c_edgeBackPx`) and becomes
`Dry` (the neighbour does not see it). The flood starts at the last pixel and takes the LOWEST GROUND FIRST, so the lake has the terrain's
own shape. It never goes into the edge band (2 px), the sea or another lake; those are only its shore.

* **HELD**: the flood rose over a rim with every shore pixel above its level. The lake fills to there; a held size of at least half the
  target counts.
* **Else CARVED** (the flood ran down a slope or out into the edge band / the sea).
  * Its SHAPE comes from a second flood with cost = the ground + 1 model m per px from a CENTRE + an 8 model m value noise over 8 px cells
    (lowest ground alone gives a straight shore on an even slope). The centre is the end moved off the unit's edges by 1.5 x the round
    radius + 12 px.
  * Its pixels sit 0.1 model m under their lowest shore pixel (`RiverLake::carved`), and RiverTerrain digs their ground to 3 model m under
    the level (`c_carvedLakeBedM`).
  * **Never above the arriving river's water** (the breach profile can run the river in a gorge far under the ground the flood saw): a
    level over the end's water drops to it, carved. Not when the digging is deeper than "End lake max depth (m)" under the highest pixel
    (then the river fades out).
* **Another river's channel ENDS the flood** (only channel pixels that drain to this end, or its own cut-off tail, join; the lake is then
  held or carved at what it has).
* At least 16 px, or no lake.
* **Every segment ends where it first enters an end lake** (end `Lake`; sampled along its pieces every half pixel, because the simplified
  points are sparse; a segment that starts in one is gone).
* **A lake cannot cross a unit edge**: two units that end rivers at the same border point make two lakes.

### Lake channels

**THE LAKE CHANNELS**: a `Lake` end runs on into the SAME lake down the steepest way (8 neighbours, never back) until the raw ground is
"Lake channel depth (m)" under the level (12) or "Lake channel max length (px)" (40), at the lake's level and the arriving Q, so the carve
cuts through the shore into the bed (the drawn ground stands a little above the level at the shore).

**The same for a river LEAVING a lake** (`lakeHead`): the chain runs BACK into that lake, prepended, at the lake's level with the start's Q.
The ribbon on those stretches lies under the lake's surface.

### The sea channel

**THE SEA CHANNEL**: a `Sea` end runs on into the sea down the steepest way (sea pixels only, never back) until the floor is "Sea channel
depth (m)" deep (60, ~10 engine m; 0 = off) or "Sea channel max length (px)" (200); its Q is the mouth's, its level falls from 0 to minus
that depth, so the carve cuts a channel out to deep water and the ocean fills it (a river meeting a near-0-deep sea on a coastal flat
otherwise seems to stop).

RiverSystem's ribbon stops where the level drops under -0.5 model m (`c_seaChannelCut`): the ocean is the water there; `apply` does not
mark such points River.

## Lake storage and the unit disk cache

**Lakes** are stored as wet-pixel row runs plus a level and kind per lake.

**Disk cache** `Local/Diffusion/<seed>/river_x<j>_z<i>_n<N>.rvu`, keyed by a hash of every river setting and the generator's climate
shaping.

* **The key does not cover the code: a change that moves `RiverUnits` output must bump `RIVER_UNIT_VERSION`** (RiverUnits.cpp).
* **Only a unit whose tiles and edge neighbours all lie inside the generated bounds is cached** - past them the result depends on which
  tiles exist.
