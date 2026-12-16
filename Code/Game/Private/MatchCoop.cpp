module Game;

import Core;
import Core.glm;
import Core.Log;
import Core.Transform;
import Entity;
import Network;
import Nav;
import RendererVK; // the beacon's beam (debug lines + a point light)
import File; // AssetNode (the trickle save state)
import :Match;
import :Structures;
import :Npc;
import :Sound;

// ---- CO-OP director: the night's waves and the spawn trickle - authority only (the state: Match.ixx CO-OP) ----

// Wave archetypes: one recipe per wave, gated by the wave index (see CoopWaves.md).
namespace
{
    struct WaveArchetype
    {
        const char* name;
        int minWave; // first wave index this recipe can roll (m_waveIndex is 1-based at roll time)
        struct { ENpcType type; float weight; } mix[5]; // weight 0 = unused slot
        // Night gate: the wave of that night (0-based) from which the recipe may roll early; -1 = not before minWave.
        int firstNight = -1;
    };
    constexpr WaveArchetype c_waveArchetypes[] = {
        { "swarm",           1, { { ENpcType::Swarm, 1.0f } } },
        { "swarm + runners", 2, { { ENpcType::Swarm, 0.75f }, { ENpcType::Runner, 0.25f } }, 1 },
        { "grunt push",      2, { { ENpcType::Grunt, 0.65f }, { ENpcType::Swarm, 0.35f } }, 1 },
        { "skirmish",        2, { { ENpcType::Swarm, 0.5f }, { ENpcType::Runner, 0.25f },
                                  { ENpcType::Grunt, 0.25f } }, 2 },
        { "brute pack",      2, { { ENpcType::Brute, 0.15f }, { ENpcType::Grunt, 0.25f },
                                  { ENpcType::Swarm, 0.6f } } },
        { "runner rush",     3, { { ENpcType::Runner, 1.0f } }, 3 },
        { "spitter probe",   3, { { ENpcType::Spitter, 0.15f }, { ENpcType::Swarm, 0.85f } } },
        { "warrior scouts",  3, { { ENpcType::Warrior, 0.2f }, { ENpcType::Swarm, 0.8f } }, 4 },
        { "warrior line",    4, { { ENpcType::Warrior, 0.4f }, { ENpcType::Grunt, 0.3f },
                                  { ENpcType::Swarm, 0.3f } } },
        { "shield wall",     6, { { ENpcType::Warrior, 0.6f }, { ENpcType::Spitter, 0.15f },
                                  { ENpcType::Swarm, 0.25f } } },
        { "spitter siege",   4, { { ENpcType::Spitter, 0.3f }, { ENpcType::Swarm, 0.7f } } },
        { "brute hammer",    5, { { ENpcType::Brute, 0.25f }, { ENpcType::Swarm, 0.75f } } },
        { "combined arms",   6, { { ENpcType::Grunt, 0.3f }, { ENpcType::Runner, 0.25f },
                                  { ENpcType::Spitter, 0.2f }, { ENpcType::Swarm, 0.25f } } },
        { "brute wall",      7, { { ENpcType::Brute, 0.85f }, { ENpcType::Spitter, 0.15f } } },
        { "elite guard",     7, { { ENpcType::Elite, 0.45f }, { ENpcType::Grunt, 0.25f },
                                  { ENpcType::Swarm, 0.3f } } },
        { "the works",       8, { { ENpcType::Swarm, 0.4f }, { ENpcType::Runner, 0.25f },
                                  { ENpcType::Spitter, 0.15f }, { ENpcType::Brute, 0.2f } } },
        { "lobber barrage",  8, { { ENpcType::Lobber, 0.3f }, { ENpcType::Elite, 0.2f },
                                  { ENpcType::Swarm, 0.5f } } },
        { "giant push",      9, { { ENpcType::Giant, 0.15f }, { ENpcType::Elite, 0.35f },
                                  { ENpcType::Swarm, 0.5f } } },
        { "siege column",   10, { { ENpcType::Giant, 0.2f }, { ENpcType::Lobber, 0.3f },
                                  { ENpcType::Brute, 0.2f }, { ENpcType::Swarm, 0.3f } } },
        { "titan",          11, { { ENpcType::Titan, 0.05f }, { ENpcType::Giant, 0.15f },
                                  { ENpcType::Lobber, 0.2f }, { ENpcType::Swarm, 0.6f } } },
        { "endgame",        13, { { ENpcType::Titan, 0.1f }, { ENpcType::Giant, 0.2f },
                                  { ENpcType::Elite, 0.3f }, { ENpcType::Lobber, 0.2f },
                                  { ENpcType::Swarm, 0.2f } } },
        { "hive",            9, { { ENpcType::Spawner, 0.1f }, { ENpcType::Elite, 0.3f },
                                  { ENpcType::Swarm, 0.6f } } },
        { "hive siege",     12, { { ENpcType::Spawner, 0.15f }, { ENpcType::Giant, 0.15f },
                                  { ENpcType::Lobber, 0.2f }, { ENpcType::Swarm, 0.5f } } },
    };
    constexpr int c_numWaveArchetypes = (int)(sizeof(c_waveArchetypes) / sizeof(c_waveArchetypes[0]));
}

ENpcType GameMatch::sampleMix(const oc::fixed_vector<WaveMixEntry, 14>& mix) const
{
    float total = 0.0f;
    for (const WaveMixEntry& e : mix)
        total += e.weight;
    if (total <= 0.0f)
        return ENpcType::Swarm; // no rolled mix (shouldn't happen): the classic mass
    // Not glm::linearRand (it never reaches its max). A SplitMix64 step, its top 24 bits into [0, 1).
    m_mixRng += 0x9E3779B97F4A7C15ull;
    uint64 z = m_mixRng;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    float r = (float)(z >> 40) * (1.0f / 16777216.0f) * total;
    for (const WaveMixEntry& e : mix)
    {
        r -= e.weight;
        if (r <= 0.0f)
            return e.type;
    }
    return mix.back().type;
}

// Wave clock (authority, co-op). Spawns are trickled by tickCoopSpawns. See CoopWaves.md.
void GameMatch::tickWaves(float deltaSec)
{
    const float variation = glm::clamp(m_settings.waveVariation, 0.0f, 0.9f);
    const auto rollNextWave = [&]
    {
        m_waveScale = (1.0f + m_settings.waveGrowthPerWave * (float)m_nightWave) * glm::linearRand(1.0f - variation, 1.0f + variation);
    };
    { // demons come out at night only
        const bool night = Globals::settings.sky.sunHeight() < 0.0f;
        // A hand-set time of day keeps the day number (see CoopWaves.md).
        const bool edited = m_timeOfDayEdited;
        m_timeOfDayEdited = false;
        if (night != m_night && edited)
        {
            m_night = night;
            if (night)
            {
                ++m_nightIndex;
                if (m_nightWave == 0)
                    m_waveTimer = 0.0f;
            }
            else
            {
                m_nightIndex = glm::max(m_nightIndex - 1, 0);
                m_wavePendingBudget = 0.0f;
                m_nightWave = 0;
                rollNextWave();
            }
        }
        else if (night != m_night)
        {
            m_night = night;
            if (night)
            {
                ++m_nightIndex;
                m_waveTimer = 0.0f;
                Log::info(oc::format("Co-op: night {} falls", m_nightIndex));
            }
            else
            {
                m_wavePendingBudget = 0.0f;
                m_nightWave = 0;
                rollNextWave();
                Log::info(oc::format("Co-op: dawn after night {}", m_nightIndex));
            }
        }
        if (!night)
            return;
        // The night's first wave waits for the Beacon's ignition.
        if (m_nightWave == 0 && m_settings.beaconEnabled && m_beaconSet && m_beaconIgnite < 1.0f)
            return;
        // No wave before the faction land is back after a load: it picks the spawn point.
        if (m_factionSettleIn >= 0.0f)
            return;
    }
    m_waveTimer -= deltaSec;
    if (m_waveTimer > 0.0f)
        return;
    queueWave();
    m_waveTimer = nightWaveInterval() * glm::linearRand(1.0f - variation, 1.0f + variation);
    ++m_nightWave;
    rollNextWave();
}

