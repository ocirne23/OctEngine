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

// Units inside the view frustum and within maxDist, for the overhead labels - anything off screen
// or too far to read would be projected and thrown away, so it is never fetched. The hits are
// filtered straight out of the traversal into `out` (no intermediate buffer: the labels job may
// park on another thread).
void NpcSystem::queryVisibleUnits(const Camera& camera, float maxDist, oc::vector<Entity*>& out)
{
    ProfileScope scope("Npc visible units (query)", EProfileCategory::Game);
    out.clear();
    const glm::dvec3 cameraPos(camera.position);
    // The renderer's current view-projection is the frustum this frame is drawn with; the spatial
    // index wants it camera-relative (exact at any world scale).
    const Frustum world(Globals::rendererVK.getCenterViewProj());
    Globals::spatialIndex.forEachInFrustum(rebaseFrustum(world, cameraPos), cameraPos, maxDist,
        SpatialLayer_Render, [&](uint64 user)
    {
        Entity* entity = reinterpret_cast<Entity*>(user);
        if (hasComponent<GameUnitComponent>(entity))
            out.push_back(entity);
    });
}

// A World root is a unit when it carries a GameUnitComponent and is not a puppet (the player
// capsules carry the component as puppets and are never units).
static bool isUnitRoot(Entity* entity)
{
    if (!hasComponent<GameUnitComponent>(entity))
        return false;
    return !getComponent<GameUnitComponent>(entity)->puppet;
}

// Every unit in the world - for save/load (which must persist units the camera cannot see) and
// the profiling scenario's select-all. A walk of the World's root list, not a spatial query.
void NpcSystem::queryAllUnits(oc::vector<Entity*>& out)
{
    out.clear();
    for (const EntityPtr& root : Globals::world.rootEntities())
        if (isUnitRoot(root.get()))
            out.push_back(root.get());
}

int NpcSystem::countUnits()
{
    return GameUnitComponent::liveCount(); // spawn/destroy edges on the component - no walk
}

void NpcSystem::clear()
{
    // Teardown: the whole World goes - every root, whatever it is. The other holders dropped
    // their EntityPtrs before this (see ~GameMatch), so the World's batch release is the last
    // reference and the destruction fans out over the job system.
    Globals::world.clearRootEntities();
    discardQueued();
}

// The load path's despawn: every unit and projectile root, nothing else (the structures were just
// rebuilt by loadFrom, and the ground / terrain / player stay). Owning copies are collected FIRST -
// removeRootEntity erases from the list being walked - and released as one parallel batch.
// Puppets are never units (isUnitRoot).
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
    // Drop any queued reports/requests the removed actors left behind, so stale deaths cannot
    // decrement (or stale requests spawn into) a world that has been reset (load/teardown paths).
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

// (packColor comes from Structures.ixx, shared by every Game implementation unit.)

