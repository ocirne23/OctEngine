# Settings

**Every tweak's value and the tweak registry**: how to add a tweak, react to its change (`Tweak::onChange`), the flags Saved / Synced /
Runtime, the panel groups, the locks, the `--tweak` overrides, and where saved values live.

**Code:** `Code/Settings/Public/` + `Code/Settings/Private/` (the table below).

**See also:** [RendererVK's FrameUbo.md](../RendererVK/FrameUbo.md) (what a lock does: the bake into the shaders),
[UI's Panels.md](../UI/Panels.md) (the Tweaks panel), [App's CommandLine.md](../App/CommandLine.md) (`--tweak`, `--tweaks`).

Depends on Core only; Threading and Audio link it, so every library above them has it (most also link it directly).

| Piece | File | What |
|---|---|---|
| `Settings.Tweaks` | `Code/Settings/Public/Tweaks.ixx` | `TweakRegistry` (the rows, groups, flags, Saved / Synced, overrides, locks, listeners) + the `Tweak::` helpers |
| `Settings` (umbrella) | `Code/Settings/Public/Settings.ixx`, `Code/Settings/Private/Settings.cpp` | `EngineSettings` + `Globals::settings` + `Settings::registerAll()` |
| `Settings.<Domain>` | `Code/Settings/Public/<Domain>.ixx` + `Code/Settings/Private/<Domain>.cpp` | one domain's plain-data types and its `Settings::register<X>(X&)` |
| `Settings.fwd` | `Code/Settings/Public/Settings.fwd.ixx` | forward declarations of the Render, Clutter and Threading types, for interfaces (see "Forward declarations") |

Domains: Time, Render, World, Physics, Audio, Spatial, Network, Nav, Threading, Terrain, Clutter, Trees, Rocks, Ocean,
Force, ParticleSystem, Weather, Hud, Input, App, Game.

## Adding a tweak

A field in the domain's struct (with its default) + one `Tweak::` line in its `register<X>`. A new domain = a module
pair, a member in `EngineSettings`, an `export import` and a `register<X>` call in `registerAll`.

**Tweak names say what the knob does, never whose name the model carries** ("Evaporation curve", not "Budyko w"). The
scientist's name may go in a code comment. The one exception is "Fresnel".

---

## The model

* **ONE copy of every value: `Globals::settings`** (`EngineSettings`, init_seg `OC_SEG_SETTINGS` = `.CRT$XCA3`: built
  before every engine global, destroyed after them). Systems READ it directly (`Globals::settings.fog.density`, or a
  `const X& x = Globals::settings.x` reference) - **never a value copy**. A system that writes a setting (a game
  preset, the camera zoom, a stat readout) writes it there.
* **Types are plain data** (float / int / bool / glm / enums), defaults in the member initializers. An enum or small
  config struct a tweak points at lives in its Settings module, and the library imports it from there. The exception
  is `TimeSettings`: Core sits below this library, so the type is Core.Time's (main binds the instance with
  `Globals::time.bindSettings`).
* **Registration knows nothing of the systems.** `Settings::registerAll()` runs once from main right after the file
  hooks, before any system initializes, and calls every `register<X>` in a fixed order (the order is the panel's row
  order inside a category two domains share). A registration's own `onChange` only keeps settings consistent (a
  clamped pair, a normalized vector).
