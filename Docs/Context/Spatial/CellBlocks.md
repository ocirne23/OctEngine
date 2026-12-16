# Spatial: the structure, the record pool and the cell blocks

How the spatial index stores its entries and how a query walks them: the Morton hierarchy, the cell maps, the direct cell path,
the lock-free record pool, and the per-cell 8-lane SoA blocks with their commit (index, move, retire, compact).

**Code:** `Code/Spatial/Private/Morton.ixx`, `Code/Spatial/Private/CellMap.ixx`, `Code/Spatial/Private/RecordPool.ixx`, `Code/Spatial/Private/BlockStore.ixx`, `Code/Spatial/Private/SpatialIndexState.ixx`,
`Code/Spatial/Private/SpatialIndex.cpp` (registration, commit), `Code/Spatial/Private/Query.cpp` (traversals, testers).

**See also:** [CONTEXT.md](CONTEXT.md) (the API, the threading contract, layers), [Visibility.md](Visibility.md) (the stamp
passes, the parallel traversal).

## Structure: the hierarchy

An implicit 64-ary hierarchy over per-level hashed grids.

* **An entry lives at exactly ONE level** — the smallest whose cell size fits its bounding sphere
  (`cellSize >= 2*radius`, `Morton::levelForRadius`, clamped by `entryLevel`). So an entity extends
  at most half a cell beyond its own, and queries only need half-a-cell loose bounds.
* **11 levels** (`Morton::MaxLevels`), cell size ×4 per level. The finest is the compile-time
  `SPATIAL_FINEST_CELL_SIZE`, default 8 m; 21 bits per axis puts the world bound at ±8389 km, with
  the origin mid-lattice. **8 m is a density choice:** at game density unit-sized entries share a
  cell ~10 to one. At 2 m they sat one per cell — the traversal tested ~2 cells per hit and the
  8-lane blocks ran 2 lanes full; 8 m cut cells tested 6× for the same visible set. 32 m measured the
  same, so the finer of the two won.
* **BMI2 Morton keys** (`Spatial:Morton`): `pdep` / `pext`. A level-L key is the fine key `>> 6*L`, a
  parent is `key >> 6`, and the low 6 bits select one of the parent's 4×4×4 children.

### The level grid

A level is one grid of cubic cells. Level 0 cells are `SPATIAL_FINEST_CELL_SIZE` (8 m). Each level up is 4× larger per axis,
so one cell holds 4×4×4 = 64 cells of the level below. Eleven levels reach a top cell of about 8389 km. One axis of one
level-2 cell:

```
level 2  |                             128 m                             |
level 1  |     32 m      |     32 m      |     32 m      |     32 m      |
level 0  |8 m|8 m|8 m|8 m|8 m|8 m|8 m|8 m|8 m|8 m|8 m|8 m|8 m|8 m|8 m|8 m|
```

An entry lives at exactly one level, the smallest whose cell fits its sphere (`cellSize >= 2 * radius`), in the cell that
holds its centre. A unit (radius 0.5 m) is level 0, a 20 m house is level 1, a 100 m crag is level 2. A Morton key names a
cell: the parent's key is `key >> 6`, and the low 6 bits pick which of its 64 children it is.

### `CellMap` and the occupancy masks

* **`CellMap`** (one per level): open addressing, linear probing, backward-shift deletion. A slot is the key next to its
  `CellRecord` (32 bytes, two per cache line, never split), so a hit reads ONE line; the home slot is a Fibonacci hash (one
  multiply, the top bits). It grows at half full, so a miss - the direct cell path probes empty cells - stays ~2.5 slots.
* **Every `CellRecord` holds a 64-bit child-occupancy mask**, so queries descend with bit scans and
  never visit empty space. **A cell in the map always has its bit set in its parent**: `setOccupancyBits` sets it (and
  walks up through every ancestor it creates), and only `sweepEmptyCells` clears it, in the same step as it erases the
  cell. So `insertLane` walks up only when `getOrCreate` created the cell; a lane into a cell already in the map (a
  cell waiting for the sweep included) skips the parent probe.

