module Game;

import Core;
import Core.glm;
import Core.Transform;
import Entity;
import Physics;
import RendererVK;
import Spatial;
import Threading;
import :Structures;

namespace
{
    constexpr int c_maxRoadCells = 4096;
    constexpr float c_walkHeight = 0.1f;
    constexpr float c_retrySeconds = 0.5f;
    constexpr float c_passSeconds = 1.0f;
    constexpr float c_idleLeave = 3.0f;
    constexpr float c_minorJobCells = 12.0f;
    constexpr float c_idleHome = 20.0f;
    constexpr const char* c_carrierPrefab = "Entities/Game/carrier.pre";
    constexpr glm::ivec2 c_neighbours[4] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };

    enum EWalkerState : uint8
    {
        Walker_ToJob,      // walking to its job's pickup, empty
        Walker_Waiting,    // at the pickup
        Walker_Delivering, // loaded, walking to the target
        Walker_Returning,  // walking back to the pickup (with what the target did not take)
        Walker_Home,       // walking home; it leaves the road there
        Walker_Working,
        // Guard states (the job is an alarmed Armory)
        Walker_GuardToArmory,
        Walker_GuardToPost,
        Walker_Guarding,
        // Crew states (the job is an alarmed Cannon)
        Walker_CrewToCannon,
        Walker_Crewing,
        Walker_CrewFetch,     // targetId: the Ammo store / works
        Walker_CrewBring,
    };
    constexpr bool isGuardState(uint8 s) { return s >= Walker_GuardToArmory && s <= Walker_Guarding; }
    constexpr bool isCrewState(uint8 s) { return s >= Walker_CrewToCannon; }
    constexpr const char* c_guardPrefab = "Entities/Game/guard.pre";
    constexpr const char* c_magePrefab = "Entities/Game/mage.pre";
    constexpr float c_guardRepost = 2.0f;

    constexpr bool armsGuards(EStructureType t)
    {
        return t == EStructureType::Armory || t == EStructureType::Base || t == EStructureType::MageTower;
    }

    glm::ivec2 cellOf(const glm::vec3& pos)
    {
        return glm::ivec2((int)std::floor(pos.x / StructureSystem::GridCellSize), (int)std::floor(pos.z / StructureSystem::GridCellSize));
    }
}

// Road piece in the cell (the primary occupant or the cable under a crossing); outY = its height.
bool StructureSystem::roadAt(int cx, int cz, float& outY, bool throughGates) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    if (it == m_cells.end())
    {
        if (worldCellOnDeck(cx, cz))
        {
            outY = m_shipPos.y + 0.25f;
            return true;
        }
        if (m_gangwayRoad.empty())
            return false;
        if (const auto g = m_gangwayRoad.find(cellKey(cx, cz)); g != m_gangwayRoad.end())
        {
            outY = g->second;
            return true;
        }
        return false;
    }
    for (const uint32 id : { it->second.id, it->second.underId })
    {
        if (id == 0)
            continue;
        const int index = structureIndexById(id);
        if (index < 0 || m_frame[index].state->blueprint)
            continue;
        const EStructureType type = m_frame[index].type;
        if (type == EStructureType::ShipRail && m_frame[index].onShip && m_shipJoined)
        {
            outY = m_shipPos.y + 0.25f;
            return true;
        }
        if (cableMediumOf(type) == 2 || type == EStructureType::CrossingConveyor)
        {
            outY = m_frame[index].entity->pos.y;
            if (m_frame[index].walkDir >= 0) // stairs: the middle of the slope, one level under the tier's deck
                outY += tierLift(m_frame[index]) - WalkwayDeckHeight * 0.5f;
            else if (type == EStructureType::Walkway)
                outY += m_frame[index].walkLift; // (the tier's height is in the lift)
            return true;
        }
        if (isWardType(type))
        {
            outY = wardTopY(m_frame[index]);
            return true;
        }
        if (type == EStructureType::Gate && throughGates)
        {
            float a = 0.0f, b = 0.0f;
            if ((roadAt(cx + 1, cz, a, false) && roadAt(cx - 1, cz, b, false)) || (roadAt(cx, cz + 1, a, false) && roadAt(cx, cz - 1, b, false)))
            {
                outY = 0.5f * (a + b);
                return true;
            }
        }
    }
    return false;
}

bool StructureSystem::touchesRoad(int index) const
{
    bool road = false;
    const Ref& ref = m_frame[index];
    forEachFootprintCell(ref.type, ref.entity->pos, ref.entity->rot, [&](int cx, int cz)
    {
        float y;
        if (isGunType(ref.type))
            road = road || roadAt(cx, cz, y);
        for (const glm::ivec2& n : c_neighbours)
            road = road || (!railEdgeBetween(cx, cz, cx + n.x, cz + n.y) && roadAt(cx + n.x, cz + n.y, y));
    });
    return road;
}

float StructureSystem::blueprintNeed(const Ref& ref) const
{
    const GameStructureComponent& s = *ref.state;
    if (s.upgrading && !s.blueprint) // an UPGRADE SITE (Tiers.cpp): the next tier's stone
        return rubbleBlocked(ref) ? 0.0f : glm::max(upgradeCost(ref) - s.upgradePaid - ref.buildIncoming, 0.0f);
    if (!s.blueprint || !isRepairableType(ref.type) || rubbleBlocked(ref))
        return 0.0f;
    const float healthMax = glm::max(s.healthMax, 1e-3f);
    return glm::max((healthMax - s.health) * glm::max(m_settings.costs[(int)ref.type], 0.01f) / healthMax - ref.buildIncoming, 0.0f);
}

// Stone a damaged built structure still needs, less what walkers already carry to it.
float StructureSystem::repairNeed(const Ref& ref) const
{
    const GameStructureComponent& s = *ref.state;
    if (s.blueprint || !isRepairableType(ref.type))
        return 0.0f;
    const float healthMax = glm::max(s.healthMax, 1e-3f);
    return glm::max((healthMax - s.health) * glm::max(m_settings.costs[(int)ref.type], 0.01f) / healthMax - ref.buildIncoming, 0.0f);
}

float StructureSystem::transportAmount(int sourceIdx, int targetIdx, int good) const
{
    const float c_minFillGap = glm::clamp(m_settings.cartMinFillGap, 0.01f, 1.0f);
    constexpr float c_minCart = 0.2f;
    const Ref& source = m_frame[sourceIdx];
    const Ref& target = m_frame[targetIdx];
    const GameStructureComponent& s = *source.state;
    const GameStructureComponent& t = *target.state;
    const bool harvest = isHarvestGood(source.type, good);
    if (sourceIdx == targetIdx || s.team != t.team || s.blueprint || t.blueprint || s.capacity[good] <= 0.0f || t.capacity[good] <= 0.0f
        || (!harvest && transportRoleOf(source.type, good) != ETransportRole::Storage)
        || transportRoleOf(target.type, good) != ETransportRole::Storage)
        return 0.0f;
    const float held = t.store[good] + target.goodsIncoming[good];
    const float cart = glm::max(m_settings.carrierCartLoad, 1.0f);
    if (harvest)
    {
        if (s.store[good] < glm::min(cart, s.capacity[good]) - 1e-3f)
            return 0.0f;
        const float amount = glm::min(cart, glm::min(s.store[good], t.capacity[good] - held));
        return amount >= glm::min(cart, s.capacity[good]) * c_minCart ? amount : 0.0f;
    }
    const int rankS = storeRank(source), rankT = storeRank(target);
    if (rankS > rankT)
        return 0.0f;
    if (rankS < rankT)
    {
        const float amount = glm::min(cart, glm::min(s.store[good], t.capacity[good] - held));
        return amount >= cart * c_minCart ? amount : 0.0f;
    }
    const float gap = s.store[good] / s.capacity[good] - held / t.capacity[good];
    if (gap < c_minFillGap)
        return 0.0f;
    const float even = gap * s.capacity[good] * t.capacity[good] / (s.capacity[good] + t.capacity[good]);
    const float amount = glm::min(glm::min(cart, even), glm::min(s.store[good], t.capacity[good] - held));
    return amount >= cart * c_minCart ? amount : 0.0f;
}

bool StructureSystem::carrierAccepts(int sourceIdx, int targetIdx, int good, bool consumersOnly, int work, bool& isConsumer) const
{
    if (targetIdx == sourceIdx)
        return false;
    if (work == CarrierWork_Transport)
    {
        isConsumer = false;
        return transportAmount(sourceIdx, targetIdx, good) > 0.0f;
    }
    const Ref& target = m_frame[targetIdx];
    const GameStructureComponent& t = *target.state;
    if (t.team != m_frame[sourceIdx].state->team)
        return false;
    if (work == CarrierWork_Feed)
    {
        isConsumer = true;
        return urgentNeed(target, good);
    }
    if (work != CarrierWork_Goods || t.blueprint)
    {
        isConsumer = true;
        if (good != 2)
            return false;
        if (work == CarrierWork_Build)
            return (t.blueprint || t.upgrading) && blueprintNeed(target) > 0.01f; // (an upgrade site too)
        return work == CarrierWork_Repair && repairNeed(target) > 0.25f;
    }
    if (isCableOrCrossing(target.type) || t.capacity[good] <= 0.0f)
        return false;
    const ETransportRole role = transportRoleOf(target.type, good);
    if (role == ETransportRole::Producer)
        return false;
    isConsumer = role == ETransportRole::Consumer;
    const bool whole = good == GoodMunitions || good == GoodFood;
    const float load = glm::min(glm::max(m_settings.carrierLoad, 1.0f), m_frame[sourceIdx].state->store[good]);
    const float room = t.capacity[good] - t.store[good] - target.goodsIncoming[good];
    const float fit = whole ? glm::min(load, glm::floor(room + 1e-3f)) : glm::min(load, t.capacity[good]);
    const bool fits = (whole ? fit >= 1.0f : fit > 0.0f) && room >= fit - 1e-3f;
    if (consumersOnly)
        return isConsumer && fits && (t.store[good] < t.capacity[good] * 0.5f || storeRank(m_frame[sourceIdx]) == 0
            || (good == GoodFood && isBarracksType(target.type)));
    return fits;
}

// ---- The Armory's guards ----

// First living enemy unit of `team` within `radius` (flat); outPos gets its place.
bool StructureSystem::anyEnemyUnit(const glm::vec3& pos, float radius, uint32 team, glm::vec3* outPos) const
{
    bool found = false;
    Globals::spatialIndex.forEachInSphere(glm::dvec3(pos), radius, SpatialLayer_Render, [&](uint64 user)
    {
        Entity* other = reinterpret_cast<Entity*>(user);
        GameUnitComponent* unit = getComponent<GameUnitComponent>(other);
        if (!unit || unit->puppet || unit->team == team || !unit->alive())
            return true;
        const glm::vec2 d(other->pos.x - pos.x, other->pos.z - pos.z);
        if (glm::dot(d, d) > radius * radius)
            return true;
        found = true;
        if (outPos)
            *outPos = other->pos;
        return false;
    });
    return found;
}

// Nearest living enemy of `team` within `radius` (flat); null = none. sightFrom: the unit must also be in sight of that point.
// THE LINE OF FIRE (real heights, Armory.md): a ray at static bodies (buildings, walls, gates, the ground, trees, rocks).
// overLowWalls (a guard on a high place): a WALL-LIKE piece - a wall, a gate, a ward, a walkway, a Watch post - whose top is
// under the eyes does not block: the shot goes over it (the ray goes on past its cell). So a tier 2 wall needs a tier 2
// walkway behind it.
float StructureSystem::wallTopAt(int cx, int cz) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    if (it == m_cells.end())
        return -FLT_MAX;
    float top = -FLT_MAX;
    for (const uint32 id : { it->second.id, it->second.underId })
    {
        const int index = id != 0 ? structureIndexById(id) : -1;
        if (index < 0)
            continue;
        const Ref& r = m_frame[index];
        if (r.type == EStructureType::Walkway)
            top = glm::max(top, r.entity->pos.y + r.walkLift - 0.1f + (r.walkDir >= 0 ? tierLift(r) - r.walkLift : 0.0f));
        else if (isLineType(r.type) || isTowerTopType(r.type))
            top = glm::max(top, r.entity->pos.y + typeTopOffset(r.type) + tierLift(r));
        else
            return FLT_MAX; // any other building blocks
    }
    return top;
}