// Co-op weather (authority). The values go into the Synced Weather rows. See CoopWaves.md.
void GameMatch::setCoopWeather(bool night, bool matchEnd)
{
    if (!m_settings.coopWeather)
        return;
    WeatherSettings& w = Globals::settings.weather;
    if (night)
    {
        w.temperatureOffset = glm::linearRand(glm::min(m_settings.nightColdMin, m_settings.nightColdMax),
                                              glm::max(m_settings.nightColdMin, m_settings.nightColdMax));
        Log::info(oc::format("Co-op: the night's air {:+.1f} C", w.temperatureOffset));
    }
    else
    {
        w.temperatureOffset = 0.0f;
        if (matchEnd)
        {
            w.precipitation = 0.0f;
            Tweak::notifyChanged(w.precipitation);
        }
    }
    Tweak::notifyChanged(w.temperatureOffset);
}

// Precipitation comes in spells that ease in and out. See CoopWaves.md.
void GameMatch::tickCoopWeather(float deltaSec)
{
    const int night = Globals::settings.sky.sunHeight() < 0.0f ? 1 : 0;
    if (night != m_weatherNight)
    {
        const bool first = m_weatherNight < 0;
        m_weatherNight = night;
        setCoopWeather(night != 0);
        m_weatherSpell = 0.0f;
        if (first)
            m_weatherTarget = Globals::settings.weather.precipitation;
    }
    if (!m_settings.coopWeather)
        return;
    m_weatherSpell -= deltaSec;
    if (m_weatherSpell <= 0.0f)
    {
        m_weatherSpell = glm::linearRand(glm::min(m_settings.weatherSpellMin, m_settings.weatherSpellMax),
                                         glm::max(m_settings.weatherSpellMin, m_settings.weatherSpellMax));
        const float chance = glm::clamp(night ? m_settings.rainChanceNight : m_settings.rainChanceDay, 0.0f, 1.0f);
        const float lo = glm::clamp(glm::min(m_settings.rainMin, m_settings.rainMax), 0.0f, 1.0f);
        const float hi = glm::clamp(glm::max(m_settings.rainMin, m_settings.rainMax), 0.0f, 1.0f);
        const float roll = glm::linearRand(0.0f, 1.0f);
        m_weatherTarget = glm::linearRand(0.0f, 1.0f) < chance ? lo + (hi - lo) * roll * roll : 0.0f;
        Log::info(oc::format("Co-op: the weather: precipitation {:.2f} for {:.0f} s", m_weatherTarget, m_weatherSpell));
    }
    constexpr float c_easeSeconds = 12.0f, c_stepSeconds = 1.0f;
    m_weatherStep -= deltaSec;
    WeatherSettings& w = Globals::settings.weather;
    if (m_weatherStep > 0.0f || w.precipitation == m_weatherTarget)
        return;
    m_weatherStep = c_stepSeconds;
    const float step = c_stepSeconds / c_easeSeconds;
    w.precipitation = glm::abs(m_weatherTarget - w.precipitation) <= step ? m_weatherTarget
        : w.precipitation + (m_weatherTarget > w.precipitation ? step : -step);
    Tweak::notifyChanged(w.precipitation);
}

int GameMatch::waveLevel() const
{
    return glm::max(m_night ? m_nightIndex - 1 : m_nightIndex, 0); // by day: the coming night
}

// The light rules' runtime params (see CoopLight.md). Other modes get the neutral values.
void GameMatch::stampLightRules()
{
    GameUnitParams& unit = Globals::settings.game.unitParams;
    unit.fieldPush = !m_sandboxWorld || m_settings.fieldsBlockDemons;
    unit.sunBurnTeam = m_sandboxWorld ? (int)CoopAiTeam : -1;
    unit.slowTeam = m_sandboxWorld ? (int)CoopAiTeam : -1;
    unit.slowMult = glm::clamp(m_settings.demonSpeed, 0.05f, 2.0f);
    unit.fieldSlowMult = glm::clamp(m_settings.demonFieldSpeed, 0.05f, 1.0f);
    unit.shadowTeam = m_sandboxWorld && m_settings.demonShadowForm ? (int)CoopAiTeam : -1;
    // The burn starts with the sun over the horizon, so a wave after sunset does not burn in the dark.
    const float sunBurn = m_sandboxWorld ? glm::smoothstep(0.02f, 0.2f, Globals::settings.sky.sunHeight()) : 0.0f;
    unit.sunDps = m_settings.sunlightDps * sunBurn;
    unit.sunShare = m_settings.sunlightShare * sunBurn;
    Globals::settings.game.structures.solarDaylight = daylight();
    Globals::settings.game.structures.fieldNight = m_sandboxWorld ? 1.0f - daylight() : 1.0f;
}

float GameMatch::daylight() const
{
    return m_sandboxWorld ? glm::smoothstep(-0.05f, 0.15f, Globals::settings.sky.sunHeight()) : 1.0f;
}

// Shroud night, 0 = day .. 1 = night, from the sun. See CoopLight.md.
static float shroudNight(float duskFull)
{
    const SkyParams& sky = Globals::settings.sky;
    return 1.0f - (sky.timeOfDay >= 12.0f ? glm::smoothstep(duskFull, duskFull + 0.2f, sky.sunHeight()) : glm::smoothstep(0.0f, 0.25f, sky.sunHeight()));
}

// The Beacon's cloud hole (see CoopLight.md). Every instance runs it off its own structure mirror.
glm::vec3 GameMatch::waveTargetFrom(const glm::vec3& origin) const
{
    // The nearest standing own-team building; a structure on a flying ship does not count.
    float best = FLT_MAX;
    glm::vec3 target(0.0f);
    for (const StructureSystem::Ref& ref : m_structures.structures())
    {
        const GameStructureComponent& s = *ref.state;
        if (s.team != 0 || s.invulnerable || s.rubble || !s.alive() || isCableOrCrossing(ref.type))
            continue;
        const float d = glm::distance(glm::vec2(ref.entity->pos.x, ref.entity->pos.z), glm::vec2(origin.x, origin.z));
        if (d < best)
        {
            best = d;
            target = ref.entity->pos - glm::vec3(0.0f, StructureSystem::spawnHeightOf(ref.type), 0.0f);
        }
    }
    if (best == FLT_MAX)
    {
        target = m_ship.exists() ? m_ship.position() : m_basePos;
        target.y = groundY(target.x, target.z, m_basePos.y);
    }
    glm::vec2 toward(origin.x - target.x, origin.z - target.z);
    const float len = glm::length(toward);
    toward = len > 1e-3f ? toward / len : glm::vec2(1.0f, 0.0f);
    return target + glm::vec3(toward.x, 0.0f, toward.y) * glm::min(6.0f, len);
}

// Raiders (authority, every second): an AI unit with no order whose nearest building is beyond its target search
// radius gets a march order to it. See CoopWaves.md.
void GameMatch::tickRaiders(float deltaSec)
{
    m_raiderTimer -= deltaSec;
    if (m_raiderTimer > 0.0f || Globals::networkManager.role() == ENetRole::Client)
        return;
    m_raiderTimer = 1.0f;
    m_raiderTargets.clear();
    for (const StructureSystem::Ref& ref : m_structures.structures())
    {
        const GameStructureComponent& s = *ref.state;
        if (s.team == 0 && !s.invulnerable && !s.rubble && s.alive() && !isCableOrCrossing(ref.type))
            m_raiderTargets.push_back(ref.entity->pos - glm::vec3(0.0f, StructureSystem::spawnHeightOf(ref.type), 0.0f));
    }
    if (m_raiderTargets.empty())
        return;
    const float reach = GameUnitComponent::params.targetSearchRadius + 2.0f;
    for (const EntityPtr& e : Globals::world.rootEntities())
    {
        GameUnitComponent* u = getComponent<GameUnitComponent>(e.get());
        if (!u || u->puppet || u->team != CoopAiTeam || !u->alive() || u->targetLocked)
            continue;
        const glm::vec2 here(e->pos.x, e->pos.z);
        float bestSq = FLT_MAX;
        glm::vec3 target(0.0f);
        for (const glm::vec3& t : m_raiderTargets)
            if (const glm::vec2 d = glm::vec2(t.x, t.z) - here; glm::dot(d, d) < bestSq)
            {
                bestSq = glm::dot(d, d);
                target = t;
            }
        const float distance = std::sqrt(bestSq);
        if (distance <= reach)
            continue;
        const glm::vec2 toward = (here - glm::vec2(target.x, target.z)) / glm::max(distance, 1e-3f);
        u->orderMove(target + glm::vec3(toward.x, 0.0f, toward.y) * glm::min(6.0f, distance)
            + glm::vec3(glm::linearRand(-2.0f, 2.0f), 0.0f, glm::linearRand(-2.0f, 2.0f)));
    }
}

