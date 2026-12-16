# RendererVK

> Library documentation for `Code/RendererVK`.
> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

The Vulkan renderer: everything that is drawn, ray traced or simulated on the GPU. This file holds the rules for the whole
library, **the index of the topic files**, GPU crash dumps, screenshots, the editor previews and VR. Links Animation, File and
Threading (+ vulkan, glslang PRIVATE). **Minimum spec RTX 2000.**

**Code:** `Code/RendererVK/Public/` (the API: `Code/RendererVK/Public/Renderer.ixx`, `Code/RendererVK/Public/ObjectContainer.ixx`, the resource handles),
`Code/RendererVK/Private/`, `Assets/Shaders/`; where each file is: [SourceLayout.md](SourceLayout.md).

## Rules for the whole library

* **Read the topic file of every feature you touch BEFORE changing it.**
* **Device Generated Commands for everything.**
* **Reversed-Z main view** (near = 1, far = 0). Shadow maps stay standard; fullscreen passes disable
  the depth test.
* `NUM_FRAMES_IN_FLIGHT` = 2.
* `Renderer::isInitialized()` is false in headless server mode — the global exists (static init_seg)
  but `initialize` never ran. **Anything that may run headless and would touch GPU or mapped state
  must gate on it.**
* **There is no depth prepass and no normal target**; a pipeline that draws into scene colour after the opaque stages sets
  `colorWriteAlpha = false` ([Frame.md](Frame.md)).
* **Nothing writes a slot's per-frame buffers before `waitFrameSlot`**, and nothing touches renderer frame state between the
  begin-frame job's kick and join ([Frame.md](Frame.md)).
* **Call `setHaveToRecordCommandBuffers()` after invalidating changes** ([Frame.md](Frame.md)).
* **Every graphics-queue call goes through Device's queue mutex** ([GpuUploads.md](GpuUploads.md)).
* **No `.ixx` imports Settings**; a new Vulkan object gets a debug name ([SourceLayout.md](SourceLayout.md)).
* **The CPU guarantees valid UBO values, shaders do not re-guard them** ([FrameUbo.md](FrameUbo.md)).

## The documentation files: to change X, read Y

### The frame and the library's machinery

| To change | Read |
|---|---|
| Frame pacing (FPS limit, vsync), the frame slot fence, the begin-frame job, the cull view, **the order of the GPU passes**, scene stages, recording vs submitting, barriers, async overlap | [Frame.md](Frame.md) |
| Uploads from the CPU: `StagingManager`, `uploadShared`, the graphics-queue mutex, ReBAR per-frame buffers, `MeshDataManager` growth and memory tags, `BufferHold` | [GpuUploads.md](GpuUploads.md) |
| Where a class or file is (`Objects/`, `Pipeline/`, `Data/`), the public API split, `self()`, resource handles, no `.ixx` imports Settings, debug names and Nsight labels | [SourceLayout.md](SourceLayout.md) |
| **The frame UBO (generated GLSL), the tweak locks that bake it into the shaders**, push blocks | [FrameUbo.md](FrameUbo.md) |
| Shader folders, includes, compile, the SPIR-V cache, shared structs, the lit core's defines, `discard`, debug overlays | [Shaders.md](Shaders.md) |
| **Register counts**: how to measure them (pipeline statistics), the current registers / spill of every shader, the peaks, the rules | [RegisterCounts.md](RegisterCounts.md) |
| A shader's speed: measured rules for hoisted work, interpolants, PCSS, ray marches, the atmosphere march, how to stub | [ShaderCost.md](ShaderCost.md) |
| **Half floats (fp16)**: the rules, what is half and what stays fp32 | [HalfFloats.md](HalfFloats.md) |

### The scene: instances, meshes, trees

