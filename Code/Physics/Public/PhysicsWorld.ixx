export module Physics:PhysicsWorld;

import Core;
import Core.glm;
import Settings;

import :PhysicsTypes;
import :Body;
import :PhysicsWorldState;
#ifndef _MSC_VER
import Threading; // Linux: InitSeg.h's order as an import (see OC_SEG_PHYSICS below)
#endif

// Globals::physics. box3d behind integer handles; the state is in PhysicsWorldState.ixx.
export class PhysicsWorld final : public PhysicsWorldState
{
public:

    bool initialize();

    // ---- The frame ----

    // Contact/sensor events of the last step, delivered by dispatchContactEvents(). userData is Entity*.
    // Do not store the ContactEvent references: they point into box3d's buffers.
    struct ContactEvent
    {
        void* userDataA = nullptr;
        void* userDataB = nullptr;
        bool begin = false;
        bool sensor = false;
        int64 contactId = 0;  // 0 for sensor events. Valid for getContactPoint() until the next update().
    };

    // Applies queued body commands, then runs the fixed-step accumulator: at most ONE step per call.
    // Contact events are not fired here; see dispatchContactEvents(). Also emits the collider wireframes.
    void update(double deltaSec);
    // Main thread, after update(). No-op unless a step ran since the last dispatch.
    // Contact scripts query the spatial index and renderer state, so call it after those jobs have joined.
    void dispatchContactEvents(const oc::function<void(const ContactEvent&)>& contactCallback);

    // Whether update(deltaSec) takes a step this frame. Main publishes it via JobSystem::setFrameHasPhysicsStep.
    bool willStep(double deltaSec) const;
    // Total steps taken, and the render alpha [0,1] between the last and next step (1 when interpolation is off).
    uint32 getStepCount() const { return m_stepCount; }
    float getInterpolationAlpha() const;
    int getStepHz() const { return Globals::settings.physics.stepHz; } // for code that must pace itself in whole steps
    bool isInitialized() const { return m_initialized; }

    // ---- The body-command queue ----

    // Thread-safe. The only way to move a body. Queued, applied before the step in the next update(); dropped if the body died.
    void teleportBody(const PhysicsBody& body, const glm::vec3& pos, const glm::quat& rot);

    // Thread-safe. Same contract as teleportBody. Every box3d body write can wake the body, so anything
    // that can run on a job must go through here. Commands are listed in PhysicsTypes.ixx.
    using EBodyCommand = EPhysicsBodyCommand;
    void queueBodyCommand(const PhysicsBody& body, EBodyCommand type, const glm::vec3& a, const glm::vec3& b = glm::vec3(0.0f), const glm::vec3& c = glm::vec3(0.0f));
    void queueSetGravity(const glm::vec3& gravity); // world gravity via the same queue (no body)

    // ---- Creation ----

    PhysicsBody createBody(const PhysicsBodyDesc& desc, oc::span<const PhysicsShape> shapes);

    // Shared triangle BVH from positions + triangle indices. Standalone: needs no world, may be built before initialize().
    PhysicsMesh createCollisionMesh(oc::span<const glm::vec3> vertices, oc::span<const uint32> indices);

    // A shapeless static body owned by the world, for anchoring joints to the world.
    PhysicsBody& staticBody() { return m_staticBody; }

    // Anchors and axes are world space. Create joints after the bodies sit at their final placement.
    PhysicsJoint createDistanceJoint(const PhysicsBody& a, const PhysicsBody& b,
        const glm::vec3& anchorA, const glm::vec3& anchorB, float minLength, float maxLength);
    PhysicsJoint createRevoluteJoint(const PhysicsBody& a, const PhysicsBody& b,
        const glm::vec3& pivot, const glm::vec3& axis, float lowerDeg = -FLT_MAX, float upperDeg = FLT_MAX);
    PhysicsJoint createSphericalJoint(const PhysicsBody& a, const PhysicsBody& b,
        const glm::vec3& pivot, float coneAngleDeg = 180.0f);
    PhysicsJoint createWeldJoint(const PhysicsBody& a, const PhysicsBody& b, const glm::vec3& anchor);

