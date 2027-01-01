// Camera › Follow: the follow camera. One camera that either locks onto a target from a placed spot
// (Lock-on) or rides a bone, attachment or weapon point of it (Attached), with its framing, tracking
// and what it does when the target dies. The commands are the ones FollowCommand.cpp answers to;
// Docs/features/camera-editor-feature.md owns what each does. The Bone Picker (FollowPicker.cpp) is
// part of this section: its controls are the "Bone picker" group, its dots are drawn over the game
// picture by Overlay().
//
// Ported from CameraEditorFollowInspectorJs.h and CameraEditorBonePickerJs.h. The Panorama inspector
// hid rows that did not apply to the mode or the target type; here every row stays where it is and is
// disabled instead, so nothing moves under the pointer.

#include "../UiFonts.h"
#include "../UiSection.h"
#include "../UiShell.h"
#include "FollowPicker.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

using FM = FollowModel;

constexpr const char* kDash = "\xE2\x80\x94";
constexpr const char* kDot = " \xC2\xB7 ";

// ---------------------------------------------------------------------------------------------- words

const char* TypeWord(const FM& f) {
	if (f.mode == FM::Mode::Attach) {
		switch (f.type) {
		case FM::Type::Grenade: return T("Grenade");
		case FM::Type::Weapon: return T("Weapon attach");
		default: return T("Player bone");
		}
	}
	switch (f.type) {
	case FM::Type::Grenade: return T("Grenade");
	case FM::Type::Weapon: return T("Weapon / C4");
	default: return T("Player");
	}
}

// The type as the status line shows it (always the plain type, not the mount's word).
const char* TypeShown(const FM& f) {
	switch (f.type) {
	case FM::Type::Grenade: return T("Grenade");
	case FM::Type::Weapon: return T("Weapon / C4");
	default: return T("Player");
	}
}

bool HaveTarget(const FM& f) { return f.targetIndex >= 0 || (f.type == FM::Type::Weapon && f.weaponPlayerIndex >= 0); }

std::string TargetShown(const FM& f) { return f.targetName.empty() ? std::string(TF("Target #{0}", f.targetIndex)) : f.targetName; }

// The candidate states FollowTargetProviders.cpp reports as plain words. A composed status (a
// weapon's "current · <slot>") is not one of them and is shown as it arrives.
std::string StatusText(const std::string& s) {
	if (s == "active projectile") return T("active projectile");
	if (s == "recorded nearby") return T("recorded nearby");
	if (s == "alive") return T("alive");
	if (s == "dead") return T("dead");
	if (s == "C4 on the ground") return T("C4 on the ground");
	if (s == "dropped on floor") return T("dropped on floor");
	return s;
}

bool Teamed(const std::string& team) { return !team.empty() && team != "-"; }

// A candidate as a name and the rest of its line.
void CandidateParts(const FM& f, const FM::Candidate& c, std::string& name, std::string& meta) {
	if (f.type == FM::Type::Grenade) {
		name = c.grenadeType.empty() ? c.name : c.grenadeType;
		const std::string delta = c.tickDelta >= 0 ? Fmt("+%d", c.tickDelta) : Fmt("%d", c.tickDelta);
		meta = c.ownerName.empty() ? std::string(T("unknown thrower")) : c.ownerName;
		if (Teamed(c.team)) meta += kDot + c.team;
		meta += kDot + std::string(TF("tick {0}", c.throwTick)) + " (" + delta + ")" + kDot
			+ (c.status.empty() ? std::string(T("nearby")) : StatusText(c.status));
		return;
	}
	name = c.name;
	if (c.isWeapon || c.isBomb) {
		// The engine class name trails weapons: several entities present the same friendly name (every
		// knife skin is "Knife"), so the class is the only thing that says which entity a pick follows.
		meta = c.status.empty() ? std::string(c.dropped ? T("dropped") : T("held")) : StatusText(c.status);
		if (!c.className.empty()) meta += kDot + c.className;
		return;
	}
	meta.clear();
	if (Teamed(c.team)) meta = c.team;
	if (f.type == FM::Type::Player && !c.alive) meta += (meta.empty() ? "" : kDot) + std::string(T("dead"));
	meta += (meta.empty() ? "" : kDot) + std::string(Fmt("%.0fu", c.distance));
}

std::string CandidateText(const FM& f, const FM::Candidate& c) {
	std::string name, meta;
	CandidateParts(f, c, name, meta);
	return name + kDot + meta;
}

bool IsSelected(const FM& f, const FM::Candidate& c) {
	return f.targetValid && ((c.index == f.targetIndex && f.targetIndex >= 0) || (c.handle != 0 && c.handle == f.targetHandle));
}

std::string EventText(const FM::Event& e) {
	std::string label = e.type;
	if (label == "weapon_drop") label = T("death drop");
	else if (label == "bomb_dropped") label = T("C4 drop");
	else if (label == "bomb_pickup") label = T("C4 pickup");
	else if (label == "bomb_planted") label = T("C4 plant");
	else if (label == "item_pickup") label = T("pickup");
	std::string out = std::string(TF("tick {0}", e.tick)) + "  " + label;
	if (!e.item.empty()) out += "  " + e.item;
	if (!e.ownerName.empty()) out += "  " + e.ownerName;
	return out;
}

std::string PlayerText(const FM::Player& p) {
	std::string s = p.name;
	if (Teamed(p.team)) s += kDot + p.team;
	if (!p.alive) s += kDot + std::string(T("dead"));
	return s;
}

