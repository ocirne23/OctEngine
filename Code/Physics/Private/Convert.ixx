module;

#include <box3d/box3d.h>

export module Physics:Convert;

import Core;
import Core.glm;

// box3d ABI assumptions the handle bit-casts below rely on.
static_assert(sizeof(b3BodyId) == sizeof(uint64));
static_assert(sizeof(b3JointId) == sizeof(uint64));
static_assert(sizeof(b3WorldId) == sizeof(uint32));
static_assert(sizeof(b3Vec3) == sizeof(glm::vec3));

export b3Vec3 toB3(const glm::vec3& v) { return b3Vec3{ v.x, v.y, v.z }; }
export b3Quat toB3(const glm::quat& q) { return b3Quat{ { q.x, q.y, q.z }, q.w }; }
export glm::vec3 toGlm(const b3Vec3& v) { return glm::vec3(v.x, v.y, v.z); }
export glm::quat toGlm(const b3Quat& q) { return glm::quat(q.s, q.v.x, q.v.y, q.v.z); }

export b3BodyId toBodyId(uint64 handle) { return oc::bitCast<b3BodyId>(handle); }

// box3d body create/destroy mutate shared world arrays, so spawn and despawn jobs serialize on this one mutex
// (PhysicsWorld::createBody, PhysicsBody::destroy). Namespace scope: /Zc:threadSafeInit- (see CLAUDE.md).
std::mutex g_bodyLifecycleMutex;

// THE QUERY TRIPWIRE (debug only). A box3d query (castRayClosest, overlapBoxAny) only reads the broadphase, so it may run on
// any thread - but never beside a box3d WRITE. Each query counts itself in flight; the step, body create / destroy, a teleport
// and the command drain assert that none is. Release builds count nothing.
oc::atomic<int> g_queriesInFlight{ 0 };
export struct PhysicsQueryScope
{
#ifndef NDEBUG
    PhysicsQueryScope() { g_queriesInFlight.fetch_add(1, oc::memory_order_relaxed); }
    ~PhysicsQueryScope() { g_queriesInFlight.fetch_sub(1, oc::memory_order_relaxed); }
#endif
};
export inline void assertNoPhysicsQueries()
{
    assert(g_queriesInFlight.load(oc::memory_order_relaxed) == 0 && "a box3d write beside a query in flight (Physics CONTEXT.md)");
}

// world0 is dropped: it is always this process's one physics world, re-supplied in getContactPoint.
// Valid until the next world step recycles the contact.
export int64 packContactId(b3ContactId id)
{
    return (int64)(((uint64)(uint32)id.index1 << 32) | (uint64)id.generation);
}
