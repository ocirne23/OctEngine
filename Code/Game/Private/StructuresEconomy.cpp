module Game;

import Core;
import Core.glm;
import Core.Log;
import Core.Transform;
import Entity;
import Force;
import Particle;
import Physics;
import RendererVK;
import Spatial;
import :Structures;
import :Sound;

// Economy ticks and materials (see Economy.md and Construction.md).

static constexpr glm::vec3 c_blueprintColor(0.45f, 0.55f, 0.7f); // ghost tint until built
static constexpr glm::vec3 c_rubbleColor(0.1f, 0.085f, 0.075f);  // rubble: burnt dark until it is built again

// ---------------------------------------------------------------- combat/economy helpers

uint32 StructureSystem::randomTargetStructureId(const glm::vec3& nearPos, uint8 attackerTeam) const
{
    constexpr int MaxCandidates = 4;
    struct Candidate { float distSq; uint32 id; };
    Candidate best[MaxCandidates];
    int count = 0;
    for (const Ref& s : m_frame)
    {
        if (s.type == EStructureType::Base || s.state->team == attackerTeam)
            continue;
        const glm::vec2 d = glm::vec2(s.entity->pos.x, s.entity->pos.z) - glm::vec2(nearPos.x, nearPos.z);
        const Candidate c{ glm::dot(d, d), s.state->structureId };
        if (count < MaxCandidates)
            best[count++] = c;
        else
        {
            int worst = 0;
            for (int i = 1; i < MaxCandidates; ++i)
                if (best[i].distSq > best[worst].distSq)
                    worst = i;
            if (c.distSq < best[worst].distSq)
                best[worst] = c;
        }
    }
    if (count == 0)
        return 0;
    return best[glm::clamp((int)glm::linearRand(0.0f, (float)count), 0, count - 1)].id;
}

void StructureSystem::damageStructure(uint32 id, float amount)
{
    const int index = structureIndexById(id);
    if (index >= 0)
        m_frame[index].state->damage(amount);
}

void StructureSystem::spendMinerals(uint8 team, float amount)
{
    // Silos drain first, the Base last.
    for (const EStructureType pass : { EStructureType::MineralSilo, EStructureType::Base })
        for (const Ref& s : m_frame)
        {
            if (amount <= 0.0f)
                return;
            if (s.type != pass || s.state->team != team)
                continue;
            const float take = glm::min(amount, s.state->store[2]);
            s.state->store[2] -= take;
            amount -= take;
        }
}

static glm::vec3 mediumHue(int medium)
{
    return medium == 1 ? glm::vec3(1.0f, 0.55f, 0.15f)
         : medium == 2 ? glm::vec3(0.35f, 0.5f, 1.0f) : glm::vec3(0.9f, 0.9f, 0.3f);
}

void StructureSystem::applyStructureTint(const Ref& s)
{
    RenderComponent* rc = getComponent<RenderComponent>(s.entity);
    if (!rc || !rc->node.isValid())
        return;
    glm::vec3 color = s.state->rubble ? c_rubbleColor : c_blueprintColor;
    if (!s.state->blueprint)
    {
        color = glm::vec3(1.0f); // fallback: authored tint missing
        if (const RenderComponent::SpawnInfo* info = getRenderSpawnInfo(s.entity); info && info->color.x >= 0.0f)
            color = info->color;
        if (isCrossingType(s.type))
            color = mediumHue(crossingMediumOf(s.type));
    }
    const auto material = RenderMaterial::getOrCreateSolidColor(color);
    rc->node.setMaterialOverride(material);
    // Child pieces (the whole tree) take the tint too. A building's children keep their own colour once built.
    const bool ownColors = !isCableOrCrossing(s.type) && !s.state->blueprint;
    const auto tintChildren = [&](const auto& self, Entity* parent) -> void
    {
        const SceneComponent* sc = getComponent<SceneComponent>(parent);
        if (!sc)
            return;
        for (const EntityPtr& child : sc->children)
        {
            if (RenderComponent* crc = getComponent<RenderComponent>(child.get()); crc && crc->node.isValid())
            {
                const RenderComponent::SpawnInfo* info = getRenderSpawnInfo(child.get());
                const bool own = ownColors && info && info->color.x >= 0.0f;
                crc->node.setMaterialOverride(own ? RenderMaterial::getOrCreateSolidColor(info->color, info->emissive) : material);
            }
            self(self, child.get());
        }
    };
    tintChildren(tintChildren, s.entity);
}

// Rubble is not built up with a living enemy within the rubble safe radius (a player may, byPlayer). See Construction.md.
bool StructureSystem::rubbleBlocked(const Ref& s, bool byPlayer) const
{
    // RUBBLE, and an UPGRADE SITE: no stone goes in while an enemy is near (the same safe radius).
    if (!s.state->rubble && !(s.state->upgrading && !s.state->blueprint))
        return false;
    if (!byPlayer && m_settings.rubbleSafeRadius > 0.0f && s.rubbleUnsafe)
        return true;
    // A body on the pile blocks it too: nothing moves a body out of a building.
    return s.state->rubble && actorInFootprint(s.type, s.entity->pos - glm::vec3(0.0f, spawnHeightOf(s.type), 0.0f));
}

void StructureSystem::refreshRubbleSafety(float deltaSec)
{
    constexpr float c_rubbleCheckPeriod = 0.25f; // s
    m_rubbleCheckTimer -= deltaSec;
    if (m_rubbleCheckTimer > 0.0f)
        return;
    m_rubbleCheckTimer = c_rubbleCheckPeriod;
    ProfileScope scope("Structures rubble safety", EProfileCategory::Game);
    const float radius = m_settings.rubbleSafeRadius;
    for (const Ref& s : m_frame)
    {
        if ((!s.state->rubble && !s.state->upgrading) || radius <= 0.0f)
        {
            s.rubbleUnsafe = false;
            continue;
        }
        const glm::vec3 pos = s.entity->pos;
        const uint32 team = s.state->team;
        bool enemy = false;
        Globals::spatialIndex.forEachInSphere(glm::dvec3(pos), radius, SpatialLayer_Render, [&](uint64 user)
        {
            if (enemy)
                return;
            Entity* other = reinterpret_cast<Entity*>(user);
            const GameUnitComponent* unit = getComponent<GameUnitComponent>(other);
            if (!unit || unit->puppet || unit->team == team || !unit->alive())
                return;
            const glm::vec2 d(other->pos.x - pos.x, other->pos.z - pos.z);
            enemy = glm::dot(d, d) <= radius * radius;
        });
        s.rubbleUnsafe = enemy;
    }
}

