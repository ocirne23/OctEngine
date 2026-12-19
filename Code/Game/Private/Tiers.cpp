module Game;

import Core;
import Core.glm;
import Core.Log;
import Core.Transform;
import Entity;
import Physics;
import :Structures;
import :Sound;

// THE UPGRADE TIERS (Docs/Context/Game/Tiers.md): the requests, the upgrade sites, the tier's look and collider.

void StructureSystem::queueUpgradeRequest(uint32 id, uint8 team, bool cancel)
{
    m_upgradeRequests.push_back({ id, team, cancel });
}

float StructureSystem::upgradeCost(const Ref& ref) const
{
    const int tier = ref.state->tier;
    if (tier >= MaxTier)
        return 0.0f;
    if (ref.type == EStructureType::Base)
        return glm::max(m_settings.beaconTierCost[tier], 0.0f);
    return glm::max(m_settings.costs[(int)ref.type], 0.0f) * glm::max(m_settings.tierCostMult[tier], 0.0f);
}

StructureSystem::EUpgradeFit StructureSystem::upgradeFit(int index, uint8 team) const
{
    const Ref& ref = m_frame[index];
    const GameStructureComponent& s = *ref.state;
    if (s.team != team)
        return EUpgradeFit::NotOwn;
    if (!isTierType(ref.type))
        return EUpgradeFit::NotTiered;
    if (s.tier >= MaxTier)
        return EUpgradeFit::MaxTier;
    if (s.blueprint)
        return EUpgradeFit::Blueprint;
    if (s.upgrading)
        return EUpgradeFit::Upgrading;
    // THE BEACON FIRST: a building reaches a tier only when its team's Beacon has it.
    if (ref.type != EStructureType::Base)
    {
        int beaconTier = -1;
        for (const Ref& r : m_frame)
            if (r.type == EStructureType::Base && r.state->team == team && !r.state->blueprint)
                beaconTier = glm::max(beaconTier, (int)r.state->tier);
        if (beaconTier < (int)s.tier + 1)
            return EUpgradeFit::NeedBeacon;
    }
    return EUpgradeFit::Ok;
}

const char* StructureSystem::upgradeFitReason(EUpgradeFit fit)
{
    switch (fit)
    {
    case EUpgradeFit::NotOwn:     return "not your building";
    case EUpgradeFit::NotTiered:  return "it has no tiers";
    case EUpgradeFit::MaxTier:    return "it is at tier 3";
    case EUpgradeFit::Blueprint:  return "build it first";
    case EUpgradeFit::Upgrading:  return "it is being upgraded";
    case EUpgradeFit::NeedBeacon: return "upgrade the Beacon to that tier first";
    default:                      return "";
    }
}

// ONE structure per request: cancel drops its upgrade site (the stone in it is lost), else it starts one where it fits.
void StructureSystem::applyUpgradeRequest(const UpgradeRequest& request)
{
    const int index = structureIndexById(request.id);
    if (index < 0 || m_frame[index].state->team != request.team)
        return;
    const Ref& ref = m_frame[index];
    GameStructureComponent& s = *ref.state;
    if (request.cancel)
    {
        if (!s.upgrading)
            return;
        s.upgrading = 0;
        s.upgradePaid = 0.0f;
        if (onStructurePlaced)
            onStructurePlaced(index); // GPl again: the site is gone
        return;
    }
    if (upgradeFit(index, request.team) != EUpgradeFit::Ok)
        return;
    s.upgrading = 1;
    s.upgradePaid = 0.0f;
    ref.rubbleUnsafe = true; // an enemy test before the first stone goes in (refreshRubbleSafety)
    if (upgradeCost(ref) <= 0.0f || m_settings.cheatInstantBuild) // a free upgrade, or "Free instant build": done at once
    {
        s.upgradePaid = upgradeCost(ref);
        payUpgrade(ref, 0.0f);
        return;
    }
    if (onStructurePlaced)
        onStructurePlaced(index);
}

