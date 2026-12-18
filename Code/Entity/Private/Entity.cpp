module Entity;

import Core;
import Core.Log;
import Core.Time;
import Core.glm;
import Core.Sphere;
import Core.Transform;
import File;
import :EntityState;
import :Component;
import :ComponentLayout;
import :Allocator;
import :EntityNames;
import :NetworkManager;

import RendererVK;
import Spatial;

EntityArchetype makeEntityArchetype(uint16 typeBits)
{
    return EntityArchetype{ uint16(getEntityAllocSize(typeBits)), typeBits };
}

// A name set after the spawn lives in Globals::entityNames. Otherwise the name is the template's displayName.
void Entity::setName(oc::string_view newName)
{
    Globals::entityNames.set(this, newName);
}

const char* Entity::getName() const
{
    if (const char* name = Globals::entityNames.get(this))
        return name;
    return spawnTemplate ? spawnTemplate->displayName.c_str() : "";
}

bool Entity::hasName() const
{
    return Globals::entityNames.get(this) != nullptr || (spawnTemplate && !spawnTemplate->displayName.empty());
}

void Entity::setFrozen(bool on)
{
    flags = on ? uint8(flags | EEntityFlag_Frozen) : uint8(flags & ~EEntityFlag_Frozen);
    if (SceneComponent* sc = getComponent<SceneComponent>(this))
        for (const EntityPtr& child : sc->children)
            child->setFrozen(on);
}

EEntityCullMode Entity::getCullMode() const
{
    return spawnTemplate ? spawnTemplate->cullMode : EEntityCullMode::PerEntity;
}

const Entity* Entity::getCullOwner() const
{
    if (spatialEntry.isValid())
        return this;
    if (getCullMode() != EEntityCullMode::None)
        for (const Entity* p = parent; p; p = p->parent)
            if (p->spatialEntry.isValid() && p->getCullMode() == EEntityCullMode::RootOnly)
                return p;
    return nullptr;
}

// Judged by template mode, not by entry: an ancestor still spawning registers after its children.
static bool hasRootOnlyAncestor(const Entity* parent)
{
    for (const Entity* p = parent; p; p = p->getParent())
        if (p->getCullMode() == EEntityCullMode::RootOnly)
            return true;
    return false;
}

// A mover moves by itself (unit, shot, skinned or bone model, non-static body) or sits under a "Mover true" ancestor.
static bool spawnsAsMover(const Entity* entity)
{
    constexpr uint16 moving = (1u << EComponentID_Animator) | (1u << EComponentID_GameUnit) | (1u << EComponentID_GameProjectile)
        | (1u << EComponentID_HumanoidAnimator) | (1u << EComponentID_GameWalker);
    for (const Entity* e = entity; e; e = e->getParent())
    {
        const EntitySpawnTemplate* tmpl = e->getSpawnTemplate();
        if ((e->getTypeBits() & moving) != 0 || (tmpl && tmpl->mover))
            return true;
        if (const PhysicsComponent::SpawnInfo* physics = getSpawnInfo<PhysicsComponent>(e); physics && physics->bodyType != EPhysicsBodyType::Static)
            return true;
    }
    return false;
}

// RenderNode::setMover on one entity's nodes: its RenderComponent's and its HumanoidAnimator's bones.
static void markMoverNodes(Entity* entity)
{
    if (RenderComponent* render = getComponent<RenderComponent>(entity); render && render->node.isValid())
        render->node.setMover(true);
    if (HumanoidAnimatorComponent* humanoid = getComponent<HumanoidAnimatorComponent>(entity))
        for (HumanoidAnimatorComponent::Bone& bone : humanoid->bones)
            if (bone.node.isValid())
                bone.node.setMover(true);
}

void markMoverTree(Entity* root)
{
    if (!root)
        return;
    markMoverNodes(root);
    if (const SceneComponent* sc = getComponent<SceneComponent>(root))
        for (const EntityPtr& child : sc->children)
            markMoverTree(child.get());
}

