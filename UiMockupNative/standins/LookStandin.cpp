// Config › Look stand-ins: de_mirage at dusk (the procedural sky low and warm, a thin height fog with
// light shafts, a light grade, clear weather), a saved scene preset, CS2's sun tinted orange, two
// imported skyboxes and two Event FX presets. The simulator applies every console line the Look
// section queues (`mirv_filmmaker environment ...`, `world ...`, `eventfx ...`, `props wind`,
// `effects keep effects`, `mirv_sky ...`), so a control in the browser changes what it shows the way
// the game would. Lines the scene cards share (`props clear`, `altenv reset`, `mirv_relight ...`) are
// applied to this model too and then passed on, so the Scene objects stand-in sees them as well.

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

using L = LookModel;

// ---------------------------------------------------------------------------------------------- parsing

// Splits a console line on spaces; a double-quoted run is one token. A trailing "quiet" is dropped.
std::vector<std::string> Tokens(const std::string& line) {
	std::vector<std::string> out;
	size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && line[i] == ' ') ++i;
		if (i >= line.size()) break;
		std::string tok;
		if (line[i] == '"') {
			++i;
			while (i < line.size() && line[i] != '"') tok += line[i++];
			if (i < line.size()) ++i;
		} else
			while (i < line.size() && line[i] != ' ') tok += line[i++];
		out.push_back(tok);
	}
	if (!out.empty() && out.back() == "quiet") out.pop_back();
	return out;
}

float Num(const std::string& s) { return (float)std::atof(s.c_str()); }
int Int(const std::string& s) { return (int)std::lround(std::atof(s.c_str())); }
bool OnWord(const std::string& s) { return s == "on" || s == "1" || s == "true"; }

int KeyIndex(const std::string& key) {
	for (int k = 0; k < L::Count; ++k)
		if (key == L::KeyName(k)) return k;
	return -1;
}

// ---------------------------------------------------------------------------------------------- defaults

// The shipped climate defaults (Environment/EnvironmentClimateMath.h CL_DEFAULT) for the keys the
// model carries; a key not listed defaults to 0.
struct Default { const char* key; float v; };
const Default kDefaults[] = {
	{ "stormInterval", 9 }, { "stormStrength", 2 }, { "stormRadius", 1600 },
	{ "coverage", 0.55f }, { "density", 0.65f }, { "cloudBase", 1800 }, { "windSpeed", 25 }, { "cloudRain", 1 },
	{ "sunElevation", 34.82f }, { "moonElevation", -30 }, { "timeOfDay", 15.25f }, { "sunPath", 68.68f }, { "sunHeight", 60 },
	{ "sunPower", 1 }, { "haze", 0.4f }, { "stars", 0.3f }, { "sunColorR", 1 }, { "sunColorG", 1 }, { "sunColorB", 1 },
	{ "moon", 1 }, { "moonPhase", 0.5f }, { "moonSize", 1.5f }, { "moonColorR", 0.75f }, { "moonColorG", 0.85f }, { "moonColorB", 1 },
	{ "autoExposure", 1 }, { "mapLightPower", 1 }, { "ambient", 1 }, { "playerFill", 1.8f }, { "fillLights", 1 }, { "bounce", 1 },
	{ "bounceSteps", 1 }, { "contactShadows", 1 }, { "ao", 1 }, { "skyOcclusion", 1 }, { "sunAngle", 0.53f }, { "lampAngle", 1 },
	{ "shadowSoftness", 1 },
	{ "fogHeight", 320 }, { "fogNoise", 0.4f }, { "fogRange", 4000 }, { "fogLightIntensity", 1 }, { "scatter", 0.45f }, { "lightShafts", 1 },
	{ "groundFogCoverage", 0.85f }, { "groundFogHeight", 56 }, { "groundFogSoftness", 0.35f }, { "groundFogWispSize", 36 },
	{ "groundFogStreak", 0.2f }, { "groundFogDetail", 0.6f }, { "groundFogBillowSize", 220 },
	{ "groundFogColorR", 0.93f }, { "groundFogColorG", 0.91f }, { "groundFogColorB", 0.87f },
	{ "groundFogSun", 1 }, { "groundFogShade", 1 }, { "groundFogShadows", 1 },
	{ "groundFogShadeR", 1 }, { "groundFogShadeG", 1 }, { "groundFogShadeB", 1 },
	{ "groundFogFlow", 1 }, { "groundFogPushSize", 0.55f }, { "groundFogRecovery", 8 }, { "groundFogSwirl", 0.8f },
	{ "groundFogWind", 12 }, { "groundFogWindAngle", 30 }, { "groundFogChurn", 1 },
	{ "saturation", 1 }, { "contrast", 1 },
	{ "snowDepth", 0.5f }, { "snowProps", 1 }, { "sandDepth", 0.5f }, { "sandProps", 1 }, { "sandHarmonize", 1 },
	{ "ripple", 0.35f }, { "reflectionRoughness", 0.35f }, { "rainTexture", 1 }, { "particleDetail", 1 }, { "turbulence", 1 },
	{ "gustDensity", 1 }, { "gustHeight", 1 }, { "gustWisps", 1 }, { "gustFloor", 1 },
	{ "particleOpacity", 0.65f }, { "softness", 8 }, { "streak", 12 }, { "particleLight", 0.4f }, { "maskScale", 0.02f },
};

