# Particle

> Library documentation for `Code/Particle`.
> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

GPU particles plus projected decals.

**This library is only the gameplay/authoring layer.** The GPU side — `ParticlePipeline`,
`DecalPipeline`, the GPU structs and the `MAX_*` caps in
[Layout.ixx](../../../Code/RendererVK/Private/Layout.ixx) — lives in RendererVK.

## `Globals::particleSystem`

[System.ixx:47](../../../Code/Particle/Private/System.ixx#L47).

* `initialize()` before world spawns (empty, but keep the call — it is the init seam; headless never
  calls it).
* **`update(renderer, dt)` once per frame on the main thread, AFTER `world.update` and before
  present.** It advances rate accumulators and bursts into renderer spawn requests, **re-uploads
  every emitter's GPU config** — which is why a live `.pfx` edit applies retroactively — and ages and
  submits decals. It is the ONLY place renderer emitter state is written.
* Each emitter of an instance owns a `RenderParticleEmitter` (RendererVK's RAII slot handle): destroying the instance
  retires its slots. So the global sits in `OC_SEG_GPU_EFFECTS` (InitSeg.h): it destructs after `~World` and before the
  renderer.

### Threading

`ParticleEffect::setTransform` / `setVelocity` write only their own instance's slot, so they are
**safe from the parallel entity pass** (one writer per instance) and stay lock-free.

Everything else takes `m_effectMutex` ([System.ixx:125](../../../Code/Particle/Private/System.ixx#L125)), because effect
create/destroy runs concurrently from parallel spawn jobs:

| Path | Locking |
|---|---|
| `createEffectInstance` | Builds the whole instance UNLOCKED — `getTexture` and the renderer slot API lock internally — and takes the mutex only for the id mint plus the `m_effects` push. |
| `getEffectDesc` | Double-checked: the `.pfx` file load runs outside the lock. A rare same-path race loads twice and the second `emplace` yields, costing only the extra IO. |
| `getTexture` | **Whole-body lock on purpose.** A racing double-load would mint an orphan texture slot that cannot be freed without `TextureManager::free`'s GPU-idle contract. |
| `setEmitting` | Locked — it is called at component spawn, which may run on a spawn job while another job's `createEffect` grows `m_effects` under `findEffect`. |

Descs are held as `shared_ptr<const>` by each instance, so `invalidateEffect` cannot dangle a live
one.

## `ParticleEffect` — the handle

Move-only RAII, like `PhysicsBody` / `RenderNode`. Destroying it **retires** the instance's live
particles over the next frames (a KILL flag), rather than popping them.

```
setTransform(pos, rot)   setVelocity(v)      // pass-safe
setEmitting(b)  isEmitting()                 // pauses continuous rates; bursts still fire
burst()                                      // queues every emitter's Burst count this frame
```

`createEffect` takes either a cached `.pfx` path or an in-code `ParticleEffectDesc` (copied). One
instance holds **one renderer emitter slot per emitter in its desc**; `MAX_PARTICLE_EMITTERS` is 256,
and running out logs and skips that emitter.

## Streams — one look along any number of lines

`ParticleSystem::emitStream(pfxPath, from, to, particlesPerSec)`: call it every frame, for every line that flows (main
thread). Particles of the `.pfx`'s FIRST emitter spawn at `from`, fly to `to` at the emitter's `Speed` and end there.
The game's mirror beams use it (`Effects/light_glitter.pfx`).

* **Why:** a renderer emitter slot holds ONE place a frame, and there are 256 slots for everything. A slot per line
  does not scale to a field of lines.
* **How:** a stream (one per `.pfx` path) holds `StreamSlots` (12) renderer emitters and MOVES them. `updateStreams`
  (the end of `update`) serves the next 12 lines of the frame's list, from a cursor that goes round: each served line
  gets its slot's config (position, the rotation that turns +Y along the line, `Life` = the line's length over the
  speed) and what it is due since its last turn (rate x frame x lines / served, the fraction dithered). **A particle
  keeps its own position, velocity and life**, so it does not notice that its emitter slot is at another line a frame
  later; only the per-emitter LOOK (colour, size, drag, turbulence) is read from the slot, and that is the same for
  every line.
* The packet of one turn starts a random way into the gap that the line's last turn left, so a line with a turn
  every 15 frames does not show a clump every 15 frames.
* The slots are made at the first call and released after ~600 frames without one.
* The `.pfx`: `Rate 0` (the stream decides), no `Offset` / `Direction` / `InheritVelocity`; `Life` is unused.

## Puffs — one-shot bursts with a hard cap

`createPuffStream(pfxPath)` (main thread, once per look; at most 4) returns an id; `emitPuff(id, pos)` asks for one
burst of the `.pfx`'s FIRST emitter (its `Burst` count) at a point, **from any thread** - the parallel entity pass
included. The game uses it for the reveal smoke (`Effects/reveal_smoke.pfx`: a demon that the light makes solid) and
the death burst (`Effects/demon_death.pfx`: an enemy unit that dies).

* **The cap is the point:** thousands of units can ask in one frame. `emitPuff` is lock-free (an atomic count over a
  fixed table) and keeps the first `MaxPuffRequests` (128) of the frame; the rest are dropped. `updatePuffs` (the end
  of `update`) keeps the ones within `PuffRange` (150 m) of the camera and draws at most `PuffSlots` (12) of them,
  picked evenly over the kept list, so one corner of a crowd does not take every slot. So a frame makes at most
  12 x `Burst` particles of a look, whatever the crowd.
* It moves 12 emitter slots from point to point, as a stream does (a particle keeps its own position and life).
* With no `update` (headless) the count stays at the cap and `emitPuff` returns at once.

## Simulation — on the GPU

Shaders `particle_begin.cs.glsl` → `particle_emit.cs.glsl` → `particle_sim.cs.glsl`.

* ONE persistent pool, `MAX_PARTICLES` = 512 K at 48 B each (30 MB with the dead stack and the two
  alive lists), with a dead-index stack and two alive lists ping-ponged by frame parity. **The pool is
  shared by every emitter AND every GPU producer**, and weather volumes hold their fill for the whole
  session, so the headroom above them is what everything else draws from.
* **A non-finite particle is retired by the sim** (the NaN guard in `particle_sim.cs.glsl`). Without
  it a NaN position or age can never age out — every comparison against NaN is false — while its NaN
  clip position rasterizes to nothing: **one leaked pool slot per event, permanent**, and enough of
  them exhaust the pool and stop every emitter. Written as an inverted compare, not `isnan`.
* **All dispatches are indirect, and the OUT alive count IS the draw's `instanceCount`** — so
  spawning never re-records command buffers.
* Sim: gravity, drag, noise turbulence, and optional screen-space collision against last frame's
  scene depth, with the bounce normal derived from it (`Particles → Depth collision`).
* Draw: billboards in scene colour in ONE pipeline — velocity stretch, flipbooks, per-particle
  lighting, soft depth fade, and premultiplied blend with per-emitter `additivity`
  (0 = smoke .. 1 = fire). `cullMode = None`, depth test on, **depth write off**.
* **`Lit true`** = per particle (in the vertex shader): the GI irradiance (× "GI/Strength"; from the baked
  irradiance volume, draw-set binding 10, while "GI/Irradiance volume" is on — see RendererVK) + sun + ambient PLUS
  the scene's punctual lights through the LIGHT GRID (the forward pass's own light-info / grid / table
  buffers, bindings 7..9 of the draw set): each covering light adds its falloff-attenuated colour
  isotropically (a particle is a scattering speck with no normal; spot cones apply, area and beam lights
  count as points). `EmissiveFloor` blends toward unlit.
* It is the `"Particles"` scene stage inside "Scene forward", AFTER the far-trees / cloud / fog apply stages and the
  beam cards, before the force fields (the stage table, `RendererState::buildSceneStages` in
  [RendererRecord.cpp](../../../Code/RendererVK/Private/RendererRecord.cpp)).
* **Fog — each particle fogs itself.** The composites blend `layer + scene x T` over the scene colour, and a particle
  writes no depth, so drawn before them a drop in front of the sky was dimmed by the cloud's transmittance. The vertex
  shader takes the fog from the camera to the particle centre (`particleFog` = `volFogTo` of `vol_fog.inc.glsl`, which the smoke apply shares: the fog's integrated froxel volume +
  aerial LUT, bindings 12 / 13, through the centre view as `vol_apply.fs.glsl` does; nothing while "Fog/Enabled" is
  off) and the fragment shader puts the particle under it: `out = F.a x particle + occlusion x F.rgb`, with
  `occlusion = alpha x (1 - additivity)` the blend's destination factor, so an additive particle adds only its fogged
  light. The fog compute's last barrier covers the vertex reads.
  * No far field: past the froxel volume ("Fog/Range") a particle keeps the fog to the volume's far plane (the
    analytic far field marches terrain and clouds per pixel - too much for a vertex).
  * A particle BEHIND a cloud or the far-tree layer draws over it.
* Tweaks under `Particles/*`: Enabled, Depth collision, Time scale, Log stats, Streak camera blur,
  Anisotropy, the Wind sheet trio and the Rain occlusion set (see below), plus the built-in effect
  toggles and Ocean spray / River mist.

### Diagnosing "the particles stopped"

**A pool that has run out is otherwise invisible**: `particle_emit` rolls its dead-stack pop back and
returns, so every emitter stops at once and the system looks switched off. Two GPU counters
(`c_dropSpawns`, `c_dropBroken`, zeroed by the begin pass each frame and read back at the end of the
sim) close that hole:

* **`Particles: POOL EXHAUSTED ...` is ALWAYS on** — first frame, then at most once a second, with a
  `pool recovered` line. It prints the dropped count, alive, dead of `MAX_PARTICLES`, the latched GPU
  spawns and the emitter count, which is enough to name the culprit.
* `Particles: retired N non-finite particles` (once a second) means a live NaN source upstream. The
  guard stops the leak; the source is still a bug.
* `Particles/Log stats` adds the full per-second line, with `dropped` and `broken`.

> The logged "GPU spawns" must read the latched `c_gpuSpawnConsume`, never `c_gpuSpawnCount`: the begin
> pass zeroes the latter for the next frame's producers before the readback is taken (it would always
> read 0).

