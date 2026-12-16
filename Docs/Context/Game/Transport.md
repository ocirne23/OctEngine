# The cable transport and the physical cables

Goods as whole cells on cables (power cable, pipeline, conveyor): the node graph and its parallel tick, and the cable structures
themselves - crossings, the derived networks, the cell occupancy hash (`m_cells`, `cellsFree`), what is walk-through, the arms and the
bottleneck rings.

**Code:** `Code/Game/Private/Transport.cpp` (`kickTransport`, `joinTransport`), `Code/Game/Private/StructuresNetwork.cpp` (`rebuildNetworks`, `updateArms`),
`Code/Game/Private/StructuresPlacement.cpp` (`cellsFree`, `planCrossing`), `Code/Game/Private/Structures.ixx`. Tweaks: "Game/Economy" ("Transport ...", "Cable / Pipeline /
Conveyor ...", "Storage ...").

**See also:** by default almost nothing rides a cable: light moves on beams ([BeamLight.md](BeamLight.md), "Beams") and the goods by
walkers on the Road ([Carriers.md](Carriers.md), "Enabled"). The Road, the Bridge and the Walkway ARE cable pieces (the conveyor
medium), so the physical cables, the networks and the cell hash below hold for them: [Walkway.md](Walkway.md). Buffers of the
buildings: [Economy.md](Economy.md). GCf: [Sync.md](Sync.md).

## The cable transport (three media, one model)

**Energy, fuel and minerals move over the cables as WHOLE CELLS** (`Transport.cpp`). Every built cable segment and conducting crossing
is a NODE with an integer fill and an out-rate, and the flow is a local transport — a stencil over the node graph — so **a run's
bottleneck is literally its slowest segment**, producers and consumers can sit anywhere along a line, loops and junctions need no
routing, and the consumer nearest the producer is served first (what a conveyor does).

### Node, junction, slot, tick

* **Node**: a segment / crossing: `fill` cells (soft capacity per MEDIUM — "Cable / Pipeline / Conveyor cells per segment" 2 / 1 / 1:
  energy holds a burst, the slower media are pure transport), out-rate = the medium's "Cable / Pipeline / Conveyor throughput" (20 / 4 /
  4 cells/s), `moved` gauge.
* **Junction**: one per (BUILT building, medium): the building's PORT. Every segment touching the building is its neighbour, and those
  segments are also connected to EACH OTHER, **so a line through an emitter carries through cable-to-cable** — the port itself accepts
  cells only while a slot on it still wants some (nothing parks in a producer's port, nothing relays through it); its out-rate scales
  with its degree so the cable stays the bottleneck.
* **Slot**: the building's port on its junction, its role by type:
  * **producer** (generator, solar; extractor fuel/minerals; fabricator minerals) pushes whole cells OUT of its float store;
  * **consumer** pulls into its headroom;
  * **storage** (battery and Base; fuel tank; Base and silo for MINERALS) reads the CABLE next to its port — the mean fill of its
    junction's neighbours, never the junction itself, which its own push fills — as the price signal, with TRUE hysteresis: it switches
    to PULLING when that fill reaches "Storage pulls above (fill)" (0.75) and keeps pulling until it drops to "Storage pushes below
    (fill)" (0.25), where it switches to PUSHING until the cable fills back up (a per-tick band idles a battery every other tick on
    2-cell segments). **The Base's shield is FREE** (no per-second draw, no pressure surcharge — only the enemy siege load drains it), so
    the Base is a pure storage building: it banks for the grid and self-generates a trickle.
* **Tick**: fixed "Transport tick rate (Hz)" 10, staggered over "Transport spread (groups)" 4 so a big base's work lands on several
  frames. Group g ticks at phase g / spread of the period; a late group re-arms one period from now, so a hitch never spirals.

### Per tick, on main (`kickTransport`)

Inject every due slot, then ONE job ("Transport tick"). Supply is capped at the port's free space.

* A PRODUCER's taken cells simply come off its store at the join — the transport is that store's only drain, so no reservation and no
  visible dip.
