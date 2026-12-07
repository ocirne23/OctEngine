module Game;

import Core;
import Core.glm;
import Core.Transform;
import Entity;
import Physics;
import RendererVK; // the walkers' tracks in the snow
import Spatial;
import :Structures;

// THE CARRIERS (see Structures.ixx): wood (store 1) and stone (store 2) move by WALKERS on the road, not as cells on
// the cables. Authority only: the stores they change mirror to clients through GSt like every store; the walker
// entities are local visuals of the authority.

namespace
{
    constexpr int c_maxRoadCells = 4096;      // the search stops there: a road network larger than this is not walked
    constexpr float c_walkHeight = 0.1f;      // the walker's feet over the road segment's origin
    constexpr float c_retrySeconds = 0.5f;    // a waiting walker looks for a load (and for other work) this often
    constexpr float c_passSeconds = 1.0f;     // the house pass
    constexpr float c_idleLeave = 3.0f;       // the one walker of a job with nothing to carry may take other work elsewhere
    constexpr float c_minorJobCells = 12.0f;  // the job pick: road cells a minor job (build, repair, a producer's first walker) costs over a load
    constexpr float c_idleHome = 20.0f;       // a walker with nothing to do for this long goes home (not a producer's own one)
    constexpr const char* c_carrierPrefab = "Entities/Game/carrier.pre";
    constexpr glm::ivec2 c_neighbours[4] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };

    enum EWalkerState : uint8
    {
        Walker_ToJob,      // walking to its job's pickup, empty
        Walker_Waiting,    // at the pickup
        Walker_Delivering, // loaded, walking to the target
        Walker_Returning,  // walking back to the pickup (with what the target did not take)
        Walker_Home,       // walking home; it leaves the road there
        Walker_Working,    // at a blueprint or a damaged structure: its stone goes in over time ("Build rate (stone/s)")
        // THE GUARD states (its job is an alarmed Armory), all from here on:
        Walker_GuardToArmory, // walking to the Armory for its bow
        Walker_GuardToPost,   // armed, walking to its post
        Walker_Guarding,      // at its post: it shoots the nearest enemy unit in "Guard range (m)"
        // THE CREW states (its job is an alarmed Cannon), all from here on:
        Walker_CrewToCannon,  // walking to the gun (empty)
        Walker_Crewing,       // at the gun: the cannon is manned (Ref::crewAtGun)
        Walker_CrewFetch,     // walking to an Ammo store / Ammo works for munitions (targetId)
        Walker_CrewBring,     // walking back to the gun with them
    };
    constexpr bool isGuardState(uint8 s) { return s >= Walker_GuardToArmory && s <= Walker_Guarding; }
    constexpr bool isCrewState(uint8 s) { return s >= Walker_CrewToCannon; }
    constexpr const char* c_guardPrefab = "Entities/Game/guard.pre";
    constexpr const char* c_magePrefab = "Entities/Game/mage.pre";
    constexpr float c_guardRepost = 2.0f; // s with nothing to shoot before a guard looks for a better post

    // The buildings that ARM workers: the Armory and the Beacon (bows: guards), the Mage tower (staffs: mages).
    constexpr bool armsGuards(EStructureType t)
    {
        return t == EStructureType::Armory || t == EStructureType::Base || t == EStructureType::MageTower;
    }

    glm::ivec2 cellOf(const glm::vec3& pos)
    {
        return glm::ivec2((int)std::floor(pos.x / StructureSystem::GridCellSize), (int)std::floor(pos.z / StructureSystem::GridCellSize));
    }
}

// A BUILT road piece in the cell: the primary occupant or the cable under a crossing. outY = its entity height.
bool StructureSystem::roadAt(int cx, int cz, float& outY, bool throughGates) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    if (it == m_cells.end())
    {
        // THE LANDED SHIP's free deck tiles are road (at the deck top), so a road up to an entrance in its rail joins
        // the deck: the workers walk on and off, and every building on the deck is on the road.
        if (worldCellOnDeck(cx, cz))
        {
            outY = m_shipPos.y + 0.25f;
            return true;
        }
        if (m_gangwayRoad.empty())
            return false;
        if (const auto g = m_gangwayRoad.find(cellKey(cx, cz)); g != m_gangwayRoad.end()) // its stairs down to the ground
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
        if (type == EStructureType::ShipRail && m_frame[index].onShip && m_shipJoined) // the landed ship's rail tile: walked on, at the deck top
        {
            outY = m_shipPos.y + 0.25f;
            return true;
        }
        if (cableMediumOf(type) == 2 || type == EStructureType::CrossingConveyor) // the Road, the Bridge, the road crossing
        {
            outY = m_frame[index].entity->pos.y;
            if (m_frame[index].walkDir >= 0) // a Walkway's stairs: the middle of the slope
                outY -= WalkwayDeckHeight * 0.5f;
            else if (type == EStructureType::Walkway) // a deck: its tilted centre (walkLift; 0 for any other piece)
                outY += m_frame[index].walkLift;
            return true;
        }
        // A WARD is road like a Walkway deck: its top is at a deck's height (the ward tower). Not a cable: only walked.
        // (The WATCH POST is no road: nobody walks through it. Only a guard's post search goes onto it - guardPost - and a
        // walker that stands on it starts its next search there: roadSearchBest.)
        if (isWardType(type))
        {
            outY = wardTopY(m_frame[index]);
            return true;
        }
        // A GATE with ROAD ON TWO OPPOSITE SIDES (+X and -X, or +Z and -Z): the walkers go through it, at the middle
        // height of the two roads. (Its sides are tested without this rule: no gate leans on another gate.)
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
        if (isGunType(ref.type)) // it may stand ON the road (a road piece or a walkway deck in its cell)
            road = road || roadAt(cx, cz, y);
        for (const glm::ivec2& n : c_neighbours)
            road = road || (!railEdgeBetween(cx, cz, cx + n.x, cz + n.y) && roadAt(cx + n.x, cz + n.y, y));
    });
    return road;
}

// Does `targetIdx` take `good` from `sourceIdx`? Its role in that medium decides (transportRoleOf): a consumer while
// it has room (and, for a storage's carrier, only while it is under half full: a storage does not top up a consumer
// that a producer already feeds), a storage while it has room. Never a producer, a blueprint or another team.
float StructureSystem::blueprintNeed(const Ref& ref) const
{
    const GameStructureComponent& s = *ref.state;
    if (!s.blueprint || !isRepairableType(ref.type) || rubbleBlocked(ref)) // (rubble with an enemy near: no trip to it)
        return 0.0f;
    const float healthMax = glm::max(s.healthMax, 1e-3f); // investMaterials' price: the type's cost over its health
    return glm::max((healthMax - s.health) * glm::max(m_settings.costs[(int)ref.type], 0.01f) / healthMax - ref.buildIncoming, 0.0f);
}

