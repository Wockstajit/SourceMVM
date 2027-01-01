// The timeline panel: the transport, the tracks column, the ruler with the keyframe lanes or the
// graph, the whole-demo strip and the footer (Docked / Expanded), or the transport and the current
// round's strip (Slim). A native port of the TIMELINE dock (Panorama/GraphEditorJs.h), the camera
// timeline (CameraTimelineJs.h) and the demo bar's transport (DemoBarButtonsJs.h, DemoBarScrubJs.h).
//
// This file holds what every surface of the timeline shares (the window, the selection, the actions,
// the controls and the menus) and the layout. The lanes and the key menus are in
// UiTimelineLanes.cpp, the graph in UiTimelineGraph.cpp.
//
// Engine-free.

#include "UiTimelineInternal.h"

#include "Sections/RenderCommon.h"
#include "UiShell.h"

#include <imgui_internal.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace Filmmaker {
namespace Ui {

namespace Tl {

const ImU32 kChannelColor[TimelineModel::kChannels] = {
	Rgb(0xff6b6b), Rgb(0x6bd88a), Rgb(0x6ba8ff), Rgb(0xffb36b), Rgb(0xc9a0ff), Rgb(0x5fd0c0), Rgb(0xf0d25a),
};
const char* const kChannelName[TimelineModel::kChannels] = { TX("X"), TX("Y"), TX("Z"), TX("Pitch"), TX("Yaw"), TX("Roll"), TX("FOV") };

namespace {

Gesture g_gesture;
std::vector<int> g_selTicks;   // the selected camera keys, by tick, ascending
int g_lastPrimaryTick = INT_MIN;
std::vector<int> g_scratch;    // SelectedKeys' reusable buffer
std::vector<int> g_awaited;    // keys about to exist (a paste): selected as they turn up
double g_awaitUntil = 0.0;
int g_hoveredRow = -1;         // cross-column row hover (this frame)
int g_prevHoveredRow = -1;     // cross-column row hover (previous frame, read by TrackColumn)
int g_pendingPlaceTick = -1;   // async PlaceCameraKey target (-1 none)
int g_roundAim = -1;           // pending round-step target tick (-1 none)
double g_roundAimAt = 0.0;
int g_jumpFrames = 0;          // Frame counter for clock click-to-jump FieldPopup

double TickRate(const DemoModel& d) { return d.tickRate > 1.0 ? d.tickRate : 64.0; }

bool ParseTickOrTime(const DemoModel& d, const std::string& raw, double& outTick) {
	const char* p = raw.c_str();
	while (*p == ' ' || *p == '\t') ++p;
	if (!*p) return false;
	const char* colon = std::strchr(p, ':');
	double tick = 0.0;
	if (colon) {
		char* endM = nullptr;
		const long mins = std::strtol(p, &endM, 10);
		if (endM != colon || mins < 0) return false;
		char* endS = nullptr;
		const double secs = std::strtod(colon + 1, &endS);
		if (endS == colon + 1 || secs < 0.0) return false;
		tick = (double)d.firstTick + ((double)mins * 60.0 + secs) * TickRate(d);
	} else {
		char* end = nullptr;
		const double v = std::strtod(p, &end);
		if (end == p || v < 0.0) return false;
		while (*end == ' ' || *end == '\t') ++end;
		if (*end == 's' || *end == 'S') tick = (double)d.firstTick + v * TickRate(d);
		else tick = v;
	}
	if (d.lastTick > d.firstTick) tick = std::clamp(tick, (double)d.firstTick, (double)d.lastTick);
	else tick = std::max(0.0, tick);
	outTick = tick;
	return true;
}

void DrawSeekingBar(ImDrawList* dl, const Rect& r, ImU32 col) {
	const float y1 = r.max.y - S(1.0f), y0 = y1 - S(2.0f);
	if (CurrentScope().reducedMotion) {
		dl->AddRectFilled(ImVec2(r.min.x, y0), ImVec2(r.max.x, y1), Fade(col, 0.72f), S(1.0f));
		return;
	}
	const float phase = (float)std::fmod(ImGui::GetTime() * 1.15, 1.0);
	const float barW = std::max(S(18.0f), r.W() * 0.36f);
	const float x0 = r.min.x - barW + (r.W() + barW) * phase;
	dl->PushClipRect(ImVec2(r.min.x, y0 - 1.0f), ImVec2(r.max.x, y1 + 1.0f), true);
	dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + barW, y1), Fade(col, 0.85f), S(1.0f));
	dl->PopClipRect();
}

bool StepRepeatButton(const char* id, const Rect& r, const char* label, bool enabled, const char* tooltip) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hov = false, held = false;
	bool fire = false;
	if (ImGui::ItemAdd(ImRect(r.min, r.max), iid) && enabled) {
		ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hov, &held, ImGuiButtonFlags_PressedOnClick);
		static ImGuiID s_repId = 0;
		static double s_nextAt = 0.0;
		if (ImGui::IsItemActivated()) {
			fire = true;
			s_repId = iid;
			s_nextAt = ImGui::GetTime() + 0.35;
		} else if (held && s_repId == iid && ImGui::GetTime() >= s_nextAt) {
			fire = true;
			s_nextAt = ImGui::GetTime() + 0.10;
		} else if (!held && s_repId == iid) {
			s_repId = 0;
		}
	}
	const Surface& s = Surf();
	const float rad = S(s.controlRadius);
	if (hov && enabled) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	if (held && enabled) DL()->AddRectFilled(r.min, r.max, Mix(s.control, Ink::OnFill, 0.14f), rad);
	else if (hov && enabled) DL()->AddRectFilled(r.min, r.max, s.controlHover, rad);
	DL()->AddRect(r.min, r.max, enabled ? s.controlLine : Fade(s.controlLine, 0.45f), rad, 0, 1.0f);
	TextIn(DL(), FontRole::SmallStrong, r, enabled ? Ink::Body : Fade(Ink::Body, 0.40f), label, 0.5f);
	if (tooltip && hov) Tooltip(tooltip);
	return fire;
}

bool HasAnyKey(const PanelCtx& c) {
	if (!c.m.path.keys.empty()) return true;
	for (const SceneKeysModel::Property& p : c.m.sceneKeys.props)
		if (p.on && !p.keys.empty()) return true;
	return false;
}

bool HasAnyKill(const DemoModel& d) {
	for (const DemoModel::Event& e : d.events)
		if (e.kind == DemoModel::EventKind::Kill || e.kind == DemoModel::EventKind::Headshot) return true;
	return false;
}

bool HasTick(int tick) { return std::binary_search(g_selTicks.begin(), g_selTicks.end(), tick); }
void AddTick(int tick) {
	auto it = std::lower_bound(g_selTicks.begin(), g_selTicks.end(), tick);
	if (it == g_selTicks.end() || *it != tick) g_selTicks.insert(it, tick);
}
void RemoveTick(int tick) {
	auto it = std::lower_bound(g_selTicks.begin(), g_selTicks.end(), tick);
	if (it != g_selTicks.end() && *it == tick) g_selTicks.erase(it);
}

// Left-button press on r (the controls of the transport).
bool Press(const char* id, const Rect& r, bool* hovered, bool* held, bool enabled = true) {
	const ImGuiID iid = ImGui::GetID(id);
	*hovered = *held = false;
	if (!ImGui::ItemAdd(ImRect(r.min, r.max), iid)) return false;
	if (!enabled) return false;
	return ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, hovered, held);
}

} // namespace

// ============================================================================================ view

void Domain(const PanelCtx& c, double& d0, double& d1) {
	const DemoModel& d = c.m.demo;
	if (d.loaded && d.lastTick > d.firstTick) { d0 = d.firstTick; d1 = d.lastTick; return; }
	double hi = d.tick;
	for (const CameraPathModel::Key& k : c.m.path.keys) hi = std::max(hi, (double)k.tick);
	d0 = 0.0;
	d1 = hi + 2000.0;
}

void Clamp(const PanelCtx& c, View& v) {
	double d0, d1;
	Domain(c, d0, d1);
	const double dom = std::max(1.0, d1 - d0);
	double span = std::clamp(v.t1 - v.t0, std::min(16.0, dom), dom);
	double t0 = v.t0;
	if (!(t0 == t0)) t0 = d0; // NaN guard
	t0 = std::clamp(t0, d0, d1 - span);
	v.t0 = t0;
	v.t1 = t0 + span;
}

View LoadView(PanelCtx& c, float x0, float x1) {
	View v;
	v.x0 = x0;
	v.x1 = x1;
	float& a = c.Value("tl.t0", -1.0f);
	float& b = c.Value("tl.t1", -1.0f);
	// A new demo starts on its current round (and unloading resets so reloading the same demo re-frames).
	static int s_first = INT_MIN, s_last = INT_MIN;
	const DemoModel& d = c.m.demo;
	if (!d.loaded) {
		s_first = s_last = INT_MIN;
		g_roundAim = -1;
		g_pendingPlaceTick = -1;
	} else if (s_first != d.firstTick || s_last != d.lastTick) {
		if (s_last != INT_MIN) a = b = -1.0f;
		s_first = d.firstTick;
		s_last = d.lastTick;
	}
	if (a < 0.0f || b <= a) {
		const DemoModel::Round* r = d.RoundAt(d.tick);
		if (r && r->endTick > r->startTick) { v.t0 = r->startTick; v.t1 = r->endTick; }
		else if (!c.m.path.keys.empty() && c.m.path.keys.back().tick > c.m.path.keys.front().tick) {
			v.t0 = c.m.path.keys.front().tick;
			v.t1 = c.m.path.keys.back().tick;
			const double m = (v.t1 - v.t0) * 0.1;
			v.t0 -= m;
			v.t1 += m;
		} else {
			const double half = 30.0 * TickRate(d);
			v.t0 = d.tick - half;
			v.t1 = d.tick + half;
		}
	} else {
		v.t0 = a;
		v.t1 = b;
	}
	Clamp(c, v);
	return v;
}

void StoreView(PanelCtx& c, const View& v) {
	c.Value("tl.t0", -1.0f) = (float)v.t0;
	c.Value("tl.t1", -1.0f) = (float)v.t1;
}

void ZoomAt(const PanelCtx& c, View& v, double anchor, double factor) {
	const double span = v.Span();
	const double ns = span * factor;
	const double f = (anchor - v.t0) / span;
	v.t0 = anchor - f * ns;
	v.t1 = v.t0 + ns;
	// Clamp keeps the span inside the domain; re-anchor if it hit a bound.
	const double before = v.t1 - v.t0;
	Clamp(c, v);
	if (std::fabs((v.t1 - v.t0) - before) > 1e-6) {
		const double s2 = v.t1 - v.t0;
		v.t0 = anchor - f * s2;
		v.t1 = v.t0 + s2;
		Clamp(c, v);
	}
}

void PanBy(const PanelCtx& c, View& v, double dt) {
	v.t0 += dt;
	v.t1 += dt;
	Clamp(c, v);
}

void Frame(const PanelCtx& c, View& v, double a, double b) {
	if (b < a) std::swap(a, b);
	double span = std::max(64.0, b - a);
	const double mid = (a + b) * 0.5;
	span *= 1.16;
	v.t0 = mid - span * 0.5;
	v.t1 = mid + span * 0.5;
	Clamp(c, v);
}

// ============================================================================================ rows

int RowChannels(int row, int* out) {
	switch (row) {
	case kRowPath: for (int i = 0; i < 7; ++i) out[i] = i; return 7;
	case kRowPos: out[0] = 0; out[1] = 1; out[2] = 2; return 3;
	case kRowRot: out[0] = 3; out[1] = 4; out[2] = 5; return 3;
	case kRowFov: out[0] = 6; return 1;
	default: return 0;
	}
}

int GraphRow(PanelCtx& c) {
	const int r = (int)c.Value("tl.graphRow", (float)kRowPos);
	return (r >= kRowPath && r <= kRowFov) ? r : kRowPos;
}

void SetGraphRow(PanelCtx& c, int row) {
	if (row >= kRowPath && row <= kRowFov) c.Value("tl.graphRow", (float)kRowPos) = (float)row;
}

// ============================================================================================ shared

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }

bool Hit(const char* id, const Rect& r, bool* hovered, bool* held, ImGuiID* iid) {
	const ImGuiID i = ImGui::GetID(id);
	if (iid) *iid = i;
	*hovered = *held = false;
	if (!r.Valid() || !ImGui::ItemAdd(ImRect(r.min, r.max), i)) return false;
	return ImGui::ButtonBehavior(ImRect(r.min, r.max), i, hovered, held,
		ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle
			| ImGuiButtonFlags_PressedOnClick);
}

int PressedButton() {
	if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) return 1;
	if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) return 2;
	return 0;
}

Gesture& G() { return g_gesture; }

Gesture& Begin(Gesture::Type type, ImGuiID iid) {
	g_gesture = Gesture();
	g_gesture.type = type;
	g_gesture.owner = iid;
	g_gesture.start = ImGui::GetIO().MousePos;
	g_gesture.add = ImGui::GetIO().KeyShift;
	return g_gesture;
}

bool Moved(Gesture& g) {
	if (g.moved) return true;
	const ImVec2 m = ImGui::GetIO().MousePos;
	const float dx = m.x - g.start.x, dy = m.y - g.start.y;
	if (dx * dx + dy * dy > S(4.0f) * S(4.0f)) g.moved = true;
	return g.moved;
}

bool Owns(ImGuiID iid) { return g_gesture.type != Gesture::None && g_gesture.owner == iid; }

bool Released(ImGuiID iid, bool held) { return Owns(iid) && !held; }

void End() { g_gesture = Gesture(); }

double PlayheadTick(const PanelCtx& c) {
	if (g_gesture.type == Gesture::Scrub) return g_gesture.tick;
	if (c.m.timeline.scrubbing) return c.m.timeline.playhead;
	return c.m.demo.tick;
}

const char* TimeText(const DemoModel& d, double tick, bool hundredths) {
	double s = (tick - (double)d.firstTick) / TickRate(d);
	if (s < 0.0) s = 0.0;
	if (hundredths) {
		const long long h = std::llround(s * 100.0);
		return Fmt("%lld:%02lld.%02lld", h / 6000, (h / 100) % 60, h % 100);
	}
	const long long w = (long long)std::floor(s + 1e-6);
	return Fmt("%lld:%02lld", w / 60, w % 60);
}

const char* Num(double v, int decimals, const char* unit) {
	const double p = std::pow(10.0, decimals);
	const double r = std::round(v * p) / p;
	const bool neg = r < 0.0;
	return Fmt("%s%.*f%s", neg ? "\xE2\x88\x92" : "", decimals, std::fabs(r), unit ? unit : "");
}

double SnapStep(const TimelineModel& tl, const View& v) {
	const std::string& s = tl.snap;
	if (s.empty() || s == "off" || s == "0") return 0.0;
	if (s == "auto") {
		const double raw = std::max(1.0, v.Span() / 40.0);
		const double p = std::pow(10.0, std::floor(std::log10(raw)));
		const double n = raw / p;
		const double m = n < 1.5 ? 1.0 : n < 3.5 ? 2.0 : n < 7.5 ? 5.0 : 10.0;
		return std::max(1.0, std::round(m * p));
	}
	const double n = std::atof(s.c_str());
	return n >= 1.0 ? std::round(n) : 0.0;
}

double SnapTick(const TimelineModel& tl, const View& v, double t) {
	const double step = SnapStep(tl, v);
	if (step <= 0.0 || ImGui::GetIO().KeyAlt) return t;
	return std::max(0.0, std::round(t / step) * step);
}

// ============================================================================================ selection

int KeyAtTick(const CameraPathModel& p, int tick) {
	// Camera keys are stored sorted by tick; binary search avoids O(K^2) scans in lane loops.
	auto it = std::lower_bound(p.keys.begin(), p.keys.end(), tick,
		[](const CameraPathModel::Key& k, int t) { return k.tick < t; });
	if (it != p.keys.end() && it->tick == tick) return (int)(it - p.keys.begin());
	return -1;
}

void SyncSelection(const CameraPathModel& p) {
	const CameraPathModel::Key* k = p.Selected();
	const int primary = k ? k->tick : INT_MIN;
	if (primary != g_lastPrimaryTick) {
		// The Path section (or the console) picked another key: the timeline shows that one.
		if (primary != INT_MIN && !HasTick(primary)) { g_selTicks.clear(); g_selTicks.push_back(primary); }
		g_lastPrimaryTick = primary;
	}
	for (size_t i = 0; i < g_selTicks.size();) {
		if (KeyAtTick(p, g_selTicks[i]) < 0) g_selTicks.erase(g_selTicks.begin() + (long)i);
		else ++i;
	}
	if (g_awaited.empty()) return;
	bool all = true;
	for (int t : g_awaited) all = all && KeyAtTick(p, t) >= 0;
	if (all) {
		g_selTicks.clear();
		for (int t : g_awaited) AddTick(t);
	}
	if (all || ImGui::GetTime() > g_awaitUntil) g_awaited.clear();
}