* STORAGE reserves, since the Base's siege load drains it meanwhile, refunded at the join.
* Metered machines — turret shot energy / fire interval — meter their demand with a carry. The meter accrues only with headroom and
  allows at least one cell a tick, so a sub-cell rate still reaches one cell.

### The job

It runs "Transport substeps" (4) × three owner-only passes: OFFER, APPLY (fill' = fill − out + the neighbours' out-slots aimed here),
CLEAR.

**OFFER:**

1. A node serves its own slots' demand first.
2. Then it FORWARDS everything it can into neighbours with free space that are strictly DOWNHILL on THE DEMAND FIELD — `dist`, one BFS
   per run per tick from every port with unserved demand, through cables only (ports never relay; an unseeded port sits one hop above its
   best cable so it can still send).
3. With no such outlet, it forwards into cables (never ports) strictly UPHILL on THE SUPPLY FIELD — `sdist`, the same BFS from every port
   pushing supply.
4. Then it takes slot supply into its free space.

So cells travel toward demand when there is any and otherwise FILL the network outward from the producers until it is full: no fill
gradient, nothing drifts back toward a source or into another producer's dead end, no ping-pong, loops are harmless. The forwarding is
space-weighted with the integer remainder rotated, all inside the node's out-budget, which BANKS while idle, capped at two ticks, so a
front crosses a segment per sub-step.

**The due runs tick IN PARALLEL** (a `parallelFor` over the runs once two or more are due; each run's BFS queue is its own slice of one
shared buffer — no `thread_local`, no `PerWorker`: the nested fan-out below is a wait, and a job may resume on another thread after it);
a run of 1024+ nodes additionally fans its passes out per node. No atomics, no entity walk, scheduling-independent.

Scopes: `Transport inject` / `Transport apply` / `Transport join` (main), `Transport tick` → `Transport runs` → `Transport run` →
`Transport offer/apply/clear` (job).

### At the join

`joinTransport`, top of the next tick: the cells land in the stores and `flowUtil` = the served fraction of what each port asked.

* Consumers still drain their internal float battery every production tick; empty = unpowered. A full producer buffer still throttles
  production.
* Cells in the cables are real: a long run buffers `segments × its medium's cells per segment`, and a cut line keeps what it held (fills
  survive rebuilds by structure id, save as `Fill`, and mirror to clients by id — GCf, see [Sync.md](Sync.md): the fill plus the ~2 s
  throughput average as a fraction of the rate, so clients draw the same bottleneck rings and label numbers).
* A self-generating storage (the Base) can overshoot its capacity by a trickle; the join clamps it.

## Physical cables

Cables are **1-cell GRID STRUCTURES**: `CablePower` / `CablePipe` / `CableConveyor` (one per medium, no tiers) plus the **1×3 oriented
crossing** bridges — **ALSO one per medium**: `CrossingPower` / `CrossingPipe` / `CrossingConveyor` (`isCrossingType`,
`crossingMediumOf`, `crossingForMedium`). There is no generic crossing. The three share `crossing.pre`; `applyStructureTint` hues it by
medium.

### Crossings

* A perpendicular cable passes UNDER a crossing's middle cell.
* **A crossing conducts ONLY its own medium** between its two END cells — a cable of another medium at an end is just in the way, and the
  crossing never re-types on what touches it.
* **Each end accepts from THREE sides** (outward plus the two laterals; only the middle is pass-through-only), and a run on one end plus a
  building holding the medium on the other also counts.

