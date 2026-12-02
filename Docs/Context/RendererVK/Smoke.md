# Smoke volumes

> Part of the RendererVK documentation. Read [`CONTEXT.md`](CONTEXT.md) first.

`SmokePipeline` (`Pipeline/SmokePipeline.ixx`) holds THE SMOKE VOLUME STORE (the density volumes and their GPU table),
THE SIMULATION that moves them, THE SUN SHADOW, THE MARCH that draws them (desktop only), and THE GROUND FOG (a fog
layer on the terrain that the same march draws). The settings are `Globals::settings.smoke` (`SmokeParams`, "Smoke").

## A volume

A world-axis-aligned box of density in one slot of a fixed table (`MAX_SMOKE_VOLUMES` = 64). **The boxes must not
overlap** (the march composites their ray intervals front to back, one after the other).

* **The texture:** 3D `R16F`, density 0..1, 4 mips, GENERAL for life, its own image per volume. The medium's extinction
  is density x the table entry's `extinction` (1/m).
* **The grid:** a box starts on a BRICK (`SMOKE_BRICK_CELLS` = 8 cells) of its LOD's world grid and is whole bricks in
  size (1..`SMOKE_MAX_BRICKS` = 16 per axis). A cell is `SMOKE_CELL_SIZE` (0.25 m) x 2^LOD (LOD 0..`SMOKE_MAX_LOD`). Two
  volumes of one LOD share their cells, so a merge of two volumes is a copy with no resample.
* **The mips are the occupancy.** A mip is the mean of its 2x2x2 texels (a linear blit) and the density is never
  negative, so a mip texel is 0 only where every cell under it is 0. Mip 3 is one texel per brick. There is no coarser
  mip: for a box that is not a power of two in bricks, a blit below the brick is not a mean.
* **The outermost cells hold 0** (a rule for every fill), so the smoke ends inside its box. A reader still tests the
  box: a coarse mip's edge texel is not 0.
* **The table** (`RendererVKLayout::SmokeVolumes`: a count = the highest used slot + 1, then `SmokeVolumeInfo` per
  slot - `boxMin`, `cellSize`, `invSize`, `extinction`; a free slot has `cellSize` 0): one host-visible buffer per frame
  slot, written in present only when an entry changed. **The slot index is the volume's texture index** in the march's
  `u_volumes[MAX_SMOKE_VOLUMES]` (a free slot holds a dummy texture; that array is rewritten per frame slot only after a
  create or a destroy).

## The store's calls

