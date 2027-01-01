// The timeline's rows as things you work on: folding and hiding them, the right-click menus of a layer,
// of empty timeline and of a cue, adding a camera key or a shake where you click, copy and paste across
// the camera path and the scene keys, and the magnet a drag snaps with.
//
// Folds ("tl.pathOpen", "tl.grp.<id>", "tl.obj.<id>"...) and hidden rows ("tl.hide.<row>") are flags the
// shell saves, so the timeline opens the way it was left.
//
// Engine-free.

#include "UiTimelineInternal.h"

#include "Sections/RenderCommon.h"

#include <imgui_internal.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Tl {

namespace {

using SK = SceneKeysModel;

const char kHideFlag[] = "tl.hide.";
// The fixed rows' names in the hide flags, in row order.
const char* const kFixedId[kRowFixed] = { "kills", "path", "pos", "rot", "fov", "shake", "strength", "speed", "scene" };
const char* const kFixedName[kRowFixed] = { TX("Kills"), TX("Camera path"), TX("Position"), TX("Rotation"), TX("Field of view"),
	TX("Camera shake"), TX("Strength"), TX("Speed"), TX("Scene keys") };

// A saved flag without creating it.
bool FlagSet(const PanelCtx& c, const std::string& key) {
	const auto it = c.ui.flags.find(key);
	return it != c.ui.flags.end() && it->second;
}

struct Hidden { std::string key, label; };

// The hidden rows that exist in this demo, in timeline order.
void HiddenRows(const PanelCtx& c, std::vector<Hidden>& out) {
	const SK& m = c.m.sceneKeys;
	out.clear();
	auto add = [&](const std::string& id, const std::string& label) {
		if (FlagSet(c, kHideFlag + id)) out.push_back({ kHideFlag + id, label });
	};
	for (int i = 0; i < kRowFixed; ++i) add(kFixedId[i], T(kFixedName[i]));
	for (const SK::Group& g : m.groups) {
		const bool any = std::any_of(g.props.begin(), g.props.end(), [&](int i) { return m.props[(size_t)i].on; });
		if (!any) continue;
		const std::string title = T(g.title.c_str());
		add("g." + g.id, title);
		for (int i : g.props)
			if (m.props[(size_t)i].on) add("p." + m.props[(size_t)i].id, title + " \xC2\xB7 " + T(m.props[(size_t)i].label.c_str()));
	}
	for (const SK::Object& o : m.objects) {
		add("o." + std::to_string(o.id), o.name);
		for (int i = o.first; i < o.first + o.count; ++i) {
			const SK::Property& p = m.props[(size_t)i];
			// A part of several numbers is one row, named after its first.
			const char* part = p.part == 0 ? T("Position") : p.part == 1 ? T("Rotation") : p.part >= 100 ? T("Color") : T(p.label.c_str());
			add("p." + p.id, o.name + " \xC2\xB7 " + part);
		}
	}
}

// ---- the running "seek, then place a camera key, then go on"

struct Placing {
	bool on = false, placed = false;
	int tick = 0;
	Then then = Then::Nothing;
	ImVec2 at;
	double until = 0.0;
} g_place;

void PlacePump(PanelCtx& c) {
	Placing& p = g_place;
	if (!p.on) return;
	if (!c.m.demo.loaded || ImGui::GetTime() > p.until) { p.on = false; SetPendingPlaceTick(-1); return; }
	if (!p.placed) {
		// The world has to be there first: the key takes the view you see at that moment.
		if (!c.m.demo.paused || std::abs(c.m.demo.tick - p.tick) > 1 || c.m.timeline.scrubbing) return;
		c.act.Run("mirv_filmmaker camtl addkey");
		p.placed = true;
		return;
	}
	int key = -1;
	for (int d = 0; d <= 4 && key < 0; ++d) {
		if (KeyAtTick(c.m.path, p.tick + d) >= 0) key = p.tick + d;
		else if (d <= 1 && KeyAtTick(c.m.path, p.tick - d) >= 0) key = p.tick - d;
	}
	if (key < 0) return;
	p.on = false;
	SetPendingPlaceTick(-1);
	if (p.then == Then::AddShake) AddShakeKey(c, key);
	if (p.then == Then::ShakeMenu) OpenShakeMenu(key, p.at);
}

// ---- the clipboards: the scene track and the camera path each hold their own copy; the two offsets
// keep a mixed selection together when it lands.

struct Clip {
	bool any = false;
	bool scene = false;
	std::vector<int> camera;       // the copied camera keys' ticks, from the first of them
	int cameraAt = 0, sceneAt = 0; // each part's start after the first key of all
} g_clip;

// ---- menus

ImGuiID EmptyMenuId() { return ImHashStr("tl.emptymenu"); }
ImGuiID RowMenuId() { return ImHashStr("tl.rowmenu"); }
ImGuiID CueMenuId() { return ImHashStr("tl.cuemenu"); }
ImGuiID CueNameId() { return ImHashStr("tl.cuename"); }
ImGuiID RowsMenuId() { return ImHashStr("tl.rowsmenu"); }

int g_menuTick = 0, g_menuRow = 0, g_cueTick = 0;
ImVec2 g_menuPos;
int g_nameFrames = 0;

const TimelineModel::Cue* CueAt(const TimelineModel& tl, int tick) {
	for (const TimelineModel::Cue& q : tl.cues)
		if (q.tick == tick) return &q;
	return nullptr;
}

void OpenCueName(int tick, ImVec2 at) {
	g_cueTick = tick;
	g_menuPos = at;
	g_nameFrames = 0;
	OpenMenuAt(CueNameId(), at);
}

void FoldAll(PanelCtx& c, bool open) {
	const SK& m = c.m.sceneKeys;
	for (int i = 0; i < kRowFixed; ++i)
		if (bool* f = FoldOf(c, i)) *f = open;
	for (size_t g = 0; g < m.groups.size(); ++g) {
		SceneRow r;
		r.kind = SceneRow::Group;
		r.group = (int)g;
		*FoldOf(c, r) = open;
	}
	for (size_t o = 0; o < m.objects.size(); ++o) {
		SceneRow r;
		r.kind = SceneRow::Object;
		r.object = (int)o;
		*FoldOf(c, r) = open;
	}
	c.ui.Touch();
}

void SetLoop(PanelCtx& c, bool in, int tick) { c.act.Run("mirv_filmmaker loop %s %d quiet", in ? "in" : "out", tick); }

const char* KeyName(const std::string& s) { return s.empty() ? nullptr : s.c_str(); }

// The hint of a plain-letter shortcut, nothing when a director key sits on it.
const char* Plain(const PanelCtx& c, const char* name, ImGuiKey key) { return PlainKeyFree(c, key) ? name : nullptr; }

} // namespace

