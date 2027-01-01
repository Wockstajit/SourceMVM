// Config › Scene: the Scene editor (SceneEditor/SceneEditor.cpp). Actor tracks (recorded takes and
// placed actors) and placed props, the selected track's placement, timing and animation cues, the
// animation picker and the prop search. The track timeline (SceneTimeline.cpp) and the gizmo over the
// game picture (SceneGizmo.cpp) belong to it.
//
// Where things live, from the order a scene is made in:
//
//   outliner (the list)   what is in the scene, and the two ways to add to it: Record take, Add actor
//   timeline              playing it (Play, Loop, the clock) and when everything starts
//   inspector             the selection first: its placement, its actor settings, its start, its cues;
//                         then what you add from (animations, props), the scene file (Save, Load, and
//                         whether there are unsaved changes) and the viewport (Fly camera)
//   game picture          the gizmo, and one line for whatever is happening (placing, dragging, flying)
//
// Numbers are fields you drag, arrow or type into (SceneFields.h). Keys are listed once, in the
// shortcuts. The head's switch turns the editor on and off (`sceneeditor on|off`); while it is off the
// inspector says so and offers to turn it on.
//
// Console lines are the ones the Panorama editor sent (SceneEditor/SceneEditorJs.h), plus `sceneeditor
// holdfire` for the Never fires switch.

#include "SceneUi.h"

#include "EffectsButtonRow.h"
#include "RenderCommon.h"
#include "SceneFields.h"

#include "../UiModelStage.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace SceneEd {

int SelectedCue(PanelCtx& c) { return (int)c.Value("config.scene.cue", 0.0f); }
void SelectCue(PanelCtx& c, int cue) { c.Value("config.scene.cue", 0.0f) = (float)std::max(0, cue); }

} // namespace SceneEd

