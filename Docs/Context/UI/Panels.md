# UI panels

Every panel and overlay of the editor and the game UI: Viewport, Scene, Properties, Content, Script Editor, Log, Tweaks, Entity Editor
(`.pre`), Animation Editor (`.clip`), chat, main menu / lobby page, and the in-game HUD overlay.

**Code:** `Code/UI/Private/<Panel>/`: `SceneView`, `PropertiesPanel`, `AssetBrowser`, `ScriptEditor`, `TextEditor`, `OutputLog`,
`TweakPanel`, `EntityEditor`, `AnimationEditor`, `ProfilerPanel`, `MemoryPanel`, `Chat`, `MainMenu`, `GameHud`.

**See also:** [CONTEXT.md](CONTEXT.md) (**the widget-pass rules: what a panel may do on the job**, prepare / render, game layout),
[Core's Profiling.md](../Core/Profiling.md) (the Profiler panel), [Core's Memory.md](../Core/Memory.md) (the Memory panel),
[App's Menu.md](../App/Menu.md) (the menu / lobby / chat flow), [Settings](../Settings/CONTEXT.md) (tweak groups and locks).

---

## The docked editor panels

| Panel | Notes |
|---|---|
| **Viewport** | Renderer output. Assets drag-drop from Content to spawn at the cursor (an `EntityChange::CreateViewport`, queued into `m_viewportChanges`; World places it through `Camera::screenToWorld`). |
| **Scene** (`SceneView`) | Live hierarchy. **Selection is an OWNING `EntityPtr`** (a raw one dangles when anything else deletes the entity), and `pruneSelection` drops it once its tree leaves the world. F2 rename, Delete, drag-reparent, drag-to-Content saves a prefab, prefab instances locked (unpackable). Selecting an entity with a `.dsl` script opens it in the Script Editor. |
| **Properties** | Name, enabled, transform, render info + bounds toggle, script path, live public ScriptData fields. The fields are NOT serialized (the `.pre` keeps the initial value); their layout comes from the loaded module's field table, so nothing shows until the script compiles. |
| **Content** (`AssetBrowser`) | Filesystem browser rooted at `Assets/`. See [below](#content-assetbrowser). |
| **Script Editor** | The DSL text editor (autocomplete-driven). See [below](#script-editor). |
| **Text Editor** | `UI:TextEditor` (plain `.txt` editing) compiles but is **NOT wired in**: `UI` holds no instance, and nothing drains the AssetBrowser's `takeTextOpenRequest`. |
| **Log** (`OutputLog`) | `Core.Log` view with filters and search. |
| **Entity Editor** | Authors a `.pre` as plain data beside a preview image, with nothing in the world. See [below](#entity-editor). |
| **Animation Editor** | Authors a `.clip` (keyframes by bone name) on a preview rig: timeline, dopesheet, curves, record mode, bone gizmo, events, FBX / `.anm` import. See [below](#animation-editor). |
| **Tweaks** (`TweakPanel`) | The registry as a tree, with locks and a search bar. See [below](#tweaks-tweakpanel). |
| **Profiler**, **Memory** | [Core's Profiling.md](../Core/Profiling.md), [Core's Memory.md](../Core/Memory.md). |

The docked set lives inside a `"Root"` window with a dockspace (its first-time layout is built by
`DockBuilder` once; Tweaks is submitted last of its dock, so it is the startup tab); `"Viewport"` uses
`ImGuiWindowFlags_NoBackground` so the 3D render shows through.

---

## Content (`AssetBrowser`)

Filesystem browser rooted at `Assets/`; drag into viewport or hierarchy, prefab drop guards. **THE place scripts are created and
opened**: "New Script" writes a minimal `.dsl` and opens it; double-click or drag a `.dsl` reaches the Script Editor (and brings its tab
to front), **whose sidebar holds Save/Reload — it has no path field of its own.** "Edit Entity" opens a prefab in the Entity Editor.

### The listing cache

Its listings are **CACHED per directory** — enumerating every frame (a `file_size` syscall per row, the
tree recursing per expanded folder) costs about 1 ms/frame.

`listing(dir)` serves a cached `DirListing` (sorted dirs-first, sizes included), scanned inline the
first time and re-scanned by the prepare job **at most every `RescanIntervalSec` (1 s — files also
arrive from outside: prefab saves, compiled scripts, cooked assets), and ONLY while the panel is
focused or hovered (`m_active`), and only for listings a render actually read (`touchedFrame`).**

`invalidateListings()` on any mutation the browser itself makes — new script, text or prefab, rename,
prefab save — forces the next draw to re-scan, and `navigateTo` re-scans the entered folder on the
spot.

---

## Script Editor

The DSL text editor (autocomplete-driven). It handles RAW key events through `UI::handleKeyEvent`, which is why
`isScriptEditorFocused()` exists — see the ImGui capture gate in the [Input CONTEXT](../Input/CONTEXT.md). A save queues a compile +
hot-reload request (`takeScriptReloadRequests`). The staged flows, the expression chains and the in-place edits: [ScriptEditor.md](ScriptEditor.md).

**Iterate on it with [ScriptEditorSim](../ScriptEditorSim/CONTEXT.md).** The language: [DslCompiler](../DslCompiler/CONTEXT.md).

### Typing

* **The highlighted candidate is only a suggestion**: a space, an operator or a separator on an empty term never picks it, only typing,
  an arrow key, Tab or Enter do.
* While composing, the arrow, Home and End keys do nothing once something is typed (Esc cancels).
* The status line under the text says what the stage expects.
* ` *` beside the file name marks unsaved changes.

### Undo, cut, copy

* Ctrl+Z / Ctrl+Y step through whole-document text snapshots reloaded through the loader, one per committed change, sidebar edits
  included; a change the loader would refuse is rolled back there, with its reason in the status line.
* Ctrl+X and Delete remove the line's statement, under Backspace's guards.
* With no selection, Ctrl+C copies the cursor's line alone; a block header pasted without its `end` lands as an empty block.

### Line selection and moving

Shift+Up/Down, a mouse drag or Shift+click select whole statements (a selection never cuts a block in half); Alt+Up/Down or a drag from
inside the selection move them, with no selection the statement under the cursor. A statement steps one visible line, into and out of
blocks and branches, never out of its function; a function swaps with its neighbour and the blank lines between stay.

A move edits the expanded text and reparses it (`replaceDocumentLines`), so the loader refuses what breaks a reference or takes a `break`
out of its loop, and `countCompileProblems` adds the one rule it does not hold: a typed function must end in a return. A selection's
Delete / Ctrl+X go the same way.

### Errors and notices

**Anything refused — a paste, a delete, a move, a save, an open, a sidebar edit — shows as a red box above the cursor** (`showError`, no
focus, no input), until the next key, a click in the text or 8 s. So does a save that does not compile (`pollCompileReports`,
ScriptHost's `takeCompileReports`, 30 s); small remarks on a key stay in the status line (`setNotice`). The editor's refusals do not go
to the log.

---

## Tweaks (`TweakPanel`)

The registry as a tree: one coloured `CollapsingHeader` per **group** (`Tweak::groups()` in Settings.Tweaks — Graphics / FX / System /
Game, plus the "Other" fallback), a tinted framed node per root category, plain nodes below. Groups are presentation only; the
root-category → group table lives in Settings.

**Locks:** a fold that is a **lock**'s category (Settings `TweakLock`) carries a right-aligned **Lock / Partly locked / Locked** toggle
(`ImGuiTreeNodeFlags_AllowOverlap`) that sets every row under it; each covered row has its own **`L` / `U`** button in front
(`drawTweakVar` with `deferredLocks`; the Settings page passes none). A locked row draws read-only (`BeginDisabled`, so the Settings page
greys it too). Clicks are COLLECTED (`TweakLockToggle`) like an `onChange` and applied by `flushDeferredCallbacks` on main
(`TweakRegistry::setLocked` / `setVarLocked`).

**Search bar** on top (Ctrl+F focuses, Escape / `X` clears): space-separated terms, case-insensitive, ALL must hit the name, category
path or group name. While it has terms the tree is replaced by a flat result list — one group-tinted `SeparatorText` per category path,
matches highlighted in the row names (`drawTweakVar`'s `highlight`), `matches / total` inside the box — so the tree's fold state stays
untouched. The list below the bar is a child window, so the bar stays put while scrolling.

---

## Entity Editor

Authors a `.pre`. Source: `Code/UI/Private/EntityEditor/` - `EntityDocument` (the data, its load and its text), `Code/UI/Private/EntityEditor/EntityEditor.cpp` (open / save,
undo, the toolbar, the hierarchy), `Code/UI/Private/EntityEditor/EntityEditorSections.cpp` (the properties form), `Code/UI/Private/EntityEditor/EntityEditorPreview.cpp` (the preview's scene,
camera and overlays).

**THE DOCUMENT IS DATA, NOT AN ENTITY.** `EntityDocNode` is a value type: name, transform, flags, one plain `SpawnInfo` per component, and
its children by value. Opening a prefab spawns nothing, runs no script, creates no body and adds no render node. **The world sees only a
save.** "Open Selected" reads a scene entity (its prefab file, or for one with no file, `serializePrefabText` of what it is now) and never
changes it.

* **Load:** the file's text is read on the worker, then `flushMainThreadWork` parses it and calls `World::buildDetachedTemplate` (main: it
  can import containers, and it reads this text, past the prefab cache). `makeDocNode` copies the template out; the template is dropped.
* **Save:** `serializeEntityDoc` writes the same text as Prefab.cpp through the same `write*SpawnInfo` functions;
  `EntityChange::SavePrefabText` writes it on main, invalidates the prefab's template, and with "Update scene on save" respawns its live
  instances in place (`WorldState::respawnPrefabInstances`).
* **A `Prefab <name>` child** keeps its parsed components and children for the preview, but they are read-only and never written: it saves
  as the reference plus its name, transform and enabled overrides. Unpacking = clearing `prefabRef`.
* **`HumanoidAnimator` is carried through whole** (a shared `SpawnInfo` with its source `AssetNode`): the bones are not editable here.
* **Undo:** every edit calls `markEdited`; when no widget is active any more, `commitPendingEdit` pushes the previous copy of the tree. One
  drag or one typed name is one step, and the dirty flag (the text against the baseline) is recomputed only there, never per frame.
* **Structural tree edits** run after the tree walk (`m_deferredTreeAction`): the walk iterates the vectors they change.

`collectDocProblems` lists what would not work at spawn; a row with a problem is amber in the tree, and the lines show above its
properties.

### Its preview

**The preview** walks the document every frame (`buildPreviewScene`) into an `EntityPreviewFrame` and submits it to the renderer: see "The
editor previews" in the [RendererVK CONTEXT](../RendererVK/CONTEXT.md). So every edit shows at once, with no respawn. A container not
loaded yet is queued for `flushMainThreadWork` and shows a frame later. It draws the bind pose of skinned meshes and the rest pose of a
HumanoidAnimator.

The renderer's target is 2048 px and the view draws at 2:1 (`pixelScale`), so ImGui's bilinear sample antialiases it. Physics shapes,
lights and force bubbles have no pixels of their own: they are `ImDrawList` lines over the image (`GizmoPainter`), on top of everything,
so the preview's own light never changes with what is authored. A click picks the smallest bounds sphere under the cursor, and everything
inside a prefab reference picks as the reference.

---

## Animation Editor

Authors a `.clip` (the format: "Clips" in the [Animation CONTEXT](../Animation/CONTEXT.md)). Source: `Code/UI/Private/AnimationEditor/` -
`Code/UI/Private/AnimationEditor/AnimationEditor.cpp` (the document, undo, keys, clip operations, playback, toolbar, inspector, dialogs, imports),
`Code/UI/Private/AnimationEditor/AnimationEditorTimeline.cpp` (the track list, ruler, summary and events lanes, dopesheet, curve view), `Code/UI/Private/AnimationEditor/AnimationEditorPreview.cpp` (the
posed preview, skeleton overlay, bone picking, gizmo).

**THE DOCUMENT IS DATA**, a `ClipAsset`, like the Entity Editor's. The world sees only a save: `EntityChange::SaveAnimationClip` writes
the text on main, registers the clip under the file stem, and `WorldState::reloadClipAsset` rebuilds that clip IN PLACE in every built clip
set, so live animators play the edit next tick. A clip opens on the widget pass (read + parse need no main-thread step).

Keys: Space play, `,` / `.` frame step (Alt: key step), Home / End, K key the selected bone, R record, W / E move / rotate gizmo, Delete,
Ctrl+C / V / A / Z / Y / S / O, F frame (preview: the camera; timeline: the clip).

### The rig and the key grid

* **The rig** is an ObjectContainer picked in the toolbar and saved in the clip (`PreviewRig`, no undo step). Lookup only on the pass; a
  miss is imported in `flushMainThreadWork`. The editor builds its own runtime clip (`buildAnimationClip`, re-run when the document version
  or the skeleton changes) and its own `AnimationPlayer`, scrubbed with `setTime`.
* **The key grid is steps, not frames**: the clip's length in `steps` equal steps (`gridStep`); keys and the playhead snap to them.
  Subdivide doubles the step count, Merge halves it; the keys keep their times either way.
* **The length is dynamic**: `setTime` past the end (a click on the ruler, the dopesheet or the curves, the step field, the next-step key),
  a key set or moved there, or an event added there goes through `extendTo`, which adds whole steps (the step stays) and re-normalizes the
  events so they keep their seconds.
* The other way, `shrinkToContent`: a key move, a curve key drag, an event drag, or a delete (keys, an event, a track, a channel's keys, the
  unbound tracks) that leaves the last step empty (it held a key or event before) trims the clip by whole steps to its new last key or
  event, one step when nothing is left. A clip whose end was already empty keeps its length.
* The typed Length either scales the keys with it (default: the step count stays) or trims / extends by whole steps
  (`m_lengthScalesKeys`).

### Pose edits, keys and undo

* **Pose edits** (the gizmo, the inspector's fields) go through `editBonePose`. **Recording** (Rec, R): the edited channel is keyed at the
  playhead (snapped). **Not recording**: the pose is an OVERRIDE (`m_overrides`, applied as `setBoneTransform`), shown until the playhead
  moves; K keys it. New keys take the "New keys blend" mode (default Smooth); imported keys stay Linear.
* **Key identity** is `keyId`: track, channel and the exact time bits in one `uint64`, decodable back (`keyFromId`). The selection is a hash
  set of them, so it survives every edit that does not move a key; a move rewrites the ids. Deleting a track clears it.
* **Undo** is whole-`ClipAsset` snapshots, committed when no widget is active and no timeline drag runs (one drag = one step); the dirty flag
  compares the text with the baseline at commit time only.

### The timeline and the curves

* The track list is a real scrolling child; the dopesheet draws its rows at the list's scroll (`m_rowScroll`) and sends its
  own wheel back as `m_pendingListScroll` (a `SetNextWindowScroll` on a child would override the list's own wheel).
* A lane's diamonds come from ONE sorted pass over its keys (`gatherDiamonds`). The summary lane stands for every key, the events lane for the
  clip's events (normalized time, like `.anm`).
* Drags (move keys with frame snapping, box select, pan) are applied on release; the curve view drags one key in value and frame live.
* Rotation curves are Euler degrees, unwrapped to a continuous branch from t = 0; a dragged component converts back through that branch.

### Its preview and the bone gizmo

**The preview** draws into the renderer's `EPreviewTarget::AnimationEditor` target with the player's palette (skinned in the preview's vertex
shader; see "The editor previews" in the [RendererVK CONTEXT](../RendererVK/CONTEXT.md)). Bones and joints are `ImDrawList` lines over the
image; a rotate gizmo turns about a WORLD axis through the bone (`local' = parent^-1 * q * parent * local`), the move gizmo slides the origin
along an axis (closest point between the mouse ray and the axis). Ctrl snaps (15 deg / 5 cm).

### Import and the Content routes

* **Import** (main thread, `flushMainThreadWork`): a model file through `ISceneData::importClipAssets` - one `.clip` per kept track, key
  reduction on by default - or picked `.anm` entries, each converted under its own name with its loop flag and events (the `.clip` then
  replaces it at runtime). Each result is a `SaveAnimationClip`; the first opens.
* **Content routes**: double-click a `.clip` opens it; a model file's "Import Animations..." and an `.anm` (double-click or menu) open the
  import dialog; a `.clip`, model or `.anm` dropped on the panel does the same (they drag as `TEXT_FILE`).

---

## Chat (`UI:ChatPanel`)

The multiplayer text-chat widget: a `ChatView` snapshot pushed by the App session through
`UI::setChatView` **only when Game:Chat's log generation changed**, plus `takeChatOutgoing()` for the sent
line. A line is at most `ChatPanel::c_maxTextLength` (200) characters.

`renderEmbedded` draws it inside the lobby page (MainMenu holds a non-owning pointer, set by UI's
ctor); `renderOverlay` draws it as a translucent bottom-right window in the game layout, after the
viewport window and before the escape overlay.

Enter with no active item focuses the input (`ImGui::IsKeyPressed` — **ImGui sees every SDL event
before the engine's input gate**); Enter sends; Esc cancels. Both refocus the window named by the
caller (`##GameViewport`), **so the viewport-focus hotkey gate re-arms.**

---

## Main menu, lobby page and escape overlay (`UI:MainMenu`)

**Not a docked panel: while active it REPLACES the whole widget pass** — a fullscreen menu over the
world, and `updateJob` early-outs after rendering it plus the paused box and the escape overlay
(**reachable from the LOBBY page, its only leave mechanism**).

No panels run, so their open flags stay false and no prepare jobs are submitted; **the dockspace's
first-time layout runs on the first post-menu frame instead.**

It also owns the **escape overlay** for every running mode (`setEscapeMenuOpen` / `takeEscapeMenuAction`
— Resume / Pause / Unpause / ExitToMenu / Quit; `EEscapeLayout` Game / Editor / Lobby), the **PAUSED box**
(`renderPausedBox`), and the **lobby page** (`setMainMenuLobbyView` / `takeMainMenuLobbyAction`).

Both the menu action and the lobby action use the same sequencing: **the UI only RECORDS an action, and
the App session polls it after the post-update join and performs the mode start.** See
[`Docs/Context/App/Menu.md`](../App/Menu.md).

The Esc overlay's two windows (dim, then buttons) take focus on the OPENING frame only. A per-frame focus request
clears the active widget every frame, so a button press never reaches its release.

### The lobby's terrain preview texture

**The local lobby's world block** (`LobbyView::local`, `LobbyWorldView`, `renderLobbyWorld`) draws
the terrain-seed preview map through ONE ImGui-managed texture: an `ImTextureData` registered with
`ImGui::RegisterUserTexture` (imgui_internal; **`PlatformIO.Textures` is REBUILT at every Render from
the atlases plus that user list, so a plain push into it vanishes**) with `RefCount 1`, so
**`Renderer::updateImGuiTextures` creates and updates it on main exactly like the font atlas — no
renderer API.**

It is a NAMESPACE-SCOPE plain global in MainMenu.cpp (`g_previewTexture`), not a member:
`ImGui_ImplVulkan_Shutdown` (the renderer's dtor, XCU3) walks that list after UI (XCU9) is gone, while a
plain global destructs after every numbered section. The wrapper frees only the CPU pixels.

The pass writes pixels + `WantCreate` / `WantUpdates` from the job (the only ImGui user in that window); the
create lands at the top of the next frame, before the present that draws it, and the draw command
resolves the id at record time. The pick on the map is page-local (`m_previewPick`) until "Seed world"
sends it.

---

## Game HUD overlay (`UI:GameHudOverlay`)

Draws the in-game HUD OVER the viewport, with `Core.GameHud` as the model (bars, counters, world labels, the popup,
the hotbar and the center crosshair; see the [Core CONTEXT](../Core/CONTEXT.md)).

**Pure `ImDrawList` painting into the viewport window's own draw list — no ImGui widgets, so it never
takes focus or eats input.** The widget pass calls `render()` while the Viewport (or `##GameViewport`)
window is current.

It takes ONE `GameHud::Snapshot` per frame and, crucially, **reports back where it drew**:
`setSlotScreenRects`, `setTabScreenRects` and `setPopupButtonRects`, or empty spans when nothing was drawn — **nothing
drawn means nothing clickable.** That is how gameplay hit-tests clicks against the hotbar, its tab strip and the
barracks popup. A one-row bar shows only up to its last assigned slot; its TAB STRIP (`GameHud::setTabs`) is a row of
text tabs centred over the bar's plate, the selected one in gold.

Tweaks under `HUD`: Enabled, Scale, Opacity, Hotbar slot size, Hotbar text scale (plus Game's "Label max
distance").
