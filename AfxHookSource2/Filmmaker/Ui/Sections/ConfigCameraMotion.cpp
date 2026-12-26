// Config › Camera: the card bodies for Smooth View, Handheld Camera, Weapon Recoil, Weapon Bob and
// Viewmodel. Ported from Panorama/ConfigHudCameraTabJs.h: the same rows in the same order, the same
// ranges, and the same console line behind each. Where a Panorama row was hidden by a choice
// (Center Lock's strength, the shared viewmodel's values) it is disabled in place here.

#include "ConfigCameraUi.h"
#include "EffectsButtonRow.h"   // ConfirmRow

namespace Filmmaker {
namespace Ui {
namespace CfgCam {

namespace {

// ---------------------------------------------------------------------------------------------- hinge

// The Pivot drawer of Weapon Recoil and Weapon Bob: where the weapon hinges, per weapon class. The gun
// in shot picks the class, and the other classes are locked: a hinge is tuned by watching the weapon
// swing around it. owner is "recoil" or "bob" (the commands' word); amber says which marker colour.
void PivotGroup(PanelCtx& c, Column& col, const char* owner, const char* groupId, const WeaponPivotModel& pv, bool amber) {
	const int live = pv.LiveIndex();
	static const char* const kClassLabels[WeaponPivotModel::kClasses] = {
		TX("Rifle"), TX("SMG"), TX("Pistol"), TX("Shotgun"), TX("Sniper"), TX("Knife"), TX("Utility") };

	std::string summary;
	if (live >= 0) {
		summary = T(kClassLabels[live]);
		std::string gun = pv.weapon;
		if (gun.compare(0, 7, "weapon_") == 0) gun.erase(0, 7);
		if (!gun.empty()) summary += " (" + gun + ")";
		if (pv.known[live])
			summary += Fmt(" \xC2\xB7 %.1fu / %.1fu / %.1fu", (double)pv.table[live][0], (double)pv.table[live][1], (double)pv.table[live][2]);
	} else {
		summary = T("No weapon in shot");
	}
	if (!Group(c, col, groupId, T("Pivot"), false, summary.c_str())) return;

	// The marker orb (lit = pinned on) and Reset Pivots.
	{
		const Rect row = col.Row();
		const float w = S(32.0f), h = S(Surf().controlH), gap = S(6.0f);
		const float y = row.Center().y - h * 0.5f;
		ImGui::PushID(owner);
		if (IconButton("marker", Rect(row.min.x, y, row.min.x + w, y + h), Icon::Eye, pv.marker ? ButtonKind::Primary : ButtonKind::Plain, true,
			TF("Shows a {0} marker where the weapon pivots. "
				"Off also hides the marker that flashes after each edit.", amber ? T("amber") : T("cyan")))) {
			c.act.Run("mirv_filmmaker pivotorb %s toggle quiet", owner);
			if (pv.marker) c.act.Run("mirv_filmmaker pivotorb %s hide quiet", owner);
		}
		if (IconButton("reset", Rect(row.min.x + w + gap, y, row.min.x + w * 2.0f + gap, y + h), Icon::Undo, ButtonKind::Plain, true,
			T("Reset pivots: puts every weapon class back on its default pivot and hides the marker."))) {
			c.act.Run("mirv_filmmaker pivot %s reset", owner);
			c.act.Run("mirv_filmmaker pivotorb %s off quiet", owner);
		}
		ImGui::PopID();
	}

	// The class in shot. Only it is editable; the rest show what is locked.
	{
		const char* labels[WeaponPivotModel::kClasses];
		bool enabled[WeaponPivotModel::kClasses];
		for (int i = 0; i < WeaponPivotModel::kClasses; ++i) {
			labels[i] = T(kClassLabels[i]);
			enabled[i] = i == live;
		}
		OptionGrid(col, "class", nullptr, labels, WeaponPivotModel::kClasses, 4, live, true, enabled);
	}

	struct Axis { const char* id; const char* label; const char* word; const char* tip; };
	static const Axis axes[3] = {
		{ "fwd", TX("Forward"), "fwd",
			TX("How far in front of the eye the weapon pivots. Larger swings the muzzle more in a turn; negative suits a weapon held at the shoulder.") },
		{ "right", TX("Right"), "right", TX("Sideways position of the hinge. Positive is toward the right hand.") },
		{ "up", TX("Up"), "up", TX("Vertical position of the hinge. Negative is below the eye, where a held weapon sits.") },
	};
	for (int a = 0; a < 3; ++a) {
		const SliderDef d = { axes[a].id, axes[a].label, -30.0f, 30.0f, 1, "u", false, axes[a].tip, true };
		float v = 0.0f;
		const float cur = live >= 0 ? pv.table[live][a] : 0.0f;
		if (ValueRow(col, d, cur, v, live >= 0))
			c.act.Run("mirv_filmmaker pivot %s set %s %s %.1f", owner, WeaponPivotModel::ClassName(live), axes[a].word, (double)v);
	}
}

// ---------------------------------------------------------------------------------------------- recoil

struct ScopeKey { const char* key; const char* label; };
const ScopeKey kSlots[] = { { "primary", TX("Primary") }, { "secondary", TX("Secondary") } };
const ScopeKey kTypes[] = { { "pistol", TX("Pistols") }, { "smg", TX("SMGs") }, { "rifle", TX("Rifles") }, { "shotgun", TX("Shotguns") },
	{ "sniper", TX("Snipers") }, { "lmg", TX("LMGs") } };

// The key a scope kind lands on: the gun in shot's own slot or type when it has one, else the first.
const char* DefaultScopeKey(int kind, const ConfigCameraModel::Recoil& r) {
	const std::string& live = kind == 1 ? r.liveSlot : r.liveType;
	if (kind == 1) {
		for (const ScopeKey& k : kSlots) if (live == k.key) return k.key;
		return kSlots[0].key;
	}
	for (const ScopeKey& k : kTypes) if (live == k.key) return k.key;
	return kTypes[0].key;
}

std::string Upper(const std::string& s) {
	char buf[96];
	ToUpper(s.c_str(), buf, sizeof(buf));
	return buf;
}

} // namespace

// ---------------------------------------------------------------------------------------------- smooth view

void SmoothViewCard(PanelCtx& c, Column& col) {
	const auto& s = c.m.configCamera.smoothView;
	if (Group(c, col, "config.camera.sv.view", T("View"), true)) {
		ToggleRow(c, col, "fall", TX("Fall pitch"), s.falling, "mirv_filmmaker smoothview falling toggle");
		ToggleRow(c, col, "jump", TX("Jump kick"), s.jumping, "mirv_filmmaker smoothview jumping toggle");
		// Fisheye is its own pass with its own command; it lives here because it is a camera look.
		ToggleRow(c, col, "fisheye", TX("Fisheye Lens"), s.fisheye, "mirv_filmmaker fisheye toggle");
	}
	if (Group(c, col, "config.camera.sv.breathing", T("Breathing"), true)) {
		ToggleRow(c, col, "sway", TX("Health Sway"), s.healthSway, "mirv_filmmaker smoothview healthSway toggle",
			TX("Breathing gets heavier as health drops."));
		CmdValueRow(c, col, { "bx", TX("Freq X"), 0.1f, 2.0f, 2, kTimes, false, TX("Speed of the side-to-side half of the idle breathing figure-8.") },
			s.breathX, "mirv_filmmaker smoothview breathX");
		CmdValueRow(c, col, { "by", TX("Freq Y"), 0.1f, 2.0f, 2, kTimes, false, TX("Speed of the up-and-down half of the idle breathing figure-8.") },
			s.breathY, "mirv_filmmaker smoothview breathY");
		CmdValueRow(c, col, { "stand", TX("Stand Amp"), 0.0f, 2.0f, 2, kDegree, false, TX("Size of the breathing sway while standing still, in degrees.") },
			s.standAmp, "mirv_filmmaker smoothview standAmp");
		CmdValueRow(c, col, { "walk", TX("Walk Amp"), 0.0f, 2.0f, 2, kDegree, false, TX("Size of the breathing sway while walking, in degrees.") },
			s.walkAmp, "mirv_filmmaker smoothview walkAmp");
		CmdValueRow(c, col, { "run", TX("Run Amp"), 0.0f, 2.0f, 2, kDegree, false, TX("Size of the breathing sway while running, in degrees.") },
			s.runAmp, "mirv_filmmaker smoothview runAmp");
	}
	if (Group(c, col, "config.camera.sv.tilt", T("Tilt"), true)) {
		ToggleRow(c, col, "tilton", TX("Strafe Tilt"), s.tiltEnabled, "mirv_filmmaker smoothview tiltEnabled toggle");
		ToggleRow(c, col, "tiltinv", TX("Reverse tilt"), s.tiltInvert, "mirv_filmmaker smoothview tiltInv toggle");
		CmdValueRow(c, col, { "tilt", TX("Tilt Angle"), 0.0f, 60.0f, 0, "", false, TX("How far the view leans into a strafe. 0 keeps the horizon level.") },
			s.tilt, "mirv_filmmaker smoothview tilt");
		CmdValueRow(c, col, { "tiltspeed", TX("Tilt Speed"), 0.5f, 30.0f, 1, kTimes, false, TX("How quickly the lean reaches full angle and returns. Higher is snappier.") },
			s.tiltSpeed, "mirv_filmmaker smoothview tiltSpeed");
	}
}

// ---------------------------------------------------------------------------------------------- handheld

void HandheldCard(PanelCtx& c, Column& col) {
	const auto& h = c.m.configCamera.handheld;
	if (Group(c, col, "config.camera.hh.general", T("General"), true)) {
		ToggleRow(c, col, "vm", TX("Decouple Viewmodel"), h.viewmodelDecoupled, "mirv_filmmaker handheld viewmodel toggle",
			TX("Keeps the weapon independent from handheld movement."));
		ToggleRow(c, col, "lock", TX("Center Lock"), h.centerLockOn, "mirv_filmmaker handheld centerlock toggle",
			TX("Keeps recorded aim centered while the camera still moves."));
		// Dimmed, not hidden, while Center Lock is off: it still shows what it would do.
		CmdValueRow(c, col, { "lockpct", TX("Lock Strength"), 0.0f, 100.0f, 0, "%", false,
			TX("How strongly the recorded aim is pulled back to screen centre, so added motion never hides the action.") },
			h.centerLock, "mirv_filmmaker handheld centerlockpct", h.centerLockOn);
	}
	if (Group(c, col, "config.camera.hh.movement", T("Movement"), true)) {
		CmdValueRow(c, col, { "drift", TX("Drift"), 0.0f, 150.0f, 0, "%", true, TX("Slow sway, jitter and tremble, as if someone is holding the camera.") },
			h.drift, "mirv_filmmaker handheld drift");
		CmdValueRow(c, col, { "driftdir", TX("Drift Direction"), 0.0f, 360.0f, 0, kDegree, false,
			TX("Which way the slow drift leans. Most clips see only one lean.") },
			h.driftDir, "mirv_filmmaker handheld driftdir");
		CmdValueRow(c, col, { "tilt", TX("Ambient Tilt"), 0.0f, 150.0f, 0, "%", true, TX("A slow lean that wanders while the shot runs.") },
			h.tilt, "mirv_filmmaker handheld tilt");
		CmdValueRow(c, col, { "variance", TX("Variance"), 0.0f, 100.0f, 0, "%", false,
			TX("Varies each pass of a motion curve so a looping take stops reading as a loop.") },
			h.variance, "mirv_filmmaker handheld variance");
	}
	if (Group(c, col, "config.camera.hh.curves", T("Curves"), true)) {
		CmdValueRow(c, col, { "curve", TX("Motion Curves"), 0.0f, 150.0f, 0, "%", true,
			TX("Recorded human camera motion, switching itself between idle, walk and run.") },
			h.curve, "mirv_filmmaker handheld curve");
		CmdValueRow(c, col, { "speed", TX("Curve Speed"), 25.0f, 300.0f, 0, "%", false,
			TX("Playback speed of those recorded curves. Higher makes the operator seem more restless.") },
			h.speed, "mirv_filmmaker handheld speed");

		struct Curve { const char* key; const char* name; };
		static const Curve curves[] = {
			{ "INVESTIGATION", TX("Investigation") }, { "THE_CLOSEUP", TX("The Closeup") }, { "THE_WEDDING", TX("The Wedding") },
			{ "WALK_TO_THE_STORE", TX("Walk to the Store") }, { "HANDYCAM_RUN", TX("HandyCam Run") }, { "OUT_CAR_WINDOW", TX("Out Car Window") },
			{ "BIKE_ON_GRAVEL_2D", TX("Bike On Gravel") }, { "SPACESHIP_SHAKE_2D", TX("Spaceship Shake") }, { "THE_ZEEK_2D", TX("The Zeek") } };
		const int n = (int)(sizeof(curves) / sizeof(curves[0]));
		const char* names[9];
		for (int i = 0; i < n; ++i) names[i] = T(curves[i].name);

		{
			const Rect cap = col.Take(20.0f);
			RowCaption(cap, T("Curve per movement state"), true);
		}
		struct State { const char* id; const char* label; const std::string* key; const char* word; const char* tip; };
		const State states[3] = {
			{ "idle", TX("Standing"), &h.idle, "idle", nullptr },
			{ "walk", TX("Walking"), &h.walk, "walk", nullptr },
			{ "run", TX("Running"), &h.run, "run", nullptr },
		};
		for (const State& s : states) {
			int cur = -1;
			for (int i = 0; i < n; ++i) if (*s.key == curves[i].key) cur = i;
			const int picked = PickRow(col, s.id, T(s.label), names, n, cur, T("Choose\xE2\x80\xA6"), true, s.tip);
			if (picked >= 0) c.act.Run("mirv_filmmaker handheld preset %s %s quiet", s.word, curves[picked].key);
		}
	}
	if (Group(c, col, "config.camera.hh.detail", T("Detail"), false,
		Fmt("%.0f%% \xC2\xB7 %.0f s", (double)h.regrip, (double)h.period))) {
		CmdValueRow(c, col, { "regrip", TX("Re-grip Fumbles"), 0.0f, 150.0f, 0, "%", true, TX("Occasional jolts, as if the operator adjusts their grip.") },
			h.regrip, "mirv_filmmaker handheld regrip");
		CmdValueRow(c, col, { "period", TX("Fumble Gap"), 2.0f, 60.0f, 0, "s", false, TX("Average seconds between those grip adjustments.") },
			h.period, "mirv_filmmaker handheld period");
	}
}

// ---------------------------------------------------------------------------------------------- recoil

void RecoilCard(PanelCtx& c, Column& col, RecoilUi& ui) {
	const auto& r = c.m.configCamera.recoil;

	// Which weapons the sliders below edit. The sliders always edit the selected scope; narrower beats
	// broader when a shot matches several (type, then slot, then all).
	if (Group(c, col, "config.camera.wr.scope", T("Applies to"), true)) {
		int kind = r.scope == "slot" ? 1 : r.scope == "type" ? 2 : 0;
		const char* kinds[] = { T("All"), T("Slot"), T("Type") };
		if (SegmentedRow("scope", col, "", kinds, 3, kind)) {
			if (kind == 0) c.act.Run("mirv_filmmaker weaponrecoil scope all quiet");
			else c.act.Run("mirv_filmmaker weaponrecoil scope %s %s quiet", kind == 1 ? "slot" : "type", DefaultScopeKey(kind, r));
		}
		// The key picker keeps one height for Slot and Type, and is dimmed under All.
		{
			const bool slot = r.scope == "slot";
			const ScopeKey* list = slot ? kSlots : kTypes;
			const int n = slot ? 2 : 6;
			const char* labels[6];
			int sel = -1;
			for (int i = 0; i < n; ++i) {
				labels[i] = T(list[i].label);
				if (r.scopeKey == list[i].key) sel = i;
			}
			float widest = 0.0f;
			for (const ScopeKey& k : kTypes) widest = std::max(widest, ButtonWidth(T(k.label)));
			if (r.scope == "all") sel = -1;
			const int picked = OptionGrid(col, "key", nullptr, labels, n, 6, sel, r.scope != "all", nullptr, 6, nullptr, widest);
			if (picked >= 0) c.act.Run("mirv_filmmaker weaponrecoil scope %s %s quiet", slot ? "slot" : "type", list[picked].key);
		}

		// Says whether the sliders below are this scope's own values or inherited ones, and what the
		// scope reaches.
		{
			const std::string gun = Upper(r.live);
			const std::string inUse = r.live.empty() ? std::string() : std::string(" ") + TF("Gun in shot: {0}.", gun.c_str());
			const bool missing = r.scope != "all" && !r.live.empty() && !r.scopeCovers;
			std::string note;
			if (missing) {
				note = TF("This scope does not cover the gun in shot ({0}). Changes here will not show until a matching weapon fires.", gun.c_str());
			} else if (r.scope == "all") {
				note = r.overrides > 0
					? TN(r.overrides, "All weapons. {0} override set.", "All weapons. {0} overrides set.")
					: T("All weapons.");
				note += inUse;
			} else {
				note = (r.scopeOwn ? T("Editing settings that belong to this scope.")
					: T("Inheriting. Move a slider to give this scope its own settings.")) + inUse;
			}
			NoteRow(col, note.c_str(), missing ? Acc().base : Ink::Faint);
		}
		{
			const char* labels[] = { T("Clear Override") };
			const ButtonKind kinds1[] = { ButtonKind::Plain };
			const bool enabled[] = { r.scope != "all" && r.scopeOwn };
			if (ButtonsRow("clear", col, "", labels, kinds1, 1, enabled) == 0) c.act.Run("mirv_filmmaker weaponrecoil scopeclear");
		}
	}

	// Named presets: a tuning snapshot plus the selected scope. Picking one loads it.
	if (r.isDefault) ui.loaded.clear();
	{
		std::string summary = ui.loaded.empty() ? (r.isDefault ? T("Default tuning") : T("Custom tuning")) : ui.loaded;
		if (Group(c, col, "config.camera.wr.preset", T("Preset"), false, summary.c_str())) {
			std::vector<std::string> items;
			for (const auto& p : r.presets) {
				const std::string scope = p.scope == "all" ? std::string(T("All"))
					: p.scope == "slot" ? std::string(TF("Slot: {0}", p.key.c_str())) : std::string(TF("Type: {0}", p.key.c_str()));
				items.push_back(p.name + "  \xC2\xB7  " + scope);
			}
			const bool none = r.presets.empty();
			if (none) items.push_back(T("No saved presets yet."));
			std::vector<const char*> ptrs;
			for (const std::string& s : items) ptrs.push_back(s.c_str());
			int cur = -1;
			for (size_t i = 0; i < r.presets.size(); ++i) if (r.presets[i].name == ui.loaded) cur = (int)i;
			const float delW = S(32.0f), gap = S(6.0f);
			Rect row;
			const int picked = PickRow(col, "preset", T("Preset"), ptrs.data(), (int)ptrs.size(), cur, summary.c_str(), true, nullptr, delW + gap, &row);
			if (picked >= 0 && !none) {
				ui.loaded = r.presets[(size_t)picked].name;
				c.act.Run("mirv_filmmaker weaponrecoil preset load \"%s\"", ui.loaded.c_str());
			}
			const float h = S(Surf().controlH);
			const float y = row.Center().y - h * 0.5f;
			if (IconButton("del", Rect(row.max.x - delW, y, row.max.x, y + h), Icon::Trash, ButtonKind::Danger, cur >= 0, T("Delete this preset")))
				ui.deleteArmed = r.presets[(size_t)cur].name;
			if (cur < 0 || ui.deleteArmed != r.presets[(size_t)cur].name) ui.deleteArmed.clear();
			if (!ui.deleteArmed.empty()) {
				const int answer = ConfirmRow(col, "delpreset", TF("Delete the preset {0}?", ui.deleteArmed.c_str()), T("Delete"));
				if (answer == 1) {
					c.act.Run("mirv_filmmaker weaponrecoil preset delete \"%s\"", ui.deleteArmed.c_str());
					ui.loaded.clear();
				}
				if (answer != 0) ui.deleteArmed.clear();
			}
			// Save: Enter in the name field, or the button.
			const Rect nameRow = col.Row();
			const float saveW = ButtonWidth(T("Save"));
			const bool enter = NameField("name", Rect(nameRow.min.x, nameRow.min.y, nameRow.max.x - saveW - gap, nameRow.max.y), ui.name,
				(int)sizeof(ui.name), T("Type a name, press Enter to save"));
			const bool press = Button("save", Rect(nameRow.max.x - saveW, nameRow.Center().y - h * 0.5f, nameRow.max.x, nameRow.Center().y + h * 0.5f),
				T("Save"), ButtonKind::Primary, ui.name[0] != 0);
			if ((enter || press) && ui.name[0]) {
				ui.loaded = ui.name;
				c.act.Run("mirv_filmmaker weaponrecoil preset save \"%s\"", ui.name);
				ui.name[0] = 0;
			}
		}
	}

	// The gun's own kick: its style, then five values.
	if (Group(c, col, "config.camera.wr.weapon", T("Weapon"), true)) {
		static const char* const styleKeys[] = { "style3", "style1", "style2" };
		const char* styles[] = { T("Grounded"), T("Springy"), T("Snappy") };
		int style = 0;
		for (int i = 0; i < 3; ++i) if (r.style == styleKeys[i]) style = i;
		if (SegmentedRow("style", col, T("Style"), styles, 3, style)) c.act.Run("mirv_filmmaker weaponrecoil style %s quiet", styleKeys[style]);
		Tooltip(T("Grounded: a smooth pullback with roll that tightens over bursts. "
			"Springy: a heavier kick that rides up and settles back. "
			"Snappy: a sharper kick that throws the gun wider and rolls it more."));
		CmdValueRow(c, col, { "amount", TX("Amount"), 0.0f, 150.0f, 0, "%", true, nullptr }, r.amount, "mirv_filmmaker weaponrecoil amount");
		CmdValueRow(c, col, { "punch", TX("Punch"), 0.0f, 150.0f, 0, "%", true,
			TX("How far the gun kicks straight back per shot.") },
			r.punch, "mirv_filmmaker weaponrecoil punch");
		CmdValueRow(c, col, { "rot", TX("Rotation"), 0.0f, 150.0f, 0, "%", true, TX("Muzzle climb, sideways yaw, and roll around the barrel per shot.") },
			r.rotation, "mirv_filmmaker weaponrecoil rotation");
		CmdValueRow(c, col, { "snap", TX("Snappiness"), 25.0f, 400.0f, 0, "%", false,
			TX("How hard the spring yanks the gun back to rest. Higher is a sharper, faster kick.") },
			r.snap, "mirv_filmmaker weaponrecoil snap");
		CmdValueRow(c, col, { "recovery", TX("Recovery"), 25.0f, 400.0f, 0, "%", false,
			TX("How firmly the gun springs back. Lower overshoots and wobbles more before settling.") },
			r.recovery, "mirv_filmmaker weaponrecoil recovery");
	}

	// Shares of that kick the camera takes, not extra kick: raising one makes the weapon look steadier.
	if (Group(c, col, "config.camera.wr.shake", T("Camera Shake"), true)) {
		CmdValueRow(c, col, { "camrot", TX("Rotation"), 0.0f, 100.0f, 0, "%", false,
			TX("How much of the muzzle rise and sideways yaw the camera takes. MW sits around 15-30.") },
			r.camRot, "mirv_filmmaker weaponrecoil camerarot");
		CmdValueRow(c, col, { "campos", TX("Punch"), 0.0f, 100.0f, 0, "%", false,
			TX("How much of the backward kick moves the camera. Higher moves the view more and the weapon less; the kick does not get bigger.") },
			r.camPos, "mirv_filmmaker weaponrecoil camerapos");
		CmdValueRow(c, col, { "camroll", TX("Barrel Roll"), 0.0f, 100.0f, 0, "%", false,
			TX("How much of the roll around the barrel reaches the camera. Lower it first if the screen feels like it is tipping.") },
			r.camRoll, "mirv_filmmaker weaponrecoil cameraroll");
	}

	PivotGroup(c, col, "recoil", "config.camera.wr.pivot", r.pivot, true);
}

// ---------------------------------------------------------------------------------------------- weapon bob

void BobCard(PanelCtx& c, Column& col) {
	const auto& b = c.m.configCamera.bob;
	// WALK is the gait, LOOK is the aim.
	if (Group(c, col, "config.camera.wb.walk", T("Walk"), true)) {
		CmdValueRow(c, col, { "amount", TX("Amount"), 0.0f, 150.0f, 0, "%", true,
			TX("Scales everything in this card. CS2 adds a little motion of its own.") },
			b.amount, "mirv_filmmaker weaponbob amount");
		CmdValueRow(c, col, { "sway", TX("Sway"), 0.0f, 150.0f, 0, "%", true,
			TX("How far the gun travels: the side-to-side, up-down and in-out motion of the walk cycle.") },
			b.sway, "mirv_filmmaker weaponbob sway");
		CmdValueRow(c, col, { "tilt", TX("Tilt"), 0.0f, 150.0f, 0, "%", true,
			TX("How much the gun rocks and rolls as it moves. This is most of the character; raise it for a heavier, looser weapon.") },
			b.tilt, "mirv_filmmaker weaponbob tilt");
		CmdValueRow(c, col, { "rate", TX("Cadence"), 25.0f, 400.0f, 0, "%", false,
			TX("Speed of the walk cycle without changing how far the gun moves. Lower reads as a heavier weapon.") },
			b.rate, "mirv_filmmaker weaponbob rate");
		CmdValueRow(c, col, { "step", TX("Step Sync"), 0.0f, 100.0f, 0, "%", true,
			TX("Pulls the cycle onto real footsteps so the gun dips as each foot lands, instead of drifting against them.") },
			b.stepSync, "mirv_filmmaker weaponbob stepsync");
	}
	if (Group(c, col, "config.camera.wb.look", T("Look"), true)) {
		CmdValueRow(c, col, { "look", TX("Look Sway"), 0.0f, 150.0f, 0, "%", true,
			TX("The gun lags and turns behind the aim as the player looks around.") },
			b.lookSway, "mirv_filmmaker weaponbob looksway");
		CmdValueRow(c, col, { "inertia", TX("Inertia"), 0.0f, 150.0f, 0, "%", true,
			TX("A slower, heavier overshoot layered on the look sway. Raise it for a weapon that keeps swinging after a turn stops.") },
			b.inertia, "mirv_filmmaker weaponbob inertia");
		CmdValueRow(c, col, { "idle", TX("Idle Breath"), 0.0f, 150.0f, 0, "%", true,
			TX("Slow drift while standing still so the gun is never pinned in place.") },
			b.idle, "mirv_filmmaker weaponbob idle");
		CmdValueRow(c, col, { "cam", TX("Camera Share"), 0.0f, 100.0f, 0, "%", true,
			TX("How much of the weapon motion the camera also picks up. Keep this low: high values make the whole view move with the gun.") },
			b.cameraShare, "mirv_filmmaker weaponbob camera");
	}
	PivotGroup(c, col, "bob", "config.camera.wb.pivot", b.pivot, false);
}

// ---------------------------------------------------------------------------------------------- viewmodel

void ViewmodelCard(PanelCtx& c, Column& col) {
	const auto& v = c.m.configCamera.viewmodel;

	// The shot's own field of view (mirv_fov), independent of the choice below: it changes the
	// framing, not the weapon, and the game's own FOV returns when it is put back to its default.
	{
		float out = 0.0f;
		const SliderDef d = { "camfov", TX("Field of view"), 5.0f, 170.0f, 0, kDegree, false,
			TX("Field of view of the whole shot. 90 is the game\xE2\x80\x99s default; "
			"below ~40 reads as a long lens, above ~120 as a fisheye.") };
		if (ValueRow(col, d, v.camFovOn ? v.camFov : 90.0f, out)) c.act.Run("mirv_fov %.0f", (double)out);
	}

	// CS2's own first-person legs. Every player, per-player or shared; third person keeps them.
	ToggleRow(c, col, "legs", TX("First-person legs"), v.fpLegs,
		v.fpLegs ? "mirv_filmmaker legs off" : "mirv_filmmaker legs on");

	// Per-player against shared is one choice between two states: `mirv_viewmodel enabled 1` replaces
	// every player's viewmodel with the shared one below, 0 hands it back.
	if (Group(c, col, "config.camera.vm.viewmodel", T("Viewmodel"), true)) {
		const char* modes[] = { T("Per-player"), T("Shared") };
		int mode = v.perPlayer ? 0 : 1;
		if (SegmentedRow("mode", col, T("Viewmodel"), modes, 2, mode)) c.act.Run("mirv_viewmodel enabled %d", mode == 1 ? 1 : 0);
		Tooltip(T("Per-player: each player's weapon as the demo recorded it. "
			"Shared: one setup for every player, set below."));

		// Dimmed rather than hidden: the values stay readable, and it is obvious why they do nothing.
		const bool shared = !v.perPlayer;
		float out = 0.0f;
		if (ValueRow(col, { "wfov", TX("Weapon FOV"), 5.0f, 140.0f, 0, kDegree, false,
			TX("Field of view of the weapon only. Lower makes it look larger; 68 is CS2\xE2\x80\x99s default and its maximum.") }, v.fov, out, shared))
			c.act.Run("mirv_viewmodel set * * * %.0f *", (double)out);
		if (ValueRow(col, { "ox", TX("Offset X"), -25.0f, 25.0f, 2, "", false,
			TX("Forward and back along the weapon\xE2\x80\x99s own axis. Negative pulls it toward the camera. CS2\xE2\x80\x99s own limit is 2.5.") }, v.x, out, shared))
			c.act.Run("mirv_viewmodel set %.2f * * * *", (double)out);
		if (ValueRow(col, { "oy", TX("Offset Y"), -25.0f, 25.0f, 2, "", false,
			TX("Side to side. Negative moves the weapon toward the centre of the screen. CS2\xE2\x80\x99s own limit is 2.") }, v.y, out, shared))
			c.act.Run("mirv_viewmodel set * %.2f * * *", (double)out);
		if (ValueRow(col, { "oz", TX("Offset Z"), -25.0f, 25.0f, 2, "", false,
			TX("Up and down. Negative drops the weapon lower in frame. CS2\xE2\x80\x99s own limit is 2.") }, v.z, out, shared))
			c.act.Run("mirv_viewmodel set * * %.2f * *", (double)out);
		ToggleRow(c, col, "left", TX("Left-handed"), v.leftHanded, v.leftHanded ? "mirv_viewmodel set * * * * 0" : "mirv_viewmodel set * * * * 1",
			TX("Mirrors the weapon to the other hand. Shared viewmodel only."), shared);
		ToggleRow(c, col, "ogvm", TX("OG viewmodel"), v.ogViewmodel,
			v.ogViewmodel ? "mirv_filmmaker cosmetics og_viewmodel 0" : "mirv_filmmaker cosmetics og_viewmodel 1",
			TX("Hides the left arm when holding a Bowie knife, like the classic viewmodel."), true);
	}
}

} // namespace CfgCam
} // namespace Ui
} // namespace Filmmaker
