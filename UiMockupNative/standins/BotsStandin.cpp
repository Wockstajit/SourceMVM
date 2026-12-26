// Config › Bots stand-ins: a private match on de_mirage with three recorded takes (one with a gun swap
// and an animation cue), a handful of agents, and the actor animation catalog the picker browses once
// `mirv_filmmaker takes anim catalog` has asked for it. The simulator applies every console line the
// Bots section queues (`mirv_filmmaker takes ...`, `mirv_filmmaker props solidnew|solidall`,
// `mvm_test menu off`) the way Takes.cpp answers them, so a control in the browser changes what it shows
// the way the game would.

#include "Standins.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using M = BotsModel;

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
bool On(const std::string& s) { return s != "off" && s != "0" && s != "false"; }

void Catalog(M& b) {
	struct Row { const char* id; const char* name; int cat; float dur; bool loop; int weapon; float speed; };
	static const Row rows[] = {
		{ "hla_run_forward", "Metrocop: Run forward", M::Locomotion, 0.80f, true, 0, 180.0f },
		{ "hla_mc_walk_forward", "Metrocop: Walk forward", M::Locomotion, 1.10f, true, 0, 69.6f },
		{ "hla_grunt_jog_rifle", "Grunt: Jog with rifle", M::Locomotion, 0.93f, true, 1, 139.2f },
		{ "hla_hea_jog", "Heavy: Jog", M::Locomotion, 1.20f, true, 1, 105.0f },
		{ "hla_crouch_walk_forward", "Metrocop: Crouch walk forward", M::Crouch, 1.30f, true, 0, 76.0f },
		{ "hla_grunt_crouch_idle_rifle", "Grunt: Crouch idle (rifle)", M::Crouch, 3.20f, true, 1, 0.0f },
		{ "hla_sup_crouch_aim", "Suppressor: Crouch and aim", M::Crouch, 1.70f, false, 1, 0.0f },
		{ "hla_grunt_shoot_rifle", "Grunt: Shoot rifle", M::Weapon, 0.67f, true, 1, 0.0f },
		{ "hla_grunt_reload_rifle", "Grunt: Reload rifle", M::Weapon, 2.40f, false, 1, 0.0f },
		{ "hla_mc_shoot_pistol", "Metrocop: Shoot pistol", M::Weapon, 0.50f, true, 2, 0.0f },
		{ "hla_grunt_throw_grenade", "Grunt: Throw grenade", M::Weapon, 1.47f, false, 3, 0.0f },
		{ "hla_hea_suppress_fire", "Heavy: Suppressing fire", M::Weapon, 2.00f, true, 1, 0.0f },
		{ "hla_grunt_signal_advance", "Grunt: Signal advance", M::Gestures, 1.60f, false, 1, 0.0f },
		{ "hla_grunt_signal_halt", "Grunt: Signal halt", M::Gestures, 1.33f, false, 1, 0.0f },
		{ "hla_mc_point", "Metrocop: Point", M::Gestures, 1.80f, false, 0, 0.0f },
		{ "hla_mc_shove", "Metrocop: Shove", M::Gestures, 1.10f, false, 0, 0.0f },
		{ "hla_grunt_idle_rifle", "Grunt: Idle (rifle)", M::Idle, 4.00f, true, 1, 0.0f },
		{ "hla_mc_idle_baton", "Metrocop: Idle with baton", M::Idle, 5.33f, true, 0, 0.0f },
		{ "hla_sup_idle_alert", "Suppressor: Idle, alert", M::Idle, 3.60f, true, 1, 0.0f },
		{ "hla_hea_idle", "Heavy: Idle", M::Idle, 4.80f, true, 1, 0.0f },
		{ "hla_grunt_explosion_wince", "Grunt: Explosion wince", M::Reactions, 1.27f, false, 1, 0.0f },
		{ "hla_grunt_flinch_left", "Grunt: Flinch left", M::Reactions, 0.60f, false, 1, 0.0f },
		{ "hla_mc_stagger_back", "Metrocop: Stagger back", M::Reactions, 1.53f, false, 0, 42.0f },
		{ "hla_sup_hit_chest", "Suppressor: Hit in the chest", M::Reactions, 0.90f, false, 1, 0.0f },
		{ "hla_grunt_peek_corner", "Grunt: Peek around a corner", M::Cinematic, 3.40f, false, 1, 0.0f },
		{ "hla_mc_lean_wall", "Metrocop: Lean on the wall", M::Cinematic, 6.20f, true, 0, 0.0f },
		{ "hla_grunt_vault_low", "Grunt: Vault a low wall", M::Cinematic, 1.90f, false, 1, 96.0f },
		{ "hla_hea_breach", "Heavy: Breach a door", M::Cinematic, 2.70f, false, 1, 0.0f },
	};
	b.clips.clear();
	for (const Row& r : rows) {
		M::Clip c;
		c.id = r.id;
		c.name = r.name;
		c.category = r.cat;
		c.duration = r.dur;
		c.loopable = r.loop;
		c.rootMotion = r.speed > 0.0f;
		c.weaponClass = r.weapon;
		c.rootSpeed = r.speed;
		b.clips.push_back(c);
	}
	b.catalogLoaded = true;
}

