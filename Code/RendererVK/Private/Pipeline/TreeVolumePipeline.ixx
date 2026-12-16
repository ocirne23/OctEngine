export module RendererVK:TreeVolumePipeline;

import Core;
import Core.glm;

import :VK;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :ComputePipeline;
import :GraphicsPipeline;
import :DescriptorSet;
import :Layout;
import :RenderParams;
import :TreeRecordPool;
import :PushBlock;
import Settings.fwd;

// Far trees as a marched polar volume: bake, march, temporal, apply. Rules: FarTrees.md and FarTreeShading.md.
// Desktop only. Every image stays in GENERAL for life. The type layout below is mirrored in tree_volume_splat.cs.glsl.

// Type volume: box, mip chain in the data buffer, mean albedo. res 0 = adds nothing. albedo.w 0 = a solid (rock).
export struct TreeVolumeTypeGpu
{
    glm::vec3 boxMin{ 0.0f };
    uint32 offset = 0;
    glm::vec3 boxMax{ 0.0f };
    uint32 res = 0;
    glm::vec4 albedo{ 0.0f };
};
static_assert(sizeof(TreeVolumeTypeGpu) == 48);

// ---- The passes' push blocks ----
// Volume params (TV_PUSH_VOL, pc_vol_*): the centre per dispatch, the rest lockable (registerPushFields).
struct TvVolPush
{
    PushGroup g;
    PushValue<glm::vec2> centre = g("centre");          // world XZ of the bake centre
    PushValue<float> rMin = g("rMin");                  // m: the volume's inner radius (horizontal)
    PushValue<float> rMax = g("rMax");                  // m: its outer radius ("Far end")
    PushValue<uint32> angularRes = g("angularRes");     // texels around
    PushValue<uint32> radialRes = g("radialRes");       // texels from rMin to rMax
    PushValue<uint32> slices = g("slices");             // height slices
    PushValue<float> height = g("height");              // m above the terrain the volume covers
};
// tree_volume_splat.cs.glsl: the detail chunks' records.
struct SplatPush
{
    PushGroup g;
    PushValue<uint64> map = g("map", "TreeRecordMap");     // the chunk map
    PushValue<uint64> types = g("types", "TypeList");      // the world set's volume types
    PushValue<uint64> data = g("data", "FloatList");
    PushValue<uint32> numRecords = g("numRecords");        // this dispatch's detail records (one workgroup each)
    PushValue<uint32> mapSize = g("mapSize");              // the chunk map's size
    TvVolPush vol{ { g.block, "vol_" } };
    PushValue<uint64> records = g("records", "TreeRecordWords"); // each chunk's ground, then its records
    PushValue<uint64> detailChunks = g("detailChunks", "DetailList"); // uvec4 per detail chunk: coord, its first record's pool word, its first workgroup
    PushValue<uint64> recordTypes = g("recordTypes", "RecordTypeList");
    PushValue<float> chunkSize = g("chunkSize");
    PushValue<uint32> worldSeed = g("worldSeed");
    PushValue<uint32> numDetailChunks = g("numDetailChunks");
    PushValue<uint32> numRecordTypes = g("numRecordTypes");
    PushValue<uint32> wgOffset = g("wgOffset");            // this dispatch's first record (the bake spreads them over frames)
    PushValue<float> rockExtinction = g("rockExtinction"); // lockable: a SOLID type's extinction (1/m) over its occupancy ("Far rock extinction")
};
// tree_volume_records.cs.glsl: the records' mass per column.
struct RecordsPush
{
    PushGroup g;
    PushValue<uint64> records = g("records", "RecordList");
    PushValue<uint64> chunks = g("chunks", "ChunkList");
    PushValue<uint64> types = g("types", "TypeList");
    PushValue<uint32> numChunks = g("numChunks");          // this dispatch's
    PushValue<uint32> numTypes = g("numTypes");
    PushValue<float> chunkSize = g("chunkSize");
    PushValue<uint32> worldSeed = g("worldSeed");
    TvVolPush vol{ { g.block, "vol_" } };
    PushValue<float> recordDetail = g("recordDetail");     // lockable, m: the chunks whose centre lies within this of the bake centre splat in detail instead
    PushValue<float> rockExtinction = g("rockExtinction"); // lockable: a rock record's mass: its occupied volume x scale^3 x this
    PushValue<uint32> chunkOffset = g("chunkOffset");      // this dispatch's first chunk (the bake spreads the chunks over frames)
};
// tree_volume_far.cs.glsl: the columns' floor from the terrain + their slices.
struct FarPush
{
    PushGroup g;
    PushValue<uint64> types = g("types", "TypeList");
    PushValue<uint32> numTypes = g("numTypes");
    PushValue<uint32> mapSize = g("mapSize");
    TvVolPush vol{ { g.block, "vol_" } };
    PushValue<uint64> records = g("records", "TreeRecordWords"); // the chunks' ground
    PushValue<uint64> map = g("map", "TreeRecordMap");
    PushValue<float> chunkSize = g("chunkSize");
    PushValue<uint32> rowOffset = g("rowOffset");          // this dispatch's first radial row (a multiple of the 8-row group)
};
// tree_volume_resolve.cs.glsl (the column colour needs the columns' world positions).
struct ResolvePush
{
    PushGroup g;
    TvVolPush vol{ { g.block, "vol_" } };
    PushValue<uint32> sliceOffset = g("sliceOffset");      // this dispatch's first texel layer
    PushValue<uint32> columnPass = g("columnPass");        // 1: the per-column colour pass (before any conversion); 0: convert the layers in place
    PushValue<uint32> numRock = g("numRock");              // the bound rock textures (RecordParams::numRock, <= ROCK_TEXTURES)
};
// tree_volume_floor_smooth.cs.glsl.
struct FloorSmoothPush
{
    PushGroup g;
    PushValue<uint32> angularRes = g("vol_angularRes");    // lockable
    PushValue<uint32> radialRes = g("vol_radialRes");      // lockable
    PushValue<int32> floorSmoothing = g("floorSmoothing"); // lockable: columns each way (> 0)
    PushValue<uint32> radialAxis = g("radialAxis");        // 0 = along the angle (wraps), 1 = along the radius (clamps)
};
// tree_volume_march.cs.glsl: the shown bake's geometry and this frame's start. Scale and pixel skip are baked defines.
struct MarchPush
{
    PushGroup g;
    TvVolPush vol{ { g.block, "vol_" } };
    PushValue<glm::uvec2> size = g("size");                // the MARCH image's size (half the render size at "Far half res")
    PushValue<float> startDistance = g("startDistance");   // m from the CAMERA: the volume fades in from here, over u_foliage_farOverlap
    PushValue<glm::uvec2> fullSize = g("fullSize");        // the render size (the scene depth)
};
// cloud_temporal.cs.glsl under TREE_TEMPORAL (the scale and the checkerboard are baked).
struct TemporalPush
{
    PushGroup g;
    PushValue<uint32> viewIndex = g("viewIndex");
    PushValue<uint32> width = g("width");
    PushValue<uint32> height = g("height");
    PushValue<float> maxDist = g("vol_rMax");              // lockable: the march's max distance (the far volume's end)
};
// tree_volume_upsample.cs.glsl.
struct UpsamplePush
{
    PushGroup g;
    PushValue<glm::uvec2> size = g("size");                // the render size
    PushValue<float> maxDist = g("vol_rMax");              // lockable: the march's max distance
};

