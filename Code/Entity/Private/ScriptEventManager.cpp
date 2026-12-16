module;

#include "ScriptAPI.h"

module Entity;

import Core.Time;
import Script;
import :ScriptComponent; // invokeScriptOnEvent (module-linkage, declared next to the component)
import :ScriptEventManagerState;
import :ScriptEventManager;

OC_FWD_ATTACH_BEGIN
void ScriptEventManager::fireEvent(EventKey key)
{
	if (Globals::time.isPaused())
		return; // global pause

	// Snapshot under the lock, invoke outside it (scripts may run long or re-enter). A parallel destroy is
	// safe: unregisterListener waits for m_dispatching to drain.
	struct Dispatch
	{
		const ScriptModule* script;
		Entity* entity;
		void* scriptData;
		int eventIdx;
	};
	oc::small_vector<Dispatch, 16> dispatches;
	// Counted before the snapshot, so a destroy that erases its listener waits for this dispatch.
	m_dispatching.fetch_add(1, oc::memory_order_acq_rel);
	{
		const std::lock_guard lock(m_listenerMutex);
		for (auto it = m_listenersByEvent.find(key); it != m_listenersByEvent.end() && it->first == key; ++it)
		{
			for (const ScriptModule* script : it->second)
			{
				auto eventIt = script->eventKeyToIndex.find(key); // rebuilt under this lock on reload
				if (eventIt == script->eventKeyToIndex.end())
					continue;
				auto range = m_listenersByScript.equalRange(script);
				for (auto sit = range.begin(); sit != range.end(); ++sit)
					dispatches.push_back({ script, sit->second.entity, sit->second.scriptData, eventIt->second });
			}
		}
	}
	for (const Dispatch& d : dispatches)
	{
		if (d.entity->isFrozen())
			continue;
		// Calls OnEvent directly, bypassing ScriptComponent's entry points: checks //@@require and the fault gate itself.
		if (d.script->faulted || (d.script->requiredComponents & ~uint32(d.entity->getTypeBits())))
			continue;
		invokeScriptOnEvent(d.script, *d.entity, d.eventIdx, d.scriptData);
	}
	m_dispatching.fetch_sub(1, oc::memory_order_acq_rel);
}
OC_FWD_ATTACH_END

void ScriptEventManagerState::onScriptLoadedCallback(const ScriptModule* script, const oc::vector<oc::string>& oldNames)
{
	// Runs under m_listenerMutex: a spawn job's getOrLoad miss can land here.
	const std::lock_guard lock(m_listenerMutex);
	const oc::vector<oc::string>& newNames = script->eventNames;

	for (const oc::string& oldName : oldNames)
	{
		if (oc::find(newNames.begin(), newNames.end(), oldName) != newNames.end())
			continue;
		auto keyIt = m_eventNameKeyLookup.find(oldName);
		if (keyIt == m_eventNameKeyLookup.end())
			continue;
		auto bucketIt = m_listenersByEvent.find(keyIt->second);
		if (bucketIt != m_listenersByEvent.end())
			oc::erase(bucketIt->second, script);
	}

	for (const oc::string& newName : newNames)
	{
		if (oc::find(oldNames.begin(), oldNames.end(), newName) != oldNames.end())
			continue;
		m_listenersByEvent[self().getEventKeyForName(newName)].push_back(script);
	}

	// Rebuilt from scratch: a reload can move even a surviving name's index.
	script->eventKeyToIndex.clear();
	for (int i = 0; i < (int)newNames.size(); ++i)
		script->eventKeyToIndex[self().getEventKeyForName(newNames[i])] = i;
}