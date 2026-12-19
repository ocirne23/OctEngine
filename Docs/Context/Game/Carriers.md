# Carriers: wood, stone, food and munitions on the road

The walkers that carry goods along the Road: who becomes a carrier, how it picks a job, loads on foot, carts between stores, build and
repair work by workers, the urgent needs (hungry Houses, empty guns), and the road search and its cost.

**Code:** `Code/Game/Private/Carriers.cpp` (`tickCarriers`, `carrierReadySlice`, `carrierDispatch`, `carrierJobCost`, `findRoadTarget`),
`Code/Game/Private/RoadGraph.cpp` (`roadAt`, the road graph, `roadSearch` / `roadSearchBest`), `Code/Game/Private/Structures.ixx`.
Prefab `carrier.pre`, road `cableConveyor.pre`. Tweaks: "Game/Carriers"; buffers in "Game/Economy".

**See also:** [Economy.md](Economy.md) (workers, food), [Areas.md](Areas.md) (the harvest workers and their cart rule),
[Munitions.md](Munitions.md) (gun crews), [Armory.md](Armory.md) (guards), [Construction.md](Construction.md) (blueprints, repair),
[Walkway.md](Walkway.md) (Bridge, Walkway: road pieces too).

## The rule: goods walk, only energy rides a cable

**With "Game/Carriers" "Enabled" (the default) only ENERGY rides the cable transport** ([Transport.md](Transport.md)). Fuel (wood),
minerals (stone), MUNITIONS (`GoodMunitions`, store index 3) and FOOD (`GoodFood`, store index 4) - no cable carries the last two at
all - move by WALKERS (`Carriers.cpp`, `StructureSystem::tickCarriers`, authority, after the constructors). `transportInject` skips
every slot of medium 1 and 2, so those cables hold and move nothing. The pipeline is off the hotbar; the conveyor is the **Road**.

The delivery RATE of ONE walker is load x speed / (2 x road length), and a job takes walkers until its loads no longer wait: throughput
holds over a long road, for the price of workers.

## The Road

* **What is road:** BUILT `CableConveyor` segments and `CrossingConveyor` pieces (`roadAt`: the cell's occupant or the cable under a
  crossing). A blueprint is no road.
* **A built GATE with road on two opposite sides** (+X and -X, or +Z and -Z) is road too, at the middle height of the two (its sides
  are tested without the gate rule, so two gates side by side do not ask each other): the walkers pass through a wall's gate.
* **A LANDED SHIP's free deck tiles are road too** (at the deck top), so the buildings on its deck are on the road and a road up to an
  entrance in its rail joins the deck ([Ship.md](Ship.md)).
* **The look:** `cableConveyor.pre` + `Models/roads.obj` (hand-written): cobblestones, 5 cm high with a bevel, a road 1.2 m wide. The
  hub is the centre patch of stones (`RoadHub`); each of the four arm children is a strip of stones from the patch to the cell edge
  (`RoadArmX` / `RoadArmZ`, centred meshes moved to ±0.83, no rotation), shown toward what the segment joins. So an end, a straight, a
  corner, a T and a crossing each get their shape, and two neighbour cells' strips meet in one joint on the cell edge.
* **Badge "No road":** a building that moves wood or stone and touches no road (`attachedMask` bit 2), or a House that touches none (its
  workers cannot go out).

### The road is gone

Every tick, a walker whose road cell is no road any more (destroyed to rubble, removed) moves to a road cell NEXT to it. A standing one
(waiting, working, guarding, crewing) stands there. A walking one is put on that cell and finds a new way to where it was going (its
job, its target, its home; a guard: a new post; a crew: its gun or its munitions); with no way there it goes home. With no road cell
next to it the walker is removed, and the dispatch sends a worker again at its next pass.

## The walker

* **Who walks:** a walker (`m_walkers`, a `Walker`) is one FREE WORKER of its team: workers - production jobs (see Workers in
  [Economy.md](Economy.md)). It comes out of a House or the Beacon that touches a road (`touchesRoad`), at most "House workers" / "Base
  workers" per building. The HUD's "Workers" group counts them by what they do (`workerBreakdown`).
