export module Entity:GameProjectileComponent;

import :Entity;
import Core;
import Core.glm;
import Core.Transform;
import File;

export struct GameProjectileParams
{
    float pushGain = 20000.0f; // field deflection
    float voidY = -20.0f;
    // Puff streams the game fills in (UINT32_MAX = none).
    uint32 impactPuff = UINT32_MAX;
    uint32 impactFlash = UINT32_MAX;
    uint32 muzzlePuff = UINT32_MAX;
    uint32 muzzleSmoke = UINT32_MAX;
    uint32 fireImpactPuff = UINT32_MAX;
    uint32 fireImpactFlash = UINT32_MAX;
};

// Authority only (clients early-out of update); onContact runs on the main thread (physics contact dispatch).
export struct GameProjectileComponent
{
    static constexpr EComponentID getId() { return EComponentID_GameProjectile; }
    ~GameProjectileComponent() {}

    static GameProjectileParams params;

    struct SpawnInfo
    {
        uint32 team = 0;
        float unitDamage = 25.0f;
        float structureDamage = 20.0f;
        float lifetime = 6.0f;
        float emitterDrain = 0.0f;     // energy/s sapped from the nearest active enemy emitter
        float emitterDrainRadius = 5.0f;
        float splashRadius = 0.0f;     // > 0: the contact damages every enemy within it
        float splashEdge = 1.0f;       // the splash share at the edge of splashRadius (1 = flat)
        bool hitsShadows = false;      // its unit damage hurts a shadow too
        bool impactPuff = false;       // its impact bursts (params.impactPuff)
        bool fireImpact = false;       // its impact bursts in fire (params.fireImpactPuff)
        bool muzzleFlash = false;      // its launch flashes where it starts
        float fieldDeflect = 0.0f;     // m/s^2 at full depth: an enemy bubble bends its flight (no Force emitter of its own)
        float deflectDrain = 0.0f;     // battery energy/s taken while it is bent
        uint8 pierce = 0;              // > 0: it flies through units and hurts each one it passes, up to this many
    };
    static constexpr int MaxPierce = 8;

    uint32 team = 0;
    float unitDamage = 25.0f, structureDamage = 20.0f;
    float lifetime = 6.0f;
    float emitterDrain = 0.0f, emitterDrainRadius = 5.0f;
    float splashRadius = 0.0f, splashEdge = 1.0f;
    bool hitsShadows = false, impactPuff = false, fireImpact = false, muzzleFlash = false;
    float fieldDeflect = 0.0f, deflectDrain = 0.0f;
    uint8 pierce = 0, pierced = 0;
    const void* pierceHits[MaxPierce] = {}; // the units it hurt already (compared only, never read)
    glm::vec3 lastPos{ 0.0f };              // the pierce's swept segment starts here (the last tick's position)
    glm::vec3 origin{ 0.0f }; // where it started (the muzzle flash's light)
    float age = 0.0f;
    bool spent = false; // hit something - despawn queued, never damage twice

    // Main thread, once per frame: draws the impact lights and craters that destroy() recorded.
    static void drawImpactLights();

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info); // the impact's sound cue
    void update(Entity& entity, float deltaSec);
    void onContact(Entity& self, Entity* other, bool begin); // other = null: a body with no entity (terrain, tree, rock)
};

export const GameProjectileComponent::SpawnInfo* getGameProjectileSpawnInfo(const Entity* entity);
export void writeGameProjectileSpawnInfo(const GameProjectileComponent::SpawnInfo& info, AssetNode& out);
