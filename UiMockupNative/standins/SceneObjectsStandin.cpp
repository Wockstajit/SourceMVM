// Config › Look scene cards stand-ins: SCENE OBJECTS on de_mirage (CS2 assets with a crate group and
// a hidden palm, a placed fire effect, a spot light, a point light, a mesh and a camera object), a
// round heat map and the MAP card's alternative environment. The simulator applies every line those
// cards queue (`mirv_filmmaker props|environment|rig|decals|heatmap|altenv ...`), so the browser
// mockup answers the way the backends would.

#include "Standins.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using SO = SceneObjectsModel;

// ---------------------------------------------------------------------------------------------- parsing

// Splits a console line on spaces; a double-quoted run is one token. A trailing "quiet" is dropped.
std::vector<std::string> Split(const std::string& line) {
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

float F(const std::vector<std::string>& t, size_t i, float def = 0.0f) { return i < t.size() ? (float)std::atof(t[i].c_str()) : def; }
int I(const std::vector<std::string>& t, size_t i, int def = 0) { return i < t.size() ? (int)std::lround(std::atof(t[i].c_str())) : def; }
std::string W(const std::vector<std::string>& t, size_t i) { return i < t.size() ? t[i] : std::string(); }
bool On(const std::string& s) { return s == "1" || s == "on" || s == "true"; }
std::string Rest(const std::vector<std::string>& t, size_t i) {
	std::string out;
	for (size_t k = i; k < t.size(); ++k) out += (out.empty() ? "" : " ") + t[k];
	return out;
}
std::string Lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
	return s;
}

SO::Pt Pt(float x, float y, bool visible = true) {
	SO::Pt p;
	p.x = x; p.y = y; p.visible = visible;
	return p;
}

// ---------------------------------------------------------------------------------------------- data

struct CatalogEntry {
	const char* model;
	const char* name;
	const char* folder;
	const char* source;
	const char* category;   // foliage, props, effects, map
};
const CatalogEntry kCatalog[] = {
	{ "models/props/de_mirage/large_door_b.vmdl", "large door b", "props/de_mirage", "de_mirage", "map" },
	{ "models/props/de_mirage/pillow_a.vmdl", "pillow a", "props/de_mirage", "de_mirage", "map" },
	{ "models/props/de_mirage/towel_a.vmdl", "towel a", "props/de_mirage", "de_mirage", "map" },
	{ "models/props/de_mirage/lamp/lamp_wall.vmdl", "lamp wall", "props/de_mirage/lamp", "de_mirage", "map" },
	{ "models/props/de_dust/hr_dust/dust_crates/dust_crate_style_01_32x32x32.vmdl", "dust crate style 01 32x32x32", "props/de_dust/hr_dust/dust_crates", "CS2", "props" },
	{ "models/props/de_dust/hr_dust/dust_crates/dust_crate_style_02_64x64x64.vmdl", "dust crate style 02 64x64x64", "props/de_dust/hr_dust/dust_crates", "CS2", "props" },
	{ "models/props/de_inferno/hr_i/barrel_a/barrel_a.vmdl", "barrel a", "props/de_inferno/hr_i/barrel_a", "CS2", "props" },
	{ "models/props/de_inferno/hr_i/wood_pile_a/wood_pile_a.vmdl", "wood pile a", "props/de_inferno/hr_i/wood_pile_a", "CS2", "props" },
	{ "models/props/de_inferno/hr_i/wood_beam_a/wood_beam_a.vmdl", "wood beam a", "props/de_inferno/hr_i/wood_beam_a", "CS2", "props" },
	{ "models/props/de_nuke/hr_nuke/car/car_a.vmdl", "car a", "props/de_nuke/hr_nuke/car", "CS2", "props" },
	{ "models/props/cs_office/trash_can.vmdl", "trash can", "props/cs_office", "CS2", "props" },
	{ "models/props/de_ancient/ancient_rock_01.vmdl", "ancient rock 01", "props/de_ancient", "CS2", "props" },
	{ "models/props/de_ancient/ancient_rock_02.vmdl", "ancient rock 02", "props/de_ancient", "CS2", "props" },
	{ "models/props_foliage/tree_palm_a.vmdl", "tree palm a", "props_foliage", "CS2", "foliage" },
	{ "models/props_foliage/tree_palm_b.vmdl", "tree palm b", "props_foliage", "CS2", "foliage" },
	{ "models/props_foliage/grass_clump_a.vmdl", "grass clump a", "props_foliage", "CS2", "foliage" },
	{ "models/props_foliage/grass_clump_b.vmdl", "grass clump b", "props_foliage", "CS2", "foliage" },
	{ "models/props_foliage/bush_a.vmdl", "bush a", "props_foliage", "CS2", "foliage" },
	{ "models/props_foliage/olive_tree_a.vmdl", "olive tree a", "props_foliage", "CS2", "foliage" },
	{ "models/props_foliage/ivy_a.vmdl", "ivy a", "props_foliage", "CS2", "foliage" },
	{ "particles/explosions_fx/explosion_basic.vpcf", "explosion basic", "particles/explosions_fx", "CS2", "effects" },
	{ "particles/burning_fx/fire_large.vpcf", "fire large", "particles/burning_fx", "CS2", "effects" },
	{ "particles/blood_impact/blood_impact_heavy.vpcf", "blood impact heavy", "particles/blood_impact", "CS2", "effects" },
	{ "particles/impact_fx/impact_sparks.vpcf", "impact sparks", "particles/impact_fx", "CS2", "effects" },
	{ "particles/ui/fireworks_a.vpcf", "fireworks a", "particles/ui", "CS2", "effects" },
	{ "particles/smoke_fx/smoke_column.vpcf", "smoke column", "particles/smoke_fx", "CS2", "effects" },
};

