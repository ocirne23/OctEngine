# The frame: pacing, begin-frame job, frame order, recording

> Part of the RendererVK documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

How one frame runs: the FPS limit / vsync pacing, the frame slot fence, the begin-frame job and the cull view, **the order of
all GPU passes**, the scene stages and their depth rule, what is recorded when, the two submits, barriers and overlap.

**Code:** `Code/RendererVK/Private/Renderer.cpp` (the frame loop), `Code/RendererVK/Private/RendererRecord.cpp` (recording, `buildSceneStages`),
`Code/RendererVK/Private/Objects/SceneColor.ixx`, `Code/RendererVK/Private/Objects/SwapChain.ixx`; pacing in `Code/Core/` (`Core.Time`), "Time" tweaks.

**See also:** [GpuUploads.md](GpuUploads.md) (staging, the queue mutex, ReBAR buffers), [FrameUbo.md](FrameUbo.md) (the
frame UBO), [SourceLayout.md](SourceLayout.md) (files, debug labels), [App](../App/CONTEXT.md) (the CPU frame loop table).

## Frame pacing

`Core.Time` owns all of it; the "Time" tweaks are registered by `Settings::registerTime` (`TimeSettings`).
**`beginFrame(windowFocused, vr, vsync, displayRefreshHz, pumpWindow, waitFence)`** — ONE call at the
loop top does the fence wait, the frame-rate limit, the event-pump kick and the next frame's clock.

The fence goes through a function pointer main passes (`Renderer::waitFrameSlot`), **because Core
cannot see the renderer.**

### The limit

Waits until the desired end — last frame start + 1/target, where target is `Max FPS` (0 = uncapped),
or `Inactive max FPS` (30) when unfocused, further capped by `Time::setFpsCeiling` (main sets 60 while a
menu is up). **Never in VR: `xrWaitFrame` owns pacing.**

It sleeps in 1 ms steps while more than `Busy-wait window (ms)` (2.5) remains — **real milliseconds
thanks to the window thread's `timeBeginPeriod(1)`** — then spins the last stretch.

### `Stable frame time` (on)

**When it waited, the frame's END is ATTRIBUTED as the desired end, not the clock after the wait.**
The OS's post-target lateness is charged to the NEXT frame as processing time, **which keeps the delta
flat instead of jittering with scheduler tails.** An already-late frame ends now.

### Uncapped + vsync

With `Max FPS` 0 and FIFO present, **every frame lands on a whole number of refresh periods BY
CONSTRUCTION — only the CPU's view of it jitters**, because the throttle lands either in the loop-top
fence or in the end-of-frame acquire. (Loop-top intervals read like 4/8 ms around a 6 ms period, so a
tolerance-gated snap rejects most frames.)

So the start is QUANTIZED to the nearest whole number of periods (a dropped frame = 2), using
the display's reported refresh (`Window::getDisplayRefreshHz`) or the measured period EMA when the
platform reports none. **Rounding against the real clock every frame bounds the drift to half a
period.** Without vsync the intervals are arbitrary and the raw clock stands.

**A frame that rounds to ZERO periods (under half a period since the last start) keeps the raw
clock**, and the limiter never waits more than one period. Such a present did NOT throttle (an occluded
window, a refresh-rate mismatch); snapping it forward advances the attributed clock a period per frame,
until the limiter sleeps the whole lead out at once (it reads as a deadlock).

### The pump kick

`Window::requestPump()` fires `Input pump lead (ms)` (2.0) BEFORE the frame starts, so the window thread pumps
while main still waits.

* **CAPPED:** the end is exact, so the limiter kicks inside its own wait.
* **UNCAPPED:** the fence decides, so the kick targets **the EARLIEST plausible unblock** — the raw
  last start plus a decayed running MINIMUM of the raw interval. *Under FIFO the CPU unblocks early on
  alternate frames, and a mean-based prediction kicks too late on those.* The fence is waited
  (bounded) until a lead before that, then kicked, then waited out.

