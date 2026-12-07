# Game

> Library documentation for `Code/Game`.
> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency
> direction.
>
> The game COMPONENTS (`GameUnitComponent` / `GameStructureComponent` / `GameProjectileComponent`)
> live in Entity — see [`Docs/Context/Entity/CONTEXT.md`](../Entity/CONTEXT.md). Unit steering over the flow
> fields is in [`Docs/Context/Nav/CONTEXT.md`](../Nav/CONTEXT.md).

A static lib linked by App; links Entity, Force, Physics and Input. Two modes on one codebase: a
top-down tactical **PvP** whitebox, and a **co-op** mode — a third-person building game in the SANDBOX
WORLD (terrain, trees, ocean) with night waves; see [Modes.md](Modes.md).

```
App.exe --game                     single player sandbox
App.exe --game --server            WINDOWED listen server  (--headless ignores --game: GPU field
App.exe --game --connect <ip>      client                   readbacks drive the authority sim)
App.exe --game --coop [...]        PvE; clients pass --coop too — the world layout is built locally
```

Without `--game` the testbed is untouched.

## The documentation files

This file holds the architecture, the frame, the world and save / load. The rest of the Game
documentation lives in topic files in this folder — read the ones for the area you touch.

| File | Covers |
|---|---|
| [Modes.md](Modes.md) | Game modes: co-op (the sandbox world: the start, the player-placed Base, the enemy outposts' beams, the third-person player, crosshair aim; the light rules, teams, shield-less bodies, waves, the spawn blob, unit types and archetypes, targeting range gates) and PvP (the arenas, teams, structure damage) |
| [Sync.md](Sync.md) | Multiplayer sync: the three layers (structure mirror, network entities, capsule adoption), the game blob, puppets, client intents, settings, shadow preset, scene focus, detach camera |
| [Economy.md](Economy.md) | Economy: **the Base's land** (the player-placed Base, the build radius), **the areas and the harvest** (painted Field / Mine / Timber tiles, the workers on them, food), workers, carriers, the cable transport, physical cables and crossings, derived networks, the cell hash, construction, grid placement |
| [Hotbar.md](Hotbar.md) | Hotbar and interaction modes: the grid hotbar and hover cards, Combat (turret, barracks, followers), Production, cable painting, the Bases, structure health and labels, unit selection, RMB move orders |
| [Units.md](Units.md) | Units and the player: the unit sim / NpcSystem split, targets, melee, damage, the far tick, parked loose units, friction; the player shield, problem bubbles, world labels, HUD |
| [Ship.md](Ship.md) | The players' flying ship (`Game:Ship`): the kinematic deck and its pose servo, the flight model, the sea rule, the player on board and the helm (F) |
| [Sound.md](Sound.md) | Sound: cues (posted, never played), the limits for crowds, the battle and horde beds, ambience, building loops, the synthesized sounds and their file overrides |

## The names: code words and player words

The setting is [`Docs/GDD.md`](../../GDD.md), and its economy plan is [`Docs/GDD-Economy.md`](../../GDD-Economy.md).
**Every text a PLAYER reads uses the setting's words; the code, the tweaks, the save keys, the prefab file names and
these documents keep the code words.** The two tables are `structureNames` (Structures.cpp) and
`c_structureShortNames` (Match.ixx); the hover cards (`describeType`), the labels, the badges and the HUD follow.

| Code word | Player word |
|---|---|
| energy / fuel / minerals | light / wood / stone |
| Base | Beacon (BEACN) |
| Emitter / Bastion | Lantern (LNTN) / Great lantern (GLNT) |
| Turret | Light tower (TOWR) |
| Solar / Generator / Battery | Mirror (MIRR) / Hearth (HRTH) / Crystal store (CRYS) |
| Lumberyard / Quarry / Fabricator | Lumberyard (LMBR) / Quarry (QRRY) / Stoneworks (STNW) |
| Mineral silo / Fuel tank | Storehouse (STOR) / Woodshed (WOOD) |
| Constructor / Medic station | Builder's hut (BUIL) / Healer's hut (HEAL) |
| Bridge / Gate / Lens | Bridge (BRDG) / Gate (GATE) / Lens (LENS) |
| Searchlight | Searchlight (SRCH) |
| Walkway | Walkway (WALK): a road segment on a scaffold, to stand behind a wall and see over it (Economy.md, Grid placement) |
| Armory | Armory (ARMR): free workers take a bow and stand guard while enemies are near (Economy.md, The Armory) |
| MageTower | Mage tower (MAGE): free workers take a staff and turn small light cones on the enemies (Economy.md, The Armory) |
| ShipRail | Ship rail (RAIL): the ship's wall, one per edge tile of its deck (Ship.md, Building on the ship) |
| WardResist / WardAbsorb / WardRetaliate | Resist ward (WRES) / Absorb ward (WABS) / Retaliate ward (WRET): a ward tower against a wall that makes the connected wall segments stronger (Economy.md, The wards) |
| WatchPost | Watch post (WTCH): a walkable stone tower, the guards' and mages' first post, with a longer reach from it (Economy.md, The Armory) |
| Ballista | Ballista (BLST): a crewed gun like the Cannon whose bolt goes through a line of demons, shadows too (Economy.md, The Cannon and munitions) |
| Conveyor | Road (ROAD): the carriers walk it (the Bridge is a road segment on water). The Power cable (Light conduit) and the Pipeline (Wood track) are off the hotbar: light moves on beams |
| Farm | Farm (FARM): makes food from Field tiles (Economy.md, The areas and the harvest) |
| AreaField / AreaMine / AreaTimber | Field (FIELD) / Mine (MINE) / Timber (TMBR): painted area TILES, not structures (Economy.md, The areas and the harvest) |
| food (store index 4) | food |
| the hotbar pages (`buildCategoryItems` 0..5) | Emplacement (EMPL) / Unit (UNIT) / Structure (STRC) / Production (PROD) / Resource (RSRC) / Areas (AREA) |
| HUD: Energy / Materials / Grid energy / Energy gen, use | Staff light / Stone / Stored light / Light in, out |
| badges: No power cable / No pipeline, No conveyor | No light store in reach, Light blocked / No road |

## The architecture rule

**Code/Game holds NO entity lists and runs NO world-wide spatial queries.**

* `StructureSystem` keeps **a ROSTER of owning `EntityPtr`s**, added at spawn and deregistered
  through `World::setOnRootEntityRemoved` — **the ONE notification every removal path funnels
  into** (death destroy request, network despawn, editor delete). No per-frame query revalidates
  it.
* **UNITS and PROJECTILES have NO roster.** The World's root list owns them, and every "all units"
  consumer walks `World::rootEntities()` — a root with a `GameUnitComponent` that is not a puppet
  IS a unit, a root with a `GameProjectileComponent` IS a shot (`NpcSystem::queryAllUnits`, the
  far tick, the nav feed sweep, the SIM LOD clusters, the ambient wander probes, the route push,
  the load path's despawn). The list only mutates on main, after the post-update jobs join, so
  those jobs may read it. **The unit COUNT is no walk:** `GameUnitComponent::liveCount` is kept at
  the component's spawn / destroy edges (non-puppets only), read through `NpcSystem::countUnits` /
  `aiAliveCount` from any thread.
* **Teardown wipes the WHOLE World.** `~GameMatch` has every holder drop its `EntityPtr`s
  (structures, player, client twins, selection, terrain root, ground), clears the removal hook,
  then `NpcSystem::clear` calls `World::clearRootEntities` — every root, released as one parallel
  batch — and discards the component queues. The load path (`loadUnits`) despawns only units +
  shots by root walk, since `loadFrom` has just rebuilt the structures.
* The per-entity SIMULATION lives in the Entity components, inside the parallel pass. A unit
  **REPORTS** what the game needs — shots to spawn, its death, melee hits — through the components'
  static event queues, and `NpcSystem::service` drains them on the main thread.
* Machine state lives ON the structure (a union in `GameStructureComponent`), **so there are no
  id-keyed maps and state dies with its structure.**

## Partitions

`Game:Match` (the orchestrator), `Game:Player`, `Game:Structures`, `Game:StructureTypes`
(`EStructureType` + the constexpr type predicates - `isHarvestType`: the Lumberyard, the Quarry and the Farm; `isAreaType` + `EAreaKind`: the three painted areas; `isLineType` / `isBreachable`: the Wall and the Gate; `standsOnWater`: the Gate and the Bridge, which is a cable type (a road segment) -, `ENodeType`, `GameMaxTeams`,
`GameNumUnitTypes` — `export import`ed by `Game:Structures`, so importers see one surface),
`Game:Npc`, `Game:Sound` (`GameSound`: every game sound, see [Sound.md](Sound.md)), `Game:Faction` (`FactionLayer`: whose land each cell is, see The faction layer in [Modes.md](Modes.md)),
`Game:GameCamera` (top-down + the third-person orbit), `Game:PlayerLocomotion` (the camera-locked strafe
of a `ThirdPersonAnimator` body — the co-op player's and App's key C capsule's), `Game:Lobby` (the pre-game LOBBY model, `LobbySystem` — multiplayer,
or LOCAL: offline, one player, Start launches at once — ready checks, the start countdown, the
host's team/map picks; the `Lb*` events) and `Game:Chat` (the TEXT CHAT model, `ChatSystem` — the
"ChM" event's log). Barrel `Public/Game.ixx`.

**`StructureSystem`'s bodies are split over implementation units by topic** (all
`module Game;`, the list is repeated at the end of `Structures.ixx`): `Structures.cpp` (the
type tables behind `structureTypeName` / `spawnHeightOf`, `describeType`, the settings listeners,
`refresh` / `stampTuning`, `clear`, the nodes, request queueing, `tickAuthority` / `tickMirror`),
`StructuresPlacement.cpp` (the grid: snap, footprints, the cell hash, `cellsFree` /
`planCrossing`; `spawnStructure` / destroy / `placeStructure` / `spawnBase` / demolish — the
prefab table lives here), `StructuresNetwork.cpp` (`rebuildNetworks` + `updateArms`),
`StructuresEconomy.cpp` (`tickProduction`, the death sweep, constructors, materials / repairs,
the tint, `drawDebug`), `StructuresSync.cpp` (the `mirror*` appliers, `saveTo` / `loadFrom` /
`clearAllStructures`), `Transport.cpp` (the cable transport tick), `Carriers.cpp` (the walkers that move wood,
stone and food on the road), `Areas.cpp` (the painted area tiles and the harvest buildings' workers on them), `Light.cpp` (the light links and their flow) and `Wards.cpp` (the wards: their wall links, what they
pay, the pieces on the walls) - see [Economy.md](Economy.md) - and
`StructuresShip.cpp` (the structures on the ship's deck: their pose, the landing edges, the deck placement, the rails,
the Beacon on the deck - see [Ship.md](Ship.md)).

**`GameMatch`'s bodies are split over seven implementation units by topic** (all `module Game;`,
the list is repeated at the end of `Match.ixx`): `Match.cpp` (construction, `spawnWorld`, the three
frame entry points, the nav feed, the player ticks, the HUD), `MatchMap.cpp` (the generated
terrain + the per-team Base anchors), `MatchCoop.cpp` (waves, the spawn trickle, the ambient
wander, the trickle save state), `MatchNet.cpp` (teams, the join replay, every game event, the
request seams, the pause), `MatchSave.cpp` (F9/F10 + the scenario), `MatchInput.cpp` (hotbar,
modes, placement, selection, orders), `MatchLabels.cpp` (the world-label job). What more than one
of them reads — the shared constants and the structure ghost — is declared UNEXPORTED at the end
of `Match.ixx` (module linkage). `packColor` / `drawCircle` are declared the same way at the end
of `Structures.ixx` and serve every Game implementation unit (Structures, Npc, the Match files).

> **`GameMatch`, `LobbySystem` and `ChatSystem` are members of App's `Session`** (an
> `oc::optional<GameMatch>`), which is a stack local in `main()` — GameMatch holds EntityPtrs and
> Force handles, so a global would need an InitSeg slot. See **Main menu**, **Lobby** and **Chat** in
> [`Docs/Context/App/CONTEXT.md`](../App/CONTEXT.md) for the flow.

