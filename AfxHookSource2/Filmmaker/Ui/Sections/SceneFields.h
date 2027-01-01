#pragma once

// Config › Scene: the number fields of the Scene editor's inspector (an actor's offset, yaw and start,
// a cue's start). One field replaces the old row of -10 / -1 / +1 / +10 buttons:
//
//   drag sideways   scrubs the value, a pixel at a time; hold Shift for a tenth of that
//   arrows          appear at the edges on hover and step by one fine unit (hold to repeat)
//   double-click    types an exact value (Enter commits, Esc leaves)
//
// The field keeps its own gesture state, so the value shown while dragging follows the pointer and not
// the backend's reply a frame or two later. It reports a new value every time it moves; the caller
// sends the console line for it.
//
// Engine-free.

#include "SceneUi.h"

#include "ConfigCameraUi.h"
#include "LookSceneUi.h"
#include "RenderCommon.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace Filmmaker {
namespace Ui {
namespace SceneEd {

struct ScrubSpec {
	float perPixel = 1.0f;   // value change per pixel of drag
	float step = 1.0f;       // one press of an arrow
	float min = -100000.0f, max = 100000.0f;
	int decimals = 1;
	const char* unit = "";   // appended to the shown number (" s", the degree sign)
};

namespace Scrub {

struct State {
	ImGuiID active = 0;      // the field being dragged
	ImGuiID editing = 0;     // the field being typed into
	int editFrames = 0;
	float x0 = 0.0f, v0 = 0.0f, last = 0.0f;
	bool moved = false, shift = false;
	int stepFrame = -100;    // the frame an arrow last fired (a held arrow repeats from `last`)
};
inline State& St() {
	static State s;
	return s;
}

inline float Round(float v, int decimals) {
	const float q = std::pow(10.0f, (float)decimals);
	return std::round(v * q) / q;
}

// The number with the typographic minus.
inline const char* Shown(float v, const ScrubSpec& sp) {
	const float r = Round(v, sp.decimals);
	if (r < 0.0f) return Fmt("\xE2\x88\x92%.*f%s", sp.decimals, (double)-r, sp.unit);
	return Fmt("%.*f%s", sp.decimals, (double)(r == 0.0f ? 0.0f : r), sp.unit);
}

// One field in f. prefix (an axis letter) shows at the left until the pointer is over the field.
// Returns true when the value changed, with the new one in out.
inline bool Field(const char* id, const Rect& f, const char* prefix, ImU32 prefixInk, float value, const ScrubSpec& sp, bool enabled,
	float& out) {
	State& st = St();
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Surface& s = Surf();
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	const float rad = S(vf ? s.segRadius : s.controlRadius);
	ImGuiIO& io = ImGui::GetIO();
	bool changed = false;
	ImGui::PushID(id);
	const ImGuiID cid = ImGui::GetID("v");

	if (st.editing == cid) {
		if (st.editFrames == 0) ImGui::SetKeyboardFocusHere();
		std::string typed;
		const bool entered = RenderParts::TextField("edit", f, Fmt("%.*f", sp.decimals, (double)value), nullptr, true, true, typed);
		ImGui::PushID("edit");
		const ImGuiID inputId = ImGui::GetID("##in");
		ImGui::PopID();
		++st.editFrames;
		if (entered) {
			for (char& ch : typed)
				if (ch == ',') ch = '.';
			char* end = nullptr;
			const double d = std::strtod(typed.c_str(), &end);
			if (end != typed.c_str()) {
				out = std::clamp((float)d, sp.min, sp.max);
				changed = out != value;
			}
			st.editing = 0;
		} else if (st.editFrames > 2 && ImGui::GetActiveID() != inputId) {
			st.editing = 0;
		}
		ImGui::PopID();
		return changed;
	}

	const float aw = std::min(S(16.0f), f.W() * 0.24f);
	const Rect left(f.min.x, f.min.y, f.min.x + aw, f.max.y);
	const Rect right(f.max.x - aw, f.min.y, f.max.x, f.max.y);
	const Rect mid(left.max.x, f.min.y, right.min.x, f.max.y);
	bool hl = false, hr = false, hm = false, heldL = false, heldR = false, heldM = false;
	if (enabled) {
		auto zone = [&](const char* zid, const Rect& z, bool* hov, bool* hld, ImGuiButtonFlags flags) {
			const ImGuiID zi = ImGui::GetID(zid);
			ImGui::ItemAdd(ImRect(z.min, z.max), zi);
			return ImGui::ButtonBehavior(ImRect(z.min, z.max), zi, hov, hld, flags);
		};
		const int frame = ImGui::GetFrameCount();
		int dir = 0;
		ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);   // a held arrow keeps stepping
		if (zone("l", left, &hl, &heldL, ImGuiButtonFlags_PressedOnClick)) dir = -1;
		if (zone("r", right, &hr, &heldR, ImGuiButtonFlags_PressedOnClick)) dir = 1;
		ImGui::PopItemFlag();
		if (dir != 0) {
			const float base = frame - st.stepFrame < 4 ? st.last : value;
			const float nv = std::clamp(base + (float)dir * sp.step, sp.min, sp.max);
			st.stepFrame = frame;
			st.last = nv;
			out = nv;
			changed = true;
		}
		if (zone("v", mid, &hm, &heldM, ImGuiButtonFlags_PressedOnClick)) {
			if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || io.KeyCtrl) {
				st.editing = cid;
				st.editFrames = 0;
				st.active = 0;
			} else {
				st.active = cid;
				st.x0 = io.MousePos.x;
				st.v0 = value;
				st.last = value;
				st.moved = false;
				st.shift = io.KeyShift;
			}
		}
		if (st.active == cid) {
			if (heldM) {
				const bool shift = io.KeyShift;
				if (shift != st.shift) {
					st.v0 = st.last;
					st.x0 = io.MousePos.x;
					st.shift = shift;
				}
				const float dx = io.MousePos.x - st.x0;
				if (std::fabs(dx) > S(2.0f)) st.moved = true;
				if (st.moved) {
					const float normDx = dx / std::max(0.25f, Scale());
					const float nv = std::clamp(Round(st.v0 + normDx * sp.perPixel * (shift ? 0.1f : 1.0f), sp.decimals), sp.min, sp.max);
					if (nv != st.last) {
						st.last = nv;
						out = nv;
						changed = true;
					}
				}
			} else {
				st.active = 0;
			}
		}
	}

