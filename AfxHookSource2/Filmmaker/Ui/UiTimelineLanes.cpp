// The timeline's ruler, keyframe lanes and playhead, and the camera key and camera shake menus. A
// native port of the TIMELINE dock's ruler and dope sheet (Panorama/GraphEditorJs.h: pressRuler,
// pressTrackKeys, dragKeys, releaseGesture, showKeyMenu, shakeItems) driving the camera path through
// `camtl ...` and the path shake through `pathshake ...`.
//
// Engine-free.

#include "UiTimelineInternal.h"

#include "UiShell.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Tl {

namespace {

double Rate(const DemoModel& d) { return d.tickRate > 1.0 ? d.tickRate : 64.0; }

const char* SecondsText(double s, bool tenths) {
	if (s < 0.0) s = 0.0;
	if (tenths) {
		const long long t = std::llround(s * 10.0);
		return Fmt("%lld:%02lld.%lld", t / 600, (t / 10) % 60, t % 10);
	}
	const long long w = std::llround(s);
	return Fmt("%lld:%02lld", w / 60, w % 60);
}

// Live 0ms drag readout pill on the foreground draw list (UiWidgets::Tooltip suppresses itself while a
// mouse button is held down). Uses theme elevation tokens and tabular figures.
void DragPill(ImVec2 anchor, const char* text) {
	if (!text || !*text) return;
	const ImVec2 sz = TextSize(FontRole::NumSmall, text);
	const float padX = S(8.0f), padY = S(4.0f);
	const float w = std::ceil(sz.x + padX * 2.0f), h = std::ceil(sz.y + padY * 2.0f);
	const ImVec2 ds = ImGui::GetIO().DisplaySize;
	float x = anchor.x + S(12.0f), y = anchor.y - h - S(10.0f);
	if (x + w > ds.x - S(6.0f)) x = anchor.x - w - S(12.0f);
	if (y < S(6.0f)) y = anchor.y + S(18.0f);
	x = std::clamp(x, S(4.0f), std::max(S(4.0f), ds.x - w - S(4.0f)));
	y = std::clamp(y, S(4.0f), std::max(S(4.0f), ds.y - h - S(4.0f)));
	const Rect box(x, y, x + w, y + h);
	ImDrawList* fg = ImGui::GetForegroundDrawList();
	ElevatedSurface(fg, box, Surf(), S(Surf().controlRadius));
	TextIn(fg, FontRole::NumSmall, box, Ink::Strong, text, 0.5f);
}

std::vector<int> g_boxPick;

} // namespace

double RulerStep(const DemoModel& d, const View& v) {
	static const double kSteps[] = { 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1200, 1800 };
	const double rate = Rate(d);
	const double pxPerSec = (double)(v.x1 - v.x0) / std::max(1e-6, v.Span() / rate);
	for (double s : kSteps)
		if (s * pxPerSec >= (double)S(80.0f)) return s;
	return kSteps[14];
}

bool WheelZoom(PanelCtx& c, View& v, const Rect& r) {
	ImGuiIO& io = ImGui::GetIO();
	if (!r.Contains(io.MousePos) || !ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) return false;
	if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return false;
	const float wy = io.MouseWheel, wx = io.MouseWheelH;
	if (wy == 0.0f && wx == 0.0f) return false;
	if (io.KeyCtrl) { // Ctrl: the rows, as the wheel over their names does (kept in range where they are laid out)
		c.Value("tl.rowScroll", 0.0f) -= wy * S(Metric::LaneH);
		return false;
	}
	if (io.KeyShift || wx != 0.0f) {
		const float n = wx != 0.0f ? -wx : -wy;
		PanBy(c, v, (double)n * v.Span() * 0.1);
	} else {
		ZoomAt(c, v, v.T(io.MousePos.x), std::pow(0.85, (double)wy));
	}
	return true;
}

void DrawBox(const Rect& r) {
	const Gesture& g = G();
	if (g.type != Gesture::Box || !g.moved) return;
	const ImVec2 m = ImGui::GetIO().MousePos;
	const ImVec2 a(std::max(r.min.x, std::min(g.start.x, m.x)), std::max(r.min.y, std::min(g.start.y, m.y)));
	const ImVec2 b(std::min(r.max.x, std::max(g.start.x, m.x)), std::min(r.max.y, std::max(g.start.y, m.y)));
	DL()->AddRectFilled(a, b, Fade(Acc().base, 0.10f));
	DL()->AddRect(a, b, Fade(Acc().base, 0.7f), 0.0f, 0, 1.0f);
}

void Playhead(const PanelCtx& c, const View& v, float top, float bottom, bool head) {
	const double ph = PlayheadTick(c);
	if (!v.Visible(ph)) return;
	const float x = std::floor(v.X(ph)) + 0.5f;
	ImDrawList* dl = DL();
	const ImU32 halo = Fade(Ink::OnFill, 0.55f);
	dl->AddLine(ImVec2(x, top), ImVec2(x, bottom), halo, S(3.5f));
	dl->AddLine(ImVec2(x, top), ImVec2(x, bottom), kPlayheadRed, S(2.0f));
	if (head) {
		const float hw = S(8.0f), hh = S(10.0f);
		const ImVec2 p0(x - hw, top), p1(x + hw, top), p2(x, top + hh);
		dl->AddTriangleFilled(p0, p1, p2, kPlayheadRed);
		dl->AddTriangle(p0, p1, p2, halo, S(1.0f));
	}
}

// ============================================================================================ ruler

