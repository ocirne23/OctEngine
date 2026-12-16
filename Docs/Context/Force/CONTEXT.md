# Force

Forcefield bubbles (shields, territory fields): the analytic field, emitter and query handles, the active gate, the live team count,
the baked pressure field that gameplay reads, and the per-frame update. Links RendererVK and Threading.

**Code:** `Code/Force/Private/ForceSystem.ixx` / `Code/Force/Private/ForceSystem.cpp`, `Code/Force/Private/Emitter.ixx` / `Code/Force/Private/Emitter.cpp`; `Assets/Shaders/Force/`; tweaks `Force/*`
(`Code/Settings/Private/Force.cpp`).

> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

## The documentation files

| To change... | Read |
|---|---|
| The field math, `ForceEmitter` / `ForceQuery`, the active gate and its ramp, GPU slots vs instances, team count, `sampleBakedField`, the `update()` order, `Component Force`, tweak defaults | this file |
| How bubbles are drawn: shell culling, march LOD, the sampled tier volume, union march, half res, the emitter grid, the force compute, shell alpha | [ForceRendering.md](ForceRendering.md) |
| How bubbles merge into groups (join, leave, smoothing, the merge job), and the bubble light with its light merging | [ForceMerging.md](ForceMerging.md) |

## The model

**Nothing here is simulated.** Emitters project ANALYTIC influence fields; same-team fields SUM
(metaballs); a point belongs to the team whose field beats both the iso threshold and every other
team; and the drawn surface is the **equal-field equilibrium** between teams. Squish and focused-lobe
"pierce" fall out of that math.

## The field

An emitter's field has compact support spanning exactly `pos .. pos + dir * reach`.

| Parameter | Meaning |
|---|---|
| `Output` | The TOTAL field budget. |
| `Reach` | Hard falloff-to-zero extent. The VISIBLE bubble is smaller: `r = reach * sqrt(1 - sqrt(iso/output))`. |
| `Focus` [0,1] | Shape pinch. **0.5 = an exact sphere spanning the line; 0 = a cone pointed at the emitter; 1 = a cone pointed at the target.** |
| `Distribution` [0,1] | Where the density sits along the line, as a smooth budget-conserving bump. |
| `Width` | Pure LATERAL scale, reach untouched. 1 = round; below 1 pinches every shape narrower (cones keep a straight taper at a sharper angle, spheres go prolate). |
| `Team` | 0 .. live team count. |

**TOTAL output is invariant across focus, distribution and width.** A quadrature-cached shape budget
integral is pre-applied to the uploaded Output (`refreshDistributionScale`, factor
`referenceBudget / (shapeBudget * width²)`), so **pinching densifies instead of shedding power**.
Reach still scales the total. `getCenterDensityFactor()` converts a measured density back into Output
units (~1.11 for the default centred sphere).

Gradients are finite-differenced. Field math lives ONCE in `force_field.inc.glsl`; a CPU lobe mirror
in `Code/Force/Private/ForceSystem.cpp` drives the debug rings and the "camera inside a bubble" test.

## Files

`Code/Force/Private/ForceSystem.ixx` / `Code/Force/Private/ForceSystem.cpp` (`Force:ForceSystem`) is the system: instances, queries, the
upload, the bake, merging. `Code/Force/Private/Emitter.ixx` / `Code/Force/Private/Emitter.cpp` (`Force:Emitter`) is the `ForceEmitter`
handle class alone — its bodies resolve the instance through `Globals::forceSystem`; the two CPU
field mirrors it needs (`forceDistributionGain`, `forceReferenceBudget`) are declared unexported in
`Code/Force/Private/ForceSystem.ixx`. `ForceQuery` stays in `Code/Force/Private/ForceSystem.ixx`.

