// Camera › Follow stand-ins: the follow camera on de_mirage, round 8, spectating "poo" with ten players
// in the demo, and a simulator that applies every `mirv_filmmaker follow ...` line the section queues,
// so the browser mockup answers like FollowCommand.cpp (targets, mounts, framing, tracking, the bone
// picker with a drawn skeleton).

#include "Standins.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using FM = FollowModel;

struct PlayerDef {
	int index;
	const char* name;
	const char* team;
	bool alive;
	float distance;
};
const PlayerDef kPlayers[] = {
	{ 3, "poo", "CT", true, 0.0f },       { 4, "Ryder", "CT", true, 640.0f },   { 5, "Kline", "CT", true, 1210.0f },
	{ 6, "Mox", "CT", false, 1530.0f },   { 7, "Dax", "CT", true, 2080.0f },    { 8, "Vale", "T", true, 910.0f },
	{ 9, "Juno", "T", true, 1740.0f },    { 10, "Brix", "T", true, 3720.0f },   { 11, "Odin", "T", false, 2260.0f },
	{ 12, "Pike", "T", true, 7400.0f },
};

struct BoneDef {
	const char* name;
	int parent;
	float x, y;
};
const BoneDef kBones[] = {
	{ "root_motion", -1, 0.50f, 0.93f }, { "pelvis", 0, 0.50f, 0.52f }, { "spine_0", 1, 0.50f, 0.46f }, { "spine_1", 2, 0.50f, 0.40f },
	{ "spine_2", 3, 0.50f, 0.34f }, { "spine_3", 4, 0.50f, 0.29f }, { "neck_0", 5, 0.50f, 0.24f }, { "head_0", 6, 0.50f, 0.18f },
	{ "clavicle_L", 5, 0.46f, 0.27f }, { "arm_upper_L", 8, 0.41f, 0.29f }, { "arm_lower_L", 9, 0.38f, 0.38f }, { "hand_L", 10, 0.40f, 0.46f },
	{ "clavicle_R", 5, 0.54f, 0.27f }, { "arm_upper_R", 12, 0.59f, 0.29f }, { "arm_lower_R", 13, 0.62f, 0.37f }, { "hand_R", 14, 0.58f, 0.43f },
	{ "leg_upper_L", 1, 0.47f, 0.56f }, { "leg_lower_L", 16, 0.46f, 0.71f }, { "ankle_L", 17, 0.46f, 0.86f }, { "ball_L", 18, 0.45f, 0.91f },
	{ "leg_upper_R", 1, 0.53f, 0.56f }, { "leg_lower_R", 20, 0.54f, 0.71f }, { "ankle_R", 21, 0.54f, 0.86f }, { "ball_R", 22, 0.55f, 0.91f },
	{ "arm_upper_L_TWIST1", 9, 0.40f, 0.33f }, { "finger_index_0_L", 11, 0.40f, 0.48f }, { "finger_index_0_R", 15, 0.58f, 0.45f },
};
struct GunDef {
	const char* id;
	int parent;
	float x, y;
	const char* label;
};
const GunDef kGun[] = {
	{ "weapon", -1, 0.64f, 0.42f, "" }, { "muzzle_flash", 0, 0.79f, 0.40f, "Muzzle" }, { "magazine", 0, 0.65f, 0.50f, "" },
	{ "ejection_port", 0, 0.68f, 0.39f, "Ejection port" },
};

float g_orbitYaw = 0.0f;        // radians, what dragging the view added
FM::Picker g_savedPicker;

int DistanceLevel(float d) { return d >= 7000.0f ? 3 : d >= 3500.0f ? 2 : d >= 1800.0f ? 1 : 0; }

void RebuildCandidates(FM& f) {
	f.candidates.clear();
	auto add = [&](FM::Candidate c) { c.distanceLevel = DistanceLevel(c.distance); f.candidates.push_back(c); };
	if (f.type == FM::Type::Player) {
		std::vector<PlayerDef> sorted(std::begin(kPlayers), std::end(kPlayers));
		std::sort(sorted.begin(), sorted.end(), [](const PlayerDef& a, const PlayerDef& b) { return a.distance < b.distance; });
		for (const PlayerDef& p : sorted) {
			FM::Candidate c;
			c.index = p.index; c.name = p.name; c.team = p.team; c.alive = p.alive; c.distance = p.distance;
			add(c);
		}
	} else if (f.type == FM::Type::Grenade) {
		const char* types[] = { "Smoke", "Flashbang", "HE grenade" };
		const char* owners[] = { "Ryder", "Vale", "Juno" };
		const char* teams[] = { "CT", "T", "T" };
		const int ticks[] = { 42310, 42690, 42900 };
		for (int i = 0; i < 3; ++i) {
			FM::Candidate c;
			c.index = 40 + i; c.handle = 9000 + (uint64_t)i; c.name = types[i]; c.grenadeType = types[i]; c.ownerName = owners[i];
			c.team = teams[i]; c.throwTick = ticks[i]; c.tickDelta = ticks[i] - 42821; c.distance = 480.0f + 900.0f * (float)i;
			c.status = i == 2 ? "active projectile" : "recorded nearby";
			add(c);
		}
	} else {
		const char* names[] = { "AK-47", "C4", "Desert Eagle", "Knife" };
		const char* classes[] = { "C_AK47", "C_C4", "C_DEagle", "C_Knife" };
		for (int i = 0; i < 4; ++i) {
			FM::Candidate c;
			c.index = 60 + i; c.name = names[i]; c.className = classes[i]; c.isWeapon = i != 1; c.isBomb = i == 1;
			c.dropped = i == 1; c.held = i != 1; c.distance = 300.0f + 1500.0f * (float)i;
			c.status = i == 1 ? "C4 on the ground" : "";
			c.team = "-";
			add(c);
		}
	}
}

