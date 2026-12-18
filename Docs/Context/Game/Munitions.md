# The Cannon and munitions

The crewed guns and their ammunition: the Cannon (lobbed shells), the Ballista (piercing bolts), their placement, turn, crew and
firing rules, the Ammo works that makes munitions and the Ammo store that banks them (and explodes).

**Code:** `Code/Entity/Private/Components/Game/GameStructureComponent.cpp` (`tickGun`, `turnGun`: the aim and the shot),
`Code/Game/Private/StructuresEconomy.cpp` (`tickCannons`, `tickProduction`, `ammoBlast`), `Code/Game/Private/Guards.cpp` (`crewWanted`,
`crewAmmoSource`), `Code/Game/Private/Carriers.cpp` (the crew states), `Code/Game/Private/Npc.cpp` (`fireCannonShell`, `fireBallistaBolt`), `Code/Entity/Private/Components/Game/GameProjectileComponent.cpp`. Prefabs
`cannon.pre`, `ballista.pre`, `cannonShell.pre`, `ballistaBolt.pre`, `ammoWorks.pre`, `ammoStore.pre`. Tweaks: "Game/Cannon" (the Ammo
works and store too), "Game/Ballista".

**See also:** [Carriers.md](Carriers.md) (who brings munitions; the urgent needs), [Armory.md](Armory.md) (guards, the Watch post, Mage
tower), [Ship.md](Ship.md) (guns on the deck), [Economy.md](Economy.md) (defence before the harvest).

## Munitions: the fourth good

`GoodMunitions` = 3: `GameStructureComponent::store[3]`. Light charges for the GUNS (`isGunType`: the Cannon and the Ballista): made by the
Ammo works, banked by the Ammo store, used by the guns (`transportRoleOf` medium 3: Producer / Storage / Consumer).

* They move ONLY by carrier (every goods loop in Carriers.cpp runs 1..`GoodLast`); the cable transport never sees index 3.
* A carrier with munitions holds a pale crystal (`carrier.pre`'s eighth child) instead of its pack.
* Capacities: `munitionCapacityOf`. Synced in GSt, saved as `Munitions`.

### Ammo works (`ammoWorks.pre`, 2x2, the Production page)

Packs stone (by carrier: a stone consumer, "Ammo works buffer" 50) and light (its light link, like a consumer: "Internal buffer") into
munitions in its own buffer (50) at "Ammo works munitions/s" (0.5) x staffing, "Stone per munition" (1) and "Light per munition" (1); short of
either it makes what they pay for (`tickProduction`). Needs "Ammo works workers" (2). `powered` = it made munitions this tick (or it is full).
Badges: no light store, no road, short of workers.

### Ammo store (`ammoStore.pre`, 1x1, the Resource page)

Banks "Ammo store capacity" (50). A storage of munitions: the carts level the stores, the priority popup works on it (`hasStorePriority`).

**DESTROYED WITH MUNITIONS INSIDE IT EXPLODES** (`ammoBlast`, in the death sweep, before its stores are cleared): radius "Blast radius (m)" (8) x
(0.4 + 0.6 sqrt(fill)), damage "Blast damage" (400) x (0.25 + 0.75 fill), falling to half at the edge, to units of EVERY team (players through
their damage inbox) and every building in it (its own team's too: another store in it can go up next). The match shows the flash (`blasts()`:
`Effects/ammo_blast.pfx` puffs + sounds; authority only).

## The Cannon: body and placement

`cannon.pre`, 1x1, the Emplacement page.

* **One cell, 2.2 m tall** (a field gun of boxes: a square bronze barrel on a wooden carriage with two big square wheels and a trail); **its
  square mouth reaches ~0.6 m past the cell in front, ~1.9 m over the stand**, so on a walkway deck behind a wall, or on the ship's rail, it fires
  over the wall.
* **It may stand on a road piece (the Road, the Bridge), a walkway DECK or a SHIP RAIL tile**, or on free ground.
  * On the ship's deck: `deckCellsFree` lets it share the rail's tile, and its turn on the deck is `Ref::shipTurn`, eighths relative to the ship,
    saved as `ShipTurn`; it is no part of the ship's collider; on the FLYING ship no crew reaches it, so it does not fire.
  * On a road piece (`cellsFree`): the cell's primary occupant stays the piece, the cannon rides `underId`, so the road stays road;
    `cannonStandY` gives the stand height, also for the ghost and the load.
* **WALK-THROUGH** (`isWalkThrough`: no Nav obstacle; its collider is Layer Cable vs Projectile, like the Mirror).
* It touches the road through its own cell too (`touchesRoad`), and the walkers' road search looks at both occupants of a cell, so it is found as a
  delivery target ON the road.
* **Placed TURNED** (`isRotatedPlacement`): R turns the ghost in eighths of a turn; `placeStructure` quantizes the facing; saved as `Facing`.
* Holds "Munitions held" (10; the carriers top it up in whole munitions, `carrierAccepts`).

### The gun turn

The whole model turns: the entity's rotation is the placed facing turned by `GunData::aim` (its `GameStructureComponent`'s,
radians about +Y, within the arc).

