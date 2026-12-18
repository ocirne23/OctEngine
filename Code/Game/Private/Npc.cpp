module Game;

import Core;
import Core.glm;
import Core.Log;
import Settings;
import Core.Time;
import Core.Transform;
import Core.Camera;
import Core.Frustum;
import RendererVK;
import Entity;
import Physics;
import Force;
import Spatial;
import Nav;
import Threading;
import :Npc;
import :Structures;
import :Sound;

// Per-type PREFABS: the stats live in each prefab's Component GameUnit block.
static constexpr const char* c_npcPrefabs[(int)ENpcType::Count] = {
    "Entities/Game/enemyGrunt.pre", "Entities/Game/enemyBrute.pre",
    "Entities/Game/enemyRunner.pre", "Entities/Game/enemySpitter.pre",
    "Entities/Game/enemySwarm.pre", "Entities/Game/enemyElite.pre",
    "Entities/Game/enemyGiant.pre", "Entities/Game/enemyTitan.pre",
    "Entities/Game/enemyLobber.pre", "Entities/Game/enemySpawner.pre", "Entities/Game/enemyWarrior.pre",
    "Entities/Game/enemyBulwark.pre", "Entities/Game/enemyAegis.pre" };
static constexpr const char* c_npcNames[(int)ENpcType::Count] = { "Enemy", "Brute", "Runner", "Spitter", "Swarm",
    "Elite", "Giant", "Titan", "Lobber", "Spawner", "Warrior", "Bulwark", "Aegis" };

// Units in the frustum within maxDist. Filtered straight out of the traversal (no buffer: the labels job may park).
void NpcSystem::queryVisibleUnits(const Camera& camera, float maxDist, oc::vector<Entity*>& out)
{
    ProfileScope scope("Npc visible units (query)", EProfileCategory::Game);
    out.clear();
    const glm::dvec3 cameraPos(camera.position);
    const Frustum world(Globals::rendererVK.getCenterViewProj());
    Globals::spatialIndex.forEachInFrustum(rebaseFrustum(world, cameraPos), cameraPos, maxDist,
        SpatialLayer_Render, [&](uint64 user)
    {
        Entity* entity = reinterpret_cast<Entity*>(user);
        if (hasComponent<GameUnitComponent>(entity))
            out.push_back(entity);
    });
}

// A unit: a World root with a non-puppet GameUnitComponent (player capsules are puppets).
static bool isUnitRoot(Entity* entity)
{
    if (!hasComponent<GameUnitComponent>(entity))
        return false;
    return !getComponent<GameUnitComponent>(entity)->puppet;
}

// Every unit in the world (save/load and the scenario). A walk of the root list.
void NpcSystem::queryAllUnits(oc::vector<Entity*>& out)
{
    out.clear();
    for (const EntityPtr& root : Globals::world.rootEntities())
        if (isUnitRoot(root.get()))
            out.push_back(root.get());
}

int NpcSystem::countUnits()
{
    return GameUnitComponent::liveCount();
}

void NpcSystem::clear()
{
    Globals::world.clearRootEntities();
    discardQueued();
}

// Load path: despawn every unit and projectile root. Copies are collected first, since removeRootEntity erases from the list.
void NpcSystem::despawnUnitsAndShots()
{
    oc::vector<EntityPtr> actors;
    for (const EntityPtr& root : Globals::world.rootEntities())
        if (isUnitRoot(root.get()) || hasComponent<GameProjectileComponent>(root.get()))
            actors.push_back(root);
    for (const EntityPtr& e : actors)
        Globals::world.removeRootEntity(e.get());
    Globals::world.releaseBatch(oc::move(actors));
}

void NpcSystem::discardQueued()
{
    // Stale reports and requests must not reach a reset world.
    GameUnitComponent::takeFireRequests(m_fireScratch);
    GameUnitComponent::takeDeaths(m_deathScratch);
    GameUnitComponent::takeSeedRequests(m_seedScratch);
    GameStructureComponent::takeSpawnRequests(m_spawnScratch);
    GameStructureComponent::takeTurretFireRequests(m_turretFireScratch);
    m_seedScratch.clear();
    m_fireScratch.clear();
    m_deathScratch.clear();
    m_spawnScratch.clear();
    m_turretFireScratch.clear();
}