static void gatherTreeCullBounds(Entity* entity, const Transform& toRoot, Sphere& bounds, bool& any)
{
    if (const RenderComponent* render = getComponent<RenderComponent>(entity); render && render->node.isValid())
    {
        const Sphere& local = render->node.getLocalBounds();
        if (local.radius >= 0.0f && std::isfinite(local.radius) && !glm::any(glm::isnan(local.pos)) && !glm::any(glm::isinf(local.pos)))
        {
            const Transform t = composeTransform(toRoot, render->localTransform);
            const float inflate = render->node.isSkinned() ? Globals::spatialIndex.getCullingConfig().skinnedRadiusScale : 1.0f;
            Sphere placed(t.quat * (local.pos * t.scale) + t.pos, local.radius * t.scale * inflate);
            if (any)
                bounds.combineSphere(placed);
            else
                bounds = placed;
            any = true;
        }
    }
    if (const HumanoidAnimatorComponent* humanoid = getComponent<HumanoidAnimatorComponent>(entity))
        humanoid->addRestBounds(toRoot, bounds, any);
    if (const SceneComponent* sc = getComponent<SceneComponent>(entity))
        for (const EntityPtr& child : sc->children)
            gatherTreeCullBounds(child.get(), composeTransform(toRoot, Transform(child->pos, child->scale, child->rot)), bounds, any);
}

void EntityState::refreshTreeCullBounds()
{
    if (!spawnTemplate || spawnTemplate->cullMode != EEntityCullMode::RootOnly)
        return;
    Sphere bounds{ glm::vec3(0.0f), 0.0f };
    bool any = false;
    gatherTreeCullBounds(&self(), Transform(), bounds, any);
    spawnTemplate->treeCullBounds = bounds;
    oc::atomic_ref<uint32>(spawnTemplate->treeCullBoundsState).store(any ? 2u : 1u);
}

// The template's cached subtree bounds placed at `world`.
static Sphere placeTreeCullBounds(const EntitySpawnTemplate& tmpl, const Transform& world)
{
    const Sphere& local = tmpl.treeCullBounds;
    return Sphere(world.quat * (local.pos * world.scale) + world.pos, local.radius * world.scale);
}

void EntityState::placeSpatialEntry()
{
    if (!spatialEntry.isValid())
        return;
    if (self().getCullMode() == EEntityCullMode::RootOnly)
    {
        const Sphere bounds = placeTreeCullBounds(*spawnTemplate, Transform(pos, scale, rot));
        Globals::spatialIndex.updateEntry(spatialEntry.handle(), glm::dvec3(bounds.pos), bounds.radius);
        return;
    }
    const RenderComponent* render = getComponent<RenderComponent>(this);
    const float radius = render && render->node.isValid() ? render->node.getWorldBounds().radius : 0.0f;
    Globals::spatialIndex.updateEntry(spatialEntry.handle(), glm::dvec3(pos), radius);
}

// The render pass mask a spatial entry's stamps give under the culling config.
static uint32 spatialRenderPassMask(SpatialHandle handle)
{
    const SpatialIndex& spatialIndex = Globals::spatialIndex;
    const SpatialCullingConfig& culling = spatialIndex.getCullingConfig();
    if (culling.mode < int(ESpatialCullMode::Cull))
        return RendererVKLayout::PASS_ALL;
    const uint32 spatialMask = spatialIndex.getPassMask(handle);
    if (spatialMask & SpatialPassBit_Main)
        return RendererVKLayout::PASS_ALL;
    if (culling.mode == int(ESpatialCullMode::MainOnly))
        return 0;
    if (spatialMask & SpatialPassBit_Near)
        return RendererVKLayout::PASS_SHADOW | RendererVKLayout::PASS_GI; // off-screen but shadow/RT relevant
    if (spatialMask & SpatialPassBit_Shadow)
        return RendererVKLayout::PASS_SHADOW; // off-screen, up-sun of the view
    return 0;
}

