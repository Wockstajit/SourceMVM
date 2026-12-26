// Config › Scene stand-ins: the Scene Editor on, three tracks (two recorded takes and a placed actor)
// with animation cues, the second one selected, a small animation catalog, and a simulator for the
// `mirv_filmmaker sceneeditor ...` and `mirv_filmmaker takes save|load scene` lines the section queues.
// The props it lists are SceneObjectsStandin.cpp's, which also takes the `props ...` lines.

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

using SE = SceneEditorModel;

SE::Pt P(float x, float y) {
	SE::Pt p;
	p.x = x;
	p.y = y;
	p.visible = true;
	return p;
}

SE::Cue MakeCue(int start, int dur, const char* clip, const char* name, bool loop) {
	SE::Cue c;
	c.startTick = start;
	c.durationTicks = dur;
	c.clip = clip;
	c.display = name;
	c.loop = loop;
	c.blendIn = 0.2f;
	c.blendOut = 0.25f;
	return c;
}

// How far the walk's one pulled point was dragged, and where that drag began.
float s_pullX = 0.0f, s_pullY = 0.08f, s_grabX = 0.0f, s_grabY = 0.0f;

// Where each track's badge and dot sit over the board's picture, and the selected one's gizmo.
void Project(SE& se) {
	static const float spots[][2] = { { 0.34f, 0.62f }, { 0.55f, 0.58f }, { 0.72f, 0.66f }, { 0.46f, 0.70f }, { 0.62f, 0.52f } };
	for (size_t i = 0; i < se.tracks.size(); ++i) {
		SE::Track& t = se.tracks[i];
		const float* s = spots[i % 5];
		const float x = s[0] + t.offsetPos[0] * 0.0006f, y = s[1] - t.offsetPos[1] * 0.0004f - t.offsetPos[2] * 0.0006f;
		t.scrubScreen = P(x, y);
		t.startScreen = P(x, y - 0.11f);
	}
	se.trackGizmo = SE::Gizmo();
	if (const SE::Track* t = se.SelectedTrack()) {
		const SE::Pt o = P(t->scrubScreen.x, t->scrubScreen.y - 0.05f);
		se.trackGizmo.valid = true;
		se.trackGizmo.origin = o;
		const float yaw = t->offsetYaw * 0.0174533f;
		se.trackGizmo.axes[0] = P(o.x + 0.06f * std::cos(yaw), o.y + 0.03f * std::sin(yaw));
		se.trackGizmo.axes[1] = P(o.x - 0.035f, o.y + 0.03f);
		se.trackGizmo.axes[2] = P(o.x, o.y - 0.1f);
		for (int k = 0; k < 32; ++k) {
			const float a = (float)k * 6.2831853f / 32.0f;
			se.trackGizmo.yawRing.push_back(P(o.x + std::cos(a) * 0.05f, o.y + 0.04f + std::sin(a) * 0.02f));
		}
	}
	// The selected take's walk: a curve through its dot, with the points a drag pulled aside.
	se.pathLine.clear();
	se.pathMarks.clear();
	se.pathEditable = false;
	if (const SE::Track* t = se.SelectedTrack()) {
		se.pathEditable = !t->placedActor;
		if (se.pathMode && se.pathEditable) {
			const SE::Pt o = t->scrubScreen;
			for (int k = 0; k <= 40; ++k) {
				const float f = (float)k / 40.0f, bump = std::exp(-(f - 0.7f) * (f - 0.7f) * 60.0f);
				se.pathLine.push_back(P(o.x - 0.12f + 0.3f * f + (se.pathBends ? s_pullX * bump : 0.0f),
					o.y + 0.03f + 0.05f * std::sin(f * 5.0f) + (se.pathBends ? s_pullY * bump : 0.0f)));
			}
			if (se.pathBends) se.pathMarks.push_back({ se.pathLine[28], se.pathSelected });
		}
	}
	// The selected track's height curve: a hop in the middle.
	se.graph = SE::Graph();
	if (const SE::Track* t = se.SelectedTrack()) {
		se.graph.valid = true;
		se.graph.startTick = t->delayTicks;
		se.graph.endTick = t->delayTicks + t->durationTicks;
		se.graph.minVal = -168.0f;
		se.graph.maxVal = -120.0f;
		const int n = 64;
		for (int k = 0; k <= n; ++k) {
			const float f = (float)k / (float)n;
			const float base = se.channel == SE::Channel::AnimWeight ? 0.0f : -168.0f;
			float v = base + (se.channel == SE::Channel::AnimWeight ? 1.0f : 40.0f) * std::max(0.0f, std::sin((f - 0.4f) * 3.14159f * 4.0f)) * (f > 0.4f && f < 0.65f ? 1.0f : 0.0f);
			if (se.channel == SE::Channel::Speed) v = 120.0f + 60.0f * std::sin(f * 6.0f);
			if (se.channel == SE::Channel::Yaw) v = -40.0f + 80.0f * f;
			se.graph.samples.push_back({ t->delayTicks + (int)(f * (float)t->durationTicks), v });
		}
		float lo = 1e9f, hi = -1e9f;
		for (const auto& s : se.graph.samples) { lo = std::min(lo, s.value); hi = std::max(hi, s.value); }
		se.graph.minVal = lo;
		se.graph.maxVal = hi > lo ? hi : lo + 1.0f;
	}
	int len = 64;
	for (const SE::Track& t : se.tracks) len = std::max(len, t.delayTicks + t.durationTicks);
	se.lengthTicks = len;
}

