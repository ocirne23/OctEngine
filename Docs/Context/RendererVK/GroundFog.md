# Ground fog ("Smoke/Ground fog")

> Part of the RendererVK documentation. Read [`CONTEXT.md`](CONTEXT.md) first, then [Smoke.md](Smoke.md): the ground fog is a part of
> `SmokePipeline` and is drawn by the smoke's march.

A fog layer that lies on the terrain: it forms in hollows, flows down into the valleys and evaporates. It is ONE NUMBER PER COLUMN, the
layer's thickness, so it covers kilometres at a small cost; it has no fog above clear air and none under an overhang. Near the camera it
is part of the smoke's density, so bodies and gusts part it.

**Code:** `Code/RendererVK/Private/Pipeline/SmokePipeline.ixx` / `Code/RendererVK/Private/Pipeline/SmokePipeline.cpp` (`recordGroundFog`; under `Code/RendererVK/Private/`), `RendererState::buildUboSmoke` /
`updateSmokeFrame`; `Assets/Shaders/Sky/`: `ground_fog_sim.cs.glsl`, `ground_fog.inc.glsl`, `smoke_march.cs.glsl`, `smoke_sim.cs.glsl`
(pass 6), `smoke_ground.cs.glsl`, `smoke_shadow.cs.glsl`. Tweaks: "Smoke/Ground fog", "Smoke/Ground fog/Simulation",
"Smoke/Ground fog/March".

**See also:** [Smoke.md](Smoke.md) (the clipmap, the simulation, the march, the sun shadow volume), Regional fog in
[Generator.md](../Procedural/Generator.md) (the froxel fog's climate rule), [TerrainDataMap.md](../Procedural/TerrainDataMap.md) (the
terrain-data cascades that the fog lies on).

**Not there:** local lights in the fog, the scene's shadow cascades on the fog (a building or a tree casts no shaft), fog from the fine
cascade back into the coarse one, obstacles other than the terrain, and a source other than the uniform formation (no link to the
weather, the time of day or the water).

## The thickness map

* **THE THICKNESS MAP** (`SmokePipeline`: two 2D arrays, `R16F`, `GROUND_FOG_RESOLUTION` = 256 squared, `GROUND_FOG_CASCADES` = 2 layers,
  GENERAL for life, 0 at init): a layer is a square around the camera on whole texels of its own world grid, the texel = "Texel (m)" x 4
  per layer (2 / 8 m: 0.5 / 2 km across). TWO cascades: the fog is drawn to about 1 km (its march's end, and the terrain data's near
  cascade), which the second one covers; a third one was never on screen. A texel = the fog's THICKNESS (m) above its column's ground (the
  terrain, or the water where that is higher). The fog's surface is the ground + the thickness.
* **The frame state** (`RendererState::buildUboSmoke`): `m_groundFogActive` (desktop, "Smoke/Enabled", "Ground fog/Enabled", a
  terrain-data map exists), each cascade's first texel on its grid (`m_groundFogOrigins`: the step's push block) and its lookup
  `u_groundFog_uv[2]` over a point relative to the centre view's camera. Both come out of the same doubles.
* **The map follows the camera** inside the step: a texel reads the last map at its own WORLD texel. A texel that was outside the last map
  reads the next coarser cascade, and so do the neighbours past a cascade's edge: a finer cascade takes its border from the coarser one,
  never the other way. **What it takes is the coarser cascade's fog SURFACE** (its ground + its thickness, bilinear over its 4 texels) less
  the texel's own ground, and no fog where the coarser one has none. The surface is the smooth quantity: the coarser thickness itself put
  its mean fog on every slope and ridge of the finer ground, as a full layer under a fast camera until the finer step had drained it.

## The step: flow, formation, evaporation (`ground_fog_sim.cs.glsl`)

**THE STEP** (`recordSmokeGroundFog` -> `SmokePipeline::recordGroundFog`, `Shaders/Sky/ground_fog_sim.cs.glsl`): in the primary, GPU scope
"Ground fog", every frame the fog is active, one dispatch for all cascades: it reads the last map and writes the other one. Per texel and
its 4 neighbours, each face's transfer the same number from both sides (inside a cascade the fog's volume changes only by the sources).