// Where each object sits on the stand-in picture (the backend projects the real ones).
std::map<int, SO::Pt> g_propAt, g_envAt;
int g_nextProp = 20, g_nextEnv = 10, g_nextDecal = 4;
std::string g_preview;

std::string NameOf(const std::string& model) {
	std::string x = model;
	const size_t at = x.find_last_of('/');
	if (at != std::string::npos) x = x.substr(at + 1);
	const size_t dot = x.find_last_of('.');
	if (dot != std::string::npos) x.resize(dot);
	std::replace(x.begin(), x.end(), '_', ' ');
	return x;
}

bool IsFx(const std::string& model) { return model.size() > 5 && model.compare(model.size() - 5, 5, ".vpcf") == 0; }

void RunSearch(SO& m) {
	m.results.clear();
	const std::string q = Lower(m.query);
	int total = 0;
	for (const CatalogEntry& e : kCatalog) {
		if (m.category != "all" && m.category != e.category) continue;
		if (!q.empty() && std::string(e.model).find(q) == std::string::npos) continue;
		++total;
		if ((int)m.results.size() < m.limit) m.results.push_back({ e.model, e.name, e.folder, e.source });
	}
	m.total = total;
}

// A box of 8 corners around a screen point (corner bits: x 1, y 2, z 4).
void BoxAround(SO::Pt* out, SO::Pt c, float w, float h) {
	for (int corner = 0; corner < 8; ++corner) {
		const float dx = (corner & 1) ? w : -w, dz = (corner & 4) ? -h : 0.0f, dy = (corner & 2) ? w * 0.35f : -w * 0.35f;
		out[corner] = Pt(c.x + dx + dy * 0.4f, c.y + dz + dy * 0.6f);
	}
}

void Gizmo(SO::Gizmo& g, SO::Pt c, float size, bool rings) {
	g.valid = true;
	g.origin = c;
	g.axes[0] = Pt(c.x + 0.07f, c.y + 0.03f);
	g.axes[1] = Pt(c.x - 0.05f, c.y + 0.04f);
	g.axes[2] = Pt(c.x, c.y - 0.11f);
	BoxAround(g.bounds, c, size, size * 1.6f);
	g.hasBounds = true;
	for (int r = 0; r < 3; ++r) {
		g.rings[r].clear();
		if (!rings) continue;
		for (int i = 0; i < 32; ++i) {
			const float a = (float)i / 32.0f * 6.2831853f;
			const float rx = r == 0 ? 0.06f : r == 1 ? 0.02f : 0.055f, ry = r == 0 ? 0.025f : 0.07f;
			g.rings[r].push_back(Pt(c.x + std::cos(a) * rx, c.y - 0.04f + std::sin(a) * ry));
		}
	}
}

uint32_t RgbOf(const float* c) {
	const auto ch = [](float v) { return (uint32_t)std::lround(std::max(0.0f, std::min(1.0f, v)) * 255.0f); };
	return (ch(c[0]) << 16) | (ch(c[1]) << 8) | ch(c[2]);
}

// Rebuilds what is projected: the markers, the selected prop's gizmo, the edited object's arrows.
void Project(SO& m) {
	m.markers.clear();
	for (const SO::EnvObject& o : m.objects) {
		SO::Marker mk;
		mk.id = o.id;
		mk.kind = o.IsLight() || o.IsCamera() ? o.kind : "mesh";
		mk.name = o.IsLight() || o.IsCamera() ? o.kind : o.asset;
		mk.selected = o.id == m.selectedEnv;
		mk.color = RgbOf(o.color);
		mk.accent = o.IsLight() ? 0xf2d394 : o.IsCamera() ? 0xffd76a : 0;
		mk.at = g_envAt.count(o.id) ? g_envAt[o.id] : Pt(0.5f, 0.4f);
		mk.at.visible = o.enabled;
		m.markers.push_back(mk);
	}
	for (const SO::Prop& p : m.props) {
		if (!p.effect) continue;
		SO::Marker mk;
		mk.propId = p.id;
		mk.kind = "effect";
		mk.name = p.name;
		mk.play = p.play;
		mk.playing = p.playing;
		mk.color = 0xffb86b;
		mk.accent = 0xffb86b;
		mk.selected = p.id == m.selectedProp;
		mk.at = g_propAt.count(p.id) ? g_propAt[p.id] : Pt(0.5f, 0.6f);
		mk.at.visible = p.visible;
		m.markers.push_back(mk);
	}
	m.propGizmo = SO::Gizmo();
	if (const SO::Prop* p = m.FindProp(m.selectedProp))
		if (g_propAt.count(p->id)) Gizmo(m.propGizmo, g_propAt[p->id], 0.035f * p->scale, true);
	if (m.placing) {
		m.propGizmo = SO::Gizmo();
		m.propGizmo.valid = true;
		BoxAround(m.propGizmo.bounds, Pt(0.5f, 0.62f), 0.04f, 0.07f);
		m.propGizmo.hasBounds = true;
	}
	m.envGizmo = SO::Gizmo();
	if (m.editing && g_envAt.count(m.editing)) Gizmo(m.envGizmo, g_envAt[m.editing], 0.03f, false);
	m.brush.ring.clear();
	m.brush.dots.clear();
	if (m.brush.active) {
		const float r = std::min(0.2f, m.brush.radius / 2000.0f);
		for (int i = 0; i < 32; ++i) {
			const float a = (float)i / 32.0f * 6.2831853f;
			m.brush.ring.push_back(Pt(0.5f + std::cos(a) * r, 0.68f + std::sin(a) * r * 0.35f));
		}
		for (int i = 0; i < 5; ++i) m.brush.dots.push_back(Pt(0.5f + r * 0.6f * std::cos(i * 1.3f), 0.68f + r * 0.2f * std::sin(i * 1.9f)));
	}
}

