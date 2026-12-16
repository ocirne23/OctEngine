module;

// Fault containment (SEH) on MSVC; raw calls elsewhere. Set to 0 for a clean crash dump at the faulting instruction.
#ifdef _MSC_VER
#define OC_SCRIPT_FAULT_CONTAINMENT 1
#else
#define OC_SCRIPT_FAULT_CONTAINMENT 0 // Linux: no SEH (__try / __except)
#endif

#if OC_SCRIPT_FAULT_CONTAINMENT
#include <excpt.h>
#endif
#include "ScriptAPI.h"

module Entity;

import Core;
import Core.Log;
import Core.Transform;
import Threading; // ThreadLocalScope around every script entry point
import :Entity;
import :ScriptContext;
import :ScriptEventManager;
import Script;

// ---- SEH fault containment ----
// The __try helpers must stay free of objects with destructors (C2712): they return the exception code only,
// and the plain wrappers below them log it.
namespace
{
    OcEntity* toAbi(Entity* entity) { return reinterpret_cast<OcEntity*>(entity); }

#if OC_SCRIPT_FAULT_CONTAINMENT
    int scriptFaultFilter(unsigned long code)
    {
        switch (code)
        {
        case 0xC0000005:
        case 0xC0000006:
        case 0xC000001D:
        case 0xC000008C:
        // The float faults fire only if the FP control word is unmasked; the engine keeps them masked.
        case 0xC000008D:
        case 0xC000008E:
        case 0xC000008F:
        case 0xC0000090:
        case 0xC0000091:
        case 0xC0000092:
        case 0xC0000093:
        case 0xC0000094:
        case 0xC0000095:
        case 0xC0000096:
            return EXCEPTION_EXECUTE_HANDLER;
        }
        // Breakpoints, C++ exceptions and stack overflow stay fatal.
        return EXCEPTION_CONTINUE_SEARCH;
    }

    unsigned long sehInvoke(ScriptOnSpawnFn fn, Entity* entity, void* data)
    {
        __try { fn(&Globals::scriptContext, toAbi(entity), data); }
        __except (scriptFaultFilter(_exception_code())) { return _exception_code(); }
        return 0;
    }
    unsigned long sehInvoke(ScriptUpdateFn fn, Entity* entity, float deltaSeconds, void* data)
    {
        __try { fn(&Globals::scriptContext, toAbi(entity), deltaSeconds, data); }
        __except (scriptFaultFilter(_exception_code())) { return _exception_code(); }
        return 0;
    }
    unsigned long sehInvoke(ScriptOnEventFn fn, Entity* entity, int eventIdx, void* data)
    {
        __try { fn(&Globals::scriptContext, toAbi(entity), eventIdx, data); }
        __except (scriptFaultFilter(_exception_code())) { return _exception_code(); }
        return 0;
    }
    unsigned long sehInvoke(ScriptOnPhysicsEventFn fn, Entity* entity, Entity* other, int begin, int sensor, long long contactId, void* data)
    {
        __try { fn(&Globals::scriptContext, toAbi(entity), toAbi(other), begin, sensor, contactId, data); }
        __except (scriptFaultFilter(_exception_code())) { return _exception_code(); }
        return 0;
    }
#else
    // Containment off: raw calls with the same signatures.
    unsigned long sehInvoke(ScriptOnSpawnFn fn, Entity* entity, void* data)                    { fn(&Globals::scriptContext, toAbi(entity), data); return 0; }
    unsigned long sehInvoke(ScriptUpdateFn fn, Entity* entity, float deltaSeconds, void* data) { fn(&Globals::scriptContext, toAbi(entity), deltaSeconds, data); return 0; }
    unsigned long sehInvoke(ScriptOnEventFn fn, Entity* entity, int eventIdx, void* data)      { fn(&Globals::scriptContext, toAbi(entity), eventIdx, data); return 0; }
    unsigned long sehInvoke(ScriptOnPhysicsEventFn fn, Entity* entity, Entity* other, int begin, int sensor, long long contactId, void* data)
    {
        fn(&Globals::scriptContext, toAbi(entity), toAbi(other), begin, sensor, contactId, data); return 0;
    }
#endif

