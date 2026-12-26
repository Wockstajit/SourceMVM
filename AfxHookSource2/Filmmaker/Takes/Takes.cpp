#define NOMINMAX
#include "Takes.h"

#include "ActorAnimations.h"
#include "TakesCompanionMath.h"
#include "TakesHud.h"
#include "TakesRouteMath.h"
#include "TakesMath.h"
#include "TakesServer.h"
#include "TakesSteerMath.h"

#include "../Debug/MvmDebugLog.h"
#include "../Environment/MapCollisionGrid.h"
#include "../Environment/SurfaceRayGridMath.h"
#include "../Movie/CameraBridge.h"
#include "../Panorama/PanoramaBridge.h"
#include "../Platform/AtomicFile.h"
#include "../Platform/JsonBuilder.h"
#include "../Props/ClientEntitySpawn.h"
#include "../Props/Props.h"
#include "../Config/FilmmakerSettingsStore.h"
#include "../Filmmaker.h"
#include "../SceneEditor/SceneEditor.h"
#include "../Ui/Host/NativeUiHost.h" // recording needs the game, not the menu
#include "../WorldReady.h"
#include "../../WrpConsole.h"
#include "../../hlaeFolder.h"
#include "../../../Shared/AfxConsole.h"
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/icvar.h" // sv_maxspeed, read before an animation overrides it

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

extern SOURCESDK::CS2::ISource2EngineToClient *g_pEngineToClient;


