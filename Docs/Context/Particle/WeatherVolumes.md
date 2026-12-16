# Particle: weather volumes (rain, snow, dust, underwater)

The camera-following particle boxes: how a volume emitter fills and wraps, the steady precipitation stream of rain and snow, the
shelter test (rain occlusion), the wind and its gust bands, the water and ground gates, and the built-in ambient effects.

**Code:** `Code/Particle/Private/System.cpp` (`ParticleSystem::update`, `m_builtins`), `Code/Particle/Private/Effect.ixx` (the emitter fields);
`Assets/Shaders/Particles/particle_emit.cs.glsl`, `particle_sim.cs.glsl`, `particle.inc.glsl`, `particle.vs.glsl`;
`Assets/Effects/rain.pfx`, `snow.pfx`, `dust.pfx`, `underwater.pfx`; tweaks `Particles` ("Rain ...", "Snow ...", "Wind sheet ...",
"Rain occlusion ...") and `Sky/Wind`.

**See also:** [CONTEXT.md](CONTEXT.md) (the particle simulation and draw, the `.pfx` fields),
[RendererVK Snow](../RendererVK/Snow.md) (the weather: how much precipitation, snow or rain),
[RendererVK TerrainWetness](../RendererVK/TerrainWetness.md) (the rain occlusion map).

## How a volume works

An emitter with a non-zero `Volume x, y, z` (box half extents) is a WEATHER VOLUME
(`PARTICLE_FLAG_VOLUME`): the emit pass spawns uniformly inside the box, the sim WRAPS a particle
that leaves a face back in through the opposite one (`particleVolumeWrap`) and never ages it out, so
`Count` particles fill the box once (spawned over the first frames - half the frame's spawn cap per
volume) and stay. The draw pins the life fraction at 0.5 (mid colour/size) and replaces the fade
envelope with an XZ edge fade over the outer 20 % of the box, so the side wrap seam never pops.

No terrain floor: a drop below the ground is hidden by the depth test until it wraps, which is
correct for every camera that cannot see under the terrain.

### `FollowCamera true`

The box rides `Renderer::cameraPos()` + `Offset` with an identity rotation
(the wrap is per world axis), so the instance transform is ignored and the box never drains behind
a moving camera. Put the box BELOW the camera (`Offset 0, -10, 0`) so the streaks fall through the
view.

## `Precipitation true` — the steady stream (rain, snow)

`PARTICLE_FLAG_PRECIPITATION`: a STEADY STREAM instead of a restart. `update`
prefills the box once (uniform, spawn-cap limited), then spawns drops at the box TOP at the rate that keeps `Count`
in a FREE box: `Count x inflow / box height`, where the inflow is the fall speed (`ParticleEmitterDesc::fallSpeed`:
gravity / drag, else the mean spawn speed along -Y) x "Particles/Time scale" plus the camera's rise. The emit pass
spreads a frame's top spawns over the slab the inflow crosses in one frame (`volumeFrame.z`; `volumeFrame.y` = the
prefill share of the frame's spawns), the draw fades them in over the top band (at most 1.5 m), and a drop that
LANDS (box bottom, sheltered, the water floor) DIES.

* **Why:** the restart tied every arrival to a landing. The prefill puts most drops under the terrain (the box is
  centred below the camera), they all restart in the first frame, and snow falls at ONE terminal speed: a sheet that
  lands and restarts together forever. A clock does not care when drops land.
* The live count is lower than `Count` where the terrain or a roof cuts the column: no pool slots under the ground.
* A lowered count thins the stream (no retire fraction); the box drains within one fall.
* A camera jump of half a box or more in a frame retires the whole volume (`volumeFrame.x` = 1, no spawns that frame)
  and prefills it again from the next frame.
* Only the Y wrap at the TOP stays (a camera falling faster than the drops); X / Z wrap as before.

## `Occlude true` — the shelter test (rain occlusion)

