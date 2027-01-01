// Fills Ui::SceneObjectsModel from the features Config › Look's scene cards edit: the Environment's
// lights, meshes and camera objects (Environment::AppendStateJson), CS2 assets (Props), camera-object
// rigs (SceneRig), decals (WorldDecals), the round heat map (Heatmap) and the alternative environment
// (AltEnvironment). These features expose their state only as the JSON the Panorama card read, so
// this builds the same JSON, and parses it again only when it changed. Main thread.
// The map view's pictures come from AltEnvironment::PictureRgba and are registered with the renderer
// (UiDraw.h kTexFirstImage + 0x100 demo, + 0x101 map).

#include "UiModelFill.h"
#include "UiRenderDx11.h"

#include "../UiDraw.h"

#include "../../AltEnvironment/AltEnvironment.h"
#include "../../Environment/EnvironmentScene.h"
#include "../../Heatmap/RoundHeatmap.h"
#include "../../Movie/SceneRig.h"
#include "../../Platform/JsonParser.h"
#include "../../Props/Props.h"
#include "../../WorldDecals/WorldDecals.h"

#include <cctype>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

using SO = SceneObjectsModel;

const JsonValue* Get(const JsonValue* o, const char* key) { return o ? o->Find(key) : nullptr; }
double Num(const JsonValue* o, const char* key, double def = 0.0) { const JsonValue* v = Get(o, key); return v ? v->AsNumber(def) : def; }
bool Bool(const JsonValue* o, const char* key, bool def = false) { const JsonValue* v = Get(o, key); return v ? v->AsBool(def) : def; }
std::string Str(const JsonValue* o, const char* key) { const JsonValue* v = Get(o, key); return v ? v->AsString() : std::string(); }
const JsonValue* Arr(const JsonValue* o, const char* key) {
	const JsonValue* v = Get(o, key);
	return v && v->type == JsonValue::Type::Array ? v : nullptr;
}
const JsonValue* ObjAt(const JsonValue* o, const char* key) {
	const JsonValue* v = Get(o, key);
	return v && v->type == JsonValue::Type::Object ? v : nullptr;
}

void Floats(const JsonValue* o, const char* key, float* out, size_t n) {
	const JsonValue* v = Arr(o, key);
	if (!v) return;
	for (size_t i = 0; i < n && i < v->arr.size(); ++i) out[i] = (float)v->arr[i].AsNumber();
}

std::vector<std::string> Strings(const JsonValue* v) {
	std::vector<std::string> out;
	if (v && v->type == JsonValue::Type::Array)
		for (const JsonValue& s : v->arr) out.push_back(s.AsString());
	return out;
}

// A projected point: [x, y, visible].
SO::Pt Point(const JsonValue* v) {
	SO::Pt p;
	if (!v || v->type != JsonValue::Type::Array || v->arr.size() < 3) return p;
	p.x = (float)v->arr[0].AsNumber();
	p.y = (float)v->arr[1].AsNumber();
	p.visible = v->arr[2].type == JsonValue::Type::Bool ? v->arr[2].boolean : v->arr[2].AsNumber() != 0.0;
	return p;
}

std::vector<SO::Pt> Points(const JsonValue* v) {
	std::vector<SO::Pt> out;
	if (v && v->type == JsonValue::Type::Array)
		for (const JsonValue& p : v->arr) out.push_back(Point(&p));
	return out;
}

bool Bounds(const JsonValue* o, SO::Pt* out) {
	const JsonValue* b = Arr(o, "bounds");
	if (!b || b->arr.size() < 8) return false;
	for (size_t i = 0; i < 8; ++i) out[i] = Point(&b->arr[i]);
	return true;
}