### The descent

* **Children are classified 8 at a time BEFORE their hash probe** (`forEachChild`, testers with
  `classify8`: sphere and frustum). The batch centers come from the parent's float min plus the
  4×4×4 grid offset (`g_childOffsets`), tested with a box inflated by a bound on the float rounding,
  so "outside" and "fully inside" stay conservative; only survivors pay the `CellMap` probe and the
  exact double `cellMinWorld`. AABB and ray fall back to a probe + scalar classify per child.
* **Plane masking.** A traversal carries an `active` mask down the tree: the bounds a cell still
  STRADDLES (frustum: bits 0–5 the planes, bit 6 the distance band; the others one bit), 0 = fully
  inside. A child's loose box sits inside its parent's, so it tests only the parent's active bounds,
  and `test8` does too — deep in a frustum that is usually one or two planes, not six.

### Prefetching

**Prefetch where the addresses are known early but used late** (`CellMap::prefetch`, `BlockStore::prefetch`, `_MM_HINT_T0`).
The out-of-order window (a few hundred instructions) cannot overlap misses that a subtree or a cell test separates:

* `forEachChild`: a batch's survivors (up to 8) get every home slot prefetched, then each found record's head block (lines
  0 and 1), before the first child's subtree runs; without it each sibling's probe waited behind the subtree before it. The
  slot prefetches go out before any find's branch, so a find that probes a second slot (a mispredict) does not stall the rest.
* `emitCellEntries`: the chain's next block while the current one is tested (the hit loop's data-dependent trip count
  mispredicts often; the prefetch is already out by then). A one-block chain pays one not-taken branch.

Not prefetched:

* the direct cell path's slots: tried, dropped because gameplay queries come from many units around the same places, so the
  level maps sit in L1/L2, and the extra encode + hash per cell cost ~15-30 % of a small query with nothing to hide.
* the stamp stores of the hits: a store's read-for-ownership can start when its address is known, so the misses already
  overlap; a `prefetchw` per hit would cost about 3 µops against about 5 for the whole stamp emit.
* the hits' userData pointees: Spatial cannot know what the caller reads.

### The direct cell path (small queries)

**Small bounded queries skip the descent** (`traverse`, testers with `boundHalf()`: sphere and
AABB): per level holding any entry (`m_levelEntityCount`), the cells the volume overlaps — the
bound plus that level's loose half cell — are addressed straight from the key math (`quantize`,
shift, `encode`) and probed directly; empty levels cost nothing. A few-metre ball is 1–8 probes
at level 0. Past `DirectCellLimit` (96) cells over all levels the query descends from the top
instead. Same loose bounds, so the result set is identical either way. **Built for the gameplay
case: many small-radius queries per frame.**

### Positions and precision

