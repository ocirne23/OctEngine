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

static constexpr uint64 c_navGoalSlot = Nav::NavSystem::GoalKeyPlayer; // the local player's move-order goal field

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
    setTeam(m_team);      // re-apply to the fresh capsule's emitter (prefab authors team 0)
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
        return; // already adopted and alive
    for (const EntityPtr& root : Globals::world.rootEntities())
    {
        NetworkComponent* net = getComponent<NetworkComponent>(root.get());
        if (!net || !net->state || net->authority() != ENetAuthority::LocalOwner
            || net->state->transferredOwnership)
            continue;
        const GameUnitComponent* unit = getComponent<GameUnitComponent>(root.get());
        if (!getComponent<PhysicsComponent>(root.get()) || !unit || !unit->puppet)
            continue; // our player is the owned capsule with a PUPPET unit component (the player prefabs)
        const GamePlayerSettings& s = Globals::settings.game.player;
        m_entity = root;
        m_spawnPos = respawnPos;
        m_health = s.healthMax;
        m_energy = s.energyMax;
        m_shieldCollapsed = false;
        m_graceTimer = s.spawnGraceSec;
        for (float& h : m_outputHistory)
            h = s.shieldMaxOutput;
        setTeam(m_team); // the replicated prefab authors team 0 - re-team the local twin's field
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

// Distance from the body center to the shape's lowest point, world units (grounds the jump
// raycast). Same derivation as the testbed's InputControls::shapeBottomDistance.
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
    // No input (unfocused, the camera detached: WASD flies it, or the controls locked: the player steers the ship) still
    // runs the velocity below with no move: a player on the SHIP's deck must go with it.
    const bool inputOk = input.isWindowHasFocus() && Globals::ui.isViewportFocused() && !cameraDetached() && !m_controlsLocked;
    if (!inputOk && !m_onPlatform)
        return;
    PhysicsComponent* pc = m_entity ? getComponent<PhysicsComponent>(m_entity.get()) : nullptr;
    if (!pc || pc->bodyType != EPhysicsBodyType::Dynamic || !pc->body.isValid())
        return;
    if (m_seated) // the seat placed the body this tick (setSeat): it stands, facing the camera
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
        // Third person: camera-relative WASD (the grid hotkeys sit on the number keys in this mode).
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
        // RMB move order: steer planar toward the target and STOP inside the arrive radius (the
        // capsule coasts the last bit - braking is the same accel clamp below, with move = 0).
        // The route comes from a Nav GOAL field (one-source flow field around the order, so the
        // capsule walks AROUND buildings); straight line until the field is built / where it
        // does not reach.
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
                // Straight whenever the destination is visible across the raster; the field's
                // descent only where something stands in between.
                const glm::vec2 here(bodyPos.x, bodyPos.z);
                glm::vec2 steer;
                const float bodyRadius = 0.6f; // capsule + margin: corners are tested for the body, not a point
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
    // SPRINT burns the shield battery, gated on the COLLAPSE LATCH (a plain energy > 0 test never
    // bit - tickShieldAndHealth's regen runs right after this and lifts the battery off zero
    // before its own latch check ever sees it): emptying the battery collapses the shield HERE,
    // and both the bubble and the boost stay down until the battery refills to "Reboot energy".
    const bool sprinting = inputOk && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_LSHIFT)
        && glm::dot(move, move) > 1e-4f && !m_shieldCollapsed;
    if (sprinting)
    {
        m_energy = glm::max(m_energy - s.sprintEnergyPerSec * deltaSec, 0.0f);
        if (m_energy <= 0.0f)
            m_shieldCollapsed = true; // the same latch applyDamage trips
    }
    // Direct control runs at the testbed capsule's speeds (the locomotion clips are tuned against them).
    const AppControlsSettings& direct = Globals::settings.appControls;
    const float speed = (m_directControl ? direct.playerMoveSpeed : s.moveSpeed) * (sprinting ? s.sprintMult : 1.0f);

    // THE PLATFORM (the ship's deck under the player, setPlatform): the walk is RELATIVE to it - the wanted velocity is
    // the deck's plus the walk - and the body goes up and down with it, so the deck carries it through every turn and
    // climb. Off a platform m_platformVel is zero.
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
    // What is under the feet: the jump's test (0.3 m), and the platform hold's (0.5 m: a deck that sinks a little in a
    // tick still counts). One ray, only while it matters.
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
    // STANDING on the deck (not on the way up from a jump, and not in the air over it - a fall must stay a fall): with
    // the deck.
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
    // The battery eats the hit FIRST: a live shield converts damage into energy at "Damage absorb"
    // energy per hp, and only what the battery cannot pay reaches health. An emptied battery
    // collapses right here (same latch tickShieldAndHealth uses) and flushes the co-op mirror, so
    // the bubble drops the moment a swarm chews through it instead of at the next tick.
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

    // THE FIELD IS OPTIONAL: a capsule with no ForceComponent (the player prefabs author none) has no bubble - no
    // pressure, no push-out, no cover and no squish damage. The battery stays: it pays for the sprint and absorbs hits.
    const float pressure = fc ? fc->emitter.getPressure() : 0.0f;
    m_lastPressure = pressure;

    const glm::vec3 bodyPos = pc->body.getPosition();
    // Territory at the body from the CPU pressure bake (no GPU query slot): the strongest team's
    // field there, normalized to Output units, is the cover density.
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
    // Surface tension: contact stiffens superlinearly with pressure - the same factor scales the
    // push-out below, so shoving deep into a bubble both resists harder and drains faster.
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

        // Physical push-out, INDEPENDENT of the shield state: getAppliedForce scales with the
        // emitter's own output, so it is normalized by the output that produced the readback (the
        // oldest history entry, matching the ~2-frame latency - dividing by the CURRENT output would
        // spike ~150x on the collapse frame). A collapsed shield pushes exactly like a full one.
        const glm::vec3 force = fc->emitter.getAppliedForce() / glm::max(m_outputHistory[0], 1e-3f);
        if (glm::dot(force, force) > 1e-8f)
            pc->body.applyImpulse(force * deltaSec * s.shieldPushGain * pressure * tension * drainMult);
    }
    m_outputHistory[0] = m_outputHistory[1];
    m_outputHistory[1] = m_outputHistory[2];
    m_outputHistory[2] = m_shieldCollapsed ? 0.01f : s.shieldMaxOutput;

    const float iso = Globals::forceSystem.getParams().isoThreshold;
    // Exposure scales with how far the shield squished below "Damage radius": 1% under = 1% of
    // the drain rate, fully collapsed (radius 0) = the full rate - grazing contact only stings.
    const float exposure = glm::clamp(1.0f - shieldRadius() / glm::max(s.damageRadius, 1e-3f), 0.0f, 1.0f);
    if (fc && !inGrace && coverSurplus <= 0.0f && exposure > 0.0f && pressure > iso)
        m_health -= s.healthDrainRate * exposure * deltaSec;
    if (bodyPos.y < m_killFloor)
        m_health = 0.0f; // fell out of the world - respawn below

    // HEIGHT LIMIT: the same ceiling the units obey (the capsule's puppet GameUnitComponent
    // carries the per-prefab override, the shared default is "Game/Actors/Height limit") -
    // launched above it, the capsule is put back AT the ceiling with its climb cancelled, planar
    // velocity kept. Owner-side: the server holds its twin under the same ceiling in the puppet's
    // unit tick, so the two land together and the next claim re-anchors. Teleport contract as the
    // respawn below (main thread, pre-physics - direct setters are sanctioned here).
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
        // Death: hard respawn at the start position. Teleport contract: stomp the interpolation
        // poses too, or the render mix runs backward on stepping frames.
        Log::info("Player down - respawning");
        // The anchor may sit under a building by now: the resolver walks to the nearest free cell.
        const glm::vec3 spawnAt = m_respawnResolver ? m_respawnResolver(m_spawnPos) : m_spawnPos;
        Globals::physics.teleportBody(pc->body, spawnAt, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        pc->body.setLinearVelocity(glm::vec3(0.0f));
        pc->snapPose(*m_entity, spawnAt, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        m_health = s.healthMax;
        m_energy = s.energyMax;
        m_materials = 0.0f; // death drops the carried construction stock
        m_shieldCollapsed = false;
        m_graceTimer = s.spawnGraceSec;
        m_hasMoveTarget = false; // do not walk back to where we died
        m_seated = false;        // off the helm (GameMatch::tickShip lets go)
    }
    // Publish into the capsule's PUPPET GameUnitComponent - the state's network surface. The
    // entity snapshot/claim game blob packs from and applies to it (change-detected server-side,
    // so a collapse edge flushes on the very next snapshot tick). Materials flow the OTHER way on
    // a client: server-authoritative, snapshot-applied to the component, read back here.
    if (GameUnitComponent* unit = getComponent<GameUnitComponent>(m_entity.get()))
    {
        // Damage other actors banked on our puppet inbox (unit melee, enemy projectiles - the
        // same damage() call every victim gets) applies through the shield-absorb rules.
        applyDamage(unit->takePendingDamage());
        unit->healthMax = s.healthMax;
        unit->health = m_health;
        unit->energyMax = s.energyMax;
        unit->energy = m_energy;
        unit->collapsed = m_shieldCollapsed;
        const NetworkComponent* net = getComponent<NetworkComponent>(m_entity.get());
        if (net && net->authority() == ENetAuthority::LocalOwner)
        {
            // Client: materials AND team are the server's to decide - read both off the component
            // (the snapshot game blob writes them), never stamp over them. Gated on a snapshot
            // having actually landed: until then the component still holds the PREFAB's authored
            // team, and latching that would look like a real assignment.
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
    // Pressure-aware equilibrium estimate from the Force library (average radius, ~2 frames latent).
    const ForceComponent* fc = m_entity ? getComponent<ForceComponent>(m_entity.get()) : nullptr;
    return fc ? fc->emitter.getEquilibriumRadius() : 0.0f;
}

void GamePlayer::teleport(const glm::vec3& pos)
{
    PhysicsComponent* pc = m_entity ? getComponent<PhysicsComponent>(m_entity.get()) : nullptr;
    if (!pc || !pc->body.isValid())
        return;
    const glm::quat rot = pc->body.getRotation(); // the capsule keeps its upright pose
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
