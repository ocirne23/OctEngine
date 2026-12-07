module Game;

import Core;
import Core.glm;
import Core.Log;
import Core.Transform;
import Entity;
import File;
import Physics;
import RendererVK; // the workers' tracks in the snow, the debug lines
import :Structures;

// THE AREAS AND THE HARVEST (see Structures.ixx): the painted tiles (Field / Mine / Timber) and the workers of the
// harvest buildings (Farm / Quarry / Lumberyard) that walk to them. The tiles exist on every instance (the authority
// applies the paint ops and sends them; a mirror applies them as given). The workers are the authority's alone, like the
// carriers: the stores they fill mirror to clients through GSt.

namespace
{
    constexpr const char* c_areaPrefabs[AreaKindCount] = { "Entities/Game/areaField.pre", "Entities/Game/areaMine.pre",
        "Entities/Game/areaTimber.pre" };
    constexpr const char* c_gathererPrefab = "Entities/Game/carrier.pre";
    constexpr float c_noGround = -1.0e30f;
    constexpr float c_nodeAreaRadius = 14.0f; // the flat maps: a Mine / Timber tile lies this near a deposit of its kind
    // A tile that regrows shows a small dark plate (World::spawnTemplate takes no scale from the caller: a prefab of its own).
    constexpr const char* c_areaUsedPrefabs[AreaKindCount] = { "Entities/Game/areaFieldUsed.pre", "Entities/Game/areaMineUsed.pre",
        "Entities/Game/areaTimberUsed.pre" };
    constexpr const char* c_areaBarePrefab = "Entities/Game/areaFieldBare.pre"; // a field that waits for seed: bare soil
    constexpr float c_lookSeconds = 1.0f;    // a worker at home with no free tile (or a full store) looks again this often

    enum EGatherState : uint8
    {
        Gather_Home, // at its building: waits for room in the store and a free tile
        Gather_Out,  // walking to its tile
        Gather_Work, // on the tile
        Gather_Back, // walking back with the load
    };
}

// ---------------------------------------------------------------- the world's records

bool StructureSystem::surveyRecords(const glm::vec2& centre, float radius, oc::vector<SurveyRecord>& out) const
{
    out.clear();
    if (!m_harvestSource)
        return true;
    const auto add = [](void* user, float x, float z, float wood, float stone, float weight)
    {
        const SurveyRecord record{ glm::vec2(x, z), weight > 0.0f ? glm::max(wood, 0.0f) : 0.0f, glm::max(stone, 0.0f) };
        if (record.wood > 0.0f || record.stone > 0.0f) // (a bush, a cactus: nothing)
            static_cast<oc::vector<SurveyRecord>*>(user)->push_back(record);
    };
    return m_harvestSource(centre.x, centre.y, radius, add, &out);
}

bool StructureSystem::nodeNear(ENodeType type, const glm::vec2& pos, float radius) const
{
    for (const Node& n : m_nodes)
    {
        const glm::vec2 d = glm::vec2(n.pos.x, n.pos.z) - pos;
        if (n.type == type && glm::dot(d, d) <= radius * radius)
            return true;
    }
    return false;
}

void StructureSystem::drawGroundRing(const glm::vec3& centre, float radius, uint32 color, int segments) const
{
    const auto point = [&](int i)
    {
        const float a = (float)i / (float)segments * glm::two_pi<float>();
        const glm::vec2 p(centre.x + std::cos(a) * radius, centre.z + std::sin(a) * radius);
        return glm::vec3(p.x, groundHeightAt(p.x, p.y, centre.y, /*coarse*/ true) + 0.3f, p.y);
    };
    glm::vec3 prev = point(0);
    for (int i = 1; i <= segments; ++i)
    {
        const glm::vec3 p = point(i);
        Globals::rendererVK.addDebugLine(prev, p, color);
        prev = p;
    }
}

// ---------------------------------------------------------------- the tiles