`update` unions every occluding box and hands it to
`Renderer::setRainOcclusionVolume`; the sim samples the renderer's top-down RAIN OCCLUSION MAP
(see [RendererVK TerrainWetness](../RendererVK/TerrainWetness.md): ray-traced against the TLAS, so it needs RT on; solid geometry
shelters fully, foliage stops "Particles/Rain occlusion foliage block" of the rain per layer - a fixed draw per drop) and a
particle deeper than the roof surface at its XZ (by more than
"Particles/Rain occlusion bias") is sheltered: precipitation dies there; any other volume restarts at the box top at
a FRESH RANDOM XZ - the same XZ would drop it straight back onto the roof, and a box top that is itself indoors
would pin it there. The map traces the terrain too, so the ground is a floor. Tweaks `Particles/Rain occlusion*`.

## `WindResponse <1/s>` — wind and gust bands

The horizontal velocity relaxes onto the renderer's WEATHER WIND
(THE wind, `Sky/Wind` speed / direction / gust strength / gust size - the vegetation, fog, ocean and clouds read
it too - plus the rain's own `Particles/Wind sheet contrast / sheet size / sheet drift`, `Ubo::weather` / `Ubo::particles`) at
that rate; heavy drops ~1, flakes ~4, 0 = ignores wind.

* The local wind is the mean PLUS a 2D gust vector of "gust strength" m/s from two large-scale noise
  fields (`weatherWindAt`, particle.inc.glsl) - absolute, so flurries exist in calm air.
* The fields travel along the wind direction at "sheet drift" plus half the wind speed (a gust front sweeps
  even in light wind), so they pack the drops into moving bands = the density waves of a storm.
* `weatherSheet` additionally multiplies the drawn alpha by a third travelling field (sheet contrast)
  for visible curtains.
* A storm: speed 15, gust strength 8, sheet contrast 0.7, sheet drift 6.

## Water and ground gates

* `Underwater true` — the volume lives BELOW the live ocean surface: the sim puts a particle that is
  above the surface (same FFT + shore sampling as `WaterFloor`) back at a random depth under it, so
  a bubble reaching the surface pops and re-forms below; the draw hides the whole volume while the
  camera is above SEA LEVEL (`u_ocean_seaLevel`, the coarse gate). `Effects/underwater.pfx` (silt +
  bubbles).
* `AboveWater true` is the inverse (a particle under the surface goes back up over it, hidden
  while the camera is under sea level): `Effects/dust.pfx`. On a non-volume emitter only the draw
  gate applies: the ocean spray carries it so the spray hides while the camera is under the sea.
* `WaterFloor true` — the LIVE wave surface (the displaced FFT height at the particle's XZ, the field
  the water is drawn with) is a floor. On a VOLUME emitter a particle that reaches it is handled exactly like the
  bottom exit (precipitation dies, other volumes restart at the box top), so rain never sinks through a wave; on a
  finite-life emitter (the spray) it lands and fades out there. A
  cheap reject on the calm level plus the crest band (`u_fog_waveBand`) keeps the cascade taps to the
  particles near the water.
* `HeightFalloff <m>` — alpha falls off as exp(-height above the ground / m), the ground being the
  terrain or the local water level (the draw binds the terrain-data cascades at 6, refreshed per
  frame like the sim's); dust hugs the ground.

## Built-in ambient effects (`ParticleSystem::m_builtins`)

`Rain`, `Snow`, `Dust`
(`Effects/dust.pfx`, motes + fluff) and `Underwater`, each a `Particles/<Name>` toggle that
creates/destroys one camera-following instance, with `<Name> count / size / alpha / size variation` multiplier tweaks
applied on top of the `.pfx` every frame. The values live in `Globals::settings.particleSystem`
(`ParticleSystemSettings`, registered by `Settings::registerParticleSystem` in `Settings.ParticleSystem`).

**Rain and snow also follow THE WEATHER**
(`Renderer::getWeatherAtCamera`: the precipitation split into snow and rain by the air at the camera - see
[`Docs/Context/RendererVK/Snow.md`](../RendererVK/Snow.md)): the volume exists while its share is at least 1 % and its
count is x that share (`BuiltinEffect::amount`); the toggle forces it on at the full count.

### The count tweak

Count scales the rate and the volume FILL COUNT, live in both
directions. Rain and snow are precipitation: the count sets the stream's rate (see above). The wrapping volumes
(dust, underwater) go up by spawning the deficit over the next frames, and down through
`ParticleEmitterGpu::volumeFrame.x` - a one-frame fraction the sim uses to retire a random subset of that emitter's
live particles, because a wrapping volume never ages out and has nothing else to remove.
