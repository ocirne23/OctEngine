export module Game:Structures;

import Core;
import Core.glm;
import Entity;
import File;
import Force;
import Physics;
import Threading;
import Settings;
import :Ship;
export import :StructureTypes; // EStructureType + the type predicates, GameMaxTeams, ENodeType

static_assert((int)EStructureType::Count == GameStructureTypeCount);

// Every structure is an ENTITY whose GameStructureComponent holds its identity and three resource stores. Resources
// move between structures over the CABLE TRANSPORT this system owns (Transport.cpp). Placement is the MP validation point.
// Tuning: Globals::settings.game.structures (m_settings).

export const char* structureTypeName(EStructureType type);

export class StructureSystem final
{
public:
    StructureSystem();  // attaches the transport-tick listeners
    ~StructureSystem(); // drops them
    StructureSystem(const StructureSystem&) = delete;
    StructureSystem& operator=(const StructureSystem&) = delete;

    // One ROSTER entry. Indices are valid for THIS frame only (removals reindex); persist by the stable id on the component.
    // `owner` is an owning ref, so the raw pointers cannot dangle. World::removeRootEntity deregisters the entry (onWorldRootRemoved).
    struct Ref
    {
        EntityPtr owner;
        Entity* entity = nullptr;
        GameStructureComponent* state = nullptr;
        EStructureType type = EStructureType::Emitter;
        // Harvest buildings (Areas.cpp): gatherers = workers out on the tiles; areaTiles / areaReady = the area tiles in "Worker range".
        uint8 gatherers = 0;
        uint16 areaTiles = 0;
        uint16 areaReady = 0; // of those, the ones that do not regrow
        // RUBBLE (setRubble): the pile shown in place of the meshes, and the root's pass mask before it was hidden.
        // Mutable: roster Refs are handed out const, and this is a visual.
        mutable EntityPtr rubbleVisual;
        mutable uint32 rubbleSavedPassMask = 0;
        // Cable segments: the four render-only arm children (+X, -X, +Z, -Z), cached at spawn. The owning EntityPtr keeps them alive.
        Entity* arms[4] = {};
        // The render-only `Head` child turned on the map (the Searchlight lamp, the Builder's hut crystal). Cached at spawn, with
        // its authored height (a TOWER's head rises TierStep per tier: applyTierLook).
        Entity* head = nullptr;
        float headY = 0.0f;
        // Builder's hut: headYaw = the crystal's heading (rad). buildTarget = the structure it builds or repairs (0 = none).
        // buildWorking = stone goes in now.
        float headYaw = 0.0f;
        uint32 buildTarget = 0;
        bool buildWorking = false;
        // WALKWAY: the piece a body stands on (walkwayDeck.pre, or walkwayStairs.pre), a root entity owned by this entry.
        // walkDir: -2 none, -1 the deck, 0..3 stairs toward +X, -X, +Z, -Z.
        mutable EntityPtr walkPiece;
        mutable int8 walkDir = -2;
        mutable int8 walkWant = -2; // rebuildNetworks' pick, read by the neighbours' poses
        // The deck's tilt (solveWalkwayDecks -> updateWalkway): walkLift / walkSlope, 0 for stairs or no piece.
        // The *Want pair is the solve's result.
        mutable float walkLift = 0.0f;
        mutable glm::vec2 walkSlope{ 0.0f };
        mutable float walkLiftWant = 0.0f;
        mutable glm::vec2 walkSlopeWant{ 0.0f };
        mutable EntityPtr walkLegs;
        // THE TIER (Walkway.md): a deck at TierStep per tier. walkSupport / walkSupportLegs: the lower level's deck under a
        // higher stairs. walkLadders: a deck's sides (bit a: c_walkDirs[a]) with a LADDER down to a road piece or a deck 2+
        // levels lower; ladderPieces its 2 m segments. walkTierShown: the tier the pieces were spawned for.
        mutable EntityPtr walkSupport;
        mutable EntityPtr walkSupportLegs;
        mutable oc::vector<EntityPtr> ladderPieces;
        mutable uint8 walkLadders = 0;
        mutable uint8 walkLaddersWant = 0;
        mutable uint8 walkTierShown = 0;
        // PROBLEM BADGE: what GameMatch::structureWarning last found. Re-checked on a jittered ~1 s timer, not every frame.
        const char* warning = nullptr; // nullptr = nothing wrong
        glm::vec3 warningColor{ 1.0f };
        float warningTimer = 0.0f; // seconds to the next check
        // House: the barracks it feeds population to (0 = none), re-derived on every refresh().
        uint32 linkedId = 0;
        // The walkers' view of this building (authority only; Carriers.cpp), counted at the top of every tickCarriers
        // except sendReady (the ~1 s pass).
        uint8 walkers = 0;      // walkers whose transport job is this building
        uint8 walkersIdle = 0;  // ... of them: waiting at the pickup, or on their way to it
        uint8 guards = 0;       // Armory: the walkers that are its guards
        uint8 crew = 0;         // Cannon: the walkers of its crew
        uint8 crewAtGun = 0;    // ... of them: at the gun now (it fires only with one)
        uint8 crewFetching = 0; // ... of them: on a munitions trip
        float guardHold = 0.0f; // Armory: seconds it calls no new guard
        float alarm = 0.0f;     // Armory / Cannon: seconds its guards or crew stay out
        glm::vec3 threat{ 0.0f }; // Armory: the enemy unit nearest to it at the last pass
        uint8 waitRank = 0;     // scratch of the walker loop
        uint8 homeWalkers = 0;  // House / Beacon: its workers that are out on the road
        bool sendReady = false; // it has a load to send now
        bool buildReady = false; // a blueprint on its road wants stone it holds (the ~1 s pass)
        bool repairReady = false; // the same for a damaged structure, while the team has no build work
        bool transportReady = false; // a storage: another storage on its road is much emptier
        bool transportUrgent = false; // "Cart urgent fill gap" or more: the cart goes before the loads
        bool homeReachable = true;   // Cannon with no crew: a House or the Beacon of its team is on its road
        bool ammoReachable = false;  // alarmed Cannon: it holds a munition, or one is reachable
        float goodsIncoming[GameStructureComponent::NumStores] = {}; // per store index: goods the walkers carry toward it now
        // (A gun's turn, reload and target are its component's: GameStructureComponent::gun, the parallel pass.)
        float buildIncoming = 0.0f; // a blueprint: the stone the walkers carry toward it now
        // The light link (Light.cpp, ~1 s): the HUB this structure sends light to or takes it from, or a hub's parent in its tree.
        // 0 = none. lightBlocked: a hub is in range but has no clear line to it.
        uint32 lightId = 0;
        bool lightBlocked = false;
        float lightFlow = 0.0f; // light/s on the link, smoothed
        mutable float beamLit = 0.0f; // 0..1: how much of its light the beam casts on surfaces
        // On the ship: shipLocal = the ground point on the deck in ship space (y 0 = deck top), snapped to the deck's tiles.
        // authoredInvulnerable: the prefab's flag, restored when the ship lands.
        bool onShip = false;
        glm::vec3 shipLocal{ 0.0f };
        int8 shipTurn = 0; // rotated placement on the deck: eighths of a turn relative to the ship
        bool authoredInvulnerable = false;
        // Ship rail collider (buildRailBody): open sides only. Landed and not rubble only. Shared: the roster hands out Ref copies.
        mutable oc::shared_ptr<PhysicsBody> railBody;
        // THE TIER's collider (buildTierBody): a box over the type's own, TierStep per tier. Built, landed and not rubble only.
        mutable oc::shared_ptr<PhysicsBody> tierBody;
        // Wards (Wards.cpp, rebuildWardLinks). On a wall or gate segment: wardOf = the ward of each kind covering it (0 = none).
        // On a ward: its covered and reached segments. wardDrained: its store ran empty; off until "Restart at" (updateWardLatches).
        uint32 wardOf[WardKindCount] = {};
        uint16 wardWalls = 0;
        uint16 wardReach = 0;
        bool wardDrained = false;
        mutable oc::vector<EntityPtr> wardPieces;
        mutable uint32 wardLook = 0;
        // Rubble: a living enemy unit is in "Rubble safe radius (m)" (refreshRubbleSafety). A fresh pile counts as unsafe.
        mutable bool rubbleUnsafe = false;
    };

    // Co-op: the server runs the sim and fires these; clients mirror through the mirror* calls.
    oc::function<void(int index)> onStructurePlaced;                       // server -> send GPl
    oc::function<void(uint32 id)> onStructureRemoved;                      // server -> send GRm
    // Fired when a blueprint completes. Cable segments are not in GSt, so a client learns a cable finished only from this.
    oc::function<void(uint32 id)> onStructureBuilt;
    oc::function<void(uint32 id)> onRouteChanged;                          // server -> send GRt
    oc::function<void(uint32 id)> onUnitTypeChanged;                       // server -> send GBu
    // Authority: re-push a changed route onto the barracks' live units. GameMatch wires it (NpcSystem is not importable here).
    oc::function<void(uint32 id, oc::span<const glm::vec3> route)> onRouteLiveUnits;

    // tier: the tier index, upgrading: an upgrade site (GPl is sent again when either changes).
    void mirrorPlace(uint32 id, EStructureType type, const glm::vec3& pos, const glm::vec2& facingXZ,
        uint8 team, bool built, uint8 tier, bool upgrading);
    void mirrorRemove(uint32 id);
    void mirrorStructureState(uint32 id, float healthFrac, float chargeFrac, float fuelFrac,
        float mineralFrac, float ammoFrac, float foodFrac, float outputFrac, float utilFrac, bool powered, bool blueprint, bool rubble);
    // Cable/crossing BLUEPRINTS only (GCb): health = build progress. The built flip arrives through the GPl re-send.
    void mirrorCableProgress(uint32 id, float healthFrac, bool rubble);
    void mirrorRoute(uint32 id, oc::span<const glm::vec3> points);
    void mirrorUnitType(uint32 id, uint8 unitType);
    void mirrorTotals(oc::span<const float> minerals, oc::span<const float> fuel, oc::span<const float> food, float energyTotal,
        float energyCap, float genRate, float useRate)
    {
        for (int t = 0; t < GameMaxTeams; ++t)
        {
            m_minerals[t] = t < (int)minerals.size() ? minerals[t] : 0.0f;
            m_fuelTotal[t] = t < (int)fuel.size() ? fuel[t] : 0.0f;
            m_foodTotal[t] = t < (int)food.size() ? food[t] : 0.0f;
        }
        m_gridEnergyTotal = energyTotal;
        m_gridCapacityTotal = energyCap;
        m_genRateShown = genRate;
        m_useRateShown = useRate;
    }
    void tickMirror(float deltaSec); // client per-frame: refresh + ease emitter outputs

    glm::vec2 structureFacing(int index) const; // from the entity's rotation (Crossing replay)
    int structureAreaReady(int index) const { return m_frame[index].areaReady; }
    int structureAreaTiles(int index) const { return m_frame[index].areaTiles; } // Harvest: area tiles in its workers' range
    int structureGatherers(int index) const { return m_frame[index].gatherers; } // Harvest: workers out on them (authority)
    float structureCannonAim(int index) const { return isGunType(m_frame[index].type) ? m_frame[index].state->gun.aim : 0.0f; } // gun turn (rad from its facing)
    float structureOutputFrac(int index) const // Emitter output (Base included)
    {
        return hasShieldEmitter(m_frame[index].type) ? m_frame[index].state->emitter.outputFrac : 0.0f;
    }
    // Shield bubbles (xyz center, w radius): one per merge group, else the structure's own. Appends at most maxCount. Main thread.
    void collectShieldBubbles(oc::vector<glm::vec4>& out, uint32 maxCount) const;

    // Save/load (server). loadFrom CLEARS the set first (removal hooks fire, so clients prune) and keeps ids.
    void saveTo(AssetNode& root) const;
    void loadFrom(const AssetNode& root);
    void clearAllStructures();

