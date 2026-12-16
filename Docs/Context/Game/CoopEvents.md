# Co-op: the faction layer, enemy outposts, lightning and fog

The sandbox world's land ownership map (whose land each cell is, and its tint), the violet outpost beams around the Base, the night's
lightning, and the fog at a wave's spawn site. All of it is sandbox world only. Read [CONTEXT.md](CONTEXT.md) and
[Modes.md](Modes.md) first.

**Code:** `Code/Game/Private/Faction.ixx`, `Code/Game/Private/Faction.cpp`, `Code/Game/Private/MatchCoop.cpp` (`tickFaction`, `tickOutposts`, `tickLightning`,
`tickFogEffects`); tweaks "Game/Faction", "Game/Enemy outposts", "Game/Lightning", "Game/Fog".

**See also:** [CoopWaves.md](CoopWaves.md) (a wave spawns on enemy land; the weather), [CoopLight.md](CoopLight.md) (the night, the beacon),
[Sound.md](Sound.md) (the thunder).

## The faction layer

`FactionLayer` (`Game:Faction`, Faction.ixx / Faction.cpp), a member of `GameMatch`; `GameMatch::tickFaction`, every
instance off its own structure mirror, after the lightning. "Game/Faction" tweaks. The design is in
[`Docs/GDD.md`](../../GDD.md) (Influence: the faction layer).

