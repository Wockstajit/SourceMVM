// Camera › Scene keys stand-ins: a catalog of properties in the groups CONFIG has (Camera lens, Look,
// Effects) and two placed objects (a camera and a point light), a few of them keyed around the boards'
// playhead (tick 42821), and a simulator for the `mirv_filmmaker scenekeys ...` lines the section and
// the timeline queue: values, keys, selection, moves, eases, copy and paste, with undo and redo. It
// follows Movie/SceneKeys.cpp, simplified: a curve between two keys is linear or a plain ease.

#include "Standins.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <map>
#include <sstream>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using SM = SceneKeysModel;
using Kind = SM::Kind;

struct Def {
	const char* id;
	const char* label;
	bool common;
	double min = 0.0, max = 1.0, value = 0.5;
	Kind kind = Kind::Number;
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
			{ "lens.dof.focus", "Focus distance", true, 10, 3000, 420 }, { "lens.dof.fstop", "Aperture", true, 0.5, 22, 2.8 }, { "lens.dof.focalLength", "Focal length", true, 10, 300, 50 },
			{ "lens.dof.foreground", "Foreground blur", false }, { "lens.dof.maxBlur", "Largest blur", false }, { "lens.dof.gamma", "Bokeh gamma", false },
			{ "lens.flare.intensity", "Flare intensity", true }, { "lens.flare.halo", "Flare halo", true }, { "lens.flare.streakLen", "Flare streak length", false },
			{ "lens.flare.dirt", "Lens dirt", true }, { "lens.rain.amount", "Lens rain amount", false } } },
		{ "environment.looks", "Looks", 1, {
			{ "env.exposure", "Exposure", true, 0, 8, 1 }, { "env.saturation", "Saturation", true, 0, 2, 1 }, { "env.contrast", "Contrast", true, 0, 2, 1 },
			{ "env.tint", "Scene tint", true, 0, 255, 255, Kind::Colour }, { "env.bloom", "Bloom", true }, { "env.bloomThreshold", "Bloom threshold", false },
			{ "env.vignette", "Vignette", true }, { "env.grain", "Film grain", true }, { "env.chromatic", "Chromatic shift", true } } },
		{ "environment.sky", "Sky", 1, {
			{ "env.sky", "Procedural sky", true, 0, 1, 1, Kind::Toggle }, { "env.timeOfDay", "Time of day", true, 0, 24, 12 }, { "env.sunAzimuth", "Sun azimuth", true, -180, 180, 40, Kind::Angle },
			{ "env.sunElevation", "Sun elevation", true, -90, 90, 35, Kind::Angle }, { "env.sunPower", "Sun brightness", true, 0, 20, 4 }, { "env.haze", "Horizon haze", true },
			{ "env.stars", "Stars at night", true }, { "env.sunColor", "Sun colour", true, 0, 255, 240, Kind::Colour }, { "env.moon", "Moon brightness", true },
			{ "env.moonPhase", "Moon phase", true }, { "env.clouds", "Clouds", true, 0, 1, 1, Kind::Toggle }, { "env.coverage", "Cloud coverage", true },
			{ "env.cloudDepth", "Cloud layer depth", false }, { "env.cloudScale", "Cloud detail scale", false } } },
		{ "environment.lighting", "Lighting", 1, {
			{ "env.enabled", "Environment on", false, 0, 1, 1, Kind::Toggle }, { "env.mapLightPower", "Map light power", true }, { "env.ambient", "Ambient light", true },
			{ "env.playerFill", "Player fill", true }, { "env.bounce", "Bounce intensity", true }, { "env.shadowSoftness", "Shadow softness", true },
			{ "env.sunRelight", "Surface sunlight", false }, { "env.bakedFill", "Unbaked fill", false } } },
		{ "environment.fog", "Fog", 1, {
			{ "env.fogDensity", "Fog density", true }, { "env.fogColor", "Fog colour", true, 0, 255, 170, Kind::Colour }, { "env.fogStart", "Fog start distance", true, 0, 5000, 300 },
			{ "env.fogHeight", "Fog height", true }, { "env.lightShafts", "Light shafts", true }, { "env.groundFog", "Ground fog density", true },
			{ "env.groundFogCoverage", "Ground fog coverage", true }, { "env.groundFogShade", "Ground fog shade brightness", true },
			{ "env.fogBase", "Fog base height", false }, { "env.localFogRadius", "Local fog radius", false }, { "env.scatter", "Fog forward scatter", false } } },
		{ "environment.weather", "Weather", 1, {
			{ "env.weather.type", "Weather type", true, 0, 6, 0, Kind::Choice }, { "env.weather.count", "Intensity", true }, { "env.weather.speed", "Fall speed", true },
			{ "env.gusts", "Gusts", true }, { "env.foliageWind", "Foliage wind", true }, { "env.turbulence", "Turbulence", false },
			{ "env.particleOpacity", "Particle opacity", false } } },
		{ "environment.ground", "Ground", 1, {
			{ "env.wet", "Wetness", true }, { "env.puddles", "Puddle coverage", true }, { "env.snow", "Snow coverage", true },
			{ "env.sand", "Sand coverage", true }, { "env.puddleHeight", "Puddle height", false }, { "env.ripple", "Ripples", false } } },
		{ "environment.lightning", "Lightning", 1, {
			{ "env.storm", "Lightning", true, 0, 1, 0, Kind::Toggle }, { "env.stormStrength", "Lightning intensity", true }, { "env.stormInterval", "Strike interval", true },
			{ "env.stormRadius", "Strike radius", true } } },
		{ "effects.atmosphere", "Smoke & Tint", 2, {
			{ "smokeColors.T", "T smoke colour", true, 0, 255, 200, Kind::Colour }, { "smokeColors.CT", "CT smoke colour", true, 0, 255, 120, Kind::Colour }, { "worldColors.world", "World tint colour", true, 0, 255, 255, Kind::Colour },
			{ "worldStrength", "Tint strength", true }, { "worldColors.props", "Prop tint colour", false, 0, 255, 255, Kind::Colour } } },
	};
	return groups;
}