    // Resource nodes of the flat maps, placed by GameMatch from the seeded map (every instance derives the same set).
    void spawnNode(float x, float z, ENodeType type, float groundY = 0.0f); // one node entity + roster entry
    void clearNodes(); // drops the node entities + roster only
    void spawnBase(const glm::vec3& groundPos, uint8 team = 0);
    void clear(); // drops every structure entity + node (before world teardown)

    // Per-frame refresh: re-stamps live tuning onto every roster entry. Runs at the top of tickAuthority and tickMirror.
    void refresh();
    // World::removeRootEntity notification (wired by GameMatch): deregisters the entry for ANY removal path.
    // Must NOT call removeRootEntity (see World.ixx).
    void onWorldRootRemoved(const Entity* entity);
    oc::span<const Ref> structures() const { return m_frame; }

    // Client requests (queued; validated and applied in tickAuthority - the MP seam).
    void queuePlaceRequest(EStructureType type, const glm::vec3& groundPos,
        const glm::vec3& facing, uint8 team);
    void queueDemolishRequest(uint32 id, uint8 team);
    void queueRouteRequest(uint32 id, oc::span<const glm::vec3> points, uint8 team);
    // The order byte: a barracks' unit type, or a store's EStorePriority.
    void queueUnitTypeRequest(uint32 id, uint8 unitType, uint8 team);

    // ---- The tiers (Tiers.cpp) ----
    // A building upgrades twice. The request starts (or, on an upgrade site, cancels) an UPGRADE SITE: the walkers bring
    // upgradeCost of stone; the tier applies when it is in. tierPick: a [tier 2, tier 3] pair's value, 1 at tier 1.
    static constexpr float TierStep = GameStructureComponent::TierStep; // m a tier adds to a building, a wall's top and a walkway's deck
    enum class EUpgradeFit : uint8 { Ok, NotOwn, NotTiered, MaxTier, Blueprint, Upgrading, NeedBeacon };
    void queueUpgradeRequest(uint32 id, uint8 team, bool cancel); // cancel: drop an upgrade site, else start one
    EUpgradeFit upgradeFit(int index, uint8 team) const;
    // The upgrade mode's tier mark (GameMatch::updateUpgradeMode): the height of the surface it lies on (a wall's, a ward's or
    // a deck's top, a gun's top, else the ground) and its half size. False = no mark (not a tier type).
    bool tierMarkAt(int index, float& outY, float& outHalf) const;
    static const char* upgradeFitReason(EUpgradeFit fit);
    float upgradeCost(const Ref& ref) const; // the next tier's stone
    float structureUpgradeCost(int index) const { return upgradeCost(m_frame[index]); }
    int structureTier(int index) const { return m_frame[index].state->tier; }
    float structureTierStat(int index) const { return m_frame[index].state->tierStat(); }
    bool structureUpgrading(int index) const { return m_frame[index].state->upgrading != 0; }
    float structureUpgradePaid(int index) const { return m_frame[index].state->upgradePaid; }
    static float tierPick(const float (&v)[2], uint8 tier) { return tier == 0 ? 1.0f : v[glm::min((int)tier, 2) - 1]; }
    static int tierPick(const int (&v)[2], uint8 tier, int base) { return tier == 0 ? base : v[glm::min((int)tier, 2) - 1]; }
    // The tier's extra height over the type's own (0 at tier 1).
    static float tierLift(const Ref& ref) { return TierStep * (float)ref.state->tier; }
    // THE LADDERS (rebuildNetworks, Walkway.md): one per deck side with a ladder - the top (on the deck at its edge) and the
    // bottom (the lower cell's walk height at the same edge), feet heights; out = the deck's side direction. The player's
    // lift reads them (GameMatch::tickLadderLift).
    struct Ladder { glm::vec3 top{ 0.0f }, bottom{ 0.0f }; glm::vec2 out{ 0.0f }; };
    const oc::vector<Ladder>& ladders() const { return m_ladders; }
    enum class ETierLook : uint8 { Storey, Line, Pylons, Tower, Bands, Deck };
    static ETierLook tierLookOf(EStructureType t);
    static float typeTopOffset(EStructureType t); // the type's own top over its origin (a tower: the post height)
    static constexpr int MaxRouteWaypoints = GameStructureComponent::MaxRoutePoints;
    uint8 structureUnitType(int index) const
    {
        const Ref& ref = m_frame[index];
        return isBarracksType(ref.type) ? ref.state->barracks.unitType : hasStorePriority(ref.type) ? ref.state->storePriority : 0;
    }
    EStorePriority structurePriority(int index) const
    {
        return hasStorePriority(m_frame[index].type) ? (EStorePriority)m_frame[index].state->storePriority : EStorePriority::Balance;
    }
    int structurePopulation(int index) const
    {
        return isBarracksType(m_frame[index].type) ? m_frame[index].state->barracks.population : 0;
    }
    int structurePopCap(int index) const
    {
        return isBarracksType(m_frame[index].type) ? m_frame[index].state->barracks.popCap : 0;
    }
    int structureHouses(int index) const
    {
        return isBarracksType(m_frame[index].type) ? m_frame[index].state->barracks.houses : 0;
    }
    uint32 structureLinkedId(int index) const { return m_frame[index].linkedId; } // House -> barracks
    int structureWardWalls(int index) const { return m_frame[index].wardWalls; } // a ward: the wall segments it covers
    int structureWardReach(int index) const { return m_frame[index].wardReach; } // a ward: the wall segments its search reaches
    bool structureWardDrained(int index) const { return m_frame[index].wardDrained; } // a ward: off until its store refills
    // Transport readout of a cable segment or crossing (the selected-cable label). false = not conducting.
    // Clients read mirrored fills only, no rates.
    struct CableInfo
    {
        int medium = 0;
        int fill = 0, capacity = 0;
        float movedPerSec = 0.0f, ratePerSec = 0.0f;
        int runFill = 0, runCapacity = 0, runSegments = 0;
    };
    bool cableInfo(int index, CableInfo& out) const;
    // Mirror of the cable fills (server -> GCf), rotating through the cable nodes from `cursor`. Junction nodes are never sent.
    struct CableMirror { uint32 id; uint8 fill; uint8 util; }; // util = the ~2 s throughput / rate, x255
    void collectCableFills(oc::vector<CableMirror>& out, uint32& cursor, int maxRecords) const;
    void mirrorCableFill(uint32 id, uint8 fill, uint8 util);
    float transportTickPeriod() const { return 1.0f / glm::max(m_settings.transportTickHz, 1.0f); }
    // Problem badge on the roster entry (Ref::warning), stamped by GameMatch's world-labels job.
    const char* structureWarning(int index) const { return m_frame[index].warning; }
    const glm::vec3& structureWarningColor(int index) const { return m_frame[index].warningColor; }
    float& structureWarningTimer(int index) { return m_frame[index].warningTimer; }
    void setStructureWarning(int index, const char* text, const glm::vec3& color)
    {
        m_frame[index].warning = text;
        m_frame[index].warningColor = color;
    }
    int unitPopulation(int unitType) const
    {
        return m_settings.unitPopulation[glm::clamp(unitType, 0, GameNumUnitTypes - 1)];
    }
    float unitSpawnEnergy(int unitType) const
    {
        return m_settings.spawnEnergy[glm::clamp(unitType, 0, GameNumUnitTypes - 1)];
    }
    float houseLinkRadius() const { return m_settings.houseLinkRadius; }
    // Medic reach and rate: GameStructureParams (also read by the player heal, the ghost and the ring).
    float medicHealRadius() const { return Globals::settings.game.structureParams.medicRange; }
    float medicHealRate() const { return Globals::settings.game.structureParams.medicHealRate; }
    float armoryPostRange() const { return m_settings.armoryPostRange; } // Guard and mage posts lie within this of their armory
    int housePopulation() const { return m_settings.housePopulation; }
    oc::span<const glm::vec3> structureRoute(int index) const // Barracks only (empty elsewhere)
    {
        return isBarracksType(m_frame[index].type) ? m_frame[index].state->route
                                                   : oc::span<const glm::vec3>{};
    }
    const GameStructureComponent* structureStateById(uint32 id) const
    {
        const int index = structureIndexById(id);
        return index >= 0 ? m_frame[index].state : nullptr;
    }
    GameStructureComponent* structureStateById(uint32 id)
    {
        const int index = structureIndexById(id);
        return index >= 0 ? m_frame[index].state : nullptr;
    }
    float waypointRadius() const { return m_settings.waypointRadius; }
    int wallBreachCost() const { return m_settings.wallBreachCost; } // Nav step multiplier through a built wall

    int structureIndexById(uint32 id) const
    {
        const auto it = m_byId.find(id);
        return it != m_byId.end() ? it->second : -1;
    }
    int structureIndexByEntity(const Entity* entity) const
    {
        for (int i = 0; i < (int)m_frame.size(); ++i)
            if (m_frame[i].entity == entity)
                return i;
        return -1;
    }
    int structureCount() const { return (int)m_frame.size(); }
    uint32 structureId(int index) const { return m_frame[index].state->structureId; }
    glm::vec3 structurePos(int index) const { return m_frame[index].entity->pos; }
    // Ground point under the structure's center (the entity sits half its box height above it).
    glm::vec3 structureGroundPos(int index) const
    {
        return m_frame[index].entity->pos - glm::vec3(0.0f, spawnHeightOf(m_frame[index].type), 0.0f);
    }
    glm::vec3 structureLabelAnchor(int index) const;
    EStructureType structureType(int index) const { return m_frame[index].type; }
    float structureHealth(int index) const { return m_frame[index].state->health; }
    float healthMaxOf(EStructureType t) const { return glm::max(m_settings.health[(int)t], 1.0f); } // "Game/Health": one value per type
    float healthMaxOf(EStructureType t, uint8 tier) const // x the tier's health ("Game/Tiers")
    {
        return healthMaxOf(t) * tierPick(isLineType(t) ? m_settings.wallTierHealth : m_settings.tierHealth, tier);
    }
    float structureHealthMaxOf(int index) const { return m_frame[index].state->healthMax; }
    uint8 structureTeam(int index) const { return (uint8)m_frame[index].state->team; }
    bool structureBlueprint(int index) const { return m_frame[index].state->blueprint; }
    // Rubble: a built building the enemy destroyed. It is walked over and is no target.
    bool structureRubble(int index) const { return m_frame[index].state->rubble; }
    void setRubble(const Ref& s, bool rubble); // the flag + its tint + its collider (off while rubble)
    // Rubble is not built up while a body is on the pile, or (not for a player) an enemy unit is in "Rubble safe radius (m)".
    bool rubbleBlocked(const Ref& s, bool byPlayer = false) const;
    bool structurePowered(int index) const { return m_frame[index].state->powered; }

    uint32 randomTargetStructureId(const glm::vec3& nearPos, uint8 attackerTeam) const;
    void damageStructure(uint32 id, float amount);
    bool trySpendEnergy(uint32 id, float energy)
    {
        GameStructureComponent* c = stateById(id);
        if (!c || c->store[0] < energy)
            return false;
        c->store[0] -= energy;
        return true;
    }
    bool trySpendStoredMinerals(uint32 id, float amount)
    {
        GameStructureComponent* c = stateById(id);
        if (!c || c->store[2] < amount)
            return false;
        c->store[2] -= amount;
        return true;
    }

    void tickAuthority(const glm::vec3& playerPos, float deltaSec);
    void drawDebug(bool buildMode, EStructureType armed, uint32 selectedId) const;

