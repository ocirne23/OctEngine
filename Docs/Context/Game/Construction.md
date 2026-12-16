# Construction and grid placement

How a structure comes to stand: blueprints and build progress, rubble, where the materials come from, the Builder's hut (Constructor),
health per type, the 2 m placement grid with its ground / slope / water / overlap tests, the ghost, and the buildings' models.

**Code:** `Code/Game/Private/StructuresPlacement.cpp` (`placeStructure`, `cellsFree`, `groundFit`, `actorInFootprint`),
`Code/Game/Private/StructuresEconomy.cpp` (`investMaterials`, `setRubble`, `tickConstructors`, `applyStructureTint`), `Code/Game/Private/MatchInput.cpp` (`computeAim`, the
ghost). Tweaks: "Game/Construction", "Game/Structures" ("Constructor ...", "Rubble ..."), "Game/Health", "Game/Economy" (costs, "Place
range").

**See also:** [Economy.md](Economy.md) (the Beacon's circle: `baseFit`), [Carriers.md](Carriers.md) (workers that build and repair),
[Transport.md](Transport.md) (the cell hash, crossings), [Walkway.md](Walkway.md) (Bridge, Gate and Walkway), [Ship.md](Ship.md)
(building on the deck).

## Construction: health is the progress

**Placing is FREE.** Structures spawn as BLUEPRINTS (gray tint, inert in every tick: no power, fields, income or flows; links pre-wire but
carry nothing).

> **HEALTH IS THE PROGRESS.** A ghost spawns at 1 hp, materials HEAL it at cost/healthMax per hp (`investMaterials`), and full health =
> built. The bar is blue while blueprint, and **damage literally undoes construction.** The SAME price repairs damaged built structures.

Blueprint state mirrors through a GPl built flag plus a GSt status-bits byte (bit0 powered, bit1 blueprint).

**Cheat:** "Game/Construction/Free instant build" (a Synced checkbox — **the server's value rules all players**) skips the blueprint phase.

**Unit siege drain (`GameStructureComponent::addLoad`) is SHIELD-INDEPENDENT** — collapsed units strain emitters like shielded ones.

### Health per type

**Every type has its own health**: `GameStructureSettings::health`, indexed by `EStructureType`, the "Game/Health" tweaks, through
`StructureSystem::healthMaxOf`:

| Health | Types |
|---|---|
| 1000 | the Beacon, a Wall |
| 800 | a Gate |
| 400 | a Great lantern / Barracks |
| 300 | a Light tower |
| 200-250 | most buildings |
| 150 | a House / Bridge |
| 100 | a Mirror / Lens |
| 60 / 40 | a crossing / a cable segment |

* `stampTuning` stamps it into the component's `healthMax` each tick, and `investMaterials` heals against that, so the build and repair
  price is the type's cost whatever its health.
* A unit's bite on a structure is its `StructureDamage` - by default its `AttackDamage`; the siege types author more: Elite 16, Brute 60,
  Giant 180, Titan 680 - x "Bite damage on structures mult" 0.5, `GameUnitParams::structureBiteMult`.

## Rubble

A BUILT building that the enemy destroys is not removed: `tickDamage` makes it RUBBLE - a blueprint again (inert: no production, no field,
no light link, no walkers) with `GameStructureComponent::rubble` set, its stores lost, at the health that leaves "Rubble rebuild cost (x)"
(0.5) of its cost to pay; 0 = no rubble. Everything that builds a blueprint builds it up again (the Builder's hut, the workers on the road,
a player), and `investMaterials` clears the flag when it is built. A blueprint that never stood and a crossing are removed; the Base never
dies.

`StructureSystem::setRubble` is the one seam for the flag:

* **THE LOOK** - the building's own meshes are hidden (the root node's pass mask to 0, which `EntityState::updateSelf` skips; the child
  pieces disabled) and a rubble PILE stands on its ground point (`rubble1.pre` for a 1x1 tile building, `rubble2.pre` for a 2x2 one, the
  same at scale 1.5 for a 3x3 one; `Models/rubble.obj`, hand-written; a root entity owned by `Ref::rubbleVisual`).
* **The COLLIDER is off** (a `SetEnabled` body command) - **rubble is walked over and is no target**, or a wall's rubble would block the
  enemy for ever: `damage()` ignores it, the units' bite probe skips it, and it is no Nav obstacle and no Nav source.

Its cells stay taken (Delete mode removes it). It rides GSt's status byte (bit 4) and the save key `Rubble`.

**A ROAD PIECE is rubble too** (the cable types: Road, Bridge, Walkway): broken paving (`rubbleRoad.pre`, `Models/rubbleRoad.obj`) in place
of its meshes (`updateArms` keeps the arm pieces off), no road for the carriers while it is a blueprint, and built up again like any other.
It is outside GSt, so its flag rides GCb's top bit, and the built re-send of GPl clears it.

### Rubble is not built up under attack (`rubbleBlocked`)

A living enemy unit within "Rubble safe radius (m)" (30, flat on the map) blocks every way to build it - `investMaterials` takes nothing,
and `blueprintNeed` and `fundNearbyBlueprint` skip it, so no worker walks to it and the stone goes to the next blueprint.

* **A PLAYER is exempt** (`byPlayer`, the player materials loop): it builds rubble up with enemies near; only a body on the pile stops it.
* **The enemy test is CACHED** (`Ref::rubbleUnsafe`): `refreshRubbleSafety` (authority, every 0.25 s, before the Builder's huts) runs ONE
  sphere query per pile, and a fresh pile counts as unsafe until it looks (`setRubble`); the body on the pile (`actorInFootprint`) is
  checked live.
* `fundNearbyBlueprint` sorts the candidates in reach by distance first and tests the rubble rule only down that list (a query per pile per
  hut per frame made a late game with much rubble and a large wave cost tens of ms).

## Where the materials come from

Besides the workers on the road (Build work in [Carriers.md](Carriers.md)):

* **PLAYERS** — a carried inventory ("Game/Player/Materials max" 100; **server-authoritative for ALL players**, clients receive theirs
  through the game blob), refilled within "Refill radius" (6 m) of own-team Silos, Base or Quarries at "Refill rate" (15/s) —
  `takeStoredMinerals`, so **hand-couriering a fresh dig site's buffer works before any conveyor exists** — and invested into nearby
  BLUEPRINTS only within "Player build radius" (6 m) at "Player build rate" (8/s), all "Game/Construction" tweaks.
* **The CONSTRUCTOR structure**, the Builder's hut (below).

### The Builder's hut (Constructor)

On the Emplacement page. It works from its own stone stock, which the carriers bring, and draws no light (`powered` is always true: it
runs on workers, see [Economy.md](Economy.md)); amber range ring in `drawDebug`, in build mode only - its `buildMode` input,
which also rings the Light towers' and the Searchlights' ranges. It funds the nearest own-team blueprint **OR damaged structure** within
"Constructor range" (27 m) at "Constructor build rate" (4/s). With nothing to build or repair it idles.

**The repair limit:** a REPAIR (a built structure) is also limited to "Constructor repair health/s" (20, x staffing; `investMaterials`'
`repairHealCap`): by the stone price alone a cheap structure with much health (a Wall: 5 stone, 1000 health) would repair at 800 health/s.
A blueprint has no such limit, and the workers' repair deliveries have none.

**The focus crystal aims.** The Builder's hut is a 1x1 pylon tower (constructor.pre, 3.5 m); its floating `Head` on top (a violet focus
crystal along its +X, a small stone behind it) turns toward its work at "Constructor turn speed (deg/s)" (90), and **the hut puts stone in
only while the crystal points at it** (within ~12 degrees, `turnBuilderHead`): a new job waits for the turn.

* `tickConstructors` picks the work with `findBuildTarget` (the pick `fundNearbyBlueprint` makes) and keeps it on the Ref (`buildTarget`,
  `headYaw`, `buildWorking`: stone went in this tick).
* A MIRROR derives the same from the mirrored roster (`mirrorConstructors`: the hut built, powered, with stone; `refreshRubbleSafety` runs
  there too), so nothing of it is on the wire - for a moment it can pick another job than the authority.
* While it works, `drawBuilderStreams` (every instance) draws a STONE STREAM from the crystal's point to the work:
  `Effects/builder_stones.pfx` ("Constructor stones/s", 14; 0 = none) and `builder_sparks.pfx` (1.5 x as many violet sparks), through
  `ParticleSystem::emitStream`, within 300 m of the camera. None while it repairs itself.

## Grid placement

Every placement aligns to a `GridCellSize` **2 m** world grid (odd footprints centre on a cell, even on a corner) and occupies
`footprintExtent(type, rot)` cells, within "Place range" (30 m) of the player.

| Footprint | Types |
|---|---|
| 1×1 (cables included; the Bridge and the Walkway are cables) | Emitter, Wall, Gate, Lens, Constructor, the three wards, the Watch post, the Cannon, the Ballista |
| 2×2 | FuelTank, Generator, Battery, Bastion, Turret, Searchlight, Solar, Lumberyard, Quarry, Farm, Fabricator, MineralSilo, House, MedicStation, Armory, MageTower |
| 3×3 | Barracks, Base |
| 3×1 / 1×3 | **the three crossings** — the ONE non-square footprint, by its facing |

**ON THE SHIP'S DECK** the same footprints snap to the deck's own tiles in ship space, and the free deck tiles of a LANDED ship are road
(`roadAt`): see Building on the ship in [Ship.md](Ship.md).

> A crossing's facing is quantized to ±X/±Z at `placeStructure`, and carried on GPl and in the save's `Facing` — **otherwise client
> derivation diverges on which cells it covers.** Prefab `Scale` / `HalfExtents` = footprint half, so boxes fill their cells.

**Heights** use the baseshapes variants — `CubeHalf` / `CubeQuarter` / `Pillar2` / `Pillar3` are the 2 m cube at 0.5× / 0.25× / 2× / 3×
height, origin centred: the Storehouse (Mineral silo) a two-storey warehouse of several pieces in a 6 m box, the Wall and the Gate two
overlapping `Cube`s (3 m tall: no 3 m piece exists and a scale is uniform), Battery a `CubeQuarter` dais in a 4 m box, Solar
`CubeQuarter`. `structureSpawnHeights` is each prefab's box HALF height, **so everything sits flush.**

### Refusals: overlaps and bodies

* `cellsFree` refuses overlaps at aim (red ghost) AND at `placeStructure` (**the MP seam**); its rules per cell are in
  [Transport.md](Transport.md) (The cell hash). A resource node (the flat maps) keeps its own 2×2 cells: nothing builds on the deposit.
* `actorInFootprint` (a spatial query for GameUnitComponents) refuses a placement a UNIT OR A PLAYER is standing in, at both seams.
  **Nothing moves a body out of a building**, so no building may be made around one: the ghost is red while a player stands in the
  footprint, and rubble with a body on the pile is not built up (`rubbleBlocked`). The walk-through types are never refused, and a player
  does not refuse a Gate (its collider is not on the players' layer). **It is deliberately NOT folded into `cellsFree`**, which doubles as
  the unit-spawn-point probe and must not refuse a cell just because units stand near it.

### The ground test: `groundFit` (the co-op sandbox world)

`StructureSystem::setTerrainGround`. `groundFit(type, pos, rot, outY)` runs next to `cellsFree` at aim (the ghost, plus a "Can't build" HUD
line naming the reason) AND in `placeStructure`. It casts 9 rays down onto the terrain collider (layer "Terrain") over the footprint —
corners, edge midpoints, center — and refuses:

| Result | When |
|---|---|
| `NoGround` | a ray misses (outside the streamed collider ring) — at aim no ghost at all |
| `Steep` | highest − lowest sample > "Max ground step (m)" (twice that for cable pieces). **0 = no slope limit, the default**: a building stands on any slope |
| `Water` | the physics water surface (ocean, rivers, lakes) above the lowest sample - **never for the types that stand on water** (`standsOnWater`: the Bridge, the Gate, the Walkway; [Walkway.md](Walkway.md)) |
| `Blocked` | a tree or rock world collider (layer "Vegetation", `PhysicsWorld::overlapBoxAny`) cuts the box from the lowest ground to the structure's top |

* `outY` — set on refusals too, so a red ghost stands on the ground — is the LOWEST sample for a building (the box sinks into the high
  side, it never floats over the low one) and the center for a cable piece. The structure spawns at `outY + spawnHeightOf`.
* `groundHeightAt(x, z, fallback, coarse)`: with no collider under it, a SPAWN height may fall back to the coarse terrain
  height (`setGroundSource`); a building's ground never does.
* **The MP seam:** `GqP` carries the client's ground height; when the SERVER has no collider there (`NoGround` — the client builds far from
  the server's camera), that height stands.
* On the flat maps the ground is the y = 0 plane and every test passes. Debug rings and routes draw at `structureGroundPos` / the terrain
  height.

### The ghost

**The GHOST is the real box:** `drawStructureGhost` wireframes the exact footprint square × the prefab's height plus the interior cell
lines, green when clear and red when refused. **The box is the COLLIDER**, which every building still is.

## The shapes: the buildings' models

The buildings are placeholder models of the setting (stone, timber, bronze, light crystals), each of several pieces; the Wood store
(`fueltank.pre`) is still one plain cone.

* The ROOT's Render is one piece (the pedestal or the body) and the rest are render-only child entities (`Component Scene` / `Entity`), all
  inside the collider box (the Base's crystal stands out of it).
* **A Render `Scale` is ONE number**, so every piece is a baseshapes variant at a uniform scale.
* `applyStructureTint` turns the children gray with a blueprint and gives each its OWN authored colour once built.
* The Lumberyard (`lumberyard.pre`, a timber yard), the Quarry (`quarry.pre`, grey) and the Farm (`farm.pre`, a barn with hay bales) are
  placeholder models.
* The flat maps' two resource nodes are models too: a rock outcrop with ore (`mineralNode.pre`) and a log stack (`fuelNode.pre`).

### The light crystals

* **The crystals GLOW**: the buildings' `Crystal` pieces are nodes of `gemsGlow` (the same model, unlit) with an `Emissive` strength, so the
  bloom takes them (Emissive in [`Docs/Context/RendererVK/Scene.md`](../RendererVK/Scene.md)); a blueprint's crystal is gray and does not
  glow.
* **The light crystals are the `gems` container's `Diamond`** (`Models/gems.obj`, hand-written: two pyramids joined at their bases, the same
  above and below; scale 1 = 2 m tall, 1.4 m across, the origin at the middle): a large one floats INSIDE the Base's beam (the beam starts at
  the crown under it), one floats high over the tall pedestal of the Emitter and of the Bastion (above their collider boxes, to show from
  far), a large one stands in the Battery (a 4 m building), and small ones sit on the Turret, Solar and Barracks (a green one floats over the
  Healer's hut).
