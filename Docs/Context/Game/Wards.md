# The wards: Resist, Absorb, Retaliate

The three ward towers that make the connected wall and gate segments stronger: which segments a ward covers, what it does to a hit, the
light it pays, the "Charging" latch, the panes and spikes on the walls, and the save.

**Code:** `Code/Game/Private/Wards.cpp` (`rebuildWardLinks`, `tickWards`, `updateWardLatches`, `updateWardLooks`),
`Code/Entity/Private/Components/Game/GameStructureComponent.cpp` (`damage`). Prefabs `wardResist.pre`, `wardAbsorb.pre`,
`wardRetaliate.pre`, `Models/wards.obj`. Tweaks: "Game/Ward"; the costs in "Game/Economy".

**See also:** [BeamLight.md](BeamLight.md) (how a ward gets its light), [Walkway.md](Walkway.md) (the walk over a ward's top),
[Armory.md](Armory.md) (guards on a ward's top).

## The ward tower

**Three ward types** (`EStructureType::WardResist` / `WardAbsorb` / `WardRetaliate`, `isWardType`, `wardKindOf` 0 / 1 / 2; the Structure
page): a 1x1 WARD TOWER - a full 2 x 2 x 2 m stone block, its flat top at a Walkway deck's height, with a light crystal floating over it
(one tower, three colours; the crystal at 2.65 m over the origin = `beamHeightOf`, its lowest point 3.95 m over the ground, so a player on
the top walks under it). 200 health.

* **A ward between walkways carries the walk on:** the deck solve takes a built ward's top as a hard edge (`solveWalkwayDecks`, see
  [Walkway.md](Walkway.md)), and the magic stays off the walk - a glowing band round the block under the decks' planks (5 mm proud of the
  faces), a glowing rune flush in the top (2.5 mm over it), the floating crystal. The collider is the block alone.
* **A built ward's top is ROAD, like a Walkway deck** (`roadAt`, at `wardTopY`: a deck origin's height): the carriers walk over it, a
  building next to it is on the road, and the guards and mages take a post on it (a high place: they shoot over the walls). It is not a
  cable: the road's runs do not pass it.
* Tried a 3.5 m pylon, dropped because between walkways it left a gap in the walk.

## The light store and the latch

Each ward holds a LIGHT STORE ("Light store", 200) that pays for its work. It takes light like any consumer (a hub link), at **"Refill
(light/s)" (2) at most** - in `tickLight` and, with the beams off, as the metered intake of its transport slot.

**The latch** (`updateWardLatches`, every instance, every tick, from the mirrored store on a client): a ward whose store drops under 1
light is EMPTY and switches off (`Ref::wardDrained`: no shares, no regrowth, no pieces, the "Charging" badge) until its store is back at
**"Restart at (share of store)" (0.25)** of its capacity. So a ward that is drained faster than it refills does not flicker at the refill
limit, and a new ward charges up first. `wardActive` = built, not latched, store over 0.01 (the store that a payment emptied this tick
protects no more).

## The links: which walls a ward covers

`rebuildWardLinks` (every instance, every 0.5 s and at once when the roster size changes): each BUILT ward, in roster order, runs ONE
breadth-first search from the built wall and gate segments (`isLineType`, its team) on the 4 sides of its cell, through the 8 cells around
each segment (a line dragged at a slant joins at the corners).

* It visits **"Walls per ward" (16) segments** at most and walks through the segments another ward covers too, so a ward behind another one
  reaches the walls past it.
* **Each segment goes to the NEAREST ward of each kind** whose search reaches it (fewest steps; a tie to the older ward, roster order:
  `Ref::wardOf[kind]`), so two wards of a kind on one wall line share it.
* **Badges:** `Ref::wardWalls` counts what it covers, `Ref::wardReach` what its search visits: no wall reached = the "No wall" badge; walls
  reached but none covered (a ward of its kind is nearer to each, e.g. two on the same segment) = "Wall has ward".
* Rubble is a blueprint, so it breaks a line.
* **The flag:** a covered segment gets `GameStructureComponent::warded`, and `damage()` reads the union's `wall` variant (`WallData`). A
  segment that comes under a ward or leaves it starts clean (no shield, nothing owed).

## What a ward does to a hit

`damage()` (atomic, from the workers). Every damage path goes through it (bites, shells, a field's drain, the blast); only a bite has a
biter to send damage back to.

* **Retaliate** - its share ("Retaliate share" 0.5) of the WHOLE hit goes back (the return value; the unit's bite banks it on the biter
  through its shadow too: `GameUnitComponent`'s bite).
* **Resist** - its share ("Resist share" 0.4) is taken off.
* **Absorb** - the segment's shield takes what is left first; the rest reaches health.

### The pay (`tickWards`, authority, every tick, after `tickLight`)

* Each covered segment hands over what it resisted and sent back since the last tick (atomic `resisted` / `retaliated`), and the ward pays
  "Resist light per damage" (0.2) / "Retaliate light per damage" (0.15) - an overdraft of one tick stops at an empty store.
* The Absorb shield grows back at "Absorb regen (health/s)" (3) per segment up to "Absorb shield (health)" (200), "Absorb light per health"
  (0.1), as far as the store pays - but only **"Absorb regen delay (s)" (4) after the segment's last hit** (`damage()` sets
  `WallData::struck`; `tickWards` takes it and restarts `regenWait`), so a shield under attack does not grow back.
* Then the shares for the next hits: 0 for a kind whose ward is missing, empty or latched off.

## The look: panes and spikes on the walls

`updateWardLooks` (every instance, every 0.25 s; `Models/wards.obj` through `wards.oc`: LIT, like the Walkway's pieces - each piece prefab's
`Color` is its tint, and the sun, the lights and the shadows fall on it): on each OPEN side of a covered segment (a cell with nothing, or
only a flat road or cable piece):

* **Resist**: a full-size pane (`wardResistPane.pre`), plus a post at each outer corner where two panes meet (`wardResistCorner.pre`), so a
  wall line and its corners have one barrier with no seams.
* **Absorb**: a smaller pane in front of it (`wardAbsorbPane.pre`), on the authority only while the segment's shield holds 1 or more (a
  client does not know the shield: it shows it while the ward has light).
* **Retaliate**: five cones out of the wall (`wardSpikes.pre`).

Each piece is modelled for the +X side and turned to its side. The pieces are root entities owned by the segment's roster entry
(`Ref::wardPieces`), spawned again only when what they show changes (`Ref::wardLook`). The renderer has no see-through meshes, so the panes
are solid.

## The save

**Saved:** the ward's store (`Charge`, like any store), its latch (`Drained`), and each covered segment's Absorb shield (`Shield`: its ward
paid for it, so a load that started it empty made the ward pay for all of it again - 16 segments regrowing at once take 4.8 light/s, more
than the "Refill (light/s)" 2, and emptied the ward).

The load marks such a segment `warded` and makes the links again on the next tick (`m_wardLinkTimer` 0), before `tickWards`, so the first
link derivation does not start it clean.

**Not saved:** the links (derived), what a segment owes (paid every tick) and `regenWait`.
