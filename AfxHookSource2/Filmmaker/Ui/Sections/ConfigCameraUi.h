#pragma once

// Config › Camera: the rows the section's cards are built from, and the card bodies themselves. The
// section (ConfigCameraSection.cpp) owns the list, the head, the status and the footer; the bodies
// live in ConfigCameraMotion.cpp (Smooth View, Handheld, Weapon Recoil, Weapon Bob, Viewmodel) and
// ConfigCameraLens.cpp (Depth of Field, Lens Flare, Lens Rain).
//
// Everything here is built from the shared widgets (UiWidgets.h) and UiDraw primitives. External
// callers across Look, Effects, Bots, Nodes, Ragdolls and Scene include this header, so every
// existing helper signature and SliderDef field order stays 100% source-compatible.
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
// where they are drawn. Trailing fields are default-initialized to preserve all external callers.
struct SliderDef {
	const char* id;
	const char* label;
	float min, max;
	int decimals;
	const char* unit;            // suffix of the readout ("", "%", "u" ...)
	bool offAtZero;              // reads "Off" at its minimum (a range that starts at 0)
	const char* tip;             // nullptr: none
	bool zeroFill = false;       // fills from 0 (ranges that cross it)
	float power = 1.0f;          // >1 gives finer control near min
	const char* prefix = nullptr;// optional prefix ("f/" for Aperture)
	bool hasDefault = false;     // renders default notch on track; right-click or dbl-click resets
	float defaultVal = 0.0f;     // reset target when hasDefault is true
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
	spec.power = d.power;
	spec.fillFromZero = d.zeroFill;
	spec.hasDefault = d.hasDefault;
	spec.defaultValue = d.defaultVal;
	const char* text = (d.offAtZero && d.min == 0.0f && cur <= d.min) ? T("Off")
		: Fmt("%s%.*f%s", d.prefix ? d.prefix : "", d.decimals, (double)cur, d.unit ? d.unit : "");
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

// ---------------------------------------------------------------------------------------------- disclosures

// Tier-2 collapsible disclosure row usable INSIDE tabbed Group() blocks without colliding with
// UiSection::Group() or ui-inspector-tabs-tests.mjs. Matches UiSection's drawer geometry (left title,
// right-aligned tabular FontRole::NumSmall summary, right-side rotating chevron) and opens a fresh
// label scope so inner labels never shift outer rows.
inline bool Disclosure(PanelCtx& c, Column& col, const char* id, const char* title, const char* summary = nullptr,
	bool defaultOpen = false, ImU32 summaryColor = Ink::Muted) {
	bool& open = c.Flag(id, defaultOpen);
	col.Gap(Metric::SpaceSm);
	const Rect r = col.Take(Metric::SectionH);
	const Surface& s = Surf();
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered = false, held = false;
	if (ImGui::ItemAdd(ImRect(r.min, r.max), iid) && ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hovered, &held)) {
		open = !open;
		c.ui.Touch();
	}
	const float hot = Tween(iid + 2, hovered ? 1.0f : 0.0f, Motion::Hover);
	const float rad = S(s.cardRadius);
	dl->AddRectFilled(r.min, r.max, Mix(s.card, s.cardHover, hot), rad);
	if (open) {
		const float barW = S(2.5f);
		dl->AddRectFilled(ImVec2(r.min.x, r.min.y + S(6.0f)), ImVec2(r.min.x + barW, r.max.y - S(6.0f)), Acc().base, barW * 0.5f);
	} else if (hot > 0.0f) {
		dl->AddRect(r.min, r.max, Fade(s.line, hot), rad, 0, 1.0f);
	}
	ImGuiContext* g = ImGui::GetCurrentContext();
	if (g && g->NavCursorVisible && g->NavId == iid) FocusRing(dl, r, rad);

