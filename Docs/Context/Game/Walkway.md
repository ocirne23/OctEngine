# Walkway, Bridge and Gate

The pieces that players, guards and carriers walk on or through: the Bridge and the Gate on water (river, lake, sea), and the Walkway - a
raised deck behind a wall with stairs, how its deck tilts over uneven ground, its legs and its colliders.

**Code:** `Code/Game/Private/StructuresNetwork.cpp` (`solveWalkwayDecks`, `updateWalkway`, `updateArms`), `Code/Game/Private/StructuresPlacement.cpp`
(`groundFit`), `Code/Game/Private/StructureTypes.ixx` (`standsOnWater`), `Code/Game/Private/MatchInput.cpp` (`roadPieceAt`). Prefabs `bridge.pre`, `gate.pre`, `walkway.pre`,
`walkwayDeck.pre` (`2`, `3`: the tiers), `walkwayStairs.pre`, `walkwayLegs.pre` (`2`, `3`), `walkwayLadder.pre`; `Models/walkway.obj`. The ladder
lift: `Code/Game/Private/Match.cpp` (`tickLadderLift`).

**See also:** [Construction.md](Construction.md) (the placement tests), [Transport.md](Transport.md) (the Bridge and the Walkway are cable
pieces: networks, cells), [Carriers.md](Carriers.md) (what is road), [Armory.md](Armory.md) (guards on a deck), [Wards.md](Wards.md) (a
ward's top joins the decks).

## On water (`standsOnWater`: the Bridge, the Gate, the Walkway)

Where the water surface (at the footprint's centre) is above the lowest sample, **the SURFACE is the ground**: `outY`, the step test (the
bed does not count) and the tree / rock box all start there. So the structure's origin is `water + spawnHeightOf`, whatever the depth - a
river, a lake or the sea. Each prefab carries what is under the surface, since `Scale` is uniform and a piece cannot stretch to the bed.

Water deeper than the pier / the foot leaves a gap under it. The aim ray hits the BED (the terrain collider), so over deep water the ghost
is a little past the cursor.

### The Bridge

`bridge.pre`, 1×1; no slot: the Road's stroke places it over water. **A ROAD SEGMENT ON A DECK** - `isCableType`, the conveyor medium
(`cableMediumOf` 2).

* So it is in the road's runs (`rebuildNetworks`), the carriers walk it (`roadAt`), a building next to it is "on the road", and everything a
  cable piece is holds for it: painted by a stroke, walk-through for Nav / `actorInFootprint`, cable health, no label, outside GSt.
* **The Road's stroke places it by itself**: `GameMatch::roadPieceAt` turns a road cell whose ground test says `Water` into a Bridge (the
  ghost and `placeCableLine` / `finishCableStroke`), so a road painted across a river bridges it.
* **What differs from a road:** its collider is REAL (no `Layer Cable`: players and units stand on the deck), it has no arm pieces, and its
  origin is 0.25 over the WATER. The deck (`CubeQuarter`, 0.5 m) is moved down 0.35 in the prefab: its top is 0.15 m over the water, a step
  a capsule walks up. A render-only pier of three stacked pieces reaches 11 m under the deck.
* The carriers walk the path between the cells' entity heights, so they go up and down smoothly between road and deck.
* **A bank more than a step above the water has no ramp**: the road ends on the bank, the deck is at the water.

### The Gate

`gate.pre`, 1×1, a drag line; the Structure page: a wall segment whose top is a wall's height (3 m) over the surface, with a foot of two
pieces down to 12 m under it; the collider covers all of it.

* `Layer Gate`, `CollidesWith Default Projectile`: **the PLAYERS (layer Player) walk through it, every unit does not** (the layers cannot
  tell teams: own units are stopped too, and an enemy PLAYER passes).
* Nav takes it as a wall (`isBreachable`).

## The Walkway