// Spawn point on a ring around a building, probed for a free cell. A preferred direction starts the probe there.
static glm::vec3 freeSpawnPointAround(const StructureSystem& structures, const glm::vec3& center,
    float ringRadius, const glm::vec2* preferDirXZ = nullptr)
{
    const bool directed = preferDirXZ && glm::dot(*preferDirXZ, *preferDirXZ) > 1e-6f;
    const float start = directed ? std::atan2(preferDirXZ->y, preferDirXZ->x)
                                 : glm::linearRand(0.0f, glm::two_pi<float>());
    const auto onGround = [&](float x, float z) { return glm::vec3(x, structures.groundHeightAt(x, z, center.y) + 1.0f, z); };
    // Farther rings when the near one is full, and a walkway deck as the last choice.
    constexpr int c_rings = 4;
    constexpr float c_ringStep = 2.0f;
    for (int ring = 0; ring < c_rings; ++ring)
        for (int k = 0; k < 8; ++k)
        {
            const int step = (k + 1) / 2 * ((k & 1) ? 1 : -1);
            const float a = start + (float)step * glm::two_pi<float>() / 8.0f;
            const float r = ringRadius + c_ringStep * (float)ring;
            const glm::vec3 p(center.x + std::cos(a) * r, 1.0f, center.z + std::sin(a) * r);
            if (structures.cellsFree(EStructureType::Emitter, p,
                glm::quat(1.0f, 0.0f, 0.0f, 0.0f), /*ignoreCables*/ true)) // 1x1 probe; cables are walk-through
                return onGround(p.x, p.z);
        }
    for (int k = 0; k < 8; ++k)
    {
        const float a = start + (float)k * glm::two_pi<float>() / 8.0f;
        const glm::vec3 p(center.x + std::cos(a) * ringRadius, 0.0f, center.z + std::sin(a) * ringRadius);
        float deckY = 0.0f;
        if (structures.walkwayDeckTop(p, deckY))
            return glm::vec3(p.x, deckY + 1.0f, p.z);
    }
    return onGround(center.x + std::cos(start) * ringRadius, center.z + std::sin(start) * ringRadius);
}

void NpcSystem::addBeam(const glm::vec3& from, const glm::vec3& to, EBeamKind kind, float arc)
{
    const GameNpcSettings& npc = Globals::settings.game.npc;
    const float life = kind == EBeamKind::Turret ? npc.beamLifetime
                     : kind == EBeamKind::Arrow  ? StructureSystem::arrowFlightTime(from, to, arc) : npc.hitLifetime;
    const Beam beam{ from, to, life, life, kind, arc };
    m_beams.push_back(beam);
    if (kind == EBeamKind::Turret || m_newBeams.size() < c_maxHitBroadcast)
        m_newBeams.push_back(beam);
    // The strike sound plays on every role.
    if (kind == EBeamKind::Turret)
        GameSound::post(EGameSound::TurretFire, from);
    else if (kind == EBeamKind::MeleeHit)
        GameSound::post(EGameSound::MeleeHit, to);
}