| To change | Read |
|---|---|
| The per-frame instance flow (`renderNode`), scene objects, single meshes (`RenderMesh`), materials and textures, per-entity tint, emissive, the sky draw | [Scene.md](Scene.md) |
| Placed trees, bushes and world rocks on the GPU: world tree records, the baked tree set (`TreeRecordPool`, `RenderTreeSet`), its RT range | [TreeRecords.md](TreeRecords.md) |
| Near trees' materials and foliage shading: leaf look, transmission, leaf self-shadow, RTAO on trees, distance fade | [TreeShading.md](TreeShading.md) |
| Tree shadows: the shadow billboard, voxel shadow casters, the far ring's casters, the trees' own shadow lookup | [TreeShadows.md](TreeShadows.md) |
| The trees' voxel tier (`LitTreeVoxel`: march + lighting passes, grid textures, voxel shading), the far voxel trees | [TreeVoxels.md](TreeVoxels.md) |
| The voxel trees' march: the screen rectangle, the ray, the loop, shading rate, noise, sway, its cost and what was tried | [TreeVoxelMarch.md](TreeVoxelMarch.md) |
| Texture mip streaming, mesh data streaming, mesh LODs | [Streaming.md](Streaming.md) |
| Draw-list compaction (`DrawCompactPipeline`), the DGC preprocess scratch, the buffers the shadow pass borrows | [DrawCompaction.md](DrawCompaction.md) |

### Light and air

| To change | Read |
|---|---|
| The scene focus, RTAO and normals from depth, the sun cycle (time of day / latitude), beam lights | [Lighting.md](Lighting.md) |
| The light grid: how local lights are culled into cells, its caps, distance LOD, heat view | [LightGrid.md](LightGrid.md) |
| Global illumination: the GI probes (grid, update schedule, temporal blend, visibility, light leaks), the TLAS build, GI debug views | [GI.md](GI.md) |
| What a shading pass reads for indirect light: the sky map, the irradiance volume, `giIrradiance`, the forward set's bindings | [GIVolume.md](GIVolume.md) |
| Long-range sun shadows (cascades, terrain march) and the cost of the shadow draw | [SunShadows.md](SunShadows.md) |
| The atmosphere (the march, humidity haze, multiple scattering), aerial perspective | [Atmosphere.md](Atmosphere.md) |
| Volumetric clouds: shell, layers, shape, noise, sky clouds, visible sky, defines | [Clouds.md](Clouds.md) |
| The cloud passes (march, temporal, apply), the clouds in the fog | [CloudPasses.md](CloudPasses.md) |
| The cloud shadow map, GI under cloud shadows | [CloudShadows.md](CloudShadows.md) |
| The cloud vortex (hurricane, tornado, eye light) | [CloudVortex.md](CloudVortex.md) |
| Smoke (`SmokePipeline`): the clipmap, sources and disturbers, the simulation, the march, its sun shadow, the debug source | [Smoke.md](Smoke.md) |
| The ground fog: the thickness map on the terrain, its step, its place in the march | [GroundFog.md](GroundFog.md) |

### Vegetation

| To change | Read |
|---|---|
| The vegetation overview, the canopy map, the wind, tree wind | [Vegetation.md](Vegetation.md) |
| Procedural grass: placement, patches, culling, geometry | [Grass.md](Grass.md) |
| Grass shading, its shadows, the far tier | [GrassShading.md](GrassShading.md) |
| The ground clutter and flower pipeline | [GroundClutter.md](GroundClutter.md) |
| The far-tree volume (`TreeVolumePipeline`): the polar volume, the tree floors, storage, the bake | [FarTrees.md](FarTrees.md) |
| The far-tree volume's march, light, apply, hand-over from the voxel trees | [FarTreeShading.md](FarTreeShading.md) |

### Ground, water, weather

| To change | Read |
|---|---|
| The terrain's draw and geometry: world-scale params, the terrain vertex, the height-field ray march, tessellation | [Terrain.md](Terrain.md) |
| The terrain's surface shading (splats, climate, beach, height blending, parallax), the rock / dead wood material | [TerrainMaterial.md](TerrainMaterial.md) |
| The tint of enemy and player land (the faction map) | [FactionMap.md](FactionMap.md) |
| The water surface: the ocean's rendering, its FFT simulation and spray, river and lake water | [WaterSurface.md](WaterSurface.md) |
| Terrain surface water (wetness, rain film, puddles, swash, wet ground), the rain occlusion map | [TerrainWetness.md](TerrainWetness.md) |
| The weather (precipitation, the air now, snow or rain at the camera), the snowpack (the CPU table, its GPU copy, where the snow shows), the snow depth | [Snow.md](Snow.md) |
| Snow tracks (`SnowDeformPipeline`: the deformation maps and their stamps) | [SnowTracks.md](SnowTracks.md) |
| The snow site map (`SnowSitePipeline`: the RT shelter, the class, the invalidation) | [SnowShelter.md](SnowShelter.md) |
| The objects' snow layer, the rock shell, the caps (`SnowCapPipeline`: the snow's volume on object tops) | [SnowObjects.md](SnowObjects.md) |
| The snow's look: relief, sun BRDF, glints, the melt into wetness | [SnowLook.md](SnowLook.md) |

