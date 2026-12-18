module Game;

import Core;
import Core.glm;
import Core.SDL;
import Core.Log;
import Settings;
import Core.Transform;
import Input;
import UI;
import Entity;
import Physics;
import Force;
import Nav;
import :Player;

static constexpr uint64 c_navGoalSlot = Nav::NavSystem::GoalKeyPlayer;

void GamePlayer::spawn(const glm::vec3& pos)
{
    const GamePlayerSettings& s = Globals::settings.game.player;
    m_spawnPos = pos;
    m_health = s.healthMax;
    m_energy = s.energyMax;
    m_shieldCollapsed = false;
    m_graceTimer = s.spawnGraceSec;
    for (float& h : m_outputHistory)
        h = s.shieldMaxOutput;
    m_entity = Globals::world.spawnAssetFile(prefabPath(m_directControl), Transform(pos), true);
    m_locomotion.reset(0.0f);
    if (m_entity)
    {
        m_entity->setName("Player");
        Globals::world.addRootEntity(m_entity);
    }
    m_jumpWasDown = true; // swallow a Space held through spawn
    setTeam(m_team);      // the prefab authors team 0
}

void GamePlayer::setTeam(uint32 team)
{
    m_team = team;
    if (m_entity)
        if (ForceComponent* fc = getComponent<ForceComponent>(m_entity.get()))
            fc->emitter.setTeam(team);
}

void GamePlayer::clientAdopt(const glm::vec3& respawnPos)
{
    if (m_entity && getComponent<PhysicsComponent>(m_entity.get()))
        return;
    for (const EntityPtr& root : Globals::world.rootEntities())
    {
        NetworkComponent* net = getComponent<NetworkComponent>(root.get());
        if (!net || !net->state || net->authority() != ENetAuthority::LocalOwner
            || net->state->transferredOwnership)
            continue;
        const GameUnitComponent* unit = getComponent<GameUnitComponent>(root.get());
        if (!getComponent<PhysicsComponent>(root.get()) || !unit || !unit->puppet)
            continue; // the player capsule carries a PUPPET unit component
        const GamePlayerSettings& s = Globals::settings.game.player;
        m_entity = root;
        m_spawnPos = respawnPos;
        m_health = s.healthMax;
        m_energy = s.energyMax;
        m_shieldCollapsed = false;
        m_graceTimer = s.spawnGraceSec;
        for (float& h : m_outputHistory)
            h = s.shieldMaxOutput;
        setTeam(m_team);
        m_locomotion.reset(0.0f);
        Log::info("Adopted our player capsule from the server");
        return;
    }
}

void GamePlayer::despawn()
{
    if (m_entity)
        Globals::world.removeRootEntity(m_entity.get());
    m_entity = EntityPtr();
}

// Body centre to the shape's lowest point, world units.
static float shapeBottomDistance(const Entity* entity)
{
    const PhysicsComponent::SpawnInfo* si = getPhysicsSpawnInfo(entity);
    float d = 1.0f;
    if (si)
        switch (si->shape.type)
        {
        case EPhysicsShapeType::Box:     d = si->shape.halfExtents.y; break;
        case EPhysicsShapeType::Sphere:  d = si->shape.radius; break;
        case EPhysicsShapeType::Capsule: d = si->shape.halfHeight + si->shape.radius; break;
        default: break;
        }
    return d * getPhysicsShapeScale(entity);
}

