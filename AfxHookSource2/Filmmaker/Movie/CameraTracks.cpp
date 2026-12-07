#include "CameraTracks.h"

#include "CameraPath.h"
#include "TimelinePlayhead.h"
#include "../Demo/DemoProjectStore.h"
#include "../Filmmaker.h"
#include "../Debug/MvmDebugLog.h"
#include "../FilmmakerCommandUtil.h"
#include "../Platform/JsonBuilder.h"
#include "../Platform/JsonParser.h"
#include "../../../Shared/AfxConsole.h"

#include <cmath>
#include <cstdlib>
#include <memory>
#include <sstream>

namespace Filmmaker {

namespace {

struct Slot {
	std::string name;
	std::string payload;   // the track's campath JSON; stale while it is the one being edited
	CamMarkers markers;    // parsed from payload, flown by eval (tracks not being edited only)
	PathSettings settings;
	CamPathEval eval;
};

std::vector<std::unique_ptr<Slot>> g_slots;
int g_active = 0;
std::vector<CameraCut> g_cuts;
bool g_follow = true;
std::wstring g_demo;

std::string DefaultName(int index) {
	if (index < 26) return std::string("Cam ") + (char)('A' + index);
	return "Cam " + std::to_string(index + 1);
}

std::string FreeName() {
	for (int i = 0; i < 64; ++i) {
		const std::string name = DefaultName(i);
		bool used = false;
		for (const auto& s : g_slots) used = used || s->name == name;
		if (!used) return name;
	}
	return DefaultName((int)g_slots.size());
}

void ParseSlot(Slot& s) {
	s.markers.DeleteAll();
	s.settings = PathSettings();
	int selected = -1;
	if (!s.payload.empty()) s.markers.Parse(s.payload, s.settings, selected);
	s.eval.UsePrivatePath();
	s.eval.Rebuild(s.markers, s.settings);
}

void EnsureOne() {
	if (!g_slots.empty()) return;
	auto s = std::make_unique<Slot>();
	s->name = DefaultName(0);
	s->eval.UsePrivatePath();
	g_slots.push_back(std::move(s));
	g_active = 0;
}

int KeysOf(int track) {
	if (track < 0 || track >= (int)g_slots.size()) return 0;
	return track == g_active ? CameraPathRef().Count() : g_slots[track]->markers.Count();
}

void KeyRange(int track, int& first, int& last) {
	first = last = 0;
	if (track < 0 || track >= (int)g_slots.size()) return;
	const std::vector<CamMarker>& mk = track == g_active ? CameraPathRef().Markers() : g_slots[track]->markers.All();
	if (mk.empty()) return;
	first = mk.front().tick;
	last = mk.back().tick;
}

void Save() {
	if (g_demo.empty()) g_demo = PlayingDemoPath();
	if (g_demo.empty()) return;
	// One track and no cuts is a plain camera path: the campath section says everything.
	if (g_slots.size() <= 1 && g_cuts.empty()) {
		DemoProjectStore_WriteSection(ProjectGame::Cs2, g_demo, ProjectSection::CameraTracks, std::string());
		return;
	}
	JsonBuilder jb;
	jb.BeginObject();
	jb.IntField("version", 1);
	jb.IntField("active", g_active);
	jb.BoolField("follow", g_follow);
	jb.Key("tracks");
	jb.BeginArray();
	for (int i = 0; i < (int)g_slots.size(); ++i) {
		jb.BeginObject();
		jb.StringField("name", g_slots[i]->name);
		// The edited track's path is the campath section; storing it twice would let them drift.
		jb.StringField("path", i == g_active ? std::string() : g_slots[i]->payload);
		jb.EndObject();
	}
	jb.EndArray();
	jb.Key("cuts");
	jb.BeginArray();
	for (const CameraCut& c : g_cuts) {
		jb.BeginObject();
		jb.IntField("tick", c.tick);
		jb.IntField("track", c.track);
		jb.EndObject();
	}
	jb.EndArray();
	jb.EndObject();
	DemoProjectStore_WriteSection(ProjectGame::Cs2, g_demo, ProjectSection::CameraTracks, jb.Str());
}

// Hands the edited track to its slot and puts track `index` into CameraPath.
void SwitchTo(int index) {
	EnsureOne();
	if (index < 0 || index >= (int)g_slots.size() || index == g_active) return;
	CameraPath& cp = CameraPathRef();
	cp.StopForTrackSwitch();
	Slot& outgoing = *g_slots[g_active];
	outgoing.payload = cp.SerializedPath();
	ParseSlot(outgoing);
	cp.LoadPathPayload(g_slots[index]->payload);
	g_active = index;
	if (MvmDebugLog_Active())
		MvmDebugLog_LinefAlways("camtracks.edit", "editing %s (%d keys)", g_slots[index]->name.c_str(), cp.Count());
}

bool ParseTracks(const std::string& text) {
	JsonValue root;
	if (!JsonParse(text, root) || root.type != JsonValue::Type::Object) return false;
	const JsonValue* tracks = root.Find("tracks");
	if (!tracks || tracks->type != JsonValue::Type::Array || tracks->arr.empty()) return false;
	g_slots.clear();
	for (const JsonValue& t : tracks->arr) {
		auto s = std::make_unique<Slot>();
		const JsonValue* name = t.Find("name");
		const JsonValue* path = t.Find("path");
		s->name = name ? name->AsString() : std::string();
		if (s->name.empty()) s->name = DefaultName((int)g_slots.size());
		s->payload = path ? path->AsString() : std::string();
		g_slots.push_back(std::move(s));
	}
	const JsonValue* active = root.Find("active");
	g_active = active ? active->AsInt(0) : 0;
	if (g_active < 0 || g_active >= (int)g_slots.size()) g_active = 0;
	const JsonValue* follow = root.Find("follow");
	g_follow = follow ? follow->AsBool(true) : true;
	g_cuts.clear();
	if (const JsonValue* cuts = root.Find("cuts")) {
		for (const JsonValue& c : cuts->arr) {
			const JsonValue* tick = c.Find("tick");
			const JsonValue* track = c.Find("track");
			if (!tick || !track) continue;
			const int tr = track->AsInt(-1);
			if (tr < 0 || tr >= (int)g_slots.size()) continue;
			g_cuts.push_back({ tick->AsInt(0), tr });
		}
	}
	CameraCutsNormalize(g_cuts);
	for (int i = 0; i < (int)g_slots.size(); ++i) {
		if (i == g_active) g_slots[i]->eval.UsePrivatePath();
		else ParseSlot(*g_slots[i]);
	}
	return true;
}

int PlayheadTick() {
	return (int)std::floor(TimelinePlayhead_Tick() + 0.5);
}

} // namespace

int CameraTracks_Count() { EnsureOne(); return (int)g_slots.size(); }
int CameraTracks_Active() { EnsureOne(); return g_active; }
const std::vector<CameraCut>& CameraTracks_Cuts() { return g_cuts; }

bool CameraTracks_ProgramActive() {
	if (!g_follow || g_cuts.empty()) return false;
	for (const CameraCut& c : g_cuts)
		if (KeysOf(c.track) < 2) return false;
	return true;
}

bool CameraTracks_ProgramRange(int& first, int& last) {
	if (!CameraTracks_ProgramActive()) return false;
	std::vector<int> lastKeys(g_slots.size(), 0);
	for (int i = 0; i < (int)g_slots.size(); ++i) { int f = 0; KeyRange(i, f, lastKeys[i]); }
	return CameraCutsRange(g_cuts, lastKeys, first, last);
}

int CameraTracks_TrackAt(double tick) {
	return CameraCutTrackAt(g_cuts, tick);
}

bool CameraTracks_ProgramPose(double tick, CamPathEval::Pose& out, int* trackOut) {
	if (!CameraTracks_ProgramActive()) return false;
	const int track = CameraCutTrackAt(g_cuts, tick);
	if (trackOut) *trackOut = track;
	if (track < 0 || track >= (int)g_slots.size()) return false;
	if (track == g_active) {
		double p[7];
		if (!CameraPathRef().EvalPoseAtTick(tick, p)) return false;
		out = CamPathEval::Pose();
		out.x = p[0]; out.y = p[1]; out.z = p[2];
		out.pitch = p[3]; out.yaw = p[4]; out.roll = p[5]; out.fov = p[6];
		out.valid = true;
		return true;
	}
	Slot& s = *g_slots[track];
	out = s.eval.EvalAtTick(s.markers, tick);
	return out.valid;
}

void CameraTracks_EditTrackAt(double tick) {
	if (!CameraTracks_ProgramActive()) return;
	const int track = CameraCutTrackAt(g_cuts, tick);
	if (track >= 0 && track != g_active) { SwitchTo(track); Save(); }
}

void CameraTracks_OnDemoLoaded(const std::wstring& demoPath) {
	g_demo = demoPath;
	g_slots.clear();
	g_cuts.clear();
	g_follow = true;
	g_active = 0;
	std::string text;
	if (!demoPath.empty()
		&& DemoProjectStore_ReadSection(ProjectGame::Cs2, demoPath, ProjectSection::CameraTracks, text)
		&& !text.empty() && !ParseTracks(text))
		advancedfx::Warning("[camtracks] bad camtracks section; this demo starts with one camera.\n");
	EnsureOne();
	if (MvmDebugLog_Active())
		MvmDebugLog_LinefAlways("camtracks.load", "%d track(s), editing #%d, %d cut(s), follow=%d",
			(int)g_slots.size(), g_active, (int)g_cuts.size(), g_follow ? 1 : 0);
}

void CameraTracks_Reset() {
	g_demo.clear();
	g_slots.clear();
	g_cuts.clear();
	g_follow = true;
	g_active = 0;
}

std::vector<int> CameraTracks_SavedOtherTicks(const std::wstring& demoPath) {
	std::vector<int> ticks;
	std::string text;
	if (demoPath.empty() || !DemoProjectStore_ReadSection(ProjectGame::Cs2, demoPath, ProjectSection::CameraTracks, text) || text.empty())
		return ticks;
	JsonValue root;
	if (!JsonParse(text, root)) return ticks;
	const JsonValue* tracks = root.Find("tracks");
	if (!tracks) return ticks;
	for (const JsonValue& t : tracks->arr) {
		const JsonValue* path = t.Find("path");
		if (!path || path->AsString().empty()) continue;
		CamMarkers markers;
		PathSettings settings;
		int selected = -1;
		if (!markers.Parse(path->AsString(), settings, selected)) continue;
		for (const CamMarker& m : markers.All()) ticks.push_back(m.tick);
	}
	return ticks;
}

std::string CameraTracks_StateJson() {
	EnsureOne();
	JsonBuilder jb;
	jb.BeginObject();
	jb.IntField("active", g_active);
	jb.BoolField("follow", g_follow);
	jb.BoolField("program", CameraTracks_ProgramActive());
	int first = 0, last = 0;
	const bool range = CameraTracks_ProgramRange(first, last);
	jb.IntField("first", range ? first : -1);
	jb.IntField("last", range ? last : -1);
	jb.Key("list");
	jb.BeginArray();
	for (int i = 0; i < (int)g_slots.size(); ++i) {
		int f = 0, l = 0;
		KeyRange(i, f, l);
		jb.BeginObject();
		jb.StringField("name", g_slots[i]->name);
		jb.IntField("keys", KeysOf(i));
		jb.IntField("first", f);
		jb.IntField("last", l);
		jb.EndObject();
	}
	jb.EndArray();
	jb.Key("cuts");
	jb.BeginArray();
	for (const CameraCut& c : g_cuts) {
		jb.BeginObject();
		jb.IntField("tick", c.tick);
		jb.IntField("track", c.track);
		jb.EndObject();
	}
	jb.EndArray();
	jb.EndObject();
	return jb.Str();
}

void CameraTracks_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	EnsureOne();
	const char* a = argc >= 3 ? args->ArgV(2) : "";
	const char* a3 = argc >= 4 ? args->ArgV(3) : "";
	const char* a4 = argc >= 5 ? args->ArgV(4) : "";
	auto trackArg = [](const char* s, int fallback) {
		if (!s || !*s) return fallback;
		if ((s[0] >= 'A' && s[0] <= 'Z') && !s[1]) return (int)(s[0] - 'A');
		if ((s[0] >= 'a' && s[0] <= 'z') && !s[1]) return (int)(s[0] - 'a');
		return atoi(s);
	};
	if (argc < 3 || 0 == _stricmp(a, "list")) {
		advancedfx::Message("%s camtracks: %d camera(s), editing %s, follow cuts %s%s.\n", cmd, (int)g_slots.size(),
			g_slots[g_active]->name.c_str(), g_follow ? "on" : "off", CameraTracks_ProgramActive() ? " (playing the cuts)" : "");
		for (int i = 0; i < (int)g_slots.size(); ++i)
			advancedfx::Message("  #%d %s: %d key(s)%s\n", i, g_slots[i]->name.c_str(), KeysOf(i), i == g_active ? " (editing)" : "");
		for (size_t i = 0; i < g_cuts.size(); ++i)
			advancedfx::Message("  cut %d: tick %d -> %s\n", (int)i, g_cuts[i].tick,
				g_cuts[i].track < (int)g_slots.size() ? g_slots[g_cuts[i].track]->name.c_str() : "?");
		if (argc < 3)
			advancedfx::Message("usage: %s camtracks list | add | edit <i|A..Z> | remove <i> | rename <i> <name> | "
				"cut [tick] [i] | uncut <n> | movecut <n> <tick> | clearcuts | follow [on|off|toggle]\n", cmd);
		return;
	}
	if (0 == _stricmp(a, "add")) {
		auto s = std::make_unique<Slot>();
		s->name = (argc >= 4 && *a3) ? std::string(a3).substr(0, 32) : FreeName();
		s->eval.UsePrivatePath();
		g_slots.push_back(std::move(s));
		SwitchTo((int)g_slots.size() - 1);
		Save();
		advancedfx::Message("[camtracks] added %s; it is the camera being edited now.\n", g_slots[g_active]->name.c_str());
	} else if (0 == _stricmp(a, "edit") || 0 == _stricmp(a, "select")) {
		const int i = trackArg(a3, -1);
		if (i < 0 || i >= (int)g_slots.size()) { advancedfx::Warning("usage: %s camtracks edit <i|A..Z>\n", cmd); return; }
		SwitchTo(i);
		Save();
	} else if (0 == _stricmp(a, "remove")) {
		const int i = trackArg(a3, g_active);
		if (g_slots.size() <= 1) { advancedfx::Warning("[camtracks] the last camera cannot be removed.\n"); return; }
		if (i < 0 || i >= (int)g_slots.size()) { advancedfx::Warning("usage: %s camtracks remove <i>\n", cmd); return; }
		if (i == g_active) SwitchTo(i == 0 ? 1 : i - 1);
		const std::string name = g_slots[i]->name;
		g_slots.erase(g_slots.begin() + i);
		if (g_active > i) --g_active;
		CameraCutsRemoveTrack(g_cuts, i);
		Save();
		advancedfx::Message("[camtracks] removed %s and its cuts.\n", name.c_str());
	} else if (0 == _stricmp(a, "rename")) {
		const int i = trackArg(a3, -1);
		if (i < 0 || i >= (int)g_slots.size() || argc < 5 || !*a4) { advancedfx::Warning("usage: %s camtracks rename <i> <name>\n", cmd); return; }
		g_slots[i]->name = std::string(a4).substr(0, 32);
		Save();
	} else if (0 == _stricmp(a, "cut")) {
		const int tick = (argc >= 4 && *a3) ? atoi(a3) : PlayheadTick();
		const int track = trackArg(a4, g_active);
		if (track < 0 || track >= (int)g_slots.size()) { advancedfx::Warning("usage: %s camtracks cut [tick] [i]\n", cmd); return; }
		CameraCutsSet(g_cuts, tick, track);
		Save();
		advancedfx::Message("[camtracks] cut to %s at tick %d (%d cut(s)).\n", g_slots[track]->name.c_str(), tick, (int)g_cuts.size());
	} else if (0 == _stricmp(a, "uncut")) {
		const int n = atoi(a3);
		if (argc < 4 || n < 0 || n >= (int)g_cuts.size()) { advancedfx::Warning("usage: %s camtracks uncut <n>\n", cmd); return; }
		g_cuts.erase(g_cuts.begin() + n);
		CameraCutsNormalize(g_cuts);
		Save();
	} else if (0 == _stricmp(a, "movecut")) {
		const int n = atoi(a3);
		if (argc < 5 || n < 0 || n >= (int)g_cuts.size()) { advancedfx::Warning("usage: %s camtracks movecut <n> <tick>\n", cmd); return; }
		g_cuts[n].tick = atoi(a4);
		CameraCutsNormalize(g_cuts);
		Save();
	} else if (0 == _stricmp(a, "clearcuts")) {
		g_cuts.clear();
		Save();
	} else if (0 == _stricmp(a, "follow")) {
		const char* how = argc >= 4 ? a3 : "toggle";
		bool on = g_follow;
		if (0 == _stricmp(how, "on") || 0 == _stricmp(how, "1") || 0 == _stricmp(how, "true")) on = true;
		else if (0 == _stricmp(how, "off") || 0 == _stricmp(how, "0") || 0 == _stricmp(how, "false")) on = false;
		else if (0 == _stricmp(how, "toggle")) on = !g_follow;
		else { advancedfx::Warning("usage: %s camtracks follow [on|off|toggle]\n", cmd); return; }
		g_follow = on;
		Save();
		advancedfx::Message("[camtracks] follow cuts %s.\n", on ? "on: playback and Camera Path renders switch cameras at the cuts" : "off: the camera being edited plays alone");
	} else {
		advancedfx::Warning("%s camtracks: unknown action '%s'\n", cmd, a);
	}
}

} // namespace Filmmaker