* `cannonFacingRot` undoes the turn wherever the FACING is meant (the arc, the save's `Facing`, `structureFacing` for the GPl replay - so a client
  spawns it facing the right way); `tickShipStructures` puts the turn on a ship cannon's rotation.
* `GameStructureComponent::turnGun` turns it toward `GunData::aimGoal` at "Turn rate (deg/s)" (60): in the pass on the authority,
  through `turnCannon` in the mirror's tick on a client.
* A client gets the turn in GSt's OUTPUT byte (no emitter on a cannon: 0..255 = -pi..pi) and its `tickMirror` turns the gun toward it at the same
  rate.

## The crew

Carriers.cpp. **A cannon fires only when MANNED**: a walker of its crew at the gun (`Ref::crewAtGun`). With the carriers off there is no crew and
every cannon is manned.

* **The ALARM** (`Ref::alarm`, the readiness slice: each gun about once a second): an enemy unit within "Crew call range (m)" (60), held for "Crew stand down (s)" (15).
* **Only a gun that CAN FIRE calls a crew** (`Ref::ammoReachable`, the readiness slice, alarmed cannons only: a munition in the gun or on its way, a crew
  on a munitions trip, or an Ammo store / Ammo works holding one on its road - `crewAmmoSource` from the gun); without, no crew comes and the crew at
  the gun stands down: nobody stands at an empty gun.
* **The call:** an alarmed cannon with fewer than "Crew" (2) walkers (`crewWanted`) calls FREE workers like an Armory calls guards: the dispatch sends one
  (BEFORE a guard and the carrier jobs), and a waiting walker goes (before the Armory). **The guns come before the posts**: a crew for a Cannon or a
  Ballista, then a guard for an Armory or a Mage tower.
