module Entity;

import Core;
import Core.glm;
import Core.Transform;
import :Entity;
import Force;
import Physics;
import Spatial;

static std::mutex g_structureEventMutex;
static oc::vector<uint32> g_spawnRequests;
static oc::vector<GameStructureComponent::TurretFireRequest> g_turretFire;

static void atomicSubClamped(float& value, float amount)
{
    oc::atomic_ref<float> ref(value);
    float cur = ref.load(oc::memory_order_relaxed);
    float next;
    do { next = glm::max(cur - amount, 0.0f); } while (!ref.compare_exchange_weak(cur, next));
}

static void atomicAdd(float& value, float amount)
{
    oc::atomic_ref<float> ref(value);
    float cur = ref.load(oc::memory_order_relaxed);
    while (!ref.compare_exchange_weak(cur, cur + amount)) {}
}

void GameStructureComponent::takeSpawnRequests(oc::vector<uint32>& outStructureIds)
{
    const std::lock_guard<std::mutex> lock(g_structureEventMutex);
    outStructureIds.swap(g_spawnRequests);
    g_spawnRequests.clear();
}

void GameStructureComponent::takeTurretFireRequests(oc::vector<TurretFireRequest>& out)
{
    const std::lock_guard<std::mutex> lock(g_structureEventMutex);
    out.swap(g_turretFire);
    g_turretFire.clear();
}

static oc::vector<GameStructureComponent::GunShotRequest> g_gunShots;

void GameStructureComponent::takeGunShotRequests(oc::vector<GunShotRequest>& out)
{
    const std::lock_guard<std::mutex> lock(g_structureEventMutex);
    out.swap(g_gunShots);
    g_gunShots.clear();
}

void GameStructureComponent::turnGun(Entity& entity, GunData& g, float deltaSec)
{
    const float step = glm::radians(glm::max(Globals::settings.game.structures.cannonTurnRate, 1.0f)) * deltaSec;
    const float aim = g.aim + glm::clamp(g.aimGoal - g.aim, -step, step);
    if (aim == g.aim)
        return;
    const glm::quat facing = entity.rot * glm::angleAxis(-g.aim, glm::vec3(0.0f, 1.0f, 0.0f));
    g.aim = aim;
    entity.rot = facing * glm::angleAxis(aim, glm::vec3(0.0f, 1.0f, 0.0f));
}

