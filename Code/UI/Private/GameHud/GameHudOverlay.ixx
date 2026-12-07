module;

#include "ImguiGmf.h"

export module UI:GameHudOverlay;

import Core;
import Core.imgui;
import Core.glm;
import Core.Rect;
import Core.GameHud;
import Settings;

// Draws the in-game HUD (Core.GameHud is the model; scripts write it) OVER the viewport: a
// Minecraft-style hotbar bottom-center (keys 1..9,0 select -- see InputControls) and bars/counters
// stacked from the top left. Pure ImDrawList painting into the Viewport window's draw list -- no
// ImGui widgets, so it never takes focus or eats input. UI::update calls render() while the
// Viewport window is current.
export class GameHudOverlay final
{
public:

	void render(const Rect& viewport)
	{
		const HudSettings& hudSettings = Globals::settings.hud;
		if (!hudSettings.enabled)
			return;
		const glm::ivec2 size = viewport.getSize();
		if (size.x <= 0 || size.y <= 0)
			return;
		Globals::gameHud.snapshot(m_hud); // into the kept copy: no per-frame vector/string allocations
		const GameHud::Snapshot& hud = m_hud;
		if (!hud.hotbarActive)
			Globals::gameHud.setSlotScreenRects({}); // nothing drawn = nothing clickable
		if (!hud.popup.active)
			Globals::gameHud.setPopupButtonRects({});
		if (!hud.hotbarActive && hud.bars.empty() && hud.counters.empty() && hud.worldLabels.empty()
			&& !hud.popup.active && !hud.crosshair)
			return;

		ImDrawList* dl = ImGui::GetWindowDrawList();
		const ImVec2 vpMin((float)viewport.min.x, (float)viewport.min.y);
		const ImVec2 vpMax((float)viewport.max.x, (float)viewport.max.y);
		dl->PushClipRect(vpMin, vpMax, true);

		ImFont* font = ImGui::GetFont();
		const float s = hudSettings.scale;
		const float alpha = hudSettings.opacity;
		const auto col = [alpha](float r, float g, float b, float a)
		{
			return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a * alpha));
		};
		const auto colV = [alpha](const glm::vec3& c, float a)
		{
			return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, a * alpha));
		};
		// Every string draws twice, shadow first -- the HUD sits over arbitrary scene content.
		const auto text = [&](ImVec2 pos, float fontSize, ImU32 color, const char* str)
		{
			dl->AddText(font, fontSize, ImVec2(pos.x + 1.0f, pos.y + 1.0f), col(0.0f, 0.0f, 0.0f, 0.7f), str);
			dl->AddText(font, fontSize, pos, color, str);
		};
		const float fontSize = ImGui::GetFontSize() * s;
		constexpr float noWrap = 1.0e30f; // CalcTextSizeA max width: never wrap
		char buf[64];

		// ---- the crosshair: the third-person game aims at the viewport center ----
		if (hud.crosshair)
		{
			const ImVec2 c((vpMin.x + vpMax.x) * 0.5f, (vpMin.y + vpMax.y) * 0.5f);
			const float arm = 7.0f * s, gap = 2.5f * s;
			for (int pass = 0; pass < 2; ++pass) // dark outline, then the light cross
			{
				const ImU32 color = pass == 0 ? col(0.0f, 0.0f, 0.0f, 0.6f) : col(1.0f, 1.0f, 1.0f, 0.9f);
				const float width = (pass == 0 ? 3.5f : 1.5f) * s;
				dl->AddLine(ImVec2(c.x - arm, c.y), ImVec2(c.x - gap, c.y), color, width);
				dl->AddLine(ImVec2(c.x + gap, c.y), ImVec2(c.x + arm, c.y), color, width);
				dl->AddLine(ImVec2(c.x, c.y - arm), ImVec2(c.x, c.y - gap), color, width);
				dl->AddLine(ImVec2(c.x, c.y + gap), ImVec2(c.x, c.y + arm), color, width);
			}
		}

		// ---- top left: THE STATUS PANEL. A bar's or a counter's name may be "Group|Label": the entries of one group
		// ---- stand together under the group's title (its bars, then its counters), the groups in the order of their
		// ---- first entry; names with no group come first, with no title. The group "Hint" is not in the panel: its
		// ---- counters are the HINT LINES at the top centre (what the keys do now, why a placement fails).
		{
			constexpr oc::string_view c_hintGroup = "Hint";
			const auto groupOf = [](const oc::string& name)
			{
				const size_t bar = name.find('|');
				return bar == oc::string::npos ? oc::string_view() : oc::string_view(name.data(), bar);
			};
			const auto labelOf = [](const oc::string& name)
			{
				const size_t bar = name.find('|');
				return bar == oc::string::npos ? name.c_str() : name.c_str() + bar + 1;
			};
			const auto counterValue = [&](const HudCounter& counter) -> const char*
			{
				if (!counter.text.empty()) // a text counter (the match clock) shows its string instead of the number
					return counter.text.c_str();
				snprintf(buf, sizeof(buf), "%.*f", counter.decimals, counter.value);
				return buf;
			};
			oc::small_vector<oc::string_view, 12> groups;
			const auto addGroup = [&](oc::string_view group)
			{
				if (group == c_hintGroup || oc::find(groups.begin(), groups.end(), group) != groups.end())
					return;
				groups.push_back(group);
				if (group.empty()) // the entries with no group: first
					for (size_t i = groups.size() - 1; i > 0; --i)
						oc::swap(groups[i], groups[i - 1]);
			};
			for (const HudBar& bar : hud.bars)
				addGroup(groupOf(bar.name));
			for (const HudCounter& counter : hud.counters)
				addGroup(groupOf(counter.name));

			const float margin = 12.0f * s, pad = 10.0f * s;
			const float rowW = 250.0f * s;
			const float barH = 19.0f * s, barGap = 5.0f * s;
			const float rowH = fontSize + 4.0f * s;
			const float titleSize = fontSize * 0.82f, titleH = titleSize + 5.0f * s, groupGap = 9.0f * s;
			const float x = vpMin.x + margin + pad;
			// One pass measures (the panel's background goes under everything), one draws.
			const auto layout = [&](bool draw)
			{
				float y = vpMin.y + margin + pad;
				bool first = true;
				for (const oc::string_view group : groups)
				{
					if (!first)
						y += groupGap;
					first = false;
					if (!group.empty())
					{
						if (draw)
						{
							const ImVec2 size = font->CalcTextSizeA(titleSize, noWrap, 0.0f, group.data(), group.data() + group.size());
							dl->AddText(font, titleSize, ImVec2(x, y), col(0.62f, 0.68f, 0.78f, 1.0f), group.data(), group.data() + group.size());
							dl->AddLine(ImVec2(x + size.x + 6.0f * s, y + titleSize * 0.55f), ImVec2(x + rowW, y + titleSize * 0.55f),
								col(0.62f, 0.68f, 0.78f, 0.35f), 1.0f * s);
						}
						y += titleH;
					}
					for (const HudBar& bar : hud.bars)
					{
						if (groupOf(bar.name) != group)
							continue;
						if (draw)
						{
							const ImVec2 bMin(x, y), bMax(x + rowW, y + barH);
							dl->AddRectFilled(bMin, bMax, col(0.0f, 0.0f, 0.0f, 0.55f), 3.0f * s);
							const float frac = glm::clamp(bar.value / bar.maxValue, 0.0f, 1.0f); // maxValue > 0 guaranteed by setBar
							if (frac > 0.0f)
								dl->AddRectFilled(bMin, ImVec2(x + rowW * frac, y + barH), colV(bar.color * 0.8f, 0.95f), 3.0f * s);
							dl->AddRect(bMin, bMax, col(0.0f, 0.0f, 0.0f, 0.8f), 3.0f * s, 0, 1.0f * s);
							const float textY = y + (barH - fontSize) * 0.5f;
							text(ImVec2(x + 6.0f * s, textY), fontSize, col(1.0f, 1.0f, 1.0f, 1.0f), labelOf(bar.name));
							formatBarValue(buf, sizeof(buf), bar.value, bar.maxValue);
							const ImVec2 valSize = font->CalcTextSizeA(fontSize, noWrap, 0.0f, buf);
							text(ImVec2(x + rowW - valSize.x - 6.0f * s, textY), fontSize, col(1.0f, 1.0f, 1.0f, 1.0f), buf);
						}
						y += barH + barGap;
					}
					for (const HudCounter& counter : hud.counters)
					{
						if (groupOf(counter.name) != group)
							continue;
						// The label left, the value right. A value too long for the row goes on a line of its own.
						const char* label = labelOf(counter.name);
						const char* value = counterValue(counter);
						const ImVec2 labelSize = font->CalcTextSizeA(fontSize, noWrap, 0.0f, label);
						const ImVec2 valSize = font->CalcTextSizeA(fontSize, noWrap, 0.0f, value);
						const bool wrap = labelSize.x + valSize.x + 10.0f * s > rowW;
						if (draw)
						{
							text(ImVec2(x, y), fontSize, col(0.8f, 0.82f, 0.85f, 1.0f), label);
							text(ImVec2(x + glm::max(rowW - valSize.x, 0.0f), wrap ? y + rowH : y), fontSize, colV(counter.color, 1.0f), value);
						}
						y += wrap ? rowH * 2.0f : rowH;
					}
				}
				return y;
			};
			if (!groups.empty())
			{
				const float bottom = layout(false);
				dl->AddRectFilled(ImVec2(vpMin.x + margin, vpMin.y + margin), ImVec2(x + rowW + pad, bottom + pad - 3.0f * s),
					col(0.05f, 0.06f, 0.08f, 0.62f), 7.0f * s);
				layout(true);
			}

			// THE HINT LINES: "Label  value" in a dark pill each, centred at the top, one under the other.
			float hintY = vpMin.y + margin;
			for (const HudCounter& counter : hud.counters)
			{
				if (groupOf(counter.name) != c_hintGroup)
					continue;
				const char* label = labelOf(counter.name);
				const char* value = counterValue(counter);
				const ImVec2 labelSize = font->CalcTextSizeA(fontSize, noWrap, 0.0f, label);
				const ImVec2 valSize = font->CalcTextSizeA(fontSize, noWrap, 0.0f, value);
				const float between = 10.0f * s, padX = 12.0f * s, padY = 4.0f * s;
				const float width = labelSize.x + between + valSize.x;
				const float left = (vpMin.x + vpMax.x) * 0.5f - width * 0.5f;
				dl->AddRectFilled(ImVec2(left - padX, hintY), ImVec2(left + width + padX, hintY + fontSize + padY * 2.0f),
					col(0.05f, 0.06f, 0.08f, 0.62f), (fontSize + padY * 2.0f) * 0.5f);
				text(ImVec2(left, hintY + padY), fontSize, col(0.62f, 0.68f, 0.78f, 1.0f), label);
				text(ImVec2(left + labelSize.x + between, hintY + padY), fontSize, colV(counter.color, 1.0f), value);
				hintY += fontSize + padY * 2.0f + 4.0f * s;
			}
		}

		// ---- world-anchored labels (screenPos pre-projected by gameplay): title above the bar,
		// ---- the bar centered on the anchor, info lines below. Drawn under the hotbar. ----
		for (const HudWorldLabel& label : hud.worldLabels)
		{
			const float e = label.emphasized ? 1.3f : 1.0f;
			if (label.screenPos.x < vpMin.x - 100.0f || label.screenPos.x > vpMax.x + 100.0f
				|| label.screenPos.y < vpMin.y - 100.0f || label.screenPos.y > vpMax.y + 100.0f)
				continue; // fully off the viewport (the clip rect would eat it anyway)
			const float labelFont = fontSize * 0.78f * e;
			const float titleFont = fontSize * 0.95f * e; // the type tag reads at a glance
			float y = label.screenPos.y;
			float top = y; // the stack grows UPWARD from here: title, then the warning bubble
			if (!label.title.empty())
			{
				const ImVec2 ts = font->CalcTextSizeA(titleFont, noWrap, 0.0f, label.title.c_str());
				text(ImVec2(label.screenPos.x - ts.x * 0.5f, y - ts.y - 2.0f * s), titleFont,
					col(1.0f, 1.0f, 1.0f, 1.0f), label.title.c_str());
				top -= ts.y + 2.0f * s;
			}
			// WARNING BUBBLE: a bordered box above everything else, in the problem's own colour.
			if (!label.warning.empty())
			{
				const float padX = 5.0f * s * e;
				const float padY = 2.0f * s * e;
				const ImVec2 ws = font->CalcTextSizeA(labelFont, noWrap, 0.0f, label.warning.c_str());
				const ImVec2 bMin(label.screenPos.x - ws.x * 0.5f - padX,
					top - ws.y - padY * 2.0f - 3.0f * s);
				const ImVec2 bMax(bMin.x + ws.x + padX * 2.0f, bMin.y + ws.y + padY * 2.0f);
				dl->AddRectFilled(bMin, bMax, col(0.07f, 0.07f, 0.09f, 0.88f), 3.0f * s);
				dl->AddRect(bMin, bMax, colV(label.warningColor, 0.95f), 3.0f * s, 0, 1.0f * s);
				text(ImVec2(bMin.x + padX, bMin.y + padY), labelFont, colV(label.warningColor, 1.0f),
					label.warning.c_str());
			}
			const auto miniBar = [&](float value, float maxValue, const glm::vec3& color)
			{
				const float barW = 52.0f * s * e;
				const float barH = 6.0f * s * e;
				const ImVec2 bMin(label.screenPos.x - barW * 0.5f, y);
				const ImVec2 bMax(label.screenPos.x + barW * 0.5f, y + barH);
				dl->AddRectFilled(bMin, bMax, col(0.06f, 0.06f, 0.08f, 0.75f), 2.0f * s);
				const float frac = glm::clamp(value / maxValue, 0.0f, 1.0f);
				if (frac > 0.0f)
					dl->AddRectFilled(bMin, ImVec2(bMin.x + barW * frac, bMax.y), colV(color, 0.95f), 2.0f * s);
				dl->AddRect(bMin, bMax, col(0.0f, 0.0f, 0.0f, 0.9f), 2.0f * s, 0, 1.0f * s);
				y += barH + 3.0f * s;
			};
			if (label.barMax > 0.0f)
				miniBar(label.barValue, label.barMax, label.barColor);
			if (label.bar2Max > 0.0f)
				miniBar(label.bar2Value, label.bar2Max, label.bar2Color);
			if (label.bar3Max > 0.0f)
				miniBar(label.bar3Value, label.bar3Max, label.bar3Color);
			// info: '\n'-separated lines, centered under the bar
			const char* line = label.info.c_str();
			while (*line)
			{
				const char* end = strchr(line, '\n');
				const size_t len = end ? size_t(end - line) : strlen(line);
				char lineBuf[96];
				snprintf(lineBuf, sizeof(lineBuf), "%.*s", (int)len, line);
				const ImVec2 ts = font->CalcTextSizeA(labelFont, noWrap, 0.0f, lineBuf);
				text(ImVec2(label.screenPos.x - ts.x * 0.5f, y), labelFont, col(0.9f, 0.9f, 0.9f, 1.0f), lineBuf);
				y += ts.y + 1.0f * s;
				line += len + (end ? 1 : 0);
			}
		}

		// ---- world-anchored POPUP (the barracks' unit-type picker): a box centered above the
		// ---- anchor -- title on top, one button per entry in a row. Button rects are reported
		// ---- back for click resolution; the selected entry and the hovered one light up. ----
		if (hud.popup.active && !hud.popup.buttons.empty())
		{
			const HudPopup& popup = hud.popup;
			const int n = (int)popup.buttons.size();
			const float btnW = 74.0f * s;
			const float btnH = 40.0f * s;
			const float pad = 4.0f * s;
			const float labelFont = fontSize * 0.9f;
			const float subFont = fontSize * 0.7f;
			const float titleH = popup.title.empty() ? 0.0f : fontSize + pad;
			const float boxW = n * btnW + (n + 1) * pad;
			const float boxH = titleH + btnH + 2.0f * pad;
			// Clear of the label's title line (the label is drawn under this box's anchor).
			const float anchorGap = fontSize * 0.95f * 1.3f + 8.0f * s;
			const ImVec2 bMin(popup.screenPos.x - boxW * 0.5f, popup.screenPos.y - anchorGap - boxH);
			const ImVec2 bMax(bMin.x + boxW, bMin.y + boxH);
			dl->AddRectFilled(bMin, bMax, col(0.06f, 0.06f, 0.08f, 0.85f), 5.0f * s);
			dl->AddRect(bMin, bMax, col(0.5f, 0.5f, 0.55f, 0.8f), 5.0f * s, 0, 1.0f * s);
			if (!popup.title.empty())
			{
				const ImVec2 ts = font->CalcTextSizeA(fontSize, noWrap, 0.0f, popup.title.c_str());
				text(ImVec2(bMin.x + (boxW - ts.x) * 0.5f, bMin.y + pad * 0.5f), fontSize,
					col(1.0f, 1.0f, 1.0f, 1.0f), popup.title.c_str());
			}
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			oc::small_vector<glm::vec4, 16> rects; // stack: this runs on the widget-pass job
			rects.resize(n);
			for (int i = 0; i < n; ++i)
			{
				const HudPopupButton& button = popup.buttons[i];
				const ImVec2 sMin(bMin.x + pad + i * (btnW + pad), bMin.y + titleH + pad);
				const ImVec2 sMax(sMin.x + btnW, sMin.y + btnH);
				rects[i] = glm::vec4(sMin.x, sMin.y, sMax.x, sMax.y);
				const bool hovered = mouse.x >= sMin.x && mouse.x <= sMax.x && mouse.y >= sMin.y && mouse.y <= sMax.y;
				dl->AddRectFilled(sMin, sMax, button.selected ? col(0.12f, 0.30f, 0.18f, 0.95f)
					: hovered ? col(0.16f, 0.18f, 0.22f, 0.9f) : col(0.10f, 0.10f, 0.13f, 0.8f), 4.0f * s);
				dl->AddRect(sMin, sMax, button.selected ? col(0.3f, 1.0f, 0.4f, 0.95f)
					: hovered ? col(1.0f, 1.0f, 1.0f, 0.8f) : col(0.5f, 0.5f, 0.55f, 0.6f), 4.0f * s, 0,
					button.selected ? 2.0f * s : 1.0f * s);
				const ImVec2 ls = font->CalcTextSizeA(labelFont, noWrap, 0.0f, button.label.c_str());
				const float textBlockH = ls.y + (button.sub.empty() ? 0.0f : subFont + 1.0f * s);
				float ty = sMin.y + (btnH - textBlockH) * 0.5f;
				text(ImVec2(sMin.x + (btnW - ls.x) * 0.5f, ty), labelFont, col(1.0f, 1.0f, 1.0f, 1.0f), button.label.c_str());
				if (!button.sub.empty())
				{
					ty += ls.y + 1.0f * s;
					const ImVec2 ss = font->CalcTextSizeA(subFont, noWrap, 0.0f, button.sub.c_str());
					text(ImVec2(sMin.x + (btnW - ss.x) * 0.5f, ty), subFont, col(0.8f, 0.8f, 0.8f, 1.0f), button.sub.c_str());
				}
			}
			Globals::gameHud.setPopupButtonRects(oc::span<const glm::vec4>(rects.data(), rects.size()));
		}

		// ---- bottom LEFT: the hotbar (one row, or a columns-wide GRID -- the RTS QWER/ASDF/ZXCV
		// ---- pattern -- laid out row-major, bottom-anchored). Each slot's rect is reported back so
		// ---- clicks can be resolved against it, and the slot under the cursor lights up. ----
		if (hud.hotbarActive)
		{
			const float slot = hudSettings.hotbarSlotSize * s;
			const float pad = 5.0f * s;
			const float margin = 14.0f * s;
			// ONE ROW (columns <= 0) is a BAR: wide slots (a caption fits at full size), centred at the bottom of the
			// viewport on a dark plate, the armed slot in gold, ONLY as many slots as are assigned (up to the last
			// one), and the TAB STRIP (setTabs) over it. A grid stays square, all its slots, bottom left.
			const bool bar = hud.columns <= 0;
			int shown = GameHud::NumSlots;
			if (bar)
			{
				shown = 1;
				for (int i = 0; i < GameHud::NumSlots; ++i)
					if (hud.slots[i].used)
						shown = i + 1;
			}
			const int columns = hud.columns > 0 ? hud.columns : shown;
			const int rows = (shown + columns - 1) / columns;
			const float totalH = rows * slot + (rows - 1) * pad;
			const float slotW = bar ? slot * 1.45f : slot;
			const float totalW = columns * slotW + (columns - 1) * pad;
			const float x0 = bar ? (vpMin.x + vpMax.x - totalW) * 0.5f : vpMin.x + margin;
			const float y0 = vpMax.y - totalH - margin;
			if (bar)
				dl->AddRectFilled(ImVec2(x0 - pad * 1.5f, y0 - pad * 1.5f), ImVec2(x0 + totalW + pad * 1.5f, y0 + totalH + pad * 1.5f),
					col(0.03f, 0.03f, 0.04f, 0.55f), 8.0f * s);
			const float keyFontSize = fontSize * 0.95f;
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			glm::vec4 rects[GameHud::NumSlots] = {}; // a slot not drawn keeps an empty rect: no hit
			const HudSlot* cardSlot = nullptr; // the hovered slot's hover card, drawn after the grid
			ImVec2 cardAnchor(0.0f, 0.0f);
			// THE TAB STRIP (a bar only): the page names in a row over the bar's plate, centred, the open one in gold.
			// Each tab's rect goes back for the clicks (GameHud::tabAtScreenPos).
			if (bar && hud.tabCount > 0)
			{
				const float tabFont = fontSize * 0.95f;
				const float tabH = tabFont + 8.0f * s;
				const float tabPadX = 10.0f * s;
				float tabW[GameHud::MaxTabs] = {};
				float stripW = 0.0f;
				for (int t = 0; t < hud.tabCount; ++t)
				{
					tabW[t] = font->CalcTextSizeA(tabFont, noWrap, 0.0f, hud.tabLabels[t].c_str()).x + tabPadX * 2.0f;
					stripW += tabW[t] + (t > 0 ? pad : 0.0f);
				}
				float tx = (vpMin.x + vpMax.x - stripW) * 0.5f;
				const float ty = y0 - pad * 1.5f - pad - tabH;
				glm::vec4 tabRects[GameHud::MaxTabs];
				for (int t = 0; t < hud.tabCount; ++t)
				{
					const ImVec2 tMin(tx, ty), tMax(tx + tabW[t], ty + tabH);
					tabRects[t] = glm::vec4(tMin.x, tMin.y, tMax.x, tMax.y);
					const bool open = t == hud.selectedTab;
					const bool hovered = mouse.x >= tMin.x && mouse.x <= tMax.x && mouse.y >= tMin.y && mouse.y <= tMax.y;
					dl->AddRectFilled(tMin, tMax, open ? col(0.16f, 0.13f, 0.06f, 0.9f)
						: hovered ? col(0.16f, 0.18f, 0.22f, 0.85f) : col(0.04f, 0.04f, 0.05f, 0.6f), 5.0f * s);
					dl->AddRect(tMin, tMax, open ? col(1.0f, 0.82f, 0.35f, 1.0f)
						: hovered ? col(1.0f, 1.0f, 1.0f, 0.8f) : col(0.5f, 0.5f, 0.55f, 0.5f), 5.0f * s, 0, open ? 2.0f * s : 1.0f * s);
					const ImVec2 ts = font->CalcTextSizeA(tabFont, noWrap, 0.0f, hud.tabLabels[t].c_str());
					text(ImVec2(tMin.x + (tabW[t] - ts.x) * 0.5f, tMin.y + (tabH - ts.y) * 0.5f), tabFont,
						open ? col(1.0f, 0.88f, 0.5f, 1.0f) : col(0.85f, 0.85f, 0.85f, 1.0f), hud.tabLabels[t].c_str());
					tx += tabW[t] + pad;
				}
				Globals::gameHud.setTabScreenRects(oc::span<const glm::vec4>(tabRects, (size_t)hud.tabCount));
			}
			else
				Globals::gameHud.setTabScreenRects({});
			for (int i = 0; i < shown; ++i)
			{
				const float x = x0 + (i % columns) * (slotW + pad);
				const float y = y0 + (i / columns) * (slot + pad);
				const HudSlot& hudSlot = hud.slots[i];
				const bool selected = i == hud.selectedSlot;
				const ImVec2 sMin(x, y), sMax(x + slotW, y + slot);
				rects[i] = glm::vec4(sMin.x, sMin.y, sMax.x, sMax.y);
				// hover: only ASSIGNED slots light up -- an empty cell is not a button
				const bool hovered = hudSlot.used && mouse.x >= sMin.x && mouse.x <= sMax.x
					&& mouse.y >= sMin.y && mouse.y <= sMax.y;
				if (hovered && !hudSlot.tooltip.empty())
				{
					cardSlot = &hudSlot;
					cardAnchor = sMin;
				}
				dl->AddRectFilled(sMin, sMax, selected ? col(0.10f, 0.12f, 0.16f, 0.9f)
					: hovered ? col(0.16f, 0.18f, 0.22f, 0.85f) : col(0.06f, 0.06f, 0.08f, 0.65f), 5.0f * s);
				if (selected)
					dl->AddRect(ImVec2(sMin.x - 2.0f * s, sMin.y - 2.0f * s), ImVec2(sMax.x + 2.0f * s, sMax.y + 2.0f * s),
						bar ? col(1.0f, 0.82f, 0.35f, 1.0f) : col(1.0f, 1.0f, 1.0f, 0.95f), 6.0f * s, 0, 2.5f * s);
				else if (hovered)
					dl->AddRect(sMin, sMax, col(1.0f, 1.0f, 1.0f, 0.8f), 5.0f * s, 0, 2.0f * s);
				else
					dl->AddRect(sMin, sMax, col(0.5f, 0.5f, 0.55f, 0.6f), 5.0f * s, 0, 1.0f * s);
				// the key that selects this slot, top left corner
				text(ImVec2(sMin.x + 3.0f * s, sMin.y + 2.0f * s), keyFontSize, col(0.7f, 0.7f, 0.7f, 0.9f), hud.keyLabels[i].c_str());
				if (!hudSlot.used)
					continue;
				// item label centered, shrunk to fit when long (icons can come later; text always
				// works). Slot captions are short tags (3-5 chars), so they carry the slot: the
				// base size is deliberately large and only over-long labels scale back.
				if (!hudSlot.label.empty())
				{
					float labelSize = fontSize * hudSettings.hotbarTextScale;
					ImVec2 ts = font->CalcTextSizeA(labelSize, noWrap, 0.0f, hudSlot.label.c_str());
					const float maxW = slotW - 8.0f * s;
					if (ts.x > maxW)
					{
						labelSize *= maxW / ts.x;
						ts = font->CalcTextSizeA(labelSize, noWrap, 0.0f, hudSlot.label.c_str());
					}
					text(ImVec2(x + (slotW - ts.x) * 0.5f, y + (slot - ts.y) * 0.5f), labelSize, col(1.0f, 1.0f, 1.0f, 1.0f), hudSlot.label.c_str());
				}
				if (hudSlot.count > 0) // stack count, bottom right
				{
					snprintf(buf, sizeof(buf), "%d", hudSlot.count);
					const ImVec2 cs = font->CalcTextSizeA(keyFontSize, noWrap, 0.0f, buf);
					text(ImVec2(sMax.x - cs.x - 3.0f * s, sMax.y - cs.y - 2.0f * s), keyFontSize, col(1.0f, 0.95f, 0.6f, 1.0f), buf);
				}
			}
			Globals::gameHud.setSlotScreenRects(rects);

			// ---- HOVER CARD: the hovered slot's '\n'-separated tooltip in a box ABOVE the
			// ---- hotbar - first line the name, then the description and the metrics.
			// ---- Drawn after the grid so it sits over the neighbouring slots. The metric lines
			// ---- share one "<sign> <value> <unit>" column: '+' output (green), '-' input or the
			// ---- build cost (orange), '=' a capacity it banks (blue), so a card scans at a glance.
			if (cardSlot)
			{
				const float titleFont = fontSize;
				const float bodyFont = fontSize * 0.85f;
				const float padC = 7.0f * s;
				const float lineGap = 2.0f * s;
				const auto forEachLine = [&](auto&& fn)
				{
					const char* line = cardSlot->tooltip.c_str();
					bool firstLine = true;
					while (*line)
					{
						const char* end = strchr(line, '\n');
						const size_t len = end ? size_t(end - line) : strlen(line);
						char lineBuf[192];
						snprintf(lineBuf, sizeof(lineBuf), "%.*s", (int)len, line);
						fn(lineBuf, firstLine);
						firstLine = false;
						line += len + (end ? 1 : 0);
					}
				};
				float cardW = 0.0f, cardH = 0.0f;
				forEachLine([&](const char* txt, bool isTitle)
				{
					const ImVec2 ts = font->CalcTextSizeA(isTitle ? titleFont : bodyFont, noWrap, 0.0f, txt);
					cardW = glm::max(cardW, ts.x);
					cardH += ts.y + lineGap;
				});
				const float boxW = cardW + padC * 2.0f;
				const float boxH = cardH - lineGap + padC * 2.0f;
				const float bx = glm::clamp(cardAnchor.x, vpMin.x + 4.0f * s,
					glm::max(vpMax.x - 4.0f * s - boxW, vpMin.x + 4.0f * s));
				const float by = glm::max(y0 - boxH - 8.0f * s, vpMin.y + 4.0f * s);
				dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + boxW, by + boxH),
					col(0.05f, 0.05f, 0.07f, 0.94f), 5.0f * s);
				dl->AddRect(ImVec2(bx, by), ImVec2(bx + boxW, by + boxH),
					col(0.65f, 0.68f, 0.75f, 0.9f), 5.0f * s, 0, 1.0f * s);
				float ly = by + padC;
				forEachLine([&](const char* txt, bool isTitle)
				{
					const float f = isTitle ? titleFont : bodyFont;
					const ImU32 c = isTitle ? col(1.0f, 1.0f, 1.0f, 1.0f)
						: txt[0] == '+' ? col(0.45f, 0.95f, 0.55f, 1.0f)  // output
						: txt[0] == '-' ? col(1.0f, 0.65f, 0.3f, 1.0f)    // input (the cost too)
						: txt[0] == '=' ? col(0.45f, 0.72f, 1.0f, 1.0f)   // capacity it banks
						: col(0.82f, 0.82f, 0.86f, 1.0f);
					text(ImVec2(bx + padC, ly), f, c, txt);
					ly += font->CalcTextSizeA(f, noWrap, 0.0f, txt).y + lineGap;
				});
			}
		}

		dl->PopClipRect();
	}

private:

	// "72 / 100": integers when the values are whole, one decimal otherwise.
	static void formatBarValue(char* buf, size_t bufSize, float value, float maxValue)
	{
		// Whole numbers: values that are whole, and every large one (a store of thousands needs no decimal).
		const bool whole = maxValue >= 100.0f
			|| (glm::abs(value - glm::round(value)) < 0.001f && glm::abs(maxValue - glm::round(maxValue)) < 0.001f);
		snprintf(buf, bufSize, whole ? "%.0f / %.0f" : "%.1f / %.1f", value, maxValue);
	}

	GameHud::Snapshot m_hud; // the per-frame copy, kept so its vectors and strings keep their capacity
};