### Post-processing

| To change | Read |
|---|---|
| Motion vectors, TAA bypass, motion blur, colour, bloom | [PostProcess.md](PostProcess.md) |
| DLSS (NVIDIA Streamline) | [Dlss.md](Dlss.md) |

## Features in short

* **Lights** culled through a world-space hash table into distance-scaled grids ([LightGrid.md](LightGrid.md)). `MAX_LIGHTS` is
  `USHRT_MAX - 1`.
* **GI** through scrolling clipmap radiance cascades (ray-traced probes).
* **RTAO**, **TAA**, **PCSS cascades**, **volumetric fog**, **volumetric clouds** (sandbox), **GPU compute skinning**,
  **motion vectors** (moving + skinned meshes; see "Motion vectors" in [PostProcess.md](PostProcess.md)).
* **"RT/RT Sun" replaces the PCSS cascades entirely** — the shadow cull and draw are skipped.

## GPU crash dumps (Nsight Aftermath)

Nsight Aftermath is NOT linked: `Util/Aftermath.ixx` (`RendererVK:Aftermath`) `LoadLibrary`s
`GFSDK_Aftermath_Lib.x64.dll` in `GpuCrashTracker::Initialize` and holds one function pointer per
entry point. **The DLL is optional** — when it is absent, App.exe runs with no GPU crash dumps and
the ShaderDatabase stays empty (`Aftermath::loaded()` gates every call). **Streamline / DLSS is optional the
same way** (`Util/Streamline.ixx`, see [Dlss.md](Dlss.md)).

* **`Renderer::initialize` calls it BEFORE the Vulkan device is created** (enabled after it, a device lost wrote
  no dump); a crash writes `Assets/Local/OctEngine-<pid>-<n>.nv-gpudmp` + its decoded `.json`.
* **The shaders in it are named:** every variant `Shader::GLSLtoSPV` compiles or loads from the SPIR-V cache registers its
  Aftermath hash with its cache file (`ShaderDatabase::registerVariant`; no SPIR-V kept in memory), so at a crash the decoder
  gets the SPIR-V back (with its debug source: source lines in the `.json`), the log prints
  `GpuCrashTracker: shader in the dump: <file>` (or which hash it asked for that is not registered), and EVERY registered
  variant is written as `Assets/Local/CrashShaders/<file>.<hash>.spv` (`ShaderDatabase::writeAllVariants`) - the search path
  for the dump in Nsight Graphics, with `Assets/Local` for the driver's `shader-*.nvdbg`.
* **The GLSL line needs "Renderer/GPU crash diagnostics (restart)"** (saved, off by default): the device is made with
  `VK_NV_device_diagnostics_config` (shader debug info + resource tracking - the dump then also says whether the faulting
  address was a freed resource); without it the driver writes no `.nvdbg` and every warp's "Shader mapping" is null.