void DefaultClimate(L& m) {
	for (int k = 0; k < L::Count; ++k) {
		m.v[k] = 0.0f;
		m.hasHeld[k] = false;
		m.held[k] = 0.0f;
	}
	for (const Default& d : kDefaults) {
		const int k = KeyIndex(d.key);
		if (k >= 0) m.v[k] = d.v;
	}
	m.exposure = 1.0f;
	m.tint[0] = m.tint[1] = m.tint[2] = 1.0f;
	m.fogColor[0] = 0.45f; m.fogColor[1] = 0.5f; m.fogColor[2] = 0.6f;
	m.weather = L::Weather();
	m.heldWeatherType = 0;
}

void SetKey(L& m, const char* key, float v) {
	const int k = KeyIndex(key);
	if (k >= 0) { m.v[k] = v; m.hasHeld[k] = false; }
}

// ---------------------------------------------------------------------------------------------- environment

const char* const kWeatherWords[8] = { "clear", "rain", "snow", "ash", "embers", "motes", "smoke", "sand" };

// `weather <word>`: the particles and the ground they leave, as the backend's weather presets do.
void ApplyWeather(L& m, const std::string& word) {
	int type = 0;
	for (int i = 0; i < 8; ++i)
		if (word == kWeatherWords[i]) type = i;
	if (word == "sandstorm") type = 7;
	m.weather.type = type;
	m.heldWeatherType = 0;
	if (type != 0 && m.weather.count <= 0) m.weather.count = 1800;
	SetKey(m, "wet", type == 1 ? 1.0f : 0.0f);
	SetKey(m, "snow", type == 2 ? 1.0f : 0.0f);
	SetKey(m, "sand", type == 7 ? 1.0f : 0.0f);
	SetKey(m, "gusts", word == "sandstorm" ? 1.0f : m.v[L::Gusts]);
}

// `look <word>`: the five starting looks.
void ApplyLook(L& m, const std::string& word) {
	SetKey(m, "sky", 1); SetKey(m, "clouds", 1); SetKey(m, "relighting", 1);
	if (word == "storm") {
		ApplyWeather(m, "rain");
		SetKey(m, "storm", 1); SetKey(m, "coverage", 0.92f); SetKey(m, "timeOfDay", 16.5f); SetKey(m, "fogDensity", 0.02f);
		SetKey(m, "puddles", 1); SetKey(m, "saturation", 0.85f);
	} else if (word == "winter") {
		ApplyWeather(m, "snow");
		SetKey(m, "coverage", 0.8f); SetKey(m, "timeOfDay", 11.0f); SetKey(m, "fogDensity", 0.015f); SetKey(m, "saturation", 0.8f);
	} else if (word == "sunset") {
		ApplyWeather(m, "clear");
		SetKey(m, "timeOfDay", 18.9f); SetKey(m, "coverage", 0.4f); SetKey(m, "haze", 0.65f); SetKey(m, "bloom", 0.3f);
	} else if (word == "night") {
		ApplyWeather(m, "clear");
		SetKey(m, "timeOfDay", 23.0f); SetKey(m, "stars", 0.9f); SetKey(m, "moon", 1); SetKey(m, "coverage", 0.3f);
	} else if (word == "sandstorm") {
		ApplyWeather(m, "sandstorm");
		SetKey(m, "fogDensity", 0.04f); SetKey(m, "haze", 0.9f); SetKey(m, "timeOfDay", 14.0f);
	}
}

bool SceneSet(L& m, const std::string& key, float v) {
	if (key == "exposure") m.exposure = v;
	else if (key == "tintR") m.tint[0] = v;
	else if (key == "tintG") m.tint[1] = v;
	else if (key == "tintB") m.tint[2] = v;
	else if (key == "fogR") m.fogColor[0] = v;
	else if (key == "fogG") m.fogColor[1] = v;
	else if (key == "fogB") m.fogColor[2] = v;
	else return false;
	return true;
}