void EntityState::updateSelf(RenderBatch& renderBatch, float deltaSeconds, const Transform& parentWorld, uint32 cullPassMask, oc::vector<EntityUpdateNode>& outChildren)
{
    Renderer& renderer = renderBatch.renderer();
    const ComponentOffsets offsets = getComponentOffsets(typeBits);

    SceneComponent* sc = getComponent<SceneComponent>(this, offsets);
    if (!self().isEnabled())
    {
        if (!isPhysicsSuspended())
        {
            suspendPhysicsTree(self(), sc);
            setPhysicsSuspended(true);
        }
        return;
    }
    if (isPhysicsSuspended())
        setPhysicsSuspended(false);

    const bool frozen = self().isFrozen() || Globals::time.isPaused();
    const bool simStep = !frozen && deltaSeconds > 0.0f;
    if (!frozen)
    {
        if (simStep)
        {
            if (GameUnitComponent* gameUnit = getComponent<GameUnitComponent>(this, offsets))
                gameUnit->update(self(), deltaSeconds);
            if (GameStructureComponent* gameStructure = getComponent<GameStructureComponent>(this, offsets))
                gameStructure->update(self(), deltaSeconds);
            if (GameProjectileComponent* gameProjectile = getComponent<GameProjectileComponent>(this, offsets))
                gameProjectile->update(self(), deltaSeconds);
            if (GameWalkerComponent* gameWalker = getComponent<GameWalkerComponent>(this, offsets))
                gameWalker->update(self(), deltaSeconds);

            if (ScriptComponent* script = getComponent<ScriptComponent>(this, offsets))
                script->update(self(), deltaSeconds);
        }

        if (NetworkComponent* network = getComponent<NetworkComponent>(this, offsets))
            network->update(self(), deltaSeconds);

        if (AnimatorComponent* animator = getComponent<AnimatorComponent>(this, offsets); animator && simStep)
            animator->update(self(), renderer, deltaSeconds);

        if (PhysicsComponent* physics = getComponent<PhysicsComponent>(this, offsets))
            physics->update(self(), parentWorld);

        if (HumanoidAnimatorComponent* humanoid = getComponent<HumanoidAnimatorComponent>(this, offsets); humanoid && simStep)
            humanoid->update(self(), deltaSeconds);
    }

    const Transform world = composeTransform(parentWorld, Transform(pos, scale, rot));
    RenderComponent* render = getComponent<RenderComponent>(this, offsets);
    if (render && !render->node.isValid())
        render = nullptr;
    if (render)
        render->place(world);

    const EEntityCullMode cullMode = self().getCullMode();
    uint32 passMask = RendererVKLayout::PASS_ALL;
    uint32 childCullPassMask = cullPassMask;
    Sphere renderBounds;
    bool haveRenderBounds = false; // the spatial update's bounds, handed to the push
    if (spatialEntry.isValid())
    {
        const bool cullRoot = cullMode == EEntityCullMode::RootOnly;
        if (cullRoot)
        {
            const Sphere bounds = placeTreeCullBounds(*spawnTemplate, world);
            Globals::spatialIndex.updateEntry(spatialEntry.handle(), glm::dvec3(bounds.pos), bounds.radius);
        }
        else if (render)
        {
            renderBounds = render->node.getWorldBounds();
            haveRenderBounds = true;
            const float radius = render->node.isSkinned() ? renderBounds.radius * Globals::spatialIndex.getCullingConfig().skinnedRadiusScale : renderBounds.radius;
            Globals::spatialIndex.updateEntry(spatialEntry.handle(), glm::dvec3(renderBounds.pos), radius);
        }
        else
            Globals::spatialIndex.updateEntry(spatialEntry.handle(), glm::dvec3(world.pos), 0.0f);
        if (render || cullRoot)
            passMask = spatialRenderPassMask(spatialEntry.handle());
        childCullPassMask = cullRoot ? passMask : EntityCullPass_Own;
    }
    else if (cullPassMask != EntityCullPass_Own && cullMode != EEntityCullMode::None)
        passMask = cullPassMask;
    if (render && passMask != 0 && render->node.getPassMask() != 0) // pass mask 0: hidden by its owner
    {
        if (haveRenderBounds)
            renderBatch.push(render->node, passMask, renderBounds);
        else
            renderBatch.push(render->node, passMask);
    }

    if (HumanoidAnimatorComponent* humanoid = getComponent<HumanoidAnimatorComponent>(this, offsets))
        humanoid->place(renderBatch, world, passMask);

    if (AudioComponent* audio = getComponent<AudioComponent>(this, offsets))
        audio->update(self(), world);

    if (ParticleComponent* particle = getComponent<ParticleComponent>(this, offsets))
        if (!frozen)
            particle->update(self(), world, deltaSeconds);

    if (ForceComponent* force = getComponent<ForceComponent>(this, offsets))
        force->update(self(), world);

    if (LightComponent* light = getComponent<LightComponent>(this, offsets))
        light->update(self(), renderer, world);

    if (sc)
        for (const EntityPtr& child : sc->children)
            outChildren.push_back({ child.get(), world, childCullPassMask });
}

