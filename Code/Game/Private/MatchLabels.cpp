module Game;

import Core;
import Core.glm;
import Core.Camera;
import Core.Rect;
import Core.GameHud;
import Entity;
import Threading;
import :Match;
import :Player;
import :Structures;
import :Npc;

// World labels (see Labels.md). A job submitted at the end of the game tick and joined before the widget pass.
void GameMatch::submitWorldLabels(float deltaSec)
{
    if (!m_labelsCameraValid)
        return;
    m_labelsDelta = deltaSec;
    Globals::jobSystem.submit([this] { buildWorldLabels(); }, { "Game world labels", EProfileCategory::Game },
        EJobPriority::Normal, &m_labelsCounter);
}

void GameMatch::joinWorldLabels()
{
    Globals::jobSystem.wait(m_labelsCounter);
}

// Most pressing problem badge over an own-team structure (nullptr = none). One badge per structure; blueprints never warn.
const char* GameMatch::structureWarning(int index, glm::vec3& color) const
{
    const EStructureType type = m_structures.structureType(index);
    if (isCableOrCrossing(type) || m_structures.structureBlueprint(index)
        || m_structures.structureTeam(index) != (uint8)m_team)
        return nullptr;
    const GameStructureComponent& s = *m_structures.structures()[index].state;
    const auto linked = [&](uint8 medium) { return (s.attachedMask & (1u << medium)) != 0; };
    constexpr glm::vec3 c_red(1.0f, 0.35f, 0.3f), c_orange(1.0f, 0.62f, 0.25f), c_amber(1.0f, 0.85f, 0.35f);

    // 1) A medium the structure moves with no cable of its own (structural, not stock-gated). The Base is exempt.
    const bool energy = hasShieldEmitter(type)
        || type == EStructureType::MedicStation || type == EStructureType::AmmoWorks
        || type == EStructureType::Turret || type == EStructureType::Searchlight || type == EStructureType::Generator
        || type == EStructureType::Solar || type == EStructureType::Battery || type == EStructureType::Lens || isWardType(type);
    const bool fuel = type == EStructureType::Generator || type == EStructureType::Fabricator
        || type == EStructureType::FuelTank || type == EStructureType::MineralSilo
        || type == EStructureType::Lumberyard || type == EStructureType::Farm;
    const bool minerals = type == EStructureType::Constructor || type == EStructureType::MineralSilo
        || type == EStructureType::Fabricator || type == EStructureType::Quarry || type == EStructureType::AmmoWorks;
    const bool munitions = isGunType(type) || type == EStructureType::AmmoStore;
    if (type != EStructureType::Base)
    {
        if (m_structures.lightBeams())
        {
            // Light on beams: a light user needs a hub in reach with a clear line.
            if (energy && type != EStructureType::Battery && type != EStructureType::Lens && !m_structures.structureLightLinked(index))
            {
                color = c_red;
                return m_structures.structureLightBlocked(index) ? "Light blocked" : "No light store in reach";
            }
        }
        else if (energy && !linked(0))
        {
            color = c_red;
            return "No light conduit";
        }
        // Wood and stone go by carrier on the road: "on the road" means a built road piece touches the footprint.
        if (Globals::settings.game.structures.carriers)
        {
            if ((fuel || minerals || munitions || type == EStructureType::House || type == EStructureType::Armory
                || type == EStructureType::MageTower) && !m_structures.structureOnRoad(index))
            {
                color = c_amber;
                return "No road";
            }
        }
        else if (fuel && !linked(1))
        {
            color = c_orange;
            return "No wood track";
        }
        else if (minerals && !linked(2))
        {
            color = c_amber;
            return "No stone track";
        }
    }
    // 1a) A ward with no wall (or walls with no ward of its kind).
    if (isWardType(type) && m_structures.structureWardWalls(index) == 0)
    {
        color = c_amber;
        return m_structures.structureWardReach(index) == 0 ? "No wall" : "Wall has ward";
    }
    // 1a') A ward latched off until it is back at "Restart at".
    if (isWardType(type) && m_structures.structureWardDrained(index) && !m_structures.structureBlueprint(index))
    {
        color = c_amber;
        return "Charging";
    }
    // 1a'') A HARVEST BUILDING WITH NO TILE of its area in its workers' range: it makes nothing until one is painted.
    if (isHarvestType(type) && !m_structures.structureBlueprint(index) && m_structures.structureAreaTiles(index) == 0)
    {
        static constexpr const char* c_noArea[AreaKindCount] = { "No field in reach", "No mine in reach", "No timber in reach" };
        color = c_amber;
        return c_noArea[(int)harvestAreaOf(type)];
    }
    // 1a'''') A gun under alarm with no crew, and why (authority state). A gun on a flying ship gets no crew.
    if (isGunType(type) && !m_structures.structureBlueprint(index) && m_structures.structureOnShip(index) && !m_structures.shipJoined())
    {
        color = c_amber;
        return "No crew in flight";
    }
    if (isGunType(type) && !m_isClient && !m_structures.structureBlueprint(index) && m_structures.structureGunAlarm(index)
        && m_structures.structureGunCrew(index) == 0)
    {
        if (!m_structures.structureGunHomeReachable(index))
        {
            color = c_amber;
            return "No road to the workers";
        }
        if (!m_structures.structureGunAmmoReachable(index))
        {
            color = c_red;
            return "No munitions in reach";
        }
        const uint8 team = m_structures.structureTeam(index);
        if (m_structures.teamWorkers(team) - m_structures.teamJobs(team) - m_structures.teamCarriers(team) <= 0)
        {
            color = c_amber;
            return "No free worker";
        }
    }
    // 1a''') A HOUSE WITH NO FOOD: it gives one worker only.
    if (type == EStructureType::House && !m_structures.structureBlueprint(index) && m_structures.structureFood(index) <= 0.0f)
    {
        color = c_amber;
        return "No food";
    }
    // 1b) TOO FEW WORKERS: every production building of the team runs slow (build houses).
    if (m_structures.workersNeeded(type) > 0 && m_structures.staffing((uint8)m_team) < 0.999f)
    {
        color = c_amber;
        return "Short of workers";
    }
    // 2) POPULATION CAPPED: the build bar fills but the unit can never be born (build houses).
    if (isBarracksType(type)
        && s.barracks.population + (int)s.barracks.spawnPop > s.barracks.popCap)
    {
        color = c_amber;
        return "Pop full";
    }
    return nullptr;
}