void ReadGizmo(const JsonValue* g, SO::Gizmo& out) {
	out = SO::Gizmo();
	if (!g || g->type != JsonValue::Type::Object) return;
	out.valid = true;
	out.origin = Point(Get(g, "origin"));
	if (const JsonValue* axes = Arr(g, "axes"))
		for (size_t i = 0; i < 3 && i < axes->arr.size(); ++i) out.axes[i] = Point(&axes->arr[i]);
	out.hasBounds = Bounds(g, out.bounds);
	if (const JsonValue* rings = Arr(g, "rings"))
		for (size_t i = 0; i < 3 && i < rings->arr.size(); ++i) out.rings[i] = Points(&rings->arr[i]);
}

// "#rrggbb" -> 0xrrggbb; 0 when empty.
uint32_t Hex(const std::string& s) {
	if (s.size() < 7 || s[0] != '#') return 0;
	return (uint32_t)std::strtoul(s.substr(1, 6).c_str(), nullptr, 16);
}

std::vector<SO::Mount> Mounts(const JsonValue* v) {
	std::vector<SO::Mount> out;
	if (v && v->type == JsonValue::Type::Array)
		for (const JsonValue& m : v->arr) out.push_back({ Str(&m, "id"), Str(&m, "label") });
	return out;
}

// A map view picture: its world rectangle from the JSON, its pixels from AltEnvironment, registered
// with the renderer under a fixed id the first time each version shows up.
void ReadPicture(const JsonValue* p, const char* image, uint64_t id, SO::MapPic& out) {
	static std::unordered_map<std::string, unsigned> uploaded; // image -> its version on the GPU
	static uint32_t s_deviceEpoch = 0;
	const uint32_t epoch = RendererRef().DeviceEpoch();
	if (epoch != s_deviceEpoch) {
		s_deviceEpoch = epoch;
		uploaded.clear();
	}
	out = SO::MapPic();
	if (!p || p->type != JsonValue::Type::Object) return;
	out.valid = true;
	out.version = (unsigned)std::hash<std::string>()(Str(p, "url"));
	out.x0 = (float)Num(p, "x0");
	out.y0 = (float)Num(p, "y0");
	out.w = (float)Num(p, "w");
	out.h = (float)Num(p, "h");
	unsigned& have = uploaded[image];
	if (have != out.version) {
		std::vector<uint8_t> rgba;
		int w = 0, h = 0;
		unsigned v = 0;
		if (!AltEnvironment::PictureRgba(image, rgba, w, h, v)) return;
		RendererRef().SetImage(id, rgba.data(), w, h);
		have = out.version;
	}
	out.texture = id;
}

// ------------------------------------------------------------------------------------- the features

void ReadEnvironment(const JsonValue& root, SO& out) {
	const JsonValue* env = ObjAt(&root, "environment");
	const JsonValue* climate = ObjAt(env, "climate");
	out.lit = Bool(env, "enabled") && Num(climate, "enabled") > 0.5 && Num(climate, "relighting") > 0.5;
	out.map = Str(&root, "envMap");
	if (const JsonValue* objs = Arr(env, "objects"))
		for (const JsonValue& o : objs->arr) {
			SO::EnvObject e;
			e.id = (int)Num(&o, "id");
			e.kind = Str(&o, "kind");
			e.asset = Str(&o, "asset");
			e.group = Str(&o, "group");
			e.enabled = Bool(&o, "enabled", true);
			e.render = Bool(&o, "render", true);
			e.locked = Bool(&o, "locked");
			e.shadows = Bool(&o, "shadows");
			e.cameraVisible = Bool(&o, "cameraVisible", true);
			e.materialEnabled = Bool(&o, "materialEnabled");
			Floats(&o, "angles", e.angles, 3);
			Floats(&o, "scale", e.scale, 3);
			Floats(&o, "color", e.color, 3);
			e.intensity = (float)Num(&o, "intensity", e.intensity);
			e.range = (float)Num(&o, "range", e.range);
			e.cone = (float)Num(&o, "cone", e.cone);
			e.width = (float)Num(&o, "width", e.width);
			e.height = (float)Num(&o, "height", e.height);
			e.sourceRadius = (float)Num(&o, "sourceRadius");
			e.roughness = (float)Num(&o, "roughness", e.roughness);
			e.metallic = (float)Num(&o, "metallic");
			e.emission = (float)Num(&o, "emission");
			e.fov = (float)Num(&o, "fov", e.fov);
			e.clip = Str(&o, "clip");
			e.clipSpeed = (float)Num(&o, "clipSpeed", 1.0);
			e.albedoTexture = Str(&o, "albedoTexture");
			e.normalTexture = Str(&o, "normalTexture");
			e.roughnessTexture = Str(&o, "roughnessTexture");
			out.objects.push_back(e);
		}
	if (const JsonValue* clips = ObjAt(&root, "envClips"))
		for (const auto& kv : clips->obj) {
			const int id = std::atoi(kv.first.c_str());
			for (SO::EnvObject& e : out.objects)
				if (e.id == id) e.clips = Strings(&kv.second);
		}
	out.selectedEnv = (int)Num(&root, "envSelected");
	out.envMessage = Str(&root, "envMessage");
	out.editing = (int)Num(&root, "envEditing");
	out.editDragging = Bool(&root, "envDragging");
	out.editRevision = (int)Num(&root, "envEditRevision");
	out.meshFiles = Strings(Get(&root, "envAssets"));
	out.textures = Strings(Get(&root, "envTextures"));
	ReadGizmo(Get(&root, "envGizmo"), out.envGizmo);
}

