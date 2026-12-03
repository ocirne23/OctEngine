# Physics

> Library documentation for `Code/Physics`.
> Read [`.claude/CLAUDE.md`](../../../.claude/CLAUDE.md) first — rules, building, style, dependency direction.

box3d (Erin Catto's 3D engine, C API) wrapped in `module Physics`. box3d links PRIVATE and **never
leaks** — ids are stored as integer bits (`b3BodyId` in a `uint64`, `b3WorldId` in a `uint32`).

## The two rules

1. **`teleportBody` is the ONLY way to move a body.** `PhysicsBody` deliberately has no
   `setTransform`. See *The body owns the pose*.
2. **Every box3d WRITE that can run off the main thread must go through the body-command queue.**
   Any body write can wake the body, which mutates the world's shared solver sets.

## Source layout: the public API split

The same split as RendererVK's ("The public API split" in [RendererVK CONTEXT](../RendererVK/CONTEXT.md)). The primary interface
`Public/PhysicsModule.ixx` exports `:PhysicsTypes`, `:Body` and `:PhysicsWorld` only.

| API (`Public/`) | State / internals (`Private/`) |
|---|---|
| `PhysicsTypes.ixx`: `PhysicsLayers`, `PhysicsMesh`, `PhysicsJoint`, the body / shape enums, `PhysicsShape`, `PhysicsBodyDesc`, `EPhysicsBodyCommand` | |
| `Body.ixx`: `PhysicsBody` | `Convert.ixx`: the glm <-> box3d conversions, the handle bit-casts, `g_bodyLifecycleMutex` |
| `PhysicsWorld.ixx`: `class PhysicsWorld final : public PhysicsWorldState`, `Globals::physics` | `PhysicsWorldState.ixx`: the box3d world, the step, the command queue, `shutdown` (from its destructor), the sinks |
| | `TaskScheduler.ixx`: `PhysicsTaskScheduler` |

`EPhysicsBodyCommand` is at namespace scope because the state's queue stores it; `PhysicsWorld::EBodyCommand` is its alias.
The state spells the sampler and sink `oc::function` types out; the API names them (`WaterSurfaceFn`, `DebugLineFn`, ...).

## `Globals::physics` (`PhysicsWorld`)

[PhysicsWorld.ixx](../../../Code/Physics/Public/PhysicsWorld.ixx).

### The frame

```cpp
physics.update(simDeltaSec);                       // main.cpp:301 — overlapped by the cull + begin-frame jobs
...  nav update, spatial/begin-frame joins, game.update  ...
physics.dispatchContactEvents(callback);           // main.cpp:315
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
would duplicate them.

**`willStep(dt)`** predicts whether the coming `update(dt)` takes a step (accumulator reaches a step,
sim live). Main publishes it to `JobSystem::setFrameHasPhysicsStep` at the frame top, so work that
can wait a frame keeps off the step's worker load — see Threading's "The frame's physics step flag".

### Creation and queries

| Call | Notes |
|---|---|
| `createBody(PhysicsBodyDesc, span<PhysicsShape>)` | `desc.transform.scale` is baked into the shape dimensions. |
| `createCollisionMesh(vertices, indices)` | Shared triangle BVH. **Standalone: does not need the world and may be built before `initialize()`** — which is what lets tile builds run on jobs. |
| `staticBody()` | A shapeless static body owned by the world, for anchoring joints to the world itself. |
| `createDistance/Revolute/Spherical/WeldJoint` | Anchors and axes are WORLD space; local frames derive from the bodies' current poses, **so create joints after the bodies are at their intended placement**. |
| `castRayClosest(origin, translation, mask, ignoreBody, staticOnly)` | See below. |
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

`PhysicsSettings` = `Globals::settings.physics` (registered in `Code/Settings`, `Settings.Physics`). The world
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
([TaskScheduler.cpp](../../../Code/Physics/Private/TaskScheduler.cpp)). box3d counts the thread driving the step as a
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

## Profile markers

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

## Threading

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
([Convert.ixx](../../../Code/Physics/Private/Convert.ixx)). It is at namespace scope per the `/Zc:threadSafeInit-` rule;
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

## Shapes, bodies and layers

`PhysicsShape` ([PhysicsTypes.ixx](../../../Code/Physics/Public/PhysicsTypes.ixx)): `Box` / `Sphere` / `Capsule` / `Hull` /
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

**Layers** (`PhysicsLayers::bit(name)`) allocate one of 64 category bits on first use; `"Default"` is
bit 0. Two shapes collide when **each one's mask contains the other's category**, unless a non-zero
matching `groupIndex` overrides (negative = never, positive = always).

In a `.pre`: `Layer Debris` + `CollidesWith Default, Player` (or `All` / `None`) + optional
`Group <int>`. Demo: `Entities/Debug/physicsSphere.pre`. The engine's own static layers: `"Terrain"` (Procedural's
terrain collider tiles) and `"Vegetation"` (the world trees' trunk cylinders and the rocks' meshes near the camera,
Procedural Trees.md) - a body that leaves one out of its `CollidesWith` passes through it.

## Buoyancy

`setWaterSurface(fn, activeFn)`. `fn(x, z)` returns the water surface world Y at that column, or
`-FLT_MAX` where there is no water; the App wires in the higher of the ocean's `sampleWaterHeight` (with its waves,
only while `OceanGenerator::hasWater()`) and the rivers' / lakes' calm surface
(`TerrainStreamer::sampleInlandWaterHeight`, no waves, the inland water map round the camera).

**The PhysicsWorld applies NO buoyancy itself.** It only holds the sampler plus the
`Physics/Buoyancy` tweaks and exposes them as thread-safe reads: `isWaterActive()`,
`sampleWaterHeight(x, z)`, `getWaterDensity()`, `getWaterLinearDrag()`, `getGravity()`. The
probe math runs PER COMPONENT on the entity pass (workers) — `PhysicsComponent::applyBuoyancy` in
Entity, gated by SIM LOD tier — and the result is queued as one `ApplyForce` plus one `ApplyTorque`
through the body-command queue. (A world-level pass would need a whole-world broadphase overlap per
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

## `PhysicsComponent` (lives in Entity)

`Component Physics` in a `.pre`: `Body` Static/Kinematic/Dynamic, `Shape` Box/Sphere/Capsule/Hull/Mesh,
`HalfExtents` / `Radius` / `HalfHeight` / `Density` / `Friction` / `Restitution` /
`MaxHullVertices` / `Sensor` / `ContactEvents` / `LockRotation`, plus `Layer` / `CollidesWith` /
`Group`. Demo: `Entities/Debug/physicsCube.pre`.

Hull and Mesh geometry come from the sibling render mesh through `CollisionCache`, a World member and
**THE asset→physics bridge**: it snapshots a container's collision geometry from the same `ISceneData`
one import serves, then derives hulls, BVHs and occluder sets per container|node and caches each.

`Col_*` meshes and nodes are collision proxies: they replace the same-named render mesh for physics
and are never rendered.

### Size: 64 bytes, `static_assert`ed

The component is inline in every physics entity (16-byte slots), so it holds only per-body state.
**The 64 bytes are full: a new member costs a whole 16-byte slot** (3 run-time flag bits are spare).

* ONE stored pose: `lastPos` / `lastRot` / `lastStep` / `shownAlpha` (see *The pose between two
  steps*). The pose before it lives in the entity pose.
* `buoyancyStep` holds the low 16 bits of the step count; the compare is modulo 65536. A body that
  was out of the loop for N steps with `N mod 65536` in 1..4 (0.006 % of the returns) gets one
  catch-up force of that many steps.
* The occluder triangles are NOT a member: they stay in `SpawnInfo::occluders`, read through
  `getPhysicsSpawnInfo` on the rare resume-from-disabled.
* The baked shape scale is NOT a member: `getPhysicsShapeScale(entity)` composes it from the parent
  chain (the jump raycast and the occluder re-bake use it).
* `onContact` is a plain function pointer `void(*)(Entity& self, Entity& other, bool begin)`, not an
  `oc::function` (32 bytes). Per-entity state comes from `self`.
* **The flags are two bytes, grouped by WHO WRITES them** — a bit-field write rewrites its whole
  byte. `uint8 _unused : 5` fills the spawn byte (2 + 1 + 5 bits), so the run-time bits start a new
  byte — **a new spawn bit must come out of `_unused`, so that the sum stays 8.**
  1. `bodyType` / `lockRotation`: spawn constants. **Never write them after `spawn()`**; other
     workers read them (`unpark`'s overlap probe).
  2. `enabled` / `suspended` / `buoyant` / `poseHeld` / `wet`: run-time, written by the entity's own job or
     by main outside the pass. (`enabled` is written only by `spawn()`; it sits in this byte so a
     later setter is safe.) **Known and deliberately left:** the `unpark` probe of ANOTHER worker reads
     `suspended` while the owner rewrites the byte for `buoyant` / `poseHeld`. The rewrite keeps
     the `suspended` bit, so the read is right on x86, but it is a data race by the letter of the
     standard (the same class as the probe's `schedTier` read).

### The body owns the pose

* Created at spawn from the entity's composed world transform. **Physics never reads the entity's
  position again**, and the world scale is baked into the shape.
* Dynamic bodies write the simulated pose back into the entity each update, interpolated between
  fixed steps (see *The pose between two steps*). Non-dynamic bodies stay put.
* **A `lockRotation` body writes back only its POSITION**, so `entity.rot` stays free for
  script-driven facing (player yaw).
* Gizmo-dragging or writing `self.pos` moves only the mesh.
* The static-mesh occluder is baked once at spawn, and re-baked at the body's pose on
  resume-from-disabled.

### The pose between two steps

Each update shows `mix(pose at step N−1, body pose at step N, alpha)` — built from STEP POSES only,
so a velocity written between two steps (player jump, unit steering, a queued `SetLinearVelocity`)
or a contact bounce never moves it. Two box3d reads (position, rotation) per dynamic body per update.

Only ONE pose is stored: `lastPos` / `lastRot`, the world body pose at step `lastStep` (low 16 bits).
The pose before it is carried by the ENTITY pose:

| Steps since `lastStep` | Shown pose |
|---|---|
| 1 | `mix(lastPos, body, alpha)` — `lastPos` is exactly step N−1. Then `lastPos` = body. |
| 0 | The entity shows `mix(prev, body, shownAlpha)`, so moving it toward the body by `(alpha − shownAlpha) / (1 − shownAlpha)` lands exactly on `mix(prev, body, alpha)`. |
| > 1 | A gap (SIM LOD throttle, park, resume): no step-N−1 pose, so ease from the shown pose toward the body over the rest of the step. |

`shownAlpha` (unorm16) is the alpha the last update wrote — per component, so a throttled entity
that skips frames still continues exactly. A `lockRotation` body skips the rotation half.

**REJECTED alternatives:**

* `prev` = the pose the entity SHOWS when the step arrives, mixed toward the body. Near the step
  rate a step arrives on almost every frame with a small alpha, so each frame covers only `alpha` of
  the gap that is left — uneven motion (at 25 fps / 20 Hz: 0.91, 0.64, 0.39, 0, 2.06 steps per
  frame). The table above uses the shown pose only BETWEEN steps and on a gap, never at a step.
* No stored pose: `body − velocity × (1 − alpha) / stepHz`. Fits 32 bytes, but a velocity written
  between two steps moves the shown pose at once, by up to `Δv / stepHz` — visible on rapid
  velocity changes.

`snapPose(entity, pos[, rot])` is the teleport contract (see Entity's CONTEXT): it writes the WORLD
pose into the entity at once (the rotation only when the body owns `entity.rot`) and sets `poseHeld`,
so the next update leaves the entity pose alone. It also makes the snap the stored step pose
(`shownAlpha` = 1), so later updates show the teleported body, and the next step mixes from the
snap. `PhysicsComponent::getShownPosition(entity)` is the entity's world position — read before the
entity pass (the player camera) it is the pose the mesh showed last frame.

### Suspend / park

| Call | Meaning |
|---|---|
| `suspendBody()` / `suspendPhysicsTree` | The entity was DISABLED (`EEntityFlag_Enabled`). `updateTree` stops reaching it, so the body would otherwise keep colliding invisibly. Drops the occluder too; the next update after re-enable re-adds and resyncs. |
| `park(disable)` | SIM LOD dormancy. Zero the velocities, then either DISABLE or merely sleep. |
| `unpark(entity, velocity)` | Set the linear velocity to `velocity` (a marching unit's walk from `GameUnitComponent::wakeVelocity` — full speed along its far heading, so it does not stand until its first throttled tick; zero for anything at rest, and a body parked inside a crowd may still hold a contact push-out), zero the angular velocity, and enable. **Skipped while `suspended`**: an Enabled-off subtree owns its own disable. **OVERLAP LIFT** first, for a DYNAMIC body: one 1 m `forEachInSphere` on the Entity layer; if any live (or same-pass-woken, by `schedTier`) dynamic body is within 1 m, this one is teleported 2 m up. Far-ticked units teleport through each other, so the front of a wave wakes stacked; landing on a body is fine, being pushed out of it explodes the stack. |

Both park calls ride the body-command queue, so **the entity pass never writes box3d.** See
[`Docs/Context/Entity/SimLod.md`](../Entity/SimLod.md).

### Buoyancy per component

`applyBuoyancy(steps)`, called from `update` OFF THE STEP FRAME where it can: box3d clears forces
every step and sums whatever lands before it, so the application goes on the first frame after a
step that does not step itself (`JobSystem::frameHasPhysicsStep` / `prevFrameHadPhysicsStep` pick
the frame) — the step frame is already the expensive one. Below the step rate every frame steps and
the step frame is the only choice. It runs while `buoyant` is set (the SIM LOD gate,
`buoyancyMaxTier`) and `buoyancyVolume > 0` (dynamic, non-sensor, density > 0; the exact volume
from box3d's mass at spawn).

> **FRAME-RATE INDEPENDENCE IS THE `steps` ARGUMENT, not the schedule.** That deferral is NOT one
> application per step: a step frame whose predecessor did not step is skipped, and near the step
> rate the pattern repeats (at 25 fps against the 20 Hz default, one step in four gets no force).
> `buoyancyStep` records the step the last application was read after, and the gap to the current
> step is what this one OWES. **One step consumes the queued force, so the owed count is its SCALE**
> and the impulse per second of sim time is the same at any frame rate. A gap over
> `c_maxBuoyancyCatchUpSteps` (4) means the component was out of the loop — spawned, parked,
> suspended, or tier-gated off — and starts fresh with no catch-up; `buoyancyStep` also tracks the
> step count while the gate is off, so turning it back on never fires a catch-up force.
>
> Scaling the drag term up would let EXPLICIT damping reverse the velocity, so the drag coefficient
> is capped at `mass / (fully submerged displaced mass × covered seconds)`. For a body near water
> density the cap sits far above the tweak and never binds; it binds only for a body far lighter
> than the water it displaces, where the unscaled step was already unstable.

* **`lockRotation` body** (units, the player): ONE probe at the AABB centre carrying the whole
  volume — a torque could not act, so the grid buys nothing — queued as one `ApplyForce`.
* **Free body**: the world AABB splits into 2×2×2 probes; each carries its share of the volume
  scaled by depth as an Archimedes force plus a drag against its point velocity; the sum is queued
  as ONE `ApplyForce` + ONE `ApplyTorque` about the centre of mass, so the off-centre probes still
  give righting torque and tumbling damping.

A whole body above the local surface (1 m margin) costs one sampler call either way.

**The body in the water is a DISTURBER** (`wet`, `disturbWater`): `applyBuoyancy` sets the `wet` bit (the bottom under
the surface, the top not sunk deeper than the body is tall), and while it is set `update` adds the body to the frame's
disturbers EVERY frame (`Renderer::addDisturber`: its world box, its velocity, the water at its middle) - the wake
field makes its waves and the smoke takes its velocity (The wake field in
[`Docs/Context/Procedural/Ocean.md`](../Procedural/Ocean.md)). One water sample and two box3d reads per wet body per
frame; a body on land pays nothing. The tier's buoyancy gate and an inactive water clear the bit. The edge dry -> wet
with a fall over 1.5 m/s adds a splash (`Renderer::addWaterSplash`).

## Contact and sensor events

Shapes opt in through `ContactEvents` or `Sensor`. `ContactEvent` carries `userDataA/B` (`Entity*`),
`begin`, `sensor` and `contactId` (**0 for sensor events, which have no manifold**).

Delivery: `dispatchContactEvents` → `World::handleContactEvent` → `PhysicsComponent::onContact` plus
the script's `OnPhysicsEvent` with the other entity, the begin/sensor bools and the contactId.

**Do not store the returned `ContactEvent` references** — the dispatch reads box3d's buffers with no
copy.
