export module Game:StructureTypes;

import Core;

// THE STRUCTURE TYPE VOCABULARY: the type enum and the constexpr predicates that classify it. Touches no entity or system.
// Re-exported through Game:Structures.
// Saved as this enum's INT, with no save compatibility: a removed type must leave every table indexed by it (SaveLoad.md).
export enum class EStructureType : uint8 { Emitter, Generator, Lumberyard, Battery, FuelTank, Solar, Fabricator, Bastion, Barracks, Wall, Turret, MineralSilo, Constructor, Base, CablePower, CablePipe, CableConveyor, CrossingPower, CrossingPipe, CrossingConveyor, House, MedicStation, Quarry, Bridge, Gate, Lens, Searchlight, Walkway, Armory, MageTower, ShipRail, Cannon, AmmoWorks, AmmoStore, WardResist, WardAbsorb, WardRetaliate, WatchPost, Ballista, Farm, AreaField, AreaMine, AreaTimber, Count };

// THE AREAS: painted TILES, not structures (Areas.cpp). No structure of these types exists; a structure placed on a tile
// replaces it. FIELD: worked by the Farms (food). MINE: worked by the Quarries (stone). TIMBER: worked by the Lumberyards (wood).
export enum class EAreaKind : uint8 { Field, Mine, Timber, Count };
export constexpr int AreaKindCount = (int)EAreaKind::Count;
export constexpr bool isAreaType(EStructureType t)
{
    return t == EStructureType::AreaField || t == EStructureType::AreaMine || t == EStructureType::AreaTimber;
}
export constexpr EAreaKind areaKindOf(EStructureType t) // of an area type
{
    return t == EStructureType::AreaMine ? EAreaKind::Mine : t == EStructureType::AreaTimber ? EAreaKind::Timber : EAreaKind::Field;
}
export constexpr EStructureType areaTypeOf(EAreaKind k)
{
    return k == EAreaKind::Mine ? EStructureType::AreaMine : k == EAreaKind::Timber ? EStructureType::AreaTimber : EStructureType::AreaField;
}

// THE GUNS: a crewed, turned emplacement that fires munitions in an arc around its facing (Cannon, Ballista).
export constexpr bool isGunType(EStructureType t)
{
    return t == EStructureType::Cannon || t == EStructureType::Ballista;
}
// Arms free workers while enemies are near (Armory.md): the Armory and the Base call guards, the Mage tower mages.
export constexpr bool armsGuards(EStructureType t)
{
    return t == EStructureType::Armory || t == EStructureType::Base || t == EStructureType::MageTower;
}
// A walkable tower: the wards and the Watch post. Its top is a guard post, and a hard edge for the deck solve at a deck's height.
// Only a ward's top is ROAD (StructureSystem::roadAt).
export constexpr bool isTowerTopType(EStructureType t)
{
    return t == EStructureType::WardResist || t == EStructureType::WardAbsorb || t == EStructureType::WardRetaliate
        || t == EStructureType::WatchPost;
}

// THE WARDS: a 1x1 tower with a light store that strengthens the connected wall segments (Wards.md).
export constexpr int WardKindCount = 3;
export constexpr bool isWardType(EStructureType t)
{
    return t == EStructureType::WardResist || t == EStructureType::WardAbsorb || t == EStructureType::WardRetaliate;
}
export constexpr int wardKindOf(EStructureType t) // 0 Resist, 1 Absorb, 2 Retaliate; -1 = not a ward
{
    return t == EStructureType::WardResist ? 0 : t == EStructureType::WardAbsorb ? 1 : t == EStructureType::WardRetaliate ? 2 : -1;
}

