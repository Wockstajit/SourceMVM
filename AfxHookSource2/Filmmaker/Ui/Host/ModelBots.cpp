// Fills Ui::BotsModel: the bot takes (Takes), the actor animation catalog (ActorAnim), the agent list
// the Player model dropdown offers, and the keys the panel names (Keybinds). Main thread.
//
// Takes keeps its state private and publishes it only as the `takes` JSON the Panorama tab read
// (Takes::AppendStateJson, which also counts the solid props). So this builds that text at most every
// 100 ms and parses it only when it changed. The catalog has a direct accessor; the library is read
// once, the first time bots can be used here (a private match), and copied once. The agent list is the
// generated cosmetics catalog (Cosmetics/CosmeticsCatalogText.h), parsed once. Key names are re-read when a binding
// changes.

#include "UiModelFill.h"

#include "../../Cosmetics/CosmeticsCatalogText.h"
#include "../../Input/Keybinds.h"
#include "../../Platform/JsonParser.h"
#include "../../Takes/ActorAnimations.h"
#include "../../Takes/Takes.h"

#include <chrono>
#include <cstring>
#include <sstream>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

// The agents in the catalog: every `["Name","id",{..."model":"agents/..."...}]` line of its agent list.
const std::vector<BotsModel::Agent>& Agents() {
	static std::vector<BotsModel::Agent> agents;
	static bool parsed = false;
	if (parsed) return agents;
	parsed = true;
	const char* p = std::strstr(CosmeticsCatalog_Text(), "agent: [");
	if (!p) return agents;
	p = std::strchr(p, '\n');
	while (p && *p) {
		++p;
		const char* end = std::strchr(p, '\n');
		const std::string line(p, end ? (size_t)(end - p) : std::strlen(p));
		p = end;
		const size_t first = line.find_first_not_of(" \t\r");
		if (first == std::string::npos) continue;
		if (line[first] == ']') break;                // the end of the agent list
		if (line.compare(first, 2, "[\"") != 0) continue;
		// The name: the first JSON string (its \u escapes decoded by the JSON parser).
		size_t q = first + 2;
		while (q < line.size() && line[q] != '"') q += line[q] == '\\' ? 2 : 1;
		JsonValue name;
		if (q >= line.size() || !JsonParse(line.substr(first + 1, q - first), name)) continue;
		const size_t m = line.find("\"model\":\"");
		if (m == std::string::npos) continue;
		const size_t ms = m + 9, me = line.find('"', ms);
		if (me == std::string::npos || me == ms) continue;
		agents.push_back({ line.substr(ms, me - ms), name.AsString() });
	}
	return agents;
}

std::string Str(const JsonValue& o, const char* key, const char* def = "") {
	const JsonValue* v = o.Find(key);
	return v ? v->AsString(def) : std::string(def);
}
bool Bool(const JsonValue& o, const char* key, bool def = false) {
	const JsonValue* v = o.Find(key);
	return v ? v->AsBool(def) : def;
}
float Num(const JsonValue& o, const char* key, float def = 0.0f) {
	const JsonValue* v = o.Find(key);
	return v ? (float)v->AsNumber(def) : def;
}