void GameMatch::tickBeacon(float deltaSec)
{
    if (!m_sandboxWorld)
        return;
    const GameStructureComponent* base = nullptr;
    ForceComponent* baseField = nullptr;
    glm::vec3 basePos(0.0f);
    for (const StructureSystem::Ref& ref : m_structures.structures()) // the Base is the first structure spawned
        if (ref.type == EStructureType::Base && ref.state && ref.owner && ref.state->team == 0)
        {
            base = ref.state;
            basePos = ref.owner->pos;
            baseField = getComponent<ForceComponent>(ref.entity);
            break;
        }
    // While the beacon runs, the Base's bubble light is off (the beam carries the light).
    if (baseField)
        baseField->emitter.setBubbleLight(!m_settings.beaconEnabled);
    if (!m_settings.beaconEnabled)
    {
        restoreBeacon();
        return;
    }
    if (!base)
        return;
    // Force bake slice 1 m over the Base's last ground (~GameMatch restores it).
    Globals::settings.forceSystem.bakeSampleHeight = m_basePos.y + 1.0f;
    CloudParams& clouds = Globals::settings.clouds;
    if (!m_beaconSet)
    {
        m_beaconSaved = { clouds.vortexEnabled, clouds.vortexCentreXKm, clouds.vortexCentreZKm, clouds.vortexStrength,
            clouds.vortexSpinDegPerMin, clouds.coverageVariation, clouds.macroVariation, clouds.vortexEyeScale,
            clouds.vortexLightIntensity, clouds.vortexLightColor };
        clouds.vortexEnabled = true;
        clouds.vortexCentreXKm = basePos.x * 0.001f;
        clouds.vortexCentreZKm = basePos.z * 0.001f;
        Tweak::notifyChanged(clouds.vortexEnabled);
        Tweak::notifyChanged(clouds.vortexCentreXKm);
        Tweak::notifyChanged(clouds.vortexCentreZKm);
        m_beaconSet = true;
        m_beaconPower = 0.0f;
        m_beaconNightSec = 0.0f;
        m_beaconIgnite = 0.0f;
        m_beaconClimb = 0.0f;
        m_beaconGlow = 0.0f;
        m_beaconLit = false;
    }
    // The hole follows the Beacon; the centre is a live value, so this re-bakes nothing.
    clouds.vortexCentreXKm = basePos.x * 0.001f;
    clouds.vortexCentreZKm = basePos.z * 0.001f;
    const float charge = base->capacity[0] > 0.0f ? glm::clamp(base->store[0] / base->capacity[0], 0.0f, 1.0f) : 0.0f;
    const bool alive = !base->blueprint && base->health > 0.0f;
    const float target = alive ? glm::clamp(base->emitter.outputFrac, 0.0f, 1.0f) : 0.0f;
    m_beaconPower += (target - m_beaconPower) * (1.0f - std::exp(-glm::max(deltaSec, 0.0f) / 2.0f));
    const float night = shroudNight(m_settings.shroudDuskSunHeight);
    // Ignition at dusk: glow, climb, then pierce (see CoopLight.md). At dawn the glow runs back, then the hole closes.
    const float dt = glm::max(deltaSec, 0.0f);
    m_beaconNightSec = night >= 0.999f ? m_beaconNightSec + dt : 0.0f;
    if (!m_beaconLit)
        m_beaconLit = night >= 0.999f && m_beaconNightSec >= m_settings.beaconIgniteDelay;
    else if (night < glm::clamp(m_settings.beaconOffShroud, 0.0f, 0.99f))
        m_beaconLit = false;
    const bool lit = m_beaconLit;
    // The tip rises from the first moment: the climb runs with the glow.
    const float glowStep = dt / glm::max(m_settings.beaconGlowSeconds, 0.01f);
    const float climbStep = dt / glm::max(m_settings.beaconGlowSeconds + m_settings.beaconClimbSeconds, 0.01f);
    const float pierceStep = dt / glm::max(m_settings.beaconPierceSeconds, 0.1f);
    if (lit)
    {
        m_beaconGlow = glm::min(m_beaconGlow + glowStep, 1.0f);
        if (m_beaconClimb < 1.0f)
            m_beaconClimb = glm::min(m_beaconClimb + climbStep, 1.0f);
        else
            m_beaconIgnite = glm::min(m_beaconIgnite + pierceStep, 1.0f);
    }
    else if (m_beaconGlow > 0.0f)
        m_beaconGlow = glm::max(m_beaconGlow - dt / glm::max(m_settings.beaconFadeSeconds, 0.01f), 0.0f);
    else
    {
        m_beaconClimb = 0.0f;
        m_beaconIgnite = glm::max(m_beaconIgnite - dt / glm::max(m_settings.beaconCloseSeconds, 0.1f), 0.0f);
    }
    const float pierce = glm::smoothstep(0.0f, lit ? 0.25f : 1.0f, m_beaconIgnite);
    const float grow = glm::mix(0.05f, 1.0f, glm::smoothstep(0.0f, 1.0f, m_beaconIgnite));
    const float dayHole = glm::clamp(m_settings.beaconDayStrength, 0.0f, 1.0f) * (1.0f - night);
    clouds.vortexEyeScale = pierce >= dayHole && pierce > 0.0f ? grow : 1.0f;
    clouds.vortexStrength = m_beaconPower * glm::max(pierce, dayHole);
    clouds.vortexSpinDegPerMin = glm::mix(m_settings.beaconCalmSpin, m_settings.beaconPressureSpin, night * (1.0f - charge));
    clouds.coverageOverride = glm::clamp(glm::mix(clouds.dayCoverage(Globals::settings.sky), m_settings.shroudCoverage, night), 0.0f, 1.0f);
    clouds.coverageVariation = m_beaconSaved.coverageVariation * (1.0f - night);
    clouds.macroVariation = m_beaconSaved.macroVariation * (1.0f - night);

    const float beam = m_beaconPower;
    const bool beamOn = beam >= 0.02f && m_beaconGlow > 0.0f && m_settings.beaconLightIntensity > 0.0f;
    const glm::vec3 beamColor(1.0f, 0.82f, 0.45f);
    clouds.vortexLightColor = beamColor;
    const float glow = glm::smoothstep(0.0f, 1.0f, m_beaconGlow);
    clouds.vortexLightIntensity = beamOn ? glm::max(m_settings.beaconCloudLight, 0.0f) * beam * pierce * glow : 0.0f;
    // The beam's light on surfaces is the Base's bubble light in the beam colour, x the glow.
    glm::vec3 bubbleCenter;
    float bubbleRadius = 0.0f;
    const auto& bubbleLight = Globals::settings.forceSystem;
    if (glow > 0.0f && baseField && bubbleLight.bubbleLight && baseField->emitter.getBubbleBounds(bubbleCenter, bubbleRadius))
        Globals::rendererVK.addLightInfo(PointLight(bubbleCenter + glm::vec3(0.0f, bubbleRadius * bubbleLight.bubbleLightHeight, 0.0f),
            bubbleRadius * bubbleLight.bubbleLightRange, beamColor, bubbleLight.bubbleLightIntensity * bubbleRadius * bubbleRadius * glow));
    if (!beamOn)
        return;
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const float fullHeight = glm::max(m_settings.beaconBeamHeight, 50.0f);
    const float toClouds = glm::clamp(clouds.bottom - basePos.y, 50.0f, fullHeight);
    // The tip's height grows geometrically: the climb to the cloud base, then to full height over the pierce.
    constexpr float c_startHeight = 2.0f;
    const float climbed = c_startHeight * std::pow(toClouds / c_startHeight, m_beaconClimb);
    const float height = climbed * std::pow(fullHeight / climbed, glm::clamp(m_beaconIgnite / 0.25f, 0.0f, 1.0f));
    const glm::vec3 foot = basePos + up * 3.2f;
    // The tall beam is the air glow alone (not in the light grid); its surface light is the point light above.
    const float range = glm::max(m_settings.beaconLightRange, 1.0f);
    const float radius = glm::max(m_settings.beaconBeamRadius, 0.05f);
    const float intensity = m_settings.beaconLightIntensity * beam * glow;
    Globals::rendererVK.addBeamColumn(BeamLight(foot + up * (height * 0.5f), range, beamColor, intensity, up, radius, height,
        height * glm::clamp(m_settings.beaconBeamTipFade, 0.0f, 1.0f)));
}

