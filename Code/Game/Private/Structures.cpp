module Game;

import Core;
import Core.glm;
import Core.Log;
import Core.Time;
import Settings;
import Settings.Tweaks;
import Core.Transform;
import Entity;
import Force;
import RendererVK;
import :Structures;

// See Structures.ixx: structures are entities; identity and the float stores live on their
// GameStructureComponent. Resources move between them over the CABLE TRANSPORT networks this
// system owns (Transport.cpp: integer cells per segment, a fixed-rate job). THIS file is the core:
// the per-type tables, the hover card, the tweaks, the per-frame tuning re-stamp, the nodes, the
// request queues and the two tick entry points (authority / mirror) that sequence the topic units
// (placement, network, economy, sync - see the list at the end of Structures.ixx).

// The PLAYER-FACING names are the setting's (Docs/GDD.md): light, wood and stone for energy, fuel and minerals. The
// code, the tweaks and the save keys keep the old words.
static constexpr const char* structureNames[] = { "Lantern", "Hearth", "Lumberyard",
    "Crystal store", "Woodshed", "Mirror", "Stoneworks", "Great lantern", "Barracks",
    "Wall", "Light tower", "Storehouse", "Builder's hut", "Beacon",
    "Light conduit", "Wood track", "Road", "Conduit crossing", "Wood crossing", "Road crossing",
    "House", "Healer's hut", "Quarry", "Bridge", "Gate", "Lens", "Searchlight", "Walkway", "Armory", "Mage tower",
    "Ship rail", "Cannon", "Ammo works", "Ammo store", "Resist ward", "Absorb ward", "Retaliate ward", "Watch post", "Ballista",
    "Farm", "Field", "Mine", "Timber" };
// Spawn height = each prefab's box HALF height, so every shape sits flush (see the prefabs).
static constexpr float structureSpawnHeights[] = { 1.0f, 2.0f, 2.0f, 2.0f, 2.0f, 0.5f, 2.0f,
    2.0f, 3.0f, 1.5f, 2.0f, 3.0f, 1.75f, 3.0f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, // (the Builder's hut: a 3.5 m pylon)
    0.25f, 1.5f, 1.0f, 2.0f, 0.25f, 1.5f, 1.5f, 2.0f, // (the Wall and the Gate: 3 m tall)
    StructureSystem::WalkwayDeckHeight + 0.1f,          // the Walkway: its origin is 0.1 over the deck, like the Bridge's
    2.0f,                                               // the Armory
    2.0f,                                               // the Mage tower
    0.5f,                                               // the Ship rail (1 m over the deck)
    1.1f,                                               // the Cannon (on the ground, a road piece, a walkway deck or a ship rail)
    1.5f,                                               // the Ammo works
    0.75f,                                              // the Ammo store
    1.75f, 1.75f, 1.75f,                                // the three wards (the tower block's top at 2 m: a deck's height)
    3.75f,                                              // the Watch post (a tower block twice a ward's height: its top at 4 m)
    1.1f,                                               // the Ballista (like the Cannon)
    2.0f,                                               // the Farm
    0.05f, 0.05f, 0.05f };                              // the three area tiles (a flat tile just over the ground)
static_assert(oc::size(structureNames) == (size_t)EStructureType::Count);
static_assert(oc::size(structureSpawnHeights) == (size_t)EStructureType::Count);

const char* structureTypeName(EStructureType type)
{
    return structureNames[(int)type];
}

float StructureSystem::spawnHeightOf(EStructureType type)
{
    return structureSpawnHeights[(int)type]; // = the prefab box's HALF height (it sits flush)
}