void RebuildEvents(FM& f) {
	f.events.clear();
	if (f.type != FM::Type::Weapon) return;
	const char* types[] = { "weapon_drop", "bomb_dropped", "bomb_pickup", "item_pickup" };
	const char* items[] = { "weapon_ak47", "c4", "c4", "weapon_deagle" };
	const char* owners[] = { "Mox", "Pike", "Brix", "Dax" };
	const int ticks[] = { 41200, 41980, 42500, 42760 };
	for (int i = 0; i < 4; ++i) {
		FM::Event e;
		e.index = i; e.tick = ticks[i]; e.type = types[i]; e.item = items[i]; e.ownerName = owners[i];
		f.events.push_back(e);
	}
	f.eventStatus = 2;
}

void RebuildMounts(FM& f) {
	f.attachPoints.clear();
	if (f.type == FM::Type::Weapon) {
		const char* ids[] = { "muzzle", "grip", "scope" };
		for (const char* id : ids) { FM::AttachPoint p; p.id = id; p.label = id; p.kind = "attachment"; p.valid = true; f.attachPoints.push_back(p); }
		return;
	}
	if (f.type == FM::Type::Grenade) return;
	const char* ids[] = { "eyes", "head", "chest", "pelvis", "feet", "forward" };
	const char* labels[] = { "Eyes", "Head", "Chest", "Pelvis", "Feet", "Forward" };
	for (int i = 0; i < 6; ++i) { FM::AttachPoint p; p.id = ids[i]; p.label = labels[i]; p.valid = true; f.attachPoints.push_back(p); }
}

void SelectCandidate(FM& f, const FM::Candidate& c) {
	f.targetIndex = c.index;
	f.targetHandle = c.handle;
	f.targetName = f.type == FM::Type::Grenade ? c.grenadeType : c.name;
	f.targetValid = true;
	f.targetDistance = c.distance;
	f.distanceLevel = c.distanceLevel;
}

void ClearTarget(FM& f) {
	f.targetIndex = -1;
	f.targetHandle = 0;
	f.targetName.clear();
	f.targetValid = false;
	f.targetDistance = 0.0f;
	f.distanceLevel = 0;
}

// The skeleton as the orbit camera sees it: dragging turns it about the vertical axis, the distance
// scales it.
void ProjectPicker(FM::Picker& p) {
	const float scale = 150.0f / std::max(p.distance, 1.0f);
	const float c = std::cos(g_orbitYaw), s = std::sin(g_orbitYaw);
	auto map = [&](float x, float y, float& ox, float& oy) {
		const float dx = (x - 0.5f) * c * scale, dy = (y - 0.55f) * scale;
		ox = 0.5f + dx - (x - 0.5f) * s * 0.0f;
		oy = 0.55f + dy;
	};
	p.bones.clear();
	for (const BoneDef& b : kBones) {
		FM::Picker::Bone o;
		o.name = b.name; o.parent = b.parent;
		map(b.x, b.y, o.x, o.y);
		o.visible = o.x >= 0.0f && o.x <= 1.0f && o.y >= 0.0f && o.y <= 1.0f;
		p.bones.push_back(o);
	}
	p.gun.clear();
	for (const GunDef& g : kGun) {
		FM::Picker::GunPoint o;
		o.id = g.id; o.parent = g.parent; o.label = g.label;
		// The gun swings with the turn: its far side passes behind the body.
		map(g.x, g.y, o.x, o.y);
		o.visible = o.x >= 0.0f && o.x <= 1.0f && o.y >= 0.0f && o.y <= 1.0f;
		p.gun.push_back(o);
	}
	p.players.clear();
	const float tagX[] = { 0.18f, 0.84f, 0.27f, 0.74f, 0.12f, 0.90f, 0.5f, 0.35f, 0.65f, -1.0f };
	const float tagY[] = { 0.32f, 0.36f, 0.50f, 0.52f, 0.62f, 0.60f, 0.12f, 0.22f, 0.24f, -1.0f };
	for (size_t i = 0; i < sizeof(kPlayers) / sizeof(kPlayers[0]); ++i) {
		FM::Picker::PickPlayer o;
		o.entity = kPlayers[i].index; o.name = kPlayers[i].name; o.team = std::string(kPlayers[i].team) == "T" ? 2 : 3;
		o.alive = kPlayers[i].alive;
		const bool self = kPlayers[i].index == p.entity;
		o.x = self || !o.alive ? -1.0f : tagX[i];
		o.y = self || !o.alive ? -1.0f : tagY[i];
		p.players.push_back(o);
	}
}