    // ---- Queries ----

    struct RayHit
    {
        bool hit = false;
        float fraction = 0.0f;
        glm::vec3 point = glm::vec3(0.0f);
        glm::vec3 normal = glm::vec3(0.0f);
    };
    // ignoreBody skips every shape of that body (a ray between two poses of the same body).
    // staticOnly ignores dynamic bodies. ANY THREAD, while no box3d write runs (the step, body create / destroy, the command
    // drain): read-only queries may run side by side. Debug builds assert the rule (PhysicsQueryScope, Physics CONTEXT.md).
    RayHit castRayClosest(const glm::vec3& origin, const glm::vec3& translation, uint64 maskBits = PhysicsLayers::All,
        const PhysicsBody* ignoreBody = nullptr, bool staticOnly = false) const;
    // True when any shape in maskBits overlaps the axis-aligned box. Same thread rule as castRayClosest.
    bool overlapBoxAny(const glm::vec3& center, const glm::vec3& halfExtents, uint64 maskBits) const;

    // Resolves a ContactEvent::contactId to its first world-space manifold point. False if the contact is stale
    // or has no manifold point. Valid before the next update() only.
    bool getContactPoint(int64 contactId, glm::vec3& outPoint, glm::vec3& outNormal) const;

    // ---- Buoyancy ----

    // Water surface for buoyancy. fn(x, z) returns the water Y at that column, or -FLT_MAX for none.
    // fn runs on worker threads: it must be a const read. active is a cheap global gate; empty = always active.
    // The world applies no buoyancy itself; PhysicsComponent does, on the entity pass.
    using WaterSurfaceFn = oc::function<float(float x, float z)>;
    using WaterActiveFn = oc::function<bool()>;
    void setWaterSurface(WaterSurfaceFn fn, WaterActiveFn active = {})
    {
        m_waterSurface = oc::move(fn);
        m_waterActive = oc::move(active);
    }
    // Thread-safe reads for buoyancy. The sampler reads a CPU tile that only main refreshes.
    bool isWaterActive() const { return m_waterSurface && (!m_waterActive || m_waterActive()); }
    float sampleWaterHeight(float x, float z) const { return m_waterSurface(x, z); } // isWaterActive first
    float getWaterDensity() const { return Globals::settings.physics.waterDensity; }
    float getWaterLinearDrag() const { return Globals::settings.physics.waterLinearDrag; }
    const glm::vec3& getGravity() const { return Globals::settings.physics.gravity; }

    // ---- Debug draw ----

    // Collider wireframes. update() emits into the line sink while "Physics/Debug/Draw colliders" is on.
    // Set once by the App. Drawing is bounded to "Range" around the view position. Colour is RGBA8, R in the low byte.
    using DebugLineFn = oc::function<void(const glm::vec3& a, const glm::vec3& b, uint32 colorRGBA)>;
    using DebugViewPosFn = oc::function<glm::vec3()>;
    void setDebugDrawCallback(DebugLineFn line, DebugViewPosFn viewPos)
    {
        m_debugLine = oc::move(line);
        m_debugViewPos = oc::move(viewPos);
    }
};

// OC_SEG_PHYSICS: ~PhysicsWorld (b3DestroyWorld) fans teardown tasks onto the job system, so it must destruct
// BEFORE ~JobSystem (XCU5) and AFTER ~World (XCU8), whose entities free their bodies into this world.
OC_INIT_SEG(OC_SEG_PHYSICS)
export namespace Globals
{
    PhysicsWorld physics;
}

// ---- Inline bodies ----

inline bool PhysicsWorld::willStep(double deltaSec) const
{
    const PhysicsSettings& settings = Globals::settings.physics;
    return m_initialized && !settings.paused && m_accumulator + float(deltaSec) * settings.timeScale >= 1.0f / float(settings.stepHz);
}
