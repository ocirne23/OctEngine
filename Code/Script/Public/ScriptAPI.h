#pragma once

// ABI shared between the engine host and runtime-compiled script DLLs. Only ABI-compatible types cross: no STL, no engine types.

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <cstdarg>
#include <cstddef> // offsetof

#include "ScriptCtxMacros.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(SCRIPT_BUILD) || defined(SCRIPT_STATIC_BUILD)
struct Entity
{
    glm::vec3 pos;    // local position
    float     scale;
    glm::quat rot;
    Entity*   parent; // null for a root entity
};
typedef struct Entity OcEntity;

// Opaque component handles, never dereferenced by script code: passed to the ctx->component*() thunks as void*.
class PhysicsComponent;
class AudioComponent;
class ForceComponent;
class SceneComponent;
class LightComponent;
class AnimatorComponent;
#else
// Host side: an opaque stand-in. A global `class Entity` here would clash with the Entity module (MSVC C7756).
struct OcEntity;
#endif

// Handle to an engine-owned dynamic array (the DSL's `T[]`), a POD id that lives in ScriptData. 0 = no array yet.
// Generation-tagged: a stale value degrades to a no-op or default, never touches memory.
typedef unsigned int OcArray;

// POD element storage, resolved once per foreach. data is null and count 0 for a stale, empty, non-POD or mismatched array.
// VALID ONLY WHILE THE ARRAY DOES NOT GROW: the DSL refuses push/clear on an array an enclosing foreach reads.
struct OcArraySpan
{
    void* data;
    int   count;
};

// One light, crossed by value (the DSL's `Light`). The host clamps on set. Angles in DEGREES.
struct OcLight
{
    glm::vec3 color;
    float     intensity;
    float     range;        // world units, NOT scaled by the entity
    glm::vec3 offset;       // entity-space position
    glm::vec3 direction;    // entity-space aim axis (Spot/Area/Tube)
    float     coneAngle;    // Spot: cone HALF-angle
    float     edgeSoftness; // Spot
    float     width;        // Area width / Tube radius
    float     height;       // Area
    float     length;       // Tube
    float     rotation;     // Area: extra roll about the aim axis
    bool      enabled;
};

// Raycast result, by value. The other fields are meaningful only when hit is set.
struct OcRayHit
{
    int       hit;      // 0 = nothing within range; every other field is then meaningless
    glm::vec3 point;    // world-space contact position
    glm::vec3 normal;   // world-space surface normal at `point`
    float     distance; // along the ray from its origin
};

// ---- exposed ScriptData fields ----
// One row per non-Hidden field (offset and type), so the editor can show and set it by name. Arrays never appear.
enum OcScriptFieldType
{
    OC_FIELD_INT = 0,
    OC_FIELD_FLOAT,
    OC_FIELD_BOOL,   // stored as a C++ bool in the block
    OC_FIELD_STRING, // stored as a const char* into ENGINE-interned text (see internString) -- never freed
    OC_FIELD_VEC2,
    OC_FIELD_VEC3,
    OC_FIELD_VEC4,
    OC_FIELD_QUAT,
};

enum OcScriptFieldVisibility
{
    OC_FIELD_PRIVATE = 1, // editor-visible
    OC_FIELD_PUBLIC  = 2, // future: readable from another entity's script
};

struct OcScriptField
{
    const char* name;
    int         type;       // OcScriptFieldType
    int         offset;     // byte offset into the ScriptData block
    int         visibility; // OcScriptFieldVisibility
};

#pragma warning(push)
#pragma warning(disable: 4190) // has C-linkage specified, but returns 'glm::vec<3,float,glm::packed_highp>' which is incompatible with..

