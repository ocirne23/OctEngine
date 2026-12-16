export module RendererVK:RenderNode;

import Core;
import Core.Sphere;
import Core.Transform;

import :Layout;
import :RenderNodeState;

// RAII handle to a spawned renderer instance (movable, like PhysicsBody). Destroying it recycles the transform slot and, for a
// skinned node, parks its allocation bundle for the next spawnSkinnedNode of the same container.
export OC_FWD_ATTACH class RenderNode final : public RenderNodeState
{
public:

    // ---- Lifetime ----

    RenderNode() = default;
    RenderNode(RenderNode&& other) noexcept { moveFrom(oc::move(other)); }
    RenderNode& operator=(RenderNode&& other) noexcept;
    ~RenderNode() { destroy(); }

    bool isValid() const { return m_transformIdx != UINT32_MAX; }
    void destroy();

    // ---- Transform and bounds ----

    // The only write path (a mutable getTransform would bypass the dirty tracking). One owner per node: setTransform and renderNode
    // of the same node never run concurrently.
    void setTransform(const Transform& transform);
    const Transform& getTransform() const { return Globals::renderNodeTransforms[m_transformIdx]; }

    const Sphere& getLocalBounds() const { return m_bounds; }
    Sphere getWorldBounds() const;

    // ---- Drawing ----

    size_t getNumMeshInstances() const { return m_meshInstances.size(); }

    // Per-entity TINT: rewrites every mesh instance's material index (pair with RenderMaterial::getOrCreateSolidColor). Applies at the
    // next renderNode(). Main thread.
    void setMaterialOverride(uint16 materialIdx);

    // The PASS_* bits renderNode(node) pushes with (PASS_ALL by default; 0 = skipped). Set on main; read by the pushing job.
    void setPassMask(uint32 passMask) { m_passMask = uint8(passMask); }
    uint32 getPassMask() const { return m_passMask; }
    // A mover (units, players, shots, dynamic bodies): the snow site map ignores it (RT_MASK_MOVER), so a passing unit is no roof.
    // Set once at spawn, before the first push.
    void setMover(bool mover) { m_pushFlags = mover ? uint8(RendererVKLayout::PASS_FLAG_MOVER) : uint8(0); }

    // True only for nodes spawned via ObjectContainer::spawnSkinnedNode. Pass the node to Renderer::setSkinningPalette each frame.
    bool isSkinned() const { return m_skinnedBundleHandle != UINT32_MAX; }

    // ---- Not copyable ----

    RenderNode(const RenderNode&) = delete;
    RenderNode& operator=(const RenderNode&) = delete;
};
static_assert(sizeof(RenderNode) <= 56);

// ---- Inline bodies ----

OC_FWD_ATTACH_BEGIN
inline RenderNode& RenderNode::operator=(RenderNode&& other) noexcept
{
    if (this != &other)
    {
        destroy();
        moveFrom(oc::move(other));
    }
    return *this;
}

inline void RenderNode::setTransform(const Transform& transform)
{
    Transform& current = Globals::renderNodeTransforms[m_transformIdx];
    if (current.pos == transform.pos && current.scale == transform.scale && current.quat == transform.quat)
        return;
    current = transform;
    m_transformUploadState |= ALL_FRAMES_DIRTY;
}

inline Sphere RenderNode::getWorldBounds() const
{
    const Transform& transform = getTransform();
    return Sphere(transform.quat * m_bounds.pos * transform.scale + transform.pos, m_bounds.radius * transform.scale);
}

inline void RenderNode::setMaterialOverride(uint16 materialIdx)
{
    for (RendererVKLayout::InMeshInstance& instance : m_meshInstances)
        instance.materialIdx = materialIdx;
}
OC_FWD_ATTACH_END
