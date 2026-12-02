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
import :GIProbePipeline;
import :Layout;

// THE SMOKE CLIPMAP. The smoke lives in CASCADES: nested cubes around a centre (the camera), cascade 0 the finest, each
// with twice the cell of the one inside it and the same number of cells per axis. A cascade is a 3D R16F density texture
// (0..1, all mips) plus its simulation state; the table (RendererVKLayout::SmokeVolumes) holds one entry per cascade.
// THE GRID: a box starts on a BRICK (8 cells) of its LOD's world grid and is whole bricks in size; a cell is
// SMOKE_CELL_SIZE x 2^LOD metres. The boxes FOLLOW the centre in whole bricks.
// THE TEXTURES ARE TOROIDAL: a world cell lives at its index modulo the cells per axis, so a box that moved keeps every
// cell it still holds in place; only the cells that came in are written (the simulation's scroll pass).
// THE MIPS: a mip is the mean of its 2x2x2 texels (a linear blit; a brick is whole in the texture for any box, because a
// box moves in whole bricks), so mip 3 = one texel per brick, and a mip texel is 0 only where every cell under it is 0 -
// the mip chain is also the occupancy.
// The frame's calls run on main in present (this slot's fence waited); the records go into the primary.
// THE MARCH (desktop): three passes over half-res images, as the clouds' (CloudPipeline):
//   1. march    : smoke_march.cs.glsl - the view ray through the clipmap -> in-scatter + transmittance + log2 distances.
//   2. temporal : cloud_temporal.cs.glsl (SMOKE_TEMPORAL), ping-ponged per frame slot.
//   3. apply    : smoke_apply.fs.glsl - a fullscreen draw in the scene-colour pass after the fog apply.
// The half-res images exist only once the march ran (ensureImages); every image stays in GENERAL for life.
export class SmokePipeline final
{
public:
    SmokePipeline() = default;
    ~SmokePipeline();
    SmokePipeline(const SmokePipeline&) = delete;

    void initialize(vk::RenderPass sceneRenderPass);
    void reloadShaders(vk::RenderPass sceneRenderPass); // the caller has waited for the GPU

    // ---- The clipmap ----

    struct ClipmapConfig
    {
        uint32 cascades = 0; // 0 = no clipmap; at most MAX_SMOKE_VOLUMES
        uint32 bricks = 8;   // a cascade's width (x and z), in bricks of 8 cells (1..SMOKE_MAX_BRICKS)
        uint32 heightBricks = 4; // its height
        uint32 firstLod = 0; // cascade 0's LOD (the cell is SMOKE_CELL_SIZE x 2^LOD); + 1 per cascade, up to SMOKE_MAX_LOD
        bool operator==(const ClipmapConfig&) const = default;
    };
    // Present. A change waits for the GPU and makes the cascades again, EMPTY.
    void setClipmap(const ClipmapConfig& config);
    uint32 getCascadeCount() const { return m_table.count; }
    const RendererVKLayout::SmokeVolumeInfo& getInfo(uint32 cascade) const { return m_table.volumes[cascade]; }
    glm::uvec3 getCells() const // per axis, every cascade
    {
        return glm::uvec3(m_config.bricks, m_config.heightBricks, m_config.bricks) * RendererVKLayout::SMOKE_BRICK_CELLS;
    }

    static float cellSize(uint32 lod) { return RendererVKLayout::SMOKE_CELL_SIZE * float(1u << lod); }

    // ---- The frame: the boxes' place and the simulation (smoke_sim.cs.glsl: the passes) ----
    // A cascade has a velocity + temperature field at its density's resolution and moves its density with it: a
    // MacCormack advection, the wind, buoyancy from the temperature, turbulence, the disturbers,
    // a pressure projection, the sources. One step per frame, coarsest cascade first; a cascade's advection reads the
    // coarser one outside its own box, and after the steps each cascade is copied into the coarser one where it lies.