// The Mount list: what the selected target offers, plus the saved mount when it is not among them (a
// bone picked on the body, or a point of the held gun, names its joint or point instead).
struct MountOption {
	std::string id, label;
};
std::vector<MountOption> MountOptions(const FM& f) {
	std::vector<MountOption> out;
	bool hasCurrent = false;
	for (const FM::AttachPoint& p : f.attachPoints) {
		MountOption o;
		o.id = p.id.empty() ? p.label : p.id;
		o.label = p.label.empty() ? o.id : p.label;
		if (!p.kind.empty() && p.kind != "attachment") o.label += kDot + p.kind;
		if (!p.valid && !p.kind.empty()) o.label += kDot + std::string(T("unavailable"));
		if (o.id == f.attachment) hasCurrent = true;
		out.push_back(o);
	}
	if (!f.attachment.empty() && !hasCurrent) {
		MountOption o;
		o.id = f.attachment;
		const std::string bone = FollowBoneMountName(f.attachment), gun = FollowGunMountName(f.attachment);
		if (!bone.empty()) o.label = TF("Bone: {0}", FollowBoneLabel(bone).c_str());
		else if (!gun.empty()) o.label = TF("Gun: {0}", FollowGunLabel(gun).c_str());
		else o.label = TF("{0} (saved; unavailable here)", f.attachment.c_str());
		out.insert(out.begin(), o);
	}
	return out;
}

// ---------------------------------------------------------------------------------------------- widgets

// The label column of a row, the one the shared rows use.
float LabelCol(const char* label) { return RowLabelWidth(label); }

void RowLabelText(const Rect& row, const char* label, bool enabled) {
	if (label && *label)
		TextIn(ImGui::GetWindowDrawList(), FontRole::Body, row, enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), label, 0.0f);
}

Rect CenterH(const Rect& r, float h) {
	const float y = r.min.y + (r.H() - h) * 0.5f;
	return Rect(r.min.x, y, r.max.x, y + h);
}

// The trailing buttons of the dropdown rows (Go To, Pick) share one width, so the dropdowns above and
// below each other end at the same x.
float TrailButtonW() { return std::max(ButtonWidth(T("Go To")), ButtonWidth(T("Pick"))); }

// A dropdown row with a button after it ("Target [..........] [Go To]"). Returns the picked index or
// -1; sets pressed when the button was.
int DropdownButtonRow(const char* id, Column& col, const char* label, const char* const* options, int n, int current,
	bool enabled, const char* buttonLabel, bool buttonEnabled, bool& pressed) {
	const Rect row = col.Row();
	const float lw = LabelCol(label);
	RowLabelText(row, label, enabled);
	const float bw = std::max(TrailButtonW(), ButtonWidth(buttonLabel));
	ImGui::PushID(id);
	const Rect dd(row.min.x + lw, row.min.y, row.max.x - bw - S(6.0f), row.max.y);
	const int pick = Dropdown("dd", dd, options, n, current, enabled);
	const float bh = std::min(row.H(), S(Surf().controlH));
	pressed = Button("btn", CenterH(Rect(row.max.x - bw, row.min.y, row.max.x, row.max.y), bh), buttonLabel, ButtonKind::Plain, buttonEnabled);
	ImGui::PopID();
	return pick;
}

// A wrapped note that always takes `lines` lines, so a message coming and going moves nothing. Grows
// only when the text needs more.
void ReservedNote(Column& col, const char* text, ImU32 color, int lines) {
	ImFont* font = Font(FontRole::Small);
	const float wrapW = col.Right() - col.Left();
	const char* p = text;
	const char* end = text + std::strlen(text);
	const char* starts[16];
	const char* ends[16];
	int n = 0;
	while (p < end && n < 16) {
		const char* wrap = font->CalcWordWrapPositionA(1.0f, p, end, wrapW);
		if (wrap == p) wrap = p + 1;
		starts[n] = p;
		ends[n] = wrap;
		++n;
		p = wrap;
		while (p < end && (*p == ' ' || *p == '\n')) ++p;
	}
	const float lh = FontDrawSize(font) * 1.3f;
	const int rows = std::max(lines, n);
	const Rect r = col.Take((float)rows * lh / Scale() + 2.0f);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	for (int i = 0; i < n; ++i) Text(dl, FontRole::Small, ImVec2(r.min.x, r.min.y + lh * (float)i), color, starts[i], ends[i]);
	col.Gap(Metric::RowGap + 2.0f);
}

class FollowSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Camera; }
	const char* Key() const override { return "camera.follow"; }
	const char* Label() const override { return TX("Follow"); }
	Icon RailIcon() const override { return Icon::Follow; }

	// ------------------------------------------------------------------------------------- list
	// The target candidates of the current type: the Target dropdown as a list you can browse.
	bool HasList(PanelCtx&) override { return true; }
	const char* ListTitle(PanelCtx& c) override {
		switch (c.m.follow.type) {
		case FM::Type::Grenade: return T("Grenade");
		case FM::Type::Weapon: return T("Weapon / C4");
		default: return T("Players");
		}
	}
	const char* ListNote(PanelCtx& c) override { return Fmt("%d", (int)c.m.follow.candidates.size()); }
	float ListActionsWidth(PanelCtx& c) override { return ButtonWidth(NearestLabel(c.m.follow)); }
	void ListActions(PanelCtx& c, const Rect& r) override {
		if (Button("nearest", r, NearestLabel(c.m.follow), ButtonKind::Primary)) c.act.Run("mirv_filmmaker follow nearest");
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const FM& f = c.m.follow;
		const float rowH = S(Metric::ListRowH);
		float y = area.min.y - scroll;
		const int n = (int)f.candidates.size();
		if (n == 0) {
			ListRowSpec spec;
			const bool grenade = f.type == FM::Type::Grenade;
			spec.name = grenade ? T("No throws nearby") : T("No targets \xE2\x80\x94 Select Nearest");
			spec.marker = ListRowSpec::Marker::None;
			ListRow("none", Rect(area.min.x, y, area.max.x, y + rowH), spec);
			y += rowH;
		} else {
			const int first = std::max(0, (int)std::floor(scroll / rowH));
			const int last = std::min(n, std::max(0, (int)std::ceil((scroll + area.H()) / rowH)));
			for (int i = first; i < last; ++i) {
				const float ry = y + (float)i * rowH;
				const FM::Candidate& cand = f.candidates[(size_t)i];
				std::string name, meta;
				CandidateParts(f, cand, name, meta);
				ListRowSpec spec;
				spec.name = name.c_str();
				spec.meta = meta.c_str();
				std::string trailing = Fmt("%.0fu", cand.distance);
				spec.trailing = trailing.c_str();
				spec.selected = IsSelected(f, cand);
				if (f.type == FM::Type::Player) {
					spec.marker = ListRowSpec::Marker::Dot;
					spec.markerColor = cand.team == "CT" ? FollowTeamColor(3) : cand.team == "T" ? FollowTeamColor(2) : 0;
				}
				if (cand.distanceLevel >= 2) spec.markerColor = Ink::Warn;
				ImGui::PushID(i);
				if (ListRow("cand", Rect(area.min.x, ry, area.max.x, ry + rowH), spec)) Choose(c, cand);
				ImGui::PopID();
			}
			y += (float)n * rowH;
		}
		y += S(8.0f);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool have = HaveTarget(f);
		h.caption = T("FOLLOW CAMERA");
		h.title = have ? Own(TargetShown(f)) : T("No target");
		h.titleNote = Fmt("\xC2\xB7 %s", attach ? T("Attached") : T("Lock-on"));
		// The target line of the Panorama bar, then whether it follows.
		std::string line = have ? std::string(attach ? TF("{0} \xE2\x80\x94 {1} (attach)", Own(TargetShown(f)), TypeShown(f))
			: TF("{0} \xE2\x80\x94 {1} (lock-on)", Own(TargetShown(f)), TypeShown(f)))
			: std::string(attach ? T("Select a target to ride.") : T("Place a camera, then select a target."));
		line += kDot + std::string(f.enabled ? T("Following live") : T("Press Live to see it follow"));
		h.summary = Own(line);
	}

	float HeadActionsWidth(PanelCtx&) override { return std::max(ButtonWidth(T("Live")), ButtonWidth(T("Stop"))); }
	void HeadActions(PanelCtx& c, const Rect& r) override {
		const bool on = c.m.follow.enabled;
		const float h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		// Live is the preview toggle, the card's one primary action: it works from every group.
		if (Button("live", Rect(r.min.x, y, r.max.x, y + h), on ? T("Stop") : T("Live"), ButtonKind::Primary))
			c.act.Run(on ? "mirv_filmmaker follow stop" : "mirv_filmmaker follow preview");
	}

	// ------------------------------------------------------------------------------------- inspector
	int Tabs(PanelCtx&, const InspectorTab*& out) override {
		static const InspectorTab tabs[] = {
			{ TX("Camera"), "camera.follow.camera", "Aim;Mount" },
			{ TX("Target"), "camera.follow.target camera.follow.picker", "Bone picker" },
			{ TX("Framing"), "camera.follow.framing", "Offset" },
			{ TX("Tracking"), "camera.follow.tracking camera.follow.death", "On death;Lock vertical aim;Keep clear of the body" },
		};
		out = tabs;
		return 4;
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool have = HaveTarget(f);

		// The picker opening brings its group up.
		bool& wasOpen = c.Flag("camera.follow.picker.was", false);
		if (f.picker.open && !wasOpen) ShowGroup(c, "camera.follow.picker");
		wasOpen = f.picker.open;

		// Camera: the mode, what this camera does, and the one note line (a warning, the far-target
		// question, or what the chosen mode means).
		const char* camSummary = Fmt("%s%s%s", attach ? T("Attached") : T("Lock-on"), kDot,
			have ? Own(f.targetName.empty() ? std::string(TypeWord(f)) : f.targetName) : T("no target"));
		if (Group(c, col, "camera.follow.camera", T("Camera"), true, camSummary)) CameraGroup(c, col);

		const char* targetSummary = have ? Own(TargetShown(f) + (!attach && f.targetDistance > 0.0f ? std::string(Fmt("%s%.0fu", kDot, f.targetDistance)) : std::string()))
			: T("no target");
		if (Group(c, col, "camera.follow.target", T("Target"), true, targetSummary)) TargetGroup(c, col);

		const char* frameSummary = Fmt("%s%s%s", TF("Offset {0} / {1} / {2}", Fmt("%.0f", f.offset[0]), Fmt("%.0f", f.offset[1]), Fmt("%.0f", f.offset[2])),
			kDot, TF("FOV {0}", Fmt("%.0f", f.fov)));
		if (Group(c, col, "camera.follow.framing", T("Framing"), true, frameSummary)) FramingGroup(c, col);

		const char* trackSummary = attach ? T("rigid mount") : TF("smoothing {0}s", Fmt("%.2f", f.look));
		if (Group(c, col, "camera.follow.tracking", T("Tracking"), false, trackSummary)) TrackingGroup(c, col);

		const char* deathSummary = f.autoDead ? T("timed hold") : T("keep on death");
		if (Group(c, col, "camera.follow.death", T("On death"), false, deathSummary)) DeathGroup(c, col);

		const char* pickSummary = f.picker.open ? Own(f.picker.name) : nullptr;
		if (Group(c, col, "camera.follow.picker", T("Bone picker"), false, pickSummary)) PickerGroup(c, col);
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool have = HaveTarget(f);
		s.mode = T("FOLLOW CAMERA");
		s.badge = f.enabled ? T("LIVE") : nullptr;
		s.headline = have ? Own(TargetShown(f)) : T("No target");
		s.headlineNote = attach ? T("Attached") : T("Lock-on");
		s.detail = f.enabled ? T("Following live") : T("Press Live to see it follow");
	}

	// The shell calls this once a frame after the panels, with the game picture's rect.
	void Overlay(PanelCtx& c, const Rect& gameRect) override {
		FollowPickerOverlay(c, gameRect);
		// While Reposition flies the free cam the UI has no pointer: say on the picture how to finish.
		if (c.m.follow.repositioning && gameRect.Valid()) {
			const char* hint = c.m.follow.mode == FM::Mode::Attach
				? T("Fly with the mouse and W A S D  \xC2\xB7  left-click saves this spot  \xC2\xB7  Esc cancels")
				: T("Fly with the mouse and W A S D  \xC2\xB7  left-click places the camera here  \xC2\xB7  Esc cancels");
			const ImVec2 sz = TextSize(FontRole::Body, hint);
			const float pw = sz.x + S(28.0f), ph = sz.y + S(14.0f);
			const Rect chip(gameRect.Center().x - pw * 0.5f, gameRect.max.y - ph - S(14.0f), gameRect.Center().x + pw * 0.5f, gameRect.max.y - S(14.0f));
			ImDrawList* dl = ImGui::GetForegroundDrawList();
			dl->AddRectFilled(chip.min, chip.max, Rgb(0x0c0e12, 0xe0), S(4.0f));
			dl->AddRect(chip.min, chip.max, Fade(Acc().base, 0.6f), S(4.0f), 0, 1.0f);
			TextIn(dl, FontRole::Body, chip, Ink::Strong, hint, 0.5f);
		}
	}

	// Esc cancels what the section is in the middle of: the bone picker, or a reposition (whose own Esc
	// normally reaches the game first, MovieMode).
	bool Escape(PanelCtx& c) override {
		if (c.m.follow.picker.open) { c.act.Run("mirv_filmmaker follow picker cancel"); return true; }
		if (c.m.follow.repositioning) { c.act.Run("mirv_filmmaker follow repositioncancel"); return true; }
		return false;
	}