### VSync is a runtime tweak

`Time/VSync` is `Globals::settings.renderer.vsync` (registered by `Settings::registerRenderer`). **Present mode FIFO
vs Immediate is swapchain creation state**, so the Renderer's listener runs `recreateSwapchain()` (device idle +
re-init), guarded on `m_initialized` **because a saved or override value fires `onChange` at
registration, before the swapchain exists.**

`--no-vsync` is just `setOverride("Time/VSync=0")` — pinned for the run.

## The frame slot fence

`waitFrameSlot(timeoutNs = UINT64_MAX)` blocks until this frame slot's previous GPU submission has
retired. **It is the vsync/GPU throttle of the whole loop.**

* Returns true once signaled or already waited this frame; false only on a bounded timeout. **Timeout
  0 is a marker-free STATUS POLL** that still claims the slot when signaled. A device error recreates
  the swapchain and reports signaled. Idempotent within a frame.
* **Called FIRST THING in the loop, through `Time::beginFrame`** — before the "main loop" profiler
  scope opens and before input is sampled. So the vsync/GPU stall shows as its own top-level
  "Frame wait" (the main-loop scope measures only real work), and **input → sim → present stays
  tight** (a wait between input sampling and the sim makes the input a frame stale).
* **NOTHING may write a slot's host-visible per-frame buffers before it** — renderNode instance
  memcpys, LOD redirects, sparse transforms. **Torn slot data shows as one-frame LOD flashes** (the
  cull's buckets overflow into neighbouring meshes' draw ranges). `beginFrame` asserts it ran (and
  waits anyway); `present()` re-arms it when the slot advances.

## Begin frame as a job

