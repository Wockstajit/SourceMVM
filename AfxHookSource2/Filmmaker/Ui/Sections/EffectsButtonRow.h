#pragma once

// A row of buttons for the Effects and Bots cards that never runs past the column: Look::ButtonRow when
// the captions fit on one line, otherwise one button per line (the caption on the first). Longer
// translations ("Schauspieler dort platzieren, wo ich hinsehe") need it. Fit beats alignment.
//
// Look::ButtonRow keeps every button at least its caption's width and so runs past the column when they
// do not fit; once it wraps by itself this header can go. Engine-free.

#include "LookUi.h"

namespace Filmmaker {
namespace Ui {

inline int FitButtonRow(Column& col, const char* id, const char* label, const char* const* labels, int n,
	const bool* on = nullptr, const bool* enabled = nullptr, const char* const* tips = nullptr) {
	const float gap = S(6.0f);
	const float lw = (label && *label) ? CfgCam::LabelWidth(label) : 0.0f;
	float need = gap * (float)(n - 1);
	for (int i = 0; i < n; ++i) need += ButtonWidth(labels[i]);
	if (n <= 1 || need <= col.Right() - col.Left() - lw) return Look::ButtonRow(col, id, label, labels, n, on, enabled, tips);
	int pressed = -1;
	ImGui::PushID(id);
	for (int i = 0; i < n; ++i) {
		ImGui::PushID(i);
		const char* tip[1] = { tips ? tips[i] : nullptr };
		const bool en[1] = { enabled ? enabled[i] : true };
		const bool o[1] = { on ? on[i] : false };
		if (Look::ButtonRow(col, "b", i == 0 ? label : nullptr, labels + i, 1, o, en, tip) == 0) pressed = i;
		ImGui::PopID();
	}
	ImGui::PopID();
	return pressed;
}

// A destructive action asks in place: the button becomes a sentence of what it removes, a button that
// does it (named for the action, styled DangerFill) and Cancel (Quiet). `armed` is the caller's flag;
// true when the action ran. Esc disarms cleanly without triggering the destructive action.
// The asking half: the question and its two buttons. 1: do it, 2: cancel, 0: still asking.
inline int ConfirmRow(Column& col, const char* id, const char* question, const char* doLabel) {
	ImGui::PushID(id);
	if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
		ImGui::PopID();
		return 2;
	}
	NoteRow(col, question, Ink::Danger);
	const char* cancelLabel = T("Cancel");
	const Surface& s = Surf();
	const float avail = col.Right() - col.Left();
	const float gap = S(Metric::SpaceSm);
	const float cw = ButtonWidth(doLabel);
	const float xw = ButtonWidth(cancelLabel);
	int result = 0;
	if (cw + xw + gap <= avail) {
		const Rect row = col.Row(s.controlH);
		const float half = (avail - gap) * 0.5f;
		const float w0 = cw > half ? std::min(cw, avail - xw - gap) : (xw > half ? avail - xw - gap : half);
		if (Button("do", Rect(row.min.x, row.min.y, row.min.x + w0, row.max.y), doLabel, ButtonKind::DangerFill, true)) result = 1;
		if (Button("cancel", Rect(row.min.x + w0 + gap, row.min.y, row.max.x, row.max.y), cancelLabel, ButtonKind::Quiet, true)) result = 2;
	} else {
		if (Button("do", col.Row(s.controlH), doLabel, ButtonKind::DangerFill, true)) result = 1;
		if (Button("cancel", col.Row(s.controlH), cancelLabel, ButtonKind::Quiet, true)) result = 2;
	}
	ImGui::PopID();
	return result;
}

inline bool ConfirmedButton(Column& col, const char* id, bool& armed, const char* label, const char* question,
	const char* doLabel, bool enabled = true) {
	return Filmmaker::Ui::ConfirmedButton(col, id, armed, label, question, doLabel, T("Cancel"), enabled);
}

} // namespace Ui
} // namespace Filmmaker