bool Environment(Model& model, const std::vector<std::string>& t) {
	L& m = model.look;
	if (t.size() < 3) return false;
	const std::string& verb = t[2];
	if (verb == "climate") {
		for (size_t i = 3; i + 1 < t.size(); i += 2) {
			SetKey(m, t[i].c_str(), Num(t[i + 1]));
			if (t[i] == "enabled") m.sceneOn = Num(t[i + 1]) > 0.5f;
		}
		if (m.sceneOn && m.sceneMap.empty()) m.sceneMap = m.envMap;
	} else if (verb == "set") {
		for (size_t i = 3; i + 1 < t.size(); i += 2)
			if (!SceneSet(m, t[i], Num(t[i + 1]))) SetKey(m, t[i].c_str(), Num(t[i + 1]));
	} else if (verb == "pass-off") {
		for (size_t i = 3; i + 1 < t.size(); i += 2) {
			if (t[i] == "weatherType") {
				if (m.weather.type != 0) m.heldWeatherType = m.weather.type;
				m.weather.type = Int(t[i + 1]);
				continue;
			}
			const int k = KeyIndex(t[i]);
			if (k < 0) continue;
			if (m.v[k] != Num(t[i + 1])) { m.held[k] = m.v[k]; m.hasHeld[k] = true; }
			m.v[k] = Num(t[i + 1]);
		}
	} else if (verb == "off") {
		m.sceneOn = false;
		m.v[L::Enabled] = 0.0f;
	} else if (verb == "weather") {
		const std::string what = t.size() > 3 ? t[3] : "";
		if (what == "clear") { m.weather.type = 0; m.heldWeatherType = 0; }
		else if (what == "set" && t.size() > 5) {
			const std::string& f = t[4];
			const float v = Num(t[5]);
			if (f == "type") { m.weather.type = Int(t[5]); if (m.weather.type) m.heldWeatherType = 0; }
			else if (f == "count") m.weather.count = Int(t[5]);
			else if (f == "speed") m.weather.speed = v;
			else if (f == "size") m.weather.size = v;
			else if (f == "windX") m.weather.windX = v;
			else if (f == "windY") m.weather.windY = v;
			else if (f == "radius") m.weather.radius = v;
			else if (f == "height") m.weather.height = v;
		} else if (what == "wind" && t.size() > 5) {
			const float speed = Num(t[4]), dir = Num(t[5]) * 3.14159265f / 180.0f;
			m.weather.windX = std::round(speed * std::cos(dir) * 10.0f) / 10.0f;
			m.weather.windY = std::round(speed * std::sin(dir) * 10.0f) / 10.0f;
		} else ApplyWeather(m, what);
	} else if (verb == "look" && t.size() > 3) {
		ApplyLook(m, t[3]);
		m.sceneOn = true;
		m.v[L::Enabled] = 1.0f;
	} else if (verb == "save" && t.size() > 3) {
		if (std::find(m.presets.begin(), m.presets.end(), t[3]) == m.presets.end()) m.presets.push_back(t[3]);
		std::sort(m.presets.begin(), m.presets.end());
		m.presetSaved = t[3];
		m.presetDirty = false;
		m.message = "Saved " + t[3];
		return true;
	} else if (verb == "load" && t.size() > 3) {
		m.presetSaved = t[3];
		m.presetDirty = false;
		m.message = "Loaded " + t[3];
		return true;
	} else if (verb == "delete" && t.size() > 3) {
		m.presets.erase(std::remove(m.presets.begin(), m.presets.end(), t[3]), m.presets.end());
		if (m.presetSaved == t[3]) m.presetSaved.clear();
		m.message = "Deleted " + t[3];
		return true;
	} else if (verb == "rescan") {
		m.message = "Found " + std::to_string(m.presets.size()) + " presets";
		return true;
	} else if (verb == "reload-geometry") {
		m.message = "Reloaded de_mirage geometry";
		return true;
	} else if (verb == "storm-center") {
		m.message = "Storm cell moved to the camera";
	} else if (verb == "groundfog-view") {
		m.groundFogView = !m.groundFogView;
		return true;
	} else if (verb == "reset" && t.size() > 3 && t[3] == "environment") {
		DefaultClimate(m);
		m.sceneOn = false;
		m.sceneMap.clear();
		m.presetSaved.clear();
		m.objectCount = m.objectsEnabled = 0;
		m.message.clear();
		m.presetDirty = false;
		return true;
	} else
		return false; // the scene objects' lines (add, select, move, ...)
	m.presetDirty = true;
	return true;
}

// ---------------------------------------------------------------------------------------------- world

bool World(L& m, const std::vector<std::string>& t) {
	if (t.size() < 3) return false;
	const std::string& what = t[2];
	const std::string a = t.size() > 3 ? t[3] : "";
	const std::string b = t.size() > 4 ? t[4] : "";
	if (what == "light") {
		if (a == "amount") m.lightAmount = Num(b);
		else if (a == "yaw") m.sunYaw = Num(b);
		else if (a == "pitch") m.sunPitch = Num(b);
		else if (a == "tint" && t.size() > 6) { m.lightRgb[0] = Int(t[4]); m.lightRgb[1] = Int(t[5]); m.lightRgb[2] = Int(t[6]); }
		else if (a == "mode") m.lightUniform = b == "uniform";
		else if (a == "enabled") m.engineLights = !m.engineLights;
		else if (a == "reset") {
			m.lightAmount = 1.0f; m.lightRgb[0] = m.lightRgb[1] = m.lightRgb[2] = 255; m.lightUniform = true;
			m.sunYaw = 0.0f; m.sunPitch = 0.0f; m.engineLights = true;
		} else return false;
	} else if (what == "exposure") {
		if (a == "auto") m.exposurePinned = -1.0f;
		else if (a == "adapt") m.exposureAdapt = OnWord(b);
		else if (a == "speed") m.exposureSpeed = Num(b);
		else if (a == "compensation") m.exposureComp = Num(b);
		else m.exposurePinned = Num(a);
	} else if (what == "shadows") {
		if (a == "reset") m.bakedShadows = m.dynamicShadows = true;
		else m.bakedShadows = m.dynamicShadows = OnWord(a);
	} else if (what == "bakedshadows") m.bakedShadows = !m.bakedShadows;
	else if (what == "dynamicshadows") m.dynamicShadows = !m.dynamicShadows;
	else if (what == "customshadow") {}
	else if (what == "sun") {
		if (a == "glow_size") m.sunGlowSize = Num(b);
		else if (a == "visible") m.sunVisible = OnWord(b);
		else if (a == "reset") { m.sunGlowSize = 1.0f; m.sunVisible = true; }
		else return false;
	} else if (what == "sky") {
		if (a == "apply") {
			m.skyCurrent = b;
			for (const L::Skybox& s : m.skies) {
				if (s.name == b && !s.builtin) {
					m.rt.hdriProcedural = false;
					m.rt.hdriPreset = "custom";
					m.rt.hdriPath = s.name + ".hdr";
					break;
				}
			}
		} else if (a == "default") {
			m.skyCurrent.clear();
			m.rt.hdriProcedural = true;
			m.rt.hdriPreset = "golden";
			m.rt.hdriPath.clear();
		} else if (a == "delete") {
			m.skies.erase(std::remove_if(m.skies.begin(), m.skies.end(), [&](const L::Skybox& s) { return s.name == b && !s.builtin; }),
				m.skies.end());
			if (m.skyCurrent == b) m.skyCurrent.clear();
		} else return false;
	} else if (what == "skybuild") {
		m.skyBuildMsg = "Pick six faces or one panorama in the file dialog";
	} else if (what == "skyorient") {
		if (a == "yaw") { m.skyYaw = Num(b); m.rt.skyYaw = m.skyYaw; }
		else if (a == "pitch") { m.skyPitch = Num(b); m.rt.skyTilt = m.skyPitch; }
		else if (a == "mirror") { m.skyMirror = OnWord(b); m.rt.skyMirror = m.skyMirror; }
		else if (a == "target" && t.size() > 5) (b == "sky" ? m.skyMoveSky : m.skyMoveFog) = OnWord(t[5]);
		else if (a == "reset") {
			m.skyYaw = m.skyPitch = 0.0f; m.skyMirror = false; m.skyMoveSky = m.skyMoveFog = true;
			m.rt.skyYaw = m.rt.skyTilt = 0.0f; m.rt.skyMirror = false;
		} else return false;
	} else if (what == "clouds") {
		if (a == "density") m.cloudDensity = Num(b);
		else if (a == "size") m.cloudSize = Num(b);
		else if (a == "drift") m.cloudDrift = Num(b);
		else if (a == "brightness") m.cloudBright = Num(b);
		else if (a == "reset") m.cloudDensity = m.cloudSize = m.cloudDrift = m.cloudBright = 1.0f;
		else return false;
	} else
		return false;
	return true;
}

