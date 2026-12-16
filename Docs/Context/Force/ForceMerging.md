# Force: emitter merging and the bubble light

How overlapping same-team bubbles merge into one group sphere (join / leave rules, the merge job and its passes, smoothing, the
membership states, readback of merged members), and the point light that every bubble carries, with its own light merging.

**Code:** `Code/Force/Private/ForceSystem.cpp` / `Code/Force/Private/ForceSystem.ixx` (`updateMerging`, `joinMerge`, `recomputeCover`, `stepBubbleLight`,
`clusterBubbleLights`, `pushClusterLights`); tweaks `Force/Merge`, `Force/Glow` ("Bubble light ...").

**See also:** [CONTEXT.md](CONTEXT.md) (the field, the handles, the Active gate, the `update()` pass order, tweak defaults),
[ForceRendering.md](ForceRendering.md) (how a group sphere or a passive member is drawn and evaluated).

## Emitter merging

`ForceSystem::updateMerging`, "Force/Merge" tweaks.

### What merges

Emitters that are **mergeable and have a bubble above iso** cluster per TEAM into persistent
`MergeGroup`s, each carried by ONE GPU sphere emitter (focus 0.5, axis up).

> **Mergeable is DEFAULT ON for every emitter.** `setMergeable(false)`, or `Mergeable false` in a
> `Component Force`, opts out. **A merged group is always a SPHERE**, so a cone-shaped emitter that
> merges loses its shape — opt such prefabs out.

Groups under `minMembers` dissolve; `Enabled` off dissolves everything.

### The cover math

```
memberCover(m, centre) = spreadScale·|m.bubbleCentre − centre| + radiusScale·m.bubbleRadius
groupRadius            = coverScale · max over members + coverMargin
```

The SAME formula feeds the target, the Merged-member floor, the Joining completion test and the
max-radius checks, so the guarantees stay consistent with whatever scaling is chosen. 1/1/1 covers
every member bubble exactly; below 1 hugs the crowd tighter at the price of member rims sticking out
near the edge.

Group output = `max(largest member's centre density, sum × sumFraction)`, so **the merged bubble is
never fainter than a member**, and reach is solved from the sphere's closed form (`sphereReach`) so
the visible radius equals the cover exactly.

The 16-station bubble profile is CACHED and only re-evaluated when a shape parameter or the iso
threshold changed — **a moving unit just translates the centre.**

### Hysteresis (join and leave)

* **Join** when the bubble centres are within `joinDistance × (rᵢ+rⱼ)`.
* **Leave** when NO other member is within `leaveDistance × (rᵢ+rⱼ)`. Below 1.0 on purpose, so the
  member's own bubble reappears while it still overlaps the group's cover — **a unit is never exposed
  on the split frame.**
* Also leaves on a team change, a lost bubble, a cleared mergeable flag, or drifting past
  `maxRadius × 1.1`.

### The merge job: off the main thread, pipelined a frame

`update()` kicks the whole `updateMerging` as ONE Normal job AFTER the upload, over this frame's
post-sim emitter state. `joinMerge()` joins it at the main-loop top, **right after the UI join and
before input or entity-change drains can create or destroy emitters.**

This is the UI-job pattern: it runs during present and the fence wait, where main has nothing to
overlap it with otherwise. (Kicking after `world.update` and joining in `update()` is a pure
main-thread wait — main has nothing between them.)

**Consequence:** the group spheres and member transitions the next upload uses are ONE FRAME behind
the emitters. That is centimetres at unit speeds, inside the cover margin, and every membership rule
has hysteresis.

**The job NEVER touches the renderer** (`present()` reads the force slot vector in that window):
`createGroup` leaves `rendererSlot` (a `RenderForceEmitter` handle) invalid and `update()` mints it on main;
`dissolveGroup` moves the handle into `m_retiredGroupSlots`, which `update()` clears.

### The passes

`runPass(count, grain, minParallel, profile, fn)` is inline under `minParallel` items — **a
parallelFor's submit + wake + join costs more than a handful of items** — and a `parallelFor` above
it. The work is **PARALLEL AND SCALED BY CANDIDATES, NOT EMITTERS**.

