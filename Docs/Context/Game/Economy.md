# Economy: the Base's land, workers, food

What the base-building economy is made of: where a team may build (the player-placed Beacon and its circle), the population of
workers that production runs on, food and who eats it, the buffers of the buildings, and the HUD's status panel.

**Code:** `Code/Game/Private/StructuresEconomy.cpp` (`tickProduction`, `updateStaffing`), `Code/Game/Private/StructuresPlacement.cpp` (`baseFit`,
`stockBase`), `Code/Game/Private/Structures.ixx`, `Code/Game/Private/StructureTypes.ixx`, `Code/Game/Private/Match.cpp` (`updateHud`). Tweaks: "Game/Economy", "Game/Population",
"Game/Construction" (`Code/Settings/Private/Game.cpp`).

## The economy docs: to change X, read Y

Read the Game overview ([CONTEXT.md](CONTEXT.md)) first.

| Doc | What is in it |
|---|---|
| this file | The Base's land, the build bar, workers and staffing, food (Houses, Barracks), buffers, the HUD's status panel |
| [Areas.md](Areas.md) | Field / Mine / Timber tiles: painting, the survey, the harvest workers (Farm, Quarry, Lumberyard), seeding, regrow |
| [BeamLight.md](BeamLight.md) | Light (energy) on beams: Mirrors, Hearths, Crystal stores, Lenses, the hub networks, how beams are drawn, fields that sleep by day |
| [Carriers.md](Carriers.md) | The walkers on the Road: loads, carts, build and repair work, the job pick, the road graph, the urgent needs |
| [Munitions.md](Munitions.md) | Cannon, Ballista, their crews, Ammo works, Ammo store |
| [Armory.md](Armory.md) | Armory, guards, arrows, Watch post, Mage tower |
| [Wards.md](Wards.md) | Resist / Absorb / Retaliate wards on walls |
| [Transport.md](Transport.md) | The cable transport (cells on cables) and the physical cables: networks, the cell hash, crossings |
| [Construction.md](Construction.md) | Blueprints, rubble, materials, the Builder's hut, health per type, the placement grid and its tests, the buildings' shapes |
| [Walkway.md](Walkway.md) | The road pieces that are more than a road: Bridge and Gate on water, the Walkway (deck, stairs, tilt) |

The hotbar pages are in [Hotbar.md](Hotbar.md); how the buildings behave (emplacements, barracks, store priority) and their health
labels in [Structures.md](Structures.md).

## The Base's land (the sandbox world)