StructureSystem::EAreaFit StructureSystem::areaCellFit(EAreaKind kind, int cx, int cz, uint8 team,
    oc::span<const SurveyRecord> records, bool baseKnown, const glm::vec3& base, float& outY) const
{
    outY = 0.0f;
    const uint64 key = cellKey(cx, cz);
    if (const auto it = m_areas.find(key); it != m_areas.end() && it->second.kind == kind && it->second.team == team)
    {
        outY = it->second.y;
        return EAreaFit::Painted;
    }
    const glm::vec3 centre = cellCentre(cx, cz);
    // A structure's cell, the arena's bounds and rock, a deposit's own ground, the landed ship's deck: no tile.
    if (m_cells.find(key) != m_cells.end()
        || !footprintAreaClear(areaTypeOf(kind), centre, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)))
        return EAreaFit::Occupied;
    if (m_terrainGround)
    {
        const float y = groundHeightAt(centre.x, centre.z, -FLT_MAX);
        if (y == -FLT_MAX)
            return EAreaFit::NoGround;
        outY = y;
        if (Globals::physics.isWaterActive() && Globals::physics.sampleWaterHeight(centre.x, centre.z) > y + 0.05f)
            return EAreaFit::Water;
    }
    if (m_baseLand)
    {
        const glm::vec2 d(centre.x - base.x, centre.z - base.z);
        if (!baseKnown || glm::dot(d, d) > m_settings.baseBuildRadius * m_settings.baseBuildRadius)
            return EAreaFit::OffLand;
    }
    // THE KIND'S RULE. The flat maps have no trees or rocks: a deposit of the kind stands in for them.
    const glm::vec2 here(centre.x, centre.z);
    const float reach = glm::max(m_settings.areaReach[(int)kind], 0.0f);
    if (!m_harvestSource)
    {
        if (kind == EAreaKind::Field)
            return EAreaFit::Ok;
        return nodeNear(kind == EAreaKind::Mine ? ENodeType::Mineral : ENodeType::Fuel, here, c_nodeAreaRadius) ? EAreaFit::Ok : EAreaFit::Rule;
    }
    bool near = false;
    for (const SurveyRecord& r : records)
    {
        const glm::vec2 d = r.pos - here;
        const float distSq = glm::dot(d, d);
        if (kind == EAreaKind::Field)
        {
            const float clear = reach + r.stone * 0.5f; // a rock's own half size on top
            if (distSq < clear * clear)
                return EAreaFit::Rule; // a tree or a rock on the field
        }
        else if (kind == EAreaKind::Mine)
            near = near || (r.stone > 0.0f && distSq <= (reach + r.stone * 0.5f) * (reach + r.stone * 0.5f));
        else
            near = near || (r.wood > 0.0f && distSq <= reach * reach);
        if (near)
            break;
    }
    return kind == EAreaKind::Field || near ? EAreaFit::Ok : EAreaFit::Rule;
}

void StructureSystem::poseAreaTile(int cx, int cz, AreaTile& tile)
{
    const glm::vec3 centre = cellCentre(cx, cz);
    glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
    float y = m_terrainGround ? groundHeightAt(centre.x, centre.z, c_noGround) : 0.0f;
    tile.exact = y > c_noGround * 0.5f;
    if (tile.exact && m_terrainGround)
    {
        // THE TILE TILTS to the ground: the slope from two more samples inside the cell.
        constexpr float c_step = 0.9f;
        const float dx = (groundHeightAt(centre.x + c_step, centre.z, y) - y) / c_step;
        const float dz = (groundHeightAt(centre.x, centre.z + c_step, y) - y) / c_step;
        const glm::vec3 normal = glm::normalize(glm::vec3(-dx, 1.0f, -dz));
        const glm::vec3 axis = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), normal);
        if (const float len = glm::length(axis); len > 1e-4f)
            rot = glm::angleAxis(std::asin(glm::min(len, 1.0f)), axis / len);
    }
    else if (!tile.exact) // no collider here (far from every camera): the coarse ground, refined later (tickAreas)
    {
        glm::vec3 base(0.0f);
        teamBase(tile.team, base);
        y = groundHeightAt(centre.x, centre.z, base.y, /*coarse*/ true);
        m_areaInexact.push_back(cellKey(cx, cz));
    }
    tile.y = y;
    dropAreaVisual(tile); // a static entity: placed again, not moved
    // ONE ROOT for every tile (terrainroot.pre: Scene only, Global, at the origin - a child's world pose is its local
    // one): the World's root list, which every unit sweep walks, does not grow with the painted tiles.
    if (!m_areaRoot)
    {
        m_areaRoot = Globals::world.spawnAssetFile("Entities/Game/terrainroot.pre", Transform(), true);
        if (m_areaRoot)
        {
            m_areaRoot->setName("Areas");
            Globals::world.addRootEntity(m_areaRoot);
        }
    }
    tile.visual = Globals::world.spawnAssetFile(tile.bare ? c_areaBarePrefab : (tile.regrowing ? c_areaUsedPrefabs : c_areaPrefabs)[(int)tile.kind],
        Transform(glm::vec3(centre.x, y, centre.z), 1.0f, rot), true);
    if (!tile.visual)
        return;
    if (m_areaRoot)
        tile.visual->reparentEntity(m_areaRoot.get());
    else
        Globals::world.addRootEntity(tile.visual);
}