// The build hotbar's HOVER CARD: one sentence, then this type's exact per-second flows (and what it
// banks or does), one per line. Every number comes straight off the live tweaks, so a retuned
// economy retunes the card - nothing here is a hand-written constant.
oc::string StructureSystem::describeType(EStructureType type) const
{
    // Every metric line is "<sign> <value> <unit>[ <note>]", so the card scans as one column:
    //   -  an input (a per-second draw, or the one-off build cost)
    //   +  an output (a per-second yield)
    //   =  a capacity it banks
    // Anything else (reach, damage, a rule of thumb) is a plain grey line.
    oc::string desc, flows;
    const auto line = [&](oc::string text) { if (!flows.empty()) flows += '\n'; flows += oc::move(text); };
    const auto in = [&](float rate, const char* what, const char* note = "") {
        if (rate > 0.0f) line(oc::format("- {:g} {}/s{}", rate, what, note)); };
    const auto out_ = [&](float rate, const char* what, const char* note = "") {
        if (rate > 0.0f) line(oc::format("+ {:g} {}/s{}", rate, what, note)); };
    const auto banks = [&](float amount, const char* what) {
        line(oc::format("= {:g} {}", amount, what)); };
    // ONE word for every kind of reach - a bubble's, a beam's, a heal radius, a build range -
    // so the cards never make a player wonder whether "Reach" and "Radius" mean different things.
    const auto range = [&](float metres) { line(oc::format("Range {:g} m", metres)); };
    const GameStructureParams& p = Globals::settings.game.structureParams;

    switch (type)
    {
    case EStructureType::Emitter:
    case EStructureType::Bastion:
        desc = "A lantern bubble of hardened light. Demons inside it are solid and burn, and they drain it.";
        line("Sleeps by day: faint, and it uses no light until dark or until a demon is on it");
        in(emitterDrawOf(type), "light");
        in(m_settings.emitterPressureDraw, "light", " more at full pressure");
        range(emitterReachOf(type));
        break;
    case EStructureType::Generator:
        desc = "Burns wood into light, day and night, for the nearest Crystal store or the Beacon in reach.";
        line(oc::format("Needs {} workers", m_settings.workersGenerator));
        in(m_settings.fuelBurnRate, "wood");
        out_(m_settings.genEnergyPerSec, "light");
        break;
    case EStructureType::Solar:
        desc = "Catches sunlight and sends it on a beam to the nearest Crystal store or the Beacon. The beam needs a clear line. Gives nothing at night.";
        out_(m_settings.solarEnergyPerSec, "light", " in full daylight");
        range(m_settings.mirrorBeamRange);
        break;
    case EStructureType::Lumberyard:
    case EStructureType::Quarry:
    case EStructureType::Farm:
    {
        const EAreaKind kind = harvestAreaOf(type);
        static constexpr const char* c_desc[AreaKindCount] = {
            "Its workers walk to the FIELD tiles around it, work there and carry food back. Paint fields on open ground (the Areas page). Needs no light.",
            "Its workers walk to the MINE tiles around it, break rock there and carry stone back. Paint mines next to rocks (the Areas page). Needs no light.",
            "Its workers walk to the TIMBER tiles around it, fell wood there and carry it back. Paint timber next to trees (the Areas page). Needs no light." };
        static constexpr const char* c_good[AreaKindCount] = { "food", "stone", "wood" };
        desc = c_desc[(int)kind];
        line(oc::format("Needs {} workers; each works one tile at a time", m_settings.workersHarvest));
        line(oc::format("+ {:g} {} a trip, {:g} s of work", m_settings.gatherLoad[(int)kind], c_good[(int)kind], m_settings.gatherTime));
        line(oc::format("Holds {:g}; a full store leaves in a cart to a storage on its road", m_settings.harvestBuffer));
        if (kind == EAreaKind::Field)
            line(oc::format("A field is seeded ({:g} s of work), then grows for {:g} s", m_settings.seedTime, m_settings.areaRegrow[(int)kind]));
        else
            line(oc::format("A tile regrows for {:g} s after each trip", m_settings.areaRegrow[(int)kind]));
        range(m_settings.gatherRange);
        break;
    }
    case EStructureType::AreaField:
        desc = "An area of open ground for the Farms' workers. Hold and drag a box: every tile of it that can be a field is painted. Free, never attacked; a building placed on it replaces it.";
        line(oc::format("At least {:g} m from trees and rocks", m_settings.areaReach[0]));
        break;
    case EStructureType::AreaMine:
        desc = "An area of rock for the Quarries' workers. Hold and drag a box: every tile of it next to a rock is painted. Free, never attacked; a building placed on it replaces it.";
        line(oc::format("Within {:g} m of a rock", m_settings.areaReach[1]));
        break;
    case EStructureType::AreaTimber:
        desc = "An area of trees for the Lumberyards' workers. Hold and drag a box: every tile of it next to a tree is painted. Free, never attacked; a building placed on it replaces it.";
        line(oc::format("Within {:g} m of a tree", m_settings.areaReach[2]));
        break;
    case EStructureType::Base:
        desc = "The heart of the base, and its light at night. You place ONE: it is free and built at once, and you can build nothing before it. You build, and paint areas, only inside its circle - the ghost lists the trees and rocks in it. It holds stone, food and light, houses workers and makes a little stone.";
        line(oc::format("+ {} workers", m_settings.baseWorkers));
        out_(m_settings.baseIncome, "stone");
        banks(m_settings.mineralBaseCapacity, "stone");
        banks(m_settings.baseEnergyCapacity, "light");
        range(m_settings.baseBuildRadius);
        break;
    case EStructureType::Fabricator:
        desc = "Makes cut stone with wood, where no rock is near. Needs no light.";
        line(oc::format("Needs {} workers", m_settings.workersFabricator));
        in(m_settings.fabricatorFuelPerSec, "wood");
        out_(m_settings.fabricatorMineralsPerSec, "stone");
        break;
    case EStructureType::Constructor:
        desc = "Builds and repairs nearby structures from its stone stock. Needs no light.";
        line(oc::format("Needs {} workers", m_settings.workersConstructor));
        in(m_settings.constructorBuildRate, "stone", " while building");
        line(oc::format("Repairs at most {:g} health/s", m_settings.constructorRepairRate));
        range(m_settings.constructorRange);
        break;
    case EStructureType::Battery:
        desc = "Holds the day's light for the night, and feeds every light building in its reach that it has a clear line to. Two stores in range share their light.";
        banks(m_settings.batteryCapacity, "light");
        range(m_settings.lightHubReach);
        break;
    case EStructureType::Lens:
        desc = "Passes light on. It shares light with the crystal store, the Beacon or the next lens near it, and the mirrors, hearths and stores around it link to it: a line of lenses carries light over a distance, both ways. Each beam needs a clear line.";
        banks(m_settings.lensBuffer, "light on its way");
        range(m_settings.lensRange);
        break;
    case EStructureType::FuelTank:
        desc = "Holds the wood the lumberyards send in.";
        banks(m_settings.fuelTankCapacity, "wood");
        break;
    case EStructureType::MineralSilo:
        desc = "Holds every good the carriers bring: stone, wood and food. Only storehouses and the Beacon hold stone you can BUILD with.";
        banks(m_settings.mineralSiloCapacity, "stone");
        banks(m_settings.fuelTankCapacity, "wood");
        banks(m_settings.foodCapacity, "food");
        break;
    case EStructureType::Barracks:
        desc = "Trains units, and they follow you. A unit costs FOOD: the carriers bring it by road from a storehouse, and its food store IS the build bar. Aim at it and click to select it, then the number keys pick the unit it trains.";
        line(oc::format("Population {} (+{} per linked house)", m_settings.barracksPopulation, m_settings.housePopulation));
        break;
    case EStructureType::House:
        desc = "Homes for workers: production runs on them, and the free ones carry goods on the road (the house must touch a road). It also raises the population cap of the nearest barracks.";
        line(oc::format("+ {} workers with food, 1 with none", m_settings.houseWorkers));
        line(oc::format("Eats {:g} food a minute, holds {:g} (by road from a storehouse)", m_settings.houseFoodPerMin, m_settings.houseFood));
        line(oc::format("+ {} barracks population", m_settings.housePopulation));
        range(m_settings.houseLinkRadius); // how far it reaches for that barracks
        break;
    case EStructureType::Turret:
        desc = "Strikes the nearest SOLID demon with light: only a demon inside a lantern bubble. Never misses.";
        in(p.turretShotEnergy / glm::max(p.turretFireInterval, 1e-3f), "light");
        banks(p.turretShotEnergy, "light per shot");
        line(oc::format("{:g} damage every {:g} s", p.turretDamage, p.turretFireInterval));
        range(p.turretRange);
        break;
    case EStructureType::Searchlight:
        desc = "Turns a cone of light on the nearest demon. Every demon in the cone is solid, as in a lantern field, and burns. It is dark while no demon is in range.";
        in(p.searchlightEnergyPerSec, "light", " while it shines");
        line(oc::format("{:g} damage/s to each demon in the cone", p.searchlightDps));
        line(oc::format("Cone {:g} degrees wide", p.searchlightHalfAngleDeg * 2.0f));
        range(p.searchlightRange);
        break;
    case EStructureType::MedicStation:
        desc = "Heals own units and players standing in its radius.";
        line(oc::format("Uses light only while it heals: a full heal costs {:g}x the unit's light cost",
            Globals::settings.game.structureParams.medicHealCost));
        out_(medicHealRate(), "health", " and staff light, per body");
        range(medicHealRadius());
        break;
    case EStructureType::Wall:
        desc = "Cut stone. It stops solid demons: they chew through it instead of walking around. Needs no light.";
        break;
    case EStructureType::Gate:
        desc = "A wall that you walk through. It stops solid demons like a wall, and it stands in water too: across a river it reaches from the bed to a wall's height over the surface. Needs no light.";
        line("Place it: hold and drag a line.");
        break;
    case EStructureType::Bridge:
        desc = "A road on a deck, over a river, a lake or the sea: it lies just over the water surface, on piers down to the bed. It joins the road, and the workers walk it. A road painted over water becomes a bridge by itself.";
        line("Paint it: hold and drag.");
        break;
    case EStructureType::Walkway:
        desc = oc::format("A road on a scaffold, {:g} m over the ground: stand on it behind a wall and see over the wall. Next to a road it is a flight of stairs down to the ground. It joins the road, and the workers walk it. Nothing passes under it. It stands in water too, on piers down to the bed.", WalkwayDeckHeight);
        line("Paint it: hold and drag.");
        break;
    case EStructureType::Armory:
        desc = "Bows for the workers. While a demon is in its range, free workers come by road, take a bow and stand guard on the walkways (or on the road) nearest to the demons. They go back to work when the demons are gone. It must touch a road.";
        line(oc::format("Up to {} guards", m_settings.armoryGuards));
        line(oc::format("A guard: {:g} damage every {:g} s, {:g} m", m_settings.guardDamage, m_settings.guardInterval, m_settings.guardRange));
        line(oc::format("Guards stand within {:g} m of it", m_settings.armoryPostRange));
        range(m_settings.armoryRange);
        break;
    case EStructureType::MageTower:
        desc = "Staffs for the workers. While a demon is in its range, free workers come by road, take a staff and stand on the walkways (or on the road) nearest to the demons. Each lobs fireballs at the nearest demon, over the walls: a fireball burns every demon near where it lands, a shadow too. They go back to work when the demons are gone. It must touch a road.";
        line(oc::format("Up to {} mages", m_settings.mageCount));
        line(oc::format("A mage: a fireball every {:g} s, {:g} m", m_settings.mageFireInterval, m_settings.mageRange));
        line(oc::format("Mages stand within {:g} m of it", m_settings.armoryPostRange));
        range(m_settings.armoryRange);
        break;
    case EStructureType::ShipRail:
        desc = "The ship's wall. While the ship is landed demons can break it; repair it like any building.";
        break;
    case EStructureType::Cannon:
        desc = "Lobs a shell of light over walls at the demons in front of it: the blast hurts every demon near the hit. One munition a shot - the workers bring them. Place it on a walkway behind a wall, or on a road; R turns it. Demons and units walk through it.";
        line(oc::format("Fires in a {:g} degree arc, every {:g} s", m_settings.cannonArcDeg, m_settings.cannonFireInterval));
        banks(m_settings.cannonAmmoCapacity, "munitions");
        range(m_settings.cannonRange);
        break;
    case EStructureType::Ballista:
        desc = "Shoots a fast bolt of light at the nearest demon in front of it, a shadow too: the bolt goes through every demon in its line, over your own walls. One munition a bolt - the workers bring them and man it. Place it on a walkway behind a wall, or on a road; R turns it. Demons and units walk through it.";
        line(oc::format("Fires in a {:g} degree arc, every {:g} s", m_settings.ballistaArcDeg, m_settings.ballistaFireInterval));
        banks(m_settings.ballistaAmmoCapacity, "munitions");
        range(m_settings.ballistaRange);
        break;
    case EStructureType::WatchPost:
        desc = "A stone tower for the guards and mages: they take it as a post first, and from it they reach farther. Place it next to a road, a walkway or a ward: they climb up from there. It is no road - the workers do not walk through it.";
        line(oc::format("Guards and mages on it: x{:g} range", m_settings.watchPostRangeMult));
        break;
    case EStructureType::AmmoWorks:
        desc = "Packs stone and light into munitions: light charges for the cannons. The workers bring the stone and take the munitions away. It needs a light store in reach and a road.";
        line(oc::format("Needs {} workers", m_settings.workersAmmo));
        in(m_settings.ammoRate * m_settings.ammoStonePer, "stone");
        in(m_settings.ammoRate * m_settings.ammoLightPer, "light");
        out_(m_settings.ammoRate, "munitions");
        break;
    case EStructureType::AmmoStore:
        desc = "Holds munitions for the cannons around it. It explodes when it is destroyed with munitions inside: keep it away from the wall.";
        banks(m_settings.ammoStoreCapacity, "munitions");
        line(oc::format("Blast: up to {:g} damage within {:g} m", m_settings.ammoBlastDamage, m_settings.ammoBlastRadius));
        break;
    case EStructureType::WardResist:
    case EStructureType::WardAbsorb:
    case EStructureType::WardRetaliate:
    {
        if (type == EStructureType::WardResist)
        {
            desc = "Place it against a wall: a barrier of light around the wall takes a share off every hit on it.";
            line(oc::format("{:g} % less damage", m_settings.wardResist * 100.0f));
            line(oc::format("- {:g} light per damage it takes off", m_settings.wardResistCost));
        }
        else if (type == EStructureType::WardAbsorb)
        {
            desc = "Place it against a wall: each wall segment gets a shield of light that takes the hits before the wall does, and grows back.";
            line(oc::format("A shield of {:g} health per segment", m_settings.wardAbsorbShield));
            line(oc::format("+ {:g} health/s per segment, {:g} s after the last hit", m_settings.wardAbsorbRegen,
                            m_settings.wardAbsorbDelay));
            line(oc::format("- {:g} light per health of shield", m_settings.wardAbsorbCost));
        }
        else
        {
            desc = "Place it against a wall: spikes of light on the wall send a share of every bite back to the demon that bites.";
            line(oc::format("{:g} % of each bite back", m_settings.wardRetaliate * 100.0f));
            line(oc::format("- {:g} light per damage sent back", m_settings.wardRetaliateCost));
        }
        line(oc::format("Up to {} connected wall segments", m_settings.wardWalls));
        banks(m_settings.wardCapacity, "light");
        line(oc::format("Refills at most {:g} light/s", m_settings.wardIntake));
        line(oc::format("When empty, off until {:g} % full", m_settings.wardRestart * 100.0f));
        break;
    }
    case EStructureType::CablePower:
    case EStructureType::CablePipe:
    case EStructureType::CableConveyor:
    {
        static constexpr const char* c_what[3] = { "light", "wood", "stone" };
        const int medium = cableMediumOf(type);
        if (medium != 0 && m_settings.carriers)
        {
            desc = "Free workers walk it with wood and stone, from the building that makes them to the nearest one that takes them. They come from houses on the road.";
            line(oc::format("A worker takes {:g} goods at {:g} m/s", m_settings.carrierLoad, m_settings.carrierSpeed));
        }
        else
        {
            desc = oc::format("Carries {} between the buildings its run touches.", c_what[medium]);
            out_(m_settings.cableThroughput[medium], c_what[medium], " per link");
        }
        line("Paint it: hold and drag. Crossings place themselves.");
        break;
    }
    case EStructureType::CrossingPower:
    case EStructureType::CrossingPipe:
    case EStructureType::CrossingConveyor:
    {
        static constexpr const char* c_what[3] = { "light", "wood", "stone" };
        desc = oc::format("Bridges {} over a line of another kind.", c_what[crossingMediumOf(type)]);
        line("Placed automatically by a paint stroke.");
        break;
    }
    default:
        break;
    }
    // Assembled last: the sentence, then the COST right under it (an input like any other), then
    // the flows.
    oc::string out = oc::move(desc);
    if (const float cost = mineralCost(type); cost > 0.0f && isPlaceableType(type))
    {
        if (!out.empty())
            out += '\n';
        out += oc::format("- {:g} stone to build", cost);
    }
    if (!flows.empty())
    {
        if (!out.empty())
            out += '\n';
        out += flows;
    }
    return out;
}

