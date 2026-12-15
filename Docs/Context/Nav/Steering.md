# Unit steering

> Part of the Nav documentation ([`Docs/Context/Nav/CONTEXT.md`](CONTEXT.md)) — read that first.

How a game unit picks its heading from the fields: the goal direction (enemy fields, search and follow radius, local search),
the scored fan of 16 headings, stalled and unstick handling, live-target tracking, what a unit writes back into the flow and
pressure fields, and the "Game/Nav" steering tweaks.

**Code:** `GameUnitComponent` (`resolveNavTarget`, `tickSteering`, `steerHeading` in
[GameUnitComponent.cpp](../../../Code/Entity/Private/Components/Game/GameUnitComponent.cpp)); `CostWindow` in
`Code/Nav/Private/Field.ixx`. Tweaks: "Game/Nav", "Game/Enemies".

**See also:**

* [SeedPaths.md](SeedPaths.md) — the lanes a unit follows, and when it asks for one.
* [Entity GameComponents.md](../Entity/GameComponents.md) — the rest of the unit's tick (damage, melee, field push).

It is implemented in Entity and documented here because it is what the fields exist for. **CONTEXT STEERING — no search, and
no per-unit path state beyond the last heading.**

## Picking the goal direction

1. **The enemy team fields.** Every OTHER team is sampled at the unit's cell and the geodesically
   nearest source wins → `targetPos`, with `goalDir` = its `descentDir`. This skips the spatial-query
   target search entirely. A unit is a source of its own team's field, so unit-vs-unit works the same
   way.
2. **RANGE-GATED by "Target search radius"** (geodesic). Out of range, a non-locked `hasTarget` from
   an earlier tick is DROPPED at once — kept, the unit would march to the last known spot for up to a
   whole retarget interval and ignore the follow radius.
3. **The NAV FOLLOW band** (search radius .. "Nav follow radius"): too far to target, but if the
   crowd FLOW field holds a lane at the unit that exceeds `flowKnee × moveSpeed`, it walks the lane.
   **Pursuit survives a player sprinting out of range** until the target returns or the lane decays.
4. **Fallback** where no field covers the unit: the local search — a random pick among the 4
   nearest enemy structures by spatial query, with the nearest enemy player as fallback, re-rolled on
   a jittered "Retarget interval".
5. Route waypoints and DSL-locked targets point `goalDir` straight at them.

## Scoring the fan

16 candidate headings **ANCHORED ON THE GOAL**, plus the exact lane direction:

* **k = 0 IS `goalDir` exactly.** The other 15 carry a per-unit angular offset under half a slot, so a
  crowd sharing one goal heading does not walk in columns along the same sixteen world directions.
* Anchoring matters because a one-cell gap subtends about one 22.5° slot from a few metres out, so a
  free-floating fan often has no candidate pointing through it.

```
score = free · (Goal·dot(d, goal) + Flow·laneW·dot(d, lane) + Persist·dot(d, lastDir))
      − Pressure·gpW·dot(d, ∇p̂)
      + wallW·dot(d, wallAway)
      − clipped · CornerClip
```

* `laneW = knee(|lane|, FlowKnee × moveSpeed)` and `gpW = knee(|∇p|, PressureKnee)`, where
  `knee(x, k) = x/(x+k)` is a **COMPRESSIVE** response — the knee is the value scoring 0.5. Steep at
  low values so ONE stuck unit registers, flattening toward 1 so a hundred never saturate a cell.
* `free` = the open fraction of a `look`-metre **CENTRE-LINE** march, where
  `look = max(SteerLook, moveSpeed)` — so a 1-tile gap reads as open.
* `wallAway` = `CostWindow::wallPush` within `bodyRadius + WallKeep`. **In a gap both walls cancel and
  the unit centres itself; at a corner the single push swings it wide.** Its weight is
  `min(|wallAway|, 1) × WallPush`.
* **A candidate blocked one body-probe ahead is rejected outright.** Two LATERAL body samples at that
  point each subtract `CornerClip` — clipping a corner the centre-line run cannot see is *discouraged,
  not forbidden*, so a one-cell gap stays usable.