`walkway.pre`, 1×1; the Structure page: **A ROAD SEGMENT ON A SCAFFOLD**, to stand behind a wall and see over it. Like the Bridge it is
`isCableType` of the conveyor medium: in the road's runs, walked by the carriers, painted by a stroke, cable health, no label, outside GSt.

* Its deck top is `StructureSystem::WalkwayDeckHeight` (2 m) over the ground; the origin is 0.1 over the deck (`spawnHeightOf` = deck + 0.1).
* **It stands on WATER too** (`standsOnWater`, like the Bridge and the Gate: `groundFit` takes the water surface as its ground, so the deck
  is 2 m over the water), on a pier of three render-only pieces down to 11 m under the sills (in the ground on land).
* The model is `Models/walkway.obj` (hand-written boxes: `WalkwayFoot`, `WalkwayDeck`, `WalkwayLeg`, `WalkwayStairs`).

### Not walk-through: Nav and unit spawns

`isWalkThrough` leaves it out: nothing fits under the deck, so it is a Nav obstacle - a BREACHABLE one (`isBreachable`) for the enemy, so a
line of it does not close a base off - and a body in the cell refuses the placement.

* **For its OWN team it is a wall** (Nav `wallFor`, `submitNavFeed`): Nav is flat and has no way up the stairs, so the own army paths around
  it (it also is Blocked in the raster: steering and lanes go around).
* A barracks unit's spawn point (`freeSpawnPointAround`) tries 4 rings out, 2 m apart, and only then a walkway DECK cell next to the
  barracks, where it spawns on top.

### Two entities, deck or stairs

* **Two entities.** The structure (`walkway.pre`) is the sills on the ground plus a projectile-only collider (`Layer Cable`) from the ground
  to the deck. What a body stands on is `Ref::walkPiece`, a root entity of its own that `updateWalkway` (from `updateArms`, so on every
  `rebuildNetworks`, on every instance) spawns for a BUILT piece: a blueprint has none.
* **The LEVEL** (`walkLevelAt`): a road piece on the ground is level 0, a walkway is its tier + 1 (its deck `TierStep`, 2 m, higher per tier:
  2 / 4 / 6 m; [Tiers.md](Tiers.md)).
* **Deck or stairs** (`Ref::walkDir`, `walkwayModeOf`): the deck by default. STAIRS toward a neighbour road piece ONE level lower (a Road or a
  Bridge for a tier 1 walkway, a walkway of the tier below; blueprints included) when the stairs continue the walkway's line (a walkway of
  its own level on the opposite side) or it has no neighbour of its own level. So a walkway's END at a road goes down to the ground, a
  walkway that runs ALONG a road keeps its deck, and a tier 2 run steps down onto a tier 1 run.
