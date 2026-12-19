module Game;

import Core;
import Core.glm;
import Core.Transform;
import Entity;
import :Structures;

// Network rebuild: the cell hash to the flat transport graph that Transport.cpp ticks, and the cable arm visuals.

static constexpr glm::ivec2 c_walkDirs[4] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } }; // PX NX PZ NZ: a ^ 1 = opposite

void StructureSystem::rebuildNetworks()
{
    if (!m_linksDirty)
        return;
    m_linksDirty = false;
    joinTransport(); // the job indexes the graph: join before it changes
    ProfileScope scope("Structures network rebuild", EProfileCategory::Game);
    const auto capacityIn = [&](EStructureType t, int medium) {
        return medium == 1 ? fuelCapacityOf(t) : medium == 2 ? mineralCapacityOf(t) : energyCapacityOf(t); };
    const auto centreCellOf = [](const glm::vec3& p) { // the cell whose centre is nearest (a piece's pos)
        return glm::ivec2((int)std::lround(p.x / GridCellSize - 0.5f),
                          (int)std::lround(p.z / GridCellSize - 0.5f)); };

    // 1) Union-find the BUILT cable segments over 4-neighbours of equal medium. Blueprints do not conduct.
    struct Seg { int frameIdx; glm::ivec2 cell; uint8 medium; };
    oc::vector<Seg> segs;
    oc::unordered_map<uint64, int> segAtCell; // the segment's OWN cell (under-cables included)
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        if (!isCableType(m_frame[i].type) || m_frame[i].state->blueprint)
            continue;
        const glm::ivec2 cell = centreCellOf(m_frame[i].entity->pos);
        segAtCell[cellKey(cell.x, cell.y)] = (int)segs.size();
        segs.push_back(Seg{ i, cell, (uint8)cableMediumOf(m_frame[i].type) });
    }
    oc::vector<int> parent(segs.size());
    for (int i = 0; i < (int)parent.size(); ++i)
        parent[i] = i;
    const auto find = [&](int i) { while (parent[i] != i) i = parent[i] = parent[parent[i]]; return i; };
    const auto unite = [&](int a, int b) { parent[find(a)] = find(b); };
    const auto segAt = [&](int cx, int cz) -> int {
        const auto it = segAtCell.find(cellKey(cx, cz));
        return it != segAtCell.end() ? it->second : -1; };
    for (int i = 0; i < (int)segs.size(); ++i)
        for (const glm::ivec2 d : { glm::ivec2(1, 0), glm::ivec2(0, 1) })
            if (const int n = segAt(segs[i].cell.x + d.x, segs[i].cell.y + d.y);
                n >= 0 && segs[n].medium == segs[i].medium)
                unite(i, n);

    // 2) A crossing conducts its own medium only. Each END takes three candidate cells (outward, +lateral, -lateral),
    //    scanned in a fixed order so every instance resolves identically. A fixpoint loop serves crossing chains.
    struct Cross { int frameIdx; glm::ivec2 end[2]; glm::ivec2 axis; uint8 medium; int seg = -1; }; // seg = a run member it joined
    oc::vector<Cross> crossings;
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        if (!isCrossingType(m_frame[i].type) || m_frame[i].state->blueprint)
            continue;
        const glm::ivec2 center = centreCellOf(m_frame[i].entity->pos);
        const glm::ivec2 ext = footprintExtent(m_frame[i].type, m_frame[i].entity->rot);
        const glm::ivec2 axis = ext.x == 3 ? glm::ivec2(1, 0) : glm::ivec2(0, 1);
        crossings.push_back(Cross{ i, { center - axis, center + axis }, axis,
            (uint8)crossingMediumOf(m_frame[i].type) });
    }
    const auto endCandidates = [](const Cross& c, int e, glm::ivec2 out[3])
    {
        const glm::ivec2 outward = e == 0 ? -c.axis : c.axis;
        const glm::ivec2 lateral(c.axis.y, c.axis.x);
        out[0] = c.end[e] + outward;
        out[1] = c.end[e] + lateral;
        out[2] = c.end[e] - lateral;
    };
    const auto crossAtOut = [&](const glm::ivec2& cell) -> int { // a conducting crossing whose END
        for (int c = 0; c < (int)crossings.size(); ++c)          // touches this candidate cell
        {
            if (crossings[c].seg < 0)
                continue;
            if (cell == crossings[c].end[0] || cell == crossings[c].end[1])
                return c;
        }
        return -1; };
    oc::vector<oc::pair<int, int>> crossAttach; // (seg slot, building frameIdx) via a crossing end
    for (bool changed = true; changed;)
    {
        changed = false;
        for (Cross& c : crossings)
        {
            if (c.seg >= 0)
                continue;
            const int medium = c.medium;
            oc::fixed_vector<int, 3> endRuns[2]; // run members OF THE CROSSING'S MEDIUM at each end
            int building[2] = { -1, -1 };        // first building reachable at each end
            for (int e = 0; e < 2; ++e)
            {
                glm::ivec2 cand[3];
                endCandidates(c, e, cand);
                for (const glm::ivec2& cell : cand)
                {
                    if (const int seg = segAt(cell.x, cell.y); seg >= 0)
                    {
                        if (segs[seg].medium == medium)
                            endRuns[e].push_back(seg); // another medium's cable is just in the way
                    }
                    else if (const int cc = crossAtOut(cell); cc >= 0)
                    {
                        if (crossings[cc].medium == medium)
                            endRuns[e].push_back(crossings[cc].seg);
                    }
                    else if (const auto it = m_cells.find(cellKey(cell.x, cell.y));
                        it != m_cells.end() && building[e] < 0)
                    {
                        const int idx = structureIndexById(it->second.id);
                        if (idx >= 0 && !isCableOrCrossing(m_frame[idx].type))
                            building[e] = idx;
                    }
                }
            }
            // Runs on both ends conduct. A run on one end and a building on the other attach the building.
            int chosen = -1;
            if (!endRuns[0].empty() && !endRuns[1].empty())
                chosen = endRuns[0].front();
            if (chosen < 0)
            {
                const int e = endRuns[0].empty() ? 1 : 0;
                const int far = building[1 - e];
                if (!endRuns[e].empty() && far >= 0 && capacityIn(m_frame[far].type, medium) > 0.0f)
                {
                    chosen = endRuns[e].front();
                    crossAttach.push_back({ chosen, far });
                }
            }
            if (chosen >= 0)
            {
                for (int e = 0; e < 2; ++e)
                    for (const int r : endRuns[e])
                        unite(r, chosen);
                c.seg = chosen;
                changed = true;
            }
        }
    }

    // 3) Attach the buildings with capacity in a run's medium next to it (blueprints pre-wire).
    oc::vector<oc::pair<int, int>> attachPairs; // (seg slot, building frame index)
    for (int i = 0; i < (int)segs.size(); ++i)
        for (const glm::ivec2 d : { glm::ivec2(1, 0), glm::ivec2(-1, 0), glm::ivec2(0, 1), glm::ivec2(0, -1) })
        {
            const auto it = m_cells.find(cellKey(segs[i].cell.x + d.x, segs[i].cell.y + d.y));
            if (it == m_cells.end())
                continue;
            const int idx = structureIndexById(it->second.id);
            if (idx >= 0 && !isCableOrCrossing(m_frame[idx].type)
                && capacityIn(m_frame[idx].type, segs[i].medium) > 0.0f)
                attachPairs.push_back({ i, idx });
        }
    for (const auto& [segSlot, buildingIdx] : crossAttach)
        attachPairs.push_back({ segSlot, buildingIdx });

    // 3b) A BUILT building bridges every medium it holds: two same-medium runs touching it merge.
    //     Buildings never link directly to each other, and a blueprint does not bridge.
    {
        oc::unordered_map<uint64, int> firstSlot; // (building << 2 | medium) -> first seg slot seen
        for (const auto& [segSlot, buildingIdx] : attachPairs)
        {
            if (m_frame[buildingIdx].state->blueprint)
                continue;
            const uint64 key = (uint64)buildingIdx << 2 | segs[segSlot].medium;
            const auto [it, inserted] = firstSlot.insert({ key, segSlot });
            if (!inserted)
                unite(segSlot, it->second);
        }
    }

    // 3c) Bucket the attachments by final union root, deduplicated.
    oc::unordered_map<int, oc::vector<int>> runBuildings; // union root -> building frame indices
    for (const auto& [segSlot, buildingIdx] : attachPairs)
    {
        oc::vector<int>& list = runBuildings[find(segSlot)];
        bool known = false;
        for (const int existing : list)
            known |= existing == buildingIdx;
        if (!known)
            list.push_back(buildingIdx);
    }

    // 4) The transport graph: run-contiguous nodes (segments, crossings, one junction per built building and medium),
    //    CSR edges, and port slots on the junctions. A blueprint building gets no node or slot, but gets attachedMask.
    //    Fills carry over by structure id.
    for (const TransportNode& n : m_net.nodes)
        if (!n.junction && n.fill != 0)
            m_savedFills[n.structureId] = n.fill;
    m_net.nodes.clear();
    m_net.adj.clear();
    m_net.slots.clear();
    m_net.runs.clear();
    m_net.nodeById.clear();
    m_net.dueRuns.clear();
    for (const Ref& s : m_frame)
        s.state->attachedMask = 0;
    for (const auto& [segSlot, buildingIdx] : attachPairs)
        m_frame[buildingIdx].state->attachedMask |= uint8(1u << segs[segSlot].medium);

    oc::unordered_map<int, uint32> runOfRoot;        // union root -> run index
    oc::vector<int> rootOfSeg(segs.size());
    for (int i = 0; i < (int)segs.size(); ++i)
        rootOfSeg[i] = find(i);
    oc::vector<oc::vector<int>> runSegs;             // per run: seg slots
    oc::vector<oc::vector<int>> runCross;            // per run: crossing slots
    oc::vector<oc::vector<int>> runJunctions;        // per run: building frame indices (built)
    for (int i = 0; i < (int)segs.size(); ++i)
    {
        auto [it, inserted] = runOfRoot.insert({ rootOfSeg[i], (uint32)m_net.runs.size() });
        if (inserted)
        {
            TransportRun run;
            run.medium = segs[i].medium;
            run.group = (uint8)(m_net.runs.size() % (size_t)glm::clamp(m_settings.transportSpread, 1, 8));
            m_net.runs.push_back(run);
            runSegs.emplace_back();
            runCross.emplace_back();
            runJunctions.emplace_back();
        }
        runSegs[it->second].push_back(i);
    }
    for (int c = 0; c < (int)crossings.size(); ++c)
        if (crossings[c].seg >= 0)
            runCross[runOfRoot[rootOfSeg[crossings[c].seg]]].push_back(c);
    for (const auto& [root, buildings] : runBuildings)
        for (const int b : buildings)
            if (!m_frame[b].state->blueprint)
                runJunctions[runOfRoot[root]].push_back(b);

    oc::vector<uint32> nodeOfSeg(segs.size(), UINT32_MAX);
    oc::vector<uint32> nodeOfCross(crossings.size(), UINT32_MAX);
    oc::unordered_map<uint64, uint32> junctionOf;    // (building << 2 | medium) -> node
    for (uint32 r = 0; r < (uint32)m_net.runs.size(); ++r)
    {
        TransportRun& run = m_net.runs[r];
        run.firstNode = (uint32)m_net.nodes.size();
        const auto pushNode = [&](uint32 structureId, bool junction) {
            TransportNode n;
            n.structureId = structureId;
            n.run = (uint16)r;
            n.medium = run.medium;
            n.junction = junction ? 1 : 0;
            if (!junction)
                if (const auto sf = m_savedFills.find(structureId); sf != m_savedFills.end())
                {
                    n.fill = sf->second;
                    m_savedFills.erase(sf);
                }
            m_net.nodes.push_back(n);
            return (uint32)m_net.nodes.size() - 1; };
        for (const int i : runSegs[r])
            nodeOfSeg[i] = pushNode(m_frame[segs[i].frameIdx].state->structureId, false);
        for (const int c : runCross[r])
            nodeOfCross[c] = pushNode(m_frame[crossings[c].frameIdx].state->structureId, false);
        for (const int b : runJunctions[r])
            junctionOf[(uint64)b << 2 | run.medium] = pushNode(m_frame[b].state->structureId, true);
        run.numNode = (uint32)m_net.nodes.size() - run.firstNode;
    }
    for (uint32 n = 0; n < (uint32)m_net.nodes.size(); ++n)
        if (!m_net.nodes[n].junction)
            m_net.nodeById[m_net.nodes[n].structureId] = n;

    oc::vector<oc::vector<uint32>> edges(m_net.nodes.size());
    const auto connect = [&](uint32 a, uint32 b) {
        if (a == b || a == UINT32_MAX || b == UINT32_MAX)
            return;
        for (const uint32 e : edges[a])
            if (e == b)
                return;
        edges[a].push_back(b);
        edges[b].push_back(a); };
    for (int i = 0; i < (int)segs.size(); ++i)
        for (const glm::ivec2 d : { glm::ivec2(1, 0), glm::ivec2(0, 1) })
            if (const int n = segAt(segs[i].cell.x + d.x, segs[i].cell.y + d.y);
                n >= 0 && segs[n].medium == segs[i].medium)
                connect(nodeOfSeg[i], nodeOfSeg[n]);
    for (int c = 0; c < (int)crossings.size(); ++c)
    {
        const Cross& cr = crossings[c];
        if (cr.seg < 0)
            continue;
        for (int e = 0; e < 2; ++e)
        {
            glm::ivec2 cand[3];
            endCandidates(cr, e, cand);
            for (const glm::ivec2& cell : cand)
            {
                if (const int seg = segAt(cell.x, cell.y); seg >= 0)
                {
                    if (segs[seg].medium == cr.medium)
                        connect(nodeOfCross[c], nodeOfSeg[seg]);
                }
                else if (const int cc = crossAtOut(cell); cc >= 0 && crossings[cc].medium == cr.medium)
                    connect(nodeOfCross[c], nodeOfCross[cc]);
            }
        }
    }
    // Junction edges: the attachments of a built building, and every pair of conductors touching it, so a line through
    // a building bridges. A junction is a pure port: it accepts cells only while a slot on it wants some.
    oc::unordered_map<uint64, oc::vector<uint32>> touching; // (building << 2 | medium) -> conductor nodes
    for (const auto& [segSlot, buildingIdx] : attachPairs)
    {
        if (m_frame[buildingIdx].state->blueprint)
            continue;
        const uint64 key = (uint64)buildingIdx << 2 | segs[segSlot].medium;
        if (const auto it = junctionOf.find(key); it != junctionOf.end())
            connect(it->second, nodeOfSeg[segSlot]);
        touching[key].push_back(nodeOfSeg[segSlot]);
    }
    for (const auto& [segSlot, buildingIdx] : crossAttach)
    {
        if (m_frame[buildingIdx].state->blueprint)
            continue;
        // Crossings are few, so a scan finds the one that attached this building.
        const uint64 key = (uint64)buildingIdx << 2 | segs[segSlot].medium;
        const auto it = junctionOf.find(key);
        for (int c = 0; c < (int)crossings.size(); ++c)
            if (crossings[c].seg == segSlot)
            {
                if (it != junctionOf.end())
                    connect(it->second, nodeOfCross[c]);
                touching[key].push_back(nodeOfCross[c]);
            }
    }
    for (const auto& [key, nodes] : touching)
        for (size_t a = 0; a < nodes.size(); ++a)
            for (size_t b = a + 1; b < nodes.size(); ++b)
                connect(nodes[a], nodes[b]);
    for (uint32 n = 0; n < (uint32)m_net.nodes.size(); ++n)
    {
        TransportNode& node = m_net.nodes[n];
        node.adjFirst = (uint32)m_net.adj.size();
        node.adjCount = (uint32)edges[n].size();
        for (const uint32 e : edges[n])
            m_net.adj.push_back({ e, UINT32_MAX });
        // Out-rate per sub-step. A junction scales with its degree; the cable stays the bottleneck.
        const float perSub = m_settings.cableThroughput[glm::min((int)node.medium, 2)]
            / (glm::max(m_settings.transportTickHz, 1.0f) * (float)glm::max(m_settings.transportSubsteps, 1));
        node.rateFp = (uint32)glm::max(perSub * 1024.0f * (node.junction ? (float)glm::max(node.adjCount, 1u) : 1.0f), 1.0f);
    }
    for (uint32 n = 0; n < (uint32)m_net.nodes.size(); ++n)
    {
        const TransportNode& node = m_net.nodes[n];
        for (uint32 a = 0; a < node.adjCount; ++a)
        {
            TransportAdj& adj = m_net.adj[node.adjFirst + a];
            const TransportNode& other = m_net.nodes[adj.node];
            for (uint32 b = 0; b < other.adjCount; ++b)
                if (m_net.adj[other.adjFirst + b].node == n)
                {
                    adj.reverse = other.adjFirst + b;
                    break;
                }
        }
    }
    // Slots: one per junction, in node order, so a node's slots are contiguous.
    for (uint32 n = 0; n < (uint32)m_net.nodes.size(); ++n)
    {
        TransportNode& node = m_net.nodes[n];
        if (!node.junction)
            continue;
        node.slotFirst = (uint32)m_net.slots.size();
        const int idx = structureIndexById(node.structureId);
        if (idx >= 0)
            addTransportSlot(idx, node.medium, n);
        node.slotCount = (uint32)m_net.slots.size() - node.slotFirst;
    }
    m_net.outAdj.assign(m_net.adj.size(), 0);
    m_net.outSlot.assign(m_net.slots.size(), 0);
    m_net.inSlot.assign(m_net.slots.size(), 0);
    m_net.bfsQueue.assign(m_net.nodes.size(), 0);
    m_settings.statTransportNodes = (int)m_net.nodes.size();

    // Walkway picks first: a deck's tilt reads whether its neighbour is a deck or stairs.
    for (const Ref& s : m_frame)
        if (s.type == EStructureType::Walkway)
        {
            s.walkWant = walkwayModeOf(s);
            s.walkLaddersWant = s.walkWant == -1 ? walkwayLaddersOf(s) : (uint8)0;
        }
    solveWalkwayDecks();
    for (const Ref& s : m_frame)
        updateArms(s);
    // THE LADDERS: the registry the road graph (roadStepOpen) and the player's lift read.
    m_ladders.clear();
    m_ladderEdges.clear();
    for (const Ref& s : m_frame)
        if (s.type == EStructureType::Walkway && s.walkLadders != 0)
        {
            const int cx = (int)std::lround(s.entity->pos.x / GridCellSize - 0.5f);
            const int cz = (int)std::lround(s.entity->pos.z / GridCellSize - 0.5f);
            for (int a = 0; a < 4; ++a)
                if (s.walkLadders & (1u << a))
                {
                    Ladder ladder;
                    ladderEnds(s, a, ladder.top, ladder.bottom);
                    ladder.out = glm::vec2(c_walkDirs[a]);
                    m_ladders.push_back(ladder);
                    m_ladderEdges.insert(ladderEdgeKey(cx, cz, cx + c_walkDirs[a].x, cz + c_walkDirs[a].y));
                }
        }
    ++m_layoutVersion; // walkway pieces change road heights: the carriers' road graph is stale
}