    void reportScriptFault(const ScriptModule* module, Entity& entity, const char* entry, unsigned long code)
    {
        module->faulted = true;
        char hex[16];
        std::snprintf(hex, sizeof(hex), "0x%08lX", code);
        const char* name = entity.getName();
        Log::error("Script '" + module->scriptPath + "' faulted (" + hex + ") in " + entry + " on entity '"
            + (name ? name : "<unnamed>") + "' -- disabled until it is recompiled (F6 / Compile & Run)");
    }
}

// Every entry point runs under a ThreadLocalScope: a script tick never parks (the per-thread query ring and RNG depend on it).

bool invokeScriptOnSpawn(const ScriptModule* module, Entity& entity, void* scriptData)
{
    const ThreadLocalScope tlsPin;
    const unsigned long code = sehInvoke(reinterpret_cast<ScriptOnSpawnFn>(module->onSpawn), &entity, scriptData);
    if (code == 0)
        return true;
    reportScriptFault(module, entity, "OnSpawn", code);
    return false;
}

bool invokeScriptOnDestroy(const ScriptModule* module, Entity& entity, void* scriptData)
{
    const ThreadLocalScope tlsPin;
    const unsigned long code = sehInvoke(reinterpret_cast<ScriptOnSpawnFn>(module->onDestroy), &entity, scriptData);
    if (code == 0)
        return true;
    reportScriptFault(module, entity, "OnDestroy", code);
    return false;
}

bool invokeScriptUpdate(const ScriptModule* module, Entity& entity, float deltaSeconds, void* scriptData)
{
    const ThreadLocalScope tlsPin;
    const unsigned long code = sehInvoke(reinterpret_cast<ScriptUpdateFn>(module->update), &entity, deltaSeconds, scriptData);
    if (code == 0)
        return true;
    reportScriptFault(module, entity, "Update", code);
    return false;
}

bool invokeScriptOnEvent(const ScriptModule* module, Entity& entity, int eventIdx, void* scriptData)
{
    const ThreadLocalScope tlsPin;
    const unsigned long code = sehInvoke(reinterpret_cast<ScriptOnEventFn>(module->onEvent), &entity, eventIdx, scriptData);
    if (code == 0)
        return true;
    reportScriptFault(module, entity, "OnEvent", code);
    return false;
}

bool invokeScriptOnPhysicsEvent(const ScriptModule* module, Entity& entity, Entity* other, int begin, int sensor, int64 contactId, void* scriptData)
{
    const ThreadLocalScope tlsPin;
    const unsigned long code = sehInvoke(reinterpret_cast<ScriptOnPhysicsEventFn>(module->onPhysicsEvent), &entity, other, begin, sensor, contactId, scriptData);
    if (code == 0)
        return true;
    reportScriptFault(module, entity, "OnPhysicsEvent", code);
    return false;
}

void ScriptComponent::spawn(Entity& entity, const SpawnInfo& info, const Transform& base)
{
	enabled = info.enabled;
	initialValues = info.initialValues;

	if (info.scriptPath.empty())
		return;
    {
        const ScriptModule* loaded = Globals::scriptHost.getOrLoad(info.scriptPath);
        if (!loaded)
            return;

        // Logged once here; requirementsMet() re-checks at every entry point.
        if (const uint32 missing = loaded->requiredComponents & ~uint32(entity.getTypeBits()))
        {
            oc::string names;
            for (uint16 i = 0; i < MaxInlineComponentTypes; ++i)
                if (missing & (1u << i))
                    names += (names.empty() ? "" : ", ") + oc::string(componentTypeName(EComponentID(i)));
            Log::error("Script '" + info.scriptPath + "' requires " + names + " -- entity '"
                + oc::string(entity.getName()) + "' has none of that; it will not run until the entity gains"
                " those components or the script stops requiring them");
        }
        scriptModule = loaded;
    }

    syncScriptData(entity);

    if (scriptModule->onEvent)
        Globals::scriptEvents.registerListener(scriptModule, &entity, scriptData.get());

	// OnSpawn runs even when frozen. Unmet //@@require defers it to update().
	if (requirementsMet(entity))
	{
		onSpawnRan = true;
		if (scriptModule->onSpawn)
			invokeScriptOnSpawn(scriptModule, entity, scriptData.get());
	}
}

