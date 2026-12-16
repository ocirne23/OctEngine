module Entity;

import Core;
import Core.Log;
import Core.glm;
import Core.Transform;
import Physics;

static float quatAngleDeg(const glm::quat& a, const glm::quat& b)
{
    const float d = glm::min(1.0f, glm::abs(glm::dot(a, b)));
    return glm::degrees(2.0f * glm::acos(d));
}

void NetworkComponent::spawn(Entity& entity, const SpawnInfo& info, const Transform& base)
{
    // Allocated before registering: the registration path already writes through it.
    if (Globals::networkManager.role() != ENetRole::None)
        state = oc::make_unique<NetEntityState>(Globals::networkManager.role() == ENetRole::Server);
    // The manager is the only id authority. 0 = local-inert.
    netId = Globals::networkManager.registerEntity(entity, this);
    if (netId == 0)
        state.reset(); // local-inert: the manager will never touch this component
}

void NetworkComponent::destroy(Entity& entity, const SpawnInfo&)
{
    Globals::networkManager.unregisterEntity(netId, this);
}

ENetAuthority NetworkComponent::authority() const
{
    if (netId == 0)
        return ENetAuthority::Local;
    if (ownerClientId == 0)
        return ENetAuthority::ServerOwned;
    return ownerClientId == Globals::networkManager.localClientId() ? ENetAuthority::LocalOwner
                                                                    : ENetAuthority::RemoteOwner;
}