// A unit spawn point on a ring around a building, on the first of 8 probed angles whose cell is
// free of structures (and inside the arena bounds) - units must never spawn INSIDE the building.
// With a preferred direction (the barracks' first waypoint) the probe starts THERE and fans out
// to both sides (+45, -45, +90, ...), so the unit spawns facing its route; without one the start
// angle is random.
static glm::vec3 freeSpawnPointAround(const StructureSystem& structures, const glm::vec3& center,
    float ringRadius, const glm::vec2* preferDirXZ = nullptr)
{
    const bool directed = preferDirXZ && glm::dot(*preferDirXZ, *preferDirXZ) > 1e-6f;
    const float start = directed ? std::atan2(preferDirXZ->y, preferDirXZ->x)
                                 : glm::linearRand(0.0f, glm::two_pi<float>());
    // 1 m over the ground: the y = 0 plane on the flat maps, the terrain under the point in the sandbox world.
    const auto onGround = [&](float x, float z) { return glm::vec3(x, structures.groundHeightAt(x, z, center.y) + 1.0f, z); };
    // Rings farther out when the near one is full (walls and walkways around the barracks), and a WALKWAY DECK as the
    // last choice: the unit spawns ON it (1 m over its origin), never inside the scaffold.
    constexpr int c_rings = 4;
    constexpr float c_ringStep = 2.0f;
    for (int ring = 0; ring < c_rings; ++ring)
        for (int k = 0; k < 8; ++k)
        {
            // k -> 0, +1, -1, +2, -2, +3, -3, +4 steps of 45 degrees from the start angle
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
    // The strike's sound, on every role (a client adds the server's beams here too): the shot at the muzzle, the hit on the
    // victim (an arrow's when it arrives: drawBeams).
    if (kind == EBeamKind::Turret)
        GameSound::post(EGameSound::TurretFire, from);
    else if (kind == EBeamKind::MeleeHit)
        GameSound::post(EGameSound::MeleeHit, to);
    // No impact flash: the VICTIM lights itself on the health drop (GameUnitComponent's hurt
    // light), on every role. The turret's muzzle light is drawn off the beam itself.
}

void NpcSystem::drawBeams(float deltaSec)
{
    // Ages every beam, and draws the MELEE HIT: one line striker -> victim, plus one faint strand beside it, fading.
    // The turret's column is LIGHT RECORDS: drawBeamLights adds them, later in the frame.
    // An ARROW flies from -> to over its life on its arc (a parabola, Beam::arc over the straight line at the middle:
    // higher over a wall in the way, StructureSystem::arrowArc), nose first: one pooled arrow.pre entity each; on arrival
    // the hit's sound plays (the authority lands the damage then).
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
        const glm::vec3 lift(0.0f, 0.5f, 0.0f); // out of the ground, through the bodies' middles
        Globals::rendererVK.addDebugLine(b.from + lift, b.to + lift,
            packColor(glm::vec3(1.0f, 0.8f, 0.45f) * (0.25f + 0.75f * fade)));
        Globals::rendererVK.addDebugLine(b.from + lift, b.to + lift + glm::vec3(0.0f, 0.15f, 0.0f),
            packColor(glm::vec3(1.0f, 0.5f, 0.2f) * (0.15f + 0.5f * fade)));
    }
    oc::erase_if(m_beams, [](const Beam& b) { return b.ttl <= 0.0f; });
    for (size_t k = arrows; k < m_arrowPool.size(); ++k) // the pool's idle arrows
        m_arrowPool[k]->setEnabled(false);
}

// THE TURRET STRIKES' LIGHT: a COLUMN OF LIGHT from the muzzle to the victim - a BeamLight (the Beacon's beam in small):
// a glowing column in the air that lights what is around it, fading and thinning over the lifetime - plus the MUZZLE
// FLASH, one point light at the muzzle, fading with it. The fog apply draws the column (one of the frame's
// RendererState::MAX_BEAM_COLUMNS; with the fog off only its light on surfaces shows).
// CALLED FROM GameMatch::update, not from the windowed input pass: a light record added before the renderer's
// begin-frame job is reset by it (the same rule as StructureSystem::drawLightLinks).
void NpcSystem::drawBeamLights() const
{
    constexpr float c_columnRange = 6.0f; // m around the column that it lights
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
        return nullptr; // the prefab must carry Component GameUnit
    entity->setName(c_npcNames[(int)type]);
    Globals::world.addRootEntity(entity);
    unit->team = team;
    GameUnitComponent::applyTeamTint(*entity); // own-team units read green
    unit->sourceId = sourceId;
    unit->popCost = (uint8)glm::clamp(structures.unitPopulation((int)type), 0, 255);
    unit->buildCost = structures.unitSpawnEnergy((int)type);
    if (ForceComponent* fc = getComponent<ForceComponent>(entity.get()))
        fc->emitter.setTeam(team); // prefabs author team 1 - units carry their builder's team
    // A BARRACKS unit is a FOLLOWER: it goes with its team's nearest player (GameMatch::tickFollowers), no route.
    if (sourceId != 0 && structures.structureIndexById(sourceId) >= 0)
    {
        m_followers.push_back(entity);
        // x "Barracks unit health (x)": the player's own army is far tougher than the demons of its type.
        unit->healthMax *= glm::max(Globals::settings.game.structures.barracksUnitHealthMult, 0.01f);
        unit->health = unit->healthMax;
        // x "Barracks unit damage (x)": its melee hits on units and on structures (the barracks types are all melee).
        const float damageMult = glm::max(Globals::settings.game.structures.barracksUnitDamageMult, 0.0f);
        unit->attackDamage *= damageMult;
        unit->structureDamage *= damageMult;
        // THE FRIEND LAYER: the gate's collider leaves it out of its mask (gate.pre), so the own army walks through the
        // gates like the players do. The prefabs are the demons' too, so the layer is set here, per body.
        if (const PhysicsComponent* pc = getComponent<PhysicsComponent>(entity.get()); pc && pc->body.isValid())
        {
            const uint64 friendBit = PhysicsLayers::bit("Friend");
            int index = 0;
            while (index < 63 && (friendBit >> index) != 1ull)
                ++index;
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetLayer, glm::vec3((float)index, 0.0f, 0.0f));
        }
    }
    return entity.get(); // owned by the World's root list (m_followers holds the barracks ones too)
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
    // The entity creations fan out over the job system; everything below the batch is the same
    // per-unit fixup spawnUnit does, minus the route copy (loose units have no owning barracks) -
    // cheap component writes, kept serial on main.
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
            continue; // the prefab must carry Component GameUnit; the stray dies with the batch
        const LooseSpawn& s = spawns[i];
        entity->setName(c_npcNames[(int)s.type]);
        unit->team = s.team;
        GameUnitComponent::applyTeamTint(*entity);
        unit->sourceId = 0;
        if (ForceComponent* fc = getComponent<ForceComponent>(entity.get()))
            fc->emitter.setTeam(s.team); // prefabs author team 1 - units carry their spawner's team
        if (s.hasOrder)
            unit->orderMove(s.orderDest);
        // PARKED AT SPAWN while the SIM LOD selects: loose units (waves, ambient) spawn far from
        // every player, in blobs that overlap - a live body there took box3d's push-out and, never
        // steered (unselected) and frictionless, coasted away. Disabled from the first step, the
        // far tick walks them by teleport and the World's wake edge enables them (velocities
        // zeroed) once a player is near. The queue applies before the next step, so the body
        // never simulates a single step here. (The bubble needs nothing: it spawns dark and the
        // World's gate switches it on only once the unit has a tier close enough.)
        if (Globals::world.simLodActive())
            if (PhysicsComponent* pc = getComponent<PhysicsComponent>(entity.get()))
                pc->park(/*disable*/ true);
        Globals::world.addRootEntity(oc::move(entity)); // the root list is the owner - no roster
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