void Ruler(PanelCtx& c, const Rect& r, View& v) {
	const DemoModel& d = c.m.demo;
	const TimelineModel& tl = c.m.timeline;
	const double rate = Rate(d);
	const ImVec2 m = ImGui::GetIO().MousePos;
	const bool inRuler = r.Contains(m) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
	ImDrawList* dl = DL();
	dl->PushClipRect(r.min, r.max, true);

	// Time labels on a step that leaves room for them.
	const double pxPerSec = (double)(v.x1 - v.x0) / std::max(1e-6, v.Span() / rate);
	const double step = RulerStep(d, v);
	const double s0 = (v.t0 - d.firstTick) / rate;
	const double first = std::floor(s0 / step) * step;
	const double minor = step / 5.0;
	const bool drawMinor = minor * pxPerSec >= (double)S(6.0f);
	// A cue's flag and name share the labels' row: colliding cue labels and time labels step aside.
	float cueSpan[64][2];
	int cueSpans = 0;
	bool cueDrawLabel[64] = {};
	for (size_t ci = 0; ci < tl.cues.size() && cueSpans < 64; ++ci) {
		const TimelineModel::Cue& cue = tl.cues[ci];
		if (!v.Visible(cue.tick, S(60.0f))) continue;
		const float x = v.X(cue.tick);
		const float w = cue.name.empty() ? S(8.0f) : S(9.0f) + TextSize(FontRole::Small, cue.name.c_str()).x;
		const float x0 = x - S(2.0f), x1 = x + w + S(4.0f);
		bool collides = false;
		for (int k = 0; k < cueSpans && !collides; ++k) collides = x1 > cueSpan[k][0] && x0 < cueSpan[k][1];
		cueDrawLabel[cueSpans] = !cue.name.empty() && !collides;
		cueSpan[cueSpans][0] = x0;
		cueSpan[cueSpans][1] = cueDrawLabel[cueSpans] ? x1 : (x + S(10.0f));
		++cueSpans;
	}
	const float labelY = r.min.y + std::min(S(7.0f), std::max(S(3.0f), (r.H() - S(14.0f)) * 0.5f));
	for (int i = 0; i < 400; ++i) {
		const double sec = first + step * (double)i;
		const double t = d.firstTick + sec * rate;
		if (t > v.t1 + step * rate) break;
		const float x = v.X(t);
		dl->AddLine(ImVec2(x, r.max.y - S(6.0f)), ImVec2(x, r.max.y), Wash(0x36), 1.0f);
		if (sec >= -1e-9) {
			const char* label = SecondsText(sec, step < 1.0);
			const float lx0 = x + S(3.0f), lx1 = lx0 + TextSize(FontRole::NumSmall, label).x;
			bool underCue = false;
			for (int k = 0; k < cueSpans && !underCue; ++k) underCue = lx1 > cueSpan[k][0] && lx0 < cueSpan[k][1];
			if (!underCue) Text(dl, FontRole::NumSmall, ImVec2(lx0, labelY), Ink::Muted, label);
		}
		if (drawMinor)
			for (int k = 1; k < 5; ++k) {
				const float mx = v.X(t + minor * k * rate);
				dl->AddLine(ImVec2(mx, r.max.y - S(3.0f)), ImVec2(mx, r.max.y), Wash(0x1a), 1.0f);
			}
	}

	// Interactive zones adapt smoothly to 24px or 28px ruler height.
	const float rangeBandH = std::min(S(11.0f), r.H() * 0.42f);
	const float loopBandH = std::min(S(11.0f), r.H() * 0.42f);
	const float grabR = S(7.0f);

	// The render range (the work area): a band along the top, its edges and body drag.
	Gesture& g = G();
	const bool rangeDrag = g.type == Gesture::RangeIn || g.type == Gesture::RangeOut || g.type == Gesture::RangeMove;
	const bool hasRange = rangeDrag || (tl.renderRange && tl.renderOut > tl.renderIn);
	const int ra = rangeDrag ? g.r0 : tl.renderIn, rb = rangeDrag ? g.r1 : tl.renderOut;
	const float rxa = hasRange ? v.X(ra) : 0.0f, rxb = hasRange ? v.X(rb) : 0.0f;
	const bool idleHover = inRuler && g.type == Gesture::None;
	const bool hovRangeIn = idleHover && hasRange && m.y < r.min.y + rangeBandH && std::fabs(m.x - rxa) <= grabR;
	const bool hovRangeOut = idleHover && hasRange && !hovRangeIn && m.y < r.min.y + rangeBandH && std::fabs(m.x - rxb) <= grabR;
	const bool hovRangeBody = idleHover && hasRange && !hovRangeIn && !hovRangeOut && m.y < r.min.y + rangeBandH && m.x > rxa && m.x < rxb;
	if (hasRange) {
		const bool hotIn = hovRangeIn || g.type == Gesture::RangeIn;
		const bool hotOut = hovRangeOut || g.type == Gesture::RangeOut;
		const bool hotBody = hovRangeBody || g.type == Gesture::RangeMove;
		dl->AddRectFilled(ImVec2(rxa, r.min.y), ImVec2(rxb, r.max.y), Fade(kRangeGrey, hotBody ? 0.12f : 0.06f));
		dl->AddRectFilled(ImVec2(rxa, r.min.y), ImVec2(rxb, r.min.y + S(4.0f)), Fade(kRangeGrey, hotBody ? 0.85f : 0.55f));
		dl->AddLine(ImVec2(rxa, r.min.y), ImVec2(rxa, r.max.y), hotIn ? Ink::Strong : Fade(kRangeGrey, 0.85f), S(hotIn ? 2.2f : 1.5f));
		dl->AddLine(ImVec2(rxb, r.min.y), ImVec2(rxb, r.max.y), hotOut ? Ink::Strong : Fade(kRangeGrey, 0.85f), S(hotOut ? 2.2f : 1.5f));
		if (hotIn) dl->AddRectFilled(ImVec2(rxa - S(2.0f), r.min.y), ImVec2(rxa + S(3.0f), r.min.y + S(8.0f)), Ink::Strong, S(1.0f));
		if (hotOut) dl->AddRectFilled(ImVec2(rxb - S(3.0f), r.min.y), ImVec2(rxb + S(2.0f), r.min.y + S(8.0f)), Ink::Strong, S(1.0f));
	}
	// The playback loop: a line along the bottom with a flag at each end to drag.
	const bool loopDrag = g.type == Gesture::LoopIn || g.type == Gesture::LoopOut;
	const bool hasLoop = loopDrag || (tl.loopOn && tl.loopOut > tl.loopIn);
	const int la = loopDrag ? g.r0 : tl.loopIn, lb = loopDrag ? g.r1 : tl.loopOut;
	// 1 the start flag, 2 the end flag, 0 neither.
	auto loopAt = [&](ImVec2 q) {
		if (!hasLoop || q.y < r.max.y - loopBandH) return 0;
		const float da = std::fabs(v.X(la) - q.x), db = std::fabs(v.X(lb) - q.x);
		if (std::min(da, db) > grabR) return 0;
		return da <= db ? 1 : 2;
	};
	const int hovLoop = idleHover ? loopAt(m) : 0;
	if (hasLoop) {
		const float xa = v.X(la), xb = v.X(lb);
		const ImU32 green = Fade(kLoopGreen, tl.loopReady ? 0.9f : 0.45f);
		const bool hotA = hovLoop == 1 || g.type == Gesture::LoopIn;
		const bool hotB = hovLoop == 2 || g.type == Gesture::LoopOut;
		dl->AddRectFilled(ImVec2(xa, r.max.y - S(3.0f)), ImVec2(xb, r.max.y), green);
		dl->AddRectFilled(ImVec2(xa, r.max.y - S(10.0f)), ImVec2(xa + S(hotA ? 4.5f : 3.0f), r.max.y), hotA ? Ink::Strong : green);
		dl->AddRectFilled(ImVec2(xb - S(hotB ? 4.5f : 3.0f), r.max.y - S(10.0f)), ImVec2(xb, r.max.y), hotB ? Ink::Strong : green);
	}
	auto cueAt = [&](float x) -> const TimelineModel::Cue* {
		const TimelineModel::Cue* near = nullptr;
		float best = grabR;
		for (const TimelineModel::Cue& cue : tl.cues) {
			const float dx = std::fabs(v.X(cue.tick) - x);
			if (dx <= best) { best = dx; near = &cue; }
		}
		return near;
	};
	auto cutAt = [&](float x) -> const CameraPathModel::Cut* {
		const CameraPathModel::Cut* near = nullptr;
		float best = grabR;
		for (const CameraPathModel::Cut& cut : c.m.path.cuts) {
			const float dx = std::fabs(v.X(cut.tick) - x);
			if (dx <= best) { best = dx; near = &cut; }
		}
		return near;
	};
	const TimelineModel::Cue* hovCue = (idleHover && !hovRangeIn && !hovRangeOut && !hovLoop) ? cueAt(m.x) : nullptr;
	const CameraPathModel::Cut* hovCut = (idleHover && !hovRangeIn && !hovRangeOut && !hovLoop && !hovCue) ? cutAt(m.x) : nullptr;

	// Pending async seek target hairline.
	if (tl.seekInFlight && v.Visible(tl.seekTarget)) {
		const float sx = std::floor(v.X(tl.seekTarget)) + 0.5f;
		dl->AddLine(ImVec2(sx, r.min.y), ImVec2(sx, r.max.y), Fade(Ink::Warn, 0.85f), S(1.5f));
	}
	// Camera cuts and cues.
	for (const CameraPathModel::Cut& cut : c.m.path.cuts) {
		if (!v.Visible(cut.tick, S(6.0f))) continue;
		const float x = v.X(cut.tick);
		const bool hot = hovCut && hovCut->tick == cut.tick;
		const float hw = S(hot ? 5.0f : 4.0f), hh = S(hot ? 7.5f : 6.0f);
		dl->AddTriangleFilled(ImVec2(x - hw, r.max.y), ImVec2(x + hw, r.max.y), ImVec2(x, r.max.y - hh), hot ? Ink::Strong : kCutTeal);
	}
	int visibleCueIdx = 0;
	for (const TimelineModel::Cue& cue : tl.cues) {
		if (!v.Visible(cue.tick, S(60.0f))) continue;
		const float x = v.X(cue.tick);
		const bool hot = hovCue && hovCue->tick == cue.tick;
		const ImU32 col = hot ? Ink::Strong : Ink::Warn;
		dl->AddLine(ImVec2(x, r.min.y + S(4.0f)), ImVec2(x, r.max.y), col, S(hot ? 2.0f : 1.5f));
		dl->AddTriangleFilled(ImVec2(x, r.min.y + S(4.0f)), ImVec2(x + S(7.5f), r.min.y + S(7.5f)), ImVec2(x, r.min.y + S(11.0f)), col);
		if (visibleCueIdx < 64 && cueDrawLabel[visibleCueIdx])
			Text(dl, FontRole::Small, ImVec2(x + S(9.0f), labelY - S(1.0f)), col, cue.name.c_str());
		++visibleCueIdx;
	}
	dl->PopClipRect();
	dl->AddLine(ImVec2(r.min.x, r.max.y - 0.5f), ImVec2(r.max.x, r.max.y - 0.5f), Surf().line, 1.0f);

	// Press: the range's edges and body, a loop flag, a cue, a cut, or a scrub.
	bool hov, held;
	ImGuiID iid;
	const bool pressed = Hit("ruler", r, &hov, &held, &iid);
	if (pressed) {
		const int b = PressedButton();
		if (b == 2) {
			Gesture& ng = Begin(Gesture::Pan, iid);
			ng.t0 = v.t0;
			ng.t1 = v.t1;
			ng.key = 2; // the middle button: its click clears nothing
		} else if (b == 1) {
			if (const TimelineModel::Cue* cue = cueAt(m.x)) OpenCueMenu(cue->tick, m);
			else OpenEmptyMenu((int)std::lround(SnapTick(tl, v, v.T(m.x))), m);
		} else if (const int flag = loopAt(m)) {
			Gesture& ng = Begin(flag == 1 ? Gesture::LoopIn : Gesture::LoopOut, iid);
			ng.r0 = la; ng.r1 = lb;
			ng.t0 = la; ng.t1 = lb;
		} else if (hasRange && m.y < r.min.y + rangeBandH && std::fabs(m.x - rxa) <= grabR) {
			Gesture& ng = Begin(Gesture::RangeIn, iid);
			ng.r0 = ra; ng.r1 = rb;
			ng.t0 = ra; ng.t1 = rb;
		} else if (hasRange && m.y < r.min.y + rangeBandH && std::fabs(m.x - rxb) <= grabR) {
			Gesture& ng = Begin(Gesture::RangeOut, iid);
			ng.r0 = ra; ng.r1 = rb;
			ng.t0 = ra; ng.t1 = rb;
		} else if (hasRange && m.y < r.min.y + rangeBandH && m.x > rxa && m.x < rxb) {
			Gesture& ng = Begin(Gesture::RangeMove, iid);
			ng.r0 = ra; ng.r1 = rb;
			ng.t0 = ra; ng.t1 = rb;
		} else if (const TimelineModel::Cue* cue = cueAt(m.x)) {
			Begin(Gesture::Scrub, iid);
			Scrub(c, (double)cue->tick);
		} else if (const CameraPathModel::Cut* cut = cutAt(m.x)) {
			Begin(Gesture::Scrub, iid);
			Scrub(c, (double)cut->tick);
		} else {
			Begin(Gesture::Scrub, iid);
			Scrub(c, SnapTick(tl, v, v.T(std::clamp(m.x, v.x0, v.x1))));
		}
	}
	if (hov && !held) {
		if (hovRangeIn || hovRangeOut) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
			const int at = hovRangeIn ? ra : rb;
			Tooltip(Fmt("%s %s \xC2\xB7 %s \xC2\xB7 %s", hovRangeIn ? T("IN") : T("OUT"),
				TimeText(d, at, true), TF("tick {0}", at), T("drag to move")));
		} else if (hovRangeBody) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			Tooltip(Fmt("%s %s \xE2\x80\x93 %s \xC2\xB7 %s", T("Range"),
				TimeText(d, ra, true), TimeText(d, rb, true), T("drag to move")));
		} else if (hovLoop) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
			const int at = hovLoop == 1 ? la : lb;
			Tooltip(Fmt("%s %s \xC2\xB7 %s \xC2\xB7 %s", T("Loop"),
				TimeText(d, at, true), TF("tick {0}", at), T("drag to move")));
		} else if (hovCue) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			Tooltip(Fmt("%s \xC2\xB7 %s \xC2\xB7 %s",
				hovCue->name.empty() ? T("Timeline marker") : hovCue->name.c_str(),
				TimeText(d, hovCue->tick, true), TF("tick {0}", hovCue->tick)));
		} else if (hovCut) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			Tooltip(Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", T("Cuts"),
				TimeText(d, hovCut->tick, true), TF("tick {0}", hovCut->tick)));
		}
	}
	if (Owns(iid) && held) {
		Gesture& gg = G();
		double d0, d1;
		Domain(c, d0, d1);
		switch (gg.type) {
		case Gesture::Scrub:
			// No auto-scroll inside the track; past its edge the window creeps, the playhead pinned to it.
			if (EdgeScrollView(c, v, m.x)) { StoreView(c, v); Scrub(c, SnapTick(tl, v, m.x > v.x1 ? v.t1 : v.t0)); }
			else Scrub(c, MagnetTick(c, v, v.T(m.x), true));
			DragPill(m, Fmt("%s \xC2\xB7 %s", TimeText(d, gg.tick, true), TF("tick {0}", (int)std::lround(gg.tick))));
			break;
		case Gesture::Pan: {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			const double dt = (double)(m.x - gg.start.x) * (gg.t1 - gg.t0) / std::max(1.0f, v.x1 - v.x0);
			v.t0 = gg.t0 - dt;
			v.t1 = gg.t1 - dt;
			Clamp(c, v);
			StoreView(c, v);
			break;
		}
		// Shift drags an edge at an eighth of the speed (the old dock's fine drag): on a long demo one
		// pixel is dozens of ticks. An edge may come within one tick of the other, so a short clip can be set.
		case Gesture::RangeIn:
		case Gesture::RangeOut: {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
			if (EdgeScrollView(c, v, m.x)) StoreView(c, v);
			const double fine = ImGui::GetIO().KeyShift ? 0.125 : 1.0;
			const double moved = (v.T(std::clamp(m.x, v.x0, v.x1)) - v.T(gg.start.x)) * fine;
			if (gg.type == Gesture::RangeIn) gg.r0 = (int)std::max(d0, std::min((double)gg.r1 - 1.0, std::round(gg.t0 + moved)));
			else gg.r1 = (int)std::min(d1, std::max((double)gg.r0 + 1.0, std::round(gg.t1 + moved)));
			const int at = gg.type == Gesture::RangeIn ? gg.r0 : gg.r1;
			DragPill(m, Fmt("%s %s \xC2\xB7 %s%s", gg.type == Gesture::RangeIn ? T("IN") : T("OUT"),
				TimeText(d, at, true), TF("tick {0}", at), fine < 1.0 ? " \xC2\xB7 1/8\xC3\x97" : ""));
			break;
		}
		case Gesture::LoopIn:
		case Gesture::LoopOut: {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
			if (EdgeScrollView(c, v, m.x)) StoreView(c, v);
			const bool in = gg.type == Gesture::LoopIn;
			const double fine = ImGui::GetIO().KeyShift ? 0.125 : 1.0;
			const double to = SnapTick(tl, v, (in ? gg.t0 : gg.t1) + (v.T(std::clamp(m.x, v.x0, v.x1)) - v.T(gg.start.x)) * fine);
			if (in) gg.r0 = (int)std::max(d0, std::min((double)gg.r1 - 1.0, std::round(to)));
			else gg.r1 = (int)std::min(d1, std::max((double)gg.r0 + 1.0, std::round(to)));
			const int at = in ? gg.r0 : gg.r1;
			DragPill(m, Fmt("%s %s \xC2\xB7 %s%s", T("Loop"), TimeText(d, at, true), TF("tick {0}", at), fine < 1.0 ? " \xC2\xB7 1/8\xC3\x97" : ""));
			break;
		}
		case Gesture::RangeMove: {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			if (EdgeScrollView(c, v, m.x)) StoreView(c, v);
			const int len = (int)(gg.t1 - gg.t0);
			const double fine = ImGui::GetIO().KeyShift ? 0.125 : 1.0;
			const int dt = (int)std::lround((v.T(std::clamp(m.x, v.x0, v.x1)) - v.T(gg.start.x)) * fine);
			gg.r0 = (int)std::max(d0, std::min(d1 - len, gg.t0 + dt));
			gg.r1 = gg.r0 + len;
			DragPill(m, Fmt("%s %s \xE2\x80\x93 %s \xC2\xB7 %s", T("Range"), TimeText(d, gg.r0, true), TimeText(d, gg.r1, true), TF("tick {0}", gg.r0)));
			break;
		}
		default: break;
		}
	}
	if (Released(iid, held)) {
		const Gesture gg = G();
		End();
		if (gg.type == Gesture::Scrub) SeekTo(c, gg.tick);
		else if (gg.type == Gesture::RangeIn || gg.type == Gesture::RangeOut || gg.type == Gesture::RangeMove)
			c.act.Run("mirv_filmmaker render range custom %d %d", gg.r0, gg.r1);
		else if (gg.type == Gesture::LoopIn && gg.r0 != (int)gg.t0) c.act.Run("mirv_filmmaker loop in %d quiet", gg.r0);
		else if (gg.type == Gesture::LoopOut && gg.r1 != (int)gg.t1) c.act.Run("mirv_filmmaker loop out %d quiet", gg.r1);
	}
}

