#include "UiSection.h"

#include "UiShell.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace Filmmaker {
namespace Ui {

bool& PanelCtx::Flag(const char* id, bool initial) {
	auto it = ui.flags.find(id);
	if (it == ui.flags.end()) it = ui.flags.emplace(id, initial).first;
	return it->second;
}

float& PanelCtx::Value(const char* id, float initial) {
	auto it = ui.values.find(id);
	if (it == ui.values.end()) it = ui.values.emplace(id, initial).first;
	return it->second;
}

Section* FindSection(const char* key) {
	if (!key || !*key) return nullptr;
	for (Section* s : Sections())
		if (!strcmp(s->Key(), key)) return s;
	return nullptr;
}

Section* FirstSection(Workspace workspace) {
	for (Section* s : Sections())
		if (s->Space() == workspace) return s;
	return nullptr;
}

namespace {

const InspectorTab* g_tab = nullptr; // the picked sub-tab while a tabbed inspector draws

// Whether `groups` ("a.b a.c") names `id`.
bool Names(const char* groups, const char* id) {
	const size_t n = strlen(id);
	for (const char* p = groups; (p = strstr(p, id)) != nullptr; p += n)
		if ((p == groups || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0')) return true;
	return false;
}

// Where the picked tab is kept: by the first group of the first tab and how many there are, so each card of
// a section, and each set of tabs a card can have, remembers its own ("tab.render.range.6").
std::string TabKey(const InspectorTab* tabs, int n) {
	const char* end = strchr(tabs[0].groups, ' ');
	return "tab." + (end ? std::string(tabs[0].groups, end) : std::string(tabs[0].groups)) + "." + std::to_string(n);
}

int PickedTab(PanelCtx& c, const InspectorTab* tabs, int n) {
	const auto it = c.ui.values.find(TabKey(tabs, n));
	return it != c.ui.values.end() ? std::clamp((int)it->second, 0, n - 1) : 0;
}

} // namespace

float InspectorTabs(PanelCtx& c, Section& sec, const Rect& area, bool draw) {
	const InspectorTab* tabs = nullptr;
	const int n = std::min(sec.Tabs(c, tabs), 12);
	if (n < 2) return 0.0f;
	// As many to a line as their names allow, so a long language wraps instead of cutting a tab off.
	const char* labels[12];
	float width[12];
	for (int i = 0; i < n; ++i) {
		labels[i] = T(tabs[i].label);
		width[i] = TextSize(FontRole::SmallStrong, labels[i]).x + S(18.0f);
	}
	const float gapX = S(4.0f);
	const float room = area.W();
	const float lineH = S(Metric::SegH), gapY = S(4.0f);
	const int picked = PickedTab(c, tabs, n);
	const Surface& s = Surf();
	const Accent& a = Acc();
	ImDrawList* dl = draw ? ImGui::GetWindowDrawList() : nullptr;
	float y = area.min.y;
	for (int from = 0; from < n;) {
		int to = from + 1;
		for (float w = width[from]; to < n && w + gapX + width[to] <= room; ++to) w += gapX + width[to];
		if (draw) {
			const int count = to - from;
			const float totalGap = gapX * (float)(count - 1);
			const float inner = std::max(S(16.0f), room - totalGap);
			float natural[12], tw[12];
			float sum = 0.0f;
			for (int k = 0; k < count; ++k) sum += natural[k] = width[from + k];
			const bool tight = sum > inner;
			if (tight) {
				for (int k = 0; k < count; ++k) natural[k] = std::max(S(24.0f), natural[k] - S(10.0f));
				float cap = inner / (float)count;
				for (int pass = 0; pass < count; ++pass) {
					float used = 0.0f;
					int wide = 0;
					for (int k = 0; k < count; ++k) {
						if (natural[k] <= cap) used += natural[k];
						else ++wide;
					}
					if (!wide) break;
					cap = std::max(cap, (inner - used) / (float)wide);
				}
				for (int k = 0; k < count; ++k) natural[k] = std::min(natural[k], cap);
			}
			bool fixed[12] = {};
			float free = inner;
			int left = count;
			for (int pass = 0; pass < count; ++pass) {
				const float share = left > 0 ? free / (float)left : 0.0f;
				bool ch = false;
				for (int k = 0; k < count; ++k)
					if (!fixed[k] && natural[k] > share) { fixed[k] = true; tw[k] = natural[k]; free -= natural[k]; --left; ch = true; }
				if (!ch) {
					for (int k = 0; k < count; ++k) if (!fixed[k]) tw[k] = share;
					break;
				}
			}
			ImGui::PushID("tabs");
			ImGui::PushID(from);
			float x = area.min.x;
			const float rad = S(s.controlRadius);
			for (int k = 0; k < count; ++k) {
				const int idx = from + k;
				const Rect tr(x, y, x + tw[k], y + lineH);
				x += tw[k] + gapX;
				ImGui::PushID(k);
				const ImGuiID tid = ImGui::GetID("t");
				bool hovered = false, held = false;
				const bool pressed = ImGui::ItemAdd(ImRect(tr.min, tr.max), tid)
					&& ImGui::ButtonBehavior(ImRect(tr.min, tr.max), tid, &hovered, &held);
				const float hot = Tween(tid + 1, hovered ? 1.0f : 0.0f, Motion::Hover);
				const bool on = idx == picked;
				if (on) {
					dl->AddRectFilled(tr.min, tr.max, a.tint, rad);
					const float barH = S(2.0f);
					dl->AddRectFilled(ImVec2(tr.min.x + S(6.0f), tr.max.y - barH), ImVec2(tr.max.x - S(6.0f), tr.max.y),
						a.base, barH * 0.5f);
				} else if (hot > 0.0f) {
					dl->AddRectFilled(tr.min, tr.max, Wash((uint32_t)(0x10 * hot)), rad);
				}
				ImGuiContext* g = ImGui::GetCurrentContext();
				if (g && g->NavCursorVisible && g->NavId == tid) FocusRing(dl, tr, rad);
				char cut[96];
				const char* shown = tight ? Ellipsize(FontRole::SmallStrong, labels[idx], tr.W() - S(6.0f), cut, (int)sizeof(cut)) : labels[idx];
				if (shown != labels[idx]) Tooltip(labels[idx]);
				const ImU32 ink = on ? Ink::Strong : Mix(Ink::Muted, Ink::Body, hot);
				TextIn(dl, FontRole::SmallStrong, tr, ink, shown, 0.5f);
				if (pressed && idx != picked) {
					c.ui.values[TabKey(tabs, n)] = (float)idx;
					c.ui.Touch();
				}
				ImGui::PopID();
			}
			ImGui::PopID();
			ImGui::PopID();
		}
		y += lineH + gapY;
		from = to;
	}
	if (draw)
		dl->AddLine(ImVec2(area.min.x, y + S(2.0f)), ImVec2(area.max.x, y + S(2.0f)), s.line, 1.0f);
	return y - area.min.y + S(8.0f);
}

const char* BeginTabs(PanelCtx& c, Section& sec) {
	const InspectorTab* tabs = nullptr;
	const int n = sec.Tabs(c, tabs);
	if (n < 2) return "inspector";
	g_tab = &tabs[PickedTab(c, tabs, n)];
	return g_tab->groups;
}

void EndTabs() { g_tab = nullptr; }

bool GroupOnTab(const char* id) { return !g_tab || Names(g_tab->groups, id); }

void ShowGroup(PanelCtx& c, const char* id) {
	c.Flag(id, false) = true;
	for (Section* s : Sections()) {
		const InspectorTab* tabs = nullptr;
		const int n = s->Tabs(c, tabs);
		for (int i = 0; n >= 2 && i < n; ++i)
			if (Names(tabs[i].groups, id)) c.ui.values[TabKey(tabs, n)] = (float)i;
	}
	c.ui.Touch();
}

void ShowTabFor(PanelCtx& c, Section& sec, const char* word) {
	const std::string want = std::string(";") + word + ";";
	const auto pickTab = [&] {
		const InspectorTab* tabs = nullptr;
		const int n = sec.Tabs(c, tabs);
		for (int i = 0; n >= 2 && i < n; ++i) {
			const std::string words = std::string(";") + tabs[i].label + ";" + (tabs[i].find ? tabs[i].find : "") + ";";
			if (words.find(want) == std::string::npos) continue;
			c.ui.values[TabKey(tabs, n)] = (float)i;
			c.ui.Touch();
			return true;
		}
		return false;
	};
	// The card named for it, then the picked card's tabs, then any other card's.
	const std::string cardKey = std::string(sec.Key()) + ".card";
	for (int i = 0; const char* words = sec.CardWords(i); ++i) {
		if ((std::string(";") + words + ";").find(want) == std::string::npos) continue;
		c.ui.values[cardKey] = (float)i;
		c.ui.Touch();
		pickTab();
		return;
	}
	if (pickTab() || !sec.CardWords(0)) return;
	const float was = c.Value(cardKey.c_str(), 0.0f);
	for (int i = 0; sec.CardWords(i); ++i) {
		c.ui.values[cardKey] = (float)i;
		if (pickTab()) return;
	}
	c.ui.values[cardKey] = was;
}

bool NavigateTo(PanelCtx& c, const char* sectionKey, const char* groupId, int cardIndex) {
	Section* sec = FindSection(sectionKey);
	if (!sec) return false;
	c.ui.workspace = sec->Space();
	c.ui.section[(int)sec->Space()] = sec->Key();
	if (cardIndex >= 0) {
		const std::string cardKey = std::string(sec->Key()) + ".card";
		c.ui.values[cardKey] = (float)cardIndex;
	}
	if (groupId && *groupId) {
		ShowGroup(c, groupId);
		c.ui.pendingGroup = groupId;
		c.ui.pendingGroupFrames = 3;
	}
	c.ui.Touch();
	return true;
}

bool Group(PanelCtx& c, Column& col, const char* id, const char* title, bool primary, const char* summary) {
	if (!GroupOnTab(id)) return false;
	// Each group lines its own rows up, so opening one with longer labels moves nothing in the others.
	col.LabelScope(id);
	if (g_tab) {
		if (strchr(g_tab->groups, ' ')) GroupCaption(col, title);
		else col.Gap(Metric::SpaceXs);
		return true;
	}
	if (primary) {
		GroupCaption(col, title);
		return true;
	}
	bool& open = c.Flag(id, false);
	// The drawer: a borderless tonal row separated by >=2x proximity spacing that opens in place.
	col.Gap(col.Used() > S(2.0f) ? Metric::SpaceMd : Metric::SpaceXs);
	const Rect r = col.Take(36.0f);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(ImRect(r.min, r.max), iid);
	bool hovered = false, held = false;
	if (ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hovered, &held)) { open = !open; c.ui.Touch(); }
	const float hot = Tween(iid + 1, hovered ? 1.0f : 0.0f, Motion::Hover);
	const Surface& s = Surf();
	const float rad = S(s.cardRadius);
	dl->AddRectFilled(r.min, r.max, Mix(s.card, s.cardHover, hot), rad);
	if (open) {
		const float barW = S(2.5f);
		dl->AddRectFilled(ImVec2(r.min.x, r.min.y + S(7.0f)), ImVec2(r.min.x + barW, r.max.y - S(7.0f)), Acc().base, barW * 0.5f);
	} else if (hot > 0.0f) {
		dl->AddRect(r.min, r.max, Fade(s.line, hot), rad, 0, 1.0f);
	}
	ImGuiContext* g = ImGui::GetCurrentContext();
	if (g && g->NavCursorVisible && g->NavId == iid) FocusRing(dl, r, rad);
	const float textX = r.min.x + S(12.0f);
	const float chev = S(26.0f);
	float titleRight = r.max.x - chev;
	if (summary && *summary && !open) {
		const float sw = TextSize(FontRole::Small, summary).x;
		TextIn(dl, FontRole::Small, Rect(r.min.x, r.min.y, r.max.x - chev, r.max.y), Ink::Muted, summary, 1.0f);
		titleRight = std::max(textX + S(24.0f), r.max.x - chev - sw - S(8.0f));
	}
	TextIn(dl, FontRole::BodyStrong, Rect(textX, r.min.y, titleRight, r.max.y),
		open || hovered ? Ink::Strong : Ink::Body, title, 0.0f);
	// Rotating triangle indicator (▸ -> ▾) animated on Motion::Open.
	const float ang = Tween(iid + 2, open ? 1.0f : 0.0f, Motion::Open) * 1.5707963f;
	const ImVec2 cc(r.max.x - S(14.0f), r.Center().y);
	const float k = S(3.8f), cs = std::cos(ang), sn = std::sin(ang);
	const ImVec2 base[3] = { ImVec2(-0.6f, -1.0f), ImVec2(1.0f, 0.0f), ImVec2(-0.6f, 1.0f) };
	ImVec2 tri[3];
	for (int i = 0; i < 3; ++i)
		tri[i] = ImVec2(cc.x + (base[i].x * cs - base[i].y * sn) * k, cc.y + (base[i].x * sn + base[i].y * cs) * k);
	dl->AddConvexPolyFilled(tri, 3, open ? Acc().base : Mix(Ink::Muted, Ink::Body, hot));
	if (open) col.Gap(Metric::SpaceXs);
	return open;
}

} // namespace Ui
} // namespace Filmmaker