namespace Filmmaker::Takes {
namespace {

enum class Phase {
	Idle,       // nothing plays; bots, if any, stand still
	WaitBots,   // bot_add was sent; waiting for them to join
	WaitSpawn,  // bringing back whoever is dead; the match may also still be leaving warmup
	Running,    // the scene clock runs
	Finished,   // one pass played and looping is off; bots stand where their takes ended
};

const char *PhaseName(Phase p) {
	switch (p) {
	case Phase::Idle: return "idle";
	case Phase::WaitBots: return "adding bots";
	case Phase::WaitSpawn: return "spawning";
	case Phase::Running: return "playing";
	case Phase::Finished: return "finished";
	}
	return "?";
}

// Whether a bot is held to the recorded path, on top of replaying the input.
enum class FollowMode { Auto, On, Off };

struct Actor {
	int track = -1;
	uint32_t controllerHandle = 0xffffffffu;
	void *pawn = nullptr; // refreshed every frame; compared, never dereferenced from the hooks
	bool started = false;
	size_t nextInventory = 0;
	float lastPitch = 0, lastYaw = 0;
	std::vector<std::string> pendingGive;
	std::vector<uint32_t> heldWeapons; // every gun this bot has held this pass; what it dropped is cleared before the next one
	std::string spawnModel;            // what it wore when it joined, for when a chosen model is taken off again
	// How close the performance stays to the recording. Reset each pass; `takes status` prints them.
	float maxDrift = 0;
	float lastDrift = 0;
	int corrections = 0;
	int fed = 0;
	int deaths = 0;
	bool wasAlive = false;
	AimState aim;       // where its head is while it looks at someone (Track::lookAt)
	FollowState trail;  // the way its leader went (Track::follow)
	CompanionState companion; // how it stands near them, looks around and fights
	Errand errand;            // the way of its own it is on
	CmdScratch cmdScratch;
	std::vector<void *> weaponScratch;
};

struct RecordingState {
	bool active = false;
	bool armed = false; // starts with the scene, once the player and the bots are up
	Track track;
	std::vector<std::string> lastWeapons;
	std::vector<void *> lastWeaponPtrs;
	std::vector<void *> curWeaponPtrs;
	void *pawn = nullptr;
	int startTick = 0;
	std::vector<uint8_t> scratch;
};

struct State {
	std::recursive_mutex mutex;
	Scene scene;
	Phase phase = Phase::Idle;
	bool loop = false;
	FollowMode follow = FollowMode::Auto;
	bool showPaths = true;     // the walks are drawn in the world while the menu is open
	int companionSpread = int(kSpreadDefault); // units from the leader's way a bot may go on a way of its own
	bool companionDamage = false;// off: bots that come along hurt nobody, and only the player hurts them
	bool noSpread = false;     // weapon_accuracy_nospread
	int recoilRandom = 100;    // percent of each weapon's shipped recoil variance
	bool recoilApplied = false;
	bool settingsLoaded = false;
	bool settingsDirty = false;
	ULONGLONG settingsDirtyAt = 0;
	bool wasInWorld = false;
	uint64_t syncedPerformersRev = 0;
	size_t syncedPerformersActors = 0;
	int housekeepingTick = -1000000;
	bool setupDone = false;
	bool trace = false;         // every bot command to the debug log
	float driftLimit = 0.0f;   // units; off by default, a snap is visible and an unforced bot stays within 0.1 of its take
	int tailTicks = 64;        // the scene holds its last moment this long before looping
	std::vector<Actor> actors;
	RecordingState rec;
	int sceneStartTick = 0;
	int phaseStartTick = 0;
	int lastRespawnTick = -1000000;
	int lastJoinTick = -1000000;
	int passes = 0;
	int botsRequested = 0;
	std::string message;
	std::string demoName;
	bool demoRecording = false;
	bool demoStopAtEnd = false;
	bool demoPending = false;  // starts with the next pass
	bool walkInAnyDemo = false; // `takes anim legs all`: Alyx walking in demos that are not takes too
	std::wstring companionFor; // the demo whose animations were looked for
	bool thirdPerson = false;  // third-person preview mode for live animation performance
	bool thirdPersonByPlay = false; // `anim play` turned it on by itself, so `anim stop` turns it off
	std::string animGiven;     // the weapon Play-on-me last gave, so it is not given (and dropped) again
	std::string animWeapon = "auto"; // what Play-on-me equips: auto (what the clip was posed for), keep, or a weapon
	int appliedMaxSpeed = -1;  // last sv_maxspeed written (-1 = untouched; 0 = movement locked)
	float savedMaxSpeed = 320.0f; // sv_maxspeed as it was before the first override, put back when playback ends
	std::string lastMap;
	bool sceneSaved = false;  // the map has a saved scene file ("scene")
	bool sceneDirty = false;  // the takes changed since it was saved or loaded
	bool scrubPreviewActive = false;
	int scrubPreviewTick = 0;
	bool reopenSceneEditorOnRecFinish = false;
	std::string besideWhenLoaded; // a follower added before the map's collision was in: it still needs its spot
} g;

std::atomic<uint64_t> g_sceneRev{1};
std::atomic<bool> g_hasActors{false};
std::atomic<bool> g_recOrTraceActive{false};

void BumpSceneRev() {
	g_sceneRev.fetch_add(1, std::memory_order_release);
}

void SyncHookAtomics() {
	g_hasActors.store(!g.actors.empty(), std::memory_order_release);
	g_recOrTraceActive.store(g.rec.active || g.trace, std::memory_order_release);
}

std::filesystem::path SettingsFile() {
	return std::filesystem::path(GetHlaeRoamingAppDataFolderW()) / L"source_mvm" / L"takes" / L"settings.txt";
}

const char *FollowName(FollowMode m) { return m == FollowMode::On ? "on" : m == FollowMode::Off ? "off" : "auto"; }

void WriteSettingsNow() {
	g.settingsDirty = false;
	std::error_code ec;
	const std::filesystem::path file = SettingsFile();
	std::filesystem::create_directories(file.parent_path(), ec);
	std::ostringstream out;
	out << "loop " << (g.loop ? 1 : 0) << "\nfollow " << FollowName(g.follow)
	    << "\npaths " << (g.showPaths ? 1 : 0) << "\nnospread " << (g.noSpread ? 1 : 0) << "\nrecoilrandom " << g.recoilRandom
	    << "\nbotdamage " << (g.companionDamage ? 1 : 0) << "\nbotspread " << g.companionSpread << "\n";
	WriteFileAtomic(file.wstring(), out.str());
}

void SaveSettings() {
	g.settingsDirty = true;
	g.settingsDirtyAt = GetTickCount64();
}

void FlushSettingsIfDue(bool force) {
	if (!g.settingsDirty) return;
	if (!force && (GetTickCount64() - g.settingsDirtyAt) < 350) return;
	WriteSettingsNow();
}

void LoadSettings() {
	if (g.settingsLoaded) return;
	g.settingsLoaded = true;
	std::ifstream in(SettingsFile());
	std::string key, value;
	while (in >> key >> value) {
		if (key == "loop") g.loop = value != "0";
		else if (key == "follow") g.follow = value == "on" ? FollowMode::On : value == "off" ? FollowMode::Off : FollowMode::Auto;
		else if (key == "paths") g.showPaths = value != "0";
		else if (key == "botdamage") g.companionDamage = value != "0";
		else if (key == "botspread") g.companionSpread = std::clamp(atoi(value.c_str()), 0, int(kSpreadMax));
		else if (key == "nospread") g.noSpread = value != "0";
		else if (key == "recoilrandom") g.recoilRandom = (std::max)(0, (std::min)(100, atoi(value.c_str())));
	}
}

void Exec(const char *cmd) {
	if (g_pEngineToClient) g_pEngineToClient->ExecuteClientCmd(0, cmd, true);
}

void Execf(const char *fmt, ...) {
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	Exec(buf);
}

// sv_maxspeed as the server has it now, so an animation that overrides it can put it back.
float ReadMaxSpeedCvar() {
	using namespace SOURCESDK::CS2;
	if (!g_pCVar) return 320.0f;
	ConVarHandle h = g_pCVar->FindConVar("sv_maxspeed", false);
	if (!h.IsValid()) return 320.0f;
	const Cvar_s *cv = g_pCVar->GetCvar(h.Get());
	if (!cv || cv->m_eVarType != EConVarType_Float32) return 320.0f;
	return cv->m_Value.m_flValue;
}

void ApplyMaxSpeed(int wantMax) {
	if (g.appliedMaxSpeed < 0) g.savedMaxSpeed = ReadMaxSpeedCvar();
	Execf("sv_maxspeed %d", wantMax);
	g.appliedMaxSpeed = wantMax;
}

void RestoreMaxSpeed() {
	if (g.appliedMaxSpeed < 0) return;
	Execf("sv_maxspeed %g", g.savedMaxSpeed);
	g.appliedMaxSpeed = -1;
}

// Which inventory slot (slotN) holds a weapon, so the one just given is the one drawn.
int SlotForWeapon(const char *weapon) {
	static const char *const kPistols[] = {"weapon_deagle", "weapon_revolver", "weapon_glock", "weapon_usp_silencer", "weapon_hkp2000",
	                                       "weapon_p250", "weapon_fiveseven", "weapon_tec9", "weapon_cz75a", "weapon_elite"};
	static const char *const kGrenades[] = {"weapon_hegrenade", "weapon_flashbang", "weapon_smokegrenade", "weapon_molotov",
	                                        "weapon_incgrenade", "weapon_decoy"};
	for (const char *p : kPistols) if (0 == _stricmp(weapon, p)) return 2;
	for (const char *gr : kGrenades) if (0 == _stricmp(weapon, gr)) return 4;
	if (0 == _strnicmp(weapon, "weapon_knife", 12) || 0 == _stricmp(weapon, "weapon_bayonet")) return 3;
	return 1;
}

bool PlayingDemo() {
	if (g_pEngineToClient) {
		if (auto *demo = g_pEngineToClient->GetDemoFile()) return demo->IsPlayingDemo() || demo->IsDemoPaused();
	}
	return false;
}

// The map a match is on. The main menu is a real level with a local server of its own, called <empty>.
std::string CurrentMap() {
	const char *name = g_pEngineToClient ? g_pEngineToClient->GetLevelNameShort() : nullptr;
	if (!name || 0 == strcmp(name, "<empty>")) return "";
	return name;
}

void Say(const char *fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	g.message = buf;
	advancedfx::Message("takes: %s\n", buf);
	MvmDebugLog_Linef("takes", "%s", buf);
}

// The rules a recorded scene needs: rounds that never end by themselves, nobody kicked, money for
// whatever the player buys, and damage from everyone so any bot can be the one who dies. Warmup ending
// is the only restart this feature ever causes, and only when the match is still in warmup: a warmup
// brings the dead back by itself, which would undo every kill.
void ApplySetup() {
	if (g.setupDone) return;
	g.setupDone = true;
	static const char *const kSetup[] = {
		"mirv_cvar_unlock_sv_cheats",
		"sv_cheats 1",
		"mp_warmup_end",
		"mp_ignore_round_win_conditions 1",
		"mp_roundtime 60",
		"mp_roundtime_defuse 60",
		"mp_roundtime_hostage 60",
		"mp_freezetime 0",
		"mp_team_intro_time 0",
		"mp_round_restart_delay 0",
		"mp_join_grace_time 30", // its maximum; Server::Respawn relies on it
		"mp_maxrounds 999", // 0 counts every round as the half: the restart that ends warmup would swap the teams
		"mp_timelimit 0",
		"mp_halftime 0",
		"mp_match_can_clinch 0",
		"mp_autokick 0",
		"mp_tkpunish 0",
		"mp_autoteambalance 0",
		"mp_limitteams 0",
		"mp_friendlyfire 1",
		"mp_solid_teammates 0", // a performing bot must not be stopped by the player or another take
		"mp_give_player_c4 0",
		"mp_buy_anywhere 1",
		"mp_buytime 99999",
		"mp_startmoney 65535",
		"mp_maxmoney 65535",
		"mp_afterroundmoney 65535",
		"ammo_grenade_limit_total 6",
		"sv_hibernate_when_empty 0",
		"bot_quota_mode normal",
		"bot_quota 0",
		"bot_join_after_player 0",
		"bot_auto_vacate 0",
		// What a recorded demo needs: nothing held back, and every tick written.
		"tv_delay 0",
		"tv_delaymapchange 0",
		"tv_snapshotrate 64",
		"tv_autorecord 0",
		"tv_advertise_watchable 0",
	};
	for (const char *cmd : kSetup) Exec(cmd);
	Execf("weapon_accuracy_nospread %d", g.noSpread ? 1 : 0);
}

Actor *ActorByPawn(void *pawn) {
	for (Actor &a : g.actors)
		if (a.pawn == pawn) return &a;
	return nullptr;
}

// -- Recording ----------------------------------------------------------------------------------------

void WeaponClasses(void *pawn, std::vector<std::string> &out) {
	std::vector<void *> weapons;
	Server::ListWeapons(pawn, weapons);
	out.clear();
	for (void *w : weapons) out.emplace_back(Server::ClassNameOf(w));
	std::sort(out.begin(), out.end());
}

void BeginRecordingNow(void *hostPawn) {
	RecordingState &r = g.rec;
	r.armed = false;
	r.active = true;
	r.pawn = hostPawn;
	r.startTick = Server::TickCount();
	r.track.team = uint8_t(Server::Team(hostPawn));
	r.track.health = Server::Health(hostPawn);
	r.track.armor = Server::Armor(hostPawn);
	r.track.helmet = Server::HasHelmet(hostPawn) ? 1 : 0;
	r.track.ticks.reserve(64 * 30);
	r.track.cmds.reserve(64 * 30 * 128);
	Server::ListWeapons(hostPawn, r.lastWeaponPtrs);
	WeaponClasses(hostPawn, r.lastWeapons);
	r.track.startWeapons.clear();
	for (const std::string &w : r.lastWeapons) r.track.startWeapons.push_back(InternName(r.track.names, w));
	SyncHookAtomics();
	Say("recording %s", r.track.name.c_str());
}

// The server just ran one of the player's commands.
void RecordCommand(void *pawn, void *cmd) {
	RecordingState &r = g.rec;
	if (!Server::SerializeCmd(cmd, r.scratch)) return;
	Track &t = r.track;
	TickSample s;
	Server::Pose(pawn, s.pos, s.vel);
	const CmdSummary summary = SummarizeCmd(r.scratch.data(), r.scratch.size());
	s.pitch = summary.pitch;
	s.yaw = summary.yaw;
	s.flags = kTickAlive;
	if (void *active = Server::ActiveWeapon(pawn)) s.activeWeapon = InternName(t.names, Server::ClassNameOf(active));
	s.cmdOffset = uint32_t(t.cmds.size());
	s.cmdSize = uint32_t(r.scratch.size());
	t.cmds.insert(t.cmds.end(), r.scratch.begin(), r.scratch.end());
	const uint32_t tick = uint32_t(t.ticks.size());
	if (tick > 0 && MovedWithoutInput(t.ticks.back().pos, t.ticks.back().vel, s.pos, s.vel, g.scene.tickRate)) s.flags |= kTickJumped;
	t.ticks.push_back(s);
	// What the player picked up, bought, threw or dropped since the last command.
	// Fast check on raw weapon entity pointers skips string allocation/sorting on 99%+ of ticks.
	Server::ListWeapons(pawn, r.curWeaponPtrs);
	if (r.curWeaponPtrs != r.lastWeaponPtrs) {
		r.lastWeaponPtrs = r.curWeaponPtrs;
		std::vector<std::string> now;
		now.reserve(r.curWeaponPtrs.size());
		for (void *w : r.curWeaponPtrs) now.emplace_back(Server::ClassNameOf(w));
		std::sort(now.begin(), now.end());
		if (now != r.lastWeapons) {
			for (const std::string &w : now) {
				const auto was = std::count(r.lastWeapons.begin(), r.lastWeapons.end(), w);
				const auto is = std::count(now.begin(), now.end(), w);
				for (auto i = was; i < is; ++i) t.inventory.push_back({tick, InternName(t.names, w), 1});
			}
			for (const std::string &w : r.lastWeapons) {
				const auto was = std::count(r.lastWeapons.begin(), r.lastWeapons.end(), w);
				const auto is = std::count(now.begin(), now.end(), w);
				if (was > is && (&w == &r.lastWeapons.front() || *(&w - 1) != w))
					for (auto i = is; i < was; ++i) t.inventory.push_back({tick, InternName(t.names, w), 0});
			}
			r.lastWeapons = std::move(now);
		}
	}
}

// -- Saving --------------------------------------------------------------------------------------------

std::filesystem::path SceneFolder(const std::string &map) {
	return std::filesystem::path(GetHlaeRoamingAppDataFolderW()) / L"source_mvm" / L"takes" /
	       std::filesystem::u8path(SafeFileName(map));
}

bool SaveScene(const std::string &name) {
	const std::string map = g.scene.map.empty() ? CurrentMap() : g.scene.map;
	std::error_code ec;
	const std::filesystem::path folder = SceneFolder(map);
	std::filesystem::create_directories(folder, ec);
	const std::filesystem::path file = folder / std::filesystem::u8path(SafeFileName(name) + ".mvmtakes");
	const std::vector<uint8_t> bytes = SerializeScene(g.scene);
	const std::string payload(reinterpret_cast<const char *>(bytes.data()), bytes.size());
	return WriteFileAtomic(file.wstring(), payload) == ERROR_SUCCESS;
}

bool LoadScene(const std::string &name, Scene &scene) {
	const std::filesystem::path file = SceneFolder(CurrentMap()) / std::filesystem::u8path(SafeFileName(name) + ".mvmtakes");
	std::ifstream in(file, std::ios::binary);
	if (!in) return false;
	const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	return ParseScene(bytes.data(), bytes.size(), scene);
}

void Autosave() {
	BumpSceneRev();
	g.sceneDirty = true;
	if (!g.scene.tracks.empty() || !g.scene.objects.empty()) {
		SaveScene("_last");
		return;
	}
	// An emptied scene: the autosave goes too, or the next map load brings back what was just deleted.
	// Only once this map's autosave was read (EnsureSceneForMap); before that an empty scene means
	// "not loaded yet", and the file is the user's work.
	const std::string map = CurrentMap();
	if (map.empty() || map != g.lastMap) return;
	std::error_code ec;
	std::filesystem::remove(SceneFolder(map) / std::filesystem::u8path(SafeFileName("_last") + ".mvmtakes"), ec);
}

// -- Placed objects ------------------------------------------------------------------------------------

// Everything this feature puts in the world through ent_create.
struct WorldSpawn {
	std::string key;   // stable: the scene object's name, or solid_<prop id>
	std::string model;
	float pos[3] = {0, 0, 0};
	float ang[3] = {0, 0, 0};
	float scale = 1.0f;
	bool solid = true;
	bool invisible = false; // a collider under a client-side prop, which is what gets drawn
	std::string Signature() const {
		char text[160];
		snprintf(text, sizeof(text), "%.2f %.2f %.2f %.2f %.2f %.2f %.3f %d %d", pos[0], pos[1], pos[2], ang[0], ang[1], ang[2], scale, solid ? 1 : 0, invisible ? 1 : 0);
		return model + " " + text;
	}
};

WorldSpawn FromObject(const SceneObject &o) {
	WorldSpawn w;
	w.key = o.name;
	w.model = o.model;
	std::memcpy(w.pos, o.pos, sizeof(w.pos));
	std::memcpy(w.ang, o.ang, sizeof(w.ang));
	w.scale = o.scale;
	w.solid = o.solid;
	return w;
}

// What each thing is called in the world right now. ent_remove finds its target when the deferred
// kill runs, so a new copy under the old name would die with the old one: every copy gets its own.
struct LiveWorldSpawn {
	std::string liveName;
	std::string signature;
	uint32_t entityHandle = 0xffffffffu;
};
std::map<std::string, LiveWorldSpawn> g_live;
int g_spawnGeneration = 0;
// A model's first spawn can land before its load does, and the entity silently never appears. So
// every spawn is checked a moment later and sent again if it is not there.
struct SpawnCheck {
	WorldSpawn spawn;
	int checkAtTick = 0;
	int tries = 0;
};
std::vector<SpawnCheck> g_spawnChecks;
constexpr int kSpawnCheckTicks = 24;
constexpr int kSpawnMaxTries = 8;

void RemoveLive(const std::string &key) {
	const auto it = g_live.find(key);
	if (it == g_live.end()) return;
	Execf("ent_remove %s", it->second.liveName.c_str());
	g_live.erase(it);
	g_spawnChecks.erase(std::remove_if(g_spawnChecks.begin(), g_spawnChecks.end(), [&](const SpawnCheck &c) { return c.spawn.key == key; }),
	                    g_spawnChecks.end());
}

void SendSpawn(const WorldSpawn &w) {
	// Resident first: the client draws the ERROR model for anything the level did not load, and the
	// server has no physics hull for it. Both modules share this one resource system.
	Props::PrecacheModel(w.model.c_str());
	const auto old = g_live.find(w.key);
	if (old != g_live.end()) Execf("ent_remove %s", old->second.liveName.c_str());
	const std::string live = "mvm_" + w.key + "_" + std::to_string(++g_spawnGeneration);
	g_live[w.key] = {live, w.Signature(), 0xffffffffu};
	// ent_create takes its keyvalues the way a map would give them, so there is no spawner to find.
	// Solid 6 is SOLID_VPHYSICS: the model's own physics hull. Render mode is an enum taken by name.
	Execf("ent_create prop_dynamic { \"targetname\" \"%s\" \"model\" \"%s\" \"solid\" \"%d\" "
	      "\"origin\" \"%.3f %.3f %.3f\" \"angles\" \"%.3f %.3f %.3f\" \"modelscale\" \"%.3f\" \"rendermode\" \"%s\" }",
	      live.c_str(), w.model.c_str(), w.solid ? 6 : 0, w.pos[0], w.pos[1], w.pos[2], w.ang[0], w.ang[1], w.ang[2], w.scale, w.invisible ? "kRenderNone" : "kRenderNormal");
}

void ArmSpawnCheck(const WorldSpawn &w, int tries) {
	g_spawnChecks.erase(std::remove_if(g_spawnChecks.begin(), g_spawnChecks.end(), [&](const SpawnCheck &c) { return c.spawn.key == w.key; }),
	                    g_spawnChecks.end());
	g_spawnChecks.push_back({w, Server::TickCount() + kSpawnCheckTicks, tries});
}

void SpawnWorld(const WorldSpawn &w) {
	SendSpawn(w);
	ArmSpawnCheck(w, 0);
}

void PumpSpawnChecks() {
	if (g_spawnChecks.empty()) return;
	const int tick = Server::TickCount();
	for (size_t i = 0; i < g_spawnChecks.size();) {
		const SpawnCheck check = g_spawnChecks[i];
		if (tick < check.checkAtTick && tick >= check.checkAtTick - kSpawnCheckTicks * 2) {
			++i;
			continue;
		}
		g_spawnChecks.erase(g_spawnChecks.begin() + i);
		const auto live = g_live.find(check.spawn.key);
		if (live == g_live.end()) continue;
		if (live->second.entityHandle != 0xffffffffu && Server::EntityFromHandle(live->second.entityHandle)) continue;
		if (void *found = Server::FindByTargetName(live->second.liveName.c_str())) {
			live->second.entityHandle = Server::HandleOf(found);
			continue;
		}
		if (check.tries + 1 >= kSpawnMaxTries) {
			Say("could not place %s: it did not load", check.spawn.model.c_str());
			continue;
		}
		MvmDebugLog_Linef("takes.object", "%s missing after try %d, spawning again", check.spawn.key.c_str(), check.tries + 1);
		SendSpawn(check.spawn);
		ArmSpawnCheck(check.spawn, check.tries + 1);
	}
}

// Anything of ours a round restart took away comes back, from warmup ending or one the player sent.
// Verifies the cached handle in O(1) first; only falls back to a full entity scan on a miss.
void RestoreMissingWorld() {
	if (g_live.empty()) return;
	for (auto &entry : g_live) {
		bool pending = false;
		for (const SpawnCheck &c : g_spawnChecks) pending = pending || c.spawn.key == entry.first;
		if (pending) continue;
		if (entry.second.entityHandle != 0xffffffffu && Server::EntityFromHandle(entry.second.entityHandle)) continue;
		if (void *found = Server::FindByTargetName(entry.second.liveName.c_str())) {
			entry.second.entityHandle = Server::HandleOf(found);
			continue;
		}
		entry.second.entityHandle = 0xffffffffu;
		for (const SceneObject &o : g.scene.objects) {
			if (o.name == entry.first) {
				SpawnWorld(FromObject(o));
				return; // g_live changed under the loop
			}
		}
		// A solid prop's collider: dropping the record makes SyncSolidProps send it again.
		const std::string key = entry.first;
		g_live.erase(key);
		return;
	}
}

// The scene's objects that are not in the world yet, such as after loading a saved scene.
void SpawnMissingObjects() {
	for (const SceneObject &o : g.scene.objects)
		if (!g_live.count(o.name)) SpawnWorld(FromObject(o));
}

// Keeps one invisible collider under each solid placed prop, following its pose.
void SyncSolidProps() {
	std::vector<SolidProp> want;
	Props_CollectSolid(want);
	if (!want.empty()) {
		// ent_create is a cheat command; a solid prop can be switched on before any take exists.
		ApplySetup();
	}
	std::vector<std::string> keys;
	for (const SolidProp &prop : want) {
		WorldSpawn w;
		w.key = "solid_" + std::to_string(prop.id);
		w.model = prop.model;
		std::memcpy(w.pos, prop.pos, sizeof(w.pos));
		std::memcpy(w.ang, prop.ang, sizeof(w.ang));
		w.scale = prop.scale;
		w.invisible = true;
		keys.push_back(w.key);
		const auto live = g_live.find(w.key);
		if (live == g_live.end() || live->second.signature != w.Signature()) SpawnWorld(w);
	}
	std::vector<std::string> gone;
	for (const auto &entry : g_live) {
		if (entry.first.rfind("solid_", 0) == 0 && std::find(keys.begin(), keys.end(), entry.first) == keys.end()) gone.push_back(entry.first);
	}
	for (const std::string &key : gone) RemoveLive(key);
}

// Gun randomness: scaled on every weapon the player and the bots hold. The weapon data blocks are
// shared per class, so this only costs a walk over a few weapons now and then.
void ApplyRecoilRandomness() {
	if (g.recoilRandom != 100) g.recoilApplied = true;
	// Once anything was scaled this keeps running at 100% too: each class goes back as it is next held.
	if (!g.recoilApplied) return;
	const float scale = g.recoilRandom / 100.0f;
	auto apply = [&](void *pawn) {
		std::vector<void *> weapons;
		if (pawn) Server::ListWeapons(pawn, weapons);
		for (void *w : weapons) Server::SetRecoilRandomness(w, scale);
	};
	void *host = Server::HostController();
	apply(host ? Server::PawnOf(host) : nullptr);
	for (const Actor &a : g.actors) apply(a.pawn);
}

// -- Playing -------------------------------------------------------------------------------------------

void *ActorPawn(const Actor &a) {
	void *controller = Server::EntityFromHandle(a.controllerHandle);
	return controller ? Server::PawnOf(controller) : nullptr;
}

// Pairs each enabled take with a bot on its team. Returns how many takes still have none.
int AssignBots() {
	// Actors for takes that went away are dropped; their bots go back to the free pool.
	g.actors.erase(std::remove_if(g.actors.begin(), g.actors.end(), [](const Actor &a) {
		return a.track < 0 || a.track >= int(g.scene.tracks.size()) || !g.scene.tracks[a.track].enabled ||
		       !Server::EntityFromHandle(a.controllerHandle);
	}), g.actors.end());
	int missing = 0;
	const int maxClients = Server::MaxClients();
	for (int ti = 0; ti < int(g.scene.tracks.size()); ++ti) {
		const Track &t = g.scene.tracks[ti];
		if (!t.enabled) continue;
		bool assigned = false;
		for (const Actor &a : g.actors) assigned = assigned || a.track == ti;
		if (assigned) continue;
		void *found = nullptr;
		for (int slot = 0; slot < maxClients && !found; ++slot) {
			void *c = Server::ControllerBySlot(slot);
			if (!c || !Server::ControllerIsBot(c) || Server::Team(c) != t.team) continue;
			const uint32_t handle = Server::HandleOf(c);
			bool taken = false;
			for (const Actor &a : g.actors) taken = taken || a.controllerHandle == handle;
			if (!taken) found = c;
		}
		if (!found) {
			++missing;
			continue;
		}
		Actor a;
		a.track = ti;
		a.controllerHandle = Server::HandleOf(found);
		a.pawn = Server::PawnOf(found); // from here on the AI skips it
		g.actors.push_back(a);
		Server::SetPlayerName(found, t.name.c_str());
		MvmDebugLog_Linef("takes.assign", "track=%d name=%s controller=%p", ti, t.name.c_str(), found);
	}
	SyncHookAtomics();
	return missing;
}

int CountTeamBots(int team) {
	int n = 0;
	const int maxClients = Server::MaxClients();
	for (int slot = 0; slot < maxClients; ++slot) {
		void *c = Server::ControllerBySlot(slot);
		if (c && Server::ControllerIsBot(c) && Server::Team(c) == team) ++n;
	}
	return n;
}

// Bots asked for and maybe still on their way: how many the team had been asked up to, and when.
int g_botsAskedTick = -1;
int g_botsAskedT = 0, g_botsAskedCt = 0;

void RequestMissingBots() {
	int wantT = 0, wantCt = 0;
	for (const Track &t : g.scene.tracks) {
		if (!t.enabled) continue;
		(t.team == 2 ? wantT : wantCt)++;
	}
	int haveT = CountTeamBots(2), haveCt = CountTeamBots(3);
	// A bot_add only runs with the next command batch. Placing an actor asks twice in one frame and
	// dragging the playhead asks every frame, and each of those added the same bot again.
	const int tick = Server::TickCount();
	if (g_botsAskedTick >= 0 && tick >= g_botsAskedTick && tick - g_botsAskedTick < 64) {
		haveT = (std::max)(haveT, g_botsAskedT);
		haveCt = (std::max)(haveCt, g_botsAskedCt);
		if (haveT >= wantT && haveCt >= wantCt) return;
	}
	g_botsAskedTick = tick;
	g_botsAskedT = (std::max)(haveT, wantT);
	g_botsAskedCt = (std::max)(haveCt, wantCt);
	// bot_add raises the quota by itself, so it starts from what is here now.
	Execf("bot_quota %d", haveT + haveCt);
	for (int i = haveT; i < wantT; ++i) Exec("bot_add_t");
	for (int i = haveCt; i < wantCt; ++i) Exec("bot_add_ct");
}

// Only performers stay: an AI bot left over from the match would run through the shot.
void KickExtraBots() {
	g_botsAskedTick = -1; // whoever was asked for is here by now, or about to be kicked
	const int maxClients = Server::MaxClients();
	for (int slot = 0; slot < maxClients; ++slot) {
		void *c = Server::ControllerBySlot(slot);
		if (!c || !Server::ControllerIsBot(c) || Server::Team(c) < 2) continue; // SourceTV sits on no team
		const uint32_t handle = Server::HandleOf(c);
		bool performing = false;
		for (const Actor &a : g.actors) performing = performing || a.controllerHandle == handle;
		// Never bot_kick, even with a name: it kicks SourceTV along with the bot, and no demo can be
		// recorded after that. A client's slot is its user id.
		if (!performing) Execf("kickid %d", slot);
	}
	// Now exactly the performers: the quota neither adds to them nor picks one of them to kick.
	Execf("bot_quota %d", int(g.actors.size()));
}

std::shared_ptr<const RouteMesh> RouteMeshNow();

// A free spot a step or two from `pos`, behind first, with nobody in `taken` standing there. False when no side is
// free, or nothing is known of the map yet.
bool SpotBeside(const float pos[3], float yaw, float out[3], const std::vector<RoutePoint> &taken = {}) {
	const float turns[] = {180.f, 140.f, -140.f, 90.f, -90.f, 0.f};
	for (float away : {64.f, 120.f}) {
		for (float turn : turns) {
			const float rad = (yaw + turn) * 0.017453292519943295f;
			const Environment::Vec3 dir{std::cos(rad), std::sin(rad), 0.f};
			Environment::SurfaceHit hit;
			bool blocked = false; // as wide as a player, from the shins to the head
			for (float side : {-18.f, 0.f, 18.f})
				for (float up : {22.f, 62.f})
					blocked = blocked || Environment::MapCollisionRaycast({pos[0] - dir.y * side, pos[1] + dir.x * side, pos[2] + up}, dir, away + 26.f, hit);
			if (blocked) continue;
			if (!Environment::MapCollisionRaycast({pos[0] + dir.x * away, pos[1] + dir.y * away, pos[2] + 36.f}, {0.f, 0.f, -1.f}, 80.f, hit)) continue;
			const RoutePoint at{hit.position.x, hit.position.y, hit.position.z + 2.f};
			// Railings and invisible walls are not in the map's collision; the walkable floor leaves them out.
			if (const auto mesh = RouteMeshNow(); mesh && !mesh->Empty() && mesh->Find(at.x, at.y, at.z, 40.f) < 0) continue;
			if (std::any_of(taken.begin(), taken.end(), [&](const RoutePoint &p) { return RouteDistance(p, at) < 48.f; })) continue;
			out[0] = at.x;
			out[1] = at.y;
			out[2] = at.z;
			return true;
		}
	}
	return false;
}

// Gives what is not already held. DestroyWeapons leaves a knife, and a pawn cannot carry two: the
// spare would be dropped at its feet.
void GiveMissing(void *pawn, const std::vector<std::string> &weapons, const std::string &active) {
	for (const std::string &w : weapons) {
		if (Server::FindWeapon(pawn, w.c_str())) continue;
		void *item = Server::Give(pawn, w.c_str(), w == active);
		MvmDebugLog_Linef("takes.equip", "pawn=%p weapon=%s item=%p", pawn, w.c_str(), item);
	}
}

// What the take held on its first tick, with this bot's swaps.
void EquipForStart(const Track &t, void *pawn) {
	Server::DestroyWeapons(pawn);
	std::string active;
	if (!t.ticks.empty() && t.ticks[0].activeWeapon < t.names.size()) active = SwappedWeapon(t, t.names[t.ticks[0].activeWeapon]);
	std::vector<std::string> weapons;
	for (uint16_t n : t.startWeapons)
		if (n < t.names.size()) weapons.push_back(SwappedWeapon(t, t.names[n]));
	GiveMissing(pawn, weapons, active);
	if (t.armor > 0) Server::Give(pawn, t.helmet ? "item_assaultsuit" : "item_kevlar", false);
	Server::SetArmor(pawn, t.armor);
}

// Makes this bot look like a person to Customize in a demo: an id on the player, and on each gun.
void StampIdentity(const Track &t, const Actor &a, void *pawn) {
	const uint64_t id = PerformerSteamId(t.name);
	if (void *controller = Server::EntityFromHandle(a.controllerHandle)) Server::SetSteamId(controller, id);
	std::vector<void *> weapons;
	Server::ListWeapons(pawn, weapons);
	for (void *w : weapons) Server::SetOriginalOwner(w, id);
}

void ApplyAgentModel(const Track &t, const Actor &a, void *pawn) {
	const std::string &model = t.agentModel.empty() ? a.spawnModel : t.agentModel;
	if (model.empty() || model == Server::ModelOf(pawn)) return;
	Props::PrecacheModel(model.c_str());
	Server::SetModel(pawn, model.c_str());
}

void StartActor(Actor &a) {
	const Track &t = g.scene.tracks[a.track];
	void *pawn = ActorPawn(a);
	a.pawn = pawn;
	if (!pawn || t.ticks.empty()) return;
	// The game refused to bring it back. Handing a corpse weapons and a position would help nothing.
	if (!Server::Alive(pawn)) {
		Say("%s could not come back, so it sits this one out", t.name.c_str());
		return;
	}
	// Again each pass: a bot that was still joining when it was assigned took its profile's name back.
	if (void *controller = Server::EntityFromHandle(a.controllerHandle)) Server::SetPlayerName(controller, t.name.c_str());
	if (a.spawnModel.empty()) a.spawnModel = Server::ModelOf(pawn);
	const TickSample &first = t.ticks[0];
	float startPos[3], startVel[3], startYaw = first.yaw;
	TransformTrackTick(t, 0, startPos, startVel, startYaw);
	const float angles[3] = {first.pitch, startYaw, 0};
	// At the speed the take starts at. From a standstill, a take started on the move stays a whole
	// acceleration behind the recording for its entire length: about 47 units at a run.
	Server::Teleport(pawn, startPos, angles, startVel);
	Server::SetHealth(pawn, t.health > 0 ? t.health : 100);
	ApplyAgentModel(t, a, pawn);
	EquipForStart(t, pawn);
	StampIdentity(t, a, pawn);
	a.started = true;
	a.nextInventory = 0;
	a.lastPitch = first.pitch;
	a.lastYaw = startYaw;
	a.pendingGive.clear();
	a.maxDrift = 0;
	a.lastDrift = 0;
	a.corrections = 0;
	a.fed = 0;
	a.aim = AimState{};
	a.trail = FollowState{};
	a.companion = CompanionState{};
	a.errand = Errand{};
	a.wasAlive = true;
	MvmDebugLog_Linef("takes.start", "track=%s pawn=%p pos=(%.1f %.1f %.1f) ticks=%d", t.name.c_str(), pawn, startPos[0], startPos[1], startPos[2], int(t.ticks.size()));
}

// What the last pass left in the world: guns the bots dropped, and grenades still in the air or burning.
// A gun a person picked up has an owner again, and stays theirs.
void ClearLeftovers() {
	for (Actor &a : g.actors) {
		for (const uint32_t handle : a.heldWeapons) {
			void *weapon = Server::EntityFromHandle(handle);
			if (weapon && !Server::OwnerOf(weapon)) Server::RemoveEntity(weapon);
		}
		a.heldWeapons.clear();
	}
	static const char *const kThrown[] = {"smokegrenade_projectile", "molotov_projectile", "hegrenade_projectile", "flashbang_projectile", "decoy_projectile", "inferno"};
	for (int i = 0; i < 16384; ++i) {
		void *e = Server::EntityFromIndex(i);
		if (!e) continue;
		const char *name = Server::ClassNameOf(e);
		for (const char *thrown : kThrown)
			if (0 == strcmp(name, thrown)) Server::RemoveEntity(e);
	}
}

// Brings back whoever a pass needs. A dead player comes back where they fell, so they stay in the area
// they were working in. True when someone had to be respawned.
bool BringBackTheDead() {
	bool any = false;
	for (Actor &a : g.actors) {
		void *controller = Server::EntityFromHandle(a.controllerHandle);
		void *pawn = controller ? Server::PawnOf(controller) : nullptr;
		if (!controller || (pawn && Server::Alive(pawn))) continue;
		any = true;
		Server::Respawn(controller);
	}
	void *host = Server::HostController();
	void *hostPawn = host ? Server::PawnOf(host) : nullptr;
	if (host && Server::Team(host) >= 2 && !(hostPawn && Server::Alive(hostPawn))) {
		float at[3], vel[3];
		const bool known = hostPawn && Server::Pose(hostPawn, at, vel);
		any = true;
		if (Server::Respawn(host) && known) {
			const float still[3] = {0, 0, 0};
			Server::Teleport(Server::PawnOf(host), at, nullptr, still);
		}
	}
	return any;
}

// The team menu's switch waits for the next round, and once takes are set up the round does not end. The
// player would sit dead on their old team for the whole of it.
void ApplyPendingTeamSwitch() {
	if (!g.setupDone) return;
	void *host = Server::HostController();
	if (!host) return;
	const int pending = Server::PendingTeam(host);
	if (pending >= 2 && pending != Server::Team(host)) Server::JoinTeam(host, pending);
}

void WaitForSpawns() {
	ApplyPendingTeamSwitch();
	KickExtraBots();
	ClearLeftovers();
	for (Actor &a : g.actors) a.started = false;
	g.phaseStartTick = Server::TickCount();
	g.lastRespawnTick = g.phaseStartTick - 1000;
	g.lastJoinTick = g.phaseStartTick - 1000;
	g.phase = Phase::WaitSpawn;
}

void BeginPass() {
	ApplySetup();
	const int missing = AssignBots();
	if (missing > 0) {
		RequestMissingBots();
		g.phase = Phase::WaitBots;
		g.phaseStartTick = Server::TickCount();
		return;
	}
	WaitForSpawns();
}

void SyncPerformersFromScene(ActorAnim::CompanionSequence *outComp = nullptr) {
	ActorAnim::ClearPerformers();
	for (size_t i = 0; i < g.scene.tracks.size(); ++i) {
		const Track &t = g.scene.tracks[i];
		if (!t.enabled || t.animCues.empty()) continue;
		int ctrlSlot = -1;
		for (const Actor &a : g.actors) {
			if (a.track == int(i) && a.controllerHandle) { ctrlSlot = int(a.controllerHandle & 0x7fffu); break; }
		}
		const uint64_t sid = PerformerSteamId(t.name);
		ActorAnim::SetPerformer(sid, t.delayTicks, t.placedActor, t.animCues, ctrlSlot);
		if (outComp) {
			ActorAnim::CompanionActor ca;
			ca.steamId = sid;
			ca.name = t.name;
			ca.delayTicks = t.delayTicks;
			ca.placedActor = t.placedActor;
			ca.cues = t.animCues;
			outComp->actors.push_back(std::move(ca));
		}
	}
	g.syncedPerformersRev = g_sceneRev.load(std::memory_order_relaxed);
	g.syncedPerformersActors = g.actors.size();
}

constexpr char kAlyxWalkKey[] = "takes.alyxwalk";
bool AlyxWalkOn() { return FilmmakerSettings_UiBool(kAlyxWalkKey, true); }

void StartScene() {
	++g.passes;
	void *host = Server::HostController();
	void *hostPawn = host ? Server::PawnOf(host) : nullptr;
	for (Actor &a : g.actors) StartActor(a);
	SpawnMissingObjects();
	g.sceneStartTick = Server::TickCount() + 1;
	g.phase = Phase::Running;
	ActorAnim::CompanionSequence comp;
	comp.demoStartTick = g.sceneStartTick;
	SyncPerformersFromScene(&comp);
	ActorAnim::SetSceneElapsed(0.0, true);
	if (g.demoPending) {
		g.demoPending = false;
		g.demoRecording = true;
		g.demoStopAtEnd = true;
		Execf("tv_record %s", g.demoName.c_str());
		// With no animation in it the file still says that this demo is a take, which is what walks in it.
		if (!comp.actors.empty() || AlyxWalkOn()) ActorAnim::SaveCompanionForDemo(g.demoName, comp);
		Say("recording demo %s", g.demoName.c_str());
	}
	if (g.rec.armed) {
		if (hostPawn && Server::Alive(hostPawn)) BeginRecordingNow(hostPawn);
		else {
			g.rec.armed = false;
			g.phase = Phase::Idle;
			Say("could not start recording: you are not in the round");
			return;
		}
	}
	MvmDebugLog_Linef("takes.pass", "pass %d: %d bots, %.1f seconds", g.passes, int(g.actors.size()), SceneLengthTicks(g.scene) / g.scene.tickRate);
}

void StopDemoIfAny() {
	if (!g.demoRecording) return;
	Exec("tv_stoprecord");
	g.demoRecording = false;
	g.demoStopAtEnd = false;
	Say("demo saved: %s.dem", g.demoName.c_str());
}

bool GotvRunning() {
	const int maxClients = Server::MaxClients();
	for (int slot = 0; slot < maxClients; ++slot) {
		void *c = Server::ControllerBySlot(slot);
		if (c && Server::Team(c) < 2 && 0 == strcmp(Server::PlayerName(c), "SourceTV")) return true;
	}
	return false;
}

void FinishRecording() {
	RecordingState &r = g.rec;
	r.active = false;
	r.armed = false;
	int recordedIdx = -1;
	if (r.track.ticks.size() < 8) {
		Say("recording dropped: nothing was captured");
	} else {
		g.scene.map = CurrentMap();
		r.track.name = UniqueTakeName(g.scene.tracks, r.track.name); // a bot added meanwhile may have it
		g.scene.tracks.push_back(std::move(r.track));
		recordedIdx = int(g.scene.tracks.size()) - 1;
		const Track &t = g.scene.tracks.back();
		Say("%s kept: %.1f seconds. Press Play to see it.", t.name.c_str(), t.ticks.size() / g.scene.tickRate);
		Autosave();
	}
	r.track = Track{};
	r.lastWeaponPtrs.clear();
	r.curWeaponPtrs.clear();
	r.pawn = nullptr;
	SyncHookAtomics();
	// F7 plays it. Any bot that played along stays where it is now.
	g.phase = Phase::Idle;
	if (g.reopenSceneEditorOnRecFinish) {
		g.reopenSceneEditorOnRecFinish = false;
		SceneEditor::OnRecordingFinished(recordedIdx);
	}
}

// -- Directing a bot (TakesSteerMath.h) -----------------------------------------------------------------

constexpr float kTickSeconds = 1.0f / 64.0f;
constexpr float kRunSpeed = 225.0f; // with a rifle out; only sets how hard a bot pushes, the gun sets its real limit

// Who this is, alive and in the match now, or nullptr. A bot is never its own target.
void *TargetPawn(const ActorTarget &target, const Actor &self) {
	void *pawn = nullptr;
	if (target.kind == ActorTarget::Kind::You) {
		void *host = Server::HostController();
		pawn = host ? Server::PawnOf(host) : nullptr;
	} else if (target.kind == ActorTarget::Kind::Take) {
		for (const Actor &a : g.actors)
			if (&a != &self && a.track >= 0 && a.track < int(g.scene.tracks.size()) && g.scene.tracks[a.track].name == target.take) pawn = a.pawn;
	}
	return pawn && pawn != self.pawn && Server::Alive(pawn) ? pawn : nullptr;
}

// Turns pitch and yaw to what this take looks at. With nothing to look at, or once it is gone, the head
// settles back to the pitch and yaw it was given. False when it did not touch them.
bool ApplyLook(const Track &t, Actor &a, void *pawn, float &pitch, float &yaw) {
	float point[3], eye[3];
	bool looking = false;
	if (t.lookAt.kind == ActorTarget::Kind::Spot) {
		std::memcpy(point, t.lookAt.spot, sizeof(point));
		looking = true;
	} else if (void *target = TargetPawn(t.lookAt, a)) {
		looking = Server::EyePosition(target, point);
		point[2] -= 4.0f; // the middle of the head
	}
	if (looking && Server::EyePosition(pawn, eye)) {
		AnglesTo(eye, point, pitch, yaw);
	} else {
		if (!a.aim.valid) return false;
		if (std::fabs(a.aim.pitch - pitch) < 1.0f && std::fabs(WrapAngleDeg(a.aim.yaw - yaw)) < 1.0f) {
			a.aim = AimState{};
			return false;
		}
	}
	if (!a.aim.valid && a.fed > 0) a.aim = AimState{true, a.lastPitch, a.lastYaw, 0.0f, 0.0f}; // told to look mid-pass
	const float wantPitch = pitch, wantYaw = yaw;
	TurnTo(a.aim, pitch, yaw, kTickSeconds);
	pitch = a.aim.pitch;
	yaw = a.aim.yaw;
	if (looking && MvmDebugLog_Active() && Server::TickCount() % 32 == 0) {
		float nowPitch = 0.0f, nowYaw = 0.0f;
		Server::EyeAngles(pawn, nowPitch, nowYaw);
		MvmDebugLog_Linef("takes.look", "track=%s eye=(%.0f %.0f %.0f) at=(%.0f %.0f %.0f) want=(%.1f %.1f) sent=(%.1f %.1f) pawn=(%.1f %.1f)",
		                  t.name.c_str(), eye[0], eye[1], eye[2], point[0], point[1], point[2], wantPitch, wantYaw, pitch, yaw, nowPitch, nowYaw);
	}
	return true;
}

// The entity index to switch to so the bot holds this gun, or 0 when it does already.
int32_t WeaponSwitch(const Track &t, void *pawn, uint16_t name) {
	if (name >= t.names.size()) return 0;
	const std::string &wanted = SwappedWeapon(t, t.names[name]);
	void *active = Server::ActiveWeapon(pawn);
	if (active && wanted == Server::ClassNameOf(active)) return 0;
	void *owned = Server::FindWeapon(pawn, wanted.c_str());
	// weaponselect is an entity index, as in the game's own bot_mimic copy.
	return owned ? int32_t(Server::HandleOf(owned) & 0x7fff) : 0;
}

// The map leaves room to walk from one to the other: checked above what a player steps over. False until
// the map's collision is ready.
bool NothingBetween(const float from[3], const float to[3]) {
	constexpr float kStep = 24.f;
	const Environment::MapCollisionSnapshot map = Environment::MapCollisionGrid_Snapshot();
	if (!map.geometry || !map.grid) return false;
	const float d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
	const float range = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	if (range < 1.f) return true;
	Environment::SurfaceHit hit;
	return !Environment::SurfaceRaycastGrid(*map.geometry, *map.grid, {from[0], from[1], from[2] + kStep},
	                                        {d[0] / range, d[1] / range, d[2] / range}, range, hit);
}

// Nothing solid on the line, end to end. False until the map's collision is ready.
bool ClearLine(const float from[3], const float to[3]) {
	const float low[3] = {from[0], from[1], from[2] - 24.f}, lowTo[3] = {to[0], to[1], to[2] - 24.f};
	return NothingBetween(low, lowTo); // it looks 24 above what it is given
}

// The floor under a point, at most a storey down. False over a drop, or when the map is not known yet.
bool FloorUnder(const float at[3], float &z) {
	const Environment::MapCollisionSnapshot map = Environment::MapCollisionGrid_Snapshot();
	Environment::SurfaceHit hit;
	if (!map.geometry || !map.grid || !Environment::SurfaceRaycastGrid(*map.geometry, *map.grid, {at[0], at[1], at[2] + 40.f}, {0.f, 0.f, -1.f}, 100.f, hit))
		return false;
	z = hit.position.z;
	return true;
}

// Finds the bot's place around the leader that the map leaves room for, from what it used last. Needs a clear
// way from the leader and from the bot, so it can walk straight there.
void FindSpot(CompanionState &c, int index, float distance, const float pos[3], const float leaderPos[3]) {
	const int last = c.spotTry;
	c.hasSpot = false;
	for (int i = 0; i < kSpotTries && !c.hasSpot; ++i) {
		const int tryNumber = (last + i) % kSpotTries;
		float offset[3];
		SpotAround(c, index, distance, tryNumber, offset);
		float spot[3] = {leaderPos[0] + offset[0], leaderPos[1] + offset[1], leaderPos[2]};
		if (!FloorUnder(spot, spot[2]) || !NothingBetween(leaderPos, spot) || !NothingBetween(pos, spot)) continue;
		c.hasSpot = true;
		c.spotTry = tryNumber;
		for (int k = 0; k < 3; ++k) c.spotOffset[k] = spot[k] - leaderPos[k];
	}
}

// Back onto the leader's trail from wherever it stood: at the newest point it can walk straight to.
void JoinTrail(FollowState &trail, const float pos[3]) {
	size_t join = 0;
	float best = 1e9f;
	for (size_t i = trail.trail.size(); i-- > 0;) {
		const float *at = trail.trail[i].pos;
		const float d = Distance3(at, pos);
		if (d < best) best = d, join = i; // with none in the clear, the closest one
		if (i % 3 == 0 && d < 900.f && std::fabs(at[2] - pos[2]) < 48.f && NothingBetween(pos, at)) {
			join = i;
			break;
		}
	}
	if (join > 0) trail.trail.erase(trail.trail.begin(), trail.trail.begin() + join);
	trail.stuckTicks = 0;
}

// Who the bot would shoot at: someone alive on the other team it has noticed and has a clear line to. Keeps
// the one it is on. Looks at the chest.
bool EnemyPoint(void *enemy, float out[3]) {
	if (!enemy || !Server::Alive(enemy) || !Server::EyePosition(enemy, out)) return false;
	out[2] -= 13.0f;
	return true;
}

void LookForEnemies(Actor &a, void *pawn, void *leader, const float eye[3]) {
	CompanionState &c = a.companion;
	const int team = Server::Team(pawn);
	c.sees = c.lineFree = false;
	float point[3], bestPoint[3] = {}, best = 4096.f;
	uint32_t found = 0;
	const int count = Server::MaxClients();
	for (int i = 0; i < count; ++i) {
		void *controller = Server::ControllerBySlot(i);
		void *other = controller ? Server::PawnOf(controller) : nullptr;
		if (!other || other == pawn || other == leader) continue;
		const int otherTeam = Server::Team(other);
		if (otherTeam == team || otherTeam < 2 || !EnemyPoint(other, point)) continue;
		const uint32_t handle = Server::HandleOf(other);
		const float d = Distance3(eye, point);
		const bool mine = handle == c.target;
		if (!mine && (d >= best || !Notices(eye, a.lastYaw, point))) continue;
		if (!ClearLine(eye, point)) continue;
		found = handle;
		std::memcpy(bestPoint, point, sizeof(bestPoint));
		if (mine) break;
		best = d;
	}
	if (!found) return;
	if (found != c.target) {
		c.target = found;
		c.seenTicks = c.lostTicks = 0;
	}
	c.sees = c.lineFree = true;
	for (int i = 0; i < count && c.lineFree; ++i) {
		void *controller = Server::ControllerBySlot(i);
		void *friendly = controller ? Server::PawnOf(controller) : nullptr;
		if (!friendly || friendly == pawn || Server::HandleOf(friendly) == found || !EnemyPoint(friendly, point)) continue;
		c.lineFree = !StandsInLine(eye, bestPoint, point, 34.f);
	}
}

// The walkable floor of this map, or nullptr while it is being put together or when the map has none.
std::shared_ptr<const RouteMesh> RouteMeshNow() {
	static std::shared_ptr<const Environment::OcclusionMesh> source;
	static std::shared_ptr<const RouteMesh> mesh;
	static std::future<std::shared_ptr<const RouteMesh>> building;
	const auto geometry = Environment::MapCollisionGrid_Snapshot().geometry;
	if (geometry != source && !building.valid()) {
		source = geometry;
		mesh.reset();
		if (geometry && !geometry->navPositions.empty())
			building = std::async(std::launch::async, [geometry]() -> std::shared_ptr<const RouteMesh> {
				static_assert(sizeof(Environment::Vec3) == 12);
				return std::make_shared<RouteMesh>(BuildRouteMesh(&geometry->navPositions[0].x, geometry->navPositions.size(),
				                                                  geometry->navIndices.data(), geometry->navIndices.size()));
			});
	}
	if (building.valid() && building.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		mesh = building.get();
		MvmDebugLog_Linef("takes.route", "walkable floor ready: %d triangles", int(mesh->centers.size()));
	}
	return mesh;
}

bool BehindSameLeader(const Track &a, const Track &b) { return a.follow.kind == b.follow.kind && a.follow.take == b.follow.take; }

// Decides when a bot leaves the leader's side to go its own way, and walks it there. False while it stays with
// them. `atSide`: it has a place near the leader it can walk to.
bool ErrandStep(const Track &t, Actor &a, int tick, const float pos[3], float speed, const float leaderPos[3], const float leaderVel[3], float leaderGap,
                bool atSide, FollowStep &step) {
	Errand &e = a.errand;
	CompanionState &c = a.companion;
	const bool running = Length2(leaderVel[0], leaderVel[1]) > 130.f;
	e.leaderRunning = std::clamp(e.leaderRunning + (running ? 1 : -1), 0, 192);
	if (e.cooldown > 0) --e.cooldown;
	const std::shared_ptr<const RouteMesh> mesh = RouteMeshNow();
	if (!mesh || mesh->Empty()) return false;
	const RoutePoint here{pos[0], pos[1], pos[2]}, leader{leaderPos[0], leaderPos[1], leaderPos[2]};

	const auto others = [&](int &out, int &all) {
		std::vector<const Route *> routes;
		out = all = 0;
		for (const Actor &b : g.actors) {
			if (b.track < 0 || b.track >= int(g.scene.tracks.size()) || !BehindSameLeader(g.scene.tracks[b.track], t)) continue;
			++all;
			if (&b == &a || b.errand.kind == Errand::Kind::None) continue;
			++out;
			if (!b.errand.route.points.empty()) routes.push_back(&b.errand.route);
		}
		return routes;
	};
	const auto begin = [&](Errand::Kind kind, Route &&route) {
		if (route.points.empty()) {
			e.kind = Errand::Kind::None;
			e.cooldown = 160;
			return false;
		}
		e.kind = kind;
		e.goal = route.points.back();
		e.route = std::move(route);
		e.ticks = e.stuckTicks = 0;
		MvmDebugLog_Linef("takes.route", "track=%s %s %.0f units from (%.0f %.0f %.0f) to (%.0f %.0f %.0f), leader (%.0f %.0f %.0f)", t.name.c_str(),
		                  kind == Errand::Kind::Detour ? "detour" : "rejoin", e.route.length, here.x, here.y, here.z, e.goal.x, e.goal.y, e.goal.z,
		                  leader.x, leader.y, leader.z);
		return true;
	};
	const auto rejoin = [&]() {
		int out, all;
		auto routes = others(out, all);
		if (leaderGap > float(g.companionSpread)) routes.clear(); // too far already: the shortest way back
		return begin(Errand::Kind::Rejoin, PlanRejoin(*mesh, here, leader, routes, uint32_t(RandomTicks(c, 1, 60000))));
	};
	const auto home = [&]() {
		e = Errand{};
		e.cooldown = RandomTicks(c, 160, 480);
		JoinTrail(a.trail, pos);
	};

	if (e.kind == Errand::Kind::None) {
		if ((tick + a.track * 11) % 16 != 0) return false;
		if (!atSide && leaderGap > 600.f && e.cooldown == 0) {
			if (!rejoin()) return false;
		} else if (e.cooldown == 0 && e.leaderRunning >= 64) {
			int out, all;
			const auto routes = others(out, all);
			if (all > 2 && out >= all - 1) return false; // one stays with the leader
			if (!begin(Errand::Kind::Detour,
			           PlanDetour(*mesh, here, leader, c.heading, routes, uint32_t(RandomTicks(c, 1, 60000)), float(g.companionSpread))))
				return false;
		} else {
			return false;
		}
	}

	if (e.kind == Errand::Kind::Hold) {
		if (leaderGap < 450.f) {
			home();
			return false;
		}
		if (--e.ticks > 0 && leaderGap < float(g.companionSpread) + 300.f) return true; // stands there and keeps watch
		if (!rejoin()) {
			home();
			return false;
		}
	}
	++e.ticks;
	const float goalToLeader = RouteDistance(e.goal, leader);
	if (e.kind == Errand::Kind::Detour) {
		if (e.ticks > 256 && leaderGap < 380.f) { // their ways met again
			home();
			return false;
		}
		// Too far from the leader, or they went somewhere else after all, or stopped a long way back.
		if (leaderGap > float(g.companionSpread) + 300.f || goalToLeader > 3800.f ||
		    (e.leaderRunning == 0 && e.ticks > 192 && goalToLeader > (std::max)(600.f, float(g.companionSpread)))) {
			if (!rejoin()) return false;
		}
	} else {
		if (leaderGap < 420.f && (atSide || leaderGap < t.followDistance)) {
			home();
			return false;
		}
		if (e.ticks % 128 == 0 && goalToLeader > 500.f && !rejoin()) return false;
	}

	RoutePoint next;
	if (!NextOnRoute(*mesh, e.route, here, next)) {
		if (e.kind == Errand::Kind::Rejoin) {
			home();
			return false;
		}
		e.kind = Errand::Kind::Hold;
		e.ticks = RandomTicks(c, 128, 448);
		return true;
	}
	step.x = step.lookX = next.x - here.x;
	step.y = step.lookY = next.y - here.y;
	step.amount = 1.0f;
	e.stuckTicks = speed < 20.f ? e.stuckTicks + 1 : 0;
	if (e.stuckTicks > 0 && e.stuckTicks % 24 == 0) step.jump = true;
	if (e.stuckTicks > 100) {
		MvmDebugLog_Linef("takes.route", "track=%s stuck at (%.0f %.0f %.0f)", t.name.c_str(), here.x, here.y, here.z);
		home();
		return false;
	}
	return true;
}

// Bots that start on the same spot are inside each other and cannot walk apart: the later one takes a free spot.
void StepOutOfOthers(const Actor &a, void *pawn, float pos[3], const float leaderPos[3], float yaw) {
	std::vector<RoutePoint> taken{{leaderPos[0], leaderPos[1], leaderPos[2]}};
	bool inside = false;
	for (const Actor &b : g.actors) {
		float at[3], vel[3];
		void *other = &b == &a ? nullptr : ActorPawn(b);
		if (!other || !Server::Alive(other) || !Server::Pose(other, at, vel)) continue;
		taken.push_back({at[0], at[1], at[2]});
		inside = inside || (b.track < a.track && Length2(at[0] - pos[0], at[1] - pos[1]) < 32.f && std::fabs(at[2] - pos[2]) < 72.f);
	}
	float spot[3];
	if (!inside || !SpotBeside(pos, yaw, spot, taken)) return;
	const float still[3] = {0, 0, 0};
	Server::Teleport(pawn, spot, nullptr, still);
	std::memcpy(pos, spot, sizeof(spot));
}

// Nobody runs faster than the leader, so a bot left far behind would trail across the whole map. Once it is well
// past the spread it goes on from a place on the leader's way that they do not see, and never while they see it.
bool CatchUp(const Actor &a, const float pos[3], const float leaderPos[3], float leaderYaw, float leaderGap, FollowState &trail, float to[3]) {
	if (leaderGap < (std::max)(600.f, float(g.companionSpread)) + 500.f) return false;
	const auto seen = [&](const float at[3]) {
		const float toward = std::atan2(at[1] - leaderPos[1], at[0] - leaderPos[0]) * 57.29577951f;
		const float eyes[3] = {leaderPos[0], leaderPos[1], leaderPos[2] + 40.f}, head[3] = {at[0], at[1], at[2] + 40.f};
		return std::fabs(WrapAngleDeg(toward - leaderYaw)) < 80.f && (NothingBetween(eyes, head) || NothingBetween(eyes, at));
	};
	if (seen(pos)) return false;
	for (size_t i = trail.trail.size(); i-- > 0;) {
		const Crumb &crumb = trail.trail[i];
		if (Distance3(crumb.pos, leaderPos) < 450.f || crumb.jump) continue;
		float floor = 0.f;
		if (!FloorUnder(crumb.pos, floor) || std::fabs(floor - crumb.pos[2]) > 12.f) continue; // they were in the air
		bool taken = false;
		for (const Actor &b : g.actors) {
			float at[3], vel[3];
			void *other = &b == &a ? nullptr : ActorPawn(b);
			taken = taken || (other && Server::Alive(other) && Server::Pose(other, at, vel) && Distance3(at, crumb.pos) < 64.f);
		}
		if (taken || seen(crumb.pos)) continue;
		std::memcpy(to, crumb.pos, sizeof(float) * 3);
		trail.trail.erase(trail.trail.begin(), trail.trail.begin() + i);
		return true;
	}
	return false;
}

// A bot that comes along with someone (TakesCompanionMath.h): it keeps its own place near them, goes their
// way when the map is in between, looks around, and fights the enemies it sees.
void CompanionCmdInto(const Track &t, Actor &a, void *pawn, uint32_t handle, int tick) {
	CompanionState &c = a.companion;
	if (!c.random) SeedCompanion(c, uint32_t(a.track + 1) * 7919u + uint32_t(g.passes));
	float pos[3], vel[3], eye[3], leaderPos[3], leaderVel[3];
	void *leader = TargetPawn(t.follow, a);
	const bool here = Server::Pose(pawn, pos, vel) && Server::EyePosition(pawn, eye);
	FollowStep step;
	float leaderGap = 0.f, outYaw = a.lastYaw;
	if (leader && here && Server::Pose(leader, leaderPos, leaderVel)) {
		int index = 0;
		for (int i = 0; i < a.track; ++i) {
			const Track &other = g.scene.tracks[i];
			index += other.enabled && other.follow.kind == t.follow.kind && other.follow.take == t.follow.take;
		}
		float leaderPitch = 0.f, leaderYaw = 0.f;
		Server::EyeAngles(leader, leaderPitch, leaderYaw);
		UpdateHeading(c, leaderVel, leaderYaw, kTickSeconds);
		if (a.fed < 64) StepOutOfOthers(a, pawn, pos, leaderPos, leaderYaw);
		leaderGap = Distance3(pos, leaderPos);
		if (leaderGap > 40.f) outYaw = std::atan2(pos[1] - leaderPos[1], pos[0] - leaderPos[0]) * 57.29577951f;
		const float speed = Length2(vel[0], vel[1]);
		const bool ducking = Server::IsDucking(leader);

		const bool hadSpot = c.hasSpot && c.trailTicks == 0;
		if ((tick + a.track * 5) % 256 == 0) c.spotTry = 0; // back to its best place when there is room again
		if ((tick + a.track * 5) % 16 == 0 || a.fed == 0) FindSpot(c, index, t.followDistance, pos, leaderPos);
		if (c.trailTicks > 0) --c.trailTicks;
		const bool toSpot = c.hasSpot && c.trailTicks == 0;
		if (hadSpot && !toSpot) JoinTrail(a.trail, pos);

		const bool apart = a.trail.apart;
		const float distance = t.followDistance + 80.0f * index;
		const bool clear = MetLeader(a.trail, pos, leaderPos, distance) && NothingBetween(pos, leaderPos);
		step = Follow(a.trail, pos, speed, leaderPos, leaderVel, ducking, distance, kRunSpeed, clear);
		FollowStep own;
		if (apart || a.trail.apart) {
			a.errand = Errand{};
		} else if (ErrandStep(t, a, tick, pos, speed, leaderPos, leaderVel, leaderGap, toSpot, own)) {
			step = own;
			c.walking = false;
			a.trail.stuckTicks = 0;
		} else if (toSpot) {
			const float spot[3] = {leaderPos[0] + c.spotOffset[0], leaderPos[1] + c.spotOffset[1], leaderPos[2] + c.spotOffset[2]};
			a.trail.stuckTicks = 0;
			step = WalkToSpot(c, pos, speed, spot, leaderVel, kRunSpeed);
			step.duck = ducking;
		}
		if (!step.lost && !a.trail.apart && (tick + a.track * 7) % 16 == 0 &&
		    CatchUp(a, pos, leaderPos, leaderYaw, leaderGap, a.trail, step.rejoin)) {
			step.lost = true;
			a.errand = Errand{};
			a.errand.cooldown = RandomTicks(c, 96, 256);
		}
		if (step.lost) {
			const float still[3] = {0, 0, 0};
			Server::Teleport(pawn, step.rejoin, nullptr, still);
			MvmDebugLog_Linef("takes.follow", "track=%s rejoined at (%.0f %.0f %.0f)", t.name.c_str(), step.rejoin[0], step.rejoin[1], step.rejoin[2]);
		}
	}

	// Falling far behind matters more than the fight, and a chosen thing to look at comes before both.
	void *weapon = Server::ActiveWeapon(pawn);
	const char *weaponName = weapon ? Server::ClassNameOf(weapon) : "";
	FightStep fight;
	const bool directed = t.lookAt.kind != ActorTarget::Kind::None;
	const bool mayFight = here && !directed && !t.holdFire && (g.companionDamage || Server::FiltersDamage()) &&
	                      (a.errand.kind != Errand::Kind::None || leaderGap < t.followDistance * 2.0f + 500.f);
	float enemyPoint[3];
	if (mayFight) {
		if ((tick + a.track * 3) % 8 == 0) LookForEnemies(a, pawn, leader, eye);
		void *enemy = c.target ? Server::EntityFromHandle(c.target) : nullptr;
		if (c.target && !EnemyPoint(enemy, enemyPoint)) { // dead or gone
			c.target = 0;
			c.sees = false;
			c.seenTicks = c.lostTicks = 0;
		}
		FightInput in;
		in.clip = Server::ClipOf(weapon);
		in.gun = IsGun(weaponName);
		in.automatic = IsAutomatic(weaponName);
		if (c.target) {
			in.distance = Distance3(eye, enemyPoint);
			float p = 0.f, y = a.lastYaw;
			AnglesTo(eye, enemyPoint, p, y);
			in.aimError = Length2(p - a.lastPitch, WrapAngleDeg(y - a.lastYaw));
		}
		fight = Fight(c, in);
		if (fight.refill) Server::SetClip(weapon, c.biggestClip);
	} else {
		c.target = 0;
		c.sees = false;
		c.seenTicks = c.lostTicks = 0;
	}

	float pitch = a.lastPitch, yaw = a.lastYaw;
	const bool fighting = fight.engaged && c.target;
	if (!directed || !ApplyLook(t, a, pawn, pitch, yaw)) {
		if (!a.aim.valid) a.aim = AimState{true, a.lastPitch, a.lastYaw, 0.0f, 0.0f};
		if (fighting) {
			const float dx = enemyPoint[0] - eye[0], dy = enemyPoint[1] - eye[1], flat = (std::max)(1.f, Length2(dx, dy));
			const float at[3] = {enemyPoint[0] - dy / flat * c.errorSide, enemyPoint[1] + dx / flat * c.errorSide, enemyPoint[2] + c.errorUp};
			AnglesTo(eye, at, pitch, yaw);
			c.hasLook = false;
		} else {
			if (!c.hasLook) {
				c.hasLook = true;
				c.lookPitch = a.aim.pitch;
				c.lookYaw = a.aim.yaw;
			}
			LookAround(c, step.amount > 0.0f, std::atan2(step.lookY, step.lookX) * 57.29577951f, outYaw, kTickSeconds, c.lookPitch, c.lookYaw);
			pitch = c.lookPitch;
			yaw = c.lookYaw;
		}
		TurnTo(a.aim, pitch, yaw, kTickSeconds);
		pitch = a.aim.pitch;
		yaw = a.aim.yaw;
	}
	a.lastPitch = pitch;
	a.lastYaw = yaw;
	++a.fed;
	float forward = 0.0f, left = 0.0f;
	// It stands to shoot, but not for long: with someone in the line of fire, no sight of the enemy or the leader
	// moving off, it keeps walking with its gun still on the enemy.
	const bool walks = step.amount > 0.0f &&
	                   (!fighting || (!fight.fire && (!c.lineFree || !c.sees || leaderGap > t.followDistance * 1.5f + 150.f)));
	if (!walks) c.stuckTicks = a.trail.stuckTicks = a.errand.stuckTicks = 0; // standing on purpose
	if (walks) {
		PushToward(step.x, step.y, yaw, step.amount, forward, left);
	} else if (fighting && fight.strafe) {
		const float rad = yaw * 0.017453292519943295f, side = -float(fight.strafe) * 56.f;
		float to[3] = {pos[0] - std::sin(rad) * side, pos[1] + std::cos(rad) * side, pos[2]}, floor = 0.f;
		if (FloorUnder(to, floor) && NothingBetween(pos, to)) left = -float(fight.strafe);
		else c.strafe = -c.strafe; // a wall: the other way
	}
	if (leader && MvmDebugLog_Active() && a.fed % 16 == 0)
		MvmDebugLog_Linef("takes.follow", "track=%s at=(%.0f %.0f %.0f) vel=(%.0f %.0f) leader=(%.0f %.0f %.0f) errand=%d spot=%d try=%d walking=%d trailTicks=%d amount=%.2f yaw=%.0f trail=%d stuck=%d target=%x sees=%d free=%d seen=%d fire=%d clip=%d weapon=%s",
		                  t.name.c_str(), pos[0], pos[1], pos[2], vel[0], vel[1], leaderPos[0], leaderPos[1], leaderPos[2], int(a.errand.kind), int(c.hasSpot), c.spotTry,
		                  int(c.walking), c.trailTicks, step.amount, yaw, int(a.trail.trail.size()), a.trail.stuckTicks, c.target, int(c.sees),
		                  int(c.lineFree), c.seenTicks, int(fight.fire), Server::ClipOf(weapon), weaponName);
	const uint64_t held = (step.jump && walks ? kInJump : 0) | (step.duck ? kInDuck : 0) | (fight.fire ? kInAttack : 0) | (fight.reload ? kInReload : 0);
	BuildMoveCmdInto(tick, handle, pitch, yaw, forward, left, held,
	                 WeaponSwitch(t, pawn, t.ticks.empty() ? kNoName : t.ticks[0].activeWeapon), a.cmdScratch);
}

bool ComesAlong(const Actor *a) {
	return a && a->track >= 0 && a->track < int(g.scene.tracks.size()) && g.scene.tracks[a->track].follow.kind != ActorTarget::Kind::None;
}

// The bots that come along are there to fill the shot: their shots hurt nobody, and only the player can hurt
// them. Bots that replay a take keep dealing the damage the take is about.
bool OnAllowDamage(void *victim, void *attacker) {
	if (!g_hasActors.load(std::memory_order_acquire)) return true;
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (g.companionDamage) return true;
	if (attacker && ComesAlong(ActorByPawn(attacker))) return false;
	if (!ComesAlong(ActorByPawn(victim))) return true;
	void *host = Server::HostController();
	return attacker && host && (attacker == host || attacker == Server::PawnOf(host));
}

// The bot's command for this tick. Runs on the server's frame.
bool OnBotBuildCmd(void *pawn, void *cmd) {
	if (!g_hasActors.load(std::memory_order_acquire)) return false;
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	Actor *a = ActorByPawn(pawn);
	if (!a || a->track < 0 || a->track >= int(g.scene.tracks.size())) return false;
	const Track &t = g.scene.tracks[a->track];
	const int tick = Server::TickCount();
	const uint32_t handle = Server::HandleOf(pawn);
	TrackFrame frame;
	if (g.phase == Phase::Running && a->started) frame = FrameForSceneTick(t, tick - g.sceneStartTick);
	if (g.phase == Phase::Running && a->started && t.follow.kind != ActorTarget::Kind::None && tick >= g.sceneStartTick + t.delayTicks) {
		CompanionCmdInto(t, *a, pawn, handle, tick);
		Server::ParseCmd(cmd, a->cmdScratch.out.data(), a->cmdScratch.out.size());
		Server::SetCmdNumber(cmd, tick);
		return true;
	}
	if (frame.kind != FrameKind::Playing) {
		// Its take has not started or is over. It still watches whoever it was told to.
		float pitch = a->lastPitch, yaw = a->lastYaw;
		if (a->started && (g.phase == Phase::Running || g.phase == Phase::Finished) && t.lookAt.kind != ActorTarget::Kind::None &&
		    ApplyLook(t, *a, pawn, pitch, yaw)) {
			a->lastPitch = pitch;
			a->lastYaw = yaw;
		}
		BuildIdleCmdInto(tick, handle, a->lastPitch, a->lastYaw, a->cmdScratch);
		Server::ParseCmd(cmd, a->cmdScratch.out.data(), a->cmdScratch.out.size());
		Server::SetCmdNumber(cmd, tick);
		return true;
	}
	const TickSample &s = t.ticks[frame.index];
	float sPos[3], sVel[3], sYaw = s.yaw;
	TransformTrackTick(t, frame.index, sPos, sVel, sYaw);
	Steer steer; // set while the walk was pulled aside
	if (frame.index > 0) {
		const TickSample &before = t.ticks[frame.index - 1];
		float beforePos[3], beforeVel[3], beforeYaw = before.yaw;
		TransformTrackTick(t, frame.index - 1, beforePos, beforeVel, beforeYaw);
		float pos[3], vel[3];
		if (before.flags & kTickJumped) {
			// The recording itself moved here without walking, so this is the one 1-to-1 teleport.
			const float angles[3] = {before.pitch, beforeYaw, 0};
			Server::Teleport(pawn, beforePos, angles, beforeVel);
		} else if (Server::Pose(pawn, pos, vel)) {
			const float drift = Distance3(pos, beforePos);
			a->lastDrift = drift;
			a->maxDrift = (std::max)(a->maxDrift, drift);
			// A bent walk is walked: the bot is steered, so it goes around what stands there and up the stairs
			// it now meets, where putting it on the path would push it through them.
			if (!t.bends.empty()) steer = SteerAlong(pos, beforePos, sVel, kRunSpeed);
			// A different gun runs at a different speed, a placed actor has authored root motion, or the
			// Scene Editor moved/rotated this take in 3D space, so move cleanly along the transformed path.
			const bool follow = g.follow == FollowMode::On || (t.bends.empty() && (t.placedActor || HasSpatialOffset(t) ||
			                    (g.follow == FollowMode::Auto && !t.weaponSwaps.empty())));
			if (follow && drift > 0.01f) {
				Server::SetAbsOrigin(pawn, beforePos);
			} else if (ShouldCorrectDrift(drift, g.driftLimit)) {
				Server::Teleport(pawn, beforePos, nullptr, beforeVel);
				++a->corrections;
				MvmDebugLog_Linef("takes.drift", "track=%s frame=%d drift=%.2f", t.name.c_str(), frame.index, drift);
			}
		}
	}
	CmdRewrite rewrite;
	rewrite.clientTick = tick;
	rewrite.pawnHandle = handle;
	rewrite.stripAttack = t.holdFire;
	const float turn = BendTurn(t, frame.index);
	rewrite.yawOffset = t.offsetYaw + turn;
	rewrite.hasEye = Server::EyePosition(pawn, rewrite.eye);
	rewrite.weaponSelect = WeaponSwitch(t, pawn, s.activeWeapon);
	const float walkYaw = sYaw; // the recorded keys are relative to this
	float pitch = s.pitch, yaw = WrapAngleDeg(sYaw + turn);
	if (t.lookAt.kind != ActorTarget::Kind::None || a->aim.valid) {
		rewrite.hasAim = ApplyLook(t, *a, pawn, pitch, yaw);
		rewrite.aimPitch = pitch;
		rewrite.aimYaw = yaw;
	}
	if (steer.walk) {
		rewrite.hasMove = true;
		PushToward(steer.x, steer.y, yaw, steer.amount, rewrite.forward, rewrite.left);
	} else if (rewrite.hasAim && s.cmdSize) {
		const CmdSummary recorded = SummarizeCmd(t.cmds.data() + s.cmdOffset, s.cmdSize);
		rewrite.hasMove = true;
		rewrite.forward = recorded.forward;
		rewrite.left = recorded.left;
		TurnPush(walkYaw, yaw, rewrite.forward, rewrite.left);
	}
	if (s.cmdSize) {
		if (!RewriteCmdForBotInto(t.cmds.data() + s.cmdOffset, s.cmdSize, rewrite, a->cmdScratch)) return false;
	} else {
		BuildIdleCmdInto(tick, handle, pitch, yaw, a->cmdScratch);
	}
	Server::ParseCmd(cmd, a->cmdScratch.out.data(), a->cmdScratch.out.size());
	Server::SetCmdNumber(cmd, tick);
	a->lastPitch = pitch;
	a->lastYaw = yaw;
	++a->fed;
	return true;
}

// The server ran a command for this pawn.
void OnCommandRan(void *pawn, void *cmd) {
	if (!g_recOrTraceActive.load(std::memory_order_acquire)) return;
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (g.rec.active && pawn == g.rec.pawn) {
		RecordCommand(pawn, cmd);
		return;
	}
	if (!g.trace || !MvmDebugLog_Active() || g.phase != Phase::Running) return;
	Actor *a = ActorByPawn(pawn);
	if (!a || a->track < 0 || a->track >= int(g.scene.tracks.size())) return;
	const Track &t = g.scene.tracks[a->track];
	const TrackFrame f = FrameForSceneTick(t, Server::TickCount() - g.sceneStartTick);
	if (f.kind != FrameKind::Playing) return;
	const TickSample &s = t.ticks[f.index];
	float pos[3], vel[3];
	if (!Server::Pose(pawn, pos, vel)) return;
	std::vector<uint8_t> ran;
	Server::SerializeCmd(cmd, ran);
	const CmdSummary c = SummarizeCmd(ran.data(), ran.size());
	const CmdSummary r = SummarizeCmd(t.cmds.data() + s.cmdOffset, s.cmdSize);
	float want[3], wantVel[3], wantYaw; // where the edited take has it: moved, turned and bent
	TransformTrackTick(t, f.index, want, wantVel, wantYaw);
	MvmDebugLog_LinefAlways("takes.trace",
		"frame=%d bot pos=(%.2f %.2f %.2f) vel=(%.1f %.1f %.1f) take pos=(%.2f %.2f %.2f) vel=(%.1f %.1f %.1f) d=%.2f "
		"btn=%llx/%llx fwd=%.2f/%.2f left=%.2f/%.2f up=%.2f/%.2f yaw=%.2f/%.2f sub=%d/%d hist=%d/%d weapon=%s/%s",
		f.index, pos[0], pos[1], pos[2], vel[0], vel[1], vel[2], want[0], want[1], want[2], wantVel[0], wantVel[1], wantVel[2], Distance3(pos, want),
		(unsigned long long)c.buttons, (unsigned long long)r.buttons, c.forward, r.forward, c.left, r.left, c.up, r.up, c.yaw, r.yaw,
		c.subtickMoves, r.subtickMoves, c.historyEntries, r.historyEntries,
		Server::ClassNameOf(Server::ActiveWeapon(pawn)), s.activeWeapon < t.names.size() ? t.names[s.activeWeapon].c_str() : "-");
}

bool OnSkipBotThink(void *pawn) {
	if (!g_hasActors.load(std::memory_order_acquire)) return false;
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	return ActorByPawn(pawn) != nullptr;
}

bool EnsureHooks() {
	if (!Server::Resolve()) {
		Say("not available: %s", Server::ResolveError());
		return false;
	}
	if (Server::HooksInstalled()) return true;
	Server::Hooks hooks;
	hooks.botBuildCmd = OnBotBuildCmd;
	hooks.commandRan = OnCommandRan;
	hooks.skipBotThink = OnSkipBotThink;
	hooks.allowDamage = OnAllowDamage;
	if (!Server::InstallHooks(hooks)) {
		Say("could not hook the server: %s", Server::ResolveError());
		return false;
	}
	return true;
}

// A scene belongs to one map. Arriving on another brings back what was last made there.
void EnsureSceneForMap() {
	const std::string map = CurrentMap();
	if (map.empty() || map == g.lastMap) return;
	const bool changed = !g.lastMap.empty();
	g.lastMap = map;
	g.setupDone = false;
	if (changed) {
		g.phase = Phase::Idle;
		g.rec = RecordingState{};
		g.actors.clear();
		g.scene = Scene{};
		g_live.clear();
		g_spawnChecks.clear();
		SyncHookAtomics();
		BumpSceneRev();
	}
	if (g.scene.tracks.empty() && g.scene.objects.empty()) {
		Scene saved;
		if (LoadScene("_last", saved)) {
			g.scene = std::move(saved);
			BumpSceneRev();
		}
	}
	if (g.scene.map.empty()) g.scene.map = map;
	// The autosave may hold takes the scene file does not. Compared as this version writes them, so a file
	// from an older one is not a change.
	Scene file;
	g.sceneSaved = LoadScene("scene", file);
	g.sceneDirty = !g.sceneSaved || SerializeScene(file) != SerializeScene(g.scene);
}

// Something a Load would lose.
bool Unsaved() { return g.sceneDirty && (!g.scene.tracks.empty() || !g.scene.objects.empty()); }

// Private matches only. A demo has no server here, and anything online has none we own.
bool CanUseHere(bool quiet = false) {
	if (PlayingDemo()) {
		if (!quiet) Say("takes work in a private match, not in demo playback");
		return false;
	}
	if (CurrentMap().empty() || !Server::Active()) {
		if (!quiet) Say("start a private match first");
		return false;
	}
	return true;
}

void DoRecord(const char *name) {
	if (!CanUseHere() || !EnsureHooks()) return;
	EnsureSceneForMap();
	if (g.rec.active) {
		Say("already recording %s", g.rec.track.name.c_str());
		return;
	}
	// A take is played: the menu goes away with the mouse and the Scene Editor's camera, whether Record
	// was pressed in the menu or F6 was. Behind either of them the player could not aim or see.
	if (SceneEditor::Enabled()) SceneEditor::SetEnabled(false);
	if (NativeUi_LiveUp()) NativeUi_Close();
	ApplySetup();
	// Buying is part of a take, and nothing here starts a new round to hand out mp_startmoney.
	if (void *host = Server::HostController()) Server::SetMoney(host, 65535);
	g.rec = RecordingState{};
	g.rec.track.name = (name && *name) ? name : NextTakeName(g.scene.tracks);
	g.scene.map = CurrentMap();
	// The player stays exactly where they are. Takes already recorded start over with this one, so
	// they line up. Bots go to their own start points, which is why the player walks to the area first.
	g.rec.armed = true;
	BeginPass();
}

void DoStopRecording() {
	if (g.rec.active || g.rec.armed) FinishRecording();
}

void DoPlay() {
	if (!CanUseHere() || !EnsureHooks()) return;
	EnsureSceneForMap();
	if (g.scene.tracks.empty()) {
		// A round never ends by itself once takes are set up, so nothing else would revive the player.
		if (g.setupDone) ApplyPendingTeamSwitch();
		if (g.setupDone && BringBackTheDead()) Say("You are back. Press Record for a take.");
		else Say("nothing to play yet: record a take first");
		return;
	}
	g.passes = 0;
	BeginPass();
}

void DoStop() {
	// A "Record demo" that never reached its pass is called off with it, or the next plain Play
	// would start recording a demo nobody asked for.
	g.demoPending = false;
	if (g.rec.active || g.rec.armed) {
		DoStopRecording();
		return;
	}
	g.phase = Phase::Idle;
	StopDemoIfAny();
	Say("Stopped. Bots stay where they are, and Play starts over.");
}

// The follower that was added too early for a free spot gets one, beside the player as they stand now.
void PlaceLateFollower(void *hostPawn) {
	const std::string name = std::move(g.besideWhenLoaded);
	g.besideWhenLoaded.clear();
	float pos[3], vel[3], pitch = 0.f, yaw = 0.f, spot[3];
	if (!hostPawn || !Server::Pose(hostPawn, pos, vel)) return;
	Server::EyeAngles(hostPawn, pitch, yaw);
	if (!SpotBeside(pos, yaw, spot)) return;
	for (Track &t : g.scene.tracks) {
		if (t.name != name) continue;
		for (TickSample &s : t.ticks) std::memcpy(s.pos, spot, sizeof(s.pos));
		Autosave();
		return;
	}
}

void PumpActors(int frameTick) {
	for (Actor &a : g.actors) {
		void *pawn = ActorPawn(a);
		a.pawn = pawn;
		if (!pawn) continue;
		const bool alive = Server::Alive(pawn);
		if (a.wasAlive && !alive) ++a.deaths;
		a.wasAlive = alive;
		if (!alive || !a.started || a.track < 0 || a.track >= int(g.scene.tracks.size())) continue;
		const Track &t = g.scene.tracks[a.track];
		Server::ListWeapons(pawn, a.weaponScratch);
		for (void *w : a.weaponScratch) {
			const uint32_t handle = Server::HandleOf(w);
			if (std::find(a.heldWeapons.begin(), a.heldWeapons.end(), handle) == a.heldWeapons.end()) a.heldWeapons.push_back(handle);
		}
		// What the player picked up or bought in this take. Commands do not carry those, so the bot
		// is handed them at the same moment. Thrown grenades leave by themselves.
		const int local = frameTick - t.delayTicks;
		while (a.nextInventory < t.inventory.size() && int(t.inventory[a.nextInventory].tick) <= local) {
			const InventoryEvent &e = t.inventory[a.nextInventory++];
			if (e.added && e.name < t.names.size()) {
				const std::string &weapon = SwappedWeapon(t, t.names[e.name]);
				if (!Server::FindWeapon(pawn, weapon.c_str())) {
					void *item = Server::Give(pawn, weapon.c_str(), false);
					MvmDebugLog_Linef("takes.give", "track=%s tick=%d weapon=%s item=%p", t.name.c_str(), local, weapon.c_str(), item);
					StampIdentity(t, a, pawn);
				}
			}
		}
	}
}

} // namespace

bool Recording() { return g.rec.active; }

bool PrivateMatch() { return CanUseHere(true); }

bool PlayerInNoclip() {
	if (!CanUseHere(true)) return false;
	return Server::InNoclip(Server::HostController());
}

bool JoinedMatch() {
	static bool s_joined = false;
	if (!WorldReady() || !PrivateMatch()) return s_joined = false;
	if (s_joined) return true;
	void *host = Server::HostController();
	const bool picked = host && Server::Team(host) != 0;
	// CS2 needs a moment after the pick to start the line-up shot, so a settled second decides.
	static unsigned long long s_since = 0;
	const unsigned long long now = GetTickCount64();
	if (!picked || Server::TeamIntro() || !s_since) s_since = now;
	return s_joined = picked && now - s_since >= 1000;
}

std::atomic<int> g_pendingKey{0};
std::atomic<bool> g_keyRepeat{false}; // the WM_KEYDOWN being handled is an auto-repeat (NoteKeyRepeat)

bool HandleKey(unsigned vkey, bool down) {
	constexpr unsigned kF6 = 0x75, kF7 = 0x76;
	if (vkey != kF6 && vkey != kF7) return false;
	if (PlayingDemo() || CurrentMap().empty() || !Server::Active()) return false;
	// One action per press. Windows repeats WM_KEYDOWN while a key is held, and each repeat used to
	// count as a new press: holding F6 started, dropped and restarted the recording over and over.
	// The repeat comes from the key message itself (NoteKeyRepeat), not from a held flag cleared on
	// the release: a release that arrives while the pause menu or the ReShade overlay owns the input
	// never reaches this function, and a flag left set would swallow every later press.
	if (down && !g_keyRepeat.load(std::memory_order_relaxed)) g_pendingKey.store(int(vkey), std::memory_order_relaxed);
	return true;
}

void NoteKeyRepeat(bool repeat) { g_keyRepeat.store(repeat, std::memory_order_relaxed); }

HudStatus GetHudStatus() {
	using K = HudStatus::Kind;
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	HudStatus st;
	if (PlayingDemo()) return st;
	const float rate = g.scene.tickRate > 0 ? g.scene.tickRate : 64.0f;
	auto secs = [](float seconds) { return (std::max)(0, int(seconds)); };
	if (g.rec.active) {
		st.kind = K::Recording;
		st.elapsedSec = secs(g.rec.track.ticks.size() / rate);
		return st;
	}
	if (g.phase == Phase::WaitBots) { st.kind = K::AddingBots; return st; }
	if (g.phase == Phase::WaitSpawn) { st.kind = K::GettingReady; return st; }
	// Rounds do not end once takes are set up, so being dead would otherwise look like being stuck.
	if (g.setupDone && (g.phase == Phase::Idle || g.phase == Phase::Finished)) {
		void *host = Server::HostController();
		void *pawn = host ? Server::PawnOf(host) : nullptr;
		if (host && Server::Team(host) >= 2 && !(pawn && Server::Alive(pawn))) {
			st.kind = g.scene.tracks.empty() ? K::Dead : K::DeadPlays;
			return st;
		}
	}
	if (g.phase == Phase::Running) {
		const int length = SceneLengthTicks(g.scene);
		st.kind = g.demoRecording ? K::DemoRecording : K::Playing;
		// A scene with bots that follow someone runs until it is stopped: a clock with no end.
		bool open = false;
		for (const Track &t : g.scene.tracks) open = open || (t.enabled && OpenEnded(t));
		const bool ends = length > 0 && (!open || g.demoRecording || g.loop);
		const int elapsed = Server::TickCount() - g.sceneStartTick;
		st.elapsedSec = secs((ends ? (std::min)(elapsed, length) : elapsed) / rate);
		st.lengthSec = ends ? secs(length / rate) : -1;
		return st;
	}
	return st;
}

uint8_t ClassifyServerWeapon(void *weapon) {
	const char *cls = weapon ? Server::ClassNameOf(weapon) : nullptr;
	if (!cls || !cls[0]) return 0; // WeaponClass::None
	if (std::strstr(cls, "knife") || std::strstr(cls, "bayonet") || 0 == strcmp(cls, "weapon_c4") || 0 == strcmp(cls, "weapon_taser"))
		return 0; // None
	if (0 == strcmp(cls, "weapon_hegrenade") || 0 == strcmp(cls, "weapon_flashbang") ||
	    0 == strcmp(cls, "weapon_smokegrenade") || 0 == strcmp(cls, "weapon_molotov") ||
	    0 == strcmp(cls, "weapon_incgrenade") || 0 == strcmp(cls, "weapon_decoy"))
		return 3; // Grenade
	if (0 == strcmp(cls, "weapon_deagle") || 0 == strcmp(cls, "weapon_glock") ||
	    0 == strcmp(cls, "weapon_usp_silencer") || 0 == strcmp(cls, "weapon_hkp2000") ||
	    0 == strcmp(cls, "weapon_p250") || 0 == strcmp(cls, "weapon_elite") ||
	    0 == strcmp(cls, "weapon_fiveseven") || 0 == strcmp(cls, "weapon_tec9") ||
	    0 == strcmp(cls, "weapon_cz75a") || 0 == strcmp(cls, "weapon_revolver"))
		return 2; // Pistol
	return 1; // Rifle
}

// The animations a take was recorded with, for the demo that is playing.
void UpdateCompanion(bool demo) {
	const std::wstring path = demo ? PlayingDemoPath() : std::wstring();
	if (path == g.companionFor) return;
	g.companionFor = path;
	const std::string stem = path.empty() ? std::string() : std::filesystem::path(path).stem().u8string();
	if (stem.empty() || !ActorAnim::LoadCompanionForDemo(stem)) ActorAnim::ClearCompanion();
}

void RunMainThreadFrame() {
	RunHudFrame();
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	FlushSettingsIfDue(false);
	const bool here = CanUseHere(true), demo = !here && PlayingDemo();
	static bool s_demo = false;
	const bool afterDemo = s_demo;
	s_demo = demo;
	if (here) {
		ActorAnim::Preload();
		// A free camera left on in a demo would hold the view at its old spot in the new match.
		// The match can follow the demo's last frame directly.
		if ((!g.wasInWorld || afterDemo) && CameraBridge_GetFreeCamEnabled()) {
			CameraBridge_SetFreeCamEnabled(false);
			MvmDebugLog_Linef("takes.view", "free camera off: a private match started");
		}
		g.wasInWorld = true;
	} else {
		g.thirdPerson = g.thirdPersonByPlay = false; // the engine starts every map in the player's own eyes
		if (demo) {
			g.wasInWorld = true;
		} else if (g.wasInWorld) {
			g.wasInWorld = false;
			FlushSettingsIfDue(true);
			ActorAnim::LeaveMap();
		}
	}
	UpdateCompanion(demo);
	const bool walk = AlyxWalkOn() && (here || (demo && (g.walkInAnyDemo || ActorAnim::CompanionLoaded())));
	ActorAnim::SetLegs(walk);
	if (walk || (g.phase == Phase::Running && std::any_of(g.scene.tracks.begin(), g.scene.tracks.end(), [](const Track &t) {
		    return t.enabled && t.follow.kind != ActorTarget::Kind::None;
	    })))
		Environment::MapCollisionGrid_Pump(); // the ground under the feet, and NothingBetween

	if (ActorAnim::LocalActive() && Server::Resolve() && Server::Active()) {
		void *hostCtrl = Server::HostController();
		void *hostPawn = hostCtrl ? Server::PawnOf(hostCtrl) : nullptr;
		float hp[3] = {}, hv[3] = {};
		bool havePose = false;
		if (hostPawn) {
			ActorAnim::SetLocalEquippedWeaponClass(ClassifyServerWeapon(Server::ActiveWeapon(hostPawn)));
			float pitch = 0.f, yaw = 0.f;
			havePose = Server::Pose(hostPawn, hp, hv);
			Server::EyeAngles(hostPawn, pitch, yaw);
			const float rad = yaw * 0.0174532925f;
			const float fx = std::cos(rad), fy = std::sin(rad);
			ActorAnim::SetLocalSpeed(Length2(hv[0], hv[1]));

			// Drive world-space HL:A root motion (e.g. explosion stagger/dodge) into the physics pawn
			// when a non-locomotion root-motion clip plays and the user isn't actively steering faster.
			float rmLocal[2] = {};
			if (havePose && ActorAnim::SampleLocalRootVelocity(rmLocal) &&
			    (hv[0] * hv[0] + hv[1] * hv[1] < 2500.f)) {
				const float wx = rmLocal[0] * fx - rmLocal[1] * fy;
				const float wy = rmLocal[0] * fy + rmLocal[1] * fx;
				const float rootVel[3] = {wx, wy, hv[2]};
				Server::Teleport(hostPawn, nullptr, nullptr, rootVel);
			}
		}
		const float wantMaxF = ActorAnim::DesiredLocalMaxSpeed();
		if (wantMaxF > 0.f) {
			const int wantMax = int(std::round(wantMaxF));
			if (g.appliedMaxSpeed < 0 || std::abs(wantMax - g.appliedMaxSpeed) >= 2) ApplyMaxSpeed(wantMax);
		} else {
			RestoreMaxSpeed();
		}
	} else {
		RestoreMaxSpeed();
	}
	// GOTV is what records every player at full rate, and its master only starts with a map. So it
	// is asked for on the first frame, before any private match or workshop map loads. It costs a
	// spectator slot on a local server and does nothing for demo playback.
	static bool gotvAsked = false;
	if (!gotvAsked && g_pEngineToClient) {
		gotvAsked = true;
		Exec("tv_enable 1");
		Exec("tv_autorecord 0");
	}
	const int key = g_pendingKey.exchange(0, std::memory_order_relaxed);
	if (key == 0x75) {
		if (g.rec.active || g.rec.armed) DoStop();
		else DoRecord("");
	} else if (key == 0x76) {
		// Pressed again after a take ended by itself, it plays from the start.
		if (g.rec.active || g.rec.armed || (g.phase != Phase::Idle && g.phase != Phase::Finished)) DoStop();
		else DoPlay();
	}
	// Solid props are the one thing that wants this pump with no take in sight, so they get a cheap
	// test here: a demo or a match without them returns straight away.
	const bool solid = !demo && Props_AnySolid();
	if (g.phase == Phase::Idle && !g.setupDone && !g.rec.active && !g.rec.armed && g_spawnChecks.empty() && !solid && g_live.empty() && !g.recoilApplied && g.recoilRandom == 100 && !g.scrubPreviewActive) return;
	if (!here) {
		// The map or the match went away under us.
		g.rec = RecordingState{};
		g.actors.clear();
		g.phase = Phase::Idle;
		g.setupDone = false;
		g.demoRecording = false;
		g.demoPending = false;
		g_spawnChecks.clear();
		g_live.clear();
		// Left in place, the pass went on for the animations: a demo opened next had its players posed by it.
		ActorAnim::ClearPerformers();
		SyncHookAtomics();
		return;
	}
	PumpSpawnChecks();
	const int tick = Server::TickCount();
	// A few times a second is plenty for things a person changes by hand.
	if (tick < g.housekeepingTick || tick - g.housekeepingTick >= 20) {
		g.housekeepingTick = tick;
		EnsureSceneForMap();
		ApplyPendingTeamSwitch();
		RestoreMissingWorld();
		SyncSolidProps();
		ApplyRecoilRandomness();
	}
	void *host = Server::HostController();
	void *hostPawn = host ? Server::PawnOf(host) : nullptr;
	if (g.rec.active) {
		// The pawn can be replaced under a recording (a respawn); dying ends the take where it is.
		if (!hostPawn || !Server::Alive(hostPawn)) {
			Say("you died: take ends here");
			FinishRecording();
			return;
		}
		g.rec.pawn = hostPawn;
	}
	switch (g.phase) {
	case Phase::WaitBots: {
		const int missing = AssignBots();
		if (missing == 0) {
			WaitForSpawns();
		} else if (tick - g.phaseStartTick > 64 * 8) {
			Say("could not add %d bot%s (is the server full?)", missing, missing == 1 ? "" : "s");
			g.phase = Phase::Idle;
			g.rec.armed = false;
			g.demoPending = false;
		}
		break;
	}
	case Phase::WaitSpawn: {
		// Still on the team screen, where a match with nobody on a team also sits in freeze time for
		// good. The game can ignore this while it is loading, so it is sent again.
		if (g.rec.armed && host && Server::Team(host) < 2 && tick - g.lastJoinTick >= 64) {
			g.lastJoinTick = tick;
			Exec("jointeam 3");
		}
		// Warmup ending restarts the round, which moves everyone. Nothing starts until that has passed.
		if (Server::MatchSettling()) {
			Server::HurryMatch();
			if (tick - g.phaseStartTick <= 64 * 30) break;
			Say("the match stayed in warmup, starting anyway");
		}
		// A bot from the old match may have been kicked under its assignment.
		if (AssignBots() > 0) {
			RequestMissingBots();
			g.phase = Phase::WaitBots;
			g.phaseStartTick = tick;
			break;
		}
		if (tick - g.lastRespawnTick >= 16 && BringBackTheDead()) g.lastRespawnTick = tick;
		bool ready = tick - g.lastRespawnTick >= 4; // the game hands out its own weapons right after a spawn
		for (const Actor &a : g.actors) {
			void *pawn = ActorPawn(a);
			ready = ready && pawn && Server::Alive(pawn);
		}
		if (g.rec.armed) ready = ready && hostPawn && Server::Alive(hostPawn);
		if (!g.besideWhenLoaded.empty()) {
			Environment::MapCollisionGrid_Pump();
			if (Environment::MapCollisionGrid_Ready()) PlaceLateFollower(hostPawn);
			else ready = false; // the ten seconds below are the most it waits
		}
		if (ready || tick - g.phaseStartTick > 64 * 10) {
			g.besideWhenLoaded.clear();
			StartScene();
		}
		break;
	}
	case Phase::Running: {
		const int sceneTick = tick - g.sceneStartTick;
		const float rate = g.scene.tickRate > 0 ? g.scene.tickRate : 64.0f;
		ActorAnim::SetSceneElapsed(double(sceneTick) / double(rate), true);
		PumpActors(sceneTick);
		if (g.rec.active) break; // a take being recorded sets the length
		const int length = SceneLengthTicks(g.scene);
		// A loop or a demo holds the last moment for a beat. A plain pass is over when it is over.
		if (g.demoRecording && g.demoStopAtEnd && length > 0 && sceneTick >= length + g.tailTicks) {
			StopDemoIfAny();
			g.phase = Phase::Finished;
			break;
		}
		if (g.demoRecording) break;
		// Hold only while at least one enabled take is a placed actor looping an animation. A scene with
		// every take turned off has no length and finishes like any other.
		bool allLoopingPlaced = !g.scene.tracks.empty();
		bool anyEnabled = false, anyOpenEnded = false;
		for (const Track &t : g.scene.tracks) {
			if (!t.enabled) continue;
			anyEnabled = true;
			anyOpenEnded = anyOpenEnded || OpenEnded(t);
			if (!t.placedActor || t.animCues.empty() || !t.animCues[0].loop) allLoopingPlaced = false;
		}
		if (allLoopingPlaced && anyEnabled) break;
		if (g.loop && length > 0) {
			if (sceneTick >= length + g.tailTicks) BeginPass();
		} else if (!anyOpenEnded && sceneTick >= length) { // a bot that follows goes on until Stop
			g.phase = Phase::Finished;
			Say("Finished. Bots stay where their takes ended, and Play starts over.");
		}
		break;
	}
	case Phase::Finished:
	case Phase::Idle:
		if (g.scrubPreviewActive) {
			const float rate = g.scene.tickRate > 0 ? g.scene.tickRate : 64.0f;
			const uint64_t rev = g_sceneRev.load(std::memory_order_relaxed);
			if (g.syncedPerformersRev != rev || g.syncedPerformersActors != g.actors.size()) {
				SyncPerformersFromScene();
			}
			ActorAnim::SetSceneElapsed(double(std::max(0, g.scrubPreviewTick)) / double(rate), true);
			for (Actor &a : g.actors) {
				void *pawn = ActorPawn(a);
				a.pawn = pawn;
				if (!pawn || !Server::Alive(pawn) || a.track < 0 || a.track >= int(g.scene.tracks.size())) continue;
				const Track &t = g.scene.tracks[a.track];
				if (!t.enabled || t.ticks.empty()) continue;
				const TrackFrame f = FrameForSceneTick(t, g.scrubPreviewTick);
				const int index = f.kind == FrameKind::BeforeStart ? 0 : f.index;
				const TickSample &sample = t.ticks[index];
				float pos[3], vel[3], yaw = sample.yaw;
				TransformTrackTick(t, index, pos, vel, yaw);
				yaw = WrapAngleDeg(yaw + BendTurn(t, index));
				float curPos[3] = {}, curVel[3] = {};
				float curPitch = 0.f, curYaw = 0.f;
				const bool haveCur = Server::Pose(pawn, curPos, curVel);
				Server::EyeAngles(pawn, curPitch, curYaw);
				if (!haveCur || Distance3(curPos, pos) > 0.1f || std::fabs(WrapAngleDeg(curYaw - yaw)) > 0.5f) {
					const float ang[3] = {sample.pitch, yaw, 0.f};
					const float still[3] = {0.f, 0.f, 0.f};
					Server::Teleport(pawn, pos, ang, still);
				}
				a.lastPitch = sample.pitch;
				a.lastYaw = yaw;
			}
		} else {
			ActorAnim::SetSceneElapsed(0.0, false);
		}
		PumpActors(g.scrubPreviewActive ? g.scrubPreviewTick : 0);
		break;
	}
}

namespace {

// A placed actor holds what its animation was posed for, and walks where its animation walks.
void ConfigureActorForClip(Track &t, const std::string &clipId, const float pos[3], float yawDeg, float tickRate) {
	const auto *clip = ActorAnim::GetLibrary().Find(clipId);
	if (!clip) return;
	const char *weapon = "weapon_ak47";
	if (0 != _stricmp(g.animWeapon.c_str(), "auto") && 0 != _stricmp(g.animWeapon.c_str(), "keep") &&
	    0 == strncmp(g.animWeapon.c_str(), "weapon_", 7))
		weapon = g.animWeapon.c_str();
	else if (clip->weaponClass == 3) weapon = "weapon_hegrenade";
	else if (clip->weaponClass == 2) weapon = "weapon_deagle";
	else if (clip->weaponClass == 0) weapon = "weapon_knife";
	t.names.clear();
	const uint16_t wi = InternName(t.names, weapon);
	t.startWeapons.assign(1, wi);
	t.inventory.clear();
	const ActorAnim::Cue &c = t.animCues.empty() ? ActorAnim::Cue() : t.animCues[0];
	const double yaw = double(yawDeg) * 0.017453292519943295;
	const double cs = std::cos(yaw), sn = std::sin(yaw);
	for (size_t k = 0; k < t.ticks.size(); ++k) {
		TickSample &s = t.ticks[k];
		s.activeWeapon = wi;
		float off[2] = {0.f, 0.f}, next[2] = {0.f, 0.f};
		if (clip->rootSpeed > 1.f && !t.animCues.empty()) {
			ActorAnim::RootMotionOffset(*clip, c, double(k) / double(tickRate), off);
			ActorAnim::RootMotionOffset(*clip, c, double(k + 1) / double(tickRate), next);
		}
		s.pos[0] = pos[0] + float(off[0] * cs - off[1] * sn);
		s.pos[1] = pos[1] + float(off[0] * sn + off[1] * cs);
		s.pos[2] = pos[2];
		s.vel[0] = float((next[0] - off[0]) * cs - (next[1] - off[1]) * sn) * tickRate;
		s.vel[1] = float((next[0] - off[0]) * sn + (next[1] - off[1]) * cs) * tickRate;
		s.vel[2] = 0.f;
		s.yaw = float(yawDeg);
	}
}

// The Alyx clips are posed with the hands on a rifle. Playing one on the player equips a gun that
// matches, so the hands meet it: the clip's own weapon in Auto, or the one picked in the picker.
void EquipForClip(const std::string &clipId) {
	if (0 == _stricmp(g.animWeapon.c_str(), "keep")) return;
	const auto *clip = ActorAnim::GetLibrary().Find(clipId);
	if (!clip) return;
	// Walks and stances only take the legs: whatever is in the hands stays there.
	if (ActorAnim::IsDirectionalClip(clip->id) || clip->category == uint8_t(ActorAnim::Category::Idle) ||
	    clip->category == uint8_t(ActorAnim::Category::Crouch))
		return;
	const char *weapon = "weapon_ak47";
	int slot = 1;
	if (0 == _stricmp(g.animWeapon.c_str(), "auto")) {
		switch (clip->weaponClass) {
		case 3: weapon = "weapon_hegrenade"; slot = 4; break;
		case 2: weapon = "weapon_deagle"; slot = 2; break;
		case 0: weapon = nullptr; slot = 3; break; // hands free: the knife
		default: break;
		}
	} else {
		weapon = g.animWeapon.c_str();
		slot = SlotForWeapon(weapon);
	}
	Exec("mirv_cvar_unlock_sv_cheats");
	Exec("sv_cheats 1");
	bool alreadyHas = false;
	if (weapon) {
		void *host = Server::HostController();
		void *pawn = host ? Server::PawnOf(host) : nullptr;
		if (pawn) {
			std::vector<void *> held;
			Server::ListWeapons(pawn, held);
			for (void *w : held) {
				if (const char *cn = Server::ClassNameOf(w)) {
					if (0 == _stricmp(cn, weapon)) {
						alreadyHas = true;
						break;
					}
				}
			}
		}
	}
	if (weapon && !alreadyHas && g.animGiven != weapon) {
		Execf("give %s", weapon);
		g.animGiven = weapon;
	}
	Execf("slot%d", slot);
}

// Finds the 3D surface under the player/camera crosshair so "Place actor here" drops the bot
// right where you're looking instead of on top of your own feet.
bool ResolveLookPlacePose(void *pawn, float outPos[3], float &outPitch, float &outYaw, bool &usedRaycast) {
	usedRaycast = false;
	float pPos[3] = {}, pVel[3] = {};
	if (!Server::Pose(pawn, pPos, pVel)) return false;
	float pPitch = 0.f, pYaw = 0.f;
	Server::EyeAngles(pawn, pPitch, pYaw);

	double camOrg[3] = {}, camAng[3] = {}, camFov = 90.0;
	CameraBridge_GetCurrentCamera(camOrg, camAng, camFov);
	const bool validCam = std::isfinite(camOrg[0]) && std::isfinite(camOrg[1]) && std::isfinite(camOrg[2]) &&
	                      (std::fabs(camOrg[0]) + std::fabs(camOrg[1]) + std::fabs(camOrg[2]) > 1.0);
	const float pitchDeg = validCam ? float(camAng[0]) : pPitch;
	const float yawDeg = validCam ? float(camAng[1]) : pYaw;
	const Environment::Vec3 eye = validCam
	    ? Environment::Vec3{float(camOrg[0]), float(camOrg[1]), float(camOrg[2])}
	    : Environment::Vec3{pPos[0], pPos[1], pPos[2] + 64.f};

	constexpr float kDegToRad = 3.14159265358979323846f / 180.f;
	const float pr = pitchDeg * kDegToRad, yr = yawDeg * kDegToRad;
	const Environment::Vec3 fwd{std::cos(pr) * std::cos(yr), std::cos(pr) * std::sin(yr), -std::sin(pr)};

	Environment::MapCollisionGrid_Pump();
	Environment::SurfaceHit hit;
	if (Environment::MapCollisionRaycast(eye, fwd, 4096.f, hit)) {
		Environment::Vec3 placed = hit.position;
		if (hit.normal.z < 0.6f) {
			// Aimed at a wall/box side: step 24u into the open and drop to the floor below.
			const Environment::Vec3 pull{placed.x + hit.normal.x * 24.f, placed.y + hit.normal.y * 24.f, placed.z + 36.f};
			Environment::SurfaceHit floorHit;
			if (Environment::MapCollisionRaycast(pull, Environment::Vec3{0.f, 0.f, -1.f}, 512.f, floorHit))
				placed = floorHit.position;
			else
				placed = {pull.x, pull.y, pPos[2]};
		}
		outPos[0] = placed.x;
		outPos[1] = placed.y;
		outPos[2] = placed.z + 2.f;
		usedRaycast = true;
	} else {
		float distAhead = 160.f;
		if (fwd.z < -0.05f) {
			distAhead = std::clamp((pPos[2] - eye.z) / fwd.z, 64.f, 420.f);
			outPos[0] = eye.x + fwd.x * distAhead;
			outPos[1] = eye.y + fwd.y * distAhead;
			outPos[2] = pPos[2] + 2.f;
		} else {
			outPos[0] = pPos[0] + std::cos(yr) * distAhead;
			outPos[1] = pPos[1] + std::sin(yr) * distAhead;
			outPos[2] = pPos[2] + 2.f;
		}
		Environment::SurfaceHit floorHit;
		if (Environment::MapCollisionRaycast(Environment::Vec3{outPos[0], outPos[1], pPos[2] + 48.f},
		                                     Environment::Vec3{0.f, 0.f, -1.f}, 256.f, floorHit)) {
			outPos[2] = floorHit.position.z + 2.f;
			usedRaycast = true;
		}
	}
	outPitch = 0.f;
	outYaw = yawDeg + 180.f;
	return true;
}

// What the camera looks at, for "look at this spot".
bool SpotInView(float out[3]) {
	double org[3] = {}, ang[3] = {}, fov = 90.0;
	CameraBridge_GetCurrentCamera(org, ang, fov);
	constexpr float kDegToRad = 0.017453292519943295f;
	const float pitch = float(ang[0]) * kDegToRad, yaw = float(ang[1]) * kDegToRad;
	const Environment::Vec3 eye{float(org[0]), float(org[1]), float(org[2])};
	const Environment::Vec3 fwd{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), -std::sin(pitch)};
	Environment::MapCollisionGrid_Pump();
	Environment::SurfaceHit hit;
	const Environment::Vec3 at = Environment::MapCollisionRaycast(eye, fwd, 8192.f, hit) ? hit.position
	    : Environment::Vec3{eye.x + fwd.x * 2048.f, eye.y + fwd.y * 2048.f, eye.z + fwd.z * 2048.f};
	out[0] = at.x;
	out[1] = at.y;
	out[2] = at.z;
	return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

// A bot that follows you around with the guns you carry now. It starts beside you, a step back, on the
// side that is free.
void AddFollower() {
	if (!CanUseHere() || !EnsureHooks()) return;
	EnsureSceneForMap();
	void *host = Server::HostController();
	void *pawn = host ? Server::PawnOf(host) : nullptr;
	float pos[3] = {}, vel[3] = {}, pitch = 0.f, yaw = 0.f;
	if (!pawn || !Server::Alive(pawn) || !Server::Pose(pawn, pos, vel)) {
		Say("cannot add a bot: you must be alive in the round");
		return;
	}
	Server::EyeAngles(pawn, pitch, yaw);
	Environment::MapCollisionGrid_Pump();
	float start[3] = {pos[0], pos[1], pos[2]};
	// Pressed before the map's collision is in, no side can be found free and it would start inside you.
	const bool early = !SpotBeside(pos, yaw, start) && !Environment::MapCollisionGrid_Ready();
	Track t;
	t.name = NextTakeName(g.scene.tracks);
	t.team = uint8_t(Server::Team(host) == 2 ? 2 : 3);
	t.placedActor = true;
	t.health = 100;
	t.armor = Server::Armor(pawn);
	t.helmet = Server::HasHelmet(pawn) ? 1 : 0;
	t.agentModel = Server::ModelOf(pawn);
	std::vector<std::string> guns;
	WeaponClasses(pawn, guns);
	for (const std::string &w : guns) t.startWeapons.push_back(InternName(t.names, w));
	TickSample s;
	std::memcpy(s.pos, start, sizeof(s.pos));
	s.yaw = yaw;
	s.flags = kTickAlive;
	// It holds your gun, or your best one while you hold the bomb, a knife or a grenade.
	const auto rank = [](const std::string &w) { return w == "weapon_c4" || w == "weapon_taser" ? 5 : SlotForWeapon(w.c_str()); };
	void *active = Server::ActiveWeapon(pawn);
	std::string held = active ? Server::ClassNameOf(active) : "";
	if (held.empty() || rank(held) > 2)
		for (const std::string &w : guns)
			if (held.empty() || rank(w) < rank(held)) held = w;
	if (!held.empty()) s.activeWeapon = InternName(t.names, held);
	t.ticks.assign(64, s);
	t.follow.kind = ActorTarget::Kind::You;
	g.scene.tracks.push_back(std::move(t));
	Autosave();
	SyncPerformersFromScene();
	const std::string name = g.scene.tracks.back().name;
	if (early) g.besideWhenLoaded = name;
	if (!g.rec.active) DoPlay();
	Say("%s follows you until you press Stop", name.c_str());
}

} // namespace

void RunMainThreadPostFrame(bool panelOpen) {
	ActorAnim::RunPostFrame(panelOpen);
}

void RunMainThreadLateFrame(bool panelOpen) {
	ActorAnim::RunLateFrame(panelOpen);
}

namespace {

int ParseTrackIndex(const char *text) {
	const int n = atoi(text) - 1;
	return (n >= 0 && n < int(g.scene.tracks.size())) ? n : -1;
}

void PrintStatus() {
	Server::Resolve();
	advancedfx::Message("takes: %s | map '%s' | %d take%s, %d object%s | loop %s, drift limit %.0f\n",
	                    g.rec.active ? "RECORDING" : PhaseName(g.phase), CurrentMap().c_str(), int(g.scene.tracks.size()),
	                    g.scene.tracks.size() == 1 ? "" : "s", int(g.scene.objects.size()), g.scene.objects.size() == 1 ? "" : "s",
	                    g.loop ? "on" : "off", g.driftLimit);
	advancedfx::Message("  match: %s\n", Server::DescribeMatch().c_str());
	if (void *you = Server::HostController()) {
		void *pawn = Server::PawnOf(you);
		advancedfx::Message("  you: team %d, %s, pending %d%s\n", Server::Team(you), pawn ? (Server::Alive(pawn) ? "alive" : "dead") : "no pawn", Server::PendingTeam(you), Server::InNoclip(you) ? ", noclip" : "");
	}
	advancedfx::Message("  server: %s, hooks %s%s%s\n", Server::Active() ? "local" : "none", Server::HooksInstalled() ? "in" : "not in",
	                    *Server::ResolveError() ? ", problem: " : "", Server::ResolveError());
	if (g.rec.active) advancedfx::Message("  recording %s: %d ticks\n", g.rec.track.name.c_str(), int(g.rec.track.ticks.size()));
	if (g.phase == Phase::Running) {
		advancedfx::Message("  pass %d, scene tick %d of %d\n", g.passes, Server::TickCount() - g.sceneStartTick, SceneLengthTicks(g.scene));
	}
	for (size_t i = 0; i < g.scene.tracks.size(); ++i) {
		const Track &t = g.scene.tracks[i];
		const Actor *actor = nullptr;
		for (const Actor &a : g.actors)
			if (a.track == int(i)) actor = &a;
		advancedfx::Message("  %zu | %s | %s | %.1fs | %s%s", i + 1, t.name.c_str(), t.team == 2 ? "T" : "CT", t.ticks.size() / g.scene.tickRate,
		                    t.enabled ? "on" : "off", t.holdFire ? ", holds fire" : "");
		if (actor) {
			float at[3] = {0, 0, 0}, vel[3];
			if (actor->pawn) Server::Pose(actor->pawn, at, vel);
			void *held = actor->pawn ? Server::ActiveWeapon(actor->pawn) : nullptr;
			advancedfx::Message(" | bot %s hp %d at (%.0f %.0f %.0f) holding %s clip %d, fed %d, drift now %.2f max %.2f, corrections %d, deaths %d", actor->pawn ? "in" : "gone",
			                    actor->pawn ? Server::Health(actor->pawn) : 0, at[0], at[1], at[2], held ? Server::ClassNameOf(held) : "nothing", Server::ClipOf(held), actor->fed, actor->lastDrift, actor->maxDrift, actor->corrections, actor->deaths);
		}
		advancedfx::Message("\n");
	}
	for (size_t i = 0; i < g.scene.objects.size(); ++i) {
		const SceneObject &o = g.scene.objects[i];
		advancedfx::Message("  object %zu | %s | %s | %s | (%.0f %.0f %.0f)\n", i + 1, o.name.c_str(), o.model.c_str(), o.solid ? "solid" : "no collision",
		                    o.pos[0], o.pos[1], o.pos[2]);
	}
}

void PrintHelp(const char *cmd) {
	advancedfx::Message(
		"%s takes record [name]  - start recording yourself (bots already recorded play along)\n"
		"%s takes stop           - end the recording, or stop playing\n"
		"%s takes play           - play every take once as bots, from wherever you are; the dead come back\n"
		"%s takes loop on|off    - play again after the last take ends (off by default)\n"
		"%s takes status         - what is happening, and how close each bot stays to its take\n"
		"%s takes delete <n> | enable <n> on|off | clear\n"
		"%s takes team <n> t|ct | name <n> <text> | holdfire <n> on|off | delay <n> <seconds>\n"
		"%s takes model <n> <characters/models/.../x.vmdl>\n"
		"%s takes weapon <n> <weapon_ak47> <weapon_m4a1>  - hold another gun in that take\n"
		"%s takes look <n> off|you|take <m>|here  - aim at you, at another bot, or at what you look at now\n"
		"%s takes walk <n> off|you|take <m>       - follow you or another bot instead of the recorded walk\n"
		"%s takes distance <n> <units>            - how far behind it follows\n"
		"%s takes straighten <n>                  - undo every change made to its walk\n"
		"%s takes actor follow                    - add a bot that follows you\n"
		"%s takes paths on|off                    - show where the bots walk, in the world\n"
		"%s takes object add <model.vmdl> [nosolid] [scale] | move <n> x y z | remove <n> | list | clear\n"
		"%s takes follow auto|on|off - hold bots to the recorded path (auto: only takes with a swapped gun)\n"
		"%s takes drift <units>  - snap a bot back when it strays this far (0 = never, the default)\n"
		"%s takes nospread on|off | recoilrandom <0-100>\n"
		"%s takes botspread <0-3000> - how far off your way the bots that follow may go on their own routes (1000)\n"
		"%s takes botdamage on|off -whether bots that follow hurt others, and can be hurt by more than you (off)\n"
		"%s takes demo [name]    - play one pass from the start and record it to a demo\n"
		"%s takes save <name> | load <name>\n",
		cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd);
}

void AddObjectAtCrosshair(const char *model, bool solid, float scale) {
	void *host = Server::HostController();
	void *pawn = host ? Server::PawnOf(host) : nullptr;
	float pos[3] = {0, 0, 0}, vel[3];
	if (!pawn || !Server::Pose(pawn, pos, vel)) {
		Say("you need to be alive to place something");
		return;
	}
	SceneObject o;
	o.model = model;
	o.solid = solid;
	o.scale = scale;
	// Far enough ahead that a big model does not swallow the player, on the floor they stand on.
	float pitch = 0, yaw = 0;
	Server::EyeAngles(pawn, pitch, yaw);
	const float rad = yaw * 3.14159265f / 180.0f;
	o.pos[0] = pos[0] + std::cos(rad) * 160.0f;
	o.pos[1] = pos[1] + std::sin(rad) * 160.0f;
	o.pos[2] = pos[2];
	o.ang[1] = yaw + 180.0f;
	char name[64];
	for (int n = int(g.scene.objects.size()) + 1;; ++n) {
		snprintf(name, sizeof(name), "mvm_obj_%d", n);
		bool used = false;
		for (const SceneObject &x : g.scene.objects) used = used || x.name == name;
		if (!used) break;
	}
	o.name = name;
	g.scene.objects.push_back(o);
	g.scene.map = CurrentMap();
	SpawnWorld(FromObject(o));
	Autosave();
	Say("placed %s", o.name.c_str());
}

} // namespace

void RunCommand(int argc, advancedfx::ICommandArgs *args, const char *cmd) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	const char *sub = argc >= 3 ? args->ArgV(2) : "status";
	auto arg = [&](int i) { return i < argc ? args->ArgV(i) : ""; };
	LoadSettings();

