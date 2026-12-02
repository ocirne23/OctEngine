export module RendererVK:SmokePipeline;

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

// THE SMOKE VOLUME STORE. A volume is a world-axis-aligned box of density (a 3D R16F texture, 0..1, all mips) in a slot
// of a fixed table (RendererVKLayout::SmokeVolumes; the slot index is the texture index).
// THE GRID: a box starts on a BRICK (8 cells) of its LOD's world grid and is whole bricks in size; a cell is
// SMOKE_CELL_SIZE x 2^LOD metres. Two volumes of one LOD therefore share their cells: a merge is a copy.
// THE MIPS: a mip is the mean of its 2x2x2 texels (a linear blit), so mip 3 = one texel per brick, and a mip texel is 0
// only where every cell under it is 0 - the mip chain is also the occupancy.
// The outermost cells of a volume hold 0 (the fill's rule): a clamped read outside the box is empty.
// The store's calls run on main in present (this slot's fence waited); record() goes into the primary.
// THE MARCH (desktop): three passes over half-res images, as the clouds' (CloudPipeline):
//   1. march    : smoke_march.cs.glsl - the view ray through every volume it crosses -> in-scatter + transmittance + log2
//                 distances.
//   2. temporal : cloud_temporal.cs.glsl (SMOKE_TEMPORAL), ping-ponged per frame slot.
//   3. apply    : smoke_apply.fs.glsl - a fullscreen draw in the scene-colour pass after the fog apply.
// The half-res images exist only once the march ran (ensureImages); every image stays in GENERAL for life.
export class SmokePipeline final
{
public:
    static constexpr uint32 INVALID_SLOT = UINT32_MAX;

    SmokePipeline() = default;
    ~SmokePipeline();
    SmokePipeline(const SmokePipeline&) = delete;

    void initialize(vk::RenderPass sceneRenderPass);
    void reloadShaders(vk::RenderPass sceneRenderPass); // the caller has waited for the GPU; the noise volumes are filled again

    // ---- The store ----

    // minBrick: the box's first brick on the LOD's world grid; bricks: its size per axis (1..SMOKE_MAX_BRICKS).
    // INVALID_SLOT when the table is full. The density is undefined until a fill ran.
    uint32 createVolume(const glm::ivec3& minBrick, const glm::uvec3& bricks, uint32 lod, float extinction);
    // The slot is free at once; the texture is destroyed NUM_FRAMES_IN_FLIGHT presents later.
    void destroyVolume(uint32 slot);
    void setExtinction(uint32 slot, float extinction);
    // A noise puff (smoke_fill.cs.glsl), recorded by the next record() - one fill per frame.
    void fillNoise(uint32 slot, uint32 seed);

    // Once per present: destroys the retired textures, uploads the table when it changed.
    void updateFrame(uint32 frameIdx);
    bool hasWork() const { return m_fillsPending != 0; }
    void record(CommandBuffer& commandBuffer, uint32 frameIdx);

    uint32 getSlotCount() const { return m_table.count; } // the highest used slot + 1
    bool isUsed(uint32 slot) const { return m_table.volumes[slot].cellSize > 0.0f; }
    const RendererVKLayout::SmokeVolumeInfo& getInfo(uint32 slot) const { return m_table.volumes[slot]; }
    glm::uvec3 getCells(uint32 slot) const { return m_volumes[slot].cells; }

    static float cellSize(uint32 lod) { return RendererVKLayout::SMOKE_CELL_SIZE * float(1u << lod); }

    // ---- The simulation ----
    // A SIMULATED volume has a velocity + temperature field at the density's resolution and moves its density with it
    // (smoke_sim.cs.glsl: the passes): a MacCormack advection, the wind, buoyancy from the temperature, turbulence,
    // vorticity confinement, the disturbers, a pressure projection. One step per frame, with the frame's (clamped) sim time. The density is written to a scratch image and copied back, so the
    // volume's texture and its place in the march's array never change.

    // Present. on: makes the state (its images start at 0 in the next recordSim); off: retires it with the frame delay.
    void setSimulated(uint32 slot, bool on);
    bool isSimulated(uint32 slot) const { return bool(m_volumes[slot].sim); }
    // A sphere that adds `rate` density and `heat` temperature per second (world position; 0 = none).
    void setSource(uint32 slot, const glm::vec3& position, float radius, float rate, float heat);

    // THE DISTURBERS of this frame, for every simulated volume. beginFrame resets them; add: any thread after it, the
    // first MAX_SMOKE_DISTURBERS (the rest are dropped); flushDisturbers: present.
    void beginFrame() { m_disturberCount = 0; }
    void addDisturber(uint32 frameIdx, const RendererVKLayout::SmokeDisturber& disturber);
    void flushDisturbers(uint32 frameIdx);

