export module RendererVK:ObjectContainer;

import Core;
import Core.fwd;
import Core.glm;
import Core.Sphere;
import Core.Transform;
import Animation;

import File.fwd;

import :EntityPreviewTypes;
import :Layout;
import :ObjectContainerState;

export class RenderNode;

export enum NodeSpawnIdx : uint16
{
    NodeSpawnIdx_ROOT = 0,
    NodeSpawnIdx_INVALID = UINT16_MAX
};

// Passed to ObjectContainer::initialize(): every material is forced onto pipelineIdx, and (unless useSceneTextures) uses the texture indices here.
export struct ContainerMaterialOverrides
{
    uint16 diffuseTexIdx = RendererVKLayout::FALLBACK_DIFFUSE_TEX_IDX;
    uint16 normalTexIdx = RendererVKLayout::FALLBACK_NORMAL_TEX_IDX;
    uint16 metalRoughnessTexIdx = UINT16_MAX;
    bool excludeFromRayTracing = false;
    bool useSceneTextures = true;
    // Skip meshopt LOD-chain generation. Use it for containers that are a LOD scheme already (terrain, ocean): RT shares one BLAS,
    // so a generated chain makes reflection rays hit different geometry than the raster draws.
    bool disableGeneratedLods = false;
    RendererVKLayout::EPipelineIndex pipelineIdx = RendererVKLayout::EPipelineIndex::UnlitOpaque;
};

// A loaded model: its meshes, materials and node tree in the renderer's tables, spawned as RenderNodes.
export class ObjectContainer final : public ObjectContainerState
{
public:

    using MaterialOverrides = ContainerMaterialOverrides;

    // ---- Lifetime ----

    ObjectContainer() = default;
    ~ObjectContainer();

    bool initialize(const ISceneData& sceneData, const MaterialOverrides* pOverrides = nullptr);
    bool isValid() const { return !m_nodeInfos.empty(); }
    const oc::string& getFilePath() const { return m_filePath; }

    // ---- Nodes ----

    NodeSpawnIdx getSpawnIdxForPath(const oc::string& nodePath) const;
    // All node paths in this container (for the Entity Editor's picker).
    oc::vector<oc::string> getNodePaths() const;
    void getRootTransformForIdx(NodeSpawnIdx idx, Transform& transform);
    // True when every mesh instance a spawn of idx makes draws on `pipeline` (false for a node with none).
    bool drawsOnlyOn(NodeSpawnIdx idx, RendererVKLayout::EPipelineIndex pipeline) const;

    // ---- Spawning ----

    RenderNode spawnNodeForPath(const oc::string& nodePath, const Transform& transform);
    RenderNode spawnRootNode(const Transform& transform);
    RenderNode spawnNodeForIdx(NodeSpawnIdx idx, const Transform& transform);

    // ---- Skinning ----

    // True when this container has skinned meshes. Spawn with spawnSkinnedNode and drive it with an AnimationPlayer.
    bool isSkinned() const { return m_isSkinned; }
    uint32 getNumSkeletonBones() const { return m_numSkeletonBones; }
    RenderNode spawnSkinnedNode(const Transform& transform);

    // ---- The Entity Editor's preview: what a spawn would draw, as plain data, creating nothing ----

    // Appends one mesh per node instance (skinned: the bind pose) placed at `world`; returns the bounds in world space.
    Sphere appendPreviewMeshes(NodeSpawnIdx idx, bool skinned, const Transform& world, const glm::vec3& tint, bool highlighted, oc::vector<EntityPreviewMesh>& out) const;

    // The container's own copy of the source skeleton (null if not skinned). Clips retarget against it by bone name.
    const Skeleton* getSkeleton() const { return m_skeleton.get(); }

    // ---- Not copyable ----

    ObjectContainer(const ObjectContainer&) = delete;
    ObjectContainer(const ObjectContainer&&) = delete;
    ObjectContainer& operator=(const ObjectContainer&) = delete;
    ObjectContainer& operator=(const ObjectContainer&&) = delete;
};