namespace {

using namespace SceneEd;
using SO = SceneObjectsModel;

constexpr float kAnimRowH = 40.0f; // an animation's row, with the player at its left

const char* TrackKind(const SE::Track& t) { return t.placedActor ? T("Placed actor") : T("Recorded take"); }

bool Contains(const std::string& hay, const std::string& needle) {
	if (needle.empty()) return true;
	if (needle.size() > hay.size()) return false;
	const size_t limit = hay.size() - needle.size();
	for (size_t i = 0; i <= limit; ++i) {
		size_t j = 0;
		while (j < needle.size()
			&& std::tolower((unsigned char)hay[i + j]) == std::tolower((unsigned char)needle[j]))
			++j;
		if (j == needle.size()) return true;
	}
	return false;
}

double Rate(const SE& se) { return (double)std::max(1.0f, se.tickRate); }

// A slider whose value is sent once, when the drag ends (each cue edit saves the scene).
struct Held {
	ImGuiID id = 0;
	float v = 0.0f;
};
Held g_held;

bool CommitSlider(const char* id, Column& col, const char* label, float model, const SliderSpec& spec, const char* fmt, bool enabled,
	float& out) {
	const ImGuiID key = ImGui::GetID(id);
	float v = g_held.id == key ? g_held.v : model;
	const bool changed = SliderRow(id, col, label, v, spec, Fmt(fmt, (double)v), enabled);
	const bool active = ImGui::IsItemActive();
	if (active || changed) { g_held.id = key; g_held.v = v; }
	if (!active && g_held.id == key) {
		g_held.id = 0;
		out = v;
		return std::fabs(v - model) > 1e-4f;
	}
	return false;
}

class SceneSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Config; }
	const char* Key() const override { return kKey; }
	const char* Label() const override { return TX("Scene"); }
	Icon RailIcon() const override { return Icon::Pin; }

	// ------------------------------------------------------------------------------------- list
	// The outliner: tracks first, then the placed props. Adding to the scene starts here.
	bool HasList(PanelCtx&) override { return true; }
	const char* ListTitle(PanelCtx&) override { return T("Scene"); }
	const char* ListNote(PanelCtx& c) override {
		// Only the count: the two list buttons leave no room for words, and the rows say which is which.
		return Fmt("%d", (int)(c.m.sceneEditor.tracks.size() + c.m.sceneObjects.props.size()));
	}
	float ListActionsWidth(PanelCtx&) override { return ButtonWidth(T("Record take")) + ButtonWidth(T("Add actor")) + S(6.0f); }
	void ListActions(PanelCtx& c, const Rect& r) override {
		const bool on = c.m.sceneEditor.enabled;
		const float wa = ButtonWidth(T("Add actor")), wr = ButtonWidth(T("Record take"));
		const bool demo = c.m.shell.context == ShellModel::Context::Demo;
		const char* noTakes = T("Takes and actors need a private match. They do not work in demo playback.");
		if (Button("record", Rect(r.min.x, r.min.y, r.min.x + wr, r.max.y), T("Record take"), ButtonKind::Plain, on && !demo))
			c.act.Run("mirv_filmmaker sceneeditor record");
		Tooltip(demo ? noTakes : T("Records a new take: you play it, the bots act it out."));
		// When Scene Editor is off or in Demo mode, keep Add actor Plain so Turn on scene editor is the sole Primary CTA.
		if (Button("actor", Rect(r.max.x - wa, r.min.y, r.max.x, r.max.y), T("Add actor"), (on && !demo) ? ButtonKind::Primary : ButtonKind::Plain, on && !demo))
			c.act.Run("mirv_filmmaker sceneeditor placeactor hla_combat_idle");
		Tooltip(demo ? noTakes : T("Places an actor with an idle animation where you look."));
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const SE& se = c.m.sceneEditor;
		const SO& so = c.m.sceneObjects;
		const bool on = se.enabled;
		const bool demo = c.m.shell.context == ShellModel::Context::Demo;
		const double now = ImGui::GetTime();
		if (m_delTake >= 0 && now - m_delTakeAt > 4.0) m_delTake = -1;
		if (m_delProp > 0 && now - m_delPropAt > 4.0) m_delProp = 0;
		const float rowH = S(Metric::ListRowH);
		const float delW = S(34.0f);
		const float trackActW = S(62.0f); // quick mute eye + delete trash
		float y = area.min.y - scroll;
		if (se.tracks.empty() && so.props.empty()) {
			ListRowSpec spec;
			spec.name = T("Nothing in the scene yet");
			spec.meta = demo ? T("Takes and actors need a private match. They do not work in demo playback.") : T("Record a take or add an actor");
			spec.marker = ListRowSpec::Marker::None;
			spec.enabled = false;
			const float eh = std::max(rowH, ListRowHeight(spec, area.W()));
			ListRow("none", Rect(area.min.x, y, area.max.x, y + eh), spec);
			y += eh;
		}
		ImGui::BeginDisabled(!on);
		for (size_t i = 0; i < se.tracks.size(); ++i) {
			const SE::Track& t = se.tracks[i];
			const Rect r(area.min.x, y, area.max.x, y + rowH);
			y += rowH;
			const bool armed = m_delTake == (int)i && m_delName == t.name;
			if (r.max.y < area.min.y || r.min.y > area.max.y) {
				if (armed && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) m_delTake = -1;
				continue;
			}
			const bool sel = se.selKind == SE::Sel::Track && se.selTrack == (int)i;
			ListRowSpec spec;
			spec.name = t.name.c_str();
			const char* cues = TN((int)t.cues.size(), "{0} cue", "{0} cues");
			spec.meta = t.enabled ? Fmt("%s \xC2\xB7 %s", TrackKind(t), cues) : Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", TrackKind(t), cues, T("Muted"));
			spec.trailing = Fmt("%.1fs", (double)t.delayTicks / Rate(se));
			spec.selected = sel;
			spec.marker = ListRowSpec::Marker::Dot;
			spec.markerColor = t.enabled ? TrackInk(t) : Ink::Faint;
			if (armed) spec.meta = T("Click again to delete this take");
			ImGui::PushID((int)i);
			if (ListRow("track", Rect(r.min.x, r.min.y, r.max.x - trackActW, r.max.y), spec) && on)
				c.act.Run("mirv_filmmaker sceneeditor select track %d", (int)i);
			if (sel) ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(r.max.x - trackActW, r.min.y), r.max, Acc().tint);
			const float bs = S(26.0f);
			const Rect eye(r.max.x - trackActW + S(2.0f), r.Center().y - bs * 0.5f, r.max.x - trackActW + S(2.0f) + bs, r.Center().y + bs * 0.5f);
			if (IconButton("mute", eye, t.enabled ? Icon::Eye : Icon::EyeOff, ButtonKind::Ghost, on, t.enabled ? T("Hide") : T("Show")))
				c.act.Run("mirv_filmmaker sceneeditor enable %d %s", (int)i, t.enabled ? "off" : "on");
			const Rect del(r.max.x - delW + (delW - bs) * 0.5f, r.Center().y - bs * 0.5f, r.max.x - (delW - bs) * 0.5f, r.Center().y + bs * 0.5f);
			// A click anywhere else takes the question back.
			if (armed && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsMouseHoveringRect(del.min, del.max)) m_delTake = -1;
			if (IconButton("del", del, Icon::Trash, armed ? ButtonKind::DangerFill : ButtonKind::Ghost, on,
					armed ? T("Click again to delete this take") : T("Delete"))) {
				if (!armed) {
					m_delTake = (int)i;
					m_delName = t.name;
					m_delTakeAt = now;
				} else if (ImGui::GetIO().MouseClickedLastCount[ImGuiMouseButton_Left] < 2) {   // not a double click's second half
					c.act.Run("mirv_filmmaker sceneeditor delete %d", (int)i);
					m_delTake = -1;
				}
			}
			ImGui::PopID();
		}
		if (!so.props.empty()) {
			if (!se.tracks.empty()) {
				const float sepH = S(24.0f);
				if (y + sepH >= area.min.y && y <= area.max.y)
					Caption(ImGui::GetWindowDrawList(), ImVec2(area.min.x + S(Metric::PadX), y + S(7.0f)), Ink::Muted, T("Props"));
				y += sepH;
			}
			const int pn = (int)so.props.size();
			const int first = std::max(0, (int)std::floor((area.min.y - y) / rowH));
			const int last = std::min(pn, std::max(0, (int)std::ceil((area.max.y - y) / rowH)));
			for (int i = first; i < last; ++i) {
				const float ry = y + (float)i * rowH;
				const SO::Prop& p = so.props[(size_t)i];
				const bool sel = se.selKind == SE::Sel::Prop && se.selProp == p.id;
				const bool armed = m_delProp == p.id;
				ListRowSpec spec;
				spec.name = p.name.empty() ? p.model.c_str() : p.name.c_str();
				spec.meta = armed ? T("Click again to confirm") : (p.solid ? Fmt("%s \xC2\xB7 %s", T("CS2 asset"), T("Solid")) : T("CS2 asset"));
				spec.selected = sel;
				spec.marker = ListRowSpec::Marker::Square;
				spec.markerColor = p.solid ? Ink::Ok : Edge::View;
				const Rect r(area.min.x, ry, area.max.x, ry + rowH);
				ImGui::PushID(1000 + i);
				if (ListRow("prop", Rect(r.min.x, r.min.y, r.max.x - delW, r.max.y), spec) && on) {
					c.act.Run("mirv_filmmaker props select %d", p.id);
					c.act.Run("mirv_filmmaker sceneeditor select prop %d", p.id);
				}
				if (sel) ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(r.max.x - delW, r.min.y), r.max, Acc().tint);
				const float bs = S(26.0f);
				const Rect del(r.max.x - delW + (delW - bs) * 0.5f, r.Center().y - bs * 0.5f, r.max.x - (delW - bs) * 0.5f, r.Center().y + bs * 0.5f);
				if (armed && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsMouseHoveringRect(del.min, del.max)) m_delProp = 0;
				if (IconButton("del", del, Icon::Trash, armed ? ButtonKind::DangerFill : ButtonKind::Ghost, on,
						armed ? T("Click again to confirm") : T("Delete"))) {
					if (!armed) { m_delProp = p.id; m_delPropAt = now; }
					else if (ImGui::GetIO().MouseClickedLastCount[ImGuiMouseButton_Left] < 2) {
						c.act.Run("mirv_filmmaker props remove %d", p.id);
						m_delProp = 0;
					}
				}
				ImGui::PopID();
			}
			y += (float)pn * rowH;
		}
		ImGui::EndDisabled();
		return y - (area.min.y - scroll) + S(8.0f);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const SE& se = c.m.sceneEditor;
		h.caption = T("Scene editor");
		static char title[160];
		if (const SE::Track* t = se.SelectedTrack()) {
			h.title = Ellipsize(FontRole::Title, t->name.c_str(), S(280.0f), title, sizeof(title));
			h.titleNote = Fmt("\xC2\xB7 %s", TrackKind(*t));
		} else if (const SO::Prop* p = SelectedProp(c)) {
			h.title = Ellipsize(FontRole::Title, p->name.empty() ? p->model.c_str() : p->name.c_str(), S(280.0f), title, sizeof(title));
			h.titleNote = Fmt("\xC2\xB7 %s", T("CS2 asset"));
		} else {
			h.title = T("Nothing selected");
			h.titleNote = nullptr;
		}
		h.summary = nullptr;   // the inspector's first line says what to pick
	}

	// The editor's on/off switch.
	float HeadActionsWidth(PanelCtx&) override {
		return std::max(TextSize(FontRole::SmallStrong, T("On")).x, TextSize(FontRole::SmallStrong, T("Off")).x) + S(8.0f) + S(Metric::SwitchW);
	}
	void HeadActions(PanelCtx& c, const Rect& r) override {
		const SE& se = c.m.sceneEditor;
		const float cy = r.Center().y;
		const Rect sw(r.max.x - S(Metric::SwitchW), cy - S(12.0f), r.max.x, cy + S(12.0f));
		bool on = se.enabled;
		if (Switch("editor", sw, on, se.available || se.enabled))
			c.act.Run("mirv_filmmaker sceneeditor %s", se.enabled ? "off" : "on");
		Tooltip(se.available || se.enabled ? nullptr : T("Load a demo or start a private match to use the scene editor."));
		const char* word = se.enabled ? T("On") : T("Off");
		TextIn(ImGui::GetWindowDrawList(), FontRole::SmallStrong, Rect(r.min.x, sw.min.y, sw.min.x - S(8.0f), sw.max.y),
			se.enabled ? Acc().base : Ink::Muted, word, 1.0f);
	}

	// ------------------------------------------------------------------------------------- inspector
	int Tabs(PanelCtx& c, const InspectorTab*& out) override {
		static const InspectorTab actor[] = {
			{ TX("Actor"), "config.scene.placement config.scene.actor", "Gizmo" },
			{ TX("Timing"), "config.scene.timing config.scene.cues", "Animation cues" },
			{ TX("Animations"), "config.scene.catalog", "Add actor" },
			{ TX("Props"), "config.scene.props" },
			{ TX("Scene file"), "config.scene.file config.scene.view", "Fly camera" },
		};
		static const InspectorTab prop[] = {
			{ TX("Placement"), "config.scene.placement" },
			{ TX("Animations"), "config.scene.catalog", "Add actor;Animation cues" },
			{ TX("Props"), "config.scene.props" },
			{ TX("Scene file"), "config.scene.file config.scene.view", "Fly camera" },
		};
		static const InspectorTab none[] = {
			{ TX("Scene file"), "config.scene.file.idle config.scene.view", "Fly camera" },
			{ TX("Animations"), "config.scene.catalog", "Add actor;Animation cues" },
			{ TX("Props"), "config.scene.props" },
		};
		const SE& se = c.m.sceneEditor;
		if (!se.enabled) { out = nullptr; return 0; }
		if (se.SelectedTrack()) { out = actor; return 5; }
		if (SelectedProp(c)) { out = prop; return 4; }
		out = none;
		return 3;
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const SE& se = c.m.sceneEditor;
		if (!se.enabled) {
			OffState(c, col);
			return;
		}
		if (!se.status.empty()) NoteRow(col, se.status.c_str());

		const SE::Track* t = se.SelectedTrack();
		const SO::Prop* p = SelectedProp(c);
		if (t) {
			PlacementGroup(c, col, *t);
			ActorGroup(c, col, *t);
			TimingGroup(c, col, *t);
			const int nCues = (int)t->cues.size();
			if (Group(c, col, "config.scene.cues", T("Animation cues"), true, TN(nCues, "{0} cue", "{0} cues"))) CuesGroup(c, col, *t);
		} else if (p) {
			PropGroup(c, col, *p);
		} else {
			NoteRow(col, T("Click a prop or actor in the game view, or pick one in the list, to edit it."));
		}

		// What you add from.
		if (Group(c, col, "config.scene.catalog", T("Animations"), false, se.catalog.empty() ? nullptr : TN((int)se.catalog.size(), "{0} animation", "{0} animations")))
			CatalogGroup(c, col);
		if (Group(c, col, "config.scene.props", T("Props"), false)) PropsGroup(c, col);

		// The scene as a whole.
		// Open when nothing is selected (it is then the one thing to do here), a closed drawer otherwise.
		if (Group(c, col, !t && !p ? "config.scene.file.idle" : "config.scene.file", T("Scene file"), !t && !p, se.takesUnsaved ? T("Unsaved changes") : nullptr)) FileGroup(c, col);
		if (Group(c, col, "config.scene.view", T("Viewport"), false, se.flyCam ? T("Flying") : nullptr)) ViewGroup(c, col);
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const SE& se = c.m.sceneEditor;
		s.mode = T("Scene editor");
		// Never draw "Off" in the active accent badge slot (GAZE-07): reserve badge strictly for active states.
		s.badge = !se.enabled ? nullptr : se.recording ? T("Recording") : se.playing ? T("Playing") : se.takesUnsaved ? T("Unsaved") : nullptr;
		if (const SE::Track* t = se.SelectedTrack()) {
			s.headline = t->name.c_str();
			s.headlineNote = se.enabled ? TrackKind(*t) : T("Off");
		} else if (const SO::Prop* p = SelectedProp(c)) {
			s.headline = p->name.empty() ? p->model.c_str() : p->name.c_str();
			s.headlineNote = se.enabled ? T("CS2 asset") : T("Off");
		} else {
			s.headline = T("Nothing selected");
			s.headlineNote = se.enabled ? nullptr : T("Off");
		}
		const char* time = Fmt("%.2fs", (double)se.playheadTick / Rate(se));
		char tracks[96];
		std::snprintf(tracks, sizeof(tracks), "%s", TN((int)se.tracks.size(), "{0} track", "{0} tracks"));
		s.detail = Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", tracks, time, se.pathMode ? T("Walk") : se.rotate ? T("Rotate") : T("Move"));
	}

	// Every key the editor uses, once.
	int Shortcuts(PanelCtx&, const Shortcut*& out) override {
		static const Shortcut keys[] = {
			{ { "LMB" }, 1, TX("Select, or drag a handle") },
			{ { "Shift" }, 1, TX("Snap while dragging") },
			{ { "RMB", "WASD" }, 2, TX("Fly around") },
			{ { "G" }, 1, TX("Fly camera on or off") },
			{ { "Esc" }, 1, TX("Cancel") },
		};
		out = keys;
		return (int)(sizeof(keys) / sizeof(keys[0]));
	}

	bool OwnsTimeline(PanelCtx& c) override { return c.m.sceneEditor.enabled && (c.m.shell.context != ShellModel::Context::Demo || !c.m.sceneEditor.tracks.empty()); }
	void Timeline(PanelCtx& c, const Rect& area, TimelineMode mode) override { SceneEd::Timeline(c, area, mode); }
	void Overlay(PanelCtx& c, const Rect& game) override { SceneEd::Overlay(c, game); }
	bool Escape(PanelCtx& c) override {
		const double now = ImGui::GetTime();
		if (m_delTake >= 0 && now - m_delTakeAt > 4.0) m_delTake = -1;
		if (m_delProp > 0 && now - m_delPropAt > 4.0) m_delProp = 0;
		if (m_delCue >= 0 && now - m_delCueAt > 4.0) m_delCue = -1;
		if (m_straightenArmed && now - m_straightenAt > 4.0) m_straightenArmed = false;
		if (m_delTake >= 0 || m_delProp > 0 || m_delCue >= 0 || m_straightenArmed || m_confirmLoad) {
			DisarmAll();
			return true;
		}
		return GizmoEscape(c);
	}
	void Leave(PanelCtx& c) override {
		DisarmAll();
		GizmoLeave(c);
	}

