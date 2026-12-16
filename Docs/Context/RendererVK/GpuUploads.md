# GPU uploads: staging, the graphics-queue mutex, the mesh buffers

> Part of the RendererVK documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

How data gets from the CPU to the GPU and who may use the graphics queue: ReBAR per-frame buffers, `StagingManager`, the
queue mutex, the shared mesh mega-buffers (`MeshDataManager`: allocation, growth, memory tags, `BufferHold`).

**Code:** `Code/RendererVK/Private/Data/StagingManager.ixx` / `Code/RendererVK/Private/Data/StagingManager.cpp`, `Code/RendererVK/Private/Data/MeshDataManager.ixx` / `Code/RendererVK/Private/Data/MeshDataManager.cpp`, `Code/RendererVK/Private/Data/SharedTable.ixx`,
`Code/RendererVK/Private/Objects/` (Device, CommandBuffer, SwapChain, Buffer, `Code/RendererVK/Private/Objects/Allocator.ixx`).

**See also:** [Frame.md](Frame.md) (frame order, recording, barriers), [Streaming.md](Streaming.md) (what streams through
here), [SourceLayout.md](SourceLayout.md) (`GpuAllocator` names, the `Data/` registries).

## Per-frame CPU -> GPU buffers live in ReBAR, not system memory

A buffer the CPU writes and the GPU reads every frame is `eHostVisible` + `BufferHostAccess::eSequentialWrite`, and
VMA (`MEMORY_USAGE_AUTO`) places it in DEVICE-LOCAL host-visible memory (ReBAR). `eHostCached` / random access puts it
in cached SYSTEM memory, where every GPU read crosses PCIe (latency-bound: measurably slower BLAS builds and culls).

* **Cached system memory is for READBACKS only** (the GPU writes, the CPU reads: ocean, force, particle counters, LOD
  stats).
* A ReBAR mapping is uncached for CPU READS: a table the CPU also reads in loops keeps a CPU mirror
  (`AccelerationStructure::m_meshAlias`, written through `writeMeshAlias`); a rare read-back on growth
  (`growInstances`, `resizeBlasAddressBuffer`) is acceptable.

## The graphics-queue mutex

> **EVERY graphics-queue call in the engine goes through Device's queue mutex**: submits
> through `CommandBuffer::submitGraphics`, presents through `SwapChain::present`, idles through
> `Device::graphicsQueueWaitIdle()`. **Never call `getGraphicsQueue().submit()` or `waitIdle()` raw.**
> Lock order: staging mutex → queue mutex.

That is because `StagingManager` is callable from jobs and its ring-overflow path submits to the graphics queue (below).

Known unlocked queue holders, both main-thread-only by construction: the ImGui backend (texture-upload
submits in the post-join window) and OpenXR (`xrEndFrame`; VR stays synchronous on main).

## `StagingManager`

**`StagingManager` is THREAD-SAFE** — one internal mutex over the ring and region lists, `upload*`
callable from jobs — and **its ring-overflow path submits to the graphics queue.**

* **The mutex covers only the CLAIM** (the ring range plus its copy region): `upload*` memcpys into its range after the
  unlock (`copyAndUnlock`), so concurrent uploads copy in parallel (the terrain's chunk uploads fan out
  on it), and a per-buffer writer count makes `updateNoLock` wait for every copy into the buffer before
  its flush and submit (a writer takes no lock to finish, so the wait under the mutex cannot deadlock).
* `update()` fence-waits under the staging mutex, so concurrent uploads block for that long — **keep bulk
  uploads off latency-critical threads.**
* **`uploadImageRegion`** hands the claimed range to a callback instead of a memcpy (the caller writes its texels
  straight into the ring) and is the one image path for an image that earlier frames SAMPLED (`BakedWorldMap`: the
  terrain-data map, the faction map): its barrier waits for those reads and for an earlier copy into the image, may keep
  the contents outside the region, and copies array layers and sub-rectangles.
* **`uploadImage`** is for a fresh image only (from UNDEFINED, no wait).

### `uploadShared`: uploads into buffers that frames in flight read

**`uploadShared`** is the upload into a SHARED buffer (not per-frame-in-flight) that the draws, GI / RTAO or the BLAS
builds read every frame: the mesh mega-buffers (MeshDataManager), the `SharedTable`s (MeshInfos, materials, instance
offsets) and the MeshLodRegistry tables.