#define SCRIPT_CTX_FUNCS(X) \
    X(int,         isKeyDown,              (const char*, keyName)) /* e.g. "Space", "A", "Left Shift" */ \
    X(void,        spawnPointLight,        (glm::vec3, position), (float, range), (glm::vec3, color), (float, intensity)) \
    X(void,        setSun,                 (glm::vec3, direction), (glm::vec3, color), (float, intensity)) \
    X(OcEntity*,     spawnEntity,            (const char*, assetPath), (glm::vec3, position)) \
    X(void,        destroyEntity,          (OcEntity*,entity)) /* queues the entity (e.g. self) for removal */ \
    /* ---- entity reads ---- */ \
    X(const char*, entityGetName,          (OcEntity*,entity)) \
    X(int,         entityGetEnabled,       (OcEntity*,entity)) \
    X(int,         entityGetChildCount,    (OcEntity*,entity)) /* child hierarchy goes through the SceneComponent handle */ \
    X(float,       entityGetBoundsRadius,  (OcEntity*,entity)) /* world-space render bounds radius (0 if no mesh) */ \
    /* ---- entity writes ---- */ \
    X(void,        entitySetEnabled,       (OcEntity*,entity), (int, enabled)) \
    X(void,        entitySetAnimFloat,     (OcEntity*,entity), (const char*, param), (float, value)) \
    X(void,        entitySetAnimBool,      (OcEntity*,entity), (const char*, param), (int, value)) \
    X(void,        entitySetAnimTrigger,   (OcEntity*,entity), (const char*, param)) \
    /* ---- physics (global) ---- */ \
    X(void,        physicsSetGravity,      (glm::vec3, gravity)) \
    X(int,         physicsRayCast,         (glm::vec3, origin), (glm::vec3, translation), (glm::vec3*, outPoint), (glm::vec3*, outNormal), (float*, outFraction)) /* ray = origin + translation, 1 on hit */ \
    X(float,       physicsRayCastDistance, (glm::vec3, origin), (glm::vec3, dir), (float, maxDist)) /* dir need not be normalized; maxDist on a miss */ \
    /* ---- events ---- */ \
    X(void,        sendEvent,              (const char*, eventName)) \
    X(void,        sendEventToEntity,      (OcEntity*,entity), (const char*, eventName)) \
    /* ---- physics contact queries ---- */ \
    X(int,         physicsContactGetPoint, (long long, contactId), (glm::vec3*, outPoint), (glm::vec3*, outNormal)) \
    /* ---- spatial queries ---- */ \
    X(int,         spatialQueryRadius,     (glm::vec3, position), (float, radius), (OcEntity**, outEntities), (int, maxOut)) \
    X(OcEntity*,     spatialGetNearestEntity,(glm::vec3, position), (float, maxRadius), (OcEntity*,exclude)) \
    /* ---- force field ----  */ \
    X(void*,       entityGetForceComponent,(OcEntity*,entity)) \
    X(float,       forceGetOutput,         (void*, forceComponent)) \
    X(float,       forceGetReach,          (void*, forceComponent)) \
    X(float,       forceGetFocus,          (void*, forceComponent)) \
    X(float,       forceGetDistribution,   (void*, forceComponent)) \
    X(float,       forceGetWidth,          (void*, forceComponent)) \
    X(int,         forceGetTeam,           (void*, forceComponent)) \
    X(glm::vec3,   forceGetAppliedForce,   (void*, forceComponent)) \
    X(float,       forceGetPressure,       (void*, forceComponent)) \
    X(glm::vec3,   forceGetLocalDirection, (void*, forceComponent)) \
    X(glm::vec3,   forceGetLocalOffset,    (void*, forceComponent)) \
    X(int,         forceGetCentered,       (void*, forceComponent)) \
    X(void,        forceSetOutput,         (void*, forceComponent), (float, output)) \
    X(void,        forceSetReach,          (void*, forceComponent), (float, reach)) \
    X(void,        forceSetFocus,          (void*, forceComponent), (float, focus)) \
    X(void,        forceSetDistribution,   (void*, forceComponent), (float, distribution)) \
    X(void,        forceSetWidth,          (void*, forceComponent), (float, width)) \
    X(void,        forceSetTeam,           (void*, forceComponent), (int, team)) \
    X(void,        forceSetLocalDirection, (void*, forceComponent), (glm::vec3, direction)) \
    X(void,        forceSetLocalOffset,    (void*, forceComponent), (glm::vec3, offset)) \
    X(void,        forceSetCentered,       (void*, forceComponent), (int, centered)) \
    /* ---- scene component ---- */ \
    X(void*,       entityGetSceneComponent,(OcEntity*,entity)) \
    X(int,         sceneGetChildCount,     (void*, sceneComponent)) \
    X(OcEntity*,     sceneFindChild,         (void*, sceneComponent), (const char*, name)) /* direct child by name, null if none match */ \
    X(OcEntity*,     sceneGetChildAt,        (void*, sceneComponent), (int, index)) /* direct child by index, null if out of range */ \
    X(void,        sceneAddChild,          (void*, parentSceneComponent), (OcEntity*,child)) /* no-op on a cycle */ \
    X(void,        sceneRemoveChild,       (void*, parentSceneComponent), (OcEntity*,child)) /* the child becomes a root */ \
    X(void,        sceneRemoveChildAt,     (void*, parentSceneComponent), (int, index)) \
    /* ---- physics component ---- */ \
    X(void*,       entityGetPhysicsComponent,(OcEntity*,entity)) \
    X(int,         physicsIsAwake,         (void*, physicsComponent)) \
    X(glm::vec3,   physicsGetVelocity,     (void*, physicsComponent)) \
    X(void,        physicsSetVelocity,     (void*, physicsComponent), (glm::vec3, velocity)) \
    X(void,        physicsApplyImpulse,    (void*, physicsComponent), (glm::vec3, impulse)) /* world space, at the center of mass, wakes the body */ \
    X(void,        physicsTeleport,        (void*, physicsComponent), (glm::vec3, position), (glm::vec3, eulerDeg)) /* queued; applied before the next physics step */ \
    /* ---- audio component ---- */ \
    X(void*,       entityGetAudioComponent,(OcEntity*,entity)) \
    X(void,        audioTrigger,           (void*, audioComponent), (OcEntity*,entity), (const char*, alias), (int, overrideMask), (glm::vec3, position), (float, volume), (float, pitch)) \
    X(void,        audioStop,              (void*, audioComponent), (const char*, alias)) \
    /* Every DSL string literal goes through this: a literal lives in the DLL's .rdata, unmapped on hot-reload. Interned permanently. */ \
    X(const char*, internString,           (const char*, text)) \
    /* ---- engine-owned dynamic arrays (see OcArray) ---- generic over the element; elemKind is DSLType's value. Entity elements are \
       refcounted EntityPtrs, strings are copied engine-side. Values are copied in and out, never an interior pointer. */ \
    X(void,        arrayPush,              (OcEntity*,owner), (OcArray*, handle), (int, elemKind), (int, elemSize), (const void*, value)) /* creates on *handle == 0 and writes the new id back through `handle` */ \
    X(int,         arrayGet,               (OcArray, handle), (int, index), (int, elemSize), (void*, outValue)) /* Entity/String only: 1 on success, 0 otherwise */ \
    X(void,        arraySet,               (OcArray, handle), (int, index), (int, elemSize), (const void*, value)) /* Entity/String only; no-op when out of range */ \
    X(int,         arrayCount,             (OcArray, handle)) /* 0 for a stale/empty handle */ \
    X(void,        arrayClear,             (OcArray, handle)) \
    /* ---- AnimatorComponent ---- scripts set the state machine's parameters; the graph decides what plays. Null handle = no-op or zero read. */ \
    X(void*,       entityGetAnimatorComponent,(OcEntity*,entity)) \
    X(void,        animatorSetFloat,       (void*, animator), (const char*, name), (float, value)) \
    X(void,        animatorSetBool,        (void*, animator), (const char*, name), (int, value)) \
    X(void,        animatorSetTrigger,     (void*, animator), (const char*, name)) /* consumed by the next transition that tests it */ \
    X(float,       animatorGetFloat,       (void*, animator), (const char*, name)) /* 0 when never set */ \
    X(int,         animatorGetBool,        (void*, animator), (const char*, name)) \
    X(const char*, animatorGetStateName,   (void*, animator)) /* the state currently playing; "" with no graph */ \
    X(float,       animatorGetTimeInState, (void*, animator)) /* seconds since the current state was entered */ \
    X(float,       animatorGetSpeed,       (void*, animator)) /* the resolved playback rate for that state */ \
    X(int,         animatorGetEnabled,     (void*, animator)) \
    X(void,        animatorSetEnabled,     (void*, animator), (int, enabled))     /* ---- randomness ---- ENGINE-side: a generator in the DLL would reset on hot-reload. */     X(float,       randomFloat,            (float, minValue), (float, maxValue))     X(int,         randomInt,              (int, minValue), (int, maxValue)) /* both ends INCLUSIVE */ \
    /* ---- world ---- worldRayCast returns the hit by value (the DSL cannot spell physicsRayCast's out-pointers). */ \
    X(OcRayHit,    worldRayCast,           (glm::vec3, origin), (glm::vec3, direction), (float, maxDistance)) /* direction need not be normalized */ \
    X(glm::vec3,   worldGetSunDirection,   (int, unused)) /* the arity macros have no zero-parameter form; pass 0 */ \
    /* One world-space debug line for this frame (unlit, depth-tested). color is 0xAABBGGRR. */ \
    X(void,        worldDrawLine,          (glm::vec3, from), (glm::vec3, to), (glm::vec3, color)) \
    /* First ROOT entity with this display name, or null. */ \
    X(OcEntity*,     worldFindRootEntity,    (const char*, displayName)) \
    /* ---- radius query ---- worldQueryRadius returns a generation-tagged handle into a thread-local ring of results; 0 is never valid. \
       A stale handle reads as empty. */ \
    X(int,         worldQueryRadius,       (glm::vec3, position), (float, radius)) \
    X(int,         worldQueryCount,        (int, queryHandle)) \
    X(OcEntity*,     worldQueryResultAt,     (int, queryHandle), (int, index)) /* null out of range or stale */ \
    /* ---- physics component (rigid body) ---- a no-op or zero read on a null or invalid body. Angular values are RADIANS here. */ \
    X(glm::vec3,   physicsGetAngularVelocity,(void*, physicsComponent)) \
    X(void,        physicsSetAngularVelocity,(void*, physicsComponent), (glm::vec3, radiansPerSecond)) \
    /* Impulses are instant; forces are cleared every step, so re-apply a continuous push each frame. AtPoint takes a world point. */ \
    X(void,        physicsApplyImpulseAtPoint,(void*, physicsComponent), (glm::vec3, impulse), (glm::vec3, worldPoint)) \
    X(void,        physicsApplyAngularImpulse,(void*, physicsComponent), (glm::vec3, impulse)) \
    X(void,        physicsApplyForce,      (void*, physicsComponent), (glm::vec3, force)) \
    X(void,        physicsApplyForceAtPoint,(void*, physicsComponent), (glm::vec3, force), (glm::vec3, worldPoint)) \
    X(void,        physicsApplyTorque,     (void*, physicsComponent), (glm::vec3, torque)) \
    X(float,       physicsGetMass,         (void*, physicsComponent)) /* 0 for a static/kinematic body */ \
    X(glm::vec3,   physicsGetCenterOfMass, (void*, physicsComponent)) /* world space */ \
    X(glm::vec3,   physicsGetPointVelocity,(void*, physicsComponent), (glm::vec3, worldPoint)) /* includes spin */ \
    X(glm::vec3,   physicsGetPosition,     (void*, physicsComponent)) /* the SIMULATED pose, not the entity's */ \
    X(float,       physicsGetGravityScale, (void*, physicsComponent)) \
    X(void,        physicsSetGravityScale, (void*, physicsComponent), (float, scale)) \
    X(float,       physicsGetLinearDamping,(void*, physicsComponent)) \
    X(void,        physicsSetLinearDamping,(void*, physicsComponent), (float, damping)) \
    X(float,       physicsGetAngularDamping,(void*, physicsComponent)) \
    X(void,        physicsSetAngularDamping,(void*, physicsComponent), (float, damping)) \
    X(void,        physicsSetAwake,        (void*, physicsComponent), (int, awake)) \
    /* ---- particle component ---- the effect follows its entity; a script controls emission and bursts. */ \
    X(void*,       entityGetParticleComponent,(OcEntity*,entity)) \
    X(void,        particleBurst,          (void*, particleComponent)) /* every emitter's Burst count, once */ \
    X(int,         particleGetEmitting,    (void*, particleComponent)) \
    X(void,        particleSetEmitting,    (void*, particleComponent), (int, emitting)) /* continuous rates only; bursts still fire */ \
    /* ---- render component ---- reads, plus the local offset (the node's transform comes from the entity every frame). */ \
    X(void*,       entityGetRenderComponent,(OcEntity*,entity)) \
    X(float,       renderGetBoundsRadius,  (void*, renderComponent)) /* world space; 0 with no mesh */ \
    X(glm::vec3,   renderGetBoundsCenter,  (void*, renderComponent)) /* world space */ \
    X(int,         renderIsVisible,        (void*, renderComponent)) /* as of this frame's spatial pass */ \
    X(int,         renderIsSkinned,        (void*, renderComponent)) \
    X(glm::vec3,   renderGetOffsetPos,     (void*, renderComponent)) \
    X(float,       renderGetOffsetScale,   (void*, renderComponent)) \
    X(glm::quat,   renderGetOffsetRot,     (void*, renderComponent)) \
    X(void,        renderSetOffsetPos,     (void*, renderComponent), (glm::vec3, position)) \
    X(void,        renderSetOffsetScale,   (void*, renderComponent), (float, scale)) \
    X(void,        renderSetOffsetRot,     (void*, renderComponent), (glm::quat, rotation)) \
    /* ---- array iteration ---- arrayResolve hoists the lookup out of a foreach; view calls re-read storage on each access. */ \
    X(void,        arrayRemoveAt,          (OcArray, handle), (int, index)) /* shifts the tail down; no-op when out of range */ \
    /* The element's address, POD arrays only. Null for a stale handle, out of range, or an Entity/String array. Valid until the array grows. */ \
    X(void*,       arrayElem,              (OcArray, handle), (int, index), (int, elemSize)) \
    X(void*,       arrayViewElem,          (void*, view), (int, index), (int, elemSize)) \
    X(OcArraySpan, arraySpan,              (OcArray, handle), (int, elemSize)) /* POD element storage; {null,0} otherwise */ \
    X(void*,       arrayResolve,           (OcArray, handle)) /* null for a stale/empty handle */ \
    X(int,         arrayViewCount,         (void*, view)) \
    X(int,         arrayViewGet,           (void*, view), (int, index), (int, elemSize), (void*, outValue)) /* Entity/String only, as arrayGet */ \
    X(void,        arrayViewSet,           (void*, view), (int, index), (int, elemSize), (const void*, value)) /* Entity/String only */ \
    /* ---- light component ---- lights by index. lightGetAt's return value is the bounds check; lightSetAt clamps and no-ops out of range. */ \
    X(void*,       entityGetLightComponent,(OcEntity*,entity)) \
    X(int,         lightGetCount,          (void*, lightComponent)) \
    X(int,         lightGetAt,             (void*, lightComponent), (int, index), (OcLight*, outLight)) \
    X(void,        lightSetAt,             (void*, lightComponent), (int, index), (const OcLight*, light)) \
    /* ---- network ---- fires the named event locally and across the network; single player: sendEvent. */ \
    X(void,        sendNetworkEvent,       (const char*, eventName)) \
    /* As above, attributed to the firing entity (`self`). */ \
    X(void,        sendNetworkEventFrom,   (OcEntity*,sender), (const char*, eventName)) \
    /* ---- game HUD ---- global overlay (Core.GameHud): 10 hotbar slots, bars and counters keyed by name. Colours are linear RGB 0..1. */ \
    X(void,        hudSetSlot,             (int, slotIndex), (const char*, label), (int, count)) /* assigns the slot; count > 0 draws a stack number */ \
    X(void,        hudSetSlotCount,        (int, slotIndex), (int, count)) /* no-op on an unassigned slot */ \
    X(void,        hudClearSlot,           (int, slotIndex)) \
    X(void,        hudSelectSlot,          (int, slotIndex)) /* clamped to 0..9 */ \
    X(int,         hudGetSelectedSlot,     (int, unused)) /* the arity macros have no zero-parameter form; pass 0 */ \
    X(void,        hudSetHotbarVisible,    (int, visible)) /* off-switch; the hotbar also needs an assigned slot */ \
    X(void,        hudSetBar,              (const char*, name), (float, value), (float, maxValue), (glm::vec3, color)) /* creates or updates; value clamps to 0..maxValue */ \
    X(void,        hudRemoveBar,           (const char*, name)) \
    X(void,        hudSetCounter,          (const char*, name), (float, value), (int, decimals), (glm::vec3, color)) /* decimals 0 = integer display */ \
    X(void,        hudRemoveCounter,       (const char*, name)) \
    X(void,        hudClear,               (int, unused)) /* removes every slot, bar and counter */ \
    /* ---- game components ---- read state, re-tune stats, set or clear a unit's walk target. */ \
    X(void*,       entityGetGameUnitComponent,(OcEntity*,entity)) \
    X(float,       gameUnitGetHealth,      (void*, gameUnit)) \
    X(void,        gameUnitSetHealth,      (void*, gameUnit), (float, health)) \
    X(float,       gameUnitGetHealthMax,   (void*, gameUnit)) \
    X(float,       gameUnitGetEnergy,      (void*, gameUnit)) \
    X(void,        gameUnitSetEnergy,      (void*, gameUnit), (float, energy)) \
    X(float,       gameUnitGetEnergyMax,   (void*, gameUnit)) \
    X(int,         gameUnitGetTeam,        (void*, gameUnit)) \
    X(int,         gameUnitIsCollapsed,    (void*, gameUnit)) \
    X(void,        gameUnitDamage,         (void*, gameUnit), (float, amount)) \
    X(void,        gameUnitSetTarget,      (void*, gameUnit), (glm::vec3, position)) /* LOCKS the walk target until cleared */ \
    X(void,        gameUnitClearTarget,    (void*, gameUnit)) /* back to automatic targeting */ \
    X(glm::vec3,   gameUnitGetTarget,      (void*, gameUnit)) \
    X(int,         gameUnitHasTarget,      (void*, gameUnit)) \
    X(void,        gameUnitSetMoveSpeed,   (void*, gameUnit), (float, speed)) \
    X(float,       gameUnitGetMoveSpeed,   (void*, gameUnit)) \
    X(void*,       entityGetGameStructureComponent,(OcEntity*,entity)) \
    X(float,       gameStructureGetHealth, (void*, gameStructure)) \
    X(void,        gameStructureSetHealth, (void*, gameStructure), (float, health)) \
    X(float,       gameStructureGetHealthMax,(void*, gameStructure)) \
    X(int,         gameStructureGetTeam,   (void*, gameStructure)) \
    X(int,         gameStructureIsBlueprint,(void*, gameStructure)) \
    X(void,        gameStructureDamage,    (void*, gameStructure), (float, amount)) /* respects invulnerable */ \
    X(void*,       entityGetGameProjectileComponent,(OcEntity*,entity)) \
    X(int,         gameProjectileGetTeam,  (void*, gameProjectile)) \
    X(float,       gameProjectileGetAge,   (void*, gameProjectile))

