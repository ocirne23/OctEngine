export module RendererVK:ForceFieldPipeline;

import Core;
import Core.glm;
import Core.Frustum;

import :VK;
import :Allocator;
import :Buffer;
import :CommandBuffer;
import :GraphicsPipeline;
import :ComputePipeline;
import :DescriptorSet;
import :GridClaim;
import :Layout;

// ---- Forcefield bubbles: render (ray-marched shells), force compute, CPU-built emitter hash grid ----
// The grid is built on the CPU (buildGrid, a job) and uploaded after the join. There is no insert shader.
// Growth is synchronous: gridFits, then growGridBuffers on the main thread, then uploadGrid.
// Readbacks are SLOT-indexed and ~2 frames old: read the current slot between beginFrame's fence wait and present.
export class ForceFieldPipeline final
{
public:
    ForceFieldPipeline() = default;
    ~ForceFieldPipeline(); // frees the shell-volume images (buffers/pipelines are RAII members)
    ForceFieldPipeline(const ForceFieldPipeline&) = delete;

    void initialize(vk::RenderPass sceneRenderPass, uint32 viewCount);
    void reloadShaders(vk::RenderPass sceneRenderPass);
    void setUseGrid(bool useGrid) { m_useGrid = useGrid; } // takes effect on the next reloadShaders
    bool getUseGrid() const { return m_useGrid; }
    // Rebuild-class (GPU idle, then reloadShaders): the debug density view, the team count, the half-res union march
    // (also resizeIntervalTarget) and the march jitter.
    void setDensityView(bool enabled) { m_densityView = enabled; }
    bool getDensityView() const { return m_densityView; }
    void setNumTeams(uint32 numTeams);
    uint32 getNumTeams() const { return m_numTeams; }
    void setUnionHalfRes(bool halfRes) { m_unionHalfRes = halfRes; }
    bool getUnionHalfRes() const { return m_unionHalfRes; }
    void setUnionJitter(bool jitter) { m_unionJitter = jitter; }
    bool getUnionJitter() const { return m_unionJitter; }

    // Upload-time shell culling (CPU). A culled shell keeps its field, grid presence and readbacks: only its draw is skipped.
    // The centre view supplies the frustum; disabled in VR.
    struct ShellCull
    {
        bool enabled = false;
        Frustum frustum;
        glm::vec3 cameraPos{ 0.0f };
        float pixelScale = 0.0f; // px per unit of (radius / distance)
        float minPixels = 0.0f;  // projected proxy radius below this skips the draw (0 = off)
        bool bakeVolume = false; // a large emitter qualified: dispatch the shell-volume bake
        // Union march: analytic-tier drawables rasterize only their ray intervals. Off = the analytic tier draws per proxy.
        bool unionPass = false;
        // Tier threshold in VISIBLE bubble radius (forceEmitterVisibleRadius), not authored reach. FLT_MAX = all analytic.
        float sampledRadius = 3.4e38f;
        bool logTierDebug = false;
    };

    // Compacts the active emitter slots into [sampled drawable | analytic drawable | non-drawn field | passive tail] and patches the
    // counts. Call from present(), after the slot's fence wait.
    void upload(uint32 frameIdx, oc::span<const RendererVKLayout::ForceEmitterGpu> slots,
        oc::span<const RendererVKLayout::ForceQueryGpu> querySlots,
        oc::span<const glm::ivec4> bakeChunks, float bakeSampleY, const ShellCull& shellCull);

    // Force/query dispatches and readback barriers, outside any render pass. All dispatches ride indirect buffers.
    void recordCompute(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo);

    struct DrawParams
    {
        Buffer& ubo;
        vk::ImageView sceneDepthView;
        // SCENE_DEPTH_SAMPLED_LAYOUT: the scene depth is this stage's read-only attachment AND this sampled image.
        vk::ImageLayout sceneDepthLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
        vk::Sampler sceneDepthSampler;
    };
    // Desktop records each part into its own secondary (separate profiler scopes); VR records Both.
    enum class EDrawPart { Proxies, UnionMarch, Both };

    // Instanced box draw (sampled-tier proxies, or every drawable when the union pass is off) and/or the union fullscreen draw,
    // inside the scene-colour pass. eye selects the per-eye set.
    void recordDraw(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 eye, const DrawParams& params,
        EDrawPart part = EDrawPart::Both);

