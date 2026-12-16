# Snow tracks (the snow deformation)

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first, then
> [Snow.md](Snow.md) (the snowpack and the depth that the tracks press).

Footprints, trails, berms and craters: feet, units, walkers and impacts PRESS the snow. This file has the two deformation
maps, the stamps, the compute pass, the readers (terrain VS / TCS / TES / FS) and who makes the stamps.

**Code:** `SnowDeformPipeline` (`Code/RendererVK/Private/Pipeline/SnowDeformPipeline.ixx`, `Code/RendererVK/Private/Pipeline/SnowDeformPipeline.cpp`), `Assets/Shaders/Terrain/snow_deform.cs.glsl`, the
readers in `Assets/Shaders/Terrain/snow.inc.glsl` (`SNOW_DEFORM_READ`), `Renderer::addSnowTrack` / `addSnowCrater`. Tweaks
"Weather/Snow": "Tracks", "Track detail range (m)", "Berm", "Track wall slope".

**See also:** [SnowLook.md](SnowLook.md) (the tracks' shading: cavity, sun shadow, wall glow), [SnowObjects.md](SnowObjects.md)
(tracks on the rock shell and the caps), [SnowShelter.md](SnowShelter.md) (the site map: the stamp's ground).

## Rules

* **Visual only** (the colliders hold no snow; what walks on the ground walks UNDER the snow surface and dents it down to its
  feet).
* **A stamp must come AFTER the begin-frame job** (`Renderer::addSnowTrack` / `addSnowCrater`: `FrameSubmission::beginFrame`
  resets the frame's list, so a call from main before `joinBeginFrameJob` is lost) - the entity pass, the game update, or main
  after the join.
* **Live** (`m_snowDeformTick.active`, `u_snow_deformPresent`) while snow lies, "Depth" and "Weather/Snow/Tracks" are on. Off,
  the next activation clears both maps.

## The two maps and the texel

* **Two maps**, R32UI, TOROIDAL around the scene focus like the site map (slot = lattice & 1023). The windows move in steps of
  64 texels (4 m / 16 m), so the centre is within a step of the focus. 8 MB.

  | Map | Texel | Window | For |
  |---|---|---|---|
  | FINE | `SNOW_DEFORM_FINE_TEXEL` 6.25 cm | 64 m | footprints |
  | COARSE | `SNOW_DEFORM_COARSE_TEXEL` 0.25 m | 256 m | trails, craters |

* **A texel** = hi16: the OFFSET from the undisturbed snow surface over [`SNOW_DEFORM_MIN` -2, +1] m (undisturbed =
  `SNOW_DEFORM_UNDISTURBED`, offset 0); lo16: the SNOWFALL (mm, mod 65536) when it was pressed.
* **The refill is at read time**: a track (offset < 0) is `min(0, offset + (u_snow_fallNow - stamp) mm)` - the snow fallen since
  fills it in, with no pass over the map. A berm (> 0) does not change.
* `u_snow_fallNow` = `m_snowfallTotal` (advanceWeather: "Snowfall" x the snow share at the camera x the game hours; reset by
  "Clear snow") in mm mod 65536.
* **The rebase**: every 30 m of snowfall the maintenance resets the refilled tracks to undisturbed (`Tick::rebase`), before the
  clock wraps and opens them again.

## The stamps (`Renderer::addSnowTrack`, `addSnowCrater`)

* `Renderer::addSnowTrack(fromFeet, toFeet, radius)` / `addSnowCrater(centre, radius, depth)`, lock-free between
  joinBeginFrameJob and present: into the frame slot's `SnowDeformer` list (`FrameSubmission`, 4096 x 32 B, by device address; the
  tail drops).
* Dropped while the maps are off and past 150 m (+ the size) from the focus the windows were placed around this frame
  (`Tick::centre`).
* A TRACK is a ball of `radius` whose BOTTOM sweeps from `fromFeet` to `toFeet`.
* A CRATER is a bowl of `radius` (<= 4 m), at most `depth` deep under the surface.

### The feeds (who stamps)

* `GameUnitComponent::tickSnow` (every role: the units and the player capsules, the collider's bottom, 0.8 x its radius, a stamp
  per 5 cm moved, a jump of 6 m or more starts a new track; a STANDING unit presses its feet again once a second, on a per-unit
  phase, or the falling snow would bury its dent).
* The testbed's possessed player (key C: `InputControls::stampPlayerSnow`, the same rule on its shape's bottom - the local
  capsule, or on a client the locally-owned player only; main calls it after `joinBeginFrameJob`).
* The carriers' walkers (Carriers.cpp, 0.3 m).
* Every projectile impact (`GameProjectileComponent::destroy` queues, `drawImpactLights` hands over the ones under 0.5 s old - a
  teardown's are dropped: radius max(0.5 x splash, 0.3), depth min(0.1 + 0.25 x radius, 1)).

## The pass (`recordSnowDeform`)

Inline in the primary after the wetness, BEFORE the grass / clutter culls and the scene; both primaries. The steps:

1. To GENERAL.
2. The MAINTENANCE on a frame whose window stepped (or after an activation or "Clear snow", or on a rebase): the texels outside
   the window the map held go back to undisturbed - one thread per texel of both maps; a scrolled-in FINE texel takes the coarse
   texel under it raw, so walking back over a trail finds it again.
3. The STAMPS (one workgroup per stamp over its footprint in both maps).
4. Back to SHADER_READ_ONLY_OPTIMAL.

A frame that records nothing (minimized, no instances) commits nothing: the next one runs the same maintenance, a pending clear
included.

### What a stamp does to the texels

* **The depth and the ground**: the stamp takes the undisturbed depth ONCE at its centre (the pack at the OPEN SKY's catch x the
  slope rule on the terrain's normal over +-1 m x the water gate) and the ground per texel (the site map's top in its window: a roof
  is a ground, else the terrain-data map).
* **Not the site catch:** every reader clamps a track to ITS OWN depth (`snowDeformApply`), and a foot stands on the true ground, so
  a press at the open depth reaches through whatever lies there. The stamp's site catch is the traced crowns alone (its own
  samplers: no canopy blend), thinner than the ground's, so under the trees a track pressed only a fraction of the snow.
* **The press**: the offset goes down to the ball's or the bowl's bottom, never under the ground: min.
* **The BERM** is pushed up in a ring of 0.6 x the radius outside it ("Berm": the share of the pressed depth, x 4u(1-u) across the
  ring; only on undisturbed or berm texels: max).
* **A deep track's wall slopes**: where the feet are deeper than the radius under the surface, the press goes on past the ball's
  edge up to the surface at "Track wall slope" (2 m per m, `u_snow_trackWallSlope`), and the berm's ring starts at the wall's top
  (the footprint grows by depth / slope). A vertical step of that depth in one texel was sampled by the tessellation's vertex grid
  into teeth along the wall.
* CAS loops (8 tries): the stamps of a frame meet in any order.
* **Skipped**: feet over the surface (in the air, on a deck), feet a metre or more under a top (inside a building), an impact out of
  the snow.

## The readers (`SNOW_DEFORM_READ`, snow.inc.glsl)

### Sampling (`snowDeformTapGrad`, `snowDeformAt`, `snowDeformApply`)

* An R16G16_UNORM view of each map (MUTABLE images: R = the stamp, G = the offset) is ADOPTED into the bindless array
  (`u_snow_deformFineTex` / `CoarseTex`).
* `snowDeformTapGrad` GATHERS the bilinear footprint (2 gathers), decodes each texel and THEN filters: hardware bilinear would mix
  the stamp clocks (an undisturbed texel's is 0), so a fresh track's edge would read as refilled.
* The shader picks the footprint (floor) and gathers at its SHARED CORNER: there the hardware's fixed-point rounding cannot pick
  another texel pair (at a texel edge a centre-based gather read one texel off - spikes on the track walls). It also gives the
  analytic bilinear slope.
* `snowDeformAt(xz)` / `snowDeformAtGrad(xz)` = the fine map inside its window, the coarse outside (crossfaded over the fine
  window's outer 5 %), faded to 0 over the coarse window's outer 5 %.
* `snowDeformApply(offset, lift)` clamps it to [-lift, 0.5 x lift]: no press under the ground, no berm on bare ground.
* **The geometry fades out** with the centre view's XZ distance (`snowDeformFade`: full within "Track detail range", none past twice
  it): farther out the vertices are coarser than the maps and a point-sampled track shows as dotted pits. A function of xz only, so
  every stage and both patches of an edge agree.

### The terrain stages

* **The terrain VS** adds it to the lift (ground, film, the control points): `out_snowLift` is a vec2 (all, the tracks' share).
* **The TES** adds the tracks BETWEEN the control points: the faded deformation at the vertex minus the interpolated tracks' share
  (0 at a corner; the same from both patches on an edge - its fixed corner order).
* **The TCS** refines over a track within "Track detail range (m)" (20; `u_snow_trackDetailRange`, lockable, 0 with "Tracks" off): an
  edge whose ends (the VS's tracks) or quarter points (taken in a fixed end order: both patches sample the same points) read more
  than 1 .. 5 cm takes up to twice its factor and a cap of at least 32 (footprints need ~6 cm vertices); a track at the patch's
  middle doubles the inner level, up to 32. The patch cull's margin grows by the residual's reach (1.5 x the corners' undisturbed
  depth). It reads the maps through binding 28 (its TCS stage).
* **The terrain FS normal** (`terrainTessPixelNormal`) tilts by the gradient (`snowDeformGradient`, NOT faded: past the geometry's
  fade the trails still shade): one tap's analytic slope where the TES's footprint is at most a fine texel, else forward differences
  over the footprint (3 taps: they low-pass the map). Also where the relief is off.

### The rock shell and the caps

**The rock shell** (the rock VS and FS) and **the caps** (the prepare: the coarse map) take the tracks too: a foot on a rock's top or
a roof stamps there, the stamp's ground being the site map's top. See The rock shell and The caps in
[SnowObjects.md](SnowObjects.md).

## Not built

Slumping (a track's walls stay sharp), puffs of snow on a step, footstep events (the tracks are continuous trenches), the grass and
the clutter bent by a track, a track on an object's snow layer, a saved or synced map.