void StructureSystem::dropAreaVisual(AreaTile& tile)
{
    if (!tile.visual)
        return;
    SceneComponent* scene = m_areaRoot ? getComponent<SceneComponent>(m_areaRoot.get()) : nullptr;
    if (!scene || !scene->removeChild(tile.visual.get()))
        Globals::world.removeRootEntity(tile.visual.get()); // (no root: it is a World root itself)
    tile.visual = {};
}

void StructureSystem::paintAreaTile(int cx, int cz, EAreaKind kind, uint8 team)
{
    AreaTile& tile = m_areas[cellKey(cx, cz)];
    if (tile.visual && tile.kind == kind && tile.team == team)
        return;
    tile.kind = kind;
    tile.team = team;
    tile.claim = 0; // (a worker on a tile that changed its kind finds its claim gone)
    // A NEW FIELD IS BARE: a Farm's worker seeds it, then the crop grows. A new Mine or Timber tile is full: the rock and
    // the trees stand there already.
    tile.bare = kind == EAreaKind::Field;
    tile.regrowing = false;
    poseAreaTile(cx, cz, tile);
    ++m_areaVersion;
}

// The tile starts to grow: a field that was seeded, a mine or timber tile that gave its load.
void StructureSystem::startAreaRegrow(int cx, int cz)
{
    const uint64 key = cellKey(cx, cz);
    const auto it = m_areas.find(key);
    if (it == m_areas.end())
        return;
    AreaTile& tile = it->second;
    const float regrow = m_settings.areaRegrow[(int)tile.kind];
    const bool wasBare = tile.bare, wasRegrowing = tile.regrowing;
    tile.bare = false;
    tile.regrowing = regrow > 0.0f;
    tile.readyAt = m_areaClock + (double)regrow;
    if (tile.regrowing && !wasRegrowing)
        m_areaRegrowing.push_back(key);
    if (wasBare || tile.regrowing != wasRegrowing)
        poseAreaTile(cx, cz, tile);
}

// A field gave its load: bare soil again, until a worker seeds it.
void StructureSystem::setAreaBare(int cx, int cz)
{
    const auto it = m_areas.find(cellKey(cx, cz));
    if (it == m_areas.end() || it->second.kind != EAreaKind::Field || (it->second.bare && !it->second.regrowing))
        return;
    it->second.bare = true;
    it->second.regrowing = false; // (its entry in m_areaRegrowing only goes: tickAreas)
    poseAreaTile(cx, cz, it->second);
}

void StructureSystem::eraseAreaTile(int cx, int cz)
{
    const auto it = m_areas.find(cellKey(cx, cz));
    if (it == m_areas.end())
        return;
    dropAreaVisual(it->second);
    m_areas.erase(it);
    ++m_areaVersion;
}

void StructureSystem::clearAreas(bool notify)
{
    if (m_areaRoot) // every tile's visual goes with the root
    {
        Globals::world.removeRootEntity(m_areaRoot.get());
        m_areaRoot = {};
    }
    else
        for (auto& [key, tile] : m_areas)
            if (tile.visual)
                Globals::world.removeRootEntity(tile.visual.get());
    m_areas.clear();
    m_areaInexact.clear();
    m_areaRegrowing.clear();
    for (const Gatherer& g : m_gatherers)
        if (g.entity)
            Globals::world.removeRootEntity(g.entity.get());
    m_gatherers.clear();
    ++m_areaVersion;
    if (notify && onAreasCleared)
        onAreasCleared();
}

