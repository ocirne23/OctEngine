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

// World-anchored UI: a health bar above every damageable structure, plus name/HP/power info on the
// selected one. Projected with THIS frame's final camera (worldToScreen - captured in
// updateWindowed), replaced wholesale each frame; the overlay just paints at the given viewport
// pixels. A JOB: submitted at the END of the game tick (structures settled for the frame; only the
// entity pass runs alongside, and it changes field values, never the rosters or the structure
// list - torn float reads are fine for a bar) and joined by main right before the widget pass is
// queued (joinWorldLabels), which is what consumes the labels. GameHud's writes are mutexed.
void GameMatch::submitWorldLabels(float deltaSec)
{
    if (!m_labelsCameraValid)
        return; // headless / no windowed tick this frame
    m_labelsDelta = deltaSec; // the warning timers age by this inside the job
    Globals::jobSystem.submit([this] { buildWorldLabels(); }, { "Game world labels", EProfileCategory::Game },
        EJobPriority::Normal, &m_labelsCounter);
}

void GameMatch::joinWorldLabels()
{
    Globals::jobSystem.wait(m_labelsCounter);
}

// The most pressing PROBLEM over an own-team structure, as a short badge (nullptr = nothing wrong).
// These are the states the bars alone do not explain: a consumer with no power, an input that never
// arrives, an output with nowhere to go, a full store, a capped barracks. Ordered by severity -
// one badge per structure, the first hit wins. Blueprints are inert BY DESIGN and never warn.
const char* GameMatch::structureWarning(int index, glm::vec3& color) const
{
    const EStructureType type = m_structures.structureType(index);
    if (isCableOrCrossing(type) || m_structures.structureBlueprint(index)
        || m_structures.structureTeam(index) != (uint8)m_team)
        return nullptr;
    const GameStructureComponent& s = *m_structures.structures()[index].state;
    const auto linked = [&](uint8 medium) { return (s.attachedMask & (1u << medium)) != 0; }; // a run touches it
    constexpr glm::vec3 c_red(1.0f, 0.35f, 0.3f), c_orange(1.0f, 0.62f, 0.25f), c_amber(1.0f, 0.85f, 0.35f);

    // 1) A MEDIUM WITH NO CABLE OF ITS OWN. Whichever media a structure MOVES - one it eats, one it
    //    makes, one it banks - a missing line of that medium is dead weight: the input can never
    //    arrive, or the output has nowhere to go. Structural, so it does NOT gate on the current
    //    stock: a cabled-but-starved or cabled-but-backed-up machine is not a badge (its bars say
    //    that, and it resolves itself), while an uncabled one never resolves.
    //    The BASE is exempt: it is the hub, and starts every match bare.
    // ENERGY: burnt by the emitters/machines/turrets, banked by batteries, made by gen + solar.
    const bool energy = hasShieldEmitter(type) // (production runs on workers, the barracks on food: no light)
        || type == EStructureType::MedicStation || type == EStructureType::AmmoWorks // (its munitions are light charges)
        || type == EStructureType::Turret || type == EStructureType::Searchlight || type == EStructureType::Generator
        || type == EStructureType::Solar || type == EStructureType::Battery || type == EStructureType::Lens || isWardType(type);
    // FUEL: burnt by generators and fabricators, banked by tanks, made by the lumberyards. (The Farm's food goes the same way.)
    const bool fuel = type == EStructureType::Generator || type == EStructureType::Fabricator
        || type == EStructureType::FuelTank || type == EStructureType::MineralSilo
        || type == EStructureType::Lumberyard || type == EStructureType::Farm;
    // MINERALS: spent by constructors, banked by silos, made by fabricators + quarries.
    const bool minerals = type == EStructureType::Constructor || type == EStructureType::MineralSilo
        || type == EStructureType::Fabricator || type == EStructureType::Quarry || type == EStructureType::AmmoWorks;
    // MUNITIONS (by carrier only): made by the Ammo works, banked by the Ammo store, used by the guns.
    const bool munitions = isGunType(type) || type == EStructureType::AmmoStore;
    if (type != EStructureType::Base)
    {
        if (m_structures.lightBeams())
        {
            // Light on beams: a building that makes or uses light needs a HUB (a Crystal store, the Beacon) in reach
            // with a clear line. A Crystal store alone is no problem.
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
        // Wood and stone go by CARRIER on the road (the conveyor medium): one badge for both.
        if (Globals::settings.game.structures.carriers)
        {
            // "On the road" = a built road piece touches its footprint (what the carriers' search uses) - NOT the
            // conveyor medium's attach bit: that bit is stamped only on a building that holds MINERALS, so a wood-only
            // building (the Hearth, the Lumberyard) never had it and always showed the badge.
            // The House: its workers cannot go out to carry.
            // The Armory: the workers cannot come for a bow.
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
    // 1a) A WARD WITH NO WALL: it covers nothing until a wall or gate segment touches its side. One that reaches walls but
    // covers none: a ward of its kind is nearer to every one of them (two of a kind on the same segment).
    if (isWardType(type) && m_structures.structureWardWalls(index) == 0)
    {
        color = c_amber;
        return m_structures.structureWardReach(index) == 0 ? "No wall" : "Wall has ward";
    }
    // 1a') A WARD LATCHED OFF: its store ran empty; it protects nothing until it is back at "Restart at".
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
    // 1a'''') A GUN UNDER ALARM WITH NO CREW, and why (the authority's state: not on a client). No munition in it, on its
    // way or in a store on its road: nobody comes. Else no free worker: all are in production jobs or out on the road (the
    // urgent needs come before a gun; a gun comes before the Armory's posts).
    // A gun on the ship IN THE AIR gets no crew at all (the deck is no road there, and the workers live on the land).
    if (isGunType(type) && !m_structures.structureBlueprint(index) && m_structures.structureOnShip(index) && !m_structures.shipJoined())
    {
        color = c_amber;
        return "No crew in flight";
    }
    if (isGunType(type) && !m_isClient && !m_structures.structureBlueprint(index) && m_structures.structureGunAlarm(index)
        && m_structures.structureGunCrew(index) == 0)
    {
        if (!m_structures.structureGunHomeReachable(index)) // (a landed ship: no road from the land to an entrance in its rail)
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

void GameMatch::buildWorldLabels()
{
    ProfileScope scope("Game world labels", EProfileCategory::Game);
    const Camera& camera = m_labelsCamera;
    // Both are the job's kept scratch, SWAPPED into GameHud at the end (last frame's list comes
    // back with its capacity): no list allocation per frame, only the label strings that outgrow
    // the SSO buffer (the selected structure's info block).
    oc::vector<HudWorldLabel>& labels = m_labelsScratch;
    labels.clear();
    labels.reserve(m_structures.structureCount());
    HudPopup& popup = m_labelsPopup; // the selected own barracks' unit-type picker (inactive = none)
    popup.active = false;
    popup.title.clear();
    popup.buttons.clear();
    const Rect& viewport = m_labelsViewport;
    // CULLING. worldToScreen only rejects what is BEHIND the camera, so without these every
    // structure on the map and every unit in the frustum built a label, was copied into GameHud
    // and walked by the widget pass, which then clipped most of them. A label past "Label max
    // distance" is unreadable and one outside the viewport (plus the overlay's own margin) is
    // never drawn; neither is worth building. The selected structure keeps its label regardless.
    // The distance is from the PLAYER, not the camera: the top-down camera sits well above and
    // behind the capsule, and what matters is what is near the player (the camera is the
    // fallback when there is no player entity - the editor, a spectating client).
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
    // PROBLEM BADGES, on a per-structure JITTERED ~1 s timer: the check scans a structure's links,
    // and every state it reports changes on the timescale of a player's actions, so re-running it
    // per structure per frame is waste. The jitter is a STABLE per-id phase (a hash of the
    // structure id), so a batch placed or loaded together spreads over the interval instead of
    // re-checking in lockstep forever. The result rides the roster entry (Ref::warning).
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
        // Cable segments: no label unless there is something to show - a blueprint's build
        // progress or damage, AUTHORITY only (cable health is not mirrored, so a client's copy
        // would read full). Hundreds of full-health segments would drown the HUD.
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
        // The NAME shows only on the structure under the aim (and on the selected one, which overrides it with the
        // full name): a base of dozens of buildings is otherwise a wall of tags. The bars and the badges still show.
        if (m_structures.structureId(i) == m_labelsHoverId)
            label.title = m_structures.structureRubble(i) ? "RUBBLE" : c_structureShortNames[(int)type];
        if (const char* warning = m_structures.structureWarning(i)) // the cached problem bubble
        {
            label.warning = warning;
            label.warningColor = m_structures.structureWarningColor(i);
        }
        const bool consumer = hasShieldEmitter(type)
            || type == EStructureType::Fabricator || type == EStructureType::MedicStation || type == EStructureType::AmmoWorks;
        label.barValue = m_structures.structureHealth(i);
        label.barMax = healthMax; // per-type: cables are softer than buildings
        {
            const float frac = label.barValue / label.barMax;
            // Blueprint: health IS the construction progress - the bar reads blue while building.
            label.barColor = m_structures.structureBlueprint(i) ? glm::vec3(0.5f, 0.7f, 1.0f)
                : glm::mix(glm::vec3(1.0f, 0.25f, 0.2f), glm::vec3(0.3f, 1.0f, 0.4f), frac);
        }
        // A FULL health bar stays hidden - only damage (or blueprint progress, or selection, or
        // "AlwaysDisplayHealth true" in the .pre) draws one.
        if (!m_structures.structureBlueprint(i) && i != selected
            && !m_structures.structures()[i].state->alwaysDisplayHealth
            && label.barValue >= label.barMax - 1e-3f)
            label.barMax = 0.0f; // <= 0 = no bar (the selected-info HP string is selection-only)
        const float energyCap = m_structures.structureCapacity(i);
        const float fuelCap = m_structures.structureFuelCapacity(i);
        const float mineralCap = m_structures.structureMineralCapacity(i);
        const float ammoCap = m_structures.structureMunitionCapacity(i);
        // Second bar: fuel (orange) on the fuel holders, MINERALS (blue) on the mineral stores and
        // on anything that runs on minerals alone, MUNITIONS (pale cyan) on what holds them, energy (yellow) elsewhere
        // (barracks included).
        const bool fuelBar = type == EStructureType::Generator || type == EStructureType::FuelTank
            || type == EStructureType::Lumberyard;
        const bool ammoBar = ammoCap > 0.0f;
        const bool mineralBar = type == EStructureType::MineralSilo
            || (mineralCap > 0.0f && energyCap <= 0.0f);
        // The STORE bars are opt-in when unselected: only the prefabs that author
        // `AlwaysShowResources true` (storage, emitters, barracks - the stores a player watches at
        // a glance) carry them around, everything else shows them while SELECTED. The health bar
        // is unaffected: damage always shows one.
        const bool showResources = i == selected
            || m_structures.structures()[i].state->alwaysShowResources;
        if (m_structures.structureBlueprint(i) || !showResources)
        {
        } // blueprint: no second bar - the (blue) health bar IS the build progress
        else if (isCableOrCrossing(type))
        {
            // A conduit's second bar is its THROUGHPUT: the ~2 s average of cells leaving the
            // segment against its out-rate, hued by medium.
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
            // A barracks' food store IS its build bar (capacity = the unit's cost): green progress. A house: its food.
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
            // A turret's store IS its reload (capacity = one shot): green progress, not energy-yellow.
            label.bar2Color = type == EStructureType::Turret
                ? glm::vec3(0.4f, 0.95f, 0.5f) : glm::vec3(1.0f, 0.9f, 0.3f);
            if (mineralCap > 0.0f) // the Base: energy AND its spendable mineral bank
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
                // The segment's transport readout: cells held, cells that left it last tick
                // against its out-rate, and its run's total (see StructureSystem::cableInfo).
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
            // The unit-type picker floats above an OWN barracks' label: one button per type, the
            // produced one highlighted. Clicks resolve in updateWindowed (popupButtonAtScreenPos).
            if (isBarracksType(type) && m_structures.structureTeam(i) == (uint8)m_team)
            {
                popup.active = true;
                popup.screenPos = label.screenPos;
                // The sandbox world's PLAY: the number keys pick (the mouse is the camera) - the labels name them.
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
            // The STORE PRIORITY picker (a Storehouse, a Crystal store, the Beacon): the same popup, in EStorePriority order.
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
        }
        // FAR FROM THE CAMERA ("Building bar distance (m)") a building shows no bars - health / build progress and the
        // stores are too small to read there and fill the view. The selected one keeps them; a badge stays.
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
    // ONLY THE STRONG UNITS CARRY A BAR. "Strong" is relative to what is in the field: a unit's toughness (health +
    // shield) against the COMMON ENEMY's, the mean over the enemy units in view, smoothed over ~20 s so it follows the
    // spawns and not one frame's view. So a Brute among grunts and swarm has a bar, and a Brute in a horde of Brutes
    // has none. Local to each process (no sync): it reads only the unit components, which every instance has.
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
        // FULL bars stay hidden ("AlwaysDisplayHealth true" in the .pre opts a prefab back in):
        // only damage draws attention. An undamaged non-player unit skips its label entirely -
        // no floating name over a healthy crowd; players always keep their name tag.
        const bool always = u->alwaysDisplayHealth;
        if (!u->puppet && !u->collapsed && u->energy > 0.0f)
        { // shield-less bodies (swarm) spawn with a ZERO battery, so they land in the health branch
            // UNIT with a live shield: ONE bar - the shield IS the unit's front line, so the bar
            // shows it (shield color) until it collapses; only then does the health bar take over.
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
                label.barMax = glm::max(u->healthMax, 1e-3f); // per-type: Brutes triple, Runners half
                label.barColor = u->team == (uint32)m_team
                    ? glm::vec3(0.3f, 1.0f, 0.4f) : glm::vec3(1.0f, 0.25f, 0.2f);
            }
            if (u->puppet && (always || u->energy < u->energyMax - 1e-3f))
            {
                label.bar2Value = u->energy; // players keep both bars: shield under health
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