// The block is reused while size and layout match. A mismatch releases the old arrays and clears onSpawnRan.
bool ScriptComponent::syncScriptData(Entity& entity)
{
    if (!scriptModule || (scriptModule->dataSize == scriptDataSize && scriptModule->dataLayoutId == scriptDataLayoutId))
        return false;

    releaseScriptArrays(*this);
    scriptDataSize = scriptModule->dataSize;
    scriptDataLayoutId = scriptModule->dataLayoutId;
    scriptData = scriptDataSize ? oc::make_unique<uint8[]>(scriptDataSize) : nullptr;
    onSpawnRan = false;

    // Required-component pointers occupy the front of ScriptData, in ascending EComponentID order. Every id needs a branch.
    if (scriptData && scriptModule->requiredComponents)
    {
        void** slot = reinterpret_cast<void**>(scriptData.get());
        if (scriptModule->requiredComponents & (1u << EComponentID_Scene))    *slot++ = getComponent<SceneComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_Render))   *slot++ = getComponent<RenderComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_Animator)) *slot++ = getComponent<AnimatorComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_Physics))  *slot++ = getComponent<PhysicsComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_Audio))    *slot++ = getComponent<AudioComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_Particle)) *slot++ = getComponent<ParticleComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_Force))    *slot++ = getComponent<ForceComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_Light))    *slot++ = getComponent<LightComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_Network))  *slot++ = getComponent<NetworkComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_GameUnit)) *slot++ = getComponent<GameUnitComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_GameStructure)) *slot++ = getComponent<GameStructureComponent>(&entity);
        if (scriptModule->requiredComponents & (1u << EComponentID_GameProjectile)) *slot++ = getComponent<GameProjectileComponent>(&entity);
    }

    applyInitialValues();
    return true;
}

void ScriptComponent::applyInitialValues()
{
    if (initialValues.empty() || scriptData == nullptr || scriptModule == nullptr
        || scriptModule->dataFields == nullptr || scriptModule->numDataFields <= 0)
        return;
    const OcScriptField* fields = static_cast<const OcScriptField*>(scriptModule->dataFields);

    // Comma-separated floats; a short or unparseable list leaves the field alone.
    const auto parseFloats = [](const oc::string& text, float* out, int count)
    {
        int parsed = 0;
        const char* p = text.c_str();
        while (parsed < count && *p != '\0')
        {
            char* end = nullptr;
            const float value = std::strtof(p, &end);
            if (end == p)
                break;
            out[parsed++] = value;
            p = end;
            while (*p == ',' || *p == ' ' || *p == '\t')
                ++p;
        }
        return parsed == count;
    };

    for (const InitialFieldValue& authored : initialValues)
    {
        const OcScriptField* field = nullptr;
        for (int i = 0; i < scriptModule->numDataFields && field == nullptr; ++i)
            if (authored.name == fields[i].name)
                field = &fields[i];
        if (field == nullptr || field->offset < 0 || uint32(field->offset) >= scriptDataSize)
            continue;
        uint8* slot = scriptData.get() + field->offset;

        switch (field->type)
        {
        case OC_FIELD_INT:   *reinterpret_cast<int*>(slot) = std::atoi(authored.value.c_str()); break;
        case OC_FIELD_FLOAT: *reinterpret_cast<float*>(slot) = std::strtof(authored.value.c_str(), nullptr); break;
        case OC_FIELD_BOOL:  *reinterpret_cast<bool*>(slot) = (authored.value == "true" || authored.value == "1"); break;
        // Engine-interned storage: the block outlives any InitialFieldValue.
        case OC_FIELD_STRING:
            *reinterpret_cast<const char**>(slot) = Globals::scriptContext.internString(authored.value.c_str());
            break;
        case OC_FIELD_VEC2:  parseFloats(authored.value, reinterpret_cast<float*>(slot), 2); break;
        case OC_FIELD_VEC3:  parseFloats(authored.value, reinterpret_cast<float*>(slot), 3); break;
        case OC_FIELD_VEC4:
        case OC_FIELD_QUAT:  parseFloats(authored.value, reinterpret_cast<float*>(slot), 4); break;
        default: break;
        }
    }
}

// The event manager holds the ScriptData pointer; a reallocation must re-register or events write into freed memory.
void ScriptComponent::syncScriptDataLive(Entity& entity)
{
    if (syncScriptData(entity) && scriptModule->onEvent)
    {
        Globals::scriptEvents.unregisterListener(scriptModule, &entity);
        Globals::scriptEvents.registerListener(scriptModule, &entity, scriptData.get());
    }
}

