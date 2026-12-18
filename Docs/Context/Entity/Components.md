# The components: the table, the bone-model animators, Light

> Part of the Entity documentation ([`Docs/Context/Entity/CONTEXT.md`](CONTEXT.md)) — read that first.

Which component does what and where it is documented, plus the components that are documented here: the rigid-part bone
models (`HumanoidAnimatorComponent` = the walk of CubeGuy and of every game unit; the parked `SceneAnimatorComponent`) and
`LightComponent`. To ADD a component type, use the checklist in [CONTEXT.md](CONTEXT.md).

**Code:** `Code/Entity/Private/Components/` — `HumanoidAnimatorComponent`, `SceneAnimatorComponent`, `Code/Entity/Private/Components/BoneModel.ixx`,
`LightComponent`; `Code/Animation/Private/BoneMath.ixx`.

**See also:** [GameComponents.md](GameComponents.md) — the unit, structure and projectile components.

## The component table

| Component | Notes |
|---|---|
| `SceneComponent` | Children. The list is mutated through `addChild` / `removeChild` / `replaceChild` / `adoptChildren` (plain mutators: the one place to hook a future "children changed"); `spawn` appends directly. |
| `RenderComponent` | RenderNode + local transform, static or skinned, plus `Color`. `place` sets the node transform; the spatial refresh and the culled submit are `Entity::updateSelf`'s (see CullMode in [UpdatePass.md](UpdatePass.md)). |
| `AnimatorComponent` | AnimationPlayer + AnimStateMachine from `.apl`; gameplay through `stateMachine.setFloat/Bool/Trigger`, clip events through `onEvent`. Skinned meshes only. See [Animation](../Animation/CONTEXT.md). |
| `HumanoidAnimatorComponent` | A rigid-part bone model with the BARE-MINIMUM animation: four limbs about local Z, nothing else (CubeGuy, every game unit). Below. |
| `SceneAnimatorComponent` | **PARKED — no component id, no type bit, unknown to the Entity class.** The same bone model with general procedural animation (layers / tracks). Kept compiling; below. |
| `ScriptComponent` | See [`Docs/Context/Script/CONTEXT.md`](../Script/CONTEXT.md). |
| `PhysicsComponent` | See [`Docs/Context/Physics/PhysicsComponent.md`](../Physics/PhysicsComponent.md). |
| `AudioComponent` | See [`Docs/Context/Audio/CONTEXT.md`](../Audio/CONTEXT.md). |
| `ParticleComponent` | See [`Docs/Context/Particle/CONTEXT.md`](../Particle/CONTEXT.md). |
| `ForceComponent` | See [`Docs/Context/Force/CONTEXT.md`](../Force/CONTEXT.md). |
| `LightComponent` | Below. |
| `NetworkComponent` | Multiplayer ([Multiplayer.md](Multiplayer.md)). |
| Game components (9/10/11, and `GameWalkerComponent` 13) | [GameComponents.md](GameComponents.md). |

## Bone models

A rigid-part model INSIDE ONE ENTITY. It shares nothing with `AnimatorComponent` — no skeleton, no clips, no
`.apl`, no string parameters, no keys, no sampled pose.

**A BONE is what an entity with only a transform and a RenderComponent would be, minus the entity**: a
`nodeLocal` transform and a `RenderNode` in the component's `bones` — an `oc::small_vector<Bone, 6>`, so up to 6
bones sit INSIDE the component, in the entity's own allocation (no allocation per spawn, and the visit stays in the
entity's memory); more bones spill to the heap. No entity allocation, no spatial entry, no visit, no child list,
no name — CubeGuy is 1 entity, not 7 (a unit: 2, not 8). A bone with no `Component Render` is a pure joint.

### The shared code — with NO overhead

Everything shared is an inline function, a template, or a plain struct; **there is no virtual call, no function
pointer and no base-class dispatch**, so each animator compiles its own copy.

* **`Animation:BoneMath`** (Animation library, Core-only — pure numerics): `polyTrig`, `polyTrig4` (SSE),
  `phaseTrig`, `phaseSin`, and `ParentCompose` — `composeTransform(parent, local)` for many locals under one
  parent, the parent prepared once. The `Transform` layout static_asserts live there (32 bytes:
  `(pos.xyz, scale)` + `quat (x, y, z, w)`, two SSE registers).
