export module Entity:World;

import Core;
import Core.glm;
import Core.Transform;
import Core.Camera;
import Core.Rect;

import RendererVK;
import Physics;
import File;
import :Entity;
import :Component;
import :WorldState;
#ifndef _MSC_VER
// Linux: direct imports keep InitSeg.h's teardown order (~World runs before the globals it releases into).
import :ScriptEventManager;
import :NetworkManager;
import :Allocator;
import :EntityNames;
import :AssetRegistry;
import :ScriptContext;
import Spatial;
import Particle;
import Force;
import Audio;
import Threading;
#endif

// The world (Globals::world): root entities, spawning and the per-frame parallel update pass with its SIM LOD (Entity/CONTEXT.md, SimLod.md).
export class World final : public WorldState
{
public:

    // ---- Lifetime and the frame ----

    bool initialize();
    void update(Renderer& renderer, float deltaSeconds);
    ~World(); // drains scriptEvents' undrained change queue first
    // Fire-and-forget from the end of update(). Call before the next frame's spatial kick (the commit would mutate the index under a running query).
    void joinSelection();
    // Headless server: call BEFORE any spawn. Templates then drop renderer-touching and Audio components.
    void setHeadless(bool headless) { m_headless = headless; }

    // ---- SIM LOD ----

    // Focus points, set every frame BEFORE update(). No focus = no LOD (everything ticks at full rate).
    static constexpr uint32 MaxSimLodFocus = MaxSimLodFocusSlots;
    void setSimLodFocus(const glm::vec3* points, uint32 count);
    // Zones: spheres (xyz centre, w radius) that stamp tiers 1 and 2 only. Same timing as the focus; kept until set again.
    static constexpr uint32 MaxSimLodZones = MaxSimLodZoneSlots;
    void setSimLodZones(const glm::vec4* spheres, uint32 count);
    bool simLodActive() const { return m_simLodActive; } // false: everything was visited
    // The tier by direct distance to the focus points / zones (3 = none).
    int simLodDistanceTier(const glm::vec3& pos) const;
    // Whether a child of a visited parent is part of this frame's pass. True when the LOD is inactive. An unselected entity is not
    // visited: its owner updates it directly (a client's snapshot, the game's far tick).
    bool simLodSelected(const Entity& entity) const;

    // ---- Spawning ----

    EntityPtr spawn(const oc::string& name, const Transform& base);
    EntityPtr spawnAssetFile(const oc::string& path, const Transform& base, bool overrideDefaultTransform = true);
    // spawnAssetFile split in two, for a caller that spawns the same file every frame. templateGeneration() changes when prefabs reload:
    // re-resolve when it does.
    oc::shared_ptr<const EntitySpawnTemplate> resolveAssetTemplate(const oc::string& path);
    EntityPtr spawnTemplate(const EntitySpawnTemplate& tmpl, const Transform& base, bool overrideDefaultTransform = true);
    uint32 templateGeneration() const { return m_templateGeneration; }
    // NO components: it cannot hold children. A grouping root needs a prefab with `Component Scene`.
    EntityPtr createEmptyEntity(const oc::string& name);
    void keepTemplateAlive(oc::shared_ptr<const EntitySpawnTemplate> tmpl) { m_editorTemplates.push_back(oc::move(tmpl)); }

    // Batch spawn: Entity::create fanned out over the job system. Main thread, where spawning is legal. Results are index-aligned with the
    // requests (unknown prefab = null). addRoots attaches the roots serially after the join.
    struct SpawnRequest
    {
        // A plain name resolves like spawn(); a name with an extension like spawnAssetFile (overrideDefaultTransform = true).
        oc::string name;
        Transform transform;
    };
    oc::vector<EntityPtr> spawnBatch(oc::span<const SpawnRequest> requests, bool addRoots = true);
    // Batch destroy. A handle that is not the entity's last reference only decrements: drop the other owners (root list, rosters) first, on main.
    void releaseBatch(oc::vector<EntityPtr>&& entities);

    // ---- The roots ----

    // Queued for one unconditional visit. A Global root, or one without a spatial entry, joins the always-visited list.
    void addRootEntity(EntityPtr entity);
    // Drops the World's ownership of a root. Notifies m_onRootEntityRemoved FIRST, while the entity is alive. The callback must not call removeRootEntity.
    void removeRootEntity(const Entity* entity);
    const oc::vector<EntityPtr>& rootEntities() const { return m_rootEntities; }
    // Drops every root at once (no notifications: the teardowns reset their holders first), as one parallel release.
    void clearRootEntities();

    // ---- Entity changes and editor hooks ----

