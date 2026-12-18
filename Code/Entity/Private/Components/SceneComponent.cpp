module Entity;

import Core;
import Core.Transform;
import :Entity;

// The owning Entity sits directly before the component block (EntityComponentDetail::entityBaseOffset).
Entity* SceneComponent::getEntity()
{
    return reinterpret_cast<Entity*>(reinterpret_cast<uint8*>(this) - EntityComponentDetail::entityBaseOffset);
}

void SceneComponent::spawn(Entity& entity, const SpawnInfo& info, const Transform& base, uint8*& treeCursor)
{
    for (const SpawnInfo::ChildSpawnInfo& child : info.children)
    {
        if (!child.tmpl || child.baked)
            continue;
        EntityPtr childEntity = EntityState::create(*child.tmpl, child.localTransform, 0, treeCursor, &entity);
        if (!child.name.empty())
            childEntity->setName(child.name);
        if (!child.enabled)
            childEntity->setEnabled(false); // a reference site can disable, never re-enable
        children.emplace_back(oc::move(childEntity)); // reparentEntity would break the fresh tree allocation
    }
}

void SceneComponent::destroy(Entity& entity, const SpawnInfo& info)
{

}

void SceneComponent::addChild(EntityPtr child)
{
    children.emplace_back(oc::move(child));
}

bool SceneComponent::removeChild(Entity* child)
{
    auto it = oc::find_if(children.begin(), children.end(),
        [child](const EntityPtr& p) { return p.get() == child; });
    if (it == children.end())
        return false;
    children.erase(it);
    return true;
}

bool SceneComponent::replaceChild(Entity* oldChild, EntityPtr child)
{
    for (EntityPtr& slot : children)
        if (slot.get() == oldChild)
        {
            slot = oc::move(child);
            return true;
        }
    return false;
}

void SceneComponent::adoptChildren(SceneComponent& from)
{
    children = oc::move(from.children);
    Entity* self = getEntity();
    for (EntityPtr& child : children)
        child->parent = self;
}