---

# The frame

Three entry points, all main thread, at three points of the frame loop (rows in the frame table of
[`Docs/Context/App/CONTEXT.md`](../App/CONTEXT.md)).

| Call | Where | What |
|---|---|---|
| `updateWindowed(camera, dt)` | `Session::updateCamera`, after the Sim post-update join (row 10) | Camera overwrite, aim and placement input (`updateGameInput`), ghost + debug draw, HUD. **SKIPPED while the main menu or lobby is active**, so a lobby client's constructed GameMatch simulates but gets no input, camera or HUD. With the "Detach camera" tweak on, the camera overwrite and the input half are skipped (see [Sync.md](Sync.md)). |
| `updatePlayer(dt)` | After `networkManager.receive`, **PRE-PHYSICS** (row 14) | **The PLAYER/CAMERA hot path and nothing else**: capsule adoption on a client, velocity steering, and the shield's body push — the direct body setters that must land BEFORE this frame's physics step. Deliberately minimal so main reaches the spatial and begin-frame kicks as early as possible. |
| `update(dt)` | AFTER the spatial + begin-frame joins and `NavSystem::update` (row 19) | The whole rest of the tick: SIM LOD focus, structures authority/mirror, materials, unit production, healing, waves, nav staging, net flushes, the labels job kick. **Spawns, destroys and spatial queries are legal again here.** Becomes the server tick in MP. |

