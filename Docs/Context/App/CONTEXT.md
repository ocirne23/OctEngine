# App

> Documentation for `Code/App` — the testbed executable: `main.cpp` (ONLY `main()`: the init
> sequence, the timers, the frame loop), `App.Session`, `App.InputControls`, `App.Tools`,
> `App.UnattendedRun`. (The key C capsule's strafe animation, `PlayerLocomotion`, is `Game:PlayerLocomotion`: the
> co-op player shares it.) (The lobby and chat MODELS, `LobbySystem` / `ChatSystem`, are `Game:Lobby` /
> `Game:Chat`, owned by the Session; the profile report writer is `Profiler::writeReport` with the
> injected file writer.)
> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency
> direction.
>
> The frame-loop ORDERING rules (kick/join windows, post-update jobs) are documented in the owning
> libraries: RendererVK, Spatial, Threading, UI, Entity.

App links everything, plus Game and AppScripts.

---

# The frame loop

ONE loop and ONE init sequence for every mode; `headlessServer` branches inside it. In order
([main.cpp:226](../../../Code/App/main.cpp#L226) onward):

| # | Step | Notes |
|---|---|---|
| 1 | `time.setFpsCeiling(...)` (60 while the main menu is up), then **`Time::beginFrame(...)`** | The whole frame boundary: fence wait, frame-rate limit, event-pump kick, next frame's clock. **BEFORE the "main loop" scope opens and before input is sampled** — see RendererVK. Headless calls plain `Time::update()`. |
| 2 | `ProfileScope("main loop")` opens | |
| 3 | **`joinPostUpdateJobs()`** (the FRAME batch) | Last frame's widget pass only. The SIM batch (Nav field steps, the game's nav feed + ambient wander) joins later, at row 10, so it also overlaps input, prepare and the camera. Windowed and headless alike. |
| 4 | `ui.flushMainThreadWork()` + `renderer.updateImGuiTextures()` (once a widget pass was kicked) | Deferred tweak callbacks, container imports, and the glyphs the pass baked — **the ImGui context is quiescent from the join until `ui.update()`.** Also promotes the pass's PENDING draw-data snapshot to the one present records (never earlier: the pass can finish before present). |
| 5 | `forceSystem.joinMerge()` | Last frame's merge job — **before input or drains can touch emitters.** |
| 6 | `session.serviceServerLost()` → `serviceMainMenu()` → `serviceChat()` | The menu / lobby servicing runs only while the main menu is active; the chat every windowed frame. See below. |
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
| 23 | terrain → collider (kicks its `"Terrain collider"` job; joined at row 25) → ocean → **`terrain.render(ocean)`** (one walk of the visible hand-over for chunks + ocean sectors; kicks both push jobs) → trees (joins last frame's TreeWorld bookkeeping job first, then kicks the TreeWorld POOL job: the record pool's adds / removes + `updateTreeRecords`) → rocks → clutter (after the trees: it reads their records) → `game->surveyHarvest()` (the build input's survey - the Base's land, an area box: it reads the tree records too, see The areas and the harvest in Game's Economy.md) → **`trees.kickWorldUpdate()`** (joins the pool job, then kicks the TreeWorld bookkeeping job: after its last reader, the clutter; the next trees.update joins it) → particles → force → **`renderer.kickGridBuilds()`** | The force update is the frame's LAST light source and the last writer of the force emitter slots, so the light grid's merge job and the force compaction + grid build job kick right after it (see RendererVK: the per-light work already ran inline in every `addLightInfo`). **Any new light source or emitter writer must run before this kick.** |
| 24 | `game->joinWorldLabels()` → **`ui.update(...)`** | The game's world-labels job (kicked at the end of its tick, row 19, overlapping the entity pass) feeds the widget pass's HUD overlay, so it joins right before the pass is queued. |
| 25 | **`terrainCollider.joinUpdate()`** (its box3d body create/destroy must end before the Sim batch reads bodies) → **`kickPostUpdateJobs()` → `terrain.joinRender()` → `ocean.joinRender()` → `trees.joinWorldPool()` (present reads the tree record pool) → `renderer.present()` → `terrain.kickUploads()`** (the chunk mesh uploads overlap the frame-pacing wait; joined at row 16) | Headless kicks too — **an unkicked queue only fills up.** `terrain.joinRender()` / `ocean.joinRender()` join the streamer's chunk render-push job and the ocean's sector job (kicked in their `update`s) so their `renderNode` pushes, and the ocean's wave-extent / camera-surface stores, land before present. |
| 26 | `mainLoopScope.stop()` → `profiler.endFrame()` | **The scope stops BEFORE the frame mark, so the record stays inside this frame's window.** |
| 27 | Headless: Sleep-based tick limiter (`--tickrate`) | |

After the loop: both `joinPostUpdateJobs()` batches, `world.joinSelection()` and `forceSystem.joinMerge()`
for the final in-flight work.

> **The quiescent window (16 → 18) is the whole point.** The drains, net receive and `game.updatePlayer`
> above it are the last registers and container loads, and `physics.update` does not fire contact
> scripts — so the cull and begin-frame jobs overlap the physics step, audio and the nav update.
> **Nothing added between the kicks and the joins may touch the spatial index or renderer frame
> state.**

**THE RESIZE HOLD** (main.cpp, inside the "Frame kicks" scope): while the left mouse button is down
(`SDL_GetGlobalMouseState` - an OS query, so it also sees a window-border drag in Windows' modal sizing loop on
the window thread), the renderer keeps its sizes - `setFrameView` gets the LAST viewport rect,
`SDL_EVENT_WINDOW_RESIZED` only sets `windowResizePending`, and `Renderer::setResizeHold` makes an out-of-date
swapchain skip the frame instead of rebuilding. On release: one `recreateWindowSurface` and the final viewport
rect. **A rebuild per frame of the drag recreates the DLSS feature every frame and breaks it.**

## Init order

`FileSystem::initialize` → `installFileHooks` (tweak file IO + saved values, the profile report writer) →
`Settings::registerAll` → `runCommandLineTool` → `parseCommandLine` → Window (**spawns the WINDOW
THREAD**) → `input` → **`jobSystem`** → `registerExternalHelper` + `setIdleWork` on the window thread →
renderer → UI → world (+ `setHeadless` **BEFORE any spawn**) → physics → audio → spatialIndex →
occlusionBuffer → particleSystem + forceSystem (**before any world spawn** — components register on
spawn) → networkManager → scriptEvents + `registerScriptDslBindings` → terrain / terrainCollider / trees /
rocks / clutter / ocean → `physics.setWaterSurface` (the higher of the ocean's wave surface and the rivers'
/ lakes' calm one) → VR input → `Session` + `InputControls` → the main menu or `startFromCommandLine`.

---

# Command line

Parsed by `parseCommandLine` (Session.ixx); an unknown argument logs a warning.

| Flag | Effect |
|---|---|
| `--game` | The whitebox game instead of the testbed scene. **Ignored with a headless server** — GPU field readbacks drive the authority sim. |
| `--coop` | Co-op in the sandbox world. **Needs `--game`**; clients pass it too, since the layout is local. `--tweak "Game/Coop/Spawn enemies=0"` for a game without waves. |
| `--sandbox` | Skips the main menu and boots straight into the sandbox (`startWorldAndGame(false, ...)`). Ignored with `--game`. |
| `--server` / `--connect <ip>` / `--port N` (default 27888) / `--tickrate N` (10..240, default 60; the headless tick) / `--headless` (only with `--server`) / `--no-encrypt` | |
| `--scenario <save\|default>` / `--scenario-at <sec>` (default 1) | Runs `GameMatch::runScenario` once; needs `--game`. |
| `--profile-after <sec>` / `--profile-seconds S` (the report's window before it, default 5) / `--profile-out path` (default `Local/profile.txt`) / `--profile-workers` | |
| `--quit-after <sec>` | |
| `--vram-dump <path>` | With `--quit-after`: at the quit, every live GPU allocation (`Renderer::forEachGpuAllocation`, the Memory panel's VRAM registry) is written to `<path>` (relative to `Assets/`, e.g. `Local/vram.txt`) - the total, a sum per top-level name, then each allocation largest first with its format / extent or buffer size; `(host)` = not device-local. The mesh pools come split by asset ("MeshVertex/Trees/Elm/Leaves", "MeshVertex/<free>": the memory tags in RendererVK's CONTEXT). The unattended VRAM measure: `App.exe --sandbox --quit-after 45 --vram-dump Local/vram.txt`. |
| `--screenshot-after <sec>` / `--screenshot-out path` | The frame presented after `<sec>` is written as a PNG (default `Local/screenshot.png`, relative to `Assets/`) by `Renderer::requestScreenshot`: read back from the swapchain image itself, so the window may be covered, unfocused or on another monitor. `Tools/screenshot.ps1` runs it (sandbox, fullscreen, ~10 s is enough) and copies the PNG out. |
| `--no-vsync` | Just `setOverride("Time/VSync=0")`. |
| `--tweak "Cat/Name=v"` / `--tweaks <file>` | |
| `--camera x y z dx dy dz` | The free-fly camera's start position and look direction (the window title's `pos` / `dir`), instead of `Session::START_POS` / `START_DIR`. With `Tools/screenshot.ps1` it is Claude's visual repro loop for a view the user reports. |
| `--fullscreen` | A borderless window at the desktop size (`Window::initialize`'s `fullscreen`) and the editor's docked panels hidden (`UI::setEditorPanels(false)` - the escape menu's "Debug panels"): GPU profiling at the display's full resolution (`Tools/profile.ps1 -Fullscreen`). Read in `main` itself, before the window exists. |
| `--pack <path>[@priority]` / `--packs` / `--pack-only` / `--disk-priority N` | Mounts a `.dat` pack (repeatable; without `@`, the priority it was built with; every pack and output path of the `--pack*` flags is relative to the shell's folder, other command-line paths to `Assets/`), mounts every `.dat` next to App.exe (what a run whose working directory has no `Assets/` does by itself, see Packs in File), turns the loose files off, or moves the disk in the order. Applied by `mountCommandLinePacks` (App.Tools) right after `FileSystem::initialize`, before the saved tweaks load. See Packs in [`Docs/Context/File/CONTEXT.md`](../File/CONTEXT.md). |
| `--test-path-trie` | A one-shot tool (below): `Core.BitPathTrieTest` on its generated set plus every file under `Assets/`. |
| `--pack-build [out.dat]` (+ `--pack-config <file>`, `--pack-name <name>`, `--pack-source <dir>`, `--pack-full`, `--pack-zstd [level]`, `--pack-rehash`, `--pack-exclude <prefix>`) | One-shot: builds or updates packs (`PackBuilder::build`). Without a path: every `Pack` of `Assets/dat.cfg` (or only `--pack-name`); with a path: one pack of `--pack-source` (default `Assets/`). The switches apply on top of either. It unmounts every pack first. |
| `--pack-verify <pack>` / `--pack-list <pack>` | One-shot: re-hashes every file / prints every file with its size, stored size and compression. |
| `--pack-unpack <pack> --pack-out <folder>` (+ `--pack-overwrite`) | One-shot: writes the pack's files as loose files (`PackBuilder::unpack`). Without `--pack-overwrite`, a file that already exists stays. |
| `--pack-check <pack>` (+ `--pack-mount <folder>`) | One-shot: mounts the pack alone (disk off) and reads every file back through `FileSystem` (whole, `FileReader` ranges, the queries, the recursive listing). The routing test. |

**UNATTENDED RUN** = `--profile-after`, `--quit-after` or `--screenshot-after`. It installs
`App.UnattendedRun`'s failure handling: no modal dialogs (assert / abort / OS fault box — the run FAILS
instead of hanging on a button), assert text to stderr, and an unhandled-exception filter that prints the
faulting thread's PDB-symbolized stack (file:line) to stderr. Interactive runs keep the dialogs and the
debugger break. An unattended run also counts as focused for frame pacing.

**The MAIN MENU boots when none of these apply** (`LaunchOptions::mainMenu`): not a client or server,
not `--game`, not `--sandbox`, not an unattended run, and no `--scenario`.

## One-shot tools (`App.Tools`)

A flag that runs one job instead of the engine and exits 0 (success) or 1. main calls
`runCommandLineTool(argc, argv)` after `FileSystem::initialize` and the tweak registration, before
`parseCommandLine` and before any engine system initializes. **A new tool is one function plus a row in
`c_tools`** — never a branch in main. The exit is `_Exit` after a flush: the global destructors assume a
live renderer (`~StagingManager` destroys its fences on the device).

---

# Main menu

`UI:MainMenu`, a fullscreen start screen. **The engine runs fully underneath** — renderer, UI, world,
terrain as background — and nothing mode-specific starts until a selection arrives.

Contents: co-op / PvP / sandbox buttons; a **"Load scenario (co-op)" button** with its save path field (default
`Scenarios/coop-base.txt`: `MainMenuAction::StartScenario` - offline co-op as the co-op button, then
`GameMatch::runScenario(path)`, which waits for the Base site by itself: the menu's `--game --coop --scenario <path>`; the
multiplayer fields do not apply to it). **A scenario starts at the save's own spot**: `Session::startWorldAndGame`
takes the save's `PlayerPos` as the co-op start (`m_scenarioToStart`, from the button or from `--scenario`; `--camera`
still wins), not `COOP_START_POS` - the load puts the player and the Base back where they stood, which can be
kilometres from the co-op start, and that land must be the one that streams in; a **"Host a server" checkbox** or an address field
(`ip[:port]`, empty = offline); Quit; and a **SETTINGS page built from the tweak registry** — curated
per-section category-prefix tables in MainMenu.cpp, with dev branches (any category containing Debug /
Stress / Stats / Cheats / Emitter / V3, plus Time/Paused) filtered out, rows drawn by `drawTweakVar`
shared with the TweakPanel, and `onChange` deferred through the TweakPanel's list.

**The host endpoint display** is seeded with `netGetLocalAddress()` + the launch port, then upgraded to
the EXTERNAL IP once `netGetExternalAddress()` lands — **run on a detached thread with a shared_ptr
result block, polled in `serviceMainMenu`.** The LAN address then moves to a dim note line; a failure
keeps the LAN address with a note.

**Flow:** the menu only RECORDS a `MainMenuAction`. The session polls `takeMainMenuAction()` **after the
post-update join** and runs the start in the **pre-kick window**, where main-thread spawns and the
network start are legal; `startWorldAndGame` holds its own `AllowMainThreadIO`.

A failed host or join leaves the menu up with the reason in the log. During the menu phase the testbed
keys are muted (`setGameMode(true)`) and free flight is paused; the mode start restores both.

**The mode flow lives in `App.Session`** (`Session.ixx`, which also holds `LaunchOptions` /
`parseCommandLine`, `installFileHooks` and the `g_running` flag) — a stack local in `main()` (it owns the
`oc::optional<GameMatch>`, the `LobbySystem` and the `ChatSystem`, so it must stay one: see the
`GameMatch` rule in [`Docs/Context/Game/CONTEXT.md`](../Game/CONTEXT.md)). Its methods are the phases the
loop calls in order: `serviceServerLost` / `serviceMainMenu` / `serviceChat` (row 6),
`serviceEscapeMenu` and `updateCamera` (rows 9–10), plus the network event dispatch it installs
(`installNetworkCallbacks`). `main()` itself keeps the engine init sequence INLINE (its order is the
init-order documentation), the timers and the frame loop.

**The start is SPLIT in two (both `Session` methods):**

* **`startNetworkFor(mode, startGame, address)`** — host/join plus the server join hooks. **Game modes
  wire lobby and GameMatch together, lobby FIRST.**
* **`startWorldAndGame(startGame, startCoop)`** — content, or `oc::optional<GameMatch>` emplace.

---

# Lobby (`Game:Lobby`, serviced here)

`LobbySystem` is a Session member — **plain state, no entity handles.** The UI is the MainMenu's lobby
page, with `LobbyView` / `LobbyAction` snapshots polled exactly like the menu action.

**Every MULTIPLAYER co-op or PvP pick, and offline PvP, enters the lobby instead of starting** — multiplayer to
gather players, offline PvP as a LOCAL lobby (see below). **Offline co-op starts immediately** at the default spawn (the
sandbox's seed and camera start, see Game's Modes.md), like the sandbox, so the local lobby's world block is unused for
now. Command-line runs never lobby — **a CLI game server calls `lobby.markStarted` so menu clients joining it still get
the go signal.**

## The local lobby and the world block

An offline pick calls `lobby.enter(host, coop, local = true)`: no network, no event filter, the host
is the only player, nothing is broadcast, and **Start launches at once** (`takeServerStart`, no ready
check or countdown). The page hides the roster, the ready button, the endpoint block and the chat, and
adds a second column, **the WORLD block** (`LobbyView::local` + `LobbyWorldView`, filled by
`Session::fillWorldView`):

* **Terrain seed + "Generate preview"** — `LobbyAction::GeneratePreview` → the session's
  `Procedural::TerrainPreview` (a `Session` member: it owns a job and a generator) samples the seed's
  COARSE stage into a 256² overview map (see the Procedural CONTEXT). The image crosses to the UI's
  `LobbyPreviewImage` ONCE per generation (UI cannot import Procedural) and the page uploads it into
  its own ImGui-managed texture. **A new preview first UNSEEDS a seeded world** — the diffusion
  runtime holds one seed process-wide.
* **Click the map, pick a playable-area size, then "Seed world"** — `LobbyAction::SeedWorld`
  carries the pick (0..1) and the area's side in metres (clamped 256..65536); `serviceWorldAction` turns
  it into tweak OVERRIDES: `Terrain/Seed`, `Terrain/Origin X (m)` / `Origin Z (m)` (from
  `TerrainPreview::worldOffsetAt`, so the pick becomes the engine's origin), **`Terrain/Range
  (chunks)` sized to the area** (the previous radius is remembered and restored on unseed),
  `Terrain/Enabled=1` and `Ocean/Enabled=1` — the sandbox's switch. It then starts the session's
  `Procedural::TerrainSeeder`, which **pre-generates the area's full-detail diffusion TILES,
  nearest-first, loading any already in the disk cache instead of regenerating**; the terrain MESH
  streams live over them (the streamer's pumps park on the same per-tile events). **The page's bar is
  the tile count and Start stays disabled until the seeder is done**; the map draws the generated
  tiles' footprint as a square and estimates the tile count for the chosen size. "Re-seed" moves the
  origin or changes the size; "Unseed" (`UnseedWorld`) puts back the seed, origin and ring radius the first seeding
  found (never a fixed (0, 0): the sandbox's origin is the "Terrain/Origin" tweaks, and co-op plays on that spot); an
  unseeded world is left alone.
  The seeder's tile-aligned coverage also becomes the streamer's **generated bounds**
  (`setGeneratedBounds`): the ring never requests a chunk outside it and the generator answers every
  full-detail sample past it from the coarse stage, so nothing outside the playable area costs a
  cold tile.
* **Start** first calls `TerrainGenV3::unloadModels()` for a seeded world (every tile it needs is on
  disk; the caches keep serving and nothing infers in game), then runs
  `startWorldAndGame(true, coop)` unchanged. Co-op in the sandbox world plays ON the seeded terrain (its player starts
  at (0, 0), the pick) and keeps the WHOLE world: instead of unloading the models, Start restores the ring radius and
  lifts the generated bounds, so the chunks past the area generate live. PvP and the generated co-op map keep their
  flat ground at y = 0 over it. Until a preview runs, the seed field shows "Terrain/Seed" (the sandbox's world).
  `exitToMenu` unseeds, resets the preview and switches the terrain off.

The multiplayer lobby has no world block: a client would not get the seed or the origin (they would
have to ride the game's GMp event), so the seeded world is single-player only.

**The SANDBOX content** (`startWorldAndGame`, the `!startGame` branch): the procedural world (the sky
is no entity: the renderer draws it under `Sky/Atmosphere/Enabled`) — `Terrain/Enabled` and `Ocean/Enabled` are
switched ON through tweak OVERRIDES (applied at once) and switched off again in `exitToMenu`, so every
other mode keeps its own default of off. A sandbox SERVER also spawns `Entities/Debug/networkTest.pre`.
**Co-op in the sandbox world** (`GameMatch::sandboxWorld()`, the default) throws the same two overrides right after the
match is constructed and hands it the anchor (`setWorldAnchor(pos, dir)`: `--camera` or `COOP_START_POS` /
`COOP_START_DIR`, (0, 0) when seeded) - the co-op game has its own start, apart from the sandbox camera's.

## Events (server-authoritative, reliable)

| Event | Meaning |
|---|---|
| `LbR` | Client ready toggle. |
| `LbG` | Start request — **the server re-validates that all are ready.** |
| `LbS` | Full state broadcast on every change. |
| `LbT` | Client PvP team pick. |
| `LbX` | Countdown done — launch. |

`LbS` carries the coop / countdown / started flags, the host's **co-op map settings** (seed, fill,
lanes), the PvP `numTeams` and `pvpMap`, and the roster with ready bits AND team picks.

**Clients ignore relayed `LbR` / `LbT` / `LbG` through `sender != 0`.**

## The map and match blocks

**Co-op** — the lobby page's "Map" block holds seed / fill / lanes as host-editable widgets committing
on release as a `SetMapSettings` action, read-only on clients. At launch the session hands them to the
host's GameMatch through `setMapSettings` before `spawnWorld`. **Clients still generate ONLY from the
game's GMp event — the lobby copy is display.**

**PvP** — the host's MAP combo (`EPvpMap`; **the names reach the UI through
`LobbyView::pvpMapNames`, so UI never imports Game**) and a "Number of teams" slider (2..8, commit on
release). Every player picks a team through the combo on their OWN row of the player list.

**A joiner lands on the least-populated team, lowering the count re-seats anyone above it, and any map
or team-layout change mid-countdown cancels it.** At launch the session hands count + picks + arena to
GameMatch (`setLobbyTeams`, `setPvpMap`) before `spawnWorld`.

## Ready check and launch

Ready check per player; anyone may Start once ALL are ready → a 3 s countdown on the **real clock**.
**ANY un-ready, or a mid-countdown join, cancels it.**

**The HOST's mode is authoritative**: a client's GameMatch coop flag comes from the first `LbS`, and
**that client CONSTRUCTS its GameMatch inside the dispatch** — the world is visible behind the lobby,
and `updateWindowed` is gated on menu-inactive so game input, camera and HUD stay off.

At countdown end the server spawns its world and calls `game->onClientJoined` for every lobby client.
**A client joining a RUNNING game gets `LbS(started)` BEFORE the replay**, through the join-hook order.

## Leaving

* The lobby page's **Leave** button — also on the "Connecting..." page, **the way out of a dead
  address** — becomes `exitToMenu`. Host: the server closes and every client sees a disconnect.
  Client: just its disconnect, and the server's `onClientLeft` hooks drop it.
* **A CLIENT whose server goes away** gets `NetworkManager::setOnServerLost`, fired inside `receive()`
  before the auto-reconnect. **The callback only sets a flag** and `serviceServerLost` runs `exitToMenu`
  at the next loop top (pre-kick window; the shutdown ends the reconnect), with a "Disconnected from the
  server" status line. **Command-line clients keep the auto-reconnect.**

**Known limit:** a CLI `--game --connect` client in a menu-hosted lobby never readies — its lobby is
inert, so the host cannot start.

---

# Chat (`Game:Chat`, serviced here)

`ChatSystem` (Game's `Chat.ixx`), a Session member next to the lobby. The UI is `UI:ChatPanel`: the
session pushes a `ChatView` snapshot **only when `chat.generation()` changed**, and polls
`takeChatOutgoing()` every frame.

Drawn EMBEDDED in the lobby page and as a translucent OVERLAY in the game layout's bottom-right corner
(co-op and PvP; single player fires locally only).

**ONE event, `"ChM"` [string ≤ 200 chars], reliable.** A sent line is `fireNetworkEvent`'d — the local
fire is our own log entry, and **the server relays to the other clients re-attributed to the real
sender.** The session's dispatcher routes "ChM" to `chat.handleNetEvent()` BEFORE the Lb*/game split.

Both server-side event filters admit it: `ChatSystem::allowsEvent` in the lobby filter, and **the Game
layer's `Gq*` filter repeats the 256-byte cap (`ChatSystem::c_maxEventBytes`) by hand.**

Names are "Host" / "Player N", like the lobby roster. The log survives lobby → match and resets on
exit-to-menu; 100 messages kept.

**Keys:** Enter with no active widget opens the input line — **read through ImGui, so it works while
the game viewport owns the keyboard**; Enter sends; Esc cancels. In-game both refocus `##GameViewport`
so the viewport-focus hotkey gate re-arms — **while typing, the grid hotkeys are off because the
viewport is not focused.**

---

# The escape menu

Esc opens it in **every running mode plus the LOBBY page**, never over the main menu's front or
settings pages.

**In game mode the game's own Esc cancel chain keeps first claim**: the overlay opens only once
`GameMatch::escWouldCancel()` is false — no pending two-click flow, no armed item, no open hotbar page,
and the mode is Select.

Actions: Resume / Pause / ExitToMenu / Quit (+ Unpause from the paused box). **The teardown runs in
the pre-kick window**, where main-thread entity destruction and the network shutdown are legal.

**The SHARED GAME PAUSE.** Opening the escape menu does NOT pause the sim (a co-op peer's game must
keep running under your menu). "Pause game" (offered over a running game only) calls
`GameMatch::requestPause(true)`: the authority flips `Time::setPaused` and broadcasts **GPz**; a
client sends a **GqZ** request instead, which the server applies and re-broadcasts — so **any
player may pause, and any player may resume**. The session mirrors `game->isPaused()` into
`UI::setGamePaused` every frame: while set, `MainMenu::renderPausedBox` draws a centered PAUSED box
(under the escape menu, no dim) with a Resume button (`EscapeMenuAction::Unpause` →
`requestPause(false)`). The transport keeps running on the real clock, so the resume event still
arrives while the sim clock stands still; the join replay sends GPz to a late joiner; `~GameMatch`
clears the pause so exit-to-menu never strands the clock.

While the overlay is over a RUNNING game **the frame camera is left untouched** — neither the game's
follow cam nor the fly camera runs, because the fly-camera branch would overwrite it with the testbed
camera's pose.

The overlay also carries the **"Debug panels"** checkbox, and next to it **"Pause profiler"** —
`Profiler::setPaused` without the Profiler panel's own UI in the frame (the panel adopts the state when
it next shows). Both show in the game layout AND the editor layout (sandbox, command-line testbed), not
in the lobby. "Debug panels" has one state per layout: in game it drives the side panel (default off),
in the editor it shows or hides every docked panel, leaving only the viewport (default on). See the UI
CONTEXT.

---

# Testbed keys (`InputControls`)

`InputControls` is headless-inert — `update` runs only in the windowed branch, and headless has no key
events.

**In game mode (`setGameMode(true)`, also during the main menu) only Esc, the W/A/S/D/LShift/Space script
events, T/R/G, F5, F6, F7 and Pause/Break stay**; every other key below is muted and `update` does
nothing. Outside game mode, **while the game HUD's hotbar is ACTIVE, keys 1..9 and 0 (without Ctrl)
select hotbar slots 0..9** and fire the `"Hotbar Select"` script event; the testbed meanings of those keys
are skipped.

## Always

| Key | Action |
|---|---|
| F5 | Reload shaders |
| F6 | Recompile and hot-reload the script the Script Editor is editing (`scriptHost.reloadCurrentScript`) |
| F7 | Write the profiler text report (to `--profile-out`): the mean over the next `--profile-seconds` |
| Pause/Break | Toggle the global simulation pause (`Time::setPaused`, also the "Time/Paused" tweak) — see Core's two clocks |
| T / R / G | Gizmo Translate / Rotate / Scale |
| Esc | The escape menu (see above) |

**Script events fired on every press and release:** W/A/S/D, LShift, Space → `"W Down"` / `"W Up"` etc.

## Lights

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

## Physics and force

| Key | Action |
|---|---|
| 8 / 9 | Spawn + throw a `physicsCube` / `physicsSphere` |
| N | Spawn a force emitter from the `Force/Emitter` tweak values |
| M | Re-apply those tweaks to the LAST spawned emitter |
| H | Forcefield stress burst — **500 random emitters** (random team, reach, focus) in a 150 m disc; press repeatedly to stack |
| F | Throw a physics sphere carrying a small team-1 forcefield — **enemy bubbles knock it back through the GPU force readback** |
| J | Drop an 11×11 territory-query grid 10 m ahead (`Force/Debug/Draw queries` colours each point by owning team) |
| B | **Clear** the spawned emitters, queries and force balls |

## Rendering debug

| Key | Action |
|---|---|
| L | Aim the sun down the camera forward |
| X | A blast in the smoke (`Renderer::addSmokeBlast`) where the view meets the world within 200 m, 1 m above it (nothing in reach: 12 m ahead); its size and time are the "Smoke/Debug/Debug blast" rows. Plain X; Ctrl+X stays cut |

## Player control

**`C` toggles player control** (plain C; Ctrl+C stays copy), and **`V` toggles first/third person**
(third pulls in on a wall raycast).

* **On a network client** it drives the locally-owned entity (see Multiplayer) with the same camera
  follow.
* **Single player or server** it spawns and possesses a local upright `Entities/Debug/playerCapsule.pre`
  (`LockRotation`): camera-relative WASD velocity steering, Space jump off a ground raycast, LShift
  sprint (×2).
* **The possessed player presses the snow** (`stampPlayerSnow`, either case: the units' track rule on its shape's
  bottom; see The deformation in [`Docs/Context/RendererVK/Snow.md`](../RendererVK/Snow.md)).
* **The possessed player moves the smoke** (`disturbPlayerSmoke`, either case, called beside `stampPlayerSnow`: its
  body's box and velocity as a disturber of the air; see The disturbers in
  [`Docs/Context/RendererVK/Smoke.md`](../RendererVK/Smoke.md)). In the water its `PhysicsComponent` adds the body
  itself (The wake field in [`Docs/Context/Procedural/Ocean.md`](../Procedural/Ocean.md)).
* The camera follows the shown body pose. Eye height (0.55 m) and the sprint factor are constants in
  `InputControls`. The third-person distance starts at 3.5 m, and **the mouse wheel zooms it** (1..20 m, 10 % a notch);
  while possessed the fly camera ignores the wheel (its fly speed stays as it was); move speed, acceleration and jump speed are the
  `Network/Player` tweaks (`AppControlsSettings`).
* **The local capsule is CAMERA-LOCKED STRAFE**, `Game:PlayerLocomotion` (called at the end of `updateLocalPlayer`;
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
  runs the same strafe from `GamePlayer` (see Game's Modes.md).
* **`InputControls::applyPlayerCamera` overrides the frame camera right after the fly camera** in
  `Session::updateCamera`.

## Network testing

| Key | Action |
|---|---|
| U (not on a client) | Throw `Entities/Debug/netPhysCube.pre` (replicates to the clients on a server) |
| C (client) | Toggle player control |
| K | Fire the `"NetPing"` network event |

---

# The profile report writer

`Globals::profiler.writeReport(path, options)` (Core) writes `buildReport` through the writer
`installFileHooks` injects with `setReportWriter` at startup — **because Core does no IO**, the same
pattern as the tweak registry's `setFileIo`: the lambda creates the directory and writes through
FileSystem with main-thread IO allowed explicitly. Wired to F7, the Profiler panel's Dump button, and
the `--profile-after` timer. See **Profiling** in [`Docs/Context/Core/CONTEXT.md`](../Core/CONTEXT.md).
