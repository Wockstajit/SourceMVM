// Config › Effects stand-ins: a demo with the particle packs on (Modern tracers and muzzle flashes, the
// Insurgency impacts and HE blast), red T smoke, no world tint and no world effect, and a simulator that
// applies every console line the Effects section queues: `mirv_filmmaker fx ...`, `mirv_colors smokes`,
// `mirv_filmmaker world smoke appearance ...`, `mirv_filmmaker world modulate ...`,
// `mirv_filmmaker worldwarp ...` and `mirv_filmmaker effects reset effects`. Ranges and presets are the
// engine's (SmokeAppearanceMath.h, WorldWarp.cpp, WorldWarpMath.h PresetFor).
//
// `mirv_filmmaker effects keep effects` is taken by the Look stand-in, which sets the switch on both
// models.

#include "Standins.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using M = EffectsModel;

// Splits a console line on spaces. A trailing "quiet" is dropped.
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
	if (!out.empty() && out.back() == "quiet") out.pop_back();
	return out;
}

float Num(const std::string& s) { return (float)std::atof(s.c_str()); }
bool On(const std::string& s) { return s == "on" || s == "1" || s == "true"; }

int Category(const std::string& word) {
	for (int i = 0; i < M::FxCategoryCount; ++i)
		if (word == M::FxWord(i)) return i;
	return -1;
}

// ParticleFx ModeSupported: Modern only where the MW pack ships assets.
bool ModernSupported(int cat) { return cat == M::Tracers || cat == M::WeaponFx || cat == M::Explosions; }

void ResetParticles(M& e) {
	for (int i = 0; i < M::FxCategoryCount; ++i) e.fxMode[i] = M::FxOff;
	e.moneyShot = false;
	e.flashBlind = true;
	e.fxOn = false;
	e.mollyLights = e.flashLights = e.heLights = false;
}

void ResetSmokeLook(M& e) {
	const M d;
	e.smokeLook = false;
	e.smokeDensity = d.smokeDensity; e.smokeWispy = d.smokeWispy; e.smokeNoise = d.smokeNoise;
	e.smokeScaleLow = d.smokeScaleLow; e.smokeStrengthLow = d.smokeStrengthLow;
	e.smokeScaleHigh = d.smokeScaleHigh; e.smokeStrengthHigh = d.smokeStrengthHigh;
	e.smokeSpeed = d.smokeSpeed; e.smokeBoil = d.smokeBoil; e.smokeRayStep = d.smokeRayStep;
	e.smokeSpread = d.smokeSpread; e.smokeResolution = d.smokeResolution;
	e.smokeVoxelSize = 640.0f * e.smokeSpread / e.smokeResolution;
}

void ResetTint(M& e) {
	e.tintOn = false;
	e.tintRgb[0] = e.tintRgb[1] = e.tintRgb[2] = 255;
	e.tintStrength = 1.0f;
}

// One smoke appearance value, clamped to the engine's range (SmokeAppearanceMath.h Controls).
bool SetSmoke(M& e, const std::string& key, float v) {
	struct Ctl { const char* name; float M::* member; float lo, hi; };
	static const Ctl ctls[] = {
		{ "density", &M::smokeDensity, 0, 20 }, { "wispy", &M::smokeWispy, 0, 1 }, { "speed", &M::smokeSpeed, 0, 10 },
		{ "scale_low", &M::smokeScaleLow, 0.05f, 20 }, { "scale_high", &M::smokeScaleHigh, 0.05f, 20 },
		{ "strength_low", &M::smokeStrengthLow, 0, 1 }, { "strength_high", &M::smokeStrengthHigh, 0, 1 },
		{ "noise", &M::smokeNoise, 0, 20 }, { "boil", &M::smokeBoil, -1, 1 }, { "ray_step", &M::smokeRayStep, 0.5f, 20 },
		{ "spread", &M::smokeSpread, 0.25f, 2 }, { "resolution", &M::smokeResolution, 4, 64 },
	};
	if (key == "voxel_size") {
		if (!(v > 0.0f)) return true;
		e.smokeResolution = std::round(std::clamp(640.0f * e.smokeSpread / v, 4.0f, 64.0f));
	} else {
		const Ctl* hit = nullptr;
		for (const Ctl& c : ctls)
			if (key == c.name) hit = &c;
		if (!hit) return false;
		e.*(hit->member) = std::clamp(v, hit->lo, hit->hi);
		if (key == "resolution") e.smokeResolution = std::round(e.smokeResolution);
	}
	e.smokeLook = true;
	e.smokeLookReady = true;
	e.smokeVoxelSize = 640.0f * e.smokeSpread / e.smokeResolution;
	return true;
}