void ReadProps(const JsonValue& root, SO& out) {
	const JsonValue* p = ObjAt(&root, "props");
	if (!p) return;
	out.propsMessage = Str(p, "message");
	out.held = Bool(p, "held");
	out.selectedProp = (int)Num(p, "selected");
	if (const JsonValue* placed = Arr(p, "placed"))
		for (const JsonValue& q : placed->arr) {
			SO::Prop e;
			e.id = (int)Num(&q, "id");
			e.model = Str(&q, "model");
			e.name = Str(&q, "name");
			e.folder = Str(&q, "folder");
			e.source = Str(&q, "source");
			Floats(&q, "ang", e.ang, 3);
			e.scale = (float)Num(&q, "scale", 1.0);
			e.visible = Bool(&q, "visible", true);
			e.render = Bool(&q, "render", true);
			e.locked = Bool(&q, "locked");
			e.solid = Bool(&q, "solid");
			e.group = Str(&q, "group");
			e.play = Str(&q, "play");
			e.playTick = (int)Num(&q, "playTick");
			e.playLife = (float)Num(&q, "playLife");
			e.playing = Bool(&q, "playing");
			if (e.model.size() >= 5) {
				std::string tail = e.model.substr(e.model.size() - 5);
				for (char& ch : tail) ch = (char)std::tolower((unsigned char)ch);
				e.effect = tail == ".vpcf";
			}
			out.props.push_back(e);
		}
	out.query = Str(p, "query");
	out.category = Str(p, "category");
	if (out.category.empty()) out.category = "all";
	out.limit = (int)Num(p, "limit", 24);
	out.total = (int)Num(p, "total", -1);
	if (const JsonValue* res = Arr(p, "results"))
		for (const JsonValue& r : res->arr) out.results.push_back({ Str(&r, "model"), Str(&r, "name"), Str(&r, "folder"), Str(&r, "source") });
	out.placing = Bool(p, "placing");
	out.placingName = Str(p, "placingName");
	out.grab = Str(p, "grab");
	ReadGizmo(Get(p, "gizmo"), out.propGizmo);
	if (const JsonValue* b = ObjAt(p, "paint")) {
		SO::Brush& br = out.brush;
		br.active = Bool(b, "active");
		br.models = Strings(Get(b, "models"));
		br.name = Str(b, "name");
		br.group = Str(b, "group");
		br.radius = (float)Num(b, "radius", br.radius);
		br.spacing = (float)Num(b, "spacing", br.spacing);
		br.size = (float)Num(b, "size", br.size);
		br.jitter = (float)Num(b, "jitter", br.jitter);
		br.turn = (float)Num(b, "turn", br.turn);
		br.density = (float)Num(b, "density", br.density);
		br.erasing = Bool(b, "erasing");
		br.count = (int)Num(b, "count");
		br.ring = Points(Get(b, "ring"));
		br.dots = Points(Get(b, "dots"));
	}
	if (const JsonValue* marks = Arr(p, "markers"))
		for (const JsonValue& m : marks->arr) {
			SO::Marker mk;
			mk.kind = Str(&m, "kind");
			mk.name = Str(&m, "name");
			mk.play = Str(&m, "play");
			mk.selected = Bool(&m, "selected");
			mk.playing = Bool(&m, "playing");
			mk.color = Hex(Str(&m, "color"));
			mk.accent = Hex(Str(&m, "accent"));
			mk.eventFx = (int)Num(&m, "eventfx");
			// A placed effect carries its prop id as "id"; a light, mesh or camera its object id.
			const int id = (int)Num(&m, "id");
			if (mk.kind == "effect") mk.propId = mk.eventFx ? 0 : id;
			else mk.id = id;
			mk.at = Point(Get(&m, "at"));
			out.markers.push_back(mk);
		}
	if (const JsonValue* h = ObjAt(p, "hover")) {
		out.hover.name = Str(h, "name");
		out.hover.kind = Str(h, "kind");
		out.hover.at = Point(Get(h, "at"));
		out.hover.hasBounds = Bounds(h, out.hover.bounds);
		out.hover.valid = !out.hover.name.empty() || out.hover.hasBounds;
	}
}