	if (0 == _stricmp(sub, "status")) {
		PrintStatus();
	} else if (0 == _stricmp(sub, "help")) {
		PrintHelp(cmd);
	} else if (0 == _stricmp(sub, "record")) {
		DoRecord(arg(3));
	} else if (0 == _stricmp(sub, "stop")) {
		DoStop();
	} else if (0 == _stricmp(sub, "play")) {
		DoPlay();
	} else if (0 == _stricmp(sub, "loop")) {
		g.loop = 0 != _stricmp(arg(3), "off");
		SaveSettings();
		Say("loop %s", g.loop ? "on" : "off");
	} else if (0 == _stricmp(sub, "follow")) {
		const char *mode = arg(3);
		g.follow = 0 == _stricmp(mode, "on") ? FollowMode::On : 0 == _stricmp(mode, "off") ? FollowMode::Off : FollowMode::Auto;
		SaveSettings();
		Say("stay on the path: %s", FollowName(g.follow));
	} else if (0 == _stricmp(sub, "paths")) {
		g.showPaths = 0 != _stricmp(arg(3), "off");
		SaveSettings();
		Say("walk paths %s", g.showPaths ? "shown" : "hidden");
	} else if (0 == _stricmp(sub, "botspread")) {
		g.companionSpread = std::clamp(atoi(arg(3)), 0, int(kSpreadMax));
		SaveSettings();
		if (g.companionSpread < int(kSpreadLeast)) Say("bots that follow stay near you");
		else Say("bots that follow go up to %d units off your way", g.companionSpread);
	} else if (0 == _stricmp(sub, "botdamage")) {
		g.companionDamage = 0 == _stricmp(arg(3), "on");
		SaveSettings();
		Say(g.companionDamage ? "bots that follow hurt and can be hurt by anyone" : "bots that follow hurt nobody; only you can hurt them");
	} else if (0 == _stricmp(sub, "nospread")) {
		g.noSpread = 0 != _stricmp(arg(3), "off");
		SaveSettings();
		Exec("mirv_cvar_unlock_sv_cheats");
		Exec("sv_cheats 1");
		Execf("weapon_accuracy_nospread %d", g.noSpread ? 1 : 0);
		Say("random spread %s", g.noSpread ? "off" : "on");
	} else if (0 == _stricmp(sub, "recoilrandom")) {
		g.recoilRandom = (std::max)(0, (std::min)(100, atoi(arg(3))));
		SaveSettings();
		if (CanUseHere(true)) ApplyRecoilRandomness();
		Say("recoil randomness %d%%", g.recoilRandom);
	} else if (0 == _stricmp(sub, "ents")) {
		// Development check: how many live entities have this in their class name.
		const char *needle = arg(3);
		int count = 0;
		for (int i = 0; i < 16384; ++i) {
			void *e = Server::EntityFromIndex(i);
			if (!e) continue;
			const char *name = Server::ClassNameOf(e);
			if (*needle ? nullptr != strstr(name, needle) : false) {
				++count;
				float pos[3] = {0, 0, 0}, vel[3];
				Server::Pose(e, pos, vel);
				advancedfx::Message("  %d %s (%.0f %.0f %.0f) owner-team %d\n", i, name, pos[0], pos[1], pos[2], Server::Team(e));
			}
		}
		advancedfx::Message("takes: %d live '%s'\n", count, needle);
	} else if (0 == _stricmp(sub, "trace")) {
		g.trace = 0 != _stricmp(arg(3), "off");
		SyncHookAtomics();
		Say("trace %s", g.trace ? "on" : "off");
	} else if (0 == _stricmp(sub, "drift")) {
		g.driftLimit = float(atof(arg(3)));
		Say("drift limit %.1f", g.driftLimit);
	} else if (0 == _stricmp(sub, "clear")) {
		// This map's scene first. A clear typed before the panel or a take ever touched this map
		// would otherwise find nothing loaded, leave the autosave where it is (Autosave only removes
		// it for a map it has read), and the scene would come back when CONFIG opened.
		EnsureSceneForMap();
		StopDemoIfAny();
		for (const SceneObject &o : g.scene.objects) RemoveLive(o.name); // no command could reach them afterwards
		g.scene = Scene{};
		g.actors.clear();
		g.phase = Phase::Idle;
		ActorAnim::ClearPerformers();
		SyncHookAtomics();
		// Before setup these are somebody's ordinary match bots, and rounds can still end: kicking them
		// would end this one.
		if (g.setupDone) KickExtraBots();
		Autosave();
		Say("scene cleared");
	} else if (0 == _stricmp(sub, "delete") || 0 == _stricmp(sub, "enable") || 0 == _stricmp(sub, "team") || 0 == _stricmp(sub, "name") ||
	           0 == _stricmp(sub, "holdfire") || 0 == _stricmp(sub, "delay") || 0 == _stricmp(sub, "model") || 0 == _stricmp(sub, "weapon") ||
	           0 == _stricmp(sub, "offset") || 0 == _stricmp(sub, "look") || 0 == _stricmp(sub, "walk") || 0 == _stricmp(sub, "distance") ||
	           0 == _stricmp(sub, "straighten")) {
		const int n = ParseTrackIndex(arg(3));
		if (n < 0) {
			Say("no take %s", arg(3));
			return;
		}
		Track &t = g.scene.tracks[n];
		if (0 == _stricmp(sub, "delete")) {
			const std::string name = t.name;
			// One owner for "a take went away": renumbers the actors, resets an emptied scene (an ordinary
			// match's bots are left alone before setup, see `clear`), re-syncs the performers and autosaves.
			DeleteTrack(n);
			Say("%s deleted", name.c_str());
		} else if (0 == _stricmp(sub, "enable")) {
			t.enabled = 0 != _stricmp(arg(4), "off");
		} else if (0 == _stricmp(sub, "team")) {
			t.team = 0 == _stricmp(arg(4), "t") ? 2 : 3;
			for (Actor &a : g.actors)
				if (a.track == n) a.track = -1;
		} else if (0 == _stricmp(sub, "name")) {
			if (!arg(4)[0]) {
				Say("usage: %s takes name <n> <text>", cmd);
				return;
			}
			const std::string name = UniqueTakeName(g.scene.tracks, arg(4), n);
			if (name != arg(4)) Say("another take is called %s, so this one is now %s", arg(4), name.c_str());
			RetargetTake(g.scene.tracks, t.name, name);
			t.name = name;
			for (const Actor &a : g.actors)
				if (a.track == n)
					if (void *c = Server::EntityFromHandle(a.controllerHandle)) Server::SetPlayerName(c, t.name.c_str());
		} else if (0 == _stricmp(sub, "holdfire")) {
			t.holdFire = 0 != _stricmp(arg(4), "off");
		} else if (0 == _stricmp(sub, "delay")) {
			t.delayTicks = int32_t(atof(arg(4)) * g.scene.tickRate);
		} else if (0 == _stricmp(sub, "model")) {
			t.agentModel = 0 == strcmp(arg(4), "-") ? "" : arg(4);
			for (const Actor &a : g.actors)
				if (a.track == n)
					if (void *pawn = ActorPawn(a)) ApplyAgentModel(t, a, pawn);
			Say("%s now wears %s", t.name.c_str(), t.agentModel.empty() ? "the model its bot joined with" : t.agentModel.c_str());
		} else if (0 == _stricmp(sub, "offset")) {
			t.offsetPos[0] = float(atof(arg(4)));
			t.offsetPos[1] = float(atof(arg(5)));
			t.offsetPos[2] = float(atof(arg(6)));
			if (argc > 7) t.offsetYaw = WrapAngleDeg(float(atof(arg(7))));
			Say("%s offset (%.1f %.1f %.1f) yaw %.1f", t.name.c_str(), t.offsetPos[0], t.offsetPos[1], t.offsetPos[2], t.offsetYaw);
		} else if (0 == _stricmp(sub, "look") || 0 == _stricmp(sub, "walk")) {
			const bool look = 0 == _stricmp(sub, "look");
			const char *what = arg(4);
			ActorTarget target;
			if (0 == _stricmp(what, "you")) {
				target.kind = ActorTarget::Kind::You;
			} else if (0 == _stricmp(what, "take")) {
				const int m = ParseTrackIndex(arg(5));
				if (m < 0 || m == n) {
					Say("no other take %s", arg(5));
					return;
				}
				target.kind = ActorTarget::Kind::Take;
				target.take = g.scene.tracks[m].name;
			} else if (look && 0 == _stricmp(what, "here")) {
				if (!SpotInView(target.spot)) {
					Say("nothing to look at there");
					return;
				}
				target.kind = ActorTarget::Kind::Spot;
			} else if (0 != _stricmp(what, "off")) {
				Say(look ? "usage: %s takes look <n> off|you|take <m>|here" : "usage: %s takes walk <n> off|you|take <m>", cmd);
				return;
			}
			(look ? t.lookAt : t.follow) = target;
			for (Actor &a : g.actors)
				if (a.track == n) a.trail = FollowState{}, a.companion = CompanionState{}, a.errand = Errand{};
			const char *who = target.kind == ActorTarget::Kind::You ? "you" : target.kind == ActorTarget::Kind::Spot ? "that spot" : target.take.c_str();
			if (target.kind == ActorTarget::Kind::None) Say(look ? "%s looks where you looked" : "%s walks where you walked", t.name.c_str());
			else Say(look ? "%s looks at %s" : "%s follows %s", t.name.c_str(), who);
		} else if (0 == _stricmp(sub, "distance")) {
			t.followDistance = std::clamp(float(atof(arg(4))), kFollowDistanceMin, kFollowDistanceMax);
			Say("%s follows %.0f units behind", t.name.c_str(), t.followDistance);
		} else if (0 == _stricmp(sub, "straighten")) {
			t.bends.clear();
			Say("%s walks where you walked", t.name.c_str());
		} else if (0 == _stricmp(sub, "weapon")) {
			const std::string from = arg(4), to = arg(5);
			t.weaponSwaps.erase(std::remove_if(t.weaponSwaps.begin(), t.weaponSwaps.end(), [&](const WeaponSwap &s) { return s.from == from; }),
			                    t.weaponSwaps.end());
			if (!to.empty() && to != "-" && from != to) t.weaponSwaps.push_back({from, to});
			Say("%s: %s plays as %s from the next pass", t.name.c_str(), from.c_str(), to.empty() ? from.c_str() : to.c_str());
		}
		Autosave();
	} else if (0 == _stricmp(sub, "object")) {
		const char *what = arg(3);
		if (0 == _stricmp(what, "add")) {
			if (!CanUseHere()) return;
			ApplySetup();
			bool solid = true;
			float scale = 1.0f;
			for (int i = 5; i < argc; ++i) {
				if (0 == _stricmp(arg(i), "nosolid")) solid = false;
				else if (atof(arg(i)) > 0) scale = float(atof(arg(i)));
			}
			AddObjectAtCrosshair(arg(4), solid, scale);
		} else if (0 == _stricmp(what, "move")) {
			const int n = atoi(arg(4)) - 1;
			if (n < 0 || n >= int(g.scene.objects.size())) {
				Say("no object %s", arg(4));
				return;
			}
			SceneObject &o = g.scene.objects[n];
			o.pos[0] = float(atof(arg(5)));
			o.pos[1] = float(atof(arg(6)));
			o.pos[2] = float(atof(arg(7)));
			if (argc > 8) o.ang[1] = float(atof(arg(8)));
			SpawnWorld(FromObject(o));
			Autosave();
		} else if (0 == _stricmp(what, "remove")) {
			const int n = atoi(arg(4)) - 1;
			if (n < 0 || n >= int(g.scene.objects.size())) {
				Say("no object %s", arg(4));
				return;
			}
			RemoveLive(g.scene.objects[n].name);
			g.scene.objects.erase(g.scene.objects.begin() + n);
			Autosave();
		} else if (0 == _stricmp(what, "clear")) {
			for (const SceneObject &o : g.scene.objects) RemoveLive(o.name);
			g.scene.objects.clear();
			Autosave();
		} else {
			PrintStatus();
		}
	} else if (0 == _stricmp(sub, "demo")) {
		if (!CanUseHere() || !EnsureHooks()) return;
		if (g.scene.tracks.empty()) {
			Say("nothing to play yet: record a take first");
			return;
		}
		if (!GotvRunning()) {
			// tv_enable only counts from the next map load.
			Exec("tv_enable 1");
			Say("demos need GOTV, which starts with a map: load this map again, then record the demo");
			return;
		}
		if (argc > 3) {
			g.demoName = arg(3);
		} else {
			char stamp[32];
			SYSTEMTIME now;
			GetLocalTime(&now);
			snprintf(stamp, sizeof(stamp), "%04d%02d%02d_%02d%02d%02d", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
			g.demoName = "takes_" + SafeFileName(CurrentMap()) + "_" + stamp;
		}
		g.demoPending = true;
		g.passes = 0;
		BeginPass();
		Say("demo starts with this pass");
	} else if (0 == _stricmp(sub, "thirdperson")) {
		const char *mode = argc > 3 ? arg(3) : "toggle";
		if (0 == _stricmp(mode, "on") || 0 == _stricmp(mode, "1")) g.thirdPerson = true;
		else if (0 == _stricmp(mode, "off") || 0 == _stricmp(mode, "0")) g.thirdPerson = false;
		else g.thirdPerson = !g.thirdPerson;
		g.thirdPersonByPlay = false;
		if (g.thirdPerson) {
			Exec("sv_cheats 1");
			Exec("thirdperson");
			// Zero cam_idealyaw so W always walks dead straight ahead; use Valve's shoulder offset 30 instead.
			Exec("cam_idealyaw 0");
			Exec("c_thirdpersonshoulder 1");
			Exec("c_thirdpersonshoulderoffset 30");
		} else {
			Exec("firstperson");
		}
		Say("third-person preview %s", g.thirdPerson ? "on" : "off");
	} else if (0 == _stricmp(sub, "actor")) {
		const char *what = argc > 3 ? arg(3) : "";
		if (0 == _stricmp(what, "place")) {
			if (!CanUseHere() || !EnsureHooks()) return;
			EnsureSceneForMap();
			void *host = Server::HostController();
			void *pawn = host ? Server::PawnOf(host) : nullptr;
			if (!pawn || !Server::Alive(pawn)) {
				Say("cannot place actor: you must be alive in the round");
				return;
			}
			bool atSelf = false, noPlay = false;
			int numArgEnd = argc;
			for (int i = 4; i < argc; ++i) {
				if (0 == _stricmp(arg(i), "atself")) { atSelf = true; numArgEnd = std::min(numArgEnd, i); }
				else if (0 == _stricmp(arg(i), "noplay")) { noPlay = true; numArgEnd = std::min(numArgEnd, i); }
			}
			float pos[3] = {}, vel[3] = {};
			float pitch = 0.f, yaw = 0.f;
			bool usedRaycast = false;
			if (atSelf) {
				Server::Pose(pawn, pos, vel);
				Server::EyeAngles(pawn, pitch, yaw);
			} else {
				ResolveLookPlacePose(pawn, pos, pitch, yaw, usedRaycast);
			}
			Track t;
			t.name = NextTakeName(g.scene.tracks);
			t.team = uint8_t(Server::Team(host) == 2 ? 2 : 3);
			t.enabled = true;
			t.holdFire = true;
			t.placedActor = true;
			t.health = 100;
			t.agentModel = Server::ModelOf(pawn);
			float durSec = 10.0f;
			if (numArgEnd > 4 && arg(4)[0] && 0 != _stricmp(arg(4), "none") && 0 != _stricmp(arg(4), "-")) {
				ActorAnim::Cue c;
				c.startTick = 0;
				c.clip = arg(4);
				if (numArgEnd > 5) c.speed = std::clamp(float(atof(arg(5))), 0.1f, 3.0f);
				if (numArgEnd > 6) c.loop = (atoi(arg(6)) != 0 || 0 == _stricmp(arg(6), "on") || 0 == _stricmp(arg(6), "true"));
				if (numArgEnd > 7) c.startTime = std::max(0.f, float(atof(arg(7))));
				if (numArgEnd > 8) c.duration = std::max(0.f, float(atof(arg(8))));
				if (numArgEnd > 9) c.blendIn = std::clamp(float(atof(arg(9))), 0.f, 2.f);
				if (numArgEnd > 10) c.blendOut = std::clamp(float(atof(arg(10))), 0.f, 2.f);
				if (numArgEnd > 11) c.upperBodyOnly = (atoi(arg(11)) != 0 || 0 == _stricmp(arg(11), "on") || 0 == _stricmp(arg(11), "upper") || 0 == _stricmp(arg(11), "true"));
				const auto &lib = ActorAnim::GetLibrary();
				if (const auto *clip = lib.Find(c.clip)) {
					if (numArgEnd <= 6) c.loop = clip->loopable;
					if (!c.loop && c.duration <= 0.f)
						durSec = std::max(2.0f, ActorAnim::CueEffectiveDuration(c, *clip) + 0.5f);
					else if (c.duration > 0.f)
						durSec = std::max(2.0f, c.duration + 0.5f);
				}
				t.animCues.push_back(std::move(c));
			}
			const int nTicks = std::max(64, int(std::ceil(durSec * (g.scene.tickRate > 0 ? g.scene.tickRate : 64.0f))));
			t.ticks.resize(nTicks);
			for (int k = 0; k < nTicks; ++k) {
				TickSample &s = t.ticks[k];
				for (int j = 0; j < 3; ++j) { s.pos[j] = pos[j]; s.vel[j] = 0.f; }
				s.pitch = pitch;
				s.yaw = yaw;
				s.flags = uint16_t(kTickAlive | (k == 0 ? kTickJumped : 0));
			}
			if (!t.animCues.empty())
				ConfigureActorForClip(t, t.animCues[0].clip, pos, yaw, g.scene.tickRate > 0 ? g.scene.tickRate : 64.0f);
			g.scene.tracks.push_back(std::move(t));
			Autosave();
			Say("placed actor %s at (%.0f, %.0f, %.0f) (%s)", g.scene.tracks.back().name.c_str(), pos[0], pos[1], pos[2],
			    atSelf ? "at self" : (usedRaycast ? "crosshair raycast" : "ahead"));
			if (!noPlay && !g.rec.active) DoPlay();
		} else if (0 == _stricmp(what, "follow")) {
			AddFollower();
		} else {
			Say("usage: %s takes actor follow | place [clip] [speed] [loop] [start] [dur] [blendIn] [blendOut] [atself|noplay]", cmd);
		}
	} else if (0 == _stricmp(sub, "anim")) {
		const char *what = argc > 3 ? arg(3) : "status";
		if (0 == _stricmp(what, "catalog")) {
			// The native picker (Ui/Sections/BotsPicker.cpp) asks for the pack to be read.
			(void)ActorAnim::CatalogJson();
		} else if (0 == _stricmp(what, "play")) {
			if (argc < 5) { Say("usage: %s takes anim play <clip> [speed] [loop] [start] [dur] [blendIn] [blendOut] [upper]", cmd); return; }
			ActorAnim::Cue c;
			c.clip = arg(4);
			if (argc > 5) c.speed = std::clamp(float(atof(arg(5))), 0.1f, 3.0f);
			if (argc > 6) {
				c.loop = (atoi(arg(6)) != 0 || 0 == _stricmp(arg(6), "on") || 0 == _stricmp(arg(6), "true"));
			} else if (const auto *lc = ActorAnim::GetLibrary().Find(c.clip)) {
				c.loop = lc->loopable;
			}
			if (argc > 7) c.startTime = std::max(0.f, float(atof(arg(7))));
			if (argc > 8) c.duration = std::max(0.f, float(atof(arg(8))));
			if (argc > 9) c.blendIn = std::clamp(float(atof(arg(9))), 0.f, 2.f);
			if (argc > 10) c.blendOut = std::clamp(float(atof(arg(10))), 0.f, 2.f);
			if (argc > 11) c.upperBodyOnly = (atoi(arg(11)) != 0 || 0 == _stricmp(arg(11), "on") || 0 == _stricmp(arg(11), "upper") || 0 == _stricmp(arg(11), "true"));
			if (!ActorAnim::PlayLocal(c)) {
				Say("unknown actor animation: %s", c.clip.c_str());
				return;
			}
			if (g.rec.active) {
				c.startTick = std::max(0, Server::TickCount() - g.rec.startTick);
				g.rec.track.animCues.push_back(c);
				Say("recorded animation %s at tick %d", c.clip.c_str(), c.startTick);
			} else {
				if (!g.thirdPerson) {
					g.thirdPerson = g.thirdPersonByPlay = true;
					Exec("sv_cheats 1");
					Exec("thirdperson");
				}
				Exec("cam_idealyaw 0");
				Exec("c_thirdpersonshoulder 1");
				Exec("c_thirdpersonshoulderoffset 30");
				EquipForClip(c.clip);
				if (ActorAnim::IsDirectionalClip(c.clip)) Say("walk around: your legs use %s", c.clip.c_str());
				else Say("playing animation %s", c.clip.c_str());
			}
		} else if (0 == _stricmp(what, "speed")) {
			if (argc < 5) { Say("usage: %s takes anim speed <0.1..3.0>", cmd); return; }
			const float s = std::clamp(float(atof(arg(4))), 0.1f, 3.0f);
			ActorAnim::SetLocalSpeedScale(s);
			Say("actor animation speed: %.2fx", ActorAnim::LocalSpeedScale());
		} else if (0 == _stricmp(what, "legs")) {
			const char *mode = argc > 4 ? arg(4) : "status";
			if (0 == _stricmp(mode, "on") || 0 == _stricmp(mode, "off") || 0 == _stricmp(mode, "all")) {
				const bool on = 0 != _stricmp(mode, "off");
				FilmmakerSettings_SetUi(kAlyxWalkKey, on ? "1" : "0");
				g.walkInAnyDemo = 0 == _stricmp(mode, "all");
				Say("Alyx walking: %s", !on ? "off" : g.walkInAnyDemo ? "on, in every demo" : "on");
			} else if (0 == _stricmp(mode, "status")) {
				advancedfx::Message("%s", ActorAnim::LegsStatus().c_str());
			} else {
				Say("usage: %s takes anim legs on|off|all|status", cmd);
			}
		} else if (0 == _stricmp(what, "attach")) {
			advancedfx::Message("%s\n", ActorAnim::DumpAttachments().c_str());
		} else if (0 == _stricmp(what, "dbg")) {
			ActorAnim::SetDebug(argc > 4 ? atoi(arg(4)) : 0, argc > 5 ? atoi(arg(5)) : 1, argc > 6 ? atoi(arg(6)) : 0);
			Say("actor animation test switches set");
		} else if (0 == _stricmp(what, "weapon")) {
			const char *w = argc > 4 ? arg(4) : "auto";
			if (0 == _stricmp(w, "auto") || 0 == _stricmp(w, "keep")) g.animWeapon = w;
			else if (0 == strncmp(w, "weapon_", 7)) g.animWeapon = w;
			else { Say("usage: %s takes anim weapon auto|keep|weapon_<name>", cmd); return; }
			Say("animation weapon: %s", g.animWeapon.c_str());
		} else if (0 == _stricmp(what, "stop")) {
			ActorAnim::StopLocal();
			RestoreMaxSpeed();
			if (g.thirdPersonByPlay) {
				g.thirdPerson = g.thirdPersonByPlay = false;
				if (!SceneEditor::Enabled()) Exec("firstperson"); // the scene editor holds the view itself
			}
			Say("stopped local animation");
		} else if (0 == _stricmp(what, "assign")) {
			if (argc < 6) { Say("usage: %s takes anim assign <track#> <clip|off> [speed] [loop] [start] [dur] [blendIn] [blendOut]", cmd); return; }
			const int n = ParseTrackIndex(arg(4));
			if (n < 0) { Say("no take %s", arg(4)); return; }
			const char *clip = arg(5);
			if (0 == _stricmp(clip, "off") || 0 == _stricmp(clip, "none") || 0 == _stricmp(clip, "-")) {
				g.scene.tracks[n].animCues.clear();
				// Same as `anim clear`: the performer keeps playing the old cue until it is told it has none.
				ActorAnim::SetPerformer(PerformerSteamId(g.scene.tracks[n].name), g.scene.tracks[n].delayTicks,
				                        g.scene.tracks[n].placedActor, {});
				Autosave();
				Say("cleared animation on %s", g.scene.tracks[n].name.c_str());
				return;
			}
			ActorAnim::Cue c;
			c.startTick = 0;
			c.clip = clip;
			if (argc > 6) c.speed = std::clamp(float(atof(arg(6))), 0.1f, 3.0f);
			if (argc > 7) c.loop = (atoi(arg(7)) != 0 || 0 == _stricmp(arg(7), "on") || 0 == _stricmp(arg(7), "true"));
			if (argc > 8) c.startTime = std::max(0.f, float(atof(arg(8))));
			if (argc > 9) c.duration = std::max(0.f, float(atof(arg(9))));
			if (argc > 10) c.blendIn = std::clamp(float(atof(arg(10))), 0.f, 2.f);
			if (argc > 11) c.blendOut = std::clamp(float(atof(arg(11))), 0.f, 2.f);
			if (argc > 12) c.upperBodyOnly = (atoi(arg(12)) != 0 || 0 == _stricmp(arg(12), "on") || 0 == _stricmp(arg(12), "upper") || 0 == _stricmp(arg(12), "true"));
			if (!ActorAnim::GetLibrary().Find(c.clip)) {
				Say("unknown actor animation: %s", c.clip.c_str());
				return;
			}
			g.scene.tracks[n].animCues = {c};
			if (g.scene.tracks[n].placedActor && !g.scene.tracks[n].ticks.empty()) {
				const TickSample &s0 = g.scene.tracks[n].ticks[0];
				ConfigureActorForClip(g.scene.tracks[n], c.clip, s0.pos, s0.yaw, g.scene.tickRate > 0 ? g.scene.tickRate : 64.0f);
			}
			Autosave();
			{
				int ctrlSlot = -1;
				for (const Actor &a : g.actors) {
					if (a.track == n && a.controllerHandle) { ctrlSlot = int(a.controllerHandle & 0x7fffu); break; }
				}
				const uint64_t sid = PerformerSteamId(g.scene.tracks[n].name);
				ActorAnim::SetPerformer(sid, g.scene.tracks[n].delayTicks, g.scene.tracks[n].placedActor,
				                        g.scene.tracks[n].animCues, ctrlSlot);
				if (!g.rec.active) {
					// The clock may only go back to zero under actors that stand on their mark. A recorded take
					// would press its keys from the start again wherever its bot has walked to by now.
					bool onMarks = true;
					for (const Track &t : g.scene.tracks) onMarks = onMarks && (!t.enabled || t.placedActor);
					if (g.phase != Phase::Running || ctrlSlot < 0 || !onMarks) DoPlay();
					else {
						g.sceneStartTick = Server::TickCount();
						ActorAnim::SetSceneElapsed(0.0, true);
					}
				}
			}
			Say("assigned %s to %s", c.clip.c_str(), g.scene.tracks[n].name.c_str());
		} else if (0 == _stricmp(what, "clear")) {
			const int n = argc > 4 ? ParseTrackIndex(arg(4)) : -1;
			if (n >= 0) {
				g.scene.tracks[n].animCues.clear();
				const uint64_t sid = PerformerSteamId(g.scene.tracks[n].name);
				ActorAnim::SetPerformer(sid, g.scene.tracks[n].delayTicks, g.scene.tracks[n].placedActor, {});
				Autosave();
				Say("cleared animation on %s", g.scene.tracks[n].name.c_str());
			}
		} else if (0 == _stricmp(what, "load")) {
			if (argc < 5) { Say("usage: %s takes anim load <demo_name>", cmd); return; }
			const bool ok = ActorAnim::LoadCompanionForDemo(arg(4));
			Say(ok ? "loaded demo animation companion for %s" : "no companion file found for %s", arg(4));
		} else {
			advancedfx::Message("%s\n", ActorAnim::StatusLine().c_str());
		}
	} else if (0 == _stricmp(sub, "save")) {
		const std::string name = argc > 3 ? arg(3) : "scene";
		const bool saved = SaveScene(name);
		if (saved && name == "scene") {
			g.sceneSaved = true;
			g.sceneDirty = false;
		}
		Say(saved ? "saved %s" : "could not save %s", name.c_str());
	} else if (0 == _stricmp(sub, "load")) {
		const std::string name = argc > 3 ? arg(3) : "_last";
		Scene scene;
		if (!LoadScene(name, scene)) {
			Say("could not load %s on this map", name.c_str());
			return;
		}
		for (const SceneObject &o : g.scene.objects) RemoveLive(o.name);
		g.scene = std::move(scene);
		g.actors.clear();
		// A pass has no actors left to play: its bots would go back to being AI in the middle of it.
		if (!g.rec.active && !g.rec.armed && g.phase != Phase::Idle) {
			g.phase = Phase::Idle;
			StopDemoIfAny();
		}
		ActorAnim::ClearPerformers();
		g.sceneDirty = name != "scene";
		SyncHookAtomics();
		BumpSceneRev();
		Say("loaded %s: %d takes", name.c_str(), int(g.scene.tracks.size()));
	} else {
		PrintHelp(cmd);
	}
}

void AppendStateJson(std::ostringstream &out) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	LoadSettings();
	const bool available = !PlayingDemo() && !CurrentMap().empty();
	if (available) EnsureSceneForMap();
	const float rate = g.scene.tickRate > 0 ? g.scene.tickRate : 64.0f;
	std::vector<SolidProp> solid;
	Props_CollectSolid(solid);
	out << ",\"takes\":{\"available\":" << (available ? "true" : "false");
	out << ",\"phase\":\"" << PhaseName(g.phase) << "\",\"recording\":" << (g.rec.active ? "true" : "false");
	out << ",\"recSeconds\":" << g.rec.track.ticks.size() / rate;
	out << ",\"sceneSeconds\":" << (g.phase == Phase::Running ? (Server::TickCount() - g.sceneStartTick) / rate : 0.0f);
	out << ",\"lengthSeconds\":" << SceneLengthTicks(g.scene) / rate;
	out << ",\"loop\":" << (g.loop ? "true" : "false");
	out << ",\"follow\":\"" << FollowName(g.follow) << "\",\"showPaths\":" << (g.showPaths ? "true" : "false");
	out << ",\"botDamage\":" << (g.companionDamage ? "true" : "false") << ",\"botSpread\":" << g.companionSpread;
	out << ",\"noSpread\":" << (g.noSpread ? "true" : "false") << ",\"recoilRandom\":" << g.recoilRandom;
	out << ",\"demoRecording\":" << (g.demoRecording ? "true" : "false");
	out << ",\"thirdPerson\":" << (g.thirdPerson ? "true" : "false");
	out << ",\"animWeapon\":\"" << JsonBuilder::Escape(g.animWeapon) << "\"";
	out << ",\"localAnim\":\"" << JsonBuilder::Escape(ActorAnim::LocalClip()) << "\"";
	out << ",\"localAnimSpeed\":" << ActorAnim::LocalSpeedScale();
	out << ",\"alyxWalk\":" << (AlyxWalkOn() ? "true" : "false");
	out << ",\"solidNew\":" << (Props_SolidNew() ? "true" : "false") << ",\"solidCount\":" << solid.size();
	out << ",\"message\":\"" << JsonBuilder::Escape(g.message) << "\"";
	out << ",\"sceneSaved\":" << (g.sceneSaved ? "true" : "false");
	out << ",\"unsaved\":" << (Unsaved() ? "true" : "false");
	out << ",\"tracks\":[";
	for (size_t i = 0; i < g.scene.tracks.size(); ++i) {
		const Track &t = g.scene.tracks[i];
		const Actor *actor = nullptr;
		for (const Actor &a : g.actors)
			if (a.track == int(i)) actor = &a;
		if (i) out << ',';
		out << "{\"name\":\"" << JsonBuilder::Escape(t.name) << "\",\"team\":" << int(t.team) << ",\"seconds\":" << t.ticks.size() / rate;
		out << ",\"enabled\":" << (t.enabled ? "true" : "false") << ",\"holdFire\":" << (t.holdFire ? "true" : "false");
		out << ",\"delay\":" << t.delayTicks / rate << ",\"agent\":\"" << JsonBuilder::Escape(t.agentModel) << "\"";
		out << ",\"hasBot\":" << (actor ? "true" : "false") << ",\"maxDrift\":" << (actor ? actor->maxDrift : 0.0f) << ",\"deaths\":" << (actor ? actor->deaths : 0);
		out << ",\"weapons\":[";
		bool first = true;
		for (const std::string &n : t.names) {
			// Guns only: a knife or a grenade has no swap in this list.
			if (n.find("knife") != std::string::npos || n.find("grenade") != std::string::npos || n == "weapon_molotov" || n == "weapon_incgrenade" ||
			    n == "weapon_flashbang" || n == "weapon_decoy" || n == "weapon_c4" || n == "weapon_taser" || n.rfind("weapon_", 0) != 0)
				continue;
			out << (first ? "" : ",") << '"' << JsonBuilder::Escape(n) << '"';
			first = false;
		}
		out << "],\"swaps\":[";
		for (size_t w = 0; w < t.weaponSwaps.size(); ++w)
			out << (w ? "," : "") << "[\"" << JsonBuilder::Escape(t.weaponSwaps[w].from) << "\",\"" << JsonBuilder::Escape(t.weaponSwaps[w].to) << "\"]";
		out << "],\"placedActor\":" << (t.placedActor ? "true" : "false");
		out << ",\"delayTicks\":" << t.delayTicks << ",\"durationTicks\":" << int(t.ticks.size());
		out << ",\"offsetPos\":[" << t.offsetPos[0] << ',' << t.offsetPos[1] << ',' << t.offsetPos[2] << "]";
		out << ",\"offsetYaw\":" << t.offsetYaw;
		// A target take is sent as its row, -1 when there is none by that name.
		const auto row = [&](const ActorTarget &target) {
			for (size_t m = 0; m < g.scene.tracks.size(); ++m)
				if (target.kind == ActorTarget::Kind::Take && g.scene.tracks[m].name == target.take) return int(m);
			return -1;
		};
		out << ",\"look\":" << int(t.lookAt.kind) << ",\"lookTake\":" << row(t.lookAt);
		out << ",\"walk\":" << int(t.follow.kind) << ",\"walkTake\":" << row(t.follow) << ",\"walkDistance\":" << t.followDistance;
		out << ",\"bends\":" << t.bends.size();
		out << ",\"animCueCount\":" << t.animCues.size();
		if (!t.animCues.empty()) {
			const auto &c = t.animCues.front();
			out << ",\"animClip\":\"" << JsonBuilder::Escape(c.clip) << "\""
			    << ",\"animSpeed\":" << c.speed << ",\"animLoop\":" << (c.loop ? "true" : "false")
			    << ",\"animStart\":" << c.startTime << ",\"animDuration\":" << c.duration
			    << ",\"animBlendIn\":" << c.blendIn << ",\"animBlendOut\":" << c.blendOut;
		} else {
			out << ",\"animClip\":\"\",\"animSpeed\":1,\"animLoop\":false,\"animStart\":0,\"animDuration\":0,\"animBlendIn\":0.2,\"animBlendOut\":0.25";
		}
		out << "}";
	}
	out << "]}";
}

