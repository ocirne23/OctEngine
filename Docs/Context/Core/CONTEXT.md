# Core

> Library documentation for `Code/Core`.
> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

Cross-library utilities and the wrappers for the big third-party headers (glm, SDL, imgui, Windows —
the Vulkan wrapper is RendererVK-private, `Util/VK.ixx`). **Core links no engine library** (only EASTL,
vulkan-1, SDL3, imgui and Windows libs, all PRIVATE).

Core uses DOTTED module names, one module per `.ixx`, and `Core.ixx` re-exports the vocabulary
modules (`Core.Profiler`, `Core.OcSTL`, `Core.SmallVector`, `Core.OcBit`). It defines the
`int8`..`uint64` typedefs, the `INT*_MAX` / `INT*_MIN` / `UINT*_MAX` / `FLT_*` constants, `ARRAY_SIZE`
and `Clock` (steady high-resolution).

---

# `Core.OcSTL` — the backing seam

[OcSTL.ixx](../../../Code/Core/Public/OcSTL.ixx). **The ONE file that names the backing library.** Every container,
string, view, smart pointer, atomic and the utilities around them are spelled `oc::<name>` everywhere
else, so swapping the backing is an edit HERE, not at ~6500 call sites.

**ALIASES ONLY — one line per type, nothing with a body** (the few spelled-out exceptions are below).
The engine's own containers live in `Core.SmallVector`, which imports this one; never the reverse.
OcSTL's only imports are header units, so it sits BELOW everything including `Core.Profiler` (which
imports it instead of Core, since Core re-exports Profiler).

## The backing is EASTL

`#define EASTL` at the top of the file — deliberately a define in this file rather than a compiler
flag, since this is the only TU that has to see it. **Comment that one line out to go back to the std
containers.**

It is translated at once to an internal `OC_EASTL` and `#undef`'d, because **`EASTL` is also the
include-DIRECTORY name, and an `import <EASTL/x.h>;` macro-expands its header name** — a `#include`
does not, since there the lexer forms one header-name token. Leaving the macro defined would rewrite
every import into `</x.h>`.

**EASTL arrives as HEADER UNITS, never textual GMF includes.** A GMF include leaves EASTL's free
operators — `string ==`, `string +`, container comparisons — unreachable to every importer of Core,
since only the class templates are decl-reachable from the aliases.

The vocabulary is written against `namespace ocstl` (`= eastl` or `= std`), so a name both backings
have needs no `#ifdef`.

> **`oc::` is a convention the compiler cannot enforce.** A header unit re-exports its whole include
> closure, so the exported `<iostream>` still hands out `std::vector` regardless of the private
> imports. Code review is what keeps `std::` containers out — but in practice a `std::vector` meeting
> an `oc::` type at any boundary IS a hard compile error.

## What genuinely differs between the backings

