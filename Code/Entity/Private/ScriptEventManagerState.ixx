export module Entity:ScriptEventManagerState;

import Core;
import Core.LPMultiMap;

import :Entity;
import Script;

export struct ScriptComponent;
export OC_FWD_ATTACH class ScriptEventManager; // global module: ScriptHost (module Script) befriends it

export class ScriptEventManagerState
{
protected:

    friend struct ScriptComponent; // registers / unregisters its listeners

    using EventKey = uint32;

    template<typename M = ScriptEventManager> M& self() { return static_cast<M&>(*this); }

    void onScriptLoadedCallback(const ScriptModule* script, const oc::vector<oc::string>& oldNames);

    void registerListener(const ScriptModule* script, Entity* entity, void* scriptData)
    {
        const std::lock_guard lock(m_listenerMutex);
        m_listenersByScript.insert(script, { entity, scriptData });
    }

    // waitForDispatches: the entity destroy path. Waits for in-flight dispatches (they run outside the lock) to drain.
    // Never set from inside a dispatch.
    void unregisterListener(const ScriptModule* script, Entity* entity, bool waitForDispatches = false)
    {
        {
            const std::lock_guard lock(m_listenerMutex);
            auto range = m_listenersByScript.equalRange(script);
            for (auto it = range.begin(); it != range.end();)
            {
                if (it->second.entity == entity)
                {
                    m_listenersByScript.eraseOne(it);
                    break;
                }
                else
                    ++it;
            }
        }
        if (waitForDispatches)
            while (m_dispatching.load(oc::memory_order_acquire) != 0)
                std::this_thread::yield();
    }

    oc::vector<EntityChange> m_entityChanges;
    std::mutex m_entityChangeMutex;

    struct Entry
    {
        Entity* entity = nullptr;
        void* scriptData = nullptr;
    };

    oc::unordered_map<oc::string, EventKey> m_eventNameKeyLookup;
    EventKey m_nextEventKey = 1;
    mutable std::shared_mutex m_eventKeyMutex; // both guarded by this; only script load ever writes

    // Held only for map reads and writes: fireEvent snapshots under it and invokes the scripts after release.
    std::mutex m_listenerMutex;
    oc::atomic<int> m_dispatching = 0; // fireEvent invocations in flight (see unregisterListener)
    oc::unordered_map<EventKey, oc::vector<const ScriptModule*>> m_listenersByEvent;
    LPMultiMap<const ScriptModule*, Entry> m_listenersByScript;
};