* **The entity:** `carrier.pre`: render-only, `Global true`, no physics and no unit sim; the tick writes its `pos` / `rot` (it faces its
  walking direction: an entity's forward is -Z) and shows its LOAD (the prefab's second child, held in front of the body) only while it
  carries one on foot. On a transport trip it pulls the CART (the children from the fourth on; the third is the cart's load, shown while
  the cart is full), out and back. On foot with munitions the MUNITIONS crystal (child index 7) shows in its hands instead of the load.
* **Removed** when it arrives home, when its house is gone, or when no road leads home.
* The per-building counters (`Ref::walkers`, `walkersIdle`, `homeWalkers`) are counted from `m_walkers` at the top of every tick, so a
  removed building needs no bookkeeping.
* **The trip:** the load leaves the store at departure. The walker goes at "Walk speed (m/s)" (3.5), unloads what fits, walks the same
  path back to the pickup, and puts the rest back into the job's store.

## Jobs: who sends, and who gets a walker

**A TRANSPORT JOB is a building that SENDS goods** (`carrierSendGood`, by `transportRoleOf`):

* a PRODUCER sends when its store holds a load ("Load", 10) or half its capacity (not a harvest building's own good: that leaves as a
  cart, see [Areas.md](Areas.md));
* a STORAGE (Storehouse, Base) sends a load only to a CONSUMER that is under half full.

A walker goes to the job's road cell (the PICKUP) and STAYS: load, deliver, come back, wait there.

### The job pick (`carrierJobCost`)

A walker takes the job of the LOWEST cost = the road cells it walks there + the job's own cost:

* **0** for a load to send (`Ref::sendReady`) or a CART (`Ref::transportReady`, below) with no walker waiting at it or on its way (so a
  long road gets MORE walkers, up to "Max walkers per building" 6);
* **12 cells** (`c_minorJobCells`) for build or repair work (below) or a producer with no walker at all.

So a nearer minor job wins over a load more than 12 cells farther away. `roadSearchBest` is the search: breadth first, it stops once the
walk alone passes the best cost (`roadSearch`'s 2 / 1 goals run on it too).

### The readiness slice and the ~1 s dispatch

**The readiness slice** (`carrierReadySlice`, every frame) checks a SHARE of the roster - `ceil(roster x frame time / 1 s)` structures,
round the roster - so each structure is checked about once a second WITHOUT a one-frame spike (each check is a road search). Three
steps: SERIAL - pick the slice, reset its flags, build what the checks read lazily (the road graph, the near-storage fields of the goods
the slice's storages send); PARALLEL - ONE TASK PER SEARCH (`ReadyTask`, `runReadyTask`; a `parallelFor` of grain 1 at HIGH
priority, "Carrier readiness checks": the main thread waits on it), each task searching with its own `RoadSearchContext`
(`m_readyContexts`, installed in the pinned `thread_local` `t_roadContext` that `roadSearchBest` takes first; a search never waits).
Phase A: a gun's checks, an armory's alarm, a storage's send search per good (a producer's load needs none), a cart search per good;
then serially a send found on any good, and the cart of the FIRST good with a taker. Phase B: build and repair, only where nothing is
to be sent; then serially the finds, and the build finds merge into `m_buildFoundCycle`. Its team gates (blueprint and repair work
waiting, the storages per good) are one roster scan when a cycle starts, not every frame. It sets a
gun's and an armory's alarm, a gun's `ammoReachable` / `homeReachable`, and `sendReady` (a storage: only with a hungry consumer on its
road), `buildReady`, `repairReady` (only while the team found no build work in this cycle or the last) and `transportReady`.

**The dispatch** (`carrierDispatch`, ~1 s, and within 0.25 s after a placement; at once on a ship join / leave). **The team's workers
are ONE POOL**: which House a worker lives in does not matter, only the count. Free = workers - jobs (`updateStaffing`):
* **Too many on the road** (production took workers): the team DISMISSES the extra walkers, the waiting ones first; a dismissed walker
  goes home when it is next idle.
* **Free workers left:** one scan of the roster lists the team's open jobs, most urgent first - a food holder while a house is hungry
  (`feedJob`), a gun's crew (`crewWanted`), a guard (`guardWanted`), then the carrier jobs by `carrierJobCost`. Each job gets ONE road
  search, FROM THE JOB to the nearest House or Beacon of the team, and its workers walk that path out of that house (as many as the job
  still wants: a guard post takes several). At most 32 a pass per team. The cost is one search per job served, not five per house.

### What runs off the serial loop

