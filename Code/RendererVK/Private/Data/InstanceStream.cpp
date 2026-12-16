module RendererVK;

import Core;
import :InstanceStream;
import :Layout;

namespace
{
    uint32 growInstanceCapacity(uint32 current, uint32 needed)
    {
        uint64 capacity = current;
        while (capacity < needed)
            capacity *= 2;
        return (uint32)capacity;
    }
}

void InstanceStream::initialize(uint32 maxUniqueMeshes, oc::function<void()> onGpuIdle, oc::function<void()> onInvalidate,
    oc::function<void(uint32)> onInstanceCapacityGrown)
{
    m_maxUniqueMeshes = maxUniqueMeshes;
    m_onGpuIdle = oc::move(onGpuIdle);
    m_onInvalidate = oc::move(onInvalidate);
    m_onInstanceCapacityGrown = oc::move(onInstanceCapacityGrown);
    for (FrameSlot& s : m_slots)
    {
        createNodeBuffers(s);
        createInstanceBuffer(s);
        createFirstInstanceBuffer(s);
        // [0] = the registered mesh count: the slots the culls' draw-list compaction walks (read by device address).
        s.meshCount.initialize(sizeof(uint32),
            vk::BufferUsageFlagBits2::eShaderDeviceAddress,
            vk::MemoryPropertyFlagBits::eHostVisible, false, "MeshCount", BufferHostAccess::eSequentialWrite);
        s.mappedMeshCount = s.meshCount.mapMemory<uint32>();
        s.mappedMeshCount[0] = 0;
        s.meshCount.flushMappedMemory(sizeof(uint32));
    }
    createPrevNodeBuffers();
}

// Nothing to preserve on re-create: the generation bump re-uploads every node. TRANSFER_SRC: recordPrevCopy reads them.
void InstanceStream::createNodeBuffers(FrameSlot& s)
{
    s.transforms.initialize(m_maxRenderNodes * sizeof(RendererVKLayout::RenderNodeTransform),
        vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eTransferSrc,
        vk::MemoryPropertyFlagBits::eHostVisible, false, "RenderNodeTransforms", BufferHostAccess::eSequentialWrite);
    s.mappedTransforms = s.transforms.mapMemory<RendererVKLayout::RenderNodeTransform>();

    s.nodeStates.initialize(m_maxRenderNodes * sizeof(NodeState),
        vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eTransferSrc,
        vk::MemoryPropertyFlagBits::eHostVisible, false, "NodeStates", BufferHostAccess::eSequentialWrite);
    s.mappedNodeStates = s.nodeStates.mapMemory<NodeState>();
}

// Undefined contents after a re-create: for one frame the cull's push-stamp test fails and nodes draw without motion.
void InstanceStream::createPrevNodeBuffers()
{
    m_prevTransforms.initialize(m_maxRenderNodes * sizeof(RendererVKLayout::RenderNodeTransform),
        vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eTransferDst,
        vk::MemoryPropertyFlagBits::eDeviceLocal, false, "PrevRenderNodeTransforms");
    m_prevNodeStates.initialize(m_maxRenderNodes * sizeof(NodeState),
        vk::BufferUsageFlagBits2::eStorageBuffer | vk::BufferUsageFlagBits2::eTransferDst,
        vk::MemoryPropertyFlagBits::eDeviceLocal, false, "PrevNodeStates");
}

void InstanceStream::recordPrevCopy(vk::CommandBuffer cb, uint32 frameIdx, uint32 numNodes)
{
    if (numNodes == 0)
        return;
    const FrameSlot& s = m_slots[frameIdx];
    // The cull reads the previous set before the copy overwrites it.
    const vk::MemoryBarrier2 before{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
    };
    cb.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &before });
    cb.copyBuffer(s.transforms.getBuffer(), m_prevTransforms.getBuffer(),
        vk::BufferCopy{ .size = numNodes * sizeof(RendererVKLayout::RenderNodeTransform) });
    cb.copyBuffer(s.nodeStates.getBuffer(), m_prevNodeStates.getBuffer(), vk::BufferCopy{ .size = numNodes * sizeof(NodeState) });
    const vk::MemoryBarrier2 after{
        .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderStorageRead,
    };
    cb.pipelineBarrier2(vk::DependencyInfo{ .memoryBarrierCount = 1, .pMemoryBarriers = &after });
}