// The stone a DAMAGED built structure needs to be whole again, less what the walkers already carry to it. A blueprint
// (rubble too) is build work, not a repair.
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
    const float c_minFillGap = glm::clamp(m_settings.cartMinFillGap, 0.01f, 1.0f); // of a full store: closer fills are even enough
    constexpr float c_minCart = 0.2f;    // of a cart: a smaller load is no trip
    const Ref& source = m_frame[sourceIdx];
    const Ref& target = m_frame[targetIdx];
    const GameStructureComponent& s = *source.state;
    const GameStructureComponent& t = *target.state;
    const bool harvest = isHarvestGood(source.type, good);
    if (sourceIdx == targetIdx || s.team != t.team || s.blueprint || t.blueprint || s.capacity[good] <= 0.0f || t.capacity[good] <= 0.0f
        || (!harvest && transportRoleOf(source.type, good) != ETransportRole::Storage)
        || transportRoleOf(target.type, good) != ETransportRole::Storage)
        return 0.0f;
    const float held = t.store[good] + target.goodsIncoming[good]; // with what is on its way there
    const float cart = glm::max(m_settings.carrierCartLoad, 1.0f);
    // A HARVEST building's FULL store (a cart's worth, or all it holds) goes to the nearest storage with room, whatever
    // the fills and the priorities.
    if (harvest)
    {
        if (s.store[good] < glm::min(cart, s.capacity[good]) - 1e-3f)
            return 0.0f;
        const float amount = glm::min(cart, glm::min(s.store[good], t.capacity[good] - held));
        return amount >= glm::min(cart, s.capacity[good]) * c_minCart ? amount : 0.0f;
    }
    // THE STORE PRIORITY: from a lower rank (Drain, then Balance) to a higher one (Fill) a cart takes all it can, whatever
    // the fills; never the other way. Equal ranks level their fills.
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
    const float even = gap * s.capacity[good] * t.capacity[good] / (s.capacity[good] + t.capacity[good]); // the amount that makes the fills equal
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
    if (work == CarrierWork_Feed) // an URGENT NEED (a hungry house, a hearth short of wood): the first job of a store that holds the good
    {
        isConsumer = true;
        return urgentNeed(target, good);
    }
    // WORK (ECarrierWork): a BLUEPRINT at the road takes STONE until it is built - a building, and a piece of the
    // road itself (the search looks at what every road cell touches, so the blueprint piece at the end of a built
    // road is found); a DAMAGED structure at the road takes stone until it is whole.
    if (work != CarrierWork_Goods || t.blueprint)
    {
        isConsumer = true;
        if (good != 2)
            return false;
        if (work == CarrierWork_Build)
            return t.blueprint && blueprintNeed(target) > 0.01f;
        return work == CarrierWork_Repair && repairNeed(target) > 0.25f; // (never a blueprint: repairNeed is 0 there)
    }
    if (isCableOrCrossing(target.type) || t.capacity[good] <= 0.0f)
        return false;
    const ETransportRole role = transportRoleOf(target.type, good);
    if (role == ETransportRole::Producer)
        return false;
    isConsumer = role == ETransportRole::Consumer;
    // ONLY WHERE THE LOAD FITS IN FULL: the load the source would send (a full one, or all of a smaller store) against
    // the target's room, less what other walkers already carry to it. A hearth that misses one wood is no target for
    // five: the walker would bring four back. (A target smaller than a load takes what its whole store holds.)
    // MUNITIONS and FOOD go in whole ones: a load as big as the room (at least one) - a cannon or a house is topped up, not
    // only refilled when empty, and a barracks' food store (its unit's cost) is filled to the last one.
    const bool whole = good == GoodMunitions || good == GoodFood;
    const float load = glm::min(glm::max(m_settings.carrierLoad, 1.0f), m_frame[sourceIdx].state->store[good]);
    const float room = t.capacity[good] - t.store[good] - target.goodsIncoming[good];
    const float fit = whole ? glm::min(load, glm::floor(room + 1e-3f)) : glm::min(load, t.capacity[good]);
    const bool fits = (whole ? fit >= 1.0f : fit > 0.0f) && room >= fit - 1e-3f;
    // A storage tops up a consumer only under half full; a DRAINING one (EStorePriority::Drain) fills it whenever the load
    // fits, and a BARRACKS takes food whenever it fits (its store is the build bar).
    if (consumersOnly)
        return isConsumer && fits && (t.store[good] < t.capacity[good] * 0.5f || storeRank(m_frame[sourceIdx]) == 0
            || (good == GoodFood && isBarracksType(target.type)));
    return fits;
}

// ---- The Armory's guards ----

// Whether a living enemy unit of `team` is within `radius` of pos (flat, on the map): the first one found stops the search, since
// any enemy raises an alarm, however near (the hits come in no distance order). outPos: that one's place.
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

// The nearest living enemy unit of `team` within `radius` of pos (flat, on the map); null = none.
// sightFrom: the unit must also be IN SIGHT of that point - no static body (a building, a wall, a gate, the terrain, a
// tree or a rock) on the line to it. Only the c_sightTries nearest ones are tried: one ray each, not one per unit of a horde.
GameUnitComponent* StructureSystem::nearestEnemyUnit(const glm::vec3& pos, float radius, uint32 team, glm::vec3& outPos,
    const glm::vec3* sightFrom, Entity** outEntity) const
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
        int at = count < keep ? count++ : count - 1; // sorted by distance: the new one goes in at its place
        for (; at > 0 && nearest[at - 1].distSq > distSq; --at)
            nearest[at] = nearest[at - 1];
        nearest[at] = { unit, other->pos, distSq, other };
    });
    const uint64 sightMask = !sightFrom ? 0 :PhysicsLayers::bit("Default") | PhysicsLayers::bit("Gate") | PhysicsLayers::bit("Terrain")
        | PhysicsLayers::bit("Vegetation");
    for (int i = 0; i < count; ++i)
    {
        const glm::vec3 to = nearest[i].pos + glm::vec3(0.0f, 0.5f, 0.0f);
        if (sightFrom && Globals::physics.castRayClosest(*sightFrom, to - *sightFrom, sightMask, nullptr, true).hit)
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
    outY = walkwayDeckY(m_frame[structureIndexById(it->second.id)], pos); // the tilted deck at pos
    return true;
}

// A built Walkway DECK in the cell (not its stairs): a guard on it shoots over the walls.
bool StructureSystem::walkwayDeckAt(int cx, int cz) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    const int index = it != m_cells.end() ? structureIndexById(it->second.id) : -1;
    return index >= 0 && m_frame[index].type == EStructureType::Walkway && !m_frame[index].state->blueprint && m_frame[index].walkDir == -1;
}

// A RAIL PIECE between two neighbour cells: one of them is a built rail tile of the landed ship whose rail runs along
// the side they share (railWorldSides). The walkers' road search does not step across it.
bool StructureSystem::railEdgeBetween(int ax, int az, int bx, int bz) const
{
    if (!m_shipJoined || (!nearDeck(ax, az) && !nearDeck(bx, bz)))
        return false; // nowhere near the landed deck: two compares, no lookups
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

// A built WALKABLE TOWER in the cell - a ward or the Watch post (its top is road at a Walkway deck's height: roadAt).
bool StructureSystem::wardAt(int cx, int cz) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    const int index = it != m_cells.end() ? structureIndexById(it->second.id) : -1;
    return index >= 0 && isTowerTopType(m_frame[index].type) && !m_frame[index].state->blueprint;
}

// A built WATCH POST in the cell: the guards' and mages' first post, and from it they reach farther.
bool StructureSystem::watchPostAt(int cx, int cz) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    const int index = it != m_cells.end() ? structureIndexById(it->second.id) : -1;
    return index >= 0 && m_frame[index].type == EStructureType::WatchPost && !m_frame[index].state->blueprint;
}

// A GUARD'S HIGH PLACE: a Walkway deck, a built tower's top (a ward, the Watch post), or a built RAIL tile of the LANDED
// SHIP (on the ship's wall; the rest of the deck is plain road). A guard or a mage there needs no clear line (it shoots
// over the walls), and its post search takes such a cell first.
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

