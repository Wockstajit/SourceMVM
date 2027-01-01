// The playback speed dial in both transports (Studio's timeline bar, Viewfinder's timeline card). It
// is the old speed scrubber of the Panorama docks (SpeedScrubberJs.h, removed with them), rebuilt
// natively, and it now turns while the demo plays.
//
//  - The track is logarithmic, 0.05x to 20x, with 1x in the middle and a small detent there.
//  - A drag scrubs the speed. A click (under 4 px of travel) jumps to the zone the press landed in
//    (0.1x, 0.25x, 1x, 4x, 10x); the zones and their labels show while the pointer is on the dial.
//    The wheel steps through 0.05 0.1 0.25 0.5 1 2 4 10 20.
//  - The ribs sit on a drum: they bunch and dim towards the rims. While the demo plays the drum turns
//    as fast as the demo plays (above 1x a little less than proportionally, so 20x still reads as
//    motion); past what one frame can show, the ribs smear instead of strobing. Paused, it coasts to
//    a stop. Reduced motion keeps it still.
//  - Slow speeds tint the dial blue, 1x white, fast speeds amber. The readout in the middle is the
//    speed in tabular figures on an opaque pill, near white so it reads over the ribs; the pill keeps
//    one size for every speed.
//
// Sends `mirv_filmmaker timescale`, which records the value as well as setting demo_timescale, with a
// relative guard so a drag does not flood the console.
//
// Engine-free.