void NpcSystem::drawBeams(float deltaSec)
{
    // Ages the beams and draws melee hit lines. Arrows fly on their arc from a pooled arrow.pre each.
    size_t arrows = 0;
    for (Beam& b : m_beams)
    {
        const float before = b.ttl;
        b.ttl -= deltaSec;
        const float fade = glm::clamp(b.ttl / glm::max(b.life, 1e-3f), 0.0f, 1.0f);
        if (b.kind == EBeamKind::Arrow)
        {
            if (b.ttl <= 0.0f)
            {
                if (before > 0.0f)
                    GameSound::post(EGameSound::MeleeHit, b.to);
                continue;
            }
            if (arrows == m_arrowPool.size())
            {
                EntityPtr arrow = Globals::world.spawnAssetFile("Entities/Game/arrow.pre", Transform(b.from), true);
                if (!arrow)
                    continue;
                Globals::world.addRootEntity(arrow);
                m_arrowPool.push_back(oc::move(arrow));
            }
            Entity* arrow = m_arrowPool[arrows++].get();
            const float t = 1.0f - fade;
            const glm::vec3 span = b.to - b.from;
            const float arc = b.arc;
            arrow->pos = b.from + span * t + glm::vec3(0.0f, 4.0f * arc * t * (1.0f - t), 0.0f);
            const glm::vec3 dir = span + glm::vec3(0.0f, 4.0f * arc * (1.0f - 2.0f * t), 0.0f);
            if (glm::dot(dir, dir) > 1e-6f)
                arrow->rot = glm::quatLookAt(glm::normalize(dir), glm::vec3(0.0f, 1.0f, 0.0f)); // an entity's forward is -Z
            arrow->setEnabled(true);
            continue;
        }
        if (b.kind != EBeamKind::MeleeHit)
            continue;
        const glm::vec3 lift(0.0f, 0.5f, 0.0f);
        Globals::rendererVK.addDebugLine(b.from + lift, b.to + lift,
            packColor(glm::vec3(1.0f, 0.8f, 0.45f) * (0.25f + 0.75f * fade)));
        Globals::rendererVK.addDebugLine(b.from + lift, b.to + lift + glm::vec3(0.0f, 0.15f, 0.0f),
            packColor(glm::vec3(1.0f, 0.5f, 0.2f) * (0.15f + 0.5f * fade)));
    }
    oc::erase_if(m_beams, [](const Beam& b) { return b.ttl <= 0.0f; });
    for (size_t k = arrows; k < m_arrowPool.size(); ++k) // the pool's idle arrows
        m_arrowPool[k]->setEnabled(false);
}

// Turret strike light: a beam column from the muzzle to the victim, plus a muzzle flash. Called from GameMatch::update
// (a light record added before the begin-frame job is reset by it).
void NpcSystem::drawBeamLights() const
{
    constexpr float c_columnRange = 6.0f;
    constexpr float c_muzzleRange = 8.0f;
    constexpr float c_muzzleIntensity = 200.0f;
    const glm::vec3 color(0.7f, 0.85f, 1.0f);
    const GameNpcSettings& npc = Globals::settings.game.npc;
    for (const Beam& b : m_beams)
    {
        const float fade = glm::clamp(b.ttl / glm::max(b.life, 1e-3f), 0.0f, 1.0f);
        if (b.kind != EBeamKind::Turret || fade <= 0.0f)
            continue;
        Globals::rendererVK.addLightInfo(PointLight(b.from, c_muzzleRange, color, c_muzzleIntensity * npc.flashIntensity * fade));
        const glm::vec3 axis = b.to - b.from;
        const float length = glm::length(axis);
        if (length > 0.5f && npc.beamGlow > 0.0f)
            Globals::rendererVK.addLightInfo(BeamLight(b.from + axis * 0.5f, c_columnRange, color, npc.beamGlow * fade, axis,
                glm::max(npc.beamRadius * (0.4f + 0.6f * fade), 0.02f), length));
    }
}

static float barracksSpawnRadius()
{
    return StructureSystem::footprintCellsOf(EStructureType::Barracks)
        * StructureSystem::GridCellSize * 0.5f + 1.5f;
}