bool Sky(L& m, const std::vector<std::string>& t) {
	if (t.size() < 2) return false;
	if (t[1] == "color") {
		if (t.size() > 2 && t[2] == "default") { m.skyTinted = false; for (int i = 0; i < 3; ++i) m.skyColor[i] = 255; m.skyColor[3] = 255; }
		else if (t.size() > 5) {
			m.skyTinted = true;
			for (int i = 0; i < 4 && 2 + i < (int)t.size(); ++i) m.skyColor[i] = Int(t[2 + i]);
		} else return false;
		return true;
	}
	if (t[1] == "clouds" && t.size() > 3 && t[2] == "color") {
		if (t[3] == "default") { m.cloudTinted = false; for (int i = 0; i < 3; ++i) m.cloudColor[i] = 255; }
		else if (t.size() > 5) { m.cloudTinted = true; for (int i = 0; i < 3; ++i) m.cloudColor[i] = Int(t[3 + i]); }
		else return false;
		return true;
	}
	return false;
}

// ---------------------------------------------------------------------------------------------- ray tracing

bool Rt(L& m, const std::vector<std::string>& t) {
	if (t.size() < 2) return true;
	L::RtLighting& rt = m.rt;
	using R = L::RtLighting;
	const std::string& cmd = t[1];
	const std::string a = t.size() > 2 ? t[2] : "";
	const std::string b = t.size() > 3 ? t[3] : "";
	auto updateDenoiserStatus = [&]() {
		if (rt.engine == "raster_gi") {
			rt.denoiserActive = "svgf_v2";
			rt.denoiserStatus = "Crisp SVGF v2 (Eevee Diffuse-Only)";
			return;
		}
		if (rt.engine == "offline") {
			rt.denoiserActive = "svgf_v2";
			rt.denoiserStatus = "Offline Multi-SPP Accumulation (NLM)";
			return;
		}
		if (rt.denoiserMode == "svgf_v2") {
			rt.denoiserActive = "svgf_v2";
			rt.denoiserStatus = "Crisp SVGF v2 (Manual)";
		} else if (rt.denoiserMode == "fsr_rr") {
			rt.denoiserActive = "svgf_v2";
			rt.denoiserStatus = "Fallback: Crisp SVGF v2 (FSR-RR requires AMD RDNA 4)";
		} else {
			rt.denoiserActive = "dlss_rr";
			rt.denoiserStatus = "Active: DLSS Ray Reconstruction (RTX 5070)";
		}
	};
	auto updateMs = [&]() {
		updateDenoiserStatus();
		if (!rt.Active()) { rt.gpuMs = 0.0f; rt.frameMs = 0.0f; return; }
		if (rt.engine == "raster_gi") rt.gpuMs = (rt.preset == "perf") ? 5.8f : (rt.preset == "high" ? 9.1f : 7.4f);
		else if (rt.engine == "offline") rt.gpuMs = 42.0f;
		else if (rt.engine == "hybrid") {
			float ms = 3.2f;
			if (rt.AnyFeat(R::kFeatDirectShadows)) ms += 2.6f;
			if (rt.HasFeat(R::kFeatRtgi)) ms += 2.8f;
			if (rt.HasFeat(R::kFeatReflections)) ms += 2.4f;
			if (rt.HasFeat(R::kFeatGlass)) ms += 0.9f;
			if (rt.HasFeat(R::kFeatVolumetrics) && rt.fog > 1e-4f) ms += 1.4f;
			if (rt.HasFeat(R::kFeatPost)) ms += 0.6f;
			rt.gpuMs = ms;
		} else {
			rt.gpuMs = (rt.preset == "perf") ? 11.4f : (rt.preset == "high" ? 18.6f : 14.2f);
		}
		rt.frameMs = rt.gpuMs + 0.4f;
	};

	if (cmd == "engine") {
		if (a == "off" || a == "0") {
			rt.engine = "off"; rt.mode = "off"; rt.featureMask = 0u;
		} else if (a == "raster_gi" || a == "eevee" || a == "ev" || a == "raster+gi") {
			rt.engine = "raster_gi"; rt.mode = "full"; rt.featureMask = R::kFeatEeveeDefault;
			if (rt.preset == "offline") rt.preset = "balanced";
		} else if (a == "hybrid") {
			rt.engine = "hybrid"; rt.mode = "full";
			if (rt.featureMask == 0u || rt.featureMask == R::kFeatFullMask) rt.featureMask = R::kFeatHybridDefault;
			if (rt.preset == "offline") rt.preset = "balanced";
		} else if (a == "full" || a == "full_rt" || a == "on") {
			rt.engine = "full"; rt.mode = "full"; rt.featureMask = R::kFeatFullMask;
			if (rt.preset == "offline") rt.preset = "balanced";
		} else if (a == "offline" || a == "cycles" || a == "pathtraced") {
			rt.engine = "offline"; rt.mode = "full"; rt.preset = "offline"; rt.featureMask = R::kFeatFullMask;
		} else return false;
		updateMs();
		return true;
	}
	if (cmd == "mode") {
		if (a == "off" || a == "0") {
			rt.mode = "off"; rt.engine = "off"; rt.featureMask = 0u;
		} else if (a == "full" || a == "on") {
			rt.mode = "full";
			if (rt.engine == "off") { rt.engine = "full"; rt.featureMask = R::kFeatFullMask; }
		} else if (!a.empty()) {
			rt.mode = a;
			if (rt.engine == "off") { rt.engine = "full"; rt.featureMask = R::kFeatFullMask; }
		}
		updateMs();
		return true;
	}
	if (cmd == "preset") {
		if (a == "perf" || a == "balanced" || a == "high" || a == "offline") {
			rt.preset = a;
			if (a == "offline" && rt.Active()) { rt.engine = "offline"; rt.featureMask = R::kFeatFullMask; }
			else if (a != "offline" && rt.engine == "offline") rt.engine = "full";
			updateMs();
			return true;
		}
		return false;
	}
	if (cmd == "feat") {
		unsigned int bits = 0u;
		if (a == "shadows") bits = R::kFeatDirectShadows;
		else if (a == "sun") bits = R::kFeatDirectSun;
		else if (a == "local_lights") bits = R::kFeatLocalLights;
		else if (a == "rtgi" || a == "gi") bits = R::kFeatRtgi;
		else if (a == "reflections" || a == "refl") bits = R::kFeatReflections;
		else if (a == "glass") bits = R::kFeatGlass;
		else if (a == "volumetrics" || a == "fog") bits = R::kFeatVolumetrics;
		else if (a == "sky") bits = R::kFeatSky;
		else if (a == "post" || a == "tonemap") bits = R::kFeatPost;
		else return false;
		const bool enable = (b == "toggle") ? ((rt.featureMask & bits) != bits) : OnWord(b);
		if (enable) rt.featureMask |= bits;
		else rt.featureMask &= ~bits;
		if (rt.engine == "raster_gi" || rt.engine == "full" || rt.engine == "offline") rt.engine = "hybrid";
		else if (rt.engine == "off" && enable) { rt.engine = "hybrid"; rt.mode = "full"; }
		updateMs();
		return true;
	}
	if (cmd == "sharpness") { rt.sharpness = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "denoiser_detail" || cmd == "detail_preserve") { rt.detailPreserve = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "denoiser") {
		if (a == "auto") rt.denoiserMode = "auto";
		else if (a == "dlss" || a == "dlss_rr" || a == "dlss-rr") rt.denoiserMode = "dlss_rr";
		else if (a == "fsr" || a == "fsr_rr" || a == "fsr-rr") rt.denoiserMode = "fsr_rr";
		else if (a == "svgf" || a == "svgf_v2" || a == "svgf2") rt.denoiserMode = "svgf_v2";
		else return false;
		updateMs();
		return true;
	}
	if (cmd == "denoiser_quality") {
		if (a == "dlaa" || a == "native" || a == "quality" || a == "balanced" || a == "performance" || a == "ultra_performance") {
			rt.denoiserQuality = (a == "native") ? "dlaa" : a;
			return true;
		}
		return false;
	}
	if (cmd == "gi_spp") {
		if (a == "auto" || a == "0" || a == "default") {
			rt.giSpp = (rt.preset == "perf") ? 1 : (rt.preset == "high" ? 3 : 2);
		} else {
			rt.giSpp = std::clamp(Int(a), 1, 4);
		}
		return true;
	}
	if (cmd == "hdri") {
		if (a == "golden") {
			rt.hdriProcedural = true; rt.hdriPreset = "golden"; rt.hdriPath.clear();
			rt.timeOfDay = 16.5f; rt.skyClouds = 0.45f; rt.skyHaze = 0.35f;
		} else if (a == "storm") {
			rt.hdriProcedural = true; rt.hdriPreset = "storm"; rt.hdriPath.clear();
			rt.timeOfDay = 17.0f; rt.skyClouds = 0.78f; rt.skyHaze = 0.85f;
		} else if (a == "overcast") {
			rt.hdriProcedural = true; rt.hdriPreset = "overcast"; rt.hdriPath.clear();
			rt.timeOfDay = 14.5f; rt.skyClouds = 0.96f; rt.skyHaze = 1.60f;
		} else if (!a.empty()) {
			rt.hdriProcedural = false; rt.hdriPreset = "custom"; rt.hdriPath = a;
		}
		return true;
	}
	if (cmd == "sky_rot") { rt.skyYaw = Num(a); return true; }
	if (cmd == "sky_tilt") { rt.skyTilt = std::clamp(Num(a), -89.0f, 89.0f); return true; }
	if (cmd == "sky_mirror") { rt.skyMirror = OnWord(a); return true; }
	if (cmd == "sky_clouds") { rt.skyClouds = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "sky_haze") { rt.skyHaze = std::clamp(Num(a), 0.0f, 2.0f); return true; }
	if (cmd == "sky_storm") { rt.skyStorm = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "sky_density") { rt.skyDensity = std::clamp(Num(a), 0.2f, 2.0f); return true; }
	if (cmd == "sky_height") { rt.skyHeight = std::clamp(Num(a), 500.0f, 4000.0f); return true; }
	if (cmd == "sky_wind") { rt.skyWind = std::clamp(Num(a), 0.0f, 60.0f); return true; }
	if (cmd == "sky_wind_dir") { rt.skyWindDir = std::clamp(Num(a), 0.0f, 360.0f); return true; }
	if (cmd == "sky_wisps") { rt.skyWisps = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "sky_contrails") { rt.skyContrails = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "stars") { rt.stars = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "moon") { rt.moon = std::clamp(Num(a), 0.0f, 4.0f); return true; }
	if (cmd == "time") { rt.timeOfDay = std::clamp(Num(a), 0.0f, 24.0f); return true; }
	if (cmd == "sun_path") { rt.sunPath = std::clamp(Num(a), 0.0f, 360.0f); return true; }
	if (cmd == "moon_phase") { rt.moonPhase = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "moon_size") { rt.moonSize = std::clamp(Num(a), 0.25f, 10.0f); return true; }
	if (cmd == "sun_power") { rt.sunPower = std::clamp(Num(a), 0.0f, 8.0f); return true; }
	if (cmd == "sun_angle") { rt.sunAngle = std::clamp(Num(a), 0.0f, 5.0f); return true; }
	if (cmd == "sun_color" && t.size() > 4) {
		rt.sunColor[0] = std::clamp(Num(t[2]), 0.0f, 2.0f);
		rt.sunColor[1] = std::clamp(Num(t[3]), 0.0f, 2.0f);
		rt.sunColor[2] = std::clamp(Num(t[4]), 0.0f, 2.0f);
		return true;
	}
	if (cmd == "map_lights") { rt.mapLightPower = std::clamp(Num(a), 0.0f, 8.0f); return true; }
	if (cmd == "fill_lights") { rt.fillLights = OnWord(a); return true; }
	if (cmd == "gi_bounce" || cmd == "gi_strength") { rt.giBounce = std::clamp(Num(a), 0.0f, 4.0f); return true; }
	if (cmd == "gi_sky") { rt.giSky = std::clamp(Num(a), 0.0f, 2.0f); return true; }
	if (cmd == "player_fill") { rt.playerFill = std::clamp(Num(a), 0.0f, 2.0f); return true; }
	if (cmd == "shadow_softness") { rt.shadowSoftness = std::clamp(Num(a), 0.0f, 4.0f); return true; }
	if (cmd == "lamp_angle") { rt.lampAngle = std::clamp(Num(a), 0.0f, 5.0f); return true; }
	if (cmd == "wetness") { rt.wetness = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "puddles") { rt.puddles = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "rain") { rt.rain = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "rain_engine") { rt.useEngineRain = (a == "engine" || a == "existing" || a == "1"); return true; }
	if (cmd == "fog") { rt.fog = std::clamp(Num(a), 0.0f, 1.0f); updateMs(); return true; }
	if (cmd == "debris") { rt.debris = std::clamp(Num(a), 0.0f, 1.0f); return true; }
	if (cmd == "tonemap") { rt.tonemap = a; return true; }
	if (cmd == "exposure") {
		if (a == "auto") rt.autoExposure = true;
		else { rt.autoExposure = false; rt.exposureEv = std::clamp(Num(a), -12.0f, 12.0f); }
		return true;
	}
	if (cmd == "exposure_bias") { rt.exposureEv = std::clamp(Num(a), -12.0f, 12.0f); return true; }
	if (cmd == "offline_spp") { rt.offlineSpp = std::clamp(Int(a), 1, 64); return true; }
	if (cmd == "progressive") { rt.progressive = OnWord(a); return true; }
	if (cmd == "shutter_subframes") { rt.shutterSubframes = std::clamp(Int(a), 1, 16); return true; }
	if (cmd == "shutter_angle") { rt.shutterAngle = std::clamp(Num(a), 0.0f, 360.0f); return true; }
	if (cmd == "shutter_kernel") { rt.shutterKernel = a; return true; }
	if (cmd == "reload_shaders") { m.message = "Reloaded SM 6.5 RT shaders"; return true; }
	if (cmd == "status") return true;
	return false;
}

