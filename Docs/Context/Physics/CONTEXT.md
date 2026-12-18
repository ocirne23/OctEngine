# Physics

> Library documentation for `Code/Physics/`.
> Read [`CLAUDE.md`](../../../CLAUDE.md) first — rules, building, style, dependency direction.

box3d (Erin Catto's 3D engine, C API) wrapped in `module Physics`: the world and its fixed step, the job-driven solver, the
body-command queue, bodies, shapes, layers, raycasts, joints, the water sampler and the collider debug draw. box3d links
PRIVATE and **never leaks** — ids are stored as integer bits (`b3BodyId` in a `uint64`, `b3WorldId` in a `uint32`).

**Code:** `Code/Physics/Public/PhysicsWorld.ixx`, `Code/Physics/Public/Body.ixx`, `Code/Physics/Public/PhysicsTypes.ixx`,
`Code/Physics/Private/PhysicsWorld.cpp`, `Code/Physics/Private/Body.cpp`, `Code/Physics/Private/TaskScheduler.cpp`, `Code/Physics/Private/Convert.ixx`, `Code/Physics/Private/Joint.cpp`, `Code/Physics/Private/Layers.cpp`, `Code/Physics/Private/Mesh.cpp`. Tweaks:
"Physics/World", "Physics/Buoyancy", "Physics/Debug".

## The documentation files — to change X, read Y

| To change | Read |
|---|---|
| The step, the solver jobs, the command queue, `PhysicsBody`, shapes, layers, joints, raycasts, physics tweaks, the water sampler, debug draw | this file |
| `Component Physics` in a prefab: authoring keys, the shown pose between steps, `snapPose`, suspend / park / unpark, buoyancy forces, splashes, contact and sensor events | [PhysicsComponent.md](PhysicsComponent.md) |

## The two rules

1. **`teleportBody` is the ONLY way to move a body.** `PhysicsBody` deliberately has no
   `setTransform`. See *The body owns the pose* in [PhysicsComponent.md](PhysicsComponent.md).
2. **Every box3d WRITE that can run off the main thread must go through the body-command queue.**
   Any body write can wake the body, which mutates the world's shared solver sets.

## Source layout: the public API split

The same split as RendererVK's ("The public API split" in [RendererVK SourceLayout.md](../RendererVK/SourceLayout.md)). The
primary interface `Code/Physics/Public/PhysicsModule.ixx` exports `:PhysicsTypes`, `:Body` and `:PhysicsWorld` only.

| API (`Public/`) | State / internals (`Private/`) |
|---|---|
| `Code/Physics/Public/PhysicsTypes.ixx`: `PhysicsLayers`, `PhysicsMesh`, `PhysicsJoint`, the body / shape enums, `PhysicsShape`, `PhysicsBodyDesc`, `EPhysicsBodyCommand` | |
| `Code/Physics/Public/Body.ixx`: `PhysicsBody` | `Code/Physics/Private/Convert.ixx`: the glm <-> box3d conversions, the handle bit-casts, `g_bodyLifecycleMutex` |
| `Code/Physics/Public/PhysicsWorld.ixx`: `class PhysicsWorld final : public PhysicsWorldState`, `Globals::physics` | `Code/Physics/Private/PhysicsWorldState.ixx`: the box3d world, the step, the command queue, `shutdown` (from its destructor), the sinks |
| | `Code/Physics/Private/TaskScheduler.ixx`: `PhysicsTaskScheduler` |

`EPhysicsBodyCommand` is at namespace scope because the state's queue stores it; `PhysicsWorld::EBodyCommand` is its alias.
The state spells the sampler and sink `oc::function` types out; the API names them (`WaterSurfaceFn`, `DebugLineFn`, ...).

## `Globals::physics` (`PhysicsWorld`)

`Code/Physics/Public/PhysicsWorld.ixx`.

### The frame and the fixed step

```cpp
physics.update(simDeltaSec);                       // main.cpp — overlapped by the cull + begin-frame jobs
...  nav update, spatial/begin-frame joins, game.update  ...
physics.dispatchContactEvents(callback);           // main.cpp
```

`update(deltaSec)`:

1. **`applyQueuedCommands()` — before the paused check.** Placing a body or setting its state is
   authoring, not simulation.
2. `stepSimulation` unless paused.
3. Collider debug draw, **not** gated on paused: inspecting colliders with the simulation stopped is
   the point. It runs after the step so the wireframes match the poses the entities render from.

**`stepSimulation` takes AT MOST ONE step per update.** Deliberate:

* box3d buffers each step's contact and sensor events until the NEXT step, so one step keeps them
  valid for the deferred `dispatchContactEvents`.
* It bounds the step cost per frame.
* Below `stepHz` the sim runs **slower than real time instead of catching up**; the residual is
  clamped to one owed step so a hitch never spirals.

**`dispatchContactEvents` is deferred out of `update()`** because contact scripts query the spatial
index and can touch renderer state (light/sun thunks) — so `update()` itself touches neither, and the
main loop overlaps it with the "Spatial cull" and "Begin frame" jobs. It no-ops unless a step ran
since the last dispatch (`m_lastDispatchedStep`): the buffers still hold the OLD events, and refiring
would duplicate them. **Every event is validated** (`b3Shape_IsValid` on both shapes, begin and end, contact and sensor): the
game update runs between the step and the dispatch and may destroy a body (a structure dying, a tier collider rebuilt), so a BEGIN
event can name a destroyed shape too.

**`willStep(dt)`** predicts whether the coming `update(dt)` takes a step (accumulator reaches a step,
sim live). Main publishes it to `JobSystem::setFrameHasPhysicsStep` at the frame top, so work that
can wait a frame keeps off the step's worker load — see "The frame's physics step flag" in the
[Threading](../Threading/CONTEXT.md) documentation.

### Creation and queries

| Call | Notes |
|---|---|
| `createBody(PhysicsBodyDesc, span<PhysicsShape>)` | `desc.transform.scale` is baked into the shape dimensions. |
| `createCollisionMesh(vertices, indices)` | Shared triangle BVH. **Standalone: does not need the world and may be built before `initialize()`** — which is what lets tile builds run on jobs. |
| `staticBody()` | A shapeless static body owned by the world, for anchoring joints to the world itself. |
| `createDistance/Revolute/Spherical/WeldJoint` | Anchors and axes are WORLD space; local frames derive from the bodies' current poses, **so create joints after the bodies are at their intended placement**. |
| `castRayClosest(origin, translation, mask, ignoreBody, staticOnly)` | See below. **The query thread rule:** a query only READS the broadphase, so it may run on ANY thread, side by side with other queries, **while no box3d write runs** - not the step, not a body create / destroy, not the command drain. In practice: on main, in a `parallelFor` that main starts between those writes (the game tick's pre-passes, Game/Carriers.md), and
IN THE PARALLEL ENTITY PASS (a gun's targeting, `GameStructureComponent::tickGun`): the pass makes no box3d write of its own - a
disabled entity's body is suspended and resumed through the command queue (`PhysicsComponent::suspendBody` / `update`), never directly. Debug builds assert it: each query counts itself in flight (`PhysicsQueryScope`, `Code/Physics/Private/Convert.ixx`) and every writer asserts none is (`assertNoPhysicsQueries`). |
| `overlapBoxAny(center, halfExtents, mask)` | True when any shape in `mask` overlaps the axis-aligned box (`b3World_OverlapShape`, the box as an 8-point proxy). The co-op placement's tree / rock test (layer "Vegetation"). Same thread rule as the ray. |
| `getContactPoint(contactId, ...)` | Resolves a `ContactEvent::contactId` to its first manifold point. Valid only before the next `update()`. False if the contact is stale or has no manifold point (a purely speculative contact). |
| `getStepCount()` / `getInterpolationAlpha()` / `getStepHz()` | `getStepHz` exists for code that must pace itself in **whole steps** — the network claim stream does. |

**`castRayClosest`'s two extra parameters exist for network claim validation:**

* `ignoreBody` skips every shape of that body — needed when the ray travels between two poses of the
  body itself, because box3d's closest-cast only ignores overlap AT the origin, so the body's own
  surface a step ahead would count as a hit.
* `staticOnly` restricts hits to static bodies: a DYNAMIC body in a movement claim's path is
  something the claimant can legitimately push, never a wall to validate against.

### Tweaks

`PhysicsSettings` = `Globals::settings.physics` (registered in `Code/Settings/`, `Settings.Physics`). The world
reads the values directly and attaches listeners for the ones box3d keeps itself (gravity, worker count,
contact tuning). `workerCount` and `contactHertz` start at 0 = "not set": `initialize()` fills in the
default unless an override set them first.

| Tweak | Default | Range |
|---|---|---|
| `Physics/World → Gravity` | (0, −9.81, 0) | |
| `Physics/World → Paused` / `Interpolate` | false / true | |
| `Physics/World → Time Scale` | 1 | 0..4 |
| `Physics/World → Sub Steps` | 4 | 1..16 |
| `Physics/World → Step Hz` | **20** | 5..120 |
| `Physics/World → Worker count` | see below | 1..32 (`B3_MAX_WORKERS`, static_asserted) |
| `Physics/World → Contact hertz` | box3d's default, read from `b3DefaultWorldDef` | 5..240, live (`b3World_SetContactTuning`) |
| `Physics/World → Contact damping` | **50** | 0..50 — high = overlap recovery bleeds energy instead of bouncing |
| `Physics/World → Contact push speed (m/s)` | **0.1** | 0.1..20 — the cap on overlap resolution speed. box3d's own default unwinds a deep overlap in one step: an explosion when stacked unit bodies enable at the SIM LOD edge. |
| `Physics/Buoyancy → Density (kg/m3)` | 200 | 0..3000 |
| `Physics/Buoyancy → Linear drag` | 0.5 | 0..20 |
| `Physics/Debug → Draw colliders / joints / contacts / bounds` | off | |
| `Physics/Debug → Range` | 64 m | 4..1024 |

## The multithreaded solver (`Physics:TaskScheduler`)

box3d fans each solver phase out through two callbacks instead of spawning threads of its own —
which is what `b3WorldDef::workerCount > 1` WITHOUT callbacks does, a second private thread pool
competing with the engine's for the same cores.

* `PhysicsTaskScheduler` is an OBJECT owned by PhysicsWorld and handed over as
  `b3WorldDef::userTaskContext`. It comes back through the `userContext` parameter of both callbacks,
  **so every bit of scheduler state is per-world and none of it is global.**
* **box3d has already sliced each phase into `workerCount` pieces and baked the slice index into
  every `taskContext`**, so a task is an opaque closure: run it exactly once, on any thread, with the
  pointer box3d gave. That is why the callback carries no worker index, unlike box2d.
* Each enqueue is one `EJobPriority::High` job — the step blocks in `finish()` until it lands, so it
  is on the frame's critical path. `finish` is `jobSystem.wait(counter)`.

### The task ring

A FIXED 256-entry array (`c_maxTasks`, static_asserted against `B3_MAX_TASKS` and against being a
power of two), claimed with **one `fetch_add` masked into the ring — no free list, no lock**.

box3d never enqueues more than `B3_MAX_TASKS` per step and finishes every one inside that same step,
so any reuse is at least a whole step old, and the slot addresses handed back to box3d stay stable
for the world's life. An assert catches a wrap onto a live task.

### Why the step runs on main

`finishTask` MUST BLOCK — `b3World_Step` holds its stack across every fork/join — and box3d's own
rule is **"do not call `b3World_Step` and park that fiber"**. So the step has to run somewhere whose
blocking wait HELPS rather than suspends.

`PhysicsWorld::update` is main-thread-only, and `JobSystem::wait()` helps on the main thread, running
ready jobs and reaching the High queue these tasks just landed in first. Driving the step from a job
fiber would satisfy the JobSystem but violate box3d's rule.

### The partition boundary

`:TaskScheduler` deliberately does not include box3d at all. The callbacks are spelled in plain C
(`void(*)(void*)`), identical to `b3TaskCallback*` once the typedef expands, so `b3WorldDef` takes
them without a cast. The two facts the interface therefore cannot check are `static_assert`ed inside
`enqueue` in the .cpp, which does see box3d.

### Worker count

`defaultWorkerCount()` = `clamp(jobSystem.getNumWorkers(), 1, B3_MAX_WORKERS)`
(`Code/Physics/Private/TaskScheduler.cpp`). box3d counts the thread driving the step as a
worker too and hands it a slice, so the engine's worker count already covers main.

The `Worker count` tweak is live (`b3World_SetWorkerCount` on the next step). **1 = single-threaded,
which is the A/B toggle for measuring what the fan-out actually buys on a scene.** box3d's own
guidance is to size this by PHYSICAL core count — which the job system already defaults to above 16
cores — so the tweak is the knob for trimming further on efficiency cores.

### Lifetime

`Globals::physics` sits in init_seg `OC_SEG_PHYSICS`, destructing **after `~World`** (XCU8; entities
free their bodies into the still-live world) but **before `~JobSystem`** (XCU5), so even
`b3DestroyWorld`'s teardown tasks land on live workers. **This is what lets the task scheduler assume
the job system is always up — there is no inline fallback path.**

### Profile markers

Always on, `EProfileCategory::Physics`. Scope tree: `"Physics"` → `"Physics step"`, with
`"Collider debug draw"` and `"Physics contacts"` as siblings.

* **Each task runs under a `ProfileScope` named by the LITERAL `"Physics Job"`**, opened by the
  JobSystem itself from the submit's `JobProfile` — the same string is the job name, so stats and
  flame graph agree.
* **box3d's own `taskName` is DELIBERATELY IGNORED.** `ProfileRecord` stores names BY POINTER and the
  panel reads them back frames later, but box3d builds `taskName` into a TRANSIENT buffer, so the
  pointer dangles by draw time. Copying the text into the task slot does not fix it: the slot is
  reused a step later, so names on already-recorded blocks change.
* **Not rate-limited or gated**, unlike the per-entity component updates: the record volume is bounded
  by the STEP rate, not the frame rate — `B3_MAX_TASKS` per step × the 120 Hz `Step Hz` ceiling
  ≈ 15.6K records/sec spread across every worker, which is tens of seconds of ring history per thread
  against a 512-frame panel window.
* **One `"Physics fork/join"` marker per `finishTask`**, on the thread driving the step. The row of
  them under "Physics step" IS the step's parallel structure, each one's width the cost of that
  phase. Because `wait()` helps rather than sleeps, unrelated jobs the main thread picks up nest
  inside that scope with their own markers — the same honest-but-broad attribution "UI prepare wait"
  has, and it also lands their allocations under the physics path in the Memory panel.

## Threading: who may write a body

### The body-command queue

`queueBodyCommand(body, EBodyCommand, a, b, c)` plus `queueSetGravity`. Queued under a mutex, applied
in call order at the start of the next `update()`, **dropped if the body died before the drain**.
Reads meanwhile see pre-write values: one frame of latency.

| Command | `a` / `b` / `c` |
|---|---|
| `Teleport` | pos (+ the separate `rot` field) |
| `SetLinearVelocity`, `SetAngularVelocity` | the velocity |
| `ApplyImpulse`, `ApplyAngularImpulse`, `ApplyForce`, `ApplyTorque` | the vector |
| `ApplyImpulseAtPoint`, `ApplyForceAtPoint` | `a` = vector, `b` = world point |
| `SetGravityScale`, `SetLinearDamping`, `SetAngularDamping`, `SetAwake` | scalar in `a.x` |
| `SetEnabled` | `a.x` 0 = `b3Body_Disable` (out of the broadphase AND solver entirely, pose kept), else Enable. **The pass-safe form of `PhysicsBody::setEnabled`.** |
| `SetLayer` | `a.x` = a layer's BIT INDEX (`PhysicsLayers::bit`): every shape of the body (up to 8) gets that one layer as its `categoryBits`, mask kept (`b3Shape_SetFilter`). The game's barracks units go to "Friend" this way (their prefabs are the demons' too). |
| `SetWorldGravity` | `a` (no body) |
| `NudgeVelocity` | `a` = target linear velocity, `b` = target angular velocity, `c.x`/`c.y` = max linear/angular change THIS drain |

**`NudgeVelocity` is the network correction "push".** The linear half lands as a centre impulse of at
most `mass * c.x`, so it composes with the sim like any other hit. The angular half is the exact
result the ideal angular impulse `I·dw` would produce, applied as a capped velocity add — the inertia
tensor cancels out of the math.

The queue swaps `m_commands` with `m_commandScratch` at drain, so neither vector reallocates.

### What is main-thread-only

Everything else. `PhysicsBody` keeps three direct setters as main-thread API (`setLinearVelocity`, `setAngularVelocity`,
`applyImpulse`), sanctioned in `InputControls::updatePlayerControl` (before `physics.update`) and the network correction;
every other body write exists only as a command.

**EVERY script physics-write thunk queues** — scripts tick on workers. The DSL's
`self.physics.teleport(position, eulerDeg)` rides the same queue and works on any body type.

### Body create/destroy

box3d's body create and destroy mutate shared world arrays (body pools, broadphase), so concurrent
spawn and despawn jobs serialize on ONE module-wide mutex, `g_bodyLifecycleMutex`
(`Code/Physics/Private/Convert.ixx`). It is at namespace scope per the `/Zc:threadSafeInit-` rule;
a `std::mutex` is constant-initialized, so static init is safe.

## `PhysicsBody`

Move-only RAII, like `RenderNode`. Destroying the handle destroys the body.

* Reads: `getPosition`, `getRotation`, `getLinearVelocity`, `getAngularVelocity` (**radians/second**),
  `getMass` (0 for static/kinematic), `getCenterOfMass` (world), `getAABB` (world, over every shape),
  `getPointVelocity` (includes spin), `getGravityScale`, damping, `isAwake`, `isEnabled`.
* Writes: `setEnabled`, `setLinearVelocity`, `setAngularVelocity`, `applyImpulse` (main thread only; the rest are commands).
* **IMPULSES are instantaneous** (a hit, a jump). **FORCES accumulate over the step and box3d clears
  them every step**, so a continuous push must be re-applied each frame. Both wake the body.
* The `AtPoint` commands take a WORLD-space point and therefore also impart spin; the plain forms
  apply at the centre of mass and do not.
* `setEnabled` removes and re-adds the body entirely — no collision, queries or events.
  **Expensive in box3d; callers should track state and avoid redundant toggles.**
* `SetAwake` is what makes a settled body react to a changed velocity or force.
* Per-body gravity scale: 0 floats, 1 normal, negative falls upward.

## Shapes and bodies

`PhysicsShape` (`Code/Physics/Public/PhysicsTypes.ixx`): `Box` / `Sphere` / `Capsule` / `Hull` /
`Mesh`, with `halfExtents`, `radius`, `halfHeight` (centre to hemisphere centre, along local Y),
`offset`, `density` (1000 kg/m³), `friction` (0.6), `restitution`, `categoryBits`, `maskBits`,
`groupIndex`, `isSensor`, `contactEvents`.

* **Hull** reduces a point cloud to a convex hull at body creation, budget `maxHullVertices`
  (32, clamped to 4..64).
* **Mesh** points at a shared `PhysicsMesh` that **must outlive the body**, and works on **static
  bodies only**.
* `PhysicsBodyDesc::lockRotation` is a solver-level lock on all angular axes — upright character
  capsules. Contacts apply no torque.
* `userData` is reported back through `ContactEvent`; the engine stores `Entity*` there.

## Layers (`PhysicsLayers`)

`PhysicsLayers::bit(name)` allocates one of 64 category bits on first use; `"Default"` is
bit 0. Two shapes collide when **each one's mask contains the other's category**, unless a non-zero
matching `groupIndex` overrides (negative = never, positive = always).

In a `.pre`: `Layer Debris` + `CollidesWith Default, Player` (or `All` / `None`) + optional
`Group <int>`. Demo: `Entities/Debug/physicsSphere.pre`. The engine's own static layers: `"Terrain"` (Procedural's
terrain collider tiles) and `"Vegetation"` (the world trees' trunk cylinders and the rocks' meshes near the camera,
[Procedural TreeWorld.md](../Procedural/TreeWorld.md)) - a body that leaves one out of its `CollidesWith` passes through it.

## Buoyancy: the water sampler

`setWaterSurface(fn, activeFn)`. `fn(x, z)` returns the water surface world Y at that column, or
`-FLT_MAX` where there is no water; the App wires in the higher of the ocean's `sampleWaterHeight` (with its waves,
only while `OceanGenerator::hasWater()`) and the rivers' / lakes' calm surface
(`TerrainStreamer::sampleInlandWaterHeight`, no waves, the inland water map round the camera).

**The PhysicsWorld applies NO buoyancy itself.** It only holds the sampler plus the
`Physics/Buoyancy` tweaks and exposes them as thread-safe reads: `isWaterActive()`,
`sampleWaterHeight(x, z)`, `getWaterDensity()`, `getWaterLinearDrag()`, `getGravity()`. The
probe math runs PER COMPONENT on the entity pass (workers) — `PhysicsComponent::applyBuoyancy` in
Entity ([PhysicsComponent.md](PhysicsComponent.md)), gated by SIM LOD tier — and the result is queued as one `ApplyForce`
plus one `ApplyTorque` through the body-command queue. (A world-level pass would need a whole-world broadphase overlap per
step — box3d has no body-list API — and scale with every enabled body on the map.)

`activeFn` is the cheap global gate: `OceanGenerator::hasWater()` (false while disabled or the
readback is unprimed) OR `TerrainStreamer::hasInlandWater()`; when it is false every component skips.
An empty `activeFn` means always active; an empty `fn` disables buoyancy entirely.

The sampler is read from workers, so it must be a const read: the ocean's CPU tile is refreshed by
the ocean's render job (kicked from `TerrainStreamer::render`, after the entity pass has joined, and
joined before present), so no buoyancy read overlaps it.

## Debug draw

**The debug-shape handles COPY their small geometry** (`createDebugShapeFcn`'s `DebugShapeCopy`): box3d's
`b3DebugShape` points a sphere / capsule / mesh (`b3Mesh`: data + scale) INTO its shape array, which moves when it
grows - a kept pointer dangled and `drawMesh` crashed once many shapes were created (the trees' colliders while
moving). A hull's `b3HullData` and a mesh's `b3MeshData` are separate heap blocks and stay valid for the handle's life.

The App registers a line sink and a view-position source ONCE through `setDebugDrawCallback`, which
keeps Physics free of any renderer dependency. The view position is a **callback rather than an
`update()` argument, because the simulation has no notion of a viewer and should not carry one
through its signature.**

Every shape type decomposes into world-space segments, plus optional joints, contacts and AABBs.
Drawing is bounded to `Range` around the view position, and mesh triangles are additionally CPU-culled
per triangle so a huge static mesh collider does not emit its whole wireframe. Colour is packed RGBA8
with R in the low byte, matching GLSL `unpackUnorm4x8`.