bool Available() {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	return CanUseHere(true);
}

SceneFileState GetSceneFileState() {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	return { g.sceneSaved, Unsaved() };
}

uint64_t SceneRevision() {
	return g_sceneRev.load(std::memory_order_acquire);
}

bool SnapshotScene(Scene &outScene, int &outSceneTick, bool &outPlaying, bool &outRecording, bool &outLoop, std::string &outPhase) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (!CanUseHere(true)) {
		outScene = Scene{};
		outSceneTick = 0;
		outPlaying = false;
		outRecording = false;
		outLoop = g.loop;
		outPhase = PhaseName(g.phase);
		return false;
	}
	EnsureSceneForMap();
	outScene.map = g.scene.map;
	outScene.tickRate = g.scene.tickRate;
	outScene.objects = g.scene.objects;
	outScene.tracks.clear();
	outScene.tracks.reserve(g.scene.tracks.size());
	for (Track &t : g.scene.tracks) { // the recorded commands are most of a take, and nobody reading this needs them
		std::vector<uint8_t> cmds;
		cmds.swap(t.cmds);
		outScene.tracks.push_back(t);
		cmds.swap(t.cmds);
	}
	outPlaying = (g.phase == Phase::Running);
	outRecording = (g.rec.active || g.rec.armed);
	outLoop = g.loop;
	outPhase = PhaseName(g.phase);
	if (outPlaying) outSceneTick = (std::max)(0, Server::TickCount() - g.sceneStartTick);
	else if (g.scrubPreviewActive) outSceneTick = g.scrubPreviewTick;
	else outSceneTick = 0;
	return true;
}

