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

// Grid placement and the spawn/remove seams. Every placement is validated at aim AND at apply (the MP seam).

// Per-type prefabs, read only by spawnStructure.
static constexpr const char* structurePrefabs[] = {
    "Entities/Game/emitter.pre", "Entities/Game/generator.pre",
    "Entities/Game/lumberyard.pre", "Entities/Game/battery.pre", "Entities/Game/fueltank.pre",
    "Entities/Game/solar.pre", "Entities/Game/fabricator.pre", "Entities/Game/bastion.pre",
    "Entities/Game/barracks.pre", "Entities/Game/wall.pre",
    "Entities/Game/turret.pre", "Entities/Game/mineralstorage.pre", "Entities/Game/constructor.pre",
    "Entities/Game/base.pre", "Entities/Game/cablePower.pre", "Entities/Game/cablePipe.pre",
    "Entities/Game/cableConveyor.pre", "Entities/Game/crossing.pre", "Entities/Game/crossing.pre",
    "Entities/Game/crossing.pre", "Entities/Game/house.pre",
    "Entities/Game/medic.pre", "Entities/Game/quarry.pre",
    "Entities/Game/bridge.pre", "Entities/Game/gate.pre", "Entities/Game/lens.pre",
    "Entities/Game/searchlight.pre", "Entities/Game/walkway.pre", "Entities/Game/armory.pre",
    "Entities/Game/magetower.pre", "Entities/Game/shipRail.pre", "Entities/Game/cannon.pre",
    "Entities/Game/ammoWorks.pre", "Entities/Game/ammoStore.pre",
    "Entities/Game/wardResist.pre", "Entities/Game/wardAbsorb.pre", "Entities/Game/wardRetaliate.pre",
    "Entities/Game/watchPost.pre", "Entities/Game/ballista.pre", "Entities/Game/farm.pre",
    "Entities/Game/areaField.pre", "Entities/Game/areaMine.pre", "Entities/Game/areaTimber.pre" };
static_assert(oc::size(structurePrefabs) == (size_t)EStructureType::Count);

// ---------------------------------------------------------------- grid placement

glm::vec3 StructureSystem::snapToGrid(EStructureType type, const glm::vec3& groundPos)
{
    // Odd footprints centre on a cell, even ones on a corner.
    const float offset = (footprintCellsOf(type) & 1) ? GridCellSize * 0.5f : 0.0f;
    const auto snap = [&](float v) { return std::round((v - offset) / GridCellSize) * GridCellSize + offset; };
    return glm::vec3(snap(groundPos.x), 0.0f, snap(groundPos.z));
}

glm::ivec2 StructureSystem::footprintExtent(EStructureType t, const glm::quat& rot)
{
    if (!isCrossingType(t))
        return glm::ivec2(footprintCellsOf(t));
    // A crossing is 1x3 along the facing, quantized to an axis (entity -Z = forward).
    const glm::vec3 forward = rot * glm::vec3(0.0f, 0.0f, -1.0f);
    return glm::abs(forward.x) >= glm::abs(forward.z) ? glm::ivec2(3, 1) : glm::ivec2(1, 3);
}

