export module RendererVK:RenderMesh;

import Core;
import Core.glm;
import Core.Sphere;
import File;

import :Layout;
import :RenderMeshState;

// One mesh without an ObjectContainer (generated geometry: terrain chunks, ocean sectors, rocks). Renderer::createMesh uploads it;
// Renderer::spawnMeshNode places it with the caller's material. No nodes, names, materials or textures of its own.

// The CPU side, pure and callable from any job.
export struct RenderMeshData
{
    oc::vector<RendererVKLayout::MeshVertex> vertices;
    oc::vector<RendererVKLayout::MeshIndex> indices;
    Sphere bounds; // mesh-local

    // Null tangents / bitangents / texCoords default like ISceneData::createMeshScene's. texCoords.z > 1 rides the tangent's w as its MAGNITUDE
    // (tree wind payload in (1, 2), tree voxel box at 2.5, read by tree_wind.inc.glsl). Every other mesh: |w| = 1.
    void build(const MeshGeometryDesc& geometry);
};

// A terrain node's CPU side (Renderer::createTerrainMesh): compact vertices; the indices are a shared RenderMeshIndices.
export struct RenderTerrainMeshData
{
    oc::vector<RendererVKLayout::TerrainVertex> vertices; // the grid, then the node's bricks and blocks (Layout.ixx)
    Sphere bounds; // mesh-local
    float minHeight = 0.0f; // world Y over the grid
    float maxHeight = 0.0f;
};

// RAII owner of one index range that many meshes draw (Renderer::createMeshIndices; move-only). Each mesh draws it at its own vertex offset.
// Destroy every mesh that draws it first.
export class RenderMeshIndices final : public RenderMeshIndicesState
{
public:

    RenderMeshIndices() = default;
    RenderMeshIndices(RenderMeshIndices&& other) noexcept { moveFrom(other); }
    RenderMeshIndices& operator=(RenderMeshIndices&& other) noexcept;
    ~RenderMeshIndices() { destroy(); }

    bool isValid() const { return m_numIndices > 0; }
    void destroy(); // main thread

    RenderMeshIndices(const RenderMeshIndices&) = delete;
    RenderMeshIndices& operator=(const RenderMeshIndices&) = delete;

private:

    void moveFrom(RenderMeshIndices& other)
    {
        m_firstIndex = other.m_firstIndex;
        m_numIndices = other.m_numIndices;
        other.m_numIndices = 0;
    }
};

// RAII owner of the uploaded mesh and its LOD levels (move-only). Destroy every RenderNode spawned from it first; a node pushed earlier
// in the frame then draws nothing instead of stale data.
export class RenderMesh final : public RenderMeshState
{
public:

    RenderMesh() = default;
    RenderMesh(RenderMesh&& other) noexcept { moveFrom(other); }
    RenderMesh& operator=(RenderMesh&& other) noexcept;
    ~RenderMesh() { destroy(); }

    bool isValid() const { return m_meshIdx != UINT16_MAX; }
    void destroy(); // main thread (Renderer::destroyMesh)

    const Sphere& getBounds() const { return m_bounds; } // level 0's
    uint32 getFirstVertex() const { return m_firstVertex; } // in the vertex mega-buffer, in this mesh's vertex units
    float getMinHeight() const { return m_minHeight; }
    float getMaxHeight() const { return m_maxHeight; }

    RenderMesh(const RenderMesh&) = delete;
    RenderMesh& operator=(const RenderMesh&) = delete;
};

// ---- Inline bodies ----

inline void RenderMeshData::build(const MeshGeometryDesc& geometry)
{
    const uint32 numVertices = geometry.numVertices;
    vertices.resize(numVertices);
    glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
    for (uint32 i = 0; i < numVertices; ++i)
    {
        const glm::vec3 normal = geometry.normals[i];
        const glm::vec3 tangent = geometry.tangents ? geometry.tangents[i] : glm::vec3(1.0f, 0.0f, 0.0f);
        const glm::vec3 bitangent = geometry.bitangents ? geometry.bitangents[i] : glm::vec3(0.0f, 0.0f, 1.0f);
        const glm::vec3 position = geometry.positions[i];
        const float magnitude = geometry.texCoords && geometry.texCoords[i].z > 1.0f ? geometry.texCoords[i].z : 1.0f;
        vertices[i].set(position, normal,
            glm::vec4(tangent, glm::dot(normal, glm::cross(tangent, bitangent)) >= 0.0f ? magnitude : -magnitude),
            geometry.texCoords ? glm::vec2(geometry.texCoords[i]) : glm::vec2(0.0f));
        mn = glm::min(mn, position);
        mx = glm::max(mx, position);
    }
    indices.assign(geometry.indices, geometry.indices + geometry.numIndices);
    bounds.pos = (mn + mx) * 0.5f;
    bounds.radius = glm::length(mx - mn) * 0.5f;
}

inline RenderMeshIndices& RenderMeshIndices::operator=(RenderMeshIndices&& other) noexcept
{
    if (this != &other)
    {
        destroy();
        moveFrom(other);
    }
    return *this;
}

inline RenderMesh& RenderMesh::operator=(RenderMesh&& other) noexcept
{
    if (this != &other)
    {
        destroy();
        moveFrom(other);
    }
    return *this;
}
