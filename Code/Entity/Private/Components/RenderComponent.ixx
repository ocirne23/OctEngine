export module Entity:RenderComponent;

import :Entity;
import Core;
import Core.Transform;
import File;
import Spatial;
import RendererVK;

// A STATIC entity's baked look (`Static true`, World::buildStaticBake, Docs/Context/Entity/StaticBake.md): its own Render and every
// folded descendant as ONE mesh with ONE palette material. Owned by the template; main thread.
export struct StaticBake
{
    RenderMesh mesh;          // in the static entity's space
    RenderMaterial material;  // the palette: one texel per Color; each piece's UVs point at its texel
    oc::vector<AssetNode> foldedSources; // the folded children as authored: a live prefab save writes them back
    uint32 pieces = 0;        // render nodes folded in (the entity's own included)
};

export struct RenderComponent
{
    static constexpr EComponentID getId() { return EComponentID_Render; }

    ~RenderComponent() {}

    RenderNode node; // the entity's SpatialEntry (Entity::spatialEntry) takes its bounds from here
    Transform localTransform;

    struct SpawnInfo
    {
        ObjectContainer* container = nullptr;       // null = nothing to spawn
        oc::string containerName;                  // ObjectContainer reference name, kept for re-serialization
        oc::string nodePath;                       // For debug/display. nodeIdx is used at runtime for spawning.
        NodeSpawnIdx nodeIdx = NodeSpawnIdx_ROOT;
        Transform localTransform;                   // applied on top of the spawn base transform
        glm::vec3 color{ -1.0f };                   // >= 0: solid tint, the node's materials override (`Color r g b`)
        float emissive = 0.0f;                      // > 0 with a Color: the tint glows (`Emissive s`); UNLIT containers only
        bool skinned = false;                       // spawn a skinned node (GPU skinning) instead of a static one
        oc::string rigType;                         // skinned only: "Humanoid" / "Generic"
        // A Static entity: the spawn draws the bake instead of the container node. The fields above stay the entity's own Render as
        // authored (empty container: it has none), for the writers.
        oc::shared_ptr<const StaticBake> bake;
    };

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info);
    // Requires a valid node. The spatial refresh and culled submit are Entity::updateSelf's (see CullMode).
    void place(const Transform& world);
};

export const RenderComponent::SpawnInfo* getRenderSpawnInfo(const Entity* entity);

// Serializes a render spawn recipe into a "Component Render" node; mirror of World::buildRenderSpawnInfo.
export void writeRenderSpawnInfo(const RenderComponent::SpawnInfo& info, AssetNode& out);
