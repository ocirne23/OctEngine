# World labels, problem badges and the HUD

What the game draws over the world and on the screen edge: health and store bars over structures and units, the rule for which unit
gets a bar, the selected cable's readout, the problem badges ("No road", "No food", ...), the label job, and the HUD bars and counters.
Read [CONTEXT.md](CONTEXT.md) first.

**Code:** `Code/Game/Private/MatchLabels.cpp` (`buildWorldLabels`, `structureWarning`), `Code/Game/Private/Match.cpp` (the HUD),
`Code/Core/Public/GameHud.ixx`, `Code/UI/Private/GameHud/GameHudOverlay.ixx`; tweaks "HUD" (`Code/Settings/Public/Hud.ixx`).

**See also:** [Hotbar.md](Hotbar.md) (the hotbar, the hover cards, the shorthand tags), [Structures.md](Structures.md) (the barracks and
store popups), [Carriers.md](Carriers.md) / [Munitions.md](Munitions.md) (the states behind the road and gun badges).

## World labels

**A health bar over every damageable structure, plus a second bar for storage (energy
yellow, fuel orange) and a third on the Base. FULL health and shield bars stay hidden** — only
damage, blueprint progress, selection, or a prefab's `AlwaysDisplayHealth true` shows one. Undamaged
non-player units skip their label entirely; `player.pre` opts in so player tags persist.

**The STORE bars are opt-in.** A structure's energy/fuel/mineral bars show unselected only when its
prefab authors **`AlwaysShowResources true`** — the Base, Battery, Fuel tank, Mineral silo, Emitter,
Bastion, Barracks and Turret, the stores a player watches at a glance. Every other structure
shows them while SELECTED. The HEALTH bar is separate: damage (or blueprint progress, or selection, or
`AlwaysDisplayHealth`) always draws one.

### Culling

**World labels are CULLED before they are built** ("HUD/Label max distance", 120 m, not Synced,
**measured from the PLAYER entity** — the camera only when there is none): units come from a frustum
query bounded by that distance plus the camera-to-player distance and then test the exact player
distance, structures test it against the anchor (the selected one is exempt), and both drop anything
`worldToScreen` puts outside the viewport plus the overlay's 100 px margin — `worldToScreen` itself
only rejects what is BEHIND the camera.

### Only the strong units carry a bar

A unit's toughness (`healthMax + energyMax`) is compared with the COMMON
ENEMY's: the mean toughness of the enemy units in view (`m_labelCommonToughness`, smoothed over ~20 s, kept while no
enemy is in view). A damaged unit shows its bar only at "HUD/Unit bar strength (x common enemy)" (1.5) times that or
more, so the scale follows the spawns: a Brute among grunts and swarm has a bar, a Brute in a horde of Brutes has
none. The rule holds for both teams; players and `AlwaysDisplayHealth` prefabs are exempt; before the first enemy
is seen, each damaged unit passes. The value is local to each process (not synced, tweak not Synced).

### The selected cable's readout