void GameMatch::addSpawnFog(const glm::vec3& pos, float radius)
{
    m_spawnFog[m_spawnFogNext] = { pos, glm::clamp(radius, 6.0f, 60.0f), 0.0f };
    m_spawnFogNext = (m_spawnFogNext + 1) % c_spawnFogSites;
}

void GameMatch::tickFogEffects(float deltaSec)
{
    if (!m_sandboxWorld)
        return;
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const glm::vec3 smoke(0.35f, 0.16f, 0.6f); // the demons' violet
    const float life = glm::max(m_settings.spawnFogSeconds, 1.0f);
    for (SpawnFog& site : m_spawnFog)
    {
        if (site.age < 0.0f)
            continue;
        site.age += deltaSec;
        if (site.age >= life || m_settings.spawnFogDensity <= 0.0f)
        {
            site.age = -1.0f;
            continue;
        }
        const float fade = glm::smoothstep(0.0f, 4.0f, site.age) * (1.0f - glm::smoothstep(life * 0.7f, life, site.age));
        RendererVKLayout::FogVolumeInfo bank;
        bank.pos = site.pos + up * 5.0f;
        bank.density = m_settings.spawnFogDensity * fade;
        bank.halfExtents = glm::vec3(site.radius * 1.4f, 9.0f, site.radius * 1.4f);
        bank.edgeSoftness = 0.8f;
        bank.albedo = smoke;
        bank.emissive = m_settings.spawnFogGlow;
        Globals::rendererVK.addFogVolume(bank);
        const float height = glm::max(Globals::settings.clouds.bottom - site.pos.y, 60.0f);
        RendererVKLayout::FogVolumeInfo column = bank;
        column.pos = site.pos + up * (height * 0.5f);
        column.density = bank.density * 0.5f;
        column.halfExtents = glm::vec3(site.radius * 0.45f, height * 0.5f, site.radius * 0.45f);
        column.edgeSoftness = 1.0f;
        Globals::rendererVK.addFogVolume(column);
        // Signal: a pulsing red beam from the ground to the cloud base, so the players see where a wave comes down.
        if (m_settings.spawnBeamGlow > 0.0f)
        {
            const float pulse = 0.65f + 0.35f * std::sin(site.age * 4.0f);
            Globals::rendererVK.addBeamColumn(BeamLight(site.pos + up * (height * 0.5f), glm::max(site.radius * 1.5f, 20.0f),
                glm::vec3(1.0f, 0.16f, 0.2f), m_settings.spawnBeamGlow * fade * pulse, up, glm::max(m_settings.spawnBeamRadius, 0.05f),
                height, height * 0.3f));
        }
    }
    // Fields clear the fog. These come after the sites above, since a clearing volume removes what came before it.
    if (m_settings.fieldFogClear > 0.0f)
    {
        constexpr size_t c_maxClear = 16;
        for (size_t i = 0; i < glm::min(m_fieldZones.size(), c_maxClear); ++i)
        {
            const glm::vec4& zone = m_fieldZones[i];
            RendererVKLayout::FogVolumeInfo clear;
            clear.pos = glm::vec3(zone);
            clear.density = -glm::min(m_settings.fieldFogClear, 1.0f);
            clear.halfExtents = glm::vec3(zone.w);
            clear.edgeSoftness = 0.45f;
            clear.albedo = glm::vec3(0.0f);
            clear.emissive = 0.0f;
            Globals::rendererVK.addFogVolume(clear);
        }
    }
}

// Faction layer tick (see CoopEvents.md).
void GameMatch::tickFaction(float deltaSec)
{
    const GameFactionSettings& s = Globals::settings.game.faction;
    if (!m_sandboxWorld || !s.enabled)
    {
        m_factionSettleIn = -1.0f;
        if (m_faction.valid())
        {
            m_faction.clear();
            Globals::rendererVK.clearFactionMap();
        }
        return;
    }
    const StructureSystem::Ref* base = nullptr;
    for (const StructureSystem::Ref& ref : m_structures.structures())
        if (ref.type == EStructureType::Base && ref.state && ref.owner && ref.state->team == 0)
        {
            base = &ref;
            break;
        }
    const glm::vec3 basePos = base ? base->owner->pos : glm::vec3(0.0f);
    tickOutposts(deltaSec, base ? &basePos : nullptr);
    Globals::rendererVK.setFactionNight(shroudNight(m_settings.shroudDuskSunHeight));
    const float curve = Globals::settings.terrain.factionTintCurve;
    const auto send = [&](const glm::ivec4* dirty) // dirty null = the whole map
    {
        Globals::rendererVK.setFactionMap(m_faction.bytes(), FactionLayer::Size, m_faction.origin(), m_faction.cellSize(), m_faction.startValue(), dirty, curve);
    };
    if (!m_faction.valid())
    {
        if (!base)
        {
            m_factionSettleIn = -1.0f;
            return;
        }
        m_faction.reset(glm::vec2(base->owner->pos.x, base->owner->pos.z), s.cellSize, (uint8)glm::clamp(s.startValue, 0, 255));
        send(nullptr);
        return;
    }
    if (Globals::rendererVK.factionMapCurveChanged(curve))
    {
        send(nullptr);
        return;
    }
    m_factionSources.clear();
    if (base && !base->state->blueprint && base->state->health > 0.0f)
        m_factionSources.push_back({ glm::vec2(base->owner->pos.x, base->owner->pos.z), s.baseRadius, 1.0f });
    for (const glm::vec4& zone : m_fieldZones)
        m_factionSources.push_back({ glm::vec2(zone.x, zone.z), zone.w * s.fieldRadiusScale, 1.0f });
    for (const SpawnFog& site : m_spawnFog)
        if (site.age >= 0.0f)
            m_factionSources.push_back({ glm::vec2(site.pos.x, site.pos.z), s.enemySiteRadius, -1.0f });
    for (const EnemyOutpost& outpost : m_outposts)
        m_factionSources.push_back({ glm::vec2(outpost.pos.x, outpost.pos.z), s.outpostRadius, -1.0f });
    m_faction.setSources(m_factionSources);
    if (m_factionSettleIn >= 0.0f)
    {
        m_factionSettleIn -= deltaSec;
        if (m_factionSettleIn < 0.0f)
        {
            ProfileScope settleScope("Faction settle", EProfileCategory::Game);
            m_faction.settle();
            send(nullptr);
            return;
        }
    }
    glm::ivec4 dirty;
    if (m_faction.tick(deltaSec, dirty))
        send(&dirty);
}

int GameMatch::physicsFocus(glm::vec3* out, int maxPoints) const
{
    if (!m_enabled || !m_sandboxWorld)
        return 0;
    int count = 0;
    const auto add = [&](const glm::vec3& pos)
    {
        if (count < maxPoints)
            out[count++] = pos;
    };
    add(m_player.bodyPos());
    for (const auto& [id, twin] : m_clientPlayers)
        if (twin)
            add(twin->pos);
    add(m_basePos);
    return count;
}