SO::Prop* PropOf(SO& m, int id) {
	for (SO::Prop& p : m.props)
		if (p.id == id) return &p;
	return nullptr;
}
SO::EnvObject* Obj(SO& m, int id) {
	for (SO::EnvObject& o : m.objects)
		if (o.id == id) return &o;
	return nullptr;
}
SO::Decal* Dec(SO& m, int id) {
	for (SO::Decal& d : m.decals)
		if (d.id == id) return &d;
	return nullptr;
}
SO::Rig* RigOf(SO& m, int id) {
	for (SO::Rig& r : m.rigs)
		if (r.id == id) return &r;
	return nullptr;
}

int AddProp(SO& m, const std::string& model, SO::Pt at) {
	SO::Prop p;
	p.id = g_nextProp++;
	p.model = model;
	p.name = NameOf(model);
	p.effect = IsFx(model);
	for (const CatalogEntry& e : kCatalog)
		if (model == e.model) { p.folder = e.folder; p.source = e.source; }
	m.props.push_back(p);
	g_propAt[p.id] = at;
	return p.id;
}

int AddEnv(SO& m, const std::string& kind, const std::string& asset) {
	SO::EnvObject o;
	o.id = g_nextEnv++;
	o.kind = kind;
	o.asset = asset;
	if (kind == "spot") { o.color[0] = 1.0f; o.color[1] = 0.86f; o.color[2] = 0.62f; o.intensity = 6.0f; o.range = 600.0f; o.shadows = true; }
	else if (kind == "point") { o.intensity = 3.0f; o.range = 300.0f; }
	else if (kind == "area") { o.intensity = 4.0f; o.width = 96.0f; o.height = 48.0f; }
	else if (kind == "camera") { o.fov = 70.0f; o.render = false; }
	m.objects.push_back(o);
	g_envAt[o.id] = Pt(0.30f + 0.07f * (float)(o.id % 7), 0.28f + 0.05f * (float)(o.id % 4));
	if (kind == "camera") {
		SO::Rig r;
		r.id = o.id;
		r.mounts = { { "eyes", "Eyes" }, { "head", "Head" } };
		m.rigs.push_back(r);
	}
	return o.id;
}

void ClearProps(SO& m) {
	m.props.clear();
	g_propAt.clear();
	m.selectedProp = 0;
	m.held = false;
}

// ---------------------------------------------------------------------------------------------- props

