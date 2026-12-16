# Core

The library under everything: base typedefs, the `oc::` containers, the real and the simulation clock with the global pause, the
frame-rate limit, the in-game HUD's data model, log, math, allocator and the wrappers of the big third-party headers.

**Code:** `Code/Core/Public/*.ixx` (one module per file), `Code/Core/Private/`.

> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

## The documentation files

| To change or use | Read |
|---|---|
| `oc::` containers, strings, `oc::format`, the EASTL backing, over-aligned allocations, `small_vector` / `fixed_vector`, bit functions | [OcSTL.md](OcSTL.md) |
| Profile scopes, GPU timings, the text report, `Tools/profile.ps1`, a performance measurement, the Profiler panel | [Profiling.md](Profiling.md) |
| The allocation tracker, the Memory panel, the VRAM view | [Memory.md](Memory.md) |
| The clocks, pause, `Time::beginFrame`, `Timer`, `Globals::gameHud`, `Core.VirtualArray`, `BitRangeAllocator` | this file |
| The static path trie: node layout, buckets, case exceptions, keys | [BitPathTrie.md](BitPathTrie.md) |
| The window thread (`Core.Window`) | [Input's CONTEXT.md](../Input/CONTEXT.md) |
| Tweaks | [Settings' CONTEXT.md](../Settings/CONTEXT.md) |

## What Core is

Cross-library utilities and the wrappers for the big third-party headers (glm, SDL, imgui, Windows —
the Vulkan wrapper is RendererVK-private, `Code/RendererVK/Private/Util/VK.ixx`). **Core links no engine library** (only EASTL,
vulkan-1, SDL3, imgui and Windows libs, all PRIVATE).

Core uses DOTTED module names, one module per `.ixx`, and `Core.ixx` re-exports the vocabulary
modules (`Core.Profiler`, `Core.OcSTL`, `Core.SmallVector`, `Core.OcBit`). It defines the
`int8`..`uint64` typedefs, the `INT*_MAX` / `INT*_MIN` / `UINT*_MAX` / `FLT_*` constants, `ARRAY_SIZE`
and `Clock` (steady high-resolution).

**Core cannot do IO**: all file and directory access goes through the File library's `FileSystem`, so the profiler's report writer
takes an injected hook from main (see [OcSTL.md](OcSTL.md), "What stays `std::`").

**Core has no tweak code.** The tweak registry (`Settings.Tweaks`) and every tweak's value live in the **Settings** library - see
[`Docs/Context/Settings/CONTEXT.md`](../Settings/CONTEXT.md). Core's own "Time" values are `TimeSettings` (below).

**`Core.Window`**, the window thread, is fully documented in [`Docs/Context/Input/CONTEXT.md`](../Input/CONTEXT.md), because Input
is its only consumer: SDL init, window creation and the OS message pump all live on a dedicated
thread, which also helps the job system between pumps.

---

## `Core.Time` — the two clocks

`Code/Core/Public/Time.ixx`.

### Global pause

Tweak `Time/Paused` — **Synced** (never Saved), so the server's pause freezes clients. The
Pause/Break key toggles it, game mode included.

| Clock | Reads | Consumers |
|---|---|---|
| **REAL** | `getDeltaSec` / `getElapsedSec` | Frame pacing, `Timer`s, UI, camera, tweak debounce, and the network transport — receive, send keepalives, RTT, snapshot cadence. **Never stops.** |
| **SIM** | `getSimDeltaSec()` (0 while paused), `getSimElapsedSec()` (stands still through an accumulated paused-seconds offset) | physics, `world.update`, `game.update` / `updatePlayer`, `scriptContext` (dt AND elapsed), particles, force, nav |

The SIM clock also feeds the three renderer-side wall-clock users that would otherwise keep
animating: `ubo.timeSeconds` (ocean waves, force pulses), the GPU particle dt in `present()`, and the
ocean wind steer.

**A zero dt alone would not stop per-call script or component actions**, so:

* `Entity::updateSelf` folds `isPaused()` into its frozen gate. Sim ticks skip, while transform,
  render, spatial, audio-follow and the placement components keep running, so the frozen world stays
  inspectable.
* `ScriptEventManager::fireEvent` drops events, like Frozen does.
* **`OcTweakSync` is intercepted BEFORE that gate** (`NetworkManager::fireEventAttributed`), so a
  server's UNpause always reaches paused clients.
* StructureSystem's gen-rate stats guard their `/ dt` against the zero sim delta (0/0 NaN in the HUD).

The flag only flips on the main thread between frames — tweak poll or key handler — and workers read
it mid-pass, which is race-free by that timing.

### Frame pacing (`Time::beginFrame`)

`TimeSettings` (the "Time" tweaks: the type is here, the instance is `Globals::settings.time` - Core sits below the
Settings library - bound once by main with `bindSettings`) plus **`beginFrame(windowFocused, vr, vsync, displayRefreshHz, pumpWindow,
waitFence)`** — ONE call at the loop top does the whole frame boundary: the fence wait, the frame-rate
limit, the window thread's event-pump kick, and the start of the next frame's clock.

The fence goes through a function pointer main passes (a lambda over `Renderer::waitFrameSlot`),
**because Core cannot see the renderer**; both it and `pumpWindow` may be null.

Tweaks: `Max FPS` (0 = uncapped), `Inactive max FPS` (30), `Busy-wait window (ms)` (2.5),
`Stable frame time` (on), `Input pump lead (ms)` (2.0). `Time/VSync` is registered with the render
settings (`Settings.Render`), not `TimeSettings`; `beginFrame` gets it as the `vsync` argument.

**`setFpsCeiling(fps)`** is a cap ON TOP of those (the target is the lower of the two; 0 = none), not a
tweak and never saved: main sets 60 every frame while the main menu is active (its pages and the lobby
— NOT the escape overlay, the game runs under it) and 0 otherwise, so the settings survive untouched.
Never applies in VR.

The full behaviour — the limit, stable-time attribution, the vsync period quantization and the pump
prediction — is documented under **Frame pacing** in
[`Docs/Context/RendererVK/Frame.md`](../RendererVK/Frame.md), where the fence and swapchain live.

### `Timer`

Constructed with a duration and an optional callback returning `REPEAT` or `DONE`; serviced by
`processTimers()` inside `Time::update`, so **a timer fires at the frame boundary**. Asserts on a
duration under 1 ms. `reset(duration)` re-arms. The one-shot `--profile-after` / `--quit-after` /
`--scenario-at` / screenshot triggers are `Timer`s.

---

## `Core.GameHud` — the in-game HUD's data

`Code/Core/Public/GameHud.ixx`. `Globals::gameHud` — **the in-game HUD's data model. PURE STATE.**

Gameplay (script thunks, C++) writes it from **any thread**; the UI's `GameHudOverlay` snapshots and
draws it once per frame over the viewport (see "Game HUD overlay" in [UI's Panels.md](../UI/Panels.md)).

| Element | Notes |
|---|---|
| **Hotbar** | `NumSlots` = 12. Default keys `1`..`9`, `0`, `-`, `=` in one row; `setHotbarLayout(columns, keyLabels)` folds it into a GRID — the RTS QWER/ASDF/ZXCV pattern. `HudSlot{ label, count, used, tooltip }`; count > 0 draws a stack number, a non-empty `tooltip` is a hover card. **A one-row BAR draws only up to its last assigned slot**, and may carry a **TAB STRIP** over it (`setTabs(labels, selected)`, at most `MaxTabs` 8; empty = none; the overlay reports the rects, `tabAtScreenPos` hit-tests them): the game's build pages. |
| **Bars** | `HudBar{ name, value, maxValue, color }` — keyed by name, insertion order is display order. |
| **Counters** | `HudCounter{ name, value, decimals, text, color }`; a non-empty `text` shows instead of the number. |
| **The status panel** | The bars and counters draw in ONE panel at the top left (a dark background). **A name may be `Group\|Label`**: the entries of a group stand together under the group's title (its bars, then its counters), the groups in the order of their first entry; names with no group come first, with no title. A counter whose value does not fit beside its label puts the value on a line of its own. A bar's value shows whole numbers when both are whole or the max is 100 or more. |
| **Hint lines** | The counters of the group **`Hint`** are not in the panel: each is a "Label  value" line in a dark pill at the TOP CENTRE, one under the other (what the keys do now, why a placement fails). |
| **World labels** | `HudWorldLabel` — gameplay **PRE-PROJECTS** the world position into viewport pixels (`Camera::worldToScreen`) and **replaces the whole list every frame**: no keys, no persistence, and off-screen entities are simply not submitted. Title, info lines, up to THREE stacked bars, a `warning` badge, and an `emphasized` flag for the selected entity. |
| **Popup** | `HudPopup` — a world-anchored BUTTON ROW (the barracks unit-type picker), rebuilt every frame like the labels. |
| **Crosshair** | `setCrosshair(bool)` — a small cross at the viewport center (the co-op sandbox world aims there). |

**Hit-testing works in both directions:** the overlay reports each drawn slot's and button's screen
rect back (`setSlotScreenRects` / `setPopupButtonRects`), so gameplay resolves clicks through
`slotAtScreenPos` / `popupButtonAtScreenPos`.

Mutex-guarded because scripts tick on workers: **every write is a short lock, and the UI takes ONE
snapshot copy per frame** — `snapshot(Snapshot&)` into a copy the overlay KEEPS, so the vectors and
strings reuse their capacity. The per-frame rebuilt lists (world labels, the popup) are handed over
by SWAP (`swapWorldLabels` / `swapPopup`): the builder gets last frame's list back and reuses it. Colours are linear 0..1
RGB, matching the DSL surface.

It is a plain `.CRT$XCU` global, **so it outlives `~World`'s script `OnDestroy` calls** — plain XCU
destructs last, see InitSeg.h.

---

## Other Core pieces

| Module | What |
|---|---|
| `Core.Allocator` | Global `new`/`delete` routed through `Globals::allocator`. Exposes the `g_memoryAllocHook` / `g_memoryFreeHook` atomics the MemoryTracker installs — **null until installed, one relaxed load and a branch of overhead**. Contract: the alloc hook fires AFTER a successful allocation, the free hook BEFORE release, so a recycled address can never race its own map entry, and **hook implementations must never allocate through these paths.** Alignment and block headers: [OcSTL.md](OcSTL.md). |
| `Core.Log` | 4096-message ring (`MaxMessages`) behind a mutex with a `g_revision` counter; the UI Log panel snapshots it. Levels Verbose / Info / Warning / Error. **`Log` also prints to stdout**, which is what makes an unattended run's output file useful. |
| `Core.Camera` | `Camera` (position, viewMatrix, near, far) plus `screenToWorld` for viewport picking and `worldToScreen` for the HUD's world labels. `reverseZProjection` rewrites the z row to reversed-Z: glm builds [-1,1] depth, which Vulkan clips to [0,w], and reversed-Z keeps near-constant relative depth precision at every distance (no z-fighting on planet-scale terrain). |
| Math | `Transform`, `Frustum`, `AABB`, `Sphere`, `Rect`. |
| `Core.VirtualArray` | See [below](#corevirtualarray). |
| Containers | `LPMultiMap`, `LockFreeList`, `ExpiryCache`, `BitRangeAllocator` ([below](#bitrangeallocator)), and `CheckedPtr` / `RefCheckable` (debug-checked non-owning pointers). |
| `Core.BitPathTrie` | See [below](#corebitpathtrie). |
| `Core.VrSession` | The `IVrSession` interface — opaque handles, no OpenXR types — implemented by RendererVK's `OpenXRSession` and consumed by Input's `VrInput`, **so Input and RendererVK stay unlinked.** |
| `Core.glm` / `Core.SDL` / `Core.imgui` / `Core.Windows` | Wrappers for the big third-party headers. |
| `Code/Core/Private/InitSeg.h` | The single authority on cross-library teardown order — see Style in CLAUDE.md. |
| `Code/Core/Private/forceinclude.h` | In every TU; pulls in InitSeg.h and compiles `assert` out in non-debug. |

### `Core.VirtualArray`

`VirtualArray<T>`: an array that NEVER moves — `reserve(maxCount, name, category)` reserves the whole size as address space,
`commit(count)` (thread-safe, under its own mutex) commits zero-filled pages as it grows. Access is plain base + index. Trivial `T`
only (never constructed).

It bypasses the engine allocator, so it calls the tracker hooks itself: each commit step is one tracked allocation (keyed by the
step's start address, sized by its byte delta) under a `ProfileScope` named by `reserve`'s `name` (a string literal) — a box of that
name in the Memory panel, nested under whatever scope the growth ran in; the destructor frees every step. At most 64 tracked steps.

The OS calls are in `Code/Core/Private/VirtualArray.cpp` (`Core.Windows` exports `MEM_*` / `PAGE_READWRITE` as typed constants). User:
Spatial's `RecordPool` (lock-free registration).

### `BitRangeAllocator`

`BitRangeAllocator<true>`: `acquire*` / `release*` lock-free (atomic_ref on the bit words and the search hint); **`resize()` and
`isBitSet()` are not** - `resize` replaces the bit array, so the owner excludes every other call around it (MeshDataManager's grow
lock, its only user).

**Its start word:** a range under one word (64 buckets) goes into a word that is already PARTLY used and holds a free run of that
length, else into the first empty word, else the emptiest word; a range of a word or more starts one word BEFORE the first empty word
(so a free tail there joins the run; the search also runs past one lap by the words a range spans, so a run that holds the start word
is seen whole). So empty words stay whole for the ranges that span words (placing small ranges into empty words first left no free run
longer than one word, and the vertex pool grew at 244 of 384 MB used).

### `Core.BitPathTrie`

`oc::BitmapPathTrie` (builder) + `oc::BitmapPathTrieView` (lookup / iteration): a static, case-insensitive path trie with 16-byte
nodes, laid out to bake to disk and memory-map. Not re-exported from `Core.ixx`. The format is in [BitPathTrie.md](BitPathTrie.md).

**`OC_PATH_TRIE_IMPLICIT_KEYS`** (defined in the file, on by default): a key is the path's position in symbol order, not a stored id —
`orderedKeys()` maps keys back to the ids passed to `insert()`. See [BitPathTrie.md](BitPathTrie.md#keys).

**Test:** `Core.BitPathTrieTest` (`App.exe --test-path-trie`) — every path found in every case spelling, canonical case, near misses,
`forEach` / `forEachChild` against brute force; run it after any layout change, in both define modes.