#if defined(SCRIPT_STATIC_BUILD)
// Cooked build: the engine thunks the inline ctx methods forward to (defined extern "C" in ScriptContext.cpp).
extern "C" {
    void thunk_log(const char* message);       // log/logf are outside SCRIPT_CTX_FUNCS (see there); declared by hand
    void thunk_vlogf(const char* fmt, va_list ap);
    unsigned int thunk_networkEventSender(void); // zero-arg, so also outside the table
#define SCRIPT_CTX_DECL(ret, name, ...) ret thunk_##name (SCRIPT_CTX_PARAMS(__VA_ARGS__));
    SCRIPT_CTX_FUNCS(SCRIPT_CTX_DECL)
#undef SCRIPT_CTX_DECL
}
#endif

// Services the host exposes to scripts. The host fills these in; scripts only call them.
typedef struct ScriptContext
{
    // Per-frame data
    float deltaSeconds;
    float elapsedSeconds;
    glm::vec3 cameraPosition;
    glm::vec3 cameraDirection;
    glm::vec3 cameraUp;
    float     cameraFovDeg;
    float     cameraNear;
	float     cameraFar;

#if defined(SCRIPT_STATIC_BUILD)
    // Cooked build: `ctx->foo(x)` is an inline forwarder to `thunk_foo(x)` (the engine thunk), so LTCG inlines it
    void log(const char* message) const { thunk_log(message); }
    void logf(const char* fmt, ...) const { va_list ap; va_start(ap, fmt); thunk_vlogf(fmt, ap); va_end(ap); }
#define SCRIPT_CTX_METHOD(ret, name, ...) ret name (SCRIPT_CTX_PARAMS(__VA_ARGS__)) const { return thunk_##name (SCRIPT_CTX_ARGS(__VA_ARGS__)); }
    SCRIPT_CTX_FUNCS(SCRIPT_CTX_METHOD)
#undef SCRIPT_CTX_METHOD
    unsigned int networkEventSender() const { return thunk_networkEventSender(); }
#else
    void  (* const log)(const char* message);
    void  (* const logf)(const char* message, ...);
    // The rest of the const function-pointer table, generated from SCRIPT_CTX_FUNCS (docs live there).
#define SCRIPT_CTX_PTR(ret, name, ...) ret (* const name) (SCRIPT_CTX_PARAMS(__VA_ARGS__));
    SCRIPT_CTX_FUNCS(SCRIPT_CTX_PTR)
#undef SCRIPT_CTX_PTR
    // Zero-arg, so outside the table. APPENDED: cached DLLs keep their offsets. 0 = server or local; server-stamped, cannot be forged.
    unsigned int (* const networkEventSender)(void);
    // No member functions: EngineScriptContext (Entity) fills this aggregate and owns the per-frame update.
#endif // SCRIPT_STATIC_BUILD (inline forwarders) vs. the pointer table
} ScriptContext;

