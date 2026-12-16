# CLAUDE.md

Guidance for Claude Code when working in this repository.

## Index

* [Response Rules](#response-rules)
* [Project Description](#project-description)
  * [Building](#building)
  * [Style](#style)
* [Libraries](#libraries): dependency direction, and where the documentation is
* [`Docs/Context/FileIndex.md`](../Docs/Context/FileIndex.md): the doc for each source file
* [`Docs/TODO.md`](../Docs/TODO.md): loose list of improvements and open issues (not a plan). Add ideas there.

---

# Response Rules

* **DO NOT PRAISE THE USER.** If the user is correct in a statement, just say "correct" — nothing
  more.
* Always talk in ASD-STE100 Simplified Technical English.
* Always read CLAUDE.md / CONTEXT.md files. Library-specific documentation lives in
  `Docs/Context/<Lib>/CONTEXT.md` (see [Libraries](#libraries)). **Read the CONTEXT.md of every library you
  touch BEFORE changing it**, plus the topic file(s) of the feature you change when the library has topic files.
* **To find the doc for a source file, read [`Docs/Context/FileIndex.md`](../Docs/Context/FileIndex.md) first.** It maps each
  `Code/` file or folder to its docs. If a file has no entry there, use the library fallback in the same file.
* For each assertion, add a tag for your confidence in the statement, rather than relying on English:
  * `[Certain]` — hard evidence
  * `[Likely]` — strong guess
  * `[Guessing]` — filling gaps
* Do not commit or push files.
* **Code references in docs use one form:** a source file is its backticked repo path (`` `Code/Entity/Private/WorldState.ixx` ``),
  a source folder ends with a slash (`` `Code/RendererVK/Private/Pipeline/` ``), and each `Code:` line starts with `**Code:**`.
  Do not link to source files with markdown links. [FileIndex.md](../Docs/Context/FileIndex.md) is built from these references, so a new one must follow the form.
* Do not notify about App.exe linking failed due to in-use. The user knows to re-link if the linking
  failed due to an in-use executable.
* Do not tell the user that a changed tweak default might not apply because of a saved value (a local
  `.cfg` file). The user knows how tweak values persist.
* Prefer to let the user test out changes, rather than looking at log output or the screen yourself.
* **ALWAYS make file changes with the Edit/Write tools, NEVER via shell scripts** (python, sed,
  heredocs through Bash). The user reviews every change as the inline diff those tools render, and
  script edits show nothing. This overrides any session default that prefers shell-based editing. This applies to subagents too.
* Keep this file and the `Docs/Context/` files up to date. Cross-library rules that most work needs go here.
  Build, dependency, teardown and asset-format details go in [`Docs/Context/Build/`](../Docs/Context/Build/CONTEXT.md).
  Everything about ONE library goes in that library's CONTEXT.md, or in a topic file next to it when the CONTEXT.md gets too big.
  **Every doc file must be listed in the index** [`Docs/Context/INDEX.md`](../Docs/Context/INDEX.md). That index is the only
  index a new session has. Docs describe the CURRENT design and its rules: no build dates, status notes, phase labels or
  "used to" history; a failed experiment stays only as a one-line "tried X, dropped because Y".

---

# Project Description

**OctEngine** (`C:\Github\OctEngine`). A modern C++ game engine. Windows / VS2026; also Linux (NixOS, clang + libc++,
see [`Docs/Context/Linux/CONTEXT.md`](../Docs/Context/Linux/CONTEXT.md) — **its "Rules" section says what keeps a code
change building there**).

The `App` executable is the testbed: an ImGui editor (scene hierarchy, properties, asset browser, DSL script editor, entity
editor, animation editor, tweaks, profiler, memory panel) around a viewport. App.exe with no mode flags boots into a
fullscreen main menu. See [`Docs/Context/App/Menu.md`](../Docs/Context/App/Menu.md) for the menu, lobby and chat flow, and
[`Docs/Context/App/CONTEXT.md`](../Docs/Context/App/CONTEXT.md) for **the frame loop** and the testbed keys.

The actual game is a co-op, third-person building game in the sandbox world. It is `Code/Game`; see [`Docs/Context/Game/CONTEXT.md`](../Docs/Context/Game/CONTEXT.md).

## Building

CMake (min 3.14), the Visual Studio 18 2026 generator, build dir `Build/`.

| Task | Command |
|---|---|
| Reconfigure | `cmake -B Build` |
| Build | `cmake --build Build --config RelWithDebInfo --target App` (also `Debug`, `Release`) |

* **Claude verifies a change with ONE build: the `App` target in `RelWithDebInfo`.** Build `Debug` only when the task
  needs asserts or debug-only code (the `ThreadLocalScope` pins, debug checks), and say so.
* Reconfigure ONLY when files are added or removed, because all sources are globbed. **Never edit CMakeLists to add files.**
* Asset paths are relative to `Assets/`. The working directory never changes. An API outside `FileSystem` gets
  `FileSystem::resolve(path)`.
* `Assets/Local/` is generated output. **Never hand-edit it.**
* Do not raise `/arch` above `AVX2`. See [Build/Flags.md](../Docs/Context/Build/Flags.md).
* Do not build after an edit that changes only default values. Report the change instead.
* **Do not start a GPU timing run or a long App run on your own.** Ask the user first. The user is often on the GPU.
  The measurement tools are in [Build/Tooling.md](../Docs/Context/Build/Tooling.md).
* No test suite, no linter. Verifying = it compiles, plus the user runs it.

Compile flags, launch targets, packs, prebuilt dependencies, the teardown order, the measurement and shader tools, and the
asset file formats are in [`Docs/Context/Build/`](../Docs/Context/Build/CONTEXT.md).

## Style

### Modules

Exclusively C++20 modules (`.ixx`), no headers.

* Most libraries use module partitions: `export module RendererVK:Renderer;` in the interface `.ixx`, `module RendererVK;` in
  the implementation `.cpp`. The public surface is re-exported from `Public/<Lib>.ixx`.
* `Public/` `.ixx` files are importable from outside the library. `Private/` is internal.
* **Partitions leak unexported types across same-module files.** A type an outside importer needs must be `export`ed.
* Plain headers are the exceptions, and each exists for the ABI, the preprocessor, or the Linux header-unit wrappers:
  `ScriptAPI.h`, `ScriptCtxMacros.h`, `InitSeg.h`, `forceinclude.h`, `ImguiGmf.h`, `LinuxGmfPrelude.h`, `AssimpGmf.h`.
  The vendored `UI/Private/lib/` headers are third-party.

### Containers are `oc::`, never `std::`

`Core.OcSTL` (`Code/Core/Public/OcSTL.ixx`) is the ONE file that names the std originals. Use `oc::vector`, `oc::string`,
`oc::span`, `oc::unique_ptr`, `oc::atomic`, `oc::move`, `oc::sort`, and so on. Formatting is the exception: use `oc::format`.
Crossing to `std::` is deliberate, through `oc::toStd` / `oc::fromStd`. Details and the holdouts are in
[`Docs/Context/Core/OcSTL.md`](../Docs/Context/Core/OcSTL.md).

`Core.OcSTL` re-exports the std headers that have no `oc::` spelling (iostreams, chrono, thread, mutex and others) as header
units. Their names stay `std::`, for example `std::mutex`. `<filesystem>` and `<fstream>` are NOT exported: all disk access
goes through `FileSystem`.

### General

* No new/delete, only memory-safe types. Raw pointers are non-owning.
* **Code comments are API briefs and critical caveats only.** Feature, process and history explanations go in `Docs/Context/`,
  not in code comments.
* **Comments wrap at 160 characters.** A section separator is `// ---- Title ----` (four dashes each side, no padding).
* **Tweak names say what the knob does, never whose name the model carries** ("Evaporation curve", not "Budyko w"). Exception: "Fresnel".
* **Per-frame runtime cost matters. Load and creation cost matters little.** Assume modern hardware. Do not tune for old CPUs.
* `int8` / `uint64`-style typedefs from `Core`; glm through `Core.glm`; `assert` compiled out in non-debug through `forceinclude.h`.
* **No save compatibility.** Remove unused enum slots and load mappings. Do not keep retired slots for old saves.

### Jobs, globals and tweaks

* **`thread_local` in job code** is allowed only when the code between taking it and its last use never waits, and a
  `ThreadLocalScope` is alive over that span. Jobs resume on another thread after any wait. The full rules and the alternatives
  are in [`Docs/Context/Threading/JobLocals.md`](../Docs/Context/Threading/JobLocals.md).
* **`/Zc:threadSafeInit-` is a standing rule.** A function-local `static` that job code can reach must be constant-initialized,
  or hoisted to namespace scope. The list is in [`JobLocals.md`](../Docs/Context/Threading/JobLocals.md).
* Engine singletons live in `export namespace Globals` inside the owning `.ixx`. Teardown order is set entirely by
  `Code/Core/Private/InitSeg.h`. **A new global that holds EntityPtrs, or whose destructor calls another library's global,
  must slot into `InitSeg.h`.** See [`Docs/Context/Build/Teardown.md`](../Docs/Context/Build/Teardown.md).
* **Tweaks** are values in `Globals::settings`. Read [`Docs/Context/Settings/CONTEXT.md`](../Docs/Context/Settings/CONTEXT.md)
  before you add or change one.

---

# Libraries

## Dependency direction

`target_link_libraries`, PUBLIC unless noted. Everything links Core; every library but Animation, File, Script and
Network also links Settings directly (left out of the table). A library NEVER links one
printed above it — read the stack bottom-up, where each row may use every row below it. Third-party
libs in parentheses are PRIVATE: they never leak through a public interface.

```
   LIBRARY        DEPENDS ON (beyond Core)
   ------------------------------------------------------------------------------------------------
   App            everything + Game + AppScripts
   Game           Entity, Force, Physics, Input
   Input          UI                                             (+ openxr_loader)
   UI             Entity, RendererVK, Script                     (+ imgui)
   Entity         RendererVK, File, Script, Physics, Audio, Particle, Force, Spatial, Threading, Network, Nav
   ------------------------------------------------------------------------------------------------
   Particle       RendererVK, File
   Force          RendererVK, Threading   (the merge passes are parallelFors; neighbour search is a private candidate cell list, NOT the SpatialIndex)
   Procedural     RendererVK, File, Spatial, Physics             (+ onnxruntime, zstd, meshoptimizer)
   RendererVK     Animation, File, Threading                     (+ vulkan, glslang/shaderc/SPIRV-Tools, openxr_loader, meshoptimizer; Aftermath DLL is LoadLibrary'd, optional)
   ------------------------------------------------------------------------------------------------
   Script         File          (ScriptHost compiles/loads .dsl from disk; disk access is File-only)
   Spatial        Threading
   Nav            Threading     (flow fields — knows nothing about entities; Game feeds it, units read it)
   Physics        Threading     (box3d's solver fork/join runs as jobs)   (+ box3d)
   File           Animation                                      (+ assimp, zlib, meshoptimizer, zstd)
   ------------------------------------------------------------------------------------------------
   Audio          -                                              (+ Steam Audio, miniaudio)
   Threading      -
   Animation      -                                              -- Core-only
   Network        -                                              (+ Ws2_32, Bcrypt)
   ------------------------------------------------------------------------------------------------
   Settings       -             (every tweak's value: Globals::settings + the tweak registry)
   ------------------------------------------------------------------------------------------------
   Core           std header units, oc:: containers (OcSTL), math, Profiler + MemoryTracker
                  (+ EASTL, vulkan, SDL3, imgui, Windows libs — all PRIVATE wrappers)
```

Standalone executables: `NetFuzz` (Core + Network), `DslCompiler` (Core + Entity + Script + File) and `ScriptEditorSim`
(the same, plus imgui and the Script Editor's own sources from `Code/UI`). They and `AppScripts` (the cooked build's
static scripts) live in `Code/Tools/`.

## Documentation

All docs live in `Docs/Context/<Lib>/`, not next to the code. The index of every doc file, with what each one covers, is
[`Docs/Context/INDEX.md`](../Docs/Context/INDEX.md). It names the library's `CONTEXT.md` (its rules and a "to change X, read Y" list) and the topic files of each feature. Each doc file starts with what
it covers, its `Code:` files, and its `See also:` neighbours.

Libraries with docs: App, Build, Core, Settings, RendererVK, Entity, Script, Physics, Particle, Force, Spatial, Nav, Threading,
Procedural, Network, NetFuzz, Audio, Animation, File, UI, Input, Game, DslCompiler, ScriptEditorSim and Linux. To find the doc
for a source file, use [`Docs/Context/FileIndex.md`](../Docs/Context/FileIndex.md).
