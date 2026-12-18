module Entity;

import Core;
import Core.glm;
import Core.Transform;
import :Entity;
import Physics;
import RendererVK; // the water's disturbers (disturbWater)
import Spatial;
import Threading;

// Buoyancy catch-up bound: a bigger gap means the body was out of the loop and starts fresh (no catch-up).
constexpr uint32 c_maxBuoyancyCatchUpSteps = 4;

void PhysicsComponent::spawn(Entity& entity, const SpawnInfo& info, const Transform& base)
{
    enabled = info.enabled;
    bodyType = info.bodyType;
    lockRotation = info.lockRotation;
    lastStep = buoyancyStep = uint16(Globals::physics.getStepCount());

    // base is parent-local; the ancestor chain is already positioned.
    Transform world = base;
    for (const Entity* p = entity.parent; p; p = p->parent)
        world = composeTransform(Transform(p->pos, p->scale, p->rot), world);

    lastPos = world.pos;
    lastRot = world.quat;
    shownAlpha = 0xFFFF; // the entity shows the body pose

    PhysicsBodyDesc desc;
    desc.type = info.bodyType;
    desc.transform = world;
    desc.userData = &entity;
    desc.lockRotation = info.lockRotation;
    body = Globals::physics.createBody(desc, oc::span(&info.shape, 1));
    if (info.bodyType == EPhysicsBodyType::Dynamic && !info.shape.isSensor && info.shape.density > 0.0f && body.isValid())
        buoyancyVolume = body.getMass() / info.shape.density;

    if (info.bodyType == EPhysicsBodyType::Static && info.occluders)
        occluder = SpatialOccluder(Globals::occlusionBuffer.addOccluder(info.occluders, world));
}

void PhysicsComponent::destroy(Entity& entity, const SpawnInfo& info)
{
    body.destroy();
    occluder.reset();
}

void PhysicsComponent::suspendBody()
{
    if (!body.isValid() || suspended)
        return;
    // Queued, not direct: this runs in the parallel entity pass, which makes no box3d write (ray queries run beside it).
    Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::SetEnabled, glm::vec3(0.0f));
    suspended = true;
    occluder.reset(); // an invisible entity must not occlude either
}

void PhysicsComponent::park(bool disable)
{
    if (!body.isValid())
        return;
    Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::SetLinearVelocity, glm::vec3(0.0f));
    Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::SetAngularVelocity, glm::vec3(0.0f));
    Globals::physics.queueBodyCommand(body,
        disable ? PhysicsWorld::EBodyCommand::SetEnabled : PhysicsWorld::EBodyCommand::SetAwake, glm::vec3(0.0f));
}

void PhysicsComponent::unpark(Entity& entity, const glm::vec3& velocity)
{
    if (!body.isValid() || suspended)
        return;
    Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::SetLinearVelocity, velocity);
    Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::SetAngularVelocity, glm::vec3(0.0f));
    // Overlap lift: a far-ticked body may wake inside another dynamic one; lift it 2 m so it lands on top.
    if (bodyType == EPhysicsBodyType::Dynamic)
    {
        const glm::vec3 pos = body.getPosition();
        bool occupied = false;
        Globals::spatialIndex.forEachInSphere(glm::dvec3(pos), 1.0f, SpatialLayer_Entity, [&](uint64 user)
        {
            Entity* other = reinterpret_cast<Entity*>(user);
            const PhysicsComponent* opc = other != &entity ? getComponent<PhysicsComponent>(other) : nullptr;
            occupied |= opc && opc->bodyType == EPhysicsBodyType::Dynamic && opc->body.isValid() && !opc->suspended
                && (opc->body.isEnabled() || other->schedTier != 3)
                && glm::distance(opc->body.getPosition(), pos) < 1.0f;
        });
        if (occupied)
        {
            const glm::vec3 lifted = pos + glm::vec3(0.0f, 2.0f, 0.0f);
            Globals::physics.teleportBody(body, lifted, body.getRotation());
            snapPose(entity, lifted);
        }
    }
    Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::SetEnabled, glm::vec3(1.0f));
}