// Recursive alloc size of the template's tree, cached on the template (every racing writer stores the same value).
static uint32 getTreeAllocSize(const EntitySpawnTemplate& tmpl)
{
    const uint32 cached = oc::atomic_ref<uint32>(tmpl.treeAllocSize).load(oc::memory_order_relaxed);
    if (cached)
        return cached;

    uint32 size = tmpl.archetype.allocSize;
    if (tmpl.archetype.typeBits & (1 << EComponentID_Scene)) // Scene is bit 0, so its SpawnInfo is spawnInfos[0]
    {
        const auto* info = static_cast<const SceneComponent::SpawnInfo*>(tmpl.spawnInfos[0].get());
        for (const SceneComponent::SpawnInfo::ChildSpawnInfo& child : info->children)
            if (child.tmpl && !child.baked)
                size += getTreeAllocSize(*child.tmpl);
    }
    oc::atomic_ref<uint32>(tmpl.treeAllocSize).store(size, oc::memory_order_relaxed);
    return size;
}

// NetworkComponent count over the template's tree, cached like getTreeAllocSize.
static uint32 getTreeNetworkCount(const EntitySpawnTemplate& tmpl)
{
    const uint32 cached = oc::atomic_ref<uint32>(tmpl.treeNetworkCount).load(oc::memory_order_relaxed);
    if (cached != UINT32_MAX)
        return cached;

    uint32 count = (tmpl.archetype.typeBits >> EComponentID_Network) & 1;
    if (tmpl.archetype.typeBits & (1 << EComponentID_Scene))
    {
        const auto* info = static_cast<const SceneComponent::SpawnInfo*>(tmpl.spawnInfos[0].get());
        for (const SceneComponent::SpawnInfo::ChildSpawnInfo& child : info->children)
            if (child.tmpl && !child.baked)
                count += getTreeNetworkCount(*child.tmpl);
    }
    oc::atomic_ref<uint32>(tmpl.treeNetworkCount).store(count, oc::memory_order_relaxed);
    return count;
}

EntityPtr Entity::create(const EntitySpawnTemplate& tmpl, const Transform& transform, uint8 initialFlags)
{
    // One allocation for the whole prefab tree; the create overload below carves each entity's slice.
    uint8* treeCursor = static_cast<uint8*>(Globals::entityAllocator.allocate(getTreeAllocSize(tmpl)));
    // A server tree minting more than one netId holds the register lock for the whole spawn: the client adopts
    // base + cursor in DFS order. Single-component trees stay parallel.
    const bool lockNetIds = getTreeNetworkCount(tmpl) > 1
        && Globals::networkManager.role() == ENetRole::Server;
    if (lockNetIds)
        Globals::networkManager.beginTreeRegistration();
    if (tmpl.global)
        initialFlags |= EEntityFlag_Global; // root only
    EntityPtr root = EntityState::create(tmpl, transform, initialFlags | EEntityFlag_RootAllocation, treeCursor, nullptr);
    if (lockNetIds)
        Globals::networkManager.endTreeRegistration();
    return root;
}

