# The weather and the snowpack

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

Rain, snowfall and air temperature (the weather), how deep the snow lies everywhere (the snowpack table), where the ground turns
white, and how the ground rises by the snow's depth. This is the overview of the snow docs.

**Code:** `SnowPack` (`Code/RendererVK/Private/Data/SnowPack.ixx`, `Code/RendererVK/Private/Data/SnowPack.cpp`), `advanceWeather` / `cloudCoverage` (`Code/RendererVK/Private/RendererUbo.cpp`),
`Assets/Shaders/Terrain/snow.inc.glsl`, `terrain_splat.inc.glsl` (`terrainLayers`), `instanced_indirect_terrain.vs.glsl`
(`snowGroundLift`). Settings `Globals::settings.weather` (`Settings.Weather`, tweaks "Weather" and "Weather/Snow").

The weather is ONE global state on top of the world's climate: how hard it rains or snows, and how much warmer or colder the air is.
The renderer splits the precipitation into rain and snow by the air temperature at each place, wets the ground with the rain (the
terrain wetness, [TerrainWetness.md](TerrainWetness.md)) and builds a SNOWPACK from the snow.

| To change | Read |
|---|---|
| The weather, the snow's depth and melt, the snow line, shores and banks, snow on grass and clutter, the ground's lift | this file |
| Footprints, trails, craters, berms | [SnowTracks.md](SnowTracks.md) (the deformation maps) |
| Less or no snow under roofs and trees; a stale bare or white patch at a structure | [SnowShelter.md](SnowShelter.md) (the site map) |
| Snow on structures, props, trees; on rocks (the shell); on roofs (the caps) | [SnowObjects.md](SnowObjects.md) |
| The snow's colour, relief, sun reflection, sparkle, grime, wet snow | [SnowLook.md](SnowLook.md) |

## The weather ("Weather")

* **The state rows are Synced** ("Precipitation", "Temperature offset (C)", "Day-night swing (C)", "Time scale", the snow/rain band, the
  "Weather/Snow" rates): a client builds the same snowpack as the server from the server's values. The co-op game writes the
  precipitation and the temperature offset per night (the authority; "Game/Weather", see The weather in
  [`Docs/Context/Game/CoopWaves.md`](../Game/CoopWaves.md)). The particle and look rows ("Rain wetting", "Storm cloud cover",
  "Snow/Enabled", "Full cover depth") are local.
* **The air now** = the climate's temperature at the height in question (`terrainTemperatureAt`: the terrain-data map's sea-level
  baseline + the world's one lapse rate) + `m_weatherAirOffset`: "Temperature offset (C)" + "Day-night swing (C)" x clamp(2 x the sun
  height, -1, 1) - warmest with the sun overhead. GLSL `u_weather_airOffset` (live).
* **Snow or rain:** the share that falls as snow is `1 - smoothstep(snowBelow, rainAbove, air)` ("Snow below (C)" 0.5, "Rain above (C)" 2:
  sleet between; `SnowPack::snowFraction`, `u_weather_snowBelow` / `u_weather_rainAbove`, ordered on the CPU).
* **At the camera** (`Renderer::getWeatherAtCamera`: x = snow, y = rain, 0..1): the precipitation split at the ground under the camera.
  Procedural pushes that ground's climate temperature every frame (`setCameraTemperature`, from `ITerrainSampler::sampleTemperature`
  next to `setCameraGround`); no terrain = a mild 10 C.
* **The particle system's rain and snow volumes follow it** (the volume exists from 1 % and its count is the share; the "Particles/Rain" /
  "Particles/Snow" toggles force it on at full count - see Weather volumes in
  [`Docs/Context/Particle/WeatherVolumes.md`](../Particle/WeatherVolumes.md)).
* **The clouds close:** the coverage in use is at least "Storm cloud cover" x the precipitation (`cloudCoverage`, RendererUbo.cpp; over the
  user's coverage and the co-op shroud's override alike).
* **The rain wets the ground**: the wetness pass adds "Rain wetting (1/s)" x the precipitation per second (`u_terrain_wetWeatherRain`, on
  the wetness tick) x the RAIN share at the texel's own air temperature (the map's climate at the map's height + the air offset) x the
  site map's catch (none under a roof) - so a valley gets wet while the mountain above it gets snow. Under water all of it counts;
  without a terrain-data map all of it falls as rain. "Terrain/Water/Rain (1/s)" stays a uniform extra.
* `advanceWeather` runs on main in `kickBeginFrameJob`, after `advanceSunCycle` (it reads the sun height).

## The snowpack (`SnowPack`, `Data/SnowPack.ixx`)

