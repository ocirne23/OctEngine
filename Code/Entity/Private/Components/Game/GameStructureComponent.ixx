export module Entity:GameStructureComponent;

import :Entity;
import Core;
import Core.glm;
import Core.Transform;
import File;
import Settings; // GameStructureParams (Settings.Game) + Globals::settings

// Authority only (clients early-out of update; a Searchlight also aims on a client, for its cone). Cross-entity writes are the atomic damage()/addLoad().
// The cable transport moves resources in whole cells; the game's StructureSystem owns that, this
// component only holds the float stores it reserves from / adds into at its tick boundary.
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

    uint32 structureId = 0;    // stable game-minted id (selection, mirror wire, save files)
    uint8 team = 0;
    // Flags share one byte and are MAIN-THREAD-ONLY: a bitfield write is a read-modify-write of the
    // byte, so a flag written from the parallel pass would clobber its neighbours.
    uint8 blueprint : 1 = 0;      // inert ghost until materials heal it to full; health IS the build progress
    uint8 invulnerable : 1 = 0;
    uint8 strainable : 1 = 0;     // game marks ACTIVE emitters; units deposit load on the nearest
    uint8 powered : 1 = 0;        // consumers: last production tick's draw was paid
    uint8 alwaysDisplayHealth : 1 = 0;
    uint8 alwaysShowResources : 1 = 0;
    // RUBBLE (game-stamped, with `blueprint`): what is left of a building the enemy destroyed. It takes no damage and
    // no unit bites it; materials build it up again like any blueprint (the game clears the flag when it is built).
    uint8 rubble : 1 = 0;
    // WARDED (game-stamped on a wall or gate segment that a ward covers): damage() reads the union's `wall` variant.
    uint8 warded : 1 = 0;
    float health = 100.0f, healthMax = 100.0f;
    float meleeRadius = 1.0f;
    float bubbleRadius = 0.0f; // active emitters, game-stamped (main-write, worker-read): shield-less
                               // units take field damage inside it when the bake is off
    static constexpr int NumStores = 5;
    float store[NumStores] = {};    // energy, fuel, minerals, munitions, food (the last two move by carrier only, never on a cable)
    float capacity[NumStores] = {}; // 0 = this structure does not carry the good; game-stamped per tick
    uint8 attachedMask = 0;    // bit m = a cable network of medium m touches this structure
    uint8 storePriority = 0;   // stores: the game's EStorePriority (0 Balance, 1 Fill, 2 Drain) - a player order, synced/saved by the game
    float flowUtil = 0.0f;     // EMA of the served fraction of the transport demand (gauge, game-stamped)
    // Outside the union on purpose: a non-trivial union member needs manual construct/destruct and
    // there is no type tag here to pick it by.
    oc::vector<glm::vec3> route;

    static constexpr int MaxRoutePoints = 6;
    struct BarracksData
    {
        // No spawn timer: the FOOD store IS the build bar (capacity = spawnCost).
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
    // The union's active variant, game-stamped from the structure's type. Cross-variant reads are
    // bugs (the NetEntityState role-union pattern); all variants are trivially destructible.
    struct SearchlightData
    {
        float yaw;  // the cone's heading on the map (rad; direction = cos, 0, sin). Turned by update toward the nearest enemy
        uint8 lit;  // an enemy is in range and the store pays: the game publishes the cone (StructureSystem::publishSearchlights)
    };
    enum class EMachineKind : uint8 { None, Barracks, Turret, Medic, Searchlight };
    EMachineKind machineKind = EMachineKind::None;

    struct TurretFireRequest // a strike that already landed: from the muzzle to the victim
    {
        glm::vec3 from{ 0.0f };
        glm::vec3 target{ 0.0f };
        uint8 team = 0;
    };
    static void takeSpawnRequests(oc::vector<uint32>& outStructureIds); // barracks wanting a unit
    static void takeTurretFireRequests(oc::vector<TurretFireRequest>& out);
    struct EmitterData
    {
        float outputFrac;       // smoothed output fraction (shrink/grow ramps)
        float outputFracTarget; // client mirror: the last synced fraction, eased toward
        bool down;              // latched off until the store refills to the restart charge
        float unitLoad;         // energy/s deposited by enemy units/shots (addLoad); the game's
                                // production tick consumes and clears it
    };
    // A WARDED wall or gate segment (the game's wards): the shares are game-stamped every tick (0 while that kind of
    // ward is missing or its store is empty); the rest is written by damage() from the workers, atomically. The game
    // takes resisted / retaliated each tick (and pays the ward for them) and grows the shield back.
    struct WallData
    {
        float resist;     // the share of every hit taken off (Resist)
        float retaliate;  // the share of every hit sent back to the biter (Retaliate; before the resist)
        float shield;     // health the shield takes before the wall (Absorb; after the resist)
        float resisted;   // health taken off since the game's last tick
        float retaliated; // damage sent back since then
        uint32 struck;    // 1 = hit since then (the shield waits before it grows back)
        float regenWait;  // game-only: s until the shield grows back again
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
    // Atomic; no-op while invulnerable. Returns the damage to send BACK to the attacker (a warded segment's Retaliate
    // share; 0 elsewhere) - the caller that knows the attacker hands it on. retaliate false: no attacker to send it to,
    // so none is counted (and the ward pays nothing for it).
    float damage(float amount, bool retaliate = true);
    void fieldDrain(float amount) { damage(amount, /*retaliate*/ false); } // a field has no biter: a Retaliate ward pays nothing for it
    void addLoad(float energyPerSec); // atomic unitLoad deposit (workers)
    bool alive() const { return health > 0.0f; }
};

export const GameStructureComponent::SpawnInfo* getGameStructureSpawnInfo(const Entity* entity);
export void writeGameStructureSpawnInfo(const GameStructureComponent::SpawnInfo& info, AssetNode& out);