float StructureSystem::investMaterials(const Ref& s, float amount, float repairHealCap, bool byPlayer)
{
    if (rubbleBlocked(s, byPlayer))
        return 0.0f;
    // Health is the progress (Construction.md).
    if (amount <= 0.0f || !isRepairableType(s.type))
        return 0.0f;
    if (s.state->upgrading && !s.state->blueprint) // an UPGRADE SITE: the stone goes into the next tier (Tiers.cpp)
        return payUpgrade(s, amount);
    const float healthMax = glm::max(s.state->healthMax, 1e-3f);
    const float materialsPerHp = glm::max(m_settings.costs[(int)s.type], 0.01f) / healthMax;
    // A repair is also capped at repairHealCap health/s, not by price alone.
    const float heal = glm::min(glm::min(amount / materialsPerHp, healthMax - s.state->health),
        s.state->blueprint ? FLT_MAX : repairHealCap);
    if (heal <= 0.0f)
        return 0.0f;
    s.state->health += heal;
    if (s.state->blueprint && s.state->health >= healthMax - 1e-3f)
    {
        s.state->blueprint = false;
        if (s.state->rubble)
            setRubble(s, false);
        else if (s.type == EStructureType::Base)
            stockBase(s);
        applyStructureTint(s);
        markLinksDirty();
        Log::info(oc::string(structureTypeName(s.type)) + " constructed");
        GameSound::post(EGameSound::StructureBuilt, s.entity->pos, isCableOrCrossing(s.type) ? 0.4f : 1.0f);
        // Cables sit outside GSt, so this is the clients' only built notification.
        if (onStructureBuilt)
            onStructureBuilt(s.state->structureId);
    }
    return heal * materialsPerHp;
}

float StructureSystem::takeStoredMinerals(const glm::vec3& pos, float radius, uint8 team, float amount)
{
    const auto holdsMinerals = [](EStructureType t) {
        return t == EStructureType::MineralSilo || t == EStructureType::Base
            || t == EStructureType::Quarry; };
    float taken = 0.0f;
    for (const Ref& s : m_frame)
    {
        if (amount - taken <= 0.0f)
            break;
        if (s.state->blueprint || s.state->team != team || !holdsMinerals(s.type))
            continue;
        if (glm::distance(glm::vec2(s.entity->pos.x, s.entity->pos.z), glm::vec2(pos.x, pos.z)) > radius)
            continue;
        const float take = glm::min(amount - taken, s.state->store[2]);
        s.state->store[2] -= take;
        taken += take;
    }
    return taken;
}

float StructureSystem::fundNearbyBlueprint(const glm::vec3& pos, float radius, uint8 team, float amount,
    bool includeRepairs, float repairHealCap, bool byPlayer)
{
    if (amount <= 0.0f)
        return 0.0f;
    const int target = findBuildTarget(pos, radius, team, includeRepairs, byPlayer);
    return target >= 0 ? investMaterials(m_frame[target], amount, repairHealCap, byPlayer) : 0.0f;
}

int StructureSystem::findBuildTarget(const glm::vec3& pos, float radius, uint8 team, bool includeRepairs, bool byPlayer) const
{
    // Nearest first; the rubble test runs only down this list until one passes.
    oc::small_vector<oc::pair<float, int>, 16> candidates;
    const float radiusSq = radius * radius;
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        const Ref& s = m_frame[i];
        // Types that take no materials are skipped: as the nearest they would stall the hut.
        if (s.state->team != team || !isRepairableType(s.type))
            continue;
        const bool wantsMaterials = s.state->blueprint || s.state->upgrading // (an upgrade site, Tiers.cpp)
            || (includeRepairs && s.state->health < s.state->healthMax - 1e-3f);
        if (!wantsMaterials)
            continue;
        const glm::vec2 d(s.entity->pos.x - pos.x, s.entity->pos.z - pos.z);
        if (const float distSq = glm::dot(d, d); distSq < radiusSq)
            candidates.push_back({ distSq, i });
    }
    oc::sort(candidates.begin(), candidates.end());
    for (const auto& [distSq, i] : candidates)
        if (!rubbleBlocked(m_frame[i], byPlayer))
            return i;
    return -1;
}

// ---------------------------------------------------------------- production + sweeps

void StructureSystem::updateStaffing()
{
    for (int t = 0; t < GameMaxTeams; ++t)
        m_workers[t] = m_jobs[t] = 0;
    float light[GameMaxTeams] = {}, lightCap[GameMaxTeams] = {}, ammo[GameMaxTeams] = {}, ammoCap[GameMaxTeams] = {};
    bool gunEmpty[GameMaxTeams] = {};
    int harvestJobs[GameMaxTeams] = {}, defence[GameMaxTeams] = {};
    for (const Ref& ref : m_frame)
    {
        if (ref.state->blueprint || ref.state->team >= GameMaxTeams)
            continue;
        // Defence call: the workers the alarmed guns and Armories ask for (Economy.md).
        if (ref.alarm > 0.0f && isGunType(ref.type) && ref.ammoReachable && (!ref.onShip || m_shipJoined))
            defence[ref.state->team] += glm::max(m_settings.cannonCrew, 1);
        else if (ref.alarm > 0.0f && (ref.type == EStructureType::Armory || ref.type == EStructureType::Base || ref.type == EStructureType::MageTower))
            defence[ref.state->team] += ref.guardHold > 0.0f ? (int)ref.guards : glm::max(guardsOf(ref), 0);
        if (isHarvestType(ref.type))
            harvestJobs[ref.state->team] += glm::max(workersNeededOf(ref), 0);
        if (ref.type == EStructureType::AmmoStore)
        {
            ammo[ref.state->team] += ref.state->store[GoodMunitions];
            ammoCap[ref.state->team] += ref.state->capacity[GoodMunitions];
        }
        else if (gunOutOfAmmo(ref))
            gunEmpty[ref.state->team] = true;
        if (ref.type == EStructureType::Battery || ref.type == EStructureType::Base)
        {
            light[ref.state->team] += ref.state->store[0];
            lightCap[ref.state->team] += ref.state->capacity[0];
        }
        if (ref.type == EStructureType::Base)
            m_workers[ref.state->team] += glm::max(m_settings.baseWorkers, 0);
        else if (ref.type == EStructureType::House)
            m_workers[ref.state->team] += glm::max(houseWorkersOf(ref), 0);
        m_jobs[ref.state->team] += glm::max(workersNeededOf(ref), 0);
    }
    for (int t = 0; t < GameMaxTeams; ++t)
    {
        // Defence before the harvest (Economy.md).
        const int drafted = glm::min(defence[t], harvestJobs[t]);
        m_jobs[t] -= drafted;
        m_harvestCut[t] = harvestJobs[t] > 0 ? (float)drafted / (float)harvestJobs[t] : 0.0f;
        m_lightFull[t] = light[t] >= lightCap[t] * 0.98f; // no light store at all counts as full
        // Munitions needed, 0..1: the empty share of the Ammo stores; 1 with a gun out.
        m_ammoNeed[t] = gunEmpty[t] ? 1.0f : ammoCap[t] > 0.0f ? glm::clamp(1.0f - ammo[t] / ammoCap[t], 0.0f, 1.0f) : 0.0f;
    }
}