// ---------------------------------------------------------------------------------------------- event fx

L::EventFx::Preset* Preset(L& m, int id) {
	for (L::EventFx::Preset& p : m.eventFx.presets)
		if (p.id == id) return &p;
	return nullptr;
}

int NextEventId(const L& m) {
	int next = 1;
	for (const L::EventFx::Preset& p : m.eventFx.presets) next = std::max(next, p.id + 1);
	return next;
}

bool EventFx(L& m, const std::vector<std::string>& t) {
	if (t.size() < 3) return false;
	L::EventFx& fx = m.eventFx;
	const std::string& verb = t[2];
	const int id = t.size() > 3 ? Int(t[3]) : 0;
	if (verb == "toggle") fx.on = !fx.on;
	else if (verb == "reset") { fx.on = false; fx.presets.clear(); fx.selected = 0; }
	else if (verb == "select") fx.selected = id;
	else if (verb == "enable" && t.size() > 4) { if (L::EventFx::Preset* p = Preset(m, id)) p->enabled = Int(t[4]) != 0; }
	else if (verb == "addfrom") {
		L::EventFx::Preset p;
		p.id = NextEventId(m);
		p.name = "New effect";
		p.trigger = "kill";
		p.where = "event";
		for (const L::EventFx::Template& tp : fx.templates)
			if (tp.id == id) { p.name = tp.name; p.trigger = tp.trigger; }
		if (id != 0) p.effects[0] = "he";
		fx.presets.push_back(p);
		fx.selected = p.id;
		fx.on = true;
	} else if (verb == "remove") {
		fx.presets.erase(std::remove_if(fx.presets.begin(), fx.presets.end(), [&](const L::EventFx::Preset& p) { return p.id == id; }),
			fx.presets.end());
		if (fx.selected == id) fx.selected = fx.presets.empty() ? 0 : fx.presets.front().id;
	} else if (verb == "test" || verb == "goto") { if (L::EventFx::Preset* p = Preset(m, id)) p->played = true; }
	else if (verb == "set" && t.size() > 5) {
		L::EventFx::Preset* p = Preset(m, id);
		if (!p) return true;
		const std::string& f = t[4];
		const std::string& v = t[5];
		if (f == "spot" || (f == "where" && v == "spot")) { p->where = "spot"; p->played = true; }
		else if (f == "where") p->where = v;
		else if (f == "trigger") p->trigger = v;
		else if (f.size() == 7 && f.compare(0, 6, "effect") == 0 && f[6] >= '0' && f[6] <= '2') p->effects[f[6] - '0'] = v == "-" ? "" : v;
		else if (f == "lift") p->lift = Num(v);
		else if (f == "delay") p->delay = Num(v);
		else if (f == "spread") p->spread = Num(v);
		else if (f == "life") p->life = Num(v);
		else if (f == "copies") p->copies = std::max(1, Int(v));
		else if (f == "shake") p->shake = Num(v);
		else if (f == "shakeSpeed") p->shakeSpeed = Num(v);
		else if (f == "shakeLength") p->shakeLength = Num(v);
		else if (f == "lightBurst") p->lightBurst = Int(v) != 0;
		else if (f == "lightFlash") p->lightFlash = Int(v) != 0;
	} else
		return false;
	return true;
}

} // namespace

