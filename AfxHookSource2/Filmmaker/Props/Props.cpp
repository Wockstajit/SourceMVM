#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "Props.h"
#include "PropsMath.h"
#include "../Platform/AtomicFile.h"
#include "PropsEffectProfiles.h"
#include "ClientEntitySpawn.h"
#include "PropPreview.h"
#include "PropEditMath.h"
#include "../Environment/EnvironmentScene.h"
#include "../Environment/EnvironmentAnimatedCasters.h"
#include "SceneUndoClock.h"
#include "../Environment/EnvironmentSurfaceMath.h"
#include "../Environment/MapCollisionGrid.h"
#include "../MapData/MapSources.h"
#include "../Movie/CameraBridge.h"
#include "../EventFx/EventFx.h" // a paused demo plays for a moment so Play now shows its effect
#include "../Movie/MovieMode.h"
#include "../Platform/JsonBuilder.h"
#include "../Platform/JsonParser.h"
#include "../Debug/MvmDebugLog.h"
#include "../World/WorldSchema.h"    // the wind entity's own strengths, written while Scene Keys key it
#include "../World/WorldTransient.h" // props.wind: Foliage wind keyed in Scene Keys
#include "../../SceneMarkerMath.h" // each kind's colour for the Config view's markers
#include "../../ClientEntitySystem.h"
#include "../../MirvTime.h" // demo clock and tick: effects that play on an event or at a tick
#include "../../hlaeFolder.h"
#include "../../../Shared/AfxConsole.h"

#include <Windows.h>

bool AfxStreams_IsRcording(); // RenderSystemDX11Hooks: a recording is running

// CS2's game particle manager, resolved by MirvColors (RagdollWeapon and native rain use it too):
// what an EFFECT is placed with. destroyParticle is optional (null when its signature is missing).
struct ParticleData;
extern unsigned char* (__fastcall *g_Original_getParticleManager)();
extern int* (__fastcall *g_Original_createParticle)(unsigned char*, int*, const char*, int,
	int64_t, int64_t, int64_t, int64_t);
