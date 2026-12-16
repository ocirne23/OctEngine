# Light on beams

How light (energy) moves between buildings with no cable: Mirrors and Hearths beam into hubs (Crystal stores, the Beacon, Lenses),
hubs level among each other and feed the emitters, turrets and wards. Links, ranges, rates, the light balance, the beams' look, the
"No light store in reach" badges, and the fields that sleep by day.

**Code:** `Code/Game/Private/Light.cpp` (`rebuildLightLinks`, `tickLight`, `levelLightNet`, `drawLightLinks`), `Code/Game/Private/Structures.ixx`.
Tweaks: "Game/Light"; "Sleeping field alpha" in "Game/Structures"; the stores and draws in "Game/Economy".

**See also:** [Economy.md](Economy.md) (what uses light, buffers), [Transport.md](Transport.md) (the cable flow that runs with "Beams"
off), [Structures.md](Structures.md) (store priority), [CoopLight.md](CoopLight.md) (the light rules of the night, the beacon).

## The rule: derived links, no cables

**With "Game/Light" "Beams" (the default) NOTHING rides the cable transport while the carriers are on too**: `transportInject` skips
the energy slots as well, and the power cable is off the hotbar. Light moves along DERIVED links (`Light.cpp`). No link is authored,
saved or sent: every instance derives them from its roster.

| Link | Rule |
|---|---|
| Hubs | The Crystal stores (Battery), the Beacon (Base) and the Lenses: the STORAGE role of the energy medium (`transportRoleOf`). |
| A producer's beam | A Mirror (Solar) links to the nearest hub within "Mirror beam range (m)" (60) that it has a clear line to; a Hearth (Generator) to the nearest within "Hub reach (m)". It empties its buffer into the hub at "Beam rate" (20/s). |
| A hub's feed | Every CONSUMER (fields, the turret, the medic station) links to the nearest hub within "Hub reach (m)" (30) with a clear line, and fills from it at "Feed rate" (10/s). **The barracks and the turret keep their METERED intake** (their store is the build / reload bar). The Beacon keeps a quarter of its store for its own field. |
| Hub to hub | The hub networks, below. |

### Which hub

**The nearest USEFUL hub in range with a clear line, else the nearest one** (`rebuildLightLinks`). Useful: for a consumer a hub with
light to give (over the Beacon's reserve), for a producer a hub with room. So a turret or a barracks next to a full Crystal store does
not stay dark because an empty hub is nearer (the Beacon at its reserve, a lens with nothing behind it), and a mirror does not beam
into a full store. The links are derived again about once a second, so a link follows the light.

### A clear line, and a beam's ends

* `lightLineClear`: one physics ray between the two beam points against the Terrain and Vegetation layers. Buildings and units do not
  block.
* `beamPointOf`: the CENTRE OF THE BUILDING'S CRYSTAL (`beamHeightOf` in Light.cpp, per type; keep it in step with the `Crystal`
  child of the .pre files); a building with no crystal: 1 m over its top.

### When

`rebuildLightLinks` runs about once a second, and at once when the roster size changes (`tickLight` on the authority, `tickMirror` on
a client: the beams and the badges). `tickLight` (authority, after the carriers) moves the light.

## The light balance

Defaults; the default sun cycle gives a Mirror ~780 s of full daylight and keeps a field awake ~640 s a night; all with enough storage
between. A change of the sun cycle's speed or latitude moves all of these.

* An Emitter draws 0.75 light/s awake (480 a night), a Bastion 2 (1280 a night).
* **2 Mirrors carry 1 Emitter through the night, 5 a Bastion** ("Solar energy/s" 0.33: 2 x 0.33 x 780 = 515).
* **1 Hearth, burning day and night, carries 3 Emitters or 1 Bastion** ("Gen energy/s" 1: 1 x 1440 = 1440).
* **ONE full Crystal store ("Battery capacity" 1500) runs TWO Emitters through one night** (960, plus room for the pressure draw).

## The hub networks

`rebuildLightLinks`: a SPANNING FOREST (Kruskal) over every hub pair of one team in reach - "Hub link range (m)" (60), a pair with a
Lens end "Lens range (m)" (32) - shortest first; a pair joins two networks not yet joined if its line is clear (a ray only for such a
pair).

* So every hub that reaches another by a chain of links is in ONE network, with one link less than it has hubs (the beams). Each
  network is a tree in breadth-first order from its root (the Beacon when it is in it): `m_lightNet`, and each hub's `lightId` is its
  parent. (Nearest-hub links made islands: two pairs of stores close together each linked inside the pair, and their light never met.)
* **A network levels as ONE POOL** (`levelLightNet`, every tick): the network's light is shared out by the **store PRIORITY** (Balance
  / Fill / Drain, see Store priority in [Structures.md](Structures.md)) - the Fill hubs to one fill fraction first, then the Balance
  hubs, then the Drain hubs; the Beacon's reserve (a quarter) is locked out of the pool.
* Every hub moves toward its share at "Share rate" (10/s; a Lens at "Lens rate", 60/s), the takers' and the givers' totals scaled to
  the same amount (no light made or lost).
