# Smoke

> Part of the RendererVK documentation. Read [`CONTEXT.md`](CONTEXT.md) first.

The volumetric smoke. `SmokePipeline` holds THE SMOKE CLIPMAP (the density cascades around the scene focus and their GPU table), THE
SIMULATION that moves the smoke in it (sources, disturbers, explosions), THE SUN SHADOW, THE MARCH that draws it (desktop only), and THE
GROUND FOG (a fog layer on the terrain that the same march draws; its own doc). The settings are `Globals::settings.smoke` (`SmokeParams`,
"Smoke").

**Code:** `Code/RendererVK/Private/Pipeline/SmokePipeline.ixx` / `Code/RendererVK/Private/Pipeline/SmokePipeline.cpp` (under `Code/RendererVK/Private/`), `RendererState::updateSmokeFrame` / `buildUboSmoke`;
`Assets/Shaders/Sky/`: `smoke_clipmap.inc.glsl`, `smoke_sim.cs.glsl`, `smoke_ground.cs.glsl`, `smoke_march.cs.glsl`, `smoke_apply.fs.glsl`,
`smoke_shadow.cs.glsl` / `.inc.glsl`. Tweaks: "Smoke" (the march's rows), "Smoke/Clipmap", "Smoke/Simulation", "Smoke/Shadows",
"Smoke/Debug".

**See also:** [GroundFog.md](GroundFog.md) (the ground fog: its map, its step, its place in the march and in the clipmap),
[CloudPasses.md](CloudPasses.md) (the clouds' passes, whose structure the march shares), [OceanWake.md](../Procedural/OceanWake.md) (the
water's half of the disturber list), [FrameUbo.md](FrameUbo.md) (the lock sections).

## The clipmap ("Smoke/Clipmap")

The smoke lives in CASCADES: nested boxes around THE SCENE FOCUS (`Renderer::sceneFocusOrCamera`: the game's focus, or the camera's x / z at
the lower of its height and the focus ground - see The scene focus in [Lighting.md](Lighting.md); not the camera itself: a third-person camera
is metres behind the play, and a high camera is far above the ground the smoke lies on), cascade 0 the finest. Every cascade has the same
number of cells per axis and twice the cell of the one inside it, so each is twice as wide. **Smoke that leaves the coarsest cascade is
gone**; nothing exists outside it.

### The boxes: shape, height, following the focus

* **The shape** ("Cascades" 1..`MAX_SMOKE_VOLUMES` = 4, "Cascade bricks" 4..16, "Cascade height bricks" 2..16, "Finest LOD"): a cascade is
  "Cascade bricks" BRICKS wide (x and z; `SMOKE_BRICK_CELLS` = 8 cells) and "Cascade height bricks" high - a box, not a cube: the smoke lies on
  the ground. A cell is `SMOKE_CELL_SIZE` (0.25 m) x 2^LOD, the LOD = "Finest LOD" + the cascade (up to `SMOKE_MAX_LOD`). The defaults (3
  cascades of 16 x 5 x 16 bricks at LOD 0): 32 / 64 / 128 m wide and 10 / 20 / 40 m high, with 0.25 / 0.5 / 1 m cells. A change of a shape row
  waits for the GPU and makes the cascades again, EMPTY (`SmokePipeline::setClipmap`).
* **THE HEIGHT** ("Share below focus", 0..0.5): the FINEST box's BOTTOM lies that share of its height under the focus (0: at the focus; 0.5: the
  box centred on it), on the brick at or BELOW that (a bottom that rounded up would lift the smoke off the ground). **Each coarser box starts ONE
  OF ITS OWN BRICKS BELOW the finer one's bottom** (floored to its bricks first): the wider a box, the lower the ground it must reach where the
  terrain falls away from the focus. A brick is 8 cells: the step down is 4 m, then 8 m, at the default LODs (plus the floor: up to one more
  brick).
* **A finer box is kept INSIDE the coarser one** (clamped, coarsest first): the cascades' bottoms lie close together and each snaps to its own
  bricks. It may TOUCH a face of the coarser box; the readers of the coarser cascade keep their read half a texel inside it (the texture repeats
  past the face).
* **The box follows the focus in whole bricks** of its own LOD (`prepareFrame`): in x and z its middle is the brick corner nearest the focus, so
  the focus is at most half a brick off the middle. A box's first cell is always a multiple of 8 on its LOD's world grid, a finer box's faces lie
  on the coarser cascade's cell faces, and - with 4 bricks or more - a cascade lies a brick or more inside the next one.

### The textures: toroidal, mips as occupancy

* **A cascade's texture:** 3D `R16F`, density 0..1, 4 mips, GENERAL for life. The medium's extinction is density x "Extinction (1/m)".
* **THE TEXTURES ARE TOROIDAL.** A world cell lives at its index modulo the cells per axis. A box that moved keeps every cell it still holds IN
  PLACE: no copy; only the cells that came in are written (the simulation's scroll pass). A reader's texture uvw of a point = its box uvw + the
  cascade's `wrap` (the box's first cell's place in the texture), with REPEAT addressing; a trilinear read inside the box then blends world
  neighbours across the texture's seam too.
* **The mips are the occupancy.** A mip is the mean of its 2x2x2 texels (a linear blit) and the density is never negative, so a mip texel is 0
  only where every cell under it is 0. Mip 3 is one texel per brick. A box moves in whole bricks, so a brick is whole in the toroidal texture for
  any box.

### The table and the lookup (`smokeDensity`, `smokeSigmaAt`)

* **The table** (`RendererVKLayout::SmokeVolumes`: the cascade count, then `SmokeVolumeInfo` per cascade - `boxMin`, `cellSize`, `invSize`,
  `extinction`, `wrap`): one host-visible buffer per frame slot, written every frame in `prepareFrame`. **The index is the cascade and its texture
  index** in the readers' `u_volumes[MAX_SMOKE_VOLUMES]` (a cascade that does not exist holds a dummy texture; that array is rewritten per frame
  slot only after `setClipmap`).
* **THE LOOKUP** (`Shaders/Sky/smoke_clipmap.inc.glsl`; the includer defines `SMOKE_TABLE_BINDING` / `SMOKE_VOLUMES_BINDING`): a point reads THE
  FINEST CASCADE THAT HOLDS IT, faded to the next coarser one over the outer 6 cells of its box (`smokeDensity`). The two hold the same smoke
  there, because the simulation copies each cascade into the coarser one. The coarsest cascade's density is x `smokeEndWeight` (the end of the
  smoke, below). `smokeSigmaAt(p, footprint)` is the extinction at any world point as the mean over a footprint: it skips a cascade whose brick is
  smaller than the footprint (a wide sample reads a coarser cascade).