// Reads the `takes` object into the model's scene fields.
void ReadTakes(const JsonValue& k, BotsModel& out) {
	out.available = Bool(k, "available");
	out.phase = Str(k, "phase", "idle");
	out.recording = Bool(k, "recording");
	out.recSeconds = Num(k, "recSeconds");
	out.sceneSeconds = Num(k, "sceneSeconds");
	out.lengthSeconds = Num(k, "lengthSeconds");
	out.loop = Bool(k, "loop");
	out.follow = Str(k, "follow", "auto");
	out.showPaths = Bool(k, "showPaths", true);
	out.noSpread = Bool(k, "noSpread");
	out.recoilRandom = Num(k, "recoilRandom", 100.0f);
	out.demoRecording = Bool(k, "demoRecording");
	out.thirdPerson = Bool(k, "thirdPerson");
	out.animWeapon = Str(k, "animWeapon", "auto");
	out.localAnim = Str(k, "localAnim");
	out.localAnimSpeed = Num(k, "localAnimSpeed", 1.0f);
	out.alyxWalk = Bool(k, "alyxWalk", true);
	out.solidNew = Bool(k, "solidNew");
	out.solidCount = (int)Num(k, "solidCount");
	out.message = Str(k, "message");
	out.sceneSaved = Bool(k, "sceneSaved");
	out.takesUnsaved = Bool(k, "unsaved");
	out.takes.clear();
	const JsonValue* tracks = k.Find("tracks");
	if (!tracks) return;
	for (const JsonValue& t : tracks->arr) {
		BotsModel::Take take;
		take.name = Str(t, "name");
		take.team = (int)Num(t, "team", 3.0f);
		take.seconds = Num(t, "seconds");
		take.enabled = Bool(t, "enabled", true);
		take.holdFire = Bool(t, "holdFire");
		take.delay = Num(t, "delay");
		take.agent = Str(t, "agent");
		take.hasBot = Bool(t, "hasBot");
		take.maxDrift = Num(t, "maxDrift");
		take.deaths = (int)Num(t, "deaths");
		if (const JsonValue* w = t.Find("weapons"))
			for (const JsonValue& g : w->arr) take.weapons.push_back(g.AsString());
		if (const JsonValue* s = t.Find("swaps"))
			for (const JsonValue& pair : s->arr)
				if (pair.arr.size() >= 2) take.swaps.emplace_back(pair.arr[0].AsString(), pair.arr[1].AsString());
		take.animCueCount = (int)Num(t, "animCueCount");
		take.animClip = Str(t, "animClip");
		take.animSpeed = Num(t, "animSpeed", 1.0f);
		take.animLoop = Bool(t, "animLoop");
		take.look = (int)Num(t, "look");
		take.lookTake = (int)Num(t, "lookTake", -1.0f);
		take.walk = (int)Num(t, "walk");
		take.walkTake = (int)Num(t, "walkTake", -1.0f);
		take.walkDistance = Num(t, "walkDistance", 120.0f);
		take.bends = (int)Num(t, "bends");
		take.placedActor = Bool(t, "placedActor");
		out.takes.push_back(std::move(take));
	}
}

} // namespace

void FillBotsModel(BotsModel& out) {
	using Clock = std::chrono::steady_clock;

	// ---- the takes, throttled and parsed on change
	static BotsModel scene;
	static std::string lastText;
	static Clock::time_point lastBuild;
	static bool built = false;
	const Clock::time_point now = Clock::now();
	if (!built || now - lastBuild >= std::chrono::milliseconds(100)) {
		built = true;
		lastBuild = now;
		std::ostringstream members;
		Takes::AppendStateJson(members);
		std::string text = members.str();
		if (text != lastText) {
			lastText = std::move(text);
			JsonValue root;
			if (lastText.size() > 1 && lastText[0] == ',' && JsonParse("{" + lastText.substr(1) + "}", root))
				if (const JsonValue* k = root.Find("takes")) ReadTakes(*k, scene);
		}
	}

	// ---- the catalog: read once bots can be used here, then kept
	static std::vector<BotsModel::Clip> clips;
	static std::string catalogStatus;
	static bool catalogRead = false;
	if (!catalogRead && scene.available) {
		catalogRead = true;
		const ActorAnim::Library& lib = ActorAnim::GetLibrary();
		clips.reserve(lib.clips.size());
		for (const ActorAnim::Clip& c : lib.clips) {
			BotsModel::Clip clip;
			clip.id = c.id;
			clip.name = c.displayName;
			clip.category = (int)c.category;
			clip.duration = c.Duration();
			clip.loopable = c.loopable;
			clip.rootMotion = c.hasRootMotion;
			clip.weaponClass = (int)c.weaponClass;
			clip.rootSpeed = c.rootSpeed;
			clips.push_back(std::move(clip));
		}
		if (clips.empty()) catalogStatus = lib.status;
	}

	// ---- the keys the panel names, re-read when a binding changes
	static uint64_t keyRevision = ~0ull;
	static std::string recordKey = "F6", playKey = "F7";
	if (Keybinds_Revision() != keyRevision) {
		keyRevision = Keybinds_Revision();
		JsonValue names;
		if (JsonParse(Keybinds_NamesJson(), names)) {
			recordKey = Str(names, "takes.record", "F6");
			playKey = Str(names, "takes.play", "F7");
		}
	}

	// The catalog and the agents never change once read: keep the copies the model already holds.
	std::vector<BotsModel::Clip> keepClips;
	std::vector<BotsModel::Agent> keepAgents;
	keepClips.swap(out.clips);
	keepAgents.swap(out.agents);
	out = scene;
	out.clips.swap(keepClips);
	out.agents.swap(keepAgents);
	if (out.clips.size() != clips.size()) out.clips = clips;
	if (out.agents.empty()) out.agents = Agents();
	out.recordKey = recordKey;
	out.playKey = playKey;
	out.catalogLoaded = catalogRead;
	out.catalogStatus = catalogStatus;
}

} // namespace Ui
} // namespace Filmmaker
