// Config › Ragdolls stand-ins: ten players on de_mirage (two with their own death clip), a death clip
// library of a few dozen clips over the four sources, and the five cards at the engine's defaults. The
// library is only handed to the picker once `mirv_filmmaker deathanim catalog` asks for it, as the game
// does. The simulator applies every console line the Ragdolls section queues (`deathanim`, `nervous`,
// `ragdollweapon`, `ragdollphys`, `methodacting`, `effects keep|reset ragdolls`) the way the feature
// modules answer them (Movie/DeathAnimations.cpp, NervousSystem.cpp, RagdollWeapon.cpp,
// RagdollPhysics.cpp, MethodActing.cpp), so a control in the browser changes what it shows the way the
// game would.

#include "Standins.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using M = RagdollsModel;

std::vector<std::string> Words(const std::string& line) {
	std::vector<std::string> out;
	std::string cur;
	for (char ch : line) {
		if (ch == ' ') {
			if (!cur.empty()) out.push_back(cur);
			cur.clear();
		} else {
			cur += ch;
		}
	}
	if (!cur.empty()) out.push_back(cur);
	return out;
}

std::string W(const std::vector<std::string>& t, size_t i) { return i < t.size() ? t[i] : std::string(); }
float F(const std::vector<std::string>& t, size_t i, float def) { return i < t.size() ? (float)std::atof(t[i].c_str()) : def; }

// on | off | 1 | 0 | toggle (or nothing): the feature modules' onOff.
void OnOff(bool& flag, const std::string& v) {
	if (v == "on" || v == "1") flag = true;
	else if (v == "off" || v == "0") flag = false;
	else flag = !flag;
}

// The library the picker browses: the four sources' clips, tagged as DeathAnimations.cpp tags them.
std::shared_ptr<const std::vector<M::Clip>> Library() {
	struct Row { const char* name; const char* source; const char* stance; const char* area; const char* side; const char* weapon; int frames; };
	static const Row rows[] = {
		{ "mw_head_front_snap", "MW2019", "standing", "head", "front", "any", 34 },
		{ "mw_head_back_drop", "MW2019", "standing", "head", "back", "any", 41 },
		{ "mw_head_left_spin", "MW2019", "standing", "head", "left", "any", 47 },
		{ "mw_neck_clutch_kneel", "MW2019", "standing", "neck", "front", "any", 88 },
		{ "mw_torso_front_stagger", "MW2019", "standing", "torso", "front", "any", 72 },
		{ "mw_torso_back_fall_forward", "MW2019", "standing", "torso", "back", "any", 58 },
		{ "mw_torso_front_shotgun_blown_back", "MW2019", "standing", "torso", "front", "shotgun", 44 },
		{ "mw_torso_front_heavy_knockdown", "MW2019", "standing", "torso", "front", "heavy", 51 },
		{ "mw_leftarm_spin_fall", "MW2019", "standing", "leftarm", "any", "any", 63 },
		{ "mw_rightarm_twist_drop", "MW2019", "standing", "rightarm", "any", "any", 60 },
		{ "mw_leftleg_buckle", "MW2019", "standing", "leftleg", "any", "any", 66 },
		{ "mw_rightleg_buckle_roll", "MW2019", "standing", "rightleg", "any", "any", 79 },
		{ "mw_crouch_torso_slump", "MW2019", "crouched", "torso", "any", "any", 49 },
		{ "mw_crouch_head_tip_over", "MW2019", "crouched", "head", "any", "any", 37 },
		{ "mw_run_torso_tumble", "MW2019", "running", "torso", "front", "any", 54 },
		{ "mw_run_back_faceplant", "MW2019", "running", "torso", "back", "any", 46 },
		{ "mw_explosion_launch_up", "MW2019", "standing", "explosion", "any", "any", 70 },
		{ "mw_fire_flail", "MW2019", "standing", "fire", "any", "any", 120 },
		{ "mw_melee_stab_fold", "MW2019", "standing", "melee", "any", "any", 57 },
		{ "waw_head_front_drop", "Classic CoD", "standing", "head", "front", "any", 31 },
		{ "bo1_torso_front_twist", "Classic CoD", "standing", "torso", "front", "any", 52 },
		{ "bo2_torso_back_slide", "Classic CoD", "standing", "torso", "back", "any", 48 },
		{ "mw3_neck_grab_collapse", "Classic CoD", "standing", "neck", "any", "any", 75 },
		{ "waw_leftleg_kneel_fall", "Classic CoD", "standing", "leftleg", "any", "any", 62 },
		{ "bo1_rightarm_spin", "Classic CoD", "standing", "rightarm", "right", "any", 45 },
		{ "bo2_crouch_torso_roll", "Classic CoD", "crouched", "torso", "any", "any", 43 },
		{ "mw3_run_stumble_long", "Classic CoD", "running", "torso", "front", "any", 68 },
		{ "waw_explosion_flip", "Classic CoD", "standing", "explosion", "any", "any", 59 },
		{ "bo1_shotgun_lift_off", "Classic CoD", "standing", "torso", "front", "shotgun", 39 },
		{ "gmod_generic_crumple", "Extra", "standing", "generic", "any", "any", 40 },
		{ "gmod_generic_slow_kneel", "Extra", "standing", "generic", "any", "any", 96 },
		{ "gmod_manual_dramatic_spin", "Extra", "standing", "manual", "any", "any", 110 },
		{ "gmod_head_whip_back", "Extra", "standing", "head", "front", "any", 29 },
		{ "gmod_leftarm_clutch", "Extra", "standing", "leftarm", "left", "any", 81 },
		{ "gmod_rightleg_hop_fall", "Extra", "running", "rightleg", "any", "any", 64 },
		{ "alyx_combine_torso_front", "HL: Alyx", "standing", "torso", "front", "any", 55 },
		{ "alyx_combine_head_back", "HL: Alyx", "standing", "head", "back", "any", 42 },
		{ "alyx_combine_crouch_slump", "HL: Alyx", "crouched", "torso", "any", "any", 61 },
		{ "alyx_combine_explosion", "HL: Alyx", "standing", "explosion", "any", "any", 66 },
		{ "alyx_combine_heavy_knockback", "HL: Alyx", "standing", "torso", "front", "heavy", 50 },
		{ "alyx_combine_leftleg_drop", "HL: Alyx", "standing", "leftleg", "any", "any", 58 },
	};
	auto lib = std::make_shared<std::vector<M::Clip>>();
	for (const Row& r : rows) {
		M::Clip c;
		c.name = r.name;
		c.source = r.source;
		c.stance = r.stance;
		c.area = r.area;
		c.side = r.side;
		c.weapon = r.weapon;
		c.frames = r.frames;
		lib->push_back(std::move(c));
	}
	return lib;
}

