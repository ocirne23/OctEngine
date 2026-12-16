export module RendererVK:GIProbePipeline;

import Core;
import Core.glm;

import :VK;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :ComputePipeline;
import :GraphicsPipeline;
import :RenderPass;
import :DescriptorSet;
import :Sampler;
import :Layout;
import :UboBlock;
import :PushBlock;

// ---- GI probes: a persistent world-space cascaded clipmap of SH-L1 irradiance ----
// Toroidal addressing carries irradiance forward in place. The TLAS is built between the TLAS-instance and trace passes.

// The irradiance volume as every consumer binds it: GI_VOLUME_MAX_IMAGES, partially bound. Cascades from element 0,
// the sky SH at GI_VOLUME_SKY_IMAGE. Empty while the volume is off (consumers then take the probe-buffer path).
export struct GiVolumeDescriptors
{
    oc::span<const vk::ImageView> cascadeViews;
    vk::ImageView skyView;
    vk::Sampler sampler;

    bool empty() const { return cascadeViews.empty(); }
    static vk::DescriptorSetLayoutBinding layoutBinding(uint32 binding, vk::ShaderStageFlags stages)
    {
        return vk::DescriptorSetLayoutBinding{ .binding = binding, .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = RendererVKLayout::GI_VOLUME_MAX_IMAGES, .stageFlags = stages };
    }
    // The two writes for `binding` (the cascades from element 0, the sky at its fixed slot). A zero-count write
    // is invalid, so callers leave both out while empty().
    void fillUpdates(uint32 binding, DescriptorSetUpdateInfo& cascades, DescriptorSetUpdateInfo& sky) const
    {
        cascades = DescriptorSetUpdateInfo{ .binding = binding, .type = vk::DescriptorType::eCombinedImageSampler };
        for (const vk::ImageView view : cascadeViews)
            cascades.imageInfos.push_back(vk::DescriptorImageInfo{ .sampler = sampler, .imageView = view, .imageLayout = vk::ImageLayout::eGeneral });
        sky = DescriptorSetUpdateInfo{ .binding = binding, .startIdx = RendererVKLayout::GI_VOLUME_SKY_IMAGE, .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = { vk::DescriptorImageInfo{ .sampler = sampler, .imageView = skyView, .imageLayout = vk::ImageLayout::eGeneral } } };
    }
};

export class GIProbePipeline final
{
public:
    ~GIProbePipeline();
    // maxTextures: the fixed layout cap. numTextureDescriptors: the live count the trace sets are allocated with.
    void initialize(uint32 maxTlasInstances, uint32 maxTextures, uint32 numTextureDescriptors);
    void reloadShaders(uint32 maxTextures);
    // The grid shape is a #define in every probe-sampling pipeline: the listener waits for the GPU, calls resizeGrid(),
    // reloads all shaders and re-records. The volume settings call resizeVolume() instead.
    // Re-allocates the SH clipmap, the wave stamps and the volume for gi.grid. Nothing is preserved. GPU must be idle.
    void resizeGrid();
    // Re-creates only the irradiance volume for gi.grid.volume / volumeRes. GPU must be idle.
    void resizeVolume() { createVolume(); }
    // Grows the per-frame TLAS instance buffers (GPU scratch, nothing preserved; GPU must be idle).
    void resizeTlasInstanceBuffers(uint32 maxTlasInstances);
    // Re-allocates the trace descriptor sets with a grown live texture count (GPU must be idle).
    void resizeTextureDescriptors(uint32 numTextureDescriptors);

    void recordClearPersistent(CommandBuffer& commandBuffer);
    bool needsClear() const { return !m_cleared; }
    void markCleared() { m_cleared = true; }
    void doClear() { m_cleared = false; }

