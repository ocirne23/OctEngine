module Game;

import Core;
import Core.glm;
import Core.Log;
import Core.Transform;
import Entity;
import Force;
import Physics; // the sandbox world's ground: terrain rays, tree / rock overlap, the water surface
import RendererVK; // the snow site map's invalidation
import Spatial;
import :Structures;
import :Sound;

// GRID PLACEMENT + the spawn/remove seams (see Structures.ixx): the snap, the footprints, the
// per-cell occupancy hash the derived links and every placement run on, cellsFree / planCrossing
// (validated at aim AND at apply - the MP seam), and the one spawn path every structure enters
// through (spawnStructure) with its bookkeeping counterpart (removeStructureBookkeeping).

// Per-type PREFABS - the only consumer is spawnStructure (the names/heights tables live in
// Structures.cpp behind structureTypeName / spawnHeightOf).
static constexpr const char* structurePrefabs[] = {
    "Entities/Game/emitter.pre", "Entities/Game/generator.pre",
    "Entities/Game/lumberyard.pre", "Entities/Game/battery.pre", "Entities/Game/fueltank.pre",
    "Entities/Game/solar.pre", "Entities/Game/fabricator.pre", "Entities/Game/bastion.pre",
    "Entities/Game/barracks.pre", "Entities/Game/wall.pre",
    "Entities/Game/turret.pre", "Entities/Game/mineralstorage.pre", "Entities/Game/constructor.pre",
    "Entities/Game/base.pre", "Entities/Game/cablePower.pre", "Entities/Game/cablePipe.pre",
    "Entities/Game/cableConveyor.pre", "Entities/Game/crossing.pre", "Entities/Game/crossing.pre",
    "Entities/Game/crossing.pre", "Entities/Game/house.pre",   // the three crossings share one
    "Entities/Game/medic.pre", "Entities/Game/quarry.pre",      // mesh; applyStructureTint hues it
    "Entities/Game/bridge.pre", "Entities/Game/gate.pre", "Entities/Game/lens.pre",
    "Entities/Game/searchlight.pre", "Entities/Game/walkway.pre", "Entities/Game/armory.pre",
    "Entities/Game/magetower.pre", "Entities/Game/shipRail.pre", "Entities/Game/cannon.pre",
    "Entities/Game/ammoWorks.pre", "Entities/Game/ammoStore.pre",
    "Entities/Game/wardResist.pre", "Entities/Game/wardAbsorb.pre", "Entities/Game/wardRetaliate.pre",
    "Entities/Game/watchPost.pre", "Entities/Game/ballista.pre", "Entities/Game/farm.pre",
    "Entities/Game/areaField.pre", "Entities/Game/areaMine.pre", "Entities/Game/areaTimber.pre" }; // (the areas: a tile's visual, Areas.cpp)
static_assert(oc::size(structurePrefabs) == (size_t)EStructureType::Count);

// ---------------------------------------------------------------- grid placement

glm::vec3 StructureSystem::snapToGrid(EStructureType type, const glm::vec3& groundPos)
{
    // Odd footprints center on a CELL, even ones on a corner - either way the footprint covers
    // whole cells exactly.
    const float offset = (footprintCellsOf(type) & 1) ? GridCellSize * 0.5f : 0.0f;
    const auto snap = [&](float v) { return std::round((v - offset) / GridCellSize) * GridCellSize + offset; };
    return glm::vec3(snap(groundPos.x), 0.0f, snap(groundPos.z));
}

glm::ivec2 StructureSystem::footprintExtent(EStructureType t, const glm::quat& rot)
{
    if (!isCrossingType(t))
        return glm::ivec2(footprintCellsOf(t));
    // 1x3 along the facing, quantized to an axis at placement (entity -Z = forward).
    const glm::vec3 forward = rot * glm::vec3(0.0f, 0.0f, -1.0f);
    return glm::abs(forward.x) >= glm::abs(forward.z) ? glm::ivec2(3, 1) : glm::ivec2(1, 3);
}