// Enemy outposts: a ring of dark beams around the Base (see CoopEvents.md).
void GameMatch::tickOutposts(float deltaSec, const glm::vec3* basePos)
{
    const GameFactionSettings& s = Globals::settings.game.faction;
    if (!s.outpostsEnabled || !basePos)
    {
        m_outposts.clear();
        return;
    }
    if (m_outposts.empty() || glm::distance(glm::vec2(basePos->x, basePos->z), glm::vec2(m_outpostBase.x, m_outpostBase.z)) > 1.0f)
    {
        m_outposts.clear();
        m_outpostBase = *basePos;
        const int count = glm::clamp(s.outpostCount, 1, 16);
        for (int i = 0; i < count; ++i)
        {
            const float angle = ((float)i + 0.5f) * glm::two_pi<float>() / (float)count;
            m_outposts.push_back({ *basePos + glm::vec3(std::cos(angle), 0.0f, std::sin(angle)) * s.outpostDistance, false });
        }
        m_outpostGroundTimer = 0.0f;
    }

    m_outpostGroundTimer -= deltaSec;
    const bool probe = m_outpostGroundTimer <= 0.0f;
    if (probe)
        m_outpostGroundTimer = 1.0f;
    const float night = glm::clamp(shroudNight(m_settings.shroudDuskSunHeight), 0.0f, 1.0f); // the beams are the night's
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const glm::vec3 violet(0.6f, 0.15f, 1.0f);
    for (EnemyOutpost& outpost : m_outposts)
    {
        if (probe && !outpost.ground)
        {
            constexpr float c_noGround = -1.0e30f;
            const float y = m_structures.groundHeightAt(outpost.pos.x, outpost.pos.z, c_noGround);
            outpost.ground = y > c_noGround * 0.5f;
            outpost.pos.y = outpost.ground ? y : groundY(outpost.pos.x, outpost.pos.z, basePos->y);
        }
        if (s.outpostBeamIntensity * night > 0.01f)
        {
            const float height = glm::max(s.outpostBeamHeight, 10.0f);
            Globals::rendererVK.addBeamColumn(BeamLight(outpost.pos + up * (height * 0.5f), glm::max(s.outpostBeamRange, 1.0f), violet,
                s.outpostBeamIntensity * night, up, glm::max(s.outpostBeamRadius, 0.05f), height, height * glm::clamp(s.outpostBeamTipFade, 0.0f, 1.0f)));
        }
    }
}

// Lightning (look only, rolled per instance; see CoopEvents.md).
namespace
{
    float lightningHash(uint32 seed, uint32 n)
    {
        uint32 h = seed + n * 0x9E3779B9u;
        h = (h ^ (h >> 16)) * 0x7feb352du;
        h = (h ^ (h >> 15)) * 0x846ca68bu;
        return (float)((h ^ (h >> 16)) >> 8) * (1.0f / 16777216.0f);
    }

    // 1 to 6 strokes from the seed. Returns the level at `age`; outLife = when the last stroke has died.
    float lightningLevel(uint32 seed, float age, float timeScale, float& outLife)
    {
        const int strokes = 1 + (int)(lightningHash(seed, 1u) * lightningHash(seed, 2u) * 5.99f);
        float level = 0.0f, start = 0.0f;
        outLife = 0.0f;
        for (int k = 0; k < strokes; ++k)
        {
            const uint32 n = 10u + (uint32)k * 4u;
            const float gap = lightningHash(seed, n);
            if (k > 0)
                start += timeScale * glm::mix(0.03f, 0.45f, gap * gap * gap);
            const float strength = glm::mix(0.25f, 1.0f, lightningHash(seed, n + 1u));
            const float decay = timeScale * glm::mix(0.03f, 0.22f, lightningHash(seed, n + 2u) * lightningHash(seed, n + 3u));
            if (age >= start)
                level += strength * std::exp(-(age - start) / decay);
            outLife = glm::max(outLife, start + decay * 5.0f);
        }
        return glm::min(level, 1.5f);
    }

    // Strokes as lightningLevel draws them (the thunder uses these). Keep in step with lightningLevel.
    int lightningStrokes(uint32 seed, float timeScale, float starts[6], float strengths[6])
    {
        const int strokes = 1 + (int)(lightningHash(seed, 1u) * lightningHash(seed, 2u) * 5.99f);
        float start = 0.0f;
        for (int k = 0; k < strokes; ++k)
        {
            const uint32 n = 10u + (uint32)k * 4u;
            const float gap = lightningHash(seed, n);
            if (k > 0)
                start += timeScale * glm::mix(0.03f, 0.45f, gap * gap * gap);
            starts[k] = start;
            strengths[k] = glm::mix(0.25f, 1.0f, lightningHash(seed, n + 1u));
        }
        return strokes;
    }
}