// LINE types: 1-cell segments placed as a drag line. The Gate is walked through by the players (its collider leaves the Player layer out).
export constexpr bool isLineType(EStructureType t)
{
    return t == EStructureType::Wall || t == EStructureType::Gate;
}
// Stands on water: the water surface is its ground (StructureSystem::groundFit). Every other type refuses water.
export constexpr bool standsOnWater(EStructureType t)
{
    return t == EStructureType::Bridge || t == EStructureType::Gate || t == EStructureType::Walkway;
}
// Breachable by the units' flow field (Nav "Wall breach cost"). The Walkway too, so a line of it cannot close a base off.
export constexpr bool isBreachable(EStructureType t)
{
    return t == EStructureType::Wall || t == EStructureType::Gate || t == EStructureType::Walkway || t == EStructureType::ShipRail;
}

// THE HARVEST: produced only through the WORKERS, who carry loads from the painted tiles of the building's area (Areas.cpp).
export constexpr bool isHarvestType(EStructureType t)
{
    return t == EStructureType::Lumberyard || t == EStructureType::Quarry || t == EStructureType::Farm;
}
export constexpr EAreaKind harvestAreaOf(EStructureType t) // of a harvest type
{
    return t == EStructureType::Quarry ? EAreaKind::Mine : t == EStructureType::Lumberyard ? EAreaKind::Timber : EAreaKind::Field;
}
// FOOD: the fifth good (store index 4). Moved by carrier only, like munitions.
export constexpr int GoodFood = 4;
export constexpr int GoodLast = GoodFood; // the carriers' goods are the store indices 1 .. GoodLast
export constexpr int areaGoodOf(EAreaKind k) // the store index a tile of the kind gives
{
    return k == EAreaKind::Mine ? 2 : k == EAreaKind::Timber ? 1 : GoodFood;
}

// Placeable: anything a player may build (area types: paint). The ship's rails come with the ship (ensureShipRails).
export constexpr bool isPlaceableType(EStructureType t)
{
    return (int)t < (int)EStructureType::Count && t != EStructureType::ShipRail;
}
// THE TIERS (Tiers.cpp): a building that upgrades twice. Every placeable building, the Walkway among the road pieces; not the
// Road, the Bridge, the crossings, the old cables, the Fuel tank (off the hotbar) or the areas.
export constexpr int MaxTier = 2; // the tier index: 0 = tier 1 .. 2 = tier 3
export constexpr bool isTierType(EStructureType t)
{
    return isPlaceableType(t) && (int)t < (int)EStructureType::AreaField && t != EStructureType::CablePower
        && t != EStructureType::CablePipe && t != EStructureType::CableConveyor && t != EStructureType::Bridge
        && t != EStructureType::CrossingPower && t != EStructureType::CrossingPipe && t != EStructureType::CrossingConveyor
        && t != EStructureType::FuelTank;
}
// Built and repaired by the walkers: everything placeable plus the ship's rail.
export constexpr bool isRepairableType(EStructureType t)
{
    return isPlaceableType(t) || t == EStructureType::ShipRail;
}
// Physical cables: 1-cell segments, one type per medium (a run of built same-medium segments is one transport RUN, Transport.md).
// A Crossing is a 1x3 bridge of one medium: a perpendicular cable passes under its middle, and it conducts only its own medium
// between its two ENDS.
export constexpr bool isCableType(EStructureType t)
{
    return t == EStructureType::CablePower || t == EStructureType::CablePipe
        || t == EStructureType::CableConveyor || t == EStructureType::Bridge || t == EStructureType::Walkway;
}
// The Bridge is a road segment (conveyor medium) on water, with a real collider: bodies stand on its deck.
// The Walkway is a road segment on a scaffold (Walkway.md). It is not walk-through.
export constexpr bool isCrossingType(EStructureType t)
{
    return t == EStructureType::CrossingPower || t == EStructureType::CrossingPipe
        || t == EStructureType::CrossingConveyor;
}
export constexpr bool isCableOrCrossing(EStructureType t)
{
    return isCableType(t) || isCrossingType(t);
}
// Buildable on the SHIP's deck: placeable types but the road pieces (the deck's free tiles are road), the Base and the areas.
export constexpr bool isShipPlaceableType(EStructureType t)
{
    return isPlaceableType(t) && !isCableOrCrossing(t) && t != EStructureType::Base && !isAreaType(t);
}
// Walk-through: no nav obstacle, and never a placement block for a standing actor. An RMB on one is a ground order. Not the Walkway.
export constexpr bool isWalkThrough(EStructureType t)
{
    return (isCableOrCrossing(t) && t != EStructureType::Walkway) || t == EStructureType::Solar || isGunType(t);
}
// A gun stands on one cell, which may also hold a road piece or a deck (it rides `underId`), and turns to a facing.
export constexpr bool isRotatedPlacement(EStructureType t)
{
    return isGunType(t);
}
// Munitions: the fourth good (store index 3). Moved ONLY by carrier (never on a cable).
export constexpr int GoodMunitions = 3;
export constexpr int cableMediumOf(EStructureType t) // 0 energy, 1 fuel, 2 minerals; -1 = not a cable
{
    return t == EStructureType::CablePower ? 0
         : t == EStructureType::CablePipe ? 1
         : t == EStructureType::CableConveyor || t == EStructureType::Bridge || t == EStructureType::Walkway ? 2 : -1;
}
export constexpr int crossingMediumOf(EStructureType t) // same scale; -1 = not a crossing
{
    return t == EStructureType::CrossingPower ? 0
         : t == EStructureType::CrossingPipe ? 1
         : t == EStructureType::CrossingConveyor ? 2 : -1;
}
export constexpr EStructureType crossingForMedium(int medium)
{
    return medium == 1 ? EStructureType::CrossingPipe
         : medium == 2 ? EStructureType::CrossingConveyor : EStructureType::CrossingPower;
}
export constexpr int conduitMediumOf(EStructureType t) // cable OR crossing medium; -1 = neither
{
    return isCableType(t) ? cableMediumOf(t) : crossingMediumOf(t);
}

