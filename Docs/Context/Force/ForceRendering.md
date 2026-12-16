# Force: the renderer side

How the forcefield bubbles are drawn and evaluated on the GPU: the emitter upload and its partition, shell culling and march LOD,
the sampled shell tier (baked field volume), the union march and its half-res pass, the draw-box shrink, the emitter hash grid, the
force compute passes, and the shell alpha.

**Code:** `Code/RendererVK/Private/Pipeline/ForceFieldPipeline.ixx` / `Code/RendererVK/Private/Pipeline/ForceFieldPipeline.cpp` (`RendererVK:ForceFieldPipeline`),
`Code/RendererVK/Private/Data/ForceFieldState.ixx` / `Code/RendererVK/Private/Data/ForceFieldState.cpp`, `Code/RendererVK/Private/RendererRecord.cpp` (`recordForceCompute`,
`recordForceMarch`); shaders in `Assets/Shaders/Force/`; tweaks `Force`, `Force/Shell`, `Force/Glow`, `Force/Pattern`.

**See also:** [CONTEXT.md](CONTEXT.md) (the field, the shader rule for the phi arrays, the live team count that sizes the
resources, the tweak table), [ForceMerging.md](ForceMerging.md) (merged bubbles, the bubble light).

## Slots and readbacks

`MAX_FORCE_EMITTERS` is 8192 (64 B each) — **held by ACTIVE emitters only**, see the Active gate in
[CONTEXT.md](CONTEXT.md#active-gate).
Emitter and query slots are main-thread with a free list and retirement; readbacks are slot-indexed,
so slots never re-pair with stale results. **That retirement window is what makes the gate's slot
recycling safe:** a slot released this frame cannot be re-handed out until every frame that could
still deliver its readback has drained.

## The upload partition

`ForceFieldPipeline::upload` classifies every ACTIVE slot ONCE, in one sweep with one `shellVisible`
test per emitter, into:

```
[ sampled-tier drawable | analytic drawable | non-drawn field | PASSIVE tail ]
```

and sets the draw `instanceCount`s from the bucket sizes. **Compute dispatches keep the full
counts** — a non-drawn emitter still has a field.

### Shell draw culling

Upload-time CPU, **desktop only — VR skips it**, because the centre frustum is the wrong eye's.

A drawable shell outside the centre-view frustum, or whose projected proxy radius is under
"Min screen radius (px)" (3), compacts into the non-drawn partition: field, grid and readbacks
untouched, only the ray-march draw skipped. The bounding sphere mirrors `forceEmitterBounds`, and
camera-inside never size-culls.

### March LOD

The FS's step count tapers linearly with the proxy's projected size below "Full-detail radius (px)"
(160), floor 8. 0 = off.

## The draw

Rendering is one instanced draw of unit cubes (the decal pattern) whose FS ray-marches the field
through the emitter's reach box, bisection-refines, and does a manual reversed-Z depth test.
**OWNERSHIP DISCARD dedups merged bubbles.**

Shading is the shared include `force_shell_shade.inc.glsl`; `forceShadeHit` / `forceShadeWall` take
an `ownerIdx` (per-proxy `v_emitterIdx`, or the crossing's dominant emitter in the union pass). **The
union pass needs NO ownership discard** — one march owns every crossing — it only skips crossings
whose dominant emitter is sampled-tier, since those proxies draw themselves. With the union off
(VR or tweak) the proxy draw spans both partitions.

### Draw order: the last scene stages

**"Force shells" and "Force union blend" are the LAST scene stages**, after the far-tree, cloud and fog applies:
those volumes write no depth, so drawn before them a bubble was covered by every cloud and far tree in front of
the terrain behind it. Bubbles stand near the player, in front of both; the opaque depth test still hides them
behind terrain and buildings, and the fog no longer lies over them.

### Draw-box shrink

"Visible bounds iso frac", default 1.0; 0 = off.

`packVisibleBounds` (`Code/Force/Private/ForceSystem.cpp`, inside `buildEmitterGpu`) packs each emitter's closed-form OWN iso
extent — evaluated at iso × the frac, the merge slack for two sub-iso fields summing past iso — into
`teamFlags.w`. `forceVisibleBounds` then shrinks the proxy VS, interval FS and shell FS march boxes,
**so a weak bubble in a full-size reach box costs its actual size.**

**The FIELD keeps the full support everywhere** — grid insert, bake fits and CPU mirrors all stay
`forceEmitterBounds`.

## Sampled shell tier (the baked field volume)

"Sampled tier radius (m)", default 18, min 1 (the tier is always on; no qualifying emitter = no bake dispatch).

Emitters whose **VISIBLE bubble radius** is at or above it march a BAKED FIELD VOLUME instead of the
analytic candidate loop.

> The metric is `forceEmitterVisibleRadius` — the iso-shrunk draw box's bounding half-extent — **NOT
> the authored Reach**, which the merge's group and transition spheres make near-constant across
> all shield sizes. The SAME metric drives the upload partition, the bake-volume fit and the union's
> ownership skip.

* 3D textures (team-sized: one RG16F at ≤ 2 teams, one RGBA16F at 3–4, two at 5+; see Live team count in
  [CONTEXT.md](CONTEXT.md#live-team-count)), `FORCE_SHELL_VOLUME`
  128×48×128, holding all team φ. ONE set, serialized by an acquire barrier, GENERAL for life.
* Written by `force_shellbake.cs` each frame — indirect dispatch, x = 0 when no emitter qualifies, so
  the CB is cached — with the FULL analytic field, small-bubble deformation included.
* Refit each frame in `buildUboForce` over the union of the large DRAWABLE emitters' support boxes,
  **CLIPPED in XZ to the camera's view footprint** — the four corner rays hit the union's height
  band, their XZ box plus "Volume view margin (m)" (10; 0 = unclipped) bounds the fit. **Fixed
  texels mean the resolution self-adjusts**, and with the clip it follows the ZOOM rather than the
  spread of every large bubble in the world (unclipped, one far off-screen bubble halves an on-screen
  shell's resolution). Outside the fit the volume reads clamp-to-border black = zero field; that
  boundary lies outside the view by construction. A corner ray that misses the band (free-fly camera
  at the horizon) or VR leaves the union unclipped.
* On this tier the hit BISECTION and NORMALS also read the volume — **the surface being refined IS
  the trilinear field, so its gradient matches exactly** — while ownership dedup and the shading
  colour/alpha accumulate stay ANALYTIC, since they need per-emitter identity and shell alpha the
  volume does not carry.
* **Trilinear iso-surface error is O(h²·curvature)**: centimetres on large bubbles, which is why
  SMALL bubbles stay analytic — the fixed-size volume cannot resolve them.
* Draw set bindings 5/6 are the volumes.

## Union march

"Union march" on by default, with "Union step (m)" 1.5 and "Union max steps" 8. Desktop only, and the
density debug view forces it off.

**The ANALYTIC tier becomes ONE march per pixel:**

1. The analytic proxies draw ONLY into an interval pass — its own RG16F render pass, begun/ended in
   the primary before the scene stages ("Force intervals"; a secondary cannot begin a render pass)
   around a CACHED render-pass-continue secondary holding the draw (`Renderer::recordForceMarch`,
   re-recorded only on invalidation), gated on the force enable like the compute and the two scene
   stages: shell VS + `force_interval.fs` **MIN-blend**
   `(tEntry, −tExit)` per box (`colorBlendOp eMin` is a `GraphicsPipelineLayout` field), cleared to
   fp16-max, ending SHADER_READ_ONLY.
2. A fullscreen triangle (`composite.vs` + `force_union.fs`, indirect vertexCount 3 or 0) marches
   each covered pixel's union interval ONCE, `steps = length/stepSize` capped. **The step GROWS with
   distance so far pixels never march finer than ~2 px.**

That kills the overdraw × march term where small bubbles stack.

**Empty-space skipping:** a force-grid cell with no candidates PROVABLY holds ZERO field — every
emitter inserts into every cell its support overlaps — so the sample is a constant and the index
jumps past the empty stretch **with the bracket start moved there** (a bracket spanning the skip
would cost the bisection its accuracy at the next bubble's entry).

**Other union details:** the cell hash probe is cached per cell segment (`forceSampleFieldCell`
re-probes only when a step crosses a 16 m boundary); "Union jitter" (OFF by default, rebuild-class —
the define compiles it out) turns step banding into static per-pixel spatial noise, with no temporal
term so nothing shimmers with TAA off; both marches break on `accumAlpha ≥ 0.98`; and the union's
bisections run 5 iterations where the shell FS keeps 6 for cross-proxy hit matching.

### Half resolution

"Union half res", on by default, a REBUILD-CLASS toggle like Use grid: flipping
it idles the device, re-sizes / creates or destroys the targets, and re-injects
`FORCE_UNION_UV_SCALE`.

* Interval and march targets are swapchain/2; both FS map `gl_FragCoord` back to full uv with the
  injected scale, and the cached secondaries carry halved viewport and scissor.
* The march renders into its own RGBA16F pass ("Force union march", cleared 0, no blend, ending
  SHADER_READ_ONLY), split the same way (pass in the primary, draw in its own cached secondary),
  right after the interval pass (not recorded or executed in full-res mode). Both passes run AFTER
  the "Scene opaque" stages: the march samples THIS frame's scene depth (there is no depth prepass),
  which is then parked in `SCENE_DEPTH_SAMPLED_LAYOUT` — see Frame order in
  [`Docs/Context/RendererVK/Frame.md`](../RendererVK/Frame.md).
* The `"Force union blend"` scene stage (`force_union_upsample.fs`) composites it **depth-aware**:
  2×2 bilinear weights × relative depth similarity, where each half texel's representative depth is
  the full-res depth at its own march uv — the exact value it clamped against — with a nearest-depth
  fallback when all four sit across a silhouette.
* OFF: full-res interval target, the march draws directly into scene colour, and NO march
  framebuffer exists.
* **VR is untouched** (its union indirect is 0). In half-res mode the march pass still runs as
  clear-only, so the march image's layout transition always happens.

## The emitter hash grid

**Built on the CPU, off the main thread** (`ForceFieldPipeline::buildGrid`
in the renderer's "Force grid job", kicked by the App loop right after `forceSystem.update` — the
last writer of the emitter slots — together with the light grid's merge; `Renderer::kickGridBuilds`):

* A uniform emitter hash grid per frame at `FORCE_GRID_CELL_SIZE` **16 m** — the FORCE grid's OWN
  size, finer than the shared `hash_grid` `GRID_SIZE` 32 the light grid keeps, because gather cost
  scales with small emitters per cell and a swarm packs dozens into a 32 m cell. **EVERY emitter
  inserts** — no big-emitter bypass list — which is what makes "an empty cell holds zero field"
  provable. A map-scale emitter therefore floods grid cells; "Use grid" off is the fallback for
  such authoring extremes.
* The job runs the compaction (`upload`), then a parallelFor over the compacted field emitters
  claims each one's cells in the lock-free `GridClaim` table (shared with the light grid; the GPU's
  hash bit for bit) and appends `GridTouches`; a serial counting sort assembles the fixed-size cell
  records, and `uploadGrid` writes them plus the hash table straight into the host-visible buffers
  every force shader reads. **There is no insert shader** (`force_grid.inc.glsl` is read-only).
  Growth is exact and synchronous: the job reports the demand (failed claims counted), and
  `joinGridBuilds` in present grows + re-records + uploads on the main thread only when it did not
  fit.

## The compute passes

`recordForceCompute`, after the light grid:

* `force_emitter.cs` integrates opposing pressure with a **13-sample integral**; a centre-only tap
  reads zero when big bubbles press rims.
* `force_query.cs` evaluates the query points. Readbacks are host-visible.
* "Use grid" off = brute-force scan of every emitter per evaluation — the A/B correctness check.

`force_bake.cs` (the ground pressure field) is described under "The baked pressure field" in
[CONTEXT.md](CONTEXT.md#the-baked-pressure-field).

## Shell alpha (`ForceEmitter::setShellAlpha`)

`outputParams.y`, default 1. **It scales the WHOLE look of the shell**: its base alpha, the interior dome, the
geometry glow's alpha and the additive lift (`forceShadeHit`), and the bubble light (`stepBubbleLight`) - so a faint
shell is faint as a whole (the co-op game's fields that sleep by day). Only the contact term against an enemy field
keeps its weight. **0 SKIPS the ray-marched shell draw entirely while the field stays
live** — it still deforms other bubbles and serves force, pressure and query readbacks. The intended
use is a huge invisible field whose proxy box would otherwise become a full-screen march.

**Invisible fields also never TINT other shells.** Shading weighs team colour and contact glow by
alpha-scaled fields (`forceAccumulateVisible`), and an equilibrium wall against an invisible side
reclassifies as the visible team's SKIN — shaded and owned by that team — because the invisible proxy
never rasterizes, so pane-classified walls would silently drop.
