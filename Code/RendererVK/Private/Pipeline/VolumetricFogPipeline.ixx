export module RendererVK:VolumetricFogPipeline;

import Core;
import :VK;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :ComputePipeline;
import :GraphicsPipeline;
import :DescriptorSet;
import :Layout;
import :GIProbePipeline;

// Froxel volumetric fog: scatter, integrate, aerial LUT, apply. Rules: Atmosphere.md ("The volumetric fog").
// The grid resolution is fixed, independent of the window size: no swapchain-recreate handling.
export class VolumetricFogPipeline final
{
public:
    VolumetricFogPipeline() = default;
    ~VolumetricFogPipeline();
    VolumetricFogPipeline(const VolumetricFogPipeline&) = delete;

    void initialize();
    // viewCount > 1 (VR): one apply descriptor set per eye so the per-eye inline draws don't clobber each other.
    void initializeApply(vk::RenderPass renderPass, uint32 viewCount = 1);
    void reloadShaders(vk::RenderPass renderPass);

    struct RecordParams
    {
        Buffer& ubo;
        Buffer& lightInfosBuffer;
        Buffer& lightGridsBuffer;
        Buffer& lightTableBuffer;
        Buffer& fogVolumesBuffer;
        Buffer& giGridDataBuffer;
        GiVolumeDescriptors giVolume; // empty = the volume is off (the shader reads the probe buffer)
        vk::ImageView shadowMapView;
        vk::Sampler   shadowMapSampler;
        vk::ImageView oceanMapsView;   // FFT displacement maps: the scatter pass samples the waves at the waterline
        vk::Sampler   oceanMapsSampler;
        vk::AccelerationStructureKHR tlas;
        vk::ImageView cloudShadowView;  // the cloud Beer shadow map (GENERAL): the sun in-scatter under / in clouds
        vk::Sampler   cloudShadowSampler;
        Buffer& riverWaterMap;          // this slot's inland water map (RiverWaterMapGpu): the underwater boundary over rivers / lakes
    };
    void record(CommandBuffer& commandBuffer, uint32 frameIdx, const RecordParams& params);

    struct ApplyParams
    {
        Buffer& ubo;
        Buffer& giGridDataBuffer; // far field ambient (virtual sky probe)
        GiVolumeDescriptors giVolume; // the same sky SH in volume mode; empty = off
        vk::ImageView sceneDepthView;
        // SCENE_DEPTH_SAMPLED_LAYOUT: the scene depth is this stage's read-only attachment AND this sampled image.
        vk::ImageLayout sceneDepthLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
        vk::Sampler   sceneDepthSampler;
        // Accumulated clouds of this eye / slot (GENERAL). Read only while u_clouds_enabled says the march ran.
        vk::ImageView cloudColorView;
        vk::ImageView cloudDepthView;
        vk::Sampler   cloudSampler;
        vk::ImageView cloudShadowView;    // the cloud Beer shadow map (GENERAL): the far field's sun term (light shafts)
        vk::Sampler   cloudShadowSampler;
        // Far-tree volume's march of this slot (GENERAL). Read only while u_foliage_farMarched says it ran.
        vk::ImageView farTreesColorView;
        vk::ImageView farTreesDepthView;
        vk::Sampler   farTreesSampler;
    };
    // Records the fullscreen apply draw; the caller has begun a command buffer inside the scene-color
    // render pass and set the viewport/scissor. eye selects the per-eye depth/projection (0 = desktop/left).
    void recordApply(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const ApplyParams& params);

    // Points ALL of this slot's sets at the terrain height map (UPDATE_AFTER_BIND). Keep it covering every set.
    void updateTerrainDescriptor(uint32 frameIdx, vk::ImageView terrainView, vk::Sampler terrainSampler);
    void updateFactionDescriptor(uint32 frameIdx, vk::ImageView factionView, vk::Sampler factionSampler); // the game's faction map (scatter 15, apply 12)

    // This frame's integrated volume and aerial LUT (GENERAL). The particles draw after the apply.
    vk::ImageView getIntegratedView(uint32 frameIdx) const { return m_integrated.at(frameIdx); }
    vk::ImageView getAerialView(uint32 frameIdx) const { return m_aerial.at(frameIdx); }
    vk::Sampler getSampler() const { return m_sampler; }

private:
    // `copies` images: one per frame slot, or ONE for all (at() picks the slot's).
    struct ImageSet
    {
        oc::array<vk::Image, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> image;
        oc::array<VmaAllocation, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> memory{};
        oc::array<vk::ImageView, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> view;
        uint32 copies = RendererVKLayout::NUM_FRAMES_IN_FLIGHT;
        vk::ImageView at(uint32 frameIdx) const { return view[frameIdx % copies]; }
    };

    void buildScatterLayout(ComputePipelineLayout& layout);
    void buildIntegrateLayout(ComputePipelineLayout& layout);
    void buildAerialLayout(ComputePipelineLayout& layout);
    void buildApplyLayout(GraphicsPipelineLayout& layout);
    void createImageSet(ImageSet& set, vk::Extent3D extent, const char* debugName, uint32 copies);
    void destroyImageSet(ImageSet& set);

    ComputePipeline m_scatterPipeline;
    ComputePipeline m_integratePipeline;
    ComputePipeline m_aerialPipeline;
    GraphicsPipeline m_applyPipeline;
    static constexpr uint32 MAX_VIEWS = 2;
    static uint32 applySlot(uint32 frameIdx, uint32 eye) { return frameIdx * MAX_VIEWS + eye; }
    uint32 m_applyViewCount = 1;

    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_scatterSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_integrateSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_aerialSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT * MAX_VIEWS> m_applySets;

    ImageSet m_scatter;    // per-froxel in-scatter / extinction; the previous frame's image is the history (one per slot)
    // One copy for all slots. The next frame's writes wait for this frame's apply (recordPrimaryPreScene's barrier).
    ImageSet m_integrated; // accumulated in-scatter + transmittance per slice
    ImageSet m_aerial;     // the atmosphere's in-scatter + mean transmittance per distance slice
    vk::Sampler m_sampler;
};
