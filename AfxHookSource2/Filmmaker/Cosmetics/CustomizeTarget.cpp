#include "CustomizeTarget.h"

#include "CustomizeTargetMath.h"
#include "CosmeticModelSwap.h"      // CosmeticModelSwap_OnLevelInit()
#include "CosmeticOverrideSystem.h" // CosmeticsRef().InDemoContext() / ProfileRevision()
#include "CosmeticUiQueries.h"      // BuildCustomizeLoadoutsBatch, AppendCustomizeLoadoutJson

#include "../Movie/NativeDemoBar.h" // CS2's own demo bar state: spectated player, roster, spectate
#include "../Movie/CameraBridge.h"
#include "../Movie/MovieMode.h"
#include "../Debug/MvmDebugLog.h"
#include "../../MirvTime.h"         // g_MirvTime.GetCurrentDemoTick: a seek ends every saved life

#include "../../ClientEntitySystem.h"
#include "../../SchemaSystem.h"

#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../../../Shared/AfxConsole.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

namespace TM = CustomizeTargetMath;

struct Player {
	int controller = -1;
	int pawn = -1;      // the living player pawn, or the body once dead; -1 when no body is found
	bool alive = false;
	int team = 0;
	int slot = -1;
	uint64_t steam = 0;
	std::string name;
	std::string nameLower; // precomputed once per roster entry for zero-alloc sorting
	std::string key;       // steam:<id>, or ctrl:<controller> for a bot

	bool operator==(const Player& o) const {
		return controller == o.controller && pawn == o.pawn && alive == o.alive
			&& team == o.team && slot == o.slot && steam == o.steam
			&& name == o.name && key == o.key;
	}
	bool operator!=(const Player& o) const { return !(*this == o); }
};

TM::TargetState g_state;
TM::Target g_target;
int g_spectated = -1;
std::vector<Player> g_players;
std::vector<Player> g_prevPlayers;
std::string g_rows; // the demo bar's player string the roster was last built from
// Player key -> POD loadout snapshot. g_loadouts is what the modal shows; g_lastAlive keeps the
// last read taken while the player was alive (even when Customize UI is closed), because death
// drops their weapons.
std::unordered_map<std::string, CosmeticLoadoutSnapshot> g_loadouts;
std::unordered_map<std::string, CosmeticLoadoutSnapshot> g_lastAlive;
int g_loadoutAge = 0;
const char* const kEmptyJson = "{\"target\":-1,\"source\":\"none\",\"spectated\":-1,\"players\":[]}";
std::string g_json = kEmptyJson;
bool g_jsonDirty = false;
bool g_jsonIncludesLoadouts = false;
bool g_wantLoadouts = false;
uint64_t g_stateRevision = 0;
uint64_t g_rosterRevision = 0;
// Pause-aware skip state for RefreshLoadouts.
bool g_hasLoadoutSnapshot = false;
int g_lastLoadoutTick = -1;
uint64_t g_lastLoadoutProfileRev = 0;
uint64_t g_lastLoadoutEntityEpoch = 0;
uint64_t g_lastLoadoutRosterRev = 0;
// Fallback roster throttle when NativeDemoBar_Players() is empty.
uint64_t g_lastFallbackEpoch = 0;
int g_fallbackCooldown = 0;
// A dead pick pins the free cam on the body's eye for a few frames: the pushed pose is consumed once
// per frame and the free cam adopts it (CameraPath::HoldEditorAtMarker's pattern).
int g_poseFrames = 0;
double g_pose[7] = {};
// When g_lastAlive may save. A seek back lands before the lives those copies came from, so they go.
// Right after any jump the pawns and their weapons are still arriving, so nothing is saved until
// they settle. A forward seek keeps the copies: they are the last loadout seen alive.
int g_lastTick = -1;
int g_seekSettleFrames = 0;
constexpr int kSeekTicks = 64;         // the jump CosmeticDemoSync also treats as a seek
constexpr int kSeekSettleFrames = 32;  // pawns and their weapons arrive over a few frames

constexpr int kLoadoutFramesActive = 8;  // ~8 reads a second while CONFIG or the editor is open
constexpr int kLoadoutFramesIdle = 32;   // still caught before a death, so a dead player keeps theirs