void StructureSystem::applyAreaOp(const AreaOp& op, bool validate)
{
    const int cells = (int)op.w * (int)op.h;
    if (cells <= 0 || op.w > AreaMaxSide || op.h > AreaMaxSide || op.team >= GameMaxTeams || (int)op.kind >= AreaKindCount
        || (!op.erase && (int)op.mask.size() * 8 < cells))
        return; // garbage
    AreaOp applied = op;
    if (validate && !op.erase)
        for (uint8& byte : applied.mask)
            byte = 0;
    glm::vec3 base(0.0f);
    const bool hasBase = teamBase(op.team, base);
    const float radiusSq = m_settings.baseBuildRadius * m_settings.baseBuildRadius;
    bool any = false;
    for (int z = 0; z < (int)op.h; ++z)
        for (int x = 0; x < (int)op.w; ++x)
        {
            const int cx = op.origin.x + x, cz = op.origin.y + z;
            const uint64 key = cellKey(cx, cz);
            if (op.erase)
            {
                if (const auto it = m_areas.find(key); it != m_areas.end() && it->second.team == op.team)
                {
                    eraseAreaTile(cx, cz);
                    any = true;
                }
                continue;
            }
            if (!op.bit(x, z))
                continue;
            if (validate) // the MP seam: the structures and the land (WHICH cells fit the kind is the requester's survey)
            {
                if (m_cells.find(key) != m_cells.end())
                    continue;
                const glm::vec3 centre = cellCentre(cx, cz);
                const glm::vec2 d(centre.x - base.x, centre.z - base.z);
                if (m_baseLand && (!hasBase || glm::dot(d, d) > radiusSq))
                    continue;
            }
            paintAreaTile(cx, cz, op.kind, op.team);
            applied.setBit(x, z);
            any = true;
        }
    if (validate && any && onAreaOp)
        onAreaOp(applied);
}

namespace
{
    // state: 0 a tile with a load, 1 it grows (`remain` s left), 2 a bare field (it waits for seed).
    struct AreaRun { uint8 team, kind; int cz, cx, count; uint8 state; int remain; };

    // Every tile as runs along X (same team, kind and row - and, with `clock` (a save), the same state and whole seconds
    // left to grow), at most `maxRun` long, in a fixed order. No clock (the join replay): the tiles alone, state 0.
    template <typename Tiles>
    oc::vector<AreaRun> areaRuns(const Tiles& tiles, int maxRun, const double* clock = nullptr)
    {
        oc::vector<AreaRun> cells;
        cells.reserve(tiles.size());
        for (const auto& [key, tile] : tiles)
        {
            const uint8 state = !clock ? (uint8)0 : tile.bare ? (uint8)2 : tile.regrowing ? (uint8)1 : (uint8)0;
            const int remain = state == 1 ? (int)glm::ceil(glm::max(tile.readyAt - *clock, 0.0)) : 0;
            cells.push_back(AreaRun{ tile.team, (uint8)tile.kind, (int)(int32)(uint32)(key & 0xFFFFFFFFull), (int)(int32)(uint32)(key >> 32), 1,
                state, remain });
        }
        oc::sort(cells.begin(), cells.end(), [](const AreaRun& a, const AreaRun& b)
        {
            if (a.team != b.team) return a.team < b.team;
            if (a.kind != b.kind) return a.kind < b.kind;
            if (a.cz != b.cz) return a.cz < b.cz;
            return a.cx < b.cx;
        });
        oc::vector<AreaRun> runs;
        for (const AreaRun& c : cells)
        {
            if (!runs.empty())
            {
                AreaRun& last = runs.back();
                if (last.team == c.team && last.kind == c.kind && last.cz == c.cz && last.cx + last.count == c.cx && last.count < maxRun
                    && last.state == c.state && last.remain == c.remain)
                {
                    ++last.count;
                    continue;
                }
            }
            runs.push_back(c);
        }
        return runs;
    }
}

void StructureSystem::collectAreaOps(oc::vector<AreaOp>& out) const
{
    for (const AreaRun& run : areaRuns(m_areas, AreaMaxSide))
    {
        AreaOp op;
        op.kind = (EAreaKind)run.kind;
        op.team = run.team;
        op.origin = glm::ivec2(run.cx, run.cz);
        op.w = (uint8)run.count;
        op.h = 1;
        op.mask.assign((size_t)(run.count + 7) / 8, 0xFF);
        out.push_back(oc::move(op));
    }
}