Entity* NpcSystem::spawnUnit(const StructureSystem& structures, const glm::vec3& pos,
    uint32 sourceId, uint8 team, ENpcType type)
{
    EntityPtr entity = Globals::world.spawnAssetFile(c_npcPrefabs[(int)type], Transform(pos), true);
    if (!entity)
        return nullptr;
    GameUnitComponent* unit = getComponent<GameUnitComponent>(entity.get());
    if (!unit)
        return nullptr;
    entity->setName(c_npcNames[(int)type]);
    Globals::world.addRootEntity(entity);
    unit->team = team;
    GameUnitComponent::applyTeamTint(*entity); // own-team units read green
    unit->sourceId = sourceId;
    unit->popCost = (uint8)glm::clamp(structures.unitPopulation((int)type), 0, 255);
    unit->buildCost = structures.unitSpawnEnergy((int)type);
    if (ForceComponent* fc = getComponent<ForceComponent>(entity.get()))
        fc->emitter.setTeam(team);
    // A barracks unit is a follower of its team's nearest player (see GameMatch::tickFollowers).
    if (sourceId != 0 && structures.structureIndexById(sourceId) >= 0)
    {
        m_followers.push_back(entity);
        unit->healthMax *= glm::max(Globals::settings.game.structures.barracksUnitHealthMult, 0.01f);
        unit->health = unit->healthMax;
        const float damageMult = glm::max(Globals::settings.game.structures.barracksUnitDamageMult, 0.0f);
        unit->attackDamage *= damageMult;
        unit->structureDamage *= damageMult;
        // Friend layer: the own army walks through gates like the players do.
        if (const PhysicsComponent* pc = getComponent<PhysicsComponent>(entity.get()); pc && pc->body.isValid())
        {
            const uint64 friendBit = PhysicsLayers::bit("Friend");
            int index = 0;
            while (index < 63 && (friendBit >> index) != 1ull)
                ++index;
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetLayer, glm::vec3((float)index, 0.0f, 0.0f));
        }
    }
    return entity.get();
}

Entity* NpcSystem::spawnLooseUnit(const StructureSystem& structures, const glm::vec3& pos,
    uint8 team, ENpcType type)
{
    return spawnUnit(structures, pos, /*sourceId*/ 0, team, type);
}

void NpcSystem::spawnLooseUnits(oc::span<const LooseSpawn> spawns)
{
    if (spawns.empty())
        return;
    ProfileScope scope("Npc loose spawn batch", EProfileCategory::Game);
    oc::vector<World::SpawnRequest> requests;
    requests.reserve(spawns.size());
    for (const LooseSpawn& s : spawns)
        requests.push_back({ c_npcPrefabs[(int)s.type], Transform(s.pos) });
    oc::vector<EntityPtr> spawned = Globals::world.spawnBatch(requests, /*addRoots*/ false);
    for (size_t i = 0; i < spawned.size(); ++i)
    {
        EntityPtr& entity = spawned[i];
        if (!entity)
            continue;
        GameUnitComponent* unit = getComponent<GameUnitComponent>(entity.get());
        if (!unit)
            continue;
        const LooseSpawn& s = spawns[i];
        entity->setName(c_npcNames[(int)s.type]);
        unit->team = s.team;
        GameUnitComponent::applyTeamTint(*entity);
        unit->sourceId = 0;
        if (ForceComponent* fc = getComponent<ForceComponent>(entity.get()))
            fc->emitter.setTeam(s.team);
        if (s.hasOrder)
            unit->orderMove(s.orderDest);
        // Loose units park at spawn while the SIM LOD is active; the far tick and the wake edge take over.
        if (Globals::world.simLodActive())
            if (PhysicsComponent* pc = getComponent<PhysicsComponent>(entity.get()))
                pc->park(/*disable*/ true);
        Globals::world.addRootEntity(oc::move(entity));
    }
}

const EntitySpawnTemplate* NpcSystem::shellTemplate(bool lob)
{
    if (m_shellGeneration != Globals::world.templateGeneration())
    {
        static constexpr const char* c_paths[5] = { "Entities/Game/enemyShot.pre", "Entities/Game/enemyLob.pre",
            "Entities/Game/cannonShell.pre", "Entities/Game/ballistaBolt.pre", "Entities/Game/mageFireball.pre" };
        for (int i = 0; i < 5; ++i)
            m_shellTemplates[i] = Globals::world.resolveAssetTemplate(c_paths[i]);
        m_shellGeneration = Globals::world.templateGeneration();
    }
    return m_shellTemplates[lob ? 1 : 0].get();
}

const EntitySpawnTemplate* NpcSystem::cannonShellTemplate()
{
    shellTemplate(false); // (re)resolves all of them when the template generation moved
    return m_shellTemplates[2].get();
}

const EntitySpawnTemplate* NpcSystem::ballistaBoltTemplate()
{
    shellTemplate(false);
    return m_shellTemplates[3].get();
}

void NpcSystem::fireBallistaBolt(const glm::vec3& from, const glm::vec3& velocity, uint8 team, uint8 pierce)
{
    if (const EntitySpawnTemplate* bolt = ballistaBoltTemplate())
        if (GameProjectileComponent* proj = fireShot(*bolt, from, velocity, team); proj && pierce > 0)
            proj->pierce = pierce; // (the ballista's tier)
}

