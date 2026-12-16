export module Entity:ScriptComponent;

import :Entity;
import Core;
import Core.Transform;
import File;
import Script;

export struct ScriptComponent;
// Frees the engine-owned script arrays of `owner` (ScriptContext.cpp). Called when the component dies or its ScriptData is discarded.
void releaseScriptArrays(ScriptComponent& owner);

// SEH-guarded entry-point invokers (ScriptComponent.cpp): a faulting script is marked `faulted` and skipped (Script CONTEXT.md).
bool invokeScriptOnSpawn(const ScriptModule* module, Entity& entity, void* scriptData);
bool invokeScriptOnDestroy(const ScriptModule* module, Entity& entity, void* scriptData);
bool invokeScriptUpdate(const ScriptModule* module, Entity& entity, float deltaSeconds, void* scriptData);
bool invokeScriptOnEvent(const ScriptModule* module, Entity& entity, int eventIdx, void* scriptData);
bool invokeScriptOnPhysicsEvent(const ScriptModule* module, Entity& entity, Entity* other, int begin, int sensor, int64 contactId, void* scriptData);

// A .dsl script the entity runs each frame, with this entity as `self`. Holds no execution state (Entity must not depend on Script).
export struct ScriptComponent
{
    static constexpr EComponentID getId() { return EComponentID_Script; }

    const ScriptModule* scriptModule = nullptr;
    oc::unique_ptr<uint8[]> scriptData;
    uint32 scriptDataSize = 0;
    uint32 scriptDataLayoutId = 0; // the layout the block was allocated against; a different one cannot reuse it
    bool enabled = true;

    // Engine-owned DSL arrays this script created, by handle. The ScriptData block holds only the ids.
    oc::vector<uint32> ownedArrays;

    ~ScriptComponent();

    // Re-checked at every entry point, never latched at spawn: a hot-reload never re-runs spawn.
    bool requirementsMet(const Entity& entity) const;
    // Reallocates ScriptData on a layout change; returns whether it did. Live also re-registers the event listener.
    bool syncScriptData(Entity& entity);
    void syncScriptDataLive(Entity& entity);

    // Set once the script has begun on this entity (its //@@require set was met). OnDestroy pairs with this.
    bool onSpawnRan = false;

    // Authored initial values for the exposed ScriptData fields, as text. Live Properties-panel edits are never saved.
    struct InitialFieldValue
    {
        oc::string name;
        oc::string value;
    };

    struct SpawnInfo
    {
        oc::string scriptPath;
        bool enabled = true;
        oc::vector<InitialFieldValue> initialValues;
    };

    // A copy of the SpawnInfo's values: a layout-change reallocation zeroes the block, and these are written back.
    oc::vector<InitialFieldValue> initialValues;

    // Matches by name and parses by each field's type. Unknown names and unparseable text are skipped.
    void applyInitialValues();

    void spawn(Entity&, const SpawnInfo& info, const Transform&);
    void destroy(Entity&, const SpawnInfo&);
    // FIRST step of Entity::destroy: drops the event listener and waits for in-flight dispatches.
    void detachListener(Entity& entity);

    // Compiles on demand and runs the script (ScriptRuntime.cpp).
    void update(Entity& entity, float deltaSeconds);

    // Fires a named On Event entry; no-op if the script declares none.
    void fireEvent(Entity& entity, const oc::string& eventName);
    void fireEvent(Entity& entity, uint32 eventKey); // Globals::scriptEvents.getEventKeyForName

    // Fires On Physics Event. contactId is valid only for the frame it was collected (PhysicsWorld::getContactPoint).
    void firePhysicsEvent(Entity& entity, Entity* other, bool begin, bool sensor, int64 contactId);
};

export const ScriptComponent::SpawnInfo* getScriptSpawnInfo(const Entity* entity);
// Serializes a script spawn recipe into a "Component Script" node.
export void writeScriptSpawnInfo(const ScriptComponent::SpawnInfo& info, AssetNode& out);