const std::shared_ptr<const std::vector<M::Clip>>& TheLibrary() {
	static const std::shared_ptr<const std::vector<M::Clip>> lib = Library();
	return lib;
}

bool HasClip(const std::string& name) {
	for (const M::Clip& c : *TheLibrary())
		if (c.name == name) return true;
	return false;
}

int Count(const char* source) {
	int n = 0;
	for (const M::Clip& c : *TheLibrary()) n += c.source == source ? 1 : 0;
	return n;
}

// The library is read the first time something needs it (enabling, the catalog, a per-player clip).
void LoadLibrary(M& r) {
	r.daLoaded = true;
	static const char* const sources[M::kSources] = { "MW2019", "Classic CoD", "Extra", "HL: Alyx" };
	for (int i = 0; i < 3; ++i) r.daClips[i] = Count(sources[i]);
}

void CountAssigned(M& r) {
	r.daAssigned = 0;
	for (const M::Player& p : r.players) r.daAssigned += p.clip.empty() ? 0 : 1;
}

void ResetDeathAnims(M& r) {
	const M def;
	r.daOn = false;
	r.daSource = 0;
	r.daBlendIn = def.daBlendIn;
	r.daStrength = def.daStrength;
	r.daImpact = def.daImpact;
	r.daBlendOut = def.daBlendOut;
	r.daWalls = def.daWalls;
	r.daSolid = def.daSolid;
	r.daActive = 0;
}

void ResetNervous(M& r) {
	const M def;
	r.nsOn = false;
	r.nsStrength = def.nsStrength;
	r.nsDuration = def.nsDuration;
	r.nsBlendIn = def.nsBlendIn;
	r.nsBlendOut = def.nsBlendOut;
	r.nsReach = r.nsBreath = r.nsWrithe = r.nsTwitch = r.nsRollOver = true;
	r.nsActive = 0;
}

void ResetWeapon(M& r) {
	const M def;
	r.weaponKeep = r.weaponFire = false;
	r.weaponHoldMs = def.weaponHoldMs;
	r.weaponChance = def.weaponChance;
	r.weaponFireMs = def.weaponFireMs;
}

void ResetPhysics(M& r) {
	const M def;
	r.gravity = def.gravity;
	r.friction = def.friction;
	r.limit = def.limit;
	r.minAge = def.minAge;
	r.collide = def.collide;
}

void ResetActing(M& r) {
	const M def;
	r.actingOn = false;
	r.actingBlink = r.actingGaze = r.actingDeathEyes = true;
	r.actingSquint = def.actingSquint;
}