* **The walking is the walker's component's** (`GameWalkerComponent`, the parallel ENTITY PASS; [Entity GameComponents.md](../Entity/GameComponents.md)):
  the serial loop's movement block takes last pass's step while `along` is as handed, acts on an arrival, and hands the leg for this
  pass (`handLeg`). The load visuals stay serial. A walker so sees its arrival a tick after it happens. The gatherers walk the same way
  ([Areas.md](Areas.md)).
* **The guns** are their structure components' (`GameStructureComponent::tickGun`, the entity pass): `tickCannons` only stamps each gun's
  crew and turns last pass's `GunShotRequest`s into `cannonShots` ([Munitions.md](Munitions.md)).
* **The guard shots** (parallel, "Guard shot plans", before the serial loop): every guard due to shoot this tick plans its shot
  (`planGuardShot` into `Walker::plannedShot`: the target search with its sight rays, the arrow's lead and arc rays); the guarding branch
  takes it (`shotPlanned`), and the arrow, the hit and the seed stay serial.
* `refresh`'s `stampTuning` ("Structures stamp"), the Builder's huts' picks ("Builder targets") and the rubble and upgrade-site enemy
  checks ("Structures rubble checks") are `parallelFor`s. A ray in them is legal: Physics CONTEXT.md, the query thread rule.

Decisions, spawns and removals stay serial.

### Waiting at the pickup

* The first walker in line at a pickup (`Ref::waitRank`) loads; it looks for a load every 0.5 s. A walker BEHIND another one takes other
  work on its road network at once (the job pick).
* The first in line leaves after 3 s idle (`c_idleLeave`): a producer's own walker only for a load or a cart that waits elsewhere (its
  producer fills again), any other one for any job.
* After 20 s idle a walker goes home, except the one walker of a producer.

### After a trip

**An EMPTY walker at the end of a trip picks its next job from there** (`pickNext`: after a delivery that took the whole load, and after
build or repair work that used it up), instead of always walking back: its own pickup costs the walk back (+ 12 cells when nothing waits
there), every other job its job-pick cost. So a cart that empties into a store with loads waiting takes one of them at once. A walker with
goods left (the target was full or rubble) or a dismissed one walks back.

## The urgent needs: before the alarm

`urgentNeed(ref, good)` is the ONE test for all of them, in the order of `c_urgentGoods`: food, wood, munitions, stone (an Ammo works or a
Builder's hut). A walker that is
first in line at a building that holds any of these goods for an urgent need stays out of the alarm (the Armory's and the guns' calls).

### Food: empty houses first

A walker that is first in line at a building that holds food (and is no consumer of it) looks FIRST for a HUNGRY House of its team
(`houseHungry`: under a quarter of its food store, with what is on its way; `CarrierWork_Feed`: a search mode of `carrierAccepts` only, the
trip is a goods trip) - before the urgent cart, the loads, the cart, build and repair work. The search runs only while the team has such a
house (`hungryHouse`).

* **Food goes before the alarm:** while the team has a hungry house, that first walker does not leave for an Armory or a Cannon, and a new
  walker from a House or the Beacon goes first to a building that holds food and has no walker (`feedJob`), then to a guard post or a gun.
  (Without this the alarm took every walker, the houses ran empty, and each gave one worker.)
* **A house's own worker:** a walker whose own House is hungry takes food HOME from its pickup whatever its place in line (`tickCarriers`,
  the waiting branch: a path from the pickup to its home, a load as big as the home's room). The dispatch sends no worker to its own house
  first: a worker's house is only where it walks out.

### Wood: Hearths too

The same rule holds for WOOD for a HEARTH short of it (`hearthShort`: a Generator under a quarter of its wood tank, with what is on its
way, while its team's light stores - Crystal stores and the Beacon - are under 98 % full: `m_lightFull`, `updateStaffing`). Any building
that holds wood and is no consumer of it feeds the hearth, a Lumberyard too (on foot, a load).

### Stone for the Builder's huts: by cart

**A BUILDER'S HUT SHORT OF STONE** (`builderShort`: built, under half of its stone store with what is on its way) is an urgent need for stone,
so any building that holds stone and is no consumer of it feeds it before the loads, the carts and the build work. **Its stone comes by
CART** (`cartTaker`): a stone trip to a Builder's hut, urgent or not, takes up to "Cart load" (100), as much as the source holds and the hut has
room for (a walker's load when the room is no bigger). `Walker::cart` (a Transport trip, or such a trip) shows the cart; the trip is a goods trip.

### Munitions, and stone for the Ammo works

* **A GUN OUT OF AMMO** (`gunOutOfAmmo`: a Cannon or a Ballista with no munition in it and none on its way; not on the flying ship) gets
  munitions from any building that holds them (an Ammo store, the Ammo works).
* **AN AMMO WORKS SHORT OF STONE** (`ammoWorksShort`) gets stone, by how much the team needs munitions made: `m_ammoNeed`
  (`updateStaffing`) = the empty share of the team's Ammo stores, and 1 while a gun is out of ammo (so with no munition in any store the
  works comes first). From a need of 0.25 on, the works' stone buffer is kept over need x 0.75 (a quarter at least) of full, with what is on
  its way.

## Where a load goes (`findRoadTarget`)

`findRoadTarget` = `roadSearch` with the takers as the goal: ONE breadth-first search over the road cells from the walker's cell (4096 cells
at most). The result is also the walking path (cell centres). Same team, built.

* **The first TAKER with room that a road cell touches wins - a storage as much as a consumer**, so a load stops at the nearest storehouse
  and that storehouse's own carriers feed the consumers farther on (a consumer first, whatever the distance, sent every load past a near
  storehouse to a far one).