#pragma warning(pop)

typedef void (*ScriptOnSpawnFn)(const ScriptContext*, OcEntity* self, void* scriptData);
typedef void (*ScriptOnDestroyFn)(const ScriptContext*, OcEntity* self, void* scriptData);
typedef void (*ScriptUpdateFn)(const ScriptContext*, OcEntity* self, float deltaSeconds, void* scriptData);
typedef void (*ScriptOnEventFn)(const ScriptContext*, OcEntity* self, int eventIdx, void* scriptData);
typedef int          (*ScriptEventCountFn)(void);
typedef const char*  (*ScriptEventNameFn)(int eventIdx);
typedef void         (*ScriptOnPhysicsEventFn)(const ScriptContext*, OcEntity* self, OcEntity* other, int begin, int sensor, long long contactId, void* scriptData);
typedef unsigned int (*ScriptDataSizeFn)(void);

// Optional export: the required components (an EComponentID bitmask, plain uint32 here). One 8-byte pointer slot per set bit
// sits at the FRONT of ScriptData, in ascending bit order, filled before OnSpawn. Absent or 0 = none.
typedef unsigned int (*ScriptRequiredComponentsFn)(void);

// Optional export: a hash of ScriptData's layout (field types and names, in order). The host keeps the block across a
// hot-reload only while it matches. Absent = every reload is a layout change.
typedef unsigned int (*ScriptDataLayoutIdFn)(void);

