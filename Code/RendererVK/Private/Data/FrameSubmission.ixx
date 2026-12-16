export module RendererVK:FrameSubmission;

import Core;
import :Buffer;
import :Layout;
import :LightGridComputePipeline;

// What the entity pass ADDS rather than draws: lights, fog volumes, decals, snow deformers. Each is a lock-free bump
// claim; a claim past the maximum is dropped and settleCounts clamps the flush count (the instance push: InstanceStream).
// The light grid's GPU scratch lives here too: the table entries are 4x the grid capacity (the claim table IS the GPU table).
// The decal payload lives in DecalPipeline's mapped array; only the claim is here.
export class FrameSubmission final
{
public:
    struct FrameSlot
    {
        Buffer lightInfos;
        Buffer fogVolumes;
        Buffer lightGrids; // GPU scratch, rewritten every frame
        Buffer lightTable; // device-local + host-visible (ReBAR): the CPU reads its 3-uint header back
        oc::span<RendererVKLayout::LightInfo> mappedLightInfos;
        oc::span<RendererVKLayout::FogVolumes> mappedFogVolumes; // single element: count header + array
        Buffer snowDeformers; // the snow stamps (SnowDeformPipeline): read by device address
        oc::span<RendererVKLayout::SnowDeformer> mappedSnowDeformers;
    };

    // onGpuIdle runs before the light grid buffers are re-created; onInvalidate re-records.
    void initialize(oc::function<void()> onGpuIdle, oc::function<void()> onInvalidate);

    FrameSlot& slot(uint32 frameIdx) { return m_slots[frameIdx]; }
    const FrameSlot& slot(uint32 frameIdx) const { return m_slots[frameIdx]; }

    // ---- The add path (jobs, lock-free). UINT32_MAX = dropped, this frame is full. ----
    uint32 addLight(uint32 frameIdx, const RendererVKLayout::LightInfo& light);
    uint32 addFogVolume(uint32 frameIdx, const RendererVKLayout::FogVolumeInfo& fogVolume);
    uint32 claimDecal();
    uint32 addSnowDeformer(uint32 frameIdx, const RendererVKLayout::SnowDeformer& deformer);
    // Bodies moving through air and water (Renderer::addDisturber). A CPU list: present reads it, then clears it.
    void addDisturber(const RendererVKLayout::Disturber& disturber);
    oc::span<const RendererVKLayout::Disturber> getDisturbers() const { return { m_disturbers.data(), oc::min((size_t)m_disturberCount, m_disturbers.size()) }; }
    void clearDisturbers() { m_disturberCount = 0; }

    // ---- Per-frame bookkeeping ----
    void beginFrame() { m_lightCount = 0; m_fogVolumeCount = 0; m_decalCount = 0; m_snowDeformerCount = 0; }
    void settleCounts(); // clamps the lock-free claims back to their maxima (idempotent)
    // Publishes the fog count header and flushes both mapped buffers for this frame's GPU reads.
    void flushFrame(uint32 frameIdx);

    uint32 getLightCount() const { return m_lightCount; }
    uint32 getFogVolumeCount() const { return m_fogVolumeCount; }
    uint32 getDecalCount() const { return m_decalCount; }
    uint32 getSnowDeformerCount() const { return m_snowDeformerCount; }
    // Mapped (write-combined) memory: read only on the rare overflow re-walk.
    oc::span<const RendererVKLayout::LightInfo> getLights(uint32 frameIdx) const;

    uint32 getLightTableEntries() const { return m_lightTableEntries; }
    size_t getLightGridBufferSize() const { return m_lightGridBufferSize; }

    // ---- The between-frames light grid job (kickGridBuilds -> joinGridBuilds) ----
    // Job body: merges this frame's lights into the grid and uploads, unless it does not fit (the join then grows).
    void buildLightGrid(LightGridComputePipeline& pipeline, uint32 frameIdx);
    // Join half: grows to the exact demand first, so no frame drops a light. The table stays under a quarter full.
    void applyLightGridGrowth(LightGridComputePipeline& pipeline, uint32 frameIdx);

private:
    void createLightGridBuffers();
    void growLightGrid(LightGridComputePipeline& pipeline);

    oc::array<FrameSlot, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_slots;
    oc::function<void()> m_onGpuIdle;
    oc::function<void()> m_onInvalidate;

    uint32 m_lightCount = 0;
    uint32 m_fogVolumeCount = 0;
    uint32 m_decalCount = 0;
    uint32 m_snowDeformerCount = 0;
    uint32 m_disturberCount = 0;
    oc::vector<RendererVKLayout::Disturber> m_disturbers; // MAX_DISTURBERS, sized once in initialize

    LightGridComputePipeline::Demand m_gridDemand; // what the job measured
    bool m_gridNeedsGrow = false;
    size_t m_lightGridBufferSize = RendererVKLayout::INITIAL_LIGHT_GRID_BUFFER_SIZE;
    uint32 m_lightTableEntries = RendererVKLayout::INITIAL_LIGHT_TABLE_NUM_ENTRIES;
};
