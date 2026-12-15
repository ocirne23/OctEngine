# Containers and bits: `Core.OcSTL`, `Core.SmallVector`, `Core.OcBit`

The `oc::` vocabulary (containers, strings, views, smart pointers, atomics, `oc::format`), its EASTL backing and the
allocator rules that come with it, what stays `std::`, the small / fixed vectors, and the bit functions that replace `<bit>`.

**Code:** [OcSTL.ixx](../../../Code/Core/Public/OcSTL.ixx), [SmallVector.ixx](../../../Code/Core/Public/SmallVector.ixx),
[OcBit.ixx](../../../Code/Core/Public/OcBit.ixx), [Allocator.ixx](../../../Code/Core/Public/Allocator.ixx),
[OcSTL.natvis](../../../Code/Core/OcSTL.natvis).

**See also:** [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) (Style: "Containers are `oc::`, never `std::`"; Dependencies: the
local EASTL patch and how to update it), [Linux](../Linux/CONTEXT.md) (EASTL without header units on clang),
[Memory.md](Memory.md) (the tracker behind the allocator hooks).

---

## `Core.OcSTL` — the backing seam

**The ONE file that names the backing library.** Every container, string, view, smart pointer, atomic and the utilities
around them are spelled `oc::<name>` everywhere else, so swapping the backing is an edit HERE, not at ~6500 call sites.

**ALIASES ONLY — one line per type, nothing with a body** (the few spelled-out exceptions are below).
The engine's own containers live in `Core.SmallVector`, which imports this one; never the reverse.
OcSTL's only imports are header units, so it sits BELOW everything including `Core.Profiler` (which
imports it instead of Core, since Core re-exports Profiler).

### The backing is EASTL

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

### What genuinely differs between the backings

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

### Filling EASTL's C++20 gaps

`oc::contains` (no member `.contains()`), `oc::startsWith` / `oc::endsWith`, `oc::getline`,
`oc::format` (**returns an `oc::string`; ALL formatting goes through it, never `std::format`**), plus
in-module shims — `operator<<` for eastl strings in `namespace eastl` so ADL finds them, and
`std::formatter` specializations next to the primary template so an `oc::string` is a valid
`std::format` argument.

### What stays `std::`

**Exported by OcSTL** (platform/runtime surface, not container surface; no replacement library ships
them, and routing them through here means Core.ixx has no std import of its own):

`<iostream>` `<sstream>` `<format>` `<mutex>` `<shared_mutex>` `<condition_variable>` `<thread>`
`<future>` `<coroutine>` `<chrono>` `<execution>` `<charconv>` `<type_traits>` `<new>` `<cmath>`
`<random>`

**Add a missing std header there.** Two deliberate absences:

* **`<bit>`** — see [`Core.OcBit`](#coreocbit).
* **`<filesystem>` and `<fstream>`** — ALL file and directory access goes through the File library's
  `FileSystem`, so a library that needs the disk links File. **Core itself therefore cannot do IO:**
  the profiler's report writer takes an injected hook from main (as does `Settings.Tweaks`).

### Crossing to `std::`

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

### EASTL's application hooks and over-aligned blocks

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

### Debugger visualizers

[OcSTL.natvis](../../../Code/Core/OcSTL.natvis), globbed into the Core project (`*.natvis` next to CMakeLists, same as
Entity). An `oc::` name is an alias, so the debugger sees the backing type: **every entry is keyed on
`eastl::`** (`oc::unordered_map` = `eastl::hash_map`, and so on), plus `oc::small_vector`. The
expressions name EASTL's private members (`mpBegin`, `mPair.mFirst`, `mpBucketArray`, the string
SSO byte) — **re-check them when EASTL is updated.** `oc::atomic` is `std::atomic`, which VS's own
stl.natvis covers. Under the std backing the file is inert.

---

## `Core.SmallVector`

The engine's own contiguous containers, re-exported by `Core.ixx` alongside OcSTL.

* **`oc::small_vector<T, N>`** keeps the first N elements INSIDE the object and spills to the heap
  past N — the per-frame scratch list that rarely exceeds N does zero allocations.
* **`oc::fixed_vector<T, N>`** is `small_vector<T, N, false>`, which refuses to spill: it asserts and
  drops, **so a release build never writes out of bounds.**

---

## `Core.OcBit`

**THE bit vocabulary, and the reason OcSTL does not export `<bit>`.**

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