bool PropsLine(SO& m, const std::vector<std::string>& t) {
	const std::string v = W(t, 2);
	if (v == "search") {
		m.query = W(t, 3);
		m.category = t.size() > 4 ? t[4] : "all";
		m.limit = I(t, 5, 24);
		RunSearch(m);
	} else if (v == "preview") {
		g_preview = W(t, 3) == "off" ? std::string() : W(t, 3);
	} else if (v == "place") {
		m.placing = true;
		m.placingName = NameOf(W(t, 3));
		g_preview = W(t, 3);
	} else if (v == "cancel") {
		m.placing = false;
		m.placingName.clear();
		m.brush.active = false;
	} else if (v == "drop") {
		if (m.placing && !g_preview.empty()) m.selectedProp = AddProp(m, g_preview, Pt(0.5f, 0.62f));
		m.placing = false;
		m.placingName.clear();
	} else if (v == "hover") {
		// the placement follows the cursor: nothing to show in the stand-in
	} else if (v == "hoverat") {
		const float u = F(t, 3, -1), vv = F(t, 4, -1);
		m.hover = SO::Hover();
		if (u >= 0.0f)
			for (const auto& at : g_propAt) {
				const SO::Prop* p = m.FindProp(at.first);
				if (!p || !p->visible || p->effect) continue;
				if (std::fabs(at.second.x - u) < 0.04f && std::fabs(at.second.y - vv) < 0.06f) {
					m.hover.valid = true;
					m.hover.name = p->name;
					m.hover.kind = "asset";
					m.hover.at = at.second;
					BoxAround(m.hover.bounds, at.second, 0.035f * p->scale, 0.056f * p->scale);
					m.hover.hasBounds = true;
				}
			}
	} else if (v == "pick" || v == "pickgrab") {
		const float u = F(t, 3), vv = F(t, 4);
		m.selectedProp = 0;
		m.selectedEnv = 0;
		for (const auto& at : g_propAt) {
			const SO::Prop* p = m.FindProp(at.first);
			if (p && p->visible && std::fabs(at.second.x - u) < 0.04f && std::fabs(at.second.y - vv) < 0.06f) m.selectedProp = p->id;
		}
		if (!m.selectedProp)
			for (const auto& at : g_envAt)
				if (std::fabs(at.second.x - u) < 0.02f && std::fabs(at.second.y - vv) < 0.03f) m.selectedEnv = at.first;
		if (v == "pickgrab" && m.selectedProp) m.grab = "move";
	} else if (v == "grab") {
		m.grab = W(t, 4);
	} else if (v == "drag") {
		if (SO::Prop* p = PropOf(m, m.selectedProp))
			if (!p->locked && m.grab == "move") g_propAt[p->id] = Pt(F(t, 3), F(t, 4));
	} else if (v == "release") {
		m.grab.clear();
	} else if (v == "select") {
		m.selectedProp = I(t, 3);
		if (m.selectedProp) m.selectedEnv = 0;
	} else if (v == "set") {
		SO::Prop* p = PropOf(m, I(t, 3));
		if (!p) return true;
		const std::string f = W(t, 4), val = W(t, 5);
		if (f == "visible") p->visible = On(val);
		else if (f == "render") p->render = On(val);
		else if (f == "locked") p->locked = On(val);
		else if (f == "solid") p->solid = On(val);
		else if (f == "group") p->group = Rest(t, 5) == "-" ? std::string() : Rest(t, 5);
		else if (f == "scale") p->scale = F(t, 5, 1.0f);
		else if (f == "pitch") p->ang[0] = F(t, 5);
		else if (f == "yaw") p->ang[1] = F(t, 5);
		else if (f == "roll") p->ang[2] = F(t, 5);
		else if (f == "play") p->play = val == "off" ? std::string() : val;
		else if (f == "playlife") p->playLife = F(t, 5);
		else if (f == "playtick") p->playTick = 41870;
	} else if (v == "remove") {
		for (size_t i = 3; i < t.size(); ++i) {
			const int id = I(t, i);
			m.props.erase(std::remove_if(m.props.begin(), m.props.end(), [id](const SO::Prop& p) { return p.id == id; }), m.props.end());
			g_propAt.erase(id);
			if (m.selectedProp == id) m.selectedProp = 0;
		}
	} else if (v == "duplicate" || v == "paste") {
		if (const SO::Prop* p = m.FindProp(I(t, 3))) {
			const SO::Prop copy = *p;
			const SO::Pt at = g_propAt.count(copy.id) ? g_propAt[copy.id] : Pt(0.5f, 0.6f);
			const int id = AddProp(m, copy.model, Pt(at.x + 0.04f, at.y + 0.01f));
			SO::Prop* n = PropOf(m, id);
			n->scale = copy.scale;
			n->group = copy.group;
			for (int i = 0; i < 3; ++i) n->ang[i] = copy.ang[i];
			m.selectedProp = id;
		}
	} else if (v == "fire") {
		if (SO::Prop* p = PropOf(m, I(t, 3))) p->playing = !p->playing;
	} else if (v == "undo") {
		m.propsMessage = "Undid the last change";
	} else if (v == "floor" || v == "here" || v == "goto") {
		m.propsMessage.clear();
	} else if (v == "restore") {
		m.held = false;
	} else if (v == "clear") {
		ClearProps(m);
	} else if (v == "paint") {
		const std::string w = W(t, 3);
		if (w == "start" || w == "models" || w == "add") {
			if (w != "add") m.brush.models.clear();
			for (size_t i = 4; i < t.size(); ++i) m.brush.models.push_back(t[i]);
			if (w == "start") { m.brush.active = true; m.brush.count = 0; }
			m.brush.name = m.brush.models.size() > 1 ? std::to_string(m.brush.models.size()) + " models"
				: m.brush.models.empty() ? std::string() : NameOf(m.brush.models[0]);
		} else if (w == "stop") m.brush.active = false;
		else if (w == "set") {
			const std::string k = W(t, 4);
			const float val = F(t, 5);
			if (k == "radius") m.brush.radius = val;
			else if (k == "spacing") m.brush.spacing = val;
			else if (k == "density") m.brush.density = val / 100.0f;
			else if (k == "size") m.brush.size = val;
			else if (k == "jitter") m.brush.jitter = val;
			else if (k == "turn") m.brush.turn = val;
			else if (k == "erase") m.brush.erasing = val > 0.5f;
		} else if (w == "stroke") ++m.brush.count;
	} else
		return false;
	Project(m);
	return true;
}

// ---------------------------------------------------------------------------------------- environment

