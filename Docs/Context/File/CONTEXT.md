# File

Disk access and asset import: `FileSystem` (**the engine's only disk seam**, with the main-thread IO assert and `.dat` packs mounted
into it), `FileReader` (byte ranges), `ImageIO`, the `AssetParser` text format, the `.oc` description, scene import and cooking.
Links Animation (+ assimp, zlib, meshoptimizer, zstd PRIVATE).

**Code:** `Code/File/Private/` (`Code/File/Private/FileSystem.ixx` / `Code/File/Private/FileSystem.cpp`, `Code/File/Private/AssetParser.ixx`, `Code/File/Private/ImageIO.ixx`, `Code/File/Private/ObjectDescription.ixx`, `Code/File/Private/ISceneData.ixx`,
`Code/File/Private/TextureConvert.ixx`, `Code/File/Private/Pack/`, `Code/File/Private/SceneCache/`, `Code/File/Private/Assimp/`, `Code/File/Private/Procedural/`).

> Read [`CLAUDE.md`](../../../CLAUDE.md) first — rules, building, style, dependency
> direction. The asset TEXT formats are listed in [`../Build/AssetFormats.md`](../Build/AssetFormats.md).

## The documentation files

| To change... | Read |
|---|---|
| `FileSystem` calls, paths, the main-thread IO assert, `FileReader`, `ImageIO`, the text parser, `.oc` parsing | this file |
| `.dat` packs: layout, mounting, priority, disk fallback, which folder is the root, `Assets/dat.cfg`, `--pack-build`, unpack | [Packs.md](Packs.md) |
| Model import (`ISceneData`), the cooked `.vsc` cache and its options, generated LODs, BC texture cooking, the roughness floor, `TextureConvert` | [SceneCache.md](SceneCache.md) |

## `FileSystem` — THE disk seam

`Code/File/Private/FileSystem.ixx`. **Only File's own sources import
`<filesystem>` and `<fstream>`.** Core does not export them, so no other library can touch the disk behind
its back — a library that needs the disk links File.

Paths are plain UTF-8 `oc::string`; **no `std::filesystem::path` leaks into any consumer.**

### The root, and relative paths

`initialize()` picks the root (see Mounting and priority in [Packs.md](Packs.md): normally `Assets/`) and registers
`Dependencies/Dll/` (`AddDllDirectory`). Main thread, at startup — exempt by nature.

**The process's working directory never changes, and nothing depends on it after `initialize()`.** A relative path means
relative to the root: every `FileSystem` call and `NativeFile` resolves it. An API outside `FileSystem` (stb, ONNX
Runtime, `fopen`) gets `FileSystem::resolve(path)`; a child process gets absolute paths built from `rootPath()`. Assimp
is not one: it reads through `FileSystem` (its IO handler, see [Packs.md](Packs.md)). Listings
report paths under the folder as the caller spelled it. `currentPath()` is only for a path typed in a shell.

### The API

| Group | API |
|---|---|
| Reads / writes | `readFileStr`, `readFileBytes`, `writeFileStr`, `writeFileBytes` (a write creates the file's folder when missing); byte ranges through `FileReader` (below) |
| Queries | `exists`, `isDirectory`, `isRegularFile`, `fileSize` (0 when missing), `lastWriteTimeSec`, `lastWriteTimeTicks` (file clock ticks, what the cooked caches stamp), `stat` (existence + size + mtime in one lookup) |
| Mutations | `createDirectories`, `remove`, `removeAll`, `rename`, `copyFile`, `copyLastWriteTime` |
| Listing | `listDirectory`, `listDirectoryRecursive` → `DirEntry{path, name, extension, isDirectory, size}`. **Unsorted**; false when the directory cannot be read; `out` is cleared either way. |
| Resolution | `rootPath`, `resolve`, `currentPath`, `absolutePath`, `canonicalPath` (requires the path to exist), `weaklyCanonicalPath`, `relativePath` |

`lastWriteTimeSec` is seconds since the *file clock's* epoch — **only ever compared or stored, never
formatted.** `copyLastWriteTime` stamps a destination with a source's mtime; ScriptHost marks a built
DLL as up-to-date with its source that way.

### Pure PATH math — no disk, callable anywhere, no thread rule

`join` · `parentPath` · `filename` · `stem` · `extension` (with the dot) · `replaceExtension` ·
`normalize` (lexically normal, forward slashes) · `lexicallyRelative` · `isAbsolute` · `pathEquals`
(separator- and case-insensitive on Windows).

> **`lexicallyRelative` vs `relativePath`:** the former is computed PURELY from the strings and is
> correct when both sides are already absolute and canonical — which is what the asset browser holds
> — and is **the right choice for anything per-frame**. `relativePath` resolves both sides through
> `weakly_canonical`, which hits the disk.

### The main-thread IO assert

**Every IO call asserts when it runs on the main thread** — the thread that called `initialize()` —
because disk latency there is a frame hitch. Worker threads are never restricted.

Work that legitimately blocks main must say so:

```cpp
const FileSystem::AllowMainThreadIO allowIo;   // RAII, nestable, thread_local
const oc::string text = FileSystem::readFileStr(path);
```

or per call with the trailing `allowMainThread` flag where a scope would be noise.

> **`/GT` caveat:** the scope is `thread_local`, so a fiber that PARKS inside one and resumes on
> another worker **leaves the scope behind**. Keep the scope tight around the actual call, never
> around a job wait.

`isMainThread()` is public so a caller can BRANCH — queue the work to a job instead of blocking —
rather than just silencing the assert.

`assertIoThread(allow)` is the same check exposed for File's OWN internals (the pack builder, the scene cooker's
writes) and for `FileReader::open`.