constexpr int kTick = 42821; // the boards' playhead

using Val = std::array<double, 4>;
std::map<int, Val> g_val;                  // every key's value, by key id
std::map<std::string, Val> g_base;         // what CONFIG holds, by property id
int g_nextId = 1;
std::vector<std::pair<std::string, std::vector<SM::Key>>> g_clip;

struct Snap {
	std::vector<bool> on, muted;
	std::vector<std::vector<SM::Key>> keys;
	std::map<int, Val> val;
	uint64_t stamp = 0;
};
std::vector<Snap> g_undo, g_redo;
Snap g_edit;
bool g_editing = false, g_editChanged = false;

Snap Take(const SM& s) {
	Snap n;
	for (const SM::Property& p : s.props) { n.on.push_back(p.on); n.muted.push_back(p.muted); n.keys.push_back(p.keys); }
	n.val = g_val;
	return n;
}
void Restore(SM& s, const Snap& n) {
	for (size_t i = 0; i < s.props.size() && i < n.on.size(); ++i) { s.props[i].on = n.on[i]; s.props[i].muted = n.muted[i]; s.props[i].keys = n.keys[i]; }
	g_val = n.val;
}
void Remember(SM& s) {
	if (g_editing) { g_editChanged = true; return; }
	g_undo.push_back(Take(s));
	g_undo.back().stamp = EditOrder::NextStamp(EditOrder::History::Scene);
	g_redo.clear();
}