// WorldWarpMath.h PresetFor: the mode with its preset values; the scene origin stays.
void WarpPreset(M::WorldWarp& w, int mode) {
	const bool keep = w.useSceneOrigin;
	const float o[3] = { w.origin[0], w.origin[1], w.origin[2] };
	w = M::WorldWarp();
	w.mode = mode;
	w.on = mode != M::WarpOff;
	if (mode == M::Inception) { w.horizonBend = 1.35f; w.horizonFlatRadius = 320.0f; w.horizonCurve = 2.15f; }
	else if (mode == M::RollingHorizon) { w.horizonBend = 0.75f; w.horizonFlatRadius = 300.0f; w.horizonCurve = 2.0f; }
	else if (mode == M::WorldFold) w.foldAngle = 78.0f;
	w.useSceneOrigin = keep;
	for (int i = 0; i < 3; ++i) w.origin[i] = o[i];
}

int WarpMode(const std::string& word) {
	for (int i = 0; i < M::WarpModeCount; ++i)
		if (word == M::WarpWord(i)) return i;
	return -1;
}

// WorldWarp_RunCommand `set`: the engine's clamps.
bool WarpSet(M::WorldWarp& w, const std::string& k, float v) {
	struct Key { const char* name; float M::WorldWarp::* member; float lo, hi; };
	static const Key keys[] = {
		{ "planetScale", &M::WorldWarp::planetScale, 0.25f, 3.0f }, { "planetSpin", &M::WorldWarp::planetSpin, -180, 180 },
		{ "planetTilt", &M::WorldWarp::planetTilt, -60, 60 }, { "planetConformal", &M::WorldWarp::planetConformal, 0, 1 },
		{ "planetRimSoftness", &M::WorldWarp::planetRimSoftness, 0, 1 }, { "horizonBend", &M::WorldWarp::horizonBend, -2.5f, 2.5f },
		{ "horizonFlatRadius", &M::WorldWarp::horizonFlatRadius, 0, 2500 }, { "horizonCurve", &M::WorldWarp::horizonCurve, 1.1f, 3.5f },
		{ "waveHeight", &M::WorldWarp::waveHeight, 0, 600 }, { "waveLength", &M::WorldWarp::waveLength, 64, 4000 },
		{ "waveSpeed", &M::WorldWarp::waveSpeed, -20, 20 }, { "waveDirection", &M::WorldWarp::waveDirection, 0, 360 },
		{ "waveFlatRadius", &M::WorldWarp::waveFlatRadius, 0, 1500 }, { "foldAngle", &M::WorldWarp::foldAngle, -180, 180 },
		{ "foldAxisYaw", &M::WorldWarp::foldAxisYaw, 0, 360 }, { "foldOffset", &M::WorldWarp::foldOffset, -2500, 2500 },
		{ "foldSoftness", &M::WorldWarp::foldSoftness, 0, 1000 },
	};
	if (k == "waveRadial") { w.waveRadial = v > 0.5f; return true; }
	if (k == "foldFlipSide") { w.foldFlipSide = v > 0.5f; return true; }
	if (k == "useSceneOrigin") { w.useSceneOrigin = v > 0.5f; return true; }
	for (const Key& key : keys)
		if (k == key.name) { w.*(key.member) = std::clamp(v, key.lo, key.hi); return true; }
	return true;   // the engine warns about an unknown key; the line is still this surface's
}

} // namespace

void InitEffects(Model& m) {
	M& e = m.effects;
	e = M();
	e.fxOn = true;
	e.fxReady = true;
	e.fxMode[M::Impacts] = M::FxOn;
	e.fxMode[M::Tracers] = M::FxModern;
	e.fxMode[M::WeaponFx] = M::FxModern;
	e.fxMode[M::Explosions] = M::FxOn;
	e.fxMode[M::Molotov] = M::FxOn;
	e.mollyLights = true;
	e.smokeT = "red";
	e.smokeCt = "default";
	e.sunTint[0] = 255; e.sunTint[1] = 180; e.sunTint[2] = 120;
	e.keepEffects = true;
}

