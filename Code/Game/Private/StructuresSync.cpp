module Game;

import Core;
import Core.glm;
import Core.Log;
import Entity;
import File;
import :Structures;
import :Sound;

// STATE IN AND OUT (see Structures.ixx): the client-side MIRROR appliers (idempotent, driven by
// GameMatch's game events - GPl / GRm / GSt / GCb / GRt / GBu), and the F9/F10 SAVE/LOAD of the
// whole structure set (ids preserved, the networks re-derive from the cells on load).

// ---------------------------------------------------------------- mirrors

void StructureSystem::mirrorPlace(uint32 id, EStructureType type, const glm::vec3& pos,
    const glm::vec2& facingXZ, uint8 team, bool built)
{
    if ((int)type >= (int)EStructureType::Count || isAreaType(type) || (int)team >= GameMaxTeams)
        return; // garbage
    if (const int existing = structureIndexById(id); existing >= 0)
    {
        // Duplicate replay - or the server's blueprint-completed re-send (see onStructureBuilt):
        // apply the built flag idempotently so the client's derivation starts conducting too.
        if (built && m_frame[existing].state->blueprint)
        {
            m_frame[existing].state->blueprint = false;
            m_frame[existing].state->health = m_frame[existing].state->healthMax;
            if (m_frame[existing].state->rubble) // a road piece built up again from rubble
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
    spawnStructure(id, type, pos, rot, team, built); // client components never damage-sim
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
    if ((s.rubble != 0) != rubble) // destroyed to rubble, or built up again: the tint and the collider follow
        setRubble(ref, rubble);
    if (s.blueprint != blueprint)
    {
        s.blueprint = blueprint; // completion (or a fresh ghost) - swap the tint to match
        applyStructureTint(ref);
        markLinksDirty();        // built buildings attach to runs; ghosts detach
    }
    s.health = healthFrac * s.healthMax;
    s.store[0] = chargeFrac * s.capacity[0]; // per-instance (a barracks' capacity = its unit's cost)
    s.store[1] = fuelFrac * fuelCapacityOf(ref.type);
    s.store[2] = mineralFrac * mineralCapacityOf(ref.type);
    s.store[GoodMunitions] = ammoFrac * munitionCapacityOf(ref.type);
    s.store[GoodFood] = foodFrac * s.capacity[GoodFood]; // per-instance (a barracks' capacity = its unit's cost)
    s.flowUtil = utilFrac; // already server-smoothed
    if (hasShieldEmitter(ref.type)) // union: emitter variant (Base included)
        s.emitter.outputFracTarget = outputFrac; // tickMirror eases the live field toward this
    else if (isBarracksType(ref.type)) // the output byte carries the barracks' POPULATION instead
        s.barracks.population = (int)glm::round(outputFrac * 255.0f);
    else if (isGunType(ref.type)) // ... and a GUN's turn (tickMirror turns it there)
        ref.cannonAimGoal = (outputFrac - 0.5f) * glm::two_pi<float>();
    s.powered = powered;
}

void StructureSystem::mirrorUnitType(uint32 id, uint8 unitType)
{
    const int index = structureIndexById(id);
    if (index >= 0 && hasStorePriority(m_frame[index].type)) // a store: the order byte is its priority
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
        return; // routes are a barracks concept
    const size_t count = glm::min(points.size(), (size_t)MaxRouteWaypoints);
    m_frame[index].state->route.assign(points.begin(), points.begin() + count);
}

// ---------------------------------------------------------------- save/load

void StructureSystem::saveTo(AssetNode& root) const
{
    // ONLY NON-DEFAULT VALUES are written (a base is hundreds of cable segments): every optional
    // key below has a load fallback that restores the same state when it is missing - full
    // health, empty stores, built, no facing, team 0, a dark emitter, the Grunt barracks,
    // no fill. Id, Type and Position are the keys every structure carries. A BLUEPRINT's health is
    // its build progress, always below max, so it is always written (the fallback is "full").
    for (const Ref& s : m_frame)
    {
        AssetNode& n = root.addChild("Structure");
        n.set("Id", oc::to_string(s.state->structureId));
        n.set("Type", oc::to_string((int)s.type));
        n.set("Position", s.entity->pos);
        if (s.onShip) // its place on the deck (ship space): the load puts it there on the loaded ship
        {
            n.set("Ship", true);
            n.set("Local", s.shipLocal);
            if (s.shipTurn != 0) // a Cannon's turn on the deck (eighths, relative to the ship)
                n.set("ShipTurn", oc::to_string((int)s.shipTurn));
        }
        const glm::vec3 forward = isCrossingType(s.type) || isRotatedPlacement(s.type)
            ? cannonFacingRot(s) * glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f);
        if (glm::dot(glm::vec2(forward.x, forward.z), glm::vec2(forward.x, forward.z)) > 1e-4f)
            n.set("Facing", glm::vec3(forward.x, 0.0f, forward.z));
        if (s.state->team != 0)
            n.set("Team", oc::to_string((int)s.state->team));
        if (s.state->blueprint)
            n.set("Blueprint", true); // bitfield -> the bool overload
        if (s.state->rubble)
            n.set("Rubble", true);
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
        // THE WARDS' STATE: a covered segment's Absorb shield (its ward paid for it: a load that starts it empty makes
        // the ward pay for all of it again), and a ward's latch (off until its store is back at "Restart at").
        if (isLineType(s.type) && s.state->warded && s.state->wall.shield > 1e-3f)
            n.set("Shield", s.state->wall.shield);
        if (isWardType(s.type) && s.wardDrained)
            n.set("Drained", true);
        if (isCableOrCrossing(s.type)) // the cells it holds (transport node fill)
            if (const auto it = m_net.nodeById.find(s.state->structureId);
                it != m_net.nodeById.end() && m_net.nodes[it->second].fill != 0)
                n.set("Fill", oc::to_string((int)m_net.nodes[it->second].fill));
        if (hasShieldEmitter(s.type) && s.state->emitter.outputFrac > 1e-3f) // union variants: only the active one is meaningful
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
    // (No Cable nodes any more: cable segments save as ordinary Structure entries and the links
    // re-derive on load. Old saves' Cable nodes are simply ignored by loadFrom.)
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
    // THE FALLBACKS BELOW ARE THE SAVE'S DEFAULTS: saveTo omits every key whose value the
    // fallback restores (full health, empty stores, built, no facing, team 0, a dark
    // emitter, unit type 0, no fill), so a missing key is the common case, not an old save. Keep
    // the two in step.
    for (const AssetNode* n : root.findAll("Structure"))
    {
        int typeInt = n->find("Type") ? n->find("Type")->asInt() : -1;
        const uint32 id = n->find("Id") ? (uint32)n->find("Id")->asInt() : 0;
        if (typeInt < 0 || typeInt >= (int)EStructureType::Count || isAreaType((EStructureType)typeInt) || id == 0 || structureIndexById(id) >= 0)
            continue; // garbage / duplicate entry
        int unitType = 0; // a barracks' unit type: the UnitType key below
        glm::vec3 pos = n->find("Position") ? n->find("Position")->asVec3() : glm::vec3(0.0f);
        const glm::vec3 facing = n->find("Facing") ? n->find("Facing")->asVec3() : glm::vec3(0.0f);
        glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
        if (glm::dot(glm::vec2(facing.x, facing.z), glm::vec2(facing.x, facing.z)) > 1e-4f)
        {
            const glm::vec2 dir = glm::normalize(glm::vec2(facing.x, facing.z));
            rot = glm::angleAxis(std::atan2(-dir.x, -dir.y), glm::vec3(0.0f, 1.0f, 0.0f));
        }
        // THE HEIGHT COMES FROM THE WORLD, not from the save: the structure stands on the ground under it, at its
        // type's stand height NOW (the placement's own test: groundFit, the water surface for a bridge or a gate).
        // A save holds the origin, which is the ground + the type's half height at the time it was made - a type
        // whose model got taller or lower since would float or sink. The saved height stays only where this
        // instance has no ground under the place (outside its collider ring).
        const bool onShip = n->find("Ship") && n->find("Ship")->asBool();
        if (onShip && (!m_shipExists || (!isShipPlaceableType((EStructureType)typeInt) && (EStructureType)typeInt != EStructureType::ShipRail)))
            continue; // no ship to stand on (the ship is off), or a type that does not stand on the deck (a Base: it stands on the land)
        if (float groundY = 0.0f; !onShip && isGunType((EStructureType)typeInt) && cannonStandY(pos, groundY))
            pos.y = groundY + spawnHeightOf((EStructureType)typeInt); // on its road piece / walkway deck (loaded before it)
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
        if (blueprint && n->find("Rubble") && n->find("Rubble")->asBool())
            setRubble(m_frame[index], true);
        s.health = glm::clamp(n->find("Health") ? n->find("Health")->asFloat() : s.healthMax,
            1.0f, s.healthMax);
        s.store[0] = glm::clamp(n->find("Charge") ? n->find("Charge")->asFloat() : 0.0f, 0.0f, s.capacity[0]);
        s.store[1] = glm::clamp(n->find("Fuel") ? n->find("Fuel")->asFloat() : 0.0f, 0.0f, s.capacity[1]);
        s.store[2] = glm::clamp(n->find("Minerals") ? n->find("Minerals")->asFloat() : 0.0f, 0.0f, s.capacity[2]);
        s.store[GoodMunitions] = glm::clamp(n->find("Munitions") ? n->find("Munitions")->asFloat() : 0.0f, 0.0f, s.capacity[GoodMunitions]);
        s.store[GoodFood] = glm::clamp(n->find("Food") ? n->find("Food")->asFloat() : 0.0f, 0.0f, s.capacity[GoodFood]);
        // A segment's shield: marked WARDED already, so the first link derivation (forced below, before the first
        // tickWards) keeps it - a segment that comes under a ward starts clean. No Absorb ward for it any more: tickWards
        // takes it away.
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
    // (Old saves' Cable nodes are ignored: the networks derive from the cable segments' cells.)
    rebuildNetworks(); // every spawnStructure above set the dirty flag
    loadAreas(root);   // after the structures: a tile under a structure of the save does not come back
    m_wardLinkTimer = 0.0f; // the ward links on the next tick, before tickWards reads them (the loaded shields)
    Log::info("Game state loaded: " + oc::to_string(m_frame.size()) + " structures, "
        + oc::to_string(m_net.runs.size()) + " cable runs");
}
