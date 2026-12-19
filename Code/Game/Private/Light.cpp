module Game;

import Core;
import Core.glm;
import Entity;
import Particle;
import Physics;
import RendererVK;
import :Structures;

// Light links are derived from the roster every second: none is authored, saved or sent.

namespace
{
    constexpr float c_linkPeriod = 1.0f;
    constexpr float c_beamLift = 1.0f;
    constexpr float c_baseReserve = 0.25f;
    // m along the cone's axis from the head's centre to the lens face. The light starts in front of the housing (its shadow).
    constexpr float c_searchlightLampClear = 0.4f;

    bool isLightHub(EStructureType t) { return t == EStructureType::Battery || t == EStructureType::Base || t == EStructureType::Lens; }

    // Beam height over the entity's origin (the `Crystal` child; keep in step with the .pre files). -1: no crystal.
    float beamHeightOf(EStructureType t)
    {
        switch (t)
        {
        case EStructureType::Base:     return 4.8f;
        case EStructureType::Battery:  return 0.9f;
        case EStructureType::Emitter:  return 1.85f;
        case EStructureType::Bastion:  return 3.5f;
        case EStructureType::Turret:   return GameStructureComponent::TurretCrystalHeight;
        case EStructureType::Solar:    return 1.16f;
        case EStructureType::Barracks: return 3.15f;
        case EStructureType::Lens:     return 2.2f;
        case EStructureType::Searchlight: return GameStructureComponent::SearchlightLampHeight;
        case EStructureType::WardResist:
        case EStructureType::WardAbsorb:
        case EStructureType::WardRetaliate: return 2.65f;
        default:                       return -1.0f;
        }
    }
}

glm::vec3 StructureSystem::beamPointOf(const Ref& ref) const
{
    // THE TIER (Tiers.cpp): a ward's crystal floats over its tier's blocks and a tower's top rises with it; a building with no
    // crystal sends from its storey's top. A pylon building's crystal stays where it is.
    const float crystal = beamHeightOf(ref.type);
    const float lift = tierLift(ref);
    const bool rises = isWardType(ref.type) || tierLookOf(ref.type) == ETierLook::Tower;
    return ref.entity->pos + glm::vec3(0.0f, crystal >= 0.0f ? crystal + (rises ? lift : 0.0f)
        : spawnHeightOf(ref.type) + c_beamLift + (tierLookOf(ref.type) == ETierLook::Storey ? lift : 0.0f), 0.0f);
}

// Terrain and vegetation block a beam; buildings and units do not (other collision layers).
bool StructureSystem::lightLineClear(const Ref& from, const Ref& to) const
{
    const glm::vec3 a = beamPointOf(from);
    const glm::vec3 b = beamPointOf(to);
    return !Globals::physics.castRayClosest(a, b - a, PhysicsLayers::bit("Terrain") | PhysicsLayers::bit("Vegetation")).hit;
}

