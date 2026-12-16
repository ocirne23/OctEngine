# Scene data: instances, nodes, meshes, materials

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

What the outside pushes to the renderer each frame (`renderNode`, `RenderBatch`, pass masks, transforms) and the objects it owns:
`ObjectContainer`, `RenderNode`, `RenderMesh`, `RenderMaterial` / `RenderTexture`, per-entity tint, emissive, and the sky draw.

**Code:** `Code/RendererVK/Public/Renderer.ixx`, `Code/RendererVK/Public/RenderNode.ixx`, `Code/RendererVK/Public/RenderMesh.ixx`, `Code/RendererVK/Public/RenderMaterial.ixx`, `Code/RendererVK/Public/RenderTexture.ixx`, `Code/RendererVK/Public/ObjectContainer.ixx`;
`Code/RendererVK/Private/RendererScene.cpp`, `Code/RendererVK/Private/Data/InstanceStream.ixx`, `Code/RendererVK/Private/Data/InstanceStream.cpp`, `Code/RendererVK/Private/Data/SkinnedMeshRegistry.ixx`, `Code/RendererVK/Private/Data/SkinnedMeshRegistry.cpp`, `Code/RendererVK/Private/Data/MeshLodRegistry.ixx`, `Code/RendererVK/Private/Data/MeshLodRegistry.cpp`, `Code/RendererVK/Private/Util/SlotAlloc.ixx`.

**See also:**

| File | Content |
|---|---|
| [Streaming.md](Streaming.md) | Texture mips, mesh data streaming, the mega-buffers, mesh LODs |
| [DrawCompaction.md](DrawCompaction.md) | The culls' draw lists, DGC scratch, the buffers shared by passes and frame slots |
| [TreeRecords.md](TreeRecords.md) | World tree records, the baked tree set (`RenderTreeSet`), its culls and TLAS slots |
| [TreeShading.md](TreeShading.md) | Tree materials and foliage shading (LitTree), RTAO ray masks |
| [TreeVoxels.md](TreeVoxels.md) | THE VOXEL TIER: the two passes, its lighting, the far voxel trees |
| [TreeVoxelMarch.md](TreeVoxelMarch.md) | The voxel march itself: ray, loop, sway, cost, what was tried |
| [TreeShadows.md](TreeShadows.md) | The shadow billboard, the voxel and far shadow casters |

## Per-frame instance flow

### The push: `renderNode` and `RenderBatch`

**`renderNode(node, passMask)` is LOCK-FREE**, callable from any job between `beginFrame` and
`present`: atomic cursor claims, monotonic.

> On an overflow frame the tail that no longer fits **drops for one frame**, `m_instanceOverflowStart`
> CAS-min records it, `present()` clamps (`clampInstanceCountToOverflow`), and capacity regrows at the
> next `beginFrame` (`checkFrameCapacities`). **NEVER roll a bump cursor back.**