EntityPtr EntityState::create(const EntitySpawnTemplate& tmpl, const Transform& transform, uint8 initialFlags, uint8*& treeCursor, Entity* parent)
{
    void* buffer = treeCursor;
    treeCursor += tmpl.archetype.allocSize; // per-entity sizes are 16-aligned, so a straight bump stays aligned

    if (parent && parent->isFrozen())
        initialFlags |= EEntityFlag_Frozen; // Frozen is a subtree state: a child spawns into it already set

    Entity* entity = ::new (buffer) Entity();
    entity->parent = parent; // linked before components spawn
    entity->pos = transform.pos;
    entity->scale = transform.scale;
    entity->rot = transform.quat;

    entity->spawnTemplate = &tmpl; // also the name source (see Entity::getName)
    entity->typeBits = tmpl.archetype.typeBits;
    entity->flags = initialFlags | EEntityFlag_ContiguousAllocation; // slice owned by the tree block until broken
    entity->setEnabled(tmpl.enabled);
    entity->setPrefabInstance(!tmpl.prefabName.empty()); // a registered prefab spawns as a locked instance

    int idx = 0;
    uint16 offset = EntityComponentDetail::entityBaseOffset;
    for (uint16 i = 0; i < MaxInlineComponentTypes; ++i)
        if (entity->typeBits & (1 << i))
        {
            entity->createComponent(EComponentID(i), offset, tmpl.spawnInfos[idx++].get(), transform, treeCursor);
            offset += EntityComponentDetail::inlineSizes[i];
        }
    if (spawnsAsMover(entity)) // before the first push
        markMoverNodes(entity);

    // Every entity registers spatially. A tree child's bounds go through its ancestors' transforms: an entry at the
    // local position is never stamped, so the child is never visited or placed.
    // CullMode None registers nothing, and so does anything under a RootOnly ancestor.
    if (tmpl.cullMode == EEntityCullMode::RootOnly && !hasRootOnlyAncestor(parent))
    {
        assert(!glm::any(glm::isnan(transform.pos)) && !glm::any(glm::isinf(transform.pos)) && "spawn at a non-finite position");
        if (oc::atomic_ref<uint32>(tmpl.treeCullBoundsState).load(oc::memory_order_relaxed) == 0)
            entity->refreshTreeCullBounds();
        const Sphere bounds = placeTreeCullBounds(tmpl, transform);
        const uint32 layers = tmpl.treeCullBoundsState == 2 ? SpatialLayer_Entity | SpatialLayer_Render : SpatialLayer_Entity;
        entity->spatialEntry = SpatialEntry(Globals::spatialIndex.registerEntry(glm::dvec3(bounds.pos), bounds.radius, reinterpret_cast<uint64>(entity), layers));
    }
    else if (tmpl.cullMode == EEntityCullMode::PerEntity && !hasRootOnlyAncestor(parent))
    {
        glm::dvec3 center(transform.pos);
        float radius = 0.0f;
        uint32 layers = SpatialLayer_Entity;
        assert(!glm::any(glm::isnan(transform.pos)) && !glm::any(glm::isinf(transform.pos)) && "spawn at a non-finite position");
        if (const RenderComponent* render = getComponent<RenderComponent>(entity); render && render->node.isValid())
        {
            const Sphere bounds = render->node.getWorldBounds();
            // Unusable bounds (negative or non-finite radius): keep the spawn point; the first visit re-places it.
            const bool usable = bounds.radius >= 0.0f && std::isfinite(bounds.radius)
                && !glm::any(glm::isnan(bounds.pos)) && !glm::any(glm::isinf(bounds.pos));
            if (usable)
            {
                center = glm::dvec3(bounds.pos);
                radius = render->node.isSkinned() ? bounds.radius * Globals::spatialIndex.getCullingConfig().skinnedRadiusScale : bounds.radius;
            }
            layers |= SpatialLayer_Render;
        }
        for (const Entity* ancestor = parent; ancestor; ancestor = ancestor->parent)
        {
            center = glm::dvec3(ancestor->pos + ancestor->rot * (glm::vec3(center) * ancestor->scale));
            radius *= glm::abs(ancestor->scale);
        }
        entity->spatialEntry = SpatialEntry(Globals::spatialIndex.registerEntry(center, radius, reinterpret_cast<uint64>(entity), layers));
    }

    return EntityPtr(entity);
}