export constexpr bool isBarracksType(EStructureType t)
{
    return t == EStructureType::Barracks;
}

// Store priority (GameStructureComponent::storePriority): how a store trades with the OTHER stores (Structures.md).
export enum class EStorePriority : uint8 { Balance, Fill, Drain, Count };
export inline constexpr const char* c_storePriorityNames[] = { "Balance", "Fill", "Drain" };
export constexpr bool hasStorePriority(EStructureType t)
{
    return t == EStructureType::MineralSilo || t == EStructureType::Battery || t == EStructureType::Base
        || t == EStructureType::FuelTank || t == EStructureType::AmmoStore;
}
// Has a player order byte: a barracks' unit type or a store's priority.
export constexpr bool hasOrderByte(EStructureType t)
{
    return isBarracksType(t) || hasStorePriority(t);
}

// Unit types, indexed like Npc's ENpcType (Npc.ixx static_asserts the count). Structures cannot import Npc, so the
// per-type prices live there as plain arrays.
export constexpr int GameNumUnitTypes = 13; // (+ Spawner, Warrior, Bulwark, Aegis)
// What a barracks may be set to: Grunt, Brute, Runner, Swarm, Warrior. A load or a mirror of any other type becomes Grunt (0).
export constexpr bool isBarracksUnitType(int t)
{
    return t == 0 || t == 1 || t == 2 || t == 4 || t == 10;
}

// Emitter: a balanced sphere. Bastion: a big anchor bubble.
export constexpr bool isEmitterType(EStructureType t)
{
    return t == EStructureType::Emitter || t == EStructureType::Bastion;
}
// The Base's bubble runs on the same shield rules as the emitters: every emitter-union path tests THIS, not isEmitterType.
export constexpr bool hasShieldEmitter(EStructureType t)
{
    return isEmitterType(t) || t == EStructureType::Base;
}

export enum class ENodeType : uint8 { Mineral, Fuel };

export constexpr int GameMaxTeams = 8;