* The API takes `dvec3`; per-entry data is SoA with **cell-relative fixed-point positions** (see
  [Cell blocks](#cell-blocks)), and the tests
  are reference-relative float — exact at planet scale. Frustums rebase to camera-relative in double (`rebaseFrustum`) so
  the planes stay exact. **Nothing hands out a position**: a hit is its userData (the owner keeps its own position); a lane
  position is decoded only where a query needs a distance (`queryNearest`, the tiers).
* **Cell corners are integer.** A traversal splits its reference into `TraversalRef`: the fine lattice cell holding it plus
  the float offset inside it. A cell carries its min corner on the fine lattice (`__m128i`); a child's is the parent's plus
  its grid offset shifted by `2 * childLevel` (one `vpaddd`), with no Morton decode below the top level. The corner
  relative to the reference is `(minFine - ref.fine) * FineCellSize - ref.frac` (`relMin`): two corners inside the world
  differ by < 2^21 fine cells (exact in float below 2^24), so the integer subtract and the scale are exact and the FMA is the
  only rounding.

## The record pool

`RecordPool` (the per-entry SoA rows) is what makes registration lock-free:

* **Every row is a `Core.VirtualArray`**: `MAX_ENTRIES` (16M) reserved as ADDRESS SPACE at initialize (~740 MB
  over all rows, no memory), pages committed as the pool grows (doubling, under a commit mutex - rare). A
  growth never moves a row, so nothing needs to exclude the readers, and a row access stays a plain base +
  index - no page table on the traversal / `getPassMask` paths. The committed memory shows in the Memory
  panel as "Spatial record pool" (VirtualArray reports its commits to the tracker).
* **The row base pointers sit together in ONE cache line** (`RecordPool::cellKey` ... `flags`: raw pointers set at
  initialize; the `VirtualArray`s are private). A VirtualArray is ~640 B, mostly its commit-step table, so read through
  the arrays every row of one `updateEntry` was a different line.
* **Slots** come from a tagged lock-free free stack (the head's high 32 bits bump on every push and pop:
  ABA), else a CAS bump of the high-water mark that commits FIRST - so `capacity()` (the high-water mark)
  never passes the committed rows, and the stamp wrap sweep can walk `[0, capacity())` while spawns
  register. `release` runs in `commitFrame` only.
* A registered slot is the registering call's alone until its Index op at commit (no traversal reaches an
  unindexed slot); an unregister writes only its own rows and lane tombstone.
* The pool's `stamps` row and the widths of `storeIdx` / `gen` are described under "Visibility stamps" in
  [Visibility.md](Visibility.md).

## Cell blocks

Every indexed entry lives in an **8-lane SoA block chained per cell** (`BlockStore` / `CellBlock`,
`CellRecord.head`), so the 8-wide AVX2 testers (`test8`) load a block transpose-free and **every
mutation costs the size of its cell, never the level**. A `CellBlock` is `alignas(64)`, 192 bytes (the `oc::vector` holding
them gets the alignment from `oc::allocator<T>` — see [Core's OcSTL](../Core/OcSTL.md)). The fully-inside emit masks live lanes
with one movemask of the radius row (`liveLanes`: the sign bits are its odd bits, `pext`). There is no separate dynamic list
and no static tier: a settled entry and a moving one are the same lane, the difference is only whether `updateEntry` writes it
this frame.

Sphere, AABB and frustum testers test blocks 8-wide; the ray tester goes lane by lane. Stats:
`Blocks` (entries / blocks = the lane fill) and `Cell moves`.

### The chain of a cell

Per level, a `CellMap` finds a cell and a `BlockStore` holds its entries:

```
m_levels[L]  CellMap: Morton key -> CellRecord { childMask, head, count }   (the key sits next to its record: one line per hit)
                                                            |
                             +------------------------------+
                             v
m_blocks[L]  BlockStore:  [CellBlock] --next--> [CellBlock] --next--> UINT32_MAX   (the cell's CHAIN, newest block first)
```

`childMask` has one bit per occupied child cell one level down, so a descent visits only those. `count` is the number of
entries with a lane in the chain.

### Owners: `SpatialEntry`

An owner (an Entity, a terrain chunk, an ocean sector) holds its entry through a `SpatialEntry` (`Code/Spatial/Public/SpatialTypes.ixx`), which is
RAII and move-only:

```
owner --holds--> SpatialEntry (RAII, move-only)
                   m_handle: SpatialHandle { idx, gen } --idx--> m_pool row --userData--> the owner again (Entity*, Resident*, ...)
```

* `registerEntry` returns the handle. The entry is Unindexed until the next commit.
* `gen`: the row's gen goes up when its slot is freed, so a handle to a freed and reused slot finds nothing (`isValidAlive`).
* `~SpatialEntry` / `reset()` unregisters: the lane (if any) is tombstoned at once, and the Unindex op frees the slot at commit.

So a LANE is one entry, a CellBlock is 8 entries in a SIMD layout, a CHAIN is all the entries of one cell, a BlockStore is all
the chains of one level, and the CellMap finds a cell's chain by its key. `m_pool` holds what a handle needs (and the stamps),
and a `SpatialEntry` is the owner's handle to its `m_pool` row.

### The ways through the storage

* Owner moves: owner -> `SpatialEntry` -> `handle.idx` -> pool row -> `storeIdx` -> lane. `updateEntry` writes the lane.
* Query: cell -> chain -> block -> lane -> userData -> owner. No pool row is read.
* Stamp: cell -> chain -> block -> lane -> `poolIdx` -> pool row (`stamps`).
* A pool row's `gen` goes up when its slot is freed, so a stale handle finds nothing (`isValidAlive`).

### The lane encoding

`g_laneScales`, BlockStore: fixed point per level.

* A position is `uint16` quanta of
  `cellSize / 65536` from the cell's min corner and decodes to the quantum's centre; with 8 m fine cells the quantum is
  `2^(2L - 13)` m (0.12 mm at level 0, 0.5 mm at level 1, 128 m at level 10), so the scale is a power of two and `locate`'s
  truncation is the exact floor. The decode error (half a quantum per axis) is below the float error of the tests once the
  reference is more than ~1 km away.
* A radius is `int16` quanta of twice that, rounded UP; below the top level the level
  rule keeps it <= `cellSize / 2` = 16384 quanta. The top level saturates at `LaneRadiusMax`, and a saturated lane tests
  with the largest clamped-oversize radius (`m_topLevelMaxRadius`) instead. A negative radius is the tombstone.
* `loadLanes` decodes a block: `vpmovzxwd` / `vpmovsxwd`, `vcvtdq2ps`, one FMA per axis (about 9 µops more than float
  lanes) — the price of the geometry of all 8 lanes fitting ONE cache line.

### The block layout

```
                  lane:  0   1   2   3   4   5   6   7
 line 0  posX[8]       | x | x | x | x | x | x | x | x |  -+
         posY[8]       | y | y | y | y | y | y | y | y |   |  test8: one 16-byte load per row, 8 entries at once; fixed point (the
         posZ[8]       | z | z | z | z | z | z | z | z |   |  lane encoding, BlockStore): uint16 quanta of cellSize / 65536 from the
         radius[8]     | r | r | r | - | r | r | - | - |  -+  cell's min corner, the radius int16. - = tombstone (negative)
 line 1  poolIdx[8]    | the entry's m_pool slot  -----+---->  m_pool row: gen, flags, stamps, userData, cellKey, level, storeIdx
         layer[8]      | SpatialLayer_* bits per lane, one byte each                                                       |
         next, count, live, chainBlocks (head block only)                                                                  |
 line 2  userData[8]   | a copy of the pool row's userData (it never changes): what a query hands out                      |
                                                                                                                            |
  storeIdx = block * 8 + lane: the way back from the pool row to the lane (UINT32_MAX while Unindexed) <-------------------+
```

Three lines: the geometry (`posX`, `posY`, `posZ`, `radius`) | `poolIdx` + `layer` (one byte per lane: every
layer bit is below 256) + the header | `userData`. So `test8` reads two lines (the geometry, and the layer + `next`), a
stamp the second, a query hit the third. `storeIdx` = `block * 8 + lane` (UINT32_MAX while `Unindexed`).

* **An entry's position,
  radius and layer mask live ONLY in its lane** — the pool has no such rows. Before the entry is indexed
  they ride the pending ops: the Index op carries the registration's (layer mask included), and every
  `updateEntry` of an `Unindexed` entry queues a Move.
* **The lane also holds a COPY of the userData** (the pool row is
  written once, at registration, so the copy cannot go stale; `insertLane` reads it from the pool): a query hit and the
  UserData collect read no pool row. The pool keeps what a handle needs (`gen`, `flags`, `cellKey`, `level`, `storeIdx`,
  `userData`) and the stamps.
* Unused lanes past a block's `count` hold a tombstone radius, so `test8` always runs all 8 lanes.
  The layer test is one 8-byte `and` + `cmpeq_epi8` + `movemask`, ANDed into the hit mask.

### Same-cell update (`updateEntry`)

Of an indexed entry = compare the encoded lane against the lane, then the lane stores (ONE cache
line, the geometry; none when unchanged, which includes a move below a quantum), from any job.

* Its code path has no call:
  the body (`updateEntryAt`) and the key math are `OC_FORCEINLINE`, and the cold parts are `OC_NOINLINE` (`updateEntryTop`
  for a top-level entry, clamped and maybe oversize; `queueOp`, the op push and its vector growth), so their register needs
  do not land in `updateEntry`'s prologue.
* The key and the lane position come from `locate`, x / y / z 4-wide: the lattice
  offset added in double (no integer offset, no constant held in a register), one floor, one clamp with memory bounds, one
  convert; the cell min is the fine coordinate with its low `2 * level` bits cleared (one `vpand`); the quanta are
  `(lattice - cellMin) * scale` truncated and packed to `uint16` (`packus`, one `movq`); only the key's `pdep` encode is per
  axis. `quantizeRadius` rounds the radius up (`roundss`).
* The lane compare and stores stay scalar: tried one 4-wide
  `cmpneq` + `movmsk` (with float lanes), dropped because gathering the lane's four rows and splitting the result for the
  stores cost more instructions than it saved.

### Cell change (a Move op)

A Move op (32 bytes: the key, the `LaneCode`, the slot): at commit `retireLane` the old lane (it returns
the lane's layer mask), set the pool's `cellKey` / `level`, `insertLane` the op's lane code with that mask into the new cell's head
block (a new head when that is full).

* **The Move's path has no call**, like `updateEntry`'s: `applyMove` and the fast paths of
  `retireLane` / `insertLane` are `OC_FORCEINLINE` in the state header, and so are `CellMap::getOrCreate` and
  `BlockStore::insert` (MSVC kept both as calls); `insertLane` takes the new level and key from the caller instead of re-reading
  the pool row it just stored.
* The rare parts are `OC_NOINLINE` (`retireCell`: a cell's last
  lane; `unlinkBlock`: a block's last lane; `compactCell`; `setOccupancyBits` for a new cell; `CellMap::grow`;
  `BlockStore::allocBlock`).
* `applyMove` copies the op's fields first and the per-slot loop is a member (`commitOps`), not a
  lambda: MSVC has no type-based alias analysis, so every store into a pool row made it reload `op`'s fields and the closure's
  `this`.
* `retireCell` stays a normal branch, not a cold hint: a lone unit leaving its cell empties it.
* `Cell moves` in the stats counts the Moves per commit.

### Indexing (`indexEntry`)

`commitFrame` walks the ops ONCE. The Index (the spawning thread) and the
first Move of the same entry (the visiting worker) may sit in different `PerWorker` slots, so a Move that
finds its entry still `Unindexed` goes to `m_deferredMoves` (in order) and is replayed after the walk, once
every Index has run. Every Move is newer than the Index, so the last Move's position wins. Tried two
passes (every Index first), dropped because they walk every op twice for a rare case.

### Tombstones and unregistering

A negative radius fails every test in place. `unregisterEntry` writes only the
lane's tombstone and the pool flags (queries read lock-free); the counters and blocks settle in `retireLane` at
commit (the Unindex op, or a Move).

### Freeing and compacting blocks

* **Blocks free as soon as they empty**, so `count == 0` <=> no chain (the sweep relies on it). A
  cell whose dead lanes would fill a whole block compacts itself (`compactCell`: gather the OWNED
  lanes into the kept `m_compactScratch`, refill from the head, free the tail) — at least one block
  freed per pass, so one cell walk per 8 retirements.
* **Owned** = the record's `level` is this level
  AND its `storeIdx` names the lane: a tombstoned lane whose Unindex op is still queued this commit is
  still owned (dropping it would strand that op's `storeIdx`), and slots are numbered per level, so a
  record that moved levels can hold the same slot number elsewhere.
* The chain's block count for that
  test lives in the HEAD block (`CellBlock::chainBlocks`, in the alignment padding, so `CellRecord`
  stays 16 bytes, its `CellMap` slot 32 with the key); `insert`, the block unlink in `retireLane` and `compactCell` keep it, and
  a Debug assert re-walks the chain to check it.