std::vector<std::string> Words(const std::string& line) {
	std::istringstream is(line);
	std::vector<std::string> out;
	std::string w;
	while (is >> w) out.push_back(w);
	return out;
}

int I(const std::vector<std::string>& t, size_t i) { return i < t.size() ? std::atoi(t[i].c_str()) : 0; }
float F(const std::vector<std::string>& t, size_t i) { return i < t.size() ? (float)std::atof(t[i].c_str()) : 0.0f; }

SE::Track* TrackAt(SE& se, int i) { return (i >= 0 && i < (int)se.tracks.size()) ? &se.tracks[(size_t)i] : nullptr; }

const SE::Clip* FindClip(const SE& se, const std::string& id) {
	for (const SE::Clip& c : se.catalog)
		if (c.id == id) return &c;
	return nullptr;
}

} // namespace

void InitSceneEditor(Model& m) {
	SE& se = m.sceneEditor;
	se = SE();
	se.available = true;
	se.sceneSaved = true;
	se.enabled = true;
	se.cursor = true;
	se.loop = true;
	se.tickRate = 64.0f;
	se.playheadTick = 150;

	SE::Track a;
	a.name = "Take 1";
	a.team = 2;
	a.durationTicks = 384;
	a.cues.push_back(MakeCue(40, 96, "hla_signal_advance", "Signal advance", false));
	se.tracks.push_back(a);

	SE::Track b;
	b.name = "Take 2";
	b.team = 3;
	b.delayTicks = 64;
	b.durationTicks = 320;
	b.offsetPos[0] = 24.0f;
	b.offsetPos[2] = -8.0f;
	b.offsetYaw = 35.0f;
	b.cues.push_back(MakeCue(0, 128, "hla_combat_idle", "Combat idle", true));
	b.cues.push_back(MakeCue(160, 80, "hla_reload_rifle", "Reload rifle", false));
	se.tracks.push_back(b);

	SE::Track c;
	c.name = "Actor 3";
	c.team = 2;
	c.placedActor = true;
	c.delayTicks = 128;
	c.durationTicks = 256;
	c.cues.push_back(MakeCue(0, 192, "hla_cheer", "Cheer", true));
	se.tracks.push_back(c);

	se.selKind = SE::Sel::Track;
	se.selTrack = 1;

	const struct { const char* id; const char* name; int cat; float dur; bool loop; } clips[] = {
		{ "hla_combat_idle", "Combat idle", 4, 2.4f, true }, { "hla_walk_forward", "Walk forward", 0, 1.1f, true },
		{ "hla_run_forward", "Run forward", 0, 0.8f, true }, { "hla_crouch_idle", "Crouch idle", 1, 2.0f, true },
		{ "hla_reload_rifle", "Reload rifle", 2, 2.6f, false }, { "hla_signal_advance", "Signal advance", 3, 1.5f, false },
		{ "hla_signal_halt", "Signal halt", 3, 1.4f, false }, { "hla_cheer", "Cheer", 3, 3.0f, true },
		{ "hla_flinch_head", "Flinch (head)", 5, 0.7f, false }, { "hla_explosion_knockback", "Explosion knockback", 5, 2.2f, false },
		{ "hla_cinematic_lean_wall", "Lean on wall", 6, 4.0f, true },
	};
	for (const auto& k : clips) {
		SE::Clip clip;
		clip.id = k.id;
		clip.name = k.name;
		clip.category = k.cat;
		clip.duration = k.dur;
		clip.loopable = k.loop;
		se.catalog.push_back(clip);
	}
	Project(se);
}

