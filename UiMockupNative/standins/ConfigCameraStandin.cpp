// Config › Camera stand-ins: the values of the approved Config boards (Smooth view and Handheld camera
// on, the rest off, the viewmodel at a 100 degree shot), and a simulator that applies every console line
// the Camera section queues, so a control in the browser changes what it shows the way the game would.
// The lines are the ones the features answer to (smoothview, handheld, weaponrecoil, weaponbob, pivot,
// pivotorb, lens, fisheye, mirv_viewmodel, mirv_fov, effects); ranges are the engine's.

#include "Standins.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using Cfg = ConfigCameraModel;

// ---------------------------------------------------------------------------------------------- lens table

struct LensSpec { const char* key; float lo, hi, def; };

// Lens/LensFxMath.h LENS_PARAMS: key, min, max, default.
const LensSpec kLens[] = {
	{ "dof.on", 0, 1, 0 }, { "dof.mode", 0, 1, 0 }, { "dof.auto", 0, 1, 0 }, { "dof.focusSpeed", 0.25f, 30, 6 },
	{ "dof.focus", 10, 30000, 400 }, { "dof.fstop", 0.7f, 32, 2 }, { "dof.range", 0, 5000, 0 }, { "dof.followFov", 0, 1, 0 },
	{ "dof.focalLength", 10, 300, 50 }, { "dof.foreground", 0, 100, 100 }, { "dof.maxBlur", 1, 90, 40 },
	{ "dof.nearStart", 0, 20000, 60 }, { "dof.nearEnd", 0, 20000, 180 }, { "dof.farStart", 0, 30000, 600 },
	{ "dof.farEnd", 0, 30000, 2400 }, { "dof.shape", 0, 5, 0 }, { "dof.blades", 3, 12, 6 }, { "dof.rotation", -180, 180, 0 },
	{ "dof.roundness", -1, 1, 0.12f }, { "dof.squeeze", 1, 3, 1 }, { "dof.edge", -1, 3, 0 }, { "dof.gamma", 0, 12, 6 },
	{ "dof.quality", 0, 2, 1 }, { "dof.weapon", 0, 1, 0 }, { "dof.debug", 0, 3, 0 },
	{ "flare.on", 0, 1, 0 }, { "flare.intensity", 0, 2, 1 }, { "flare.threshold", 0.75f, 1, 0.85f }, { "flare.ghosts", 0, 8, 5 },
	{ "flare.halo", 0, 2, 0.5f }, { "flare.streak", 0, 3, 0.8f }, { "flare.streakLen", 0.05f, 1, 0.6f }, { "flare.star", 0, 3, 0.5f },
	{ "flare.blades", 3, 12, 6 }, { "flare.glow", 0, 3, 0.5f }, { "flare.sun", 0, 2, 1 }, { "flare.sunOnly", 0, 1, 0 },
	{ "flare.dirt", 0, 1, 0.2f }, { "flare.tint", 0, 7, 0 }, { "flare.streakTint", 0, 5, 0 }, { "flare.debug", 0, 2, 0 },
	{ "rain.on", 0, 1, 0 }, { "rain.amount", 0, 100, 26 }, { "rain.size", 0.3f, 3, 0.7f }, { "rain.slide", 0, 2, 1 },
	{ "rain.trails", 0, 1, 0.3f }, { "rain.impact", 0, 2, 0.35f }, { "rain.refraction", 0, 2, 0.75f },
	{ "rain.blur", 0, 1, 0.48f }, { "rain.visibility", 0, 2, 1 },
};
constexpr int kLensCount = (int)(sizeof(kLens) / sizeof(kLens[0]));

int LensIndex(const std::string& key) {
	for (int i = 0; i < LensModel::Count; ++i)
		if (key == LensModel::KeyName(i)) return i;
	return -1;
}

const LensSpec* LensSpecOf(const std::string& key) {
	for (int i = 0; i < kLensCount; ++i)
		if (key == kLens[i].key) return &kLens[i];
	return nullptr;
}

bool InGroup(const char* key, const std::string& group) { return std::strncmp(key, (group + ".").c_str(), group.size() + 1) == 0; }