// ---------------------------------------------------------------------------------------------- init

void InitLook(Model& model) {
	L m;
	DefaultClimate(m);

	// de_mirage at dusk: the procedural sky with the sun low in the west, thin cloud, a warm haze, a
	// light height fog with shafts, and a soft grade.
	m.sceneOn = true;
	m.v[L::Enabled] = 1.0f;
	m.sceneMap = "de_mirage";
	m.envMap = "de_mirage";
	const Default dusk[] = {
		{ "sky", 1 }, { "clouds", 1 }, { "relighting", 1 }, { "timeOfDay", 18.6f }, { "sunElevation", 6.5f }, { "sunPath", 72 },
		{ "sunPower", 1.15f }, { "haze", 0.62f }, { "coverage", 0.38f }, { "density", 0.55f }, { "windSpeed", 18 },
		{ "sunColorR", 1 }, { "sunColorG", 0.78f }, { "sunColorB", 0.55f },
		{ "fogDensity", 0.012f }, { "fogHeight", 420 }, { "fogRange", 5200 }, { "scatter", 0.6f },
		{ "bloom", 0.22f }, { "saturation", 1.06f }, { "contrast", 1.08f }, { "vignette", 0.18f }, { "grain", 0.05f },
		{ "exposureBias", -0.2f },
	};
	for (const Default& d : dusk) SetKey(m, d.key, d.v);
	m.exposure = 1.05f;
	m.tint[0] = 1.0f; m.tint[1] = 0.96f; m.tint[2] = 0.9f;
	m.fogColor[0] = 0.78f; m.fogColor[1] = 0.62f; m.fogColor[2] = 0.5f;
	m.weather.count = 1800;
	m.weather.windX = 40.0f;
	m.objectCount = 3;
	m.objectsEnabled = 3;
	m.placedCount = 2;
	m.foliageWind = 0.35f;

	m.presets = { "mirage dusk", "mirage rain", "mirage winter" };
	m.presetSaved = "mirage dusk";
	m.presetDirty = false;
	m.renderStatus = "Drawing de_mirage";
	m.occlusionReady = true;
	m.occlusionStatus = "Map lighting data ready";

	m.exposurePinned = -1.0f;
	m.exposureAdapt = true;
	m.exposureAdapted = 0.84f;
	m.lightAmount = 0.85f;
	m.lightRgb[0] = 255; m.lightRgb[1] = 178; m.lightRgb[2] = 120;
	m.sunYaw = 248.0f;
	m.sunPitch = 7.0f;
	m.sunGlowSize = 1.4f;

	// SkyboxLibrary's stock list (a few) and two custom skies; the build reads their thumbnails from
	// this machine's CS2 (a custom one only where it was built here).
	m.skies = {
		{ "sky_de_mirage", "Mirage", "materials/skybox/sky_de_mirage.vmat", true },
		{ "sky_de_dust2", "Dust II", "materials/skybox/sky_de_dust2.vmat", true },
		{ "sky_de_vertigo", "Vertigo", "materials/skybox/sky_de_vertigo.vmat", true },
		{ "sky_csgo_cloudy01", "Cloudy", "materials/skybox/sky_csgo_cloudy01.vmat", true },
		{ "sky_rain_night_01", "Rainy Night", "materials/skybox/sky_rain_night_01.vmat", true },
		{ "sky_cs15_daylight01_hdr", "Daylight", "materials/skybox/sky_cs15_daylight01_hdr.vmat", true },
		{ "belfast_sunset", "Belfast sunset", "materials/skybox/filmmaker/belfast_sunset.vmat", false },
		{ "overcast_bridge", "Overcast over the old bridge at noon", "materials/skybox/filmmaker/overcast_bridge.vmat", false },
	};
	m.skyCurrent = "";
	m.skyEnts = 2;
	m.hasWorld = true;
	m.skyColor[0] = 255; m.skyColor[1] = 214; m.skyColor[2] = 170; m.skyColor[3] = 230;
	m.skyTinted = true;
	m.cloudDensity = 0.8f;
	m.cloudSize = 1.2f;
	m.cloudDrift = 0.6f;
	m.cloudBright = 0.9f;
	m.cloudMats = 4;

	L::EventFx& fx = m.eventFx;
	fx.on = true;
	fx.templates = { { 1, "Headshot burst", "headshot" }, { 2, "Grenade fireball", "hegrenade" }, { 3, "Bomb blast", "bomb" },
		{ 4, "Marker fireworks", "marker" } };
	{
		L::EventFx::Preset p;
		p.id = 1; p.name = "Headshot burst"; p.trigger = "headshot"; p.where = "event";
		p.effects[0] = "blood_head"; p.effects[1] = "spark_shower";
		p.lift = 8.0f; p.copies = 1; p.life = 0.0f; p.shake = 0.25f; p.shakeSpeed = 1.0f; p.shakeLength = 0.5f; p.lightBurst = true;
		p.played = true;
		fx.presets.push_back(p);
	}
	{
		L::EventFx::Preset p;
		p.id = 2; p.name = "Bomb blast"; p.trigger = "bomb"; p.where = "event";
		p.effects[0] = "c4"; p.effects[1] = "fire_large"; p.effects[2] = "ground_smoke";
		p.lift = 16.0f; p.copies = 3; p.spread = 120.0f; p.delay = 0.1f; p.life = 4.0f; p.shake = 0.8f; p.shakeSpeed = 1.5f;
		p.shakeLength = 1.2f; p.lightBurst = true; p.lightFlash = true;
		fx.presets.push_back(p);
	}
	fx.selected = 1;
	m.keepEffects = true;

	// Ray Tracing replacement renderer: active Full RT · Balanced on de_mirage dusk.
	m.rt.engine = "full";
	m.rt.mode = "full";
	m.rt.preset = "balanced";
	m.rt.featureMask = L::RtLighting::kFeatFullMask;
	m.rt.tonemap = "agx_punchy";
	m.rt.hdriPreset = "golden";
	m.rt.hdriProcedural = true;
	m.rt.skyYaw = 0.0f;
	m.rt.skyTilt = 0.0f;
	m.rt.skyMirror = false;
	m.rt.skyClouds = 0.45f;
	m.rt.skyHaze = 0.40f;
	m.rt.timeOfDay = 16.5f;
	m.rt.sunPath = 68.0f;
	m.rt.sunPower = 1.0f;
	m.rt.sunAngle = 1.15f;
	m.rt.sharpness = 0.20f;
	m.rt.detailPreserve = 0.55f;
	m.rt.denoiserMode = "auto";
	m.rt.denoiserActive = "dlss_rr";
	m.rt.denoiserQuality = "dlaa";
	m.rt.denoiserStatus = "Active: DLSS Ray Reconstruction (RTX 5070)";
	m.rt.denoiserGpuArch = "NVIDIA Blackwell (RTX 50)";
	m.rt.denoiserDlssAvail = true;
	m.rt.denoiserFsrAvail = false;
	m.rt.giSpp = 2;
	m.rt.fog = 0.0f;
	m.rt.wetness = 0.0f;
	m.rt.puddles = 0.0f;
	m.rt.rain = 0.0f;
	m.rt.debris = 0.0f;
	m.rt.useEngineRain = true;
	m.rt.autoExposure = true;
	m.rt.exposureEv = 0.0f;
	m.rt.frameMs = 14.6f;
	m.rt.gpuMs = 14.2f;
	m.rt.vramMiB = 640.0f;
	m.rt.readyMask = 0xFFFu;
	m.rt.initialized = true;

	model.look = m;
}

