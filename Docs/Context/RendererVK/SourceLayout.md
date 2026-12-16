# RendererVK source layout, the public API split, debug names

> Part of the RendererVK documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

Where each class and file of the renderer is, how an API class splits into `Public/` and its `State` base, why no `.ixx`
imports Settings, and how Vulkan objects and passes get their names and labels for Nsight / RenderDoc.

**Code:** `Code/RendererVK/Public/`, `Code/RendererVK/Private/` (`Objects/`, `Pipeline/`, `Data/`, `Util/`).

**See also:** [Frame.md](Frame.md) (what the recording code does), [FrameUbo.md](FrameUbo.md) (`UboBlock`, `PushBlock`),
[GpuUploads.md](GpuUploads.md) (`StagingManager`, `MeshDataManager`), [Shaders.md](Shaders.md) (the GLSL side).

## Layout under `Private/`

| Directory | Contents |
|---|---|
| `Objects/` | Thin Vulkan wrappers: Device, SwapChain, Buffer, ComputePipeline / GraphicsPipeline, AccelerationStructure, SceneColor (colour + THE scene depth), ShadowMap, GpuProfiler, BakedWorldMap, Texture, Shader, `Code/RendererVK/Private/Objects/Allocator.ixx` (`GpuAllocator`), **VrEyeTargets** (the two per-eye LDR composite targets, re-created with the swapchain), ... |
| `Pipeline/` | One class per pass or feature: StaticMeshGraphics, GIProbe, RTAO, Taa, Dlss (its motion vectors), MotionBlur, Bloom, VolumetricFog, Cloud, Smoke (the smoke clipmap, its simulation and march, the ground fog; see [Smoke.md](Smoke.md)), EyeAdaptation, Composite, Skinning, DebugLine, BeamCard (the beams' glow as cards, see [Lighting.md](Lighting.md)), Particle, Decal, ForceField, OceanSimulation, TerrainWetness, LightGrid, Grass, Clutter, TreeVolume (the far-tree volume), TreeVoxelFar (the far voxel trees), RainOcclusion, SnowSite (the shelter map), SnowDeform (the tracks), SnowCap (the snow's volume on objects), IndirectCull, ShadowCull (both own a DrawCompact), ShadowMapGraphics, EntityPreview (the editor previews). **Each registers its own tweaks.** |
| `Data/` | The GPU-resident scene, carved out of the Renderer. Streaming and managers: MeshDataManager, TextureManager, TextureStreamer, MeshStreamer, StagingManager, ShaderDatabase, GpuCrashTracker (Aftermath, runtime-loaded, optional), TreeRecordPool (see [TreeRecords.md](TreeRecords.md)). Plus the registries below. |
| `Util/` | `VK`, `DDS`, `LightingUtils`, `glslang`, `stb_image`, `Aftermath` / `Streamline` (the runtime-loaded DLLs), `GridClaim` (the light/force hash grid's CPU side), `SlotTable` (`RecycledSlotTable<T>` — the lock-free deferred-recycle slot table every emitter/query registry uses) and `SlotAlloc` (the lock-free slot primitives: `SlotStack`, `PagedArray`, `SlotRangeAllocator`). |

### The registries in `Data/`

The Renderer owns them and delegates to them — each takes its frame-wide effects as callbacks (`onGpuIdle` before a buffer
is re-created, `onInvalidate` to re-record) and knows nothing about the device or the pipelines:

| Class | Holds |
|---|---|
| **`InstanceStream`** | THE per-frame push surface: the six mapped buffers `renderNode` writes into (transforms, pass masks, LOD bias, mesh instances, first instances, mesh count - the slots the draw-list compaction walks), one set per frame slot, the device-local PREVIOUS transforms + masks the motion vectors read (`recordPrevCopy`), plus the lock-free monotonic instance claim, the transform slot free list and the two capacity growths. **A claim past the capacity is never rolled back** — see the header. **BOTH growths run only in `checkFrameCapacities`, never mid-frame:** re-creating the node buffers after some nodes pushed drops their transforms / masks / biases for that frame (a whole-scene one-frame flicker). A node spawned past the node capacity is skipped by `renderNode` until then. |
| **`SharedTable<T>`** | An append-only device-local scene table with slot recycling and a CPU mirror: the mesh infos, the materials and the mesh instance offsets are three instances of it. Growth doubles, re-uploads the mirror and re-records. |
| **`SkinnedMeshRegistry`** | The skinning jobs + their parallel skinned-BLAS builds, the bone palette store, the per-container sources, and the spawn BUNDLES (parked in place on death, reused wholesale by the next spawn of the same container). |
| **`MeshLodRegistry`** | The LOD chains, the per-mesh chain mapping, the three GPU selection buffers and `IndexRangeFreeList`. The Renderer keeps only the RT-alias half of `addMeshLodGroup`, because aliases are AccelerationStructure state. |
| **`FrameSubmission`** | What the entity pass ADDS rather than draws: lights, fog volumes, decals, each a lock-free bump claim whose overflow is simply dropped. Also THE DISTURBERS (`Renderer::addDisturber`: the bodies that move through the air and the water) as a plain CPU list - present hands it to the smoke (its disturbers) and to the ocean simulation (the wake field's stamps), then empties it, so an add is valid at any time between two presents. It also owns the light grid's per-slot GPU scratch and **its between-frames job** (`buildLightGrid` at the kick, `applyLightGridGrowth` at the join), because the table entries are 4x the pipeline's grid capacity — the CPU claim table IS the GPU table — so both grow together (see [LightGrid.md](LightGrid.md)). |
| **`TerrainResources`** | What Procedural pushes in: the world params, the splat material set + its climate boxes, `TerrainTexTweaks` / `TerrainWetTweaks`, the CPU-baked height/water map every terrain-aware pass samples, and the fixed-tick **wetness state machine** (`advanceWetness`). `buildUboTerrain` stays in the Renderer and reads it. |
| **`ParticleState`** | The GPU particle system's CPU side: the emitter slot table (KILL flag drains through the sim before a slot recycles), this frame's spawn requests, the `"Particles"` tweaks, the weather volume's rain box (latched by present for the NEXT frame's begin-frame job) and the one-shot pool reset. |
| **`SnowPack`** | The snowpack table (temperature x catch), stepped in game time by `advanceWeather` (main, `kickBeginFrameJob`); present copies it into the slot's host-visible table (`uploadSnowTable`, `m_snowTables`), read by device address. See [Snow.md](Snow.md). |
| **`ForceFieldState`** | Params, the emitter + point-query slot registries (STABLE indices across the ~2-frame readback latency), this frame's bake chunk set, the shell-cull build, and **its between-frames job** (`buildGrid` / `applyGridGrowth`), mirroring `FrameSubmission`'s. |
| **`BindlessTextures`** | The two counts that are not the same (the fixed LAYOUT CAP baked into every pipeline layout vs the LIVE descriptor count the variable-count sets are allocated with), the streamer's pending slot writes, and the deferred free queue. The nine consumers (the static mesh and shadow draw sets, GI, RTAO, particles, decals, clutter, the editor previews, the snow site map) are reached through two callbacks the Renderer wires in `initBindlessTextures`. |
| **`RayTracingScene`** | Owns `AccelerationStructure` plus the CPU bookkeeping around it: the per-MeshInfo vertex counts (BLAS maxVertex) and skinned-output flags, the TLAS instance capacity, and **the one-time build watermark**. A static BLAS builds once, so `takeBuildList` scans forward from the watermark — which is exactly why a RE-STREAMED mesh and a RECYCLED slot below it must be queued explicitly, and why a skinned output region is never in the list at all. |

### The files directly in `Private/`

| File | Contents |
|---|---|
| `Code/RendererVK/Private/Layout.ixx` | `RendererVKLayout` — every GPU struct and `MAX_*` cap. The structs must stay in sync with `shared.inc.glsl`; the frame UBO is not here (registered: `Code/RendererVK/Private/UboBlock.ixx`). |
| `Code/RendererVK/Private/UboBlock.ixx` | `UboBlock`: the frame UBO's registered layout + bytes - every value one `add` / `addArray` line with its sources (tweaks = lockable, `UboLive`, `UboPresent`). |
| `Code/RendererVK/Private/UboDeclaration.cpp` | `buildUboDeclaration`: the UBO's GLSL text from the block's entries, each baked value as a `const`. |
| `Code/RendererVK/Private/PushBlock.ixx` / `Code/RendererVK/Private/PushBlock.cpp` | `PushBlock`: a registered push block (self-binding `PushValue` handles, lockable values, the generated `push.generated.glsl`), `PushData` (one dispatch's bytes). See "Push blocks" ([FrameUbo.md](FrameUbo.md)). |
| `Code/RendererVK/Private/RendererUboBake.cpp` | **The tweak locks**: `registerUboLocks`, `applyUboLocks` (bake / unbake / re-bake, then reload only the shaders whose text changes: `Shader::s_uboOnlyReload`). |
| `Code/RendererVK/Private/RenderParams.ixx` | `OceanParams` (pushed by Procedural every frame) and the GPU allocation report types. The renderer settings types (`SkyParams`, `FogParams`, `ParticleParams`, `ForceFieldParams`, `GiSettings`, LOD, RT, ...) are **`Settings.Render`**'s (`Code/Settings/`) and are NOT re-exported: an importer of RendererVK that touches their fields imports Settings itself. See "No `.ixx` imports Settings" below. |
| `Code/RendererVK/Private/RendererSettings.cpp` | The `RendererState` constructor (binds the settings reference members to `Globals::settings`), the small settings-reading members (`grassActive`, `taaActive`, `syncCloudDefines`, the setters, ...), the static_asserts Settings.Render cannot hold (it cannot import `:Layout`: `ForceFieldParams::teamColors` vs `MAX_FORCE_TEAMS`, `GrassParams::MAX_BLADES` vs `GRASS_MAX_BLADES`), and `Renderer::attachSettingsListeners`: every settings reaction (lit shader reload, full reload, re-record, render resolution, swapchain, GI grid / volume) as a `Tweak::onChange` listener, plus the hand-over of the baked state (debug modes, RT shadow flags, cloud defines). Called from `initialize()`, before `registerUboLocks`. |
| `Code/RendererVK/Private/RendererState.ixx` | `RendererState`: every data member and every private helper, all `protected`, plus the friends (ObjectContainer + ObjectContainerState, RenderNode, RenderMesh, AnimatorComponent, MeshStreamer, and every handle below). |
| `Code/RendererVK/Private/RenderNodeState.ixx` / `Code/RendererVK/Private/RenderMeshState.ixx` / `Code/RendererVK/Private/RenderMaterialState.ixx` / `Code/RendererVK/Private/RenderTextureState.ixx` / `Code/RendererVK/Private/RenderTreeSetState.ixx` / `Code/RendererVK/Private/RenderParticleEmitterState.ixx` / `Code/RendererVK/Private/RenderForceEmitterState.ixx` / `Code/RendererVK/Private/RenderForceQueryState.ixx` / `Code/RendererVK/Private/ObjectContainerState.ixx` | The other classes' state (and RenderNode's `TransformSlots` + `Globals::renderNodeTransforms`; ObjectContainer's load steps `initializeMeshes` / `Materials` / `Nodes`), all `protected`, plus their friends. |
| `Code/RendererVK/Private/RendererTypes.ixx` | `RendererTypes` (the API's value types, named `Renderer::X` outside: the terrain splat aliases, `GrassGroundChunk`, `ClutterMesh`; the tree piece types are `RenderTreeSet`'s). A base of `RendererState`, because the state and the helpers use the types too. `EValidation` / `EVr` (namespace scope, `initialize`'s) are in `Code/RendererVK/Public/Renderer.ixx`, opaque-declared in `Code/RendererVK/Private/RendererState.ixx`. |
| `Code/RendererVK/Private/OpenXRSession.ixx` | VR (`Globals::openXR`, implements `IVrSession`). |

### The `.cpp` files of `Renderer`

**Seven implementation units** (`RendererSettings.cpp` and `RendererUboBake.cpp` above, and those below) — they all say
`module RendererVK;`, so a member may move between them freely. An API member is defined `Renderer::x`, a state member
`RendererState::x`.

| File | Contents |
|---|---|
| `Code/RendererVK/Private/Renderer.cpp` | Construction and the frame loop. **`kickGridBuilds` / `joinGridBuilds`** are the between-frames window: two jobs on one counter (the light grid merge and the force compaction + grid build), each a one-line call into the object that owns that state, with the rare exact-fit growth applied at the join. Construction: `initialize()` runs `attachSettingsListeners` + `registerUboLocks` → `initDeviceAndSwapchain` → `initPipelines` → `initPerFrameResources` → `initSharedBuffers`; per frame `waitFrameSlot` → `setFrameView` → `beginFrame` (+ its job kick/join) → `present`. |
| `Code/RendererVK/Private/RendererUbo.cpp` | **The frame UBO**: `buildFrameUbo`, the `buildUbo*` frame-state steps (the views, the camera velocity, GI's one-frame flags, the cloud wind + shadow recentre, the sun cascades, the force bake box, the wetness tick, the grass cascade), `registerUboValues` (every value, live and lockable, by subject). Pure CPU math over the param blocks and the `Data/` registries — it records nothing and touches no device object. Runs wherever `beginFrame` runs; `m_views` keeps last frame's mvps (the reprojection). Compiled with `/bigobj` (RendererVK CMakeLists): one lambda per UBO value passes the COFF section limit in Debug. |
| `Code/RendererVK/Private/RendererScene.cpp` | The scene the outside owns, in two halves. **Residency**: container add/remove, `renderNode` (the push), the spawn-path entry points, the bindless descriptor upkeep, and the cross-cutting work a capacity growth needs (`onUniqueMeshCapacityGrown`). **Submission** (bottom of the file, mostly called from jobs): lights / fog volumes / decals and the bodies of the emitter + query handles, each a thin delegate into the `Data/` object that owns the contract. |
| `Code/RendererVK/Private/RendererTrees.cpp` | The tree instance sets and tree records (see [TreeRecords.md](TreeRecords.md)) and the far-tree volume's recording. |
| `Code/RendererVK/Private/RendererRecord.cpp` | Command-buffer recording: one `record*()` per pass, plus the primaries (desktop / VR / present). **`buildSceneStages()` is THE scene stage table** — name, gate, cached secondary and per-eye inline recorder for every stage inside the scene-colour pass. `recordSceneSecondaries`, `recordPrimaryDesktop` and `recordPrimaryVR` all drive off it, so a stage is added, re-ordered or re-gated in ONE place; a null `recordInline` means desktop only. |

## Layout under `Public/`

**The API files** (see "The public API split" below), beside `RendererVKModule.ixx` (the primary interface,
`export module RendererVK;`):

* `Renderer.ixx`, `RenderNode.ixx`, `RenderMesh.ixx` (+ `RenderMeshData`);
* `RenderMaterial.ixx` / `RenderTexture.ixx` (the material and texture handles);
* `RenderTreeSet.ixx` (a set of procedural tree pieces + its value types);
* `RenderParticleEmitter.ixx` / `RenderForceEmitter.ixx` / `RenderForceQuery.ixx` (the GPU emitter and query slots);
* `ObjectContainer.ixx` (+ `NodeSpawnIdx`, `ContainerMaterialOverrides` = `ObjectContainer::MaterialOverrides`);
* `EntityPreviewTypes.ixx` (what the editor previews submit, `EPreviewTarget`);
* `Light.ixx` (the light shapes: plain structs, no state of their own);
* `TreeRecords.ixx` (the world tree records' API types; the pool itself is `Data/TreeRecordPool`);
* `RendererVK.fwd.ixx`.

## The public API split

Every class used outside the library (`Renderer`, `RenderNode`, `RenderMesh`, `RenderMaterial`, `RenderTexture`,
`RenderTreeSet`, `RenderParticleEmitter`, `RenderForceEmitter`, `RenderForceQuery`, `ObjectContainer`) is split in two: an API
file in `Public/` that holds only the public members, and its base `<Class>State` in `Private/` with every data member and
private helper, all `protected` (single, non-virtual inheritance: the same layout and calls as one class, no vtable).

* A class keeps its partition name (`:RenderNode`), so no import changes; the state is a partition of its own
  (`:RenderNodeState`).
* Multi-line bodies of API members go below the class as `inline` definitions; the class holds declarations and
  one-line accessors.
* A friend goes on the State class (a friend of the base reaches its protected members through the derived object). **A State
  partition declares every class it friends before the friend line** (`export class RenderNode;`): `RendererVK.fwd` declares
  `Renderer`, `ObjectContainer` and `RenderNode` in `extern "C++"`, and a friend line that first introduces the name made MSVC
  mangle one importer's `oc::vector<RenderNode>` against the unattached class (an LNK2019 on `VectorBase<RenderNode>`).

### The resource handles

`RenderMesh`, `RenderMaterial`, `RenderTexture`, `RenderTreeSet`, `RenderParticleEmitter`,
`RenderForceEmitter`, `RenderForceQuery` are move-only RAII: a static `create`, `isValid`, `destroy` (the destructor). Their
bodies call protected `RendererState` helpers through `Globals::rendererVK` (the State friends each handle), so the Renderer
API names none of them.

* Declaration order sets the destruction order (a tree set after its meshes, a derived material after its source), and **a
  global that holds handles must destruct before the renderer** (InitSeg.h: the Procedural systems, `OC_SEG_GPU_EFFECTS` for
  Particle's and Force's systems).
* The emitter and query handles are safe to create and destroy on a worker (lock-free slot tables).

### `RendererState` and `self()`

`Renderer.ixx` reads as the API at a glance; everything else is in its base `RendererState`. A `RendererState` helper cannot
call the API by itself (the base does not know the derived class), so **a helper calls an API member through `self()`**: `this`
as the `Renderer` (a `static_cast`, defined in Renderer.cpp; `Renderer` is `final` and the only derived class), e.g.
`self().sceneFocusOrCamera()`. Members stay plain `m_x`. Tried C++23 deducing `this` (`this Renderer& self`) instead,
dropped because every member access in such a function must be `self.m_x` and every caller needs a `Renderer` too. A
class that friends the renderer friends `Renderer` (for an API body), `RendererState` (for a helper), or both.

## No `.ixx` imports Settings

**A RendererVK interface (`.ixx`) imports `Settings.fwd`, NEVER `Settings` / `Settings.<Domain>`** (`Settings.Tweaks` is
allowed: it holds no defaults). Every `.cpp` here is `module RendererVK;`, which imports the whole RendererVK interface,
so one `.ixx` on that import graph that imports Settings makes a settings DEFAULT change rebuild the whole library. With
the rule, only the `.cpp` files that `import Settings;` rebuild. So, in an interface:

* a settings type is named only as a reference, a pointer or a parameter (`Settings.fwd` lists them);
* a reference member to `Globals::settings.x` is bound in the class's constructor in a `.cpp` (`RendererState`,
  `MeshStreamer`, `TextureStreamer`);
* a body that reads a settings field or `Globals::settings` goes to a `.cpp` (`grassActive`, `isEnabled`, ...);
* a COPY of a settings struct is an `oc::unique_ptr` made in the constructor (`ForceFieldState::m_params`,
  `TreeVolumePipeline::m_bakedSettings` / `BakeJob::settings`), or a local struct of the fields it needs
  (`LightGridComputePipeline::LodParams`).

A `.cpp` that reads settings fields adds `import Settings;` itself (nothing leaks it through the partitions any more).

## Debug names and labels (Nsight / RenderDoc)

`VK_EXT_debug_utils` is enabled in EVERY build when the loader offers it (`Instance::isDebugUtilsEnabled`),
not only with validation — the validation messenger stays validation-only.

### Object names

* **`Globals::device.setDebugName(handle, name)`** names any Vulkan-Hpp handle (the object type comes from
  `T::objectType`). Name an object where it is created (the call needs external sync on the object); the
  string is copied, so an `oc::format` temporary is fine. A no-op without the extension.
* **KEEP NAMES SHORT.** `setDebugName` caps a name at 63 characters and keeps the TAIL (a path keeps its
  file name). Put no defines or other decoration into a name.
* **Named automatically:** shader modules (the file path), pipelines + their layouts / set layouts /
  caches (`Shader::debugName`: the file name only; a graphics pipeline takes its FRAGMENT shader, or the
  vertex shader when it has none, extra variants add `#i`), every `GpuAllocator` image and buffer that
  passes a name, textures (their file path). Variants of one file with different defines share a name.
* **Named by the caller — the parameter is REQUIRED so the compiler finds every site:**
  `CommandBuffer::initialize(level, name)`, `DescriptorSet::initialize(layout, name, count)`,
  `ShadowMap::initialize(name, ...)`, `IndirectCommandsLayout::initialize(name, ...)`,
  `IndirectExecutionSet::initialize(pipeline, name)`. Views, samplers, framebuffers, render passes,
  fences and semaphores are named inline after their `create*`. **A new object gets a name the same way.**
* Not named: the OpenXR session's own command pool and clear buffer (raw C API, no `:Device` import).

### The VRAM view (`GpuAllocator`)

**The same name is the VRAM view's box.** `GpuAllocator` keeps a registry of every live allocation
(a vector under a mutex; each allocation's VMA `pUserData` holds its index, swap-remove on destroy).
Each entry keeps a `GpuAllocationInfo` (`:RenderParams`) with the create-time fields — image extent /
mips / layers / samples / format / usage, buffer size / usage (read from the maintenance5
`VkBufferUsageFlags2CreateInfo` in the pNext chain) — and the visit adds the VMA side (size, block
size, dedicated, memory type flags, mapped).

`Renderer::forEachGpuAllocation` visits it for the UI Memory panel's VRAM metric, which splits the
name into a path (`/` or `\`, else `.`). **An unnamed allocation shows as `<unnamed>`**, so pass a
name. The mesh pools report one entry per asset (the memory tags in [GpuUploads.md](GpuUploads.md)).

The class is `GpuAllocator`, NOT `Allocator`: Core exports a global `Allocator` class too, and a
TU that imports both resolves to the wrong one.

### Command labels

* **Command labels = the `GpuProfiler` scopes.** `beginScope` / `endScope` also emit
  `vkCmdBegin/EndDebugUtilsLabelEXT` (`Device::beginDebugLabel`), BEFORE their early-outs, so the pair
  holds even when timestamps are off. A new profiled pass is therefore a Nsight marker range for free.
* **The static meshes' draw groups** take plain labels (no `GpuProfiler` scope: its timestamp queries are per
  frame, and those secondaries are cached) with **"Renderer/Label static mesh draws"** (off; a change re-records).
  `StaticMeshGraphicsPipeline::record` opens, per phase: in "Static meshes" - "Opaque set" (ONE generated-commands
  execute: lit, masked, unlit, the tree meshes, the rocks, the untessellated ground - they cannot be split),
  "Tessellated ground", "Grass", "Clutter", "Flowers"; in "Tree voxel march" - "Tree voxels", "Far voxel trees"; in
  "Static meshes late" - "Tree voxel lighting", "Terrain film", "Sky" and "Transparent set" (the ocean, the rivers).
  Each group records a bind and a draw; one that draws nothing that frame is a range with no workload.
* **Never record an EMPTY scope** (a begin and an end with no command between them): Nsight's GPU Trace times a
  zero-length range at the NEXT workload, and when that is the first command inside a render pass begun with
  SECONDARY_COMMAND_BUFFERS contents (the force interval pass, a scene stage), its vkCmdWriteTimestamp is illegal -
  `VUID-vkCmdWriteTimestamp-commandBuffer-recording`, under Nsight only. Gate the scope with the work, not the work
  inside the scope (e.g. "Far tree bake" opens only when `TreeVolumePipeline::updateBake` reports a running bake).
* **Nsight 2026.3.1 GPU Trace: turn OFF "multi-pass metrics"** in the capture settings. With it on,
  opening a capture that holds these labels crashes Nsight (heap corruption in its "Per Shader Warp
  Occupancy" code) for every labelled range that does not start at the beginning of the primary. The
  label structure is valid; the object names and the shader debug info were each ruled out as the
  trigger.