void SelectTicks(const std::vector<int>& ticks) {
	g_awaited = ticks;
	g_awaitUntil = ImGui::GetTime() + 1.0;
}

bool KeySelected(const CameraPathModel& p, int index) {
	return index >= 0 && index < (int)p.keys.size() && HasTick(p.keys[(size_t)index].tick);
}

int SelectedKeyCount(const CameraPathModel& p) {
	int n = 0;
	for (const CameraPathModel::Key& k : p.keys)
		if (HasTick(k.tick)) ++n;
	return n;
}

void SelectedKeys(const CameraPathModel& p, std::vector<int>& out) {
	out.clear();
	for (size_t i = 0; i < p.keys.size(); ++i)
		if (HasTick(p.keys[i].tick)) out.push_back((int)i);
}

void SelectKey(PanelCtx& c, int index, bool add) {
	const CameraPathModel& p = c.m.path;
	if (index < 0 || index >= (int)p.keys.size()) return;
	const int tick = p.keys[(size_t)index].tick;
	if (add) {
		if (HasTick(tick)) RemoveTick(tick);
		else AddTick(tick);
		return;
	}
	ClearSceneSelection(c);
	ClearShakeSelection();
	g_selTicks.clear();
	g_selTicks.push_back(tick);
	// The old timeline only re-selected a key that was not the path's selected one (it seeks).
	if (index != p.selected) c.act.Run("mirv_filmmaker camtl select %d", index);
	g_lastPrimaryTick = tick;
}

void SelectKeys(PanelCtx& c, const std::vector<int>& indices, bool add) {
	if (!add) g_selTicks.clear();
	for (int i : indices)
		if (i >= 0 && i < (int)c.m.path.keys.size()) AddTick(c.m.path.keys[(size_t)i].tick);
}

void ClearKeySelection() { g_selTicks.clear(); }

bool GraphDomain(const PanelCtx& c) {
	return c.m.timeline.view == TimelineModel::View::Graph && c.m.timeline.graphLive;
}

int GraphSelCount(const PanelCtx& c) { return GraphDomain(c) ? c.m.timeline.graphSelCount : 0; }

// ============================================================================================ actions

void Scrub(PanelCtx& c, double tick) {
	tick = std::max(0.0, tick);
	g_roundAim = -1;
	Gesture& g = g_gesture;
	if (g.type == Gesture::Scrub) {
		g.tick = tick;
		if (std::fabs(tick - g.lastTick) < 0.01) return;
		g.lastTick = tick;
	}
	// THE PLAYHEAD HAS ONE VERB (the dock): it moves the shared cursor and drags the demo world with it.
	c.act.Run("mirv_filmmaker grapheditor playhead %.2f", tick);
}

void SeekTo(PanelCtx& c, double tick) {
	g_roundAim = -1;
	const int t = (int)std::max(0.0, std::round(tick));
	if (c.m.path.playing) {
		// A click while the camera path plays carries on from there (the camera timeline's playfrom).
		c.act.Run("mirv_filmmaker camtl playfrom %d", t);
		return;
	}
	// Land the world on a whole tick and hand the playhead back (the dock's releasePlayhead).
	c.act.Run("mirv_filmmaker grapheditor playhead %d.00", t);
	c.act.Run("mirv_filmmaker scrub release %d", t);
	c.act.Run("mirv_filmmaker grapheditor playhead release");
}

void TogglePlay(PanelCtx& c) {
	g_roundAim = -1;
	// Space and the play button play the DEMO; a camera path that is playing pauses.
	if (c.m.path.playing) c.act.Run("mirv_filmmaker camtl pause");
	else c.act.Run(c.m.demo.paused ? "demo_resume" : "demo_pause");
}

void JumpKey(PanelCtx& c, int dir, bool marks) {
	const double ph = PlayheadTick(c);
	double best = dir < 0 ? -1e300 : 1e300;
	bool found = false;
	auto consider = [&](double t) {
		if (dir < 0 ? (t < ph - 0.25 && t > best) : (t > ph + 0.25 && t < best)) { best = t; found = true; }
	};
	for (const CameraPathModel::Key& k : c.m.path.keys) consider(k.tick);
	for (const SceneKeysModel::Property& p : c.m.sceneKeys.props)
		if (p.on)
			for (const SceneKeysModel::Key& k : p.keys) consider(k.tick);
	if (marks) {
		for (const TimelineModel::Cue& q : c.m.timeline.cues) consider(q.tick);
		for (const CameraPathModel::Cut& q : c.m.path.cuts) consider(q.tick);
	}
	if (found) SeekTo(c, best);
}

void JumpKill(PanelCtx& c, int dir) {
	const DemoModel& d = c.m.demo;
	if (!d.loaded || dir == 0) return;
	const double ph = PlayheadTick(c);
	auto findKill = [&](bool watchedOnly, double& out) {
		double best = dir < 0 ? -1e300 : 1e300;
		bool found = false;
		for (const DemoModel::Event& e : d.events) {
			if (e.kind != DemoModel::EventKind::Kill && e.kind != DemoModel::EventKind::Headshot) continue;
			if (watchedOnly && d.WatchedRole(e) == 0) continue;
			const double t = (double)e.tick;
			if (dir < 0 ? (t < ph - 0.5 && t > best) : (t > ph + 0.5 && t < best)) { best = t; found = true; }
		}
		if (found) out = best;
		return found;
	};
	double target = 0.0;
	if (findKill(true, target) || findKill(false, target)) SeekTo(c, target);
}

int& HoveredRow() { return g_hoveredRow; }
void SetPendingPlaceTick(int tick) { g_pendingPlaceTick = tick; }
int PendingPlaceTick() { return g_pendingPlaceTick; }

bool EdgeScrollView(const PanelCtx& c, View& v, float mx) {
	const float over = mx > v.x1 ? mx - v.x1 : (mx < v.x0 ? mx - v.x0 : 0.0f);
	if (over == 0.0f) return false;
	const double dtScale = std::clamp((double)ImGui::GetIO().DeltaTime, 0.0, 0.05) * 60.0;
	const double step = (over > 0.0f ? 1.0 : -1.0) * v.Span()
		* std::min(0.012, std::fabs((double)over) * 0.00012) * 0.6 * dtScale;
	PanBy(c, v, step);
	return true;
}

bool PlainKeyFree(const PanelCtx& c, ImGuiKey key) {
	const std::vector<int>& taken = c.m.hud.movie.directorKeys;
	return std::find(taken.begin(), taken.end(), (int)key) == taken.end();
}

void SetRange(PanelCtx& c, bool in, int tick) {
	const TimelineModel& tl = c.m.timeline;
	double d0, d1;
	Domain(c, d0, d1);
	const int lo = (int)std::floor(d0), hi = std::max(lo + 1, (int)std::ceil(d1));
	const int defSpan = std::max(64, (int)std::lround(5.0 * TickRate(c.m.demo)));
	if (in) {
		const int outTick = (tl.renderRange && tl.renderOut > tick)
			? tl.renderOut
			: std::min(hi, std::max(tick + 1, tick + defSpan));
		c.act.Run("mirv_filmmaker render range custom %d %d", tick, std::max(tick + 1, outTick));
	} else {
		const int inTick = (tl.renderRange && tl.renderIn <= tick)
			? tl.renderIn
			: std::max(lo, std::min(tick, tick + 1 - defSpan));
		c.act.Run("mirv_filmmaker render range custom %d %d", std::min(inTick, tick), tick + 1); // Out is the tick after the last
	}
}

void SelectRow(PanelCtx& c, int row) {
	ClearSelection(c);
	if (row >= kRowPath && row <= kRowFov) SelectAllCamera(c);
	else if (row >= kRowShake && row <= kRowSpeed) {
		for (const TimelineModel::Shake& s : c.m.timeline.shakes) SelectShake(s.tick, true);
	} else if (row == kRowScene) {
		std::vector<SceneKeyRef> keys;
		RowKeys(c.m.sceneKeys, nullptr, 0, true, keys);
		if (!keys.empty()) SelectSceneKeys(c, keys, SelMode::Replace);
	}
}

void EaseSelection(PanelCtx& c, const char* mode) {
	if (SceneSelCount(c) > 0) c.act.Run("mirv_filmmaker scenekeys graph ease %s", mode);
	if (GraphDomain(c)) {
		if (c.m.timeline.graphSelCount > 0) c.act.Run("mirv_filmmaker grapheditor ease %s", mode);
		return;
	}
	SelectedKeys(c.m.path, g_scratch);
	if (g_scratch.empty()) return;
	c.act.Run("mirv_filmmaker camtl editbegin"); // one undo step for all of them
	for (int i : g_scratch) c.act.Run("mirv_filmmaker camtl ease %d %s", i, mode);
	c.act.Run("mirv_filmmaker camtl editend");
}

void InterpSelection(PanelCtx& c, bool smooth) {
	if (GraphDomain(c) && c.m.timeline.graphSelCount > 0) {
		c.act.Run("mirv_filmmaker grapheditor %s sel", smooth ? "smooth" : "linear");
		return;
	}
	// No selection: the whole camera path, as the old strip did.
	c.act.Run("mirv_filmmaker camtl interp %s", smooth ? "smooth" : "linear");
}

void DeleteSelection(PanelCtx& c) {
	if (SceneSelCount(c) > 0) c.act.Run("mirv_filmmaker scenekeys graph delsel");
	if (GraphDomain(c)) {
		DeleteShakeSelection(c);
		if (c.m.timeline.graphSelCount > 0) c.act.Run("mirv_filmmaker grapheditor delsel");
		return;
	}
	SelectedKeys(c.m.path, g_scratch);
	if (g_scratch.empty() && ShakeSelCount() == 0) return;
	c.act.Run("mirv_filmmaker camtl editbegin");
	DeleteShakeSelection(c); // before the camera keys they sit on

	// Highest index first, so the indices still to go stay valid.
	for (size_t i = g_scratch.size(); i-- > 0;) c.act.Run("mirv_filmmaker camtl delkey %d", g_scratch[i]);
	c.act.Run("mirv_filmmaker camtl editend");
	ClearKeySelection();
}

void UndoRedo(PanelCtx& c, bool redo) {
	// The newest edit first, whichever list it is in: a scene key's, or the camera path's below.
	const SceneKeysModel& sk = c.m.sceneKeys;
	const bool scene = redo ? sk.redoNext : sk.undoNext, both = redo ? sk.redoShared : sk.undoShared;
	if (scene || both) c.act.Run("mirv_filmmaker scenekeys %s", redo ? "redo" : "undo");
	if (scene) return;
	if (GraphDomain(c)) {
		const TimelineModel& tl = c.m.timeline;
		if (redo ? tl.graphCanRedo : tl.graphCanUndo) c.act.Run("mirv_filmmaker grapheditor %s", redo ? "redo" : "undo");
		return;
	}
	c.act.Run("mirv_filmmaker camtl %s", redo ? "redo" : "undo");
}

void SelectAllCamera(PanelCtx& c) {
	if (GraphDomain(c)) { c.act.Run("mirv_filmmaker grapheditor selall"); return; }
	g_selTicks.clear();
	for (const CameraPathModel::Key& k : c.m.path.keys) AddTick(k.tick);
}

void SelectAll(PanelCtx& c) {
	SelectAllCamera(c);
	// Only keys in sight, so a Del that follows takes nothing else: the slim strip shows no scene keys,
	// the graph those of its curves, the lanes those of the rows that are not hidden.
	if (SlimMode()) return;
	std::vector<SceneKeyRef> keys, row;
	if (c.m.timeline.view == TimelineModel::View::Graph) GraphSceneKeys(c, keys);
	else {
		if (FixedHidden(c, kRowPath)) ClearKeySelection();
		if (FixedHidden(c, kRowScene)) return;
		// A fold hides no keys: its row shows them.
		RowKeys(c.m.sceneKeys, nullptr, 0, true, keys);
	}
	if (!keys.empty()) SelectSceneKeys(c, keys, SelMode::Replace);
}

void ClearSelection(PanelCtx& c) {
	if (GraphDomain(c) && c.m.timeline.graphSelCount > 0) c.act.Run("mirv_filmmaker grapheditor selclear");
	ClearKeySelection();
	ClearSceneSelection(c);
	ClearShakeSelection();
}

bool CancelGesture(PanelCtx& c) {
	const Gesture g = g_gesture;
	switch (g.type) {
	case Gesture::Box:
	case Gesture::Keys: // sent on release only
	case Gesture::RangeIn:
	case Gesture::RangeOut:
	case Gesture::RangeMove:
	case Gesture::LoopIn:
	case Gesture::LoopOut:
	case Gesture::Stretch:
		break;
	case Gesture::GraphKeys: // with the graph model running every step went out; undo takes it back whole
	case Gesture::Handle:
		if (g.moved && (g.type == Gesture::Handle || g.lastTick >= 0.0)) c.act.Run("mirv_filmmaker grapheditor undo");
		break;
	case Gesture::ShakeValue:
		if (g.lastTick >= 0.0) c.act.Run("mirv_filmmaker camtl editcancel");
		break;
	case Gesture::SceneGraphKeys:
		if (g.lastTick >= 0.0) c.act.Run("mirv_filmmaker scenekeys editcancel");
		break;
	case Gesture::SceneHandle:
		c.act.Run("mirv_filmmaker scenekeys editcancel");
		break;
	default: return false;
	}
	End();
	return true;
}

int ClampKeyShift(const CameraPathModel& p, int firstTick, int dt) {
	const int n = (int)p.keys.size();
	int lo = INT_MIN / 2, hi = INT_MAX / 2;
	for (int i = 0; i < n; ++i) {
		if (!HasTick(p.keys[(size_t)i].tick)) continue;
		const int t = p.keys[(size_t)i].tick;
		int j = i - 1;
		while (j >= 0 && HasTick(p.keys[(size_t)j].tick)) --j;
		int k = i + 1;
		while (k < n && HasTick(p.keys[(size_t)k].tick)) ++k;
		lo = std::max(lo, (j >= 0 ? p.keys[(size_t)j].tick + 1 : std::max(0, firstTick)) - t);
		if (k < n) hi = std::min(hi, p.keys[(size_t)k].tick - 1 - t);
	}
	if (lo > hi) return 0;
	return std::clamp(dt, lo, hi);
}

void MoveSelectedKeys(PanelCtx& c, int dt, bool inEdit) {
	if (dt == 0) return;
	const CameraPathModel& p = c.m.path;
	SelectedKeys(p, g_scratch);
	if (g_scratch.empty()) return;
	if (!inEdit) c.act.Run("mirv_filmmaker camtl editbegin"); // one undo step for all of them
	// Moving right, the last key goes first (and the reverse), so no key lands on another's tick.
	if (dt > 0)
		for (size_t i = g_scratch.size(); i-- > 0;) {
			const int idx = g_scratch[i];
			c.act.Run("mirv_filmmaker camtl movekey %d %d", idx, p.keys[(size_t)idx].tick + dt);
		}
	else
		for (int idx : g_scratch) c.act.Run("mirv_filmmaker camtl movekey %d %d", idx, p.keys[(size_t)idx].tick + dt);
	if (!inEdit) c.act.Run("mirv_filmmaker camtl editend");
	for (int& t : g_selTicks) t += dt;
	if (g_lastPrimaryTick != INT_MIN && HasTick(g_lastPrimaryTick + dt)) g_lastPrimaryTick += dt;
}

void Nudge(PanelCtx& c, int dt) {
	const int want = dt;
	if (SelectedKeyCount(c.m.path) > 0) dt = ClampKeyShift(c.m.path, c.m.demo.firstTick, dt);
	if (SceneSelCount(c) > 0) dt = ClampSceneShift(c.m.sceneKeys, c.m.demo.firstTick, dt);
	if (dt == 0 || (dt > 0) != (want > 0)) return;
	MoveSelectedKeys(c, dt);
	if (SceneSelCount(c) > 0) MoveSceneSelection(c, dt);
}

int StretchedTick(int tick, double pivot, double factor) { return (int)std::lround(pivot + ((double)tick - pivot) * factor); }