void NpcSystem::fireMageFireball(const glm::vec3& from, const glm::vec3& velocity, uint8 team)
{
    shellTemplate(false);
    if (const EntitySpawnTemplate* fireball = m_shellTemplates[4].get())
        fireShot(*fireball, from, velocity, team);
}

void NpcSystem::fireCannonShell(const glm::vec3& from, const glm::vec3& velocity, uint8 team, float power)
{
    if (const EntitySpawnTemplate* shell = cannonShellTemplate())
        if (GameProjectileComponent* proj = fireShot(*shell, from, velocity, team); proj && power != 1.0f)
        {
            proj->unitDamage *= power; // (the cannon's tier: its splash and its damage)
            proj->splashRadius *= power;
        }
    GameSound::post(EGameSound::LobFired, from, 1.4f, 1.5f);
}

GameProjectileComponent* NpcSystem::fireShot(const EntitySpawnTemplate& shell, const glm::vec3& from,
    const glm::vec3& velocity, uint8 team)
{
    EntityPtr shot = Globals::world.spawnTemplate(shell, Transform(from), true);
    if (!shot)
        return nullptr;
    Globals::world.addRootEntity(shot);
    if (GameProjectileComponent* proj = getComponent<GameProjectileComponent>(shot.get()))
    {
        proj->team = team;
        if (ForceComponent* fc = getComponent<ForceComponent>(shot.get()))
            fc->emitter.setTeam(team);
    }
    if (PhysicsComponent* pc = getComponent<PhysicsComponent>(shot.get()))
        pc->body.setLinearVelocity(velocity);
    return getComponent<GameProjectileComponent>(shot.get()); // (the World's root list owns the entity)
}