## The frame: sources, disturbers, blasts

All on main, in present (the slot's fence waited): `RendererState::updateSmokeFrame`, beside the other per-frame uploads.

* `setClipmap` from the "Smoke/Clipmap" rows ("Smoke/Enabled" off or "Clipmap/Enabled" off: no cascades).
* `SmokePipeline::prepareFrame(frameIdx, FrameParams)`: moves the boxes to the scene focus, and writes this frame slot's table, the three lists
  and the simulation's constants (`RendererVKLayout::SmokeSimParams`, one per cascade, read by the simulation's passes through a buffer device
  address: their push block is that address alone). It sets the frame's PLAN: which cascades' boxes moved, and whether the simulation steps.
  **`recordSim` must then run in this frame while `hasSimWork()`** (the primary records it, GPU scope "Smoke sim", before every reader).

### The sources (`addSmokeSource`)

**THE SOURCES** (`Renderer::addSmokeSource(position, radius, rate, heat)`, any thread after beginFrame, the first `MAX_SMOKE_SOURCES` = 32 of a
frame): spheres that add density and temperature per second. PER FRAME: a caller adds its source every frame it burns. Nothing but the debug
source calls it.

**A source smaller than a cascade's cells** (a radius under "Clipmap/Source min radius (cells)" N, at least 1.5) is widened to N cells in that
cascade, at its full rate: the sphere is read at the cells' centres, so a small one fed a cell or none by where it lay on the grid. A wider source
also gives the coarse grid a shape it can hold: smoke under about two cells wide spreads and thins within a second. The full rate is the
restriction's rule (the densest of the finer cells): a source makes the same smoke in a coarse cascade as its smoke from a finer cascade becomes
there.