// ---------------------------------------------------------------------------------------------- simulate

bool SimulateLook(Model& model, const std::string& line) {
	const std::vector<std::string> t = Tokens(line);
	if (t.empty()) return false;
	L& m = model.look;
	if (t[0] == "mirv_rt") return Rt(m, t);
	if (t[0] == "mirv_sky") return Sky(m, t);
	if (t[0] == "mirv_relight") {
		// Shared with the Scene objects card: applied here, then passed on.
		if (t.size() > 2 && t[1] == "lighteditor") m.lightEditor = OnWord(t[2]);
		else if (t.size() > 2 && t[1] == "lights" && t[2] == "reset") m.lightsOff = 0;
		return false;
	}
	if (t[0] != "mirv_filmmaker" || t.size() < 2) return false;
	const std::string& sub = t[1];
	if (sub == "environment") return Environment(model, t);
	if (sub == "world") return World(m, t);
	if (sub == "eventfx") return EventFx(m, t);
	if (sub == "props" && t.size() > 3 && t[2] == "wind") { m.foliageWind = Num(t[3]); return true; }
	if (sub == "props" && t.size() > 2 && t[2] == "clear") { m.placedCount = 0; return false; } // the Scene objects card's line too
	if (sub == "effects" && t.size() > 4 && t[2] == "keep" && t[3] == "effects") {
		// One switch shown on both the Look and the Effects cards.
		m.keepEffects = t[4] != "off";
		model.effects.keepEffects = m.keepEffects;
		return true;
	}
	if (sub == "effects" && t.size() > 3 && t[2] == "reset" && t[3] == "look") return true;
	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