**Consequences of `update`'s placement:** freshly spawned actors link into the spatial index at the
NEXT commit (the spawn guard keeps them visible), new bodies' velocities integrate on the NEXT step,
and the nav feed's staging feeds the NEXT frame's `NavSystem::update` — **the gather
(`gatherNavFeed`: structure roster, the World's root list for the units, player bodies) AND the Nav
setter calls are ONE POST-UPDATE job** (Sim batch) submitted by `update` and joined at row 10 of the
next frame, ahead of that frame's `NavSystem::update` (see Nav's thread contract for why the setters
are legal there). **The unit sweep is SLICED over Nav's "Rebuild interval"** — ceil(roots × dt /
interval) World roots a frame (non-units skipped), publishing when the cursor wraps — since Nav
consumes sources only at that cadence; the cull hash a cycle tests against is the previous cycle's
(one interval stale). Both post-update jobs (nav feed, ambient wander) are Normal and carry
**pre-emption points** (see Threading) so High work gets through: the nav feed every 256 swept roots,
after the sweep and before the publish; the ambient wander every 16 strolls. A unit or a stroll is
always handled whole before a point.

In game mode `InputControls::setGameMode(true)` mutes the testbed spawn and possess keys — script
event fires, hotbar routing, F5/F6 and T/R/G stay.