int GameMatch::upgradeButtonIndex(int structure) const
{
    if (structure < 0 || m_structures.structureTeam(structure) != (uint8)m_team)
        return -1;
    const EStructureType type = m_structures.structureType(structure);
    if (!isTierType(type) || m_structures.structureBlueprint(structure)
        || (m_structures.structureTier(structure) >= MaxTier && !m_structures.structureUpgrading(structure)))
        return -1;
    return isBarracksType(type) ? (int)oc::size(c_barracksMenu) : hasStorePriority(type) ? (int)EStorePriority::Count : 0;
}

void GameMatch::buildWorldLabels()
{
    ProfileScope scope("Game world labels", EProfileCategory::Game);
    const Camera& camera = m_labelsCamera;
    // Kept scratch, swapped into GameHud at the end.
    oc::vector<HudWorldLabel>& labels = m_labelsScratch;
    labels.clear();
    labels.reserve(m_structures.structureCount());
    HudPopup& popup = m_labelsPopup;
    popup.active = false;
    popup.title.clear();
    popup.buttons.clear();
    const Rect& viewport = m_labelsViewport;
    // Culling: labels past the max distance from the player, or off screen, are not built. The selected one always keeps its label.
    const Entity* cullEntity = m_player.entity();
    const glm::vec3 cullCenter = cullEntity ? cullEntity->pos : camera.position;
    const float maxDist2 = m_settings.labelMaxDistance * m_settings.labelMaxDistance;
    const auto inRange = [&](const glm::vec3& p)
    {
        const glm::vec3 d = p - cullCenter;
        return glm::dot(d, d) <= maxDist2;
    };
    const glm::vec2 vpMin = glm::vec2(viewport.min) - 100.0f;
    const glm::vec2 vpMax = glm::vec2(viewport.max) + 100.0f;
    const auto onScreen = [&](const glm::vec2& p)
    {
        return p.x >= vpMin.x && p.x <= vpMax.x && p.y >= vpMin.y && p.y <= vpMax.y;
    };
    // Problem badges run on a per-structure ~1 s timer with a stable jittered phase from the id.
    {
        constexpr float c_warningInterval = 1.0f;
        for (int i = 0; i < m_structures.structureCount(); ++i)
        {
            float& timer = m_structures.structureWarningTimer(i);
            timer -= m_labelsDelta;
            if (timer > 0.0f)
                continue;
            const uint32 hash = m_structures.structureId(i) * 2654435761u;
            const float phase = 0.75f + 0.5f * (float)(hash >> 8) / (float)(1u << 24); // 0.75 .. 1.25
            timer = c_warningInterval * phase;
            glm::vec3 color(1.0f);
            const char* warning = structureWarning(i, color);
            m_structures.setStructureWarning(i, warning, color);
        }
    }
    const int selected = m_selectedId != 0 ? m_structures.structureIndexById(m_selectedId) : -1;
    for (int i = 0; i < m_structures.structureCount(); ++i)
    {
        const EStructureType type = m_structures.structureType(i);
        // Cable labels only for a blueprint or damage, and never on a client.
        const float healthMax = m_structures.structures()[i].state->healthMax;
        if (isCableOrCrossing(type) && i != selected
            && (m_isClient || (!m_structures.structureBlueprint(i)
                && m_structures.structureHealth(i) >= healthMax - 1e-3f)))
            continue;
        HudWorldLabel label;
        const glm::vec3 anchor = m_structures.structureLabelAnchor(i);
        if (i != selected && !inRange(anchor))
            continue;
        if (!camera.worldToScreen(viewport, anchor, label.screenPos) || !onScreen(label.screenPos))
            continue;
        // The name shows only under the aim, and on the selected one.
        if (m_structures.structureId(i) == m_labelsHoverId)
            label.title = m_structures.structureRubble(i) ? "RUBBLE" : c_structureShortNames[(int)type];
        if (const char* warning = m_structures.structureWarning(i))
        {
            label.warning = warning;
            label.warningColor = m_structures.structureWarningColor(i);
        }
        const bool consumer = hasShieldEmitter(type)
            || type == EStructureType::Fabricator || type == EStructureType::MedicStation || type == EStructureType::AmmoWorks;
        label.barValue = m_structures.structureHealth(i);
        label.barMax = healthMax;
        {
            const float frac = label.barValue / label.barMax;
            // A blueprint's health is its build progress.
            label.barColor = m_structures.structureBlueprint(i) ? glm::vec3(0.5f, 0.7f, 1.0f)
                : glm::mix(glm::vec3(1.0f, 0.25f, 0.2f), glm::vec3(0.3f, 1.0f, 0.4f), frac);
        }
        // A full health bar stays hidden unless selected or AlwaysDisplayHealth is set.
        if (!m_structures.structureBlueprint(i) && i != selected
            && !m_structures.structures()[i].state->alwaysDisplayHealth
            && label.barValue >= label.barMax - 1e-3f)
            label.barMax = 0.0f; // <= 0 = no bar (the selected-info HP string is selection-only)
        const float energyCap = m_structures.structureCapacity(i);
        const float fuelCap = m_structures.structureFuelCapacity(i);
        const float mineralCap = m_structures.structureMineralCapacity(i);
        const float ammoCap = m_structures.structureMunitionCapacity(i);
        // Second bar: fuel, minerals, munitions or energy, by what the building holds.
        const bool fuelBar = type == EStructureType::Generator || type == EStructureType::FuelTank
            || type == EStructureType::Lumberyard;
        const bool ammoBar = ammoCap > 0.0f;
        const bool mineralBar = type == EStructureType::MineralSilo
            || (mineralCap > 0.0f && energyCap <= 0.0f);
        // Store bars show unselected only with AlwaysShowResources.
        const bool showResources = i == selected
            || m_structures.structures()[i].state->alwaysShowResources;
        if (m_structures.structureBlueprint(i) || !showResources)
        {
        } // blueprint: no second bar
        else if (isCableOrCrossing(type))
        {
            // A conduit's second bar is its throughput.
            StructureSystem::CableInfo ci;
            if (m_structures.cableInfo(i, ci))
            {
                label.bar2Value = ci.movedPerSec;
                label.bar2Max = ci.ratePerSec;
                label.bar2Color = ci.medium == 1 ? glm::vec3(1.0f, 0.6f, 0.2f)
                    : ci.medium == 2 ? glm::vec3(0.35f, 0.5f, 1.0f) : glm::vec3(1.0f, 0.9f, 0.3f);
            }
        }
        else if (isBarracksType(type) || type == EStructureType::House)
        {
            // A barracks' food store is its build bar.
            label.bar2Value = m_structures.structureFood(i);
            label.bar2Max = m_structures.structureFoodCapacity(i);
            label.bar2Color = isBarracksType(type) ? glm::vec3(0.4f, 0.95f, 0.5f) : glm::vec3(0.95f, 0.8f, 0.3f);
        }
        else if (ammoBar)
        {
            label.bar2Value = m_structures.structureMunitions(i);
            label.bar2Max = ammoCap;
            label.bar2Color = glm::vec3(0.55f, 0.9f, 1.0f);
        }
        else if (fuelBar)
        {
            label.bar2Value = m_structures.structureFuel(i);
            label.bar2Max = fuelCap;
            label.bar2Color = glm::vec3(1.0f, 0.6f, 0.2f);
        }
        else if (mineralBar)
        {
            label.bar2Value = m_structures.structureMinerals(i);
            label.bar2Max = mineralCap;
            label.bar2Color = glm::vec3(0.35f, 0.5f, 1.0f);
        }
        else if (energyCap > 0.0f)
        {
            label.bar2Value = m_structures.structureCharge(i);
            label.bar2Max = energyCap;
            // A turret's store is its reload.
            label.bar2Color = type == EStructureType::Turret
                ? glm::vec3(0.4f, 0.95f, 0.5f) : glm::vec3(1.0f, 0.9f, 0.3f);
            if (mineralCap > 0.0f)
            {
                label.bar3Value = m_structures.structureMinerals(i);
                label.bar3Max = mineralCap;
                label.bar3Color = glm::vec3(0.35f, 0.5f, 1.0f);
            }
        }
        if (i == selected)
        {
            label.emphasized = true;
            label.title = structureTypeName(type);
            if (isTierType(type))
                label.title += oc::format(" (tier {})", m_structures.structureTier(i) + 1);
            if (m_structures.structureRubble(i))
                label.title += " (rubble)";
            char info[192];
            int len = snprintf(info, sizeof(info), "HP %.0f / %.0f", label.barValue, label.barMax);
            if (energyCap > 0.0f && len > 0 && len < (int)sizeof(info))
                len += snprintf(info + len, sizeof(info) - len, "\nLight %.0f / %.0f", m_structures.structureCharge(i), energyCap);
            if (fuelCap > 0.0f && len > 0 && len < (int)sizeof(info))
                len += snprintf(info + len, sizeof(info) - len, "\nWood %.0f / %.0f",
                    m_structures.structureFuel(i), fuelCap);
            if (mineralCap > 0.0f && len > 0 && len < (int)sizeof(info))
                len += snprintf(info + len, sizeof(info) - len, "\nStone %.0f / %.0f",
                    m_structures.structureMinerals(i), mineralCap);
            if (ammoCap > 0.0f && len > 0 && len < (int)sizeof(info))
                len += snprintf(info + len, sizeof(info) - len, "\nMunitions %.0f / %.0f",
                    m_structures.structureMunitions(i), ammoCap);
            if (const float foodCap = m_structures.structureFoodCapacity(i); foodCap > 0.0f && len > 0 && len < (int)sizeof(info))
                len += snprintf(info + len, sizeof(info) - len, isBarracksType(type) ? "\nBuild (food) %.0f / %.0f" : "\nFood %.0f / %.0f",
                    m_structures.structureFood(i), foodCap);
            if (type == EStructureType::House && len > 0 && len < (int)sizeof(info))
                len += snprintf(info + len, sizeof(info) - len, "\nWorkers %d", m_structures.structureHouseWorkers(i));
            if (isHarvestType(type) && len > 0 && len < (int)sizeof(info))
                len += snprintf(info + len, sizeof(info) - len, "\n%s tiles ready %d / %d", structureTypeName(areaTypeOf(harvestAreaOf(type))),
                    m_structures.structureAreaReady(i), m_structures.structureAreaTiles(i));
            if (isBarracksType(type) && len > 0 && len < (int)sizeof(info))
                len += snprintf(info + len, sizeof(info) - len, "\nPopulation %d / %d (%d houses)",
                    m_structures.structurePopulation(i), m_structures.structurePopCap(i),
                    m_structures.structureHouses(i));
            if (type == EStructureType::House && len > 0 && len < (int)sizeof(info))
                len += snprintf(info + len, sizeof(info) - len, "\n%s",
                    m_structures.structureLinkedId(i) != 0 ? "Linked to a barracks" : "No barracks in range");
            if (isCableOrCrossing(type) && len > 0 && len < (int)sizeof(info))
            {
                // Transport readout (see StructureSystem::cableInfo).
                static constexpr const char* c_medium[3] = { "Light", "Wood", "Stone" };
                StructureSystem::CableInfo ci;
                if (m_structures.cableInfo(i, ci))
                    len += snprintf(info + len, sizeof(info) - len, "\n%s %d / %d cells, %.1f / %.1f per s\nRun %d / %d cells over %d segments",
                        c_medium[glm::clamp(ci.medium, 0, 2)], ci.fill, ci.capacity, ci.movedPerSec, ci.ratePerSec,
                        ci.runFill, ci.runCapacity, ci.runSegments);
                else
                    len += snprintf(info + len, sizeof(info) - len, "\nNot conducting");
            }
            if (consumer && len > 0 && len < (int)sizeof(info))
                snprintf(info + len, sizeof(info) - len, "\n%s",
                    m_structures.structurePowered(i) ? "Powered" : "No power");
            label.info = info;
            // Unit-type picker above an own barracks' label. Clicks resolve in updateWindowed.
            if (isBarracksType(type) && m_structures.structureTeam(i) == (uint8)m_team)
            {
                popup.active = true;
                popup.screenPos = label.screenPos;
                // Sandbox PLAY: the number keys pick.
                const bool keys = m_sandboxWorld && !m_buildUi;
                popup.title = keys ? "Produce (number keys)" : "Produce";
                popup.buttons.reserve(oc::size(c_barracksMenu));
                const uint8 produced = m_structures.structureUnitType(i);
                int key = 0;
                for (const uint8 t : c_barracksMenu)
                {
                    HudPopupButton& b = popup.buttons.emplace_back();
                    b.label = keys ? oc::format("{}  {}", ++key, c_unitTypeNames[t]) : oc::string(c_unitTypeNames[t]);
                    char sub[32];
                    snprintf(sub, sizeof(sub), "%d pop  %.0f food", m_structures.unitPopulation(t),
                        m_structures.unitSpawnEnergy(t));
                    b.sub = sub;
                    b.selected = t == (int)produced;
                }
            }
            // Store priority picker: the same popup, in EStorePriority order.
            else if (hasStorePriority(type) && m_structures.structureTeam(i) == (uint8)m_team)
            {
                popup.active = true;
                popup.screenPos = label.screenPos;
                const bool keys = m_sandboxWorld && !m_buildUi;
                popup.title = keys ? "Priority (number keys)" : "Priority";
                popup.buttons.reserve((size_t)EStorePriority::Count);
                const EStorePriority current = m_structures.structurePriority(i);
                for (int p = 0; p < (int)EStorePriority::Count; ++p)
                {
                    HudPopupButton& b = popup.buttons.emplace_back();
                    b.label = keys ? oc::format("{}  {}", p + 1, c_storePriorityNames[p]) : oc::string(c_storePriorityNames[p]);
                    b.selected = p == (int)current;
                }
            }
            // THE UPGRADE: the popup's last button (the only one on a building with no other picker). Clicks resolve through
            // upgradeButtonIndex.
            if (const int up = upgradeButtonIndex(i); up >= 0 && up == (int)popup.buttons.size())
            {
                if (!popup.active)
                {
                    popup.active = true;
                    popup.screenPos = label.screenPos;
                    popup.title = "Tier";
                }
                const int next = m_structures.structureTier(i) + 2;
                HudPopupButton& b = popup.buttons.emplace_back();
                if (m_structures.structureUpgrading(i))
                {
                    b.label = "Cancel upgrade";
                    b.sub = m_isClient ? oc::format("to tier {}", next)
                        : oc::format("{:.0f} / {:.0f} stone", m_structures.structureUpgradePaid(i), m_structures.structureUpgradeCost(i));
                    b.selected = true;
                }
                else
                {
                    const StructureSystem::EUpgradeFit fit = m_structures.upgradeFit(i, (uint8)m_team);
                    b.label = oc::format("Upgrade to tier {}", next);
                    b.sub = fit == StructureSystem::EUpgradeFit::Ok ? oc::format("{:.0f} stone", m_structures.structureUpgradeCost(i))
                        : oc::string(StructureSystem::upgradeFitReason(fit));
                }
            }
        }
        // Far from the camera (Building bar distance) a building shows no bars; the selected one keeps them.
        if (i != selected && glm::distance(anchor, camera.position) > m_settings.labelBarDistance)
            label.barMax = label.bar2Max = label.bar3Max = 0.0f;
        if (label.title.empty() && label.warning.empty() && label.barMax <= 0.0f && label.bar2Max <= 0.0f && label.bar3Max <= 0.0f)
            continue; // nothing to show
        labels.push_back(oc::move(label));
    }
    // Units + players: own team green, enemy teams red. Only VISIBLE ones are fetched - an
    // off-screen one would just fail worldToScreen below. Works identically on server AND client:
    // remote instances' GameUnitComponents are populated by the snapshot game blob. Puppets are
    // player capsules; the own player is skipped (its HUD bars cover it).
    Entity* ownPlayer = m_player.entity();
    oc::vector<Entity*>& units = m_labelUnits; // the labels job's own scratch (one job at a time)
    // The query measures from the CAMERA; a unit within maxDist of the player is within
    // maxDist + |camera - player| of the camera, so that bound keeps the traversal tight and the
    // exact player-distance test below does the rest.
    NpcSystem::queryVisibleUnits(camera, m_settings.labelMaxDistance + glm::distance(cullCenter, camera.position), units);
    // Only strong units carry a bar, relative to the common enemy's toughness (smoothed over ~20 s).
    const float strongAt = m_labelCommonToughness * m_settings.labelUnitStrength; // 0 before the first enemy: all pass
    float enemyToughness = 0.0f;
    int enemyCount = 0;
    for (Entity* unitEntity : units)
    {
        const GameUnitComponent* u = getComponent<GameUnitComponent>(unitEntity);
        if (!u || unitEntity == ownPlayer)
            continue;
        const float toughness = u->healthMax + u->energyMax;
        if (!u->puppet && u->team != (uint32)m_team)
        {
            enemyToughness += toughness;
            ++enemyCount;
        }
        if (!inRange(unitEntity->pos) || (!u->puppet && !u->alwaysDisplayHealth && toughness < strongAt))
            continue;
        HudWorldLabel label;
        const float height = u->puppet ? 2.0f : 1.6f;
        if (!camera.worldToScreen(viewport, unitEntity->pos + glm::vec3(0.0f, height, 0.0f), label.screenPos)
            || !onScreen(label.screenPos)) // the frustum query is conservative (entry bounds)
            continue;
        label.title = u->getShortName(); // the prefab's `ShortName` tag (same on every instance - no wire type needed)
        // Full bars stay hidden; an undamaged non-player unit skips its label. Players always keep theirs.
        const bool always = u->alwaysDisplayHealth;
        if (!u->puppet && !u->collapsed && u->energy > 0.0f)
        { // a unit with a live shield shows one bar (the shield) until it collapses
            if (always || u->energy < u->energyMax - 1e-3f)
            {
                label.barValue = u->energy;
                label.barMax = glm::max(u->energyMax, 1e-3f);
                label.barColor = glm::vec3(1.0f, 0.9f, 0.3f);
            }
        }
        else
        {
            if (always || u->health < u->healthMax - 1e-3f)
            {
                label.barValue = u->health;
                label.barMax = glm::max(u->healthMax, 1e-3f);
                label.barColor = u->team == (uint32)m_team
                    ? glm::vec3(0.3f, 1.0f, 0.4f) : glm::vec3(1.0f, 0.25f, 0.2f);
            }
            if (u->puppet && (always || u->energy < u->energyMax - 1e-3f))
            {
                label.bar2Value = u->energy;
                label.bar2Max = glm::max(u->energyMax, 1e-3f);
                label.bar2Color = glm::vec3(1.0f, 0.9f, 0.3f);
            }
        }
        if (!u->puppet && label.barMax <= 0.0f)
            continue;
        labels.push_back(oc::move(label));
    }
    if (enemyCount > 0)
    {
        const float mean = enemyToughness / (float)enemyCount;
        m_labelCommonToughness = m_labelCommonToughness <= 0.0f ? mean
            : glm::mix(m_labelCommonToughness, mean, 1.0f - glm::exp(-m_labelsDelta / 20.0f));
    }
    Globals::gameHud.swapWorldLabels(labels);
    Globals::gameHud.swapPopup(popup);
}
