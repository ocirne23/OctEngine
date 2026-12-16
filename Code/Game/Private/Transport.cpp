module Game;

import Core;
import Core.glm;
import Entity;
import Threading;
import Settings;
import :Structures;

// Cable transport tick (see Transport.md): inject / apply at the boundary on main, the job per run.

// Port role of a building type in a medium.
StructureSystem::ETransportRole StructureSystem::transportRoleOf(EStructureType t, int medium)
{
    using R = ETransportRole;
    switch (medium)
    {
    case 0: // energy
        if (t == EStructureType::Generator || t == EStructureType::Solar) return R::Producer;
        if (t == EStructureType::Battery || t == EStructureType::Base || t == EStructureType::Lens) return R::Storage;
        return R::Consumer;
    case 1: // fuel
        if (t == EStructureType::Lumberyard) return R::Producer;
        if (t == EStructureType::FuelTank || t == EStructureType::MineralSilo) return R::Storage;
        return R::Consumer;
    case 2: // minerals
        if (t == EStructureType::Quarry || t == EStructureType::Fabricator) return R::Producer;
        if (t == EStructureType::Base || t == EStructureType::MineralSilo) return R::Storage;
        return R::Consumer;
    case GoodFood: // food (carriers only)
        if (t == EStructureType::Farm) return R::Producer;
        if (t == EStructureType::MineralSilo || t == EStructureType::Base) return R::Storage;
        return R::Consumer;
    default: // munitions (carriers only)
        if (t == EStructureType::AmmoWorks) return R::Producer;
        if (t == EStructureType::AmmoStore) return R::Storage;
        return R::Consumer;
    }
}

void StructureSystem::addTransportSlot(int buildingIdx, int medium, uint32 node)
{
    const Ref& ref = m_frame[buildingIdx];
    TransportSlot slot;
    slot.state = ref.state;
    slot.node = node;
    slot.medium = (uint8)medium;
    slot.role = transportRoleOf(ref.type, medium);
    // METERED: the cable intake is the turret's fire cadence, however many segments feed the junction.
    if (medium == 0 && ref.type == EStructureType::Turret)
        slot.intakePerSec = Globals::settings.game.structureParams.turretShotEnergy
            / glm::max(Globals::settings.game.structureParams.turretFireInterval, 1e-3f);
    else if (medium == 0 && isWardType(ref.type))
        slot.intakePerSec = glm::max(m_settings.wardIntake, 1e-3f); // the ward's refill limit (0 = unmetered here)
    m_net.slots.push_back(slot);
}

// ---------------------------------------------------------------- the boundary (main thread)