bool ScriptComponent::requirementsMet(const Entity& entity) const
{
    return scriptModule == nullptr
        || (!scriptModule->faulted && (scriptModule->requiredComponents & ~uint32(entity.getTypeBits())) == 0);
}

void ScriptComponent::update(Entity& entity, float deltaSeconds)
{
    if (!enabled || !scriptModule)
        return;
    syncScriptDataLive(entity); // the module may have been recompiled under us since spawn
    if (!requirementsMet(entity))
        return;

    // Late construction: OnSpawn runs the first frame the entity qualifies.
    if (!onSpawnRan)
    {
        onSpawnRan = true;
        if (scriptModule->onSpawn && !invokeScriptOnSpawn(scriptModule, entity, scriptData.get()))
            return; // faulted in its constructor: no Update on half-built state
    }

    if (!scriptModule->update || entity.isFrozen())
        return;
    invokeScriptUpdate(scriptModule, entity, deltaSeconds, scriptData.get());
}

void ScriptComponent::fireEvent(Entity& entity, const oc::string& eventName)
{
    if (!enabled || !scriptModule)
        return;
    syncScriptDataLive(entity); // the module may have been recompiled under us since spawn
    if (!scriptModule->onEvent || entity.isFrozen() || !requirementsMet(entity))
        return;
    auto it = scriptModule->eventKeyToIndex.find(Globals::scriptEvents.findEventKey(eventName));
    if (it != scriptModule->eventKeyToIndex.end())
    {
        invokeScriptOnEvent(scriptModule, entity, it->second, scriptData.get());
    }
}

void ScriptComponent::fireEvent(Entity& entity, uint32 eventKey)
{
    if (!enabled || !scriptModule)
        return;
    syncScriptDataLive(entity); // the module may have been recompiled under us since spawn
    if (!scriptModule->onEvent || entity.isFrozen() || !requirementsMet(entity))
        return;
    auto it = scriptModule->eventKeyToIndex.find(eventKey);
    if (it != scriptModule->eventKeyToIndex.end())
    {
        invokeScriptOnEvent(scriptModule, entity, it->second, scriptData.get());
    }
}

void ScriptComponent::firePhysicsEvent(Entity& entity, Entity* other, bool begin, bool sensor, int64 contactId)
{
    if (!enabled || !scriptModule)
        return;
    syncScriptDataLive(entity); // the module may have been recompiled under us since spawn
    if (!scriptModule->onPhysicsEvent || entity.isFrozen() || !requirementsMet(entity))
        return;
    invokeScriptOnPhysicsEvent(scriptModule, entity, other, begin ? 1 : 0, sensor ? 1 : 0, contactId, scriptData.get());
}

void ScriptComponent::destroy(Entity& entity, const SpawnInfo& info)
{
    if (!scriptModule)
        return;

    // Paired with OnSpawn having run; skipped while a requirement is unmet.
    if (scriptModule->onDestroy && onSpawnRan && requirementsMet(entity))
        invokeScriptOnDestroy(scriptModule, entity, scriptData.get());

    if (scriptModule->onEvent)
        Globals::scriptEvents.unregisterListener(scriptModule, &entity);
}

void ScriptComponent::detachListener(Entity& entity)
{
    if (scriptModule && scriptModule->onEvent)
        Globals::scriptEvents.unregisterListener(scriptModule, &entity, /*waitForDispatches*/ true);
}

// Not in destroy(): OnDestroy may still read the arrays, and destroy() is not reached on every path.
ScriptComponent::~ScriptComponent()
{
    releaseScriptArrays(*this);
}

const ScriptComponent::SpawnInfo* getScriptSpawnInfo(const Entity* entity)
{
    return getSpawnInfo<ScriptComponent>(entity);
}

void writeScriptSpawnInfo(const ScriptComponent::SpawnInfo& info, AssetNode& out)
{
    if (!info.scriptPath.empty())
        out.set("Path", info.scriptPath);
    out.set("Enabled", info.enabled);
    // Authored values only.
    if (!info.initialValues.empty())
    {
        AssetNode& dataNode = out.addChild("Data");
        for (const ScriptComponent::InitialFieldValue& field : info.initialValues)
            dataNode.set(field.name, field.value);
    }
}