void StructureSystem::rebuildLightLinks()
{
    oc::small_vector<int, 32> hubs;
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        m_frame[i].lightId = 0;
        m_frame[i].lightBlocked = false;
        if (isLightHub(m_frame[i].type) && !m_frame[i].state->blueprint)
            hubs.push_back(i);
    }
    // ---- THE HUB NETWORKS: a spanning forest (Kruskal) ----
    m_lightNet.clear();
    {
        struct Pair { float dist; int a, b; }; // indices into hubs
        oc::vector<Pair> pairs;
        for (int a = 0; a < (int)hubs.size(); ++a)
            for (int b = a + 1; b < (int)hubs.size(); ++b)
            {
                const Ref& ra = m_frame[hubs[a]];
                const Ref& rb = m_frame[hubs[b]];
                if (ra.state->team != rb.state->team)
                    continue;
                const float range = ra.type == EStructureType::Lens || rb.type == EStructureType::Lens ? m_settings.lensRange
                    : m_settings.lightHubLinkRange;
                const float dist = glm::distance(glm::vec2(ra.entity->pos.x, ra.entity->pos.z), glm::vec2(rb.entity->pos.x, rb.entity->pos.z));
                if (dist <= range)
                    pairs.push_back({ dist, a, b });
            }
        oc::sort(pairs.begin(), pairs.end(), [](const Pair& x, const Pair& y) { return x.dist < y.dist; });
        oc::vector<int> root(hubs.size());
        for (int a = 0; a < (int)hubs.size(); ++a)
            root[a] = a;
        const auto find = [&](int a) { while (root[a] != a) a = root[a] = root[root[a]]; return a; };
        oc::vector<oc::small_vector<int, 4>> adjacent(hubs.size());
        for (const Pair& p : pairs)
        {
            const int ra = find(p.a), rb = find(p.b);
            if (ra == rb)
                continue;
            if (!lightLineClear(m_frame[hubs[p.a]], m_frame[hubs[p.b]]))
            {
                m_frame[hubs[p.a]].lightBlocked = m_frame[hubs[p.b]].lightBlocked = true;
                continue;
            }
            root[ra] = rb;
            adjacent[p.a].push_back(p.b);
            adjacent[p.b].push_back(p.a);
        }
        oc::vector<int> netIndex(hubs.size(), -1);
        const auto addNetwork = [&](int start)
        {
            const size_t begin = m_lightNet.size();
            netIndex[start] = (int)begin;
            m_lightNet.push_back({ m_frame[hubs[start]].state->structureId, -1 });
            oc::small_vector<int, 32> order{ start };
            for (size_t head = 0; head < order.size(); ++head)
                for (const int next : adjacent[order[head]])
                    if (netIndex[next] < 0)
                    {
                        netIndex[next] = (int)m_lightNet.size();
                        m_lightNet.push_back({ m_frame[hubs[next]].state->structureId, netIndex[order[head]] });
                        Ref& child = m_frame[hubs[next]];
                        child.lightId = m_frame[hubs[order[head]]].state->structureId;
                        child.lightBlocked = false;
                        order.push_back(next);
                    }
            if (m_lightNet.size() > begin + 1)
                m_frame[hubs[start]].lightBlocked = false;
        };
        for (int a = 0; a < (int)hubs.size(); ++a)
            if (m_frame[hubs[a]].type == EStructureType::Base && netIndex[a] < 0)
                addNetwork(a);
        for (int a = 0; a < (int)hubs.size(); ++a)
            if (netIndex[a] < 0)
                addNetwork(a);
    }

    // ---- The producers and the consumers: each to one hub ----
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        Ref& ref = m_frame[i];
        if (isLightHub(ref.type))
            continue;
        if (ref.state->blueprint || isCableOrCrossing(ref.type) || ref.state->capacity[0] <= 0.0f)
            continue;
        const ETransportRole role = transportRoleOf(ref.type, 0);
        const float range = ref.type == EStructureType::Solar ? m_settings.mirrorBeamRange
            : role == ETransportRole::Storage ? m_settings.lightHubLinkRange : m_settings.lightHubReach;
        const auto useful = [&](const Ref& hub)
        {
            const GameStructureComponent& hs = *hub.state;
            if (role == ETransportRole::Consumer)
                return hs.store[0] - (hub.type == EStructureType::Base ? hs.capacity[0] * c_baseReserve : 0.0f) > 1.0f;
            if (role == ETransportRole::Producer)
                return hs.capacity[0] - hs.store[0] > 1.0f;
            return true;
        };
        int best = -1, bestUseful = -1;
        float bestDist = range, bestUsefulDist = range;
        for (const int h : hubs)
        {
            const Ref& hub = m_frame[h];
            if (h == i || hub.state->team != ref.state->team)
                continue;
            const float dist = glm::distance(glm::vec2(hub.entity->pos.x, hub.entity->pos.z), glm::vec2(ref.entity->pos.x, ref.entity->pos.z));
            if (hub.type == EStructureType::Lens && dist > m_settings.lensRange)
                continue;
            const bool good = useful(hub);
            if (dist > bestDist && !(good && dist <= bestUsefulDist))
                continue;
            if (!lightLineClear(ref, hub))
            {
                ref.lightBlocked = true;
                continue;
            }
            if (dist <= bestDist)
            {
                best = h;
                bestDist = dist;
            }
            if (good && dist <= bestUsefulDist)
            {
                bestUseful = h;
                bestUsefulDist = dist;
            }
        }
        if (bestUseful >= 0)
            best = bestUseful;
        if (best >= 0)
        {
            ref.lightId = m_frame[best].state->structureId;
            ref.lightBlocked = false;
        }
    }
    m_lightLinkCount = m_frame.size();
}