### The disturbers (`addDisturber`, shared with the water)

**THE DISTURBERS** (`MAX_SMOKE_DISTURBERS` = 32): spheres in which the air takes the body's velocity. **They come from THE FRAME'S DISTURBER LIST,
shared with the water** (`Renderer::addDisturber(RendererVKLayout::Disturber)`: one record per moving body per frame, any thread, at any time
between two presents; the water's half is The wake field in [OceanWake.md](../Procedural/OceanWake.md)). `updateSmokeFrame` takes the records with
`air` > 0 inside the coarsest cascade's reach, THE NEAREST TO THE FOCUS first, each as a sphere around the body's middle (radius = its largest half
extent, strength = `air`). "Camera disturbs" adds the camera first (its position and velocity, "Camera radius (m)").

Who adds a record: the testbed's possessed player (key C; `InputControls::disturbPlayerSmoke`: its body's box and velocity) and every physics body
in the water (`PhysicsComponent::disturbWater`).

### The blasts: explosions (`addSmokeBlast`)

**THE BLASTS** (`Renderer::addSmokeBlast(position, radius, duration)`, any thread, **ONE call and not per frame**; at most `MAX_SMOKE_BLASTS` = 8
at a time, the rest are dropped): an explosion. The renderer keeps the list (`m_smokeBlasts`) and gives each blast's share of the frame's step to
the pipeline until its time (the sim clock) is over; a blast waits while there is no step.

The model is ONE thing: for the blast's time the air in the CORE (half the radius) EXPANDS, by 7 x its volume in all, so the air that was in the
core then fills the sphere of `radius` (in the open). The rate falls in a line from twice its mean to 0. **IT ACTS ON THE DENSITY ONLY** (passes 5
and 6, `blastAt` in the shader):

* the density in the core thins by `exp(-rate x dt)`. **This makes the hole**: a flow that only carries an even fog outward leaves it even;
* the density's advection takes, on top of the velocity field, the flow such a core makes in the open (rate x r / 3 inside the core, rate x R³ /
  (3 r²) outside it), less its part into the ground (`groundVelocity`).

THE VELOCITY FIELD DOES NOT HOLD THAT FLOW, so the air has no motion left when the blast is over. Tried the flow in the field, with the expansion as
the pressure solve's target, dropped: the field's own advection carried the fast flow outward, the solve built a deep low pressure at the centre
against it, and that pressure (the solve starts from the last step's) stayed after the blast and pulled all the fog back in.

A core smaller than "Source min radius (cells)" in a cascade is widened as a source is, with the same volume gained per second. The hole in the
clipmap's ground fog stays until the flow or a scroll fills it; the fog map and the marched fog outside the clipmap do not change.

"Smoke/Debug/Debug blast" makes one 12 m in front of the camera when it turns on, and the testbed's key X makes one where the view meets the world
(`InputControls`). No game code calls it.

## The simulation ("Smoke/Simulation")

Every cascade moves its density with a velocity field of its own. **One step per frame**, with the sim clock's delta (no step while paused or with
"Simulation/Enabled" off; at most 50 ms). The boxes follow the focus also without a step.

**Not there:** other obstacles (structures, rocks, trees: the smoke goes through them); a rest state (every cascade steps every frame, with or
without smoke in it); smoke outside the coarsest cascade (a source there does nothing, and smoke that the focus leaves behind is gone); and the
march's reprojection does not follow the motion (fast smoke leaves a trail at a high "Temporal blend").

### A cascade's state and the order of a frame