void StructureSystem::transportInject(const TransportRun& run)
{
    const float period = transportTickPeriod();
    const float cellsPerSeg = (float)cellsPerSegmentOf(run.medium);
    const int substeps = glm::max(m_settings.transportSubsteps, 1);
    for (uint32 n = run.firstNode; n < run.firstNode + run.numNode; ++n)
    {
        const TransportNode& node = m_net.nodes[n];
        if (!node.junction)
            continue;
        // Most this port moves per tick (+1 so a fractional rate still moves); also caps a storage's reserve.
        const int maxPerTick = (int)((uint64)node.rateFp * (uint64)substeps / 1024u) + 1;
        for (uint32 s = node.slotFirst; s < node.slotFirst + node.slotCount; ++s)
        {
            TransportSlot& slot = m_net.slots[s];
            slot.supply = slot.demand = slot.taken = slot.given = slot.reserved = 0;
            GameStructureComponent* c = slot.state;
            if (!c || c->blueprint)
                continue;
            const int m = slot.medium;
            if (m != 0 ? m_settings.carriers : m_settings.lightBeams)
                continue; // wood and stone go by carrier (Carriers.cpp), light on beams (Light.cpp): these ports offer nothing
            const float cap = c->capacity[m];
            if (cap <= 0.0f)
                continue;
            // A storage offers only its free port space: a reserve the network cannot move must not leave the store.
            const int portSpace = glm::max((int)cellsPerSeg - (int)node.fill, 0);
            const auto push = [&](bool reserve) {
                int cells = glm::min((int)std::floor(glm::max(c->store[m], 0.0f)), maxPerTick);
                if (reserve)
                    cells = glm::min(cells, portSpace);
                if (cells <= 0)
                    return;
                slot.supply = cells;
                if (reserve)
                {
                    c->store[m] -= (float)cells;
                    slot.reserved = cells;
                } };
            const auto pull = [&](bool metered) {
                int cells = (int)std::floor(glm::max(cap - c->store[m], 0.0f));
                if (metered && slot.intakePerSec > 0.0f)
                {
                    // Accrues only with headroom; the cap max(1, perTick) lets a sub-cell rate reach one cell.
                    const float perTick = slot.intakePerSec * period;
                    if (cells > 0)
                        slot.intakeCarry = glm::min(slot.intakeCarry + perTick, glm::max(1.0f, perTick));
                    const int allowed = (int)std::floor(slot.intakeCarry);
                    slot.intakeCarry -= (float)allowed;
                    cells = glm::min(cells, allowed);
                }
                else
                    cells = glm::min(cells, maxPerTick);
                slot.demand = glm::max(cells, 0); };
            switch (slot.role)
            {
            case ETransportRole::Producer: push(false); break;
            case ETransportRole::Consumer: pull(true); break;
            case ETransportRole::Storage:
            {
                // Price = mean fill of the neighbours, never the junction (its own pushes would flip the mode).
                // Hysteresis: the mode holds until the opposite mark is crossed.
                float fill = 0.0f;
                if (node.adjCount > 0)
                {
                    for (uint32 a = 0; a < node.adjCount; ++a)
                        fill += (float)m_net.nodes[m_net.adj[node.adjFirst + a].node].fill;
                    fill /= (float)node.adjCount * cellsPerSeg;
                }
                if (fill >= m_settings.storageHighMark)
                    slot.storageMode = 1;
                else if (fill <= m_settings.storageLowMark)
                    slot.storageMode = -1;
                if (slot.storageMode > 0)
                    pull(false);
                else if (slot.storageMode < 0)
                    push(true);
                break;
            }
            }
        }
    }
}

void StructureSystem::transportApplyBoundary()
{
    ProfileScope scope("Transport apply", EProfileCategory::Game);
    for (const uint32 r : m_net.dueRuns)
    {
        const TransportRun& run = m_net.runs[r];
        for (uint32 n = run.firstNode; n < run.firstNode + run.numNode; ++n)
        {
            const TransportNode& node = m_net.nodes[n];
            for (uint32 s = node.slotFirst; s < node.slotFirst + node.slotCount; ++s)
            {
                TransportSlot& slot = m_net.slots[s];
                GameStructureComponent* c = slot.state;
                if (!c)
                    continue;
                const int m = slot.medium;
                // Refund unused reserve, add delivered cells. The clamp: a self-generating storage (the Base) can overshoot.
                c->store[m] += (float)(slot.reserved - slot.taken) + (float)slot.given;
                c->store[m] = glm::clamp(c->store[m], 0.0f, glm::max(c->capacity[m], 0.0f));
                const int asked = slot.role == ETransportRole::Producer || (slot.role == ETransportRole::Storage && slot.reserved > 0)
                    ? slot.taken + slot.supply : slot.given + slot.demand;
                const int served = slot.role == ETransportRole::Producer || (slot.role == ETransportRole::Storage && slot.reserved > 0)
                    ? slot.taken : slot.given;
                const float util = asked > 0 ? (float)served / (float)asked : 1.0f;
                c->flowUtil += (util - c->flowUtil) * 0.5f;
                slot.reserved = slot.supply = slot.demand = 0;
            }
        }
    }
    m_net.dueRuns.clear();
}

void StructureSystem::joinTransport()
{
    if (!m_transportKicked)
        return;
    {
        ProfileScope scope("Transport join", EProfileCategory::Wait);
        Globals::jobSystem.wait(m_transportCounter);
    }
    m_transportKicked = false;
    transportApplyBoundary();
}

