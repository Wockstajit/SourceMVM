// The timeline's Graph view: the camera path's curves for the row picked in the tracks column
// (Camera path: all seven channels; Position: x y z; Rotation: pitch yaw roll; Field of view: fov),
// each normalized to its own value range, with the keys, the Bezier handles of the selected keys,
// key drags (time and value), handle drags and box select. A native port of the TIMELINE dock's
// GRAPH mode (Panorama/GraphEditorJs.h: fitCamRange, segPts, handleEndpoint, dragKeys, the 'handle'
// gesture, selectMembers).
//
// While the graph model runs (TimelineModel::graphLive) every edit goes to it through
// `grapheditor ...`, as the old dock's did. Without it the curves are read from the camera keys and
// a drag commits on release through `camtl setval` / `camtl movekey`; handles need the graph model.
//
// The keyed scene settings and the camera shake draw over the same window and edit the same way: a
// scene key's drag and handles go out as `scenekeys graph ...` between editbegin and editend (one undo
// step), a shake key's value as `pathshake set`. A colour's curves move in time only; its value is
// picked in the tracks column.
//
// Engine-free.

#include "UiTimelineInternal.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Tl {

namespace {

using GKey = TimelineModel::GraphKey;
constexpr int kCh = TimelineModel::kChannels;

// A channel's value range, refitted between gestures and frozen during one, or the axis would move
// under the pointer (the old dock's `ranges`).
struct Range { double lo = 0.0, hi = 1.0; };
Range g_range[kCh];

// The keys as drawn this frame (a drag's preview applied), per channel. Reused: sized by the key
// count, never by the demo's length.
std::vector<GKey> g_keys[kCh];
std::vector<int> g_pick;       // box select: camera key indices
std::vector<int> g_pickCh;     // box select (graph model): ch, id pairs
std::vector<SceneKeyRef> g_curvePick; // a click's or a box's scene keys

double MinSpan(int ch) { return ch < 3 ? 50.0 : (ch < 6 ? 10.0 : 5.0); }

// The tick and value a key's handle ends at; span is the segment it reaches into.
struct HandleEnd { double t, v, span; };
HandleEnd HandleEndpoint(const std::vector<GKey>& keys, size_t i, int side, const View& v) {
	const GKey& k = keys[i];
	const double defSpan = v.Span() * 0.06;
	if (side > 0) {
		const double span = i + 1 < keys.size() ? keys[i + 1].tick - k.tick : defSpan;
		const double tx = k.out.active ? std::clamp(k.out.tx, 0.0, 1.0) : 1.0 / 3.0;
		return { k.tick + tx * span, k.value + (k.out.active ? k.out.dv : 0.0), span };
	}
	const double span = i > 0 ? k.tick - keys[i - 1].tick : defSpan;
	const double tx = k.in.active ? std::clamp(k.in.tx, 0.0, 1.0) : 1.0 / 3.0;
	return { k.tick - tx * span, k.value + (k.in.active ? k.in.dv : 0.0), span };
}

// The segment a..b as a cubic in (tick, value): the handles when either side has one, otherwise
// Catmull-Rom through the neighbours for a smooth path, a straight line for a linear one.
struct Seg { double t[4], v[4]; bool line; };
Seg SegPts(const std::vector<GKey>& keys, size_t i, bool smooth) {
	const GKey& a = keys[i];
	const GKey& b = keys[i + 1];
	const double dt = b.tick - a.tick;
	Seg s;
	s.t[0] = a.tick; s.v[0] = a.value;
	s.t[3] = b.tick; s.v[3] = b.value;
	s.line = false;
	if (a.out.active || b.in.active) {
		s.t[1] = a.tick + (a.out.active ? std::clamp(a.out.tx, 0.0, 1.0) : 1.0 / 3.0) * dt;
		s.v[1] = a.out.active ? a.value + a.out.dv : a.value + (b.value - a.value) / 3.0;
		s.t[2] = b.tick - (b.in.active ? std::clamp(b.in.tx, 0.0, 1.0) : 1.0 / 3.0) * dt;
		s.v[2] = b.in.active ? b.value + b.in.dv : b.value - (b.value - a.value) / 3.0;
		return s;
	}
	if (smooth && dt > 0.0) {
		const double lin = (b.value - a.value) / dt;
		const double ma = i > 0 && b.tick > keys[i - 1].tick ? (b.value - keys[i - 1].value) / (b.tick - keys[i - 1].tick) : lin;
		const double mb = i + 2 < keys.size() && keys[i + 2].tick > a.tick ? (keys[i + 2].value - a.value) / (keys[i + 2].tick - a.tick) : lin;
		s.t[1] = a.tick + dt / 3.0; s.v[1] = a.value + ma * dt / 3.0;
		s.t[2] = b.tick - dt / 3.0; s.v[2] = b.value - mb * dt / 3.0;
		return s;
	}
	s.line = true;
	s.t[1] = s.t[0]; s.v[1] = s.v[0];
	s.t[2] = s.t[3]; s.v[2] = s.v[3];
	return s;
}

double Bez(double a, double b, double c, double d, double u) {
	const double w = 1.0 - u;
	return w * w * w * a + 3.0 * w * w * u * b + 3.0 * w * u * u * c + u * u * u * d;
}

// Live 0ms drag readout pill on the foreground draw list (UiWidgets::Tooltip hides while a mouse
// button is held). Uses theme elevation tokens and tabular figures.
void GraphDragPill(ImVec2 anchor, const char* text) {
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

// Fits a channel's range around the keys/segments intersecting the visible [v.t0, v.t1] window
// (falling back to all keys when nothing intersects the window), never narrower than MinSpan.
void FitRange(int ch, const std::vector<GKey>& keys, bool smooth, const View& v, Range& out) {
	double a = 1e300, b = -1e300;
	auto take = [&](double x) { if (std::isfinite(x)) { a = std::min(a, x); b = std::max(b, x); } };
	auto scan = [&](bool visibleOnly) {
		for (size_t i = 0; i < keys.size(); ++i) {
			const bool keyIn = !visibleOnly || (keys[i].tick >= v.t0 && keys[i].tick <= v.t1);
			if (keyIn) {
				take(keys[i].value);
				if (keys[i].sel) {
					take(HandleEndpoint(keys, i, -1, v).v);
					take(HandleEndpoint(keys, i, 1, v).v);
				}
			}
			if (i + 1 < keys.size()) {
				const bool segIn = !visibleOnly || (keys[i + 1].tick >= v.t0 && keys[i].tick <= v.t1);
				if (!segIn) continue;
				const Seg s = SegPts(keys, i, smooth);
				if (s.line) {
					if (visibleOnly) {
						const double dt = s.t[3] - s.t[0];
						if (dt > 1e-9) {
							const double u0 = std::clamp((v.t0 - s.t[0]) / dt, 0.0, 1.0);
							const double u1 = std::clamp((v.t1 - s.t[0]) / dt, 0.0, 1.0);
							take(s.v[0] + (s.v[3] - s.v[0]) * u0);
							take(s.v[0] + (s.v[3] - s.v[0]) * u1);
						}
					}
				} else {
					for (int q = 1; q < 16; ++q) {
						const double u = q / 16.0;
						const double bt = Bez(s.t[0], s.t[1], s.t[2], s.t[3], u);
						if (!visibleOnly || (bt >= v.t0 && bt <= v.t1))
							take(Bez(s.v[0], s.v[1], s.v[2], s.v[3], u));
					}
				}
			}
		}
	};
	scan(true);
	if (a > b) scan(false);
	if (a > b) { a = b = 0.0; }
	const double mid = (a + b) * 0.5;
	const double span = std::max(b - a, MinSpan(ch));
	const double pad = span * 0.12;
	out.lo = mid - span * 0.5 - pad;
	out.hi = mid + span * 0.5 + pad;
}

bool PathKeySelected(const CameraPathModel& p, const GKey& k) {
	const int idx = KeyAtTick(p, (int)std::lround(k.tick));
	return idx >= 0 && KeySelected(p, idx);
}

// The Tracks menu's "Camera path": off hides all seven channels whatever the chips say.
bool& CamHidden(PanelCtx& c) { return c.Flag("tl.graph.hideCam", false); }

// The row's channels, and which of them show: the graph model's flags while it runs, else this
// view's own.
int RowState(PanelCtx& c, int row, int* chs, bool* visible) {
	const int n = RowChannels(row, chs);
	for (int ch = 0; ch < kCh; ++ch) {
		char key[24];
		std::snprintf(key, sizeof key, "tl.graph.hide%d", ch);
		visible[ch] = !CamHidden(c) && (c.m.timeline.graphLive ? c.m.timeline.channels[ch].visible : !c.Flag(key, false));
	}
	return n;
}

// ---- the other keyed values (TimelineModel::curves): the camera shake's two and the scene keys'.

using Curve = TimelineModel::Curve;
using SceneProp = SceneKeysModel::Property;

// Each curve's property, as an index into SceneKeysModel::props (-1: the shake's), refreshed every frame.
// A colour's curves are called "<id>.0" and so on.
std::vector<int> g_curveProp;

void MatchCurves(const PanelCtx& c) {
	const std::vector<Curve>& curves = c.m.timeline.curves;
	const std::vector<SceneProp>& props = c.m.sceneKeys.props;
	g_curveProp.assign(curves.size(), -1);
	for (size_t i = 0; i < curves.size(); ++i) {
		const std::string& id = curves[i].id;
		for (size_t q = 0; q < props.size(); ++q) {
			const SceneProp& p = props[q];
			if (p.keys.empty() || p.keys.size() != curves[i].keyTick.size() || id.compare(0, p.id.size(), p.id) != 0) continue;
			if (id.size() == p.id.size() || (p.components > 1 && id.size() == p.id.size() + 2 && id[p.id.size()] == '.')) { g_curveProp[i] = (int)q; break; }
		}
	}
}

const SceneProp* CurveProp(const PanelCtx& c, size_t i) {
	return i < g_curveProp.size() && g_curveProp[i] >= 0 ? &c.m.sceneKeys.props[(size_t)g_curveProp[i]] : nullptr;
}
// Its value can be dragged: a plain number, not a colour's part, a switch or a list.
bool Shapeable(const SceneProp& p) { return p.components == 1 && !p.Stepped() && p.kind != SceneKeysModel::Kind::Colour; }

HandleEnd SceneHandleEnd(const SceneProp& p, size_t i, int side, const View& v) {
	const SceneKeysModel::Key& k = p.keys[i];
	const SceneKeysModel::Handle& h = side > 0 ? k.out : k.in;
	const bool has = side > 0 ? i + 1 < p.keys.size() : i > 0;
	const double span = !has ? v.Span() * 0.06 : side > 0 ? p.keys[i + 1].tick - k.tick : k.tick - p.keys[i - 1].tick;
	const double tx = h.active ? std::clamp(h.tx, 0.0, 1.0) : 1.0 / 3.0;
	return { k.tick + (side > 0 ? tx : -tx) * span, k.value + (h.active ? h.dv : 0.0), span };
}

// Kept clear of the seven channel colours (kChannelColor), so a scene curve never reads as X or Yaw.
const ImU32 kCurvePalette[] = {
	Rgb(0xff8fc7), Rgb(0xe6e6e6), Rgb(0xc98d5a), Rgb(0x8fa3b8), Rgb(0xd4c4a0), Rgb(0xe07be0),
};

// The shake's two keep the old dock's colours; the rest take the palette in list order (the list is
// sorted by property id, so a curve keeps its colour while the same set is keyed, and the first six
// never share one).
ImU32 CurveColor(const Curve& cv, size_t index) {
	if (cv.id == "shake.intensity") return Rgb(0xffb347);
	if (cv.id == "shake.speed") return Rgb(0x80bdff);
	const size_t n = sizeof kCurvePalette / sizeof kCurvePalette[0];
	return kCurvePalette[(index >= 2 ? index - 2 : index) % n];
}

bool& CurveHidden(PanelCtx& c, const Curve& cv) {
	char key[160];
	std::snprintf(key, sizeof key, "tl.graph.hide.%s", cv.id.c_str());
	return c.Flag(key, false);
}

bool CurveShown(PanelCtx& c, const Curve& cv) { return !cv.keyTick.empty() && !CurveHidden(c, cv); }

void HideCurve(PanelCtx& c, const Curve& cv, bool hide) {
	CurveHidden(c, cv) = hide;
	if (hide) { ClearSceneSelection(c); ClearShakeSelection(); } // Del never takes a key you cannot see
}

// "Fog density", "Sun colour · Red" in the active language, into the text ring.
const char* CurveName(const Curve& cv) {
	return cv.part.empty() ? T(cv.label.c_str()) : Fmt("%s \xC2\xB7 %s", T(cv.label.c_str()), T(cv.part.c_str()));
}

// Each curve's value range, refitted between gestures like the camera channels' (by index into curves).
std::vector<Range> g_curveRange;

void FitCurve(const Curve& cv, const View& v, Range& out) {
	double a = 1e300, b = -1e300;
	auto take = [&](double x) { if (std::isfinite(x)) { a = std::min(a, x); b = std::max(b, x); } };
	for (size_t k = 0; k < cv.keyTick.size() && k < cv.keyValue.size(); ++k)
		if (cv.keyTick[k] >= v.t0 && cv.keyTick[k] <= v.t1) take(cv.keyValue[k]);
	for (size_t k = 0; k < cv.sampleTick.size() && k < cv.sampleValue.size(); ++k)
		if (cv.sampleTick[k] >= v.t0 && cv.sampleTick[k] <= v.t1) take(cv.sampleValue[k]);
	if (a > b) {
		for (double x : cv.keyValue) take(x);
		for (double x : cv.sampleValue) take(x);
	}
	if (a > b) { a = cv.lo; b = cv.hi; }
	const double mid = (a + b) * 0.5;
	const double span = std::max(b - a, std::max(1e-6, (cv.hi - cv.lo) * 0.02));
	const double pad = span * 0.12;
	out.lo = mid - span * 0.5 - pad;
	out.hi = mid + span * 0.5 + pad;
}

// The Tracks menu: every value the graph can draw, the camera path first, with a show/hide check.
// Values without keys are listed greyed, so you can see what could be graphed.
void TracksMenu(PanelCtx& c) {
	const ImGuiID id = ImHashStr("tl.graph.tracks");
	if (!ImGui::IsPopupOpen(id, ImGuiPopupFlags_None)) return;
	const std::vector<Curve>& curves = c.m.timeline.curves;
	static std::vector<MenuItem> items;
	static std::vector<std::string> names; // the labels outlive the text ring while the menu draws
	items.clear();
	names.clear();
	names.reserve(curves.size() * 2 + 4);
	float w = S(240.0f);
	auto widen = [&](const char* label, const char* hint) {
		const float hw = hint ? TextSize(FontRole::Small, hint).x + S(16.0f) : 0.0f;
		w = std::max(w, std::ceil(TextSize(FontRole::Body, label).x + hw + S(48.0f)));
	};
	MenuItem cap;
	cap.kind = MenuItem::Caption;
	cap.label = T("Show on the graph");
	items.push_back(cap);
	const bool camKeys = !c.m.timeline.channels[0].keys.empty();
	MenuItem cam;
	cam.label = T("Camera path");
	cam.check = !CamHidden(c);
	cam.keep = true;
	cam.id = 1;
	cam.hint = camKeys ? nullptr : T("No keys");
	widen(cam.label, cam.hint);
	items.push_back(cam);
	const std::string* group = nullptr;
	for (size_t i = 0; i < curves.size(); ++i) {
		const Curve& cv = curves[i];
		if (!group || *group != cv.group) {
			group = &cv.group;
			MenuItem g;
			g.kind = MenuItem::Caption;
			names.push_back(T(cv.group.c_str()));
			g.label = names.back().c_str();
			items.push_back(g);
		}
		MenuItem it;
		names.push_back(CurveName(cv));
		it.label = names.back().c_str();
		it.check = CurveShown(c, cv);
		it.enabled = !cv.keyTick.empty();
		it.hint = cv.keyTick.empty() ? T("No keys") : nullptr;
		it.keep = true;
		it.id = 100 + (int)i;
		widen(it.label, it.hint);
		items.push_back(it);
	}
	// names never reallocates past its reserve, so the labels above stay valid.
	int clicked = -1;
	if (BeginMenu(id, items.data(), (int)items.size(), w, &clicked)) EndMenu();
	if (clicked == 1) { bool& h = CamHidden(c); h = !h; }
	else if (clicked >= 100 && clicked - 100 < (int)curves.size()) HideCurve(c, curves[(size_t)(clicked - 100)], !CurveHidden(c, curves[(size_t)(clicked - 100)]));
}

// The legend's band along the top of the graph.
float LegendBottom(const Rect& r) { return r.min.y + S(5.0f) + S(22.0f); }

// The legend: one chip per channel of the row, its name and the live value, in the channel's colour.
// A click shows or hides the channel (Alt+Click solos it); overflow chips collapse into a clickable
// "+N" badge opening the Tracks menu instead of silently disappearing.
void Legend(PanelCtx& c, const Rect& r, const int* chs, int n, const bool* visible, float xLimit, const Rect& tracksBtn) {
	const TimelineModel& tl = c.m.timeline;
	const Surface& s = Surf();
	ImDrawList* dl = DL();
	float x = r.min.x + S(10.0f);
	const float y0 = r.min.y + S(5.0f), h = LegendBottom(r) - y0;
	const float moreReserve = S(42.0f);
	int overflow = 0;
	if (CamHidden(c)) n = 0; // the Tracks menu turned the camera path off: its chips go with it

	// Count total chips so we only reserve "+N" space when overflow could occur.
	int totalShownCurves = 0;
	for (const Curve& cv : tl.curves)
		if (CurveShown(c, cv)) ++totalShownCurves;

	for (int i = 0; i < n; ++i) {
		const int ch = chs[i];
		const int decimals = ch < 3 ? 0 : 1;
		const char* unit = ch < 3 ? "" : "\xC2\xB0";
		const char* name = T(kChannelName[ch]);
		const float nameW = TextSize(FontRole::Small, name).x;
		char value[48];
		std::snprintf(value, sizeof value, "%s", Num(tl.live[ch], decimals, unit));
		const float slotW = std::max(TextSize(FontRole::NumSmall, Num(ch < 3 ? -88888.0 : -8888.8, decimals, unit)).x,
			TextSize(FontRole::NumSmall, value).x);
		const float w = std::ceil(S(18.0f) + nameW + S(6.0f) + slotW + S(8.0f));
		const bool hasMoreAfter = (i + 1 < n) || totalShownCurves > 0;
		if (x + w > xLimit - (hasMoreAfter ? moreReserve : 0.0f)) { overflow += (n - i); break; }
		const Rect chip(x, y0, x + w, y0 + h);
		bool hov, held;
		ImGuiID iid;
		char id[16];
		std::snprintf(id, sizeof id, "legend%d", ch);
		if (Hit(id, chip, &hov, &held, &iid) && PressedButton() == 0) {
			if (ImGui::GetIO().KeyAlt && n > 1) {
				// Alt+Click solos this channel (or restores all channels in the row if already soloed).
				bool alreadySolo = visible[ch];
				for (int q = 0; q < n && alreadySolo; ++q)
					if (chs[q] != ch && visible[chs[q]]) alreadySolo = false;
				for (int q = 0; q < n; ++q) {
					const int c2 = chs[q];
					const bool wantOn = alreadySolo || c2 == ch;
					if (tl.graphLive) c.act.Run("mirv_filmmaker grapheditor chan %d %s", c2, wantOn ? "show" : "hide");
					else {
						char key[24];
						std::snprintf(key, sizeof key, "tl.graph.hide%d", c2);
						c.Flag(key, false) = !wantOn;
					}
				}
			} else if (tl.graphLive) c.act.Run("mirv_filmmaker grapheditor chan %d %s", ch, visible[ch] ? "hide" : "show");
			else {
				char key[24];
				std::snprintf(key, sizeof key, "tl.graph.hide%d", ch);
				bool& hidden = c.Flag(key, false);
				hidden = !hidden;
			}
		}
		if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		const bool on = visible[ch];
		dl->AddRectFilled(chip.min, chip.max, hov ? s.controlHover : Fade(s.field, 0.90f), h * 0.5f);
		dl->AddRect(chip.min, chip.max, on ? Fade(kChannelColor[ch], hov ? 0.55f : 0.25f) : s.lineFaint, h * 0.5f, 0, 1.0f);
		dl->AddCircleFilled(ImVec2(chip.min.x + S(10.0f), chip.Center().y), S(3.5f), on ? kChannelColor[ch] : Fade(kChannelColor[ch], 0.3f));
		const ImU32 ink = on ? Ink::Body : Ink::Faint;
		TextIn(dl, FontRole::Small, Rect(chip.min.x + S(18.0f), chip.min.y, chip.max.x, chip.max.y), ink, name, 0.0f);
		TextIn(dl, FontRole::NumSmall, Rect(chip.max.x - S(8.0f) - slotW, chip.min.y, chip.max.x - S(8.0f), chip.max.y), ink, value, 1.0f);
		if (hov) Tooltip(T(on ? TX("Hide this curve") : TX("Show this curve")));
		x += w + S(6.0f);
	}
	// The other curves shown: a chip each, its name in its colour's dot; a click hides it.
	const std::vector<Curve>& curves = tl.curves;
	int seenCurves = 0;
	for (size_t i = 0; i < curves.size(); ++i) {
		const Curve& cv = curves[i];
		if (!CurveShown(c, cv)) continue;
		++seenCurves;
		if (overflow > 0) { ++overflow; continue; }
		const char* name = CurveName(cv);
		const float w = std::ceil(S(18.0f) + TextSize(FontRole::Small, name).x + S(10.0f));
		const bool hasMoreAfter = seenCurves < totalShownCurves;
		if (x + w > xLimit - (hasMoreAfter ? moreReserve : 0.0f)) { ++overflow; continue; }
		const Rect chip(x, y0, x + w, y0 + h);
		bool hov, held;
		ImGuiID iid;
		ImGui::PushID((int)i);
		if (Hit("curvechip", chip, &hov, &held, &iid) && PressedButton() == 0) HideCurve(c, cv, true);
		ImGui::PopID();
		if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		const ImU32 col = CurveColor(cv, i);
		dl->AddRectFilled(chip.min, chip.max, hov ? s.controlHover : Fade(s.field, 0.90f), h * 0.5f);
		dl->AddRect(chip.min, chip.max, Fade(col, hov ? 0.55f : 0.25f), h * 0.5f, 0, 1.0f);
		dl->AddCircleFilled(ImVec2(chip.min.x + S(10.0f), chip.Center().y), S(3.5f), col);
		TextIn(dl, FontRole::Small, Rect(chip.min.x + S(18.0f), chip.min.y, chip.max.x, chip.max.y), Ink::Body, name, 0.0f);
		if (hov) Tooltip(T("Hide this curve"));
		x += w + S(6.0f);
	}
	if (overflow > 0) {
		const char* badge = Fmt("+%d", overflow);
		const float bw = std::ceil(TextSize(FontRole::NumSmall, badge).x + S(14.0f));
		if (x + bw <= xLimit) {
			const Rect chip(x, y0, x + bw, y0 + h);
			bool hov, held;
			ImGuiID iid;
			if (Hit("legendmore", chip, &hov, &held, &iid) && PressedButton() == 0)
				OpenMenuAt(ImHashStr("tl.graph.tracks"), ImVec2(tracksBtn.max.x - S(240.0f), tracksBtn.max.y + S(4.0f)));
			if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			dl->AddRectFilled(chip.min, chip.max, hov ? s.controlHover : s.well, h * 0.5f);
			dl->AddRect(chip.min, chip.max, s.controlLine, h * 0.5f, 0, 1.0f);
			TextIn(dl, FontRole::NumSmall, chip, Ink::Muted, badge, 0.5f);
			if (hov) Tooltip(T("Tracks"));
		}
	}
}

} // namespace

void GraphLegend(PanelCtx& c, const Rect& r, int row) {
	int chs[kCh];
	bool visible[kCh];
	const int n = RowState(c, row, chs, visible);
	ImDrawList* dl = DL();
	// "Tracks ▾" at the right end of the legend's band: opaque scrim keeps playhead from bleeding through.
	const char* label = T("Tracks");
	const float bw = MenuButtonWidth(label);
	const float y0 = r.min.y + S(5.0f);
	const Rect btn(r.max.x - S(10.0f) - bw, y0, r.max.x - S(10.0f), LegendBottom(r));
	dl->PushClipRect(r.min, r.max, true);
	Legend(c, r, chs, n, visible, btn.min.x - S(8.0f), btn);
	dl->AddRectFilled(btn.min, btn.max, Surf().well, S(Surf().controlRadius));
	if (MenuButton("tracks", btn, label)) OpenMenuAt(ImHashStr("tl.graph.tracks"), ImVec2(btn.max.x - S(240.0f), btn.max.y + S(4.0f)));
	Tooltip(T("Choose which keyed values the graph draws"));
	dl->PopClipRect();
	TracksMenu(c);
}

void GraphSceneKeys(PanelCtx& c, std::vector<SceneKeyRef>& out) {
	out.clear();
	MatchCurves(c);
	const std::vector<Curve>& curves = c.m.timeline.curves;
	for (size_t i = 0; i < curves.size(); ++i) {
		const SceneProp* p = CurveProp(c, i);
		if (!p || !CurveShown(c, curves[i])) continue;
		if (std::any_of(out.begin(), out.end(), [&](const SceneKeyRef& k) { return k.ch == p->channel; })) continue; // a colour's other part
		for (const SceneKeysModel::Key& k : p->keys) out.push_back({ p->channel, k.id, k.tick });
	}
}

void Graph(PanelCtx& c, const Rect& r, View& v, int row) {
	const DemoModel& d = c.m.demo;
	const CameraPathModel& p = c.m.path;
	const TimelineModel& tl = c.m.timeline;
	const Surface& s = Surf();
	const bool live = tl.graphLive;
	ImDrawList* dl = DL();
	Gesture& g = G();
	const ImGuiIO& io = ImGui::GetIO();
	const ImVec2 m = io.MousePos;

	int chs[kCh];
	bool visible[kCh];
	const int n = RowState(c, row, chs, visible);

	dl->PushClipRect(r.min, r.max, true);
	// The legend goes on top later (GraphLegend, after the playhead); its band stays clear here.
	const float legendBottom = LegendBottom(r);
	const Rect hitArea(r.min.x, legendBottom, r.max.x, r.max.y);
	// The value band under the legend.
	const float by0 = legendBottom + S(10.0f), by1 = r.max.y - S(10.0f);
	const float bh = std::max(S(20.0f), by1 - by0);

	// Subtle render-range work-area tint + ruler-synced vertical time gridlines + horizontal gridlines.
	const bool rangeDrag = g.type == Gesture::RangeIn || g.type == Gesture::RangeOut || g.type == Gesture::RangeMove;
	if (rangeDrag || (tl.renderRange && tl.renderOut > tl.renderIn)) {
		const int ra = rangeDrag ? g.r0 : tl.renderIn, rb = rangeDrag ? g.r1 : tl.renderOut;
		const float xa = std::clamp(v.X(ra), r.min.x, r.max.x), xb = std::clamp(v.X(rb), r.min.x, r.max.x);
		if (xb > xa) dl->AddRectFilled(ImVec2(xa, legendBottom), ImVec2(xb, r.max.y), Fade(kRangeGrey, 0.04f));
	}
	{
		const double rate = d.tickRate > 1.0 ? d.tickRate : 64.0;
		const double step = RulerStep(d, v);
		const double first = std::floor(((v.t0 - d.firstTick) / rate) / step) * step;
		for (int i = 0; i < 400; ++i) {
			const double t = d.firstTick + (first + step * (double)i) * rate;
			if (t > v.t1) break;
			if (t < v.t0) continue;
			const float x = std::floor(v.X(t)) + 0.5f;
			dl->AddLine(ImVec2(x, by0), ImVec2(x, by1), s.lineFaint, 1.0f);
		}
	}
	for (int q = 0; q <= 4; ++q) {
		const float y = std::floor(by0 + bh * (float)q / 4.0f) + 0.5f;
		const ImU32 gcol = q == 2 ? Wash(0x1c) : ((q == 0 || q == 4) ? s.line : s.lineFaint);
		dl->AddLine(ImVec2(r.min.x, y), ImVec2(r.max.x, y), gcol, S(1.0f));
	}

	// The keys as drawn: a camera-key drag (graph model off) shows its preview until the release.
	const bool previewKeys = !live && g.type == Gesture::GraphKeys && g.moved;
	const bool gestureRunning = g.type == Gesture::GraphKeys || g.type == Gesture::Handle || g.type == Gesture::SceneGraphKeys
		|| g.type == Gesture::SceneHandle || g.type == Gesture::ShakeValue;
	MatchCurves(c);
	bool anyKeys = false;
	for (int i = 0; i < n; ++i) {
		const int ch = chs[i];
		std::vector<GKey>& keys = g_keys[ch];
		keys = tl.channels[ch].keys; // reuses the capacity
		for (GKey& k : keys) {
			if (!live) k.sel = PathKeySelected(p, k);
			if (previewKeys && k.sel) {
				k.tick += g.dt;
				if (ch == g.ch) k.value += g.gdv;
			}
		}
		if (previewKeys && g.dt != 0)
			std::stable_sort(keys.begin(), keys.end(), [](const GKey& a, const GKey& b) { return a.tick < b.tick; });
		if (!gestureRunning) FitRange(ch, keys, p.smooth, v, g_range[ch]);
		anyKeys = anyKeys || !keys.empty();
	}
	auto Y = [&](int ch, double val) {
		const Range& rg = g_range[ch];
		const double span = rg.hi - rg.lo != 0.0 ? rg.hi - rg.lo : 1.0;
		return by0 + (float)(1.0 - (val - rg.lo) / span) * bh;
	};
	auto ValPerPx = [&](int ch) { return (g_range[ch].hi - g_range[ch].lo) / (double)bh; };

	// The other curves: ranges refit between gestures, as the channels'.
	const std::vector<Curve>& curves = tl.curves;
	if (g_curveRange.size() != curves.size()) g_curveRange.resize(curves.size());
	bool anyCurveKeys = false, anyShown = false;
	for (size_t i = 0; i < curves.size(); ++i) {
		anyCurveKeys = anyCurveKeys || !curves[i].keyTick.empty();
		if (!CurveShown(c, curves[i])) continue;
		anyShown = true;
		if (!gestureRunning) FitCurve(curves[i], v, g_curveRange[i]);
	}
	auto CY = [&](size_t i, double val) {
		const Range& rg = g_curveRange[i];
		const double span = rg.hi - rg.lo != 0.0 ? rg.hi - rg.lo : 1.0;
		return by0 + (float)(1.0 - (val - rg.lo) / span) * bh;
	};
	int visibleCamCount = 0, soleCamCh = -1;
	for (int i = 0; i < n; ++i)
		if (visible[chs[i]] && !g_keys[chs[i]].empty()) { ++visibleCamCount; soleCamCh = chs[i]; }
	int visibleCurveCount = 0, soleCurveIdx = -1;
	for (size_t i = 0; i < curves.size(); ++i)
		if (CurveShown(c, curves[i])) { ++visibleCurveCount; soleCurveIdx = (int)i; }
	const bool camShown = visibleCamCount > 0;

	// Actionable Empty & Zero-Filter Hidden Graph states (GAZE-05): inline CTA inside the empty canvas.
	if (!anyKeys && !anyCurveKeys) {
		const float cyMid = (by0 + by1) * 0.5f;
		const char* msg = T("Nothing is keyed yet: add a camera key, or key a setting in Scene keys");
		const float bw = ButtonWidth(T("Add camera key")), bhBtn = S(26.0f);
		const bool roomForBtn = bh >= S(62.0f);
		TextIn(dl, FontRole::Body, Rect(r.min.x + S(16.0f), roomForBtn ? cyMid - S(26.0f) : by0, r.max.x - S(16.0f), roomForBtn ? cyMid - S(4.0f) : by1),
			Ink::Muted, msg, 0.5f);
		if (roomForBtn) {
			const Rect btnR(r.Center().x - bw * 0.5f, cyMid + S(2.0f), r.Center().x + bw * 0.5f, cyMid + S(2.0f) + bhBtn);
			if (Button("graph_addkey", btnR, T("Add camera key"), ButtonKind::Toggled, d.loaded))
				PlaceCameraKey(c, (int)std::lround(PlayheadTick(c)), Then::Nothing, ImVec2());
		}
	} else if (!camShown && !anyShown) {
		const float cyMid = (by0 + by1) * 0.5f;
		const float bw = ButtonWidth(T("Show all")), bhBtn = S(26.0f);
		const bool roomForBtn = bh >= S(62.0f);
		TextIn(dl, FontRole::Body, Rect(r.min.x + S(16.0f), roomForBtn ? cyMid - S(26.0f) : by0, r.max.x - S(16.0f), roomForBtn ? cyMid - S(4.0f) : by1),
			Ink::Muted, T("Pick what to show in Tracks"), 0.5f);
		if (roomForBtn) {
			const Rect btnR(r.Center().x - bw * 0.5f, cyMid + S(2.0f), r.Center().x + bw * 0.5f, cyMid + S(2.0f) + bhBtn);
			if (Button("graph_showall", btnR, T("Show all"), ButtonKind::Toggled)) {
				CamHidden(c) = false;
				for (int i = 0; i < n; ++i) {
					if (live) c.act.Run("mirv_filmmaker grapheditor chan %d show", chs[i]);
					else {
						char key[24];
						std::snprintf(key, sizeof key, "tl.graph.hide%d", chs[i]);
						c.Flag(key, false) = false;
					}
				}
				for (const Curve& cv : curves)
					if (!cv.keyTick.empty()) CurveHidden(c, cv) = false;
			}
		}
	}

	// ---- Pre-draw hover detection (nearest key or handle within S(11px)) so BOTH camera and scene
	// curves get active-curve emphasis, hot key/handle highlights, and Y-axis scale labels on the same frame!
	struct Pick { int ch = -1; int i = -1; int side = 0; };
	const bool inBand = hitArea.Contains(m) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
	Pick hover;
	if (inBand && g.type == Gesture::None) {
		float best = S(11.0f);
		for (int i = 0; i < n; ++i) {
			const int ch = chs[i];
			if (!visible[ch]) continue;
			const std::vector<GKey>& keys = g_keys[ch];
			for (size_t k = 0; k < keys.size(); ++k) {
				if (!v.Visible(keys[k].tick, S(60.0f))) continue;
				if (live && keys[k].sel)
					for (int side = -1; side <= 1; side += 2) {
						if ((side < 0 && k == 0) || (side > 0 && k + 1 == keys.size())) continue;
						const HandleEnd e = HandleEndpoint(keys, k, side, v);
						const float dx = v.X(e.t) - m.x, dy = Y(ch, e.v) - m.y;
						const float dd = std::sqrt(dx * dx + dy * dy);
						if (dd <= best) { best = dd; hover = { ch, (int)k, side }; }
					}
				const float dx = v.X(keys[k].tick) - m.x, dy = Y(ch, keys[k].value) - m.y;
				const float dd = std::sqrt(dx * dx + dy * dy);
				if (dd < best || (dd <= best && hover.side != 0)) { best = dd; hover = { ch, (int)k, 0 }; }
			}
		}
	}

	int curveHover = -1, curveSide = 0;
	size_t curveHoverKey = 0;
	if (inBand && g.type == Gesture::None && hover.ch < 0) {
		float best = S(11.0f);
		for (size_t i = 0; i < curves.size(); ++i) {
			const Curve& cv = curves[i];
			if (!CurveShown(c, cv)) continue;
			const SceneProp* pr = CurveProp(c, i);
			for (size_t k = 0; k < cv.keyTick.size(); ++k) {
				if (!v.Visible(cv.keyTick[k], S(60.0f))) continue;
				if (pr && pr->keys[k].sel && Shapeable(*pr))
					for (int side = -1; side <= 1; side += 2) {
						if ((side < 0 && k == 0) || (side > 0 && k + 1 == pr->keys.size())) continue;
						const HandleEnd e = SceneHandleEnd(*pr, k, side, v);
						const float dx = v.X(e.t) - m.x, dy = CY(i, e.v) - m.y;
						const float dd = std::sqrt(dx * dx + dy * dy);
						if (dd <= best) { best = dd; curveHover = (int)i; curveHoverKey = k; curveSide = side; }
					}
				const float dx = v.X(cv.keyTick[k]) - m.x, dy = CY(i, cv.keyValue[k]) - m.y;
				const float dd = std::sqrt(dx * dx + dy * dy);
				if (dd < best || (dd <= best && curveSide != 0)) { best = dd; curveHover = (int)i; curveHoverKey = k; curveSide = 0; }
			}
		}
	}

	// Active focus curve/channel for emphasis & Y-axis value scale readouts.
	const int focusCamCh = (g.type == Gesture::GraphKeys || g.type == Gesture::Handle) ? g.ch : hover.ch;
	const int focusCurveIdx = (g.type == Gesture::SceneGraphKeys || g.type == Gesture::SceneHandle || g.type == Gesture::ShakeValue)
		? g.ch : curveHover;
	const bool anyFocus = focusCamCh >= 0 || focusCurveIdx >= 0;
	const ImU32 darkHalo = Fade(Ink::OnFill, 0.58f);

	// ---- Pass 1: Scene/shake curve polylines (under camera curves, with active emphasis + contrast halo).
	static std::vector<ImVec2> poly;
	for (size_t i = 0; i < curves.size(); ++i) {
		const Curve& cv = curves[i];
		if (!CurveShown(c, cv)) continue;
		const bool focused = (int)i == focusCurveIdx;
		const ImU32 col = anyFocus && !focused ? Fade(CurveColor(cv, i), 0.50f) : CurveColor(cv, i);
		const float cThick = S(focused ? 2.3f : 1.6f);
		poly.clear();
		auto flush = [&]() {
			if (poly.size() >= 2) {
				if (focused) dl->AddPolyline(poly.data(), (int)poly.size(), darkHalo, 0, cThick + S(2.0f));
				dl->AddPolyline(poly.data(), (int)poly.size(), col, 0, cThick);
			}
			poly.clear();
		};
		for (size_t k = 0; k < cv.sampleTick.size(); ++k) {
			const double t = cv.sampleTick[k];
			const double val = cv.sampleValue[k];
			if (!std::isfinite(val)) { flush(); continue; }
			const bool nextIn = (k + 1 < cv.sampleTick.size()) && std::isfinite(cv.sampleValue[k + 1]) && cv.sampleTick[k + 1] >= v.t0;
			const bool prevIn = (k > 0) && std::isfinite(cv.sampleValue[k - 1]) && cv.sampleTick[k - 1] <= v.t1;
			if ((t < v.t0 && !nextIn) || (t > v.t1 && !prevIn)) { flush(); continue; }
			poly.push_back(ImVec2(v.X(t), CY(i, val)));
		}
		flush();
	}

	// ---- Pass 2: Camera curves (unfocused channels first, focused channel on top with contrast halo).
	for (int pass = 0; pass < 2; ++pass) {
		for (int i = 0; i < n; ++i) {
			const int ch = chs[i];
			if (!visible[ch]) continue;
			const bool focused = ch == focusCamCh;
			if (focused != (pass == 1)) continue;
			const std::vector<GKey>& keys = g_keys[ch];
			if (keys.empty()) continue;
			const ImU32 baseCol = kChannelColor[ch];
			const ImU32 col = anyFocus && !focused ? Fade(baseCol, 0.50f) : baseCol;
			const float thick = S(focused ? 2.4f : 1.6f);
			// Before the first key and after the last the value holds.
			const float yFirst = Y(ch, keys.front().value), yLast = Y(ch, keys.back().value);
			if (v.X(keys.front().tick) > v.x0) dl->AddLine(ImVec2(v.x0, yFirst), ImVec2(v.X(keys.front().tick), yFirst), Fade(col, 0.35f), S(1.0f));
			if (v.X(keys.back().tick) < v.x1) dl->AddLine(ImVec2(v.X(keys.back().tick), yLast), ImVec2(v.x1, yLast), Fade(col, 0.35f), S(1.0f));
			for (size_t k = 0; k + 1 < keys.size(); ++k) {
				if (keys[k + 1].tick < v.t0 || keys[k].tick > v.t1) continue;
				const Seg sg = SegPts(keys, k, p.smooth);
				const ImVec2 p0(v.X(sg.t[0]), Y(ch, sg.v[0])), p3(v.X(sg.t[3]), Y(ch, sg.v[3]));
				if (sg.line) {
					if (focused) dl->AddLine(p0, p3, darkHalo, thick + S(2.0f));
					dl->AddLine(p0, p3, col, thick);
				} else {
					const ImVec2 c1(v.X(sg.t[1]), Y(ch, sg.v[1])), c2(v.X(sg.t[2]), Y(ch, sg.v[2]));
					if (focused) dl->AddBezierCubic(p0, c1, c2, p3, darkHalo, thick + S(2.0f));
					dl->AddBezierCubic(p0, c1, c2, p3, col, thick);
				}
			}
		}
	}

	// Axis-lock crosshair guides during constrained key drags or level-handle Shift drags.
	if ((g.type == Gesture::GraphKeys || g.type == Gesture::SceneGraphKeys) && g.moved) {
		if (io.KeyCtrl && !io.KeyShift) {
			const float lx = std::floor(v.X(g.tick)) + 0.5f;
			dl->AddLine(ImVec2(lx, by0), ImVec2(lx, by1), Fade(Acc().base, 0.55f), S(1.0f));
		} else if (io.KeyShift && !io.KeyCtrl) {
			const float ly = std::floor(m.y) + 0.5f;
			dl->AddLine(ImVec2(r.min.x, ly), ImVec2(r.max.x, ly), Fade(Acc().base, 0.45f), S(1.0f));
		}
	}

	// Distinct Bezier handle glyph: crisp stem + dark-core ring so handles never read like scene key dots.
	auto drawHandle = [&](ImVec2 at, ImVec2 h, ImU32 col, bool hot) {
		const float hr = S(hot ? 4.5f : 3.5f);
		dl->AddLine(at, h, hot ? Fade(Ink::Strong, 0.90f) : Fade(Ink::Strong, 0.60f), S(hot ? 1.5f : 1.25f));
		dl->AddCircleFilled(h, hr + S(0.8f), darkHalo, 12);
		dl->AddCircleFilled(h, hr, hot ? Ink::Strong : Ink::OnFill, 12);
		dl->AddCircle(h, hr, col, 12, S(hot ? 2.0f : 1.6f));
	};

	// ---- Pass 3: Scene & shake keys + handles ON TOP of all curves, with full hover highlight!
	for (size_t i = 0; i < curves.size(); ++i) {
		const Curve& cv = curves[i];
		if (!CurveShown(c, cv)) continue;
		const ImU32 col = CurveColor(cv, i);
		const SceneProp* pr = CurveProp(c, i);
		for (size_t k = 0; k < cv.keyTick.size(); ++k) {
			if (!v.Visible(cv.keyTick[k], S(60.0f))) continue;
			const ImVec2 at(v.X(cv.keyTick[k]), CY(i, cv.keyValue[k]));
			const bool sel = pr ? pr->keys[k].sel : ShakeSelected((int)std::lround(cv.keyTick[k]));
			if (sel && pr && Shapeable(*pr))
				for (int side = -1; side <= 1; side += 2) {
					if ((side < 0 && k == 0) || (side > 0 && k + 1 == pr->keys.size())) continue;
					const HandleEnd e = SceneHandleEnd(*pr, k, side, v);
					const ImVec2 h(v.X(e.t), CY(i, e.v));
					const bool hotH = curveHover == (int)i && curveHoverKey == k && curveSide == side;
					drawHandle(at, h, col, hotH);
				}
			const bool hotK = curveHover == (int)i && curveHoverKey == k && curveSide == 0;
			const float kr = S((sel ? 4.5f : 3.5f) + (hotK ? 1.2f : 0.0f));
			dl->AddCircleFilled(at, kr + S(1.0f), darkHalo, 12);
			dl->AddCircleFilled(at, kr, sel ? Ink::Strong : col, 12);
			dl->AddCircle(at, kr, sel ? col : (hotK ? Ink::Strong : Ink::OnFill), 12, S(sel || hotK ? 1.5f : 1.0f));
		}
	}

	// ---- Pass 4: Camera keys + handles + pending async camera key ghost ON TOP.
	{
		const int pend = PendingPlaceTick();
		if (pend >= 0 && v.Visible(pend)) {
			const float px = std::floor(v.X(pend)) + 0.5f;
			const float pulse = CurrentScope().reducedMotion ? 0.70f : 0.45f + 0.35f * std::sin((float)ImGui::GetTime() * 6.0f);
			dl->AddLine(ImVec2(px, by0), ImVec2(px, by1), Fade(Acc().base, pulse), S(1.5f));
		}
	}
	const float ks = S(4.0f);
	for (int i = 0; i < n; ++i) {
		const int ch = chs[i];
		if (!visible[ch]) continue;
		const std::vector<GKey>& keys = g_keys[ch];
		const ImU32 col = kChannelColor[ch];
		for (size_t k = 0; k < keys.size(); ++k) {
			const GKey& key = keys[k];
			if (!v.Visible(key.tick, S(60.0f))) continue;
			const ImVec2 at(v.X(key.tick), Y(ch, key.value));
			if (live && key.sel)
				for (int side = -1; side <= 1; side += 2) {
					if ((side < 0 && k == 0) || (side > 0 && k + 1 == keys.size())) continue;
					const HandleEnd e = HandleEndpoint(keys, k, side, v);
					const ImVec2 h(v.X(e.t), Y(ch, e.v));
					const bool hot = hover.ch == ch && hover.i == (int)k && hover.side == side;
					drawHandle(at, h, col, hot);
				}
			const bool hot = hover.ch == ch && hover.i == (int)k && hover.side == 0;
			const float e = hot ? ks + S(1.2f) : ks;
			dl->AddRectFilled(ImVec2(at.x - e - S(1.0f), at.y - e - S(1.0f)), ImVec2(at.x + e + S(1.0f), at.y + e + S(1.0f)), darkHalo, S(1.5f));
			dl->AddRectFilled(ImVec2(at.x - e, at.y - e), ImVec2(at.x + e, at.y + e), key.sel ? Ink::Strong : col, S(1.0f));
			dl->AddRect(ImVec2(at.x - e, at.y - e), ImVec2(at.x + e, at.y + e), key.sel ? col : (hot ? Ink::Strong : Ink::OnFill), S(1.0f), 0, S(1.2f));
		}
	}

	// ---- Y-axis scale readout pill along left edge when a single curve is focused or sole visible.
	{
		const int axisCam = focusCamCh >= 0 ? focusCamCh : (visibleCamCount == 1 && visibleCurveCount == 0 ? soleCamCh : -1);
		const int axisCurve = axisCam < 0 ? (focusCurveIdx >= 0 ? focusCurveIdx : (visibleCamCount == 0 && visibleCurveCount == 1 ? soleCurveIdx : -1)) : -1;
		if (axisCam >= 0 || axisCurve >= 0) {
			const Range& rg = axisCam >= 0 ? g_range[axisCam] : g_curveRange[(size_t)axisCurve];
			const ImU32 acol = axisCam >= 0 ? kChannelColor[axisCam] : CurveColor(curves[(size_t)axisCurve], (size_t)axisCurve);
			const int dec = axisCam >= 0 ? (axisCam < 3 ? 0 : 1) : ((curves[(size_t)axisCurve].hi - curves[(size_t)axisCurve].lo) > 20.0 ? 0 : 2);
			const char* unit = (axisCam >= 3) ? "\xC2\xB0" : "";
			const double vals[3] = { rg.hi, (rg.lo + rg.hi) * 0.5, rg.lo };
			const float ys[3] = { by0, by0 + bh * 0.5f, by1 };
			for (int q = 0; q < 3; ++q) {
				if (q == 1 && bh < S(58.0f)) continue;
				const char* txt = Num(vals[q], dec, unit);
				const ImVec2 tsz = TextSize(FontRole::NumSmall, txt);
				const float py = std::clamp(ys[q] - tsz.y * 0.5f, by0 - S(4.0f), by1 - tsz.y + S(4.0f));
				const Rect pill(r.min.x + S(5.0f), py - S(1.0f), r.min.x + S(5.0f) + tsz.x + S(8.0f), py + tsz.y + S(1.0f));
				dl->AddRectFilled(pill.min, pill.max, Fade(s.well, 0.82f), S(3.0f));
				TextIn(dl, FontRole::NumSmall, pill, Fade(acol, 0.90f), txt, 0.5f);
			}
		}
	}

	DrawBox(hitArea);
	dl->PopClipRect();

	// ---- input: one hit target over the graph, under the legend's band (the chips have their own).
	bool hov, held;
	ImGuiID iid;
	// The scene property whose curve runs under the pointer, between its keys.
	auto curveUnder = [&]() -> const SceneProp* {
		for (size_t i = 0; i < curves.size(); ++i) {
			const Curve& cv = curves[i];
			const SceneProp* pr = CurveProp(c, i);
			if (!pr || !CurveShown(c, cv)) continue;
			for (size_t k = 0; k + 1 < cv.sampleTick.size(); ++k) {
				const float x0 = v.X(cv.sampleTick[k]), x1 = v.X(cv.sampleTick[k + 1]);
				if (m.x < x0 || m.x > x1 || x1 <= x0) continue;
				const float f = (m.x - x0) / (x1 - x0);
				const float y = CY(i, cv.sampleValue[k]) * (1.0f - f) + CY(i, cv.sampleValue[k + 1]) * f;
				if (std::fabs(y - m.y) <= S(6.0f)) return pr;
			}
		}
		return nullptr;
	};
	auto curveValPerPx = [&](int i) { return (g_curveRange[(size_t)i].hi - g_curveRange[(size_t)i].lo) / (double)bh; };
	const bool pressed = Hit("graph", hitArea, &hov, &held, &iid);

	// Hover cursors & tooltips evaluated AFTER Hit("graph") so IsItemHovered() matches "graph".
	if (hov && !held && g.type == Gesture::None) {
		if (hover.ch >= 0) {
			ImGui::SetMouseCursor(hover.side != 0 ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_Hand);
			const GKey& k = g_keys[hover.ch][(size_t)hover.i];
			const int decimals = hover.ch < 3 ? 1 : 2;
			if (hover.side == 0)
				Tooltip(Fmt("%s %s \xC2\xB7 %s \xC2\xB7 %s", T(kChannelName[hover.ch]),
					Num(k.value, decimals, hover.ch < 3 ? "" : "\xC2\xB0"),
					TimeText(d, k.tick, true), TF("tick {0}", (int)std::lround(k.tick))));
			else
				Tooltip(Fmt("%s \xC2\xB7 %s", T(kChannelName[hover.ch]), T("Select, or drag a handle")));
		} else if (curveHover >= 0) {
			ImGui::SetMouseCursor(curveSide != 0 ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_Hand);
			const Curve& cv = curves[(size_t)curveHover];
			if (curveSide == 0) {
				const double val = cv.keyValue[curveHoverKey];
				const double range = cv.hi - cv.lo;
				Tooltip(Fmt("%s %s \xC2\xB7 %s \xC2\xB7 %s", CurveName(cv), Num(val, range > 20.0 ? 0 : 2),
					TimeText(d, cv.keyTick[curveHoverKey], true), TF("tick {0}", (int)std::lround(cv.keyTick[curveHoverKey]))));
			} else {
				Tooltip(Fmt("%s \xC2\xB7 %s", CurveName(cv), T("Select, or drag a handle")));
			}
		}
	}

	if (pressed) {
		const int b = PressedButton();
		if (b == 2) {
			Gesture& ng = Begin(Gesture::Pan, iid);
			ng.t0 = v.t0;
			ng.t1 = v.t1;
			ng.key = 2; // the middle button: its click clears nothing
		} else if (hover.ch >= 0) {
			const GKey& k = g_keys[hover.ch][(size_t)hover.i];
			const int idx = KeyAtTick(p, (int)std::lround(k.tick));
			const bool add = AddKeyHeld();
			if (b == 1) {
				// The camera key menu for the key's camera key.
				if (live && !k.sel) c.act.Run("mirv_filmmaker grapheditor select %d %d", hover.ch, k.id);
				if (idx >= 0) {
					if (!KeySelected(p, idx)) SelectKey(c, idx, false);
					OpenKeyMenu(idx, m);
				}
			} else if (hover.side != 0 && live) {
				c.act.Run("mirv_filmmaker grapheditor editbegin");
				Gesture& ng = Begin(Gesture::Handle, iid);
				ng.ch = hover.ch;
				ng.id = k.id;
				ng.side = hover.side;
				ng.gdt = -1.0; // the last tx sent
			} else {
				const bool already = k.sel;
				if (!add && !already) { ClearSceneSelection(c); ClearShakeSelection(); }
				if (live) {
					if (!already || add) c.act.Run("mirv_filmmaker grapheditor select %d %d%s", hover.ch, k.id, add ? " add" : "");
				} else if (idx >= 0 && (!already || add)) {
					SelectKey(c, idx, add);
				}
				Gesture& ng = Begin(Gesture::GraphKeys, iid);
				ng.ch = hover.ch;
				ng.id = k.id;
				ng.key = idx;
				ng.tick = k.tick;
				ng.narrow = already && !add;
				if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) SeekTo(c, k.tick);
			}
		} else if (curveHover >= 0) {
			const SceneProp* pr = CurveProp(c, (size_t)curveHover);
			const int tick = (int)std::lround(curves[(size_t)curveHover].keyTick[curveHoverKey]);
			const bool add = AddKeyHeld();
			if (!pr) {
				// A shake key: up is stronger or faster, its time is its camera key's.
				if (b == 1) OpenShakeMenu(tick, m);
				else if (const TimelineModel::Shake* sh = tl.ShakeAt(tick)) {
					if (!add && !ShakeSelected(tick)) ClearSelection(c);
					if (add || !ShakeSelected(tick)) SelectShake(tick, add);
					Gesture& ng = Begin(Gesture::ShakeValue, iid);
					ng.tick = tick;
					ng.key = curves[(size_t)curveHover].id == "shake.speed" ? 1 : 0;
					ng.r0 = ng.r1 = ng.key == 1 ? sh->speed : sh->intensity;
					ng.ch = curveHover;
				}
			} else {
				const SceneKeysModel::Key& k = pr->keys[curveHoverKey];
				g_curvePick.assign(1, SceneKeyRef{ pr->channel, k.id, k.tick });
				if (b == 0 && add && curveSide == 0) SelectSceneKeys(c, g_curvePick, k.sel ? SelMode::Remove : SelMode::Add);
				else if (!k.sel) { ClearSelection(c); SelectSceneKeys(c, g_curvePick, SelMode::Replace); }
				if (b == 1) {
					SceneRow sr;
					sr.kind = pr->object >= 0 ? SceneRow::Part : SceneRow::Property;
					sr.first = g_curveProp[(size_t)curveHover];
					sr.object = pr->object;
					OpenSceneMenu(c.m.sceneKeys, &sr, k.tick, true, m);
				} else if (curveSide != 0) {
					c.act.Run("mirv_filmmaker scenekeys editbegin");
					Gesture& ng = Begin(Gesture::SceneHandle, iid);
					ng.ch = curveHover;
					ng.id = k.id;
					ng.side = curveSide;
					ng.gdt = -1.0; // the last tx sent
				} else if (!(add && k.sel)) {
					Gesture& ng = Begin(Gesture::SceneGraphKeys, iid);
					ng.ch = curveHover;
					ng.id = k.id;
					ng.tick = k.tick;
					ng.narrow = !add;
					if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) SeekTo(c, k.tick);
				}
			}
		} else if (b == 1) {
			OpenEmptyMenu((int)std::lround(SnapTick(tl, v, v.T(m.x))), m);
		} else {
			const SceneProp* under = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) ? curveUnder() : nullptr;
			if (under) {
				// On a scene curve: a key there, with the value the curve has.
				ClearSelection(c);
				c.act.Run("mirv_filmmaker scenekeys graphadd %s %d", under->id.c_str(), (int)std::lround(SnapTick(tl, v, v.T(m.x))));
			} else if (b == 0 && io.KeyAlt) {
				// Trackpad-friendly pan fallback: Alt+Left-Drag on empty space pans without clearing selection.
				Gesture& ng = Begin(Gesture::Pan, iid);
				ng.t0 = v.t0;
				ng.t1 = v.t1;
				ng.key = 2;
			} else {
				// Empty space: a drag draws a selection box (Shift or Ctrl adds), a click clears, as in the lanes.
				Gesture& ng = Begin(Gesture::Box, iid);
				ng.add = AddKeyHeld();
				ng.t0 = v.T(m.x);
			}
		}
	}

	if (Owns(iid) && held) {
		Gesture& gg = G();
		if (gg.type == Gesture::GraphKeys && Moved(gg)) {
			const bool lockTime = io.KeyCtrl && !io.KeyShift;   // Ctrl: value-only drag (dt = 0)
			const bool lockValue = io.KeyShift && !io.KeyCtrl;  // Shift: timing-only drag (dv frozen)
			ImGui::SetMouseCursor(lockTime ? ImGuiMouseCursor_ResizeNS : (lockValue ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeAll));
			if (!lockTime && EdgeScrollView(c, v, m.x)) StoreView(c, v);
			const double raw = v.T(std::clamp(m.x, v.x0, v.x1)) - v.T(gg.start.x);
			double dt = lockTime ? 0.0 : (MagnetTick(c, v, gg.tick + raw, false) - gg.tick);
			const double vpp = ValPerPx(gg.ch);
			if (lockValue) gg.start.y = m.y + (float)(gg.gdv / (vpp != 0.0 ? vpp : 1.0));
			const double dv = -(double)(m.y - gg.start.y) * vpp;
			if (live) {
				dt = std::round(dt * 1000.0) / 1000.0;
				if (gg.lastTick < 0.0) { c.act.Run("mirv_filmmaker grapheditor editbegin"); gg.lastTick = 0.0; }
				if (dt != gg.gdt || std::fabs(dv - gg.gdv) > 1e-6) {
					c.act.Run("mirv_filmmaker grapheditor movesel %.3f %.3f", dt - gg.gdt, dv - gg.gdv);
					gg.gdt = dt;
					gg.gdv = dv;
				}
			} else {
				gg.dt = lockTime ? 0 : ClampKeyShift(p, d.firstTick, (int)std::lround(dt));
				gg.gdv = dv;
			}
			// Live drag readout right by the cursor (value, time, tick, and delta).
			double curVal = 0.0, curTick = gg.tick + (live ? gg.gdt : (double)gg.dt);
			for (const GKey& k : g_keys[gg.ch])
				if (k.id == gg.id) { curVal = k.value; curTick = k.tick; break; }
			const int decimals = gg.ch < 3 ? 1 : 2;
			const int dti = (int)std::lround(curTick - gg.tick);
			GraphDragPill(m, Fmt("%s %s \xC2\xB7 %s \xC2\xB7 %s (%s%d)", T(kChannelName[gg.ch]),
				Num(curVal, decimals, gg.ch < 3 ? "" : "\xC2\xB0"),
				TimeText(d, curTick, true), TF("tick {0}", (int)std::lround(curTick)),
				dti < 0 ? "\xE2\x88\x92" : "+", std::abs(dti)));
		} else if (gg.type == Gesture::Handle && Moved(gg)) {
			ImGui::SetMouseCursor(io.KeyShift ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeAll);
			if (EdgeScrollView(c, v, m.x)) StoreView(c, v);
			const std::vector<GKey>& keys = g_keys[gg.ch];
			size_t ki = keys.size();
			for (size_t k = 0; k < keys.size(); ++k)
				if (keys[k].id == gg.id) { ki = k; break; }
			if (ki < keys.size()) {
				const GKey& k = keys[ki];
				const HandleEnd e = HandleEndpoint(keys, ki, gg.side, v);
				const double span = e.span > 1e-9 ? e.span : 1.0;
				const double th = v.T(m.x);
				const double vh = g_range[gg.ch].lo + (1.0 - (double)(m.y - by0) / (double)bh) * (g_range[gg.ch].hi - g_range[gg.ch].lo);
				double tx = std::clamp(gg.side > 0 ? (th - k.tick) / span : (k.tick - th) / span, 0.0, 1.0);
				double dv = io.KeyShift ? 0.0 : vh - k.value; // Shift straightens: level with its key
				// Keep the handle outside the key's square, or it could not be grabbed again.
				const double spanPx = span / v.Span() * (double)(v.x1 - v.x0);
				const double hpx = tx * spanPx, vpx = dv / ValPerPx(gg.ch);
				const double dist = std::sqrt(hpx * hpx + vpx * vpx), minPx = (double)S(15.0f);
				if (dist < minPx) {
					if (dist < 1e-3) { tx = std::clamp(minPx / (spanPx > 0.0 ? spanPx : 1.0), 0.0, 1.0); dv = 0.0; }
					else { const double sc = minPx / dist; tx = std::clamp(tx * sc, 0.0, 1.0); dv *= sc; }
				}
				tx = std::round(tx * 1000.0) / 1000.0;
				dv = std::round(dv * 1000.0) / 1000.0;
				if (tx != gg.gdt || dv != gg.gdv) {
					c.act.Run("mirv_filmmaker grapheditor handle %d %d %s %.3f %.3f 0", gg.ch, gg.id, gg.side > 0 ? "right" : "left", tx, dv);
					gg.gdt = tx;
					gg.gdv = dv;
				}
				const int decimals = gg.ch < 3 ? 1 : 2;
				GraphDragPill(m, Fmt("%s \xC2\xB7 %d%% \xC2\xB7 %s", T(kChannelName[gg.ch]),
					(int)std::lround(tx * 100.0), Num(dv, decimals, gg.ch < 3 ? "" : "\xC2\xB0")));
			}
		} else if (gg.type == Gesture::SceneGraphKeys && gg.ch < (int)curves.size() && Moved(gg)) {
			// Every step says how far the keys are from where editbegin found them.
			const bool lockTime = io.KeyCtrl && !io.KeyShift;
			const bool lockValue = io.KeyShift && !io.KeyCtrl;
			ImGui::SetMouseCursor(lockTime ? ImGuiMouseCursor_ResizeNS : (lockValue ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeAll));
			if (!lockTime && EdgeScrollView(c, v, m.x)) StoreView(c, v);
			const SceneProp* pr = CurveProp(c, (size_t)gg.ch);
			const double vpp = curveValPerPx(gg.ch);
			const double raw = v.T(std::clamp(m.x, v.x0, v.x1)) - v.T(gg.start.x);
			const int dt = lockTime ? 0 : (int)std::lround(MagnetTick(c, v, gg.tick + raw, false) - gg.tick);
			if (lockValue) gg.start.y = m.y + (float)(gg.gdv / (vpp != 0.0 ? vpp : 1.0)); // timing only
			const double dv = pr && Shapeable(*pr) ? -(double)(m.y - gg.start.y) * vpp : 0.0;
			if (gg.lastTick < 0.0) { c.act.Run("mirv_filmmaker scenekeys editbegin"); gg.lastTick = 0.0; }
			if (dt != gg.dt || std::fabs(dv - gg.gdv) > 1e-6) {
				c.act.Run("mirv_filmmaker scenekeys graph movesel %d %.4f", dt, dv);
				gg.dt = dt;
				gg.gdv = dv;
			}
			if (pr)
				for (const SceneKeysModel::Key& k : pr->keys)
					if (k.id == gg.id)
						GraphDragPill(m, Fmt("%s \xC2\xB7 %s \xC2\xB7 %s",
							Num(k.value, curves[(size_t)gg.ch].hi - curves[(size_t)gg.ch].lo > 20.0 ? 1 : 3),
							TimeText(d, k.tick, true), TF("tick {0}", k.tick)));
		} else if (gg.type == Gesture::SceneHandle && gg.ch < (int)curves.size() && Moved(gg)) {
			ImGui::SetMouseCursor(io.KeyShift ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeAll);
			if (EdgeScrollView(c, v, m.x)) StoreView(c, v);
			const SceneProp* pr = CurveProp(c, (size_t)gg.ch);
			size_t ki = 0;
			while (pr && ki < pr->keys.size() && pr->keys[ki].id != gg.id) ++ki;
			if (pr && ki < pr->keys.size()) {
				const SceneKeysModel::Key& k = pr->keys[ki];
				const double span = std::max(1e-9, SceneHandleEnd(*pr, ki, gg.side, v).span);
				const Range& rg = g_curveRange[(size_t)gg.ch];
				const double vh = rg.lo + (1.0 - (double)(m.y - by0) / (double)bh) * (rg.hi - rg.lo);
				double tx = std::clamp((gg.side > 0 ? v.T(m.x) - k.tick : k.tick - v.T(m.x)) / span, 0.0, 1.0);
				double dv = io.KeyShift ? 0.0 : vh - k.value; // Shift straightens: level with its key
				// Keep Euclidean distance clear of the key dot so steep vertical scene handles work cleanly.
				const double spanPx = span / v.Span() * (double)(v.x1 - v.x0);
				const double vpp = std::max(1e-9, curveValPerPx(gg.ch));
				const double hpx = tx * spanPx, vpx = dv / vpp;
				const double dist = std::sqrt(hpx * hpx + vpx * vpx), minPx = (double)S(12.0f);
				if (dist < minPx) {
					if (dist < 1e-3) { tx = std::clamp(minPx / (spanPx > 0.0 ? spanPx : 1.0), 0.0, 1.0); dv = 0.0; }
					else { const double sc = minPx / dist; tx = std::clamp(tx * sc, 0.0, 1.0); dv *= sc; }
				}
				tx = std::round(tx * 1000.0) / 1000.0;
				if (tx != gg.gdt || std::fabs(dv - gg.gdv) > 1e-6) {
					c.act.Run("mirv_filmmaker scenekeys graph handle %d %d %s %.3f %.4f", pr->channel, gg.id, gg.side > 0 ? "right" : "left", tx, dv);
					gg.gdt = tx;
					gg.gdv = dv;
				}
				GraphDragPill(m, Fmt("%s \xC2\xB7 %d%% \xC2\xB7 %s", CurveName(curves[(size_t)gg.ch]),
					(int)std::lround(tx * 100.0), Num(dv, curves[(size_t)gg.ch].hi - curves[(size_t)gg.ch].lo > 20.0 ? 1 : 3)));
			}
		} else if (gg.type == Gesture::ShakeValue && gg.ch >= 0 && gg.ch < (int)curves.size() && Moved(gg)) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
			const double moved = -(double)(m.y - gg.start.y) * curveValPerPx(gg.ch) * (io.KeyShift ? 0.3 : 1.0);
			const int want = std::clamp(gg.r0 + (int)std::lround(moved), gg.key == 1 ? 10 : 1, gg.key == 1 ? 100 : 10);
			if (const TimelineModel::Shake* sh = tl.ShakeAt((int)gg.tick))
				DragShake(c, *sh, want);
			GraphDragPill(m, gg.key == 1 ? TF("speed {0}", gg.r1) : TF("strength {0} of 10", gg.r1));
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
		if (gg.type == Gesture::GraphKeys) {
			if (!gg.moved) {
				if (gg.narrow) {
					ClearSceneSelection(c);
					ClearShakeSelection();
					if (live) c.act.Run("mirv_filmmaker grapheditor select %d %d", gg.ch, gg.id);
					else if (gg.key >= 0) SelectKey(c, gg.key, false);
				}
			} else if (!live && (gg.dt != 0 || gg.gdv != 0.0)) {
				// One edit: the dragged channel's values on the selected keys, then the retime.
				c.act.Run("mirv_filmmaker camtl editbegin");
				if (gg.gdv != 0.0 && gg.ch >= 0)
					for (const GKey& k : tl.channels[gg.ch].keys) {
						const int idx = KeyAtTick(p, (int)std::lround(k.tick));
						if (idx >= 0 && KeySelected(p, idx))
							c.act.Run("mirv_filmmaker camtl setval %d %d %.4f", idx, gg.ch, k.value + gg.gdv);
					}
				MoveSelectedKeys(c, gg.dt, true);
				c.act.Run("mirv_filmmaker camtl editend");
			}
		} else if (gg.type == Gesture::ShakeValue) {
			if (gg.lastTick >= 0.0) c.act.Run("mirv_filmmaker camtl editend");
		} else if (gg.type == Gesture::SceneHandle) {
			c.act.Run("mirv_filmmaker scenekeys editend");
		} else if (gg.type == Gesture::SceneGraphKeys) {
			if (gg.lastTick >= 0.0) c.act.Run("mirv_filmmaker scenekeys editend");
			else if (gg.narrow && gg.ch < (int)curves.size()) {
				if (const SceneProp* pr = CurveProp(c, (size_t)gg.ch)) {
					ClearSelection(c);
					g_curvePick.assign(1, SceneKeyRef{ pr->channel, gg.id, (int)gg.tick });
					SelectSceneKeys(c, g_curvePick, SelMode::Replace);
				}
				SeekTo(c, gg.tick);
			}
		} else if (gg.type == Gesture::Box) {
			if (!gg.moved) { if (!gg.add) ClearSelection(c); }
			else {
				if (!gg.add) { ClearSceneSelection(c); ClearShakeSelection(); }
				const double ta = std::min(gg.t0, v.T(m.x)), tb = std::max(gg.t0, v.T(m.x));
				const float ya = std::min(gg.start.y, m.y), yb = std::max(gg.start.y, m.y);
				g_pick.clear();
				g_pickCh.clear();
				for (int i = 0; i < n; ++i) {
					const int ch = chs[i];
					if (!visible[ch]) continue;
					for (const GKey& k : g_keys[ch]) {
						if (k.tick < ta || k.tick > tb) continue;
						const float y = Y(ch, k.value);
						if (y < ya || y > yb) continue;
						if (live) { g_pickCh.push_back(ch); g_pickCh.push_back(k.id); }
						else {
							const int idx = KeyAtTick(p, (int)std::lround(k.tick));
							if (idx >= 0 && std::find(g_pick.begin(), g_pick.end(), idx) == g_pick.end()) g_pick.push_back(idx);
						}
					}
				}
				if (live) {
					const int count = (int)g_pickCh.size() / 2;
					if (count == 0) { if (!gg.add) c.act.Run("mirv_filmmaker grapheditor selclear"); }
					else if (!gg.add && count <= 16) {
						// One selset is atomic; a console line has a length limit, so a big box goes out as a
						// clear plus one additive select per key (the old dock's selectMembers).
						char line[512];
						int len = std::snprintf(line, sizeof line, "mirv_filmmaker grapheditor selset");
						for (int q = 0; q < count && len > 0 && len < (int)sizeof line - 16; ++q)
							len += std::snprintf(line + len, sizeof line - (size_t)len, " %d %d", g_pickCh[(size_t)q * 2], g_pickCh[(size_t)q * 2 + 1]);
						c.act.Run("%s", line);
					} else {
						if (!gg.add) c.act.Run("mirv_filmmaker grapheditor selclear");
						for (int q = 0; q < count; ++q)
							c.act.Run("mirv_filmmaker grapheditor select %d %d add", g_pickCh[(size_t)q * 2], g_pickCh[(size_t)q * 2 + 1]);
					}
				} else {
					std::sort(g_pick.begin(), g_pick.end());
					if (!g_pick.empty()) SelectKeys(c, g_pick, gg.add);
					else if (!gg.add) ClearSelection(c);
				}
				// The other curves' keys in the box.
				g_curvePick.clear();
				for (size_t i = 0; i < curves.size(); ++i) {
					if (!CurveShown(c, curves[i])) continue;
					const SceneProp* pr = CurveProp(c, i);
					for (size_t k = 0; k < curves[i].keyTick.size(); ++k) {
						const double t = curves[i].keyTick[k];
						const float y = CY(i, curves[i].keyValue[k]);
						if (t < ta || t > tb || y < ya || y > yb) continue;
						if (!pr) { if (!ShakeSelected((int)std::lround(t))) SelectShake((int)std::lround(t), true); continue; }
						const int id = pr->keys[k].id;
						if (std::none_of(g_curvePick.begin(), g_curvePick.end(), [&](const SceneKeyRef& q) { return q.id == id; }))
							g_curvePick.push_back({ pr->channel, id, pr->keys[k].tick });
					}
				}
				if (!g_curvePick.empty()) SelectSceneKeys(c, g_curvePick, SelMode::Add);
			}
		}
	}
}

} // namespace Tl
} // namespace Ui
} // namespace Filmmaker
