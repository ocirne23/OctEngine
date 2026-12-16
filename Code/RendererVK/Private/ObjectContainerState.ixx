export module RendererVK:ObjectContainerState;

import Core;
import Core.glm;
import Core.Sphere;
import Core.fwd;
import Animation;

import File.fwd;

import :Layout;

export OC_FWD_ATTACH class RenderNode;    // declared before the friend line below, which would otherwise introduce the name (RendererVK.fwd has an extern "C++" one)
export struct ContainerMaterialOverrides; // ObjectContainer.ixx

// Everything of ObjectContainer but its public API (ObjectContainer.ixx): the load steps and the bookkeeping.
#ifndef _MSC_VER // clang: the friend line below would otherwise introduce a module-attached RendererState
export OC_FWD_ATTACH class RendererState;
#endif

export OC_FWD_ATTACH class ObjectContainerState
{
protected:

    friend class RendererState; // removeObjectContainer tears the bookkeeping below down
    friend class RenderNode;
    friend class IndirectCullComputePipeline;

    struct TempInitData;
    void initializeMeshes(const ISceneData& sceneData, TempInitData& temp, const ContainerMaterialOverrides* pOverrides);
    void initializeMaterials(const ISceneData& sceneData, TempInitData& temp, const ContainerMaterialOverrides* pOverrides);
    void initializeNodes(const ISceneData& sceneData, TempInitData& temp);

    struct NodeInfo
    {
        uint16 meshInfoIdx = UINT16_MAX;
        uint16 materialInfoIdx = UINT16_MAX;
        uint16 pipelineIdx = 0;
        uint16 alphaMode = 0;
        uint32 lodGroupIdx = UINT32_MAX; // Renderer mesh-LOD-group index (UINT32_MAX = no LOD chain)
    };

    struct NodeMeshRange
    {
        uint16 startIdx = UINT16_MAX;
        uint16 numNodes = UINT16_MAX;
    };
    oc::string m_filePath;
    // Mesh pool memory tags (MeshDataManager::memTag): the file path, and "Skinned output/<path>" for skinned outputs.
    uint16 m_memTag = 0;
    uint16 m_skinnedMemTag = 0;

    oc::vector<NodeInfo> m_nodeInfos;
    oc::vector<NodeMeshRange> m_nodeMeshRanges;
    oc::unordered_map<oc::string, uint16> m_nodePathIdxLookup;

    oc::vector<RendererVKLayout::MeshInstanceOffset> m_meshInstanceOffsets;
    oc::vector<Sphere> m_nodeBounds;
    oc::vector<Sphere> m_boundsForMeshIdx;
    // Node world transforms relative to the container root, by NodeSpawnIdx (spawnNodeForIdx rebases with them).
    oc::vector<Transform> m_nodeRootTransforms;
    // Rebased instance-offset base per NodeSpawnIdx (UINT32_MAX = not uploaded). Immutable, so shared by every instance.
    oc::vector<uint32> m_rebasedOffsetBaseForIdx;

    uint32 m_baseMeshInstanceOffsetsIdx = 0;
    uint16 m_baseMeshInfoIdx = 0;
    uint16 m_baseMaterialInfoIdx = 0;
    uint32 m_numMeshInfos = 0; // total MeshInfo slots (source meshes + generated LOD levels)

    // Teardown bookkeeping, consumed by Renderer::removeObjectContainer (~ObjectContainer).
    enum class EOwnedRange : uint8 { Vertex, Index, Skinning };
    struct OwnedDataRange
    {
        uint64 offset;
        uint64 size;
        EOwnedRange kind;
    };
    // Mega-buffer uploads this container owns. Not the ranges of a mesh stream set (MeshStreamer frees them) nor skinned outputs (their bundles).
    oc::vector<OwnedDataRange> m_ownedDataRanges;
    oc::vector<uint16> m_ownedTextures;  // texture slots uploaded by initializeMaterials
    oc::vector<uint32> m_ownedLodGroups; // static-mesh LOD groups (bundle groups are freed with their bundle)

    // Skinned source data is owned by the Renderer; this container keeps the base index + count of its entries.
    uint32 m_baseSkinnedMeshIdx = UINT32_MAX;
    uint32 m_numSkinnedMeshes = 0;
    bool m_isSkinned = false;
    uint32 m_numSkeletonBones = 0;
    oc::unique_ptr<Skeleton> m_skeleton; // copy of the source skeleton (retained for animator retargeting)
    uint32 m_skinnedIdentityOffsetIdx = UINT32_MAX; // shared identity per-mesh offset for skinned instances

    oc::vector<oc::string> m_meshNames;
    oc::vector<oc::string> m_materialNames;
};