void StructureSystem::kickTransport()
{
    if (m_transportKicked || m_net.runs.empty())
        return;
    const float period = transportTickPeriod();
    const int spread = glm::clamp(m_settings.transportSpread, 1, 8);
    // Stagger groups: group g ticks at phase g/spread of the period.
    if (m_transportTickIndex == 0)
        for (int g = 0; g < 8; ++g)
            m_transportGroupNext[g] = m_transportTime + period * (float)g / (float)spread;
    uint32 dueMask = 0;
    for (int g = 0; g < spread; ++g)
        if (m_transportTime >= m_transportGroupNext[g])
        {
            dueMask |= 1u << g;
            m_transportGroupNext[g] = glm::max(m_transportGroupNext[g] + period, m_transportTime);
        }
    if (dueMask == 0)
        return;
    ++m_transportTickIndex;
    m_settings.statTransportTicks = (int)m_transportTickIndex;
    m_net.dueRuns.clear();
    {
        ProfileScope scope("Transport inject", EProfileCategory::Game);
        for (uint32 r = 0; r < (uint32)m_net.runs.size(); ++r)
        {
            const TransportRun& run = m_net.runs[r];
            if ((dueMask & (1u << (run.group % (uint8)spread))) == 0)
                continue;
            m_net.dueRuns.push_back(r);
            const float avgAlpha = glm::min(period / 2.0f, 1.0f);
            for (uint32 n = run.firstNode; n < run.firstNode + run.numNode; ++n)
            {
                TransportNode& node = m_net.nodes[n];
                node.movedAvg += ((float)node.moved * m_settings.transportTickHz - node.movedAvg) * avgAlpha;
                node.moved = 0;
            }
            transportInject(run);
        }
    }
    if (m_net.dueRuns.empty())
        return;
    Globals::jobSystem.submit([this] { transportTick(); },
        { "Transport tick", EProfileCategory::Game }, EJobPriority::Normal, &m_transportCounter);
    m_transportKicked = true;
}

// ---------------------------------------------------------------- the job

