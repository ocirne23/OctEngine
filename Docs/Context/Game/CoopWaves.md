# Co-op: the night waves and the weather

The enemy waves of the co-op mode: when they come, how big they are, where they spawn and march, the enemy unit types and their
costs, the wave recipes (archetypes, sprinkle, heavies, body cap, low-tier mass), the raiders; and the co-op weather (rain / snow
spells, night temperature). Read [CONTEXT.md](CONTEXT.md) and [Modes.md](Modes.md) first.

**Code:** `Code/Game/Private/MatchCoop.cpp` (`tickWaves`, `queueWave`, `tickCoopSpawns`, `tickRaiders`, `tickCoopWeather`,
`c_waveArchetypes`), `Npc.cpp` (`spawnLooseUnits`), `Assets/Entities/Game/enemy*.pre`; tweaks "Game/Coop", "Game/Weather".

**See also:** [CoopLight.md](CoopLight.md) (the sun as the clock, burn, shadow form, demon bubbles), [CoopEvents.md](CoopEvents.md) (the faction
layer, the spawn fog), [Units.md](Units.md) (parked loose units, the far tick), [SaveLoad.md](SaveLoad.md) (the pending trickle).

## When: the night waves

With "Spawn enemies" on, at NIGHT only. `tickWaves`: the dusk edge (`m_night`) counts a night (`m_nightIndex`) and launches the
first wave at once; then one wave every `nightWaveInterval()` until dawn - the night's length (from the sun cycle's latitude, day of
year and speed) over "Waves per night" (14), held to 5 .. 300 s, so the COUNT of a night's waves is a setting and the sun cycle only
says when they come - each from its own random direction.

