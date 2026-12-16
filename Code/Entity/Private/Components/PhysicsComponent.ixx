export module Entity:PhysicsComponent;

import :Entity;
import :SceneComponent;
import Core;
import Core.glm;
import Core.Transform;
import File;
import Physics;
import Spatial;

// A rigid body (Physics library). Placed once at spawn from the entity's world transform; moved again only by
// PhysicsWorld::teleportBody. Dynamic bodies write their interpolated pose into the entity's local transform.
// Spawn bakes the entity's world scale into the shape.
export struct PhysicsComponent
{
    static constexpr EComponentID getId() { return EComponentID_Physics; }

    PhysicsBody body;
    SpatialOccluder occluder; // CPU occlusion source; its triangles stay in SpawnInfo::occluders
    // Contact and sensor hook (scripts use "On Physics Event"). A plain pointer: an oc::function would cost 32 bytes per body.
    void (*onContact)(Entity& self, Entity& other, bool begin) = nullptr;
    // Interpolation state (PhysicsComponent.md): the world pose at step `lastStep` (low 16 bits); shownAlpha = unorm16 of the mix.
    glm::vec3 lastPos = glm::vec3(0.0f);
    glm::quat lastRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    uint16 lastStep = 0;
    uint16 shownAlpha = 0;
    float buoyancyVolume = 0.0f; // displaced volume at spawn; 0 = never floats
    // Low 16 bits of the step count at the last buoyancy read (modulo 65536; see PhysicsComponent.md).
    uint16 buoyancyStep = 0;
    // FLAGS: a bit-field write rewrites its whole byte, so spawn bits and run-time bits live in separate bytes.
    //  1. Spawn constants, written by spawn() only; other workers read them (unpark's probe).
    EPhysicsBodyType bodyType : 2 = EPhysicsBodyType::Dynamic;
    bool lockRotation : 1 = false; // writes back only the position; entity.rot stays free for script facing
    uint8 _unused : 5; // keeps the spawn byte at 8 bits: a new spawn bit comes out of this

    //  2. Run-time: written by the entity's job or by main. `suspended` is also read by other workers (unpark's
    //     probe) while the owner rewrites the byte; the rewrite keeps the bit (accepted, as with schedTier).
    bool enabled : 1 = true;    // only spawn() writes it today
    bool suspended : 1 = false; // body removed from the simulation (entity disabled)
    bool buoyant : 1 = false;   // buoyancy gate, written by World::simLodDelta on every visit
    bool poseHeld : 1 = false;  // set by snapPose: the next update() leaves the entity pose as it is
    bool wet : 1 = false;       // in the water at the last buoyancy read; update() disturbs the water while set
	uint8 _unused2 : 3; // ends the run-time byte

    struct SpawnInfo
    {
        EPhysicsBodyType bodyType = EPhysicsBodyType::Dynamic;
        PhysicsShape shape;                    // resolved from the fields below at parse time
        oc::string layer;                     // named collision layer (category), empty = Default
        oc::vector<oc::string> collidesWith; // named layers this body collides with ("All"/"None" allowed), empty = all
        oc::shared_ptr<PhysicsMesh> mesh;     // owns the shared collision BVH that shape.mesh points at
        oc::shared_ptr<const OccluderData> occluders; // Shape Mesh + Static: occlusion-culling occluder triangles
        bool lockRotation = false;             // dynamic body never rotates
        bool enabled = true;
    };

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info);
    void update(Entity& entity, const Transform& parentWorld);

    // THE TELEPORT CONTRACT: call with every teleportBody. The snap writes the world pose into the entity at once, and
    // the next update() leaves it there (the queued teleport lands at the next physics.update).
    void snapPose(Entity& entity, const glm::vec3& pos, const glm::quat& rot);
    void snapPose(Entity& entity, const glm::vec3& pos); // keeps the rotation
    // The position the entity shows (what update() or a snap wrote last).
    static glm::vec3 getShownPosition(const Entity& entity);

    // Removes the body and its occluder while the entity is disabled; the next update() after re-enable resyncs it.
    void suspendBody();
    // SIM LOD dormancy. Both ride the body-command queue. park zeroes velocities, then disables or sleeps the body.
    // unpark zeroes velocities, enables, and lifts a dynamic body within 1 m of another live one by 2 m. No-op while
    // `suspended`. `velocity` is the wake velocity (zero at rest).
    void park(bool disable);
    void unpark(Entity& entity, const glm::vec3& velocity = glm::vec3(0.0f));
    // Buoyancy on the entity pass (workers). `steps` = steps since the last application, scaling the force to a
    // per-sim-second impulse. Reads only; writes ride the body-command queue.
    void applyBuoyancy(uint32 steps);
    // The body as a disturber of the water and the air (Renderer::addDisturber).
    void disturbWater() const;

private:
    void holdPose(const glm::vec3& pos);
};
static_assert(sizeof(PhysicsComponent) <= 64, "PhysicsComponent is inline in every physics entity: keep it in four 16-byte slots");

// Suspends every body in the subtree (the entity is disabled, so updateTree no longer reaches it).
export void suspendPhysicsTree(Entity& entity, SceneComponent* sc);

export const PhysicsComponent::SpawnInfo* getPhysicsSpawnInfo(const Entity* entity);

// The world scale spawn() baked into the collision shape. Walks the parent chain.
export float getPhysicsShapeScale(const Entity* entity);

// Serializes a physics spawn recipe into a "Component Physics" node.
export void writePhysicsSpawnInfo(const PhysicsComponent::SpawnInfo& info, AssetNode& out);
