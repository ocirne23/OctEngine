module Physics;

import Core;
import Core.Log;

import :PhysicsTypes;

// Layer name -> category bit registry; index = bit index. Session-local.
// Namespace scope: bit() is called from main and from tile-build jobs, and /Zc:threadSafeInit- makes local statics unsafe.
static oc::vector<oc::string> g_layerNames = { "Default" };

static oc::vector<oc::string>& layerNames() { return g_layerNames; }

uint64 PhysicsLayers::bit(oc::string_view name)
{
    oc::vector<oc::string>& names = layerNames();
    for (size_t i = 0; i < names.size(); ++i)
        if (names[i] == name)
            return 1ull << i;
    if (names.size() >= 64)
    {
        Log::error("Physics: out of collision layer bits, '" + oc::string(name) + "' falls back to Default");
        return 1ull;
    }
    names.emplace_back(name);
    return 1ull << (names.size() - 1);
}
