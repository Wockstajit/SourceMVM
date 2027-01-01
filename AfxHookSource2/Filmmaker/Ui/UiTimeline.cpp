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

double TickRate(const DemoModel& d) { return d.tickRate > 1.0 ? d.tickRate : 64.0; }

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
	// A new demo starts on its current round.
	static int s_first = INT_MIN, s_last = INT_MIN;
	const DemoModel& d = c.m.demo;
	if (d.loaded && (s_first != d.firstTick || s_last != d.lastTick)) {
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

bool PlainKeyFree(const PanelCtx& c, ImGuiKey key) {
	const std::vector<int>& taken = c.m.hud.movie.directorKeys;
	return std::find(taken.begin(), taken.end(), (int)key) == taken.end();
}

void SetRange(PanelCtx& c, bool in, int tick) {
	const TimelineModel& tl = c.m.timeline;
	double d0, d1;
	Domain(c, d0, d1);
	if (in) c.act.Run("mirv_filmmaker render range custom %d %d", tick, tl.renderRange && tl.renderOut > tick ? tl.renderOut : std::max(tick + 1, (int)d1));
	else c.act.Run("mirv_filmmaker render range custom %d %d", tl.renderRange && tl.renderIn <= tick ? tl.renderIn : std::min((int)d0, tick), tick + 1); // Out is the tick after the last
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
	ImU32 fill = on ? a.tint : (hovered ? s.controlHover : 0);
	if (held) fill = Mix(fill ? fill : s.control, IM_COL32(0, 0, 0, 255), 0.12f);
	if (fill) DL()->AddRectFilled(r.min, r.max, fill, rad);
	DL()->AddRect(r.min, r.max, on ? Fade(a.base, 0.55f) : s.controlLine, rad, 0, 1.0f);
	TextIn(DL(), FontRole::SmallStrong, r, on ? a.base : Ink::Body, label, 0.5f);
	if (tooltip && hovered) Tooltip(tooltip);
	return pressed;
}

float StepPickerWidth(const char* label) { return std::ceil(TextSize(FontRole::SmallStrong, label).x + S(52.0f)); }

int StepPicker(const char* id, const Rect& r, const char* label, bool enabled) {
	const Surface& s = Surf();
	const float rad = S(s.controlRadius);
	const float aw = S(22.0f);
	ImGui::PushID(id);
	const Rect left(r.min.x, r.min.y, r.min.x + aw, r.max.y);
	const Rect mid(r.min.x + aw, r.min.y, r.max.x - aw, r.max.y);
	const Rect right(r.max.x - aw, r.min.y, r.max.x, r.max.y);
	bool hl, hdl, hm, hdm, hr, hdr;
	const bool pl = Press("l", left, &hl, &hdl, enabled);
	const bool pm = Press("m", mid, &hm, &hdm, enabled);
	const bool pr = Press("r", right, &hr, &hdr, enabled);
	ImGui::PopID();
	const ImU32 wash = s.controlHover;
	if (hl) DL()->AddRectFilled(left.min, left.max, wash, rad, ImDrawFlags_RoundCornersLeft);
	if (hm) DL()->AddRectFilled(mid.min, mid.max, wash, 0.0f);
	if (hr) DL()->AddRectFilled(right.min, right.max, wash, rad, ImDrawFlags_RoundCornersRight);
	DL()->AddRect(r.min, r.max, s.controlLine, rad, 0, 1.0f);
	const ImU32 ink = enabled ? Ink::Body : Fade(Ink::Body, 0.45f);
	DrawIcon(DL(), Icon::ChevronLeft, left.Center(), S(13.0f), enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), 2.4f);
	DrawIcon(DL(), Icon::ChevronRight, right.Center(), S(13.0f), enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), 2.4f);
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
	if (hovered) DL()->AddRectFilled(r.min, r.max, s.controlHover, rad);
	DL()->AddRect(r.min, r.max, s.controlLine, rad, 0, 1.0f);
	const ImU32 ink = enabled ? Ink::Body : Fade(Ink::Body, 0.45f);
	TextIn(DL(), FontRole::SmallStrong, Rect(r.min.x + S(10.0f), r.min.y, r.max.x - S(20.0f), r.max.y), ink, label, 0.0f);
	DrawIcon(DL(), Icon::ChevronDown, ImVec2(r.max.x - S(13.0f), r.Center().y), S(11.0f), Ink::Faint, 2.4f);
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
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	const Rect pr(ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x + w, ImGui::GetWindowPos().y + h));
	Shadow(DL(), pr, S(8.0f), S(14.0f), IM_COL32(0, 0, 0, 0x80));
	DL()->AddRectFilled(pr.min, pr.max, vf ? Rgb(0x14171c, 0xf5) : Rgb(0x1a1d22), S(vf ? 8.0f : s.controlRadius));
	DL()->AddRect(pr.min, pr.max, s.panelLine, S(vf ? 8.0f : s.controlRadius), 0, 1.0f);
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
			if (hot) DL()->AddRectFilled(row.min, row.max, it.danger ? Rgb(0xff6b6b, 0x24) : s.controlHover, S(4.0f));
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

