module Game;

import Core;
import Core.glm;
import Core.Log;
import Entity;
import File;
import :Structures;
import :Sound;

// Client mirror appliers (idempotent, driven by GameMatch's game events) and the F9 / F10 save and load of the structure set.
// Ids are preserved; the networks re-derive from the cells on load.

// ---------------------------------------------------------------- mirrors

void StructureSystem::mirrorPlace(uint32 id, EStructureType type, const glm::vec3& pos,
    const glm::vec2& facingXZ, uint8 team, bool built, uint8 tier, bool upgrading)
{
    if ((int)type >= (int)EStructureType::Count || isAreaType(type) || (int)team >= GameMaxTeams)
        return; // garbage
    tier = isTierType(type) ? (uint8)glm::min((int)tier, MaxTier) : (uint8)0;
    if (const int existing = structureIndexById(id); existing >= 0)
    {
        // The tier and the upgrade site (a GPl re-send when they change).
        m_frame[existing].state->upgrading = upgrading ? 1 : 0;
        if (m_frame[existing].state->tier != tier)
            setTier(m_frame[existing], tier);
        // Duplicate replay, or the server's completion re-send: apply the built flag idempotently.
        if (built && m_frame[existing].state->blueprint)
        {
            m_frame[existing].state->blueprint = false;
            m_frame[existing].state->health = m_frame[existing].state->healthMax;
            if (m_frame[existing].state->rubble)
                setRubble(m_frame[existing], false);
            applyStructureTint(m_frame[existing]);
            markLinksDirty();
            GameSound::post(EGameSound::StructureBuilt, m_frame[existing].entity->pos, isCableOrCrossing(type) ? 0.4f : 1.0f);
        }
        return;
    }
    glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
    if (glm::dot(facingXZ, facingXZ) > 1e-4f)
    {
        const glm::vec2 dir = glm::normalize(facingXZ);
        rot = glm::angleAxis(std::atan2(-dir.x, -dir.y), glm::vec3(0.0f, 1.0f, 0.0f));
    }
    const int index = spawnStructure(id, type, pos, rot, team, built); // client components never damage-sim
    if (index >= 0)
    {
        m_frame[index].state->upgrading = upgrading ? 1 : 0;
        if (tier != 0)
            setTier(m_frame[index], tier);
    }
}

void StructureSystem::mirrorRemove(uint32 id)
{
    const int index = structureIndexById(id);
    if (index >= 0)
        destroyStructureAt((size_t)index);
}

void StructureSystem::mirrorStructureState(uint32 id, float healthFrac, float chargeFrac,
    float fuelFrac, float mineralFrac, float ammoFrac, float foodFrac, float outputFrac, float utilFrac, bool powered, bool blueprint, bool rubble)
{
    const int index = structureIndexById(id);
    if (index < 0)
        return;
    Ref& ref = m_frame[index];
    GameStructureComponent& s = *ref.state;
    if ((s.rubble != 0) != rubble)
        setRubble(ref, rubble);
    if (s.blueprint != blueprint)
    {
        s.blueprint = blueprint;
        applyStructureTint(ref);
        markLinksDirty();
    }
    s.health = healthFrac * s.healthMax;
    s.store[0] = chargeFrac * s.capacity[0];
    s.store[1] = fuelFrac * s.capacity[1]; // per instance (the tier's stores)
    s.store[2] = mineralFrac * s.capacity[2];
    s.store[GoodMunitions] = ammoFrac * s.capacity[GoodMunitions];
    s.store[GoodFood] = foodFrac * s.capacity[GoodFood]; // per-instance: a barracks' food capacity is its unit's cost
    s.flowUtil = utilFrac; // already server-smoothed
    if (hasShieldEmitter(ref.type))
        s.emitter.outputFracTarget = outputFrac;
    else if (isBarracksType(ref.type)) // the output byte carries the barracks' population instead
        s.barracks.population = (int)glm::round(outputFrac * 255.0f);
    else if (isGunType(ref.type)) // the output byte carries a gun's turn
        ref.cannonAimGoal = (outputFrac - 0.5f) * glm::two_pi<float>();
    s.powered = powered;
}