SM::Property* Find(SM& s, const std::string& id) {
	for (SM::Property& p : s.props) if (p.id == id) return &p;
	return nullptr;
}
SM::Property* Chan(SM& s, int ch) { return ch >= 0 && ch < (int)s.props.size() ? &s.props[(size_t)ch] : nullptr; }
SM::Key* KeyOf(SM::Property& p, int id) {
	for (SM::Key& k : p.keys) if (k.id == id) return &k;
	return nullptr;
}

Val At(const SM::Property& p, double t) {
	if (p.keys.empty() || p.muted) return g_base[p.id];
	if (t <= p.keys.front().tick) return g_val[p.keys.front().id];
	for (size_t i = 0; i + 1 < p.keys.size(); ++i) {
		const SM::Key &a = p.keys[i], &b = p.keys[i + 1];
		if (t >= b.tick) continue;
		const Val va = g_val[a.id], vb = g_val[b.id];
		if (a.hold || p.Stepped()) return va;
		double f = (t - a.tick) / std::max(1, b.tick - a.tick);
		if (a.out.active || b.in.active) f = f * f * (3.0 - 2.0 * f);
		Val v;
		for (int c = 0; c < 4; ++c) v[(size_t)c] = va[(size_t)c] + (vb[(size_t)c] - va[(size_t)c]) * f;
		return v;
	}
	return g_val[p.keys.back().id];
}

SM::Key& Put(SM::Property& p, int tick, const Val& v) {
	for (SM::Key& k : p.keys)
		if (k.tick == tick) { g_val[k.id] = v; k.value = v[0]; return k; }
	SM::Key k;
	k.id = g_nextId++;
	k.tick = tick;
	k.value = v[0];
	g_val[k.id] = v;
	p.keys.push_back(k);
	std::sort(p.keys.begin(), p.keys.end(), [](const SM::Key& a, const SM::Key& b) { return a.tick < b.tick; });
	for (SM::Key& q : p.keys) if (q.tick == tick) return q;
	return p.keys.back();
}

void ClearSel(SM& s) { for (SM::Property& p : s.props) for (SM::Key& k : p.keys) k.sel = false; }

void PlayheadKeys(SM& s, SM::Property& p, int tick) { (void)s; Put(p, tick, At(p, tick)); }

void AddObject(SM& s, int id, const char* name, bool camera) {
	SM::Object o;
	o.id = id;
	o.name = name;
	o.camera = camera;
	o.first = (int)s.props.size();
	struct C { const char* id; const char* label; double min, max, v; Kind kind; int part; };
	static const C cam[] = {
		{ "x", "X", -16384, 16384, -912, Kind::Number, 0 }, { "y", "Y", -16384, 16384, 1480, Kind::Number, 0 }, { "z", "Z", -16384, 16384, 212, Kind::Number, 0 },
		{ "pitch", "Pitch", -90, 90, 12.5, Kind::Angle, 1 }, { "yaw", "Yaw", -180, 180, -134.2, Kind::Angle, 1 }, { "roll", "Roll", -180, 180, 0, Kind::Angle, 1 },
		{ "fov", "Field of view", 5, 160, 90, Kind::Number, 6 } };
	static const C light[] = {
		{ "x", "X", -16384, 16384, -640, Kind::Number, 0 }, { "y", "Y", -16384, 16384, 1210, Kind::Number, 0 }, { "z", "Z", -16384, 16384, 96, Kind::Number, 0 },
		{ "brightness", "Brightness", 0, 100, 8, Kind::Number, 7 }, { "range", "Range", 0, 4000, 640, Kind::Number, 8 },
		{ "r", "Red", 0, 255, 255, Kind::Number, 100 }, { "g", "Green", 0, 255, 204, Kind::Number, 100 }, { "b", "Blue", 0, 255, 153, Kind::Number, 100 } };
	const C* list = camera ? cam : light;
	o.count = camera ? 7 : 8;
	for (int i = 0; i < o.count; ++i) {
		SM::Property p;
		p.id = "obj." + std::to_string(id) + "." + list[i].id;
		p.label = list[i].label;
		p.kind = list[i].kind;
		p.min = list[i].min;
		p.max = list[i].max;
		p.object = id;
		p.part = list[i].part;
		p.channel = (int)s.props.size();
		g_base[p.id] = { list[i].v, 0, 0, 0 };
		s.props.push_back(p);
	}
	s.objects.push_back(o);
}

