# Save / load and the profiling scenario

The F9 / F10 game save (`Assets/Local/gamesave.txt`): what is in it for structures, areas, units, the wave, the player and the ship, the
"only non-default keys" rule, no save compatibility, and how `--scenario` loads a save for a profiling run.
Read [CONTEXT.md](CONTEXT.md) first.

**Code:** `Code/Game/Private/MatchSave.cpp` (`saveGame`, `loadGame`, `runScenario`), `Code/Game/Private/StructuresSync.cpp` (`saveTo`, `loadFrom`), `Code/Game/Private/Npc.cpp`
(`saveUnits`, `loadUnits`), `Code/Game/Private/MatchCoop.cpp` (`saveTrickle`, `loadTrickle`); files in `Assets/Scenarios/`.

**See also:** [Ship.md](Ship.md) (the ship's save keys), [CoopEvents.md](CoopEvents.md) (the faction layer after a load).

## What a save holds

**F9 save, F10 load — server and single-player only; clients refuse.**

A full sim snapshot to `Assets/Local/gamesave.txt` through AssetParser
(`StructureSystem::saveTo` / `loadFrom` / `clearAllStructures`, `NpcSystem::saveUnits` / `loadUnits`,
`GameMatch::saveGame` / `loadGame`):

* structures with id / type / pos / facing / team /
  blueprint / stores / route — **cable segments are ordinary Structure entries, with NO Cable nodes**;
* the painted area tiles (`Area <kind> <team> <cx> <cz> <cells along X> <state> <s left to grow>`, one node per row run of one
  state; [Areas.md](Areas.md));
* the PvP arena and `PlayerPos`, the LOCAL player's body position;
* co-op saves also carry the wave
  clock (`WaveIndex` waves launched; `WaveTimer` seconds to the next), `MatchTime` (the HUD clock), `NightIndex` /
  `Night` / `TimeOfDay` / `NightWave` / `WaveScale` (the light rules and the night's build-up, [CoopLight.md](CoopLight.md),
  [CoopWaves.md](CoopWaves.md)), so a load resumes the night.

**Shots are NOT saved**; projectiles are transient and a load clears them.

> **NO SAVE COMPATIBILITY IS KEPT.** `Type` is the raw enum INT (`EStructureType`, `ENpcType`). A type that is no
> longer used is REMOVED from the enum and from every table indexed by it (the names and spawn heights in
> Structures.cpp, the short names in Match.ixx, the prefabs in StructuresPlacement.cpp, the costs and their tweak
> indices in Settings.Game); an older save or a file in `Assets/Scenarios/` then loads wrong types. No "retired"
> slot, no load mapping.

## Structures

**A structure's HEIGHT comes from the world at load, not from the save**:
`loadFrom` puts it on the ground under it at its type's stand height NOW (`groundFit`, the placement's own test; the
water surface for a bridge or a gate), so a type whose model got taller or lower does not float or sink; the saved
height stays only where this instance has no ground collider under the place.

**A structure entry writes only NON-DEFAULT keys**: Id, Type and Position always; Facing,
Team, Blueprint, Health, the five stores (Charge / Fuel / Minerals / Munitions / Food), Fill, OutputFrac, UnitType and
Route only when the `loadFrom` fallback (no facing, team 0, built, full health, empty stores,
no fill, dark, Grunt, no route) would not restore them. A blueprint's health is its build progress and
is always below max, so it is always written.

`loadFrom` clears first (removal hooks → GRm prune connected clients) preserving ids, then the server
re-broadcasts everything (GPl, GRt, GBu). Unit entities resync through normal network despawn and
spawn.

## The pending wave trickle

**The PENDING TRICKLE** rides along too (`saveTrickle` / `loadTrickle`, co-op only): a wave is sized
in points at `queueWave` and its bodies materialize over the following frames, so without it a save
mid-wave would drop everything not yet spawned. `WaveTrickle` carries the remaining points
(`Pending`), WHERE they enter (`Origin`) and march (`Dest`), the blob `Radius`, `LastArchetype`, and
the wave's rolled, JITTERED `Mix` — which cannot be re-derived from the archetype table. A resumed wave with points
left **re-seeds its Nav lane**. A save with NO trickle node CLEARS the budget: that file is the complete state. The
spacing ring (`m_waveRecent`) is deliberately not saved — it only rejects spots for a handful of spawns.

## Units

Units save type / team / pos / health / energy / source / route index **plus `Order`, the standing
MOVE ORDER destination** — written only for a real move order, never for a transient `wanderOrder`
stroll. **Only NON-DEFAULT keys are written** (a co-op save holds tens of thousands of units):
Type and Position always, the rest only when the load fallback would not restore it — team 1, a
fresh spawn's full health and battery, source 0 and route index 0 are omitted. `loadUnits`'s
fallbacks ARE those defaults; keep the two in step. `loadUnits` replays `Order` through
`orderMove(pos, fresh=false)`, so a loaded co-op wave keeps marching on the Base instead of parking
(see **Targeting range gates** ([Modes.md](Modes.md)): the order is the only wave marker), and
re-seeds each barracks' population tally from the loaded units.

## The player

`PlayerPos` is written only when the instance owns a capsule (headless writes no key), and a load
without the key leaves the player put. The load runs `GamePlayer::teleport`, which follows the same
**teleport contract** as the death respawn: physics teleport, zeroed velocity, both interpolation
poses stomped and the step stamp refreshed, plus the standing move order dropped. Both call sites —
F10 in `updateWindowed` and the `--scenario` timer — are main thread and PRE-`physics.update`, so
those direct body setters are sanctioned. **REMOTE players are not saved, and no player STATE is**
(health, energy, materials): a load leaves every player's pools as they are.

## The profiling scenario

`runScenario(savePath)` — authority only, called once at `--scenario-at`. **In the sandbox world the load WAITS for
the Base site** (`m_scenarioWaitsForSite`): before `tickBaseSite` there is no player capsule to move and no ship, so
`tickBaseSite` runs the load right after it spawns them (it spawns no Base: the players place it) — the save then brings its own
Base and puts the player at `PlayerPos`, as F10 does. PvP: the select-all +
move order on the other team's Base runs from the next `update()` (`issueScenarioOrder`, retried up
to 600 frames until units, the enemy Base and the Nav raster exist). Co-op: no order — the session is
measured as saved. See [`Docs/Context/Core/Profiling.md`](../Core/Profiling.md) for the
flags.