void ReadRig(const JsonValue& root, SO& out) {
	const JsonValue* r = ObjAt(&root, "rig");
	if (!r) return;
	out.lookThrough = (int)Num(r, "lookThrough");
	out.rigMessage = Str(r, "message");
	if (const JsonValue* objs = ObjAt(r, "objects"))
		for (const auto& kv : objs->obj) {
			const JsonValue* o = &kv.second;
			SO::Rig e;
			e.id = std::atoi(kv.first.c_str());
			e.parent = Str(o, "parent");
			if (e.parent.empty()) e.parent = "none";
			e.who = Str(o, "who");
			e.player = Str(o, "player");
			e.mount = Str(o, "mount");
			e.missing = Str(o, "missing");
			e.object = (int)Num(o, "object");
			e.attached = Bool(o, "attached");
			e.animated = Bool(o, "animated");
			e.visible = Bool(o, "visible", true);
			e.valid = Bool(o, "valid", true);
			e.keys = (int)Num(o, "keys");
			Floats(o, "local", e.local, 7);
			e.mounts = Mounts(Get(o, "mounts"));
			out.rigs.push_back(e);
		}
	if (const JsonValue* a = Arr(r, "players"))
		for (const JsonValue& p : a->arr) out.rigPlayers.push_back({ (int)Num(&p, "pawn"), Str(&p, "name"), (int)Num(&p, "team"), Bool(&p, "alive", true) });
	if (const JsonValue* a = Arr(r, "grenades"))
		for (const JsonValue& g : a->arr)
			out.rigGrenades.push_back({ (int)Num(&g, "index", -1), Str(&g, "handle"), Str(&g, "type"), Str(&g, "thrower"), (int)Num(&g, "throwTick"), Bool(&g, "active") });
	if (const JsonValue* a = Arr(r, "dropped"))
		for (const JsonValue& d : a->arr) out.rigDropped.push_back({ (int)Num(&d, "index"), Str(&d, "name") });
	out.playerMounts = Mounts(Get(r, "playerMounts"));
	out.weaponMounts = Mounts(Get(r, "weaponMounts"));
}

