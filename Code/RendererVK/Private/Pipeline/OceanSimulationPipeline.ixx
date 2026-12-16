export module RendererVK:OceanSimulationPipeline;

import Core;
import Core.glm;
import :VK;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :ComputePipeline;
import :DescriptorSet;
import :Sampler;
import :Layout;
import :RenderParams;
import Settings.fwd;

// GPU FFT ocean simulation. Every parameter comes from the frame UBO, so the cached command buffer records once.
// Layers and steps: WaterSurface.md ("THE OCEAN SIMULATION").
export class OceanSimulationPipeline final
{
public:
    OceanSimulationPipeline() = default;
    ~OceanSimulationPipeline();
    OceanSimulationPipeline(const OceanSimulationPipeline&) = delete;

    void initialize();
    void reloadShaders();
    // ---- The CPU mirror of the ocean, pushed in by Procedural::OceanGenerator ----
    void setOceanParams(const OceanParams& params) { m_oceanParams = params; }
    const OceanParams& getOceanParams() const { return m_oceanParams; }
    bool isOceanEnabled() const { return m_oceanParams.enabled; }
    // Deepest current wave trough below the calm level (m, >= 0). Sizes the fog's underwater waterline band.
    void setWaveTrough(float meters) { m_waveTrough = glm::max(meters, 0.0f); }
    float getWaveTrough() const { return m_waveTrough; }
    // Worst-case horizontal shift of a clipmap vertex (m). The sectors' cull spheres are built from the undisplaced mesh.
    void setDisplacementExtent(float meters) { m_displacementExtent = glm::max(meters, 0.0f); }
    float getDisplacementExtent() const { return m_displacementExtent; }
    // Live water surface world Y under the camera (~2 frames late), or none.
    void setCameraWaterSurface(float worldY) { m_cameraWaterSurface = worldY; m_cameraWaterSurfaceValid = true; }
    void clearCameraWaterSurface() { m_cameraWaterSurfaceValid = false; }
    float getCameraWaterSurface() const { return m_cameraWaterSurface; }
    bool hasCameraWaterSurface() const { return m_cameraWaterSurfaceValid; }
    // Spray settings (UBO via getSprayParams()) and the spray emitter slot (UINT32_MAX = off).
    const OceanSprayParams& getSprayParams() const;
    void setSprayEmitter(uint32 slot) { m_sprayEmitter = slot; }
    uint32 getSprayEmitter() const { return m_sprayEmitter; }

    // Spray step inputs: the particle GPU spawn buffers and the terrain-data cascades for the shore test.
    struct SprayParams
    {
        Buffer* particleCounters = nullptr;
        Buffer* particleRequests = nullptr;
        vk::ImageView terrainView;
        vk::Sampler terrainSampler;
    };
    // Once per built frame, in frame order: the foam field's drift and level origins. The shift is relative to the previous call.
    void advanceFoamField(const glm::vec3& cameraPos, float dt);
    // A level's origin (xy, m) and the whole texels it moved (zw).
    const glm::vec4& getFoamLevel(uint32 level) const { return m_foamLevels[level]; }
    glm::vec2 getFoamDrift() const { return m_foamDrift; }
    // ---- THE WAKE FIELD ----
    // Once per built frame, before the UBO's values are read. Follows the focus only while the sim clock runs.
    void advanceWakeField(const glm::vec3& focus, float dt);
    // A level's window: xy = min corner (world x / z), z = 1 / size, w = texel (m).
    const glm::vec4& getWakeLevel(uint32 level) const { return m_wakeLevels[level]; }
    // Readers' weight (0 = no wake). Fades out before the simulation stops.
    float getWakeWeight() const { return m_wakeWeight; }
    // Present, after this slot's fence wait: fills the slot's stamps, bins and constants; decides step / hold / idle.
    void prepareWakeFrame(uint32 frameIdx, oc::span<const RendererVKLayout::Disturber> bodies, float dt);

    // Records the whole per-frame simulation. ubo = that frame slot's main UBO.
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo, const SprayParams& spray);
    // Repoints the spray's terrain binding (UPDATE_AFTER_BIND) at the active image, so a CPU re-bake needs no re-record.
    void updateTerrainDescriptor(uint32 frameIdx, vk::ImageView terrainView, vk::Sampler terrainSampler);

    // Output maps: 2D array, full mip chain, SHADER_READ_ONLY between frames.
    vk::ImageView getMapsView() const { return m_mapsView; }
    vk::Sampler getMapsSampler() const { return m_mapsSampler.getSampler(); }

    // CPU displacement readback (mip READBACK_MIP, RGBA16F). Read the CURRENT slot only after beginFrame's fence wait and
    // only until that slot resubmits: its contents are frame N-2's ocean.
    static constexpr uint32 READBACK_MIP = 2;
    static constexpr uint32 READBACK_RES = RendererVKLayout::OCEAN_FFT_SIZE >> READBACK_MIP;
    oc::span<const uint16> getDisplacementReadback(uint32 frameIdx) const
    {
        const oc::span<uint8> mapped = m_readbackMapped[frameIdx];
        return { reinterpret_cast<const uint16*>(mapped.data()), mapped.size() / sizeof(uint16) };
    }

