// Camera › Scene keys stand-ins: a catalog of properties in the groups CONFIG has (Camera lens, Look,
// Effects), a few already keyed around the boards' playhead (tick 42821), and a simulator for the
// `mirv_filmmaker scenekeys ...` lines the section queues, with undo and redo.

#include "Standins.h"

#include <algorithm>
#include <sstream>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using SM = SceneKeysModel;

struct Def {
	const char* id;
	const char* label;
	bool common;
};

struct GroupDef {
	const char* id;
	const char* title;
	int family;
	std::vector<Def> props;
};

const std::vector<GroupDef>& Catalog() {
	static const std::vector<GroupDef> groups = {
		{ "camera.lens", "Lens", 0, {
			{ "lens.dof.focus", "Focus distance", true }, { "lens.dof.fstop", "Aperture", true }, { "lens.dof.focalLength", "Focal length", true },
			{ "lens.dof.foreground", "Foreground blur", false }, { "lens.dof.maxBlur", "Largest blur", false }, { "lens.dof.gamma", "Bokeh gamma", false },
			{ "lens.flare.intensity", "Flare intensity", true }, { "lens.flare.halo", "Flare halo", true }, { "lens.flare.streakLen", "Flare streak length", false },
			{ "lens.flare.dirt", "Lens dirt", true }, { "lens.rain.amount", "Lens rain amount", false } } },
		{ "environment.looks", "Looks", 1, {
			{ "env.exposure", "Exposure", true }, { "env.saturation", "Saturation", true }, { "env.contrast", "Contrast", true },
			{ "env.tint", "Scene tint", true }, { "env.bloom", "Bloom", true }, { "env.bloomThreshold", "Bloom threshold", false },
			{ "env.vignette", "Vignette", true }, { "env.grain", "Film grain", true }, { "env.chromatic", "Chromatic shift", true } } },
		{ "environment.sky", "Sky", 1, {
			{ "env.sky", "Procedural sky", true }, { "env.timeOfDay", "Time of day", true }, { "env.sunAzimuth", "Sun azimuth", true },
			{ "env.sunElevation", "Sun elevation", true }, { "env.sunPower", "Sun brightness", true }, { "env.haze", "Horizon haze", true },
			{ "env.stars", "Stars at night", true }, { "env.sunColor", "Sun colour", true }, { "env.moon", "Moon brightness", true },
			{ "env.moonPhase", "Moon phase", true }, { "env.clouds", "Clouds", true }, { "env.coverage", "Cloud coverage", true },
			{ "env.cloudDepth", "Cloud layer depth", false }, { "env.cloudScale", "Cloud detail scale", false } } },
		{ "environment.lighting", "Lighting", 1, {
			{ "env.enabled", "Environment on", false }, { "env.mapLightPower", "Map light power", true }, { "env.ambient", "Ambient light", true },
			{ "env.playerFill", "Player fill", true }, { "env.bounce", "Bounce intensity", true }, { "env.shadowSoftness", "Shadow softness", true },
			{ "env.sunRelight", "Surface sunlight", false }, { "env.bakedFill", "Unbaked fill", false } } },
		{ "environment.fog", "Fog", 1, {
			{ "env.fogDensity", "Fog density", true }, { "env.fogColor", "Fog colour", true }, { "env.fogStart", "Fog start distance", true },
			{ "env.fogHeight", "Fog height", true }, { "env.lightShafts", "Light shafts", true }, { "env.groundFog", "Ground fog density", true },
			{ "env.groundFogCoverage", "Ground fog coverage", true }, { "env.groundFogShade", "Ground fog shade brightness", true },
			{ "env.fogBase", "Fog base height", false }, { "env.localFogRadius", "Local fog radius", false }, { "env.scatter", "Fog forward scatter", false } } },
		{ "environment.weather", "Weather", 1, {
			{ "env.weather.type", "Weather type", true }, { "env.weather.count", "Intensity", true }, { "env.weather.speed", "Fall speed", true },
			{ "env.gusts", "Gusts", true }, { "env.foliageWind", "Foliage wind", true }, { "env.turbulence", "Turbulence", false },
			{ "env.particleOpacity", "Particle opacity", false } } },
		{ "environment.ground", "Ground", 1, {
			{ "env.wet", "Wetness", true }, { "env.puddles", "Puddle coverage", true }, { "env.snow", "Snow coverage", true },
			{ "env.sand", "Sand coverage", true }, { "env.puddleHeight", "Puddle height", false }, { "env.ripple", "Ripples", false } } },
		{ "environment.lightning", "Lightning", 1, {
			{ "env.storm", "Lightning", true }, { "env.stormStrength", "Lightning intensity", true }, { "env.stormInterval", "Strike interval", true },
			{ "env.stormRadius", "Strike radius", true } } },
		{ "effects.atmosphere", "Smoke & Tint", 2, {
			{ "smokeColors.T", "T smoke colour", true }, { "smokeColors.CT", "CT smoke colour", true }, { "worldColors.world", "World tint colour", true },
			{ "worldStrength", "Tint strength", true }, { "worldColors.props", "Prop tint colour", false } } },
	};
	return groups;
}