    struct SimParams
    {
        glm::vec3 wind{ 0.0f };      // m/s
        float dt = 0.0f;             // s, > 0
        float time = 0.0f;           // s: the turbulence's drift
        float buoyancy = 0.0f;       // m/s2 up at temperature 1
        float weight = 0.0f;         // m/s2 down at density 1
        float cooling = 0.0f;        // 1/s: the temperature's decay
        float windDrag = 0.0f;       // 1/s: how fast the air takes the wind's velocity
        float turbulence = 0.0f;     // m/s2
        float turbulenceSize = 1.0f; // m, > 0
        float dissipation = 0.0f;    // 1/s: the density's decay
        float damping = 0.0f;        // 1/s: the velocity's decay
        float vorticity = 0.0f;      // the vorticity confinement's strength; 0 = none
        uint32 pressureIterations = 8;
        // The ground map's inputs: the frame UBO and the terrain-data cascades (SHADER_READ_ONLY).
        Buffer* ubo = nullptr;
        vk::ImageView terrainView;
        vk::Sampler terrainSampler;
    };
    bool hasSimWork() const { return m_simCount != 0; }
    // Every simulated volume's step, into the primary after record() (a fill) and before every reader.
    void recordSim(CommandBuffer& commandBuffer, uint32 frameIdx, const SimParams& params);

    // ---- The sun shadow ----
    // THE SUN OPTICAL-DEPTH VOLUME (smoke_shadow.inc.glsl): two cascades, boxes in sun space around the camera, stacked
    // along z in ONE 3D image (R16F, GENERAL for life, cleared to 0 at initialize: it is valid for every reader before
    // the first build and while there is no smoke). A texel = the optical depth of every volume between the box's
    // sun-side face and the texel. Built whole every frame the shadows are active (recordShadow).

    static constexpr uint32 SHADOW_CASCADES = 2;
    static constexpr uint32 SHADOW_RESOLUTION = 128; // texels across the light, per axis
    static constexpr uint32 SHADOW_SLICES = 64;      // along the light, per cascade
    struct ShadowCascade // RendererState::buildUboSmoke
    {
        glm::vec3 origin{ 0.0f }; // world: the box's corner - texel (0, 0), the sun-side face
        glm::vec3 axisX{ 1.0f, 0.0f, 0.0f }; // unit, across the light
        glm::vec3 axisY{ 0.0f, 1.0f, 0.0f };
        glm::vec3 axisZ{ 0.0f, 0.0f, 1.0f }; // unit, away from the sun
        float texel = 1.0f;       // m
        float slice = 1.0f;       // m
    };
    struct ShadowParams
    {
        oc::span<const ShadowCascade> cascades;
        Buffer& ubo;               // the ground fog's lookup (u_groundFog_shadow: whether it is in the volume)
        vk::ImageView terrainView; // the terrain-data cascades (SHADER_READ_ONLY)
        vk::Sampler terrainSampler;
    };
    // Into the primary, before every reader: the clear, then one dispatch per cascade.
    void recordShadow(CommandBuffer& commandBuffer, uint32 frameIdx, const ShadowParams& params);
    vk::ImageView getShadowView() const { return m_shadow.view; } // sampler3D, GENERAL
    vk::Sampler getShadowSampler() const { return m_linearSampler; }

    // ---- The ground fog ----
    // THE THICKNESS MAP (ground_fog.inc.glsl): GROUND_FOG_CASCADES squares around the camera as the layers of a 2D array
    // (R16F, GENERAL for life, 0 at initialize), the texel x 4 per layer; a texel = the fog layer's thickness (m) above
    // its column's ground. Two images: a step (ground_fog_sim.cs.glsl) reads the last one and writes the other. A layer
    // lies on whole texels of its world grid (the origins), so the step also moves the map with the camera.

    static constexpr uint32 GROUND_FOG_CASCADES = 3;
    static constexpr uint32 GROUND_FOG_RESOLUTION = 256;
    struct GroundFogParams
    {
        oc::array<glm::ivec2, GROUND_FOG_CASCADES> origins; // each cascade's first texel on its world grid, this frame
        float texel = 4.0f;        // m: cascade 0's
        float dt = 0.0f;           // s; 0 = the map only follows the camera
        bool restart = false;      // a new map: every texel starts at the thickness at rest (formation / evaporation)
        float flow = 0.0f;         // m/s per unit slope of the fog's surface
        float windScale = 0.0f;    // x the UBO's wind
        float formation = 0.0f;    // m/s
        float regional = 0.0f;     // 0..1: the terrain data's regional fog on the formation
        float evaporation = 0.0f;  // 1/s
        float maxThickness = 0.0f; // m
        float startRelief = 24.0f; // m: a texel with no last state starts bare from this far above the macro surface
        Buffer& ubo;
        vk::ImageView terrainView; // the terrain-data cascades (SHADER_READ_ONLY)
        vk::Sampler terrainSampler;
    };
    // One step, into the primary before every reader of the map (the sun shadow, the march).
    void recordGroundFog(CommandBuffer& commandBuffer, uint32 frameIdx, const GroundFogParams& params);