A SELECTED cable segment or crossing adds its transport readout — "Energy 3 / 4 cells, 8.0 / 10.0 per s" plus
"Run 41 / 96 cells over 24 segments" (`StructureSystem::cableInfo`: the segment's fill, the cells
leaving it as a ~2 s average against its out-rate — also its second bar, hued by medium — and its
run's total; clients read both from the mirror). A segment at or above 90 % of its rate draws a
pulsing RED ring: the bottleneck marker, and the only cable ring.

### The label job

`buildWorldLabels` (health/store bars over structures and units, the selected
info block, the barracks popup) is a JOB: `updateWindowed` captures this frame's final camera +
viewport, `update` submits the job at ITS END (structures settled; only the entity pass overlaps
it, which changes field values, never rosters or the structure list), and main joins it right
before `ui.update` queues the widget pass that paints them (`joinWorldLabels`). GameHud writes are
mutexed; `~GameMatch` joins it too. The label list and the popup are the job's KEPT scratch
(`m_labelsScratch`, `m_labelsPopup`), swapped into GameHud at the end so last frame's list comes
back with its capacity — no per-frame list allocation, only the selected info string outgrows SSO.

## Problem bubbles (the warning badges)

Every own-team BUILT structure's label can carry a `warning` badge — a bordered
box above its title, in the problem's colour — from `structureWarning`, the most pressing state the
bars do not explain. One badge, first hit wins:

| Badge | When | Colour |
|---|---|---|
| **No power cable / No pipeline / No conveyor** | a medium the structure MOVES has no link of that medium — an input that can never arrive, an output nothing takes, or a store nothing reaches | red / orange / amber |
| **No road** | with carriers on: a building that moves wood or stone touches no built road piece (`structureOnRoad`, the carriers' own test - not the conveyor attach bit, which only a building that holds minerals gets; it replaces the pipeline and conveyor badges), or a House touches none (its workers cannot go out to carry) | amber |
| **Short of workers** | a production building while its team has more jobs than workers (build houses) | amber |
| **No food** | a House with no food: it gives one worker only | amber |
| **No munitions in reach** | a gun under alarm with no crew, and no munition in it, on its way or in a store on its road (`Ref::ammoReachable`): no crew comes. The authority's state: not shown on a client | red |
| **No crew in flight** | a gun on the ship while the ship is not landed: the deck is no road there and the workers live on the land, so it gets no crew at all | amber |
| **No road to the workers** | a gun under alarm with no crew, and no House or Beacon of its team on its road (`Ref::homeReachable`, the readiness slice) - on a landed ship: no road from the land to an entrance in its rail. Not shown on a client | amber |
| **No free worker** | a gun under alarm with no crew that can get munitions, while its team has no free worker (workers - jobs - walkers on the road <= 0; the urgent needs come before a gun). Not shown on a client | amber |
| **Pop full** | a barracks whose next unit would exceed its population cap (build houses) | amber |

The media a structure moves: **energy** for everything that burns, banks or makes it (emitters,
medic, turret, generator, solar, battery), **fuel** for
generators, fabricators, tanks, the Lumberyard and the Farm (its food goes by road like wood), **minerals** for
constructors, silos, fabricators and the Quarry. **The Base is exempt** from the cable badges: it is the hub.
A harvest building with no tile of its area in its workers' range carries "No field / mine / timber in reach".

The check is STRUCTURAL — it does not gate on current stock. A cabled-but-starved or
cabled-but-backed-up structure gets NO badge (its bars say that, the red unpowered ring in
`drawDebug` marks it, and it resolves itself); an uncabled one never resolves.

**Blueprints and cables never warn**, and other teams' structures never show theirs.

**Checked on a per-structure JITTERED ~1 s timer**, not per frame: the check scans a structure's
links and every state it reports moves on the timescale of a player's actions. The jitter is a
STABLE per-id phase (a hash of the structure id, 0.75–1.25×), so a batch placed or loaded together
spreads over the interval instead of re-checking in lockstep. The result rides the roster entry
(`Ref::warning`), so it dies with its structure — no id-keyed map.

## The HUD

**HUD** through `Globals::gameHud`: bars Health / Energy / Materials / Grid energy (the light in the dedicated stores:
the Crystal stores and the Beacon's own store, `m_gridEnergyTotal` over their capacity), counters "Energy
gen/s" / "Energy use/s" (minerals, fuel and pressure are deliberately NOT counters — they read on the
structure labels); co-op authority adds "Time" (the match clock as h:mm:ss of authority sim time,
`m_matchTime`, saved as `MatchTime`), "Next wave (s)", "Next wave power" (the coming wave's budget
points before the alive cap, `nextWaveBudget`) and "AI alive". Hotbar slot counts =
`affordableCount`.

**"AI alive"** is `aiAliveCount()` — `GameUnitComponent::liveCount`, the component's own count kept
at its spawn / destroy edges (O(1), any thread, nothing walked), which is also what the alive cap
compares against "Max enemy units" in `queueWave`. **It counts every unit**, so player-team barracks
units count in it too, and a unit at 0 hp stays until its queued destroy drains.