    // THE DISTURBERS and THE SOURCES of this frame. beginFrame resets them; add: any thread after it, the first
    // MAX_SMOKE_DISTURBERS / MAX_SMOKE_SOURCES (the rest are dropped).
    void beginFrame() { m_disturberCount = 0; m_sourceCount = 0; m_blastCount = 0; }
    void addDisturber(uint32 frameIdx, const RendererVKLayout::SmokeDisturber& disturber);
    void addSource(uint32 frameIdx, const RendererVKLayout::SmokeSource& source);
    // THE BLASTS of this frame's step (main, before prepareFrame; the first MAX_SMOKE_BLASTS).
    void addBlast(uint32 frameIdx, const RendererVKLayout::SmokeBlast& blast);

    struct FrameParams
    {
        glm::vec3 centre{ 0.0f };    // world: the boxes follow it in whole bricks
        float belowCentre = 0.5f;    // 0..0.5: the share of the FINEST box's height that lies below the centre; each coarser box starts a brick lower
        float extinction = 1.0f;    // 1/m at density 1
        bool simulate = false;       // step the simulation this frame (with dt > 0); else the boxes only follow the centre
        glm::vec3 wind{ 0.0f };      // m/s
        float dt = 0.0f;             // s
        float time = 0.0f;           // s: the turbulence's drift
        float buoyancy = 0.0f;       // m/s2 up at temperature 1
        float weight = 0.0f;         // m/s2 down at density 1
        float cooling = 0.0f;        // 1/s: the temperature's decay
        float windDrag = 0.0f;       // 1/s: how fast the air takes the wind's velocity
        float turbulence = 0.0f;     // m/s2
        float turbulenceSize = 1.0f; // m, > 0
        float dissipation = 0.0f;    // 1/s: the density's decay
        float damping = 0.0f;        // 1/s: the velocity's decay
        float expansionThinning = 1.0f; // 0..1: how much the density thins where the velocity field expands (its divergence)
        float pressureKeep = 1.0f;   // 0..1: the share of the last step's pressure the solve starts from
        bool restrictMean = false;   // the restriction's density: the mean of the 8 finer cells, not the densest
        float sourceMinCells = 1.5f; // a source's least radius in a cascade, in that cascade's cells (>= 1.5)
        // THE GROUND FOG IS IN THE CLIPMAP: a cell that comes in takes the fog's density, and the fog's share does not decay.
        bool fogInClipmap = false;
        float fogVariation = 0.0f;     // 0..1: how much the fog's density in the clipmap varies (a noise that goes with the wind)
        float fogVariationSize = 3.0f; // m: that noise's size
    };
    // Present, once per frame: moves the boxes to the centre, and writes this frame slot's table, lists and simulation
    // constants. recordSim then MUST run this frame while hasSimWork().
    void prepareFrame(uint32 frameIdx, const FrameParams& params);
    // This frame has a scroll, a step or the first clear to record.
    bool hasSimWork() const { return m_table.count != 0 && (m_frameStep || m_frameScrolled || !m_cleared); }
    // Into the primary, before every reader of the clipmap. ubo + the terrain-data cascades (SHADER_READ_ONLY): the ground maps.
    void recordSim(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo, vk::ImageView terrainView, vk::Sampler terrainSampler);

    // ---- The sun shadow ----
    // THE SUN OPTICAL-DEPTH VOLUME (smoke_shadow.inc.glsl): two cascades, boxes in sun space around the camera, stacked
    // along z in ONE 3D image (R16F, GENERAL for life, cleared to 0 at initialize: it is valid for every reader before
    // the first build and while there is no smoke). A texel = the optical depth of the smoke between the box's sun-side
    // face and the texel. Built whole every frame the shadows are active (recordShadow).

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