void StructureSystem::collectShieldBubbles(oc::vector<glm::vec4>& out, uint32 maxCount) const
{
    oc::small_vector<uint32, 32> seenGroups; // a merge group's sphere is the same for every member
    for (const Ref& ref : m_frame)
    {
        if (out.size() >= maxCount)
            break;
        if (!hasShieldEmitter(ref.type))
            continue;
        const ForceComponent* fc = getComponent<ForceComponent>(ref.entity);
        if (!fc)
            continue;
        glm::vec3 center;
        float radius;
        uint32 group = 0;
        if (!fc->emitter.getBubbleBounds(center, radius, &group))
            continue;
        if (group != 0)
        {
            if (oc::find(seenGroups.begin(), seenGroups.end(), group) != seenGroups.end())
                continue;
            seenGroups.push_back(group);
        }
        out.push_back(glm::vec4(center, radius));
    }
}

glm::vec3 StructureSystem::structureLabelAnchor(int index) const
{
    return m_frame[index].entity->pos
        + glm::vec3(0.0f, structureSpawnHeights[(int)m_frame[index].type] + 0.7f, 0.0f);
}

glm::vec2 StructureSystem::structureFacing(int index) const
{
    // Crossings carry an authored facing (join replay + save); it decides which cells their 1x3 footprint covers,
    // so it MUST survive the wire or client derivation diverges.
    // A rotated placement (the Cannon) too: its placed facing, without the gun's turn.
    if (!isCrossingType(m_frame[index].type) && !isRotatedPlacement(m_frame[index].type))
        return glm::vec2(0.0f);
    const glm::vec3 forward = cannonFacingRot(m_frame[index]) * glm::vec3(0.0f, 0.0f, -1.0f);
    return glm::vec2(forward.x, forward.z);
}

