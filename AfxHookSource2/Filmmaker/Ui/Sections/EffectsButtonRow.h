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

} // namespace Ui
} // namespace Filmmaker