private:
	char m_animQueryBuf[64] = {};
	char m_propQueryBuf[64] = {};
	std::string m_animView;   // the animation the preview plays
	bool m_catalogAsked = false;
	bool m_propsAsked = false;

	// Transient destructive-safety arming (never persisted in shell state).
	int m_delTake = -1;
	std::string m_delName;
	double m_delTakeAt = -100.0;
	int m_delProp = 0;
	double m_delPropAt = -100.0;
	int m_delCue = -1;
	double m_delCueAt = -100.0;
	bool m_straightenArmed = false;
	double m_straightenAt = -100.0;
	bool m_confirmLoad = false;

	void DisarmAll() {
		m_delTake = -1;
		m_delProp = 0;
		m_delCue = -1;
		m_straightenArmed = false;
		m_confirmLoad = false;
	}

	static const SO::Prop* SelectedProp(PanelCtx& c) {
		const SE& se = c.m.sceneEditor;
		if (se.selKind != SE::Sel::Prop || se.selProp == 0) return nullptr;
		return c.m.sceneObjects.FindProp(se.selProp);
	}

	// ----------------------------------------------------------------------------- off
	static void OffState(PanelCtx& c, Column& col) {
		const SE& se = c.m.sceneEditor;
		if (!se.available) {
			NoticeBanner("offnoavail", col, NoticeTone::Warn, T("Scene editor"),
				T("Load a demo or start a private match to use the scene editor."));
			return;
		}
		NoteRow(col, T("Turn the scene editor on to place props and actors, move them and set when they start."));
		const Rect r = col.Row(Surf().controlH);
		if (Button("turnon", Rect(r.min.x, r.min.y, r.min.x + ButtonWidth(T("Turn on scene editor")), r.max.y), T("Turn on scene editor"), ButtonKind::Primary))
			c.act.Run("mirv_filmmaker sceneeditor on");
	}

	// ----------------------------------------------------------------------------- the selection
	// The Walk gizmo: what to do with the line, how far it was changed, and the ways back.
	void WalkRows(PanelCtx& c, Column& col, const SE::Track& t) {
		const SE& se = c.m.sceneEditor;
		if (!se.pathEditable) {
			NoteRow(col, t.placedActor ? T("A placed actor stands still. Record a take to have a walk to change.")
				: T("This bot follows someone. Set Walks to As recorded in Bots to change its own walk."), Ink::Warn);
			return;
		}
		NoteRow(col, T("Drag any part of the line on the ground. The bot goes there at the same moment and joins its old walk again after."));
		if (se.PathTooFast())
			NoteRow(col, TF("Part of this walk needs {0} units a second. Bots run {1} at most, so it will cut the corner. Pull the line less far.",
				Fmt("%.0f", (double)se.pathFastest), Fmt("%.0f", (double)SE::kFastestRun)), Ink::Warn);
		const double now = ImGui::GetTime();
		if (m_straightenArmed && (se.pathBends <= 1 || now - m_straightenAt > 4.0)) m_straightenArmed = false;
		const char* labels[] = { T("Remove point"), Either(m_straightenArmed, T("Click again to confirm"), T("Straighten")) };
		const ButtonKind kinds[] = { ButtonKind::Plain, m_straightenArmed ? ButtonKind::DangerFill : ButtonKind::Plain };
		const bool enabled[] = { se.pathSelected, se.pathBends > 0 };
		const char* tips[] = { T("Removes the selected point. Click a dot on the line to select it."), T("Removes every change, so the bot walks where you walked.") };
		const int b = LookSc::ButtonRow(col, "walk", labels, 2, kinds, enabled, tips);
		if (b == 0) { m_straightenArmed = false; c.act.Run("mirv_filmmaker sceneeditor path remove"); }
		if (b == 1) {
			if (se.pathBends <= 1 || m_straightenArmed) {
				m_straightenArmed = false;
				c.act.Run("mirv_filmmaker sceneeditor path clear");
			} else {
				m_straightenArmed = true;
				m_straightenAt = now;
			}
		}
		// The way out, where the eye is while the line is dragged: back to the bot this was opened from.
		if (Button("walkdone", col.Row(Surf().controlH), T("Done, back to my view"), ButtonKind::Primary)) {
			c.act.Run("mirv_filmmaker sceneeditor mode move");
			c.act.Run("mirv_filmmaker sceneeditor myview");
			NavigateTo(c, "config.bots");
		}
		Tooltip(T("Keeps the walk, turns the free camera off and opens Bots again."));
	}

	void PlacementGroup(PanelCtx& c, Column& col, const SE::Track& t) {
		const SE& se = c.m.sceneEditor;
		const int ti = se.selTrack;
		if (!Group(c, col, "config.scene.placement", T("Placement"), true)) return;
		{
			const char* modes[] = { T("Move"), T("Rotate"), T("Walk") };
			int mode = se.pathMode ? 2 : se.rotate ? 1 : 0;
			if (SegmentedRow("gizmo", col, T("Gizmo"), modes, 3, mode, true))
				c.act.Run("mirv_filmmaker sceneeditor mode %s", mode == 2 ? "path" : mode == 1 ? "rotate" : "move");
			Tooltip(T("What the handles in the game view do: move the actor along an axis, turn it, or change where it walks."));
		}
		if (se.pathMode) WalkRows(c, col, t);
		ScrubSpec pos;
		pos.perPixel = 0.5f;
		pos.step = 1.0f;
		float v = 0.0f;
		const int axis = Scrub::Row3("offset", col, T("Offset"), t.offsetPos, pos, true, v,
			T("How far the actor is moved from where it was recorded or placed, in game units."));
		ScrubSpec yaw;
		yaw.perPixel = 1.0f;
		yaw.step = 1.0f;
		yaw.unit = "\xC2\xB0";
		float y = 0.0f;
		const bool yawed = Scrub::Row1("yaw", col, T("Yaw"), t.offsetYaw, yaw, true, y, T("Turns the actor around the vertical axis."));
		if (axis >= 0 || yawed) {
			float next[4] = { t.offsetPos[0], t.offsetPos[1], t.offsetPos[2], t.offsetYaw };
			if (axis >= 0) next[axis] = v;
			if (yawed) next[3] = y;
			c.act.Run("mirv_filmmaker sceneeditor offset %d %.1f %.1f %.1f %.1f", ti, next[0], next[1], next[2], next[3]);
		}
		const bool offsetDirty = std::fabs(t.offsetPos[0]) > 0.05f || std::fabs(t.offsetPos[1]) > 0.05f
			|| std::fabs(t.offsetPos[2]) > 0.05f || std::fabs(t.offsetYaw) > 0.05f;
		const char* labels[] = { T("Snap to floor"), T("Reset offset") };
		const bool en[] = { true, offsetDirty };
		const char* tips[] = { T("Rest the actor on the floor under it."), T("Puts the actor back where it was recorded or placed.") };
		const int b = FitButtonRow(col, "trackacts", nullptr, labels, 2, nullptr, en, tips);
		if (b == 0) c.act.Run("mirv_filmmaker sceneeditor snapfloor %d", ti);
		if (b == 1) c.act.Run("mirv_filmmaker sceneeditor resetoffset %d", ti);
	}

	static void ActorGroup(PanelCtx& c, Column& col, const SE::Track& t) {
		const SE& se = c.m.sceneEditor;
		const int ti = se.selTrack;
		if (!Group(c, col, "config.scene.actor", T("Actor"), true)) return;
		const char* teams[] = { T("Terrorist"), T("Counter-Terrorist") };
		int team = t.team == 2 ? 0 : 1;
		if (RenderParts::ChoiceRow("team", col, T("Team"), teams, 2, team, true))
			c.act.Run("mirv_filmmaker sceneeditor team %d %s", ti, team == 0 ? "t" : "ct");
		bool en = t.enabled;
		if (SwitchRow("enabled", col, T("Play in scene"), en, t.enabled ? T("On") : T("Muted"), true))
			c.act.Run("mirv_filmmaker sceneeditor enable %d %s", ti, t.enabled ? "off" : "on");
		Tooltip(T("Muted actors stay in the scene but do not play."));
		if (!t.placedActor) {
			bool hold = t.holdFire;
			if (SwitchRow("holdfire", col, T("Never fires"), hold, t.holdFire ? T("On") : T("Off"), true))
				c.act.Run("mirv_filmmaker sceneeditor holdfire %d %s", ti, t.holdFire ? "off" : "on");
			Tooltip(T("Plays everything else in the take, without shooting or throwing."));
		}
	}

	static void TimingGroup(PanelCtx& c, Column& col, const SE::Track& t) {
		const SE& se = c.m.sceneEditor;
		if (!Group(c, col, "config.scene.timing", T("Timing"), true)) return;
		const double rate = Rate(se);
		ScrubSpec sp;
		sp.perPixel = 0.01f;
		sp.step = (float)(1.0 / rate);
		sp.min = 0.0f;
		sp.max = 3600.0f;
		sp.decimals = 2;
		sp.unit = " s";
		float v = 0.0f;
		if (Scrub::Row1("start", col, T("Start"), (float)((double)t.delayTicks / rate), sp, true, v,
				T("When this track starts in the scene. Drag its bar on the timeline to move it too."))) {
			const int ticks = std::max(0, (int)std::lround((double)v * rate));
			if (ticks != t.delayTicks) c.act.Run("mirv_filmmaker sceneeditor delay %d %d", se.selTrack, ticks);
		}
		const Rect row = col.Row();
		CfgCam::RowCaption(Rect(row.min.x, row.min.y, row.min.x + CfgCam::LabelWidth(T("Length")), row.max.y), T("Length"), true);
		TextIn(ImGui::GetWindowDrawList(), FontRole::Num, Rect(row.min.x + CfgCam::LabelWidth(T("Length")), row.min.y, row.max.x, row.max.y), Ink::Muted,
			Fmt("%.2f s", (double)t.durationTicks / rate), 0.0f);
	}

	static void PropGroup(PanelCtx& c, Column& col, const SO::Prop& p) {
		if (!Group(c, col, "config.scene.placement", T("Placement"), true)) return;
		bool solid = p.solid;
		if (SwitchRow("solid", col, T("Solid"), solid, p.solid ? T("On") : T("Off"), true))
			c.act.Run("mirv_filmmaker props set %d solid %d", p.id, p.solid ? 0 : 1);
		Tooltip(T("Players and bots stand on it and cannot walk through it."));
		const char* labels[] = { T("Snap to floor"), T("Remove") };
		const ButtonKind kinds[] = { ButtonKind::Plain, ButtonKind::Danger };
		const char* tips[] = { T("Rest the prop on the floor under it."), nullptr };
		const int b = LookSc::ButtonRow(col, "propacts", labels, 2, kinds, nullptr, tips);
		if (b == 0) c.act.Run("mirv_filmmaker props floor %d", p.id);
		if (b == 1) c.act.Run("mirv_filmmaker props remove %d", p.id);
		NoteRow(col, T("Drag the arrows in the game view to move it."));
	}

	void CuesGroup(PanelCtx& c, Column& col, const SE::Track& t) {
		const SE& se = c.m.sceneEditor;
		const double now = ImGui::GetTime();
		if (m_delCue >= 0 && (now - m_delCueAt > 4.0 || m_delCue >= (int)t.cues.size())) m_delCue = -1;
		if (t.cues.empty()) {
			NoteRow(col, T("No animation cues on this track yet."));
		}
		const int ti = se.selTrack;
		const double rate = Rate(se);
		const int open = t.cues.empty() ? -1 : std::min(SelectedCue(c), (int)t.cues.size() - 1);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		for (size_t i = 0; i < t.cues.size(); ++i) {
			const SE::Cue& q = t.cues[i];
			const bool isOpen = (int)i == open;
			const bool armed = m_delCue == (int)i;
			ImGui::PushID((int)i);
			// The cue's line: its clip and start; a click opens it, × arms then removes it.
			const Rect r = col.Row(28.0f);
			const float xw = S(28.0f);
			const Rect hit(r.min.x, r.min.y, r.max.x - xw - S(4.0f), r.max.y);
			const ImGuiID iid = ImGui::GetID("cue");
			ImGui::ItemAdd(ImRect(hit.min, hit.max), iid);
			bool hovered = false, held = false;
			if (ImGui::ButtonBehavior(ImRect(hit.min, hit.max), iid, &hovered, &held)) SelectCue(c, (int)i);
			dl->AddRectFilled(r.min, r.max, armed ? Ink::DangerTint : isOpen ? Acc().tint : (hovered ? Wash(0x0c) : Wash(0x06)), S(3.0f));
			if (isOpen) dl->AddRectFilled(r.min, ImVec2(r.min.x + S(2.0f), r.max.y), Acc().base);
			const char* when = Fmt("%.2f s", (double)q.startTick / rate);
			// The time's slot is the width of the widest time it can show, so the clip name never shifts.
			const float ww = TextSize(FontRole::NumSmall, Fmt("%.2f s", std::max(99.99, (double)q.startTick / rate))).x;
			char nb[160];
			const char* name = q.display.empty() ? q.clip.c_str() : q.display.c_str();
			TextIn(dl, FontRole::BodyStrong, Rect(r.min.x + S(10.0f), r.min.y, hit.max.x - ww - S(10.0f), r.max.y), isOpen ? Ink::Strong : Ink::Body,
				Ellipsize(FontRole::BodyStrong, name, hit.max.x - ww - S(20.0f) - r.min.x, nb, sizeof(nb)), 0.0f);
			TextIn(dl, FontRole::NumSmall, Rect(hit.max.x - ww - S(6.0f), r.min.y, hit.max.x - S(6.0f), r.max.y), Ink::Muted, when, 1.0f);
			const Rect rmR(r.max.x - xw, r.min.y + S(1.0f), r.max.x, r.max.y - S(1.0f));
			if (armed && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsMouseHoveringRect(rmR.min, rmR.max)) m_delCue = -1;
			if (IconButton("rm", rmR, Icon::Close, armed ? ButtonKind::DangerFill : ButtonKind::Ghost, true,
					armed ? T("Click again to confirm") : T("Remove"))) {
				if (!armed) { m_delCue = (int)i; m_delCueAt = now; }
				else if (ImGui::GetIO().MouseClickedLastCount[ImGuiMouseButton_Left] < 2) {
					c.act.Run("mirv_filmmaker sceneeditor cue remove %d %d", ti, (int)i);
					m_delCue = -1;
				}
			}
			if (isOpen) {
				col.Gap(2.0f);
				// When it starts inside the track.
				ScrubSpec st;
				st.perPixel = 0.01f;
				st.step = (float)(1.0 / rate);
				st.min = 0.0f;
				st.max = 3600.0f;
				st.decimals = 2;
				st.unit = " s";
				float sv = 0.0f;
				if (Scrub::Row1("cuestart", col, T("Start"), (float)((double)q.startTick / rate), st, true, sv,
						T("Seconds after the track starts. Drag the cue on the timeline to move it too."))) {
					const int ticks = std::max(0, (int)std::lround((double)sv * rate));
					if (ticks != q.startTick) c.act.Run("mirv_filmmaker sceneeditor cue move %d %d %d", ti, (int)i, ticks);
				}
				float speed = q.speed, bin = q.blendIn, bout = q.blendOut;
				bool loop = q.loop, upper = q.upper;
				bool send = false;
				SliderSpec sp;
				sp.min = 0.1f; sp.max = 3.0f; sp.step = 0.05f;
				if (CommitSlider("speed", col, T("Speed"), q.speed, sp, "%.2f\xC3\x97", true, speed)) send = true;
				if (SwitchRow("loop", col, T("Repeat"), loop, q.loop ? T("On") : T("Off"), true)) { loop = !q.loop; send = true; }
				Tooltip(T("Plays the animation again when it ends, until the cue ends."));
				if (SwitchRow("upper", col, T("Upper body only"), upper, q.upper ? T("On") : T("Off"), true)) { upper = !q.upper; send = true; }
				Tooltip(T("Plays the animation on the upper body, so the legs keep their own movement."));
				SliderSpec bs;
				bs.min = 0.0f; bs.max = 2.0f; bs.step = 0.05f;
				if (CommitSlider("bin", col, T("Blend in"), q.blendIn, bs, "%.2f s", true, bin)) send = true;
				if (CommitSlider("bout", col, T("Blend out"), q.blendOut, bs, "%.2f s", true, bout)) send = true;
				if (send)
					c.act.Run("mirv_filmmaker sceneeditor cue edit %d %d %.2f %d %d %.2f %.2f", ti, (int)i, speed, loop ? 1 : 0, upper ? 1 : 0, bin, bout);
				col.Gap(4.0f);
			}
			ImGui::PopID();
		}
		// The way to the picker.
		const Rect r = col.Row(Surf().controlH);
		if (Button("addcue", Rect(r.min.x, r.min.y, r.min.x + ButtonWidth(T("Add animation")), r.max.y), T("Add animation"), ButtonKind::Plain))
			ShowGroup(c, "config.scene.catalog");
		Tooltip(T("Opens the animation list: pick one to add it to this track at the playhead."));
	}

	// ----------------------------------------------------------------------------- what you add from
	void CatalogGroup(PanelCtx& c, Column& col) {
		const SE& se = c.m.sceneEditor;
		if (se.catalog.empty() && !m_catalogAsked) {
			m_catalogAsked = true;
			c.act.Run("mirv_filmmaker sceneeditor catalog");
		}
		const bool queryChanged = SearchField("animsearch", col.Row(Metric::SegH + 2.0f), m_animQueryBuf, (int)sizeof(m_animQueryBuf),
			T("Search animations: shoot, signal, walk, explosion\xE2\x80\xA6"), nullptr);
		const std::string query(m_animQueryBuf);
		const SE::Track* t = se.SelectedTrack();
		std::vector<int> hits;
		hits.reserve(se.catalog.size());
		const SE::Clip* view = nullptr;   // the animation the mouse was last on, while it is still listed
		for (size_t i = 0; i < se.catalog.size(); ++i) {
			const SE::Clip& k = se.catalog[i];
			if (!Contains(k.id, query) && !Contains(k.name, query)) continue;
			if (!view || k.id == m_animView) view = &k;
			hits.push_back((int)i);
		}
		{
			StageClip s;
			std::string meta;
			if (view) {
				s = OnStage(*view);
				meta = std::string(Fmt("%.1fs", (double)view->duration)) + " \xC2\xB7 " + (view->loopable ? T("Loop") : T("One-shot"));
				s.meta = meta.c_str();
			}
			s.empty = se.catalog.empty() ? T("Loading animations\xE2\x80\xA6") : T("No animations match your search.");
			ModelStageCard("preview", col, s, 200.0f);
		}
		if (hits.empty()) {
			if (!se.catalog.empty() && m_animQueryBuf[0]) {
				if (EmptyState("animzero", col, Icon::Search, T("No animations match your search."), nullptr, T("Clear search")))
					m_animQueryBuf[0] = '\0';
			} else {
				NoteRow(col, se.catalog.empty() ? T("Loading animations\xE2\x80\xA6") : T("No animations match your search."));
			}
			return;
		}
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const char* placeL = T("New actor");
		const char* cueL = T("Add cue");
		const float rowPx = S(kAnimRowH);
		const float visibleRows = std::min<float>((float)hits.size(), 6.5f);
		const Rect box = col.Take(kAnimRowH * visibleRows + 6.0f);
		SurfaceBox(dl, box, S(Surf().cardRadius), Surf().well);
		dl->AddRect(box.min, box.max, Surf().lineFaint, S(Surf().cardRadius));
		const Rect area = box.Inset(S(3.0f));
		if (queryChanged) {
			ImGui::PushID("animlist");
			ImGui::GetStateStorage()->SetFloat(ImGui::GetID("scroll"), 0.0f);
			ImGui::PopID();
		}
		const float scroll = BeginScroll("animlist", area);
		const int first = std::max(0, (int)std::floor(scroll / rowPx));
		const int last = std::min((int)hits.size(), std::max(0, (int)std::ceil((scroll + area.H()) / rowPx)));
		const float bh = S(Surf().controlH);
		const float wp = ButtonWidth(placeL), wc = ButtonWidth(cueL), gap = S(6.0f);
		const bool demo = c.m.shell.context == ShellModel::Context::Demo;
		for (int idx = first; idx < last; ++idx) {
			const int ci = hits[(size_t)idx];
			const SE::Clip& k = se.catalog[(size_t)ci];
			ImGui::PushID(ci);
			const float y = area.min.y - scroll + rowPx * (float)idx;
			const Rect full(area.min.x, y, area.max.x, y + rowPx);
			const float by = full.Center().y - bh * 0.5f;
			const Rect r(full.min.x + S(4.0f), by, full.max.x - S(4.0f), by + bh);
			char nb[160];
			const float nameL = full.min.x + ModelThumbW(), nameR = r.max.x - wp - wc - gap * 2.0f;
			if (ImGui::IsMouseHoveringRect(full.min, full.max) && ImGui::IsWindowHovered()) m_animView = k.id;
			const bool live = view && view->id == k.id;
			ModelThumb(Rect(full.min.x - S(6.0f), full.min.y, full.max.x, full.max.y), OnStage(k), live);
			TextIn(dl, FontRole::Body, Rect(nameL, r.min.y, nameR, r.max.y), live ? Ink::Strong : Ink::Body,
				Ellipsize(FontRole::Body, k.name.empty() ? k.id.c_str() : k.name.c_str(), std::max(S(24.0f), nameR - nameL - S(4.0f)), nb, sizeof(nb)), 0.0f);
			if (Button("place", Rect(nameR + gap, r.min.y, nameR + gap + wp, r.max.y), placeL, ButtonKind::Plain, !demo))
				c.act.Run("mirv_filmmaker sceneeditor placeactor %s", k.id.c_str());
			Tooltip(demo ? T("Takes and actors need a private match. They do not work in demo playback.")
				: T("Places an actor with this animation where you look."));
			// Avoid 7 competing Primary buttons: highlight only the hovered/live row with Toggled.
			if (Button("cue", Rect(r.max.x - wc, r.min.y, r.max.x, r.max.y), cueL, (live && t) ? ButtonKind::Toggled : ButtonKind::Plain, t != nullptr))
				c.act.Run("mirv_filmmaker sceneeditor cue add %d %s", se.selTrack, k.id.c_str());
			Tooltip(t ? T("Adds this animation to the selected track at the playhead.") : T("Select a track to add this animation to it."));
			ImGui::PopID();
		}
		EndScroll("animlist", area, rowPx * (float)hits.size());
		col.Gap(Metric::RowGap);
	}

	static StageClip OnStage(const SE::Clip& k) {
		StageClip s;
		s.id = k.id.c_str();
		s.name = k.name.empty() ? s.id : k.name.c_str();
		s.duration = (double)k.duration;
		return s;
	}

	void PropsGroup(PanelCtx& c, Column& col) {
		const SO& so = c.m.sceneObjects;
		if (so.total == -1 && !m_propsAsked) {
			m_propsAsked = true;
			c.act.Run("mirv_filmmaker props search \"%s\" all 40", m_propQueryBuf);
		}
		const bool queryChanged = SearchField("propsearch", col.Row(Metric::SegH + 2.0f), m_propQueryBuf, (int)sizeof(m_propQueryBuf),
			T("Search CS2 models: wood, tree, grass, rock, car\xE2\x80\xA6"), nullptr);
		if (queryChanged) {
			char* w = m_propQueryBuf;
			for (const char* p = m_propQueryBuf; *p; ++p)
				if (*p != '"') *w++ = *p;
			*w = '\0';
			c.act.Run("mirv_filmmaker props search \"%s\" all 40", m_propQueryBuf);
		}
		if (so.results.empty()) {
			if (so.total != -1 && m_propQueryBuf[0]) {
				if (EmptyState("propzero", col, Icon::Search, T("No models match your search."), nullptr, T("Clear search"))) {
					m_propQueryBuf[0] = '\0';
					c.act.Run("mirv_filmmaker props search \"\" all 40");
				}
			} else {
				NoteRow(col, so.total == -1 ? T("Loading models\xE2\x80\xA6") : T("No models match your search."));
			}
		} else {
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const char* placeL = T("Place");
			const float rowH = Surf().controlH + 4.0f;
			const float rowPx = S(rowH);
			const float visibleRows = std::min<float>((float)so.results.size(), 6.5f);
			const Rect box = col.Take(rowH * visibleRows + 6.0f);
			SurfaceBox(dl, box, S(Surf().cardRadius), Surf().well);
			dl->AddRect(box.min, box.max, Surf().lineFaint, S(Surf().cardRadius));
			const Rect area = box.Inset(S(3.0f));
			if (queryChanged) {
				ImGui::PushID("proplist");
				ImGui::GetStateStorage()->SetFloat(ImGui::GetID("scroll"), 0.0f);
				ImGui::PopID();
			}
			const float scroll = BeginScroll("proplist", area);
			const int first = std::max(0, (int)std::floor(scroll / rowPx));
			const int last = std::min((int)so.results.size(), std::max(0, (int)std::ceil((scroll + area.H()) / rowPx)));
			const float wp = ButtonWidth(placeL), bh = S(Surf().controlH);
			for (int idx = first; idx < last; ++idx) {
				const SO::Result& r0 = so.results[(size_t)idx];
				ImGui::PushID(idx);
				const float y = area.min.y - scroll + rowPx * (float)idx;
				const float by = y + (rowPx - bh) * 0.5f;
				const Rect r(area.min.x + S(4.0f), by, area.max.x - S(4.0f), by + bh);
				const float nameR = r.max.x - wp - S(6.0f);
				char nb[160];
				TextIn(dl, FontRole::Body, Rect(r.min.x, r.min.y, nameR, r.max.y), Ink::Body,
					Ellipsize(FontRole::Body, r0.name.empty() ? r0.model.c_str() : r0.name.c_str(), std::max(S(24.0f), nameR - r.min.x - S(4.0f)), nb, sizeof(nb)), 0.0f);
				if (Button("place", Rect(r.max.x - wp, r.min.y, r.max.x, r.max.y), placeL, ButtonKind::Plain)) {
					c.act.Run("mirv_filmmaker props solidnew on");
					c.act.Run("mirv_filmmaker props place %s", r0.model.c_str());
				}
				Tooltip(T("Places the model where you click in the game view. Esc cancels."));
				ImGui::PopID();
			}
			EndScroll("proplist", area, rowPx * (float)so.results.size());
			col.Gap(Metric::RowGap);
		}
		if (Button("openlib", col.Row(Surf().controlH), T("Library"), ButtonKind::Quiet)) {
			LookSc::St().page = 1;
			OpenLookCard(c, LookCard::Objects);
		}
	}

	// ----------------------------------------------------------------------------- the scene as a whole
	void FileGroup(PanelCtx& c, Column& col) {
		const SE& se = c.m.sceneEditor;
		const bool demo = c.m.shell.context == ShellModel::Context::Demo;
		const char* noTakes = T("Takes and actors need a private match. They do not work in demo playback.");
		// Loading over takes that were never saved asks first (transient state, never persisted).
		if (!se.takesUnsaved || demo) m_confirmLoad = false;
		if (m_confirmLoad) {
			const int r = ConfirmRow(col, "load", T("Replace the current takes with the saved scene?"), T("Load scene"));
			if (r == 1) c.act.Run("mirv_filmmaker takes load scene");
			if (r != 0) m_confirmLoad = false;
		} else {
			const char* labels[] = { T("Save scene"), T("Load scene") };
			const bool lit[] = { se.takesUnsaved, false };
			const bool enabled[] = { !demo, !demo && se.sceneSaved };
			const char* tips[] = { demo ? noTakes : T("Saves the scene's takes for this map."),
				demo ? noTakes : !se.sceneSaved ? T("No saved scene for this map yet.") : T("Replaces the scene with the one saved for this map.") };
			const int b = FitButtonRow(col, "file", nullptr, labels, 2, lit, enabled, tips);
			if (b == 0) c.act.Run("mirv_filmmaker takes save scene");
			if (b == 1) {
				if (se.takesUnsaved) m_confirmLoad = true;
				else c.act.Run("mirv_filmmaker takes load scene");
			}
		}
		NoteRow(col, demo ? noTakes : se.takesUnsaved ? T("Unsaved changes. Save to keep them for this map.")
			: !se.sceneSaved ? T("No saved scene for this map yet.") : T("The scene is saved per map."));
	}

	static void ViewGroup(PanelCtx& c, Column& col) {
		const SE& se = c.m.sceneEditor;
		bool fly = se.flyCam;
		if (SwitchRow("flycam", col, T("Fly camera"), fly, se.flyCam ? T("On") : T("Off"), true))
			c.act.Run("mirv_filmmaker sceneeditor flycam toggle");
		Tooltip(T("Fly with W, A, S, D and the mouse. Press G or release the right button to get the pointer back."));
	}
};

} // namespace

Section* MakeConfigSceneSection() {
	static SceneSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