bool SimulateSceneEditor(Model& m, const std::string& line) {
	SE& se = m.sceneEditor;
	const std::vector<std::string> t = Words(line);
	if (t.size() >= 4 && t[0] == "mirv_filmmaker" && t[1] == "takes" && (t[2] == "save" || t[2] == "load")) {
		se.status = t[2] == "save" ? "saved scene" : "loaded scene";
		if (t[2] == "save") se.sceneSaved = true;
		se.takesUnsaved = false;
		return true;
	}
	if (t.size() < 2 || t[0] != "mirv_filmmaker" || t[1] != "sceneeditor") return false;
	const std::string sub = t.size() > 2 ? t[2] : "toggle";
	if (sub == "on") se.enabled = se.available;
	else if (sub == "off") se.enabled = false;
	else if (sub == "toggle") se.enabled = !se.enabled && se.available;
	else if (sub == "cursor") se.cursor = t.size() > 3 ? (t[3] == "on" || t[3] == "1") : !se.cursor;
	else if (sub == "flycam") se.flyCam = t.size() > 3 && t[3] == "toggle" ? !se.flyCam : !(t.size() > 3 && (t[3] == "off" || t[3] == "0"));
	else if (sub == "mode") {
		se.rotate = t.size() > 3 && t[3] == "rotate";
		se.pathMode = t.size() > 3 && t[3] == "path";
		se.pathSelected = false;
	} else if (sub == "path") {
		const std::string what = t.size() > 3 ? t[3] : "";
		if (what == "grab") {
			s_grabX = F(t, 4) - (se.pathBends ? s_pullX : 0.0f);
			s_grabY = F(t, 5) - (se.pathBends ? s_pullY : 0.0f);
			se.dragging = true;
			se.pathSelected = se.pathBends > 0;
		} else if (what == "drag" && se.dragging) {
			s_pullX = F(t, 4) - s_grabX;
			s_pullY = F(t, 5) - s_grabY;
			se.pathBends = 1;
			se.pathSelected = true;
			se.pathFastest = 190.0f + 900.0f * std::hypot(s_pullX, s_pullY);
			se.takesUnsaved = true;
		} else if (what == "release") se.dragging = false;
		else if (what == "remove" || what == "clear") { se.pathBends = 0; se.pathSelected = false; se.pathFastest = 0.0f; }
	}
	else if (sub == "view") se.graphView = t.size() > 3 && t[3] == "graph";
	else if (sub == "channel") {
		const std::string ch = t.size() > 3 ? t[3] : "";
		se.channel = ch == "speed" ? SE::Channel::Speed : ch == "yaw" ? SE::Channel::Yaw : ch == "anim" ? SE::Channel::AnimWeight : SE::Channel::HeightZ;
	} else if (sub == "select") {
		const std::string what = t.size() > 3 ? t[3] : "";
		if (what == "track") { se.selKind = SE::Sel::Track; se.selTrack = I(t, 4); se.selProp = 0; }
		else if (what == "prop") { se.selKind = SE::Sel::Prop; se.selProp = I(t, 4); }
		else se.selKind = SE::Sel::None;
	} else if (sub == "pick") {
		const float u = F(t, 3), v = F(t, 4);
		int best = -1;
		float bestD = 0.065f;
		for (size_t i = 0; i < se.tracks.size(); ++i) {
			const SE::Pt& p = se.tracks[i].scrubScreen;
			const float d = std::hypot(p.x - u, (p.y - 0.05f) - v);
			if (se.tracks[i].enabled && d < bestD) { bestD = d; best = (int)i; }
		}
		if (best >= 0) { se.selKind = SE::Sel::Track; se.selTrack = best; se.selProp = 0; }
		else Simulate(m, "mirv_filmmaker props pick " + (t.size() > 4 ? t[3] + " " + t[4] : std::string("0 0")));
	} else if (sub == "grab") {
		se.dragging = se.selKind == SE::Sel::Track;
		se.dragTurn = t.size() > 3 && t[3] == "turn";
	} else if (sub == "drag") {
		if (SE::Track* k = se.dragging ? TrackAt(se, se.selTrack) : nullptr) {
			if (se.dragTurn) k->offsetYaw = (F(t, 3) - 0.5f) * 360.0f;
			else k->offsetPos[0] = (F(t, 3) - 0.5f) * 400.0f;
		}
	} else if (sub == "release" || sub == "cancel") {
		se.dragging = se.dragTurn = false;
		if (sub == "cancel") m.sceneObjects.placing = false;
	} else if (sub == "offset") {
		if (SE::Track* k = TrackAt(se, I(t, 3))) {
			for (int a = 0; a < 3; ++a) k->offsetPos[a] = F(t, 4 + a);
			k->offsetYaw = F(t, 7);
		}
	} else if (sub == "resetoffset") {
		if (SE::Track* k = TrackAt(se, I(t, 3))) { k->offsetPos[0] = k->offsetPos[1] = k->offsetPos[2] = 0.0f; k->offsetYaw = 0.0f; }
	} else if (sub == "snapfloor") {
		if (SE::Track* k = TrackAt(se, I(t, 3))) k->offsetPos[2] = 0.0f;
	} else if (sub == "delay") {
		if (SE::Track* k = TrackAt(se, I(t, 3))) k->delayTicks = std::max(0, I(t, 4));
	} else if (sub == "enable") {
		if (SE::Track* k = TrackAt(se, I(t, 3))) k->enabled = !(t.size() > 4 && (t[4] == "off" || t[4] == "0"));
	} else if (sub == "team") {
		if (SE::Track* k = TrackAt(se, I(t, 3))) k->team = t.size() > 4 && t[4] == "t" ? 2 : 3;
	} else if (sub == "holdfire") {
		if (SE::Track* k = TrackAt(se, I(t, 3))) k->holdFire = !(t.size() > 4 && (t[4] == "off" || t[4] == "0"));
	} else if (sub == "delete") {
		const int i = I(t, 3);
		if (i >= 0 && i < (int)se.tracks.size()) {
			se.tracks.erase(se.tracks.begin() + i);
			if (se.selTrack >= (int)se.tracks.size()) se.selTrack = (int)se.tracks.size() - 1;
			if (se.selTrack < 0 && se.selKind == SE::Sel::Track) se.selKind = SE::Sel::None;
		}
	} else if (sub == "cue") {
		const std::string what = t.size() > 3 ? t[3] : "";
		SE::Track* k = TrackAt(se, I(t, 4));
		if (!k) return true;
		if (what == "add") {
			const std::string clip = t.size() > 5 ? t[5] : "";
			const SE::Clip* cl = FindClip(se, clip);
			SE::Cue q = MakeCue(std::max(0, se.playheadTick - k->delayTicks), cl ? std::max(8, (int)(cl->duration * se.tickRate)) : 128, clip.c_str(),
				cl ? cl->name.c_str() : clip.c_str(), cl && cl->loopable);
			k->cues.push_back(q);
		} else {
			const int ci = I(t, 5);
			if (ci < 0 || ci >= (int)k->cues.size()) return true;
			SE::Cue& q = k->cues[(size_t)ci];
			if (what == "move") q.startTick = std::max(0, I(t, 6));
			else if (what == "edit") {
				q.speed = std::clamp(F(t, 6), 0.1f, 3.0f);
				q.loop = I(t, 7) != 0;
				q.upper = I(t, 8) != 0;
				q.blendIn = std::clamp(F(t, 9), 0.0f, 2.0f);
				q.blendOut = std::clamp(F(t, 10), 0.0f, 2.0f);
			} else if (what == "remove") k->cues.erase(k->cues.begin() + ci);
		}
	} else if (sub == "scrub") se.playheadTick = std::max(0, I(t, 3));
	else if (sub == "play") se.playing = true;
	else if (sub == "stop") se.playing = false;
	else if (sub == "loop") se.loop = !(t.size() > 3 && (t[3] == "off" || t[3] == "0"));
	else if (sub == "record") se.status = "Recording a take: press the record key again when you are done";
	else if (sub == "placeactor") {
		SE::Track k;
		k.name = "Actor " + std::to_string(se.tracks.size() + 1);
		k.team = 2;
		k.placedActor = true;
		k.durationTicks = 256;
		const std::string clip = t.size() > 3 ? t[3] : "";
		const SE::Clip* cl = FindClip(se, clip);
		k.cues.push_back(MakeCue(0, cl ? std::max(8, (int)(cl->duration * se.tickRate)) : 128, clip.c_str(), cl ? cl->name.c_str() : clip.c_str(), cl && cl->loopable));
		se.tracks.push_back(k);
		se.selKind = SE::Sel::Track;
		se.selTrack = (int)se.tracks.size() - 1;
	} else if (sub == "catalog" || sub == "status") {
		// The catalog is already filled.
	} else return false;
	for (const char* edit : { "offset", "resetoffset", "snapfloor", "delay", "enable", "team", "holdfire", "delete", "cue", "placeactor" })
		if (sub == edit) se.takesUnsaved = true;
	Project(se);
	return true;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