void PhysicsComponent::applyBuoyancy(uint32 steps)
{
    const PhysicsWorld& physics = Globals::physics;
    glm::vec3 lo, hi;
    body.getAABB(lo, hi);
    // Early out: above the surface (1 m margin for the wave slope).
    const float waterAtCenter = physics.sampleWaterHeight((lo.x + hi.x) * 0.5f, (lo.z + hi.z) * 0.5f);
    // In the water (`wet`): a body coming down into it makes one splash at this edge.
    const bool nowWet = lo.y < waterAtCenter && 2.0f * hi.y - lo.y + 0.5f > waterAtCenter;
    if (nowWet && !wet)
    {
        const float fall = -body.getLinearVelocity().y;
        if (fall > 1.5f)
        {
            const float radius = 0.5f * glm::min(hi.x - lo.x, hi.z - lo.z);
            Globals::rendererVK.addWaterSplash(glm::vec3((lo.x + hi.x) * 0.5f, waterAtCenter, (lo.z + hi.z) * 0.5f), 1.5f * radius,
                glm::min(0.06f * fall, 0.6f) * glm::min(hi.y - lo.y, 2.0f));
        }
    }
    wet = nowWet;
    if (lo.y > waterAtCenter + 1.0f)
        return;

    // One step consumes the queued force, so the owed steps are its scale.
    const float scale = float(steps);
    const float coveredSec = scale / float(physics.getStepHz());
    const float waterDensity = physics.getWaterDensity();
    const glm::vec3 gravity = physics.getGravity();
    // Explicit drag, capped so it cannot reverse the velocity over the covered time.
    const float drag = glm::min(physics.getWaterLinearDrag(),
        body.getMass() / glm::max(waterDensity * buoyancyVolume * coveredSec, 1e-6f));

    if (lockRotation)
    {
        // A locked body has no torque: one probe at the centre carries the whole volume.
        const glm::vec3 probe = (lo + hi) * 0.5f;
        const float submerged = glm::clamp((waterAtCenter - probe.y) / glm::max(hi.y - lo.y, 0.01f) + 0.5f, 0.0f, 1.0f);
        if (submerged <= 0.0f)
            return;
        const float displacedMass = waterDensity * buoyancyVolume * submerged;
        glm::vec3 force = -gravity * displacedMass;
        force -= body.getLinearVelocity() * (displacedMass * drag);
        Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::ApplyForce, force * scale);
        return;
    }

    // 2x2x2 probes: off-centre forces give righting torque and tumbling damping.
    const float cellVolume = buoyancyVolume * (1.0f / 8.0f);
    const float cellHeight = glm::max((hi.y - lo.y) * 0.5f, 0.01f);
    const glm::vec3 centerOfMass = body.getCenterOfMass();
    glm::vec3 force(0.0f), torque(0.0f);
    for (uint32 i = 0; i < 8; ++i)
    {
        const glm::vec3 probe = glm::mix(lo, hi,
            glm::vec3(0.25f) + 0.5f * glm::vec3(float(i & 1u), float((i >> 1) & 1u), float((i >> 2) & 1u)));
        const float waterY = physics.sampleWaterHeight(probe.x, probe.z);
        const float submerged = glm::clamp((waterY - probe.y) / cellHeight + 0.5f, 0.0f, 1.0f);
        if (submerged <= 0.0f)
            continue;
        const float displacedMass = waterDensity * cellVolume * submerged;
        glm::vec3 probeForce = -gravity * displacedMass;
        probeForce -= body.getPointVelocity(probe) * (displacedMass * drag);
        force += probeForce;
        torque += glm::cross(probe - centerOfMass, probeForce);
    }
    if (force == glm::vec3(0.0f))
        return;
    Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::ApplyForce, force * scale);
    Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::ApplyTorque, torque * scale);
}

// Water disturber while `wet`: the body's box and velocity, the surface at its middle. No depression.
void PhysicsComponent::disturbWater() const
{
    glm::vec3 lo, hi;
    body.getAABB(lo, hi);
    const glm::vec3 centre = (lo + hi) * 0.5f, half = (hi - lo) * 0.5f;
    const float water = Globals::physics.sampleWaterHeight(centre.x, centre.z);
    if (!(water > lo.y))
        return;
    const float foot = glm::min(half.x, half.z);
    Globals::rendererVK.addDisturber(RendererVKLayout::Disturber{ .centre = centre, .halfExtents = half,
        .cornerRadius = lockRotation ? foot : 0.25f * foot, .velocity = body.getLinearVelocity(), .waterSurface = water,
        .wake = lockRotation ? 0.4f : 1.0f });
}