## SIM LOD focus

`GameMatch::update` publishes the focus every frame through `World::setSimLodFocus`: its own capsule
plus every client twin, **so no unit throttles near any player** — **plus FRIENDLY UNIT CLUSTERS**:
combat only runs inside the selection, so an army fighting far from every player (and the enemies
around it) would otherwise be dormant. Greedy clusters over the non-AI units, refreshed every
0.25 s: a unit farther than "Game/Sim LOD/Unit cluster focus radius" (40 m) from every focus seeds a
new one, up to the 16-slot cap (`World::MaxSimLodFocus`; players first, then clusters in World root
order).

**PLUS THE BASE FIELDS AS ZONES** (`World::setSimLodZones`, refreshed on the same 0.25 s timer):
`StructureSystem::collectShieldBubbles` gathers every shield structure's bubble sphere — ONE sphere
per merge group where they merged (friendly units in the group ride along), else the structure's own
bubble; blueprints and unpowered emitters have no bubble and add none — up to the 64-zone cap
(`World::MaxSimLodZones`) in roster order. A zone stamps **tier 1 + a tier 2 band, never tier 0**.
The structures themselves are `Global` (always ticking, fields always projected); the zone exists for
the ENEMY in their field: beyond every focus point it is unselected, and the far tick would teleport
it straight through the field. Inside a zone it ticks at tier 1 with its body live, so the field
pushes it.

With the LOD active the World visits ONLY entities within the outer tier radius of a focus point
or a zone's band, plus `Global true` roots. A structure beyond that radius **does not tick at all** —
no production, no flows, no turret fire.