// A walkway's piece: a DECK, or STAIRS down to a road piece one LEVEL lower (Walkway.md). A root entity of its own,
// because the stairs are tilted, which a structure's own collider cannot be.

int StructureSystem::walkLevelAt(int cx, int cz) const
{
    const int seg = cableSegmentAt(cx, cz, /*builtOnly*/ false);
    if (seg < 0)
        return -1;
    const Ref& n = m_frame[seg];
    if (n.type == EStructureType::Walkway)
        return (int)n.state->tier + 1;
    return cableMediumOf(n.type) == 2 ? 0 : -1;
}

// STAIRS toward a side whose road piece is ONE level lower (a road for a tier 1 walkway, a walkway of the tier below), when
// the stairs continue the walkway's line (a walkway of its own level on the opposite side) or it has no neighbour of its level.
int8 StructureSystem::walkwayModeOf(const Ref& s) const
{
    if (s.state->blueprint)
        return -2;
    int8 want = -1;
    const int cx = (int)std::lround(s.entity->pos.x / GridCellSize - 0.5f);
    const int cz = (int)std::lround(s.entity->pos.z / GridCellSize - 0.5f);
    const int level = (int)s.state->tier + 1;
    bool lower[4] = {}, same[4] = {};
    bool anySame = false;
    for (int a = 0; a < 4; ++a)
    {
        const int n = walkLevelAt(cx + c_walkDirs[a].x, cz + c_walkDirs[a].y);
        lower[a] = n >= 0 && n == level - 1;
        same[a] = n == level;
        anySame |= same[a];
    }
    for (int a = 0; a < 4 && want < 0; ++a)
        if (lower[a] && (same[a ^ 1] || !anySame))
            want = (int8)a;
    return want;
}