    // Applies a drained queue. The Delete handles are released as one parallel batch afterwards.
    void handleEntityChanges(oc::vector<EntityChange>&& changes, const Camera& camera, const Rect& viewportRect);
    void setOnRootEntityRemoved(oc::function<void(const Entity*)> callback) { m_onRootEntityRemoved = oc::move(callback); }

    // ---- Assets (the Entity Editor builds its templates from these) ----

    // captureCollisionSource keeps a CPU snapshot of the scene geometry for physics.
    ObjectContainer* getOrLoadContainer(const oc::string& name, bool captureCollisionSource = false);
    // Lookup only, never imports: safe from the off-main UI pass.
    ObjectContainer* findLoadedContainer(const oc::string& name);
    oc::shared_ptr<RenderComponent::SpawnInfo> buildRenderSpawnInfo(const AssetNode& renderNode, const oc::string& ownerName, bool captureCollisionSource = false);
    oc::shared_ptr<AnimatorComponent::SpawnInfo> buildAnimatorSpawnInfo(const AssetNode& animatorNode, const oc::string& siblingContainerName, const oc::string& ownerName);
    oc::shared_ptr<PhysicsComponent::SpawnInfo> buildPhysicsSpawnInfo(const AssetNode& physicsNode, const oc::string& containerName, const oc::string& nodePath, const oc::string& ownerName);
    oc::shared_ptr<AudioComponent::SpawnInfo> buildAudioSpawnInfo(const AssetNode& audioNode, const oc::string& ownerName);
    // A template from a parsed `Prefab` declaration, bypassing the prefab cache. Spawns nothing. Main thread (it can import containers).
    oc::shared_ptr<const EntitySpawnTemplate> buildDetachedTemplate(const AssetNode& declaration);

    // ---- Physics contacts ----

    // The contact callback (main, after the spatial and begin-frame joins).
    void handleContactEvent(const PhysicsWorld::ContactEvent& evt);
};

export namespace Globals
{
// ~World destroys the root entities first, then the caches (see InitSeg.h). Members destruct in reverse declaration order.
OC_INIT_SEG(OC_SEG_WORLD)
    World world;
}

// ---- Inline bodies ----

inline void World::addRootEntity(EntityPtr entity)
{
    if (!entity)
        return;
    Entity* e = entity.get();
    m_rootEntities.push_back(oc::move(entity));
    if (alwaysVisited(*e))
        m_globalRoots.push_back(e);
    else
        m_pendingRoots.push_back({ e, m_updateFrame });
}

inline void World::removeRootEntity(const Entity* entity)
{
    if (m_onRootEntityRemoved)
        m_onRootEntityRemoved(entity);
    oc::erase_if(m_rootEntities, [entity](const EntityPtr& e) { return e.get() == entity; });
    oc::erase_if(m_pendingRoots, [entity](const PendingRoot& p) { return p.entity == entity; });
    oc::erase_if(m_globalRoots, [entity](const Entity* e) { return e == entity; });
}

inline void World::clearRootEntities()
{
    oc::vector<EntityPtr> roots = oc::move(m_rootEntities);
    m_rootEntities.clear();
    m_pendingRoots.clear();
    m_globalRoots.clear();
    releaseBatch(oc::move(roots));
}

inline void World::handleEntityChanges(oc::vector<EntityChange>&& changes, const Camera& camera, const Rect& viewportRect)
{
    if (changes.empty())
        return;
    ProfileScope profileScope("World EntityChanges", EProfileCategory::Entity);
    for (EntityChange& change : changes)
        handleEntityChange(change, camera, viewportRect);
    // Deletes run as one parallel batch: their queue handles are usually the last references.
    oc::vector<EntityPtr> deletes;
    for (EntityChange& change : changes)
        if (auto* del = oc::get_if<EntityChange::Delete>(&change.type); del && del->entity)
            deletes.push_back(oc::move(del->entity));
    releaseBatch(oc::move(deletes));
}

inline void World::handleContactEvent(const PhysicsWorld::ContactEvent& evt)
{
    Entity* a = static_cast<Entity*>(evt.userDataA);
    Entity* b = static_cast<Entity*>(evt.userDataB);
    // A body with no entity (terrain collider, tree, rock) gives a null `other`: only the projectile takes that.
    auto fire = [&](Entity* target, Entity* other)
    {
        if (!target)
            return;
        if (PhysicsComponent* pc = getComponent<PhysicsComponent>(target); other && pc && pc->onContact)
            pc->onContact(*target, *other, evt.begin);
        if (GameProjectileComponent* proj = getComponent<GameProjectileComponent>(target))
            proj->onContact(*target, other, evt.begin);
        if (ScriptComponent* sc = other ? getComponent<ScriptComponent>(target) : nullptr)
            sc->firePhysicsEvent(*target, other, evt.begin, evt.sensor, evt.contactId);
    };
    fire(a, b);
    fire(b, a);
}
