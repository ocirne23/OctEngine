# `TerrainCollider`: the terrain's physics

> Part of the Procedural documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

The static triangle-mesh collider tiles that bodies stand on: which ground has one (the focus points, "Radius", the SIM LOD radius), how a tile is
built and evicted, and when its box3d writes may run in the frame.

**Code:** `Code/Procedural/Private/TerrainCollider.ixx` / `Code/Procedural/Private/TerrainCollider.cpp`. Tweaks: "Terrain/Collision" (`Settings.Terrain`, `TerrainColliderSettings`).

**See also:** [TreeWorld.md](TreeWorld.md) (the trees' and rocks' static bodies), [Physics](../Physics/CONTEXT.md) (layers, `createCollisionMesh`).

"Terrain/Collision" tweaks. A **focus-centered** ring of small static triangle-mesh collider tiles.

**Sampled from the SAME `ITerrainSampler` the terrain renders**, on a world lattice of "Spacing" with the render mesh's triangulation, **so bodies rest
on the drawn surface.** It is exact only when "Spacing" equals the render LOD0 spacing (`chunkSize / lod0Res`: 2 m at the defaults; "Spacing" defaults to
1 m). It **never touches the render nodes**: a collider only needs the ground near dynamic bodies.

Verify with `Physics/Debug/Draw colliders`.

## Which tiles exist: focus points and radius

* Tiles are "Tile size" (32 m) and exist only within "Radius" of a FOCUS POINT. **`update` takes up to `MaxFocus` (8) points**, and a tile is wanted within
  the radius of ANY of them; the build picks the missing tile nearest to ITS focus, so each focus gets the ground under it before any gets its rim.
* The App passes the camera (thrown bodies start there), or in the co-op sandbox world the game's `GameMatch::physicsFocus`: every player's body and the
  Base - their ground stays under them while a detached camera flies away. The trees' and rocks' bodies take the same points
  (`TreeSystem::setColliderFocus`).
* **`minRadius`** (the third argument): the radius is the larger of "Radius" and it. In the game the App passes the SIM LOD's outer radius + its query
  margin (235 m at the defaults): a unit's body is live that far from a focus, and a live body with no tile under it falls - with the 96 m of "Radius" alone
  the units that walked in from far away fell between 225 m and 96 m.
* Tiles clear and rebuild on a sampler identity change, exactly like the streamer's residents; eviction has half-tile hysteresis. `maps == nullptr` clears
  everything (on main, once, after joining the update job).

## The build job and the update job

Each tile is `sampleGrid`'d and BVH-built on **ONE in-flight job, nearest-first** (`"Terrain collider build"`, Low). `createCollisionMesh` is standalone and
thread-safe, **which is what lets the build run off-main at all.**

**The per-frame work is a job too** (`"Terrain collider"`, Normal, `m_updateCounter`): `update` on main only snapshots the inputs (maps, focus, the clamped
tweaks) and kicks it. The job drains the finished build, creates / destroys the static bodies (layer "Terrain"; box3d create/destroy serialize on
`g_bodyLifecycleMutex`), scans for the nearest missing tile and kicks its build.

**main.cpp joins it (`joinUpdate`) right before `kickPostUpdateJobs`**: the Sim batch (the game's nav feed) reads body positions, and the next frame's
main-thread physics users (player controls, scripts, net receive, the step) must not overlap a body create/destroy. Between the kick and the join main runs
only the ocean, the terrain render kick, trees / rocks / clutter, particles, force and the UI kick — of them only the trees touch box3d: their world
colliders' static bodies ([TreeWorld.md](TreeWorld.md), World mode, THE COLLIDERS), created / destroyed under the same `g_bodyLifecycleMutex`.

Sub-scopes `"Terrain collider clear"` / `"... create body"` / `"... evict"` show the box3d cost.

The dtor waits out the update job, then the in-flight build (main helps).