void PhysicsComponent::update(Entity& entity, const Transform& parentWorld)
{
    if (!body.isValid())
        return;

    if (suspended)
    {
        Globals::physics.queueBodyCommand(body, PhysicsWorld::EBodyCommand::SetEnabled, glm::vec3(1.0f)); // queued: see suspendBody
        suspended = false;
        // Re-bake the occluder at the body's pose, with the scale spawn() baked into the shape.
        const SpawnInfo* info = bodyType == EPhysicsBodyType::Static ? getPhysicsSpawnInfo(&entity) : nullptr;
        if (info && info->occluders)
            occluder = SpatialOccluder(Globals::occlusionBuffer.addOccluder(info->occluders,
                Transform(body.getPosition(), parentWorld.scale * entity.scale, body.getRotation())));
    }

    if (!enabled)
        return;

    if (bodyType == EPhysicsBodyType::Dynamic)
    {
        const uint16 stepCount = uint16(Globals::physics.getStepCount());
        if (poseHeld)
            poseHeld = false; // a snap wrote the entity pose; the body has not moved yet
        else
        {
            // Pose between two steps: mix(previous step pose, body pose, alpha), from stored step poses only.
            const float alpha = Globals::physics.getInterpolationAlpha();
            const uint16 steps = uint16(stepCount - lastStep);
            const glm::vec3 bodyPos = body.getPosition();
            const glm::quat bodyRot = lockRotation ? lastRot : body.getRotation();
            glm::vec3 pos;
            glm::quat rot = bodyRot;
            if (steps == 1)
            {
                pos = glm::mix(lastPos, bodyPos, alpha);
                if (!lockRotation)
                    rot = glm::slerp(lastRot, bodyRot, alpha);
            }
            else
            {
                const Transform shown = composeTransform(parentWorld, Transform(entity.pos, entity.scale, entity.rot));
                const float from = steps == 0 ? float(shownAlpha) * (1.0f / 65535.0f) : 0.0f;
                const float t = from < 1.0f ? glm::clamp((alpha - from) / (1.0f - from), 0.0f, 1.0f) : 1.0f;
                pos = glm::mix(shown.pos, bodyPos, t);
                if (!lockRotation)
                    rot = glm::slerp(shown.quat, bodyRot, t);
            }
            if (steps != 0)
            {
                lastPos = bodyPos;
                lastRot = bodyRot;
                lastStep = stepCount;
            }
            shownAlpha = uint16(alpha * 65535.0f + 0.5f);

            const Transform local = parentWorld.inverse() * Transform(pos, parentWorld.scale * entity.scale, rot);
            entity.pos = local.pos;
            if (!lockRotation)
                entity.rot = local.quat; // locked bodies never own entity.rot: it stays free for script facing
        }

        // Buoyancy: the application carries the steps it owes, so the sim-time impulse is frame-rate independent.
        if (buoyancyVolume > 0.0f)
        {
            const uint16 owed = uint16(stepCount - buoyancyStep);
            if (!buoyant || owed > c_maxBuoyancyCatchUpSteps)
            {
                buoyancyStep = stepCount;
                wet = wet && buoyant;
            }
            else if (owed != 0
                && (!Globals::jobSystem.frameHasPhysicsStep() || Globals::jobSystem.prevFrameHadPhysicsStep()))
            {
                buoyancyStep = stepCount;
                if (Globals::physics.isWaterActive()) // once per step: it calls the ocean
                    applyBuoyancy(owed);
                else
                    wet = false;
            }
            if (wet)
                disturbWater();
        }
    }
}

static Transform parentWorldOf(const Entity& entity)
{
    Transform world;
    for (const Entity* p = entity.getParent(); p; p = p->getParent())
        world = composeTransform(Transform(p->pos, p->scale, p->rot), world);
    return world;
}

