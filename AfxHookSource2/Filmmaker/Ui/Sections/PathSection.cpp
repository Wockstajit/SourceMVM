// Camera › Path: the camera keys of the path, the selected key's lens, the whole path's curve and
// speed, the cameras and cuts, the key table and the dolly zoom. The commands are the ones the
// camera timeline (CameraTimelineCommand.cpp), the marker commands (MarkerCommand.cpp) and the camera
// tracks answer to; Docs/features/camera-editor-feature.md owns what each does.
//
// Rules kept from the Panorama inspector: mutually exclusive settings are segmented controls, and a
// row never appears or disappears as a value changes; a control that does not apply is disabled in
// place, so nothing reflows under the pointer.

#include "../UiSection.h"
#include "../UiShell.h"

#include "EffectsButtonRow.h"   // ConfirmRow

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

// The camera timeline's channel ids (CameraTimelineCommand.cpp setvalpreview).
constexpr int kChRoll = 5;
constexpr int kChFov = 6;
constexpr float kDefaultFov = 90.0f;
constexpr float kDefaultRoll = 0.0f;
// Per-Segment and Constant step through this ladder, not a slider.
constexpr float kSpeedSteps[] = { 0.2f, 0.5f, 0.8f, 1.0f };
constexpr int kTablePage = 8;

const char* EaseWord(CameraPathModel::Ease e) {
	switch (e) {
	case CameraPathModel::Ease::In: return "in";
	case CameraPathModel::Ease::Out: return "out";
	case CameraPathModel::Ease::InOut: return "inout";
	default: return "none";
	}
}

const char* EaseSummary(CameraPathModel::Ease e) {
	switch (e) {
	case CameraPathModel::Ease::In: return T("ease in");
	case CameraPathModel::Ease::Out: return T("ease out");
	case CameraPathModel::Ease::InOut: return T("ease in/out");
	default: return T("no ease");
	}
}

const char* RollText(float roll) {
	// A real minus sign, as the boards set it.
	return roll < 0.0f ? Fmt("\xE2\x88\x92%.1f\xC2\xB0", -roll) : Fmt("%.1f\xC2\xB0", roll);
}

bool CanPlayPathNow(const CameraPathModel& p) {
	return p.canPlay || p.keys.size() >= 2 || (!p.freeze && p.program);
}

bool IsSmoothDegraded(const CameraPathModel& p) {
	return p.smooth && (p.interpDegraded || p.keys.size() < 3);
}

int TrackKeyCount(const CameraPathModel& p, size_t i) {
	if (i >= p.tracks.size()) return 0;
	if ((int)i == p.activeTrack) return (int)p.keys.size();
	return p.tracks[i].keys;
}

bool TrackIsCutTo(const CameraPathModel& p, int trackIdx) {
	for (const CameraPathModel::Cut& cut : p.cuts)
		if (cut.track == trackIdx) return true;
	return false;
}

class PathSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Camera; }
	const char* Key() const override { return "camera.path"; }
	const char* Label() const override { return TX("Path"); }
	Icon RailIcon() const override { return Icon::Path; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }
	const char* ListTitle(PanelCtx&) override { return T("Path camera"); }
	const char* ListNote(PanelCtx& c) override {
		const CameraPathModel& p = c.m.path;
		const int n = (int)p.keys.size();
		if (n == 1 && !CanPlayPathNow(p)) return T("1 key \xC2\xB7 needs another");
		return TN(n, "{0} key", "{0} keys");
	}
	float ListActionsWidth(PanelCtx&) override { return ButtonWidth(T("+ Add")); }
	void ListActions(PanelCtx& c, const Rect& r) override {
		const CameraPathModel& p = c.m.path;
		const int n = (int)p.keys.size();
		// Strictly <= 1 solid Primary CTA per viewport:
		//   n == 0       -> inline EmptyState "Add camera key" holds Primary (+ Add stays Quiet)
		//   n == 1       -> "+ Add" holds Primary to guide placing the 2nd key
		//   canPlay      -> Inspector "Play path" / "Stop" holds Primary (+ Add stays Plain)
		const ButtonKind kind = (n == 1 && !CanPlayPathNow(p)) ? ButtonKind::Primary
			: (n == 0 ? ButtonKind::Quiet : ButtonKind::Plain);
		if (Button("add", r, T("+ Add"), kind)) c.act.Run("mirv_filmmaker camtl addkey");
		Tooltip(TF("Press {0} to place one", c.m.hud.movie.keyPlace.c_str()), c.m.hud.movie.keyPlace.c_str());
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const CameraPathModel& p = c.m.path;
		const float rowH = S(Metric::ListRowH);
		float y = area.min.y - scroll;
		const int n = (int)p.keys.size();
		// Reset transient clear confirmation when switching tracks or when empty.
		if (m_lastTrack != p.activeTrack || n == 0) {
			m_clearArmed = false;
			m_lastTrack = p.activeTrack;
		}
		if (n == 0) {
			Column col(Rect(area.min.x, y + S(Metric::SpaceSm), area.max.x, area.max.y + S(480.0f)), 0.0f, Metric::PadX);
			if (EmptyState("empty", col, Icon::Path, T("No camera keys"),
				TF("Press {0} to drop a camera key, move on in the demo and drop another. {1} plays the path.",
					c.m.hud.movie.keyPlace.c_str(), c.m.hud.movie.keyPlay.c_str()),
				T("Add camera key"), ButtonKind::Primary)) {
				c.act.Run("mirv_filmmaker camtl addkey");
			}
			y += S(Metric::SpaceSm) + col.Used() + S(Metric::SpaceSm);
			return y - (area.min.y - scroll);
		}

		const int first = std::max(0, (int)std::floor(scroll / rowH));
		const int last = std::min(n, std::max(0, (int)std::ceil((scroll + area.H()) / rowH)));
		for (int i = first; i < last; ++i) {
			const float ry = y + (float)i * rowH;
			const CameraPathModel::Key& k = p.keys[(size_t)i];
			ListRowSpec spec;
			spec.name = TF("Camera key {0}", i + 1);
			// Per-key differentiating metadata (tick + FOV, plus ease or non-zero roll) rather than
			// repeating the identical global curve label on every row.
			const char* tickStr = TF("Tick {0}", k.tick);
			const char* fovStr = TF("FOV {0}", Fmt("%.1f\xC2\xB0", k.fov));
			if (k.ease != CameraPathModel::Ease::None)
				spec.meta = Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", tickStr, fovStr, EaseSummary(k.ease));
			else if (std::fabs(k.roll) >= 0.05f)
				spec.meta = Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", tickStr, fovStr, RollText(k.roll));
			else
				spec.meta = Fmt("%s \xC2\xB7 %s", tickStr, fovStr);
			spec.trailing = ClockText(c.m.demo.Seconds(k.tick));
			spec.selected = i == p.selected;
			ImGui::PushID(i);
			if (ListRow("key", Rect(area.min.x, ry, area.max.x, ry + rowH), spec)) c.act.Run("mirv_filmmaker camtl select %d", i);
			ImGui::PopID();
		}
		y += (float)n * rowH;

		// Destructive clear all: non-persisted explicit Confirm (DangerFill) + Cancel (Quiet), Esc-disarmable.
		y += S(Metric::SpaceMd);
		Column clearCol(Rect(area.min.x, y, area.max.x, y + S(240.0f)), 0.0f, Metric::PadX);
		if (ConfirmedButton(clearCol, "clear", m_clearArmed, T("Clear all camera keys"),
			T("Click again to clear all"), T("Clear all"), T("Cancel"), n > 0)) {
			c.act.Run("mirv_filmmaker camtl clear");
		}
		y += clearCol.Used() + S(Metric::SpaceSm);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const CameraPathModel& p = c.m.path;
		const int n = (int)p.keys.size();
		const CameraPathModel::Key* k = p.Selected();
		if (n == 0) {
			h.caption = T("Path camera");
			h.title = T("Camera path");
			h.titleNote = nullptr;
			h.summary = nullptr;
			return;
		}
		h.caption = T("Selected camera key");
		if (k) {
			h.title = TF("Key {0} of {1}", p.selected + 1, n);
			h.titleNote = Fmt("\xC2\xB7 %s", TF("tick {0}", k->tick));
		} else {
			h.title = T("No key selected");
			h.titleNote = nullptr;
		}
		const char* curveWord = p.smooth
			? (IsSmoothDegraded(p) ? Fmt("%s (%d/3)", T("smooth"), n) : T("smooth"))
			: T("linear");
		const char* speed = p.speed == CameraPathModel::Speed::PerSegment ? TF("per-segment {0}x", Fmt("%.2f", k ? k->speedMul : 1.0f))
			: p.speed == CameraPathModel::Speed::Constant ? TF("constant {0}x", Fmt("%.2f", p.constSpeed)) : T("manual");
		if (k) {
			h.summary = Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", curveWord, EaseSummary(k->ease), speed);
		} else {
			h.summary = Fmt("%s \xC2\xB7 %s \xC2\xB7 %s \xC2\xB7 %s",
				TN(n, "{0} camera key", "{0} camera keys"), curveWord, T("no key"), speed);
		}
	}

	float HeadActionsWidth(PanelCtx&) override { return S(28.0f) * 2.0f + S(6.0f); }
	void HeadActions(PanelCtx& c, const Rect& r) override {
		const CameraPathModel& p = c.m.path;
		const int n = (int)p.keys.size();
		const bool canPrev = n > 0 && (p.selected < 0 || p.selected > 0);
		const bool canNext = n > 0 && (p.selected < 0 || p.selected < n - 1);
		const float w = S(28.0f), h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		if (IconButton("prev", Rect(r.max.x - w * 2.0f - S(6.0f), y, r.max.x - w - S(6.0f), y + h), Icon::ChevronLeft,
			ButtonKind::Plain, canPrev, T("Previous key")))
			c.act.Run("mirv_filmmaker camtl selectdelta -1");
		if (IconButton("next", Rect(r.max.x - w, y, r.max.x, y + h), Icon::ChevronRight, ButtonKind::Plain, canNext, T("Next key")))
			c.act.Run("mirv_filmmaker camtl selectdelta 1");
	}

	// ------------------------------------------------------------------------------------- inspector
	int Tabs(PanelCtx&, const InspectorTab*& out) override {
		static const InspectorTab tabs[] = {
			{ TX("Lens"), "camera.path.lens camera.path.curve", "FOV;Roll;Curve;Ease" },
			{ TX("Speed"), "camera.path.speed camera.path.dolly", "Timing;Duration;Dolly zoom" },
			{ TX("Cameras"), "camera.path.cameras", "Follow cuts" },
			{ TX("Key table"), "camera.path.table" },
		};
		out = tabs;
		return 4;
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const CameraPathModel& p = c.m.path;
		const CameraPathModel::Key* k = p.Selected();
		const bool has = k != nullptr;
		const int n = (int)p.keys.size();
		const bool canPlay = CanPlayPathNow(p);
		const bool canUndo = !p.hasUndoInfo || p.canUndo;
		const bool canRedo = !p.hasUndoInfo || p.canRedo;

		// Primary Red-Route toolbar (always visible above tabs): Play/Stop, Open Render bridge, Undo/Redo.
		{
			const float bh = S(Surf().controlH);
			const float gap = S(6.0f);
			const float iconW = std::max(S(28.0f), bh);
			const float undoRedoW = iconW * 2.0f + gap;
			const char* playLabel = Either(p.live, T("Stop"), T("Play path"));
			const ButtonKind playKind = (p.live || canPlay) ? ButtonKind::Primary : ButtonKind::Plain;
			const char* renderLabel = T("Open Render");
			const float playMinW = ButtonWidth(playLabel);
			const float renderW = ButtonWidth(renderLabel);
			const float avail = col.Right() - col.Left();
			const bool oneRow = playMinW + renderW + undoRedoW + gap * 3.0f <= avail;

			const Rect row = col.Row(Surf().controlH);
			float right = row.max.x;
			const Rect redoR(right - iconW, row.min.y, right, row.max.y);
			if (IconButton("redo_top", redoR, Icon::Redo, ButtonKind::Quiet, canRedo, T("Redo camera key edit")))
				c.act.Run("mirv_filmmaker camtl redo");
			right -= iconW + gap;
			const Rect undoR(right - iconW, row.min.y, right, row.max.y);
			if (IconButton("undo_top", undoR, Icon::Undo, ButtonKind::Quiet, canUndo, T("Undo last camera key edit")))
				c.act.Run("mirv_filmmaker camtl undo");
			right -= iconW + gap;

			if (oneRow) {
				const Rect renderR(right - renderW, row.min.y, right, row.max.y);
				if (Button("openrender", renderR, renderLabel, ButtonKind::Quiet, canPlay && !p.live))
					NavigateTo(c, "render");
				if (!canPlay) Tooltip(TF("Needs 2+ camera keys. Place them with {0}.", c.m.hud.movie.keyPlace.c_str()));
				right -= renderW + gap;
			}
			const Rect playR(row.min.x, row.min.y, std::max(row.min.x + S(64.0f), right), row.max.y);
			if (Button("playpath", playR, playLabel, playKind, p.live || canPlay))
				c.act.Run(p.live ? "mirv_filmmaker camtl stop" : "mirv_filmmaker camtl playtimeline");
			if (p.live || canPlay)
				Tooltip(T("Play or stop the camera path"), c.m.hud.movie.keyPlay.c_str());
			else
				Tooltip(T("Plays your camera path. Needs 2+ camera keys."));

			if (!oneRow) {
				const Rect row2 = col.Row(Surf().controlH);
				if (Button("openrender", row2, renderLabel, ButtonKind::Quiet, canPlay && !p.live))
					NavigateTo(c, "render");
				if (!canPlay) Tooltip(TF("Needs 2+ camera keys. Place them with {0}.", c.m.hud.movie.keyPlace.c_str()));
			}
		}

		// Active Reposition guidance with 1-click Cancel (Esc also cancels via Escape()).
		if (p.repositioning) {
			if (NoticeBanner("repos_active", col, NoticeTone::Warn, T("Reposition"),
				T("Repositioning: fly with the mouse and W A S D, left-click to place the camera, Esc to cancel."),
				T("Cancel"), ButtonKind::Quiet)) {
				c.act.Run("mirv_filmmaker marker repositioncancel");
			}
		} else if (n == 1 && !canPlay && !p.live) {
			NoticeBanner("need2", col, NoticeTone::Info, T("1 key \xC2\xB7 needs another"),
				TF("Needs 2+ camera keys. Place them with {0}.", c.m.hud.movie.keyPlace.c_str()));
		}

		// Selected-key actions and capture preference: scoped to Tab 1 (Lens/Curve) so Cameras and
		// Key table stay uncluttered and keep generous above-the-fold breathing room.
		if (GroupOnTab("camera.path.lens")) {
			col.Gap(Metric::SpaceXs);
			const float gap = S(6.0f);
			const float delGap = S(Metric::SpaceMd); // >= 12px destructive separation from safe actions
			const float delW = ButtonWidth(T("Delete"));
			const float need1 = ButtonWidth(T("Reposition")), need2 = ButtonWidth(T("Move to playhead"));
			const bool canMove = has && k->tick != c.m.demo.tick;
			const float avail = col.Right() - col.Left();
			if (need1 + need2 + delW + gap + delGap <= avail) {
				const Rect row = col.Row(Surf().controlH);
				const float both = row.W() - delW - gap - delGap, half = both * 0.5f;
				const float w = need2 > half ? std::max(std::min(half, need1), both - need2) : need1 > half ? std::min(need1, both - need2) : half;
				if (Button("repos", Rect(row.min.x, row.min.y, row.min.x + w, row.max.y), T("Reposition"),
					p.repositioning ? ButtonKind::Toggled : ButtonKind::Plain, has))
					c.act.Run(p.repositioning ? "mirv_filmmaker marker repositioncancel" : "mirv_filmmaker marker reposition");
				if (Button("retime", Rect(row.min.x + w + gap, row.min.y, row.min.x + both + gap, row.max.y), T("Move to playhead"),
					ButtonKind::Plain, canMove))
					c.act.Run("mirv_filmmaker camtl movekey %d %d", p.selected, c.m.demo.tick);
				if (Button("del", Rect(row.max.x - delW, row.min.y, row.max.x, row.max.y), T("Delete"), ButtonKind::Danger, has))
					c.act.Run("mirv_filmmaker camtl delkey %d", p.selected);
				Tooltip(has ? TF("Camera key {0} of {1}", p.selected + 1, n) : T("Delete key"));
			} else {
				const Rect row1 = col.Row(Surf().controlH);
				const float both = row1.W() - gap, half = both * 0.5f;
				const float w = need2 > half ? std::max(std::min(half, need1), both - need2) : need1 > half ? std::min(need1, both - need2) : half;
				if (Button("repos", Rect(row1.min.x, row1.min.y, row1.min.x + w, row1.max.y), T("Reposition"),
					p.repositioning ? ButtonKind::Toggled : ButtonKind::Plain, has))
					c.act.Run(p.repositioning ? "mirv_filmmaker marker repositioncancel" : "mirv_filmmaker marker reposition");
				if (Button("retime", Rect(row1.min.x + w + gap, row1.min.y, row1.max.x, row1.max.y), T("Move to playhead"),
					ButtonKind::Plain, canMove))
					c.act.Run("mirv_filmmaker camtl movekey %d %d", p.selected, c.m.demo.tick);
				const Rect row2 = col.Row(Surf().controlH);
				if (Button("del", Rect(row2.max.x - delW, row2.min.y, row2.max.x, row2.max.y), T("Delete"), ButtonKind::Danger, has))
					c.act.Run("mirv_filmmaker camtl delkey %d", p.selected);
				Tooltip(has ? TF("Camera key {0} of {1}", p.selected + 1, n) : T("Delete key"));
			}

			bool pause = p.pauseAfterCapture;
			if (SwitchRow("pause", col, T("Pause on add"), pause, pause ? T("On") : T("Off")))
				c.act.Run("mirv_filmmaker camtl pausecapture toggle");
			Tooltip(T("Adding a camera key while the demo plays pauses it, so you can line up the next one."));
		}

		// Lens: the selected key's FOV and roll. A drag is one undo step (editbegin .. editend), and
		// right-click or double-click on a slider track resets it to default.
		if (Group(c, col, "camera.path.lens", T("Lens"), true)) {
			float fov = has ? k->fov : kDefaultFov;
			SliderSpec fovSpec;
			fovSpec.min = 1.0f; fovSpec.max = 170.0f; fovSpec.step = 0.1f;
			fovSpec.hasDefault = true; fovSpec.defaultValue = kDefaultFov;
			const bool fovSet = SliderRow("fov", col, T("FOV"), fov, fovSpec, has ? Fmt("%.1f\xC2\xB0", k->fov) : "\xE2\x80\x94", has);
			EditChannel(c, m_editFov, p.selected, kChFov, fov, fovSet);

			float roll = has ? k->roll : kDefaultRoll;
			SliderSpec rollSpec;
			rollSpec.min = -180.0f; rollSpec.max = 180.0f; rollSpec.step = 0.1f; rollSpec.fillFromZero = true;
			rollSpec.hasDefault = true; rollSpec.defaultValue = kDefaultRoll;
			const bool rollSet = SliderRow("roll", col, T("Roll"), roll, rollSpec, has ? RollText(k->roll) : "\xE2\x80\x94", has);
			EditChannel(c, m_editRoll, p.selected, kChRoll, roll, rollSet);

			// 1-click Reset for FOV (90°) and Roll (0°), always in place (disabled when already default)
			// so nothing reflows under the pointer.
			const bool lensModified = has && (std::fabs(k->fov - kDefaultFov) > 0.05f || std::fabs(k->roll - kDefaultRoll) > 0.05f);
			{
				const Rect row = col.Row(Surf().controlH);
				const float rw = ButtonWidth(T("Reset"));
				if (Button("lensreset", Rect(row.max.x - rw, row.min.y, row.max.x, row.max.y), T("Reset"), ButtonKind::Quiet, lensModified)) {
					c.act.Run("mirv_filmmaker camtl editbegin");
					c.act.Run("mirv_filmmaker camtl setvalpreview %d %d %.3f", p.selected, kChFov, kDefaultFov);
					c.act.Run("mirv_filmmaker camtl setvalpreview %d %d %.3f", p.selected, kChRoll, kDefaultRoll);
					c.act.Run("mirv_filmmaker camtl editend");
				}
			}
			if (n > 0 && !has) NoteRow(col, T("Select a key to edit its lens."));
		}

		// Curve: the whole path's interpolation, and the selected key's ease. Both mirror onto the
		// graph editor, so the timeline, the graph and this card show one value.
		if (Group(c, col, "camera.path.curve", T("Curve \xC2\xB7 whole path"), true)) {
			const bool degraded = IsSmoothDegraded(p);
			const char* smoothLabel = (degraded && n > 0) ? Fmt("%s (%d/3)", T("Smooth"), n) : T("Smooth");
			const char* curves[] = { T("Linear"), smoothLabel };
			int curve = p.smooth ? 1 : 0;
			if (SegmentedRow("curve", col, T("Curve"), curves, 2, curve)) {
				const char* word = curve ? "smooth" : "linear";
				c.act.Run("mirv_filmmaker camtl interp %s", word);
				c.act.Run("mirv_filmmaker grapheditor %s", word);
			}
			const char* eases[] = { T("None"), T("In"), T("Out"), T("In/Out") };
			int ease = has ? (int)k->ease : -1;
			if (SegmentedRow("ease", col, T("Ease"), eases, 4, ease, has)) {
				const CameraPathModel::Ease e = (CameraPathModel::Ease)ease;
				c.act.Run("mirv_filmmaker camtl ease %d %s", p.selected, EaseWord(e));
				if (e == CameraPathModel::Ease::None) c.act.Run("mirv_filmmaker grapheditor linear");
				else c.act.Run("mirv_filmmaker grapheditor ease %s all", EaseWord(e));
			}
		}

		// Speed: Manual follows the keys; Per-Segment and Constant drive one multiplier.
		if (Group(c, col, "camera.path.speed", T("Speed"), true)) {
			const char* modes[] = { T("Manual"), T("Per-Seg"), T("Constant") };
			int mode = (int)p.speed;
			if (SegmentedRow("mode", col, T("Mode"), modes, 3, mode)) {
				static const char* names[] = { "manual", "persegment", "constant" };
				c.act.Run("mirv_filmmaker marker speedmode %s", names[std::clamp(mode, 0, 2)]);
			}
			const bool perSeg = p.speed == CameraPathModel::Speed::PerSegment;
			const bool constant = p.speed == CameraPathModel::Speed::Constant;
			const bool isLast = has && p.selected == n - 1;
			const bool usable = (perSeg && has && !isLast) || constant;
			const char* amount = perSeg ? (has ? TF("Segment  x{0}", Fmt("%.2f", k->speedMul)) : T("select a key"))
				: constant ? TF("Constant  x{0}", Fmt("%.2f", p.constSpeed)) : T("not used in Manual");
			const int step = StepperRow("amount", col, T("Amount"), amount, usable);
			if (step != 0) {
				const float cur = perSeg ? k->speedMul : p.constSpeed;
				int idx = 0;
				float best = 1e9f;
				for (int i = 0; i < 4; ++i)
					if (std::fabs(kSpeedSteps[i] - cur) < best) { best = std::fabs(kSpeedSteps[i] - cur); idx = i; }
				idx = std::clamp(idx + step, 0, 3);
				if (perSeg) c.act.Run("mirv_filmmaker camtl speed %d %.2f", p.selected, kSpeedSteps[idx]);
				else c.act.Run("mirv_filmmaker marker constspeed %.2f", kSpeedSteps[idx]);
			}
			Tooltip(T("Steps through 0.20 / 0.50 / 0.80 / 1.00."));
			if (perSeg && isLast) NoteRow(col, T("No outgoing segment \xE2\x80\x94 the last camera key ends the path."), Ink::Faint);
			const char* timings[] = { T("Live"), T("Freeze") };
			int timing = p.freeze ? 1 : 0;
			if (SegmentedRow("timing", col, T("Timing"), timings, 2, timing))
				c.act.Run("mirv_filmmaker marker timing %s", timing ? "freeze" : "live");
		}

		// Cameras: more cameras per demo and the cuts between them (Movie/CameraTracks.h).
		const char* camSummary = Fmt("%s \xC2\xB7 %s", p.tracks.empty() ? "" : p.tracks[(size_t)std::clamp(p.activeTrack, 0, (int)p.tracks.size() - 1)].name.c_str(),
			TN((int)p.cuts.size(), "{0} cut", "{0} cuts"));
		if (Group(c, col, "camera.path.cameras", T("Cameras"), false, camSummary)) CamerasGroup(c, col);

		// The key table: tick, time, FOV and roll of every key, paged, with undo and redo.
		if (Group(c, col, "camera.path.table", T("Key table"), false, TN(n, "{0} key", "{0} keys")))
			KeyTable(c, col, canUndo, canRedo);

		// Dolly zoom: builds keys from the current tick that move the camera while the lens
		// compensates, so the subject keeps its size.
		float& secs = c.Value("camera.path.dolly.secs", 3.0f);
		float& share = c.Value("camera.path.dolly.share", 50.0f);
		if (Group(c, col, "camera.path.dolly", T("Dolly zoom"), false, TF("{0} s \xC2\xB7 {1}% travel", Fmt("%.1f", secs), Fmt("%d", (int)std::lround(share)))))
			DollyGroup(c, col, secs, share);
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const CameraPathModel& p = c.m.path;
		const CameraPathModel::Key* k = p.Selected();
		s.mode = T("Path camera");
		// A badge only for a state out of the ordinary: editing keys is the normal one.
		s.badge = p.repositioning ? T("Reposition") : (p.live ? T("Live") : (p.playing ? T("Playing") : nullptr));
		if (k) {
			s.headline = Fmt("%s / %d", TF("Key {0}", p.selected + 1), (int)p.keys.size());
			s.headlineNote = TF("tick {0}", k->tick);
			s.detail = Fmt("%s \xC2\xB7 %s %s \xC2\xB7 %s", TF("FOV {0}", Fmt("%.1f", k->fov)), T("Roll"), RollText(k->roll),
				p.smooth ? T("Smooth") : T("Linear"));
		} else {
			s.headline = p.keys.empty() ? T("No camera keys") : T("No key selected");
			s.headlineNote = nullptr;
			s.detail = p.keys.empty() ? TF("Press {0} to place one", c.m.hud.movie.keyPlace.c_str()) : nullptr;
		}
	}

	int Shortcuts(PanelCtx& c, const Shortcut*& out) override {
		static Shortcut keys[] = {
			{ { "K" }, 1, TX("Place key") },
			{ { "J" }, 1, TX("Play path") },
			{ { "L" }, 1, TX("Delete key") },
			{ { "F" }, 1, TX("Edit key") },
			{ { "Space" }, 1, TX("Play demo") },
			{ { "\xE2\x86\x90 \xE2\x86\x92" }, 1, "\xC2\xB1" "5 s" },
			{ { "Shift" }, 1, TX("+ scroll: move speed") },
			{ { "Ctrl" }, 1, TX("+ scroll: FOV") },
			{ { "X / Z" }, 1, TX("Roll right / left") },
		};
		// The keys these are bound to now.
		const HudModel::Movie& mv = c.m.hud.movie;
		keys[0].keys[0] = mv.keyPlace.c_str();
		keys[1].keys[0] = mv.keyPlay.c_str();
		keys[2].keys[0] = mv.keyDelete.c_str();
		keys[3].keys[0] = mv.keyEdit.c_str();
		out = keys;
		return (int)(sizeof(keys) / sizeof(keys[0]));
	}

	bool Escape(PanelCtx& c) override {
		if (m_clearArmed) { m_clearArmed = false; return true; }
		if (m_removingTrack >= 0) { m_removingTrack = -1; return true; }
		if (c.m.path.repositioning) { c.act.Run("mirv_filmmaker marker repositioncancel"); return true; }
		return false;
	}

	void Leave(PanelCtx& c) override {
		m_clearArmed = false;
		m_removingTrack = -1;
		if (m_editFov || m_editRoll) {
			c.act.Run("mirv_filmmaker camtl editend");
			m_editFov = m_editRoll = false;
		}
		if (c.m.path.repositioning) c.act.Run("mirv_filmmaker marker repositioncancel");
	}

