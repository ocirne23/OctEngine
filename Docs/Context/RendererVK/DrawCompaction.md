# Draw-list compaction and shared GPU buffers

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

How the GPU culls write their indirect draw lists (bucket claim, draw slot), how the lists are compacted for DGC (device-generated
commands), the DGC preprocess scratch, and which buffers the shadow pass and the frame slots share.

**Code:** `Pipeline/DrawCompactPipeline`, `IndirectCullComputePipeline`, `ShadowCullComputePipeline`, `StaticMeshGraphicsPipeline`,
`ShadowMapGraphicsPipeline`; shaders `Assets/Shaders/Mesh/`: `draw_compact.cs.glsl`, `instanced_indirect.cs.glsl`,
`instanced_indirect_shadow.cs.glsl`.

**See also:** [Scene.md](Scene.md) (what is pushed), [PostProcess.md](PostProcess.md) (the two DGC execution sets),
[Streaming.md](Streaming.md) (LOD selection in the culls), [Frame.md](Frame.md) (frame order, barriers).

## The culls' draw lists

The culls (main, shadow, rain) accumulate into **PER-MESH-SLOT** sequences: one 24 B entry per registered
mesh, LOD levels and streamed-out meshes included (`out_indirectCommands[meshIdx]`, an atomic add on its
`instanceCount`). Walking them all costs one front-end draw per slot and list (tens of thousands of draws with
0 instances).

* **THE BUCKET CLAIM** (main and shadow cull, `bucketClaim` / `casterClaim`): ONE atomic per (list, mesh) and
  subgroup, not per instance. A loop takes the first remaining lane's key, its lanes rank themselves by ballot, the
  elected lane adds their count, and the others go round again. Correct for any set of active lanes (a lane leaves
  only after its claim): divergence costs rounds, never a wrong index. A crowd of one mesh no longer serializes on one
  address.
* **THE DRAW SLOT**: a placed instance goes to `firstInstance + idx` (its bucket's start + its index) in the
  out-instance buffer, and the scene vertex shaders (lit, terrain, ocean, rock, river, shadow depth) read it by
  `gl_InstanceIndex` - the draw's `firstInstance` puts it there. No index list, no instance-rate attribute, no vertex
  binding 2. The buffer is sized to the instance capacity, which `present()` keeps above the LOD-expanded bucket total.

## The compaction (`DrawCompactPipeline`, `draw_compact.cs.glsl`)

* Right after each cull's dispatch, ONE workgroup (1024 threads, subgroup ballots) moves the entries with
  `instanceCount > 0 && indexCount > 0` to the front of the SAME buffer and writes one count per list:
  main cull `[0]` opaque, `[1]` transparent, `[2]` tess ground, `[3]` terrain film, `[4]` the trees' voxel tier;
  shadow / rain cull one count. The DGC executes take them as `sequenceCountAddress`, the plain draws (tess ground,
  film, voxel tier) as the `countBuffer`.
* **Slot order is kept**, so it is the same every frame: the transparent list is not depth sorted, and a
  per-frame order change would flicker its overlaps. That is why it is one workgroup and not a global
  atomic append.
* In place is safe: a kept entry moves to an index <= its own slot, the chunk's reads finish before its
  writes (barrier), and later chunks are never written. Past the count the entries are stale; the cull's
  full-capacity fill clears them next frame. **Nothing may read these buffers by meshIdx after the
  compaction.**
* No descriptor set: the buffers go in as device addresses (push constants). `meshCount[0]` (the CPU's
  registered mesh count) is the slot count it walks.
* Tried: a sort of the opaque list by pipeline. Dropped because a co-op battle measured 128 draws with 35 pipeline
  changes after compaction: slot order already keeps short runs, and the ~25 binds it saves are not worth a second walk.

## The DGC preprocess scratch (`createPreprocessBuffers`)

In the static mesh and the shadow pipelines. It is sized
by `vkGetGeneratedCommandsMemoryRequirementsEXT`, and that requirement depends on the execution set's PIPELINES,
not only on the mesh capacity: `reloadShaders` asks again after it rebuilds them (e.g. "Editor/Wireframe" adds line
pipelines; a stale size fails VUID-VkGeneratedCommandsInfoEXT-preprocessSize-11071). Grow-only: a reload whose
requirement the buffers already cover keeps them.

## The shadow pass borrows the main pass's memory

The shadow cull + draw run BEFORE the main cull
(`recordPrimaryPreScene`), so everything they write is dead again before the main cull and the scene need it:

* the shadow cull writes the MAIN cull's out-instance buffer (`OutShadowMeshInstance` at its draw slot; its
  48 B fit the main 64 B stride, static_assert in Layout.ixx) and its OPAQUE list (binding 8). Only the compacted
  count is the shadow cull's own. No shadow capacity of its own to resize.
* the shadow execute uses the static mesh pass's OPAQUE DGC scratch (`getOpaquePreprocessBuffer`), sized for both:
  `ShadowMapGraphicsPipeline::getPreprocessRequirement` -> `StaticMeshGraphicsPipeline::reserveOpaquePreprocess`,
  called by the Renderer after every shadow-pipeline initialize / reload / mesh-capacity growth. The transparent
  scratch stays separate (that execute shares a render pass with the opaque one).
* ONE barrier after the shadow draw: its indirect / vertex / preprocess reads before the main cull's clear +
  writes and the scene execute's preprocess. The main cull therefore waits for the shadow draw (the cull is ~15 µs).

Saves the shadow's out instances + indices (~52 MB at 1M instances), its command list and its scratch, per frame in
flight.

## One copy for all frame slots

The GPU writes and reads these inside one frame on one queue, so they have ONE COPY:

* that out-instance buffer (`CullOutInstances`);
* the far voxel trees' appended + sorted records (both lists);
* SceneColor's colour, motion and voxel hit targets (slot 0 owns them, the other slot borrows: `initSceneColors`; the DEPTH stays
  per slot - the next frame reads it);
* the fog's integrated grid and aerial LUT (`VolumetricFogPipeline::ImageSet::copies`; the scatter keeps two: its history).

A barrier at the top of `recordPrimaryPreScene` (before the far shadow casters' and the
shadow cull's writes, the fog and the first scene stage) waits for the previous frame's reads - the indirect fetch,
the vertex, tessellation and fragment stages, compute (the far scatter, TAA, DLSS, eye adaptation), copy / blit (the
VR eye copy) - for compute, clear, copy and colour-output writes; the stage passes' clear from UNDEFINED chains on
through their colour-output dependency (the dependency arrays cannot carry it: render pass compatibility). **A new
reader in another stage must join that barrier.**

**TAA's resolved image under DLSS** is one copy too
(`taaFrameSlots()`; TAA itself keeps two: its history), ordered by its own barrier in `beginExternalWrite` ([Dlss.md](Dlss.md)).

### The BLAS builds share ONE scratch region

The largest build's, `AccelerationStructure::recordBuildBlas` and the
skinned rebuild: they run one after another with an AS-build barrier between each pair, which orders the scratch
too. A region per build summed the frame's builds (52 MB after the load's large batch, kept by the grow-only buffer).