## The GPU spawn path (other compute passes driving particles)

Besides the CPU spawn map, ANY compute pass that runs before the particle sim in the frame can spawn:
it binds the particle COUNTERS + SPAWN REQUEST buffers (`Renderer` hands out
`ParticlePipeline::getCountersBuffer / getSpawnRequestBuffer`), includes `particle_spawn.inc.glsl` and
calls `particleRequestSpawn(pos, vel, emitterSlot)`. A request names an ordinary emitter slot - a
`.pfx` instance the CPU owns, whose slot it published to the producer - so the look (life, size,
colour, lighting, stretch, texture) stays authored, while the producer decides position and velocity
(the emitter's spawn shape / cone / speed are skipped; velocity inheritance still applies).

* `particle_begin` latches the request count (clamped to `MAX_PARTICLE_GPU_SPAWNS` = 64 K per frame
  across all producers), sizes the GPU emit dispatch (`c_gpuEmitGroups`, indirect) and zeroes the
  counter for the next frame's producers; `particle_emit` in its `PARTICLE_GPU_SPAWN` variant consumes
  the requests right after the CPU emit. Everything after that is the ordinary chain.
* The pool (`MAX_PARTICLES`) is shared with the CPU emitters: a producer budgets its rate.
* `Particles/Log stats` prints the latched GPU spawn count.

**First producer: ocean spray** (`ocean_spray.cs.glsl`, the last `OceanSimulationPipeline` step -
see RendererVK). The Particle system owns one `Effects/ocean_spray.pfx` instance (`Particles/Ocean
spray`, `Rate 0`) and publishes its FIRST emitter's slot through `Renderer::setOceanSprayEmitter` every
frame; the producer spawns mist on breaking crests at `Ocean/Spray *` rates. **One emitter**: the
producer has no look selection, so further emitters in the asset would never be reached.

**Second producer: river mist** (`River/river_mist.cs.glsl`, the head of the particle sim pass - see RendererVK).
The same pattern: one `Effects/river_mist.pfx` instance (`Particles/River mist`, `Rate 0`, ONE emitter, world scale,
no `WaterFloor` / `AboveWater` - those are the sea's surface), its first emitter's slot published through
`Renderer::setRiverMistEmitter` every frame.

**The spray is authored at the MODEL sea's scale** and rides "Ocean/World scale" (s, read through
`Renderer::getOceanWorldScale`): `update` multiplies the spray instance's size, gravity, turbulence
accel and scroll by s and divides the turbulence frequency by s; the renderer does the same to the
`Ocean/Spray *` metres and m/s (rate per m² ÷ s²). Drag, life and velocity stretch are times and stay —
the sea keeps its model periods.

## Weather volumes (rain / snow)

An emitter with a non-zero `Volume x, y, z` (box half extents) is a WEATHER VOLUME
(`PARTICLE_FLAG_VOLUME`): the emit pass spawns uniformly inside the box, the sim WRAPS a particle
that leaves a face back in through the opposite one (`particleVolumeWrap`) and never ages it out, so
`Count` particles fill the box once (spawned over the first frames - half the frame's spawn cap per
volume) and stay. The draw pins the life fraction at 0.5 (mid colour/size) and replaces the fade
envelope with an XZ edge fade over the outer 20 % of the box, so the side wrap seam never pops.

* `Precipitation true` (rain, snow; `PARTICLE_FLAG_PRECIPITATION`) — a STEADY STREAM instead of a restart. `update`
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

* `FollowCamera true` — the box rides `Renderer::cameraPos()` + `Offset` with an identity rotation
  (the wrap is per world axis), so the instance transform is ignored and the box never drains behind
  a moving camera. Put the box BELOW the camera (`Offset 0, -10, 0`) so the streaks fall through the
  view.
* `Occlude true` — the shelter test: `update` unions every occluding box and hands it to
  `Renderer::setRainOcclusionVolume`; the sim samples the renderer's top-down RAIN OCCLUSION MAP
  (see RendererVK: ray-traced against the TLAS, so it needs RT on; solid geometry shelters fully, foliage
  stops "Particles/Rain occlusion foliage block" of the rain per layer - a fixed draw per drop) and a particle deeper than the roof surface at its XZ (by more than
  "Particles/Rain occlusion bias") is sheltered: precipitation dies there; any other volume restarts at the box top at
  a FRESH RANDOM XZ - the same XZ would drop it straight back onto the roof, and a box top that is itself indoors
  would pin it there. The map traces the terrain too, so the ground is a floor. Tweaks `Particles/Rain occlusion*`.
* `WindResponse <1/s>` — the horizontal velocity relaxes onto the renderer's WEATHER WIND
  (THE wind, `Sky/Wind` speed / direction / gust strength / gust size - the vegetation, fog, ocean and clouds read
  it too - plus the rain's own `Particles/Wind sheet contrast / sheet size / sheet drift`, `Ubo::weather` / `Ubo::particles`) at that rate; heavy drops ~1, flakes ~4, 0 = ignores wind. The
  local wind is the mean PLUS a 2D gust vector of "gust strength" m/s from two large-scale noise
  fields (`weatherWindAt`, particle.inc.glsl) - absolute, so flurries exist in calm air. The fields
  travel along the wind direction at "sheet drift" plus half the wind speed (a gust front sweeps
  even in light wind), so they pack the drops into moving bands = the density waves of a storm;
  `weatherSheet` additionally multiplies the drawn alpha by a third travelling field (sheet contrast)
  for visible curtains. A storm: speed 15, gust strength 8, sheet contrast 0.7, sheet drift 6.
* No terrain floor: a drop below the ground is hidden by the depth test until it wraps, which is
  correct for every camera that cannot see under the terrain.
* `Underwater true` — the volume lives BELOW the live ocean surface: the sim puts a particle that is
  above the surface (same FFT + shore sampling as `WaterFloor`) back at a random depth under it, so
  a bubble reaching the surface pops and re-forms below; the draw hides the whole volume while the
  camera is above SEA LEVEL (`u_ocean_seaLevel`, the coarse gate). `Effects/underwater.pfx` (silt +
  bubbles). `AboveWater true` is the inverse (a particle under the surface goes back up over it, hidden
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

**Built-in ambient effects** (`ParticleSystem::m_builtins`): `Rain`, `Snow`, `Dust`
(`Effects/dust.pfx`, motes + fluff) and `Underwater`, each a `Particles/<Name>` toggle that
creates/destroys one camera-following instance, with `<Name> count / size / alpha / size variation` multiplier tweaks
applied on top of the `.pfx` every frame. **Rain and snow also follow THE WEATHER**
(`Renderer::getWeatherAtCamera`: the precipitation split into snow and rain by the air at the camera - see
[`Docs/Context/RendererVK/Snow.md`](../RendererVK/Snow.md)): the volume exists while its share is at least 1 % and its
count is x that share (`BuiltinEffect::amount`); the toggle forces it on at the full count. The values live in `Globals::settings.particleSystem`
(`ParticleSystemSettings`, registered by `Settings::registerParticleSystem` in `Settings.ParticleSystem`). Count scales the rate and the volume FILL COUNT, live in both
directions. Rain and snow are precipitation: the count sets the stream's rate (see above). The wrapping volumes
(dust, underwater) go up by spawning the deficit over the next frames, and down through
`ParticleEmitterGpu::volumeFrame.x` - a one-frame fraction the sim uses to retire a random subset of that emitter's
live particles, because a wrapping volume never ages out and has nothing else to remove.

## `.pfx` effects

A `ParticleEffectDesc` is a named set of `ParticleEmitterDesc`s — fire = flames + smoke + embers.
`loadParticleEffect(path, ...)` parses the text asset; the **full grammar is documented at
[Effect.ixx:119](../../../Code/Particle/Private/Effect.ixx#L119)**, every entry optional. Demos: `Assets/Effects/fire.pfx`,
`rain.pfx`, `snow.pfx`, `dust.pfx`, `underwater.pfx`.

Emitter fields group as **appearance** (texture, flipbook cols/rows/fps, colorStart/End, additivity,
fadeIn, fadeOutStart, softFadeDistance, lit, emissiveFloor), **spawning** (rate, burst, spawnRadius,
spawnShell, coneAngleDeg, speedMin/Max, localOffset, localDirection, inheritVelocity), **weather
volume / water** (volume, count, followCamera, occlude, precipitation, windResponse, underwater, aboveWater, waterFloor,
heightFalloff - see above), **motion** (lifeMin/Max, gravity, drag, turbulence + frequency + scroll,
collide, collisionBounce) and **shape over life** (sizeStart/End,
sizeVariance, velocityStretch, spinMax, randomRotation).

An empty `texturePath` renders a procedural soft round sprite (`PARTICLE_TEX_NONE`). Textures load
through `Renderer::loadEffectTexture` into the bindless array, cached per path.

## Decals

`spawnDecal(DecalDesc, pos, normal)` — pos is the hit point, normal the surface normal. Returns an id,
or 0 if the spawn was dropped.

* Aging pool: `lifetime` 0 = persistent; `removeDecal` turns it finite so it fades out over
  `fadeOutTime`; the oldest **non-persistent** decal is evicted at `MAX_DECALS` = 4096.
* Pushed per frame through the lock-free `Renderer::addDecal`.
* Drawn as ONE instanced draw of unit cubes — the `"Decals"` scene stage, after static meshes (and the debug-only GI probe impostors).
  `cullMode = Front`, **depth test and write both off**, premultiplied blend.
* The FS reconstructs the surface from the scene depth (and derives the surface normal from it), projects into decal space (+Z axis),
  angle-fades (`angleFadeDeg` / `angleFadeWidth`) and blends. `DECAL_FLAG_LIT` approximates sun + GI.
* Being pure screen-space, decals wrap static AND skinned geometry.
* Tweak `Decals → Enabled`.

## `ParticleComponent` (lives in Entity)

`Component Particle` in a `.pre`: `Effect <path.pfx>`, optional `Emitting false`.
Demo: `Entities/Debug/particleFire.pre`.

It follows the entity's world transform every update and feeds a **finite-difference velocity**
(`lastPos` → current) to the emitters, which drives velocity inheritance and stretch.