* **One archive per crash** (`GpuCrashTracker::writeCrashArchive`): `Assets/Local/GpuCrash-OctEngine-<pid>-<n>.zip` (Linux
  `.tar.gz`, the system's `tar`) with the dump, its `.json`, the log so far (`.log`), the `.nvdbg` files and `CrashShaders` -
  the one file to send. Once the archive is written those loose files are removed (a failed `tar` keeps them).

## Screenshots

`Renderer::requestScreenshot(path)` (main thread; App's `--screenshot-after`): the NEXT `present()` writes the
swapchain image - scene and UI, exactly what is shown - as a PNG, before it presents it (after `vkQueuePresentKHR` the
image belongs to the presentation engine).

`captureScreenshot`: after the frame's submit, a one-shot command buffer on
the graphics queue (PRESENT_SRC -> TRANSFER_SRC, `copyImageToBuffer` into a host-visible buffer, back to PRESENT_SRC;
the barrier's first scope covers the frame's submission on the same queue), a queue idle, then BGRA -> RGBA with alpha
forced to 255 (the scene writes TAA flags there) and `ImageIO::writePngRgba8`. 8-bit RGBA / BGRA swapchains only.
It stalls that one frame. Independent of the window's focus or occlusion, unlike a screen grab.

## The editor previews (Entity Editor, Animation Editor)

`EntityPreviewPipeline` (Pipeline/) draws what an editor panel submits into an image of that panel's own
(`EntityPreviewFrame::target`, an `EPreviewTarget`), with NOTHING shared with the scene: no instance stream, no cull, no DGC, no
frame UBO, no lighting state. A studio light in `Shaders/Editor/entity_preview.fs.glsl`, a depth-tested grid in
`entity_preview_grid.*`.

* **The handoff** is the ImGui snapshot's, per target (`m_previews[target]`): `Renderer::submitEntityPreview` from the widget
  pass parks an `EntityPreviewFrame` (a swap, so its vectors keep a capacity), `updateImGuiTextures` promotes it on main, the next
  `recordCommandBuffers` records it. A frame with no submit (the panel is hidden) records nothing for that target.
* **The pipelines are created on the first submit, a target on its panel's first submit**, so a run that never opens a panel has
  no target for it (`isInitialized` gates the bindless callbacks). 2048 px RGBA8 + D32 per target.
* **One target per panel for both frame slots, at a fixed size.** Every use is on the graphics queue, so the render pass's
  external dependencies order it against the frame before; a resize of the panel never stalls, it draws a sub-rect (`renderArea`)
  and shows it through UVs. The `ImGui_ImplVulkan_AddTexture` id never changes, and `getEntityPreviewTexture(target)` publishes it
  only after the first record: until then the image is not in a readable layout.
* **Each target has its own descriptor sets and frame buffer**: two targets record into one command buffer, and rewriting a set
  another draw of the same buffer bound would need UPDATE_AFTER_BIND on every binding. The bindings: 0 materials, 1 the skinning
  influences (`MeshDataManager::getSkinningBuffer`), 2 the frame data (host-visible, per slot, grown on demand: `vec4[0]` = the
  camera, then the palette, 4 columns per bone), 3 the bindless textures (highest: variable count).
* **Recorded inline in the primary**, after the frame's other work and outside the instance gate (an empty world still previews),
  under the GPU scope "Entity preview" or "Animation preview".
* **Plain `drawIndexed` from the mega-buffers.** A static mesh names its `MeshInfo`, read at record time, so a streamed-out one
  draws nothing until it is back (`indexCount` 0; the promote step notes its use, and its textures', so it comes back). A skinned
  one draws its bind-pose source ranges, with no compute; `ObjectContainer::appendPreviewMeshes` resolves a node to these draws and
  creates nothing.
* **Skinning in the vertex shader**, for a skinned mesh with a `paletteOffset` into the frame's `palette` (the Animation Editor's
  pose): the push block's `flags.y` moves `gl_VertexIndex` (which holds the draw's vertexOffset) into the influence stream,
  `flags.z` is the palette base. No palette offset = the bind pose (the Entity Editor). The camera is in the frame data, not the
  push block: the block is at its 128-byte limit.
* **Reversed-Z, y flipped in the matrix**, for a plain positive-height viewport. Both faces draw: the fragment shader flips the
  normal to the viewer.

## VR

Two-phase init around Vulkan device creation (`OpenXRSession.ixx`, `Globals::openXR`); stereo is a 2-layer multiview swapchain.
**In VR the editor viewport sub-rect is ignored** (VR renders full-extent; `setViewportRect` returns at once).

`setFrameView` applies the rect — **`setViewportRect` is private, so rect changes only happen at frame
boundaries** — and the projection is built from its aspect.

`xrWaitFrame` owns VR pacing: the frame limit, the begin-frame job and the cull view each have a VR case in
[Frame.md](Frame.md).