| Pass | Kind | minParallel | What |
|---|---|---|---|
| `"Force merge bounds"` | per emitter | 256 | Refresh the cached profile. A CANDIDATE = mergeable + has a bubble + own cover term under `maxRadius`, staged in the chunk's slot with a CAS-max of the largest join radius (float bits — positive floats order as uints). A large showing bubble light is staged in the chunk's light slot. |
| `"Force light clusters"` | **serial** | — | The light clusters (see [Light merging](#light-merging)). Runs even with merging off. |
| `"Force merge leave"` | per group | 8 | Touches only its own members. |
| `"Force merge cells"` | **serial** | — | Candidates → `(cellKey, idx)` sorted by key. **Cell = 2 × the largest join radius, so a 3×3×3 neighbourhood holds every possible partner.** |
| `"Force merge neighbours"` | per candidate | 128 | Binary-search the 27 cells, exact test `joinDistance × (rᵢ+rⱼ)`, pairs `i<j` staged in the chunk's slot. |
| `"Force merge union"` | **serial** | — | Ungrouped pair → new group; lone + group → join if it fits; two groups → merge smaller into larger. Serial because of the renderer slot API and cross-group membership moves. **Its cost is the PAIR count.** |
| `"Force merge cover"` | per group | 8 | `recomputeCover` targets plus the `dissolve` flag. |
| `"Force merge dissolve"` | **serial** | — | The sweep. |

> **Do not use the `SpatialIndex` for the neighbour search.** A `querySphere` per emitter walks the
> entity hierarchy's render-entry-filled cells: 1.6 ms/frame on main for ~100 emitters, against
> 0.04 ms for the private candidate cell list.

**Staging is OWNER-SLICED, not `PerWorker`:** a pass that stages results gets ONE SLOT PER CHUNK
(`passSlots(count, grain, minParallel)` = 1 inline, else `JobSystem::numChunks`; `prepareSlots`
grows the slot vector with capacity kept and clears the slots in use), `fn` indexes its slot by
`begin / grain`, and the serial drain walks exactly that many. Memory therefore scales with the
pass's item count, not the machine's context count, and no thread-local state is involved — the
merge passes run inside the merge job, whose `parallelFor` joins park the fiber. The one
`PerWorker` left is the bake `BakeKeySet` (a fixed 4096-entry hash table per slot — few, full slots
dedupe best; see `Code/Force/Private/ForceSystem.ixx`).

### Smoothing the group sphere

`recomputeCover` writes a TARGET sphere (centre = the output-weighted centroid of the member bubble
centres). The DISPLAYED one:

1. **FOLLOWS the members' own motion 1:1** — the output-weighted mean displacement of the members
   already in the group last frame, from `prevBubbleCenter`. A sphere merely eased on a time constant
   trails a marching crowd, and the Merged-member floor then inflates it forward, leaving a void
   behind.
2. Then eases the residual — membership jumps — over `smoothTime`.
3. **Floored by the cover of the Merged members at the displayed centre.** They have no field of
   their own, so that floor IS the coverage guarantee.

### Membership state machine

**Own → Joining → Merged → Leaving → Own.**

* While **Joining or Leaving** the member uploads an ACTIVE sphere of its OWN output whose centre and
  visible radius lerp (smoothstep over `blendTime`) between its own bubble and the group's displayed
  sphere. A linear lerp of centre and radius keeps the unit inside the sphere at every step.
* **Leaving** starts between the own bubble and the group sphere per `leaveFromGroup` — 1 = a full
  ghost copy of the group sphere shrinking onto the unit, which reads as an empty bubble left behind —
  and slides to the unit.
* **Joining** starts at the unit's bubble and only completes (→ Merged / PASSIVE) once the displayed
  group sphere actually covers it.
* A new group grows out of its larger founder's bubble. A dissolving group starts a Leaving — or
  Joining into the absorbing group — sphere for every member from where its sphere stood. A reversal
  mid-transition restarts from `blendCenter`/`blendRadius`, the sphere uploaded last frame.

### A Merged member projects no field

* A BAKE-READ member (the default) uploads nothing (flags 0, compacted out): its taps read its own
  position against the group's field, which is what unit shield logic wants.
* An ANALYTIC member with `memberReadback` (default on) uploads `FORCE_FLAG_ACTIVE | PASSIVE |
  READBACK`, compacted into a tail past `fe_count` (header `evalCount`) that **only
  `force_emitter.cs` evaluates**, for the same own-position truth.
* `memberReadback` off = the group sphere integrates (`FORCE_FLAG_READBACK` on the group) and its
  readback is split by output share among the ANALYTIC Merged members; bake-read members are
  untouched.
* **Every getter and setter keeps working while merged**; `isMerged()` tells.

## The bubble light

**Every bubble carries ONE point light** (`ForceSystem::stepBubbleLight`, "Force/Glow/Bubble
light …"): an emitter projecting its OWN bubble (Own / Leaving, `bubbleRadius > 0`) lights it at
`bubbleCenter`, and a merge GROUP lights its displayed sphere at `center` / `coverRadius` — so a
crowd of shielded units whose bubbles merged is one larger light, and the units' own lights
crossfade into it as they join (a Joining / Merged member is dark). Range = radius × "Bubble light
range (x radius)", intensity = "Bubble light intensity" × radius² (the rim brightness is the same at
every size), colour = the team shell colour mixed toward white by "Bubble light white mix".

* **The light sits ABOVE the bubble centre** by radius × "Bubble light height (x radius)": a Centered
  structure emitter's centre is inside its own mesh, where a point light is swallowed (dark, or lit
  from within under RT light shadows); the lift scales with the bubble so it stays inside the dome
  and above the mesh at every size.
* **Every light FADES** over "Bubble light fade (s)" (smoothstep-eased) in both directions, and the
  fade-out keeps playing at the last lit centre/radius after the bubble is gone (a starved emitter,
  a collapsed shield); a SIM-LOD-gated emitter is dark once its ramp reaches 0. A reused group slot
  starts dark.
* Pushed from the upload jobs as per-frame light records (`addLightInfo` with a `PointLight`, lock-free) —
  `EmitterInstance::light` / `MergeGroup::light` hold the fade state.

**`setBubbleLight(false)`** (`BubbleLight false` in a `Component Force`) opts ONE emitter out: its own light fades out
and stays dark, the field and the shell untouched (a merge group it joins still lights). For a building that carries a
light of its own — the co-op Beacon, whose beam pushes the same light in its colour (`GameMatch::tickBeacon`).

**No light count budget is needed: merging already collapses an overlapping crowd into one bubble**, and the large
bubbles that never group share their lights (below). This is the game's shield and emitter glow (there is no
`Component Light` on those prefabs).