bool StructureSystem::footprintAreaClear(EStructureType type, const glm::vec3& p, const glm::quat& rot) const
{
    const glm::ivec2 ext = footprintExtent(type, rot);
    const glm::vec2 half(ext.x * GridCellSize * 0.5f, ext.y * GridCellSize * 0.5f);
    if (m_hasBounds && (p.x - half.x < m_boundsMin.x - 1e-3f || p.x + half.x > m_boundsMax.x + 1e-3f
        || p.z - half.y < m_boundsMin.y - 1e-3f || p.z + half.y > m_boundsMax.y + 1e-3f))
        return false; // footprints stay fully inside the arena
    for (const glm::vec4& r : m_terrainBlocked) // co-op rock rects (minX, minZ, maxX, maxZ)
        if (p.x + half.x > r.x + 1e-3f && p.x - half.x < r.z - 1e-3f
            && p.z + half.y > r.y + 1e-3f && p.z - half.y < r.w - 1e-3f)
            return false; // impassable terrain: nothing builds in a rock (unit spawns skip it too)
    // THE LANDED SHIP's deck: its tiles are the ship's (a placement there aims at the deck: placeShipStructure).
    if (m_shipJoined)
    {
        bool onDeck = false;
        forEachFootprintCell(type, p, rot, [&](int cx, int cz)
        {
            onDeck = onDeck || worldCellOnDeck(cx, cz) || m_gangwayRoad.find(cellKey(cx, cz)) != m_gangwayRoad.end(); // or its stairs
        });
        if (onDeck)
            return false;
    }
    // A resource node (the flat maps) keeps its own ground, 2x2 cells: nothing builds on the deposit.
    constexpr float c_nodeHalf = GridCellSize;
    for (const Node& n : m_nodes)
    {
        const glm::vec3 q = snapToGrid(EStructureType::Lumberyard, glm::vec3(n.pos.x, 0.0f, n.pos.z)); // an even footprint: a cell corner
        if (glm::abs(p.x - q.x) < half.x + c_nodeHalf - 1e-3f && glm::abs(p.z - q.z) < half.y + c_nodeHalf - 1e-3f)
            return false;
    }
    return true;
}

bool StructureSystem::cellsFree(EStructureType type, const glm::vec3& p, const glm::quat& rot,
    bool ignoreCables) const
{
    if (!footprintAreaClear(type, p, rot))
        return false;
    // PER-CELL occupancy (the hash the derived links run on): buildings refuse ANY occupied cell,
    // a cable may slot UNDER a crossing's free middle cell, a crossing may bridge OVER exactly one
    // cable in its middle cell. ignoreCables treats cable cells as open (unit-spawn probe).
    bool free = true;
    int cellIdx = -1;
    forEachFootprintCell(type, p, rot, [&](int cx, int cz)
    {
        ++cellIdx;
        if (!free)
            return;
        const auto it = m_cells.find(cellKey(cx, cz));
        if (it == m_cells.end())
            return; // empty cell
        const CellEntry& entry = it->second;
        const int occIdx = structureIndexById(entry.id);
        const EStructureType occ = occIdx >= 0 ? m_frame[occIdx].type : EStructureType::Emitter;
        if (ignoreCables && isWalkThrough(occ))
            return; // walk-through pieces do not block a unit spawn point
        if (isCableType(type))
        {
            // A cable may enter an existing crossing's MIDDLE cell (its center) while it is free.
            if (occIdx >= 0 && isCrossingType(occ) && entry.underId == 0 && isCrossingCenter(occIdx, cx, cz))
                return;
            free = false;
            return;
        }
        if (isCrossingType(type))
        {
            // The MIDDLE cell (index 1 of the 3) may bridge exactly one plain cable OR another
            // crossing's END cell (an end counts as cable for bridging); the ends must be free.
            const bool middle = cellIdx == 1;
            if (middle && occIdx >= 0 && entry.underId == 0 && isBridgeable(occIdx, cx, cz))
                return;
            free = false;
            return;
        }
        // A GUN may stand ON a road piece (the Road, the Bridge) or a walkway DECK: it rides the cell's underId.
        if (isGunType(type) && occIdx >= 0 && entry.underId == 0)
        {
            const Ref& o = m_frame[occIdx];
            if (o.type == EStructureType::CableConveyor || o.type == EStructureType::Bridge
                || (o.type == EStructureType::Walkway && o.walkDir < 0))
                return;
        }
        free = false; // buildings refuse any occupied cell (cables included - no building on a cable)
    });
    return free;
}