void NpcSystem::fireBallistaBolt(const glm::vec3& from, const glm::vec3& velocity, uint8 team)
{
    if (const EntitySpawnTemplate* bolt = ballistaBoltTemplate())
        fireShot(*bolt, from, velocity, team);
}

void NpcSystem::fireMageFireball(const glm::vec3& from, const glm::vec3& velocity, uint8 team)
{
    shellTemplate(false);
    if (const EntitySpawnTemplate* fireball = m_shellTemplates[4].get())
        fireShot(*fireball, from, velocity, team);
}

void NpcSystem::fireCannonShell(const glm::vec3& from, const glm::vec3& velocity, uint8 team)
{
    if (const EntitySpawnTemplate* shell = cannonShellTemplate())
        fireShot(*shell, from, velocity, team);
    GameSound::post(EGameSound::LobFired, from, 1.4f, 1.5f);
}

void NpcSystem::fireShot(const EntitySpawnTemplate& shell, const glm::vec3& from,
    const glm::vec3& velocity, uint8 team)
{
    // Named by its prefab (gameEnemyShot / gameEnemyLob) - no per-shot rename, which was two
    // more allocations in the name registry for a name nothing reads.
    EntityPtr shot = Globals::world.spawnTemplate(shell, Transform(from), true);
    if (!shot)
        return;
    Globals::world.addRootEntity(shot);
    if (GameProjectileComponent* proj = getComponent<GameProjectileComponent>(shot.get()))
    {
        proj->team = team;
        if (ForceComponent* fc = getComponent<ForceComponent>(shot.get()))
            fc->emitter.setTeam(team);
    }
    if (PhysicsComponent* pc = getComponent<PhysicsComponent>(shot.get()))
        pc->body.setLinearVelocity(velocity); // main thread pre-physics: direct setter sanctioned
    // Owned by the World's root list - no roster.
}