// A deck's LADDERS: every side whose road piece is two or more levels lower.
uint8 StructureSystem::walkwayLaddersOf(const Ref& s) const
{
    const int cx = (int)std::lround(s.entity->pos.x / GridCellSize - 0.5f);
    const int cz = (int)std::lround(s.entity->pos.z / GridCellSize - 0.5f);
    const int level = (int)s.state->tier + 1;
    uint8 sides = 0;
    for (int a = 0; a < 4; ++a)
        if (const int n = walkLevelAt(cx + c_walkDirs[a].x, cz + c_walkDirs[a].y); n >= 0 && n <= level - 2)
            sides |= (uint8)(1u << a);
    return sides;
}

uint64 StructureSystem::ladderEdgeKey(int ax, int az, int bx, int bz)
{
    // The cell with the lower coordinate and the axis: the same key from either side.
    const bool alongX = az == bz;
    const int lx = glm::min(ax, bx), lz = glm::min(az, bz);
    return cellKey(lx, lz) ^ (alongX ? 0ull : 0x8000000000000000ull);
}

// The ladder on deck side `side`: its top on the deck at the edge, its bottom at the lower cell's walk height (feet).
void StructureSystem::ladderEnds(const Ref& s, int side, glm::vec3& top, glm::vec3& bottom) const
{
    const glm::vec2 dir(c_walkDirs[side]);
    const glm::vec3 edge = s.entity->pos + glm::vec3(dir.x, 0.0f, dir.y) * (GridCellSize * 0.5f);
    const float deckTop = s.entity->pos.y + s.walkLift + glm::dot(s.walkSlope, dir) * (GridCellSize * 0.5f) - 0.1f;
    top = glm::vec3(edge.x, deckTop, edge.z);
    const int cx = (int)std::lround(s.entity->pos.x / GridCellSize - 0.5f);
    const int cz = (int)std::lround(s.entity->pos.z / GridCellSize - 0.5f);
    float lowY = s.entity->pos.y - spawnHeightOf(EStructureType::Walkway); // (the ground: no road piece found)
    if (const int seg = cableSegmentAt(cx + c_walkDirs[side].x, cz + c_walkDirs[side].y, /*builtOnly*/ false); seg >= 0)
    {
        const Ref& n = m_frame[seg];
        lowY = n.type == EStructureType::Walkway ? n.entity->pos.y + tierLift(n) - 0.1f // a deck's walk top
            : n.entity->pos.y - spawnHeightOf(n.type) + 0.05f;                         // a road piece's top
    }
    bottom = glm::vec3(edge.x, lowY, edge.z);
}

