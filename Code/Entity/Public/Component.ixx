export module Entity:Component;

// The components and their accessors. Each type is a partition under Private/Components.
export import :SceneComponent;
export import :RenderComponent;
export import :AnimatorComponent;
export import :PhysicsComponent;
export import :AudioComponent;
export import :ParticleComponent;
export import :ForceComponent;
export import :LightComponent;
export import :NetworkComponent;
export import :GameUnitComponent;
export import :GameStructureComponent;
export import :GameProjectileComponent;
export import :BoneModel;
export import :SceneAnimatorComponent; // PARKED: no component id / type bit
export import :HumanoidAnimatorComponent;
export import :GameWalkerComponent;
export import :ScriptComponent;

import Core;
import Core.OcBit;

import :EntityState;
import :Entity;
import :ComponentLayout;

// The entity's component of type T, or null. Components sit in the entity's allocation at the offsets typeBits give.
export template <typename T>
bool hasComponent(const EntityState* entity)
{
    return (static_cast<const Entity*>(entity)->getTypeBits() & (1 << T::getId())) != 0;
}

export template <typename T>
T* getComponent(EntityState* entity)
{
    constexpr EComponentID id = T::getId();
    static_assert(uint16(id) < MaxInlineComponentTypes, "Only inline components are supported");
    const uint16 typeBits = static_cast<const Entity*>(entity)->getTypeBits();
    if (!(typeBits & (1 << id)))
        return nullptr;
    return reinterpret_cast<T*>(reinterpret_cast<uint8*>(entity) + EntityComponentDetail::componentByteOffset(typeBits, id));
}

// The SpawnInfo recipe the entity's template holds for component T (null: no template, or no T).
export template <typename T>
const typename T::SpawnInfo* getSpawnInfo(const Entity* entity)
{
    const EntitySpawnTemplate* tmpl = entity->getSpawnTemplate();
    if (!tmpl || !hasComponent<T>(entity))
        return nullptr;
    const uint16 below = uint16(entity->getTypeBits() & ((1u << T::getId()) - 1));
    const size_t idx = size_t(oc::popcnt(below));
    return idx < tmpl->spawnInfos.size() ? static_cast<const typename T::SpawnInfo*>(tmpl->spawnInfos[idx].get()) : nullptr;
}

// The same read on a template alone.
export template <typename T>
const typename T::SpawnInfo* getTemplateSpawnInfo(const EntitySpawnTemplate& tmpl)
{
    if (!(tmpl.archetype.typeBits & (1u << T::getId())))
        return nullptr;
    const uint16 below = uint16(tmpl.archetype.typeBits & ((1u << T::getId()) - 1));
    const size_t idx = size_t(oc::popcnt(below));
    return idx < tmpl.spawnInfos.size() ? static_cast<const typename T::SpawnInfo*>(tmpl.spawnInfos[idx].get()) : nullptr;
}
