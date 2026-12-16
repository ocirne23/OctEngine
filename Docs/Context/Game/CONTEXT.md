# Game

The game library (`Code/Game/`): its architecture rule, source files, frame, and the index of all Game topic files.
Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

**Code:** `Code/Game/Private/Match.ixx` (`GameMatch`), `Code/Game/Private/Structures.ixx` (`StructureSystem`), `Code/Game/Private/Npc.ixx` (`NpcSystem`), `Code/Game/Private/Player.ixx`; every
Game tweak: `Code/Settings/Public/Game.ixx` + `Code/Settings/Private/Game.cpp`.

**See also:** the game COMPONENTS (`GameUnitComponent` / `GameStructureComponent` / `GameProjectileComponent`)
live in Entity — see [`Docs/Context/Entity/GameComponents.md`](../Entity/GameComponents.md). Unit steering over the flow
fields is in [`Docs/Context/Nav/Steering.md`](../Nav/Steering.md).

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

This file holds the names, the architecture, the source partitions, the frame, the SIM LOD focus, the settings and the detached camera.
The rest of the Game documentation lives in topic files in this folder: read only the ones for the area you touch.

| To change | Read |
|---|---|
| **Modes and the player** | |
| Co-op basics: the sandbox world, the start, the third-person player and camera, crosshair aim, the staff beam, co-op teams, targeting range gates, known gaps | [Modes.md](Modes.md) |
| PvP: the arenas, their rock grid, resource nodes, GMp, teams, structure damage by shots and territory | [Pvp.md](Pvp.md) |
| Units and the player capsule: the unit sim / NpcSystem split, targets, melee, damage, the far tick, parked loose units, friction; the player's shield battery, healing, respawn | [Units.md](Units.md) |
| The flying ship: model, collider, flight, sea, landing, stairs, building on the deck, the rail, the helm (F) | [Ship.md](Ship.md) |
| **Co-op enemies and the night** | |
| Day and night rules: daylight burn, fields against demons, shadow form, demon bubbles, shield-less bodies; the beacon's beam and cloud hole | [CoopLight.md](CoopLight.md) |
| The waves: timing, size, spawn place and blob, unit types and costs, archetypes, heavies, body cap, raiders; the weather (rain spells, night air) | [CoopWaves.md](CoopWaves.md) |
| The faction layer (land ownership and tint), enemy outposts, lightning, the spawn fog and its signal beam | [CoopEvents.md](CoopEvents.md) |
| **Building and input** | |
| The hotbar, build bar and pages, hover cards, every key, unit selection, RMB move orders, interaction modes | [Hotbar.md](Hotbar.md) |
| What a building does: Searchlight, Wall, Gate, light tower, Barracks (followers, rally flag), House, Healer's hut, road painting, the Bases, store priority, emitter shell and starvation | [Structures.md](Structures.md) |
| World labels, health and store bars, problem badges ("No road" ...), the HUD bars and counters | [Labels.md](Labels.md) |
| Blueprints, build cost and progress, rubble, repair, the Builder's hut, grid placement and its ground tests, the ghost | [Construction.md](Construction.md) |
| The Bridge and the Gate on water, the Walkway behind a wall (deck, stairs, legs) | [Walkway.md](Walkway.md) |
| **Economy** | |
| The Base's land (the placed Beacon, the build radius), workers and population, food, building buffers | [Economy.md](Economy.md) |
| Painted Field / Mine / Timber tiles, the harvest workers of the Farm, Quarry and Lumberyard | [Areas.md](Areas.md) |
| Light on beams: hubs, links, Mirrors, Hearths, Lenses, the light balance, fields that sleep by day | [BeamLight.md](BeamLight.md) |
| Carriers on the Road: jobs, carts, worker build and repair, urgent needs, the road search | [Carriers.md](Carriers.md) |
| The cable transport (cells on power cable / pipeline / conveyor), crossings, derived networks, the cell hash | [Transport.md](Transport.md) |
| **Defence** | |
| The Cannon, the Ballista, their crews, the Ammo works and Ammo store | [Munitions.md](Munitions.md) |
| The Armory's guards, their posts and arrows, the Watch post, the Mage tower | [Armory.md](Armory.md) |
| The ward towers (Resist, Absorb, Retaliate) that strengthen walls | [Wards.md](Wards.md) |
| **Systems** | |
| Multiplayer: the game events, the structure mirror, the game blob, puppets, client requests | [Sync.md](Sync.md) |
| The F9 / F10 save, its keys, the pending wave, `--scenario` | [SaveLoad.md](SaveLoad.md) |
| When and how loud a sound plays: cues, voice limits, beds, ambience, building loops | [Sound.md](Sound.md) |
| How a sound is made: the synthesizer, thunder, crowd loops, the sound cache, `.wav` overrides, looking at a sound | [SoundSynth.md](SoundSynth.md) |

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
| Walkway | Walkway (WALK): a road segment on a scaffold, to stand behind a wall and see over it (Walkway.md) |
| Armory | Armory (ARMR): free workers take a bow and stand guard while enemies are near (Armory.md) |
| MageTower | Mage tower (MAGE): free workers take a staff and lob fireballs at the enemies (Armory.md) |
| ShipRail | Ship rail (RAIL): the ship's wall, one per edge tile of its deck (Ship.md, Building on the ship) |
| WardResist / WardAbsorb / WardRetaliate | Resist ward (WRES) / Absorb ward (WABS) / Retaliate ward (WRET): a ward tower against a wall that makes the connected wall segments stronger (Wards.md) |
| WatchPost | Watch post (WTCH): a walkable stone tower, the guards' and mages' first post, with a longer reach from it (Armory.md) |
| Ballista | Ballista (BLST): a crewed gun like the Cannon whose bolt goes through a line of demons, shadows too (Munitions.md) |
| Conveyor | Road (ROAD): the carriers walk it (the Bridge is a road segment on water). The Power cable (Light conduit) and the Pipeline (Wood track) are off the hotbar: light moves on beams |
| Farm | Farm (FARM): makes food from Field tiles (Areas.md) |
| AreaField / AreaMine / AreaTimber | Field (FIELD) / Mine (MINE) / Timber (TMBR): painted area TILES, not structures (Areas.md) |
| food (store index 4) | food |
| the hotbar pages (`buildCategoryItems` 0..5) | Emplacement (EMPL) / Unit (UNIT) / Structure (STRC) / Production (PROD) / Resource (RSRC) / Areas (AREA) |
| HUD: Energy / Materials / Grid energy / Energy gen, use | Staff light / Stone / Stored light / Light in, out |
| badges: No power cable / No pipeline, No conveyor | No light store in reach, Light blocked / No road |