**Already declared main-thread-by-design:** main()'s whole INIT phase — ONE scope (`startupIo`),
released right before the frame loop, so anything the FRAME LOOP does trips the assert — plus
`loadAssetFile`, scene load and cook, shader compiles, ScriptHost compile/load, the editor panels
(explicit user actions), the mode start (`Session::startWorldAndGame`), and game save/load.

### `FileReader` — byte ranges

`open(path)` through the mounts, then `read(offset, dst, bytes)` from any thread (positional: `ReadFile` with an
offset on the disk, the mapping in a pack, nothing shared), `readAll`, and `view()` — the whole file without a copy
when it is packed (empty for a disk file). **The texture streamer, the mesh streamer and the DDS load
(`Texture::initialize`) read through it**, so their mip ranges and attribute arrays come out of a pack the same way.
A packed reader holds its pack (`shared_ptr`) until it closes, even across an unmount.

### Profile markers

Every FileSystem IO function carries a marker named after it (`"FileSystem::readFileStr"`, ...) in
the File category, through a local `IoScope` and **NOT a plain `ProfileScope`**: IO runs on threads
the profiler deliberately leaves unregistered — the transient startup texture-bake pool — where
`ProfileScope` would dereference a null track. `IoScope` no-ops when `threadTrack()` is null.

## `ImageIO` (`File:ImageIO`)

`writePngRgba8` / `readImageRgba8`: PNG out / any stb-decodable image in, RGBA8, for GENERATED content
(the renderer's screenshot). The procedural tree and rock textures do NOT use it: they cache as uploaded (`.tex`,
Procedural's mesh cache). stb encodes / decodes in memory and the bytes go through
`FileSystem::writeFileBytes` / `readFileBytes`, so the disk seam and its main-thread rule hold
(`allowMainThread`). Its stb implementations are STATIC (internal linkage), like SceneCooker.cpp's —
RendererVK owns the external-linkage `stb_image`.

## `AssetParser` (`File:AssetParser`)

The text format behind every engine text asset (`.oc`, `.pre`, `.anm`, `.apl`, `.pfx`, game saves,
tweaks files).

```
Key value value ...        -> key + values
"quoted value"             -> one value, may contain spaces
0, 0, 0                    -> commas separate (vectors)
# ... or // ...            -> comment line
```

Indentation defines hierarchy — tabs or spaces.

`AssetNode{ key, values, children }` with typed accessors (`asString` / `asBool` / `asInt` /
`asFloat` / `asVec3`), **case-insensitive** `find` / `findAll` (keys are human-authored), and `set` /
`addChild` builders for writing.

`parseAssetText` · `loadAssetFile` · `writeAssetText`.

## `.oc` descriptions (`File:ObjectDescription`)

Parses `.oc` into `ObjectContainerDesc` (`loadObjectContainerDesc`,
`toObjectContainerDesc`). It lives here so a library below Entity can read `.oc` too:
`name`, `path`, `procedural`, `mergeNodes`, `preTransformVertices`, `decimationFactor`, plus
`MaterialOverridesDesc` (pipeline name, `excludeFromRayTracing`, `useSceneTextures`, and
diffuse/normal/metalRoughness texture index overrides where −1 keeps the default).