// Writes one lens value, clamped (and rounded for the integer rows) the way LensFx_Set does.
void SetLens(LensModel& L, const std::string& key, double v) {
	const int i = LensIndex(key);
	const LensSpec* s = LensSpecOf(key);
	if (i < 0 || !s) return;
	float f = (float)std::min<double>(std::max<double>(v, s->lo), s->hi);
	static const char* const integers[] = { "dof.on", "dof.mode", "dof.auto", "dof.followFov", "dof.shape", "dof.blades", "dof.quality",
		"dof.weapon", "dof.debug", "flare.on", "flare.ghosts", "flare.blades", "flare.sunOnly", "flare.tint", "flare.streakTint",
		"flare.debug", "rain.on" };
	for (const char* k : integers) if (key == k) f = std::floor(f + 0.5f);
	L.v[i] = f;
}

// The group back to its defaults; its own switch stays where it is.
void ResetLensGroup(LensModel& L, const std::string& group) {
	for (int i = 0; i < kLensCount; ++i) {
		if (!InGroup(kLens[i].key, group)) continue;
		if (std::strcmp(kLens[i].key + group.size(), ".on") == 0) continue;
		SetLens(L, kLens[i].key, kLens[i].def);
	}
	if (group == "rain") L.rainPreview = false;
}

// The per-group "at defaults" flags, and the focal length of the last lens frame.
void Settle(LensModel& L) {
	bool d[3] = { true, true, !L.rainPreview };
	static const char* const groups[3] = { "dof", "flare", "rain" };
	for (int i = 0; i < kLensCount; ++i)
		for (int g = 0; g < 3; ++g)
			if (InGroup(kLens[i].key, groups[g]) && L[LensIndex(kLens[i].key)] != kLens[i].def) d[g] = false;
	L.dofDefault = d[0];
	L.flareDefault = d[1];
	L.rainDefault = d[2];
	L.hfov = 90.0f;
	L.focalNow = (L.On(LensModel::DofOn) && L.On(LensModel::DofFollowFov)) ? 14.0f : 0.0f;
}

// A complete look for a group: reset first, then a few values.
void ApplyLook(LensModel& L, const std::string& group, const std::string& name) {
	ResetLensGroup(L, group);
	auto set = [&](const char* k, double v) { SetLens(L, k, v); };
	if (group == "dof") {
		if (name == "cinematic") { set("dof.fstop", 1.8); }
		else if (name == "anamorphic") { set("dof.squeeze", 1.8); set("dof.fstop", 2.0); set("dof.edge", 0.8); }
		else if (name == "portrait") { set("dof.fstop", 1.4); set("dof.focalLength", 85); set("dof.followFov", 0); }
		else if (name == "miniature") { set("dof.fstop", 1.0); set("dof.maxBlur", 70); set("dof.focalLength", 200); set("dof.followFov", 0); }
		else if (name == "hearts") { set("dof.shape", 3); set("dof.gamma", 8); }
		else if (name == "stars") { set("dof.shape", 2); set("dof.blades", 5); set("dof.gamma", 8); }
	} else if (group == "flare") {
		if (name == "anamorphic") { set("flare.streak", 1.5); set("flare.ghosts", 3); }
		else if (name == "classic") { set("flare.ghosts", 6); set("flare.star", 0); }
		else if (name == "star") { set("flare.star", 2); set("flare.ghosts", 2); }
		else if (name == "dreamy") { set("flare.glow", 2.5); set("flare.halo", 1.2); }
	} else if (group == "rain") {
		if (name == "drizzle") { set("rain.amount", 15); }
		else if (name == "storm") { set("rain.amount", 80); set("rain.slide", 1.4); }
		else if (name == "windscreen") { set("rain.amount", 60); set("rain.slide", 0.2); }
	}
}

// ---------------------------------------------------------------------------------------------- state

// The values a Reset (and a fresh install) leaves; the boards' tuned values are the model Init builds.
Cfg g_defaults;
// Weapon Recoil's per-scope overrides, as (scope, key) pairs.
std::vector<std::pair<std::string, std::string>> g_overrides;