bool SetTrackOffset(int trackIdx, const float offsetPos[3], float offsetYaw, bool save) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return false;
	Track &t = g.scene.tracks[trackIdx];
	for (int k = 0; k < 3; ++k) t.offsetPos[k] = std::isfinite(offsetPos[k]) ? offsetPos[k] : 0.f;
	t.offsetYaw = WrapAngleDeg(offsetYaw);
	if (save) Autosave();
	else BumpSceneRev();
	return true;
}

bool ResetTrackOffset(int trackIdx) {
	const float z[3] = {0.f, 0.f, 0.f};
	return SetTrackOffset(trackIdx, z, 0.f, true);
}

int BendTrack(int trackIdx, int32_t tick, const float worldOffset[3], bool save) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return -1;
	Track &t = g.scene.tracks[trackIdx];
	for (int k = 0; k < 3; ++k)
		if (!std::isfinite(worldOffset[k])) return -1;
	float offset[3];
	TransformVecYaw(worldOffset, -t.offsetYaw, offset);
	const int bend = SetBend(t, tick, offset, kBendMergeTicks);
	if (save) Autosave();
	else BumpSceneRev();
	return bend;
}

bool SetTrackBends(int trackIdx, const std::vector<PathBend> &bends) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return false;
	g.scene.tracks[trackIdx].bends = bends;
	Autosave();
	return true;
}