* **`Entity:BoneModel`** (it needs `RenderNode`, so it cannot be in Animation): `BoneModelRig` (the authored bones:
  name, parent, bind, the render recipe — a plain `RenderComponent::SpawnInfo` from `World::buildRenderSpawnInfo`,
  static nodes only — and `flat`; `HumanoidRig` and `SceneAnimRig` DERIVE from it) and the templates over the
  component's own bone type: `spawnBoneNodes`, `placeFlatBones`, `submitBones`, `addBoneRestBounds`.
  `World::appendSceneAnimBones` parses `Bone` blocks into a `BoneModelRig` for both.
* **NOT shared, on purpose: the per-instance state.** Each component holds its own plain fields
  (`drivenDistance` / `drivenDelta` / `lastPos` / `hasLastPos` for the distance source, `placedWorld` /
  `placeDirty` for the compose-again test, `atRest`) and its own copy of `feed` and the private `beginTick`.

### The rules both follow

* **MINIMUM MUTATION.** A tick that does not change the pose writes no bone.
* **`place(renderBatch, world, passMask)`** is the placement tail of `Entity::updateSelf` (every visit, frozen or
  not, right after the entity's own render submit): when NEITHER a bone changed (`placeDirty`) NOR the entity's
  world transform (`placedWorld`), it composes nothing and only submits the nodes (`submitBones` into the entity
  pass job's `RenderBatch`: no instance claim per bone); else, on a FLAT rig, ONE compose per bone (`world` ×
  `nodeLocal`) + `setTransform`. `passMask` 0 = culled: nothing is submitted.
* **The walk drives itself**: a SELF-driven animator measures the planar (XZ) distance its OWN entity moved since
  the last tick, so no script or gameplay code sets a speed. It runs AFTER `PhysicsComponent::update` in
  `updateSelf`, so the distance has this frame's pose. The distance is in the parent's space — **an animator on a
  child that only moves with its parent sees no distance.**
* **A MODEL CHILD is driven by its parent**: `feed(metres, deltaSeconds)` (a parent → child write, before the
  child's visit) switches the animator to driven mode — it stops measuring itself, and on its own visit it consumes
  and zeroes the fed distance AND the fed delta. `GameUnitComponent::tickModel` is the user.
* **SIM LOD.** A driven animator ticks ONLY on a frame with a feed, with the PARENT's delta (catch-up included).
  This is load-bearing: the model child is covered by the unit's RootOnly entry, has no entry of its own, and the
  World therefore hands it the full frame delta every frame (`alwaysVisited`) — its own delta is not a schedule. A
  SELF-driven animator (an entity with its own entry) is a following sim kind under "Game/Sim LOD/Follows/
  Animators", like `AnimatorComponent`.
* **`Stride` / `FullSpeed` are in the animator entity's LOCAL units** (the distance is divided by `entity.scale`),
  so one model prefab keeps its gait at every reference-site `Scale` — CubeGuy at 0.25 walks `Stride 6` = 1.5 m per
  cycle, the Titan's at 1.4 walks 8.4 m.
* **CULLING is the entity's.** The bones ride the entity's pass mask. `CullMode RootOnly` measures them into the
  template's tree bounds (`addRestBounds` from `gatherTreeCullBounds`; the REST pose, a swing is not added) and
  gives the entry the Render layer. **A bone model on a `PerEntity` entity with no RenderComponent of its own has a
  point entry on the Entity layer only: it is never culled and Render-layer gameplay queries do not find it —
  author `RootOnly`, or put it under a RootOnly root** (the unit prefabs).
* `GameUnitComponent`'s `tintSubtree` colours the bones too (it reads `bones` + the rig's render recipes).
* **Not headless** (render nodes), and **no script surface** — nothing registers bit 12 with the DSL bindings, so
  no script can require it and `syncScriptData` needs no slot branch for it.
* **The recipe IS the serialization**: the SpawnInfo keeps the authored `AssetNode`, so a save never bakes a live
  pose — and **the bones are not editable in the Entity Editor** (they are not entities). Edit the `.pre` text.

## `HumanoidAnimatorComponent` (ID 12)

**THE BARE-MINIMUM ANIMATOR, for exactly one setup (CubeGuy): four limb bones that swing about their local Z,
driven by the distance moved — and nothing else, on purpose.** No layers, no tracks, no gameplay weight override.

### Authoring

```
Component HumanoidAnimator
    Stride / FullSpeed                        the entity's LOCAL units (defaults 6 / 4)
    Fade <sec>    LegAngle / ArmAngle <deg>   at most 90
    LeftLeg / RightLeg / LeftArm / RightArm   bone names, default = the key
    Enabled true|false
    Bone <name>                               Position / Rotation / Scale like an entity;
        Component Render ...                  optional; nested `Bone`s are its children (refused here: flat only)
```

Demo: `Entities/Debug/CubeGuy.pre` — the body of every game unit.

### How it works

* **`HumanoidRig::configure` checks the setup ONCE**, at template build: flat rig, the four bones exist and are
  distinct, identity bind rotation, and a limb `Component Render` with NO local transform — **the limb mesh's
  origin must BE the pivot** (baseshapes' `Limb3`, not `Pillar3` with a `Position` offset). **A setup that does not
  fit is a warning and NO component** (`World::buildHumanoidAnimatorSpawnInfo` returns null — the model is absent,
  which is hard to miss). **So `update` has no check and no loop over data.**
* **At rest = no work.** `update` returns right after `beginTick` when the distance is 0 and `walkWeight` is 0 —
  before the division and the fade. It reports the rest pose in its `atRest` field; `GameUnitComponent::tickModel`
  then stops feeding a standing unit (`m_modelResting`: it returns at its top, before the model child is
  touched), so a driven model of an idle unit costs nothing. A distance > 0 starts it again. Past that test the
  pose ALWAYS changes (moving, or fading out), so there is no second early-out.
* **The tick:** one weight, one phase (`walkPhase` / `walkWeight` are the whole state), one `BoneMath::phaseSin` —
  the sine alone and with NO branch (`phaseTrig`'s quadrant switch depends on the data, and a crowd's phases are
  random, so it mispredicts) — then **the four limbs as ONE SSE pass** (`polyTrig4`) over the rig's `halfAngle`
  lanes. A Z rotation is the quaternion `(0, 0, sin h, cos h)`: no product, no axis multiply. The limbs differ only
  in the SIGN of their half angle (+leg, −leg, −arm, +arm), and the polynomial carries it (sin is odd, cos is
  even). The half angle is clamped to 45° (a 90° swing), where the un-normalized polynomial is within 3e-7, so
  there is no `rsqrt`.
* **ROTATION ONLY.** A `RenderNode` turns a mesh about the MESH origin, so a mesh that hangs off its bone by a
  render offset has to swing on an arc — a position write per limb per tick. With the origin at the pivot the node
  position never changes: the tick's whole output is an unpack, four shuffles and **four quaternion stores** into
  `nodeLocal.quat`; `pos` and `scale` keep what spawn set from the bind. That is why `configure` refuses a render
  offset.
* **Lane i IS bone i:** `configure` REORDERS the rig's bones so the limbs are bones 0..3 in `Limb` order (LeftLeg,
  RightLeg, LeftArm, RightArm); the rest follow in authored order. No index table — and the bone order is NOT the
  `.pre` order (CubeGuy: limbs, then Head, Body).
* **`Bone` is `{ nodeLocal, node }`** — no separate pose: the tick writes `nodeLocal` directly and `place()`
  (always the flat SSE path) reads nothing else.

## `SceneAnimatorComponent` — PARKED (no ID)

> **Nothing uses it, so it holds NO component id and NO type bit, and the Entity class does not know it**: no
> create / destroy case, no `update` / `place` call in `updateSelf`, no RootOnly bounds, no prefab write, no Entity
> Editor pass-through, no natvis entry, no SIM LOD kind, and `GameUnitComponent` (tint, `tickModel`) handles the
> Humanoid only. A `.pre` that authors `Component SceneAnimator` gets a warning and no component. **The code is
> kept compiling so it does not rot** (`Code/Entity/Public/Component.ixx` still imports the partition;
> `World::buildSceneAnimatorSpawnInfo` still exists, with no caller). To bring it back: an `EComponentID` + `getId()`, the
> `Code/Entity/Public/Component.ixx` table entries, the `Code/Entity/Private/Entity.cpp` create / destroy cases and the `update` / `place` / `addRestBounds` calls,
> `World::buildTemplate`'s `SceneAnimator` branch, `Code/Entity/Private/Prefab.cpp`, the Entity Editor pass-through, the natvis entry (`Code/Entity/Entity.natvis`),
> GameUnitComponent's `tintSubtree` + `tickModel`, and the SIM LOD kind (the [CONTEXT.md](CONTEXT.md) checklist applies).

What it is: the bone model with GENERAL closed-form animation. Shared per template in `SceneAnimRig` (`layers`,
`tracks`, `parts`, `SwingBatch`es); per instance one phase + one weight per layer:

```
value = layerWeight * amplitude * sin(2 pi * (harmonic * layerPhase + trackPhase))
```

A **stride** layer advances its phase by the distance moved and takes its weight from the speed; a **timed** layer
runs at a fixed rate and weight. A track is a rotation about a fixed bone-local axis around the bind, or a
translation along a fixed offset; `harmonic` is 1 or 2. Bones may nest (parent before child). Its bones also keep a
`local` pose besides `nodeLocal`.

Authoring (angles in degrees, phases in 0..1 cycles):

```
Component SceneAnimator
    Bone <name> ...                           as in HumanoidAnimator, nesting allowed
    Layer <name>
        Stride <m per cycle>  FullSpeed <m/s>     stride layer: phase by distance, weight by speed
        Duration <sec per cycle>  Weight <0..1>   timed layer (no Stride)
        Fade <sec>    Axis x y z                  the layer's default swing axis, bone-local
        Walk                                      preset: LegAngle / ArmAngle / LeftLeg / RightLeg /
                                                  LeftArm / RightArm / BobBone / BobHeight
        Swing <bone> <angleDeg> [phase] [harmonic 1|2]     child Axis
        Bob <bone> <height> [phase] [harmonic 1|2]         child Direction
```

The equivalent `Layer Walk` block for CubeGuy is the comment at the top of `Entities/Debug/CubeGuy.pre`.

## `LightComponent` (ID 7)

A **LIST** of lights. `Component Light` with `Light Point/Spot/Area/Beam` children: `Color` /
`Intensity` / `Range`, entity-space `Offset` / `Direction`, `Enabled`, plus `ConeAngle` /
`EdgeSoftness` (Spot), `Width` / `Height` / `Rotation` (Area), `Radius` / `Length` (Beam: a line of light centred on the
entity, see Beam lights in [`Docs/Context/RendererVK/Lighting.md`](../RendererVK/Lighting.md)). A light inside a GLOWING piece
(the cannon shell's) is not shadowed by it: an emissive tint is out of ray tracing (Emissive in
[RendererVK Scene.md](../RendererVK/Scene.md)). Component `Debug true` plus the "Editor/Light debug geometry" tweak draw
wireframes. Demo: `Entities/Debug/lightRig.pre`.

**Lights are PER-FRAME RECORDS**: `update` calls `renderer.addLightInfo` per enabled light (lock-free,
rides the parallel pass), and spawn/destroy own nothing. Not frozen-gated — placement, not simulation.
**Range and size are WORLD units, not scaled by the entity.**

> **`Direction` always means where the light POINTS.** The component reconciles the renderer's
> encoding (`LightFrame`): area lights encode a height-axis plus roll, and `BeamLight` stores FULL
> length while the renderer halves it. **Do not "fix" either side alone.**

Script surface: a `Light` DSL struct plus the writable `self.light.lights` sequence and
`self.light.count`. The ABI is only `entityGetLightComponent` / `lightGetCount` / `lightGetAt` /
`lightSetAt`, and `lightSetAt` clamps and normalizes host-side.
