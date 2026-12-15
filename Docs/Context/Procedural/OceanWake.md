# The wake field: ripples, bow waves and splashes of bodies in the water

> Part of the Procedural documentation ([`Docs/Context/Procedural/CONTEXT.md`](CONTEXT.md)) — read that first, then
> [Ocean.md](Ocean.md).

What the BODIES in the water do to its surface: a walking unit's ripples, a hull's bow wave and wake, splashes, and the depression of the
surface under a hull (the water mesh itself moves; the foam field takes the churn). The ocean, the rivers and the lakes draw it.

**Code:** `Assets/Shaders/Ocean/ocean_wake.cs.glsl`, `ocean_wake.inc.glsl` (`oceanWakeAt`), `OceanSimulationPipeline` (RendererVK:
`prepareWakeFrame`, `advanceWakeField`, `record`), `Renderer::addDisturber` / `addWaterSplash`. Tweaks "Ocean/Wake": `OceanWakeParams` =
`Globals::settings.oceanWake` (Settings.Render).

**See also:** [Smoke.md](../RendererVK/Smoke.md) (the same disturbers push the smoke), [OceanShading.md](OceanShading.md) (the foam field
that takes the churn), [Ship.md](../Game/Ship.md) (the ship's hull).

## Rules

* **WORLD metres and real gravity, not the ocean's model units**: the bodies are the world's.
* **NOT IN THE CPU BUOYANCY MIRROR, on purpose**: `sampleWaterHeight` is the FFT field alone. A body does not float on its own wake (a
  feedback loop through a 2-frame readback), and the ship's float height reads the mirror. The cost: a small body does not bob in a
  ship's wake.
* **Not there:** the land (a wave goes on under a shore or a thin spit of land; only water draws it); the terrain film and the far light
  river ribbons; the wave march, the underwater fog boundary and the particles' water test (they read the FFT field alone); the culls'
  bounds (padded by the FFT displacement only); a body's turn within a step, and its pitch and roll.

## The disturbers (`Renderer::addDisturber`, `addWaterSplash`)

`Renderer::addDisturber(RendererVKLayout::Disturber)`: ONE record per body per frame, shared with the smoke (The disturbers in
[Smoke.md](../RendererVK/Smoke.md)):

* the body's box (centre, half extents, yaw, corner radius) and its velocity;
* `waterSurface` (the water's world Y at the body, `PhysicsWorld::sampleWaterHeight`; `DISTURBER_NO_WATER` = not in the water);
* `air` (the smoke's share);
* `press` (0..1: how much of its volume shows as a depression: a hull 1, legs 0);
* `wake` (a scale on its waves).

`Renderer::addWaterSplash(position, radius, depth)` is a ONE-SHOT disturber: a dent with a ring around it.

Any thread, at any time between two presents: the list is a CPU array in `FrameSubmission` (`MAX_DISTURBERS` 1024, the tail drops) that
present reads and then empties.

### The feeds

* `PhysicsComponent::disturbWater` (Entity): every dynamic body with buoyancy, every frame while its `wet` bit is set. `applyBuoyancy` sets
  the bit (the body's bottom under the surface, its top not sunk deeper than the body is tall), so a body on land pays nothing, and the
  SIM LOD's buoyancy gate is the disturber's gate. One water sample and two box3d reads per wet body per frame. A locked body (a unit, the
  player) has `wake` 0.4: legs, not a solid column. The edge dry -> wet with a fall over 1.5 m/s makes a splash.
* `GameShip::disturbWater` ([Ship.md](../Game/Ship.md)): the hull's tiers and the keel as boxes, `press` 1.
* `GameProjectileComponent::drawImpactLights`: an impact on the water, or on the bed under at most 3 m of it, makes a splash.

## The levels and their wave speeds

### The windows ("Texel (m)")

`OCEAN_WAKE_LEVELS` (3) levels of `OCEAN_FFT_SIZE`² texels around THE SCENE FOCUS, level l's texel = "Texel (m)" x 4^l (0.2 / 0.8 / 3.2 m:
102 m / 410 m / 1.6 km), on whole texels (`advanceWakeField`, in the UBO build). They follow the focus only while the sim clock runs: a
paused simulation holds its state where it is.

### The levels are bands ("Wave speed")

**THE LEVELS ARE BANDS, AND THE SURFACE TAKES THEIR SUM.** Each level is a wave equation on (height, vertical velocity) with its OWN wave
speed. AT REST: a deep-water wave 8 texels long, x "Wave speed" (1.6 / 3.2 / 6.3 m/s). So short waves go slowly and long ones fast, as on
real water, with a 5-tap stencil per texel. One wave speed for all levels gives ripples that leave a walking unit at the speed of a
ship's wake.

### The speed follows the fastest large body ("Wave front angle (deg)")

**A LEVEL'S WAVE SPEED FOLLOWS THE FASTEST LARGE BODY IN ITS WINDOW** ("Wave front angle (deg)", 60; `m_wakeSpeed`, `prepareWakeFrame`):
the body's speed x the sine of the angle, never under the rest speed.

* **Why**: a body faster than a level's waves leaves them behind as a V whose half angle has the sine wave speed / body speed, with all
  the pushed water on the V's front: at the rest speeds a ship at 20 m/s keeps its waves within 9 - 18 degrees of its track, and they are
  gone 20 m from the hull, inside its foam. With the speed tied to the body, its bow wave is a V of that angle at any speed, and it
  reaches 80 m and more.
* The body = the fastest of the ones at least half as large as the largest in the window (a unit that runs past a ship at rest does not
  count).
* The speed rises to a faster body's within half a second and falls back over several (the waves on their way keep their speed).
* **Its cap is the level's stability bound at the LONGEST step** (0.5 x texel x 30: 3 / 12 / 48 m/s), not at the frame's own step: the
  waves do not go faster at a higher frame rate. So level 0 (the finest ripples) stays slow under a ship, and a level's front is narrower
  than the angle past its cap / the angle's sine (level 1: 14 m/s, level 2: 55 m/s).

## A body's footprint: the depression and the source

**A body is its FOOTPRINT** on the surface (a rounded rectangle) x how deep its bottom reaches under the surface (at most its height; a
body all under the water fades out). F(R) = that depth inside the footprint with an edge R wide, x a volume rule (a body much smaller than
R has the share (inradius / R)², not a disc of R). The softnesses are 1.5 level-0 texels x 2^k. A level takes F at its own softness LESS F
at the next level's:

* **the depression** = that band x `press` x "Hull depression", taken off the level's height. The sum over the levels a point lies in is
  the sharpest F they hold: the hull's exact outline near the focus, a softer one far away.
* **the source** = the band of F at twice the softness, NOW less where the body was a step ago (its velocity x dt), x "Strength" (1.5),
  added to the height. The water a moving body pushes aside piles up ahead of it and is missing behind it; the wave equation carries both
  away: the bow wave and the wake. A body at rest makes no wave, and a stamp that comes or goes makes none either (no state per body). Per
  softness the LARGEST footprint counts, not the sum: the boxes of one hull overlap.

## The step (`OceanSimulationPipeline::record`, `ocean_wake.cs.glsl`)

Beside the column FFT with no barrier between them; one invocation per texel per level:

1. the last state from the other ping/pong layer at xy + the texels the window moved;
2. the stamps of the texel's BIN;
3. the wave step (symplectic Euler; dt = the sim delta, at most 1/30 s: a lower frame rate makes the wake slower, not unstable);
4. a soft limit at "Max height (m)" (3: h / sqrt(1 + (h / max)²));
5. the damping ("Damping (per wavelength)", 0.07: short waves die sooner in time, all after the same number of wavelengths - a level-1
   front falls to a third over about 100 m, a level-2 front over 400 m);
6. the window's outer 24 texels take the waves away (no reflection).

It writes the state (`RG16F`, layer = level x 2 + slot, as the foam's) and **the maps' wake layer**
(`3 x CASCADES + FOAM_LEVELS + level`): x = the height to ADD to the surface, yz = its slope, w = the CHURN (below). The blit mips it with
the rest, so every maps sampler reads it, with no new binding.

### The step's cost rules

39 registers, 6.0 KB; 55 / 7.0 KB before them; the numbers are the pipeline statistics'.

* **What a texel does not change is worked out on the CPU** (`WakeStamp`, `WakeLevel`): a stamp holds its amounts with the settings' scales
  in them (`press`, `push`, `hull`), its step back (velocity x dt, already in its own axes), its half extents less the corner radius and
  its inradius squared; a level holds 1 / (2 R) and 0.1 R² of its finest softness R (the other three softnesses are 2, 4, 8 x R: constants
  in the shader), the Laplacian's factor and 0.5 / texel. The CPU guarantees the bins' counts and indices: the shader checks none.
* **The state is read with a clamped coordinate, not a range test**: a step writes 0 to the window's outermost texels, so a clamp reads
  the rest state that a texel outside the grid must have.
* **The stamps' loop runs BEFORE the state is loaded** (only its sums stay live across it), and a stamp whose two distances are both past
  the level's widest softness is left at once.
* **A hull's distance gradient is taken right after the distance** (two values go on, not the footprint's terms): 44 -> 39 registers.
  Tried: the hull's block before the source's with the gradient inside it (47), the step-ago half of the source before the hull's block
  (40).
* **Tried and dropped: a first-order distance for "where the body was a step ago"** (the distance now + its gradient along the step, in
  place of a second distance function). It is wrong wherever the footprint curves, always to the same side: a moving body took water away
  under itself every step (a unit's net source was -2.3 against 0.0002).

## The frame: stamps, bins, states (`prepareWakeFrame`)

In present: `RendererVKLayout::WakeFrame`, one host-visible buffer per frame slot, read by device address (the cached recording holds the
slot's address: the smoke's `SmokeSimParams` pattern):

* the constants;
* the stamps (the `MAX_WAKE_STAMPS` 512 disturbers in the water inside the coarsest window, the LARGEST first);
* the BINS: per level 16 x 16 bins of 32 texels, each a count + up to 23 stamp indices (a full bin drops the smallest).

A splash goes into ONE level (the coarsest that resolves it).

Three states:

* a STEP;
* a HOLD (the sim clock stands: the pass only moves the state to the other slot);
* IDLE ("Linger (s)" after the last stamp, or "Enabled" off: the pass returns at its first read and the readers take no tap). The next
  stamp starts the field from rest.

## The readers (`oceanWakeAt(worldXZ, footprint)`)

Explicit LOD; gated by `u_ocean_wakeActive`, the weight that fades out over the last 5 s before idle:

* the ocean VS adds the height at the vertex's DISPLACED x / z, band-limited to the ring's cell;
* `ocean.fs.glsl` adds the slope at the pixel's own x / z (3 taps, folded into the slope at once);
* `river.vs.glsl` / `river.fs.glsl` the same on the dense near water (a trough keeps the waves' floor);
* `ocean_foam.cs.glsl` takes the churn as instant foam, so a wake's foam sticks, drifts and decays as a breaking crest's does.

**The readers' cost rules**: the COARSEST level first and the walk ends at the first level that gives nothing (the windows are nested,
and a sample too wide for a level is too wide for every finer one), so water outside the wake costs one window test; the mip is log2(the
footprint) less the level's log2(texel) from the UBO (one log2 a call); the window's fade is linear. The foam pass reads it first
([WaterSurface.md](../RendererVK/WaterSurface.md), THE OCEAN SIMULATION).

## The churn (foam of the wake)

The wake layer's w: > 0 = the foam it leaves, at most "Foam" (0.7: under a breaking crest's 1, so it is gone sooner and most of its life
is the bubble cloud's turquoise); < 0 = the share of the foam there that GOES.

* the water a body pushes UP per second x "Foam per speed (s/m)" (the bow's side), and a third of that where the water falls back behind it
  (the stern's side);
* the CREST of a steep wave front (its slope over "Foam slope", where the height is above 0): the bow wave near the hull;
* **none under a hull** (a body with `press`), and the foam under it goes. Without this the foam a bow makes ahead of itself stays in the
  field under the hull and comes out behind it as a solid white band as wide as the ship.