> **EVERY BUILDING prefab authors `Global true`** (emitter, generator, lumberyard, quarry, farm, battery, fuel tank,
> solar, fabricator, bastion, lance, barracks, wall, turret, mineral silo, constructor, base, house,
> medic), so player structures are never LOD-culled. **Only the CABLE segments and the crossings
> stay LOD-selected** — they carry no stores, and hundreds of them would sit in the always-visited
> list.

`terrainroot.pre` is Global too (with `CullMode None`), so the arena's rocks and markers are selected individually by
their own position.

---

# The world

(The co-op SANDBOX WORLD stands on the procedural terrain instead — see [Modes.md](Modes.md). This section is the
flat maps: PvP.)

A flat 600 m plane (`Assets/Entities/Game/*.pre`, baseshapes solid meshes with per-prefab `Color`
tints), plus the arena's rock terrain and resource nodes. **Every enemy unit's body is the
shared box-limb model `Debug/CubeGuy.pre`** as a Scene child — size by the reference-site `Scale`,
colour by `Component GameUnit` `Color`; the GameUnit turns it to the heading and feeds its walk (The
MODEL, in [`Docs/Context/Entity/CONTEXT.md`](../Entity/CONTEXT.md)). `player.pre` keeps its own shape.

**NO win condition yet.**

## The arena's terrain grid

`CoopMap` (PvP only; co-op has no grid) carries its own `cellsX` / `cellsZ` / `cellSize` / `origin`, and
everything downstream (cell math, flood fill, rect merging, rock spawn, `clampToOpenGround`) reads
those: a per-arena rectangle at `c_pvpCellSize` 5 m (so `rock.pre`, a 10 m cube, spawns at HALF scale) plus a
`c_pvpBorderCells` (2) rock border ring = 10 m.

`finishGrid(seedCells)` does the BFS from the seeds, **seals cut-off pockets by
turning unreachable open cells into rock**, and merges the blocked runs into `m_terrainRects`. Those
rects are simultaneously the Nav obstacles, the `StructureSystem::setTerrainBlocked` rects and the
placement bounds.

Blocked cells spawn `rock.pre` (sunk to a 3–4.5 m exposed height) plus
`terrainmark.pre` — a dark-red ground plane, render-only — under ONE `m_terrainRoot` through
`spawnBatch`.

**A move order or route waypoint clicked into rock is unreachable** (the A* and every unit plan to it
fail), so `clampToOpenGround` snaps it to the nearest open cell centre.

## Determinism and the GMp event

Generation is **pure math** (`MapRng` / `mapHash` — **NEVER `glm::linearRand`**), so every
instance derives the identical arena.

The AUTHORITY broadcasts the arena as the **"GMp"** event (`[u8 EPvpMap]`), **FIRST in `onClientJoined`, before the
GPl replay** (reliable ch1 order).

**Clients defer terrain and nodes until it arrives**, so a client has no terrain until its join
replay lands. `rebuildPvpMap` no-ops on repeats.

The arena rides the F9 save (`PvpMap`). `loadGame` rebuilds it after clearing structures, and re-broadcasts GMp.

---

# Save / load

**F9 save, F10 load — server and single-player only; clients refuse.**

A full sim snapshot to `Assets/Local/gamesave.txt` through AssetParser
(`StructureSystem::saveTo` / `loadFrom` / `clearAllStructures`, `NpcSystem::saveUnits` / `loadUnits`,
`GameMatch::saveGame` / `loadGame`): structures with id / type / pos / facing / team /
blueprint / stores / route — **cable segments are ordinary Structure entries, with NO Cable nodes** — the painted
area tiles (`Area <kind> <team> <cx> <cz> <cells along X> <state> <s left to grow>`, one node per row run of one state; [Economy.md](Economy.md)),
plus the PvP arena and `PlayerPos`, the LOCAL player's body position. Co-op saves also carry the wave
clock (`WaveIndex` waves launched; `WaveTimer` seconds to the next), `MatchTime` (the HUD clock), `NightIndex` /
`Night` / `TimeOfDay` / `NightWave` / `WaveScale` (the light rules and the night's build-up, [Modes.md](Modes.md)), so
a load resumes the night. **A structure's HEIGHT comes from the world at load, not from the save**:
`loadFrom` puts it on the ground under it at its type's stand height NOW (`groundFit`, the placement's own test; the
water surface for a bridge or a gate), so a type whose model got taller or lower does not float or sink; the saved
height stays only where this instance has no ground collider under the place. **Shots are NOT saved**; projectiles
are transient and a load clears them.