## The architecture rule

**`Code/Game/` holds NO entity lists and runs NO world-wide spatial queries.**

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
(`EStructureType` + the constexpr type predicates - `isHarvestType`: the Lumberyard, the Quarry and the Farm; `isAreaType` + `EAreaKind`: the three painted areas; `isLineType` / `isBreachable`: the Wall and the Gate; `standsOnWater`: the Gate, the Bridge and the Walkway, the last two cable types (road segments) -, `ENodeType`, `GameMaxTeams`,
`GameNumUnitTypes` — `export import`ed by `Game:Structures`, so importers see one surface),
`Game:Npc`, `Game:Sound` (`GameSound`: every game sound, see [Sound.md](Sound.md)), `Game:Faction` (`FactionLayer`: whose land each cell is, see [CoopEvents.md](CoopEvents.md)),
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
pay, the pieces on the walls) - see [Transport.md](Transport.md), [Carriers.md](Carriers.md), [Areas.md](Areas.md),
[BeamLight.md](BeamLight.md), [Wards.md](Wards.md) - and
`StructuresShip.cpp` (the structures on the ship's deck: their pose, the landing edges, the deck placement, the rails
- see [Ship.md](Ship.md); the Beacon is never on the deck).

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
> [`Docs/Context/App/Menu.md`](../App/Menu.md) for the flow.

## The frame

Three entry points, all main thread, at three points of the frame loop (rows in the frame table of
[`Docs/Context/App/CONTEXT.md`](../App/CONTEXT.md)).

| Call | Where | What |
|---|---|---|
| `updateWindowed(camera, dt)` | `Session::updateCamera`, after the Sim post-update join (row 10) | Camera overwrite, aim and placement input (`updateGameInput`), ghost + debug draw, HUD. **SKIPPED while the main menu or lobby is active**, so a lobby client's constructed GameMatch simulates but gets no input, camera or HUD. With the "Detach camera" tweak on, the camera overwrite and the input half are skipped (see Detach camera, below). |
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
**pre-emption points** (see [Threading Scheduling.md](../Threading/Scheduling.md)) so High work gets through: the nav feed every 256 swept roots,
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