bool EnvLine(SO& m, const std::vector<std::string>& t) {
	const std::string v = W(t, 2);
	if (v == "add") {
		const std::string kind = W(t, 3);
		int id = 0;
		if (kind == "obj") {
			const std::string file = W(t, 4);
			const size_t dot = file.find_last_of('.');
			id = AddEnv(m, dot == std::string::npos ? "obj" : Lower(file.substr(dot + 1)), file);
		} else if (kind == "point" || kind == "spot" || kind == "area" || kind == "camera") id = AddEnv(m, kind, "");
		else return false;
		m.selectedEnv = id;
		m.selectedProp = 0;
	} else if (v == "select") {
		m.selectedEnv = I(t, 3);
		if (m.selectedEnv) m.selectedProp = 0;
	} else if (v == "object") {
		SO::EnvObject* o = Obj(m, I(t, 3));
		if (!o) return true;
		const std::string f = W(t, 4);
		const float val = F(t, 5);
		if (f == "enabled") o->enabled = On(W(t, 5));
		else if (f == "render") o->render = On(W(t, 5));
		else if (f == "locked") o->locked = On(W(t, 5));
		else if (f == "shadows") o->shadows = On(W(t, 5));
		else if (f == "cameraVisible") o->cameraVisible = On(W(t, 5));
		else if (f == "materialEnabled") o->materialEnabled = On(W(t, 5));
		else if (f == "group") o->group = Rest(t, 5) == "-" ? std::string() : Rest(t, 5);
		else if (f == "clip") o->clip = W(t, 5) == "-" ? std::string() : W(t, 5);
		else if (f == "clipSpeed") o->clipSpeed = val;
		else if (f == "intensity") o->intensity = val;
		else if (f == "range") o->range = val;
		else if (f == "cone") o->cone = val;
		else if (f == "width") o->width = val;
		else if (f == "height") o->height = val;
		else if (f == "sourceRadius") o->sourceRadius = val;
		else if (f == "roughness") o->roughness = val;
		else if (f == "metallic") o->metallic = val;
		else if (f == "emission") o->emission = val;
		else if (f == "fov") o->fov = val;
		else if (f == "r" || f == "colorR" || f == "red") o->color[0] = val;
		else if (f == "g" || f == "colorG" || f == "green") o->color[1] = val;
		else if (f == "b" || f == "colorB" || f == "blue") o->color[2] = val;
		else if (f == "pitch") o->angles[0] = val;
		else if (f == "yaw") o->angles[1] = val;
		else if (f == "roll") o->angles[2] = val;
		else if (f == "scaleX") o->scale[0] = val;
		else if (f == "scaleY") o->scale[1] = val;
		else if (f == "scaleZ") o->scale[2] = val;
	} else if (v == "texture") {
		SO::EnvObject* o = Obj(m, I(t, 3));
		if (!o) return true;
		const std::string ch = W(t, 4), file = W(t, 5) == "-" ? std::string() : W(t, 5);
		if (ch == "albedo") o->albedoTexture = file;
		else if (ch == "normal") o->normalTexture = file;
		else if (ch == "roughness") o->roughnessTexture = file;
	} else if (v == "remove") {
		const int id = I(t, 3);
		m.objects.erase(std::remove_if(m.objects.begin(), m.objects.end(), [id](const SO::EnvObject& o) { return o.id == id; }), m.objects.end());
		m.rigs.erase(std::remove_if(m.rigs.begin(), m.rigs.end(), [id](const SO::Rig& r) { return r.id == id; }), m.rigs.end());
		g_envAt.erase(id);
		if (m.selectedEnv == id) m.selectedEnv = 0;
		if (m.editing == id) m.editing = 0;
	} else if (v == "duplicate") {
		if (const SO::EnvObject* o = m.FindObject(I(t, 3))) {
			SO::EnvObject copy = *o;
			copy.id = g_nextEnv++;
			const SO::Pt at = g_envAt.count(o->id) ? g_envAt[o->id] : Pt(0.5f, 0.4f);
			m.objects.push_back(copy);
			g_envAt[copy.id] = Pt(at.x + 0.05f, at.y);
			m.selectedEnv = copy.id;
		}
	} else if (v == "edit") {
		const std::string w = W(t, 3);
		if (w == "start") { m.editing = I(t, 4); m.selectedEnv = m.editing; }
		else if (w == "stop") m.editing = 0;
		else if (w == "begin") m.editDragging = true;
		else if (w == "drag") {
			if (m.editDragging && m.editing && g_envAt.count(m.editing)) g_envAt[m.editing] = Pt(F(t, 4), F(t, 5));
		} else if (w == "commit") { m.editDragging = false; ++m.editRevision; }
	} else if (v == "folder") {
		m.envMessage = "Opened the meshes folder";
	} else if (v == "rescan") {
		m.envMessage = "Found " + std::to_string(m.meshFiles.size()) + " meshes";
	} else
		return false;
	Project(m);
	return true;
}

// ------------------------------------------------------------------------------------------------ rig

bool RigLine(SO& m, const std::vector<std::string>& t) {
	const std::string v = W(t, 2);
	SO::Rig* r = RigOf(m, I(t, 3));
	if (v == "parent" && r) {
		r->parent = W(t, 4);
		r->attached = r->parent != "none";
		r->who = W(t, 5);
		r->mount = W(t, 6);
		r->player = r->parent == "player" ? r->who : std::string();
	} else if (v == "mount" && r) r->mount = W(t, 4);
	else if (v == "missing" && r) r->missing = W(t, 4);
	else if (v == "animate" && r) {
		r->animated = W(t, 4) == "on";
		if (!r->animated) r->keys = 0;
	} else if (v == "set" && r) {
		static const char* const kKeys[7] = { "forward", "right", "up", "pitch", "yaw", "roll", "fov" };
		for (int i = 0; i < 7; ++i)
			if (W(t, 4) == kKeys[i]) r->local[i] = F(t, 5);
	} else if (v == "lookthrough") m.lookThrough = W(t, 4) == "off" ? 0 : I(t, 3);
	else if (v == "place") m.rigMessage = "Placed at the camera";
	else if (v == "goto") m.rigMessage.clear();
	return true;
}