float Clamp(double v, double lo, double hi) { return (float)std::min(std::max(v, lo), hi); }

void SetPivotDefaults(WeaponPivotModel& p) {
	static const float d[WeaponPivotModel::kClasses][3] = {
		{ 10.5f, 3.0f, -4.0f }, { 9.0f, 3.0f, -3.5f }, { 7.0f, 2.5f, -3.2f }, { 11.0f, 3.2f, -4.0f },
		{ 12.0f, 3.5f, -4.0f }, { -7.5f, 2.25f, -4.0f }, { 3.0f, 2.0f, -3.0f } };
	for (int i = 0; i < WeaponPivotModel::kClasses; ++i) {
		p.known[i] = true;
		for (int a = 0; a < 3; ++a) p.table[i][a] = d[i][a];
	}
	p.liveClass = "rifle";
	p.weapon = "weapon_ak47";
	p.marker = false;
	p.markerShowing = false;
	p.isDefault = true;
}

void SettleRecoilScope(Cfg::Recoil& r) {
	r.scopeOwn = false;
	for (const auto& o : g_overrides)
		if (o.first == r.scope && o.second == r.scopeKey) r.scopeOwn = true;
	r.overrides = (int)g_overrides.size();
	r.scopeCovers = r.scope == "all" || (r.scope == "slot" ? r.scopeKey == r.liveSlot : r.scopeKey == r.liveType);
}

// A tuning edit under a scope other than All gives that scope its own settings.
void OwnScope(Cfg::Recoil& r) {
	if (r.scope != "all") {
		bool have = false;
		for (const auto& o : g_overrides) if (o.first == r.scope && o.second == r.scopeKey) have = true;
		if (!have) g_overrides.emplace_back(r.scope, r.scopeKey);
	}
	r.isDefault = false;
	SettleRecoilScope(r);
}

// Splits a console line on spaces; a double-quoted run is one token. A trailing "quiet" is dropped.
std::vector<std::string> Tokens(const std::string& line) {
	std::vector<std::string> out;
	std::string cur;
	bool quoted = false, any = false;
	for (char ch : line) {
		if (ch == '"') { quoted = !quoted; any = true; continue; }
		if (ch == ' ' && !quoted) {
			if (any || !cur.empty()) out.push_back(cur);
			cur.clear();
			any = false;
			continue;
		}
		cur += ch;
	}
	if (any || !cur.empty()) out.push_back(cur);
	if (out.size() > 1 && out.back() == "quiet") out.pop_back();
	return out;
}

double Num(const std::string& s) { return std::strtod(s.c_str(), nullptr); }

// toggle | on | off.
void Flip(bool& b, const std::string& arg) {
	if (arg == "on") b = true;
	else if (arg == "off") b = false;
	else b = !b;
}

void ResetAll(Cfg& c) {
	const bool kSv = c.smoothView.on, kHh = c.handheld.on, kWr = c.recoil.on, kWb = c.bob.on;
	const bool keep = c.keepCamera;
	const std::string live = c.recoil.liveType;
	c = g_defaults;
	c.smoothView.on = kSv;
	c.handheld.on = kHh;
	c.recoil.on = kWr;
	c.bob.on = kWb;
	c.keepCamera = keep;
	g_overrides.clear();
	SettleRecoilScope(c.recoil);
	(void)live;
	Settle(c.lens);
}

// ---------------------------------------------------------------------------------------------- the commands