bool SelectionEnds(const PanelCtx& c, int& a, int& b) {
	a = INT_MAX;
	b = INT_MIN;
	auto take = [&](int t) { a = std::min(a, t); b = std::max(b, t); };
	for (const CameraPathModel::Key& k : c.m.path.keys)
		if (HasTick(k.tick)) take(k.tick);
	if (SceneSelCount(c) > 0)
		for (const SceneKeysModel::Property& p : c.m.sceneKeys.props)
			for (const SceneKeysModel::Key& k : p.keys)
				if (k.sel) take(k.tick);
	return b > a;
}

bool CanStretch(const PanelCtx& c, double pivot, double factor) {
	if (!(factor > 0.0)) return false;
	// On every track the keys keep their order, and a selected one never reaches one that stays.
	int last = INT_MIN;
	for (const CameraPathModel::Key& k : c.m.path.keys) {
		const int t = HasTick(k.tick) ? StretchedTick(k.tick, pivot, factor) : k.tick;
		if (t <= last || t < 0) return false;
		last = t;
	}
	if (SceneSelCount(c) > 0)
		for (const SceneKeysModel::Property& p : c.m.sceneKeys.props) {
			last = INT_MIN;
			for (const SceneKeysModel::Key& k : p.keys) {
				const int t = k.sel ? StretchedTick(k.tick, pivot, factor) : k.tick;
				if (t <= last || t < 0) return false;
				last = t;
			}
		}
	return true;
}

void StretchSelection(PanelCtx& c, double pivot, double factor) {
	if (factor == 1.0 || !CanStretch(c, pivot, factor)) return;
	const CameraPathModel& p = c.m.path;
	SelectedKeys(p, g_scratch);
	if (!g_scratch.empty()) {
		c.act.Run("mirv_filmmaker camtl editbegin");
		// Keys going right move last first, those going left first first: none crosses another on the way.
		auto move = [&](int idx, bool right) {
			const int from = p.keys[(size_t)idx].tick, to = StretchedTick(from, pivot, factor);
			if (to != from && (to > from) == right) c.act.Run("mirv_filmmaker camtl movekey %d %d", idx, to);
		};
		for (size_t i = g_scratch.size(); i-- > 0;) move(g_scratch[i], true);
		for (int idx : g_scratch) move(idx, false);
		c.act.Run("mirv_filmmaker camtl editend");
		if (g_lastPrimaryTick != INT_MIN && HasTick(g_lastPrimaryTick)) g_lastPrimaryTick = StretchedTick(g_lastPrimaryTick, pivot, factor);
		for (int& t : g_selTicks) t = StretchedTick(t, pivot, factor);
	}
	if (SceneSelCount(c) > 0) {
		c.act.Run("mirv_filmmaker scenekeys editbegin");
		c.act.Run("mirv_filmmaker scenekeys graph scalesel %.2f %.8f", pivot, factor);
		c.act.Run("mirv_filmmaker scenekeys editend");
	}
}

void Fit(PanelCtx& c, View& v) {
	const CameraPathModel& p = c.m.path;
	double a = 1e300, b = -1e300;
	for (const CameraPathModel::Key& k : p.keys)
		if (HasTick(k.tick)) { a = std::min(a, (double)k.tick); b = std::max(b, (double)k.tick); }
	if (SceneSelCount(c) > 0)
		for (const SceneKeysModel::Property& sp : c.m.sceneKeys.props)
			for (const SceneKeysModel::Key& k : sp.keys)
				if (k.sel) { a = std::min(a, (double)k.tick); b = std::max(b, (double)k.tick); }
	if (a > b)
		for (const CameraPathModel::Key& k : p.keys) { a = std::min(a, (double)k.tick); b = std::max(b, (double)k.tick); }
	if (a > b) {
		const DemoModel::Round* r = c.m.demo.RoundAt((int)PlayheadTick(c));
		if (r) { a = r->startTick; b = r->endTick; }
	}
	if (a > b) { a = PlayheadTick(c) - 10.0 * TickRate(c.m.demo); b = PlayheadTick(c) + 10.0 * TickRate(c.m.demo); }
	if (b - a < 4.0 * TickRate(c.m.demo)) { const double m = (a + b) * 0.5; a = m - 2.0 * TickRate(c.m.demo); b = m + 2.0 * TickRate(c.m.demo); }
	Frame(c, v, a, b);
	StoreView(c, v);
}

// ============================================================================================ controls

bool ToggleButton(const char* id, const Rect& r, const char* label, bool on, const char* tooltip) {
	bool hovered, held;
	const bool pressed = Press(id, r, &hovered, &held);
	const Surface& s = Surf();
	const Accent& a = Acc();
	const float rad = S(s.controlRadius);
	if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	ImU32 fill = on ? a.tint : (hovered ? s.controlHover : 0);
	if (held) fill = Mix(fill ? fill : s.control, Ink::OnFill, 0.14f);
	if (fill) DL()->AddRectFilled(r.min, r.max, fill, rad);
	DL()->AddRect(r.min, r.max, on ? AccentLine(a) : s.controlLine, rad, 0, 1.0f);
	TextIn(DL(), FontRole::SmallStrong, r, on ? Ink::Strong : Ink::Body, label, 0.5f);
	if (tooltip && hovered) Tooltip(tooltip);
	return pressed;
}

float StepPickerWidth(const char* label) { return std::ceil(TextSize(FontRole::SmallStrong, label).x + S(56.0f)); }

int StepPicker(const char* id, const Rect& r, const char* label, bool enabled) {
	const Surface& s = Surf();
	const float rad = S(s.controlRadius);
	const float aw = S(24.0f);
	ImGui::PushID(id);
	const Rect left(r.min.x, r.min.y, r.min.x + aw, r.max.y);
	const Rect mid(r.min.x + aw, r.min.y, r.max.x - aw, r.max.y);
	const Rect right(r.max.x - aw, r.min.y, r.max.x, r.max.y);
	bool hl, hdl, hm, hdm, hr, hdr;
	const bool pl = Press("l", left, &hl, &hdl, enabled);
	const bool pm = Press("m", mid, &hm, &hdm, enabled);
	const bool pr = Press("r", right, &hr, &hdr, enabled);
	ImGui::PopID();
	if (enabled && (hl || hm || hr)) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	const ImU32 wash = s.controlHover;
	if (hl) DL()->AddRectFilled(left.min, left.max, wash, rad, ImDrawFlags_RoundCornersLeft);
	if (hm) DL()->AddRectFilled(mid.min, mid.max, wash, 0.0f);
	if (hr) DL()->AddRectFilled(right.min, right.max, wash, rad, ImDrawFlags_RoundCornersRight);
	DL()->AddRect(r.min, r.max, s.controlLine, rad, 0, 1.0f);
	const ImU32 ink = enabled ? Ink::Body : Fade(Ink::Body, 0.45f);
	DrawIcon(DL(), Icon::ChevronLeft, left.Center(), S(13.0f), enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), 2.2f);
	DrawIcon(DL(), Icon::ChevronRight, right.Center(), S(13.0f), enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), 2.2f);
	TextIn(DL(), FontRole::SmallStrong, mid, ink, label, 0.5f);
	if (pl) return -1;
	if (pr) return 1;
	if (pm) return 2;
	return 0;
}

float MenuButtonWidth(const char* label) { return std::ceil(TextSize(FontRole::SmallStrong, label).x + S(36.0f)); }

bool MenuButton(const char* id, const Rect& r, const char* label, bool enabled) {
	bool hovered, held;
	const bool pressed = Press(id, r, &hovered, &held, enabled);
	const Surface& s = Surf();
	const float rad = S(s.controlRadius);
	if (enabled && hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	if (hovered) DL()->AddRectFilled(r.min, r.max, s.controlHover, rad);
	DL()->AddRect(r.min, r.max, s.controlLine, rad, 0, 1.0f);
	const ImU32 ink = enabled ? Ink::Body : Fade(Ink::Body, 0.45f);
	TextIn(DL(), FontRole::SmallStrong, Rect(r.min.x + S(10.0f), r.min.y, r.max.x - S(20.0f), r.max.y), ink, label, 0.0f);
	DrawIcon(DL(), Icon::ChevronDown, ImVec2(r.max.x - S(13.0f), r.Center().y), S(11.0f), Ink::Muted, 2.2f);
	return pressed;
}

// ============================================================================================ menus

namespace {

struct MenuPos { ImGuiID id; ImVec2 at; };
std::vector<MenuPos> g_menuAt;

ImVec2* MenuAt(ImGuiID id) {
	for (MenuPos& m : g_menuAt)
		if (m.id == id) return &m.at;
	return nullptr;
}

float ItemH(const MenuItem& it) {
	switch (it.kind) {
	case MenuItem::Head: return S(44.0f);
	case MenuItem::Sep: return S(9.0f);
	case MenuItem::Caption: return S(24.0f);
	default: return S(28.0f);
	}
}

bool g_menuStylePushed = false;

} // namespace

void OpenMenuAt(ImGuiID id, ImVec2 at) {
	if (ImVec2* p = MenuAt(id)) *p = at;
	else g_menuAt.push_back({ id, at });
	ImGui::OpenPopupEx(id);
}

bool BeginMenu(ImGuiID id, const MenuItem* items, int n, float w, int* clicked, int* hoveredSub, Rect* subRow) {
	*clicked = -1;
	if (hoveredSub) *hoveredSub = -1;
	if (!ImGui::IsPopupOpen(id, ImGuiPopupFlags_None)) return false;
	float contentH = 0.0f;
	for (int i = 0; i < n; ++i) contentH += ItemH(items[i]);
	const ImVec2 disp = ImGui::GetIO().DisplaySize;
	const float h = std::min(contentH + S(8.0f), std::max(S(120.0f), disp.y - S(16.0f)));
	ImVec2 at = MenuAt(id) ? *MenuAt(id) : ImGui::GetIO().MousePos;
	at.x = std::max(S(4.0f), std::min(at.x, disp.x - w - S(4.0f)));
	if (at.y + h > disp.y - S(4.0f)) at.y = std::max(S(4.0f), disp.y - S(4.0f) - h);
	ImGui::SetNextWindowPos(at);
	ImGui::SetNextWindowSize(ImVec2(w, h));
	ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
	if (!ImGui::BeginPopupEx(id, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove
			| ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(2);
		return false;
	}
	const Surface& s = Surf();
	const float prRad = S(s.popupRadius);
	const Rect pr(ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x + w, ImGui::GetWindowPos().y + h));
	Shadow(DL(), pr, prRad, S(14.0f), Fade(Ink::OnFill, 0.55f));
	DL()->AddRectFilled(pr.min, pr.max, s.popup, prRad);
	DL()->AddRect(pr.min, pr.max, s.panelLine, prRad, 0, 1.0f);
	DL()->AddLine(ImVec2(pr.min.x + prRad, pr.min.y + 0.5f), ImVec2(pr.max.x - prRad, pr.min.y + 0.5f), s.topRim, 1.0f);
	const Rect inner = pr.Inset(0.0f, S(4.0f));
	const bool scrolls = contentH > inner.H() + 0.5f;
	const float scroll = scrolls ? BeginScroll("menu", inner) : 0.0f;
	float y = inner.min.y - scroll;
	for (int i = 0; i < n; ++i) {
		const MenuItem& it = items[i];
		const float ih = ItemH(it);
		const Rect row(inner.min.x + S(4.0f), y, inner.max.x - S(4.0f), y + ih);
		y += ih;
		if (row.max.y < inner.min.y || row.min.y > inner.max.y) continue;
		switch (it.kind) {
		case MenuItem::Sep:
			DL()->AddLine(ImVec2(row.min.x + S(6.0f), row.Center().y), ImVec2(row.max.x - S(6.0f), row.Center().y), s.line, 1.0f);
			break;
		case MenuItem::Caption:
			Caption(DL(), ImVec2(row.min.x + S(8.0f), row.min.y + S(8.0f)), Ink::Faint, it.label);
			break;
		case MenuItem::Head: {
			char buf[256];
			Text(DL(), FontRole::BodyStrong, ImVec2(row.min.x + S(8.0f), row.min.y + S(6.0f)), Ink::Strong,
				Ellipsize(FontRole::BodyStrong, it.label, row.W() - S(16.0f), buf, sizeof(buf)));
			if (it.hint) Text(DL(), FontRole::Small, ImVec2(row.min.x + S(8.0f), row.min.y + S(24.0f)), Ink::Muted, it.hint);
			break;
		}
		default: {
			ImGui::PushID(i);
			bool hov, held;
			const bool pressed = Press("it", row, &hov, &held, it.enabled);
			ImGui::PopID();
			const bool hot = hov && it.enabled;
			if (hot) DL()->AddRectFilled(row.min, row.max, it.danger ? Ink::DangerTint : s.controlHover, S(4.0f));
			if (it.check) DrawIcon(DL(), Icon::Check, ImVec2(row.min.x + S(13.0f), row.Center().y), S(14.0f), Acc().base, 2.4f);
			ImU32 ink = it.color ? it.color : (it.danger ? Ink::Danger : (it.check ? Ink::Strong : Ink::Body));
			if (!it.enabled) ink = Fade(ink, 0.4f);
			TextIn(DL(), FontRole::Body, Rect(row.min.x + S(28.0f), row.min.y, row.max.x - S(8.0f), row.max.y), ink, it.label, 0.0f);
			if (it.sub) DrawIcon(DL(), Icon::ChevronRight, ImVec2(row.max.x - S(12.0f), row.Center().y), S(12.0f), Ink::Faint, 2.2f);
			else if (it.hint)
				TextIn(DL(), FontRole::Small, Rect(row.min.x, row.min.y, row.max.x - S(10.0f), row.max.y),
					it.enabled ? Ink::Faint : Fade(Ink::Faint, 0.5f), it.hint, 1.0f);
			if (it.sub && it.enabled && (hov || pressed)) {
				if (hoveredSub) *hoveredSub = it.id;
				if (subRow) *subRow = row;
			} else if (pressed && !it.sub) {
				*clicked = it.id;
				if (!it.keep) ImGui::CloseCurrentPopup();
			}
			break;
		}
		}
	}
	if (scrolls) EndScroll("menu", inner, contentH);
	g_menuStylePushed = true;
	return true;
}

void EndMenu() {
	ImGui::EndPopup();
	if (g_menuStylePushed) {
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(2);
	}
}

int ListMenu(ImGuiID id, const char* const* labels, int n, int current, float w, const char* title) {
	if (!ImGui::IsPopupOpen(id, ImGuiPopupFlags_None)) return -1;
	static std::vector<MenuItem> items;
	items.clear();
	if (title) {
		MenuItem cap;
		cap.kind = MenuItem::Caption;
		cap.label = title;
		items.push_back(cap);
	}
	float width = w;
	for (int i = 0; i < n; ++i) {
		MenuItem it;
		it.label = labels[i];
		it.check = i == current;
		it.id = i;
		items.push_back(it);
		width = std::max(width, TextSize(FontRole::Body, labels[i]).x + S(48.0f));
	}
	int clicked = -1;
	if (BeginMenu(id, items.data(), (int)items.size(), width, &clicked)) EndMenu();
	return clicked;
}

} // namespace Tl

// ============================================================================================ layout

using namespace Tl;