### Light merging

A bubble over "Max group radius" never groups (the emitter buildings: lantern, great lantern), so a row of
them is a row of overlapping LARGE lights — over the light grid's 32 m, each one evaluated by every pixel of its grid
cell, traced by GI and shadow rays. **Their LIGHTS merge instead of their bubbles** ("Force/Glow/Bubble light merge",
on by default):

* **Who:** an emitter whose bubble light shows (fade > 0) with a range of at least "Bubble light merge min range (m)"
  (32: exactly the lights the grid calls large). The bounds pass of the merge job stages them in its own owner-sliced
  slots (`m_lightStaging`, beside the candidates); small lights never enter.
* **Clusters** (`clusterBubbleLights`, serial, in the merge job right after the bounds pass — merging on or off): per
  team, SEEDED, not a transitive union — the largest light seeds first and takes every unclustered light whose bubble
  centre lies within "Bubble light merge distance (x radii)" (0.5) × (r_seed + r) of its own, so a row of lanterns
  cannot chain into one light far from its ends. A window search over the candidates sorted by x keeps it near
  linear. **Ties go by POSITION, never by instance index** (indices differ between server and clients; the
  structures' positions and synced outputs do not), so every machine forms the same clusters. A cluster of one keeps
  its own light.
* **The light** (`pushClusterLights`, main thread in `update()`, after the upload pass): each member still steps its OWN
  fade in the upload pass (`stepBubbleLight` with `push` false) — so spawn fade-in, the shell alpha and the fade-out
  after a collapse all keep working per building — and the cluster pushes ONE `PointLight` from the members' records:
  position = the intensity-weighted centre of their (lifted) light positions, intensity = their SUM, range = the
  farthest member's reach from that centre (`|p − c| + range`). The far field is therefore the same as the separate
  lights, and the lit area as large; near a member the error stays small because the lights sit high (0.8 × radius)
  and the members are at most half their radii apart.
* Membership is one frame behind (the job), validated per member by its generation, so a building destroyed since
  drops out at once. A membership change swaps N lights for one that approximates them — no extra fade.

`Merged lights (stat)` under `Force/Glow` shows the cluster count.
