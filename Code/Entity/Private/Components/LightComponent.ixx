export module Entity:LightComponent;

import :Entity;
import Core;
import Core.glm;
import Core.Transform;
import File;
import RendererVK;

// Which LightInfo encoding a light authored on an entity resolves to (see RendererVK:Light).
export enum class ELightType : uint8
{
    Point, // omnidirectional; direction/rotation unused
    Spot,  // cone along direction, coneAngle half-angle + edgeSoftness falloff
    Area,  // rectangle of width x height facing direction, rolled by rotation
    Beam,  // line of light: radius `width`, length `length`, centred on the light
};

export const char* lightTypeToken(ELightType type);
export ELightType lightTypeFromToken(oc::string_view token);

// Lights on the entity ("Component Light" in .pre files). Each enabled light is pushed to the renderer every update,
// inside the parallel pass. `range`, `width`, `height` and `length` are WORLD units, not entity-scaled.
export struct LightComponent
{
    static constexpr EComponentID getId() { return EComponentID_Light; }

    ~LightComponent() {}

    struct LightDesc
    {
        ELightType type = ELightType::Point;
        glm::vec3 offset = glm::vec3(0.0f);                      // entity-space position
        glm::vec3 direction = glm::vec3(0.0f, 0.0f, -1.0f);      // entity-space direction the light POINTS
        glm::vec3 color = glm::vec3(1.0f);
        float intensity = 20.0f;
        float range = 10.0f;         // influence radius
        float coneAngle = 25.0f;     // Spot: cone HALF-angle, degrees
        float edgeSoftness = 0.1f;   // Spot: cone edge falloff width
        float width = 1.0f;          // Area: quad width / Beam: radius
        float height = 1.0f;         // Area: quad height
        float length = 1.0f;         // Beam: length
        float rotation = 0.0f;       // Area: extra roll about the aim axis, degrees
        bool enabled = true;
    };

    struct SpawnInfo
    {
        oc::vector<LightDesc> lights;
        bool debugDraw = false;
    };

    oc::vector<LightDesc> lights; // live copy of the authored set; gameplay edits these in place
    bool debugDraw = false;

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info);
    void update(Entity& entity, Renderer& renderer, const Transform& world); // pushes this frame's lights

    // Convenience for gameplay: null when the index is out of range.
    LightDesc* find(size_t index) { return index < lights.size() ? &lights[index] : nullptr; }
};

export const LightComponent::SpawnInfo* getLightSpawnInfo(const Entity* entity);

// Serializes a light spawn recipe into a "Component Light" node.
export void writeLightSpawnInfo(const LightComponent::SpawnInfo& info, AssetNode& out);