// ---------------------------------------------------------------------------------------------- decals

bool DecalLine(SO& m, const std::vector<std::string>& t) {
	const std::string v = W(t, 2);
	if (v == "add") {
		SO::Decal d;
		d.id = g_nextDecal++;
		d.kind = W(t, 3);
		d.name = d.kind + " " + std::to_string(d.id);
		if (d.kind == "text") d.text = "MID";
		if (d.kind == "route") d.ang[0] = 90;
		m.decals.push_back(d);
		m.selectedDecal = d.id;
		return true;
	}
	if (v == "grab" || v == "drag" || v == "release") return true;
	SO::Decal* d = Dec(m, I(t, 3));
	if (v == "select") m.selectedDecal = I(t, 3);
	else if (v == "remove") {
		const int id = I(t, 3);
		m.decals.erase(std::remove_if(m.decals.begin(), m.decals.end(), [id](const SO::Decal& x) { return x.id == id; }), m.decals.end());
		if (m.selectedDecal == id) m.selectedDecal = m.decals.empty() ? 0 : m.decals.back().id;
	} else if (v == "duplicate" && d) {
		SO::Decal copy = *d;
		copy.id = g_nextDecal++;
		copy.name += " copy";
		m.decals.push_back(copy);
		m.selectedDecal = copy.id;
	} else if (v == "place") {
		// moved onto the wall in front of the camera
	} else if (v == "pickmedia" && d) {
		d->mediaPath = W(t, 4) == "video" ? "C:/Users/you/Videos/intro.mp4" : "C:/Users/you/Pictures/team_logo.png";
	} else if (v == "route" && d) {
		const std::string w = W(t, 4);
		if (w == "addpoint") ++d->routeCount;
		else if (w == "undo" && d->routeCount > 0) --d->routeCount;
	} else if (v == "attach" && d) {
		d->attachObjectId = W(t, 4) == "off" ? -1 : I(t, 4);
	} else if (v == "set" && d) {
		const std::string f = W(t, 4);
		const float val = F(t, 5);
		if (f == "enabled") d->enabled = On(W(t, 5));
		else if (f == "text") d->text = Rest(t, 5);
		else if (f == "fontSize") d->fontSize = val;
		else if (f == "outline") d->outline = On(W(t, 5));
		else if (f == "videoSpeed") d->videoSpeed = val;
		else if (f == "videoLoop") d->videoLoop = On(W(t, 5));
		else if (f == "arrowHead") d->arrowHead = val;
		else if (f == "arrowShaft") d->arrowShaft = val;
		else if (f == "arrowPulse") d->arrowPulse = val;
		else if (f == "arrowDashed") d->arrowDashed = On(W(t, 5));
		else if (f == "routeProgress") d->routeProgress = val;
		else if (f == "routeDuration") d->routeDuration = val;
		else if (f == "routeWidth") d->routeWidth = val;
		else if (f == "routeAnimate") d->routeAnimate = On(W(t, 5));
		else if (f == "routeDashed") d->routeDashed = On(W(t, 5));
		else if (f == "routeArrowCap") d->routeArrowCap = On(W(t, 5));
		else if (f == "width") d->width = val;
		else if (f == "height") d->height = val;
		else if (f == "depth") d->depth = val;
		else if (f == "pitch") d->ang[0] = val;
		else if (f == "yaw") d->ang[1] = val;
		else if (f == "roll") d->ang[2] = val;
		else if (f == "blend") d->blend = W(t, 5);
		else if (f == "opacity") d->color[3] = val;
		else if (f == "skipPlayers") d->skipPlayers = On(W(t, 5));
		else if (f == "color") { d->color[0] = F(t, 5); d->color[1] = F(t, 6); d->color[2] = F(t, 7); }
	}
	return true;
}

// ------------------------------------------------------------------------------------------- altenv

void AltMaps(SO::AltEnv& a) {
	struct M { const char* map; const char* title; const char* addon; int alike; int layout; long long added; bool tiny; };
	static const M kMaps[] = {
		{ "de_mirage_night", "Mirage Night", "3070923343", 96, 94, 1764547200, false },
		{ "de_mirage_rain", "Rainy Mirage", "3105214455", 93, -1, 1762041600, false },
		{ "de_inferno", "Inferno", "", 31, -1, 0, false },
		{ "de_dust2", "Dust II", "", 28, -1, 0, false },
		{ "de_nuke", "Nuke", "", 12, -1, 0, false },
		{ "de_ancient", "Ancient", "", 22, -1, 0, false },
		{ "de_anubis", "Anubis", "", 25, -1, 0, false },
		{ "de_vertigo", "Vertigo", "", 9, -1, 0, false },
		{ "de_overpass", "Overpass", "", 18, -1, 0, false },
		{ "de_train", "Train", "", 15, -1, 0, false },
		{ "aim_mirage_box", "Mirage aim box", "3011122233", 52, 40, 1759363200, false },
		{ "workshop_preview", "Workshop preview", "2999111000", 0, -1, 1755000000, true },
		{ "de_mirage", "Mirage", "", 100, 100, 0, false },
	};
	a.maps.clear();
	const std::string q = Lower(a.listQuery);
	for (const M& e : kMaps) {
		const std::string hay = Lower(std::string(e.map) + " " + e.title);
		if (!q.empty() && hay.find(q) == std::string::npos) continue;
		SO::MapEntry m;
		m.map = e.map; m.title = e.title; m.addon = e.addon; m.alike = e.alike; m.layout = e.layout; m.added = e.added; m.tiny = e.tiny;
		a.maps.push_back(m);
	}
	if (a.listSort == "name")
		std::sort(a.maps.begin(), a.maps.end(), [](const SO::MapEntry& x, const SO::MapEntry& y) { return x.title < y.title; });
	else if (a.listSort == "recent")
		std::sort(a.maps.begin(), a.maps.end(), [](const SO::MapEntry& x, const SO::MapEntry& y) { return x.added > y.added; });
	else
		std::sort(a.maps.begin(), a.maps.end(), [](const SO::MapEntry& x, const SO::MapEntry& y) { return x.alike > y.alike; });
}