void StructureSystem::tickProduction(float deltaSec)
{
    ProfileScope scope("Structures production", EProfileCategory::Game);
    const float dt = glm::max(deltaSec, 1e-6f);
    updateStaffing();
    // Production draws no light: it runs on workers. The Healer's hut pays per heal in its own component update.
    const auto consumerDraw = [&](EStructureType type) {
        return type == EStructureType::Emitter ? m_settings.emitterEnergyPerSec : 0.0f;
    };

    m_genRateTotal = 0.0f;
    m_useRateTotal = 0.0f;
    for (const Ref& ref : m_frame)
    {
        GameStructureComponent& s = *ref.state;
        if (s.blueprint)
        {
            s.powered = false;
            if (hasShieldEmitter(ref.type))
            {
                s.emitter.outputFrac = 0.0f;
                if (ForceComponent* fc = getComponent<ForceComponent>(ref.entity))
                    fc->emitter.setOutput(0.0f);
            }
            continue;
        }

        // ---- income ---- (x the tier's "Production": the Stoneworks, the Ammo works, the Hearth - and what they burn)
        const float staff = staffing(s.team < GameMaxTeams ? (uint8)s.team : (uint8)0) * tierPick(m_settings.tierOutput, s.tier);
        if (ref.type == EStructureType::Fabricator && s.powered) // powered: it paid its wood last tick
            s.store[2] = glm::min(s.store[2] + m_settings.fabricatorMineralsPerSec * staff * dt, s.capacity[2]);
        else if (ref.type == EStructureType::Base)
            s.store[2] = glm::min(s.store[2] + m_settings.baseIncome * dt, s.capacity[2]);
        else if (ref.type == EStructureType::House)
            s.store[GoodFood] = glm::max(s.store[GoodFood] - glm::max(m_settings.houseFoodPerMin, 0.0f) / 60.0f * dt, 0.0f);
        else if (ref.type == EStructureType::AmmoWorks)
        {
            // Ammo works: stone and light make munitions (Munitions.md). powered = it made munitions this tick, or is full.
            const float room = glm::max(s.capacity[GoodMunitions] - s.store[GoodMunitions], 0.0f);
            float make = glm::min(m_settings.ammoRate * staff * dt, room);
            if (m_settings.ammoStonePer > 0.0f)
                make = glm::min(make, s.store[2] / m_settings.ammoStonePer);
            if (m_settings.ammoLightPer > 0.0f)
                make = glm::min(make, s.store[0] / m_settings.ammoLightPer);
            make = glm::max(make, 0.0f);
            s.store[GoodMunitions] += make;
            s.store[2] = glm::max(s.store[2] - make * m_settings.ammoStonePer, 0.0f);
            s.store[0] = glm::max(s.store[0] - make * m_settings.ammoLightPer, 0.0f);
            if (dt > 1e-9f)
                m_useRateTotal += make * m_settings.ammoLightPer / dt;
            s.powered = make > 0.0f || room <= 1e-3f;
        }

        // ---- producers ----
        if (ref.type == EStructureType::Solar)
        {
            const float add = glm::min(m_settings.solarEnergyPerSec * m_settings.solarDaylight * tierPick(m_settings.tierOutput, s.tier) * dt,
                glm::max(s.capacity[0] - s.store[0], 0.0f));
            s.store[0] += add;
            if (dt > 1e-9f) // paused (sim dt 0): 0/0 would put a NaN into the HUD's gen rate
                m_genRateTotal += add / dt;
        }
        else if (ref.type == EStructureType::Generator && m_settings.genEnergyPerSec > 0.0f)
        {
            float want = glm::min(m_settings.genEnergyPerSec * staff * dt, glm::max(s.capacity[0] - s.store[0], 0.0f));
            if (want > 0.0f)
            {
                const float fuelNeeded = m_settings.fuelBurnRate * want / m_settings.genEnergyPerSec;
                if (fuelNeeded > 1e-9f)
                {
                    const float fuelTaken = glm::min(fuelNeeded, s.store[1]);
                    want *= fuelTaken / fuelNeeded;
                    s.store[1] -= fuelTaken;
                }
                s.store[0] += want;
                if (dt > 1e-9f)
                    m_genRateTotal += want / dt;
            }
        }

        // ---- consumers ----
        if (hasShieldEmitter(ref.type))
        {
            ForceComponent* fc = getComponent<ForceComponent>(ref.entity);
            const float pressure = fc ? fc->emitter.getPressure() : 0.0f;
            // The Base generates its field's standing draw and pays no pressure surcharge (Transport.md).
            const bool isBase = ref.type == EStructureType::Base;
            // Fields sleep by day (BeamLight.md): the standing draw follows the night.
            const bool engaged = s.emitter.unitLoad > 0.0f || pressure > 0.01f;
            const float awake = engaged ? 1.0f : glm::clamp(m_settings.fieldNight, 0.0f, 1.0f);
            const float standing = emitterDrawOf(ref.type) * awake;
            if (isBase)
            {
                const float add = glm::min(standing * dt, glm::max(s.capacity[0] - s.store[0], 0.0f) + (s.emitter.down ? 0.0f : standing * dt));
                s.store[0] += add;
                if (dt > 1e-9f)
                    m_genRateTotal += add / dt;
            }
            const float draw = standing
                + (isBase ? 0.0f : pressure * (1.0f + m_settings.pressureDrawTension * pressure) * m_settings.emitterPressureDraw)
                + s.emitter.unitLoad; // enemy units/shots leaning on the bubble
            s.emitter.unitLoad = 0.0f;
            if (s.emitter.down && s.store[0] >= glm::min(m_settings.emitterRestartCharge, energyCapacityOf(ref.type)))
                s.emitter.down = false;
            bool paid = false;
            if (!s.emitter.down)
            {
                paid = s.store[0] >= draw * dt - 1e-4f;
                if (paid)
                {
                    s.store[0] -= draw * dt;
                    m_useRateTotal += draw;
                }
                else
                    s.emitter.down = true;
            }
            s.powered = paid;
            // A flying ship's field has no bubble by day (Ship.md).
            const bool shipDay = ref.onShip && !m_shipLanded && m_settings.fieldNight < 0.5f;
            const float target = paid && !shipDay ? 1.0f : 0.0f;
            const float rampTime = glm::max(target > s.emitter.outputFrac ? m_settings.emitterGrowTime : m_settings.emitterShrinkTime, 0.01f);
            s.emitter.outputFrac = glm::clamp(s.emitter.outputFrac
                + (target > s.emitter.outputFrac ? dt : -dt) / rampTime, 0.0f, 1.0f);
            if (fc)
            {
                fc->emitter.setOutput(emitterOutputOf(ref.type) * fieldTierMult(ref) * s.emitter.outputFrac);
                fc->emitter.setReach(emitterReachOf(ref.type) * fieldTierMult(ref));
                fc->emitter.setShellAlpha(emitterShellAlpha(s.capacity[0] > 0.0f ? s.store[0] / s.capacity[0] : 0.0f,
                    s.structureId, m_settings.emitterWarnCharge) * glm::mix(m_settings.fieldDayAlpha, 1.0f, awake));
            }
            continue;
        }
        const float draw = consumerDraw(ref.type);
        if (ref.type == EStructureType::MedicStation)
        {
            s.powered = s.store[0] > 0.01f;
            continue;
        }
        if (ref.type == EStructureType::AmmoWorks)
            continue; // powered by the income above (it made munitions)
        if (draw <= 0.0f && ref.type != EStructureType::Fabricator)
        {
            // Nothing to pay: a production building is powered while staffed.
            if (workersNeeded(ref.type) > 0)
                s.powered = true;
            continue;
        }
        // Fabricators need energy and fuel both.
        const float fuelDraw = ref.type == EStructureType::Fabricator ? m_settings.fabricatorFuelPerSec * staff : 0.0f;
        s.powered = s.store[0] >= draw * dt - 1e-4f && s.store[1] >= fuelDraw * dt - 1e-4f;
        if (s.powered)
        {
            s.store[0] -= draw * dt;
            s.store[1] -= fuelDraw * dt;
            m_useRateTotal += draw;
        }
    }

    // ---- totals ----
    m_gridEnergyTotal = 0.0f;
    m_gridCapacityTotal = 0.0f;
    for (float& f : m_fuelTotal)
        f = 0.0f;
    for (float& m : m_minerals)
        m = 0.0f;
    for (float& f : m_foodTotal)
        f = 0.0f;
    double lightSum = 0.0;
    for (const Ref& s : m_frame)
    {
        lightSum += (double)s.state->store[0];
        if (s.type == EStructureType::MineralSilo || s.type == EStructureType::Base)
            m_foodTotal[s.state->team] += s.state->store[GoodFood];
        if (s.type == EStructureType::Battery || s.type == EStructureType::Base)
        {
            m_gridEnergyTotal += s.state->store[0];
            m_gridCapacityTotal += s.state->capacity[0];
        }
        if (s.type == EStructureType::MineralSilo || s.type == EStructureType::Base)
            m_minerals[s.state->team] += s.state->store[2];
        m_fuelTotal[s.state->team] += s.state->store[1];
    }
    // HUD light rates: OUT is measured from the stores, not summed per user (Economy.md). A tick with a roster change is skipped.
    if (deltaSec > 1e-6f)
    {
        constexpr float c_smoothSeconds = 2.0f;
        const float blend = 1.0f - std::exp(-deltaSec / c_smoothSeconds);
        m_genRateShown += (m_genRateTotal - m_genRateShown) * blend;
        if (m_lightSumValid && m_lightSumRoster == m_frame.size())
        {
            const float used = glm::max(m_genRateTotal - (float)(lightSum - m_lightSum) / deltaSec, 0.0f);
            m_useRateShown += (used - m_useRateShown) * blend;
        }
        m_lightSum = lightSum;
        m_lightSumRoster = m_frame.size();
        m_lightSumValid = true;
    }
}