    // ---- The Base's land ----
    // The ship's deck is not land: its placements go through placeShipStructure.
    void setBaseLand(bool enabled) { m_baseLand = enabled; }
    bool baseLand() const { return m_baseLand; }
    float baseBuildRadius() const { return m_settings.baseBuildRadius; }
    bool teamBase(uint8 team, glm::vec3& outGroundPos) const; // the team's Base (a blueprint too): its ground point
    enum class EBaseFit : uint8 { Ok, HasBase, NoBase, TooFar };
    EBaseFit baseFit(EStructureType type, const glm::vec3& groundPos, uint8 team) const; // checked at aim and in placeStructure
    static const char* baseFitReason(EBaseFit fit);

    // ---- The world's trees and rocks (the App's harvest source) ----
    // The source visits each tree and rock in a circle, with its wood and stone and a weight. false = it does not know.
    // It reads the tree records: only from GameMatch::surveyHarvest.
    using HarvestVisitor = void (*)(void* user, float x, float z, float wood, float stone, float weight);
    using HarvestSource = bool (*)(float x, float z, float radius, HarvestVisitor visit, void* user);
    void setHarvestSource(HarvestSource source) { m_harvestSource = source; }
    bool hasHarvestSource() const { return m_harvestSource != nullptr; }
    struct SurveyRecord { glm::vec2 pos; float wood, stone; };
    // The records in a circle (out is cleared first). false = the source has no answer. No source (the flat maps): true, none.
    bool surveyRecords(const glm::vec2& centre, float radius, oc::vector<SurveyRecord>& out) const;

    // ---- The areas (Areas.cpp) ----
    // Painted tiles: one grid cell each, with a kind and a team. They are NOT structures (no roster entry, no occupancy
    // cell, no health). A structure placed on a tile's cell replaces the tile (insertCells).
    struct AreaTile
    {
        EAreaKind kind = EAreaKind::Field;
        uint8 team = 0;
        bool exact = false;  // y is the terrain collider's height (else the coarse ground's)
        uint32 claim = 0;    // the gatherer that works it or walks to it (its id; 0 = free)
        bool bare = false;      // a FIELD that gave its load or is new: a Farm's worker must seed it first
        bool regrowing = false; // it grows: no worker takes it until readyAt (the area clock)
        double readyAt = 0.0;
        float y = 0.0f;      // the ground at the cell's centre
        EntityPtr visual;    // the tile's prefab (a child of m_areaRoot)
    };
    static glm::ivec2 areaCell(float x, float z) { return glm::ivec2((int)glm::floor(x / GridCellSize), (int)glm::floor(z / GridCellSize)); }
    static glm::ivec2 cellOf(const glm::vec3& pos) { return areaCell(pos.x, pos.z); } // the grid cell under a point
    static glm::vec3 cellCentre(int cx, int cz) { return glm::vec3(((float)cx + 0.5f) * GridCellSize, 0.0f, ((float)cz + 0.5f) * GridCellSize); }
    static glm::vec3 areaColor(EAreaKind kind)
    {
        return kind == EAreaKind::Mine ? glm::vec3(0.7f, 0.7f, 0.8f) : kind == EAreaKind::Timber ? glm::vec3(0.35f, 0.8f, 0.3f)
                                                                                                : glm::vec3(0.95f, 0.8f, 0.3f);
    }
    const AreaTile* areaAt(int cx, int cz) const
    {
        const auto it = m_areas.find(cellKey(cx, cz));
        return it != m_areas.end() ? &it->second : nullptr;
    }
    int areaTileCount() const { return (int)m_areas.size(); }
    enum class EAreaFit : uint8 { Ok, Painted, Occupied, NoGround, Water, OffLand, Rule };
    // Can a tile of `kind` be painted on the cell? records: the survey around it. Painted = a tile of that kind and team is there already.
    EAreaFit areaCellFit(EAreaKind kind, int cx, int cz, uint8 team, oc::span<const SurveyRecord> records,
        bool baseKnown, const glm::vec3& base, float& outY) const;
    // One paint or erase: a box of cells (origin, w x h) and, to paint, a bit per cell (x + z * w). Erase takes every tile
    // of the team in the box. The authority re-tests the structures, the land and the team.
    struct AreaOp
    {
        EAreaKind kind = EAreaKind::Field;
        bool erase = false;
        uint8 team = 0;
        glm::ivec2 origin{ 0 };
        uint8 w = 0, h = 0;
        oc::vector<uint8> mask;
        bool bit(int x, int z) const { const int i = x + z * (int)w; return (size_t)(i >> 3) < mask.size() && (mask[(size_t)(i >> 3)] >> (i & 7)) & 1; }
        void setBit(int x, int z) { const int i = x + z * (int)w; mask[(size_t)(i >> 3)] |= (uint8)(1 << (i & 7)); }
    };
    static constexpr int AreaMaxSide = 30; // cells along a side of one op (the wire's byte budget)
    void queueAreaOp(AreaOp op) { m_areaRequests.push_back(oc::move(op)); } // local input / a client's request
    oc::function<void(const AreaOp& op)> onAreaOp;   // server -> clients: the op as applied
    oc::function<void()> onAreasCleared;            // server -> clients: every tile is gone (a load)
    // server -> clients: bare = a field was emptied (it needs seeding); else the tile starts to grow.
    oc::function<void(int cx, int cz, bool bare)> onAreaState;
    void mirrorAreaState(int cx, int cz, bool bare) { bare ? setAreaBare(cx, cz) : startAreaRegrow(cx, cz); }
    void mirrorAreaOp(const AreaOp& op) { applyAreaOp(op, /*validate*/ false); } // a client: as given
    void mirrorAreasCleared() { clearAreas(/*notify*/ false); }
    void collectAreaOps(oc::vector<AreaOp>& out) const; // every tile as paint ops (row runs): the join replay
    float gatherRange() const { return m_settings.gatherRange; }
    // A field's reach and strength x its tier ("Fields, towers, cannon, healer"): the Lanterns' and the Beacon's shield.
    float fieldTierMult(const Ref& ref) const { return tierPick(m_settings.tierStat, ref.state->tier); }
    float gatherRangeOf(const Ref& ref) const { return m_settings.gatherRange * tierPick(m_settings.harvestTierRange, ref.state->tier); }
    void drawGroundRing(const glm::vec3& centre, float radius, uint32 color, int segments) const; // a debug circle that follows the ground

    // The nearest structure the cursor can select within maxDist (planar).
    int findConnectableNear(const glm::vec3& pos, float maxDist) const;