bool ShownBotPosition(int trackIdx, float out[3]) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (!CanUseHere(true)) return false;
	for (const Actor &a : g.actors)
		if (a.track == trackIdx) return a.pawn && Server::Alive(a.pawn) && Server::ShownOrigin(a.pawn, out);
	return false;
}

bool ShowPaths() {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	LoadSettings();
	return g.showPaths && !g.demoRecording && !g.demoPending;
}

bool SetTrackDelayTicks(int trackIdx, int32_t delayTicks) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return false;
	g.scene.tracks[trackIdx].delayTicks = (std::max)(int32_t(0), delayTicks);
	SyncPerformersFromScene();
	Autosave();
	return true;
}

bool SetTrackEnabled(int trackIdx, bool enabled) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return false;
	g.scene.tracks[trackIdx].enabled = enabled;
	SyncPerformersFromScene();
	Autosave();
	return true;
}

bool SetTrackTeam(int trackIdx, uint8_t team) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return false;
	g.scene.tracks[trackIdx].team = (team == 2) ? 2 : 3;
	for (Actor &a : g.actors)
		if (a.track == trackIdx) a.track = -1;
	Autosave();
	return true;
}

bool SetTrackHoldFire(int trackIdx, bool holdFire) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return false;
	g.scene.tracks[trackIdx].holdFire = holdFire;
	Autosave();
	return true;
}