void InstanceStream::createInstanceBuffer(FrameSlot& s)
{
    // ReBAR (sequential write): the GPU reads it every frame. growInstances reads the mapping back to preserve instances (rare).
    s.meshInstances.initialize(m_maxInstances * sizeof(RendererVKLayout::InMeshInstance),
        vk::BufferUsageFlagBits2::eStorageBuffer,
        vk::MemoryPropertyFlagBits::eHostVisible, false, "MeshInstances", BufferHostAccess::eSequentialWrite);
    s.mappedMeshInstances = s.meshInstances.mapMemory<RendererVKLayout::InMeshInstance>();
}

void InstanceStream::createFirstInstanceBuffer(FrameSlot& s)
{
    s.firstInstances.initialize(m_maxUniqueMeshes * sizeof(uint32),
        vk::BufferUsageFlagBits2::eStorageBuffer,
        vk::MemoryPropertyFlagBits::eHostVisible, false, "FirstInstances", BufferHostAccess::eSequentialWrite);
    s.mappedFirstInstances = s.firstInstances.mapMemory<uint32>();
}

uint32 InstanceStream::claimInstances(uint32 count)
{
    const uint32 startIdx = oc::atomic_ref<uint32>(m_instanceCounter).fetch_add(count);
    if (startIdx + count <= m_maxInstances)
        return startIdx;
    // No rollback: un-bumping a non-top claim would corrupt the cursor. present() clamps to the smallest failed start.
    oc::atomic_ref<uint32> overflow(m_instanceOverflowStart);
    uint32 curOverflow = overflow.load(oc::memory_order_relaxed);
    while (startIdx < curOverflow && !overflow.compare_exchange_weak(curOverflow, startIdx)) {}
    oc::atomic_ref<uint32> pending(m_pendingMaxInstances);
    uint32 cur = pending.load(oc::memory_order_relaxed);
    while (cur < startIdx + count && !pending.compare_exchange_weak(cur, startIdx + count)) {}
    return UINT32_MAX;
}

void InstanceStream::beginFrame()
{
    m_instanceCounter = 0;
    m_instanceOverflowStart = UINT32_MAX;
    for (const uint16 meshIdx : getTouchedMeshes())
        m_numInstancesPerMesh[meshIdx] = 0;
    m_numTouchedMeshes = 0;
}

void InstanceStream::growToPendingDemand(uint32 currentFrameIdx)
{
    if (m_pendingMaxInstances > m_maxInstances)
        growInstances(m_pendingMaxInstances, currentFrameIdx);
    const uint32 pendingNodes = m_transforms.highWater();
    if (pendingNodes > m_maxRenderNodes)
        growRenderNodes(pendingNodes);
}

void InstanceStream::growRenderNodes(uint32 needed)
{
    m_maxRenderNodes = growInstanceCapacity(m_maxRenderNodes, needed);
    m_onGpuIdle();
    for (FrameSlot& s : m_slots)
        createNodeBuffers(s);
    createPrevNodeBuffers();
    ++m_bufferGeneration; // fresh (empty) GPU buffers: every node uploads again at its next push
    m_onInvalidate();
    printf("Renderer: grew render node capacity to %u\n", m_maxRenderNodes);
}

void InstanceStream::growInstances(uint32 needed, uint32 currentFrameIdx)
{
    m_maxInstances = growInstanceCapacity(m_maxInstances, needed);
    m_onGpuIdle();

    // The current slot's instances must survive the re-create (the copy reads the uncached mapping back: rare).
    FrameSlot& current = m_slots[currentFrameIdx];
    oc::vector<RendererVKLayout::InMeshInstance> written(current.mappedMeshInstances.begin(),
        current.mappedMeshInstances.begin() + m_instanceCounter);
    for (FrameSlot& s : m_slots)
        createInstanceBuffer(s);
    memcpy(current.mappedMeshInstances.data(), written.data(), written.size() * sizeof(RendererVKLayout::InMeshInstance));

    m_onInstanceCapacityGrown(m_maxInstances);
    m_onInvalidate();
    printf("Renderer: grew mesh instance capacity to %u\n", m_maxInstances);
}

void InstanceStream::onUniqueMeshCapacityGrown(uint32 maxUniqueMeshes)
{
    m_maxUniqueMeshes = maxUniqueMeshes;
    for (FrameSlot& s : m_slots)
        createFirstInstanceBuffer(s);
}
