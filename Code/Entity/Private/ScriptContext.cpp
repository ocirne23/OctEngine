module;

#include <cstdarg>
#include <cstddef>
#include "ScriptAPI.h"

module Entity;

import Core;
import Core.glm;
import Core.Log;
import Core.Time;
import Core.SDL;
import Core.GameHud;
import Core.Sphere;
import Core.Transform;
import Core.Camera;
import RendererVK;
import Animation;
import Physics;
import Force;
import Spatial;
import Script;
import Threading;
import :EntityState;
import :Entity;
import :Component;
import :ComponentLayout;
import :ScriptComponent;
import :World;

void registerScriptDslBindings()
{
    ProfileScope scope("registerScriptDslBindings", EProfileCategory::Script);
    ScriptBindings& bindings = Globals::scriptBindings;
    using T = DSLType;

    // ---- Vector and quaternion surface (register in order: vec2, vec3, vec4, quat) ----
    const DSLType vec2 = bindings.registerStruct({ "vec2", "glm::vec2", { { "x", T::Float }, { "y", T::Float } }, "glm::vec2($1, $2)",
        {
            { "x", T::Float, "$r.x" },
            { "y", T::Float, "$r.y" },
        },
        {
            { "length",          T::Float,       {},                                                   "glm::length($r)" },
            { "lengthSquared",   T::Float,       {},                                                   "glm::dot($r, $r)" },
            { "normalized",      T::ThisBinding, {},                                                   "glm::normalize($r)" },
            { "dot",             T::Float,       { { "other", T::ThisBinding } },                      "glm::dot($r, $1)" },
            { "distance",        T::Float,       { { "other", T::ThisBinding } },                      "glm::distance($r, $1)" },
            { "distanceSquared", T::Float,       { { "other", T::ThisBinding } },                      "glm::dot(($r) - ($1), ($r) - ($1))" },
            { "scaled",          T::ThisBinding, { { "factor", T::Float } },                           "(($r) * ($1))" },
            { "negated",         T::ThisBinding, {},                                                   "(-($r))" },
            { "lerp",            T::ThisBinding, { { "target", T::ThisBinding }, { "t", T::Float } },  "glm::mix($r, $1, $2)" },
            { "min",             T::ThisBinding, { { "other", T::ThisBinding } },                      "glm::min($r, $1)" },
            { "max",             T::ThisBinding, { { "other", T::ThisBinding } },                      "glm::max($r, $1)" },
            { "clamp",           T::ThisBinding, { { "low", T::ThisBinding }, { "high", T::ThisBinding } }, "glm::clamp($r, $1, $2)" },
            { "abs",             T::ThisBinding, {},                                                   "glm::abs($r)" },
            { "floor",           T::ThisBinding, {},                                                   "glm::floor($r)" },
            { "ceil",            T::ThisBinding, {},                                                   "glm::ceil($r)" },
            { "round",           T::ThisBinding, {},                                                   "glm::round($r)" },
            { "angleDeg",        T::Float,       {},                                                   "glm::degrees(glm::atan(($r).y, ($r).x))" },
            { "perpendicular",   T::ThisBinding, {},                                                   "glm::vec2(-($r).y, ($r).x)" },
        } });
    const DSLType vec3 = bindings.registerStruct({ "vec3", "glm::vec3", { { "x", T::Float }, { "y", T::Float }, { "z", T::Float } }, "glm::vec3($1, $2, $3)",
        {
            { "x", T::Float, "$r.x" },
            { "y", T::Float, "$r.y" },
            { "z", T::Float, "$r.z" },
        },
        {
            { "length",          T::Float,       {},                                                   "glm::length($r)" },
            { "lengthSquared",   T::Float,       {},                                                   "glm::dot($r, $r)" },
            { "normalized",      T::ThisBinding, {},                                                   "glm::normalize($r)" },
            { "dot",             T::Float,       { { "other", T::ThisBinding } },                      "glm::dot($r, $1)" },
            { "cross",           T::ThisBinding, { { "other", T::ThisBinding } },                      "glm::cross($r, $1)" },
            { "distance",        T::Float,       { { "other", T::ThisBinding } },                      "glm::distance($r, $1)" },
            { "distanceSquared", T::Float,       { { "other", T::ThisBinding } },                      "glm::dot(($r) - ($1), ($r) - ($1))" },
            { "scaled",          T::ThisBinding, { { "factor", T::Float } },                           "(($r) * ($1))" },
            { "negated",         T::ThisBinding, {},                                                   "(-($r))" },
            { "lerp",            T::ThisBinding, { { "target", T::ThisBinding }, { "t", T::Float } },  "glm::mix($r, $1, $2)" },
            { "min",             T::ThisBinding, { { "other", T::ThisBinding } },                      "glm::min($r, $1)" },
            { "max",             T::ThisBinding, { { "other", T::ThisBinding } },                      "glm::max($r, $1)" },
            { "clamp",           T::ThisBinding, { { "low", T::ThisBinding }, { "high", T::ThisBinding } }, "glm::clamp($r, $1, $2)" },
            { "abs",             T::ThisBinding, {},                                                   "glm::abs($r)" },
            { "floor",           T::ThisBinding, {},                                                   "glm::floor($r)" },
            { "ceil",            T::ThisBinding, {},                                                   "glm::ceil($r)" },
            { "round",           T::ThisBinding, {},                                                   "glm::round($r)" },
            // `normal` must be normalized.
            { "reflect",         T::ThisBinding, { { "normal", T::ThisBinding } },                     "glm::reflect($r, $1)" },
            { "refract",         T::ThisBinding, { { "normal", T::ThisBinding }, { "eta", T::Float } },"glm::refract($r, $1, $2)" },
            { "xy",              vec2,           {},                                                   "glm::vec2(($r).x, ($r).y)" },
        } });
    const DSLType vec4 = bindings.registerStruct({ "vec4", "glm::vec4", { { "x", T::Float }, { "y", T::Float }, { "z", T::Float }, { "w", T::Float } }, "glm::vec4($1, $2, $3, $4)",
        {
            { "x", T::Float, "$r.x" },
            { "y", T::Float, "$r.y" },
            { "z", T::Float, "$r.z" },
            { "w", T::Float, "$r.w" },
        },
        {
            { "length",          T::Float,       {},                                                   "glm::length($r)" },
            { "lengthSquared",   T::Float,       {},                                                   "glm::dot($r, $r)" },
            { "normalized",      T::ThisBinding, {},                                                   "glm::normalize($r)" },
            { "dot",             T::Float,       { { "other", T::ThisBinding } },                      "glm::dot($r, $1)" },
            { "distance",        T::Float,       { { "other", T::ThisBinding } },                      "glm::distance($r, $1)" },
            { "distanceSquared", T::Float,       { { "other", T::ThisBinding } },                      "glm::dot(($r) - ($1), ($r) - ($1))" },
            { "scaled",          T::ThisBinding, { { "factor", T::Float } },                           "(($r) * ($1))" },
            { "negated",         T::ThisBinding, {},                                                   "(-($r))" },
            { "lerp",            T::ThisBinding, { { "target", T::ThisBinding }, { "t", T::Float } },  "glm::mix($r, $1, $2)" },
            { "min",             T::ThisBinding, { { "other", T::ThisBinding } },                      "glm::min($r, $1)" },
            { "max",             T::ThisBinding, { { "other", T::ThisBinding } },                      "glm::max($r, $1)" },
            { "clamp",           T::ThisBinding, { { "low", T::ThisBinding }, { "high", T::ThisBinding } }, "glm::clamp($r, $1, $2)" },
            { "abs",             T::ThisBinding, {},                                                   "glm::abs($r)" },
            { "floor",           T::ThisBinding, {},                                                   "glm::floor($r)" },
            { "ceil",            T::ThisBinding, {},                                                   "glm::ceil($r)" },
            { "round",           T::ThisBinding, {},                                                   "glm::round($r)" },
            { "xy",              vec2,           {},                                                   "glm::vec2(($r).x, ($r).y)" },
            { "xyz",             vec3,           {},                                                   "glm::vec3(($r).x, ($r).y, ($r).z)" },
        } });
    (void)(vec4);
    // The emit reorders the arguments to glm's (w, x, y, z) constructor. Prefer quatFromEuler / quatFromAxisAngle.
    const DSLType quat = bindings.registerStruct({ "quat", "glm::quat", { { "x", T::Float }, { "y", T::Float }, { "z", T::Float }, { "w", T::Float } }, "glm::quat($4, $1, $2, $3)",
        {
            { "x", T::Float, "$r.x" },
            { "y", T::Float, "$r.y" },
            { "z", T::Float, "$r.z" },
            { "w", T::Float, "$r.w" },
        },
        {
            { "length",     T::Float,       {},                                                   "glm::length($r)" },
            { "normalized", T::ThisBinding, {},                                                   "glm::normalize($r)" },
            { "dot",        T::Float,       { { "other", T::ThisBinding } },                      "glm::dot($r, $1)" },
            { "inverse",    T::ThisBinding, {},                                                   "glm::inverse($r)" },
            { "conjugate",  T::ThisBinding, {},                                                   "glm::conjugate($r)" },
            { "then",       T::ThisBinding, { { "next", T::ThisBinding } },                       "(($1) * ($r))" },
            { "slerp",      T::ThisBinding, { { "target", T::ThisBinding }, { "t", T::Float } },  "glm::slerp($r, $1, $2)" },
            { "rotate",     vec3,           { { "v", vec3 } },                                    "(($r) * ($1))" },
            { "euler",      vec3,           {},                                                   "glm::degrees(glm::eulerAngles($r))" },
            { "axis",       vec3,           {},                                                   "glm::axis($r)" },
            { "angleDeg",   T::Float,       {},                                                   "glm::degrees(glm::angle($r))" },
        } });
    // An Entity that may be absent. Only `ifexist` can read it. The lookup is generic over "$r".
    const DSLType optionalEntityType = bindings.registerOptionalType("Entity?", T::Entity, "($v = $r) != nullptr");

    bindings.registerObject({ "self", T::Entity, /*sidebarTopLevel*/ true,
        {
            { "setEnabled",     T::Void,  { { "enabled", T::Bool } }, "ctx->entitySetEnabled($r, $1)" },
        },
        {
            { "pos",     vec3,        "$r->pos" },
            { "scale",   T::Float,    "$r->scale" },
            { "rot",     quat,        "$r->rot" },
            { "parent",  optionalEntityType, "$r->parent", /*writable*/ false },
            // selfOnly: `data` and `events` belong to the script, so they mean nothing on another entity.
            { "data",    T::ScriptData,   "(*scriptData)", /*writable*/ false, /*selfOnly*/ true },
            { "events",  T::ScriptEvents, "$r",            /*writable*/ false, /*selfOnly*/ true }, // special case in transpiler
        } });

    // Spelled Entity[] to scripts. sceneGetChildAt is null-safe past the end, so iteration stays sound if the list changes.
    const DSLType entityListType = bindings.registerSequenceType("EntityList", T::Entity,
        "ctx->sceneGetChildCount($r)", "ctx->sceneGetChildAt($r, $i)",
        "($v = ctx->sceneGetChildAt($r, $1)) != nullptr");

    const DSLType sceneType = bindings.registerComponentType("scene", "SceneComponent", EComponentID_Scene,
        "ctx->entityGetSceneComponent($r)");
    bindings.registerObject({ "scene", sceneType, /*sidebarTopLevel*/ false,
        {
            { "getNumChildren", T::Int,    {},                             "ctx->sceneGetChildCount($r)"},
            // First DIRECT child with this display name. Not recursive.
            { "findChild",      optionalEntityType, {{ "name", T::String }},    "ctx->sceneFindChild($r, $1)"},
            { "getChild",       T::Entity, {{ "index", T::Int }},          "ctx->sceneGetChildAt($r, $1)"},
            { "removeChildIdx", T::Void,   {{ "index", T::Int }},          "ctx->sceneRemoveChildAt($r, $1)"},
            { "removeChild",    T::Void,   {{ "entity", T::Entity }},      "ctx->sceneRemoveChild($r, $1)"},
            { "addChild",       T::Void,   {{ "entity", T::Entity }},      "ctx->sceneAddChild($r, $1)"},
        },
        {
            { "children", entityListType, "$r", /*writable*/ false },
        } });

    // Scripts set parameters. Clips are chosen by the .apl graph, never by a script.
    const DSLType animatorType = bindings.registerComponentType("animator", "AnimatorComponent", EComponentID_Animator,
        "ctx->entityGetAnimatorComponent($r)");
    bindings.registerObject({ "animator", animatorType, /*sidebarTopLevel*/ false,
        {
            { "setFloat",   T::Void,  { { "name", T::String }, { "value", T::Float } }, "ctx->animatorSetFloat($r, $1, $2)" },
            { "setBool",    T::Void,  { { "name", T::String }, { "value", T::Bool } },  "ctx->animatorSetBool($r, $1, $2)" },
            // Fire-and-forget: the next transition that tests it consumes it. No getter.
            { "setTrigger", T::Void,  { { "name", T::String } },                        "ctx->animatorSetTrigger($r, $1)" },
            { "getFloat",   T::Float, { { "name", T::String } },                        "ctx->animatorGetFloat($r, $1)" },
            { "getBool",    T::Bool,  { { "name", T::String } },                        "(ctx->animatorGetBool($r, $1) != 0)" },
            // A function, not a writable member: a member's emit is an assignment target, and a getter call is not an lvalue.
            { "setEnabled", T::Void,  { { "enabled", T::Bool } },                       "ctx->animatorSetEnabled($r, $1)" },
        },
        {
            { "state",       T::String, "ctx->animatorGetStateName($r)",   /*writable*/ false },
            { "timeInState", T::Float,  "ctx->animatorGetTimeInState($r)", /*writable*/ false },
            { "speed",       T::Float,  "ctx->animatorGetSpeed($r)",       /*writable*/ false },
            { "enabled",     T::Bool,   "(ctx->animatorGetEnabled($r) != 0)", /*writable*/ false },
        } });

    const DSLType physicsType = bindings.registerComponentType("physics", "PhysicsComponent", EComponentID_Physics,
        "ctx->entityGetPhysicsComponent($r)");
    bindings.registerObject({ "physics", physicsType, /*sidebarTopLevel*/ false,
        {
            // Reads are members, writes are functions. A getter-backed member must be read-only.

            // -- velocity -- angular is DEGREES per second here, radians across the ABI
            { "setVelocity",        T::Void, { { "velocity", vec3 } },          "ctx->physicsSetVelocity($r, $1)" },
            { "setAngularVelocity", T::Void, { { "degreesPerSecond", vec3 } },  "ctx->physicsSetAngularVelocity($r, glm::radians($1))" },
            // A settled body ignores a changed velocity until it wakes. Every apply* wakes it.
            { "setAwake",           T::Void, { { "awake", T::Bool } },          "ctx->physicsSetAwake($r, $1)" },

            // -- impulses -- instantaneous. A world point also imparts spin.
            { "applyImpulse",        T::Void, { { "impulse", vec3 } },                                  "ctx->physicsApplyImpulse($r, $1)" },
            { "applyImpulseAtPoint", T::Void, { { "impulse", vec3 }, { "worldPoint", vec3 } },          "ctx->physicsApplyImpulseAtPoint($r, $1, $2)" },
            { "applyAngularImpulse", T::Void, { { "impulse", vec3 } },                                  "ctx->physicsApplyAngularImpulse($r, $1)" },

            // -- forces -- continuous: re-apply every Update, since box3d clears forces each step.
            { "applyForce",        T::Void, { { "force", vec3 } },                                      "ctx->physicsApplyForce($r, $1)" },
            { "applyForceAtPoint", T::Void, { { "force", vec3 }, { "worldPoint", vec3 } },              "ctx->physicsApplyForceAtPoint($r, $1, $2)" },
            { "applyTorque",       T::Void, { { "torque", vec3 } },                                     "ctx->physicsApplyTorque($r, $1)" },

            { "setGravityScale",   T::Void, { { "scale", T::Float } },      "ctx->physicsSetGravityScale($r, $1)" },
            { "setLinearDamping",  T::Void, { { "damping", T::Float } },    "ctx->physicsSetLinearDamping($r, $1)" },
            { "setAngularDamping", T::Void, { { "damping", T::Float } },    "ctx->physicsSetAngularDamping($r, $1)" },

            // Queued: the pose lands at the next physics update. Reads still show the old pose this frame.
            { "teleport",          T::Void, { { "position", vec3 }, { "eulerDeg", vec3 } }, "ctx->physicsTeleport($r, $1, $2)" },
            { "getPointVelocity",  vec3,    { { "worldPoint", vec3 } },     "ctx->physicsGetPointVelocity($r, $1)" },
        },
        {
            { "velocity",        vec3,     "ctx->physicsGetVelocity($r)",        /*writable*/ false },
            // Degrees per second.
            { "angularVelocity", vec3,     "glm::degrees(ctx->physicsGetAngularVelocity($r))", /*writable*/ false },
            { "mass",            T::Float, "ctx->physicsGetMass($r)",            /*writable*/ false }, // 0 if static/kinematic
            { "centerOfMass",    vec3,     "ctx->physicsGetCenterOfMass($r)",    /*writable*/ false }, // world space
            // The simulated pose. self.pos lags it for a dynamic body until the entity update ends.
            { "position",        vec3,     "ctx->physicsGetPosition($r)",        /*writable*/ false },
            { "awake",           T::Bool,  "(ctx->physicsIsAwake($r) != 0)",     /*writable*/ false },
            { "gravityScale",    T::Float, "ctx->physicsGetGravityScale($r)",    /*writable*/ false },
            { "linearDamping",   T::Float, "ctx->physicsGetLinearDamping($r)",   /*writable*/ false },
            { "angularDamping",  T::Float, "ctx->physicsGetAngularDamping($r)",  /*writable*/ false },
        } });

    // Only the offset transform is writable: updateTree recomposes the node transform from the entity every frame.
    const DSLType renderType = bindings.registerComponentType("render", "RenderComponent", EComponentID_Render,
        "ctx->entityGetRenderComponent($r)");
    bindings.registerObject({ "render", renderType, /*sidebarTopLevel*/ false,
        {
            // Offset relative to the entity. Persistent: re-composed onto the world transform every update.
            { "setOffsetPos",   T::Void, { { "position", vec3 } }, "ctx->renderSetOffsetPos($r, $1)" },
            { "setOffsetScale", T::Void, { { "scale", T::Float } }, "ctx->renderSetOffsetScale($r, $1)" },
            { "setOffsetRot",   T::Void, { { "rotation", quat } },  "ctx->renderSetOffsetRot($r, $1)" },
        },
        {
            { "boundsRadius", T::Float, "ctx->renderGetBoundsRadius($r)",     /*writable*/ false },
            { "boundsCenter", vec3,     "ctx->renderGetBoundsCenter($r)",     /*writable*/ false },
            // From this frame's spatial pass. False also when culling is disabled, so it is a hint.
            { "visible",      T::Bool,  "(ctx->renderIsVisible($r) != 0)",    /*writable*/ false },
            { "skinned",      T::Bool,  "(ctx->renderIsSkinned($r) != 0)",    /*writable*/ false },
            { "offsetPos",    vec3,     "ctx->renderGetOffsetPos($r)",        /*writable*/ false },
            { "offsetScale",  T::Float, "ctx->renderGetOffsetScale($r)",      /*writable*/ false },
            { "offsetRot",    quat,     "ctx->renderGetOffsetRot($r)",        /*writable*/ false },
        } });

    // No position or velocity: the effect follows its entity. Move the entity instead.
    const DSLType particleType = bindings.registerComponentType("particle", "ParticleComponent", EComponentID_Particle,
        "ctx->entityGetParticleComponent($r)");
    bindings.registerObject({ "particle", particleType, /*sidebarTopLevel*/ false,
        {
            // One shot of every emitter's Burst count. Fires even while emission is paused.
            { "burst",       T::Void, {},                          "ctx->particleBurst($r)" },
            // Pauses the continuous rates only. Live particles keep simulating.
            { "setEmitting", T::Void, { { "emitting", T::Bool } }, "ctx->particleSetEmitting($r, $1)" },
        },
        {
            { "emitting", T::Bool, "(ctx->particleGetEmitting($r) != 0)", /*writable*/ false },
        } });

    const DSLType audioType = bindings.registerComponentType("audio", "AudioComponent", EComponentID_Audio,
        "ctx->entityGetAudioComponent($r)");
    bindings.registerObject({ "audio", audioType, /*sidebarTopLevel*/ false,
        {
            { "trigger", T::Void, { { "alias", T::String } }, "ctx->audioTrigger($r, self, $1, 0, glm::vec3(0.0f), 1.0f, 1.0f)" },
            { "stop",    T::Void, { { "alias", T::String } }, "ctx->audioStop($r, $1)" },
        },
        {} });

    const DSLType forceType = bindings.registerComponentType("force", "ForceComponent", EComponentID_Force,
        "ctx->entityGetForceComponent($r)");
    // The bubble spans the line from the emitter to `pos + direction * reach`. Shape controls redistribute one total
    // output along it. Only `reach` scales the total.
    bindings.registerObject({ "force", forceType, /*sidebarTopLevel*/ false,
        {
            { "setOutput",       T::Void, { { "output", T::Float } },      "ctx->forceSetOutput($r, $1)" },
            // World units. Not scaled by the entity.
            { "setReach",        T::Void, { { "reach", T::Float } },       "ctx->forceSetReach($r, $1)" },
            { "setFocus",        T::Void, { { "focus", T::Float } },       "ctx->forceSetFocus($r, $1)" },
            // 0 = at the emitter end, 1 = at the target end.
            { "setDistribution", T::Void, { { "distribution", T::Float } }, "ctx->forceSetDistribution($r, $1)" },
            { "setWidth",        T::Void, { { "width", T::Float } },       "ctx->forceSetWidth($r, $1)" },
            // 0-7. Same-team fields sum; different teams contest.
            { "setTeam",         T::Void, { { "team", T::Int } },          "ctx->forceSetTeam($r, $1)" },
            // Entity-local. The emitter sits at the start of the span.
            { "setDirection",    T::Void, { { "direction", vec3 } },       "ctx->forceSetLocalDirection($r, $1)" },
            { "setOffset",       T::Void, { { "offset", vec3 } },          "ctx->forceSetLocalOffset($r, $1)" },
            // On (default) pulls the emitter back reach/2, so a zero offset centres the bubble on the entity.
            { "setCentered",     T::Void, { { "centered", T::Bool } },     "ctx->forceSetCentered($r, $1)" },
        },
        {
            { "output",       T::Float, "ctx->forceGetOutput($r)",              /*writable*/ false },
            { "reach",        T::Float, "ctx->forceGetReach($r)",               /*writable*/ false },
            { "focus",        T::Float, "ctx->forceGetFocus($r)",               /*writable*/ false },
            { "distribution", T::Float, "ctx->forceGetDistribution($r)",        /*writable*/ false },
            { "width",        T::Float, "ctx->forceGetWidth($r)",               /*writable*/ false },
            { "team",         T::Int,   "ctx->forceGetTeam($r)",                /*writable*/ false },
            { "direction",    vec3,     "ctx->forceGetLocalDirection($r)",      /*writable*/ false },
            { "offset",       vec3,     "ctx->forceGetLocalOffset($r)",         /*writable*/ false },
            { "centered",     T::Bool,  "(ctx->forceGetCentered($r) != 0)",     /*writable*/ false },

            // Measured from the GPU readback, about two frames old.
            { "appliedForce", vec3,     "ctx->forceGetAppliedForce($r)",        /*writable*/ false },
            { "pressure",     T::Float, "ctx->forceGetPressure($r)",            /*writable*/ false },
        } });

    // Game components: the DSL is the orders/config tier. Walking and fighting stay in C++.
    const DSLType unitType = bindings.registerComponentType("unit", "GameUnitComponent", EComponentID_GameUnit,
        "ctx->entityGetGameUnitComponent($r)");
    bindings.registerObject({ "unit", unitType, /*sidebarTopLevel*/ false,
        {
            { "setHealth",    T::Void, { { "health", T::Float } },   "ctx->gameUnitSetHealth($r, $1)" },
            { "setEnergy",    T::Void, { { "energy", T::Float } },   "ctx->gameUnitSetEnergy($r, $1)" },
            { "damage",       T::Void, { { "amount", T::Float } },   "ctx->gameUnitDamage($r, $1)" },
            // Locks the walk target until clearTarget.
            { "setTarget",    T::Void, { { "position", vec3 } },     "ctx->gameUnitSetTarget($r, $1)" },
            { "clearTarget",  T::Void, {},                           "ctx->gameUnitClearTarget($r)" },
            { "setMoveSpeed", T::Void, { { "speed", T::Float } },    "ctx->gameUnitSetMoveSpeed($r, $1)" },
        },
        {
            { "health",    T::Float, "ctx->gameUnitGetHealth($r)",       /*writable*/ false },
            { "healthMax", T::Float, "ctx->gameUnitGetHealthMax($r)",    /*writable*/ false },
            { "energy",    T::Float, "ctx->gameUnitGetEnergy($r)",       /*writable*/ false },
            { "energyMax", T::Float, "ctx->gameUnitGetEnergyMax($r)",    /*writable*/ false },
            { "team",      T::Int,   "ctx->gameUnitGetTeam($r)",         /*writable*/ false },
            { "collapsed", T::Bool,  "(ctx->gameUnitIsCollapsed($r) != 0)", /*writable*/ false },
            { "target",    vec3,     "ctx->gameUnitGetTarget($r)",       /*writable*/ false },
            { "hasTarget", T::Bool,  "(ctx->gameUnitHasTarget($r) != 0)", /*writable*/ false },
            { "moveSpeed", T::Float, "ctx->gameUnitGetMoveSpeed($r)",    /*writable*/ false },
        } });

    const DSLType structureType = bindings.registerComponentType("structure", "GameStructureComponent", EComponentID_GameStructure,
        "ctx->entityGetGameStructureComponent($r)");
    bindings.registerObject({ "structure", structureType, /*sidebarTopLevel*/ false,
        {
            { "setHealth", T::Void, { { "health", T::Float } }, "ctx->gameStructureSetHealth($r, $1)" },
            { "damage",    T::Void, { { "amount", T::Float } }, "ctx->gameStructureDamage($r, $1)" },
        },
        {
            { "health",    T::Float, "ctx->gameStructureGetHealth($r)",    /*writable*/ false },
            { "healthMax", T::Float, "ctx->gameStructureGetHealthMax($r)", /*writable*/ false },
            { "team",      T::Int,   "ctx->gameStructureGetTeam($r)",      /*writable*/ false },
            { "blueprint", T::Bool,  "(ctx->gameStructureIsBlueprint($r) != 0)", /*writable*/ false },
        } });

    const DSLType projectileType = bindings.registerComponentType("projectile", "GameProjectileComponent", EComponentID_GameProjectile,
        "ctx->entityGetGameProjectileComponent($r)");
    bindings.registerObject({ "projectile", projectileType, /*sidebarTopLevel*/ false,
        {},
        {
            { "team", T::Int,   "ctx->gameProjectileGetTeam($r)", /*writable*/ false },
            { "age",  T::Float, "ctx->gameProjectileGetAge($r)",  /*writable*/ false },
        } });

    // One light as a value. `Light` mirrors OcLight (ScriptAPI.h). Edits land only through a `ref` binding, where
    // lightSetAt clamps. Angles in degrees. range, width, height and length are world units. Offset and direction are entity-space.
    const DSLType lightStructType = bindings.registerStruct({ "Light", "OcLight", {}, "OcLight()",
        {
            { "enabled",      T::Bool,  "$r.enabled" },
            { "color",        vec3,     "$r.color" },
            { "intensity",    T::Float, "$r.intensity" },
            { "range",        T::Float, "$r.range" },
            { "offset",       vec3,     "$r.offset" },
            { "direction",    vec3,     "$r.direction" },
            { "coneAngle",    T::Float, "$r.coneAngle" },
            { "edgeSoftness", T::Float, "$r.edgeSoftness" },
            { "width",        T::Float, "$r.width" },
            { "height",       T::Float, "$r.height" },
            { "length",       T::Float, "$r.length" },
            { "rotation",     T::Float, "$r.rotation" },
        },
        {
            // Shape setters. The raw width field is overloaded per light type (an area's width, a tube's radius).
            { "setSpotCone",  T::Void, { { "coneAngleDeg", T::Float }, { "edgeSoftness", T::Float } },
                "(void)($r.coneAngle = $1, $r.edgeSoftness = $2)" },
            { "setAreaSize",  T::Void, { { "width", T::Float }, { "height", T::Float } },
                "(void)($r.width = $1, $r.height = $2)" },
            { "setBeamShape", T::Void, { { "radius", T::Float }, { "length", T::Float } },
                "(void)($r.width = $1, $r.length = $2)" }, // radius is stored in width
            { "beamRadius",   T::Float, {}, "$r.width" },
        } });

    // Writable sequence. The list never grows or shrinks from a script, so iteration is always safe.
    // A non-ref binding is a copy. A `ref` binding writes back through lightSetAt at block end.
    const DSLType lightListType = bindings.registerSequenceType("LightList", lightStructType,
        "ctx->lightGetCount($r)", "ocLightAt(ctx, $r, $i)",
        "(ctx->lightGetAt($r, $1, &$v) != 0)", "ctx->lightSetAt($r, $1, &$v)");

    const DSLType lightType = bindings.registerComponentType("light", "LightComponent", EComponentID_Light,
        "ctx->entityGetLightComponent($r)");
    bindings.registerObject({ "light", lightType, /*sidebarTopLevel*/ false,
        {},
        {
            // The collection itself. The member's value is the component handle.
            { "lights", lightListType, "$r", /*writable*/ false },
            { "count",  T::Int, "ctx->lightGetCount($r)", /*writable*/ false },
        } });
    // Result of a radius query. The exposing function's emit runs the query and returns its handle as "$r".
    const DSLType entityQueryType = bindings.registerSequenceType("EntityQuery", T::Entity,
        "ctx->worldQueryCount($r)", "ctx->worldQueryResultAt($r, $i)");

    // Raycast hit, reachable only through an optional. Engine-built: no constructor args, read-only fields.
    const DSLType rayHitType = bindings.registerStruct({ "RayHit", "OcRayHit", {}, "OcRayHit()",
        {
            { "point",    vec3,     "$r.point",    /*writable*/ false },
            { "normal",   vec3,     "$r.normal",   /*writable*/ false },
            { "distance", T::Float, "$r.distance", /*writable*/ false },
        },
        {} });
    const DSLType optionalRayHitType = bindings.registerOptionalType("OptionalRayHit", rayHitType,
        "(($v = $r).hit != 0)");

    // A namespace with no state. Angles are degrees across the DSL; the conversion lives in each emit.
    const DSLType mathType = bindings.registerNamespace("math");
    bindings.registerObject({ "math", mathType, /*sidebarTopLevel*/ true,
        {
            // -- basics --
            { "abs",        T::Float, { { "x", T::Float } },                                        "glm::abs($1)" },
            { "sign",       T::Float, { { "x", T::Float } },                                        "glm::sign($1)" },
            { "min",        T::Float, { { "a", T::Float }, { "b", T::Float } },                     "glm::min($1, $2)" },
            { "max",        T::Float, { { "a", T::Float }, { "b", T::Float } },                     "glm::max($1, $2)" },
            { "clamp",      T::Float, { { "x", T::Float }, { "low", T::Float }, { "high", T::Float } }, "glm::clamp($1, $2, $3)" },
            { "saturate",   T::Float, { { "x", T::Float } },                                        "glm::clamp($1, 0.0f, 1.0f)" },
            { "sqrt",       T::Float, { { "x", T::Float } },                                        "glm::sqrt($1)" },
            { "pow",        T::Float, { { "base", T::Float }, { "exponent", T::Float } },           "glm::pow($1, $2)" },
            { "exp",        T::Float, { { "x", T::Float } },                                        "glm::exp($1)" },
            { "log",        T::Float, { { "x", T::Float } },                                        "glm::log($1)" },
            { "log2",       T::Float, { { "x", T::Float } },                                        "glm::log2($1)" },
            // Sign follows the dividend (fmod).
            { "mod",        T::Float, { { "x", T::Float }, { "y", T::Float } },                     "std::fmod($1, $2)" },

            // -- rounding --
            { "floor",      T::Float, { { "x", T::Float } },                                        "glm::floor($1)" },
            { "ceil",       T::Float, { { "x", T::Float } },                                        "glm::ceil($1)" },
            { "round",      T::Float, { { "x", T::Float } },                                        "glm::round($1)" },
            { "trunc",      T::Float, { { "x", T::Float } },                                        "glm::trunc($1)" },
            { "fract",      T::Float, { { "x", T::Float } },                                        "glm::fract($1)" },
            { "toInt",      T::Int,   { { "x", T::Float } },                                        "((int)($1))" },
            { "toFloat",    T::Float, { { "i", T::Int } },                                          "((float)($1))" },

            // -- interpolation / ranges --
            { "lerp",         T::Float, { { "a", T::Float }, { "b", T::Float }, { "t", T::Float } }, "glm::mix($1, $2, $3)" },
            // Returns 0 for an empty range.
            { "inverseLerp",  T::Float, { { "a", T::Float }, { "b", T::Float }, { "value", T::Float } }, "ocInverseLerp($1, $2, $3)" },
            { "remap",        T::Float, { { "value", T::Float }, { "inMin", T::Float }, { "inMax", T::Float }, { "outMin", T::Float }, { "outMax", T::Float } }, "ocRemap($1, $2, $3, $4, $5)" },
            { "step",         T::Float, { { "edge", T::Float }, { "x", T::Float } },                 "glm::step($1, $2)" },
            { "smoothstep",   T::Float, { { "edge0", T::Float }, { "edge1", T::Float }, { "x", T::Float } }, "glm::smoothstep($1, $2, $3)" },
            // Never overshoots the target.
            { "moveTowards",  T::Float, { { "current", T::Float }, { "target", T::Float }, { "maxDelta", T::Float } }, "ocMoveTowards($1, $2, $3)" },

            // -- trigonometry (degrees in, degrees out) --
            { "sin",        T::Float, { { "angleDeg", T::Float } },                                 "glm::sin(glm::radians($1))" },
            { "cos",        T::Float, { { "angleDeg", T::Float } },                                 "glm::cos(glm::radians($1))" },
            { "tan",        T::Float, { { "angleDeg", T::Float } },                                 "glm::tan(glm::radians($1))" },
            { "asin",       T::Float, { { "x", T::Float } },                                        "glm::degrees(glm::asin(glm::clamp($1, -1.0f, 1.0f)))" },
            { "acos",       T::Float, { { "x", T::Float } },                                        "glm::degrees(glm::acos(glm::clamp($1, -1.0f, 1.0f)))" },
            { "atan",       T::Float, { { "x", T::Float } },                                        "glm::degrees(glm::atan($1))" },
            { "atan2",      T::Float, { { "y", T::Float }, { "x", T::Float } },                     "glm::degrees(glm::atan($1, $2))" },
            { "toRadians",  T::Float, { { "degrees", T::Float } },                                  "glm::radians($1)" },
            { "toDegrees",  T::Float, { { "radians", T::Float } },                                  "glm::degrees($1)" },

            // -- angles --
            { "wrapAngle",        T::Float, { { "angleDeg", T::Float } },                           "ocWrapAngle($1)" },      // -> [-180, 180]
            { "deltaAngle",       T::Float, { { "fromDeg", T::Float }, { "toDeg", T::Float } },     "ocDeltaAngle($1, $2)" }, // the short way around
            { "lerpAngle",        T::Float, { { "a", T::Float }, { "b", T::Float }, { "t", T::Float } }, "ocLerpAngle($1, $2, $3)" },
            { "moveTowardsAngle", T::Float, { { "currentDeg", T::Float }, { "targetDeg", T::Float }, { "maxDelta", T::Float } }, "ocMoveTowardsAngle($1, $2, $3)" },

            // -- randomness -- engine-side stream, not reset by hot-reload
            { "randomFloat",      T::Float, { { "min", T::Float }, { "max", T::Float } },           "ctx->randomFloat($1, $2)" },
            { "randomInt",        T::Int,   { { "min", T::Int }, { "max", T::Int } },               "ctx->randomInt($1, $2)" }, // both ends inclusive
            { "randomUnitVector", vec3,     {},                                                     "ocRandomUnitVector(ctx)" },

            // -- rotations --
            { "quatFromEuler",     quat,   { { "eulerDeg", vec3 } },                                "glm::quat(glm::radians($1))" },
            { "quatFromAxisAngle", quat,   { { "axis", vec3 }, { "angleDeg", T::Float } },          "glm::angleAxis(glm::radians($2), glm::normalize($1))" },
            { "quatIdentity",      quat,   {},                                                      "glm::quat(1.0f, 0.0f, 0.0f, 0.0f)" },
            // The rotation whose -Z faces `forward`, with +Y as close to `up` as possible.
            { "quatLookRotation",  quat,   { { "forward", vec3 }, { "up", vec3 } },                 "glm::quatLookAt(glm::normalize($1), glm::normalize($2))" },
        },
        {
            { "pi",      T::Float, "3.14159265358979f", /*writable*/ false },
            { "tau",     T::Float, "6.28318530717959f", /*writable*/ false },
            { "epsilon", T::Float, "1.0e-6f",           /*writable*/ false },
        } });

    // Read-only view of the per-frame fields that EngineScriptContext::update refreshes.
    const DSLType cameraType = bindings.registerNamespace("Camera");
    bindings.registerObject({ "Camera", cameraType, /*sidebarTopLevel*/ false,
        {},
        {
            { "position",  vec3,     "ctx->cameraPosition",  /*writable*/ false },
            { "direction", vec3,     "ctx->cameraDirection", /*writable*/ false },
            { "up",        vec3,     "ctx->cameraUp",        /*writable*/ false },
            { "right",     vec3,     "glm::normalize(glm::cross(ctx->cameraDirection, ctx->cameraUp))", /*writable*/ false },
            { "fovDeg",    T::Float, "ctx->cameraFovDeg",    /*writable*/ false },
            { "nearPlane", T::Float, "ctx->cameraNear",      /*writable*/ false },
            { "farPlane",  T::Float, "ctx->cameraFar",       /*writable*/ false },
        } });

    // Ambient state. Entity-owned state stays on self and its components.
    bindings.registerObject({ "world", T::World, /*sidebarTopLevel*/ true,
        {
            // -- entities -- spawn is deferred, so it returns null on the spawning frame.
            { "spawn",         optionalEntityType, { { "assetPath", T::String }, { "position", vec3 } }, "ctx->spawnEntity($1, $2)" },
            { "destroy",       T::Void,  { { "entity", T::Entity } },                                    "ctx->destroyEntity($1)" },
            // Roots only, first match: names are not unique.
            { "findRootEntity", optionalEntityType, { { "displayName", T::String } },              "ctx->worldFindRootEntity($1)" },
            // Walkable with `foreach` only, not `ifexist`. Use nearestEntity to index a single result.
            { "entitiesInRadius", entityQueryType, { { "position", vec3 }, { "radius", T::Float } }, "ctx->worldQueryRadius($1, $2)" },
            // Nearest OTHER entity within the radius (pass self as `exclude` to skip yourself).
            { "nearestEntity", optionalEntityType, { { "position", vec3 }, { "maxRadius", T::Float }, { "exclude", T::Entity } }, "ctx->spatialGetNearestEntity($1, $2, $3)" },

            // -- raycasts -- rayCastDistance reports maxDistance on a miss.
            { "rayCast",         optionalRayHitType, { { "origin", vec3 }, { "direction", vec3 }, { "maxDistance", T::Float } }, "ctx->worldRayCast($1, $2, $3)" },
            { "rayCastDistance", T::Float, { { "origin", vec3 }, { "direction", vec3 }, { "maxDistance", T::Float } },           "ctx->physicsRayCastDistance($1, $2, $3)" },

            // -- events --
            { "sendEvent",   T::Void, { { "eventName", T::String } },                              "ctx->sendEvent($1)" },
            { "sendEventTo", T::Void, { { "entity", T::Entity }, { "eventName", T::String } },     "ctx->sendEventToEntity($1, $2)" },
            // Fires locally and across the network. `self` tags the sender for the server's event filter.
            { "sendNetworkEvent", T::Void, { { "eventName", T::String } },                         "ctx->sendNetworkEventFrom(self, $1)" },
            // Sender of the event being handled (0 = server). Server-stamped.
            { "networkEventSender", T::Int, { },                                                   "int(ctx->networkEventSender())" },

            // -- sky / lighting --
            { "setSun",          T::Void, { { "direction", vec3 }, { "color", vec3 }, { "intensity", T::Float } },                      "ctx->setSun($1, $2, $3)" },
            { "spawnPointLight", T::Void, { { "position", vec3 }, { "range", T::Float }, { "color", vec3 }, { "intensity", T::Float } }, "ctx->spawnPointLight($1, $2, $3, $4)" },

            // -- physics globals --
            { "setGravity",  T::Void, { { "gravity", vec3 } },                                     "ctx->physicsSetGravity($1)" },

            // -- debug drawing -- this frame only
            { "drawLine",    T::Void, { { "from", vec3 }, { "to", vec3 }, { "color", vec3 } },     "ctx->worldDrawLine($1, $2, $3)" },
        },
        {
            // Normalized, pointing the way the sunlight travels.
            { "sunDirection", vec3,     "ctx->worldGetSunDirection(0)", /*writable*/ false },
            // Seconds since startup.
            { "time",         T::Float, "ctx->elapsedSeconds",          /*writable*/ false },
            { "camera",       cameraType, "ctx",                        /*writable*/ false },
        } });

    // Game HUD (Core.GameHud). Global state, not a component. Keys 1..9,0 fire the "Hotbar Select" event.
    // Colors are linear 0..1 RGB.
    const DSLType hudType = bindings.registerNamespace("hud");
    bindings.registerObject({ "hud", hudType, /*sidebarTopLevel*/ true,
        {
            // count > 0 draws a stack number in the slot corner.
            { "setSlot",          T::Void, { { "slot", T::Int }, { "label", T::String }, { "count", T::Int } }, "ctx->hudSetSlot($1, $2, $3)" },
            { "setSlotCount",     T::Void, { { "slot", T::Int }, { "count", T::Int } },                        "ctx->hudSetSlotCount($1, $2)" },
            { "clearSlot",        T::Void, { { "slot", T::Int } },                                             "ctx->hudClearSlot($1)" },
            { "selectSlot",       T::Void, { { "slot", T::Int } },                                             "ctx->hudSelectSlot($1)" },
            // Hotbar draws and selects only while visible and some slot is assigned.
            { "setHotbarVisible", T::Void, { { "visible", T::Bool } },                                         "ctx->hudSetHotbarVisible($1)" },
            // Creates or updates the named bar. Value clamps to 0..maxValue.
            { "setBar",           T::Void, { { "name", T::String }, { "value", T::Float }, { "maxValue", T::Float }, { "color", vec3 } }, "ctx->hudSetBar($1, $2, $3, $4)" },
            { "removeBar",        T::Void, { { "name", T::String } },                                          "ctx->hudRemoveBar($1)" },
            { "setCounter",       T::Void, { { "name", T::String }, { "value", T::Float }, { "decimals", T::Int }, { "color", vec3 } }, "ctx->hudSetCounter($1, $2, $3, $4)" },
            { "removeCounter",    T::Void, { { "name", T::String } },                                          "ctx->hudRemoveCounter($1)" },
            { "clear",            T::Void, {},                                                                 "ctx->hudClear(0)" },
        },
        {
            { "selectedSlot", T::Int, "ctx->hudGetSelectedSlot(0)", /*writable*/ false },
        } });

    bindings.registerObject({ nullptr, T::Void, /*sidebarTopLevel*/ false,
        {
            // The format is not checked against the arguments.
            { "printf",          T::Void,  { { "format", T::String } },                                     "ctx->logf($1$*)", /*isPositionalCall*/ false, /*isVariadic*/ true },
            { "isKeyDown",       T::Bool,  { { "keyName", T::String } },                                     "(ctx->isKeyDown($1) != 0)" },
        },
        {} });

    // The cppSuffix `ScriptData*` is the generated file's own type. The ABI typedefs take `void*`. See Script/Bindings.md.
    bindings.registerEntryPoint({ "OnSpawn",         {},                                            ", ScriptData* scriptData", "REGISTER_ON_SPAWN()" });
    bindings.registerEntryPoint({ "OnDestroy",       {},                                            ", ScriptData* scriptData", "REGISTER_ON_DESTROY()" });
    bindings.registerEntryPoint({ "Update",          { { "deltaSeconds", T::Float } },              ", float deltaSeconds, ScriptData* scriptData", "REGISTER_UPDATE()" });
    bindings.registerEntryPoint({ "OnEvent",         { { "eventIdx", T::Int } },                    ", int eventIdx, ScriptData* scriptData", "REGISTER_ON_EVENT()" });
    bindings.registerEntryPoint({ "OnPhysicsEvent",  { { "begin", T::Int }, { "sensor", T::Int } }, ", Entity* other, int begin, int sensor, long long contactId, ScriptData* scriptData", "REGISTER_ON_PHYSICS_EVENT()" });
}