namespace {

constexpr float kTransportH = 44.0f;
constexpr float kSlimTransportH = 50.0f;
constexpr float kHeaderH = 28.0f;
constexpr float kStripH = 30.0f;
constexpr float kFooterH = 24.0f;
constexpr float kTracksW = 336.0f;

// What CS2's demo view shows, as the picker names it (DemoModel::View order).
const char* ViewLabel(DemoModel::View v) {
	switch (v) {
	case DemoModel::View::FirstPerson: return T("First person");
	case DemoModel::View::ThirdPerson: return T("Third person");
	case DemoModel::View::FreeCam: return T("Free camera");
	case DemoModel::View::Path: return T("Camera path");
	default: return T("Follow camera");
	}
}

void Divider(float x, float cy) { DL()->AddLine(ImVec2(x, cy - S(11.0f)), ImVec2(x, cy + S(11.0f)), Wash(0x14), 1.0f); }

ImGuiID MenuId(const char* name) { return ImHashStr(name); }

// The demo's rounds before / after the one at the playhead.
const DemoModel::Round* RoundStep(const DemoModel& d, int tick, int dir) {
	const DemoModel::Round* cur = d.RoundAt(tick);
	const DemoModel::Round* best = nullptr;
	for (const DemoModel::Round& r : d.rounds) {
		if (dir < 0) {
			// Back: the current round's start when well into it, else the round before.
			if (cur && &r == cur && tick > r.startTick + (int)(2.0 * TickRate(d))) return &r;
			if (r.startTick < (cur ? cur->startTick : tick) && (!best || r.startTick > best->startTick)) best = &r;
		} else if (r.startTick > tick && (!best || r.startTick < best->startTick)) best = &r;
	}
	return best;
}

// ---------------------------------------------------------------------------------------- pickers

// The pickers are as wide as the widest label each can show, not the one it shows now, so nothing in
// the bar moves when the round, the player, the view or the speed changes (or a round number gains a
// digit). A player name longer than the cap is shortened with an ellipsis, as user data may be.
float PlayerNameCap(bool slim) { return S(slim ? 150.0f : 190.0f); }

float RoundPickerWidth(const DemoModel& d, const char* current) {
	float w = std::max(StepPickerWidth(current), StepPickerWidth(T("No round")));
	for (const DemoModel::Round& r : d.rounds) w = std::max(w, StepPickerWidth(TF("Round {0}", r.number)));
	return w;
}

float PlayerPickerWidth(const DemoModel& d, bool slim, const char* current) {
	float names = 0.0f;
	for (const std::string& n : d.players) names = std::max(names, TextSize(FontRole::SmallStrong, n.c_str()).x);
	names = std::min(names, PlayerNameCap(slim));
	const float prefix = slim ? 0.0f : TextSize(FontRole::SmallStrong, TF("Player: {0}", "")).x;
	return std::max({ StepPickerWidth(current), StepPickerWidth(T("No player")), std::ceil(prefix + names + S(56.0f)) });
}

float ViewPickerWidth() {
	float w = 0.0f;
	for (DemoModel::View v : { DemoModel::View::FirstPerson, DemoModel::View::ThirdPerson, DemoModel::View::FreeCam,
			DemoModel::View::Path, DemoModel::View::Follow })
		w = std::max(w, MenuButtonWidth(ViewLabel(v)));
	return w;
}

// Round ◀ ▶, Player ◀ ▶, the view and the speed dial (dialW wide), shared by both transports. slim
// drops the words. With dialW 0 it measures the pickers without the dial.
float Pickers(PanelCtx& c, float x, float cy, bool slim, float h, float dialW, bool measureOnly = false) {
	const DemoModel& d = c.m.demo;
	const double ph = PlayheadTick(c);
	const DemoModel::Round* r = d.RoundAt((int)ph);
	// Copied: the round list below fills the text ring.
	char roundLabel[160], playerLabel[256], viewLabel[160], name[160];
	std::snprintf(roundLabel, sizeof(roundLabel), "%s", r ? TF("Round {0}", r->number) : T("No round"));
	const char* shown = Ellipsize(FontRole::SmallStrong, d.spectated.c_str(), PlayerNameCap(slim), name, sizeof(name));
	std::snprintf(playerLabel, sizeof(playerLabel), "%s",
		d.spectated.empty() ? T("No player") : (slim ? shown : TF("Player: {0}", shown)));
	std::snprintf(viewLabel, sizeof(viewLabel), "%s", ViewLabel(d.view));
	const float gap = S(6.0f);
	const float w0 = RoundPickerWidth(d, roundLabel), w1 = PlayerPickerWidth(d, slim, playerLabel);
	const float w2 = std::max(ViewPickerWidth(), MenuButtonWidth(viewLabel));
	const float total = w0 + w1 + w2 + gap * 2.0f + (dialW > 0.0f ? gap + dialW : 0.0f);
	if (measureOnly) return total;
	const float y0 = cy - h * 0.5f, y1 = cy + h * 0.5f;

	const Rect roundRect(x, y0, x + w0, y1);
	const int rs = StepPicker("round", roundRect, roundLabel, d.loaded && !d.rounds.empty());
	// A seek takes a moment to land. A second press before it has counted from the old tick and asked
	// for the same round again, so ◀ ▶ "did nothing". Until the demo reaches the round last asked for
	// (or 3 s pass), the next step counts from that round.
	if (g_roundAim >= 0 && (std::abs(d.tick - g_roundAim) <= 2 || ImGui::GetTime() - g_roundAimAt > 3.0)) g_roundAim = -1;
	if (g_roundAim >= 0) DrawSeekingBar(DL(), roundRect, Acc().base);
	if (rs == -1 || rs == 1) {
		const int from = g_roundAim >= 0 ? g_roundAim : (int)ph;
		if (const DemoModel::Round* to = RoundStep(d, from, rs)) {
			const int target = to->startTick;
			SeekTo(c, target);
			g_roundAim = target;
			g_roundAimAt = ImGui::GetTime();
		}
	} else if (rs == 2) OpenMenuAt(MenuId("tl.rounds"), ImVec2(x, y1 + S(4.0f)));
	{
		static std::vector<std::string> labels;
		static std::vector<std::string> hints;
		static std::vector<MenuItem> items;
		if (ImGui::IsPopupOpen(MenuId("tl.rounds"), ImGuiPopupFlags_None)) {
			labels.clear();
			hints.clear();
			items.clear();
			labels.reserve(d.rounds.size());
			hints.reserve(d.rounds.size());
			items.reserve(d.rounds.size());
			for (size_t i = 0; i < d.rounds.size(); ++i) {
				const DemoModel::Round& rd = d.rounds[i];
				int watchedKills = 0, totalKills = 0;
				for (const DemoModel::Event& e : d.events) {
					if ((e.kind != DemoModel::EventKind::Kill && e.kind != DemoModel::EventKind::Headshot)
						|| e.tick < rd.startTick || e.tick > rd.endTick) continue;
					++totalKills;
					if (d.WatchedRole(e) > 0) ++watchedKills;
				}
				labels.push_back(TF("Round {0}", rd.number));
				if (watchedKills > 0)
					hints.push_back(std::string(TimeText(d, rd.startTick, false)) + "  \xC2\xB7  "
						+ std::to_string(watchedKills) + " " + (watchedKills == 1 ? T("Kill") : T("Kills")));
				else if (totalKills > 0)
					hints.push_back(std::string(TimeText(d, rd.startTick, false)) + "  \xC2\xB7  " + std::to_string(totalKills));
				else
					hints.push_back(TimeText(d, rd.startTick, false));
			}
			for (size_t i = 0; i < d.rounds.size(); ++i) {
				const DemoModel::Round& rd = d.rounds[i];
				MenuItem it;
				it.label = labels[i].c_str();
				it.hint = hints[i].c_str();
				it.check = (r && rd.number == r->number);
				it.id = (int)i;
				if (g_roundAim == rd.startTick) it.color = Acc().base;
				items.push_back(it);
			}
			const float mw = MenuWidth(items, std::max(w0, S(188.0f)));
			int pick = -1;
			if (BeginMenu(MenuId("tl.rounds"), items.data(), (int)items.size(), mw, &pick)) EndMenu();
			if (pick >= 0 && pick < (int)d.rounds.size()) {
				const int target = d.rounds[(size_t)pick].startTick;
				SeekTo(c, target);
				g_roundAim = target;
				g_roundAimAt = ImGui::GetTime();
			}
		}
	}
	x += w0 + gap;

	const int ps = StepPicker("player", Rect(x, y0, x + w1, y1), playerLabel, d.loaded);
	if (ps == -1) c.act.Run("spec_prev");
	else if (ps == 1) c.act.Run("spec_next");
	else if (ps == 2) OpenMenuAt(MenuId("tl.players"), ImVec2(x, y1 + S(4.0f)));
	if (ImGui::IsPopupOpen(MenuId("tl.players"), ImGuiPopupFlags_None)) {
		// Color-code by team (CT blue, T amber), group CT then T, and dim dead players with text hint.
		static std::vector<MenuItem> items;
		items.clear();
		float menuW = w1;
		const auto addTeam = [&](int wantTeam, bool other) {
			bool addedAny = false;
			const size_t n = d.playerList.empty() ? d.players.size() : d.playerList.size();
			for (size_t i = 0; i < n; ++i) {
				const char* name = d.playerList.empty() ? d.players[i].c_str() : d.playerList[i].name.c_str();
				const int team = d.playerList.empty() ? 0 : d.playerList[i].team;
				const bool alive = d.playerList.empty() ? true : d.playerList[i].alive;
				const bool match = other ? (team != 3 && team != 2) : (team == wantTeam);
				if (!match) continue;
				if (!addedAny && !items.empty()) {
					MenuItem sep;
					sep.kind = MenuItem::Sep;
					items.push_back(sep);
				}
				addedAny = true;
				MenuItem it;
				it.label = name;
				it.check = d.spectated == name;
				it.id = (int)i;
				const ImU32 teamCol = team == 3 ? Tone::TeamCt : (team == 2 ? Tone::TeamT : Ink::Body);
				it.color = alive ? teamCol : Fade(teamCol, 0.58f);
				if (!alive) it.hint = T("dead");
				items.push_back(it);
				menuW = std::max(menuW, TextSize(FontRole::Body, name).x + S(alive ? 48.0f : 86.0f));
			}
		};
		addTeam(3, false);
		addTeam(2, false);
		addTeam(0, true);
		int pick = -1;
		if (BeginMenu(MenuId("tl.players"), items.data(), (int)items.size(), menuW, &pick)) EndMenu();
		if (pick >= 0 && pick < (int)(d.playerList.empty() ? d.players.size() : d.playerList.size())) {
			const std::string& chosen = d.playerList.empty() ? d.players[(size_t)pick] : d.playerList[(size_t)pick].name;
			c.act.Run("spec_player \"%s\"", chosen.c_str());
		}
	}
	x += w1 + gap;

	if (MenuButton("view", Rect(x, y0, x + w2, y1), viewLabel, d.loaded)) OpenMenuAt(MenuId("tl.view"), ImVec2(x, y1 + S(4.0f)));
	{
		const char* views[] = { T("First person"), T("Third person"), T("Free camera") };
		const int cur = d.view == DemoModel::View::FirstPerson ? 0 : d.view == DemoModel::View::ThirdPerson ? 1
			: d.view == DemoModel::View::FreeCam ? 2 : -1;
		const int pick = ListMenu(MenuId("tl.view"), views, 3, cur, w2);
		// CS2's own observer modes: in-eye, chase, roaming (MovieMode's SpecModeCommand).
		if (pick >= 0) c.act.Run("spec_mode %d", pick == 0 ? 2 : (pick == 1 ? 3 : 4));
	}
	x += w2 + gap;

	if (dialW > 0.0f) SpeedDial(c, Rect(x, y0, x + dialW, y1));
	return total;
}

// "Timeline ⤢": the slim card's button that opens the full timeline (lit while it is open).
float ExpandWidth() { return std::ceil(TextSize(FontRole::SmallStrong, T("Timeline")).x + S(42.0f)); }

void ExpandButton(PanelCtx& c, const Rect& r) {
	const bool on = c.ui.timelineExpanded;
	if (ToggleButton("expand", r, "", on)) { c.ui.timelineExpanded = !on; c.ui.Touch(); }
	const float tw = TextSize(FontRole::SmallStrong, T("Timeline")).x;
	const float x = r.min.x + (r.W() - tw - S(18.0f)) * 0.5f;
	TextIn(DL(), FontRole::SmallStrong, Rect(x, r.min.y, x + tw, r.max.y), on ? Acc().base : Ink::Body, T("Timeline"), 0.0f);
	DrawIcon(DL(), Icon::Expand, ImVec2(x + tw + S(11.0f), r.Center().y), S(13.0f), on ? Acc().base : Ink::Soft, 2.2f);
}

// ---------------------------------------------------------------------------------------- transport

// Snap > Custom: a small field for any step of ticks.
int g_snapFrames = 0;
void SnapCustom(PanelCtx& c, ImVec2 at) {
	const int now = std::atoi(c.m.timeline.snap.c_str());
	std::string typed;
	if (!FieldPopup(MenuId("tl.snapcustom"), at, T("TIME SNAP (TICKS)"), Fmt("%d", now > 0 ? now : 32), true, g_snapFrames, typed)) return;
	const int n = std::atoi(typed.c_str());
	if (n > 0) c.act.Run("mirv_filmmaker settings ui editor.graph.snap %d", std::min(n, 100000));
}

// Clock click-to-jump: accepts raw tick (e.g. "43200") or m:ss[.hh] time (e.g. "2:15.5").
void ClockJumpPopup(PanelCtx& c, ImVec2 at) {
	std::string typed;
	if (!FieldPopup(MenuId("tl.jumptick"), at, T("Tick / Time"),
			Fmt("%d", (int)std::lround(PlayheadTick(c))), false, g_jumpFrames, typed)) return;
	double tick = 0.0;
	if (ParseTickOrTime(c.m.demo, typed, tick)) SeekTo(c, tick);
}

void DockTransport(PanelCtx& c, const Rect& r, View& v, TimelineMode mode) {
	const DemoModel& d = c.m.demo;
	const TimelineModel& tl = c.m.timeline;
	const float cy = r.Center().y;
	const float bh = S(28.0f);
	const float y0 = cy - bh * 0.5f, y1 = cy + bh * 0.5f;
	const float gap = S(8.0f);
	const double ph = PlayheadTick(c);
	const double longest = std::max({ (double)d.lastTick, ph, d.lastTick > 0 ? 0.0 : 99999.0 });
	const bool seeking = tl.seekInFlight || g_roundAim >= 0;
	const bool snapOn = !(tl.snap == "off" || tl.snap.empty() || tl.snap == "0");

	// Measure right cluster variants: full tools vs Priority+ "More" overflow so Pickers + SpeedDial
	// never silently disappear on narrow Studio (720p / 150% scale) or Viewfinder Expanded (900px) cards.
	const char* views[] = { T("Keyframes"), T("Graph") };
	const char* snapLabel = !snapOn ? T("Snap")
		: (tl.snap == "auto" ? T("Snap \xC2\xB7 Auto") : TF("Snap \xC2\xB7 {0}", tl.snap.c_str()));
	const float segW = std::max(S(168.0f), TextSize(FontRole::SmallStrong, views[0]).x + TextSize(FontRole::SmallStrong, views[1]).x + S(44.0f));
	const float snapW = ButtonWidth(snapLabel), cacheW = ButtonWidth(T("Cache")), cueW = ButtonWidth(T("+ Cue")), fitW = ButtonWidth(T("Fit"));
	const float loopW = ButtonWidth(T("Loop"));
	const float moreW = MenuButtonWidth(T("More"));
	const float expW = mode == TimelineMode::Expanded ? ExpandWidth() + S(6.0f) : 0.0f;
	const float rightFullW = segW + snapW + cacheW + loopW + cueW + fitW + S(6.0f) * 4.0f + S(12.0f) + expW;
	const float rightCompactW = segW + moreW + fitW + S(6.0f) + S(12.0f) + expW;

	const float ib = S(28.0f);
	const float playW = S(34.0f);
	const float stepGap = S(3.0f);
	const float playMoat = S(8.0f);
	const float fullTransportW = (ib + stepGap) * 6.0f - stepGap * 2.0f + playW + playMoat * 2.0f;
	const float clockW = TextSize(FontRole::Clock, TimeText(d, longest, true)).x;
	const float restW = TextSize(FontRole::NumSmall,
		Fmt("/ %s \xC2\xB7 %s", TimeText(d, d.lastTick, false), TF("tick {0}", (int)std::lround(longest)))).x;
	const float dialMin = SpeedDialMinWidth(), dialMax = std::max(dialMin, S(220.0f));
	const float pickersFullOtherW = Pickers(c, 0.0f, cy, false, bh, 0.0f, true);
	const float pickersSlimOtherW = Pickers(c, 0.0f, cy, true, bh, 0.0f, true);
	const float rowInnerW = r.W() - S(24.0f);

	// Progressive Priority+ tiers: fold secondary tools first, then slim pickers & readout, then steps.
	const float needFull = fullTransportW + S(14.0f) + clockW + S(6.0f) + restW + S(20.0f)
		+ pickersFullOtherW + S(6.0f) + dialMin + gap + rightFullW;
	const bool compactTools = needFull > rowInnerW;
	const float rightUsedW = compactTools ? rightCompactW : rightFullW;
	const float rightX = r.max.x - S(12.0f) - rightUsedW;

	// ---- Right cluster: Mode switch (Keyframes | Graph), Tools (inline or More ▾), Fit, Expand
	float x = r.max.x - S(12.0f);
	if (mode == TimelineMode::Expanded) {
		x -= ExpandWidth();
		ExpandButton(c, Rect(x, y0, x + ExpandWidth(), y1));
		x -= S(6.0f);
	}
	x -= fitW;
	if (Button("fit", Rect(x, y0, x + fitW, y1), T("Fit"), ButtonKind::Quiet)) Fit(c, v);
	Tooltip(T("Fit the selected keys, else the selected layer or row; press again for every key"));

	float snapX = x, loopX = x;
	const ImVec2 moreAt(x - S(6.0f) - moreW, y1 + S(4.0f));
	if (compactTools) {
		x -= S(6.0f) + moreW;
		const Rect moreR(x, y0, x + moreW, y1);
		if (MenuButton("moretools", moreR, T("More"), true)) OpenMenuAt(MenuId("tl.moretools"), ImVec2(x, y1 + S(4.0f)));
		if (tl.loopOn || tl.scrubCache || snapOn) {
			const ImU32 dotCol = tl.loopOn ? kLoopGreen : (tl.scrubCacheHit ? Ink::Ok : Acc().base);
			DL()->AddCircleFilled(ImVec2(moreR.max.x - S(6.0f), moreR.min.y + S(6.0f)), S(2.5f), dotCol);
		}
		snapX = loopX = x;
		if (ImGui::IsPopupOpen(MenuId("tl.moretools"), ImGuiPopupFlags_None)) {
			MenuItem items[4];
			items[0] = Row(snapLabel, 0, nullptr, true);
			items[0].check = snapOn;
			items[1] = Row(T("Cache"), 1, nullptr, true);
			items[1].check = tl.scrubCache;
			items[2] = Row(T("Loop"), 2, nullptr, true);
			items[2].check = tl.loopOn;
			items[3] = Row(T("+ Cue"), 3, "M", d.loaded);
			int pick = -1;
			const std::vector<MenuItem> moreItems(items, items + 4);
			if (BeginMenu(MenuId("tl.moretools"), moreItems.data(), (int)moreItems.size(), MenuWidth(moreItems, S(176.0f)), &pick)) EndMenu();
			if (pick == 0) OpenMenuAt(MenuId("tl.snap"), moreAt);
			else if (pick == 1) c.act.Run("mirv_filmmaker scrub cache %s", tl.scrubCache ? "off" : "on");
			else if (pick == 2) OpenMenuAt(MenuId("tl.loop"), moreAt);
			else if (pick == 3) AddCue(c, (int)std::lround(ph));
		}
	} else {
		x -= S(6.0f) + cueW;
		if (Button("cue", Rect(x, y0, x + cueW, y1), T("+ Cue"), ButtonKind::Quiet, d.loaded))
			AddCue(c, (int)std::lround(ph));
		Tooltip(T("Puts a marker on the ruler at the playhead so you can find this moment again. Click a marker to jump to it; right-click it to remove it"));
		// The playback loop: 1-click toggle when a region is ready; right-click (or left-click when no
		// region is set yet) opens the loop menu.
		x -= S(6.0f) + loopW;
		loopX = x;
		const Rect loopR(x, y0, x + loopW, y1);
		bool lh = false, lhd = false;
		ImGuiID lid = 0;
		const bool lpress = Hit("loop", loopR, &lh, &lhd, &lid);
		const Surface& s = Surf();
		const float lrad = S(s.controlRadius);
		if (lh) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		ImU32 lfill = tl.loopOn ? Fade(kLoopGreen, 0.18f) : (lh ? s.controlHover : 0);
		if (lhd) lfill = Mix(lfill ? lfill : s.control, Ink::OnFill, 0.14f);
		if (lfill) DL()->AddRectFilled(loopR.min, loopR.max, lfill, lrad);
		DL()->AddRect(loopR.min, loopR.max, tl.loopOn ? Fade(kLoopGreen, 0.72f) : s.controlLine, lrad, 0, 1.0f);
		TextIn(DL(), FontRole::SmallStrong, loopR, tl.loopOn ? Ink::Strong : Ink::Body, T("Loop"), 0.5f);
		if (tl.loopReady)
			DL()->AddCircleFilled(ImVec2(loopR.min.x + S(6.0f), loopR.Center().y), S(2.5f),
				tl.loopOn ? kLoopGreen : Fade(kLoopGreen, 0.45f));
		if (lh) Tooltip(tl.loopReady ? TF("Plays ticks {0} to {1} over and over", tl.loopIn, tl.loopOut)
			: T("Plays one stretch of the demo over and over. Set where it starts and ends here"));
		if (lpress) {
			const int b = PressedButton();
			if (b == 1 || !tl.loopReady) OpenMenuAt(MenuId("tl.loop"), ImVec2(loopX, y1 + S(4.0f)));
			else if (b == 0) c.act.Run("mirv_filmmaker loop %s quiet", tl.loopOn ? "off" : "on");
		}
		x -= S(6.0f) + cacheW;
		const Rect cacheR(x, y0, x + cacheW, y1);
		if (ToggleButton("cache", cacheR, T("Cache"), tl.scrubCache,
				T("Keep every frame you play, so scrubbing back over it is instant")))
			c.act.Run("mirv_filmmaker scrub cache %s", tl.scrubCache ? "off" : "on");
		if (tl.scrubCacheHit)
			DL()->AddCircleFilled(ImVec2(cacheR.max.x - S(6.0f), cacheR.min.y + S(6.0f)), S(2.5f), Ink::Ok);
		x -= S(6.0f) + snapW;
		snapX = x;
		if (ToggleButton("snap", Rect(x, y0, x + snapW, y1), snapLabel, snapOn,
				T("Snaps the playhead and keys to a step of ticks")))
			OpenMenuAt(MenuId("tl.snap"), ImVec2(snapX, y1 + S(4.0f)));
	}
	// Popups remain live in both inline and More-overflow modes.
	{
		const char* labels[] = { tl.loopOn ? T("Stop looping") : T("Loop playback"), T("Loop the render range"),
			T("Start the loop here"), T("End the loop here"), T("Clear the loop") };
		const int pick = ListMenu(MenuId("tl.loop"), labels, 5, tl.loopOn ? 0 : -1, S(220.0f), T("PLAYBACK LOOP"));
		const int at = (int)std::lround(ph);
		if (pick == 0) {
			if (!tl.loopOn && !tl.loopReady) c.act.Run("mirv_filmmaker loop fromrender");
			c.act.Run("mirv_filmmaker loop %s quiet", tl.loopOn ? "off" : "on");
		}
		if (pick == 1) {
			c.act.Run("mirv_filmmaker loop fromrender");
			c.act.Run("mirv_filmmaker loop on quiet");
		}
		if (pick == 2) c.act.Run("mirv_filmmaker loop in %d quiet", at);
		if (pick == 3) c.act.Run("mirv_filmmaker loop out %d quiet", at);
		if (pick == 4) c.act.Run("mirv_filmmaker loop clear quiet");
	}
	{
		static const char* const values[] = { "auto", "1", "10", "100", "1000", "off" };
		const char* labels[] = { T("Auto"), "1", "10", "100", "1000", T("Off"), T("Custom") };
		int cur = 6;
		for (int i = 0; i < 6; ++i)
			if (tl.snap == values[i] || (i == 5 && (tl.snap.empty() || tl.snap == "0"))) cur = i;
		const int pick = ListMenu(MenuId("tl.snap"), labels, 7, cur, S(168.0f), T("TIME SNAP (TICKS)"));
		if (pick >= 0 && pick < 6) c.act.Run("mirv_filmmaker settings ui editor.graph.snap %s", values[pick]);
		if (pick == 6) { g_snapFrames = 0; OpenMenuAt(MenuId("tl.snapcustom"), ImVec2(snapX, y1 + S(4.0f))); }
		SnapCustom(c, ImVec2(snapX, y1 + S(4.0f)));
	}
	x -= S(12.0f) + segW;
	int view = tl.view == TimelineModel::View::Graph ? 1 : 0;
	const char* viewTips[] = { T("Shows each layer's keys as marks along time"),
		T("Shows how each value changes between keys as curves you can shape") };
	if (Segmented("view", Rect(x, y0, x + segW, y1), views, 2, view, true, viewTips))
		c.act.Run("mirv_filmmaker settings ui editor.timeline.view %s", view ? "graph" : "keys");
	const float actualRightX = x;

	// ---- Left cluster: Playback core with Play CTA moat, then Clock (click to jump) + Pickers + SpeedDial
	x = r.min.x + S(12.0f);
	// Decide transport step density & slim pickers so Pickers + SpeedDial stay visible even on 900px cards.
	const float minPickersAndDial = pickersSlimOtherW + S(6.0f) + dialMin;
	const float baseAfterTransport = S(14.0f) + clockW + S(20.0f) + minPickersAndDial + gap;
	const bool tickSteps = x + fullTransportW + baseAfterTransport <= actualRightX;
	const float twoStepW = (ib + stepGap) * 2.0f;
	const bool secondSteps = tickSteps || (x + fullTransportW - twoStepW + baseAfterTransport <= actualRightX)
		|| (x + fullTransportW - twoStepW + S(14.0f) + clockW + gap <= actualRightX);
	const bool hasKeys = HasAnyKey(c);

	if (IconButton("prevkey", Rect(x, y0, x + ib, y1), Icon::SkipBack, ButtonKind::Quiet, d.loaded && hasKeys,
			T("Previous keyframe on the selected layer")))
		JumpKey(c, -1);
	x += ib + stepGap;
	if (secondSteps) {
		if (Button("back", Rect(x, y0, x + ib, y1), "\xE2\x88\x92" "5", ButtonKind::Quiet, d.loaded)) {
			if (ImGui::GetIO().KeyShift) SeekTo(c, std::max((double)d.firstTick, ph - TickRate(d)));
			else c.act.Run("mirv_filmmaker skip back");
		}
		Tooltip(T("Back 5 seconds"));
		x += ib + stepGap;
	}
	// One tick at a time (hold to repeat, Shift+click steps 10 ticks).
	const int stepFrom = (int)std::lround(ph);
	const int tickDelta = ImGui::GetIO().KeyShift ? 10 : 1;
	if (tickSteps) {
		if (StepRepeatButton("back1", Rect(x, y0, x + ib, y1), "\xE2\x88\x92" "1", d.loaded, T("Back 1 tick")))
			c.act.Run("mirv_filmmaker camtl scrub %d", std::max(0, stepFrom - tickDelta));
		x += ib + stepGap;
	}
	x += playMoat - stepGap;
	const bool playing = c.m.path.playing || !d.paused;
	if (IconButton("play", Rect(x, y0, x + playW, y1), playing ? Icon::Pause : Icon::Play, ButtonKind::Primary, d.loaded,
			TF("Play / pause ({0})", "SPACE")))
		TogglePlay(c);
	x += playW + playMoat;
	if (tickSteps) {
		if (StepRepeatButton("fwd1", Rect(x, y0, x + ib, y1), "+1", d.loaded, T("Forward 1 tick"))) {
			const int nextTick = d.lastTick > 0 ? std::min(d.lastTick, stepFrom + tickDelta) : stepFrom + tickDelta;
			c.act.Run("mirv_filmmaker camtl scrub %d", nextTick);
		}
		x += ib + stepGap;
	}
	if (secondSteps) {
		if (Button("fwd", Rect(x, y0, x + ib, y1), "+5", ButtonKind::Quiet, d.loaded)) {
			if (ImGui::GetIO().KeyShift) {
				const double tgt = ph + TickRate(d);
				SeekTo(c, d.lastTick > 0 ? std::min((double)d.lastTick, tgt) : tgt);
			} else c.act.Run("mirv_filmmaker skip forward");
		}
		Tooltip(T("Forward 5 seconds"));
		x += ib + stepGap;
	}
	if (IconButton("nextkey", Rect(x, y0, x + ib, y1), Icon::SkipForward, ButtonKind::Quiet, d.loaded && hasKeys,
			T("Next keyframe on the selected layer")))
		JumpKey(c, 1);
	x += ib + S(14.0f);

	// The clock (clickable to jump to an exact tick or timestamp) + total/tick readout.
	const bool slimPickers = x + clockW + S(20.0f) + pickersFullOtherW + S(6.0f) + dialMin + gap > actualRightX;
	const float otherW = slimPickers ? pickersSlimOtherW : pickersFullOtherW;
	const float lead = x + clockW + S(6.0f) + S(18.0f);
	const bool showRest = lead + restW + otherW + S(6.0f) + dialMin + gap <= actualRightX;
	const float dialW = std::floor(std::clamp(actualRightX - gap - lead - (showRest ? restW : 0.0f) - otherW - S(6.0f), dialMin, dialMax));
	const float pickersW = otherW + S(6.0f) + dialW;

	const Rect clockHit(x - S(4.0f), y0, x + clockW + (showRest ? S(6.0f) + restW : 0.0f) + S(4.0f), y1);
	bool chov = false, cheld = false;
	const bool cpress = Press("clockjump", clockHit, &chov, &cheld, d.loaded);
	if (d.loaded && chov) {
		ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		DL()->AddRectFilled(clockHit.min, clockHit.max, Surf().controlHover, S(Surf().controlRadius));
		Tooltip(T("Tick / Time"));
	}
	if (cpress) { g_jumpFrames = 0; OpenMenuAt(MenuId("tl.jumptick"), ImVec2(clockHit.min.x, y1 + S(4.0f))); }
	ClockJumpPopup(c, ImVec2(clockHit.min.x, y1 + S(4.0f)));

	ImU32 clockCol = d.loaded ? Acc().base : Ink::Faint;
	if (seeking && d.loaded) {
		const float pulse = CurrentScope().reducedMotion ? 0.65f : 0.5f + 0.5f * std::sin((float)ImGui::GetTime() * 6.0f);
		clockCol = Mix(Acc().base, Ink::Warn, pulse);
	}
	TextIn(DL(), FontRole::Clock, Rect(x, r.min.y, x + clockW, r.max.y), clockCol, TimeText(d, ph, true), 1.0f);
	x += clockW + S(6.0f);
	if (showRest) {
		const char* rest = Fmt("/ %s \xC2\xB7 %s", TimeText(d, d.lastTick, false), TF("tick {0}", (int)std::lround(ph)));
		TextIn(DL(), FontRole::NumSmall, Rect(x, r.min.y + S(2.0f), x + restW, r.max.y), Ink::Muted, rest, 0.0f);
		x += restW;
	}
	if (seeking && d.loaded) DrawSeekingBar(DL(), clockHit, Ink::Warn);
	else if (tl.scrubCacheHit && compactTools)
		DL()->AddCircleFilled(ImVec2(clockHit.max.x - S(3.0f), clockHit.min.y + S(5.0f)), S(2.5f), Ink::Ok);
	x += S(9.0f);
	Divider(x, cy);
	x += S(9.0f);
	if (x + pickersW <= actualRightX + S(2.0f)) Pickers(c, x, cy, slimPickers, bh, dialW);
	(void)rightX;
}

void SlimTransport(PanelCtx& c, const Rect& r) {
	const DemoModel& d = c.m.demo;
	const TimelineModel& tl = c.m.timeline;
	const float cy = r.Center().y;
	const float bh = S(28.0f);
	const float y0 = cy - bh * 0.5f, y1 = cy + bh * 0.5f;
	float x = r.min.x;

	// The round Gold primary play button (respects disabled & pressed states; DrawIcon centers Play).
	{
		const float pd = S(36.0f);
		const Rect pr(x, cy - pd * 0.5f, x + pd, cy + pd * 0.5f);
		bool hov, held;
		const bool pressed = Press("play", pr, &hov, &held, d.loaded);
		const bool playing = c.m.path.playing || !d.paused;
		const Accent& pa = PrimaryAccent();
		if (d.loaded && hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		ImU32 fill = d.loaded ? pa.base : Fade(pa.base, 0.32f);
		if (d.loaded && held) fill = AccentPressed(pa);
		else if (d.loaded && hov) fill = AccentHover(pa);
		DL()->AddCircleFilled(pr.Center(), pd * 0.5f, fill);
		DrawIcon(DL(), playing ? Icon::Pause : Icon::Play, pr.Center(), S(16.0f), d.loaded ? pa.ink : Fade(pa.ink, 0.45f));
		Tooltip(TF("Play / pause ({0})", "SPACE"));
		if (pressed) TogglePlay(c);
		x += pd + S(10.0f);
	}
	const double ph = PlayheadTick(c);
	const double longest = std::max({ (double)d.lastTick, ph, d.lastTick > 0 ? 0.0 : 99999.0 });
	const float ew = ExpandWidth();
	const float limit = r.max.x - ew - S(12.0f);
	const float otherW = Pickers(c, 0.0f, cy, true, bh, 0.0f, true);
	const float dialMin = SpeedDialMinWidth(), dialMax = std::max(dialMin, S(200.0f));
	const char* back = "\xE2\x88\x92" "5 s";
	const char* fwd = "+5 s";
	const float bw = ButtonWidth(back), fw = ButtonWidth(fwd);
	const float tickW = S(26.0f);
	const float clockW = TextSize(FontRole::Clock, TimeText(d, longest, true)).x;
	const char* total = Fmt("/ %s", TimeText(d, d.lastTick, false));
	const float tw = TextSize(FontRole::NumSmall, total).x;

	const float baseSpan = bw + fw + S(6.0f) + S(12.0f) + clockW + S(6.0f) + tw + S(24.0f) + otherW + S(6.0f) + dialMin;
	const bool showTickSteps = x + baseSpan + (tickW + S(4.0f)) * 2.0f <= limit;

	if (Button("back", Rect(x, y0, x + bw, y1), back, ButtonKind::Plain, d.loaded)) c.act.Run("mirv_filmmaker skip back");
	x += bw + S(4.0f);
	const int stepFrom = (int)std::lround(ph);
	const int tickDelta = ImGui::GetIO().KeyShift ? 10 : 1;
	if (showTickSteps) {
		if (StepRepeatButton("back1", Rect(x, y0, x + tickW, y1), "\xE2\x88\x92" "1", d.loaded, T("Back 1 tick")))
			c.act.Run("mirv_filmmaker camtl scrub %d", std::max(0, stepFrom - tickDelta));
		x += tickW + S(4.0f);
		if (StepRepeatButton("fwd1", Rect(x, y0, x + tickW, y1), "+1", d.loaded, T("Forward 1 tick"))) {
			const int nextTick = d.lastTick > 0 ? std::min(d.lastTick, stepFrom + tickDelta) : stepFrom + tickDelta;
			c.act.Run("mirv_filmmaker camtl scrub %d", nextTick);
		}
		x += tickW + S(4.0f);
	}
	if (Button("fwd", Rect(x, y0, x + fw, y1), fwd, ButtonKind::Plain, d.loaded)) c.act.Run("mirv_filmmaker skip forward");
	x += fw + S(10.0f);

	// Clickable tabular clock (jump to exact tick/time) + seeking pulse bar.
	const bool seeking = tl.seekInFlight || g_roundAim >= 0;
	const Rect clockHit(x - S(4.0f), y0, x + clockW + S(6.0f) + tw + S(4.0f), y1);
	bool chov = false, cheld = false;
	const bool cpress = Press("slimclock", clockHit, &chov, &cheld, d.loaded);
	if (d.loaded && chov) {
		ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		DL()->AddRectFilled(clockHit.min, clockHit.max, Surf().controlHover, S(Surf().controlRadius));
		Tooltip(T("Tick / Time"));
	}
	if (cpress) { g_jumpFrames = 0; OpenMenuAt(MenuId("tl.jumptick"), ImVec2(clockHit.min.x, y1 + S(4.0f))); }
	ClockJumpPopup(c, ImVec2(clockHit.min.x, y1 + S(4.0f)));

	TextIn(DL(), FontRole::Clock, Rect(x, r.min.y, x + clockW, r.max.y), seeking ? Ink::Warn : Ink::Strong, TimeText(d, ph, true), 1.0f);
	x += clockW + S(6.0f);
	TextIn(DL(), FontRole::NumSmall, Rect(x, r.min.y + S(2.0f), x + tw, r.max.y), Ink::Muted, total, 0.0f);
	if (seeking && d.loaded) DrawSeekingBar(DL(), clockHit, Ink::Warn);
	x += tw + S(10.0f);
	Divider(x, cy);
	x += S(10.0f);

	const float dialW = std::floor(std::clamp(limit - x - otherW - S(6.0f), dialMin, dialMax));
	if (x + otherW + S(6.0f) + dialW <= limit + S(2.0f)) Pickers(c, x, cy, true, bh, dialW);
	ExpandButton(c, Rect(r.max.x - ew, y0, r.max.x, y1));
}

// ---------------------------------------------------------------------------------------- tracks column

std::vector<SceneRow> g_sceneRows;
View g_view; // the docked timeline's window this frame, for the shortcuts

int KillsInRound(const DemoModel& d, const DemoModel::Round* r) {
	if (!r) return 0;
	int n = 0;
	for (const DemoModel::Event& e : d.events)
		if ((e.kind == DemoModel::EventKind::Kill || e.kind == DemoModel::EventKind::Headshot) && e.tick >= r->startTick && e.tick <= r->endTick) ++n;
	return n;
}

int WatchedKillsInRound(const DemoModel& d, const DemoModel::Round* r) {
	if (!r || d.spectated.empty()) return 0;
	int n = 0;
	for (const DemoModel::Event& e : d.events)
		if (d.WatchedRole(e) > 0 && e.tick >= r->startTick && e.tick <= r->endTick) ++n;
	return n;
}

void TrackColumn(PanelCtx& c, const Rect& col, const Rows& rows, bool graph) {
	const DemoModel& d = c.m.demo;
	const CameraPathModel& p = c.m.path;
	const TimelineModel& tl = c.m.timeline;
	const Surface& s = Surf();
	const float pad = S(12.0f);
	const int graphRow = GraphRow(c);
	const bool anyKill = d.loaded && HasAnyKill(d);
	ImDrawList* dl = DL();
	// The clip holds for the pointer too: a row scrolled half out never takes a press meant for the ruler.
	ImGui::PushClipRect(ImVec2(col.min.x, rows.clipY0), ImVec2(col.max.x, rows.clipY1), true);
	for (int i = 0; i < rows.count; ++i) {
		if (!rows.Shown(i)) continue;
		const Rect row(col.min.x, rows.Y(i), col.max.x, rows.Y(i) + rows.h);
		if (row.max.y <= rows.clipY0 || row.min.y >= rows.clipY1) continue;
		if (i == kRowStrength || i == kRowSpeed || i >= kRowFixed) {
			const bool rowHov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
				&& row.Contains(ImGui::GetIO().MousePos);
			if (rowHov) g_hoveredRow = i;
			if (rowHov || i == g_prevHoveredRow) dl->AddRectFilled(row.min, row.max, Wash(0x08));
			dl->AddLine(ImVec2(row.min.x, row.max.y - 0.5f), ImVec2(row.max.x, row.max.y - 0.5f), s.lineFaint, 1.0f);
			if (const SceneRow* sr = rows.Scene(i)) {
				// By name, so a drag in a row survives another row coming or going.
				ImGui::PushID(RowId(c.m.sceneKeys, *sr).c_str());
				SceneRowColumn(c, row, *sr);
				ImGui::PopID();
			} else if (i < kRowFixed) {
				ImGui::PushID(i);
				ShakeRowColumn(c, row, i == kRowSpeed);
				ImGui::PopID();
			}
			continue;
		}
		const bool camRow = i >= kRowPath && i <= kRowFov;
		if (graph && camRow && i == graphRow) dl->AddRectFilled(row.min, row.max, Acc().tint);
		dl->AddLine(ImVec2(row.min.x, row.max.y - 0.5f), ImVec2(row.max.x, row.max.y - 0.5f), s.lineFaint, 1.0f);
		const float lx = row.min.x + (i == kRowKills ? pad : i >= kRowPos && i <= kRowFov ? S(44.0f) : S(30.0f));
		const Rect vr(row.min.x, row.min.y, row.max.x - pad, row.max.y);
		// The row's own button (Auto, + Track, or Kill ◀ ▶) goes in before the row, so it takes the hover.
		const char* btnLabel = i == kRowPath ? T("Auto") : (i == kRowScene ? T("+ Track") : nullptr);
		Rect btn;
		bool btnHov = false, btnPressed = false;
		ImGui::PushID(i);
		float right = vr.max.x; // the name ends here
		if (i == kRowKills) {
			// Compact Prev / Next kill jump buttons on the Kills row (1-click highlight stepping).
			const float kw = S(20.0f);
			const Rect nextR(right - kw, row.min.y + S(3.0f), right, row.max.y - S(3.0f));
			const Rect prevR(nextR.min.x - S(2.0f) - kw, row.min.y + S(3.0f), nextR.min.x - S(2.0f), row.max.y - S(3.0f));
			bool phv = false, phd = false, nhv = false, nhd = false;
			const bool pClick = Press("prevkill", prevR, &phv, &phd, anyKill);
			if (phv) Tooltip(T("Previous"));
			const bool nClick = Press("nextkill", nextR, &nhv, &nhd, anyKill);
			if (nhv) Tooltip(T("Next"));
			if (anyKill && (phv || nhv)) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			if (phv && anyKill) dl->AddRectFilled(prevR.min, prevR.max, s.controlHover, S(3.0f));
			if (nhv && anyKill) dl->AddRectFilled(nextR.min, nextR.max, s.controlHover, S(3.0f));
			DrawIcon(dl, Icon::ChevronLeft, prevR.Center(), S(12.0f), anyKill ? (phv ? Ink::Strong : Ink::Soft) : Fade(Ink::Faint, 0.4f), 2.0f);
			DrawIcon(dl, Icon::ChevronRight, nextR.Center(), S(12.0f), anyKill ? (nhv ? Ink::Strong : Ink::Soft) : Fade(Ink::Faint, 0.4f), 2.0f);
			if (pClick) JumpKill(c, -1);
			if (nClick) JumpKill(c, 1);
			right = prevR.min.x - S(6.0f);
		}
		if (i == kRowPath) right = CameraNav(c, row) - S(4.0f);
		if (i == kRowShake) right = ShakeNav(c, row) - S(8.0f);
		if (i >= kRowPos && i <= kRowFov) right = CameraRowColumn(c, row, i) - S(6.0f);
		if (btnLabel) {
			const float aw = TextSize(FontRole::BodyStrong, btnLabel).x + S(12.0f);
			btn = Rect(right - aw, row.min.y + S(4.0f), right + S(6.0f), row.max.y - S(4.0f));
			right = btn.min.x - S(6.0f);
			bool bh;
			ImGuiID bid;
			btnPressed = Hit("btn", btn, &btnHov, &bh, &bid) && PressedButton() == 0;
		}
		bool hov = false, held = false;
		ImGuiID iid;
		// Camera path, Camera shake and Scene keys fold to one row with a >=24px hit target at their left.
		bool* open = FoldOf(c, i);
		const Rect fold(row.min.x + S(4.0f), row.min.y, row.min.x + S(28.0f), row.max.y);
		if (open) {
			bool foldHov, foldHeld;
			ImGuiID fid;
			if (Hit("fold", fold, &foldHov, &foldHeld, &fid) && PressedButton() == 0) { *open = !*open; c.ui.Touch(); }
			if (foldHov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			DrawIcon(dl, *open ? Icon::ChevronDown : Icon::ChevronRight, fold.Center(), S(12.0f), foldHov ? Ink::Strong : Ink::Soft, 2.2f);
		}
		const bool anyPress = Hit("row", row, &hov, &held, &iid);
		const bool pressed = anyPress && PressedButton() == 0;
		if (anyPress && PressedButton() == 1) OpenRowMenu(i, (int)std::lround(PlayheadTick(c)), ImGui::GetIO().MousePos);
		ImGui::PopID();
		if (hov) g_hoveredRow = i;
		if (hov || i == g_prevHoveredRow) dl->AddRectFilled(row.min, row.max, Wash(0x08));
		const char* name = "";
		const char* value = nullptr;
		ImU32 nameInk = Ink::Soft, valueInk = Ink::Strong;
		switch (i) {
		case kRowKills: {
			const DemoModel::Round* r = d.RoundAt((int)PlayheadTick(c));
			name = r ? TF("Kills \xC2\xB7 round {0}", r->number) : T("Kills");
			const int totalK = KillsInRound(d, r);
			const int watchedK = WatchedKillsInRound(d, r);
			value = watchedK > 0 ? Fmt("%d/%d", watchedK, totalK) : Fmt("%d", totalK);
			valueInk = watchedK > 0 ? Ink::Ok : Ink::Muted;
			dl->AddCircle(ImVec2(row.min.x + pad + S(4.5f), row.Center().y), S(4.5f), watchedK > 0 ? Ink::Ok : Ink::Muted, 16, S(1.5f));
			break;
		}
		case kRowPath: {
			name = T("Camera path");
			nameInk = Ink::Strong;
			const float sq = S(9.0f);
			const ImVec2 cc(lx + sq * 0.5f, row.Center().y);
			dl->AddRectFilled(ImVec2(cc.x - sq * 0.5f, cc.y - sq * 0.5f), ImVec2(cc.x + sq * 0.5f, cc.y + sq * 0.5f), Acc().base, S(2.0f));
			const float nx = lx + sq + S(8.0f);
			const float nw = TextSize(FontRole::BodyBold, name).x;
			char nameBuf[128];
			const char* shownName = Ellipsize(FontRole::BodyBold, name, std::max(0.0f, right - nx), nameBuf, sizeof(nameBuf));
			TextIn(dl, FontRole::BodyBold, Rect(nx, row.min.y, right, row.max.y), nameInk, shownName, 0.0f);
			// The count gives way when a long name leaves it no room.
			const char* count = TN((int)p.keys.size(), "{0} key", "{0} keys");
			if (nx + nw + S(6.0f) + TextSize(FontRole::Body, count).x <= right)
				TextIn(dl, FontRole::Body, Rect(nx + nw + S(6.0f), row.min.y, right, row.max.y), Ink::Muted, count, 0.0f);
			// AUTO: while the timeline plays, the view follows the camera path inside its keys.
			if (btnHov) {
				ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
				dl->AddRectFilled(btn.min, btn.max, s.controlHover, S(4.0f));
			}
			TextIn(dl, FontRole::BodyStrong, Rect(btn.min.x, btn.min.y, btn.max.x - S(6.0f), btn.max.y),
				tl.autoPath ? Acc().base : (btnHov ? Ink::Body : Ink::Muted), btnLabel, 1.0f);
			if (btnPressed) c.act.Run("mirv_filmmaker camtl autopath toggle");
			name = nullptr;
			break;
		}
		case kRowPos:
			name = T("Position");
			break;
		case kRowRot:
			name = T("Rotation");
			break;
		case kRowFov:
			name = T("Field of view");
			break;
		case kRowShake:
			name = T("Camera shake");
			nameInk = Ink::Strong;
			break;
		case kRowScene: {
			name = T("Scene keys");
			nameInk = Ink::Strong;
			if (btnHov) {
				ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
				dl->AddRectFilled(btn.min, btn.max, s.controlHover, S(4.0f));
			}
			TextIn(dl, FontRole::BodyStrong, Rect(btn.min.x, btn.min.y, btn.max.x - S(6.0f), btn.max.y),
				btnHov ? Ink::Strong : Ink::Muted, btnLabel, 1.0f);
			if (btnPressed) OpenTrackMenu(ImVec2(btn.min.x, btn.max.y + S(2.0f)));
			break;
		}
		default: break;
		}
		if (name) {
			const float nx = i == kRowKills ? lx + S(15.0f) : lx;
			const float vw = value ? TextSize(FontRole::Num, value).x + S(12.0f) : 0.0f;
			const float chevronW = i == kRowKills ? S(14.0f) : 0.0f;
			const float avail = std::max(0.0f, right - vw - nx - chevronW);
			char nameBuf[160];
			const char* shown = Ellipsize(FontRole::Body, name, avail, nameBuf, sizeof(nameBuf));
			TextIn(dl, FontRole::Body, Rect(nx, row.min.y, nx + avail, row.max.y), nameInk, shown, 0.0f);
			if (i == kRowKills) {
				const float sw = std::min(avail, TextSize(FontRole::Body, shown).x);
				DrawIcon(dl, Icon::ChevronDown, ImVec2(nx + sw + S(8.0f), row.Center().y), S(10.0f), hov ? Ink::Soft : Ink::Faint, 2.0f);
			}
		}
		if (value) TextIn(dl, FontRole::Num, Rect(row.min.x, row.min.y, right, row.max.y), valueInk, value, 1.0f);
		if (pressed && open && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
			*open = !*open;
			c.ui.Touch();
		} else if (pressed) {
			// A click on a layer's name picks all its keys (the old dock's pickRow).
			if (i == kRowKills) OpenMenuAt(MenuId("tl.killmarks"), ImVec2(row.min.x + pad, row.max.y + S(2.0f)));
			else SelectRow(c, i);
			if (camRow) {
				SetGraphRow(c, i);
				if (graph) c.Flag("tl.graph.hideCam", false) = false;
			} else if (graph && i == kRowShake) ShowOnGraph(c, i, nullptr);
		}
		if (hov && i == kRowKills) Tooltip(T("Click to set how big the kill and death marks are"));
	}
	ImGui::PopClipRect();
	// The size of the kill and death marks (the watched player's are always the bigger ones).
	if (ImGui::IsPopupOpen(MenuId("tl.killmarks"), ImGuiPopupFlags_None)) {
		static const float sizes[4] = { 0.75f, 1.0f, 1.5f, 2.0f };
		const char* labels[4] = { T("Small marks"), T("Normal marks"), T("Large marks"), T("Extra large marks") };
		float& scale = c.Value(kKillMarkKey, 1.0f);
		int cur = 1;
		for (int k = 0; k < 4; ++k)
			if (std::fabs(scale - sizes[k]) < 0.01f) cur = k;
		const int pick = ListMenu(MenuId("tl.killmarks"), labels, 4, cur, S(180.0f));
		if (pick >= 0) { scale = sizes[pick]; c.ui.Touch(); }
	}
	// Rows past the area scroll with the wheel over the column, with a visible scroll thumb (defeats false bottom).
	const float contentH = rows.h * (float)rows.Slots();
	const float areaH = rows.clipY1 - rows.clipY0;
	if (contentH > areaH + 1.0f) {
		float& sc = c.Value("tl.rowScroll", 0.0f);
		if (col.Contains(ImGui::GetIO().MousePos) && ImGui::GetIO().MouseWheel != 0.0f && ImGui::IsWindowHovered())
			sc = std::clamp(sc - ImGui::GetIO().MouseWheel * rows.h, 0.0f, contentH - areaH);
		const float trackH = areaH - S(8.0f);
		const float thumbH = std::max(S(20.0f), trackH * (areaH / contentH));
		const float frac = sc / std::max(1.0f, contentH - areaH);
		const float ty = rows.clipY0 + S(4.0f) + (trackH - thumbH) * frac;
		dl->AddRectFilled(ImVec2(col.max.x - S(5.0f), ty), ImVec2(col.max.x - S(2.0f), ty + thumbH), Wash(0x36), S(1.5f));
	}
}

// ---------------------------------------------------------------------------------------- whole-demo strip

void DemoStrip(PanelCtx& c, const Rect& r, View& v) {
	const DemoModel& d = c.m.demo;
	const TimelineModel& tl = c.m.timeline;
	double d0, d1;
	Domain(c, d0, d1);
	const double dom = std::max(1.0, d1 - d0);
	const Rect bar(r.min.x, r.Center().y - S(3.0f), r.max.x, r.Center().y + S(3.0f));
	auto X = [&](double t) { return bar.min.x + (float)((t - d0) / dom) * bar.W(); };
	ImDrawList* dl = DL();
	const DemoModel::Round* cur = d.RoundAt((int)PlayheadTick(c));
	if (d.rounds.empty()) dl->AddRectFilled(bar.min, bar.max, Wash(0x26), S(2.0f));
	for (const DemoModel::Round& rd : d.rounds) {
		const float x0 = X(rd.startTick) + S(2.0f), x1 = X(rd.endTick) - S(2.0f);
		if (x1 <= x0) continue;
		dl->AddRectFilled(ImVec2(x0, bar.min.y), ImVec2(x1, bar.max.y), Wash(cur && cur->number == rd.number ? 0x64 : 0x24), S(2.0f));
	}
	// The watched player's kills (green) and deaths (red) as ticks over the bar.
	for (const DemoModel::Event& e : d.events) {
		const int role = d.WatchedRole(e);
		if (!role) continue;
		const float x = X(e.tick);
		dl->AddLine(ImVec2(x, bar.min.y - S(7.0f)), ImVec2(x, bar.min.y - S(2.0f)), role > 0 ? Ink::Ok : Ink::Danger, S(1.5f));
	}
	// Camera keys as ticks under the bar.
	for (const CameraPathModel::Key& k : c.m.path.keys) {
		const float x = X(k.tick);
		dl->AddLine(ImVec2(x, bar.max.y + S(2.0f)), ImVec2(x, bar.max.y + S(6.0f)), Fade(Acc().base, 0.8f), 1.0f);
	}
	// Pending seek target marker when a long seek is in flight.
	if (tl.seekInFlight || g_roundAim >= 0) {
		const double tgt = g_roundAim >= 0 ? (double)g_roundAim : tl.seekTarget;
		const float tx = X(tgt);
		dl->AddLine(ImVec2(tx, r.min.y + S(4.0f)), ImVec2(tx, r.max.y - S(4.0f)), Ink::Warn, S(1.5f));
	}
	if (d.loaded && !d.killsComplete) DrawSeekingBar(dl, Rect(bar.min.x, r.min.y + S(2.0f), bar.max.x, r.min.y + S(5.0f)), Acc().base);
	const float ph = X(PlayheadTick(c));
	dl->AddLine(ImVec2(ph, r.min.y + S(5.0f)), ImVec2(ph, r.max.y - S(5.0f)), kPlayheadRed, S(1.5f));
	const Rect win(X(v.t0), r.min.y + S(6.0f), std::max(X(v.t0) + S(6.0f), X(v.t1)), r.max.y - S(6.0f));
	dl->AddRect(win.min, win.max, Acc().base, S(3.0f), 0, S(1.5f));

	bool hov, held;
	ImGuiID iid;
	const bool pressed = Hit("demostrip", r, &hov, &held, &iid);
	const ImVec2 m = ImGui::GetIO().MousePos;
	const double hoverTick = std::clamp(d0 + (double)((m.x - bar.min.x) / std::max(1.0f, bar.W())) * dom, d0, d1);
	if (hov && !held && d.loaded) {
		ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		const DemoModel::Round* hr = d.RoundAt((int)std::lround(hoverTick));
		if (hr) Tooltip(Fmt("%s \xC2\xB7 %s", TF("Round {0}", hr->number), TimeText(d, hoverTick, false)));
		else Tooltip(TimeText(d, hoverTick, false));
	}
	if (pressed && PressedButton() != 1) {
		if (d.loaded && PressedButton() == 0 && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::GetIO().KeyCtrl)) {
			SeekTo(c, hoverTick);
		} else {
			Gesture& g = Begin(Gesture::StripPan, iid);
			if (!(m.x >= win.min.x && m.x <= win.max.x)) {
				const double span = v.Span();
				v.t0 = hoverTick - span * 0.5;
				v.t1 = hoverTick + span * 0.5;
				Clamp(c, v);
				StoreView(c, v);
			}
			g.t0 = v.t0;
			g.t1 = v.t1;
		}
	}
	if (Owns(iid) && held) {
		Gesture& g = G();
		const double dt = (double)(m.x - g.start.x) / std::max(1.0f, bar.W()) * dom;
		v.t0 = g.t0 + dt;
		v.t1 = g.t1 + dt;
		Clamp(c, v);
		StoreView(c, v);
	}
	if (Released(iid, held)) End();
}

// ---------------------------------------------------------------------------------------- footer

void Footer(PanelCtx& c, const Rect& r, View& v, bool graph) {
	const DemoModel& d = c.m.demo;
	const TimelineModel& tl = c.m.timeline;
	const float pad = S(12.0f);
	const char* hint;
	const int n = (GraphDomain(c) ? tl.graphSelCount : SelectedKeyCount(c.m.path)) + SceneSelCount(c) + ShakeSelCount();
	if (n > 0)
		hint = Fmt("%s \xC2\xB7 %s \xC2\xB7 %s \xC2\xB7 %s", TN(n, "{0} key selected", "{0} keys selected"),
			T("drag to move"), TF("{0} eases", c.m.hud.movie.keyEase.c_str()), T("Del deletes"));
	else if (graph)
		hint = T("Click a key to select it \xC2\xB7 drag a key or a handle to change the curve \xC2\xB7 wheel zooms");
	else
		hint = T("Drag over keys to select them \xC2\xB7 right-click for more \xC2\xB7 wheel zooms, Shift+wheel scrolls");
	// Interactive tabular Render Range pill (click to set In/Out, frame range, loop, or clear).
	const char* range = tl.renderRange
		? TF("Render range {0} \xE2\x80\x93 {1}", TimeText(d, tl.renderIn, true), TimeText(d, tl.renderOut, true))
		: T("Range");
	const float rw = TextSize(FontRole::NumSmall, range).x + S(16.0f);
	const Rect rangeR(r.max.x - pad - rw, r.min.y + S(2.0f), r.max.x - pad, r.max.y - S(2.0f));
	bool rhov = false, rheld = false;
	const bool rpress = Press("footerrange", rangeR, &rhov, &rheld, d.loaded);
	if (d.loaded && rhov) {
		ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		DL()->AddRectFilled(rangeR.min, rangeR.max, Surf().controlHover, S(Surf().controlRadius));
	}
	TextIn(DL(), FontRole::Small, Rect(r.min.x + pad, r.min.y, rangeR.min.x - S(12.0f), r.max.y), Ink::Muted, hint, 0.0f);
	TextIn(DL(), FontRole::NumSmall, rangeR, tl.renderRange ? Ink::Soft : Ink::Muted, range, 0.5f);
	if (rpress) OpenMenuAt(MenuId("tl.rangemenu"), ImVec2(rangeR.min.x, rangeR.min.y - (tl.renderRange ? S(150.0f) : S(66.0f))));
	if (ImGui::IsPopupOpen(MenuId("tl.rangemenu"), ImGuiPopupFlags_None)) {
		std::vector<MenuItem> items;
		items.push_back(Row(T("Set In"), 0, PlainKeyFree(c, ImGuiKey_I) ? "I" : nullptr, d.loaded));
		items.push_back(Row(T("Set Out"), 1, PlainKeyFree(c, ImGuiKey_O) ? "O" : nullptr, d.loaded));
		if (tl.renderRange) {
			items.push_back(Line());
			items.push_back(Row(T("Fit"), 2, nullptr, true));
			items.push_back(Row(T("Loop the render range"), 3, nullptr, true));
			MenuItem clr = Row(T("Clear"), 4, nullptr, true);
			clr.danger = true;
			items.push_back(clr);
		}
		int pick = -1;
		if (BeginMenu(MenuId("tl.rangemenu"), items.data(), (int)items.size(), MenuWidth(items, S(184.0f)), &pick)) EndMenu();
		const int at = (int)std::lround(PlayheadTick(c));
		if (pick == 0) SetRange(c, true, at);
		else if (pick == 1) SetRange(c, false, at);
		else if (pick == 2) { Frame(c, v, tl.renderIn, tl.renderOut); StoreView(c, v); }
		else if (pick == 3) { c.act.Run("mirv_filmmaker loop fromrender"); c.act.Run("mirv_filmmaker loop on quiet"); }
		else if (pick == 4) c.act.Run("mirv_filmmaker render clearrange");
	}
}

// ---------------------------------------------------------------------------------------- docked

void FollowPlayback(PanelCtx& c, View& v) {
	static double s_last = -1.0, s_playedAt = -1.0;
	const double ph = PlayheadTick(c);
	const bool playing = !c.m.demo.paused || c.m.path.playing;
	if (playing) s_playedAt = ImGui::GetTime();
	// Pausing runs on for a tick or two after the demo says so: that is no seek.
	const bool rolling = playing || (s_playedAt >= 0.0 && ImGui::GetTime() - s_playedAt < 0.5);
	if (G().type == Gesture::None) {
		const double span = v.Span();
		const bool out = ph > v.t1 || ph < v.t0;
		// While the demo plays the window pages as the playhead runs off its edge. A window you scrolled
		// away from the playhead stays where you put it until the playhead is in it again. A seek out
		// of view brings the playhead back in.
		const bool ranOff = playing && s_last >= v.t0 && s_last <= v.t1;
		const bool seeked = std::fabs(ph - s_last) > (rolling ? 2.0 * TickRate(c.m.demo) : 0.5);
		if (out && (ranOff || seeked)) {
			v.t0 = ph - (playing ? span * 0.05 : span * 0.5);
			v.t1 = v.t0 + span;
			Clamp(c, v);
			StoreView(c, v);
		}
	}
	s_last = ph;
}

void Docked(PanelCtx& c, const Rect& area, TimelineMode mode) {
	const Surface& s = Surf();
	ImDrawList* dl = DL();
	const float tracksW = std::clamp(std::floor(area.W() * 0.30f), S(288.0f), S(kTracksW));
	const Rect transport(area.min.x, area.min.y, area.max.x, area.min.y + S(kTransportH));
	const float bodyTop = transport.max.y;
	const Rect footer(area.min.x, area.max.y - S(kFooterH), area.max.x, area.max.y);
	const Rect strip(area.min.x, footer.min.y - S(kStripH), area.max.x, footer.min.y);
	const Rect header(area.min.x, bodyTop, area.max.x, bodyTop + S(kHeaderH));
	const Rect body(area.min.x, header.max.y, area.max.x, strip.min.y);
	const float lanesX0 = area.min.x + tracksW;
	const float lanesX1 = area.max.x - S(12.0f);

	View v = LoadView(c, lanesX0, lanesX1);
	FollowPlayback(c, v);

	DockTransport(c, transport, v, mode);
	dl->AddLine(ImVec2(area.min.x, transport.max.y - 0.5f), ImVec2(area.max.x, transport.max.y - 0.5f), s.line, 1.0f);

	// The tracks column's header and the ruler beside it.
	const Rect colHead(area.min.x, header.min.y, lanesX0, header.max.y);
	RowsButton(c, colHead);
	MagnetLine() = -1.0;
	{
		const char* vl = T("VALUE");
		const float vw = CaptionWidth(vl);
		Caption(dl, ImVec2(colHead.max.x - S(12.0f) - vw, colHead.Center().y - S(5.5f)), Ink::Muted, vl);
	}
	dl->AddLine(ImVec2(area.min.x, header.max.y - 0.5f), ImVec2(area.max.x, header.max.y - 0.5f), s.line, 1.0f);
	dl->AddLine(ImVec2(lanesX0 - 0.5f, header.min.y), ImVec2(lanesX0 - 0.5f, body.max.y), s.panelLine, 1.0f);

	// The rows: the fixed camera rows, then the animated scene properties and the placed objects.
	if (*FoldOf(c, kRowScene) && !FixedHidden(c, kRowScene)) BuildSceneRows(c, g_sceneRows);
	else g_sceneRows.clear();
	Rows rows;
	rows.h = S(Metric::LaneH);
	rows.count = kRowFixed + (int)g_sceneRows.size();
	rows.scene = &g_sceneRows;
	rows.folded[kRowPos] = rows.folded[kRowRot] = rows.folded[kRowFov] = !*FoldOf(c, kRowPath);
	rows.folded[kRowStrength] = rows.folded[kRowSpeed] = !*FoldOf(c, kRowShake);
	for (int i = 0; i < kRowFixed; ++i) rows.folded[i] = rows.folded[i] || FixedHidden(c, i);
	rows.clipY0 = body.min.y;
	rows.clipY1 = body.max.y;
	{
		float& sc = c.Value("tl.rowScroll", 0.0f);
		sc = std::clamp(sc, 0.0f, std::max(0.0f, rows.h * (float)rows.Slots() - body.H()));
		rows.top = body.min.y - sc;
	}
	const bool graph = c.m.timeline.view == TimelineModel::View::Graph;

	// Latch cross-column row hover once per frame before TrackColumn & Lanes draw.
	g_prevHoveredRow = g_hoveredRow;
	g_hoveredRow = -1;

	const Rect ruler(lanesX0, header.min.y, lanesX1, header.max.y);
	const Rect lanes(lanesX0, body.min.y, lanesX1, body.max.y);
	TrackColumn(c, Rect(area.min.x, body.min.y, lanesX0, body.max.y), rows, graph);
	// The wheel zooms around the pointer over the ruler, the lanes and the graph.
	if (WheelZoom(c, v, Rect(lanesX0, header.min.y, lanesX1, body.max.y))) StoreView(c, v);
	Ruler(c, ruler, v);
	if (graph) Graph(c, lanes, v, GraphRow(c));
	else Lanes(c, lanes, v, rows);
	Playhead(c, v, ruler.min.y, lanes.max.y, true);
	if (MagnetLine() >= 0.0 && v.Visible(MagnetLine())) {
		const float x = std::floor(v.X(MagnetLine())) + 0.5f;
		dl->AddLine(ImVec2(x, ruler.min.y), ImVec2(x, lanes.max.y), Acc().base, 1.0f);
	}
	if (graph) GraphLegend(c, lanes, GraphRow(c));

	// The whole demo, with the window you are looking at.
	dl->AddLine(ImVec2(area.min.x, strip.min.y + 0.5f), ImVec2(area.max.x, strip.min.y + 0.5f), s.line, 1.0f);
	{
		const DemoModel& d = c.m.demo;
		const char* fullLabel = Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", T("Whole demo"), TimeText(d, d.lastTick, false), T("drag to scroll"));
		const char* label = !d.loaded ? T("No demo loaded")
			: (!d.killsComplete ? T("Reading the rounds from the demo...") : fullLabel);
		char labelBuf[160];
		const char* shown = Ellipsize(FontRole::Small, label, std::max(0.0f, lanesX0 - area.min.x - S(24.0f)), labelBuf, sizeof(labelBuf));
		TextIn(dl, FontRole::Small, Rect(area.min.x + S(12.0f), strip.min.y, lanesX0 - S(12.0f), strip.max.y),
			d.loaded ? Ink::Muted : Ink::Faint, shown, 0.0f);
		DemoStrip(c, Rect(lanesX0, strip.min.y, lanesX1, strip.max.y), v);
	}
	dl->AddLine(ImVec2(area.min.x, footer.min.y + 0.5f), ImVec2(area.max.x, footer.min.y + 0.5f), s.line, 1.0f);
	Footer(c, footer, v, graph);
	SceneMenus(c, &v);
	g_view = v;
}

// ---------------------------------------------------------------------------------------- slim

void Slim(PanelCtx& c, const Rect& area) {
	const DemoModel& d = c.m.demo;
	const CameraPathModel& p = c.m.path;
	const TimelineModel& tl = c.m.timeline;
	ImDrawList* dl = DL();
	const Rect transport(area.min.x, area.min.y, area.max.x, area.min.y + S(kSlimTransportH));
	SlimTransport(c, transport);
	// The strip: a label row (Round N, its span), then the event dots, then the track.
	const Rect strip(area.min.x, transport.max.y, area.max.x, transport.max.y + S(52.0f));
	const float dotY = strip.min.y + S(21.0f);
	const float knobY = strip.min.y + S(27.0f);

	// The window is the round under the playhead.
	const double ph = PlayheadTick(c);
	const DemoModel::Round* r = d.RoundAt((int)ph);
	View v;
	v.x0 = strip.min.x;
	v.x1 = strip.max.x;
	if (r && r->endTick > r->startTick) { v.t0 = r->startTick; v.t1 = r->endTick; }
	else { v.t0 = ph - 30.0 * TickRate(d); v.t1 = ph + 30.0 * TickRate(d); Clamp(c, v); }

	if (!d.loaded) {
		TextIn(dl, FontRole::Small, Rect(strip.min.x, strip.min.y, strip.max.x, strip.min.y + S(16.0f)), Ink::Muted, T("No demo loaded"), 0.5f);
	} else if (r) {
		Caption(dl, ImVec2(strip.min.x, strip.min.y), Ink::Muted, TF("Round {0}", r->number), 1.4f, FontRole::Tiny);
		const char* span = Fmt("%s \xE2\x80\x93 %s", TimeText(d, r->startTick, false), TimeText(d, r->endTick, false));
		const float sw = TextSize(FontRole::NumSmall, span).x;
		Text(dl, FontRole::NumSmall, ImVec2(strip.max.x - sw, strip.min.y - S(1.0f)), Ink::Muted, span);
	}
	const float trackY = strip.min.y + S(35.0f);
	dl->AddRectFilled(ImVec2(strip.min.x, trackY - S(2.0f)), ImVec2(strip.max.x, trackY + S(2.0f)), Wash(0x2e), S(2.0f));

	// Pre-compute hover/hit on keys and >=24x24px kill marks before drawing so marks can show hover rings.
	bool hov, held;
	ImGuiID iid;
	const bool pressed = Hit("slimstrip", strip, &hov, &held, &iid);
	const ImVec2 m = ImGui::GetIO().MousePos;
	int keyHit = -1;
	if (pressed || hov) {
		float best = S(9.0f);
		for (size_t i = 0; i < p.keys.size(); ++i) {
			const float dx = std::fabs(v.X(p.keys[i].tick) - m.x);
			if (dx <= best && std::fabs(m.y - trackY) <= S(12.0f)) { best = dx; keyHit = (int)i; }
		}
	}
	// >=24x24px kill/event mark hit box; watched-player kills take priority inside the hit radius.
	const DemoModel::Event* markHit = nullptr;
	if ((hov || pressed) && keyHit < 0 && std::fabs(m.y - dotY) <= S(12.0f)) {
		const float reach = std::max(S(12.0f), S(7.0f) * KillMarkScale(c));
		float bestW = reach + 1.0f, bestAny = reach + 1.0f;
		const DemoModel::Event* anyEv = nullptr;
		for (const DemoModel::Event& e : d.events) {
			if (!EventText(e) || !v.Visible(e.tick, reach)) continue;
			const float dx = std::fabs(v.X(e.tick) - m.x);
			if (dx > reach) continue;
			if (d.WatchedRole(e) != 0 && dx < bestW) { bestW = dx; markHit = &e; }
			if (dx < bestAny) { bestAny = dx; anyEv = &e; }
		}
		if (!markHit) markHit = anyEv;
		if (hov && markHit) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			Tooltip(EventText(*markHit));
		}
	}

	dl->PushClipRect(strip.min, strip.max, true);
	// Render range (top rail) & playback loop (bottom green rail) visibility in Slim mode.
	if (tl.renderRange && tl.renderOut > tl.renderIn) {
		const float xa = std::clamp(v.X(tl.renderIn), strip.min.x, strip.max.x);
		const float xb = std::clamp(v.X(tl.renderOut), strip.min.x, strip.max.x);
		if (xb > xa) dl->AddRectFilled(ImVec2(xa, trackY - S(7.0f)), ImVec2(xb, trackY - S(4.0f)), Fade(kRangeGrey, 0.70f), S(1.5f));
	}
	if (tl.loopOn && tl.loopOut > tl.loopIn) {
		const float xa = std::clamp(v.X(tl.loopIn), strip.min.x, strip.max.x);
		const float xb = std::clamp(v.X(tl.loopOut), strip.min.x, strip.max.x);
		if (xb > xa) dl->AddRectFilled(ImVec2(xa, trackY + S(4.0f)), ImVec2(xb, trackY + S(7.0f)), Fade(kLoopGreen, tl.loopReady ? 0.90f : 0.45f), S(1.5f));
	}
	// The camera path's range and keys.
	const Gesture& g = G();
	const int shift = g.type == Gesture::Keys && g.slim ? g.dt : 0;
	if (!p.keys.empty()) {
		const double a = p.keys.front().tick + (KeySelected(p, 0) ? shift : 0);
		const double b = p.keys.back().tick + (KeySelected(p, (int)p.keys.size() - 1) ? shift : 0);
		if (b > a) {
			const ImVec2 b0(v.X(a), trackY - S(6.0f)), b1(v.X(b), trackY + S(6.0f));
			dl->AddRectFilled(b0, b1, Fade(Acc().base, 0.28f), S(3.0f));
			dl->AddRect(b0, b1, Acc().base, S(3.0f), 0, 1.0f);
		}
	}
	// Kills, deaths and bombs above the track; the watched player's on top.
	for (int pass = 0; pass < 2; ++pass)
		for (const DemoModel::Event& e : d.events) {
			if (!v.Visible(e.tick, S(5.0f)) || (d.WatchedRole(e) != 0) != (pass == 1)) continue;
			const ImVec2 pt(v.X(e.tick), dotY);
			const float mr = KillMarkRadius(c, d, e) * 0.9f;
			if (markHit == &e) dl->AddCircle(pt, mr + S(3.0f), Fade(Ink::Strong, 0.75f), 20, S(1.5f));
			EventMark(dl, d, e, pt, mr);
		}
	for (size_t i = 0; i < p.keys.size(); ++i) {
		const bool sel = KeySelected(p, (int)i);
		const double t = p.keys[i].tick + (sel ? shift : 0);
		if (!v.Visible(t, S(6.0f))) continue;
		const float rad = keyHit == (int)i ? S(8.0f) : S(7.0f);
		Diamond(dl, ImVec2(v.X(t), trackY), rad, sel ? Acc().base : Ink::Strong);
	}
	// Pending seek target tick if seeking inside this round.
	if ((tl.seekInFlight || g_roundAim >= 0) && d.loaded) {
		const double tgt = g_roundAim >= 0 ? (double)g_roundAim : tl.seekTarget;
		if (v.Visible(tgt)) {
			const float tx = v.X(tgt);
			dl->AddLine(ImVec2(tx, dotY + S(1.0f)), ImVec2(tx, strip.max.y - S(2.0f)), Fade(Ink::Warn, 0.85f), S(1.5f));
		}
	}
	dl->PopClipRect();
	// The playhead: unified kPlayheadRed stem & knob with dark contrast casing across Studio & Viewfinder.
	if (v.Visible(ph)) {
		const float x = v.X(ph);
		dl->AddLine(ImVec2(x, dotY + S(1.0f)), ImVec2(x, strip.max.y - S(2.0f)), Ink::OnFill, S(4.0f));
		dl->AddLine(ImVec2(x, dotY + S(1.0f)), ImVec2(x, strip.max.y - S(2.0f)), kPlayheadRed, S(2.0f));
		dl->AddCircleFilled(ImVec2(x, knobY), S(7.0f) + S(2.5f), Ink::OnFill);
		dl->AddCircleFilled(ImVec2(x, knobY), S(7.0f), kPlayheadRed);
		dl->AddCircleFilled(ImVec2(x, knobY), S(2.2f), Ink::Strong);
	}
	if (pressed) {
		const int b = PressedButton();
		if (b == 1) {
			if (keyHit >= 0) {
				if (!KeySelected(p, keyHit)) SelectKey(c, keyHit, false);
				OpenKeyMenu(keyHit, m);
			}
		} else if (b == 0 && keyHit >= 0) {
			const bool already = KeySelected(p, keyHit);
			if (!already) SelectKey(c, keyHit, ImGui::GetIO().KeyShift);
			Gesture& ng = Begin(Gesture::Keys, iid);
			ng.slim = true;
			ng.key = keyHit;
			ng.tick = p.keys[(size_t)keyHit].tick;
			ng.narrow = already && !ImGui::GetIO().KeyShift;
			if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) SeekTo(c, ng.tick);
		} else if (b == 0 && markHit) {
			SeekTo(c, markHit->tick);
		} else if (b == 0 && d.loaded) {
			Gesture& ng = Begin(Gesture::Scrub, iid);
			ng.slim = true;
			Scrub(c, SnapTick(tl, v, std::clamp(v.T(m.x), v.t0, v.t1)));
		}
	}
	if (Owns(iid) && held) {
		Gesture& gg = G();
		if (gg.type == Gesture::Scrub) Scrub(c, SnapTick(tl, v, std::clamp(v.T(m.x), v.t0, v.t1)));
		else if (gg.type == Gesture::Keys && Moved(gg)) {
			const double raw = v.T(m.x) - v.T(gg.start.x);
			const int want = (int)std::lround(SnapTick(tl, v, gg.tick + raw) - gg.tick);
			gg.dt = ClampKeyShift(p, d.firstTick, want);
		}
	}
	if (Released(iid, held)) {
		Gesture gg = G();
		End();
		if (gg.type == Gesture::Scrub) SeekTo(c, gg.tick);
		else if (gg.type == Gesture::Keys) {
			if (gg.moved && gg.dt != 0) MoveSelectedKeys(c, gg.dt);
			else if (!gg.moved && gg.narrow) SelectKey(c, gg.key, false);
		}
	}
}