**The players PLACE the Base** (the Beacon; the build bar's only item until it stands): one per team, free and built at once, from the
ship's deck or on foot. Its ghost has NO place range (`computeAim`: it goes where the aim meets the ground). The flat
maps spawn their Bases at the start (`spawnBase`), so there the item is refused (`EBaseFit::HasBase`).

### The rule: build inside the Beacon's circle

`StructureSystem::setBaseLand` (on in the sandbox world): a team builds, and paints areas, only within **"Game/Construction" "Base
build radius (m)"** (100, flat on the map) of its Base.

* **The test** is `baseFit(type, pos, team)`, at aim (`Aim::base`: a red ghost, and the HUD's "Can't build" line: "place the
  Beacon first" / "outside the Beacon's circle" / "the Beacon stands already") AND in `placeStructure` and `applyAreaOp` (the MP
  seam).
* **The ship's deck is not land**: `placeShipStructure` does not ask for the circle, and the Base and the areas do not go on the
  deck (`isShipPlaceableType`).
* **NOTHING is built before the Beacon**: no building, no road, no area, and nothing on the deck (`baseFit`'s NoBase,
  `applyAreaOp`, `placeShipStructure`).

### The build bar

* **While the team has no Beacon, the build bar holds the Beacon ALONE** (`GameMatch::beaconFirst`: every page's list is
  `c_beaconItems`, under one tab "Place the Beacon").
* **Once it stands it is on no page** (`c_resourceItems` does not have it).
* `updateModeSwitching` sees the change (`m_beaconFirstWas`): nothing stays armed and every page opens on its first item.

### What the ghost and the build UI show

* The Base's ghost draws the circle on the ground (`drawGroundRing`: a debug ring whose points stand on the terrain) and the HUD
  line "Land" lists what stands in it: "N trees, M rocks" (the survey, see [Areas.md](Areas.md); "surveying..." until it answers).
* With the build UI open, `drawDebug` draws the same circle around the Base that stands.

### Free and built at once

**A placed Base is FREE and BUILT AT ONCE** (`placeStructure`: no blueprint; "Beacon cost" 0). `stockBase` gives it the war chest
("Start minerals"), the start food and a full light store at that moment. A built Base cannot be deleted, so its place is final.

### What waits for the Base

**No wave comes while no built Base of team 0 stands** (`GameMatch::update`). `m_basePos` (the waves' home, the bake slice, the
physics focus) follows it from the moment it is placed. The beacon, the faction layer and the enemy outposts all start from the
Base's place ([CoopLight.md](CoopLight.md), [CoopEvents.md](CoopEvents.md)).

## Workers: production runs on population, not on light

**Light runs the fields and the machines of defence** (emitters, the turret, the medic station, the wards). The barracks runs on
food (below). **Production draws none:** the Lumberyard, the Quarry, the Farm, the Fabricator and the Constructor hold no energy
store and have no power port (`energyCapacityOf`, `consumerDraw`). They and the Generator need WORKERS
(`StructureSystem::workersNeeded`, "Game/Population" "Workers: ..." 4 / 3 / 2 / 1).

* **A team's workers** = "Base workers" (10) + "House workers" (5) for each BUILT House with food, 1 for a House with none.
  **Its jobs** = the sum over its built production buildings (`updateStaffing`: in `tickProduction` on the authority, in
  `tickMirror` on a client).
* `staffing(team)` = workers / jobs, at most 1. **Short of workers, every production rate of the team scales by it**:
  the fabricator's output and its wood draw, the generator's output, the constructor's rate - and the NUMBER of workers
  each harvest building (lumberyard, quarry, farm) has out on its tiles ([Areas.md](Areas.md)). No building stops alone.
* The HUD's "Workers" group shows the workers (red, with the number short, when the jobs pass them) and what they do; every
  production building then carries the "Short of workers" badge.
* `powered` on a production building means "it works": always for the lumberyard, the quarry, the farm, the constructor
  and the generator, and "it paid its wood" for the fabricator.
* A House ALSO still raises the population cap of the nearest barracks (see [Structures.md](Structures.md)).

### Defence before the harvest

`updateStaffing`, the authority (the alarms are its own).

* **The defence's call** = the workers the alarmed guns and Armories ask for in all: a gun that can fire (`ammoReachable`, not on
  the flying ship) its "Crew" (2), an Armory / the Beacon its "Guards" (10), a Mage tower its mages (5) - one that waits after a
  guard left (`guardHold`): the guards it has.
* **The harvest buildings give up that many jobs** (at most all of theirs): the team's jobs go down by it, so those workers are
  FREE (walkers: crews, guards, the urgent loads), and each harvest building has `workersNeeded` x staffing x (1 -
  `m_harvestCut`) workers out.
* A harvest worker leaves when it is next at home (it ends its trip first). The other production keeps its workers. With no alarm
  the cut is 0.

## Food

**FOOD is the fifth good** (`GoodFood` = 4, `GameStructureComponent::NumStores` 5; `GoodLast` bounds the carriers' goods loops):

* **made** by the Farm (its store: "Harvest building store");
* **banked** by the Storehouse ("Storehouse food capacity" 1000), and by the Beacon ("Base food capacity" 1000; a new Beacon holds
  "Start food" 200, `stockBase`);
* **moved** by carrier only (`transportRoleOf` medium 4: Farm Producer, Storehouse and Beacon Storage, every other holder a
  Consumer).

Synced in GSt (a byte per structure, of its per-instance capacity, and the team totals), saved as `Food`. The HUD counter "Food" is
the team's food in its Storehouses and its Beacon.

### Who uses food

Two users, both food Consumers: a walker brings it by road from a Storehouse. Which walker goes, and that a hungry House comes
before the alarm: "The urgent needs" in [Carriers.md](Carriers.md).

* **A House eats.** It holds "Game/Population" "House food store" (10) and uses "House food use / min per worker" (0.5) for
  each worker of its tier (`houseTierWorkersOf`: 5 / 8 / 12, so 2.5 / 4 / 6 a minute; `tickProduction`).
  **With no food it gives ONE worker** (`houseWorkersOf`, in `updateStaffing`: the team's worker count; every
  instance, from the synced store), and it carries the badge "No food". A new House is empty. A storage tops it up when it is
  under half full.
* **A Barracks trains with food.** Its food capacity is the selected unit's cost ("<Type> food cost", `spawnEnergy`, stamped per
  instance in `stampTuning`), and **its food store is the BUILD BAR**: a full one is a unit (`GameStructureComponent::update`),
  with no timer and no light. A storage sends it food whenever a load fits (not only under half full), so the build time is the
  walkers' trips.
