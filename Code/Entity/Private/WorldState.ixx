export module Entity:WorldState;

import Core;
import Core.glm;
import Core.Transform;
import Core.Camera;
import Core.Rect;

import RendererVK;
import Animation;
import Physics;
import Audio;
import :EntityState;
import :Entity;
import :Component;
import :CollisionCache;

import File;
import Spatial;
import Threading;
import Settings;
import :AnimationDescription;

export class World;
export class NetworkManager;

// Per-worker scratch for one batch: the children it emitted, sliced into new batch jobs before the batch returns.
export struct EntityUpdateStaging
{
    oc::vector<EntityUpdateNode> children;
    uint32 simLodCount[4] = {}; // entities classified per SIM LOD tier this pass (summed after the join)
};

// World's state and helpers, without the public API (World.ixx). Helpers reach the API through self().
export class WorldState
{
protected:

    friend class NetworkManager; // reads isHeadless

    template<typename W = World> W& self() { return static_cast<W&>(*this); }
    template<typename W = World> const W& self() const { return static_cast<const W&>(*this); }

    // Outside the SIM LOD: a Global root, or an entity no spatial query can find. Full rate, never throttled.
    static bool alwaysVisited(const Entity& entity) { return entity.isGlobal() || !entity.getSpatialEntry().isValid(); }
    bool isHeadless() const { return m_headless; }

    // ---- Templates and caches ----

    void reloadPrefabs();
    void invalidatePrefab(const oc::string& name);
    ObjectContainer* loadContainer(const ObjectContainerDesc& desc, bool captureCollisionSource);
    // Clip library for an animator, retargeted to `skel`. Cached by skeleton + animator name.
    const AnimationSet* getOrBuildClipSet(const Skeleton* skel, const AnimatorDesc& desc);
    // Keys of a global clip: its .clip file, else its .anm entry. Cached; null = not found.
    const ClipAsset* getOrLoadClipAsset(const oc::string& name);
    // Replaces a saved clip and rebuilds it in every built set IN PLACE: AnimationClip addresses stay valid.
    void reloadClipAsset(const oc::string& name, ClipAsset&& asset);
    oc::shared_ptr<const EntitySpawnTemplate> getOrBuildPrefabTemplate(const oc::string& name);
    oc::shared_ptr<const EntitySpawnTemplate> cacheTemplate(const oc::string& name, const oc::string& sourceFile, const AssetNode& node);
    oc::shared_ptr<const EntitySpawnTemplate> buildInlineTemplate(const AssetNode& node);
    oc::shared_ptr<const EntitySpawnTemplate> buildFileTemplate(const oc::string& path);
    void buildTemplate(const AssetNode& node, EntitySpawnTemplate& tmpl);
    // outSources (optional): each child's source node, parallel to the info's children.
    oc::shared_ptr<SceneComponent::SpawnInfo> buildSceneSpawnInfo(const AssetNode& sceneNode, oc::vector<const AssetNode*>* outSources = nullptr);
    // `Static true` (StaticBake.cpp): own (may be null) and every foldable child subtree as one mesh. Marks the folded children baked.
    // Null = nothing to bake, or the own Render cannot be baked (warned).
    oc::shared_ptr<StaticBake> buildStaticBake(const oc::string& ownerName, const RenderComponent::SpawnInfo* own,
        SceneComponent::SpawnInfo* scene, oc::span<const AssetNode* const> childSources);
    oc::shared_ptr<SceneAnimatorComponent::SpawnInfo> buildSceneAnimatorSpawnInfo(const AssetNode& node, const oc::string& ownerName);
    oc::shared_ptr<HumanoidAnimatorComponent::SpawnInfo> buildHumanoidAnimatorSpawnInfo(const AssetNode& node, const oc::string& ownerName); // null = the setup does not fit
    void appendSceneAnimBones(const AssetNode& node, int32 parent, BoneModelRig& rig, const oc::string& ownerName);
    // One buffer per sound path. A failed load is cached as invalid, so it is not retried.
    oc::shared_ptr<AudioBuffer> getOrLoadAudioBuffer(const oc::string& path);
    // Ensures a collision snapshot exists for the container; re-imports once if it was loaded before physics asked.
    bool ensureCollisionSource(const oc::string& containerName);
    void handleEntityChange(EntityChange& change, const Camera& camera, const Rect& viewportRect);
    void respawnPrefabInstances(const oc::string& name); // every live instance of the prefab, from its rebuilt template