private:
	static const char* NearestLabel(const FM& f) { return f.type == FM::Type::Grenade ? T("Nearest Throw") : T("Select Nearest"); }

	// A string kept for the frame: the ring Fmt/TF share is shorter-lived than a std::string built from
	// several parts, so hand out a pointer into a small ring of owned strings.
	static const char* Own(const std::string& s) {
		static std::string ring[32];
		static int pos = 0;
		std::string& slot = ring[pos];
		pos = (pos + 1) % 32;
		slot = s;
		return slot.c_str();
	}

	// A far pick asks before it is used: a mis-click on a target across the map otherwise looks like the
	// camera broke. Nearer picks go straight through.
	static void Choose(PanelCtx& c, const FM::Candidate& cand) {
		const FM& f = c.m.follow;
		if (f.type == FM::Type::Grenade) {
			c.act.Run("mirv_filmmaker follow selecthandle %llu", (unsigned long long)cand.handle);
			return;
		}
		if (cand.distanceLevel >= 2) c.Value("camera.follow.pending", -1.0f) = (float)cand.index;
		else {
			c.Value("camera.follow.pending", -1.0f) = -1.0f;
			c.act.Run("mirv_filmmaker follow select %d", cand.index);
		}
	}

	// ----------------------------------------------------------------------------------- Camera
	static void CameraGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;

		// Lock-on is a placed turret; Attached rides along with the target.
		const char* modes[] = { T("Lock-on"), T("Attached") };
		int mode = attach ? 1 : 0;
		if (SegmentedRow("mode", col, T("Camera mode"), modes, 2, mode))
			c.act.Run("mirv_filmmaker follow mode %s", mode == 1 ? "attach" : "lockon");
		Tooltip(T("Lock-on is a placed camera that turns to follow; Attached rides along with the target."));

		// Place and Clear are Lock-on only. Reposition is shared: Lock-on moves the placed camera,
		// Attached captures the current freecam pose as offset, rotation and FOV relative to the bone.
		const char* labels[] = { f.hasCamera ? T("Replace") : T("Place"), T("Reposition"), T("Clear") };
		const ButtonKind kinds[] = { ButtonKind::Primary, ButtonKind::Plain, ButtonKind::Danger };
		const bool enabled[] = { !attach, true, !attach };
		const int b = ButtonsRow("camact", col, T("This camera"), labels, kinds, 3, enabled);
		if (b == 0) c.act.Run("mirv_filmmaker follow place");
		if (b == 1) c.act.Run("mirv_filmmaker follow reposition");
		if (b == 2) c.act.Run("mirv_filmmaker follow clear");

		// The note line: the far-target question, a warning, or the mode's meaning.
		const int pending = PendingIndex(c);
		const FM::Candidate* pend = nullptr;
		for (const FM::Candidate& cand : f.candidates) if (cand.index == pending) pend = &cand;
		const std::string pendText = pend ? std::string(pend->distanceLevel >= 3
			? TF("Very far target ({0}u). Use it anyway?", Fmt("%.0f", pend->distance))
			: TF("Far target ({0}u). Use it anyway?", Fmt("%.0f", pend->distance))) : std::string();
		const char* warn = "";
		if (f.repositioning)
			warn = attach ? T("Repositioning: fly with the mouse and W A S D, left-click to save this spot, Esc to cancel.")
				: T("Repositioning: fly with the mouse and W A S D, left-click to place the camera, Esc to cancel.");
		else if (!f.message.empty()) warn = f.message.c_str();
		else if (!attach && f.distanceLevel >= 3) warn = T("Target is very far from this camera.");
		else if (!attach && f.distanceLevel >= 2) warn = T("Selected target is far from this camera.");
		if (pend) ReservedNote(col, pendText.c_str(), Ink::Warn, 2);
		else if (*warn) ReservedNote(col, warn, Ink::Warn, 2);
		else ReservedNote(col, T("Lock-on is a placed camera that turns to follow; Attached rides along with the target."), Ink::Faint, 2);
	}

	static int PendingIndex(PanelCtx& c) { return (int)std::lround(c.Value("camera.follow.pending", -1.0f)); }

	// ----------------------------------------------------------------------------------- Target
	static void TargetGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool player = f.type == FM::Type::Player;
		const bool weapon = f.type == FM::Type::Weapon;

		// Type: one dropdown whose options depend on the camera mode.
		{
			static const char* const kValues[] = { "player", "grenade", "weapon" };
			const char* lock[] = { T("Player"), T("Grenade"), T("Weapon/C4") };
			const char* att[] = { T("Grenade"), T("Player Bone"), T("Weapon Attach") };
			const int lockType[] = { 0, 1, 2 }, attType[] = { 1, 0, 2 };
			const char* const* opts = attach ? att : lock;
			const int* types = attach ? attType : lockType;
			int current = 0;
			for (int i = 0; i < 3; ++i) if (types[i] == (int)f.type) current = i;
			const int pick = DropdownRow("type", col, T("Type"), opts, 3, current);
			if (pick >= 0) c.act.Run("mirv_filmmaker follow type %s", kValues[types[pick]]);
			Tooltip(T("What the camera locks onto, or mounts to in Attach mode."));
		}

		// Player: whose weapon to follow (weapon targets only).
		{
			std::vector<std::string> texts;
			for (const FM::Player& p : f.players) texts.push_back(PlayerText(p));
			std::vector<const char*> opts;
			int current = -1;
			for (size_t i = 0; i < texts.size(); ++i) {
				opts.push_back(texts[i].c_str());
				if (f.players[i].index == f.weaponFilterPlayer) current = (int)i;
			}
			if (opts.empty()) { opts.push_back(T("No players available")); current = 0; }
			else if (current < 0) current = 0;
			const int pick = DropdownRow("wplayer", col, T("Player"), opts.data(), (int)opts.size(), current, weapon && !f.players.empty());
			if (pick >= 0 && pick < (int)f.players.size()) c.act.Run("mirv_filmmaker follow weaponplayer %d", f.players[(size_t)pick].index);
			Tooltip(T("Whose weapon to follow. The target list below is filtered to this player."));
		}

		// Source: which copy of the weapon to follow.
		{
			const char* labels[] = { T("Auto"), T("Held"), T("Dropped") };
			int src = (int)f.weaponSource;
			if (SegmentedRow("wsource", col, T("Source"), labels, 3, src, weapon)) {
				static const char* const kNames[] = { "auto", "held", "dropped" };
				c.act.Run("mirv_filmmaker follow weaponsource %s", kNames[std::clamp(src, 0, 2)]);
			}
			Tooltip(T("Which copy of the weapon to follow. Auto takes whichever exists."));
		}

		// Target: the entity the camera follows, with Go To. The list beside the inspector shows the
		// same candidates.
		TargetDropdown(c, col);

		// Closest candidate: under the Target dropdown, in the control column, so it reads as part of it.
		{
			const Rect row = col.Row();
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const char* label = NearestLabel(f);
			const float bw = ButtonWidth(label);
			const float bh = std::min(row.H(), S(Surf().controlH));
			const float x0 = row.min.x + LabelCol(T("Target"));
			if (Button("nearest", CenterH(Rect(x0, row.min.y, x0 + bw, row.max.y), bh), label, ButtonKind::Plain))
				c.act.Run("mirv_filmmaker follow nearest");
			const FM::Candidate* first = f.candidates.empty() ? nullptr : &f.candidates[0];
			const std::string closest = first ? first->name + (Teamed(first->team) ? kDot + first->team : std::string()) : std::string(kDash);
			// The name wraps rather than running under the panel's edge.
			const Rect text(x0 + bw + S(10.0f), row.min.y, row.max.x, row.max.y);
			const char* line = TF("closest: {0}", closest.c_str());
			const char* starts[2];
			const char* ends[2];
			const int n = WrapLines(FontRole::Small, line, text.W(), starts, ends, 2);
			const float lh = TextSize(FontRole::Small, "Ag").y;
			for (int i = 0; i < n; ++i)
				Text(dl, FontRole::Small, ImVec2(text.min.x, text.Center().y - lh * (float)n * 0.5f + lh * (float)i), first ? Ink::Body : Ink::Faint,
					starts[i], ends[i]);
		}

		// Target is far away: answers the question the note line above asks. Only while a far pick waits
		// for the answer; two dead buttons the rest of the time only added noise.
		{
			const int pending = PendingIndex(c);
			bool live = false;
			for (const FM::Candidate& cand : f.candidates) if (cand.index == pending) live = true;
			if (!live && pending >= 0) c.Value("camera.follow.pending", -1.0f) = -1.0f;
		}
		if (PendingIndex(c) >= 0) {
			const int pending = PendingIndex(c);
			const bool live = true;
			const char* labels[] = { T("Use anyway"), T("Cancel") };
			const ButtonKind kinds[] = { ButtonKind::Plain, ButtonKind::Plain };
			const bool enabled[] = { live, live };
			const int b = ButtonsRow("farask", col, T("Target is far away"), labels, kinds, 2, enabled);
			if (b == 0 && live) c.act.Run("mirv_filmmaker follow select %d", pending);
			if (b >= 0) c.Value("camera.follow.pending", -1.0f) = -1.0f;
		}

		// Mount (Attached): the bone or attachment the camera rides, read off the selected entity.
		{
			const std::vector<MountOption> mounts = MountOptions(f);
			std::vector<const char*> opts;
			int current = 0;
			for (size_t i = 0; i < mounts.size(); ++i) {
				opts.push_back(mounts[i].label.c_str());
				if (mounts[i].id == f.attachment) current = (int)i;
			}
			if (opts.empty()) opts.push_back(T("No mount points"));
			bool pick = false;
			const int chosen = DropdownButtonRow("mount", col, T("Mount"), opts.data(), (int)opts.size(), current, attach && !mounts.empty(), T("Pick"),
				attach && player && f.targetIndex >= 0 && !f.picker.open, pick);
			if (chosen >= 0 && chosen < (int)mounts.size() && !mounts[(size_t)chosen].id.empty())
				c.act.Run("mirv_filmmaker follow bone %s", mounts[(size_t)chosen].id.c_str());
			Tooltip(T("The body part or gun point the camera rides. Eyes follows the view. A weapon switch keeps your mount for when the gun returns."));
			if (pick) c.act.Run("mirv_filmmaker follow picker open");
		}

		// Attached only: the mount's heading without its pitch and roll, so a camera on the head or a
		// hand turns with the player but never nods or tilts with them.
		{
			bool on = f.levelAim;
			if (SwitchRow("levelaim", col, T("Lock vertical aim"), on, nullptr, attach)) c.act.Run("mirv_filmmaker follow levelaim %d", on ? 1 : 0);
			Tooltip(T("The camera turns with the player but never tilts up, down or sideways with the mount."));
		}
		// Attached to a player only: a camera closer than the body part's radius slides along its own
		// view axis to the edge of it, so it never ends up inside the model.
		{
			bool on = f.clearance;
			if (SwitchRow("clearance", col, T("Keep clear of the body"), on, nullptr, attach && player))
				c.act.Run("mirv_filmmaker follow clearance %d", on ? 1 : 0);
			Tooltip(T("Keeps the camera from ending up inside the player model."));
		}

		// Event: the demo's recorded drops and pickups, so this covers the whole round rather than what
		// is on screen.
		EventRows(c, col);

		// Attach diagnostics, with `follow debug` on and a live attach.
		if (f.debug && attach && f.attachDebug.active) {
			const FM::AttachDebug& d = f.attachDebug;
			const std::string text = std::string("entity ") + std::to_string(d.entityIndex) + "  attach " + (d.attachId.empty() ? "-" : d.attachId)
				+ "  " + (d.source.empty() ? "-" : d.source) + "\n"
				+ Fmt("target %.1f, %.1f, %.1f", d.rawTarget[0], d.rawTarget[1], d.rawTarget[2]) + std::string("\n")
				+ Fmt("camera %.1f, %.1f, %.1f", d.camera[0], d.camera[1], d.camera[2]) + std::string("\n")
				+ Fmt("dist %.1f  aim %.1f  jitter %.2f  dC %.2f  dT %.2f", d.distance, d.aimError, d.jitter, d.cameraDelta, d.targetDelta);
			NoteRow(col, text.c_str(), Ink::Ok);
		}
	}

	static void TargetDropdown(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		std::vector<std::string> texts;
		int selected = -1;
		for (size_t i = 0; i < f.candidates.size(); ++i) {
			texts.push_back(CandidateText(f, f.candidates[i]));
			if (IsSelected(f, f.candidates[i])) selected = (int)i;
		}
		std::vector<const char*> opts;
		int offset = 0, current = 0;
		const bool any = !f.candidates.empty();
		if (!any) {
			opts.push_back(f.type == FM::Type::Grenade ? T("No throws nearby") : T("No targets \xE2\x80\x94 Select Nearest"));
		} else {
			// Without a selection the bar says what to do; the placeholder is not a choice.
			static std::string placeholder;
			if (selected < 0) {
				placeholder = TF("Select target ({0})", (int)f.candidates.size());
				opts.push_back(placeholder.c_str());
				offset = 1;
				current = 0;
			} else current = selected;
			for (const std::string& t : texts) opts.push_back(t.c_str());
			if (selected >= 0) current = selected;
		}
		bool goTo = false;
		const int pick = DropdownButtonRow("target", col, T("Target"), opts.data(), (int)opts.size(), current, any, T("Go To"),
			f.targetIndex >= 0, goTo);
		if (pick >= offset && pick - offset < (int)f.candidates.size()) Choose(c, f.candidates[(size_t)(pick - offset)]);
		if (goTo) c.act.Run("mirv_filmmaker follow goto");
	}

	static void EventRows(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool weapon = f.type == FM::Type::Weapon;
		const bool eventsRelevant = f.type == FM::Type::Grenade || weapon;
		std::vector<std::string> texts;
		std::vector<const char*> opts;
		int current = 0;
		std::string display;
		for (size_t i = 0; i < f.events.size(); ++i) {
			texts.push_back(EventText(f.events[i]));
			if (f.events[i].index == f.selectedEvent) current = (int)i;
		}
		for (const std::string& t : texts) opts.push_back(t.c_str());
		bool any = !opts.empty() && weapon;
		if (opts.empty()) {
			std::string scan = T("No drop/pickup events near here.");
			if (f.eventStatus == 1) {
				scan = T("Scanning demo for drop/pickup events...");
				if (f.eventScanSeconds >= 0.5f) scan += Fmt(" %.0fs", f.eventScanSeconds);
			} else if (f.eventStatus == 3) {
				scan = f.eventError.empty() ? std::string(T("Event scan unavailable for this demo.")) : std::string(TF("Event scan failed: {0}", f.eventError.c_str()));
			}
			if (!weapon) scan = T("No events");
			display = scan;
			opts.push_back(display.c_str());
		}
		const int pick = DropdownRow("event", col, T("Event"), opts.data(), (int)opts.size(), current, any);
		if (pick >= 0 && pick < (int)f.events.size()) c.act.Run("mirv_filmmaker follow eventselect %d", f.events[(size_t)pick].index);
		Tooltip(T("Drops and pickups from the whole round, not just what is on screen."));

		// Go To Event / Go To Throw: jumps the demo to that moment, so you can mount the camera on an
		// item as it changes hands.
		const char* label = f.type == FM::Type::Grenade ? (f.grenadePending ? T("Waiting for Throw...") : T("Go To Throw")) : T("Go To Event");
		const char* labels[] = { label };
		const ButtonKind kinds[] = { f.grenadePending ? ButtonKind::Primary : ButtonKind::Plain };
		const bool enabled[] = { eventsRelevant };
		const int b = ButtonsRow("evgo", col, T("Events"), labels, kinds, 1, enabled);
		Tooltip(T("Jumps the demo to that moment."));
		if (b == 0) c.act.Run("mirv_filmmaker follow previewtick");
	}

	// ----------------------------------------------------------------------------------- Framing
	// One slider row: label, range, decimals, unit, the model's value, the `follow` verb, the tooltip.
	static void Slide(PanelCtx& c, Column& col, const char* id, const char* label, float lo, float hi, float step, int decimals,
		const char* unit, float value, const char* verb, const char* tip, bool enabled = true) {
		float v = value;
		SliderSpec spec;
		spec.min = lo; spec.max = hi; spec.step = step;
		spec.fillFromZero = lo < 0.0f;
		char fmt[16];
		std::snprintf(fmt, sizeof(fmt), "%%.%df%%s", decimals);
		if (SliderRow(id, col, label, v, spec, Fmt(fmt, value, unit), enabled)) c.act.Run("mirv_filmmaker follow %s %.3f", verb, v);
		Tooltip(tip);
	}

	static void FramingGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const char* deg = "\xC2\xB0";
		GroupCaption(col, T("Offset"));
		Slide(c, col, "offx", T("Off X"), -256.0f, 256.0f, 0.1f, 1, "u", f.offset[0], "offsetx", T("Lock-on: world X aim offset. Attached: forward / back from the mount."));
		Slide(c, col, "offy", T("Off Y"), -256.0f, 256.0f, 0.1f, 1, "u", f.offset[1], "offsety", T("Lock-on: world Y aim offset. Attached: right / left from the mount."));
		Slide(c, col, "offz", T("Off Z"), -256.0f, 256.0f, 0.1f, 1, "u", f.offset[2], "offsetz", T("Lock-on: world height aim offset. Attached: up / down in the mount axes."));
		GroupCaption(col, T("Rotation"));
		Slide(c, col, "pitch", T("Pitch"), -180.0f, 180.0f, 1.0f, 0, deg, f.rotation[0], "rotpitch", T("Camera pitch relative to the target."));
		Slide(c, col, "yaw", T("Yaw"), -180.0f, 180.0f, 1.0f, 0, deg, f.rotation[1], "rotyaw", T("Camera yaw relative to the target."));
		Slide(c, col, "roll", T("Roll"), -180.0f, 180.0f, 1.0f, 0, deg, f.rotation[2], "rotroll", T("Camera roll relative to the target."));
		GroupCaption(col, T("Lens"));
		Slide(c, col, "fov", T("FOV"), 1.0f, 170.0f, 1.0f, 0, "", f.fov, "fov", nullptr);
		col.Gap(6.0f);
		// One Reset for the shot: framing and tracking together.
		const char* labels[] = { T("Reset") };
		if (ButtonsRow("reset", col, "", labels, nullptr, 1) == 0) {
			c.act.Run("mirv_filmmaker follow reset framing");
			c.act.Run("mirv_filmmaker follow reset tracking");
		}
	}

	// ----------------------------------------------------------------------------------- Tracking
	// Attached is a rigid mount, so only Lock-on has aim smoothing and prediction.
	static void TrackingGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool lock = f.mode == FM::Mode::LockOn;
		GroupCaption(col, T("Aim"));
		Slide(c, col, "look", T("Aim smoothing"), 0.0f, 1.0f, 0.01f, 2, "s", f.look, "look", T("0 snaps to the target; higher eases the turn."), lock);
		Slide(c, col, "position", T("Target smoothing"), 0.0f, 1.0f, 0.01f, 2, "s", f.position, "position", T("Smooths the point the placed camera watches. The camera position stays fixed."), lock);
		Slide(c, col, "predict", T("Predict"), 0.0f, 0.5f, 0.01f, 2, "s", f.prediction, "prediction", T("Leads the target by this much, so fast movers stay framed."), lock);
		Slide(c, col, "deadzone", T("Deadzone"), 0.0f, 10.0f, 0.1f, 1, "\xC2\xB0", f.deadzone, "deadzone", T("Angle the target may move inside before the camera reacts."), lock);
		Slide(c, col, "maxturn", T("Turn/s"), 0.0f, 1440.0f, 1.0f, 0, "\xC2\xB0", f.maxTurn, "maxturn", T("Ceiling on how fast the camera may swing."), lock);
	}

	// ----------------------------------------------------------------------------------- On death
	static void DeathGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool player = f.type == FM::Type::Player;
		// Applies to a player target, or a weapon followed through its player.
		const bool applies = player || (f.type == FM::Type::Weapon && f.weaponPlayerIndex >= 0);
		const bool willRetarget = player && (f.switchWeapon || f.switchBomb);

		const char* labels[] = { T("Keep following"), T("Timed hold") };
		int mode = f.autoDead ? 1 : 0;
		if (SegmentedRow("autodead", col, T("On death"), labels, 2, mode, applies)) c.act.Run("mirv_filmmaker follow autodead %d", mode == 1 ? 1 : 0);
		Tooltip(T("Keep following watches the ragdoll while it exists. Timed hold stops after the duration below."));
		Slide(c, col, "deathhold", T("Death hold"), 0.0f, 10.0f, 0.1f, 1, "s", f.deathHold, "deathhold",
			T("Seconds to follow the body before stopping or switching target. Pausing the demo pauses it."),
			applies && (f.autoDead || willRetarget));
		{
			bool on = f.switchWeapon;
			if (SwitchRow("swweapon", col, T("Retarget dropped weapon"), on, nullptr, applies && player)) c.act.Run("mirv_filmmaker follow switchweapon %d", on ? 1 : 0);
			Tooltip(T("After the death hold, follow the dropped weapon."));
			bool bomb = f.switchBomb;
			if (SwitchRow("swbomb", col, T("Retarget dropped C4"), bomb, nullptr, applies && player)) c.act.Run("mirv_filmmaker follow switchbomb %d", bomb ? 1 : 0);
			Tooltip(T("After the death hold, follow dropped C4 when available."));
		}
		GroupCaption(col, T("When target disappears"));
		bool hold = f.holdLast;
		if (SwitchRow("holdlast", col, T("Hold last camera pose"), hold)) c.act.Run("mirv_filmmaker follow hold %d", hold ? 1 : 0);
		Tooltip(T("Holds the last view once the target or body is gone."));
	}

	// ----------------------------------------------------------------------------------- Bone picker
	// The controls of the picker: the view, the point, the player and how far, then Play / Cancel / Use.
	// The skeleton itself is drawn over the game picture (Overlay); the Point list below is the same
	// choice by name. Open it with Pick on the Mount row.
	static void PickerGroup(PanelCtx& c, Column& col) {
		const FM::Picker& pk = c.m.follow.picker;
		const bool open = pk.open;
		ImDrawList* dl = ImGui::GetWindowDrawList();

		// Who and what: a team-coloured bar, the player, the pick in words and its skeleton name.
		{
			const Rect row = col.Row();
			float x = row.min.x;
			if (open) {
				dl->AddRectFilled(ImVec2(x, row.Center().y - S(9.0f)), ImVec2(x + S(3.0f), row.Center().y + S(9.0f)), FollowTeamColor(pk.team), S(1.0f));
				x += S(11.0f);
				char nb[128];
				const char* who = Ellipsize(FontRole::Body, pk.name.c_str(), S(140.0f), nb, sizeof(nb));
				TextIn(dl, FontRole::Body, Rect(x, row.min.y, row.max.x, row.max.y), Ink::Soft, who, 0.0f);
				x += TextSize(FontRole::Body, who).x + S(6.0f);
				TextIn(dl, FontRole::Body, Rect(x, row.min.y, row.max.x, row.max.y), Ink::Faint, "\xC2\xB7", 0.0f);
				x += S(12.0f);
				std::string pick;
				if (pk.selected.empty()) pick = T("Click a point");
				else if (pk.selectedGun) {
					const FM::Picker::GunPoint* gp = nullptr;
					for (const FM::Picker::GunPoint& g : pk.gun) if (g.id == pk.selected) gp = &g;
					pick = (pk.gunName.empty() ? std::string() : pk.gunName + " ") + (gp ? FollowGunPointLabel(*gp) : FollowGunLabel(pk.selected));
				} else pick = FollowBoneLabel(pk.selected);
				TextIn(dl, FontRole::BodyStrong, Rect(x, row.min.y, row.max.x, row.max.y), pk.selectedGun ? FollowGunColor() : Ink::Strong, pick.c_str(), 0.0f);
				x += TextSize(FontRole::BodyStrong, pick.c_str()).x + S(8.0f);
				if (!pk.selected.empty())
					TextIn(dl, FontRole::NumSmall, Rect(x, row.min.y, row.max.x, row.max.y), Ink::Faint, pk.selected.c_str(), 0.0f);
			} else {
				TextIn(dl, FontRole::Body, row, Ink::Faint, T("Pick"), 0.0f);
			}
		}

		// Overview circles the player; Camera view looks through the follow camera from the point.
		{
			const char* views[] = { T("Overview"), T("Camera view") };
			int view = pk.preview ? 1 : 0;
			if (SegmentedRow("view", col, T("View"), views, 2, view, open)) c.act.Run("mirv_filmmaker follow picker preview %d", view);
			Tooltip(view == 1 ? T("Look through the follow camera from the point you picked.") : T("Circle the player and click the point the camera should ride."));
		}

		// The point, by name: every joint the view shows, then the gun's points.
		{
			const bool showAll = c.Flag("camera.follow.picker.all", false);
			std::vector<std::string> texts;
			std::vector<int> ref; // >= 0 a bone, <= -2 a gun point (-2 - index)
			int current = -1;
			for (size_t i = 0; i < pk.bones.size(); ++i) {
				const FM::Picker::Bone& b = pk.bones[i];
				if (!(showAll || FollowBoneIsCommon(b.name) || (!pk.selectedGun && b.name == pk.selected))) continue;
				if (!pk.selectedGun && b.name == pk.selected) current = (int)texts.size();
				texts.push_back(FollowBoneLabel(b.name));
				ref.push_back((int)i);
			}
			for (size_t i = 0; i < pk.gun.size(); ++i) {
				if (pk.selectedGun && pk.gun[i].id == pk.selected) current = (int)texts.size();
				texts.push_back((pk.gunName.empty() ? std::string() : pk.gunName + " ") + FollowGunPointLabel(pk.gun[i]));
				ref.push_back(-2 - (int)i);
			}
			std::vector<const char*> opts;
			for (const std::string& t : texts) opts.push_back(t.c_str());
			if (opts.empty()) { opts.push_back(T("Click a point")); current = 0; }
			else if (current < 0) current = 0;
			const int pick = DropdownRow("point", col, T("Mount"), opts.data(), (int)opts.size(), current, open && !texts.empty());
			if (pick >= 0 && pick < (int)ref.size()) {
				if (ref[(size_t)pick] >= 0) c.act.Run("mirv_filmmaker follow picker select %s", pk.bones[(size_t)ref[(size_t)pick]].name.c_str());
				else c.act.Run("mirv_filmmaker follow picker selectgun %s", pk.gun[(size_t)(-2 - ref[(size_t)pick])].id.c_str());
			}

			bool all = showAll;
			if (SwitchRow("allbones", col, T("All bones"), all, nullptr, open)) { c.Flag("camera.follow.picker.all", false) = all; c.ui.Touch(); }
			Tooltip(T("Shows every bone, fingers included."));
		}

		// Another player, as a name tag in the view does.
		{
			std::vector<std::string> texts;
			std::vector<const char*> opts;
			int current = 0;
			for (size_t i = 0; i < pk.players.size(); ++i) {
				texts.push_back(pk.players[i].name + (pk.players[i].alive ? std::string() : kDot + std::string(T("dead"))));
				if (pk.players[i].entity == pk.entity) current = (int)i;
			}
			for (const std::string& t : texts) opts.push_back(t.c_str());
			if (opts.empty()) opts.push_back(T("No players available"));
			const int pick = DropdownRow("pkplayer", col, T("Player"), opts.data(), (int)opts.size(), current, open && !pk.players.empty());
			if (pick >= 0 && pick < (int)pk.players.size()) c.act.Run("mirv_filmmaker follow picker player %d", pk.players[(size_t)pick].entity);
		}

		// How far the orbit camera stands (the wheel over the view does the same).
		Slide(c, col, "pkdist", T("Distance"), pk.minDistance, std::max(pk.maxDistance, pk.minDistance + 1.0f), 1.0f, 0, "u", pk.distance,
			"picker distance", T("Move the camera in or out."), open);

		const char* labels[] = { pk.playing ? T("Pause") : T("Play"), T("Cancel"), T("Use this bone") };
		const ButtonKind kinds[] = { ButtonKind::Plain, ButtonKind::Plain, ButtonKind::Primary };
		const bool enabled[] = { open, open, open };
		const int b = ButtonsRow("pkact", col, "", labels, kinds, 3, enabled);
		if (b == 0) c.act.Run("mirv_filmmaker follow picker play");
		if (b == 1) c.act.Run("mirv_filmmaker follow picker cancel");
		if (b == 2) c.act.Run("mirv_filmmaker follow picker use");
	}
};

} // namespace

Section* MakeFollowSection() {
	static FollowSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