// ============================================================================================ lanes

void EventMark(ImDrawList* dl, const DemoModel& d, const DemoModel::Event& e, ImVec2 at, float r) {
	const bool kill = e.kind == DemoModel::EventKind::Kill || e.kind == DemoModel::EventKind::Headshot;
	const bool hs = e.kind == DemoModel::EventKind::Headshot;
	if (!kill) {
		if (e.kind == DemoModel::EventKind::RoundEnd) return;
		const float h = r * 0.8f;
		if (e.kind == DemoModel::EventKind::BombPlant) dl->AddRectFilled(ImVec2(at.x - h, at.y - h), ImVec2(at.x + h, at.y + h), Ink::Warn, S(1.0f));
		else dl->AddRect(ImVec2(at.x - h, at.y - h), ImVec2(at.x + h, at.y + h), Ink::Warn, S(1.0f), 0, S(1.5f));
		return;
	}
	const int role = d.WatchedRole(e);
	if (role > 0) {
		// The watched player's kill.
		dl->AddCircleFilled(at, r + S(1.5f), Ink::OnFill, 12);
		dl->AddCircleFilled(at, r, Ink::Ok, 12);
		if (hs) dl->AddCircleFilled(at, r * 0.42f, Ink::OnFill, 8);
	} else if (role < 0) {
		// The watched player's death: a red cross on a dark disc.
		dl->AddCircleFilled(at, r + S(1.5f), Ink::OnFill, 12);
		dl->AddCircleFilled(at, r + S(0.5f), Fade(Ink::Danger, 0.22f), 12);
		const float k = r * 0.62f;
		dl->AddLine(ImVec2(at.x - k, at.y - k), ImVec2(at.x + k, at.y + k), Ink::Danger, S(1.8f));
		dl->AddLine(ImVec2(at.x - k, at.y + k), ImVec2(at.x + k, at.y - k), Ink::Danger, S(1.8f));
	} else {
		dl->AddCircle(at, r, Ink::Muted, 12, S(1.5f));
		if (hs) dl->AddCircleFilled(at, r * 0.4f, Ink::Muted, 8);
	}
}

const char* EventText(const DemoModel::Event& e) {
	switch (e.kind) {
	case DemoModel::EventKind::BombPlant: return T("Bomb planted");
	case DemoModel::EventKind::BombDefuse: return T("Bomb defused");
	case DemoModel::EventKind::BombExplode: return T("Bomb exploded");
	case DemoModel::EventKind::RoundEnd: return nullptr;
	default: break;
	}
	const bool hs = e.kind == DemoModel::EventKind::Headshot;
	const std::string who = e.killer.empty() ? std::string(TF("{0} died", e.victim.c_str()))
		: e.killer + " \xE2\x86\x92 " + e.victim;
	if (e.weapon.empty() && !hs) return Fmt("%s", who.c_str());
	if (e.weapon.empty()) return Fmt("%s (%s)", who.c_str(), T("headshot"));
	return hs ? Fmt("%s (%s, %s)", who.c_str(), e.weapon.c_str(), T("headshot")) : Fmt("%s (%s)", who.c_str(), e.weapon.c_str());
}

const DemoModel::Event* EventNear(const DemoModel& d, const View& v, float x, float reach) {
	// The watched player's marks first: they are the big ones, and a click near one goes to it even
	// when someone else's small mark sits closer.
	const float scale = std::max(1.0f, reach / S(6.0f));
	for (int pass = 0; pass < 2; ++pass) {
		const DemoModel::Event* near = nullptr;
		float best = pass == 0 ? std::max(reach, S(8.0f) * scale) : reach;
		for (const DemoModel::Event& e : d.events) {
			if (e.kind == DemoModel::EventKind::RoundEnd || (d.WatchedRole(e) != 0) != (pass == 0)) continue;
			const float dx = std::fabs(v.X(e.tick) - x);
			if (dx <= best) { best = dx; near = &e; }
		}
		if (near) return near;
	}
	return nullptr;
}

float KillMarkScale(PanelCtx& c) { return std::clamp(c.Value(kKillMarkKey, 1.0f), 0.5f, 2.5f); }

float KillMarkRadius(PanelCtx& c, const DemoModel& d, const DemoModel::Event& e) {
	const bool kill = e.kind == DemoModel::EventKind::Kill || e.kind == DemoModel::EventKind::Headshot;
	if (!kill) return S(4.5f) * KillMarkScale(c);
	return (d.WatchedRole(e) != 0 ? S(6.0f) : S(3.0f)) * KillMarkScale(c);
}

namespace {

// The y of a shake's mark on its Strength (1..10) or Speed (10..100) row.
float ShakeY(const Rows& rows, int row, const TimelineModel::Shake& s) {
	const float f = row == kRowSpeed ? (float)(s.speed - 10) / 90.0f : (float)(s.intensity - 1) / 9.0f;
	return rows.Y(row) + rows.h - S(6.0f) - std::clamp(f, 0.0f, 1.0f) * (rows.h - S(12.0f));
}

std::vector<SceneKeyRef> g_scenePick;
constexpr int kWholePath = -2; // Gesture::key: the press was on the camera path's bar

} // namespace