bool StructureSystem::sightClear(const glm::vec3& from, const glm::vec3& to, bool overLowWalls) const
{
    const uint64 mask = PhysicsLayers::bit("Default") | PhysicsLayers::bit("Gate") | PhysicsLayers::bit("Terrain") | PhysicsLayers::bit("Vegetation");
    glm::vec3 start = from;
    for (int tries = 0; tries < 4; ++tries)
    {
        const glm::vec3 span = to - start;
        const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(start, span, mask, nullptr, true);
        if (!hit.hit)
            return true;
        if (!overLowWalls)
            return false;
        // The hit's cell: a wall-like piece under the eyes is shot over - on from where the ray leaves that cell.
        const glm::vec3 p = hit.point - hit.normal * 0.05f;
        const int cx = (int)std::floor(p.x / GridCellSize), cz = (int)std::floor(p.z / GridCellSize);
        if (wallTopAt(cx, cz) >= from.y)
            return false;
        const glm::vec2 dir(span.x, span.z);
        float exit = FLT_MAX;
        for (int axis = 0; axis < 2; ++axis)
        {
            const float d = dir[axis], c = axis == 0 ? p.x : p.z, cell = (float)(axis == 0 ? cx : cz) * GridCellSize;
            if (glm::abs(d) > 1e-5f)
                exit = glm::min(exit, ((d > 0.0f ? cell + GridCellSize : cell) - c) / d);
        }
        if (exit == FLT_MAX)
            return false; // straight down into it
        start = p + span * (exit + 0.01f);
        if (glm::dot(to - start, span) <= 0.0f)
            return true; // past the target
    }
    return false;
}

GameUnitComponent* StructureSystem::nearestEnemyUnit(const glm::vec3& pos, float radius, uint32 team, glm::vec3& outPos,
    const glm::vec3* sightFrom, Entity** outEntity, bool overLowWalls) const
{
    constexpr int c_sightTries = 6;
    struct Candidate { GameUnitComponent* unit; glm::vec3 pos; float distSq; Entity* entity; };
    Candidate nearest[c_sightTries];
    int count = 0;
    const int keep = sightFrom ? c_sightTries : 1;
    Globals::spatialIndex.forEachInSphere(glm::dvec3(pos), radius, SpatialLayer_Render, [&](uint64 user)
    {
        Entity* other = reinterpret_cast<Entity*>(user);
        GameUnitComponent* unit = getComponent<GameUnitComponent>(other);
        if (!unit || unit->puppet || unit->team == team || !unit->alive())
            return;
        const glm::vec2 d(other->pos.x - pos.x, other->pos.z - pos.z);
        const float distSq = glm::dot(d, d);
        if (distSq > radius * radius || (count == keep && distSq >= nearest[count - 1].distSq))
            return;
        int at = count < keep ? count++ : count - 1;
        for (; at > 0 && nearest[at - 1].distSq > distSq; --at)
            nearest[at] = nearest[at - 1];
        nearest[at] = { unit, other->pos, distSq, other };
    });
    for (int i = 0; i < count; ++i)
    {
        const glm::vec3 to = nearest[i].pos + glm::vec3(0.0f, 0.5f, 0.0f);
        if (sightFrom && !sightClear(*sightFrom, to, overLowWalls))
            continue;
        outPos = nearest[i].pos;
        if (outEntity)
            *outEntity = nearest[i].entity;
        return nearest[i].unit;
    }
    return nullptr;
}

bool StructureSystem::walkwayDeckTop(const glm::vec3& pos, float& outY) const
{
    const glm::ivec2 cell = cellOf(pos);
    if (!walkwayDeckAt(cell.x, cell.y))
        return false;
    const auto it = m_cells.find(cellKey(cell.x, cell.y));
    outY = walkwayDeckY(m_frame[structureIndexById(it->second.id)], pos);
    return true;
}

// Built Walkway deck in the cell (not its stairs).
bool StructureSystem::walkwayDeckAt(int cx, int cz) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    const int index = it != m_cells.end() ? structureIndexById(it->second.id) : -1;
    return index >= 0 && m_frame[index].type == EStructureType::Walkway && !m_frame[index].state->blueprint && m_frame[index].walkDir == -1;
}

// Rail between two neighbour cells (a landed ship's rail on their shared side). The walkers' road search does not cross it.
bool StructureSystem::railEdgeBetween(int ax, int az, int bx, int bz) const
{
    if (!m_shipJoined || (!nearDeck(ax, az) && !nearDeck(bx, bz)))
        return false;
    const auto sidesAt = [&](int cx, int cz) -> uint8
    {
        const auto it = m_cells.find(cellKey(cx, cz));
        const int index = it != m_cells.end() ? structureIndexById(it->second.id) : -1;
        if (index < 0 || m_frame[index].type != EStructureType::ShipRail || !m_frame[index].onShip || m_frame[index].state->blueprint)
            return 0;
        return railWorldSides(m_frame[index]);
    };
    const int dx = bx - ax, dz = bz - az;
    const auto bit = [](int x, int z) -> uint8 { return uint8(x > 0 ? 1 : x < 0 ? 2 : z > 0 ? 4 : 8); };
    return (sidesAt(ax, az) & bit(dx, dz)) != 0 || (sidesAt(bx, bz) & bit(-dx, -dz)) != 0;
}

// Built walkable tower (a ward or the Watch post) in the cell.
bool StructureSystem::wardAt(int cx, int cz) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    const int index = it != m_cells.end() ? structureIndexById(it->second.id) : -1;
    return index >= 0 && isTowerTopType(m_frame[index].type) && !m_frame[index].state->blueprint;
}

bool StructureSystem::watchPostAt(int cx, int cz) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    const int index = it != m_cells.end() ? structureIndexById(it->second.id) : -1;
    return index >= 0 && m_frame[index].type == EStructureType::WatchPost && !m_frame[index].state->blueprint;
}

// A guard's reach x on this cell: a Watch post's "Watch post range (x)" (its tier's, "Game/Tiers"), 1 elsewhere.
float StructureSystem::watchPostRangeAt(int cx, int cz) const
{
    if (!watchPostAt(cx, cz))
        return 1.0f;
    const uint8 tier = m_frame[structureIndexById(m_cells.find(cellKey(cx, cz))->second.id)].state->tier;
    return glm::max(tier == 0 ? m_settings.watchPostRangeMult : m_settings.watchPostTierRange[glm::min((int)tier, 2) - 1], 1.0f);
}

bool StructureSystem::guardDeckAt(int cx, int cz) const
{
    if (walkwayDeckAt(cx, cz) || wardAt(cx, cz))
        return true;
    if (!m_shipJoined || !nearDeck(cx, cz))
        return false;
    const auto it = m_cells.find(cellKey(cx, cz));
    const int index = it != m_cells.end() ? structureIndexById(it->second.id) : -1;
    return index >= 0 && m_frame[index].type == EStructureType::ShipRail && m_frame[index].onShip && m_shipJoined
        && !m_frame[index].state->blueprint;
}

// Alarmed, built Armory (or Mage tower) of `team` with fewer guards than wanted.
bool StructureSystem::guardWanted(int index, uint8 team) const
{
    const Ref& ref = m_frame[index];
    return armsGuards(ref.type) && !ref.state->blueprint && ref.state->team == team && ref.alarm > 0.0f && ref.guardHold <= 0.0f
        && (int)ref.guards < guardsOf(ref);
}

StructureSystem::WorkerBreakdown StructureSystem::workerBreakdown(uint8 team) const
{
    WorkerBreakdown out;
    if (team >= GameMaxTeams)
        return out;
    out.workers = m_workers[team];
    int harvestJobs = 0;
    for (const Ref& ref : m_frame)
        if (ref.state->team == team && !ref.state->blueprint && isHarvestType(ref.type))
        {
            harvestJobs += glm::max(workersNeededOf(ref), 0);
            out.harvest += ref.gatherers;
        }
    const int harvestKept = (int)glm::round((float)harvestJobs * (1.0f - m_harvestCut[team]));
    out.production = (int)glm::round((float)glm::max(m_jobs[team] - harvestKept, 0) * staffing(team));
    for (const Walker& w : m_walkers)
    {
        if (w.team != team)
            continue;
        if (isCrewState(w.state))
            ++out.crews;
        else if (isGuardState(w.state))
            ++out.guards;
        else if (w.state == Walker_Working || ((w.work == CarrierWork_Build || w.work == CarrierWork_Repair) && w.load > 0.0f))
            ++out.building;
        else if (w.load > 0.0f)
            ++out.carrying;
        else
            ++out.waiting;
    }
    out.home = glm::max(out.workers - out.harvest - out.production - out.carrying - out.building - out.guards - out.crews - out.waiting, 0);
    return out;
}

// Alarmed, built Cannon of `team` with fewer crew than wanted, that can fire (ammoReachable).
bool StructureSystem::crewWanted(int index, uint8 team) const
{
    const Ref& ref = m_frame[index];
    return isGunType(ref.type) && !ref.state->blueprint && ref.state->team == team && ref.alarm > 0.0f
        && ref.ammoReachable && (!ref.onShip || m_shipJoined) && (int)ref.crew < glm::max(m_settings.cannonCrew, 1);
}

// Nearest munitions source for a crew, by road from a structure (fromStructure >= 0) or from fromCell; -1 = none.
int StructureSystem::crewAmmoSource(int fromStructure, glm::ivec2 fromCell, uint8 team, oc::vector<glm::vec3>& outPath) const
{
    return roadSearch(fromStructure, fromCell, [&](int index)
    {
        const Ref& r = m_frame[index];
        return !r.state->blueprint && r.state->team == team && r.state->capacity[GoodMunitions] > 0.0f && r.state->store[GoodMunitions] >= 1.0f
            && transportRoleOf(r.type, GoodMunitions) != ETransportRole::Consumer ? 2 : 0;
    }, outPath);
}