* **The grid:** 4096 x 4096 cells of "Cell size (m)" (4: a 16 km square), world-fixed, centred on the Base when the
  Base first exists (snapped to whole cells). One byte a cell: 0 = fully the enemy's, 128 = neutral, 255 = fully the
  players'. **All land starts at "Start value" (127: one step UNDER neutral - no tint by day, see The night below)**, and
  the land outside the grid counts as that value (`sample`, and the renderer's `u_terrain_factionOutside`), so the grid's edge
  does not show. The simulated value is a 16-bit grid, 257 steps a byte step (a byte would stall: a slow step
  rounds to no change); the bytes are its rounded copy, which `sample(x, z)` / `sampleSide` (-1 .. 1) and the renderer
  read. 16 M cells x (2 + 1 source + 1 byte) = 64 MB.
* **Sources** (`setSources`, every frame; a disc, + = the players, - = the enemy): the live Base ("Base radius (m)"),
  every lit field bubble (`m_fieldZones`, its radius x "Field radius (x bubble)"), a wave's spawn site while its
  fog stands ("Enemy spawn site radius (m)", the enemy), and every enemy outpost ("Game/Enemy outposts" "Faction
  radius (m)", the enemy). They are stamped into a signed source field (a byte, -127 .. 127) at the start of
  each sweep: (1 - d / radius)^2 x the strength, a saturating sum. **Only the cells the last stamp and this one touch
  are written** (`m_stamped`: the stamped rectangles) - a whole clear of 16 M cells every sweep would be a hitch.
* **The spread** is a relaxation swept in place over the ACTIVE BOX only - the bounds of the stamped rectangles + 64
  cells (`c_boxMargin`: room for the bleed), set at each sweep's start - (box rows) x dt / "Sweep time (s)" (2) rows a
  frame; **a cell at rest is skipped** (no source on it, the same value all around: most of the box):
  `v += diffusion x (mean of the 4 neighbours - v)`, then under a source `v += |source| x (its side - v) x sweep /
  "Source time (s)"`. Both rates are clamped, so a long sweep cannot overshoot. **LAND KEEPS ITS VALUE:** there is no
  return over time (a return to neutral was built first and removed: it made every cell of held land move every
  sweep). Only a source of the other side takes land back; land outside the box is frozen.
* **The look:** at the end of each sweep that changed a byte, the cell RECTANGLE those changes lie in goes to
  `Renderer::setFactionMap` (a new grid sends all of it: 16 MB, once for each image of the renderer's pair); the
  terrain and what grows on it tint by the map (The faction map in
  [`Docs/Context/RendererVK/FactionMap.md`](../RendererVK/FactionMap.md)). "Enabled" off clears the grid and the
  renderer's map.
* **The night:** `tickFaction` passes the shroud's night (`shroudNight`, the value the clouds close by in `tickBeacon`)
  to `Renderer::setFactionNight` every frame. BY DAY only the land the enemy's sources hold (the outposts, the spawn
  sites) has the enemy's look; BY NIGHT all land UNDER neutral has the full look - the untouched land too, which is why
  it starts at 127 and not 128. The players' land (128 and over) does not change. The layer's bytes do not move: the
  step is in the shader, by a live value.
* **Not in the save and not on the wire:** each instance grows its own copy from its sources. The only game rule that
  reads the layer is the wave's spawn distance (`queueWave`).
* **A LOAD** (`loadGame`, co-op) clears the layer, so `tickFaction` makes it again around the loaded Base, and 0.5 s
  later (`m_factionSettleIn`: the field zones refresh first) puts the land under the sources at its END STATE at once
  (`FactionLayer::settle`, computed, not simulated: the pull only stops at 0 or 255, so every cell a source touches goes
  fully to that source's side; diffusion only softens the edge) and sends the whole map. **Until then no wave comes out**
  (`tickWaves`): a fresh layer is enemy land everywhere, so a wave would spawn at the min "Wave distance", which can be
  inside the base. Land that only the old history held (a field that is gone) is not restored.

## The enemy outposts

`GameMatch::tickOutposts`, called from `tickFaction` (so "Game/Faction" "Enabled" off stops it too), every instance.
"Game/Enemy outposts" tweaks. The design is in [`Docs/GDD.md`](../../GDD.md) (Enemy bases and outposts); built so
far: the ring, the beam and the faction source. **A site has NO building** (tried a prop with a field of darkness under
each beam, dropped because the players asked for the beams alone). **No rule yet:** an outpost spawns no wave and
cannot be attacked or claimed.

* **The ring:** "Count" (8) positions on a regular polygon "Distance from the Base (m)" (600) out, turned half a
  step, AROUND THE BASE THE PLAYERS PLACED: made when the Base exists (a blueprint too; `m_outposts`), and made again
  when the Base's place is another one (a load: `m_outpostBase`). No Base: no ring. Every instance derives the same ring
  from the Base's position; nothing is on the wire or in the save. A site's ground height: the terrain collider's where
  it is (it exists only near a camera), else the coarse ground's, probed again once a second.
* **The beam, AT NIGHT ONLY:** a violet glow-only column from each site's ground (`Renderer::addBeamColumn`: nothing in
  the light grid), its intensity x the shroud's night (`shroudNight`: it comes up as the clouds close at dusk and goes
  as they open at dawn; none under 1 %). "Beam height (m)", "Beam radius (m)", "Beam intensity", "Beam halo range (m)",
  and "Beam top fade" (the share of the height over which the glow fades out toward the top: the beam's tip fade) - 8
  of the frame's 32 columns. No vortex in the clouds.
* **The faction source:** each site pushes the land within "Faction radius (m)" (350) toward the enemy
  (`tickFaction`), from the moment the ring exists.

## Lightning

`GameMatch::tickLightning`, every instance, after the beacon. "Game/Lightning" tweaks. A LOOK only, rolled per instance
(not synced): no damage, no light on surfaces. Its sound: Thunder in [SoundSynth.md](SoundSynth.md).

* **When:** while the night (`1 - daylight()`) is over 0.5; the timer runs at the night's rate, and a gap is
  60 / "Flashes per minute" × a random 0.2 .. 1.8.
* **A flash** is one of the clouds' two flash slots (The flashes in
  [`Docs/Context/RendererVK/Clouds.md`](../RendererVK/Clouds.md)): a point inside the cloud layer, "Min distance" ..
  "Max distance" from the PLAYER (uniform by area), "Cloud light" × its level, "Cloud light radius (m)", "Colour".
* **A flash is 1 to 6 STROKES** (`lightningLevel`, all from the flash's seed; few strokes are the most common): each at
  a random time after the one before (most gaps short, some long), with a random strength and a random decay - one
  flash is a single pop, the next a long stutter. The level is their sum (x a little shimmer); the flash ends when the
  last stroke has died. "Flash time (s)" scales all the times (0.6 = the times as authored).
* **The vortex:** no flash is in the hole. While the hole is open (strength over 0.3), a point that falls inside the
  eye (the radius x the live eye scale), and "Vortex wall share" of all flashes, go to the EYEWALL instead, 10 - 85 %
  up the layer; an arc from there starts at the hole's inner edge and runs down inside the hole.
* **An arc** ("Arc share" of the flashes; slot 0 alone, so one a frame): from just inside the cloud base to the ground
  (`groundY`; the foot leans up to 30 % of the height off the top). 12 glow-only beam columns
  (`Renderer::addBeamColumn`: nothing in the light grid) along a random walk sideways ("Arc zigzag" × its length),
  pulled back to the line at the ground; the walk comes from the flash's seed, so the arc holds its shape while it
  flickers. "Arc intensity" × the level, "Arc radius (m)".
* **A fork** ("Fork share" of the arcs): 4 thinner, dimmer
  columns off the fifth point, 30 % of the arc's length, ending in the air. The columns draw only with the fog on (Beam
  lights in [`Docs/Context/RendererVK/Lighting.md`](../RendererVK/Lighting.md)); an arc + a fork take 16 of the frame's
  32 columns.

## The fog effects

`GameMatch::tickFogEffects`, every instance, right after `tickBeacon`. "Game/Fog" tweaks. Per-frame fog volumes
(`Renderer::addFogVolume`).

* **A wave's spawn site** (`addSpawnFog`, 4 slots, from `queueWave`; clients get the site in `GWv`: index, ground
  point, radius): for "Spawn fog time (s)" a violet fog BANK over the spawn blob ("Spawn fog density (1/m)", with its
  own glow "Spawn fog glow": the night gives fog no light) and a thinner COLUMN from the ground to the cloud base.
  Both fade in over 4 s and out over the last 30 %.
* **THE SIGNAL** stands in the column: a red, pulsing beam from the
  ground to the cloud base (`addBeamColumn`; "Spawn signal beam glow", "Spawn signal beam radius (m)"). A beam's glow
  is not dimmed by the fog or the distance, so it shows from the Base; red tells it from an outpost's steady violet.
* **The fields clear the fog:** one CLEARING volume (negative density, see `FogVolumeInfo`) per field zone
  (`m_fieldZones`: the merged shield bubbles, at most 16), added AFTER the sites - a clearing volume removes "Field
  fog clearing" of what the list holds before it, the height fog included. A box around the bubble with a soft edge;
  only inside the froxel range (the far field does not know volumes).