void Refresh(Model& m) {
	SM& s = m.sceneKeys;
	s.selCount = 0;
	const double t = m.timeline.scrubbing ? m.timeline.playhead : m.demo.tick;
	for (SM::Property& p : s.props) {
		if (p.object >= 0) p.on = !p.keys.empty();
		for (SM::Key& k : p.keys) { s.selCount += k.sel ? 1 : 0; k.value = g_val[k.id][0]; }
		const Val v = At(p, t);
		for (int c = 0; c < 4; ++c) p.value[c] = v[(size_t)c];
		if (p.kind == Kind::Choice) p.choice = std::to_string((int)v[0]);
	}
	s.canPaste = !g_clip.empty();
	s.canUndo = !g_undo.empty();
	s.canRedo = !g_redo.empty();
	uint64_t cu = 0, cr = 0;
	PathStamps(cu, cr);
	const uint64_t su = s.canUndo ? g_undo.back().stamp : 0, sr = s.canRedo ? g_redo.back().stamp : 0;
	const EditOrder::History undo = EditOrder::NextUndo(cu, su), redo = EditOrder::NextRedo(cr, sr, cu, su);
	s.undoNext = undo == EditOrder::History::Scene;
	s.redoNext = redo == EditOrder::History::Scene;
	s.undoShared = undo == EditOrder::History::Both;
	s.redoShared = redo == EditOrder::History::Both;
}

} // namespace

void InitSceneKeys(Model& m) {
	SM& s = m.sceneKeys;
	s = SM();
	g_val.clear();
	g_base.clear();
	g_clip.clear();
	g_editing = false;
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
			p.kind = d.kind;
			p.min = d.min;
			p.max = d.max;
			p.channel = (int)s.props.size();
			if (d.kind == Kind::Colour) p.components = 3;
			if (d.kind == Kind::Choice)
				p.options = { { "0", "Off" }, { "1", "Rain" }, { "2", "Snow" }, { "3", "Ash" }, { "4", "Embers" }, { "5", "Motes" }, { "6", "Sand" } };
			g_base[p.id] = { d.value, d.value * 0.86, d.value * 0.7, 255.0 };
			group.props.push_back((int)s.props.size());
			s.props.push_back(p);
		}
		s.groups.push_back(group);
	}
	AddObject(s, 7, "Camera 7", true);
	AddObject(s, 9, "Point light 9", false);
	// A shot already half animated: exposure keyed across the playhead, the sun on a key, fog with one
	// key so far, a colour, a list, depth of field on without keys, and the light fading in.
	auto keyed = [&](const char* id, std::vector<std::pair<int, double>> keys) {
		SM::Property* p = Find(s, id);
		if (!p) return;
		p->on = true;
		for (const auto& k : keys) {
			Val v = g_base[p->id];
			v[0] = k.second;
			SM::Key& key = Put(*p, k.first, v);
			if (!p->Stepped()) key.in.active = key.out.active = key.in.autoTan = key.out.autoTan = true;
		}
	};
	keyed("env.exposure", { { 41500, 1.0 }, { 42200, 2.4 }, { 43600, 0.7 } });
	keyed("env.sunElevation", { { 40800, 12.0 }, { kTick, 35.0 }, { 44400, 4.0 } });
	keyed("env.fogDensity", { { 43000, 0.35 } });
	keyed("env.fogColor", { { 41800, 200.0 }, { 43300, 90.0 } });
	keyed("env.weather.type", { { 42000, 0.0 }, { 42600, 1.0 } });
	keyed("obj.9.brightness", { { 42300, 0.0 }, { 42900, 8.0 } });
	if (SM::Property* p = Find(s, "lens.dof.focus")) p->on = true;
	g_undo.clear();
	g_redo.clear();
	Refresh(m);
}