bool SmoothView(Cfg& c, const std::vector<std::string>& t) {
	Cfg::SmoothView& s = c.smoothView;
	const std::string& a = t.size() > 2 ? t[2] : std::string();
	const std::string v = t.size() > 3 ? t[3] : std::string();
	if (a == "toggle" || a == "on" || a == "off") { Flip(s.on, a); return true; }
	if (a == "reset") { const bool on = s.on; s = g_defaults.smoothView; s.on = on; return true; }
	if (a == "falling") { Flip(s.falling, v); s.isDefault = false; return true; }
	if (a == "jumping") { Flip(s.jumping, v); s.isDefault = false; return true; }
	if (a == "healthSway") { Flip(s.healthSway, v); s.isDefault = false; return true; }
	if (a == "tiltEnabled") { Flip(s.tiltEnabled, v); s.isDefault = false; return true; }
	if (a == "tiltInv") { Flip(s.tiltInvert, v); s.isDefault = false; return true; }
	struct Num1 { const char* word; float* dst; double lo, hi; };
	const Num1 nums[] = { { "breathX", &s.breathX, 0.1, 2 }, { "breathY", &s.breathY, 0.1, 2 }, { "standAmp", &s.standAmp, 0, 2 },
		{ "walkAmp", &s.walkAmp, 0, 2 }, { "runAmp", &s.runAmp, 0, 2 }, { "tilt", &s.tilt, 0, 60 }, { "tiltSpeed", &s.tiltSpeed, 0.5, 30 } };
	for (const Num1& n : nums)
		if (a == n.word) { *n.dst = Clamp(Num(v), n.lo, n.hi); s.isDefault = false; return true; }
	return false;
}

bool Handheld(Cfg& c, const std::vector<std::string>& t) {
	Cfg::Handheld& h = c.handheld;
	const std::string& a = t.size() > 2 ? t[2] : std::string();
	const std::string v = t.size() > 3 ? t[3] : std::string();
	if (a == "toggle" || a == "on" || a == "off") { Flip(h.on, a); return true; }
	if (a == "reset") { const bool on = h.on; h = g_defaults.handheld; h.on = on; return true; }
	if (a == "viewmodel") { Flip(h.viewmodelDecoupled, v); h.isDefault = false; return true; }
	if (a == "centerlock") { Flip(h.centerLockOn, v); h.isDefault = false; return true; }
	if (a == "preset" && t.size() > 4) {
		std::string& dst = t[3] == "idle" ? h.idle : t[3] == "walk" ? h.walk : h.run;
		dst = t[4];
		h.isDefault = false;
		return true;
	}
	struct Num1 { const char* word; float* dst; double lo, hi; };
	const Num1 nums[] = { { "centerlockpct", &h.centerLock, 0, 100 }, { "drift", &h.drift, 0, 150 }, { "driftdir", &h.driftDir, 0, 360 },
		{ "tilt", &h.tilt, 0, 150 }, { "variance", &h.variance, 0, 100 }, { "curve", &h.curve, 0, 150 }, { "speed", &h.speed, 25, 300 },
		{ "regrip", &h.regrip, 0, 150 }, { "period", &h.period, 2, 60 } };
	for (const Num1& n : nums)
		if (a == n.word) { *n.dst = std::round(Clamp(Num(v), n.lo, n.hi)); h.isDefault = false; return true; }
	return false;
}