void StructureSystem::transportTick()
{
    TransportNet& net = m_net;
    const int cellsPerSegOf[3] = { cellsPerSegmentOf(0), cellsPerSegmentOf(1), cellsPerSegmentOf(2) };
    const int substeps = glm::max(m_settings.transportSubsteps, 1);
    // One pass over a run's nodes: inline below 1024 nodes, else fanned out per node.
    const auto forRunNodes = [&](const TransportRun& run, const char* name, auto&& fn)
    {
        if (run.numNode < 1024)
        {
            for (uint32 n = run.firstNode; n < run.firstNode + run.numNode; ++n)
                fn(n);
        }
        else
            Globals::jobSystem.parallelFor(run.firstNode, run.firstNode + run.numNode, 256u,
                JobProfile{ name, EProfileCategory::Game }, [&](uint32 begin, uint32 end)
            {
                for (uint32 n = begin; n < end; ++n)
                    fn(n);
            });
    };

    // OFFER: owner-only writes (this node's out/in scratch and carry).
    const auto offer = [&](uint32 n)
    {
        TransportNode& node = net.nodes[n];
        const int cellsPerSeg = cellsPerSegOf[glm::min((int)node.medium, 2)];
        const uint32 carryCap = glm::max(node.rateFp * (uint32)substeps * 2u, 2048u);
        node.carryFp = glm::min(node.carryFp + node.rateFp, carryCap);
        int budget = (int)(node.carryFp >> 10);
        int remaining = (int)node.fill;
        int outTotal = 0;
        // 1) own slots' demand
        if (node.slotCount > 0 && remaining > 0 && budget > 0)
        {
            int totalDemand = 0;
            for (uint32 s = node.slotFirst; s < node.slotFirst + node.slotCount; ++s)
                totalDemand += net.slots[s].demand;
            int give = glm::min(glm::min(totalDemand, remaining), budget);
            for (uint32 k = 0; k < node.slotCount && give > 0; ++k)
            {
                const uint32 s = node.slotFirst + (node.rotate + k) % node.slotCount;
                TransportSlot& slot = net.slots[s];
                const int part = glm::min(slot.demand, give);
                net.outSlot[s] = (uint16)part;
                slot.demand -= part;
                slot.given += part;
                give -= part;
                remaining -= part;
                budget -= part;
                outTotal += part;
            }
        }
        // 2) FORWARD: downhill on the demand field, else fill uphill on the supply field (cables only).
        if (node.adjCount > 0 && remaining > 0 && budget > 0)
        {
            bool fillMode = false;
            const auto spaceAt = [&](uint32 a) {
                const TransportNode& to = net.nodes[net.adj[node.adjFirst + a].node];
                if (fillMode ? (to.junction || to.sdist <= node.sdist || to.sdist == 0xFFFF)
                             : (node.dist == 0xFFFF || to.dist >= node.dist))
                    return 0;
                return glm::max(cellsPerSeg - (int)to.fill, 0); };
            int total = 0;
            for (uint32 a = 0; a < node.adjCount; ++a)
                total += spaceAt(a);
            if (total == 0 && node.sdist != 0xFFFF)
            {
                fillMode = true;
                for (uint32 a = 0; a < node.adjCount; ++a)
                    total += spaceAt(a);
            }
            if (total > 0)
            {
                const int move = glm::min(glm::min(total, remaining), budget);
                int assigned = 0;
                for (uint32 a = 0; a < node.adjCount; ++a)
                {
                    const int share = (int)((int64)move * spaceAt(a) / total);
                    net.outAdj[node.adjFirst + a] = (uint16)share;
                    assigned += share;
                }
                for (uint32 k = 0; k < node.adjCount && assigned < move; ++k)
                {
                    const uint32 a = (node.rotate + k) % node.adjCount;
                    if (spaceAt(a) > (int)net.outAdj[node.adjFirst + a])
                    {
                        ++net.outAdj[node.adjFirst + a];
                        ++assigned;
                    }
                }
                remaining -= assigned;
                budget -= assigned;
                outTotal += assigned;
            }
        }
        // 3) take supply into the free space left after outflow
        if (node.slotCount > 0)
        {
            int free = glm::max(cellsPerSeg - remaining, 0);
            for (uint32 k = 0; k < node.slotCount && free > 0; ++k)
            {
                const uint32 s = node.slotFirst + (node.rotate + k) % node.slotCount;
                TransportSlot& slot = net.slots[s];
                const int take = glm::min(slot.supply, free);
                net.inSlot[s] = (uint16)take;
                slot.supply -= take;
                slot.taken += take;
                free -= take;
            }
        }
        node.moved = (uint16)glm::min((int)node.moved + outTotal, 65535);
        node.carryFp -= (uint32)outTotal * 1024u;
        ++node.rotate;
    };
    // APPLY: writes only this node's fill. Do not zero the neighbours' out-slots here: their apply may still read them (clearOut).
    const auto clearOut = [&](uint32 n)
    {
        const TransportNode& node = net.nodes[n];
        for (uint32 a = 0; a < node.adjCount; ++a)
            net.outAdj[node.adjFirst + a] = 0;
    };
    const auto apply = [&](uint32 n)
    {
        TransportNode& node = net.nodes[n];
        int fill = (int)node.fill;
        for (uint32 a = 0; a < node.adjCount; ++a)
        {
            const TransportAdj& adj = net.adj[node.adjFirst + a];
            fill -= (int)net.outAdj[node.adjFirst + a];
            if (adj.reverse != UINT32_MAX)
                fill += (int)net.outAdj[adj.reverse];
        }
        for (uint32 s = node.slotFirst; s < node.slotFirst + node.slotCount; ++s)
        {
            fill -= (int)net.outSlot[s];
            fill += (int)net.inSlot[s];
            net.outSlot[s] = net.inSlot[s] = 0;
        }
        node.fill = (uint16)glm::clamp(fill, 0, 65535);
    };
    // dist / sdist: BFS through cables only (ports never relay) from unserved demand / supply.
    const auto buildFields = [&](const TransportRun& run)
    {
        // The queue is this run's slice of the shared scratch: no thread_local or PerWorker, because a job
        // may resume on another thread after any wait.
        uint32* const queue = net.bfsQueue.data() + run.firstNode;
        const auto bfs = [&](uint16 TransportNode::* field, bool (*seeds)(const TransportSlot&))
        {
            uint32 tail = 0;
            for (uint32 n = run.firstNode; n < run.firstNode + run.numNode; ++n)
            {
                TransportNode& node = net.nodes[n];
                node.*field = 0xFFFF;
                if (!node.junction)
                    continue;
                for (uint32 s = node.slotFirst; s < node.slotFirst + node.slotCount; ++s)
                    if (seeds(net.slots[s]))
                    {
                        node.*field = 0;
                        queue[tail++] = n;
                        break;
                    }
            }
            for (uint32 head = 0; head < tail; ++head)
            {
                const TransportNode& node = net.nodes[queue[head]];
                for (uint32 a = 0; a < node.adjCount; ++a)
                {
                    TransportNode& to = net.nodes[net.adj[node.adjFirst + a].node];
                    if (to.*field != 0xFFFF || to.junction)
                        continue; // reached already, or a port (an endpoint, never a relay)
                    to.*field = (uint16)glm::min((int)(node.*field) + 1, 0xFFFE);
                    queue[tail++] = net.adj[node.adjFirst + a].node;
                }
            }
            for (uint32 n = run.firstNode; n < run.firstNode + run.numNode; ++n)
            {
                TransportNode& node = net.nodes[n];
                if (!node.junction || node.*field != 0xFFFF)
                    continue;
                int best = 0xFFFF;
                for (uint32 a = 0; a < node.adjCount; ++a)
                    best = glm::min(best, (int)(net.nodes[net.adj[node.adjFirst + a].node].*field));
                if (best != 0xFFFF)
                    node.*field = (uint16)glm::min(best + 1, 0xFFFE);
            }
        };
        bfs(&TransportNode::dist, [](const TransportSlot& s) { return s.demand > 0; });
        bfs(&TransportNode::sdist, [](const TransportSlot& s) { return s.supply > 0; });
    };
    // One run: its fields, then the sub-steps.
    const auto tickRun = [&](const TransportRun& run)
    {
        ProfileScope scope("Transport run", EProfileCategory::Game);
        buildFields(run);
        for (int sub = 0; sub < substeps; ++sub)
        {
            forRunNodes(run, "Transport offer", offer);
            forRunNodes(run, "Transport apply", apply);
            forRunNodes(run, "Transport clear", clearOut);
        }
    };
    const uint32 numDue = (uint32)net.dueRuns.size();
    if (numDue < 2)
    {
        for (const uint32 r : net.dueRuns)
            tickRun(net.runs[r]);
    }
    else
        Globals::jobSystem.parallelFor(0u, numDue, 1u, JobProfile{ "Transport runs", EProfileCategory::Game },
            [&](uint32 begin, uint32 end)
        {
            for (uint32 i = begin; i < end; ++i)
                tickRun(net.runs[net.dueRuns[i]]);
        });
}

