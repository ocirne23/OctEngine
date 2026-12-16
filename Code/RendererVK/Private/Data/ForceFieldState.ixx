export module RendererVK:ForceFieldState;

import Core;
import Core.glm;
import Core.Frustum;
import :Layout;
import :RenderParams;
import Settings.fwd;
import :SlotTable;
import :ForceFieldPipeline;

// CPU side of the force fields, owned by the Renderer. Both slot registries hand out STABLE indices (the readbacks are
// slot-indexed and arrive ~2 frames late), so they are RecycledSlotTables. create / destroy are lock-free;
// recycleSlots runs on main once per frame.
export class ForceFieldState final
{
public:
    ForceFieldState();
    ~ForceFieldState();

    // onGpuIdle runs before the grid buffers are re-created, onInvalidate re-records afterwards.
    void initialize(oc::function<void()> onGpuIdle, oc::function<void()> onInvalidate)
    {
        m_onGpuIdle = oc::move(onGpuIdle);
        m_onInvalidate = oc::move(onInvalidate);
        m_emitters.initialize(RendererVKLayout::MAX_FORCE_EMITTERS);
        m_queries.initialize(RendererVKLayout::MAX_FORCE_QUERIES);
    }

    // ---- Params (pushed per frame; all UBO-driven, so all live) ----
    void setParams(const ForceFieldParams& params);
    const ForceFieldParams& getParams() const { return *m_params; }
    bool isEnabled() const;

    // ---- Emitters. A destroyed slot keeps FORCE_FLAG_ACTIVE cleared until the in-flight frames drain. ----
    uint32 createEmitter(const RendererVKLayout::ForceEmitterGpu& desc)
    {
        const uint32 slot = m_emitters.create();
        if (slot == UINT32_MAX)
            return slot;
        m_emitters[slot] = desc;
        m_emitters[slot].teamFlags.y |= RendererVKLayout::FORCE_FLAG_ACTIVE;
        return slot;
    }
    void updateEmitter(uint32 slot, const RendererVKLayout::ForceEmitterGpu& desc)
    {
        assert(m_emitters.isValid(slot));
        m_emitters[slot] = desc;
    }
    void destroyEmitter(uint32 slot, uint32 frameCounter)
    {
        assert(m_emitters.isValid(slot));
        m_emitters[slot].teamFlags.y &= ~RendererVKLayout::FORCE_FLAG_ACTIVE;
        m_emitters.retire(slot, frameCounter);
    }
    oc::span<const RendererVKLayout::ForceEmitterGpu> getEmitters() const { return m_emitters.slots(); }

    // ---- Point-query slots (same contract; inactive until the first setQuery) ----
    uint32 createQuery()
    {
        const uint32 slot = m_queries.create();
        if (slot != UINT32_MAX)
            m_queries[slot].posActive = glm::vec4(0.0f);
        return slot;
    }
    void setQuery(uint32 slot, const glm::vec3& pos)
    {
        assert(m_queries.isValid(slot));
        m_queries[slot].posActive = glm::vec4(pos, 1.0f);
    }
    void destroyQuery(uint32 slot, uint32 frameCounter)
    {
        assert(m_queries.isValid(slot));
        m_queries[slot].posActive = glm::vec4(0.0f);
        m_queries.retire(slot, frameCounter);
    }
    void recycleSlots(uint32 frameCounter) // main thread, once per frame
    {
        m_emitters.recycle(frameCounter);
        m_queries.recycle(frameCounter);
    }
    oc::span<const RendererVKLayout::ForceQueryGpu> getQueries() const { return m_queries.slots(); }

    // ---- The baked pressure field ----
    // This frame's chunk set: uploaded at present, evaluated by force_bake.cs, read back ~2 frames later.
    void setBakeChunks(oc::span<const glm::ivec4> chunks, float sampleY)
    {
        m_bakeChunks.assign(chunks.begin(), chunks.end());
        m_bakeSampleY = sampleY;
    }
    oc::span<const glm::ivec4> getBakeChunks() const { return m_bakeChunks; }
    float getBakeSampleY() const { return m_bakeSampleY; }
    // A large emitter qualified for the sampled shell tier this frame (buildUboForce fit the volume).
    void setShellBakeActive(bool active) { m_shellBakeActive = active; }
    bool isShellBakeActive() const { return m_shellBakeActive; }

    // ---- The between-frames grid job (kickGridBuilds -> joinGridBuilds) ----
    // Size-cull inputs, built at the kick from the CENTER view (no TAA jitter). VR passes enabled = false.
    void buildShellCull(bool enabled, const Frustum& centerFrustum, const glm::vec3& cameraPos, float pixelScale);
    // Job body: compacts the active emitters, uploads the query positions, builds the grid. Records whether it fits.
    void buildGrid(ForceFieldPipeline& pipeline, uint32 frameIdx);
    // Join half: grows to the exact demand, then uploads what the job skipped.
    void applyGridGrowth(ForceFieldPipeline& pipeline, uint32 frameIdx);

private:
    oc::unique_ptr<ForceFieldParams> m_params; // boxed: this header needs only Settings.fwd
    RecycledSlotTable<RendererVKLayout::ForceEmitterGpu> m_emitters;
    RecycledSlotTable<RendererVKLayout::ForceQueryGpu> m_queries;

    oc::vector<glm::ivec4> m_bakeChunks;
    float m_bakeSampleY = 1.0f;
    bool m_shellBakeActive = false;

    oc::function<void()> m_onGpuIdle;
    oc::function<void()> m_onInvalidate;
    ForceFieldPipeline::ShellCull m_shellCull;
    ForceFieldPipeline::GridDemand m_gridDemand;
    bool m_gridNeedsGrow = false;
};