void SyncSceneKeys(Model& m) {
	Refresh(m);
	// The graph's curves of the keyed properties, as Host/ModelTimeline.cpp SceneCurve samples them.
	static const char* const kParts[] = { "Red", "Green", "Blue" };
	std::vector<TimelineModel::Curve>& curves = m.timeline.curves;
	curves.erase(std::remove_if(curves.begin(), curves.end(), [](const TimelineModel::Curve& c) { return c.id.compare(0, 6, "shake.") != 0; }), curves.end());
	for (const SM::Property& p : m.sceneKeys.props) {
		if (p.keys.empty()) continue;
		for (int comp = 0; comp < p.components; ++comp) {
			TimelineModel::Curve c;
			c.id = p.components > 1 ? p.id + "." + std::to_string(comp) : p.id;
			c.label = p.label;
			if (p.components > 1) c.part = kParts[std::min(comp, 2)];
			c.group = "Scene keys";
			for (const SM::Group& g : m.sceneKeys.groups)
				for (int i : g.props) if (&m.sceneKeys.props[(size_t)i] == &p) c.group = g.title;
			c.lo = p.min;
			c.hi = p.max;
			SM::Property on = p;
			on.muted = false; // a muted property still shows its curve
			for (size_t i = 0; i < p.keys.size(); ++i) {
				const SM::Key& k = p.keys[i];
				c.keyTick.push_back(k.tick);
				c.keyValue.push_back(g_val[k.id][(size_t)comp]);
				if (i + 1 == p.keys.size()) break;
				const int b = p.keys[i + 1].tick;
				for (int q = 0; q < 24; ++q) {
					const double t = k.tick + (b - k.tick) * q / 24.0;
					c.sampleTick.push_back(t);
					c.sampleValue.push_back(At(on, t)[(size_t)comp]);
				}
			}
			c.sampleTick.push_back(c.keyTick.back());
			c.sampleValue.push_back(c.keyValue.back());
			curves.push_back(c);
		}
	}
}

