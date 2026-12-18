module Entity;

import Core;
import Core.glm;
import Core.Transform;
import :Entity;
import Force;
import Spatial;

static constexpr float c_turretMuzzle = 3.6f; // the turret's crystal over its origin (the `Head` child of turret.pre): a strike starts here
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

    if (machineKind == EMachineKind::Barracks)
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
        bool found = false;
        float bestDistSq = range * range;
        glm::vec2 toTarget(0.0f);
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
                toTarget = d;
                found = true;
            }
        });
        if (found && bestDistSq > 1e-4f)
        {
            const float want = std::atan2(toTarget.y, toTarget.x);
            float diff = want - sl.yaw;
            diff -= glm::two_pi<float>() * glm::round(diff / glm::two_pi<float>());
            const float step = glm::radians(params.searchlightTurnDegPerSec) * deltaSec;
            sl.yaw += glm::clamp(diff, -step, step);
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
                g_turretFire.push_back(TurretFireRequest{ pos + glm::vec3(0.0f, c_turretMuzzle, 0.0f),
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