void StructureSystem::tickDamage(float)
{
    ProfileScope scope("Structures death sweep", EProfileCategory::Game);
    // Death sweep, plus the strainable mark that units aim their siege drain at.
    for (size_t i = 0; i < m_frame.size();)
    {
        const Ref& s = m_frame[i];
        // Strainable: powered with a bubble up.
        s.state->strainable = hasShieldEmitter(s.type) && !s.state->blueprint
            && s.state->powered && s.state->emitter.outputFrac > 0.05f;
        // CPU bubble radius that shield-less units test against: half the reach, times the output ramp.
        s.state->bubbleRadius = s.state->strainable
            ? emitterReachOf(s.type) * fieldTierMult(s) * 0.5f * s.state->emitter.outputFrac : 0.0f;
        // The Base is never destroyed: it stays at 0 hp until repaired.
        if (s.state->invulnerable || s.type == EStructureType::Base || s.state->alive())
        {
            ++i;
            continue;
        }
        // A built building becomes rubble (a blueprint again, stores lost). A plain blueprint or a crossing is removed.
        if (!s.state->blueprint && !isCrossingType(s.type) && m_settings.rubbleCost > 0.0f)
        {
            Log::info(oc::string(structureTypeName(s.type)) + " destroyed: rubble");
            GameStructureComponent& c = *s.state;
            c.blueprint = true;
            c.health = glm::max(c.healthMax * (1.0f - glm::clamp(m_settings.rubbleCost, 0.0f, 1.0f)), 1.0f);
            if (s.type == EStructureType::AmmoStore && c.store[GoodMunitions] >= 1.0f)
                ammoBlast(s);
            for (float& store : c.store)
                store = 0.0f;
            c.powered = false;
            setRubble(s, true);
            markLinksDirty();
            ++i;
            continue;
        }
        Log::info(oc::string(structureTypeName(s.type)) + " destroyed");
        if (s.type == EStructureType::AmmoStore && !s.state->blueprint && s.state->store[GoodMunitions] >= 1.0f)
            ammoBlast(s);
        destroyStructureAt(i);
    }
}