export class TreeVolumePipeline final
{
public:
    TreeVolumePipeline();
    ~TreeVolumePipeline();
    TreeVolumePipeline(const TreeVolumePipeline&) = delete;

    void initialize(uint32 width, uint32 height, vk::RenderPass sceneRenderPass);
    void recreateImages(uint32 width, uint32 height); // the march outputs (render size)
    void reloadShaders(vk::RenderPass sceneRenderPass); // the caller has waited for the GPU
    void markDirty() { m_dirty = true; }               // the records or the set's types changed: re-bake (after a running bake)
    // A running bake whose inputs are going away is dropped. One already handing over finishes first.
    void invalidate()
    {
        m_dirty = true;
        if (m_job.active && !handingOver())
        {
            m_job.active = false;
            m_jobDropped = true; // the next record() holds the next start back (its snapshots may still be read)
        }
    }
    // The frame UBO's u_foliage_handover* as of this frame's real time (built before record(), which alone changes the state):
    // xy = the new bake's centre, z = the cross-fade to it (0..1, the fraction of rays that pick it), w unused; all 0
    // without one.
    glm::vec4 handoverUbo() const;
    float handoverFade() const;
    // The frame the running bake started on (UINT64_MAX: none): the record pool keeps the chunks it saw alive.
    uint64 bakeHoldSince() const { return m_job.active ? m_job.startFrame : UINT64_MAX; }
    // Before recording (main thread): (re)creates the volume when its resolution changed, and the temporal images
    // when the temporal blend is first turned on - drains the GPU then. Also re-bakes the two push lists when they are
    // dirty and reloads the passes whose consts changed.
    void prepare(const FarTreeParams& settings);