| Name | Difference |
|---|---|
| `oc::allocator<T>` | Under EASTL it is **our own class**: EASTL never rebinds an allocator and hands out raw bytes, so this one allocates EVERY block of a container with `alignof(T)` and frees through the matching `operator delete` form (see the application hooks below). `oc::allocateArray` / `deallocateArray` absorb the byte-vs-element difference between the backings; that is what `Core.SmallVector` allocates through. |
| `oc::make_unique<T[]>` | **Spelled out, not aliased.** EASTL's is `new T[n]` (**DEFAULT**-init) where std's is `new T[n]()` (**VALUE**-init). Engine code assumes zeroed arrays (`BitRangeAllocator`'s grown tail, script data, profiler records, char buffers), so ours value-initializes. |
| `oc::make_shared` | **Ours:** `allocate_shared` with `oc::allocator<T>`. EASTL's goes through `eastl::allocator`, which does not align an over-aligned `T`. |
| `oc::as_bytes` | Ours in BOTH backings — `std::as_bytes` does not accept an `eastl::span`. |
| atomics | **std in BOTH backings, deliberately.** An atomic is not a container: it allocates nothing and is a thin wrapper over intrinsics. EASTL's is a strict subset — no `atomic_ref`, no C++20 wait/notify (which the JobSystem eventcount and JobMutex are built on), and its memory orders are distinct **TAG TYPES** rather than one enum, which would not mix with the `std::atomic`s the engine still has to touch. |
| `initializer_list`, `char_traits` | std in both. |
| `allocator_traits`, `basic_string`, `basic_string_view` | **Not aliased at all** — EASTL cannot express them at the same arity (its strings take no traits parameter). **A vocabulary entry that silently means something different per backing is worse than no entry** — name the concrete string types instead. |

Alias templates CANNOT be specialized: a `std::hash` specialization is still written
`namespace std { template<> struct hash<X> ... }`, and is read back through `oc::hash`.

## Filling EASTL's C++20 gaps

`oc::contains` (no member `.contains()`), `oc::startsWith` / `oc::endsWith`, `oc::getline`,
`oc::format` (**returns an `oc::string`; ALL formatting goes through it, never `std::format`**), plus
in-module shims — `operator<<` for eastl strings in `namespace eastl` so ADL finds them, and
`std::formatter` specializations next to the primary template so an `oc::string` is a valid
`std::format` argument.

## What stays `std::`

**Exported by OcSTL** (platform/runtime surface, not container surface; no replacement library ships
them, and routing them through here means Core.ixx has no std import of its own):

`<iostream>` `<sstream>` `<format>` `<mutex>` `<shared_mutex>` `<condition_variable>` `<thread>`
`<future>` `<coroutine>` `<chrono>` `<execution>` `<charconv>` `<type_traits>` `<new>` `<cmath>`
`<random>`

**Add a missing std header there.** Two deliberate absences:

* **`<bit>`** — see `Core.OcBit`.
* **`<filesystem>` and `<fstream>`** — ALL file and directory access goes through the File library's
  `FileSystem`, so a library that needs the disk links File. **Core itself therefore cannot do IO:**
  the profiler's report writer takes an injected hook from main (as does `Settings.Tweaks`).

## Crossing to `std::`

`oc::toStd` / `oc::fromStd` for strings and vectors — the sanctioned conversion, and a no-op copy
under the std backing so call sites stay backing-agnostic. Every place that needs it is marked at the
call site:

* Vulkan-Hpp `enumerate*` (returns `std::vector`), `vk::ClearColorValue` (`std::array`) and
  `vk::ResultValue`'s tuple conversion (`std::tie`)
* glslang `Includer::IncludeResult` / `GlslangToSpv` / `OutputSpvBin` (a `std::string` name +
  `std::vector<unsigned>` by reference)
* ONNX Runtime `Session::Run` (`std::vector<Ort::Value>` — **move-only, so it cannot even be
  converted** and stays std entirely)
* `<filesystem>` inside File, the iostream/sstream parsers, and the Nsight Aftermath `to_string`
  overloads

## EASTL's application hooks

Core links `EASTL$<$<CONFIG:Debug>:d>.lib` and supplies the three hooks EASTL declares but expects the
APPLICATION to define:

* Its two named and aligned `operator new[]` forms live in `Core.Allocator`, next to the engine's
  other global `operator new` definitions — **so EASTL allocations land in `Globals::allocator` and
  the MemoryTracker.**
* `EA::StdC::Vsnprintf` — the one that is not an allocation — sits in `Core/Private/Core.cpp`.

**Blocks have NO header: every free names the alignment it was allocated with.** `Globals::allocator`
is `malloc` / `free` for plain blocks and `_aligned_malloc` / `_aligned_free` for over-aligned ones
(align > 16), plus the memory hooks. The two kinds cannot be told apart from the pointer, so an
over-aligned block must free through `deallocateAligned(ptr, align)`:

* C++ `new` / `delete` of an over-aligned type use the `align_val_t` forms, which carry it.
* **Every `oc::` container uses `oc::allocator<T>`** (Core.OcSTL), NOT `eastl::allocator`, so
  `oc::vector<alignas(64) T>` works (Spatial's `CellBlock`).
* `eastl::allocator` itself (a bare `eastl::` container, `eastl::function`'s heap storage) frees every
  block with plain `delete[]`, so its aligned hook **aborts on align > 16** instead of corrupting the
  heap; align ≤ 16 is a plain block. It asserts on a non-zero `alignOffset`.

`CHECK_BOUNDS` / `TRACK_ALLOCATION_SIZE` (both off, `#if 0` at the top of `Allocator.ixx`) bring back
a 16-byte `AllocationHeader` (size, `alignPad`, check value) in front of every block (`CHECK_BOUNDS`
adds a tail check value too); only then does `getUsedSize()` count anything.

## Debugger visualizers

[OcSTL.natvis](../../../Code/Core/OcSTL.natvis), globbed into the Core project (`*.natvis` next to CMakeLists, same as
Entity). An `oc::` name is an alias, so the debugger sees the backing type: **every entry is keyed on
`eastl::`** (`oc::unordered_map` = `eastl::hash_map`, and so on), plus `oc::small_vector`. The
expressions name EASTL's private members (`mpBegin`, `mPair.mFirst`, `mpBucketArray`, the string
SSO byte) — **re-check them when EASTL is updated.** `oc::atomic` is `std::atomic`, which VS's own
stl.natvis covers. Under the std backing the file is inert.

---

# `Core.OcBit`

[OcBit.ixx](../../../Code/Core/Public/OcBit.ixx). **THE bit vocabulary, and the reason OcSTL does not export `<bit>`.**

Every std spelling in `<bit>` is written for any x86 baseline, so it carries a runtime CPU-support
dispatch or a portable BSF/BSR fixup around what is ONE instruction under the engine's `/arch:AVX2`,
where POPCNT, LZCNT and all of BMI1/BMI2 are baseline.

The module imports nothing (GMF `<intrin.h>` / `<immintrin.h>`) and sits below Core next to
`Core.OcSTL` and `Core.Profiler`; `Core.ixx` re-exports it.

**Everything is width-EXACT** through `if constexpr (sizeof(T))` on the `oc::UnsignedInt` concept: a
`uint8` answers in 8-bit terms, and **a SIGNED argument is a compile error** — bit math on a sign bit
wants an explicit cast.

| Group | Names |
|---|---|
| Counting | `popcnt`, `tzcnt`, `lzcnt`, `trailingOnes`, `leadingOnes` |
| Widths | `bitWidth`, `bitCeil`, `bitFloor`, `hasSingleBit` |
| Rotates / swap | `rotl`, `rotr`, `byteSwap` — per-width overloads, since the MSVC intrinsics are width-exact |
| BMI1 | `blsr`, `blsi`, `blsmsk`, `bextr`, `andn` |
| BMI2 | `bzhi`, `pdep`, `pext` — the Morton primitives |
| Cast | `bitCast<To>(from)` |

* **`tzcnt` / `lzcnt` are DEFINED on zero as the operand width**, matching `std::countr_zero` /
  `countl_zero`. That is a property of the TZCNT/LZCNT encodings, **so do not lower `/arch` without
  revisiting this.**
* `bitCast` is the one piece of `<bit>` that was never a dispatch problem — a compiler builtin, and
  the only entry usable in constant expressions. Use it instead of `std::bit_cast`.

---

# `Core.SmallVector`

The engine's own contiguous containers, re-exported by `Core.ixx` alongside OcSTL.

* **`oc::small_vector<T, N>`** keeps the first N elements INSIDE the object and spills to the heap
  past N — the per-frame scratch list that rarely exceeds N does zero allocations.
* **`oc::fixed_vector<T, N>`** is `small_vector<T, N, false>`, which refuses to spill: it asserts and
  drops, **so a release build never writes out of bounds.**

---

# `Core.Time` — the two clocks

[Time.ixx](../../../Code/Core/Public/Time.ixx).

## Global pause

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

## Frame pacing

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
[`Docs/Context/RendererVK/CONTEXT.md`](../RendererVK/CONTEXT.md), where the fence and swapchain live.

## `Timer`

Constructed with a duration and an optional callback returning `REPEAT` or `DONE`; serviced by
`processTimers()` inside `Time::update`, so **a timer fires at the frame boundary**. Asserts on a
duration under 1 ms. `reset(duration)` re-arms. The one-shot `--profile-after` / `--quit-after` /
`--scenario-at` / screenshot triggers are `Timer`s.

---

# Tweaks

The tweak registry (`Settings.Tweaks`) and every tweak's value live in the **Settings** library - see
[`Docs/Context/Settings/CONTEXT.md`](../Settings/CONTEXT.md). Core has no tweak code; its own "Time" values are
`TimeSettings` (above).

---

# `Core.Window`

The window thread. Fully documented in [`Docs/Context/Input/CONTEXT.md`](../Input/CONTEXT.md), because Input
is its only consumer: SDL init, window creation and the OS message pump all live on a dedicated
thread, which also helps the job system between pumps.

---

# `Core.GameHud`

[GameHud.ixx](../../../Code/Core/Public/GameHud.ixx). `Globals::gameHud` — **the in-game HUD's data model. PURE STATE.**

Gameplay (script thunks, C++) writes it from **any thread**; the UI's `GameHudOverlay` snapshots and
draws it once per frame over the viewport.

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
by SWAP (`swapWorldLabels` / `swapPopup`): the builder gets last frame's list back and reuses it. Colours are linear 0..1 RGB, matching the DSL surface.

It is a plain `.CRT$XCU` global, **so it outlives `~World`'s script `OnDestroy` calls** — plain XCU
destructs last, see InitSeg.h.

---

# Other Core pieces

| Module | What |
|---|---|
| `Core.Allocator` | Global `new`/`delete` routed through `Globals::allocator`. Exposes the `g_memoryAllocHook` / `g_memoryFreeHook` atomics the MemoryTracker installs — **null until installed, one relaxed load and a branch of overhead**. Contract: the alloc hook fires AFTER a successful allocation, the free hook BEFORE release, so a recycled address can never race its own map entry, and **hook implementations must never allocate through these paths.** |
| `Core.Log` | 4096-message ring (`MaxMessages`) behind a mutex with a `g_revision` counter; the UI Log panel snapshots it. Levels Verbose / Info / Warning / Error. **`Log` also prints to stdout**, which is what makes an unattended run's output file useful. |
| `Core.Camera` | `Camera` (position, viewMatrix, near, far) plus `screenToWorld` for viewport picking and `worldToScreen` for the HUD's world labels; `reverseZProjection` rewrites a projection to reversed-Z. |
| Math | `Transform`, `Frustum`, `AABB`, `Sphere`, `Rect`. |
| `Core.VirtualArray` | `VirtualArray<T>`: an array that NEVER moves — `reserve(maxCount, name, category)` reserves the whole size as address space, `commit(count)` (thread-safe, under its own mutex) commits zero-filled pages as it grows. Access is plain base + index. Trivial `T` only (never constructed). It bypasses the engine allocator, so it calls the tracker hooks itself: each commit step is one tracked allocation (keyed by the step's start address, sized by its byte delta) under a `ProfileScope` named by `reserve`'s `name` (a string literal) — a box of that name in the Memory panel, nested under whatever scope the growth ran in; the destructor frees every step. At most 64 tracked steps. The OS calls are in `Private/VirtualArray.cpp` (`Core.Windows` exports `MEM_*` / `PAGE_READWRITE` as typed constants). User: Spatial's `RecordPool` (lock-free registration). |
| Containers | `LPMultiMap`, `LockFreeList`, `ExpiryCache`, `BitRangeAllocator`, and `CheckedPtr` / `RefCheckable` (debug-checked non-owning pointers). `BitRangeAllocator<true>`: `acquire*` / `release*` lock-free (atomic_ref on the bit words and the search hint); **`resize()` and `isBitSet()` are not** - `resize` replaces the bit array, so the owner excludes every other call around it (MeshDataManager's grow lock, its only user). **Its start word:** a range under one word (64 buckets) goes into a word that is already PARTLY used and holds a free run of that length, else into the first empty word, else the emptiest word; a range of a word or more starts one word BEFORE the first empty word (so a free tail there joins the run; the search also runs past one lap by the words a range spans, so a run that holds the start word is seen whole). So empty words stay whole for the ranges that span words (placing small ranges into empty words first left no free run longer than one word, and the vertex pool grew at 244 of 384 MB used). |
| `Core.BitPathTrie` | `oc::BitmapPathTrie` (builder) + `oc::BitmapPathTrieView` (lookup / iteration): a static, case-insensitive path trie with 16-byte nodes, laid out to bake to disk and memory-map. Not re-exported from `Core.ixx`. The format notes are at the top of the file. **`OC_PATH_TRIE_IMPLICIT_KEYS`** (defined in the file, on by default): a key is the path's position in symbol order, not a stored id — `orderedKeys()` maps keys back to the ids passed to `insert()`. **Test:** `Core.BitPathTrieTest` (`App.exe --test-path-trie`) — every path found in every case spelling, canonical case, near misses, `forEach` / `forEachChild` against brute force; run it after any layout change, in both define modes. |
| `Core.VrSession` | The `IVrSession` interface — opaque handles, no OpenXR types — implemented by RendererVK's `OpenXRSession` and consumed by Input's `VrInput`, **so Input and RendererVK stay unlinked.** |
| `Core.glm` / `Core.SDL` / `Core.imgui` / `Core.Windows` | Wrappers for the big third-party headers. |
| `Core/Private/InitSeg.h` | The single authority on cross-library teardown order — see Style in CLAUDE.md. |
| `Core/Private/forceinclude.h` | In every TU; pulls in InitSeg.h and compiles `assert` out in non-debug. |

---

# Profiling

CPU + GPU scope profiler: `Core.Profiler` (`Globals::profiler`), re-exported from `Core.ixx`. **Its
interface must not import Core back** — it imports `Core.OcSTL` (plus `<intrin.h>` / `<cstdint>` in the
GMF).

## `ProfileScope`

```cpp
ProfileScope scope("Name", EProfileCategory::Physics);
```

RAII, and **the name MUST be a string literal** — records store it by pointer. About 15 ns on the hot
path: two rdtsc plus one 32-byte store into the calling thread's lock-free single-writer ring.

`ProfileTrack::CAPACITY` = 32K records (1 MiB per track), overwrite-on-wrap; `registerThread` takes a
per-track capacity (a power of two) and **the Main track gets 4x (128K records, 4 MiB)**: the main loop
emits ~170 scopes a frame in a co-op session, which laps 32K inside the default 256-frame report window.
`MAX_TRACKS` = 64, `FRAME_HISTORY` = 512, `MAX_OPEN_DEPTH` = 32.

`stop()` exists for the cases where a scope must end early; the destructor is then a no-op.

### Categories

`EProfileCategory`: App, Core, Entity, Script, Animation, Physics, Audio, Particle, Force, Spatial,
Threading, Procedural, Network, File, Renderer, GPU, UI, Input, Game, Wait, Other.

The enum plus two POSITIONAL tables — `profileCategoryName` and `profileCategoryColor` (packed ABGR,
directly usable as an ImGui `ImU32`) — **must be edited together.**

`Wait` is for parked or blocked time; `GPU` for renderer GPU passes.

### Entity scopes are opt-in

The entity pass carries a scope only for entities flagged `EEntityFlag_Profiled`, a one-way
`setProfiled()` latch. Animator sets it at spawn; machine structures (barracks, medic, turret) latch
it in update, since `machineKind` is stamped post-spawn. **Units, scripts and force emitters carry NO
scope**: a co-op session runs thousands of unit updates per frame, which would lap the 32K-record
rings within ~60 frames. Static scenery stays scope-free for the same reason.

## Thread registration is explicit-only

Every profiling thread calls `registerThread(name, sortKey)` at startup. **A `ProfileScope` on an
unregistered thread debug-asserts and no-ops.** Named tracks with no thread (the GPU track) come from
`createNamedTrack`.

Sort keys drive display order: `SORT_KEY_MAIN` 0, `SORT_KEY_NAMED` 1 (the GPU track),
`SORT_KEY_WORKER` 2 + index, `SORT_KEY_BACKGROUND` 100 + offset (streamers, timer, loaders).

* **Registered:** Main (in the profiler's static-init ctor), JobWorkerNN (in `workerMain`), Window,
  TexStream, MeshStreamer, V3 Loader, JobTimer; plus the named GPU track.
* **Deliberately unregistered:** transient startup pools and stress-test threads — tracks are
  permanent at 1 MiB each — and miniaudio's thread.

## Scopes across a job wait

Scopes MAY span a JobSystem `wait()`: **the open-scope stack MIGRATES with the parking fiber.**
`suspendScopes` (on the parking thread, before the switch) closes the on-thread segments, and
`resumeScopes` replays them on whichever thread resumes.

Timing is the sum of on-thread segments — **parked time is not counted** — and memory attribution
follows the fiber. `ProfileScope` caches NO track pointer: construction and destruction each address
the CURRENT thread's track. Max migrating depth 32.

## Frames and the clock

Records push at scope END, so rings are naturally ordered by end time — which the snapshot's early-out
relies on.

The tick domain is `__rdtsc` (invariant TSC), **calibrated against QPC every `endFrame`** so GPU
timestamps (which calibrate against QPC) and millisecond conversions stay accurate. The ratio is
estimated over the whole run and converges; the anchor is refreshed every frame so conversions never
extrapolate far.

`endFrame()` — main loop, after present — pushes a frame mark into the 512-frame ring.

The profiler **self-initializes at static init** (init_seg right after the allocator), which is what
makes a `ProfileScope` valid from any static initializer. `endStaticInit()` FIRST THING in `main()`
closes the synthetic `"Static init"` scope, so static-init allocations attribute there.

**Recording is always on.** The panel's PAUSE freezes the data, not the bookkeeping (`setPaused`:
ring pushes and frame marks drop, while open/close keeps running so migration and Memory attribution
stay live). Resume lays a GAP pseudo-frame (`isFrameGap`) whose duration is meaningless.

## GPU pass timings

`GpuProfiler` (RendererVK `Objects/`, a member of Renderer) writes timestamp pairs in the primary CB
around each pass — **outside render passes only**, since multiview would replicate them and a
SECONDARY_COMMAND_BUFFERS subpass admits no other primary commands.

That is why the desktop forward pass records **one render-pass instance per stage** — see
[`Docs/Context/RendererVK/CONTEXT.md`](../RendererVK/CONTEXT.md).

One query pool per frame slot; a `collect` job kicked in `Renderer::beginFrame` after the slot's fence
reads the results and pushes them into the named "GPU" track. Alignment uses
`VK_KHR_calibrated_timestamps` (host domain: QPC on Windows, `CLOCK_MONOTONIC` on Linux - the clock the
`Core.Windows` QPC shim reads), with fallback submit-tick anchoring.

## Text report

`Profiler::buildReport(ProfileReportOptions)` → `oc::string`. **Core does no IO**, so
`Profiler::writeReport(path, options)` writes it through the writer main injects (`setReportWriter`:
FileSystem with main-thread IO allowed for that one write).

Contents — the last N completed frames, never across a pause gap:

* frame-time percentiles
* per-track busy/wait % over depth-0 scopes
* a global "top self time across CPU tracks" table
* per track, an aggregated CALL TREE: ms/frame inclusive, self, calls/frame, max call; children
  sorted by inclusive, and rows under `minMsPerFrame` folded into "(+N more)"
* a flat by-self table

JobWorker tracks MERGE into one "Workers (merged)" tree, or one each with `perWorkerTrees`. Parent =
the last record one level up that CONTAINS the record, by time. Records are per on-thread SEGMENT, so
a fiber-parked scope counts once per resume. **A "RING LAPPED" note flags a track whose ring no longer
covered the window.**

### Triggers

* **Interactive** — key F7 (the mean over the NEXT `--profile-seconds`, written when they are over), or the panel's
  "Dump" button (the last 256 frames at once: also of a paused history); both write `Assets/Local/profile.txt`.
* **THE WINDOW IS SECONDS, NOT FRAMES** (`--profile-seconds`, default 5): one run's numbers are steady. The rings and the
  frame marks do not hold that long, so the app's dumps use the profiler's CAPTURE (`beginCapture` / `updateCapture` every
  frame after `endFrame` / `writeCapture`): the report's aggregate (`ProfileReportState`) takes the completed frames a
  stretch of 192 at a time. The frame an add runs in carries the add's cost: it is left out. `buildReport` (one stretch:
  the last `ProfileReportOptions::frames`) prints from the same aggregate.
* **Unattended**:

```
App.exe --profile-after <sec> [--profile-seconds S] [--profile-out path] [--profile-workers]
        [--quit-after <sec>] [--no-vsync] [--tweak "Cat/Name=v"] [--tweaks <file>]
```

**TIMES ARE SECONDS of engine time since the loop start** — frame counts would shift with the frame
rate. The report covers the `--profile-seconds` (5) BEFORE `--profile-after` (the capture starts that much earlier; a
dump sooner than that into the run covers the run so far). `--no-vsync` is the override
`Time/VSync=0`.

Each trigger is a one-shot `Timer` returning `Timer::DONE`, armed before the loop, **so it fires from
`Time::update()` at the frame boundary** — after the previous frame's mark and before the "main loop"
scope opens, which is exactly where the report (completed frames only) and its IO belong.

> main() re-bases the clock with ONE `Globals::time.update()` right before arming them. **Keep it:**
> nothing calls `update()` during init, so without it the clock stands at static-init time, every timed
> trigger fires on frame 1 when init outlasts its seconds, and the first frame's delta is the whole init.

Any unattended flag (`--profile-after`, `--quit-after`, the screenshot trigger) also makes the window
count as FOCUSED — otherwise the "Inactive max FPS" cap is what gets measured.

### `Tools/profile.ps1`

```
Tools/profile.ps1 [-Config RelWithDebInfo] [-After 10] [-QuitAfter After+0.5] [-Seconds 5]
                  [-Out Local/profile.txt] [-Game] [-Scenario Scenarios/march-64-units.txt] [-ScenarioAt 1]
                  [-Server] [-Port 27999] [-VSync] [-Fullscreen] [-Workers] [-NoBuild]
                  [-Tweak "..."] [-Tweaks Scenarios/cpu-profile.tweaks]
                  [-Show 80] [-TimeoutSec 300] [-AppArgs "..."]
```

Builds App (`--target App`, unless `-NoBuild`), runs it, waits for the exit (kills it after
`-TimeoutSec`) and prints the first `-Show` lines of the report. **THE loop for Claude to measure →
change → re-measure without looking at the screen.** It always overrides `Time/Max FPS=0`, passes
`--no-vsync` unless `-VSync`, and `--profile-workers` with `-Workers`. `-Out` and `-Tweaks` are
`Assets/`-relative; the `-Tweaks` file goes first, so single `-Tweak` values win over it.

* **GPU work: `-Fullscreen`** (App `--fullscreen`: a borderless desktop-size window, the editor panels hidden) -
  the user's display is 1440p, and the default 1920x1080 window with docked panels renders a far smaller viewport.
  **Sandbox GPU timings: `-Fullscreen -After 20`** - the terrain + tree streaming has settled by then (a forest view
  reads the same at 20 s and at 45 s). Rendering work is the sandbox (`--sandbox` in `-AppArgs`: with no mode flag
  App opens the main menu; `-Game` is PvP).
* **PIN THE SUN for a GPU comparison:** `-Tweak "Sky/Sun cycle paused=1","Sky/Time of day (h)=13"` (an array
  works when the script is called directly, not through `powershell -File`). The cycle starts before sunrise (5.40 h),
  where the sun moves fast: the shadow draw and every shadow lookup then cost a different amount in each run. Pinned,
  three runs of one build agree within ~0.03 ms on "Static meshes". `--camera x y z dx dy dz` (in `-AppArgs`, with
  `--sandbox`) puts the view where a HUD line reported it. **Nothing else may run meanwhile** (no build, no other tool
  window): a run that shares the machine reads up to 40 % slower in single passes ("Shadow draw" 0.97 against 0.68 ms).
* **Run-to-run noise is large:** some runs are ~10-40 % slower in EVERY pass (GPU clock state), and the
  tree-related passes (Static meshes, Far trees, Shadow draw) vary by ~15 % on their own between runs. Run each case
  twice and compare the minimum; for terrain / sky work `-Tweak "Trees/Enabled=0"` removes the tree noise. Only ONE
  `-Tweak` works through `powershell -File` (an array does not parse) - more overrides go in a `-Tweaks` file.

Seconds are formatted InvariantCulture — a Dutch locale would print "10,5".

> **ALWAYS PROFILE `-Config RelWithDebInfo`.** Debug timings are not results; the user rejected them.

### Game scenario

`--scenario <save|default> [--scenario-at 1]` (needs `--game`).

Script side: `-Scenario` only applies with `-Game`; `""` = none, `"default"` = F10's `Local/gamesave.txt`.
`-Scenario` defaults to `Scenarios/march-64-units.txt`, **which is no longer in `Assets/Scenarios/`** (the
only checked-in save is `coop-base.txt`, a co-op sandbox-world save: add `-AppArgs "--coop"`) — pass `-Scenario`
explicitly. `-Server` = `--server --port 27999`,
so the networking path is live without colliding with a manually running instance on 27888.

It calls `GameMatch::runScenario` on the authority (single player or server):

1. `loadGame(path)`.
2. **Co-op (`--coop`): nothing else** — the session is measured as saved, with no order.
3. PvP: `issueScenarioOrder` RETRIES each update (up to 600) until three things are ready — own-team
   units exist (`NpcSystem::queryAllUnits`, a walk of the World's root list), the enemy Base is in
   `StructureSystem`'s per-frame view (refreshed later in the update), and `navSystem.raster()` is
   published.
4. Then it selects EVERY live own-team unit and issues `moveOrderAt(pointOutsideFootprint(base))` — THE
   RMB move order, so locked targets plus one seeded lane. **The push-out matters: the Base CENTRE is
   blocked cells, where the A\* fails** and every unit's own plan request fails too.

It logs `Scenario: N units ordered to (x, z) after F frames, lane plan queued|NOT queued (no raster yet)`.

## UI "Profiler" panel (`UI:ProfilerPanel`)

Frame bar graph (click = pause + inspect; Space = pause), per-track flame graphs (zoom / pan / fit), a
sortable stats table, and an **UNCAPPED fps readout** in the toolbar.

The readout is `max("main loop", "GPU Frame")` of the displayed frame — what the frame would run at
without the vsync/fence throttle, since **the main-loop scope EXCLUDES the fence wait by design.**
Per track it takes the depth-0 record with the largest overlap with the frame window and uses its
full duration, since the GPU frame straddles the marks. Live is a 0.9/0.1 EMA fed once per displayed
frame; paused is exact. Tagged CPU-bound / GPU-bound.

The live view shows `frameCount − 3`, so CPU and GPU data are complete.

---

# Memory

`Core.MemoryTracker`. **NOT re-exported from `Core.ixx`** — its only consumer is the UI Memory panel.

## The tracker

`Globals::memoryTracker` attributes every allocation to the **PROFILE-SCOPE PATH open on the
allocating thread.**

* The allocator hooks walk and build a `MemScopeNode` tree — `MAX_NODES` 4096, bump-allocated from a
  pool and never freed.
* Live pointers sit in a **64-shard open-addressing map** (`NUM_SHARDS` 64 × `SHARD_CAPACITY` 8192 =
  512K entries at 24 B each), preallocated, lock-striped.
* The tracked-bytes / count / dropped counters are **per shard, plain fields written under the shard
  lock** — no global atomics, which would be a contended RMW on one line for every alloc/free. The
  getters sum the 64 shards without locking.
* The spare shard bytes hold **debug counters** (`getMapStats`): cumulative allocs / frees, failed
  shard-lock attempts, and each shard's peak fill. The Memory panel shows them as per-frame rates plus
  the fullest shard's peak against the 75% insert cap.

**Construction through `#pragma init_seg`:** allocator `.CRT$XCA` → profiler `XCA1` → tracker `XCA2`
(`InitSeg.h`), so static-init allocations are tracked and these three destruct after everything else.

* **The hooks NEVER allocate** — everything is preallocated in the tracker ctor, before the hooks
  install.
* **Pools deliberately leak at exit**: the dtor only uninstalls the hooks, since later global dtors
  still free tracked memory.
* There is no hook suppression. The profiler's tracks are an inline array, so `registerTrack` binds
  the registering thread's track BEFORE its ring allocates, and the ring is attributed to a
  "Profiler track" scope.
* Unregistered threads land in `<other threads>`; overflow counts into `getDroppedAllocs` (red in the
  panel).
* **Node identity is the name-literal pointer.**

## UI "Memory" panel (`UI:MemoryPanel`)

A squarified treemap: one box per scope path, area ∝ the selected metric, nested, coloured by
category. **A path's own bytes are the uncovered parent background.** Click zooms; the tooltip shows
live / self / churn / rate.

| Metric | Meaning |
|---|---|
| Live bytes | Currently allocated. |
| Cumulative | Total allocated since startup — the churn finder. |
| Churn/s | **ALLOCATOR BANDWIDTH**: per-path bytes/sec. |
| VRAM | **Not the tracker:** every live GPU allocation (RendererVK's `GpuAllocator` registry), by debug name. |

**VRAM** builds the tree from names, not scopes. The top level is Images / Buffers (device-local) /
Host-visible (system RAM) / VMA block slack (reserved − used). Below it, the name splits into a path —
on `/` or `\` when it has one (texture file paths), else on `.` (`GI.volumeSky`) — and **equal names
merge into one box.** The snapshot stores each name with a `'\0'` after every segment, so one byte sort
puts siblings next to each other and every segment is a C string in place. A node's zoom id is the
FNV hash of its path, so zoom survives the rebuild. The header shows used / VMA blocks and the
driver's device-local usage against the budget. VRAM mode does not sample the churn rates; switching
back reseeds them.

The VRAM tooltip lists the box's OWN allocations (up to 8; `ViewNode::firstEntry` + `liveCount` index
`m_vramEntries`, whose self entries sort first): an image's extent, format, mips / layers / MSAA and
usage; a buffer's requested size (and the allocation when larger) and usage; both the memory type
flags, mapped, and dedicated vs the VMA block size. The data is `GpuAllocationInfo` (RendererVK), the
Vulkan names come from `Renderer::gpuEnumName` (`vk::to_string`, so a hover allocates).

Every node has a zoom `id` (the `MemScopeNode` pointer, or the VRAM path hash) and a `parent` index;
the breadcrumb and tooltip path walk the parent indices. **`sortChildren` re-points the grandchildren's
parent after each sibling sort.** The drawing reads `m_snapshotMetric`, not `m_metric`, because the
header can switch the metric after this frame's snapshot was built.

Churn/s is computed **panel-side**, by sampling each node's cumulative counters every prepare and
folding the delta into a 0.5 s-half-life EMA keyed by `MemScopeNode` pointer (stable and
pool-bounded).

* A sample gap over 1 s only reseeds baselines, so reopening the panel never spikes.
* **Tracking-disabled FREEZES the rates** — the counters stand still, and folding zero deltas would
  decay every rate to 0.
* Sampling runs every frame whatever the metric, so switching to Churn/s shows warm data.
* Under Churn/s the header shows total bandwidth and all figures carry a "/s" suffix.

**The tracker itself is untouched — no per-frame state on the allocation hot path.** The panel
allocates nothing per frame once warm either (it would show in its own treemap): the snapshot is a
flat vector of trivial nodes whose children sit in a contiguous index range, and the treemap layout
runs on two kept stacks.