// Optional export: the exposed ScriptData fields (OcScriptField). Static storage in the script, valid as long as the module.
typedef const OcScriptField* (*ScriptDataFieldsFn)(int* outCount);

#ifdef __cplusplus
}
#endif

// ---- array access helpers ----
// Typed skin over the type-erased array ABI. Force-included into every script TU; outside extern "C" (a template cannot have C linkage).
// Call sites pass rvalues, so these are functions, not macros. A stale handle or bad index reads back as T().
#ifdef __cplusplus
template<class T> T ocArrGet(const ScriptContext* ctx, OcArray h, int i)
{ T v = T(); ctx->arrayGet(h, i, (int)sizeof(T), &v); return v; }
template<class T> void ocArrSet(const ScriptContext* ctx, OcArray h, int i, const T& v)
{ ctx->arraySet(h, i, (int)sizeof(T), &v); }
template<class T> void ocArrPush(const ScriptContext* ctx, OcEntity* self, OcArray* h, int kind, const T& v)
{ ctx->arrayPush(self, h, kind, (int)sizeof(T), &v); }
// POD element load and store through the element's address. ocArrLoad leaves `out` untouched on a miss.
template<class T> bool ocArrLoad(const ScriptContext* ctx, OcArray h, int i, T& out)
{
    if (const void* element = ctx->arrayElem(h, i, (int)sizeof(T))) { out = *static_cast<const T*>(element); return true; }
    return false;
}
template<class T> void ocArrStore(const ScriptContext* ctx, OcArray h, int i, const T& v)
{
    if (void* element = ctx->arrayElem(h, i, (int)sizeof(T))) *static_cast<T*>(element) = v;
}