**A job that pushes many nodes uses a `RenderBatch`** (Renderer.ixx; the entity pass job, the terrain walk's fan-out
chunks and sphere pass, the rock preview): `push` does the per-node work at once (`writeNodePush`:
the streaming notes, the skinned bundle's push stamp, the sparse transform upload, the pass mask) and stages the
instances (up to 128) locally; `flush` (and the destructor) makes ONE claim and ONE copy into the mapped instance buffer,
writes the LOD nodes' `NodeState`s, and adds the per-mesh counts once per distinct mesh. A batch holds no node pointer and
no thread-local, so a fiber wait inside its life is harmless; it must flush before `present`. A node with more instances
than the batch holds goes through `renderNode`. Bone models push every bone through the entity job's batch.

**The per-mesh instance counts** (the cull's bucket sizes, `InstanceStream::noteMeshInstances`) take one atomic add per
mesh and push (per run of one mesh in a node; per mesh and flush in a batch), never one per instance - a crowd of one
mesh adds to ONE counter from every worker. The count arrays cover every 16-bit mesh index and never resize (a mesh
spawned on a worker during the pushes cannot reallocate them), and a mesh's first add in a frame lists it in
`touchedMeshes`: `present()` gives buckets to the listed meshes only, and `beginFrame` zeroes only them.

**`NodeState`** (`InstanceStream`, per render node, 8 bytes): the stamped pass mask and the LOD state slot bias
(`stateBase - startIdx`; only a node with a LOD chain writes it, in ONE write with its mask once its instances are
placed). One record, so a push writes one partial line of the write-combined mapping and the cull reads both in one load.
`recordPrevCopy` copies the records whole into the previous set (the motion vectors read `.x`).

### Lights, fog volumes, decals, debug lines

`addLightInfo` (a `PointLight` / `SpotLight` / `AreaLight` / `BeamLight`) / `addFogVolume` / `addDecal` are lock-free too.
**`addDebugLine` is `PerWorker`-staged**; `present()` hands the `PerWorker` to
`DebugLinePipeline::upload`, which copies each worker list straight into the slot's mapped vertex
buffer (one memcpy per list, no merged CPU copy) and clears it. The count rides in a mapped indirect buffer (one indirect
draw), so the cached secondary never re-records for line-count changes. The GPU buffers are created on first use (no VRAM while off).

**Decals** (`DecalPipeline`, drawn after the opaque forward draw, before particles and fog): `addDecal` claims a slot in a mapped
per-frame buffer; the draw is ONE instanced indirect draw of 36-vertex unit cubes, front faces culled, no depth test. The fragment
shader rebuilds the surface from the scene depth, projects it into decal space and blends premultiplied. The instance count rides
in a mapped indirect buffer (the cached secondary never re-records). LIT decals also read the cloud shadow map and the GI volume.

### Pass masks

`PASS_MAIN` / `PASS_SHADOW` / `PASS_GI` (Layout.ixx — the same bits Spatial uses). The
GPU word is the mask byte plus the PUSH FRAME above it (`InstanceStream::stampedPassMask`; the motion
vectors' "was this node pushed last frame" test), so a reader tests bits, never the whole word. Main
cull, shadow cull and the GI TLAS writer each early-out on their bit; TLAS also range-bounds by
`RT/TLAS Range`. **A node carries its own default mask** (`RenderNode::setPassMask`, a byte in the
padding, `PASS_ALL` unless set): `renderNode(node)` pushes with it, `renderNode(node, mask)` overrides
it. `renderNode` returns at once for a 0 mask and for a node with no instances (never spawned, or
destroyed — `freeRenderNode` clears them), so an owner can push a list of node pointers blindly.

### GPU stats atomics (`SHADER_STATS`)

**GPU stats atomics are debug-build only:** `buildLayoutPreamble` defines `SHADER_STATS` under
`#ifndef NDEBUG`, and the main cull's per-level LOD pick counter (`out_lodStats`) is written only under
it. The buffer stays bound in every build; the readout (`m_lodInstanceCounts`, snapshotted in
`beginFrame`) reads zeros in RelWithDebInfo / Release. Put any new per-instance stats atomic behind the same define.

### Transforms upload sparsely

**Transforms upload SPARSELY, inside `renderNode`:** write only through `RenderNode::setTransform`,
which is change-detected into the node's own dirty bits (one per frame in flight). `renderNode` copies
the transform into its slot's mapped buffer when that slot's bit is set, so there is no dirty list and
no merge in `present()`, and a node that moves while it is not pushed uploads nothing until its next
push. **A mutable `getTransform` would bypass the tracking.** One owner per node: `setTransform` and
`renderNode` of the same node must not run concurrently. A re-creation of the node buffers bumps
`InstanceStream`'s buffer generation (`getBufferGeneration`); a node with an older generation counts as
all-dirty at its next push.

### Slot ranges (`IndexRangeFreeList`)

`IndexRangeFreeList` recycles the contiguous slot ranges freed by destroyed ObjectContainers — mesh
infos, materials, instance offsets, skinning jobs. Ranges stay sorted and coalesced, and **allocation
is BEST-FIT so small requests do not shred the large holes.**

## Scene objects: `ObjectContainer` and `RenderNode`

`ObjectContainer` wraps one loaded `ISceneData`.

* `spawnNodeForIdx()` returns a move-only RAII `RenderNode`; `spawnSkinnedNode()` the GPU-skinned
  variant, where AnimatorComponent feeds the bone palette through `allocateSkinningPalette` /
  `setSkinningPalette`.
* **`RenderNode` is ONE CACHE LINE** (`static_assert`): transform slot, skinned bundle handle, LOD
  state base, the upload-state byte, the default pass-mask byte, local bounds and the mesh-instance vector. Everything else the
  push needs is derived from renderer tables: per-mesh instance counts from the instances themselves,
  an instance's LOD chain from `MeshLodRegistry::getGroupIdxForMesh` (instances reference the LOD0 mesh), the
  skinning palette from the bundle (`setSkinningPalette(node, palette)`). Do not add per-node side
  vectors.
* **Destroying a RenderNode recycles without GPU sync**: transform slots are free-listed, skinned
  bundles parked in place per container, and rebased sub-node offsets shared.
* `~ObjectContainer` frees ALL renderer resources (`Renderer::removeObjectContainer`).
* The container keeps its own copy of the source `Skeleton`, **so animators can retarget against it at
  spawn.**
* **Mesh names** (`ObjectContainer.cpp`): a mesh or node named `Col_*` is a collision-only proxy: physics reads it and it is
  never instanced. `Lod<N>_<name>` meshes form an authored LOD chain under the logical name `<name>` (a plain `<name>` mesh
  may serve as level 0). Levels above 0 are never instanced directly: the GPU cull redirects by projected size.
* Static meshes with no authored chain get a meshopt chain at load (`SceneCache.md`). A skinned mesh gets an index-only
  chain over its bind pose; the skin keeps the vertex order, so one chain serves every instance.

### The spawn allocators are lock-free (`Util/SlotAlloc.ixx`)

**The per-entity spawn allocators are LOCK-FREE** (`SlotStack` - a Treiber stack with
a 32-bit ABA tag in the head; `PagedArray` - 4096-element pages that never move, only a new page takes a
mutex; `SlotRangeAllocator` - a bump cursor plus one free stack per range size up to 64, never split or
merged):

* **transform slots** (`TransformSlots`, `Globals::renderNodeTransforms`): paged, so a spawn never
  reallocates under another worker's `setTransform`. The high-water mark sizes the node buffers.
* **LOD state ranges** (`MeshLodRegistry::allocateStateRange`): NEVER grow mid-frame (a mid-frame growth
  waits for the GPU on a spawning worker). `renderNode` skips a node whose range is past the capacity, and
  `checkFrameCapacities` grows it (`growStateToPendingDemand`), like the transforms.
* **emitter / query slots** (`RecycledSlotTable`): storage sized to the capacity once; a retire goes into its
  frame's bucket (`frame % (NUM_FRAMES_IN_FLIGHT + 4)`), and `beginFrame` (`recycleEmitters` /
  `recycleSlots`) moves the drained bucket onto the free stack.
* **solid-colour tints**: a lock-free open-addressed mirror of the cache answers every hit; only a new
  colour locks - its own `m_solidColorMutex` (the 1×1 texture upload takes the TextureManager and staging
  mutexes under it), with `m_spawnMutex` only briefly inside `addMaterialInfos`.
* `spawnNodeForIdx`'s rebased-offset cache is double-checked: only the first spawn of a sub-node locks.
* **skinned despawns** (`releaseSkinnedBundle` -> `SkinnedMeshRegistry::queuePark`): the bundle handle goes
  on a pending `SlotStack`; `beginFrame` (and `removeObjectContainer`, first) parks them all under ONE lock
  (`drainParks`). Until then the dead bundle stays allocated (never pushed, so never skinned), and a same-frame
  respawn builds a fresh bundle instead of reusing it.

So a static spawn takes NO lock after warm-up, and a despawn none at all. **Still under `m_spawnMutex`:**
`spawnSkinnedNode` (the bundle acquire / build and the instance fill only), the shared tables, LOD groups.

**Every shared-table RELEASE takes `m_spawnMutex`**, like the adds (`freeMeshInfoRange`,
`removeObjectContainer`, a `RenderMaterial`'s free, `freeMeshLodGroup`): an unlocked release races a spawning job's
add on the free-list vector.

### Skinning runs for pushed bundles only

`renderNode` stamps the node's bundle (`SkinnedMeshRegistry::notePush`),
and `present()` (`writeFrame`, under `m_spawnMutex`) copies only the stamped bundles' palettes into the slot's mapped
buffer, packs their live jobs (each with its `firstGroup`, behind a job-count header) and makes this frame's BLAS
build list with the other bundles' entries inert. The dispatch is each job's own groups (`x` ≤ 32768, then `y`
rows; `skinning.cs.glsl` finds its job by a binary search on `firstGroup`). `prevValid` = the bundle was skinned
LAST frame too (`m_skinnedFrames`), so a node back on screen draws one frame without skinned motion, never with a
stale pose.

## Single meshes (`RenderMesh`)

For generated geometry that lives and dies one mesh at a time with a SHARED material (terrain chunks,
ocean sectors), a container is pure overhead: its own material slot, node tables, name strings and
path map per mesh. `RendererVK:RenderMesh` is the lean path (main thread):

* `RenderMeshData::build(MeshGeometryDesc)` — pure, from any job: the final `MeshVertex` array (the
  container's tangent-handedness formula and null-attribute defaults), the indices, the bounds.
* `RenderMaterial::createForMesh(pipeline, rayTraced)` (below): one material per SYSTEM, shared by its meshes
  (fallback textures, opaque, `MATERIAL_FLAG_OCEAN` / `_TERRAIN` by pipeline, `NO_RAYTRACING` unless ray traced, BC5 flag
  from the fallback normal's format — exactly what a container override produces). Declare it before the nodes that draw it.
* `createMesh(data, raytraced = true)` → a move-only RAII `RenderMesh`: the vertex/index uploads and ONE `MeshInfo`
  (through `addMeshInfos`, so the BLAS registers like any mesh). No LOD chain, no stream set. Offsets
  and counts are stored as 32-bit element units. `raytraced` false builds NO BLAS (`RayTracingScene`'s
  `m_noStaticBlas`, the skip the skinned output regions use too) - any TLAS instance of it is inactive (no BLAS
  address). For meshes RT never has to see: the trees' meshes / cards, the bushes (Procedural TreeSystem).
* `createMeshIndices(indices)` → a move-only RAII `RenderMeshIndices`, and `createTerrainMesh(data, indices)` → a
  `RenderMesh` of 12-byte `TerrainVertex` data over that shared range, not raytraced, no index range of its own (Procedural's
  terrain nodes; "The terrain vertex" in [Terrain.md](Terrain.md)). The ranges outlive the meshes that draw them.
* `spawnMeshNode(mesh, material, pipeline, transform)` → a plain `RenderNode` with one instance on a
  shared identity instance offset (`m_identityInstanceOffsetIdx`, created at the first spawn). The
  instance's alpha mode is the MATERIAL's (the TLAS writer's opacity flag reads it).
* `~RenderMesh` frees the ranges and neutralizes the `MeshInfo` slot (`freeMeshInfoRange`), like
  `removeObjectContainer` for an unstreamed mesh. **Destroy its nodes first** (owners declare the
  mesh before the node).

Placed trees, bushes and world rocks do not use nodes: see [TreeRecords.md](TreeRecords.md).

### "No BLAS address" = the entry reads 0

That holds only because **the BLAS address buffers are ZEROED at creation
and on growth** (`AccelerationStructure::zeroBlasAddresses`): an entry is written only by a BLAS build / free /
eviction, and fresh buffer memory is undefined (recycled allocator memory after a mesh-capacity growth holds stale
bytes). Unzeroed, the TLAS writer takes the garbage for a BLAS reference -> DEVICE LOST in the TLAS build /
traversal, reported by the next `vkQueueWaitIdle` on any thread. A streamed-out mesh before its first stream-in has
the same exposure.

### A `RenderMesh` with LOD levels

`createMesh(levels, errors, raytraced)` - level 0 first, at most MAX_MESH_LODS (the
levels end at the first empty one), errors in mesh-local units (0 for level 0; nonzero → the screen-space-error selector,
[Streaming.md](Streaming.md)). Every level goes into ONE vertex range and ONE index range, with one MeshInfo per level at its own
offsets (level k is `m_meshIdx + k`); 2+ levels also register the GPU LOD chain (`addMeshLodGroup`, `m_lodGroup`). The one-level
`createMesh` is the same call with one level. `spawnMeshNode` places level 0 and allocates the node's hysteresis slot for a mesh with
a chain; the cull redirects each instance like a container chain. `destroy` frees the chain first, then the ranges and the
MeshInfos (Procedural's rocks: `Variant::mesh`).

Each raytraced level gets its own BLAS, and `addMeshLodGroup` aliases every level to the "RT/BLAS LOD level" one,
as for a container chain: the other levels' BLASes are built and unused.

## Materials and textures (`RenderMaterial` / `RenderTexture`)

**Materials and bare textures are their own API, not the Renderer's** (Public,
move-only RAII like `RenderMesh`; the bodies are RendererState helpers, `addMeshMaterial` / `addTextureMaterial` / ...).

* `RenderMaterial::createTextured(TextureDesc)` — a material with its OWN generated sRGB diffuse from a caller-built mip
  chain (`TextureManager::uploadMips`; no blit-generated mips, so the caller can keep alpha-test coverage per level).
  `TextureDesc` names every input: `width` / `height`, `albedoMips`, the optional `normalMips` (a LINEAR RGB
  tangent-space normal map, x along U, y along V), `albedoEncoding` / `normalEncoding` (`ETextureEncoding`, default Rgba8:
  BC1 / BC3 / BC5 when the caller compressed the levels itself - Procedural's trees; a BC5 normal sets
  MATERIAL_FLAG_BC5_NORMAL), `alphaCutoff` (> 0 → `EAlphaMode::Mask` with the cutoff in `opacity`; draw it on
  `LitMasked`), `extraFlags`, `debugName` (its textures are `<name>/albedo` and `<name>/normal`: the VRAM view splits
  names on '/', so name a material `<group>/<item>` for one box per item).
* `RenderMaterial::derive(srcIndex, flags)` copies a material (any index: the solid-colour tint too) sharing its textures
  (the procedural tree leaf cards and bark fades).
* `RenderTexture::create(w, h, mips, name)` — a bare bindless texture (sRGB RGBA8).
* `index()` is what `spawnMeshNode`, `RenderTreeSet::Rep` and the GPU structs take. Destroying a material frees its slot,
  and a textured one also queues its textures' free (retired once no frame in flight can sample them); a mesh or derived material
  frees the slot only. So **a derived material dies before its source** (declare it after), and every node drawing a material
  before it. `getFlags` / `setFlags` rewrite the flags in place (no re-record). `RenderMaterial::getOrCreateSolidColor`
  is a plain index: cached, shared, never freed.

### Per-entity tint

`RenderMaterial::getOrCreateSolidColor(color)` mints a material whose diffuse is a 1×1 solid-colour texture,
**cached per quantized colour so repeat calls are free.** Pass the index to
`RenderNode::setMaterialOverride`.

### Emissive

**Emissive is a STRENGTH on a solid colour, drawn by the UNLIT pipeline only.** `getOrCreateSolidColor(color,
emissive)` with a strength above 0 (in sixteenths, up to 15.9; it is part of the cache key) mints the colour's
material with `EAlphaMode::Emissive` and the strength in `MaterialInfo::opacity`. `instanced_indirect_unlit.fs.glsl`
then outputs colour × strength × a facet term (full where the surface faces the eye, 55 % at a grazing angle, so a
faceted shape stays readable with no lighting): HDR, and the bloom takes it.

* **The lit shaders are untouched** (no emissive term, no register): a lit pipeline draws such a material as its
  plain colour. So a glowing piece must be a node of a container with `PipelineIdx UnlitOpaque` (`eyes.oc`,
  `gemsGlow.oc`), authored `Color r g b` + `Emissive s` in its `Component Render`.
* No other pass tests for the Emissive alpha mode: they see an opaque material. A glowing piece is OUT OF RAY TRACING
  and casts no sun shadow - a look, not a light: the emissive solid colour carries `MATERIAL_FLAG_NO_RAYTRACING` itself,
  because the tint REPLACES the container's material (and with it the container's `ExcludeFromRayTracing`). A plain
  tint keeps its shadows. A light placed inside a glowing piece (the cannon shell's) is therefore not blocked by it.
* `getOrCreateSolidColorMaterial` builds the row in ONE initializer. Tried: `material.flags |= NO_RAYTRACING` inside an
  `if` after the plain fields - in the RelWithDebInfo build the flag never reached the table (the alpha mode and the
  strength from the same `if` did), seen with a runtime probe.

## THE SKY DRAW

No entity, no mesh, no cull. The `Sky/Atmosphere/Enabled` tweak (`SkyParams::enabled`, default
on; a change re-records) gates ONE `draw(3)` in `StaticMeshGraphicsPipeline::record` on the Sky variant: a fullscreen
triangle (`sky.vs.glsl`) at z = 0, the reversed-Z far plane and the depth clear value, depth test GREATER_OR_EQUAL,
no depth write. It draws after the opaque execute, the tessellated ground, the grass, the clutter and the film -
after every depth writer - so early depth rejects each pixel the scene covers. `sky.fs.glsl` reads no interpolant
(the ray comes from `gl_FragCoord`), so the geometry is irrelevant. The Sky variant is kept OUT of the opaque DGC
execution set (`createExecutionSets`), and no material can select it (`parsePipeline` has no "Sky").