void NpcSystem::service(StructureSystem& structures)
{
    ProfileScope scope("Npc service", EProfileCategory::Game);
    GameNpcSettings& npc = Globals::settings.game.npc;
    // Far tick: unselected units walk their orders by teleport every "Far tick interval" of sim time.
    if (Globals::world.simLodActive())
    {
        m_farAccum += float(Globals::time.getSimDeltaSec());
        const oc::vector<EntityPtr>& roots = Globals::world.rootEntities();
        if (m_farAccum >= npc.farInterval && !roots.empty() && !Globals::jobSystem.deferFromPhysicsFrame())
        {
            ProfileScope farScope("Npc far tick", EProfileCategory::Game);
            const float dt = m_farAccum;
            m_farAccum = 0.0f;
            oc::atomic<int> moved = 0;
            Globals::jobSystem.parallelFor(0u, (uint32)roots.size(), 64u, JobProfile{ "Npc far tick", EProfileCategory::Game },
                [&](uint32 begin, uint32 end)
            {
                int local = 0;
                for (uint32 i = begin; i < end; ++i)
                {
                    Entity* e = roots[i].get();
                    if (!isUnitRoot(e))
                        continue;
                    GameUnitComponent* unit = getComponent<GameUnitComponent>(e);
                    // Void kill runs first: a unit that fell below voidY is never reached by updateFar otherwise.
                    if (unit->alive() && e->pos.y < Globals::settings.game.unitParams.voidY)
                    {
                        unit->kill(*e);
                        continue;
                    }
                    // Skip units the entity pass will tick itself.
                    if (!e->getSpatialEntry().isValid())
                        continue;
                    const SpatialHandle handle = e->getSpatialEntry().handle();
                    if (Globals::spatialIndex.getPassMaskExact(handle) & SpatialPassBits_UpdateTiers)
                        continue;
                    if (!Globals::spatialIndex.hasStamp(handle, ESpatialPass::UpdateTier2)
                        && Globals::world.simLodDistanceTier(e->pos) < 3)
                        continue;
                    if (unit->updateFar(*e, dt))
                        ++local;
                }
                moved.fetch_add(local, oc::memory_order_relaxed);
            });
            npc.farTicked = moved.load(oc::memory_order_relaxed);
        }
    }
    else
        m_farAccum = 0.0f;
    // Seeded lanes for units that asked during the pass (Nav collapses a jam into one plan).
    GameUnitComponent::takeSeedRequests(m_seedScratch);
    for (const GameUnitComponent::SeedRequest& r : m_seedScratch)
        Globals::navSystem.requestSeedPath(r.team, r.from, r.to,
            r.stuck ? npc.stuckLaneSpeed : npc.orderLaneSpeed, npc.laneWidth);
    // Barracks spawns decided in the pass. A failed spawn refunds the cost.
    GameStructureComponent::takeSpawnRequests(m_spawnScratch);
    ProfileScope spawnScope("Npc barracks spawns", EProfileCategory::Game);
    for (const uint32 barracksId : m_spawnScratch)
    {
        const int index = structures.structureIndexById(barracksId);
        if (index < 0)
            continue; // the barracks died between deciding and servicing - its units died with it
        const StructureSystem::Ref& s = structures.structures()[index];
        const ENpcType unitType = (ENpcType)glm::min((int)s.state->barracks.unitType, (int)ENpcType::Count - 1);
        // A barracks on a flying ship makes no unit until the ship lands.
        if ((s.onShip && !structures.shipJoined())
            || !spawnUnit(structures, freeSpawnPointAround(structures, s.entity->pos, barracksSpawnRadius()),
                barracksId, (uint8)s.state->team, unitType))
        {
            s.state->store[GoodFood] = glm::min(s.state->store[GoodFood] + s.state->barracks.spawnCost,
                s.state->capacity[GoodFood]);
            s.state->barracks.population = glm::max(s.state->barracks.population - (int)s.state->barracks.spawnPop, 0);
        }
    }
    spawnScope.stop();
    m_newBeams.clear();
    GameStructureComponent::takeTurretFireRequests(m_turretFireScratch);
    for (const GameStructureComponent::TurretFireRequest& request : m_turretFireScratch)
        addBeam(request.from, request.target + glm::vec3(0.0f, 0.8f, 0.0f), EBeamKind::Turret);
    GameUnitComponent::takeHits(m_hitScratch);
    for (const GameUnitComponent::HitRecord& hit : m_hitScratch)
        addBeam(hit.from, hit.to, EBeamKind::MeleeHit);

    GameUnitComponent::takeFireRequests(m_fireScratch);
    ProfileScope fireScope("Npc fire requests", EProfileCategory::Game);
    for (const GameUnitComponent::FireRequest& request : m_fireScratch)
    {
        const glm::vec3 from = request.from + glm::vec3(0.0f, 0.8f, 0.0f);
        glm::vec3 dir = (request.target + glm::vec3(0.0f, 1.0f, 0.0f)) - from;
        const float len = glm::length(dir);
        if (len <= 1e-3f)
            continue;
        // ShotKind: 0 = spitter shot, 1 = lobber splash shell, 2 = spawner (a Swarm body beside it).
        if (request.shotKind == 2)
        {
            const glm::vec2 toTarget(dir.x, dir.z);
            spawnLooseUnit(structures, freeSpawnPointAround(structures, request.from, 2.2f, &toTarget),
                request.team, ENpcType::Swarm);
            continue;
        }
        const bool lob = request.shotKind == 1;
        const EntitySpawnTemplate* shell = shellTemplate(lob);
        if (!shell)
            continue;
        if (!lob)
        {
            fireShot(*shell, from + dir / len * 1.2f, dir / len * npc.spitterShotSpeed, request.team);
            continue;
        }
        // Lob: an arc onto the target, with a launch at least 45 degrees up so it clears a wall in front.
        const glm::vec3 start = from + glm::vec3(0.0f, 0.6f, 0.0f);
        const glm::vec2 flat(request.target.x - start.x, request.target.z - start.z);
        const float dist = glm::length(flat), rise = request.target.y - start.y;
        const float gravity = glm::max(-Globals::settings.physics.gravity.y, 0.1f);
        const float time = glm::max(glm::max(dist / glm::max(npc.lobberShotSpeed, 1.0f), 0.8f), std::sqrt(glm::max(2.0f * (dist - rise) / gravity, 0.0f)));
        const glm::vec2 horizontal = flat / time;
        fireShot(*shell, start, glm::vec3(horizontal.x, (rise + 0.5f * gravity * time * time) / time, horizontal.y), request.team);
    }
    fireScope.stop();
    GameUnitComponent::takeDeaths(m_deathScratch);
    for (const GameUnitComponent::DeathRecord& death : m_deathScratch)
        if (GameStructureComponent* barracks = structures.structureStateById(death.sourceId))
            barracks->barracks.population = glm::max(barracks->barracks.population - (int)death.popCost, 0);
}