All on main, in present (the slot's fence waited): `RendererState::updateSmokeFrame`, beside the other per-frame uploads.

* `createVolume(minBrick, bricks, lod, extinction)` makes the texture and the table entry; the density is undefined
  until a fill ran. `INVALID_SLOT` when the table is full.
* `destroyVolume(slot)` frees the slot at once; the texture is destroyed `NUM_FRAMES_IN_FLIGHT` presents later
  (`updateFrame`), with no GPU wait.
* `setExtinction(slot, v)` changes the table entry only.
* `fillNoise(slot, seed)` asks for a noise puff (`Shaders/Sky/smoke_fill.cs.glsl`). `record` does ONE fill per frame
  (one descriptor set per frame slot) in the primary, GPU scope "Smoke fill", before every other pass: the fill into mip
  0, then the blit chain. A shader reload fills the noise volumes again.

## The simulation ("Smoke/Simulation")

A volume marked `setSimulated` moves its density with a velocity field of its own. **One step per frame**, with the sim
clock's delta (no step while paused; at most 50 ms), recorded into the primary (`recordSmokeSim`, GPU scope "Smoke
sim") after "Smoke fill" and before every reader. A volume with a fill pending waits for it.

* **The state** (`SmokePipeline::SimState`, per simulated volume, made by `setSimulated`), EVERY IMAGE AT THE DENSITY'S
  RESOLUTION: three velocity images (RGBA16F: xyz = m/s in world axes, **w = THE TEMPERATURE**, 0 = the air's), two
  pressure images, the divergence, two scratch density images, and the ground map (below). Its images start at 0
  (cleared by the first step). One descriptor set per pass, written once: the images never change. About 34 bytes per
  cell: 9 MB for 64 cells cubed, 72 MB for 128.
* **The passes** (`Shaders/Sky/smoke_sim.cs.glsl`, one pipeline per `SIM_PASS`, one push block for all):
  0. the velocity image advected by its own velocity (semi-Lagrangian): the first estimate;
  1. THE MACCORMACK CORRECTION of that estimate (below), then the forces: the buoyancy (up x "Buoyancy" x the
     temperature, down x "Smoke weight" x the density), the pull toward THE wind ("Sky/Wind" x "Wind scale", at "Wind
     drag"), the turbulence (the curl of a noise potential, so it has no divergence; "Turbulence" / "Turbulence size"),
     the vorticity confinement ("Vorticity": an acceleration around the places where the flow turns most, N x curl x
     the cell size; only where smoke is near, from the density's mip 2, and LIMITED: it makes no speed above the fastest
     of the cell and its 6 neighbours, because a force that grows with the eddies it makes has no other bound), the damping, and the disturbers; the temperature cools ("Cooling") and takes the source's heat;
  2. the divergence;
  3. the pressure solve, "Pressure iterations" Jacobi passes (made even), started from the last step's pressure; the
     pressure is 0 outside the box (an open boundary);
  4. the velocity - the pressure gradient: the flow keeps its volume, so it goes around a disturber and rolls up;
  5. the density advected by the new velocity: the first estimate;
  6. its MacCormack correction, the decay ("Dissipation"), the volume's SOURCE (`setSource`: a sphere that adds density
     and temperature per second; a source under the ground is lifted onto it), and the fade to 0 over the 3 cells at
     each face (the store's edge rule) - into a scratch image.
  Then a copy of the scratch image into the density's mip 0 and the blit chain. **The volume's texture is the same image
  for life**: no descriptor of a reader changes.
* **THE MACCORMACK CORRECTION** is what keeps the detail. A semi-Lagrangian step blurs (each step is a trilinear read),
  so fine eddies and wisps are gone after a few steps. The estimate is carried BACK along the same velocity; its
  difference to the field before the step is the step's error, and half of it is added to the estimate. The result is
  limited to the range of the 8 cells the estimate was read from, so no new maximum or minimum appears. **Tried a
  detail noise in the march** (erosion by a tiling noise that followed the velocity as a flow map), dropped: it reads
  as a texture on the smoke, not as flow.
* **THE DISTURBERS** (`Renderer::addSmokeDisturber(position, radius, velocity, strength)`, any thread after beginFrame,
  the first `MAX_SMOKE_DISTURBERS` = 32 of a frame): spheres in which the air takes the body's velocity. One list per
  frame for every simulated volume, read by device address. "Camera disturbs" adds the camera (its position and
  velocity, "Camera radius (m)"). Nothing else calls it.
* **THE GROUND IS SOLID.** Each state has a GROUND MAP (2D `R16F`, one texel per column of the grid): the
  terrain's height above the box's floor, from the terrain-data cascades (`Shaders/Sky/smoke_ground.cs.glsl`,
  `terrain_height.inc.glsl`; "no ground" without a terrain map). `recordSim` writes ONE volume's map per frame (one set
  per frame slot): a new state first, else the next volume in turn, so a map follows the terrain data as it streams
  in. In the passes: a velocity cell under the ground holds no velocity; within 1.5 cells above it the velocity loses
  its part INTO the ground (the flow slides along the slope; passes 1 and 4); the pressure solve takes a solid neighbour
  as a wall (the cell's own pressure); the density under the ground is 0. The map has the terrain data's resolution
  (metres), not the mesh's.
* **Not there:** other obstacles (structures, rocks, trees: the smoke goes through them), a coarser grid for a large or
  far volume (the cost and the memory go with the cell count), growth of the box (the smoke that reaches a face is
  gone), and the march's reprojection does not follow the motion (fast smoke leaves a
  trail at a high "Temporal blend").

## The march

Three passes, the clouds' structure ([Clouds.md](Clouds.md)) at half resolution, with the clouds' image layout (colour =
in-scatter + transmittance; depth = log2 of the first smoke, of the transmittance-weighted distance and of the march
limit). Active (`smokeActive`) on desktop while "Smoke/Enabled" is on and a volume exists or the ground fog is active.

1. **March** (`Shaders/Sky/smoke_march.cs.glsl`), every pixel every frame. The ray's box intervals over ALL table slots
   (a slab test each), insertion-sorted by their start, at most 8 per ray; then front to back up to the farthest scene
   surface of the 2x2 block, "Max distance (m)", "Max steps" or transmittance 0.02 (the rest of the range is scaled to 0).
   * **The step** is one cell of the mip that matches the pixel's footprint at the interval's start, x "Step (cells)",
     jittered by the temporal pass's 3x3 lattice.
   * **Empty space:** where the brick mip reads 0 (trilinear: no smoke within half a brick) the ray steps 4 cells.
   * **The light:** the sun (`u_sunColor` x `u_sunTransmittance` x the cloud shadow map) through the smoke between the
     sample and the sun, as two scattering octaves (the second: half the light, half the optical depth, half the
     "Anisotropy"), plus `u_ambientColor`, unoccluded. The smoke toward the sun is the LARGER of two optical depths:
     4 segments of 2, 4, 8, 16 cells inside the sample's own volume, each read at the mip of its length (the fine detail
     next to the sample), and the sun optical-depth volume (below: the whole way, every volume).
   * **THE LOCAL LIGHTS** ("Local lights": a gain, 0 = no lookup): every light of the light grid's cell at the sample
     (`light_grid.inc.glsl`, the forward pass's buffers: bindings 8 - 10), with the fog's type rules and falloff
     (`vol_scatter.cs.glsl` `volLightScatter`) and the same two octaves. "Local light shadows": the smoke between the
     sample and the light INSIDE THE SAMPLE'S OWN VOLUME, the same 4 segments, cut at the light's distance - per light
     and per lit sample. **Not there:** the scene's shadow on the smoke (the sun's and the local lights': a light shines
     through a wall into the smoke), another volume's shadow toward a local light, the smoke's shadow on the scene from
     a local light.
   * The stored march limit is capped by the CLOUDS' max distance, not the smoke's: `cloud_upsample.inc.glsl` compares
     it with that cap.
2. **Temporal** (`cloud_temporal.cs.glsl` with `SMOKE_TEMPORAL`): no checkerboard, no wind (the reprojection does not
   follow the smoke's own motion), "Temporal blend" and "Spatial filter" from its push block.
3. **Apply** (`Shaders/Sky/smoke_apply.fs.glsl`): the scene stage "Smoke apply", AFTER the cloud / fog apply:
   `cloudUpsample`, then out = smoke + scene x T. The scene below already holds the fog, so the smoke takes the fog in
   front of it itself, at its weighted distance (`vol_fog.inc.glsl` `volFogTo`, the particles' function). The cost: a
   cloud or a far-tree layer in front of the smoke is drawn under it, and particles and force fields draw over it.

**Recording.** The march + temporal pass are recorded straight into the primary every frame (`recordSmokeMarch`, GPU
scope "Smoke march", after the post-scene compute group, with barriers of their own): the volume set changes with no
re-record. The apply is a cached scene-stage secondary.

**The half-res images** (6 x RGBA16F: one march pair, one accumulation pair per frame slot) exist only once the march
ran: `ensureImages` makes them in present on the first active frame (a GPU wait, once per render size, and a re-record
for the apply); `setRenderSize` (a render-target re-creation) drops them.

## The sun shadow ("Smoke/Shadows")

THE SUN OPTICAL-DEPTH VOLUME: the smoke's shadow on itself, on the other volumes and on the lit scene. One 3D image
(`R16F`, 128 x 128 x 128, GENERAL for life, cleared to 0 at init so every reader can keep it bound) that holds two
CASCADES stacked along z (64 slices each). A cascade is a cube in SUN SPACE around the camera (x, y across the light, z
away from the sun; "Near size (m)" / "Far size (m)"), snapped to whole texels of its own grid. **A texel = the optical
depth of every volume between the cube's sun-side face and the texel's centre**, so the sun's transmittance at any
point is `exp(-texel)`: one fetch for a surface, a point in the smoke or a point in clear air.

* **The frame state** (`RendererState::buildUboSmoke`, in the begin-frame job): `m_smokeShadowActive` ("Smoke/Enabled",
  "Smoke/Shadows/Enabled", a volume exists or the ground fog casts its shadow), the cascades' boxes (`SmokePipeline::ShadowCascade`: the build's push
  block, world space) and the lookup planes `u_smoke_shadowU / V / W[2]` over a point relative to the centre view's
  camera, with `u_smoke_shadowActive`. Both come out of the same doubles.
* **The build** (`SmokePipeline::recordShadow`, `Shaders/Sky/smoke_shadow.cs.glsl`): in the primary, GPU scope "Smoke
  shadow", after "Smoke fill" and before every reader, every frame the shadows are active, the whole volume. A clear,
  then one dispatch per cascade with one thread per COLUMN (a line along the light): the column's intervals in the
  table's boxes (at most 8), then slice by slice the volumes' extinction at the cascade's texel mip, accumulated. A
  column that crosses no volume writes nothing. With the ground fog in the volume (`u_groundFog_shadow`) every column
  writes every slice: the fog's extinction (no top noise) is one more medium.
* **The lookup** (`Shaders/Sky/smoke_shadow.inc.glsl`, the includer defines `SMOKE_SHADOW_BINDING`):
  `smokeSunOpticalDepth(worldPos)` / `smokeSunTransmittance(worldPos)`. The near cascade fades to the far one over the
  outer 10 % of its box; outside the far one there is no shadow. A point reads ONE cascade's box, so smoke sunward of
  the near box does not shadow a point in the near box's core.
* **The readers:** the smoke march (binding 7), and the lit core's `sunShadowVisibility`
  (`instanced_indirect_lit.inc.glsl`, the forward set's binding 27, UPDATE_AFTER_BIND, written with the cloud shadow
  map's descriptor): lit meshes, the terrain, grass, clutter, trees, rocks, snow caps. **Not readers:** the fog froxels
  and the far field, the particles, the ocean / rivers / terrain film, the GI probes, the clouds, the far-tree volume.

## The ground fog ("Smoke/Ground fog")

A fog layer that lies on the terrain: it forms, flows down into the valleys, goes with the wind and evaporates. It is
ONE NUMBER PER COLUMN, the layer's thickness, so it covers kilometres at a small cost; it has no fog above clear air
and none under an overhang.

* **THE THICKNESS MAP** (`SmokePipeline`: two 2D arrays, `R16F`, `GROUND_FOG_RESOLUTION` = 256 squared,
  `GROUND_FOG_CASCADES` = 3 layers, GENERAL for life, 0 at init): a layer is a square around the camera on whole texels
  of its own world grid, the texel = "Texel (m)" x 4 per layer (8 / 32 / 128 m: 2 / 8 / 33 km across). A texel = the
  fog's THICKNESS (m) above its column's ground (the terrain, or the water where that is higher). The fog's surface is
  the ground + the thickness.
* **The frame state** (`RendererState::buildUboSmoke`): `m_groundFogActive` (desktop, "Smoke/Enabled", "Ground
  fog/Enabled", a terrain-data map exists), each cascade's first texel on its grid (`m_groundFogOrigins`: the step's
  push block) and its lookup `u_groundFog_uv[3]` over a point relative to the centre view's camera. Both come out of the
  same doubles.
* **THE STEP** (`recordSmokeGroundFog` -> `SmokePipeline::recordGroundFog`, `Shaders/Sky/ground_fog_sim.cs.glsl`): in
  the primary, GPU scope "Ground fog", every frame the fog is active, one dispatch for all cascades: it reads the last
  map and writes the other one. Per texel and its 4 neighbours, each face's transfer the same number from both sides
  (inside a cascade the fog's volume changes only by the sources):
  * THE FLOW: thickness goes to the neighbour with the lower surface, at "Flow (m/s per slope)" x the surface's slope,
    out of the higher cell; at most a quarter of the surfaces' difference.
  * THE WIND: thickness goes downwind at "Sky/Wind" x "Wind scale", but not into a neighbour whose ground stands above
    the upwind cell's fog (a ridge holds the fog back).
  * THE SOURCES: "Formation (m/s)" everywhere (x the terrain data's regional fog by "Regional fog weight") and
    "Evaporation (1/s)"; the thickness stays under "Max thickness (m)".
  * A share limit per face keeps a step stable at any time step: a large "Time scale" makes the fog slower than asked,
    not unstable.
* **The map follows the camera** inside the step: a texel reads the last map at its own WORLD texel. A texel that was
  outside the last map reads the next coarser cascade, and so do the neighbours past a cascade's edge: a finer cascade
  takes its border from the coarser one, never the other way. **What it takes is the coarser cascade's fog SURFACE**
  (its ground + its thickness, bilinear over its 4 texels) less the texel's own ground, and no fog where the coarser one
  has none. The surface is the smooth quantity: the coarser thickness itself put its mean fog on every slope and ridge
  of the finer ground, as a full layer under a fast camera until the finer step had drained it.
* **THE OCEAN HOLDS NO FOG** (the water at the map's sea level, whole from 1.5 m of water on; the step makes it a sink,
  the lookup draws none there). The map's water is the calm level, so a thin layer on it showed as fog in every wave
  trough; and the sea is the lowest surface, so all the land's fog would collect on it. Lakes and rivers keep their fog.
* **NO STATE outside the drawn ground.** A texel whose ground is not the terrain data's near cascade
  (`terrainNearWeight` <= 0.5) holds `NO_STATE` (-1): nothing is simulated on the far cascade's surface. A neighbour
  with no state is a wall; the lookup reads it as no fog.
* **A TEXEL WITH NO LAST STATE STARTS SETTLED** (`settledThickness`): a new map, a texel that came into the coarsest
  cascade, a texel whose coarser cascade has no state, ground that the near cascade now covers. The column's own thickness at rest
  (formation / evaporation, x the regional fog by its weight) x a FACTOR from where its ground lies against the MACRO
  surface (the terrain data's macro altitude: the ground without its ridges and valleys): 1 on it, 0 from "Start relief
  (m)" above it (a bare ridge), up to 4 below it (a valley holds what its slopes shed), under "Max thickness (m)". This
  is the fog after it has drained; a start at the plain rest thickness took minutes to fill the valleys. Tried the
  valley's depth in metres on top of the rest thickness, dropped: a region with little regional fog started with full
  valleys.
* **The clock:** the sim clock's delta (at most 50 ms) x "Time scale"; at 0 (a pause) the step only moves the map. A
  NEW MAP (the first active frame, a new "Texel (m)") starts every texel settled (above); a frame with the fog inactive drops the map.
* **The lookup** (`Shaders/Sky/ground_fog.inc.glsl`, after `terrain_height.inc.glsl`; the includer defines
  `GROUND_FOG_BINDING`): `groundFogThickness(worldXZ)` (the finest cascade that holds the point, faded to the next one
  over the outer 10 % of its square; the last one fades to no fog) and `groundFogSigma(p, below)`: "Extinction (1/m)"
  under the layer's top, falling to 0 over "Top softness" x the thickness below the top. THE TOP is the thickness x a
  value noise that drifts with the wind ("Top noise", "Noise size (m)"; `GROUND_FOG_NO_NOISE` leaves it out).
  Tried wisps (the clouds' detail noise carving the density into strands along the wind), dropped: not the look that
  was wanted.
  **The density is x `terrainNearWeight`: no fog outside the terrain data's near cascade.** The far cascade is another
  surface (the generator's coarse stage, up to hundreds of metres off the mesh): a layer on it hangs in the air or fills
  the view, which a fast camera saw each time it outran the near cascade's re-centre. So the fog is drawn to 700 m -
  2.7 km from the camera, by where the near cascade's centre is (Procedural's "Data map range (m)").
* **In the march** (`smoke_march.cs.glsl`, bindings 11 / 12 = the terrain data / the map): the fog fills the ray between
  the volumes' intervals (`marchGroundFog`, up to "March/Max distance (m)") and is one more medium inside them (each
  medium's radiance by its share of the step's extinction). The fog's step is "Step (m)", grows by "Step growth" x the
  distance, and above the layer it is also half the height above the top, so a ray from above reaches the fog in few
  steps; "Max steps" per ray. THE LIGHT (`groundFogRadiance`): the sun through the fog above the sample (a flat layer
  toward the sun, or the sun optical-depth volume where that holds more), x the cloud shadow, x the terrain's long-range
  sun shadow (`terrainSunVisibility`, "Terrain shadow"), with the smoke's two octaves; plus the ambient colour, less of
  it deep in the layer.
* **In the sun shadow** ("Casts sun shadow"): see the build above. The fog shades the scene and the smoke only inside
  the optical-depth volume's far cascade.
* **Not there:** local lights in the fog, the scene's shadow cascades on the fog (a building or a tree casts no shaft),
  fog from the fine cascade back into the coarse one, obstacles other than the terrain, and a source other than the
  uniform formation (no link to the weather, the time of day or the water).

## The debug volume ("Smoke/Debug")

"Debug volume" makes one noise volume centred on the camera (on the brick grid), "Debug volume bricks" / "Debug
volume LOD" set its size and cell size (a change makes it again, at the camera of that frame), "Debug volume extinction
(1/m)" its table entry, "Show bounds" draws every volume's box as debug lines. "Debug volume simulated" simulates it
(the noise puff is the start state, at the air's temperature), with a source in the box's middle, a quarter of its
height up ("Debug source rate (1/s)", "Debug source heat (1/s)", "Debug source radius (m)").