* **At the gun:** the crew walks to the road cell next to the gun (`Walker_CrewToCannon`), then stands AT THE GUN (`Walker_Crewing`): one on each
  side, just outside the wheels (1.05 m) and 0.35 m behind the axle, on the gun's stand (a third and fourth one 0.7 m behind those), turning with the
  gun and looking where it points. (Its road cell stays the walk's end.)
* **KEEPING IT ARMED** (every 0.5 s at the gun): while no other one of the crew is on a trip (`Ref::crewFetching`) and the gun has room for one more
  munition (with what is on its way), one walks to the nearest Ammo store / Ammo works holding one by road (`crewAmmoSource`; `Walker_CrewFetch`),
  takes as many as the gun has room for (at most a load) and brings them (`Walker_CrewBring`, counted in `goodsIncoming`). It goes only while another
  one stays at the gun, or when the gun is EMPTY: a lone crew fires what it has first.
* **The end:** the alarm is over, the gun is gone or rubble, or production took the worker: it takes other work or goes home (a trip under way
  finishes first).
* The crew counters are counted from `m_walkers` every tick like the guards.

## Firing a Cannon (`GameStructureComponent::tickGun`, authority, in the parallel entity pass)

**Where it runs:** a gun is `EMachineKind::Gun`, and the steps below run in its component in the entity pass, in parallel with
everything else (rays there are legal: Physics CONTEXT.md). `tickCannons` (the structure tick) only stamps each gun's crew
(`GunData::manned`, the last count) and turns last pass's `GunShotRequest`s into `cannonShots`: a shot leaves a frame after the pass
fired it. See [Entity GameComponents.md](../Entity/GameComponents.md).

1. **Reload.** Manned, a cannon RELOADS at "Fire interval (s)" (3) x "Crew" / the crew at the gun (one of two at the gun: half the rate).
2. **Target.** Every 0.2 s it takes the NEAREST enemy unit - a SHADOW too - within "Arc (deg)" (120) / 2 of its placed facing, between "Min range (m)"
   (10) and "Range (m)" (45), planar, **that a lob can reach**: of the 4 nearest, the first whose HIGHEST lob (the clearance check's last try) has a
   clear arc; none = no target, the gun holds rather than fire into its own wall. It sets the gun's aim goal to its bearing. Unmanned, the gun stays
   where it points.
3. **Fire** when the gun points at it (within ~3 degrees), the reload is done and it holds a munition: `cannonShell.pre` from the muzzle of the gun as
   it points (1.65 m ahead, 0.55 m over the origin) as a LOB at the target's place of the last search.

### The lob

* **The flight time** = the distance / "Shot speed (m/s)" (20), at least 1 s, and at least long enough for a launch 45 degrees up (a cannon on a walkway
  deck has its muzzle only ~0.65 m over the 3 m wall in front), the vertical speed solved for the gravity so it comes down on that spot (no lead).
* **The start:** the shell begins 1 m ALONG ITS OWN ARC from the mouth (that place and the speed it has there; the same arc), so the wall or the ship's
  rail right in front of the barrel is behind it already.
* **The clearance check** (`planLob`): from that start, the WHOLE arc to 1.5 m of path before it lands (the shell's lowest point, its radius under the
  path; 12 rays) against the STATIC world (Default, Gate, Terrain layers: walls, gates, buildings, the ground) - the wall in front of the barrel AND the
  wall in front of a demon that presses against it; blocked, the flight is 1.3 x longer (a higher lob that comes down steeper), up to 4 times. The
  lowest clear lob fires; none clear (the target moved behind a wall since the search) = the shot is held and the search runs again at once.
* **PAST A WALL** (`aimPointFor`): with a wall, a gate or a building right in front of the target on the gun's side (a 3 m ray from the target toward the
  gun, 0.6 m up, Default + Gate), the lob's landing place is "Aim past a wall (m)" (2; 0 = off) FARTHER along the line than the target - the shell falls
  behind the wall into the ones that push from behind and does not burst on the wall's top, and the target is still in its splash (4 m).
* **The lob is higher there too** (`Ref::cannonPastWall`): the shot starts at attempt "Higher lob past a wall (steps)" (2: 1.69 x the flight time, so it
  comes down steeper), and takes a lower one only when no higher one is clear. The lob test and the shot use that place (`Ref::cannonTargetPos`); the gun
  turns to the target, on the same line.

### The muzzle flash and the light in flight

* **The muzzle flash** shows at the shell's start, on every role (`MuzzleFlash` on `cannonShell.pre`, as big as the impact's burst:
  `GameProjectileComponent::spawn` emits three `Effects/muzzle_flash.pfx` puffs, the impact's `shell_flash.pfx` and `muzzle_smoke.pfx`, and its `update`
  adds a cyan point light, 12 m, for 0.15 s, fading).
* The shell carries its own cyan point light in flight (`Component Light`, intensity 50, 8 m: at the crystal's centre, with ray-traced shadows - the
  crystal is an emissive tint, so it is out of ray tracing and does not block its own light).

### A demon's bubble bends the shell