void StructureSystem::mirrorUnitType(uint32 id, uint8 unitType)
{
    const int index = structureIndexById(id);
    if (index >= 0 && hasStorePriority(m_frame[index].type))
    {
        if (unitType < (uint8)EStorePriority::Count)
            m_frame[index].state->storePriority = unitType;
        return;
    }
    if (index < 0 || !isBarracksType(m_frame[index].type) || !isBarracksUnitType(unitType))
        return;
    m_frame[index].state->barracks.unitType = unitType;
    stampTuning(m_frame[index]);
}

void StructureSystem::mirrorCableProgress(uint32 id, float healthFrac, bool rubble)
{
    const int index = structureIndexById(id);
    if (index < 0)
        return;
    GameStructureComponent& s = *m_frame[index].state;
    if (rubble && !s.rubble) // a built road piece the enemy destroyed: a blueprint again, as rubble
    {
        s.blueprint = true;
        setRubble(m_frame[index], true);
        markLinksDirty();
    }
    if (!s.blueprint)
        return; // a finished segment's health is authoritative from the built flip (GPl)
    s.health = glm::clamp(healthFrac * s.healthMax, 1.0f, s.healthMax);
}

void StructureSystem::mirrorRoute(uint32 id, oc::span<const glm::vec3> points)
{
    const int index = structureIndexById(id);
    if (index < 0)
        return;
    if (!isBarracksType(m_frame[index].type))
        return;
    const size_t count = glm::min(points.size(), (size_t)MaxRouteWaypoints);
    m_frame[index].state->route.assign(points.begin(), points.begin() + count);
}

// ---------------------------------------------------------------- save/load

void StructureSystem::saveTo(AssetNode& root) const
{
    // Only non-default values are written; loadFrom's fallbacks restore the rest (SaveLoad.md). A blueprint's health is
    // its build progress, so it is always written.
    for (const Ref& s : m_frame)
    {
        AssetNode& n = root.addChild("Structure");
        n.set("Id", oc::to_string(s.state->structureId));
        n.set("Type", oc::to_string((int)s.type));
        n.set("Position", s.entity->pos);
        if (s.onShip) // the deck place, in ship space
        {
            n.set("Ship", true);
            n.set("Local", s.shipLocal);
            if (s.shipTurn != 0) // a cannon's turn on the deck, in eighths
                n.set("ShipTurn", oc::to_string((int)s.shipTurn));
        }
        const glm::vec3 forward = isCrossingType(s.type) || isRotatedPlacement(s.type)
            ? cannonFacingRot(s) * glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f);
        if (glm::dot(glm::vec2(forward.x, forward.z), glm::vec2(forward.x, forward.z)) > 1e-4f)
            n.set("Facing", glm::vec3(forward.x, 0.0f, forward.z));
        if (s.state->team != 0)
            n.set("Team", oc::to_string((int)s.state->team));
        if (s.state->blueprint)
            n.set("Blueprint", true);
        if (s.state->rubble)
            n.set("Rubble", true);
        if (s.state->tier != 0) // the tier NUMBER (2 or 3); a rubble pile keeps it
            n.set("Tier", oc::to_string((int)s.state->tier + 1));
        if (s.state->upgrading)
            n.set("UpgradePaid", s.state->upgradePaid); // an upgrade site and its stone
        if (s.state->health < s.state->healthMax - 1e-3f)
            n.set("Health", s.state->health);
        if (s.state->store[0] > 1e-3f)
            n.set("Charge", s.state->store[0]);
        if (s.state->store[1] > 1e-3f)
            n.set("Fuel", s.state->store[1]);
        if (s.state->store[2] > 1e-3f)
            n.set("Minerals", s.state->store[2]);
        if (s.state->store[GoodMunitions] > 1e-3f)
            n.set("Munitions", s.state->store[GoodMunitions]);
        if (s.state->store[GoodFood] > 1e-3f)
            n.set("Food", s.state->store[GoodFood]);
        // Ward state: a covered segment's Absorb shield (a load that starts it empty would be paid for again), and the latch.
        if (isLineType(s.type) && s.state->warded && s.state->wall.shield > 1e-3f)
            n.set("Shield", s.state->wall.shield);
        if (isWardType(s.type) && s.wardDrained)
            n.set("Drained", true);
        if (isCableOrCrossing(s.type))
            if (const auto it = m_net.nodeById.find(s.state->structureId);
                it != m_net.nodeById.end() && m_net.nodes[it->second].fill != 0)
                n.set("Fill", oc::to_string((int)m_net.nodes[it->second].fill));
        if (hasShieldEmitter(s.type) && s.state->emitter.outputFrac > 1e-3f)
            n.set("OutputFrac", s.state->emitter.outputFrac);
        if (isBarracksType(s.type) && s.state->barracks.unitType != 0)
            n.set("UnitType", oc::to_string((int)s.state->barracks.unitType));
        if (hasStorePriority(s.type) && s.state->storePriority != 0)
            n.set("Priority", oc::to_string((int)s.state->storePriority));
        if (isBarracksType(s.type) && !s.state->route.empty())
        {
            AssetNode& r = n.addChild("Route");
            for (const glm::vec3& wp : s.state->route)
            {
                AssetNode& p = r.addChild("Point");
                p.values = { oc::to_string(wp.x), oc::to_string(wp.z) };
            }
        }
    }
    saveAreas(root); // the painted tiles: `Area` nodes, one per row run
}

