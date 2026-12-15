# Main menu, lobby, chat and escape menu (the mode flow)

How a game mode starts and ends: the fullscreen main menu, the co-op / PvP lobby (ready check, map and team picks, the local lobby's
"Seed world" block), the text chat, the escape menu with the shared game pause, and the way back to the menu.

**Code:** [Session.ixx](../../../Code/App/Session.ixx) (`App.Session`: the flow), `Code/Game/Private/Lobby.ixx` (`LobbySystem`),
`Code/Game/Private/Chat.ixx` (`ChatSystem`), `Code/UI/Private/MainMenu/`, `Code/UI/Private/Chat/ChatPanel.ixx`.

**See also:** [UI's Panels.md](../UI/Panels.md) (how the menu, the lobby page and the chat draw), [CONTEXT.md](CONTEXT.md) (where the
frame loop services them), [Game's Modes.md](../Game/Modes.md) and [Pvp.md](../Game/Pvp.md) (the modes),
[CommandLine.md](CommandLine.md) (starting a mode without the menu).

---

## Who owns the mode flow (`App.Session`)

**The mode flow lives in `App.Session`** (`Session.ixx`, which also holds `LaunchOptions` /
`parseCommandLine`, `installFileHooks` and the `g_running` flag) — a stack local in `main()` (it owns the
`oc::optional<GameMatch>`, the `LobbySystem` and the `ChatSystem`, so it must stay one: see the
`GameMatch` rule in [`Docs/Context/Game/CONTEXT.md`](../Game/CONTEXT.md)).

Its methods are the phases the loop calls in order: `serviceServerLost` / `serviceMainMenu` / `serviceChat` (row 6 of the
[frame loop](CONTEXT.md#the-frame-loop)), `serviceEscapeMenu` and `updateCamera` (rows 9–10), plus the network event dispatch it
installs (`installNetworkCallbacks`). `main()` itself keeps the engine init sequence INLINE (its order is the
init-order documentation), the timers and the frame loop.

**The start is SPLIT in two (both `Session` methods):**

* **`startNetworkFor(mode, startGame, address)`** — host/join plus the server join hooks. **Game modes
  wire lobby and GameMatch together, lobby FIRST.**
* **`startWorldAndGame(startGame, startCoop)`** — content, or `oc::optional<GameMatch>` emplace.

### The sandbox content

**The SANDBOX content** (`startWorldAndGame`, the `!startGame` branch): the procedural world (the sky
is no entity: the renderer draws it under `Sky/Atmosphere/Enabled`) — `Terrain/Enabled` and `Ocean/Enabled` are
switched ON through tweak OVERRIDES (applied at once) and switched off again in `exitToMenu`, so every
other mode keeps its own default of off. A sandbox SERVER also spawns `Entities/Debug/networkTest.pre`.

**Co-op in the sandbox world** (`GameMatch::sandboxWorld()`, the default) throws the same two overrides right after the
match is constructed and hands it the anchor (`setWorldAnchor(pos, dir)`: `--camera` or `COOP_START_POS` /
`COOP_START_DIR`, (0, 0) when seeded) - the co-op game has its own start, apart from the sandbox camera's.

---

## Main menu

`UI:MainMenu`, a fullscreen start screen. **The engine runs fully underneath** — renderer, UI, world,
terrain as background — and nothing mode-specific starts until a selection arrives.

Contents:

* co-op / PvP / sandbox buttons;
* a **"Load scenario (co-op)" button** with its save path field (see below);
* a **"Host a server" checkbox** or an address field (`ip[:port]`, empty = offline);
* Quit;
* a **SETTINGS page built from the tweak registry** — curated per-section category-prefix tables in MainMenu.cpp, with dev branches
  (any category containing Debug / Stress / Stats / Cheats / Emitter / V3, plus Time/Paused) filtered out, rows drawn by
  `drawTweakVar` shared with the TweakPanel, and `onChange` deferred through the TweakPanel's list.

### Load scenario

The path field's default is `Scenarios/coop-base.txt`: `MainMenuAction::StartScenario` - offline co-op as the co-op button, then
`GameMatch::runScenario(path)`, which waits for the Base site by itself: the menu's `--game --coop --scenario <path>`. The
multiplayer fields do not apply to it.

**A scenario starts at the save's own spot**: `Session::startWorldAndGame` takes the save's `PlayerPos` as the co-op start
(`m_scenarioToStart`, from the button or from `--scenario`; `--camera` still wins), not `COOP_START_POS` - the load puts the player and
the Base back where they stood, which can be kilometres from the co-op start, and that land must be the one that streams in.

### The host endpoint display

**The host endpoint display** is seeded with `netGetLocalAddress()` + the launch port, then upgraded to
the EXTERNAL IP once `netGetExternalAddress()` lands — **run on a detached thread with a shared_ptr
result block, polled in `serviceMainMenu`.** The LAN address then moves to a dim note line; a failure
keeps the LAN address with a note.

### How a pick starts

**Flow:** the menu only RECORDS a `MainMenuAction`. The session polls `takeMainMenuAction()` **after the
post-update join** and runs the start in the **pre-kick window**, where main-thread spawns and the
network start are legal; `startWorldAndGame` holds its own `AllowMainThreadIO`.

A failed host or join leaves the menu up with the reason in the log. During the menu phase the testbed
keys are muted (`setGameMode(true)`) and free flight is paused; the mode start restores both.

---

## Lobby (`Game:Lobby`, serviced here)

`LobbySystem` is a Session member — **plain state, no entity handles.** The UI is the MainMenu's lobby
page, with `LobbyView` / `LobbyAction` snapshots polled exactly like the menu action.

**Every MULTIPLAYER co-op or PvP pick, and offline PvP, enters the lobby instead of starting** — multiplayer to
gather players, offline PvP as a LOCAL lobby (see below). **Offline co-op starts immediately** at the default spawn (the
sandbox's seed and camera start, see [Game's Modes.md](../Game/Modes.md)), like the sandbox, so the local lobby's world block is
unused for now. Command-line runs never lobby — **a CLI game server calls `lobby.markStarted` so menu clients joining it still get
the go signal.**

### Events (server-authoritative, reliable)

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

### The map and match blocks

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

### Ready check and launch

Ready check per player; anyone may Start once ALL are ready → a 3 s countdown on the **real clock**.
**ANY un-ready, or a mid-countdown join, cancels it.**

**The HOST's mode is authoritative**: a client's GameMatch coop flag comes from the first `LbS`, and
**that client CONSTRUCTS its GameMatch inside the dispatch** — the world is visible behind the lobby,
and `updateWindowed` is gated on menu-inactive so game input, camera and HUD stay off.

At countdown end the server spawns its world and calls `game->onClientJoined` for every lobby client.
**A client joining a RUNNING game gets `LbS(started)` BEFORE the replay**, through the join-hook order.

### Leaving, and a lost server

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

## The local lobby and the world block (terrain seed, preview, "Seed world")

An offline pick calls `lobby.enter(host, coop, local = true)`: no network, no event filter, the host
is the only player, nothing is broadcast, and **Start launches at once** (`takeServerStart`, no ready
check or countdown). The page hides the roster, the ready button, the endpoint block and the chat, and
adds a second column, **the WORLD block** (`LobbyView::local` + `LobbyWorldView`, filled by
`Session::fillWorldView`).

The multiplayer lobby has no world block: a client would not get the seed or the origin (they would
have to ride the game's GMp event), so the seeded world is single-player only.

### Generate preview

**Terrain seed + "Generate preview"** — `LobbyAction::GeneratePreview` → the session's
`Procedural::TerrainPreview` (a `Session` member: it owns a job and a generator) samples the seed's
COARSE stage into a 256² overview map (see [Procedural's Generator.md](../Procedural/Generator.md)). The image crosses to the UI's
`LobbyPreviewImage` ONCE per generation (UI cannot import Procedural) and the page uploads it into
its own ImGui-managed texture. **A new preview first UNSEEDS a seeded world** — the diffusion
runtime holds one seed process-wide.

### Seed world

**Click the map, pick a playable-area size, then "Seed world"** — `LobbyAction::SeedWorld`
carries the pick (0..1) and the area's side in metres (clamped 256..65536); `serviceWorldAction` turns
it into tweak OVERRIDES:

* `Terrain/Seed`;
* `Terrain/Origin X (m)` / `Origin Z (m)` (from `TerrainPreview::worldOffsetAt`, so the pick becomes the engine's origin);
* **`Terrain/Range (chunks)` sized to the area** (the previous radius is remembered and restored on unseed);
* `Terrain/Enabled=1` and `Ocean/Enabled=1` — the sandbox's switch.

It then starts the session's `Procedural::TerrainSeeder`, which **pre-generates the area's full-detail diffusion TILES,
nearest-first, loading any already in the disk cache instead of regenerating**; the terrain MESH
streams live over them (the streamer's pumps park on the same per-tile events). **The page's bar is
the tile count and Start stays disabled until the seeder is done**; the map draws the generated
tiles' footprint as a square and estimates the tile count for the chosen size.

"Re-seed" moves the origin or changes the size; "Unseed" (`UnseedWorld`) puts back the seed, origin and ring radius the first seeding
found (never a fixed (0, 0): the sandbox's origin is the "Terrain/Origin" tweaks, and co-op plays on that spot); an
unseeded world is left alone.

The seeder's tile-aligned coverage also becomes the streamer's **generated bounds**
(`setGeneratedBounds`): the ring never requests a chunk outside it and the generator answers every
full-detail sample past it from the coarse stage, so nothing outside the playable area costs a
cold tile.

### Start on a seeded world

**Start** first calls `TerrainGenV3::unloadModels()` for a seeded world (every tile it needs is on
disk; the caches keep serving and nothing infers in game), then runs
`startWorldAndGame(true, coop)` unchanged.

* Co-op in the sandbox world plays ON the seeded terrain (its player starts at (0, 0), the pick) and keeps the WHOLE world: instead of
  unloading the models, Start restores the ring radius and lifts the generated bounds, so the chunks past the area generate live.
* PvP and the generated co-op map keep their flat ground at y = 0 over it.
* Until a preview runs, the seed field shows "Terrain/Seed" (the sandbox's world).
* `exitToMenu` unseeds, resets the preview and switches the terrain off.

---

## Chat (`Game:Chat`, serviced here)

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

## The escape menu

Esc opens it in **every running mode plus the LOBBY page**, never over the main menu's front or
settings pages.

**In game mode the game's own Esc cancel chain keeps first claim**: the overlay opens only once
`GameMatch::escWouldCancel()` is false — no pending two-click flow, no armed item, no open hotbar page,
and the mode is Select.

Actions: Resume / Pause / ExitToMenu / Quit (+ Unpause from the paused box). **The teardown runs in
the pre-kick window**, where main-thread entity destruction and the network shutdown are legal.

While the overlay is over a RUNNING game **the frame camera is left untouched** — neither the game's
follow cam nor the fly camera runs, because the fly-camera branch would overwrite it with the testbed
camera's pose.

### The shared game pause

Opening the escape menu does NOT pause the sim (a co-op peer's game must keep running under your menu).

"Pause game" (offered over a running game only) calls
`GameMatch::requestPause(true)`: the authority flips `Time::setPaused` and broadcasts **GPz**; a
client sends a **GqZ** request instead, which the server applies and re-broadcasts — so **any
player may pause, and any player may resume**.

The session mirrors `game->isPaused()` into
`UI::setGamePaused` every frame: while set, `MainMenu::renderPausedBox` draws a centered PAUSED box
(under the escape menu, no dim) with a Resume button (`EscapeMenuAction::Unpause` →
`requestPause(false)`).

The transport keeps running on the real clock, so the resume event still
arrives while the sim clock stands still; the join replay sends GPz to a late joiner; `~GameMatch`
clears the pause so exit-to-menu never strands the clock.

### "Debug panels" and "Pause profiler"

The overlay also carries the **"Debug panels"** checkbox, and next to it **"Pause profiler"** —
`Profiler::setPaused` without the Profiler panel's own UI in the frame (the panel adopts the state when
it next shows). Both show in the game layout AND the editor layout (sandbox, command-line testbed), not
in the lobby. "Debug panels" has one state per layout: in game it drives the side panel (default off),
in the editor it shows or hides every docked panel, leaving only the viewport (default on). See "Game layout" in the
[UI CONTEXT](../UI/CONTEXT.md).