// (Declared in Structures.ixx - shared by every Game implementation unit.)
float emitterShellAlpha(float charge, uint32 id, float warnCharge)
{
    if (warnCharge <= 0.0f || charge >= warnCharge)
        return 1.0f;
    const float low = 1.0f - glm::clamp(charge / warnCharge, 0.0f, 1.0f); // 0 at the warning level, 1 at empty
    const float t = (float)Globals::time.getElapsedSec() * glm::mix(4.0f, 14.0f, low) + (float)(id % 64u);
    // Two sines of unrelated rates: an uneven lantern flicker, not a regular blink.
    const float flicker = 0.5f + 0.25f * std::sin(t) + 0.25f * std::sin(t * 2.7f + 1.3f);
    return 1.0f - low * 0.75f * flicker;
}

uint32 packColor(const glm::vec3& c)
{
    const glm::vec3 s = glm::clamp(c, 0.0f, 1.0f) * 255.0f;
    return (uint32)s.x | ((uint32)s.y << 8) | ((uint32)s.z << 16) | 0xFF000000u;
}

void drawCircle(const glm::vec3& center, float radius, uint32 color, int segments)
{
    glm::vec3 prev = center + glm::vec3(radius, 0.0f, 0.0f);
    for (int i = 1; i <= segments; ++i)
    {
        const float a = float(i) / segments * glm::two_pi<float>();
        const glm::vec3 p = center + glm::vec3(std::cos(a) * radius, 0.0f, std::sin(a) * radius);
        Globals::rendererVK.addDebugLine(prev, p, color);
        prev = p;
    }
}