* **A STORAGE feeds a consumer only from the NEAREST store**: a consumer counts for a storage's load only when no other storage of the team
  that holds a load of the good is 2 or more road cells nearer to it (`nearerStorage`, a lookup at the road cells round the consumer into
  the NEAR-STORAGE FIELD, `nearField`: per team and good, built at most once a tick, ONE breadth-first search from EVERY storage that can
  send a load, keeping the two nearest distinct storages and their steps at each road node; any storage but the source within the steps
  decides. Tried one search out from each consumer instead, dropped because a storage's check nested a full search per consumer: 22 ms
  frames) - so a consumer is fed
  from the store next to it, not from whichever store's walker looks first.
* **A taker counts only when the WHOLE load fits** (`carrierAccepts`): the load the source would send against the taker's room, less what
  other walkers already carry to it (`Ref::goodsIncoming`, counted fresh each tick, every good) - a hearth that misses one wood is no target
  for a full load. That is why the buffers hold several loads ("Internal buffer", "Generator fuel tank", "Generator buffer": 30).
* **MUNITIONS are the exception**: whole ones, a load as big as the room (at least one), so a cannon is topped up and not only refilled when
  empty. Food goes in whole ones too (Who uses food in [Economy.md](Economy.md)).

## The cart: TRANSPORT between stores

**As important as a load** (an emptied store makes all the work around it fetch from far away): a CART load ("Cart load", 100) from one
STORAGE to another one of the same good, and between storages only (`transportRoleOf` Storage on both ends: wood between Storehouses and Wood
stores, stone between Storehouses and the Beacon) - it evens out the fill of the stores of a base. (A harvest building's goods leave by the
same trip: [Areas.md](Areas.md).)