bool DeathAnim(M& r, const std::vector<std::string>& t) {
	const std::string sub = W(t, 2).empty() ? "status" : W(t, 2);
	if (sub == "on" || sub == "off" || sub == "toggle") {
		r.daOn = sub == "toggle" ? !r.daOn : sub == "on";
		if (r.daOn) LoadLibrary(r);
		return true;
	}
	if (sub == "source") {
		static const char* const keys[M::kSources] = { "mw2019", "classic", "extra", "alyx" };
		for (int i = 0; i < M::kSources; ++i)
			if (W(t, 3) == keys[i] || W(t, 3) == std::to_string(i)) r.daSource = i;
		return true;
	}
	if (sub == "blendin") { r.daBlendIn = std::clamp(F(t, 3, r.daBlendIn), 0.0f, 1.0f); return true; }
	if (sub == "strength") { r.daStrength = std::clamp(F(t, 3, r.daStrength), 10.0f, 100.0f); return true; }
	if (sub == "impact") { r.daImpact = std::clamp(F(t, 3, r.daImpact), 0.0f, 300.0f); return true; }
	if (sub == "blendout") { r.daBlendOut = std::clamp(F(t, 3, r.daBlendOut), 0.0f, 1.0f); return true; }
	if (sub == "walls") { OnOff(r.daWalls, W(t, 3)); return true; }
	if (sub == "solid") { OnOff(r.daSolid, W(t, 3)); return true; }
	if (sub == "reset") { ResetDeathAnims(r); return true; }
	if (sub == "catalog") {
		LoadLibrary(r);
		r.catalog = TheLibrary();
		r.daClips[3] = Count("HL: Alyx");
		r.catalogLoaded = true;
		++r.catalogRev;
		return true;
	}
	if (sub == "player") {
		// deathanim player <key> <clip|auto>
		if (t.size() >= 5) {
			LoadLibrary(r);
			const std::string clip = t[4];
			if (clip != "auto" && !HasClip(clip)) return true;   // "no clip named ..."
			for (M::Player& p : r.players)
				if (p.key == t[3]) p.clip = clip == "auto" ? std::string() : clip;
			CountAssigned(r);
		}
		return true;
	}
	if (sub == "view" || sub == "status" || sub == "clip" || sub == "list") return true;
	return false;
}

bool Nervous(M& r, const std::vector<std::string>& t) {
	const std::string sub = W(t, 2).empty() ? "status" : W(t, 2);
	if (sub == "on" || sub == "off" || sub == "toggle") { r.nsOn = sub == "toggle" ? !r.nsOn : sub == "on"; return true; }
	if (sub == "strength") { r.nsStrength = std::clamp(F(t, 3, r.nsStrength), 10.0f, 200.0f); return true; }
	if (sub == "duration") { r.nsDuration = std::clamp(F(t, 3, r.nsDuration), 2.0f, 20.0f); return true; }
	if (sub == "blendin") { r.nsBlendIn = std::clamp(F(t, 3, r.nsBlendIn), 0.0f, 2.0f); return true; }
	if (sub == "blendout") { r.nsBlendOut = std::clamp(F(t, 3, r.nsBlendOut), 0.0f, 4.0f); return true; }
	if (sub == "reach") { OnOff(r.nsReach, W(t, 3)); return true; }
	if (sub == "breath") { OnOff(r.nsBreath, W(t, 3)); return true; }
	if (sub == "writhe") { OnOff(r.nsWrithe, W(t, 3)); return true; }
	if (sub == "twitch") { OnOff(r.nsTwitch, W(t, 3)); return true; }
	if (sub == "rollover") { OnOff(r.nsRollOver, W(t, 3)); return true; }
	if (sub == "reset") { ResetNervous(r); return true; }
	return sub == "status";
}

bool Weapon(M& r, const std::vector<std::string>& t) {
	const std::string sub = W(t, 2).empty() ? "state" : W(t, 2);
	if (sub == "keep") {
		bool keep = r.weaponKeep;
		OnOff(keep, W(t, 3));
		r.weaponKeep = keep;
		if (!keep) r.weaponFire = false;   // releasing the hold disarms the firing
		return true;
	}
	if (sub == "fire") {
		bool fire = r.weaponFire;
		OnOff(fire, W(t, 3));
		if (fire) r.weaponKeep = true;     // firing needs the hold
		r.weaponFire = fire;
		return true;
	}
	if (sub == "holdms") { r.weaponHoldMs = std::clamp(F(t, 3, r.weaponHoldMs), 1.0f, 10000.0f); return true; }
	if (sub == "chance") { r.weaponChance = std::clamp(F(t, 3, r.weaponChance), 0.0f, 100.0f); return true; }
	if (sub == "firems") { r.weaponFireMs = std::clamp(F(t, 3, r.weaponFireMs), 1.0f, 5000.0f); return true; }
	if (sub == "reset") { ResetWeapon(r); return true; }
	return sub == "state";
}