// ============================================================================================ folds, hiding

bool* FoldOf(PanelCtx& c, int row) {
	if (row == kRowPath) return &c.Flag("tl.pathOpen", true);
	if (row == kRowShake) return &c.Flag("tl.shakeOpen", false);
	if (row == kRowScene) return &c.Flag("tl.sceneOpen", true);
	return nullptr;
}

bool* FoldOf(PanelCtx& c, const SceneRow& sr) {
	const SK& m = c.m.sceneKeys;
	if (sr.kind == SceneRow::Group) return &c.Flag(Fmt("tl.grp.%s", m.groups[(size_t)sr.group].id.c_str()), true);
	if (sr.kind == SceneRow::Object) return &c.Flag(Fmt("tl.obj.%d", m.objects[(size_t)sr.object].id), false);
	return nullptr;
}

bool FixedHidden(const PanelCtx& c, int row) {
	if (FlagSet(c, std::string(kHideFlag) + kFixedId[row])) return true;
	const int layer = row >= kRowPos && row <= kRowFov ? kRowPath : row == kRowStrength || row == kRowSpeed ? kRowShake : row;
	if (layer != row && FlagSet(c, std::string(kHideFlag) + kFixedId[layer])) return true;
	if (!FlagSet(c, "tl.onlyKeyed")) return false;
	if (layer == kRowPath) return c.m.path.keys.empty();
	if (layer == kRowShake) return c.m.timeline.shakes.empty();
	if (layer == kRowScene) return std::none_of(c.m.sceneKeys.props.begin(), c.m.sceneKeys.props.end(), [](const SK::Property& p) { return p.on && !p.keys.empty(); });
	return false;
}

void HideRow(PanelCtx& c, int row, const SceneRow* sr) {
	// Keys out of sight must not go with a Del meant for the others.
	ClearSelection(c);
	c.Flag((kHideFlag + (sr ? RowId(c.m.sceneKeys, *sr) : std::string(kFixedId[row]))).c_str(), false) = true;
	c.ui.Touch();
}