bool IsDemoPausedNow() {
	if (!g_pEngineToClient) return false;
	if (auto* demo = g_pEngineToClient->GetDemoFile())
		return demo->IsDemoPaused();
	return false;
}

void AppendInt(std::string& out, int v) {
	char buf[24];
	const int n = std::snprintf(buf, sizeof(buf), "%d", v);
	if (n > 0) out.append(buf, (size_t)n);
}

void AppendUint64(std::string& out, uint64_t v) {
	char buf[32];
	const int n = std::snprintf(buf, sizeof(buf), "%llu", (unsigned long long)v);
	if (n > 0) out.append(buf, (size_t)n);
}

CEntityInstance* Ent(int index) {
	if (index < 0 || !g_pEntityList || !*g_pEntityList || !g_GetEntityFromIndex || index > GetHighestEntityIndex())
		return nullptr;
	return (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList, index);
}

int HandleIndexAt(CEntityInstance* ent, ptrdiff_t offset) {
	if (!ent || offset == 0) return -1;
	unsigned int raw = 0;
	__try { raw = *(unsigned int*)((unsigned char*)ent + offset); } __except (1) { return -1; }
	const SOURCESDK::CS2::CBaseHandle h = SOURCESDK::CS2::CEntityHandle::CEntityHandle(raw);
	return h.IsValid() ? h.GetEntryIndex() : -1;
}

// A player pawn that is a body, not the observer pawn a dead player watches through.
bool IsBodyPawn(CEntityInstance* ent) {
	if (!ent) return false;
	bool pawn = false;
	const char* cls = nullptr;
	__try { pawn = ent->IsPlayerPawn(); cls = ent->GetClientClassName(); } __except (1) { return false; }
	return pawn && !(cls && std::strstr(cls, "Observer"));
}

bool IsAlivePawn(CEntityInstance* ent) {
	if (!IsBodyPawn(ent)) return false;
	unsigned int health = 0;
	__try { health = ent->GetHealth(); } __except (1) { return false; }
	return health > 0;
}

// The body a controller's player lives in or left behind. m_hPlayerPawn keeps naming it after the
// controller's m_hPawn has moved to an observer pawn; a body whose m_hOriginalController is this
// controller is the fallback (both resolve on the 2026-10 build; either may be renamed later).
int BodyPawn(int controller) {
	CEntityInstance* ctrl = Ent(controller);
	const int viaController = HandleIndexAt(ctrl, g_clientDllOffsets.CCSPlayerController.m_hPlayerPawn);
	if (viaController >= 0 && IsBodyPawn(Ent(viaController))) return viaController;
	const ptrdiff_t original = g_clientDllOffsets.C_CSPlayerPawn.m_hOriginalController;
	if (original == 0) return -1;
	if (AfxEntityRegistry_Ready()) {
		for (const AfxTrackedEntity& te : AfxEntityRegistry_PlayerPawns()) {
			CEntityInstance* e = AfxResolveTrackedEntity(te);
			if (IsBodyPawn(e) && HandleIndexAt(e, original) == controller) return te.index;
		}
		return -1;
	}
	for (int i = 0, n = GetHighestEntityIndex(); i <= n; ++i) {
		CEntityInstance* e = Ent(i);
		if (IsBodyPawn(e) && HandleIndexAt(e, original) == controller) return i;
	}
	return -1;
}

// Guarded POD reads (no destructible locals may share a function with __try).
bool IsControllerEnt(CEntityInstance* e) {
	__try { return e && e->IsPlayerController(); } __except (1) { return false; }
}

int ControllerTeam(CEntityInstance* e) {
	__try { return e ? e->GetTeam() : 0; } __except (1) { return 0; }
}

const char* ControllerName(CEntityInstance* e, uint64_t* steam) {
	*steam = 0;
	__try {
		const char* name = e->GetSanitizedPlayerName();
		if (!name || !*name) name = e->GetPlayerName();
		*steam = e->GetSteamId();
		return name;
	} __except (1) { return nullptr; }
}

void ReadController(CEntityInstance* ctrl, Player& p) {
	const char* name = ControllerName(ctrl, &p.steam);
	p.name = (name && *name) ? name : ("Player " + std::to_string(p.controller));
	p.nameLower.resize(p.name.size());
	for (size_t i = 0; i < p.name.size(); ++i)
		p.nameLower[i] = (char)std::tolower((unsigned char)p.name[i]);
	p.key = p.steam ? ("steam:" + std::to_string(p.steam)) : ("ctrl:" + std::to_string(p.controller));
}