// ---------------------------------------------------------------------------------------- keys

// The timeline's shortcuts (the old dock's `grapheditor key ...` set): Del, Ctrl+Z / Ctrl+Shift+Z /
// Ctrl+Y, Ctrl+A, the ease key (F9 unless rebound) alone, with Shift and with Ctrl+Shift, Ctrl+C, Ctrl+X
// and Ctrl+V, Esc to drop a drag, and an editor's plain keys: Up / Down for the previous / next key,
// marker or cut, Alt+arrows to nudge what is selected (Shift: ten ticks), M a marker, I / O the render
// range, U only the rows with keys, \ Fit. A plain key gives way to a director key on the same key
// (Space, J, K, L and Left / Right are MovieMode's). They act while the pointer is over the timeline or
// the last click landed in it, so Del in a section (a scene object, a graph node) never deletes keys too.
// timelineKeys tells the host which presses to keep from the game.
void Keys(PanelCtx& c, const Rect& area) {
	c.ui.timelineKeys = kTimelineKeysNone;
	ImGuiIO& io = ImGui::GetIO();
	const bool over = area.Contains(io.MousePos);
	static bool s_focus = false;
	for (int b = 0; b < 3; ++b)
		if (ImGui::IsMouseClicked(b)) s_focus = over;
	if (io.WantTextInput || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return;
	if (G().type != Gesture::None) {
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) CancelGesture(c);
		return; // a drag keeps the keys it started with
	}
	if (!over && !s_focus) {
		// Undo reaches the camera path and the scene keys from the Camera tab's sections too.
		if (c.ui.workspace != Workspace::Camera) return;
		c.ui.timelineKeys = kTimelineKeysUndo;
		if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) UndoRedo(c, io.KeyShift);
		if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) UndoRedo(c, true);
		return;
	}
	c.ui.timelineKeys = kTimelineKeysAll;
	if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) DeleteSelection(c);
	if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) UndoRedo(c, io.KeyShift);
	if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) UndoRedo(c, true);
	if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) SelectAll(c);
	const int ph = (int)std::lround(PlayheadTick(c));
	if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) CopySelection(c);
	if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false)) { CopySelection(c); DeleteSelection(c); }
	if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false) && !SlimMode()) PasteAt(c, ph);
	if (io.KeyAlt && !io.KeyCtrl) {
		const int by = io.KeyShift ? 10 : 1;
		if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) Nudge(c, -by);
		if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) Nudge(c, by);
		if (c.m.demo.loaded && ImGui::IsKeyPressed(ImGuiKey_UpArrow, false)) JumpKill(c, -1);
		if (c.m.demo.loaded && ImGui::IsKeyPressed(ImGuiKey_DownArrow, false)) JumpKill(c, 1);
	}
	if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !SlimMode()) {
		auto plain = [&](ImGuiKey key) { return PlainKeyFree(c, key) && ImGui::IsKeyPressed(key, false); };
		if (plain(ImGuiKey_UpArrow)) JumpKey(c, -1, true);
		if (plain(ImGuiKey_DownArrow)) JumpKey(c, 1, true);
		if (plain(ImGuiKey_M)) AddCue(c, ph);
		if (plain(ImGuiKey_I)) SetRange(c, true, ph);
		if (plain(ImGuiKey_O)) SetRange(c, false, ph);
		if (plain(ImGuiKey_U)) { bool& f = c.Flag("tl.onlyKeyed", false); f = !f; c.ui.Touch(); }
		if (plain(ImGuiKey_Backslash)) Fit(c, g_view);
	}
	const ImGuiKey ease = c.m.hud.movie.easeKey > 0 ? (ImGuiKey)c.m.hud.movie.easeKey : ImGuiKey_F9;
	if (ImGui::IsKeyPressed(ease, false))
		EaseSelection(c, io.KeyShift ? (io.KeyCtrl ? "out" : "in") : "inout");
}

} // namespace