// THE GUN (Munitions.md): the reload (by the crew at the gun), the target search every c_seekSeconds (a sphere query, the
// wall probe and the lob rays: rays are legal in the entity pass, Physics CONTEXT.md), the turn, and the shot when the turn
// is on the target. Writes only this entity and its own stores; the projectile goes out as a GunShotRequest.
void GameStructureComponent::tickGun(Entity& entity, float deltaSec)
{
    const GameStructureSettings& set = Globals::settings.game.structures;
    const bool ballista = gun.ballista != 0;
    const float gravity = glm::max(-Globals::settings.physics.gravity.y, 0.1f);
    const int crewFull = glm::max(set.cannonCrew, 1);
    const float range = glm::max(ballista ? set.ballistaRange : set.cannonRange, 1.0f);
    const float minRange = ballista ? 0.0f : glm::clamp(set.cannonMinRange, 0.0f, range * 0.9f);
    const float halfArc = glm::radians(glm::clamp(ballista ? set.ballistaArcDeg : set.cannonArcDeg, 1.0f, 360.0f) * 0.5f);
    const float cosHalfArc = std::cos(halfArc);
    const float interval = glm::max(ballista ? set.ballistaFireInterval : set.cannonFireInterval, 0.1f);
    const float muzzleHeight = ballista ? 0.45f : 0.55f, muzzleOut = ballista ? 1.3f : 1.65f; // cannon.pre's Mouth, ballista.pre's Tip
    const auto tierPick = [this](const float (&v)[2]) { return tier == 0 ? 1.0f : v[tier < 2 ? 0 : 1]; };
    constexpr float c_seekSeconds = 0.2f, c_aimTolerance = 0.05f;
    // Lob to `aim` from `muzzle`. Attempts firstAttempt .. c_attempts-1 each fly 1.3x longer; the lowest with a clear arc (every
    // c_clearSteps ray against the static world) wins. The shell starts c_launchAhead along its own arc.
    constexpr int c_attempts = 5, c_clearSteps = 12;
    constexpr float c_shellRadius = 0.35f, c_launchAhead = 1.0f, c_landClear = 1.5f;
    const uint64 clearMask = PhysicsLayers::bit("Default") | PhysicsLayers::bit("Gate") | PhysicsLayers::bit("Terrain");
    struct Lob { glm::vec3 start, velocity; };
    const auto planLob = [&](const glm::vec3& muzzle, const glm::vec3& aim, int firstAttempt, Lob& out) -> bool
    {
        const glm::vec2 flat(aim.x - muzzle.x, aim.z - muzzle.z);
        const float dist = glm::length(flat);
        const float rise = aim.y - muzzle.y;
        float time = glm::max(glm::max(dist / glm::max(set.cannonShotSpeed, 1.0f), 1.0f), std::sqrt(glm::max(2.0f * (dist - rise) / gravity, 0.0f)));
        for (int attempt = 0; attempt < firstAttempt; ++attempt)
            time *= 1.3f;
        for (int attempt = firstAttempt; attempt < c_attempts; ++attempt, time *= 1.3f)
        {
            const glm::vec2 horizontal = dist > 1e-3f ? flat / time : glm::vec2(0.0f);
            const float vertical = (rise + 0.5f * gravity * time * time) / time;
            const auto arcAt = [&](float t) { return muzzle + glm::vec3(horizontal.x * t, vertical * t - 0.5f * gravity * t * t, horizontal.y * t); };
            const float startTime = glm::min(c_launchAhead / glm::max(glm::length(glm::vec3(horizontal.x, vertical, horizontal.y)), 0.1f), time * 0.25f);
            const float landSpeed = glm::length(glm::vec3(horizontal.x, vertical - gravity * time, horizontal.y));
            const float endTime = glm::max(time - c_landClear / glm::max(landSpeed, 0.1f), startTime);
            const glm::vec3 low(0.0f, c_shellRadius, 0.0f);
            bool blocked = false;
            glm::vec3 prev = arcAt(startTime) - low;
            for (int k = 1; k <= c_clearSteps && !blocked; ++k)
            {
                const glm::vec3 next = arcAt(startTime + (endTime - startTime) * (float)k / c_clearSteps) - low;
                blocked = Globals::physics.castRayClosest(prev, next - prev, clearMask, nullptr, true).hit;
                prev = next;
            }
            if (!blocked)
            {
                out = { arcAt(startTime), glm::vec3(horizontal.x, vertical - gravity * startTime, horizontal.y) };
                return true;
            }
        }
        return false;
    };
    // Aim point: the target, or with a wall on the gun's side, a point "Aim past a wall" farther along the line (outWall: the
    // shot then also starts at a higher lob).
    const uint64 wallMask = PhysicsLayers::bit("Default") | PhysicsLayers::bit("Gate");
    const auto aimPointFor = [&](const glm::vec3& from, const glm::vec3& target, bool& outWall)
    {
        constexpr float c_wallNear = 3.0f, c_probeHeight = 0.6f;
        outWall = false;
        const glm::vec2 flat(target.x - from.x, target.z - from.z);
        if (glm::length(flat) < 1e-3f)
            return target;
        const glm::vec2 dir = glm::normalize(flat);
        const glm::vec3 probe = target + glm::vec3(0.0f, c_probeHeight, 0.0f);
        outWall = Globals::physics.castRayClosest(probe, glm::vec3(-dir.x, 0.0f, -dir.y) * c_wallNear, wallMask, nullptr, true).hit;
        return outWall ? target + glm::vec3(dir.x, 0.0f, dir.y) * glm::max(set.cannonAimPastWall, 0.0f) : target;
    };

    const int manned = set.carriers ? glm::min((int)gun.manned, crewFull) : crewFull;
    if (manned == 0)
    {
        gun.hasTarget = 0;
        return;
    }
    gun.reload = glm::max(gun.reload - deltaSec * (float)manned / (float)crewFull, 0.0f);
    const glm::quat facing = entity.rot * glm::angleAxis(-gun.aim, glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::vec3 pos = entity.pos;
    gun.seek -= deltaSec;
    if (gun.seek <= 0.0f)
    {
        gun.seek = c_seekSeconds;
        const glm::vec3 fwd3 = facing * glm::vec3(0.0f, 0.0f, -1.0f); // an entity's forward is -Z
        const glm::vec2 fwd = glm::length(glm::vec2(fwd3.x, fwd3.z)) > 1e-4f ? glm::normalize(glm::vec2(fwd3.x, fwd3.z)) : glm::vec2(0.0f, -1.0f);
        // The c_candidates nearest enemies in the arc; the first a lob can reach is the target. None: the gun holds.
        constexpr int c_candidates = 4;
        struct Candidate { float distSq; Entity* entity; };
        Candidate nearest[c_candidates];
        int count = 0;
        Entity* strongest = nullptr;
        float strongestHealth = -1.0f, strongestDistSq = FLT_MAX;
        bool strongestShielded = false;
        Globals::spatialIndex.forEachInSphere(glm::dvec3(pos), range, SpatialLayer_Render, [&](uint64 user)
        {
            Entity* other = reinterpret_cast<Entity*>(user);
            const GameUnitComponent* u = getComponent<GameUnitComponent>(other);
            if (!u || u->puppet || u->team == team || !u->alive())
                return;
            const glm::vec2 d(other->pos.x - pos.x, other->pos.z - pos.z);
            const float distSq = glm::dot(d, d);
            if (distSq >= range * range || distSq < minRange * minRange)
                return;
            if (glm::dot(d, fwd) < cosHalfArc * std::sqrt(distSq))
                return; // outside the arc
            // Ballista rank: a shielded unit, then the strongest (highest healthMax), then the nearer one.
            const bool shielded = ballista && getComponent<ForceComponent>(other) != nullptr && !u->shieldGone();
            if (shielded != strongestShielded ? shielded
                : u->healthMax > strongestHealth || (u->healthMax == strongestHealth && distSq < strongestDistSq))
            {
                strongest = other;
                strongestShielded = shielded;
                strongestHealth = u->healthMax;
                strongestDistSq = distSq;
            }
            if (count == c_candidates && distSq >= nearest[c_candidates - 1].distSq)
                return;
            int k = glm::min(count, c_candidates - 1);
            count = glm::min(count + 1, c_candidates);
            for (; k > 0 && nearest[k - 1].distSq > distSq; --k)
                nearest[k] = nearest[k - 1];
            nearest[k] = { distSq, other };
        });
        Entity* target = ballista ? strongest : nullptr;
        glm::vec3 aimPoint = target ? glm::vec3(target->pos) : glm::vec3(0.0f);
        for (int k = 0; k < count && !target; ++k)
        {
            const glm::vec3 to = nearest[k].entity->pos - pos;
            const glm::vec2 dir = glm::length(glm::vec2(to.x, to.z)) > 1e-4f ? glm::normalize(glm::vec2(to.x, to.z)) : fwd;
            const glm::vec3 muzzle = pos + glm::vec3(dir.x * muzzleOut, muzzleHeight, dir.y * muzzleOut);
            bool behindWall = false;
            const glm::vec3 point = aimPointFor(pos, nearest[k].entity->pos, behindWall);
            Lob lob;
            if (planLob(muzzle, point, c_attempts - 1, lob))
            {
                target = nearest[k].entity;
                aimPoint = point;
                gun.pastWall = behindWall ? 1 : 0;
            }
        }
        gun.hasTarget = target ? 1 : 0;
        if (target)
        {
            gun.targetX = aimPoint.x;
            gun.targetY = aimPoint.y;
            gun.targetZ = aimPoint.z;
            const glm::vec3 local = glm::inverse(facing) * (target->pos - pos);
            gun.aimGoal = glm::clamp(std::atan2(-local.x, -local.z), -halfArc, halfArc);
        }
    }
    turnGun(entity, gun, deltaSec);
    if (!gun.hasTarget || gun.reload > 0.0f || store[3] < 1.0f || glm::abs(gun.aimGoal - gun.aim) > c_aimTolerance)
        return;
    const glm::vec3 targetPos(gun.targetX, gun.targetY, gun.targetZ);
    const glm::vec3 aimed3 = entity.rot * glm::vec3(0.0f, 0.0f, -1.0f);
    const glm::vec2 fwd = glm::length(glm::vec2(aimed3.x, aimed3.z)) > 1e-4f ? glm::normalize(glm::vec2(aimed3.x, aimed3.z)) : glm::vec2(0.0f, -1.0f);
    const glm::vec3 muzzle = pos + glm::vec3(fwd.x * muzzleOut, muzzleHeight, fwd.y * muzzleOut);
    GunShotRequest shot;
    shot.team = team;
    if (ballista)
    {
        // Bolt: straight at the target's place of the last search, vertical raised for gravity. THE TIER: more units
        // pierced, a faster reload ("Game/Tiers").
        const glm::vec3 to = targetPos - muzzle;
        const float time = glm::max(glm::length(to) / glm::max(set.ballistaBoltSpeed, 5.0f), 0.05f);
        shot.from = muzzle;
        shot.velocity = to / time;
        shot.velocity.y += 0.5f * gravity * time;
        shot.bolt = 1;
        shot.pierce = tier == 0 ? (uint8)0 : (uint8)glm::clamp(set.ballistaTierPierce[tier < 2 ? 0 : 1], 0, 255);
        gun.reload = interval * tierPick(set.ballistaTierReload);
        gun.seek = 0.0f; // the next target at once: this one may be dead
    }
    else
    {
        // Lowest clear lob. Past a wall it starts higher. None: hold the shot and search again at once. THE TIER: a stronger
        // shell (its damage and splash) and a faster reload ("Game/Tiers").
        Lob lob;
        const int highFirst = gun.pastWall ? glm::clamp(set.cannonWallLobSteps, 0, c_attempts - 1) : 0;
        if (!planLob(muzzle, targetPos, highFirst, lob) && (highFirst == 0 || !planLob(muzzle, targetPos, 0, lob)))
        {
            gun.seek = 0.0f;
            return;
        }
        shot.from = lob.start;
        shot.velocity = lob.velocity;
        shot.power = tierStat();
        gun.reload = interval * tierPick(set.cannonTierReload);
    }
    store[3] -= 1.0f; // (the munitions store: its own, no other writer during the pass)
    const std::lock_guard<std::mutex> lock(g_structureEventMutex);
    g_gunShots.push_back(shot);
}

void GameStructureComponent::spawn(Entity& entity, const SpawnInfo& info, const Transform& base)
{
    team = (uint8)info.team;
    health = healthMax = info.healthMax;
    invulnerable = info.invulnerable ? 1 : 0;
    alwaysDisplayHealth = info.alwaysDisplayHealth ? 1 : 0;
    alwaysShowResources = info.alwaysShowResources ? 1 : 0;
    meleeRadius = info.meleeRadius;
}

void GameStructureComponent::update(Entity& entity, float deltaSec)
{
    const bool client = Globals::networkManager.role() == ENetRole::Client;
    if (client && machineKind != EMachineKind::Searchlight)
        return;
    // A foreign bubble over the point drains health by depth in it.
    if (!invulnerable && !client)
    {
        const ForceSystem::FieldSample territory = Globals::forceSystem.sampleBakedField(entity.pos, team);
        if (territory.valid && territory.inside && territory.owningTeam != (uint32)team)
        {
            const float iso = glm::max(Globals::forceSystem.getParams().isoThreshold, 1e-3f);
            const float depth = glm::clamp(territory.field / iso - 1.0f, 0.0f, 1.0f);
            fieldDrain(params.fieldDamageRate * depth * deltaSec);
        }
    }

    if (blueprint)
		return; // the game doesn't tick blueprints

    if (machineKind == EMachineKind::Gun)
    {
        entity.setProfiled();
        tickGun(entity, deltaSec);
    }
    else if (machineKind == EMachineKind::Barracks)
    {
        entity.setProfiled(); // machineKind is stamped after spawn, so the profile latches here
        BarracksData& b = barracks;
        constexpr int c_food = NumStores - 1; // the food store is the build bar: full = a unit
        if (b.population + (int)b.spawnPop <= b.popCap && store[c_food] >= b.spawnCost - 0.01f)
        {
            store[c_food] = glm::max(store[c_food] - b.spawnCost, 0.0f);
            b.population += b.spawnPop;
            const std::lock_guard<std::mutex> lock(g_structureEventMutex);
            g_spawnRequests.push_back(structureId);
        }
    }
    else if (machineKind == EMachineKind::Medic && store[0] > 0.0f)
    {
        entity.setProfiled();
        const glm::vec3 pos = entity.pos;
        const float amount = params.medicHealRate * tierStat() * deltaSec;
        const float costMult = glm::max(params.medicHealCost, 0.0f);
        const float range = params.medicRange * tierStat();
        Globals::spatialIndex.forEachInSphere(glm::dvec3(pos), range, SpatialLayer_Render, [&](uint64 user)
        {
            Entity* other = reinterpret_cast<Entity*>(user);
            GameUnitComponent* u = getComponent<GameUnitComponent>(other);
            if (!u || u->puppet || u->team != team || !u->alive() || store[0] <= 0.0f)
                return;
            const glm::vec3 d = other->pos - pos;
            if (d.x * d.x + d.z * d.z > range * range)
                return;
            float heal = glm::min(amount, glm::max(u->healthMax - u->health, u->energyMax - u->energy));
            if (heal <= 0.0f)
                return;
            const float costPerHealth = u->healthMax > 0.0f ? u->buildCost * costMult / u->healthMax : 0.0f;
            if (costPerHealth > 0.0f)
            {
                heal = glm::min(heal, store[0] / costPerHealth);
                store[0] = glm::max(store[0] - heal * costPerHealth, 0.0f);
            }
            u->heal(heal);
        });
    }
    else if (machineKind == EMachineKind::Searchlight)
    {
        entity.setProfiled();
        SearchlightData& sl = searchlight;
        const glm::vec3 pos = entity.pos;
        const float range = params.searchlightRange * tierStat();
        constexpr float c_searchlightScan = 0.2f; // s between target scans (the cone turns at a capped rate anyway)
        sl.scanLeft -= deltaSec;
        if (sl.scanLeft <= 0.0f)
        {
            sl.scanLeft = c_searchlightScan;
            bool found = false;
            float bestDistSq = range * range;
            glm::vec3 toTarget(0.0f);
            Globals::spatialIndex.forEachInSphere(glm::dvec3(pos), range, SpatialLayer_Render, [&](uint64 user)
            {
                Entity* other = reinterpret_cast<Entity*>(user);
                const GameUnitComponent* u = getComponent<GameUnitComponent>(other);
                if (!u || u->puppet || u->team == team || !u->alive())
                    return;
                const glm::vec2 d(other->pos.x - pos.x, other->pos.z - pos.z);
                if (glm::dot(d, d) < bestDistSq)
                {
                    bestDistSq = glm::dot(d, d);
                    toTarget = other->pos - pos;
                    found = true;
                }
            });
            sl.seen = found && bestDistSq > 1e-4f ? 1 : 0;
            sl.aimX = toTarget.x;
            sl.aimY = toTarget.y;
            sl.aimZ = toTarget.z;
        }
        const bool found = sl.seen != 0;
        if (found)
        {
            const float want = std::atan2(sl.aimZ, sl.aimX);
            float diff = want - sl.yaw;
            diff -= glm::two_pi<float>() * glm::round(diff / glm::two_pi<float>());
            const float step = glm::radians(params.searchlightTurnDegPerSec) * deltaSec;
            sl.yaw += glm::clamp(diff, -step, step);
            // THE PITCH: the cone's LOWER EDGE on the nearest enemy, so the light covers it and all the ground beyond it. The
            // enemy stands a little inside the edge (c_edgeShare of the half angle under the axis), or it would flicker out.
            constexpr float c_edgeShare = 0.8f;
            const float half = glm::radians(glm::clamp(params.searchlightHalfAngleDeg, 1.0f, 85.0f));
            const float flat = glm::max(std::sqrt(sl.aimX * sl.aimX + sl.aimZ * sl.aimZ), 0.5f);
            const float down = std::atan2(towerTop(SearchlightLampHeight, tier) - sl.aimY, flat); // to the enemy, below the horizontal
            const float wantPitch = glm::clamp(down - c_edgeShare * half, glm::radians(-30.0f), glm::radians(80.0f));
            sl.pitch += glm::clamp(wantPitch - sl.pitch, -step, step);
        }
        const float cost = params.searchlightEnergyPerSec * deltaSec;
        const bool pays = client ? store[0] > 0.01f : store[0] >= cost;
        sl.lit = found && pays ? 1 : 0;
        if (sl.lit && !client)
            store[0] -= cost;
    }
    else if (machineKind == EMachineKind::Turret)
    {
        entity.setProfiled();
        // The store is the reload bar: capacity = one shot.
        if (store[0] >= capacity[0] - 0.01f)
        {
            const glm::vec3 pos = entity.pos;
            Entity* target = nullptr;
            const float range = params.turretRange * tierStat();
            float bestDistSq = range * range;
            Globals::spatialIndex.forEachInSphere(glm::dvec3(pos), range,
                SpatialLayer_Render, [&](uint64 user)
            {
                Entity* other = reinterpret_cast<Entity*>(user);
                const GameUnitComponent* u = getComponent<GameUnitComponent>(other);
                if (!u || u->puppet || u->team == team || !u->alive() || !u->solid)
                    return; // known gap: turrets never target player capsules
                const glm::vec3 d = other->pos - pos;
                if (glm::dot(d, d) < bestDistSq)
                {
                    bestDistSq = glm::dot(d, d);
                    target = other;
                }
            });
            if (target)
            {
                store[0] = glm::max(store[0] - capacity[0], 0.0f);
                if (GameUnitComponent* victim = getComponent<GameUnitComponent>(target))
                    victim->damage(params.turretDamage * tierStat());
                const std::lock_guard<std::mutex> lock(g_structureEventMutex);
                g_turretFire.push_back(TurretFireRequest{ pos + glm::vec3(0.0f, towerTop(TurretCrystalHeight, tier), 0.0f),
                    target->pos, team });
            }
        }
    }
}

float GameStructureComponent::damage(float amount, bool retaliate)
{
    if (invulnerable || rubble || amount <= 0.0f)
        return 0.0f;
    float back = 0.0f;
    if (warded)
    {
        WallData& w = wall;
        oc::atomic_ref<uint32>(w.struck).store(1u, oc::memory_order_relaxed);
        back = retaliate ? amount * w.retaliate : 0.0f;
        if (back > 0.0f)
            atomicAdd(w.retaliated, back);
        const float resisted = amount * glm::clamp(w.resist, 0.0f, 1.0f);
        if (resisted > 0.0f)
        {
            atomicAdd(w.resisted, resisted);
            amount -= resisted;
        }
        oc::atomic_ref<float> shield(w.shield);
        float cur = shield.load(oc::memory_order_relaxed);
        float take;
        do { take = glm::min(cur, amount); } while (take > 0.0f && !shield.compare_exchange_weak(cur, cur - take));
        if (take > 0.0f)
            amount -= take;
    }
    if (amount > 0.0f)
        atomicSubClamped(health, amount);
    return back;
}

void GameStructureComponent::addLoad(float energyPerSec)
{
    // Only emitters are strainable, so `emitter` is the active variant by contract.
    if (energyPerSec > 0.0f)
        atomicAdd(emitter.unitLoad, energyPerSec);
}

const GameStructureComponent::SpawnInfo* getGameStructureSpawnInfo(const Entity* entity)
{
    return getSpawnInfo<GameStructureComponent>(entity);
}

void writeGameStructureSpawnInfo(const GameStructureComponent::SpawnInfo& info, AssetNode& out)
{
    const GameStructureComponent::SpawnInfo d;
    if (info.team != d.team)                 out.set("Team", oc::to_string(info.team));
    if (info.healthMax != d.healthMax)       out.set("HealthMax", info.healthMax);
    if (info.invulnerable != d.invulnerable) out.set("Invulnerable", info.invulnerable);
    if (info.meleeRadius != d.meleeRadius)   out.set("MeleeRadius", info.meleeRadius);
    if (info.alwaysDisplayHealth != d.alwaysDisplayHealth) out.set("AlwaysDisplayHealth", info.alwaysDisplayHealth);
    if (info.alwaysShowResources != d.alwaysShowResources) out.set("AlwaysShowResources", info.alwaysShowResources);
}