void Lanes(PanelCtx& c, const Rect& r, View& v, const Rows& rows) {
	const DemoModel& d = c.m.demo;
	const CameraPathModel& p = c.m.path;
	const TimelineModel& tl = c.m.timeline;
	const SceneKeysModel& sk = c.m.sceneKeys;
	const Surface& s = Surf();
	ImDrawList* dl = DL();
	Gesture& g = G();
	const ImGuiIO& io = ImGui::GetIO();
	const ImVec2 m = io.MousePos;
	const Rect area(r.min.x, rows.clipY0, r.max.x, rows.clipY1);

	auto clearRowFilters = [&]() {
		c.Flag("tl.onlyKeyed", false) = false;
		for (auto& kv : c.ui.flags)
			if (kv.first.compare(0, 8, "tl.hide.") == 0) kv.second = false;
		c.ui.Touch();
	};

	// Zero-Filter Empty recovery when every row is hidden or filtered out.
	if (rows.Slots() == 0) {
		dl->PushClipRect(area.min, area.max, true);
		const char* msg = c.Flag("tl.onlyKeyed", false) ? T("Only rows with keys") : T("Hidden");
		const float bw = ButtonWidth(T("Show all")), bh = S(26.0f);
		const float cy = area.Center().y;
		TextIn(dl, FontRole::Body, Rect(area.min.x, cy - S(26.0f), area.max.x, cy - S(4.0f)), Ink::Muted, msg, 0.5f);
		const Rect btn(area.Center().x - bw * 0.5f, cy + S(2.0f), area.Center().x + bw * 0.5f, cy + S(2.0f) + bh);
		if (Button("showall_lanes", btn, T("Show all"), ButtonKind::Toggled)) clearRowFilters();
		dl->PopClipRect();
		return;
	}

	const int shift = (g.type == Gesture::Keys && !g.slim) ? g.dt : 0;
	// Where a selected key is drawn while a drag moves or stretches it.
	auto dragged = [&](double t) { return g.type == Gesture::Stretch ? (double)StretchedTick((int)std::lround(t), g.pivot, g.factor) : t + shift; };
	const float kd = S(5.5f); // a key diamond's half diagonal
	const ImU32 contrastHalo = Fade(Ink::OnFill, 0.65f);
	auto cy = [&](int row) { return rows.Y(row) + rows.h * 0.5f; };
	auto keyTick = [&](int idx) {
		const int t = p.keys[(size_t)idx].tick;
		return KeySelected(p, idx) ? dragged(t) : (double)t;
	};
	// The key (or mark) nearest the pointer on the row, within reach.
	auto nearestTick = [&](int rw, double* out) -> bool {
		float best = S(10.0f);
		bool found = false;
		auto consider = [&](double t) {
			const float dx = std::fabs(v.X(t) - m.x);
			if (dx <= best) { best = dx; *out = t; found = true; }
		};
		if (rw == kRowKills) {
			if (const DemoModel::Event* e = EventNear(d, v, m.x, S(6.0f) * KillMarkScale(c))) { *out = e->tick; found = true; }
		}
		else if (rw == kRowPath) { for (const CameraPathModel::Key& k : p.keys) consider(k.tick); }
		else if (rw >= kRowPos && rw <= kRowFov) {
			int chs[7];
			const int n = RowChannels(rw, chs);
			for (int ci = 0; ci < n; ++ci)
				for (const TimelineModel::GraphKey& k : tl.channels[chs[ci]].keys) consider(k.tick);
		} else if (rw >= kRowShake && rw <= kRowSpeed) {
			for (const TimelineModel::Shake& sh : tl.shakes)
				if (rw == kRowShake || sh.style >= 0) consider(sh.tick);
		} else if (rw >= kRowScene) {
			RowKeys(sk, rows.Scene(rw), 0, true, g_scenePick);
			for (const SceneKeyRef& k : g_scenePick) consider(k.tick);
		}
		return found;
	};

	// Off-screen key lookup per row (for ◀ / ▶ edge indicators and click-to-jump).
	struct OffEdge { bool left = false, right = false; double leftTick = 0.0, rightTick = 0.0; };
	auto rowOffEdge = [&](int rw) -> OffEdge {
		OffEdge e;
		auto take = [&](double t) {
			if (t < v.t0) { if (!e.left || t > e.leftTick) { e.left = true; e.leftTick = t; } }
			else if (t > v.t1) { if (!e.right || t < e.rightTick) { e.right = true; e.rightTick = t; } }
		};
		if (rw == kRowPath) { for (const CameraPathModel::Key& k : p.keys) take(k.tick); }
		else if (rw == kRowShake) { for (const TimelineModel::Shake& sh : tl.shakes) take(sh.tick); }
		else if (rw >= kRowScene) {
			static std::vector<int> s_ep;
			RowProps(sk, rows.Scene(rw), s_ep);
			for (int q : s_ep)
				for (const SceneKeysModel::Key& k : sk.props[(size_t)q].keys) take(k.tick);
		}
		return e;
	};

	// Pre-draw hover state so diamonds, bars, and rows highlight crisply on the same frame.
	const bool inLanes = area.Contains(m) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
	const int row = rows.At(m.y);
	if (inLanes && row >= 0) HoveredRow() = row;
	const int activeHoverRow = HoveredRow();

	double hoverTick = 0.0;
	const bool idleInLanes = inLanes && g.type == Gesture::None && row >= 0;
	const bool hoverOnKey = idleInLanes && nearestTick(row, &hoverTick);
	const int hoverKeyTickInt = hoverOnKey ? (int)std::lround(hoverTick) : -1;
	const float edgeW = S(18.0f);
	const OffEdge hoverRowEdge = (idleInLanes && !hoverOnKey) ? rowOffEdge(row) : OffEdge{};
	const int hoverEdgeDir = (hoverRowEdge.left && m.x < r.min.x + edgeW) ? -1
		: ((hoverRowEdge.right && m.x > r.max.x - edgeW) ? 1 : 0);
	const bool hoverPathBar = idleInLanes && !hoverOnKey && hoverEdgeDir == 0 && row == kRowPath && p.keys.size() > 1
		&& v.T(m.x) > p.keys.front().tick && v.T(m.x) < p.keys.back().tick && std::fabs(m.y - cy(kRowPath)) <= S(8.0f);
	int stretchA = 0, stretchB = 0;
	const bool hoverStretch = idleInLanes && io.KeyAlt && hoverOnKey && SelectionEnds(c, stretchA, stretchB)
		&& (hoverKeyTickInt == stretchA || hoverKeyTickInt == stretchB);

	auto drawDiamond = [&](ImVec2 at, float rad, ImU32 fill, bool filled, float thick, bool hot) {
		const float r2 = hot ? rad + S(1.2f) : rad;
		if (filled) {
			Diamond(dl, at, r2 + S(1.0f), contrastHalo, true);
			Diamond(dl, at, r2, fill, true);
			if (hot) Diamond(dl, at, r2 + S(1.2f), Ink::Strong, false, S(1.2f));
		} else {
			Diamond(dl, at, r2, fill, false, hot ? thick + S(0.5f) : thick);
		}
	};

	dl->PushClipRect(area.min, area.max, true);

	// Subtle vertical alignment guides: render range tint, ruler major gridlines, cues, and cuts.
	const bool rangeDrag = g.type == Gesture::RangeIn || g.type == Gesture::RangeOut || g.type == Gesture::RangeMove;
	const bool hasRange = rangeDrag || (tl.renderRange && tl.renderOut > tl.renderIn);
	if (hasRange) {
		const int ra = rangeDrag ? g.r0 : tl.renderIn, rb = rangeDrag ? g.r1 : tl.renderOut;
		const float xa = std::clamp(v.X(ra), r.min.x, r.max.x), xb = std::clamp(v.X(rb), r.min.x, r.max.x);
		if (xb > xa) dl->AddRectFilled(ImVec2(xa, area.min.y), ImVec2(xb, area.max.y), Fade(kRangeGrey, 0.045f));
		if (v.Visible(ra)) dl->AddLine(ImVec2(v.X(ra), area.min.y), ImVec2(v.X(ra), area.max.y), Fade(kRangeGrey, 0.22f), 1.0f);
		if (v.Visible(rb)) dl->AddLine(ImVec2(v.X(rb), area.min.y), ImVec2(v.X(rb), area.max.y), Fade(kRangeGrey, 0.22f), 1.0f);
	}
	{
		const double rate = Rate(d);
		const double step = RulerStep(d, v);
		const double first = std::floor(((v.t0 - d.firstTick) / rate) / step) * step;
		for (int i = 0; i < 400; ++i) {
			const double t = d.firstTick + (first + step * (double)i) * rate;
			if (t > v.t1) break;
			if (t < v.t0) continue;
			const float x = std::floor(v.X(t)) + 0.5f;
			dl->AddLine(ImVec2(x, area.min.y), ImVec2(x, area.max.y), s.lineFaint, 1.0f);
		}
	}
	for (const TimelineModel::Cue& cue : tl.cues) {
		if (!v.Visible(cue.tick)) continue;
		const float x = std::floor(v.X(cue.tick)) + 0.5f;
		dl->AddLine(ImVec2(x, area.min.y), ImVec2(x, area.max.y), Fade(Ink::Warn, 0.16f), 1.0f);
	}
	for (const CameraPathModel::Cut& cut : p.cuts) {
		if (!v.Visible(cut.tick)) continue;
		const float x = std::floor(v.X(cut.tick)) + 0.5f;
		dl->AddLine(ImVec2(x, area.min.y), ImVec2(x, area.max.y), Fade(kCutTeal, 0.20f), 1.0f);
	}

	// Row horizontal banding (parent summary rows + cross-column active hover guide rail) and rules.
	for (int i = 0; i < rows.count; ++i) {
		if (!rows.Shown(i)) continue;
		const float y0 = rows.Y(i), y1 = y0 + rows.h;
		if (y1 < rows.clipY0 || y0 > rows.clipY1) continue;
		const SceneRow* sr = rows.Scene(i);
		const bool parentRow = i == kRowPath || i == kRowShake || i == kRowScene || (sr && sr->Folds());
		if (i == activeHoverRow) dl->AddRectFilled(ImVec2(r.min.x, y0), ImVec2(r.max.x, y1), Wash(0x08));
		else if (parentRow) dl->AddRectFilled(ImVec2(r.min.x, y0), ImVec2(r.max.x, y1), Wash(0x04));
		dl->AddLine(ImVec2(r.min.x, y1 - 0.5f), ImVec2(r.max.x, y1 - 0.5f), s.lineFaint, 1.0f);
	}

	// Kills, deaths, bombs and round ends, culled to the window.
	const float markScale = KillMarkScale(c);
	for (int pass = rows.Shown(kRowKills) ? 0 : 2; pass < 2; ++pass)
		for (const DemoModel::Event& e : d.events) {
			if (!v.Visible(e.tick, S(9.0f) * markScale) || (d.WatchedRole(e) != 0) != (pass == 1)) continue;
			const ImVec2 at(v.X(e.tick), cy(kRowKills));
			if (e.kind == DemoModel::EventKind::RoundEnd)
				dl->AddLine(ImVec2(at.x, rows.Y(kRowKills) + S(4.0f)), ImVec2(at.x, rows.Y(kRowKills) + rows.h - S(4.0f)), Wash(0x40), S(1.0f));
			else EventMark(dl, d, e, at, KillMarkRadius(c, d, e));
		}

	// The camera path: its range, first-run hint, pending async key ghost, cuts, and keys.
	const bool pathRow = rows.Shown(kRowPath);
	if (pathRow && p.keys.empty() && d.loaded) {
		const char* hint = Fmt("%s \xC2\xB7 %s", T("Double-click"), T("Place a camera key"));
		TextIn(dl, FontRole::Small, Rect(r.min.x + S(12.0f), rows.Y(kRowPath), r.max.x - S(12.0f), rows.Y(kRowPath) + rows.h), Ink::Faint, hint, 0.0f);
	}
	if (pathRow && !p.keys.empty()) {
		const double a = keyTick(0), b = keyTick((int)p.keys.size() - 1);
		if (b > a) {
			const ImVec2 b0(v.X(a), cy(kRowPath) - S(6.0f)), b1(v.X(b), cy(kRowPath) + S(6.0f));
			dl->AddRectFilled(b0, b1, Fade(Acc().base, hoverPathBar ? 0.24f : 0.15f), S(3.0f));
			dl->AddRect(b0, b1, Fade(Acc().base, hoverPathBar ? 0.72f : 0.42f), S(3.0f), 0, 1.0f);
		}
	}
	for (const CameraPathModel::Cut& cut : p.cuts) {
		if (!pathRow || !v.Visible(cut.tick)) continue;
		const float x = v.X(cut.tick);
		dl->AddLine(ImVec2(x, rows.Y(kRowPath) + S(3.0f)), ImVec2(x, rows.Y(kRowPath) + rows.h - S(3.0f)), kCutTeal, S(2.0f));
	}
	{
		const int pend = PendingPlaceTick();
		if (pend >= 0 && pathRow && v.Visible(pend, kd)) {
			const float pulse = CurrentScope().reducedMotion ? 0.75f : 0.55f + 0.35f * std::sin((float)ImGui::GetTime() * 6.0f);
			Diamond(dl, ImVec2(v.X(pend), cy(kRowPath)), kd + S(1.0f), Fade(Acc().base, pulse), false, S(1.8f));
		}
	}
	for (size_t i = 0; i < p.keys.size(); ++i) {
		const double t = keyTick((int)i);
		if (!pathRow || !v.Visible(t, kd)) continue;
		const bool hot = hoverOnKey && row == kRowPath && p.keys[i].tick == hoverKeyTickInt;
		drawDiamond(ImVec2(v.X(t), cy(kRowPath)), kd, KeySelected(p, (int)i) ? Acc().base : Ink::Strong, true, S(1.5f), hot);
	}
	// Position, Rotation, Field of view: their channels' keys.
	for (int rw = kRowPos; rw <= kRowFov; ++rw) {
		if (!rows.Shown(rw)) continue;
		int chs[7];
		const int n = RowChannels(rw, chs);
		for (int ci = 0; ci < n; ++ci)
			for (const TimelineModel::GraphKey& k : tl.channels[chs[ci]].keys) {
				const int idx = KeyAtTick(p, (int)std::lround(k.tick));
				const bool sel = idx >= 0 && KeySelected(p, idx);
				const double t = sel ? dragged(k.tick) : k.tick;
				if (!v.Visible(t, kd)) continue;
				const bool hot = hoverOnKey && row == rw && (int)std::lround(k.tick) == hoverKeyTickInt;
				drawDiamond(ImVec2(v.X(t), cy(rw)), kd, sel ? Acc().base : Ink::Strong, true, S(1.5f), hot);
			}
	}
	// Camera shake: each shake runs from its key to the next key (or the path's last key).
	if (rows.Shown(kRowShake) || rows.Shown(kRowStrength) || rows.Shown(kRowSpeed)) {
		const int lastKey = p.keys.empty() ? 0 : p.keys.back().tick;
		for (size_t i = 0; i < tl.shakes.size(); ++i) {
			const TimelineModel::Shake& sh = tl.shakes[i];
			const int next = i + 1 < tl.shakes.size() ? tl.shakes[i + 1].tick : lastKey;
			const float x0 = v.X(sh.tick), x1 = v.X(std::max(next, sh.tick));
			const float y = cy(kRowShake);
			if (rows.Shown(kRowShake) && sh.style >= 0 && x1 > v.x0 && x0 < v.x1 && x1 - x0 > S(2.0f)) {
				dl->AddRectFilled(ImVec2(x0, y - S(6.0f)), ImVec2(x1, y + S(6.0f)), Fade(Acc().base, 0.16f), S(3.0f));
				dl->AddRect(ImVec2(x0, y - S(6.0f)), ImVec2(x1, y + S(6.0f)), Fade(Acc().base, 0.42f), S(3.0f), 0, 1.0f);
				const char* label = tl.ShakeLabel(sh.style);
				if (label) {
					const float lw = TextSize(FontRole::Small, label).x;
					const float lx = std::max(x0, v.x0) + S(10.0f);
					if (lx + lw + S(6.0f) < x1) TextIn(dl, FontRole::Small, Rect(lx, y - S(8.0f), x1, y + S(8.0f)), Ink::Body, label, 0.0f);
				}
			}
			if (!v.Visible(sh.tick, kd)) continue;
			if (rows.Shown(kRowShake)) {
				const bool hot = hoverOnKey && row == kRowShake && sh.tick == hoverKeyTickInt;
				if (sh.style == TimelineModel::kShakeStop) {
					const float hs = S(hot ? 5.0f : 4.0f);
					dl->AddRectFilled(ImVec2(x0 - hs, y - hs), ImVec2(x0 + hs, y + hs), Ink::Danger, S(1.0f));
					if (hot) dl->AddRect(ImVec2(x0 - hs - S(1.0f), y - hs - S(1.0f)), ImVec2(x0 + hs + S(1.0f), y + hs + S(1.0f)), Ink::Strong, S(1.0f), 0, 1.0f);
				} else {
					// Consistent visual grammar: gold = selected, crisp white = unselected.
					const bool sel = ShakeSelected(sh.tick);
					drawDiamond(ImVec2(x0, y), kd, sel ? Acc().base : Ink::Strong, true, S(1.5f), hot);
				}
			}
			// Strength and Speed: a bar as high as the value, with a mark on top to drag.
			for (int rw = kRowStrength; rw <= kRowSpeed; ++rw) {
				if (!rows.Shown(rw) || sh.style < 0) continue;
				const float base = rows.Y(rw) + rows.h - S(3.0f), at = ShakeY(rows, rw, sh);
				const bool sel = ShakeSelected(sh.tick);
				const bool hot = hoverOnKey && row == rw && sh.tick == hoverKeyTickInt;
				dl->AddLine(ImVec2(x0, base), ImVec2(x0, at), Fade(Acc().base, hot ? 0.9f : 0.55f), S(hot ? 2.5f : 2.0f));
				if (x1 > x0 + S(2.0f)) dl->AddLine(ImVec2(x0, at), ImVec2(x1, at), Fade(Acc().base, 0.3f), 1.0f);
				drawDiamond(ImVec2(x0, at), S(4.5f), sel ? Acc().base : Ink::Strong, true, S(1.4f), hot);
			}
		}
	}
	// Scene keys: every animated property's keys on the summary row, an object's on its name's row, and
	// each property's on its own. A key that holds its value is a square, one of a row turned off is hollow.
	for (int rw = kRowScene; rw < rows.count; ++rw) {
		const float y = cy(rw);
		if (!rows.Shown(rw) || y + rows.h < rows.clipY0 || y - rows.h > rows.clipY1) continue;
		const SceneRow* sr = rows.Scene(rw);
		if (!sr && rw != kRowScene) continue;
		const bool sum = !sr || sr->Folds();
		static std::vector<int> s_props;
		RowProps(sk, sr, s_props);
		for (int pass = 0; pass < 2; ++pass) // the selected ones on top
			for (int q : s_props) {
				const SceneKeysModel::Property& pr = sk.props[(size_t)q];
				for (const SceneKeysModel::Key& k : pr.keys) {
					if (k.sel != (pass == 1)) continue;
					const double t = k.sel ? dragged(k.tick) : k.tick;
					if (!v.Visible(t, kd)) continue;
					const ImVec2 at(v.X(t), y);
					const bool hot = hoverOnKey && row == rw && k.tick == hoverKeyTickInt;
					const ImU32 ink = k.sel ? Acc().base : pr.muted ? Ink::Faint : sum ? Ink::Muted : Ink::Strong;
					const float d2 = sum ? S(4.0f) : kd;
					if (k.hold && !sum) {
						const float h = S(hot ? 5.0f : 4.0f);
						if (pr.muted) dl->AddRect(ImVec2(at.x - h, at.y - h), ImVec2(at.x + h, at.y + h), ink, 0.0f, 0, S(1.3f));
						else {
							dl->AddRectFilled(ImVec2(at.x - h - S(1.0f), at.y - h - S(1.0f)), ImVec2(at.x + h + S(1.0f), at.y + h + S(1.0f)), contrastHalo);
							dl->AddRectFilled(ImVec2(at.x - h, at.y - h), ImVec2(at.x + h, at.y + h), ink);
							if (hot) dl->AddRect(ImVec2(at.x - h - S(1.0f), at.y - h - S(1.0f)), ImVec2(at.x + h + S(1.0f), at.y + h + S(1.0f)), Ink::Strong, 0.0f, 0, 1.0f);
						}
					} else drawDiamond(at, d2, ink, !pr.muted, S(1.3f), hot);
				}
			}
	}

	// Off-screen keyframe ◀ / ▶ edge indicators on rows whose keys sit outside [v.t0, v.t1].
	for (int rw = kRowPath; rw < rows.count; ++rw) {
		if (!rows.Shown(rw)) continue;
		if (rw > kRowPath && rw < kRowShake) continue;
		if (rw == kRowStrength || rw == kRowSpeed) continue;
		const float y0 = rows.Y(rw), y1 = y0 + rows.h;
		if (y1 < rows.clipY0 || y0 > rows.clipY1) continue;
		const OffEdge e = rowOffEdge(rw);
		if (e.left) {
			const bool hot = row == rw && hoverEdgeDir < 0;
			const Rect pill(r.min.x + S(2.0f), y0 + S(4.0f), r.min.x + edgeW, y1 - S(4.0f));
			dl->AddRectFilled(pill.min, pill.max, hot ? s.controlHover : Fade(s.control, 0.85f), S(3.0f));
			DrawIcon(dl, Icon::ChevronLeft, pill.Center(), S(11.0f), hot ? Ink::Strong : Acc().base, 2.0f);
		}
		if (e.right) {
			const bool hot = row == rw && hoverEdgeDir > 0;
			const Rect pill(r.max.x - edgeW, y0 + S(4.0f), r.max.x - S(2.0f), y1 - S(4.0f));
			dl->AddRectFilled(pill.min, pill.max, hot ? s.controlHover : Fade(s.control, 0.85f), S(3.0f));
			DrawIcon(dl, Icon::ChevronRight, pill.Center(), S(11.0f), hot ? Ink::Strong : Acc().base, 2.0f);
		}
	}

	DrawBox(r);

	// Inline Zero-Filter recovery button below remaining row when "Only rows with keys" leaves 0 keyed tracks.
	const bool onlyKeyedActive = c.Flag("tl.onlyKeyed", false);
	bool anyKeyedRowShown = false;
	for (int rw = kRowPath; rw < rows.count && !anyKeyedRowShown; ++rw)
		if (rows.Shown(rw)) anyKeyedRowShown = true;
	const float usedBottom = rows.top + rows.h * (float)rows.Slots();
	if (onlyKeyedActive && !anyKeyedRowShown && area.max.y - usedBottom >= S(46.0f)) {
		const float cyEmpty = (usedBottom + area.max.y) * 0.5f;
		const float bw = ButtonWidth(T("Show all")), bh = S(24.0f);
		const Rect btn(area.Center().x - bw * 0.5f, cyEmpty - bh * 0.5f, area.Center().x + bw * 0.5f, cyEmpty + bh * 0.5f);
		if (Button("showall_filtered", btn, T("Show all"), ButtonKind::Quiet)) clearRowFilters();
	}
	dl->PopClipRect();

	// ---- input: one hit target over the lanes; what is under the pointer decides.
	bool hov, held;
	ImGuiID iid;
	const bool pressed = Hit("lanes", area, &hov, &held, &iid);

	if (hov && !held) {
		if (hoverEdgeDir != 0) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			const double tgt = hoverEdgeDir < 0 ? hoverRowEdge.leftTick : hoverRowEdge.rightTick;
			Tooltip(Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", hoverEdgeDir < 0 ? T("Previous key") : T("Next key"),
				TimeText(d, tgt, true), TF("tick {0}", (int)std::lround(tgt))));
		} else if (row == kRowKills) {
			if (const DemoModel::Event* near = EventNear(d, v, m.x, S(6.0f) * KillMarkScale(c))) {
				ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
				Tooltip(EventText(*near));
			}
		} else if (hoverStretch) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
		} else if (hoverOnKey) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			if (row >= kRowPath && row <= kRowFov) {
				const int idx = KeyAtTick(p, hoverKeyTickInt);
				if (idx >= 0) {
					const CameraPathModel::Key& k = p.keys[(size_t)idx];
					Tooltip(Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", TF("Camera key {0}", idx + 1),
						TimeText(d, k.tick, true), TF("tick {0}", k.tick)));
				}
			} else if (row >= kRowShake && row <= kRowSpeed) {
				if (const TimelineModel::Shake* sh = tl.ShakeAt(hoverKeyTickInt)) {
					const char* lbl = sh->style == TimelineModel::kShakeStop ? T("Stop")
						: (tl.ShakeLabel(sh->style) ? tl.ShakeLabel(sh->style) : T("Camera shake"));
					if (sh->style >= 0)
						Tooltip(Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", lbl,
							TF("Strength {0} of 10 \xC2\xB7 speed {1}", sh->intensity, sh->speed),
							TimeText(d, sh->tick, true)));
					else
						Tooltip(Fmt("%s \xC2\xB7 %s", lbl, TimeText(d, sh->tick, true)));
				}
			} else if (row >= kRowScene) {
				const SceneRow* sr = rows.Scene(row);
				if (sr && !sr->Folds() && sr->count == 1 && sr->first < (int)sk.props.size()) {
					const SceneKeysModel::Property& pr = sk.props[(size_t)sr->first];
					if (const SceneKeysModel::Key* k = pr.KeyAt(hoverKeyTickInt)) {
						const double span = pr.max - pr.min;
						Tooltip(Fmt("%s %s \xC2\xB7 %s \xC2\xB7 %s", T(pr.label.c_str()),
							Num(k->value, span > 20.0 ? 1 : 2), TimeText(d, k->tick, true), TF("tick {0}", k->tick)));
					}
				} else {
					Tooltip(Fmt("%s \xC2\xB7 %s", TimeText(d, hoverTick, true), TF("tick {0}", hoverKeyTickInt)));
				}
			}
		} else if (hoverPathBar) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
			Tooltip(Fmt("%s \xC2\xB7 %s", T("Camera path"), T("drag to move")));
		}
	}

	if (pressed) {
		const int b = PressedButton();
		double t = 0.0;
		const bool onKey = row >= 0 && nearestTick(row, &t);
		const bool camRow = row >= kRowPath && row <= kRowFov;
		const int idx = onKey && camRow ? KeyAtTick(p, (int)std::lround(t)) : -1;
		const SceneRow* sr = rows.Scene(row);
		const bool onScene = onKey && row >= kRowScene;
		const int here = (int)std::lround(SnapTick(tl, v, v.T(m.x)));
		const bool twice = b == 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
		// The scene keys under the pointer: every one of the row on that tick.
		bool sceneSel = false;
		if (onScene) {
			RowKeys(sk, sr, (int)std::lround(t), false, g_scenePick);
			sceneSel = !g_scenePick.empty();
			for (const SceneKeysModel::Property& pr : sk.props)
				for (const SceneKeysModel::Key& k : pr.keys)
					if (!k.sel && std::any_of(g_scenePick.begin(), g_scenePick.end(), [&](const SceneKeyRef& q) { return q.id == k.id; })) sceneSel = false;
		}
		// Alt on the first or last selected key stretches the spacing of them all about the other end.
		int s0 = 0, s1 = 0;
		const bool stretch = b == 0 && io.KeyAlt && onKey && SelectionEnds(c, s0, s1)
			&& ((idx >= 0 && KeySelected(p, idx)) || (onScene && sceneSel)) && ((int)std::lround(t) == s0 || (int)std::lround(t) == s1);
		if (b == 2) {
			Gesture& ng = Begin(Gesture::Pan, iid);
			ng.t0 = v.t0;
			ng.t1 = v.t1;
			ng.key = 2; // the middle button: its click clears nothing
		} else if (b == 0 && hoverEdgeDir != 0) {
			// Click an off-screen ◀ / ▶ indicator to center the window on that off-screen key.
			const double tgt = hoverEdgeDir < 0 ? hoverRowEdge.leftTick : hoverRowEdge.rightTick;
			const double span = v.Span();
			v.t0 = tgt - span * 0.5;
			v.t1 = tgt + span * 0.5;
			Clamp(c, v);
			StoreView(c, v);
		} else if (stretch) {
			Gesture& ng = Begin(Gesture::Stretch, iid);
			ng.tick = std::lround(t);
			ng.pivot = (int)std::lround(t) == s0 ? s1 : s0;
		} else if (b == 1) {
			if (idx >= 0) {
				if (!KeySelected(p, idx)) SelectKey(c, idx, false);
				OpenKeyMenu(idx, m);
			} else if (row == kRowShake) {
				// On a mark or its bar: that key's shake. Anywhere else: the menu that adds one there.
				int at = onKey ? (int)std::lround(t) : -1;
				if (at < 0 && !p.keys.empty() && here <= p.keys.back().tick)
					for (const TimelineModel::Shake& sh : tl.shakes)
						if (sh.tick <= here) at = sh.style == TimelineModel::kShakeStop ? -1 : sh.tick;
				if (at >= 0 && KeyAtTick(p, at) >= 0) OpenShakeMenu(at, m);
				else OpenEmptyMenu(here, m);
			} else if (onKey && (row == kRowStrength || row == kRowSpeed)) {
				OpenShakeMenu((int)std::lround(t), m);
			} else if (row >= kRowScene) {
				if (onScene && !sceneSel) {
					ClearSelection(c);
					SelectSceneKeys(c, g_scenePick, SelMode::Replace);
				}
				OpenSceneMenu(sk, sr, onScene ? (int)std::lround(t) : here, onScene, m);
			} else OpenEmptyMenu(here, m);
		} else if (onScene) {
			// As with camera keys: a click picks the key and goes to it, Shift or Ctrl adds it, a drag moves
			// everything picked.
			const bool add = AddKeyHeld();
			if (add) SelectSceneKeys(c, g_scenePick, sceneSel ? SelMode::Remove : SelMode::Add);
			else if (!sceneSel) {
				ClearSelection(c);
				SelectSceneKeys(c, g_scenePick, SelMode::Replace);
			}
			if (!(add && sceneSel)) {
				Gesture& ng = Begin(Gesture::Keys, iid);
				ng.scene = true;
				ng.key = row;
				ng.tick = t;
				ng.narrow = !add;
			}
		} else if (onKey && row >= kRowShake && row <= kRowSpeed) {
			const int at = (int)std::lround(t);
			const bool add = AddKeyHeld();
			if (!add) { ClearSelection(c); SeekTo(c, at); }
			if (add || !ShakeSelected(at)) SelectShake(at, add);
			const TimelineModel::Shake* s2 = tl.ShakeAt(at);
			if (s2 && s2->style >= 0 && row != kRowShake) {
				Gesture& ng = Begin(Gesture::ShakeValue, iid);
				ng.tick = at;
				ng.key = row == kRowSpeed ? 1 : 0;
				ng.r0 = ng.r1 = row == kRowSpeed ? s2->speed : s2->intensity;
			}
		} else if (twice && !onKey && sr) {
			AddSceneKeys(c, *sr, here);
		} else if (twice && !onKey && camRow) {
			PlaceCameraKey(c, here, Then::Nothing, m);
		} else if (idx >= 0) {
			const bool already = KeySelected(p, idx);
			const bool add = AddKeyHeld();
			if (!already || add) SelectKey(c, idx, add);
			if (camRow) SetGraphRow(c, row);
			Gesture& ng = Begin(Gesture::Keys, iid);
			ng.key = idx;
			ng.tick = p.keys[(size_t)idx].tick;
			// Pressing a key that is part of a selection keeps it for a drag; a plain click narrows to it.
			ng.narrow = already && !add;
			if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) SeekTo(c, ng.tick);
		} else if (onKey) {
			// Kills: clicking one goes to it.
			SeekTo(c, t);
		} else if (row == kRowPath && p.keys.size() > 1 && !AddKeyHeld() && !io.KeyAlt && v.T(m.x) > p.keys.front().tick && v.T(m.x) < p.keys.back().tick
			&& std::fabs(m.y - cy(kRowPath)) <= S(8.0f)) {
			// The path's bar: a drag carries every key with it. A click picks nothing, as on empty space.
			Gesture& ng = Begin(Gesture::Keys, iid);
			ng.key = kWholePath;
			ng.tick = p.keys.front().tick;
		} else if (b == 0 && io.KeyAlt) {
			// Trackpad-friendly pan fallback: Alt+Left-Drag on empty space pans without clearing selection.
			Gesture& ng = Begin(Gesture::Pan, iid);
			ng.t0 = v.t0;
			ng.t1 = v.t1;
			ng.key = 2;
		} else {
			// Empty space: a drag draws a selection box (Shift or Ctrl adds to the selection), a click
			// clears. The middle button, Shift+wheel and the strip below scroll.
			Gesture& ng = Begin(Gesture::Box, iid);
			ng.add = AddKeyHeld();
			ng.t0 = v.T(m.x);
		}
	}
	if (Owns(iid) && held) {
		Gesture& gg = G();
		if (gg.type == Gesture::Keys && Moved(gg)) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
			if (gg.key == kWholePath) { ClearSelection(c); SelectAllCamera(c); gg.key = 0; }
			// The lead key snaps; the rest move by the same delta, short of their neighbours.
			if (EdgeScrollView(c, v, m.x)) StoreView(c, v);
			const double raw = v.T(std::clamp(m.x, v.x0, v.x1)) - v.T(gg.start.x);
			const int want = (int)std::lround(MagnetTick(c, v, gg.tick + raw, false) - gg.tick);
			gg.dt = ClampKeyShift(p, d.firstTick, want);
			if (SceneSelCount(c) > 0) gg.dt = ClampSceneShift(sk, d.firstTick, gg.dt);
			const double at = gg.tick + gg.dt;
			DragPill(m, Fmt("%s \xC2\xB7 %s \xC2\xB7 %s%d", TimeText(d, at, true), TF("tick {0}", (int)std::lround(at)),
				gg.dt < 0 ? "\xE2\x88\x92" : "+", std::abs(gg.dt)));
		} else if (gg.type == Gesture::Stretch && Moved(gg)) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
			const double to = std::round(gg.tick + v.T(m.x) - v.T(gg.start.x));
			const double f = (to - gg.pivot) / (gg.tick - gg.pivot);
			if (CanStretch(c, gg.pivot, f)) gg.factor = f; // else it stays at the last that fits
			DragPill(m, Fmt("%s \xC2\xB7 %d%%", TimeText(d, gg.pivot + (gg.tick - gg.pivot) * gg.factor, true), (int)std::lround(gg.factor * 100.0)));
		} else if (gg.type == Gesture::ShakeValue && Moved(gg)) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
			// Up is stronger (faster); Shift is finer.
			const float px = io.KeyShift ? S(24.0f) : S(8.0f);
			const float up = (gg.start.y - m.y) / px;
			const int want = std::clamp(gg.r0 + (int)std::lround(up * (gg.key == 1 ? 5.0f : 1.0f)), gg.key == 1 ? 10 : 1, gg.key == 1 ? 100 : 10);
			const TimelineModel::Shake* s2 = tl.ShakeAt((int)gg.tick);
			if (s2) DragShake(c, *s2, want);
			DragPill(m, gg.key == 1 ? TF("speed {0}", gg.r1) : TF("strength {0} of 10", gg.r1));
		} else if (gg.type == Gesture::Pan && Moved(gg)) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			const double dt = (double)(m.x - gg.start.x) * (gg.t1 - gg.t0) / std::max(1.0f, v.x1 - v.x0);
			v.t0 = gg.t0 - dt;
			v.t1 = gg.t1 - dt;
			Clamp(c, v);
			StoreView(c, v);
		} else if (gg.type == Gesture::Box && Moved(gg)) {
			if (EdgeScrollView(c, v, m.x)) { StoreView(c, v); gg.start.x = v.X(gg.t0); }
		}
	}
	if (Released(iid, held)) {
		const Gesture gg = G();
		End();
		if (gg.type == Gesture::Keys) {
			if (gg.moved && gg.dt != 0) {
				MoveSelectedKeys(c, gg.dt);
				if (SceneSelCount(c) > 0) MoveSceneSelection(c, gg.dt);
			} else if (!gg.moved && gg.narrow && gg.scene) {
				RowKeys(sk, rows.Scene(gg.key), (int)std::lround(gg.tick), false, g_scenePick);
				if ((int)g_scenePick.size() != sk.selCount || SelectedKeyCount(p) > 0 || ShakeSelCount() > 0) {
					ClearSelection(c);
					SelectSceneKeys(c, g_scenePick, SelMode::Replace);
				}
				SeekTo(c, gg.tick);
			} else if (!gg.moved && gg.key == kWholePath) ClearSelection(c);
			else if (!gg.moved && gg.narrow) SelectKey(c, gg.key, false);
		} else if (gg.type == Gesture::ShakeValue) {
			if (gg.lastTick >= 0.0) c.act.Run("mirv_filmmaker camtl editend");
		} else if (gg.type == Gesture::Stretch) {
			if (gg.moved) StretchSelection(c, gg.pivot, gg.factor);
		} else if (gg.type == Gesture::Pan) {
			// Pan never alters selection on a short click.
		} else if (gg.type == Gesture::Box) {
			if (!gg.moved) { if (!gg.add) ClearSelection(c); }
			else {
				const double ta = std::min(gg.t0, v.T(m.x)), tb = std::max(gg.t0, v.T(m.x));
				const float ya = std::min(gg.start.y, m.y), yb = std::max(gg.start.y, m.y);
				auto over = [&](int rw) { return rows.Shown(rw) && yb >= rows.Y(rw) && ya <= rows.Y(rw) + rows.h; };
				const bool overKeys = over(kRowPath) || over(kRowPos) || over(kRowRot) || over(kRowFov);
				if (!gg.add) ClearSelection(c);
				// Scene keys: each covered row's, the summary row standing for every property.
				g_scenePick.clear();
				static std::vector<SceneKeyRef> s_row;
				for (int rw = kRowScene; rw < rows.count; ++rw) {
					if (!over(rw)) continue;
					RowKeys(sk, rows.Scene(rw), 0, true, s_row);
					for (const SceneKeyRef& k : s_row)
						if (k.tick >= ta && k.tick <= tb) g_scenePick.push_back(k);
				}
				std::sort(g_scenePick.begin(), g_scenePick.end(), [](const SceneKeyRef& a, const SceneKeyRef& b) { return a.id < b.id; });
				g_scenePick.erase(std::unique(g_scenePick.begin(), g_scenePick.end(),
					[](const SceneKeyRef& a, const SceneKeyRef& b) { return a.id == b.id; }), g_scenePick.end());
				if (!g_scenePick.empty()) SelectSceneKeys(c, g_scenePick, SelMode::Add);
				if (over(kRowShake) || over(kRowStrength) || over(kRowSpeed))
					for (const TimelineModel::Shake& sh : tl.shakes)
						if (sh.tick >= ta && sh.tick <= tb && !ShakeSelected(sh.tick)) SelectShake(sh.tick, true);
				g_boxPick.clear();
				if (overKeys)
					for (size_t i = 0; i < p.keys.size(); ++i)
						if (p.keys[i].tick >= ta && p.keys[i].tick <= tb) g_boxPick.push_back((int)i);
				if (!g_boxPick.empty()) SelectKeys(c, g_boxPick, true);
			}
		}
	}
}

