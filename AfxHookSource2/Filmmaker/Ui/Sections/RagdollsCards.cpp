// Config › Ragdolls: the five card bodies and their summaries. Ported from
// Panorama/ConfigHudRagdollsTabJs.h: DEATH ANIMATIONS, NERVOUS SYSTEM, DEATH WEAPON, PHYSICS and METHOD
// ACTING, with the same rows, ranges, tooltips and console lines. The cards' master switches and Resets
// sit in the section's head and list (RagdollsSection.cpp); the per-player picker the death animations
// card opens is RagdollsPicker.cpp.

#include "RagdollsUi.h"

#include <cmath>

namespace Filmmaker {
namespace Ui {
namespace Rag {

namespace {

using CfgCam::CmdValueRow;
using CfgCam::ToggleRow;

// The note under a card's rows. An empty one keeps half a row, so a note that comes and goes moves
// little under the pointer (the cards end with it).
void Note(Column& col, const std::string& text) {
	if (text.empty()) col.Gap(Metric::RowH * 0.5f);
	else NoteRow(col, text.c_str());
}

const char* SourceName(int source) {
	switch (source) {
	case 1: return T("Classic CoD");
	case 2: return T("Extra");
	case 3: return T("HL: Alyx");
	default: return "MW2019";
	}
}

int ClipsOfSource(const M& m) {
	const int src = std::clamp(m.daSource, 0, M::kSources - 1);
	return m.daClips[src];
}

// A JS number as Panorama printed it: whole numbers bare, others as they are.
const char* JsNum(float v) {
	if (std::fabs(v - std::round(v)) < 1e-4f) return Fmt("%d", (int)std::lround(v));
	return Fmt("%g", (double)v);
}

} // namespace

// -------------------------------------------------------------------------------------------- summaries

std::string DeathAnimSummary(const M& m) {
	if (!m.daOn) return T("Off");
	std::string s = SourceName(m.daSource);
	const int n = ClipsOfSource(m);
	if (n > 0) s += std::string(kDot) + TN(n, "{0} clip", "{0} clips");
	return s;
}

std::string NervousSummary(const M& m) {
	if (!m.daOn) return m.nsOn ? T("Armed \xC2\xB7 needs Death animations") : T("Off \xC2\xB7 needs Death animations");
	if (!m.nsOn) return T("Off");
	std::string s;
	auto add = [&](bool on, const char* word) {
		if (!on) return;
		if (!s.empty()) s += kDot;
		s += T(word);
	};
	add(m.nsReach, TX("reach"));
	add(m.nsBreath, TX("breathing"));
	add(m.nsWrithe, TX("writhing"));
	add(m.nsTwitch, TX("twitches"));
	add(m.nsRollOver, TX("roll over"));
	return s.empty() ? std::string(T("On \xC2\xB7 no reactions picked")) : s;
}

std::string DeathWeaponSummary(const M& m) {
	if (m.weaponKeep) return m.weaponFire ? TF("Held \xC2\xB7 {0}% firing", JsNum(m.weaponChance)) : T("Held");
	return m.weaponFire ? T("Firing armed \xC2\xB7 enable hold") : T("Off");
}

std::string PhysicsSummary(const M& m) {
	std::string s = TF("Gravity {0}", Fmt("%.2f", (double)m.gravity));
	s += std::string(kDot) + TN((int)std::lround(m.limit), "{0} body", "{0} bodies");
	if (m.collide) s += std::string(kDot) + T("collide");
	return s;
}

std::string ActingSummary(const M& m) { return m.actingOn ? T("Natural eye reactions") : T("Off"); }

std::string DeathAnimInfo(const M& m) {
	if (!m.daOn) return std::string();
	if (!m.daLoaded) return T("Loading clips...");
	const int n = ClipsOfSource(m);
	if (n <= 0) return TF("No clips for this source: {0}", m.daStatus.empty() ? "?" : m.daStatus.c_str());
	std::string s = TN(n, "{0} clip. Hit location and direction pick the clip.", "{0} clips. Hit location and direction pick the clip.");
	if (m.daAssigned > 0) s += std::string(" ") + TN(m.daAssigned, "{0} player has their own.", "{0} players have their own.");
	if (m.daActive > 0) s += std::string(" ") + TF("Playing on {0}.", m.daActive);
	return s;
}

std::string NervousInfo(const M& m) {
	if (!m.daOn) return m.nsOn ? std::string(T("Armed: reactions start as soon as Death animations are switched on.")) : std::string();
	return (m.nsOn && m.nsActive > 0) ? std::string(TF("Reacting: {0}.", m.nsActive)) : std::string();
}

// -------------------------------------------------------------------------------------------- death animations

void DeathAnimCard(PanelCtx& c, Column& col, bool& openPicker) {
	const M& m = c.m.ragdolls;
	if (Group(c, col, "config.ragdolls.da.clips", T("Animations"), true, DeathAnimSummary(m).c_str())) {
		static const char* const keys[M::kSources] = { "mw2019", "classic", "extra", "alyx" };
		const char* labels[M::kSources] = { "MW2019", T("Classic CoD"), T("Extra"), T("HL: Alyx") };
		int src = std::clamp(m.daSource, 0, M::kSources - 1);
		if (RenderParts::ChoiceRow("source", col, T("Animations"), labels, M::kSources, src))
			c.act.Run("mirv_filmmaker deathanim source %s", keys[src]);
		Tooltip(T("MW2019: Modern Warfare 2019. Classic CoD: World at War, Black Ops 1 and 2, MW3. "
			"Extra: the GMod death pack. Applies to the next death."));

		col.Gap(6.0f);
		const Rect row = col.Row(Surf().controlH);
		if (Button("perplayer", row, T("Choose per-player animations"), ButtonKind::Plain)) openPicker = true;
		Tooltip(T("Pick a player and the clip their deaths always play, with a looping preview of each clip."));
		Note(col, DeathAnimInfo(m));
	}

	if (Group(c, col, "config.ragdolls.da.playback", T("Playback"), true)) {
		const bool on = m.daOn;
		CmdValueRow(c, col, { "blendin", TX("Blend in"), 0.0f, 1.0f, 2, " s", false,
			TX("How long the body takes to go from the pose the player died in into the animation. "
			"Short is a sharp reaction; long is a softer, slower start.") },
			m.daBlendIn, "mirv_filmmaker deathanim blendin", on);
		CmdValueRow(c, col, { "strength", TX("Animation strength"), 10.0f, 100.0f, 0, "%", false,
			TX("How firmly the body follows the animation. At 100% it follows closely, at 30% it sags, "
			"at 10% the animation only nudges it.") },
			m.daStrength, "mirv_filmmaker deathanim strength", on);
		CmdValueRow(c, col, { "impact", TX("Grenade blast"), 0.0f, 300.0f, 0, "%", false,
			TX("How hard a grenade throws the body; the animation plays while it flies. "
			"0 plays grenade deaths in place. Needs Solid body.") },
			m.daImpact, "mirv_filmmaker deathanim impact", on);
		CmdValueRow(c, col, { "blendout", TX("Blend out"), 0.0f, 1.0f, 2, " s", false,
			TX("How long the animation fades out when the body goes limp, so it does not snap loose. "
			"0 lets go at once.") },
			m.daBlendOut, "mirv_filmmaker deathanim blendout", on);
		ToggleRow(c, col, "walls", TX("React to walls"), m.daWalls, Flip("mirv_filmmaker deathanim walls", m.daWalls),
			TX("Limbs bend or go limp against walls and objects. If the chest, hips or head hit "
			"something, the whole body goes limp."), on);
		ToggleRow(c, col, "solid", TX("Solid body"), m.daSolid, Flip("mirv_filmmaker deathanim solid", m.daSolid),
			TX("Keeps knees, feet and arms out of floors and walls. Off, the body follows the animation "
			"exactly, even into the ground or through a wall."), on);
	}
}

// -------------------------------------------------------------------------------------------- nervous system

void NervousCard(PanelCtx& c, Column& col) {
	const M& m = c.m.ragdolls;
	if (!m.daOn) {
		if (NoticeBanner("needda", col, NoticeTone::Warn,
				m.nsOn ? T("Armed \xC2\xB7 needs Death animations") : T("Off \xC2\xB7 needs Death animations"),
				T("Armed: reactions start as soon as Death animations are switched on."),
				T("Death animations"), ButtonKind::Plain))
			c.act.Run("mirv_filmmaker deathanim on");
	}
	const bool on = m.nsOn;
	if (Group(c, col, "config.ragdolls.ns.reactions", T("Reactions"), true)) {
		ToggleRow(c, col, "reach", TX("Reach for the wound"), m.nsReach, Flip("mirv_filmmaker nervous reach", m.nsReach),
			TX("Hands go to where the shot landed: a leg is drawn up, a stomach hit curls up, an arm hit "
			"is clutched with the other hand."), on);
		ToggleRow(c, col, "breath", TX("Breathing"), m.nsBreath, Flip("mirv_filmmaker nervous breath", m.nsBreath),
			TX("The chest heaves, fast at first and slowing down, with one last breath at the end."), on);
		ToggleRow(c, col, "writhe", TX("Writhing"), m.nsWrithe, Flip("mirv_filmmaker nervous writhe", m.nsWrithe),
			TX("Arms, legs and head move in pain. Grenade and fire deaths thrash and kick their legs."), on);
		ToggleRow(c, col, "twitch", TX("Twitches"), m.nsTwitch, Flip("mirv_filmmaker nervous twitch", m.nsTwitch),
			TX("Short spasms of a hand, foot or the head, more of them as the body fades."), on);
		ToggleRow(c, col, "rollover", TX("Roll over"), m.nsRollOver, Flip("mirv_filmmaker nervous rollover", m.nsRollOver),
			TX("A body that lands face down tries to turn onto its back before reaching for the wound."), on);
	}
	if (Group(c, col, "config.ragdolls.ns.timing", T("Timing"), true)) {
		CmdValueRow(c, col, { "strength", TX("Reaction strength"), 10.0f, 200.0f, 0, "%", false,
			TX("How hard the body can move while it reacts. Low is a weak, fading struggle; high is a "
			"violent one.") },
			m.nsStrength, "mirv_filmmaker nervous strength", on);
		CmdValueRow(c, col, { "duration", TX("Reaction length"), 2.0f, 20.0f, 1, " s", false,
			TX("Roughly how long a body reacts before it goes still. Neck and blast deaths fade faster; "
			"leg and arm wounds last longer.") },
			m.nsDuration, "mirv_filmmaker nervous duration", on);
		CmdValueRow(c, col, { "blendin", TX("Reaction blend in"), 0.0f, 2.0f, 2, " s", false,
			TX("How gradually the reaction starts once the body is down. Longer is softer.") },
			m.nsBlendIn, "mirv_filmmaker nervous blendin", on);
		CmdValueRow(c, col, { "blendout", TX("Reaction blend out"), 0.0f, 4.0f, 2, " s", false,
			TX("How gradually the movement dies away before the body goes still. Hands slide off the "
			"wound and the breathing settles instead of stopping at once.") },
			m.nsBlendOut, "mirv_filmmaker nervous blendout", on);
		Note(col, NervousInfo(m));
	}
}

// -------------------------------------------------------------------------------------------- death weapon

void DeathWeaponCard(PanelCtx& c, Column& col) {
	const M& m = c.m.ragdolls;
	if (Group(c, col, "config.ragdolls.dw.weapon", T("Weapon"), true, DeathWeaponSummary(m).c_str())) {
		ToggleRow(c, col, "fire", TX("Involuntary firing"), m.weaponFire, Flip("mirv_filmmaker ragdollweapon fire", m.weaponFire),
			TX("Dying players squeeze off shots with recoil, muzzle flash, casings and tracers, but no "
			"real bullets. Also turns on the weapon hold."));
		CmdValueRow(c, col, { "holdms", TX("Hold duration"), 1.0f, 10000.0f, 0, " ms", false,
			TX("How long the gun stays in the hand before it drops. Applies to new deaths.") },
			m.weaponHoldMs, "mirv_filmmaker ragdollweapon holdms", m.weaponKeep);
		// The two firing rows only mean something while Involuntary firing is on.
		CmdValueRow(c, col, { "chance", TX("Firing chance"), 0.0f, 100.0f, 0, "%", false,
			TX("100% fires on every death. Going back in the demo repeats the same picks.") },
			m.weaponChance, "mirv_filmmaker ragdollweapon chance", m.weaponFire);
		CmdValueRow(c, col, { "firems", TX("Firing duration"), 1.0f, 5000.0f, 0, " ms", false,
			TX("Fires at the gun's own rate until it drops. Snipers and very short times fire once.") },
			m.weaponFireMs, "mirv_filmmaker ragdollweapon firems", m.weaponFire);
		Note(col, m.weaponPhysicsWaiting > 0 ? std::string(TF("{0} weapon(s) can't drop yet.", m.weaponPhysicsWaiting))
			: std::string());
	}
}

// -------------------------------------------------------------------------------------------- physics

void PhysicsCard(PanelCtx& c, Column& col) {
	const M& m = c.m.ragdolls;
	if (Group(c, col, "config.ragdolls.rp.world", T("World"), true)) {
		CmdValueRow(c, col, { "gravity", TX("Gravity"), -2.0f, 4.0f, 2, "x", false,
			TX("1.00 is normal. Below 1 floats bodies for slow-motion shots; above 1 drops them "
			"hard. Negative lifts them upward."), true },
			m.gravity, "mirv_filmmaker ragdollphys gravity");
		CmdValueRow(c, col, { "friction", TX("Friction"), 0.0f, 4.0f, 2, "x", false,
			TX("CS2 default is 0.60. Lower slides bodies along the ground; higher makes them stick "
			"where they land.") },
			m.friction, "mirv_filmmaker ragdollphys friction");
	}
	if (Group(c, col, "config.ragdolls.rp.bodies", T("Bodies"), true)) {
		CmdValueRow(c, col, { "limit", TX("Max bodies"), 1.0f, 64.0f, 0, "", false,
			TX("How many corpses stay in the world at once. CS2 default is 20; raise it so bodies "
			"from earlier in a round are still there for a wide shot.") },
			m.limit, "mirv_filmmaker ragdollphys limit");
		CmdValueRow(c, col, { "minage", TX("Keep for"), 0.0f, 300.0f, 0, "s", false,
			TX("Seconds a body stays before the game may remove it. CS2 default is 10.") },
			m.minAge, "mirv_filmmaker ragdollphys minage");
		ToggleRow(c, col, "collide", TX("Bodies collide"), m.collide, m.collide ? "mirv_filmmaker ragdollphys collide 0" : "mirv_filmmaker ragdollphys collide 1",
			TX("Bodies pile up instead of sinking through each other. Off is the CS2 default."));
		// The one action stays in the body, at the right.
		const Rect row = col.Row(Surf().controlH);
		const float w = ButtonWidth(T("Clear bodies"));
		if (Button("cleanup", Rect(row.max.x - w, row.min.y, row.max.x, row.max.y), T("Clear bodies"), ButtonKind::Plain))
			c.act.Run("mirv_filmmaker ragdollphys cleanup");
	}
}

// -------------------------------------------------------------------------------------------- method acting

void ActingCard(PanelCtx& c, Column& col) {
	const M& m = c.m.ragdolls;
	if (Group(c, col, "config.ragdolls.ma.eyes", T("General"), true, ActingSummary(m).c_str())) {
		const bool on = m.actingOn;
		ToggleRow(c, col, "blink", TX("Blink naturally"), m.actingBlink, Flip("mirv_filmmaker methodacting blink", m.actingBlink),
			TX("Irregular blinks with occasional double blinks. Timing is automatic."), on);
		const bool squint = m.actingSquint > 0.0f;
		ToggleRow(c, col, "squint", TX("Combat squint"), squint, squint ? "mirv_filmmaker methodacting squint 0" : "mirv_filmmaker methodacting squint 0.5",
			TX("Squint while firing, when hit, near incoming shots, and while blinded by a flashbang."), on);
		ToggleRow(c, col, "gaze", TX("Look around"), m.actingGaze, Flip("mirv_filmmaker methodacting gaze", m.actingGaze),
			TX("Held left and right glances, occasional head turns, and brief looks toward nearby players."), on);
		ToggleRow(c, col, "deatheyes", TX("Relax eyes on death"), m.actingDeathEyes, Flip("mirv_filmmaker methodacting deatheyes", m.actingDeathEyes),
			TX("Eyes roll upward and slightly aside, then rest under partly open lids."), on);
	}
}

} // namespace Rag
} // namespace Ui
} // namespace Filmmaker