void GameMatch::tickLightning(float deltaSec)
{
    if (!m_sandboxWorld)
        return;
    CloudParams& clouds = Globals::settings.clouds;
    const float dt = glm::max(deltaSec, 0.0f);
    const float night = 1.0f - daylight();
    const glm::vec3 centre = m_player.bodyPos();

    if (m_settings.lightningEnabled && night > 0.5f && m_settings.lightningPerMinute > 0.0f)
    {
        m_lightningTimer -= dt * night;
        if (m_lightningTimer <= 0.0f)
        {
            m_lightningTimer = 60.0f / m_settings.lightningPerMinute * glm::linearRand(0.2f, 1.8f);
            // Slot 0 alone may carry the arc.
            const bool wantStrike = glm::linearRand(0.0f, 1.0f) < m_settings.lightningStrikeShare && m_lightning[0].age < 0.0f;
            Lightning* slot = wantStrike ? &m_lightning[0] : m_lightning[1].age < 0.0f ? &m_lightning[1] : m_lightning[0].age < 0.0f ? &m_lightning[0] : nullptr;
            if (slot)
            {
                const float minDist = glm::max(m_settings.lightningMinDistance, 0.0f);
                const float dist = glm::mix(minDist, glm::max(m_settings.lightningMaxDistance, minDist + 1.0f), std::sqrt(glm::linearRand(0.0f, 1.0f)));
                const float angle = glm::linearRand(0.0f, glm::two_pi<float>());
                const float thickness = glm::max(clouds.top - clouds.bottom, 100.0f);
                const float alt = clouds.bottom + thickness * (wantStrike ? 0.08f : glm::linearRand(0.15f, 0.6f));
                slot->pos = glm::vec3(centre.x + std::cos(angle) * dist, alt, centre.z + std::sin(angle) * dist);
                // No flash inside the vortex hole: such a point goes to the eyewall instead.
                if (clouds.vortexEnabled && clouds.vortexStrength > 0.3f)
                {
                    const glm::vec2 eyeCentre(clouds.vortexCentreXKm * 1000.0f, clouds.vortexCentreZKm * 1000.0f);
                    const float eye = glm::max(clouds.vortexEyeRadiusKm, 0.05f) * 1000.0f * glm::clamp(clouds.vortexEyeScale, 0.0f, 1.0f);
                    const float wall = glm::max(clouds.vortexEyewallWidthKm, 0.05f) * 1000.0f;
                    glm::vec2 fromEye = glm::vec2(slot->pos.x, slot->pos.z) - eyeCentre;
                    if (glm::length(fromEye) < eye * 1.05f || glm::linearRand(0.0f, 1.0f) < m_settings.lightningWallShare)
                    {
                        const float wallAngle = glm::linearRand(0.0f, glm::two_pi<float>());
                        fromEye = glm::vec2(std::cos(wallAngle), std::sin(wallAngle)) * (eye * 1.05f + (wantStrike ? 0.0f : glm::linearRand(0.0f, wall * 0.5f)));
                        slot->pos = glm::vec3(eyeCentre.x + fromEye.x, clouds.bottom + thickness * glm::linearRand(0.1f, 0.85f), eyeCentre.y + fromEye.y);
                    }
                }
                slot->age = 0.0f;
                slot->strike = wantStrike;
                slot->fork = wantStrike && glm::linearRand(0.0f, 1.0f) < m_settings.lightningForkShare;
                slot->seed = (uint32)glm::linearRand(1, 0x7ffffffe);
                lightningLevel(slot->seed, 0.0f, glm::max(m_settings.lightningDuration, 0.05f) / 0.6f, slot->life);
                if (wantStrike)
                {
                    const float lean = (slot->pos.y - centre.y) * 0.3f;
                    const glm::vec2 foot(slot->pos.x + glm::linearRand(-lean, lean), slot->pos.z + glm::linearRand(-lean, lean));
                    slot->ground = glm::vec3(foot.x, groundY(foot.x, foot.y, centre.y), foot.y);
                }
                // Thunder starts with the first stroke; each later stroke cracks as it lights up. Distance picks the variant.
                const float thunderDist = glm::distance(wantStrike ? slot->ground : slot->pos, centre);
                const int thunderReach = thunderDist < 900.0f ? 0 : thunderDist < 2200.0f ? 1 : 2;
                const float thunderGain = glm::clamp(800.0f / glm::max(thunderDist, 1.0f), 0.2f, 1.0f) * (wantStrike ? 1.0f : 0.7f);
                float strokeStart[6], strokeStrength[6];
                const int strokes = lightningStrokes(slot->seed, glm::max(m_settings.lightningDuration, 0.05f) / 0.6f, strokeStart, strokeStrength);
                GameSound::postVariant(EGameSound::Thunder, slot->pos, thunderGain * glm::mix(0.6f, 1.0f, strokeStrength[0]),
                    thunderReach * 2 + (glm::linearRand(0.0f, 1.0f) < 0.5f ? 0 : 1));
                if (thunderReach < 2)
                    for (int k = 1; k < strokes; ++k)
                        GameSound::postVariant(EGameSound::ThunderCrack, slot->pos, thunderGain * strokeStrength[k],
                            thunderReach * 2 + (glm::linearRand(0.0f, 1.0f) < 0.5f ? 0 : 1), 1.0f, strokeStart[k]);
            }
        }
    }

    clouds.flashColor = m_settings.lightningColor;
    clouds.flashRadius = glm::max(m_settings.lightningCloudRadius, 10.0f);
    for (int i = 0; i < 2; ++i)
    {
        Lightning& flash = m_lightning[i];
        clouds.flashes[i] = glm::vec4(0.0f);
        if (flash.age < 0.0f)
            continue;
        flash.age += dt;
        if (flash.age >= flash.life)
        {
            flash.age = -1.0f;
            continue;
        }
        float life;
        const float level = lightningLevel(flash.seed, flash.age, glm::max(m_settings.lightningDuration, 0.05f) / 0.6f, life)
            * (0.8f + 0.2f * lightningHash(flash.seed, 1000u + (uint32)(flash.age * 30.0f)));
        clouds.flashes[i] = glm::vec4(flash.pos, m_settings.lightningCloudLight * level);

        if (!flash.strike || m_settings.lightningArcIntensity <= 0.0f)
            continue;
        // The arc: a seeded random walk around the straight line, so it holds its shape while it flickers.
        constexpr int c_segments = 12;
        constexpr int c_forkAt = 5, c_forkSegments = 4;
        const glm::vec3 span = flash.ground - flash.pos;
        const float length = glm::length(span);
        if (length < 1.0f)
            continue;
        const glm::vec3 dir = span / length;
        const glm::vec3 side = glm::normalize(glm::cross(dir, glm::abs(dir.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f)));
        const glm::vec3 side2 = glm::cross(dir, side);
        const float step = glm::clamp(m_settings.lightningArcJitter, 0.0f, 0.5f) * length / std::sqrt((float)c_segments);
        const float radius = glm::max(m_settings.lightningArcRadius, 0.05f);
        const float glow = m_settings.lightningArcIntensity * level;
        const auto column = [&](const glm::vec3& a, const glm::vec3& b, float intensity, float coreRadius)
        {
            const glm::vec3 seg = b - a;
            const float len = glm::length(seg);
            if (len > 0.01f)
                Globals::rendererVK.addBeamColumn(BeamLight((a + b) * 0.5f, coreRadius * 25.0f, m_settings.lightningColor, intensity, seg, coreRadius, len));
        };
        glm::vec2 walk(0.0f);
        glm::vec3 prev = flash.pos;
        for (int k = 1; k <= c_segments; ++k)
        {
            const float s = (float)k / (float)c_segments;
            walk += glm::vec2(lightningHash(flash.seed, 100u + (uint32)k), lightningHash(flash.seed, 200u + (uint32)k)) * 2.0f - 1.0f;
            const glm::vec2 off = walk * (step * (1.0f - s * s));
            const glm::vec3 point = flash.pos + span * s + side * off.x + side2 * off.y;
            column(prev, point, glow, radius);
            if (flash.fork && k == c_forkAt)
            {
                // Fork: a thinner, dimmer branch.
                const float turn = lightningHash(flash.seed, 300u) * glm::two_pi<float>();
                const glm::vec3 out = glm::normalize(dir + (side * std::cos(turn) + side2 * std::sin(turn)) * 0.9f);
                const float forkStep = length * 0.3f / (float)c_forkSegments;
                glm::vec3 from = point;
                for (int j = 1; j <= c_forkSegments; ++j)
                {
                    const glm::vec2 kink = glm::vec2(lightningHash(flash.seed, 400u + (uint32)j), lightningHash(flash.seed, 500u + (uint32)j)) * 2.0f - 1.0f;
                    const glm::vec3 to = from + out * forkStep + (side * kink.x + side2 * kink.y) * (forkStep * 0.35f);
                    column(from, to, glow * 0.4f, radius * 0.6f);
                    from = to;
                }
            }
            prev = point;
        }
    }
}

void GameMatch::restoreBeacon()
{
    CloudParams& clouds = Globals::settings.clouds;
    for (glm::vec4& flash : clouds.flashes)
        flash = glm::vec4(0.0f);
    if (!m_beaconSet)
        return;
    clouds.vortexEnabled = m_beaconSaved.vortexEnabled;
    clouds.vortexCentreXKm = m_beaconSaved.centreXKm;
    clouds.vortexCentreZKm = m_beaconSaved.centreZKm;
    clouds.vortexStrength = m_beaconSaved.strength;
    clouds.vortexSpinDegPerMin = m_beaconSaved.spin;
    clouds.coverageOverride = -1.0f;
    clouds.coverageVariation = m_beaconSaved.coverageVariation;
    clouds.macroVariation = m_beaconSaved.macroVariation;
    clouds.vortexEyeScale = m_beaconSaved.eyeScale;
    clouds.vortexLightIntensity = m_beaconSaved.lightIntensity;
    clouds.vortexLightColor = m_beaconSaved.lightColor;
    Tweak::notifyChanged(clouds.vortexEnabled);
    Tweak::notifyChanged(clouds.vortexCentreXKm);
    Tweak::notifyChanged(clouds.vortexCentreZKm);
    m_beaconSet = false;
}

// Live units of every team (the component's own count).
int GameMatch::aiAliveCount() const
{
    return NpcSystem::countUnits();
}

// Next wave budget in points, before the alive cap (see CoopWaves.md).
float GameMatch::nextWaveBudget() const
{
    const float night = (float)waveLevel();
    return glm::min((float)m_settings.waveBudget * std::pow(glm::max(m_settings.nightGrowth, 0.0f), night), 1e7f) * m_waveScale;
}

// Seconds between two waves: the night's length over "Waves per night", held to 5 .. 300 s.
float GameMatch::nightWaveInterval() const
{
    const auto& sky = Globals::settings.sky;
    const float decl = glm::radians(23.44f) * std::sin(glm::two_pi<float>() * (284.0f + sky.dayOfYear) / 365.0f);
    const float cosSunset = glm::clamp(-std::tan(glm::radians(sky.latitude)) * std::tan(decl), -1.0f, 1.0f);
    const float nightHours = 24.0f - 2.0f * glm::degrees(std::acos(cosSunset)) / 15.0f;
    const float nightSeconds = nightHours * 3600.0f / glm::max(sky.sunCycleSpeed, 0.01f);
    return glm::clamp(nightSeconds / (float)glm::clamp(m_settings.nightWaves, 1, 512), 5.0f, 300.0f);
}