* **THE FLOW:** thickness goes to the neighbour with the lower surface, at "Flow (m/s per slope)" x the surface's slope, out of the higher
  cell; at most a quarter of the surfaces' difference.
* A share limit per face keeps a step stable at any time step: a large "Time scale" makes the fog slower than asked, not unstable.
* **The clock:** the sim clock's delta (at most 50 ms) x "Time scale"; at 0 (a pause) the step only moves the map. A NEW MAP (the first
  active frame, a new "Texel (m)") starts every texel settled (below); a frame with the fog inactive drops the map.

### Where fog forms (`formationAt`)

**THE SOURCES:** "Formation (m/s)" x THE FORMATION'S SHARE of the column (`formationAt`), and "Evaporation (1/s)"; the thickness stays
under "Max thickness (m)". The share is the froxel fog's POOLED-FOG rule (Procedural's `fogThicknessOf`, see Regional fog in
[Generator.md](../Procedural/Generator.md)), computed in the step, WET AIR x A FLAT FLOOR x THE LOW GROUND - "Formation gate":

* WET AIR (`wetAir`, from the climate layer: the humidity from 0.55 to 1, x 0.4 at a sea-level temperature of 30 C; by "Wet air weight");
* A FLAT FLOOR (the ground's slope over the texel's 4 neighbours: 1 under 0.04, 0 from 0.2 on);
* THE LOW GROUND (`lowland`: where the ground lies against the terrain data's macro altitude, the ground without its ridges and valleys -
  0 on it and above it, 1 per "Relief (m)" below it up to 4).

FOG FORMS IN HOLLOWS AND VALLEYS, and flows from there. Tried the terrain data's regional fog value as the weight, dropped: it is the
larger of the pooled fog and a thin HAZE over the whole wet region on any ground, and the two cannot be told apart in it - most of the
grassland held a layer. The froxel fog's slow patches (not every hollow at once) are not in the rule: that noise is on the CPU only.

THE GATE makes the share NEGATIVE where little would form: no fog forms there, and fog that flows there is taken away at that rate in m/s
(a thin layer goes in a finite time; the evaporation alone only thins it).

### The ocean, ground with no state, the settled start

* **THE OCEAN HOLDS NO FOG** (the water at the map's sea level, whole from 1.5 m of water on; the step makes it a sink, the lookup draws
  none there). The map's water is the calm level, so a thin layer on it showed as fog in every wave trough; and the sea is the lowest
  surface, so all the land's fog would collect on it. Lakes and rivers keep their fog.
* **NO STATE outside the drawn ground.** A texel whose ground is not the terrain data's near cascade (`terrainNearWeight` <= 0.5) holds
  `NO_STATE` (-1): nothing is simulated on the far cascade's surface. A neighbour with no state is a wall; the lookup reads it as no fog.
* **A TEXEL WITH NO LAST STATE STARTS SETTLED** (`settledThickness`): a new map, a texel that came into the coarsest cascade, a texel whose
  coarser cascade has no state, ground that the near cascade now covers. The column's own thickness at rest (formation / evaporation x the
  formation's share, above; none where the share is under the gate), under "Max thickness (m)". This is the fog after it has drained; a
  start at the plain rest thickness took minutes to fill the valleys. Tried the valley's depth in metres on top of the rest thickness,
  dropped: a region with little regional fog started with full valleys.

## The lookup (`ground_fog.inc.glsl`)

`Shaders/Sky/ground_fog.inc.glsl`, after `terrain_height.inc.glsl`; the includer defines `GROUND_FOG_BINDING`:

* `groundFogThickness(worldXZ)` (the finest cascade that holds the point, faded to the next one over the outer 10 % of its square; the last
  one fades to no fog);