void RowsButton(PanelCtx& c, const Rect& r) {
	static std::vector<Hidden> hidden;
	HiddenRows(c, hidden);
	const bool keyed = FlagSet(c, "tl.onlyKeyed");
	const bool filtered = keyed || !hidden.empty();
	const char* cap = T("TRACKS");
	const float cw = CaptionWidth(cap);
	const char* note = keyed ? T("Only rows with keys") : !hidden.empty() ? TF("{0} hidden", (int)hidden.size()) : nullptr;
	// Leave clear breathing room before the right-aligned VALUE caption in colHead.
	const float maxRight = std::max(r.min.x + S(52.0f), r.max.x - CaptionWidth(T("VALUE")) - S(20.0f));
	const float capX = r.min.x + S(12.0f);
	const float capY = r.Center().y - S(5.5f);
	const float pillH = std::min(S(20.0f), std::max(S(16.0f), r.H() - S(6.0f)));
	const float pillY0 = r.Center().y - pillH * 0.5f, pillY1 = pillY0 + pillH;

	// Inline 1-click filter reset pill when filtered (Zero-Filter recovery without opening the menu).
	float noteRight = capX + cw;
	bool clearHov = false;
	Rect pillR, clearR;
	char noteBuf[128];
	const char* shownNote = nullptr;
	if (note) {
		const float pillX0 = capX + cw + S(6.0f);
		const float clearW = S(16.0f);
		const float chevronReserve = S(18.0f);
		const float maxPillW = maxRight - chevronReserve - pillX0;
		if (maxPillW >= S(36.0f)) {
			const float maxTextW = maxPillW - S(10.0f) - clearW;
			shownNote = Ellipsize(FontRole::Small, note, std::max(0.0f, maxTextW), noteBuf, sizeof(noteBuf));
			const float tw = TextSize(FontRole::Small, shownNote).x;
			pillR = Rect(pillX0, pillY0, std::min(maxRight - chevronReserve, pillX0 + S(7.0f) + tw + S(4.0f) + clearW), pillY1);
			clearR = Rect(pillR.max.x - clearW, pillY0, pillR.max.x, pillY1);
			noteRight = pillR.max.x;
			bool clearHeld = false;
			ImGuiID clearId;
			if (Hit("rowsclear", clearR, &clearHov, &clearHeld, &clearId) && PressedButton() == 0) {
				if (keyed) c.Flag("tl.onlyKeyed", false) = false;
				for (const Hidden& h : hidden) c.Flag(h.key.c_str(), false) = false;
				c.ui.Touch();
			}
		}
	}

	const Rect btn(r.min.x + S(6.0f), r.min.y + S(1.0f), std::min(maxRight, noteRight + S(18.0f)), r.max.y - S(1.0f));
	bool hov, held;
	ImGuiID iid;
	if (Hit("rows", btn, &hov, &held, &iid) && PressedButton() != 2) OpenMenuAt(RowsMenuId(), ImVec2(btn.min.x, btn.max.y + S(2.0f)));
	if (hov || clearHov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	if (hov && !clearHov) {
		DL()->AddRectFilled(btn.min, btn.max, Surf().controlHover, S(Surf().controlRadius));
		Tooltip(T("Fold, hide and show the rows"));
	}
	Caption(DL(), ImVec2(capX, capY), (hov || filtered) ? Ink::Soft : Ink::Muted, cap);
	if (shownNote && pillR.Valid()) {
		const Accent& a = Acc();
		DL()->AddRectFilled(pillR.min, pillR.max, Fade(a.base, clearHov ? 0.24f : 0.16f), pillH * 0.5f);
		DL()->AddRect(pillR.min, pillR.max, Fade(a.base, 0.45f), pillH * 0.5f, 0, 1.0f);
		TextIn(DL(), FontRole::Small, Rect(pillR.min.x + S(7.0f), pillR.min.y, clearR.min.x, pillR.max.y), a.base, shownNote, 0.0f);
		DrawIcon(DL(), Icon::Close, clearR.Center(), S(9.0f), clearHov ? Ink::Strong : a.base, 2.0f);
		if (clearHov) Tooltip(T("Show all"));
	}
	DrawIcon(DL(), Icon::ChevronDown, ImVec2(btn.max.x - S(9.0f), r.Center().y), S(10.0f), hov ? Ink::Soft : Ink::Muted, 2.2f);
}

void ShowOnGraph(PanelCtx& c, int row, const SceneRow* sr) {
	const SK& m = c.m.sceneKeys;
	// The row alone: the graph's Tracks menu adds the others back.
	const bool cam = !sr && row >= kRowPath && row <= kRowFov;
	const bool shake = !sr && row >= kRowShake && row <= kRowSpeed;
	std::vector<int> props;
	if (!cam && !shake) RowProps(m, sr, props);
	for (const TimelineModel::Curve& cv : c.m.timeline.curves) {
		bool show = false;
		if (shake) show = (row != kRowSpeed && cv.id == "shake.intensity") || (row != kRowStrength && cv.id == "shake.speed");
		for (int i : props) {
			const std::string& id = m.props[(size_t)i].id;
			show = show || cv.id == id || cv.id.compare(0, id.size() + 1, id + ".") == 0;
		}
		c.Flag(Fmt("tl.graph.hide.%s", cv.id.c_str()), false) = !show;
	}
	c.Flag("tl.graph.hideCam", false) = !cam;
	if (cam) SetGraphRow(c, row);
	if (c.m.timeline.view != TimelineModel::View::Graph) c.act.Run("mirv_filmmaker settings ui editor.timeline.view graph");
}

// ============================================================================================ magnet

double& MagnetLine() {
	static double s_line = -1.0;
	return s_line;
}

double MagnetTick(const PanelCtx& c, const View& v, double t, bool playhead) {
	const TimelineModel& tl = c.m.timeline;
	const ImGuiIO& io = ImGui::GetIO();
	const bool step = SnapStep(tl, v) > 0.0;
	if (io.KeyAlt || (!step && !io.KeyShift)) return t;
	if (playhead && !io.KeyShift) return SnapTick(tl, v, t);
	double best = (double)S(8.0f) / std::max(1e-6, (double)(v.x1 - v.x0) / v.Span()), at = -1.0;
	auto take = [&](double x) {
		const double d = std::fabs(x - t);
		if (d < best) { best = d; at = x; }
	};
	if (!playhead) take(std::round(PlayheadTick(c)));
	for (size_t i = 0; i < c.m.path.keys.size(); ++i)
		if (playhead || !KeySelected(c.m.path, (int)i)) take(c.m.path.keys[i].tick);
	for (const SK::Property& p : c.m.sceneKeys.props)
		if (p.on)
			for (const SK::Key& k : p.keys)
				if (playhead || !k.sel) take(k.tick);
	for (const TimelineModel::Cue& q : tl.cues) take(q.tick);
	for (const CameraPathModel::Cut& q : c.m.path.cuts) take(q.tick);
	if (tl.loopOn) { take(tl.loopIn); take(tl.loopOut); }
	if (tl.renderRange) { take(tl.renderIn); take(tl.renderOut); }
	for (const DemoModel::Event& e : c.m.demo.events)
		if (c.m.demo.WatchedRole(e) != 0) take(e.tick);
	if (at >= 0.0) {
		MagnetLine() = at;
		return at;
	}
	return step ? SnapTick(tl, v, t) : t;
}

// ============================================================================================ adding

void PlaceCameraKey(PanelCtx& c, int tick, Then then, ImVec2 at) {
	tick = std::max(0, tick);
	Placing& p = g_place;
	p = Placing();
	p.on = true;
	p.tick = tick;
	p.then = then;
	p.at = at;
	p.until = ImGui::GetTime() + 6.0;
	SetPendingPlaceTick(tick);
	if (KeyAtTick(c.m.path, tick) >= 0) { p.placed = true; return; }
	if (!c.m.demo.paused) c.act.Run("demo_pause");
	if ((int)std::lround(PlayheadTick(c)) == tick) {
		c.act.Run("mirv_filmmaker camtl addkey");
		p.placed = true;
	} else SeekTo(c, tick);
}

void AddShakeKey(PanelCtx& c, int tick) {
	const TimelineModel& tl = c.m.timeline;
	const TimelineModel::Shake* run = nullptr;
	for (const TimelineModel::Shake& s : tl.shakes)
		if (s.tick < tick && s.style >= 0 && (!run || s.tick > run->tick)) run = &s;
	if (!run && tl.shakeMenu.empty()) return;
	c.act.Run("mirv_filmmaker pathshake set @%d %d %d %d", tick, run ? run->style : tl.shakeMenu[0], run ? run->intensity : 5, run ? run->speed : 50);
}

void AddCue(PanelCtx& c, int tick) {
	if (CueAt(c.m.timeline, tick)) OpenCueName(tick, ImGui::GetIO().MousePos);
	else c.act.Run("mirv_filmmaker cue add %d", tick);
}

void SelectFrom(PanelCtx& c, int tick) {
	ClearSelection(c);
	std::vector<int> cam;
	for (size_t i = 0; i < c.m.path.keys.size(); ++i)
		if (c.m.path.keys[i].tick >= tick) cam.push_back((int)i);
	SelectKeys(c, cam, false);
	std::vector<SceneKeyRef> keys, from;
	RowKeys(c.m.sceneKeys, nullptr, 0, true, keys);
	for (const SceneKeyRef& k : keys)
		if (k.tick >= tick) from.push_back(k);
	if (!from.empty()) SelectSceneKeys(c, from, SelMode::Replace);
}

// ============================================================================================ clipboard

bool CanPaste(const PanelCtx& c) {
	if (!g_clip.any) return c.m.sceneKeys.canPaste;
	return !g_clip.camera.empty() || (g_clip.scene && c.m.sceneKeys.canPaste);
}

void CopySelection(PanelCtx& c) {
	std::vector<int> cam;
	SelectedKeys(c.m.path, cam);
	const bool scene = SceneSelCount(c) > 0;
	if (cam.empty() && !scene) return;
	int sceneFirst = INT_MAX;
	if (scene) {
		for (const SK::Property& p : c.m.sceneKeys.props)
			for (const SK::Key& k : p.keys)
				if (k.sel) sceneFirst = std::min(sceneFirst, k.tick);
		c.act.Run("mirv_filmmaker scenekeys graph copy");
	}
	const int camFirst = cam.empty() ? INT_MAX : c.m.path.keys[(size_t)cam[0]].tick;
	const int first = std::min(sceneFirst, camFirst);
	g_clip = Clip();
	g_clip.any = true;
	g_clip.scene = scene;
	if (scene) g_clip.sceneAt = sceneFirst - first;
	if (!cam.empty()) g_clip.cameraAt = camFirst - first;
	// A console line takes 64 words: a long list goes out in parts.
	for (size_t i = 0; i < cam.size();) {
		std::string line = i == 0 ? "mirv_filmmaker camtl copy" : "mirv_filmmaker camtl copy more";
		for (int n = 0; n < 40 && i < cam.size(); ++n, ++i) {
			line += " " + std::to_string(cam[i]);
			g_clip.camera.push_back(c.m.path.keys[(size_t)cam[i]].tick - camFirst);
		}
		c.act.Run("%s", line.c_str());
	}
}

void PasteAt(PanelCtx& c, int tick) {
	if (!CanPaste(c)) return;
	const bool scene = c.m.sceneKeys.canPaste && (g_clip.scene || !g_clip.any);
	ClearSelection(c);
	if (!g_clip.camera.empty()) {
		c.act.Run("mirv_filmmaker camtl paste %d", tick + g_clip.cameraAt);
		std::vector<int> ticks;
		for (int t : g_clip.camera) ticks.push_back(tick + g_clip.cameraAt + t);
		SelectTicks(ticks);
	}
	if (scene) c.act.Run("mirv_filmmaker scenekeys graph paste %d", tick + g_clip.sceneAt); // selects what it pasted
}

// ============================================================================================ menus

void OpenEmptyMenu(int tick, ImVec2 at) {
	g_menuTick = std::max(0, tick);
	g_menuPos = at;
	OpenMenuAt(EmptyMenuId(), at);
}

void OpenRowMenu(int row, int tick, ImVec2 at) {
	g_menuRow = row;
	g_menuTick = std::max(0, tick);
	g_menuPos = at;
	OpenMenuAt(RowMenuId(), at);
}

void OpenCueMenu(int tick, ImVec2 at) {
	g_cueTick = tick;
	g_menuPos = at;
	OpenMenuAt(CueMenuId(), at);
}

bool FieldPopup(ImGuiID id, ImVec2 at, const char* caption, const char* value, bool numeric, int& frames, std::string& typed) {
	if (!ImGui::IsPopupOpen(id, ImGuiPopupFlags_None)) return false;
	const float w = std::max(S(numeric ? 168.0f : 220.0f), CaptionWidth(caption) + S(24.0f)), h = S(66.0f);
	const ImVec2 disp = ImGui::GetIO().DisplaySize;
	at.x = std::clamp(at.x, S(4.0f), std::max(S(4.0f), disp.x - w - S(4.0f)));
	at.y = std::clamp(at.y, S(4.0f), std::max(S(4.0f), disp.y - h - S(4.0f)));
	ImGui::SetNextWindowPos(at);
	ImGui::SetNextWindowSize(ImVec2(w, h));
	ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
	bool done = false;
	if (ImGui::BeginPopupEx(id, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove
			| ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
		const Rect pr(at, ImVec2(at.x + w, at.y + h));
		ElevatedSurface(DL(), pr, Surf(), S(Surf().popupRadius));
		Caption(DL(), ImVec2(pr.min.x + S(12.0f), pr.min.y + S(10.0f)), Ink::Muted, caption);
		if (frames++ == 0) ImGui::SetKeyboardFocusHere();
		if (RenderParts::TextField("field", Rect(pr.min.x + S(12.0f), pr.min.y + S(28.0f), pr.max.x - S(12.0f), pr.max.y - S(10.0f)),
				value, nullptr, numeric, true, typed)) {
			done = true;
			ImGui::CloseCurrentPopup();
		} else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(2);
	return done;
}

void RowMenus(PanelCtx& c, View* v) {
	const SK& m = c.m.sceneKeys;
	const TimelineModel& tl = c.m.timeline;
	const CameraPathModel& p = c.m.path;
	static std::vector<MenuItem> items;
	enum : int { kCamKey = 1, kShakeKey, kMarker, kTrack, kPaste, kAll, kFrom, kSnap, kFit, kLoopIn, kLoopOut, kRangeIn, kRangeOut,
		kAuto, kGraph, kFold, kHide, kClear, kMute, kGo, kRename, kRemove, kOpenAll, kFoldAll, kKeyed, kShowAll, kSize0 = 100, kShow0 = 200 };
	auto head = [&](const char* label, int tick) {
		MenuItem it;
		it.kind = MenuItem::Head;
		it.label = label;
		it.hint = Fmt("%s \xC2\xB7 %s", TimeText(c.m.demo, tick, true), TF("tick {0}", tick));
		items.push_back(it);
		items.push_back(Line());
	};
	auto danger = [&](const char* label, int id, bool on) {
		MenuItem it = Row(label, id, nullptr, on);
		it.danger = true;
		items.push_back(it);
	};
	auto run = [&](ImGuiID id, float least) {
		int hit = -1;
		if (BeginMenu(id, items.data(), (int)items.size(), MenuWidth(items, S(least)), &hit)) EndMenu();
		return hit;
	};

	// ---- empty timeline
	if (ImGui::IsPopupOpen(EmptyMenuId(), ImGuiPopupFlags_None)) {
		const int t = g_menuTick;
		const bool snap = !(tl.snap.empty() || tl.snap == "off" || tl.snap == "0");
		items.clear();
		head(T("Timeline"), t);
		items.push_back(Row(T("Place a camera key"), kCamKey, KeyName(c.m.hud.movie.keyPlace)));
		items.push_back(Row(T("Add a camera shake"), kShakeKey, nullptr, !tl.shakeMenu.empty()));
		items.push_back(Row(T("Add a marker"), kMarker, Plain(c, "M", ImGuiKey_M)));
		items.push_back(Row(T("+ Track"), kTrack));
		items.push_back(Line());
		items.push_back(Row(T("Paste"), kPaste, "Ctrl+V", CanPaste(c)));
		items.push_back(Row(T("Select all keyframes"), kAll, "Ctrl+A"));
		items.push_back(Row(T("Select every key from here on"), kFrom));
		items.push_back(Line());
		MenuItem sn = Row(T("Snap"), kSnap);
		sn.check = snap;
		items.push_back(sn);
		if (v) items.push_back(Row(T("Fit"), kFit, Plain(c, "\\", ImGuiKey_Backslash)));
		items.push_back(Line());
		items.push_back(Row(T("Start the loop here"), kLoopIn));
		items.push_back(Row(T("End the loop here"), kLoopOut));
		items.push_back(Row(T("Set In"), kRangeIn, Plain(c, "I", ImGuiKey_I)));
		items.push_back(Row(T("Set Out"), kRangeOut, Plain(c, "O", ImGuiKey_O)));
		switch (run(EmptyMenuId(), 230.0f)) {
		case kCamKey: PlaceCameraKey(c, t, Then::Nothing, g_menuPos); break;
		case kShakeKey: PlaceCameraKey(c, t, Then::ShakeMenu, g_menuPos); break;
		case kMarker: AddCue(c, t); break;
		case kTrack: OpenTrackMenu(g_menuPos); break;
		case kPaste: PasteAt(c, t); break;
		case kAll: SelectAll(c); break;
		case kFrom: SelectFrom(c, t); break;
		case kSnap: c.act.Run("mirv_filmmaker settings ui editor.graph.snap %s", snap ? "off" : "auto"); break;
		case kFit: Fit(c, *v); break;
		case kLoopIn: SetLoop(c, true, t); break;
		case kLoopOut: SetLoop(c, false, t); break;
		case kRangeIn: SetRange(c, true, t); break;
		case kRangeOut: SetRange(c, false, t); break;
		default: break;
		}
	}

	// ---- a layer's name
	if (ImGui::IsPopupOpen(RowMenuId(), ImGuiPopupFlags_None)) {
		const int row = g_menuRow, t = g_menuTick;
		bool* open = FoldOf(c, row);
		const bool cam = row >= kRowPath && row <= kRowFov, shake = row >= kRowShake && row <= kRowSpeed;
		static const float sizes[4] = { 0.75f, 1.0f, 1.5f, 2.0f };
		bool allMuted = true, anyOn = false;
		for (const SK::Property& q : m.props)
			if (q.on) { anyOn = true; allMuted = allMuted && q.muted; }
		items.clear();
		head(T(kFixedName[row]), t);
		if (row == kRowKills) {
			const char* labels[4] = { T("Small marks"), T("Normal marks"), T("Large marks"), T("Extra large marks") };
			for (int k = 0; k < 4; ++k) {
				MenuItem it = Row(labels[k], kSize0 + k);
				it.check = std::fabs(c.Value(kKillMarkKey, 1.0f) - sizes[k]) < 0.01f;
				items.push_back(it);
			}
		} else if (cam) {
			items.push_back(Row(T("Add a key here"), kCamKey, KeyName(c.m.hud.movie.keyPlace)));
			items.push_back(Row(T("Paste"), kPaste, "Ctrl+V", CanPaste(c)));
			items.push_back(Row(T("Select all keyframes"), kAll, nullptr, !p.keys.empty()));
			items.push_back(Row(T("Show on the graph"), kGraph, nullptr, !p.keys.empty()));
			if (row == kRowPath) {
				MenuItem a = Row(T("Auto"), kAuto);
				a.check = tl.autoPath;
				items.push_back(a);
			}
		} else if (shake) {
			items.push_back(Row(T("Add a key here"), kShakeKey, nullptr, !tl.shakeMenu.empty()));
			items.push_back(Row(T("Select all keyframes"), kAll, nullptr, !tl.shakes.empty()));
			items.push_back(Row(T("Show on the graph"), kGraph, nullptr, !tl.shakes.empty()));
		} else {
			items.push_back(Row(T("+ Track"), kTrack));
			items.push_back(Row(T("Paste"), kPaste, "Ctrl+V", CanPaste(c)));
			items.push_back(Row(T("Select all keyframes"), kAll, nullptr, anyOn));
			items.push_back(Row(anyOn && allMuted ? T("Turn these keys on") : T("Turn these keys off. They are kept"), kMute, nullptr, anyOn));
		}
		items.push_back(Line());
		if (open) items.push_back(Row(*open ? T("Fold") : T("Open"), kFold, T("Double-click")));
		items.push_back(Row(T("Hide"), kHide));
		if (row == kRowPath) danger(T("Clear all camera keys"), kClear, !p.keys.empty());
		if (row == kRowShake) danger(T("Remove keys"), kClear, !tl.shakes.empty());
		const int hit = run(RowMenuId(), 230.0f);
		if (hit >= kSize0 && hit < kSize0 + 4) { c.Value(kKillMarkKey, 1.0f) = sizes[hit - kSize0]; c.ui.Touch(); }
		switch (hit) {
		case kCamKey: PlaceCameraKey(c, t, Then::Nothing, g_menuPos); break;
		case kShakeKey: PlaceCameraKey(c, t, Then::ShakeMenu, g_menuPos); break;
		case kTrack: OpenTrackMenu(g_menuPos); break;
		case kPaste: PasteAt(c, t); break;
		case kAll: SelectRow(c, row); break;
		case kGraph: ShowOnGraph(c, row, nullptr); break;
		case kAuto: c.act.Run("mirv_filmmaker camtl autopath toggle"); break;
		case kMute: c.act.Run("mirv_filmmaker scenekeys mute all %s", allMuted ? "off" : "on"); break;
		case kFold: *open = !*open; c.ui.Touch(); break;
		case kHide: HideRow(c, row, nullptr); break;
		case kClear:
			ClearSelection(c);
			if (row == kRowPath) c.act.Run("mirv_filmmaker camtl clear");
			else c.act.Run("mirv_filmmaker pathshake clearall");
			break;
		default: break;
		}
	}

	// ---- a cue
	if (ImGui::IsPopupOpen(CueMenuId(), ImGuiPopupFlags_None)) {
		const TimelineModel::Cue* q = CueAt(tl, g_cueTick);
		if (!q) ImGui::ClosePopupToLevel(0, true);
		else {
			items.clear();
			head(q->name.empty() ? T("Timeline marker") : q->name.c_str(), g_cueTick);
			items.push_back(Row(T("Go to"), kGo));
			items.push_back(Row(T("Rename"), kRename));
			danger(T("Remove"), kRemove, true);
			switch (run(CueMenuId(), 180.0f)) {
			case kGo: SeekTo(c, g_cueTick); break;
			case kRename: OpenCueName(g_cueTick, g_menuPos); break;
			case kRemove: c.act.Run("mirv_filmmaker cue remove %d", g_cueTick); break;
			default: break;
			}
		}
	}
	{
		const TimelineModel::Cue* q = CueAt(tl, g_cueTick);
		std::string typed;
		if (FieldPopup(CueNameId(), g_menuPos, T("Name"), q ? q->name.c_str() : "", false, g_nameFrames, typed)) {
			// The name goes out on a console line.
			for (char& ch : typed)
				if (ch == '"' || ch == ';' || (unsigned char)ch < 32) ch = ' ';
			if (typed.size() > 64) {
				size_t cut = 64;
				while (cut > 0 && ((unsigned char)typed[cut] & 0xC0) == 0x80) --cut; // never half a letter
				typed.resize(cut);
			}
			if (typed.empty()) c.act.Run("mirv_filmmaker cue rename %d", g_cueTick);
			else c.act.Run("mirv_filmmaker cue rename %d \"%s\"", g_cueTick, typed.c_str());
		}
	}

	// ---- the rows themselves ("TRACKS")
	if (ImGui::IsPopupOpen(RowsMenuId(), ImGuiPopupFlags_None)) {
		static std::vector<Hidden> hidden;
		HiddenRows(c, hidden);
		items.clear();
		items.push_back(Row(T("Open all"), kOpenAll));
		items.push_back(Row(T("Fold all"), kFoldAll));
		MenuItem keyed = Row(T("Only rows with keys"), kKeyed, Plain(c, "U", ImGuiKey_U));
		keyed.check = FlagSet(c, "tl.onlyKeyed");
		items.push_back(keyed);
		items.push_back(Line());
		items.push_back(Title(T("Hidden")));
		if (hidden.empty()) items.push_back(Row(T("Right-click a row to hide it"), 0, nullptr, false));
		for (size_t i = 0; i < hidden.size(); ++i) {
			MenuItem it = Row(hidden[i].label.c_str(), kShow0 + (int)i, T("Show"));
			it.keep = hidden.size() > 1;
			items.push_back(it);
		}
		if (hidden.size() > 1) items.push_back(Row(T("Show all"), kShowAll));
		const int hit = run(RowsMenuId(), 230.0f);
		if (hit == kOpenAll) FoldAll(c, true);
		if (hit == kFoldAll) FoldAll(c, false);
		if (hit == kKeyed) { bool& f = c.Flag("tl.onlyKeyed", false); f = !f; c.ui.Touch(); }
		if (hit == kShowAll)
			for (const Hidden& h : hidden) c.Flag(h.key.c_str(), false) = false;
		if (hit >= kShow0 && hit - kShow0 < (int)hidden.size()) c.Flag(hidden[(size_t)(hit - kShow0)].key.c_str(), false) = false;
		if (hit >= kShowAll) c.ui.Touch();
	}
	PlacePump(c);
}

} // namespace Tl
} // namespace Ui
} // namespace Filmmaker
