# UI

The ImGui editor and game UI as a system: the widget pass that runs as a job behind the frame, what must stay on the main thread, the
draw-data snapshot, the prepare / render split of the panels, the game layout and the gizmo's interface.

**Code:** `Code/UI/Public/UI.ixx`, `Code/UI/Private/UI.cpp`, `Code/UI/Public/Gizmo.ixx`, one folder per panel in
`Code/UI/Private/`.

> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

## The documentation files

| To change | Read |
|---|---|
| A panel: Viewport, Scene, Properties, Content, Script Editor, Log, Tweaks, **Entity Editor**, **Animation Editor**, chat, main menu / lobby page / escape overlay, the game HUD overlay | [Panels.md](Panels.md), after the rules here |
| The Script Editor's flows: the compose, staged declarations, expressions, calls, in-place edits, moves, undo | [ScriptEditor.md](ScriptEditor.md) |
| The Profiler panel, the Memory panel | [Core's Profiling.md](../Core/Profiling.md), [Core's Memory.md](../Core/Memory.md) |
| The main menu and lobby FLOW (what a pick starts) | [App's Menu.md](../App/Menu.md) |
| The widget pass, `flushMainThreadWork`, the snapshot, prepare jobs, the game layout, "Debug panels", the gizmo split | this file |

## Rules for all of it

ImGui (docking branch) for all UI. Links Entity, RendererVK and Script (+ imgui PRIVATE).

**The UI never mutates the world directly.** Panel mutations flow back as an `EntityChange` queue
through `takeEntityChanges()`, which merges every panel's queue into ONE vector — each source appends
and keeps its own capacity, **so the steady-state all-empty frame builds nothing and the returned
vector never allocates.**

`Globals::ui` sits in init_seg `OC_SEG_UI` (XCU9) and **destructs before World and every other
entity-holding global** (only Nav and the procedural systems go earlier): the panels hold EntityPtrs (Scene
selection, a pending prefab save) and EntityChange queues, which must be
released while everything an entity destructor touches is still alive.

---

## The widget pass — off the main thread, pipelined one full frame

The whole widget pass — `UI::updateJob`: the prepare wait, `ImGui::NewFrame`, every panel, the gizmo
update, and the draw-data snapshot — runs as **ONE Normal post-update job.**

| Step | Thread | When |
|---|---|---|
| `joinPostUpdateJobs()` | main | FIRST thing in the loop |
| `UI::flushMainThreadWork()` | main | right after the join |
| tweak poll / input / drains / sim | main | |
| `UI::prepare()` | main (submits jobs) | early — right after `input.update`, BEFORE controls / camera / `game.updateWindowed` |
| `UI::update(...)` | main | shortly before `kickPostUpdateJobs()` |
| `updateJob` | a worker | during present, `profiler.endFrame` and the fence/vsync wait |

**So the pass runs in a window where main MUTATES NOTHING the panels read and the workers are
otherwise idle — the UI is effectively free** instead of stealing a worker from the sim's parallel
phases.

> `"Post-update join"` is near-zero unless the widget pass outlasted the whole stall — expect that
> uncapped or GPU-light, where the fence never blocks.

The pass reads the frame's POST-sim state and no sim work overlaps it, **so there are no torn-read
caveats**; the one writer near it is the gizmo writing entity fields while main idles in the fence
wait.

### `UI::update` — the main-thread half

Two things only:

1. **`ImGui_ImplSDL3_NewFrame()`** — the SDL3 backend queries the window and sets the OS cursor and
   mouse capture, **which are thread-affine to the window's owner.** `ImGui::NewFrame` itself only
   consumes the io state this writes, so it can run on the job, sequenced by the submit.
2. `submitPostUpdate` of the pass, capturing **`rootEntities` and `camera` BY REFERENCE — they must
   outlive the join** — and `deltaSec` by value. It carries `EJobFlag_ForeignWait`, because
   `updateJob`'s first act waits on `m_prepareCounter` (see [Threading](../Threading/CONTEXT.md)).

**Consequence:** UI visuals and every UI output are **one frame latent by design** — queues drain next
frame, and widgets built from frame N's state reach the screen at frame N+1's present.

### `flushMainThreadWork`

Work the panels collected but must NOT run on a worker:

* **TweakPanel `onChange` callbacks** (`flushDeferredCallbacks`) — they re-record renderers, reload
  shaders with `waitIdle` and poke box3d, so the panel only COLLECTS changed vars (and lock toggles).
* **The Entity Editor's document loads, dropped prefab children and container imports**
  (`EntityEditor::flushMainThreadWork`) — panels use lookup-only `World::findLoadedContainer`, and a miss
  queues the name, because an import creates GPU resources.

Panel enable-toggles are `EntityChange::SetEnabled` for the same reason: `setEnabled` walks the
subtree suspending physics bodies, which are main-thread-only box3d writes.

### The draw-data snapshot

`renderImGuiToSnapshot()` ends the job: `ImGui::Render`, then a **DEEP COPY of the draw lists through
`CloneOutput`** into a UI-owned snapshot handed to `Renderer::setImGuiDrawData`.

> `ImGui::GetDrawData()` is only valid until the next `NewFrame`, and the NEXT frame's present records
> from the snapshot — sequenced by the join.

**DOUBLE-BUFFERED** (`g_imguiSnapshots[2]`): the job for frame N runs concurrently with present N,
which is still recording from snapshot N−1. **So the job writes slot `N&1` and frees only what that
slot held from N−2**, which present N−1 finished with before this job was even kicked. Null on frame
0, and the renderer skips the pass.

### The font atlas is NOT part of the copy

ImGui 1.92 bakes glyphs ON DEMAND, and **`ImDrawData::Textures` points at the LIVE
`ImGui::GetPlatformIO().Textures`** — which `ImGui_ImplVulkan_RenderDrawData` would service from
inside `present()` **while the widget pass is in `NewFrame` mutating those same `ImTextureData`s and
growing that vector** — a freed-atlas read.

So the snapshot sets `Textures = nullptr` — imgui's documented "control the timing of texture updates
yourself" path — and **`Renderer::updateImGuiTextures()` does the uploads on MAIN in the quiescent
window between the join and the next `UI::update()`.** A glyph baked by pass N uploads at the top of
frame N+1, before the present that draws it.

**The snapshot handoff is two-step for the same reason:** `setImGuiDrawData` from the job only parks
the snapshot as PENDING, and `updateImGuiTextures()` promotes it to what present records. Otherwise a
fast pass that finished before present N recorded would be drawn a frame EARLY, with its textures still
create requests (on frame 0 the atlas always is: imgui's `GetTexID` assert).

---

## The prepare / render split

ImGui is single-context (docking, **NO viewports**), so one thread at a time with a happens-before is
safe. The panels' data-heavy work additionally splits into **`prepare()` — NO ImGui, worker-safe data
work — and `render()`, which reads what prepare built.**

`UI::prepare()` submits **one High job per data-heavy panel that was OPEN last frame** — the
`ImGui::Begin` result, so a hidden panel costs nothing — on `m_prepareCounter`. `updateJob()` waits on
it first thing under a `"UI prepare wait"` scope; **a visible wait means the prep did not fully
overlap the pre-UI work.**

Every panel prepares INLINE in its render if nothing ran ahead, **so the split is an optimization,
never a requirement.**

**CONTRACT: prepare reads only view state that render wrote LAST frame** — pause, zoom, filters, the
metric toggle — **so a filter edit shows next frame.** A panel that fiber-waits inside prepare or
render must not cache thread_locals across it — **the widget pass is itself a job fiber.**

| Panel | What prepare does |
|---|---|
| **ProfilerPanel** | Auto-pause check plus a ring snapshot, plus `aggregateStats` when the Stats tab was open. See below. |
| **MemoryPanel** | `buildSnapshot` — the tracker's atomic tree is reader-safe. Under the VRAM metric, `buildVramSnapshot` instead — the GPU allocation registry, under its lock. |
| **OutputLog** | Log snapshot under its mutex, plus the level and text filter into `m_visible`. |
| **AssetBrowser** | The filesystem rescans. See "The listing cache" in [Panels.md](Panels.md#the-listing-cache). |

### The ProfilerPanel's prepare

* `snapshotTracks` is itself a `parallelFor` over the tracks — per-track copy and sort, with record buffers handed back to per-track
  scratch slots to keep capacity; the `m_trackMaxDepth` map merge stays serial.
* **`selectFrame` from a worker only ever SETS paused (an atomic exchange); resume stays in render.**
* Stats "Smooth" over a window in seconds (the slider beside it, `m_smoothSec`, 0.33 s): paused, the per-frame mean of the frames in the
  window up to the shown one (its own snapshot of that window, cached per shown frame + track filter + window); live, an exponential moving
  average with a time constant of half the window (the same mean age), by each frame's own length, so it does not depend on the frame rate.
* With a name filter, a "Total" row (the sum of the matches; a match nested in another counts twice in Total, not in Self) is frozen under
  the header.

---

## Game layout

`UI::setGameLayout(true)`, set by the session's `startWorldAndGame` for co-op and PvP, cleared by
exit-to-menu. Main thread, in the pre-kick window — **the pass reads it on the job.**

The widget pass draws **NO editor panels**. Instead:

* **ONE fullscreen undecorated `##GameViewport` window** (`UI::renderFullscreenViewport`). A real ImGui
  window, so **the HUD paints into its draw list and `IsWindowFocused` feeds the same
  `isViewportFocused` gate the editor's Viewport panel does** — the input gate in Input.cpp, the game's
  focus checks and the camera controllers all work unchanged. It is handed focus on the layout's first
  frame (`m_gameLayoutFocusPending`).
  > Clicking into the debug section takes focus off the game; clicking the world gives it back; the
  > escape overlay takes it while open.
* **Optionally a LEFT `##GameDebug` window**, while the escape menu's "Debug panels" checkbox
  (`MainMenu::debugPanelsEnabled`) is set: pinned to the edge at full height, width edge-resizable
  (300 px .. 60 % of the window), holding **Tweaks / Profiler / Memory / Log as TABS**. The viewport rect
  shrinks to the remainder.

The prepare gating flags follow the SELECTED tab; Content and Script Editor stay closed. The gizmo gets a
null selection. No dockspace runs, **so its first-time layout still builds on the first editor frame.**
The sandbox pick keeps the full editor.

### Editor layout without panels

The editor layout has its OWN "Debug panels" state (`MainMenu::editorPanelsEnabled`, default ON; the
game layout's stays default OFF — `MainMenu::EEscapeLayout` picks which one the checkbox binds). Off:
**no panel is submitted, only the same `##GameViewport` window over the full window**, the HUD overlay,
the paused box and the escape overlay. All prepare gating flags drop and the gizmo gets a null selection.

**The dockspace is still submitted, with `ImGuiDockNodeFlags_KeepAliveOnly`** — ImGui undocks the
windows of a dockspace that is not kept alive, so the layout would not come back with the checkbox.

---

## Gizmo split

`UI.Gizmo` declares `EGizmoMode` and `IGizmo`; **Input's `GizmoController` implements it** (it needs
mouse listeners and viewport focus, which live below UI); main owns the object and calls
`ui.setGizmo(&gizmo)`. **Non-owning — the controller detaches itself in its destructor.**

The widget pass drives it last, from the frame's viewport rect and selection, after the panels settle. It draws
itself with ImGui inside that call (see GizmoController in the [Input CONTEXT](../Input/CONTEXT.md)), so it has no entity and no
renderer call of its own.

---

## The NodeEditor is dead code

`Code/UI/Private/NodeEditor/` and the vendored `Code/UI/Private/lib/imgui-node-editor/` **still compile but are
not reachable from the running editor**: there is no node panel and no `.scr` open or create routes (a
`.scr` reads as plain text in Content). See [`Docs/Context/Script/CONTEXT.md`](../Script/CONTEXT.md).