    // Lockable push values, registered before initialize. Bake passes take the live settings; march passes take the shown bake's.
    void registerPushFields(const FarTreeParams& settings);
    oc::array<PushBlock*, 8> pushBlocks()
    {
        return { &m_splatBlock, &m_resolveBlock, &m_floorSmoothBlock, &m_recordsBlock, &m_farBlock,
            &m_marchBlock, &m_temporalBlock, &m_upsampleBlock };
    }

    // World tree records (TreeRecordPool): near the bake centre each record is splatted in detail; beyond, it adds its mass per column.
    struct RecordSource
    {
        vk::DeviceAddress records = 0;     // uint32 per record; each chunk's ground right before its records
        vk::DeviceAddress map = 0;         // TreeRecordMapGpu, mapSize^2 (the chunk map: a position's ground)
        uint32 mapSize = 0;
        vk::DeviceAddress chunks = 0;      // TreeRecordChunkGpu per chunk
        oc::span<const TreeRecordChunkGpu> chunksCpu; // the same table on the CPU: the bake's snapshot, its detail chunks
        oc::span<const TreeRecordMapGpu> mapCpu;      // the chunk map on the CPU: the bake's snapshot
        vk::DeviceAddress types = 0;       // TreeRecordTypeGpu per record type
        vk::DeviceAddress volumeTypes = 0; // the world set's TreeVolumeTypeGpu (the variants' grids)
        vk::DeviceAddress volumeData = 0;
        uint32 numChunks = 0;
        uint32 numTypes = 0;
        float chunkSize = 256.0f;
        uint32 worldSeed = 1;
    };
    // ROCKS (R5): the climate's bedrock colour per column comes from the terrain's ROCK splat materials - their diffuse
    // textures' smallest mip (the mean), weighted by the climate boxes as the terrain picks them (the resolve).
    static constexpr uint32 ROCK_TEXTURES = 8;
    struct RecordParams
    {
        Buffer& ubo;
        // The terrain's rock materials' diffuse views, in slot order (ROCK_TEXTURES of them: a fallback past the count,
        // u_terrain_numRock, which the resolve reads from the UBO).
        oc::span<const vk::ImageView> rockTextures;
        uint32 numRock = 0;           // the real ones among them: min(u_terrain_numRock, ROCK_TEXTURES), 0 without a splat set
        vk::ImageView sceneDepthView; // SCENE_DEPTH_SAMPLED_LAYOUT, after the opaque stages
        vk::Sampler sceneDepthSampler;
        vk::ImageView terrainView;    // the baked terrain-data cascades (SHADER_READ_ONLY)
        vk::Sampler terrainSampler;
        vk::ImageView skyMapView;     // GI's sky bake (GENERAL; baked earlier this frame): the canopy's sky light
        vk::Sampler skyMapSampler;
        vk::ImageView cloudShadowView; // the cloud Beer shadow map (GENERAL): the sun on the canopy under clouds
        vk::Sampler cloudShadowSampler;
        vk::ImageView factionView;     // the game's faction map (SHADER_READ_ONLY): the march tints the far trees by it
        vk::Sampler factionSampler;
        glm::vec3 cameraPos{ 0.0f };
        float startDistance = 0.0f;   // the march's start (3D, m): "Far start" scaled with the camera's height
                                      // (Renderer::farTreesStart), the voxel trees' hand-over
        RecordSource records;
        const FarTreeParams& settings;
        uint32 frameNumber = 0;       // monotonic: the history is last frame's only when this follows the last march
    };
    // Into the primary after the opaque stages: this frame's share of the bake, then the march. updateBake runs first (CPU only).
    // Open a GPU scope only when a bake runs: an empty scope times the next workload in the force passes' secondary CB.
    bool updateBake(const RecordParams& params);
    bool ready(const FarTreeParams& s) const; // prepare() ran for these settings' resolutions: the march records
    void recordBake(vk::CommandBuffer cmd, uint32 frameIdx, const RecordParams& params);
    // Phased march for the post-scene compute group. marchPrepare records what must precede its input barrier and returns the phase count.
    // recordMarchPhase records one phase without barriers; the caller orders them.
    uint32 marchPrepare(vk::CommandBuffer cmd, const RecordParams& params);
    void recordMarchPhase(vk::CommandBuffer cmd, uint32 frameIdx, uint32 phase, const RecordParams& params);
    // The fullscreen apply (fog OFF); the caller is inside the scene-colour render pass with the viewport set.
    void recordApply(CommandBuffer& commandBuffer, uint32 frameIdx);
    // The result of a frame slot (GENERAL, render size): rgb = in-scatter, a = transmittance; and the
    // transmittance-weighted mean distance (R16F, m). With the fog ON the fog apply composites them inside the fog.
    vk::ImageView getOutView(uint32 frameIdx) const { return m_out[frameIdx].view; }
    vk::ImageView getOutDepthView(uint32 frameIdx) const { return m_outDepth[frameIdx].view; }
    vk::Sampler getSampler() const { return m_linearSampler; }

private:
    struct Image
    {
        vk::Image image;
        VmaAllocation memory{};
        vk::ImageView view;
    };
    void buildSplatLayout(ComputePipelineLayout& layout, uint32 floorPass);
    void buildResolveLayout(ComputePipelineLayout& layout);
    void buildFloorSmoothLayout(ComputePipelineLayout& layout);
    void buildClearLayout(ComputePipelineLayout& layout);
    void buildCopyLayout(ComputePipelineLayout& layout);
    void snapshotRecords(const RecordParams& params, const oc::function<void(Buffer&, const void*, size_t, const char*)>& upload);
    void setBakeBudgets();
    void buildRecordsLayout(ComputePipelineLayout& layout);
    void buildFarLayout(ComputePipelineLayout& layout);
    void buildMarchLayout(ComputePipelineLayout& layout, bool temporalOut, uint32 scale, uint32 skip, bool handover = false);
    // Builds (or rebuilds) a march variant and its TREE_HANDOVER twin with the same defines. False when either failed.
    bool buildMarchPair(ComputePipeline& march, ComputePipeline& handover, bool temporalOut, uint32 scale, uint32 skip, bool reload);
    bool handingOver() const { return m_job.active && (m_job.stage == EBakeStage::Handover || m_job.stage == EBakeStage::Copy); }
    void buildTemporalLayout(ComputePipelineLayout& layout, uint32 scale, bool checker);
    void buildUpsampleLayout(ComputePipelineLayout& layout);
    void buildApplyLayout(GraphicsPipelineLayout& layout);
    void buildFloorMaxLayout(ComputePipelineLayout& layout, bool dilate);
    vk::Extent3D floorMaxExtent() const; // the max-floor grid's size (from m_angularRes / m_radialRes)
    void createVolume(uint32 angularRes, uint32 radialRes, uint32 slices);
    void createTemporalImages(uint32 scale);
    void destroyTemporalImages();
    void destroyImage(Image& image);
    // The bake spreads over frames: startBake snapshots its inputs, stepBake runs one share per frame.
    void startBake(const RecordParams& params, uint32 frameNumber, glm::vec2 centre);
    // Bake ahead: the camera's velocity x the last bake's duration, capped at the ring's margin.
    void trackCamera(glm::vec2 camera);
    glm::vec2 bakeLead(const FarTreeParams& s) const;
    void stepBake(vk::CommandBuffer cmd, uint32 frameIdx, const RecordParams& params);
    // The settings this frame's march reads: the shown bake's (m_bakedSettings), or the new one's after a swap in recordBake.
    const FarTreeParams& marchSettings() const;
    // The blocks' passes rebuilt after a const changed (prepare; the GPU is idle). No re-bake (reloadShaders' m_dirty).
    void reloadBakePasses();
    void reloadMarchPasses();