* **The stairs** are one box from the deck's height at the far cell edge to one level lower at the neighbour's edge (45°), spawned at the
  middle of the slope (one level under the tier's deck) with a yaw toward the lower side and a pitch - a structure's own collider cannot be
  pitched, which is why the piece is a second entity. **High stairs (tier 2 and 3) stand on a deck of the level below**
  (`Ref::walkSupport` / `walkSupportLegs`: that tier's deck and legs prefabs, flat), so nothing gets under them.
* **LADDERS** (`walkwayLaddersOf`, `Ref::walkLadders`): a DECK gets a ladder on every side whose road piece is TWO or more levels lower (a
  tier 2 deck next to a road, a tier 3 deck next to a tier 1 one): `walkwayLadder.pre` 2 m segments against the deck's side
  (`Ref::ladderPieces`), from the lower cell's walk height up to the deck's edge (`ladderEnds`). They stack DOWN from the edge,
  so the top segment ends at the deck; on a slope (no whole number of segments) the lowest stands on the foot and overlaps the
  one above it, and a single segment hangs from the edge. `rebuildNetworks` lists them
  (`m_ladders`, `m_ladderEdges`) for the road graph (a ladder JOINS two cells: `roadStepOpen`, [Carriers.md](Carriers.md)) and for the player.
* **THE PLAYER on a ladder** (`GameMatch::tickLadderLift`): within 0.9 m of a ladder at its foot, WALKING toward the deck (the keys' wish,
  `GamePlayer::moveWish`: a body against the side does not move), or on the deck at its top walking toward the edge, the player is carried to
  the other end and 0.7 m on (seated, the keys off): up or down first, then across, at 3 m/s; 0.6 s before the next one.
* **The tier's pieces** (`updateWalkway`): the deck `walkwayDeck.pre` / `walkwayDeck2.pre` / `walkwayDeck3.pre` (the box down to 0.5 m under
  the ground from 2 / 4 / 6 m), the legs `walkwayLegs.pre` / `walkwayLegs2.pre` / `walkwayLegs3.pre` (one, two or three legs stacked per
  corner). The pieces are spawned again when the mode, the tilt, the tier (`walkTierShown`) or the ladders change.
* **Carriers:** `roadAt` gives a stairs cell the height of the middle of the slope, so a walker goes up between the road cell and the deck
  cell (its straight path is up to 0.5 m off the board at the two cell edges).

### The deck tilts to meet its neighbours (`solveWalkwayDecks`, then `updateWalkway`)

On uneven ground every walkway's deck is 2 m over its own cell's centre, so a run made steps a body caught on. Every deck is a PLANE (a
centre height and a slope along X and Z), solved for all decks at once by 8 Jacobi relaxation steps (the same result on every instance,
whatever the roster order).

* **The heights are the tier's:** a deck's plane starts at its origin + `tierLift`, and a neighbour of another level (more than 1.2 m away) is
  a step, not met: stairs or a ladder join them.
* **Each step's edge aims:** an edge shared with a neighbour DECK aims at the middle of the two planes' heights there, an edge at a neighbour
  STAIRS' top or a built WARD's top at that height (a HARD edge: they do not move; not the Watch post's - it is no road, so a deck keeps its
  own height next to it), every other edge at the deck's own height; a neighbour
  more than 1.2 m higher or lower is a real step and is not met.
* **Each deck then fits its plane:** the centre is the mean of its axes' middles (an axis with a hard edge weighs 4x, one with no neighbour
  nothing), and an axis' slope comes from its hard edge when it has one (that edge is then exact), else from its two edges.
* **The result:** straight runs and runs onto stairs are seamless; a corner or a T keeps a small step (a plane cannot meet four edges),
  shared between the decks.
* **The order:** `rebuildNetworks` picks every walkway's deck or stairs first (`walkwayModeOf` -> `Ref::walkWant`), solves, then poses the
  pieces; the tilt is `Ref::walkLift` (the centre over the walkway's origin) and `walkSlope` (rise per m), and a new tilt spawns the pieces
  again (a static body does not follow a moved entity) - only when a neighbour comes, goes or is built.
* **The readers take it:** `roadAt` (the carriers: the centre), `cannonStandY` (a cannon stands level on the centre), `walkwayDeckTop`
  (`walkwayDeckY`: the height at the point - the barracks' spawn on a deck).

### The legs and the colliders

* **Only the deck tilts, the LEGS stay upright:** `walkwayDeck.pre` is the planks, the ledgers and the rails (the rails are short bars
  between the legs, so they tilt with it); `walkwayLegs.pre` (`Ref::walkLegs`, a root entity of its own, untilted on the walkway's origin)
  holds four `WalkwayLeg`s (2.6 m long, the top at the entity's y), each moved up or down at spawn to the tilted ledger over it - the long
  foot goes into the ground.
* **Both colliders are SOLID down to the ground**, so no body gets under a walkway (one that walked into the scaffold got stuck there): the
  deck is ONE box from its top to 0.5 m under the ground (the 0.5 m covers a sloped cell), the stairs a board 1.4 m thick under the walk
  surface (at 45° that fills the ~2 m wedge under it; its ends go into the ground and into the deck's box).