// ---- engine-owned script arrays (the DSL's `T[]`, see OcArray in ScriptAPI.h) ----
// Storage lives here, not in ScriptData (which holds only the handle), so a script DLL never owns heap memory across a reload.
// A handle is {index, generation}. Freeing bumps the generation, so a stale or garbage handle resolves to nothing.
namespace
{
    struct ScriptArray
    {
        oc::vector<uint8> bytes;        // elements packed raw; elemSize is fixed at first push
        oc::vector<EntityPtr> entities; // Entity elements: refcounted, so a destroyed entity reads back as null
        oc::vector<oc::string> strings; // string elements: engine-owned copies, not pointers into script .rdata
        int elemSize = 0;
        int elemKind = 0;                // the DSLType value -- decides which of the three stores is in use
        uint16 generation = 1;           // bumped on free; 0 is never a live generation, so handle 0 is always invalid
        bool live = false;
        ScriptComponent* owner = nullptr;
    };

    // Chunked, so a ScriptArray* never moves while other threads create arrays. Only allocation and the free list lock.
    // Array contents need no lock: one array is only touched by the script of its owning entity.
    constexpr uint32 kArrayChunkShift = 10;
    constexpr uint32 kArrayChunkSize  = 1u << kArrayChunkShift;
    constexpr uint32 kArrayChunkMask  = kArrayChunkSize - 1;
    constexpr uint32 kMaxScriptArrays = 1u << 16; // the handle's index field
    constexpr uint32 kArrayChunkCount = kMaxScriptArrays / kArrayChunkSize;