void ReadDecals(const JsonValue& root, SO& out) {
	const JsonValue* d = ObjAt(&root, "decals");
	if (!d) return;
	out.selectedDecal = (int)Num(d, "selected");
	out.decalPickerPending = Bool(d, "pickerPending");
	if (const JsonValue* items = Arr(d, "items"))
		for (const JsonValue& i : items->arr) {
			SO::Decal e;
			e.id = (int)Num(&i, "id");
			e.name = Str(&i, "name");
			e.kind = Str(&i, "kind");
			e.enabled = Bool(&i, "enabled", true);
			Floats(&i, "ang", e.ang, 3);
			e.width = (float)Num(&i, "width", e.width);
			e.height = (float)Num(&i, "height", e.height);
			e.depth = (float)Num(&i, "depth", e.depth);
			Floats(&i, "color", e.color, 4);
			e.blend = Str(&i, "blend");
			e.skipPlayers = Bool(&i, "skipPlayers");
			e.text = Str(&i, "text");
			e.fontSize = (float)Num(&i, "fontSize", e.fontSize);
			e.outline = Bool(&i, "outline");
			e.mediaPath = Str(&i, "mediaPath");
			e.videoSpeed = (float)Num(&i, "videoSpeed", 1.0);
			e.videoLoop = Bool(&i, "videoLoop");
			e.arrowHead = (float)Num(&i, "arrowHead", e.arrowHead);
			e.arrowShaft = (float)Num(&i, "arrowShaft", e.arrowShaft);
			e.arrowDashed = Bool(&i, "arrowDashed");
			e.arrowPulse = (float)Num(&i, "arrowPulse");
			e.routeCount = (int)Num(&i, "routeCount");
			e.routeWidth = (float)Num(&i, "routeWidth", e.routeWidth);
			e.routeProgress = (float)Num(&i, "routeProgress", e.routeProgress);
			e.routeAnimate = Bool(&i, "routeAnimate");
			e.routeDuration = (float)Num(&i, "routeDuration", e.routeDuration);
			e.routeDashed = Bool(&i, "routeDashed");
			e.routeArrowCap = Bool(&i, "routeArrowCap");
			e.attachObjectId = (int)Num(&i, "attachObjectId", -1);
			out.decals.push_back(e);
		}
}

void ReadHeat(const JsonValue& root, SO& out) {
	const JsonValue* h = ObjAt(&root, "heatmap");
	if (!h) return;
	out.heat.on = Bool(h, "on");
	out.heat.radius = (float)Num(h, "radius", 1500.0);
	out.heat.teams = Str(h, "teams");
	out.heat.state = Str(h, "state");
	out.heat.error = Str(h, "error");
	out.heat.round = (int)Num(h, "round");
	out.heat.rounds = (int)Num(h, "rounds");
	out.heat.players = (int)Num(h, "players");
}