// A guard's post by road from fromCell, scored as in Armory.md; outPath = the walk there.
bool StructureSystem::guardPost(glm::ivec2 fromCell, int armoryIdx, size_t self, oc::vector<glm::vec3>& outPath) const
{
    const Ref& armory = m_frame[armoryIdx];
    const glm::vec2 centre(armory.entity->pos.x, armory.entity->pos.z), threat(armory.threat.x, armory.threat.z);
    const float rangeSq = m_settings.armoryPostRange * m_settings.armoryPostRange;
    constexpr int c_enemies = 48;
    constexpr float c_reachShare = 0.9f;
    const float baseReach = (self < m_walkers.size() && m_walkers[self].mage ? m_settings.mageRange : m_settings.guardRange) * c_reachShare;
    const float watchMult = glm::max(glm::max(m_settings.watchPostRangeMult, m_settings.watchPostTierRange[1]), 1.0f); // (the search's widest)
    oc::small_vector<glm::vec3, c_enemies> enemies;
    {
        const float radius = m_settings.armoryPostRange + baseReach * watchMult;
        Globals::spatialIndex.forEachInSphere(glm::dvec3(armory.entity->pos), radius, SpatialLayer_Render, [&](uint64 user)
        {
            Entity* other = reinterpret_cast<Entity*>(user);
            const GameUnitComponent* unit = getComponent<GameUnitComponent>(other);
            if (unit && !unit->puppet && unit->team != armory.state->team && unit->alive())
                enemies.push_back(glm::vec3(other->pos));
            return (int)enemies.size() < c_enemies;
        });
    }
    oc::small_vector<uint64, 32> taken;
    for (size_t k = 0; k < m_walkers.size(); ++k)
        if (const Walker& w = m_walkers[k]; k != self && (w.state == Walker_GuardToPost || w.state == Walker_Guarding) && !w.path.empty())
            taken.push_back(cellKey(cellOf(w.path.back()).x, cellOf(w.path.back()).y));

    struct Visit { int cx, cz, parent; float y; bool top; };
    oc::vector<Visit> open;
    oc::unordered_map<uint64, int> seen;
    const auto watchPostTop = [&](int cx, int cz, float& y)
    {
        if (!watchPostAt(cx, cz))
            return false;
        y = wardTopY(m_frame[structureIndexById(m_cells.find(cellKey(cx, cz))->second.id)]);
        return true;
    };
    const auto visit = [&](int cx, int cz, int parent)
    {
        float y;
        if ((int)open.size() >= c_maxRoadCells || seen.count(cellKey(cx, cz)))
            return;
        const bool road = roadAt(cx, cz, y);
        const bool top = !road && watchPostTop(cx, cz, y);
        if (!road && !top)
            return;
        // More than a level up or down needs a ladder (roadStepOpen); a Watch post is climbed straight from the road next to it.
        if (parent >= 0 && !top && !watchPostAt(open[parent].cx, open[parent].cz)
            && !roadStepOpen(open[parent].cx, open[parent].cz, open[parent].y, cx, cz, y))
            return;
        seen[cellKey(cx, cz)] = (int)open.size();
        open.push_back({ cx, cz, parent, y, top && parent >= 0 });
    };
    visit(fromCell.x, fromCell.y, -1);
    int best = -1;
    float bestScore = FLT_MAX;
    for (int i = 0; i < (int)open.size(); ++i)
    {
        const Visit cell = open[i]; // a copy: visit() grows the vector
        const glm::vec2 pos(((float)cell.cx + 0.5f) * GridCellSize, ((float)cell.cz + 0.5f) * GridCellSize);
        if (glm::dot(pos - centre, pos - centre) <= rangeSq && oc::find(taken.begin(), taken.end(), cellKey(cell.cx, cell.cz)) == taken.end())
        {
            const bool watch = watchPostAt(cell.cx, cell.cz), high = watch || guardDeckAt(cell.cx, cell.cz);
            float enemyDist = enemies.empty() ? glm::distance(pos, threat) : FLT_MAX;
            const glm::vec3* nearest = nullptr;
            for (const glm::vec3& e : enemies)
                if (const float d = glm::distance(pos, glm::vec2(e.x, e.z)); d < enemyDist)
                {
                    enemyDist = d;
                    nearest = &e;
                }
            bool inReach = nearest && enemyDist <= baseReach * (watch ? watchPostRangeAt(cell.cx, cell.cz) : 1.0f);
            const float kind = watch ? 0.0f : high ? 10000.0f : 20000.0f;
            if (inReach && kind + enemyDist < bestScore)
            {
                // The line of fire at real heights: from a high place over the walls under the eyes only.
                const glm::vec3 eyes(pos.x, cell.y + c_walkHeight + 1.3f, pos.y);
                inReach = sightClear(eyes, *nearest + glm::vec3(0.0f, 0.5f, 0.0f), /*overLowWalls*/ high);
            }
            const float score = (inReach ? 0.0f : 100000.0f) + kind + enemyDist;
            if (score < bestScore)
            {
                bestScore = score;
                best = i;
            }
        }
        if (cell.top)
            continue;
        for (const glm::ivec2& n : c_neighbours)
            if (!railEdgeBetween(cell.cx, cell.cz, cell.cx + n.x, cell.cz + n.y))
                visit(cell.cx + n.x, cell.cz + n.y, i);
    }
    if (best < 0)
        return false;
    outPath.clear();
    for (int i = best; i >= 0; i = open[i].parent)
        outPath.push_back(glm::vec3(((float)open[i].cx + 0.5f) * GridCellSize, open[i].y + c_walkHeight, ((float)open[i].cz + 0.5f) * GridCellSize));
    oc::reverse(outPath.begin(), outPath.end());
    addClimbPoints(outPath);
    return true;
}

void StructureSystem::setGuardLook(Walker& w, bool guard)
{
    if (w.guard == guard || !w.entity)
        return;
    const Transform at(w.entity->pos, 1.0f, w.entity->rot);
    Globals::world.removeRootEntity(w.entity.get());
    w.entity = Globals::world.spawnAssetFile(!guard ? c_carrierPrefab : w.mage ? c_magePrefab : c_guardPrefab, at, true);
    if (w.entity)
        Globals::world.addRootEntity(w.entity);
    w.guard = guard;
}

int StructureSystem::roadSearch(int fromStructure, glm::ivec2 fromCell, const oc::function<int(int)>& goal, oc::vector<glm::vec3>& outPath) const
{
    // Goal 2 = the nearest one; goal 1 = the nearest one only when the road has no goal 2 (it costs more than any walk).
    constexpr float c_fallbackCost = 1e6f;
    return roadSearchBest(fromStructure, fromCell, [&](int index, int steps) -> float
    {
        const int priority = goal(index);
        return priority >= 2 ? (float)steps : priority == 1 ? (float)steps + c_fallbackCost : -1.0f;
    }, outPath);
}

void StructureSystem::roadLinks(int cx, int cz, RoadNode& node) const
{
    for (int d = 0; d < 4; ++d)
    {
        const int nx = cx + c_neighbours[d].x, nz = cz + c_neighbours[d].y;
        node.next[d] = -1;
        node.touches[d][0] = node.touches[d][1] = -1;
        if (railEdgeBetween(cx, cz, nx, nz))
            continue;
        // A neighbour more than a level higher or lower joins only through a ladder (roadStepOpen). A walker on a Watch post
        // (a search's start) goes straight down to the road next to it, as it came up.
        if (const auto it = m_roadNodeAt.find(cellKey(nx, nz)); it != m_roadNodeAt.end()
            && (roadStepOpen(cx, cz, node.y, nx, nz, m_roadNodes[it->second].y) || watchPostAt(cx, cz)))
            node.next[d] = it->second;
        // Both occupants of the cell: a CANNON rides under a road piece or a walkway deck (underId).
        if (const auto it = m_cells.find(cellKey(nx, nz)); it != m_cells.end())
        {
            node.touches[d][0] = it->second.id != 0 ? structureIndexById(it->second.id) : -1;
            node.touches[d][1] = it->second.underId != 0 ? structureIndexById(it->second.underId) : -1;
        }
    }
}

void StructureSystem::ensureRoadGraph() const
{
    if (m_roadGraphVersion == m_layoutVersion)
        return;
    m_roadGraphVersion = m_layoutVersion;
    m_roadNodes.clear();
    m_roadNodeAt.clear();
    const auto add = [&](int cx, int cz)
    {
        float y;
        if (m_roadNodeAt.count(cellKey(cx, cz)) || !roadAt(cx, cz, y))
            return;
        m_roadNodeAt[cellKey(cx, cz)] = (int)m_roadNodes.size();
        m_roadNodes.push_back(RoadNode{ cx, cz, y, {}, {} });
    };
    const auto addKey = [&](uint64 key) { add((int)(int32)(uint32)(key >> 32), (int)(int32)(uint32)key); };
    for (const auto& [key, entry] : m_cells)
        addKey(key);
    for (const auto& [key, y] : m_gangwayRoad)
        addKey(key);
    if (m_shipJoined)
        for (int cz = m_deckCellMin.y; cz <= m_deckCellMax.y; ++cz)
            for (int cx = m_deckCellMin.x; cx <= m_deckCellMax.x; ++cx)
                add(cx, cz);
    for (RoadNode& node : m_roadNodes)
        roadLinks(node.cx, node.cz, node);
}

int StructureSystem::roadSearchBest(int fromStructure, glm::ivec2 fromCell, const oc::function<float(int, int)>& cost,
    oc::vector<glm::vec3>& outPath, int maxSteps) const
{
    ensureRoadGraph();
    RoadSearchContext& context = t_roadContext ? *t_roadContext : m_roadContext; // a parallel job's own, else main's
    assert(context.depth < 2);
    RoadSearchScratch& scratch = context.scratch[context.depth++];
    struct DepthScope { int& depth; ~DepthScope() { --depth; } } depthScope{ context.depth };
    if (scratch.stamp.size() < m_roadNodes.size())
        scratch.stamp.resize(m_roadNodes.size(), 0u);
    if (++scratch.gen == 0) // wrapped: no stale mark may match
    {
        oc::fill(scratch.stamp.begin(), scratch.stamp.end(), 0u);
        scratch.gen = 1;
    }
    oc::vector<RoadVisit>& open = scratch.open;
    open.clear();
    const auto nodeAt = [&](int cx, int cz)
    {
        const auto it = m_roadNodeAt.find(cellKey(cx, cz));
        return it != m_roadNodeAt.end() ? it->second : -1;
    };
    const auto visit = [&](int node, int parent, int steps)
    {
        if (node < 0 || (int)open.size() >= c_maxRoadCells || scratch.stamp[node] == scratch.gen)
            return;
        scratch.stamp[node] = scratch.gen;
        open.push_back({ node, parent, steps });
    };
    RoadNode start{};
    if (fromStructure >= 0)
    {
        const Ref& source = m_frame[fromStructure];
        forEachFootprintCell(source.type, source.entity->pos, source.entity->rot, [&](int cx, int cz)
        {
            for (const glm::ivec2& n : c_neighbours)
                if (!railEdgeBetween(cx, cz, cx + n.x, cz + n.y))
                    visit(nodeAt(cx + n.x, cz + n.y), -1, 0);
        });
    }
    else if (watchPostAt(fromCell.x, fromCell.y))
    {
        start.cx = fromCell.x;
        start.cz = fromCell.y;
        start.y = wardTopY(m_frame[structureIndexById(m_cells.find(cellKey(fromCell.x, fromCell.y))->second.id)]);
        roadLinks(fromCell.x, fromCell.y, start);
        open.push_back({ -1, -1, 0 });
    }
    else
        visit(nodeAt(fromCell.x, fromCell.y), -1, 0);

    // BFS: once the steps pass the best cost, nothing farther on can beat it.
    int found = -1, foundCell = -1;
    float bestCost = FLT_MAX;
    for (int i = 0; i < (int)open.size(); ++i)
    {
        const RoadVisit cell = open[i]; // a copy: visit() grows the vector
        const int steps = cell.steps + 1;
        if ((float)steps > bestCost || steps > maxSteps)
            break;
        const RoadNode& node = cell.node >= 0 ? m_roadNodes[cell.node] : start;
        for (int d = 0; d < 4; ++d)
        {
            for (const int index : node.touches[d])
                if (index >= 0)
                    if (const float c = cost(index, steps); c >= 0.0f && c < bestCost)
                    {
                        bestCost = c;
                        found = index;
                        foundCell = i;
                    }
            visit(node.next[d], i, steps);
        }
    }
    if (found < 0)
        return -1;
    outPath.clear();
    for (int i = foundCell; i >= 0; i = open[i].parent)
    {
        const RoadNode& node = open[i].node >= 0 ? m_roadNodes[open[i].node] : start;
        outPath.push_back(glm::vec3(((float)node.cx + 0.5f) * GridCellSize, node.y + c_walkHeight, ((float)node.cz + 0.5f) * GridCellSize));
    }
    oc::reverse(outPath.begin(), outPath.end());
    addClimbPoints(outPath);
    return found;
}

void StructureSystem::addClimbPoints(oc::vector<glm::vec3>& path)
{
    constexpr float c_stepHeight = 1.2f; // a deck's tilt or a stairs' middle is less than this from its neighbour
    for (size_t i = 1; i < path.size(); ++i)
    {
        const glm::vec3 a = path[i - 1], b = path[i];
        if (glm::abs(a.y - b.y) <= c_stepHeight || glm::abs(glm::length(glm::vec2(b.x - a.x, b.z - a.z)) - GridCellSize) > 0.1f)
            continue;
        // Up or down at the shared cell edge: to the edge at a's height, then to b's height there.
        const glm::vec2 edge(0.5f * (a.x + b.x), 0.5f * (a.z + b.z));
        const glm::vec3 climb[2] = { { edge.x, a.y, edge.y }, { edge.x, b.y, edge.y } };
        path.insert(path.begin() + (ptrdiff_t)i, climb, climb + 2);
        i += 2;
    }
}

