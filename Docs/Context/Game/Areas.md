# The areas and the harvest: Field, Mine, Timber

How the raw goods are made: the player paints Field / Mine / Timber tiles, and the workers of the Farm, the Quarry and the
Lumberyard walk to them, work (seed, harvest, mine, chop) and carry the goods home. Painting, the tree and rock survey, the wire, the
save, regrow and the income limit.

**Code:** `Code/Game/Private/Areas.cpp` (`applyAreaOp`, `tickAreas`, `tickGatherers`), `Code/Game/Private/MatchInput.cpp` (`updateAreaPaint`),
`Code/Game/Private/Structures.ixx`. Prefabs `areaField.pre` / `areaMine.pre` / `areaTimber.pre`. Tweaks: "Game/Areas".

**See also:** [Economy.md](Economy.md) (the Base's land, workers and staffing, food), [Carriers.md](Carriers.md) (the cart that takes
the goods away), [TreeWorld.md](../Procedural/TreeWorld.md) (the tree records that the survey reads).

## The three harvest buildings

Three production buildings make the raw goods (`isHarvestType`, `harvestAreaOf`): the **Farm** makes FOOD from Field
tiles, the **Quarry** minerals (stone) from Mine tiles, the **Lumberyard** fuel (wood) from Timber tiles. **A harvest
building makes NOTHING by itself**: its workers bring it in from the painted tiles of its area. None needs energy.

## Area tiles

**AN AREA IS PAINTED TILES, NOT STRUCTURES** (`Areas.cpp`; `StructureSystem::m_areas`: grid cell → `AreaTile`, with a
kind - `EAreaKind` Field / Mine / Timber - and a team).

* A tile has no roster entry, no cell in the occupancy hash, no health and no cost: **nothing attacks it, it needs no building, and
  a structure placed on its cell replaces it** (`insertCells` → `eraseAreaTile`; `cellsFree` never sees a tile).
* The three area items are `EStructureType`s (`AreaField` / `AreaMine` / `AreaTimber`, `isAreaType`) only so the hotbar, the names
  and the hover cards treat them like any item: no structure of those types ever exists (`placeStructure`, `mirrorPlace` and
  `loadFrom` refuse them).

### Where a tile fits (`areaCellFit`)

`areaCellFit(kind, cell, team, records, ...)`: no structure on the cell (off a deposit, off the landed ship's
deck: `footprintAreaClear`), ground under it and no water over it (the sandbox world), on the Base's land, and THE KIND'S RULE
against the world's trees and rocks around (`records`, the survey below):

