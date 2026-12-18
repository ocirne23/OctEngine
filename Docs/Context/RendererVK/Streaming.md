# Streaming and mesh LODs

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

Texture mip streaming against a VRAM budget, mesh data streaming / eviction, the vertex and index mega-buffers with their initial sizes,
and the mesh LOD chains with the GPU LOD selection and the shared BLAS.

**Code:** `Code/RendererVK/Private/Data/TextureStreamer.ixx`, `Code/RendererVK/Private/Data/TextureStreamer.cpp`, `Code/RendererVK/Private/Data/MeshStreamer.ixx`, `Code/RendererVK/Private/Data/MeshStreamer.cpp`, `Code/RendererVK/Private/Data/MeshDataManager.ixx`, `Code/RendererVK/Private/Data/MeshDataManager.cpp`, `Code/RendererVK/Private/Data/MeshLodRegistry.ixx`, `Code/RendererVK/Private/Data/MeshLodRegistry.cpp`; shaders
`Common/mesh_lod.inc.glsl`, `Mesh/instance_cull.inc.glsl`; tweaks "Texture Streaming", "Mesh Streaming", "LOD", "RT/BLAS ...".

**See also:** [Scene.md](Scene.md) (containers, `RenderMesh` with LOD levels), [File](../File/CONTEXT.md) (the cooked `.vsc` scene cache).

## Texture mips (`TextureStreamer`, "Texture Streaming" tweaks)

DDS textures load **tail-only** (mips at or below `Tail max dim`, default 128 px) and stream against a
VRAM budget (`Budget (MB)`) by camera priority (`Mip bias`, `Texel ratio`).

**Residency changes recreate the image and rewrite the slot in all 7 bindless texture arrays** —
UPDATE_AFTER_BIND, applied per frame slot after the fence wait. Disk reads run on a worker thread, and
**old images retire after `NUM_FRAMES_IN_FLIGHT`.**

Off-screen nodes (shadow / GI only, no `PASS_MAIN`) ask for mips two levels coarser (`noteInstanceUse`, `log2P -= 2`).

Rate limits: `Max ops in flight`, `Max MB/frame`, plus `Demote hysteresis frames` and `Decay frames`
so a briefly-unseen texture is not immediately demoted. `GPU mip copies` moves the mip promotion onto
the GPU.

**`TextureStreamer::update()` per frame** (`Data/TextureStreamer.cpp`):

1. Apply finished reads: build the replacement image, swap it into the live `Texture`, queue its descriptor rewrite.
2. Fold this frame's `noteUse` accumulators into the desired mips. Promotions apply at once; demotions wait for the
   hysteresis. A texture no instance touched decays to its tail after `Decay frames`. The committed-bytes ledger counts
   in-flight promotions at their target.
3. Solve the targets under the budget: every texture is owed its tail, the headroom goes one mip at a time to the largest
   deficit, then resident mips that still fit are kept (most recently seen first).
4. Issue reads: demotions first, then promotions by desire, within the committed ledger.
5. Retire replaced images: a swap at streamer frame N was last sampled by frame N-1, so destruction at N+2 is safe.

**Non-DDS, procedural and embedded textures are pinned at full res.**

**Threading:** a texture may be uploaded from ANY thread - a spawn job, the particle texture job - also while `present()` runs
`update()`. `TextureStreamer::m_stateMutex` covers `registerTexture`, `unregisterTexture`, `notePinned`, `getStats` and the whole
`update()` (lock order: `TextureManager::m_uploadMutex`, then this; `update` never takes the upload lock). `m_states` is reserved to
the descriptor cap at the first registration and never reallocated, so `noteUse` (render jobs) stays a lock-free atomic min.

Both streamers' `update()` allocate nothing per frame once warm: the completion queue is swapped into
a KEPT twin deque (a fresh deque per frame allocates even when empty), and the solver's grant heap,
retention order, promotion order and eviction candidates are kept member scratch.

## Mesh data (`MeshStreamer`, "Mesh Streaming" tweaks)

Cooked scenes register mesh sets — source mesh, LOD levels and `.vsc` byte ranges (see
`MeshStreamSource` in the [File docs](../File/CONTEXT.md)).

### The mega-buffers (`MeshDataManager`) and the initial capacities

