export module Entity:CollisionCache;

import Core;
import Core.glm;
import File.fwd;
import Physics;
import Spatial;

// Asset -> physics bridge: builds collision shapes from loaded scene data and caches them. Its CPU copy of a container's
// geometry also feeds the static bake (appendRenderGeometry). The "Col_" proxy rules: Docs/Context/Physics/PhysicsComponent.md.
struct CollisionSource;

export class CollisionCache
{
public:

    struct RenderGeometry
    {
        oc::vector<glm::vec3> positions;
        oc::vector<glm::vec3> normals;
        oc::vector<uint32> indices;
    };

    // Snapshots a container's geometry at load time; no-op if already captured.
    void captureSource(const oc::string& containerName, const ISceneData& sceneData);
    bool hasSource(const oc::string& containerName) const { return oc::contains(m_sources, containerName); }

    // Flattened points for one node. Empty when the container was not captured.
    oc::vector<glm::vec3> buildHullPoints(const oc::string& containerName, const oc::string& nodePath) const;

    // Appends what a render spawn of the node draws (no Col_ proxies, no LOD levels above 0), placed by `transform`.
    // False when the container was not captured, the node is unknown, or it adds no triangles.
    bool appendRenderGeometry(const oc::string& containerName, const oc::string& nodePath, const glm::mat4& transform, RenderGeometry& out) const;

    // Triangle BVH for one node, cached per container|node. Null when not captured or the node has no triangles.
    oc::shared_ptr<PhysicsMesh> getOrBuildMesh(const oc::string& containerName, const oc::string& nodePath);

    // Occluder triangles of a mesh built by getOrBuildMesh. Null if never built.
    oc::shared_ptr<const OccluderData> getOccluders(const oc::string& containerName, const oc::string& nodePath) const;

private:

    static oc::string meshKey(const oc::string& containerName, const oc::string& nodePath) { return containerName + "|" + nodePath; }

    oc::unordered_map<oc::string, oc::shared_ptr<const CollisionSource>> m_sources; // key: container name
    oc::unordered_map<oc::string, oc::shared_ptr<PhysicsMesh>> m_meshes;            // key: container|node
    oc::unordered_map<oc::string, oc::shared_ptr<const OccluderData>> m_occluders;  // key: container|node
};