void StructureSystem::dropWalkPieces(const Ref& s)
{
    for (EntityPtr* piece : { &s.walkPiece, &s.walkLegs, &s.walkSupport, &s.walkSupportLegs })
        if (*piece)
        {
            Globals::world.removeRootEntity(piece->get());
            *piece = EntityPtr();
        }
    for (const EntityPtr& rung : s.ladderPieces)
        if (rung)
            Globals::world.removeRootEntity(rung.get());
    s.ladderPieces.clear();
}

// Each deck is a plane (centre height + slope in X and Z), solved for all decks at once by Jacobi steps, so the
// result does not depend on roster order (Walkway.md: the deck tilts).
void StructureSystem::solveWalkwayDecks()
{
    constexpr float c_walkMaxStep = 1.2f;
    constexpr int c_walkIterations = 8;
    constexpr float half = GridCellSize * 0.5f;
    static constexpr glm::vec2 c_dir2[4] = { { 1.0f, 0.0f }, { -1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, -1.0f } };
    struct Deck { int ref; float h; int nb[4]; float hard[4]; bool isHard[4]; float c; glm::vec2 s; };
    oc::vector<int> slotOf(m_frame.size(), -1);
    oc::vector<Deck> decks;
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        const Ref& s = m_frame[i];
        s.walkLiftWant = 0.0f;
        s.walkSlopeWant = glm::vec2(0.0f);
        if (s.type != EStructureType::Walkway || s.walkWant != -1)
            continue;
        slotOf[i] = (int)decks.size();
        const float h = s.entity->pos.y + tierLift(s); // the tier's deck height (in origin units)
        decks.push_back(Deck{ i, h, { -1, -1, -1, -1 }, {}, {}, h, glm::vec2(0.0f) });
    }
    if (decks.empty())
        return;
    for (Deck& d : decks)
    {
        const Ref& s = m_frame[d.ref];
        const int cx = (int)std::lround(s.entity->pos.x / GridCellSize - 0.5f);
        const int cz = (int)std::lround(s.entity->pos.z / GridCellSize - 0.5f);
        for (int a = 0; a < 4; ++a)
        {
            // A built WARD's top is a hard edge at its own height, like a stairs' top. The Watch post's is not (it is no road:
            // the deck keeps its own height next to it).
            if (const auto it = m_cells.find(cellKey(cx + c_walkDirs[a].x, cz + c_walkDirs[a].y)); it != m_cells.end())
                if (const int ward = structureIndexById(it->second.id); ward >= 0 && isTowerTopType(m_frame[ward].type) && !m_frame[ward].state->blueprint)
                {
                    const float top = wardTopY(m_frame[ward]);
                    if (m_frame[ward].type != EStructureType::WatchPost && glm::abs(top - d.h) <= c_walkMaxStep)
                    {
                        d.isHard[a] = true;
                        d.hard[a] = top; // in deck-origin units (0.1 over the walk surface)
                    }
                    continue;
                }
            const int seg = cableSegmentAt(cx + c_walkDirs[a].x, cz + c_walkDirs[a].y, /*builtOnly*/ true);
            if (seg < 0 || m_frame[seg].type != EStructureType::Walkway)
                continue;
            const Ref& n = m_frame[seg];
            const float nh = n.entity->pos.y + tierLift(n);
            if (glm::abs(nh - d.h) > c_walkMaxStep) // another level: a step (stairs or a ladder join them)
                continue;
            if (n.walkWant == -1)
                d.nb[a] = slotOf[seg];
            else if (n.walkWant == a) // its stairs go down away from us: its top is a hard edge
            {
                d.isHard[a] = true;
                d.hard[a] = nh;
            }
        }
    }
    const auto edgeOf = [&](const Deck& d, int a) { return d.c + glm::dot(d.s, c_dir2[a]) * half; };
    oc::vector<Deck> next = decks;
    for (int iter = 0; iter < c_walkIterations; ++iter)
    {
        for (size_t k = 0; k < decks.size(); ++k)
        {
            const Deck& d = decks[k];
            float e[4];
            bool met[4];
            for (int a = 0; a < 4; ++a)
            {
                met[a] = d.isHard[a] || d.nb[a] >= 0;
                e[a] = d.isHard[a] ? d.hard[a] : d.nb[a] >= 0 ? 0.5f * (edgeOf(d, a) + edgeOf(decks[(size_t)d.nb[a]], a ^ 1)) : d.h;
            }
            const float wX = met[0] || met[1] ? (d.isHard[0] || d.isHard[1] ? 4.0f : 1.0f) : 0.0f;
            const float wZ = met[2] || met[3] ? (d.isHard[2] || d.isHard[3] ? 4.0f : 1.0f) : 0.0f;
            const float centre = wX + wZ > 0.0f ? (wX * 0.5f * (e[0] + e[1]) + wZ * 0.5f * (e[2] + e[3])) / (wX + wZ) : d.h;
            const auto slopeOf = [&](int p, int n)
            {
                return d.isHard[p] ? (e[p] - centre) / half : d.isHard[n] ? (centre - e[n]) / half : (e[p] - e[n]) / GridCellSize;
            };
            next[k].c = centre;
            next[k].s = glm::vec2(slopeOf(0, 1), slopeOf(2, 3));
        }
        oc::swap(decks, next);
    }
    for (const Deck& d : decks)
    {
        m_frame[d.ref].walkLiftWant = d.c - m_frame[d.ref].entity->pos.y; // over the origin: the tier's height + the tilt
        m_frame[d.ref].walkSlopeWant = d.s;
    }
}