* **How much:** `transportAmount(source, target, good)`: the fills (store over capacity; the target's with `goodsIncoming`) must differ by
  "Cart min fill gap" (0.15) or more (a Storehouse holds 1000 wood and 1000 stone: "Fuel tank capacity", "Mineral silo capacity"); the load is
  what makes the two fills equal, at most a cart, at most what the source holds and the target has room for; under 0.2 of a cart there is no
  trip.
* **Two stores of different PRIORITY** (Store priority in [Structures.md](Structures.md)): the cart goes only from the lower rank to the
  higher one and takes all it can, whatever the fills.
* **Where to:** `carrierAccepts` with `CarrierWork_Transport` is that test, so `findRoadTarget` gives the NEAREST such storage by road.
* **The job:** the pass sets `Ref::transportReady` on every storage that has such a trip, whatever its other work (only when the team has two
  storages of the good); its job-pick cost is 0, like a load.
* **The order at the pickup:** the first in line tries the loads, then the cart, then a blueprint, then a repair - **the cart FIRST when it is
  URGENT** (`Ref::transportUrgent`, the pass: the nearest such store's fill is lower by "Cart urgent fill gap" (0.2) or more).
* The trip is a goods trip: unload what fits, bring the rest back.

## Build work

**A walker with no other load BUILDS**: it carries stone to the BLUEPRINTS on the road - buildings, and pieces of the road itself.

* **The need:** `blueprintNeed` = the stone a blueprint still needs (`investMaterials`' price) less what the walkers already carry to it
  (`Ref::buildIncoming`, counted fresh each tick).
* **The job:** the pass sets `Ref::buildReady` on a building that holds stone and is no consumer (`carrierHoldsStone`: a store, the Beacon, a
  quarry) with a blueprint on its road; its job-pick cost is 12 cells (`carrierJobCost`), so a waiting LOAD or cart gets the walker first
  unless it is more than 12 cells farther away.
* **At the pickup** the first in line tries the loads, and only then takes a load of stone to the nearest blueprint (`findRoadTarget` with
  `blueprints`: `carrierAccepts` then takes ONLY blueprints, never one otherwise).
* **At the blueprint it STAYS AND WORKS** (`Walker_Working`): its stone goes in through `investMaterials` at "Build rate (stone/s)" (2), until
  the load is used up or the blueprint takes no more (built, gone, or rubble with an enemy near); `buildIncoming` counts its load during the
  work too.
* **What is left goes on to the NEXT blueprint** from there (a road piece that was just built is road for that search, so one walker lays a
  painted road piece by piece), and the rest goes back to the pickup by a new search from there.
* A blueprint is found only when a BUILT road cell touches it: the first piece next to a building is the player's or the Builder's hut's.

### Repair work

**The last work of all**: the same trip, to a DAMAGED built structure at the road (`repairNeed` over 0.25 stone; `ECarrierWork`: Goods, Build,
Repair - `Walker::work` says what a load is for).

* `Ref::repairReady` is set only while the team has NO build work on any road (it shares the build work's job-pick cost, so that gate puts it
  behind), and at the pickup a walker tries the loads, then a blueprint, then a repair.
* The walker works at the structure like at a blueprint, and a repair also has a health rate: the Builder's hut's "Constructor repair health/s"
  in the ratio of the two stone rates (20 x 2 / 4 = 10 health/s). What is left goes on to the next damaged structure.

## Performance: the search budget and the road graph

**A walker searches the road only for work its team has at all.** `tickCarriers` counts per team, each tick (after the pass): a blueprint that
needs stone, a damaged structure, the job-pick jobs (`carrierJobCost` >= 0, and those at 0), the storages of each good.

* No build / repair work: no build or repair search (at the pickup, and after work).
* No job but its own: no `seekJob` / `pickNext` search.
* A cart search only for a good the pickup stores (a fifth of a cart in it) with a second storage of it in the team.

A search that can find nothing walks the whole road network, so these are what keep idle walkers cheap.

**The road graph** (`ensureRoadGraph`): every road cell (`roadAt`) is a `RoadNode` with its four links - the road node on each side and the
roster indices of the structures in that neighbour cell (none across a ship's rail).

* **THE LEVELS** (`roadStepOpen`): two neighbour road cells join only when their heights (`roadAt`) are within `RoadMaxRise` (3 m: one level of
  `TierStep` and the ground's slope), or a LADDER joins them (`ladderBetween`, [Walkway.md](Walkway.md)) - a walker climbs no more than one
  level without one. A walker on a Watch post goes straight down to the road next to it, as it came up. `guardPost`'s own search tests the same.
* **The climb** (`addClimbPoints`, on every road path): between two cells more than 1.2 m apart in height (a ladder, a ward's or a deck's side)
  the walker walks to the shared cell edge, goes straight up or down there, and walks on.

* It is built again on the first search after the LAYOUT changed: `m_layoutVersion`, bumped by every `markLinksDirty` (placed, removed, built,
  rubble, the ship's deck and gangways) and at the end of a network rebuild (the walkways' deck or stairs heights). A blueprint a walker
  finishes marks the layout, so it is road for the walker's next search at once.
* `roadSearchBest` walks the links with a visited stamp per node (`RoadSearchScratch`, one per search depth), so a search does no hash
  lookup and no allocation per cell.
* `guardPost` still walks `roadAt` (a guard's own search, seldom).

## Known gaps

The walkers exist on the authority only (clients see the stores change, and their HUD shows no walkers), a save does not hold a walker (a load
on the road at F9 is lost; the walkers come out again), and demons do not attack a walker.
