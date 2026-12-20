#include "TimelineCues.h"

#include "../Filmmaker.h"                 // PlayingDemoPath()
#include "../Demo/DemoProjectStore.h"
#include "../Platform/JsonBuilder.h"
#include "../Platform/JsonParser.h"

#include "../../../Shared/AfxConsole.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace Filmmaker {

namespace {

// A demo rarely needs more than a few dozen; the cap keeps a runaway bind from filling the ruler.
constexpr size_t kMaxCues = 256;
constexpr size_t kMaxNameBytes = 64;

std::vector<TimelineCue> s_cues;
std::wstring s_path;       // the demo s_cues belongs to
bool s_loaded = false;

void Save() {
	if (s_path.empty()) return;
	if (s_cues.empty()) {
		DemoProjectStore_WriteSection(ProjectGame::Cs2, s_path, ProjectSection::Cues, std::string());
		return;
	}
	JsonBuilder jb;
	jb.BeginObject();
	jb.IntField("version", 1);
	jb.Key("cues");
	jb.BeginArray();
	for (const TimelineCue& c : s_cues) {
		jb.BeginObject();
		jb.IntField("tick", c.tick);
		if (!c.name.empty()) jb.StringField("name", c.name);
		jb.EndObject();
	}
	jb.EndArray();
	jb.EndObject();
	DemoProjectStore_WriteSection(ProjectGame::Cs2, s_path, ProjectSection::Cues, jb.Str());
}

void Load() {
	s_cues.clear();
	if (s_path.empty()) return;
	std::string text;
	if (!DemoProjectStore_ReadSection(ProjectGame::Cs2, s_path, ProjectSection::Cues, text) || text.empty()) return;
	JsonValue root;
	if (!JsonParse(text, root) || root.type != JsonValue::Type::Object) {
		advancedfx::Warning("[cues] bad cues section; this demo starts with none.\n");
		return;
	}
	const JsonValue* list = root.Find("cues");
	if (!list) return;
	for (const JsonValue& v : list->arr) {
		const JsonValue* tick = v.Find("tick");
		if (!tick || tick->AsInt(-1) < 0) continue;
		TimelineCue c;
		c.tick = tick->AsInt(0);
		if (const JsonValue* name = v.Find("name")) c.name = name->AsString().substr(0, kMaxNameBytes);
		s_cues.push_back(c);
		if (s_cues.size() >= kMaxCues) break;
	}
	std::stable_sort(s_cues.begin(), s_cues.end(), [](const TimelineCue& a, const TimelineCue& b) { return a.tick < b.tick; });
	s_cues.erase(std::unique(s_cues.begin(), s_cues.end(), [](const TimelineCue& a, const TimelineCue& b) { return a.tick == b.tick; }), s_cues.end());
}

// Points at the playing demo, reading its list once. False with no demo.
bool SyncDemo() {
	const std::wstring path = PlayingDemoPath();
	if (path.empty()) {
		if (!s_path.empty()) { s_path.clear(); s_cues.clear(); s_loaded = false; }
		return false;
	}
	if (path != s_path || !s_loaded) {
		s_path = path;
		s_loaded = true;
		Load();
	}
	return true;
}

// The words from argument `from` on, joined by single spaces (a name typed without quotes).
std::string JoinArgs(int argc, advancedfx::ICommandArgs* args, int from) {
	std::string out;
	for (int i = from; i < argc; ++i) {
		if (!out.empty()) out += ' ';
		out += args->ArgV(i);
	}
	if (out.size() > kMaxNameBytes) out.resize(kMaxNameBytes);
	return out;
}

bool ParseTick(const char* s, int& tick) {
	if (!s || !*s) return false;
	char* end = nullptr;
	const long v = std::strtol(s, &end, 10);
	if (end == s || *end || v < 0 || v > 0x7fffffff) return false;
	tick = (int)v;
	return true;
}

std::vector<TimelineCue>::iterator Find(int tick) {
	return std::find_if(s_cues.begin(), s_cues.end(), [&](const TimelineCue& c) { return c.tick == tick; });
}

void PrintUsage(const char* cmd) {
	advancedfx::Message(
		"%s cue add <tick> [name] - add a cue (a named mark on the timeline ruler).\n"
		"%s cue remove <tick> - remove the cue at that tick.\n"
		"%s cue rename <tick> [name] - name a cue (no name: unnamed).\n"
		"%s cue clear - remove every cue of this demo.\n"
		"%s cue list - print this demo's cues.\n",
		cmd, cmd, cmd, cmd, cmd);
}

} // namespace

const std::vector<TimelineCue>& TimelineCues_Get() {
	SyncDemo();
	return s_cues;
}

void TimelineCues_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* verb = argc >= 3 ? args->ArgV(2) : "";
	if (!*verb) { PrintUsage(cmd); return; }
	if (!SyncDemo()) {
		advancedfx::Warning("%s cue: open a demo first.\n", cmd);
		return;
	}
	int tick = 0;
	if (0 == _stricmp(verb, "add")) {
		if (argc < 4 || !ParseTick(args->ArgV(3), tick)) { PrintUsage(cmd); return; }
		auto it = Find(tick);
		if (it != s_cues.end()) {
			if (argc >= 5) { it->name = JoinArgs(argc, args, 4); Save(); }
			return;
		}
		if (s_cues.size() >= kMaxCues) {
			advancedfx::Warning("%s cue add: this demo already has %d cues.\n", cmd, (int)kMaxCues);
			return;
		}
		TimelineCue c;
		c.tick = tick;
		c.name = JoinArgs(argc, args, 4);
		s_cues.insert(std::upper_bound(s_cues.begin(), s_cues.end(), tick,
			[](int t, const TimelineCue& e) { return t < e.tick; }), c);
		Save();
	} else if (0 == _stricmp(verb, "remove")) {
		if (argc < 4 || !ParseTick(args->ArgV(3), tick)) { PrintUsage(cmd); return; }
		auto it = Find(tick);
		if (it == s_cues.end()) return;
		s_cues.erase(it);
		Save();
	} else if (0 == _stricmp(verb, "rename")) {
		if (argc < 4 || !ParseTick(args->ArgV(3), tick)) { PrintUsage(cmd); return; }
		auto it = Find(tick);
		if (it == s_cues.end()) {
			advancedfx::Warning("%s cue rename: no cue at tick %d.\n", cmd, tick);
			return;
		}
		it->name = JoinArgs(argc, args, 4);
		Save();
	} else if (0 == _stricmp(verb, "clear")) {
		if (s_cues.empty()) return;
		s_cues.clear();
		Save();
	} else if (0 == _stricmp(verb, "list")) {
		advancedfx::Message("%s cue: %d cue(s).\n", cmd, (int)s_cues.size());
		for (const TimelineCue& c : s_cues)
			advancedfx::Message("  tick %d%s%s\n", c.tick, c.name.empty() ? "" : "  ", c.name.c_str());
	} else {
		PrintUsage(cmd);
	}
}

} // namespace Filmmaker
