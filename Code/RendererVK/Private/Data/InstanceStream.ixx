export module RendererVK:InstanceStream;

import Core;
import Core.Transform;
import :VK;
import :Buffer;
import :Layout;
import :RenderNodeState; // Globals::renderNodeTransforms

// The per-frame instance stream: the mapped buffers the entity pass writes during renderNode, one set per frame slot.
// The instance claim is a lock-free monotonic bump: a failed claim is NOT rolled back (that would corrupt the cursor);
// present() clamps the counter to the smallest failed claim, and the capacity grows at the next beginFrame.
// Transform slots are recycled, so the buffers carry a GENERATION (a bump marks every node dirty).
// Motion vectors read last frame's transforms from a device-local copy (recordPrevCopy). See Scene.md, PostProcess.md.
// Growth calls back out: onGpuIdle before a re-create, then onInvalidate; the instance buffers also notify the cull pipelines.
export class InstanceStream final
{
public:
    // One record per render node (instance_cull.inc.glsl in_nodeStates).
    struct NodeState
    {
        uint32 passMask;     // stampedPassMask: the PASS_* byte + the push frame
        int32 lodStateBias;  // LOD state slot = instanceIdx + bias; only for nodes with a LOD chain
    };
    static_assert(sizeof(NodeState) == 8);

    struct FrameSlot
    {
        Buffer transforms;
        Buffer nodeStates;   // NodeState per render node, written at push time
        Buffer meshInstances;
        Buffer firstInstances;
        Buffer meshCount;    // [0] registered mesh count: the slots the culls' draw-list compaction walks

        oc::span<RendererVKLayout::RenderNodeTransform> mappedTransforms;
        oc::span<NodeState> mappedNodeStates;
        oc::span<RendererVKLayout::InMeshInstance> mappedMeshInstances;
        oc::span<uint32> mappedFirstInstances;
        oc::span<uint32> mappedMeshCount;
    };

    void initialize(uint32 maxUniqueMeshes, oc::function<void()> onGpuIdle, oc::function<void()> onInvalidate,
        oc::function<void(uint32)> onInstanceCapacityGrown);

    FrameSlot& slot(uint32 frameIdx) { return m_slots[frameIdx]; }
    const FrameSlot& slot(uint32 frameIdx) const { return m_slots[frameIdx]; }

    // ---- Last frame's node transforms (the motion vectors) ----
    Buffer& getPrevTransforms() { return m_prevTransforms; }
    Buffer& getPrevNodeStates() { return m_prevNodeStates; }
    // In the primary, after the main cull: this slot's transforms and node states -> the previous set.
    void recordPrevCopy(vk::CommandBuffer cb, uint32 frameIdx, uint32 numNodes);
    // The PASS_* byte + the push frame (24 bits); the cull compares the frame against u_frameIndex - 1.
    static uint32 stampedPassMask(uint32 passMask, uint32 frameIndex) { return passMask | (frameIndex << 8); }

    // ---- The push path (jobs, lock-free) ----
    // Claims count contiguous slots, or UINT32_MAX when the frame is full.
    uint32 claimInstances(uint32 count);
    // One add per mesh and push, never per instance.
    void noteMeshInstances(uint16 meshIdx, uint32 count)
    {
        if (count == 0)
            return; // a zero add would list the mesh twice
        if (oc::atomic_ref<uint32>(m_numInstancesPerMesh[meshIdx]).fetch_add(count, oc::memory_order_relaxed) == 0)
            m_touchedMeshes[oc::atomic_ref<uint32>(m_numTouchedMeshes).fetch_add(1, oc::memory_order_relaxed)] = meshIdx;
    }

    // ---- Render node transform slots (spawn path, lock-free: TransformSlots) ----
    // Never grows the node buffers mid-frame (that would drop the pushed transforms). A node past capacity is skipped
    // until growToPendingDemand.
    uint32 allocateTransform(const Transform& transform) { return m_transforms.allocate(transform); }
    void freeTransform(uint32 idx) { m_transforms.free(idx); }
    Transform& getTransform(uint32 idx) { return m_transforms[idx]; }
    uint32 getNumTransforms() const { return m_transforms.highWater(); }
    uint32 getNumLiveTransforms() const { return m_transforms.numLive(); }
    uint8 getBufferGeneration() const { return m_bufferGeneration; }

    // ---- Per-frame bookkeeping ----
    void beginFrame();
    // Applies the capacity that last frame's overflows asked for. Called before this frame writes anything.
    void growToPendingDemand(uint32 currentFrameIdx);
    uint32 getInstanceCount() const { return m_instanceCounter; }
    // Claims past the capacity never wrote: the valid prefix ends at the smallest one.
    void clampInstanceCountToOverflow() { m_instanceCounter = oc::min(m_instanceCounter, m_instanceOverflowStart); }
    uint32 getNumInstancesForMesh(uint32 meshIdx) const { return m_numInstancesPerMesh[meshIdx]; }
    // Every mesh with instances this frame, once each.
    oc::span<const uint16> getTouchedMeshes() const { return { m_touchedMeshes.data(), m_numTouchedMeshes }; }

    uint32 getMaxRenderNodes() const { return m_maxRenderNodes; }
    uint32 getMaxInstances() const { return m_maxInstances; }

    // ---- Capacity ----
    void growRenderNodes(uint32 needed);
    void growInstances(uint32 needed, uint32 currentFrameIdx);
    // Re-creates the per-slot first-instance buffers (rewritten every present()).
    void onUniqueMeshCapacityGrown(uint32 maxUniqueMeshes);

private:
    void createNodeBuffers(FrameSlot& s);
    void createInstanceBuffer(FrameSlot& s);
    void createFirstInstanceBuffer(FrameSlot& s);
    void createPrevNodeBuffers();

    oc::array<FrameSlot, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_slots;
    Buffer m_prevTransforms; // device-local, one set for every slot
    Buffer m_prevNodeStates;
    TransformSlots& m_transforms = Globals::renderNodeTransforms;
    static constexpr uint32 MESH_INDEX_RANGE = 1u << 16; // InMeshInstance::meshIdx is 16 bits
    oc::vector<uint32> m_numInstancesPerMesh = oc::vector<uint32>(MESH_INDEX_RANGE, 0u); // never resized
    oc::vector<uint16> m_touchedMeshes = oc::vector<uint16>(MESH_INDEX_RANGE, uint16(0));
    uint32 m_numTouchedMeshes = 0;

    oc::function<void()> m_onGpuIdle;
    oc::function<void()> m_onInvalidate;
    oc::function<void(uint32)> m_onInstanceCapacityGrown;

    uint32 m_maxRenderNodes = RendererVKLayout::INITIAL_RENDER_NODES;
    uint32 m_maxInstances = RendererVKLayout::INITIAL_INSTANCE_DATA;
    uint32 m_maxUniqueMeshes = 0;
    uint8 m_bufferGeneration = 0; // bumped on node-buffer re-create (RenderNode dirty bits)

    uint32 m_instanceCounter = 0;
    uint32 m_pendingMaxInstances = 0;
    uint32 m_instanceOverflowStart = UINT32_MAX; // smallest failed claim this frame
};
