# DLSS (NVIDIA Streamline 2.14.1, "Post/DLSS" tweaks)

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

DLSS Super Resolution + DLAA (upscaling, anti-aliasing), the runtime-loaded Streamline DLLs, the NGX `InvalidParameter` traps, the
render resolution (render size against output size) and the viewport resize hold.

**Code:** `Code/RendererVK/Private/Util/Streamline.ixx` / `Code/RendererVK/Private/Util/Streamline.cpp` (`RendererVK:Streamline`), `Code/RendererVK/Private/Pipeline/DlssPipeline.ixx` / `Code/RendererVK/Private/Pipeline/DlssPipeline.cpp`,
`Assets/Shaders/PostProcess/dlss_mvec.cs.glsl`, `Renderer::recordDlssEvaluate`, `updateRenderExtent`, `applyRenderResolution`; tweaks
`DlssParams` ("Post/DLSS").

**See also:** [PostProcess.md](PostProcess.md) (motion vectors, TAA, motion blur, bloom, the composite).

## What it is

DLSS Super Resolution + DLAA, **desktop only; any mode but Off REPLACES TAA** (`taaActive()` = TAA on AND no
DLSS; `resolveActive()` = either). No frame generation / Reflex. On Linux the same `Streamline::` calls run on NVIDIA's
NGX SDK instead (Streamline is Windows-only): "DLSS through NGX" in [`Docs/Context/Linux/CONTEXT.md`](../Linux/CONTEXT.md).

The GPU profiler shows the mvec pass as "DLSS mvec" and the upscale as "DLSS". Cost (RTX 4090, DLAA
1920x1080): DLSS mvec ~0.03 ms, DLSS ~0.31 ms.

## Loading Streamline

* **Optional, never linked** (`RendererVK:Streamline`): `sl.interposer.dll` is signature-checked
  (`sl_security.h`, hence `wintrust` + `crypt32`) and `LoadLibrary`'d from the exe's folder; it loads
  `sl.common.dll`, `sl.dlss.dll` and the model `nvngx_dlss.dll` from there (the App POST_BUILD copy). No DLL,
  no NVIDIA GPU, VR, or any SL failure = the plain path, and `Streamline::dlssAvailable()` is false.
* **MANUAL HOOKING.** `Streamline::load()` runs BEFORE the instance (slInit needs to precede it), the
  instance / device take DLSS's extensions, 1.2/1.3 features and extra queues (`appendInstanceExtensions`,
  `appendDeviceExtensions`, `mergeDeviceFeatures`, `extraGraphicsQueues`; Device drops its
  `VK_EXT_buffer_device_address` - SL lists it next to the KHR one, and both at once is a validation error; the feature
  is core), `onDeviceCreated` calls `slSetVulkanInfo`.
* **While SL is loaded the five swapchain calls MUST go through its proxies**
  (`Streamline::createSwapchain / destroySwapchain / getSwapchainImages / acquireNextImage / queuePresent`,
  used by SwapChain and Framebuffers) - SL's per-frame `presentCommon` hangs off them. A new swapchain call
  site uses the wrappers too.
* `slShutdown` is in `Device::destroy`, before the device.
* No OTA: the shipped `nvngx_dlss.dll` is the model.
* `eUseFrameBasedResourceTagging` is REQUIRED: without it SL rejects `slSetTagForFrame`.
* `sl.common` always loads `NvLowLatencyVk.dll` (Reflex), so it ships too. Its warnings
  "Hook sl.common:Vulkan:CmdBindPipeline / CmdBindDescriptorSets / BeginCommandBuffer is NOT supported" are
  expected: they are command-buffer state-tracking hooks, which manual hooking does not use.
* **No SL log file** (`pathToLogsAndData` null, no `sl.log`): SL's messages reach the engine log through the log
  callback only - its ERRORS in every configuration, its warnings in Debug only (some repeat every frame). A failed
  `evaluateDlss` also logs the SL call that failed and its `sl::Result` (the first of a run of failures). "Verbose log
  (restart)" (saved) sets SL's verbose level, read once at slInit.