// An alarmed, built Armory of the team that has fewer guards than "Guards".
bool StructureSystem::guardWanted(int index, uint8 team) const
{
    const Ref& ref = m_frame[index];
    return armsGuards(ref.type) && !ref.state->blueprint && ref.state->team == team && ref.alarm > 0.0f && ref.guardHold <= 0.0f
        && (int)ref.guards < (ref.type == EStructureType::MageTower ? m_settings.mageCount : m_settings.armoryGuards);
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
            harvestJobs += glm::max(workersNeeded(ref.type), 0);
            out.harvest += ref.gatherers;
        }
    // The other production: its jobs (the team's jobs less the harvest's share of them), as far as the workers go.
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

// An alarmed, built Cannon of the team that has fewer crew than "Crew" (not on the flying ship: no road leads there), and
// that can fire: it holds a munition, or a source of them is on its road (ammoReachable). No crew stands at an empty gun.
bool StructureSystem::crewWanted(int index, uint8 team) const
{
    const Ref& ref = m_frame[index];
    return isGunType(ref.type) && !ref.state->blueprint && ref.state->team == team && ref.alarm > 0.0f
        && ref.ammoReachable && (!ref.onShip || m_shipJoined) && (int)ref.crew < glm::max(m_settings.cannonCrew, 1);
}

// The nearest munitions a cannon's crew can fetch, by road from a structure (fromStructure >= 0) or from fromCell: a built
// Ammo store or Ammo works (any building of the team that banks or makes them) that holds at least one. -1 = none.
int StructureSystem::crewAmmoSource(int fromStructure, glm::ivec2 fromCell, uint8 team, oc::vector<glm::vec3>& outPath) const
{
    return roadSearch(fromStructure, fromCell, [&](int index)
    {
        const Ref& r = m_frame[index];
        return !r.state->blueprint && r.state->team == team && r.state->capacity[GoodMunitions] > 0.0f && r.state->store[GoodMunitions] >= 1.0f
            && transportRoleOf(r.type, GoodMunitions) != ETransportRole::Consumer ? 2 : 0;
    }, outPath);
}

// A guard's POST, by road from fromCell: a road cell within the Armory's "Post range (m)" that no other guard has. A WATCH
// POST first, then a HIGH place (a Walkway deck, a ward's top: behind a wall), then any road cell; among those, the one
// nearest to the Armory's threat. One breadth-first search over the road (like roadSearch); outPath = the walk there (one point: it
// stands on the post).
bool StructureSystem::guardPost(glm::ivec2 fromCell, int armoryIdx, size_t self, oc::vector<glm::vec3>& outPath) const
{
    const Ref& armory = m_frame[armoryIdx];
    const glm::vec2 centre(armory.entity->pos.x, armory.entity->pos.z), threat(armory.threat.x, armory.threat.z);
    const float rangeSq = m_settings.armoryPostRange * m_settings.armoryPostRange;
    // THE ENEMIES the posts are scored against: the living enemy units around the Armory (a sample: the first c_enemies
    // the search gives), out to its post range + the longest reach a post can have. A post IN REACH of one of them (flat,
    // this guard's own reach: a mage's is shorter, a Watch post's longer) is one it can attack from.
    constexpr int c_enemies = 48;
    constexpr float c_reachShare = 0.9f; // of the reach: a post at the very edge loses its target at the first step back
    const float baseReach = (self < m_walkers.size() && m_walkers[self].mage ? m_settings.mageRange : m_settings.guardRange) * c_reachShare;
    const float watchMult = glm::max(m_settings.watchPostRangeMult, 1.0f);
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
    const uint64 sightMask = PhysicsLayers::bit("Default") | PhysicsLayers::bit("Gate") | PhysicsLayers::bit("Terrain")
        | PhysicsLayers::bit("Vegetation");
    oc::small_vector<uint64, 32> taken;
    for (size_t k = 0; k < m_walkers.size(); ++k)
        if (const Walker& w = m_walkers[k]; k != self && (w.state == Walker_GuardToPost || w.state == Walker_Guarding) && !w.path.empty())
            taken.push_back(cellKey(cellOf(w.path.back()).x, cellOf(w.path.back()).y));

    // A WATCH POST is no road, but a post: the search goes onto it from a road cell next to it and no farther (a dead
    // end - `top`), and a guard that stands on one starts there.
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
            // THE SCORE (the lowest wins). FIRST a post it can ATTACK from: an enemy in its reach there. Then the kind of
            // place: a Watch post, a high place (a deck, a ward's top, the ship's rail: it shoots over the walls), any
            // road cell. Then the nearest to an enemy - so with no post in reach it goes as near to them as its kind of
            // place lets it. (No enemy seen: the Armory's threat, some enemy in its alarm range.)
            // ON A PLAIN ROAD CELL a guard needs a CLEAR LINE to shoot (Walker_Guarding): such a cell counts as in reach
            // only with one to its nearest enemy (one ray, cast only for a cell that would win).
            const bool watch = watchPostAt(cell.cx, cell.cz), high = watch || guardDeckAt(cell.cx, cell.cz);
            float enemyDist = enemies.empty() ? glm::distance(pos, threat) : FLT_MAX;
            const glm::vec3* nearest = nullptr;
            for (const glm::vec3& e : enemies)
                if (const float d = glm::distance(pos, glm::vec2(e.x, e.z)); d < enemyDist)
                {
                    enemyDist = d;
                    nearest = &e;
                }
            bool inReach = nearest && enemyDist <= baseReach * (watch ? watchMult : 1.0f);
            const float kind = watch ? 0.0f : high ? 10000.0f : 20000.0f;
            if (inReach && !high && kind + enemyDist < bestScore)
            {
                const glm::vec3 eyes(pos.x, cell.y + c_walkHeight + 1.3f, pos.y);
                inReach = !Globals::physics.castRayClosest(eyes, *nearest + glm::vec3(0.0f, 0.5f, 0.0f) - eyes, sightMask, nullptr, true).hit;
            }
            const float score = (inReach ? 0.0f : 100000.0f) + kind + enemyDist;
            if (score < bestScore)
            {
                bestScore = score;
                best = i;
            }
        }
        if (cell.top) // a Watch post: a post, not a way through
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
    return true;
}

// The walker's look: carrier.pre, or guard.pre while it has a bow. The entity is replaced where it stands.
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
            continue; // the ship's rail between them: not off the ship that way
        if (const auto it = m_roadNodeAt.find(cellKey(nx, nz)); it != m_roadNodeAt.end())
            node.next[d] = it->second;
        // Both occupants of the cell: a CANNON rides under a road piece or a walkway deck (underId).
        if (const auto it = m_cells.find(cellKey(nx, nz)); it != m_cells.end())
        {
            node.touches[d][0] = it->second.id != 0 ? structureIndexById(it->second.id) : -1;
            node.touches[d][1] = it->second.underId != 0 ? structureIndexById(it->second.underId) : -1;
        }
    }
}

