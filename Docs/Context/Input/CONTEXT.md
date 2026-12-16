# Input

The window thread and its event pump (`Core.Window`), how keyboard and mouse events reach the engine (the ImGui capture gate, the
listeners), the translate / rotate / scale gizmo, VR controller input, and the fly cameras.

**Code:** `Code/Input/Public/Input.ixx`, `Code/Input/Private/Input.cpp`,
`Code/Input/Private/GizmoController.cpp`, `VrInput`, `FreeFlyCameraController`,
`VRFreeFlyCameraController` in `Code/Input/Private/`; `Code/Core/Public/Window.ixx` and
`Code/Core/Private/Window.cpp`. Tweaks: `Editor`, `Editor/Gizmo`.

**See also:** [App's CONTEXT.md](../App/CONTEXT.md) (the testbed key bindings: `InputControls`, which lives in `Code/App/`),
[RendererVK's Frame.md](../RendererVK/Frame.md) (frame pacing), [UI's CONTEXT.md](../UI/CONTEXT.md) (viewport focus, the gizmo split).

> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

Links UI (+ openxr_loader PRIVATE). `Globals::input` drains events; `Globals::vrInput` reads OpenXR.

**The OS event pump is NOT here.** It lives on the window thread in `Core.Window`; this library
consumes what that thread buffered. Read the window-thread section first — everything else depends
on it.

## The window thread (`Core.Window`)

`Code/Core/Public/Window.ixx`.

### Why it exists

Win32 fixes an HWND's message queue to the thread that CREATES it — there is no transfer API — and
SDL3's "main thread" is whoever calls `SDL_Init(SDL_INIT_VIDEO)`. So `Window::initialize` spawns a
dedicated thread that initializes SDL, creates the window, and OWNS the message pump for the process
lifetime.

**WndProc dispatch — raw input, cursor, IME, and Windows' modal drag/resize loops (which would freeze
the engine) — never touches the engine's main thread.**

### Per frame

| Thread | Call |
|---|---|
| Engine main, inside `Time::beginFrame`, before the frame starts | `requestPump()` |
| Engine main, in `Input::update` | `waitPumpDone()`, then `lockEvents()` / `unlockEvents()` |

`lockEvents()` hands out the buffer directly and **does NOT drain** — the caller clears it before
unlocking.

### Between pumps it helps the job system

The window thread is NOT spinning on the OS queue. It runs queued window ops, then calls the
**idle-work hook** (`setIdleWork(work, wait, wake)`), which App wires to
`jobSystem.tryRunOneHighJob` / `externalHelperWait` / `wakeExternalHelper`
(`Code/App/main.cpp`).

> **High priority ONLY.** Normal and Low carry multi-second jobs — V3 terrain tiles, nav builds, the
> UI widget pass — and one of those would stall the next frame's pump behind it.

`work` and `wait` are installed through the op queue so they only ever run on the window thread;
`wake` is main-thread-only, called from `requestPump`, **so a pump request always interrupts the
nap.** The thread claims a reserved scheduler context through
`jobSystem.registerExternalHelper()`, which is what gives it `PerWorker::local()` and profiling.

### Marshalling (`runOnWindowThread`, the clipboard)

`runOnWindowThread(op, wait = false)` executes at the next pump.

> **`wait = true` is INIT-TIME ONLY** — the Vulkan surface creation, the ImGui SDL backend init, the
> external-helper registration. A wait can stall behind a helped job, so never call it per frame.
> `setTitle` is a queued async op, and so is `setRelativeMouseMode` (the co-op third-person mouse look; the App's
> `Session::updateCamera` sends only the edges).

**Clipboard writes go through here too** (the relay in `Renderer.cpp`, installed over the ImGui SDL backend's hooks, so
every `ImGui::SetClipboardText` is covered). A write sends a message to the clipboard's previous owner; when that is our
own window, a caller on any other thread waits for a pump that main cannot ask for while it waits, until Windows times
out after 5 s. A read before the pump gets the text in flight.

`servePump` SNAPS the served epoch to the observed request epoch: one serve can cover several queued
requests, and a `+1` would deadlock `waitPumpDone`.

