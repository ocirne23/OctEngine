# Structures: what each building does

The behaviour of the placeable buildings: Searchlight, Bastion, Wall, Gate, Turret (light tower), Barracks (unit pick, population,
followers, the rally flag), House, Healer's hut, Solar, the Road paint and auto-crossing, the Bases; store priority; structure health,
territory drain and the emitters' shell, light and starvation. Read [CONTEXT.md](CONTEXT.md) first.

**Code:** `Code/Game/Private/Structures.cpp`, `Code/Game/Private/StructuresEconomy.cpp`, `Code/Game/Private/StructuresPlacement.cpp`, `Code/Game/Private/Light.cpp` (`publishSearchlights`),
`Code/Game/Private/Npc.cpp` (beams, spawns), `Code/Game/Private/Match.cpp` (`tickFollowers`, `tickMedicHealing`), `GameStructureComponent` in Entity; tweaks
"Game/Friendlies", "Game/Structures", "Game/Economy".

**See also:**

| File | Covers |
|---|---|
| [Hotbar.md](Hotbar.md) | The build pages, keys, selection |
| [Labels.md](Labels.md) | Health and store bars, problem badges, the selected cable's readout |
| [Economy.md](Economy.md) | The Base's land, workers |
| [Armory.md](Armory.md) / [Munitions.md](Munitions.md) / [Wards.md](Wards.md) | The Armory, Mage tower and Watch post / the Cannon and Ballista / the wards |
| [BeamLight.md](BeamLight.md) / [Transport.md](Transport.md) / [Carriers.md](Carriers.md) | How light / cable goods / carried goods reach a building |
| [Construction.md](Construction.md) | Blueprints, rubble, repair, grid placement |
| [Ship.md](Ship.md) | Buildings on the ship's deck |

## Emplacements

### Searchlight (SRCH)

A CONE OF LIGHT that turns to the nearest enemy unit in "Searchlight range" (40 m), a
shadow too. Its spot light reaches 1.15 x the range, and "Searchlight brightness" is for a 26 m range: `publishSearchlights`
scales it by (range / 26)^2 (the lights fall off with the square of the distance), so the far end is as bright at any range.
**Every enemy in the cone is SOLID, as in a field, and loses "Searchlight damage/s" (1.0)**; two crossed
cones burn twice as fast. It shines only while an enemy is in range, and only then draws "Searchlight light/s" (0.33)
from its store (the internal buffer, fed over its light link like any consumer).

**Who does what:**

* `GameStructureComponent::update` (`EMachineKind::Searchlight`) AIMS: nearest enemy by flat
  distance, the yaw turns at "Searchlight turn speed (deg/s)", `lit` = a target and a paying store. **The PITCH puts the cone's
  LOWER EDGE on that enemy** (the angle down from the lamp to it, less 0.8 x the half angle: it stands just inside the edge), so
  the light covers it and as much ground beyond it as the cone reaches; it turns at the same rate, within -30 .. 80 degrees.
  The lamp's height is `towerTop(SearchlightLampHeight, tier)` (it rises with the tower's tier). The target scan (a
  sphere query) runs every 0.2 s (`SearchlightData::scanLeft`); between scans the cone turns to the last scan's aim. It runs on a
  client too (aim only, from the mirrored units and the mirrored store), so nothing of it is on the wire.
* **The lamp head shows the aim, lit or not:** searchlight.pre's `Head` (a dark lamp housing, a glowing lens face on
  its +X front and the lamp crystal seated in the lens, its point out) is turned to the yaw and tilted by the pitch (about its
  local +Z) every frame by `StructureSystem::poseAimHeads` (every instance;
  the Builder's hut's crystal too). `Ref::head` caches the `Head` child at spawn; the turn takes the root's rotation
  out, so on the ship the yaw stays on the map. `applyStructureTint` walks the whole child tree, so the head's pieces
  (grandchildren) go blueprint gray too.
* `StructureSystem::publishSearchlights` (every instance, each frame, next to `drawLightLinks`) writes the lit ones
  into `GameUnitParams::lightCones` (max 48: the lamp, range, the axis - `SearchlightData::axis()`, yaw and pitch - cos of
  the half angle, team; a 3D cone) and adds one
  `SpotLight` each ("Searchlight brightness"), which starts at the lens face, 0.4 m in front of the head's centre
  (`c_searchlightLampClear`; from inside the housing it shadows itself - the lens and the crystals cast no shadow). Tried a
  beam column for a shaft in the air, dropped because a column is a cylinder and did not read as the cone.