    oc::atomic<ScriptArray*> g_arrayChunks[kArrayChunkCount] = {};
    oc::unique_ptr<ScriptArray[]> g_arrayChunkOwners[kArrayChunkCount]; // ownership only; reads go through the atomics
    oc::vector<uint32> g_freeScriptArrays; // guarded by g_scriptArrayMutex
    uint32 g_scriptArrayCount = 0;          // guarded by g_scriptArrayMutex
    std::mutex g_scriptArrayMutex;

    constexpr int kEntityElemKind = static_cast<int>(DSLType::Entity);
    constexpr int kStringElemKind = static_cast<int>(DSLType::String);

    constexpr uint32 makeArrayHandle(uint32 index, uint16 generation) { return (index + 1u) | (uint32(generation) << 16); }
    constexpr uint32 arrayHandleIndex(uint32 handle) { return (handle & 0xFFFFu) - 1u; }
    constexpr uint16 arrayHandleGeneration(uint32 handle) { return uint16(handle >> 16); }

    // The only way a handle becomes a ScriptArray.
    ScriptArray* resolveScriptArray(uint32 handle)
    {
        if (handle == 0)
            return nullptr;
        const uint32 index = arrayHandleIndex(handle);
        if (index >= kMaxScriptArrays)
            return nullptr; // A zero low half wraps the index.
        ScriptArray* chunk = g_arrayChunks[index >> kArrayChunkShift].load(oc::memory_order_acquire);
        if (chunk == nullptr)
            return nullptr; // Unallocated chunk.
        ScriptArray& array = chunk[index & kArrayChunkMask];
        if (!array.live || array.generation != arrayHandleGeneration(handle))
            return nullptr;
        return &array;
    }

