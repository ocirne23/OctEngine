export module RendererVK:TextureStreamer;

import Core;
import :VK;
import :Layout;
import :Allocator;
import Settings.fwd;
#ifndef _MSC_VER
import :Device; // Linux: InitSeg.h's order as an import
#endif

// One mip level's byte range in the source .dds file plus its dimensions.
export struct TextureMipRange
{
    uint64 fileOffset = 0;
    uint32 byteSize = 0;
    uint16 width = 0;
    uint16 height = 0;
};

// Built while parsing the DDS header; TextureManager::upload moves it into the streamer. Textures without one stay pinned.
export struct StreamedTextureMeta
{
    oc::string filePath;              // resolved source path; mip byte ranges are re-read from it
    oc::vector<TextureMipRange> mips; // [0..numMips), mip 0 = full resolution
    vk::Format format = vk::Format::eUndefined; // sRGB-resolved, matches the live image
    uint16 fullWidth = 0;
    uint16 fullHeight = 0;
    uint8 initialResidentTop = 0;      // first mip the load-time image spans (tail-only load > 0)
};

// The always-resident tail: mips with maxDim <= tailMaxDim (at least the last one).
export inline uint8 computeStreamTailTop(const StreamedTextureMeta& meta, uint32 tailMaxDim)
{
    uint8 tailTop = (uint8)(meta.mips.size() - 1);
    while (tailTop > 0)
    {
        const TextureMipRange& mip = meta.mips[tailTop - 1];
        if ((uint32)oc::max(mip.width, mip.height) > tailMaxDim)
            break;
        tailTop--;
    }
    return tailTop;
}

// Streams texture mips in and out of VRAM against a memory budget, prioritized by camera distance. See Streaming.md.
export class TextureStreamer final
{
public:

    TextureStreamer();
    bool initialize();
    ~TextureStreamer();
    // Stops the worker and destroys retiring images (waits the GPU). Called from Renderer teardown after its waitIdle.
    void shutdown();
    // The GPU is known idle (capacity growth, shader reload, swapchain recreate): retire immediately.
    void onGpuIdle();

    // meta.initialResidentTop: the highest mip in VRAM. residentBytes: the live image's allocation size.
    void registerTexture(uint16 texIdx, StreamedTextureMeta&& meta, uint64 residentBytes);
    // Unstreamable textures count for budget accounting only.
    void notePinned(uint64 allocatedBytes);
    // Called before the texture is destroyed: drops its streaming state; an in-flight op is orphaned.
    void unregisterTexture(uint16 texIdx, uint64 allocatedBytes);

    // Whether new DDS textures should load tail-only and stream up (checked at Texture load time).
    bool isStreamingEnabled() const;
    uint32 tailMaxDim() const;

    // Priority pass: the texel density a rendered instance can show (log2 of its projected pixels). One atomic min per
    // texture, so it is callable from renderNodeThreadSafe.
    void noteUse(uint16 texIdx, float log2TexelsAvailable);

    // Once per frame from Renderer::present(), BEFORE StagingManager::update() so uploads join this frame's batch.
    void update();

    // Rewrites texIdx's bindless slot in every frame slot's descriptor sets. Any thread. The drain swaps the list out in
    // one step: a read then a clear would lose writes made between them.
    void queueDescriptorWrite(uint16 texIdx);
    void takePendingDescriptorWrites(uint32 frameIdx, oc::vector<uint16>& out);
    bool debugRewriteAllSlots() const;

    struct StreamerStats
    {
        uint64 budgetBytes = 0;
        uint64 residentBytes = 0;  // live allocations of streamable textures
        uint64 pinnedBytes = 0;    // unstreamable textures, always fully resident
        uint64 desiredBytes = 0;   // what the priority pass wants resident
        uint64 tailBytes = 0;      // the always-resident mip tails (part of residentBytes)
        uint32 numStreamable = 0;
        uint32 numOpsInFlight = 0;
    };
    StreamerStats getStats() const;

private:

    struct StreamState
    {
        StreamedTextureMeta meta;
        oc::vector<uint64> bytesFromMip; // [k] = file bytes of mips [k..numMips); size numMips + 1
        float log2FullDim = 0.0f;  // log2(max(fullWidth, fullHeight))
        uint8 numMips = 0;         // 0 = slot not streamable
        uint8 tailTop = 0;         // first mip of the always-resident tail
        uint8 residentTop = 0;
        uint8 desiredTop = 0;      // hysteresis-filtered priority-pass output
        uint8 wantTopThisFrame = 255; // this frame's noteUse atomic-min accumulator (255 = unseen)
        uint16 demoteCounter = 0;  // consecutive frames wanting less resolution than desiredTop
        uint32 lastSeenFrame = 0;
        uint64 residentBytes = 0;  // VMA allocation size of the live image
        uint64 tailBytes = 0;      // file byte size of mips [tailTop..numMips)
        uint8 targetTop = 0;       // residency the solver wants; ops are issued while != residentTop
        uint8 opTargetTop = 0;     // residency the in-flight op will produce (committed-bytes ledger)
        bool opInFlight = false;
        bool failed = false;       // disk read failed: pinned at current residency, never retried
        uint32 opId = 0;           // id of the in-flight op (stale completions are dropped)
    };

    // Disk read of mips [targetTop..dataMipEnd). The worker does file IO only; Vulkan work stays on main in update().
    struct StreamRequest
    {
        uint16 texIdx = 0;
        uint8 targetTop = 0;
        uint8 dataMipEnd = 0;
        uint32 opId = 0;
        uint64 fileOffset = 0;
        uint32 byteCount = 0;
        oc::unique_ptr<const char[]> filePath; // owned copy: the meta's string must not be read cross-thread
    };
    struct StreamCompletion
    {
        uint16 texIdx = 0;
        uint8 targetTop = 0;
        uint8 dataMipEnd = 0;
        uint32 opId = 0;
        uint32 byteCount = 0;
        oc::unique_ptr<uint8[]> data;
        bool ok = false;
    };
    struct RetiredImage
    {
        vk::Image image;
        VmaAllocation memory = nullptr;
        vk::ImageView view;
        uint32 swapFrame = 0; // streamer frame the swap happened; safe to destroy NUM_FRAMES_IN_FLIGHT later
    };

    // Solver grant: one mip level owed to a texture.
    struct Grant { uint8 deficit; uint32 cost; uint32 texIdx; };
    static bool grantLowerPriority(const Grant& a, const Grant& b)
    {
        if (a.deficit != b.deficit) return a.deficit < b.deficit;
        if (a.cost != b.cost) return a.cost > b.cost;
        return a.texIdx > b.texIdx;
    }

    void workerRun(std::stop_token stopToken);
    void applyCompletion(StreamCompletion&& completion);
    // Replaces the live image with one spanning [targetTop..numMips). Demotions pass pMipData == nullptr (GPU copy only).
    bool swapResidency(uint16 texIdx, StreamState& state, uint8 targetTop, const uint8* pMipData, uint8 dataMipEnd);
    void issueOps();

    oc::vector<StreamState> m_states; // indexed by texture idx; numMips == 0 => not streamed
    // A texture may be uploaded from ANY thread (a spawn job, a particle texture job) while present() runs update():
    // registerTexture / unregisterTexture / notePinned / update / getStats hold this. m_states is reserved to the
    // descriptor cap at the first registration and never reallocated, so noteUse stays lock-free.
    mutable std::mutex m_stateMutex;

    std::jthread m_worker;
    std::mutex m_requestMutex;
    std::condition_variable_any m_requestCv;
    oc::deque<StreamRequest> m_requests;      // guarded by m_requestMutex
    std::mutex m_completionMutex;
    oc::deque<StreamCompletion> m_completions; // guarded by m_completionMutex
    oc::deque<StreamCompletion> m_completionScratch;
    // update() scratch, kept so it allocates nothing once warm
    oc::vector<Grant> m_grantHeap;
    oc::vector<uint32> m_retainOrder;
    oc::vector<uint32> m_promotions;

    oc::vector<RetiredImage> m_retiredImages;
    uint32 m_opCounter = 0;
    uint32 m_numOpsInFlight = 0;

    std::mutex m_pendingWritesMutex;
    oc::vector<uint16> m_pendingDescriptorWrites[RendererVKLayout::NUM_FRAMES_IN_FLIGHT];

    uint64 m_residentBytes = 0;        // streamable textures only (VMA allocation sizes)
    uint64 m_pinnedBytes = 0;
    uint64 m_tailBytes = 0;
    uint64 m_desiredBytes = 0;
    uint64 m_committedBytes = 0;       // file-byte estimate of resident + in-flight promotions (ledger)
    uint32 m_numStreamable = 0;
    uint32 m_frameCounter = 0;         // incremented once per update()
    // mipBias - log2(texelRatio), set by update(): one value per frame instead of a log2 per noteUse. Atomic: a late job may note.
    oc::atomic<float> m_wantMipBias = 0.0f;

    const TextureStreamingSettings& m_settings; // "Texture Streaming" tweaks
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_VK_DATA)
    TextureStreamer textureStreamer;
}