* **The units do the rest:** `GameUnitComponent::setSolid` tests the cones in 3D (from the lamp, within the range, inside
  the half angle of the axis: what the light shows is what burns; ground under the lower edge, nearer than the target, is
  not in it) - in one, the unit is solid and burns. A unit on the far tick is not tested.

### Bastion

A big, hungry anchor bubble.

### Wall and Gate

**Wall** — a DRAG line of square segments every 2 m (`c_wallSegmentSpacing`): the press anchors, the
release places. Per-segment cost, `c_wallMaxSegments` 16.

**The Gate places the same way** (`isLineType`) and stands on water (On water in [Walkway.md](Walkway.md)): a wall the
players walk through. **The own army walks and paths through it too:** a barracks unit's body is on the "Friend" physics layer
(`spawnUnit` queues `EBodyCommand::SetLayer`), which the gate's mask (`CollidesWith Default Projectile`) leaves out,
and a BUILT gate is a Nav obstacle `openFor` its team, so the fields that team walks (every other team's field) have
no gate in them. The demons still bump into it and breach it. (The Bridge is a road piece: it paints like the road.)

> **A BUILT wall (or gate, `isBreachable`) is fed to Nav as a BREACHABLE obstacle** at "Wall breach cost" (10) — one 2 m cell
> costs (1+cost)× the walking distance, so enemies route through a wall rather than take a longer
> detour, walk into it and bite it down. **Blueprint walls and every other building stay
> impassable.**

### Turret (the light tower)

A HITSCAN column of light. The component picks the nearest enemy unit in "Turret range" (18 m)
and lands "Turret damage" (12.5) on it; **it never misses.** The strike is a COLUMN OF LIGHT from the muzzle to the
victim: a `BeamLight` ("Turret beam glow", "Turret beam radius (m)") that fades and thins over "Turret beam
lifetime" 0.5 s, broadcast to clients as GLt, plus a muzzle FLASH. The fog apply draws the column (one of the
frame's beam columns): with the fog off only its light on surfaces shows. `NpcSystem::drawBeams` (the windowed
pass) ages the beams; **`drawBeamLights` adds the light records, from `GameMatch::update`: a light record added in
the windowed pass is before the renderer's begin-frame job, which resets it.**