StructureSystem::StructureSystem()
{
    // The transport tick: rates/capacities re-stamp at the next network rebuild.
    Tweak::onChange(m_settings.transportTickHz, this, [this] { markLinksDirty(); });
    Tweak::onChange(m_settings.transportSubsteps, this, [this] { markLinksDirty(); });
    Tweak::onChange(m_settings.transportSpread, this, [this] { markLinksDirty(); });
}

StructureSystem::~StructureSystem()
{
    Tweak::removeListeners(this);
}

// ---------------------------------------------------------------- frame view

void StructureSystem::refresh()
{
    ProfileScope scope("Structures refresh", EProfileCategory::Game);
    // The roster is maintained at the spawn/remove seams (no world query - type, yield and id index
    // were recorded at spawnStructure); only the live tuning re-stamps per frame so tweaks apply.
    linkHouses(); // house counts feed the barracks' population cap stamped below
    for (const Ref& s : m_frame)
        stampTuning(s);
}

void StructureSystem::linkHouses()
{
    for (const Ref& s : m_frame)
        if (isBarracksType(s.type))
            s.state->barracks.houses = 0;
    const float radiusSq = m_settings.houseLinkRadius * m_settings.houseLinkRadius;
    for (Ref& h : m_frame)
    {
        if (h.type != EStructureType::House)
            continue;
        h.linkedId = 0;
        if (h.state->blueprint)
            continue; // a ghost house feeds nothing
        const glm::vec2 hp(h.entity->pos.x, h.entity->pos.z);
        float bestSq = radiusSq;
        const Ref* best = nullptr;
        for (const Ref& b : m_frame)
        {
            if (!isBarracksType(b.type) || b.state->blueprint || b.state->team != h.state->team)
                continue;
            const glm::vec2 d = glm::vec2(b.entity->pos.x, b.entity->pos.z) - hp;
            const float distSq = glm::dot(d, d);
            if (distSq <= bestSq)
            {
                bestSq = distSq;
                best = &b;
            }
        }
        if (!best)
            continue;
        h.linkedId = best->state->structureId;
        best->state->barracks.houses = (uint8)glm::min((int)best->state->barracks.houses + 1, 255);
    }
}