bool Recoil(Cfg& c, const std::vector<std::string>& t) {
	Cfg::Recoil& r = c.recoil;
	const std::string& a = t.size() > 2 ? t[2] : std::string();
	const std::string v = t.size() > 3 ? t[3] : std::string();
	if (a == "toggle" || a == "on" || a == "off") { Flip(r.on, a); return true; }
	if (a == "test") return true;
	if (a == "reset") {
		const bool on = r.on;
		const std::string scope = r.scope, key = r.scopeKey;
		auto presets = r.presets;
		const WeaponPivotModel pivot = r.pivot;
		r = g_defaults.recoil;
		r.on = on;
		r.scope = scope;
		r.scopeKey = key;
		r.presets = presets;
		r.pivot = pivot;
		g_overrides.clear();
		SettleRecoilScope(r);
		return true;
	}
	if (a == "style") { r.style = v; r.isDefault = false; return true; }
	if (a == "scope") {
		r.scope = v;
		r.scopeKey = t.size() > 4 ? t[4] : std::string();
		SettleRecoilScope(r);
		return true;
	}
	if (a == "scopeclear") {
		g_overrides.erase(std::remove_if(g_overrides.begin(), g_overrides.end(),
			[&](const std::pair<std::string, std::string>& o) { return o.first == r.scope && o.second == r.scopeKey; }), g_overrides.end());
		SettleRecoilScope(r);
		return true;
	}
	if (a == "preset" && t.size() > 3) {
		const std::string& name = t.size() > 4 ? t[4] : std::string();
		if (v == "save") {
			Cfg::Recoil::Preset p;
			p.name = name;
			p.scope = r.scope;
			p.key = r.scopeKey;
			bool replaced = false;
			for (auto& e : r.presets) if (e.name == name) { e = p; replaced = true; }
			if (!replaced) r.presets.push_back(p);
		} else if (v == "delete") {
			r.presets.erase(std::remove_if(r.presets.begin(), r.presets.end(), [&](const Cfg::Recoil::Preset& p) { return p.name == name; }), r.presets.end());
		} else if (v == "load") {
			for (const auto& p : r.presets)
				if (p.name == name) { r.scope = p.scope; r.scopeKey = p.key; r.isDefault = false; SettleRecoilScope(r); }
		}
		return true;
	}
	struct Num1 { const char* word; float* dst; double lo, hi; };
	const Num1 nums[] = { { "amount", &r.amount, 0, 150 }, { "punch", &r.punch, 0, 150 }, { "rotation", &r.rotation, 0, 150 },
		{ "snap", &r.snap, 25, 400 }, { "recovery", &r.recovery, 25, 400 }, { "camerarot", &r.camRot, 0, 100 },
		{ "camerapos", &r.camPos, 0, 100 }, { "cameraroll", &r.camRoll, 0, 100 } };
	for (const Num1& n : nums)
		if (a == n.word) { *n.dst = std::round(Clamp(Num(v), n.lo, n.hi)); OwnScope(r); return true; }
	return false;
}

bool Bob(Cfg& c, const std::vector<std::string>& t) {
	Cfg::Bob& b = c.bob;
	const std::string& a = t.size() > 2 ? t[2] : std::string();
	const std::string v = t.size() > 3 ? t[3] : std::string();
	if (a == "toggle" || a == "on" || a == "off") { Flip(b.on, a); return true; }
	if (a == "reset") { const bool on = b.on; const WeaponPivotModel pivot = b.pivot; b = g_defaults.bob; b.on = on; b.pivot = pivot; return true; }
	struct Num1 { const char* word; float* dst; double lo, hi; };
	const Num1 nums[] = { { "amount", &b.amount, 0, 150 }, { "sway", &b.sway, 0, 150 }, { "tilt", &b.tilt, 0, 150 }, { "rate", &b.rate, 25, 400 },
		{ "stepsync", &b.stepSync, 0, 100 }, { "looksway", &b.lookSway, 0, 150 }, { "inertia", &b.inertia, 0, 150 },
		{ "idle", &b.idle, 0, 150 }, { "camera", &b.cameraShare, 0, 100 } };
	for (const Num1& n : nums)
		if (a == n.word) { *n.dst = std::round(Clamp(Num(v), n.lo, n.hi)); b.isDefault = false; return true; }
	return false;
}

// mirv_filmmaker pivot <recoil|bob> reset | set <class> <fwd|right|up> <value>
bool Pivot(Cfg& c, const std::vector<std::string>& t) {
	if (t.size() < 4) return false;
	WeaponPivotModel& p = t[2] == "recoil" ? c.recoil.pivot : c.bob.pivot;
	if (t[3] == "reset") {
		const std::string cls = p.liveClass, gun = p.weapon;
		const bool marker = p.marker, showing = p.markerShowing;
		SetPivotDefaults(p);
		p.liveClass = cls;
		p.weapon = gun;
		p.marker = marker;
		p.markerShowing = showing;
		return true;
	}
	if (t[3] == "set" && t.size() > 6) {
		for (int i = 0; i < WeaponPivotModel::kClasses; ++i) {
			if (t[4] != WeaponPivotModel::ClassName(i)) continue;
			const int axis = t[5] == "fwd" ? 0 : t[5] == "right" ? 1 : 2;
			p.table[i][axis] = Clamp(Num(t[6]), -30, 30);
			p.isDefault = false;
		}
		return true;
	}
	return false;
}

