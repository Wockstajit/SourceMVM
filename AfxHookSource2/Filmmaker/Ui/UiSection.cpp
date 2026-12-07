#include "UiSection.h"

#include "UiShell.h"

#include <imgui_internal.h>

#include <cstring>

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

bool Group(PanelCtx& c, Column& col, const char* id, const char* title, bool primary, const char* summary) {
	bool& open = c.Flag(id, primary);
	// Each group lines its own rows up, so opening one with longer labels moves nothing in the others.
	col.LabelScope(id);
	if (CurrentScope().layout == Layout::Studio) {
		if (SectionHeader(id, col, title, open, summary, true)) c.ui.Touch();
		return open;
	}
	if (primary) {
		GroupCaption(col, title);
		return true;
	}
	// Viewfinder's drawer: a quiet row that opens the group in place.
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