    // ---- The march ----

    // The caller has waited for the GPU: the half-res images go; ensureImages makes them again at the new size.
    void setRenderSize(uint32 fullWidth, uint32 fullHeight);
    // Present, before the frame's record: makes the half-res images when there are none (a GPU wait, once). true = made
    // now - the apply's cached secondary must be recorded again.
    bool ensureImages();
    bool hasImages() const { return bool(m_marchColor.image); }

    struct MarchParams
    {
        Buffer& ubo;
        vk::ImageView sceneDepthView; // SCENE_DEPTH_SAMPLED_LAYOUT: this frame's, after the opaque stages
        vk::Sampler   sceneDepthSampler;
        vk::ImageView cloudShadowView; // the cloud Beer shadow map (GENERAL)
        vk::Sampler   cloudShadowSampler;
        const Buffer& lightInfosBuffer; // the local lights and their grid (FrameSubmission's slot)
        const Buffer& lightGridsBuffer;
        const Buffer& lightTableBuffer;
        vk::ImageView terrainView;     // the terrain-data cascades (SHADER_READ_ONLY): the ground under the ground fog
        vk::Sampler   terrainSampler;
        float localLights;           // a gain; 0 = none
        bool  localLightShadows;       // the smoke's own shadow toward a local light
        glm::vec3 albedo;
        float maxDistance;
        float stepCells;
        float anisotropy;
        float temporalBlend;
        float spatialFilter;
        uint32 maxSteps;
    };
    // March + temporal with their barriers (compute, no render pass), every frame the smoke is active: the primary.
    void recordMarch(CommandBuffer& commandBuffer, uint32 frameIdx, const MarchParams& params);

    struct ApplyParams
    {
        Buffer& ubo;
        vk::ImageView sceneDepthView;
        vk::Sampler   sceneDepthSampler;
        vk::ImageView fogIntegratedView; // the fog's integrated froxel volume + aerial LUT (GENERAL): the smoke fogs itself
        vk::ImageView fogAerialView;
        vk::Sampler   fogSampler;
    };
    // The fullscreen apply draw; the caller is inside the scene-colour render pass with the viewport set. Needs the images.
    void recordApply(CommandBuffer& commandBuffer, uint32 frameIdx, const ApplyParams& params);

private:
    struct Image3D
    {
        vk::Image image;
        VmaAllocation memory{};
        vk::ImageView view;
    };
    static constexpr uint32 NUM_SIM_PASSES = 7; // smoke_sim.cs.glsl SIM_PASS
    // A simulated volume's state, every image at the density's resolution. The velocity of the step's start and end is
    // velocity[0] ([1] = the advection's estimate, [2] = corrected + forces, before the projection), the solved
    // pressure is pressure[0] (an even iteration count; it starts the next step's solve). The sets never change: one
    // per pass.
    struct SimState
    {
        oc::array<Image3D, 3> velocity; // RGBA16F: xyz = m/s, w = the temperature
        oc::array<Image3D, 2> pressure; // R16F
        Image3D divergence;             // R16F
        oc::array<Image3D, 2> scratch;  // R16F: the density's estimate, then the new density (copied back)
        // THE GROUND MAP (2D, R16F, the grid's x and z): the terrain's height above the box's floor (m),
        // smoke_ground.cs.glsl. Cleared to "no ground"; written again whenever the volume has its turn (recordSim).
        Image3D ground;
        DescriptorSet advectVelocitySet;
        DescriptorSet forcesSet;
        DescriptorSet divergenceSet;
        oc::array<DescriptorSet, 2> jacobiSets; // [i]: reads pressure[i], writes pressure[i ^ 1]
        DescriptorSet projectSet;
        DescriptorSet advectDensitySet;
        DescriptorSet densitySet;
        bool cleared = false;
        bool groundWritten = false;
    };
    struct Volume
    {
        vk::Image image;
        VmaAllocation memory{};
        vk::ImageView view;        // all mips (sampled)
        vk::ImageView storageView; // mip 0 (the fill's output)
        glm::uvec3 cells{ 0 };
        uint32 mipLevels = 0;
        uint32 noiseSeed = 0;
        bool fillPending = false;
        bool isNoise = false;      // filled by fillNoise: a shader reload fills it again
        oc::unique_ptr<SimState> sim;
        glm::vec4 source{ 0.0f };  // xyz = world, w = the radius
        float sourceRate = 0.0f;   // density per second
        float sourceHeat = 0.0f;   // temperature per second
    };
    struct Retired
    {
        Volume volume;                // a destroyed volume (with its simulation state), or
        oc::unique_ptr<SimState> sim; // a simulation state alone (setSimulated off)
        uint32 framesLeft = 0;
    };
    struct Image2D
    {
        vk::Image image;
        VmaAllocation memory{};
        vk::ImageView view;
    };