constexpr int kTick = 42821; // the boards' playhead

struct Snap {
	std::vector<bool> on;
	std::vector<std::vector<int>> keys;
};
std::vector<Snap> g_undo, g_redo;

Snap Take(const SM& s) {
	Snap n;
	for (const SM::Property& p : s.props) { n.on.push_back(p.on); n.keys.push_back(p.keys); }
	return n;
}
void Restore(SM& s, const Snap& n) {
	for (size_t i = 0; i < s.props.size() && i < n.on.size(); ++i) { s.props[i].on = n.on[i]; s.props[i].keys = n.keys[i]; }
}
void Remember(SM& s) {
	g_undo.push_back(Take(s));
	g_redo.clear();
	s.canUndo = true;
	s.canRedo = false;
}

SM::Property* Find(SM& s, const std::string& id) {
	for (SM::Property& p : s.props) if (p.id == id) return &p;
	return nullptr;
}

void Key(SM::Property& p, int tick) {
	if (std::find(p.keys.begin(), p.keys.end(), tick) == p.keys.end()) {
		p.keys.push_back(tick);
		std::sort(p.keys.begin(), p.keys.end());
	}
}

} // namespace

void InitSceneKeys(Model& m) {
	SM& s = m.sceneKeys;
	s = SM();
	for (const GroupDef& g : Catalog()) {
		SM::Group group;
		group.id = g.id;
		group.title = g.title;
		group.family = g.family;
		for (const Def& d : g.props) {
			SM::Property p;
			p.id = d.id;
			p.label = d.label;
			p.common = d.common;
			group.props.push_back((int)s.props.size());
			s.props.push_back(p);
		}
		s.groups.push_back(group);
	}
	// A shot already half animated: exposure keyed across the playhead, the sun on a key, fog with one
	// key so far, depth of field on without keys.
	if (SM::Property* p = Find(s, "env.exposure")) { p->on = true; p->keys = { 41500, 42200, 43600 }; }
	if (SM::Property* p = Find(s, "env.sunElevation")) { p->on = true; p->keys = { 40800, kTick, 44400 }; }
	if (SM::Property* p = Find(s, "env.fogDensity")) { p->on = true; p->keys = { 43000 }; }
	if (SM::Property* p = Find(s, "lens.dof.focus")) p->on = true;
	g_undo.clear();
	g_redo.clear();
}

bool SimulateSceneKeys(Model& m, const std::string& line) {
	std::istringstream in(line);
	std::vector<std::string> t;
	std::string w;
	while (in >> w) t.push_back(w);
	if (t.size() < 2 || t[0] != "mirv_filmmaker") return false;
	if (t[1] == "dock") return t.size() > 2 && t[2] == "timeline"; // the dock is the shell's; nothing to change here
	if (t[1] != "scenekeys" || t.size() < 3) return false;
	SM& s = m.sceneKeys;
	const std::string& op = t[2];
	const std::string arg = t.size() > 3 ? t[3] : std::string();

	if (op == "undo") {
		if (!g_undo.empty()) { g_redo.push_back(Take(s)); Restore(s, g_undo.back()); g_undo.pop_back(); }
	} else if (op == "redo") {
		if (!g_redo.empty()) { g_undo.push_back(Take(s)); Restore(s, g_redo.back()); g_redo.pop_back(); }
	} else if (op == "strip" || op == "arm") {
		Remember(s);
		if (SM::Property* p = Find(s, arg)) {
			const std::string how = t.size() > 4 ? t[4] : std::string();
			p->on = how == "on" || (how != "off" && !p->on);
		}
	} else if (op == "clear") {
		Remember(s);
		for (SM::Property& p : s.props)
			if (arg == "all" || p.id == arg) { p.on = false; p.keys.clear(); }
	} else if (op == "add") {
		Remember(s);
		for (SM::Property& p : s.props) if (p.on) Key(p, kTick);
	} else if (op == "delsel") {
		Remember(s);
		for (SM::Property& p : s.props) p.keys.erase(std::remove(p.keys.begin(), p.keys.end(), kTick), p.keys.end());
	} else if (op == "macro") {
		Remember(s);
		static const char* const ids[] = { "env.exposure", "env.sunElevation", "env.sunAzimuth", "env.fogDensity", "env.sunColor" };
		for (const char* id : ids)
			if (SM::Property* p = Find(s, id)) { p->on = true; Key(*p, kTick); }
	} else {
		return false;
	}
	s.canUndo = !g_undo.empty();
	s.canRedo = !g_redo.empty();
	return true;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
