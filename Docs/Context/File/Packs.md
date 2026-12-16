# File: `.dat` packs

One file that holds a folder tree (by default `Assets/`) and mounts into `FileSystem`, so every caller reads from it
with no change: the layout, reads, mount priority and the disk fallback, the root choice, the pack config, build / in-place
update, unpack.

**Code:** `Code/File/Private/Pack/`: `Code/File/Private/Pack/NativeFile.ixx` (Win32 positional IO + mapping), `Code/File/Private/Pack/PackFormat.ixx`
(the layout), `Code/File/Private/Pack/PackFile.ixx` (a mounted pack), `Code/File/Private/Pack/PackBuilder.ixx` (build / update / verify / list, exported); the mount table is in
`Code/File/Private/FileSystem.cpp`; the config is `Assets/dat.cfg`.

**See also:** [CONTEXT.md](CONTEXT.md) (`FileSystem`, `FileReader`), [SceneCache.md](SceneCache.md) (the cooked caches a pack can
serve), [App CommandLine](../App/CommandLine.md) (the `--pack*` options).

## Layout

`[header page] [file data] [dead data] [TOC]`. Raw little-endian structs, no compatibility: a layout change bumps
`Pack::VERSION`, and so does a change of `Core.BitPathTrie`'s node size or key mode (both are in the header) — an
old pack refuses to mount, rebuild it.

* **The TOC is two baked `Core.BitPathTrie` tries** — the file paths, and every folder that holds a file — plus one
  48-byte `Pack::Entry` per file (offset, stored size, size, source mtime in file-clock ticks, content hash, flags),
  **indexed by the file trie's key**. The trie storage spans point straight into the mapping: mounting reads the
  header, checks the TOC hash and the entry bounds, and copies nothing.
* Paths are relative to the packed folder and case-insensitive, like Windows; the stored case comes back in listings
  and `canonicalPath`. A path with characters outside the trie's 64-symbol alphabet (non-ASCII, `\`, ...) or 512+
  characters cannot be packed: the builder leaves it out with a warning.
* File data is 16-byte aligned, files of 64 KiB and up page aligned. Files are written in key order, so a folder's
  files sit together.

## Reads

The whole pack is memory mapped read-only. A read of under 64 KiB is a `memcpy` from the mapping; a larger one is
ONE positional `ReadFile` on the pack's handle (one IO request instead of a page fault per page). Compressed entries
(zstd, optional) decompress on read; a range of one decompresses the whole file, which is why the builder never
compresses `.dds` / `.vsc` (the streamers read those in ranges).

## Mounting and priority

`mountPack(path, priority, mountPoint)`; both optional — left out, the pack's own (the header stores the `Priority` /
`MountPoint` it was built with). `mountPacksIn(dir)` mounts every `.dat` in a folder that way, in name order. The disk
is a mount too (`DISK_PRIORITY_DEFAULT` 0); packs default to 100.

### Where packs live and which folder is the root