**A night builds up** (`m_nightWave`, `m_waveScale`): see Wave size. "Wave variation" (0.4) is also a random +- on the pause to the
next wave. The scale is rolled AHEAD (at dawn for the night's first wave, at each launch for the one after) and is in
`nextWaveBudget`, so the HUD's "Next wave power" is the wave that will come. The dawn edge drops the points still queued and sets
`m_nightWave` back to 0.

No wave comes before a built Base stands ([Economy.md](Economy.md)), and the night's first wave waits for the beacon's ignition
([CoopLight.md](CoopLight.md)).

## Wave size

**Two separate growths** (`nextWaveBudget`): wave k (0-based) of night n (0-based) =

```
"Wave budget" (200) x "Night growth (x)" (1.5)^n x (1 + "Wave growth per wave" (0.2) x k) x random(1 +- "Wave variation" (0.4))
```

INSIDE a night the waves grow (the last of 14 is 3.6x the first), and that build-up starts again at every dusk; ACROSS nights the
whole night grows by "Night growth". **It does not depend on the sun cycle**: a faster cycle, another latitude or day of the year
moves the waves closer together or farther apart, never their count, so the wave power is the same at any time speed.

`waveLevel()`: the NIGHT number (0-based; by day the coming night) sizes every wave of a night; the recipes unlock by the 1-based
night (`minWave` = the first night).

**The first night has variety of its own**: a recipe with `WaveArchetype::firstNight` = N also rolls from that night's wave N on
(0-based, `m_nightWave`), under its `minWave` - the first wave is the plain swarm, then swarm + runners and the grunt push (1), the
skirmish (2), the runner rush (3), the warrior scouts (4). No spitter comes on the first night. `m_waveIndex` still counts waves
(GWv, the log).

## Launching a wave: `queueWave`

1. Picks a RANDOM compass direction and the spawn point on enemy land ("Wave distance" .. "Wave max distance", see Where
   a wave comes down, below).
2. **Sizes the wave in BUDGET POINTS**, not unit counts (`nextWaveBudget`: Wave size, above). Each type
   spends its "Cost \<type\>" tweak, **so a brute-heavy archetype fields far fewer bodies than a swarm flood of the
   same budget.** The "Max enemy units" cap (40000, counting every live unit) converts at the cheapest cost, minus
   the points still queued; the clock and the wave index advance even at the cap.
3. Rolls the archetype, sizes the spawn blob, seeds ONE lane, raises the spawn fog and fires "GWv" at clients.

**`tickCoopSpawns` TRICKLES the actual spawns** ("Spawns per frame" 150), so a huge wave enters over seconds rather
than one hitch. An unaffordable roll downgrades to the mix's
cheapest type; if even that does not fit, the wave ends. **The trickle is THREADED:** the frame's
rolls (budget math plus glm RNG, main-thread — `linearRand` is not thread-safe) collect into
`NpcSystem::spawnLooseUnits`, one `World::spawnBatch` fan-out per frame, with team/order fixup serial
after the join.

All spawns are loose units — **sourceId 0: no route, no population accounting.** The authority HUD
shows "Next wave (s)".

## Where a wave comes down, and its spawn blob

**A wave comes down on ENEMY LAND** (`queueWave`, the faction layer in [CoopEvents.md](CoopEvents.md)): out from the Base along a
random direction, from "Wave distance (m)" (70, the nearest) on in 8 m steps, at the first point whose value is under neutral
(untouched land or the enemy's) and stays so for the next step, + 16 m; "Wave max distance (m)" (400) at the latest. So the demons
come from farther away as the players' land grows. With the layer off it is the plain ring at the nearest distance. The bodies
appear in a disc of at most half the nearest distance, 1 m over the terrain, and march to the NEAREST own building that can be
attacked (`waveTargetFrom`: a flying ship's are out of reach; none → the ground under the ship), 6 m short of it.

**The blob:** bodies land in a disc around `m_waveOrigin` (the spawn point), **sized ONCE per wave in `queueWave`
by `waveSpawnRadius`: the AREA scales with the wave's expected body count, so the areal density is
the same in wave 1 and wave 20.** Body count = the queued points / the MIX's weighted mean cost, and
`r = sqrt(bodies · "Wave spawn area per unit" (6 m²) / π)`, clamped to [8 m, `c_waveRadiusMax` 300 m]; the trickle
holds the disc to half the "Wave distance", so it never reaches the Base, and puts each body 1 m over the terrain. It
rides the save (`WaveTrickle/Radius`), so a mid-wave load keeps the same blob.

> Do not size the radius off the REMAINING budget: parked bodies never push each other apart, so a stacked disc only
> resolves as box3d shoves them out once a player comes near, and a shrinking disc packs the wave's tail tightest.

Spawn points then roll up to 6 times against the last `c_waveRecentSpawns` (32) spawns at 2 m
spacing, **so parked bodies rarely overlap in the first place.**

## The march, and the raiders

Each unit is `orderMove`d to the nearest own building on the incoming side (`m_waveDest` = `waveTargetFrom`, ±4 m jitter);
the lock releases on arrival OR at the first enemy structure inside "Order break radius" (15 m —
`GameUnitParams::orderBreakRadius`, checked by the unit's combat probe), and the AI takes over,
hunting the NEAREST structure — without the break the whole wave marches past everything to the Base.

**THE RAIDERS** (`GameMatch::tickRaiders`, authority, every 1 s): the AI looks only within "Target search radius" (the
range gate, Targeting range gates in [Modes.md](Modes.md)), so a unit that broke an outlying building stood there when the next one
was farther. Every AI-team unit with NO order (`targetLocked` off: a wave's after its march, a Spawner's brood) whose nearest
standing own building (`waveTargetFrom`'s rule) is more than that radius + 2 m away gets a new march order to it (6 m short on its
side, +-2 m of jitter); the order breaks and the AI takes over there again. So a wave eats its way through the base.

## Unit types and costs

`ENpcType`: Grunt, Brute, Runner, Spitter, Swarm, Elite, Giant, Titan, Lobber, Spawner, Warrior, Bulwark, Aegis.
Costs are the "Game/Coop" "Cost \<type\>" defaults.

| Type | Cost | Notes |
|---|---|---|
| Grunt / Brute / Runner / Spitter / Swarm | 3 / 25 / 2 / 10 / 1 | The barracks tier. Spitter is enemy-only. Grunt, Runner and Swarm are HEALTH-ONLY bodies (no Component Force). |
| Warrior | 5 | `enemyWarrior.pre`: the tough grunt (80 hp, harder hits, a bit bigger and yellow) — a BARRACKS option too (12 energy, 3 pop); "warrior line" from wave 4, "shield wall" from 6. |
| Elite / Giant / Titan / Lobber / Spawner | 15 / 100 / 500 / 30 / 40 | **Enemy-only elite tier**, `enemyElite/Giant/Titan/Lobber/Spawner.pre`. |
| Bulwark / Aegis | 8 / 50 | **Enemy-only SHIELDED demons** (a bubble + a shield battery, see Demon bubbles in [CoopLight.md](CoopLight.md)): `enemyBulwark.pre` (35 hp, 150 battery, a 4.5 m bubble, violet; the sprinkle from night 1 like the Warrior) and `enemyAegis.pre` (150 hp, 700 battery, a 10 m bubble, slow, siege bite 80, dark indigo; the sprinkle from night 4 like the Spawner). |

* **The Lobber** is `Ranged` with `ShotKind 1` = the slow SPLASH shell `enemyLob.pre`
  (`SplashRadius 3`, 12 unit / 18 structure damage; no field of its own: a plain arc). **The shot is a real LOB**
  (`NpcSystem::service`, the fire requests): onto the target's place, the flight time = the distance / "Lobber shot
  speed" (14, the horizontal speed), at least 0.8 s and long enough for a launch 45 degrees up or steeper (over a wall
  in front of the target), the vertical speed solved for the gravity. (Tried a straight shot at that speed, dropped
  because it fell short of everything but a near target.)
* **When a ranged unit fires** (`GameUnitComponent::tickCombat`; the Lobber, the Spitter, the Spawner): only at a real
  target (`walkIsTarget`) within its `StandoffRange`, never at a march order's spot. **A ranged unit that comes into its
  range of its order's spot ENDS the order** and hunts from there (a wave's spot is the ground 6 m short of a building;
  a melee unit's order ends at a structure in its break radius, which a unit that holds at its standoff never reaches -
  so it stood there and fired at the empty spot). **It looks for a target as far as it shoots**: `resolveNavTarget`'s
  range gate is the larger of "Target search radius" and its `StandoffRange`.
* **The Spawner** is a tough ranged-stance hive: `ShotKind 2` makes each "shot" a LOOSE Swarm body
  born beside it toward its target every `FireInterval` while it holds at `StandoffRange`. **The
  births are loose units — no wave budget, no cap — so the hive itself is the thing to kill.**
* `isBarracksUnitType` allows only Grunt / Brute / Runner / Swarm / Warrior; **an old
  Spitter-barracks save loads as a Grunt barracks.**

## Wave composition

### Archetypes (`c_waveArchetypes`, [MatchCoop.cpp](../../../Code/Game/Private/MatchCoop.cpp))

ONE archetype per wave: a named recipe of weighted types (up to 5 — "endgame"), **gated by a minimum
night** (`minWave`, 1-based), weights jittered ×0.6–1.4, and **never the same recipe twice in a row** when a choice
exists.

| Min night | Recipes |
|---|---|
| 1–3 | swarm · swarm + runners (2) · grunt push (2) · brute pack (2, the first Brutes) · runner rush (3) |
| 4–6 | warrior line (4) · spitter siege (4) · brute hammer (5) · shield wall (6) · combined arms (6) |
| 7–8 | brute wall · **elite guard** (7) · the works · **lobber barrage** (8) |
| 9–10 | **giant push** · **hive** (9) · siege column (10) |
| 11–13 | **titan** (11) · **hive siege** (12) · endgame (13, all four elites) |

`sampleMix` samples the wave's stored jittered copy per spawn (its own SplitMix64 roll: `glm::linearRand` never reaches
the top ~0.4 % of its range, so the mix's last, rarest entry was never rolled). The wave log names the recipe.

The sprinkle, the heavies and the pool (below) are entries of `m_waveMix` (capacity 14: a recipe's 5 + the sprinkle + 2
heavies + the pool's 6), so the save holds them.

### The sprinkle

`queueWave`: each wave adds ONE strong type on top of its
recipe, with a weight that gives it 15 % of the wave's points (`c_sprinkleShare`; the mix weights are per body, so
the weight is `share * sum(w * cost) / ((1 - share) * cost)`, the `addShare` lambda). Candidates by the night (1-based):
Warrior 1, Bulwark 1, Brute 2, Elite 3, Spawner 4, Aegis 4 (`c_rareChance` 15 % of the waves from a type's rareLevel,
every wave from its minLevel; all six have the two equal now; the table is by rising cost) — only a type the recipe
does not have, and only when the share pays for half a body or more. The roll is between the two most expensive
candidates, so from night 4 it is the Spawner or the Aegis.

### The heavies

`queueWave`, after the sprinkle; `c_heavies`: Giants and Titans, on top of the recipe and the sprinkle
(not when the recipe has them already). From its MAIN night a heavy is in EVERY wave with its share of the points, one
body at least: **the Giant from night 5 (20 %), the Titan from night 6 (15 %)**. The night before, a SCATTERING: in
30 % of the waves (`c_scatterChance`) a few bodies' worth of points - 2 Giants on night 4, 1 Titan on night 5. A share
over 50 % (a wave too small for the body) is skipped.

### The body cap

`queueWave`, last: the points grow x "Night growth" a night, so late nights would field hundreds of
thousands of small bodies. The bodies a wave may buy = "Target enemies alive" (20000) less the demons alive now, held
to 1/8 .. 1 x "Wave max bodies" (10000). When the queued points (`m_wavePendingBudget`, a tail included) would buy more
with the mix, **the mix shifts to the costly types**: every weight x cost^a, a (0 .. 4) found by bisection as the
smallest that brings the mean cost per body to points / bodies - the recipe keeps its character, the elites take its
points. First the ELITE POOL the night has unlocked joins at weight 0.01 where missing (Brute 2, Elite 3, Aegis 4,
Giant 5, Titan 6, Lobber 7), so a swarm recipe has something costly to shift to. At a 4 the shift is at its most; the
"Max enemy units" cap (40000) stays the last guard. The Hive's births are loose units outside every budget.

### The low-tier mass

`queueWave`, with the body cap; every wave: the FODDER types - Swarm, Runner, Grunt - keep at
least "Low-tier share of a wave's bodies" (0.6; 0 = off) of the wave's BODIES, whatever the recipe and the shift do. A
recipe with fewer fodder bodies gets more of them (their weights x one factor; a recipe with no fodder type gets the
Swarm), and the body cap's shift works on the OTHER types only: it makes them costlier, to pay for the mass. So an elite
recipe (a brute wall, an elite guard, a titan) is a horde with its elites in it, not a handful of elites. The points of
a wave are the same: more fodder bodies means more bodies in all, up to the body cap. (Tried the shift over all types,
dropped because the late and the elite waves lost their small units.)

## The weather

**`tickCoopWeather`** (authority; "Game/Weather"), every update, with its OWN dusk / dawn edge detector
(`m_weatherNight`: independent of the waves, so a match with "Spawn enemies" off has weather too; -1 at the match start
and after a load = the weather of the time it is then, so a loaded night rolls anew).

* **THE PRECIPITATION comes in SPELLS.** Each spell lasts a random time between "Spell min (s)" and "Spell max (s)"
  (60 .. 240) and is DRY, or WET by the chance of the time of day: "Rain chance at night" (0.35), "Rain chance by day"
  (0.08). A wet spell's precipitation lies between "Rain min" (0.12) and "Rain max" (1) by the SQUARE of the roll: mostly
  light, now and then a storm. So a night has dry stretches, showers and sometimes a storm, and a day may have a shower.
  The row eases to the spell's value in 1 s steps over 12 s (`m_weatherTarget`), so rain comes and goes. A dusk or a
  dawn ends the running spell: the new time of day rolls its own. (Tried one roll at dusk for the whole night, dropped
  because half the nights rained from dusk to dawn at one strength.)
* **THE AIR** (`setCoopWeather`, at the edge): a night's offset between "Night temperature min / max (C)" (-6 .. 0),
  rolled at dusk; the dawn sets it to 0. The match's end sets both to 0.

They go into the Synced "Weather" rows
(`Globals::settings.weather.precipitation` / `temperatureOffset`), so every peer builds the same snowpack; only the
authority rolls, so `glm::linearRand` is fine here. Whether it falls as rain or snow is the climate's: the renderer
splits it by the air temperature (see [`Docs/Context/RendererVK/Snow.md`](../RendererVK/Snow.md)), so a warm map gets
rainy nights and a cold one snowy nights. "Co-op weather" off leaves the "Weather" rows as they are set. The weather is
not in the save.