void PhysicsComponent::snapPose(Entity& entity, const glm::vec3& pos, const glm::quat& rot)
{
    const Transform parentWorld = parentWorldOf(entity);
    const Transform local = parentWorld.inverse() * Transform(pos, parentWorld.scale * entity.scale, rot);
    entity.pos = local.pos;
    if (!lockRotation)
    {
        entity.rot = local.quat;
        lastRot = rot;
    }
    holdPose(pos);
}

void PhysicsComponent::snapPose(Entity& entity, const glm::vec3& pos)
{
    const Transform parentWorld = parentWorldOf(entity);
    entity.pos = (parentWorld.inverse() * Transform(pos, parentWorld.scale * entity.scale, glm::quat(1.0f, 0.0f, 0.0f, 0.0f))).pos;
    holdPose(pos);
}

void PhysicsComponent::holdPose(const glm::vec3& pos)
{
    // The next step mixes from this snap pose.
    lastPos = pos;
    lastStep = uint16(Globals::physics.getStepCount());
    shownAlpha = 0xFFFF;
    poseHeld = true;
}

glm::vec3 PhysicsComponent::getShownPosition(const Entity& entity)
{
    return composeTransform(parentWorldOf(entity), Transform(entity.pos, entity.scale, entity.rot)).pos;
}

void suspendPhysicsTree(Entity& entity, SceneComponent* sc)
{
    if (PhysicsComponent* pc = getComponent<PhysicsComponent>(&entity))
        pc->suspendBody();
    if (sc)
        for (const EntityPtr& child : sc->children)
            suspendPhysicsTree(*child, getComponent<SceneComponent>(child));
}

const PhysicsComponent::SpawnInfo* getPhysicsSpawnInfo(const Entity* entity)
{
    return getSpawnInfo<PhysicsComponent>(entity);
}

float getPhysicsShapeScale(const Entity* entity)
{
    float scale = 1.0f;
    for (const Entity* e = entity; e; e = e->getParent())
        scale *= e->scale;
    return scale;
}

void writePhysicsSpawnInfo(const PhysicsComponent::SpawnInfo& info, AssetNode& out)
{
    switch (info.bodyType)
    {
    case EPhysicsBodyType::Static:    out.set("Body", "Static");    break;
    case EPhysicsBodyType::Kinematic: out.set("Body", "Kinematic"); break;
    case EPhysicsBodyType::Dynamic:   out.set("Body", "Dynamic");   break;
    }
    const PhysicsShape& shape = info.shape;
    const PhysicsShape defaults;
    switch (shape.type)
    {
    case EPhysicsShapeType::Box:
        out.set("Shape", "Box");
        out.set("HalfExtents", shape.halfExtents);
        break;
    case EPhysicsShapeType::Sphere:
        out.set("Shape", "Sphere");
        out.set("Radius", shape.radius);
        break;
    case EPhysicsShapeType::Capsule:
        out.set("Shape", "Capsule");
        out.set("Radius", shape.radius);
        out.set("HalfHeight", shape.halfHeight);
        break;
    case EPhysicsShapeType::Hull:
        out.set("Shape", "Hull"); // point cloud re-derived from the render mesh on load
        if (shape.maxHullVertices != defaults.maxHullVertices)
            out.addChild("MaxHullVertices").values.emplace_back(oc::to_string(shape.maxHullVertices));
        break;
    case EPhysicsShapeType::Mesh:
        out.set("Shape", "Mesh"); // BVH re-derived from the render mesh on load
        break;
    }
    if (info.lockRotation)   out.set("LockRotation", info.lockRotation);
    if (shape.isSensor)      out.set("Sensor", shape.isSensor);
    if (shape.contactEvents) out.set("ContactEvents", shape.contactEvents);
    if (shape.offset != defaults.offset)           out.set("Offset", shape.offset);
    if (shape.density != defaults.density)         out.set("Density", shape.density);
    if (shape.friction != defaults.friction)       out.set("Friction", shape.friction);
    if (shape.restitution != defaults.restitution) out.set("Restitution", shape.restitution);
    if (!info.layer.empty())                       out.set("Layer", info.layer);
    if (!info.collidesWith.empty())                out.addChild("CollidesWith").values = info.collidesWith;
    if (shape.groupIndex != 0)                     out.addChild("Group").values.emplace_back(oc::to_string(shape.groupIndex));
    if (!info.enabled)                             out.set("Enabled", info.enabled);
}