Such a copy can rewrite bytes a frame in flight reads, and a ring overflow submits a batch the moment it fills. The batch
that holds one (`m_sharedWrite`) therefore opens with a barrier from `eAllCommands` to the copy: a barrier's first scope is
every command earlier in submission order on the queue, earlier submissions included, so the GPU orders the copies after
those frames and **the CPU never waits** (a CPU queue drain here cost 11 ms on main through a terrain upload's join). A
batch without one keeps its overlap.

### `BakedWorldMap`: CPU-baked region maps

A snapshot of a world region, sampled by the shading stages (VS, FS, CS and the terrain's TCS / TES). Two forms:

* **A PAIR** (the terrain-data map, centred on the camera): the region moves, so `upload*` writes the INACTIVE image and the
  region goes live at the flip. One frame of new texels under the old centre flickered, so the pair keeps both coherent.
* **A SINGLE image** (the faction map, fixed in the world): `upload*` writes THE image and the new texels show one frame before
  the region changes. Right when the region never moves, and half the memory.
* **The flip** (`flipIfPending`, the next frame's UBO build in the begin-frame job) makes the staged region live. A pair's flip
  bumps `getGeneration()`, so consumers rewrite their UPDATE_AFTER_BIND descriptors and no command buffer re-records.
* **`uploadBytesRect`** (R8 only) copies a changed rectangle. A pair's other image misses those texels, so they wait in `m_missed`
  and join the next rectangle for that image. The first upload of each image, or after `requestFullCopies`, copies the whole image.
* Uploads run on the main thread; the flip runs in the begin-frame job (ordered by its kick and join).

## `MeshDataManager`: the mesh mega-buffers

### Lock-free allocation, locked growth

**`MeshDataManager` allocates LOCK-FREE** (`BitRangeAllocator<true>` per pool) under a `std::shared_mutex` that only
fences a GROW:

* Every allocate / `upload*` / `free*` holds it SHARED - over the staging copy too, which names the buffer by handle.
* `growBuffer`, which replaces the buffer AND the allocator's bit array, holds it EXCLUSIVE (a full allocator re-tries
  under the exclusive lock before growing: another thread may have grown it).
* A lock over the allocation alone is not enough: a grow on another thread could replace the buffer between an upload's
  allocation and its staging copy.
* Lock order: grow → staging → queue.
* Each grow logs one line first: the bytes used of the pool, its longest free run, the request and the request's tag - a
  grow with much free space but a short longest run is FRAGMENTATION (see the start-slot rule of `BitRangeAllocator` in
  [Core's CONTEXT](../Core/CONTEXT.md)), not a leak.

### `BufferHold`: one set of mega-buffers per present

**`present()` holds a `MeshDataManager::BufferHold`** (the grow lock, shared) from its mesh-generation check through
the submit, so the check, the recording and the submit see ONE set of mega-buffers; a worker's grow waits for the
release right after the submit.

It starts AFTER `joinGridBuilds` and after an early join of the GPU-profiler collect
job (`recordCommandBuffers`' own join of it is then a no-op): **NO helping `JobSystem::wait` inside the hold** - main
helps High / Normal jobs there, and a helped job that allocates mesh data (the terrain's upload job) would take the
grow lock again on the holding thread (deadlock behind a waiting grow). `allocate` / `release` assert that the
calling thread is not the holder.

### The mesh pools' memory tags (the VRAM view by asset)

Every upload / reserve names its owner by a tag (`MeshDataManager::memTag(name)`, interned under its own mutex - once per
asset, never per range; up to 4096 names, then tag 0 "<untagged>"). The first bucket of each range keeps its tag
(`Pool::bucketTag`, 2 B per bucket on the CPU, resized with the allocator under the grow lock), so a free needs none; per
tag and pool an atomic byte count (bucket-rounded, as `getVertexBufUsed`).

The owners:

* an ObjectContainer under its file path (its streamed sets keep it: `MeshSetDesc::memTag`);
* its skinned instances' output regions under "Skinned output/<path>";
* `Renderer::createMesh` / `createTerrainMesh` / `createMeshIndices`' REQUIRED `memTag`
  ("Trees/<species>/Bark|Leaves|Billboard|Voxel box", "Rocks/<type>", "Terrain/Nodes", "Terrain/Shared indices", "Ocean",
  "Rivers").

`Renderer::forEachGpuAllocation` reports each pool ("MeshVertex", "MeshIndex", "MeshSkinning") as "<pool>/<tag>" entries +
"<pool>/<free>" (the rest of the buffer) in place of the one buffer, so the Memory panel's VRAM tree and `--vram-dump` show
one box per asset and the bytes still add up.