* **Whole ones.** Food, like munitions, goes in whole units, as many as the target's room (at least 1, a load at most): a House is
  topped up and a Barracks' store is filled to the last one. A storage sends food from 1 in its store.

## Buffers: what each building holds

* The lumberyard (fuel), the quarry (minerals) and the farm (food): "Harvest building store" 100.
* The consumers: "Internal buffer" 30.
* The shield emitters hold deeper stores: "Emitter buffer" 50, "Bastion buffer" 150 (the emitter restart charge clamps to each).
* "Generator buffer" 30, "Generator fuel tank" 30, "Battery capacity" 1500. A generator burns its tank only while its buffer has room
  (a full buffer is export-limited, so it burns nothing).
* **A barracks holds no light and no minerals: its FOOD capacity is the selected unit's cost** and that store is the build bar
  (Who uses food, above).

Lumberyards, quarries, farms and fabricators fill their OWN buffer and **stall when full** (a harvest building's workers then wait
at home). Only what sits in Mineral silos and the Base is SPENDABLE (a per-team cache recomputed per tick; spending drains silos
first, Base last).

## The HUD's status panel

`GameMatch::updateHud`; the groups are `Group|Label` names, see The status panel in
[`Docs/Context/Core/CONTEXT.md`](../Core/CONTEXT.md).

| Group | Entries |
|---|---|
| Player | bars: Health, Staff light, Stone (the stone the player carries) |
| Light | bar Stored (the Crystal stores and the Beacon); "In / out per s" (`energyGenPerSec` / `energyUsePerSec`, both smoothed over ~2 s; below) |
| Workers | "All" (red, with "(short N)", when the jobs pass the workers), and what they do now (below) |
| Stores | what the STORES hold, not the buffers of the buildings that make or use a good (below) |
| World | Time, Sun (co-op, the authority) |
| Enemy | Alive, Next wave power, Next wave in (s) (at night) |
| Hint (the lines at the top centre) | Build (the keys of the build UI), Can't build, Land, Ship, Flag, Beacon ("not placed") |

**Light, in and out:**

* **IN** = what the producers put into their stores each tick (Mirrors, Hearths, the Beacon's own field share), so a producer with
  a full store counts 0.
* **OUT is MEASURED**, not summed per user: in - the change of all the light in every structure's store since the last tick
  (`tickProduction`'s totals). So it counts every user, whatever code pays - the fields, the turret's shots, the medic's heal, the
  wards, the Ammo works, a player's staff - and a store destroyed with light in it. A tick where the roster changed is not
  measured. (Tried a sum over the users, dropped because the ones that pay outside `tickProduction` - turret, medic, wards, the
  staff - were missing.)

**Workers, what they do now** (the authority only, `StructureSystem::workerBreakdown`), two kinds to a row: "Harvest / production",
"Carrying / building", "Guards / gun crews", "Waiting / at home".

* Harvest = the workers out of the harvest buildings; production = the other jobs as staffed.
* The walkers count by their state and load (waiting = on the road with nothing in hand); at home = the rest.

**Stores:** Stone (`minerals(team)`: the Storehouses and the Beacon), Wood (the Storehouses and Wood stores), Food, Munitions as
"N + M in guns" (N: the Ammo stores and the Ammo works' buffer; M: in the Cannons and Ballistas). Wood and munitions are summed in
the HUD from the structures' stores, which every instance has (GSt).