float StructureSystem::payUpgrade(const Ref& s, float amount)
{
    GameStructureComponent& c = *s.state;
    const float cost = upgradeCost(s);
    const float take = glm::clamp(cost - c.upgradePaid, 0.0f, glm::max(amount, 0.0f));
    c.upgradePaid += take;
    if (c.upgradePaid < cost - 1e-3f)
        return take;
    // THE UPGRADE IS DONE.
    c.upgrading = 0;
    c.upgradePaid = 0.0f;
    setTier(s, (uint8)glm::min((int)c.tier + 1, MaxTier));
    Log::info(oc::format("{} upgraded to tier {}", structureTypeName(s.type), (int)c.tier + 1));
    GameSound::post(EGameSound::StructureBuilt, s.entity->pos, 1.0f);
    if (onStructureBuilt)
        onStructureBuilt(c.structureId); // GPl again, with the tier
    return take;
}

void StructureSystem::setTier(const Ref& s, uint8 tier)
{
    GameStructureComponent& c = *s.state;
    const float oldMax = c.healthMax;
    c.tier = (uint8)glm::min((int)tier, MaxTier);
    stampTuning(s);
    // The tier's extra health is whole (a damaged building keeps its damage).
    c.health = glm::clamp(c.health + glm::max(c.healthMax - oldMax, 0.0f), glm::min(c.health, 1.0f), c.healthMax);
    applyTierLook(s);
    buildTierBody(s);
    invalidateSnowSite(s, /*hide*/ false);
    markLinksDirty(); // the walkway decks and the ward tops are solved again
}

// THE LOOK: a prefab child named "Tier2" / "Tier3" shows from that tier on, one named "Tier1Only" / "Tier2Only" /
// "Tier3Only" at that tier only. Nothing shows on rubble (setRubble hides every child). A TOWER's turning `Head` rises with
// its tier's body.
void StructureSystem::applyTierLook(const Ref& s)
{
    const SceneComponent* scene = getComponent<SceneComponent>(s.entity);
    if (!scene)
        return;
    if (s.head && tierLookOf(s.type) == ETierLook::Tower)
        s.head->pos.y = s.headY + tierLift(s);
    const int tier = (int)s.state->tier + 1;
    for (const EntityPtr& child : scene->children)
    {
        const char* name = child->getName();
        if (!name || name[0] != 'T' || name[1] != 'i' || name[2] != 'e' || name[3] != 'r' || name[4] < '1' || name[4] > '3')
            continue;
        const int n = name[4] - '0';
        const bool only = name[5] == 'O' && name[6] == 'n' && name[7] == 'l' && name[8] == 'y' && name[9] == 0;
        if (!only && name[5] != 0)
            continue;
        child->setEnabled(!s.state->rubble && (only ? tier == n : tier >= n));
    }
}

// THE TIER'S LOOK STYLE (the prefabs' Tier groups follow it): a taller STOREY building (its own body per tier), a LINE block
// (the full cell: walls, gates, wards, the Watch post), PYLONS at the corners (a building with its crystal or its head on
// top: a storey would hide it), a TOWER whose whole upper body and top rise TierStep per tier (the Light tower, the
// Searchlight: over the same tier's walls), BANDS on a gun (it stands on a deck: no height), the Walkway's DECK (updateWalkway).
StructureSystem::ETierLook StructureSystem::tierLookOf(EStructureType t)
{
    switch (t)
    {
    case EStructureType::Wall: case EStructureType::Gate: case EStructureType::WatchPost:
    case EStructureType::WardResist: case EStructureType::WardAbsorb: case EStructureType::WardRetaliate:
        return ETierLook::Line;
    case EStructureType::Emitter: case EStructureType::Solar: case EStructureType::Bastion: case EStructureType::Barracks:
    case EStructureType::Constructor: case EStructureType::Base: case EStructureType::MedicStation:
    case EStructureType::Lens: case EStructureType::MageTower:
        return ETierLook::Pylons;
    case EStructureType::Turret: case EStructureType::Searchlight:
        return ETierLook::Tower;
    case EStructureType::Cannon: case EStructureType::Ballista:
        return ETierLook::Bands;
    case EStructureType::Walkway:
        return ETierLook::Deck;
    default:
        return ETierLook::Storey;
    }
}