private:
	// Non-persisted transient UI states (never serialized into ShellState::values/flags).
	bool m_clearArmed = false;
	int m_lastTrack = -1;
	int m_removingTrack = -1;
	bool m_editFov = false;
	bool m_editRoll = false;
	int m_tablePage = 0;
	int m_tableLastSel = -2;
	unsigned m_dollyShownSeq = 0;
	double m_dollyShownAt = -100.0;

	// Wraps slider drags, typed values, keyboard steps and right-click resets into one undo step
	// (editbegin .. editend) across both the live game and the mockup stand-in.
	static void EditChannel(PanelCtx& c, bool& wasActive, int selected, int ch, float val, bool changed) {
		const bool active = ImGui::IsItemActive();
		if ((active || changed) && !wasActive) c.act.Run("mirv_filmmaker camtl editbegin");
		if (changed) c.act.Run("mirv_filmmaker camtl setvalpreview %d %d %.3f", selected, ch, val);
		if (!active && (wasActive || changed)) c.act.Run("mirv_filmmaker camtl editend");
		wasActive = active;
	}

	void CamerasGroup(PanelCtx& c, Column& col) {
		const CameraPathModel& p = c.m.path;
		// The camera strip: active camera uses ButtonKind::Toggled (not solid Primary) with inline key count.
		{
			const float h = S(30.0f), gap = S(6.0f);
			float x = col.Left();
			Rect row = col.Take(30.0f);
			for (size_t i = 0; i <= p.tracks.size(); ++i) {
				const bool plus = i == p.tracks.size();
				const char* label = plus ? "+" : p.tracks[i].name.c_str();
				const int tkeys = plus ? 0 : TrackKeyCount(p, i);
				const char* note = plus ? nullptr : Fmt("%d", tkeys);
				const float w = std::max(S(plus ? 36.0f : 64.0f), ButtonWidth(label, note));
				if (x + w > col.Right() && x > col.Left()) {
					col.Gap(Metric::RowGap);
					row = col.Take(30.0f);
					x = col.Left();
				}
				ImGui::PushID((int)i);
				const bool active = !plus && (int)i == p.activeTrack;
				if (Button("cam", Rect(x, row.min.y, x + w, row.min.y + h), label,
					active ? ButtonKind::Toggled : ButtonKind::Plain, true, note)) {
					if (plus) c.act.Run("mirv_filmmaker camtracks add");
					else c.act.Run("mirv_filmmaker camtracks edit %d", (int)i);
				}
				const bool shortCutTrack = !plus && tkeys < 2 && TrackIsCutTo(p, (int)i);
				Tooltip(plus ? T("Add a camera and edit it.")
					: (shortCutTrack ? T("every camera cut to needs 2 keys") : T("Edit this camera.")));
				ImGui::PopID();
				x += w + gap;
			}
			col.Gap(Metric::RowGap);
		}
		// Remove camera asks first. Picking another track cancels it.
		if (m_removingTrack != p.activeTrack || p.tracks.size() <= 1) m_removingTrack = -1;
		if (m_removingTrack >= 0) {
			const int r = ConfirmRow(col, "removecam", T("Remove this camera and its keys?"), T("Remove camera"));
			if (r == 1) c.act.Run("mirv_filmmaker camtracks remove %d", p.activeTrack);
			if (r != 0) m_removingTrack = -1;
		} else {
			const char* labels[] = { T("Cut to it here"), T("Remove camera") };
			const ButtonKind kinds[] = { ButtonKind::Plain, ButtonKind::Danger };
			const bool enabled[] = { true, p.tracks.size() > 1 };
			const int b = ButtonsRow("cuts", col, T("Cuts"), labels, kinds, 2, enabled);
			if (b == 0) c.act.Run("mirv_filmmaker camtracks cut %d %d", c.m.demo.tick, p.activeTrack);
			if (b == 1 && p.tracks.size() > 1) m_removingTrack = p.activeTrack;
		}
		if (p.cuts.empty()) {
			NoteRow(col, T("No cuts yet. A cut switches the shot to a camera from its tick on."));
		} else {
			const Surface& s = Surf();
			const float rad = S(s.controlRadius);
			for (size_t i = 0; i < p.cuts.size(); ++i) {
				const CameraPathModel::Cut& cut = p.cuts[i];
				const Rect r = col.Row(28.0f);
				const float closeW = S(26.0f);
				const Rect jumpR(r.min.x, r.min.y, r.max.x - closeW - S(2.0f), r.max.y);
				ImDrawList* dl = ImGui::GetWindowDrawList();
				ImGui::PushID((int)i);
				const ImGuiID jid = ImGui::GetID("jump");
				bool hovered = false, held = false;
				if (ImGui::ItemAdd(ImRect(jumpR.min, jumpR.max), jid)
					&& ImGui::ButtonBehavior(ImRect(jumpR.min, jumpR.max), jid, &hovered, &held)) {
					c.act.Run("mirv_filmmaker camtl scrub %d", cut.tick);
				}
				const bool focused = ImGui::GetCurrentContext()->NavCursorVisible && ImGui::IsItemFocused();
				dl->AddRectFilled(r.min, r.max, hovered ? s.cardHover : s.card, rad);
				if (focused) FocusRing(dl, jumpR, rad);
				const bool validTrack = cut.track >= 0 && cut.track < (int)p.tracks.size();
				const char* name = validTrack ? p.tracks[(size_t)cut.track].name.c_str() : "?";
				const bool shortKeys = validTrack && TrackKeyCount(p, (size_t)cut.track) < 2;
				TextIn(dl, FontRole::NumSmall, Rect(r.min.x + S(10.0f), r.min.y, jumpR.max.x - S(58.0f), r.max.y),
					shortKeys ? Ink::Warn : Ink::Body,
					Fmt("%s  \xE2\x86\x92  %s", TF("Tick {0}", cut.tick), name), 0.0f);
				TextIn(dl, FontRole::NumSmall, Rect(jumpR.max.x - S(56.0f), r.min.y, jumpR.max.x - S(6.0f), r.max.y),
					Ink::Faint, ClockText(c.m.demo.Seconds(cut.tick)), 1.0f);
				if (IconButton("uncut", Rect(r.max.x - closeW, r.min.y + S(2.0f), r.max.x - S(2.0f), r.max.y - S(2.0f)), Icon::Close,
					ButtonKind::Ghost, true, T("Remove this cut")))
					c.act.Run("mirv_filmmaker camtracks uncut %d", (int)i);
				ImGui::PopID();
			}
		}
		bool follow = p.followCuts;
		const char* state = p.cuts.empty() ? nullptr
			: p.program ? TF("ticks {0}\xE2\x80\x93{1}", p.programFirst, p.programLast)
			: (p.followCuts ? T("every camera cut to needs 2 keys") : T("off"));
		if (SwitchRow("follow", col, T("Follow cuts"), follow, state)) c.act.Run("mirv_filmmaker camtracks follow toggle");
		Tooltip(T("Playback and Camera Path renders switch cameras at the cuts. Scrubbing still shows the camera being edited."));
	}

	void KeyTable(PanelCtx& c, Column& col, bool canUndo, bool canRedo) {
		const CameraPathModel& p = c.m.path;
		const int n = (int)p.keys.size();
		if (p.selected != m_tableLastSel) {
			m_tableLastSel = p.selected;
			if (p.selected >= 0) m_tablePage = p.selected / kTablePage;
		}
		const int maxPage = n > 0 ? (n - 1) / kTablePage : 0;
		m_tablePage = std::clamp(m_tablePage, 0, maxPage);
		const int start = m_tablePage * kTablePage, end = std::min(n, start + kTablePage);
		ImDrawList* dl = ImGui::GetWindowDrawList();

		// Pager and undo / redo.
		{
			const Rect r = col.Row(26.0f);
			TextIn(dl, FontRole::NumSmall, r, Ink::Faint, n > 0 ? TF("{0}\xE2\x80\x93{1} of {2}", start + 1, end, n) : T("No camera keys"), 0.0f);
			float x = r.max.x;
			const float h = S(24.0f);
			const float y = r.Center().y - h * 0.5f;
			auto mini = [&](const char* id, const char* label, bool enabled, const char* tip) {
				const float w = std::max(S(26.0f), ButtonWidth(label) - S(6.0f));
				x -= w;
				const bool hit = Button(id, Rect(x, y, x + w, y + h), label, ButtonKind::Plain, enabled);
				Tooltip(tip);
				x -= S(4.0f);
				return hit;
			};
			if (mini("redo", T("Redo"), canRedo, T("Redo camera key edit"))) c.act.Run("mirv_filmmaker camtl redo");
			if (mini("undo", T("Undo"), canUndo, T("Undo last camera key edit"))) c.act.Run("mirv_filmmaker camtl undo");
			if (n > kTablePage) {
				if (mini("next", "\xE2\x96\xB6", end < n, T("Next page of camera keys"))) ++m_tablePage;
				if (mini("prev", "\xE2\x97\x80", m_tablePage > 0, T("Previous page of camera keys"))) --m_tablePage;
			}
		}
		m_tablePage = std::clamp(m_tablePage, 0, maxPage);
		if (n == 0) return;

		// Column heads and rows: # · Tick · Time · FOV · Roll.
		const float wNum = S(28.0f), wTime = S(58.0f), wFov = S(54.0f), wRoll = S(56.0f);
		auto cols = [&](const Rect& r, float* x0, float* x1) {
			x0[0] = r.min.x + S(6.0f); x1[0] = x0[0] + wNum;
			x1[4] = r.max.x - S(6.0f); x0[4] = x1[4] - wRoll;
			x1[3] = x0[4]; x0[3] = x1[3] - wFov;
			x1[2] = x0[3]; x0[2] = x1[2] - wTime;
			x0[1] = x1[0]; x1[1] = x0[2];
		};
		{
			const Rect r = col.Take(20.0f);
			float x0[5], x1[5];
			cols(r, x0, x1);
			const char* heads[] = { "#", T("Tick"), T("Time"), T("FOV"), T("Roll") };
			for (int i = 0; i < 5; ++i)
				Caption(dl, ImVec2(i >= 2 ? x1[i] - CaptionWidth(heads[i], 0.8f, FontRole::Tiny) : x0[i], r.Center().y - TextSize(FontRole::Tiny, "A").y * 0.5f),
					Ink::Faint, heads[i], 0.8f, FontRole::Tiny);
		}
		const Surface& s = Surf();
		const float rad = S(s.controlRadius);
		for (int i = start; i < end; ++i) {
			const CameraPathModel::Key& k = p.keys[(size_t)i];
			const bool sel = i == p.selected;
			const Rect r = col.Row(26.0f);
			ImGui::PushID(i);
			const ImGuiID id = ImGui::GetID("row");
			ImGui::ItemAdd(ImRect(r.min, r.max), id);
			bool hovered = false, held = false;
			if (ImGui::ButtonBehavior(ImRect(r.min, r.max), id, &hovered, &held)) c.act.Run("mirv_filmmaker camtl select %d", i);
			const bool focused = ImGui::GetCurrentContext()->NavCursorVisible && ImGui::IsItemFocused();
			ImGui::PopID();
			dl->AddRectFilled(r.min, r.max, sel ? Acc().tint : (hovered ? s.cardHover : s.card), rad);
			if (sel) dl->AddRectFilled(r.min, ImVec2(r.min.x + S(2.0f), r.max.y), Acc().base);
			if (focused) FocusRing(dl, r, rad);
			float x0[5], x1[5];
			cols(r, x0, x1);
			const ImU32 strong = sel ? Ink::Strong : Ink::Soft;
			TextIn(dl, FontRole::NumSmall, Rect(x0[0], r.min.y, x1[0], r.max.y), sel ? Acc().base : Ink::Faint, Fmt("%d", i + 1), 0.0f);
			TextIn(dl, FontRole::NumSmall, Rect(x0[1], r.min.y, x1[1], r.max.y), strong, Fmt("%d", k.tick), 0.0f);
			TextIn(dl, FontRole::NumSmall, Rect(x0[2], r.min.y, x1[2], r.max.y), Ink::Faint, Fmt("%.1fs", c.m.demo.Seconds(k.tick)), 1.0f);
			TextIn(dl, FontRole::NumSmall, Rect(x0[3], r.min.y, x1[3], r.max.y), strong, Fmt("%.1f\xC2\xB0", k.fov), 1.0f);
			TextIn(dl, FontRole::NumSmall, Rect(x0[4], r.min.y, x1[4], r.max.y), Ink::Faint, RollText(k.roll), 1.0f);
		}
	}

	void DollyGroup(PanelCtx& c, Column& col, float& secs, float& share) {
		const CameraPathModel& p = c.m.path;
		SliderSpec lenSpec;
		lenSpec.min = 0.5f; lenSpec.max = 12.0f; lenSpec.step = 0.1f;
		lenSpec.hasDefault = true; lenSpec.defaultValue = 3.0f;
		if (SliderRow("dlen", col, T("Duration"), secs, lenSpec, Fmt("%.1fs", secs))) c.ui.Touch();
		Tooltip(T("How long the shot lasts, from the current tick."));
		SliderSpec shareSpec;
		shareSpec.min = 5.0f; shareSpec.max = 90.0f; shareSpec.step = 1.0f;
		shareSpec.hasDefault = true; shareSpec.defaultValue = 50.0f;
		if (SliderRow("dshare", col, T("Travel"), share, shareSpec, Fmt("%d%%", (int)std::lround(share)))) c.ui.Touch();
		Tooltip(T("50% moves the camera half its starting distance from the subject."));
		const char* labels[] = { T("Push in"), T("Pull out") };
		const bool enabled[] = { !p.live, !p.live };
		const int b = ButtonsRow("dcreate", col, T("Create"), labels, nullptr, 2, enabled);
		if (b >= 0 && !p.live)
			c.act.Run("mirv_filmmaker marker dollyzoom %s %.1f %d%%", b == 0 ? "in" : "out", secs, (int)std::lround(share));

		// The result of the last build, for eight seconds (non-persisted monotonic timer); or that the path is playing.
		const double now = ImGui::GetTime();
		if (m_dollyShownSeq != p.dolly.seq) {
			m_dollyShownSeq = p.dolly.seq;
			m_dollyShownAt = p.dolly.seq != 0 ? now : -100.0;
		}
		if (p.live) {
			NoticeBanner("dolly_live", col, NoticeTone::Info, T("Camera path playing"));
		} else if (p.dolly.seq != 0 && now >= m_dollyShownAt && now - m_dollyShownAt < 8.0) {
			const bool ok = p.dolly.count > 0;
			std::string msg = ok ? TF("Created {0} camera keys at ticks {1}\xE2\x80\x93{2}.", p.dolly.count, p.dolly.firstTick, p.dolly.lastTick)
				: T("Dolly zoom could not be created.");
			if (!ok) {
				if (p.dolly.reason == "the subject is too close to the camera") msg += std::string(" ") + T("The subject is too close to the camera.");
				else if (p.dolly.reason == "the shot needs a length") msg += std::string(" ") + T("The shot needs a length.");
				else if (p.dolly.reason == "the move is too small to see") msg += std::string(" ") + T("The move is too small to see.");
			} else {
				if (p.dolly.fallback) msg += std::string(" ") + T("Used a point 300 units ahead.");
				if (!p.dolly.reason.empty()) msg += std::string(" ") + T("Travel was shortened to fit the lens.");
			}
			NoticeBanner("dolly_res", col, ok ? NoticeTone::Ok : NoticeTone::Danger, msg.c_str());
		} else {
			NoteRow(col, TF("Replaces keys within the shot. Press {0} to play the camera path.", c.m.hud.movie.keyPlay.c_str()), Ink::Faint);
		}
	}
};

} // namespace

Section* MakePathSection() {
	static PathSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