    // TWO cascades: the fog is drawn to about 1 km (its march's end, and the terrain data's near cascade), which the second
    // cascade covers; a third one was never on screen.
    static constexpr uint32 GROUND_FOG_CASCADES = 2;
    static constexpr uint32 GROUND_FOG_RESOLUTION = 256;
    struct GroundFogParams
    {
        oc::array<glm::ivec2, GROUND_FOG_CASCADES> origins; // each cascade's first texel on its world grid, this frame
        float texel = 4.0f;        // m: cascade 0's
        float dt = 0.0f;           // s; 0 = the map only follows the camera
        bool restart = false;      // a new map: every texel starts settled
        float flow = 0.0f;         // m/s per unit slope of the fog's surface
        float formation = 0.0f;    // m/s
        float regional = 0.0f;     // 0..1: the climate's wet air on the formation ("Wet air weight")
        float evaporation = 0.0f;  // 1/s
        float maxThickness = 0.0f; // m
        float relief = 24.0f;      // m: the formation gains its whole rate per this far that the ground lies below the macro surface
        float gate = 0.1f;       // 0..1: taken off the formation's share: no fog forms below it, and fog that flows there goes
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
        Buffer& giGridDataBuffer;      // the GI probes + the sky SH: the ambient light
        GiVolumeDescriptors giVolume;  // the GI irradiance volume; empty = off (the shader reads the probe buffer)
    };
    // THE MARCH, PHASED (the renderer's post-scene compute group, Renderer::recordPostSceneCompute): phase 0 = the march,
    // 1 = the temporal pass; no barriers (the group's). Into the primary, every frame the smoke is active. The march's
    // tweaks are frame UBO values (u_smoke_*: lockable), not parameters.
    static constexpr uint32 NUM_MARCH_PHASES = 2;
    void recordMarchPhase(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 phase, const MarchParams& params);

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
    struct Volume // a density texture (a cascade's, the dummy) or the sun optical-depth volume
    {
        vk::Image image;
        VmaAllocation memory{};
        vk::ImageView view;        // all mips (sampled)
        vk::ImageView storageView; // mip 0
        glm::uvec3 cells{ 0 };
        uint32 mipLevels = 0;
    };
    // smoke_sim.cs.glsl SIM_PASS: 0..6 = the step (no pass 2: the Jacobi pass computes the divergence itself), 7 = the
    // scroll, 8 = the restriction into the coarser cascade. One descriptor set per pass, the Jacobi pass twice (its two
    // directions: the solve is those two iterations), written once - but the density pass (6): it also reads the frame UBO
    // and the ground fog's maps, so it has a set per frame slot, written every step.
    static constexpr uint32 NUM_SIM_PASSES = 9;
    static constexpr uint32 UNUSED_SIM_PASS = 2;
    enum ESimSet : uint32 { SetAdvectVelocity, SetForces, SetJacobi0, SetJacobi1, SetProject, SetAdvectDensity, SetScroll, SetRestrict, NumSimSets };
    // A cascade: its density and its simulation state, every image at the density's resolution and toroidal. The velocity
    // of the step's start and end is velocity[0] ([1] = the advection's estimate, [2] = corrected + forces, before the
    // projection), the solved pressure is pressure[0] (an even iteration count; it starts the next step's solve). The
    // sets never change.
    struct Cascade
    {
        Volume density;
        oc::array<Image3D, 3> velocity; // RGBA16F: xyz = m/s, w = the temperature
        oc::array<Image3D, 2> pressure; // R16F
        oc::array<Image3D, 2> scratch; // R16F: the density's estimate, then the new density (copied back)
        // THE GROUND MAP (2D, R16F, the grid's x and z in BOX space): the terrain's height above the box's floor (m),
        // smoke_ground.cs.glsl. Written when the box moved, and in turn.
        Image3D ground;
        oc::array<DescriptorSet, NumSimSets> sets;
        oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> densitySets; // pass 6
        glm::ivec3 minCell{ 0 }; // the box's first cell on the LOD's world grid, as of the last prepareFrame
        bool placed = false;     // minCell is valid (false: the next frame's map is new)
    };
    struct Image2D
    {
        vk::Image image;
        VmaAllocation memory{};
        vk::ImageView view;
    };