M::Take MakeTake(const char* name, int team, float seconds, std::vector<std::string> weapons) {
	M::Take t;
	t.name = name;
	t.team = team;
	t.seconds = seconds;
	t.weapons = std::move(weapons);
	return t;
}

float SceneLength(const M& b) {
	float len = 0.0f;
	for (const M::Take& t : b.takes)
		if (t.enabled) len = std::max(len, t.delay + t.seconds);
	return len;
}

// "3" -> take index 2, or -1.
int TakeIndex(const M& b, const std::string& word) {
	const int n = std::atoi(word.c_str());
	return (n >= 1 && n <= (int)b.takes.size()) ? n - 1 : -1;
}

// `takes anim assign <n> <clip> [speed] [loop] ...`: the take's first cue.
void Assign(M& b, const std::vector<std::string>& t) {
	const int i = TakeIndex(b, W(t, 4));
	if (i < 0) { b.message = "no take " + W(t, 4); return; }
	M::Take& tk = b.takes[i];
	const std::string clip = W(t, 5);
	if (clip == "off" || clip == "none" || clip == "-") {
		tk.animClip.clear();
		tk.animCueCount = 0;
		b.message = "cleared animation on " + tk.name;
		return;
	}
	tk.animClip = clip;
	tk.animSpeed = std::clamp(F(t, 6, 1.0f), 0.1f, 3.0f);
	tk.animLoop = t.size() > 7 ? On(t[7]) : false;
	tk.animCueCount = std::max(1, tk.animCueCount);
	b.message = "assigned " + clip + " to " + tk.name;
}

} // namespace

void InitBots(Model& m) {
	M& b = m.bots;
	b = M();
	b.available = true;
	b.phase = "idle";
	b.follow = "auto";
	b.recordKey = "F6";
	b.playKey = "F7";
	b.solidCount = 2;

	b.takes.push_back(MakeTake("A site push", 2, 9.4f, { "weapon_ak47", "weapon_glock" }));
	b.takes.push_back(MakeTake("Connector hold", 3, 7.1f, { "weapon_m4a1_silencer" }));
	b.takes.push_back(MakeTake("Mid AWP peek", 3, 4.6f, { "weapon_awp", "weapon_usp_silencer" }));
	b.takes[0].swaps.emplace_back("weapon_glock", "weapon_deagle");
	b.takes[0].agent = "agents/models/tm_phoenix/tm_phoenix_varianth.vmdl";
	b.takes[1].delay = 1.5f;
	b.takes[1].animClip = "hla_grunt_signal_advance";
	b.takes[1].animCueCount = 2;
	b.takes[1].look = M::Take::OtherTake;
	b.takes[1].lookTake = 0;
	b.takes[1].bends = 2;
	b.takes[2].holdFire = true;
	b.sceneSaved = b.takesUnsaved = true;
	b.lengthSeconds = SceneLength(b);

	struct A { const char* model; const char* name; };
	static const A agents[] = {
		{ "agents/models/ctm_sas/ctm_sas.vmdl", "Default CT Agent" },
		{ "agents/models/tm_phoenix/tm_phoenix.vmdl", "Default T Agent" },
		{ "agents/models/ctm_diver/ctm_diver_varianta.vmdl", "Diver \xC2\xB7 Variant A" },
		{ "agents/models/ctm_fbi/ctm_fbi.vmdl", "FBI" },
		{ "agents/models/ctm_gendarmerie/ctm_gendarmerie_varianta.vmdl", "Gendarmerie \xC2\xB7 Variant A" },
		{ "agents/models/ctm_st6/ctm_st6_variante.vmdl", "SEAL Team 6 \xC2\xB7 Variant E" },
		{ "agents/models/tm_balkan/tm_balkan_variantf.vmdl", "Balkan \xC2\xB7 Variant F" },
		{ "agents/models/tm_leet/tm_leet_variantf.vmdl", "Elite Crew \xC2\xB7 Variant F" },
		{ "agents/models/tm_phoenix/tm_phoenix_varianth.vmdl", "Phoenix \xC2\xB7 Variant H" },
		{ "agents/models/tm_professional/tm_professional_varf4.vmdl", "Professional \xC2\xB7 Variant f4" },
	};
	for (const A& a : agents) b.agents.push_back({ a.model, a.name });
}