    struct TlasInstanceParams
    {
        Buffer& renderNodeTransforms;
        Buffer& meshInstances;   // InMeshInstance (cull input) buffer
        Buffer& instanceOffsets;
        Buffer& blasAddresses;   // mesh idx -> uint64 BLAS device address
        Buffer& rtMeshAlias;     // mesh idx -> RT mesh idx (LOD chains share one BLAS; packed into sbtOffset)
        Buffer& materialInfos;   // MATERIAL_FLAG_NO_RAYTRACING -> instance mask 0
        Buffer& nodeStates;      // InstanceStream::NodeState: nodes without PASS_GI|PASS_SHADOW -> instance mask 0
        Buffer& ubo;             // u_present_giTlasNumInstances (live count), u_rt_giTlasRange (range bound), u_sceneFocus (its center)
        Buffer& treePieces;      // the baked tree records (tree_cull.inc.glsl): a tree's instance is built from these
        Buffer& treeTypes;
        Buffer& treeList;        // this frame's visible trees (piece | pass bits << 28): one TLAS slot each
        uint32 count;            // this frame's live instance count (= u_present_giTlasNumInstances): the dispatch and the build cover it
        uint32 treeRtPieces;     // the tree list's RT section (push constant; tree_cull.inc.glsl treeCullTlasInstance)
        uint32 treeAoPieces;     // ... and its first part: the trees that take a second slot, their bark for RTAO
    };
    // One thread per live instance; the range bound rides the UBO.
    void recordTlasInstances(CommandBuffer& commandBuffer, uint32 frameIdx, TlasInstanceParams& params);

    // Bakes the sky map: layer 0 = skyRadiance (miss rays, the ambient), layer 1 = the mirror sky, both with the clouds
    // composited in; layer 2 = the clouds' ambient at texel (0, 0). Self-contained barriers. Recorded every frame.
    void recordSkyMap(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo, vk::ImageView skyCloudsView, vk::Sampler skyCloudsSampler);
    vk::ImageView getSkyMapView() const { return m_skyMapView; }
    vk::Sampler getSkyMapSampler() const { return m_skyMapSampler; }

    struct TraceParams
    {
        Buffer& ubo;
        Buffer& lightInfos;
        Buffer& lightGrid;
        Buffer& lightTable;
        Buffer& vertexBuffer;
        Buffer& indexBuffer;
        Buffer& meshInfos;
        Buffer& meshInstances;   // InMeshInstance buffer (instanceCustomIndex indexes into this)
        Buffer& materialInfos;
        vk::AccelerationStructureKHR tlas;
        vk::ImageView shadowMapView;
        vk::Sampler shadowMapSampler;
    };
    // Cached: the frame index, the previous focus and the tweaks ride the UBO (see getTraceParams0 / getTlasRange).
    void recordTrace(CommandBuffer& commandBuffer, uint32 frameIdx, TraceParams& params);

    // The irradiance volume: bakes the probe field into per-cascade 3D textures and the sky SH into its own image, after the
    // trace. No-op while the volume is off.
    void recordVolumeBake(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo);
    // GENERAL layout for life; empty while the volume is off.
    GiVolumeDescriptors getVolumeDescriptors() const
    {
        return GiVolumeDescriptors{ .cascadeViews = oc::span<const vk::ImageView>(m_volumeViews.data(), m_volumeViews.size()),
            .skyView = m_volumeSkyView, .sampler = m_volumeSampler };
    }
    // Rewrites one slot of the trace set's texture array (binding 15) with a new or streamed texture's view.
    void updateTextureDescriptor(uint32 frameIdx, uint32 slotIdx, vk::ImageView view);
    // x = rays per probe, y = temporal alpha for this frame (wall-time compounded), z = max ray distance, w = interval multiplier.
    // The delta is clamped so a hitch frame cannot replace the history.
    glm::vec4 getTraceParams0(float wallDeltaSec) const;
    float getTlasRange() const;
    // u_rt_giPriorityDist / Falloff / FrustumWeight: x = nominal-rate distance from the focus (m), y = distance falloff exponent, z = frustum weight.
    glm::vec3 getPriorityParams() const;

    // Sphere impostor at every probe. initializeDebug must run after the main render pass exists.
    void initializeDebug(vk::RenderPass renderPass);
    void reloadDebugShaders(vk::RenderPass renderPass);
    void recordDebugDraw(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo);
    // Enabled is a per-frame stage flag. The colour mode and radius are lockable push values in the cached debug secondary:
    // a change re-records.
    void registerDebugPushFields();
    PushBlock& debugPushBlock() { return m_debugBlock; }
    bool isDebugEnabled() const;