// ---------------------------------------------------------------- the sandbox world's ground

float StructureSystem::groundHeightAt(float x, float z, float fallback, bool coarse) const
{
    if (!m_terrainGround)
        return 0.0f;
    // From far above, through any height the generator makes: the terrain layer alone, so trees, structures and
    // capsules never count as ground.
    constexpr float c_rayTop = 6000.0f;
    const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(glm::vec3(x, c_rayTop, z),
        glm::vec3(0.0f, -2.0f * c_rayTop, 0.0f), PhysicsLayers::bit("Terrain"));
    if (hit.hit)
        return hit.point.y;
    // No collider there (it exists only around the players and the Base): the coarse terrain height, for a caller that
    // takes it (a spawn height - never a building's: its ground must be exact).
    return coarse && m_groundSource ? m_groundSource(x, z, fallback) : fallback;
}

StructureSystem::EGroundFit StructureSystem::groundFit(EStructureType type, const glm::vec3& p, const glm::quat& rot,
    float& outY) const
{
    outY = 0.0f;
    if (!m_terrainGround)
        return EGroundFit::Ok;
    const glm::ivec2 ext = footprintExtent(type, rot);
    const glm::vec2 half(ext.x * GridCellSize * 0.5f, ext.y * GridCellSize * 0.5f);
    const glm::vec2 inset = glm::max(half - 0.05f, glm::vec2(0.0f)); // just inside the footprint edge
    float low = FLT_MAX, high = -FLT_MAX, center = 0.0f;
    for (int iz = -1; iz <= 1; ++iz)
        for (int ix = -1; ix <= 1; ++ix)
        {
            const float h = groundHeightAt(p.x + (float)ix * inset.x, p.z + (float)iz * inset.y, -FLT_MAX);
            if (h == -FLT_MAX)
                return EGroundFit::NoGround; // no collider under part of it (outside the streamed ring)
            low = glm::min(low, h);
            high = glm::max(high, h);
            if (ix == 0 && iz == 0)
                center = h;
        }
    const bool flatPiece = isCableOrCrossing(type); // a slab on the ground, no box to sink
    outY = flatPiece ? center : low; // set before the refusals too: a red ghost still stands on the ground
    // WATER over the ground: a refusal - except for the types that stand on water (the Bridge, the Gate, the Walkway). For those the
    // water SURFACE is the ground from here on: the stand height, the step test (the bed under it does not count) and
    // the tree / rock box.
    if (Globals::physics.isWaterActive())
    {
        const float water = Globals::physics.sampleWaterHeight(p.x, p.z);
        if (water > low + 0.05f)
        {
            if (!standsOnWater(type))
                return EGroundFit::Water;
            low = water;
            high = glm::max(high, water);
            outY = water;
        }
    }
    // "Max ground step (m)" 0 = no slope limit (the default): a building stands on its lowest sample and sinks into the
    // high side.
    if (m_settings.maxGroundStep > 0.0f && high - low > m_settings.maxGroundStep * (flatPiece ? 2.0f : 1.0f))
        return EGroundFit::Steep;
    // Trees and rocks (their world colliders): the box from the lowest ground up to the structure's top, a hair
    // inside the footprint so a trunk just touching the edge of the next cell does not count.
    const float top = high + glm::max(spawnHeightOf(type) * 2.0f, 0.5f);
    const glm::vec3 boxCenter(p.x, (low + top) * 0.5f, p.z);
    const glm::vec3 boxHalf(inset.x, (top - low) * 0.5f, inset.y);
    if (Globals::physics.overlapBoxAny(boxCenter, boxHalf, PhysicsLayers::bit("Vegetation")))
        return EGroundFit::Blocked;
    return EGroundFit::Ok;
}