// Authority only: networks level, producers empty into their hub, consumers fill from it.
void StructureSystem::tickLight(float deltaSec)
{
    if (!m_settings.lightBeams)
        return;
    m_lightLinkTimer -= deltaSec;
    if (m_lightLinkTimer <= 0.0f || m_lightLinkCount != m_frame.size())
    {
        m_lightLinkTimer = c_linkPeriod;
        rebuildLightLinks();
    }
    m_lightPoolMoved.assign(m_frame.size(), 0.0f);
    for (size_t begin = 0; begin < m_lightNet.size();)
    {
        size_t end = begin + 1;
        while (end < m_lightNet.size() && m_lightNet[end].parent >= 0)
            ++end;
        if (end - begin > 1)
            levelLightNet(begin, end, deltaSec);
        begin = end;
    }
    const GameStructureParams& params = Globals::settings.game.structureParams;
    const float smooth = glm::min(deltaSec * 3.0f, 1.0f);
    for (Ref& ref : m_frame)
    {
        float moved = 0.0f;
        // Written on every exit from this iteration, also when nothing moved.
        struct Gauge
        {
            Ref& ref; float& moved; float deltaSec, smooth;
            ~Gauge() { ref.lightFlow += ((deltaSec > 1e-6f ? moved / deltaSec : 0.0f) - ref.lightFlow) * smooth; }
        } gauge{ ref, moved, deltaSec, smooth };
        if (ref.lightId == 0 || ref.state->blueprint)
            continue;
        const int hubIndex = structureIndexById(ref.lightId);
        if (hubIndex < 0 || m_frame[hubIndex].state->blueprint)
            continue;
        GameStructureComponent& s = *ref.state;
        GameStructureComponent& hub = *m_frame[hubIndex].state;
        const ETransportRole role = transportRoleOf(ref.type, 0);
        if (role == ETransportRole::Producer)
        {
            const float give = glm::min(glm::min(s.store[0], m_settings.lightBeamRate * deltaSec), glm::max(hub.capacity[0] - hub.store[0], 0.0f));
            s.store[0] -= give;
            hub.store[0] += give;
            moved = give;
        }
        else if (role == ETransportRole::Consumer)
        {
            const float rate = ref.type == EStructureType::Turret ? params.turretShotEnergy / glm::max(params.turretFireInterval, 1e-3f)
                : isWardType(ref.type) ? glm::min(m_settings.wardIntake, m_settings.lightFeedRate) // the ward's refill limit
                : m_settings.lightFeedRate;
            const float reserve = m_frame[hubIndex].type == EStructureType::Base ? hub.capacity[0] * c_baseReserve : 0.0f;
            const float take = glm::min(glm::min(glm::max(s.capacity[0] - s.store[0], 0.0f), rate * deltaSec), glm::max(hub.store[0] - reserve, 0.0f));
            hub.store[0] -= take;
            s.store[0] += take;
            moved = take;
        }
        else if (isLightHub(ref.type))
            moved = m_lightPoolMoved[(size_t)(&ref - m_frame.data())];
    }
}