	const float tx = r.min.x + S(12.0f);
	const float chev = S(26.0f);
	const float sumW = (summary && *summary && !open) ? TextSize(FontRole::NumSmall, summary).x + S(10.0f) : 0.0f;
	const float titleMax = std::max(S(40.0f), r.max.x - chev - sumW - tx);
	char cut[120];
	TextIn(dl, FontRole::BodyStrong, Rect(tx, r.min.y, tx + titleMax, r.max.y),
		(open || hovered) ? Ink::Strong : Ink::Body, Ellipsize(FontRole::BodyStrong, title, titleMax, cut, (int)sizeof(cut)), 0.0f);
	if (summary && *summary && !open) {
		const float sx = tx + std::min(titleMax, TextSize(FontRole::BodyStrong, title).x) + S(8.0f);
		char scut[160];
		const char* sText = Ellipsize(FontRole::NumSmall, summary, std::max(S(24.0f), r.max.x - chev - sx), scut, (int)sizeof(scut));
		TabularTextIn(dl, FontRole::NumSmall, Rect(sx, r.min.y, r.max.x - chev, r.max.y), summaryColor, sText, 1.0f);
	}

	const float ang = Tween(iid + 1, open ? 1.0f : 0.0f, Motion::Open) * 1.5707963f;
	const ImVec2 center(r.max.x - S(14.0f), r.Center().y);
	const float k = S(3.5f), cs = std::cos(ang), sn = std::sin(ang);
	const ImVec2 base[3] = { ImVec2(-0.6f, -1.0f), ImVec2(1.0f, 0.0f), ImVec2(-0.6f, 1.0f) };
	ImVec2 tri[3];
	for (int i = 0; i < 3; ++i)
		tri[i] = ImVec2(center.x + (base[i].x * cs - base[i].y * sn) * k, center.y + (base[i].x * sn + base[i].y * cs) * k);
	dl->AddConvexPolyFilled(tri, 3, open ? Acc().base : Mix(Ink::Muted, Ink::Body, hot));

	col.Gap(open ? Metric::SpaceXs : 2.0f);
	if (open) col.LabelScope(id);
	return open;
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
// fits. Selected cells use ButtonKind::Toggled (workspace accent tint + rim, never competing solid
// Primary CTA fill). `reserve` is an option count whose height the grid always occupies.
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
			if (Button("o", Rect(x, row.min.y, x + cellW, row.max.y), labels[i],
				i == selected ? ButtonKind::Toggled : ButtonKind::Plain, ok))
				clicked = i;
			ImGui::PopID();
		}
	}
	ImGui::PopID();
	col.Gap(2.0f);
	return clicked;
}

// A dropdown row. Delegates placeholder styling, keyboard navigation and focus ring to UiWidgets::Dropdown.
// rightReserve leaves room at the row's end for a button the caller draws (a delete cross).
inline int PickRow(Column& col, const char* id, const char* label, const char* const* options, int n, int current,
	const char* placeholder, bool enabled = true, const char* tip = nullptr, float rightReserve = 0.0f, Rect* rowOut = nullptr) {
	const Rect row = col.Row();
	if (rowOut) *rowOut = row;
	const float lw = LabelWidth(label);
	RowCaption(row, label, enabled);
	const Rect field(row.min.x + lw, row.min.y, row.max.x - rightReserve, row.max.y);
	const int picked = Dropdown(id, field, options, n, current, enabled, placeholder);
	if (tip && *tip) Tooltip(T(tip));
	return picked;
}