* The lane direction is considered separately because it is generally not on the fan's grid.

## Stall handling

Position is checkpointed every 0.75 s. **Moving less than 40 % of the checkpoint's progress at the unit's own walk
speed (MoveSpeed x its speedScale - the demon slow, the field slow - never more than 0.6 m) accrues stalled time** —
displacement, not per-tick progress, because a jittering heading never accumulates progress. (A fixed 0.6 m read a
slow demon in a player field - a Giant at 0.7 m/s - as stalled at every check, and the unstick ESCAPE turned it out of
the field: it looked pushed.)

| State | Threshold | Weight changes |
|---|---|---|
| **stalled** | > 0.4 s | Goal ×0.3, Persist ×0.2, Flow ×2 — the fields become the preference when the unit has problems. |
| **unstick** | > "Unstick after (s)" | Goal → **ESCAPE at weight 1.5**, Persist → 0, Flow ×0.5, Pressure ×3, plus a ±30° per-unit random rotation on the chosen heading to break symmetric two-unit locks. |

The ESCAPE direction backs away from whatever pins the unit: the wall push first, else away from the
nearest unit/structure/player from a small 4 m spatial query (scenery filtered out), else simply the
reverse of the intended direction.

## Live-target tracking

Within "Target track radius" (geodesic) the goal is the field's descent at the target's LIVE position,
~0.25 s fresh. So the goal weight floors UP to "Track goal" and the seeded lane near-mutes by "Track
flow mult" — **the lane's periodic re-plans lag a moving player badly.** Between track and search
radius the unit marches lane-friendly toward the target.

## What a unit writes back into the fields

* **Flow splat.** The unit splats its **MEASURED** planar velocity — never the command, since a pinned
  unit must not write "into the wall" — scaled by "Flow splat gain", **ONE CELL BEHIND itself**. A
  unit samples its own cell at double weight, so splatting there would feed its heading back to
  itself; a trail belongs behind the walker.
* **Presence pressure**, injected every tick by every unit and player: a weak spacing term next to
  the seeded lane troughs.
* **Stuck pressure**, injected while stalled, scaled by `min(stall − 0.4, 1.5)`.
* **No lane splat while braking.** `tickSteering` BRAKES — planar velocity to zero at the steering
  accel — whenever the unit has no walk target or has arrived. The unit capsules run `Friction 0`,
  so without an explicit brake a coasting unit never stops, keeps splatting its velocity into the
  crowd lane, and the pack follows the ghost trail.

## Tweaks: `Game/Nav`

`GameUnitParams` / `GameNpcSettings` in [Settings/Public/Game.ixx](../../../Code/Settings/Public/Game.ixx), registered in
`Code/Settings/Private/Game.cpp`. The fields' own `Nav/*` tweaks are in [CONTEXT.md](CONTEXT.md).

| Tweak | Default | | Tweak | Default |
|---|---|---|---|---|
| Goal | 0.3 | | Look-ahead | 6 m (min; scales with speed) |
| Flow | 1.0 | | Corner clip penalty | 0.7 |
| Flow splat gain | 0.5 | | Wall push | 1.0 |
| Persist | 0.4 | | Wall keep (m) | 0.9 |
| Track goal | 1.5 | | Presence pressure | 0.01 |
| Track flow mult | 0.15 | | Stuck pressure | 0.5 |
| Pressure | 0.5 | | Unstick after (s) | 1.0 |
| Pressure knee | 0.23 | | Seed request interval (s) | 1.0 |
| Flow knee | 0.15 × moveSpeed | | Order flow blind (s) | 0 |
| Order lane speed | 10 | | Stuck lane speed | 10 |
| Lane width (m) | 3 | | Group cluster radius | 12 m |
| Nav unit source reach | 64 m | | Height limit (m) | 5 |

Related `Game/Enemies`: Target search radius 15 m, Target track radius 5 m, Nav follow radius 40 m,
Retarget interval 5 s, Route engage radius 5 m, Unit max speed (m/s) 12 (~1.5x the runner), Nav
fields on.

> **Flow above Goal is deliberate:** a lane is a proven route, so where one exists it should outweigh
> walking straight at the goal.
