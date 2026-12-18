# The Armory: guards, Watch post, Mage tower

Free workers that take a bow or a staff while enemies are near: the alarm, how a guard picks its post, its arrows (hit, arc, look),
the stand-down, the Watch post (the walkable stone tower) and the Mage tower (fireballs).

**Code:** `Code/Game/Private/Guards.cpp` (`guardWanted`, `guardPost`, `planGuardShot`, `sightClear`, `tickArrowHits`),
`Code/Game/Private/Carriers.cpp` (the walkers' tick: the `Walker_Guard*` states), `Code/Game/Private/StructureTypes.ixx` (`armsGuards`),
`Code/Game/Private/Npc.cpp` (`drawBeams`, `fireMageFireball`), `Code/Game/Private/Structures.ixx`. Prefabs `armory.pre`, `guard.pre`, `watchPost.pre`, `magetower.pre`, `mage.pre`,
`mageFireball.pre`, `arrow.pre`. Tweaks: "Game/Armory".

**See also:** [Carriers.md](Carriers.md) (the walker, the road), [Economy.md](Economy.md) (defence before the harvest),
[Munitions.md](Munitions.md) (gun crews, called before guards), [Walkway.md](Walkway.md) (the deck guards stand on), [Wards.md](Wards.md).

## The Armory

`EStructureType::Armory`, `armory.pre`, 2x2, the Unit page, "Game/Armory" tweaks: turns free workers into GUARDS while enemies are near. A guard is
a WALKER (`Carriers.cpp`, the three `Walker_Guard*` states, its job = the Armory), so everything in [Carriers.md](Carriers.md) holds: authority
only, not in a save, nothing hurts it.

**THE BEACON IS AN ARMORY TOO** (`armsGuards`: the Armory and the Base): it has the same alarm, the same range and as many guards as
one Armory, so a base has guards before the first Armory is built. "The Armory" below is either one.

* **Badge:** "No road" on an Armory (or a Mage tower) that touches no road.
* **Ring:** the POST RANGE as a ring (`drawDebug`): on an Armory, a Mage tower or the Beacon while it is selected, and on every built one (and the
  ghost, `MatchInput`) while an Armory or a Mage tower is on the ghost.

### The alarm, and who goes

* **The alarm.** The readiness slice (each armory about once a second, `carrierReadySlice`): a living enemy unit within "Range (m)" (60, flat) of a built Armory (`anyEnemyUnit`: the FIRST one the spatial search
  finds stops it - any enemy raises the alarm, however near) sets `Ref::alarm` to "Stand down after (s)" (10; the tick counts it down) and `Ref::threat`
  to that unit's place (some enemy in range, not the nearest). A cannon's crew alarm uses the same search.
* **Who goes.** `guardWanted`: an alarmed Armory with fewer than "Guards" (10) guards (`Ref::guards`, counted fresh each tick: guarding, or on the way).
  The HOUSES send a worker to it BEFORE any carrier job (after a gun's crew), and a WAITING walker goes at its next ~1 s search, before any load
  (`seekArmory`, after `seekCannon`). Both by `roadSearch`, so the Armory must be on the walker's road. A walker on a trip ends its trip first. (An urgent
  need comes before the alarm: The urgent needs in [Carriers.md](Carriers.md).)
* **The bow.** At the Armory the walker's entity is replaced by `guard.pre` (`setGuardLook`, `Walker::guard`).

### The post (`guardPost`)

One breadth-first search over the road from the guard's cell. A post is a road cell within **"Post range (m)" (25, flat) of the Armory** that no other
guard has (shorter than the alarm's "Range (m)": the alarm calls the guards early, but each Armory guards its own part of the base, so one wave does not
pull every guard to its side). The kinds of place, in order:

1. **A WATCH POST comes before all of them** (`watchPostAt`).
2. A high place: **a WALKWAY DECK cell** (`Ref::walkDir` -1: the place behind a wall - the player sets the posts by where the Walkway is) **or a built
   RAIL tile of the LANDED SHIP** (`guardDeckAt`: on the ship's wall; the rest of its deck is plain road) **or the top of a built WARD** (`wardAt`).
3. Any road cell.

No free cell: it guards at the Armory.

**The post's score: FIRST a post it can ATTACK from**, then the kind of place (Watch post, high place, road cell), then the nearest to an enemy (the
lowest score wins: 100000 when out of reach + 0 / 10000 / 20000 by kind + the distance to the nearest enemy).

* The enemies are a sample of the living enemy units around the Armory (48 at most, out to "Post range" + the longest reach).
* IN REACH = the nearest one is within 0.9 x this guard's own reach from the cell (a mage's "Mage range", a guard's "Guard range", x "Watch post range
  (x)" on a Watch post); a plain ROAD cell also needs a clear line to it (one ray, cast only for a cell that would win: there a guard cannot shoot over a
  wall).