void StructureSystem::saveAreas(AssetNode& root) const
{
    // Area <kind> <team> <cx> <cz> <cells along X> <state> <s left to grow> (the state: see AreaRun)
    for (const AreaRun& run : areaRuns(m_areas, 1 << 20, &m_areaClock))
    {
        AssetNode& n = root.addChild("Area");
        n.values = { oc::to_string((int)run.kind), oc::to_string((int)run.team), oc::to_string(run.cx), oc::to_string(run.cz),
            oc::to_string(run.count), oc::to_string((int)run.state), oc::to_string(run.remain) };
    }
}

void StructureSystem::loadAreas(const AssetNode& root)
{
    for (const AssetNode* n : root.findAll("Area"))
    {
        const int kind = n->asInt(0, -1), team = n->asInt(1, 0), cx = n->asInt(2), cz = n->asInt(3), count = n->asInt(4, 1);
        const int state = n->asInt(5, 0), remain = glm::max(n->asInt(6, 0), 0);
        if (kind < 0 || kind >= AreaKindCount || team < 0 || team >= GameMaxTeams || count < 1 || count > (1 << 20))
            continue;
        for (int i = 0; i < count; ++i)
        {
            const uint64 key = cellKey(cx + i, cz);
            if (m_cells.find(key) != m_cells.end())
                continue;
            // The tile with its saved state (set before the one pose): a load, growing with its time left, or bare.
            AreaTile& tile = m_areas[key];
            dropAreaVisual(tile);
            tile.kind = (EAreaKind)kind;
            tile.team = (uint8)team;
            tile.claim = 0;
            tile.bare = state == 2 && kind == (int)EAreaKind::Field;
            tile.regrowing = state == 1;
            tile.readyAt = m_areaClock + (double)remain;
            if (tile.regrowing)
                m_areaRegrowing.push_back(key);
            poseAreaTile(cx + i, cz, tile);
            ++m_areaVersion;
        }
    }
}

void StructureSystem::tickAreas(float deltaSec)
{
    m_areaClock += (double)deltaSec;
    m_areaCountTimer -= deltaSec;
    const bool pass = m_areaCountTimer <= 0.0f;
    if (pass)
        m_areaCountTimer = 0.5f;
    // THE REGROW: a tile whose time is over is ready again (its full size). The list may hold a tile twice or a tile that
    // is gone (an erase, a paint over it): those entries only go.
    if (pass)
        for (size_t i = 0; i < m_areaRegrowing.size(); ++i)
        {
            const uint64 key = m_areaRegrowing[i];
            const auto it = m_areas.find(key);
            if (it != m_areas.end() && it->second.regrowing)
            {
                if (it->second.readyAt > m_areaClock)
                    continue;
                it->second.regrowing = false;
                poseAreaTile((int)(int32)(uint32)(key >> 32), (int)(int32)(uint32)(key & 0xFFFFFFFFull), it->second);
            }
            m_areaRegrowing[i--] = m_areaRegrowing.back();
            m_areaRegrowing.pop_back();
        }
    // THE HEIGHTS: a tile painted where this instance had no terrain collider stands on the coarse ground. A few of them
    // are probed again each pass; with the collider there now, the tile goes onto the real ground.
    if (pass && !m_areaInexact.empty())
    {
        constexpr int c_probes = 16;
        oc::vector<uint64> again;
        for (int i = 0; i < c_probes && !m_areaInexact.empty(); ++i)
        {
            const uint64 key = m_areaInexact.back();
            m_areaInexact.pop_back();
            const auto it = m_areas.find(key);
            if (it == m_areas.end() || it->second.exact)
                continue;
            const int cx = (int)(int32)(uint32)(key >> 32), cz = (int)(int32)(uint32)(key & 0xFFFFFFFFull);
            const glm::vec3 centre = cellCentre(cx, cz);
            if (groundHeightAt(centre.x, centre.z, c_noGround) > c_noGround * 0.5f)
                poseAreaTile(cx, cz, it->second); // exact now
            else
                again.push_back(key);
        }
        m_areaInexact.insert(m_areaInexact.begin(), again.begin(), again.end()); // the others first
    }
    // THE TILES IN REACH of each harvest building (the badge, and whether it sends a worker out at all): counted again
    // when a tile or a structure came or went, and every few passes (the range is a tweak).
    constexpr int c_recountPasses = 6;
    if (pass)
        ++m_areaPass;
    if (m_areaCountedVersion == m_areaVersion && m_areaCountedRoster == m_frame.size() && !(pass && m_areaPass % c_recountPasses == 0))
        return;
    m_areaCountedVersion = m_areaVersion;
    m_areaCountedRoster = m_frame.size();
    const float rangeSq = m_settings.gatherRange * m_settings.gatherRange;
    for (Ref& ref : m_frame)
    {
        if (!isHarvestType(ref.type))
            continue;
        const EAreaKind kind = harvestAreaOf(ref.type);
        const glm::vec2 home(ref.entity->pos.x, ref.entity->pos.z);
        int count = 0, ready = 0;
        for (const auto& [key, tile] : m_areas)
        {
            if (tile.kind != kind || tile.team != ref.state->team)
                continue;
            const glm::vec3 centre = cellCentre((int)(int32)(uint32)(key >> 32), (int)(int32)(uint32)(key & 0xFFFFFFFFull));
            const glm::vec2 d = glm::vec2(centre.x, centre.z) - home;
            if (glm::dot(d, d) > rangeSq)
                continue;
            ++count;
            ready += tile.regrowing || tile.bare ? 0 : 1;
        }
        ref.areaTiles = (uint16)glm::min(count, 65535);
        ref.areaReady = (uint16)glm::min(ready, 65535);
    }
}