const char* StructureSystem::groundFitReason(EGroundFit fit)
{
    switch (fit)
    {
    case EGroundFit::NoGround: return "no ground";
    case EGroundFit::Steep:    return "too steep";
    case EGroundFit::Water:    return "under water";
    case EGroundFit::Blocked:  return "tree or rock in the way";
    default:                   return "";
    }
}

bool StructureSystem::actorInFootprint(EStructureType type, const glm::vec3& p)
{
    // A UNIT OR A PLAYER standing on the cells blocks the placement: the structure would spawn inside it and the
    // solver would fling whatever it engulfs (nothing moves a body out of a building afterwards). Checked at aim
    // (red ghost) AND in placeStructure (the MP seam) - actors move between the two.
    // Cables/crossings/solars are WALK-THROUGH (their collider ignores bodies), so standing on the
    // cells never blocks them; a GATE's collider ignores the players, so a player does not block a gate.
    // The SHIP'S RAIL too: its tile is walked on (a deck tile), and its pieces are thin boxes on the deck's outer edge - the
    // player who rebuilds its rubble, and the units on the deck beside it, stand on and around that tile.
    if (isWalkThrough(type) || type == EStructureType::ShipRail)
        return false;
    const bool playersPass = type == EStructureType::Gate;
    constexpr float actorRadius = 0.7f; // capsule/unit body, generous by design
    const float half = footprintCellsOf(type) * GridCellSize * 0.5f + actorRadius;
    bool blocked = false;
    Globals::spatialIndex.forEachInSphere(glm::dvec3(p), half * 1.5f, SpatialLayer_Render, [&](uint64 user)
    {
        Entity* entity = reinterpret_cast<Entity*>(user);
        const GameUnitComponent* unit = getComponent<GameUnitComponent>(entity);
        if (!unit || !unit->alive() || (unit->puppet && playersPass)) // a puppet = a player capsule
            return true;
        if (glm::abs(entity->pos.x - p.x) < half && glm::abs(entity->pos.z - p.z) < half)
            blocked = true;
        return !blocked; // one blocker is the answer: stop
    });
    return blocked;
}

// ---------------------------------------------------------------- spawn/destroy

int StructureSystem::spawnStructure(uint32 id, EStructureType type, const glm::vec3& pos,
    const glm::quat& rot, uint8 team, bool built, bool insert, bool onShip)
{
    EntityPtr entity = Globals::world.spawnAssetFile(structurePrefabs[(int)type],
        Transform(pos, 1.0f, rot), true);
    if (!entity)
        return -1;
    GameStructureComponent* state = getComponent<GameStructureComponent>(entity.get());
    if (!state)
    {
        Log::warning(oc::string(structurePrefabs[(int)type])
            + " has no GameStructure component - placement refused");
        return -1;
    }
    entity->setName(structureTypeName(type));
    Globals::world.addRootEntity(entity);
    state->structureId = id;
    state->team = team;
    const float healthMax = healthMaxOf(type);
    state->healthMax = healthMax;
    state->blueprint = !built;
    state->health = built ? healthMax : 1.0f; // health IS the build progress
    if (ForceComponent* fc = getComponent<ForceComponent>(entity.get()))
        fc->emitter.setTeam(team); // prefabs author team 0 - the builder's team owns the field
    Ref ref;
    ref.owner = entity; // owning: the roster's raw pointers can never dangle
    ref.entity = entity.get();
    ref.onShip = onShip; // before the snow site's invalidation below (the ship's are movers: none)
    ref.state = state;
    ref.type = type;
    if (isCableType(type) || type == EStructureType::WatchPost) // cache the 4 render-only arm children (see updateArms)
    {
        static constexpr const char* cableArms[4] = { "ArmPX", "ArmNX", "ArmPZ", "ArmNZ" };
        static constexpr const char* railArms[4] = { "RailPX", "RailNX", "RailPZ", "RailNZ" }; // the Watch post's railings
        const char* const* armNames = type == EStructureType::WatchPost ? railArms : cableArms;
        if (const SceneComponent* sc = getComponent<SceneComponent>(entity.get()))
            for (const EntityPtr& child : sc->children)
                for (int a = 0; a < 4; ++a)
                    if (oc::string_view(child->getName()) == armNames[a])
                        ref.arms[a] = child.get();
    }
    if (type == EStructureType::Searchlight || type == EStructureType::Constructor) // the turning `Head` (poseAimHeads)
        if (const SceneComponent* sc = getComponent<SceneComponent>(entity.get()))
            for (const EntityPtr& child : sc->children)
                if (oc::string_view(child->getName()) == "Head")
                    ref.head = child.get();
    stampTuning(ref);
    applyStructureTint(ref); // blueprint gray until built
    m_nextStructureId = glm::max(m_nextStructureId, id + 1);
    m_byId[id] = (int)m_frame.size();
    m_frame.push_back(ref);
    if (insert)
        insertCells(m_frame.back()); // the occupancy hash the derived links + placement run on
    invalidateSnowSite(m_frame.back(), /*hide*/ false); // its roof shelters and carries snow once the site map sees it
    markLinksDirty();
    m_carrierPassTimer = 0.0f; // the walkers' ~1 s pass at once: a new blueprint gets its stone without the wait
    if (!built) // a blueprint goes down (a load or a join replay spawns built structures: silent)
        GameSound::post(EGameSound::StructurePlaced, pos, isCableOrCrossing(type) ? 0.5f : 1.0f);
    return (int)m_frame.size() - 1;
}