    void buildSimLayout(ComputePipelineLayout& layout, uint32 pass);
    void buildGroundLayout(ComputePipelineLayout& layout);
    // size.z == 0: a 2D image; with layers > 1 a 2D array.
    void createImage3D(Image3D& image, const glm::uvec3& size, vk::Format format, const char* debugName, uint32 layers = 1);
    void destroyImage3D(Image3D& image);
    void createCascades();
    void destroyCascades();
    // The blit chain down the mips of a density texture whose mip 0 was just written.
    void recordMips(vk::CommandBuffer cmd, const Volume& volume);
    void buildShadowLayout(ComputePipelineLayout& layout);
    void buildGroundFogLayout(ComputePipelineLayout& layout);
    void buildMarchLayout(ComputePipelineLayout& layout);
    // The cascades' density textures of `binding`, when the cascades changed since this slot's set was written.
    void updateVolumeArray(vk::DescriptorSet set, uint32 binding, uint32& dirtyMask, uint32 frameIdx);
    void buildTemporalLayout(ComputePipelineLayout& layout);
    void buildApplyLayout(GraphicsPipelineLayout& layout);
    void createTexture(Volume& volume, const glm::uvec3& cells, uint32 mipLevels, const char* debugName);
    void destroyTexture(Volume& volume);
    void createImage2D(Image2D& image, const char* debugName);
    void destroyImage2D(Image2D& image);
    void markVolumeSetDirty() { m_volumeSetsDirty = m_shadowSetsDirty = (1u << RendererVKLayout::NUM_FRAMES_IN_FLIGHT) - 1; }

    ClipmapConfig m_config;
    oc::array<Cascade, RendererVKLayout::MAX_SMOKE_VOLUMES> m_cascades;
    bool m_cleared = true; // false: the cascades' images are new - the next recordSim clears them
    // This frame's plan (prepareFrame): which cascades' boxes moved, and whether the simulation steps.
    oc::array<bool, RendererVKLayout::MAX_SMOKE_VOLUMES> m_scrolled{};
    bool m_frameScrolled = false;
    bool m_frameStep = false;
    float m_pressureKeep = 1.0f; // FrameParams::pressureKeep of this frame
    oc::array<ComputePipeline, NUM_SIM_PASSES> m_simPipelines;
    // The ground map pass: a cascade whose box moved, and one cascade per stepped frame in turn (the terrain data
    // streams in). One set per frame slot and cascade.
    ComputePipeline m_groundPipeline;
    oc::array<oc::array<DescriptorSet, RendererVKLayout::MAX_SMOKE_VOLUMES>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_groundSets;
    uint32 m_groundCursor = 0;
    glm::dvec3 m_fogDrift{ 0.0 }; // m: the wind's path so far - the ground fog's variation noise goes with it
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_simParams; // SmokeSimParams[MAX_SMOKE_VOLUMES], read by device address
    oc::array<oc::span<RendererVKLayout::SmokeSimParams>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedSimParams;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_disturbers; // SmokeDisturber[MAX_SMOKE_DISTURBERS], read by device address
    oc::array<oc::span<RendererVKLayout::SmokeDisturber>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedDisturbers;
    uint32 m_disturberCount = 0; // this frame's claims (atomic; may pass the maximum)
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_sources; // SmokeSource[MAX_SMOKE_SOURCES], read by device address
    oc::array<oc::span<RendererVKLayout::SmokeSource>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedSources;
    uint32 m_sourceCount = 0;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_blasts; // SmokeBlast[MAX_SMOKE_BLASTS], read by device address
    oc::array<oc::span<RendererVKLayout::SmokeBlast>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedBlasts;
    uint32 m_blastCount = 0;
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
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_marchSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_temporalSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_applySets;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tables;
    oc::array<oc::span<RendererVKLayout::SmokeVolumes>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedTables;
    uint32 m_volumeSetsDirty = 0; // frame slots whose march set holds an older set of density textures
    RendererVKLayout::SmokeVolumes m_table{};
    Volume m_dummy; // the texture of the cascades that do not exist, in the readers' arrays (never read)
    vk::Sampler m_sampler;       // trilinear, REPEAT (the cascades' densities and simulation state: toroidal)
    vk::Sampler m_linearSampler; // linear, clamp (the half-res images, the ground maps, the sun volume)

    uint32 m_width = 0; // half-res
    uint32 m_height = 0;
    Image2D m_marchColor; // one: written and read inside one frame
    Image2D m_marchDepth;
    oc::array<Image2D, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_accumColor; // per frame slot: the other slot's is the history
    oc::array<Image2D, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_accumDepth;
};