void EntityState::destroy(Entity* entity)
{
    constexpr uint8 rootContiguous = EEntityFlag_RootAllocation | EEntityFlag_ContiguousAllocation;

    // An intact allocation root frees the whole block only when every member is solely owned; otherwise it splits.
    if ((entity->flags & rootContiguous) == rootContiguous && !contiguousTreeSolelyOwned(entity))
        breakContiguousAllocationFromRoot(entity);

    // Stop global script events before teardown; waits for in-flight dispatches.
    if (ScriptComponent* script = getComponent<ScriptComponent>(entity))
        script->detachListener(*entity);

    const uint8 flags = entity->flags;
    const bool freesWholeTree = (flags & rootContiguous) == rootContiguous;
    const bool ownedByTreeBlock = (flags & EEntityFlag_ContiguousAllocation) && !(flags & EEntityFlag_RootAllocation);
    const uint32 size = freesWholeTree ? getTreeAllocSize(*entity->spawnTemplate) : getEntityAllocSize(entity->typeBits);

    int idx = 0;
    uint16 offset = EntityComponentDetail::entityBaseOffset;
    for (uint16 i = 0; i < MaxInlineComponentTypes; ++i)
        if (entity->typeBits & (1 << i))
        {
            entity->destroyComponent(EComponentID(i), offset, entity->spawnTemplate->spawnInfos[idx++].get());
            offset += EntityComponentDetail::inlineSizes[i];
        }

    Globals::entityNames.erase(entity);
    entity->~Entity();
    // Intact tree members skip their own free: the root's one deallocate reclaims the block.
    if (!ownedByTreeBlock)
        Globals::entityAllocator.deallocate(entity, size);
}