    // The push blocks: the bake passes' ...
    PushBlock m_splatBlock;       // the splat passes (the splat, the floor coverage, the floor)
    SplatPush m_splatPush{ { m_splatBlock } };
    PushBlock m_resolveBlock;
    ResolvePush m_resolvePush{ { m_resolveBlock } };
    PushBlock m_floorSmoothBlock;
    FloorSmoothPush m_floorSmoothPush{ { m_floorSmoothBlock } };
    PushBlock m_recordsBlock;
    RecordsPush m_recordsPush{ { m_recordsBlock } };
    PushBlock m_farBlock;
    FarPush m_farPush{ { m_farBlock } };
    // ... and the march passes'.
    PushBlock m_marchBlock;       // the march pairs (plain + temporal, each with its hand-over twin)
    MarchPush m_marchPush{ { m_marchBlock } };
    PushBlock m_temporalBlock;
    TemporalPush m_temporalPush{ { m_temporalBlock } };
    PushBlock m_upsampleBlock;
    UpsamplePush m_upsamplePush{ { m_upsampleBlock } };

    // tree_volume_splat.cs, per pass: [0] the splat, [1] its TREE_FLOOR_PASS 1 variant (the coverage per column), [2] its
    // TREE_FLOOR_PASS 2 variant (the dominant tree's base).
    oc::array<ComputePipeline, 3> m_splatPipelines;
    oc::array<DescriptorSet, 3 * RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_splatSets;
    ComputePipeline m_resolvePipeline;
    ComputePipeline m_clearPipeline;       // tree_volume_clear.cs: the accumulation, a slice range per dispatch
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_clearSets;
    ComputePipeline m_copyPipeline;        // tree_volume_copy.cs: the new bake's extinction -> the density, after the hand-over
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_copySets;
    // The march's TREE_HANDOVER variants (the plain one and the temporal one, the same baked scale / skip as theirs): run
    // only while a hand-over lasts.
    ComputePipeline m_marchHandoverPipeline;
    ComputePipeline m_marchTemporalHandoverPipeline;
    ComputePipeline m_floorSmoothPipeline; // the floor's separable blur (floor -> floorCover -> floor)
    ComputePipeline m_recordsPipeline;     // tree_volume_records.cs: the records' mass per column
    ComputePipeline m_farPipeline;        // tree_volume_far.cs: the columns' floor from the terrain + their slices
    // tree_volume_floor_max.cs: the floor -> the block max, then (TREE_FLOOR_MAX_DILATE) the dilated max-floor grid.
    ComputePipeline m_floorMaxPipeline;
    ComputePipeline m_floorDilatePipeline;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT * 2> m_floorMaxSets; // per slot: the two passes
    ComputePipeline m_marchPipeline;
    ComputePipeline m_marchTemporalPipeline; // TREE_TEMPORAL_OUT: the log2 distances for the temporal pass
    // What the baked variants were compiled with (record() dispatches by these, never by the live settings):
    uint32 m_plainBakedSkip = 1;          // m_marchPipeline's TREE_MARCH_SKIP (the default setting: 1 of 2)
    uint32 m_temporalBakedScale = 1;      // m_marchTemporalPipeline / m_temporalPipeline's scale ...
    bool m_temporalBakedChecker = false;  // ... and checkerboard
    ComputePipeline m_temporalPipeline;      // cloud_temporal.cs.glsl, TREE_TEMPORAL
    ComputePipeline m_upsamplePipeline;      // tree_volume_upsample.cs.glsl ("Far half res")
    GraphicsPipeline m_applyPipeline;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_resolveSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_recordsSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_farSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT * 2> m_floorSmoothSets; // per slot: the two axes
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_marchSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_temporalSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_upsampleSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_applySets;