bool SimulateEffects(Model& m, const std::string& line) {
	const std::vector<std::string> t = Words(line);
	if (t.size() < 2) return false;
	M& e = m.effects;

	// mirv_colors smokes t|ct <name | r g b>
	if (t[0] == "mirv_colors") {
		if (t.size() < 4 || t[1] != "smokes" || (t[2] != "t" && t[2] != "ct")) return false;
		std::string value = t[3];
		if (t.size() >= 6) value = t[3] + " " + t[4] + " " + t[5];
		(t[2] == "t" ? e.smokeT : e.smokeCt) = value;
		return true;
	}
	if (t[0] != "mirv_filmmaker") return false;
	const std::string& sub = t[1];

	if (sub == "fx" && t.size() >= 3) {
		const std::string& op = t[2];
		if (op == "on" || op == "off") { e.fxOn = op == "on"; return true; }
		if (op == "set" && t.size() >= 5) {
			const int cat = Category(t[3]);
			if (cat < 0) return true;
			int mode = t[4] == "off" ? M::FxOff : (t[4] == "modern" ? M::FxModern : M::FxOn);
			if (mode == M::FxModern && !ModernSupported(cat)) mode = M::FxOn;
			e.fxMode[cat] = mode;
			if (mode != M::FxOff) e.fxOn = true;   // a non-Off mode switches the master on
			return true;
		}
		if (t.size() >= 4) {
			const bool on = On(t[3]);
			if (op == "moneyshot") { e.moneyShot = on; return true; }
			if (op == "flashblind") { e.flashBlind = on; return true; }
			if (op == "mollylights") { e.mollyLights = on; return true; }
			if (op == "flashlights") { e.flashLights = on; return true; }
			if (op == "helights") { e.heLights = on; return true; }
		}
		return false;
	}

	if (sub == "world" && t.size() >= 4 && t[2] == "smoke" && t[3] == "appearance") {
		if (t.size() == 4) return true;
		const std::string& key = t[4];
		if (key == "reset") { ResetSmokeLook(e); return true; }
		if (key == "toggle") { e.smokeLook = !e.smokeLook; e.smokeLookReady = e.smokeLook; return true; }
		if (key == "on" || key == "off") { e.smokeLook = key == "on"; e.smokeLookReady = e.smokeLook; return true; }
		if (t.size() >= 6) return SetSmoke(e, key, Num(t[5]));
		return false;
	}

	if (sub == "world" && t.size() >= 4 && t[2] == "modulate") {
		const std::string& cat = t[3];
		if (cat == "reset") { ResetTint(e); return true; }
		if (cat == "strength" && t.size() >= 5) { e.tintStrength = std::clamp(Num(t[4]), 0.0f, 1.0f); return true; }
		if (cat == "world" && t.size() >= 7) {
			e.tintOn = true;
			for (int i = 0; i < 3; ++i) e.tintRgb[i] = std::clamp(std::atoi(t[4 + i].c_str()), 0, 255);
			return true;
		}
		if (cat == "props" || cat == "sunclouds" || cat == "effects") return true;   // follow the world colour here
		return false;
	}

	if (sub == "worldwarp" && t.size() >= 3) {
		M::WorldWarp& w = e.warp;
		const std::string& op = t[2];
		if (op == "off") { w.on = false; w.mode = M::WarpOff; return true; }
		if (op == "reset") { w = M::WorldWarp(); return true; }
		if ((op == "mode" || op == "preset") && t.size() >= 4) {
			const int mode = WarpMode(t[3]);
			if (mode < 0) return true;
			const bool preset = op == "preset" || (t.size() >= 5 && t[4] == "preset");
			if (preset) WarpPreset(w, mode);
			else { w.mode = mode; w.on = mode != M::WarpOff; }
			return true;
		}
		if (op == "set" && t.size() >= 5) return WarpSet(w, t[3], Num(t[4]));
		if (op == "origin" && t.size() >= 4) {
			if (t[3] == "camera" || t[3] == "here") {
				// The camera of the boards' shot on de_mirage.
				w.useSceneOrigin = true;
				w.origin[0] = -312.0f; w.origin[1] = -1402.0f; w.origin[2] = -104.0f;
			} else if (t[3] == "clear" || t[3] == "off") {
				w.useSceneOrigin = false;
			} else if (t.size() >= 6) {
				w.useSceneOrigin = true;
				for (int i = 0; i < 3; ++i) w.origin[i] = Num(t[3 + i]);
			}
			return true;
		}
		return false;
	}

	// The tab's footer: the same lines EffectsPersistence runs for the effects group.
	if (sub == "effects" && t.size() >= 4 && t[2] == "reset" && t[3] == "effects") {
		ResetParticles(e);
		e.smokeT = e.smokeCt = "default";
		ResetSmokeLook(e);
		ResetTint(e);
		return true;
	}
	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