**A TABLE, not a map:** the snow depth on the ground (m) per CLIMATE temperature at the shaded height and per CATCH (how much of the
snowfall a place keeps; 1 = open flat ground). The weather is one global state, so every place with the same climate temperature and
the same catch has had the same history: the table is the whole world's pack, near and far. Nothing is integrated on the GPU (no R16F
rounding, no fixed tick, no clipmap window to fill when the camera moves).

* **Layout** (`RendererVKLayout::SNOW_TABLE_*`): 64 temperature bins over -40..+40 C (1.27 C apart) x 16 catch bins over 0..2.5 (catch 1
  falls on a bin), one float per cell, catch-major `[c * 64 + t]`, 4 KB; the state after it.
* "Snow/Clear snow" empties the pack (a button: the renderer resets it). "Snow/Enabled" off stops the drawing only; the pack keeps
  integrating.
* **Not saved, not synced**: a peer integrates from the Synced weather, so a late joiner or a loaded save starts with an empty pack -
  empty of what fell before: it holds the start snow (below) only.

### The step (`SnowPack::advance`)

In doubles: a slow snowfall adds micrometres per frame. Game hours = min(sim delta, 0.25 s) x "Time scale" / 3600 (the global pause holds
it; independent of the sun cycle, which the profiles pin). Per cell:

1. \+ "Snowfall (m per hour)" x the precipitation x the snow share at that cell's air x the catch,
2. x exp(-settling x hours) ("Settling (per day)", the share of the depth per game day),
3. \- the melt: "Melt (m per hour per C)" x the air over 0 C + "Sun melt (m per hour)" x the sun height, faded out in cold air
   (smoothstep(-8, 0, air)),
4. clamped to [0, "Max depth (m)"].

At the defaults (time scale 60, 0.02 m/h) a co-op night of full precipitation lays about 0.2 m.

### The GPU copy (`uploadSnowTable`, `snowPackDepth`, `snowPackCover`)

Present copies the depths into this frame slot's host-visible table (`uploadSnowTable`, next to the terrain ray table), read by device
address - `u_snow_table.xy` (live), no descriptor. `snow.inc.glsl`:

* `snowPackDepth(tempC, catch)` (bilinear, 4 loads);
* `snowPackCover(tempC, catch)` = smoothstep(0, "Full cover depth (m)", depth) (`u_snow_invCoverDepth`, lockable). "Full cover depth (m)"
  (0.15) sets the WIDTH of every snow edge - the snow line, the melting edge, under a crown - as the band where the depth runs from 0 to
  it.
* 0 without a read while `u_snow_enabled` (lockable: locked off, the branch compiles out) or `u_snow_active` (live: the pack holds snow) is
  0.

### The start snow (`SnowPack::seed`, "Start depth (m)")

From `advanceWeather`: at the renderer's first weather step the pack is filled per climate temperature, x each catch bin's share, as
fallen snow (fresh, dry, clean): over the permanent snow's band ("Snow temp none" .. "Snow temp full", "Terrain/Textures") up to "Full
cover depth" only, so the white edge is as wide as the permanent snow's own ramp; then over one band's width COLDER up to "Start depth
(m)" (1.0, Synced). (The whole start depth over that one band put the 0 .. full-cover edge in a thin outer slice of it.)

* So the land the climate already keeps white has depth (the lift, the tracks, the rock shell, the caps) from the start, and the weather
  melts or adds to it from there.
* A changed "Start depth" seeds the pack again (and clears the tracks).
* The table has no humidity: cold DRY land (a polar desert, which the permanent snow leaves bare) starts white too.

### The state (`SnowPack::CellState`: grain size, meltwater, grime)

Per cell, visual only; integrated in doubles like the depth, a float copy for the upload: the surface's grain diameter (mm), meltwater
(0..1) and grime (0..1), stepped with the depth. What it looks like: [SnowLook.md](SnowLook.md).

* **New snow renews the surface** (1 - exp(-fallen x catch / "Surface layer (m)"): fresh grains of "Fresh grain size (mm)", no grime, dry;
  a bare cell that gets snow again starts fresh).
* **Only a STRONG melt wets it**: the melt per hour OVER "Wet melt rate (m per hour)" (0.01: about +4 C air with no sun) / "Meltwater hold
  (m)", x smoothstep(-4, 0.5, air) (in sub-zero air the sun's melt refreezes in the surface). A gentle thaw still takes its depth, but its
  water evaporates and soaks away as it forms: the snow keeps its dry look (every thaw wetting it made warm mountains look wet). Rain on
  the pack soaks it in about half an hour.