**Accepted cross-thread SDL reads** (cached state, no dispatch): `getWindowSize`,
`SDL_GetKeyboardState`, `SDL_GetGlobalMouseState` (main's resize hold), and `ImGui_ImplSDL3_NewFrame`'s
cursor and capture calls, which run on main inside `UI::update`. SDL re-applies cursors on the window
thread through WM_SETCURSOR — verify drags that leave the window after touching this.

`getDisplayRefreshHz()` is queried on the window thread at creation and on display/mode-change
events; 0 = unknown. `Core.Time`'s stable-dt snap uses it as the exact vsync period instead of a
measured estimate.

### Pump timing

**Owned by `Core.Time::beginFrame`**, not by Input — see
[`Docs/Context/RendererVK/Frame.md`](../RendererVK/Frame.md) for the whole frame-pacing story.

The kick fires `Time/Input pump lead (ms)` (default 2.0) BEFORE the frame starts, so the window thread
pumps while main still waits and **the events are at most one lead old when sampled**.

* Pumping at wait-start is a whole vsync stale; pumping only after the wait puts the pump on the
  critical path.
* **CAPPED:** the frame end is exact, so the limiter kicks inside its own wait.
* **UNCAPPED:** the fence decides, so the kick targets the EARLIEST plausible unblock — the raw last
  start plus a **decayed running MINIMUM** of the raw interval. Under FIFO the CPU unblocks early on
  alternate frames, and a mean-based prediction kicks too late on those. The fence is waited
  (bounded) until a lead before that, then kicked, then waited out; an earlier fence signal just ends
  the slice and kicks now.

The window thread sets `timeBeginPeriod(1)` process-wide, so the limiter's `Sleep(1)` steps are real
milliseconds.

## `Input::update` — the gate and the dispatch

`Code/Input/Private/Input.cpp`. Runs on MAIN.

1. `waitPumpDone()` under a `"Input wait pump"` Wait scope — this waits out the rare case where the
   window thread is still mid-pump.
2. Dispatch straight out of the window's buffer, **held under its lock**: the window thread only
   appends mid-pump and the next pump is a whole frame away, so the hold is uncontended.
3. Every event goes to `ImGui_ImplSDL3_ProcessEvent` first, and a KEY_DOWN additionally to
   `ui.handleKeyEvent` — the DSL Script Editor's raw-key path, which ignores everything else.
4. The capture gate (below).
5. Window events fan out to the system listeners (focus gain / loss also set `isWindowHasFocus`); then a
   per-type switch drives the quit, mouse and keyboard listeners. **Key repeats are dropped**
   (`evt.key.repeat == 0`).

Profile scopes: `"Key dispatch"` and `"Mouse button dispatch"` — **a fat "Input" frame is almost
always a heavy one-shot handler** (F5 shader reload, F6 script recompile, the spawn/possess keys).

### The ImGui capture gate

**Keyboard** events (key and text) are dropped when ImGui wants the keyboard or text input, **or the
Script Editor is focused**, AND the viewport is not focused.

> The Script Editor handles raw key events itself rather than through a normal ImGui widget, so it
> never sets `WantCaptureKeyboard` / `WantTextInput` on its own. `isScriptEditorFocused()` is checked
> alongside those so typing a digit there — a vector literal's `1.0,2.0,3.0` — does not ALSO fire
> whatever global gameplay shortcut that key is bound to.

**Esc KEY_DOWN always reaches the listeners** unless a text field is being edited (ImGui's own
Esc-cancels-edit via `WantTextInput`) or the Script Editor is focused.

> With keyboard nav on, ANY focused ImGui window sets `WantCaptureKeyboard` — so the escape-menu
> overlay, focused while open, would otherwise eat the Esc that closes it.

**Mouse** events are dropped when `WantCaptureMouse` AND (the viewport is not focused OR the viewport
is GRABBED). **Exception: a left mouse-button UP always passes through while the viewport is
grabbed**, to prevent a stuck mouse.

What Esc does is the App session's escape-menu logic — see "The escape menu" in [App's Menu.md](../App/Menu.md).

## Listeners

`addMouseListener()` / `addKeyboardListener()` / `addSystemEventListener()` return **move-only RAII
handles** (`InputListenerHandle<T>`, `Code/Input/Private/InputDef.ixx`) that unregister in
their destructor. There is no manual remove API.

* Assign the callback slots through `->`. The listener object itself is owned by `Input` and is
  address-stable.
* **A handle must not outlive `Globals::input`** — a static-teardown holder needs init_seg ordering.
* Callbacks are `oc::function` slots: `MouseListener` (`onMouseMoved` / `onMouseWheelMoved` /
  `onMousePressed` / `onMouseReleased`), `KeyboardListener` (`onTextEditing` / `onTextInput` /
  `onKeyPressed` / `onKeyReleased`), `SystemEventListener` (`onWindowEvent` / `onQuit`). **The dispatch
  never calls `onTextEditing` / `onTextInput`** (text goes through ImGui). `JoystickListener` is a
  virtual-method interface the dispatch does not use.

**State queries:** `isKeyDown(scancode)` and `isKeyDownByName(name)` read SDL's keyboard state array
directly. `isWindowHasFocus` follows the window focus events; `isMouseInWindow` / `wantMouseGrab` /
`wantMouseVisible` / `isMouseCaptured` are flags the App and UI set (`setMouseCaptured` means a tool
such as the gizmo owns the left-drag).

## `GizmoController` — the translate / rotate / scale gizmo

`Code/Input/Private/GizmoController.ixx`. Implements `IGizmo`, declared by
`UI.Gizmo`.

**It lives in Input, not UI, because it needs mouse listeners and viewport focus** — main owns the
instance and hands it to the UI through the interface (`ui.setGizmo(&gizmo)`).