// Colour chips in a wrapping row under a label + visible selected colour name (WCAG 1.4.1 non-color-only cue);
// the chosen chip wears an accent ring. Returns the clicked index, -1 otherwise.
inline int Swatches(Column& col, const char* id, const char* label, const ImU32* colors, const char* const* names, int n,
	int selected, bool enabled = true) {
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Rect hdr = col.Take(20.0f);
	RowCaption(hdr, label, enabled);
	if (names && selected >= 0 && selected < n && names[selected] && *names[selected]) {
		TextIn(dl, FontRole::Small, hdr, enabled ? Ink::Muted : Fade(Ink::Muted, 0.45f), names[selected], 1.0f);
	}
	const float chipW = S(34.0f), chipH = S(22.0f), gap = S(7.0f), lineH = S(28.0f);
	const float x0 = col.Left();
	const float avail = col.Right() - x0;
	const int perRow = std::max(1, (int)((avail + gap) / (chipW + gap)));
	const int rows = (n + perRow - 1) / perRow;
	const Rect block = col.Take(28.0f * (float)rows);
	const Surface& s = Surf();
	int clicked = -1;
	ImGui::PushID(id);
	for (int i = 0; i < n; ++i) {
		const int r = i / perRow, k = i % perRow;
		const float x = x0 + (chipW + gap) * (float)k;
		const float y = block.min.y + lineH * (float)r + (lineH - chipH) * 0.5f;
		const Rect chip(x, y, x + chipW, y + chipH);
		ImGui::PushID(i);
		const ImGuiID iid = ImGui::GetID("c");
		const bool added = ImGui::ItemAdd(ImRect(chip.min, chip.max), iid);
		bool hovered = false, held = false;
		if (added && enabled && ImGui::ButtonBehavior(ImRect(chip.min, chip.max), iid, &hovered, &held)) clicked = i;
		if (names && names[i]) Tooltip(names[i]);
		ImGuiContext* g = ImGui::GetCurrentContext();
		const bool focused = enabled && g && g->NavCursorVisible && g->NavId == iid;
		ImGui::PopID();
		const ImU32 fill = enabled ? colors[i] : Fade(colors[i], 0.35f);
		dl->AddRectFilled(chip.min, chip.max, fill, S(3.0f));
		dl->AddRect(chip.min, chip.max, enabled ? s.controlLine : Fade(s.controlLine, 0.45f), S(3.0f), 0, 1.0f);
		if (i == selected) {
			const ImU32 ring = enabled ? Acc().base : Fade(Ink::Muted, 0.55f);
			dl->AddRect(chip.Inset(-S(2.5f)).min, chip.Inset(-S(2.5f)).max, ring, S(5.0f), 0, S(2.0f));
		} else if (enabled && hovered) {
			dl->AddRect(chip.Inset(-S(2.0f)).min, chip.Inset(-S(2.0f)).max, Wash(0x58), S(4.0f), 0, S(1.5f));
		}
		if (focused) FocusRing(dl, chip.Inset(-S(2.5f)), S(5.0f));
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

// A one-line text field. Delegates to UiWidgets::TextField with an inline '×' clear button when non-empty.
// Returns true when Enter was pressed in it.
inline bool NameField(const char* id, const Rect& rIn, char* buf, int size, const char* hint,
	ImGuiInputTextCallback filter = NameFilter) {
	const float clearReserve = (buf && buf[0]) ? S(26.0f) : 0.0f;
	const Rect fieldR(rIn.min.x, rIn.min.y, std::max(rIn.min.x + S(32.0f), rIn.max.x - clearReserve), rIn.max.y);
	const bool enter = TextField(id, fieldR, buf, size, hint, true, 0, filter);
	if (buf && buf[0]) {
		ImGui::PushID(id);
		const float bh = std::min(rIn.H(), S(Metric::SegH));
		const Rect cr(rIn.max.x - S(22.0f), rIn.Center().y - bh * 0.5f, rIn.max.x, rIn.Center().y + bh * 0.5f);
		if (IconButton("##clr", cr, Icon::Close, ButtonKind::Ghost, true, T("Clear"))) {
			buf[0] = '\0';
			ImGui::ClearActiveID();
		}
		ImGui::PopID();
	}
	return enter;
}

// ---------------------------------------------------------------------------------------------- card bodies

// Transient UI-only state of the Weapon Recoil card (never persisted in ShellState).
struct RecoilUi {
	std::string loaded;
	char name[41] = {};        // WeaponRecoilPresetBook takes 40 bytes; the field never cuts a character
	std::string deleteArmed;   // the preset whose bin was clicked, waiting for the confirm
	bool scopeMismatchSeen = false; // edge-trigger auto-open for scope mismatch without trapping manual collapse
};

// Transient UI-only state of the Lens cards: last-applied look preset index (0=dof, 1=flare, 2=rain).
struct LensUi {
	int lastLook[3] = { -1, -1, -1 };
};

void SmoothViewCard(PanelCtx& c, Column& col);
void HandheldCard(PanelCtx& c, Column& col);
void RecoilCard(PanelCtx& c, Column& col, RecoilUi& ui);
void BobCard(PanelCtx& c, Column& col);
void ViewmodelCard(PanelCtx& c, Column& col);
void DofCard(PanelCtx& c, Column& col, LensUi& ui);
void FlareCard(PanelCtx& c, Column& col, LensUi& ui);
void RainCard(PanelCtx& c, Column& col, LensUi& ui);

} // namespace CfgCam
} // namespace Ui
} // namespace Filmmaker
