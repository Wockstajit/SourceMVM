#include "UiSection.h"

#include "UiShell.h"

#include <imgui_internal.h>

#include <algorithm>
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
		width[i] = TextSize(FontRole::SmallStrong, labels[i]).x + S(16.0f);
	}
	const float room = area.W() - S(4.0f), lineH = S(Metric::SegH), gap = S(4.0f);
	const int picked = PickedTab(c, tabs, n);
	float y = area.min.y;
	for (int from = 0; from < n;) {
		int to = from + 1;
		for (float w = width[from]; to < n && w + width[to] <= room; ++to) w += width[to];
		if (draw) {
			int value = picked >= from && picked < to ? picked - from : -1;
			ImGui::PushID(from);
			if (Segmented("tabs", Rect(area.min.x, y, area.max.x, y + lineH), labels + from, to - from, value)) {
				c.ui.values[TabKey(tabs, n)] = (float)(from + value);
				c.ui.Touch();
			}
			ImGui::PopID();
		}
		y += lineH + gap;
		from = to;
	}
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

bool Group(PanelCtx& c, Column& col, const char* id, const char* title, bool primary, const char* summary) {
	if (!GroupOnTab(id)) return false;
	// Each group lines its own rows up, so opening one with longer labels moves nothing in the others.
	col.LabelScope(id);
	if (g_tab) {
		if (strchr(g_tab->groups, ' ')) GroupCaption(col, title);
		else col.Gap(4.0f);
		return true;
	}
	if (primary) {
		GroupCaption(col, title);
		return true;
	}
	bool& open = c.Flag(id, false);
	// The drawer: a quiet row that opens the group in place.
	col.Gap(6.0f);
	const Rect r = col.Take(38.0f);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(ImRect(r.min, r.max), iid);
	bool hovered = false, held = false;
	if (ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hovered, &held)) { open = !open; c.ui.Touch(); }
	dl->AddRectFilled(r.min, r.max, hovered ? Rgb(0xffffff, 0x10) : Rgb(0xffffff, 0x08), S(6.0f));
	dl->AddRect(r.min, r.max, Rgb(0xffffff, 0x17), S(6.0f), 0, 1.0f);
	TextIn(dl, FontRole::BodyStrong, Rect(r.min.x + S(12.0f), r.min.y, r.max.x, r.max.y), Ink::Body, title, 0.0f);
	const float chev = S(26.0f);
	if (summary && *summary && !open)
		TextIn(dl, FontRole::Small, Rect(r.min.x, r.min.y, r.max.x - chev, r.max.y), Rgb(0xaab2bd), summary, 1.0f);
	DrawIcon(dl, open ? Icon::ChevronDown : Icon::ChevronRight, ImVec2(r.max.x - S(14.0f), r.Center().y), S(12.0f),
		Rgb(0xaab2bd), 2.2f);
	if (open) col.Gap(4.0f);
	return open;
}

} // namespace Ui
} // namespace Filmmaker