void NetworkComponent::update(Entity& entity, float deltaSeconds)
{
    if (!state || Globals::networkManager.role() != ENetRole::Client || !state->client.hasTarget)
        return;
    NetEntityState::ClientState& net = state->client; // role checked above: the client member is the active one

    // Local owner: its claims are the authority. Obey only Forced or Arbitrated records.
    if (authority() == ENetAuthority::LocalOwner && !(net.targetFlags & (NetRecFlag_Forced | NetRecFlag_Arbitrated)))
        return;

    net.timeSinceSnapshot += deltaSeconds;
    const NetSyncParams& params = Globals::networkManager.params();
    const bool newSnapshot = net.serverTick != net.lastAppliedTick;

    PhysicsComponent* physics = getComponent<PhysicsComponent>(&entity);
    if (physics && physics->bodyType == EPhysicsBodyType::Dynamic && physics->body.isValid())
    {
        // The body owns the pose: corrections go through the thread-safe command queue (this runs on a worker).
        if (!(net.targetFlags & NetRecFlag_Physics))
            return; // the server's twin has no live dynamic body
        PhysicsWorld& physicsWorld = Globals::physics;

        // Forced owner: hard resync. Arbitrated-only falls through to the soft push.
        if (authority() == ENetAuthority::LocalOwner && (net.targetFlags & NetRecFlag_Forced))
        {
            physicsWorld.teleportBody(physics->body, net.targetPos, net.targetRot);
            physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetLinearVelocity, net.targetLinVel);
            physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetAngularVelocity, net.targetAngVel);
            physics->snapPose(entity, net.targetPos, net.targetRot);
            if (newSnapshot)
                net.lastAppliedTick = net.serverTick;
            return;
        }

        const glm::vec3 bodyPos = physics->body.getPosition();
        const glm::quat bodyRot = physics->body.getRotation();

        // Interaction grace (Multiplayer.md): ServerOwned only, and never the server's own player.
        const bool serverPlayer = (net.targetFlags & NetRecFlag_ServerPlayer) != 0;
        if (params.interactionRadius > 0.0f && authority() == ENetAuthority::ServerOwned && !serverPlayer)
        {
            const float radiusSq = params.interactionRadius * params.interactionRadius;
            for (const glm::vec3& ownedPos : Globals::networkManager.localOwnedBodyPositions())
                if (glm::dot(ownedPos - bodyPos, ownedPos - bodyPos) < radiusSq)
                {
                    net.localInteractionGrace = params.interactionLinger;
                    break;
                }
        }
        if (net.localInteractionGrace > 0.0f && authority() == ENetAuthority::ServerOwned && !serverPlayer)
        {
            net.localInteractionGrace -= deltaSeconds;
            // Does not touch lastAppliedTick: the newest snapshot applies once the grace ends.
            return;
        }

        if (net.targetFlags & NetRecFlag_Asleep)
        {
            if (!newSnapshot)
                return;
            net.lastAppliedTick = net.serverTick;
            if (glm::length(net.targetPos - bodyPos) > params.posDeadzone || quatAngleDeg(bodyRot, net.targetRot) > params.rotDeadzoneDeg)
            {
                physicsWorld.teleportBody(physics->body, net.targetPos, net.targetRot);
                physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetLinearVelocity, glm::vec3(0.0f));
                physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetAngularVelocity, glm::vec3(0.0f));
                physics->snapPose(entity, net.targetPos, net.targetRot);
            }
            physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetAwake, glm::vec3(0.0f));
            return;
        }

        // Remote players replay the owner's trajectory a couple of ticks behind (Multiplayer.md). A loss gap falls through to the push.
        if ((authority() == ENetAuthority::RemoteOwner || serverPlayer)
            && net.remoteBuffer != nullptr && net.remoteBuffer->count >= 2)
        {
            const NetSnapshotRing& ring = *net.remoteBuffer;
            const float newest = float(ring.newestTick);
            const float oldestValid = newest - float(glm::min(ring.count, NetSnapshotRing::Capacity) - 1);
            // Re-engage at the present when the cursor is outside the buffer; the anchor below slides it back into the delay.
            if (net.playbackTick < oldestValid || net.playbackTick > newest)
                net.playbackTick = glm::max(newest - 1.0f, oldestValid);
            net.playbackTick += Globals::networkManager.serverSnapshotHz() * deltaSeconds; // advance in server tick units
            const float targetPlayback = newest - float(params.remoteInterpTicks);
            net.playbackTick += (targetPlayback - net.playbackTick) * glm::min(1.0f, deltaSeconds * 4.0f); // gentle drift re-anchor
            // Cap at newest-1 so a bracketing next snapshot always exists.
            net.playbackTick = glm::clamp(net.playbackTick, oldestValid, glm::max(newest - 1.0f, oldestValid));
            const uint32 tick0 = uint32(glm::max(0.0f, glm::floor(net.playbackTick)));
            const NetSnapshotRecord& r0 = ring.records[tick0 % NetSnapshotRing::Capacity];
            const NetSnapshotRecord& r1 = ring.records[(tick0 + 1) % NetSnapshotRing::Capacity];
            if (r0.tick == tick0 && r1.tick == tick0 + 1) // both bracketing ticks present (ring-wrap + loss validation)
            {
                const float alpha = glm::clamp(net.playbackTick - float(tick0), 0.0f, 1.0f);
                const glm::vec3 pos = glm::mix(r0.pos, r1.pos, alpha);
                const glm::quat rot = glm::slerp(r0.rot, r1.rot, alpha);
                physicsWorld.teleportBody(physics->body, pos, rot);
                physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetLinearVelocity, glm::mix(r0.linVel, r1.linVel, alpha));
                physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetAngularVelocity, glm::mix(r0.angVel, r1.angVel, alpha));
                physics->snapPose(entity, pos, rot);
                if (newSnapshot)
                    net.lastAppliedTick = net.serverTick;
                return;
            }
        }

        glm::vec3 target = net.targetPos;
        if (params.extrapolate)
            target += net.targetLinVel * glm::min(net.timeSinceSnapshot, 0.25f); // dead-reckon between snapshots, capped

        const glm::vec3 posErrVec = target - bodyPos;
        const float posErr = glm::length(posErrVec);
        const float rotErrDeg = quatAngleDeg(bodyRot, net.targetRot);

        // Teleport is the last resort, for an absurd error only.
        if (posErr > params.posTeleportThreshold)
        {
            physicsWorld.teleportBody(physics->body, target, net.targetRot);
            physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetLinearVelocity, net.targetLinVel);
            physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetAngularVelocity, net.targetAngVel);
            physics->snapPose(entity, target, net.targetRot);
            if (newSnapshot)
                net.lastAppliedTick = net.serverTick;
            return;
        }

        // Physical push: a bounded corrective velocity on top of the server's, so contacts still compose with it.
        // Arbitrated owner: real divergence only.
        const bool arbitratedOwner = authority() == ENetAuthority::LocalOwner;
        const float posDeadzone = arbitratedOwner ? glm::max(params.posDeadzone, params.arbitrateDeadzone) : params.posDeadzone;
        const float rotDeadzoneDeg = arbitratedOwner ? glm::max(params.rotDeadzoneDeg, 15.0f) : params.rotDeadzoneDeg;
        const float ownerGainScale = arbitratedOwner ? 0.5f : 1.0f;
        const bool pushPos = posErr > posDeadzone;
        const bool pushRot = rotErrDeg > rotDeadzoneDeg;
        const float massScale = glm::clamp(physics->body.getMass() / glm::max(params.pushMassReference, 0.01f),
            glm::clamp(params.pushMassScaleMin, 0.01f, 1.0f), 1.0f);
        if (pushPos || pushRot)
        {
            const bool catchUp = posErr > params.posSnapThreshold || rotErrDeg > params.rotSnapThresholdDeg;
            const float boost = (catchUp ? glm::max(1.0f, params.pushCatchUpBoost) : 1.0f) * ownerGainScale * massScale;
            glm::vec3 desiredLin = net.targetLinVel;
            if (pushPos)
            {
                glm::vec3 corrective = posErrVec * (params.pushPosGain * boost);
                const float maxVel = params.pushMaxVel * boost;
                const float len = glm::length(corrective);
                if (len > maxVel && len > 1e-6f)
                    corrective *= maxVel / len;
                desiredLin += corrective;
            }
            glm::vec3 desiredAng = net.targetAngVel;
            if (pushRot)
            {
                glm::quat errQuat = net.targetRot * glm::inverse(bodyRot);
                if (errQuat.w < 0.0f)
                    errQuat = -errQuat;
                glm::vec3 corrective = glm::axis(errQuat) * glm::angle(errQuat) * (params.pushRotGain * boost);
                const float maxAngVel = params.pushMaxAngVel * boost;
                const float len = glm::length(corrective);
                if (len > maxAngVel && len > 1e-6f)
                    corrective *= maxAngVel / len;
                desiredAng += corrective;
            }
            physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::NudgeVelocity,
                desiredLin, desiredAng,
                glm::vec3(params.pushMaxAccel * boost * deltaSeconds, params.pushMaxAngAccel * boost * deltaSeconds, 0.0f));
        }
        else
        {
            // Inside the deadzone the pose is left alone, but the velocity still settles onto the server's.
            // Only when the two differ, so a resting body stays asleep.
            const glm::vec3 bodyLin = physics->body.getLinearVelocity();
            const glm::vec3 bodyAng = physics->body.getAngularVelocity();
            const glm::vec3 dLin = net.targetLinVel - bodyLin;
            const glm::vec3 dAng = net.targetAngVel - bodyAng;
            if (glm::dot(dLin, dLin) > 1e-4f || glm::dot(dAng, dAng) > 1e-4f)
                physicsWorld.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::NudgeVelocity,
                    net.targetLinVel, net.targetAngVel,
                    glm::vec3(params.pushMaxAccel * massScale * deltaSeconds, params.pushMaxAngAccel * massScale * deltaSeconds, 0.0f));
        }
        if (newSnapshot)
            net.lastAppliedTick = net.serverTick;
        return;
    }

    // Kinematic, static and non-physics: the entity transform syncs. Targets are entity-LOCAL here.
    if (authority() == ENetAuthority::LocalOwner && (net.targetFlags & NetRecFlag_Forced))
    {
        entity.pos = net.targetPos;
        entity.rot = net.targetRot;
        if (newSnapshot)
            net.lastAppliedTick = net.serverTick;
        return;
    }
    const float posErr = glm::length(net.targetPos - entity.pos);
    const float rotErrDeg = quatAngleDeg(entity.rot, net.targetRot);

    if (posErr > params.posSnapThreshold || rotErrDeg > params.rotSnapThresholdDeg)
    {
        entity.pos = net.targetPos;
        entity.rot = net.targetRot;
        return;
    }
    // Exponential blend toward the target; inside the deadzone the local sim free-runs.
    const float blend = 1.0f - glm::exp(-params.blendRate * deltaSeconds);
    if (posErr > params.posDeadzone)
        entity.pos = glm::mix(entity.pos, net.targetPos, blend);
    if (rotErrDeg > params.rotDeadzoneDeg)
        entity.rot = glm::slerp(entity.rot, net.targetRot, blend);
}

const NetworkComponent::SpawnInfo* getNetworkSpawnInfo(const Entity* entity)
{
    return getSpawnInfo<NetworkComponent>(entity);
}

void writeNetworkSpawnInfo(const NetworkComponent::SpawnInfo& info, AssetNode& out)
{
    // Presence only; Prefab.cpp skips an empty Network like Scene.
}