constexpr float kTransportH = 42.0f;
constexpr float kSlimTransportH = 50.0f;
constexpr float kHeaderH = 24.0f;
constexpr float kStripH = 30.0f;
constexpr float kFooterH = 24.0f;
constexpr float kTracksW = 320.0f;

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
	return std::max({ StepPickerWidth(current), StepPickerWidth(T("No player")), std::ceil(prefix + names + S(52.0f)) });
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

	const int rs = StepPicker("round", Rect(x, y0, x + w0, y1), roundLabel, d.loaded && !d.rounds.empty());
	// A seek takes a moment to land. A second press before it has counted from the old tick and asked
	// for the same round again, so ◀ ▶ "did nothing". Until the demo reaches the round last asked for
	// (or 3 s pass), the next step counts from that round.
	static int s_roundAim = -1;
	static double s_roundAimAt = 0.0;
	if (s_roundAim >= 0 && (std::abs(d.tick - s_roundAim) <= 2 || ImGui::GetTime() - s_roundAimAt > 3.0)) s_roundAim = -1;
	if (rs == -1 || rs == 1) {
		const int from = s_roundAim >= 0 ? s_roundAim : (int)ph;
		if (const DemoModel::Round* to = RoundStep(d, from, rs)) {
			SeekTo(c, to->startTick);
			s_roundAim = to->startTick;
			s_roundAimAt = ImGui::GetTime();
		}
	} else if (rs == 2) OpenMenuAt(MenuId("tl.rounds"), ImVec2(x, y1 + S(4.0f)));
	{
		static std::vector<std::string> labels;
		static std::vector<const char*> ptrs;
		if (ImGui::IsPopupOpen(MenuId("tl.rounds"), ImGuiPopupFlags_None)) {
			labels.clear();
			ptrs.clear();
			int cur = -1;
			for (size_t i = 0; i < d.rounds.size(); ++i) {
				labels.push_back(std::string(TF("Round {0}", d.rounds[i].number)) + "  \xC2\xB7  " + TimeText(d, d.rounds[i].startTick, false));
				if (r && d.rounds[i].number == r->number) cur = (int)i;
			}
			for (const std::string& s : labels) ptrs.push_back(s.c_str());
			const int pick = ListMenu(MenuId("tl.rounds"), ptrs.data(), (int)ptrs.size(), cur, w0);
			if (pick >= 0) SeekTo(c, d.rounds[(size_t)pick].startTick);
		}
	}
	x += w0 + gap;

	const int ps = StepPicker("player", Rect(x, y0, x + w1, y1), playerLabel, d.loaded);
	if (ps == -1) c.act.Run("spec_prev");
	else if (ps == 1) c.act.Run("spec_next");
	else if (ps == 2) OpenMenuAt(MenuId("tl.players"), ImVec2(x, y1 + S(4.0f)));
	if (ImGui::IsPopupOpen(MenuId("tl.players"), ImGuiPopupFlags_None)) {
		// Color-code by team (CT blue, T amber), group CT then T, and gray out dead players.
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
				const ImU32 teamCol = team == 3 ? Rgb(0x7cc4fa) : (team == 2 ? Rgb(0xf2be5c) : Ink::Body);
				it.color = alive ? teamCol : Rgb(0x747b86);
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

void DockTransport(PanelCtx& c, const Rect& r, View& v, TimelineMode mode) {
	const DemoModel& d = c.m.demo;
	const TimelineModel& tl = c.m.timeline;
	const float cy = r.Center().y;
	const float bh = S(28.0f);
	const float y0 = cy - bh * 0.5f, y1 = cy + bh * 0.5f;
	const float gap = S(8.0f);

	// The right cluster first: Keyframes | Graph, Snap, Cache, + Cue, Fit (and the card's button).
	const char* views[] = { T("Keyframes"), T("Graph") };
	const char* snapLabel = tl.snap == "off" || tl.snap.empty() || tl.snap == "0" ? T("Snap")
		: (tl.snap == "auto" ? T("Snap \xC2\xB7 Auto") : TF("Snap \xC2\xB7 {0}", tl.snap.c_str()));
	const float segW = std::max(S(170.0f), TextSize(FontRole::SmallStrong, views[0]).x + TextSize(FontRole::SmallStrong, views[1]).x + S(48.0f));
	const float snapW = ButtonWidth(snapLabel), cacheW = ButtonWidth(T("Cache")), cueW = ButtonWidth(T("+ Cue")), fitW = ButtonWidth(T("Fit"));
	const float loopW = ButtonWidth(T("Loop"));
	const float expW = mode == TimelineMode::Expanded ? ExpandWidth() + S(6.0f) : 0.0f;
	const float rightW = segW + snapW + cacheW + loopW + cueW + fitW + S(6.0f) * 5.0f + S(10.0f) + expW;

	float x = r.max.x - S(12.0f);
	if (mode == TimelineMode::Expanded) {
		x -= ExpandWidth();
		ExpandButton(c, Rect(x, y0, x + ExpandWidth(), y1));
		x -= S(6.0f);
	}
	x -= fitW;
	if (Button("fit", Rect(x, y0, x + fitW, y1), T("Fit"), ButtonKind::Quiet)) Fit(c, v);
	Tooltip(T("Fit the selected keys, else the selected layer or row; press again for every key"));
	x -= S(6.0f) + cueW;
	if (Button("cue", Rect(x, y0, x + cueW, y1), T("+ Cue"), ButtonKind::Plain, d.loaded))
		AddCue(c, (int)std::lround(PlayheadTick(c)));
	Tooltip(T("Puts a marker on the ruler at the playhead so you can find this moment again. Click a marker to jump to it; right-click it to remove it"));
	// The playback loop (the old dock's green loop button and flags): a review region, not the render
	// range. The menu turns it on and off and sets its ends; the green line under the ruler shows it.
	x -= S(6.0f) + loopW;
	const float loopX = x;
	if (ToggleButton("loop", Rect(x, y0, x + loopW, y1), T("Loop"), tl.loopOn,
			tl.loopReady ? TF("Plays ticks {0} to {1} over and over", tl.loopIn, tl.loopOut)
				: T("Plays one stretch of the demo over and over. Set where it starts and ends here")))
		OpenMenuAt(MenuId("tl.loop"), ImVec2(loopX, y1 + S(4.0f)));
	{
		const char* labels[] = { tl.loopOn ? T("Stop looping") : T("Loop playback"), T("Loop the render range"),
			T("Start the loop here"), T("End the loop here"), T("Clear the loop") };
		const int pick = ListMenu(MenuId("tl.loop"), labels, 5, tl.loopOn ? 0 : -1, S(220.0f), T("PLAYBACK LOOP"));
		const int at = (int)std::lround(PlayheadTick(c));
		if (pick == 0) {
			// Turning it on with no region yet loops the render range, so the button always does something.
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
	x -= S(6.0f) + cacheW;
	if (ToggleButton("cache", Rect(x, y0, x + cacheW, y1), T("Cache"), tl.scrubCache,
			T("Keep every frame you play, so scrubbing back over it is instant")))
		c.act.Run("mirv_filmmaker scrub cache %s", tl.scrubCache ? "off" : "on");
	x -= S(6.0f) + snapW;
	const float snapX = x;
	if (ToggleButton("snap", Rect(x, y0, x + snapW, y1), snapLabel, !(tl.snap == "off" || tl.snap.empty() || tl.snap == "0"),
			T("Snaps the playhead and keys to a step of ticks")))
		OpenMenuAt(MenuId("tl.snap"), ImVec2(snapX, y1 + S(4.0f)));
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
	x -= S(10.0f) + segW;
	int view = tl.view == TimelineModel::View::Graph ? 1 : 0;
	const char* viewTips[] = { T("Shows each layer's keys as marks along time"),
		T("Shows how each value changes between keys as curves you can shape") };
	if (Segmented("view", Rect(x, y0, x + segW, y1), views, 2, view, true, viewTips))
		c.act.Run("mirv_filmmaker settings ui editor.timeline.view %s", view ? "graph" : "keys");
	const float rightX = x;

	// The left cluster: |◀ −5 ▶ +5 ▶|, the clock, the pickers.
	x = r.min.x + S(12.0f);
	const float ib = S(30.0f);
	// A row too narrow for all of it (Viewfinder's card in a small window) drops the 1-tick steps, then
	// the 5-second ones, so the clock never runs under the right cluster.
	const float clockEnd = x + (ib + S(2.0f)) * 7.0f + S(10.0f) + gap
		+ TextSize(FontRole::Clock, TimeText(d, std::max((double)d.lastTick, PlayheadTick(c)), true)).x;
	const bool tickSteps = clockEnd <= rightX;
	const bool secondSteps = tickSteps || clockEnd - (ib + S(2.0f)) * 2.0f <= rightX;
	if (IconButton("prevkey",Rect(x, y0, x + ib, y1), Icon::SkipBack, ButtonKind::Quiet, true,
			T("Previous keyframe on the selected layer")))
		JumpKey(c, -1);
	x += ib + S(2.0f);
	if (secondSteps) {
		if (Button("back", Rect(x, y0, x + ib, y1), "\xE2\x88\x92" "5", ButtonKind::Quiet, d.loaded)) c.act.Run("mirv_filmmaker skip back");
		Tooltip(T("Back 5 seconds"));
		x += ib + S(2.0f);
	}
	// One tick at a time (the old dock's ◀ 1 and 1 ▶): seeks the world too, like a released scrub.
	const int stepFrom = (int)std::lround(PlayheadTick(c));
	if (tickSteps) {
		if (Button("back1", Rect(x, y0, x + ib, y1), "\xE2\x88\x92" "1", ButtonKind::Quiet, d.loaded))
			c.act.Run("mirv_filmmaker camtl scrub %d", std::max(0, stepFrom - 1));
		Tooltip(T("Back 1 tick"));
		x += ib + S(2.0f);
	}
	const bool playing = c.m.path.playing || !d.paused;
	if (IconButton("play", Rect(x, y0, x + ib, y1), playing ? Icon::Pause : Icon::Play, ButtonKind::Primary, d.loaded,
			TF("Play / pause ({0})", "SPACE")))
		TogglePlay(c);
	x += ib + S(2.0f);
	if (tickSteps) {
		if (Button("fwd1", Rect(x, y0, x + ib, y1), "+1", ButtonKind::Quiet, d.loaded))
			c.act.Run("mirv_filmmaker camtl scrub %d", std::min(d.lastTick, stepFrom + 1));
		Tooltip(T("Forward 1 tick"));
		x += ib + S(2.0f);
	}
	if (secondSteps) {
		if (Button("fwd", Rect(x, y0, x + ib, y1), "+5", ButtonKind::Quiet, d.loaded)) c.act.Run("mirv_filmmaker skip forward");
		Tooltip(T("Forward 5 seconds"));
		x += ib + S(2.0f);
	}
	if (IconButton("nextkey", Rect(x, y0, x + ib, y1), Icon::SkipForward, ButtonKind::Quiet, true,
			T("Next keyframe on the selected layer")))
		JumpKey(c, 1);
	x += ib + S(12.0f);

	// The clock and the readout keep the width of the longest they can read in this demo (tabular
	// figures: the last tick has the most digits), so playing never nudges the pickers after them. The
	// clock is right-aligned in its slot so its colon stays put when the minutes gain a digit.
	const double ph = PlayheadTick(c);
	const double longest = std::max((double)d.lastTick, ph);
	const float clockW = TextSize(FontRole::Clock, TimeText(d, longest, true)).x;
	const float restW = TextSize(FontRole::NumSmall,
		Fmt("/ %s \xC2\xB7 %s", TimeText(d, d.lastTick, false), TF("tick {0}", (int)std::lround(longest)))).x;
	// The pickers, then the speed dial in what the row leaves: up to 220 px, never narrower than its
	// zone labels. The room does not depend on the time (the clock's slot is fixed), so the dial holds
	// its size while the demo plays.
	const float otherW = Pickers(c, 0.0f, cy, false, bh, 0.0f, true);
	const float dialMin = SpeedDialMinWidth(), dialMax = std::max(dialMin, S(220.0f));
	const float lead = x + clockW + S(6.0f) + S(18.0f); // the clock and the divider
	// The readout after the clock gives way first when the row is narrow (the card in Viewfinder).
	const bool showRest = lead + restW + otherW + S(6.0f) + dialMin + gap < rightX;
	const float dialW = std::floor(std::clamp(rightX - gap - lead - (showRest ? restW : 0.0f) - otherW - S(6.0f), dialMin, dialMax));
	const float pickersW = otherW + S(6.0f) + dialW;
	TextIn(DL(), FontRole::Clock, Rect(x, r.min.y, x + clockW, r.max.y), Acc().base, TimeText(d, ph, true), 1.0f);
	x += clockW + S(6.0f);
	if (showRest) {
		const char* rest = Fmt("/ %s \xC2\xB7 %s", TimeText(d, d.lastTick, false), TF("tick {0}", (int)std::lround(ph)));
		TextIn(DL(), FontRole::NumSmall, Rect(x, r.min.y + S(2.0f), x + restW, r.max.y), Ink::Faint, rest, 0.0f);
		x += restW;
	}
	x += S(9.0f);
	Divider(x, cy);
	x += S(9.0f);
	if (x + pickersW < rightX) Pickers(c, x, cy, false, bh, dialW);
	(void)rightW;
}

void SlimTransport(PanelCtx& c, const Rect& r) {
	const DemoModel& d = c.m.demo;
	const float cy = r.Center().y;
	const float bh = S(28.0f);
	const float y0 = cy - bh * 0.5f, y1 = cy + bh * 0.5f;
	float x = r.min.x;

	// The round play button.
	{
		const float pd = S(36.0f);
		const Rect pr(x, cy - pd * 0.5f, x + pd, cy + pd * 0.5f);
		bool hov, held;
		const bool pressed = Press("play", pr, &hov, &held, d.loaded);
		const bool playing = c.m.path.playing || !d.paused;
		DL()->AddCircleFilled(pr.Center(), pd * 0.5f, Mix(Acc().base, Rgb(0xffffff), hov ? 0.12f : 0.0f));
		DrawIcon(DL(), playing ? Icon::Pause : Icon::Play, pr.Center(), S(16.0f), Acc().ink);
		Tooltip(TF("Play / pause ({0})", "SPACE"));
		if (pressed) TogglePlay(c);
		x += pd + S(12.0f);
	}
	const char* back = "\xE2\x88\x92" "5 s";
	const char* fwd = "+5 s";
	const float bw = ButtonWidth(back);
	if (Button("back", Rect(x, y0, x + bw, y1), back, ButtonKind::Plain, d.loaded)) c.act.Run("mirv_filmmaker skip back");
	x += bw + S(6.0f);
	const float fw = ButtonWidth(fwd);
	if (Button("fwd", Rect(x, y0, x + fw, y1), fwd, ButtonKind::Plain, d.loaded)) c.act.Run("mirv_filmmaker skip forward");
	x += fw + S(12.0f);

	// As in the dock: the clock holds the width of the demo's longest time, right-aligned.
	const double ph = PlayheadTick(c);
	const float clockW = TextSize(FontRole::Clock, TimeText(d, std::max((double)d.lastTick, ph), true)).x;
	TextIn(DL(), FontRole::Clock, Rect(x, r.min.y, x + clockW, r.max.y), Ink::Strong, TimeText(d, ph, true), 1.0f);
	x += clockW + S(6.0f);
	const char* total = Fmt("/ %s", TimeText(d, d.lastTick, false));
	const float tw = TextSize(FontRole::NumSmall, total).x;
	TextIn(DL(), FontRole::NumSmall, Rect(x, r.min.y + S(2.0f), x + tw, r.max.y), Ink::Muted, total, 0.0f);
	x += tw + S(12.0f);
	Divider(x, cy);
	x += S(12.0f);

	// As in the dock: the pickers, then the speed dial in the room left before the Timeline button.
	const float ew = ExpandWidth();
	const float limit = r.max.x - ew - S(12.0f);
	const float otherW = Pickers(c, 0.0f, cy, true, bh, 0.0f, true);
	const float dialMin = SpeedDialMinWidth(), dialMax = std::max(dialMin, S(200.0f));
	const float dialW = std::floor(std::clamp(limit - x - otherW - S(6.0f), dialMin, dialMax));
	if (x + otherW + S(6.0f) + dialW < limit) Pickers(c, x, cy, true, bh, dialW);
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

void TrackColumn(PanelCtx& c, const Rect& col, const Rows& rows, bool graph) {
	const DemoModel& d = c.m.demo;
	const CameraPathModel& p = c.m.path;
	const TimelineModel& tl = c.m.timeline;
	const Surface& s = Surf();
	const float pad = S(12.0f);
	const int graphRow = GraphRow(c);
	ImDrawList* dl = DL();
	// The clip holds for the pointer too: a row scrolled half out never takes a press meant for the ruler.
	ImGui::PushClipRect(ImVec2(col.min.x, rows.clipY0), ImVec2(col.max.x, rows.clipY1), true);
	for (int i = 0; i < rows.count; ++i) {
		if (!rows.Shown(i)) continue;
		const Rect row(col.min.x, rows.Y(i), col.max.x, rows.Y(i) + rows.h);
		if (row.max.y <= rows.clipY0 || row.min.y >= rows.clipY1) continue;
		if (i == kRowStrength || i == kRowSpeed || i >= kRowFixed) {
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
		// The row's own button (Auto, + Track) goes in before the row, so it takes the hover.
		const char* btnLabel = i == kRowPath ? T("Auto") : (i == kRowScene ? T("+ Track") : nullptr);
		Rect btn;
		bool btnHov = false, btnPressed = false;
		ImGui::PushID(i);
		float right = vr.max.x; // the name ends here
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
		// Camera path, Camera shake and Scene keys fold to one row with the arrow at their left.
		bool* open = FoldOf(c, i);
		const Rect fold(row.min.x + S(6.0f), row.min.y, row.min.x + S(26.0f), row.max.y);
		if (open) {
			bool foldHov, foldHeld;
			ImGuiID fid;
			if (Hit("fold", fold, &foldHov, &foldHeld, &fid) && PressedButton() == 0) { *open = !*open; c.ui.Touch(); }
			DrawIcon(dl, *open ? Icon::ChevronDown : Icon::ChevronRight, fold.Center(), S(12.0f), foldHov ? Ink::Strong : Ink::Soft, 2.2f);
		}
		const bool anyPress = Hit("row", row, &hov, &held, &iid);
		const bool pressed = anyPress && PressedButton() == 0;
		if (anyPress && PressedButton() == 1) OpenRowMenu(i, (int)std::lround(PlayheadTick(c)), ImGui::GetIO().MousePos);
		ImGui::PopID();
		if (hov) dl->AddRectFilled(row.min, row.max, Wash(0x08));
		const char* name = "";
		const char* value = nullptr;
		ImU32 nameInk = Ink::Soft, valueInk = Ink::Strong;
		switch (i) {
		case kRowKills: {
			const DemoModel::Round* r = d.RoundAt((int)PlayheadTick(c));
			name = r ? TF("Kills \xC2\xB7 round {0}", r->number) : T("Kills");
			value = Fmt("%d", KillsInRound(d, r));
			valueInk = Ink::Muted;
			dl->AddCircle(ImVec2(row.min.x + pad + S(4.5f), row.Center().y), S(4.5f), Ink::Faint, 16, S(1.5f));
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
			TextIn(dl, FontRole::BodyBold, Rect(nx, row.min.y, nx + nw, row.max.y), nameInk, name, 0.0f);
			// The count gives way when a long name leaves it no room.
			const char* count = TN((int)p.keys.size(), "{0} key", "{0} keys");
			if (nx + nw + S(6.0f) + TextSize(FontRole::Body, count).x <= right)
				TextIn(dl, FontRole::Body, Rect(nx + nw + S(6.0f), row.min.y, right, row.max.y), Ink::Muted, count, 0.0f);
			// AUTO: while the timeline plays, the view follows the camera path inside its keys.
			if (btnHov) dl->AddRectFilled(btn.min, btn.max, s.controlHover, S(4.0f));
			TextIn(dl, FontRole::BodyStrong, Rect(btn.min.x, btn.min.y, btn.max.x - S(6.0f), btn.max.y),
				tl.autoPath ? Acc().base : (btnHov ? Ink::Body : Ink::Faint), btnLabel, 1.0f);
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
			if (btnHov) dl->AddRectFilled(btn.min, btn.max, s.controlHover, S(4.0f));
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
			TextIn(dl, FontRole::Body, Rect(nx, row.min.y, right - vw, row.max.y), nameInk, name, 0.0f);
		}
		if (value) TextIn(dl, FontRole::Num, vr, valueInk, value, 1.0f);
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
	// Rows past the area scroll with the wheel over the column.
	const float contentH = rows.h * (float)rows.Slots();
	const float areaH = rows.clipY1 - rows.clipY0;
	if (contentH > areaH && col.Contains(ImGui::GetIO().MousePos) && ImGui::GetIO().MouseWheel != 0.0f && ImGui::IsWindowHovered()) {
		float& sc = c.Value("tl.rowScroll", 0.0f);
		sc = std::clamp(sc - ImGui::GetIO().MouseWheel * rows.h, 0.0f, contentH - areaH);
	}
}

// ---------------------------------------------------------------------------------------- whole-demo strip

void DemoStrip(PanelCtx& c, const Rect& r, View& v) {
	const DemoModel& d = c.m.demo;
	double d0, d1;
	Domain(c, d0, d1);
	const double dom = std::max(1.0, d1 - d0);
	const Rect bar(r.min.x, r.Center().y - S(3.0f), r.max.x, r.Center().y + S(3.0f));
	auto X = [&](double t) { return bar.min.x + (float)((t - d0) / dom) * bar.W(); };
	ImDrawList* dl = DL();
	const DemoModel::Round* cur = d.RoundAt((int)PlayheadTick(c));
	if (d.rounds.empty()) dl->AddRectFilled(bar.min, bar.max, Wash(0x1f), S(2.0f));
	for (const DemoModel::Round& rd : d.rounds) {
		const float x0 = X(rd.startTick) + S(2.0f), x1 = X(rd.endTick) - S(2.0f);
		if (x1 <= x0) continue;
		dl->AddRectFilled(ImVec2(x0, bar.min.y), ImVec2(x1, bar.max.y), Wash(cur && cur->number == rd.number ? 0x59 : 0x1f), S(2.0f));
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
	const float ph = X(PlayheadTick(c));
	dl->AddLine(ImVec2(ph, r.min.y + S(5.0f)), ImVec2(ph, r.max.y - S(5.0f)), kPlayheadRed, S(1.5f));
	const Rect win(X(v.t0), r.min.y + S(6.0f), std::max(X(v.t0) + S(6.0f), X(v.t1)), r.max.y - S(6.0f));
	dl->AddRect(win.min, win.max, Acc().base, S(3.0f), 0, S(1.5f));

	bool hov, held;
	ImGuiID iid;
	const bool pressed = Hit("demostrip", r, &hov, &held, &iid);
	const ImVec2 m = ImGui::GetIO().MousePos;
	if (pressed && PressedButton() != 1) {
		Gesture& g = Begin(Gesture::StripPan, iid);
		if (!(m.x >= win.min.x && m.x <= win.max.x)) {
			const double centre = d0 + (double)((m.x - bar.min.x) / std::max(1.0f, bar.W())) * dom;
			const double span = v.Span();
			v.t0 = centre - span * 0.5;
			v.t1 = centre + span * 0.5;
			Clamp(c, v);
			StoreView(c, v);
		}
		g.t0 = v.t0;
		g.t1 = v.t1;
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

void Footer(PanelCtx& c, const Rect& r, bool graph) {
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
	const char* range = tl.renderRange
		? TF("Render range {0} \xE2\x80\x93 {1}", TimeText(c.m.demo, tl.renderIn, true), TimeText(c.m.demo, tl.renderOut, true))
		: nullptr;
	const float rw = range ? TextSize(FontRole::Small, range).x : 0.0f;
	TextIn(DL(), FontRole::Small, Rect(r.min.x + pad, r.min.y, r.max.x - pad - rw - S(16.0f), r.max.y), Ink::Faint, hint, 0.0f);
	if (range) TextIn(DL(), FontRole::Small, Rect(r.max.x - pad - rw, r.min.y, r.max.x - pad, r.max.y), Ink::Faint, range, 0.0f);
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
	const float tracksW = S(kTracksW);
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
	dl->AddLine(ImVec2(area.min.x, transport.max.y - 0.5f), ImVec2(area.max.x, transport.max.y - 0.5f), Wash(0x0d), 1.0f);

	// The tracks column's header and the ruler beside it.
	const Rect colHead(area.min.x, header.min.y, lanesX0, header.max.y);
	RowsButton(c, colHead);
	MagnetLine() = -1.0;
	{
		const char* vl = T("VALUE");
		const float vw = CaptionWidth(vl);
		Caption(dl, ImVec2(colHead.max.x - S(12.0f) - vw, colHead.min.y + S(7.0f)), Ink::Faint, vl);
	}
	dl->AddLine(ImVec2(area.min.x, header.max.y - 0.5f), ImVec2(area.max.x, header.max.y - 0.5f), Wash(0x0d), 1.0f);
	dl->AddLine(ImVec2(lanesX0 - 0.5f, header.min.y), ImVec2(lanesX0 - 0.5f, body.max.y), Wash(0x12), 1.0f);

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
	dl->AddLine(ImVec2(area.min.x, strip.min.y + 0.5f), ImVec2(area.max.x, strip.min.y + 0.5f), Wash(0x0d), 1.0f);
	{
		const DemoModel& d = c.m.demo;
		const char* label = Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", T("Whole demo"), TimeText(d, d.lastTick, false), T("drag to scroll"));
		TextIn(dl, FontRole::Small, Rect(area.min.x + S(12.0f), strip.min.y, lanesX0 - S(12.0f), strip.max.y), Ink::Faint, label, 0.0f);
		DemoStrip(c, Rect(lanesX0, strip.min.y, lanesX1, strip.max.y), v);
	}
	dl->AddLine(ImVec2(area.min.x, footer.min.y + 0.5f), ImVec2(area.max.x, footer.min.y + 0.5f), Wash(0x0d), 1.0f);
	Footer(c, footer, graph);
	SceneMenus(c, &v);
	g_view = v;
	(void)s;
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

	if (r) {
		Caption(dl, ImVec2(strip.min.x, strip.min.y), Ink::Muted, TF("Round {0}", r->number), 1.4f, FontRole::Tiny);
		const char* span = Fmt("%s \xE2\x80\x93 %s", TimeText(d, r->startTick, false), TimeText(d, r->endTick, false));
		const float sw = TextSize(FontRole::NumSmall, span).x;
		Text(dl, FontRole::NumSmall, ImVec2(strip.max.x - sw, strip.min.y - S(1.0f)), Ink::Muted, span);
	}
	const float trackY = strip.min.y + S(35.0f);
	dl->AddRectFilled(ImVec2(strip.min.x, trackY - S(2.0f)), ImVec2(strip.max.x, trackY + S(2.0f)), Wash(0x26), S(2.0f));

	dl->PushClipRect(strip.min, strip.max, true);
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
			EventMark(dl, d, e, ImVec2(v.X(e.tick), dotY), KillMarkRadius(c, d, e) * 0.9f);
		}
	for (size_t i = 0; i < p.keys.size(); ++i) {
		const bool sel = KeySelected(p, (int)i);
		const double t = p.keys[i].tick + (sel ? shift : 0);
		if (!v.Visible(t, S(6.0f))) continue;
		Diamond(dl, ImVec2(v.X(t), trackY), S(7.0f), sel ? Acc().base : Rgb(0xffffff));
	}
	dl->PopClipRect();
	// The playhead: a white line with a knob.
	if (v.Visible(ph)) {
		const float x = v.X(ph);
		dl->AddLine(ImVec2(x, dotY + S(1.0f)), ImVec2(x, strip.max.y - S(2.0f)), Rgb(0xffffff), S(2.0f));
		dl->AddCircleFilled(ImVec2(x, knobY), S(7.0f) + S(3.0f), Ink::OnFill);
		dl->AddCircleFilled(ImVec2(x, knobY), S(7.0f), Rgb(0xffffff));
	}

	// Press: a key selects it (and drags it); anywhere else scrubs the round.
	bool hov, held;
	ImGuiID iid;
	const bool pressed = Hit("slimstrip", strip, &hov, &held, &iid);
	const ImVec2 m = ImGui::GetIO().MousePos;
	int keyHit = -1;
	if (pressed || hov) {
		float best = S(7.0f);
		for (size_t i = 0; i < p.keys.size(); ++i) {
			const float dx = std::fabs(v.X(p.keys[i].tick) - m.x);
			if (dx <= best && std::fabs(m.y - trackY) <= S(10.0f)) { best = dx; keyHit = (int)i; }
		}
	}
	// The watched player's kills and deaths (the big marks) are buttons: a click goes to the moment.
	const DemoModel::Event* markHit = nullptr;
	if ((hov || pressed) && keyHit < 0 && std::fabs(m.y - dotY) <= S(8.0f) * KillMarkScale(c)) {
		markHit = EventNear(d, v, m.x, S(5.0f) * KillMarkScale(c));
		if (hov && markHit) Tooltip(EventText(*markHit));
		if (markHit && d.WatchedRole(*markHit) == 0) markHit = nullptr;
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
		} else if (b == 0) {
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
	if (alt) return key == ImGuiKey_LeftArrow || key == ImGuiKey_RightArrow;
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