    Buffer& getTlasInstanceBuffer(uint32 frameIdx) { return m_tlasInstanceBuffer[frameIdx]; }
    // Persistent GI clipmap SH volume (consumed by the main pass's fragment shader).
    Buffer& getGiGridDataBuffer() { return m_giGridData; }
    float getStrength() const;
    // The u_rt_gi* entries. The lambdas keep rtEnabled / giEnabled by reference.
    void registerUboFields(UboBlock& list, const bool& rtEnabled, const bool& giEnabled) const;
    // A FULL volume bake is due (u_gi_fullBake) after the volume was (re)created or a Chebyshev knob changed. Called once
    // per frame by the UBO build. Held until markFullBakeDone, which present() calls on a frame whose bake ran with the flag.
    bool fullBakeDue();
    void markFullBakeDone() { m_volumeFullBake = false; }

private:
    void buildTlasInstanceLayout(ComputePipelineLayout& layout);
    void buildSkyMapLayout(ComputePipelineLayout& layout);
    void buildTraceLayout(ComputePipelineLayout& layout, uint32 maxTextures);
    void buildDebugLayout(GraphicsPipelineLayout& layout);
    void buildVolumeBakeLayout(ComputePipelineLayout& layout);
    void createSkyMap();
    // (Re)creates the volume images for gi.grid (or only destroys them while off), cleared to zero. GPU must be idle.
    void createVolume();
    void destroyVolume();

    ComputePipeline m_tlasInstancePipeline;
    ComputePipeline m_skyMapPipeline;
    ComputePipeline m_tracePipeline;
    ComputePipeline m_volumeBakePipeline;
    GraphicsPipeline m_debugPipeline;
    // gi_probe_debug.vs.glsl's push block (served as push.generated.glsl): both values lockable.
    struct DebugPush
    {
        PushGroup g;
        PushValue<float> radius = g("radius"); // sphere diameter scale (x sqrt(spacing))
        PushValue<uint32> mode = g("mode");    // 0 = irradiance, 1 = cascade/LOD color, 2 = update priority, 3 = relocation / backface state, 4 = visibility
    };
    PushBlock m_debugBlock;
    DebugPush m_debugPush{ { m_debugBlock } };
    vk::RenderPass m_debugRenderPass;

    // Sky map: GENERAL for life, rewritten every frame, single-buffered under recordSkyMap's barriers.
    // Layer layout: atmosphere.inc.glsl SKY_MAP_LAYER_*. CloudPipeline's sky clouds image uses the same width / height.
public:
    static constexpr uint32 SKY_MAP_WIDTH = 256, SKY_MAP_HEIGHT = 128, SKY_MAP_LAYERS = 4, SKY_MAP_DISPATCH_LAYERS = 2;
private:
    vk::Image m_skyMapImage;
    VmaAllocation m_skyMapMemory{};
    vk::ImageView m_skyMapView;
    vk::Sampler m_skyMapSampler; // linear, U repeat (azimuth wraps), V clamp (poles)

    // Per cascade 4 images (GI_VOLUME_FORMATS), volumeDim^3, GENERAL for life. The sky SH image is appended last.
    oc::vector<vk::Image> m_volumeImages;
    oc::vector<VmaAllocation> m_volumeMemory;
    oc::vector<vk::ImageView> m_volumeViews;
    vk::ImageView m_volumeSkyView;
    vk::Sampler m_volumeSampler; // linear, REPEAT on every axis (the toroidal wrap), no mips
    bool m_volumeFullBake = true;   // see fullBakeDue: set by createVolume, cleared by markFullBakeDone
    glm::vec3 m_lastVisKnobs{ -1.0f };
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_volumeBakeSets;

    // Persistent clipmap SH volume: no ping-pong. GI is low-frequency, so the cross-frame hazard is tolerated.
    Buffer m_giGridData;
    // One uint per trace wave: the trace stamps u_frameIndex + 1 on a regular visit; the volume bake re-bakes the waves stamped this frame.
    Buffer m_waveStamps;

    // Double-buffered like the TLAS.
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tlasInstanceBuffer;

    Sampler m_textureSampler;

    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_tlasInstanceSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_skyMapSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_traceSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_debugSets;

    // Persistent descriptor-update scratch: the per-frame records only patch handles, so Record GI allocates nothing after frame 1.
    void buildUpdateScratch();
    bool m_updateScratchBuilt = false;
    oc::array<DescriptorSetUpdateInfo, 12> m_tlasUpdates;  // bindings 0..7 of the TLAS-instance set + the UBO (8) + the tree pieces / types / list (9, 10, 11)
    oc::array<DescriptorSetUpdateInfo, 3> m_skyUpdates;    // the sky-map set: UBO + storage image + the sky clouds
    oc::vector<DescriptorSetUpdateInfo> m_traceUpdates;    // the trace set's fixed bindings (see recordTrace for the index map)
    // Writes every live texture view into the trace sets' array (binding 15) - at (re)allocation only.
    void fillTextureDescriptors();

    bool m_cleared = false;
};