// ---------------------------------------------------------------- the workers

void StructureSystem::releaseAreaClaim(const Gatherer& g)
{
    if (const auto it = m_areas.find(g.tile); it != m_areas.end() && it->second.claim == g.id)
        it->second.claim = 0;
}

void StructureSystem::tickGatherers(float deltaSec)
{
    ProfileScope scope("Structures gatherers", EProfileCategory::Game);
    for (Ref& ref : m_frame)
        ref.gatherers = 0;
    for (const Gatherer& g : m_gatherers)
        if (const int home = structureIndexById(g.homeId); home >= 0)
            m_frame[home].gatherers = (uint8)glm::min((int)m_frame[home].gatherers + 1, 255);

    // How many workers a harvest building has out: its jobs x the team's staffing. None as a blueprint or rubble, with
    // no tile in reach, or on the flying ship.
    const auto wanted = [&](const Ref& ref)
    {
        if (!isHarvestType(ref.type) || ref.state->blueprint || ref.state->team >= GameMaxTeams || ref.areaTiles == 0
            || (ref.onShip && !m_shipJoined))
            return 0;
        // (x the share of the harvest jobs the defence leaves: under an alarm the workers go to the guns and the posts.)
        return (int)glm::round((float)glm::max(workersNeeded(ref.type), 0) * staffing((uint8)ref.state->team) * (1.0f - m_harvestCut[ref.state->team]));
    };
    for (int i = 0; i < (int)m_frame.size(); ++i) // one new worker per building a tick
    {
        Ref& ref = m_frame[i];
        if ((int)ref.gatherers >= wanted(ref))
            continue;
        Gatherer g;
        const glm::vec3 home = ref.entity->pos - glm::vec3(0.0f, spawnHeightOf(ref.type), 0.0f);
        g.entity = Globals::world.spawnAssetFile(c_gathererPrefab, Transform(home), true);
        if (!g.entity)
            continue;
        Globals::world.addRootEntity(g.entity);
        if (const SceneComponent* scene = getComponent<SceneComponent>(g.entity.get())) // no load, no cart (carrier.pre's children)
            for (size_t c = 1; c < scene->children.size(); ++c)
                scene->children[c]->setEnabled(false);
        g.id = m_nextGathererId++;
        g.homeId = ref.state->structureId;
        g.team = (uint8)ref.state->team;
        g.good = (uint8)areaGoodOf(harvestAreaOf(ref.type));
        g.state = Gather_Home;
        g.from = g.to = home;
        ++ref.gatherers;
        m_gatherers.push_back(oc::move(g));
    }

    const float speed = glm::max(m_settings.carrierSpeed, 0.1f);
    const float rangeSq = m_settings.gatherRange * m_settings.gatherRange;
    for (size_t k = 0; k < m_gatherers.size(); ++k)
    {
        Gatherer& g = m_gatherers[k];
        const int home = structureIndexById(g.homeId);
        const auto remove = [&]
        {
            releaseAreaClaim(g);
            if (g.entity)
                Globals::world.removeRootEntity(g.entity.get());
            if (home >= 0 && m_frame[home].gatherers > 0)
                --m_frame[home].gatherers;
            m_gatherers[k] = oc::move(m_gatherers.back());
            m_gatherers.pop_back();
            --k;
        };
        if (home < 0 || !isHarvestType(m_frame[home].type) || m_frame[home].state->blueprint)
        {
            remove(); // its building is gone, or rubble
            continue;
        }
        Ref& ref = m_frame[home];
        GameStructureComponent& s = *ref.state;
        const EAreaKind kind = harvestAreaOf(ref.type);
        const glm::vec3 homePos = ref.entity->pos - glm::vec3(0.0f, spawnHeightOf(ref.type), 0.0f);
        const auto tileIt = g.state == Gather_Home ? m_areas.end() : m_areas.find(g.tile);
        const bool tileHeld = tileIt != m_areas.end() && tileIt->second.claim == g.id;
        const auto walk = [&](const glm::vec3& from, const glm::vec3& to, uint8 state)
        {
            g.from = from;
            g.to = to;
            g.along = 0.0f;
            g.state = state;
        };

        if (g.state == Gather_Home)
        {
            if ((int)ref.gatherers > wanted(ref)) // production took the worker, or the tiles are gone
            {
                remove();
                continue;
            }
            g.timer -= deltaSec;
            if (g.timer > 0.0f)
                continue;
            g.timer = c_lookSeconds;
            if (g.load > 0.0f) // what the full store did not take: it waits here with it
            {
                const float give = glm::clamp(s.capacity[g.good] - s.store[g.good], 0.0f, g.load);
                s.store[g.good] += give;
                g.load -= give;
                if (g.load <= 1e-3f)
                    g.load = 0.0f;
                if (g.entity)
                    if (const SceneComponent* scene = getComponent<SceneComponent>(g.entity.get()); scene && scene->children.size() > 1)
                        scene->children[1]->setEnabled(g.load > 0.0f);
                if (g.load > 0.0f)
                    continue;
            }
            // The nearest free tile of the area in the workers' range: one with a load (not while the store is full: the
            // cart must take it away first), or a bare field to seed.
            const bool full = s.store[g.good] >= s.capacity[g.good] - 1e-3f;
            float bestSq = rangeSq;
            uint64 bestKey = 0;
            AreaTile* best = nullptr;
            for (auto& [key, tile] : m_areas)
            {
                if (tile.kind != kind || tile.team != s.team || tile.claim != 0 || tile.regrowing || (full && !tile.bare))
                    continue;
                const glm::vec3 centre = cellCentre((int)(int32)(uint32)(key >> 32), (int)(int32)(uint32)(key & 0xFFFFFFFFull));
                const glm::vec2 d(centre.x - homePos.x, centre.z - homePos.z);
                if (const float distSq = glm::dot(d, d); distSq <= bestSq)
                {
                    bestSq = distSq;
                    bestKey = key;
                    best = &tile;
                }
            }
            if (!best)
                continue;
            best->claim = g.id;
            g.tile = bestKey;
            const glm::vec3 centre = cellCentre((int)(int32)(uint32)(bestKey >> 32), (int)(int32)(uint32)(bestKey & 0xFFFFFFFFull));
            walk(homePos, glm::vec3(centre.x, best->y, centre.z), Gather_Out);
            continue;
        }
        if (g.state == Gather_Work)
        {
            if (!tileHeld) // the tile was erased, repainted or built over: back with nothing
            {
                g.load = 0.0f;
                walk(g.to, homePos, Gather_Back);
                continue;
            }
            g.timer -= deltaSec;
            if (g.timer > 0.0f)
                continue;
            {
                // A BARE FIELD: the worker seeded it, it grows, and the worker goes back with nothing. A tile with a load:
                // the worker takes it; a field is bare again (seed it), a mine or timber tile regrows by itself.
                const int cx = (int)(int32)(uint32)(g.tile >> 32), cz = (int)(int32)(uint32)(g.tile & 0xFFFFFFFFull);
                const bool seeded = tileIt->second.bare;
                const bool bareNow = !seeded && kind == EAreaKind::Field;
                g.load = seeded ? 0.0f : glm::max(m_settings.gatherLoad[(int)kind], 0.0f);
                releaseAreaClaim(g);
                bareNow ? setAreaBare(cx, cz) : startAreaRegrow(cx, cz);
                if (onAreaState)
                    onAreaState(cx, cz, bareNow);
                // AFTER A SEEDING IT GOES ON: to the bare field nearest to where it stands (in its building's range), with
                // no walk home between. None left: home.
                if (seeded)
                {
                    float bestSq = FLT_MAX;
                    uint64 bestKey = 0;
                    AreaTile* best = nullptr;
                    for (auto& [key, tile] : m_areas)
                    {
                        if (tile.kind != kind || tile.team != s.team || tile.claim != 0 || !tile.bare)
                            continue;
                        const glm::vec3 centre = cellCentre((int)(int32)(uint32)(key >> 32), (int)(int32)(uint32)(key & 0xFFFFFFFFull));
                        const glm::vec2 fromHome(centre.x - homePos.x, centre.z - homePos.z), d(centre.x - g.to.x, centre.z - g.to.z);
                        if (const float distSq = glm::dot(d, d); glm::dot(fromHome, fromHome) <= rangeSq && distSq < bestSq)
                        {
                            bestSq = distSq;
                            bestKey = key;
                            best = &tile;
                        }
                    }
                    if (best)
                    {
                        best->claim = g.id;
                        g.tile = bestKey;
                        const glm::vec3 centre = cellCentre((int)(int32)(uint32)(bestKey >> 32), (int)(int32)(uint32)(bestKey & 0xFFFFFFFFull));
                        walk(g.to, glm::vec3(centre.x, best->y, centre.z), Gather_Out);
                        continue;
                    }
                }
            }
            walk(g.to, homePos, Gather_Back);
            continue;
        }
        if (g.state == Gather_Out && !tileHeld) // it lost its tile on the way: back from where it stands
        {
            g.load = 0.0f;
            walk(g.entity ? glm::vec3(g.entity->pos) : g.from, homePos, Gather_Back);
            continue;
        }

        // Walking (out or back): straight over the land, on the ground.
        const glm::vec3 span = g.to - g.from;
        const float length = glm::max(glm::length(glm::vec2(span.x, span.z)), 1e-3f);
        g.along = glm::min(g.along + speed * deltaSec, length);
        const float t = g.along / length;
        glm::vec3 pos = g.from + span * t;
        pos.y = groundHeightAt(pos.x, pos.z, pos.y, /*coarse*/ true);
        if (g.entity)
        {
            constexpr float c_footRadius = 0.3f; // its track in the snow
            if (const float moved = glm::distance(glm::vec3(g.entity->pos), pos); moved > 0.0f && moved < 6.0f)
                Globals::rendererVK.addSnowTrack(g.entity->pos, pos, c_footRadius);
            g.entity->pos = pos;
            if (span.x * span.x + span.z * span.z > 1e-6f) // an entity's forward is -Z
                g.entity->rot = glm::angleAxis(std::atan2(-span.x, -span.z), glm::vec3(0.0f, 1.0f, 0.0f));
            if (const SceneComponent* scene = getComponent<SceneComponent>(g.entity.get()); scene && scene->children.size() > 1)
                scene->children[1]->setEnabled(g.load > 0.0f); // the load in its hands
        }
        if (g.along < length)
            continue;
        if (g.state == Gather_Out)
        {
            g.state = Gather_Work;
            g.timer = glm::max(tileIt != m_areas.end() && tileIt->second.bare ? m_settings.seedTime : m_settings.gatherTime, 0.0f);
        }
        else // back home: the load goes into the building's store
        {
            g.state = Gather_Home; // (the home state puts the load into the store, as much as it has room for)
            g.timer = 0.0f;
        }
    }
}