    float minerals(uint8 team = 0) const { return m_minerals[glm::min((int)team, GameMaxTeams - 1)]; }
    float fuel(uint8 team = 0) const { return m_fuelTotal[glm::min((int)team, GameMaxTeams - 1)]; }
    float food(uint8 team = 0) const { return m_foodTotal[glm::min((int)team, GameMaxTeams - 1)]; }
    float gridEnergy() const { return m_gridEnergyTotal; }
    float gridEnergyCapacity() const { return m_gridCapacityTotal; }
    // Light made and light leaving the stores, per second, smoothed.
    float energyGenPerSec() const { return m_genRateShown; }
    float energyUsePerSec() const { return m_useRateShown; }
    float structureCharge(int index) const { return m_frame[index].state->store[0]; }
    float structureCapacity(int index) const { return m_frame[index].state->capacity[0]; } // per-instance (barracks: its unit's cost)
    float energyCapacityOf(EStructureType t) const
    {
        switch (t)
        {
        case EStructureType::Emitter:     return m_settings.emitterBuffer;
        case EStructureType::Bastion:     return m_settings.bastionBuffer;
        case EStructureType::Solar:
        case EStructureType::MedicStation:
        case EStructureType::Searchlight:
        case EStructureType::AmmoWorks:
        case EStructureType::Turret:      return m_settings.internalBuffer;
        case EStructureType::Generator:   return m_settings.generatorBuffer;
        case EStructureType::Battery:     return m_settings.batteryCapacity;
        case EStructureType::Lens:        return m_settings.lensBuffer;
        case EStructureType::Base:        return m_settings.baseEnergyCapacity;
        case EStructureType::WardResist:
        case EStructureType::WardAbsorb:
        case EStructureType::WardRetaliate: return m_settings.wardCapacity;
        default:                          return 0.0f;
        }
    }
    // ---- POPULATION: production needs WORKERS, not light ----
    int workersNeeded(EStructureType t) const
    {
        switch (t)
        {
        case EStructureType::Lumberyard:
        case EStructureType::Quarry:
        case EStructureType::Farm:        return m_settings.workersHarvest;
        case EStructureType::Fabricator:  return m_settings.workersFabricator;
        case EStructureType::Constructor: return m_settings.workersConstructor;
        case EStructureType::Generator:   return m_settings.workersGenerator;
        case EStructureType::AmmoWorks:   return m_settings.workersAmmo;
        default:                          return 0;
        }
    }
    // The light link of a roster entry (see Ref::lightId), for the badge and the ghost's rings.
    bool structureLightLinked(int index) const { return m_frame[index].lightId != 0; }
    bool structureLightBlocked(int index) const { return m_frame[index].lightBlocked; }
    bool lightBeams() const { return m_settings.lightBeams; }
    float lightHubReach() const { return m_settings.lightHubReach; }
    float mirrorBeamRange() const { return m_settings.mirrorBeamRange; }
    float lensRange() const { return m_settings.lensRange; }    int teamWorkers(uint8 team) const { return m_workers[team]; }
    int teamJobs(uint8 team) const { return m_jobs[team]; }
    // Gun crew state (authority only).
    bool structureGunAlarm(int index) const { return m_frame[index].alarm > 0.0f; }
    bool structureGunAmmoReachable(int index) const { return m_frame[index].ammoReachable; }
    int structureGunCrew(int index) const { return m_frame[index].crew; }
    bool structureGunHomeReachable(int index) const { return m_frame[index].homeReachable; }
    // What a team's workers do now (HUD; authority only: a client has no walkers, so all counts but workers and jobs are 0).
    struct WorkerBreakdown
    {
        int workers = 0;    // all of them (the Beacon's + the Houses')
        int harvest = 0;    // out of a Lumberyard, a Quarry or a Farm, on its tiles
        int production = 0; // the other production jobs (hearth, ammo works, fabricator, constructor), as staffed
        int carrying = 0;   // on the road with goods or a cart
        int building = 0;   // with stone for a blueprint or a repair, or at work on one
        int guards = 0;     // armed (bow or staff), or on the way to an Armory / a Mage tower
        int crews = 0;      // a gun's crew
        int waiting = 0;    // on the road with nothing in hand: at a pickup, on the way to one, or on the way home
        int home = 0;       // the rest: free, at home
    };
    WorkerBreakdown workerBreakdown(uint8 team) const;
    int teamCarriers(uint8 team) const { return m_carrierCount[team]; } // workers out on the road (Carriers.cpp; the authority)
    bool structureOnRoad(int index) const { return touchesRoad(index); }
    float staffing(uint8 team) const { return m_jobs[team] > m_workers[team] ? (float)m_workers[team] / (float)m_jobs[team] : 1.0f; }
    void updateStaffing();
    float structureFuel(int index) const { return m_frame[index].state->store[1]; }
    float structureFuelCapacity(int index) const { return m_frame[index].state->capacity[1]; } // per instance (the tier)
    float structureFlowUtil(int index) const { return m_frame[index].state->flowUtil; }
    float structureMinerals(int index) const { return m_frame[index].state->store[2]; }
    float structureMineralCapacity(int index) const { return m_frame[index].state->capacity[2]; }
    float structureMunitions(int index) const { return m_frame[index].state->store[GoodMunitions]; }
    float structureMunitionCapacity(int index) const { return m_frame[index].state->capacity[GoodMunitions]; }
    float structureFood(int index) const { return m_frame[index].state->store[GoodFood]; }
    float structureFoodCapacity(int index) const { return m_frame[index].state->capacity[GoodFood]; } // per instance (a barracks: its unit's cost)
    float foodCapacityOf(EStructureType t) const
    {
        return t == EStructureType::Farm ? m_settings.harvestBuffer : t == EStructureType::MineralSilo ? m_settings.foodCapacity
            : t == EStructureType::House ? m_settings.houseFood : t == EStructureType::Base ? m_settings.foodBaseCapacity : 0.0f;
    }
    int structureHouseWorkers(int index) const { return houseWorkersOf(m_frame[index]); }
    // A hungry house: under a quarter of its food, with what is on its way. Fed before other work (Carriers.cpp).
    bool houseHungry(const Ref& ref) const
    {
        return ref.type == EStructureType::House && !ref.state->blueprint && ref.state->capacity[GoodFood] >= 1.0f
            && ref.state->store[GoodFood] + ref.goodsIncoming[GoodFood] < ref.state->capacity[GoodFood] * 0.25f;
    }
    // A hearth short of wood: under a quarter of its tank, with what is on its way, while its team's light stores are not full.
    bool hearthShort(const Ref& ref) const
    {
        return ref.type == EStructureType::Generator && !ref.state->blueprint && ref.state->team < GameMaxTeams && !m_lightFull[ref.state->team]
            && ref.state->capacity[1] >= 1.0f && ref.state->store[1] + ref.goodsIncoming[1] < ref.state->capacity[1] * 0.25f;
    }
    // A gun with no munition in it or on its way.
    bool gunOutOfAmmo(const Ref& ref) const
    {
        return isGunType(ref.type) && !ref.state->blueprint && (!ref.onShip || m_shipJoined)
            && ref.state->store[GoodMunitions] + ref.goodsIncoming[GoodMunitions] < 1.0f;
    }
    // An Ammo works short of stone, by its team's munitions need (m_ammoNeed).
    bool ammoWorksShort(const Ref& ref) const
    {
        if (ref.type != EStructureType::AmmoWorks || ref.state->blueprint || ref.state->team >= GameMaxTeams || ref.state->capacity[2] < 1.0f)
            return false;
        const float need = m_ammoNeed[ref.state->team];
        return need >= 0.25f && ref.state->store[2] + ref.goodsIncoming[2] < ref.state->capacity[2] * glm::max(need * 0.75f, 0.25f);
    }
    // A built Builder's hut under half of its stone store, with what is on its way.
    static bool builderShort(const Ref& ref)
    {
        return ref.type == EStructureType::Constructor && !ref.state->blueprint && ref.state->team < GameMaxTeams && ref.state->capacity[2] >= 1.0f
            && ref.state->store[2] + ref.goodsIncoming[2] < ref.state->capacity[2] * 0.5f;
    }
    // Takes its good by CART (a load up to "Cart load"), not as a walker's load: the Builder's hut's stone.
    static bool cartTaker(const Ref& ref, int good) { return good == 2 && ref.type == EStructureType::Constructor; }
    // Urgent needs, in this order: food, wood, munitions, stone (the carriers' feed search).
    static constexpr int c_urgentGoods[4] = { GoodFood, 1, GoodMunitions, 2 };
    bool urgentNeed(const Ref& ref, int good) const
    {
        return good == GoodFood ? houseHungry(ref) : good == 1 ? hearthShort(ref) : good == GoodMunitions ? gunOutOfAmmo(ref)
            : good == 2 && (ammoWorksShort(ref) || builderShort(ref));
    }
    // A house's workers when fed: its tier's "House workers". They eat "House food use / min per worker" each.
    int houseTierWorkersOf(const Ref& ref) const { return glm::max(tierPick(m_settings.houseTierWorkers, ref.state->tier, m_settings.houseWorkers), 0); }
    // A house's workers: all of them with food in it, one with none.
    int houseWorkersOf(const Ref& ref) const
    {
        const int workers = houseTierWorkersOf(ref);
        return ref.state->store[GoodFood] > 0.0f ? workers : glm::min(workers, 1);
    }
    // The guards an Armory (the Beacon too) arms, the mages a Mage tower does, by its tier.
    int guardsOf(const Ref& ref) const
    {
        return ref.type == EStructureType::MageTower ? tierPick(m_settings.mageTierCount, ref.state->tier, m_settings.mageCount)
            : ref.type == EStructureType::Armory ? tierPick(m_settings.armoryTierGuards, ref.state->tier, m_settings.armoryGuards)
            : m_settings.armoryGuards;
    }
    // A building's workers: its type's, a harvest building's by its tier ("Harvest workers").
    int workersNeededOf(const Ref& ref) const
    {
        return isHarvestType(ref.type) ? tierPick(m_settings.harvestTierWorkers, ref.state->tier, m_settings.workersHarvest) : workersNeeded(ref.type);
    }
    float munitionCapacityOf(EStructureType t) const
    {
        switch (t)
        {
        case EStructureType::Cannon:    return m_settings.cannonAmmoCapacity;
        case EStructureType::Ballista:  return m_settings.ballistaAmmoCapacity;
        case EStructureType::AmmoWorks: return m_settings.ammoWorksBuffer;
        case EStructureType::AmmoStore: return m_settings.ammoStoreCapacity;
        default:                        return 0.0f;
        }
    }
    float fuelCapacityOf(EStructureType t) const
    {
        switch (t)
        {
        case EStructureType::Generator:  return m_settings.generatorFuelTank;
        case EStructureType::FuelTank:   return m_settings.fuelTankCapacity;
        case EStructureType::MineralSilo: return m_settings.fuelTankCapacity;
        case EStructureType::Lumberyard: return m_settings.harvestBuffer;
        case EStructureType::Fabricator: return m_settings.internalBuffer;
        default:                         return 0.0f;
        }
    }
    float mineralCapacityOf(EStructureType t) const
    {
        switch (t)
        {
        case EStructureType::Quarry:       return m_settings.harvestBuffer;
        case EStructureType::Fabricator:   return m_settings.internalBuffer;
        case EStructureType::Constructor:  return m_settings.builderStore;
        case EStructureType::AmmoWorks:    return m_settings.ammoWorksBuffer;
        case EStructureType::MineralSilo:  return m_settings.mineralSiloCapacity;
        case EStructureType::Base:         return m_settings.mineralBaseCapacity;
        default:                           return 0.0f;
        }
    }
    float mineralCost(EStructureType type) const { return m_settings.costs[(int)type]; }
    // Hover card text of the build hotbar.
    oc::string describeType(EStructureType type) const;
    int affordableCount(EStructureType type, uint8 team = 0) const
    {
        const float cost = m_settings.costs[(int)type];
        return cost > 0.0f ? (int)(minerals(team) / cost) : 0;
    }
    float emitterReachOf(EStructureType t) const
    {
        return t == EStructureType::Bastion ? m_settings.bastionReach
             : t == EStructureType::Base ? m_settings.baseShieldReach : m_settings.emitterReach;
    }
    float placeRange() const { return m_settings.placeRange; }

    // ---- GRID PLACEMENT ----
    static constexpr float GridCellSize = 2.0f;
    static constexpr float WalkwayDeckHeight = 2.0f; // Walkway deck top over its ground
    static constexpr int footprintCellsOf(EStructureType t)
    {
        switch (t)
        {
        case EStructureType::FuelTank:
        case EStructureType::Generator:
        case EStructureType::Battery:
        case EStructureType::Bastion:
        case EStructureType::Turret:
        case EStructureType::Searchlight:
        case EStructureType::Solar:
        case EStructureType::Lumberyard:
        case EStructureType::Quarry:
        case EStructureType::Farm:
        case EStructureType::Fabricator:
        case EStructureType::Armory:
        case EStructureType::MageTower:
        case EStructureType::AmmoWorks:
        case EStructureType::House:
        case EStructureType::MedicStation:
        case EStructureType::MineralSilo: return 2;
        case EStructureType::Barracks:
        case EStructureType::Base:        return 3;
        default:                          return 1; // cables and crossings
        }
    }
    // Cells covered along X and Z. Square, except a Crossing: 3x1 along its facing.
    static glm::ivec2 footprintExtent(EStructureType t, const glm::quat& rot);
    static glm::vec3 snapToGrid(EStructureType type, const glm::vec3& groundPos);
    // ignoreCables: the unit-spawn probe - cables are walk-through, so a conveyor ring around a
    // barracks must not block its spawn points.
    bool cellsFree(EStructureType type, const glm::vec3& snappedGroundPos,
        const glm::quat& rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f), bool ignoreCables = false) const;
    // The sole occupant a crossing's middle may bridge (a plain cable, or another crossing's end cell). -1 = not bridgeable.
    int bridgeableAt(const glm::vec3& snappedGroundPos) const;
    // A crossing placement, validated with one relaxation cellsFree does not make: an END cell may hold a plain cable
    // of the crossing's OWN medium, which is replaced. `replace` names the segments to demolish first; own team only.
    struct CrossingPlan
    {
        bool valid = false;
        uint32 replace[2] = {}; // the two END cells' own-medium cables (0 = that end was empty)
    };
    CrossingPlan planCrossing(EStructureType type, const glm::vec3& snappedGroundPos,
        const glm::quat& rot, uint8 team) const;
    static float spawnHeightOf(EStructureType type); // the prefab box's HALF height (ghost preview)
    // A player or unit standing on the footprint. Separate from cellsFree, which also probes unit spawn points.
    static bool actorInFootprint(EStructureType type, const glm::vec3& snappedGroundPos);
    void setPlacementBounds(const glm::vec2& boundsMin, const glm::vec2& boundsMax)
    {
        m_boundsMin = boundsMin;
        m_boundsMax = boundsMax;
        m_hasBounds = true;
    }
    // Co-op impassable terrain: world rects (minX, minZ, maxX, maxZ) that no footprint may enter, checked like the bounds.
    void setTerrainBlocked(oc::vector<glm::vec4> rects) { m_terrainBlocked = oc::move(rects); }

    // ---- The sandbox world's ground (co-op on the procedural terrain) ----
    // Off (flat maps): ground is the y = 0 plane. On: heights are rays onto the terrain collider. Colliders exist only near the camera.
    void setTerrainGround(bool enabled) { m_terrainGround = enabled; }
    // The App's coarse terrain height, used where the ray finds no collider. Null = the fallback.
    using GroundSource = float (*)(float x, float z, float fallback);
    void setGroundSource(GroundSource source) { m_groundSource = source; }
    bool terrainGround() const { return m_terrainGround; }
    // The terrain height under (x, z); `fallback` where no collider is. coarse: use the coarse source first.
    float groundHeightAt(float x, float z, float fallback = 0.0f, bool coarse = false) const;
    enum class EGroundFit : uint8 { Ok, NoGround, Steep, Water, Blocked };
    // Can `type` stand at the snapped position? Samples must hit terrain, within "Max ground step (m)" of each other, and not
    // sit under water. outY = the lowest sample for a building (it sinks into the high side), the centre for a cable piece.
    EGroundFit groundFit(EStructureType type, const glm::vec3& snappedGroundPos, const glm::quat& rot, float& outY) const;
    static const char* groundFitReason(EGroundFit fit);

    // ---- CONSTRUCTION (server) ----
    float takeStoredMinerals(const glm::vec3& pos, float radius, uint8 team, float amount);
    float fundNearbyBlueprint(const glm::vec3& pos, float radius, uint8 team, float amount,
        bool includeRepairs = false, float repairHealCap = FLT_MAX, bool byPlayer = false);
    // The structure fundNearbyBlueprint would pay: the nearest own blueprint (or damaged one with includeRepairs) that
    // rubbleBlocked lets through. -1 = none.
    int findBuildTarget(const glm::vec3& pos, float radius, uint8 team, bool includeRepairs, bool byPlayer) const;
    // repairHealCap: the most health this call gives a BUILT structure. byPlayer: rubble also blocks with enemies near.
    float investMaterials(const Ref& s, float amount, float repairHealCap = FLT_MAX, bool byPlayer = false);
    float constructorRange() const { return m_settings.constructorRange; }

    // Walk height over a built Walkway deck (not its stairs) in the cell under pos: outY includes the deck's tilt.
    bool walkwayDeckTop(const glm::vec3& pos, float& outY) const;
    // Guard arrows of this tick (tickCarriers): the match draws them and clears the list.
    // A DRAWN arrow (the look only: the hit is an ArrowHit). Not to be mixed up with GuardAim (a guard's planned shot) or
    // CannonShot (a gun's launch).
    struct GuardArrow { glm::vec3 from, to; float arc; }; // arc: the arrow's height over the straight line at its middle (m)
    oc::vector<GuardArrow>& guardArrows() { return m_guardArrows; }
    // Shots of the guns (tickCannons): a launch (muzzle and velocity) that the match turns into a projectile, then clears the list.
    enum class EShotKind : uint8 { Shell, Bolt, Fireball };
    // power / pierce: the gun's tier (a shell's damage and splash x power; a bolt's units, 0 = the prefab's).
    struct CannonShot { glm::vec3 from, velocity; uint8 team; EShotKind kind = EShotKind::Shell; float power = 1.0f; uint8 pierce = 0; };
    oc::vector<CannonShot>& cannonShots() { return m_cannonShots; }
    // THE GUNS run in their components (GameStructureComponent::tickGun, the parallel entity pass): this stamps each gun's
    // crew for the pass and turns last pass's shots (takeGunShotRequests) into cannonShots.
    void tickCannons(float deltaSec);
    oc::vector<GameStructureComponent::GunShotRequest> m_gunShotScratch;
    // A gun's placed facing: its rotation without the gun's turn.
    static glm::quat cannonFacingRot(const Ref& r)
    {
        return isGunType(r.type) ? r.entity->rot * glm::angleAxis(-r.state->gun.aim, glm::vec3(0.0f, 1.0f, 0.0f)) : r.entity->rot;
    }
    // Turns the gun toward its aimGoal ("Turn rate (deg/s)"): the mirror's (the authority's turn is the component's).
    static void turnCannon(Ref& r, float deltaSec) { GameStructureComponent::turnGun(*r.entity, r.state->gun, deltaSec); }
    // Ammo store blasts this tick (tickDamage): the match shows the flash and clears the list. The damage is already done.
    struct Blast { glm::vec3 pos; float radius; };
    oc::vector<Blast>& blasts() { return m_blasts; }
    // A Cannon's stand height: the road or walkway deck top in its cell. false = the ground.
    bool cannonStandY(const glm::vec3& snappedGround, float& outY) const;

    // ---- The ship's structures (Ship.md) ----
    // Flying: out of the world (no cells, collider off, invulnerable). Landed: joined to the world grid.
    // Authority only: clients see no ship and get none of these.
    void setShipPose(bool exists, const glm::vec3& pos, const glm::quat& rot, bool landed);
    // The ship's deck (its type's layout). Set at its spawn, before any ship structure is placed or loaded.
    void setShipLayout(const ShipLayout& layout) { m_shipLayout = &layout; }
    const ShipLayout& shipLayout() const { return *m_shipLayout; }
    void tickShipStructures(); // the poses, and the join / leave edges of a landing / take-off
    // Changes when shipColliderBoxes changes: GameMatch rebuilds the ship's body then.
    uint32 shipRevision() const { return m_shipRevision; }
    void shipColliderBoxes(oc::vector<GameShip::Box>& out) const; // empty while landed
    bool structureOnShip(int index) const { return m_frame[index].onShip; }
    bool shipJoined() const { return m_shipJoined; } // the ship's structures are in the world (it has landed)
    // Open rail sides of a landed ship rail in WORLD axes (bit 0 +X, 1 -X, 2 +Z, 3 -Z).
    uint8 railWorldSides(const Ref& s) const;
    // A ship-local ground point snapped to the deck's tiles for `type` (snapToGrid's rule, in ship space).
    static glm::vec3 snapToDeck(EStructureType type, const glm::vec3& local) { return snapToGrid(type, local); }
    // Can `type` stand at the snapped ship-local point (on the deck, off the helm, free of other ship structures)?
    bool deckCellsFree(EStructureType type, const glm::vec3& snappedLocal) const;
    // turn: a rotated placement's facing on the deck, in eighths of a turn relative to the ship (the Cannon).
    void queueShipPlaceRequest(EStructureType type, const glm::vec3& snappedLocal, uint8 team, int turn = 0);
    // The ship's world pose of a ship-local point (setShipPose's pose).
    glm::vec3 shipToWorld(const glm::vec3& local) const { return m_shipPos + m_shipRot * local; }
    // The rails on the edge tiles that have none yet (the start, after a load).
    void ensureShipRails(uint8 team = 0);
    // Can the ship land with its centre at `centre` (a tile corner) and `turns` quarter turns? Checks only the structures' cells.
    bool shipLandingClear(const glm::vec3& centre, int turns) const;