## The world: the flat maps

(The co-op SANDBOX WORLD stands on the procedural terrain instead — see [Modes.md](Modes.md). This section is the
flat maps: PvP.)

A flat 600 m plane (`Assets/Entities/Game/*.pre`, baseshapes solid meshes with per-prefab `Color`
tints), plus the arena's rock terrain and resource nodes. **Every enemy unit's body is the
shared box-limb model `Debug/CubeGuy.pre`** as a Scene child — size by the reference-site `Scale`,
colour by `Component GameUnit` `Color`; the GameUnit turns it to the heading and feeds its walk (The
MODEL, in [`Docs/Context/Entity/GameComponents.md`](../Entity/GameComponents.md)). `player.pre` keeps its own shape.

**NO win condition yet.**

The arenas, their rock terrain grid and the GMp event: [Pvp.md](Pvp.md).

## Settings

Every Game tweak is a member of `Globals::settings.game` (`GameSettings`, module
`Settings.Game` in `Code/Settings/`): `match` (GameMatch), `camera`, `player`, `structures`
(StructureSystem), `npc` (NpcSystem), plus the component baselines `unitParams` / `structureParams`
(`GameUnitComponent::params` / `GameStructureComponent::params` are references to them).
`Settings::registerGame` registers them ONCE at startup, so the values persist across matches. The
systems read the settings directly (`m_settings` reference members in GameMatch / StructureSystem);
a reaction to a change is a listener (`Tweak::onChange`) the system attaches and drops itself
(StructureSystem: the transport tick rate / substeps / spread re-dirty the links).

Gameplay tweaks sync automatically through the `Settings.Tweaks` `Synced` flag. **NOT Synced:**
`Game/Camera/*`, `Game/Player/Detach camera (free fly)` / `Detach focus point`, the `Game/Sim LOD`
tweaks (per-process performance) and `HUD/Label max distance`.

## What the match sets in the renderer

(The shadow preset and the cloud suppression are the top-down camera's: the co-op sandbox world does not apply them, see
[Modes.md](Modes.md).)

**Shadow preset:** the `GameMatch` ctor writes the top-down "Shadows" values into the renderer's live
tweak block through `setShadowParams` (Max distance 250 m from the player, Split lambda 0.5, Caster
pad 500 m, both biases 0) and the dtor restores whatever the sandbox had (keeping the current debug
mode). They remain editable in the tweak panel during the match.

**No volumetric clouds in a match:** the ctor calls `setCloudsSuppressed(true)` and the dtor clears
it. The clouds are a sandbox feature; the top-down camera sits under them.

**Off-screen casters** are not a game concern: the spatial `Shadow` pass (the view frustum swept
toward the sun by "Spatial/Culling/Shadow reach (m)") keeps walls and units outside the view casting
into it — see the Spatial library's docs.

**Scene focus:** `updateWindowed` calls `setSceneFocus` every frame with the player's X/Z and Y pinned
at 1 m (a jump must not scroll the GI clipmap or slide the cascades), so every distance-based quality
falloff measures from the PLAYER: the sun cascades are nested spheres around it ("Shadows/Max
distance" is metres from the player) and the RTAO fade/early-out use the same origin — the follow
camera hanging in empty sky plays no part. With the camera detached the focus stays on the player
unless the local "Game/Player/Detach focus point" tweak is on too (`clearSceneFocus`, the fly camera
takes it); `~GameMatch` clears it. See "The scene focus" in [RendererVK Lighting.md](../RendererVK/Lighting.md).

## Detach camera (F3, free fly)

**`Game/Player/Detach camera (free fly)`** (local, `GamePlayer::cameraDetached`): `Session::updateCamera`
runs the testbed `FreeFlyCameraController` INSTEAD of the follow camera (seeded from the follow view
on the flip via `setPose`, movement enabled), and `updateWindowed` skips `GameCamera::apply` and the
whole input half (`updateGameInput`: grid hotkeys, hotbar/popup clicks, mode clicks, the RMB move
order) — LMB-look and WASD belong to the fly camera. The debug draws, labels and HUD keep running; the
capsule keeps simulating (a standing move order still completes) but takes no new orders, and
`GamePlayer::tickMovement` ignores WASD. **F3 flips the tweak** (`updateWindowed`, viewport focused): on, it also
sets "Detach focus point", so the scene focus goes with the fly camera; F3 again gives the view back to the player.