bool StructureSystem::footprintAreaClear(EStructureType type, const glm::vec3& p, const glm::quat& rot) const
{
    const glm::ivec2 ext = footprintExtent(type, rot);
    const glm::vec2 half(ext.x * GridCellSize * 0.5f, ext.y * GridCellSize * 0.5f);
    if (m_hasBounds && (p.x - half.x < m_boundsMin.x - 1e-3f || p.x + half.x > m_boundsMax.x + 1e-3f
        || p.z - half.y < m_boundsMin.y - 1e-3f || p.z + half.y > m_boundsMax.y + 1e-3f))
        return false;
    for (const glm::vec4& r : m_terrainBlocked) // co-op rock rects (minX, minZ, maxX, maxZ)
        if (p.x + half.x > r.x + 1e-3f && p.x - half.x < r.z - 1e-3f
            && p.z + half.y > r.y + 1e-3f && p.z - half.y < r.w - 1e-3f)
            return false;
    // A landed ship's deck belongs to the ship: placements there go through placeShipStructure.
    if (m_shipJoined)
    {
        bool onDeck = false;
        forEachFootprintCell(type, p, rot, [&](int cx, int cz)
        {
            onDeck = onDeck || worldCellOnDeck(cx, cz) || m_gangwayRoad.find(cellKey(cx, cz)) != m_gangwayRoad.end();
        });
        if (onDeck)
            return false;
    }
    // A resource node keeps 2x2 cells of its own: nothing builds on the deposit.
    constexpr float c_nodeHalf = GridCellSize;
    for (const Node& n : m_nodes)
    {
        const glm::vec3 q = snapToGrid(EStructureType::Lumberyard, glm::vec3(n.pos.x, 0.0f, n.pos.z));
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
    // Per-cell occupancy: buildings refuse any occupied cell. ignoreCables opens cable cells (unit-spawn probe).
    bool free = true;
    int cellIdx = -1;
    forEachFootprintCell(type, p, rot, [&](int cx, int cz)
    {
        ++cellIdx;
        if (!free)
            return;
        const auto it = m_cells.find(cellKey(cx, cz));
        if (it == m_cells.end())
            return;
        const CellEntry& entry = it->second;
        const int occIdx = structureIndexById(entry.id);
        const EStructureType occ = occIdx >= 0 ? m_frame[occIdx].type : EStructureType::Emitter;
        if (ignoreCables && isWalkThrough(occ))
            return; // walk-through pieces do not block a unit spawn point
        if (isCableType(type))
        {
            // A cable may enter a crossing's free middle cell.
            if (occIdx >= 0 && isCrossingType(occ) && entry.underId == 0 && isCrossingCenter(occIdx, cx, cz))
                return;
            free = false;
            return;
        }
        if (isCrossingType(type))
        {
            // The middle cell may bridge one plain cable or another crossing's end; the ends must be free.
            const bool middle = cellIdx == 1;
            if (middle && occIdx >= 0 && entry.underId == 0 && isBridgeable(occIdx, cx, cz))
                return;
            free = false;
            return;
        }
        // A gun may stand on a road piece or a walkway deck (it rides underId).
        if (isGunType(type) && occIdx >= 0 && entry.underId == 0)
        {
            const Ref& o = m_frame[occIdx];
            if (o.type == EStructureType::CableConveyor || o.type == EStructureType::Bridge
                || (o.type == EStructureType::Walkway && o.walkDir < 0))
                return;
        }
        free = false;
    });
    return free;
}

// ---------------------------------------------------------------- the sandbox world's ground

float StructureSystem::groundHeightAt(float x, float z, float fallback, bool coarse) const
{
    if (!m_terrainGround)
        return 0.0f;
    // Ray from above, terrain layer only: trees, structures and capsules never count as ground.
    constexpr float c_rayTop = 6000.0f;
    const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(glm::vec3(x, c_rayTop, z),
        glm::vec3(0.0f, -2.0f * c_rayTop, 0.0f), PhysicsLayers::bit("Terrain"));
    if (hit.hit)
        return hit.point.y;
    // No collider here: the coarse height, for spawn heights only (never a building's ground).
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
    const bool flatPiece = isCableOrCrossing(type);
    outY = flatPiece ? center : low; // set before the refusals too: a red ghost still stands on the ground
    // Water over the ground refuses, except for the types that stand on water: there the surface is the ground.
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
    // Max ground step 0 = no slope limit.
    if (m_settings.maxGroundStep > 0.0f && high - low > m_settings.maxGroundStep * (flatPiece ? 2.0f : 1.0f))
        return EGroundFit::Steep;
    // Box from the lowest ground to the top, inset so a trunk touching the next cell does not count.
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
    // A unit or player on the cells blocks the placement: the structure would spawn inside it. Checked at aim and in
    // placeStructure. Walk-through types and the ship's rail never block; a gate ignores players.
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
    if (isCableType(type) || type == EStructureType::WatchPost) // cache the render-only arm children (updateArms)
    {
        static constexpr const char* cableArms[4] = { "ArmPX", "ArmNX", "ArmPZ", "ArmNZ" };
        static constexpr const char* railArms[4] = { "RailPX", "RailNX", "RailPZ", "RailNZ" };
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
        insertCells(m_frame.back());
    invalidateSnowSite(m_frame.back(), /*hide*/ false);
    markLinksDirty();
    m_carrierPassTimer = 0.0f; // walkers pass at once, so a new blueprint gets its stone without waiting
    if (!built) // blueprints only: a load or join replay spawns built structures silently
        GameSound::post(EGameSound::StructurePlaced, pos, isCableOrCrossing(type) ? 0.5f : 1.0f);
    return (int)m_frame.size() - 1;
}

void StructureSystem::invalidateSnowSite(const Ref& s, bool hide) const
{
    if (s.onShip || !s.entity)
        return;
    const glm::ivec2 ext = footprintExtent(s.type, s.entity->rot);
    const glm::vec2 half = glm::vec2(ext) * (0.5f * GridCellSize) + 1.0f;
    const glm::vec2 centre(s.entity->pos.x, s.entity->pos.z);
    Globals::rendererVK.invalidateSnowSite(centre - half, centre + half, hide);
}

// Bookkeeping without touching the world's root list. Shared by destroyStructureAt and onWorldRootRemoved.
void StructureSystem::removeStructureBookkeeping(size_t index)
{
    const Ref s = m_frame[index]; // owning copy: the entity stays alive through the bookkeeping
    const uint32 id = s.state->structureId;
    invalidateSnowSite(s, /*hide*/ true);
    GameSound::post(EGameSound::StructureCollapse, s.entity->pos, isCableOrCrossing(s.type) || s.state->blueprint ? 0.3f : 1.0f);
    if (s.rubbleVisual)
        Globals::world.removeRootEntity(s.rubbleVisual.get());
    if (s.walkPiece)
        Globals::world.removeRootEntity(s.walkPiece.get());
    if (s.walkLegs)
        Globals::world.removeRootEntity(s.walkLegs.get());
    clearWardPieces(s);
    eraseCells(s);
    markLinksDirty(); // the transport graph rebuilds before its next tick (it holds roster pointers)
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
    removeStructureBookkeeping(index); // deregister first: removeRootEntity's callback then no-ops
    Globals::world.removeRootEntity(entity);
}

// Roots removed outside the game's paths (editor delete, script destroy). Ours are already deregistered.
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
        return; // a built Base and the ship's rail cannot be demolished
    if (m_frame[index].state->team != team)
        return;
    Log::info(oc::string(structureTypeName(m_frame[index].type)) + " demolished");
    destroyStructureAt((size_t)index);
}

void StructureSystem::spawnBase(const glm::vec3& groundPos, uint8 team)
{
    // Snapped like every placement: an unsnapped Base sat half a cell off.
    const glm::vec3 pos = snapToGrid(EStructureType::Base, groundPos)
        + glm::vec3(0.0f, groundPos.y + spawnHeightOf(EStructureType::Base), 0.0f);
    const int index = spawnStructure(m_nextStructureId++, EStructureType::Base, pos,
        glm::quat(1.0f, 0.0f, 0.0f, 0.0f), team, /*built*/ true);
    if (index >= 0)
        stockBase(m_frame[index]);
}

// A Base that starts working: the starting stores and a full shield battery.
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
        return;
    if (baseFit(type, groundPos, team) != EBaseFit::Ok)
        return;
    // Orientation first: a crossing's footprint depends on it.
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
    // A cannon faces the given direction, quantized to eighths of a turn.
    if (isRotatedPlacement(type) && glm::abs(facing.x) + glm::abs(facing.z) > 1e-4f)
    {
        const float step = glm::quarter_pi<float>();
        const float yaw = glm::round(std::atan2(-facing.x, -facing.z) / step) * step;
        rot = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    }
    // Snap, then validate the cells here (the MP seam). A crossing goes through planCrossing, which may replace
    // own-medium cables under its ends.
    const glm::vec3 snappedGround = snapToGrid(type, groundPos);
    CrossingPlan crossing;
    if (isCrossingType(type))
        crossing = planCrossing(type, snappedGround, rot, team);
    else
        crossing.valid = cellsFree(type, snappedGround, rot);
    if (!crossing.valid || actorInFootprint(type, snappedGround))
        return; // silently refused: the overlap raced the ghost
    // Ground re-tested like the cells. With no collider here (a client far from the server's camera), the requester's
    // height stands.
    float groundY = 0.0f;
    if (isGunType(type) && cannonStandY(snappedGround, groundY))
    {
        // On a road piece or a walkway deck: stands on that.
    }
    else if (const EGroundFit fit = groundFit(type, snappedGround, rot, groundY); fit == EGroundFit::NoGround)
        groundY = groundPos.y;
    else if (fit != EGroundFit::Ok)
        return;
    const glm::vec3 pos = snappedGround + glm::vec3(0.0f, groundY + spawnHeightOf(type), 0.0f);
    // Own-medium segments under the crossing's ends give way; their networks re-derive.
    for (const uint32 id : crossing.replace)
        if (id != 0)
            if (const int idx = structureIndexById(id); idx >= 0)
                destroyStructureAt((size_t)idx);
    // The Base is always built at once; so is everything under "Free instant build".
    const int index = spawnStructure(m_nextStructureId++, type, pos, rot, team,
        /*built*/ m_settings.cheatInstantBuild || type == EStructureType::Base);
    if (index >= 0 && type == EStructureType::Base && !m_frame[index].state->blueprint)
        stockBase(m_frame[index]);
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
        // Shared cells are a crossing over a cable or over another crossing's end. The crossing is the primary occupant.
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
            if (entry.underId != 0)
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
    // The under-cable stands in when a crossing bridges the cell, so a crossing never unions with the cable below it.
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
            return;
        const CellEntry& entry = it->second;
        const int occIdx = structureIndexById(entry.id);
        if (occIdx < 0 || entry.underId != 0)
        {
            blocked = true; // a stale id, or a cell that already bridges something
            return;
        }
        if (cellIdx == 1)
        {
            blocked = !isBridgeable(occIdx, cx, cz);
            return;
        }
        // An end: only this crossing's own medium, of its own team, is replaced.
        if (cableMediumOf(m_frame[occIdx].type) == medium && m_frame[occIdx].state->team == team)
            plan.replace[replaceCount++] = entry.id;
        else
            blocked = true;
    });
    plan.valid = !blocked;
    return plan;
}