private:
    // The ship-local tile of a world cell (landed: the inverse of the quarter-turn pose); false = no deck tile there.
    bool worldCellOnDeck(int cx, int cz) const;
    void placeShipStructure(EStructureType type, const glm::vec3& local, uint8 team, int turn); // the ship request's validation + spawn
    int spawnShipStructure(uint32 id, EStructureType type, const glm::vec3& local, uint8 team, bool built, int turn = 0);
    // A ship structure's world rotation: the ship's, turned by its own shipTurn (a Cannon).
    glm::quat shipStructureRot(const Ref& r) const
    {
        return m_shipRot * glm::angleAxis((float)r.shipTurn * glm::quarter_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
    }
    void shipJoin(const Ref& s);  // into the world (landed)
    void shipLeave(const Ref& s); // out of it (aloft)
    void applyRailSides(const Ref& s); // a ShipRail's rail pieces: the sides of its tile that face off the deck
    void buildRailBody(const Ref& s);  // a ShipRail's collider (none aloft or as rubble)
    // Rail pieces of a rail tile in ship space: (centre, half) per open side.
    int railPieces(const glm::vec3& tileLocal, glm::vec3 (&centres)[4], glm::vec3 (&halves)[4]) const;
    // Gangways (landed): stairs from each entrance to the ground, with their cells as road (m_gangwayRoad: cell -> height).
    // Built at the landing edge, gone at take-off.
    struct Gangway
    {
        oc::vector<EntityPtr> steps;
        PhysicsBody body;
    };
    Gangway m_gangways[8]; // one per entry of the layout's entrances
    oc::unordered_map<uint64, float> m_gangwayRoad;
    // > 0: no ground collider was found under a flight (not built yet). tickShipStructures retries the stairs as it counts down.
    int m_gangwayRetry = 0;
    void buildGangways();
    void clearGangways();
    const ShipLayout* m_shipLayout = &GameShip::layoutOf(EShipType::Skiff);
    bool m_shipExists = false;
    bool m_shipLanded = false;
    bool m_shipJoined = false; // the ship structures are in the world (the last tickShipStructures saw it landed)
    // Landed deck's world cells (inclusive, one cell of margin). A quick reject for the road search and roadAt.
    glm::ivec2 m_deckCellMin{ 0 }, m_deckCellMax{ -1 };
    bool nearDeck(int cx, int cz) const
    {
        return cx >= m_deckCellMin.x && cx <= m_deckCellMax.x && cz >= m_deckCellMin.y && cz <= m_deckCellMax.y;
    }
    glm::vec3 m_shipPos{ 0.0f };
    glm::quat m_shipRot{ 1.0f, 0.0f, 0.0f, 0.0f };
    uint32 m_shipRevision = 0;

    oc::vector<GuardArrow> m_guardArrows;
    oc::vector<CannonShot> m_cannonShots;
    oc::vector<Blast> m_blasts;
    void ammoBlast(const Ref& s); // tickDamage: an Ammo store dies with munitions in it
    struct Node
    {
        EntityPtr entity;
        glm::vec3 pos{ 0.0f };
        ENodeType type = ENodeType::Mineral;
    };
    struct PlaceRequest
    {
        EStructureType type;
        glm::vec3 pos;
        glm::vec3 facing{ 0.0f };
        uint8 team = 0;
        bool ship = false; // pos is a ship-local ground point on the deck
        int turn = 0;      // ship: a rotated placement's turn on the deck (eighths, relative to the ship)
    };
    struct RouteRequest
    {
        uint32 id = 0;
        oc::vector<glm::vec3> points;
        uint8 team = 0;
    };
    struct UnitTypeRequest
    {
        uint32 id = 0;
        uint8 unitType = 0;
        uint8 team = 0;
    };
    // Each built house links to the nearest own-team barracks in the link radius. Derived on every instance.
    void linkHouses();

    GameStructureComponent* stateById(uint32 id)
    {
        const int index = structureIndexById(id);
        return index >= 0 ? m_frame[index].state : nullptr;
    }
    void placeStructure(EStructureType type, const glm::vec3& groundPos,
        const glm::vec3& facing, uint8 team);
    void stockBase(const Ref& base); // a Base starts to work: the war chest and a full light store
    void spendMinerals(uint8 team, float amount); // drains the team's Silos first, the Base last
    // The one placement path: spawns the prefab, stamps the component, registers into the frame.
    // Returns the frame index or -1. rot = authored orientation (a crossing's facing).
    int spawnStructure(uint32 id, EStructureType type, const glm::vec3& pos, const glm::quat& rot,
        uint8 team, bool built, bool insert = true, bool onShip = false); // insert: into the cell hash (a ship structure aloft: no)
    void destroyStructureAt(size_t index); // deregister (removeStructureBookkeeping) + drop the world's ref
    void removeStructureBookkeeping(size_t index); // unlink, erase + reindex, fire GRm
    // Footprint tops changed: the snow site map traces them again. hide = the snow caps there go at once. Not for ship structures.
    void invalidateSnowSite(const Ref& s, bool hide) const;
    void applyStructureTint(const Ref& s);
    void applyDemolishRequest(uint32 id, uint8 team);
    // The tiers (Tiers.cpp): the requests, the stone into an upgrade site (investMaterials), the tier's look and collider.
    struct UpgradeRequest { uint32 id = 0; uint8 team = 0; bool cancel = false; };
    void applyUpgradeRequest(const UpgradeRequest& request); // one structure: start or cancel its upgrade site
    float payUpgrade(const Ref& s, float amount);
    void setTier(const Ref& s, uint8 tier);
    void applyTierLook(const Ref& s);  // the prefab's TierN / TierNOnly children
    void buildTierBody(const Ref& s);  // the collider over the type's own: TierStep per tier
    void stampTuning(const Ref& s); // capacities + machine variant (per tick - tweaks stay live)
    void tickProduction(float deltaSec); // income, fuel burn, consumer drain, emitter ramps
    void tickDamage(float deltaSec);     // death sweep + strainable marks
    void tickConstructors(float deltaSec);
    oc::vector<int> m_builderPick; // tickConstructors' parallel pre-pass: each Builder's hut's target (roster index, -1 = none)
    // The Builder's huts on a mirror: the same pick and turn from the mirrored roster (the stone is the authority's).
    void mirrorConstructors(float deltaSec);
    // Turns the hut's crystal toward its target at "Constructor turn speed (deg/s)"; true = it points at it.
    bool turnBuilderHead(Ref& hut, const glm::vec3& target, float deltaSec) const;
    // Every instance, every frame: the aim heads (Ref::head) and the Builder's huts' stone streams.
    void poseAimHeads();
    void drawBuilderStreams() const;
    // Every c_rubbleCheckPeriod: rubbleUnsafe of each pile, one sphere query each (per-search queries were too slow with much rubble).
    void refreshRubbleSafety(float deltaSec);
    float m_rubbleCheckTimer = 0.0f;
    // ---- Light on beams (Light.cpp, BeamLight.md) ----
    void rebuildLightLinks();
    void tickLight(float deltaSec);
    // Levels one network, m_lightNet[begin, end), as one pool. The flow on each tree link goes to m_lightPoolMoved.
    void levelLightNet(size_t begin, size_t end, float deltaSec);
    struct LightNetNode { uint32 id; int parent; }; // parent: an index into m_lightNet, -1 = a network's root
    oc::vector<LightNetNode> m_lightNet; // every network's hubs, each a tree in breadth-first order from its root
    oc::vector<float> m_lightPoolMoved;  // per roster index, this tick: the light on the hub's link to its parent
    // Draws each moving link's glow as a beam card.
    void drawLightLinks(float deltaSec) const;
    struct BeamCandidate { const Ref* ref; glm::vec3 a, b; float power, score, wasLit; };
    mutable oc::vector<BeamCandidate> m_beamScratch; // drawLightLinks' per-frame list (kept for its capacity)
    // Searchlight cones into GameUnitParams::lightCones, and one SpotLight each. Every instance, every frame.
    void publishSearchlights() const;
    bool lightLineClear(const Ref& from, const Ref& to) const;
    glm::vec3 beamPointOf(const Ref& ref) const; // a beam's end on a building: the centre of its crystal
    float m_lightLinkTimer = 0.0f;
    size_t m_lightLinkCount = 0; // the roster size of the last derivation: a change re-derives at once
    // ---- The wards (Wards.cpp, Wards.md) ----
    // rebuildWardLinks: the segments each ward covers (Ref::wardOf), about twice a second and when the roster size changes.
    // updateWardLatches: an emptied ward stays off until "Restart at".
    void rebuildWardLinks();
    void updateWardLatches();
    void tickWards(float deltaSec);
    void updateWardLooks(bool authority);
    void tickWardLinks(float deltaSec, bool authority); // the timers of the two derivations above (the authority's tick and the mirror's)
    static void clearWardPieces(const Ref& s);
    bool wardActive(uint32 wardId) const; // the ward stands built, is not latched off and its store holds light
    float m_wardLinkTimer = 0.0f;
    float m_wardLookTimer = 0.0f;
    size_t m_wardLinkCount = 0;
    // ---- The walkers: carriers (Carriers.cpp), guards (Guards.cpp), their road (RoadGraph.cpp); authority ----
    static constexpr int RoadSearchMaxCells = 4096;  // a road search visits at most this many cells
    static constexpr float WalkHeight = 0.1f;        // a walker's feet over the road cell's height
    static constexpr glm::ivec2 CellNeighbours[4] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } }; // +X -X +Z -Z
    static constexpr const char* CarrierPrefab = "Entities/Game/carrier.pre"; // a carrier's and a harvest worker's look
    // A walker's state (Walker::state).
    enum EWalkerState : uint8
    {
        Walker_ToJob,      // walking to its job's pickup, empty
        Walker_Waiting,    // at the pickup
        Walker_Delivering, // loaded, walking to the target
        Walker_Returning,  // walking back to the pickup (with what the target did not take)
        Walker_Home,       // walking home; it leaves the road there
        Walker_Working,
        // Guard states (the job is an alarmed Armory)
        Walker_GuardToArmory,
        Walker_GuardToPost,
        Walker_Guarding,
        // Crew states (the job is an alarmed Cannon)
        Walker_CrewToCannon,
        Walker_Crewing,
        Walker_CrewFetch,     // targetId: the Ammo store / works
        Walker_CrewBring,
    };
    static constexpr bool isGuardState(uint8 s) { return s >= Walker_GuardToArmory && s <= Walker_Guarding; }
    static constexpr bool isCrewState(uint8 s) { return s >= Walker_CrewToCannon; }
    // A guard's or a mage's aim: its victim (none: no target in sight), and for an arrow the lead-aimed point and the arc.
    struct GuardAim
    {
        GameUnitComponent* victim = nullptr;
        Entity* entity = nullptr;
        glm::vec3 victimPos{ 0.0f }, aim{ 0.0f };
        float arc = 0.0f;
    };
    // Walkers carry wood and stone over the ROAD (Carriers.md).
    struct Walker
    {
        EntityPtr entity;            // carrier.pre
        oc::vector<glm::vec3> path;  // the current leg: road cell centres, in walking order
        float along = 0.0f;          // metres walked on the leg
        float load = 0.0f;           // goods carried
        float wait = 0.0f;           // seconds to the next search (waiting)
        float idle = 0.0f;           // seconds waited with nothing to carry
        float noTarget = 0.0f;       // a guard: seconds at its posts with nothing to shoot ("Guard leaves with no target")
        uint32 homeId = 0;           // its House / Beacon
        uint32 jobId = 0;            // the building it carries FROM
        uint32 targetId = 0;         // the building the load goes to
        uint8 good = 1;              // the store index it carries: 1 = wood, 2 = stone
        uint8 state = 0;             // EWalkerState
        uint8 work = 0;              // ECarrierWork: what its load is for
        bool cart = false;           // pulls the CART on this trip: a Transport trip, or a cart load to a cartTaker
        bool dismissed = false;      // its worker is needed elsewhere: it walks home when it is next idle
        bool guard = false;          // its entity is guard.pre / mage.pre (it is armed): setGuardLook
        bool mage = false;           // its job is a Mage tower: armed with a staff, not a bow
        uint8 team = 0;              // its house's team
        // THE SHOT, precomputed in parallel for a guard due to shoot this tick (planGuardShot; the search's rays).
        bool shotPlanned = false;
        GuardAim plannedShot;
    };
    oc::vector<Walker> m_walkers;
    // A walker's next position on its path after `distance` more metres; true = at the path's end.
    static bool walkerStep(const Walker& w, const glm::vec3& here, float distance, glm::vec3& outPos, glm::vec3& outDir);

    // ---- The road (RoadGraph.cpp): what a cell offers a walker, the road graph, the road searches ----
    // throughGates: a built gate with road on two opposite sides counts as road. Off for that test, so two gates do not ask each other.
    bool roadAt(int cx, int cz, float& outY, bool throughGates = true) const;
    bool touchesRoad(int index) const;
    bool walkwayDeckAt(int cx, int cz) const;
    bool wardAt(int cx, int cz) const; // a built walkable tower (a ward or the Watch post)
    bool watchPostAt(int cx, int cz) const; // a built Watch post: the guards' first post
    // A walkable tower's top as a deck origin height (roadAt's terms).
    float wardTopY(const Ref& w) const { return w.entity->pos.y + typeTopOffset(w.type) + tierLift(w); } // (+ its tier's blocks)
    bool railEdgeBetween(int ax, int az, int bx, int bz) const; // a landed ship's rail piece between two neighbour cells
    // One breadth-first search over the road cells, from a footprint (fromStructure >= 0) or a cell. goal(roster index):
    // 2 = take it (the search ends), 1 = keep as the fallback, 0 = no. Returns the roster index (-1 = none) and the path.
    int roadSearch(int fromStructure, glm::ivec2 fromCell, const oc::function<int(int)>& goal, oc::vector<glm::vec3>& outPath) const;
    // Like roadSearch, but takes the building of the lowest cost. cost < 0 = not a candidate.
    int roadSearchBest(int fromStructure, glm::ivec2 fromCell, const oc::function<float(int, int)>& cost, oc::vector<glm::vec3>& outPath,
        int maxSteps = INT_MAX) const;
    // Road cells as nodes with four links. Rebuilt on the first search after the layout changes (m_layoutVersion).
    struct RoadNode
    {
        int cx, cz;
        float y;           // roadAt's height
        int next[4];       // the road node through each side (-1 = none, or a ship's rail between)
        int touches[4][2]; // roster indices of the structures in that neighbour cell, occupant and under-cable (-1 = none)
    };
    struct RoadVisit { int node, parent, steps; }; // node -1: the search's own start cell
    struct RoadSearchScratch
    {
        oc::vector<uint32> stamp; // == gen: visited in this search
        uint32 gen = 0;
        oc::vector<RoadVisit> open;
    };
    void ensureRoadGraph() const;
    void roadLinks(int cx, int cz, RoadNode& node) const; // node.next / touches of the cell (m_roadNodeAt must be complete)
    mutable oc::vector<RoadNode> m_roadNodes;
    mutable oc::unordered_map<uint64, int> m_roadNodeAt; // cellKey -> road node
    mutable uint64 m_roadGraphVersion = UINT64_MAX;
    // A search's scratch: two depths (a search may run one inside its cost) and a path. Main uses m_roadContext; a parallel
    // job installs its own in t_roadContext (pinned by a ThreadLocalScope: a road search never waits), which roadSearchBest
    // takes first.
    struct RoadSearchContext
    {
        RoadSearchScratch scratch[2];
        int depth = 0;
        oc::vector<glm::vec3> path;
    };
    mutable RoadSearchContext m_roadContext;
    static inline thread_local RoadSearchContext* t_roadContext = nullptr;
    uint64 m_layoutVersion = 0;
    void markLinksDirty() { m_linksDirty = true; ++m_layoutVersion; } // a structure came, went, was built or fell
    // The occupied ground cells to the renderer (Renderer::setGroundCovers: no grass, no clutter there) when the layout changed.
    void pushGroundCovers();
    uint64 m_groundCoversLayout = UINT64_MAX; // m_layoutVersion at the last push

    // ---- The guards and the crews (Guards.cpp): walkers too (Armory.md, Munitions.md) ----
    // Alarmed, built Armory (or Mage tower) of `team` with fewer guards than wanted.
    bool guardWanted(int index, uint8 team) const;
    // A guard's post by road from fromCell, scored as in Armory.md; outPath = the walk there. self: the walker (its own post is free).
    bool guardPost(glm::ivec2 fromCell, int armoryIdx, size_t self, oc::vector<glm::vec3>& outPath) const;
    void setGuardLook(Walker& w, bool guard); // swaps the walker's entity: carrier.pre <-> guard.pre / mage.pre
    // A guard's aim from `here` (read-only: the target search with its sight rays, the arrow's lead and arc).
    GuardAim planGuardShot(const Walker& w, const glm::vec3& here, glm::ivec2 hereCell, uint8 team) const;
    // Nearest living enemy of `team` within `radius` (flat); null = none. sightFrom: the unit must also be in sight of that
    // point (sightClear, with overLowWalls).
    GameUnitComponent* nearestEnemyUnit(const glm::vec3& pos, float radius, uint32 team, glm::vec3& outPos,
        const glm::vec3* sightFrom = nullptr, Entity** outEntity = nullptr, bool overLowWalls = false) const;
    // THE LINE OF FIRE: clear from `from` to `to`; overLowWalls: a wall-like piece under from's height is shot over.
    bool sightClear(const glm::vec3& from, const glm::vec3& to, bool overLowWalls) const;
    float wallTopAt(int cx, int cz) const; // the top of the wall-like pieces in a cell (-FLT_MAX none, FLT_MAX another building)
    // Whether any living enemy unit is within `radius` (flat). outPos: its place.
    bool anyEnemyUnit(const glm::vec3& pos, float radius, uint32 team, glm::vec3* outPos = nullptr) const;
    bool guardDeckAt(int cx, int cz) const; // a Walkway deck, a ward's top, or a landed ship's rail tile: no clear line needed
    float watchPostRangeAt(int cx, int cz) const; // a guard's reach x there (a Watch post's, by its tier; 1 elsewhere)
    // Guard arrows in flight (authority): the hit is a hitscan that lands when the drawn arrow arrives. A removed victim is skipped.
    struct ArrowHit { EntityPtr victim; float damage; float timeLeft; };
    uint32 m_guardShotSeed = 0; // counts the guards' shots (a look only)
    oc::vector<ArrowHit> m_arrowHits;
    void tickArrowHits(float deltaSec);
    float arrowArc(const glm::vec3& from, const glm::vec3& to) const; // the arrow's drawn arc: over a wall in the way