    oc::unordered_map<oc::string, oc::unique_ptr<ObjectContainer>> m_containers;
    CollisionCache m_collision;
    struct ClipSetEntry
    {
        oc::unique_ptr<AnimationSet> set;
        const Skeleton* skeleton = nullptr;
        oc::vector<oc::pair<uint32, oc::string>> sources; // clip index in the set -> the global clip name it was built from
    };
    oc::unordered_map<oc::string, ClipSetEntry> m_clipSets; // key: skeleton ptr + animator name
    oc::unordered_map<oc::string, oc::shared_ptr<const ClipAsset>> m_clipAssets; // global clip name -> its keys (null: tried, not found)
    oc::unordered_map<oc::string, oc::shared_ptr<AudioBuffer>> m_audioBuffers; // key: sound file path
    oc::unordered_map<oc::string, oc::shared_ptr<EntitySpawnTemplate>> m_templates; // prefab templates, keyed by name
    oc::vector<oc::shared_ptr<EntitySpawnTemplate>> m_retiredTemplates; // superseded by reloadPrefabs, kept alive for live entities
    oc::unordered_set<oc::string> m_buildingTemplates; // prefab names currently being built (cycle guard)
    oc::shared_ptr<EntitySpawnTemplate> m_emptyTemplate; // blank Scene-only template for editable (non-prefab) entities
    uint32 m_templateGeneration = 1; // bumped by reloadPrefabs / invalidatePrefab: cached resolveAssetTemplate results re-resolve
    oc::vector<oc::shared_ptr<const EntitySpawnTemplate>> m_editorTemplates; // ad-hoc templates kept alive via keepTemplateAlive()
    oc::vector<EntityPtr> m_rootEntities;
    bool m_headless = false;

    // ---- The parallel update pass ----

    void updateBatchJob(const EntityUpdateNode* nodes, uint32 count); // nodes: arena or spill, pointer-stable for the pass
    // inlineNodes: the first batch is returned for the caller to run inline. Null = submit every batch.
    bool submitEntityBatches(const EntityUpdateNode* nodes, uint32 count, const EntityUpdateNode** inlineNodes = nullptr, uint32* inlineCount = nullptr);
    // Root sources go to workers in slices of rootSliceSize.
    static constexpr uint32 rootSliceSize = 256;
    void submitRootSlices(const EntityUpdateNode* nodes, uint32 count);
    void submitVisibleRootSlices();

    // ---- SIM LOD ----

    // SIM LOD decision for one node. Returns the delta for updateSelf: full frame delta, a throttled entity's catch-up,
    // 0 (visited, no sim step) or < 0 = DORMANT (skip the subtree).
    float simLodDelta(Entity& entity);
    // Tiers from the entity's spatial stamps, else direct distance; then dormant / wake transitions and tick cadence.
    struct SimLodTiers
    {
        uint8 dist;  // 0..2 by the tier balls, 3 = beyond the outer radius (dormant)
        uint8 tick;  // dist floored by "Visible max tier" for an in-view entity
    };
    SimLodTiers simLodTiers(const Entity& entity) const; // simLodDistanceTier is the fallback while no stamp exists
    void simLodTransition(Entity& entity, uint8 tier);
    float simLodCadence(Entity& entity, uint8 tier);
    // The selection is a post-update job every "Selection interval" passes: one traversal per sphere stamps tiers and records roots.
    // Root dedupe uses an atomic UpdateRoot stamp. The result carries each root's spatial handle, checked at use.
    struct SelectSphere
    {
        glm::dvec3 center;
        float queryRadius;
        float tierRadius[3];
    };
    struct SelectResult
    {
        oc::vector<EntityUpdateNode> nodes;      // the roots, ready to submit (deduped by the UpdateRoot stamp, Global roots skipped)
        oc::vector<SpatialHandle> rootHandles;   // aligned with nodes
        oc::vector<SelectSphere> spheres;        // the job's inputs, built at kick from the focus + zones
        oc::vector<oc::vector<Entity*>> roots;   // owner-sliced per traversal chunk of the current sphere: the roots it won
        bool valid = false; // set by the job, consumed by the next update() (sequenced by the join)
    };
    void computeSelection(SelectResult& out); // the job body (also the first LOD frame's inline fallback)
    // A hit walked up to its root (ancestors stamped); the root is recorded once per generation of `rootPass`.
    void selectUpdateRoot(Entity* hit, ESpatialPass rootPass, oc::vector<Entity*>& roots);
    void buildSelectSpheres(oc::vector<SelectSphere>& out) const; // focus + zones -> the job's inputs (at kick)
    // The SIM LOD's per-entity clock value for THIS pass (Entity::schedTick units: 1/64 s, 14 bits).
    uint32 schedTickNow() const { return uint32(m_simTimeAccum * EntityState::SchedTickHz) & EntityState::SchedTickMask; }