// Every T and CT player, from CS2's own demo bar. The entity scan is the fallback for a demo whose
// bar does not answer: every T/CT controller, alive by its body's health. Returns true if the
// roster contents changed.
bool BuildRoster() {
	g_prevPlayers.swap(g_players);
	g_players.clear();
	const std::vector<TM::DemoPlayer> rows = TM::ParseDemoPlayers(NativeDemoBar_Players());
	if (!rows.empty()) {
		g_players.reserve(rows.size());
		for (const TM::DemoPlayer& row : rows) {
			CEntityInstance* ctrl = Ent(row.controller);
			if (!IsControllerEnt(ctrl)) continue;
			Player p;
			p.controller = row.controller; p.alive = row.alive; p.team = row.team; p.slot = row.slot;
			p.pawn = row.alive ? row.pawn : BodyPawn(row.controller);
			ReadController(ctrl, p);
			g_players.push_back(std::move(p));
		}
	} else {
		auto addFallbackController = [&](int i, CEntityInstance* ctrl) {
			if (!IsControllerEnt(ctrl)) return;
			const int team = ControllerTeam(ctrl);
			if (team != 2 && team != 3) return;
			Player p;
			p.controller = i; p.team = team;
			p.pawn = BodyPawn(i);
			p.alive = IsAlivePawn(Ent(p.pawn));
			ReadController(ctrl, p);
			g_players.push_back(std::move(p));
		};
		if (AfxEntityRegistry_Ready()) {
			for (const AfxTrackedEntity& te : AfxEntityRegistry_PlayerControllers())
				addFallbackController(te.index, AfxResolveTrackedEntity(te));
		} else {
			for (int i = 0, n = GetHighestEntityIndex(); i <= n; ++i)
				addFallbackController(i, Ent(i));
		}
	}
	std::stable_sort(g_players.begin(), g_players.end(), [](const Player& a, const Player& b) {
		if (a.team != b.team) return a.team < b.team;
		return a.nameLower < b.nameLower;
	});
	const bool changed = (g_players != g_prevPlayers);
	if (changed) ++g_rosterRevision;
	return changed;
}

const Player* Find(int controller) {
	for (const Player& p : g_players)
		if (p.controller == controller) return &p;
	return nullptr;
}

// The controller the view looks through, or -1. Our free cam is nobody's eyes, whatever CS2's own
// observer state still says underneath it.
int SpectatedController(int* eyePawnOut) {
	*eyePawnOut = -1;
	if (CameraBridge_GetFreeCamEnabled()) return -1;
	if (!NativeDemoBar_Players().empty()) {
		const int pawn = NativeDemoBar_SpectatedPawn();
		for (const Player& p : g_players)
			if (p.alive && pawn >= 0 && p.pawn == pawn) return p.controller;
		return -1;
	}
	// No demo bar: the render-eye match, and only onto a LIVING roster player. It also lands on dead
	// bodies and on observer pawns sitting at the spectated eye, which must never become the target.
	const int eye = AfxGetSpectatedPawnIndexHeld();
	*eyePawnOut = eye;
	for (const Player& p : g_players)
		if (p.alive && eye >= 0 && p.pawn == eye) return p.controller;
	return -1;
}