> **THE ENERGY STORE IS THE RELOAD BAR** (as a barracks' food store is its build bar; there is no fire timer):
> `stampTuning` sets its energy capacity to "Turret shot energy" (0.5: light on beams fills it in
> fractions. **With "Light beams" off it must be a WHOLE number: the cable transport delivers whole cells and a
> consumer asks for `floor(capacity − store)`, so 0.5 never fills and 1.5 stalls one cell short**) and its intake
> is metered to shotEnergy / "Turret fire
> interval" (0.6 s), so a fed turret fires at exactly the authored cadence, a starved one fires
> slower, and a full turret with no target holds its charge and fires the instant one appears. Its
> bar is progress-green and always shown.

### Beams and flashes (`NpcSystem`)

A beam has a kind — `Turret` (the column of light) or `MeleeHit`
(a unit's swing, see Targets in [Units.md](Units.md)). **The muzzle FLASH is not a separate record:** `drawBeamLights`
pushes one point light at every live Turret beam's `from` (`addLightInfo` with a `PointLight`, a per-frame
record) with the intensity fading linearly over the beam's lifetime, scaled by "Muzzle flash
intensity" — so it lives and dies with the bolt. GLt carries the kind byte; melee hit beams
are relayed at most `c_maxHitBroadcast` 64 per service, turret strikes always.

**There is NO impact flash and no hurt light:** a hit unit does not light itself. The shield/emitter GLOW is the
Force system's bubble light
("Force/Glow/Bubble light …" tweaks): one light per bubble, sized by the bubble radius (overlapping large
bubbles share one light, see The emitter glow below).

## Barracks and House

(The Armory and the Mage tower: see [Armory.md](Armory.md).)

* **Barracks** — ONE type, 3×3; its owner picks the unit type it makes.
* **House** — 2×2, no grid role. Every built house links to the nearest built own-team barracks within
  "House link radius" (25 m), **one barracks per house**, re-derived every `refresh()` on every
  instance by `linkHouses`. The line to its barracks shows only while the house or that barracks is selected (bright,
  plus the radius ring for a selected house), or, for every house, while a barracks or a house is on the build ghost (dim).

### Picking the unit type

Selecting an OWN barracks shows a UNIT-TYPE PICKER popup above it (`HudPopup` in `Core.GameHud`, drawn
by GameHudOverlay; clicks resolve in `updateGameInput` through `popupButtonAtScreenPos` **before** the
hotbar). Options (`c_barracksMenu`): **Grunt / Warrior / Brute / Runner / Swarm**. `isBarracksUnitType` (StructureTypes.ixx):
a request for any other type is refused; a load or a mirror of one becomes Grunt.

**THE SANDBOX WORLD'S PLAY: THE NUMBER KEYS PICK.** The mouse is the camera there, so the popup cannot be clicked:
aim the crosshair at the barracks and click (the press selects it), then **1 .. 5** pick in the popup's order
(`updateModeSwitching`: with an own barracks selected and the build UI closed, a number key is
`requestSetUnitType`, not a build slot). The popup's title and button labels name the keys there. With the build UI
open (the cursor is free) the buttons are clicked.

**The pick is an ORDER**: `queueUnitTypeRequest` → validated in `tickAuthority` →
`onUnitTypeChanged` → GBu broadcast plus join replay. Clients request through GqU; saved as
`UnitType`.

### Spawning: the food store and the population cap

Each spawn pays the type's "\<Type\> food cost" from the FOOD store, whose capacity IS that
cost and which the walkers fill by road from a Storehouse (Who uses food in [Economy.md](Economy.md)) —
**full store = a unit, so the bar over the barracks is the build progress**. It uses no light. The spawn check carries a 0.01
epsilon so a fill that lands a rounding step short of the cap still counts.

It holds the type's "\<Type\> population" against the **POPULATION CAP = "Barracks population" (20) +
"House population" (5) per linked house**. A spawn only happens while `population + cost <= cap`
(`BarracksData`, tallied by the spawn and death edges — the unit's `popCost` rides its DeathRecord).
**The population rides GSt in the barracks' otherwise-unused output byte.** Spawns land on a free
cell on a ring around the building, on a random side.

### Barracks units FOLLOW the player

**There are no barracks routes to set** (no RMB waypoint). A barracks unit has "Barracks unit health (x)" (5) times its
prefab's `HealthMax` and "Barracks unit damage (x)" (2) times its `AttackDamage` and `StructureDamage` (`spawnUnit`;
the demons of the same type keep theirs), and walks through its team's gates (Wall and Gate, above).
Every unit a barracks makes is a FOLLOWER
(`NpcSystem::followers`, filled by `spawnUnit` for a unit with a barracks source, a load included; the dead drop off).
`GameMatch::tickFollowers` (authority, every 0.5 s) gives each one the NEAREST PLAYER of its team as its leader (the
own capsule and the client twins) and its own PLACE by that player: a stable angle and a 2.5 - 5.5 m radius from its
address, so the group stands in a loose ring. Then:

| The unit | What happens |
|---|---|
| has a move order | the order follows the place (re-issued when the place moved over 3 m) |
| hunts (the AI has a target, no lock) | it fights; past "Follow leash (m)" (30) from the player it is ordered back |
| idles | farther than "Follow radius (m)" (6) from its place, it is ordered there |

The order is `orderMove(place, fresh false)`: the unit's own plan requests keep the lane fresh. **An RMB order to a
selected barracks unit lasts only to the next follow tick** (the order follows the place again). A unit with no
player of its team keeps its AI.

> The route plumbing (`Structure::route`, GRt / GqW, the save key `Route`, `seedRouteLane`, the green route lines) is
> still in the code, but nothing sets a route any more and no unit takes one.

### The rally flag (F)

The sandbox world, the authority's own team: `m_rallyActive` / `m_rallyPos`, `setRally`. While it
stands, it is the LEADER of every follower of that team instead of the player - the same ring of places around it,
the same three rules (a hunt leashed to the flag).

* **F**: a TAP (released within a second; resolved in
  `updateGameInput` → `onFTap`, which needs the crosshair) is the SHIP's first - let go of the helm when piloting; take the
  helm with the crosshair ON THE SHIP'S DECK (see [Ship.md](Ship.md)) - and otherwise puts the flag where the crosshair aims
  (`aimGroundPoint`: the terrain, or a deck).
* HELD for a second (the real clock) it CLEARS the flag, and its release is then no tap.
* The marker is `Entities/Game/rallyFlag.pre` (a glowing gold crystal 2.5 m over the point) plus a gold ring drawn on the ground; the
  HUD counter "Flag" says "hold F: clear". Saved as `RallyPos` (a load without it clears the flag).
* A client's F does nothing (no intent: the flag is the authority's).