void GamePlayer::tickMovement(const glm::vec3& cameraForwardPlanar, float deltaSec)
{
    ProfileScope scope("Player movement", EProfileCategory::Game);
    const GamePlayerSettings& s = Globals::settings.game.player;
    Input& input = Globals::input;
    // Runs the velocity even with no input: a player on the ship's deck must go with it.
    const bool inputOk = input.isWindowHasFocus() && Globals::ui.isViewportFocused() && !cameraDetached() && !m_controlsLocked;
    m_moveWish = glm::vec2(0.0f);
    if (!inputOk && !m_onPlatform)
        return;
    PhysicsComponent* pc = m_entity ? getComponent<PhysicsComponent>(m_entity.get()) : nullptr;
    if (!pc || pc->bodyType != EPhysicsBodyType::Dynamic || !pc->body.isValid())
        return;
    if (m_seated) // setSeat placed the body this tick
    {
        if (m_directControl)
            m_locomotion.update(*m_entity, glm::vec3(0.0f), std::atan2(cameraForwardPlanar.x, cameraForwardPlanar.z), deltaSec);
        return;
    }

    glm::vec3 move(0.0f);
    if (!inputOk)
    {
    }
    else if (m_directControl)
    {
        // Third person: camera-relative WASD.
        const glm::vec3 forward = glm::dot(cameraForwardPlanar, cameraForwardPlanar) > 1e-6f
            ? glm::normalize(cameraForwardPlanar) : glm::vec3(0.0f, 0.0f, -1.0f);
        const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
        if (input.isKeyDown(SDL_Scancode::SDL_SCANCODE_W)) move += forward;
        if (input.isKeyDown(SDL_Scancode::SDL_SCANCODE_S)) move -= forward;
        if (input.isKeyDown(SDL_Scancode::SDL_SCANCODE_D)) move += right;
        if (input.isKeyDown(SDL_Scancode::SDL_SCANCODE_A)) move -= right;
        if (glm::dot(move, move) > 1e-8f)
            move = glm::normalize(move);
        m_hasMoveTarget = false;
    }
    else if (m_hasMoveTarget)
    {
        // RMB move order: steer toward the target and stop inside the arrive radius.
        const glm::vec3 bodyPos = pc->body.getPosition();
        const glm::vec2 toTarget(m_moveTarget.x - bodyPos.x, m_moveTarget.z - bodyPos.z);
        const float dist = glm::length(toTarget);
        if (dist <= s.arriveRadius)
        {
            m_hasMoveTarget = false;
            Globals::navSystem.clearGoal(c_navGoalSlot);
        }
        else
        {
            move = glm::vec3(toTarget.x / dist, 0.0f, toTarget.y / dist);
            Globals::navSystem.setGoal(c_navGoalSlot, m_moveTarget, dist * 1.5f + 40.0f);
            if (const Nav::TeamField* goal = Globals::navSystem.goalField(c_navGoalSlot))
            {
                // Straight line while the target is visible; the goal field only where something stands between.
                const glm::vec2 here(bodyPos.x, bodyPos.z);
                glm::vec2 steer;
                const float bodyRadius = 0.6f; // capsule + margin; corners tested, not a point
                if (!goal->lineOfSight(here, glm::vec2(m_moveTarget.x, m_moveTarget.z), bodyRadius)
                    && goal->steerPoint(here, 96, bodyRadius, steer))
                {
                    const glm::vec2 to = steer - here;
                    const float len = glm::length(to);
                    if (len > 0.05f)
                        move = glm::vec3(to.x / len, 0.0f, to.y / len);
                }
            }
        }
    }
    else
        Globals::navSystem.clearGoal(c_navGoalSlot);
    m_moveWish = glm::vec2(move.x, move.z); // the ladder lift reads it (a body against a wall does not move)
    // SPRINT gates on the collapse latch, not on energy > 0: the regen in tickShieldAndHealth lifts the battery
    // off zero before its latch check sees it.
    const bool sprinting = inputOk && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_LSHIFT)
        && glm::dot(move, move) > 1e-4f && !m_shieldCollapsed;
    if (sprinting)
    {
        m_energy = glm::max(m_energy - s.sprintEnergyPerSec * deltaSec, 0.0f);
        if (m_energy <= 0.0f)
            m_shieldCollapsed = true; // the same latch applyDamage trips
    }
    // Direct control: the testbed capsule's speeds (the locomotion clips are tuned to them).
    const AppControlsSettings& direct = Globals::settings.appControls;
    const float speed = (m_directControl ? direct.playerMoveSpeed : s.moveSpeed) * (sprinting ? s.sprintMult : 1.0f);

    // PLATFORM (the ship's deck, setPlatform): the walk is relative to it; the body rides its height.
    glm::vec3 vel = pc->body.getLinearVelocity();
    const glm::vec3 platform = m_onPlatform ? m_platformVel : glm::vec3(0.0f);
    glm::vec3 dv = glm::vec3(move.x * speed + platform.x - vel.x, 0.0f, move.z * speed + platform.z - vel.z);
    const float accel = (m_directControl ? direct.playerAccel : s.accel) * (m_onPlatform ? 3.0f : 1.0f); // the deck grips harder than a walk
    const float maxDv = accel * deltaSec;
    const float dvLen = glm::length(dv);
    if (dvLen > maxDv && dvLen > 1e-6f)
        dv *= maxDv / dvLen;
    vel.x += dv.x;
    vel.z += dv.z;
    // One ray, only while it matters.
    float footGap = FLT_MAX;
    const bool jumpDown = inputOk && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_SPACE);
    if (m_onPlatform || (jumpDown && !m_jumpWasDown))
    {
        const float bottom = shapeBottomDistance(m_entity.get());
        const glm::vec3 pos = pc->body.getPosition();
        const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(pos, glm::vec3(0.0f, -(bottom + 0.5f), 0.0f),
            PhysicsLayers::All, &pc->body);
        if (hit.hit)
            footGap = pos.y - hit.point.y - bottom;
    }
    // Standing on the deck follows its height; a jump or a fall does not.
    if (m_onPlatform && footGap <= 0.5f && vel.y < platform.y + 0.5f)
        vel.y = platform.y;

    if (jumpDown && !m_jumpWasDown && footGap <= 0.3f)
        vel.y = platform.y + (m_directControl ? direct.playerJumpSpeed : s.jumpSpeed);
    m_jumpWasDown = jumpDown;
    pc->body.setLinearVelocity(vel);
    if (m_directControl) // the body faces the camera, the legs run along the velocity
        m_locomotion.update(*m_entity, vel, std::atan2(cameraForwardPlanar.x, cameraForwardPlanar.z), deltaSec);
}