    // Union interval pass: RG16F, cleared to fp16-max, MIN-blended per analytic proxy. Begun in a primary (a secondary
    // cannot begin a render pass; the caller ends it). recordIntervalDraw records into a cached render-pass-continue secondary.
    void beginIntervalPass(vk::CommandBuffer primary);
    void recordIntervalDraw(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo,
        const vk::Viewport& viewport, const vk::Rect2D& scissor);
    vk::RenderPass getIntervalRenderPass() const { return m_intervalRenderPass; }
    vk::Framebuffer getIntervalFramebuffer() const { return m_intervalFramebuffer; }
    // Union march at half res: its own render pass (RGBA16F premultiplied) after the interval pass. The scene stage upsamples
    // it depth-aware. Half-res mode only. sceneDepthView: this frame's depth in SCENE_DEPTH_SAMPLED_LAYOUT. Viewport and scissor are the half ones.
    void beginUnionMarchPass(vk::CommandBuffer primary);
    void recordUnionMarchDraw(CommandBuffer& commandBuffer, uint32 frameIdx, Buffer& ubo,
        const vk::Viewport& viewport, const vk::Rect2D& scissor,
        vk::ImageView sceneDepthView, vk::Sampler sceneDepthSampler);
    vk::RenderPass getMarchRenderPass() const { return m_marchRenderPass; }
    vk::Framebuffer getMarchFramebuffer() const { return m_marchFramebuffer; }
    // (Re)creates the interval and march targets at half the swapchain extent. Call at init and on resize.
    void resizeIntervalTarget(uint32 width, uint32 height);

    // Forces: xyz = applied force, w = mean opposing pressure.
    oc::span<const glm::vec4> getForceReadback(uint32 frameIdx) const { return m_mappedForceReadback[frameIdx]; }
    oc::span<const RendererVKLayout::ForceQueryResult> getQueryReadback(uint32 frameIdx) const { return m_mappedQueryReadback[frameIdx]; }
    // The bake readback comes WITH the chunk list it was evaluated for (the pairing the sampler indexes by).
    RendererVKLayout::ForceBakeReadback getBakeReadback(uint32 frameIdx) const
    {
        return { m_bakeChunkLists[frameIdx], m_mappedBakeReadback[frameIdx] };
    }

    // The CPU grid build (a job, after upload). gridFits -> uploadGrid; else the main thread drains the GPU, growGridBuffers, uploadGrid.
    struct GridDemand { uint32 numCells = 0; size_t dataBytes = 0; };
    GridDemand buildGrid();
    bool gridFits(const GridDemand& demand) const;
    void growGridBuffers(const GridDemand& demand);
    void uploadGrid(uint32 frameIdx);

private:
    void buildDrawLayout(GraphicsPipelineLayout& layout);
    void buildComputeLayout(ComputePipelineLayout& layout, const char* shaderPath);
    void createGridBuffers();

    void buildShellBakeLayout(ComputePipelineLayout& layout); // storage IMAGES at 5/6, unlike the rest
    // Shell-volume field textures: ONE RGBA16F volume at <= 4 teams, two at 5-8 (view B null; binding 6 falls back to view A).
    void createShellVolume();
    void destroyShellVolume();
    void createBakeReadbackBuffers(); // team-sized stride (see Layout's bake comment)
    void recordUnionDraw(CommandBuffer& commandBuffer, uint32 frameIdx, uint32 viewIndex, const DrawParams& params);
    uint32 bakeVec4PerSample() const { return (m_numTeams + 3u) / 4u; }
    void buildIntervalLayout(GraphicsPipelineLayout& layout); // shell VS + interval FS, MIN blend
    void buildUnionLayout(GraphicsPipelineLayout& layout);    // fullscreen VS + union-march FS (half-res pass)
    void buildUpsampleLayout(GraphicsPipelineLayout& layout); // fullscreen VS + depth-aware upsample FS (scene color)
    void createIntervalRenderPass(); // format-fixed, made once at initialize
    void createMarchRenderPass();    // the half-res march target's pass, same lifetime
    void destroyIntervalTarget();

    // The grid build's per-emitter phase (any worker of the job's parallelFor) and its scatter.
    using Touch = GridTouches::Touch;
    struct EmitterWalk { glm::ivec3 cellMin, cellMax; bool valid; };
    EmitterWalk walkOf(uint32 emitterIdx) const;
    // Claims the walk's cells into out[]. false = a claim met the cell capacity; the caller discards the block.
    bool touchCells(const EmitterWalk& walk, uint32 emitterIdx, Touch* out);
    void createClaimTables();