`FieldDeflect` 10 on `cannonShell.pre`, `GameProjectileComponent::update`: sideways out of the bubble, down the baked field's planar gradient, at up to
10 m/s^2 by the depth in the field (a smoothstep to the iso value), so a shell lobbed at a Bulwark, an Aegis or a Titan lands a little off. The bake is one
slice at one height, so a shell high over a small bubble is bent too.

**Bending it costs the bubble** (`DeflectDrain` 40): energy/s x the same depth from the battery of the NEAREST enemy unit whose live bubble covers the
shell (planar, its equilibrium radius, searched 16 m around), through that unit's atomic inbox (`GameUnitComponent::drainShield`, applied in its
`tickField`).

### The impact

The shell (`NpcSystem::fireCannonShell`, a replicated projectile):

* **splashes** every enemy unit within its `SplashRadius` (4) on any contact: 35 at the centre, falling linearly to 15 % of it at the edge (`SplashEdge
  0.15`), **a shadow too** (`HitsShadows`: `GameUnitComponent::damage`'s `throughShadow` banks it in `pendingShadowDamage`, which the unit takes whether it
  is solid or not);
* **BURSTS** (`ImpactPuff`: `Effects/shell_blast.pfx` shards + `shell_flash.pfx`, puff streams GameMatch makes into `GameProjectileComponent::params`; on
  every role, in the projectile's `destroy`), with a bright cyan point light (intensity 500, 10.8 m, 1 m over the impact, fading out in 0.3 s): `destroy`
  records the impact, `GameProjectileComponent::drawImpactLights` (GameMatch::update, every role) draws it.

## The Ballista

`ballista.pre`, 1x1, the Emplacement page, "Game/Ballista" tweaks. **A gun like the Cannon** (`isGunType`): every Cannon rule above holds for it - the
placement (on the ground, a road piece, a walkway deck or a ship rail tile; R turns it; walk-through), the gun turn and its sync, the crew and its alarm,
the munitions ("Munitions held" 10) - unless said here.

* **The target:** it looks for the nearest enemy unit, **a shadow too**, in its own "Arc (deg)" (175) within "Range (m)" (48), with no minimum range and no
  lob test: **by rank**: FIRST a unit with a live SHIELD BUBBLE (a `ForceComponent` and `!shieldGone()`: a Bulwark, an Aegis, a Titan - its field shelters
  the units around it), then the STRONGEST one (the highest `healthMax`: a Giant before a Brute before the swarm), then the nearer of two equal ones. So it
  takes a small unit only when nothing better is in its arc.
* Its reload is "Fire interval (s)" (2.5).
* **The BOLT:** it fires a nearly flat bolt (`ballistaBolt.pre`, `NpcSystem::fireBallistaBolt`, a replicated projectile) from the tip of the stock (0.45 m
  up, 1.3 m ahead) straight at the target at "Bolt speed (m/s)" (45), the vertical speed raised by half the gravity's fall over the flight.
* **The bolt's body collides with the TERRAIN only** (`CollidesWith Terrain`): it flies over the own walls and THROUGH the units, and stops in the ground or
  after its `Lifetime` (1.5 s).
* **It hurts every enemy unit its flight passes, shadows too** (`Pierce` 4: `GameProjectileComponent::update`'s swept test over the segment since the last
  tick - planar within the body radius + 0.35 m, and within its height - each unit once, "UnitDamage" 45; `HitsShadows`: it is light, so the damage reaches a
  shadow through `pendingShadowDamage`), then it is spent.

The **Watch post** (a tower to stand on, on the Unit page) is for the guards: see [Armory.md](Armory.md).

## Known gaps

A gun on a walkway DECK follows the deck's height: when the deck is posed again (an upgrade to the next tier, a new tilt), `updateWalkway` puts
the gun on it (`cannonStandY`'s height) and teleports its static body along. It stays where it was if the walkway under it turns into stairs or
goes away; the shell has no lead (a running target is missed);
the Ammo store blast's look is the authority's only; a crew's munitions on their way to a gun that is gone are lost.