// The road cells are where roadAt can say yes: an occupied cell (m_cells), the landed ship's deck, the gangway stairs.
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
    assert(m_roadSearchDepth < 2);
    RoadSearchScratch& scratch = m_roadScratch[m_roadSearchDepth++];
    struct DepthScope { int& depth; ~DepthScope() { --depth; } } depthScope{ m_roadSearchDepth };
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
    else if (watchPostAt(fromCell.x, fromCell.y)) // a guard on a Watch post (no road): it starts from the top
    {
        start.cx = fromCell.x;
        start.cz = fromCell.y;
        start.y = wardTopY(m_frame[structureIndexById(m_cells.find(cellKey(fromCell.x, fromCell.y))->second.id)]);
        roadLinks(fromCell.x, fromCell.y, start);
        open.push_back({ -1, -1, 0 });
    }
    else
        visit(nodeAt(fromCell.x, fromCell.y), -1, 0);

    // Breadth first, so the steps never go down: once they pass the best cost (a cost is never under its steps), no
    // building farther on can beat it. A tie keeps the nearer one.
    int found = -1, foundCell = -1;
    float bestCost = FLT_MAX;
    for (int i = 0; i < (int)open.size(); ++i)
    {
        const RoadVisit cell = open[i]; // a copy: visit() grows the vector
        const int steps = cell.steps + 1; // to a building next to this cell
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
    return found;
}

