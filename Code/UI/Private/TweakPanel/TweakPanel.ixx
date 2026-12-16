export module UI:TweakPanel;

import Core;

import Core;
import Settings.Tweaks;

// A lock click, COLLECTED like an onChange: var set = that row, else the whole section `lock`.
export struct TweakLockToggle
{
	uint32 lock;
	const TweakVar* var;
	bool locked;
};

// One tweak variable as its ImGui widget row (label + slider/checkbox/combo/...). Shared by the
// Tweaks editor panel and the main menu's Settings page. A changed var is only
// COLLECTED into deferredCallbacks (main-thread work - see TweakPanel::flushDeferredCallbacks).
// deferredLocks set: a row a lock covers gets its lock button in front (the panel; the Settings page
// passes none and only greys a locked row). highlight = search terms to mark in the row's name.
export void drawTweakVar(const TweakVar& var, int index, oc::vector<const TweakVar*>& deferredCallbacks,
	oc::vector<TweakLockToggle>* deferredLocks = nullptr, oc::span<const oc::string_view> highlight = {});

export class TweakPanel
{
public:
	void render();

	// onChange runs on main here (UI::flushMainThreadWork, after the join). render() only COLLECTS the changed vars.
	void flushDeferredCallbacks();

	// The MainMenu's Settings page shares this list, so its onChange callbacks ride the same flush.
	oc::vector<const TweakVar*>& deferredCallbacks() { return m_deferredCallbacks; }

private:
	char m_search[128] = {};
	oc::vector<const TweakVar*> m_deferredCallbacks;
	oc::vector<TweakLockToggle> m_deferredLocks; // lock clicks: TweakRegistry::setLocked / setVarLocked on main
};