// Deregister + full bookkeeping, WITHOUT touching the world's root list - shared by the game's own
// removal (destroyStructureAt) and by onWorldRootRemoved for out-of-band deletions.
void StructureSystem::invalidateSnowSite(const Ref& s, bool hide) const
{
    if (s.onShip || !s.entity)
        return;
    const glm::ivec2 ext = footprintExtent(s.type, s.entity->rot);
    const glm::vec2 half = glm::vec2(ext) * (0.5f * GridCellSize) + 1.0f; // + a metre of eaves and props
    const glm::vec2 centre(s.entity->pos.x, s.entity->pos.z);
    Globals::rendererVK.invalidateSnowSite(centre - half, centre + half, hide);
}

void StructureSystem::removeStructureBookkeeping(size_t index)
{
    const Ref s = m_frame[index]; // owning copy: the entity stays alive through the bookkeeping
    const uint32 id = s.state->structureId;
    invalidateSnowSite(s, /*hide*/ true);
    GameSound::post(EGameSound::StructureCollapse, s.entity->pos, isCableOrCrossing(s.type) || s.state->blueprint ? 0.3f : 1.0f);
    if (s.rubbleVisual) // its rubble pile goes with it
        Globals::world.removeRootEntity(s.rubbleVisual.get());
    if (s.walkPiece) // a Walkway's deck or stairs
        Globals::world.removeRootEntity(s.walkPiece.get());
    if (s.walkLegs) // ... and a deck's legs
        Globals::world.removeRootEntity(s.walkLegs.get());
    clearWardPieces(s); // the wards' pieces on a wall segment
    eraseCells(s); // promotes an under-cable back to primary occupant
    markLinksDirty(); // the transport graph rebuilds before its next tick (roster pointers)
    if (s.onShip)
        ++m_shipRevision; // its box leaves the ship's body
    m_frame.erase(m_frame.begin() + index);
    m_byId.clear();
    for (int i = 0; i < (int)m_frame.size(); ++i)
        m_byId[m_frame[i].state->structureId] = i;
    if (onStructureRemoved)
        onStructureRemoved(id);
}

void StructureSystem::destroyStructureAt(size_t index)
{
    Entity* entity = m_frame[index].entity;
    const EntityPtr keepAlive = m_frame[index].owner; // outlive the roster erase below
    removeStructureBookkeeping(index); // deregister FIRST: removeRootEntity's callback then no-ops
    Globals::world.removeRootEntity(entity);
}