// Wave blob radius for `budget` points of the current mix. Area scales with the expected body count.
float GameMatch::waveSpawnRadius(float budget) const
{
    float weight = 0.0f, cost = 0.0f;
    for (const WaveMixEntry& e : m_waveMix)
    {
        weight += e.weight;
        cost += e.weight * waveCostOf(e.type);
    }
    const float meanCost = weight > 0.0f ? glm::max(cost / weight, 0.1f) : 1.0f;
    const float bodies = glm::max(budget, 0.0f) / meanCost;
    const float area = bodies * glm::max(m_settings.waveSpawnAreaPerUnit, 1.0f);
    return glm::clamp(std::sqrt(area / glm::pi<float>()), 8.0f, c_waveRadiusMax);
}

void GameMatch::queueWave()
{
    const int aiAlive = aiAliveCount();
    // The alive cap converts at the cheapest unit cost.
    float cheapest = FLT_MAX;
    for (int t = 0; t < (int)ENpcType::Count; ++t)
        cheapest = glm::min(cheapest, waveCostOf((ENpcType)t));
    const float budget = glm::min(nextWaveBudget(), (float)(m_settings.waveMaxAlive - aiAlive) * cheapest - m_wavePendingBudget);
    ++m_waveIndex;
    if (budget <= 0.0f)
        return;
    // A random compass direction. The wave comes down on enemy land (see CoopEvents.md).
    const float angle = glm::linearRand(0.0f, glm::two_pi<float>());
    const glm::vec3 dir(std::cos(angle), 0.0f, std::sin(angle));
    {
        float distance = m_settings.sandboxWaveDistance;
        if (m_faction.valid())
        {
            constexpr float c_step = 8.0f, c_margin = 16.0f;
            constexpr uint8 c_enemyLand = FactionLayer::Neutral - 1;
            const float maxDistance = glm::max(m_settings.sandboxWaveMaxDistance, distance);
            const auto enemyAt = [&](float d) { return m_faction.sample(m_basePos.x + dir.x * d, m_basePos.z + dir.z * d) <= c_enemyLand; };
            while (distance < maxDistance && !(enemyAt(distance) && enemyAt(distance + c_step)))
                distance += c_step;
            distance = glm::min(distance + c_margin, maxDistance);
        }
        m_waveOrigin = m_basePos + dir * distance;
        m_waveDest = waveTargetFrom(m_waveOrigin);
    }
    m_wavePendingBudget += budget;
    // Roll the composition among the unlocked archetypes, never the same one twice in a row.
    int eligible[c_numWaveArchetypes];
    int numEligible = 0;
    const int level = m_nightIndex;
    const bool firstNight = m_nightIndex == 1;
    for (int i = 0; i < c_numWaveArchetypes; ++i)
    {
        const WaveArchetype& arch = c_waveArchetypes[i];
        const bool unlocked = level >= arch.minWave || (firstNight && arch.firstNight >= 0 && m_nightWave >= arch.firstNight);
        if (unlocked && (i != m_lastArchetype || numEligible == 0))
            eligible[numEligible++] = i;
    }
    if (numEligible > 1 && eligible[0] == m_lastArchetype)
    {
        eligible[0] = eligible[numEligible - 1];
        --numEligible;
    }
    const int pick = eligible[glm::clamp((int)(glm::linearRand(0.0f, 1.0f) * (float)numEligible),
        0, numEligible - 1)];
    m_lastArchetype = pick;
    m_waveMix.clear();
    for (const auto& entry : c_waveArchetypes[pick].mix)
        if (entry.weight > 0.0f)
            m_waveMix.push_back({ entry.type, entry.weight * glm::linearRand(0.6f, 1.4f) });
    // Sprinkle: one strong type on top of the recipe. The mix weights are per body; `share` is a share of points.
    const auto addShare = [&](ENpcType type, float share)
    {
        float cost = 0.0f;
        for (const WaveMixEntry& e : m_waveMix)
            cost += e.weight * waveCostOf(e.type);
        m_waveMix.push_back({ type, share * cost / ((1.0f - share) * waveCostOf(type)) });
    };
    {
        constexpr float c_sprinkleShare = 0.15f, c_rareChance = 0.15f;
        constexpr struct { ENpcType type; int minLevel; int rareLevel; } c_sprinkles[] = {
            { ENpcType::Warrior, 1, 1 }, { ENpcType::Bulwark, 1, 1 }, { ENpcType::Elite, 3, 3 }, { ENpcType::Brute, 2, 2 },
            { ENpcType::Spawner, 4, 4 }, { ENpcType::Aegis, 4, 4 } };
        ENpcType candidates[2];
        int numCandidates = 0;
        for (const auto& s : c_sprinkles)
        {
            bool inMix = false;
            for (const WaveMixEntry& e : m_waveMix)
                inMix |= e.type == s.type;
            if (inMix || level < s.rareLevel || budget * c_sprinkleShare < 0.5f * waveCostOf(s.type))
                continue;
            if (level < s.minLevel && glm::linearRand(0.0f, 1.0f) >= c_rareChance)
                continue;
            if (numCandidates == 2)
                candidates[0] = candidates[1];
            candidates[glm::min(numCandidates, 1)] = s.type;
            numCandidates = glm::min(numCandidates + 1, 2);
        }
        if (numCandidates > 0)
            addShare(candidates[glm::linearRand(0.0f, 1.0f) < 0.5f ? 0 : numCandidates - 1], c_sprinkleShare);
    }
    // Heavies (Giant, Titan) on top of the recipe. See CoopWaves.md.
    {
        constexpr float c_scatterChance = 0.3f, c_maxHeavyShare = 0.5f;
        constexpr struct { ENpcType type; int scatterLevel, mainLevel; float scatterBodies, mainShare; } c_heavies[] = {
            { ENpcType::Giant, 4, 5, 2.0f, 0.2f }, { ENpcType::Titan, 5, 6, 1.0f, 0.15f } };
        for (const auto& h : c_heavies)
        {
            bool inMix = false;
            for (const WaveMixEntry& e : m_waveMix)
                inMix |= e.type == h.type;
            if (inMix || level < h.scatterLevel || budget <= 0.0f)
                continue;
            const float body = waveCostOf(h.type) / budget; // the share of the points one body takes
            float share;
            if (level >= h.mainLevel)
                share = glm::max(h.mainShare, body);
            else if (glm::linearRand(0.0f, 1.0f) < c_scatterChance)
                share = h.scatterBodies * body;
            else
                continue;
            if (share <= c_maxHeavyShare)
                addShare(h.type, share);
        }
    }
    // Body cap: the mix shifts toward costly types so the points fit the bodies allowed; fodder keeps a share of bodies.
    if (m_wavePendingBudget > 0.0f)
    {
        const int waveMax = glm::max(m_settings.waveMaxBodies, 8);
        const int maxBodies = glm::clamp(m_settings.waveTargetAlive - aiAlive, waveMax / 8, waveMax);
        const float fodderFloor = glm::clamp(m_settings.waveFodderShare, 0.0f, 0.95f);
        const auto isFodder = [&](ENpcType type)
        {
            return fodderFloor > 0.0f && (type == ENpcType::Swarm || type == ENpcType::Runner || type == ENpcType::Grunt);
        };
        if (fodderFloor > 0.0f && m_waveMix.size() < m_waveMix.capacity())
        {
            bool any = false;
            for (const WaveMixEntry& e : m_waveMix)
                any |= isFodder(e.type);
            if (!any)
                m_waveMix.push_back({ ENpcType::Swarm, 1e-4f });
        }
        const auto meanCost = [&](float a, float* outFodderScale = nullptr)
        {
            float fodderWeight = 0.0f, fodderCost = 0.0f, restWeight = 0.0f, restCost = 0.0f;
            for (const WaveMixEntry& e : m_waveMix)
            {
                if (isFodder(e.type))
                {
                    fodderWeight += e.weight;
                    fodderCost += e.weight * waveCostOf(e.type);
                    continue;
                }
                const float w = e.weight * std::pow(waveCostOf(e.type), a);
                restWeight += w;
                restCost += w * waveCostOf(e.type);
            }
            float scale = 1.0f;
            if (fodderWeight > 0.0f && restWeight > 0.0f && fodderWeight < fodderFloor * (fodderWeight + restWeight))
                scale = fodderFloor * restWeight / ((1.0f - fodderFloor) * fodderWeight);
            if (outFodderScale)
                *outFodderScale = scale;
            const float weight = fodderWeight * scale + restWeight;
            return weight > 0.0f ? (fodderCost * scale + restCost) / weight : 1.0f;
        };
        const float wantedCost = m_wavePendingBudget / (float)maxBodies;
        float shift = 0.0f;
        if (meanCost(0.0f) < wantedCost)
        {
            constexpr float c_poolWeight = 0.01f;
            constexpr struct { ENpcType type; int level; } c_elitePool[] = {
                { ENpcType::Brute, 2 }, { ENpcType::Elite, 3 }, { ENpcType::Aegis, 4 }, { ENpcType::Giant, 5 },
                { ENpcType::Titan, 6 }, { ENpcType::Lobber, 7 } };
            for (const auto& p : c_elitePool)
            {
                bool inMix = false;
                for (const WaveMixEntry& e : m_waveMix)
                    inMix |= e.type == p.type;
                if (!inMix && level >= p.level && m_waveMix.size() < m_waveMix.capacity())
                    m_waveMix.push_back({ p.type, c_poolWeight });
            }
            float lo = 0.0f, hi = 4.0f;
            if (meanCost(hi) > wantedCost)
                for (int i = 0; i < 20; ++i)
                {
                    const float mid = 0.5f * (lo + hi);
                    (meanCost(mid) < wantedCost ? lo : hi) = mid;
                }
            shift = hi;
        }
        float fodderScale = 1.0f;
        meanCost(shift, &fodderScale);
        for (WaveMixEntry& e : m_waveMix)
            e.weight *= isFodder(e.type) ? fodderScale : std::pow(waveCostOf(e.type), shift);
    }
    m_waveRadius = waveSpawnRadius(m_wavePendingBudget);
    // One planned lane from the spawn ring to the Base.
    Globals::navSystem.seedPath(CoopAiTeam, m_waveOrigin, m_waveDest, laneSeedSpeed(), laneSeedWidth());
    Log::info(oc::format("Co-op: wave {} incoming - budget {:.0f} ({}) from ({:.0f}, {:.0f})", m_waveIndex,
        budget, c_waveArchetypes[pick].name, m_waveOrigin.x, m_waveOrigin.z));
    glm::vec3 fogPos = m_waveOrigin;
    fogPos.y = groundY(fogPos.x, fogPos.z, m_basePos.y);
    const float fogRadius = glm::min(m_waveRadius, m_settings.sandboxWaveDistance * 0.5f);
    addSpawnFog(fogPos, fogRadius);
    if (m_isServer)
    {
        uint8 buffer[24];
        NetWriter writer(buffer);
        writer.write<uint16>((uint16)m_waveIndex);
        writer.write<float>(fogPos.x); writer.write<float>(fogPos.y); writer.write<float>(fogPos.z);
        writer.write<float>(fogRadius);
        Globals::networkManager.fireNetworkEvent("GWv", writer.data());
    }
}