* **A cascade's state** (`SmokePipeline::Cascade`), EVERY IMAGE AT THE DENSITY'S RESOLUTION AND TOROIDAL: three velocity images (RGBA16F: xyz = m/s
  in world axes, **w = THE TEMPERATURE**, 0 = the air's), two pressure images, two scratch density images, and the ground map (below). Its images
  start at 0 (cleared by the first `recordSim`). One descriptor set per pass, written once: the images never change. About 32 bytes per cell: 21 MB
  for a cascade of 128 x 40 x 128 cells (the default).
* **THE ORDER of a frame** (`recordSim`): coarsest cascade first, each: THE SCROLL (if its box moved), its ground map (if its box moved, and one
  cascade per stepped frame in turn), the step's passes, a copy of the new density into mip 0. Then, finest first, THE RESTRICTION of each cascade
  into the coarser one. Then the mips of every cascade that changed.

### The step's passes (`smoke_sim.cs.glsl`)

`Shaders/Sky/smoke_sim.cs.glsl`, one pipeline per `SIM_PASS`; there is no pass 2 (7 = the scroll, 8 = the restriction, below):

* **Pass 0:** the velocity image advected by its own velocity (semi-Lagrangian): the first estimate.
* **Pass 1:** THE MACCORMACK CORRECTION of that estimate (below), then the forces: the buoyancy (up x "Buoyancy" x the temperature, down x "Smoke
  weight" x the density), the pull toward THE wind ("Sky/Wind" x "Wind scale", at "Wind drag"), the turbulence (the EXACT curl of a value-noise
  potential, so it has no divergence: `curlLattice`, 8 hashes per cell; tried central differences of three value noises, dropped: 144 hashes per
  cell; "Turbulence" / "Turbulence size"), the damping, and the disturbers; the temperature cools ("Cooling") and takes the sources' heat. Tried a
  vorticity confinement, dropped: about 49 texture reads per cell (40 % of the step's) for little visible gain.
* **Pass 3:** THE PRESSURE SOLVE: TWO Jacobi iterations (the pass runs twice), started from the last step's pressure, so the solve converges over
  the frames; the pressure is 0 outside the box (an open boundary). The pass computes the divergence of pass 1's velocity in place: no divergence
  pass and no divergence image. More iterations per step showed no difference.
* **Pass 4:** the velocity - the pressure gradient: the flow keeps its volume, so it goes around a disturber and rolls up.
* **Pass 5:** the density advected by the new velocity (+ the blasts' flow, also in pass 6): the first estimate.
* **Pass 6:** its MacCormack correction, the decay ("Dissipation"), the ground fog's floor (The fog in the smoke clipmap, in
  [GroundFog.md](GroundFog.md)), the sources (a source under the ground is lifted onto it), THE THINNING - into a scratch image.

**Where the air expands, its smoke thins** (THE THINNING, x `exp(-expansion x dt)`): the advection only carries the density, so in a flow that
spreads (behind a fast disturber, air that rises off the ground with nothing that flows in under it; the solve's two iterations do not close such a
flow) every cell reads the same dense place and the smoke multiplied. The expansion is a blast's rate in its core + "Thinning where the air
expands" x the velocity field's divergence above 0.5 / s (what the solve leaves everywhere: without that margin the fog went thin slowly, and
nothing restores it). It only thins: a flow that closes in does not make the smoke denser.

**THE MACCORMACK CORRECTION** is what keeps the detail. A semi-Lagrangian step blurs (each step is a trilinear read), so fine eddies and wisps are
gone after a few steps. The estimate is carried BACK along the same velocity; its difference to the field before the step is the step's error, and
half of it is added to the estimate. The result is limited to the range of the 8 cells the estimate was read from, so no new maximum or minimum
appears. **Tried a detail noise in the march** (erosion by a tiling noise that followed the velocity as a flow map), dropped: it reads as a texture
on the smoke, not as flow.

### How the cascades are joined: faces, restriction, scroll

**THE CASCADES ARE ONE BODY OF SMOKE.** Three rules join them:

* **In through a face:** what a cascade's advection (passes 0 and 5) reads from OUTSIDE its box is the next coarser cascade's velocity, temperature
  and density (already stepped this frame). So smoke crosses a cascade's faces both ways. The coarsest cascade has no coarser one: its velocity
  repeats the face's cell, and no smoke comes in.
* **THE RESTRICTION** (pass 8, dispatched over the COARSER cascade's cells with the finer one's set): a coarser cell inside the finer box takes the
  mean of the finer cascade's 8 cells in it (one trilinear read at their common corner), for the velocity and the temperature. The finer cascade is
  the truth where it exists; the coarser one carries the same smoke on outside it. **THE DENSITY IS THE DENSEST OF THE 8 CELLS, not their mean.**
  The mean keeps the mass, but smoke smaller than a coarser cell goes thin at once (a puff of half a cell: an eighth of its density) and was gone
  from view when it crossed into the coarser cascade. Smoke that fills its 8 cells evenly does not change. The cost: small smoke gains mass at each
  cascade it crosses.
* **THE SCROLL** (pass 7, when the box moved): a cell that was outside the last frame's box takes the coarser cascade's state at its place (the
  coarsest: nothing). A jump of a whole box, or new cascades, makes every cell new.

**THE SMOKE ENDS AT THE COARSEST CASCADE, IN THE READERS:** the lookup multiplies the coarsest cascade's density by `smokeEndWeight` (0 at its faces,
1 from 4 cells inside). The cells themselves hold NO fade. Tried the fade in the cells (the density pass set the outermost cells to 0 and faded 3
cells), dropped: every coarser mip smears it (a brick mip's texel is 8 cells) and the texture repeats at the faces, so a reader at a coarse mip saw
a band many cells wide with too little density - the ground fog had a dark frame around the clipmap. The finer cascades have no such edge; the
lookup's fade to the coarser cascade covers their faces.

### The ground is solid (the ground map)

**THE GROUND IS SOLID.** Each cascade has a GROUND MAP (2D `RGBA16F`, one texel per column of the grid, in BOX space, not toroidal): r = the
terrain's height above the box's floor, from the terrain-data cascades (`Shaders/Sky/smoke_ground.cs.glsl`, `terrain_height.inc.glsl`; "no ground"
without a terrain map); g, b, a = the column's GROUND FOG (see The fog in the smoke clipmap in [GroundFog.md](GroundFog.md)).

In the passes: a velocity cell under the ground holds no velocity; within 1.5 cells above it the velocity loses its part INTO the ground (the flow
slides along the slope; passes 1 and 4); the pressure solve takes a solid neighbour as a wall (the cell's own pressure); the density and the
temperature under the ground are 0. The map has the terrain data's resolution (metres), not the mesh's.

## The march

Three passes, the clouds' structure ([CloudPasses.md](CloudPasses.md)) at half resolution, with the clouds' image layout (colour = in-scatter +
transmittance; depth = log2 of the first smoke, of the transmittance-weighted distance and of the march limit). Active (`smokeActive`) on desktop
while "Smoke/Enabled" is on and the clipmap exists or the ground fog is active.

### 1. March (`smoke_march.cs.glsl`): intervals and steps

`Shaders/Sky/smoke_march.cs.glsl`, every pixel every frame.

* **THE RAY'S INTERVALS:** the cascades' boxes are nested, so a ray that hits a cascade hits every coarser one. One slab test per cascade gives,
  already sorted: each cascade from its entry to the finer one's entry, the finest cascade the ray hits from its entry to its exit, then each cascade
  from the finer one's exit to its own (at most 2 x the cascades - 1). Then front to back up to the farthest scene surface of the 2x2 block, "Max
  steps" or transmittance 0.02 (the rest of the range is scaled to 0). There is no max distance: the clipmap's boxes end the march.
* **THE MARCH HOLDS LITTLE OVER ITS LOOPS** (the register count, see [RegisterCounts.md](RegisterCounts.md)): each interval's slab tests
  are done when the march comes to it (`smokeRaySpan`; tried arrays of the intervals, dropped: 160 bytes of local memory per thread), and the jitter,
  the sun's light and the cascade's table row are computed again where they are used. The intervals touch, so the ground fog alone is marched only
  before the first and after the last. A sample with no sun (the night, a full cloud shadow) reads none of the smoke toward the sun.
* **THE MARCH'S TWEAKS ARE FRAME UBO VALUES** (`u_smoke_*`: albedo, step, step growth, max steps, anisotropy, local lights and their shadows, GI
  ambient, ambient occlusion; the temporal pass's blend and spatial filter), not push constants: the "Smoke" lock section bakes them into the
  shaders, and a switch or a gain that is locked at 0 compiles its path out (see [FrameUbo.md](FrameUbo.md)). The push block is the view index and
  the size.
* **The step** is "Step (cells)" x one cell of the cascade's mip that matches the LARGER of the pixel's footprint and "Step growth" x the distance,
  both at the interval's start; jittered by the temporal pass's 3x3 lattice. The density is the clipmap lookup's (`smokeDensity`) AT THAT MIP, so a
  long step reads the mean over its length and skips nothing. "Step growth" 0.01 = a step of 1 % of the distance (up to the brick mip: 8 cells).
* **No empty-space skip:** one density read per step. Tried a brick-mip test per step with a longer step through empty bricks, dropped: the ground
  fog lies in the clipmap's density, so the bricks near the ground are never empty, and the test cost a read per step. The brick mip is read only for
  a lit sample's ambient occlusion.
* The stored march limit is capped by the CLOUDS' max distance, not the smoke's: `cloud_upsample.inc.glsl` compares it with that cap.

### The light on the smoke: sun, ambient, local lights

* **The sun** (`u_sunColor` x `u_sunTransmittance` x the cloud shadow map) through the smoke between the sample and the sun, as two scattering
  octaves (the second: half the light, half the optical depth, half the "Anisotropy"), plus the ambient light.
* **THE AMBIENT LIGHT** (`smokeAmbient`, as the froxel fog's): `u_ambientColor` + the GI irradiance toward the camera / PI (`giIrradiance`: the probe
  field's sky and bounce light with its occlusion, the sky SH outside the field; bindings 13 / 14 = the probe buffer / the irradiance volume). "GI
  ambient" off: the sky SH alone (no occlusion). ONE AMBIENT LOOKUP SERVES 4 STEPS (the GI lookup is the most expensive part of a lit sample, and its
  probes are metres apart; this holds 3 more values over the step loop: 80 registers, 72 without).
* **THE SMOKE'S OWN OCCLUSION** of it (`smokeAmbientVisibility`, "Ambient occlusion"; without it a plume is evenly lit): 0.7 of the light through the
  smoke straight up (2 segments of 6 and 24 cells, read at mip 2 and at the brick mip), 0.3 through the smoke around the sample (the brick mip's mean
  density over half a brick), each as two octaves (the second: half the light through a quarter of the optical depth, so deep smoke goes dim, not
  black).
* **The smoke toward the sun** is the LARGER of two optical depths: 4 segments of 2, 4, 8, 16 of the sample's cells, each read at its middle as the
  mean over its length (the fine detail next to the sample), and the sun optical-depth volume (below: the whole way). A SEGMENT'S READ
  (`smokeTapSigma`) is the SAMPLE'S cascade at mip 1, 2, 3, 3 - no search for the cascade and no log2 per read; a finer cascade there holds the same
  smoke - or the next coarser cascade when the point is outside the sample's box.
* **THE LOCAL LIGHTS** ("Local lights": a gain, 0 = no lookup): every light of the light grid's cell at the sample (`light_grid.inc.glsl`, the forward
  pass's buffers: bindings 8 - 10), with the fog's type rules and falloff (`vol_scatter.cs.glsl` `volLightScatter`) and the same two octaves. "Local
  light shadows": the smoke between the sample and the light, the same 4 segments, cut at the light's distance - per light and per lit sample. **Not
  there:** the scene's shadow on the smoke (the sun's and the local lights': a light shines through a wall into the smoke), the smoke's shadow on the
  scene from a local light.

### 2. Temporal and 3. Apply

* **Temporal** (`cloud_temporal.cs.glsl` with `SMOKE_TEMPORAL`): no checkerboard, no wind (the reprojection does not follow the smoke's own motion),
  "Temporal blend" and "Spatial filter" from the frame UBO (`u_smoke_temporalBlend`, `u_smoke_spatialFilter`).
* **Apply** (`Shaders/Sky/smoke_apply.fs.glsl`): the scene stage "Smoke apply", AFTER the cloud / fog apply: `cloudUpsample`, then out = smoke +
  scene x T. The scene below already holds the fog, so the smoke takes the fog in front of it itself, at its weighted distance (`vol_fog.inc.glsl`
  `volFogTo`, the particles' function). The cost: a cloud or a far-tree layer in front of the smoke is drawn under it, and particles and force fields
  draw over it.

### Recording and the half-res images

**Recording.** The march and the temporal pass are the two phases of a PASS OF THE POST-SCENE COMPUTE GROUP (`recordPostSceneCompute`, "Barriers and
overlap" in [Frame.md](Frame.md); `SmokePipeline::recordMarchPhase` through `recordSmokeMarch`): no barriers of their own, GPU scopes "Smoke march"
under "Trace + marches" and "Smoke temporal" under "Temporal passes". They are recorded straight into the primary every frame. The apply is a cached
scene-stage secondary.

**The half-res images** (6 x RGBA16F: one march pair, one accumulation pair per frame slot) exist only once the march ran: `ensureImages` makes them in
present on the first active frame (a GPU wait, once per render size, and a re-record for the apply); `setRenderSize` (a render-target re-creation)
drops them.

## The sun shadow ("Smoke/Shadows")

THE SUN OPTICAL-DEPTH VOLUME: the smoke's shadow on itself and on the lit scene. One 3D image (`R16F`, 128 x 128 x 128, GENERAL for life, cleared to 0
at init so every reader can keep it bound) that holds two CASCADES stacked along z (64 slices each). A cascade is a cube in SUN SPACE around the camera
(x, y across the light, z away from the sun; "Near size (m)" / "Far size (m)"), snapped to whole texels of its own grid. **A texel = the optical depth
of the smoke between the cube's sun-side face and the texel's centre**, so the sun's transmittance at any point is `exp(-texel)`: one fetch for a
surface, a point in the smoke or a point in clear air. (These two cascades are the SHADOW volume's; they are not the clipmap's.)

* **The frame state** (`RendererState::buildUboSmoke`, in the begin-frame job): `m_smokeShadowActive` ("Smoke/Enabled", "Smoke/Shadows/Enabled", the
  clipmap exists or the ground fog casts its shadow), the cascades' boxes (`SmokePipeline::ShadowCascade`: the build's push block, world space) and the
  lookup planes `u_smoke_shadowU / V / W[2]` over a point relative to the centre view's camera, with `u_smoke_shadowActive`. Both come out of the same
  doubles.
* **The build** (`SmokePipeline::recordShadow`, `Shaders/Sky/smoke_shadow.cs.glsl`): in the primary, GPU scope "Smoke shadow", after "Smoke sim" and
  before every reader, every frame the shadows are active, the whole volume. A clear, then one dispatch per cascade with one thread per COLUMN (a line
  along the light): the column's stretch in the clipmap (its coarsest cascade's box), then slice by slice the clipmap's extinction as the mean over the
  shadow texel's footprint (`smokeSigmaAt`), accumulated. A column that misses the clipmap writes nothing. With the ground fog in the volume ("Ground
  fog/Casts sun shadow": `u_groundFog_castShadow`, a LOCKABLE switch - locked off, the fog's code is not in this shader) every column writes every
  slice: the fog's extinction outside the clipmap is one more medium.
* **The lookup** (`Shaders/Sky/smoke_shadow.inc.glsl`, the includer defines `SMOKE_SHADOW_BINDING`): `smokeSunOpticalDepth(worldPos)` /
  `smokeSunTransmittance(worldPos)`. The near cascade fades to the far one over the outer 10 % of its box; outside the far one there is no shadow. A
  point reads ONE cascade's box, so smoke sunward of the near box does not shadow a point in the near box's core.
* **The readers:** the smoke march (binding 7), and the lit core's `sunShadowVisibility` (`instanced_indirect_lit.inc.glsl`, the forward set's binding
  27, UPDATE_AFTER_BIND, written with the cloud shadow map's descriptor): lit meshes, the terrain, grass, clutter, trees, rocks, snow caps. **Not
  readers:** the fog froxels and the far field, the particles, the ocean / rivers / terrain film, the GI probes, the clouds, the far-tree volume.

## Debug ("Smoke/Debug")

"Debug source" is a smoke source 6 m in front of the camera of the frame that turns it on; it stays at that place in the world ("Debug source rate
(1/s)", "Debug source heat (1/s)", "Debug source radius (m)"). It makes smoke only while the clipmap holds it. "Show bounds" draws every cascade's box
as debug lines. "Debug blast": see The blasts, above.