    GraphicsPipeline m_pipeline;
    ComputePipeline m_emitterForcePipeline;
    ComputePipeline m_queryPipeline;
    ComputePipeline m_bakePipeline;
    ComputePipeline m_shellBakePipeline;
    GraphicsPipeline m_intervalPipeline;
    GraphicsPipeline m_unionPipeline;    // half-res: m_marchRenderPass; full-res: the scene pass
    GraphicsPipeline m_upsamplePipeline; // the scene-color depth-aware blend (half-res mode only)
    bool m_useGrid = true;
    bool m_densityView = false; // FORCE_DENSITY_VIEW define on the shell fragment (setDensityView)
    bool m_unionHalfRes = true;
    bool m_unionJitter = true;
    uint32 m_numTeams = RendererVKLayout::MAX_FORCE_TEAMS;

    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_emitterBuffers;
    oc::array<oc::span<RendererVKLayout::ForceEmittersGpu>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedEmitters;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_queryBuffers;
    oc::array<oc::span<RendererVKLayout::ForceQueriesGpu>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedQueries;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_indirectBuffers;
    oc::array<oc::span<uint32>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedIndirect; // DrawIndirectCommand + 2x DispatchIndirectCommand
    // CPU-written (DeviceLocal|HostVisible, persistently mapped): the hash table + the cell records.
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_gridTableBuffers;
    oc::array<oc::span<uint32>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedGridTable;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_gridDataBuffers;
    oc::array<oc::span<uint32>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedGridData;
    // Grid build state. m_compactEmitters is a CPU copy: the mapped emitter buffer is write-combined.
    oc::vector<RendererVKLayout::ForceEmitterGpu> m_compactEmitters;
    uint32 m_compactFieldCount = 0;
    GridClaim m_gridClaim;
    GridTouches m_gridTouches;
    oc::vector<Touch> m_extraTouches;
    oc::vector<uint32> m_cellData;
    GridDemand m_gridDemand;
    // GPU-written readbacks (HostVisible|HostCoherent storage, persistently mapped, zeroed at init).
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_forceReadbackBuffers;
    oc::array<oc::span<glm::vec4>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedForceReadback;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_queryReadbackBuffers;
    oc::array<oc::span<RendererVKLayout::ForceQueryResult>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedQueryReadback;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_bakeChunkBuffers;
    oc::array<oc::span<RendererVKLayout::ForceBakeChunksGpu>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedBakeChunks;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_bakeReadbackBuffers;
    oc::array<oc::span<glm::vec4>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedBakeReadback;
    oc::array<oc::vector<glm::ivec4>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_bakeChunkLists; // per-slot pairing (see getBakeReadback)
    // Sampled-tier field volumes: one set, not per frame slot (the bake's barrier serializes reuse). GENERAL for life.
    vk::Image m_shellVolumeImage[2]{};
    VmaAllocation m_shellVolumeMemory[2]{};
    vk::ImageView m_shellVolumeView[2]{};
    vk::Sampler m_shellVolumeSampler; // linear, clamp-to-border transparent black (outside = zero field)
    // Interval target: RG16F, single image, re-cleared every frame by its render pass.
    vk::Image m_intervalImage;
    VmaAllocation m_intervalMemory = nullptr;
    vk::ImageView m_intervalView;
    vk::RenderPass m_intervalRenderPass;
    vk::Framebuffer m_intervalFramebuffer;
    vk::Sampler m_intervalSampler; // nearest (the union FS texelFetches its own pixel; upsample too)
    uint32 m_intervalWidth = 0, m_intervalHeight = 0; // HALF the swapchain extent (march resolution)
    // The half-res union march target (RGBA16F premultiplied; same extent as the interval target).
    vk::Image m_marchImage;
    VmaAllocation m_marchMemory = nullptr;
    vk::ImageView m_marchView;
    vk::RenderPass m_marchRenderPass;
    vk::Framebuffer m_marchFramebuffer;

    oc::array<oc::vector<uint32>, 4> m_uploadBuckets; // upload scratch: slot indices per partition
    uint32 m_tableEntries = RendererVKLayout::INITIAL_FORCE_TABLE_ENTRIES;
    size_t m_gridDataSize = RendererVKLayout::INITIAL_FORCE_GRID_DATA_SIZE;

    static constexpr uint32 MAX_VIEWS = 2;
    static uint32 drawSlot(uint32 frameIdx, uint32 eye) { return frameIdx * MAX_VIEWS + eye; }
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT * MAX_VIEWS> m_drawSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_emitterForceSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_querySets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_bakeSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_shellBakeSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_intervalSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_unionSets;
    oc::array<DescriptorSet, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_upsampleSets;
    uint32 m_viewCount = 1;

    // Offsets of the per-frame indirect buffer (uints): the draw, the dispatches, the interval and union draws.
    static constexpr uint32 DRAW_CMD_OFFSET = 0;
    static constexpr uint32 GRID_DISPATCH_OFFSET = 4;
    static constexpr uint32 EMITTER_DISPATCH_OFFSET = 8;
    static constexpr uint32 QUERY_DISPATCH_OFFSET = 12;
    static constexpr uint32 BAKE_DISPATCH_OFFSET = 16;
    static constexpr uint32 SHELLBAKE_DISPATCH_OFFSET = 20;
    static constexpr uint32 INTERVAL_DRAW_OFFSET = 24;
    static constexpr uint32 UNION_DRAW_OFFSET = 28;
    static constexpr uint32 INDIRECT_UINTS = 32;
};