## Store priority: Balance, Fill, Drain

Selecting an OWN STORE (`hasStorePriority`: the Storehouse, the Crystal store, the Beacon, the Wood store) shows the
barracks' popup with its PRIORITY (`EStorePriority`, `GameStructureComponent::storePriority`): **1 Balance** (the default),
**2 Fill**, **3 Drain**. Clicks and, in the sandbox world's play, the number keys pick it as for a barracks. It rides
the barracks' ORDER-BYTE path (`hasOrderByte`): the same `queueUnitTypeRequest` / GqU / GBu / join replay, with the byte
read as the priority for a store. Saved as `Priority`.

The priority sets how a store trades with the OTHER stores (`storeRank`: Drain 0 < Balance 1 < Fill 2). **Equal ranks
level their fills** (the rules as before); **otherwise the goods go ONE WAY, from the lower rank to the higher one**,
until the giver is empty or the taker is full:

* LIGHT: along a hub-to-hub link (`tickLight`); a giving Beacon keeps its reserve for its own field. A Lens is Balance.
* WOOD and STONE: the cart (`transportAmount`): to a higher rank a cart takes all it can, whatever the fills; to a lower
  rank none.
* A DRAINING storage also fills its consumers whenever a load fits (`carrierAccepts`), not only under half full.

Every priority feeds its consumers; producers deliver to the nearest store as before.

## Production, Resource and the Healer's hut

(The Lens is a light relay - Light on beams in [BeamLight.md](BeamLight.md).) Solar is a free trickle with no fuel (a flat
`CubeQuarter` slab; in the sandbox world its yield follows the daylight,
see the light rules in [CoopLight.md](CoopLight.md)); the fabricator turns energy + fuel
into minerals; the mineral silo is the team's spendable bank.

### Medic station (the Healer's hut)

2×2. **It draws light only for what it heals**: no fixed draw. It is
POWERED while its internal buffer holds light (empty = red ring). While built AND powered it heals every body inside
"Medic heal radius" (12 m; a green ring while the hut is SELECTED, and on every built hut while a Healer's hut is
being placed - the ghost shows its own) at "Medic heal/s" (40) — **HEALTH and the SHIELD BATTERY both**, the same rate
each.

* **UNITS: the station's own component update** (`EMachineKind::Medic`, the turret pattern —
  one spatial query of the radius per powered station inside the parallel pass, banking
  `GameUnitComponent::heal` into the unit's heal inbox; the unit's own tick applies it to health and
  battery — after the death check, so a heal never revives — and clears its `collapsed` latch once
  the battery holds charge).
* **The heal of a unit is paid from the station's store**: a full heal (0 to `healthMax`)
  costs "Medic full heal cost (x unit cost)" (0.5) x the unit's `buildCost` (its type's spawn energy, stamped by
  `NpcSystem::spawnUnit`), pro rata per point healed (the larger of the missing health and the missing shield). A
  full unit costs nothing; a store that cannot pay the step cuts the heal to what it can pay. Stations STACK on units
  (two radii = two heals, each paid by its own station).
* **The own player** (healed free while the station is powered):
  `GameMatch::tickMedicHealing` on every instance (`GamePlayer::heal` + `charge`; health/energy are
  owner-computed, `powered` arrives through GSt), once per tick however many overlap.
* The reach/rate/cost tweaks bind `GameStructureParams::medicRange/medicHealRate/medicHealCost`. The ghost shows the reach.

## The Road: painting and auto-crossing