* The meltwater relaxes toward that rate x "Meltwater drain (hours)" (2) above 0 C or "Refreeze (hours)" below, stepped exactly.
* **Grains**: dry ones grow as sqrt(d^2 + "Grain growth (mm2 per day)" x exp(0.07 min(air, 0)) x days), wet ones as cbrt(d^3 + "Wet grain
  growth (mm3 per hour)" x meltwater x hours) (corn snow).
* **Grime**: "Grime (per day)" settles, "Melt grime" x the melt per surface layer concentrates it.
* A melted-out cell KEEPS its state (the melting edge's bilinear neighbours read old snow, not fresh), and its meltwater keeps decaying:
  the ground stays wet as it melts out (see Melt into wetness in [SnowLook.md](SnowLook.md)).
* The GPU reads it as a vec4 per cell after the depths (`SNOW_STATE_OFFSET`, `u_snow_stateTable`: `snowPackCell`, bilinear as the depth;
  20 KB per slot in all).

## Where the snow shows

`snowW` - the splat's snow layer - is `max(pack, snowCliffHolds x max(cold x humid, the pack's cover BEFORE the slope rule))`: the
climate's PERMANENT snow (the old rule, "Terrain/Textures/Snow ...") or the pack, whichever is whiter. The permanent snow takes no
shelter on the ground. The temperature is the climate's at the shaded height (per vertex), so the snow line follows the height.

### The two slope rules (`snowGroundHolds`, `snowCliffHolds`)

* The DEPTH (the lift, the tracks, `pack` = the cover at that depth) takes `snowGroundHolds` ("Snow slope start / full" on the smooth
  normal).
* The WHITE takes `snowCliffHolds`, 1 - smoothstep("Snow slope start", vertical, the slope) - a wider ramp, so a cliff on a white mountain
  keeps a dusting (the splat's height blend puts the partial weight in the cracks and on the ledges) that thins with the steepness to
  none on a vertical face or an overhang.
* `pack` stays in the max: deep snow on a moderate slope saturates its cover past the wide ramp. The rock FS has the same rule.

### The water test, the shore and the river banks (`snowGroundDry`)

The pack needs no humidity (it is the snow that did fall), but only DRY ground keeps it: `depth = snowGroundDepth(T, pos)` (the table at
the SITE MAP's catch, [SnowShelter.md](SnowShelter.md)) x `snowGroundDry` (smoothstep(-0.1, 0.2, height over the local water level) x
(1 - smoothstep(0.9, 1, the river influence)): the seabed, a river channel and the ground under the water stay bare), and
`pack = snowCoverFromDepth(depth)`.

* **`snowGroundDry` is THE water test of every path** (the ground's white and its lift, the rock FS and shell, the objects' layer, the
  caps, the tracks).
* **THE SHORE:** by the OCEAN (the local level within 1 m of the sea's) the pack thins out over "Shore fade (m)" (4) above the water - the
  height, not a distance (the terrain-data map has none): a flat beach loses its snow over a wide strip, a cliff over a narrow one.
* **THE RIVER BANKS:** x (1 - "River bank fade" (0.4) x smoothstep(0.2, 0.9, the river influence)), the floodplain's inner part (only the
  ground passes the river influence; the other paths pass 0).
* **Both edges WANDER** by a two-octave integer-hashed value noise (`snowShoreNoise`, ~45 m and ~11 m cells; "Shore fade variation" 0.6 =
  the band's height x 1 +- 0.6, the river edge +- 0.3), so neither is a line along the water. A point outside both bands pays two
  compares; the noise (8 hashes) only inside one.
* Lakes keep their snow to the waterline.

### The three places that compute it

1. `terrainLayers` (terrain_splat.inc.glsl): so every consumer of the splat's coverages follows - the terrain FS (and its tessellated
   variant), the TES height composite, the film's relief depth, the far grass tier, the water's seabed splat. The slope rule is folded
   into the depth (depth x holds x dry), so the cover and the VS's lift read one depth.
2. The rock FS (`instanced_indirect_rock.fs.glsl`): its copy of the rule with each face's own slope and the vertex's temperature at its
   own height - rocks, dead wood and cacti.
3. The objects' layer (`snowApply`, [SnowObjects.md](SnowObjects.md)).

### What the snow buries (`snowBury`, "Bury depth (m)")

`terrainLayers` also gives **`snowBury`** = `max(cold x humid x holds, pack x saturate(depth / "Bury depth (m)"))`: what the snow BURIES of
what grows there - the grass (`grassTerrainCover`: the cull's density, the blades' size, the far tier) and the clutter (the cull's
density, `s_cover.w`).

* The DEPTH, not the cover: a blade taller than thin snow pokes through ("Bury depth" 0.3 m buries it all); with "Depth" off nothing
  sinks and the bury is the cover.
* `snowDepth` (m) is kept too: the far tier's and the reflected grass's canopy is its height MINUS the depth, and its root occlusion is
  x (1 - cover) (the snow covers the roots).
* **The early return** (the layers under full snow are not computed) waits for `snowBury`, not `snowW`: under white but thin snow the grass
  and the clutter still need the ground's coverages and climate pick.

### The snow on the grass and the clutter ("Grass snow", "Clutter snow")

* **THE SNOW ON THE GRASS** (what pokes through thin snow): "Grass snow" (`u_snow_grassSnow`, 0.6) of the ground's white `snowW` - the
  blades take it from the CULL, which runs `terrainLayers` at each cell corner anyway: `GrassPatchGpu::snow` (4 x unorm8, 40 B record),
  bilinear at the blade's root in the VS (as the density), packed with the ground normal blend in `out_flat.y` (half2), and in the FS one
  mix toward the fresh snow's albedo, more on the blade's up-facing side. No snow read per pixel or per vertex. The far tier (the terrain
  FS: by the splat's snow share) and the reflected grass (`grassRayAlbedo`: by `snowW`) take the same mix.
* **THE SNOW ON THE CLUTTER** the same way: "Clutter snow" (`u_snow_clutterSnow`, 0.8) x `snowW` from the clutter cull's grid (`s_snow`,
  beside `s_cover`: the layers it computes anyway), bilinear per object, 6 bits of `ClutterInstanceGpu::data.z` (bits 18-23; the flower
  VS's LOD mask is 2 bits). The objects (clutter.fs) take it on their tops (smoothstep 0.2 .. 0.7 of the geometric normal's y: a cap on a
  pebble, a log's upper side); the flowers (clutter_flower.fs, the value riding `in_textureSnow`'s top byte) all over, more up-facing, as
  the blades.

## The depth (`snowGroundLift`)

**The terrain VS raises every vertex straight up by the pack's depth there** (`instanced_indirect_terrain.vs.glsl`, after the stitching
and the fields: the same depth x holds x dry as `terrainLayers`, at the vertex's temperature and site catch). One expression for:

* the ground,
* the film (`TERRAIN_OVERLAY_PASS`: its GREATER_OR_EQUAL still meets the ground, `invariant gl_Position`),
* the tessellated chunks' CONTROL POINTS: the TES interpolates them, so the lift is linear across a patch, every shared edge agrees, and
  the relief displaces on top of the snow (its snow layer's height map: the snow's own small-scale shape).

The tracks add to the lift ([SnowTracks.md](SnowTracks.md)). "Weather/Snow/Depth" (`u_snow_depth`, lockable) off: no lift and no tracks,
the texture layer only. The climate's permanent snow has no depth.

* **The lit point near the camera is the ground UNDER the snow**: the VS hands the lift to the tessellation (`out_snowLift`, location 5,
  through the TCS), and the TES puts `out_meshPos` (the FS's `TERRAIN_LIT_POS`) and its own layers back on the unlifted ground. So the
  receiver sits on its own caster in the flat shadow map: a ridge's shadow on the snow falls where it would without the lift (a lifted
  receiver against a flat caster shortened it by depth / tan of the sun's height), and the layers read the catch and the water gate at the
  height the VS lifted from. Past the tessellation (75 m) the lit point is the lifted vertex: the shift is under a pixel there.
* **Flat on purpose**: the shadow pass, the terrain ray march, the collider and the grass / clutter roots keep the mesh. So what stands on
  the ground - the grass, the clutter, rocks, trunks, buildings, the units' feet - sinks into the snow, and the depth test hides the
  buried part. The snow itself casts no shadow of its own relief.
* **LOD edges**: a node's vertex normal is taken over its own step, so two LODs disagree on a shared edge vertex's slope. The lift's slope
  rule therefore FADES OUT (holds -> 1) from half of the stitching's full-res band to all of it (in base chunks from the draw camera,
  `u_terrain_stitch` / `u_terrain_stitchBands.x`), before the first coarser edge: both sides of every edge lift by the same depth. A far
  cliff lifts by the depth too (it does not show); the cover keeps its own slope rule. A stitched midpoint still differs by the depth's
  curvature over the stitch span (temperature only: the site catch is 1 that far out).
* The terrain VS reads the site map through the bindless array (binding 28, its vertex stage).