* So a guard takes a free place in reach before a nearer-ranked one out of reach, and **with no post in reach it goes as near to the enemy as its kind of
  place lets it**.
* No enemy in the sample: the distance to the Armory's `threat`.

### Moving on, giving up, standing down

* **Moving on.** A guard with NOTHING TO SHOOT for 2 s (`c_guardRepost`) runs the post search again from where it stands and walks to the better post (the
  same cell: it stays). So a guard whose enemies moved, died or were never in its reach follows them along the wall.
* **Giving up.** A guard with nothing to shoot for "Guard leaves with no target (s)" (12, `Walker::noTarget`: the time at its posts, over its moves; 0 =
  never) gives its bow back and is a free worker again - no post of its Armory reaches the enemy, and another Armory may call it. Its Armory then calls NO
  new guard for "Wait after a guard left (s)" (20, `Ref::guardHold`, in `guardWanted`; a new alarm clears it), so workers do not walk to and from it all the
  time. The guards that have a target stay.
* **Stand down.** The alarm is over, the Armory is gone or rubble, or production took the worker (`dismissed`): the guard gets its `carrier.pre` look back
  and takes carrier work from where it stands, or goes home.

## Shooting: the arrows

`Walker_Guarding`: every "Guard shot interval (s)" (1.2) the nearest living enemy unit within "Guard range (m)" (20, flat) takes "Guard damage" (12)
through `GameUnitComponent::damage`. It never misses (no projectile). **On a Watch post the range (a mage's too) is x "Watch post range (x)"** (2).

### The sight rule

* **A CLEAR LINE at REAL HEIGHTS** from its eyes (1.3 m) to the unit (`sightClear`, through `nearestEnemyUnit`'s `sightFrom`): a ray at static
  bodies only (layers Default, Gate, Terrain, Vegetation: buildings, walls, gates, the ground, trees and rocks; units do not block), for the 6
  nearest units at most, and it takes the nearest one in sight.
* **ON A HIGH PLACE** - a walkway deck, a tower's top (a ward, the Watch post), the landed ship's rail (`guardDeckAt`) - **it shoots OVER a
  wall-like piece whose top is under its eyes** (`overLowWalls`: a wall, a gate, a ward, a walkway, the Watch post; `wallTopAt`, with its tier's
  height): the ray goes on from where it leaves that cell (4 casts at most). A taller one, any other building, the ground or a tree blocks. So
  **a tier 2 wall needs a tier 2 walkway behind it** ([Tiers.md](Tiers.md)). The post score (`guardPost`) tests the same line.

### The hit lands when the arrow arrives

**The shot is an ARROW**: the hit stays a hitscan (it never misses), but it LANDS when the drawn arrow arrives - `StructureSystem::m_arrowHits` (the victim
held as an `EntityPtr`; a dead or removed one is skipped) counted down by `tickArrowHits`.

* **The flight time** `arrowFlightTime` = the length of the drawn arc (8 chords) / "Arrow speed (m/s)" (30), and at least the time gravity takes over that
  arc (`sqrt(8 arc / g)`: a body that rises `arc` and falls back; g x "Arrow arc gravity (x)" 3 - the real gravity was too slow), so a high arc over a wall
  flies like a lob and lands later.
* **The aim:** the arrow flies to where the unit will be then (one step of lead: its body's velocity x the flight time), at its UPPER BODY (0.9 x the body
  radius over the body's centre), not its feet. (The lead is taken over the straight flight time, before the arc is known.)

### The drawn arrow and its arc

* **The DRAWN arrow lands a little off that aim** (a look only: the hit and its time are the aim's): up to 0.7 x the unit's body radius to the side and half
  of it up or down, by a hash of the shot's count (`m_guardShotSeed`), so the arrows of many guards do not all go into one point.
* The shot is a `GuardShot` record; the match adds it as an `EBeamKind::Arrow` beam (GLt sends it to clients): `NpcSystem::drawBeams` flies a pooled
  `arrow.pre` (`Models/emplacementParts.obj`'s `Arrow`, 0.8 m) from the guard to that point over the same flight time, nose first, on its ARC, and plays the
  hit's sound on arrival.
* **The arc** (`arrowArc`, the authority, sent in GLt): a parabola, the LOWEST of 6 / 15 / 25 / 40 / 60 % of the distance at its middle whose path is clear
  of the static world (Default, Gate, Terrain: 8 rays, up to 90 % of the way), so an arrow over a wall arches over it; none clear: the steepest.

## The Watch post

`EStructureType::WatchPost`, `watchPost.pre`, 1x1, the Unit page, "Watch post cost" 30, health 400: a walkable stone tower, two of the
ward's 2 m stone cubes stacked (twice a ward's height; the collider one 2 x 4 x 2 m box) with a plinth, a band and a cornice, its flat top
4 m up. It is the guards' and mages' FIRST post (`guardPost`), and on it they reach "Watch post range (x)" (2, "Game/Armory") farther. It
needs no light and no workers.

* **On the top:** four stone corner posts, no railing. They stand on the top of its tier: the prefab's `Tier1Only` / `Tier2Only` /
  `Tier3Only` groups, 2 m apart ([Tiers.md](Tiers.md)).
* **A HIGH place, but NO ROAD.** Like a ward's top (`isTowerTopType`) its top is a guard's HIGH place (`wardAt` in `guardDeckAt`: no clear
  line needed; `wardTopY`: 0.25 over the origin for every tower), but **it is NO ROAD** (`roadAt` leaves it out): no walker paths through it
  and no building next to it is on the road. Only `guardPost`'s search goes onto it - from a road cell next to it, as a dead end
  (`Visit::top`) - and a walker standing on it starts its next search there (`roadSearchBest`, `guardPost`); the "road is gone" check lets a
  guard stand there.
* It is 2 m over a Walkway deck, more than a step, so it is NO edge for the deck solve (`solveWalkwayDecks`), and a guard steps straight up
  or down to it.

## The Mage tower

`EStructureType::MageTower`, `magetower.pre`, 2x2, the Unit page: an armory of STAFFS. `armsGuards` includes it, so the alarm, the call,
the posts, the stand-down and the road rules above are the same. Its walkers are MAGES (`Walker::mage`, set when the job is a Mage tower;
the look is `mage.pre`), "Mages per tower" (5) at most.

**A mage LOBS FIREBALLS**: every "Mage fire interval (s)" (1.5) it picks the nearest enemy unit within "Mage range (m)" (16) by the guard's
sight rule (anything from a deck or a tower top, a clear line elsewhere) and lobs a fireball (`mageFireball.pre`, a replicated projectile:
`EShotKind::Fireball` in `cannonShots`, spawned by `NpcSystem::fireMageFireball`) from its staff (1.4 m up) at the unit's place.

* **The lob:** the flight time is the distance / "Mage fireball speed (m/s)" (14), at least 0.5 s, aimed at the unit's UPPER BODY (0.9 x its
  body radius over its centre, like the arrows), and long enough for a launch at least 45 degrees up (it climbs over the wall in front); the
  vertical speed is solved for the gravity, with no lead and no clearance test.
* **The impact:** on any contact the fireball splashes every enemy unit within 2 m (15 at the centre, 40 % at the edge), **a shadow too**
  (`HitsShadows`), and bursts in orange embers with a short orange light (`FireImpact`: `Effects/fire_blast.pfx` + `fire_flash.pfx`).
* It reveals no shadow: the mages have no light cone.
* Mages exist on the authority only (their fireballs are replicated). They need no light store.
