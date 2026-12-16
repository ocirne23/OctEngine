export module Core.GameHud;

import Core;
import Core.glm;

// The in-game HUD's data model: pure state, written from any thread (scripts run on workers), snapshotted by the UI once
// per frame. Bars and counters are keyed by display name; insertion order is display order. Colours are linear 0..1 RGB.
// Every write takes a short mutex. A plain .CRT$XCU global: it outlives ~World's script OnDestroy calls.
// See Docs/Context/Core/CONTEXT.md.

export struct HudSlot
{
	oc::string label;
	int         count = 0; // > 0 draws a stack number
	bool        used = false;
	// Hover card: '\n'-separated lines shown while the cursor is on the slot. Empty = none.
	oc::string tooltip;
};

export struct HudBar
{
	oc::string name; // key AND label
	float       value = 0.0f;
	float       maxValue = 1.0f;
	glm::vec3   color = glm::vec3(1.0f);
};

export struct HudCounter
{
	oc::string name; // key AND label
	float       value = 0.0f;
	int         decimals = 0; // 0 = integer display
	oc::string  text;         // non-empty = shown INSTEAD of the number (a clock, a state word)
	glm::vec3   color = glm::vec3(1.0f);
};

// World-anchored UI element. Gameplay pre-projects its position into viewport pixels and replaces the whole list each frame.
export struct HudWorldLabel
{
	glm::vec2   screenPos{};      // viewport-space anchor: bar centered on x, stacked down from y
	oc::string title;            // line above the bar (empty = none)
	oc::string info;             // lines below the bar, '\n'-separated (empty = none)
	float       barValue = 0.0f;
	float       barMax = 0.0f;    // <= 0 = no bar
	glm::vec3   barColor = glm::vec3(1.0f);
	float       bar2Value = 0.0f; // optional second bar stacked under the first (e.g. stored energy)
	float       bar2Max = 0.0f;   // <= 0 = no second bar
	glm::vec3   bar2Color = glm::vec3(1.0f);
	float       bar3Value = 0.0f; // optional third bar (the Base: health + energy + minerals)
	float       bar3Max = 0.0f;   // <= 0 = no third bar
	glm::vec3   bar3Color = glm::vec3(1.0f);
	oc::string warning;          // non-empty = a badge BUBBLE above the title (a problem to fix)
	glm::vec3   warningColor = glm::vec3(1.0f, 0.5f, 0.25f);
	bool        emphasized = false; // selected: drawn larger
};

// World-anchored button row, rebuilt every frame like the labels.
export struct HudPopupButton
{
	oc::string label;          // big caption
	oc::string sub;            // small line under it (empty = none)
	bool        selected = false;
};

export struct HudPopup
{
	bool        active = false;
	glm::vec2   screenPos{};   // viewport-space anchor: the box sits centered above it
	oc::string title;          // line at the top of the box (empty = none)
	oc::vector<HudPopupButton> buttons;
};

export class GameHud final
{
public:

	static constexpr int NumSlots = 12;

	// ---- writes (any thread) ----

	// Grid shape and the key label per slot. columns <= 0 = one row.
	void setHotbarLayout(int columns, oc::span<const oc::string_view> keyLabels)
	{
		const std::lock_guard lock(m_mutex);
		m_columns = glm::clamp(columns, 0, NumSlots);
		for (int i = 0; i < NumSlots && i < (int)keyLabels.size(); ++i)
			m_keyLabels[i] = keyLabels[i];
	}

	// Reported by the overlay each frame, so clicks can be resolved against the hotbar.
	void setSlotScreenRects(oc::span<const glm::vec4> minMax) // per slot: (minX, minY, maxX, maxY)
	{
		const std::lock_guard lock(m_mutex);
		m_slotRectsValid = minMax.size() == (size_t)NumSlots;
		if (m_slotRectsValid)
			for (int i = 0; i < NumSlots; ++i)
				m_slotRects[i] = minMax[i];
	}

	void setSlot(int index, oc::string_view label, int count)
	{
		if (index < 0 || index >= NumSlots)
			return;
		const std::lock_guard lock(m_mutex);
		m_slots[index].label = label;
		m_slots[index].count = glm::max(count, 0);
		m_slots[index].used = true;
		// (the hover card is NOT cleared here: gameplay re-states it right after, and dropping it
		//  first would make every re-state a fresh allocation - clearSlot is what wipes a slot)
	}

	// The slot's hover card (HudSlot::tooltip). Unchanged text is a no-op.
	void setSlotTooltip(int index, oc::string_view text)
	{
		if (index < 0 || index >= NumSlots)
			return;
		const std::lock_guard lock(m_mutex);
		oc::string& tip = m_slots[index].tooltip;
		if (tip.size() == text.size() && (text.empty() || memcmp(tip.data(), text.data(), text.size()) == 0))
			return;
		tip.assign(text.data(), text.size());
	}