void NpcSystem::service(StructureSystem& structures)
{
    ProfileScope scope("Npc service", EProfileCategory::Game);
    GameNpcSettings& npc = Globals::settings.game.npc;
    // FAR TICK: units the SIM LOD did not select (no tier stamp on their spatial entry - beyond
    // the outer radius of every player, body disabled, never visited by the pass) walk their
    // orders by teleport instead, every "Far tick interval" of sim time. Runs BEFORE world.update on
    // main and joins here, so no far-ticked unit is ever touched by the pass in the same window.
    if (Globals::world.simLodActive())
    {
        m_farAccum += float(Globals::time.getSimDeltaSec());
        // Not on a physics-step frame that a step-free frame follows (JobSystem::deferFromPhysicsFrame):
        // the accumulated time carries over, so the deferred tick just covers a little more.
        // A walk of the World's root list (every unit is a root; non-units are skipped per
        // element) - the list only mutates on main, and this joins before service returns.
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
                        continue; // structures, rocks, shots, player capsules (puppets)
                    GameUnitComponent* unit = getComponent<GameUnitComponent>(e);
                    // THE VOID KILL RUNS FIRST, on every unit, before either skip below.
                    // A unit that fell off the world keeps falling as long as its body is live,
                    // and it ends up somewhere nothing visits: OUT of the spatial index (the
                    // isValid skip), or holding a stale tier stamp (the selected skip) while the
                    // entity pass no longer reaches it. Either way updateFar's own voidY test was
                    // unreachable and the body sank forever. This walk is the one thing that sees
                    // every unit, so the check belongs here.
                    if (unit->alive() && e->pos.y < Globals::settings.game.unitParams.voidY)
                    {
                        unit->kill(*e);
                        continue;
                    }
                    // The entity pass owns a unit it will TICK: a current tier stamp, or a fresh
                    // (never stamped) one inside the balls by distance. NOT the Main (on-screen)
                    // stamp: a visible unit beyond the outer radius is walked but dormant there,
                    // so skipping on it froze every far unit the camera could see.
                    if (!e->getSpatialEntry().isValid())
                        continue;
                    const SpatialHandle handle = e->getSpatialEntry().handle();
                    if (Globals::spatialIndex.getPassMaskExact(handle) & SpatialPassBits_UpdateTiers)
                        continue;
                    if (!Globals::spatialIndex.hasStamp(handle, ESpatialPass::UpdateTier2)
                        && Globals::world.simLodDistanceTier(e->pos) < 3)
                        continue; // fresh and near a player: the pass ticks it by distance until the job stamps it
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
    // STUCK units asking for a planned lane to their destination. The area limiter inside
    // requestSeedPath collapses a jammed group into ONE plan (and caps plans per frame), so this
    // loop is safe to feed with every request that arrived during the pass.
    GameUnitComponent::takeSeedRequests(m_seedScratch);
    for (const GameUnitComponent::SeedRequest& r : m_seedScratch)
        Globals::navSystem.requestSeedPath(r.team, r.from, r.to,
            r.stuck ? npc.stuckLaneSpeed : npc.orderLaneSpeed, npc.laneWidth);
    // Units the BARRACKS decided to produce during the pass (their component paid the energy,
    // claimed the roster slot and set the cooldown - this only performs the entity spawn). A
    // failed spawn refunds the cost and the slot.
    GameStructureComponent::takeSpawnRequests(m_spawnScratch);
    ProfileScope spawnScope("Npc barracks spawns", EProfileCategory::Game);
    for (const uint32 barracksId : m_spawnScratch)
    {
        const int index = structures.structureIndexById(barracksId);
        if (index < 0)
            continue; // the barracks died between deciding and servicing - its units died with it
        const StructureSystem::Ref& s = structures.structures()[index];
        const ENpcType unitType = (ENpcType)glm::min((int)s.state->barracks.unitType, (int)ENpcType::Count - 1);
        // A barracks ON THE SHIP makes no unit while the ship is in the air (not landed): refunded like a failed spawn,
        // so its build bar stays full and the unit comes out the moment the ship has landed.
        // A random free side: the unit then goes to its team's nearest player (GameMatch::tickFollowers).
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
    // Lightning the TURRETS fired (their component paid the energy, set the cooldown and landed
    // the hitscan damage): only the beam visual is left to add.
    m_newBeams.clear();
    GameStructureComponent::takeTurretFireRequests(m_turretFireScratch);
    for (const GameStructureComponent::TurretFireRequest& request : m_turretFireScratch)
        addBeam(request.from, request.target + glm::vec3(0.0f, 0.8f, 0.0f), EBeamKind::Turret);
    // Melee swings that landed during the pass (the component applied the damage): the visual.
    GameUnitComponent::takeHits(m_hitScratch);
    for (const GameUnitComponent::HitRecord& hit : m_hitScratch)
        addBeam(hit.from, hit.to, EBeamKind::MeleeHit);

    // Shots the RANGED units asked for during the pass (spawning is main-thread only).
    GameUnitComponent::takeFireRequests(m_fireScratch);
    ProfileScope fireScope("Npc fire requests", EProfileCategory::Game);
    for (const GameUnitComponent::FireRequest& request : m_fireScratch)
    {
        const glm::vec3 from = request.from + glm::vec3(0.0f, 0.8f, 0.0f);
        glm::vec3 dir = (request.target + glm::vec3(0.0f, 1.0f, 0.0f)) - from;
        const float len = glm::length(dir);
        if (len <= 1e-3f)
            continue;
        // ShotKind picks the shell: 0 = the spitter's direct shot, 1 = the lobber's slow SPLASH
        // shell (enemyLob.pre: SplashRadius - the projectile's contact damages everything in it),
        // 2 = the SPAWNER: no shell at all - a loose Swarm body is born beside it, on the side
        // facing its target (it holds at StandoffRange like any ranged unit, so "in range" = the
        // same gate the fire timer uses).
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
        // THE LOB is a real ARC onto the target's place: the flight time = the distance / "Lobber shot speed", at least
        // 0.8 s and long enough for a launch 45 degrees up or steeper (it goes over a wall in front of the target), the
        // vertical speed solved for the gravity. (A straight shot at that speed fell short of everything but a near target.)
        const glm::vec3 start = from + glm::vec3(0.0f, 0.6f, 0.0f);
        const glm::vec2 flat(request.target.x - start.x, request.target.z - start.z);
        const float dist = glm::length(flat), rise = request.target.y - start.y;
        const float gravity = glm::max(-Globals::settings.physics.gravity.y, 0.1f);
        const float time = glm::max(glm::max(dist / glm::max(npc.lobberShotSpeed, 1.0f), 0.8f), std::sqrt(glm::max(2.0f * (dist - rise) / gravity, 0.0f)));
        const glm::vec2 horizontal = flat / time;
        fireShot(*shell, start, glm::vec3(horizontal.x, (rise + 0.5f * gravity * time * time) / time, horizontal.y), request.team);
    }
    fireScope.stop();
    // Each reported death frees its population on its spawner - the tally is maintained by the
    // spawn/death edges instead of by recounting units every frame.
    GameUnitComponent::takeDeaths(m_deathScratch);
    for (const GameUnitComponent::DeathRecord& death : m_deathScratch)
        if (GameStructureComponent* barracks = structures.structureStateById(death.sourceId))
            barracks->barracks.population = glm::max(barracks->barracks.population - (int)death.popCost, 0);
}

void NpcSystem::saveUnits(AssetNode& root) const
{
    // The World's root list is the source (queryAllUnits): puppets - player capsules - are
    // already excluded there, so players are never saved.
    oc::vector<Entity*> units;
    queryAllUnits(units);
    for (Entity* entity : units)
    {
        const GameUnitComponent* u = getComponent<GameUnitComponent>(entity);
        int type = (int)ENpcType::Grunt; // the prefab variant, recovered from the entity name
        for (int t = 0; t < (int)ENpcType::Count; ++t)
            if (oc::string_view(entity->getName()) == c_npcNames[t])
                type = t;
        // ONLY NON-DEFAULT VALUES are written (a co-op save holds tens of thousands of units):
        // every key below has a load fallback that restores the same state when it is missing -
        // team 1, a fresh spawn's full health / battery, no spawner, route start. Type and
        // Position are the two keys every unit carries (the type names the prefab: explicit).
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
        // The standing MOVE ORDER is what makes a co-op WAVE unit a wave unit - there is no
        // per-unit `ambient` flag any more, so without it a loaded wave stopped where it stood and
        // held its patch like ambient scatter. Transient WANDER strolls are deliberately skipped:
        // they time out in seconds, and restoring one would pin an idler to a stale spot.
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
    // THE FALLBACKS BELOW ARE THE SAVE'S DEFAULTS: saveUnits omits every key whose value the
    // fallback restores (team 1, the fresh spawn's full health / battery, source 0, route index
    // 0), so a missing key is the common case, not an old save. Type and Position are always
    // written. Keep the two in step.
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
        // Resume the march (co-op wave units, and any player-ordered unit). NOT `fresh`: this is
        // the same order continuing, not a new one, so it keeps following whatever lane exists -
        // the units re-request their own on their normal timers. `orderMove` re-clears routeIndex,
        // which is what an ordered unit saved anyway. Older saves have no key and stay AI-driven.
        if (const AssetNode* order = n->find("Order"))
            u->orderMove(order->asVec3(), /*fresh*/ false);
        if (GameStructureComponent* barracks = structures.structureStateById(source))
            barracks->barracks.population += u->popCost;
    }
}