**A structure entry writes only NON-DEFAULT keys**: Id, Type and Position always; Facing,
Team, Blueprint, Health, the five stores (Charge / Fuel / Minerals / Munitions / Food), Fill, OutputFrac, UnitType and
Route only when the `loadFrom` fallback (no facing, team 0, built, full health, empty stores,
no fill, dark, Grunt, no route) would not restore them. A blueprint's health is its build progress and
is always below max, so it is always written.

**The PENDING TRICKLE** rides along too (`saveTrickle` / `loadTrickle`, co-op only): a wave is sized
in points at `queueWave` and its bodies materialize over the following frames, so without it a save
mid-wave would drop everything not yet spawned. `WaveTrickle` carries the remaining points
(`Pending`), WHERE they enter (`Origin`) and march (`Dest`), the blob `Radius`, `LastArchetype`, and
the wave's rolled, JITTERED `Mix` — which cannot be re-derived from the archetype table. A resumed wave with points
left **re-seeds its Nav lane**. A save with NO trickle node CLEARS the budget: that file is the complete state. The
spacing ring (`m_waveRecent`) is deliberately not saved — it only rejects spots for a handful of spawns.

Units save type / team / pos / health / energy / source / route index **plus `Order`, the standing
MOVE ORDER destination** — written only for a real move order, never for a transient `wanderOrder`
stroll. **Only NON-DEFAULT keys are written** (a co-op save holds tens of thousands of units):
Type and Position always, the rest only when the load fallback would not restore it — team 1, a
fresh spawn's full health and battery, source 0 and route index 0 are omitted. `loadUnits`'s
fallbacks ARE those defaults; keep the two in step. `loadUnits` replays `Order` through
`orderMove(pos, fresh=false)`, so a loaded co-op wave keeps marching on the Base instead of parking
(see **Targeting range gates** ([Modes.md](Modes.md)): the order is the only wave marker), and
re-seeds each barracks' population tally from the loaded units.

`PlayerPos` is written only when the instance owns a capsule (headless writes no key), and a load
without the key leaves the player put. The load runs `GamePlayer::teleport`, which follows the same
**teleport contract** as the death respawn: physics teleport, zeroed velocity, both interpolation
poses stomped and the step stamp refreshed, plus the standing move order dropped. Both call sites —
F10 in `updateWindowed` and the `--scenario` timer — are main thread and PRE-`physics.update`, so
those direct body setters are sanctioned. **REMOTE players are not saved, and no player STATE is**
(health, energy, materials): a load leaves every player's pools as they are.

> **NO SAVE COMPATIBILITY IS KEPT.** `Type` is the raw enum INT (`EStructureType`, `ENpcType`). A type that is no
> longer used is REMOVED from the enum and from every table indexed by it (the names and spawn heights in
> Structures.cpp, the short names in Match.ixx, the prefabs in StructuresPlacement.cpp, the costs and their tweak
> indices in Settings.Game); an older save or a file in `Assets/Scenarios/` then loads wrong types. No "retired"
> slot, no load mapping.

`loadFrom` clears first (removal hooks → GRm prune connected clients) preserving ids, then the server
re-broadcasts everything (GPl, GRt, GBu). Unit entities resync through normal network despawn and
spawn.

## The profiling scenario

`runScenario(savePath)` — authority only, called once at `--scenario-at`. **In the sandbox world the load WAITS for
the Base site** (`m_scenarioWaitsForSite`): before `tickBaseSite` there is no player capsule to move and no Base, so
`tickBaseSite` runs the load right after it spawns both — the save then replaces that Base and puts the player at
`PlayerPos`, as F10 does. PvP: the select-all +
move order on the other team's Base runs from the next `update()` (`issueScenarioOrder`, retried up
to 600 frames until units, the enemy Base and the Nav raster exist). Co-op: no order — the session is
measured as saved. See **Profiling** in [`Docs/Context/Core/CONTEXT.md`](../Core/CONTEXT.md) for the
flags.