	void setSlotCount(int index, int count)
	{
		if (index < 0 || index >= NumSlots)
			return;
		const std::lock_guard lock(m_mutex);
		if (m_slots[index].used)
			m_slots[index].count = glm::max(count, 0);
	}

	void clearSlot(int index)
	{
		if (index < 0 || index >= NumSlots)
			return;
		const std::lock_guard lock(m_mutex);
		m_slots[index] = HudSlot();
	}

	void selectSlot(int index) // -1 = no slot highlighted
	{
		const std::lock_guard lock(m_mutex);
		m_selectedSlot = glm::clamp(index, -1, NumSlots - 1);
	}

	// Tab strip over a one-row bar: page names, one selected (-1 = none). Empty span = no strip.
	static constexpr int MaxTabs = 8;
	void setTabs(oc::span<const oc::string_view> labels, int selected)
	{
		const std::lock_guard lock(m_mutex);
		m_tabCount = glm::min((int)labels.size(), MaxTabs);
		for (int i = 0; i < m_tabCount; ++i)
			if (oc::string_view(m_tabLabels[i]) != labels[i])
				m_tabLabels[i].assign(labels[i].data(), labels[i].size());
		m_selectedTab = glm::clamp(selected, -1, m_tabCount - 1);
	}

	// The overlay reports where it drew each tab (or nothing when no strip was drawn).
	void setTabScreenRects(oc::span<const glm::vec4> minMax)
	{
		const std::lock_guard lock(m_mutex);
		m_tabRectCount = glm::min((int)minMax.size(), MaxTabs);
		for (int i = 0; i < m_tabRectCount; ++i)
			m_tabRects[i] = minMax[i];
	}

	// The tab drawn under a screen position last frame (-1 = none / no strip).
	int tabAtScreenPos(const glm::vec2& pos) const
	{
		const std::lock_guard lock(m_mutex);
		if (!hotbarActiveLocked() || m_tabCount == 0)
			return -1;
		for (int i = 0; i < glm::min(m_tabRectCount, m_tabCount); ++i)
		{
			const glm::vec4& r = m_tabRects[i];
			if (pos.x >= r.x && pos.y >= r.y && pos.x <= r.z && pos.y <= r.w)
				return i;
		}
		return -1;
	}

	void setHotbarVisible(bool visible)
	{
		const std::lock_guard lock(m_mutex);
		m_hotbarVisible = visible;
	}

	// A small cross at the viewport center (the third-person game aims there).
	void setCrosshair(bool visible)
	{
		const std::lock_guard lock(m_mutex);
		m_crosshair = visible;
	}

	void setBar(oc::string_view name, float value, float maxValue, const glm::vec3& color)
	{
		const std::lock_guard lock(m_mutex);
		HudBar& bar = findOrAdd(m_bars, name);
		bar.maxValue = maxValue > 0.0f ? maxValue : 1.0f;
		bar.value = glm::clamp(value, 0.0f, bar.maxValue);
		bar.color = glm::clamp(color, 0.0f, 1.0f);
	}

	void removeBar(oc::string_view name)
	{
		const std::lock_guard lock(m_mutex);
		oc::erase_if(m_bars, [name](const HudBar& b) { return name == b.name; });
	}

	void setCounter(oc::string_view name, float value, int decimals, const glm::vec3& color)
	{
		const std::lock_guard lock(m_mutex);
		HudCounter& counter = findOrAdd(m_counters, name);
		counter.value = value;
		counter.decimals = glm::clamp(decimals, 0, 6);
		counter.text.clear();
		counter.color = glm::clamp(color, 0.0f, 1.0f);
	}

	// A counter that shows TEXT instead of a number (the match clock as h:mm:ss). Same key space
	// and stacking order as the numeric ones.
	void setCounterText(oc::string_view name, oc::string_view text, const glm::vec3& color)
	{
		const std::lock_guard lock(m_mutex);
		HudCounter& counter = findOrAdd(m_counters, name);
		counter.text.assign(text.data(), text.size());
		counter.color = glm::clamp(color, 0.0f, 1.0f);
	}

	void removeCounter(oc::string_view name)
	{
		const std::lock_guard lock(m_mutex);
		oc::erase_if(m_counters, [name](const HudCounter& c) { return name == c.name; });
	}

	// Replaces the popup (per-frame rebuild; an inactive one clears it). A SWAP: the caller gets
	// the previous popup back - the buttons vector keeps its capacity across frames (clear() it).
	void swapPopup(HudPopup& popup)
	{
		const std::lock_guard lock(m_mutex);
		oc::swap(m_popup, popup);
	}

	// The overlay reports where it drew each popup button (or nothing when no popup was drawn).
	void setPopupButtonRects(oc::span<const glm::vec4> minMax)
	{
		const std::lock_guard lock(m_mutex);
		m_popupRects.assign(minMax.begin(), minMax.end());
	}