void AltPictures(SO::AltEnv& a) {
	a.demoPic.valid = true;
	a.demoPic.x0 = -3230; a.demoPic.y0 = -2780; a.demoPic.w = 4800; a.demoPic.h = 4300;
	a.mapPic = SO::MapPic();
	a.haveFit = a.haveLanding = false;
	if (a.pick.empty()) return;
	a.mapPic.valid = true;
	a.mapPic.version = (unsigned)a.pick.size();
	a.mapPic.x0 = -3400; a.mapPic.y0 = -3000; a.mapPic.w = 5200; a.mapPic.h = 4700;
	a.haveFit = true;
	a.fitFloor = a.pick.find("mirage") != std::string::npos ? 0.91f : 0.34f;
	a.fitPlayers = a.fitFloor * 0.95f;
	a.fitSamples = 412;
	a.haveLanding = true;
	const float off = std::min(1.0f, (std::fabs(a.draft[0]) + std::fabs(a.draft[1])) / 3000.0f + std::fabs(a.draft[3]) / 180.0f);
	a.landOn = std::max(0.05f, a.fitFloor - off);
	a.landFloating = (1.0f - a.landOn) * 0.4f;
	a.landUnder = (1.0f - a.landOn) * 0.25f;
	a.landOutside = std::max(0.0f, 1.0f - a.landOn - a.landFloating - a.landUnder);
}

bool AltLine(SO& m, const std::vector<std::string>& t) {
	SO::AltEnv& a = m.alt;
	const std::string v = W(t, 2);
	if (v == "view") a.view = W(t, 3) == "on";
	else if (v == "maps") AltMaps(a);
	else if (v == "list") {
		if (W(t, 3) == "find") a.listQuery = Rest(t, 4);
		else if (W(t, 3) == "sort") a.listSort = W(t, 4);
		AltMaps(a);
	} else if (v == "pick") {
		if (W(t, 3) == "none") { a.pick.clear(); a.pickTitle.clear(); a.pickAddon.clear(); }
		else {
			a.pick = W(t, 3);
			a.pickAddon = W(t, 4);
			a.pickTitle.clear();
			for (const SO::MapEntry& e : a.maps)
				if (e.map == a.pick) a.pickTitle = e.title;
			for (float& d : a.draft) d = 0.0f;
		}
		a.dirty = a.enabled;
	} else if (v == "align") {
		for (int i = 0; i < 4; ++i) a.draft[i] = F(t, 3 + (size_t)i);
		a.dirty = a.enabled;
	} else if (v == "turn") {
		float yaw = a.draft[3] + F(t, 3);
		if (yaw > 180.0f) yaw -= 360.0f;
		if (yaw <= -180.0f) yaw += 360.0f;
		a.draft[3] = yaw;
		a.dirty = a.enabled;
	} else if (v == "auto") {
		a.draft[0] = 12.0f; a.draft[1] = -36.0f; a.draft[2] = 8.0f; a.draft[3] = 0.0f;
		a.status = "Matched the floors: 91% alike.";
	} else if (v == "reset") {
		for (float& d : a.draft) d = 0.0f;
		a.dirty = a.enabled;
	} else if (v == "props") {
		a.props = !a.props;
	} else if (v == "apply") {
		a.enabled = true; a.copy = true; a.dirty = false;
		a.applied = a.pick; a.appliedTitle = a.pickTitle;
		a.status.clear();
	} else if (v == "off") {
		a.enabled = false; a.copy = false; a.dirty = false;
		a.applied.clear(); a.appliedTitle.clear();
	} else
		return false;
	AltPictures(a);
	return true;
}

} // namespace