void ReadAlt(const JsonValue& root, SO& out) {
	const JsonValue* a = ObjAt(&root, "altenv");
	if (!a) return;
	SO::AltEnv& e = out.alt;
	e.demo = Bool(a, "demo");
	e.demoMap = Str(a, "demoMap");
	e.demoTitle = Str(a, "demoTitle");
	e.pick = Str(a, "pick");
	e.pickTitle = Str(a, "pickTitle");
	e.pickAddon = Str(a, "pickAddon");
	e.enabled = Bool(a, "enabled");
	e.copy = Bool(a, "copy");
	e.props = Bool(a, "props");
	e.applied = Str(a, "applied");
	e.appliedTitle = Str(a, "appliedTitle");
	if (const JsonValue* d = ObjAt(a, "draft")) {
		e.draft[0] = (float)Num(d, "x");
		e.draft[1] = (float)Num(d, "y");
		e.draft[2] = (float)Num(d, "z");
		e.draft[3] = (float)Num(d, "yaw");
	}
	e.dirty = Bool(a, "dirty");
	e.view = Bool(a, "view");
	e.building = Bool(a, "building");
	e.progress = (float)Num(a, "progress");
	e.autoRunning = Bool(a, "auto");
	e.autoProgress = (float)Num(a, "autoProgress");
	e.status = Str(a, "status");
	e.error = Str(a, "error");
	e.picStatus = Str(a, "picStatus");
	e.feetStatus = Str(a, "feetStatus");
	if (const JsonValue* f = ObjAt(a, "fit")) {
		e.haveFit = true;
		e.fitFloor = (float)Num(f, "floor");
		e.fitPlayers = (float)Num(f, "players");
		e.fitSamples = (int)Num(f, "samples");
	}
	if (const JsonValue* l = ObjAt(a, "landing")) {
		e.haveLanding = true;
		e.landOn = (float)Num(l, "on");
		e.landFloating = (float)Num(l, "floating");
		e.landUnder = (float)Num(l, "under");
		e.landOutside = (float)Num(l, "outside");
	}
	ReadPicture(Get(a, "demoPic"), "demo.png", kTexFirstImage + 0x100, e.demoPic);
	ReadPicture(Get(a, "mapPic"), "map.png", kTexFirstImage + 0x101, e.mapPic);
	if (const JsonValue* pl = Arr(a, "players"))
		for (const JsonValue& p : pl->arr)
			if (p.type == JsonValue::Type::Array && p.arr.size() >= 3) {
				SO::AltEnv::Player q;
				q.x = (float)p.arr[0].AsNumber();
				q.y = (float)p.arr[1].AsNumber();
				q.team = (int)p.arr[2].AsNumber();
				e.players.push_back(q);
			}
	e.listSort = Str(a, "listSort");
	if (e.listSort.empty()) e.listSort = "alike";
	e.listQuery = Str(a, "listQuery");
	e.mapsBusy = Bool(a, "mapsBusy");
	if (const JsonValue* maps = Arr(a, "maps"))
		for (const JsonValue& m : maps->arr) {
			SO::MapEntry me;
			me.map = Str(&m, "m");
			me.title = Str(&m, "t");
			me.addon = Str(&m, "a");
			me.tiny = Bool(&m, "tiny");
			me.alike = (int)Num(&m, "s");
			me.layout = (int)Num(&m, "l", -1);
			me.added = (long long)Num(&m, "d");
			e.maps.push_back(me);
		}
}

} // namespace

void FillSceneObjectsModel(SceneObjectsModel& out) {
	// The same JSON the Panorama card read: each feature appends ",\"key\":{...}".
	std::ostringstream o;
	o << SceneStateJson(); // the Environment and Props members, shared with Look
	Filmmaker::Heatmap::AppendStateJson(o);
	Filmmaker::AltEnvironment::AppendStateJson(o);
	Filmmaker::SceneRig_AppendStateJson(o);
	Filmmaker::WorldDecals::AppendStateJson(o);
	std::string body = o.str();
	// Unchanged text: the model parsed last time stands (parsing is the costly part).
	static std::string s_last;
	static SceneObjectsModel s_model;
	static const SceneObjectsModel* s_lastOut = nullptr;
	static uint32_t s_lastDeviceEpoch = 0;
	const uint32_t devEpoch = RendererRef().DeviceEpoch();
	const bool changed = (body != s_last) || (devEpoch != s_lastDeviceEpoch);
	if (changed) {
		s_last = body;
		s_lastDeviceEpoch = devEpoch;
		if (!body.empty() && body[0] == ',') body.erase(0, 1);
		JsonValue root;
		SceneObjectsModel next;
		if (JsonParse("{" + body + "}", root) && root.type == JsonValue::Type::Object) {
			ReadEnvironment(root, next);
			ReadProps(root, next);
			ReadRig(root, next);
			ReadDecals(root, next);
			ReadHeat(root, next);
			ReadAlt(root, next);
		}
		s_model = std::move(next);
	}
	if (changed || s_lastOut != &out) {
		out = s_model;
		s_lastOut = &out;
	}
}

} // namespace Ui
} // namespace Filmmaker