void StructureSystem::stampTuning(const Ref& s)
{
    GameStructureComponent& c = *s.state;
    c.healthMax = healthMaxOf(s.type);
    c.capacity[0] = energyCapacityOf(s.type);
    c.capacity[1] = fuelCapacityOf(s.type);
    c.capacity[2] = mineralCapacityOf(s.type);
    c.capacity[GoodMunitions] = munitionCapacityOf(s.type);
    c.capacity[GoodFood] = foodCapacityOf(s.type);
    // A BARRACKS' FOOD capacity is its selected unit's cost (the build bar: the carriers fill it, a full one is a unit) -
    // resolved HERE, before the store clamp below. It holds no light.
    if (isBarracksType(s.type))
    {
        if (!isBarracksUnitType(c.barracks.unitType))
            c.barracks.unitType = 0;
        c.barracks.spawnCost = m_settings.spawnEnergy[c.barracks.unitType];
        c.capacity[GoodFood] = glm::max(c.barracks.spawnCost, 1.0f);
    }
    // A TURRET's energy capacity is ONE SHOT - the same rule, so its store reads as a RELOAD bar
    // and a full one fires. Resolved here for the same reason: before the store clamp.
    else if (s.type == EStructureType::Turret)
        c.capacity[0] = glm::max(Globals::settings.game.structureParams.turretShotEnergy, 0.01f);
    for (int m = 0; m < GameStructureComponent::NumStores; ++m)
        c.store[m] = glm::min(c.store[m], c.capacity[m]);
    // (Cables hold NO stores - capacity 0 everywhere: they are transport nodes, never endpoints.
    // Roles - producer / consumer / storage per medium - and the METERED intakes of the barracks
    // and turret are resolved by the transport's inject, see transportInject.)
    // The union's machine variant (barracks spawn / turret fire logic runs per-entity in the
    // component update; the selected unit type's prices + the population cap are stamped here so
    // the tweaks and the house links stay live). The barracks' FOOD CAPACITY is the selected
    // unit's cost: the carriers fill the store and it reads as the BUILD BAR, full = spawn.
    // Switching the type re-clamps the store to the new cost. A TURRET's light store works the
    // same way, its capacity being one shot (see the block above).
    if (isBarracksType(s.type))
    {
        c.machineKind = GameStructureComponent::EMachineKind::Barracks;
        // (unitType/spawnCost/capacity[GoodFood] were resolved above, ahead of the store clamp)
        c.barracks.spawnPop = (uint8)glm::clamp(m_settings.unitPopulation[c.barracks.unitType], 0, 255);
        c.barracks.popCap = m_settings.barracksPopulation + (int)c.barracks.houses * m_settings.housePopulation;
    }
    else
        c.machineKind = s.type == EStructureType::Turret ? GameStructureComponent::EMachineKind::Turret
                      : s.type == EStructureType::MedicStation ? GameStructureComponent::EMachineKind::Medic
                      : s.type == EStructureType::Searchlight ? GameStructureComponent::EMachineKind::Searchlight
                      : GameStructureComponent::EMachineKind::None;
}

void StructureSystem::clear()
{
    // Teardown: silent (no GRm hooks). Deregister the whole roster FIRST - removeRootEntity's
    // onWorldRootRemoved callback then no-ops instead of mutating m_frame under the loop.
    oc::vector<Ref> roster = oc::move(m_frame);
    m_frame.clear();
    m_byId.clear();
    joinTransport(); // the job holds component pointers: joined before any entity dies
    // The snow site map: ONE rectangle over every footprint (no cap stays over a removed roof; the texels trace again).
    glm::vec2 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    for (const Ref& s : roster)
    {
        if (s.onShip || !s.entity)
            continue; // the ship's structures are movers: not in the map
        const glm::vec2 half = glm::vec2(footprintExtent(s.type, s.entity->rot)) * (0.5f * GridCellSize) + 1.0f;
        const glm::vec2 centre(s.entity->pos.x, s.entity->pos.z);
        lo = glm::min(lo, centre - half);
        hi = glm::max(hi, centre + half);
    }
    if (lo.x <= hi.x)
        Globals::rendererVK.invalidateSnowSite(lo, hi, /*hide*/ true);
    for (const Ref& s : roster)
    {
        Globals::world.removeRootEntity(s.entity);
        if (s.rubbleVisual)
            Globals::world.removeRootEntity(s.rubbleVisual.get());
        if (s.walkPiece)
            Globals::world.removeRootEntity(s.walkPiece.get());
        if (s.walkLegs)
            Globals::world.removeRootEntity(s.walkLegs.get());
        clearWardPieces(s);
    }
    for (const Walker& walker : m_walkers)
        if (walker.entity)
            Globals::world.removeRootEntity(walker.entity.get());
    m_walkers.clear();
    clearAreas(/*notify*/ false);
    m_areaRequests.clear();
    for (Node& n : m_nodes)
        if (n.entity)
            Globals::world.removeRootEntity(n.entity.get());
    m_nodes.clear();
    m_requests.clear();
    m_demolishRequests.clear();
    m_routeRequests.clear();
    m_cells.clear();
    clearGangways();
    joinTransport();
    m_net = TransportNet{};
    m_savedFills.clear();
    m_terrainBlocked.clear();
    markLinksDirty();
}

// ---------------------------------------------------------------- nodes + world

void StructureSystem::spawnNode(float x, float z, ENodeType type, float groundY)
{
    Node node;
    node.type = type;
    node.pos = glm::vec3(x, groundY + c_nodeHeight, z);
    node.entity = Globals::world.spawnAssetFile(
        type == ENodeType::Mineral ? "Entities/Game/mineralNode.pre" : "Entities/Game/fuelNode.pre",
        Transform(node.pos), true);
    if (!node.entity)
        return;
    node.entity->setName(type == ENodeType::Mineral ? "MineralNode" : "FuelNode");
    Globals::world.addRootEntity(node.entity);
    m_nodes.push_back(oc::move(node));
}

