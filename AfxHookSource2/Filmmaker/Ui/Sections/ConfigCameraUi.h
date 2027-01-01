#pragma once

// Config › Camera: the rows the section's cards are built from, and the card bodies themselves. The
// section (ConfigCameraSection.cpp) owns the list, the head, the status and the footer; the bodies
// live in ConfigCameraMotion.cpp (Smooth View, Handheld, Weapon Recoil, Weapon Bob, Viewmodel) and
// ConfigCameraLens.cpp (Depth of Field, Lens Flare, Lens Rain).
//
// Everything here is built from the shared widgets (UiWidgets.h) and UiDraw primitives. The few
// controls the shared set does not have yet (an option grid, a dropdown with a placeholder, colour
// swatches, a name field) are written here from those primitives; they are candidates for the set.
//
// Engine-free.

#include "../UiFonts.h"
#include "../UiSection.h"
#include "../UiShell.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace Filmmaker {
namespace Ui {
namespace CfgCam {

constexpr const char* kTimes = "\xC3\x97";   // the multiplication sign, as the boards set it
constexpr const char* kDegree = "\xC2\xB0";

// ---------------------------------------------------------------------------------------------- values

// A value row: the slider, its range and how the number reads. Label and tip are English, translated
// where they are drawn.
struct SliderDef {
	const char* id;
	const char* label;
	float min, max;
	int decimals;
	const char* unit;      // suffix of the readout ("", "%", "u" ...)
	bool offAtZero;        // reads "Off" at its minimum (a range that starts at 0)
	const char* tip;       // nullptr: none
	bool zeroFill = false; // fills from 0 (ranges that cross it)
};

inline float StepOf(int decimals) {
	float s = 1.0f;
	for (int i = 0; i < decimals; ++i) s *= 0.1f;
	return s;
}

// One value row. cur is what the engine holds; out is the dragged value when this returns true.
inline bool ValueRow(Column& col, const SliderDef& d, float cur, float& out, bool enabled = true) {
	float v = std::clamp(cur, d.min, d.max);
	SliderSpec spec;
	spec.min = d.min;
	spec.max = d.max;
	spec.step = StepOf(d.decimals);
	spec.fillFromZero = d.zeroFill;
	const char* text = (d.offAtZero && d.min == 0.0f && cur <= d.min) ? T("Off")
		: Fmt("%.*f%s", d.decimals, (double)cur, d.unit ? d.unit : "");
	const bool changed = SliderRow(d.id, col, T(d.label), v, spec, text, enabled);
	if (d.tip && *d.tip) Tooltip(T(d.tip));
	out = v;
	return changed;
}

// A value row whose command is "<prefix> <value> quiet", the way the Panorama sliders sent it.
inline bool CmdValueRow(PanelCtx& c, Column& col, const SliderDef& d, float cur, const char* prefix, bool enabled = true) {
	float v = cur;
	if (!ValueRow(col, d, cur, v, enabled)) return false;
	c.act.Run("%s %.*f quiet", prefix, d.decimals, (double)v);
	return true;
}

// A value row for one lens parameter: "mirv_filmmaker lens set <key> <value> quiet".
inline bool LensValueRow(PanelCtx& c, Column& col, int key, const SliderDef& d, bool enabled = true) {
	float v = 0.0f;
	if (!ValueRow(col, d, c.m.configCamera.lens[key], v, enabled)) return false;
	c.act.Run("mirv_filmmaker lens set %s %.*f quiet", LensModel::KeyName(key), d.decimals, (double)v);
	return true;
}

// ---------------------------------------------------------------------------------------------- switches

// A switch row that queues `command` when pressed. The state word reads On or Off unless stateText says more.
inline bool ToggleRow(PanelCtx& c, Column& col, const char* id, const char* label, bool on, const char* command,
	const char* tip = nullptr, bool enabled = true, const char* stateText = nullptr) {
	bool v = on;
	const bool hit = SwitchRow(id, col, T(label), v, stateText ? stateText : (on ? T("On") : T("Off")), enabled);
	if (tip && *tip) Tooltip(T(tip));
	if (hit) c.act.Run("%s", command);
	return hit;
}

// A switch row for one lens switch: "mirv_filmmaker lens set <key> 0|1 quiet".
inline bool LensToggleRow(PanelCtx& c, Column& col, const char* id, const char* label, int key, const char* tip = nullptr,
	bool enabled = true, const char* stateText = nullptr) {
	const bool on = c.m.configCamera.lens.On(key);
	bool v = on;
	const bool hit = SwitchRow(id, col, T(label), v, stateText ? stateText : (on ? T("On") : T("Off")), enabled);
	if (tip && *tip) Tooltip(T(tip));
	if (hit) c.act.Run("mirv_filmmaker lens set %s %d quiet", LensModel::KeyName(key), on ? 0 : 1);
	return hit;
}

// ---------------------------------------------------------------------------------------------- pickers

// A row's label column, the one the shared rows use (the panel's Column lines them all up).
inline float LabelWidth(const char* label) { return RowLabelWidth(label); }

inline void RowCaption(const Rect& row, const char* label, bool enabled) {
	if (!label || !*label) return;
	TextIn(ImGui::GetWindowDrawList(), FontRole::Body, row, enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), label, 0.0f);
}

// A pick-one with every option on screen: the name on its own line, the options under it in equal
// cells (the Panorama option grid). Never squeezes a caption: the column count drops until the longest
// fits. `reserve` is an option count whose height the grid always occupies, so a grid that lists fewer
// options (Slot against Type) leaves the rows below where they are. cellEnabled disables single cells.
// Returns the clicked index, -1 otherwise.
// widestHint sets the cell width the layout assumes when a wider list shares the grid's place.
inline int OptionGrid(Column& col, const char* id, const char* label, const char* const* labels, int n, int perRow,
	int selected, bool enabled = true, const bool* cellEnabled = nullptr, int reserve = 0, const char* tip = nullptr,
	float widestHint = 0.0f) {
	if (label && *label) {
		const Rect r = col.Take(20.0f);
		RowCaption(r, label, enabled);
		if (tip && *tip) {
			ImGui::ItemAdd(ImRect(r.min, r.max), ImGui::GetID(id));
			Tooltip(T(tip));
		}
	}
	float widest = widestHint;
	for (int i = 0; i < n; ++i) widest = std::max(widest, ButtonWidth(labels[i]));
	const float avail = col.Right() - col.Left();
	const float gap = S(6.0f);
	int cols = std::max(1, perRow);
	while (cols > 1 && (avail - gap * (float)(cols - 1)) / (float)cols < widest) --cols;
	const float cellW = (avail - gap * (float)(cols - 1)) / (float)cols;
	const int rows = (std::max(n, reserve) + cols - 1) / cols;
	int clicked = -1;
	ImGui::PushID(id);
	for (int r = 0; r < rows; ++r) {
		const Rect row = col.Row(Surf().controlH);
		for (int k = 0; k < cols; ++k) {
			const int i = r * cols + k;
			if (i >= n) break;
			const float x = row.min.x + (cellW + gap) * (float)k;
			ImGui::PushID(i);
			const bool ok = enabled && (!cellEnabled || cellEnabled[i]);
			if (Button("o", Rect(x, row.min.y, x + cellW, row.max.y), labels[i], i == selected ? ButtonKind::Primary : ButtonKind::Plain, ok))
				clicked = i;
			ImGui::PopID();
		}
	}
	ImGui::PopID();
	col.Gap(2.0f);
	return clicked;
}

// A dropdown row. While nothing in the list is current the field shows `placeholder` (the shared
// dropdown leaves it empty). Returns the picked index when a different option is chosen, -1 otherwise.
// rightReserve leaves room at the row's end for a button the caller draws (a delete cross).
inline int PickRow(Column& col, const char* id, const char* label, const char* const* options, int n, int current,
	const char* placeholder, bool enabled = true, const char* tip = nullptr, float rightReserve = 0.0f, Rect* rowOut = nullptr) {
	const Rect row = col.Row();
	if (rowOut) *rowOut = row;
	const float lw = LabelWidth(label);
	RowCaption(row, label, enabled);
	const Rect field(row.min.x + lw, row.min.y, row.max.x - rightReserve, row.max.y);
	const int picked = Dropdown(id, field, options, n, current, enabled);
	if (tip && *tip) Tooltip(T(tip));
	if ((current < 0 || current >= n) && placeholder && *placeholder)
		TextIn(ImGui::GetWindowDrawList(), FontRole::BodyStrong, Rect(field.min.x + S(9.0f), field.min.y, field.max.x - S(24.0f), field.max.y),
			enabled ? Ink::Faint : Fade(Ink::Faint, 0.45f), placeholder, 0.0f);
	return picked;
}

// Colour chips in a wrapping row after a label; the chosen one wears a ring. Returns the clicked index, -1 otherwise.
inline int Swatches(Column& col, const char* id, const char* label, const ImU32* colors, const char* const* names, int n,
	int selected) {
	const float lw = LabelWidth(label);
	const float chipW = S(34.0f), chipH = S(20.0f), gap = S(7.0f), lineH = S(26.0f);
	const float x0 = col.Left() + lw;
	const float avail = col.Right() - x0;
	const int perRow = std::max(1, (int)((avail + gap) / (chipW + gap)));
	const int rows = (n + perRow - 1) / perRow;
	const Rect block = col.Take(26.0f * (float)rows);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	RowCaption(Rect(block.min.x, block.min.y, block.min.x + lw, block.min.y + lineH), label, true);
	int clicked = -1;
	ImGui::PushID(id);
	for (int i = 0; i < n; ++i) {
		const int r = i / perRow, k = i % perRow;
		const float x = x0 + (chipW + gap) * (float)k;
		const float y = block.min.y + lineH * (float)r + (lineH - chipH) * 0.5f;
		const Rect chip(x, y, x + chipW, y + chipH);
		ImGui::PushID(i);
		const ImGuiID iid = ImGui::GetID("c");
		ImGui::ItemAdd(ImRect(chip.min, chip.max), iid);
		bool hovered = false, held = false;
		if (ImGui::ButtonBehavior(ImRect(chip.min, chip.max), iid, &hovered, &held)) clicked = i;
		if (hovered && names) Tooltip(names[i]);
		ImGui::PopID();
		dl->AddRectFilled(chip.min, chip.max, colors[i], S(3.0f));
		dl->AddRect(chip.min, chip.max, Rgb(0xffffff, 0x26), S(3.0f), 0, 1.0f);
		if (i == selected) dl->AddRect(chip.Inset(-S(3.0f)).min, chip.Inset(-S(3.0f)).max, Acc().base, S(5.0f), 0, S(2.0f));
		else if (hovered) dl->AddRect(chip.Inset(-S(2.0f)).min, chip.Inset(-S(2.0f)).max, Rgb(0xffffff, 0x55), S(4.0f), 0, S(1.5f));
	}
	ImGui::PopID();
	col.Gap(Metric::RowGap);
	return clicked;
}

// Keeps a typed preset name to the characters a console argument can carry in quotes and a file name can
// hold: of ASCII, letters, digits, space, - . _; and every letter beyond it (accented, Cyrillic, CJK).
inline int NameFilter(ImGuiInputTextCallbackData* d) {
	const unsigned ch = d->EventChar;
	if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == ' ' || ch == '-' || ch == '.' || ch == '_'
		|| ch >= 0xA0)   // past the C1 control characters
		return 0;
	return 1;
}