void OpenPicker(FM& f) {
	g_savedPicker = f.picker;
	FM::Picker& p = f.picker;
	p = FM::Picker();
	p.open = true;
	p.entity = f.targetIndex;
	for (const PlayerDef& d : kPlayers)
		if (d.index == f.targetIndex) { p.name = d.name; p.team = std::string(d.team) == "T" ? 2 : 3; }
	p.selected = "head_0";
	p.gunName = "AK-47";
	p.distance = 150.0f;
	g_orbitYaw = 0.0f;
	ProjectPicker(p);
}

std::vector<std::string> Split(const std::string& line) {
	std::istringstream in(line);
	std::vector<std::string> out;
	std::string t;
	while (in >> t) out.push_back(t);
	return out;
}

bool Is(const std::string& a, const char* b) { return a == b; }
bool On(const std::vector<std::string>& t, size_t i) { return i < t.size() && (t[i] == "1" || t[i] == "on" || t[i] == "true"); }
float Num(const std::vector<std::string>& t, size_t i) { return i < t.size() ? (float)std::atof(t[i].c_str()) : 0.0f; }

} // namespace

void InitFollow(Model& m) {
	FM& f = m.follow;
	f = FM();
	f.hasCamera = true;
	f.mode = FM::Mode::LockOn;
	f.type = FM::Type::Player;
	f.fov = 90.0f;
	f.look = 0.10f;
	f.position = 0.04f;
	f.prediction = 0.0f;
	f.deadzone = 0.0f;
	f.maxTurn = 720.0f;
	f.autoDead = true;
	f.deathHold = 3.0f;
	f.holdLast = true;
	f.attachment = "head";
	f.clearance = true;
	for (const PlayerDef& p : kPlayers) {
		FM::Player pl;
		pl.index = p.index; pl.name = p.name; pl.team = p.team; pl.alive = p.alive;
		f.players.push_back(pl);
	}
	f.weaponFilterPlayer = 3;
	RebuildCandidates(f);
	RebuildMounts(f);
	// The shot of the boards: following "poo", ready to go live.
	SelectCandidate(f, f.candidates.front());
	f.targetDistance = 640.0f;
}