#include "UiTimelineInternal.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {
namespace Tl {

namespace {

constexpr double kMinSpeed = 0.05, kMaxSpeed = 20.0;
constexpr float kSnap = 0.02f;      // half-width of the 1x detent, in track fraction
constexpr float kClickSlop = 4.0f;  // 1080p px of travel that is still a click
const double kZones[] = { 0.1, 0.25, 1.0, 4.0, 10.0 };
const char* const kZoneLabels[] = { "0.1\xC3\x97", "0.25\xC3\x97", "1\xC3\x97", "4\xC3\x97", "10\xC3\x97" };
constexpr int kZoneCount = 5;
const double kSteps[] = { 0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 4.0, 10.0, 20.0 };
const char* const kStepText[] = { "0.05", "0.1", "0.25", "0.5", "1", "2", "4", "10", "20" };
constexpr int kStepCount = 9;
constexpr float kDrumRim = 1.30f;   // the drum shows ±75° of its turn

float C01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }
float Lerp(float a, float b, float t) { return a + (b - a) * t; }

double SpeedFor(float v) {
	v = C01(v);
	if (std::fabs(v - 0.5f) < kSnap) return 1.0;
	return kMinSpeed * std::pow(kMaxSpeed / kMinSpeed, (double)v);
}

float SliderFor(double sp) {
	if (!(sp > 0.0)) return 0.5f;
	return C01((float)(std::log(sp / kMinSpeed) / std::log(kMaxSpeed / kMinSpeed)));
}

ImU32 TintFor(float v) {
	const ImU32 slow = Tone::TeamCt, mid = Ink::Strong, fast = Ink::Warn;
	return v < 0.5f ? Mix(slow, mid, v / 0.5f) : Mix(mid, fast, (v - 0.5f) / 0.5f);
}

// The readout's number: a preset reads as itself ("0.25", "4"); anything else, and everything while a
// drag runs, with the decimals its range needs.
const char* SpeedNumber(double sp, bool dragging) {
	if (!dragging)
		for (int i = 0; i < kStepCount; ++i)
			if (std::fabs(sp - kSteps[i]) < kSteps[i] * 0.004) return kStepText[i];
	if (sp >= 9.995) return Fmt("%.1f", sp);
	if (sp >= 0.0995) return Fmt("%.2f", sp);
	return Fmt("%.3f", sp);
}

struct DialState {
	float phase = 0.0f;     // the drum's turn within one rib spacing (0..1)
	float play = 0.0f;      // eases to 1 while the demo plays: the drum spins up and coasts down
	float smear = 0.0f;     // 0..1: how far past one frame's worth of motion the drum is asked to turn
	int frame = -1;         // the frame the drum last turned (two transports in one frame turn it once)
	float pressX = 0.0f;
	float lastMx = 0.0f;    // previous mouse X for Shift relative fine-drag
	bool moved = false;     // the press left the click radius: a drag
	bool leftDown = false;  // left button owns the active drag/click
	bool resetOnUp = false; // double-click already reset speed to 1x
	float dragV = 0.5f;     // the track position under the drag
	double sent = -1.0;     // the last speed sent, and when
	double sentAt = -1.0e9;
};
DialState g_dial;

void Send(PanelCtx& c, double sp, bool force) {
	DialState& g = g_dial;
	// Relative: an absolute step would be far too coarse at 0.05x and meaningless at 20x.
	if (!force && g.sent > 0.0 && std::fabs(sp - g.sent) < g.sent * 0.008) return;
	g.sent = sp;
	g.sentAt = ImGui::GetTime();
	c.act.Run("mirv_filmmaker timescale %.4f", sp);
}

// The speed the dial shows: the drag's, else what was just sent until the demo reports it, else the
// demo's.
double ShownSpeed(const DemoModel& d, bool dragging) {
	const DialState& g = g_dial;
	if (dragging && g.moved) return SpeedFor(g.dragV);
	if (g.sent > 0.0 && ImGui::GetTime() - g.sentAt < 0.6 && std::fabs(d.timescale - g.sent) > g.sent * 0.005) return g.sent;
	return d.timescale > 0.0 ? d.timescale : 1.0;
}

float RibSpacing(float v) { return std::max(3.0f, S(Lerp(28.0f, 9.0f, v))); }

// One frame of the drum's turn.
void Turn(float v, double speed, bool playing) {
	DialState& g = g_dial;
	const int frame = ImGui::GetFrameCount();
	if (g.frame == frame) return;
	g.frame = frame;
	const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
	g.play += ((playing ? 1.0f : 0.0f) - g.play) * (1.0f - std::exp(-dt * 7.0f));
	if (g.play < 0.002f) g.play = 0.0f;
	if (CurrentScope().reducedMotion) {
		g.smear = 0.0f;
		return;
	}
	const float spacing = RibSpacing(v);
	const float rate = S(30.0f) * (float)(speed <= 1.0 ? speed : std::pow(speed, 0.75));
	const float want = rate * dt * g.play;
	const float cap = spacing * 0.42f;
	const float px = std::min(want, cap);
	const float smear = C01((want - cap) / (cap * 1.5f));
	g.smear += (smear - g.smear) * (1.0f - std::exp(-dt * 10.0f));
	if (g.smear < 0.01f && smear == 0.0f) g.smear = 0.0f;
	g.phase += px / spacing;
	g.phase -= std::floor(g.phase);
}

// The ribs. They move left as the demo plays, the way a timeline passes under a fixed playhead. Ribs
// under the readout pill [lens0, lens1] are drawn at lensAlpha, so none pokes out above or below it.
void Drum(ImDrawList* dl, const Rect& r, float v, float alpha, float lens0, float lens1, float lensAlpha) {
	const DialState& g = g_dial;
	const float cx = r.Center().x, cy = r.Center().y;
	const float half = r.W() * 0.5f - S(2.0f);
	const float rimSin = std::sin(kDrumRim);
	const float radius = half / rimSin;
	const float spacing = RibSpacing(v);
	const float step = spacing / radius;
	const float lw = std::max(1.0f, S(Lerp(4.5f, 1.5f, v)));
	const ImU32 tint = TintFor(v);
	const int n = (int)std::ceil(kDrumRim / step) + 1;
	for (int i = -n; i <= n + 1; ++i) {
		const float th = ((float)i - g.phase) * step;
		const float edge = kDrumRim - std::fabs(th);
		if (edge <= 0.0f) continue;
		const float facing = std::cos(th);                // 1 facing the viewer, ~0.27 at the rim
		const float d = std::fabs(std::sin(th)) / rimSin;  // 0 centre .. 1 rim
		const float x = cx + radius * std::sin(th);
		const float h = r.H() * (0.84f - 0.40f * d * d) * 0.5f;
		const float w = lw * (0.35f + 0.65f * facing) * (1.0f + 1.8f * g.smear);
		// Ribs fade in and out over the rim instead of popping.
		float a = (0.20f + 0.60f * facing) * (1.0f - 0.35f * g.smear) * C01(edge / (step * 0.8f)) * alpha;
		if (x + w * 0.5f > lens0 && x - w * 0.5f < lens1) a *= lensAlpha;
		if (a <= 0.004f) continue;
		dl->AddRectFilled(ImVec2(x - w * 0.5f, cy - h), ImVec2(x + w * 0.5f, cy + h), Fade(tint, a), w * 0.5f);
	}
}

int ZoneAt(float f) { return std::clamp((int)std::floor(C01(f) * (float)kZoneCount), 0, kZoneCount - 1); }

} // namespace