public:
    // Flight time of a guard arrow from -> to on its drawn arc (arrowArc). The same on every role: NpcSystem draws the arrow
    // for that long, and the authority lands the hit after it.
    static float arrowFlightTime(const glm::vec3& from, const glm::vec3& to, float arc = 0.0f)
    {
        constexpr int c_chords = 8;
        const glm::vec3 span = to - from;
        float length = 0.0f;
        glm::vec3 prev = from;
        for (int s = 1; s <= c_chords; ++s)
        {
            const float t = (float)s / (float)c_chords;
            const glm::vec3 next = from + span * t + glm::vec3(0.0f, 4.0f * arc * t * (1.0f - t), 0.0f);
            length += glm::distance(prev, next);
            prev = next;
        }
        const float gravity = glm::max(-Globals::settings.physics.gravity.y * Globals::settings.game.structures.guardArrowGravity, 0.1f);
        return glm::max(glm::max(length / glm::max(Globals::settings.game.structures.guardArrowSpeed, 1.0f),
                                 std::sqrt(8.0f * glm::max(arc, 0.0f) / gravity)), 0.05f);
    }
private:
    // Alarmed, built gun of `team` with fewer crew than wanted, that can fire (ammoReachable).
    bool crewWanted(int index, uint8 team) const;
    // Nearest munitions source for a crew, by road from a structure (fromStructure >= 0) or from fromCell; -1 = none.
    int crewAmmoSource(int fromStructure, glm::ivec2 fromCell, uint8 team, oc::vector<glm::vec3>& outPath) const;

    // ---- The carriers (Carriers.cpp, Carriers.md) ----
    int m_carrierCount[GameMaxTeams] = {}; // walkers on the road per team (the HUD)
    float m_carrierPassTimer = 0.0f;       // the ~1 s dispatch: the team's free workers go out, the extra ones are called back
    void tickCarriers(float deltaSec);
    // THE DISPATCH (~1 s): the team's workers are ONE POOL. Extra walkers are dismissed; free workers go to the open jobs,
    // most urgent first, each from the nearest House or Beacon on the job's road (one search per job, from the job).
    void carrierDispatch();
    struct DispatchCandidate { uint8 kind; float cost; int index; };
    oc::vector<DispatchCandidate> m_dispatchCandidates;
    // THE READINESS SLICE (every frame): a share of the roster, so each structure is checked about once a second without a
    // spike - the guns' and armories' alarm, sendReady, buildReady, repairReady, transportReady (each a road search).
    void carrierReadySlice(float deltaSec);
    // One SEARCH of the slice (a parallel task): a gun's or an armory's checks, or one search for a good (found / urgent out).
    struct ReadyTask
    {
        enum : uint8 { Gun, Armory, Send, Cart, Build, Repair };
        int index = -1;
        uint8 kind = Gun;
        uint8 good = 0;
        bool found = false;
        bool urgent = false;
    };
    oc::vector<ReadyTask> m_readyTasks;
    void runReadyTask(ReadyTask& task, oc::vector<glm::vec3>& scratch);
    oc::vector<int> m_readySlice;                    // this frame's structures (roster indices)
    int m_readyCursor = 0;
    bool m_readyBlueprintWaits[GameMaxTeams] = {}; // the slice's team gates, refreshed when a cycle starts
    bool m_readyRepairWaits[GameMaxTeams] = {};
    int m_readyStorages[GameMaxTeams][GameStructureComponent::NumStores] = {};
    bool m_buildFoundCycle[GameMaxTeams] = {}; // build work found in the cycle so far
    bool m_buildFoundLast[GameMaxTeams] = {};  // ... in the last whole cycle (repair waits while either is set)
    oc::vector<RoadSearchContext> m_readyContexts; // one per parallel chunk
    // What a load is for, in the order a walker takes work: Goods, Build, Repair; Transport = a cart between two storages.
    // Feed is a search only (food for a house with none); the trip itself is a Goods trip.
    enum ECarrierWork : uint8 { CarrierWork_Goods, CarrierWork_Build, CarrierWork_Repair, CarrierWork_Transport, CarrierWork_Feed };
    // Cart load of `good` from storage sourceIdx to targetIdx, evening out their fills (at most a cart). 0 = no trip.
    float transportAmount(int sourceIdx, int targetIdx, int good) const;
    // A harvest building's own good leaves only as a cart, from a full store to a storage.
    static bool isHarvestGood(EStructureType t, int good) { return isHarvestType(t) && good == areaGoodOf(harvestAreaOf(t)); }
    bool carrierAccepts(int sourceIdx, int targetIdx, int good, bool consumersOnly, int work, bool& isConsumer) const;
    // Stone a blueprint still needs (repairNeed: the same for a damaged structure), less what walkers already carry to it.
    float blueprintNeed(const Ref& ref) const;
    float repairNeed(const Ref& ref) const;
    // Where a load of `good` from sourceIdx goes: the NEAREST taker by road, a consumer or a storage alike.
    int findRoadTarget(int sourceIdx, int fromStructure, glm::ivec2 fromCell, int good, bool consumersOnly, int work,
        oc::vector<glm::vec3>& outPath) const;
    // Another storage of the team that holds a load of `good` within maxSteps of the consumer by road.
    bool nearerStorage(int consumerIdx, int sourceIdx, int good, int maxSteps) const;
    bool carrierSendGood(int index, int good, bool& consumersOnly) const; // does it have a load of `good` to send?
    bool carrierHoldsStone(int index) const;                              // stone a walker can take to a blueprint
    // Cost of a building as a walker's job (its road cells on the walk there). -1 = no job for a walker.
    float carrierJobCost(int index, uint8 team) const;
    // THE NEAR-STORAGE FIELD per team and good, for this tick (m_carrierTick): ONE breadth-first search from every storage
    // that can send a load of the good, keeping the two nearest DISTINCT storages (roster index) and their road steps at each
    // road node. nearerStorage reads it at the road cells around a consumer.
    struct NearField
    {
        uint32 tick = UINT32_MAX;
        uint64 graph = UINT64_MAX;     // m_roadGraphVersion it was built on
        oc::vector<int> source[2];     // per road node: the nearest / second nearest storage (-1 none)
        oc::vector<int> steps[2];
        struct Open { int node, source, steps; };
        oc::vector<Open> open;         // the search's queue (kept)
    };
    mutable NearField m_nearFields[GameMaxTeams][GameStructureComponent::NumStores];
    const NearField& nearField(uint8 team, int good) const;
    uint32 m_carrierTick = 0;

    // ---- CELL OCCUPANCY + DERIVED LINKS ----
    // One entry per occupied cell. id = the primary occupant; underId = the cable passing under a crossing's middle.
    struct CellEntry
    {
        uint32 id = 0;
        uint32 underId = 0;
    };
    static uint64 cellKey(int cx, int cz) { return (uint64)(uint32)cx << 32 | (uint32)cz; }
    // Visit every (cx, cz) cell of a footprint at the snapped position.
    template <typename Fn>
    static void forEachFootprintCell(EStructureType type, const glm::vec3& pos, const glm::quat& rot,
        Fn&& fn)
    {
        const glm::ivec2 ext = footprintExtent(type, rot);
        const int bx = (int)std::lround(pos.x / GridCellSize - (float)ext.x * 0.5f);
        const int bz = (int)std::lround(pos.z / GridCellSize - (float)ext.y * 0.5f);
        for (int dz = 0; dz < ext.y; ++dz)
            for (int dx = 0; dx < ext.x; ++dx)
                fn(bx + dx, bz + dz);
    }
    void insertCells(const Ref& s);   // spawn seam (also demotes an under-cable below a crossing)
    void eraseCells(const Ref& s);    // remove seam (promotes the under-cable back to primary)
    // What a footprint must clear before the per-cell occupancy walk (bounds, terrain rects, node ground). Shared by cellsFree and planCrossing.
    bool footprintAreaClear(EStructureType type, const glm::vec3& p, const glm::quat& rot) const;
    // (cx, cz) is the raised MIDDLE cell of the crossing at frame index `index`.
    bool isCrossingCenter(int index, int cx, int cz) const;
    // The occupant at frame index `index` may pass UNDER a crossing's middle at (cx, cz): a plain
    // cable, or a crossing whose END cell this is - an end counts as cable for bridging.
    bool isBridgeable(int index, int cx, int cz) const;
    // The BUILT cable segment on a cell: the primary occupant, or the under-cable beneath a crossing.
    int cableSegmentAt(int cx, int cz, bool builtOnly = true) const;
    // Rebuilds the cable transport networks from cable adjacency (dirty-gated, main thread), then the node graph the
    // transport job runs on. Cable fills survive a rebuild by structure id.
    void rebuildNetworks();
    void updateArms(const Ref& s); // enable the arm children pointing at connected neighbours
    void updateWalkway(const Ref& s); // a Walkway's deck or stairs piece, by its neighbours (and the deck's tilt)
    int8 walkwayModeOf(const Ref& s) const; // -2 no piece (a blueprint), -1 the deck, 0..3 stairs toward +X, -X, +Z, -Z
    uint8 walkwayLaddersOf(const Ref& s) const; // a deck's ladder sides (Ref::walkLadders)
    void dropWalkPieces(const Ref& s);          // removes the deck / stairs, legs, support and ladder entities
    // THE WALK LEVEL of a road piece cell: 0 a road piece on the ground, tier + 1 a walkway; -1 none.
    int walkLevelAt(int cx, int cz) const;
    oc::vector<Ladder> m_ladders;
    oc::unordered_set<uint64> m_ladderEdges; // ladderEdgeKey of each ladder's two cells
    static uint64 ladderEdgeKey(int ax, int az, int bx, int bz);
    bool ladderBetween(int ax, int az, int bx, int bz) const { return !m_ladderEdges.empty() && m_ladderEdges.count(ladderEdgeKey(ax, az, bx, bz)) != 0; }
    void ladderEnds(const Ref& s, int side, glm::vec3& top, glm::vec3& bottom) const;
    // THE ROAD STEP: two neighbour road cells join when their heights (roadAt) are within c_roadMaxRise, or a ladder joins
    // them - a walker climbs no more than one level without one. A rail edge never joins.
    static constexpr float RoadMaxRise = 3.0f;
    bool roadStepOpen(int ax, int az, float ay, int bx, int bz, float by) const
    {
        return !railEdgeBetween(ax, az, bx, bz) && (glm::abs(ay - by) <= RoadMaxRise || ladderBetween(ax, az, bx, bz));
    }
    // A road path's climbs: between two points more than a step apart in height, the walker walks to the shared cell
    // edge, goes straight up or down there (a ladder, a ward's side), and walks on.
    static void addClimbPoints(oc::vector<glm::vec3>& path);
    void solveWalkwayDecks(); // every deck's tilt (Ref::walkLiftWant / walkSlopeWant), after the walkWant pass
    // A Walkway deck's walk height at a point of its cell (origin height plus the tilt).
    static float walkwayDeckY(const Ref& r, const glm::vec3& at)
    {
        return r.entity->pos.y + r.walkLift + glm::dot(r.walkSlope, glm::vec2(at.x - r.entity->pos.x, at.z - r.entity->pos.z));
    }

    // ---- The cable transport (Transport.cpp, Transport.md) ----
    // Whole cells move over the cables: no atomics, no entity walk. Node adjacency is CSR; each adjacency slot knows its reverse slot.
    struct TransportNode
    {
        uint32 structureId = 0;    // the cable/crossing this node is - or the bridged building's id
        uint32 adjFirst = 0, adjCount = 0;
        uint32 slotFirst = 0, slotCount = 0; // the building slots on this (junction) node
        uint32 rateFp = 0;         // out budget per SUB-STEP, 1/1024 cell (junctions: x degree)
        uint32 carryFp = 0;        // fractional budget carried between sub-steps
        uint16 fill = 0;           // cells held - may transiently exceed the segment capacity (soft)
        uint16 moved = 0;          // cells that left this node last tick (gauge)
        float movedAvg = 0.0f;     // cells/s, EMA over ~2 s of `moved` (the label's throughput)
        uint16 run = 0;
        uint8 medium = 0;
        uint8 junction = 0;        // a building's port node: never saved or mirrored
        uint8 rotate = 0;          // integer-remainder rotation counter
        uint16 dist = 0xFFFF;      // demand field: hops to the nearest port that wants cells (0xFFFF = none)
        uint16 sdist = 0xFFFF;     // supply field: hops to the nearest port pushing cells
    };
    struct TransportAdj { uint32 node; uint32 reverse; }; // neighbour + its slot pointing back here
    enum class ETransportRole : uint8 { Consumer, Producer, Storage };
    struct TransportSlot // one (building, medium) port
    {
        GameStructureComponent* state = nullptr;
        uint32 node = 0;           // the junction it hangs on
        uint8 medium = 0;
        ETransportRole role = ETransportRole::Consumer;
        int32 supply = 0, demand = 0; // cells offered / wanted this tick (inject); served down by the job
        int32 taken = 0, given = 0;   // cells the network took from / delivered to this port this tick
        int32 reserved = 0;           // cells reserved OUT of the store at inject (refund = reserved - taken)
        float intakeCarry = 0.0f;     // metered machines: fractional per-tick intake carry
        float intakePerSec = 0.0f;    // 0 = unmetered
        int8 storageMode = 0;         // storage: +1 pulling, -1 pushing, 0 undecided (flips only at the opposite mark)
    };
    struct TransportRun { uint32 firstNode = 0, numNode = 0; uint8 medium = 0; uint8 group = 0; };
    struct TransportNet
    {
        oc::vector<TransportNode> nodes;
        oc::vector<TransportAdj> adj;
        oc::vector<TransportSlot> slots;
        oc::vector<TransportRun> runs;
        oc::unordered_map<uint32, uint32> nodeById; // cable/crossing id -> node (label, mirror, save)
        // job scratch, owner-only writes
        oc::vector<uint16> outAdj;  // per adjacency slot: cells sent to that neighbour this sub-step
        oc::vector<uint16> outSlot; // per port slot: cells delivered this sub-step
        oc::vector<uint16> inSlot;  // per port slot: cells taken from the port this sub-step
        oc::vector<uint32> dueRuns; // the runs this job ticks
        oc::vector<uint32> bfsQueue; // nodes.size() entries: each run's BFS queue range
    };
    TransportNet m_net;
    oc::unordered_map<uint32, uint16> m_savedFills; // fills of cables that left the graph (rebuild carry-over)
    JobCounter m_transportCounter;
    bool m_transportKicked = false;
    float m_transportGroupNext[8] = {};  // sim time each stagger group next ticks
    float m_transportTime = 0.0f;
    uint32 m_transportTickIndex = 0;
    // kickTransport: end of tickAuthority. joinTransport: top of tickAuthority, hands the cells to the stores.
    void kickTransport();
    void joinTransport();
    void transportTick(); // the job body: substeps x (offer, apply) over m_net.dueRuns
    void transportApplyBoundary();
    void transportInject(const TransportRun& run);
    void addTransportSlot(int buildingIdx, int medium, uint32 node);
    static ETransportRole transportRoleOf(EStructureType t, int medium);
    // A store's rank in the trade (EStorePriority): Drain 0 < Balance 1 < Fill 2. Goods flow from the lower rank to the higher.
    static int storeRank(const Ref& ref)
    {
        if (!hasStorePriority(ref.type))
            return 1;
        const EStorePriority p = (EStorePriority)ref.state->storePriority;
        return p == EStorePriority::Fill ? 2 : p == EStorePriority::Drain ? 0 : 1;
    }

    oc::unordered_map<uint64, CellEntry> m_cells;
    bool m_linksDirty = true;
    float emitterOutputOf(EStructureType t) const
    {
        return t == EStructureType::Bastion ? m_settings.bastionOutput
             : t == EStructureType::Base ? m_settings.baseShieldOutput : m_settings.emitterOutput;
    }
    float emitterDrawOf(EStructureType t) const
    {
        return t == EStructureType::Bastion ? m_settings.bastionEnergyPerSec
             : t == EStructureType::Base ? m_settings.baseShieldEnergyPerSec : m_settings.emitterEnergyPerSec;
    }

    oc::vector<Ref> m_frame;                 // the persistent roster (owning refs - see Ref)
    oc::unordered_map<uint32, int> m_byId;   // stable id -> roster index (maintained with it)
    oc::vector<Node> m_nodes;
    oc::vector<PlaceRequest> m_requests;
    oc::vector<oc::pair<uint32, uint8>> m_demolishRequests;
    oc::vector<UpgradeRequest> m_upgradeRequests;
    oc::vector<RouteRequest> m_routeRequests;
    oc::vector<UnitTypeRequest> m_unitTypeRequests;
    uint32 m_nextStructureId = 1; // 0 = invalid
    float m_time = 0.0f;
    glm::vec2 m_boundsMin{ 0.0f }, m_boundsMax{ 0.0f };
    bool m_hasBounds = false;
    oc::vector<glm::vec4> m_terrainBlocked; // co-op rock rects (minX, minZ, maxX, maxZ)
    bool m_terrainGround = false;           // the sandbox world (setTerrainGround)
    GroundSource m_groundSource = nullptr;  // setGroundSource
    HarvestSource m_harvestSource = nullptr; // setHarvestSource
    bool m_baseLand = false;                 // setBaseLand
    static constexpr float c_nodeHeight = 0.8f; // a resource node entity's center above its ground
    // ---- The areas and their workers (Areas.cpp) ----
    oc::unordered_map<uint64, AreaTile> m_areas; // cellKey -> the tile
    oc::vector<AreaOp> m_areaRequests;
    oc::vector<uint64> m_areaInexact;  // tiles whose height is the coarse ground's: tickAreas probes a few a tick
    uint64 m_areaVersion = 0;          // every paint / erase: the harvest buildings count their tiles again
    uint64 m_areaCountedVersion = UINT64_MAX;
    size_t m_areaCountedRoster = 0;
    float m_areaCountTimer = 0.0f;
    int m_areaPass = 0;
    double m_areaClock = 0.0;          // s of tickAreas: the tiles' readyAt
    oc::vector<uint64> m_areaRegrowing; // the tiles that regrow (tickAreas makes them ready)
    void startAreaRegrow(int cx, int cz);
    void setAreaBare(int cx, int cz);
    void applyAreaOp(const AreaOp& op, bool validate); // authority: validate + notify; a mirror: as given
    void paintAreaTile(int cx, int cz, EAreaKind kind, uint8 team);
    void eraseAreaTile(int cx, int cz);
    void clearAreas(bool notify);
    void poseAreaTile(int cx, int cz, AreaTile& tile); // its ground height and its visual's pose (the tile tilts to the ground)
    void dropAreaVisual(AreaTile& tile);
    EntityPtr m_areaRoot; // the one World root every tile's visual is a child of (terrainroot.pre)
    void tickAreas(float deltaSec); // every instance: refines the inexact heights, counts each harvest building's tiles
    void saveAreas(AssetNode& root) const;
    void loadAreas(const AssetNode& root);
    // Gatherers (authority): the workers of the harvest buildings, one per free area tile in "Worker range" (AreaTile::claim).
    // Like the carriers: no body, not in a save.
    struct Gatherer
    {
        EntityPtr entity;      // carrier.pre
        uint32 id = 0;         // the tiles' claim
        uint32 homeId = 0;     // its harvest building
        uint64 tile = 0;       // the cell it works (cellKey), while it is not at home
        glm::vec3 from{ 0.0f }, to{ 0.0f }; // the leg's ends (ground points)
        float along = 0.0f;    // metres walked on the leg
        float timer = 0.0f;    // at home: to the next look for a tile; on the tile: work left
        float load = 0.0f;
        uint8 state = 0;       // EGatherState (Areas.cpp)
        uint8 good = 1;        // the store index of its load
        uint8 team = 0;
        // The leg as walked: the ground sampled every 2 m from `from` to `to` (tickGatherers' walk; its walker component walks it).
        oc::vector<glm::vec3> leg;
    };
    oc::vector<Gatherer> m_gatherers;
    uint32 m_nextGathererId = 1;
    void tickGatherers(float deltaSec);
    void releaseAreaClaim(const Gatherer& g);
    bool nodeNear(ENodeType type, const glm::vec2& pos, float radius) const; // the flat maps: a deposit of the type this near

    int m_workers[GameMaxTeams] = {}; // see staffing()
    int m_jobs[GameMaxTeams] = {};
    float m_harvestCut[GameMaxTeams] = {}; // 0 .. 1: the share of the harvest jobs the defence takes
    float m_ammoNeed[GameMaxTeams] = {};   // 0 .. 1: how much munitions the team needs
    bool m_lightFull[GameMaxTeams] = {};   // the team's light stores are full
    float m_minerals[GameMaxTeams] = {};
    float m_fuelTotal[GameMaxTeams] = {};
    float m_foodTotal[GameMaxTeams] = {};
    float m_gridEnergyTotal = 0.0f;
    float m_gridCapacityTotal = 0.0f;
    float m_genRateTotal = 0.0f; // this tick's (tickProduction)
    float m_useRateTotal = 0.0f; // this tick's, of the users that pay in tickProduction only
    float m_genRateShown = 0.0f, m_useRateShown = 0.0f; // the HUD's smoothed rates
    double m_lightSum = 0.0;     // all the light in the structures' stores at the last tick
    size_t m_lightSumRoster = 0; // the roster's size then (a changed roster is not measured)
    bool m_lightSumValid = false;

    // Tuning: the transport tick rate and spread re-dirty the links through the listeners attached in the constructor.
    GameStructureSettings& m_settings = Globals::settings.game.structures;
    int cellsPerSegmentOf(int medium) const { return glm::max(m_settings.cellsPerSegment[glm::clamp(medium, 0, 2)], 1); }
    float m_projectileStructDamage = 20.0f;
};

