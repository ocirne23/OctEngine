module Entity;

import Core;
import Core.glm;
import Core.Sphere;
import Core.Transform;
import :Entity;
import RendererVK;
import Spatial;

void RenderComponent::spawn(Entity& entity, const SpawnInfo& info, const Transform& base)
{
    if (info.bake)
    {
        localTransform = Transform(); // the bake's geometry carries the own Render's placement
        node = Globals::rendererVK.spawnMeshNode(info.bake->mesh, info.bake->material.index(), RendererVKLayout::EPipelineIndex::LitOpaque, base);
        return;
    }
    if (!info.container)
        return;
    localTransform = info.localTransform;
    const Transform world = composeTransform(base, info.localTransform);
    if (info.skinned && info.container->isSkinned())
        node = info.container->spawnSkinnedNode(world);
    else
        node = info.container->spawnNodeForIdx(info.nodeIdx, world);
    if (node.isValid() && info.color.x >= 0.0f)
        node.setMaterialOverride(RenderMaterial::getOrCreateSolidColor(info.color, info.emissive));
    // Spatial registration happens in Entity::create, after every component spawns.
}

void RenderComponent::destroy(Entity& entity, const SpawnInfo& info)
{

}

void RenderComponent::place(const Transform& world)
{
    node.setTransform(composeTransform(world, localTransform));
}

const RenderComponent::SpawnInfo* getRenderSpawnInfo(const Entity* entity)
{
    return getSpawnInfo<RenderComponent>(entity);
}