	const bool any = hl || hr || hm || heldL || heldR || heldM;
	const bool dragging = st.active == cid && heldM;
	const ImU32 fill = enabled && any ? Mix(s.well, s.controlHover, 0.55f) : s.well;
	dl->AddRectFilled(f.min, f.max, fill, rad);
	dl->AddRect(f.min, f.max, dragging ? Acc().base : (enabled && any ? s.controlLine : s.fieldLine), rad, 0, dragging ? 1.5f : 1.0f);
	if (enabled && any) {
		// Keep a subtle axis-colored accent bar on hover so X/Y/Z identity stays legible under step arrows.
		if (prefix && *prefix && prefixInk)
			dl->AddRectFilled(ImVec2(f.min.x + S(1.0f), f.min.y + S(4.0f)), ImVec2(f.min.x + S(3.5f), f.max.y - S(4.0f)), prefixInk, S(1.0f));
		DrawIcon(dl, Icon::ChevronLeft, left.Center(), S(11.0f), hl ? Ink::Strong : Ink::Muted, 2.0f);
		DrawIcon(dl, Icon::ChevronRight, right.Center(), S(11.0f), hr ? Ink::Strong : Ink::Muted, 2.0f);
		if (hm || heldM) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
	} else if (prefix && *prefix) {
		TextIn(dl, FontRole::SmallStrong, Rect(f.min.x + S(7.0f), f.min.y, left.max.x + S(2.0f), f.max.y), enabled ? prefixInk : Fade(prefixInk, 0.45f),
			prefix, 0.0f);
	}
	const float shownValue = dragging && st.moved ? st.last : value;
	TextIn(dl, FontRole::Num, mid, enabled ? Ink::Strong : Fade(Ink::Strong, 0.45f), Shown(shownValue, sp), 0.5f);
	ImGui::PopID();
	return changed;
}

// The row around one field: caption, then the field to the end. A tooltip sits on the caption.
inline bool Row1(const char* id, Column& col, const char* label, float value, const ScrubSpec& sp, bool enabled, float& out,
	const char* tip = nullptr) {
	const Rect row = col.Row();
	const float lw = CfgCam::LabelWidth(label);
	const Rect cap(row.min.x, row.min.y, row.min.x + lw, row.max.y);
	CfgCam::RowCaption(cap, label, enabled);
	if (tip && *tip) {
		ImGui::ItemAdd(ImRect(cap.min, cap.max), ImGui::GetID(Fmt("%s.cap", id)));
		Tooltip(tip);
	}
	const float h = S(Metric::SegH);
	const float cy = row.Center().y;
	return Field(id, Rect(row.min.x + lw, cy - h * 0.5f, row.max.x, cy + h * 0.5f), nullptr, 0, value, sp, enabled, out);
}

// The row around three fields (X, Y, Z in the gizmo's axis colours). Returns the axis that changed, or -1.
inline int Row3(const char* id, Column& col, const char* label, const float v[3], const ScrubSpec& sp, bool enabled, float& out,
	const char* tip = nullptr) {
	static const char* const names[3] = { "X", "Y", "Z" };
	static const ImU32 inks[3] = { LookSc::kAxisX, LookSc::kAxisY, LookSc::kAxisZ };
	const Rect row = col.Row();
	const float lw = CfgCam::LabelWidth(label);
	const Rect cap(row.min.x, row.min.y, row.min.x + lw, row.max.y);
	CfgCam::RowCaption(cap, label, enabled);
	if (tip && *tip) {
		ImGui::ItemAdd(ImRect(cap.min, cap.max), ImGui::GetID(Fmt("%s.cap", id)));
		Tooltip(tip);
	}
	const float h = S(Metric::SegH);
	const float cy = row.Center().y;
	const float gap = S(4.0f);
	const float x0 = row.min.x + lw;
	const float w = (row.max.x - x0 - gap * 2.0f) / 3.0f;
	int hit = -1;
	ImGui::PushID(id);
	for (int i = 0; i < 3; ++i) {
		const float x = x0 + (w + gap) * (float)i;
		float nv = v[i];
		if (Field(names[i], Rect(x, cy - h * 0.5f, x + w, cy + h * 0.5f), names[i], inks[i], v[i], sp, enabled, nv)) {
			hit = i;
			out = nv;
		}
	}
	ImGui::PopID();
	return hit;
}

} // namespace Scrub
} // namespace SceneEd
} // namespace Ui
} // namespace Filmmaker