// Helpers shared by the Game implementation units (module linkage, NOT exported).
uint32 packColor(const glm::vec3& c);
// Shell alpha from the energy charge (0..1): steady above "Low charge warning", a deepening flicker below it. id offsets the phase.
float emitterShellAlpha(float charge, uint32 id, float warnCharge);
void drawCircle(const glm::vec3& center, float radius, uint32 color, int segments = 32);

// StructureSystem's bodies, all `module Game;` implementation units (Match.ixx lists its own the
// same way):
//   Structures.cpp          - the type tables, describeType, the settings listeners, refresh / stampTuning,
//                             clear, the nodes, request queueing, tickAuthority / tickMirror
//   StructuresPlacement.cpp - the grid (snap, footprints, the cell hash, cellsFree / planCrossing),
//                             spawnStructure / destroy / placeStructure / spawnBase / demolish
//   StructuresNetwork.cpp   - rebuildNetworks (union-find, crossings, bridging, the transport
//                             graph) + updateArms
//   StructuresEconomy.cpp   - tickProduction, the death sweep, constructors, materials / repairs,
//                             the tint, drawDebug
//   Carriers.cpp            - the walkers that move wood, stone and food on the road (tickCarriers, the readiness slice,
//                             the dispatch, findRoadTarget, the near-storage field)
//   RoadGraph.cpp           - the road: roadAt and the cell queries, the road graph, roadSearch / roadSearchBest
//   Guards.cpp              - the guards and the crews: who is wanted, guardPost, the target search, the line of fire, the arrows
//   Areas.cpp               - the painted area tiles (Field / Mine / Timber) and the harvest buildings' workers on them
//   Light.cpp               - light on beams: the derived links to the hubs, their flow, their lines
//   Wards.cpp               - the wards: their wall links, what they pay, the pieces on the walls
//   StructuresSync.cpp      - the mirror* appliers, saveTo / loadFrom / clearAllStructures
//   StructuresShip.cpp      - the structures on the ship's deck (their pose, the landing edges, the deck placement, the rails)
//   Transport.cpp           - the cable transport tick
//   Tiers.cpp               - the upgrade tiers: the requests, the upgrade sites, the tier's look and collider