* **No mesh and no entity: it is drawn in SCREEN SPACE with ImGui**, into the background draw list clipped to the
  viewport (over the 3D view, under every ImGui window). `update()` runs inside the widget pass, so it can draw.
* Follows the Scene panel's selection at a **constant screen size**: one arm is "Editor/Gizmo/Size (px)" pixels at the
  origin's view depth. The other `Editor/Gizmo` tweaks: "Pick Radius (px)", "Line Thickness".
* **Draw and pick read the same 2D shapes.** `buildShapes()` projects every handle of the mode into viewport pixels
  once per update (`m_shapes`); `draw()` paints them and `pick()` hit-tests the mouse against them, with the camera
  captured in that same update. So a click always grabs what is on screen. The hovered handle (viewport focused) and
  the held one draw yellow.
* Handles: **Translate** — three arrows, three plane squares (by normal axis), a centre dot that moves in the camera
  plane. **Rotate** (object-local frame) — three rings, only their front half (the camera's half of the gizmo sphere)
  grabbable, plus an outer circle about the view direction. **Scale** — three arms and a centre box, all UNIFORM
  (Entity scale is one float). An arm that points at the camera and an edge-on plane fade out and are not pickable.
  T/R/G bind to the modes in the testbed; the mode does not change while a drag is held.

### The gizmo drag

* **Dragging is ABSOLUTE, not incremental.** `beginDrag` snapshots the gizmo origin, the selected
  entity's parent world transform, the drag axis or plane normal, the grab hit point, and the start
  local transform — so there is no per-frame drift. A **right click during a drag puts the start transform back.**
  * Move axis: the closest point of the mouse ray to the axis line (ignored past the axis' vanishing point). Move
    plane / centre: the ray-plane hit.
  * Rotate: a ring that faces the camera (`|axis · view| > 0.3`) and the view circle follow the ray / ring-plane hit,
    unwrapped past half a turn; an edge-on ring has no usable hit, so the drag runs along the ring's SCREEN tangent at
    the grab point (pixels per radian, with a minimum speed).
  * Scale: one arm length of cursor travel along the grabbed arm's screen direction (top right for the box) adds the
    start scale once more.
  * While dragging, a label next to the cursor shows the offset, the angle or the factor.
* The camera and viewport rect are captured in `update()`, so the **event-driven** drag can unproject
  without them being passed in.
* A kinematic or static physics body does NOT follow a gizmo drag — see "the body owns the pose" in
  [Physics' PhysicsComponent.md](../Physics/PhysicsComponent.md).

## VR controllers (`VrInput`)

`VrInput` (`Globals::vrInput`) — OpenXR controller input through `Core.VrSession`'s `IVrSession`, so
Input and RendererVK stay unlinked.

* `getMoveAxis()` (left stick: x strafe, y forward), `getTurnAxis()` (right stick: x yaw),
  `isActive()` (a thumbstick delivered input this frame).
* `getHand(EVrHand::Left|Right)` → `VrHandState{ poseValid, position, orientation, trigger, grip,
  primaryButton, secondaryButton }` — A/X and B/Y.
* Head pose: `isHeadPoseValid` / `getHeadOrientation` / `getHeadPosition`, **in the tracking (LOCAL /
  play) space** — compose the play-space transform, as the renderer does, for world space. Used for
  head-relative locomotion.
* The reference space and session are owned by the RENDERER and not destroyed here; the VIEW space
  for the head pose is owned and destroyed here.
* Bindings are suggested per controller profile. An unsupported path is skipped, so it does not fail the whole profile.

## Camera controllers

**`FreeFlyCameraController`** — WASD + mouse-look, Space/LCtrl vertical, LShift boost ×10. Speed,
sensitivity, near / far and world-up lock are the `Editor` tweaks (`Globals::settings.freeFlyCamera`;
defaults speed 50, sensitivity 0.005, near 0.1 / far 60000); the mouse wheel steps the speed.

* `setMovementEnabled(false)` is **mouse-look only**: the WASD/Space/Ctrl fly keys are released to
  whoever borrowed them — player control routes them to the owned entity while active (testbed key
  C).
* `setPosition` is a hard reposition, so player control hands the camera back where the possessed
  capsule left it instead of popping to the pre-possession spot.
* `setPose(position, lookAt)` repositions AND re-aims (world-up-locked basis) without touching the
  tweak/listener registration — the game's "Detach camera" tweak seeds the flight from the follow
  camera's view. `initialize` stays once-per-run.
* `m_maxLookDelta` (150 px) rejects a mouse delta that large between two events as "we missed some".
* `setLockToWorldUp` ("Editor/Lock To World Up") keeps the horizon level.
* A drag ends from the frame state when the viewport loses focus: Input drops mouse events while unfocused, so the
  button release can be missed.

**`VRFreeFlyCameraController`** — the VR variant. The App session picks between them by
`renderer.isVrEnabled()`.