int StructureSystem::findRoadTarget(int sourceIdx, int fromStructure, glm::ivec2 fromCell, int good, bool consumersOnly, int work,
    oc::vector<glm::vec3>& outPath) const
{
    constexpr int c_nearerStorageCells = 2;
    return roadSearchBest(fromStructure, fromCell, [&](int index, int steps) -> float
    {
        bool isConsumer = false;
        if (!carrierAccepts(sourceIdx, index, good, consumersOnly, work, isConsumer))
            return -1.0f;
        if (consumersOnly && isConsumer && work == CarrierWork_Goods && steps > c_nearerStorageCells
            && nearerStorage(index, sourceIdx, good, steps - c_nearerStorageCells))
            return -1.0f;
        return (float)steps;
    }, outPath);
}

const StructureSystem::NearField& StructureSystem::nearField(uint8 team, int good) const
{
    ensureRoadGraph();
    NearField& field = m_nearFields[team][good];
    if (field.tick == m_carrierTick && field.graph == m_roadGraphVersion)
        return field;
    field.tick = m_carrierTick;
    field.graph = m_roadGraphVersion;
    const size_t n = m_roadNodes.size();
    for (int k = 0; k < 2; ++k)
    {
        field.source[k].assign(n, -1);
        field.steps[k].assign(n, INT_MAX);
    }
    // Seeds: the road cells round every storage of the team that can send a load of the good (steps 0, as roadSearch).
    field.open.clear();
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        const Ref& r = m_frame[i];
        bool consumersOnly = false;
        if (r.state->team != team || r.state->blueprint || transportRoleOf(r.type, good) != ETransportRole::Storage
            || !carrierSendGood(i, good, consumersOnly))
            continue;
        forEachFootprintCell(r.type, r.entity->pos, r.entity->rot, [&](int cx, int cz)
        {
            for (const glm::ivec2& d : c_neighbours)
                if (!railEdgeBetween(cx, cz, cx + d.x, cz + d.y))
                    if (const auto it = m_roadNodeAt.find(cellKey(cx + d.x, cz + d.y)); it != m_roadNodeAt.end())
                        field.open.push_back({ it->second, i, 0 });
        });
    }
    // Breadth first: a node settles at most two DISTINCT storages, the nearest first (unit steps, FIFO order).
    for (size_t q = 0; q < field.open.size() && (int)q < c_maxRoadCells * 8; ++q)
    {
        const NearField::Open o = field.open[q]; // a copy: the pushes below grow the vector
        int& s0 = field.source[0][(size_t)o.node];
        if (s0 == o.source || field.source[1][(size_t)o.node] == o.source)
            continue;
        if (s0 < 0)
        {
            s0 = o.source;
            field.steps[0][(size_t)o.node] = o.steps;
        }
        else if (field.source[1][(size_t)o.node] < 0)
        {
            field.source[1][(size_t)o.node] = o.source;
            field.steps[1][(size_t)o.node] = o.steps;
        }
        else
            continue;
        for (const int next : m_roadNodes[(size_t)o.node].next)
            if (next >= 0 && field.source[1][(size_t)next] < 0)
                field.open.push_back({ next, o.source, o.steps + 1 });
    }
    return field;
}

// Another storage than the source within maxSteps of the consumer by road (the near-storage field).
bool StructureSystem::nearerStorage(int consumerIdx, int sourceIdx, int good, int maxSteps) const
{
    const Ref& consumer = m_frame[consumerIdx];
    if (consumer.state->team >= GameMaxTeams)
        return false;
    const NearField& field = nearField((uint8)consumer.state->team, good);
    bool nearer = false;
    forEachFootprintCell(consumer.type, consumer.entity->pos, consumer.entity->rot, [&](int cx, int cz)
    {
        for (const glm::ivec2& d : c_neighbours)
        {
            if (nearer || railEdgeBetween(cx, cz, cx + d.x, cz + d.y))
                continue;
            const auto it = m_roadNodeAt.find(cellKey(cx + d.x, cz + d.y));
            if (it == m_roadNodeAt.end())
                continue;
            for (int k = 0; k < 2; ++k)
            {
                const int s = field.source[k][(size_t)it->second];
                if (s >= 0 && s != sourceIdx && field.steps[k][(size_t)it->second] + 1 <= maxSteps) // +1: the step onto the store
                    nearer = true;
            }
        }
    });
    return nearer;
}

bool StructureSystem::carrierSendGood(int index, int good, bool& consumersOnly) const
{
    const Ref& ref = m_frame[index];
    const GameStructureComponent& s = *ref.state;
    if (s.capacity[good] <= 0.0f || isHarvestGood(ref.type, good))
        return false;
    const float loadSize = glm::max(m_settings.carrierLoad, 1.0f);
    const ETransportRole role = transportRoleOf(ref.type, good);
    consumersOnly = role == ETransportRole::Storage;
    if (role == ETransportRole::Producer)
        return s.store[good] >= glm::min(loadSize, s.capacity[good] * 0.5f);
    return role == ETransportRole::Storage && s.store[good] >= (good == GoodFood ? 1.0f : loadSize);
}

// Stone a walker can take to a blueprint: any store of it but a consumer's own buffer.
bool StructureSystem::carrierHoldsStone(int index) const
{
    const Ref& ref = m_frame[index];
    return ref.state->capacity[2] > 0.0f && ref.state->store[2] > 0.01f && transportRoleOf(ref.type, 2) != ETransportRole::Consumer;
}

// Job pick cost: the road cells walked there plus this (0 for a load or cart waiting, c_minorJobCells for minor work).
float StructureSystem::carrierJobCost(int index, uint8 team) const
{
    const Ref& ref = m_frame[index];
    const GameStructureComponent& s = *ref.state;
    if (s.blueprint || s.team != team || isCableOrCrossing(ref.type) || (int)ref.walkers >= glm::max(m_settings.carriersPerBuilding, 1))
        return -1.0f;
    if ((ref.sendReady || ref.transportReady) && ref.walkersIdle == 0)
        return 0.0f;
    if ((ref.buildReady || ref.repairReady) && ref.walkersIdle == 0)
        return c_minorJobCells;
    if (ref.walkers == 0)
        for (int good = 1; good <= GoodLast; ++good)
            if (s.capacity[good] > 0.0f && transportRoleOf(ref.type, good) == ETransportRole::Producer)
                return c_minorJobCells;
    return -1.0f;
}

void StructureSystem::carrierReadySlice(float deltaSec)
{
    const int n = (int)m_frame.size();
    if (n == 0)
        return;
    ProfileScope scope("Carrier readiness", EProfileCategory::Game);
    // The team-wide gates: a scan over the roster ONCE A CYCLE (they only gate the searches; a new blueprint waits a cycle at most).
    bool (&blueprintWaits)[GameMaxTeams] = m_readyBlueprintWaits;
    bool (&repairWaits)[GameMaxTeams] = m_readyRepairWaits;
    int (&storages)[GameMaxTeams][GameStructureComponent::NumStores] = m_readyStorages;
    const auto refreshGates = [&]
    {
        for (int t = 0; t < GameMaxTeams; ++t)
        {
            blueprintWaits[t] = repairWaits[t] = false;
            for (int& count : storages[t])
                count = 0;
        }
        for (const Ref& ref : m_frame)
            if (ref.state->team < GameMaxTeams)
            {
                blueprintWaits[ref.state->team] |= blueprintNeed(ref) > 0.01f;
                repairWaits[ref.state->team] |= repairNeed(ref) > 0.25f;
                if (!ref.state->blueprint)
                    for (int good = 1; good <= GoodLast; ++good)
                        storages[ref.state->team][good] += ref.state->capacity[good] > 0.0f && transportRoleOf(ref.type, good) == ETransportRole::Storage ? 1 : 0;
            }
    };
    if (m_readyCursor == 0) // the first cycle (later ones refresh at the wrap below)
        refreshGates();
    // 1. SERIAL: the slice's structures (round the roster), their flags reset, and the lazily built state the checks read: the
    //    road graph and the near-storage fields of the goods the slice's storages send.
    const int count = glm::clamp((int)std::ceil((float)n * deltaSec / c_passSeconds), 1, n);
    m_readySlice.clear();
    for (int k = 0; k < count; ++k)
    {
        if (m_readyCursor >= n) // a whole cycle done: its build finds gate the next cycle's repairs
        {
            m_readyCursor = 0;
            for (int t = 0; t < GameMaxTeams; ++t)
            {
                m_buildFoundLast[t] = m_buildFoundCycle[t];
                m_buildFoundCycle[t] = false;
            }
            refreshGates();
        }
        const int i = m_readyCursor++;
        Ref& ref = m_frame[i];
        ref.sendReady = ref.buildReady = ref.repairReady = ref.transportReady = ref.transportUrgent = false;
        if (ref.state->team >= GameMaxTeams)
            continue;
        m_readySlice.push_back(i);
        for (int good = 1; good <= GoodLast; ++good)
            if (bool consumersOnly = false; !ref.state->blueprint && carrierSendGood(i, good, consumersOnly) && consumersOnly)
                nearField((uint8)ref.state->team, good);
    }
    ensureRoadGraph();
    // 2. THE TASKS: one per SEARCH (a gun's or an armory's checks, a send or a cart search per good), so a storage's ten
    //    searches spread over the workers. Phase A, then phase B (build and repair: only where nothing was sent, as before).
    oc::vector<ReadyTask>& tasks = m_readyTasks;
    const auto runTasks = [&]
    {
        // PARALLEL, High (the main thread waits on it): each task searches with its own context (roadSearchBest takes it
        // through the pinned t_roadContext: a search never waits) and writes only its task, or a gun's / armory's own flags.
        const uint32 count = (uint32)tasks.size();
        if (m_readyContexts.size() < count)
            m_readyContexts.resize(count);
        Globals::jobSystem.parallelFor(0u, count, 1u, JobProfile{ "Carrier readiness checks", EProfileCategory::Game },
            [this](uint32 begin, uint32 end)
        {
            for (uint32 t = begin; t < end; ++t)
            {
                RoadSearchContext& context = m_readyContexts[t];
                const ThreadLocalScope pin;
                t_roadContext = &context;
                runReadyTask(m_readyTasks[t], context.path);
                t_roadContext = nullptr;
            }
        }, EJobPriority::High);
    };
    // Phase A: the guns, the armories, the sends and the carts.
    tasks.clear();
    for (const int i : m_readySlice)
    {
        Ref& ref = m_frame[i];
        const uint8 team = (uint8)ref.state->team;
        if (isGunType(ref.type) && !ref.state->blueprint && (!ref.onShip || m_shipJoined))
        {
            tasks.push_back({ i, ReadyTask::Gun, 0 });
            continue;
        }
        if (armsGuards(ref.type) && !ref.state->blueprint)
            tasks.push_back({ i, ReadyTask::Armory, 0 });
        if (isCableOrCrossing(ref.type) || ref.state->blueprint)
            continue;
        // A load to send: a producer's needs no search; a storage's needs a hungry consumer on its road (one search per good).
        for (int good = 1; good <= GoodLast && !ref.sendReady; ++good)
            if (bool consumersOnly = false; carrierSendGood(i, good, consumersOnly) && !consumersOnly)
                ref.sendReady = true;
        if (!ref.sendReady)
            for (int good = 1; good <= GoodLast; ++good)
                if (bool consumersOnly = false; carrierSendGood(i, good, consumersOnly))
                    tasks.push_back({ i, ReadyTask::Send, (uint8)good });
        for (int good = 1; good <= GoodLast; ++good)
            if (ref.state->capacity[good] > 0.0f
                && (isHarvestGood(ref.type, good) ? storages[team][good] >= 1
                    : storages[team][good] >= 2 && transportRoleOf(ref.type, good) == ETransportRole::Storage
                        && ref.state->store[good] >= glm::max(m_settings.carrierCartLoad, 1.0f) * 0.2f))
                tasks.push_back({ i, ReadyTask::Cart, (uint8)good });
    }
    runTasks();
    // SERIAL: a send found on any good; the cart of the FIRST good that has a taker (the tasks are in good order).
    for (const ReadyTask& t : tasks)
    {
        Ref& ref = m_frame[t.index];
        if (t.kind == ReadyTask::Send && t.found)
            ref.sendReady = true;
        else if (t.kind == ReadyTask::Cart && t.found && !ref.transportReady)
        {
            ref.transportReady = true;
            ref.transportUrgent = t.urgent;
        }
    }
    // Phase B: build and repair work, only where nothing is to be sent. Repair waits while the team has build work (this
    // cycle so far or the last; this slice's finds merge below).
    tasks.clear();
    for (const int i : m_readySlice)
    {
        const Ref& ref = m_frame[i];
        const uint8 team = (uint8)ref.state->team;
        if (ref.sendReady || isCableOrCrossing(ref.type) || ref.state->blueprint || isGunType(ref.type) || !carrierHoldsStone(i))
            continue;
        if (blueprintWaits[team])
            tasks.push_back({ i, ReadyTask::Build, 2 });
        if (repairWaits[team] && !m_buildFoundCycle[team] && !m_buildFoundLast[team])
            tasks.push_back({ i, ReadyTask::Repair, 2 });
    }
    runTasks();
    // 3. SERIAL: the build and repair finds; the build work found gates the repairs (this cycle and the next).
    for (const ReadyTask& t : tasks)
    {
        Ref& ref = m_frame[t.index];
        if (t.kind == ReadyTask::Build && t.found)
        {
            ref.buildReady = true;
            m_buildFoundCycle[ref.state->team] = true;
        }
        else if (t.kind == ReadyTask::Repair && t.found)
            ref.repairReady = true;
    }
}