| Kind | Rule |
|---|---|
| **Field** | no tree and no rock within "Field clearance from trees and rocks (m)" (2.5; + half a rock's size) |
| **Mine** | a rock within "Mine reach from a rock (m)" (5; + half the rock's size) |
| **Timber** | a tree (dead wood too) within "Timber reach from a tree (m)" (6) |

### Painting and erasing

The Areas page (`updateAreaPaint`):

* The press anchors a corner at the aimed cell, the drag sizes a BOX (at most "Max painted box side (tiles)" 24 a side;
  `AreaMaxSide` 30 is the wire's limit), the release paints **every tile of the box that fits**. No place range.
* While the box is open, a cross marks each tile that will be painted, and the HUD line "Land" gives the count.
* **SHIFT held at the press: the box ERASES** the team's tiles of every kind in it.
* RMB drops the box, then the item.
* Painting a tile over another kind's tile changes its kind.

### The survey: the world's trees and rocks

They come from `StructureSystem::HarvestSource` (set by the App through `GameMatch::setHarvestSource`; the sandbox world only):
`TreeSystem::surveyHarvest` VISITS each record of the tree world's CPU records in a circle, with its world position, its wood (a
tree's size against the world's average tree; dead wood too), its stone (a rock's longest axis, m) and a weight (a tree species'
`Wood` key) - Procedural, "World records" in [TreeWorld.md](../Procedural/TreeWorld.md). `surveyRecords` collects them (a bush or a
cactus gives nothing and is left out).

Those records exist only within the tree world's CPU keep radius of THIS instance's camera, and they are readable at one point of
the frame only: after the procedural updates, before `TreeSystem::kickWorldUpdate`. **So the build input asks, and the answer comes
one frame later**: `askSurvey(centre, radius)` leaves the circle in `m_survey`, main.cpp calls `GameMatch::surveyHarvest` at that
point, and the next frame reads the records. Who asks: an area box (its half diagonal + 24 m) and the Base's ghost (its build
radius).

### The op (`AreaOp`): who decides

`StructureSystem::AreaOp`: a kind, erase or paint, a team, a box (origin, w x h) and, to paint, a bit per cell.

* **The REQUESTER decides which cells fit the kind** (its own survey: the authority may be too far from the place to hold its tree
  records - a co-op trust, like the client's ground height).
* `queueAreaOp` → `applyAreaOp` in `tickAuthority`, after the placements of the tick: the authority tests the structures' cells,
  the Base's land and the team again, paints, and sends the op AS APPLIED.

### On the wire

| Event | What |
|---|---|
| **GqA** | a client's request; the event filter lets it be 160 bytes |
| **GAr** | the server's op, to every client: `mirrorAreaOp` applies it as given; a paint is idempotent |
| **GAc** | every tile is gone: a load |
| **GAh** | `[i32 cx, i32 cz, u8 bare]`: a worker changed this tile - bare: a field's load was taken; else the tile starts to grow, and the client runs the grow time itself |

The join replay and a load send every tile as row runs (`collectAreaOps` → `sendAllAreas`).

### The save

`Area <kind> <team> <cx> <cz> <cells along X> <state> <s left to grow>` nodes, one per row run of one state (`saveAreas` /
`loadAreas`; a tile under a loaded structure does not come back). The tile state is the node's 6th and 7th value: 0 a load, 1
growing + the whole seconds left, 2 bare; runs split where they differ.

**The state is saved but not replayed to a client**: a tile of the join replay, and a client's tiles after the server's load, are as
new ones (a Field bare, a Mine or Timber tile full) until the next **GAh** for the tile.

### The look

* One render-only entity per tile (`areaField.pre` / `areaMine.pre` / `areaTimber.pre`: a flat plate just under a cell's size, in
  the area's colour), on the ground at the cell's centre and TILTED to the ground (`poseAreaTile`: the slope from two more height
  samples).
* **Every tile's entity is a child of ONE World root** (`m_areaRoot`, `terrainroot.pre`), so the World's root list - which every
  unit sweep walks - does not grow with the tiles.
* A tile painted where this instance has no terrain collider stands on the coarse ground first (`AreaTile::exact` false);
  `tickAreas` probes 16 of those every 0.5 s and puts them on the real ground when the collider is there.

## The workers

`tickGatherers`, authority, before the carriers; `m_gatherers`. A built harvest building with a tile of its area in reach has
`workersNeeded` ("Workers: lumberyard, quarry, farm", 4) x the team's staffing workers out (rounded). They are part of the team's
JOBS (see Workers in [Economy.md](Economy.md)); each is a `carrier.pre` entity of its own, like a carrier: no body, nothing hurts
it, not in a save, the authority's only. **A leg** (`walk`) is the ground sampled every 2 m from its start to its end, once, by rays on
main (`Gatherer::leg`); its `GameWalkerComponent` walks that polyline in the entity pass, as for the carriers ([Carriers.md](Carriers.md)).

### A worker's trip

1. **At the building.** Every second a worker at home looks: is there a FREE tile (no claim, not growing; one with a load only
   while the building's store is not full, a BARE field always) of its area and team within "Game/Areas" "Worker range (m)" (48,
   flat) of the building? It takes the nearest one and CLAIMS it (`AreaTile::claim` = the worker's id): **a tile holds one worker
   at a time**, so more tiles let more workers work at once. A full store keeps the workers at home until the cart takes the goods
   away.
2. **The walk.** Straight from the building to the tile, OFF THE ROAD, at the carriers' "Walk speed (m/s)", on the ground (one
   height sample a tick; the coarse ground far from every camera). Buildings and walls do not stop it (it has no body). It leaves a
   track in the snow.
3. **The work.** On the tile for "Work time per load (s)" (12), then it has a load: "Field load (food)" 3, "Mine load (stone)" 4,
   "Timber load (wood)" 4. The claim ends at that moment; a Mine or Timber tile REGROWS, a Field is BARE again.
4. **Back.** It carries the load to the building (shown in its hands) and puts it into the building's store (food: store index 4;
   stone: 2; wood: 1), which holds "Game/Areas" "Harvest building store" (100). What does not fit stays in its hands: it waits at
   home and puts it in when there is room.

Special cases:

* **A lost tile.** A tile that is erased, repainted or built over while its worker walks to it or works on it: the worker goes home
  with nothing.
* **Fewer workers.** When the building has more workers out than it should (production took a worker, the tiles are gone, it became
  rubble), a worker is removed when it is next at home; a worker whose building is gone is removed at once.

### Seeding a Field

**A FIELD needs seed before it grows.** A new Field tile, and a Field that gave its load, is `bare` (`areaFieldBare.pre`: dark
soil). A Farm's worker walks to a bare tile like to one with a load, works "Field seed time (s)" (6), and the tile then grows
(`startAreaRegrow`).

* **After a seeding the worker goes on** to the free bare field nearest to where it stands (in its building's range), with no walk
  home between; with none left it goes home with nothing.
* So a field's cycle is seed → grow → harvest → bare, and each load costs two trips.
* A worker seeds while the Farm's store is full too.
* A new Mine or Timber tile is full, and those regrow by themselves.

### The regrow: the income limit

A seeded Field, and a Mine or Timber tile that gave its load, is `regrowing` until `readyAt` on the area clock (`m_areaClock`, s of
`tickAreas`): "Field / Mine / Timber regrow time (s)" (120 each; 0 = none).

* No worker takes it in that time, and its visual is a small plate (`areaFieldUsed.pre`: green, the crop; `areaMineUsed.pre` /
  `areaTimberUsed.pre`: dark; a prefab of its own, because `World::spawnTemplate` takes no scale from the caller).
* `tickAreas` (every instance, each 0.5 s) makes the tiles of `m_areaRegrowing` ready again. A client runs the time itself from
  **GAh**.
* **This is the income limit:** a building gets at most tiles in reach x load / regrow time, however many workers it has.

### The income of one worker

ONE worker brings load / (work time + 2 x distance / speed): a Lumberyard worker with a tile 20 m away brings 10 wood every
17.4 s. **Nothing removes a tree or a rock, and a tile never runs out.**

## The cart takes the goods away

**A harvest building's own good leaves only as a CART, from a FULL store to a storage** (`isHarvestGood`; `carrierSendGood` gives no
load on foot for it).

* `transportAmount` with such a source: the store holds a cart ("Cart load", 100) or is full; the load is a cart at most, at most
  the room of the target (a storage of the good: the Storehouse, for stone the Beacon too), whatever the fills and the store
  priorities.
* The pass sets `Ref::transportReady` (one storage of the good in the team is enough), the job-pick cost is 0, and the trip is the
  storages' cart trip (The cart in [Carriers.md](Carriers.md)). The consumers get the good from the storages.
* A walker still takes stone on foot from a Quarry for build and repair work (`carrierHoldsStone`).

## Labels, badges and the ghost

* `Ref::areaTiles` (every instance, `tickAreas`: counted when a tile or a structure came or went, and every 3 s) is the tiles of its
  area in a building's reach, and `Ref::areaReady` those of them that do not regrow (as old as the last count).
* The selected building's label has a "<Area> tiles ready R / N" line, and with 0 the building carries the badge **"No field in
  reach" / "No mine in reach" / "No timber in reach"**.
* The building's ghost draws its worker range and the HUD line "Land" gives the tiles it would reach; `drawDebug` draws the range of
  the built harvest buildings while that building or its area is on the ghost, or the building is selected.