void EntityState::createComponent(EComponentID id, uint16 componentOffset, const void* info, const Transform& base, uint8*& treeCursor)
{
    switch (id)
    {
    case EComponentID_Scene:
    {
        SceneComponent* sc = reinterpret_cast<SceneComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (sc) SceneComponent();
        sc->spawn(self(), *static_cast<const SceneComponent::SpawnInfo*>(info), base, treeCursor);
        break;
    }
    case EComponentID_Render:
    {
        RenderComponent* rc = reinterpret_cast<RenderComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (rc) RenderComponent();
        rc->spawn(self(), *static_cast<const RenderComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_Animator:
    {
        AnimatorComponent* ac = reinterpret_cast<AnimatorComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (ac) AnimatorComponent();
        ac->spawn(self(), *static_cast<const AnimatorComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_Physics:
    {
        PhysicsComponent* pc = reinterpret_cast<PhysicsComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (pc) PhysicsComponent();
        pc->spawn(self(), *static_cast<const PhysicsComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_Audio:
    {
        AudioComponent* ac = reinterpret_cast<AudioComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (ac) AudioComponent();
        ac->spawn(self(), *static_cast<const AudioComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_Particle:
    {
        ParticleComponent* pc = reinterpret_cast<ParticleComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (pc) ParticleComponent();
        pc->spawn(self(), *static_cast<const ParticleComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_Force:
    {
        ForceComponent* fc = reinterpret_cast<ForceComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (fc) ForceComponent();
        fc->spawn(self(), *static_cast<const ForceComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_Light:
    {
        LightComponent* lc = reinterpret_cast<LightComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (lc) LightComponent();
        lc->spawn(self(), *static_cast<const LightComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_Network:
    {
        NetworkComponent* nc = reinterpret_cast<NetworkComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (nc) NetworkComponent();
        nc->spawn(self(), *static_cast<const NetworkComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_GameUnit:
    {
        GameUnitComponent* gu = reinterpret_cast<GameUnitComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (gu) GameUnitComponent();
        gu->spawn(self(), *static_cast<const GameUnitComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_GameStructure:
    {
        GameStructureComponent* gs = reinterpret_cast<GameStructureComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (gs) GameStructureComponent();
        gs->spawn(self(), *static_cast<const GameStructureComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_GameProjectile:
    {
        GameProjectileComponent* gp = reinterpret_cast<GameProjectileComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (gp) GameProjectileComponent();
        gp->spawn(self(), *static_cast<const GameProjectileComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_HumanoidAnimator:
    {
        HumanoidAnimatorComponent* ha = reinterpret_cast<HumanoidAnimatorComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (ha) HumanoidAnimatorComponent();
        ha->spawn(self(), *static_cast<const HumanoidAnimatorComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_GameWalker:
    {
        GameWalkerComponent* gw = reinterpret_cast<GameWalkerComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (gw) GameWalkerComponent();
        gw->spawn(self(), *static_cast<const GameWalkerComponent::SpawnInfo*>(info), base);
        break;
    }
    case EComponentID_Script:
    {
        ScriptComponent* scr = reinterpret_cast<ScriptComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        new (scr) ScriptComponent();
        scr->spawn(self(), *static_cast<const ScriptComponent::SpawnInfo*>(info), base);
        break;
    }
    default:
        __debugbreak();
    }
}

void EntityState::destroyComponent(EComponentID id, uint16 componentOffset, const void* info)
{
    switch (id)
    {
    case EComponentID_Scene:
    {
        SceneComponent* sc = reinterpret_cast<SceneComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        sc->destroy(self(), *static_cast<const SceneComponent::SpawnInfo*>(info));
        sc->~SceneComponent();
        break;
    }
    case EComponentID_Render:
    {
        RenderComponent* rc = reinterpret_cast<RenderComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        rc->destroy(self(), *static_cast<const RenderComponent::SpawnInfo*>(info));
        rc->~RenderComponent();
        break;
    }
    case EComponentID_Animator:
    {
        AnimatorComponent* ac = reinterpret_cast<AnimatorComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        ac->destroy(self(), *static_cast<const AnimatorComponent::SpawnInfo*>(info));
        ac->~AnimatorComponent();
        break;
    }
    case EComponentID_Physics:
    {
        PhysicsComponent* pc = reinterpret_cast<PhysicsComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        pc->destroy(self(), *static_cast<const PhysicsComponent::SpawnInfo*>(info));
        pc->~PhysicsComponent();
        break;
    }
    case EComponentID_Audio:
    {
        AudioComponent* ac = reinterpret_cast<AudioComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        ac->destroy(self(), *static_cast<const AudioComponent::SpawnInfo*>(info));
        ac->~AudioComponent();
        break;
    }
    case EComponentID_Particle:
    {
        ParticleComponent* pc = reinterpret_cast<ParticleComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        pc->destroy(self(), *static_cast<const ParticleComponent::SpawnInfo*>(info));
        pc->~ParticleComponent();
        break;
    }
    case EComponentID_Force:
    {
        ForceComponent* fc = reinterpret_cast<ForceComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        fc->destroy(self(), *static_cast<const ForceComponent::SpawnInfo*>(info));
        fc->~ForceComponent();
        break;
    }
    case EComponentID_Light:
    {
        LightComponent* lc = reinterpret_cast<LightComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        lc->destroy(self(), *static_cast<const LightComponent::SpawnInfo*>(info));
        lc->~LightComponent();
        break;
    }
    case EComponentID_Network:
    {
        NetworkComponent* nc = reinterpret_cast<NetworkComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        nc->destroy(self(), *static_cast<const NetworkComponent::SpawnInfo*>(info));
        nc->~NetworkComponent();
        break;
    }
    case EComponentID_GameUnit:
    {
        GameUnitComponent* gu = reinterpret_cast<GameUnitComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        gu->destroy(self(), *static_cast<const GameUnitComponent::SpawnInfo*>(info));
        gu->~GameUnitComponent();
        break;
    }
    case EComponentID_GameStructure:
    {
        GameStructureComponent* gs = reinterpret_cast<GameStructureComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        gs->destroy(self(), *static_cast<const GameStructureComponent::SpawnInfo*>(info));
        gs->~GameStructureComponent();
        break;
    }
    case EComponentID_GameProjectile:
    {
        GameProjectileComponent* gp = reinterpret_cast<GameProjectileComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        gp->destroy(self(), *static_cast<const GameProjectileComponent::SpawnInfo*>(info));
        gp->~GameProjectileComponent();
        break;
    }
    case EComponentID_HumanoidAnimator:
    {
        HumanoidAnimatorComponent* ha = reinterpret_cast<HumanoidAnimatorComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        ha->destroy(self(), *static_cast<const HumanoidAnimatorComponent::SpawnInfo*>(info));
        ha->~HumanoidAnimatorComponent();
        break;
    }
    case EComponentID_GameWalker:
    {
        GameWalkerComponent* gw = reinterpret_cast<GameWalkerComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        gw->destroy(self(), *static_cast<const GameWalkerComponent::SpawnInfo*>(info));
        gw->~GameWalkerComponent();
        break;
    }
    case EComponentID_Script:
    {
        ScriptComponent* scr = reinterpret_cast<ScriptComponent*>(reinterpret_cast<uint8*>(this) + componentOffset);
        scr->destroy(self(), *static_cast<const ScriptComponent::SpawnInfo*>(info));
        scr->~ScriptComponent();
        break;
    }
    default:
        __debugbreak();
    }
}

static bool isSelfOrDescendant(Entity* node, Entity* ancestor)
{
    for (Entity* p = node; p; p = p->getParent())
        if (p == ancestor)
            return true;
    return false;
}

void Entity::reparentEntity(Entity* newParent)
{
    if (this == newParent || parent == newParent)
        return;

    EntityPtr keepAlive(this);
    if ((flags & EEntityFlag_ContiguousAllocation) && !(flags & EEntityFlag_RootAllocation))
    {
        Entity* oldRoot = findAllocationRoot(parent);
        Entity* newRoot = (newParent && hasComponent<SceneComponent>(newParent) && !isSelfOrDescendant(newParent, this))
                        ? findAllocationRoot(newParent) : nullptr;
        if (!oldRoot || oldRoot != newRoot)
            breakContiguousAllocation(this);
    }
    detachKeepAllocation(this); // break decision made above

    if (newParent && !hasComponent<SceneComponent>(newParent))
    {
        Log::warning("Entity: cannot parent '" + oc::string(getName()) + "' under '" + oc::string(newParent->getName()) + 
            "' - the parent has no SceneComponent (add 'Component Scene' to its prefab); the entity is now UNPARENTED");
        return;
    }
    if (newParent && isSelfOrDescendant(newParent, this))
    {
        Log::warning("Entity: cannot parent '" + oc::string(getName()) + "' under its own descendant '" + 
            oc::string(newParent->getName()) + "' (cycle); the entity is now UNPARENTED");
        return;
    }
    parent = newParent;

    if (newParent)
    {
        getComponent<SceneComponent>(newParent)->addChild(oc::move(keepAlive));
        // The arrival was never in an ancestor's suspend walk: clear those latches.
        for (Entity* p = newParent; p; p = p->parent)
            p->setPhysicsSuspended(false);
    }

    // Frozen is a subtree state: the moved subtree adopts its new parent's.
    if (isFrozen() != (newParent && newParent->isFrozen()))
        setFrozen(!isFrozen());
}

Entity* Entity::nearestPrefabInstance()
{
    for (Entity* p = this; p; p = p->parent)
        if (p->isPrefabInstance())
            return p;
    return nullptr;
}

bool Entity::isPrefabLocked() const
{
    for (const Entity* p = this; p; p = p->parent)
        if (p->isPrefabInstance())
            return true;
    return false;
}

const oc::string& Entity::getPrefabName() const
{
    static const oc::string empty;
    return spawnTemplate ? spawnTemplate->prefabName : empty;
}

const oc::string& Entity::getSourceFile() const
{
    static const oc::string empty;
    return spawnTemplate ? spawnTemplate->sourceFile : empty;
}
