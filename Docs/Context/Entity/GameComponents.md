# The Game components: unit, structure, projectile

> Part of the Entity documentation ([`Docs/Context/Entity/CONTEXT.md`](CONTEXT.md)) — read that first. The other components are
> in [Components.md](Components.md).

`GameUnitComponent` (9), `GameStructureComponent` (10), `GameProjectileComponent` (11) and `GameWalkerComponent` (13): what each
simulates in the entity pass (a unit's damage, targeting, steering and field push; its model, colour, eyes and shadow form; a gun's
targeting and shot; a walker's step), the sound cues, every authoring key of the `.pre` blocks, the height limit, and the structures'
stores.

**Code:** `Code/Entity/Private/Components/Game/` — `GameUnitComponent`, `GameStructureComponent`, `GameProjectileComponent`, `GameWalkerComponent`
(`.ixx` + `.cpp`). Tweaks: "Game/Enemies", "Game/Nav" (`Settings.Game`, registered in `Code/Settings/Private/Game.cpp`).

**See also:**

* [Nav Steering.md](../Nav/Steering.md) — the unit steering algorithm and its tweaks.
* [Game Units.md](../Game/Units.md) — the game's side of the units: targets, damage, the far tick.
* [Force CONTEXT](../Force/CONTEXT.md) — the fields and the bubbles.
* [Game Transport.md](../Game/Transport.md) — the cable transport that fills the stores.

## Shared rules

ID 9/10/11, one partition each under `Code/Entity/Private/Components/Game/`: `GameUnitComponent`,
`GameStructureComponent`, `GameProjectileComponent` (`.ixx` + `.cpp`). Each `.cpp` carries its own
copies of the small helpers (the client early-out, the atomic CAS adds, the spawn-info readback),
like every other component.

* **Contract:** `update()` simulates only when NOT a network client (mirrors write state on clients). One exception:
  a Searchlight structure (`EMachineKind::Searchlight`) also AIMS on a client - its yaw and `lit` are derived on every
  instance, never sent.
* Cross-entity writes are atomic CAS; cross-entity lookup is spatial queries — **no entity lists**;
  physics writes ride the body-command queue.
* All three are skipped headless.
* Tuning statics (`GameUnitComponent::params` / `GameStructureComponent::params`) are references to
  `Globals::settings.game.unitParams` / `structureParams` (types in `Settings.Game`, tweaks registered by
  `Settings::registerGame`; GameMatch writes `localTeam` / `huntSeedTeam`) — the full
  parameter tables and the steering are in [Nav Steering.md](../Nav/Steering.md) and
  [`Docs/Context/Game/CONTEXT.md`](../Game/CONTEXT.md).

In short:

* **`GameUnitComponent`** — team, health, shield battery, plus C++ steering / targeting / melee /
  ranged stance. DSL sets orders through `self.unit.setTarget`.
* **`GameStructureComponent`** — team, health, blueprint, invulnerable, meleeRadius, `bubbleRadius`, atomic
  `damage()` / `addLoad()` intake, the three float stores (the game's cable transport moves whole cells in and out
  of them at its tick boundary — see [Game Transport.md](../Game/Transport.md)), and a machine-state
  UNION. Its flag bitfields are MAIN-THREAD-ONLY (a bitfield write is a read-modify-write of the byte).
* **`GameProjectileComponent`** — team-tagged lifetime, deflection and contact damage.

## `GameUnitComponent`: the tick

**`GameUnitComponent::update`** first runs `tickDeathCue` and `tickModel` (every role), then returns on a network
client. The simulation is a step sequence over a per-tick `Tick` context (private, declared in the `.ixx`):

1. `applyHeightLimit`, then the puppet gate.
2. `applyDamageAndHeal` (damage, death, heal).
3. `resolveWalkTarget` (route / order / `resolveNavTarget` / `searchLocalTarget`).
4. `tickCombat` (the one probe).
5. `tickSteering` (`steerHeading` = the context steering, brake, the hard cap).
6. `tickField` (`tickShieldBubble` for a unit with a live bubble: the battery, the collapse and the push, BANKED into
   `Tick::impulse`; else `tickBakedField`: the reveal and the burn off the baked field, NO push).
7. `applyPush` (**the tick's ONE `ApplyImpulse`**).

The body's velocity is read ONCE into the context and every queued command builds on it.

**`liveCount()`** is the number of non-puppet instances alive — a relaxed atomic incremented in `spawn` and decremented in
`destroy` (both worker-side in the batch paths), so the game's "units alive" is a load, never a walk.

### The push speed limiter

**It is on the impulse itself:** the steering's `SetLinearVelocity` lands first, the impulse on top, so `applyPush` scales the
impulse by the largest `s` in [0, 1] keeping `|vel + s * impulse / mass|` under `params.maxSpeed` (the positive root of the
quadratic) — **one ABSOLUTE cap** ("Game/Enemies/Unit max speed (m/s)", 12), the same one `tickSteering` holds the
body to; there is no per-unit multiplier. A body already over the cap only takes a push that slows it.

> Do not move the cap back into a trailing `SetLinearVelocity` tested against the PRE-impulse velocity: it never
> caps the tick's own shove and, when it fires a tick later, it overwrites the push — a launch / snap-back
> oscillation.

### The field push and the field's damage

**The field push is for units with a bubble only** (a shield-less body, or one whose bubble is gone, is never pushed),
and it has a gate: `tickShieldBubble` banks the push only when `params.fieldPush` (runtime, stamped by `GameMatch`:
false in the co-op sandbox world) or the prefab's `FieldBlocked true`. The exposure damage and the battery drain do not
depend on it.

### The shadow form, searchlights and the sun

**The shadow form:** `params.shadowTeam` (runtime) makes that team's units `solid` only in an opposing
field (half the iso value up) or in daylight; `setSolid` (from `tickField`) also swaps the subtree's tint to
near-black.

* **The reveal smoke:** at the change to solid, `setSolid` asks the particle system for ONE puff of black
  smoke (`ParticleSystem::emitPuff` with `params.revealPuff`, the game's puff stream of `Effects/reveal_smoke.pfx`;
  `UINT32_MAX` = none). The particle system draws at most 12 puffs a frame, near the camera (Puffs in
  [Particle's CONTEXT](../Particle/CONTEXT.md)), so a crowd of thousands costs no more than a few units.
* **The death burst** is the same call from `kill`
  (`params.deathPuff`, `Effects/demon_death.pfx`): one request for a unit that is no puppet and not of the viewer's
  team (`localTeam`), on the authority (a client's units are removed by replication and ask for none).
* **A searchlight cone reveals too, and burns:** `setSolid` also tests `params.lightCones` (runtime, the
  game's shining Searchlights as 3D cones from their lamps, each with its team) - a unit of another team in one is solid and loses
  `lightConeDps` health/s per cone.
* `applyDamageAndHeal` drops the damage inbox of a unit that is not solid - but not its
  SHADOW inbox (`pendingShadowDamage`: `damage(..., throughShadow)`, a `HitsShadows` projectile such as the cannon
  shell) - and the turret's target query skips it.
* `params.sunBurnTeam` / `sunDps` (runtime too) drain that team's health in `applyDamageAndHeal` and in
  `updateFar`, which then also runs the death check.

### The height limit and `flatGround`

> **HEIGHT LIMIT.** The physics can launch a body (bubble shoves, stacked bodies, contact impulses),
> so every actor is held under a world-Y ceiling: above it the body is teleported back AT the ceiling
> with its climb cancelled — vy clamped ≤ 0, planar velocity kept, per the teleport contract.
> Shared default "Game/Nav/Height limit (m)" = 5; per prefab **0 = shared, > 0 = own ceiling,
> < 0 = NONE** (the hook for flying units). Applied at the top of the simulation in `GameUnitComponent::update`
> **BEFORE the puppet gate**, so the server's twins of client capsules are held too, and owner-side in
> `GamePlayer::tickShieldAndHealth` — both land at the same height, so the owner's next claim
> re-anchors instead of being rejected.
>
> **`GameUnitParams::flatGround`** (runtime, stamped by `GameMatch`: false in the co-op sandbox world, on the
> procedural terrain) turns off every rule that assumes the y = 0 plane: the ceiling (`effectiveHeightLimit` returns
> none), the `voidY` kill (full sim and far tick) and the bite height window.

## `GameUnitComponent`: the look

### The model child (`tickModel`)

Right after `tickDeathCue`, every role. The unit's body is a CHILD — the first child
with a `HumanoidAnimatorComponent`, a shared model prefab (`Debug/CubeGuy.pre`). The collider has `LockRotation`
and the root's `rot` is the physics pose, so the FACING goes on the model: a yaw about Y that turns the model's
+X to the heading, at 12 rad/s, only above 0.25 m/s (a slower move is a shove, not a heading). The same distance
feeds the model's walk (`feed` carries this tick's delta too, so the model follows the unit's SIM LOD cadence).

Both come from the entity POSITION delta, never from the sim, so a replicated unit on a client turns and walks
too. A unit that stands still writes nothing. The model's authored rotation is replaced by the yaw.

### Colour and eyes

* **COLOUR:** `Component GameUnit` `Color r g b` is the unit's colour on EVERY render node of its subtree (the
  shared model has none): `spawn` applies it (Scene, bit 0, has spawned the model by then;
  `RenderMaterial::getOrCreateSolidColor` is safe on workers) and `applyTeamTint` mixes the friendly green onto it, over
  the whole subtree (`tintSubtree`). With no `Color`, each node keeps its own authored Render `Color`.
* **THE EYES:** `Debug/CubeGuy.pre` has two eye bones, spheres of the `eyes` container (the base shapes with
  `PipelineIdx UnlitOpaque`: a piece shows its plain colour whatever the light, so it reads as a glow in the dark).
  `tintSubtree` treats a piece of that container as an EYE (`SpawnInfo::containerName`): it never takes the body's
  colour - an enemy's keeps its authored colour (red) and its `Emissive` strength (it glows, see Emissive in
  [`Docs/Context/RendererVK/Scene.md`](../RendererVK/Scene.md)), also in the shadow form where the body is
  near-black, and a friendly unit's is pale and does not glow.

### No hurt light

A hit unit does not light itself. The only light on a unit is the shield glow, the Force
system's bubble light (see [Force ForceMerging.md](../Force/ForceMerging.md)) — a collapsed shield has no
bubble and so no light, and a merged crowd is one light. `damage(amount, throughShadow)` carries no attacker team.

## Sound cues

`GameUnitComponent::reportSound(kind, pos, size)` is the components' side of the game's sound
([`Docs/Context/Game/Sound.md`](../Game/Sound.md)): any thread, every role. The kinds (`ESoundCue`):

* `UnitReveal` from `setSolid`, with the reveal smoke (the authority: `tickField` runs there);
* `UnitDeath` from `tickDeathCue` (it compares the health on every role, so a replicated drop to 0 counts) and from `kill`;
* **there is no hurt cue** (a hit that does not kill makes no sound of the unit's own);
* `ShotFired` / `LobFired` from `GameProjectileComponent::spawn`;
* `ShotImpact` / `SplashImpact` from its `destroy` (not when the shot ran out in the air).

**The queue is BOUNDED:** between two drains a kind keeps `MaxSoundCues` (48) positions; a report over that only
adds to the kind's count (one atomic add, no lock). `takeSoundCues` hands out the positions and the full counts.

## Authoring

### `Component GameUnit`

| Key | Meaning |
|---|---|
| `ShortName` | the 3–5 char HUD tag, owned by each component; the world labels use it on every instance, **so replicated units need no type on the wire** |
| `Team`, `Puppet`, `HealthMax`, `EnergyMax`, `ShieldOutput`, `MoveSpeed`, `Accel`, `AttackRange` | |
| `AttackInterval` + `AttackDamage` + `PlayerDamage` + `StructureDamage` | melee is DISCRETE: one hit every `AttackInterval` seconds on one victim — the nearest enemy unit or player capsule first, for `AttackDamage` / `PlayerDamage`, else the bitten structure for `StructureDamage` (not authored = `AttackDamage`) x `GameUnitParams::structureBiteMult` — each reported as a `HitRecord` for the game's visual |
| `EmitterDrain`, `Ranged`, `StandoffRange`, `FireInterval` | |
| `ShotKind` (ranged) | what the game does per shot: **0** the direct `enemyShot`, **1** the splash `enemyLob`, **2** spawns a loose Swarm body beside the unit (`enemySpawner.pre`) |
| `AlwaysDisplayHealth` | |
| `FieldBlocked` | the field push, see above |
| `HeightLimit` | see above |
| `Color` | see above |

**A unit prefab's shape:** root = `CullMode RootOnly` + Physics + Network + GameUnit (+ Force), and
`Component Scene` with ONE `Prefab CubeGuy` child that carries the reference-site `Position` /
`Scale` (1.38 × / 0.56 × the collider radius: the model is TWICE as tall as the sphere, feet at its
bottom — visual only, the collider and every gameplay radius stay the sphere). **The root needs `RootOnly`**: it
has no render node of its own, and gameplay queries run on the Render layer — RootOnly registers the root over the
subtree's render bounds, so melee, turrets and shells still find the unit. See `Entities/Game/enemyGrunt.pre`.

### `Component GameStructure`

Team / HealthMax / Invulnerable / MeleeRadius / AlwaysDisplayHealth /
**AlwaysShowResources** (its overhead STORE bars show even unselected — storage, emitters, barracks;
everything else shows them only while selected. The health bar is separate: damage always shows one).

### `Component GameProjectile`

Team / UnitDamage / StructureDamage / Lifetime / EmitterDrain / EmitterDrainRadius, and:

| Key | Meaning |
|---|---|
| SplashRadius | **> 0 damages EVERY enemy unit and structure within that radius of the impact** through a spatial query — the lobber shell |
| SplashEdge | the splash damage's share at the edge: linear from the full damage at the centre; default 1 = flat |
| HitsShadows | its unit damage hurts a shadow too |
| ImpactPuff | its impact bursts in `params.impactPuff` + `impactFlash`, puff streams the game makes; on every role, in `destroy`; and it lights up: `destroy` records the impact in a 32-slot ring under a mutex, and the game calls the static `drawImpactLights` every frame, a point light that fades out in 0.3 s |
| FireImpact | the same burst in FIRE: two puffs of `params.fireImpactPuff` + one `fireImpactFlash`, and a smaller orange impact light - the mage's fireball |
| MuzzleFlash | its launch flashes where it starts: `params.muzzlePuff` (three puffs), `impactFlash` and `muzzleSmoke` in `spawn`, and a point light for its first 0.15 s in `update`, on every role - `update` counts `age` on a client too, before the client early-out |
| Pierce | up to `MaxPierce` 8: the shot flies THROUGH units - its body must not collide with them, e.g. `CollidesWith Terrain` - and `update` (authority) hurts each enemy unit the segment since the last tick passes, planar within the body radius + 0.35 m and within its height, once each, up to that many; then it is spent. Without HitsShadows a shadow is passed and not counted. The Ballista's bolt |

### `Component GameWalker`

No keys. A WALKER of the game: `carrier.pre` (the carriers and the harvest workers), `guard.pre`, `mage.pre`; Global, so the pass visits
it every frame.

## The guns: `GameStructureComponent::tickGun`

A Cannon or a Ballista is `EMachineKind::Gun` (game-stamped in `stampTuning`, which also zeroes its `GunData` the first time: the
union's zero-initialisation covers its first member only). In the pass, on the authority: the reload (by `GunData::manned`, the crew
the game stamps each tick), the target search every 0.2 s (a sphere query, then the wall probe and the lob rays - rays are legal in the
pass, Physics CONTEXT.md), the turn (`turnGun`: the entity's rotation), and the shot: the munition comes off its own store, the reload
starts, and the launch goes out as a `GunShotRequest` (`takeGunShotRequests`, mutexed), which the game turns into a projectile on its
next tick. A mirror turns the gun in the game's tick (`turnCannon` -> `turnGun`) from the synced aim. The rules:
[Game Munitions.md](../Game/Munitions.md).

## `GameWalkerComponent`: the step

The game decides on main (`StructureSystem::tickCarriers` / `tickGatherers`) and HANDS the walker its leg each tick (`handLeg`: a
pointer to the walker's path - valid through the pass, since walkers are only added and removed on main - where it stands on it, and
its speed). `update` walks it in the pass: the position on the polyline (`walkLeg`), the facing, the snow track, and the report
(`along`, `arrived`, `stepFrom`). The game takes it next tick (`takeStep`) only if it handed that very `along` - a decision that
replaced the leg meanwhile (every new leg starts at 0) drops the stale step. So arriving is seen one tick after it happens. A mirror
hands nothing.

## Structure stores and the transport

The component holds FLOAT stores only. **It moves nothing in the entity pass**: the game's cable
transport (StructureSystem, `Code/Game/Private/Transport.cpp`) reserves whole cells out of a producer's store at its
tick's inject and adds delivered cells at the join — both main-thread, outside the pass — so there
are no cross-entity store writes and no atomics on stores at all. `attachedMask` (a network of
medium m touches this structure) and `flowUtil` (the served fraction of the port's ask) are stamped
by the game. The structure's own consumption (machines, emitters) spends from its store in the pass and the
production tick.

**NO id-keyed maps anywhere** — cooldowns, tallies and boosts die with their structure. Machine state
lives in a UNION (`barracks` / `turret` / `emitter`, tagged by `machineKind`, game-stamped from the structure's
type — the NetEntityState pattern): only the prefab's variant is ever touched, while `strainable` stays common
because units probe it on arbitrary structures.