> **A CROSSING is validated by `planCrossing`, not `cellsFree`** (both share `footprintAreaClear` for the bounds / rock / resource-node
> checks). One relaxation: an END cell may hold a plain cable of the crossing's OWN medium and OWN team, which the placement **REPLACES**
> — that segment is redundant under an end, which conducts that medium anyway, and refusing it would stop a paint stroke from crossing a
> foreign line wherever its own run already stands. Anything else (another medium, a building, a second crossing, an enemy's cable)
> blocks. `placeStructure` demolishes the named segments right before the spawn, so the cells are free when `insertCells` runs and the
> networks simply re-derive. **The replaced run is severed until the crossing is BUILT** — a blueprint conducts nothing.

### The networks are DERIVED, never authored

`StructureSystem::rebuildNetworks` — dirty-gated, main thread, in `tickAuthority` after the request drain and in `tickMirror` (it joins
the transport job first: the job indexes the graph). **CLIENTS derive the same graph locally from the mirrored segments** and receive only
the fills.

1. Union-find the **BUILT** segments over 4-neighbour equal-medium adjacency. **Blueprint segments break the path.** The under-cable
   participates through `CellEntry::underId`, which is also what keeps a crossing from unioning with the cable below it.
2. Attach every adjacent building with capacity > 0 in the run's medium; a blueprint building only gets `attachedMask` stamped (the "no
   cable" badge) — no node, no slot.
3. **BRIDGE through built buildings** — a building conducts every medium it holds: its junction node neighbours every segment touching it,
   so two same-medium runs touching it are one run and a line through it carries through. **Buildings NEVER connect by direct adjacency:
   cells always travel over cable.**
4. Lay the nodes out run-contiguous (segments, crossings, junctions), the edges as CSR with reverse indices, the slots per junction; stamp
   the rates from the tweaks; carry the old fills over by id.

### The cell hash (`m_cells`, `cellsFree`)

`m_cells`: cellKey → `{id, underId}`, maintained at the spawn and remove seams (a crossing demotes what its middle bridges to `underId`;
removal promotes it back).

It backs the network derivation, the arm visuals, and `cellsFree`. **The rules of `cellsFree`, per cell:**

* **buildings refuse ANY occupied cell (no building on a cable);**
* **a cable may slot under a free crossing middle;**
* **a crossing's middle may bridge exactly one plain cable OR one END cell of another crossing (`isBridgeable` — an end counts as cable
  for bridging, so crossings chain and stack); its ends must be free.**

`ignoreCables` is the unit-spawn probe, since cables are walk-through.

### Walk-through types (`isWalkThrough`)

Cables (the Bridge too, whose deck one stands on), crossings AND the flat **Solar** slab: their prefab collider is `Layer Cable, CollidesWith Projectile`, so players and units pass
over them, and the code treats them alike — no nav obstacle in `gatherNavFeed`, `actorInFootprint` never refuses them, `ignoreCables` lets
unit spawns land on them, and an RMB on one is a plain ground order. (The Solar keeps everything else a building has: cells refuse other
placements, labels, GSt, links.) The guns are walk-through too ([Munitions.md](Munitions.md)); the Walkway is not
([Walkway.md](Walkway.md)).

### Draw: tints, arms, bottleneck rings

* Segments are real meshes with per-medium authored tints (power yellow, pipe orange, conveyor blue; blueprint gray rides
  `applyStructureTint`). Each is a low `Cylinder2` hub with **4 render-only ARM child entities** (`ArmPX/NX/PZ/NZ`, `Enabled false` in the
  `.pre`, cached on `Ref::arms` at spawn, toggled by `updateArms` — toward a crossing only when its medium matches). A crossing is tinted
  to its TYPE's medium hue always, conducting or not.
* `drawDebug` draws the BOTTLENECK marker — a pulsing red ring over every segment whose ~2 s average throughput sits at or above 90 % of
  its out-rate (clients read the mirrored GCf average, so they see the same rings) — plus the node rings, the built yards' harvest radius,
  the constructor reach rings, the Healer's hut's reach (only the selected hut, or every one while a hut is on the ghost) and a red ring on
  every unpowered consumer.

### Lifecycle

Segments are full structures: a blueprint phase (**NON-conductive until built**), health (40; a crossing 60; see Health per type in
[Construction.md](Construction.md)), territory drain, projectile damage (`Layer Cable, CollidesWith Projectile` plus `Layer Projectile` on
the shot prefabs; everyone else's Default/All masks are untouched, so players and units walk straight through), and death-sweep
destruction that re-derives the run broken.

**Cables are SKIPPED by:** GSt (the 79 cap), `gatherNavFeed` (no obstacle, no source), `actorInFootprint`, the RMB building-face move order
and route-click checks (treated as ground), the problem badges, and overhead labels except blueprint or damaged on the authority.