// ---- Cannons and Ballistas: a manned gun reloads, searches, turns and fires (Munitions.md) ----
void StructureSystem::tickCannons(float deltaSec)
{
    ProfileScope scope("Structures cannons", EProfileCategory::Game);
    const float gravity = glm::max(-Globals::settings.physics.gravity.y, 0.1f);
    const int crewFull = glm::max(m_settings.cannonCrew, 1);
    struct GunParams { float range, minRange, halfArc, cosHalfArc, interval, muzzleHeight, muzzleOut; };
    const auto gunParams = [&](bool ballista)
    {
        GunParams g;
        g.range = glm::max(ballista ? m_settings.ballistaRange : m_settings.cannonRange, 1.0f);
        g.minRange = ballista ? 0.0f : glm::clamp(m_settings.cannonMinRange, 0.0f, g.range * 0.9f);
        g.halfArc = glm::radians(glm::clamp(ballista ? m_settings.ballistaArcDeg : m_settings.cannonArcDeg, 1.0f, 360.0f) * 0.5f);
        g.cosHalfArc = std::cos(g.halfArc);
        g.interval = glm::max(ballista ? m_settings.ballistaFireInterval : m_settings.cannonFireInterval, 0.1f);
        // The mouth over / ahead of the origin (cannon.pre's Mouth, ballista.pre's Tip).
        g.muzzleHeight = ballista ? 0.45f : 0.55f;
        g.muzzleOut = ballista ? 1.3f : 1.65f;
        return g;
    };
    const GunParams cannonParams = gunParams(false), ballistaParams = gunParams(true);
    constexpr float c_seekSeconds = 0.2f, c_aimTolerance = 0.05f;
    // Lob to `aim` from `muzzle`. Attempts firstAttempt .. c_attempts-1 each fly 1.3x longer; the lowest with a clear arc
    // (every c_clearSteps ray against the static world) wins. The shell starts c_launchAhead along its own arc.
    constexpr int c_attempts = 5, c_clearSteps = 12;
    constexpr float c_shellRadius = 0.35f, c_launchAhead = 1.0f, c_landClear = 1.5f;
    const uint64 clearMask = PhysicsLayers::bit("Default") | PhysicsLayers::bit("Gate") | PhysicsLayers::bit("Terrain");
    struct Lob { glm::vec3 start, velocity; };
    const auto planLob = [&](const glm::vec3& muzzle, const glm::vec3& aim, int firstAttempt, Lob& out) -> bool
    {
        const glm::vec2 flat(aim.x - muzzle.x, aim.z - muzzle.z);
        const float dist = glm::length(flat);
        const float rise = aim.y - muzzle.y;
        float time = glm::max(glm::max(dist / glm::max(m_settings.cannonShotSpeed, 1.0f), 1.0f),
            std::sqrt(glm::max(2.0f * (dist - rise) / gravity, 0.0f)));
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
    // Aim point: the target, or with a wall on the gun's side, a point "Aim past a wall" farther along the line.
    const uint64 wallMask = PhysicsLayers::bit("Default") | PhysicsLayers::bit("Gate");
    // outWall: the shot then also starts at a higher lob.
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
        return outWall ? target + glm::vec3(dir.x, 0.0f, dir.y) * glm::max(m_settings.cannonAimPastWall, 0.0f) : target;
    };
    for (Ref& ref : m_frame)
    {
        if (!isGunType(ref.type))
            continue;
        const bool ballista = ref.type == EStructureType::Ballista;
        const GunParams& gun = ballista ? ballistaParams : cannonParams;
        const float range = gun.range, minRange = gun.minRange, halfArc = gun.halfArc, cosHalfArc = gun.cosHalfArc;
        const float c_muzzleHeight = gun.muzzleHeight, c_muzzleOut = gun.muzzleOut;
        GameStructureComponent& s = *ref.state;
        const int manned = m_settings.carriers ? glm::min((int)ref.crewAtGun, crewFull) : crewFull;
        if (s.blueprint || manned == 0)
        {
            ref.cannonHasTarget = false;
            continue;
        }
        ref.cannonReload = glm::max(ref.cannonReload - deltaSec * (float)manned / (float)crewFull, 0.0f);
        const glm::quat facing = cannonFacingRot(ref);
        const glm::vec3 pos = ref.entity->pos;
        ref.cannonSeek -= deltaSec;
        if (ref.cannonSeek <= 0.0f)
        {
            ref.cannonSeek = c_seekSeconds;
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
                if (!u || u->puppet || u->team == s.team || !u->alive())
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
                const glm::vec3 muzzle = pos + glm::vec3(dir.x * c_muzzleOut, c_muzzleHeight, dir.y * c_muzzleOut);
                bool wall = false;
                const glm::vec3 point = aimPointFor(pos, nearest[k].entity->pos, wall);
                Lob lob;
                if (planLob(muzzle, point, c_attempts - 1, lob))
                {
                    target = nearest[k].entity;
                    aimPoint = point;
                    ref.cannonPastWall = wall;
                }
            }
            ref.cannonHasTarget = target != nullptr;
            if (target)
            {
                ref.cannonTargetPos = aimPoint; // the shell's landing place
                const glm::vec3 local = glm::inverse(facing) * (target->pos - pos);
                ref.cannonAimGoal = glm::clamp(std::atan2(-local.x, -local.z), -halfArc, halfArc);
            }
        }
        turnCannon(ref, deltaSec);
        if (!ref.cannonHasTarget || ref.cannonReload > 0.0f || s.store[GoodMunitions] < 1.0f
            || glm::abs(ref.cannonAimGoal - ref.cannonAim) > c_aimTolerance)
            continue;
        const glm::vec3 aimed3 = ref.entity->rot * glm::vec3(0.0f, 0.0f, -1.0f);
        const glm::vec2 fwd = glm::length(glm::vec2(aimed3.x, aimed3.z)) > 1e-4f ? glm::normalize(glm::vec2(aimed3.x, aimed3.z)) : glm::vec2(0.0f, -1.0f);
        const glm::vec3 muzzle = pos + glm::vec3(fwd.x * c_muzzleOut, c_muzzleHeight, fwd.y * c_muzzleOut);
        if (ballista)
        {
            // Bolt: straight at the target's place of the last search, vertical raised for gravity.
            const glm::vec3 to = ref.cannonTargetPos - muzzle;
            const float time = glm::max(glm::length(to) / glm::max(m_settings.ballistaBoltSpeed, 5.0f), 0.05f);
            glm::vec3 velocity = to / time;
            velocity.y += 0.5f * gravity * time;
            // THE TIER: more units pierced, a faster reload ("Game/Tiers").
            const uint8 pierce = s.tier == 0 ? (uint8)0 : (uint8)glm::clamp(tierPick(m_settings.ballistaTierPierce, s.tier, 0), 0, 255);
            m_cannonShots.push_back({ muzzle, velocity, s.team, EShotKind::Bolt, 1.0f, pierce });
            s.store[GoodMunitions] -= 1.0f;
            ref.cannonReload = gun.interval * tierPick(m_settings.ballistaTierReload, s.tier);
            ref.cannonSeek = 0.0f; // the next target at once: this one may be dead
            continue;
        }
        // Lowest clear lob. Past a wall it starts higher. None: hold the shot and search again at once.
        Lob lob;
        const int highFirst = ref.cannonPastWall ? glm::clamp(m_settings.cannonWallLobSteps, 0, c_attempts - 1) : 0;
        if (!planLob(muzzle, ref.cannonTargetPos, highFirst, lob) && (highFirst == 0 || !planLob(muzzle, ref.cannonTargetPos, 0, lob)))
        {
            ref.cannonSeek = 0.0f;
            continue;
        }
        // THE TIER: a stronger shell (its damage and splash) and a faster reload ("Game/Tiers").
        m_cannonShots.push_back({ lob.start, lob.velocity, s.team, EShotKind::Shell, s.tierStat(), 0 });
        s.store[GoodMunitions] -= 1.0f;
        ref.cannonReload = gun.interval * tierPick(m_settings.cannonTierReload, s.tier);
    }
}