// Refreshes POD loadouts in ONE single pass over tracked weapons. Preserves Guardrail #8 dead-player
// lastSeen retention even when Customize UI is closed. Reports whether any loadout or lastSeen flag
// changed.
void RefreshLoadouts(bool& loadoutChangedOut, bool& lastSeenChangedOut) {
	loadoutChangedOut = false;
	lastSeenChangedOut = false;

	const size_t playerCount = g_players.size();
	// Collect only pawns that require a live entity read this tick (living players, plus dead
	// players that do not yet have a saved g_lastAlive entry so their body's gloves/agent are read).
	int queryPawns[64];
	int queryPlayerIdx[64];
	bool queryAlive[64];
	int queryCount = 0;

	for (size_t idx = 0; idx < playerCount && queryCount < 64; ++idx) {
		const Player& p = g_players[idx];
		// Health as well as CS2's alive flag: the flag can trail the death by a frame, and a read in
		// that frame has the guns already dropped -- it would replace the last real loadout.
		const bool reallyAlive = p.alive && p.pawn >= 0 && IsAlivePawn(Ent(p.pawn));
		if (reallyAlive) {
			queryPawns[queryCount] = p.pawn;
			queryPlayerIdx[queryCount] = (int)idx;
			queryAlive[queryCount] = true;
			++queryCount;
		} else if (g_lastAlive.find(p.key) == g_lastAlive.end() && p.pawn >= 0) {
			queryPawns[queryCount] = p.pawn;
			queryPlayerIdx[queryCount] = (int)idx;
			queryAlive[queryCount] = false;
			++queryCount;
		}
	}

	CosmeticLoadoutSnapshot batchResults[64];
	if (queryCount > 0)
		BuildCustomizeLoadoutsBatch(queryPawns, queryCount, batchResults);

	// Map each player index -> batch result index (or -1 if served from g_lastAlive / invalid).
	int playerToBatch[64];
	for (size_t idx = 0; idx < playerCount && idx < 64; ++idx) playerToBatch[idx] = -1;
	for (int q = 0; q < queryCount; ++q) {
		const int pIdx = queryPlayerIdx[q];
		playerToBatch[pIdx] = q;
		if (queryAlive[q] && batchResults[q].valid && batchResults[q].HasGun() && g_seekSettleFrames == 0) {
			// A copy needs a gun. In the demo's first frames the pawns have health but only a default
			// knife, not always their own team's, and a seek past their death made that the loadout
			// every dead player showed.
			auto itLast = g_lastAlive.find(g_players[pIdx].key);
			if (itLast == g_lastAlive.end()) {
				g_lastAlive.emplace(g_players[pIdx].key, batchResults[q]);
				if (!g_players[pIdx].alive) lastSeenChangedOut = true;
			} else if (itLast->second != batchResults[q]) {
				itLast->second = batchResults[q];
			}
		}
	}

	std::unordered_map<std::string, CosmeticLoadoutSnapshot> nextLoadouts;
	nextLoadouts.reserve(playerCount);
	for (size_t idx = 0; idx < playerCount; ++idx) {
		const Player& p = g_players[idx];
		CosmeticLoadoutSnapshot snap;
		const int q = (idx < 64) ? playerToBatch[idx] : -1;
		if (q >= 0) {
			snap = batchResults[q];
		} else {
			auto itLast = g_lastAlive.find(p.key);
			if (itLast != g_lastAlive.end())
				snap = itLast->second;
		}
		auto prevIt = g_loadouts.find(p.key);
		if (prevIt == g_loadouts.end() || prevIt->second != snap)
			loadoutChangedOut = true;
		nextLoadouts.emplace(p.key, snap);
	}
	if (nextLoadouts.size() != g_loadouts.size())
		loadoutChangedOut = true;
	g_loadouts.swap(nextLoadouts);
}

void BuildJson(bool includeLoadouts) {
	g_json.clear();
	g_json.reserve(includeLoadouts ? (256 + g_players.size() * 768) : (128 + g_players.size() * 160));
	g_json += "{\"target\":";
	AppendInt(g_json, g_target.controller);
	g_json += ",\"source\":\"";
	g_json += TM::SourceName(g_target.source);
	g_json += "\",\"spectated\":";
	AppendInt(g_json, g_spectated);
	g_json += ",\"players\":[";
	bool first = true;
	for (const Player& p : g_players) {
		if (!first) g_json.push_back(',');
		first = false;
		const bool lastSeen = !p.alive && g_lastAlive.count(p.key) != 0;
		g_json += "{\"controller\":";
		AppendInt(g_json, p.controller);
		g_json += ",\"pawn\":";
		AppendInt(g_json, p.pawn);
		g_json += ",\"alive\":";
		g_json += (p.alive ? "true" : "false");
		g_json += ",\"team\":";
		AppendInt(g_json, p.team);
		g_json += ",\"slot\":";
		AppendInt(g_json, p.slot);
		g_json += ",\"name\":\"";
		AppendCustomizeJsonEscaped(g_json, p.name.c_str());
		g_json += "\",\"key\":\"";
		g_json += p.key;
		g_json += "\",\"steamId\":\"";
		if (p.steam) AppendUint64(g_json, p.steam);
		g_json += "\",\"lastSeen\":";
		g_json += (lastSeen ? "true" : "false");
		g_json += ",\"loadout\":";
		if (includeLoadouts) {
			auto it = g_loadouts.find(p.key);
			if (it != g_loadouts.end() && it->second.valid)
				AppendCustomizeLoadoutJson(g_json, it->second);
			else
				g_json += "null";
		} else {
			g_json += "null";
		}
		g_json.push_back('}');
	}
	g_json += "]}";
	g_jsonDirty = false;
	g_jsonIncludesLoadouts = includeLoadouts;
}