    void buildFillLayout(ComputePipelineLayout& layout);
    void buildSimLayout(ComputePipelineLayout& layout, uint32 pass);
    void buildGroundLayout(ComputePipelineLayout& layout);
    // size.z == 0: a 2D image; with layers > 1 a 2D array.
    void createImage3D(Image3D& image, const glm::uvec3& size, vk::Format format, const char* debugName, uint32 layers = 1);
    void destroyImage3D(Image3D& image);
    void destroySim(SimState& sim);
    // The blit chain down the mips of a volume whose mip 0 was just written (a fill, the simulation's copy).
    void recordMips(vk::CommandBuffer cmd, const Volume& volume);
    void buildShadowLayout(ComputePipelineLayout& layout);
    void buildGroundFogLayout(ComputePipelineLayout& layout);
    void buildMarchLayout(ComputePipelineLayout& layout);
    // The volume textures of `binding`, when the set of volumes changed since this slot's set was written.
    void updateVolumeArray(vk::DescriptorSet set, uint32 binding, uint32& dirtyMask, uint32 frameIdx);
    void buildTemporalLayout(ComputePipelineLayout& layout);
    void buildApplyLayout(GraphicsPipelineLayout& layout);
    void createTexture(Volume& volume, const glm::uvec3& cells, uint32 mipLevels, const char* debugName);
    void destroyTexture(Volume& volume);
    void createImage2D(Image2D& image, const char* debugName);
    void destroyImage2D(Image2D& image);
    void markTableDirty() { m_tablesDirty = (1u << RendererVKLayout::NUM_FRAMES_IN_FLIGHT) - 1; }
    void markVolumeSetDirty() { m_volumeSetsDirty = m_shadowSetsDirty = (1u << RendererVKLayout::NUM_FRAMES_IN_FLIGHT) - 1; }

    ComputePipeline m_fillPipeline;
    oc::array<ComputePipeline, NUM_SIM_PASSES> m_simPipelines;
    uint32 m_simCount = 0; // the simulated volumes
    // The ground map pass: ONE volume per frame (one set per frame slot) - a new state first, else the next in turn, so
    // every map follows the terrain data as it streams in.
    ComputePipeline m_groundPipeline;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_groundSets;
    uint32 m_groundCursor = 0;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_disturbers; // SmokeDisturber[MAX_SMOKE_DISTURBERS], read by device address
    oc::array<oc::span<RendererVKLayout::SmokeDisturber>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedDisturbers;
    uint32 m_disturberCount = 0; // this frame's claims (atomic; may pass the maximum)
    ComputePipeline m_shadowPipeline;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_shadowSets;
    uint32 m_shadowSetsDirty = 0; // as m_volumeSetsDirty, for the shadow build's set
    Volume m_shadow; // SHADOW_RESOLUTION^2 x (SHADOW_SLICES x SHADOW_CASCADES), one mip
    ComputePipeline m_groundFogPipeline;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_groundFogSets;
    oc::array<Image3D, 2> m_groundFog; // 2D arrays; [m_groundFogCurrent] = the last step's output (what the readers bind)
    uint32 m_groundFogCurrent = 0;
    oc::array<glm::ivec2, GROUND_FOG_CASCADES> m_groundFogOrigins{}; // of the last step
    ComputePipeline m_marchPipeline;
    ComputePipeline m_temporalPipeline;
    GraphicsPipeline m_applyPipeline;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_fillSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_marchSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_temporalSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_applySets;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tables;
    oc::array<oc::span<RendererVKLayout::SmokeVolumes>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedTables;
    uint32 m_tablesDirty = 0;     // frame slots whose table is older than m_table
    uint32 m_volumeSetsDirty = 0; // frame slots whose march set holds an older set of volume textures
    RendererVKLayout::SmokeVolumes m_table{};
    oc::array<Volume, RendererVKLayout::MAX_SMOKE_VOLUMES> m_volumes;
    Volume m_dummy; // the free slots' texture in the march set (never read: a free slot is skipped)
    oc::vector<Retired> m_retired;
    uint32 m_fillsPending = 0;
    vk::Sampler m_sampler;       // trilinear, clamp (the volumes)
    vk::Sampler m_linearSampler; // linear, clamp (the half-res images)

    uint32 m_width = 0; // half-res
    uint32 m_height = 0;
    Image2D m_marchColor; // one: written and read inside one frame
    Image2D m_marchDepth;
    oc::array<Image2D, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_accumColor; // per frame slot: the other slot's is the history
    oc::array<Image2D, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_accumDepth;
};
