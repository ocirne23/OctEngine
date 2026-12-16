# Game modes: overview and the co-op sandbox world

The co-op mode (`--coop`): its world and start, the third-person player, crosshair aim, the staff beam, teams, the enemy AI's
targeting range gates, and the known gaps. Read [CONTEXT.md](CONTEXT.md) first.

**Code:** `Code/Game/Private/Match.cpp`, `Code/Game/Private/MatchCoop.cpp`, `Code/Game/Private/MatchInput.cpp`, `Code/Game/Private/Player.cpp`, `Code/Game/Private/GameCamera.ixx`, `Code/Game/Private/PlayerLocomotion.ixx`;
tweaks "Game/Coop", "Game/Camera", "Game/Player", "Network/Player".

**See also:**

| File | Covers |
|---|---|
| [CoopLight.md](CoopLight.md) | The light rules: day and night, daylight burn, fields, shadow form, demon bubbles, shield-less bodies; the beacon (beam + cloud hole) |
| [CoopEvents.md](CoopEvents.md) | The faction layer, the enemy outposts, lightning, the fog effects |
| [CoopWaves.md](CoopWaves.md) | Night waves, wave size, the spawn blob, unit types and costs, archetypes, the raiders, the weather |
| [Pvp.md](Pvp.md) | PvP: the arenas and their terrain grid, teams, structure damage |
| [Economy.md](Economy.md) | The Base's land |
| [Ship.md](Ship.md) | The ship the game starts on |

## Co-op PvE (`--coop`)

**Co-op is the SANDBOX WORLD** (`GameMatch::m_sandboxWorld` = `m_coop`; `sandboxWorld()`): the flat maps and the
rock grid are PvP's. "Game/Coop" "Spawn enemies" (on) gates the waves (the wave HUD counters go with them); off = a
peaceful building game.

**The setting is [`Docs/GDD.md`](../../GDD.md)**: light is safety, demons come at night - see The light rules in
[CoopLight.md](CoopLight.md).

## The sandbox world

The procedural terrain, trees, rocks and ocean of the sandbox, with the third-person player. `Session::startWorldAndGame`
switches `Terrain/Enabled` and `Ocean/Enabled` on through overrides (exit-to-menu's `unseedWorld` switches them off) and
hands the match its **anchor** (`setWorldAnchor(pos, dir)`):

* by default the sandbox camera's start and direction (`--camera` / `Session::COOP_START_POS` / `COOP_START_DIR`: the co-op
  game's own start, apart from the sandbox camera's) on the sandbox's own seed ("Terrain/Seed", which the lobby's seed
  field shows until a preview runs) — the same world and spot as the sandbox;
* or (0, 0) for a world the local lobby seeded (its pick IS the origin).

**The whole world streams**: the sandbox's "Terrain/Range (chunks)" ring, and a
lobby-seeded co-op start gives the ring back its size, lifts the generated bounds and keeps the terrain models
loaded (`Session::serviceLobby`), so chunks past the seeded area generate live. No ground box, no rock grid, no
barrier, no placement bounds; the shadow preset and the cloud suppression of the top-down camera are NOT applied.

### The start: the Base site (`tickBaseSite`)

Authority only. The camera waits at the anchor while the terrain streams in (the
collider ring follows the camera). Once the terrain collider answers under the anchor, it waits 2 s more (the tree and
rock world colliders follow the terrain). The local player spawns ON the anchor (the ground under it + 1.5 m), the
camera looking along the anchor direction.

**THE GAME STARTS ON THE SHIP**: it starts FLYING 50 m over the anchor with
the player at its helm - the start and the landing rules are in [Ship.md](Ship.md) (The start, Landing). With "Game/Ship"
"Enabled" off the player starts on foot at the anchor. No ground at all after 60 s → the anchor's own height.

### The players place the Base