int StructureSystem::findRoadTarget(int sourceIdx, int fromStructure, glm::ivec2 fromCell, int good, bool consumersOnly, int work,
    oc::vector<glm::vec3>& outPath) const
{
    // THE NEAREST TAKER wins, a storage as much as a consumer (the search ends at the first one, and it goes out by
    // road distance): a storage near the producer takes the load, and the storage's own carriers feed the consumers
    // farther on. (A consumer first, whatever the distance, sent every load past a storehouse with room to a far one.)
    // A STORAGE feeds a consumer only when no other storage that holds a load of the good is nearer to it by road (by
    // c_nearerStorageCells or more): the consumer is fed from the nearest store, not from whichever store's walker looks first.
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

// The nearest storage but the source: of the two nearest ones, the first that is not the source (BFS order: by steps).
bool StructureSystem::nearerStorage(int consumerIdx, int sourceIdx, int good, int maxSteps) const
{
    if (m_nearStores.size() < m_frame.size() * GameStructureComponent::NumStores)
        m_nearStores.resize(m_frame.size() * GameStructureComponent::NumStores);
    NearStores& near = m_nearStores[(size_t)consumerIdx * GameStructureComponent::NumStores + good];
    if (near.tick != m_carrierTick)
    {
        near = NearStores{};
        near.tick = m_carrierTick;
        const uint32 team = m_frame[consumerIdx].state->team; // (the source's: carrierAccepts takes only its own team)
        int count = 0;
        oc::vector<glm::vec3> path;
        roadSearchBest(consumerIdx, glm::ivec2(0), [&](int index, int steps) -> float
        {
            if (count == 2 || index == consumerIdx || index == near.index[0])
                return -1.0f;
            const Ref& r = m_frame[index];
            bool consumersOnly = false;
            if (r.state->team != team || r.state->blueprint || transportRoleOf(r.type, good) != ETransportRole::Storage
                || !carrierSendGood(index, good, consumersOnly))
                return -1.0f;
            near.index[count] = index;
            near.steps[count] = steps;
            return ++count == 2 ? (float)steps : -1.0f; // the second one ends the search
        }, path);
    }
    for (int k = 0; k < 2; ++k)
        if (near.index[k] >= 0 && near.index[k] != sourceIdx)
            return near.steps[k] <= maxSteps;
    return false;
}

// A producer sends out a full load (or its whole small store); a storage feeds hungry consumers only.
bool StructureSystem::carrierSendGood(int index, int good, bool& consumersOnly) const
{
    const Ref& ref = m_frame[index];
    const GameStructureComponent& s = *ref.state;
    if (s.capacity[good] <= 0.0f || isHarvestGood(ref.type, good)) // (a harvest building's good leaves as a cart: transportAmount)
        return false;
    const float loadSize = glm::max(m_settings.carrierLoad, 1.0f);
    const ETransportRole role = transportRoleOf(ref.type, good);
    consumersOnly = role == ETransportRole::Storage;
    if (role == ETransportRole::Producer)
        return s.store[good] >= glm::min(loadSize, s.capacity[good] * 0.5f);
    return role == ETransportRole::Storage && s.store[good] >= (good == GoodFood ? 1.0f : loadSize); // (food goes in whole ones, as many as the room)
}

// Stone a walker can take to a blueprint: any store of it but a consumer's own buffer.
bool StructureSystem::carrierHoldsStone(int index) const
{
    const Ref& ref = m_frame[index];
    return ref.state->capacity[2] > 0.0f && ref.state->store[2] > 0.01f && transportRoleOf(ref.type, 2) != ETransportRole::Consumer;
}

// THE JOB PICK. A walker takes the job of the lowest cost = the road cells it walks there + this: 0 for a LOAD or a CART
// that waits for a walker (a cart refills an emptied store, so the work near it does not walk far for its goods), and
// c_minorJobCells for stone for a blueprint or a repair, or a producer that has no walker. So a nearer minor job wins
// over a load more than c_minorJobCells farther away.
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

// The ~1 s pass: which buildings have a load to send, and every House / Beacon on a road sends out its team's FREE
// workers (workers - production jobs) while a job wants one, or calls them back when production took the worker.
void StructureSystem::carrierHousePass()
{
    // THE ALARM: an enemy unit within "Range (m)" of a built Armory calls its guards out, and holds them for "Stand down
    // after (s)" (tickCarriers counts it down). The nearest one is the THREAT the posts are picked by.
    // A CANNON's alarm is the same with "Crew call range (m)" and "Crew stand down (s)": it calls out its crew.
    bool guardsWanted[GameMaxTeams] = {};
    bool crewsWanted[GameMaxTeams] = {};
    oc::vector<glm::vec3> scratch;
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        Ref& ref = m_frame[i];
        if (isGunType(ref.type) && !ref.state->blueprint && ref.state->team < GameMaxTeams && (!ref.onShip || m_shipJoined))
        {
            if (anyEnemyUnit(ref.entity->pos, m_settings.cannonCallRange, ref.state->team))
                ref.alarm = glm::max(m_settings.cannonStandDown, c_passSeconds * 1.5f);
            // CAN IT FIRE: a munition in the gun or on its way, or a source of them on its road. If not, no crew comes
            // and the crew at the gun stands down: nobody stands at an empty gun.
            ref.ammoReachable = false;
            if (ref.alarm > 0.0f)
            {
                ref.ammoReachable = ref.state->store[GoodMunitions] + ref.goodsIncoming[GoodMunitions] >= 1.0f || ref.crewFetching > 0
                    || crewAmmoSource(i, glm::ivec2(0), (uint8)ref.state->team, scratch) >= 0;
            }
            crewsWanted[ref.state->team] |= crewWanted(i, (uint8)ref.state->team);
            // CAN A WORKER COME: a House or the Beacon of its team on the gun's road (the badge "No road to the workers").
            ref.homeReachable = true;
            if (ref.alarm > 0.0f && ref.crew == 0)
                ref.homeReachable = roadSearch(i, glm::ivec2(0), [&](int index)
                {
                    const Ref& home = m_frame[index];
                    return (home.type == EStructureType::House || home.type == EStructureType::Base) && !home.state->blueprint
                        && home.state->team == ref.state->team ? 2 : 0;
                }, scratch) >= 0;
            continue;
        }
        if (!armsGuards(ref.type) || ref.state->blueprint || ref.state->team >= GameMaxTeams)
            continue;
        glm::vec3 threat;
        if (anyEnemyUnit(ref.entity->pos, m_settings.armoryRange, ref.state->team, &threat))
        {
            ref.alarm = glm::max(m_settings.armoryStandDown, c_passSeconds * 1.5f);
            ref.threat = threat;
        }
        guardsWanted[ref.state->team] |= guardWanted(i, (uint8)ref.state->team);
    }

    bool blueprintWaits[GameMaxTeams] = {}; // a team with no blueprint to build needs no search for one
    bool repairWaits[GameMaxTeams] = {};    // the same for a damaged structure
    for (const Ref& ref : m_frame)
        if (ref.state->team < GameMaxTeams)
        {
            blueprintWaits[ref.state->team] |= blueprintNeed(ref) > 0.01f;
            repairWaits[ref.state->team] |= repairNeed(ref) > 0.25f;
        }
    bool buildFound[GameMaxTeams] = {};
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        Ref& ref = m_frame[i];
        ref.sendReady = false;
        ref.buildReady = false;
        ref.repairReady = false;
        ref.transportReady = false;
        ref.transportUrgent = false;
        if (isCableOrCrossing(ref.type) || ref.state->blueprint)
            continue;
        for (int good = 1; good <= GoodLast && !ref.sendReady; ++good)
        {
            bool consumersOnly = false;
            if (carrierSendGood(i, good, consumersOnly))
                ref.sendReady = !consumersOnly || findRoadTarget(i, i, glm::ivec2(0), good, true, CarrierWork_Goods, scratch) >= 0;
        }
        // BUILD WORK: a building that holds stone (a store, the Beacon, a quarry) with a blueprint on its road.
        if (!ref.sendReady && ref.state->team < GameMaxTeams && blueprintWaits[ref.state->team] && carrierHoldsStone(i))
        {
            ref.buildReady = findRoadTarget(i, i, glm::ivec2(0), 2, false, CarrierWork_Build, scratch) >= 0;
            buildFound[ref.state->team] |= ref.buildReady;
        }
    }
    // REPAIR WORK, the LAST of all: only while the team has no build work on any road (it shares the build work's job
    // tier, so this gate is what puts it behind).
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        Ref& ref = m_frame[i];
        if (isCableOrCrossing(ref.type) || ref.state->blueprint || ref.sendReady || ref.state->team >= GameMaxTeams
            || !repairWaits[ref.state->team] || buildFound[ref.state->team] || !carrierHoldsStone(i))
            continue;
        ref.repairReady = findRoadTarget(i, i, glm::ivec2(0), 2, false, CarrierWork_Repair, scratch) >= 0;
    }
    // TRANSPORT (the cart): a storage with a much emptier storage of the same good on its road. As important as a load (an
    // emptied store makes all the work around it fetch from far away), whatever other work the building has. Only a team
    // with two storages of a good has any (no search for the others).
    int storages[GameMaxTeams][GameStructureComponent::NumStores] = {};
    for (const Ref& ref : m_frame)
        if (!ref.state->blueprint && ref.state->team < GameMaxTeams)
            for (int good = 1; good <= GoodLast; ++good)
                storages[ref.state->team][good] += ref.state->capacity[good] > 0.0f && transportRoleOf(ref.type, good) == ETransportRole::Storage ? 1 : 0;
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        Ref& ref = m_frame[i];
        if (ref.state->blueprint || ref.state->team >= GameMaxTeams)
            continue;
        for (int good = 1; good <= GoodLast && !ref.transportReady; ++good)
            if (ref.state->capacity[good] > 0.0f
                && (isHarvestGood(ref.type, good) ? storages[ref.state->team][good] >= 1 // a harvest building's full store: transportAmount
                    : storages[ref.state->team][good] >= 2 && transportRoleOf(ref.type, good) == ETransportRole::Storage
                        && ref.state->store[good] >= glm::max(m_settings.carrierCartLoad, 1.0f) * 0.2f))
                if (const int target = findRoadTarget(i, i, glm::ivec2(0), good, false, CarrierWork_Transport, scratch); target >= 0)
                {
                    // URGENT: the nearest such store is emptier by "Cart urgent fill gap" or more (with what is on its way).
                    const Ref& to = m_frame[target];
                    const float gap = ref.state->store[good] / ref.state->capacity[good]
                        - (to.state->store[good] + to.goodsIncoming[good]) / glm::max(to.state->capacity[good], 1e-3f);
                    ref.transportReady = true;
                    ref.transportUrgent = gap >= m_settings.cartUrgentFillGap;
                }
    }

    bool urgent[GameMaxTeams][GameStructureComponent::NumStores] = {}; // a team with an urgent need of the good (urgentNeed)
    bool hungry[GameMaxTeams] = {};                                    // ... of any good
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
    int freeLeft[GameMaxTeams];
    for (int t = 0; t < GameMaxTeams; ++t)
        freeLeft[t] = glm::max(m_workers[t] - m_jobs[t], 0);
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        Ref& ref = m_frame[i];
        if ((ref.type != EStructureType::House && ref.type != EStructureType::Base) || ref.state->blueprint || ref.state->team >= GameMaxTeams)
            continue;
        const uint8 team = (uint8)ref.state->team;
        const uint32 homeId = ref.state->structureId;
        const int housed = glm::max(ref.type == EStructureType::Base ? m_settings.baseWorkers : houseWorkersOf(ref), 0);
        const int allowed = touchesRoad(i) ? glm::min(housed, freeLeft[team]) : 0;
        int active = 0;
        for (const Walker& w : m_walkers)
            active += w.homeId == homeId && !w.dismissed ? 1 : 0;
        for (int pass = 0; pass < 2 && active > allowed; ++pass) // the waiting ones first
            for (Walker& w : m_walkers)
                if (active > allowed && w.homeId == homeId && !w.dismissed && (pass == 1 || w.state == Walker_Waiting))
                {
                    w.dismissed = true;
                    --active;
                }
        freeLeft[team] = glm::max(freeLeft[team] - (int)ref.homeWalkers, 0); // a called-back one counts until it is home
        if (active >= allowed || freeLeft[team] <= 0)
            continue;
        Walker w;
        // A CREW first: an alarmed Cannon or Ballista on this road that is short of crew. Then a GUARD for an alarmed Armory. Then
        // the carrier jobs.
        // FOOD BEFORE THE ALARM: while a house of the team has no food, a building that holds food and has no walker gets
        // one first (the walker feeds the house from there: tickCarriers).
        // A HUNGRY HOUSE'S OWN WORKER (a new house is empty) goes for food for its house first: to the nearest building
        // that holds food, whoever waits there (tickCarriers loads it for its home, whatever its place in line).
        int job = houseHungry(ref) ? roadSearch(i, glm::ivec2(0), [&](int index)
        {
            const Ref& from = m_frame[index];
            return !from.state->blueprint && from.state->team == team && from.state->capacity[GoodFood] > 0.0f && from.state->store[GoodFood] >= 1.0f
                && transportRoleOf(from.type, GoodFood) != ETransportRole::Consumer ? 2 : 0;
        }, w.path) : -1;
        if (job < 0 || w.path.empty())
            job = hungry[team] ? roadSearch(i, glm::ivec2(0), [&](int index) { return feedJob(index, team) ? 2 : 0; }, w.path) : -1;
        const bool feeder = job >= 0 && !w.path.empty();
        // THE GUNS BEFORE THE POSTS: a crew for an alarmed Cannon or Ballista, then a guard for an Armory or a Mage tower.
        if (!feeder)
            job = crewsWanted[team] ? roadSearch(i, glm::ivec2(0), [&](int index) { return crewWanted(index, team) ? 2 : 0; }, w.path) : -1;
        const bool crew = !feeder && job >= 0 && !w.path.empty();
        if (!feeder && !crew)
            job = guardsWanted[team] ? roadSearch(i, glm::ivec2(0), [&](int index) { return guardWanted(index, team) ? 2 : 0; }, w.path) : -1;
        const bool guard = !feeder && !crew && job >= 0 && !w.path.empty();
        if (!feeder && !guard && !crew)
            job = roadSearchBest(i, glm::ivec2(0), [&](int index, int steps) -> float
            {
                const float cost = carrierJobCost(index, team);
                return cost < 0.0f ? -1.0f : (float)steps + cost;
            }, w.path);
        if (job < 0 || w.path.empty())
            continue;
        w.entity = Globals::world.spawnAssetFile(c_carrierPrefab, Transform(w.path.front()), true);
        if (!w.entity)
            continue;
        Globals::world.addRootEntity(w.entity);
        w.homeId = homeId;
        w.team = team;
        w.mage = guard && m_frame[job].type == EStructureType::MageTower;
        w.jobId = m_frame[job].state->structureId;
        w.state = guard ? Walker_GuardToArmory : crew ? Walker_CrewToCannon : Walker_ToJob;
        if (guard)
            ++m_frame[job].guards;
        else if (crew)
            ++m_frame[job].crew;
        else
        {
            ++m_frame[job].walkers;
            ++m_frame[job].walkersIdle;
        }
        ++ref.homeWalkers;
        ++m_carrierCount[team];
        --freeLeft[team];
        m_walkers.push_back(oc::move(w));
    }
}

