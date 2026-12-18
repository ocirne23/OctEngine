module Game;

import Core;
import Core.glm;
import Entity;
import :Structures;

// THE ROAD (Carriers.md "The road"): what a cell offers a walker, the cached road graph, and the road searches. Every walker
// (carriers, harvest workers, guards, crews) walks paths from here.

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
        for (const glm::ivec2& n : CellNeighbours)
            road = road || (!railEdgeBetween(cx, cz, cx + n.x, cz + n.y) && roadAt(cx + n.x, cz + n.y, y));
    });
    return road;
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

// ---- The road graph and its searches ----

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
        const int nx = cx + CellNeighbours[d].x, nz = cz + CellNeighbours[d].y;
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
        if (node < 0 || (int)open.size() >= RoadSearchMaxCells || scratch.stamp[node] == scratch.gen)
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
            for (const glm::ivec2& n : CellNeighbours)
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
        outPath.push_back(glm::vec3(((float)node.cx + 0.5f) * GridCellSize, node.y + WalkHeight, ((float)node.cz + 0.5f) * GridCellSize));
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

bool StructureSystem::walkerStep(const Walker& w, const glm::vec3& here, float distance, glm::vec3& outPos, glm::vec3& outDir)
{
    return GameWalkerComponent::walkLeg(w.path.data(), (uint32)w.path.size(), here, distance, outPos, outDir);
}