// Trickle spawner (authority, per frame, "Spawns per frame"). Spawns are rolled serially on main, then created in one batch.
void GameMatch::tickCoopSpawns()
{
    ProfileScope scope("Coop spawn trickle", EProfileCategory::Game);
    oc::small_vector<NpcSystem::LooseSpawn, 64> spawns;
    int budget = glm::max(m_settings.spawnsPerFrame, 1);
    while (budget > 0 && m_wavePendingBudget > 0.0f)
    {
        --budget;
        // A roll the remaining budget cannot afford downgrades to the cheapest type; if that does not fit, the wave is done.
        ENpcType type = sampleMix(m_waveMix);
        if (waveCostOf(type) > m_wavePendingBudget)
        {
            for (const WaveMixEntry& e : m_waveMix)
                if (waveCostOf(e.type) < waveCostOf(type))
                    type = e.type;
            if (waveCostOf(type) > m_wavePendingBudget)
            {
                m_wavePendingBudget = 0.0f;
                break;
            }
        }
        m_wavePendingBudget -= waveCostOf(type);
        constexpr float c_spawnSpacing = 2.0f;
        glm::vec3 pos;
        for (int attempt = 0; attempt < 6; ++attempt)
        {
            const float a = glm::linearRand(0.0f, glm::two_pi<float>());
            const float r = glm::min(m_waveRadius, m_settings.sandboxWaveDistance * 0.5f) * std::sqrt(glm::linearRand(0.0f, 1.0f));
            pos = m_waveOrigin + glm::vec3(std::cos(a) * r, 0.0f, std::sin(a) * r);
            pos.y = groundY(pos.x, pos.z, m_basePos.y) + 1.0f;
            bool clear = true;
            for (int i = 0; i < m_waveRecentCount && clear; ++i)
                clear = glm::distance(m_waveRecent[i], glm::vec2(pos.x, pos.z)) >= c_spawnSpacing;
            if (clear)
                break;
        }
        m_waveRecent[m_waveRecentNext] = glm::vec2(pos.x, pos.z);
        m_waveRecentNext = (m_waveRecentNext + 1) % c_waveRecentSpawns;
        m_waveRecentCount = glm::min(m_waveRecentCount + 1, c_waveRecentSpawns);
        spawns.push_back({ .pos = pos,
            .orderDest = m_waveDest + glm::vec3(glm::linearRand(-4.0f, 4.0f), 0.0f,
                glm::linearRand(-4.0f, 4.0f)),
            .type = type, .team = (uint8)CoopAiTeam, .hasOrder = true });
    }
    m_npcs.spawnLooseUnits(oc::span<const NpcSystem::LooseSpawn>(spawns.data(), spawns.size()));
}

// ---- the trickle's save state ----

// Pending trickle state. Everything the trickle reads is written here; the spacing ring is left out on purpose.
void GameMatch::saveTrickle(AssetNode& root) const
{
    AssetNode& wave = root.addChild("WaveTrickle");
    wave.set("Pending", m_wavePendingBudget);
    wave.set("Origin", m_waveOrigin);
    wave.set("Dest", m_waveDest);
    wave.set("Radius", m_waveRadius);
    wave.set("LastArchetype", oc::to_string(m_lastArchetype));
    for (const WaveMixEntry& e : m_waveMix)
    {
        AssetNode& entry = wave.addChild("Mix"); // Type is the raw ENpcType int (append-only)
        entry.values = { oc::to_string((int)e.type), oc::to_string(e.weight) };
    }
}

// Counterpart of saveTrickle. A save with no trickle node clears the budget.
void GameMatch::loadTrickle(const AssetNode& root)
{
    m_wavePendingBudget = 0.0f;
    if (const AssetNode* wave = root.find("WaveTrickle"))
    {
        m_wavePendingBudget = glm::max(wave->find("Pending") ? wave->find("Pending")->asFloat() : 0.0f, 0.0f);
        m_waveOrigin = wave->find("Origin") ? wave->find("Origin")->asVec3() : m_waveOrigin;
        m_waveDest = wave->find("Dest") ? wave->find("Dest")->asVec3() : m_waveDest;
        m_lastArchetype = wave->find("LastArchetype") ? wave->find("LastArchetype")->asInt() : -1;
        m_waveMix.clear();
        for (const AssetNode* entry : wave->findAll("Mix"))
        {
            if (m_waveMix.size() >= m_waveMix.capacity())
                break; // fixed_vector: a hand-edited save cannot overrun it
            const int type = glm::clamp(entry->asInt(0), 0, (int)ENpcType::Count - 1);
            m_waveMix.push_back({ (ENpcType)type, glm::max(entry->asFloat(1), 0.0f) });
        }
        // Older saves have no Radius: re-derive it from the points left.
        m_waveRadius = wave->find("Radius") ? glm::clamp(wave->find("Radius")->asFloat(), 8.0f, c_waveRadiusMax)
                                            : waveSpawnRadius(m_wavePendingBudget);
        if (m_waveMix.empty())
            m_wavePendingBudget = 0.0f;
        else if (m_wavePendingBudget > 0.0f)
            Globals::navSystem.seedPath(CoopAiTeam, m_waveOrigin, m_waveDest, laneSeedSpeed(), laneSeedWidth());
    }
}
