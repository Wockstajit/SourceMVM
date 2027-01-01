// Config › Scene's track timeline, drawn in the shell's timeline slot while the Scene Editor is on.
// Port of SceneEditor/SceneEditorTimelineJs.h: a lane per track with the track's bar (its delay and
// length) and its animation cue blocks, the ruler and the playhead, and the selected track's curve
// (the GRAPH view and its four channels).
//
// A press on the ruler (or anywhere in the Graph view) scrubs (`sceneeditor scrub <tick>`). A press on
// a lane selects the track (`sceneeditor select track <i>`); on a cue block it also drags the cue
// (`sceneeditor cue move <i> <cue> <tick>`) and opens that cue in the inspector; on the track's bar it
// drags the track's delay (`sceneeditor delay <i> <ticks>`); elsewhere on the lane it scrubs.
//
//   Docked / Expanded  transport row, the tracks column and the lanes (or the curve) with cue labels
//   Slim               transport row and every lane stacked compactly, no labels
//
// Engine-free.

#include "SceneUi.h"

#include "../UiTimelineInternal.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Filmmaker {
namespace Ui {
namespace SceneEd {

namespace {

constexpr float kTransportH = 42.0f;
constexpr float kSlimTransportH = 50.0f;
constexpr float kHeaderH = 24.0f;
constexpr float kTracksW = 240.0f;

// The whole scene mapped onto [x0, x1] with the old dock's 8 px margins.
struct Map {
	float x0 = 0.0f, x1 = 1.0f;
	int total = 64;
	float X(double t) const { return x0 + (float)(t / (double)std::max(1, total)) * (x1 - x0); }
	int Tick(float x) const { return std::max(0, (int)std::lround((double)(x - x0) / (double)std::max(1.0f, x1 - x0) * (double)total)); }
};

Map MakeMap(const SE& se, float left, float right) {
	Map m;
	m.x0 = left + S(8.0f);
	m.x1 = std::max(m.x0 + 1.0f, right - S(8.0f));
	m.total = std::max(64, se.lengthTicks);
	return m;
}

double Rate(const SE& se) { return (double)std::max(1.0f, se.tickRate); }

// One pointer gesture at a time.
struct Drag {
	enum Kind { None, Scrub, Track, Cue } kind = None;
	ImGuiID owner = 0;
	int track = -1, cue = -1;
	int startTick = 0, origTick = 0;
	int last = -1;
};
Drag g_drag;

ImU32 CueInk() { return Acc().base; }

void DrawPlayhead(ImDrawList* dl, float x, float top, float bottom, bool head) {
	dl->AddLine(ImVec2(x, top), ImVec2(x, bottom), Tl::kPlayheadRed, S(2.0f));
	if (head) {
		const float hw = S(7.0f), hh = S(9.0f);
		dl->AddTriangleFilled(ImVec2(x - hw, top), ImVec2(x + hw, top), ImVec2(x, top + hh), Tl::kPlayheadRed);
	}
}

void Ruler(const SE& se, const Rect& r, const Map& m) {
	ImDrawList* dl = Tl::DL();
	const double rate = Rate(se);
	const double pxPerSec = (double)(m.x1 - m.x0) / ((double)m.total / rate);
	static const double steps[] = { 0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0 };
	double step = 60.0;
	for (double s : steps)
		if (s * pxPerSec >= (double)S(70.0f)) { step = s; break; }
	const double lenSec = (double)m.total / rate;
	for (double s = 0.0; s <= lenSec + 1e-6; s += step) {
		const float x = m.X(s * rate);
		dl->AddLine(ImVec2(x, r.max.y - S(6.0f)), ImVec2(x, r.max.y), Wash(0x30), 1.0f);
		const char* label = step < 1.0 ? Fmt("%.2fs", s) : Fmt("%.0fs", s);
		if (x + S(3.0f) + TextSize(FontRole::NumSmall, label).x <= r.max.x)
			Text(dl, FontRole::NumSmall, ImVec2(x + S(3.0f), r.min.y + S(4.0f)), Ink::Faint, label);
	}
}

// A track's bar and its cue blocks inside one lane. labels: draw the names where they fit whole.
void LaneContent(const SE::Track& t, bool sel, int selCue, int hovHit, const Rect& lane, const Map& m, bool labels) {
	ImDrawList* dl = Tl::DL();
	const ImU32 ink = t.enabled ? TrackInk(t) : Ink::Faint;
	const float x0 = m.X(t.delayTicks);
	const float x1 = std::max(x0 + S(14.0f), m.X(t.delayTicks + std::max(8, t.durationTicks)));
	const float h = lane.H();
	const Rect bar(x0, lane.min.y + h * 0.14f, x1, lane.max.y - h * 0.14f);
	dl->AddRectFilled(bar.min, bar.max, Fade(ink, hovHit == -2 ? 0.36f : 0.27f), S(3.0f));
	dl->AddRect(bar.min, bar.max, sel ? ink : (hovHit == -2 ? Wash(0x4a) : Wash(0x2a)), S(3.0f), 0, 1.0f);
	// The cue blocks sit inside the bar; a cue's name shows only where it fits whole.
	const float cy0 = labels ? bar.min.y + S(2.0f) : lane.min.y + h * 0.28f;
	const float cy1 = labels ? bar.max.y - S(2.0f) : lane.max.y - h * 0.28f;
	for (size_t qi = 0; qi < t.cues.size(); ++qi) {
		const SE::Cue& q = t.cues[qi];
		const bool qSel = sel && (int)qi == selCue;
		const bool qHov = (int)qi == hovHit;
		const float a = m.X(t.delayTicks + q.startTick);
		const float b = std::max(a + S(10.0f), m.X(t.delayTicks + q.startTick + q.durationTicks));
		dl->AddRectFilled(ImVec2(a, cy0), ImVec2(b, cy1), Fade(CueInk(), qSel ? 0.80f : qHov ? 0.70f : 0.55f), S(2.0f));
		dl->AddRect(ImVec2(a, cy0), ImVec2(b, cy1), qSel ? Ink::Strong : CueInk(), S(2.0f), 0, qSel ? S(1.8f) : 1.0f);
		if (labels) {
			const char* name = q.display.empty() ? q.clip.c_str() : q.display.c_str();
			const ImVec2 ts = TextSize(FontRole::Tiny, name);
			if (ts.x + S(8.0f) <= b - a)
				Text(dl, FontRole::Tiny, ImVec2(a + S(4.0f), cy0 + (cy1 - cy0 - ts.y) * 0.5f), Ink::OnFill, name);
		}
	}
}

// What a press at p on track i's lane grabs: a cue (its index), the bar (-2) or nothing (-1).
// Tests the cue's full drawn rectangle so clicking its upper half never mis-drags the track delay.
int LaneHit(const SE::Track& t, const Rect& lane, const Map& m, ImVec2 p, bool /*lowerOnly*/) {
	const float h = lane.H();
	const float barTop = lane.min.y + h * 0.14f, barBot = lane.max.y - h * 0.14f;
	if (p.y >= barTop && p.y <= barBot) {
		for (size_t q = 0; q < t.cues.size(); ++q) {
			const float a = m.X(t.delayTicks + t.cues[q].startTick);
			const float b = std::max(a + S(10.0f), m.X(t.delayTicks + t.cues[q].startTick + t.cues[q].durationTicks));
			if (p.x >= a && p.x <= b) return (int)q;
		}
	}
	const float x0 = m.X(t.delayTicks);
	const float x1 = std::max(x0 + S(14.0f), m.X(t.delayTicks + std::max(8, t.durationTicks)));
	return (p.x >= x0 && p.x <= x1) ? -2 : -1;
}

// The pointer over the lanes and the ruler. laneAt maps a y to a track index (-1 none); ruler is the
// strip that only scrubs.
template <typename LaneAt, typename LaneRect>
void Pointer(PanelCtx& c, const char* id, const Rect& area, const Rect& ruler, const Map& m, LaneAt laneAt, LaneRect laneRect,
	bool lowerOnly, bool scrubOnly) {
	const SE& se = c.m.sceneEditor;
	bool hov = false, held = false;
	ImGuiID iid = 0;
	const bool pressed = Tl::Hit(id, area, &hov, &held, &iid);
	const ImVec2 p = ImGui::GetIO().MousePos;
	if (pressed && Tl::PressedButton() == 0) {
		g_drag = Drag();
		g_drag.owner = iid;
		g_drag.kind = Drag::Scrub;
		const int tick = m.Tick(p.x);
		const int i = (scrubOnly || ruler.Contains(p)) ? -1 : laneAt(p.y);
		if (i >= 0 && i < (int)se.tracks.size()) {
			c.act.Run("mirv_filmmaker sceneeditor select track %d", i);
			const SE::Track& t = se.tracks[(size_t)i];
			const int hit = LaneHit(t, laneRect(i), m, p, lowerOnly);
			if (hit >= 0) {
				g_drag.kind = Drag::Cue;
				g_drag.track = i;
				g_drag.cue = hit;
				g_drag.origTick = t.cues[(size_t)hit].startTick;
				SelectCue(c, hit);
			} else if (hit == -2) {
				g_drag.kind = Drag::Track;
				g_drag.track = i;
				g_drag.origTick = t.delayTicks;
			}
		}
		g_drag.startTick = tick;
		if (g_drag.kind == Drag::Scrub) {
			c.act.Run("mirv_filmmaker sceneeditor scrub %d", tick);
			g_drag.last = tick;
		} else {
			g_drag.last = g_drag.origTick;
		}
		return;
	}
	if (g_drag.owner != iid || g_drag.kind == Drag::None) {
		if (hov && !scrubOnly && !ruler.Contains(p)) {
			const int hi = laneAt(p.y);
			if (hi >= 0 && hi < (int)se.tracks.size()) {
				const SE::Track& t = se.tracks[(size_t)hi];
				const int hit = LaneHit(t, laneRect(hi), m, p, lowerOnly);
				if (hit >= 0 || hit == -2) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
				if (hit >= 0 && hit < (int)t.cues.size()) {
					const SE::Cue& q = t.cues[(size_t)hit];
					const double rate = Rate(se);
					const char* name = q.display.empty() ? q.clip.c_str() : q.display.c_str();
					Tooltip(Fmt("%s  \xC2\xB7  %.2fs \xE2\x80\x93 %.2fs", name, (double)(t.delayTicks + q.startTick) / rate,
						(double)(t.delayTicks + q.startTick + q.durationTicks) / rate));
				}
			}
		}
		return;
	}
	if (!held) {
		g_drag = Drag();
		return;
	}
	if (g_drag.kind == Drag::Track || g_drag.kind == Drag::Cue) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
	const int cur = m.Tick(p.x);
	if (g_drag.kind == Drag::Scrub) {
		if (cur != g_drag.last) c.act.Run("mirv_filmmaker sceneeditor scrub %d", cur);
		g_drag.last = cur;
		return;
	}
	const int next = std::max(0, g_drag.origTick + cur - g_drag.startTick);
	if (next == g_drag.last) return;
	g_drag.last = next;
	if (g_drag.kind == Drag::Track) c.act.Run("mirv_filmmaker sceneeditor delay %d %d", g_drag.track, next);
	else c.act.Run("mirv_filmmaker sceneeditor cue move %d %d %d", g_drag.track, g_drag.cue, next);
}

// "Timeline ⤢" on the Viewfinder card: opens or closes the full timeline (the shared timeline's button).
float ExpandWidth() { return std::ceil(TextSize(FontRole::SmallStrong, T("Timeline")).x + S(42.0f)); }
void ExpandButton(PanelCtx& c, const Rect& r) {
	const bool on = c.ui.timelineExpanded;
	if (Tl::ToggleButton("expand", r, "", on)) { c.ui.timelineExpanded = !on; c.ui.Touch(); }
	const float tw = TextSize(FontRole::SmallStrong, T("Timeline")).x;
	const float x = r.min.x + (r.W() - tw - S(18.0f)) * 0.5f;
	TextIn(Tl::DL(), FontRole::SmallStrong, Rect(x, r.min.y, x + tw, r.max.y), on ? Acc().base : Ink::Body, T("Timeline"), 0.0f);
	DrawIcon(Tl::DL(), Icon::Expand, ImVec2(x + tw + S(11.0f), r.Center().y), S(13.0f), on ? Acc().base : Ink::Soft, 2.2f);
}

// Play / Stop and Loop, then the clock. Returns the x after the clock.
float TransportLeft(PanelCtx& c, const Rect& r, bool slim) {
	const SE& se = c.m.sceneEditor;
	const float cy = r.Center().y;
	const float bh = S(28.0f);
	float x = r.min.x + (slim ? 0.0f : S(12.0f));
	const float ib = slim ? S(36.0f) : S(30.0f);
	if (IconButton("play", Rect(x, cy - ib * 0.5f, x + ib, cy + ib * 0.5f), se.playing ? Icon::Pause : Icon::Play, ButtonKind::Primary, true,
			se.playing ? T("Stop") : T("Play")))
		c.act.Run(se.playing ? "mirv_filmmaker sceneeditor stop" : "mirv_filmmaker sceneeditor play");
	x += ib + S(6.0f);
	const float lw = ButtonWidth(T("Loop"));
	if (Tl::ToggleButton("loop", Rect(x, cy - bh * 0.5f, x + lw, cy + bh * 0.5f), T("Loop"), se.loop))
		c.act.Run("mirv_filmmaker sceneeditor loop %s", se.loop ? "off" : "on");
	x += lw + S(12.0f);
	// The clock runs in a slot sized for the longest time it can show (the scene's end, at least 99.99 s),
	// right-aligned in tabular figures, so nothing after it moves as the digits change.
	const double rate = Rate(se);
	const double longest = std::max({ 99.99, (double)se.lengthTicks / rate, (double)se.playheadTick / rate });
	const float cw = TextSize(FontRole::Clock, Fmt("%.2fs", longest)).x;
	TextIn(Tl::DL(), FontRole::Clock, Rect(x, r.min.y, x + cw, r.max.y), slim ? Ink::Strong : Acc().base, Fmt("%.2fs", (double)se.playheadTick / rate), 1.0f);
	x += cw + S(10.0f);
	return x;
}

// The nines of as many digits as n has: what the widest value of that length measures like.
int Widest(int n) {
	int w = 999;
	while (w < n) w = w * 10 + 9;
	return w;
}

// "/ 6.00 s   tick 150" after the clock, in tabular figures with its slots reserved for the widest
// values. Drawn only when the slots fit before maxX. Returns the x after it.
float Readout(const SE& se, float x, const Rect& r, float maxX, ImU32 ink) {
	ImDrawList* dl = Tl::DL();
	const double rate = Rate(se);
	const int total = std::max(64, se.lengthTicks);
	const float lenW = TextSize(FontRole::Num, Fmt("/ %.2f s", std::max(99.99, (double)total / rate))).x;
	const float tickW = TextSize(FontRole::Num, TF("tick {0}", Widest(std::max(total, se.playheadTick)))).x;
	const float gap = S(14.0f);
	if (x + lenW + gap + tickW > maxX) return x;
	const Rect row(x, r.min.y + S(2.0f), x + lenW, r.max.y);
	TextIn(dl, FontRole::Num, row, ink, Fmt("/ %.2f s", (double)total / rate), 0.0f);
	const Rect trow(x + lenW + gap, r.min.y + S(2.0f), x + lenW + gap + tickW, r.max.y);
	TextIn(dl, FontRole::Num, trow, ink, TF("tick {0}", se.playheadTick), 0.0f);
	return trow.max.x;
}

void Slim(PanelCtx& c, const Rect& area) {
	const SE& se = c.m.sceneEditor;
	ImDrawList* dl = Tl::DL();
	const Rect transport(area.min.x, area.min.y, area.max.x, area.min.y + S(kSlimTransportH));
	float x = TransportLeft(c, transport, true);
	const float ew = ExpandWidth();
	Readout(se, x, transport, transport.max.x - ew - S(12.0f), Ink::Muted);
	const float cy = transport.Center().y;
	ExpandButton(c, Rect(transport.max.x - ew, cy - S(14.0f), transport.max.x, cy + S(14.0f)));

	// Every lane, stacked in the strip under the transport.
	const Rect strip(area.min.x, transport.max.y + S(4.0f), area.max.x, area.max.y - S(8.0f));
	const Map m = MakeMap(se, strip.min.x, strip.max.x);
	const int n = (int)se.tracks.size();
	dl->AddRectFilled(strip.min, strip.max, Wash(0x06), S(4.0f));
	const float laneH = n > 0 ? std::min(S(14.0f), strip.H() / (float)n) : strip.H();
	auto laneRect = [&](int i) { return Rect(strip.min.x, strip.min.y + laneH * (float)i, strip.max.x, strip.min.y + laneH * (float)(i + 1)); };
	const ImVec2 mp = ImGui::GetIO().MousePos;
	const bool stripHov = strip.Contains(mp) && ImGui::IsWindowHovered();
	const int selCue = SelectedCue(c);
	dl->PushClipRect(strip.min, strip.max, true);
	for (int i = 0; i < n; ++i) {
		const bool sel = se.selKind == SE::Sel::Track && se.selTrack == i;
		const Rect lane = laneRect(i);
		if (sel) dl->AddRectFilled(lane.min, lane.max, Acc().tint);
		const int hovHit = (stripHov && lane.Contains(mp)) ? LaneHit(se.tracks[(size_t)i], lane, m, mp, false) : -1;
		LaneContent(se.tracks[(size_t)i], sel, selCue, hovHit, lane, m, false);
	}
	if (n == 0) TextIn(dl, FontRole::Small, strip, Ink::Faint, T("Record a take or add an actor"), 0.5f);
	dl->PopClipRect();
	DrawPlayhead(dl, m.X(std::min(se.playheadTick, m.total)), strip.min.y, strip.max.y, false); // a following bot plays on past the end
	Pointer(c, "slimlanes", strip, Rect(), m,
		[&](float y) { return laneH > 0.0f ? (int)((y - strip.min.y) / laneH) : -1; }, laneRect, false, false);
}

void Docked(PanelCtx& c, const Rect& area, TimelineMode mode) {
	const SE& se = c.m.sceneEditor;
	ImDrawList* dl = Tl::DL();
	const Rect transport(area.min.x, area.min.y, area.max.x, area.min.y + S(kTransportH));
	const Rect header(area.min.x, transport.max.y, area.max.x, transport.max.y + S(kHeaderH));
	const Rect body(area.min.x, header.max.y, area.max.x, area.max.y - S(6.0f));
	const float lanesX0 = area.min.x + S(kTracksW);
	const float lanesX1 = area.max.x - S(12.0f);
	const float cy = transport.Center().y;
	const float bh = S(28.0f);

	// The right cluster: (the card's button) [Graph channels only in Graph view], Timeline | Graph.
	float rx = transport.max.x - S(12.0f);
	if (mode == TimelineMode::Expanded) {
		rx -= ExpandWidth();
		ExpandButton(c, Rect(rx, cy - bh * 0.5f, rx + ExpandWidth(), cy + bh * 0.5f));
		rx -= S(10.0f);
	}
	if (se.graphView) {
		const char* channels[] = { T("Height"), T("Speed"), T("Yaw"), T("Anim weight") };
		float chW = S(8.0f);
		for (const char* l : channels) chW += TextSize(FontRole::SmallStrong, l).x + S(20.0f);
		rx -= chW;
		int ch = (int)se.channel;
		if (Segmented("channel", Rect(rx, cy - bh * 0.5f, rx + chW, cy + bh * 0.5f), channels, 4, ch, true)) {
			static const char* const words[] = { "z", "speed", "yaw", "anim" };
			c.act.Run("mirv_filmmaker sceneeditor view graph;mirv_filmmaker sceneeditor channel %s", words[std::clamp(ch, 0, 3)]);
		}
		rx -= S(10.0f);
	}
	const char* views[] = { T("Timeline"), T("Graph") };
	const float vw = TextSize(FontRole::SmallStrong, views[0]).x + TextSize(FontRole::SmallStrong, views[1]).x + S(48.0f);
	rx -= vw;
	int view = se.graphView ? 1 : 0;
	if (Segmented("view", Rect(rx, cy - bh * 0.5f, rx + vw, cy + bh * 0.5f), views, 2, view))
		c.act.Run("mirv_filmmaker sceneeditor view %s", view ? "graph" : "timeline");

	float x = TransportLeft(c, transport, false);
	const double rate = Rate(se);
	Readout(se, x, transport, rx - S(12.0f), Ink::Faint);
	dl->AddLine(ImVec2(area.min.x, transport.max.y - 0.5f), ImVec2(area.max.x, transport.max.y - 0.5f), Wash(0x0d), 1.0f);

	// The tracks column's caption and the ruler beside it.
	{
		const SE::Track* t = se.SelectedTrack();
		const char* cap = se.graphView ? Fmt("%s \xC2\xB7 %s", T("Graph"), t ? t->name.c_str() : T("Nothing selected"))
			: Fmt("%s (%d)", T("Scene tracks"), (int)se.tracks.size());
		Caption(dl, ImVec2(area.min.x + S(12.0f), header.min.y + S(7.0f)), Ink::Faint, cap);
	}
	dl->AddLine(ImVec2(area.min.x, header.max.y - 0.5f), ImVec2(area.max.x, header.max.y - 0.5f), Wash(0x0d), 1.0f);
	dl->AddLine(ImVec2(lanesX0 - 0.5f, header.min.y), ImVec2(lanesX0 - 0.5f, body.max.y), Wash(0x12), 1.0f);
	const Map m = MakeMap(se, lanesX0, lanesX1);
	const Rect ruler(lanesX0, header.min.y, lanesX1, header.max.y);
	Ruler(se, ruler, m);

	const float laneH = S(Metric::LaneH);
	const int n = (int)se.tracks.size();
	float& scroll = c.Value("config.scene.tl.scroll", 0.0f);
	const float maxScroll = std::max(0.0f, laneH * (float)n - body.H());
	if (!se.graphView && body.Contains(ImGui::GetIO().MousePos) && ImGui::GetIO().MouseWheel != 0.0f)
		scroll -= ImGui::GetIO().MouseWheel * laneH;
	scroll = std::clamp(scroll, 0.0f, maxScroll);
	const float top = body.min.y - scroll;
	auto laneRect = [&](int i) { return Rect(lanesX0, top + laneH * (float)i, lanesX1, top + laneH * (float)(i + 1)); };

	if (!se.graphView) {
		const ImVec2 mp = ImGui::GetIO().MousePos;
		const bool bodyHov = body.Contains(mp) && ImGui::IsWindowHovered();
		const int selCue = SelectedCue(c);
		dl->PushClipRect(body.min, body.max, true);
		for (int i = 0; i < n; ++i) {
			const SE::Track& t = se.tracks[(size_t)i];
			const bool sel = se.selKind == SE::Sel::Track && se.selTrack == i;
			const Rect lane = laneRect(i);
			if (lane.max.y < body.min.y || lane.min.y > body.max.y) continue;
			// The tracks column: dot, name, the delay in seconds; a click selects.
			const Rect left(area.min.x, lane.min.y, lanesX0, lane.max.y);
			ImGui::PushID(i);
			bool hov = false, held = false;
			ImGuiID iid = 0;
			if (Tl::Hit("left", left, &hov, &held, &iid) && Tl::PressedButton() == 0)
				c.act.Run("mirv_filmmaker sceneeditor select track %d", i);
			ImGui::PopID();
			if (sel) dl->AddRectFilled(left.min, left.max, Acc().tint);
			else if (hov) dl->AddRectFilled(left.min, left.max, Wash(0x08));
			dl->AddLine(ImVec2(area.min.x, lane.max.y - 0.5f), ImVec2(lanesX1, lane.max.y - 0.5f), Wash(0x0c), 1.0f);
			dl->AddCircleFilled(ImVec2(left.min.x + S(16.0f), lane.Center().y), S(4.0f), t.enabled ? TrackInk(t) : Ink::Faint);
			const char* meta = Fmt("%.1fs", (double)t.delayTicks / rate);
			const float mw = TextSize(FontRole::NumSmall, meta).x;
			char nb[160];
			TextIn(dl, FontRole::NumSmall, Rect(left.max.x - S(12.0f) - mw, lane.min.y, left.max.x - S(12.0f), lane.max.y), Ink::Muted, meta, 1.0f);
			const float nameW = left.max.x - S(12.0f) - mw - S(8.0f) - (left.min.x + S(28.0f));
			TextIn(dl, FontRole::Body, Rect(left.min.x + S(28.0f), lane.min.y, left.max.x - mw - S(20.0f), lane.max.y),
				sel ? Ink::Strong : (t.enabled ? Ink::Body : Ink::Faint), Ellipsize(FontRole::Body, t.name.c_str(), nameW, nb, sizeof(nb)), 0.0f);
			const int hovHit = (bodyHov && lane.Contains(mp)) ? LaneHit(t, lane, m, mp, true) : -1;
			LaneContent(t, sel, selCue, hovHit, lane, m, true);
		}
		if (n == 0)
			TextIn(dl, FontRole::Small, Rect(lanesX0, body.min.y, lanesX1, body.min.y + laneH * 2.0f), Ink::Faint,
				T("Record a take or add an actor to fill the timeline"), 0.5f);
		dl->PopClipRect();
	} else {
		// The selected track's curve over the whole scene.
		const SE::Graph& g = se.graph;
		const Rect plot(lanesX0, body.min.y + S(18.0f), lanesX1, body.max.y - S(18.0f));
		dl->AddLine(ImVec2(lanesX0, plot.min.y + plot.H() * 0.25f), ImVec2(lanesX1, plot.min.y + plot.H() * 0.25f), Wash(0x0a), 1.0f);
		dl->AddLine(ImVec2(lanesX0, (plot.min.y + plot.max.y) * 0.5f), ImVec2(lanesX1, (plot.min.y + plot.max.y) * 0.5f), Wash(0x16), 1.0f);
		dl->AddLine(ImVec2(lanesX0, plot.min.y + plot.H() * 0.75f), ImVec2(lanesX1, plot.min.y + plot.H() * 0.75f), Wash(0x0a), 1.0f);
		if (g.valid && g.samples.size() >= 2) {
			const float span = std::max(0.001f, g.maxVal - g.minVal);
			auto P = [&](const SE::Graph::Sample& s) {
				return ImVec2(m.X(s.tick), plot.min.y + (1.0f - (s.value - g.minVal) / span) * plot.H());
			};
			dl->PushClipRect(body.min, body.max, true);
			for (size_t i = 0; i + 1 < g.samples.size(); ++i) dl->AddLine(P(g.samples[i]), P(g.samples[i + 1]), Acc().base, S(2.0f));
			// Mark the curve's current value at the playhead tick.
			for (size_t i = 0; i + 1 < g.samples.size(); ++i) {
				const auto& a = g.samples[i];
				const auto& b = g.samples[i + 1];
				if (se.playheadTick >= a.tick && se.playheadTick <= b.tick) {
					const float t = (b.tick > a.tick) ? (float)(se.playheadTick - a.tick) / (float)(b.tick - a.tick) : 0.0f;
					const float val = a.value + (b.value - a.value) * t;
					const ImVec2 pt(m.X(se.playheadTick), plot.min.y + (1.0f - (val - g.minVal) / span) * plot.H());
					dl->AddCircleFilled(pt, S(4.5f), Acc().base);
					dl->AddCircle(pt, S(4.5f), Ink::Strong, 0, S(1.5f));
					break;
				}
			}
			dl->PopClipRect();
			const char* hi = Tl::Num(g.maxVal, 1);
			const char* lo = Tl::Num(g.minVal, 1);
			Text(dl, FontRole::NumSmall, ImVec2(area.min.x + S(12.0f), plot.min.y - S(6.0f)), Ink::Muted, hi);
			Text(dl, FontRole::NumSmall, ImVec2(area.min.x + S(12.0f), plot.max.y - S(8.0f)), Ink::Muted, lo);
		} else {
			TextIn(dl, FontRole::Small, plot, Ink::Faint, T("Select a track to see its curve."), 0.5f);
		}
	}
	DrawPlayhead(dl, m.X(std::min(se.playheadTick, m.total)), ruler.min.y, body.max.y, true);

	const Rect hitArea(lanesX0, header.min.y, lanesX1 + S(8.0f), body.max.y);
	Pointer(c, "lanes", hitArea, ruler, m,
		[&](float y) {
			if (y < body.min.y || y >= body.max.y) return -1;
			const int i = (int)std::floor((y - top) / laneH);
			return (i >= 0 && i < n) ? i : -1;
		},
		laneRect, true, se.graphView);
}

} // namespace

void Timeline(PanelCtx& c, const Rect& area, TimelineMode mode) {
	if (!area.Valid()) return;
	ImGui::PushID("scenetl");
	if (mode == TimelineMode::Slim) Slim(c, area);
	else Docked(c, area, mode);
	ImGui::PopID();
}

} // namespace SceneEd
} // namespace Ui
} // namespace Filmmaker