float SpeedDialMinWidth() {
	float w = 0.0f;
	for (const char* s : kZoneLabels) w = std::max(w, TextSize(FontRole::Caption, s).x);
	return std::ceil(std::max(S(130.0f), (w + S(14.0f)) * (float)kZoneCount)); // each label's chip and a gap
}

void SpeedDial(PanelCtx& c, const Rect& r) {
	const DemoModel& d = c.m.demo;
	DialState& g = g_dial;
	ImDrawList* dl = DL();
	const bool enabled = d.loaded;
	const float inset = S(3.0f);
	const float trackW = std::max(1.0f, r.W() - inset * 2.0f);

	// Input: left drag (Shift: 0.2x fine drag), left click zone, double/middle-click resets 1x, right-click opens all 9 presets.
	const ImGuiID id = ImGui::GetID("speeddial");
	const ImGuiID menuId = ImHashStr("tl.speedmenu");
	bool hov = false, held = false;
	if (ImGui::ItemAdd(ImRect(r.min, r.max), id) && enabled)
		ImGui::ButtonBehavior(ImRect(r.min, r.max), id, &hov, &held,
			ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle
				| ImGuiButtonFlags_PressedOnClick);
	const float mx = ImGui::GetIO().MousePos.x;
	if (enabled && hov && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
		OpenMenuAt(menuId, ImVec2(r.min.x, r.max.y + S(4.0f)));
	} else if (enabled && hov && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
		Send(c, 1.0, true);
	}
	if (enabled && ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
		g.pressX = g.lastMx = mx;
		g.moved = false;
		g.leftDown = true;
		g.resetOnUp = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
		g.dragV = SliderFor(ShownSpeed(d, false));
		if (g.resetOnUp) Send(c, 1.0, true);
	}
	if (held && g.leftDown && !g.resetOnUp) {
		if (!g.moved && std::fabs(mx - g.pressX) > S(kClickSlop)) {
			g.moved = true;
			g.lastMx = mx;
		}
		if (g.moved) {
			float v = g.dragV;
			if (ImGui::GetIO().KeyShift) {
				v = C01(g.dragV + ((mx - g.lastMx) / trackW) * 0.20f);
			} else {
				v = C01((mx - (r.min.x + inset)) / trackW);
				if (std::fabs(v - 0.5f) < kSnap) v = 0.5f;
			}
			if (v != g.dragV) {
				g.dragV = v;
				Send(c, SpeedFor(v), false);
			}
		}
		g.lastMx = mx;
	}
	if (enabled && ImGui::IsItemDeactivated()) {
		// A click resolves from where the press landed, so a shaky hand cannot change the answer. A drag
		// sends its last position unguarded, so the speed lands exactly where the handle stopped.
		if (g.leftDown && !g.resetOnUp) {
			if (!g.moved) Send(c, kZones[ZoneAt((g.pressX - r.min.x) / r.W())], true);
			else Send(c, SpeedFor(g.dragV), true);
		}
		g.moved = false;
		g.leftDown = false;
		g.resetOnUp = false;
	}
	if (ImGui::IsPopupOpen(menuId, ImGuiPopupFlags_None)) {
		static const char* const kStepLabels[kStepCount] = {
			"0.05\xC3\x97", "0.1\xC3\x97", "0.25\xC3\x97", "0.5\xC3\x97", "1\xC3\x97",
			"2\xC3\x97", "4\xC3\x97", "10\xC3\x97", "20\xC3\x97"
		};
		const double cur = ShownSpeed(d, false);
		int curIdx = -1;
		for (int i = 0; i < kStepCount; ++i)
			if (std::fabs(cur - kSteps[i]) < kSteps[i] * 0.01) curIdx = i;
		const int pick = ListMenu(menuId, kStepLabels, kStepCount, curIdx, S(132.0f), T("PLAYBACK"));
		if (pick >= 0 && pick < kStepCount) Send(c, kSteps[pick], true);
	}
	if (!held) Tooltip(T("Playback speed: drag to change, click a marked speed, or scroll"));
	if (hov && !held && ImGui::GetIO().MouseWheel != 0.0f) {
		const double cur = ShownSpeed(d, false);
		int to = -1;
		if (ImGui::GetIO().MouseWheel > 0.0f) {
			for (int i = 0; i < kStepCount && to < 0; ++i)
				if (kSteps[i] > cur * 1.005) to = i;
		} else {
			for (int i = kStepCount - 1; i >= 0 && to < 0; --i)
				if (kSteps[i] < cur * 0.995) to = i;
		}
		if (to >= 0) Send(c, kSteps[to], true);
	}

	const bool dragging = held && g.leftDown && g.moved;
	if (enabled && (hov || dragging))
		ImGui::SetMouseCursor(dragging ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_Hand);
	const double speed = ShownSpeed(d, held && g.leftDown);
	const float v = dragging ? g.dragV : SliderFor(speed);
	const ImU32 tint = TintFor(v);
	Turn(v, speed, enabled && (!d.paused || c.m.path.playing));

	const Surface& s = Surf();
	const float alpha = enabled ? 1.0f : 0.45f;
	const float zones = Tween(ImGui::GetID("speeddial.zones"), (hov || (held && g.leftDown)) && !dragging && enabled ? 1.0f : 0.0f, Motion::Hover);
	const float hot = Tween(ImGui::GetID("speeddial.hot"), dragging ? 2.0f : (hov || (held && g.leftDown) ? 1.0f : 0.0f), Motion::Hover);
	const float rad = S(s.controlRadius);
	const float cx = r.Center().x;

	// The body: cool dark well at the rims, a little lighter where the drum faces the viewer.
	dl->AddRectFilled(r.min, r.max, Fade(s.well, 0.94f), rad);
	dl->AddRectFilledMultiColor(ImVec2(r.min.x + rad, r.min.y + 1.0f), ImVec2(cx, r.max.y - 1.0f), Wash(0x00), Wash(0x0c), Wash(0x0c), Wash(0x00));
	dl->AddRectFilledMultiColor(ImVec2(cx, r.min.y + 1.0f), ImVec2(r.max.x - rad, r.max.y - 1.0f), Wash(0x0c), Wash(0x00), Wash(0x00), Wash(0x0c));

	// The readout pill's size, fixed for every speed (the widest number it can show).
	const char* times = "\xC3\x97";
	const float pillW = std::ceil(TabularTextWidth(FontRole::Dial, "0.000") + TextSize(FontRole::Dial, times).x + S(18.0f));
	const float pillH = r.H() - S(8.0f);
	const Rect pill(cx - pillW * 0.5f, r.Center().y - pillH * 0.5f, cx + pillW * 0.5f, r.Center().y + pillH * 0.5f);

	dl->PushClipRect(ImVec2(r.min.x + 1.0f, r.min.y + 1.0f), ImVec2(r.max.x - 1.0f, r.max.y - 1.0f), true);
	Drum(dl, r, v, alpha * (1.0f - 0.6f * zones), pill.min.x - S(1.0f), pill.max.x + S(1.0f), zones);
	// The centre line: 1x, brighter on the detent.
	dl->AddLine(ImVec2(std::floor(cx) + 0.5f, r.min.y), ImVec2(std::floor(cx) + 0.5f, r.max.y),
		Fade(Wash(std::fabs(v - 0.5f) < 0.001f ? 0x99 : 0x24), alpha), 1.0f);
	const float zw = r.W() / (float)kZoneCount;
	if (zones > 0.0f)
		for (int i = 1; i < kZoneCount; ++i) {
			const float x = std::floor(r.min.x + zw * (float)i) + 0.5f;
			dl->AddLine(ImVec2(x, r.min.y), ImVec2(x, r.max.y), Fade(s.controlLine, 0.70f * zones), 1.0f);
		}
	dl->PopClipRect();
	dl->AddRect(r.min, r.max, Fade(Mix(s.controlLine, Fade(tint, 0.58f), C01(hot)), alpha), rad, 0, 1.0f);

	// The handle, with a glow while it is hot. It passes behind the readout; its ends stay visible
	// above and below the pill.
	const float hw = S(Lerp(4.0f, 7.0f, C01(hot)) + 2.0f * C01(hot - 1.0f));
	const float hh = r.H() * (Lerp(0.70f, 0.88f, C01(hot)) + 0.12f * C01(hot - 1.0f));
	const float hx = r.min.x + inset + v * trackW;
	const Rect handle(hx - hw * 0.5f, r.Center().y - hh * 0.5f, hx + hw * 0.5f, r.Center().y + hh * 0.5f);
	auto drawHandle = [&]() {
		if (hot > 0.0f) {
			for (int k = 2; k >= 1; --k) {
				const float e = S(3.0f * (float)k);
				dl->AddRectFilled(ImVec2(handle.min.x - e, handle.min.y - e * 0.5f), ImVec2(handle.max.x + e, handle.max.y + e * 0.5f),
					Fade(tint, (k == 1 ? 0.22f : 0.10f) * std::min(hot, 1.6f) * alpha), hw * 0.5f + e);
			}
		}
		dl->AddRectFilled(ImVec2(handle.min.x - 1.0f, handle.min.y - 1.0f), ImVec2(handle.max.x + 1.0f, handle.max.y + 1.0f),
			Fade(Ink::OnFill, 0.82f * alpha), hw * 0.5f + 1.0f);
		dl->AddRectFilled(handle.min, handle.max, Fade(tint, Lerp(0.88f, 1.0f, C01(hot)) * alpha), hw * 0.5f);
	};
	drawHandle();

	// The readout: one pill size for every speed, tabular figures so digits stay rock-steady while
	// dragging; the sign in the tint. It steps back while the zones show.
	const char* num = SpeedNumber(speed, dragging);
	const float pillA = alpha * (1.0f - 0.72f * zones);
	dl->AddRectFilled(pill.min, pill.max, Fade(Ink::OnFill, 0.94f * pillA), pillH * 0.5f);
	dl->AddRect(pill.min, pill.max, Fade(tint, 0.34f * pillA), pillH * 0.5f, 0, 1.0f);
	{
		const float nw = TabularTextWidth(FontRole::Dial, num), tw = TextSize(FontRole::Dial, times).x;
		const float gap = S(1.0f);
		const float x0 = std::floor(cx - (nw + gap + tw) * 0.5f);
		TabularTextIn(dl, FontRole::Dial, Rect(x0, pill.min.y, x0 + nw, pill.max.y), Fade(Mix(tint, Ink::Strong, 0.65f), pillA), num, 0.0f);
		TextIn(dl, FontRole::Dial, Rect(x0 + nw + gap, pill.min.y, x0 + nw + gap + tw, pill.max.y), Fade(tint, 0.85f * pillA), times, 0.0f);
	}
	// Where the handle is under the pill, its ends show above and below it.
	if (handle.max.x > pill.min.x && handle.min.x < pill.max.x && zones < 1.0f) {
		dl->PushClipRect(ImVec2(handle.min.x - S(8.0f), r.min.y), ImVec2(handle.max.x + S(8.0f), pill.min.y), true);
		drawHandle();
		dl->PopClipRect();
		dl->PushClipRect(ImVec2(handle.min.x - S(8.0f), pill.max.y), ImVec2(handle.max.x + S(8.0f), r.max.y), true);
		drawHandle();
		dl->PopClipRect();
	}

	// The zones' labels while the pointer is on the dial, each on an opaque dark chip so it reads
	// over the ribs and the handle; active preset stays underlined so hovering never hides current speed.
	if (zones > 0.0f) {
		const int under = ZoneAt((mx - r.min.x) / r.W());
		const float chipH = S(16.0f);
		for (int i = 0; i < kZoneCount; ++i) {
			const Rect zr(r.min.x + zw * (float)i, r.min.y, r.min.x + zw * (float)(i + 1), r.max.y);
			const bool on = i == under && hov;
			const bool curZone = std::fabs(speed - kZones[i]) < kZones[i] * 0.03;
			const ImU32 zTint = TintFor(SliderFor(kZones[i]));
			const ImU32 ink = on ? zTint : (curZone ? Ink::Strong : Ink::Soft);
			const float lw = TextSize(FontRole::Caption, kZoneLabels[i]).x + S(8.0f);
			const ImVec2 zc = zr.Center();
			dl->AddRectFilled(ImVec2(zc.x - lw * 0.5f, zc.y - chipH * 0.5f), ImVec2(zc.x + lw * 0.5f, zc.y + chipH * 0.5f),
				Fade(Ink::OnFill, 0.90f * zones), chipH * 0.5f);
			if (curZone)
				dl->AddRect(ImVec2(zc.x - lw * 0.5f, zc.y - chipH * 0.5f), ImVec2(zc.x + lw * 0.5f, zc.y + chipH * 0.5f),
					Fade(zTint, 0.65f * zones), chipH * 0.5f, 0, 1.0f);
			TextIn(dl, FontRole::Caption, zr, Fade(ink, (on || curZone ? 1.0f : 0.82f) * zones), kZoneLabels[i], 0.5f);
		}
	}
}

} // namespace Tl
} // namespace Ui
} // namespace Filmmaker