bool StructureSystem::tierMarkAt(int index, float& outY, float& outHalf) const
{
    const Ref& r = m_frame[index];
    if (!isTierType(r.type) || !r.entity)
        return false;
    const glm::vec3 p = r.entity->pos;
    outHalf = (float)footprintCellsOf(r.type) * GridCellSize * 0.5f;
    if (r.type == EStructureType::Walkway) // the walk surface (a deck's or the stairs' middle)
    {
        const int cx = (int)std::floor(p.x / GridCellSize), cz = (int)std::floor(p.z / GridCellSize);
        if (!roadAt(cx, cz, outY))
            outY = p.y + r.walkLift - spawnHeightOf(r.type) + WalkwayDeckHeight;
        outY += 0.08f;
        outHalf -= 0.1f;
    }
    else if (isGunType(r.type)) // on its top: a gun covers its cell (and may stand on a deck)
    {
        outY = p.y + 1.15f;
        outHalf -= 0.35f;
    }
    else if (isLineType(r.type) || isTowerTopType(r.type)) // a wall's, a gate's, a ward's or the Watch post's top
    {
        outY = p.y + typeTopOffset(r.type) + tierLift(r) + 0.05f;
        outHalf -= 0.05f;
    }
    else // a building: on the ground, just outside its footprint
    {
        outY = p.y - spawnHeightOf(r.type) + 0.2f;
        outHalf += 0.15f;
    }
    return true;
}

float StructureSystem::typeTopOffset(EStructureType t)
{
    // A tower (a ward, the Watch post) is walked on: its top is the post height (wardTopY), not its box's.
    return isTowerTopType(t) ? 0.25f + (spawnHeightOf(EStructureType::Walkway) - WalkwayDeckHeight) : spawnHeightOf(t);
}

// THE TIER'S COLLIDER: a static box on the type's own top, TierStep per tier - a storey, a line block or a tower's taller upper
// body (tierLookOf; a tower's is slimmer: 0.6 of the footprint). Pylons and bands have none; the Walkway's taller deck is its
// deck piece (updateWalkway). Built, landed and not rubble only.
void StructureSystem::buildTierBody(const Ref& s)
{
    s.tierBody.reset();
    const GameStructureComponent& c = *s.state;
    const ETierLook look = tierLookOf(s.type);
    if (c.tier == 0 || c.rubble || !s.entity || !isTierType(s.type)
        || (look != ETierLook::Storey && look != ETierLook::Line && look != ETierLook::Tower) || (s.onShip && !m_shipJoined))
        return;
    const float share = look == ETierLook::Line ? 1.0f : look == ETierLook::Tower ? 0.6f : 0.95f;
    const float half = (float)footprintCellsOf(s.type) * GridCellSize * 0.5f * share;
    const float lift = tierLift(s);
    PhysicsShape shape;
    shape.type = EPhysicsShapeType::Box;
    shape.halfExtents = glm::vec3(half, lift * 0.5f, half);
    shape.offset = glm::vec3(0.0f, typeTopOffset(s.type) + lift * 0.5f, 0.0f);
    shape.friction = 0.9f;
    shape.contactEvents = true; // shots that hit it
    if (s.type == EStructureType::Gate) // as gate.pre: the players walk through it
    {
        shape.categoryBits = PhysicsLayers::bit("Gate");
        shape.maskBits = PhysicsLayers::bit("Default") | PhysicsLayers::bit("Projectile");
    }
    PhysicsBodyDesc desc;
    desc.type = EPhysicsBodyType::Static;
    desc.transform = Transform(s.entity->pos, 1.0f, s.entity->rot);
    desc.userData = s.entity;
    s.tierBody = oc::make_shared<PhysicsBody>(Globals::physics.createBody(desc, oc::span<const PhysicsShape>(&shape, 1)));
}
