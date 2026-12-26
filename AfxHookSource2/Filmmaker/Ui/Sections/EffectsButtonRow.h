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
// does it (named for the action) and Cancel. `armed` is the caller's flag; true when the action ran.
// The asking half: the question and its two buttons. 1: do it, 2: cancel, 0: still asking.
inline int ConfirmRow(Column& col, const char* id, const char* question, const char* doLabel) {
	ImGui::PushID(id);
	NoteRow(col, question, Ink::Danger);
	const char* labels[2] = { doLabel, T("Cancel") };
	const bool en[2] = { true, true };
	const int press = FitButtonRow(col, "confirm", nullptr, labels, 2, nullptr, en);
	ImGui::PopID();
	return press + 1;
}

inline bool ConfirmedButton(Column& col, const char* id, bool& armed, const char* label, const char* question,
	const char* doLabel, bool enabled = true) {
	if (!armed) {
		ImGui::PushID(id);
		if (Button("ask", col.Row(Surf().controlH), label, ButtonKind::Danger, enabled)) armed = true;
		ImGui::PopID();
		return false;
	}
	const int r = ConfirmRow(col, id, question, doLabel);
	if (r != 0) armed = false;
	return r == 1;
}

} // namespace Ui
} // namespace Filmmaker