// Any root leaving the world (editor delete, script destroy request - paths that never reach
// destroyStructureAt). Ours are deregistered by then, so this only fires for out-of-band removals.
void StructureSystem::onWorldRootRemoved(const Entity* entity)
{
    const int index = structureIndexByEntity(entity);
    if (index >= 0)
        removeStructureBookkeeping((size_t)index);
}

void StructureSystem::applyDemolishRequest(uint32 id, uint8 team)
{
    const int index = structureIndexById(id);
    if (index < 0)
        return; // already gone
    if ((m_frame[index].type == EStructureType::Base && !m_frame[index].state->blueprint) || m_frame[index].type == EStructureType::ShipRail)
        return; // a built Base is not deletable (a blueprint is: a misplaced one), nor is the ship's wall
    if (m_frame[index].state->team != team)
        return; // only the owning team demolishes its structures
    Log::info(oc::string(structureTypeName(m_frame[index].type)) + " demolished");
    destroyStructureAt((size_t)index);
}

void StructureSystem::spawnBase(const glm::vec3& groundPos, uint8 team)
{
    // Same grid snap every placement gets (3x3 = odd footprint -> centered on a CELL): an
    // unsnapped Base sat half a cell off, so nothing placed next to it could line up flush.
    const glm::vec3 pos = snapToGrid(EStructureType::Base, groundPos)
        + glm::vec3(0.0f, groundPos.y + spawnHeightOf(EStructureType::Base), 0.0f);
    const int index = spawnStructure(m_nextStructureId++, EStructureType::Base, pos,
        glm::quat(1.0f, 0.0f, 0.0f, 0.0f), team, /*built*/ true);
    if (index >= 0)
        stockBase(m_frame[index]);
}

// A Base that starts to work (spawned, or a placed one's blueprint is built for the first time): the starting war chest +
// a FULL shield battery (it drains like any emitter).
void StructureSystem::stockBase(const Ref& base)
{
    base.state->store[2] = glm::min(m_settings.startMinerals, m_settings.mineralBaseCapacity);
    base.state->store[0] = base.state->capacity[0];
    base.state->store[GoodFood] = glm::min(m_settings.startFood, m_settings.foodBaseCapacity);
}

bool StructureSystem::teamBase(uint8 team, glm::vec3& outPos) const
{
    for (const Ref& ref : m_frame)
        if (ref.type == EStructureType::Base && ref.state->team == team)
        {
            outPos = ref.entity->pos - glm::vec3(0.0f, spawnHeightOf(EStructureType::Base), 0.0f);
            return true;
        }
    return false;
}

StructureSystem::EBaseFit StructureSystem::baseFit(EStructureType type, const glm::vec3& groundPos, uint8 team) const
{
    glm::vec3 base;
    const bool hasBase = teamBase(team, base);
    if (type == EStructureType::Base)
        return hasBase ? EBaseFit::HasBase : EBaseFit::Ok; // one per team
    if (!m_baseLand)
        return EBaseFit::Ok;
    if (!hasBase)
        return EBaseFit::NoBase;
    const glm::vec2 d(groundPos.x - base.x, groundPos.z - base.z);
    const float radius = m_settings.baseBuildRadius;
    return glm::dot(d, d) <= radius * radius ? EBaseFit::Ok : EBaseFit::TooFar;
}

const char* StructureSystem::baseFitReason(EBaseFit fit)
{
    switch (fit)
    {
    case EBaseFit::HasBase: return "the Beacon stands already";
    case EBaseFit::NoBase:  return "place the Beacon first";
    case EBaseFit::TooFar:  return "outside the Beacon's circle";
    default:                return "";
    }
}