void StructureSystem::clearAllStructures()
{
    while (!m_frame.empty())
        destroyStructureAt(m_frame.size() - 1); // fires onStructureRemoved - clients prune
    clearAreas(/*notify*/ true); // the painted tiles and their workers (clients prune)
    m_requests.clear();
    m_demolishRequests.clear();
    m_routeRequests.clear();
    m_cells.clear();
    joinTransport();
    m_net = TransportNet{};
    m_savedFills.clear();
    markLinksDirty();
}

void StructureSystem::loadFrom(const AssetNode& root)
{
    refresh();
    clearAllStructures();
    // A missing key is the common case, not an old save: the fallbacks here are the defaults saveTo omits. Keep them in step.
    for (const AssetNode* n : root.findAll("Structure"))
    {
        int typeInt = n->find("Type") ? n->find("Type")->asInt() : -1;
        const uint32 id = n->find("Id") ? (uint32)n->find("Id")->asInt() : 0;
        if (typeInt < 0 || typeInt >= (int)EStructureType::Count || isAreaType((EStructureType)typeInt) || id == 0 || structureIndexById(id) >= 0)
            continue; // garbage / duplicate entry
        int unitType = 0;
        glm::vec3 pos = n->find("Position") ? n->find("Position")->asVec3() : glm::vec3(0.0f);
        const glm::vec3 facing = n->find("Facing") ? n->find("Facing")->asVec3() : glm::vec3(0.0f);
        glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
        if (glm::dot(glm::vec2(facing.x, facing.z), glm::vec2(facing.x, facing.z)) > 1e-4f)
        {
            const glm::vec2 dir = glm::normalize(glm::vec2(facing.x, facing.z));
            rot = glm::angleAxis(std::atan2(-dir.x, -dir.y), glm::vec3(0.0f, 1.0f, 0.0f));
        }
        // The height comes from the world, not the save: the stand height now (groundFit, or the water for a bridge or gate).
        // The saved height is kept only where there is no ground under the place.
        const bool onShip = n->find("Ship") && n->find("Ship")->asBool();
        if (onShip && (!m_shipExists || (!isShipPlaceableType((EStructureType)typeInt) && (EStructureType)typeInt != EStructureType::ShipRail)))
            continue; // no ship, or a type that does not stand on the deck (a Base)
        if (float groundY = 0.0f; !onShip && isGunType((EStructureType)typeInt) && cannonStandY(pos, groundY))
            pos.y = groundY + spawnHeightOf((EStructureType)typeInt); // on a road piece or walkway deck already in the roster
        else if (!onShip && groundFit((EStructureType)typeInt, pos, rot, groundY) != EGroundFit::NoGround)
            pos.y = groundY + spawnHeightOf((EStructureType)typeInt);
        const uint8 team = (uint8)glm::clamp(n->find("Team") ? n->find("Team")->asInt() : 0, 0, GameMaxTeams - 1);
        const bool blueprint = n->find("Blueprint") ? n->find("Blueprint")->asBool() : false;
        const int index = onShip
            ? spawnShipStructure(id, (EStructureType)typeInt, n->find("Local") ? n->find("Local")->asVec3() : glm::vec3(0.0f), team, !blueprint,
                n->find("ShipTurn") ? n->find("ShipTurn")->asInt() : 0)
            : spawnStructure(id, (EStructureType)typeInt, pos, rot, team, !blueprint);
        if (index < 0)
            continue;
        GameStructureComponent& s = *m_frame[index].state;
        // The tier first: the health and the capacities below are the tier's.
        if (const AssetNode* t = n->find("Tier"); t && isTierType((EStructureType)typeInt))
            setTier(m_frame[index], (uint8)glm::clamp(t->asInt() - 1, 0, MaxTier));
        if (blueprint && n->find("Rubble") && n->find("Rubble")->asBool())
            setRubble(m_frame[index], true);
        if (const AssetNode* u = n->find("UpgradePaid"); u && !blueprint && s.tier < MaxTier && isTierType((EStructureType)typeInt))
        {
            s.upgrading = 1;
            s.upgradePaid = glm::max(u->asFloat(), 0.0f);
            m_frame[index].rubbleUnsafe = true;
        }
        s.health = glm::clamp(n->find("Health") ? n->find("Health")->asFloat() : s.healthMax,
            1.0f, s.healthMax);
        s.store[0] = glm::clamp(n->find("Charge") ? n->find("Charge")->asFloat() : 0.0f, 0.0f, s.capacity[0]);
        s.store[1] = glm::clamp(n->find("Fuel") ? n->find("Fuel")->asFloat() : 0.0f, 0.0f, s.capacity[1]);
        s.store[2] = glm::clamp(n->find("Minerals") ? n->find("Minerals")->asFloat() : 0.0f, 0.0f, s.capacity[2]);
        s.store[GoodMunitions] = glm::clamp(n->find("Munitions") ? n->find("Munitions")->asFloat() : 0.0f, 0.0f, s.capacity[GoodMunitions]);
        s.store[GoodFood] = glm::clamp(n->find("Food") ? n->find("Food")->asFloat() : 0.0f, 0.0f, s.capacity[GoodFood]);
        // A segment's shield starts WARDED, so the first link derivation keeps it. tickWards then removes it.
        if (const AssetNode* shield = n->find("Shield"); shield && isLineType((EStructureType)typeInt))
        {
            s.wall = GameStructureComponent::WallData{};
            s.wall.shield = glm::clamp(shield->asFloat(), 0.0f, glm::max(m_settings.wardAbsorbShield, 0.0f));
            s.warded = 1;
        }
        if (isWardType((EStructureType)typeInt))
            m_frame[index].wardDrained = n->find("Drained") && n->find("Drained")->asBool();
        if (const AssetNode* f = n->find("Fill"); f && isCableOrCrossing((EStructureType)typeInt))
            m_savedFills[id] = (uint16)glm::clamp(f->asInt(), 0, 65535); // the rebuild below picks it up
        if (hasShieldEmitter((EStructureType)typeInt)) // union variants: write only the active one
            s.emitter.outputFrac = glm::clamp(n->find("OutputFrac") ? n->find("OutputFrac")->asFloat() : 0.0f,
                0.0f, 1.0f);
        if (isBarracksType((EStructureType)typeInt))
        {
            if (const AssetNode* u = n->find("UnitType"))
                unitType = u->asInt();
            s.barracks.unitType = (uint8)(isBarracksUnitType(unitType) ? unitType : 0);
            stampTuning(m_frame[index]);
        }
        if (const AssetNode* p = n->find("Priority"); p && hasStorePriority((EStructureType)typeInt))
            s.storePriority = (uint8)glm::clamp(p->asInt(), 0, (int)EStorePriority::Count - 1);
        if (const AssetNode* r = n->find("Route"); r && isBarracksType((EStructureType)typeInt))
            for (const AssetNode* p : r->findAll("Point"))
                if ((int)s.route.size() < MaxRouteWaypoints)
                    s.route.push_back(glm::vec3(p->asFloat(0), 0.0f, p->asFloat(1)));
    }
    rebuildNetworks();
    loadAreas(root);   // after the structures: a tile under a structure does not come back
    m_wardLinkTimer = 0.0f; // ward links are rebuilt before tickWards reads the loaded shields
    Log::info("Game state loaded: " + oc::to_string(m_frame.size()) + " structures, "
        + oc::to_string(m_net.runs.size()) + " cable runs");
}