// mirv_filmmaker pivotorb <recoil|bob> toggle | hide | off
bool PivotOrb(Cfg& c, const std::vector<std::string>& t) {
	if (t.size() < 4) return false;
	WeaponPivotModel& p = t[2] == "recoil" ? c.recoil.pivot : c.bob.pivot;
	if (t[3] == "toggle") { p.marker = !p.marker; p.markerShowing = p.marker; }
	else if (t[3] == "hide") p.markerShowing = false;
	else if (t[3] == "off") { p.marker = false; p.markerShowing = false; }
	return true;
}

bool Lens(Cfg& c, const std::vector<std::string>& t) {
	LensModel& L = c.lens;
	const std::string& a = t.size() > 2 ? t[2] : std::string();
	const std::string v = t.size() > 3 ? t[3] : std::string();
	const std::string w = t.size() > 4 ? t[4] : std::string();
	bool handled = true;
	if (a == "set" && t.size() > 4) SetLens(L, v, Num(w));
	else if ((a == "dof" || a == "flare" || a == "rain") && (v == "toggle" || v == "on" || v == "off")) {
		bool on = L.On(LensIndex(a + ".on"));
		Flip(on, v);
		SetLens(L, a + ".on", on ? 1 : 0);
	} else if (a == "reset") {
		if (v == "all") { ResetLensGroup(L, "dof"); ResetLensGroup(L, "flare"); ResetLensGroup(L, "rain"); }
		else ResetLensGroup(L, v);
	} else if (a == "preset" && t.size() > 4) ApplyLook(L, v, w);
	else if (a == "rain" && v == "clear") {}
	else if (a == "rain" && v == "preview") {
		bool p = L.rainPreview;
		Flip(p, w);
		L.rainPreview = p;
		if (p) { SetLens(L, "dof.debug", 0); SetLens(L, "flare.debug", 0); }
	} else if (a == "iris" && v == "mask" && t.size() > 4) {
		L.irisMask = w;
		SetLens(L, "dof.shape", 5);
	} else handled = false;
	if (handled) Settle(L);
	return handled;
}

bool Viewmodel(Cfg& c, const std::vector<std::string>& t) {
	Cfg::Viewmodel& v = c.viewmodel;
	const std::string& a = t.size() > 1 ? t[1] : std::string();
	if (a == "reset") {
		const bool fovOn = v.camFovOn;
		const float fov = v.camFov;
		v = g_defaults.viewmodel;
		v.camFovOn = fovOn;
		v.camFov = fov;
		v.isDefault = !fovOn;
		return true;
	}
	if (a == "enabled" && t.size() > 2) { v.perPlayer = t[2] != "1"; v.isDefault = false; return true; }
	// set <x> <y> <z> <fov> <left>: "*" leaves a field alone.
	if (a == "set" && t.size() > 6) {
		if (t[2] != "*") v.x = Clamp(Num(t[2]), -25, 25);
		if (t[3] != "*") v.y = Clamp(Num(t[3]), -25, 25);
		if (t[4] != "*") v.z = Clamp(Num(t[4]), -25, 25);
		if (t[5] != "*") v.fov = std::round(Clamp(Num(t[5]), 5, 140));
		if (t[6] != "*") v.leftHanded = t[6] == "1";
		v.isDefault = false;
		return true;
	}
	return false;
}

} // namespace