// A one-line text field. Returns true when Enter was pressed in it.
inline bool NameField(const char* id, const Rect& rIn, char* buf, int size, const char* hint,
	ImGuiInputTextCallback filter = NameFilter) {
	const Surface& s = Surf();
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	const float h = std::min(rIn.H(), S(Metric::SegH));
	const Rect r(rIn.min.x, rIn.min.y + (rIn.H() - h) * 0.5f, rIn.max.x, rIn.min.y + (rIn.H() + h) * 0.5f);
	const float rad = S(vf ? s.segRadius : s.controlRadius);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(r.min, r.max, s.field, rad);
	const float tx = r.min.x + S(9.0f);
	ImGui::PushID(id);
	ImGui::PushFont(Font(FontRole::Body));
	ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Text, Ink::Body);
	ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, Fade(Acc().base, 0.35f));
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
	const float th = ImGui::GetFontSize();
	ImGui::SetCursorScreenPos(ImVec2(tx, r.Center().y - th * 0.5f));
	ImGui::SetNextItemWidth(std::max(S(20.0f), r.max.x - S(9.0f) - tx));
	const bool enter = ImGui::InputText("##name", buf, (size_t)size,
		ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCharFilter, filter);
	const bool active = ImGui::IsItemActive();
	if (!buf[0] && !active) dl->AddText(Font(FontRole::Body), th, ImVec2(tx, r.Center().y - th * 0.5f), Ink::Faint, hint);
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(3);
	ImGui::PopFont();
	ImGui::PopID();
	dl->AddRect(r.min, r.max, active ? Acc().base : s.fieldLine, rad, 0, 1.0f);
	return enter;
}

// ---------------------------------------------------------------------------------------------- card bodies

// UI-only state of the Weapon Recoil card: the preset last loaded or saved, and the name being typed.
struct RecoilUi {
	std::string loaded;
	char name[41] = {};        // WeaponRecoilPresetBook takes 40 bytes; the field never cuts a character
	std::string deleteArmed;   // the preset whose bin was clicked, waiting for the confirm
};

void SmoothViewCard(PanelCtx& c, Column& col);
void HandheldCard(PanelCtx& c, Column& col);
void RecoilCard(PanelCtx& c, Column& col, RecoilUi& ui);
void BobCard(PanelCtx& c, Column& col);
void ViewmodelCard(PanelCtx& c, Column& col);
void DofCard(PanelCtx& c, Column& col);
void FlareCard(PanelCtx& c, Column& col);
void RainCard(PanelCtx& c, Column& col);

} // namespace CfgCam
} // namespace Ui
} // namespace Filmmaker