extern void (__fastcall *g_Original_updateParticle)(unsigned char*, int, int, ParticleData*, int);
extern void (__fastcall *g_Original_destroyParticle)(unsigned char*, int, bool, bool);

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Filmmaker {

namespace {

using Props::Vec3;

struct Placed {
	int id = 0;
	std::string model;
	Vec3 position, angles;
	float scale = 1;
	bool visible = true;
	// Scene Objects outliner: its group ("" = none), whether it is kept out of renders (still
	// shown live), and whether it is locked against picking and dragging in the view.
	std::string group;
	bool render = true, locked = false;
	bool solid = false; // players and bots collide with it in a private match (Takes/Takes.cpp)
	unsigned char* entity = nullptr; // live client entity, or null until (re)spawned
	int entityIndex = -1;
	int particle = -1;                // an EFFECT's particle-manager index instead (no entity)
	bool failed = false;              // the engine refused it; do not retry every frame
	bool held = false;                // loaded but not spawned: the last spawn on this map never survived
	// An effect's play mode: "" plays all the time; a trigger token ("kill", "hegrenade", "bomb",
	// "marker", ...) or "tick" plays it once per event, or when the playhead crosses playTick, for
	// playLife seconds (0 = 6). playing/playUntil: the current playing, in demo seconds.
	std::string play;
	int playTick = 0;
	float playLife = 0;
	bool playing = false;
	double playUntil = 0;
	bool precached = false; // a waiting effect is loaded once after the map settles (the precache rule)
	mutable Vec3 cachedMins{}, cachedMaxs{};
	mutable bool hasCachedBounds = false;
};
// Whether a placed effect waits for an event instead of playing all the time.
bool Triggered(const Placed& p) { return !p.play.empty() && Props::IsEffect(p.model); }

// Live in the world: a prop's entity, or an effect's particle.
bool Live(const Placed& p) { return p.entity || p.particle >= 0; }
// Forgets the live handles of a copy (undo snapshots, duplicates, a level change).
void ClearLive(Placed& p) { p.entity = nullptr; p.entityIndex = -1; p.particle = -1; p.failed = false; p.hasCachedBounds = false; }

std::vector<Placed> g_props;
bool g_castersDirty = true;
bool g_hadCasters = false;
std::atomic<bool> g_hasTriggeredProps{false};
std::atomic<bool> g_hasQueuedTriggers{false};
bool g_saveDirty = false;
ULONGLONG g_saveDueMs = 0;
constexpr ULONGLONG kSaveDebounceMs = 350;

void SyncTriggeredPropsFlag() {
	bool any = false;
	for (const Placed& p : g_props) {
		if (Triggered(p)) { any = true; break; }
	}
	g_hasTriggeredProps.store(any, std::memory_order_relaxed);
}
bool g_solidNew = false;    // what a newly placed prop starts as (BOTS > Solid objects)
std::string g_map;          // the map g_props belongs to
int g_nextId = 1, g_selected = 0;
int g_hover = 0; // what the cursor is over in the view: a prop id, minus an Environment object id, or 0
unsigned g_revision = 0;
std::string g_message;
ULONGLONG g_mapSince = 0;   // when g_map became current: spawning waits for the level to settle
ULONGLONG g_lastCheck = 0;
// Crash-loop guard. A placed object that takes the game down is saved with the map, so every
// later load of that demo spawned it again and crashed or hung again: the demo could not be opened
// at all (user report 2026-10-13). <map>.json.spawning exists from a prop spawn until the game has
// survived kSpawnSettleMs past the last one; finding it on the next load means the last spawn never
// survived, and the saved props stay on disk WITHOUT being spawned until "props restore".
constexpr ULONGLONG kSpawnSettleMs = 15000;
bool g_spawnArmed = false;    // the .spawning marker is on disk
ULONGLONG g_lastSpawn = 0;
unsigned g_framesSinceSpawn = 0; // main-thread frames since the last spawn: a crawling game has not settled
bool g_restoreHeld = false;   // this map's saved props were not spawned (previous spawn never survived)

// ---- undo ---------------------------------------------------------------------------------------
// Ctrl+Z in Config takes back the last change to the scene's objects: what a placement, paste,
// duplicate or one paint stroke ADDED is removed, what a removal took away is put back, and a
// move, turn, size or inspector edit puts the object back as it was. Steps are stamped from the
// SceneUndoClock so the newest change wins against the Environment's lights and meshes. Per map:
// loading another map's scene clears it.
struct UndoStep {
	std::vector<int> added;
	std::vector<Placed> removed; // as they were, entity pointers cleared
	std::vector<Placed> changed; // still there: their state before the change
	uint64_t stamp = 0;
	std::string merge;           // edits with the same key in quick succession (a slider) are one step
	ULONGLONG at = 0;
};
std::vector<UndoStep> g_undo;
const size_t kMaxUndo = 64;

void PushUndo(UndoStep step) {
	if (step.added.empty() && step.removed.empty() && step.changed.empty()) return;
	for (Placed& p : step.removed) ClearLive(p);
	for (Placed& p : step.changed) ClearLive(p);
	step.stamp = NextSceneUndoStamp();
	step.at = GetTickCount64();
	if (g_undo.size() >= kMaxUndo) g_undo.erase(g_undo.begin());
	g_undo.push_back(std::move(step));
}
// `before` is the prop as it was. A repeat of the same `merge` key within 600 ms (a slider being
// dragged, a value being typed) keeps the first step's before-state.
void PushChanged(const Placed& before, std::string merge = {}) {
	if (!merge.empty() && !g_undo.empty() && g_undo.back().merge == merge && GetTickCount64() - g_undo.back().at < 600) {
		g_undo.back().stamp = NextSceneUndoStamp();
		g_undo.back().at = GetTickCount64();
		return;
	}
	UndoStep s;
	s.changed.push_back(before);
	s.merge = std::move(merge);
	PushUndo(std::move(s));
}
bool SamePose(const Placed& a, const Placed& b) {
	auto same = [](const Vec3& x, const Vec3& y) { return std::abs(x.x - y.x) < 1e-3f && std::abs(x.y - y.y) < 1e-3f && std::abs(x.z - y.z) < 1e-3f; };
	return same(a.position, b.position) && same(a.angles, b.angles) && std::abs(a.scale - b.scale) < 1e-4f;
}
void PushAdded(int id) { UndoStep s; s.added.push_back(id); PushUndo(std::move(s)); }

// ---- catalog ------------------------------------------------------------------------------------
// The searchable list: the current map's own models first (a workshop map ships its custom models
// inside its package, and they can only be placed while that map is loaded), then the game's.
std::vector<Props::IndexedCatalogEntry> g_catalog;
std::vector<std::string> g_gameModels; // pak01_dir.vpk, read once
std::vector<std::string> g_mapModels;  // the current workshop map's package, per map
bool g_catalogLoaded = false;
bool g_mapModelsLoaded = false;
std::string g_query;
Props::Category g_category = Props::Category::All;
// How many results the panel shows: it starts with 24 and asks for 20 more as its list is
// scrolled near the bottom (a growing list, no pages).
int g_limit = 24;
const int kMaxLimit = 4000;
// The panel state is rebuilt every frame; the search over ~13k paths runs only when its inputs change.
Props::SearchResult g_found;
std::string g_foundKey = "";

std::filesystem::path GameCsgoDir() {
	// client.dll lives in game/csgo/bin/win64; the VPK index is game/csgo/pak01_dir.vpk.
	wchar_t path[MAX_PATH] = {};
	HMODULE client = GetModuleHandleW(L"client.dll");
	if (!client || !GetModuleFileNameW(client, path, MAX_PATH)) return {};
	return std::filesystem::path(path).parent_path().parent_path().parent_path();
}

// CS2's effects as audited by Python/fx/audit-particle-effects.py (PropsEffectProfiles.h),
// by lower-case path; null for one it did not see (a workshop map's own).
const Props::EffectProfile* EffectProfileFor(const std::string& effect) {
	static const std::unordered_map<std::string, const Props::EffectProfile*> byPath = [] {
		std::unordered_map<std::string, const Props::EffectProfile*> m;
		for (const auto& p : Props::kEffectProfiles) m.emplace(p.path, &p);
		return m;
	}();
	const auto it = byPath.find(Props::Lower(effect));
	return it == byPath.end() ? nullptr : it->second;
}

// A VPK's header and directory tree (pak01_dir.vpk, or a single-file workshop package).
bool ReadVpkTree(const std::filesystem::path& vpk, std::vector<uint8_t>& data) {
	std::ifstream in(vpk, std::ios::binary);
	if (!in) return false;
	data.assign(28, 0);
	in.read(reinterpret_cast<char*>(data.data()), 28);
	if (in.gcount() != 28) return false;
	uint32_t signature = 0, treeSize = 0;
	std::memcpy(&signature, data.data(), 4);
	std::memcpy(&treeSize, data.data() + 8, 4);
	if (signature != 0x55aa1234u || treeSize > 512u * 1024 * 1024) return false;
	data.resize(28 + size_t(treeSize));
	in.read(reinterpret_cast<char*>(data.data() + 28), treeSize);
	data.resize(28 + size_t(in.gcount()));
	return true;
}

// The placeable models listed in a VPK tree (appended).
bool TreeModels(const std::vector<uint8_t>& data, std::vector<std::string>& out) {
	std::vector<std::string> all, effects;
	if (!Props::ParseVpkAssets(data.data(), data.size(), all, effects)) return false;
	out.reserve(out.size() + all.size() + effects.size());
	for (auto& m : all)
		if (Props::IsPlaceable(m)) out.push_back(std::move(m));
	// World effects (fire, embers, water streams, drips, steam). Of CS2's own, only the ones that
	// play on their own at one point (EffectProfileFor): child-only parts, one-shot bursts and
	// effects that need a model or a parent are hidden. A workshop map's own effects are unaudited
	// and listed.
	for (auto& e : effects) {
		if (!Props::IsPlaceableEffect(e)) continue;
		const Props::EffectProfile* profile = EffectProfileFor(e);
		if (profile && !profile->playable) continue;
		out.push_back(std::move(e));
	}
	return true;
}

// The current map's own package when it is a workshop map, with its tree. Workshop packages are
// named by item ID (steamapps/workshop/content/730/<id>/<id>.vpk or <id>_dir.vpk), so the one
// carrying the map (nested as maps/<map>.vpk) is the map's. Official maps keep their props in pak01
// and have nothing extra here.
std::filesystem::path WorkshopMapVpk(const std::string& map, std::vector<uint8_t>& data) {
	std::string name = map;
	const size_t slash = name.find_last_of("/\\");
	if (slash != std::string::npos) name = name.substr(slash + 1);
	if (name.empty()) return {};
	std::error_code official;
	if (std::filesystem::exists(GameCsgoDir() / "maps" / (name + ".vpk"), official)) return {};
	// The Steam install's steamapps, not the running game's: the launcher runs CS2 from its own copy under
	// %APPDATA%, with no Workshop folder beside it. The running folder is the fallback.
	const auto steam = MapData::ResolveCs2Root();
	const auto steamapps = (steam.empty() ? GameCsgoDir().parent_path().parent_path() : steam).parent_path().parent_path();
	std::error_code ec;
	for (const auto& item : std::filesystem::directory_iterator(steamapps / "workshop" / "content" / "730", ec)) {
		std::error_code ec2;
		for (const auto& file : std::filesystem::directory_iterator(item.path(), ec2)) {
			if (file.path().extension() != ".vpk") continue;
			if (ReadVpkTree(file.path(), data) && Props::VpkHasMap(data.data(), data.size(), name)) return file.path();
		}
	}
	return {};
}

void RebuildCatalog() {
	g_catalog.clear();
	g_catalog.reserve(g_mapModels.size() + g_gameModels.size());
	for (const auto& m : g_mapModels) g_catalog.push_back(Props::MakeCatalogEntry(m, true));
	for (const auto& m : g_gameModels) g_catalog.push_back(Props::MakeCatalogEntry(m, false));
	g_foundKey.clear();
}

void LoadMapModelsNow(const std::string& map) {
	g_mapModels.clear();
	g_mapModelsLoaded = true;
	std::vector<uint8_t> tree;
	const auto vpk = map.empty() ? std::filesystem::path() : WorkshopMapVpk(map, tree);
	if (!vpk.empty()) {
		TreeModels(tree, g_mapModels);
		MvmDebugLog_LinefAlways("props.catalog", "workshop map %s vpk=%s models=%zu",
			map.c_str(), vpk.string().c_str(), g_mapModels.size());
	}
}

void LoadCatalog() {
	if (g_catalogLoaded) return;
	g_catalogLoaded = true;
	const auto vpk = GameCsgoDir() / "pak01_dir.vpk";
	std::vector<uint8_t> tree;
	if (!ReadVpkTree(vpk, tree) || !TreeModels(tree, g_gameModels)) g_message = "The game's model index could not be read";
	if (!g_mapModelsLoaded && !g_map.empty()) LoadMapModelsNow(g_map);
	RebuildCatalog();
	MvmDebugLog_LinefAlways("props.catalog", "vpk=%s placeable=%zu map=%zu",
		vpk.string().c_str(), g_gameModels.size(), g_mapModels.size());
}

// A new map: its own models (if it is a workshop map) join the front of the catalog.
void LoadMapModels(const std::string& map) {
	g_mapModels.clear();
	g_mapModelsLoaded = map.empty();
	if (!g_catalogLoaded) return;
	LoadMapModelsNow(map);
	RebuildCatalog();
}

// ---- persistence (per map) ----------------------------------------------------------------------
std::filesystem::path StorePath(const std::string& map) {
	return std::filesystem::path(GetHlaeRoamingAppDataFolderW()) / L"source_mvm" / L"props" / (map + ".json");
}

bool Save() {
	g_saveDirty = false;
	g_saveDueMs = 0;
	if (g_map.empty()) return false;
	JsonBuilder j;
	j.BeginObject();
	j.IntField("v", 1);
	j.StringField("map", g_map);
	j.Key("props"); j.BeginArray();
	for (const Placed& p : g_props) {
		j.BeginObject();
		j.IntField("id", p.id);
		j.StringField("model", p.model);
		j.Key("pos"); j.BeginArray(); j.ValueDouble(p.position.x); j.ValueDouble(p.position.y); j.ValueDouble(p.position.z); j.EndArray();
		j.Key("ang"); j.BeginArray(); j.ValueDouble(p.angles.x); j.ValueDouble(p.angles.y); j.ValueDouble(p.angles.z); j.EndArray();
		j.DoubleField("scale", p.scale);
		j.BoolField("visible", p.visible);
		j.StringField("group", p.group);
		j.BoolField("render", p.render);
		j.BoolField("locked", p.locked);
		j.BoolField("solid", p.solid);
		if (!p.play.empty()) {
			j.StringField("play", p.play);
			j.IntField("playTick", p.playTick);
			j.DoubleField("playLife", p.playLife);
		}
		j.EndObject();
	}
	j.EndArray();
	j.EndObject();
	std::error_code ec;
	const auto path = StorePath(g_map);
	std::filesystem::create_directories(path.parent_path(), ec);
	return WriteFileAtomic(path.wstring(), j.Str()) == ERROR_SUCCESS;
}

void MarkSaveDirty() {
	g_saveDirty = true;
	g_saveDueMs = GetTickCount64() + kSaveDebounceMs;
}

void FlushSaveIfDue(ULONGLONG now, bool force = false) {
	if (!g_saveDirty) return;
	if (!force && now < g_saveDueMs) return;
	Save();
}

std::filesystem::path SpawnMarkerPath(const std::string& map) {
	std::filesystem::path p = StorePath(map);
	p += L".spawning";
	return p;
}

// Before a placed prop is spawned: the marker goes to disk once, then each spawn only renews the
// settle clock. Written before the spawn so a crash inside it still leaves the marker behind.
void ArmSpawnMarker() {
	g_lastSpawn = GetTickCount64();
	g_framesSinceSpawn = 0;
	if (g_spawnArmed || g_map.empty()) return;
	std::error_code ec;
	const auto path = SpawnMarkerPath(g_map);
	std::filesystem::create_directories(path.parent_path(), ec);
	{ std::ofstream out(path, std::ios::binary | std::ios::trunc); out << "spawning\n"; }
	g_spawnArmed = true;
}

void DisarmSpawnMarker(const std::string& map) {
	std::error_code ec;
	if (!map.empty()) std::filesystem::remove(SpawnMarkerPath(map), ec);
	g_spawnArmed = false;
}

Vec3 ReadVec(const JsonValue* v) {
	Vec3 out{};
	if (v && v->type == JsonValue::Type::Array && v->arr.size() == 3)
		out = {float(v->arr[0].AsNumber()), float(v->arr[1].AsNumber()), float(v->arr[2].AsNumber())};
	return out;
}

void Load(const std::string& map) {
	g_props.clear();
	g_undo.clear();
	g_selected = 0;
	g_nextId = 1;
	g_castersDirty = true;
	g_hasTriggeredProps.store(false, std::memory_order_relaxed);
	std::ifstream in(StorePath(map), std::ios::binary);
	if (!in) return;
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	JsonValue root;
	if (!JsonParse(text, root)) return;
	const JsonValue* list = root.Find("props");
	if (!list || list->type != JsonValue::Type::Array) return;
	for (const JsonValue& v : list->arr) {
		Placed p;
		p.id = v.Find("id") ? v.Find("id")->AsInt() : g_nextId;
		p.model = v.Find("model") ? v.Find("model")->AsString() : "";
		p.position = ReadVec(v.Find("pos"));
		p.angles = ReadVec(v.Find("ang"));
		p.scale = v.Find("scale") ? float(v.Find("scale")->AsNumber(1)) : 1.0f;
		p.visible = !v.Find("visible") || v.Find("visible")->AsBool(true);
		p.group = v.Find("group") ? v.Find("group")->AsString() : "";
		p.render = !v.Find("render") || v.Find("render")->AsBool(true);
		p.locked = v.Find("locked") && v.Find("locked")->AsBool(false);
		p.solid = v.Find("solid") && v.Find("solid")->AsBool(false);
		p.play = v.Find("play") ? v.Find("play")->AsString() : "";
		p.playTick = v.Find("playTick") ? v.Find("playTick")->AsInt() : 0;
		p.playLife = v.Find("playLife") ? float(v.Find("playLife")->AsNumber(0)) : 0.0f;
		if (p.model.empty()) continue;
		g_nextId = std::max(g_nextId, p.id + 1);
		g_props.push_back(p);
	}
	SyncTriggeredPropsFlag();
}

// ---- live entities ------------------------------------------------------------------------------
// Client-only entities live ABOVE the networked range (index 16384+; a spawned prop measured 16956),
// so GetHighestEntityIndex -- the networked high-water mark -- must not bound the lookup.
unsigned char* EntityAt(int index) {
	if (index < 0 || index >= 0x8000 || !g_pEntityList || !*g_pEntityList || !g_GetEntityFromIndex) return nullptr;
	__try { return static_cast<unsigned char*>(g_GetEntityFromIndex(*g_pEntityList, index)); }
	__except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool Alive(const Placed& p) {
	if (p.particle >= 0) return true; // an effect: the manager keeps it until we destroy it
	return p.entity && EntityAt(p.entityIndex) == p.entity;
}

// EFFECTS go through CS2's game particle manager, the way RagdollWeapon and native rain place
// theirs. They were info_particle_system entities first, and those broke after an Environment
// reset or a delete (user report, 2026-10-09): removing the entity released the effect, and the
// next one spawned by name came up empty. The manager's create resolves the system by name with a
// blocking load every time, so a placement always plays; destroy ends exactly that one effect.
const int kEffectControlPoints = 18;

// `values`/`count`: the points the effect reads as numbers (see below). Plain arrays: SEH below.
int CreateEffectAt(const char* name, const Vec3& position, const Props::EffectValue* values, size_t count) {
	if (!g_Original_getParticleManager || !g_Original_createParticle || !g_Original_updateParticle) return -1;
	int index = -1;
	__try {
		if (unsigned char* manager = g_Original_getParticleManager()) {
			g_Original_createParticle(manager, &index, name, 8, 0, 0, 0, 0);
			if (index >= 0) {
				// EVERY control point at the effect, not just CP0. Effects author their layout as
				// drivers on CP0..CP18 (env_fire_medium uses all 19); a CP left unset stays at the
				// WORLD ORIGIN, so effects drew stretched toward the map's centre or off-screen --
				// "not centered", and "some work, some don't" (2026-10-09). A map's
				// info_particle_system puts its unset points on itself the same way.
				float at[3] = {position.x, position.y, position.z};
				for (int cp = 0; cp <= kEffectControlPoints; ++cp)
					g_Original_updateParticle(manager, index, cp, reinterpret_cast<ParticleData*>(at), 0);
				// ...except the points the effect reads as NUMBERS (its audited profile): there the
				// world position was a random setting -- molotov_fire01 burns for 10 x CP3.x, so it
				// burned for hours on one side of a map and never on the other.
				for (size_t i = 0; i < count; ++i) {
					float value[3] = {values[i].value[0], values[i].value[1], values[i].value[2]};
					g_Original_updateParticle(manager, index, values[i].cp, reinterpret_cast<ParticleData*>(value), 0);
				}
			}
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) { index = -1; }
	return index;
}

int CreateEffect(const char* name, const Vec3& position) {
	const Props::EffectProfile* profile = EffectProfileFor(name);
	const auto values = Props::ParseEffectValues(profile ? profile->values : nullptr);
	return CreateEffectAt(name, position, values.data(), values.size());
}

void DestroyEffect(int index) {
	if (index < 0 || !g_Original_getParticleManager || !g_Original_destroyParticle) return;
	__try {
		if (unsigned char* manager = g_Original_getParticleManager())
			g_Original_destroyParticle(manager, index, true, false);
	} __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void Despawn(Placed& p) {
	if (p.particle >= 0) DestroyEffect(p.particle);
	else if (Alive(p)) Props::RemoveClientEntity(p.entity);
	p.entity = nullptr;
	p.entityIndex = -1;
	p.particle = -1;
	p.hasCachedBounds = false;
	g_castersDirty = true;
}

// A recording is running (RenderSystemDX11Hooks). Props kept out of renders are taken out of the
// world for its length.
bool g_recording = false;

// Whether a prop should be in the world right now.
bool Shown(const Placed& p) { return p.visible && !(g_recording && !p.render); }

// Wind for foliage: CS2's foliage shader sways with the level's env_wind, and most maps have none,
// so placed trees and grass stand still. One client-side wind entity covers the whole level.
float g_windStrength = 0;              // 0 = off; otherwise the gusts' top speed
unsigned char* g_wind = nullptr;
int g_windIndex = -1;

void DespawnWind() {
	if (g_wind && EntityAt(g_windIndex) == g_wind) Props::RemoveClientEntity(g_wind);
	g_wind = nullptr;
	g_windIndex = -1;
}

float g_windApplied = 0; // the strength the live wind entity carries (spawned with, or written since)

void SpawnWind(float strength) {
	if (!(strength > 0)) return;
	g_windApplied = strength;
	char minWind[16], maxWind[16], minGust[16], maxGust[16];
	std::snprintf(minWind, sizeof(minWind), "%d", int(strength * 0.4f));
	std::snprintf(maxWind, sizeof(maxWind), "%d", int(strength * 0.7f));
	std::snprintf(minGust, sizeof(minGust), "%d", int(strength * 0.8f));
	std::snprintf(maxGust, sizeof(maxGust), "%d", int(strength));
	const char* const keys[] = {"minwind", minWind, "maxwind", maxWind, "mingust", minGust, "maxgust", maxGust,
		"mingustdelay", "2", "maxgustdelay", "6", "gustduration", "3", "gustdirchange", "25", "windradius", "-1", nullptr};
	g_wind = Props::SpawnClientEntity("env_wind_clientside", "mvm_wind", "", {0, 0, 0}, {0, 30, 0}, 1, keys);
	g_windIndex = Props::ClientEntityIndex(g_wind);
	MvmDebugLog_LinefAlways("props.wind", "strength=%.0f entity=%p index=%d", strength, g_wind, g_windIndex);
}
void SpawnWind() { SpawnWind(g_windStrength); }

// A keyed Foliage wind moves the live entity's own strengths (the keyvalues SpawnWind gives it,
// in the same proportions) instead of spawning it again: a new wind entity starts its gusts over,
// and the trees jumped. False when the entity's fields cannot be found.
bool WriteWind(float strength) {
	const std::ptrdiff_t shared = WorldSchema_Offset(kWF_WindC_Shared);
	const std::ptrdiff_t fields[4] = { WorldSchema_Offset(kWF_WindS_MinWind), WorldSchema_Offset(kWF_WindS_MaxWind),
		WorldSchema_Offset(kWF_WindS_MinGust), WorldSchema_Offset(kWF_WindS_MaxGust) };
	if (!g_wind || EntityAt(g_windIndex) != g_wind || !shared || !fields[0] || !fields[1] || !fields[2] || !fields[3]) return false;
	const float scale[4] = { 0.4f, 0.7f, 0.8f, 1.0f };
	__try {
		for (int i = 0; i < 4; ++i)
			*reinterpret_cast<unsigned short*>(g_wind + shared + fields[i]) = (unsigned short)(int(strength * scale[i]));
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		return false;
	}
	g_windApplied = strength;
	return true;
}

// Scene Keys' Foliage wind (props.wind) over CONFIG's. A keyed value needs the entity to exist,
// so a key above 0 spawns it even while CONFIG's wind is off; the entity then only has its
// strengths rewritten, at most once per whole unit of change.
void PumpKeyedWind() {
	// Keyed wind only moves the live entity's strengths in place. Without those schema fields (a CS2
	// update renamed one) it is refused with the field's name, and the authored wind stays: the
	// fallback would be a new entity per unit of change, each one restarting the gusts.
	static const WorldField kKeyedWindFields[] = { kWF_WindC_Shared, kWF_WindS_MinWind, kWF_WindS_MaxWind, kWF_WindS_MinGust, kWF_WindS_MaxGust };
	bool keyed = WorldTransient::Has("props.wind");
	if (keyed && !WorldSchema_HasAll(kKeyedWindFields, std::size(kKeyedWindFields))) {
		static bool told = false;
		if (!told) {
			told = true;
			const char* missing = WorldSchema_FirstMissing(kKeyedWindFields, std::size(kKeyedWindFields));
			g_message = std::string("Keyed Foliage wind is off: the game's wind field ") + (missing ? missing : "?") + " was not found.";
			MvmDebugLog_LinefAlways("props.wind", "keyed wind refused: missing schema field %s", missing ? missing : "?");
			++g_revision;
		}
		keyed = false;
	}
	const float want = keyed ? std::clamp(float(WorldTransient::Number("props.wind", g_windStrength)), 0.0f, 200.0f) : g_windStrength;
	const bool live = g_wind && EntityAt(g_windIndex) == g_wind;
	if (!live) {
		// Runs every frame while keyed, so a curve rising from 0 has its wind on the first frame;
		// a spawn that did not take is retried at most every 250 ms.
		static ULONGLONG spawnAt = 0;
		const ULONGLONG t = GetTickCount64();
		if (want > 0 && t - spawnAt >= 250) { spawnAt = t; SpawnWind(want); }
		return;
	}
	if (std::fabs(want - g_windApplied) < 1.0f) return;
	if (!WriteWind(want)) {
		// Only CONFIG's own change respawns (once per edit). A keyed curve never does.
		if (keyed) { MvmDebugLog_LinefAlways("props.wind", "keyed wind write failed at strength=%.1f", want); g_windApplied = want; }
		else { DespawnWind(); SpawnWind(want); }
	}
	if (MvmDebugLog_Active()) {
		static ULONGLONG last = 0;
		if (GetTickCount64() - last > 250) {
			last = GetTickCount64();
			MvmDebugLog_Linef("props.wind", "keyed=%d strength=%.1f authored=%.1f", keyed ? 1 : 0, want, g_windStrength);
		}
	}
}

void Spawn(Placed& p) {
	if (!Shown(p) || p.failed || p.held) return;
	if (Triggered(p) && !p.playing) { Props::PrecacheModel(p.model.c_str()); return; } // waits for its event, loaded
	ArmSpawnMarker();
	if (Props::IsEffect(p.model)) {
		// Loaded first (the precache rule), so the first placement of a new effect never hitches.
		Props::PrecacheModel(p.model.c_str());
		p.particle = CreateEffect(p.model.c_str(), p.position);
		MvmDebugLog_LinefAlways("props.effect", "create %s at %.1f %.1f %.1f -> index %d",
			p.model.c_str(), p.position.x, p.position.y, p.position.z, p.particle);
	} else {
		p.entity = Props::SpawnClientEntity("prop_dynamic", "mvm_prop", p.model.c_str(), p.position, p.angles, p.scale);
		p.entityIndex = Props::ClientEntityIndex(p.entity);
		p.hasCachedBounds = p.entity && Props::ClientEntityBounds(p.entity, p.cachedMins, p.cachedMaxs);
	}
	if (!Live(p)) {
		p.failed = true;
		g_message = "The engine refused " + Props::DisplayName(p.model);
	} else {
		g_castersDirty = true;
	}
}

// A changed prop is replaced, not edited in place: removing and spawning again is the one path the
// engine fully supports for a client entity, and it costs one spawn per edit.
void Respawn(Placed& p) {
	LARGE_INTEGER f, t0, t1;
	QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
	Despawn(p); p.failed = false; Spawn(p); ++g_revision;
	QueryPerformanceCounter(&t1);
	if (MvmDebugLog_Active()) {
		static ULONGLONG s_last = 0;
		const ULONGLONG now = GetTickCount64();
		if (now - s_last >= 250) {
			s_last = now;
			MvmDebugLog_Linef("props.respawn", "id=%d %s %.2f ms", p.id, p.model.c_str(), double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart));
		}
	}
}
// Puts a prop at its current pose. A spawned prop cannot simply be moved: writing its scene node's
// pose moves the node but not the model drawn from it (tested 2026-10-10: the box followed the
// cursor, the model stayed where it spawned -- its mesh hangs off child nodes with their own baked
// world transforms). So it is re-created at the new pose.
void ApplyPose(Placed& p) { Respawn(p); }

Placed* Find(int id) {
	for (Placed& p : g_props) if (p.id == id) return &p;
	return nullptr;
}

std::string CurrentMap() { return Environment::CurrentMapName(); }

// The surface under the crosshair, or a point ahead of the camera when the map's collision is not
// ready. The prop faces the camera.
void AimPose(Vec3& position, Vec3& angles) {
	Environment::MapCollisionGrid_Pump();
	double origin[3] = {}, view[3] = {}, fov = 90;
	CameraBridge_GetCurrentCamera(origin, view, fov);
	const double pitch = view[0] * 3.14159265358979 / 180.0, yaw = view[1] * 3.14159265358979 / 180.0;
	const Vec3 eye{float(origin[0]), float(origin[1]), float(origin[2])};
	const Vec3 forward{float(std::cos(pitch) * std::cos(yaw)), float(std::cos(pitch) * std::sin(yaw)), float(-std::sin(pitch))};
	position = eye + forward * 240.0f;
	Environment::SurfaceHit hit;
	if (Environment::MapCollisionRaycast(eye, forward, 8192, hit)) position = hit.position;
	angles = {0.0f, float(view[1] + 180.0), 0.0f};
}

// ---- in-world editor ----------------------------------------------------------------------------
// Placing: a copy of the model follows the surface under the cursor until a click drops it.
// Editing: the selected prop carries move arrows and three turn rings (turn, tilt, roll); dragging
// one moves it live.
// Viewport coordinates (u, v) are normalized over the rendered frame, as the Config overlay sends them.
Placed g_ghost;
bool g_placing = false, g_ghostDirty = false;
float g_ghostFloorYaw = 0; // the placed copy's turn on a floor (a wall turns it to face the room)
std::atomic<bool> g_editorBusy{false}; // placing or dragging: Esc belongs to the editor
// Axis: an arrow. Turn: a ring. Surface: the prop itself, dragged along whatever is under the cursor
// (near the bottom of the view is close, toward the horizon is far), as placing does.
enum class Grab { None, Axis, Turn, Surface };
Vec3 g_surfaceOffset; // where the prop sat relative to the surface point first clicked (floor only)
Grab g_grab = Grab::None;
Environment::GizmoDrag g_drag;
Props::Ring g_ring = Props::Ring::Turn; // the ring being dragged
Vec3 g_ringAxis{0, 0, 1};               // its axis, fixed for the drag
float g_turnAnchor = 0;                 // the ring angle under the cursor when the drag began
Placed g_before;     // the grabbed prop as it was when the drag began (Esc puts it back)
bool g_grabDirty = false;
ULONGLONG g_lastLive = 0;
// A drag respawns the prop at most this often: smooth enough to follow, without a spawn per frame.
const ULONGLONG kLiveRespawnMs = 0; // instant: the pose follows the cursor every frame it moves
const int kRingPoints = 32;

// Painting: a brush (a circle on the ground under the cursor) sprays copies while the mouse is
// held. A brush holds one model or several (grass, ferns and rocks mixed); each copy picks one of
// them at random. The copies are ordinary props filed under one group (the "folder"), so the
// outliner hides, locks or removes a whole painted patch at once.
struct Brush {
	bool active = false;
	std::vector<std::string> models;
	std::string group;
	float radius = 160, spacing = 48, size = 1, jitter = 0.25f, turn = 180;
	float density = 1; // 0.05..4: how full a stroke may make the circle; past 1 closer than the spacing (PropEditMath.h)
	Props::PaintBag bag; // deals a mixed brush's models so every one appears (PaintBagNext)
	bool hasCenter = false, erasing = false;
	Vec3 center;
	uint32_t seed = 1;
	std::unordered_map<std::string, float> minsZ; // each model's own bottom, read from its first copy
	ULONGLONG lastStroke = 0;
	bool dirty = false; // painted since the last save
	// The copies this press (mouse down to up) has placed: one undo step. Spacing and density count
	// the brush's own models in its group (CrowdsBrush), so holding still or painting over a patch
	// again fills its gaps up to the density and never piles copies on top of each other.
	std::vector<int> stroke;
	std::vector<Placed> erased; // what this press erased, for its undo step
	// Cached world-space preview dots for AppendBrush (recomputed only when brush inputs change).
	std::vector<Vec3> previewDots;
	Vec3 previewCenter{};
	float previewRadius = -1, previewSpacing = -1, previewDensity = -1;
	uint32_t previewSeed = 0;
	unsigned previewRevision = ~0u;
	size_t previewModelsCount = 0;
} g_brush;
const ULONGLONG kStrokeMs = 30;   // one scatter per this long while the mouse is held
const size_t kMaxProps = 2000;    // client entities are not free; a level full of grass stops here

void SyncBusy() { g_editorBusy = g_placing || g_grab != Grab::None || g_brush.active; }

// The surface point under viewport (u, v), or a point ahead along the ray when nothing is hit.
// `normal` (optional) is the surface's, turned toward the camera; straight up when the ray hits
// nothing and the point floats in front of the camera.
bool SurfaceUnder(float u, float v, Vec3& out, Vec3* normal = nullptr) {
	Environment::MapCollisionGrid_Pump();
	Environment::Matrix vp;
	Vec3 eye, dir;
	if (!Environment::RenderedCamera(vp, eye) || !Props::CursorRay(vp, eye, u, v, dir)) return false;
	out = eye + dir * 240.0f;
	if (normal) *normal = {0, 0, 1};
	Environment::SurfaceHit hit;
	if (Environment::MapCollisionRaycast(eye, dir, 8192, hit)) {
		out = hit.position;
		if (normal) *normal = Environment::Dot(hit.normal, dir) > 0 ? hit.normal * -1.0f : hit.normal;
	}
	return true;
}

// The floor under `at`: the map's collision straight down from a little above it.
bool FloorZ(Vec3 at, float& z) {
	Environment::MapCollisionGrid_Pump();
	Environment::SurfaceHit hit;
	if (!Environment::MapCollisionRaycast({at.x, at.y, at.z + Props::kFloorProbeLift}, {0, 0, -1}, 8192, hit))
		return false;
	z = hit.position.z;
	return true;
}

// Model-space bounds of a live object. An effect has no model and no collision, so it gets a
// handle box standing on its origin, big enough to click and to carry the gizmo.
bool PropBounds(const Placed& p, Vec3& mins, Vec3& maxs) {
	if (!Live(p)) return false;
	if (Props::IsEffect(p.model)) { mins = {-16, -16, 0}; maxs = {16, 16, 48}; return true; }
	if (p.hasCachedBounds) { mins = p.cachedMins; maxs = p.cachedMaxs; return true; }
	if (!Props::ClientEntityBounds(p.entity, mins, maxs)) return false;
	p.cachedMins = mins;
	p.cachedMaxs = maxs;
	p.hasCachedBounds = true;
	return true;
}

// Model-space bottom of a live prop (0 when unreadable: most props have their origin at the base).
float MinsZ(const Placed& p) {
	Vec3 mins, maxs;
	return PropBounds(p, mins, maxs) ? mins.z : 0.0f;
}

// Rests the prop's lowest point on the floor under it.
bool SnapToFloor(Placed& p) {
	float z = 0;
	if (!FloorZ(p.position, z)) return false;
	p.position.z = Props::RestingZ(z, MinsZ(p), p.scale);
	return true;
}

// Re-creates a prop at its current pose while it is dragged or follows the cursor: on every move
// (kLiveRespawnMs 0), so the model is never behind the cursor. Respawn logs its own cost
// (props.respawn) so a slow model shows up in mvm_debug.
bool LiveUpdate(Placed& p) {
	const ULONGLONG now = GetTickCount64();
	if (now - g_lastLive < kLiveRespawnMs) return false;
	g_lastLive = now;
	Respawn(p);
	return true;
}

void StopPlacing() {
	if (g_placing) { Despawn(g_ghost); g_castersDirty = true; }
	g_placing = g_ghostDirty = false;
	SyncBusy();
}

void CancelGrab() {
	if (g_grab == Grab::None) return;
	if (Placed* p = Find(g_before.id)) {
		p->position = g_before.position;
		p->angles = g_before.angles;
		ApplyPose(*p);
	}
	g_grab = Grab::None;
	g_grabDirty = false;
	g_drag.Cancel();
	SyncBusy();
}

// Placing is a free-cam job: fly CS2's free cam to the spot (hold a mouse button to look), click to drop.
void EnterFreeCam() {
	if (MovieModeRef().GetMode() != MovieMode::Mode::FreeCam) MovieModeRef().SetMode(MovieMode::Mode::FreeCam);
}

// The pose a gizmo is drawn for: the prop being placed, else the selected live prop.
const Placed* GizmoTarget() {
	if (g_brush.active) return nullptr;
	if (g_placing) return Live(g_ghost) ? &g_ghost : nullptr;
	const Placed* p = Find(g_selected);
	// An effect waiting for its event has no particle yet, but it still has a place to move.
	return p && (Alive(*p) || Props::IsEffect(p->model)) ? p : nullptr;
}

std::vector<Vec3> StrokeNearBrush();
int BrushBudget();
// "palm tree 01", or "3 models" for a mixed brush.
std::string BrushName() {
	if (g_brush.models.empty()) return "";
	if (g_brush.models.size() == 1) return Props::DisplayName(g_brush.models[0]);
	return std::to_string(g_brush.models.size()) + " models";
}
bool InBrushGroup(const Placed& q) { return !g_brush.group.empty() && q.group == g_brush.group; }
// The copies a scatter keeps its spacing from: the brush's own models in its group. Copies of
// other models never block, so rocks paint over a grass patch (user report 2026-10-18: painting
// over an earlier patch added nothing, because every copy in the folder counted).
bool CrowdsBrush(const Placed& q) {
	return InBrushGroup(q) && std::find(g_brush.models.begin(), g_brush.models.end(), q.model) != g_brush.models.end();
}

// The brush outline on the ground, projected for the Config overlay.
void AppendBrush(JsonBuilder& j) {
	j.Key("paint"); j.BeginObject();
	j.BoolField("active", g_brush.active);
	j.Key("models"); j.BeginArray();
	for (const std::string& m : g_brush.models) j.ValueString(m);
	j.EndArray();
	j.StringField("name", BrushName());
	j.StringField("group", g_brush.group);
	j.DoubleField("radius", g_brush.radius);
	j.DoubleField("spacing", g_brush.spacing);
	j.DoubleField("size", g_brush.size);
	j.DoubleField("jitter", g_brush.jitter);
	j.DoubleField("turn", g_brush.turn);
	j.DoubleField("density", g_brush.density);
	j.BoolField("erasing", g_brush.erasing);
	int count = 0;
	for (const Placed& q : g_props) if (!g_brush.group.empty() && q.group == g_brush.group) ++count;
	j.IntField("count", count);
	Environment::Matrix vp;
	Vec3 eye;
	if (g_brush.active && g_brush.hasCenter && Environment::RenderedCamera(vp, eye)) {
		j.Key("ring"); j.BeginArray();
		for (int i = 0; i < kRingPoints; ++i) {
			const auto q = Environment::GizmoProject(vp, Props::AxisRingPoint(g_brush.center, {0, 0, 1}, g_brush.radius, i, kRingPoints));
			j.BeginArray(); j.ValueDouble(q.x); j.ValueDouble(q.y); j.ValueBool(q.visible); j.EndArray();
		}
		j.EndArray();
		// Where the next copies will land: the same scatter the stroke runs (a copy of the seed),
		// each on the ground under it. Cached in world space until brush inputs or scene revision change.
		if (!g_brush.erasing) {
			const bool dotsDirty = g_brush.previewRevision != g_revision || g_brush.previewSeed != g_brush.seed ||
				g_brush.previewRadius != g_brush.radius || g_brush.previewSpacing != g_brush.spacing ||
				g_brush.previewDensity != g_brush.density || g_brush.previewModelsCount != g_brush.models.size() ||
				g_brush.previewCenter.x != g_brush.center.x || g_brush.previewCenter.y != g_brush.center.y ||
				g_brush.previewCenter.z != g_brush.center.z;
			if (dotsDirty) {
				g_brush.previewDots.clear();
				uint32_t seed = g_brush.seed;
				for (const Vec3& at : Props::Scatter(g_brush.center, g_brush.radius, Props::PaintSpacing(g_brush.spacing, g_brush.density), BrushBudget(), seed, StrokeNearBrush(), Props::kPaintScatterAttempts)) {
					float z = at.z;
					FloorZ({at.x, at.y, g_brush.center.z + Props::PaintProbeLift(g_brush.radius)}, z);
					g_brush.previewDots.push_back({at.x, at.y, z});
				}
				g_brush.previewCenter = g_brush.center;
				g_brush.previewRadius = g_brush.radius;
				g_brush.previewSpacing = g_brush.spacing;
				g_brush.previewDensity = g_brush.density;
				g_brush.previewSeed = g_brush.seed;
				g_brush.previewRevision = g_revision;
				g_brush.previewModelsCount = g_brush.models.size();
			}
			j.Key("dots"); j.BeginArray();
			for (const Vec3& dot : g_brush.previewDots) {
				const auto q = Environment::GizmoProject(vp, dot);
				j.BeginArray(); j.ValueDouble(q.x); j.ValueDouble(q.y); j.ValueBool(q.visible); j.EndArray();
			}
			j.EndArray();
		}
	}
	j.EndObject();
}

// The brush's own copies near it (CrowdsBrush): what the next scatter keeps its spacing from.
std::vector<Vec3> StrokeNearBrush() {
	std::vector<Vec3> existing;
	const float reach = g_brush.radius + g_brush.spacing;
	for (const Placed& q : g_props) {
		if (!CrowdsBrush(q)) continue;
		const float dx = q.position.x - g_brush.center.x, dy = q.position.y - g_brush.center.y;
		if (dx * dx + dy * dy <= reach * reach) existing.push_back(q.position);
	}
	return existing;
}

// How many copies the next scatter may add: the density's share of the circle, less the brush
// brush's own copies already inside it, at most one batch.
int BrushBudget() {
	int inside = 0;
	const float r2 = g_brush.radius * g_brush.radius;
	for (const Placed& q : g_props) {
		if (!CrowdsBrush(q)) continue;
		const float dx = q.position.x - g_brush.center.x, dy = q.position.y - g_brush.center.y;
		if (dx * dx + dy * dy <= r2) ++inside;
	}
	return Props::PaintBudget(g_brush.radius, g_brush.spacing, g_brush.density, inside, Props::PaintBatch(int(g_brush.models.size())));
}

// One press of the brush (mouse down to up) is one undo step: what it painted and what it erased.
void EndBrushPress() {
	UndoStep step;
	step.added = g_brush.stroke;
	step.removed = std::move(g_brush.erased);
	g_brush.erased.clear();
	g_brush.stroke.clear();
	PushUndo(std::move(step));
}

// One scatter under the brush: new copies in the gaps of what this stroke already placed there.
// The points are exactly the ones the brush outline previews (same seed, same spacing, same budget).
void PaintStroke() {
	if (!g_brush.active || !g_brush.hasCenter || g_brush.models.empty()) return;
	if (g_props.size() >= kMaxProps) { g_message = "That is the most props a scene can hold"; return; }
	LARGE_INTEGER freq, t0, t1;
	QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&t0);
	double spawnMs = 0, worstSpawnMs = 0;
	int spawned = 0;
	const auto points = Props::Scatter(g_brush.center, g_brush.radius, Props::PaintSpacing(g_brush.spacing, g_brush.density), BrushBudget(), g_brush.seed, StrokeNearBrush(), Props::kPaintScatterAttempts);
	for (const Vec3& at : points) {
		if (g_props.size() >= kMaxProps) break;
		float z = 0;
		// The ground under each copy: probed from a little above the brush's centre height, so a
		// stroke across a kerb or a slope follows it.
		if (!FloorZ({at.x, at.y, g_brush.center.z + Props::PaintProbeLift(g_brush.radius)}, z)) continue;
		Placed q;
		q.id = g_nextId++;
		q.model = g_brush.models[size_t(Props::PaintBagNext(g_brush.bag, int(g_brush.models.size()), g_brush.seed))];
		q.group = g_brush.group;
		q.scale = Props::PaintScale(g_brush.size, g_brush.jitter, g_brush.seed);
		q.angles = {0, Props::PaintYaw(g_brush.turn, g_brush.seed), 0};
		q.position = {at.x, at.y, z};
		// Each model's own bottom, read once from its first copy, rests every copy on the ground.
		// Once known, a copy spawns straight at its resting height (one spawn, not two). An effect
		// has no model bounds and plays from where it stands.
		auto mz = g_brush.minsZ.find(q.model);
		const bool effect = Props::IsEffect(q.model);
		if (!effect && mz != g_brush.minsZ.end()) q.position.z = Props::RestingZ(z, mz->second, q.scale);
		LARGE_INTEGER s0, s1;
		QueryPerformanceCounter(&s0);
		Spawn(q);
		QueryPerformanceCounter(&s1);
		const double ms = double(s1.QuadPart - s0.QuadPart) * 1000.0 / double(freq.QuadPart);
		spawnMs += ms; worstSpawnMs = (std::max)(worstSpawnMs, ms); ++spawned;
		if (!Live(q)) continue;
		if (!effect && mz == g_brush.minsZ.end()) {
			mz = g_brush.minsZ.emplace(q.model, MinsZ(q)).first;
			if (std::abs(mz->second) > 0.01f) { q.position.z = Props::RestingZ(z, mz->second, q.scale); Respawn(q); }
		}
		g_props.push_back(q);
		g_brush.stroke.push_back(q.id);
		g_brush.dirty = true;
	}
	++g_revision;
	QueryPerformanceCounter(&t1);
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("props.paint", "spray points=%zu spawned=%d total=%.2f ms spawns=%.2f ms worst=%.2f ms props=%zu models=%zu",
			points.size(), spawned, double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(freq.QuadPart), spawnMs, worstSpawnMs,
			g_props.size(), g_brush.models.size());
}

// Removes this group's copies under the brush.
void PaintErase() {
	if (!g_brush.active || !g_brush.hasCenter) return;
	const float r2 = g_brush.radius * g_brush.radius;
	size_t before = g_props.size();
	for (Placed& q : g_props) {
		if (q.group != g_brush.group) continue;
		const float dx = q.position.x - g_brush.center.x, dy = q.position.y - g_brush.center.y;
		if (dx * dx + dy * dy <= r2) { g_brush.erased.push_back(q); Despawn(q); q.id = -q.id; }
	}
	g_props.erase(std::remove_if(g_props.begin(), g_props.end(), [](const Placed& q) { return q.id < 0; }), g_props.end());
	if (g_props.size() != before) { g_brush.dirty = true; ++g_revision; }
}

void StopPainting() {
	if (!g_brush.active) return;
	g_brush.active = false;
	g_brush.hasCenter = false;
	EndBrushPress();
	if (g_brush.dirty) { Save(); g_brush.dirty = false; }
	SyncBusy();
}

void AppendGizmo(JsonBuilder& j) {
	const Placed* p = GizmoTarget();
	Environment::Matrix vp;
	Vec3 eye;
	if (!p || !Environment::RenderedCamera(vp, eye)) return;
	auto point = [&](Vec3 w) {
		const auto q = Environment::GizmoProject(vp, w);
		j.BeginArray(); j.ValueDouble(q.x); j.ValueDouble(q.y); j.ValueBool(q.visible); j.EndArray();
	};
	const float size = Environment::GizmoWorldSize(vp, p->position);
	j.Key("gizmo"); j.BeginObject();
	j.Key("origin"); point(p->position);
	j.Key("axes"); j.BeginArray();
	for (int i = 0; i < 3; ++i) point(p->position + Environment::GizmoAxis(i) * size);
	j.EndArray();
	// turn, tilt, roll
	j.Key("rings"); j.BeginArray();
	for (int r = 0; r < 3; ++r) {
		const Vec3 axis = Props::RingAxis(p->angles, Props::Ring(r));
		j.BeginArray();
		for (int i = 0; i < kRingPoints; ++i) point(Props::AxisRingPoint(p->position, axis, size * 0.8f, i, kRingPoints));
		j.EndArray();
	}
	j.EndArray();
	Vec3 mins, maxs;
	if (PropBounds(*p, mins, maxs)) {
		Vec3 corners[8];
		Props::BoxCorners(p->position, p->angles, p->scale, mins, maxs, corners);
		j.Key("bounds"); j.BeginArray();
		for (const Vec3& c : corners) point(c);
		j.EndArray();
	}
	j.EndObject();
}

// A marker's reach on screen (fraction of the frame, either side of its centre): the same size
// however far the light or mesh is, so a distant one is as easy to click as a near one. Matches
// the 26 px icon the view draws, with a little slack.
constexpr float kMarkerReach = 0.02f;

// What a click at (u, v) picks: a CS2 asset (its id), an Environment mesh or light (minus its id),
// or nothing (0). The nearest box under the cursor wins; a light's dot is drawn over everything, so
// a cursor on a dot always picks that light.
int PickAt(float u, float v) {
	Environment::Matrix vp;
	Vec3 eye;
	if (!Environment::RenderedCamera(vp, eye)) return 0;
	std::vector<Props::PickCandidate> candidates;
	for (const Placed& q : g_props) {
		Vec3 mins, maxs, corners[8];
		if (q.locked) continue;
		if (Props::IsEffect(q.model)) {
			// An effect is picked by its icon (AppendMarkers), live or waiting for its event.
			if (!q.visible) continue;
			const auto c = Environment::GizmoProject(vp, q.position);
			if (!c.visible) continue;
			Props::ScreenRect r;
			r.x0 = c.x - kMarkerReach; r.x1 = c.x + kMarkerReach;
			r.y0 = c.y - kMarkerReach; r.y1 = c.y + kMarkerReach;
			r.valid = true;
			candidates.push_back({q.id, r, 0.f});
			continue;
		}
		if (!Alive(q) || !PropBounds(q, mins, maxs)) continue;
		Props::BoxCorners(q.position, q.angles, q.scale, mins, maxs, corners);
		const Vec3 d = q.position - eye;
		candidates.push_back({q.id, Props::ProjectRect(vp, corners, 8), std::sqrt(Environment::Dot(d, d))});
	}
	int markers = 0;
	for (const auto& box : Environment::ScenePickBoxes()) {
		// Every light and mesh carries an icon drawn over everything: a cursor on it picks that
		// object, ahead of whatever stands in front of it.
		const auto c = Environment::GizmoProject(vp, box.center);
		if (c.visible) {
			Props::ScreenRect r;
			r.x0 = c.x - kMarkerReach; r.x1 = c.x + kMarkerReach;
			r.y0 = c.y - kMarkerReach; r.y1 = c.y + kMarkerReach;
			r.valid = true;
			candidates.push_back({-box.id, r, 0.f});
			++markers;
		}
		if (box.light) continue;
		// A mesh is also picked by its own box, like a CS2 asset.
		const Vec3 d = box.center - eye;
		candidates.push_back({-box.id, Props::ProjectRect(vp, box.corners, 8), std::sqrt(Environment::Dot(d, d))});
	}
	const int picked = Props::Pick(candidates, u, v);
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("props.pick", "at %.4f %.4f: %zu candidates (%d markers) -> %d", u, v, candidates.size(), markers, picked);
	return picked;
}

// Over the view: every light's dot (its type and colour), and the outline and name of whatever
// the cursor is over, so a click is never a guess.
void AppendMarkers(JsonBuilder& j) {
	Environment::Matrix vp;
	Vec3 eye;
	if (!Environment::RenderedCamera(vp, eye)) return;
	auto point = [&](Vec3 w) {
		const auto q = Environment::GizmoProject(vp, w);
		j.BeginArray(); j.ValueDouble(q.x); j.ValueDouble(q.y); j.ValueBool(q.visible); j.EndArray();
	};
	const auto boxes = Environment::ScenePickBoxes();
	j.Key("markers"); j.BeginArray();
	for (const auto& box : boxes) {
		j.BeginObject();
		j.IntField("id", box.id);
		j.StringField("kind", box.kind);
		j.StringField("name", box.name);
		j.BoolField("selected", box.selected);
		char color[16];
		snprintf(color, sizeof(color), "#%02x%02x%02x",
			int(std::clamp(box.color.x, 0.f, 1.f) * 255.f + .5f), int(std::clamp(box.color.y, 0.f, 1.f) * 255.f + .5f),
			int(std::clamp(box.color.z, 0.f, 1.f) * 255.f + .5f));
		j.StringField("color", color);
		// Its kind's colour, the in-world markers' palette (SceneMarkerMath.h): the icon's ring and tag.
		const Marker::Rgb* accent = box.kind == "camera" ? &Marker::kSceneCamera : box.kind == "point" ? &Marker::kPointLight
			: box.kind == "spot" ? &Marker::kSpotLight : box.kind == "area" ? &Marker::kAreaLight : nullptr;
		if (accent) {
			snprintf(color, sizeof(color), "#%02x%02x%02x", accent->r, accent->g, accent->b);
			j.StringField("accent", color);
		}
		j.Key("at"); point(box.center);
		j.EndObject();
	}
	// Every placed effect: a particle has nothing to click, and one waiting for its event shows
	// nothing at all, so its icon is where it is (Event FX's orange; the tag names its event).
	for (const Placed& p : g_props) {
		if (!Props::IsEffect(p.model) || !p.visible) continue;
		j.BeginObject();
		j.IntField("id", p.id);
		j.StringField("kind", "effect");
		j.StringField("name", Props::DisplayName(p.model));
		j.BoolField("selected", p.id == g_selected);
		j.StringField("color", "#ffb86b");
		j.StringField("accent", "#ffb86b");
		j.StringField("play", p.play);
		j.BoolField("playing", p.playing);
		j.Key("at"); point(p.position);
		j.EndObject();
	}
	// Event FX entries placed at a spot (ENVIRONMENT > EVENT FX): the same icon, so the place an
	// effect will play is visible before its event. A click on it selects that entry (`eventfx`).
	std::vector<EventFxSpot> spots;
	EventFx_Spots(spots);
	for (const EventFxSpot& s : spots) {
		j.BeginObject();
		j.IntField("eventfx", s.id);
		j.StringField("kind", "effect");
		j.StringField("name", s.name);
		j.BoolField("selected", s.selected);
		j.StringField("color", s.enabled ? "#ffb86b" : "#8b95a3");
		j.StringField("accent", s.enabled ? "#ffb86b" : "#8b95a3");
		j.StringField("play", s.trigger);
		j.Key("at"); point(Vec3{s.pos[0], s.pos[1], s.pos[2]});
		j.EndObject();
	}
	j.EndArray();
	if (!g_hover) return;
	j.Key("hover"); j.BeginObject();
	if (g_hover > 0) {
		const Placed* p = Find(g_hover);
		Vec3 mins, maxs, corners[8];
		if (p && Alive(*p) && PropBounds(*p, mins, maxs)) {
			Props::BoxCorners(p->position, p->angles, p->scale, mins, maxs, corners);
			j.StringField("name", Props::DisplayName(p->model));
			j.StringField("kind", Props::IsEffect(p->model) ? "Effect" : "CS2 asset");
			j.Key("bounds"); j.BeginArray();
			for (const Vec3& c : corners) point(c);
			j.EndArray();
		}
	} else {
		for (const auto& box : boxes) {
			if (box.id != -g_hover) continue;
			j.StringField("name", box.name);
			j.StringField("kind", box.kind == "camera" ? "Camera" : box.light ? "Light" : "Mesh");
			j.BoolField("light", box.light);
			j.Key("at"); point(box.center);
			if (!box.light) {
				j.Key("bounds"); j.BeginArray();
				for (const Vec3& c : box.corners) point(c);
				j.EndArray();
			}
		}
	}
	j.EndObject();
}

int ParseCategory(const char* s) {
	if (!s) return 0;
	if (!_stricmp(s, "foliage")) return 1;
	if (!_stricmp(s, "props")) return 2;
	if (!_stricmp(s, "map")) return 3;
	if (!_stricmp(s, "effects")) return 4;
	return 0;
}
const char* CategoryToken(Props::Category c) {
	switch (c) {
	case Props::Category::Foliage: return "foliage";
	case Props::Category::Props: return "props";
	case Props::Category::Map: return "map";
	case Props::Category::Effects: return "effects";
	default: return "all";
	}
}

} // namespace

bool Props_EditorBusy() { return g_editorBusy; }

void Props_OnShutdown() {
	FlushSaveIfDue(0, true);
	if (g_spawnArmed) DisarmSpawnMarker(g_map);
}

void Props_StopEditing() {
	StopPainting();
	CancelGrab();
	StopPlacing();
}

namespace {
// Rebuilt only when placed props, recording state, or placing ghost changed. The margin
// covers the one frame between this publish and the render thread's upload.
void PublishCasterBoxes() {
	if (!g_castersDirty) return;
	g_castersDirty = false;
	std::vector<Environment::PlacedCasterBox> boxes;
	const auto add = [&](const Placed& p) {
		Vec3 mins, maxs, corners[8];
		if (Props::IsEffect(p.model) || !Alive(p) || !PropBounds(p, mins, maxs)) return;
		Props::BoxCorners(p.position, p.angles, p.scale, mins, maxs, corners);
		Environment::PlacedCasterBox box{corners[0], corners[0]};
		for (const Vec3& c : corners) {
			box.low = {std::min(box.low.x, c.x), std::min(box.low.y, c.y), std::min(box.low.z, c.z)};
			box.high = {std::max(box.high.x, c.x), std::max(box.high.y, c.y), std::max(box.high.z, c.z)};
		}
		box.low = box.low - Vec3{8, 8, 8};
		box.high = box.high + Vec3{8, 8, 8};
		boxes.push_back(box);
	};
	for (const Placed& p : g_props) if (Shown(p)) add(p);
	if (g_placing) add(g_ghost);
	if (boxes.empty() && !g_hadCasters) return;
	g_hadCasters = !boxes.empty();
	Environment::SetPlacedCasterBoxes(boxes);
}
} // namespace

// ---- Effects that play on a demo event or at a tick -------------------------------------------------
namespace {
std::mutex g_triggerMutex;
std::vector<std::string> g_triggerQueue; // tokens fired since the last frame ("#<id>": play that one now)
int g_lastTriggerTick = -1;
double g_lastTriggerTime = -1;

double DemoSeconds() {
	double t = 0;
	if (!g_MirvTime.GetCurrentDemoTime(t)) t = g_MirvTime.curtime_get();
	return std::isfinite(t) ? t : 0.0;
}

// Starts the effect again from its first frame: a new particle, not the old one rewound.
void StartPlaying(Placed& p, double now) {
	if (Live(p)) Despawn(p);
	p.failed = false;
	p.playing = true;
	p.playUntil = now + (p.playLife > 0 ? p.playLife : 6.0);
	Spawn(p);
	if (!Live(p)) p.playing = false;
	MvmDebugLog_LinefAlways("props.trigger", "id=%d play=%s %s -> particle %d until %.2f", p.id, p.play.c_str(),
		p.model.c_str(), p.particle, p.playUntil);
	++g_revision;
}

void StopPlaying(Placed& p) {
	if (Live(p)) Despawn(p);
	p.playing = false;
	++g_revision;
}

// Every frame: an effect plays when its event was fired or the playhead crossed its tick, and stops
// when its time is up, when the demo is rewound past it, or when it is hidden.
void PumpTriggers() {
	const bool hasTriggered = g_hasTriggeredProps.load(std::memory_order_relaxed);
	if (!hasTriggered && !g_hasQueuedTriggers.load(std::memory_order_acquire)) return;
	std::vector<std::string> fired;
	if (g_hasQueuedTriggers.exchange(false, std::memory_order_acq_rel)) {
		std::lock_guard<std::mutex> lock(g_triggerMutex);
		fired.swap(g_triggerQueue);
	}
	if (!hasTriggered || g_map.empty() || GetTickCount64() - g_mapSince < 3000) return;
	const double now = DemoSeconds();
	int tick = 0;
	const bool haveTick = g_MirvTime.GetCurrentDemoTick(tick);
	const bool rewound = g_lastTriggerTime >= 0 && now < g_lastTriggerTime - 0.15;
	const bool crossed = haveTick && !rewound && g_lastTriggerTick >= 0 && tick > g_lastTriggerTick && tick - g_lastTriggerTick <= 64;
	for (Placed& p : g_props) {
		if (!Triggered(p)) continue;
		if (p.playing && (rewound || now >= p.playUntil || !Shown(p))) StopPlaying(p);
		if (!Shown(p) || p.held) continue;
		bool go = crossed && p.play == "tick" && p.playTick > g_lastTriggerTick && p.playTick <= tick;
		if (!go && !fired.empty()) {
			char idTok[24];
			std::snprintf(idTok, sizeof(idTok), "#%d", p.id);
			for (const std::string& t : fired) {
				if (t == p.play || t == idTok) { go = true; break; }
			}
		}
		if (go) StartPlaying(p, now);
	}
	g_lastTriggerTime = now;
	if (haveTick) g_lastTriggerTick = tick;
}
} // namespace

void Props_FireTrigger(const char* token) {
	if (!token || !*token) return;
	if (!g_hasTriggeredProps.load(std::memory_order_relaxed)) return;
	{
		std::lock_guard<std::mutex> lock(g_triggerMutex);
		if (g_triggerQueue.size() < 64) g_triggerQueue.push_back(token);
	}
	g_hasQueuedTriggers.store(true, std::memory_order_release);
}

bool Props_PrecacheEffect(const char* system) { return Props::PrecacheModel(system); }

int Props_SpawnEffect(const char* system, const float position[3]) {
	if (!system || !position) return -1;
	return CreateEffect(system, Vec3{position[0], position[1], position[2]});
}

void Props_DestroyEffect(int particle) { DestroyEffect(particle); }

void Props_LookAt(const float pos[3]) {
	// From the side the camera is on now, a little back and above, looking down at the point.
	double org[3] = {}, ang[3] = {}, fov = 90.0;
	CameraBridge_GetCurrentCamera(org, ang, fov);
	const double kPi = 3.14159265358979, back = 260.0, up = 110.0;
	const double dx = pos[0] - org[0], dy = pos[1] - org[1];
	const double yaw = std::sqrt(dx * dx + dy * dy) > 1.0 ? std::atan2(dy, dx) : ang[1] * kPi / 180.0;
	CameraBridge_SetFreeCamEnabled(true);
	CameraBridge_SetCameraPose(pos[0] - std::cos(yaw) * back, pos[1] - std::sin(yaw) * back, pos[2] + up,
		std::atan2(up, back) * 180.0 / kPi, yaw * 180.0 / kPi, 0.0, fov);
	MvmDebugLog_LinefAlways("props.goto", "look at %.1f %.1f %.1f from yaw %.1f", pos[0], pos[1], pos[2], yaw * 180.0 / kPi);
}

bool Props_CrosshairPoint(float out[3]) {
	if (g_map.empty()) return false;
	Vec3 position, angles;
	AimPose(position, angles);
	out[0] = position.x; out[1] = position.y; out[2] = position.z;
	return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

void Props_RunMainThreadFrame() {
	PropPreview_RunFrame(); // every frame: the preview's fit must land before it is drawn
	PumpTriggers();         // every frame, so an effect starts on the frame of its event
	// Pump the collision grid once props are active, placed, or the catalog has been opened.
	if (g_placing || g_brush.active || g_grab != Grab::None || !g_props.empty() || g_catalogLoaded)
		Environment::MapCollisionGrid_Pump();
	PublishCasterBoxes();
	if (g_spawnArmed) ++g_framesSinceSpawn;
	// Every frame, so the first recorded frame already lacks the props kept out of renders.
	if (const bool recording = AfxStreams_IsRcording(); recording != g_recording) {
		g_recording = recording;
		for (Placed& p : g_props) {
			if (p.render) continue;
			if (recording) Despawn(p); else Spawn(p);
		}
		g_castersDirty = true;
		++g_revision;
	}
	// A throttled live move that the cursor has since stopped on still lands.
	if (g_placing && g_ghostDirty && LiveUpdate(g_ghost)) g_ghostDirty = false;
	if (g_grab != Grab::None && g_grabDirty)
		if (Placed* p = Find(g_before.id); p && LiveUpdate(*p)) g_grabDirty = false;
	const ULONGLONG now = GetTickCount64();
	FlushSaveIfDue(now);
	// A keyed Foliage wind curve is written every frame; behind the 250 ms throttle below it played
	// as 4 Hz steps, and a curve rising from 0 had no wind for up to 250 ms.
	if (!g_map.empty() && now - g_mapSince >= 3000 && ((g_wind && EntityAt(g_windIndex) == g_wind) || WorldTransient::Has("props.wind")))
		PumpKeyedWind();
	if (now - g_lastCheck < 250) return;
	g_lastCheck = now;
	const std::string map = CurrentMap();
	if (map != g_map) {
		FlushSaveIfDue(now, true);
		// A new level: the old entities went with it.
		g_placing = g_ghostDirty = false;
		g_grab = Grab::None;
		g_brush.active = false;
		g_brush.hasCenter = false;
		g_brush.minsZ.clear();
		g_brush.stroke.clear();
		g_brush.erased.clear();
		g_brush.previewDots.clear();
		g_brush.previewRevision = ~0u;
		g_hover = 0;
		SyncBusy();
		for (Placed& p : g_props) { p.entity = nullptr; p.entityIndex = -1; p.particle = -1; p.playing = false; p.hasCachedBounds = false; }
		g_wind = nullptr; g_windIndex = -1;
		// Leaving a level the game survived on: its spawns are not why anything crashed.
		if (g_spawnArmed) DisarmSpawnMarker(g_map);
		g_map = map;
		g_mapSince = now;
		g_restoreHeld = false;
		g_castersDirty = true;
		if (!map.empty()) Load(map);
		else {
			g_props.clear();
			g_undo.clear();
			g_selected = 0;
			g_hasTriggeredProps.store(false, std::memory_order_relaxed);
		}
		std::error_code ec;
		if (!map.empty() && std::filesystem::exists(SpawnMarkerPath(map), ec)) {
			g_restoreHeld = !g_props.empty();
			for (Placed& p : g_props) p.held = true;
			if (g_restoreHeld)
				g_message = "The game closed while objects on this map were being placed, so the " +
					std::to_string(g_props.size()) + " saved object(s) were not loaded. Load them again, or clear them.";
			else
				DisarmSpawnMarker(map);
			MvmDebugLog_LinefAlways("props.guard", "map=%s previous spawn never settled: held=%d saved=%zu",
				map.c_str(), int(g_restoreHeld), g_props.size());
		}
		LoadMapModels(map);
		// Only warm up the spawner on map load when this map actually has saved props;
		// single-pass resolution is fast enough on first placement otherwise.
		if (!map.empty() && !g_props.empty()) Props::ClientEntitySpawnAvailable();
		++g_revision;
		return;
	}
	if (g_map.empty() || now - g_mapSince < 3000) return; // let the level finish loading
	if (g_spawnArmed && now - g_lastSpawn > kSpawnSettleMs && g_framesSinceSpawn >= 600)
		DisarmSpawnMarker(g_map); // it survived, and kept drawing
	// A demo seek (full update) can clear client entities; put ours back.
	for (Placed& p : g_props) {
		if (!Shown(p) || p.failed || p.held) continue;
		if (Triggered(p) && !p.playing) {
			// Waiting for its event: not spawned, but loaded now, so the event's frame never stalls
			// on a blocking load. A map's saved effects reach this once the level has settled.
			if (!p.precached) { Props::PrecacheModel(p.model.c_str()); p.precached = true; }
			continue;
		}
		if (!Alive(p)) { p.entity = nullptr; Spawn(p); ++g_revision; }
	}
	PumpKeyedWind();
}

float Props_WindStrength() { return g_windStrength; }

void Props_AgentSearch(JsonBuilder& out, const std::string& query, int limit, bool foliage) {
	LoadCatalog();
	const auto found = Props::SearchIndexed(g_catalog, query,
		foliage ? Props::Category::Foliage : Props::Category::Props, Props::MapToken(g_map), 0, limit);
	out.IntField("total", found.total);
	out.Key("models"); out.BeginArray();
	for (int index : found.indices) {
		const std::string& model = g_catalog[index].path;
		out.BeginObject();
		out.StringField("model", model);
		out.StringField("name", Props::DisplayName(model));
		out.EndObject();
	}
	out.EndArray();
}

void Props_AgentList(JsonBuilder& out, int offset, int limit) {
	out.IntField("total", int64_t(g_props.size()));
	out.Key("props"); out.BeginArray();
	for (size_t i = size_t(offset); i < g_props.size() && i < size_t(offset) + size_t(limit); ++i) {
		const Placed& p = g_props[i];
		out.BeginObject();
		out.IntField("id", p.id);
		out.StringField("model", p.model);
		out.Key("position"); out.BeginArray();
		out.ValueDouble(p.position.x); out.ValueDouble(p.position.y); out.ValueDouble(p.position.z);
		out.EndArray();
		out.Key("angles"); out.BeginArray();
		out.ValueDouble(p.angles.x); out.ValueDouble(p.angles.y); out.ValueDouble(p.angles.z);
		out.EndArray();
		out.DoubleField("scale", p.scale);
		out.BoolField("visible", p.visible);
		out.BoolField("locked", p.locked);
		out.BoolField("live", Alive(p));
		out.EndObject();
	}
	out.EndArray();
}

int Props_AgentPlace(const std::string& map, const std::string& model, const float position[3],
                     const float angles[3], float scale, float clearance, int existingId,
                     bool groundSnap, float outPosition[3]) {
	if (g_map != map || g_map.empty()) throw std::runtime_error("Wait for props to load for the current map");
	if (Props_EditorBusy() || g_restoreHeld) throw std::runtime_error("Finish the current prop edit or restore first");
	Placed* existing = existingId ? Find(existingId) : nullptr;
	if (existingId && (!existing || existing->locked || existing->held || !Shown(*existing)))
		throw std::runtime_error("The prop is missing, locked, hidden, or held back");
	if (!existing && g_props.size() >= kMaxProps) throw std::runtime_error("The scene already holds the most props it can");
	Placed candidate = existing ? *existing : Placed{};
	ClearLive(candidate);
	if (!existing) {
		LoadCatalog();
		if (std::none_of(g_catalog.begin(), g_catalog.end(), [&](const auto& e) { return e.path == model; }))
			throw std::runtime_error("Model is absent from the current asset catalog");
		candidate.id = g_nextId;
		candidate.model = model;
		candidate.solid = g_solidNew;
	}
	if (Props::IsEffect(candidate.model)) throw std::runtime_error("Placement requires a model with bounds");
	candidate.position = {position[0], position[1], position[2]};
	candidate.angles = {angles[0], angles[1], angles[2]};
	candidate.scale = scale;
	Spawn(candidate);
	if (!Live(candidate)) throw std::runtime_error("The engine refused to spawn the model");
	auto refuse = [&](const std::string& why) {
		Despawn(candidate);
		throw std::runtime_error(why);
	};

	Vec3 mins, maxs;
	if (!PropBounds(candidate, mins, maxs)) refuse("The engine did not supply model bounds");
	const float reachX = std::max(std::abs(mins.x), std::abs(maxs.x));
	const float reachY = std::max(std::abs(mins.y), std::abs(maxs.y));
	const float needed = scale * (groundSnap
		? std::max(std::hypot(reachX, reachY), std::max(0.0f, maxs.z - mins.z) * 0.5f)
		: std::hypot(reachX, reachY, std::max(std::abs(mins.z), std::abs(maxs.z))));
	if (needed > clearance)
		refuse("The model needs a clearance radius of at least " + std::to_string(int(std::ceil(needed))) + " units at this scale");
	if (groundSnap) {
		float floorZ = position[2];
		FloorZ(candidate.position, floorZ);
		const float restingZ = Props::RestingZ(floorZ, mins.z, scale);
		if (std::fabs(restingZ - candidate.position.z) > 0.01f) {
			candidate.position.z = restingZ;
			Despawn(candidate);
			candidate.failed = false;
			Spawn(candidate);
			if (!Live(candidate)) throw std::runtime_error("The engine refused to spawn the ground-snapped model");
		}
	}
	if (outPosition) {
		outPosition[0] = candidate.position.x;
		outPosition[1] = candidate.position.y;
		outPosition[2] = candidate.position.z;
	}
	const int id = candidate.id;
	if (existing) {
		Placed before = std::move(*existing);
		*existing = std::move(candidate);
		if (!Save()) {
			Despawn(*existing);
			*existing = std::move(before);
			throw std::runtime_error("Could not save the prop pose; the previous pose was kept");
		}
		Despawn(before);
		PushChanged(before);
	} else {
		g_props.push_back(std::move(candidate));
		if (!Save()) {
			Despawn(g_props.back());
			g_props.pop_back();
			throw std::runtime_error("Could not save the new prop");
		}
		++g_nextId;
		PushAdded(id);
	}
	g_castersDirty = true;
	g_selected = id;
	g_message.clear();
	++g_revision;
	return id;
}

void Props_AgentRemove(const std::string& map, int id) {
	if (g_map != map || g_map.empty()) throw std::runtime_error("Wait for props to load for the current map");
	if (Props_EditorBusy() || g_restoreHeld) throw std::runtime_error("Finish the current prop edit or restore first");
	Placed* p = Find(id);
	if (!p || p->locked || p->held) throw std::runtime_error("The prop is missing, locked, or held back");
	UndoStep step;
	Despawn(*p);
	step.removed.push_back(*p);
	g_props.erase(std::remove_if(g_props.begin(), g_props.end(), [&](const Placed& q) { return q.id == id; }), g_props.end());
	if (!Save()) {
		Placed restored = step.removed.back();
		ClearLive(restored);
		Spawn(restored);
		g_props.push_back(std::move(restored));
		throw std::runtime_error("Could not save the prop removal; the prop was kept");
	}
	PushUndo(std::move(step));
	SyncTriggeredPropsFlag();
	g_castersDirty = true;
	if (g_selected == id) g_selected = 0;
	g_message.clear();
	++g_revision;
}

// The panel's own undo, with its outcome reported instead of only shown.
std::string Props_AgentUndo(const std::string& map) {
	if (g_map != map || g_map.empty()) throw std::runtime_error("Wait for props to load for the current map");
	if (Props_EditorBusy() || g_restoreHeld) throw std::runtime_error("Finish the current prop edit or restore first");
	if (g_undo.empty() && !Environment::LastUndoStamp()) throw std::runtime_error("Nothing to undo");
	advancedfx::CFakeCommandArgs undo("mirv_filmmaker");
	undo.AddArg("props");
	undo.AddArg("undo");
	Props_RunCommand(undo.ArgC(), &undo, "mirv_filmmaker");
	return g_message;
}

void Props_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* sub = argc >= 3 ? args->ArgV(2) : "";
	auto arg = [&](int i) -> const char* { return argc > i ? args->ArgV(i) : ""; };
	try {
		if (!_stricmp(sub, "search")) {
			LoadCatalog();
			g_query = arg(3);
			g_category = Props::Category(ParseCategory(arg(4)));
			g_limit = std::clamp(*arg(5) ? atoi(arg(5)) : 24, 1, kMaxLimit);
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "wind")) { // wind <speed>: sway for foliage across the level; 0 is off
			g_windStrength = std::max(0.0f, std::min(200.0f, float(atof(arg(3)))));
			DespawnWind();
			if (!g_map.empty()) SpawnWind();
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "preview")) { // the model the CS2 ASSETS preview panel shows; off stops
			PropPreview_Set(_stricmp(arg(3), "off") ? arg(3) : "");
			++g_revision;
			return;
		}
		if (g_map.empty() && _stricmp(sub, "status") && *sub) throw std::runtime_error("Load a map or demo first");
		if (!_stricmp(sub, "add")) {
			Placed p;
			p.id = g_nextId++;
			p.model = arg(3);
			if (p.model.empty()) throw std::runtime_error("usage: props add <models/....vmdl>");
			p.solid = g_solidNew && !Props::IsEffect(p.model);
			AimPose(p.position, p.angles);
			Spawn(p);
			if (!Live(p)) throw std::runtime_error("The engine refused " + p.model);
			g_props.push_back(p);
			PushAdded(p.id);
			g_selected = p.id;
			g_message.clear();
			Save();
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "undo")) { // the last change to a scene object: CS2 asset, light or mesh
			if (g_placing) { StopPlacing(); ++g_revision; return; } // mid-placement: just drop the copy
			if (g_grab != Grab::None) { CancelGrab(); ++g_revision; return; } // mid-drag: put it back
			const uint64_t envStamp = Environment::LastUndoStamp();
			if (envStamp && (g_undo.empty() || envStamp > g_undo.back().stamp)) {
				std::string error;
				g_message = Environment::UndoLastEdit(error) ? "Undid last scene edit" : error;
				++g_revision;
				return;
			}
			if (g_undo.empty()) { g_message = "Nothing to undo"; ++g_revision; return; }
			UndoStep step = std::move(g_undo.back());
			g_undo.pop_back();
			for (Placed& before : step.changed) {
				Placed* cur = Find(before.id);
				if (!cur) continue;
				Placed restored = before;
				restored.entity = cur->entity; restored.entityIndex = cur->entityIndex;
				restored.particle = cur->particle; restored.failed = cur->failed;
				*cur = restored;
				if (!Shown(*cur)) Despawn(*cur); else Respawn(*cur);
			}
			if (!step.changed.empty()) {
				SyncTriggeredPropsFlag();
				g_message = "Undid change";
				Save();
				++g_revision;
				return;
			}
			for (Placed& q : g_props)
				if (std::find(step.added.begin(), step.added.end(), q.id) != step.added.end()) Despawn(q);
			g_props.erase(std::remove_if(g_props.begin(), g_props.end(), [&](const Placed& q) {
				return std::find(step.added.begin(), step.added.end(), q.id) != step.added.end(); }), g_props.end());
			if (std::find(step.added.begin(), step.added.end(), g_selected) != step.added.end()) g_selected = 0;
			for (Placed& q : step.removed) {
				if (Find(q.id)) continue;
				Spawn(q);
				g_props.push_back(q);
			}
			SyncTriggeredPropsFlag();
			g_message = step.removed.empty() ? "Undid " + std::to_string(step.added.size()) + " placed"
				: "Put back " + std::to_string(step.removed.size()) + " removed";
			Save();
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "place")) { // place <model>: it follows the cursor (hover) until drop
			if (!*arg(3)) throw std::runtime_error("usage: props place <models/....vmdl>");
			CancelGrab();
			StopPlacing();
			g_ghost = Placed{};
			g_ghost.model = arg(3);
			AimPose(g_ghost.position, g_ghost.angles);
			g_ghostFloorYaw = g_ghost.angles.y;
			Spawn(g_ghost);
			if (!Live(g_ghost)) throw std::runtime_error("The engine refused " + g_ghost.model);
			g_placing = true;
			g_selected = 0;
			SyncBusy();
			EnterFreeCam();
			g_message.clear();
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "hover")) { // hover <u> <v>: the placed copy follows the surface there
			// On a floor it stands on it; on a wall it lies flat against it, front to the room; under
			// a ceiling it hangs from it (PropEditMath.h PoseOnSurface). The turn it had on the floor
			// comes back when it leaves a wall.
			Vec3 at, normal;
			if (!g_placing || !SurfaceUnder(float(atof(arg(3))), float(atof(arg(4))), at, &normal)) return;
			Vec3 mins{0, 0, 0}, maxs{0, 0, 0};
			Vec3 pose = at, angles = g_ghost.angles;
			if (Props::IsEffect(g_ghost.model) || !PropBounds(g_ghost, mins, maxs)) {
				// An effect plays from where it stands: no bounds to rest or turn by.
			} else {
				const auto placed = Props::PoseOnSurface(at, normal, mins, maxs, g_ghost.scale, g_ghostFloorYaw);
				pose = placed.position;
				angles = placed.angles;
			}
			const Vec3 d = pose - g_ghost.position, da = angles - g_ghost.angles;
			if (Environment::Dot(d, d) < 0.25f && Environment::Dot(da, da) < 0.01f) return;
			g_ghost.position = pose;
			g_ghost.angles = angles;
			g_ghostDirty = !LiveUpdate(g_ghost);
			return;
		}
		if (!_stricmp(sub, "drop")) { // the copy being placed becomes a saved prop, selected
			if (!g_placing) return;
			Placed p = g_ghost;
			g_ghost = Placed{};
			g_placing = false;
			p.id = g_nextId++;
			if (g_ghostDirty || !Alive(p)) Respawn(p);
			g_ghostDirty = false;
			p.solid = g_solidNew && !Props::IsEffect(p.model);
			g_props.push_back(p);
			PushAdded(p.id);
			g_selected = p.id;
			SyncBusy();
			Save();
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "cancel")) { Props_StopEditing(); ++g_revision; return; }
		if (!_stricmp(sub, "paste")) { // paste <id>: a copy of that prop (size, turn, group) to place with the cursor
			const Placed* from = Find(atoi(arg(3)));
			if (!from) throw std::runtime_error("Nothing to paste: the copied prop is gone");
			const Placed source = *from;
			CancelGrab();
			StopPlacing();
			StopPainting();
			g_ghost = Placed{};
			g_ghost.model = source.model;
			g_ghost.scale = source.scale;
			g_ghost.group = source.group;
			Vec3 aimAngles;
			AimPose(g_ghost.position, aimAngles);
			g_ghost.angles = source.angles;
			g_ghostFloorYaw = source.angles.y;
			Spawn(g_ghost);
			if (!Live(g_ghost)) throw std::runtime_error("The engine refused " + g_ghost.model);
			g_placing = true;
			g_selected = 0;
			SyncBusy();
			EnterFreeCam();
			g_message.clear();
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "paint")) { // paint start|models|add <model> ... | stop | set <key> <v> | hover|stroke|erase <u> <v> | release
			const std::string what = arg(3);
			if (what == "add") {
				// add <model> [model ...]: more models for the brush just started or switched. A console
				// line holds only a few model paths, so the overlay sends a long mix in several lines.
				if (!g_brush.active) throw std::runtime_error("Not painting");
				for (int i = 4; i < argc && g_brush.models.size() < Props::kPaintMaxModels; ++i) {
					const std::string m = arg(i);
					if (m.empty() || std::find(g_brush.models.begin(), g_brush.models.end(), m) != g_brush.models.end()) continue;
					g_brush.models.push_back(m);
					Props::PrecacheModel(m.c_str());
				}
				g_brush.group = "Painted " + (g_brush.models.size() == 1 ? Props::DisplayName(g_brush.models[0]) : std::string("mix"));
				g_brush.bag = Props::PaintBag{};
			} else if (what == "start" || what == "models") {
				// start <model> [model ...] begins painting; models <model> [model ...] swaps what an
				// active brush sprays without leaving paint mode (a new mix paints into its own group).
				std::vector<std::string> models;
				for (int i = 4; i < argc && models.size() < Props::kPaintMaxModels; ++i)
					if (*arg(i) && std::find(models.begin(), models.end(), arg(i)) == models.end()) models.push_back(arg(i));
				if (models.empty()) throw std::runtime_error("usage: props paint start|models|add <models/....vmdl> [more models]");
				if (what == "models" && !g_brush.active) throw std::runtime_error("Not painting");
				if (what == "start") {
					CancelGrab();
					StopPlacing();
					StopPainting();
					g_brush.seed = uint32_t(GetTickCount64()) | 1u;
				} else {
					EndBrushPress(); // what the old brush painted stays one undo step
				}
				g_brush.models = models;
				g_brush.group = "Painted " + (models.size() == 1 ? Props::DisplayName(models[0]) : std::string("mix"));
				g_brush.minsZ.clear();
				g_brush.stroke.clear();
				g_brush.bag = Props::PaintBag{};
				for (const std::string& m : models) Props::PrecacheModel(m.c_str()); // so strokes never hitch on a load
				g_brush.active = true;
				g_selected = 0;
				SyncBusy();
				EnterFreeCam();
				g_message.clear();
			} else if (what == "stop") {
				StopPainting();
			} else if (what == "set") {
				const std::string key = arg(4);
				const float v = float(atof(arg(5)));
				if (key == "radius") g_brush.radius = std::max(16.0f, std::min(1024.0f, v));
				else if (key == "spacing") g_brush.spacing = std::max(4.0f, std::min(512.0f, v));
				else if (key == "size") g_brush.size = std::max(0.1f, std::min(5.0f, v));
				else if (key == "jitter") g_brush.jitter = std::max(0.0f, std::min(0.9f, v));
				else if (key == "turn") g_brush.turn = std::max(0.0f, std::min(180.0f, v));
				else if (key == "density") g_brush.density = Props::PaintDensity(v / 100.0f); // percent, up to 400
				else if (key == "erase") g_brush.erasing = v != 0;
				else throw std::runtime_error("paint set radius|spacing|size|jitter|turn|density|erase <value>");
			} else if (what == "hover" || what == "stroke" || what == "erase") {
				Vec3 at;
				if (!g_brush.active || !SurfaceUnder(float(atof(arg(4))), float(atof(arg(5))), at)) return;
				g_brush.center = at;
				g_brush.hasCenter = true;
				if (what != "hover") {
					const ULONGLONG now = GetTickCount64();
					if (now - g_brush.lastStroke < kStrokeMs) { ++g_revision; return; }
					g_brush.lastStroke = now;
					if (what == "erase" || g_brush.erasing) PaintErase(); else PaintStroke();
				}
			} else if (what == "release") {
				EndBrushPress(); // this press is one undo step
				if (g_brush.dirty) { Save(); g_brush.dirty = false; }
			} else throw std::runtime_error("paint start|models|add|stop|set|hover|stroke|erase|release");
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "hoverat")) { // hoverat <u> <v>: what a click there would pick (the label)
			const int hover = PickAt(float(atof(arg(3))), float(atof(arg(4))));
			if (hover != g_hover) { g_hover = hover; ++g_revision; }
			return;
		}
		if (!_stricmp(sub, "pickgrab")) { // pickgrab <u> <v>: pick, and a CS2 asset is grabbed to drag along surfaces
			Environment::Matrix vp;
			Vec3 eye;
			if (!Environment::RenderedCamera(vp, eye)) return;
			const float u = float(atof(arg(3))), v = float(atof(arg(4)));
			const int picked = PickAt(u, v);
			g_selected = picked > 0 ? picked : 0;
			Environment::SelectInView(picked < 0 ? -picked : 0);
			Placed* q = picked > 0 ? Find(picked) : nullptr;
			Vec3 hit;
			if (q && Alive(*q) && !q->locked && SurfaceUnder(u, v, hit)) {
				CancelGrab();
				g_surfaceOffset = {q->position.x - hit.x, q->position.y - hit.y, 0};
				g_grab = Grab::Surface;
				g_before = *q;
				SyncBusy();
			}
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "pick")) { // pick <u> <v>: select the prop under that point, or none
			Environment::Matrix vp;
			Vec3 eye;
			if (!Environment::RenderedCamera(vp, eye)) return;
			const int picked = PickAt(float(atof(arg(3))), float(atof(arg(4))));
			g_selected = picked > 0 ? picked : 0;
			// A mesh or light: selected with its move arrows armed, no Edit position needed.
			Environment::SelectInView(picked < 0 ? -picked : 0);
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "grab")) { // grab <id> x|y|z|turn|tilt|roll <u> <v>: start dragging a handle
			Placed* q = Find(atoi(arg(3)));
			if (!q || !Alive(*q)) throw std::runtime_error("No such prop");
			if (q->locked) throw std::runtime_error("It is locked in the outliner");
			CancelGrab();
			Environment::Matrix vp;
			Vec3 eye, dir;
			const float u = float(atof(arg(5))), v = float(atof(arg(6)));
			if (!Environment::RenderedCamera(vp, eye)) return;
			const std::string handle = arg(4);
			const int ring = handle == "turn" ? 0 : handle == "tilt" ? 1 : handle == "roll" ? 2 : -1;
			if (handle == "surface") {
				Vec3 hit;
				if (!SurfaceUnder(u, v, hit)) return;
				g_surfaceOffset = {q->position.x - hit.x, q->position.y - hit.y, 0};
				g_grab = Grab::Surface;
			} else if (ring >= 0) {
				g_ring = Props::Ring(ring);
				g_ringAxis = Props::RingAxis(q->angles, g_ring);
				if (!Props::CursorRay(vp, eye, u, v, dir) || !Props::RingAngle(eye, dir, q->position, g_ringAxis, g_turnAnchor)) return;
				g_grab = Grab::Turn;
			} else {
				const int axis = handle == "x" ? 0 : handle == "y" ? 1 : handle == "z" ? 2 : -1;
				if (axis < 0) throw std::runtime_error("grab x|y|z|turn|tilt|roll|surface");
				if (!g_drag.Begin(q->id, axis, q->position, eye, vp, u, v)) return; // axis points at the camera
				g_grab = Grab::Axis;
			}
			g_before = *q;
			g_selected = q->id;
			SyncBusy();
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "drag")) { // drag <u> <v> [snap]: move the grabbed handle there
			Placed* q = Find(g_before.id);
			if (g_grab == Grab::None || !q) return;
			const float u = float(atof(arg(3))), v = float(atof(arg(4)));
			// Snap (Shift): an arrow keeps the prop resting on the floor under it (the up arrow drops
			// it onto the floor below); a ring turns in 15-degree steps.
			const bool snap = atoi(arg(5)) != 0;
			if (g_grab == Grab::Axis) {
				if (!g_drag.Move(u, v)) return;
				q->position = g_drag.current;
				if (snap) SnapToFloor(*q);
			} else if (g_grab == Grab::Surface) {
				// The surface under the cursor, keeping the grab offset on a floor so the prop does
				// not jump to the cursor; its turn is kept, and its bottom rests on what it is over.
				// On a wall or a ceiling it is posed the way placing poses it (PoseOnSurface).
				Vec3 hit, normal;
				if (!SurfaceUnder(u, v, hit, &normal)) return;
				Vec3 mins, maxs;
				const bool bounds = !Props::IsEffect(q->model) && PropBounds(*q, mins, maxs);
				const float nz = normal.z / std::max(1e-4f, std::sqrt(Environment::Dot(normal, normal)));
				if (nz >= 0.5f) {
					q->position = {hit.x + g_surfaceOffset.x, hit.y + g_surfaceOffset.y, hit.z};
					q->angles = g_before.angles;
					if (bounds) q->position.z = Props::RestingZ(hit.z, mins.z, q->scale);
				} else if (bounds) {
					const auto placed = Props::PoseOnSurface(hit, normal, mins, maxs, q->scale, g_before.angles.y);
					q->position = placed.position;
					q->angles = placed.angles;
				} else {
					q->position = hit;
				}
			} else {
				Environment::Matrix vp;
				Vec3 eye, dir;
				float angle = 0;
				if (!Environment::RenderedCamera(vp, eye) || !Props::CursorRay(vp, eye, u, v, dir) ||
				    !Props::RingAngle(eye, dir, q->position, g_ringAxis, angle)) return;
				q->angles = Props::TurnOnRing(g_before.angles, g_ring, Props::WrapDegrees(angle - g_turnAnchor));
				if (snap) {
					float& a = g_ring == Props::Ring::Tilt ? q->angles.x : g_ring == Props::Ring::Roll ? q->angles.z : q->angles.y;
					a = Props::SnapDegrees(a, 15.0f);
				}
			}
			g_grabDirty = !LiveUpdate(*q);
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "release")) { // end the drag and keep the result
			if (g_grab == Grab::None) return;
			if (Placed* q = Find(g_before.id)) {
				if (g_grabDirty) ApplyPose(*q);
				if (!SamePose(*q, g_before)) PushChanged(g_before);
				Save();
			}
			g_drag.Commit();
			g_grab = Grab::None;
			g_grabDirty = false;
			SyncBusy();
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "select")) { g_selected = atoi(arg(3)); ++g_revision; return; }
		if (!_stricmp(sub, "restore")) { // spawn the saved objects the crash-loop guard held back
			for (Placed& p : g_props) p.held = false;
			g_restoreHeld = false;
			g_message.clear();
			MvmDebugLog_LinefAlways("props.guard", "map=%s restore requested: %zu object(s)", g_map.c_str(), g_props.size());
			++g_revision; // the main-thread pass spawns them (and re-arms the marker first)
			return;
		}
		if (!_stricmp(sub, "clear")) {
			g_restoreHeld = false;
			g_message.clear();
			UndoStep step;
			step.removed = g_props;
			PushUndo(std::move(step));
			for (Placed& p : g_props) Despawn(p);
			g_props.clear(); g_selected = 0;
			SyncTriggeredPropsFlag();
			Save(); ++g_revision;
			return;
		}
		Placed* p = Find(atoi(arg(3)));
		if (!_stricmp(sub, "remove")) { // remove <id> [<id> ...]: one save for a whole selection or group
			// The panel sends a big group in several of these (a console line holds ~60 ids), and an
			// id may already be gone: remove what is still here instead of refusing the whole batch.
			std::vector<int> ids;
			for (int i = 3; i < argc; ++i) ids.push_back(atoi(arg(i)));
			UndoStep step;
			for (Placed& q : g_props)
				if (std::find(ids.begin(), ids.end(), q.id) != ids.end()) { step.removed.push_back(q); Despawn(q); }
			if (step.removed.empty()) throw std::runtime_error("No such prop");
			PushUndo(std::move(step));
			g_props.erase(std::remove_if(g_props.begin(), g_props.end(), [&](const Placed& q) {
				return std::find(ids.begin(), ids.end(), q.id) != ids.end(); }), g_props.end());
			if (std::find(ids.begin(), ids.end(), g_selected) != ids.end()) g_selected = 0;
			SyncTriggeredPropsFlag();
			Save(); ++g_revision;
			return;
		}
		if (!_stricmp(sub, "duplicate")) {
			if (!p) throw std::runtime_error("No such prop");
			Placed copy = *p;
			copy.id = g_nextId++;
			ClearLive(copy);
			copy.position.x += 48;
			Spawn(copy);
			g_props.push_back(copy);
			SyncTriggeredPropsFlag();
			PushAdded(copy.id);
			g_selected = copy.id;
			Save(); ++g_revision;
			return;
		}
		if (!_stricmp(sub, "fire")) { // fire <id>: play an effect set to play on an event, now
			if (!p) throw std::runtime_error("No such prop");
			if (!Triggered(*p)) throw std::runtime_error("It plays all the time already");
			Props_FireTrigger(("#" + std::to_string(p->id)).c_str());
			EventFx_PreviewWhilePaused(p->playLife > 0 ? p->playLife : 6.0);
			return;
		}
		if (!_stricmp(sub, "goto")) { // goto <id>: the camera to the object, looking at it
			if (!p) throw std::runtime_error("No such prop");
			const float at[3] = {p->position.x, p->position.y, p->position.z};
			Props_LookAt(at);
			return;
		}
		if (!_stricmp(sub, "floor")) { // rest the prop on the floor under it
			if (!p) throw std::runtime_error("No such prop");
			const Placed before = *p;
			if (!SnapToFloor(*p)) throw std::runtime_error("No floor under it (map collision not ready?)");
			PushChanged(before);
			ApplyPose(*p); Save();
			return;
		}
		if (!_stricmp(sub, "here")) { // move to the surface under the crosshair, keep its turn
			if (!p) throw std::runtime_error("No such prop");
			const Placed before = *p;
			Vec3 angles;
			AimPose(p->position, angles);
			PushChanged(before);
			ApplyPose(*p); Save();
			return;
		}
		if (!_stricmp(sub, "solidnew")) { // solidnew on|off: what a newly placed prop starts as
			g_solidNew = _stricmp(arg(3), "off") != 0;
			++g_revision;
			return;
		}
		if (!_stricmp(sub, "solidall")) { // solidall on|off: every placed model at once
			const bool on = _stricmp(arg(3), "off") != 0;
			for (Placed& q : g_props) q.solid = on;
			Save(); ++g_revision;
			return;
		}
		if (!_stricmp(sub, "set")) { // props set <id> <field> <value...>
			if (!p) throw std::runtime_error("No such prop");
			const std::string field = arg(4);
			PushChanged(*p, "set " + std::to_string(p->id) + " " + field);
			if (field == "group") { // set <id> group <name>|-  (outliner): no respawn needed
				const std::string name = !strcmp(arg(5), "-") ? "" : arg(5);
				if (name.size() > 40) throw std::runtime_error("Group names are at most 40 characters");
				p->group = name;
				Save(); ++g_revision;
				return;
			}
			if (field == "locked") { p->locked = atoi(arg(5)) != 0; Save(); ++g_revision; return; }
			if (field == "render") { p->render = atoi(arg(5)) != 0; Save(); ++g_revision; return; }
			if (field == "solid") { p->solid = atoi(arg(5)) != 0; Save(); ++g_revision; return; }
			// play <token>|- : always (-), on a demo event, or at playTick ("tick"); an effect only.
			if (field == "play" || field == "playtick" || field == "playlife") {
				if (!Props::IsEffect(p->model)) throw std::runtime_error("Only an effect can play on an event");
				if (field == "play") {
					static const char* const kPlays[] = {"kill", "headshot", "flashbang", "hegrenade", "smoke", "molotov", "bomb", "marker", "tick"};
					const std::string v = !strcmp(arg(5), "-") ? "" : arg(5);
					if (!v.empty() && std::none_of(std::begin(kPlays), std::end(kPlays), [&](const char* k) { return v == k; }))
						throw std::runtime_error("Unknown play mode " + v);
					p->play = v;
				} else if (field == "playtick") { // a tick, or "here": the playhead's
					int tick = atoi(arg(5));
					if (!_stricmp(arg(5), "here") && !g_MirvTime.GetCurrentDemoTick(tick)) throw std::runtime_error("No demo is playing");
					p->playTick = std::max(0, tick);
				}
				else p->playLife = std::max(0.0f, std::min(60.0f, float(atof(arg(5)))));
				if (field == "play") { if (Live(*p)) Despawn(*p); p->playing = false; p->failed = false; if (!Triggered(*p)) Spawn(*p); SyncTriggeredPropsFlag(); }
				Save(); ++g_revision;
				return;
			}
			const float v = float(atof(arg(5)));
			if (field == "x") p->position.x = v;
			else if (field == "y") p->position.y = v;
			else if (field == "z") p->position.z = v;
			else if (field == "pitch") p->angles.x = v;
			else if (field == "yaw") p->angles.y = v;
			else if (field == "roll") p->angles.z = v;
			else if (field == "scale") p->scale = std::max(0.05f, std::min(20.0f, v));
			else if (field == "visible") p->visible = v != 0;
			else if (field == "pose" && argc >= 11) { // pose x y z pitch yaw roll
				p->position = {float(atof(arg(5))), float(atof(arg(6))), float(atof(arg(7)))};
				p->angles = {float(atof(arg(8))), float(atof(arg(9))), float(atof(arg(10)))};
			} else throw std::runtime_error("Unknown field " + field);
			if (!Shown(*p)) { Despawn(*p); ++g_revision; } else Respawn(*p);
			MarkSaveDirty();
			return;
		}
		if (!_stricmp(sub, "status") || !*sub) {
			advancedfx::Message("%s props: spawner %s, map '%s', %zu placed, catalog %zu models\n", cmd,
				Props::ClientEntitySpawnAvailable() ? "available" : "UNAVAILABLE", g_map.c_str(), g_props.size(), g_catalog.size());
			if (!g_mapModels.empty())
				advancedfx::Message("%s props: %zu of them come with this workshop map\n", cmd, g_mapModels.size());
			for (const Placed& q : g_props)
				advancedfx::Message("  #%d %s (%.0f %.0f %.0f) yaw %.0f scale %.2f %s\n", q.id, q.model.c_str(),
					q.position.x, q.position.y, q.position.z, q.angles.y, q.scale, Alive(q) ? "live" : (q.visible ? "pending" : "hidden"));
			advancedfx::Message(
				"%s props search \"<words>\" [all|foliage|props|effects|map] [count]\n"
				"%s props add <models/....vmdl>        - place on the surface under the crosshair\n"
				"%s props place <model> | hover <u> <v> | drop | cancel - place with the cursor (free cam)\n"
				"%s props pick <u> <v> | grab <id> x|y|z|turn <u> <v> | drag <u> <v> [snap] | release - edit in the view\n"
				"%s props floor <id>                   - rest it on the floor under it\n"
				"%s props set <id> group <name>|- | render 0|1 | locked 0|1 - outliner\n"
				"%s props here|remove|duplicate|select <id>\n"
				"%s props set <id> x|y|z|pitch|yaw|roll|scale|visible <value>\n"
				"%s props clear                         - remove every prop on this map\n"
				"%s props restore                       - load saved props held back after a crash while placing\n",
				cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd);
			if (g_restoreHeld)
				advancedfx::Message("%s props: %zu saved prop(s) held back: the last spawn on this map never survived.\n",
					cmd, g_props.size());
			return;
		}
		throw std::runtime_error(std::string("Unknown props command ") + sub);
	} catch (const std::exception& e) {
		g_message = e.what();
		++g_revision;
		advancedfx::Warning("%s props: %s\n", cmd, e.what());
	}
}