// Cannon stand height in the cell of `snappedGround` (Munitions.md): a road piece's top or a walkway deck. False = ground.
bool StructureSystem::cannonStandY(const glm::vec3& snappedGround, float& outY) const
{
    const int cx = (int)std::floor(snappedGround.x / GridCellSize), cz = (int)std::floor(snappedGround.z / GridCellSize);
    const auto it = m_cells.find(cellKey(cx, cz));
    const int index = it != m_cells.end() ? structureIndexById(it->second.id) : -1;
    if (index < 0)
        return false;
    const Ref& r = m_frame[index];
    if (r.type == EStructureType::Walkway && r.walkDir < 0)
    {
        outY = r.entity->pos.y + r.walkLift - spawnHeightOf(r.type) + WalkwayDeckHeight; // the tilted deck's centre
        return true;
    }
    if (r.type == EStructureType::CableConveyor || r.type == EStructureType::Bridge)
    {
        outY = r.entity->pos.y - spawnHeightOf(r.type) + 0.05f;
        return true;
    }
    return false;
}

// Ammo store blast (Munitions.md): radius and damage scale with the munitions held. Authority only.
void StructureSystem::ammoBlast(const Ref& s)
{
    const float fill = glm::clamp(s.state->store[GoodMunitions] / glm::max(s.state->capacity[GoodMunitions], 1.0f), 0.0f, 1.0f);
    const float radius = m_settings.ammoBlastRadius * (0.4f + 0.6f * std::sqrt(fill));
    const float damage = m_settings.ammoBlastDamage * (0.25f + 0.75f * fill);
    if (radius <= 0.1f || damage <= 0.0f)
        return;
    const glm::vec3 centre = s.entity->pos;
    const auto falloff = [&](const glm::vec3& p)
    {
        const float d = glm::distance(glm::vec2(p.x, p.z), glm::vec2(centre.x, centre.z));
        return d > radius ? 0.0f : 1.0f - 0.5f * d / radius;
    };
    Globals::spatialIndex.forEachInSphere(glm::dvec3(centre), radius, SpatialLayer_Render, [&](uint64 user)
    {
        Entity* other = reinterpret_cast<Entity*>(user);
        if (GameUnitComponent* u = getComponent<GameUnitComponent>(other); u && u->alive())
            if (const float k = falloff(other->pos); k > 0.0f)
                u->damage(damage * k);
    });
    for (const Ref& r : m_frame)
        if (r.state != s.state && !isCableOrCrossing(r.type))
            if (const float k = falloff(r.entity->pos); k > 0.0f)
                r.state->damage(damage * k);
    m_blasts.push_back({ centre, radius });
    Log::info(oc::format("Ammo store blew up: {:.0f} damage within {:.1f} m", damage, radius));
}

// Rubble flag: the collider is disabled (rubble is walked over) and the pile is a root entity owned by the roster entry.
void StructureSystem::setRubble(const Ref& s, bool rubble)
{
    if (rubble && !s.state->rubble)
        GameSound::post(EGameSound::StructureCollapse, s.entity->pos, 1.0f, (float)footprintCellsOf(s.type));
    if ((s.state->rubble != 0) != rubble)
        invalidateSnowSite(s, /*hide*/ rubble);
    s.state->rubble = rubble ? 1 : 0;
    s.rubbleUnsafe = rubble; // a fresh pile is unsafe until refreshRubbleSafety runs
    if (rubble) // an upgrade site that falls loses its stone; the pile keeps its TIER (built up again at it)
    {
        s.state->upgrading = 0;
        s.state->upgradePaid = 0.0f;
    }
    applyStructureTint(s);
    const bool aloft = s.onShip && !m_shipJoined; // aloft: the ship's box is the collider, its own stays off
    if (const PhysicsComponent* pc = getComponent<PhysicsComponent>(s.entity))
        Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetEnabled, glm::vec3(rubble || aloft ? 0.0f : 1.0f));
    if (s.onShip)
        ++m_shipRevision;
    RenderComponent* rc = getComponent<RenderComponent>(s.entity);
    if (rubble && !s.rubbleVisual)
    {
        if (rc && rc->node.isValid())
        {
            s.rubbleSavedPassMask = rc->node.getPassMask();
            rc->node.setPassMask(0);
        }
        const int cells = footprintCellsOf(s.type);
        const glm::vec3 ground = s.entity->pos - glm::vec3(0.0f, spawnHeightOf(s.type), 0.0f);
        s.rubbleVisual = Globals::world.spawnAssetFile(isCableType(s.type) ? "Entities/Game/rubbleRoad.pre"
            : cells <= 1 ? "Entities/Game/rubble1.pre" : "Entities/Game/rubble2.pre",
            Transform(ground, cells >= 3 ? 1.5f : 1.0f, s.entity->rot), true);
        if (s.rubbleVisual && s.onShip)
            markMoverTree(s.rubbleVisual.get());
        if (s.rubbleVisual)
            Globals::world.addRootEntity(s.rubbleVisual);
    }
    else if (!rubble && s.rubbleVisual)
    {
        if (rc && rc->node.isValid())
            rc->node.setPassMask(s.rubbleSavedPassMask);
        Globals::world.removeRootEntity(s.rubbleVisual.get());
        s.rubbleVisual = EntityPtr();
    }
    if (const SceneComponent* scene = getComponent<SceneComponent>(s.entity))
        for (const EntityPtr& child : scene->children)
            child->setEnabled(!rubble);
    if (!rubble && s.type == EStructureType::ShipRail)
        applyRailSides(s); // only the sides that face off the deck
    if (s.type == EStructureType::ShipRail)
        buildRailBody(s); // rubble: no collider; built again: its pieces
    applyTierLook(s);  // (every child was switched above: the tier's own again)
    buildTierBody(s);
}

