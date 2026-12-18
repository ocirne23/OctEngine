module Game;

import Core;
import Core.glm;
import Core.Transform;
import Entity;
import Physics;
import Spatial;
import :Structures;

// THE GUARDS AND THE CREWS (Armory.md, Munitions.md): walkers that an alarmed Armory / Mage tower arms, or that an alarmed gun
// calls. Here: who is wanted, the guards' posts, the target search with its line of fire, and the arrows. The walkers' tick
// that drives them is Carriers.cpp.

namespace
{
    constexpr const char* c_guardPrefab = "Entities/Game/guard.pre";
    constexpr const char* c_magePrefab = "Entities/Game/mage.pre";
}

// ---- Who is wanted ----

// Alarmed, built Armory (or Mage tower) of `team` with fewer guards than wanted.
bool StructureSystem::guardWanted(int index, uint8 team) const
{
    const Ref& ref = m_frame[index];
    return armsGuards(ref.type) && !ref.state->blueprint && ref.state->team == team && ref.alarm > 0.0f && ref.guardHold <= 0.0f
        && (int)ref.guards < guardsOf(ref);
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

// ---- The posts ----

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
        if ((int)open.size() >= RoadSearchMaxCells || seen.count(cellKey(cx, cz)))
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
                const glm::vec3 eyes(pos.x, cell.y + WalkHeight + 1.3f, pos.y);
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
        for (const glm::ivec2& n : CellNeighbours)
            if (!railEdgeBetween(cell.cx, cell.cz, cell.cx + n.x, cell.cz + n.y))
                visit(cell.cx + n.x, cell.cz + n.y, i);
    }
    if (best < 0)
        return false;
    outPath.clear();
    for (int i = best; i >= 0; i = open[i].parent)
        outPath.push_back(glm::vec3(((float)open[i].cx + 0.5f) * GridCellSize, open[i].y + WalkHeight, ((float)open[i].cz + 0.5f) * GridCellSize));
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
    w.entity = Globals::world.spawnAssetFile(!guard ? CarrierPrefab : w.mage ? c_magePrefab : c_guardPrefab, at, true);
    if (w.entity)
        Globals::world.addRootEntity(w.entity);
    w.guard = guard;
}

// ---- Targets and the line of fire ----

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

// The top of the WALL-LIKE pieces in the cell - a wall, a gate, a ward, a walkway, a Watch post (-FLT_MAX: none). Any other
// building gives FLT_MAX: it always blocks.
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

// THE LINE OF FIRE (real heights, Armory.md): a ray at static bodies (buildings, walls, gates, the ground, trees, rocks).
// overLowWalls (a guard on a high place): a wall-like piece whose top is under the eyes does not block: the shot goes over it
// (the ray goes on past its cell). So a tier 2 wall needs a tier 2 walkway behind it.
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

// Nearest living enemy of `team` within `radius` (flat); null = none. sightFrom: the unit must also be in sight of that point.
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

// ---- The shot and the arrows ----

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
