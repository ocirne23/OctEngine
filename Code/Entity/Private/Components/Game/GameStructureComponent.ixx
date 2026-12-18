export module Entity:GameStructureComponent;

import :Entity;
import Core;
import Core.glm;
import Core.Transform;
import File;
import Settings; // GameStructureParams (Settings.Game) + Globals::settings

// Authority only (clients early-out of update, except a Searchlight, which aims on a client). Cross-entity writes are atomic
// damage() / addLoad(). The game's transport (StructureSystem) moves the stores at its tick boundary.
export struct GameStructureComponent
{
    static constexpr EComponentID getId() { return EComponentID_GameStructure; }
    ~GameStructureComponent() {}

    static inline GameStructureParams& params = Globals::settings.game.structureParams; // "Game/Friendlies" + "Game/Structures" tweaks

    struct SpawnInfo
    {
        uint32 team = 0;
        float healthMax = 100.0f;
        bool invulnerable = false; // the Base: skipped by every damage path
        float meleeRadius = 1.0f;  // footprint half - units gnaw against this ring, not the center
        bool alwaysDisplayHealth = false;
        bool alwaysShowResources = false; // overhead store bars even unselected
    };

    uint32 structureId = 0;    // stable game-minted id
    uint8 team = 0;
    // Flags share one byte and are main-thread only (a bitfield write is a read-modify-write of the byte).
    uint8 blueprint : 1 = 0;      // inert ghost; health IS the build progress
    uint8 invulnerable : 1 = 0;
    uint8 strainable : 1 = 0;     // game marks active emitters; units deposit load on them
    uint8 powered : 1 = 0;        // last production tick's draw was paid
    uint8 alwaysDisplayHealth : 1 = 0;
    uint8 alwaysShowResources : 1 = 0;
    uint8 rubble : 1 = 0;         // game-stamped with blueprint: takes no damage
    uint8 warded : 1 = 0;         // game-stamped on a warded wall or gate: damage() reads the `wall` variant
    float health = 100.0f, healthMax = 100.0f;
    // THE TIER (the game's, Tiers.cpp): 0 = tier 1 .. 2 = tier 3. upgrading: an upgrade site - the building works on,
    // and the stone the walkers bring goes into upgradePaid until it is the next tier's cost.
    uint8 tier = 0;
    uint8 upgrading = 0;
    float upgradePaid = 0.0f;
    // The tier's "Fields, towers, cannon, healer" factor ("Game/Tiers"): the light tower's range and damage, the searchlight's
    // range, the healer's rate and radius.
    float tierStat() const { return tier == 0 ? 1.0f : Globals::settings.game.structures.tierStat[tier < 2 ? 0 : 1]; }
    float meleeRadius = 1.0f;
    float bubbleRadius = 0.0f; // game-stamped: shield-less units take field damage inside it when the bake is off
    static constexpr int NumStores = 5;
    float store[NumStores] = {};    // energy, fuel, minerals, munitions, food
    float capacity[NumStores] = {}; // 0 = this structure does not carry the good; game-stamped per tick
    uint8 attachedMask = 0;    // bit m = a cable network of medium m touches this structure
    uint8 storePriority = 0;   // the game's EStorePriority
    float flowUtil = 0.0f;     // EMA of the served fraction of the transport demand (game-stamped)
    // Outside the union: a non-trivial union member needs manual construction.
    oc::vector<glm::vec3> route;

    static constexpr int MaxRoutePoints = 6;
    struct BarracksData
    {
        int population;     // += spawnPop per spawn decision, -= popCost by the game per death event
        int popCap;         // own allowance + linked houses, game-stamped each tick
        uint8 unitType;     // the produced type (a player order - synced/saved by the game)
        uint8 spawnPop;
        uint8 houses;
        float spawnCost;
    };
    struct TurretData
    {
        uint8 unused; // the fire clock is the energy store (see update)
    };
    // The union's active variant, game-stamped from the type. Cross-variant reads are bugs.
    struct SearchlightData
    {
        float yaw;  // the cone's heading (rad; direction = cos, 0, sin)
        uint8 lit;  // an enemy is in range and the store pays
    };
    enum class EMachineKind : uint8 { None, Barracks, Turret, Medic, Searchlight };
    EMachineKind machineKind = EMachineKind::None;

    struct TurretFireRequest // a strike that already landed
    {
        glm::vec3 from{ 0.0f };
        glm::vec3 target{ 0.0f };
        uint8 team = 0;
    };
    static void takeSpawnRequests(oc::vector<uint32>& outStructureIds); // barracks wanting a unit
    static void takeTurretFireRequests(oc::vector<TurretFireRequest>& out);
    struct EmitterData
    {
        float outputFrac;       // smoothed output fraction
        float outputFracTarget; // client mirror: the last synced fraction
        bool down;              // latched off until the store refills
        float unitLoad;         // energy/s deposited by enemy units (addLoad), consumed by the game's production tick
    };
    // A warded wall or gate segment. Shares are game-stamped each tick; damage() writes the counters atomically.
    struct WallData
    {
        float resist;     // the share of every hit taken off
        float retaliate;  // the share of every hit sent back to the biter
        float shield;     // health the shield takes before the wall
        float resisted;   // health taken off since the game's last tick
        float retaliated; // damage sent back since then
        uint32 struck;    // 1 = hit since the last tick
        float regenWait;  // game-only: s until the shield grows back
    };
    union
    {
        BarracksData barracks{};
        TurretData turret;
        SearchlightData searchlight;
        EmitterData emitter;
        WallData wall;
    };

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info) {}
    void update(Entity& entity, float deltaSec);
    // Atomic; no-op while invulnerable. Returns the Retaliate share to send back to the attacker (0 elsewhere).
    float damage(float amount, bool retaliate = true);
    void fieldDrain(float amount) { damage(amount, /*retaliate*/ false); } // a field has no biter
    void addLoad(float energyPerSec); // atomic unitLoad deposit (workers)
    bool alive() const { return health > 0.0f; }
};

export const GameStructureComponent::SpawnInfo* getGameStructureSpawnInfo(const Entity* entity);
export void writeGameStructureSpawnInfo(const GameStructureComponent::SpawnInfo& info, AssetNode& out);