void StructureSystem::clearNodes()
{
    // Map regeneration only (a new seed re-places the whole set).
    for (Node& n : m_nodes)
        if (n.entity)
            Globals::world.removeRootEntity(n.entity.get());
    m_nodes.clear();
}

int StructureSystem::findConnectableNear(const glm::vec3& pos, float maxDist) const
{
    int best = -1;
    float bestDistSq = maxDist * maxDist;
    for (int i = 0; i < (int)m_frame.size(); ++i)
    {
        const glm::vec3 p = m_frame[i].entity->pos;
        const glm::vec2 d = glm::vec2(p.x, p.z) - glm::vec2(pos.x, pos.z);
        if (glm::dot(d, d) <= bestDistSq)
        {
            bestDistSq = glm::dot(d, d);
            best = i;
        }
    }
    return best;
}

// ---------------------------------------------------------------- requests

void StructureSystem::queuePlaceRequest(EStructureType type, const glm::vec3& groundPos,
    const glm::vec3& facing, uint8 team)
{
    m_requests.push_back(PlaceRequest{ type, groundPos, facing, team });
}

void StructureSystem::queueDemolishRequest(uint32 id, uint8 team)
{
    m_demolishRequests.push_back({ id, team });
}

void StructureSystem::queueRouteRequest(uint32 id, oc::span<const glm::vec3> points, uint8 team)
{
    RouteRequest request;
    request.id = id;
    request.team = team;
    const size_t count = glm::min(points.size(), (size_t)MaxRouteWaypoints);
    request.points.assign(points.begin(), points.begin() + count);
    m_routeRequests.push_back(oc::move(request));
}

void StructureSystem::queueUnitTypeRequest(uint32 id, uint8 unitType, uint8 team)
{
    m_unitTypeRequests.push_back({ id, unitType, team });
}

// ---------------------------------------------------------------- the ticks

void StructureSystem::tickAuthority(const glm::vec3&, float deltaSec)
{
    ProfileScope scope("Structures authority", EProfileCategory::Game);
    m_time += deltaSec;
    refresh(); // the frame view every request/tick below works on
    ProfileScope requestScope("Structure requests", EProfileCategory::Game);
    for (const PlaceRequest& req : m_requests)
    {
        if (req.ship)
            placeShipStructure(req.type, req.pos, req.team, req.turn);
        else
            placeStructure(req.type, req.pos, req.facing, req.team);
    }
    m_requests.clear();
    for (const AreaOp& op : m_areaRequests) // after the placements of this tick: a structure wins its cells
        applyAreaOp(op, /*validate*/ true);
    m_areaRequests.clear();
    for (const auto& [id, team] : m_demolishRequests)
        applyDemolishRequest(id, team);
    m_demolishRequests.clear();
    for (RouteRequest& request : m_routeRequests)
    {
        const int index = structureIndexById(request.id);
        if (index < 0 || !isBarracksType(m_frame[index].type)
            || m_frame[index].state->team != request.team)
            continue; // died, not a barracks, or someone else's - refused (the MP seam)
        GameStructureComponent& s = *m_frame[index].state;
        request.points.resize(glm::min(request.points.size(), (size_t)MaxRouteWaypoints));
        s.route = oc::move(request.points);
        if (onRouteChanged)
            onRouteChanged(request.id);
        // LIVE ORDERS: units already spawned from this barracks pick the new route up too - a
        // World root walk via the GameMatch-wired hook (units are World roots, no roster here).
        if (onRouteLiveUnits)
            onRouteLiveUnits(request.id, oc::span<const glm::vec3>(s.route.data(), s.route.size()));
    }
    m_routeRequests.clear();
    for (const UnitTypeRequest& request : m_unitTypeRequests)
    {
        const int index = structureIndexById(request.id);
        if (index >= 0 && hasStorePriority(m_frame[index].type)) // a store: the order byte is its priority
        {
            GameStructureComponent& s = *m_frame[index].state;
            if (s.team != request.team || request.unitType >= (uint8)EStorePriority::Count || s.storePriority == request.unitType)
                continue;
            s.storePriority = request.unitType;
            if (onUnitTypeChanged)
                onUnitTypeChanged(request.id);
            continue;
        }
        if (index < 0 || !isBarracksType(m_frame[index].type)
            || m_frame[index].state->team != request.team || !isBarracksUnitType(request.unitType))
            continue; // died, not a barracks, someone else's, or garbage - refused (the MP seam)
        GameStructureComponent& s = *m_frame[index].state;
        if (s.barracks.unitType == request.unitType)
            continue;
        s.barracks.unitType = request.unitType;
        stampTuning(m_frame[index]); // prices follow the type this same tick
        if (onUnitTypeChanged)
            onUnitTypeChanged(request.id);
    }
    m_unitTypeRequests.clear();
    requestScope.stop();

    // Same-tick networks for fresh placements (each placeStructure above set the dirty flag); a
    // death in tickDamage below re-dirties and rebuilds on the NEXT tick. The transport job from
    // last frame joins first (inside the rebuild, or here) and hands its cells to the stores.
    joinTransport();
    rebuildNetworks();
    tickProduction(deltaSec);
    // Death sweep BEFORE constructors: last frame's damage lands after this tick (contacts +
    // entity pass), so the sweep must judge it before a repair trickle can resurrect a 0-hp
    // structure - repairs-first made buildings unkillable inside any constructor's range (the
    // heal always ran between the killing blow and the sweep). A structure that ends a frame at
    // EXACTLY 0 now dies; anything above 0 can still be out-healed legitimately.
    tickDamage(deltaSec);
    refreshRubbleSafety(deltaSec);
    tickConstructors(deltaSec);
    tickCannons(deltaSec);
    tickAreas(deltaSec);     // the tiles' heights, and how many tiles each harvest building reaches
    tickGatherers(deltaSec); // the harvest: the workers of the Farms, Quarries and Lumberyards on their tiles
    tickCarriers(deltaSec); // wood, stone, food and munitions: the walkers on the road
    tickLight(deltaSec);    // light: the beams between the buildings and their hubs
    tickWardLinks(deltaSec, true);
    tickWards(deltaSec);    // the wards pay for what their walls did, and the Absorb shields grow back
    drawLightLinks(deltaSec); // HERE, not in drawDebug: a light record added before the begin-frame job is reset by it
    publishSearchlights();  // the same rule: its spot lights are light records
    poseAimHeads();         // the searchlights' lamps and the Builder's huts' crystals turn
    drawBuilderStreams();
    // The transport: inject the due runs' supply/demand and kick the job - it overlaps present
    // and the next frame's front, joined at the top of the next tick.
    m_transportTime += deltaSec;
    kickTransport();
}