void StructureSystem::tickConstructors(float deltaSec)
{
    ProfileScope scope("Structures constructors", EProfileCategory::Game);
    // Constructor: invests stone into the nearest in-range blueprint or damaged structure, once its crystal has turned to it.
    for (Ref& ref : m_frame)
    {
        if (ref.type != EStructureType::Constructor)
            continue;
        GameStructureComponent& s = *ref.state;
        ref.buildWorking = false;
        ref.buildTarget = 0;
        if (s.blueprint || !s.powered || s.store[2] <= 0.0f)
            continue;
        const int target = findBuildTarget(ref.entity->pos, m_settings.constructorRange, (uint8)s.team, true, false);
        if (target < 0)
            continue;
        const Ref& work = m_frame[target];
        ref.buildTarget = work.state->structureId;
        if (!turnBuilderHead(ref, work.entity->pos, deltaSec))
            continue;
        const float staff = staffing((uint8)s.team) * tierPick(m_settings.tierOutput, s.tier); // (x its tier's rate)
        const float budget = glm::min(m_settings.constructorBuildRate * staff * deltaSec, s.store[2]);
        const float spent = investMaterials(work, budget, m_settings.constructorRepairRate * staff * deltaSec);
        s.store[2] -= spent;
        ref.buildWorking = spent > 0.0f;
    }
}

void StructureSystem::mirrorConstructors(float deltaSec)
{
    // Client mirror of tickConstructors: only the crystal and the stream. The pick may differ briefly (stores arrive at ~5 Hz).
    refreshRubbleSafety(deltaSec);
    for (Ref& ref : m_frame)
    {
        if (ref.type != EStructureType::Constructor)
            continue;
        const GameStructureComponent& s = *ref.state;
        ref.buildWorking = false;
        ref.buildTarget = 0;
        if (s.blueprint || !s.powered || s.store[2] <= 0.01f)
            continue;
        const int target = findBuildTarget(ref.entity->pos, m_settings.constructorRange, (uint8)s.team, true, false);
        if (target < 0)
            continue;
        ref.buildTarget = m_frame[target].state->structureId;
        ref.buildWorking = turnBuilderHead(ref, m_frame[target].entity->pos, deltaSec);
    }
}

bool StructureSystem::turnBuilderHead(Ref& hut, const glm::vec3& target, float deltaSec) const
{
    constexpr float c_aimTolerance = 0.2f; // radians: ~12 degrees
    const glm::vec2 d(target.x - hut.entity->pos.x, target.z - hut.entity->pos.z);
    if (glm::dot(d, d) < 0.25f)
        return true; // the hut itself: nothing to turn to
    float diff = std::atan2(d.y, d.x) - hut.headYaw;
    diff -= glm::two_pi<float>() * glm::round(diff / glm::two_pi<float>()); // the short way round
    const float step = glm::radians(glm::max(m_settings.constructorTurnRate, 1.0f)) * deltaSec;
    hut.headYaw += glm::clamp(diff, -step, step);
    hut.headYaw -= glm::two_pi<float>() * glm::round(hut.headYaw / glm::two_pi<float>());
    return glm::abs(diff) <= step + c_aimTolerance;
}