    int scriptArrayCount(const ScriptArray& array)
    {
        if (array.elemKind == kEntityElemKind)
            return static_cast<int>(array.entities.size());
        if (array.elemKind == kStringElemKind)
            return static_cast<int>(array.strings.size());
        return array.elemSize > 0 ? static_cast<int>(array.bytes.size() / array.elemSize) : 0;
    }
}

// Frees every array `owner` created. Called when the component dies or its data block is discarded.
void releaseScriptArrays(ScriptComponent& owner)
{
    for (uint32 handle : owner.ownedArrays)
        if (ScriptArray* array = resolveScriptArray(handle); array != nullptr)
        {
            array->live = false;
            ++array->generation; // any surviving copy of this handle is now stale, and resolves to nothing
            array->bytes.clear();
            array->bytes.shrink_to_fit();
            array->entities.clear();
            array->strings.clear();
            array->owner = nullptr;
            const std::lock_guard<std::mutex> lock(g_scriptArrayMutex);
            g_freeScriptArrays.push_back(arrayHandleIndex(handle));
        }
    owner.ownedArrays.clear();
}

#pragma warning(push)
#pragma warning(disable: 4190) // for glm types
extern "C" // C linkage: the cooked App-Scripts call these thunks.
{
    // ---- string literals ----
    const char* thunk_internString(const char* text)
    {
        if (text == nullptr)
            return "";
        // Node-based set: element addresses stay stable, so the returned pointer lives forever. Never erased.
        static oc::unordered_set<oc::string> interned;
        static std::shared_mutex mutex;
        {
            const std::shared_lock<std::shared_mutex> read(mutex);
            if (const auto it = interned.find(text); it != interned.end())
                return it->c_str();
        }
        const std::lock_guard<std::shared_mutex> write(mutex);
        return interned.emplace(text).first->c_str();
    }

    // ---- script arrays ----
    void thunk_arrayPush(Entity* owner, OcArray* handle, int elemKind, int elemSize, const void* value)
    {
        if (handle == nullptr || owner == nullptr || elemSize <= 0 || value == nullptr)
            return;
        ScriptArray* array = resolveScriptArray(*handle);
        if (array == nullptr)
        {
            // Handle 0 (zeroed block) or a stale handle: make a new array and write its id back through the field.
            ScriptComponent* component = getComponent<ScriptComponent>(owner);
            if (component == nullptr)
                return;
            uint32 index;
            {
                const std::lock_guard<std::mutex> lock(g_scriptArrayMutex);
                if (!g_freeScriptArrays.empty())
                {
                    index = g_freeScriptArrays.back();
                    g_freeScriptArrays.pop_back();
                }
                else
                {
                    if (g_scriptArrayCount >= kMaxScriptArrays)
                        return; // Registry full: the field stays 0 and reads as empty.
                    index = g_scriptArrayCount++;
                }
                oc::atomic<ScriptArray*>& slot = g_arrayChunks[index >> kArrayChunkShift];
                if (slot.load(oc::memory_order_relaxed) == nullptr)
                {
                    g_arrayChunkOwners[index >> kArrayChunkShift] = oc::make_unique<ScriptArray[]>(kArrayChunkSize);
                    slot.store(g_arrayChunkOwners[index >> kArrayChunkShift].get(), oc::memory_order_release);
                }
            }
            array = &g_arrayChunks[index >> kArrayChunkShift].load(oc::memory_order_acquire)[index & kArrayChunkMask];
            array->live = true;
            array->elemSize = elemSize;
            array->elemKind = elemKind;
            array->owner = component;
            *handle = makeArrayHandle(index, array->generation);
            component->ownedArrays.push_back(*handle);
        }
        // The caller's bytes are in its own representation. Entity and string elements convert to engine-owned storage.
        if (array->elemKind == kEntityElemKind)
            array->entities.emplace_back(*static_cast<Entity* const*>(value));
        else if (array->elemKind == kStringElemKind)
        {
            const char* text = *static_cast<const char* const*>(value);
            array->strings.emplace_back(text != nullptr ? text : "");
        }
        else
        {
            array->bytes.resize(array->bytes.size() + array->elemSize);
            std::memcpy(array->bytes.data() + array->bytes.size() - array->elemSize, value, array->elemSize);
        }
    }

    // A POD element's address. Entity and string arrays have none, so they return null.
    static void* scriptArrayElemAt(ScriptArray* array, int index, int elemSize)
    {
        if (array == nullptr || index < 0 || elemSize <= 0 || array->elemSize != elemSize
            || array->elemKind == kEntityElemKind || array->elemKind == kStringElemKind
            || index >= scriptArrayCount(*array))
            return nullptr;
        return array->bytes.data() + static_cast<size_t>(index) * elemSize;
    }

    // Entity and string elements only. A POD array reaching this reads as a miss.
    int thunk_arrayViewGet(void* view, int index, int elemSize, void* outValue)
    {
        ScriptArray* array = static_cast<ScriptArray*>(view);
        if (array == nullptr || outValue == nullptr || index < 0 || index >= scriptArrayCount(*array))
            return 0;
        if (array->elemKind == kEntityElemKind)
        {
            // A dead entity reads as a miss, the same as an out-of-range index.
            Entity* entity = array->entities[index].get();
            if (entity == nullptr)
                return 0;
            *static_cast<Entity**>(outValue) = entity;
            return 1;
        }
        if (array->elemKind == kStringElemKind)
        {
            // Valid until this array is next mutated.
            *static_cast<const char**>(outValue) = array->strings[index].c_str();
            return 1;
        }
        return 0;
    }

    void thunk_arrayViewSet(void* view, int index, int elemSize, const void* value)
    {
        ScriptArray* array = static_cast<ScriptArray*>(view);
        if (array == nullptr || value == nullptr || index < 0 || index >= scriptArrayCount(*array))
            return;
        if (array->elemKind == kEntityElemKind)
            array->entities[index] = EntityPtr(*static_cast<Entity* const*>(value));
        else if (array->elemKind == kStringElemKind)
        {
            const char* text = *static_cast<const char* const*>(value);
            array->strings[index] = text != nullptr ? text : "";
        }
    }

    int thunk_arrayGet(OcArray handle, int index, int elemSize, void* outValue)
    {
        return thunk_arrayViewGet(resolveScriptArray(handle), index, elemSize, outValue);
    }

    void thunk_arraySet(OcArray handle, int index, int elemSize, const void* value)
    {
        thunk_arrayViewSet(resolveScriptArray(handle), index, elemSize, value);
    }

    // POD element storage for a foreach. A mismatched element size reads as an empty array.
    OcArraySpan thunk_arraySpan(OcArray handle, int elemSize)
    {
        const ScriptArray* array = resolveScriptArray(handle);
        if (array == nullptr || array->elemKind == kEntityElemKind || array->elemKind == kStringElemKind
            || array->elemSize != elemSize || elemSize <= 0 || array->bytes.empty())
            return OcArraySpan{ nullptr, 0 };
        return OcArraySpan{ const_cast<uint8*>(array->bytes.data()), static_cast<int>(array->bytes.size() / elemSize) };
    }

    void* thunk_arrayElem(OcArray handle, int index, int elemSize)
    {
        return scriptArrayElemAt(resolveScriptArray(handle), index, elemSize);
    }

    void* thunk_arrayViewElem(void* view, int index, int elemSize)
    {
        return scriptArrayElemAt(static_cast<ScriptArray*>(view), index, elemSize);
    }

    // Safe to hold across a loop body: ScriptArray storage never moves, and a freed slot reads back empty.
    void* thunk_arrayResolve(OcArray handle) { return resolveScriptArray(handle); }

    int thunk_arrayViewCount(void* view)
    {
        const ScriptArray* array = static_cast<const ScriptArray*>(view);
        return array != nullptr ? scriptArrayCount(*array) : 0;
    }

    void thunk_arrayRemoveAt(OcArray handle, int index)
    {
        ScriptArray* array = resolveScriptArray(handle);
        if (array == nullptr || index < 0 || index >= scriptArrayCount(*array))
            return;
        if (array->elemKind == kEntityElemKind)
            array->entities.erase(array->entities.begin() + index);
        else if (array->elemKind == kStringElemKind)
            array->strings.erase(array->strings.begin() + index);
        else
        {
            const auto first = array->bytes.begin() + static_cast<size_t>(index) * array->elemSize;
            array->bytes.erase(first, first + array->elemSize);
        }
    }

    int thunk_arrayCount(OcArray handle)
    {
        const ScriptArray* array = resolveScriptArray(handle);
        return array != nullptr ? scriptArrayCount(*array) : 0;
    }

    void thunk_arrayClear(OcArray handle)
    {
        if (ScriptArray* array = resolveScriptArray(handle); array != nullptr)
        {
            array->bytes.clear();
            array->entities.clear();
            array->strings.clear();
        }
    }

    // ---- context thunks ----
    void thunk_log(const char* message) { Log::info(message ? message : ""); }
    void thunk_logf(const char* message, ...) 
    {
        va_list args;
        va_start(args, message);
        int size_s = std::snprintf(nullptr, 0, message, args) + 1;
		if (size_s <= 0) { va_end(args); return; }
		size_t size = static_cast<size_t>(size_s);
		oc::string formattedString(size, '\0');
		std::vsnprintf(&formattedString[0], size, message, args);
        Log::info(formattedString);
        va_end(args);
    }

    void thunk_vlogf(const char* fmt, va_list ap)
    {
        if (!fmt) return;
        va_list ap2; va_copy(ap2, ap);
        const int n = std::vsnprintf(nullptr, 0, fmt, ap2); va_end(ap2);
        if (n < 0) return;
        oc::string s(static_cast<size_t>(n) + 1, '\0');
        std::vsnprintf(&s[0], s.size(), fmt, ap);
        s.resize(static_cast<size_t>(n));
        Log::info(s);
    }

    int thunk_isKeyDown(const char* keyName)
    {
        const bool* keys = SDL_GetKeyboardState(nullptr);
        return (keys && keyName) ? (keys[scancodeFromName(keyName)] ? 1 : 0) : 0;
    }

    void thunk_spawnPointLight(glm::vec3 position, float range, glm::vec3 color, float intensity)
    {
        if (!Globals::rendererVK.isInitialized()) // Headless server: no renderer.
            return;
        Globals::rendererVK.addLightInfo(PointLight(position, range, color, intensity));
    }

    void thunk_setSun(glm::vec3 direction, glm::vec3 color, float intensity)
    {
        if (!Globals::rendererVK.isInitialized())
            return;
        Globals::rendererVK.setSunLight(direction, color, intensity);
    }

    // Queued for the main thread. Returns null, so `ifexist` takes the miss branch.
    Entity* thunk_spawnEntity(const char* assetPath, glm::vec3 position)
    {
        if (!assetPath) return nullptr;
        Globals::scriptEvents.addSpawnRequest(assetPath, position);
        return nullptr;
    }

    void thunk_destroyEntity(Entity* e)
    {
        Globals::scriptEvents.addDestroyRequest(EntityPtr(e));
    }

    const char* thunk_entityGetName(Entity* e) { return e->getName(); }

    int thunk_entityGetEnabled(Entity* en) { return en->isEnabled() ? 1 : 0; }
    int thunk_entityGetChildCount(Entity* en)
    {
        if (SceneComponent* sc = getComponent<SceneComponent>(en))
			return (int)sc->children.size();
        return 0;
    }
    float thunk_entityGetBoundsRadius(Entity* en)
    {
		if (RenderComponent* rc = getComponent<RenderComponent>(en))
			return rc->node.getWorldBounds().radius;
        return 0.0f;
    }

    void thunk_entitySetEnabled(Entity* en, int enabled)              { en->setEnabled(enabled != 0); }
    void thunk_entitySetAnimFloat(Entity* en, const char* p, float v) { if (AnimatorComponent* ac = getComponent<AnimatorComponent>(en)) ac->stateMachine.setFloat(p, v); }
    void thunk_entitySetAnimBool(Entity * en, const char* p, int v)   { if (AnimatorComponent* ac = getComponent<AnimatorComponent>(en)) ac->stateMachine.setBool(p, v != 0); }
    void thunk_entitySetAnimTrigger(Entity* en, const char* p)        { if (AnimatorComponent* ac = getComponent<AnimatorComponent>(en)) ac->stateMachine.setTrigger(p); }

    // ---- physics thunks ----
    PhysicsComponent* physicsOf(Entity* en)
    {
        if (!en)
            return nullptr;
        PhysicsComponent* pc = getComponent<PhysicsComponent>(en);
        return (pc->body.isValid()) ? pc : nullptr;
    }

    // Scripts tick on worker threads, and a box3d write can wake a body (main thread only). All box3d writes
    // queue through PhysicsWorld and apply at the next physics.update(). Reads see pre-write values until then.
    void thunk_physicsSetGravity(glm::vec3 gravity) { Globals::physics.queueSetGravity(gravity); }

    int thunk_physicsRayCast(glm::vec3 origin, glm::vec3 translation, glm::vec3* outPoint, glm::vec3* outNormal, float* outFraction)
    {
        const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(origin, translation);
        if (outPoint)    *outPoint = hit.point;
        if (outNormal)   *outNormal = hit.normal;
        if (outFraction) *outFraction = hit.fraction;
        return hit.hit ? 1 : 0;
    }

    float thunk_physicsRayCastDistance(glm::vec3 origin, glm::vec3 dir, float maxDist)
    {
        const glm::vec3 translation = glm::normalize(dir) * maxDist;
        const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(origin, translation);
        return hit.hit ? hit.fraction * maxDist : maxDist;
    }

    int thunk_physicsContactGetPoint(long long contactId, glm::vec3* outPoint, glm::vec3* outNormal)
    {
        glm::vec3 point(0.0f), normal(0.0f);
        if (!Globals::physics.getContactPoint(contactId, point, normal))
            return 0;
        if (outPoint)  *outPoint = point;
        if (outNormal) *outNormal = normal;
        return 1;
    }

    int thunk_spatialQueryRadius(glm::vec3 position, float radius, Entity** outEntities, int maxOut)
    {
        if (!outEntities || maxOut <= 0)
            return 0;
        int count = 0; // Writes into the caller's array. No scratch.
        Globals::spatialIndex.forEachInSphere(glm::dvec3(position), radius, SpatialLayer_Render, [&](uint64 user)
        {
            if (count < maxOut)
                outEntities[count++] = reinterpret_cast<Entity*>(user);
        });
        return count;
    }

    // ---- radius query results ----
    // Thread-local ring of result buffers, handed out by generation-tagged handle. Queries nest, so each takes a slot.
    // A handle older than kQueryRingSize further queries reads as EMPTY, never as another query's results.
    // No thunk may wait: a foreach must not resume on another thread.
    constexpr uint32 kQueryRingSize = 8;

    struct ScriptQueryFrame
    {
        oc::vector<uint64> results;
        uint32 generation = 0;
    };

    // Handle = generation * ringSize + slot. Generations start at 1, so handle 0 is never valid.
    ScriptQueryFrame* queryRing()
    {
        thread_local ScriptQueryFrame frames[kQueryRingSize];
        return frames;
    }

    ScriptQueryFrame* queryFrameFor(int handle)
    {
        if (handle <= 0)
            return nullptr;
        ScriptQueryFrame& frame = queryRing()[static_cast<uint32>(handle) % kQueryRingSize];
        return (frame.generation == static_cast<uint32>(handle) / kQueryRingSize) ? &frame : nullptr;
    }

    int thunk_worldQueryRadius(glm::vec3 position, float radius)
    {
        thread_local uint32 nextSlot = 0;
        const ThreadLocalScope tlsPin; // Pins this thread's ring slot across the query.
        const uint32 slot = nextSlot++ % kQueryRingSize;
        ScriptQueryFrame& frame = queryRing()[slot];
        ++frame.generation; // retires any handle still pointing at this slot
        frame.results.clear();
        if (radius > 0.0f)
            Globals::spatialIndex.querySphere(glm::dvec3(position), radius, SpatialLayer_Render, frame.results);
        return static_cast<int>(frame.generation * kQueryRingSize + slot);
    }

    int thunk_worldQueryCount(int handle)
    {
        const ScriptQueryFrame* frame = queryFrameFor(handle);
        return frame != nullptr ? static_cast<int>(frame->results.size()) : 0;
    }

    Entity* thunk_worldQueryResultAt(int handle, int index)
    {
        const ScriptQueryFrame* frame = queryFrameFor(handle);
        if (frame == nullptr || index < 0 || index >= static_cast<int>(frame->results.size()))
            return nullptr;
        return reinterpret_cast<Entity*>(frame->results[index]);
    }

    Entity* thunk_spatialGetNearestEntity(glm::vec3 position, float maxRadius, Entity* exclude)
    {
        return reinterpret_cast<Entity*>(Globals::spatialIndex.queryNearest(
            glm::dvec3(position), maxRadius, SpatialLayer_Render, reinterpret_cast<uint64>(exclude)));
    }

    void thunk_sendEvent(const char* eventName)
    {
        if (eventName)
            Globals::scriptEvents.fireEvent(eventName);
    }
    void thunk_sendNetworkEvent(const char* eventName)
    {
        // Worker-safe: the network half only queues. NetworkManager::send drains it on the main thread.
        if (eventName)
            Globals::networkManager.fireNetworkEvent(eventName);
    }
    void thunk_sendNetworkEventFrom(Entity* sender, const char* eventName)
    {
        if (eventName)
            Globals::networkManager.fireNetworkEvent(eventName, {}, sender);
    }
    unsigned int thunk_networkEventSender()
    {
        return Globals::networkManager.currentEventSender();
    }
    void thunk_sendEventToEntity(Entity* en, const char* eventName)
    {
        if (!en || !eventName)
            return;
        if (ScriptComponent* sc = getComponent<ScriptComponent>(en))
            sc->fireEvent(*en, eventName);
    }

    // ---- force field ----
    void* thunk_entityGetForceComponent(Entity* en) { return en ? getComponent<ForceComponent>(en) : nullptr; }
    ForceComponent* asForce(void* p) { return static_cast<ForceComponent*>(p); }

    float thunk_forceGetOutput(void* p)       { return asForce(p)->emitter.getOutput(); }
    float thunk_forceGetReach(void* p)        { return asForce(p)->emitter.getReach(); }
    float thunk_forceGetFocus(void* p)        { return asForce(p)->emitter.getFocus(); }
    float thunk_forceGetDistribution(void* p) { return asForce(p)->emitter.getDistribution(); }
    float thunk_forceGetWidth(void* p)        { return asForce(p)->emitter.getWidth(); }
    int   thunk_forceGetTeam(void* p)         { return int(asForce(p)->emitter.getTeam()); }
    glm::vec3 thunk_forceGetAppliedForce(void* p) { return asForce(p)->emitter.getAppliedForce(); }
    float thunk_forceGetPressure(void* p)     { return asForce(p)->emitter.getPressure(); }
    glm::vec3 thunk_forceGetLocalDirection(void* p) { return asForce(p)->localDirection; }
    glm::vec3 thunk_forceGetLocalOffset(void* p)    { return asForce(p)->localOffset; }
    int   thunk_forceGetCentered(void* p)           { return asForce(p)->centered ? 1 : 0; }

    void thunk_forceSetOutput(void* p, float v)       { asForce(p)->emitter.setOutput(v); }
    void thunk_forceSetReach(void* p, float v)        { asForce(p)->emitter.setReach(v); }
    void thunk_forceSetFocus(void* p, float v)        { asForce(p)->emitter.setFocus(v); }
    void thunk_forceSetDistribution(void* p, float v) { asForce(p)->emitter.setDistribution(v); }
    void thunk_forceSetWidth(void* p, float v)        { asForce(p)->emitter.setWidth(v); }
    void thunk_forceSetTeam(void* p, int v)           { asForce(p)->emitter.setTeam(uint32(glm::max(v, 0))); }
    void thunk_forceSetLocalOffset(void* p, glm::vec3 v) { asForce(p)->localOffset = v; }
    void thunk_forceSetCentered(void* p, int v)       { asForce(p)->centered = (v != 0); }

    void thunk_forceSetLocalDirection(void* p, glm::vec3 v)
    {
        // Stored as a unit axis, as at spawn.
        const float len2 = glm::dot(v, v);
        asForce(p)->localDirection = len2 > 1e-12f ? v * glm::inversesqrt(len2) : glm::vec3(0.0f, 0.0f, -1.0f);
    }

    // ---- game components ----
    // Null-checked: unlike self.* (require-gated), these handles also arrive from cross-entity expressions.
    void* thunk_entityGetGameUnitComponent(Entity* en) { return en ? getComponent<GameUnitComponent>(en) : nullptr; }
    GameUnitComponent* asGameUnit(void* p) { return static_cast<GameUnitComponent*>(p); }
    float thunk_gameUnitGetHealth(void* p)    { return p ? asGameUnit(p)->health : 0.0f; }
    void  thunk_gameUnitSetHealth(void* p, float v) { if (p) asGameUnit(p)->health = glm::clamp(v, 0.0f, asGameUnit(p)->healthMax); }
    float thunk_gameUnitGetHealthMax(void* p) { return p ? asGameUnit(p)->healthMax : 0.0f; }
    float thunk_gameUnitGetEnergy(void* p)    { return p ? asGameUnit(p)->energy : 0.0f; }
    void  thunk_gameUnitSetEnergy(void* p, float v) { if (p) asGameUnit(p)->energy = glm::clamp(v, 0.0f, asGameUnit(p)->energyMax); }
    float thunk_gameUnitGetEnergyMax(void* p) { return p ? asGameUnit(p)->energyMax : 0.0f; }
    int   thunk_gameUnitGetTeam(void* p)      { return p ? int(asGameUnit(p)->team) : 0; }
    int   thunk_gameUnitIsCollapsed(void* p)  { return p && asGameUnit(p)->collapsed ? 1 : 0; }
    void  thunk_gameUnitDamage(void* p, float v) { if (p) asGameUnit(p)->damage(v); }
    void  thunk_gameUnitSetTarget(void* p, glm::vec3 v) { if (!p) return; asGameUnit(p)->targetPos = v; asGameUnit(p)->hasTarget = true; asGameUnit(p)->targetLocked = true; }
    void  thunk_gameUnitClearTarget(void* p)  { if (!p) return; asGameUnit(p)->targetLocked = false; asGameUnit(p)->hasTarget = false; }
    glm::vec3 thunk_gameUnitGetTarget(void* p) { return p ? asGameUnit(p)->targetPos : glm::vec3(0.0f); }
    int   thunk_gameUnitHasTarget(void* p)    { return p && asGameUnit(p)->hasTarget ? 1 : 0; }
    void  thunk_gameUnitSetMoveSpeed(void* p, float v) { if (p) asGameUnit(p)->moveSpeed = glm::max(v, 0.0f); }
    float thunk_gameUnitGetMoveSpeed(void* p) { return p ? asGameUnit(p)->moveSpeed : 0.0f; }

    void* thunk_entityGetGameStructureComponent(Entity* en) { return en ? getComponent<GameStructureComponent>(en) : nullptr; }
    GameStructureComponent* asGameStructure(void* p) { return static_cast<GameStructureComponent*>(p); }
    float thunk_gameStructureGetHealth(void* p)    { return p ? asGameStructure(p)->health : 0.0f; }
    void  thunk_gameStructureSetHealth(void* p, float v) { if (p) asGameStructure(p)->health = glm::clamp(v, 0.0f, asGameStructure(p)->healthMax); }
    float thunk_gameStructureGetHealthMax(void* p) { return p ? asGameStructure(p)->healthMax : 0.0f; }
    int   thunk_gameStructureGetTeam(void* p)      { return p ? int(asGameStructure(p)->team) : 0; }
    int   thunk_gameStructureIsBlueprint(void* p)  { return p && asGameStructure(p)->blueprint ? 1 : 0; }
    void  thunk_gameStructureDamage(void* p, float v) { if (p) asGameStructure(p)->damage(v); }

    void* thunk_entityGetGameProjectileComponent(Entity* en) { return en ? getComponent<GameProjectileComponent>(en) : nullptr; }
    int   thunk_gameProjectileGetTeam(void* p) { return p ? int(static_cast<GameProjectileComponent*>(p)->team) : 0; }
    float thunk_gameProjectileGetAge(void* p)  { return p ? static_cast<GameProjectileComponent*>(p)->age : 0.0f; }

    // ---- light component ----
    // find() bounds-checks: a bad index reads defaults and writes nothing.
    void* thunk_entityGetLightComponent(Entity* en) { return en ? getComponent<LightComponent>(en) : nullptr; }
    LightComponent::LightDesc* asLightDesc(void* p, int index)
    {
        LightComponent* lc = static_cast<LightComponent*>(p);
        return index >= 0 ? lc->find(size_t(index)) : nullptr;
    }

    int thunk_lightGetCount(void* p) { return int(static_cast<LightComponent*>(p)->lights.size()); }

    // lightSetAt is the one write path (the DSL's `ref` write-back and the Set Light node). All clamps live there.
    int thunk_lightGetAt(void* p, int i, OcLight* out)
    {
        LightComponent::LightDesc* d = asLightDesc(p, i);
        if (!d || !out)
            return 0;
        out->color = d->color;
        out->intensity = d->intensity;
        out->range = d->range;
        out->offset = d->offset;
        out->direction = d->direction;
        out->coneAngle = d->coneAngle;
        out->edgeSoftness = d->edgeSoftness;
        out->width = d->width;
        out->height = d->height;
        out->length = d->length;
        out->rotation = d->rotation;
        out->enabled = d->enabled;
        return 1;
    }
    void thunk_lightSetAt(void* p, int i, const OcLight* v)
    {
        LightComponent::LightDesc* d = asLightDesc(p, i);
        if (!d || !v)
            return;
        d->color = glm::max(v->color, glm::vec3(0.0f));
        d->intensity = glm::max(v->intensity, 0.0f);
        d->range = glm::max(v->range, 0.0f);
        d->offset = v->offset;
        const float len2 = glm::dot(v->direction, v->direction);
        d->direction = len2 > 1e-12f ? v->direction * glm::inversesqrt(len2) : glm::vec3(0.0f, 0.0f, -1.0f);
        d->coneAngle = glm::clamp(v->coneAngle, 0.0f, 89.0f);
        d->edgeSoftness = glm::clamp(v->edgeSoftness, 0.001f, 1.0f);
        d->width = glm::max(v->width, 0.001f);
        d->height = glm::max(v->height, 0.001f);
        d->length = glm::max(v->length, 0.001f);
        d->rotation = v->rotation;
        d->enabled = v->enabled;
    }

    // ---- scene component ----
    SceneComponent* asScene(void* p) { return static_cast<SceneComponent*>(p); }
    void* thunk_entityGetSceneComponent(Entity* en) { return en ? getComponent<SceneComponent>(en) : nullptr; }

    int thunk_sceneGetChildCount(void* p) { return (int)asScene(p)->children.size(); }
    Entity* thunk_sceneFindChild(void* p, const char* name)
    {
        SceneComponent* sc = asScene(p);
        if (!name) return nullptr;
        for (const EntityPtr& child : sc->children)
            if (oc::string_view(child->getName()) == name)
                return child.get();
        return nullptr;
    }
    Entity* thunk_sceneGetChildAt(void* p, int index)
    {
        SceneComponent* sc = asScene(p);
        if (index >= 0 && index < (int)sc->children.size())
            return sc->children[index].get();
        return nullptr;
    }

    void thunk_sceneAddChild(void* p, Entity* child)
    {
        SceneComponent* sc = asScene(p);
        if (!child) return;
        Entity* parent = sc->getEntity();
        if (child->getParent() != parent) return;
        Globals::scriptEvents.addReparentRequest(EntityPtr(child), EntityPtr(parent));
    }

    void thunk_sceneRemoveChild(void* p, Entity* child)
    {
        SceneComponent* sc = asScene(p);
        if (!child) return;
        Entity* parent = sc->getEntity();
        if (child->getParent() != parent) return;
        Globals::scriptEvents.addReparentRequest(EntityPtr(child), EntityPtr(nullptr));
    }

    void thunk_sceneRemoveChildAt(void* p, int index)
    {
        thunk_sceneRemoveChild(p, thunk_sceneGetChildAt(p, index));
    }

    // ---- physics component ----
    void* thunk_entityGetPhysicsComponent(Entity* en) { return physicsOf(en); }

    int thunk_physicsIsAwake(void* p) 
    { 
        return static_cast<PhysicsComponent*>(p)->body.isAwake() ? 1 : 0;
    }

    glm::vec3 thunk_physicsGetVelocity(void* p) 
    { 
        return static_cast<PhysicsComponent*>(p)->body.getLinearVelocity(); 
    }

    void thunk_physicsSetVelocity(void* p, glm::vec3 v)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetLinearVelocity, v);
    }

    void thunk_physicsApplyImpulse(void* p, glm::vec3 v)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::ApplyImpulse, v);
    }

    void thunk_physicsTeleport(void* p, glm::vec3 position, glm::vec3 eulerDeg)
    {
        PhysicsComponent* pc = static_cast<PhysicsComponent*>(p);
        Globals::physics.teleportBody(pc->body, position, glm::quat(glm::radians(eulerDeg)));
    }

    // Thunks on a body that was never created or is destroyed degrade to a no-op or zero.
    glm::vec3 thunk_physicsGetAngularVelocity(void* p)
    {
        PhysicsComponent* pc = static_cast<PhysicsComponent*>(p);
        return (pc->body.isValid()) ? pc->body.getAngularVelocity() : glm::vec3(0.0f);
    }

    void thunk_physicsSetAngularVelocity(void* p, glm::vec3 radiansPerSecond)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetAngularVelocity, radiansPerSecond);
    }

    void thunk_physicsApplyImpulseAtPoint(void* p, glm::vec3 impulse, glm::vec3 worldPoint)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::ApplyImpulseAtPoint, impulse, worldPoint);
    }

    void thunk_physicsApplyAngularImpulse(void* p, glm::vec3 impulse)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::ApplyAngularImpulse, impulse);
    }

    void thunk_physicsApplyForce(void* p, glm::vec3 force)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::ApplyForce, force);
    }

    void thunk_physicsApplyForceAtPoint(void* p, glm::vec3 force, glm::vec3 worldPoint)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::ApplyForceAtPoint, force, worldPoint);
    }

    void thunk_physicsApplyTorque(void* p, glm::vec3 torque)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::ApplyTorque, torque);
    }

    float thunk_physicsGetMass(void* p)
    {
        PhysicsComponent* pc = static_cast<PhysicsComponent*>(p);
        return (pc->body.isValid()) ? pc->body.getMass() : 0.0f;
    }

    glm::vec3 thunk_physicsGetCenterOfMass(void* p)
    {
        PhysicsComponent* pc = static_cast<PhysicsComponent*>(p);
        return (pc->body.isValid()) ? pc->body.getCenterOfMass() : glm::vec3(0.0f);
    }

    glm::vec3 thunk_physicsGetPointVelocity(void* p, glm::vec3 worldPoint)
    {
        PhysicsComponent* pc = static_cast<PhysicsComponent*>(p);
        return (pc->body.isValid()) ? pc->body.getPointVelocity(worldPoint) : glm::vec3(0.0f);
    }

    glm::vec3 thunk_physicsGetPosition(void* p)
    {
        PhysicsComponent* pc = static_cast<PhysicsComponent*>(p);
        return (pc->body.isValid()) ? pc->body.getPosition() : glm::vec3(0.0f);
    }

    float thunk_physicsGetGravityScale(void* p)
    {
        PhysicsComponent* pc = static_cast<PhysicsComponent*>(p);
        return (pc->body.isValid()) ? pc->body.getGravityScale() : 0.0f;
    }

    void thunk_physicsSetGravityScale(void* p, float scale)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetGravityScale, glm::vec3(scale, 0.0f, 0.0f));
    }

    float thunk_physicsGetLinearDamping(void* p)
    {
        PhysicsComponent* pc = static_cast<PhysicsComponent*>(p);
        return (pc->body.isValid()) ? pc->body.getLinearDamping() : 0.0f;
    }

    void thunk_physicsSetLinearDamping(void* p, float damping)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetLinearDamping, glm::vec3(damping, 0.0f, 0.0f));
    }

    float thunk_physicsGetAngularDamping(void* p)
    {
        PhysicsComponent* pc = static_cast<PhysicsComponent*>(p);
        return (pc->body.isValid()) ? pc->body.getAngularDamping() : 0.0f;
    }

    void thunk_physicsSetAngularDamping(void* p, float damping)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetAngularDamping, glm::vec3(damping, 0.0f, 0.0f));
    }

    void thunk_physicsSetAwake(void* p, int awake)
    {
        if (PhysicsComponent* pc = static_cast<PhysicsComponent*>(p); pc->body.isValid())
            Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetAwake, glm::vec3(awake != 0 ? 1.0f : 0.0f, 0.0f, 0.0f));
    }

    // ---- render component ----
    // The offset is the component's localTransform. updateTree composes it onto the entity every frame,
    // so the node transform itself is not exposed.
    void* thunk_entityGetRenderComponent(Entity* en) { return en ? getComponent<RenderComponent>(en) : nullptr; }

    float thunk_renderGetBoundsRadius(void* p)
    {
        const RenderComponent* rc = static_cast<const RenderComponent*>(p);
        return rc->node.isValid() ? rc->node.getWorldBounds().radius : 0.0f;
    }

    glm::vec3 thunk_renderGetBoundsCenter(void* p)
    {
        const RenderComponent* rc = static_cast<const RenderComponent*>(p);
        return rc->node.isValid() ? rc->node.getWorldBounds().pos : glm::vec3(0.0f);
    }

    // The owning entity, from the inline layout. Only Scene can sit between the entity header and the Render slot.
    static const Entity* entityOfRender(const RenderComponent* rc)
    {
        const uint8* p = reinterpret_cast<const uint8*>(rc);
        const Entity* noScene = reinterpret_cast<const Entity*>(p - EntityComponentDetail::entityBaseOffset);
        constexpr uint16 renderBit = 1 << EComponentID_Render, sceneBit = 1 << EComponentID_Scene;
        if ((noScene->getTypeBits() & (renderBit | sceneBit)) == renderBit)
            return noScene;
        return reinterpret_cast<const Entity*>(p - EntityComponentDetail::entityBaseOffset - EntityComponentDetail::inlineSizes[EComponentID_Scene]);
    }

    int thunk_renderIsVisible(void* p)
    {
        const Entity* entity = entityOfRender(static_cast<const RenderComponent*>(p));
        const Entity* cullOwner = entity->getCullOwner(); // CullMode RootOnly: the covering root's entry
        if (!cullOwner)
            return entity->getCullMode() == EEntityCullMode::None ? 1 : 0; // None is never culled
        return Globals::spatialIndex.isVisible(cullOwner->getSpatialEntry().handle()) ? 1 : 0;
    }

    int thunk_renderIsSkinned(void* p)
    {
        const RenderComponent* rc = static_cast<const RenderComponent*>(p);
        return (rc->node.isValid() && rc->node.isSkinned()) ? 1 : 0;
    }

    glm::vec3 thunk_renderGetOffsetPos(void* p)
    {
        return static_cast<const RenderComponent*>(p)->localTransform.pos;
    }

    float thunk_renderGetOffsetScale(void* p)
    {
        return static_cast<const RenderComponent*>(p)->localTransform.scale;
    }

    glm::quat thunk_renderGetOffsetRot(void* p)
    {
        return static_cast<const RenderComponent*>(p)->localTransform.quat;
    }

    void thunk_renderSetOffsetPos(void* p, glm::vec3 position)
    {
        static_cast<RenderComponent*>(p)->localTransform.pos = position;
    }

    void thunk_renderSetOffsetScale(void* p, float scale)
    {
        static_cast<RenderComponent*>(p)->localTransform.scale = scale;
    }

    void thunk_renderSetOffsetRot(void* p, glm::quat rotation)
    {
        static_cast<RenderComponent*>(p)->localTransform.quat = glm::normalize(rotation);
    }

    // ---- particle component ----
    void* thunk_entityGetParticleComponent(Entity* en) { return en ? getComponent<ParticleComponent>(en) : nullptr; }

    void thunk_particleBurst(void* p)
    {
        if (ParticleComponent* pc = static_cast<ParticleComponent*>(p); pc->effect.isValid())
            pc->effect.burst();
    }

    int thunk_particleGetEmitting(void* p)
    {
        return static_cast<const ParticleComponent*>(p)->effect.isEmitting() ? 1 : 0;
    }

    void thunk_particleSetEmitting(void* p, int emitting)
    {
        if (ParticleComponent* pc = static_cast<ParticleComponent*>(p); pc->effect.isValid())
            pc->effect.setEmitting(emitting != 0);
    }

    // ---- audio component ----
    void* thunk_entityGetAudioComponent(Entity* en) { return en ? getComponent<AudioComponent>(en) : nullptr; }

    void thunk_audioTrigger(void* p, Entity* en, const char* alias, int overrideMask, glm::vec3 position, float volume, float pitch)
    {
        AudioComponent* ac = static_cast<AudioComponent*>(p);
        if (!en || !alias)
            return;
        AudioComponent::TriggerOverrides overrides;
        if (overrideMask & 1) overrides.position = position;
        if (overrideMask & 2) overrides.volume = volume;
        if (overrideMask & 4) overrides.pitch = pitch;
        ac->trigger(*en, alias, overrides);
    }

    void thunk_audioStop(void* p, const char* alias)
    {
        static_cast<AudioComponent*>(p)->stopSound(alias ? alias : "");
    }

    // ---- animator component ----
    // Everything routes through the state machine: a script sets parameters and the graph decides what plays.
    AnimStateMachine* animatorMachineOf(void* p)
    {
        AnimatorComponent* ac = static_cast<AnimatorComponent*>(p);
        return ac->hasStateMachine ? &ac->stateMachine : nullptr;
    }

    void* thunk_entityGetAnimatorComponent(Entity* en) { return en ? getComponent<AnimatorComponent>(en) : nullptr; }

    void thunk_animatorSetFloat(void* p, const char* name, float value)
    {
        if (AnimStateMachine* sm = animatorMachineOf(p); sm != nullptr && name != nullptr)
            sm->setFloat(name, value);
    }

    void thunk_animatorSetBool(void* p, const char* name, int value)
    {
        if (AnimStateMachine* sm = animatorMachineOf(p); sm != nullptr && name != nullptr)
            sm->setBool(name, value != 0);
    }

    void thunk_animatorSetTrigger(void* p, const char* name)
    {
        if (AnimStateMachine* sm = animatorMachineOf(p); sm != nullptr && name != nullptr)
            sm->setTrigger(name);
    }

    float thunk_animatorGetFloat(void* p, const char* name)
    {
        AnimStateMachine* sm = animatorMachineOf(p);
        return (sm != nullptr && name != nullptr) ? sm->getFloat(name) : 0.0f;
    }

    int thunk_animatorGetBool(void* p, const char* name)
    {
        AnimStateMachine* sm = animatorMachineOf(p);
        return (sm != nullptr && name != nullptr && sm->getBool(name)) ? 1 : 0;
    }

    const char* thunk_animatorGetStateName(void* p)
    {
        // Valid until the graph is rebuilt, as for entityGetName.
        AnimStateMachine* sm = animatorMachineOf(p);
        return sm != nullptr ? sm->getCurrentStateName().c_str() : "";
    }

    float thunk_animatorGetTimeInState(void* p)
    {
        AnimStateMachine* sm = animatorMachineOf(p);
        return sm != nullptr ? sm->getTimeInState() : 0.0f;
    }

    float thunk_animatorGetSpeed(void* p)
    {
        return static_cast<const AnimatorComponent*>(p)->resolvePlaybackSpeed();
    }

    int thunk_animatorGetEnabled(void* p)
    {
        return static_cast<const AnimatorComponent*>(p)->enabled ? 1 : 0;
    }

    void thunk_animatorSetEnabled(void* p, int enabled)
    {
        static_cast<AnimatorComponent*>(p)->enabled = enabled != 0;
    }

    // ---- randomness ----
    // Lives here, not in a script DLL, so a hot-reload does not restart the sequence. One generator per thread:
    // scripts tick in parallel, and a shared std::mt19937 is a data race.
    extern "C++" std::mt19937& scriptRng() // A helper, not a thunk: C++ linkage inside the extern "C" block
    {
        static oc::atomic<uint32> nextSeed{ 0x5eed5eedu };
        thread_local std::mt19937 rng(nextSeed.fetch_add(0x9e3779b9u, oc::memory_order_relaxed));
        return rng;
    }

    float thunk_randomFloat(float minValue, float maxValue)
    {
        if (!(minValue < maxValue))
            return minValue; // Empty or inverted range.
        return std::uniform_real_distribution<float>(minValue, maxValue)(scriptRng());
    }

    // ---- world ----
    OcRayHit thunk_worldRayCast(glm::vec3 origin, glm::vec3 direction, float maxDistance)
    {
        OcRayHit out{};
        const float len = glm::length(direction);
        if (len <= 0.0f || maxDistance <= 0.0f)
            return out; // Degenerate ray: a miss, no assert.
        const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(origin, (direction / len) * maxDistance);
        if (!hit.hit)
            return out;
        out.hit = 1;
        out.point = hit.point;
        out.normal = hit.normal;
        out.distance = hit.fraction * maxDistance;
        return out;
    }

    glm::vec3 thunk_worldGetSunDirection(int) { return Globals::rendererVK.getSkyParams().sunDirection; }

    Entity* thunk_worldFindRootEntity(const char* displayName)
    {
        if (!displayName) return nullptr;
        // Linear: the root list is short. Unnamed entities never match.
        for (const EntityPtr& root : Globals::world.rootEntities())
            if (const char* name = root->getName(); name != nullptr && oc::string_view(name) == displayName)
                return root.get();
        return nullptr;
    }

    void thunk_worldDrawLine(glm::vec3 from, glm::vec3 to, glm::vec3 color)
    {
        if (!Globals::rendererVK.isInitialized()) // Headless server: no debug-line staging.
            return;
        // The DSL colour is linear 0..1. The renderer wants packed 0xAABBGGRR.
        const auto channel = [](float v) { return static_cast<uint32>(glm::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        Globals::rendererVK.addDebugLine(from, to,
            0xFF000000u | (channel(color.z) << 16) | (channel(color.y) << 8) | channel(color.x));
    }

    int thunk_randomInt(int minValue, int maxValue)
    {
        if (minValue > maxValue)
            return minValue;
        return std::uniform_int_distribution<int>(minValue, maxValue)(scriptRng());
    }

    // ---- game HUD ----
    // Passthroughs to Core.GameHud, which is mutex-guarded. Labels are copied, so no script pointer outlives the call.
    void thunk_hudSetSlot(int slotIndex, const char* label, int count) { Globals::gameHud.setSlot(slotIndex, label != nullptr ? label : "", count); }
    void thunk_hudSetSlotCount(int slotIndex, int count)               { Globals::gameHud.setSlotCount(slotIndex, count); }
    void thunk_hudClearSlot(int slotIndex)                             { Globals::gameHud.clearSlot(slotIndex); }
    void thunk_hudSelectSlot(int slotIndex)                            { Globals::gameHud.selectSlot(slotIndex); }
    int  thunk_hudGetSelectedSlot(int)                                 { return Globals::gameHud.getSelectedSlot(); }
    void thunk_hudSetHotbarVisible(int visible)                        { Globals::gameHud.setHotbarVisible(visible != 0); }
    void thunk_hudSetBar(const char* name, float value, float maxValue, glm::vec3 color)
    {
        if (name != nullptr)
            Globals::gameHud.setBar(name, value, maxValue, color);
    }
    void thunk_hudRemoveBar(const char* name)
    {
        if (name != nullptr)
            Globals::gameHud.removeBar(name);
    }
    void thunk_hudSetCounter(const char* name, float value, int decimals, glm::vec3 color)
    {
        if (name != nullptr)
            Globals::gameHud.setCounter(name, value, decimals, color);
    }
    void thunk_hudRemoveCounter(const char* name)
    {
        if (name != nullptr)
            Globals::gameHud.removeCounter(name);
    }
    void thunk_hudClear(int) { Globals::gameHud.clearAll(); }

}
#pragma warning(pop)

// ScriptContext is an aggregate. The initializers are designated, IN DECLARATION ORDER. A member left out is silently null.
EngineScriptContext::EngineScriptContext()
    : ScriptContext{
        .deltaSeconds = 0.0f,
        .elapsedSeconds = 0.0f,
        .cameraPosition = glm::vec3(0.0f),
        .cameraDirection = glm::vec3(0.0f, 0.0f, -1.0f),
        .cameraUp = glm::vec3(0.0f, 1.0f, 0.0f),
        .cameraFovDeg = 45.0f,
        .cameraNear = 0.0f,
        .cameraFar = 0.0f,
        .log = &thunk_log,
        .logf = &thunk_logf,
// The thunks take Entity*. The ABI table names it OcEntity*. Same pointer.
#define SCRIPT_CTX_INIT(ret, name, ...) .name = reinterpret_cast<decltype(ScriptContext::name)>(&thunk_##name),
        SCRIPT_CTX_FUNCS(SCRIPT_CTX_INIT)
#undef SCRIPT_CTX_INIT
        .networkEventSender = &thunk_networkEventSender, // Hand-declared: zero-arg.
    }
{
    // Here, not at namespace scope: `parent` is EntityState-protected, and this class is its friend.
    // offsetof on Entity is deliberate: these asserts are the ABI mirror check.
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
#endif
    static_assert(offsetof(Entity, pos) == 0, "ScriptAPI.h Entity mirror out of sync: pos");
    static_assert(offsetof(Entity, scale) == 12, "ScriptAPI.h Entity mirror out of sync: scale");
    static_assert(offsetof(Entity, rot) == 16, "ScriptAPI.h Entity mirror out of sync: rot");
    static_assert(offsetof(Entity, parent) == 32, "ScriptAPI.h Entity mirror out of sync: parent");
#ifdef __clang__
#pragma clang diagnostic pop
#endif
}

void EngineScriptContext::update(const Camera& camera, float newDeltaSeconds, float newElapsedSeconds)
{
    ProfileScope profileScope("Script context", EProfileCategory::Script);
    deltaSeconds = newDeltaSeconds;
    elapsedSeconds = newElapsedSeconds;

    // Forward/up are derived from the inverse view matrix (its -Z / Y columns).
    const glm::mat4 camToWorld = glm::inverse(camera.viewMatrix);
    cameraPosition = camera.position;
    cameraDirection = glm::normalize(-glm::vec3(camToWorld[2]));
    cameraUp = glm::normalize(glm::vec3(camToWorld[1]));
    cameraFovDeg = camera.fovDeg;
    cameraNear = camera.near;
    cameraFar = camera.far;
}