    // R32UI 3D, four slices per texel (8-bit fixed-point sums). After the resolve, each slice is an sRGB code.
    Image m_accum;
    vk::ImageView m_accumFloatView; // ... read as RGBA8_SRGB (MUTABLE_FORMAT): the new bake's density during the hand-over
    oc::array<vk::ImageView, 3> m_accumChannelViews{}; // ... the same, channel 1 / 2 / 3 swizzled into R (the march's single-value reads)
    uint32 m_accumDepth = 0;        // (m_slices + 3) / 4
    Image m_density; // 3D extinction (1/m): R8 sRGB-encoded (tree_volume.inc.glsl TV_DENSITY_R8; this view = R8_UNORM), else R16F
    vk::ImageView m_densitySrgbView; // ... the R8 one's R8_SRGB view (MUTABLE_FORMAT): the march samples it; null for R16F
    // FRONT (m_front: the march's) and BACK (the running bake's) copies, swapped at the bake's last step:
    oc::array<Image, 2> m_colour; // RGBA8 2D: the albedo per column; a = 1 - its ROCK fraction (the march's rock lighting)
    // Their R32UI views: the records stage writes colour + far type (alpha) by one atomic min; the resolve sets the alpha back.
    oc::array<vk::ImageView, 2> m_colourTypeView{};
    // Not a front/back pair: the bake's floor (R32UI, atomic max) and the shown floor (R16UI, converted by the copy stage).
    Image m_floorBake;
    Image m_floorShown;
    // RG32F 2D, one texel per FLOOR_MAX_BLOCK^2 columns (the march's skip): x = the highest floor within one block each
    // way, y = AHEAD - over this row and every row farther out, TV_FLOOR_AHEAD_SECTORS blocks each way.
    oc::array<Image, 2> m_floorMax;
    Image m_floorBlock; // R32F: the undilated block max (the bake's last step only)
    uint32 m_front = 0;
    Image m_floorCover; // R32UI 2D: the largest tree coverage per column (the floor's first pass); then the smoothing's
                        // temporary; then the records' mass (below)
    // (The records' mass per column - R32UI 2D, fixed point, TV_AMOUNT_SCALE - lives in m_floorCover's memory: the floor
    // passes and the smoothing are done with it before the records' mass stage zeroes it.)
    // R32UI 2D: the ROCKS' share of a column, in the accumulation's units summed over the slices (the detail splat's
    // solid voxels, the far records' rock mass / the slice height). The resolve: rock fraction = this / the column's
    // sum -> the colour's alpha (1 - fraction) and its rgb toward the climate's bedrock.
    Image m_rockSum;
    oc::array<Image, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_out;      // RGBA16F, render size: in-scatter + T
    oc::array<Image, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_outDepth; // R16F: the weighted mean distance (m)
    // Temporal images, only while the temporal path is on (RGBA16F at the march size).
    Image m_raw;
    Image m_rawDepth;
    oc::array<Image, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_histDepth;
    oc::array<Image, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_histColour;
    bool m_hasTemporalImages = false;
    uint32 m_temporalScale = 1; // 1, or 2 at "Far half res"
    // This frame's march, from marchPrepare to the phases.
    struct MarchFrame
    {
        bool temporal = false;
        bool checker = false;
        bool quad = false;
        bool handover = false;
        uint32 scale = 1;
        uint32 marchWidth = 0;
        uint32 marchHeight = 0;
    };
    MarchFrame m_marchFrame;
    vk::Sampler m_linearSampler; // u repeats (the volume's angle)
    vk::Sampler m_mipSampler;    // every mip (the rock textures' smallest: their mean colour)
    vk::Sampler m_screenSampler; // clamp: the temporal pass's screen images
    uint32 m_lastPlainMarchFrame = UINT32_MAX; // ... of the last plain PIXEL-SKIP march (else UINT32_MAX)
    int m_lastSkipMode = 0;                    // its mode (a change restarts the latest images)
    // The plain pixel skip's latest march per pixel (render size; only while the plain path skips pixels): colour
    // RGBA16F + distance R16F, cleared to "no trees, distance 0" at every restart.
    Image m_latest;
    Image m_latestDepth;
    bool m_hasLatest = false;
    void createLatestImages();
    void destroyLatestImages();
    uint32 m_width = 0;
    uint32 m_height = 0;
    uint32 m_angularRes = 0;
    uint32 m_radialRes = 0;
    uint32 m_slices = 0;