void StructureSystem::tickMirror(float deltaSec)
{
    ProfileScope scope("Structures mirror", EProfileCategory::Game);
    m_time += deltaSec; // the visuals' clock (the mirror beams' running dashes)
    refresh();
    rebuildNetworks(); // clients derive the graph locally from the mirrored structures - same
                       // code, same inputs; the fills arrive by id (GCf), nothing is simulated
    updateStaffing();  // the HUD's workers and the "Short of workers" badge, from the mirrored roster
    tickAreas(deltaSec); // the tiles' heights, and the "no area" badge (the workers are the authority's)
    if (m_settings.lightBeams) // the light links, for the beams and the badges (the flow is the authority's)
    {
        m_lightLinkTimer -= deltaSec;
        if (m_lightLinkTimer <= 0.0f || m_lightLinkCount != m_frame.size())
        {
            m_lightLinkTimer = 1.0f;
            rebuildLightLinks();
        }
        // The mirror moves no light: each link's flow is an ESTIMATE from what the building makes or draws.
        for (Ref& ref : m_frame)
        {
            float flow = 0.0f;
            if (ref.lightId != 0 && !ref.state->blueprint)
            {
                if (ref.type == EStructureType::Solar)
                    flow = m_settings.solarEnergyPerSec * m_settings.solarDaylight;
                else if (ref.type == EStructureType::Generator)
                    flow = ref.state->store[1] > 0.0f ? m_settings.genEnergyPerSec : 0.0f;
                else if (hasShieldEmitter(ref.type))
                    flow = emitterDrawOf(ref.type) * glm::clamp(m_settings.fieldNight, 0.0f, 1.0f);
                else if (ref.state->capacity[0] > 0.0f && ref.state->store[0] < ref.state->capacity[0] - 0.05f)
                    flow = m_settings.lightFeedRate;
            }
            ref.lightFlow = flow;
        }
        drawLightLinks(deltaSec);
    }
    publishSearchlights(); // the cones: aimed by the mirrored components themselves (see GameStructureComponent::update)
    mirrorConstructors(deltaSec);
    poseAimHeads();
    drawBuilderStreams();
    tickWardLinks(deltaSec, false); // the wards' pieces on the walls (the work and the pay are the authority's)
    for (Ref& ref : m_frame) // the guns turn toward the synced aim
        if (isGunType(ref.type))
            turnCannon(ref, deltaSec);
    // Ease each emitter's fraction toward the synced target at ramp-like speed, then drive the
    // LOCAL field from it - the bubble animates as smoothly as the server's own.
    for (const Ref& ref : m_frame)
    {
        if (!hasShieldEmitter(ref.type))
            continue;
        GameStructureComponent& s = *ref.state;
        const float step = glm::clamp(s.emitter.outputFracTarget - s.emitter.outputFrac,
            -deltaSec * 3.0f, deltaSec * 3.0f);
        s.emitter.outputFrac = glm::clamp(s.emitter.outputFrac + step, 0.0f, 1.0f);
        if (ForceComponent* fc = getComponent<ForceComponent>(ref.entity))
        {
            fc->emitter.setOutput(emitterOutputOf(ref.type) * s.emitter.outputFrac);
            fc->emitter.setReach(emitterReachOf(ref.type));
            // The mirror knows no unit drain: a field is awake at night, or under the pressure its own emitter reads.
            const float awake = fc->emitter.getPressure() > 0.01f ? 1.0f : glm::clamp(m_settings.fieldNight, 0.0f, 1.0f);
            fc->emitter.setShellAlpha(emitterShellAlpha(s.capacity[0] > 0.0f ? s.store[0] / s.capacity[0] : 0.0f,
                s.structureId, m_settings.emitterWarnCharge) * glm::mix(m_settings.fieldDayAlpha, 1.0f, awake));
        }
    }
}