void StructureSystem::runReadyTask(ReadyTask& task, oc::vector<glm::vec3>& scratch)
{
    const int i = task.index;
    Ref& ref = m_frame[i];
    const uint8 team = (uint8)ref.state->team;
    switch (task.kind)
    {
    case ReadyTask::Gun: // its alarm, whether it has munitions in reach, whether a crew could come
        if (anyEnemyUnit(ref.entity->pos, m_settings.cannonCallRange, team))
            ref.alarm = glm::max(m_settings.cannonStandDown, c_passSeconds * 1.5f);
        ref.ammoReachable = false;
        if (ref.alarm > 0.0f)
            ref.ammoReachable = ref.state->store[GoodMunitions] + ref.goodsIncoming[GoodMunitions] >= 1.0f || ref.crewFetching > 0
                || crewAmmoSource(i, glm::ivec2(0), team, scratch) >= 0;
        ref.homeReachable = true;
        if (ref.alarm > 0.0f && ref.crew == 0)
            ref.homeReachable = roadSearch(i, glm::ivec2(0), [&](int index)
            {
                const Ref& home = m_frame[index];
                return (home.type == EStructureType::House || home.type == EStructureType::Base) && !home.state->blueprint
                    && home.state->team == team ? 2 : 0;
            }, scratch) >= 0;
        break;
    case ReadyTask::Armory: // its alarm
    {
        glm::vec3 threat;
        if (anyEnemyUnit(ref.entity->pos, m_settings.armoryRange, team, &threat))
        {
            ref.alarm = glm::max(m_settings.armoryStandDown, c_passSeconds * 1.5f);
            ref.threat = threat;
        }
        break;
    }
    case ReadyTask::Send:
        task.found = findRoadTarget(i, i, glm::ivec2(0), task.good, true, CarrierWork_Goods, scratch) >= 0;
        break;
    case ReadyTask::Cart:
        if (const int target = findRoadTarget(i, i, glm::ivec2(0), task.good, false, CarrierWork_Transport, scratch); target >= 0)
        {
            const Ref& to = m_frame[target];
            const float gap = ref.state->store[task.good] / ref.state->capacity[task.good]
                - (to.state->store[task.good] + to.goodsIncoming[task.good]) / glm::max(to.state->capacity[task.good], 1e-3f);
            task.found = true;
            task.urgent = gap >= m_settings.cartUrgentFillGap;
        }
        break;
    case ReadyTask::Build:
        task.found = findRoadTarget(i, i, glm::ivec2(0), 2, false, CarrierWork_Build, scratch) >= 0;
        break;
    case ReadyTask::Repair:
        task.found = findRoadTarget(i, i, glm::ivec2(0), 2, false, CarrierWork_Repair, scratch) >= 0;
        break;
    }
}

void StructureSystem::carrierDispatch()
{
    ProfileScope scope("Carrier dispatch", EProfileCategory::Game);
    bool guardsWanted[GameMaxTeams] = {};
    bool crewsWanted[GameMaxTeams] = {};
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        const Ref& ref = m_frame[i];
        if (ref.state->blueprint || ref.state->team >= GameMaxTeams)
            continue;
        if (isGunType(ref.type) && (!ref.onShip || m_shipJoined))
            crewsWanted[ref.state->team] |= crewWanted(i, (uint8)ref.state->team);
        else if (armsGuards(ref.type))
            guardsWanted[ref.state->team] |= guardWanted(i, (uint8)ref.state->team);
    }

    bool urgent[GameMaxTeams][GameStructureComponent::NumStores] = {};
    bool hungry[GameMaxTeams] = {};
    for (const Ref& ref : m_frame)
        for (const int good : c_urgentGoods)
            if (ref.state->team < GameMaxTeams && urgentNeed(ref, good))
                urgent[ref.state->team][good] = hungry[ref.state->team] = true;
    const auto feedJob = [&](int index, uint8 team)
    {
        const Ref& ref = m_frame[index];
        const GameStructureComponent& s = *ref.state;
        if (s.blueprint || s.team != team || ref.walkers != 0)
            return false;
        for (const int good : c_urgentGoods)
            if (urgent[team][good] && s.capacity[good] > 0.0f && s.store[good] >= 1.0f && transportRoleOf(ref.type, good) != ETransportRole::Consumer)
                return true;
        return false;
    };
    // THE TEAM'S WORKERS (a pool: which house a worker lives in does not matter). Free = workers - jobs; the walkers past
    // it are DISMISSED (the waiting ones first), and below it the open jobs get one.
    constexpr int c_maxSpawnsPerPass = 32;
    int walking[GameMaxTeams] = {};
    for (const Walker& w : m_walkers)
        if (!w.dismissed && w.team < GameMaxTeams)
            ++walking[w.team];
    for (int t = 0; t < GameMaxTeams; ++t)
    {
        int over = walking[t] - glm::max(m_workers[t] - m_jobs[t], 0);
        for (int pass = 0; pass < 2 && over > 0; ++pass)
            for (Walker& w : m_walkers)
                if (over > 0 && w.team == t && !w.dismissed && (pass == 1 || w.state == Walker_Waiting))
                {
                    w.dismissed = true;
                    --walking[t];
                    --over;
                }
    }
    // The open jobs, most urgent first: a load for a hungry house, a gun's crew, a guard, then the cheapest carrier job.
    enum : uint8 { Job_Feed, Job_Crew, Job_Guard, Job_Carry };
    using Candidate = DispatchCandidate;
    oc::vector<Candidate>& candidates = m_dispatchCandidates;
    const auto stillWanted = [&](const Candidate& c, uint8 team)
    {
        switch (c.kind)
        {
        case Job_Feed:  return feedJob(c.index, team);
        case Job_Crew:  return crewWanted(c.index, team);
        case Job_Guard: return guardWanted(c.index, team);
        default:        return carrierJobCost(c.index, team) >= 0.0f;
        }
    };
    oc::vector<glm::vec3> path;
    for (int t = 0; t < GameMaxTeams; ++t)
    {
        int free = glm::max(m_workers[t] - m_jobs[t], 0) - walking[t];
        if (free <= 0)
            continue;
        const uint8 team = (uint8)t;
        candidates.clear();
        for (int i = 0; i < (int)m_frame.size(); ++i)
        {
            const Ref& ref = m_frame[i];
            if (ref.state->team != team || ref.state->blueprint)
                continue;
            if (hungry[team] && feedJob(i, team))
                candidates.push_back({ Job_Feed, 0.0f, i });
            else if (crewsWanted[team] && isGunType(ref.type) && crewWanted(i, team))
                candidates.push_back({ Job_Crew, 0.0f, i });
            else if (guardsWanted[team] && armsGuards(ref.type) && guardWanted(i, team))
                candidates.push_back({ Job_Guard, 0.0f, i });
            else if (const float cost = carrierJobCost(i, team); cost >= 0.0f)
                candidates.push_back({ Job_Carry, cost, i });
        }
        oc::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b)
        {
            return a.kind != b.kind ? a.kind < b.kind : a.cost < b.cost;
        });
        int spawned = 0;
        for (const Candidate& c : candidates)
        {
            if (free <= 0 || spawned >= c_maxSpawnsPerPass)
                break;
            if (!stillWanted(c, team))
                continue;
            // ONE search from the job to the nearest House or Beacon on its road: the workers walk out of it.
            const int home = roadSearch(c.index, glm::ivec2(0), [&](int index)
            {
                const Ref& h = m_frame[index];
                return (h.type == EStructureType::House || h.type == EStructureType::Base) && !h.state->blueprint && h.state->team == team ? 2 : 0;
            }, path);
            if (home < 0 || path.empty())
                continue;
            oc::reverse(path.begin(), path.end());
            // As many as the job still wants (a guard post takes several), on the same path.
            while (free > 0 && spawned < c_maxSpawnsPerPass && stillWanted(c, team))
            {
                Walker w;
                w.path = path;
                w.entity = Globals::world.spawnAssetFile(c_carrierPrefab, Transform(w.path.front()), true);
                if (!w.entity)
                    break;
                Globals::world.addRootEntity(w.entity);
                Ref& job = m_frame[c.index];
                w.homeId = m_frame[home].state->structureId;
                w.team = team;
                w.mage = c.kind == Job_Guard && job.type == EStructureType::MageTower;
                w.jobId = job.state->structureId;
                w.state = c.kind == Job_Guard ? Walker_GuardToArmory : c.kind == Job_Crew ? Walker_CrewToCannon : Walker_ToJob;
                if (c.kind == Job_Guard)
                    ++job.guards;
                else if (c.kind == Job_Crew)
                    ++job.crew;
                else
                {
                    ++job.walkers;
                    ++job.walkersIdle;
                }
                ++m_frame[home].homeWalkers;
                ++m_carrierCount[team];
                --free;
                ++spawned;
                m_walkers.push_back(oc::move(w));
            }
        }
    }
}

StructureSystem::GuardAim StructureSystem::planGuardShot(const Walker& w, const glm::vec3& here, glm::ivec2 hereCell, uint8 team) const
{
    GuardAim shot;
    const glm::vec3 eyes = here + glm::vec3(0.0f, 1.3f, 0.0f);
    const float reach = (w.mage ? m_settings.mageRange : m_settings.guardRange) * watchPostRangeAt(hereCell.x, hereCell.y);
    // The line of fire at REAL HEIGHTS: from a high place (a deck, a tower top, the ship's rail) over the walls under the eyes
    // only (sightClear); from the road, a clear line.
    shot.victim = nearestEnemyUnit(here, reach, team, shot.victimPos, &eyes, &shot.entity, /*overLowWalls*/ guardDeckAt(hereCell.x, hereCell.y));
    if (!shot.victim || w.mage)
        return shot;
    // An arrow: aimed where the victim will be (its flat velocity x the flight), over a wall in the way (the arc's rays).
    shot.aim = shot.victimPos + glm::vec3(0.0f, 0.9f * shot.victim->bodyRadius, 0.0f);
    if (const PhysicsComponent* pc = shot.entity ? getComponent<PhysicsComponent>(shot.entity) : nullptr; pc && pc->body.isValid())
    {
        const glm::vec3 vel = pc->body.getLinearVelocity();
        shot.aim += glm::vec3(vel.x, 0.0f, vel.z) * arrowFlightTime(eyes, shot.victimPos);
    }
    shot.arc = arrowArc(eyes, shot.aim);
    return shot;
}

bool StructureSystem::walkerStep(const Walker& w, const glm::vec3& here, float distance, glm::vec3& outPos, glm::vec3& outDir)
{
    return GameWalkerComponent::walkLeg(w.path.data(), (uint32)w.path.size(), here, distance, outPos, outDir);
}

