# App command line

Every flag of `App.exe` (game modes, network, scenario, profiling, screenshot, camera, packs), what makes a run unattended, and the
one-shot tools (`App.Tools`) that run one job instead of the engine.

**Code:** `Code/App/Session.ixx` (`LaunchOptions`, `parseCommandLine`), `Code/App/Tools.ixx`
(`runCommandLineTool`, `mountCommandLinePacks`), `Code/App/LaunchTimers.ixx` (`LaunchTimers`: every timed flag, and
`writeVramDump`), `Code/App/UnattendedRun.ixx`, `Code/App/main.cpp`, `Tools/profile.ps1`, `Tools/screenshot.ps1`.

**See also:** [Core's Profiling.md](../Core/Profiling.md) (the report, `Tools/profile.ps1`, the game scenario),
[File's Packs.md](../File/Packs.md) (`.dat` packs), [Settings](../Settings/CONTEXT.md) (`--tweak` / `--tweaks`, `@lock/`),
[Menu.md](Menu.md) (what starts without a mode flag).

## The flags

Parsed by `parseCommandLine` (Session.ixx); an unknown argument logs a warning.

### Mode and network

| Flag | Effect |
|---|---|
| `--game` | The whitebox game instead of the testbed scene. **Ignored with a headless server** — GPU field readbacks drive the authority sim. |
| `--coop` | Co-op in the sandbox world. **Needs `--game`**; clients pass it too, since the layout is local. `--tweak "Game/Coop/Spawn enemies=0"` for a game without waves. |
| `--sandbox` | Skips the main menu and boots straight into the sandbox (`startWorldAndGame(false, ...)`). Ignored with `--game`. |
| `--server` / `--connect <ip>` / `--port N` (default 27888) / `--tickrate N` (10..240, default 60; the headless tick) / `--headless` (only with `--server`) / `--no-encrypt` | |

**The MAIN MENU boots when none of these apply** (`LaunchOptions::mainMenu`): not a client or server,
not `--game`, not `--sandbox`, not an unattended run, and no `--scenario`.

### Measuring and unattended runs

| Flag | Effect |
|---|---|
| `--scenario <save\|default>` / `--scenario-at <sec>` (default 1) | Runs `GameMatch::runScenario` once; needs `--game`. |
| `--profile-after <sec>` / `--profile-seconds S` (the report's window before it, default 5) / `--profile-out path` (default `Local/profile.txt`) / `--profile-workers` | |
| `--quit-after <sec>` | |
| `--vram-dump <path>` | With `--quit-after`: at the quit, every live GPU allocation is written to `<path>`. See [below](#--vram-dump). |
| `--screenshot-after <sec>` / `--screenshot-out path` | The frame presented after `<sec>` is written as a PNG (default `Local/screenshot.png`, relative to `Assets/`) by `Renderer::requestScreenshot`: read back from the swapchain image itself, so the window may be covered, unfocused or on another monitor. `Tools/screenshot.ps1` runs it (sandbox, fullscreen, ~10 s is enough) and copies the PNG out. |
| `--no-vsync` | Just `setOverride("Time/VSync=0")`. |
| `--tweak "Cat/Name=v"` / `--tweaks <file>` | |
| `--camera x y z dx dy dz` | The free-fly camera's start position and look direction (the window title's `pos` / `dir`), instead of `Session::START_POS` / `START_DIR`. With `Tools/screenshot.ps1` it is Claude's visual repro loop for a view the user reports. |
| `--fly <startSec> <sec> x y z dx dy dz` | From `<startSec>` on, the free-fly camera moves in a line from its start pose (`--camera`) to this pose over `<sec>` (`Session::applyCameraFly`): a bug that shows only while the camera moves. A timer in `LaunchTimers` starts it, on the clock of the `--screenshot-at` timers. |
| `--screenshot-at <sec> <path>` | Repeatable: one PNG per entry (the path relative to `Assets/`), so one run shows a flight. **The timers count from the loop's start, and the sandbox load blocks the loop for about 20 s**: a timer due before that fires late, with the others due then. Put the flight and its shots after about 30 s. |
| `--fullscreen` | A borderless window at the desktop size (`Window::initialize`'s `fullscreen`) and the editor's docked panels hidden (`UI::setEditorPanels(false)` - the escape menu's "Debug panels"): GPU profiling at the display's full resolution (`Tools/profile.ps1 -Fullscreen`). Read in `main` itself, before the window exists. |

### Packs and one-shot tools

| Flag | Effect |
|---|---|
| `--pack <path>[@priority]` / `--packs` / `--pack-only` / `--disk-priority N` | Mounts a `.dat` pack (repeatable; without `@`, the priority it was built with; every pack and output path of the `--pack*` flags is relative to the shell's folder, other command-line paths to `Assets/`), mounts every `.dat` next to App.exe (what a run whose working directory has no `Assets/` does by itself, see [File's Packs.md](../File/Packs.md)), turns the loose files off, or moves the disk in the order. Applied by `mountCommandLinePacks` (App.Tools) right after `FileSystem::initialize`, before the saved tweaks load. |
| `--test-path-trie` | A one-shot tool (below): `Core.BitPathTrieTest` on its generated set plus every file under `Assets/`. |
| `--pack-build [out.dat]` (+ `--pack-config <file>`, `--pack-name <name>`, `--pack-source <dir>`, `--pack-full`, `--pack-zstd [level]`, `--pack-rehash`, `--pack-exclude <prefix>`) | One-shot: builds or updates packs (`PackBuilder::build`). Without a path: every `Pack` of `Assets/dat.cfg` (or only `--pack-name`); with a path: one pack of `--pack-source` (default `Assets/`). The switches apply on top of either. It unmounts every pack first. |
| `--pack-verify <pack>` / `--pack-list <pack>` | One-shot: re-hashes every file / prints every file with its size, stored size and compression. |
| `--pack-unpack <pack> --pack-out <folder>` (+ `--pack-overwrite`) | One-shot: writes the pack's files as loose files (`PackBuilder::unpack`). Without `--pack-overwrite`, a file that already exists stays. |
| `--pack-check <pack>` (+ `--pack-mount <folder>`) | One-shot: mounts the pack alone (disk off) and reads every file back through `FileSystem` (whole, `FileReader` ranges, the queries, the recursive listing). The routing test. |

## `--vram-dump`

With `--quit-after`: at the quit, every live GPU allocation (`Renderer::forEachGpuAllocation`, the Memory panel's VRAM registry) is
written to `<path>` (relative to `Assets/`, e.g. `Local/vram.txt`) - the total, a sum per top-level name, then each allocation largest
first with its format / extent or buffer size; `(host)` = not device-local. The mesh pools come split by asset
("MeshVertex/Trees/Elm/Leaves", "MeshVertex/<free>": the mesh pools' memory tags, see [RendererVK's GpuUploads.md](../RendererVK/GpuUploads.md)).

The unattended VRAM measure: `App.exe --sandbox --quit-after 45 --vram-dump Local/vram.txt`.

## Unattended runs (`App.UnattendedRun`)

**UNATTENDED RUN** = `--profile-after`, `--quit-after`, `--screenshot-after` or `--screenshot-at`. It installs
`App.UnattendedRun`'s failure handling: no modal dialogs (assert / abort / OS fault box — the run FAILS
instead of hanging on a button), assert text to stderr, and an unhandled-exception filter that prints the
faulting thread's PDB-symbolized stack (file:line) to stderr. Interactive runs keep the dialogs and the
debugger break. An unattended run also counts as focused for frame pacing.

## One-shot tools (`App.Tools`)

A flag that runs one job instead of the engine and exits 0 (success) or 1. main calls
`runCommandLineTool(argc, argv)` after `FileSystem::initialize` and the tweak registration, before
`parseCommandLine` and before any engine system initializes. **A new tool is one function plus a row in
`c_tools`** — never a branch in main. The exit is `_Exit` after a flush: the global destructors assume a
live renderer (`~StagingManager` destroys its fences on the device).