bool DeleteTrack(int trackIdx) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return false;
	RetargetTake(g.scene.tracks, g.scene.tracks[trackIdx].name, "");
	g.scene.tracks.erase(g.scene.tracks.begin() + trackIdx);
	for (Actor &a : g.actors) {
		if (a.track == trackIdx) a.track = -1;
		else if (a.track > trackIdx) --a.track;
	}
	if (g.scene.tracks.empty()) {
		StopDemoIfAny();
		g.phase = Phase::Idle;
		g.actors.clear();
		SyncHookAtomics();
		if (g.setupDone) KickExtraBots();
	}
	SyncPerformersFromScene();
	Autosave();
	return true;
}

bool AddOrUpdateTrackCue(int trackIdx, int cueIdx, const ActorAnim::Cue &cue) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return false;
	if (!ActorAnim::GetLibrary().Find(cue.clip)) return false;
	Track &t = g.scene.tracks[trackIdx];
	if (cueIdx >= 0 && cueIdx < int(t.animCues.size())) t.animCues[cueIdx] = cue;
	else t.animCues.push_back(cue);
	if (t.placedActor && !t.ticks.empty() && !t.animCues.empty()) {
		const TickSample &s0 = t.ticks[0];
		ConfigureActorForClip(t, t.animCues[0].clip, s0.pos, s0.yaw, g.scene.tickRate > 0 ? g.scene.tickRate : 64.0f);
	}
	SyncPerformersFromScene();
	Autosave();
	return true;
}