void InitConfigCamera(Model& m) {
	Cfg c;

	// The values a Reset leaves.
	c.smoothView.breathX = c.smoothView.breathY = 1.0f;
	c.smoothView.standAmp = 0.2f;
	c.smoothView.walkAmp = 0.4f;
	c.smoothView.runAmp = 0.8f;
	c.smoothView.tilt = 15.0f;
	c.smoothView.tiltSpeed = 5.0f;
	c.smoothView.tiltEnabled = true;
	c.smoothView.healthSway = true;
	c.smoothView.falling = c.smoothView.jumping = true;
	c.handheld.centerLock = 100.0f;
	c.handheld.tilt = 100.0f;
	c.handheld.variance = 40.0f;
	c.handheld.speed = 100.0f;
	c.handheld.regrip = 100.0f;
	c.handheld.period = 12.0f;
	c.handheld.idle = "THE_ZEEK_2D";
	c.handheld.walk = "WALK_TO_THE_STORE";
	c.handheld.run = "HANDYCAM_RUN";
	c.recoil.amount = 100.0f;
	c.recoil.punch = 100.0f;
	c.recoil.rotation = 100.0f;
	c.recoil.snap = 100.0f;
	c.recoil.recovery = 100.0f;
	c.recoil.camRot = 20.0f;
	c.recoil.camPos = 20.0f;
	c.recoil.camRoll = 15.0f;
	c.recoil.live = "weapon_ak47";
	c.recoil.liveType = "rifle";
	c.recoil.liveSlot = "primary";
	SetPivotDefaults(c.recoil.pivot);
	// WeaponBob.h's defaults.
	c.bob.amount = 98.0f;
	c.bob.sway = c.bob.tilt = 31.0f;
	c.bob.rate = 88.0f;
	c.bob.lookSway = c.bob.inertia = c.bob.idle = 150.0f;
	c.bob.stepSync = 60.0f;
	c.bob.cameraShare = 21.0f;
	SetPivotDefaults(c.bob.pivot);
	for (int i = 0; i < kLensCount; ++i) SetLens(c.lens, kLens[i].key, kLens[i].def);
	Settle(c.lens);
	c.keepCamera = true;
	g_defaults = c;
	g_overrides.clear();
	SettleRecoilScope(c.recoil);

	// The boards: Smooth view and Handheld camera on and tuned, the rest off, the shot at 100 degrees.
	c.smoothView.on = true;
	c.smoothView.isDefault = false;
	c.handheld.on = true;
	c.handheld.centerLockOn = true;
	c.handheld.drift = 35.0f;
	c.handheld.curve = 75.0f;
	c.handheld.isDefault = false;
	c.viewmodel.camFovOn = true;
	c.viewmodel.camFov = 100.0f;
	c.viewmodel.isDefault = false;
	c.recoil.presets.push_back({ "Heavy rifle", "type", "rifle" });
	c.recoil.presets.push_back({ "Light pistol", "slot", "secondary" });
	m.configCamera = c;
}

bool SimulateConfigCamera(Model& m, const std::string& line) {
	const std::vector<std::string> t = Tokens(line);
	if (t.empty()) return false;
	Cfg& c = m.configCamera;
	if (t[0] == "mirv_fov" && t.size() > 1) {
		if (t[1] == "default") { c.viewmodel.camFovOn = false; c.viewmodel.camFov = 90.0f; }
		else { c.viewmodel.camFovOn = true; c.viewmodel.camFov = std::round(Clamp(Num(t[1]), 5, 170)); }
		c.viewmodel.isDefault = false;
		return true;
	}
	if (t[0] == "mirv_viewmodel") return Viewmodel(c, t);
	if (t[0] != "mirv_filmmaker" || t.size() < 2) return false;
	const std::string& sub = t[1];
	if (sub == "smoothview") return SmoothView(c, t);
	if (sub == "fisheye") {
		Flip(c.smoothView.fisheye, t.size() > 2 ? t[2] : "toggle");
		c.smoothView.isDefault = false;
		return true;
	}
	if (sub == "handheld") return Handheld(c, t);
	if (sub == "weaponrecoil") return Recoil(c, t);
	if (sub == "weaponbob") return Bob(c, t);
	if (sub == "pivot") return Pivot(c, t);
	if (sub == "pivotorb") return PivotOrb(c, t);
	if (sub == "lens") return Lens(c, t);
	if (sub == "effects" && t.size() > 3 && t[3] == "camera" && t[2] == "keep") { c.keepCamera = t.size() > 4 ? t[4] != "off" : true; return true; }
	if (sub == "effects" && t.size() > 3 && t[2] == "reset" && t[3] == "camera") { ResetAll(c); return true; }
	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