`setFrameView(camera, viewportRect)` (below) stores the camera and rect in members (the job outlives the
caller's stack); `kickBeginFrameJob()` then submits ONE High `"Begin frame job"`, and `joinBeginFrameJob()`
waits for it.

* main.cpp kicks right after `setFrameView` and the spatial index's update kick, BEFORE `physics.update`, and
  joins after the physics step, `audio.update` and `navSystem.update`
  (`Code/App/main.cpp`).
* `kickBeginFrameJob` first runs `applyUboLocks` on main (see [FrameUbo.md](FrameUbo.md)).
* **Legal because the window is renderer-QUIESCENT**: tweak `onChange` is flushed at the top of the
  frame, force and terrain param setters run after `world.update`, and the streamers' Vulkan work
  happens in `present` on main. Also because `StagingManager` is thread-safe with every graphics-queue
  call behind Device's queue mutex ([GpuUploads.md](GpuUploads.md)).
* **`beginFrame` is the SERIAL-OWNER of the render chain — ONE call in flight.** Nothing may touch
  renderer frame state between kick and join, and its outputs — counter resets, `m_cameraPos`,
  `m_mipPixelScale`, `m_centerViewProj`, `m_sunCascadeViewProj`, the frame UBO — **are valid only after
  the join.**
* **VR:** the kick only DEFERS; `joinBeginFrameJob` then runs `beginFrame` synchronously on main,
  **because `xrWaitFrame` owns VR pacing and would pin a worker.** The OpenXR poll, the XR begin frame
  and the head pose all live inside it (`applyVrHeadPose`).

### The cull view

`setFrameView(camera, viewportRect)` publishes the frame's view and returns the spatial cull's `CullView`
BEFORE `beginFrame`. It applies the viewport rect first (`setViewportRect`, before any projection is built
from its aspect).

* **Desktop** — **the exact frustum `beginFrame` will build**, because the camera and viewport are final by
  then and **TAA jitter is never baked into the mvp.** It is bit-identical by construction: both go through
  `computeCenterViewProj`, **the ONE place the centre view-projection is built**, and `m_centerViewProj` is
  published early.
* **VR** — LAST frame's head view (`m_lastCullCamera`), since the head pose only exists after `xrWaitFrame`
  inside `beginFrame`. **One frame of cull latency, absorbed by the culling margin and near-ball slack**, and
  the first VR frame's view is invalid, so culling is skipped that frame.

## Frame order

Desktop, as recorded by `recordCommandBuffers` (`recordPrimaryPreScene` + `recordPrimaryDesktop`) and
`recordPresentCommandBuffer`:

```
GPU Frame
  Ground fog                               (while the ground fog is active: its thickness map's step; see GroundFog.md)
  Smoke sim                                (while the smoke clipmap exists and its boxes moved or the sim clock runs: the scroll + one step; it reads the ground fog's map)
  Smoke shadow                             (while the smoke clipmap or the ground fog casts one: the sun optical-depth volume, both cascades)
  Skinning → Ocean sim (+ the wake field's step: the bodies in the water; + its spray step: particle spawn requests)
    → Far tree shadows                     (the far ring's trees as shadow-billboard casters - cull, prefix, scatter; off: emptied; TreeShadows.md)
    → Shadow cull → Shadow draw            (all three skipped under RT sun shadow; FIRST: they borrow the main cull's buffers, see DrawCompaction.md)
    → Indirect cull (+ the previous-transform copy, see "Motion vectors") → Light grid → Force compute
    → Terrain wetness                      (tick frames only)
    → Grass cull                           (desktop; off: the draw count is cleared instead; see Grass.md)
    → Clutter cull                         (desktop: cull + bucket prefix + sort; off: its draws are emptied; see GroundClutter.md)
    → Far voxel trees                      (desktop: the far record chunks' trees as voxel trees - cull, prefix, scatter; off: emptied; TreeVoxels.md)
    → Grass near shadow                    (desktop, its own 2048 map; after the grass and clutter culls)
    → Cloud shadow                         (the cloud shadow map: one tile of each cascade's next snapshot; see CloudShadows.md)
    → Cloud sky                            (the clouds of the GI sky map, before GI bakes it)
    → GI                                   (BLAS builds + THIS frame's TLAS, then the probe trace)
    → Rain occlusion                       (ray query on that TLAS; only while a weather volume requested the map; see Particle)
    → Particle sim                         (after the TLAS: it reads this frame's rain map)
    → Volumetric fog
    → Scene opaque                         (WRITES the scene depth, then parks it read-only; the voxel march pass is inside it)
    → Far tree bake                        (only while a bake runs; see FarTrees.md)
    → Post-scene compute                   (RTAO + cloud march + far-tree march + smoke march, phase by phase; reads this frame's depth; see below.
                                            The smoke march: desktop, while the smoke clipmap exists or the ground fog is active; see Smoke.md)
    → Force intervals → Force union march  (own render passes in the primary around cached draw secondaries, half-res, gated on the force enable; see Force)
    → Scene forward → TAA | DLSS (mvec pass + the upscale, see Dlss.md)
    → Motion blur (desktop, "Post/Motion blur": tile max only; the composite gathers)
    → Eye adaptation (+ bloom level 0)
    → Bloom (desktop, "Post/Bloom": the down/up chain; the composite mixes it in)
  Composite + UI                           (CB.present, see "Recording vs submitting")
```

RTAO's result is read by the NEXT frame's forward pass. The features' own docs: "Motion vectors" in
[PostProcess.md](PostProcess.md), [Dlss.md](Dlss.md), procedural grass in [Grass.md](Grass.md), ground clutter in
[GroundClutter.md](GroundClutter.md), the far-tree volume in [FarTrees.md](FarTrees.md), volumetric clouds in
[Clouds.md](Clouds.md) and [CloudShadows.md](CloudShadows.md), smoke in [Smoke.md](Smoke.md), the ground fog in
[GroundFog.md](GroundFog.md), the voxel trees in [TreeVoxels.md](TreeVoxels.md), the far tree shadow casters in
[TreeShadows.md](TreeShadows.md), the draw lists in
[DrawCompaction.md](DrawCompaction.md).

### There is no depth prepass / G-buffer

> Measured: a prepass cost about as much as the whole forward pass (both are geometry-bound) and
> its early-Z saved the forward pass ~10 %. **`SceneColor` owns THE scene depth**, and every
> screen-space reader samples that one image: RTAO, the force march, decals, particles, fog apply,
> TAA — and, as "last frame's depth" out of the OTHER frame slot, the forward pass's AO reprojection,
> the AO temporal pass and the particle collision.

* **The depth has exactly TWO layouts:** `DEPTH_STENCIL_ATTACHMENT` while the opaque stages write
  it, and `SCENE_DEPTH_SAMPLED_LAYOUT` (= `DEPTH_STENCIL_READ_ONLY`, SceneColor.ixx) the rest of the
  time — the layout of EVERY sampling descriptor and of the layered stages' read-only depth
  attachment, which is why those stages may sample the depth they test against. One barrier per
  frame and eye (`recordSceneOpaqueToSampled`, which also moves the motion target to
  SHADER_READ_ONLY); the first stage clears from `UNDEFINED`. A new depth reader uses that layout
  constant and runs after "Scene opaque".
* **The depth-writing stages have a SECOND colour attachment, the motion target** (see "Motion
  vectors" in [PostProcess.md](PostProcess.md)). Their passes are a separate render-pass family (`getOpaqueRenderPass`,
  `getOpaqueFramebuffer`; a stage variant with `depthReadOnly = false` is of it), so the layered
  stages and their pipelines never see it. **A pipeline drawn in the opaque group sets
  `GraphicsPipelineLayout::motionTarget`** (two blend states), and its secondary begins with
  `beginScenePassSecondary(frameIdx, cb, true)`.
* **Nothing reads a normal target.** Normals come from depth (`normalFromDepth`, see RTAO in [Lighting.md](Lighting.md)).
* **TAA's ocean flag is the scene colour's ALPHA:** `ocean.fs.glsl` writes 0, every other opaque
  surface its material alpha (> 0), and TAA reads `alpha < 0.004` on non-sky pixels. So nothing
  layered over the opaque scene may write alpha: `GraphicsPipelineLayout::colorWriteAlpha = false`
  on decals, debug lines, force shells / union / upsample, particles, the far-tree apply, cloud apply
  and fog apply, and `GraphicsPipeline` masks alpha on every BLENDED variant (a transparent mesh keeps
  the alpha of the opaque surface behind it). The exceptions are the Ocean and River variants
  (`dualSourceAlpha`): they blend their edge over the ground, so they composite the flag themselves (see
  "Terrain surface water" in [TerrainWetness.md](TerrainWetness.md)). **A new pipeline that draws into scene colour after
  the opaque stages sets `colorWriteAlpha = false`.**
* **The Sky variant does not write depth** (`depthWrite = false`): a sky pixel's depth stays at the
  cleared far plane, which is how every reader tells "sky". See THE SKY DRAW ([Scene.md](Scene.md)).

### The scene stages (render-pass instances)

The scene renders as **one render-pass INSTANCE per enabled stage** (separate secondaries, explicit
attachment barriers between instances — `sceneInstanceBarrier`, RendererRecord.cpp), in two groups:

```
Scene opaque   (depth WRITTEN):            Static meshes → [Tree voxel march] → Static meshes late → GI probe debug
Scene forward  (depth READ-ONLY + sampled): Decals → Debug lines → Far trees apply → Cloud apply → Fog apply → Smoke apply → Beam cards → Particles → Force shells → Force union blend
```

> The split exists so `GpuProfiler` can time each stage: timestamps must be written **outside** render
> passes, because multiview would replicate them and a SECONDARY_COMMAND_BUFFERS subpass admits no
> other primary commands. See Profiling in [Core](../Core/Profiling.md).

* **The volume composites (far trees, clouds, fog) blend `layer + scene x T` over every pixel**, and a drawn layer that
  writes no depth is part of "scene" there: drawn BEFORE them, a particle in front of the sky was dimmed by the cloud's
  transmittance. So the particles and the force fields draw after them, and the particles fog themselves
  ([Particle CONTEXT](../Particle/CONTEXT.md), "Fog").
* With the fog on, the fog apply composites the clouds and far trees itself; with the fog off and clouds on, the cloud
  apply composites the far trees.
* **"Tree voxel march" is NOT a scene stage**: a pass of its own (`SceneColor::getVoxelMarchRenderPass`: the scene depth
  + the voxel hit target, no colour, no motion), begun in the primary right after the "Static meshes" stage
  (`recordTreeVoxelMarchPass`; desktop: around a cached secondary, VR: inline per eye), every frame.
* **The static meshes' draws are three PHASES** (`StaticMeshGraphicsPipeline::RecordPhase`): Opaque = "Static meshes" (the
  opaque set, the tessellated ground, the grass, the clutter, the flowers), VoxelMarch = that pass (the trees' voxel tier:
  the march alone), Late = "Static meshes late" (the voxel lighting over the hit target, the terrain film, the sky, the
  transparent set). See "THE VOXEL TIER" in [TreeVoxels.md](TreeVoxels.md).
