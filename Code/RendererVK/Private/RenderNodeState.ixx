export module RendererVK:RenderNodeState;

import Core;
import Core.glm;
import Core.Sphere;
import Core.Transform;
import Threading;

import :Layout;
import :SlotAlloc;

// Render-node transform slots are lock-free and never move: a spawn never reallocates the array under setTransform or a push.
export class TransformSlots final
{
public:
    Transform& operator[](uint32 idx) { return m_transforms[idx]; }
    const Transform& operator[](uint32 idx) const { return m_transforms[idx]; }

    uint32 allocate(const Transform& transform)
    {
        const uint32 idx = m_slots.allocate(1);
        m_transforms.ensure(idx) = transform;
        return idx;
    }
    void free(uint32 idx) { m_slots.release(idx, 1); }

    // Every slot ever handed out (live or free): the node buffers' required size.
    uint32 highWater() const { return m_slots.highWater(); }
    uint32 numLive() const { return m_slots.highWater() - m_slots.numFree(); } // stats: may lag

private:
    SlotRangeAllocator m_slots;
    PagedArray<Transform> m_transforms;
};

export namespace Globals
{
    TransformSlots renderNodeTransforms;
}

// Declared before the friend lines below, which would otherwise introduce the names (RendererVK.fwd has extern "C++" ones).
export OC_FWD_ATTACH class ObjectContainer;
export OC_FWD_ATTACH class Renderer;
#ifndef _MSC_VER // clang: same for RendererState, global-module attached like Renderer
export OC_FWD_ATTACH class RendererState;
#endif

// Everything of RenderNode but its public API (RenderNode.ixx).
export class RenderNodeState
{
protected:

    friend class ObjectContainer;
    friend class Renderer;
    friend class RendererState;

    void moveFrom(RenderNodeState&& other) noexcept
    {
        m_transformIdx = other.m_transformIdx;
        m_skinnedBundleHandle = other.m_skinnedBundleHandle;
        m_lodStateBase = other.m_lodStateBase;
        m_transformUploadState = other.m_transformUploadState;
        m_passMask = other.m_passMask;
        m_pushFlags = other.m_pushFlags;
        m_bounds = other.m_bounds;
        m_meshInstances = oc::move(other.m_meshInstances);
        other.m_transformIdx = UINT32_MAX;
        other.m_skinnedBundleHandle = UINT32_MAX;
        other.m_lodStateBase = UINT32_MAX;
    }

    // One cache line. The push derives the rest from renderer tables. Do not add per-node side vectors.
    uint32 m_transformIdx = UINT32_MAX;
    uint32 m_skinnedBundleHandle = UINT32_MAX;
    // First slot of this node's LOD hysteresis state range on the GPU (UINT32_MAX = none).
    uint32 m_lodStateBase = UINT32_MAX;
    // Transform upload state: low bits = one pending bit per frame in flight (mutable: the push takes a const node);
    // high bits = the node-buffer generation at the last push (a mismatch sets all bits).
    static constexpr uint8 ALL_FRAMES_DIRTY = uint8((1u << RendererVKLayout::NUM_FRAMES_IN_FLIGHT) - 1);
    static_assert(8 - RendererVKLayout::NUM_FRAMES_IN_FLIGHT >= 6, "generation needs 6 bits");
    mutable uint8 m_transformUploadState = ALL_FRAMES_DIRTY;
    uint8 m_passMask = uint8(RendererVKLayout::PASS_ALL); // in the padding before m_bounds
    static_assert(RendererVKLayout::PASS_ALL <= 0xFF);
    uint8 m_pushFlags = 0; // PASS_FLAG_* ORed into every push of this node, whatever mask the pusher passes (setMover)
    static_assert(RendererVKLayout::PASS_FLAG_MOVER <= 0xFF);
    Sphere m_bounds;
    oc::vector<RendererVKLayout::InMeshInstance> m_meshInstances;
};
