# App

The testbed executable: the ONE frame loop with its ordering rules, the init order, the testbed keys and player control, and the
profile report writer.

**Code:** `Code/App`: [main.cpp](../../../Code/App/main.cpp) (ONLY `main()`: the init sequence, the timers, the frame loop),
[Session.ixx](../../../Code/App/Session.ixx) (`App.Session`), [InputControls.ixx](../../../Code/App/InputControls.ixx)
(`App.InputControls`), [Tools.ixx](../../../Code/App/Tools.ixx) (`App.Tools`),
[UnattendedRun.ixx](../../../Code/App/UnattendedRun.ixx) (`App.UnattendedRun`).

> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

## The documentation files

| To change | Read |
|---|---|
| The main menu, the settings page, the lobby, "Seed world", the chat, the escape menu, the shared game pause, starting / leaving a mode (`App.Session`) | [Menu.md](Menu.md) |
| A command-line flag, unattended runs, one-shot tools (`App.Tools`) | [CommandLine.md](CommandLine.md) |
| The frame loop, the init order, the testbed keys, possessing the player capsule | this file |

The frame-loop ORDERING rules (kick/join windows, post-update jobs) are documented in the owning
libraries: RendererVK, Spatial, Threading, UI, Entity.

App links everything, plus Game and AppScripts. What App uses but does not hold:

* The lobby and chat MODELS, `LobbySystem` / `ChatSystem`, are `Game:Lobby` / `Game:Chat`, owned by the Session.
* The key C capsule's strafe animation, `PlayerLocomotion`, is `Game:PlayerLocomotion`: the co-op player shares it.
* The profile report writer is `Profiler::writeReport` with the injected file writer.

---

## The frame loop

ONE loop and ONE init sequence for every mode; `headlessServer` branches inside it. In order
(the `while (g_running)` loop of [main.cpp](../../../Code/App/main.cpp)):