The **Road** (Conveyor) and the **Walkway** (a road piece too: it paints like the road) are on the Structure page; the
Bridge has no slot (the road's stroke places it over water). The Road is the carriers' ROAD. The Power cable and the Pipeline are
off the hotbar: light moves on beams and wood by carrier (see [BeamLight.md](BeamLight.md) and [Carriers.md](Carriers.md)).
**The crossings are NOT on the hotbar** — only the paint stroke places them (auto-crossing below).

**Painting.** Cable segments place by **PAINTING only** (`updateCablePlacement`): an LMB press starts a stroke at
its cell, holding and dragging keeps placing the cells the cursor crosses (L-filled between cursor
samples by `placeCableLine` — dominant leg first, **occupied cells skip so a stroke across an
existing run fills gaps**, so the run never breaks), and the release ends the stroke.

**Auto-crossing.** The stroke HOLDS its newest cell back one step (`m_cablePending`). When the cell
after it is a bridgeable SOLE occupant of ANOTHER medium (`bridgeableAt` — a plain segment or another
crossing's end cell, with nothing bridging it), the stroke places **the stroke's OWN medium's crossing
over that cell with its long axis along the stroke** (`crossingForMedium`): the held cell and the cell
beyond become the crossing's two end cells and are never painted, so the painted run continues
through the crossing's outward ends. **An end cell that already holds this stroke's own medium is no
obstacle: `planCrossing` replaces it** (see the cell hash in [Transport.md](Transport.md)), so re-crossing
a line where the run already stands works. A crossing the cells still refuse (an end on another
medium or a building, an actor on it, an L-turn at the foreign cell) falls back to the plain skip.
Same-medium cells still just skip — the stroke merges into that run. The release AND the RMB cancel
both land the held cell (it was already shown painted); switching items or disarming drops it.

One placement burst caps at `c_cableMaxSegments` 32 cells.

## The Bases

One per team. **The players PLACE
theirs** (the build bar's only item until it stands; free, built at once, with no place range), and from then on the team builds only on
the land around it - see The Base's land in [Economy.md](Economy.md). A second Base is refused (`baseFit`).

* "Base stone/s" (0.5): a passive trickle of Minerals.
* MINERAL + ENERGY storage, **no fuel**: it starts to work with a full energy store and "Start minerals" (`stockBase`:
  at the spawn, or when it is placed); power cables attach.
* **Its SHIELD runs on EMITTER RULES, and the Base GENERATES EXACTLY THE FIELD'S STANDING DRAW** —
  `hasShieldEmitter` includes Base in the production tick, `strainable`, mirror and save: unit siege drain,
  latching dark when starved, output and reach from the "Base shield output" / "Base shield reach" tweaks (which
  override `base.pre`'s authored values). "Base shield energy/s" (1.5) x the field's awake factor is both the draw
  and the generation, so the idle field is free and the Base has NO light to give away; there is no pressure
  surcharge. Only enemies leaning on the field drain the store. Dark, the field draws nothing and the same
  generation refills the store to the restart charge.
* DAMAGEABLE but **the death sweep never destroys it**: at 0 hp it stands dead until repaired.
  Constructors heal it at its `costs` entry ("Beacon cost" 0). Delete mode
  refuses a built Base, so its place is final.

> **A destroyed Base would soft-lock the respawn.**

## Structure health and the emitters

Every structure taps the pressure bake at its position (`sampleBakedField`, no GPU query slot);
**territory owned by ANY other team's bubble drains health** ("Damage/s in enemy field").

**Death sweep order** (`tickAuthority`): `tickDamage` runs BEFORE the constructors, so a repair cannot resurrect a structure
at 0 hp. Repairs-first made buildings unkillable inside any constructor's range (the heal landed between the killing blow and
the sweep). A structure at 0 hp or less dies (`alive()` is health > 0); above 0 it can still be healed back.

### The emitter glow

**THE EMITTER GLOW is the Force system's bubble light** (no `Component Light` on the emitter
prefabs): one point light per bubble at its centre, sized by its iso radius, so it grows and fades
with the powered field and goes dark with it — see [`Docs/Context/Force/ForceMerging.md`](../Force/ForceMerging.md).

* **In the co-op sandbox the Beacon's shield throws no light of its own:** the beam carries the same light, in its own
  colour, while it glows (The beam in [CoopLight.md](CoopLight.md)).
* **Lanterns and great lanterns placed close together share ONE light**: their bubbles are too large to
  group-merge, so the Force system merges their LIGHTS (Light merging in the same file) — one large light per
  cluster of overlapping same-team bubbles, not one per building. The game does nothing for it, and every client forms
  the same clusters, since they derive only from the synced positions and outputs.

### A low store shows on the shell

`emitterShellAlpha`, authority and mirror: below "Low charge warning (fill)"
(0.35 of the store) the shell alpha flickers, deeper and faster toward empty, each structure at its own phase. The
bubble keeps its size.

### Starvation, pressure and siege drain

Emitters shrink out over "Emitter shrink time" when starved and **latch off until "Emitter restart
charge"**, pay a pressure surcharge ("Emitter energy/s @ pressure 1") plus a per-unit siege drain
(`GameStructureComponent::addLoad`: a flat rate onto the NEAREST strainable enemy emitter within
"Game/Enemies/Emitter drain range (m)" — 20 m, the Bastion's visible bubble radius at reach 45 /
output 2.6, planar distance to the STRUCTURE, shield state irrelevant; spitter shots deposit too,
within their own `EmitterDrainRadius`).