* **A system's reaction is a LISTENER**, attached at its init: `Tweak::onChange(Globals::settings.grass.bladesPerPatch,
  this, [this] { ... })` - found by address, so it asserts if the row is not registered yet. A system that can die
  before exit (GameMatch's StructureSystem) calls `Tweak::removeListeners(this)`; `unregisterInRange` drops the
  listeners an object in the range owns. A re-registration keeps the listeners. They fire after the row's `onChange`,
  on main, through `TweakRegistry::notifyChanged(var)`: the panel's deferred flush (EVERY changed row, not only rows
  with a reaction), an override, a synced or saved value applied.
* **An owner that watches many rows** adds ONE change listener: `TweakRegistry::addChangeListener(owner, fn(const
  TweakVar&))`, fired after the row's own listeners for every change (the renderer's UBO bake). Removed by
  `removeListeners(owner)` / `unregisterInRange` like the row listeners.
* **Code that writes a setting** and wants the reactions calls `Tweak::notifyChanged(Globals::settings.x.y)`. A
  renderer setter that stores a lockable value (`setShadowParams`, `setFogParams`, ...) marks its bake dirty itself.
* **Everything registers, headless included.** The Game rows are global: their values persist across matches.
* **Startup order** (main): `installFileHooks` (`setFileIo` + `loadSaved`) → `Settings::registerAll()` (a Saved row
  takes its saved value as it registers, an override wins over it) → `Globals::time.bindSettings(Globals::settings.time)`.
  The registration order inside each domain is in its `Private/<Domain>.cpp` (the panel's row order follows it).

## Forward declarations (`Settings.fwd`)

A default is a member initializer, so a default change rebuilds every importer of its domain module, and of the
`Settings` umbrella. **A library INTERFACE that only names a settings type (a reference, a pointer, a parameter)
imports `Settings.fwd` instead**, and its `.cpp` files import `Settings`: then a default change rebuilds those `.cpp`
files only, not the library. RendererVK follows this rule;
see "No `.ixx` imports Settings" in [`Docs/Context/RendererVK/SourceLayout.md`](../RendererVK/SourceLayout.md).

**The structs of a forward-declared domain sit in an `extern "C++" { ... }` block** (Render, Clutter, Threading): they
attach to the global module, so the forward declaration and the definition are ONE type. MSVC mangles a
module-attached type with its module's name (`ForceFieldParams[Settings.Render]`); a forward declaration of it is
another type, and a call between a TU that sees only the forward declaration and one that sees the module does not
link. The `Settings::register<X>` declarations stay outside the block (their definitions in `Private/<X>.cpp` are
module-attached). To forward-declare another domain's types: wrap its structs the same way, then list them in
`Settings.fwd`.

---

## The registry (`Settings.Tweaks`)

```cpp
Tweak::floatVar("Category/Sub", "Name", &s.variable, min, max, step, onChange, flags);
Tweak::intVar / boolean / color3 / float3 / ...
```

**Pointers are non-owning: the variable must outlive the registration** (every one is a member of
`Globals::settings`). **Identity is `"Category/Name"`.**

### Groups (the panel's top folds)

The panel's top folds are **groups**, NOT part of the category string: `TweakGroups::c_table` in
`Code/Settings/Public/Tweaks.ixx` maps each ROOT category ("Sky" of "Sky/Clouds") to a group with a header colour —
Graphics / FX / System / Game — and a root listed nowhere lands in the trailing "Other" group.
`Tweak::groups()` / `Tweak::groupIndexOf(category)` are the lookups the TweakPanel uses. **A new
root category goes into that table**, otherwise it shows under "Other". Panel order = table order.

### `ETweakFlags`: Saved, Synced, Runtime

Optional last parameter after `onChange`, or `Tweak::ScopedFlags` RAII to flag a whole
block. **Explicit per-call flags win over the block default** - except an explicit `None`, which does not opt out of
a Saved / Synced block (`registerVar` only checks for Saved | Synced).

**`Synced`** broadcasts server → clients:

* `TweakRegistry::update(dt)` per frame **poll-detects** changes — the panel writes through raw
  pointers, so polling is the only reliable hook.
* NetworkManager watches `syncGeneration()`, which the poll bumps on any Synced change.
* `packSynced` splits every Synced var into self-contained records chunked to fit one network message.
* It rides the engine-reserved `"OcTweakSync"` event, intercepted in `fireEventAttributed`, so it
  never reaches scripts or game hooks. **Only CLIENTS apply**, and `applySyncedBlob` ignores keys the
  receiver did not flag Synced and clamps to the receiver's own bounds.

**Policy:** all `Game/*` tweaks are `Synced` except `Game/Camera` (personal preference) and
`Game/Sim LOD` (per-process performance tuning, Settings.World).

**`Runtime`** marks a var that a lock never covers (below): a value its owner keeps live inside a locked section
(the renderer's sun direction / colour, ambient, up axis, the wind, the cloud coverage; they stay live under the "Sky" and "Sky/Clouds" locks). It does not count as an
explicit flag, so a `ScopedFlags` default still applies to it. **To make a tweak live** (editable while its section is
locked): flag it `Runtime`. Its own UBO value being `UboLive` is not enough - any LOCKABLE value that also reads it
keeps the row under the lock (`clouds_coverage` was live, but `clouds_upperCoverage` read the row too).

### Locks (`Tweak::lock`)

`Tweak::lock(name, categories, lockedByDefault, onChange)` → an id. A LOCK covers whole SECTIONS: each category it
names and that category's subtree. A var belongs to the **nearest** lock category on its path (the longest match),
so a nested lock ("Sky/Clouds") is not covered by its parent's ("Sky"); `Runtime` vars are never covered.

**Only LOCKABLE rows take part.** The owner names them once its sources are known (`markLockable(address, size)`;
the renderer marks every source of a baked value). A row that is not lockable has no lock (`lockOf` = `c_noLock`, no
panel button), is never read-only, never counts in `lockState`, and `isVarBakeable` is false for it; a fold whose
section has no lockable row carries no toggle (`lockAt`). Without an owner (headless) nothing is lockable.

**Every covered ROW has its own state** (`isVarLocked(var)`, `setVarLocked(var, state)`); `setLocked(id, state)`
sets every row of the section, and `lockState(id)` says None / Some / All (the fold toggle's look). A row that
registers later (or moves under a lock) takes the section's last state; a re-registration keeps its state. Main
thread; both setters fire the lock's `onChange`. `lockOf(var)` / `lockAt(category)` find a row's lock and the lock a
fold carries.

**What a row feeds is found by ADDRESS.** `TweakRegistry::sourceState(address, size)` answers Locked / Unknown /
Live for any value: an address inside a row's variable (or a Color3's intensity) is that row - locked, or a row no
lock covers, is Locked; unlocked or `Runtime` is Live; an address no row holds is Unknown. A range spanning several
rows (a vec3 over three float rows) reaches all of them. It is linear in the rows: the owner asks on a lock click
(the lock's `onChange`), never per frame. `isVarBakeable(var)` says whether a CHANGE of that row moves a baked value
(locked, or no lock covers it; never `Runtime`). **The owner gives the lock its meaning** - the renderer bakes every
UBO value whose sources are all locked into the shaders (see "The frame UBO and the tweak locks" in
[`Docs/Context/RendererVK/FrameUbo.md`](../RendererVK/FrameUbo.md)).

**The state is NOT saved** (a user decision): every run starts at the owner's default, a panel click lasts for the
run, and `--tweak "@lock/<name>=0|1"` (a section) / `"@lock/<Category/Name>=0|1"` (a row) overrides it for a run.
`saveFile` drops any `@lock/` line an older tweaks.cfg still holds.

### Command-line overrides (`--tweak`, `--tweaks`)

* **`--tweak "Category/Name=v [v v v]"`** (`setOverride`) works on any variable. It applies now or at
  the variable's registration; the snapshot is taken after the apply so it does not read as a change.
  This is how an unattended profiling run pins settings.
* **`--tweaks <file>`** (`loadOverrides`) applies a whole file of `Category/Name=v` lines with `#`
  and `//` comments. Later `--tweak` flags win over it.
* `Assets/Scenarios/cpu-profile.tweaks` = the heavy GPU features off, for CPU-focused runs.

### The IO hooks and the saved values (`tweaks.cfg`)

`setFileIo(read, write)`: this library cannot see File (it sits right above Core), so main injects
`FileSystem::readFileStr` / `writeFileStr` (`installFileHooks` in `Code/App/Session.ixx`, before `registerAll`). Saved values
live in `Assets/Local/tweaks.cfg`, written back debounced after a change. Without the hooks the registry keeps working
in memory and Saved is inert.
