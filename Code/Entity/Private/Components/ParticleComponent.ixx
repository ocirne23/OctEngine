export module Entity:ParticleComponent;

import :Entity;
import Core;
import Core.glm;
import Core.Transform;
import File;
import Particle;

// A .pfx effect on the entity ("Component Particle" in .pre files). Follows the entity's world transform each update.
export struct ParticleComponent
{
    static constexpr EComponentID getId() { return EComponentID_Particle; }

    ~ParticleComponent() {}

    ParticleEffect effect;
    glm::vec3 lastPos = glm::vec3(0.0f); // last world position, for the emitter velocity
    bool hasLastPos = false;

    struct SpawnInfo
    {
        oc::string effectPath; // .pfx, relative to Assets/
        bool emitting = true;   // initial continuous-emission state
    };

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info);
    void update(Entity& entity, const Transform& world, float deltaSeconds);
};

export const ParticleComponent::SpawnInfo* getParticleSpawnInfo(const Entity* entity);

// Serializes a particle spawn recipe into a "Component Particle" node.
export void writeParticleSpawnInfo(const ParticleComponent::SpawnInfo& info, AssetNode& out);