void StructureSystem::poseAimHeads()
{
    // Head forward is local +X; the root's rotation is taken out so the yaw is on the map.
    for (const Ref& ref : m_frame)
    {
        if (!ref.head)
            continue;
        const float yaw = ref.type == EStructureType::Searchlight ? ref.state->searchlight.yaw : ref.headYaw;
        ref.head->rot = glm::inverse(ref.entity->rot) * glm::angleAxis(-yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    }
}

void StructureSystem::drawBuilderStreams() const
{
    // Builder's stone stream from the focus crystal to the work (Construction.md).
    constexpr float c_streamRange = 300.0f; // m from the camera
    constexpr float c_crystalHeight = 1.5f; // the `Head` of constructor.pre over the hut's origin
    constexpr float c_crystalTip = 0.38f;   // m from the head's centre along its forward
    if (m_settings.constructorStreamRate <= 0.0f)
        return;
    const glm::vec3 eye = Globals::rendererVK.cameraPos();
    for (const Ref& ref : m_frame)
    {
        if (ref.type != EStructureType::Constructor || !ref.buildWorking || ref.buildTarget == 0)
            continue;
        const int target = structureIndexById(ref.buildTarget);
        if (target < 0 || m_frame[target].entity == ref.entity)
            continue;
        const glm::vec3 head = ref.entity->pos + glm::vec3(0.0f, c_crystalHeight, 0.0f);
        const glm::vec3 to = eye - head;
        if (glm::dot(to, to) > c_streamRange * c_streamRange)
            continue;
        const glm::vec3 from = head + glm::vec3(std::cos(ref.headYaw), 0.0f, std::sin(ref.headYaw)) * c_crystalTip;
        const glm::vec3 work = m_frame[target].entity->pos;
        Globals::particleSystem.emitStream("Effects/builder_stones.pfx", from, work, m_settings.constructorStreamRate);
        Globals::particleSystem.emitStream("Effects/builder_sparks.pfx", from, work, m_settings.constructorStreamRate * 1.5f);
    }
}

// ---------------------------------------------------------------- debug draw

// buildMode: the build UI is open (builder and tower ranges). armed: the ghost's type (Count = none) picks the range rings.
// selectedId: the selected structure (0 = none).
void StructureSystem::drawDebug(bool buildMode, EStructureType armed, uint32 selectedId) const
{
    ProfileScope scope("Structures debug draw", EProfileCategory::Game);
    // Bottleneck rings: segments at or above 90 % of their out-rate (Transport.md).
    for (const TransportNode& node : m_net.nodes)
    {
        if (node.junction || node.movedAvg < 0.9f * m_settings.cableThroughput[glm::min((int)node.medium, 2)])
            continue;
        const int index = structureIndexById(node.structureId);
        if (index < 0)
            continue;
        const float pulse = 0.5f + 0.5f * std::sin(m_time * 5.0f);
        const uint32 color = packColor(glm::vec3(1.0f, 0.15f, 0.1f) * (0.8f + 0.2f * pulse));
        const glm::vec3 base = m_frame[index].entity->pos;
        const glm::vec3 top = base + glm::vec3(0.0f, 0.9f, 0.0f);
        drawCircle(top, 0.4f + 0.12f * pulse, color, 14);
        drawCircle(top, 0.32f + 0.12f * pulse, color, 14);
        drawCircle(top, 0.24f + 0.12f * pulse, color, 12);
        Globals::rendererVK.addDebugLine(base + glm::vec3(0.0f, 0.3f, 0.0f), top, color);
    }

    // Node rings: blue = mineral, orange = fuel.
    for (const Node& node : m_nodes)
    {
        const glm::vec3 base = node.type == ENodeType::Mineral
            ? glm::vec3(0.2f, 0.4f, 1.0f) : glm::vec3(1.0f, 0.6f, 0.15f);
        drawCircle(glm::vec3(node.pos.x, node.pos.y - c_nodeHeight + 0.3f, node.pos.z), 3.0f, packColor(base), 24);
    }
    // Harvest workers' range, in the area's colour, while the building or its area is armed or selected.
    for (const Ref& s : m_frame)
    {
        if (!isHarvestType(s.type))
            continue;
        const bool shown = s.type == armed || (isAreaType(armed) && areaKindOf(armed) == harvestAreaOf(s.type))
            || (selectedId != 0 && s.state->structureId == selectedId);
        if (shown)
            drawGroundRing(s.entity->pos - glm::vec3(0.0f, spawnHeightOf(s.type), 0.0f), gatherRangeOf(s),
                packColor(areaColor(harvestAreaOf(s.type)) * (s.state->blueprint ? 0.5f : 1.0f)), 64);
    }
    // Base land ring (Economy.md).
    if (buildMode && m_baseLand)
        for (const Ref& s : m_frame)
            if (s.type == EStructureType::Base)
                drawGroundRing(s.entity->pos - glm::vec3(0.0f, spawnHeightOf(s.type), 0.0f), m_settings.baseBuildRadius,
                    packColor(glm::vec3(1.0f, 0.85f, 0.4f)), 128);

    // Light hub link rings while an energy type is armed (BeamLight.md).
    if (m_settings.lightBeams && armed != EStructureType::Count && !isCableOrCrossing(armed) && energyCapacityOf(armed) > 0.0f)
    {
        const float own = armed == EStructureType::Lens ? m_settings.lensRange
            : armed == EStructureType::Solar ? m_settings.mirrorBeamRange
            : transportRoleOf(armed, 0) == ETransportRole::Storage ? m_settings.lightHubLinkRange : m_settings.lightHubReach;
        const uint32 hubRing = packColor(glm::vec3(1.0f, 0.85f, 0.4f) * 0.7f);
        for (const Ref& s : m_frame)
        {
            const bool hub = s.type == EStructureType::Battery || s.type == EStructureType::Base || s.type == EStructureType::Lens;
            if (!hub || s.state->blueprint)
                continue;
            const float range = s.type == EStructureType::Lens ? glm::min(own, m_settings.lensRange) : own;
            drawCircle(s.entity->pos - glm::vec3(0.0f, spawnHeightOf(s.type) - 0.35f, 0.0f), range, hubRing, 64);
        }
    }

    // Build-mode tower and constructor reach; healer reach and armory posts when selected or armed; red rings on unpowered consumers.
    const uint32 constructorRing = packColor(glm::vec3(1.0f, 0.75f, 0.45f) * 0.6f);
    const uint32 towerRing = packColor(glm::vec3(0.6f, 0.8f, 1.0f) * 0.5f);
    const uint32 medicRing = packColor(glm::vec3(0.4f, 1.0f, 0.5f) * 0.6f);
    const uint32 postRing = packColor(glm::vec3(1.0f, 0.45f, 0.35f) * 0.7f);
    const uint32 unpoweredColor = packColor(glm::vec3(1.0f, 0.25f, 0.2f));
    const GameStructureParams& params = Globals::settings.game.structureParams;
    for (const Ref& s : m_frame)
    {
        const glm::vec3 ground = s.entity->pos - glm::vec3(0.0f, spawnHeightOf(s.type), 0.0f);
        if (buildMode && s.type == EStructureType::Constructor && !s.state->blueprint)
            drawCircle(ground + glm::vec3(0.0f, 0.4f, 0.0f), m_settings.constructorRange, constructorRing, 40);
        if (buildMode && (s.type == EStructureType::Turret || s.type == EStructureType::Searchlight) && !s.state->blueprint)
            drawCircle(ground + glm::vec3(0.0f, 0.4f, 0.0f),
                s.type == EStructureType::Turret ? params.turretRange : params.searchlightRange, towerRing, 40);
        if (s.type == EStructureType::MedicStation && !s.state->blueprint && s.state->powered
            && (armed == EStructureType::MedicStation || (selectedId != 0 && s.state->structureId == selectedId)))
            drawCircle(ground + glm::vec3(0.0f, 0.4f, 0.0f), medicHealRadius(), medicRing, 40);
        // Armory post range (the Beacon counts as an armory).
        if ((s.type == EStructureType::Armory || s.type == EStructureType::MageTower || s.type == EStructureType::Base)
            && !s.state->blueprint
            && (armed == EStructureType::Armory || armed == EStructureType::MageTower
                || (selectedId != 0 && s.state->structureId == selectedId)))
            drawCircle(ground + glm::vec3(0.0f, 0.4f, 0.0f), m_settings.armoryPostRange, postRing, 48);
        if ((hasShieldEmitter(s.type) || s.type == EStructureType::MedicStation
            || s.type == EStructureType::Fabricator) && !s.state->powered && !s.state->blueprint)
            drawCircle(ground + glm::vec3(0.0f, 0.3f, 0.0f), 1.0f, unpoweredColor, 16);
    }
}