    SelectResult m_selectResult;
    JobCounter m_selectCounter;      // the in-flight selection job (submitted at the end of update, see joinSelection)
    uint64 m_selectKickFrame = 0;    // the pass that kicked the in-flight / last job (0 = never)
    float m_selectKickTime = 0.0f;   // sim time (m_simTimeAccum) at that kick: the interval clock
    // Roots not yet found by a selection job: visited unconditionally until one finds them.
    struct PendingRoot
    {
        Entity* entity;
        uint64 frame;
    };

    uint64 m_updateFrame = 0; // salts the per-entity random re-measure
    oc::vector<EntityUpdateNode> m_updateLevel; // root gather scratch (LOD: the global + pending roots only)
    struct VisibleRootSlice // owner-sliced scratch of one visible-slice job: its handles walked to roots
    {
        oc::vector<Entity*> roots;
        oc::vector<EntityUpdateNode> nodes;
    };
    oc::vector<VisibleRootSlice> m_visibleRootSlices; // sized on main before the slice jobs go out
    // Frame arena for batch nodes: atomic bump, never rolled back. A claim past the end spills into its own block.
    oc::vector<EntityUpdateNode> m_updateArena;
    oc::atomic<uint32> m_updateArenaCursor = 0;
    oc::atomic<uint32> m_updateArenaOverflow = 0;
    oc::vector<oc::unique_ptr<EntityUpdateNode[]>> m_updateArenaSpill;
    std::mutex m_updateArenaSpillMutex;
    Renderer* m_updateRenderer = nullptr; // pass-scoped: shrinks every batch job's capture to 16 bytes
    float m_updateDelta = 0.0f;
    uint32 m_updateBudget = 1;            // cost units per batch (~25us), computed once per pass
    uint64 m_batchTimeUs = 200;           // Target time in us per entity batch update
    JobCounter m_updateCounter;           // every batch job in the pass, incl. ones batches spawn
    PerWorker<EntityUpdateStaging> m_updateStaging;
    JobCost m_updateCost{ 2000 };
    const SimLodConfig& m_simLod = Globals::settings.world.simLod;
    static constexpr uint32 MaxSimLodFocusSlots = 16; // World::MaxSimLodFocus
    static constexpr uint32 MaxSimLodZoneSlots = 64;  // World::MaxSimLodZones
    glm::dvec3 m_simLodFocus[MaxSimLodFocusSlots]; // dvec3: the index API's type (query centers, tier stamps)
    uint32 m_simLodFocusCount = 0;
    glm::dvec4 m_simLodZone[MaxSimLodZoneSlots];  // xyz center, w radius
    uint32 m_simLodZoneCount = 0;
    uint16 m_simLodFollowMask = 0; // per pass: sim kinds that follow the LOD
    uint16 m_simLodPinMask = 0;    // per pass: sim kinds that pin their entity to full rate
    bool m_simLodActive = false;   // per pass: selection by spatial query + stamps (else every root, every child)
    float m_simTimeAccum = 0.0f;
    oc::vector<Entity*> m_globalRoots;  // EEntityFlag_Global roots: always visited
    oc::vector<PendingRoot> m_pendingRoots; // see PendingRoot
    int (&m_simLodStats)[4] = Globals::settings.world.simLodStats; // last pass's per-tier entity counts (live readout tweaks)
    JobCost m_spawnBatchCost{ 20000 }; // spawnBatch auto-grain seed (~20us/entity until measured)
    JobCost m_destroyBatchCost{ 10000 }; // releaseBatch auto-grain seed
    oc::function<void(const Entity*)> m_onRootEntityRemoved;
};