	// The popup button drawn under a screen position last frame (-1 = none).
	int popupButtonAtScreenPos(const glm::vec2& pos) const
	{
		const std::lock_guard lock(m_mutex);
		for (int i = 0; i < (int)m_popupRects.size(); ++i)
		{
			const glm::vec4& r = m_popupRects[i];
			if (pos.x >= r.x && pos.y >= r.y && pos.x <= r.z && pos.y <= r.w)
				return i;
		}
		return -1;
	}

	// Replaces the world-label list (per-frame). A swap: the caller gets the previous list back, so clear() it before reuse.
	void swapWorldLabels(oc::vector<HudWorldLabel>& labels)
	{
		const std::lock_guard lock(m_mutex);
		m_worldLabels.swap(labels);
	}

	// Removes every slot, bar and counter (a script's OnDestroy typically calls this).
	void clearAll()
	{
		const std::lock_guard lock(m_mutex);
		for (HudSlot& slot : m_slots)
			slot = HudSlot();
		m_bars.clear();
		m_counters.clear();
		m_worldLabels.clear();
		m_popup = HudPopup();
		m_popupRects.clear();
		m_selectedSlot = 0;
		m_tabCount = 0;
		m_tabRectCount = 0;
		m_selectedTab = -1;
	}

	// ---- reads ----

	int getSelectedSlot() const
	{
		const std::lock_guard lock(m_mutex);
		return m_selectedSlot;
	}

	// The hotbar draws only while visible AND something is assigned.
	bool isHotbarActive() const
	{
		const std::lock_guard lock(m_mutex);
		return hotbarActiveLocked();
	}

	// The slot drawn under a screen position last frame (-1 = none / hotbar not drawn). Any slot
	// counts, assigned or not: a click on an empty slot must still not fall through to the world.
	int slotAtScreenPos(const glm::vec2& pos) const
	{
		const std::lock_guard lock(m_mutex);
		if (!m_slotRectsValid || !hotbarActiveLocked())
			return -1;
		for (int i = 0; i < NumSlots; ++i)
		{
			const glm::vec4& r = m_slotRects[i];
			if (pos.x >= r.x && pos.y >= r.y && pos.x <= r.z && pos.y <= r.w)
				return i;
		}
		return -1;
	}

	struct Snapshot
	{
		HudSlot slots[NumSlots];
		oc::string keyLabels[NumSlots];
		int     columns = 0;
		int     selectedSlot = 0;
		bool    hotbarActive = false;
		bool    crosshair = false;
		oc::vector<HudBar> bars;
		oc::vector<HudCounter> counters;
		oc::vector<HudWorldLabel> worldLabels;
		HudPopup popup;
		oc::string tabLabels[MaxTabs];
		int     tabCount = 0;
		int     selectedTab = -1;
	};

	// One copy per frame for the overlay. Reuses the snapshot's capacity.
	void snapshot(Snapshot& out) const
	{
		const std::lock_guard lock(m_mutex);
		for (int i = 0; i < NumSlots; ++i)
		{
			out.slots[i] = m_slots[i];
			out.keyLabels[i] = m_keyLabels[i];
		}
		out.columns = m_columns;
		out.selectedSlot = m_selectedSlot;
		out.hotbarActive = hotbarActiveLocked();
		out.crosshair = m_crosshair;
		out.bars = m_bars;
		out.counters = m_counters;
		out.worldLabels = m_worldLabels;
		out.popup = m_popup;
		out.tabCount = m_tabCount;
		out.selectedTab = m_selectedTab;
		for (int i = 0; i < m_tabCount; ++i)
			out.tabLabels[i] = m_tabLabels[i];
	}

private:

	bool hotbarActiveLocked() const
	{
		if (!m_hotbarVisible)
			return false;
		for (const HudSlot& slot : m_slots)
			if (slot.used)
				return true;
		return false;
	}

	template<class T> static T& findOrAdd(oc::vector<T>& list, oc::string_view name)
	{
		for (T& entry : list)
			if (entry.name == name)
				return entry;
		T& added = list.emplace_back();
		added.name = name;
		return added;
	}

	mutable std::mutex m_mutex;
	HudSlot m_slots[NumSlots];
	oc::string m_keyLabels[NumSlots] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "=" };
	glm::vec4 m_slotRects[NumSlots] = {};
	bool m_slotRectsValid = false;
	int  m_columns = 0; // 0 = single row
	int  m_selectedSlot = 0;
	bool m_hotbarVisible = true; // an explicit off-switch; slots being assigned is what shows it
	bool m_crosshair = false;
	oc::vector<HudBar> m_bars;
	oc::vector<HudCounter> m_counters;
	oc::vector<HudWorldLabel> m_worldLabels;
	HudPopup m_popup;
	oc::vector<glm::vec4> m_popupRects; // per button: (minX, minY, maxX, maxY), last frame
	oc::string m_tabLabels[MaxTabs];
	glm::vec4 m_tabRects[MaxTabs] = {};
	int m_tabCount = 0;
	int m_tabRectCount = 0;
	int m_selectedTab = -1;
};

export namespace Globals
{
	GameHud gameHud;
}
