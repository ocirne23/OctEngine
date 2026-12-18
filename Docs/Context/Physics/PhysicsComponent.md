# `PhysicsComponent`: pose, park, buoyancy, contacts

> Part of the Physics documentation ([`Docs/Context/Physics/CONTEXT.md`](CONTEXT.md)) — read that first. The component itself
> lives in the Entity library.

`Component Physics` of a prefab: its authoring keys, why the body owns the pose, how the shown pose is interpolated between
two fixed steps, the teleport snap, suspend / park / unpark (SIM LOD), the per-component buoyancy and water splashes, and how
contact and sensor events reach a component and a script.

**Code:** `Code/Entity/Private/Components/PhysicsComponent.ixx` + `Code/Entity/Private/Components/PhysicsComponent.cpp`, `Code/Entity/Private/CollisionCache.cpp` (hulls,
meshes and occluders from assets).

**See also:**

* [Entity SimLod.md](../Entity/SimLod.md) — when a body is parked and woken, the buoyancy gate.
* [Entity Multiplayer.md](../Entity/Multiplayer.md) — the teleport contract, network corrections.

## Authoring

`Component Physics` in a `.pre`: `Body` Static/Kinematic/Dynamic, `Shape` Box/Sphere/Capsule/Hull/Mesh,
`HalfExtents` / `Radius` / `HalfHeight` / `Density` / `Friction` / `Restitution` /
`MaxHullVertices` / `Sensor` / `ContactEvents` / `LockRotation`, plus `Layer` / `CollidesWith` /
`Group` (see Layers in [CONTEXT.md](CONTEXT.md)). Demo: `Entities/Debug/physicsCube.pre`.

Hull and Mesh geometry come from the sibling render mesh through `CollisionCache`, a World member and
**THE asset→physics bridge**: it snapshots a container's collision geometry from the same `ISceneData`
one import serves, then derives hulls, BVHs and occluder sets per container|node and caches each.

`Col_*` meshes and nodes are collision proxies: they replace the same-named render mesh for physics
and are never rendered.

## Size: 64 bytes, `static_assert`ed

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

## The body owns the pose

* Created at spawn from the entity's composed world transform. **Physics never reads the entity's
  position again**, and the world scale is baked into the shape.
* Dynamic bodies write the simulated pose back into the entity each update, interpolated between
  fixed steps (see *The pose between two steps*). Non-dynamic bodies stay put.
* **A `lockRotation` body writes back only its POSITION**, so `entity.rot` stays free for
  script-driven facing (player yaw).
* Gizmo-dragging or writing `self.pos` moves only the mesh.
* The static-mesh occluder is baked once at spawn, and re-baked at the body's pose on
  resume-from-disabled.

## The pose between two steps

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

### `snapPose` and `getShownPosition`

`snapPose(entity, pos[, rot])` is the teleport contract (see [Entity Multiplayer.md](../Entity/Multiplayer.md)): it writes the
WORLD pose into the entity at once (the rotation only when the body owns `entity.rot`) and sets `poseHeld`,
so the next update leaves the entity pose alone. It also makes the snap the stored step pose
(`shownAlpha` = 1), so later updates show the teleported body, and the next step mixes from the
snap.

`PhysicsComponent::getShownPosition(entity)` is the entity's world position — read before the
entity pass (the player camera) it is the pose the mesh showed last frame.

## Suspend / park

| Call | Meaning |
|---|---|
| `suspendBody()` / `suspendPhysicsTree` | The entity was DISABLED (`EEntityFlag_Enabled`). `updateTree` stops reaching it, so the body would otherwise keep colliding invisibly. Drops the occluder too; the next update after re-enable re-adds and resyncs. Both the disable and the re-enable are QUEUED commands (`SetEnabled`), not direct writes: they run in the parallel pass, which makes no box3d write (ray queries run beside it, Physics CONTEXT.md). |
| `park(disable)` | SIM LOD dormancy. Zero the velocities, then either DISABLE or merely sleep. |
| `unpark(entity, velocity)` | Set the linear velocity to `velocity` (a marching unit's walk from `GameUnitComponent::wakeVelocity` — full speed along its far heading, so it does not stand until its first throttled tick; zero for anything at rest, and a body parked inside a crowd may still hold a contact push-out), zero the angular velocity, and enable. **Skipped while `suspended`**: an Enabled-off subtree owns its own disable. |

**OVERLAP LIFT** comes first in `unpark`, for a DYNAMIC body: one 1 m `forEachInSphere` on the Entity layer; if any
live (or same-pass-woken, by `schedTier`) dynamic body is within 1 m, this one is teleported 2 m up. Far-ticked units teleport
through each other, so the front of a wave wakes stacked; landing on a body is fine, being pushed out of it explodes the stack.

Both park calls ride the body-command queue, so **the entity pass never writes box3d.** See
[`Docs/Context/Entity/SimLod.md`](../Entity/SimLod.md).

## Buoyancy per component

The water sampler, the tweaks and the global gate are the world's: Buoyancy in [CONTEXT.md](CONTEXT.md).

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

### The body in the water is a disturber

`wet`, `disturbWater`: `applyBuoyancy` sets the `wet` bit (the bottom under
the surface, the top not sunk deeper than the body is tall), and while it is set `update` adds the body to the frame's
disturbers EVERY frame (`Renderer::addDisturber`: its world box, its velocity, the water at its middle) - the wake
field makes its waves and the smoke takes its velocity (the wake field:
[`Docs/Context/Procedural/OceanWake.md`](../Procedural/OceanWake.md)). One water sample and two box3d reads per wet body per
frame; a body on land pays nothing. The tier's buoyancy gate and an inactive water clear the bit. The edge dry -> wet
with a fall over 1.5 m/s adds a splash (`Renderer::addWaterSplash`).

## Contact and sensor events

Shapes opt in through `ContactEvents` or `Sensor`. `ContactEvent` carries `userDataA/B` (`Entity*`),
`begin`, `sensor` and `contactId` (**0 for sensor events, which have no manifold**).

Delivery: `dispatchContactEvents` → `World::handleContactEvent` → `PhysicsComponent::onContact` plus
the script's `OnPhysicsEvent` with the other entity, the begin/sensor bools and the contactId.

**Do not store the returned `ContactEvent` references** — the dispatch reads box3d's buffers with no
copy.