private:
    static constexpr uint32 N = RendererVKLayout::OCEAN_FFT_SIZE;
    static constexpr uint32 CASCADES = RendererVKLayout::OCEAN_CASCADES;
    // 2 packed-complex-pair layers per cascade: the 8 signals.
    static constexpr uint32 SPECTRUM_LAYERS = CASCADES * 2;
    static constexpr uint32 FOAM_LEVELS = RendererVKLayout::OCEAN_FOAM_LEVELS;
    static constexpr uint32 WAKE_LEVELS = RendererVKLayout::OCEAN_WAKE_LEVELS;
    static constexpr uint32 MAPS_LAYERS = CASCADES * 3 + FOAM_LEVELS + WAKE_LEVELS;

    void buildWakeLayout(ComputePipelineLayout& layout);
    void buildSpectrumLayout(ComputePipelineLayout& layout);
    void buildFftLayout(ComputePipelineLayout& layout, bool columns);
    void buildFoamLayout(ComputePipelineLayout& layout);
    void buildSprayLayout(ComputePipelineLayout& layout);
    void createImages();
    void destroyImages();

    ComputePipeline m_spectrumPipeline;
    ComputePipeline m_fftRowsPipeline;
    ComputePipeline m_fftColumnsPipeline;
    ComputePipeline m_foamPipeline;
    ComputePipeline m_sprayPipeline;
    uint32 m_sprayEmitter = UINT32_MAX;
    OceanParams m_oceanParams;
    float m_waveTrough = 0.0f;
    float m_displacementExtent = 0.0f;
    float m_cameraWaterSurface = 0.0f;
    bool m_cameraWaterSurfaceValid = false;

    // Per frame slot: a set is never host-updated (cmdUpdateDescriptorSets is immediate) while the other slot's cached CB is in flight.
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_spectrumSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_fftRowsSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_fftColumnsSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_foamSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_spraySets;

    // Complex spectra (RGBA16F), GENERAL for their whole life.
    vk::Image m_spectrumImage[2]{};
    VmaAllocation m_spectrumMemory[2]{};
    vk::ImageView m_spectrumView[2]{};

    // Output maps (RGBA16F, mipped). SHADER_READ_ONLY between frames.
    vk::Image m_mapsImage{};
    VmaAllocation m_mapsMemory{};
    vk::ImageView m_mapsView{};
    vk::ImageView m_mapsMip0View{};
    uint32 m_mapsMipLevels = 0;

    // Foam ping/pong state (R16F, GENERAL, cleared at init).
    vk::Image m_foamImage{};
    VmaAllocation m_foamMemory{};
    vk::ImageView m_foamView{};
    // The accumulated drift (m), each level's origin in whole texels, and the texel they were addressed with.
    glm::vec2 m_foamDrift = glm::vec2(0.0f);
    oc::array<glm::vec2, FOAM_LEVELS> m_foamOriginCells{};
    oc::array<glm::vec4, FOAM_LEVELS> m_foamLevels{};
    float m_foamTexel = 0.0f;
    bool m_foamValid = false; // false after an ocean-off frame: the state is stale.

    // Wake field: RG16F state (ping/pong per level, GENERAL, cleared at init), its pass, and its frame per slot.
    ComputePipeline m_wakePipeline;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_wakeSets;
    vk::Image m_wakeImage{};
    VmaAllocation m_wakeMemory{};
    vk::ImageView m_wakeView{};
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_wakeFrames;
    oc::array<RendererVKLayout::WakeFrame*, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedWakeFrames{};
    oc::array<bool, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_wakeFrameIdle{};
    oc::array<glm::vec4, WAKE_LEVELS> m_wakeLevels{};
    oc::array<glm::ivec2, WAKE_LEVELS> m_wakeOriginCells{};
    oc::array<glm::ivec2, WAKE_LEVELS> m_wakeStateCells{};
    oc::array<float, WAKE_LEVELS> m_wakeSpeed{}; // m/s, follows the fastest large body
    float m_wakeTexel = 0.0f;
    float m_wakeStateTexel = 0.0f;
    bool m_wakeWindowsValid = false;
    bool m_wakeRunning = false;     // the state holds the last frame's step (else the next one starts from rest)
    bool m_wakeOutputValid = false;
    float m_wakeIdleSec = 1.0e9f;   // sim seconds since a body was in the water
    float m_wakeWeight = 0.0f;
    oc::vector<uint32> m_wakeBins;
    struct WakeOrder { float size; uint32 index; };
    oc::vector<WakeOrder> m_wakeOrder;

    // Displacement readback: host-visible, persistently mapped.
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_readbackBuffers;
    oc::array<oc::span<uint8>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_readbackMapped;

    Sampler m_mapsSampler;
};