// The hoisted-view forms a foreach emits.
template<class T> T ocArrViewGet(const ScriptContext* ctx, void* view, int i)
{ T v = T(); ctx->arrayViewGet(view, i, (int)sizeof(T), &v); return v; }
template<class T> void ocArrViewSet(const ScriptContext* ctx, void* view, int i, const T& v)
{ ctx->arrayViewSet(view, i, (int)sizeof(T), &v); }

// One light by value, for the foreach at-emit.
inline OcLight ocLightAt(const ScriptContext* ctx, void* lightComponent, int i)
{ OcLight v{}; ctx->lightGetAt(lightComponent, i, &v); return v; }

// ---- math helpers ----
// Functions, not macros: each uses an argument more than once, and a function parameter evaluates once. Angles are DEGREES.
inline float ocInverseLerp(float a, float b, float v) { return (b == a) ? 0.0f : (v - a) / (b - a); }
inline float ocRemap(float v, float inMin, float inMax, float outMin, float outMax)
{ return outMin + ocInverseLerp(inMin, inMax, v) * (outMax - outMin); }
inline float ocMoveTowards(float current, float target, float maxDelta)
{ const float d = target - current; return (d * d <= maxDelta * maxDelta) ? target : current + (d < 0.0f ? -maxDelta : maxDelta); }
// The signed difference from a to b, in [-180, 180].
inline float ocDeltaAngle(float a, float b)
{ float d = std::fmod(b - a, 360.0f); if (d > 180.0f) d -= 360.0f; if (d < -180.0f) d += 360.0f; return d; }
inline float ocWrapAngle(float deg) { return ocDeltaAngle(0.0f, deg); }
inline float ocLerpAngle(float a, float b, float t) { return a + ocDeltaAngle(a, b) * t; }
inline float ocMoveTowardsAngle(float current, float target, float maxDelta)
{ return current + ocMoveTowards(0.0f, ocDeltaAngle(current, target), maxDelta); }
// Uniform on the unit sphere (equal-area). Built on randomFloat: the engine owns the one generator.
inline glm::vec3 ocRandomUnitVector(const ScriptContext* ctx)
{
    const float z = ctx->randomFloat(-1.0f, 1.0f);
    const float a = ctx->randomFloat(0.0f, 6.28318530718f);
    const float r = std::sqrt(1.0f - z * z);
    return glm::vec3(r * std::cos(a), r * std::sin(a), z);
}
#endif

