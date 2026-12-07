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

// Wave ARCHETYPES: every wave rolls ONE recipe - a named mix of up to 4 unit types - gated by the
// wave index so early waves stay simple and the heavy stuff unlocks over time. Single-type rushes
// and combined-arms mixes both happen, but never every type in every wave; queueWave jitters the
// picked recipe's weights so two waves of the same archetype still differ.
namespace
{
    struct WaveArchetype
    {
        const char* name;
        int minWave; // first wave index this recipe can roll (m_waveIndex is 1-based at roll time)
        struct { ENpcType type; float weight; } mix[5]; // weight 0 = unused slot
        // THE FIRST NIGHT (the sandbox world, where the recipes unlock by night): the wave of that night (0-based)
        // from which this recipe can roll already, under its minWave; -1 = not before its minWave. So the first
        // night is not swarm after swarm: its first wave is the plain swarm, and the light mixes come in after it.
        int firstNight = -1;
    };
    // The ELITE tier (Elite/Giant/Titan/Lobber) enters at wave 7 and dominates from ~10 on: the
    // Lobber's splash shells punish packed defences, the Giant/Titan soak turret fire, and the
    // budget growth is what lets a late wave afford a Titan next to its escort.
    constexpr WaveArchetype c_waveArchetypes[] = {
        { "swarm",           1, { { ENpcType::Swarm, 1.0f } } },
        { "swarm + runners", 2, { { ENpcType::Swarm, 0.75f }, { ENpcType::Runner, 0.25f } }, 1 },
        { "grunt push",      2, { { ENpcType::Grunt, 0.65f }, { ENpcType::Swarm, 0.35f } }, 1 },
        { "skirmish",        2, { { ENpcType::Swarm, 0.5f }, { ENpcType::Runner, 0.25f },
                                  { ENpcType::Grunt, 0.25f } }, 2 },
        { "brute pack",      2, { { ENpcType::Brute, 0.15f }, { ENpcType::Grunt, 0.25f },
                                  { ENpcType::Swarm, 0.6f } } },
        { "runner rush",     3, { { ENpcType::Runner, 1.0f } }, 3 },
        { "spitter probe",   3, { { ENpcType::Spitter, 0.15f }, { ENpcType::Swarm, 0.85f } } }, // no spitter on the first night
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
    // NOT glm::linearRand: it builds its value from std::rand() % 255 bytes, so it never comes within ~0.4 % of its max
    // (and skips a small slice in every 1/255 of the range) - the mix's LAST entry, a Titan at a fraction of a percent
    // of the weight, was never rolled. A SplitMix64 step, its top 24 bits into [0, 1).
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

// The wave clock (authority, co-op only). The actual entity spawns are TRICKLED by tickCoopSpawns
// - a They-are-Billions-sized wave materialized in one frame would be a multi-hundred-spawn hitch.
void GameMatch::tickWaves(float deltaSec)
{
    // A NIGHT BUILDS UP: each wave is bigger than the one before ("Wave growth per wave"), and the size and the pause
    // both vary at random ("Wave variation") - the night has lulls and peaks, and its last hours are its worst.
    // m_waveScale is rolled for the NEXT wave (at dawn for the night's first one, at each launch for the one after),
    // so the HUD's "Next wave power" shows the wave that will come.
    const float variation = glm::clamp(m_settings.waveVariation, 0.0f, 0.9f);
    const auto rollNextWave = [&]
    {
        m_waveScale = (1.0f + m_settings.waveGrowthPerWave * (float)m_nightWave) * glm::linearRand(1.0f - variation, 1.0f + variation);
    };
    { // the light rules: demons come out at night only
        const bool night = Globals::settings.sky.sunHeight() < 0.0f;
        // A HAND-SET time of day (the "Time of day (h)" tweak, m_timeOfDayEdited) is not a day that passed: THE DAY
        // NUMBER STAYS (the HUD's "Day N" / "Night N": m_nightIndex + 1 by day, m_nightIndex at night). So a jump from
        // day N into the night makes it night N (the count goes up, as at a dusk), and a jump from night N back into
        // the day makes it day N again (the count goes DOWN by one - a dawn would have made it day N + 1). The wave
        // level (waveLevel: the day number - 1) is then the same on both sides of the jump, and so is the wave power.
        const bool edited = m_timeOfDayEdited;
        m_timeOfDayEdited = false;
        if (night != m_night && edited)
        {
            m_night = night;
            if (night)
            {
                ++m_nightIndex;
                if (m_nightWave == 0)
                    m_waveTimer = 0.0f; // the night's first wave, as at a dusk
            }
            else
            {
                m_nightIndex = glm::max(m_nightIndex - 1, 0);
                m_wavePendingBudget = 0.0f; // nothing more comes out in daylight
                m_nightWave = 0;
                rollNextWave(); // the same night's first wave again
            }
        }
        else if (night != m_night)
        {
            m_night = night;
            if (night)
            {
                ++m_nightIndex;
                m_waveTimer = 0.0f; // the first wave launches at dusk
                Log::info(oc::format("Co-op: night {} falls", m_nightIndex));
            }
            else
            {
                m_wavePendingBudget = 0.0f; // nothing more comes out in daylight
                m_nightWave = 0;
                rollNextWave(); // the coming night's first wave
                Log::info(oc::format("Co-op: dawn after night {}", m_nightIndex));
            }
        }
        if (!night)
            return;
        // The night's first wave waits for the Beacon: its ignition (tickBeacon) must be over before a demon comes out.
        if (m_nightWave == 0 && m_settings.beaconEnabled && m_beaconSet && m_beaconIgnite < 1.0f)
            return;
        // After a load no wave comes out before the faction land is back (m_factionSettleIn): it picks the spawn point.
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

// THE WEATHER (co-op, authority; "Game/Weather"). The values go into the Synced "Weather" rows, so every peer builds the
// same snowpack. Whether it falls as rain or snow is the climate's (the renderer splits it by the air temperature). Only
// the authority rolls, so the plain RNG is fine here (the values travel, the rolls do not).
// THE AIR: a night is colder (or warmer) by a random offset, rolled at dusk; the dawn clears it. The match's end clears
// the precipitation too (night false).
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
        if (matchEnd) // dry (a dawn leaves the running spell's rain: tickCoopWeather)
        {
            w.precipitation = 0.0f;
            Tweak::notifyChanged(w.precipitation);
        }
    }
    Tweak::notifyChanged(w.temperatureOffset);
}

// THE PRECIPITATION comes in SPELLS: each lasts a random time ("Spell min / max (s)") and is DRY, or WET by the chance
// of the time of day ("Rain chance at night" / "by day"), its strength between "Rain min" and "Rain max" by the SQUARE of
// the roll (mostly light, now and then a storm). The row eases to the spell's value in 1 s steps over c_easeSeconds, so
// a shower comes and goes. A dusk or a dawn ends the running spell: the new time of day rolls its own.
void GameMatch::tickCoopWeather(float deltaSec)
{
    const int night = Globals::settings.sky.sunHeight() < 0.0f ? 1 : 0;
    if (night != m_weatherNight)
    {
        const bool first = m_weatherNight < 0;
        m_weatherNight = night;
        setCoopWeather(night != 0);
        m_weatherSpell = 0.0f;
        if (first) // a new match, a load: from the row as it is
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

// The light rules own three runtime params. The sandbox world: a field does not push a demon (it walks in and burns),
// daylight burns the AI team, and the solar yield follows the daylight. Every other mode gets the neutral values.
void GameMatch::stampLightRules()
{
    GameUnitParams& unit = Globals::settings.game.unitParams;
    unit.fieldPush = !m_sandboxWorld || m_settings.fieldsBlockDemons;
    unit.sunBurnTeam = m_sandboxWorld ? (int)CoopAiTeam : -1;
    unit.slowTeam = m_sandboxWorld ? (int)CoopAiTeam : -1;
    unit.slowMult = glm::clamp(m_settings.demonSpeed, 0.05f, 2.0f);
    unit.fieldSlowMult = glm::clamp(m_settings.demonFieldSpeed, 0.05f, 1.0f);
    unit.shadowTeam = m_sandboxWorld && m_settings.demonShadowForm ? (int)CoopAiTeam : -1;
    // The burn starts only with the sun OVER the horizon (daylight() already rises a little under it, for the dusk
    // of the fields and the mirrors): a wave that comes out right after sunset must not burn in the dark.
    const float sunBurn = m_sandboxWorld ? glm::smoothstep(0.02f, 0.2f, Globals::settings.sky.sunHeight()) : 0.0f;
    unit.sunDps = m_settings.sunlightDps * sunBurn;
    unit.sunShare = m_settings.sunlightShare * sunBurn; // a Titan's 3200 health took minutes at the flat rate alone
    Globals::settings.game.structures.solarDaylight = daylight();
    Globals::settings.game.structures.fieldNight = m_sandboxWorld ? 1.0f - daylight() : 1.0f; // elsewhere no field sleeps
}

float GameMatch::daylight() const
{
    return m_sandboxWorld ? glm::smoothstep(-0.05f, 0.15f, Globals::settings.sky.sunHeight()) : 1.0f;
}

// THE SHROUD's night (0 = day .. 1 = night), from the sun. AT DUSK (the afternoon) it comes in over a sun-height span of
// 0.2 down to duskFull ("Shroud full at sun height (dusk)"; 0 = the horizon). AT DAWN it goes from sun height 0 to 0.25.
// Both are 1 under the horizon and 0 at noon, so the switch does not show. The clouds (tickBeacon) and the faction
// look (tickFaction) follow it.
static float shroudNight(float duskFull)
{
    const SkyParams& sky = Globals::settings.sky;
    return 1.0f - (sky.timeOfDay >= 12.0f ? glm::smoothstep(duskFull, duskFull + 0.2f, sky.sunHeight()) : glm::smoothstep(0.0f, 0.25f, sky.sunHeight()));
}

// THE BEACON. The cloud hole is the clouds' vortex: this only places it on the Base and drives its three live values
// (the strength is a Runtime row, the spin is CPU-only, the coverage and its two variations are Runtime rows), so nothing here re-bakes a
// shader after the one-time enable. Every instance runs it off its own structure mirror.
glm::vec3 GameMatch::waveTargetFrom(const glm::vec3& origin) const
{
    // The nearest standing own-team building (no road piece, no rubble). A structure on a FLYING ship is invulnerable
    // (out of the world), so it never counts; a landed ship's do. 6 m short of it, on the wave's side: the swarm comes
    // up to it and the AI picks its targets there.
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
    if (best == FLT_MAX) // nothing on the land: under the ship (else the Base site)
    {
        target = m_ship.exists() ? m_ship.position() : m_basePos;
        target.y = groundY(target.x, target.z, m_basePos.y);
    }
    glm::vec2 toward(origin.x - target.x, origin.z - target.z);
    const float len = glm::length(toward);
    toward = len > 1e-3f ? toward / len : glm::vec2(1.0f, 0.0f);
    return target + glm::vec3(toward.x, 0.0f, toward.y) * glm::min(6.0f, len);
}

// THE RAIDERS (authority, every second). A wave unit's march order ends at its building (arrival, or the first enemy
// structure inside "Order break radius"), and from then on its AI looks for targets only within "Target search radius"
// (the range gate: Targeting range gates in Docs/Context/Game/Modes.md). With the next building farther than that, it
// stood where it broke the first one. So: every AI-team unit with NO order (a wave's after its march, a Spawner's
// brood) whose nearest standing own building (waveTargetFrom's rule: no road piece, no rubble, not invulnerable) is
// past that radius gets a new march order to it - 6 m short on its own side, +-2 m of jitter. Near enough, its AI has it.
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
    for (const EntityPtr& e : Globals::world.rootEntities()) // every unit is a World root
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
    // While the beacon runs, the BEAM carries the Base's light (below), so the Base's own bubble light is off. Outside
    // the sandbox (PvP) this never runs and the Base keeps its bubble light.
    if (baseField)
        baseField->emitter.setBubbleLight(!m_settings.beaconEnabled);
    if (!m_settings.beaconEnabled)
    {
        restoreBeacon();
        return;
    }
    if (!base)
        return;
    // The force bake is one horizontal slice of the fields ("Force/Bake" "Sample height", made for the y = 0 maps):
    // on the terrain it goes 1 m over the Base's ground, where the bodies around the base are (the Base's origin is
    // 3 m over its ground). ~GameMatch puts the old height back.
    // On the SHIP the Beacon flies: the slice stays 1 m over its last ground (m_basePos: where the ship last landed).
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
    // THE HOLE FOLLOWS THE BEACON (the ship's flies): the eye's centre is a live UBO value (clouds_vortexCentre), so a
    // move each tick re-bakes nothing.
    clouds.vortexCentreXKm = basePos.x * 0.001f;
    clouds.vortexCentreZKm = basePos.z * 0.001f;
    // Power = the Base field's output (it latches dark when starved). The charge shows only in the spin: the Base's
    // generation only pays its standing draw, so a store a siege drained stays low until the field goes dark.
    const float charge = base->capacity[0] > 0.0f ? glm::clamp(base->store[0] / base->capacity[0], 0.0f, 1.0f) : 0.0f;
    const bool alive = !base->blueprint && base->health > 0.0f;
    const float target = alive ? glm::clamp(base->emitter.outputFrac, 0.0f, 1.0f) : 0.0f;
    m_beaconPower += (target - m_beaconPower) * (1.0f - std::exp(-glm::max(deltaSec, 0.0f) / 2.0f));
    // The SHROUD's night: the clouds close at dusk and open at dawn by it (the night's first wave is due at the horizon:
    // it waits for the ignition below).
    const float night = shroudNight(m_settings.shroudDuskSunHeight);
    // THE IGNITION: at dusk the clouds close first, with no hole. "Ignite delay" after the clouds are closed the Beacon turns
    // on, in three steps. THE GLOW ("Beam glow time", m_beaconGlow 0 -> 1): a short beam on the Base brightens. THE CLIMB
    // ("Beam climb time", m_beaconClimb): its tip goes up to the cloud base, slow near the ground and faster in the sky.
    // THE PIERCE ("Pierce time", m_beaconIgnite): the beam TEARS through - the hole is there within the first quarter,
    // as a small eye, and the eye then GROWS to its size over the rest (the vortex's live "Eye size scale").
    // AT DAWN: the clouds start to open (the shroud's night falls under 1), the light goes off (the glow runs back), then
    // the hole closes SLOWLY (the pierce runs back over "Hole close time": calm, like the clouds drifting shut).
    const float dt = glm::max(deltaSec, 0.0f);
    m_beaconNightSec = night >= 0.999f ? m_beaconNightSec + dt : 0.0f;
    // On: the clouds closed + the delay. Off: only when the shroud is down to "Light off at shroud" (dawn: the clouds
    // are half open and a lot of sun is through them already). Then the beam FADES out over "Beam fade out time".
    if (!m_beaconLit)
        m_beaconLit = night >= 0.999f && m_beaconNightSec >= m_settings.beaconIgniteDelay;
    else if (night < glm::clamp(m_settings.beaconOffShroud, 0.0f, 0.99f))
        m_beaconLit = false;
    const bool lit = m_beaconLit;
    // THE TIP RISES FROM THE FIRST MOMENT: the climb runs WITH the glow, over both times together (the beam brightens
    // while it grows). Tried the glow first with the beam held short, then the climb: the beam stood still for the glow's
    // time before it moved.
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
    else if (m_beaconGlow > 0.0f) // DAWN: the light goes off first (the whole beam fades), then the hole closes
        m_beaconGlow = glm::max(m_beaconGlow - dt / glm::max(m_settings.beaconFadeSeconds, 0.01f), 0.0f);
    else
    {
        m_beaconClimb = 0.0f;
        m_beaconIgnite = glm::max(m_beaconIgnite - dt / glm::max(m_settings.beaconCloseSeconds, 0.1f), 0.0f);
    }
    // The tear: 0 until the beam is at the clouds, full within the first quarter. The CLOSE (unlit) is calm: the hole
    // fades over the whole "Hole close time", like the clouds drifting shut.
    const float pierce = glm::smoothstep(0.0f, lit ? 0.25f : 1.0f, m_beaconIgnite);
    const float grow = glm::mix(0.05f, 1.0f, glm::smoothstep(0.0f, 1.0f, m_beaconIgnite));
    // The hole follows the IGNITION, not the shroud: it stays open under the beam while the clouds thin at dawn. The
    // day's hole ("Day hole strength", full size) comes in with the daylight where the ignition's is weaker.
    const float dayHole = glm::clamp(m_settings.beaconDayStrength, 0.0f, 1.0f) * (1.0f - night);
    clouds.vortexEyeScale = pierce >= dayHole && pierce > 0.0f ? grow : 1.0f;
    clouds.vortexStrength = m_beaconPower * glm::max(pierce, dayHole);
    clouds.vortexSpinDegPerMin = glm::mix(m_settings.beaconCalmSpin, m_settings.beaconPressureSpin, night * (1.0f - charge));
    // The coverage in use (the override: the "Coverage" tweak stays the user's): the day's - "Coverage" with its day
    // variation (more at sunrise / sunset, a drift over the day) - going to the shroud's by night.
    clouds.coverageOverride = glm::clamp(glm::mix(clouds.dayCoverage(Globals::settings.sky), m_settings.shroudCoverage, night), 0.0f, 1.0f);
    // The night's deck is UNIFORM: no weather-map or macro spread, so the shroud covers the whole sky.
    clouds.coverageVariation = m_beaconSaved.coverageVariation * (1.0f - night);
    clouds.macroVariation = m_beaconSaved.macroVariation * (1.0f - night);

    // The beam, from the Base's top: it lights the ground and the buildings around it, and the fog apply draws its
    // column in the air (see BeamLight in the renderer's Light.ixx).
    // Only while LIT (the glow): by day the Beacon is dark (its diamond and the cloud hole still mark it).
    // It also lights the clouds around the hole: the vortex's eye light (a live value), on the eye's axis = the Base.
    const float beam = m_beaconPower;
    const bool beamOn = beam >= 0.02f && m_beaconGlow > 0.0f && m_settings.beaconLightIntensity > 0.0f;
    const glm::vec3 beamColor(1.0f, 0.82f, 0.45f);
    clouds.vortexLightColor = beamColor;
    const float glow = glm::smoothstep(0.0f, 1.0f, m_beaconGlow);
    clouds.vortexLightIntensity = beamOn ? glm::max(m_settings.beaconCloudLight, 0.0f) * beam * pierce * glow : 0.0f;
    // THE BEAM'S LIGHT ON SURFACES is the Base's bubble light in the beam's colour: the same point light the Force system
    // gives a bubble (lifted "Bubble light height" x r over the bubble centre, range "Bubble light range" x r, intensity
    // "Bubble light intensity" x r^2 - the "Force/Glow" tweaks), from the Base's LIVE bubble, so it shrinks with the field
    // when the Base starves, x the glow, so it comes and goes with the beam. The Base's own bubble light is off while the
    // beacon runs (above): one light for the Base, not two. Independent of "Beam light intensity" (the column's glow).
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
    // The tip's height grows GEOMETRICALLY (a constant factor per second): slow near the ground, faster in the sky -
    // from c_startHeight up to the cloud base (the climb), then on to the full height over the first quarter of the
    // pierce. Both by a LINEAR progress: an eased one (the hole's smoothstep) held the tip still at the cloud base.
    constexpr float c_startHeight = 2.0f;
    const float climbed = c_startHeight * std::pow(toClouds / c_startHeight, m_beaconClimb);
    const float height = climbed * std::pow(fullHeight / climbed, glm::clamp(m_beaconIgnite / 0.25f, 0.0f, 1.0f));
    const glm::vec3 foot = basePos + up * 3.2f; // over the Base's crown, under its diamond, which floats INSIDE the beam (base.pre)
    // The tall beam is the glow in the air ALONE (addBeamColumn: not in the light grid, which holds every 32 m grid in a
    // light's range - the tall beam with its range took gigabytes of it). Its light on surfaces is the point light above.
    const float range = glm::max(m_settings.beaconLightRange, 1.0f);
    const float radius = glm::max(m_settings.beaconBeamRadius, 0.05f);
    const float intensity = m_settings.beaconLightIntensity * beam * glow;
    Globals::rendererVK.addBeamColumn(BeamLight(foot + up * (height * 0.5f), range, beamColor, intensity, up, radius, height,
        height * glm::clamp(m_settings.beaconBeamTipFade, 0.0f, 1.0f))); // the tip fades at every height: soft while it climbs too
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
        // The bank on the ground, wider than the spawn blob.
        RendererVKLayout::FogVolumeInfo bank;
        bank.pos = site.pos + up * 5.0f;
        bank.density = m_settings.spawnFogDensity * fade;
        bank.halfExtents = glm::vec3(site.radius * 1.4f, 9.0f, site.radius * 1.4f);
        bank.edgeSoftness = 0.8f;
        bank.albedo = smoke;
        bank.emissive = m_settings.spawnFogGlow;
        Globals::rendererVK.addFogVolume(bank);
        // The column: the demons come down out of the clouds. Thinner than the bank, up to the cloud base.
        const float height = glm::max(Globals::settings.clouds.bottom - site.pos.y, 60.0f);
        RendererVKLayout::FogVolumeInfo column = bank;
        column.pos = site.pos + up * (height * 0.5f);
        column.density = bank.density * 0.5f;
        column.halfExtents = glm::vec3(site.radius * 0.45f, height * 0.5f, site.radius * 0.45f);
        column.edgeSoftness = 1.0f;
        Globals::rendererVK.addFogVolume(column);
        // THE SIGNAL: a red beam through the column, from the ground to the cloud base, that pulses - a beam's glow is
        // not dimmed by the fog or the distance (vol_apply), so the players see from the Base where a wave comes down.
        // Red, to tell it from an outpost's steady violet beam. One of the frame's beam columns.
        if (m_settings.spawnBeamGlow > 0.0f)
        {
            const float pulse = 0.65f + 0.35f * std::sin(site.age * 4.0f);
            Globals::rendererVK.addBeamColumn(BeamLight(site.pos + up * (height * 0.5f), glm::max(site.radius * 1.5f, 20.0f),
                glm::vec3(1.0f, 0.16f, 0.2f), m_settings.spawnBeamGlow * fade * pulse, up, glm::max(m_settings.spawnBeamRadius, 0.05f),
                height, height * 0.3f));
        }
    }
    // The fields clear the fog: AFTER the sites above (a clearing volume removes what the list holds before it).
    if (m_settings.fieldFogClear > 0.0f)
    {
        constexpr size_t c_maxClear = 16; // every volume is one box test per froxel
        for (size_t i = 0; i < glm::min(m_fieldZones.size(), c_maxClear); ++i)
        {
            const glm::vec4& zone = m_fieldZones[i];
            RendererVKLayout::FogVolumeInfo clear;
            clear.pos = glm::vec3(zone);
            clear.density = -glm::min(m_settings.fieldFogClear, 1.0f);
            clear.halfExtents = glm::vec3(zone.w); // a box around the sphere: its soft edge rounds the corners off
            clear.edgeSoftness = 0.45f;
            clear.albedo = glm::vec3(0.0f);
            clear.emissive = 0.0f;
            Globals::rendererVK.addFogVolume(clear);
        }
    }
}

// THE FACTION LAYER (Game:Faction): made around the Base when it exists; every frame it gets its sources and a slice
// of its spread. At the end of each sweep the renderer gets the bytes for the look.
void GameMatch::tickFaction(float deltaSec)
{
    const GameFactionSettings& s = Globals::settings.game.faction;
    if (!m_sandboxWorld || !s.enabled)
    {
        m_factionSettleIn = -1.0f; // no layer: nothing for the waves to wait for
        if (m_faction.valid())
        {
            m_faction.clear();
            Globals::rendererVK.clearFactionMap();
        }
        return;
    }
    const StructureSystem::Ref* base = nullptr;
    for (const StructureSystem::Ref& ref : m_structures.structures()) // the Base is the first structure spawned
        if (ref.type == EStructureType::Base && ref.state && ref.owner && ref.state->team == 0)
        {
            base = &ref;
            break;
        }
    const glm::vec3 basePos = base ? base->owner->pos : glm::vec3(0.0f);
    tickOutposts(deltaSec, base ? &basePos : nullptr);
    // BY DAY only the land the enemy's sources hold has the enemy's look; BY NIGHT all land under neutral has it (the
    // untouched land starts one byte under neutral). The renderer does the step: a live value, no upload.
    Globals::rendererVK.setFactionNight(shroudNight(m_settings.shroudDuskSunHeight));
    // The renderer puts "Tint curve" on the bytes on their way to the GPU: its copy holds the curve it was sent with.
    const float curve = Globals::settings.terrain.factionTintCurve;
    const auto send = [&](const glm::ivec4* dirty) // dirty null = all of the map (both images of the renderer's pair, over the next two sends)
    {
        Globals::rendererVK.setFactionMap(m_faction.bytes(), FactionLayer::Size, m_faction.origin(), m_faction.cellSize(), m_faction.startValue(), dirty, curve);
    };
    if (!m_faction.valid())
    {
        if (!base)
        {
            m_factionSettleIn = -1.0f; // no Base: no land to restore
            return;
        }
        m_faction.reset(glm::vec2(base->owner->pos.x, base->owner->pos.z), s.cellSize, (uint8)glm::clamp(s.startValue, 0, 255));
        send(nullptr);
        return; // one send a frame: the spread starts next frame
    }
    if (Globals::rendererVK.factionMapCurveChanged(curve)) // the tweak moved: send all of it again
    {
        send(nullptr);
        return;
    }
    m_factionSources.clear();
    if (base && !base->state->blueprint && base->state->health > 0.0f)
        m_factionSources.push_back({ glm::vec2(base->owner->pos.x, base->owner->pos.z), s.baseRadius, 1.0f });
    for (const glm::vec4& zone : m_fieldZones) // the lit field bubbles (refreshed on the SIM LOD timer)
        m_factionSources.push_back({ glm::vec2(zone.x, zone.z), zone.w * s.fieldRadiusScale, 1.0f });
    for (const SpawnFog& site : m_spawnFog) // where a wave came down: enemy land while its fog stands
        if (site.age >= 0.0f)
            m_factionSources.push_back({ glm::vec2(site.pos.x, site.pos.z), s.enemySiteRadius, -1.0f });
    for (const EnemyOutpost& outpost : m_outposts) // the dark beacons
        m_factionSources.push_back({ glm::vec2(outpost.pos.x, outpost.pos.z), s.outpostRadius, -1.0f });
    m_faction.setSources(m_factionSources);
    if (m_factionSettleIn >= 0.0f)
    {
        m_factionSettleIn -= deltaSec;
        if (m_factionSettleIn < 0.0f) // the settle after a load: the land around the Base and the fields at once
        {
            ProfileScope settleScope("Faction settle", EProfileCategory::Game);
            m_faction.settle();
            send(nullptr);
            return;
        }
    }
    glm::ivec4 dirty;
    if (m_faction.tick(deltaSec, dirty)) // a sweep ended and changed bytes: only their rectangle goes to the renderer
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
    add(m_basePos); // the waves march to it and fight there, also while every player is away
    return count;
}

// THE ENEMY OUTPOSTS: "Count" dark beams on a regular polygon "Distance from the Base" out (8 = the octagon, turned
// half a step so none stands due north / east) around the Base THE PLAYERS PLACED. Every instance makes the same ring
// from the Base's position; another Base position (a load) makes a new ring. A site has NO building: it is an enemy
// source of the faction layer (tickFaction) and, AT NIGHT, a violet beam (a glow-only column: no light record) that
// comes up and goes with the shroud's night. A site's ground height: the terrain collider's where it is, else the
// coarse ground's, probed again once a second.
void GameMatch::tickOutposts(float deltaSec, const glm::vec3* basePos)
{
    const GameFactionSettings& s = Globals::settings.game.faction;
    if (!s.outpostsEnabled || !basePos)
    {
        m_outposts.clear(); // off, or no Base (yet): no ring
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

// LIGHTNING: at night, flashes of light inside the clouds around the player (the clouds' flash slots, lit in the cloud
// march), a share of them with an ARC to the ground - a zigzag of glow-only beam columns (Renderer::addBeamColumn: no
// light record, nothing in the light grid), sometimes with a side fork. A look only, rolled per instance.
namespace
{
    float lightningHash(uint32 seed, uint32 n)
    {
        uint32 h = seed + n * 0x9E3779B9u;
        h = (h ^ (h >> 16)) * 0x7feb352du;
        h = (h ^ (h >> 15)) * 0x846ca68bu;
        return (float)((h ^ (h >> 16)) >> 8) * (1.0f / 16777216.0f);
    }

    // A flash is 1 to 6 STROKES, all from its seed: each at a random time after the one before (most gaps short, some
    // long), with a random strength and a random decay - so one flash is a single pop, the next a long stutter. Returns
    // the light's level at `age`; outLife = when the last stroke has died. timeScale stretches all of it.
    float lightningLevel(uint32 seed, float age, float timeScale, float& outLife)
    {
        const int strokes = 1 + (int)(lightningHash(seed, 1u) * lightningHash(seed, 2u) * 5.99f); // few strokes are the most common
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

    // The strokes of a flash, exactly as lightningLevel draws them: when each one starts and how strong it is. The
    // thunder puts a crack on every one, so what is heard is what is seen. KEEP IN STEP with lightningLevel.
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

    // A new flash: the gaps are random around the mean, and longer while the night is not full.
    if (m_settings.lightningEnabled && night > 0.5f && m_settings.lightningPerMinute > 0.0f)
    {
        m_lightningTimer -= dt * night;
        if (m_lightningTimer <= 0.0f)
        {
            m_lightningTimer = 60.0f / m_settings.lightningPerMinute * glm::linearRand(0.2f, 1.8f);
            // Slot 0 alone may carry the arc (one zigzag of columns a frame at most).
            const bool wantStrike = glm::linearRand(0.0f, 1.0f) < m_settings.lightningStrikeShare && m_lightning[0].age < 0.0f;
            Lightning* slot = wantStrike ? &m_lightning[0] : m_lightning[1].age < 0.0f ? &m_lightning[1] : m_lightning[0].age < 0.0f ? &m_lightning[0] : nullptr;
            if (slot)
            {
                const float minDist = glm::max(m_settings.lightningMinDistance, 0.0f);
                const float dist = glm::mix(minDist, glm::max(m_settings.lightningMaxDistance, minDist + 1.0f), std::sqrt(glm::linearRand(0.0f, 1.0f)));
                const float angle = glm::linearRand(0.0f, glm::two_pi<float>());
                const float thickness = glm::max(clouds.top - clouds.bottom, 100.0f);
                // An arc leaves from just inside the cloud base; a flash with no arc sits deeper in the layer.
                const float alt = clouds.bottom + thickness * (wantStrike ? 0.08f : glm::linearRand(0.15f, 0.6f));
                slot->pos = glm::vec3(centre.x + std::cos(angle) * dist, alt, centre.z + std::sin(angle) * dist);
                // THE VORTEX: no flash in the hole (no cloud there). A point that falls into it, and "Vortex wall share"
                // of all flashes while the hole is open, go to the EYEWALL instead, at any height of the layer (10 - 85 %)
                // - an arc from there starts at the hole's inner edge and runs down inside it.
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
                    const float lean = (slot->pos.y - centre.y) * 0.3f; // the arc leans: its foot is not straight under its top
                    const glm::vec2 foot(slot->pos.x + glm::linearRand(-lean, lean), slot->pos.z + glm::linearRand(-lean, lean));
                    slot->ground = glm::vec3(foot.x, groundY(foot.x, foot.y, centre.y), foot.y);
                }
                // THE THUNDER IS IN STEP WITH THE FLASH: it starts with the first stroke - no delay for the distance (true
                // to nature, a flash 2 km away is 6 s ahead of its thunder, and then nobody hears them as one event) - and
                // every LATER stroke of the flash (it has one to six, lightningStrokes) gets a crack of its own at the
                // moment it lights up, as loud as it is bright.
                // The distance is the SOUND (the variants, SoundSynth.cpp): near, a tear and a boom; in the middle, a
                // duller clap; far, only the roll and no cracks. Two of each.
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
        // The level: the flash's own strokes (lightningLevel), x a little shimmer 30 times a second.
        float life;
        const float level = lightningLevel(flash.seed, flash.age, glm::max(m_settings.lightningDuration, 0.05f) / 0.6f, life)
            * (0.8f + 0.2f * lightningHash(flash.seed, 1000u + (uint32)(flash.age * 30.0f)));
        clouds.flashes[i] = glm::vec4(flash.pos, m_settings.lightningCloudLight * level);

        if (!flash.strike || m_settings.lightningArcIntensity <= 0.0f)
            continue;
        // THE ARC: a random walk sideways around the straight line, pulled back to it at the ground. The same seed
        // every frame, so the arc holds its shape while it flickers.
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
                // THE FORK: a thinner, dimmer branch off to one side, ending in the air.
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
    for (glm::vec4& flash : clouds.flashes) // the lightning's cloud flashes end with the match
        flash = glm::vec4(0.0f);
    if (!m_beaconSet)
        return;
    clouds.vortexEnabled = m_beaconSaved.vortexEnabled;
    clouds.vortexCentreXKm = m_beaconSaved.centreXKm;
    clouds.vortexCentreZKm = m_beaconSaved.centreZKm;
    clouds.vortexStrength = m_beaconSaved.strength;
    clouds.vortexSpinDegPerMin = m_beaconSaved.spin;
    clouds.coverageOverride = -1.0f; // the renderer takes "Coverage" (+ its day variation) again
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

// Live units - every wave so far (player-team units too): the component's own count, kept at its spawn / destroy edges.
int GameMatch::aiAliveCount() const
{
    return NpcSystem::countUnits();
}

// The NEXT wave's budget in points, before the "Max enemy units" cap. Wave k (0-based) of night n (0-based):
//   "Wave budget" x "Night growth (x)"^n x (1 + "Wave growth per wave" x k) x random(1 +- "Wave variation")
// - the last two are m_waveScale (tickWaves). "Waves per night" is a SETTING, not a result of the night's length: the
// time between two waves follows the night (nightWaveInterval), so the sun cycle's speed, the latitude and the day of
// the year change WHEN the waves come and never how many there are.
float GameMatch::nextWaveBudget() const
{
    const float night = (float)waveLevel();
    return glm::min((float)m_settings.waveBudget * std::pow(glm::max(m_settings.nightGrowth, 0.0f), night), 1e7f) * m_waveScale;
}

// The seconds between two waves of a night: the night's length (the sun below the horizon, from the sun cycle's
// latitude, day of year and speed) over "Waves per night" - the first wave at dusk, the last one a share before dawn.
// Held to 5 .. 300 s, so a stopped or very slow sun cycle still sends waves.
float GameMatch::nightWaveInterval() const
{
    const auto& sky = Globals::settings.sky;
    const float decl = glm::radians(23.44f) * std::sin(glm::two_pi<float>() * (284.0f + sky.dayOfYear) / 365.0f); // as SkyParams::cycleSunDirection
    const float cosSunset = glm::clamp(-std::tan(glm::radians(sky.latitude)) * std::tan(decl), -1.0f, 1.0f); // the hour angle of the sunset
    const float nightHours = 24.0f - 2.0f * glm::degrees(std::acos(cosSunset)) / 15.0f;
    const float nightSeconds = nightHours * 3600.0f / glm::max(sky.sunCycleSpeed, 0.01f);
    return glm::clamp(nightSeconds / (float)glm::clamp(m_settings.nightWaves, 1, 512), 5.0f, 300.0f);
}

// The wave blob's radius for `budget` points of the CURRENT mix. Area - not radius - scales with the expected body
// count ("Wave spawn area per unit"), so the areal density is the same in wave 1 and wave 20 (parked bodies do not
// push apart, so a pile only resolves as physics shoves them out once a player comes near). tickCoopSpawns holds the
// disc to half the "Wave distance", so it never reaches the Base.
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
    // 8 m floor keeps a handful of bodies from spawning on one spot.
    return glm::clamp(std::sqrt(area / glm::pi<float>()), 8.0f, c_waveRadiusMax);
}

void GameMatch::queueWave()
{
    const int aiAlive = aiAliveCount(); // the previous waves count against the cap
    // BUDGET points, not a unit count: the alive cap converts conservatively at the CHEAPEST cost
    // (the worst-case body count a budget could buy).
    float cheapest = FLT_MAX;
    for (int t = 0; t < (int)ENpcType::Count; ++t)
        cheapest = glm::min(cheapest, waveCostOf((ENpcType)t));
    const float budget = glm::min(nextWaveBudget(), (float)(m_settings.waveMaxAlive - aiAlive) * cheapest - m_wavePendingBudget);
    ++m_waveIndex;
    if (budget <= 0.0f)
        return; // at the cap: the clock (and the scaling) still advanced
    // A random compass direction. The wave comes down on ENEMY LAND (the faction layer) - out from the Base along the
    // direction, from "Wave distance" on, at the first point that is the enemy's and stays so for the next step, + a
    // margin; "Wave max distance" at the latest. So the demons come from farther away as the players' land grows. No
    // layer (it is off): the plain ring at the min distance. The locked order releases on arrival; the AI takes over.
    const float angle = glm::linearRand(0.0f, glm::two_pi<float>());
    const glm::vec3 dir(std::cos(angle), 0.0f, std::sin(angle));
    {
        float distance = m_settings.sandboxWaveDistance;
        if (m_faction.valid())
        {
            constexpr float c_step = 8.0f, c_margin = 16.0f;
            constexpr uint8 c_enemyLand = FactionLayer::Neutral - 1; // under neutral: the untouched land (the start value) and the enemy's
            const float maxDistance = glm::max(m_settings.sandboxWaveMaxDistance, distance);
            const auto enemyAt = [&](float d) { return m_faction.sample(m_basePos.x + dir.x * d, m_basePos.z + dir.z * d) <= c_enemyLand; };
            while (distance < maxDistance && !(enemyAt(distance) && enemyAt(distance + c_step)))
                distance += c_step;
            distance = glm::min(distance + c_margin, maxDistance);
        }
        m_waveOrigin = m_basePos + dir * distance;
        m_waveDest = waveTargetFrom(m_waveOrigin); // the nearest building on the land (a flying ship's are out of reach)
    }
    m_wavePendingBudget += budget;
    // Roll this wave's COMPOSITION among the archetypes the index has unlocked - never the same
    // recipe twice in a row when a choice exists - then jitter its weights so repeats still vary.
    int eligible[c_numWaveArchetypes];
    int numEligible = 0;
    const int level = m_nightIndex; // 1-based: the recipes unlock by night
    // The first night also rolls the recipes that name a wave of it (WaveArchetype::firstNight). m_nightWave is the
    // waves launched this night BEFORE this one (tickWaves counts it up after the queue).
    const bool firstNight = m_nightIndex == 1;
    for (int i = 0; i < c_numWaveArchetypes; ++i)
    {
        const WaveArchetype& arch = c_waveArchetypes[i];
        const bool unlocked = level >= arch.minWave || (firstNight && arch.firstNight >= 0 && m_nightWave >= arch.firstNight);
        if (unlocked && (i != m_lastArchetype || numEligible == 0))
            eligible[numEligible++] = i;
    }
    if (numEligible > 1 && eligible[0] == m_lastArchetype) // slot 0 was only a can't-be-empty seed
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
    // THE SPRINKLE: one STRONG type on top of the recipe, a few bodies that stand out of the mass. It takes
    // c_sprinkleShare of the wave's points; a type is a candidate from its level on, when the recipe does not have it
    // and that share pays for half a body at least. The roll is between the two most expensive candidates: a later
    // wave gets a Hive or a Brute, not one more Warrior. RARE EARLY: from its rareLevel (the night) a type is a candidate
    // only in c_rareChance of the waves, from its minLevel in every one. (The Giants and Titans are THE HEAVIES below.)
    // The mix weights are per BODY: the weight that gives `type` the share `share` of the POINTS.
    const auto addShare = [&](ENpcType type, float share)
    {
        float cost = 0.0f;
        for (const WaveMixEntry& e : m_waveMix)
            cost += e.weight * waveCostOf(e.type);
        m_waveMix.push_back({ type, share * cost / ((1.0f - share) * waveCostOf(type)) });
    };
    {
        constexpr float c_sprinkleShare = 0.15f, c_rareChance = 0.15f;
        constexpr struct { ENpcType type; int minLevel; int rareLevel; } c_sprinkles[] = { // by rising cost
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
    // THE HEAVIES: Giants and Titans, on top of the recipe and the sprinkle (not when the recipe has them already). From
    // its scatterLevel (the night) a heavy comes in c_scatterChance of the waves as a FEW bodies (scatterBodies); from
    // its mainLevel it is in EVERY wave with mainShare of the points, one body at least. A share over c_maxHeavyShare
    // (a wave too small for the body) is skipped. So the Giants come on night 5 with a scattering on night 4, the
    // Titans on night 6 with a scattering on night 5.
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
    // THE BODY CAP: the points grow x "Night growth" a night, so a late night's waves would field hundreds of
    // thousands of small bodies. The bodies this wave may buy: "Target enemies alive" less the demons alive now, held to
    // 1/8 .. 1 x "Wave max bodies". When the queued points would buy more with this mix, the mix SHIFTS TO THE COSTLY
    // TYPES: every weight x cost^a, with a (0 .. 4, bisection) the smallest that brings the mean cost per body to
    // points / bodies - the recipe keeps its character, the elites take its points. First the elite pool the night has
    // unlocked joins at a tiny weight (a swarm recipe has nothing costly to shift to).
    // THE LOW-TIER MASS (every wave): the FODDER types - Swarm, Runner, Grunt - keep at least "Low-tier share of a wave's
    // bodies" of the bodies, whatever the recipe and the shift do: the shift then works on the OTHER types only (it makes
    // them costlier, to pay for the mass), and a recipe with too few fodder bodies gets more of them. So an elite recipe
    // (a brute wall, an elite guard, a titan) is a horde with its elites in it, not a handful of elites. A recipe with
    // no fodder type gets the Swarm.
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
                m_waveMix.push_back({ ENpcType::Swarm, 1e-4f }); // (its share is set below)
        }
        // The mix at shift `a`: the mean cost per body, and (outFodderScale) the factor on the fodder's weights that
        // gives them their share of the bodies (1 = they have it already).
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
    // Size the blob for EVERYTHING still queued (a previous wave's tail included) - once, with the
    // mix that will spend it, so the density holds from the first body to the last.
    m_waveRadius = waveSpawnRadius(m_wavePendingBudget);
    // One planned lane from the spawn ring to the Base - the swarm commits to it, and the units'
    // own periodic seed requests keep it fresh (Nav's proximity dedup makes the wave one plan).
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

// The trickle spawner (authority, per frame): a fixed budget of entity spawns ("Spawns per frame") serves the wave -
// thousands of units enter the world over a few seconds instead of one giant frame hitch.
void GameMatch::tickCoopSpawns()
{
    // The frame's spawns are ROLLED first (budget math + RNG stay serial on main - glm's linearRand
    // is not thread-safe), then materialized in ONE NpcSystem::spawnLooseUnits batch: the entity
    // creations fan out over the job system instead of running one by one.
    ProfileScope scope("Coop spawn trickle", EProfileCategory::Game);
    oc::small_vector<NpcSystem::LooseSpawn, 64> spawns;
    int budget = glm::max(m_settings.spawnsPerFrame, 1);
    while (budget > 0 && m_wavePendingBudget > 0.0f)
    {
        --budget;
        // Roll the type from the wave's mix, then SPEND its cost. A roll the remaining budget
        // can't afford downgrades to the cheapest type in the mix; if even that doesn't fit, the
        // wave is done (the tail rounds down instead of overspending into the next wave's points).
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
        // Cluster around the wave's point in the blob queueWave sized for THIS wave's body count (m_waveRadius -
        // constant for the whole trickle, so the tail is as loose as the head), a disc kept clear of the Base (the blob
        // would otherwise reach it), 1 m over the terrain. A few rolls against the recent spawn points: a spot inside a
        // body placed a moment ago is rejected (parked bodies never push each other apart until a player is near).
        constexpr float c_spawnSpacing = 2.0f; // > two grunt radii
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

// The PENDING TRICKLE: a wave is sized in points at queueWave and the bodies materialize over the
// following frames (tickCoopSpawns, "Spawns per frame"). Saving mid-wave used to drop everything
// not yet spawned, so an F9 during a big wave quietly shrank it. Everything the trickle reads is
// written here - the remaining points, WHERE they enter (m_waveOrigin) and march (m_waveDest), and
// the wave's ROLLED, JITTERED mix, which cannot be re-derived from the archetype table. The
// spacing ring (m_waveRecent) is deliberately left out: it only rejects spots for a few spawns.
void GameMatch::saveTrickle(AssetNode& root) const
{
    AssetNode& wave = root.addChild("WaveTrickle");
    wave.set("Pending", m_wavePendingBudget);
    wave.set("Origin", m_waveOrigin);
    wave.set("Dest", m_waveDest);
    wave.set("Radius", m_waveRadius); // the blob queueWave sized for this wave's body count
    wave.set("LastArchetype", oc::to_string(m_lastArchetype)); // keeps "never twice in a row"
    for (const WaveMixEntry& e : m_waveMix)
    {
        AssetNode& entry = wave.addChild("Mix"); // Type is the raw ENpcType int - append-only
        entry.values = { oc::to_string((int)e.type), oc::to_string(e.weight) };
    }
}

// Counterpart of saveTrickle. A save with NO trickle node clears the budget: that file IS the complete state.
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
        // Older trickle saves have no Radius: re-derive it from what is LEFT, which is the best
        // this end can do - the original wave's total is not in the file.
        m_waveRadius = wave->find("Radius") ? glm::clamp(wave->find("Radius")->asFloat(), 8.0f, c_waveRadiusMax)
                                            : waveSpawnRadius(m_wavePendingBudget);
        if (m_waveMix.empty())
            m_wavePendingBudget = 0.0f; // nothing to sample: dropping the points beats a wrong mix
        else if (m_wavePendingBudget > 0.0f) // re-seed the lane the trickled units will follow
            Globals::navSystem.seedPath(CoopAiTeam, m_waveOrigin, m_waveDest, laneSeedSpeed(), laneSeedWidth());
    }
}