void StructureSystem::placeStructure(EStructureType type, const glm::vec3& groundPos,
    const glm::vec3& facing, uint8 team)
{
    if (!isPlaceableType(type) || isAreaType(type) || (int)team >= GameMaxTeams)
        return; // (an area is painted: applyAreaOp)
    if (baseFit(type, groundPos, team) != EBaseFit::Ok)
        return; // a second Base, or off the Base's land
    // Orientation FIRST (a crossing's footprint depends on it), then the grid validation.
    // Crossings: the facing quantized to an axis (default +X).
    glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
    if (isCrossingType(type))
    {
        glm::vec2 dir(1.0f, 0.0f);
        if (glm::abs(facing.x) >= glm::abs(facing.z) && glm::abs(facing.x) > 1e-4f)
            dir = glm::vec2(facing.x > 0.0f ? 1.0f : -1.0f, 0.0f);
        else if (glm::abs(facing.z) > 1e-4f)
            dir = glm::vec2(0.0f, facing.z > 0.0f ? 1.0f : -1.0f);
        rot = glm::angleAxis(std::atan2(-dir.x, -dir.y), glm::vec3(0.0f, 1.0f, 0.0f));
    }
    // A CANNON faces the given direction, in eighths of a turn (an entity's forward is -Z).
    if (isRotatedPlacement(type) && glm::abs(facing.x) + glm::abs(facing.z) > 1e-4f)
    {
        const float step = glm::quarter_pi<float>();
        const float yaw = glm::round(std::atan2(-facing.x, -facing.z) / step) * step;
        rot = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    }
    // GRID: every placement snaps and occupied cells
    // refuse - validated HERE, the MP seam, not just at aim time. A CROSSING goes through
    // planCrossing instead: its END cells may hold own-medium cables, which it REPLACES (below,
    // right before the spawn, so the cells are free when insertCells runs).
    const glm::vec3 snappedGround = snapToGrid(type, groundPos);
    CrossingPlan crossing;
    if (isCrossingType(type))
        crossing = planCrossing(type, snappedGround, rot, team);
    else
        crossing.valid = cellsFree(type, snappedGround, rot);
    if (!crossing.valid || actorInFootprint(type, snappedGround))
        return; // overlap raced the ghost - silently refused (it already showed red)
    // The ground (sandbox world): re-tested here like the cells. With NO collider under it on this instance - a
    // client building far from the server's camera, outside the server's collider ring - the requester's own height
    // stands (its aim ran the full test against its own colliders).
    float groundY = 0.0f;
    if (isGunType(type) && cannonStandY(snappedGround, groundY))
    {
        // on a road piece or a walkway deck: it stands on that, whatever the ground under it
    }
    else if (const EGroundFit fit = groundFit(type, snappedGround, rot, groundY); fit == EGroundFit::NoGround)
        groundY = groundPos.y;
    else if (fit != EGroundFit::Ok)
        return;
    const glm::vec3 pos = snappedGround + glm::vec3(0.0f, groundY + spawnHeightOf(type), 0.0f);
    // The crossing's END cells give way to it: the own-medium segments they held are redundant
    // (an end conducts that medium) and would refuse the placement. Their networks re-derive.
    for (const uint32 id : crossing.replace)
        if (id != 0)
            if (const int idx = structureIndexById(id); idx >= 0)
                destroyStructureAt((size_t)idx);
    // CHEAT ("Free instant build", Synced - the server's value rules): skip the blueprint phase. THE BASE is always
    // built at once and free: it starts the base, and nothing else can be built before it (baseFit).
    const int index = spawnStructure(m_nextStructureId++, type, pos, rot, team,
        /*built*/ m_settings.cheatInstantBuild || type == EStructureType::Base);
    if (index >= 0 && type == EStructureType::Base && !m_frame[index].state->blueprint)
        stockBase(m_frame[index]); // (instant build: no blueprint phase to end)
    if (index >= 0 && onStructurePlaced)
        onStructurePlaced(index);
}

// ---------------------------------------------------------------- cells + derived links

void StructureSystem::insertCells(const Ref& s)
{
    const uint32 id = s.state->structureId;
    forEachFootprintCell(s.type, s.entity->pos, s.entity->rot, [&](int cx, int cz)
    {
        eraseAreaTile(cx, cz); // a structure REPLACES the area tile under it
        CellEntry& entry = m_cells[cellKey(cx, cz)];
        if (entry.id == 0)
        {
            entry.id = id;
            return;
        }
        // Sharing is only ever a crossing's middle over a cable or over another crossing's end
        // (cellsFree enforced it). Whichever arrives
        // second, the CROSSING is the primary occupant and the cable rides underId.
        if (isCrossingType(s.type))
        {
            entry.underId = entry.id;
            entry.id = id;
        }
        else
            entry.underId = id;
    });
}