## Failures and NGX traps

* **NGX refuses a render or output size under 32 px** on either axis (the feature creation fails, 0xbad00005 =
  InvalidParameter: a collapsed editor panel, a startup frame), so `recordDlssEvaluate` skips such a frame QUIETLY
  (`Streamline::MIN_DLSS_SIZE`; the output keeps its last image), and `evaluateDlss` refuses one on both platforms. A
  success clears `m_dlssFailed`, so a later failure logs again.
* A failed evaluate is not tried again until the mode, preset, render size or output size changes: SL re-creates the
  NGX feature on every evaluate while it fails.
* **A lost device** (`SwapChain::waitForFrame` logs the VkResult, -4 = device lost: a GPU crash or a driver reset) fails
  every later SL call too, so a "DLSS evaluate failed" next to it is a symptom. `GFSDK_Aftermath_Lib.x64.dll` next to the
  exe makes the crash leave a dump (`Assets/Local/*.nv-gpudmp`, see Aftermath in [CONTEXT.md](CONTEXT.md)).
* **The OUTPUT must start at (0, 0)**: SL never sets NGX's `DLSS.Enable.Output.Subrects`, and NGX fails the
  evaluate (0xbad00005, "the output subrect base must be set to 0 ...") for any other output offset. So a viewport
  at the origin (the game) is written straight into TAA's resolved image; any other (the editor panel) goes to
  `DlssPipeline`'s swapchain-size output image at (0, 0), then one `copyImage` to the viewport's place (hence
  TRANSFER_DST on the resolved images, and the copy stage in `beginExternalWrite` / `endExternalWrite`). The
  INPUT sub-rects (colour, depth, motion vectors) are fine at any offset.
* **Two more NGX `InvalidParameter` traps** (both from the sl.dlss source):
  * SL describes a Vulkan image to NGX as a COLOR subresource unless an `sl::SubresourceRange` is chained to it, so the depth
    tag carries one (`Streamline::Image::aspect`);
  * SL creates the NGX feature at the optimal render size for the output size, so with DLSS active `m_renderRect`'s SIZE is
    `getDlssRenderSize(mode, viewport size)` (only its origin scales), never the rounded swapchain ratio, which could come out
    1 px larger than the feature.
* **A viewport that does not fit the swapchain skips the upscale** (the editor layout before it adapts to the
  window, e.g. on a command-line start). Everything else crops it, but DLSS cannot:
  the render rect clamps below the feature's dynamic range (NGX InvalidParameter), and **`slEvaluateFeature`
  still returns OK when NGX fails inside it**, so the output copy would run out of bounds: device lost.

## Render resolution

The render-size targets - SceneColor (colour, depth, motion), RTAO, the clouds, the
force interval target, the DLSS motion vectors - are `m_renderExtent` = the swapchain extent x
`m_renderScale` (the DLSS optimal size for the whole swapchain; 1 for Off / DLAA). The scene draws through
`m_renderRect` = `m_viewportRect` x the same scale, and **the UBO's `u_screenSize` / `u_viewportRect` are the
render target and the render rect**, so every scene / screen-space shader works unchanged.

Everything after the resolve - TAA's resolved image (the DLSS output), motion blur, eye adaptation, bloom, composite -
stays at the swapchain extent and `m_viewportRect` (the CPU passes it; nothing post reads the UBO rect
except the motion blur, which is off while upscaling). The jitter is one RENDER pixel. The projection
aspect and `m_mipPixelScale` stay on the output viewport.

**A new render-size image joins `recreateRenderTargets()`; a new scene pass sizes from `renderExtent()` / `m_renderRect`, never the
swapchain.**

### Mode changes