void InitSceneObjects(Model& model) {
	SO& m = model.sceneObjects;
	m = SO();
	g_propAt.clear();
	g_envAt.clear();
	g_nextProp = 20; g_nextEnv = 10; g_nextDecal = 4;
	m.map = "de_mirage";
	m.lit = true;

	// CS2 assets: two crates grouped as "A site crates", a palm left hidden, and a fire effect.
	const int c1 = AddProp(m, "models/props/de_dust/hr_dust/dust_crates/dust_crate_style_01_32x32x32.vmdl", Pt(0.38f, 0.64f));
	const int c2 = AddProp(m, "models/props/de_dust/hr_dust/dust_crates/dust_crate_style_02_64x64x64.vmdl", Pt(0.45f, 0.66f));
	const int palm = AddProp(m, "models/props_foliage/tree_palm_a.vmdl", Pt(0.72f, 0.52f));
	const int fire = AddProp(m, "particles/burning_fx/fire_large.vpcf", Pt(0.60f, 0.70f));
	PropOf(m, c1)->group = "A site crates";
	PropOf(m, c2)->group = "A site crates";
	PropOf(m, c2)->ang[1] = 35.0f;
	PropOf(m, c2)->scale = 1.25f;
	PropOf(m, palm)->visible = false;
	PropOf(m, fire)->play = "kill";
	PropOf(m, fire)->playLife = 4.0f;
	// A spot light over A, a point light in jungle, a mesh and a camera object.
	const int spot = AddEnv(m, "spot", "");
	g_envAt[spot] = Pt(0.42f, 0.30f);
	SO::EnvObject* sp = Obj(m, spot);
	sp->angles[0] = 62.0f; sp->angles[1] = -140.0f; sp->cone = 38.0f;
	const int point = AddEnv(m, "point", "");
	g_envAt[point] = Pt(0.24f, 0.42f);
	SO::EnvObject* pt = Obj(m, point);
	pt->color[0] = 0.55f; pt->color[1] = 0.75f; pt->color[2] = 1.0f;
	const int mesh = AddEnv(m, "glb", "market_stall.glb");
	g_envAt[mesh] = Pt(0.80f, 0.62f);
	SO::EnvObject* ms = Obj(m, mesh);
	ms->clips = { "idle", "sway" };
	ms->materialEnabled = true;
	ms->albedoTexture = "stall_albedo.png";
	const int cam = AddEnv(m, "camera", "");
	g_envAt[cam] = Pt(0.15f, 0.25f);
	m.meshFiles = { "market_stall.glb", "awning.obj", "banner_mvm.gltf" };
	m.textures = { "stall_albedo.png", "stall_normal.png", "logo_mvm.png" };
	m.rigPlayers = { { 3, "poo", 3, true }, { 4, "Ryder", 3, true }, { 8, "Vale", 2, true }, { 9, "Juno", 2, false } };
	m.rigGrenades = { { 14, "g14", "smoke", "Ryder", 41200, true } };
	m.rigDropped = { { 21, "AK-47" } };
	m.playerMounts = { { "eyes", "Eyes" }, { "head", "Head" }, { "chest", "Chest" }, { "hand_R", "Right hand" } };
	m.weaponMounts = { { "muzzle", "Muzzle" }, { "scope", "Scope" } };
	m.selectedProp = c2;
	RunSearch(m);

	// Two decals: a wall logo and a floor route.
	SO::Decal logo;
	logo.id = 1; logo.name = "Team logo"; logo.kind = "image"; logo.mediaPath = "C:/Users/you/Pictures/team_logo.png";
	logo.width = 128; logo.height = 128;
	SO::Decal route;
	route.id = 2; route.name = "B rush"; route.kind = "route"; route.routeCount = 5; route.routeAnimate = true; route.routeArrowCap = true;
	route.color[0] = 1.0f; route.color[1] = 0.8f; route.color[2] = 0.2f;
	m.decals = { logo, route };
	m.selectedDecal = 1;

	m.heat.on = true;
	m.heat.state = "ready";
	m.heat.round = 8;
	m.heat.rounds = 24;
	m.heat.players = 6;

	SO::AltEnv& a = m.alt;
	a.demo = true;
	a.demoMap = "de_mirage";
	a.demoTitle = "Mirage";
	a.props = true;
	a.players = { { -1200, 600, 3 }, { -800, -400, 3 }, { 200, 300, 2 }, { 650, -900, 2 }, { -300, 1100, 3 } };
	AltMaps(a);
	AltPictures(a);
	Project(m);
}

bool SimulateSceneObjects(Model& model, const std::string& line) {
	const std::vector<std::string> t = Split(line);
	if (t.empty()) return false;
	SO& m = model.sceneObjects;
	// Map lights (LookStandin applied them to the Look model and passed them on).
	if (t[0] == "mirv_relight") return t.size() > 1 && (t[1] == "lighteditor" || t[1] == "lights");
	if (t[0] != "mirv_filmmaker" || t.size() < 2) return false;
	const std::string& sub = t[1];
	if (sub == "props") return PropsLine(m, t);
	if (sub == "environment") {
		// The game has one environment message, read by both models; the Look footer shows it.
		const bool ok = EnvLine(m, t);
		if (ok && !m.envMessage.empty()) model.look.message = m.envMessage;
		return ok;
	}
	if (sub == "rig") return RigLine(m, t);
	if (sub == "decals") return DecalLine(m, t);
	if (sub == "altenv") return AltLine(m, t);
	if (sub == "heatmap") {
		const std::string v = W(t, 2);
		if (v == "on") m.heat.on = true;
		else if (v == "off") m.heat.on = false;
		else if (v == "radius") m.heat.radius = F(t, 3, 1500.0f);
		else if (v == "teams") m.heat.teams = W(t, 3);
		else return false;
		return true;
	}
	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