Vertex and index mega-buffers are
`BitRangeAllocator<true>` (lock-free) free lists in `MeshDataManager` (see "The graphics-queue mutex" in
[GpuUploads.md](GpuUploads.md) for its grow lock). A full pool grows by **1.1x** (at least the request, rounded up to whole buckets), not 2x: these are the largest
device-local buffers, and a doubling leaves up to half of one unused. Each grow is a GPU drain + a full GPU copy.

These are set so the world's load does not grow them (each grow idles the GPU):

* their initial sizes (`INITIAL_VERTEX_DATA` 320 MiB, about 7.0 M `MeshVertex`, `INITIAL_INDEX_DATA` 64 MiB = 16 M indices; the
  sandbox uses ~245 MiB and ~58 MiB: the VRAM view's "<pool>/<tag>" boxes);
* the mesh instance capacity (`INITIAL_INSTANCE_DATA` 524288);
* the render node capacity (`INITIAL_RENDER_NODES` 65536);
* the GI TLAS instance capacity (`GI_INITIAL_TLAS_INSTANCES` 32768).

The unique mesh capacity starts at `INITIAL_UNIQUE_MESHES` (2048) and grows up to
`MESH_MATERIAL_INDEX_LIMIT` (65534, the uint16 mesh index).

### Eviction

Over `Mesh budget (MB)`, least-recently-referenced sets unseen for `Mesh cold frames` **evict**:

* MeshInfos get `indexCount 0`, **so DGC, shadow and TLAS become no-ops with NO re-record**, and
  static BLASes persist as geometry snapshots.
* Ranges free after `NUM_FRAMES_IN_FLIGHT`.
* Re-reference re-streams from the `.vsc` on a worker (`Mesh max ops`, `Mesh max MB/frame`), and **the
  LOD selector renders the nearest resident level meanwhile.**

**Only cooked static meshes stream.** With Spatial culling everything visible stays referenced, so only
despawned containers and `Col_` proxies go cold.

**Container teardown** (`MeshStreamer::unregisterSets`) frees a resident set from its CURRENT offsets (re-streams move them);
a re-stream in flight is discarded when its completion drains.

## Mesh LODs ("LOD" tweaks)

`MAX_MESH_LODS` is 5.

* **`LodN_<name>` meshes and nodes form authored chains**; level > 0 is never instanced, like `Col_`.
* Static meshes without authored LODs get **meshopt-generated index-only chains, pre-baked by the scene
  cache** (`Generate LODs`, `Generated levels`, `Generated reduction`, `Min indices`).
* Skinned meshes get bind-pose-generated chains too (per-instance `MeshLodGroups`, recycled with the
  bundle). **Skinned output MeshInfos are excluded from static BLAS builds and compaction.**

### LOD selection is per-instance ON THE GPU

`mesh_lod.inc.glsl` in the main and shadow cull; params live through the UBO. Both culls include
`instance_cull.inc.glsl`: their shared bindings (1-5, 7, 8, 10-12), the instance transform and `lodResidentLevel` (the
nearest resident level while the picked one is streamed out). The shadow cull's cascade test reads `u_cascadePlanes`,
normalized once per frame on the CPU (`buildUboSunShadow`).

**Instances push LOD0 and the cull redirects the draw.** The CPU sizes every chain member's bucket to
the chain's full count (`present()`, from the touched LOD0 mesh; a member pushed directly gets no bucket of its own),
**hysteresis lives in per-instance GPU slots (benign races)**, shadow cull
selects stateless 4× / +2 coarser, and GI needs no selection at all (one chain BLAS). A mesh with no instances this
frame keeps a STALE first instance: the culls read it only for an instance they place in that bucket.

**The metric is screen-space error**: the meshopt simplify error of each level, in mesh-local units,
projected to pixels against `Max error (px)`. **Authored chains carry no error data**, so those fall
back to projected diameter vs `Full-res pixels (Authored Lods)`.

Also: `Bias`, `Hysteresis`, `Force LOD` (−1 = off).

`renderNode` keeps **every level of a referenced chain warm** (`noteUse`, once per frame per chain),
and the cull falls back to the nearest resident level during a re-stream. A fresh mesh slot reads as "no LOD chain"
(`uploadMeshMapping`); a growth re-uploads the whole mapping.

### LODs in ray tracing (BLAS)

**A LOD chain shares ONE BLAS at `RT/BLAS LOD level`** (an alias table; the aliased RT meshIdx rides
the TLAS instance `sbtOffset` for hit-shader fetches, and materials stay per-instance). Static BLASes
**copy-compact after build** (`RT/BLAS compaction`, ~30–50 % back).