// ============================================================================================ menus

namespace {

int g_keyMenuTick = -1;
int g_shakeMenuTick = -1;
std::vector<MenuItem> g_items, g_shakeItems;

ImGuiID KeyMenuId() { return ImHashStr("tl.keymenu"); }
ImGuiID KeyShakeId() { return ImHashStr("tl.keymenu.shake"); }
ImGuiID ShakeMenuId() { return ImHashStr("tl.shakemenu"); }

constexpr int kShakeStyleBase = 100;
enum : int { kGoTo = 1, kDelete, kCopyKeys, kPasteKeys, kEaseInOut, kEaseIn, kEaseOut, kSmooth, kLinear, kShakeSub,
	kStronger = 10, kWeaker, kFaster, kSlower, kStop, kApplyAll, kRemove };

MenuItem Item(const char* label, int id, const char* hint = nullptr, bool enabled = true, bool check = false) {
	MenuItem it;
	it.label = label;
	it.id = id;
	it.hint = hint;
	it.enabled = enabled;
	it.check = check;
	return it;
}
MenuItem Sep() { MenuItem it; it.kind = MenuItem::Sep; return it; }
MenuItem Cap(const char* label) { MenuItem it; it.kind = MenuItem::Caption; it.label = label; return it; }

// The shake menu for the camera key at tick t (CamPathShake keys sit on camera keys): every shake on
// the menu, the Rockstar Editor's own set first, the rest under More shakes; the strength and speed
// steps; Stop, Use on every camera key, Remove.
void BuildShakeItems(const PanelCtx& c, int t, std::vector<MenuItem>& out) {
	const TimelineModel& tl = c.m.timeline;
	const CameraPathModel& p = c.m.path;
	out.clear();
	const TimelineModel::Shake* s = tl.ShakeAt(t);
	const bool active = s && s->style >= 0;
	const TimelineModel::Shake* running = nullptr;
	for (const TimelineModel::Shake& sh : tl.shakes)
		if (sh.tick < t && (!running || sh.tick > running->tick)) running = &sh;
	const bool runningIn = running && running->style >= 0;
	MenuItem head;
	head.kind = MenuItem::Head;
	head.label = s ? (s->style == TimelineModel::kShakeStop ? T("Stop") : (tl.ShakeLabel(s->style) ? tl.ShakeLabel(s->style) : "")) : T("No shake key");
	head.hint = active ? TF("Strength {0} of 10 \xC2\xB7 speed {1}", s->intensity, s->speed) : TF("Camera key {0}", KeyAtTick(p, t) + 1);
	out.push_back(head);
	out.push_back(Sep());
	const int ess = std::min((int)tl.shakeMenu.size(), tl.shakeEssentials > 0 ? tl.shakeEssentials : 5);
	for (int i = 0; i < (int)tl.shakeMenu.size(); ++i) {
		if (i == ess) out.push_back(Cap(T("More shakes")));
		const int style = tl.shakeMenu[(size_t)i];
		const char* label = tl.ShakeLabel(style);
		if (!label) continue;
		MenuItem it = Item(label, kShakeStyleBase + style, nullptr, true, s && s->style == style);
		it.keep = true;
		out.push_back(it);
	}
	out.push_back(Sep());
	const int n = active ? s->intensity : 5, sp = active ? s->speed : 50;
	MenuItem st = Item(T("Stronger"), kStronger, TF("strength {0} of 10", std::min(10, n + 1)), active && n < 10);
	MenuItem wk = Item(T("Weaker"), kWeaker, TF("strength {0} of 10", std::max(1, n - 1)), active && n > 1);
	MenuItem fa = Item(T("Faster"), kFaster, TF("speed {0}", std::min(100, sp + 10)), active && sp < 100);
	MenuItem sl = Item(T("Slower"), kSlower, TF("speed {0}", std::max(10, sp - 10)), active && sp > 10);
	st.keep = wk.keep = fa.keep = sl.keep = true;
	out.push_back(st);
	out.push_back(wk);
	out.push_back(fa);
	out.push_back(sl);
	out.push_back(Sep());
	out.push_back(Item(T("Stop the shake here"), kStop, nullptr, runningIn || active, s && s->style == TimelineModel::kShakeStop));
	out.push_back(Item(T("Use on every camera key"), kApplyAll, nullptr, active));
	MenuItem rm = Item(T("Remove this shake key"), kRemove, nullptr, s != nullptr);
	rm.danger = true;
	out.push_back(rm);
}

void PickShake(PanelCtx& c, int t, int id) {
	const TimelineModel& tl = c.m.timeline;
	const TimelineModel::Shake* s = tl.ShakeAt(t);
	const bool active = s && s->style >= 0;
	const int n = active ? s->intensity : 5, sp = active ? s->speed : 50, style = active ? s->style : -1;
	if (id >= kShakeStyleBase) c.act.Run("mirv_filmmaker pathshake set @%d %d %d %d", t, id - kShakeStyleBase, n, sp);
	else if (id == kStronger && active) c.act.Run("mirv_filmmaker pathshake set @%d %d %d %d", t, style, std::min(10, n + 1), sp);
	else if (id == kWeaker && active) c.act.Run("mirv_filmmaker pathshake set @%d %d %d %d", t, style, std::max(1, n - 1), sp);
	else if (id == kFaster && active) c.act.Run("mirv_filmmaker pathshake set @%d %d %d %d", t, style, n, std::min(100, sp + 10));
	else if (id == kSlower && active) c.act.Run("mirv_filmmaker pathshake set @%d %d %d %d", t, style, n, std::max(10, sp - 10));
	else if (id == kStop) c.act.Run("mirv_filmmaker pathshake stop @%d", t);
	else if (id == kApplyAll) c.act.Run("mirv_filmmaker pathshake applyall @%d", t);
	else if (id == kRemove) c.act.Run("mirv_filmmaker pathshake clear @%d", t);
}

} // namespace

