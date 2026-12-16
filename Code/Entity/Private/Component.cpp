module Entity;

import Core;
import Core.glm;
import Core.Transform;
import :EntityState;
import :Entity;
import :ComponentLayout;

static void detachFromParent(Entity* parent, Entity* child)
{
    if (SceneComponent* psc = getComponent<SceneComponent>(parent))
        psc->removeChild(child);
}

void Entity::detachFromOwner()
{
    if (!parent)
        return;
    // Deletion path: the allocation reverts to per-entity freeing.
    breakContiguousAllocation(this);
    detachFromParent(parent, this);
}

void EntityState::detachKeepAllocation(Entity* child)
{
    if (child->parent)
        detachFromParent(child->parent, child);
}

Entity* EntityState::findAllocationRoot(Entity* entity)
{
    for (Entity* p = entity; p; p = p->parent)
    {
        if (!(p->flags & EEntityFlag_ContiguousAllocation))
            return nullptr; // broken chain - no intact allocation above
        if (p->flags & EEntityFlag_RootAllocation)
            return p;
    }
    return nullptr;
}

// Each intact contiguous non-root child of `parent` (except `skip`) becomes the root of its own allocation.
void EntityState::promoteChildSubtrees(Entity* parent, const Entity* skip)
{
    SceneComponent* sc = getComponent<SceneComponent>(parent);
    if (!sc)
        return;
    for (const EntityPtr& c : sc->children)
    {
        Entity* child = c.get();
        if (child == skip || !(child->flags & EEntityFlag_ContiguousAllocation) || (child->flags & EEntityFlag_RootAllocation))
            continue; // self-managing: path, broken, or grafted
        child->flags |= EEntityFlag_RootAllocation;
    }
}

void EntityState::breakContiguousAllocation(Entity* member)
{
    if (!((member->flags & EEntityFlag_ContiguousAllocation) && !(member->flags & EEntityFlag_RootAllocation)))
        return; // standalone, broken, or an allocation root
    if (!findAllocationRoot(member))
    {
        assert(false); // a flagged member always has an intact chain to its root
        return;
    }
    // Split: path ancestors become per-entity slices; off-path subtrees and the member keep their own allocations.
    const Entity* pathChild = member;
    for (Entity* p = member->parent; ; p = p->parent)
    {
        const bool isAllocationRoot = (p->flags & EEntityFlag_RootAllocation) != 0;
        promoteChildSubtrees(p, pathChild);
        p->flags &= uint8(~(EEntityFlag_ContiguousAllocation | EEntityFlag_RootAllocation));
        if (isAllocationRoot)
            break;
        pathChild = p;
    }
    member->flags |= EEntityFlag_RootAllocation;
}

void EntityState::breakContiguousAllocationFromRoot(Entity* root)
{
    assert(root->flags & EEntityFlag_RootAllocation);
    // Destroy-time fallback: each child subtree becomes its own allocation.
    promoteChildSubtrees(root, nullptr);
    root->flags &= uint8(~(EEntityFlag_ContiguousAllocation | EEntityFlag_RootAllocation));
}

bool EntityState::contiguousTreeSolelyOwned(Entity* entity)
{
    SceneComponent* sc = getComponent<SceneComponent>(entity);
    if (!sc)
        return true;
    for (const EntityPtr& c : sc->children)
    {
        Entity* child = c.get();
        if (!(child->flags & EEntityFlag_ContiguousAllocation) || (child->flags & EEntityFlag_RootAllocation))
            continue; // self-managing, not part of this block
        if (oc::atomic_ref<uint16>(child->refCount).load(oc::memory_order_relaxed) != 1)
            return false; // an external EntityPtr would outlive the tree teardown
        if (!contiguousTreeSolelyOwned(child))
            return false;
    }
    return true;
}

namespace
{
    inline constexpr uint32 getTotalInlineComponentSize()
    {
        uint32 total = 0;
        for (const uint16 size : EntityComponentDetail::inlineSizes)
            total += size;
        return total;
    }
    static_assert(getTotalInlineComponentSize() < UINT16_MAX - 1);
}