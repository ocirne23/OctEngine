module;

#include "ScriptAPI.h"

export module Entity:ScriptContext;

import Core.Camera;

// ScriptContext comes from the ABI header, so an importer of Entity can name it only through this.
export using ::ScriptContext;

// The engine side of the ABI struct: the thunk binding and the per-frame update. Single inheritance, no virtuals: the address
// of Globals::scriptContext is the ScriptContext* the scripts receive.
export class EngineScriptContext : public ScriptContext
{
public:
    EngineScriptContext();

    void update(const Camera& camera, float newDeltaSeconds, float newElapsedSeconds);
};

export namespace Globals
{
    EngineScriptContext scriptContext;
}

// Registers the DSL's base vocabulary in Globals::scriptBindings. Run once from main, before anything touches the registry.
export void registerScriptDslBindings();