**THE PLAYERS PLACE THE BASE** (the Beacon), from the ship or on foot: free and built at once, one per team, on the
land (never on the ship's deck). From then on the team builds, and paints areas, only inside the Base's circle; no wave comes before it stands; and the beacon, the
faction layer and the enemy outposts all start from the Base's place. See The Base's land in
[Economy.md](Economy.md). Until a Base is placed the HUD counter "Beacon" says so.

**No resource nodes:** wood, stone and food come from the world itself, through painted AREAS: the Lumberyard's
workers go to Timber tiles (next to trees), the Quarry's to Mine tiles (next to rocks), the Farm's to Field tiles (open
ground) - The areas and the harvest in [Areas.md](Areas.md).

### Unit heights and the far ground

**The unit height rules** assume the y = 0 plane: `GameUnitParams::flatGround` (runtime, stamped by the match) is
false here, which drops the height ceiling, the void floor and the bite height window. Barracks units spawn 1 m over
the terrain under their spawn point.

**THE GROUND FAR FROM THE PLAYERS** has three parts:

* `groundY` takes the collider's exact height where a ray hits, else the COARSE
  GROUND (`GameMatch::setGroundSource`: the App's terrain height from the terrain-data bake, 4 m texels, kilometres
  around the camera), else the Base's height;
* the far tick keeps a far unit `farLift` over that coarse ground ([Units.md](Units.md));
* the terrain collider reaches as far from each physics focus as the SIM LOD keeps a body live (the App passes its
  outer radius + the query margin to `TerrainCollider::update`), so a unit that goes live always has a tile under it.

## The co-op player (third person)

`GamePlayer::setDirectControl`: `playerCoop.pre` — `player.pre` with `ThirdPersonAnimator` and no
script — driven by camera-relative WASD at the "Network/Player" speeds, Space jumps, LShift sprints (the shield battery
rule stays), and `Game:PlayerLocomotion` (the testbed key C capsule's camera-locked strafe, shared with App) turns the
body. Kill floor 1000 m down instead of y −20.

**Building has its own state, the BUILD UI: the cursor is free and is the aim, and the middle button turns the camera** - see
The sandbox world: PLAY and the BUILD UI in [Hotbar.md](Hotbar.md).

### The camera

`GameCamera::applyThirdPerson`: mouse look in RELATIVE
mouse mode (the App holds it while `wantsMouseCapture()`, the viewport is focused and no menu is open), the wheel
zooms ("Game/Camera" "Third person ..."), a ray pulls the eye in front of the TERRAIN only (a building, a tree, a
rock or a unit between the two does not move the camera: the player may be hidden), a ray down keeps it
"Third person min height" over the terrain under it (0 = off), and the clip planes are the fly
camera's ("Editor/Camera Near / Far") so the view reaches the horizon.

### The aim is the crosshair

GameHud `setCrosshair`: `m_mousePos` is the viewport center, so placement, hover and picking all ray through it, and the aim
ray hits the TERRAIN layer only. RMB orders only the selected units (the player walks with WASD).

### The staff beam: hold LMB

PLAY: the build UI closed, Select mode; `m_beamHeld` from `updateGameInput`,
`GameMatch::tickStaffBeam` on the authority after the structures' tick.

* It is a 3D LIGHT CONE along the camera's
  forward (its pitch included), from the staff (1.2 m over the player, + 0.6 m along the aim): one entry of kind 1 (3D)
  in `GameUnitParams::lightCones`, "Staff beam range (m)" (22), "Staff beam half angle (deg)" (4), "Staff beam damage/s"
  (30) - each demon in it, or with its body on the axis (perpendicular distance under 2 body radii), is solid and burns.
* It costs "Staff beam light/s" (6) of the player's STAFF LIGHT (`GamePlayer::drain`, the shield battery) and stops at
  none.
* **The look is the same cone**: a `SpotLight` with its apex, axis, half angle and range, plus a thin `BeamLight`
  core on the axis - that one is given the axis turned 180 degrees about its middle (with the plain axis its tip fade
  read as a beam coming toward the camera).
* The press still selects what is under the crosshair.
* **The authority's own player only**: a client's LMB does not reach the server (no intent).

### The staff light comes back from light

`GameMatch::updatePlayer` → `GamePlayer::setRegenScale`, x "Energy regen":
by day as the daylight (`daylight()`), and near a light store - a built own Crystal store or the Beacon within "Hub
reach (m)" (30) that holds light - for the rest, as a building takes light: the authority pays that share from the
store (`store[0]`; a client's own capsule regens there but its server store does not pay). At night away from the
stores it does not come back. The other modes keep the plain regen.

## Teams (co-op)

Every player is on **team 0** around ONE central Base (`allocateClientTeam` returns 0, and
`teamStartPos` is the shared start). The AI team is `GameMatch::CoopAiTeam` = **1, NOT a high slot**,
and fields UNITS ONLY.

> Co-op runs the Force system at **TWO LIVE TEAMS** (`ForceSystem::setNumTeams(2)` in the ctor; PvP
> sets 8 explicitly, since exit-to-menu can chain a co-op session into a PvP one), so every force
> shader recompiles with `NUM_FORCE_TEAMS=2` and the bake volume and buffers shrink to fit. **Every
> co-op team index must stay < 2.**

## Targeting range gates

EVERY unit's Nav team-field targeting is RANGE-GATED by "Target search radius" (15 m, geodesic). The
field rebuilds every Nav "Rebuild interval" with LIVE source positions, **so in-range units track a
moving player tightly while out-of-range units hold their patch instead of marching across the map.**

Out of range, `hasTarget` from an earlier tick is **DROPPED at once** — kept, the unit would march to
the last known spot for up to a whole retarget interval. Inside the "Nav follow radius" (40 m) band
the unit may still walk an existing crowd lane.

Wave units stay order-driven until arrival or the first enemy structure inside "Order break radius",
then the same gated AI takes over - and with no building in its range, a new order (THE RAIDERS, in
[CoopWaves.md](CoopWaves.md)).

**That standing order is therefore the ONLY thing that marks a wave unit**, so the F9 save carries it
per unit (`Order`, see [SaveLoad.md](SaveLoad.md)): without it a loaded wave stops where it
stands and holds its patch.

## Not built yet (GDD)

A cloud hole RADIUS that follows the beacon's power (the eye radius is a baked value). The time of day is not synced to
clients.

## Known gaps

* The scene focus, the colliders and the Base site all follow THIS instance's camera, so in multiplayer a
  client building far from the server's player has its height trusted (`placeStructure`'s fallback), and the server's
  units near a far client have no terrain under them. Client twins joined before the site exists spawn at the anchor.
* WHICH tiles of an area box fit their kind is the painter's survey (the tree records exist only around each instance's own
  camera).
* Remote players do not run the strafe animation.
* **The Base takes damage but the death sweep never destroys it — no lose condition yet.**
* Thousands of dynamic bodies is the AIM, not yet a measured budget. Knobs: Max enemy units, Spawns
  per frame, `Physics/World/Worker count`.