bool SimulateBots(Model& m, const std::string& line) {
	const std::vector<std::string> t = Words(line);
	if (t.size() < 2) return false;
	M& b = m.bots;

	if (t[0] == "mvm_test") {                        // the record button closes the bot-practice menu first
		if (t[1] != "menu") return false;
		m.hud.matchHint.shown = W(t, 2) == "off";
		return true;
	}
	if (t[0] != "mirv_filmmaker") return false;

	if (t[1] == "props") {
		const std::string v = W(t, 2);
		if (v == "solidnew") { b.solidNew = On(W(t, 3)); return true; }
		if (v == "solidall") { b.solidCount = On(W(t, 3)) ? 4 : 0; return true; }
		return false;
	}
	if (t[1] != "takes") return false;

	const std::string sub = W(t, 2);
	if (sub == "record") {
		b.recording = true;
		b.recSeconds = 0.0f;
		b.message.clear();
		return true;
	}
	if (sub == "stop") {
		if (b.recording) {
			b.recording = false;
			M::Take take = MakeTake(("Take " + std::to_string(b.takes.size() + 1)).c_str(), 2, 5.8f, { "weapon_ak47" });
			b.takes.push_back(take);
			b.takesUnsaved = true;
			b.message = "kept " + take.name;
		}
		b.phase = "idle";
		b.demoRecording = false;
		for (M::Take& tk : b.takes) tk.hasBot = false;
		b.lengthSeconds = SceneLength(b);
		return true;
	}
	if (sub == "play" || sub == "demo") {
		if (b.takes.empty()) { b.message = "nothing recorded"; return true; }
		b.phase = "playing";
		b.sceneSeconds = 2.0f;
		b.lengthSeconds = SceneLength(b);
		b.demoRecording = sub == "demo";
		for (M::Take& tk : b.takes) {
			tk.hasBot = tk.enabled;
			tk.maxDrift = tk.enabled ? 3.25f : 0.0f;
		}
		return true;
	}
	if (sub == "loop") { b.loop = W(t, 3) != "off"; return true; }
	if (sub == "follow") { const std::string f = W(t, 3); b.follow = (f == "on" || f == "off") ? f : "auto"; return true; }
	if (sub == "nospread") { b.noSpread = W(t, 3) != "off"; return true; }
	if (sub == "recoilrandom") { b.recoilRandom = std::clamp((float)std::atoi(W(t, 3).c_str()), 0.0f, 100.0f); return true; }
	if (sub == "thirdperson") { b.thirdPerson = On(W(t, 3)); return true; }
	if (sub == "save") { b.sceneSaved = true; b.takesUnsaved = false; b.message = "scene saved"; return true; }
	if (sub == "load") { b.takesUnsaved = false; b.message = "scene loaded"; return true; }
	if (sub == "clear") { b.takes.clear(); b.phase = "idle"; b.message = "scene cleared"; return true; }
	if (sub == "paths") { b.showPaths = On(W(t, 3)); return true; }
	if (sub == "actor" && W(t, 3) == "follow") {
		b.takes.push_back(MakeTake(("Take " + std::to_string(b.takes.size() + 1)).c_str(), 3, 1.0f, { "weapon_m4a1" }));
		b.takes.back().placedActor = true;
		b.takes.back().walk = M::Take::You;
		b.takes.back().hasBot = true;
		b.phase = "playing";
		b.message = b.takes.back().name + " follows you until you press Stop";
		return true;
	}
	if (sub == "actor" && W(t, 3) == "place") {
		const std::string clip = W(t, 4);
		b.takes.push_back(MakeTake(("Actor " + std::to_string(b.takes.size() + 1)).c_str(), 3, 0.0f, {}));
		if (!clip.empty()) { b.takes.back().animClip = clip; b.takes.back().animCueCount = 1; }
		b.message = "placed an actor";
		return true;
	}

	if (sub == "anim") {
		const std::string what = W(t, 3);
		if (what == "catalog") { Catalog(b); return true; }
		if (what == "view") return true;
		if (what == "play") {
			b.localAnim = W(t, 4);
			if (t.size() > 5) b.localAnimSpeed = std::clamp(F(t, 5, 1.0f), 0.1f, 3.0f);
			if (!b.recording) b.thirdPerson = true;
			return true;
		}
		if (what == "stop") { b.localAnim.clear(); return true; }
		if (what == "speed") { b.localAnimSpeed = std::clamp(F(t, 4, 1.0f), 0.1f, 3.0f); return true; }
		if (what == "legs") { b.alyxWalk = On(W(t, 4)); return true; }
		if (what == "weapon") {
			const std::string w = W(t, 4);
			if (w == "auto" || w == "keep" || w.compare(0, 7, "weapon_") == 0) b.animWeapon = w;
			return true;
		}
		if (what == "assign") { Assign(b, t); return true; }
		if (what == "clear") {
			const int i = TakeIndex(b, W(t, 4));
			if (i >= 0) { b.takes[i].animClip.clear(); b.takes[i].animCueCount = 0; }
			return true;
		}
		return false;
	}

	// The per-take lines: `takes <verb> <n> ...`.
	const int i = TakeIndex(b, W(t, 3));
	if (sub == "delete" || sub == "enable" || sub == "team" || sub == "holdfire" || sub == "delay" || sub == "model" || sub == "weapon"
		|| sub == "name" || sub == "look" || sub == "walk" || sub == "distance" || sub == "straighten") {
		if (i < 0) { b.message = "no take " + W(t, 3); return true; }
		M::Take& tk = b.takes[i];
		b.takesUnsaved = true;
		if (sub == "name") {
			// `takes name <n> "New name"`: the text between the quotes, as the console reads it.
			const size_t open = line.find('"'), close = line.rfind('"');
			if (open != std::string::npos && close > open) tk.name = line.substr(open + 1, close - open - 1);
			else tk.name = W(t, 4);
		} else if (sub == "look" || sub == "walk") {
			const std::string what = W(t, 4);
			const int kind = what == "you" ? M::Take::You : what == "take" ? M::Take::OtherTake : what == "here" ? M::Take::Spot : M::Take::AsRecorded;
			(sub == "look" ? tk.look : tk.walk) = kind;
			(sub == "look" ? tk.lookTake : tk.walkTake) = kind == M::Take::OtherTake ? TakeIndex(b, W(t, 5)) : -1;
		} else if (sub == "distance") tk.walkDistance = std::clamp(F(t, 4, 120.0f), 40.0f, 600.0f);
		else if (sub == "straighten") tk.bends = 0;
		else if (sub == "delete") b.takes.erase(b.takes.begin() + i);
		else if (sub == "enable") tk.enabled = On(W(t, 4));
		else if (sub == "team") tk.team = W(t, 4) == "t" ? 2 : 3;
		else if (sub == "holdfire") tk.holdFire = On(W(t, 4));
		else if (sub == "delay") tk.delay = std::clamp(F(t, 4, 0.0f), 0.0f, 30.0f);
		else if (sub == "model") tk.agent = W(t, 4) == "-" ? std::string() : W(t, 4);
		else if (sub == "weapon") {
			const std::string from = W(t, 4), to = W(t, 5);
			tk.swaps.erase(std::remove_if(tk.swaps.begin(), tk.swaps.end(), [&](const std::pair<std::string, std::string>& s) { return s.first == from; }),
				tk.swaps.end());
			if (to != "-" && !to.empty()) tk.swaps.emplace_back(from, to);
		}
		b.lengthSeconds = SceneLength(b);
		return true;
	}
	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
