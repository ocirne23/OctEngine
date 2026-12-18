export module Game:Npc;

import Core;
import Core.glm;
import Core.Camera;
import Entity;
import File; // AssetNode (save/load)
import Settings;
import :Structures;

// Unit types are prefab variants; their stats are in Component GameUnit (see Units.md).
// SAVE FILES store the type as an int: APPEND only.
export enum class ENpcType : uint8 { Grunt, Brute, Runner, Spitter, Swarm, Elite, Giant, Titan, Lobber, Spawner, Warrior,
    Bulwark, Aegis, Count };
static_assert((int)ENpcType::Count == GameNumUnitTypes);
static_assert((int)ENpcType::Count == GameUnitTypeCount);

// Unit and projectile production. The per-entity sims live in the components, which report through event queues.
// Nothing is rostered here: the World's root list owns every unit and shot. Main thread, pre-physics. Tuning: game.npc.
export class NpcSystem final
{
public:
    // Wipes the entire World. Not the load path (see loadUnits). ~GameMatch calls it after the other holders drop their EntityPtrs.
    void clear();

    // Drains the sim queues: barracks spawns, turret and spitter shots, and deaths.
    void service(StructureSystem& structures);

    // Units inside the view frustum and within maxDist of the camera.
    static void queryVisibleUnits(const Camera& camera, float maxDist, oc::vector<Entity*>& out);
    // Every live unit: a World root with a non-puppet GameUnitComponent. O(roots): save/load and the scenario only.
    static void queryAllUnits(oc::vector<Entity*>& out);
    // O(1) live unit count, kept at the component's spawn and destroy edges.
    static int countUnits();

    // A unit with no owning barracks. Returns null on spawn failure.
    Entity* spawnLooseUnit(const StructureSystem& structures, const glm::vec3& pos, uint8 team,
        ENpcType type);

    // Batched loose-unit spawn (the co-op trickle path). Main thread, in game.update.
    struct LooseSpawn
    {
        glm::vec3 pos = glm::vec3(0.0f);
        glm::vec3 orderDest = glm::vec3(0.0f); // marched to when hasOrder (wave units)
        ENpcType type = ENpcType::Grunt;
        uint8 team = 0;
        bool hasOrder = false;
    };
    void spawnLooseUnits(oc::span<const LooseSpawn> spawns);

    // Save and load every live unit. loadUnits despawns the live units and shots first.
    void saveUnits(AssetNode& root) const;
    void loadUnits(const AssetNode& root, StructureSystem& structures);
    // Units a barracks made (tickFollowers walks these only).
    oc::vector<EntityPtr>& followers() { return m_followers; }
    // Projectiles from cannons, ballistas and mages, spawned at the muzzle.
    // power: x the shell's damage and splash; pierce: the bolt's units (0 = the prefab's) - the gun's tier.
    void fireCannonShell(const glm::vec3& from, const glm::vec3& velocity, uint8 team, float power = 1.0f);
    void fireBallistaBolt(const glm::vec3& from, const glm::vec3& velocity, uint8 team, uint8 pierce = 0);
    void fireMageFireball(const glm::vec3& from, const glm::vec3& velocity, uint8 team);

private:
    oc::vector<EntityPtr> m_followers;
    Entity* spawnUnit(const StructureSystem& structures, const glm::vec3& pos, uint32 sourceId,
        uint8 team, ENpcType type); // spawn + team/source/route setup on the component
    GameProjectileComponent* fireShot(const EntitySpawnTemplate& shell, const glm::vec3& from,
        const glm::vec3& velocity, uint8 team); // projectile spawn (main thread, pre-physics); its projectile, or null
    // Shell templates, resolved once per World template generation.
    const EntitySpawnTemplate* shellTemplate(bool lob);
    const EntitySpawnTemplate* cannonShellTemplate();
    const EntitySpawnTemplate* ballistaBoltTemplate();
    static void despawnUnitsAndShots(); // every unit + projectile root out of the World (load path)
    void discardQueued(); // drops every queued report/request the removed actors left behind

public:
    // Strike visuals: turret beams, melee hit lines and guard arrows. The server broadcasts new beams (GLt).
    enum class EBeamKind : uint8 { Turret, MeleeHit, Arrow };
    struct Beam
    {
        glm::vec3 from{ 0.0f };
        glm::vec3 to{ 0.0f };
        float ttl = 0.0f;
        float life = 0.0f; // the lifetime it started with (the fade's denominator)
        EBeamKind kind = EBeamKind::Turret;
        float arc = 0.0f;
    };
    void addBeam(const glm::vec3& from, const glm::vec3& to, EBeamKind kind, float arc = 0.0f);
    oc::span<const Beam> newBeams() const { return m_newBeams; } // added since the last service()
    void drawBeams(float deltaSec);
    void drawBeamLights() const;    // turret light records; call from GameMatch::update
private:
    static constexpr size_t c_maxHitBroadcast = 64;

    // Spawn cooldowns and alive counts live on the barracks, not in id-keyed maps.
    oc::shared_ptr<const EntitySpawnTemplate> m_shellTemplates[5]; // [0] enemyShot.pre, [1] enemyLob.pre, [2] cannonShell.pre, [3] ballistaBolt.pre, [4] mageFireball.pre
    uint32 m_shellGeneration = 0;
    oc::vector<GameUnitComponent::FireRequest> m_fireScratch;
    oc::vector<GameUnitComponent::DeathRecord> m_deathScratch;
    oc::vector<GameUnitComponent::SeedRequest> m_seedScratch;
    // Far tick: unselected units walk their orders every "Far tick interval" seconds of sim time.
    float m_farAccum = 0.0f;
public:
    // Lane strength: orders write a strong, wide lane; a stuck unit's request is a weak hint.
    float orderLaneSpeed() const { return Globals::settings.game.npc.orderLaneSpeed; }
    float stuckLaneSpeed() const { return Globals::settings.game.npc.stuckLaneSpeed; }
    float laneWidth() const { return Globals::settings.game.npc.laneWidth; }
private:
    oc::vector<uint32> m_spawnScratch;
    oc::vector<GameStructureComponent::TurretFireRequest> m_turretFireScratch;

    oc::vector<GameUnitComponent::HitRecord> m_hitScratch;

    oc::vector<Beam> m_beams;
    oc::vector<Beam> m_newBeams;
    // The ARROWS' entities (arrow.pre, render-only roots): a pool, one per Arrow beam in flight, the rest disabled.
    oc::vector<EntityPtr> m_arrowPool;
};
