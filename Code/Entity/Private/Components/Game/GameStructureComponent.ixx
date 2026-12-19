export module Entity:GameStructureComponent;

import :Entity;
import Core;
import Core.glm;
import Core.Transform;
import File;
import Settings; // GameStructureParams (Settings.Game) + Globals::settings

// The largest sizeof of the types (GameStructureComponent::MachineDataSize). At namespace scope: a member function's body is
// compiled only once its class is complete, so clang refuses it in the class's own constant expressions.
template <typename... T>
constexpr size_t largestSizeOf() { size_t size = 0; ((size = sizeof(T) > size ? sizeof(T) : size), ...); return size; }

// Authority only (clients early-out of update, except a Searchlight, which aims on a client). Cross-entity writes are atomic
// damage() / addLoad(). The game's transport (StructureSystem) moves the stores at its tick boundary.
export struct GameStructureComponent
{
    static constexpr EComponentID getId() { return EComponentID_GameStructure; }
    ~GameStructureComponent() {}

    static inline GameStructureParams& params = Globals::settings.game.structureParams; // "Game/Friendlies" + "Game/Structures" tweaks

    // ---- Heights the game and the component share (over the structure's origin) ----
    static constexpr float TierStep = 2.0f;               // m a tier adds to a building, a wall and a tower (StructureSystem::TierStep)
    static constexpr float TurretCrystalHeight = 3.6f;    // the Light tower's crystal at tier 1 (turret.pre): its strikes and beams
    static constexpr float SearchlightLampHeight = 3.4f;  // the Searchlight's lamp at tier 1 (searchlight.pre's `Head`)
    // A TOWER's top rises TierStep per tier (Tiers.md, the Tower look).
    static float towerTop(float tier1Height, uint8 tier) { return tier1Height + TierStep * (float)tier; }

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
    // The union's active variant, game-stamped from the type. Cross-variant reads are bugs. Every variant starts zeroed.
    struct SearchlightData
    {
        float yaw;   // the cone's heading (rad; direction = cos, 0, sin)
        float pitch; // the cone's axis below the horizontal (rad): its LOWER EDGE on the nearest enemy
        uint8 lit;   // an enemy is in range and the store pays
        // The target scan runs every c_searchlightScan s (a sphere query); between scans the cone turns to the last aim.
        uint8 seen;          // the last scan found an enemy
        float scanLeft;      // s to the next scan
        float aimX, aimZ;    // the last scan's offset to the nearest enemy (flat)
        float aimY;          // ... and its height over the origin
        // The cone's axis (unit): yaw and pitch.
        glm::vec3 axis() const { return glm::vec3(std::cos(yaw) * std::cos(pitch), -std::sin(pitch), std::sin(yaw) * std::cos(pitch)); }
    };
    // A CANNON or a BALLISTA (EMachineKind::Gun): the target search, the turn and the shot run in update (the parallel pass);
    // the shot goes out through takeGunShotRequests. aim: the turn about +Y (rad, within the arc) from the placed facing.
    struct GunData
    {
        float aim;          // the entity's rotation is the facing x this turn
        float aimGoal;      // where the turn goes (the target's bearing; a mirror's: the synced byte)
        float reload;       // s to the next shot
        float seek;         // s to the next target search
        float targetX, targetY, targetZ; // the shell's landing place (the last search)
        uint8 hasTarget;
        uint8 pastWall;     // the target stands behind a wall: the shell starts at a higher lob
        uint8 manned;       // game-stamped each tick: the crew at the gun (0 = it holds)
        uint8 ballista;     // game-stamped: a Ballista (else a Cannon)
    };
    enum class EMachineKind : uint8 { None, Barracks, Turret, Medic, Searchlight, Gun };
    EMachineKind machineKind = EMachineKind::None;

    struct GunShotRequest // a gun fired this pass: the game spawns the projectile
    {
        glm::vec3 from{ 0.0f }, velocity{ 0.0f };
        uint8 team = 0;
        uint8 bolt = 0;     // a Ballista's bolt (else a Cannon's shell)
        float power = 1.0f; // a shell's damage and splash x (the tier)
        uint8 pierce = 0;   // a bolt's units (the tier; 0 = the prefab's)
    };
    static void takeGunShotRequests(oc::vector<GunShotRequest>& out);
    // The turn toward aimGoal at "Turn rate (deg/s)" (the pass on the authority, the game's mirror on a client).
    static void turnGun(Entity& entity, GunData& gun, float deltaSec);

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
    static constexpr size_t MachineDataSize = largestSizeOf<BarracksData, TurretData, SearchlightData, EmitterData, WallData, GunData>();
    union
    {
        // FIRST, and as large as every variant: a union's default member initializer zeroes only the first member, so this
        // byte array makes EVERY variant start zeroed. A new variant must be added to MachineDataSize.
        uint8 machineData[MachineDataSize]{};
        BarracksData barracks;
        TurretData turret;
        SearchlightData searchlight;
        EmitterData emitter;
        WallData wall;
        GunData gun;
    };

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info) {}
    void update(Entity& entity, float deltaSec);
    void tickGun(Entity& entity, float deltaSec);
    // Atomic; no-op while invulnerable. Returns the Retaliate share to send back to the attacker (0 elsewhere).
    float damage(float amount, bool retaliate = true);
    void fieldDrain(float amount) { damage(amount, /*retaliate*/ false); } // a field has no biter
    void addLoad(float energyPerSec); // atomic unitLoad deposit (workers)
    bool alive() const { return health > 0.0f; }
};

export const GameStructureComponent::SpawnInfo* getGameStructureSpawnInfo(const Entity* entity);
export void writeGameStructureSpawnInfo(const GameStructureComponent::SpawnInfo& info, AssetNode& out);