> ### SHADER RULE: never a dynamic-index STORE into the per-team phi arrays
>
> `phi[e.teamFlags.x] += c` is **miscompiled by the NVIDIA compiler** on a 2-element private array:
> the add lands in BOTH elements for index 1 and in NEITHER for 0, i.e. φ0 == φ1 everywhere at the
> co-op `NUM_FORCE_TEAMS` 2. Correct SPIR-V, wrong SASS.
>
> `forceAccumulateCell` / `forceAccumulateVisible` instead compare inside the unrolled per-team loop
> (`phi[t] += team == t ? c : 0.0`), which compiles to predicated adds and is correct at every team
> count ([force_field.inc.glsl](../../../Assets/Shaders/Force/force_field.inc.glsl#L170)). Reads by a loop
> induction variable unroll statically and are fine.
>
> **Reads at a RUN-TIME team index go through `forcePhiAt(phi, team)`** (the same unrolled select):
> `phi[team]` is correct, but it lets the compiler put the whole private array in LOCAL memory
> (`force_union.fs`: 176 B → 48 B local with the select). `force_shell.fs` defines
> `FORCE_PHI_DYNAMIC_READ` (plain index): there the select gave no clear win (+17 % code).

## `Globals::forceSystem`

`Code/Force/Private/ForceSystem.ixx`.

* `initialize()` from main before world spawns. The "Force" tweak VALUES live in
  `Globals::settings.force` (`ForceFieldParams`, pushed to the renderer every update) and
  `Globals::settings.forceSystem` (`ForceSystemSettings`: bake, ramp, bubble light, merge, debug,
  stats); `Settings::registerForce` (Settings library, `Settings.Force`) registers them. ForceSystem
  reads them through reference members (`m_params`, `m_settings`, `m_merge`) and writes only the stats
  and `numTeams`.
* **`update(renderer, dt)` runs main-thread after `world.update`** (`Code/App/main.cpp`)
  and is the ONLY place renderer force state is written.
* The GPU slots are RendererVK's RAII handles: `RenderForceEmitter` (an active emitter, a merge group) and `RenderForceQuery`
  (a query). `destroyEmitter` / `destroyQuery` move the handle out under `m_createMutex` and let it retire the slot after the
  unlock. So the global sits in `OC_SEG_GPU_EFFECTS` (InitSeg.h): it destructs after `~World` and before the renderer.
* `joinMerge()` at the main-loop top (`Code/App/main.cpp`) — see "The merge job" in
  [ForceMerging.md](ForceMerging.md).

### `update()` — the main-thread pass order

| Scope | Work |
|---|---|
| `"Force merge join"` (Wait) | Normally already joined at the loop top; a guarantee, not the expected path. |
| `"Force prepare"` | Params push, plus destroying the merge job's retired group slots. |
| `"Force upload"` | A per-emitter `parallelFor` (grain `c_uploadGrain` = 64): distinct renderer slots, read-only readback span, the renderer's per-worker debug lines. An emitter whose ACTIVE gate flipped only STAGES its index in its chunk's `SlotChurn` slot (owner-sliced, see "The passes" in [ForceMerging.md](ForceMerging.md#the-passes)). |
| `"Force slots"` | **Serial.** Retires the staged slots, then mints slots for the newly active ones and uploads them, then mints the slots of groups founded on the merge job — the renderer's create/destroy grow vectors the upload jobs index, so they cannot run inside them. |
| `"Force groups upload"` | A per-group `runPass` (grain 16, inline under 32): own slot, own readback, and in shared-readback mode its OWN members (an emitter belongs to at most one group). The sphere fold is `forceSphereFold()`, backed by a namespace-scope constant, since a function-local static is a race under `/Zc:threadSafeInit-`. |
| `"Force light clusters push"` | **Serial.** One light per light cluster, from the fades the upload pass stepped (see [Light merging](ForceMerging.md#light-merging)). |
| `"Force queries"` | Query positions up, results latched. |
| `"Force bake"` | The chunk selection and the readback copy: see [The bake passes](#the-bake-passes). |
| `"Force merge kick"` | Submits the merge job. |

> **"Force gain" applies on the CPU here, not on the GPU.** The compute writes the raw integral, so
> changing the gain does not need a recompute.

## Handles

`ForceEmitter` and `ForceQuery` are move-only RAII, and **their setters are safe from the parallel entity pass** (one writer per
instance, own slot only). Create and destroy take `m_createMutex`, since they run concurrently from
spawn jobs; `m_emitters` is RESERVED to `MAX_FORCE_INSTANCES` and `m_queries` to its renderer cap at
initialize, so growth never reallocates under a concurrent handle resolve.

> ### An INSTANCE is not a GPU SLOT
>
> `MAX_FORCE_INSTANCES` (**32768**, `Code/Force/Private/ForceSystem.ixx`) caps the CPU instances; `MAX_FORCE_EMITTERS`
> (**8192**) caps the renderer slots. **`createEmitter` claims only an instance** — a renderer slot
> is minted by the first `update()` that sees the emitter ACTIVE and handed back once it is gated
> off and its ramp reaches 0. Every unit on a 25k-unit co-op map can therefore carry a bubble while
> only the ones near a player cost a GPU slot.
>
> Hitting either cap prints once (the slot one re-arms when the starvation ends), and the
> `Emitters` / `GPU slots` stat tweaks under `Force` show both counts live. A starved ACTIVE
> emitter simply projects no field that frame and retries the next.

### `ForceEmitter`

`createEmitter(team, pos, dir, output, reach, focus, distribution, width)`.

* Setters: `setTransform` / `setPosition` / `setOutput` / `setReach` / `setFocus` /
  `setDistribution` / `setWidth` / `setShellAlpha` / `setActive` / `setMergeable` /
  `setAnalyticReadback` / `setBubbleLight`; `setTeam` is main-thread (rare).
  (`setShellAlpha`: see Shell alpha in [ForceRendering.md](ForceRendering.md). `setBubbleLight`: see The bubble light in
  [ForceMerging.md](ForceMerging.md#the-bubble-light).)
* Getters (`getOutput` / `getReach` / `getFocus` / `getDistribution` / `getWidth` / `getTeam` /
  `getShellAlpha` / `getMergeable`, plus `getBubbleBounds`) read the LIVE instance state, valid
  immediately.
* `getEquilibriumRadius()` — the pressure-aware CURRENT bubble radius: the closed-form iso profile at
  the widest station with the threshold raised from iso to `max(iso, pressure)`. **An AVERAGE** — the
  true surface sits closer on the enemy-facing side — and it inherits the readback latency. 0 = no
  bubble survives. The Game player's shield and the unit damage test read it.

#### Readbacks: `getAppliedForce()` and `getPressure()`

`getAppliedForce()` is the opposing teams' field pressure integrated over this emitter's
own bubble, `getPressure()` the mean opposing field strength.

* **The DEFAULT source is the
  CPU pressure bake** (`bakedReadback`, run inside the upload jobs): the `force_emitter.cs`
  integral mirrored as a centre tap plus a planar ring of 8 (16 above 20 m reach) bilinear taps at
  0.35 × reach at the bake height, each weighted by the emitter's own normalized field, force =
  Output × mean(w × −∇), pressure = mean(opposing) — same units, same "Force gain", ~3 frames
  latent. **No GPU work per emitter, and a merged member needs no upload at all.**
* `setAnalyticReadback(true)` (`AnalyticReadback true` in a `Component Force`) keeps the GPU
  integral for bubbles that leave the ground band — the projectile prefabs — by setting
  `FORCE_FLAG_READBACK`, the only slots `force_emitter.cs` does not exit on at once.
* The bake being disabled or unpublished falls everyone back to the GPU path.

### `ForceQuery`

`createQuery(pos)`, `MAX_FORCE_QUERIES` 1024. `setPosition` is pass-safe, so a
query can RIDE a moving unit. **No game code holds one** — the player's territory / density readout
and the structures' territory drain are `sampleBakedField` taps (its `field` is the strongest team's
φ, the density readout). The testbed's debug query spawner is the only user.

`Result{ owningTeam, inside, ownField, opposingField, valid }`. **`ownField` is written even when the
point is inside no bubble**, so it doubles as the density readout — `density()` returns it, and the
debug density view heat-maps it.

## Active gate

`setActive(false)` keeps the INSTANCE and every parameter and shrinks the field out over the
activation ramp (below); once dark **its renderer slot goes back** (skipped by the grid, draw,
compute and bake), no readback (force and pressure read zero), evicted from merging and never a
merge candidate. The next `update()` that sees it active mints a fresh slot (if it lost one) and
uploads it in the same frame. Pass-safe like `setOutput` — the setter only writes the bool, and the
slot churn itself runs serially in `update()`.

**A dark emitter costs one read per pass, no write.** Both passes that own a rest-state reset — the
`"Force upload"` loop and the merge's `refreshBubbleBounds` — write it ONCE and set their own flag
(`EmitterInstance::uploadSettled` / `boundsSettled`, in the instance's FIRST cache line beside
`generation` / `active`); later frames reject on that line alone, like the bake-box pass does. The
pass clears its flag the next time it sees the emitter live. **A new per-frame pass over `m_emitters`
must reject dark emitters from the first line too** — on a big co-op map most instances are dark.

**The World's SIM LOD drives it by tier** — "Game/Sim LOD/Force bubbles max tier (3 = always)",
default 1. See [`Docs/Context/Entity/SimLod.md`](../Entity/SimLod.md).

### The activation ramp

**A bubble GROWS in, never pops:** `EmitterInstance::ramp` is 0 while gated off and climbs to 1
over "Force/Activate ramp (s)" (0.6) once active, and every field consumer reads
`liveOutput(inst) = output × ramp` — the GPU upload, the iso bounds (so the bubble, and with it
the bubble light's radius and intensity, grow from nothing), the merge weights and the readback
split. `getOutput()` still returns the SET output. The tier edge and a fresh spawn (a
ForceComponent starts inactive until the gate first decides) both ramp up; **deactivation ramps
DOWN the same way** — a gated-off emitter drops any merge state at once and is never a candidate,
but keeps a shrinking OWN bubble (and its light) until the ramp reaches 0, and only THEN hands its
renderer slot back.

## Live team count

`setNumTeams(2..8)` is a **GAME-MODE setting, not a tweak** (co-op = 2, PvP default 8). Call it
before the mode's world spawns.

`MAX_FORCE_TEAMS` (8) stays the CAP: the UBO colour array size, and the "outside every bubble"
sentinel.

The live count rides `ForceFieldParams::numTeams`, and the renderer detects the change in
`setForceFieldParams` — one device idle, the `useGrid`-toggle pattern — then:

* recompiles every force shader with the per-pipeline `NUM_FORCE_TEAMS` define, so all per-team loops
  and phi arrays size by it (**2 teams = a quarter of the 8-team accumulation**);
* remakes the team-sized resources: the shell volume (ONE RG16F 3D texture at ≤ 2 teams, ONE RGBA16F
  at 3–4, two RGBA16F at 5+) and the CPU-bake readback.

> The shell volume is sized so that **one fetch reads every team's φ up to 4 teams**. **The image
> format (`createShellVolume`) and `force_shellbake.cs.glsl`'s layout qualifier both follow
> `NUM_FORCE_TEAMS` and must stay in step**; a team change recreates the volume and reloads the
> shaders together. RG16F image stores need `shaderStorageImageExtendedFormats`, which `Device`
> enables with every other supported core feature (`createShellVolume` asserts the format support).
> The shell FS reads only channels < the team count. At ≤ 4 teams the second view slot is null and
> bindings fall back to view A.

Emitter and query team values clamp below the live count.

## The baked pressure field

"Force/Bake" tweaks. **THE readback path for every ground consumer**: swarm units, the player's and
structures' territory, and — through `bakedReadback` — every emitter's own force/pressure. Any
number of consumers sample field force and exposure with a plain bilinear tap and NO per-consumer
GPU slot; `force_emitter.cs` only integrates `AnalyticReadback` emitters (projectiles).

1. `buildBakeChunks` selects at most `MAX_FORCE_BAKE_CHUNKS` (512) **16 m XZ chunks** from the live
   emitters' and groups' support boxes — conservative output-line AABBs plus transition and group
   spheres. 512 chunks cover ~131k m². Hitting the cap prints once, the `Chunks (stat)` tweak shows
   the count, and dropped chunks read zero.
2. `force_bake.cs` evaluates **16×16 samples per chunk** on a corner-aligned world lattice at 1 m
   spacing — so unit-shield bubbles stay resolved — holding ALL team φ values per sample, at
   "Sample height" (default 1 m, where bodies live).
3. `publishBake` copies the slot's readback **WITH the chunk list it was evaluated for**
   (`ForceBakeReadback` pairing; per-slot lists are stored at upload).

### `sampleBakedField`

`sampleBakedField(pos, team)` → `FieldSample{ valid, inside, owningTeam, field, opposing, opposingGradient }`
from ONE 2×2 bilinear fetch. The gradient is the analytic derivative of the bilinear patch, and it is
planar (XZ).

**A position outside every chunk reads as ZERO field — correct by construction**, since the chunks
cover every support box. Worker-safe between updates; ~3 frames latent end to end.

**The bake is ONE horizontal slice at "Sample height": `sampleBakedField` ignores the
position's Y.** On terrain a consumer above or below the slice reads the slice, not its own height (the co-op
sandbox world moves the slice to its Base and adds a planar bubble test: The field test on terrain in
[`Docs/Context/Game/CoopLight.md`](../Game/CoopLight.md#the-field-test-on-terrain)).

### The bake passes

In the `"Force bake"` scope of `update()`:

* `"Force bake boxes"`: a per-emitter `runPass` (grain 256, inline under 512) rasterizing support boxes into a `PerWorker`
  **stamp-cleared open-addressing key set** (`BakeKeySet`: no per-frame clear, no sort — a first-seen key lands in the slot's
  `unique` list); then a serial merge of the slots' unique lists through one more such set, capped at `MAX_FORCE_BAKE_CHUNKS` by
  keeping the chunks nearest the covered set's CENTROID (**never the sorted tail: the key packs `bx` as uint32, so negative X
  sorts last and a tail cut would blank a whole half-plane**).
* `"Force bake publish"`: the paired readback copy fans out per chunk (`"Force bake copy"`) into a buffer sized ONCE to the cap;
  the lookup is a **dense uint16 grid over the chunks' bounding box** (O(1) per bilinear corner; a sorted-key binary search past
  `MAX_BAKE_GRID_CELLS`), built in O(chunks).

## `ForceComponent` (lives in Entity)

`Component Force` in a `.pre`: `Team` / `Output` / `Reach` / `Focus` / `Distribution` / `Width` /
`Centered` / `Mergeable` / `AnalyticReadback` / `BubbleLight`, plus local `Direction` / `Offset`. Demo:
`Entities/SphereField.pre`.

* Keeps its emitter on the entity's world transform. **Not frozen-gated** — placement, not
  simulation.
* `Centered` (default true) pulls the emitter back `Reach/2` so the bubble centres on the entity.
* **Reach is in world units, unscaled by the entity.**
* No authored on/off — scripts use `setOutput(0)`.
* Spawns DARK: the World's SIM LOD gate owns `setActive` from the first visit, so a bubble never holds a GPU slot before its entity has a tier.
* Script access is the `entityGetForceComponent` / `forceGet*` / `forceSet*` handle ABI, exposed in
  the DSL as `self.force.*`.

## Tweaks

Registered by `Settings::registerForce` (`Code/Settings/Private/Force.cpp`).

| Group | Entries |
|---|---|
| `Force` | Enabled, Iso threshold (0.01), March steps (10), Use grid, Force gain (5), Activate ramp (0.6 s), Emitters + GPU slots (stats) |
| `Force/Bake` | Enabled, Sample height (1 m), Chunks (stat) |
| `Force/Shell` | Alpha (0.5), Min screen radius (3 px), Full-detail radius (160 px), Sampled tier radius (18 m), Volume view margin (10 m), Union march, Union half res, Union jitter, Union step (1.5 m), Union max steps (8), Visible bounds iso frac (1.0), Interior alpha (0), Backface alpha (1), Rim power (3), Rim intensity (1.5), Junction smoothing (0.5) |
| `Force/Glow` | Contact intensity (0.33), Contact width (0.15), Contact wall alpha (0.5), Geometry distance (0.5 m), **Bubble light** (on), Bubble light intensity (2 × radius²), Bubble light range (2 × radius), Bubble light height (0.8 × radius), Bubble light fade (0.5 s), Bubble light white mix (0.2), **Bubble light merge** (on), Bubble light merge distance (0.5 × radii), Bubble light merge min range (32 m), Merged lights (stat) |
| `Force/Pattern` | Scale (0.6 /m), Scroll speed (0.3), Intensity (0.5) |
| `Force/Teams` | Per-team shell colour |
| `Force/Merge` | Enabled, Join distance (0.5), Leave distance (0.85), Cover spread/radius scale (1/1), Cover scale (0.85), Cover margin (0.2 m), Max group radius (**8 m**), Max members (255), Min members (2), Summed output fraction (0.2), Member readback, Smooth time (0.3 s), Blend time (0.5 s), Leave from group sphere (0.5), Groups + Merged emitters (stats) |
| `Force/Debug` | Draw emitters, Draw merge groups, Draw queries, Density view, Log tier classification, Density range (2) |

`junctionSmoothing` is a smooth-max width rounding the crease where shells meet the equilibrium wall.
**Queries use the same function, so the gameplay inside-test always matches the drawn surface.**