void NpcSystem::saveUnits(AssetNode& root) const
{
    oc::vector<Entity*> units;
    queryAllUnits(units);
    for (Entity* entity : units)
    {
        const GameUnitComponent* u = getComponent<GameUnitComponent>(entity);
        int type = (int)ENpcType::Grunt; // the prefab variant, recovered from the entity name
        for (int t = 0; t < (int)ENpcType::Count; ++t)
            if (oc::string_view(entity->getName()) == c_npcNames[t])
                type = t;
        // Only non-default values are written. Every key has a load fallback; Type and Position are always written.
        AssetNode& n = root.addChild("Unit");
        n.set("Type", oc::to_string(type));
        if (u->team != 1)
            n.set("Team", oc::to_string((int)u->team));
        n.set("Position", entity->pos);
        if (u->health < u->healthMax - 1e-3f)
            n.set("Health", u->health);
        if (u->energy < u->energyMax - 1e-3f)
            n.set("Energy", u->energy);
        if (u->sourceId != 0)
            n.set("Source", oc::to_string(u->sourceId));
        if (u->routeIndex != 0)
            n.set("RouteIndex", oc::to_string(u->routeIndex));
        // The move order marks a wave unit. Wander strolls are skipped: they time out in seconds.
        if (u->moveOrder && !u->wanderOrder)
            n.set("Order", u->targetPos);
    }
}

void NpcSystem::loadUnits(const AssetNode& root, StructureSystem& structures)
{
    despawnUnitsAndShots(); // projectiles are transient, not saved
    discardQueued();
    m_followers.clear(); // the despawned units: the loaded barracks units come back through spawnUnit
    // Population tallies are maintained by the spawn/death edges, so a load has to re-seed them:
    // the structures were just rebuilt (all zero) and every unit below re-registers as it spawns.
    for (const StructureSystem::Ref& s : structures.structures())
        if (isBarracksType(s.type))
            s.state->barracks.population = 0;
    // The fallbacks are the save defaults that saveUnits omits. Keep the two in step.
    for (const AssetNode* n : root.findAll("Unit"))
    {
        const int typeInt = glm::clamp(n->find("Type") ? n->find("Type")->asInt() : 0,
            0, (int)ENpcType::Count - 1);
        const uint8 team = (uint8)glm::clamp(n->find("Team") ? n->find("Team")->asInt() : 1,
            0, GameMaxTeams - 1);
        const glm::vec3 pos = n->find("Position") ? n->find("Position")->asVec3() : glm::vec3(0.0f, 1.0f, 0.0f);
        const uint32 source = n->find("Source") ? (uint32)n->find("Source")->asInt() : 0;
        Entity* entity = spawnUnit(structures, pos, source, team, (ENpcType)typeInt);
        if (!entity)
            continue;
        GameUnitComponent* u = getComponent<GameUnitComponent>(entity);
        u->health = glm::clamp(n->find("Health") ? n->find("Health")->asFloat() : u->health, 1.0f, u->healthMax);
        u->energy = glm::clamp(n->find("Energy") ? n->find("Energy")->asFloat() : u->energy, 0.0f, u->energyMax);
        u->routeIndex = (uint8)glm::clamp(n->find("RouteIndex") ? n->find("RouteIndex")->asInt() : 0, 0, 255);
        // Resume the order without `fresh`: the same march continues on the existing lane.
        if (const AssetNode* order = n->find("Order"))
            u->orderMove(order->asVec3(), /*fresh*/ false);
        if (GameStructureComponent* barracks = structures.structureStateById(source))
            barracks->barracks.population += u->popCost;
    }
}
