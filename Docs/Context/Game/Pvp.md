# PvP

The top-down PvP mode: the arenas (`EPvpMap`), their rock terrain grid and resource nodes, how every instance derives the same arena
(the GMp event), the per-player teams, and how structures take damage. Read [CONTEXT.md](CONTEXT.md) first.

**Code:** `Code/Game/Private/MatchMap.cpp` (`CoopMap`, `finishGrid`, `rebuildPvpMap`), `Code/Game/Private/MatchNet.cpp` (teams, GMp), `Code/Game/Private/Match.cpp`;
`Assets/Entities/Game/rock.pre`, `terrainmark.pre`.

**See also:** [Sync.md](Sync.md) (the wire), [Structures.md](Structures.md) (the Bases), [Economy.md](Economy.md).

Place Force emitter pylons plus economy to siege the other team.

## The arenas (`EPvpMap`)

The lobby's "Map" pick calls `setPvpMap` before `spawnWorld`; the AUTHORITY builds it, CLIENTS build
whatever GMp names.

| Arena | Layout |
|---|---|
| **Lane** | The original corridor, x ±65 / z ±20. |
| **Wide lane** | z ±40. |
| **Chokepoints** | The wide lane plus a 10 m middle wall at \|x\| < 5, pierced by three 10 m openings at z 0 and ±25. |
| **Circle** | A 65 m open disc around a 28 m rock column; Bases mid-ring at radius 47, evenly spaced, team 0 west. |

The lane arenas spread N Bases evenly along x between ±55. **Every Base cell gets a rock-free 8 m
disc** (a middle team on the Chokepoints wall line carves its own gap). `borderwall.pre` is unused —
the rock border ring replaced it.

`spawnPvpNodes` places the arena's node table, **skipping any node whose cell landed in rock**: the
lane's 180°-symmetric 8-node table, plus an outer 6-node band on the wide arenas, and the Circle's 12
nodes on two rings (38 m / 56 m) between the Bases.

`setPlacementBounds` covers the arena interior (`m_pvpInterior`).

## The arena's terrain grid

`CoopMap` (PvP only; co-op has no grid) carries its own `cellsX` / `cellsZ` / `cellSize` / `origin`, and
everything downstream (cell math, flood fill, rect merging, rock spawn, `clampToOpenGround`) reads
those: a per-arena rectangle at `c_pvpCellSize` 5 m (so `rock.pre`, a 10 m cube, spawns at HALF scale) plus a
`c_pvpBorderCells` (2) rock border ring = 10 m.

`finishGrid(seedCells)` does the BFS from the seeds, **seals cut-off pockets by
turning unreachable open cells into rock**, and merges the blocked runs into `m_terrainRects`. Those
rects are simultaneously the Nav obstacles, the `StructureSystem::setTerrainBlocked` rects and the
placement bounds.

Blocked cells spawn `rock.pre` (sunk to a 3–4.5 m exposed height) plus
`terrainmark.pre` — a dark-red ground plane, render-only — under ONE `m_terrainRoot` through
`spawnBatch`.

**A move order or route waypoint clicked into rock is unreachable** (the A* and every unit plan to it
fail), so `clampToOpenGround` snaps it to the nearest open cell centre.

## Determinism and the GMp event

Generation is **pure math** (`MapRng` / `mapHash` — **NEVER `glm::linearRand`**), so every
instance derives the identical arena.

The AUTHORITY broadcasts the arena as the **"GMp"** event (`[u8 EPvpMap]`), **FIRST in `onClientJoined`, before the
GPl replay** (reliable ch1 order).

**Clients defer terrain and nodes until it arrives**, so a client has no terrain until its join
replay lands. `rebuildPvpMap` no-ops on repeats.

The arena rides the F9 save (`PvpMap`). `loadGame` rebuilds it after clearing structures, and re-broadcasts GMp.

## Teams

Everything is per-TEAM. `GameMaxTeams` is 8, but **the map spawns one Base per PLAYABLE team**, and a
player without a Base has no respawn anchor, mineral bank or healing — so the slot pool is exactly the
lobby's count (`m_numTeams`, 2..8, default 2).

The server is team 0 (or its lobby pick). A joining client gets its **lobby pick**, else the
**least-populated team** (`allocateClientTeam`), stamped onto its capsule's puppet
`GameUnitComponent` and emitter at spawn.

**That component IS the record.** `clientTeam(clientId)` reads it back (−1 = no capsule → the `Gq*`
handlers refuse the request), and the OWNER learns its own team from the snapshot game blob.

> **NEVER derive a team from the clientId.** Ids are minted monotonically and never recycled, so a
> reconnect or a failed first attempt would shift the second connection onto a base-less team.

`GamePlayer` follows the component on a client (gated on `hasTarget`, so the prefab's authored team is
never latched) and stamps it everywhere else.

**Per-team specifics.** Players' and projectiles' Force teams are set at spawn/adopt; structures carry
the builder's team (GPl and place requests carry a team byte, and fields are re-teamed after spawn
since prefabs author team 0); demolish validates same-team; minerals and fuel are per-team arrays.

## Structure damage

* **Shots:** `GameProjectileComponent::onContact` (authority) lands the shot prefab's
  `StructureDamage` on an enemy-team structure it hits (a splash shell: on everything in
  `SplashRadius`). Every placeable prefab authors `ContactEvents true`.
* **Territory:** `GameStructureComponent::update` drains "Damage/s in enemy field" (3) health while
  ANY other team's bubble owns the structure's position (`sampleBakedField`), **x the depth in that bubble**: 0 at the
  shell, 1 where its field is twice the iso value (`field / iso - 1`). So the edge of a small demon bubble (the
  Bulwark's) barely touches a building, and the core of a Titan's drains at the full rate. The drain goes through
  `damage(amount, retaliate = false)` (`fieldDrain`): the wards take it, but a Retaliate ward sends back (and pays for)
  nothing, since a field has no biter. *Push your field over their buildings to siege.* `StructureSystem::tickDamage`
  is only the death sweep.

(The rules hold in co-op too: the demons' bubbles and shots.)

**Known gaps:** player turrets target only units, not players; GSt caps at 68 structures.