void StructureSystem::eraseCells(const Ref& s)
{
    const uint32 id = s.state->structureId;
    forEachFootprintCell(s.type, s.entity->pos, s.entity->rot, [&](int cx, int cz)
    {
        const auto it = m_cells.find(cellKey(cx, cz));
        if (it == m_cells.end())
            return;
        CellEntry& entry = it->second;
        if (entry.id == id)
        {
            if (entry.underId != 0) // the under-cable becomes the primary occupant again
            {
                entry.id = entry.underId;
                entry.underId = 0;
            }
            else
                m_cells.erase(it);
        }
        else if (entry.underId == id)
            entry.underId = 0;
    });
}

int StructureSystem::cableSegmentAt(int cx, int cz, bool builtOnly) const
{
    const auto it = m_cells.find(cellKey(cx, cz));
    if (it == m_cells.end())
        return -1;
    // The under-cable stands in when a crossing bridges the cell - which is also what keeps a
    // crossing from unioning with the cable passing under it (the crossing itself is not a cable).
    for (const uint32 id : { it->second.id, it->second.underId })
    {
        if (id == 0)
            continue;
        const int index = structureIndexById(id);
        if (index >= 0 && isCableType(m_frame[index].type)
            && (!builtOnly || !m_frame[index].state->blueprint))
            return index;
    }
    return -1;
}

bool StructureSystem::isCrossingCenter(int index, int cx, int cz) const
{
    const glm::vec3& p = m_frame[index].entity->pos;
    return (int)std::lround(p.x / GridCellSize - 0.5f) == cx
        && (int)std::lround(p.z / GridCellSize - 0.5f) == cz;
}

bool StructureSystem::isBridgeable(int index, int cx, int cz) const
{
    const EStructureType t = m_frame[index].type;
    return isCableType(t) || (isCrossingType(t) && !isCrossingCenter(index, cx, cz));
}

int StructureSystem::bridgeableAt(const glm::vec3& p) const
{
    const int cx = (int)std::lround(p.x / GridCellSize - 0.5f);
    const int cz = (int)std::lround(p.z / GridCellSize - 0.5f);
    const auto it = m_cells.find(cellKey(cx, cz));
    if (it == m_cells.end() || it->second.underId != 0)
        return -1;
    const int index = structureIndexById(it->second.id);
    return index >= 0 && isBridgeable(index, cx, cz) ? index : -1;
}

StructureSystem::CrossingPlan StructureSystem::planCrossing(EStructureType type, const glm::vec3& p,
    const glm::quat& rot, uint8 team) const
{
    CrossingPlan plan;
    if (!isCrossingType(type) || !footprintAreaClear(type, p, rot))
        return plan;
    const int medium = crossingMediumOf(type);
    int cellIdx = -1;
    int replaceCount = 0;
    bool blocked = false;
    forEachFootprintCell(type, p, rot, [&](int cx, int cz)
    {
        ++cellIdx;
        if (blocked)
            return;
        const auto it = m_cells.find(cellKey(cx, cz));
        if (it == m_cells.end())
            return; // empty cell
        const CellEntry& entry = it->second;
        const int occIdx = structureIndexById(entry.id);
        if (occIdx < 0 || entry.underId != 0)
        {
            blocked = true; // a stale id, or a cell that already bridges something
            return;
        }
        if (cellIdx == 1) // the MIDDLE bridges one plain cable or another crossing's END
        {
            blocked = !isBridgeable(occIdx, cx, cz);
            return;
        }
        // An END: only this crossing's OWN medium as a plain cable, own team - that segment is
        // redundant under the end and gets replaced. Anything else blocks.
        if (cableMediumOf(m_frame[occIdx].type) == medium && m_frame[occIdx].state->team == team)
            plan.replace[replaceCount++] = entry.id;
        else
            blocked = true;
    });
    plan.valid = !blocked;
    return plan;
}