**Packs live next to the executable** (`dat.cfg`'s `Output $(ExeDir)/...`; `executableDir()`). `initialize()` picks the
root, and the first match wins:

1. The working directory holds `Assets/` or is `Assets/`: `Assets/` is the root and nothing mounts. This is a development
   run (the VS targets, `Tools/profile.ps1`, `Tools/screenshot.ps1`); `--packs` mounts the packs on top of it.
2. `.dat` files next to the executable: they mount and **the executable's folder is the root**, also when a repo lies
   above it. So a loose file is read only from that folder, and `Local/` output goes there.
3. `Assets/` above the working directory or the executable: `Assets/` is the root and nothing mounts.
4. Nothing: an error.

The one-shot tools skip step 2 (`initialize(false)`): they work on `Assets/`. A pack or folder path on their command line
is relative to the shell's folder (`--pack-config` and `--pack-mount` are `Assets/`-relative). Without `Assets/`,
`--pack-build` refuses to run unless it has a path and `--pack-source`: the source `.` would be the executable's folder, and
the update would drop every file from the packs.

### The lookup order

**A lookup walks the mounts highest priority first and the first that has the file serves it**; ties go to the later
mount. Only paths under `Assets/` (relative, or absolute below it) are looked up in packs. So:

| Setup | Effect |
|---|---|
| pack 100, disk 0 | pack first, loose files fill the gaps (the default) |
| pack -10, disk 0 (or `setDiskPriority`) | loose files first, the pack is the fallback (development over a shipped pack) |
| `setDiskEnabled(false)` | pack only |
| two packs, 100 and 200 | the 200 pack patches the 100 one |

* A disk mount with packs BELOW it costs one `exists` per lookup; one with none below costs nothing (the disk call
  itself reports the miss). With no pack mounted at all, every call is the plain disk path after one atomic load.
* Only paths under `Assets/` reach the packs (relative, or absolute below it). Anything else is disk only, also with
  the disk disabled. `mountPoint` places the pack's root at an `Assets/`-relative folder.
* Reads hold a shared lock on the mount table for the lookup and the pack read; mount / unmount take it exclusively.
* `mounts()` and `sourceOf(path)` say what is mounted and who serves a path.

### Writes and overridden paths

**Writes always go to the disk.** A path this process wrote, removed, renamed or copied onto while packs are
mounted is OVERRIDDEN: served from the disk from then on (a removed one then reads as missing), so a stale packed
copy never comes back. `rename` / `copyFile` from a packed file copy it out. Listings merge every mount, each path
once, the highest priority mount's entry winning; overridden packed entries are skipped.

## What reads through the packs, and what does not

**THE ASSIMP IMPORT READS THROUGH `FileSystem`** (`FileSystemIOSystem` in `Code/File/Private/Assimp/SceneData.cpp`, set on every importer:
`SceneData::initialize` and `importAllClipAssets`): Assimp opens the model and every file the format names (an OBJ's
`.mtl`, a glTF's `.bin`) through it, each read whole into memory, so a cook from packed sources works too. With the caches
in `Local/Cooked/` (Generated.dat) nothing reaches Assimp at all - skinned scenes and animation files cook like the rest
(The cooked scene cache, in [SceneCache.md](SceneCache.md#the-cooked-scene-cache)).

**Not covered — these read by path themselves and need the loose
file:** the onnxruntime model loads, the script DLLs (`LoadLibrary`), and the scene cooker's writes and `gcStaleCaches`
(disk only).

The cooked cache READ (`CookedSceneData::load`, `loadCached`'s
source stamp and its "source missing" scan) goes through `FileSystem`, so a pack holding `Local/Cooked/` serves cooked
scenes without their source models.

## The pack config `Assets/dat.cfg`

It lists the packs to build: one `Pack <name>` block each (`AssetParser` text, the
grammar is in the file's header) with `Output`, `Source`, `Include` / `Exclude` prefixes, extension filters,
`Compression`, the update knobs, and the `Priority` / `MountPoint` stored in the pack. `$(ExeDir)` at the start of
`Output` / `Source` is the running executable's folder. `PackBuilder::loadConfig` turns it into `PackConfig`s; an
unknown key is an error, so a typo never packs the wrong set.

The checked-in config splits the assets in two, both next to the executable:

* `Content`: everything authored minus `Models/`, `Project/`, `Scenarios/`, `TerrainDiffusion/`, `Textures/boat/`,
  `Textures/Terrain/`; zstd.
* `Generated`: the `Local/` caches that ship: cooked scenes, SPIR-V, procedural meshes /
  textures, and the diffusion tile cache `Local/Diffusion/` - terrain without the ONNX models; priority 110, a patch
  over Content.

## Building and updating

`PackBuilder::build(PackBuildOptions)` (App: `--pack-build`). **Default: UPDATE in place.**

1. Scan the source folder (include prefixes, exclude prefixes / extensions, include extensions, a filter callback;
   a folder that no include prefix lies in or below is not walked). **No exclude is built in**: the config lists every
   one. The only file always skipped is the pack being written (and its `.tmp`).
2. A file whose size and mtime match its old entry is kept **without being read**. One whose stamp changed is read
   and hashed: same content = only its stamp changes ("touched").
3. Nothing changed, no case rename = the pack is not touched at all.
4. Otherwise the new and changed files are appended behind the old TOC, then the new TOC, then the header page is
   rewritten — **the header write is the commit**; everything before it is flushed first, so a crash leaves the old
   version. File data is never overwritten, so a process that has the pack mounted keeps reading the version it
   mounted (remount to see the update).
5. When the dead bytes (replaced and removed files, old TOCs) would pass `compactThreshold` (25%) of the data, or with
   `incremental = false`, the pack is **rewritten whole** into `<pack>.tmp`, unchanged files copied from the old pack
   as stored (no re-read, no recompression), and the temp file replaces the pack. That rename fails while a process
   has the pack mapped: unmount first.

Loads, hashing and compression run on `threads` plain threads (File cannot link Threading) in windows of 256 MB.
An unreadable file keeps its packed version; an unreadable NEW file fails the build.

## Unpacking

`PackBuilder::unpack(PackUnpackOptions)` (App: `--pack-unpack`) writes every file of a pack as a loose file below a
folder, on plain threads.

* It reads the pack directly, never the mounts, so the priority order does not change what comes
  out. Files keep their stored case and mtime, so a `--pack-build` from that folder sees them as unchanged. Folders that
  held no file are not in a pack, so they do not come back.
* An existing file stays unless `overwrite` is set. Each file is
  hash-checked, then written to `<file>.unpack.tmp` and renamed, so a failure leaves no partial file. The first failure
  stops the unpack; files already written stay.
* A pack path that could leave the folder (`..`, a leading `/`, a segment
  with a trailing dot or space) refuses the whole pack before anything is written.
