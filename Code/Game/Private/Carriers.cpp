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

// THE CARRIERS (Carriers.md): the readiness slice, the dispatch, the walkers' tick. The road graph is RoadGraph.cpp, the
// guards' posts and shots Guards.cpp.

namespace
{
    constexpr float c_retrySeconds = 0.5f;
    constexpr float c_passSeconds = 1.0f;
    constexpr float c_idleLeave = 3.0f;
    constexpr float c_minorJobCells = 12.0f;
    constexpr float c_idleHome = 20.0f;
    constexpr float c_guardRepost = 2.0f;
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
            for (const glm::ivec2& d : CellNeighbours)
                if (!railEdgeBetween(cx, cz, cx + d.x, cz + d.y))
                    if (const auto it = m_roadNodeAt.find(cellKey(cx + d.x, cz + d.y)); it != m_roadNodeAt.end())
                        field.open.push_back({ it->second, i, 0 });
        });
    }
    // Breadth first: a node settles at most two DISTINCT storages, the nearest first (unit steps, FIFO order).
    for (size_t q = 0; q < field.open.size() && (int)q < RoadSearchMaxCells * 8; ++q)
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
        for (const glm::ivec2& d : CellNeighbours)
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
                w.entity = Globals::world.spawnAssetFile(CarrierPrefab, Transform(w.path.front()), true);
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
            w.cart = false;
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
            w.cart = false;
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
                for (const glm::ivec2& n : CellNeighbours)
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
                const glm::vec3 nextTo(((float)hereCell.x + 0.5f) * GridCellSize, roadY + WalkHeight, ((float)hereCell.y + 0.5f) * GridCellSize);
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
                    m_guardArrows.push_back({ eyes, look, arc });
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
                const glm::vec3 stand = gun.entity->pos - glm::vec3(0.0f, spawnHeightOf(gun.type) - WalkHeight, 0.0f);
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
                    w.cart = false;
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
                        w.cart = true;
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
                    const float room = to.state->capacity[good] - to.state->store[good] - to.goodsIncoming[good];
                    // A cart taker (the Builder's hut's stone) is filled by CART: up to a cart, as much as fits.
                    w.cart = cartTaker(to, good) && room > loadSize;
                    w.load = w.cart ? glm::min(glm::min(glm::max(m_settings.carrierCartLoad, 1.0f), s.store[good]), room)
                        : glm::min(glm::min(loadSize, s.store[good]), to.state->capacity[good]);
                    if (good == GoodMunitions || good == GoodFood)
                        w.load = glm::min(w.load, glm::floor(room + 1e-3f));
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
                        w.cart = false;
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
                const bool cart = w.cart;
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
            w.cart = false;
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
                w.cart = false;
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