void GamePlayer::applyDamage(float amount)
{
    if (m_graceTimer > 0.0f || amount <= 0.0f)
        return;
    const GamePlayerSettings& s = Globals::settings.game.player;
    // The battery takes the hit first. An emptied battery collapses here (same latch as tickShieldAndHealth).
    if (!m_shieldCollapsed && s.damageAbsorb > 0.0f && m_energy > 0.0f)
    {
        const float absorbedHp = glm::min(amount, m_energy / s.damageAbsorb);
        m_energy = glm::max(m_energy - absorbedHp * s.damageAbsorb, 0.0f);
        amount -= absorbedHp;
        if (m_energy <= 0.0f)
            m_shieldCollapsed = true;
    }
    if (amount > 0.0f)
        m_health = glm::max(m_health - amount, 0.0f);
}

void GamePlayer::tickShieldAndHealth(float deltaSec)
{
    ProfileScope scope("Player shield/health", EProfileCategory::Game);
    const GamePlayerSettings& s = Globals::settings.game.player;
    PhysicsComponent* pc = m_entity ? getComponent<PhysicsComponent>(m_entity.get()) : nullptr;
    ForceComponent* fc = m_entity ? getComponent<ForceComponent>(m_entity.get()) : nullptr;
    if (!pc || !pc->body.isValid())
        return;

    // No ForceComponent means no bubble; the battery still pays for sprint and hits.
    const float pressure = fc ? fc->emitter.getPressure() : 0.0f;
    m_lastPressure = pressure;

    const glm::vec3 bodyPos = pc->body.getPosition();
    // Cover density from the baked pressure field (no GPU query).
    float density = 0.0f, coverSurplus = 0.0f;
    if (fc)
    {
        const ForceSystem::FieldSample territory = Globals::forceSystem.sampleBakedField(bodyPos, m_team);
        density = territory.field / glm::max(fc->emitter.getCenterDensityFactor(), 1e-3f);
        const float currentOutput = m_shieldCollapsed ? 0.01f : s.shieldMaxOutput;
        coverSurplus = territory.valid && territory.inside && territory.owningTeam == m_team
            ? glm::max(0.0f, density - currentOutput) : 0.0f;
    }
    m_lastDensity = density;
    float drainMult = glm::clamp(1.0f - coverSurplus * s.coverDrainReduction, 0.0f, 1.0f);

    const bool inGrace = m_graceTimer > 0.0f;
    if (inGrace)
    {
        m_graceTimer -= deltaSec;
        drainMult = 0.0f;
    }
    // Contact stiffens superlinearly with pressure; the same factor scales the push-out.
    const float tension = 1.0f + s.shieldTension * pressure;
    m_energy = glm::clamp(m_energy - pressure * tension * s.energyDrainRate * drainMult * deltaSec
        + s.energyRegenRate * m_regenScale * deltaSec, 0.0f, s.energyMax);
    if (m_energy <= 0.0f)
        m_shieldCollapsed = true;
    else if (m_shieldCollapsed && m_energy >= glm::min(s.rebootEnergy, s.energyMax))
        m_shieldCollapsed = false;
    if (fc)
    {
        fc->emitter.setOutput(m_shieldCollapsed ? 0.01f : s.shieldMaxOutput);

        // Push-out applies in either shield state. Normalise by the oldest output in history (~2-frame readback
        // latency): dividing by the current output spikes on the collapse frame.
        const glm::vec3 force = fc->emitter.getAppliedForce() / glm::max(m_outputHistory[0], 1e-3f);
        if (glm::dot(force, force) > 1e-8f)
            pc->body.applyImpulse(force * deltaSec * s.shieldPushGain * pressure * tension * drainMult);
    }
    m_outputHistory[0] = m_outputHistory[1];
    m_outputHistory[1] = m_outputHistory[2];
    m_outputHistory[2] = m_shieldCollapsed ? 0.01f : s.shieldMaxOutput;

    const float iso = Globals::forceSystem.getParams().isoThreshold;
    // Exposure: 0 at the damage radius, 1 fully collapsed.
    const float exposure = glm::clamp(1.0f - shieldRadius() / glm::max(s.damageRadius, 1e-3f), 0.0f, 1.0f);
    if (fc && !inGrace && coverSurplus <= 0.0f && exposure > 0.0f && pressure > iso)
        m_health -= s.healthDrainRate * exposure * deltaSec;
    if (bodyPos.y < m_killFloor)
        m_health = 0.0f; // fell out of the world - respawn below

    // Height limit: clamp to the unit ceiling. Teleport contract as the respawn below.
    {
        const GameUnitComponent* unit = getComponent<GameUnitComponent>(m_entity.get());
        const float ceiling = unit ? unit->effectiveHeightLimit() : Globals::settings.game.unitParams.heightLimit;
        if (bodyPos.y > ceiling)
        {
            const glm::vec3 clamped(bodyPos.x, ceiling, bodyPos.z);
            glm::vec3 vel = pc->body.getLinearVelocity();
            vel.y = glm::min(vel.y, 0.0f);
            Globals::physics.teleportBody(pc->body, clamped, pc->body.getRotation());
            pc->body.setLinearVelocity(vel);
            pc->snapPose(*m_entity, clamped);
        }
    }

    if (m_health <= 0.0f)
    {
        // Teleport contract: also reset the interpolation poses (snapPose).
        Log::info("Player down - respawning");
        // The resolver walks to the nearest free cell (the anchor may sit under a building).
        const glm::vec3 spawnAt = m_respawnResolver ? m_respawnResolver(m_spawnPos) : m_spawnPos;
        Globals::physics.teleportBody(pc->body, spawnAt, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        pc->body.setLinearVelocity(glm::vec3(0.0f));
        pc->snapPose(*m_entity, spawnAt, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        m_health = s.healthMax;
        m_energy = s.energyMax;
        m_materials = 0.0f;
        m_shieldCollapsed = false;
        m_graceTimer = s.spawnGraceSec;
        m_hasMoveTarget = false;
        m_seated = false;        // off the helm
    }
    // Publish to the PUPPET GameUnitComponent, the state's network surface. Materials flow the other way on a client.
    if (GameUnitComponent* unit = getComponent<GameUnitComponent>(m_entity.get()))
    {
        // Damage banked on the puppet inbox goes through the shield-absorb rules.
        applyDamage(unit->takePendingDamage());
        unit->healthMax = s.healthMax;
        unit->health = m_health;
        unit->energyMax = s.energyMax;
        unit->energy = m_energy;
        unit->collapsed = m_shieldCollapsed;
        const NetworkComponent* net = getComponent<NetworkComponent>(m_entity.get());
        if (net && net->authority() == ENetAuthority::LocalOwner)
        {
            // Client: materials and team are the server's. Latch the team only once a snapshot has landed.
            m_materials = glm::clamp(unit->materialsFrac, 0.0f, 1.0f) * s.materialsMax;
            if (net->state && net->state->client.hasTarget && unit->team != m_team)
                setTeam(unit->team);
        }
        else
        {
            unit->materialsFrac = s.materialsMax > 0.0f ? m_materials / s.materialsMax : 0.0f;
            unit->team = uint8(m_team);
        }
    }
}

float GamePlayer::shieldRadius() const
{
    // Pressure-aware equilibrium estimate (Force), ~2 frames latent.
    const ForceComponent* fc = m_entity ? getComponent<ForceComponent>(m_entity.get()) : nullptr;
    return fc ? fc->emitter.getEquilibriumRadius() : 0.0f;
}

void GamePlayer::teleport(const glm::vec3& pos)
{
    PhysicsComponent* pc = m_entity ? getComponent<PhysicsComponent>(m_entity.get()) : nullptr;
    if (!pc || !pc->body.isValid())
        return;
    const glm::quat rot = pc->body.getRotation();
    Globals::physics.teleportBody(pc->body, pos, rot);
    pc->body.setLinearVelocity(glm::vec3(0.0f));
    pc->snapPose(*m_entity, pos, rot);
    m_hasMoveTarget = false;
}

void GamePlayer::setSeat(const glm::vec3& feet, const glm::vec3& velocity)
{
    PhysicsComponent* pc = m_entity ? getComponent<PhysicsComponent>(m_entity.get()) : nullptr;
    if (!pc || pc->bodyType != EPhysicsBodyType::Dynamic || !pc->body.isValid())
        return;
    // The teleport contract (see teleport): queued for this frame's step, the shown pose written at once - the body shows
    // the seat exactly, so it rides with the ship's drawn pose. The step then moves it with the deck until the next put.
    const glm::vec3 pos = feet + glm::vec3(0.0f, shapeBottomDistance(m_entity.get()) + 0.05f, 0.0f);
    const glm::quat rot = pc->body.getRotation();
    Globals::physics.teleportBody(pc->body, pos, rot);
    pc->body.setLinearVelocity(velocity);
    pc->snapPose(*m_entity, pos, rot);
    m_hasMoveTarget = false;
    m_seated = true;
}

glm::vec3 GamePlayer::feetPos() const
{
    return bodyPos() - glm::vec3(0.0f, m_entity ? shapeBottomDistance(m_entity.get()) : 0.0f, 0.0f);
}

glm::vec3 GamePlayer::interpolatedPos() const
{
    const PhysicsComponent* pc = m_entity ? getComponent<PhysicsComponent>(m_entity.get()) : nullptr;
    if (!pc || !pc->body.isValid())
        return m_spawnPos;
    return PhysicsComponent::getShownPosition(*m_entity);
}

glm::vec3 GamePlayer::bodyPos() const
{
    const PhysicsComponent* pc = m_entity ? getComponent<PhysicsComponent>(m_entity.get()) : nullptr;
    return pc && pc->body.isValid() ? pc->body.getPosition() : m_spawnPos;
}