// ---------------------------------------------------------------- readouts + mirror

bool StructureSystem::cableInfo(int index, CableInfo& out) const
{
    const auto it = m_net.nodeById.find(m_frame[index].state->structureId);
    if (it == m_net.nodeById.end())
        return false;
    const TransportNode& node = m_net.nodes[it->second];
    const TransportRun& run = m_net.runs[node.run];
    out.medium = node.medium;
    out.fill = node.fill;
    out.capacity = cellsPerSegmentOf(node.medium);
    out.movedPerSec = node.movedAvg; // ~2 s average
    out.ratePerSec = m_settings.cableThroughput[glm::min((int)node.medium, 2)];
    out.runFill = out.runCapacity = out.runSegments = 0;
    for (uint32 n = run.firstNode; n < run.firstNode + run.numNode; ++n)
    {
        const TransportNode& other = m_net.nodes[n];
        if (other.junction)
            continue;
        ++out.runSegments;
        out.runFill += other.fill;
        out.runCapacity += out.capacity;
    }
    return true;
}

void StructureSystem::collectCableFills(oc::vector<CableMirror>& out, uint32& cursor, int maxRecords) const
{
    const uint32 count = (uint32)m_net.nodes.size();
    if (count == 0)
        return;
    uint32 n = cursor % count;
    for (uint32 visited = 0; visited < count && (int)out.size() < maxRecords; ++visited, n = (n + 1) % count)
    {
        const TransportNode& node = m_net.nodes[n];
        if (node.junction)
            continue;
        const float rate = glm::max(m_settings.cableThroughput[glm::min((int)node.medium, 2)], 1e-3f);
        out.push_back({ node.structureId, (uint8)glm::min((int)node.fill, 255),
            (uint8)glm::clamp(node.movedAvg / rate * 255.0f, 0.0f, 255.0f) });
    }
    cursor = n;
}

void StructureSystem::mirrorCableFill(uint32 id, uint8 fill, uint8 util)
{
    if (const auto it = m_net.nodeById.find(id); it != m_net.nodeById.end())
    {
        TransportNode& node = m_net.nodes[it->second];
        node.fill = fill;
        node.movedAvg = (float)util / 255.0f * m_settings.cableThroughput[glm::min((int)node.medium, 2)];
    }
    else
        m_savedFills[id] = fill; // a segment the client's graph has not derived yet
}
