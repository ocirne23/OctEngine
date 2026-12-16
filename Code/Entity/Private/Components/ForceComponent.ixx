export module Entity:ForceComponent;

import :Entity;
import Core;
import Core.glm;
import Core.Transform;
import File;
import Force;

// A forcefield bubble on the entity ("Component Force" in .pre files). Keeps its ForceEmitter on the entity's world
// transform. The span runs from Offset to Offset + Direction * Reach. Reach is world units, not entity-scaled.
// Silence a bubble with emitter.setOutput(0); there is no authored on/off.
export struct ForceComponent
{
    static constexpr EComponentID getId() { return EComponentID_Force; }

    ~ForceComponent() {}

    ForceEmitter emitter;
    glm::vec3 localDirection = glm::vec3(0.0f, 0.0f, -1.0f); // bubble axis in entity space (entity forward)
    glm::vec3 localOffset    = glm::vec3(0.0f);              // offset in entity space, scaled by the entity
    bool centered = true;                                   // pulls the emitter back half a reach

    struct SpawnInfo
    {
        uint32 team = 0;                                    // [0, MAX_FORCE_TEAMS); same-team fields merge
        glm::vec3 direction = glm::vec3(0.0f, 0.0f, -1.0f); // local bubble axis; only matters when focus != 0.5
        glm::vec3 offset = glm::vec3(0.0f);
        float output = 1.0f;       // total field strength; must beat the iso threshold to show a bubble
        float reach = 5.0f;        // total extent along the axis
        float focus = 0.5f;        // 0.5 = sphere spanning the line, 0/1 = cones pointed at emitter/target
        float distribution = 0.5f; // where the density sits along the line (0 = emitter end, 1 = target end)
        float width = 1.0f;        // lateral scale, reach untouched
        bool centered = true;
        bool mergeable = true;     // same-team overlapping bubbles merge onto one GPU emitter; false opts out
        bool analyticReadback = false; // force/pressure from the GPU integral, not the planar CPU bake (bubbles off the ground band)
        bool bubbleLight = true;   // the bubble's own point light; false = none
    };

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info);
    void update(Entity& entity, const Transform& world); // emitter follows the entity (position + axis)
    // Active gate, owned by World's SIM LOD (spawns dark). Pass-safe.
    void setActive(bool active) { if (emitter.isValid()) emitter.setActive(active); }
};

export const ForceComponent::SpawnInfo* getForceSpawnInfo(const Entity* entity);

// Serializes a force spawn recipe into a "Component Force" node.
export void writeForceSpawnInfo(const ForceComponent::SpawnInfo& info, AssetNode& out);