// A dead player's last view: the body's render eye, which keeps the eye position and angles it died
// with. Read through the pawn's virtuals, so guarded.
bool ReadEye(int pawn, double pose[7]) {
	CEntityInstance* e = Ent(pawn);
	if (!IsBodyPawn(e)) return false;
	float o[3] = {}, a[3] = {};
	__try { e->GetRenderEyeOrigin(o); e->GetRenderEyeAngles(a); } __except (1) { return false; }
	if (!(o[0] == o[0]) || (o[0] == 0.0f && o[1] == 0.0f && o[2] == 0.0f)) return false;
	const float fov = CameraBridge_GetGameCameraFov();
	pose[0] = o[0]; pose[1] = o[1]; pose[2] = o[2];
	pose[3] = a[0]; pose[4] = a[1]; pose[5] = 0.0;
	pose[6] = (fov > 1.0f && fov < 179.0f) ? fov : 90.0;
	return true;
}

void ResetAll() {
	TM::ClearPick(g_state);
	g_state.last = -1;
	g_target = TM::Target();
	g_spectated = -1;
	g_players.clear();
	g_prevPlayers.clear();
	g_rows.clear();
	g_loadouts.clear();
	g_lastAlive.clear();
	g_loadoutAge = 0;
	g_poseFrames = 0;
	g_lastTick = -1;
	g_seekSettleFrames = 0;
	g_hasLoadoutSnapshot = false;
	g_lastLoadoutTick = -1;
	g_lastLoadoutProfileRev = 0;
	g_lastLoadoutEntityEpoch = 0;
	g_lastLoadoutRosterRev = 0;
	g_lastFallbackEpoch = 0;
	g_fallbackCooldown = 0;
	g_json = kEmptyJson;
	g_jsonDirty = false;
	g_jsonIncludesLoadouts = false;
	g_wantLoadouts = false;
	++g_rosterRevision;
	++g_stateRevision;
}

void TrackSeeks() {
	int tick = -1;
	if (!g_MirvTime.GetCurrentDemoTick(tick)) return;
	if (g_lastTick >= 0 && std::abs(tick - g_lastTick) > kSeekTicks) {
		const bool back = tick < g_lastTick;
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("customize.seek", "tick %d -> %d: %s %d saved last-alive loadouts", g_lastTick, tick,
				back ? "dropped" : "kept", (int)g_lastAlive.size());
		if (back) {
			if (!g_lastAlive.empty()) {
				g_lastAlive.clear();
				g_jsonDirty = true;
				++g_stateRevision;
			}
		}
		g_seekSettleFrames = kSeekSettleFrames;
		g_hasLoadoutSnapshot = false;
	} else if (g_seekSettleFrames > 0) {
		--g_seekSettleFrames;
	}
	g_lastTick = tick;
}

} // namespace