bool TimelineTakesKey(int level, int key, bool ctrl, bool alt) {
	if (level == kTimelineKeysNone) return false;
	if (ctrl && !alt) {
		if (key == ImGuiKey_Z || key == ImGuiKey_Y) return true;
		return level == kTimelineKeysAll && (key == ImGuiKey_A || key == ImGuiKey_C || key == ImGuiKey_V || key == ImGuiKey_X);
	}
	if (level != kTimelineKeysAll || ctrl) return false;
	if (alt) return key == ImGuiKey_LeftArrow || key == ImGuiKey_RightArrow
		|| key == ImGuiKey_UpArrow || key == ImGuiKey_DownArrow;
	switch (key) {
	case ImGuiKey_Delete: case ImGuiKey_Backspace: case ImGuiKey_UpArrow: case ImGuiKey_DownArrow:
	case ImGuiKey_U: case ImGuiKey_M: case ImGuiKey_I: case ImGuiKey_O: case ImGuiKey_Backslash: return true;
	default: return false;
	}
}

float TimelineHeight(TimelineMode mode) {
	switch (mode) {
	case TimelineMode::Docked: return 316.0f;
	case TimelineMode::Slim: return 112.0f;
	default: return 428.0f; // Docked plus four more lanes
	}
}

void Timeline(PanelCtx& c, const Rect& area, TimelineMode mode) {
	if (!area.Valid()) return;
	ImGui::PushID("timeline");
	SyncSelection(c.m.path);
	SlimMode() = mode == TimelineMode::Slim;
	if (mode == TimelineMode::Slim) Slim(c, area);
	else Docked(c, area, mode);
	KeyMenus(c);
	Keys(c, area);
	ImGui::PopID();
}

} // namespace Ui
} // namespace Filmmaker