| # | Step | Notes |
|---|---|---|
| 1 | `time.setFpsCeiling(...)` (60 while the main menu is up), then **`Time::beginFrame(...)`** | The whole frame boundary: fence wait, frame-rate limit, event-pump kick, next frame's clock. **BEFORE the "main loop" scope opens and before input is sampled** — see RendererVK. Headless calls plain `Time::update()`. |
| 2 | `ProfileScope("main loop")` opens | |
| 3 | **`joinPostUpdateJobs()`** (the FRAME batch) | Last frame's widget pass only. The SIM batch (Nav field steps, the game's nav feed + ambient wander) joins later, at row 10, so it also overlaps input, prepare and the camera. Windowed and headless alike. |
| 4 | `ui.flushMainThreadWork()` + `renderer.updateImGuiTextures()` (once a widget pass was kicked) | Deferred tweak callbacks, container imports, and the glyphs the pass baked — **the ImGui context is quiescent from the join until `ui.update()`.** Also promotes the pass's PENDING draw-data snapshot to the one present records (never earlier: the pass can finish before present). |
| 5 | `forceSystem.joinMerge()` | Last frame's merge job — **before input or drains can touch emitters.** |
| 6 | `session.serviceServerLost()` → `serviceMainMenu()` → `serviceChat()` | The menu / lobby servicing runs only while the main menu is active; the chat every windowed frame. See [Menu.md](Menu.md). |
| 7 | `TweakRegistry::update(dt)` | Synced change detection. |
| 8 | `input.update` → **`ui.prepare()`** → `controls.update` | The panel prepare jobs overlap everything down to `ui.update`. |
| 9 | `session.serviceEscapeMenu()` | |
| 10 | **`joinPostUpdateJobs(Sim)`**, then `session.updateCamera` (first the RELATIVE mouse mode edge: on while a co-op sandbox-world game runs on screen with `wantsMouseCapture()`, no escape menu and the viewport focused - `Window::setRelativeMouseMode`, a queued window op): `game->updateWindowed` (fly camera first when `game->cameraDetached()` — the "Game/Player/Detach camera" tweak, seeded via `setPose` on the flip) **or** VR **or** fly camera + `applyPlayerCamera` | The Sim join sits before the frame's first main-thread write to units/rosters (unit orders in the windowed tick, the entity-change drains at row 11); headless joins it before the script drain instead. |
| 11 | Script reload requests and the UI `EntityChange` drain (windowed), then the script `EntityChange` drain | |
| 12 | `simDeltaSec = time.getSimDeltaSec()`, `jobSystem.setFrameHasPhysicsStep(physics.willStep(simDt))` | **Read HERE, after the input dispatch and tweak poll, so a pause toggle applies to this very frame.** |
| 13 | `networkManager.receive(dt)` | Snapshot targets and events land before the sim reads them. |
| 14 | `game->updatePlayer(simDt)` | ONLY the player-body writes (pre-physics). |
| 15 | `scriptContext.update(...)` | |
| 16 | **`world.joinSelection()`**, **`terrain.joinUploads()`** (last frame's chunk mesh upload job, kicked after present — the begin-frame job and the entity pass read the mesh tables it grows), then **KICKS: `renderer.setFrameView` → `spatialIndex.kickUpdateJob` → `renderer.kickBeginFrameJob`** | The join: last frame's SIM LOD selection query (fired at the end of `world.update`) must be done before the commit inside the spatial kick — normally a no-op. The kicks run under a `"Frame kicks"` scope, which attributes the submit + wake cost. |
| 17 | `physics.update(simDt)` | ≤ 1 step; contact events stay buffered. |
| 18 | `audio.update` → **`navSystem.update(simDt)`** → **`joinBeginFrameJob` → `joinUpdateJob`** | Headless instead calls `spatialIndex.commitFrame()` (and runs no nav update). |
| 19 | `game->update(simDt)` **or** `world.setSimLodFocus(&camera.position, 1)` | The rest of the game tick; also publishes the SIM LOD focus. |
| 20 | `physics.dispatchContactEvents(...)` | **AFTER the joins** — contact scripts query the index and can touch renderer state. |
| 21 | **`world.update(renderer, simDt)`** | The parallel entity pass. |
| 22 | `networkManager.send(dt)` | Server: snapshot entities at their POST-update poses. |
| 23 | The procedural systems, then particles → force → **`renderer.kickGridBuilds()`** | The order and its reasons: [row 23](#row-23-the-procedural-systems-and-the-grid-kick) below. **Any new light source or emitter writer must run before this kick.** |
| 24 | `game->joinWorldLabels()` → **`ui.update(...)`** | The game's world-labels job (kicked at the end of its tick, row 19, overlapping the entity pass) feeds the widget pass's HUD overlay, so it joins right before the pass is queued. |
| 25 | **`terrainCollider.joinUpdate()`** (its box3d body create/destroy must end before the Sim batch reads bodies) → **`kickPostUpdateJobs()` → `terrain.joinRender()` → `ocean.joinRender()` → `trees.joinWorldPool()` (present reads the tree record pool) → `renderer.present()` → `terrain.kickUploads()`** (the chunk mesh uploads overlap the frame-pacing wait; joined at row 16) | Headless kicks too — **an unkicked queue only fills up.** `terrain.joinRender()` / `ocean.joinRender()` join the streamer's chunk render-push job and the ocean's sector job (kicked in their `update`s) so their `renderNode` pushes, and the ocean's wave-extent / camera-surface stores, land before present. |
| 26 | `mainLoopScope.stop()` → `profiler.endFrame()` | **The scope stops BEFORE the frame mark, so the record stays inside this frame's window.** |
| 27 | Headless: Sleep-based tick limiter (`--tickrate`) | |

After the loop: both `joinPostUpdateJobs()` batches, `world.joinSelection()` and `forceSystem.joinMerge()`
for the final in-flight work.

### The quiescent window (rows 16 → 18)

> **The quiescent window (16 → 18) is the whole point.** The drains, net receive and `game.updatePlayer`
> above it are the last registers and container loads, and `physics.update` does not fire contact
> scripts — so the cull and begin-frame jobs overlap the physics step, audio and the nav update.
> **Nothing added between the kicks and the joins may touch the spatial index or renderer frame
> state.**

### Row 23: the procedural systems and the grid kick

In order:

1. terrain
2. collider (kicks its `"Terrain collider"` job; joined at row 25)
3. ocean
4. **`terrain.render(ocean)`** (one walk of the visible hand-over for chunks + ocean sectors; kicks both push jobs)
5. trees (joins last frame's TreeWorld bookkeeping job first, then kicks the TreeWorld POOL job: the record pool's adds / removes +
   `updateTreeRecords`)
6. rocks
7. clutter (after the trees: it reads their records)
8. `game->surveyHarvest()` (the build input's survey - the Base's land, an area box: it reads the tree records too, see the areas and the
   harvest in [Game's Areas.md](../Game/Areas.md))
9. **`trees.kickWorldUpdate()`** (joins the pool job, then kicks the TreeWorld bookkeeping job: after its last reader, the clutter; the
   next trees.update joins it)
10. particles
11. force
12. **`renderer.kickGridBuilds()`**

The force update is the frame's LAST light source and the last writer of the force emitter slots, so the light grid's merge job and the
force compaction + grid build job kick right after it (see RendererVK: the per-light work already ran inline in every `addLightInfo`).
**Any new light source or emitter writer must run before this kick.**

### The resize hold

**THE RESIZE HOLD** (main.cpp, inside the "Frame kicks" scope): while the left mouse button is down
(`SDL_GetGlobalMouseState` - an OS query, so it also sees a window-border drag in Windows' modal sizing loop on
the window thread), the renderer keeps its sizes - `setFrameView` gets the LAST viewport rect,
`SDL_EVENT_WINDOW_RESIZED` only sets `windowResizePending`, and `Renderer::setResizeHold` makes an out-of-date
swapchain skip the frame instead of rebuilding. On release: one `recreateWindowSurface` and the final viewport
rect. **A rebuild per frame of the drag recreates the DLSS feature every frame and breaks it.**

---

## Init order

1. `FileSystem::initialize`
2. `installFileHooks` (tweak file IO + saved values, the profile report writer)
3. `Settings::registerAll`
4. `runCommandLineTool`
5. `parseCommandLine`
6. Window (**spawns the WINDOW THREAD**)
7. `input`
8. **`jobSystem`**
9. `registerExternalHelper` + `setIdleWork` on the window thread
10. renderer
11. UI
12. world (+ `setHeadless` **BEFORE any spawn**)
13. physics
14. audio
15. spatialIndex
16. occlusionBuffer
17. particleSystem + forceSystem (**before any world spawn** — components register on spawn)
18. networkManager
19. scriptEvents + `registerScriptDslBindings`
20. terrain / terrainCollider / trees / rocks / clutter / ocean
21. `physics.setWaterSurface` (the higher of the ocean's wave surface and the rivers' / lakes' calm one)
22. VR input
23. `Session` + `InputControls`
24. the main menu or `startFromCommandLine`

Teardown is not here: it is ordered by init_seg (Globals and teardown in CLAUDE.md).

---

## Testbed keys (`InputControls`)

`InputControls` is headless-inert — `update` runs only in the windowed branch, and headless has no key
events.

**In game mode (`setGameMode(true)`, also during the main menu) only Esc, the W/A/S/D/LShift/Space script
events, T/R/G, F5, F6, F7 and Pause/Break stay**; every other key below is muted and `update` does
nothing. Outside game mode, **while the game HUD's hotbar is ACTIVE, keys 1..9 and 0 (without Ctrl)
select hotbar slots 0..9** and fire the `"Hotbar Select"` script event; the testbed meanings of those keys
are skipped.

### Always

| Key | Action |
|---|---|
| F5 | Reload shaders |
| F6 | Recompile and hot-reload the script the Script Editor is editing (`scriptHost.reloadCurrentScript`) |
| F7 | Write the profiler text report (to `--profile-out`): the mean over the next `--profile-seconds` |
| Pause/Break | Toggle the global simulation pause (`Time::setPaused`, also the "Time/Paused" tweak) — see "`Core.Time` — the two clocks" in the [Core CONTEXT](../Core/CONTEXT.md) |
| T / R / G | Gizmo Translate / Rotate / Scale |
| Esc | The escape menu (see [Menu.md](Menu.md#the-escape-menu)) |

**Script events fired on every press and release:** W/A/S/D, LShift, Space → `"W Down"` / `"W Up"` etc.

### Lights

| Key | Spawns at the camera |
|---|---|
| 2 | Point light, range 25, intensity 50, random colour |
| 3 | Point light, range 15.5..16.5, intensity 30, random colour |
| 4 | Spot along the camera direction, range 12.5, intensity 20, cone 25°, edge softness 0.25 |
| 5 | Area quad, 1×1, range 10, emitting along the camera direction |
| 6 | Beam, radius 0.1, length 1, range 10, axis = camera up |
| 7 | Burst of 100 small random point lights near the world origin (not the camera) |

All share ONE spawn template (a lone Light component); the values live on the component and are
**deliberately not serialized**.

### Physics and force

| Key | Action |
|---|---|
| 8 / 9 | Spawn + throw a `physicsCube` / `physicsSphere` |
| N | Spawn a force emitter from the `Force/Emitter` tweak values |
| M | Re-apply those tweaks to the LAST spawned emitter |
| H | Forcefield stress burst — **500 random emitters** (random team, reach, focus) in a 150 m disc; press repeatedly to stack |
| F | Throw a physics sphere carrying a small team-1 forcefield — **enemy bubbles knock it back through the GPU force readback** |
| J | Drop an 11×11 territory-query grid 10 m ahead (`Force/Debug/Draw queries` colours each point by owning team) |
| B | **Clear** the spawned emitters, queries and force balls |

### Rendering debug

| Key | Action |
|---|---|
| L | Aim the sun down the camera forward |
| X | A blast in the smoke (`Renderer::addSmokeBlast`) where the view meets the world within 200 m, 1 m above it (nothing in reach: 12 m ahead); its size and time are the "Smoke/Debug/Debug blast" rows. Plain X; Ctrl+X stays cut |

### Network testing

| Key | Action |
|---|---|
| U (not on a client) | Throw `Entities/Debug/netPhysCube.pre` (replicates to the clients on a server) |
| C (client) | Toggle player control |
| K | Fire the `"NetPing"` network event |

---

## Player control (key C)

**`C` toggles player control** (plain C; Ctrl+C stays copy), and **`V` toggles first/third person**
(third pulls in on a wall raycast).

* **On a network client** it drives the locally-owned entity (see [Entity's Multiplayer.md](../Entity/Multiplayer.md)) with the same
  camera follow.
* **Single player or server** it spawns and possesses a local upright `Entities/Debug/playerCapsule.pre`
  (`LockRotation`): camera-relative WASD velocity steering, Space jump off a ground raycast, LShift
  sprint (×2).
* **The possessed player presses the snow** (`stampPlayerSnow`, either case: the units' track rule on its shape's
  bottom; see the deformation in [`Docs/Context/RendererVK/SnowTracks.md`](../RendererVK/SnowTracks.md)).
* **The possessed player moves the smoke** (`disturbPlayerSmoke`, either case, called beside `stampPlayerSnow`: its
  body's box and velocity as a disturber of the air; see The disturbers in
  [`Docs/Context/RendererVK/Smoke.md`](../RendererVK/Smoke.md)). In the water its `PhysicsComponent` adds the body
  itself (the wake field in [`Docs/Context/Procedural/OceanWake.md`](../Procedural/OceanWake.md)).

### The camera

* The camera follows the shown body pose. Eye height (0.55 m) and the sprint factor are constants in
  `InputControls`. The third-person distance starts at 3.5 m, and **the mouse wheel zooms it** (1..20 m, 10 % a notch);
  while possessed the fly camera ignores the wheel (its fly speed stays as it was); move speed, acceleration and jump speed are the
  `Network/Player` tweaks (`AppControlsSettings`).
* **`InputControls::applyPlayerCamera` overrides the frame camera right after the fly camera** in
  `Session::updateCamera`.

### The strafe animation (`Game:PlayerLocomotion`)

**The local capsule is CAMERA-LOCKED STRAFE**, `Game:PlayerLocomotion` (called at the end of `updateLocalPlayer`;
the prefab carries `ThirdPersonAnimator` from `Animations/thirdPerson.apl` and no script). With only forward clips:

* the entity yaw follows the camera yaw;
* the `Hips` bone turns (a model-space rotation, so the legs follow) toward the velocity, and `Spine` / `Chest` / `Neck`
  turn back by the same total, so the chest stays on the camera;
* past ~110 deg from the facing (back to forward below ~70 deg) the hips aim at the opposite direction and the
  locomotion plays in REVERSE;
* the `gait` parameter (0 idle, 1 walk, 2 run) and the stride-matched playback `rate` (ground speed over the blended
  stride, from the `Player/Locomotion` clip speeds) stop the feet sliding;
* standing still, the feet stay planted while the camera turns, until the twist passes "Idle turn angle";
* the upper body leans into the horizontal acceleration.

The network client path (`updatePlayerControl`, `netPlayerCapsule.pre`) and the game's `player.pre` keep
`PlayerBody.dsl`: facing from the position change, `CharacterAnimator`. The co-op sandbox world's `playerCoop.pre`
runs the same strafe from `GamePlayer` (see [Game's Modes.md](../Game/Modes.md)).

---

## The profile report writer

`Globals::profiler.writeReport(path, options)` (Core) writes `buildReport` through the writer
`installFileHooks` injects with `setReportWriter` at startup — **because Core does no IO**, the same
pattern as the tweak registry's `setFileIo`: the lambda creates the directory and writes through
FileSystem with main-thread IO allowed explicitly. Wired to F7, the Profiler panel's Dump button, and
the `--profile-after` timer. See [`Docs/Context/Core/Profiling.md`](../Core/Profiling.md).
