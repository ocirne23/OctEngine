module RendererVK;

import Core;
import :BindlessTextures;

bool BindlessTextures::syncCapacity(const oc::function<void()>& onGpuIdle)
{
    if (Globals::textureManager.getGeneration() == m_generation)
        return false;
    m_generation = Globals::textureManager.getGeneration();
    m_descriptorCount = Globals::textureManager.getMaxTextures();
    onGpuIdle();
    m_onCapacityChanged(m_descriptorCount);
    return true;
}

void BindlessTextures::applyPendingWrites(uint32 frameIdx)
{
    if (Globals::textureStreamer.debugRewriteAllSlots())
        for (uint16 i = 0; i < (uint16)Globals::textureManager.getNumTextures(); ++i)
            Globals::textureStreamer.queueDescriptorWrite(i);

    // Taken in one swap: a write queued meanwhile waits for this slot's next record.
    Globals::textureStreamer.takePendingDescriptorWrites(frameIdx, m_writes);
    if (m_writes.empty())
        return;
    const size_t numTextures = Globals::textureManager.getNumTextures();
    for (const uint16 texIdx : m_writes)
    {
        // Beyond the live count: the pending capacity growth refills every set, so drop it.
        if (texIdx >= m_descriptorCount || texIdx >= numTextures)
            continue;
        m_onSlotWrite(frameIdx, texIdx, Globals::textureManager.getViewForDescriptor(texIdx));
    }
}

void BindlessTextures::processPendingFrees(uint32 frameCounter, bool gpuIdle)
{
    // A slot freed in frame N is rewritten to the fallback in N's record; its image is destroyed at N + NUM_FRAMES_IN_FLIGHT.
    if (gpuIdle)
        m_retired.clear();
    else
        oc::erase_if(m_retired, [frameCounter](const RetiredTexture& retired) { return int32(frameCounter - retired.destroyFrame) >= 0; });

    for (const uint16 texIdx : m_pendingFrees)
    {
        Texture texture = Globals::textureManager.free(texIdx);
        if (texture.getImageView() && !gpuIdle)
            m_retired.push_back({ oc::move(texture), frameCounter + RendererVKLayout::NUM_FRAMES_IN_FLIGHT });
    }
    m_pendingFrees.clear();
}
