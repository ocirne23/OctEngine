export module RendererVK:RenderTreeSet;

import Core;
import Core.glm;
import Core.Transform;

import :Layout;
import :RenderMesh;
import :RenderTreeSetState;

// RAII owner of a set of procedural tree pieces (move-only, like RenderMesh). A fixed table of piece types plus CHUNKS of placed
// pieces, added and removed at run time into a fixed piece capacity. ONE set draws per frame. MAIN THREAD, except render.
// Destroying it drains the GPU first. The set must die before the meshes and materials its types name: declare it after them.
export class RenderTreeSet final : public RenderTreeSetState
{
public:

    // ---- The value types ----

    struct Rep // one representation; mesh nullptr = none. A spawned-on mesh is a chain's LEVEL 0.
    {
        const RenderMesh* mesh = nullptr;
        uint16 material = 0;
        RendererVKLayout::EPipelineIndex pipeline = RendererVKLayout::EPipelineIndex::LitOpaque;
    };

    struct Type
    {
        // The meshes (the main pass up to the voxel tier). barkFade / leavesFade: the same meshes with fade-OUT materials (the crossfade band).
        Rep bark, barkFade, leaves, leavesFade;
        // Leaf colours (linear) for a MATERIAL_FLAG_LEAF material: the leaf texture holds no colour (TreeRecords.md).
        glm::vec3 leafColour{ 0.0f };
        glm::vec3 leafTone{ 0.0f };
        glm::vec3 leafAccent{ 0.0f };
        glm::vec3 leafTwig{ 0.0f };
        // The voxel tier (LitTreeVoxel; mesh nullptr = none). Past farDistance it replaces the meshes in the main pass. Its mesh is the grid's
        // box: the FIRST 6 INDICES are the bottom face, and every draw of it takes those 6 indices as a rectangle.
        Rep voxel;
        // The voxel grid, read from the type table. REQUIRED with `voxel`. voxelGridSize 0 = none. The box is in mesh-local space.
        glm::vec3 voxelGridMin{ 0.0f };
        glm::vec3 voxelGridSize{ 0.0f };
        uint16 voxelGridOpacityTexture = 0; // the grid's opacity atlas and its brick index (u_textures indices)
        uint16 voxelGridIndexTexture = 0;
        uint8 voxelGridLog2Res = 0;         // index texture header: log2 of level 0's voxels per axis, the levels, log2 of bricks per atlas row
        uint8 voxelGridLevels = 0;
        uint8 voxelGridLog2Cols = 0;
        float farDistance = 0.0f; // the mesh -> voxels switch distance (m); 0 = always the mesh
        float fadeWidth = 1.0f;   // crossfade band (m), centred on farDistance
        // The shadow billboard (mesh nullptr = the meshes cast). Its own representation for the sun shadows and the rays (a BLAS).
        // Never in the main pass, so its `pipeline` is not read.
        Rep shadowBillboard;
        // The far voxel trees (TreeVoxelFarPipeline) draw this type too. Off for bushes.
        bool farRing = true;
        // Beyond this distance (m) from the shadow cascades' centre it casts no sun shadow. 0 = no limit.
        float shadowDistance = 0.0f;
        // Wind bend / sway (tree_wind.inc.glsl), 0..4: a species' stiffness.
        float windTrunk = 1.0f;
        float windBranch = 1.0f;
        // The far-tree volume's view of the type: extinction (1/m) over [densityMin, densityMax], densityRes^3 floats (x fastest).
        // nullptr = not in the volume.
        const float* density = nullptr;
        uint32 densityRes = 0;
        glm::vec3 densityMin{ 0.0f };
        glm::vec3 densityMax{ 0.0f };
        glm::vec3 albedo{ 0.1f, 0.16f, 0.07f }; // the leaf colour of its volume
        // A solid (a rock): `density` is its occupancy (0..1). With solidOwnColour (dead wood), its colour is `albedo`.
        bool solid = false;
        bool solidOwnColour = false;
    };

    struct Piece
    {
        Transform transform;      // never moves
        glm::vec3 centre{ 0.0f }; // world centre + radius of the whole piece
        float radius = 0.0f;
        uint32 type = 0;
    };

    struct ChunkDraw { uint32 chunk; uint32 passMask; };  // one drawn chunk and the PASS_* it draws in

    // ---- Lifetime ----

    // Types fixed; chunks are added into pieceCapacity piece slots at run time (no growth, no GPU drain). After beginFrame.
    static RenderTreeSet create(oc::span<const Type> types, uint32 pieceCapacity);

    RenderTreeSet() = default;
    RenderTreeSet(RenderTreeSet&& other) noexcept { moveFrom(other); }
    RenderTreeSet& operator=(RenderTreeSet&& other) noexcept;
    ~RenderTreeSet() { destroy(); }

    bool isValid() const { return m_setId != UINT32_MAX; }
    void destroy();

    // ---- The chunks ----

    uint32 addChunk(oc::span<const Piece> pieces); // the chunk's index (ChunkDraw::chunk), or UINT32_MAX: no room
    // Piece slots are reused NUM_FRAMES_IN_FLIGHT frames later; the index is free from the next frame on.
    void removeChunk(uint32 chunk);

    // ---- Drawing ----

    void bind() const; // every frame the set draws, before its render (a change re-records)

    // This frame's drawn chunks with their PASS_* bits. ANY THREAD, once per frame between beginFrame and present.
    // distanceScale multiplies every type's farDistance.
    void render(oc::span<const ChunkDraw> chunks, float distanceScale, bool forceFar) const;

    // ---- Not copyable ----

    RenderTreeSet(const RenderTreeSet&) = delete;
    RenderTreeSet& operator=(const RenderTreeSet&) = delete;
};

// ---- Inline bodies ----

inline RenderTreeSet& RenderTreeSet::operator=(RenderTreeSet&& other) noexcept
{
    if (this != &other)
    {
        destroy();
        moveFrom(other);
    }
    return *this;
}