void CustomizeTarget_RunFrame(bool loadouts) {
	if (!CosmeticsRef().InDemoContext()) {
		if (!g_players.empty() || g_state.pick >= 0 || g_state.last >= 0) ResetAll();
		return;
	}
	if (g_poseFrames > 0) {
		--g_poseFrames;
		CameraBridge_SetCameraPose(g_pose[0], g_pose[1], g_pose[2], g_pose[3], g_pose[4], g_pose[5], g_pose[6]);
	}

	g_wantLoadouts = loadouts;
	if (loadouts && !g_jsonIncludesLoadouts) {
		g_jsonDirty = true;
		++g_stateRevision;
	}

	TrackSeeks();
	// Rebuild the roster when the demo bar's rows change, and with each loadout read (entities can
	// lag the rows). When rows are empty, throttle the fallback scan on entity-registry epoch (or
	// every 16 frames if hooks are unavailable) rather than scanning every frame.
	const std::string& rows = NativeDemoBar_Players();
	bool wantRosterRebuild = false;
	if (rows.empty()) {
		if (!g_rows.empty()) {
			g_rows.clear();
			wantRosterRebuild = true;
		} else if (AfxEntityRegistry_Ready()) {
			const uint64_t epoch = AfxEntityRegistry_Epoch();
			if (epoch != g_lastFallbackEpoch || g_loadoutAge <= 1) {
				g_lastFallbackEpoch = epoch;
				wantRosterRebuild = true;
			}
		} else if (--g_fallbackCooldown <= 0 || g_loadoutAge <= 1) {
			g_fallbackCooldown = 16;
			wantRosterRebuild = true;
		}
	} else if (rows != g_rows || g_loadoutAge <= 1) {
		g_rows = rows;
		wantRosterRebuild = true;
	}

	bool rosterChanged = false;
	if (wantRosterRebuild)
		rosterChanged = BuildRoster();

	int eyePawn = -1;
	const int prevSpectated = g_spectated;
	g_spectated = SpectatedController(&eyePawn);
	const TM::Target prev = g_target;
	g_target = TM::Resolve(g_state, g_spectated, [](int c) { return Find(c) != nullptr; });

	const bool changed = prev.controller != g_target.controller || prev.source != g_target.source;
	bool loadoutChanged = false;
	bool lastSeenChanged = false;
	if (changed || --g_loadoutAge <= 0) {
		const auto& cos = CosmeticsRef();
		const uint64_t profRev = cos.ProfileRevision();
		const uint64_t entEpoch = AfxEntityRegistry_Epoch();
		const bool cosmeticsBusy = cos.TickNudgeActive() || cos.WeaponMaterialBusy()
			|| cos.PendingLivePicks() > 0 || cos.OwedCompositeCount() > 0;
		const bool canSkipPaused = !changed && !rosterChanged && !cosmeticsBusy
			&& g_hasLoadoutSnapshot && g_seekSettleFrames == 0 && IsDemoPausedNow()
			&& g_lastTick == g_lastLoadoutTick
			&& profRev == g_lastLoadoutProfileRev
			&& entEpoch == g_lastLoadoutEntityEpoch
			&& g_rosterRevision == g_lastLoadoutRosterRev;
		if (!canSkipPaused) {
			RefreshLoadouts(loadoutChanged, lastSeenChanged);
			g_hasLoadoutSnapshot = true;
			g_lastLoadoutTick = g_lastTick;
			g_lastLoadoutProfileRev = profRev;
			g_lastLoadoutEntityEpoch = entEpoch;
			g_lastLoadoutRosterRev = g_rosterRevision;
		}
		g_loadoutAge = loadouts ? kLoadoutFramesActive : kLoadoutFramesIdle;
	}
	if (changed && MvmDebugLog_Active()) {
		const Player* t = Find(g_target.controller);
		MvmDebugLog_Linef("customize.target",
			"controller=%d (was %d) source=%s name='%s' alive=%d pawn=%d spectated=%d nativePawn=%d nativeMode=%d eyePawn=%d freecam=%d players=%d",
			g_target.controller, prev.controller, TM::SourceName(g_target.source), t ? t->name.c_str() : "",
			t && t->alive ? 1 : 0, t ? t->pawn : -1, g_spectated, NativeDemoBar_SpectatedPawn(),
			NativeDemoBar_ObserverMode(), eyePawn, CameraBridge_GetFreeCamEnabled() ? 1 : 0, (int)g_players.size());
	}
	// Mark JSON dirty only when a visible field changed. When Customize UI is closed (loadouts==false),
	// weapon-only changes still update POD g_lastAlive above (Guardrail #8) without churning JSON for
	// ModelDemo.cpp. JSON is materialized lazily inside CustomizeTarget_StateJson().
	if (rosterChanged || changed || g_spectated != prevSpectated || lastSeenChanged || (loadouts && loadoutChanged)) {
		g_jsonDirty = true;
		++g_stateRevision;
	} else if (!loadouts && loadoutChanged) {
		// Cached g_json still holds pre-close loadouts; force a fresh BuildJson(true) on reopen
		// without churning JSON while the Customize UI stays closed.
		g_jsonIncludesLoadouts = false;
	}
}