// ---- static/cooked build registry ----
#if defined(SCRIPT_STATIC_BUILD) || defined(SCRIPTS_STATIC)
enum OcScriptEntryKind
{
    OC_SCRIPT_ON_SPAWN = 0,
    OC_SCRIPT_UPDATE,
    OC_SCRIPT_ON_DESTROY,
    OC_SCRIPT_ON_EVENT,
    OC_SCRIPT_ON_PHYSICS_EVENT,
    OC_SCRIPT_DATA_SIZE,
    OC_SCRIPT_DATA_LAYOUT_ID,
    OC_SCRIPT_DATA_FIELDS,
    OC_SCRIPT_REQUIRED_COMPONENTS,
    OC_SCRIPT_EVENT_COUNT,
    OC_SCRIPT_EVENT_NAME,
    OC_SCRIPT_ENTRY_COUNT
};
#ifdef __cplusplus
extern "C" {
#endif
void ocRegisterScriptEntry(const char* scriptPath, int kind, void* fn);
#ifdef __cplusplus
}
#endif
#endif

// Entry-point linkage.
#if defined(SCRIPT_STATIC_BUILD)
#define SCRIPT_EXPORT
#else
#define SCRIPT_EXPORT extern "C" __declspec(dllexport)
#endif

// Each .scr/.dsl emits a REGISTER_*() after the entry points it defines.
#if defined(SCRIPT_STATIC_BUILD)
#define REGISTER_ON_SPAWN()          static const int _ocRegOnSpawn   = (ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_ON_SPAWN,         (void*)&OnSpawn), 0);
#define REGISTER_UPDATE()            static const int _ocRegUpdate    = (ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_UPDATE,          (void*)&Update), 0);
#define REGISTER_ON_DESTROY()        static const int _ocRegOnDestroy = (ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_ON_DESTROY,      (void*)&OnDestroy), 0);
#define REGISTER_ON_PHYSICS_EVENT()  static const int _ocRegOnPhys    = (ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_ON_PHYSICS_EVENT,(void*)&OnPhysicsEvent), 0);
#define REGISTER_SCRIPT_DATA_SIZE()  static const int _ocRegDataSize  = (ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_DATA_SIZE,       (void*)&ScriptDataSize), \
                                                                        ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_DATA_LAYOUT_ID,  (void*)&ScriptDataLayoutId), 0);
#define REGISTER_SCRIPT_REQUIRED_COMPONENTS() static const int _ocRegReqComp = (ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_REQUIRED_COMPONENTS, (void*)&ScriptRequiredComponents), 0);
#define REGISTER_SCRIPT_DATA_FIELDS() static const int _ocRegDataFields = (ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_DATA_FIELDS, (void*)&ScriptDataFields), 0);
#define REGISTER_ON_EVENT()          static const int _ocRegOnEvent   = (ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_ON_EVENT,        (void*)&OnEvent), \
                                                                        ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_EVENT_COUNT,     (void*)&ScriptEventCount), \
                                                                        ocRegisterScriptEntry(OC_CURRENT_SCRIPT, OC_SCRIPT_EVENT_NAME,      (void*)&ScriptEventName), 0);
#else
#define REGISTER_ON_SPAWN()
#define REGISTER_UPDATE()
#define REGISTER_ON_DESTROY()
#define REGISTER_ON_PHYSICS_EVENT()
#define REGISTER_SCRIPT_DATA_SIZE()
#define REGISTER_SCRIPT_REQUIRED_COMPONENTS()
#define REGISTER_SCRIPT_DATA_FIELDS()
#define REGISTER_ON_EVENT()
#endif
