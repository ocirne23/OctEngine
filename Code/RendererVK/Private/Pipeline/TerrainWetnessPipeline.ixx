export module RendererVK:TerrainWetnessPipeline;

import Core;
import :VK;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :ComputePipeline;
import :DescriptorSet;
import :Sampler;
import :Layout;

// Terrain wetness clipmap: a persistent R16F image, two ping-pong layers, toroidal around the focus. GENERAL for its
// whole life. Parameters are UBO-driven, so the recording never changes. Rules: TerrainWetness.md.
export class TerrainWetnessPipeline final
{
public:
    TerrainWetnessPipeline() = default;
    ~TerrainWetnessPipeline();
    TerrainWetnessPipeline(const TerrainWetnessPipeline&) = delete;

    // Diffusion on/off is a baked WET_DIFFUSION define (reloadShaders). The spread rate is UBO-driven.
    void initialize();
    void reloadShaders();

    struct RecordParams
    {
        Buffer* ubo = nullptr;                // that frame slot's main UBO
        vk::ImageView terrainView;            // baked terrain-data cascades (height / water level / climate)
        vk::Sampler terrainSampler;
        vk::ImageView oceanMapsView;          // FFT displacement maps (the live wave surface)
        vk::Sampler oceanMapsSampler;
        Buffer* riverWaterMap = nullptr;      // that frame slot's inland water map (RiverWaterMapGpu)
        vk::ImageView snowSiteTopView;        // the snow site map (SnowSitePipeline): the weather's rain is sheltered by it
        vk::ImageView snowSitePassView;
        vk::Sampler snowSiteSampler;
    };
    // Records the per-frame decay and injection. Runs after the ocean sim and before the scene forward pass.
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, const RecordParams& params);

    // Points the terrain-data binding (UPDATE_AFTER_BIND) at the active image; called per frame, so a re-bake needs no re-record.
    void updateTerrainDescriptor(uint32 frameIdx, vk::ImageView terrainView, vk::Sampler terrainSampler);

    // The wetness image (GENERAL layout) for the terrain fragment shader's binding.
    vk::ImageView getView() const { return m_view; }
    vk::Sampler getSampler() const { return m_sampler.getSampler(); }

private:
    static constexpr uint32 RES = RendererVKLayout::TERRAIN_WET_RES;

    void buildLayout(ComputePipelineLayout& layout);
    void createImage();
    void destroyImage();

    ComputePipeline m_pipeline;
    // Per frame slot: cmdUpdateDescriptorSets is immediate, so the other slot's cached CB must keep its own set.
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_sets;

    vk::Image m_image{};
    VmaAllocation m_memory{};
    vk::ImageView m_view{};
    Sampler m_sampler; // the reader uses texelFetch
};