void OpenKeyMenu(int keyIndex, ImVec2 at) {
	if (keyIndex < 0) return;
	OpenMenuAt(KeyMenuId(), at);
	g_keyMenuTick = -2 - keyIndex; // resolved to the key's tick on the next draw, where the model is at hand
}

void OpenShakeMenu(int tick, ImVec2 at) {
	g_shakeMenuTick = tick;
	OpenMenuAt(ShakeMenuId(), at);
}

void KeyMenus(PanelCtx& c) {
	const CameraPathModel& p = c.m.path;
	// ---- the camera key menu
	if (g_keyMenuTick <= -2) {
		const int idx = -2 - g_keyMenuTick;
		g_keyMenuTick = (idx >= 0 && idx < (int)p.keys.size()) ? p.keys[(size_t)idx].tick : -1;
	}
	if (ImGui::IsPopupOpen(KeyMenuId(), ImGuiPopupFlags_None)) {
		const int t = g_keyMenuTick;
		const int idx = KeyAtTick(p, t);
		if (idx < 0) {
			// The key went away (deleted, moved by another panel): nothing to show.
			ImGui::ClosePopupToLevel(0, true);
		} else {
			const CameraPathModel::Key& k = p.keys[(size_t)idx];
			g_items.clear();
			MenuItem head;
			head.kind = MenuItem::Head;
			head.label = TF("Camera key {0}", idx + 1);
			head.hint = Fmt("%s \xC2\xB7 %s", TimeText(c.m.demo, t, true), TF("tick {0}", t));
			g_items.push_back(head);
			g_items.push_back(Sep());
			g_items.push_back(Item(T("Go to this key"), kGoTo, T("Double-click")));
			g_items.push_back(Item(T("Copy"), kCopyKeys, "Ctrl+C"));
			g_items.push_back(Item(T("Paste"), kPasteKeys, "Ctrl+V", CanPaste(c)));
			MenuItem del = Item(T("Delete Keyframe"), kDelete, "Del");
			del.danger = true;
			g_items.push_back(del);
			g_items.push_back(Sep());
			g_items.push_back(Cap(T("Keyframe Assistant")));
			const char* easeKey = c.m.hud.movie.keyEase.c_str();
			g_items.push_back(Item(T("Easy Ease"), kEaseInOut, easeKey, true, k.ease == CameraPathModel::Ease::InOut));
			g_items.push_back(Item(T("Easy Ease In"), kEaseIn, Fmt("Shift+%s", easeKey), true, k.ease == CameraPathModel::Ease::In));
			g_items.push_back(Item(T("Easy Ease Out"), kEaseOut, Fmt("Ctrl+Shift+%s", easeKey), true, k.ease == CameraPathModel::Ease::Out));
			g_items.push_back(Item(T("Smooth"), kSmooth, nullptr, true, p.smooth));
			g_items.push_back(Item(T("Linear"), kLinear, nullptr, true, !p.smooth));
			g_items.push_back(Sep());
			MenuItem shake = Item(T("Camera Shake"), kShakeSub);
			shake.sub = true;
			g_items.push_back(shake);
			int clicked = -1, sub = -1;
			Rect subRow;
			const float mainW = MenuWidth(g_items, S(250.0f));
			if (BeginMenu(KeyMenuId(), g_items.data(), (int)g_items.size(), mainW, &clicked, &sub, &subRow)) {
				BuildShakeItems(c, t, g_shakeItems);
				const float subW = MenuWidth(g_shakeItems, S(250.0f));
				if (sub == kShakeSub && !ImGui::IsPopupOpen(KeyShakeId(), ImGuiPopupFlags_None)) {
					const float dispW = ImGui::GetIO().DisplaySize.x;
					const float sx = (subRow.max.x + S(2.0f) + subW <= dispW - S(4.0f))
						? (subRow.max.x + S(2.0f))
						: std::max(S(4.0f), subRow.min.x - subW - S(2.0f));
					OpenMenuAt(KeyShakeId(), ImVec2(sx, subRow.min.y - S(4.0f)));
				}
				int sc = -1;
				if (BeginMenu(KeyShakeId(), g_shakeItems.data(), (int)g_shakeItems.size(), subW, &sc)) {
					EndMenu();
					if (sc >= 0) {
						PickShake(c, t, sc);
						bool keep = false;
						for (const MenuItem& it : g_shakeItems)
							if (it.kind == MenuItem::Item && it.id == sc) keep = it.keep;
						if (!keep) ImGui::CloseCurrentPopup();
					}
				}
				EndMenu();
			}
			switch (clicked) {
			case kGoTo: SeekTo(c, t); break;
			case kDelete: DeleteSelection(c); break;
			case kCopyKeys: CopySelection(c); break;
			case kPasteKeys: PasteAt(c, (int)std::lround(PlayheadTick(c))); break;
			case kEaseInOut: EaseSelection(c, "inout"); break;
			case kEaseIn: EaseSelection(c, "in"); break;
			case kEaseOut: EaseSelection(c, "out"); break;
			case kSmooth: InterpSelection(c, true); break;
			case kLinear: InterpSelection(c, false); break;
			default: break;
			}
		}
	}
	// ---- the shake menu on its own (the Camera shake row)
	if (ImGui::IsPopupOpen(ShakeMenuId(), ImGuiPopupFlags_None)) {
		const int t = g_shakeMenuTick;
		if (KeyAtTick(p, t) < 0) ImGui::ClosePopupToLevel(0, true);
		else {
			BuildShakeItems(c, t, g_shakeItems);
			int sc = -1;
			if (BeginMenu(ShakeMenuId(), g_shakeItems.data(), (int)g_shakeItems.size(), MenuWidth(g_shakeItems, S(250.0f)), &sc)) EndMenu();
			if (sc >= 0) PickShake(c, t, sc);
		}
	}
}

} // namespace Tl
} // namespace Ui
} // namespace Filmmaker