// Arrow arc height at the middle: the lowest of a few whose path is clear of static geometry; the steepest if none.
float StructureSystem::arrowArc(const glm::vec3& from, const glm::vec3& to) const
{
    static constexpr float c_arcs[] = { 0.06f, 0.15f, 0.25f, 0.4f, 0.6f };
    constexpr int c_steps = 8;
    const uint64 mask = PhysicsLayers::bit("Default") | PhysicsLayers::bit("Gate") | PhysicsLayers::bit("Terrain");
    const glm::vec3 span = to - from;
    const float length = glm::length(span);
    for (const float share : c_arcs)
    {
        const float arc = share * length;
        const auto at = [&](float t) { return from + span * t + glm::vec3(0.0f, 4.0f * arc * t * (1.0f - t), 0.0f); };
        bool blocked = false;
        glm::vec3 prev = from;
        for (int s = 1; s <= c_steps && !blocked; ++s)
        {
            const glm::vec3 next = at(0.9f * (float)s / (float)c_steps);
            blocked = Globals::physics.castRayClosest(prev, next - prev, mask, nullptr, true).hit;
            prev = next;
        }
        if (!blocked)
            return arc;
    }
    return c_arcs[oc::size(c_arcs) - 1] * length;
}

// Arrows in flight land when their flight time is over; a victim that died or was removed meanwhile is skipped.
void StructureSystem::tickArrowHits(float deltaSec)
{
    for (ArrowHit& hit : m_arrowHits)
    {
        hit.timeLeft -= deltaSec;
        if (hit.timeLeft > 0.0f)
            continue;
        if (GameUnitComponent* unit = hit.victim ? getComponent<GameUnitComponent>(hit.victim.get()) : nullptr; unit && unit->alive())
            unit->damage(hit.damage);
    }
    oc::erase_if(m_arrowHits, [](const ArrowHit& hit) { return hit.timeLeft <= 0.0f; });
}