void CustomizeTarget_LevelInit() {
	ResetAll();
	CosmeticModelSwap_OnLevelInit();
}

const std::string& CustomizeTarget_StateJson() {
	if (g_jsonDirty)
		BuildJson(g_wantLoadouts);
	return g_json;
}

uint64_t CustomizeTarget_StateRevision() { return g_stateRevision; }

bool CustomizeTarget_Available() { return !g_players.empty(); }

bool CustomizeTarget_Pick(int controller) {
	if (!CosmeticsRef().InDemoContext()) return false;
	if (BuildRoster()) {
		g_jsonDirty = true;
		++g_stateRevision;
	}
	const Player* p = Find(controller);
	if (!p) {
		MvmDebugLog_Linef("customize.pick", "REFUSED controller=%d (not a T/CT player of this demo, %d players)",
			controller, (int)g_players.size());
		return false;
	}
	TM::Pick(g_state, controller, p->alive);
	bool view = false;
	if (p->alive) {
		// CS2's own first person on them: our free cam off and in-eye (MovieMode), then the native
		// spectate the player list uses (Movie/NativeDemoBar runs it on its next frame).
		g_poseFrames = 0;
		MovieModeRef().SetMode(MovieMode::Mode::Default);
		NativeDemoBar_RequestSpectate(controller);
		view = true;
	} else if (p->pawn >= 0 && ReadEye(p->pawn, g_pose)) {
		CameraBridge_SetFreeCamEnabled(true);
		g_poseFrames = 8;
		view = true;
	}
	g_loadoutAge = 0; // the modal reseeds from this player's loadout on the next frame
	g_hasLoadoutSnapshot = false;
	g_jsonDirty = true;
	++g_stateRevision;
	MvmDebugLog_Linef("customize.pick", "controller=%d name='%s' alive=%d pawn=%d view=%s eye=%.1f %.1f %.1f ang=%.1f %.1f",
		controller, p->name.c_str(), p->alive ? 1 : 0, p->pawn,
		!view ? "unchanged (no body found)" : (p->alive ? "first person (CS2 spectate)" : "first person (free cam on the body)"),
		p->alive ? 0.0 : g_pose[0], p->alive ? 0.0 : g_pose[1], p->alive ? 0.0 : g_pose[2],
		p->alive ? 0.0 : g_pose[3], p->alive ? 0.0 : g_pose[4]);
	return true;
}

void CustomizeTarget_RunPickCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* a = (argc >= 4) ? args->ArgV(3) : "";
	if (0 == _stricmp(a, "clear")) {
		TM::ClearPick(g_state);
		g_jsonDirty = true;
		++g_stateRevision;
		advancedfx::Message("%s cosmetics pick: cleared; Customize follows the spectated player again.\n", cmd);
		return;
	}
	char* end = nullptr;
	const long controller = std::strtol(a, &end, 10);
	if (!*a || !end || *end) {
		advancedfx::Warning("usage: %s cosmetics pick <controller index|clear>   (see: %s cosmetics roster)\n", cmd, cmd);
		return;
	}
	if (!CustomizeTarget_Pick((int)controller))
		advancedfx::Warning("%s cosmetics pick: %ld is not a T or CT player of this demo.\n", cmd, controller);
	else
		advancedfx::Message("%s cosmetics pick: controller %ld.\n", cmd, controller);
}

void CustomizeTarget_PrintRoster(const char* cmd) {
	advancedfx::Message("%s cosmetics roster: target=%d source=%s spectated=%d (native pawn %d, observer mode %d, free cam %s)\n",
		cmd, g_target.controller, TM::SourceName(g_target.source), g_spectated,
		NativeDemoBar_SpectatedPawn(), NativeDemoBar_ObserverMode(),
		CameraBridge_GetFreeCamEnabled() ? "on" : "off");
	for (const Player& p : g_players) {
		advancedfx::Message("  controller %d  %s  %-5s  pawn %d  slot %d  %s%s  %s\n",
			p.controller, p.team == 2 ? "T " : "CT", p.alive ? "alive" : "dead", p.pawn, p.slot, p.key.c_str(),
			(!p.alive && g_lastAlive.count(p.key)) ? " (last seen loadout)" : "", p.name.c_str());
	}
}

} // namespace Filmmaker