* A beam's flow is what the child's whole subtree took or gave (`m_lightPoolMoved`), so the beams show where the light really goes.

### The Lens

A RELAY (`lens.pre`, 1×1, a 3 m post; the Resource page): a hub with a small store ("Lens buffer" 40). Nothing is aimed: it is a hub
of the networks above, and a pair with a lens end is in reach within "Lens range (m)" (32).

* **A line of lenses 32 m apart, or less, is a chain** that joins its two ends into one network. A link with a lens at an end is never
  longer than the lens range, whatever the other end's own range (a store's 60 m link range, a mirror's beam range).
* A lens moves toward its share at "Lens rate (light/s)" (60; not the share rate), so light goes both ways: from a far mirror field to
  the base, or from the base to a far outpost. As a hub, a lens also takes the mirrors' and hearths' light and feeds the consumers in
  its reach.
* **That rate is their total:** the lens's store is all its own producers fill and all its own consumers take, and the pool refills or
  empties it at most at "Lens rate" - so a lens at the end of a chain feeds its towers at most 60 light/s together, however many
  crystals stand behind it. Light that only passes through a lens is not capped by it (a beam carries the whole subtree's move).
* The ghost shows the lens range. Like a Crystal store, a lens never shows the light badges: the end of a chain has no link of its own
  (the others link to it).

## Drawn: the beams' look

`drawLightLinks`, called from `tickAuthority` / `tickMirror` (**never from `drawDebug`: that runs before the begin-frame job, which
resets the frame's light records**).

* **A link shows only while it MOVES light** - `Ref::lightFlow` above 0.02 light/s, the link's MEASURED flow, smoothed over ~1/3 s in
  `tickLight` (a store that is topped up every tick never looks busy, so the stores cannot say it); on a mirror it is an estimate from
  what the building makes or draws.
* It draws as a `BeamLight` between the two crystals ("Beam glow", "Beam radius (m)", "Beam glow range (m)"; **the glow is × flow /
  "Beam full flow (light/s)" (20, the "Beam rate"), and the radius goes from half to full with it**, so a beam shows how much light it
  carries): the Beacon's beam in small.
* No line is drawn. Tried debug lines, dropped because a 1 px line has no glow.

**A MIRROR's beam is LIGHT GLITTER, not a beam column** (within 400 m of the camera): golden sparks that fly from the mirror to its
hub's crystal - `Effects/light_glitter.pfx` through `ParticleSystem::emitStream` ("Streams" in
[Particle's CONTEXT](../Particle/CONTEXT.md)), "Mirror glitter (sparks/s)" (14) x the mirror's share of its full output. A field of
mirrors is dozens of small beams; a stream moves a few emitter slots from beam to beam, and it is no light.

**Every other moving link's glow is a BEAM CARD** (`Renderer::addBeamCard`, BeamCardPipeline in RendererVK's
[Lighting.md](../RendererVK/Lighting.md)): the fog apply's column glow on a quad around the beam, so it costs the pixels it covers,
not the whole screen - up to 256 a frame, the best first. The cards draw with the fog off too. Tried particle streams for the links
past the column count, dropped because they looked too unlike the beams.

**The light on surfaces is only for the "Lit beams" (0: off by default) best** (`addLightInfo(beam, false)`: no air column): the score
is (0.25 + the flow share) x (1 + length / 20 m) / the distance from the camera to the beam's nearest point (at least 5 m), x 1.3 for a
link that is lit now (no flicker at the edge of the list). Each link fades its light in and out over 0.5 s (`Ref::beamLit`); the glow in
the air never changes, so the switch does not show.

## Badges, ghosts and range rings

* **Badges:** "No light store in reach" / "Light blocked" (a hub is in range, no clear line) on a building that makes or uses light and
  has no link. A Crystal store and the Beacon never show them.
* **Ghost:** a Crystal store's ghost shows its hub reach, a Mirror's its beam range.
* **Shown while building:** with a type that uses light on the ghost, `drawDebug` (its `armed` input) rings each built hub in gold at
  the distance that type links over: the same range choice as `rebuildLightLinks`, a Lens end never longer than "Lens range".

## Fields sleep by day (the sandbox world)

`GameStructureSettings::fieldNight` (runtime, `stampLightRules` on every instance: 1 - the daylight; 1 in the other modes) scales a
field's STANDING draw, and "Sleeping field alpha" (0.15) its shell alpha (which scales the shell's glow and its bubble light too, see
`ForceEmitter::setShellAlpha` in the [Force CONTEXT](../Force/CONTEXT.md)): by day a field draws no light and is faint, but its output
and its area stay.

* **A demon on it wakes it at once** (`engaged`: pressure, or the units' drain), with the full draw and the full shell.
* The mirror wakes on its own emitter's pressure.
* The Beacon's field follows the same alpha (its draw is free anyway).

## Not built

The design in `Docs/GDD-Economy.md`: a player-aimed beam (every link is the nearest hub), the Collector tower, loss in fog, demons that
block a beam, a volumetric draw of the beams.
