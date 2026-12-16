export module Entity:EntityState;

import Core;
import Core.glm;
import Core.Transform;
import RendererVK.fwd;
import Spatial;

export class Entity;
export struct EntityPtr;
export struct EntitySpawnTemplate;
export class World;
export class WorldState;
export class NetworkManager;
export class NetworkManagerState;
export struct AnimatorComponent;
export struct PhysicsComponent;
export struct GameUnitComponent;
export struct GameStructureComponent;
export struct SceneComponent;
export class EngineScriptContext;
export enum EComponentID : uint16;

// EntityUpdateNode::cullPassMask: no RootOnly ancestor covers this entity.
export constexpr uint32 EntityCullPass_Own = UINT32_MAX;

// One entity queued for the parallel update pass: its parent's composed world transform.
export struct EntityUpdateNode
{
    Entity* entity = nullptr;
    Transform parentWorld;
    uint32 cullPassMask = EntityCullPass_Own; // the render pass mask of the RootOnly ancestor covering it
};

export enum EEntityFlags : uint8
{
    EEntityFlag_PrefabInstance = 1 << 0, // root of a locked prefab instance; cleared by "unpack"
    EEntityFlag_Enabled        = 1 << 1, // off = the entity and its whole subtree stop updating (see updateTree)
    EEntityFlag_Frozen         = 1 << 2, // scripts, physics and animator do not tick

    // A tree spawn is one allocator block. See CONTEXT.md, "Contiguous tree allocations".
    EEntityFlag_RootAllocation       = 1 << 3, // first entity of its allocation range
    EEntityFlag_ContiguousAllocation = 1 << 4, // slice still owned by an intact (sub)tree allocation

    // updateSelf latch: the subtree was already pulled from the simulation while disabled. reparentEntity clears it up the new ancestor chain.
    EEntityFlag_PhysicsSuspended     = 1 << 5,

    // Opt-in per-entity ProfileScope in the parallel entity pass. Plain static scenery stays scope-free.
    EEntityFlag_Profiled             = 1 << 6,

    // Global root (root only): visited every frame from World's own list. Still has a spatial entry; children are selected individually.
    EEntityFlag_Global               = 1 << 7,
};

// Entity's state and helpers, without the public API (Entity.ixx). Helpers reach the Entity through self().
export class EntityState
{
public:

    // The LOCAL transform (world for a root): plain data, read and written by everyone.
    glm::vec3 pos;
    float scale = 1.0f;
    glm::quat rot;

protected:

    friend struct EntityPtr; // refCount, destroy
    friend class World;
    friend class WorldState;
    friend class NetworkManager;
    friend class NetworkManagerState;
    friend struct AnimatorComponent;      // setProfiled
    friend struct GameStructureComponent; // setProfiled
    friend struct GameUnitComponent;      // placeSpatialEntry (the far tick's teleport)
    friend struct PhysicsComponent;       // schedTier (buoyancy cadence)
    friend struct SceneComponent;         // spawns its children through the tree overload of create
    friend class EngineScriptContext;     // static_asserts the layout ScriptAPI.h mirrors (offsetof parent)

    EntityState() = default;
    EntityState(const EntityState&) = delete;
    ~EntityState() { assert(refCount == 0); }

    // A template so the cast compiles where Entity is complete. Must be defined here: another partition breaks MSVC's IFC import.
    template<typename E = Entity> E& self() { return static_cast<E&>(*this); }
    template<typename E = Entity> const E& self() const { return static_cast<const E&>(*this); }

    // ---- Spawn and teardown ----

    // The tree overload: carves this entity out of `treeCursor` (the tree's one allocation) under `parent`.
    static EntityPtr create(const EntitySpawnTemplate& tmpl, const Transform& transform, uint8 initialFlags, uint8*& treeCursor, Entity* parent);
    static void destroy(Entity* entity);
    void createComponent(EComponentID id, uint16 componentOffset, const void* info, const Transform& base, uint8*& treeCursor);
    void destroyComponent(EComponentID id, uint16 componentOffset, const void* info);

    // ---- The per-entity visit (World's pass) ----

    // Render pushes go to the batch job's RenderBatch.
    void updateSelf(RenderBatch& renderBatch, float deltaSeconds, const Transform& parentWorld, uint32 cullPassMask, oc::vector<EntityUpdateNode>& outChildren);
    // Teleport contract: re-places the spatial entry for an entity moved outside its visit (a root: pos is world).
    void placeSpatialEntry();
    // RootOnly: rebuilds the template's cached subtree bounds from the live tree (main thread, outside the pass).
    void refreshTreeCullBounds();

    bool isPhysicsSuspended() const { return (flags & EEntityFlag_PhysicsSuspended) != 0; }
    void setPhysicsSuspended(bool on) { flags = on ? uint8(flags | EEntityFlag_PhysicsSuspended) : uint8(flags & ~EEntityFlag_PhysicsSuspended); }
    bool isProfiled() const { return (flags & EEntityFlag_Profiled) != 0; }
    void setProfiled() { flags |= EEntityFlag_Profiled; } // one-way: only ever latched on

    // ---- Tree allocations (see EEntityFlag_RootAllocation / ContiguousAllocation) ----

    static void detachKeepAllocation(Entity* entity); // reparentEntity only: break decision already made by the caller
    // Nearest allocation root reachable through an unbroken contiguous parent chain (self included); null if broken.
    static Entity* findAllocationRoot(Entity* entity);
    // Splits the member's allocation before it departs. No-op for broken members and allocation roots.
    static void breakContiguousAllocation(Entity* member);
    // Same split, entered at the allocation root (Entity::destroy's fallback).
    static void breakContiguousAllocationFromRoot(Entity* root);
    // True if every contiguous member below is owned solely by its parent (refcount 1).
    static bool contiguousTreeSolelyOwned(Entity* entity);
    static void promoteChildSubtrees(Entity* parent, const Entity* skip);

    // ---- The state ----

    Entity* parent = nullptr;
    const EntitySpawnTemplate* spawnTemplate = nullptr;
    SpatialEntry spatialEntry;

    uint16 refCount = 0;
    uint16 typeBits = 0;
    uint8 flags = 0;      // EEntityFlags bitmask
    uint8 updateCost = 0; // MEASURED updateSelf weight in 250ns units (0 = not yet measured)

    uint16 schedTier : 2 = 3;  // SIM LOD tier (0 = near, 1 = mid, 2 = far, 3 = unplaced)
    uint16 schedTick : 14 = 0; // LOD timekeeping

    static constexpr float SchedTickHz = 64.0f;
    static constexpr uint32 SchedTickMask = 0x3FFF;
};