    // The baked state (the FRONT: what the march reads): re-bake when any of it changes.
    bool m_dirty = true;
    double m_dirtySinceSec = -1.0; // real time m_dirty was first seen set since the last bake start (-1: clean)
    bool m_baked = false;
    glm::vec2 m_centre{ 0.0f };
    // The FarTreeParams copies (this one and BakeJob::settings) are boxed so this interface needs only Settings.fwd.
    oc::unique_ptr<FarTreeParams> m_bakedSettings;

    // The running bake (the BACK).
    // Resolve: in place, slice ranges (a column pass first). FloorMax: the max-floor grid, then the hand-over (an earlier
    // bake on screen) or straight to the copy. Handover: the march's TREE_HANDOVER variant cross-fades over "Far swap
    // time". Copy: the new extinction -> the density, slice ranges; then the swap.
    enum class EBakeStage : uint8 { Clear, FloorCover, Floor, Smooth, Splat, RecordMass, FarColumns, Resolve, FloorMax, Handover, Copy };
    struct BakeJob
    {
        bool active = false;
        EBakeStage stage = EBakeStage::Clear;
        // Each stage takes a share of the bake's frames.
        uint32 progress = 0;      // the units done in this stage (slices / records / chunks / rows)
        uint32 perFrame = 1;      // the splat passes' detail records per frame
        uint32 clearPerFrame = 1; // the accumulation's slices per frame
        uint32 massPerFrame = 1;  // the records' mass: chunks per frame
        uint32 rowsPerFrame = 8;  // the far columns: radial rows per frame (a multiple of the 8-row group)
        uint32 resolvePerFrame = 1; // the resolve's slices per frame
        uint32 copyPerFrame = 1;    // the copy's slices per frame
        // The new bake CROSS-FADES in (an earlier bake on screen, of the same volume geometry: the march reads both with
        // the shown bake's ring and height). Else the copy runs whole in one frame and the swap follows at once.
        bool crossFade = false;
        uint32 handoverStart = 0;   // the frame the hand-over began (the march's variant starts the frame after)
        double handoverStartSec = 0.0; // ... and its real time (the UBO's fade counts from it: "Far swap time")
        uint32 startFrame = 0;
        double startSec = 0.0;    // real time (the next bake's lead: this one's duration)
        glm::vec2 centre{ 0.0f };
        oc::unique_ptr<FarTreeParams> settings;
        RecordSource records;       // with the snapshot buffers' addresses
        uint32 detailRecords = 0;
        uint32 numDetailChunks = 0;
    };
    BakeJob m_job;
    // A new bake starts from this frame on: NUM_FRAMES_IN_FLIGHT after the last swap OR DROP (its snapshot buffers are
    // rewritten - a dropped bake's dispatches may still be in flight - and after a swap the old front, the new back,
    // may still be read).
    uint32 m_bakeStartFrame = 0;
    bool m_jobDropped = false;
    double m_bakeDurationSec = 0.0;     // the last bake's start -> swap, real time (0: none yet - no lead)
    glm::vec2 m_cameraVelocity{ 0.0f }; // horizontal, m/s, smoothed
    glm::vec2 m_lastCamera{ 0.0f };
    double m_lastCameraSec = -1.0;
    // Bake snapshots (host-visible, written at start): the record table, the chunk map and the detail chunks.
    Buffer m_bakeTable;
    Buffer m_bakeMap;
    Buffer m_bakeDetail;
    oc::vector<glm::uvec4> m_detailScratch;
};