* `SceneColor::getStageRenderPass(first, last, depthReadOnly)`: the first instance
  clears, the last hands colour to TAA, and the depth is either written or a read-only attachment. All variants are
  compatible with the base pass (never begun; pipelines and secondaries are built against it) since only
  load/store ops and layouts differ (**the deps are verbatim — they are part of compatibility**), and
  one framebuffer serves them all.
* **The targets:** the colour, motion and voxel-hit targets are ONE copy for all frame slots (an instance built with
  `shareTargets` borrows the owner's images and views). The depth stays per slot, because the next frame reads it. The
  previous frame's readers (TAA, DLSS, eye adaptation, the composite, the VR copy) are ordered before this frame's first
  clear by the barrier in `RendererState::recordPrimaryPreScene`.
* **The GI probe debug impostors write depth** (`gl_FragDepth`, they
  sort among themselves), so they run in the opaque group; the AO trace and the decals then see them as
  geometry (debug only).
* **VR** records the same split inline per eye: static meshes → barrier → AO → clouds → one layered instance.
* **Line width.** Every pipeline that rasterizes lines — the debug-line pass (line topology) and the
  wireframe variants (`eLine` polygon mode) — is created with `lineWidth = LINE_WIDTH` (3 px, a
  constant in `Objects/GraphicsPipeline.cpp`). This needs the core `wideLines` device feature, enabled
  in `Objects/Device.cpp`; it is NOT an extension.

## Recording vs submitting

`recordCommandBuffers()` records the CACHED SECONDARIES, **only on invalidation frames**
(`setHaveToRecordCommandBuffers`). The primary is re-recorded every frame, **so enable toggles take
effect immediately.** **Call `setHaveToRecordCommandBuffers()` after invalidating changes.**

* **Indirect dispatches never re-record**: emitter, query and spawn changes for force and particles,
  and the skinning dispatch (CPU-written dims and job count per frame), so instances spawned later run without a
  re-record.
* **Texture frees never drain the GPU**: `present()` frees the queued slots (`BindlessTextures::processPendingFrees`;
  each slot's sets point at the fallback from their next record) and keeps the images until `NUM_FRAMES_IN_FLIGHT`
  frames later. A capacity growth's drain destroys them at once.
* **Bindless descriptor writes** for streamed textures happen first, before anything records against
  them — safe because `present()` waited this slot's fence (`waitFrameSlot`) and the arrays are
  UPDATE_AFTER_BIND. **The queue is any-thread** (`TextureStreamer::queueDescriptorWrite`, under its own mutex: the
  uploads run on jobs) and the drain TAKES a slot's list in one swap (`takePendingDescriptorWrites`) - a read, then a
  clear, lost every write a job queued between the two, and the slot kept a fallback or nothing (an MMU fault in the voxel
  trees' first frames on another PC). `TextureManager::m_textures` is reserved to the descriptor cap at the first upload
  (never reallocated under a reader); `getViewForDescriptor` / `getNumTextures` take its upload lock.
* The baked terrain-data cascades, the RTAO view and the TLAS are all UPDATE_AFTER_BIND too, rewritten
  only when this slot re-records or the underlying handle changed.

### Two batches per frame

`CB.primary` (`recordCommandBuffers`) holds ALL the frame's work but the
swapchain pass and is submitted BEFORE `acquireNextImage`, with no image wait and no fence; `CB.present`
(`recordPresentCommandBuffer`: the composite + ImGui render pass into the acquired image's framebuffer) is recorded
after the acquire and submitted through `SwapChain::submitCommandBuffer` - the only batch that waits `presentComplete`,
signalling `renderComplete` and the slot's fence (a fence signal covers every batch submitted before it on the queue).

**Why:** the driver starts a batch only once its wait semaphores signal, whatever the stage mask, and the image is
released only after the previous frame's present - with one primary, every GPU frame waited for that, VSync off too.

The composite reads the work batch's results through that batch's own barriers (a barrier's second scope reaches later
batches). The "GPU Frame" profiler scope opens in `CB.primary` and closes in `CB.present`. An acquire failure after
the work batch drains the queue (the slot does not advance).

## Barriers and overlap

A compute->compute barrier waits for ALL earlier compute work in the queue.

**The post-scene compute group** (`recordPostSceneCompute`: RTAO, the cloud march + temporal, the far-tree march, the smoke
march + temporal) records the four passes PHASE by phase (`RTAOPipeline::recordPhase`, `CloudPipeline::recordPhase`,
`TreeVolumePipeline::marchPrepare` / `recordMarchPhase`, `SmokePipeline::recordMarchPhase`; one cached secondary per
phase for RTAO and the clouds, the far trees and the smoke straight into the primary) with ONE barrier between phases -
their union - instead of each pass's own.

* GPU scope "Post-scene compute", with one child scope per PHASE ("Trace + marches", "Temporal passes", "Blur + upsample")
  and inside each one per PASS ("RTAO trace", "Cloud march", "Far trees march", "Smoke march", ...). In practice the passes
  of a phase still run one after the other (Nsight GPU Trace), so a pass's stamp is exact.
* "Renderer/Overlap compute" off: the same barriers around each pass alone, each in its own scope
  ("RTAO", "Cloud march", "Far trees", "Smoke march") - for per-pass timing.
* Barriers: **in** = the depth, the sky map, the cloud shadow, the TLAS, last frame's readers of this slot's images, the far
  march's restart clear; **mid** = a phase's storage writes to the next phase's reads; **out** = the results to the scene
  stages' applies (fragment) and next frame's history reads (compute).
* **Measured gain: ~0.01-0.02 ms**: those passes each fill the GPU, only their tails overlap.

**Tried and dropped:** the cloud shadow + sky recorded after the TLAS build (to run beside it) - no overlap in
practice; the TLAS built PREFER_FAST_BUILD - the build gets faster by as much as the traces get slower. Overlapping
BIG passes gains nothing here.

### Synchronization validation

`VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true` with `EValidation::ENABLED` in main.cpp. A
hazard is an error, so the callback's break stops the run - set `setBreakOnValidationLayerError(false)` to collect them
all. `StagingManager::updateNoLock` puts a copy -> copy barrier before a copy that overlaps the range written to its
buffer since the last one (a growth's whole-buffer re-upload vs a one-entry update in the same batch). The one known
remaining report is Streamline's own legacy `vkCmdPipelineBarrier` on the depth in the DLSS evaluate (a WAW against
the depth store) - not ours.

## The graphics-queue mutex and per-frame buffers

Every graphics-queue call goes through Device's queue mutex (`CommandBuffer::submitGraphics`, `SwapChain::present`,
`Device::graphicsQueueWaitIdle()`), never raw; a per-frame CPU -> GPU buffer lives in ReBAR. Both rules, the staging ring and
`present()`'s `BufferHold` are in [GpuUploads.md](GpuUploads.md).