void StructureSystem::levelLightNet(size_t begin, size_t end, float deltaSec)
{
    struct Node { int index; float free, locked, want, move; int rank; };
    oc::small_vector<Node, 32> nodes;
    float capacity[3] = {}, pool = 0.0f;
    for (size_t k = begin; k < end; ++k)
    {
        const int index = structureIndexById(m_lightNet[k].id);
        if (index < 0 || m_frame[index].state->blueprint)
            return;
        const Ref& ref = m_frame[index];
        const GameStructureComponent& s = *ref.state;
        const float reserve = ref.type == EStructureType::Base ? s.capacity[0] * c_baseReserve : 0.0f;
        Node node{ index, glm::max(s.capacity[0] - reserve, 0.0f), glm::min(s.store[0], reserve), 0.0f, 0.0f, storeRank(ref) };
        capacity[node.rank] += node.free;
        pool += s.store[0] - node.locked;
        nodes.push_back(node);
    }
    float fraction[3] = {};
    for (int rank = 2; rank >= 0; --rank)
    {
        fraction[rank] = capacity[rank] > 0.0f ? glm::clamp(pool / capacity[rank], 0.0f, 1.0f) : 0.0f;
        pool = glm::max(pool - fraction[rank] * capacity[rank], 0.0f);
    }
    float take = 0.0f, give = 0.0f;
    for (Node& node : nodes)
    {
        const Ref& ref = m_frame[node.index];
        const float rate = (ref.type == EStructureType::Lens ? m_settings.lensRate * tierPick(m_settings.tierOutput, ref.state->tier)
            : m_settings.lightShareRate) * deltaSec; // (a lens' rate x its tier's)
        node.want = glm::clamp(node.locked + fraction[node.rank] * node.free - ref.state->store[0], -rate, rate);
        (node.want > 0.0f ? take : give) += glm::abs(node.want);
    }
    const float total = glm::min(take, give);
    if (total <= 1e-6f)
        return;
    for (Node& node : nodes)
    {
        node.move = node.want * total / (node.want > 0.0f ? take : give);
        m_frame[node.index].state->store[0] += node.move;
    }
    // Children follow their parents in m_lightNet, so one backward pass sums each subtree's move.
    for (size_t k = end - 1; k > begin; --k)
    {
        const Node& node = nodes[k - begin];
        m_lightPoolMoved[(size_t)node.index] = glm::abs(node.move);
        nodes[(size_t)m_lightNet[k].parent - begin].move += node.move;
    }
}

// Searchlight cones for the units (GameUnitParams::lightCones: 3D, from the lamp along the aim) and a SpotLight each.
void StructureSystem::publishSearchlights() const
{
    const GameStructureParams& params = Globals::settings.game.structureParams;
    GameUnitParams& unit = Globals::settings.game.unitParams;
    const float halfAngle = glm::radians(glm::clamp(params.searchlightHalfAngleDeg, 1.0f, 85.0f));
    const float cosHalf = std::cos(halfAngle);
    int count = 0;
    for (const Ref& ref : m_frame)
    {
        if (ref.type != EStructureType::Searchlight || ref.state->blueprint
            || ref.state->machineKind != GameStructureComponent::EMachineKind::Searchlight || !ref.state->searchlight.lit)
            continue;
        // The aim (yaw and pitch: the component's) from the lamp, which rises with the tower's tier.
        const glm::vec3 axis = ref.state->searchlight.axis();
        const glm::vec3 lamp = ref.entity->pos
            + glm::vec3(0.0f, GameStructureComponent::towerTop(GameStructureComponent::SearchlightLampHeight, ref.state->tier), 0.0f);
        const float range = params.searchlightRange * ref.state->tierStat(); // (its tier's)
        if (count < GameUnitParams::MaxLightCones)
        {
            float* cone = unit.lightCones[count++];
            cone[0] = lamp.x;
            cone[1] = lamp.z;
            cone[2] = range;
            cone[3] = axis.x;
            cone[4] = axis.z;
            cone[5] = cosHalf;
            cone[6] = (float)ref.state->team;
            cone[7] = params.searchlightDps;
            cone[8] = lamp.y;
            cone[9] = axis.y;
            cone[10] = 1.0f; // a 3D cone: what the light shows is what burns
        }
        const glm::vec3 color(1.0f, 0.93f, 0.75f);
        const glm::vec3 source = lamp + axis * c_searchlightLampClear;
        const float reach = glm::max(range, 1.0f) / 26.0f;
        Globals::rendererVK.addLightInfo(SpotLight(source, range * 1.15f, color, params.searchlightIntensity * reach * reach,
            axis, halfAngle, 0.15f));
    }
    unit.lightConeCount = count;
}