* **The renderer never reads the "Mode" tweak live**: `m_dlssMode` is the APPLIED mode, set only in
  `updateRenderExtent` with the sizes it implies. The UI writes the tweak a frame or more before its `onChange`
  runs; reading it live renders one frame with the new mode and the old sizes (NGX creates the feature at the new
  optimal size, the input is bigger: 0xbad00005) or, from Off, executes the never-recorded DLSS secondary
  (device lost, black screen).
* **Mode change** ("Mode" tweak): GPU idle + `applyRenderResolution()` - the targets re-created only when the
  size changes, the DLSS history reset, the scene texture sampler's LOD bias = log2(render / output) ("Mip
  bias"; the static-mesh sampler only: materials + terrain; decals keep 0).
* **ONE resolved image under DLSS** (`taaFrameSlots()`: TAA keeps one per frame in flight as its history; DLSS keeps
  its own). `beginExternalWrite`'s barrier orders the next frame's write after this frame's eye adaptation and composite
  reads. Turning DLSS on or off re-creates the resolved images in `applyRenderResolution`.

### Viewport and window resizes apply on RELEASE

`setResizeHold`, App's resize hold: while a window-border or ImGui-splitter drag holds
the left mouse button, the viewport rect and the window size stay the last ones, and an out-of-date swapchain skips
the frame (`m_swapchainStale`) instead of rebuilding; the one rebuild runs when the hold ends (that frame is skipped
too: its UBO was built for the old size). A rebuild per frame of the drag would recreate the DLSS feature every frame.

## Per frame (`recordDlssEvaluate`)

In the primary, where TAA would run:

1. the cached `DlssPipeline` secondary (`dlss_mvec.cs.glsl`: full motion vectors - the motion target has object motion only, so a
   w = 0 pixel reprojects through the camera from its depth, RG16F render px, current -> previous, unjittered; plus
   the ocean bias mask below);
2. `TaaPipeline::beginExternalWrite`;
3. `Streamline::evaluateDlss` (options only on a change, a frame token, the
   constants, the four tags `eValidUntilEvaluate`, `slEvaluateFeature` into the primary);
4. `endExternalWrite`.

Auto exposure is on: the engine's exposure is computed after the upscale. No command buffer state to restore:
every pass after it is a secondary.

* **Jitter sign**: DLSS gets the engine's NDC jitter in render pixels with y down: (+x, -y) x size / 2.
  The UE convention (-x, +y) wobbles and softens the image (A/B on screen).
* **The ocean** (no motion vectors: dual-source blend) gets TAA's ocean feedback cap as DLSS's
  **bias-current-colour mask** (`kBufferTypeBiasCurrentColorHint`: lerp(history, current, bias)): the mvec pass
  also writes an R16F mask (NOT R8_UNORM: SL's Vulkan format table has no entry for it and logs "Cannot have
  undefined format" - a new tagged format must be in `sl.chi` `Vulkan::getFormat`), "Ocean current bias" (0.8 = TAA's 0.2
  history weight) on TAA's ocean flag pixels (scene colour alpha < 0.004, depth > 0), 0 elsewhere. It reads the scene colour
  (only where depth > 0: the sky is never ocean), so it runs after the colour's barrier to the resolve.
* **Preset default M** (`Post/DLSS/Preset`; sl_dlss.h: L / M are the newer models with less ghosting, M near K's
  cost). DLAA's own default, K, smears the trees' alpha-tested foliage under camera rotation; L and M do not.
  A far-tree bias in the ocean mask was tried for it and removed: it did not help.

## DLSS and motion blur

* Not while upscaling: **motion blur** (`motionBlurEnabled()`: its velocity and gather assume one resolution).
* **Under DLAA the mvec pass writes the motion blur velocity + sub-tiles** (the side product TAA writes;
  `motion_blur_tiles` runs only with no resolve at all: `velocityPass = !resolveActive()`). The sub-tile grid
  starts at pixel 0, so with the blur on the pass dispatches the WHOLE target (`pc.base` = 0, as TAA), otherwise
  only the render rect. Its opening barrier's source stages include the fragment stage (the composite's gather).