bool Physics(M& r, const std::vector<std::string>& t) {
	const std::string sub = W(t, 2);
	if (sub == "reset") { ResetPhysics(r); return true; }
	if (sub == "cleanup") return true;
	if (sub == "gravity") { r.gravity = std::clamp(F(t, 3, r.gravity), -2.0f, 4.0f); return true; }
	if (sub == "friction") { r.friction = std::clamp(F(t, 3, r.friction), 0.0f, 4.0f); return true; }
	if (sub == "limit") { r.limit = std::clamp(F(t, 3, r.limit), -1.0f, 64.0f); return true; }
	if (sub == "minage") { r.minAge = std::clamp(F(t, 3, r.minAge), 0.0f, 300.0f); return true; }
	if (sub == "collide") { r.collide = F(t, 3, r.collide ? 1.0f : 0.0f) >= 0.5f; return true; }
	return false;
}

bool Acting(M& r, const std::vector<std::string>& t) {
	const std::string sub = W(t, 2);
	if (sub == "on" || sub == "off" || sub == "toggle") { r.actingOn = sub == "toggle" ? !r.actingOn : sub == "on"; return true; }
	if (sub == "blink") { OnOff(r.actingBlink, W(t, 3)); return true; }
	if (sub == "gaze") { OnOff(r.actingGaze, W(t, 3)); return true; }
	if (sub == "deatheyes") { OnOff(r.actingDeathEyes, W(t, 3)); return true; }
	if (sub == "squint") { r.actingSquint = std::clamp(F(t, 3, r.actingSquint / 100.0f), 0.0f, 1.0f) * 100.0f; return true; }
	if (sub == "reset") { ResetActing(r); return true; }
	return sub == "status";
}

} // namespace

void InitRagdolls(Model& m) {
	M& r = m.ragdolls;
	r = M();
	// The library has been read for the counts the card shows; the picker still asks for the catalog.
	LoadLibrary(r);
	r.daOn = true;
	r.daSolid = true;
	r.daActive = 1;
	r.nsOn = true;
	r.weaponKeep = true;
	r.weaponChance = 60.0f;
	r.actingOn = true;
	r.keepRagdolls = true;

	struct P { const char* key; const char* name; int team; const char* clip; };
	static const P players[] = {
		{ "76561198012345601", "ropz", 2, "" },
		{ "76561198012345602", "broky", 2, "mw_head_back_drop" },
		{ "76561198012345603", "rain", 2, "" },
		{ "76561198012345604", "frozen", 2, "" },
		{ "76561198012345605", "karrigan", 2, "" },
		{ "76561198012345606", "ZywOo", 3, "" },
		{ "76561198012345607", "apEX", 3, "" },
		{ "76561198012345608", "flameZ", 3, "gmod_manual_dramatic_spin" },
		{ "76561198012345609", "Spinx", 3, "" },
		{ "76561198012345610", "mezii", 3, "" },
	};
	for (const P& p : players) {
		M::Player pl;
		pl.key = p.key;
		pl.name = p.name;
		pl.team = p.team;
		pl.clip = p.clip;
		pl.model = p.team == 2 ? "agents/models/tm_phoenix/tm_phoenix.vmdl" : "agents/models/ctm_sas/ctm_sas.vmdl";
		r.players.push_back(std::move(pl));
	}
	CountAssigned(r);
}

bool SimulateRagdolls(Model& m, const std::string& line) {
	const std::vector<std::string> t = Words(line);
	if (t.size() < 2) return false;
	M& r = m.ragdolls;
	if (t[0] == "mirv_filmmaker") {
		if (t[1] == "deathanim") return DeathAnim(r, t);
		if (t[1] == "nervous") return Nervous(r, t);
		if (t[1] == "ragdollweapon") return Weapon(r, t);
		if (t[1] == "ragdollphys") return Physics(r, t);
		if (t[1] == "methodacting") return Acting(r, t);
		if (t[1] == "effects" && W(t, 3) == "ragdolls") {
			if (W(t, 2) == "keep") { r.keepRagdolls = W(t, 4) != "off"; return true; }
			if (W(t, 2) == "reset") {
				ResetDeathAnims(r);
				ResetNervous(r);
				ResetWeapon(r);
				ResetPhysics(r);
				ResetActing(r);
				return true;
			}
		}
	}
	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
