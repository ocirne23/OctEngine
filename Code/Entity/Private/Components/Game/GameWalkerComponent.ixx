export module Entity:GameWalkerComponent;

import :Entity;
import Core;
import Core.glm;
import Core.Transform;
import File;

// A WALKER of the game (a carrier, a guard, a mage, a harvest worker; Docs/Context/Game/Carriers.md). The game decides on
// main and HANDS the walker a leg each tick (handLeg); update, in the parallel entity pass, walks it: the pose, the facing,
// the snow track. The game reads the result back next tick (takeStep). Authority only: a mirror hands nothing.
export struct GameWalkerComponent
{
    static constexpr EComponentID getId() { return EComponentID_GameWalker; }
    ~GameWalkerComponent() {}

    struct SpawnInfo
    {
    };

    // ---- Handed by the game (main, before the pass) ----
    const glm::vec3* leg = nullptr; // the leg's points in walking order (the game's vector: valid through the pass)
    uint32 legCount = 0;
    float handedAlong = -1.0f;      // metres walked on the leg when handed (-1 = nothing to walk this pass)
    float speed = 0.0f;             // m/s
    // ---- Reported by update (the pass) ----
    float stepFrom = -1.0f;         // the handedAlong this report is for (-1 = none)
    float along = 0.0f;             // metres walked after the step
    uint8 arrived = 0;              // the step reached the leg's end

    // The game: walk `leg` from `alongNow` this pass.
    void handLeg(const glm::vec3* points, uint32 count, float alongNow, float metresPerSec)
    {
        leg = points;
        legCount = count;
        handedAlong = alongNow;
        speed = metresPerSec;
    }
    // The game: last pass's step, if it was for `alongNow` (the leg unchanged since); false = nothing to take.
    bool takeStep(float alongNow, float& outAlong, bool& outArrived)
    {
        const bool valid = stepFrom >= 0.0f && stepFrom == alongNow;
        if (valid)
        {
            outAlong = along;
            outArrived = arrived != 0;
        }
        stepFrom = -1.0f;
        return valid;
    }
    // A position `distance` metres along a leg (empty: `here`); outDir = its segment. True = at the leg's end.
    static bool walkLeg(const glm::vec3* points, uint32 count, const glm::vec3& here, float distance, glm::vec3& outPos, glm::vec3& outDir);

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base) {}
    void destroy(Entity& entity, const SpawnInfo& info) {}
    void update(Entity& entity, float deltaSec);
};

export const GameWalkerComponent::SpawnInfo* getGameWalkerSpawnInfo(const Entity* entity);
export void writeGameWalkerSpawnInfo(const GameWalkerComponent::SpawnInfo& info, AssetNode& out);