void StructureSystem::updateWalkway(const Ref& s)
{
    const int8 want = s.walkWant;
    const float lift = s.walkLiftWant;
    const glm::vec2 slope = s.walkSlopeWant;
    const uint8 ladders = want == -1 ? s.walkLaddersWant : (uint8)0;
    const bool samePose = want != -1 || (glm::abs(lift - s.walkLift) < 1e-3f && glm::all(glm::lessThan(glm::abs(slope - s.walkSlope), glm::vec2(1e-4f))));
    if (want == s.walkDir && samePose && s.walkTierShown == s.state->tier && s.walkLadders == ladders)
        return;
    invalidateSnowSite(s, /*hide*/ true); // the deck or stairs top changed: its snow caps go now
    dropWalkPieces(s);
    s.walkDir = want;
    s.walkLift = lift;
    s.walkSlope = slope;
    s.walkTierShown = s.state->tier;
    s.walkLadders = ladders;
    if (want == -2)
        return;
    // THE TIER: the deck's collider and its legs reach the ground from TierStep per tier higher (a prefab per tier).
    static constexpr const char* c_decks[3] = { "Entities/Game/walkwayDeck.pre", "Entities/Game/walkwayDeck2.pre", "Entities/Game/walkwayDeck3.pre" };
    static constexpr const char* c_legs[3] = { "Entities/Game/walkwayLegs.pre", "Entities/Game/walkwayLegs2.pre", "Entities/Game/walkwayLegs3.pre" };
    const int tier = glm::min((int)s.state->tier, MaxTier);
    const auto spawnRoot = [](const char* path, const Transform& at)
    {
        EntityPtr e = Globals::world.spawnAssetFile(path, at, true);
        if (e)
            Globals::world.addRootEntity(e);
        return e;
    };
    if (want == -1)
    {
        // Tilt the deck to the plane's normal. A static body does not follow a moved entity, so a new tilt respawns the piece.
        const glm::vec3 normal = glm::normalize(glm::vec3(-slope.x, 1.0f, -slope.y));
        const glm::vec3 axis = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), normal);
        const float sinAngle = glm::length(axis);
        const glm::quat tilt = sinAngle > 1e-5f ? glm::angleAxis(std::asin(glm::min(sinAngle, 1.0f)), axis / sinAngle) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        s.walkPiece = Globals::world.spawnAssetFile(c_decks[tier], Transform(s.entity->pos + glm::vec3(0.0f, lift, 0.0f), 1.0f, tilt), true);
        // The legs stay upright; each moves to the tilted ledger above it (lift holds the tier's height: the legs' prefab
        // is the tier's, its longer legs reach the ground from there).
        s.walkLegs = Globals::world.spawnAssetFile(c_legs[tier], Transform(s.entity->pos, 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)), true);
        if (s.walkLegs)
        {
            const float legLift = lift - TierStep * (float)tier; // the tier's prefab stands at its own height already
            if (const SceneComponent* scene = getComponent<SceneComponent>(s.walkLegs.get()))
                for (const EntityPtr& leg : scene->children)
                    leg->pos.y += legLift + glm::dot(slope, glm::vec2(leg->pos.x, leg->pos.z));
            Globals::world.addRootEntity(s.walkLegs);
        }
        // A GUN ON THE DECK (it rides the cell's underId) stands on the deck's new height: an upgrade or a new tilt lifts it
        // (cannonStandY's height). Its static body does not follow a moved entity: it is teleported along.
        {
            const int cx = (int)std::lround(s.entity->pos.x / GridCellSize - 0.5f);
            const int cz = (int)std::lround(s.entity->pos.z / GridCellSize - 0.5f);
            const auto it = m_cells.find(cellKey(cx, cz));
            const int gun = it != m_cells.end() && it->second.underId != 0 ? structureIndexById(it->second.underId) : -1;
            if (gun >= 0 && isGunType(m_frame[gun].type) && !m_frame[gun].onShip)
            {
                const Ref& g = m_frame[gun];
                const float y = s.entity->pos.y + lift - spawnHeightOf(s.type) + WalkwayDeckHeight + spawnHeightOf(g.type);
                if (glm::abs(g.entity->pos.y - y) > 1e-3f)
                {
                    invalidateSnowSite(g, /*hide*/ true);
                    g.entity->pos.y = y;
                    if (const PhysicsComponent* pc = getComponent<PhysicsComponent>(g.entity))
                        Globals::physics.teleportBody(pc->body, g.entity->pos, g.entity->rot);
                }
            }
        }
        // THE LADDERS: 2 m segments against the deck's side, from the lower cell's walk height up to the deck's edge. Stacked
        // DOWN from the edge, so the top one ends there; on a slope the height is no whole number of segments, so the lowest
        // one stands on the foot and overlaps the one above it (one segment alone: from the edge down).
        constexpr float c_segment = 2.0f;
        for (int a = 0; a < 4; ++a)
        {
            if (!(ladders & (1u << a)))
                continue;
            glm::vec3 top, bottom;
            ladderEnds(s, a, top, bottom);
            const glm::vec2 d(c_walkDirs[a]);
            const glm::quat yaw = glm::angleAxis(std::atan2(d.x, d.y), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::vec3 face(top.x + d.x * 0.08f, 0.0f, top.z + d.y * 0.08f);
            const int segments = glm::max((int)std::ceil((top.y - bottom.y) / c_segment - 0.05f), 1);
            for (int k = 0; k < segments; ++k)
            {
                const bool foot = k == segments - 1 && segments > 1;
                const float centreY = foot ? bottom.y + 0.5f * c_segment : top.y - 0.5f * c_segment - c_segment * (float)k;
                if (EntityPtr rung = spawnRoot("Entities/Game/walkwayLadder.pre", Transform(glm::vec3(face.x, centreY, face.z), 1.0f, yaw)))
                    s.ladderPieces.push_back(oc::move(rung));
            }
        }
    }
    else
    {
        // Stairs: origin at the middle of the slope, +Z down the slope - from the tier's deck height down one level.
        const glm::vec2 d(c_walkDirs[want]);
        const glm::quat yaw = glm::angleAxis(std::atan2(d.x, d.y), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::quat pitch = glm::angleAxis(std::atan2(WalkwayDeckHeight, GridCellSize), glm::vec3(1.0f, 0.0f, 0.0f));
        const glm::vec3 mid = s.entity->pos - glm::vec3(0.0f, spawnHeightOf(s.type) - WalkwayDeckHeight * 0.5f - TierStep * (float)tier, 0.0f);
        s.walkPiece = Globals::world.spawnAssetFile("Entities/Game/walkwayStairs.pre", Transform(mid, 1.0f, yaw * pitch), true);
        // High stairs stand on a deck of the level below (its legs and its collider to the ground: nothing gets under them).
        if (tier > 0)
        {
            const Transform below(s.entity->pos + glm::vec3(0.0f, TierStep * (float)(tier - 1), 0.0f), 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            s.walkSupport = spawnRoot(c_decks[tier - 1], below);
            s.walkSupportLegs = spawnRoot(c_legs[tier - 1], Transform(s.entity->pos, 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
        }
    }
    if (s.walkPiece)
        Globals::world.addRootEntity(s.walkPiece);
}

void StructureSystem::updateArms(const Ref& s)
{
    if (s.type == EStructureType::Walkway)
        updateWalkway(s);
    static constexpr glm::ivec2 dirs[4] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } }; // PX NX PZ NZ
    const int cx = (int)std::lround(s.entity->pos.x / GridCellSize - 0.5f);
    const int cz = (int)std::lround(s.entity->pos.z / GridCellSize - 0.5f);
    if (!isCableType(s.type))
        return;
    const int medium = cableMediumOf(s.type);
    for (int a = 0; a < 4; ++a)
    {
        if (!s.arms[a])
            continue;
        // An arm shows toward anything the segment visually joins (adjacency, not conduction).
        bool on = false;
        const int nx = cx + dirs[a].x, nz = cz + dirs[a].y;
        if (const int seg = cableSegmentAt(nx, nz, /*builtOnly*/ false);
            seg >= 0 && cableMediumOf(m_frame[seg].type) == medium)
            on = true;
        else if (const auto it = m_cells.find(cellKey(nx, nz)); it != m_cells.end())
        {
            // A same-medium crossing - on top, or an end bridged under another crossing's middle.
            for (const uint32 id : { it->second.id, it->second.underId })
                if (const int idx = id != 0 ? structureIndexById(id) : -1;
                    idx >= 0 && crossingMediumOf(m_frame[idx].type) == medium)
                    on = true;
            const int idx = structureIndexById(it->second.id);
            if (!on && idx >= 0 && !isCableOrCrossing(m_frame[idx].type))
            {
                const EStructureType t = m_frame[idx].type;
                const float cap = medium == 1 ? fuelCapacityOf(t)
                                : medium == 2 ? mineralCapacityOf(t) : energyCapacityOf(t);
                on = cap > 0.0f;
            }
        }
        s.arms[a]->setEnabled(on && !s.state->rubble);
    }
}
