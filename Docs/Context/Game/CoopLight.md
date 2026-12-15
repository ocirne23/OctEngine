# Co-op: the light rules and the beacon

What light does to the demons in the co-op sandbox world: the sun as the clock, daylight burn, fields, the shadow form, demon
speed, demon shield bubbles, shield-less bodies; and the beacon (the Base's light beam and the hole in the clouds).
Read [CONTEXT.md](CONTEXT.md) and [Modes.md](Modes.md) first.

**Code:** `Code/Game/Private/MatchCoop.cpp` (`stampLightRules`, `tickBeacon`), `GameUnitComponent` in Entity (`tickField`,
`setSolid`, `GameUnitParams`); tweaks "Game/Coop", "Game/Beacon", "Game/Enemies", "Sky/Clouds/Vortex".

**See also:** [CoopWaves.md](CoopWaves.md) (the night waves and their size), [CoopEvents.md](CoopEvents.md) (lightning, outposts, fog),
[BeamLight.md](BeamLight.md) (light as a resource, carried on beams), [RendererVK CloudVortex.md](../RendererVK/CloudVortex.md) (the cloud hole).

## The sun is the wave clock

`SkyParams::sunHeight()` (Settings: the sun cycle's elevation from "Time of day (h)", valid
the moment the time is written) is the one input; a day's length is "Sky/Sun cycle speed (x real time)".

* **The start:** the authority sets the time to "Start time of day (h)" (7; < 0 = keep it) in `spawnWorld` and switches the
  sun cycle on.
* **Night waves and wave size:** see [CoopWaves.md](CoopWaves.md).
* **Solar:** `GameStructureSettings::solarDaylight` (the same daylight) scales the solar yield: nothing at night.
* **Palette:** the ctor writes "Force/Teams" team 0 (warm gold) and team 1 (violet); `~GameMatch` restores them.
* **HUD:** "Sun": `Day N  hh:mm` / `Night N  hh:mm`. "Next wave (s)" shows at night only.
* **Save:** `NightIndex`, `Night`, `TimeOfDay` (a load sets the sun cycle's time), `NightWave` (the waves launched this night)
  and `WaveScale` (the size rolled for the next wave).
* Outside the sandbox world `stampLightRules` writes the neutral values (push on, no burn, daylight 1).

**A hand-set time:** the "Time of day (h)" tweak set by hand counts NO night: a `Tweak::onChange` listener (GameMatch) sets
`m_timeOfDayEdited`, and `tickWaves` then takes the sun's new state over and KEEPS THE DAY NUMBER (the HUD's "Day N" / "Night N" =
`m_nightIndex` + 1 by day, `m_nightIndex` at night): from day N into the night it is night N (`m_nightIndex` + 1, as at a dusk),
from night N back into the day it is day N again (`m_nightIndex` - 1; a dawn would make it day N + 1). `waveLevel()` is then the
same on both sides, and so is the wave power. The sun cycle writes the value directly, which fires no listener.

## Daylight burn

`stampLightRules` (authority, per frame) writes `GameUnitParams::sunBurnTeam` (the AI team) and `sunDps` = "Sunlight damage/s" (20)
plus `sunShare` = "Sunlight damage (share of health/s)" (0.04: of the unit's MAX health, so a big demon burns as fast as a small
one - a Titan's 3200 took minutes at the flat rate), both × a smooth step over the sun height 0.02 .. 0.2
(`GameUnitParams::sunBurn(healthMax)` = the health/s now): only with the sun OVER the horizon (the `daylight()` of the fields and
the mirrors starts a little under it, and a wave that comes out right after sunset must not burn in the dark). The unit's tick and
the far tick both apply it, so a demon nobody is near burns too.

## Fields do not push demons

`GameUnitParams::fieldPush` is false: a field does not push a demon. It walks through the shell, takes the graded exposure damage
("Field damage/s", 2: by the depth in the field; a demon sheltered by its own team's bubble takes none) and turns solid and drains
the emitter (`addLoad`). "Fields block demons" brings the push back for all; `FieldBlocked true` in a `Component GameUnit` brings
it back for one type. Either way only a demon with its OWN bubble is pushed (the emitter's readback); a shield-less one always
walks through.

### The field test on terrain

The force bake is ONE horizontal slice of the fields at one world height, made for the y = 0 maps. Two rules make it hold on the
terrain:

* `tickBeacon` moves the slice to 1 m over the Base's ground ("Force/Bake" "Sample height", restored in `~GameMatch`);
* a unit inside a field building's bubble by a PLANAR test, any height - the combat probe's `inEnemyBubble` (an emitter within the
  probe's ~20 m), or one of `GameUnitParams::fieldZones` (the merged bubble spheres of `collectShieldBubbles`, stamped with the SIM
  LOD zones every 0.25 s: they cover a large bubble's outer part, which the probe does not reach) - is in the field whatever the
  slice says: full exposure, and solid (`GameUnitComponent::tickField`, only with `flatGround` off).

Without them a demon on ground higher or lower than the slice stood in a bubble and read no field.

### Demon speed

`GameUnitParams::slowTeam` (the AI team) with `slowMult` = "Demon speed (x)" (0.7) and `fieldSlowMult` = "Demon speed in a field
(x)" (0.5): `GameUnitComponent::speedScale()` scales the walk speed in the steering and in the far tick - every demon is slower,
and slower again while it stands in a player field (`inField`, the field test of the shadow form, without the staff light and the
daylight). A field does not push a demon; it holds it back.

## Shadow form: when a demon is solid

`GameUnitParams::shadowTeam` (the AI team; "Demon shadow form" off = none): a demon is SOLID only

* where the opposing field is at least half the iso value (a little outside the drawn shell),
* in daylight,
* or within "Staff light radius (m)" of a PLAYER (default 0 = OFF: a player does not reveal a demon, and carries no field of its
  own; above 0, `GameUnitParams::lightPoints` is stamped per frame from our player and the client twins)

(`GameUnitComponent::solid`, set in its `tickField`). Not solid: its damage inbox is dropped (turret, melee, shells, the player
aura), turrets do not pick it, and its model is near-black. Field exposure and the daylight burn write health directly, so they
always land. The tint is not replicated: a client sees every demon solid.

## Demon bubbles

Three enemy prefabs author a `Component Force` and a shield battery:

| Prefab | Reach | Output | Bubble |
|---|---|---|---|
| `enemyBulwark.pre` | 10 | 1 | about 4.5 m |
| `enemyAegis.pre` | 22 | 1.9 | about 10 m |
| `enemyTitan.pre` | 30 | 2.2 | about 13 m |

Every other enemy prefab is health-only. A bubble squishes the players' fields at the equilibrium and drains the structures it
covers.

* **When it is on:** while the demon is near a player OR anywhere in the BASE AREA (a SIM LOD zone from the Base out to the
  farthest built structure + 20 m, see Zones in [SimLod.md](../Entity/SimLod.md)).
* **Collapse:** an empty battery collapses it for good: the bubble SHRINKS to nothing over 0.8 s (`m_shieldFade`; the output eases
  down to 0, which a client follows through the synced output), then the bubble is GONE (`GameUnitComponent::shieldGone`): its
  emitter is switched OFF (`tickField`, and World's bubble gate keeps it off - no field, no GPU slot), and the demon takes the
  SHIELD-LESS path of `tickField` (the baked field reveals and exposes it like any body). A heal that refills the battery brings
  the bubble back. **No floor field** (the player's shield keeps its 0.01): a floor field per collapsed demon added up over a crowd
  to a real, invisible field that bent the cannon shells and drained buildings.
* **The battery drains while the bubble pushes into a player field** (`tickField`'s emitter path): "Unit energy drain/s @ pressure
  1" (25) x the pressure x the tension - tiny alone, since a pressure is a field value near the iso value (0.01) - plus "Shield
  drain (battery share/s at iso)" (0.03) x the battery x pressure / iso (up to 4x): about 33 s of pushing at the iso pressure
  empties any battery, faster when pushed deeper.
* **A BARRACKS unit drains it too:** each one that stands in the bubble (planar, within its equilibrium radius; the nearest such
  bubble only, up to 16 m) takes "Game/Friendlies" "Barracks unit shield drain/s" (6) from that demon's battery (`tickCombat` →
  `drainShield`, the inbox the deflected shots use), so the own army breaks a bubble by walking into it.
* **While its battery holds, a shielded demon stands its ground:** where the fields push demons (`fieldPush` or `FieldBlocked`), it
  takes only "Game/Enemies" "Push on shielded units (x)" (0.2) of the push (`tickField`'s emitter path).
* **A bubble SHELTERS its own team** (`GameUnitComponent::isSheltered`: the baked field where it stands is owned by its team - its
  team's field is the strongest there and over the iso value; with no bake, its own bubble while its battery holds; one sample a
  tick, only when asked): a sheltered demon is not revealed by a player field (`setSolid`'s `inField`, and the planar field-zone /
  probe override in `tickField`, which ignored whose field was stronger), takes no field exposure, and is neither revealed nor
  burned by a Searchlight. A player field that reaches into a demon bubble but is the weaker one there does not own the point. The
  staff lights and the daylight still reveal it.

## Shield-less bodies

`ENpcType::Swarm` (`enemySwarm.pre`) is **the cheap horde body: health only, NO `Component Force`**,
so no bubble, battery or GPU readbacks. Built for many-thousand counts. **Every enemy type but the
Bulwark, the Aegis and the Titan (Demon bubbles, above) is health-only** (the barracks' Warrior and Brute included: they share the prefabs).

**Shield-less units interact with emitters through the BAKED PRESSURE FIELD**
(`ForceSystem::sampleBakedField` in the entity pass — a CPU bilinear tap, no per-unit GPU slot,
unlimited counts):

* **The baked field NEVER pushes:** only a unit with its own bubble is pushed (its emitter's readback,
  `GameUnitComponent::tickShieldBubble`). A shield-less body walks through the shell and burns, whatever
  `fieldPush` / `FieldBlocked` say.
* Exposure damage is GRADED by field depth (`smoothstep(0, iso, opposing) × fieldDps × mult`), so the
  burn grows over the shell's fringe instead of switching on at it (`tickBakedField`).
* ~3 frames latent.

**FALLBACK** with the bake disabled: `GameStructureComponent::bubbleRadius` (stamped next to
`strainable` in the death sweep as `reach × 0.5 × outputFrac`) gives the same exposure damage
CPU-side, with no push.

A shield-less body spawns with a **ZERO battery** (`energy = energyMax = 0` when `shieldOutput <= 0`),
so the label pass's shield-vs-health branch and the damage absorb never mistake it for shielded, and
damaged swarm show health bars like any unit. They still deposit `addLoad` strain.

## The beacon (sandbox world only)

`GameMatch::tickBeacon`, every instance, in `update` before the client branch, off the team-0 Base of the local
structure roster. "Game/Beacon" tweaks. **The cloud hole is the clouds' VORTEX** (see
[`Docs/Context/RendererVK/CloudVortex.md`](../RendererVK/CloudVortex.md)): its shape (eye radius, arms, falloff) stays in
"Sky/Clouds/Vortex".

* **Once, when the Base exists:** it saves the cloud values it takes (`m_beaconSaved`), sets the vortex "Enabled" and
  its centre to the Base (`Tweak::notifyChanged`: the one shader re-bake). `restoreBeacon` (the dtor, or "Enabled"
  off) writes them back.
* **Every tick the vortex's centre is set to the Beacon's place** (`clouds_vortexCentre` is a live UBO value: no re-bake). The
  Beacon stands on the land; the ship carries none.
* **Power** (`m_beaconPower`, eased over ~2 s) = the Base field's `outputFrac`; 0 for a dead Base. The energy charge
  is NOT in it (only in the spin): the Base generates only its standing draw, so a store a siege drained stays low
  until the field goes dark, and the hole would stay weak all night.

### The ignition (each dusk)

The clouds close first, with no hole. "Ignite delay (s)" after the night is full (`m_beaconNightSec`) the Beacon turns on.

1. **THE GLOW** ("Beam glow time (s)", `m_beaconGlow`): the beam brightens.
2. **THE CLIMB** (`m_beaconClimb`) runs WITH the glow, over "Beam glow time" + "Beam climb time (s)" together: the
   tip goes from 2 m up to the cloud base, the height growing geometrically (slow near the ground, faster in the sky), so
   the tip moves from the first moment. (Tried the glow first with the beam held at 8 m, then the climb: the beam stood
   still for the glow's time.)
3. **THE PIERCE** ("Pierce time (s)", `m_beaconIgnite`):
   the beam tears through - within the first quarter the hole is at full strength as a SMALL eye, the beam runs out to
   "Beam height (m)" (by a linear progress: the hole's eased one held the tip still at the cloud base) and the light on the
   clouds comes up - and over the whole time the eye GROWS from 5 % to its size (the vortex's live "Eye size scale"; 1 by day).

### At dawn

The coverage starts to fall at sun height 0, and the Beacon stays
LIT (`m_beaconLit`) until the shroud is down to "Light off at shroud" (0.5: a lot of sun is through the clouds
already). Then the LIGHT fades out (the glow runs back over "Beam fade out time (s)": the whole beam dims), then the
HOLE closes CALMLY (the pierce runs back over "Hole close time (s)", its strength fading over the whole time, not the tear's
quarter); the coverage is back at the day's at sun height 0.25.

### The shroud and the live cloud values

* **The shroud's night** (the `night` of `tickBeacon`, not `daylight()`): at dusk (time of day >= 12) the clouds close
  over a sun-height span of 0.2 down to "Shroud full at sun height (dusk)" (0); at dawn they open from 0 to 0.25. The
  night's first wave waits for the ignition (`tickWaves`).
* **Per frame, three LIVE cloud values** (no re-bake):
  * the vortex "Strength" = power × max(the pierce, "Day hole strength" × the daylight of the shroud) - the hole follows the
    ignition, not the shroud;
  * "Spin (deg/min)" = "Calm spin" .. "Pressure spin" by night × the missing charge;
  * the coverage in use (`CloudParams::coverageOverride`; the "Coverage" tweak stays the user's) = the clouds' coverage over the
    day (`CloudParams::dayCoverage`) by day, "Shroud coverage" (1) at night (`daylight()`); the restore sets it back to -1.
* **The night's deck is uniform:** "Coverage variation" and "Macro variation" go from their match-start values by day to 0 at
  night, so the shroud covers the whole sky. A panel edit of those rows does not hold while the beacon runs.

### The beam

**The beam is the glow in the air ALONE:** a `BeamLight` column (`Renderer::addBeamColumn`, not in the light grid)
from just over the Base's crown (3.2 m over its centre; the diamond floats inside it) up "Beam height (m)": "Beam
light intensity" × power, "Beam light range (m)", "Beam radius (m)"; its glow fades out toward the top over "Beam top
fade" of its CURRENT height, so the tip is soft while it climbs too (Beam lights in
[`Docs/Context/RendererVK/Lighting.md`](../RendererVK/Lighting.md)).

**Its light on surfaces is the Base's BUBBLE LIGHT in the beam's colour:** one `PointLight` with the Force bubble light's own
formula from the Base's live bubble (`getBubbleBounds`: lifted "Bubble light height" × r, range "Bubble light range" × r, intensity
"Bubble light intensity" × r², the "Force/Glow" tweaks) × the beam's glow. So it lights the base as the shield did, shrinks with a
starved field, and comes and goes with the beam; "Beam light intensity" does not touch it. While the beacon runs,
`tickBeacon` turns the Base's own bubble light off (`ForceEmitter::setBubbleLight`): one light for the Base, not two.
(A beam record for surfaces was dropped: a beam's light falls off from the tube, so at the column's intensity it lit
only a few metres and still held an 80 m range in the light grid.)

**At night only**: its intensity is power × (1 - the daylight), and none below 2 %.

**It also lights the clouds around the hole:** the vortex's "Eye light" (a live cloud value; the eye's axis is the Base) = the
beam's colour × "Beam light on clouds" × the same power × night, 0 while the beam is off. `restoreBeacon` writes the old light back.