void Props_AppendStateJson(std::ostringstream& out) {
	JsonBuilder j;
	j.BeginObject();
	j.IntField("revision", g_revision);
	j.StringField("map", g_map);
	j.StringField("message", g_message);
	j.BoolField("held", g_restoreHeld);
	j.IntField("selected", g_selected);
	j.Key("placed"); j.BeginArray();
	for (const Placed& p : g_props) {
		j.BeginObject();
		j.IntField("id", p.id);
		j.StringField("model", p.model);
		j.StringField("name", Props::DisplayName(p.model));
		j.StringField("folder", Props::Folder(p.model));
		j.StringField("source", Props::SourceMap(p.model));
		j.Key("pos"); j.BeginArray(); j.ValueDouble(p.position.x); j.ValueDouble(p.position.y); j.ValueDouble(p.position.z); j.EndArray();
		j.Key("ang"); j.BeginArray(); j.ValueDouble(p.angles.x); j.ValueDouble(p.angles.y); j.ValueDouble(p.angles.z); j.EndArray();
		j.DoubleField("scale", p.scale);
		j.BoolField("visible", p.visible);
		j.BoolField("live", Alive(p));
		j.StringField("group", p.group);
		j.BoolField("render", p.render);
		j.BoolField("locked", p.locked);
		j.BoolField("solid", p.solid);
		j.StringField("play", Props::IsEffect(p.model) ? p.play : "");
		j.IntField("playTick", p.playTick);
		j.DoubleField("playLife", p.playLife);
		j.BoolField("playing", p.playing);
		j.EndObject();
	}
	j.EndArray();
	j.StringField("mapLabel", Props::MapLabel(g_map));
	j.DoubleField("wind", g_windStrength);
	j.StringField("query", g_query);
	j.StringField("category", CategoryToken(g_category));
	j.IntField("limit", g_limit);
	j.StringField("preview", PropPreview_Model());
	j.BoolField("placing", g_placing);
	j.StringField("placingName", g_placing ? Props::DisplayName(g_ghost.model) : "");
	static const char* const kRingNames[] = {"turn", "tilt", "roll"};
	j.StringField("grab", g_grab == Grab::Axis ? "axis" : g_grab == Grab::Turn ? kRingNames[int(g_ring)]
		: g_grab == Grab::Surface ? "move" : "");
	AppendGizmo(j);
	AppendBrush(j);
	AppendMarkers(j);
	if (g_catalogLoaded) {
		const std::string key = g_query + '' + CategoryToken(g_category) + '' + std::to_string(g_limit) + '' + g_map;
		if (key != g_foundKey) {
			g_foundKey = key;
			g_found = Props::SearchIndexed(g_catalog, g_query, g_category, Props::MapToken(g_map), 0, g_limit);
		}
		const auto& found = g_found;
		j.IntField("total", found.total);
		j.Key("results"); j.BeginArray();
		for (int i : found.indices) {
			const auto& entry = g_catalog[i];
			j.BeginObject();
			j.StringField("model", entry.path);
			j.StringField("name", Props::DisplayName(entry.path));
			j.StringField("folder", Props::Folder(entry.path));
			// A workshop map's own models come from that map, whatever their folder.
			j.StringField("source", entry.fromMap ? Props::MapLabel(g_map) : Props::SourceMap(entry.path));
			j.EndObject();
		}
		j.EndArray();
	} else {
		j.IntField("total", -1);
	}
	j.EndObject();
	std::string json = j.Str();
	std::string extra;
	PropPreview_AppendJson(extra);
	json.insert(json.size() - 1, extra); // inside the closing brace
	out << ",\"props\":" << json;
}

void Props_CollectSolid(std::vector<SolidProp>& out) {
	out.clear();
	for (const Placed& p : g_props) {
		// An effect has no model and no hull; a hidden prop should not block anyone.
		if (!p.solid || !p.visible || p.model.empty() || Props::IsEffect(p.model)) continue;
		SolidProp s;
		s.id = p.id;
		s.model = p.model;
		s.pos[0] = p.position.x; s.pos[1] = p.position.y; s.pos[2] = p.position.z;
		s.ang[0] = p.angles.x; s.ang[1] = p.angles.y; s.ang[2] = p.angles.z;
		s.scale = p.scale;
		out.push_back(s);
	}
}

bool Props_AnySolid() {
	for (const Placed& p : g_props) if (p.solid) return true;
	return false;
}

bool Props_SolidNew() { return g_solidNew; }

} // namespace Filmmaker
