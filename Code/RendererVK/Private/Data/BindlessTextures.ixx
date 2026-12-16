export module RendererVK:BindlessTextures;

import Core;
import :VK;
import :Layout;
import :Texture;
import :TextureManager;
import :TextureStreamer;

// The Renderer's side of the BINDLESS texture arrays. The LAYOUT CAP (getLayoutCap) is baked into pipeline layouts and never
// changes; the LIVE COUNT (getDescriptorCount) sizes the variable-count sets and follows TextureManager's generation.
// Consumers are reached through two callbacks: onCapacityChanged(count) (GPU idle; re-allocate the sets) and
// onSlotWrite(frameIdx, texIdx, view). Also the deferred-free queue: a freed image lives until NUM_FRAMES_IN_FLIGHT later.
export class BindlessTextures final
{
public:
    void initialize(oc::function<void(uint32)> onCapacityChanged,
        oc::function<void(uint32 frameIdx, uint16 texIdx, vk::ImageView view)> onSlotWrite)
    {
        m_onCapacityChanged = oc::move(onCapacityChanged);
        m_onSlotWrite = oc::move(onSlotWrite);
        m_layoutCap = Globals::textureManager.getDescriptorCap(); // fixed layout cap; the live count grows separately
    }

    uint32 getLayoutCap() const { return m_layoutCap; }
    uint32 getDescriptorCount() const { return m_descriptorCount; }

    // Re-allocates the sets when the live count outgrew them. Runs at beginFrame and again in present() before recording.
    // Returns true when it grew (the caller re-records).
    bool syncCapacity(const oc::function<void()>& onGpuIdle);

    // Drains the streamer's queued slot writes into this frame slot's sets. Call before recording against them.
    void applyPendingWrites(uint32 frameIdx);

    // ---- Deferred frees (container teardown, splat set replacement) ----
    void queueFree(oc::span<const uint16> texIndices) { m_pendingFrees.insert(m_pendingFrees.end(), texIndices.begin(), texIndices.end()); }
    // Once per present(), before the record. gpuIdle destroys every retired image at once.
    void processPendingFrees(uint32 frameCounter, bool gpuIdle = false);

private:
    struct RetiredTexture
    {
        Texture texture;
        uint32 destroyFrame; // the renderer frame from which no frame in flight can sample it
    };

    oc::function<void(uint32)> m_onCapacityChanged;
    oc::function<void(uint32, uint16, vk::ImageView)> m_onSlotWrite;

    uint32 m_layoutCap = RendererVKLayout::INITIAL_TEXTURES;
    uint32 m_descriptorCount = RendererVKLayout::INITIAL_TEXTURES;
    uint32 m_generation = 0; // last seen TextureManager::getGeneration()
    oc::vector<uint16> m_pendingFrees;
    oc::vector<uint16> m_writes;
    oc::vector<RetiredTexture> m_retired; // destroyed after the device drain (~RendererState)
};
