export module RendererVK:GpuProfiler;

import Core;
import :VK;
import :Layout;

// GPU pass timings (vkCmdWriteTimestamp) for the Profiler's "GPU" track. Scopes sit outside render passes only. See Core/Profiling.md.
export class GpuProfiler final
{
public:
    static constexpr uint32 MAX_SCOPES = 128; // per frame slot; 2 timestamps each

    void initialize(); // after Device and Globals::profiler.initialize()
    void destroy();    // device idle: frees the per-slot query pools

    // After the slot's fence wait: reads the previous results into the GPU track. Host-side Vulkan calls only.
    void collect(uint32 frameIdx);

    // Primary command buffer begin: resets the slot's pool and scope list.
    void beginRecord(vk::CommandBuffer cmd, uint32 frameIdx);
    void beginScope(vk::CommandBuffer cmd, const char* name); // name: a string literal
    void endScope(vk::CommandBuffer cmd);

    void onSubmit(uint32 frameIdx); // right before submit: the CPU anchor of the uncalibrated fallback

private:

    struct ScopeMeta
    {
        const char* name;
        uint16 depth;
    };
    struct FrameSlot
    {
        vk::QueryPool queryPool;
        oc::array<ScopeMeta, MAX_SCOPES> scopes;
        uint32 numScopes = 0;
        uint64 cpuSubmitTick = 0;
        bool pending = false;
    };

    oc::array<FrameSlot, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_slots;
    oc::array<uint32, MAX_SCOPES> m_openStack = {};
    uint32 m_openDepth = 0;
    uint32 m_recordSlot = 0;
    double m_timestampPeriodNs = 0.0;
    uint64 m_timestampMask = ~0ull;
    ProfileTrack* m_track = nullptr;
    bool m_supported = false;
    bool m_useCalibration = false;
};