* `groundFogSigma(p, below)`: "March extinction (1/m)" under the layer's top, falling to 0 over "Top softness" x the thickness below the
  top. **A point under the map's ground counts as AT the ground, and a column with no layer has no fog.** The drawn mesh far away is a
  coarse LOD that can lie under the terrain data's ground, so the march samples under it. With the plain `top - above`, every such
  sample was "below the top" even where the map held no fog: in fast flight, a flat-topped band of fog over the plain ahead (filled up
  to the data's ground) that went when the mesh refined.

Tried a value noise on the top and wisps (the clouds' detail noise carving the density into strands along the wind), both dropped: not the
look that was wanted - the detail comes from the simulation, where the fog is in the smoke clipmap.

**The density is x `terrainNearWeight`: no fog outside the terrain data's near cascade.** The far cascade is another surface (the
generator's coarse stage, up to hundreds of metres off the mesh): a layer on it hangs in the air or fills the view, which a fast camera saw
each time it outran the near cascade's re-centre. So the fog is drawn to 700 m - 2.7 km from the camera, by where the near cascade's centre
is (Procedural's "Data map range (m)").

## In the march (`marchGroundFog`, `groundFogRadiance`)

`smoke_march.cs.glsl`, bindings 11 / 12 = the terrain data / the map: the fog fills the ray outside the clipmap's intervals
(`marchGroundFog`, up to "March/Max distance (m)") and is one more medium inside them (each medium's radiance by its share of the step's
extinction). The fog's step is "Step (m)" and grows by "Step growth" x the distance; "Max steps" per ray.

* **ABOVE THE LAYER** (a camera high in the sky: most of the ray) the march JUMPS by the height above the layer's top / (the ray's fall + a
  top that rises at most 1 m per m along the ground): a jump is one terrain read and no light, and 4 of them count as one step, so a high
  camera does not use up "Max steps" in the air.
* **IN THE LAYER** a steep ray takes at least 4 samples through the layer's thickness, down to a quarter of "Step (m)": a step that grew
  with the distance was longer than the whole layer from high up (all or nothing per pixel).
* **EVERY STEP IS JITTERED** in its own length (the sample lies anywhere in the step). Tried the jitter at the ray's start alone, dropped:
  after the jumps the samples lay at the same depths in the layer for every pixel at one view angle - rings around the point under the
  camera, which moved with it.
* **THE LIGHT** (`groundFogRadiance`): the sun through the fog above the sample (a flat layer toward the sun, or the sun optical-depth
  volume where that holds more), x the cloud shadow, x the terrain's long-range sun shadow (`terrainSunVisibility`; "Terrain shadow", a
  LOCKABLE switch: locked off, the march is not in the shader), with the smoke's two octaves; plus the smoke's ambient light
  (`smokeAmbient`), less of it deep in the layer.

**In the sun shadow** ("Casts sun shadow"): see the build in The sun shadow ([Smoke.md](Smoke.md)). The fog shades the scene and the smoke
only inside the optical-depth volume's far cascade.

## The fog in the smoke clipmap (`u_groundFog_inClipmap`)

**THE FOG IN THE SMOKE CLIPMAP** (always, while it can be: `u_groundFog_inClipmap` = the fog is active, the clipmap exists and the
simulation is on; else the fog is its own medium everywhere): inside the clipmap the fog is PART OF THE SMOKE'S DENSITY, so the simulation
moves it - a body or a gust parts it, and it closes again.

### The floor in the simulation's density pass

**The simulation's density pass** (`smoke_sim.cs.glsl` pass 6) holds the density at or above the fog's own (the fog's profile x "Clipmap
extinction (1/m)" / the smoke's "Extinction").

* **THE FOG HAS TWO EXTINCTIONS:** the clipmap's own and the marched fog's ("March extinction (1/m)"), so the simulated fog near the camera
  and the fog past the clipmap are tuned apart; the readers' fade at the clipmap's end blends them.
* **THE FLOOR IS NOT EVEN** ("Clipmap variation", 0 = even): x (1 + the variation x a two-octave value noise of "Clipmap variation size
  (m)" that goes with the wind: the pipeline sums wind x dt into its drift). The flow draws the denser and thinner places out; an even
  density that is carried along stays even, so the flow had nothing to show. The density itself moves with the wind too, so the floor and
  the density do not work against each other.
* **THE FOG OF A COLUMN IS IN THE CASCADE'S GROUND MAP** (`smoke_ground.cs.glsl`, which reads the fog's maps: g = the fog's top above the
  box's floor, b = 1 / the depth over which the density rises, a = the full extinction), so the floor of a cell is one texel and a few
  operations: the fog at height h = a x clamp((g - h) x b, 0, 1). The map is written when the box moved and else on the cascade's turn (one
  cascade per frame), so the floor follows the fog's own step a few frames late. Tried `groundFogSigma` per cell (the terrain data + the
  fog map, for every cell every frame), dropped for its cost.
* **THE FLOOR IS THE MEAN** of that profile over the cell's height above the ground (its integral, in closed form), not its value at the
  cell's centre: a layer thinner than a cell on a slope was all or nothing by where the centres lay - bands of dense fog along the
  terrain's contours, each a whole cell high, where the marched fog is too thin to see.
* The smoke ABOVE that value decays ("Dissipation"), a density UNDER it (fog that was pushed away) stays as the flow left it: NOTHING
  RESTORES IT. So the fog does not decay, and smoke on top of it does.

### How the fog comes in: new cells, faces, the fill while it settles

* **THE FOG COMES IN AT THE COARSEST CASCADE ONLY:** a cell of it that CAME IN this frame (the box moved, or a new map: the scroll pass's
  test) takes the whole floor: this, and the air through its faces (below), is the only way the fog gets into the clipmap. A finer
  cascade's new cells hold the coarser cascade's density (the scroll pass), so a hole in the fog stays a hole when a finer box moves over
  it; the cost: new fine cells hold the fog at the coarser cells' height resolution until the flow sharpens it.
* **Air that the flow brings in through a face of the coarsest cascade** takes the fog's floor at once, as a cell that came in does: there
  is nothing outside to read, and with the wind into a face that side's fog was replaced by clear air faster than it came back.
* **AND WHILE THE FOG MAP SETTLES, EVERY CELL** (`FrameParams::fogFill`, the params' flag 4; decided on the CPU in `updateSmokeFrame`,
  nothing per cell but the flag's test): at a start the fog map begins as the formation alone and the fog then flows into the low ground,
  after the boxes took their first floor - the clipmap was an empty square in the fog. So from the frame the fog comes into the clipmap,
  the fog map starts, or new terrain data arrives (`setTerrainDataMap`), every cell of every cascade takes its floor for 10 x the
  evaporation's time on the fog's clock (at least the sim clock; 2 s at "Evaporation" 0.01 and "Time scale" 500). In that time a hole in
  the fog closes at once. After it a place the clipmap holds does not follow the fog map when the fog there GROWS; it follows it down (the
  density above the lower floor decays). Tried a mark per column in the ground map where the layer grew, dropped: it worked, but it is work
  in two passes for what the CPU knows.

### The readers: where the marched fog takes over (`smokeClipmapCover`)

**The readers draw the fog itself only where the clipmap does not hold it:** x (1 - `smokeClipmapCover`), which is 1 outside the clipmap and
falls to 0 over the coarsest cascade's outer 4 cells - in the march's intervals of the COARSEST cascade (the finer boxes lie inside that
band, so their intervals do not read the fog map at all) and in the sun shadow build. `smokeClipmapCover` IS the clipmap's own end weight
(`smokeEndWeight`), and the cells hold the fog up to the faces, so the two parts sum to the whole fog at every point and every mip. Outside
the clipmap nothing changes.

### The cost of one density for two media

Inside the clipmap the fog has the SMOKE's look (its "Albedo", its phase, its ambient occlusion, no terrain long-range shadow), and the
march has no empty-space skip: the fog fills the bricks near the ground, so a brick test per step cost more than it saved. The step runs "Ground fog" before "Smoke
sim": the simulation reads this frame's map.