// Beams for the links that move light (Renderer::addBeamCard; the lit ones also cast light). See BeamLight.md.
void StructureSystem::drawLightLinks(float deltaSec) const
{
    if (!m_settings.lightBeams)
        return;
    constexpr int c_maxBeamCards = 256; // RendererVK's BeamCardPipeline::MAX_CARDS
    constexpr float c_litFade = 2.0f;
    constexpr float c_litBonus = 1.3f;
    m_beamScratch.clear();
    const glm::vec3 eye = Globals::rendererVK.cameraPos();
    const glm::vec3 gold(1.0f, 0.85f, 0.4f);
    for (const Ref& ref : m_frame)
    {
        const float wasLit = ref.beamLit;
        ref.beamLit = 0.0f;
        if (ref.lightId == 0)
            continue;
        const int hubIndex = structureIndexById(ref.lightId);
        if (hubIndex < 0)
            continue;
        const Ref& hub = m_frame[hubIndex];
        const glm::vec3 a = beamPointOf(ref);
        const glm::vec3 b = beamPointOf(hub);
        // Measured flow, not the stores: a store topped up every tick never looks busy.
        if (ref.lightFlow < 0.02f)
            continue;
        const glm::vec3 mid = (a + b) * 0.5f - eye;
        const float power = glm::clamp(ref.lightFlow / glm::max(m_settings.lightBeamFullFlow, 0.1f), 0.0f, 1.0f);
        if (ref.type == EStructureType::Solar)
        {
            constexpr float c_mirrorGlitterRange = 400.0f;
            if (glm::dot(mid, mid) < c_mirrorGlitterRange * c_mirrorGlitterRange && m_settings.mirrorGlitterRate > 0.0f)
                Globals::particleSystem.emitStream("Effects/light_glitter.pfx", a, b,
                    m_settings.mirrorGlitterRate * glm::clamp(ref.lightFlow / glm::max(m_settings.solarEnergyPerSec, 0.01f), 0.0f, 1.0f));
            continue;
        }
        const glm::vec3 axis = b - a;
        const float length = glm::length(axis);
        if (length < 0.5f)
            continue;
        const float along = glm::clamp(glm::dot(eye - a, axis) / (length * length), 0.0f, 1.0f);
        const float dist = glm::max(glm::length(a + axis * along - eye), 5.0f);
        float score = (0.25f + power) * (1.0f + length / 20.0f) / dist;
        if (wasLit > 0.5f)
            score *= c_litBonus;
        m_beamScratch.push_back(BeamCandidate{ &ref, a, b, power, score, wasLit });
    }
    oc::sort(m_beamScratch.begin(), m_beamScratch.end(), [](const BeamCandidate& x, const BeamCandidate& y) { return x.score > y.score; });
    const int litCount = glm::max(m_settings.lightBeamLitCount, 0);
    const float step = c_litFade * glm::max(deltaSec, 0.0f);
    const int cards = glm::min((int)m_beamScratch.size(), c_maxBeamCards);
    for (int k = 0; k < (int)m_beamScratch.size(); ++k)
    {
        const BeamCandidate& c = m_beamScratch[k];
        const float lit = glm::clamp(c.wasLit + (k < litCount ? step : -step), 0.0f, 1.0f);
        c.ref->beamLit = lit;
        if (k >= cards)
            continue; // past the card budget: no glow, no light
        const glm::vec3 axis = c.b - c.a;
        const BeamLight beam((c.a + c.b) * 0.5f, glm::max(m_settings.lightBeamGlowRange, 0.5f), gold, m_settings.lightBeamGlow * c.power, axis,
            glm::max(m_settings.lightBeamRadius * (0.5f + 0.5f * c.power), 0.02f), glm::length(axis)); // a weak flow is thinner too
        Globals::rendererVK.addBeamCard(beam);
        if (lit > 0.01f)
        {
            BeamLight light = beam;
            light.color *= lit;
            Globals::rendererVK.addLightInfo(light, /*airColumn*/ false); // the card draws its glow
        }
    }
}