void StructureSystem::tickCarriers(float deltaSec)
{
    tickArrowHits(deltaSec);
    if (!m_settings.carriers && m_walkers.empty())
        return;
    ProfileScope scope("Carriers", EProfileCategory::Game);
    ++m_carrierTick;
    const auto removeWalker = [&](size_t k)
    {
        if (m_walkers[k].entity)
            Globals::world.removeRootEntity(m_walkers[k].entity.get());
        if (k + 1 != m_walkers.size())
            m_walkers[k] = oc::move(m_walkers.back());
        m_walkers.pop_back();
    };

    for (Ref& ref : m_frame)
    {
        ref.walkers = ref.walkersIdle = ref.waitRank = ref.homeWalkers = ref.guards = 0;
        ref.crew = ref.crewAtGun = ref.crewFetching = 0;
        ref.alarm = glm::max(ref.alarm - deltaSec, 0.0f);
        ref.guardHold = ref.alarm > 0.0f ? glm::max(ref.guardHold - deltaSec, 0.0f) : 0.0f;
        ref.buildIncoming = 0.0f;
        for (float& incoming : ref.goodsIncoming)
            incoming = 0.0f;
    }
    for (int& count : m_carrierCount)
        count = 0;
    for (size_t k = 0; k < m_walkers.size(); ++k)
    {
        Walker& w = m_walkers[k];
        const int home = structureIndexById(w.homeId);
        if (home < 0 || !m_settings.carriers)
        {
            removeWalker(k--);
            continue;
        }
        ++m_frame[home].homeWalkers;
        if (m_frame[home].state->team < GameMaxTeams)
            ++m_carrierCount[m_frame[home].state->team];
        if (const int job = w.state != Walker_Home ? structureIndexById(w.jobId) : -1; job >= 0)
        {
            if (isGuardState(w.state))
                ++m_frame[job].guards;
            else if (isCrewState(w.state))
            {
                ++m_frame[job].crew;
                m_frame[job].crewAtGun += w.state == Walker_Crewing ? 1 : 0;
                m_frame[job].crewFetching += w.state == Walker_CrewFetch || w.state == Walker_CrewBring ? 1 : 0;
                if (w.state == Walker_CrewBring)
                    m_frame[job].goodsIncoming[GoodMunitions] += w.load;
            }
            else
            {
                ++m_frame[job].walkers;
                if (w.state == Walker_ToJob || w.state == Walker_Waiting)
                    ++m_frame[job].walkersIdle;
            }
        }
        if (w.state == Walker_Delivering || w.state == Walker_Working)
            if (const int target = structureIndexById(w.targetId); target >= 0)
            {
                if (w.work == CarrierWork_Build || w.work == CarrierWork_Repair)
                    m_frame[target].buildIncoming += w.load;
                else
                    m_frame[target].goodsIncoming[w.good] += w.load;
            }
    }
    if (!m_settings.carriers)
        return;
    carrierReadySlice(deltaSec);
    m_carrierPassTimer -= deltaSec;
    if (m_carrierPassTimer <= 0.0f)
    {
        m_carrierPassTimer = c_passSeconds;
        carrierDispatch();
    }
    bool guardsWanted[GameMaxTeams] = {};
    bool crewsWanted[GameMaxTeams] = {};
    bool buildWaits[GameMaxTeams] = {};
    bool repairWaits[GameMaxTeams] = {};
    int jobsOpen[GameMaxTeams] = {};
    int urgentJobsOpen[GameMaxTeams] = {};
    int storages[GameMaxTeams][GameStructureComponent::NumStores] = {};
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        const Ref& ref = m_frame[i];
        const uint32 team = ref.state->team;
        if (team >= GameMaxTeams)
            continue;
        if (armsGuards(ref.type))
            guardsWanted[team] |= guardWanted(i, (uint8)team);
        else if (isGunType(ref.type))
            crewsWanted[team] |= crewWanted(i, (uint8)team);
        buildWaits[team] |= blueprintNeed(ref) > 0.01f;
        repairWaits[team] |= repairNeed(ref) > 0.25f;
        if (const float cost = carrierJobCost(i, (uint8)team); cost >= 0.0f)
        {
            ++jobsOpen[team];
            urgentJobsOpen[team] += cost == 0.0f ? 1 : 0;
        }
        if (!ref.state->blueprint)
            for (int good = 1; good <= GoodLast; ++good)
                storages[team][good] += ref.state->capacity[good] > 0.0f && transportRoleOf(ref.type, good) == ETransportRole::Storage ? 1 : 0;
    }

    bool urgent[GameMaxTeams][GameStructureComponent::NumStores] = {};
    for (const Ref& ref : m_frame)
        for (const int good : c_urgentGoods)
            if (ref.state->team < GameMaxTeams && urgentNeed(ref, good))
                urgent[ref.state->team][good] = true;
    const auto holdsUrgent = [&](const Ref& ref, uint8 team, int good)
    {
        return urgent[team][good] && ref.state->capacity[good] > 0.0f && ref.state->store[good] >= 1.0f
            && transportRoleOf(ref.type, good) != ETransportRole::Consumer;
    };

    const float loadSize = glm::max(m_settings.carrierLoad, 1.0f);
    const float speed = glm::max(m_settings.carrierSpeed, 0.1f);
    // THE GUARD SHOTS (parallel): every guard due to shoot this tick plans its shot (the target search's sight rays, the
    // arrow's arc rays); the serial loop's guarding branch takes it. (The walking is the walker component's: the entity pass.)
    Globals::jobSystem.parallelFor(0u, (uint32)m_walkers.size(), 32u, JobProfile{ "Guard shot plans", EProfileCategory::Game },
        [&](uint32 begin, uint32 end)
    {
        for (uint32 k = begin; k < end; ++k)
        {
            Walker& w = m_walkers[k];
            w.shotPlanned = false;
            // A guard due to shoot this tick: its shot (the target search's sight rays, the arrow's arc rays).
            if (w.state == Walker_Guarding && !w.dismissed && w.wait - deltaSec <= 0.0f && w.entity)
            {
                const int job = structureIndexById(w.jobId);
                const int home = structureIndexById(w.homeId); // (the serial loop's team: its home's)
                if (job >= 0 && home >= 0 && m_frame[job].alarm > 0.0f)
                {
                    const glm::vec3 here = w.entity->pos;
                    const glm::ivec2 hereCell = w.path.empty() ? cellOf(here) : cellOf(w.path.back());
                    w.plannedShot = planGuardShot(w, here, hereCell, (uint8)m_frame[home].state->team);
                    w.shotPlanned = true;
                }
            }
        }
    });
    for (size_t k = 0; k < m_walkers.size(); ++k)
    {
        Walker& w = m_walkers[k];
        const int home = structureIndexById(w.homeId);
        const uint8 team = (uint8)m_frame[home].state->team;
        const glm::vec3 here = w.entity ? w.entity->pos : (w.path.empty() ? glm::vec3(0.0f) : w.path.back());
        glm::ivec2 hereCell = w.path.empty() ? cellOf(here) : cellOf(w.path.back());
        int job = w.state != Walker_Home ? structureIndexById(w.jobId) : -1;
        if (job >= 0 && m_frame[job].state->blueprint)
            job = -1;

        const auto leaveJob = [&]
        {
            if (job >= 0)
            {
                Ref& old = m_frame[job];
                if (isGuardState(w.state))
                    old.guards -= old.guards > 0 ? 1 : 0;
                else if (isCrewState(w.state))
                {
                    old.crew -= old.crew > 0 ? 1 : 0;
                    if (w.state == Walker_Crewing)
                        old.crewAtGun -= old.crewAtGun > 0 ? 1 : 0;
                    if (w.state == Walker_CrewFetch || w.state == Walker_CrewBring)
                        old.crewFetching -= old.crewFetching > 0 ? 1 : 0;
                    w.load = 0.0f;
                }
                else if (old.walkers > 0)
                    --old.walkers;
                if ((w.state == Walker_ToJob || w.state == Walker_Waiting) && old.walkersIdle > 0)
                    --old.walkersIdle;
            }
            job = -1;
            w.jobId = 0;
        };
        const auto takeJob = [&](int found, oc::vector<glm::vec3>& path)
        {
            leaveJob();
            job = found;
            w.jobId = m_frame[found].state->structureId;
            ++m_frame[found].walkers;
            ++m_frame[found].walkersIdle;
            w.path = oc::move(path);
            w.along = 0.0f;
            w.load = 0.0f;
            w.work = CarrierWork_Goods;
            w.state = Walker_ToJob;
        };
        const auto otherJobsOpen = [&](bool urgentOnly)
        {
            int open = urgentOnly ? urgentJobsOpen[team] : jobsOpen[team];
            if (job >= 0)
                if (const float own = carrierJobCost(job, team); urgentOnly ? own == 0.0f : own >= 0.0f)
                    --open;
            return open > 0;
        };
        const auto seekJob = [&](bool urgentOnly)
        {
            if (!otherJobsOpen(urgentOnly))
                return false;
            oc::vector<glm::vec3> path;
            const int found = roadSearchBest(-1, hereCell, [&](int index, int steps) -> float
            {
                if (index == job)
                    return -1.0f;
                const float cost = carrierJobCost(index, team);
                return cost < 0.0f || (urgentOnly && cost > 0.0f) ? -1.0f : (float)steps + cost;
            }, path);
            if (found < 0 || path.empty())
                return false;
            takeJob(found, path);
            return true;
        };
        const auto pickNext = [&]
        {
            if (w.dismissed || job < 0 || w.load > 0.01f || !otherJobsOpen(false))
                return false;
            const Ref& own = m_frame[job];
            const float ownCost = own.sendReady || own.transportReady ? 0.0f : c_minorJobCells;
            oc::vector<glm::vec3> path;
            const int found = roadSearchBest(-1, hereCell, [&](int index, int steps) -> float
            {
                if (index == job)
                    return (float)steps + ownCost;
                const float cost = carrierJobCost(index, team);
                return cost < 0.0f ? -1.0f : (float)steps + cost;
            }, path);
            if (found < 0 || found == job || path.empty())
                return false;
            takeJob(found, path);
            return true;
        };
        const auto goHome = [&]
        {
            leaveJob();
            oc::vector<glm::vec3> path;
            if (roadSearch(-1, hereCell, [&](int index) { return index == home ? 2 : 0; }, path) < 0 || path.empty())
                return false;
            w.path = oc::move(path);
            w.along = 0.0f;
            w.state = Walker_Home;
            return true;
        };
        const auto seekArmory = [&]
        {
            oc::vector<glm::vec3> path;
            const int found = roadSearch(-1, hereCell, [&](int index) { return guardWanted(index, team) ? 2 : 0; }, path);
            if (found < 0 || path.empty())
                return false;
            leaveJob();
            job = found;
            w.jobId = m_frame[found].state->structureId;
            w.mage = m_frame[found].type == EStructureType::MageTower;
            ++m_frame[found].guards;
            w.path = oc::move(path);
            w.along = 0.0f;
            w.state = Walker_GuardToArmory;
            return true;
        };
        const auto seekCannon = [&]
        {
            oc::vector<glm::vec3> path;
            const int found = roadSearch(-1, hereCell, [&](int index) { return crewWanted(index, team) ? 2 : 0; }, path);
            if (found < 0 || path.empty())
                return false;
            leaveJob();
            job = found;
            w.jobId = m_frame[found].state->structureId;
            ++m_frame[found].crew;
            w.load = 0.0f;
            w.work = CarrierWork_Goods;
            w.path = oc::move(path);
            w.along = 0.0f;
            w.state = Walker_CrewToCannon;
            return true;
        };
        // Walk back to the gun as `state` (CrewToCannon empty, CrewBring loaded).
        const auto toGun = [&](uint8 state)
        {
            oc::vector<glm::vec3> path;
            if (job < 0 || roadSearch(-1, hereCell, [&](int index) { return index == job ? 2 : 0; }, path) < 0 || path.empty())
                return false;
            w.path = oc::move(path);
            w.along = 0.0f;
            w.state = state;
            return true;
        };

        {
            const bool standing = w.state == Walker_Waiting || w.state == Walker_Working || w.state == Walker_Guarding || w.state == Walker_Crewing;
            const glm::ivec2 at = standing ? hereCell : cellOf(here);
            float roadY = 0.0f;
            const bool onPost = (w.state == Walker_GuardToPost || w.state == Walker_Guarding) && watchPostAt(at.x, at.y);
            if (!onPost && !roadAt(at.x, at.y, roadY))
            {
                bool found = false;
                for (const glm::ivec2& n : c_neighbours)
                    if (!found && roadAt(at.x + n.x, at.y + n.y, roadY))
                    {
                        hereCell = at + n;
                        found = true;
                    }
                if (!found)
                {
                    removeWalker(k--);
                    continue;
                }
                const glm::vec3 nextTo(((float)hereCell.x + 0.5f) * GridCellSize, roadY + c_walkHeight, ((float)hereCell.y + 0.5f) * GridCellSize);
                if (standing)
                {
                    w.path.assign(1, nextTo);
                    if (w.entity)
                        w.entity->pos = nextTo;
                }
                else
                {
                    const int dest = w.state == Walker_Delivering || w.state == Walker_CrewFetch ? structureIndexById(w.targetId)
                        : w.state == Walker_Home ? home : job;
                    oc::vector<glm::vec3> path;
                    const bool way = w.state == Walker_GuardToPost ? job >= 0 && guardPost(hereCell, job, k, path)
                        : dest >= 0 && roadSearch(-1, hereCell, [&](int index) { return index == dest ? 2 : 0; }, path) >= 0;
                    if (w.entity) // the next tick must find it on a road
                        w.entity->pos = nextTo;
                    if (way && !path.empty())
                    {
                        w.path = oc::move(path);
                        w.along = 0.0f;
                    }
                    else
                    {
                        if (w.state == Walker_Home || !goHome())
                            removeWalker(k--);
                        continue;
                    }
                }
            }
        }

        if (w.state == Walker_Guarding)
        {
            if (job < 0 || m_frame[job].alarm <= 0.0f || w.dismissed)
            {
                setGuardLook(w, false);
                w.mage = false;
                if (!((!w.dismissed && seekJob(false)) || goHome()))
                    removeWalker(k--);
                continue;
            }
            w.wait -= deltaSec;
            if (w.wait > 0.0f)
                continue;
            w.wait = glm::max(w.mage ? m_settings.mageFireInterval : m_settings.guardInterval, 0.1f);
            // The shot: the parallel pre-pass's, else planned here.
            const GuardAim shot = w.shotPlanned ? w.plannedShot : planGuardShot(w, here, hereCell, team);
            w.shotPlanned = false;
            const glm::vec3 eyes = here + glm::vec3(0.0f, 1.3f, 0.0f);
            const glm::vec3 victimPos = shot.victimPos;
            Entity* victimEntity = shot.entity;
            if (GameUnitComponent* victim = shot.victim)
            {
                const glm::vec3 d = victimPos - here;
                if (w.mage)
                {
                    const glm::vec3 staff = here + glm::vec3(0.0f, 1.4f, 0.0f);
                    const glm::vec3 target = victimPos + glm::vec3(0.0f, 0.9f * victim->bodyRadius, 0.0f);
                    const glm::vec2 flat(target.x - staff.x, target.z - staff.z);
                    const float dist = glm::length(flat), rise = target.y - staff.y;
                    const float gravity = glm::max(-Globals::settings.physics.gravity.y, 0.1f);
                    const float time = glm::max(glm::max(dist / glm::max(m_settings.mageShotSpeed, 1.0f), 0.5f),
                        std::sqrt(glm::max(2.0f * (dist - rise) / gravity, 0.0f)));
                    const glm::vec2 horizontal = flat / time;
                    const float vertical = (rise + 0.5f * gravity * time * time) / time;
                    m_cannonShots.push_back({ staff, glm::vec3(horizontal.x, vertical, horizontal.y), team, EShotKind::Fireball });
                }
                else
                {
                    const glm::vec3 aim = shot.aim;
                    const float arc = shot.arc;
                    m_arrowHits.push_back({ EntityPtr(victimEntity), m_settings.guardDamage, arrowFlightTime(eyes, aim, arc) });
                    const auto unit01 = [](uint32 h)
                    {
                        h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
                        return (float)(h & 0xFFFFu) / 65535.0f;
                    };
                    const uint32 seed = ++m_guardShotSeed * 3u;
                    const float spread = glm::max(victim->bodyRadius, 0.2f);
                    const float angle = unit01(seed) * glm::two_pi<float>(), radius = std::sqrt(unit01(seed + 1u)) * 0.7f * spread;
                    const glm::vec3 look = aim + glm::vec3(std::cos(angle) * radius, (unit01(seed + 2u) - 0.5f) * spread, std::sin(angle) * radius);
                    m_guardShots.push_back({ eyes, look, arc });
                }
                if (w.entity && d.x * d.x + d.z * d.z > 1e-6f)
                    w.entity->rot = glm::angleAxis(std::atan2(-d.x, -d.z), glm::vec3(0.0f, 1.0f, 0.0f));
                w.idle = 0.0f;
                w.noTarget = 0.0f;
                continue;
            }
            w.idle += w.wait;
            w.noTarget += w.wait;
            if (m_settings.guardGiveUp > 0.0f && w.noTarget >= m_settings.guardGiveUp)
            {
                m_frame[job].guardHold = glm::max(m_settings.armoryRecallWait, 0.0f);
                w.noTarget = 0.0f;
                setGuardLook(w, false);
                w.mage = false;
                if (!(seekJob(false) || goHome()))
                    removeWalker(k--);
                continue;
            }
            if (w.idle >= c_guardRepost)
            {
                w.idle = 0.0f;
                oc::vector<glm::vec3> path;
                if (guardPost(hereCell, job, k, path) && path.size() > 1)
                {
                    w.path = oc::move(path);
                    w.along = 0.0f;
                    w.state = Walker_GuardToPost;
                }
            }
            continue;
        }

        if (w.state == Walker_Crewing)
        {
            if (job < 0 || m_frame[job].alarm <= 0.0f || !m_frame[job].ammoReachable || w.dismissed)
            {
                if (!((!w.dismissed && seekJob(false)) || goHome()))
                    removeWalker(k--);
                continue;
            }
            Ref& gun = m_frame[job];
            const int rank = gun.waitRank++;
            if (w.entity)
            {
                const glm::vec3 side = gun.entity->rot * glm::vec3(1.0f, 0.0f, 0.0f);
                const glm::vec3 back = gun.entity->rot * glm::vec3(0.0f, 0.0f, 1.0f);
                const float across = (rank & 1) ? -1.05f : 1.05f, behind = 0.35f + 0.7f * (float)(rank / 2);
                const glm::vec3 stand = gun.entity->pos - glm::vec3(0.0f, spawnHeightOf(gun.type) - c_walkHeight, 0.0f);
                w.entity->pos = stand + glm::vec3(side.x, 0.0f, side.z) * across + glm::vec3(back.x, 0.0f, back.z) * behind;
                w.entity->rot = gun.entity->rot;
                if (const SceneComponent* scene = getComponent<SceneComponent>(w.entity.get()))
                    for (size_t c = 1; c < scene->children.size(); ++c)
                        scene->children[c]->setEnabled(false);
            }
            w.wait -= deltaSec;
            if (w.wait > 0.0f)
                continue;
            w.wait = 0.5f;
            const GameStructureComponent& g = *gun.state;
            const float held = g.store[GoodMunitions] + gun.goodsIncoming[GoodMunitions];
            if (gun.crewFetching > 0 || held > g.capacity[GoodMunitions] - 1.0f || (gun.crewAtGun < 2 && g.store[GoodMunitions] >= 1.0f))
                continue;
            oc::vector<glm::vec3> path;
            if (const int source = crewAmmoSource(-1, hereCell, team, path); source >= 0 && !path.empty())
            {
                gun.crewAtGun -= gun.crewAtGun > 0 ? 1 : 0;
                ++gun.crewFetching;
                w.targetId = m_frame[source].state->structureId;
                w.path = oc::move(path);
                w.along = 0.0f;
                w.state = Walker_CrewFetch;
            }
            continue;
        }

        if (w.state == Walker_Waiting)
        {
            if (w.dismissed || job < 0)
            {
                if (!((!w.dismissed && seekJob(false)) || goHome()))
                    removeWalker(k--);
                continue;
            }
            Ref& jobRef = m_frame[job];
            const int rank = jobRef.waitRank++;
            if (w.entity)
            {
                w.entity->pos = w.path.back() + glm::vec3((float)(rank % 3) * 0.45f, 0.0f, (float)(rank / 3 % 3) * 0.45f);
                if (const SceneComponent* scene = getComponent<SceneComponent>(w.entity.get()))
                    for (size_t c = 1; c < scene->children.size(); ++c)
                        scene->children[c]->setEnabled(false);
            }
            w.idle += deltaSec;
            w.wait -= deltaSec;
            if (w.wait > 0.0f)
                continue;
            w.wait = c_retrySeconds;
            if (home >= 0 && houseHungry(m_frame[home]) && jobRef.state->capacity[GoodFood] > 0.0f && jobRef.state->store[GoodFood] >= 1.0f
                && transportRoleOf(jobRef.type, GoodFood) != ETransportRole::Consumer)
            {
                oc::vector<glm::vec3> path;
                Ref& to = m_frame[home];
                const float room = glm::floor(to.state->capacity[GoodFood] - to.state->store[GoodFood] - to.goodsIncoming[GoodFood] + 1e-3f);
                const float load = glm::min(glm::min(glm::max(m_settings.carrierLoad, 1.0f), glm::floor(jobRef.state->store[GoodFood])), room);
                if (load >= 1.0f && roadSearch(-1, hereCell, [&](int index) { return index == home ? 2 : 0; }, path) >= 0 && !path.empty())
                {
                    w.load = load;
                    jobRef.state->store[GoodFood] -= load;
                    to.goodsIncoming[GoodFood] += load;
                    w.good = (uint8)GoodFood;
                    w.work = CarrierWork_Goods;
                    w.targetId = to.state->structureId;
                    w.path = oc::move(path);
                    w.along = 0.0f;
                    w.idle = 0.0f;
                    w.state = Walker_Delivering;
                    if (jobRef.walkersIdle > 0)
                        --jobRef.walkersIdle;
                    continue;
                }
            }
            bool feeds = false;
            for (const int good : c_urgentGoods)
                feeds = feeds || (rank == 0 && holdsUrgent(jobRef, team, good));
            if (!feeds && crewsWanted[team] && seekCannon())
                continue;
            if (!feeds && guardsWanted[team] && seekArmory())
                continue;
            if (rank == 0)
            {
                GameStructureComponent& s = *jobRef.state;
                const auto tryCart = [&]
                {
                    for (int good = 1; good <= GoodLast && w.state == Walker_Waiting; ++good)
                    {
                        if (s.capacity[good] <= 0.0f
                            || (isHarvestGood(jobRef.type, good) ? storages[team][good] < 1
                                : storages[team][good] < 2 || transportRoleOf(jobRef.type, good) != ETransportRole::Storage
                                    || s.store[good] < glm::max(m_settings.carrierCartLoad, 1.0f) * 0.2f))
                            continue;
                        oc::vector<glm::vec3> path;
                        const int target = findRoadTarget(job, -1, hereCell, good, false, CarrierWork_Transport, path);
                        if (target < 0 || path.empty())
                            continue;
                        w.load = transportAmount(job, target, good);
                        s.store[good] -= w.load;
                        m_frame[target].goodsIncoming[good] += w.load;
                        w.good = (uint8)good;
                        w.work = CarrierWork_Transport;
                        w.targetId = m_frame[target].state->structureId;
                        w.path = oc::move(path);
                        w.along = 0.0f;
                        w.idle = 0.0f;
                        w.state = Walker_Delivering;
                        if (jobRef.walkersIdle > 0)
                            --jobRef.walkersIdle;
                    }
                };
                const auto tryLoad = [&](int good, bool consumersOnly, int searchWork)
                {
                    oc::vector<glm::vec3> path;
                    const int target = findRoadTarget(job, -1, hereCell, good, consumersOnly, searchWork, path);
                    if (target < 0 || path.empty())
                        return;
                    const Ref& to = m_frame[target];
                    w.load = glm::min(glm::min(loadSize, s.store[good]), to.state->capacity[good]);
                    if (good == GoodMunitions || good == GoodFood)
                        w.load = glm::min(w.load, glm::floor(to.state->capacity[good] - to.state->store[good] - to.goodsIncoming[good] + 1e-3f));
                    s.store[good] -= w.load;
                    m_frame[target].goodsIncoming[good] += w.load;
                    w.good = (uint8)good;
                    w.work = CarrierWork_Goods;
                    w.targetId = m_frame[target].state->structureId;
                    w.path = oc::move(path);
                    w.along = 0.0f;
                    w.idle = 0.0f;
                    w.state = Walker_Delivering;
                    if (jobRef.walkersIdle > 0)
                        --jobRef.walkersIdle;
                };
                for (const int good : c_urgentGoods)
                    if (w.state == Walker_Waiting && holdsUrgent(jobRef, team, good))
                        tryLoad(good, true, CarrierWork_Feed);
                if (jobRef.transportUrgent && w.state == Walker_Waiting)
                    tryCart();
                for (int good = 1; good <= GoodLast && w.state == Walker_Waiting; ++good)
                {
                    bool consumersOnly = false;
                    if (carrierSendGood(job, good, consumersOnly))
                        tryLoad(good, consumersOnly, CarrierWork_Goods);
                }
                if (!jobRef.transportUrgent)
                    tryCart();
                for (const uint8 work : { (uint8)CarrierWork_Build, (uint8)CarrierWork_Repair })
                {
                    if (w.state != Walker_Waiting || !carrierHoldsStone(job))
                        break;
                    if (!(work == CarrierWork_Build ? buildWaits[team] : repairWaits[team]))
                        continue;
                    oc::vector<glm::vec3> path;
                    const int target = findRoadTarget(job, -1, hereCell, 2, false, work, path);
                    if (target >= 0 && !path.empty())
                    {
                        w.load = glm::min(loadSize, s.store[2]);
                        s.store[2] -= w.load;
                        m_frame[target].buildIncoming += w.load;
                        w.good = 2;
                        w.work = work;
                        w.targetId = m_frame[target].state->structureId;
                        w.path = oc::move(path);
                        w.along = 0.0f;
                        w.idle = 0.0f;
                        w.state = Walker_Delivering;
                        if (jobRef.walkersIdle > 0)
                            --jobRef.walkersIdle;
                    }
                }
                if (w.state != Walker_Waiting)
                    continue;
            }
            bool producer = false;
            for (int good = 1; good <= GoodLast; ++good)
                producer = producer || (jobRef.state->capacity[good] > 0.0f && transportRoleOf(jobRef.type, good) == ETransportRole::Producer);
            if (rank > 0 ? seekJob(false) : (w.idle > c_idleLeave && seekJob(/*urgentOnly*/ producer)))
                continue;
            if (w.idle > c_idleHome && (rank > 0 || !producer) && !goHome())
                removeWalker(k--);
            continue;
        }

        const auto afterWork = [&]
        {
            oc::vector<glm::vec3> path;
            if (w.load > 0.01f && (w.work == CarrierWork_Build ? buildWaits[team] : repairWaits[team]))
                if (const int next = findRoadTarget(home, -1, hereCell, 2, false, w.work, path); next >= 0 && !path.empty())
                {
                    m_frame[next].buildIncoming += w.load;
                    w.targetId = m_frame[next].state->structureId;
                    w.path = oc::move(path);
                    w.along = 0.0f;
                    w.state = Walker_Delivering;
                    return;
                }
            if (pickNext())
                return;
            path.clear();
            if (job >= 0 && roadSearch(-1, hereCell, [&](int index) { return index == job ? 2 : 0; }, path) >= 0 && !path.empty())
                w.path = oc::move(path);
            else
                oc::reverse(w.path.begin(), w.path.end());
            w.along = 0.0f;
            w.state = Walker_Returning;
        };

        if (w.state == Walker_Working)
        {
            const float rate = glm::max(m_settings.carrierBuildRate, 0.01f);
            const float repairCap = m_settings.constructorRepairRate * rate / glm::max(m_settings.constructorBuildRate, 0.01f);
            float spent = 0.0f;
            if (const int target = structureIndexById(w.targetId); target >= 0 && w.load > 0.01f)
                spent = investMaterials(m_frame[target], glm::min(w.load, rate * deltaSec), repairCap * deltaSec);
            w.load -= spent;
            if (spent <= 0.0f || w.load <= 0.01f)
                afterWork();
            continue;
        }

        // THE STEP is the walker component's (GameWalkerComponent, the parallel entity pass): last pass's step is taken while
        // the leg is unchanged (`along` as handed), then the leg is handed for this pass. Arriving is so seen a tick later.
        // A walker without the component walks here.
        bool arrived = false;
        if (GameWalkerComponent* walker = w.entity ? getComponent<GameWalkerComponent>(w.entity.get()) : nullptr)
        {
            float along = 0.0f;
            bool reached = false;
            if (walker->takeStep(w.along, along, reached))
            {
                w.along = along;
                arrived = reached;
            }
            if (!arrived)
                walker->handLeg(w.path.data(), (uint32)w.path.size(), w.along, speed);
        }
        else
        {
            glm::vec3 pos, dir;
            arrived = walkerStep(w, here, w.along + speed * deltaSec, pos, dir);
            w.along += speed * deltaSec;
        }
        if (w.entity)
        {
            if (const SceneComponent* scene = w.guard ? nullptr : getComponent<SceneComponent>(w.entity.get()))
            {
                constexpr size_t c_ammoChild = 7;
                const bool cart = w.work == CarrierWork_Transport;
                const bool ammo = w.good == GoodMunitions;
                for (size_t c = 1; c < scene->children.size(); ++c)
                    scene->children[c]->setEnabled(c == c_ammoChild ? !cart && ammo && w.load > 0.0f
                        : c == 1 ? !cart && !ammo && w.load > 0.0f : cart && (c > 2 || w.load > 0.0f));
            }
        }
        if (!arrived)
            continue;

        switch (w.state)
        {
        case Walker_ToJob:
            w.state = Walker_Waiting;
            w.wait = 0.0f;
            w.idle = 0.0f;
            break;
        case Walker_Delivering:
        {
            if (w.work == CarrierWork_Build || w.work == CarrierWork_Repair)
            {
                w.state = Walker_Working;
                break;
            }
            if (const int target = structureIndexById(w.targetId); target >= 0)
            {
                if (m_frame[target].state->blueprint)
                {
                    // Rubble now: nothing is unloaded, the load goes back.
                }
                else
                {
                    GameStructureComponent& t = *m_frame[target].state;
                    const float give = glm::clamp(t.capacity[w.good] - t.store[w.good], 0.0f, w.load);
                    t.store[w.good] += give;
                    w.load -= give;
                }
            }
            if (pickNext())
                break;
            oc::reverse(w.path.begin(), w.path.end());
            w.along = 0.0f;
            w.state = Walker_Returning;
            break;
        }
        case Walker_Returning:
            if (job >= 0)
            {
                GameStructureComponent& s = *m_frame[job].state;
                s.store[w.good] = glm::min(s.store[w.good] + w.load, glm::max(s.capacity[w.good], s.store[w.good]));
                ++m_frame[job].walkersIdle;
            }
            w.load = 0.0f;
            w.work = CarrierWork_Goods;
            w.state = Walker_Waiting;
            w.wait = 0.0f;
            w.idle = 0.0f;
            break;
        case Walker_GuardToArmory:
        {
            setGuardLook(w, true);
            w.noTarget = 0.0f;
            oc::vector<glm::vec3> path;
            if (job >= 0 && guardPost(hereCell, job, k, path) && path.size() > 1)
            {
                w.path = oc::move(path);
                w.along = 0.0f;
                w.state = Walker_GuardToPost;
            }
            else
                w.state = Walker_Guarding;
            w.wait = 0.0f;
            w.idle = 0.0f;
            break;
        }
        case Walker_GuardToPost:
            w.state = Walker_Guarding;
            w.wait = 0.0f;
            w.idle = 0.0f;
            break;
        case Walker_CrewToCannon:
            w.wait = 0.0f;
            if (job >= 0)
                w.state = Walker_Crewing;
            else if (!goHome())
                removeWalker(k--);
            break;
        case Walker_CrewFetch:
        {
            const int source = structureIndexById(w.targetId);
            if (job >= 0 && source >= 0 && !m_frame[source].state->blueprint)
            {
                GameStructureComponent& s = *m_frame[source].state;
                const GameStructureComponent& g = *m_frame[job].state;
                const float room = glm::floor(g.capacity[GoodMunitions] - g.store[GoodMunitions] - m_frame[job].goodsIncoming[GoodMunitions] + 1e-3f);
                w.load = glm::max(glm::min(glm::min(loadSize, glm::floor(s.store[GoodMunitions] + 1e-3f)), room), 0.0f);
                s.store[GoodMunitions] -= w.load;
                w.good = GoodMunitions;
                w.work = CarrierWork_Goods;
            }
            if (!toGun(w.load > 0.0f ? Walker_CrewBring : Walker_CrewToCannon))
            {
                if (job >= 0 && source >= 0)
                    m_frame[source].state->store[GoodMunitions] += w.load;
                w.load = 0.0f;
                if (!goHome())
                    removeWalker(k--);
            }
            break;
        }
        case Walker_CrewBring:
            if (job >= 0)
            {
                GameStructureComponent& g = *m_frame[job].state;
                g.store[GoodMunitions] = glm::min(g.store[GoodMunitions] + w.load, g.capacity[GoodMunitions]);
                w.load = 0.0f;
                w.state = Walker_Crewing;
                w.wait = 0.0f;
            }
            else if (w.load = 0.0f; !goHome())
                removeWalker(k--);
            break;
        default:
            removeWalker(k--);
            break;
        }
    }
}