bool SimulateFollow(Model& m, const std::string& line) {
	const std::vector<std::string> t = Split(line);
	if (t.size() < 3 || t[0] != "mirv_filmmaker" || t[1] != "follow") return false;
	FM& f = m.follow;
	const std::string& a = t[2];
	const std::string a3 = t.size() > 3 ? t[3] : std::string();

	if (Is(a, "place")) { f.hasCamera = true; f.repositioning = false; f.message.clear(); }
	else if (Is(a, "reposition")) f.repositioning = true;
	else if (Is(a, "clear")) { f.hasCamera = false; f.enabled = false; f.repositioning = false; }
	else if (Is(a, "preview") || Is(a, "play")) {
		if (f.mode == FM::Mode::LockOn && !f.hasCamera) f.message = "Place a camera first.";
		else { f.enabled = true; f.message.clear(); }
	}
	else if (Is(a, "stop")) { f.enabled = false; f.repositioning = false; }
	else if (Is(a, "goto")) { /* the demo view moves to the target: nothing the model shows */ }
	else if (Is(a, "type")) {
		f.type = a3 == "grenade" ? FM::Type::Grenade : (a3 == "weapon" ? FM::Type::Weapon : FM::Type::Player);
		ClearTarget(f);
		RebuildCandidates(f);
		RebuildEvents(f);
		RebuildMounts(f);
		if (f.type == FM::Type::Player) SelectCandidate(f, f.candidates.front());
	}
	else if (Is(a, "mode")) { f.mode = a3 == "attach" ? FM::Mode::Attach : FM::Mode::LockOn; RebuildMounts(f); }
	else if (Is(a, "weaponsource")) f.weaponSource = a3 == "held" ? FM::WeaponSource::Held : (a3 == "dropped" ? FM::WeaponSource::Dropped : FM::WeaponSource::Auto);
	else if (Is(a, "weaponplayer")) { f.weaponPlayerIndex = (int)Num(t, 3); f.weaponFilterPlayer = f.weaponPlayerIndex; }
	else if (Is(a, "nearest") || Is(a, "newest")) { if (!f.candidates.empty()) SelectCandidate(f, f.candidates.front()); }
	else if (Is(a, "select") || Is(a, "selecthandle")) {
		const bool byHandle = Is(a, "selecthandle");
		const unsigned long long want = (unsigned long long)std::strtoull(a3.c_str(), nullptr, 10);
		for (const FM::Candidate& c : f.candidates)
			if (byHandle ? c.handle == want : c.index == (int)want) SelectCandidate(f, c);
	}
	else if (Is(a, "trackgrenade")) f.grenadePending = true;
	else if (Is(a, "previewtick")) f.grenadePending = false;
	else if (Is(a, "eventselect")) f.selectedEvent = (int)Num(t, 3);
	else if (Is(a, "reset")) {
		if (a3 == "framing" || a3 == "offset") { f.offset[0] = f.offset[1] = f.offset[2] = 0.0f; f.rotation[0] = f.rotation[1] = f.rotation[2] = 0.0f; f.fov = 90.0f; }
		else if (a3 == "tracking" || a3 == "advanced") {
			f.look = 0.10f; f.position = 0.04f; f.prediction = 0.0f; f.deadzone = 0.0f; f.maxTurn = 720.0f;
			f.autoDead = true; f.deathHold = 3.0f; f.switchWeapon = f.switchBomb = false; f.holdLast = true;
		}
	}
	else if (Is(a, "offsetx")) f.offset[0] = Num(t, 3);
	else if (Is(a, "offsety")) f.offset[1] = Num(t, 3);
	else if (Is(a, "offsetz")) f.offset[2] = Num(t, 3);
	else if (Is(a, "rotpitch")) f.rotation[0] = Num(t, 3);
	else if (Is(a, "rotyaw")) f.rotation[1] = Num(t, 3);
	else if (Is(a, "rotroll")) f.rotation[2] = Num(t, 3);
	else if (Is(a, "fov")) f.fov = Num(t, 3);
	else if (Is(a, "look")) f.look = Num(t, 3);
	else if (Is(a, "position")) f.position = Num(t, 3);
	else if (Is(a, "prediction")) f.prediction = Num(t, 3);
	else if (Is(a, "deadzone")) f.deadzone = Num(t, 3);
	else if (Is(a, "maxturn")) f.maxTurn = Num(t, 3);
	else if (Is(a, "autodead")) f.autoDead = On(t, 3);
	else if (Is(a, "deathhold")) f.deathHold = Num(t, 3);
	else if (Is(a, "switchweapon")) f.switchWeapon = On(t, 3);
	else if (Is(a, "switchbomb")) f.switchBomb = On(t, 3);
	else if (Is(a, "hold")) f.holdLast = On(t, 3);
	else if (Is(a, "bone") || Is(a, "attachment")) { f.attachment = a3; }
	else if (Is(a, "levelaim")) f.levelAim = t.size() > 3 ? On(t, 3) : !f.levelAim;
	else if (Is(a, "clearance")) f.clearance = t.size() > 3 ? On(t, 3) : !f.clearance;
	else if (Is(a, "picker")) {
		FM::Picker& p = f.picker;
		const std::string sub = a3;
		const std::string arg = t.size() > 4 ? t[4] : std::string();
		if (sub == "open") { if (f.targetIndex >= 0) OpenPicker(f); }
		else if (!p.open) return true;
		else if (sub == "cancel") { p.open = false; }
		else if (sub == "use") {
			f.attachment = (p.selectedGun ? "gun:" : "bone:") + p.selected;
			p.open = false;
			f.enabled = true;
		}
		else if (sub == "select") { p.selected = arg; p.selectedGun = false; }
		else if (sub == "selectgun") { p.selected = arg; p.selectedGun = true; }
		else if (sub == "player") {
			const int e = std::atoi(arg.c_str());
			for (const PlayerDef& d : kPlayers)
				if (d.index == e) { p.entity = e; p.name = d.name; p.team = std::string(d.team) == "T" ? 2 : 3; p.selected = "head_0"; p.selectedGun = false; }
		}
		else if (sub == "preview") p.preview = arg == "1";
		else if (sub == "orbit") g_orbitYaw += std::atof(arg.c_str()) * 0.01f;
		else if (sub == "distance") p.distance = std::clamp((float)std::atof(arg.c_str()), p.minDistance, p.maxDistance);
		else if (sub == "play") p.playing = !p.playing;
		if (p.open) ProjectPicker(p);
	}
	else if (Is(a, "debug")) f.debug = On(t, 3);
	else return false;

	// What the status line reads off the target.
	if (f.targetIndex >= 0 && f.type == FM::Type::Player) f.targetValid = true;
	return true;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