// THE ARROW'S ARC (its height over the straight line at the middle, a parabola): the LOWEST of a few, from a low one (6 %
// of the distance) up to a steep one (60 %), whose drawn path is clear of the static world (walls, gates, buildings, the
// terrain: 8 rays along it, up to 90 % of the way - not into the ground at the target). A wall in the way: the arrow
// arches over it. None clear: the steepest. The hit is a hitscan either way.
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

// THE ARROWS IN FLIGHT land their hit when their flight time is over (a victim that died or was removed meanwhile is
// skipped: the held EntityPtr keeps the memory, the alive test does the rest).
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
    ++m_carrierTick; // nearerStorage's answers are this tick's
    const auto removeWalker = [&](size_t k)
    {
        if (m_walkers[k].entity)
            Globals::world.removeRootEntity(m_walkers[k].entity.get());
        if (k + 1 != m_walkers.size())
            m_walkers[k] = oc::move(m_walkers.back());
        m_walkers.pop_back();
    };

    // The roster's view of the walkers, counted fresh: a removed building takes its walkers along.
    for (Ref& ref : m_frame)
    {
        ref.walkers = ref.walkersIdle = ref.waitRank = ref.homeWalkers = ref.guards = 0;
        ref.crew = ref.crewAtGun = ref.crewFetching = 0;
        ref.alarm = glm::max(ref.alarm - deltaSec, 0.0f);
        ref.guardHold = ref.alarm > 0.0f ? glm::max(ref.guardHold - deltaSec, 0.0f) : 0.0f; // (a new alarm calls at once)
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
                if (w.state == Walker_CrewBring) // munitions on their way to the gun
                    m_frame[job].goodsIncoming[GoodMunitions] += w.load;
            }
            else
            {
                ++m_frame[job].walkers;
                if (w.state == Walker_ToJob || w.state == Walker_Waiting)
                    ++m_frame[job].walkersIdle;
            }
        }
        if (w.state == Walker_Delivering || w.state == Walker_Working) // a load on its way (or going in): a blueprint needs that much less stone, a building has that much less room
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
    m_carrierPassTimer -= deltaSec;
    if (m_carrierPassTimer <= 0.0f)
    {
        m_carrierPassTimer = c_passSeconds;
        carrierHousePass();
    }
    // WHAT WORK THE TEAM HAS AT ALL, this tick (after the pass: its sendReady / transportReady are the job pick's): a walker searches the road only for a kind of work that some building of
    // its team offers (a search that can find nothing walks the whole road network).
    bool guardsWanted[GameMaxTeams] = {}; // an Armory that wants a guard
    bool crewsWanted[GameMaxTeams] = {};  // a Cannon that wants a crew
    bool buildWaits[GameMaxTeams] = {};   // a blueprint that needs stone
    bool repairWaits[GameMaxTeams] = {};  // a damaged structure
    int jobsOpen[GameMaxTeams] = {};      // buildings that are a walker's job (carrierJobCost >= 0) ...
    int urgentJobsOpen[GameMaxTeams] = {}; // ... and those of them with a load or a cart waiting (cost 0)
    int storages[GameMaxTeams][GameStructureComponent::NumStores] = {}; // a cart needs two of the good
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

    // A team with an URGENT NEED of a good (urgentNeed: a hungry house, a hearth short of wood): the buildings that hold
    // the good look for it first.
    bool urgent[GameMaxTeams][GameStructureComponent::NumStores] = {};
    for (const Ref& ref : m_frame)
        for (const int good : c_urgentGoods)
            if (ref.state->team < GameMaxTeams && urgentNeed(ref, good))
                urgent[ref.state->team][good] = true;
    // Whether a building holds a good its team needs urgently (and is no consumer of it).
    const auto holdsUrgent = [&](const Ref& ref, uint8 team, int good)
    {
        return urgent[team][good] && ref.state->capacity[good] > 0.0f && ref.state->store[good] >= 1.0f
            && transportRoleOf(ref.type, good) != ETransportRole::Consumer;
    };

    const float loadSize = glm::max(m_settings.carrierLoad, 1.0f);
    const float speed = glm::max(m_settings.carrierSpeed, 0.1f);
    for (size_t k = 0; k < m_walkers.size(); ++k)
    {
        Walker& w = m_walkers[k];
        const int home = structureIndexById(w.homeId);
        const uint8 team = (uint8)m_frame[home].state->team;
        const glm::vec3 here = w.entity ? w.entity->pos : (w.path.empty() ? glm::vec3(0.0f) : w.path.back());
        glm::ivec2 hereCell = w.path.empty() ? cellOf(here) : cellOf(w.path.back()); // waiting: the leg's last cell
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
                    w.load = 0.0f; // (munitions on their way to a gun that is gone: lost)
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
        // Other work on this road network, from where the walker stands, by the job pick (carrierJobCost); urgentOnly: a
        // load or a cart that waits for a walker, nothing minor.
        // Is there a job of the team other than its own (the counts of this tick)? No: no search.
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
        // AN EMPTY WALKER AT THE END OF A TRIP picks its next job from where it stands, instead of always walking back:
        // its own pickup costs the walk back (plus c_minorJobCells when nothing waits there), any other job its
        // carrierJobCost. So a cart that empties into a store with loads waiting takes one of them at once.
        const auto pickNext = [&]
        {
            if (w.dismissed || job < 0 || w.load > 0.01f || !otherJobsOpen(false)) // (no other job: back to its own)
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
        const auto goHome = [&] // false: no road home - the walker is gone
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
        // An alarmed Armory on this road that is short of guards: the walker goes there for a bow.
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
        // An alarmed Cannon on this road that is short of crew: the walker goes to man it.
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
        // A crew's walk back to its gun from here, as `state` (CrewToCannon empty, CrewBring loaded); false: no way there.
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

        // THE ROAD UNDER IT IS GONE (destroyed to rubble, or removed): the walker moves to a road cell next to it and
        // goes on from there - a standing one stands there, a walking one finds a new way to where it was going (or
        // home). No road cell next to it: the walker is gone, and its house sends a worker again.
        {
            const bool standing = w.state == Walker_Waiting || w.state == Walker_Working || w.state == Walker_Guarding || w.state == Walker_Crewing;
            const glm::ivec2 at = standing ? hereCell : cellOf(here);
            float roadY = 0.0f;
            // (A guard on its way onto a Watch post, or at its post there: no road, but its place - guardPost.)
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
                    if (w.entity) // onto the road cell at once: the next tick must find it on a road
                        w.entity->pos = nextTo;
                    if (way && !path.empty())
                    {
                        w.path = oc::move(path); // (it starts at that cell)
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

        // GUARDING: at its post, it shoots the nearest enemy unit in range every "Guard shot interval (s)" - a hit that
        // never misses, through anything. With nothing to shoot for a while it looks for a better post (the threat
        // moved). The alarm is over, the Armory is gone, or production took its worker: it puts the bow down and
        // takes other work, or goes home.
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
            // ON A WALKWAY DECK it shoots over the walls: anything in range. On any other road cell it needs a CLEAR LINE
            // from its eyes to the unit (nearestEnemyUnit's sightFrom). A MAGE picks its target by the same rule and LOBS a
            // FIREBALL at it (mageFireball.pre, its damage and splash; the match spawns it from cannonShots): from the
            // staff, the flight time the distance / "Mage fireball speed", and long enough for a launch at least 45
            // degrees up (it climbs over the wall in front), the vertical speed solved for the gravity so it comes down
            // on the unit's place.
            // ON A WATCH POST it reaches farther ("Watch post range (x)").
            // A GUARD shoots an ARROW: the hit is a hitscan (it never misses), but it LANDS when the drawn arrow arrives -
            // m_arrowHits, the flight time the distance / "Arrow speed (m/s)" - and the arrow flies to where the unit
            // will be then (its body's velocity x the flight time: one step of lead).
            glm::vec3 victimPos;
            Entity* victimEntity = nullptr;
            const glm::vec3 eyes = here + glm::vec3(0.0f, 1.3f, 0.0f);
            const float reach = (w.mage ? m_settings.mageRange : m_settings.guardRange)
                * (watchPostAt(hereCell.x, hereCell.y) ? glm::max(m_settings.watchPostRangeMult, 1.0f) : 1.0f);
            if (GameUnitComponent* victim = nearestEnemyUnit(here, reach, team, victimPos,
                guardDeckAt(hereCell.x, hereCell.y) ? nullptr : &eyes, &victimEntity))
            {
                const glm::vec3 d = victimPos - here;
                if (w.mage)
                {
                    const glm::vec3 staff = here + glm::vec3(0.0f, 1.4f, 0.0f);
                    // At the UPPER BODY, not the feet (like the guards' arrows).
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
                    // At the UPPER BODY, not the feet: 0.9 x the body radius over the body's centre (the entity's place).
                    glm::vec3 aim = victimPos + glm::vec3(0.0f, 0.9f * victim->bodyRadius, 0.0f);
                    if (const PhysicsComponent* pc = victimEntity ? getComponent<PhysicsComponent>(victimEntity) : nullptr; pc && pc->body.isValid())
                    {
                        const glm::vec3 vel = pc->body.getLinearVelocity();
                        aim += glm::vec3(vel.x, 0.0f, vel.z) * arrowFlightTime(eyes, victimPos);
                    }
                    const float arc = arrowArc(eyes, aim);
                    m_arrowHits.push_back({ EntityPtr(victimEntity), m_settings.guardDamage, arrowFlightTime(eyes, aim, arc) });
                    // THE DRAWN ARROW lands a little off the aim (a look only: the hit and its time are the aim's), so the
                    // arrows of many guards do not all go into one point of the unit: up to 0.7 x its body radius to the
                    // side and half of it up or down, by a hash of the shot's count.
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
            // NOTHING TO SHOOT for "Guard leaves with no target": no post of this Armory reaches the enemy. It gives its
            // bow back and is a free worker again (another Armory may call it), and this Armory calls no new guard for
            // "Wait after a guard left".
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

        // CREWING: at the gun, side by side, looking where it points. The alarm is over, the cannon is gone (or rubble),
        // or production took its worker: it takes other work, or goes home. So it does when the gun is EMPTY and no
        // munitions are on the road (ammoReachable, the ~1 s pass). KEEPING IT ARMED: every half second, while no
        // other one of its crew is on a munitions trip and the gun has room for one more (with what is on its way), it
        // walks to the nearest Ammo store / Ammo works for them - only while another one stays at the gun, or the gun is
        // empty (a lone crew fires what it has first).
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
                // ONE ON EACH SIDE of the gun, just outside its wheels and a little behind the axle (a third and fourth
                // one behind those), on the gun's stand: they turn with it.
                const glm::vec3 side = gun.entity->rot * glm::vec3(1.0f, 0.0f, 0.0f);
                const glm::vec3 back = gun.entity->rot * glm::vec3(0.0f, 0.0f, 1.0f);
                const float across = (rank & 1) ? -1.05f : 1.05f, behind = 0.35f + 0.7f * (float)(rank / 2);
                const glm::vec3 stand = gun.entity->pos - glm::vec3(0.0f, spawnHeightOf(gun.type) - c_walkHeight, 0.0f);
                w.entity->pos = stand + glm::vec3(side.x, 0.0f, side.z) * across + glm::vec3(back.x, 0.0f, back.z) * behind;
                w.entity->rot = gun.entity->rot;
                if (const SceneComponent* scene = getComponent<SceneComponent>(w.entity.get()))
                    for (size_t c = 1; c < scene->children.size(); ++c) // no load, no cart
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
            if (w.entity) // side by side, not inside each other
            {
                w.entity->pos = w.path.back() + glm::vec3((float)(rank % 3) * 0.45f, 0.0f, (float)(rank / 3 % 3) * 0.45f);
                if (const SceneComponent* scene = getComponent<SceneComponent>(w.entity.get()))
                    for (size_t c = 1; c < scene->children.size(); ++c) // no load, no cart
                        scene->children[c]->setEnabled(false);
            }
            w.idle += deltaSec;
            w.wait -= deltaSec;
            if (w.wait > 0.0f)
                continue;
            w.wait = c_retrySeconds;
            // ITS OWN HOUSE IS HUNGRY (a new house is empty), and this building holds food: it takes food home, whatever
            // its place in line here, before everything else.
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
            // THE URGENT NEEDS BEFORE THE ALARM: the first in line at a building that holds food stays for a hungry house (a
            // house with no food gives one worker: the alarm would take the walkers that keep the team's workers alive),
            // and one at a building that holds wood for a hearth short of it (the light the defence runs on).
            bool feeds = false;
            for (const int good : c_urgentGoods)
                feeds = feeds || (rank == 0 && holdsUrgent(jobRef, team, good));
            if (!feeds && crewsWanted[team] && seekCannon()) // the alarm: a waiting worker goes to man a gun before any load
                continue;
            if (!feeds && guardsWanted[team] && seekArmory()) // ... and then for a bow
                continue;
            if (rank == 0) // the first in line loads
            {
                GameStructureComponent& s = *jobRef.state;
                // TRANSPORT: a cart load to a much emptier storage of the same good on this road (transportAmount). After
                // the loads, before build work (an emptied store slows all the work around it) - and BEFORE the loads when
                // it is URGENT (Ref::transportUrgent: "Cart urgent fill gap").
                const auto tryCart = [&]
                {
                    for (int good = 1; good <= GoodLast && w.state == Walker_Waiting; ++good)
                    {
                        // (transportAmount's own early outs, before the search: a storage of the good with a cart's
                        // fifth in it, and a second storage of it in the team.)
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
                // A load of `good` on foot to the nearest taker that the search (`searchWork`) finds.
                const auto tryLoad = [&](int good, bool consumersOnly, int searchWork)
                {
                    oc::vector<glm::vec3> path;
                    const int target = findRoadTarget(job, -1, hereCell, good, consumersOnly, searchWork, path);
                    if (target < 0 || path.empty())
                        return;
                    const Ref& to = m_frame[target];
                    w.load = glm::min(glm::min(loadSize, s.store[good]), to.state->capacity[good]); // it fits in full (carrierAccepts)
                    if (good == GoodMunitions || good == GoodFood) // whole ones, as many as the room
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
                // FIRST OF ALL, THE URGENT NEEDS: food for a hungry house, then wood for a hearth short of it, from any
                // building that holds the good and is no consumer of it.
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
                // THEN BUILD. A load of stone from this building to the nearest blueprint on its road (what that one
                // does not need goes on to the next one, and the rest comes back - see the delivery).
                // THEN, with nothing to build on this road: REPAIR - the same trip to the nearest damaged structure.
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
            // Nothing to carry here. A walker behind another one takes any other job at once; the first in line leaves
            // after c_idleLeave - a producer's own walker only for a load or a cart that waits elsewhere (its producer
            // fills again), any other for any job. Long idle (and not a producer's own walker): home.
            bool producer = false;
            for (int good = 1; good <= GoodLast; ++good)
                producer = producer || (jobRef.state->capacity[good] > 0.0f && transportRoleOf(jobRef.type, good) == ETransportRole::Producer);
            if (rank > 0 ? seekJob(false) : (w.idle > c_idleLeave && seekJob(/*urgentOnly*/ producer)))
                continue;
            if (w.idle > c_idleHome && (rank > 0 || !producer) && !goHome())
                removeWalker(k--);
            continue;
        }

        // After build / repair work: what is left of the load goes to the NEXT one of the same work from here - a piece
        // of road that was just built is road for that search, so one walker lays a painted road piece by piece - or
        // back to the pickup BY ROAD FROM HERE (after a chain the last leg does not lead there).
        const auto afterWork = [&]
        {
            oc::vector<glm::vec3> path;
            if (w.load > 0.01f && (w.work == CarrierWork_Build ? buildWaits[team] : repairWaits[team]))
                if (const int next = findRoadTarget(home, -1, hereCell, 2, false, w.work, path); next >= 0 && !path.empty())
                {
                    m_frame[next].buildIncoming += w.load; // it keeps its whole load: the next one takes what it needs
                    w.targetId = m_frame[next].state->structureId;
                    w.path = oc::move(path);
                    w.along = 0.0f;
                    w.state = Walker_Delivering;
                    return;
                }
            if (pickNext()) // the load is used up: the next job from here, or back
                return;
            path.clear();
            if (job >= 0 && roadSearch(-1, hereCell, [&](int index) { return index == job ? 2 : 0; }, path) >= 0 && !path.empty())
                w.path = oc::move(path);
            else
                oc::reverse(w.path.begin(), w.path.end());
            w.along = 0.0f;
            w.state = Walker_Returning;
        };

        // WORKING: the walker stands at the structure and its stone goes in over time (health is a blueprint's progress;
        // a repair also has the health rate of investMaterials' cap). It leaves when its load is used up, or when the
        // structure takes no more: built, whole, gone, or rubble with an enemy near.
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

        // Walking: along the leg's polyline at the walk speed.
        w.along += speed * deltaSec;
        float left = w.along;
        glm::vec3 pos = w.path.empty() ? here : w.path.back(), dir(0.0f);
        bool arrived = true;
        for (size_t p = 1; p < w.path.size(); ++p)
        {
            const glm::vec3 seg = w.path[p] - w.path[p - 1];
            const float len = glm::length(seg);
            if (left < len)
            {
                pos = w.path[p - 1] + seg * (left / glm::max(len, 1e-4f));
                dir = seg;
                arrived = false;
                break;
            }
            left -= len;
        }
        if (w.entity)
        {
            constexpr float c_footRadius = 0.3f; // its track in the snow (the feet: the path's points)
            if (const float moved = glm::distance(w.entity->pos, pos); moved > 0.0f && moved < 6.0f) // not a jump (a new leg, a placement)
                Globals::rendererVK.addSnowTrack(w.entity->pos, pos, c_footRadius);
            w.entity->pos = pos;
            if (dir.x * dir.x + dir.z * dir.z > 1e-6f) // an entity's forward is -Z
                w.entity->rot = glm::angleAxis(std::atan2(-dir.x, -dir.z), glm::vec3(0.0f, 1.0f, 0.0f));
            // carrier.pre's children: [1] the LOAD in its hands, only while it carries one on foot; [2] the cart's load and
            // [3..6] the CART, on a transport trip (the cart comes back with it, empty); [7] the MUNITIONS crystal, in its
            // hands instead of [1] while the load is munitions.
            if (const SceneComponent* scene = w.guard ? nullptr : getComponent<SceneComponent>(w.entity.get())) // (guard.pre: all shown)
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
        case Walker_ToJob: // at the pickup: it stays (the waiting branch takes over, counted idle already)
            w.state = Walker_Waiting;
            w.wait = 0.0f;
            w.idle = 0.0f;
            break;
        case Walker_Delivering: // at the target: unload what fits, then walk the same road back
        {
            if (w.work == CarrierWork_Build || w.work == CarrierWork_Repair) // stone for a blueprint or a repair: it stays and works (Walker_Working)
            {
                w.state = Walker_Working;
                break;
            }
            if (const int target = structureIndexById(w.targetId); target >= 0)
            {
                if (m_frame[target].state->blueprint)
                {
                    // goods for a building that is rubble now: nothing is unloaded, the load goes back
                }
                else
                {
                    GameStructureComponent& t = *m_frame[target].state;
                    const float give = glm::clamp(t.capacity[w.good] - t.store[w.good], 0.0f, w.load);
                    t.store[w.good] += give;
                    w.load -= give;
                }
            }
            if (pickNext()) // empty: the next job from here, or back
                break;
            oc::reverse(w.path.begin(), w.path.end());
            w.along = 0.0f;
            w.state = Walker_Returning;
            break;
        }
        case Walker_Returning: // at the pickup again: what the target did not take goes back into the store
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
        case Walker_GuardToArmory: // at the Armory: the bow, then the walk to a post (none free: it guards here)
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
        case Walker_CrewToCannon: // at the gun: manned
            w.wait = 0.0f;
            if (job >= 0)
                w.state = Walker_Crewing;
            else if (!goHome())
                removeWalker(k--);
            break;
        case Walker_CrewFetch: // at the munitions: as many as the gun has room for (at most a load), then back to it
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
                if (job >= 0 && source >= 0) // no way back: the munitions go back in
                    m_frame[source].state->store[GoodMunitions] += w.load;
                w.load = 0.0f;
                if (!goHome())
                    removeWalker(k--);
            }
            break;
        }
        case Walker_CrewBring: // at the gun with the munitions: they go in, and it mans the gun again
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
        default: // Walker_Home: back in its house
            removeWalker(k--);
            break;
        }
    }
}