bool RemoveTrackCue(int trackIdx, int cueIdx) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (trackIdx < 0 || trackIdx >= int(g.scene.tracks.size())) return false;
	Track &t = g.scene.tracks[trackIdx];
	if (cueIdx < 0 || cueIdx >= int(t.animCues.size())) return false;
	t.animCues.erase(t.animCues.begin() + cueIdx);
	SyncPerformersFromScene();
	Autosave();
	return true;
}

void SetScrubPreview(bool active, int sceneTick) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	const int clamped = (std::max)(0, sceneTick);
	if (active == g.scrubPreviewActive && (!active || clamped == g.scrubPreviewTick) &&
	    (!active || g.phase != Phase::Running))
		return;
	g.scrubPreviewActive = active;
	g.scrubPreviewTick = clamped;
	if (active && g.phase == Phase::Running && !g.rec.active && !g.rec.armed) {
		g.phase = Phase::Idle;
		StopDemoIfAny();
	}
	if (active && CanUseHere(true) && EnsureHooks()) {
		EnsureSceneForMap();
		ApplySetup();
		if (AssignBots() > 0) RequestMissingBots();
	}
}

void Play() {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	g.scrubPreviewActive = false;
	DoPlay();
}

void Stop() {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	DoStop();
}

void SetLoop(bool loop) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	g.loop = loop;
	SaveSettings();
}

void RecordForSceneEditor(const char *name) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	g.scrubPreviewActive = false;
	g.reopenSceneEditorOnRecFinish = true;
	DoRecord(name ? name : "");
}

bool PlaceActorForSceneEditor(const char *clipId, const float *optPos, float optYaw) {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (!CanUseHere() || !EnsureHooks()) return false;
	EnsureSceneForMap();
	ApplySetup();
	void *host = Server::HostController();
	void *pawn = host ? Server::PawnOf(host) : nullptr;
	float pos[3] = {}, vel[3] = {};
	float pitch = 0.f, yaw = optYaw;
	if (optPos) {
		for (int k = 0; k < 3; ++k) pos[k] = optPos[k];
	} else if (pawn && Server::Alive(pawn)) {
		bool usedRaycast = false;
		ResolveLookPlacePose(pawn, pos, pitch, yaw, usedRaycast);
	} else {
		return false;
	}
	Track t;
	t.name = NextTakeName(g.scene.tracks);
	t.team = uint8_t((host && Server::Team(host) == 2) ? 2 : 3);
	t.enabled = true;
	t.holdFire = true;
	t.placedActor = true;
	t.health = 100;
	if (pawn) t.agentModel = Server::ModelOf(pawn);
	float durSec = 6.0f;
	if (clipId && clipId[0] && 0 != _stricmp(clipId, "none") && 0 != _stricmp(clipId, "-")) {
		ActorAnim::Cue c;
		c.startTick = 0;
		c.clip = clipId;
		if (const auto *clip = ActorAnim::GetLibrary().Find(c.clip)) {
			c.loop = clip->loopable;
			if (!c.loop) durSec = (std::max)(2.0f, ActorAnim::CueEffectiveDuration(c, *clip) + 0.5f);
		}
		t.animCues.push_back(std::move(c));
	}
	const float rate = g.scene.tickRate > 0 ? g.scene.tickRate : 64.0f;
	const int nTicks = (std::max)(64, int(std::ceil(durSec * rate)));
	t.ticks.resize(nTicks);
	for (int k = 0; k < nTicks; ++k) {
		TickSample &s = t.ticks[k];
		for (int j = 0; j < 3; ++j) { s.pos[j] = pos[j]; s.vel[j] = 0.f; }
		s.pitch = 0.f;
		s.yaw = yaw;
		s.flags = uint16_t(kTickAlive | (k == 0 ? kTickJumped : 0));
	}
	if (!t.animCues.empty()) ConfigureActorForClip(t, t.animCues[0].clip, pos, yaw, rate);
	g.scene.tracks.push_back(std::move(t));
	Autosave();
	if (AssignBots() > 0) RequestMissingBots();
	SyncPerformersFromScene();
	return true;
}

bool EnsureMapSceneAndBotsReady() {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	if (!CanUseHere(true) || !EnsureHooks()) return false;
	EnsureSceneForMap();
	ApplySetup();
	if (AssignBots() > 0) RequestMissingBots();
	return true;
}

void FlushSettings() {
	std::lock_guard<std::recursive_mutex> lock(g.mutex);
	FlushSettingsIfDue(true);
}

} // namespace Filmmaker::Takes