bool SimulateSceneKeys(Model& m, const std::string& line) {
	std::istringstream in(line);
	std::vector<std::string> t;
	std::string w;
	while (in >> w) t.push_back(w);
	if (t.size() < 2 || t[0] != "mirv_filmmaker") return false;
	if (t[1] == "dock") return t.size() > 2 && t[2] == "timeline"; // the dock is the shell's; nothing to change here
	SM& s = m.sceneKeys;
	const int now = (int)std::lround(m.timeline.scrubbing ? m.timeline.playhead : (double)m.demo.tick);
	if (t[1] != "scenekeys" || t.size() < 3) return false;
	auto str = [&](size_t i) { return i < t.size() ? t[i] : std::string(); };
	auto num = [&](size_t i) { return i < t.size() ? std::atof(t[i].c_str()) : 0.0; };
	const std::string& op = t[2];
	const std::string arg = str(3);
	// What a target names: everything, an object, a group or one property.
	auto targeted = [&](const SM::Property& p) {
		if (arg == "all" || p.id == arg) return true;
		if (p.object >= 0) return arg == "objects." + std::to_string(p.object);
		for (const SM::Group& g : s.groups)
			if (g.id == arg) return std::any_of(g.props.begin(), g.props.end(), [&](int i) { return &s.props[(size_t)i] == &p; });
		return false;
	};
	auto delsel = [&]() {
		Remember(s);
		for (SM::Property& p : s.props)
			p.keys.erase(std::remove_if(p.keys.begin(), p.keys.end(), [](const SM::Key& k) { return k.sel; }), p.keys.end());
	};

	if (op == "undo") {
		if (!g_undo.empty()) { g_redo.push_back(Take(s)); g_redo.back().stamp = g_undo.back().stamp; Restore(s, g_undo.back()); g_undo.pop_back(); }
	} else if (op == "redo") {
		if (!g_redo.empty()) { g_undo.push_back(Take(s)); g_undo.back().stamp = g_redo.back().stamp; Restore(s, g_redo.back()); g_redo.pop_back(); }
	} else if (op == "editbegin") {
		g_edit = Take(s);
		g_editing = true;
		g_editChanged = false;
	} else if (op == "editend") {
		if (g_editing && g_editChanged) {
			g_edit.stamp = EditOrder::NextStamp(EditOrder::History::Scene);
			g_undo.push_back(g_edit);
			g_redo.clear();
		}
		g_editing = false;
	} else if (op == "editcancel") {
		if (g_editing) Restore(s, g_edit);
		g_editing = false;
	} else if (op == "set") {
		SM::Property* p = Find(s, arg);
		if (!p || (!p->on && p->object < 0)) return true;
		Remember(s);
		Val v = At(*p, now);
		if (p->kind == Kind::Colour) { for (int c = 0; c < p->components; ++c) v[(size_t)c] = num(4 + (size_t)c); }
		else v[0] = std::clamp(num(4), p->min, p->max);
		ClearSel(s);
		Put(*p, now, v).sel = true;
	} else if (op == "graphadd") {
		SM::Property* p = Find(s, arg);
		if (p) { Remember(s); p->on = true; Put(*p, (int)num(4), At(*p, num(4))); }
	} else if (op == "mute") {
		Remember(s);
		const std::string how = str(4);
		for (SM::Property& p : s.props)
			if (targeted(p)) p.muted = how == "on" || (how != "off" && !p.muted);
	} else if (op == "strip" || op == "arm") {
		Remember(s);
		if (SM::Property* p = Find(s, arg)) {
			const std::string how = str(4);
			p->on = how == "on" || (how != "off" && !p->on);
		}
	} else if (op == "clear") {
		Remember(s);
		for (SM::Property& p : s.props)
			if (targeted(p)) { p.on = false; p.keys.clear(); }
	} else if (op == "add") {
		Remember(s);
		for (SM::Property& p : s.props) if (p.on) PlayheadKeys(s, p, now);
	} else if (op == "delsel") {
		Refresh(m);
		if (s.selCount > 0) delsel();
		else {
			Remember(s);
			for (SM::Property& p : s.props)
				p.keys.erase(std::remove_if(p.keys.begin(), p.keys.end(), [&](const SM::Key& k) { return k.tick == now; }), p.keys.end());
		}
	} else if (op == "macro") {
		Remember(s);
		static const char* const ids[] = { "env.exposure", "env.sunElevation", "env.sunAzimuth", "env.fogDensity", "env.sunColor" };
		for (const char* id : ids)
			if (SM::Property* p = Find(s, id)) { p->on = true; PlayheadKeys(s, *p, now); }
	} else if (op == "graph") {
		const std::string& a = arg;
		SM::Property* p = Chan(s, std::atoi(str(4).c_str()));
		if (a == "select" || a == "selset" || a == "seladd" || a == "selrem") {
			if (a == "selset" || (a == "select" && str(6) != "add")) ClearSel(s);
			const size_t end = a == "select" ? std::min<size_t>(6, t.size()) : t.size();
			for (size_t i = 4; i + 1 < end; i += 2)
				if (SM::Property* q = Chan(s, std::atoi(t[i].c_str())))
					if (SM::Key* k = KeyOf(*q, std::atoi(t[i + 1].c_str()))) k->sel = a != "selrem";
		} else if (a == "selclear") ClearSel(s);
		else if (a == "selall") { for (SM::Property& q : s.props) if (q.on) for (SM::Key& k : q.keys) k.sel = true; }
		else if (a == "delsel") delsel();
		else if (a == "movesel") {
			// Total offsets since editbegin, as the game's track takes them.
			std::vector<std::vector<SM::Key>> before;
			for (SM::Property& q : s.props) before.push_back(q.keys);
			if (g_editing) {
				for (size_t i = 0; i < s.props.size(); ++i) {
					std::vector<SM::Key> from = g_edit.keys[i];
					for (SM::Key& k : from) if (const SM::Key* cur = KeyOf(s.props[i], k.id)) k.sel = cur->sel;
					s.props[i].keys = from;
				}
				g_val = g_edit.val;
			}
			Remember(s);
			for (SM::Property& q : s.props) {
				for (SM::Key& k : q.keys) {
					if (!k.sel) continue;
					k.tick += (int)num(4);
					Val& v = g_val[k.id];
					if (!q.Stepped() && q.kind != Kind::Colour) v[0] = std::clamp(v[0] + num(5), q.min, q.max);
				}
				std::sort(q.keys.begin(), q.keys.end(), [](const SM::Key& x, const SM::Key& y) { return x.tick < y.tick; });
			}
		} else if (a == "scalesel" || a == "align") {
			Remember(s);
			const SM::Key* to = a == "align" && p ? KeyOf(*p, std::atoi(str(5).c_str())) : nullptr;
			const int at = to ? to->tick : 0;
			for (SM::Property& q : s.props) {
				for (SM::Key& k : q.keys)
					if (k.sel) k.tick = a == "align" ? at : (int)std::lround(num(4) + (k.tick - num(4)) * num(5));
				std::sort(q.keys.begin(), q.keys.end(), [](const SM::Key& x, const SM::Key& y) { return x.tick < y.tick; });
			}
		} else if (a == "addkey" && p) {
			Remember(s);
			Val v = At(*p, num(5));
			v[0] = num(6);
			ClearSel(s);
			Put(*p, (int)num(5), v).sel = true;
		} else if (a == "handle" && p) {
			Remember(s);
			if (SM::Key* k = KeyOf(*p, std::atoi(str(5).c_str()))) {
				SM::Handle& h = str(6) == "left" ? k->in : k->out;
				h.active = true;
				h.autoTan = false;
				h.tx = std::clamp(num(7), 0.0, 1.0);
				h.dv = num(8);
			}
		} else if (a == "hold" || a == "smooth" || a == "linear" || a == "ease") {
			Remember(s);
			for (SM::Property& q : s.props)
				for (SM::Key& k : q.keys) {
					if (!k.sel) continue;
					k.hold = a == "hold";
					k.in.active = a == "smooth" || (a == "ease" && str(4) != "out");
					k.out.active = a == "smooth" || (a == "ease" && str(4) != "in");
					k.in.autoTan = k.out.autoTan = a == "smooth";
					k.in.dv = k.out.dv = 0.0;
				}
		} else if (a == "copy") {
			g_clip.clear();
			for (SM::Property& q : s.props) {
				std::vector<SM::Key> keys;
				for (const SM::Key& k : q.keys) if (k.sel) keys.push_back(k);
				if (!keys.empty()) g_clip.push_back({ q.id, keys });
			}
		} else if (a == "paste") {
			int first = 1 << 30;
			for (const auto& f : g_clip) for (const SM::Key& k : f.second) first = std::min(first, k.tick);
			const int at = t.size() > 4 ? (int)num(4) : now;
			Remember(s);
			ClearSel(s);
			for (const auto& f : g_clip)
				if (SM::Property* q = Find(s, f.first)) {
					q->on = true;
					for (const SM::Key& k : f.second) {
						const Val v = g_val.count(k.id) ? g_val[k.id] : Val{ k.value, 0, 0, 255 };
						SM::Key& n = Put(*q, at + k.tick - first, v);
						n.hold = k.hold; n.in = k.in; n.out = k.out;
						n.sel = true;
					}
				}
		} else return false;
	} else {
		return false;
	}
	Refresh(m);
	return true;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
