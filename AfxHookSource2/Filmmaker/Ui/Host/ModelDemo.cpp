// Fills Ui::DemoModel: the demo's clock, its rounds and event markers, who is watched and how.
//
// The clock comes from the engine (g_MirvTime, the demo file, Render_GetDemoBounds). The roster and the
// spectated player come from Customize's target module (Cosmetics/CustomizeTarget.h).
//
// Rounds and kills come from the demo scans (Demo/DemoScan.h): every round and every kill of the whole
// demo from the first frame, with what has been played so far until the scans are in. Round ends are
// marked from the rounds. Bomb plants come from the demo pre-scan (the Follow Camera's event list) once
// it is in; defuses and explosions, and plants until then, from the game events as the demo plays
// (NativeUi_OnGameEvent, fed by the CGameEventManager hooks in GameEvents.cpp), which also feed the
// scan's played-so-far lists. Played bomb events stamped right after a round start are seek replays and
// are dropped (BuildEvents).

#include "UiModelFill.h"
#include "NativeUiHost.h"

#include "../../Cosmetics/CustomizeTarget.h"
#include "../../Debug/MvmDebugLog.h"
#include "../../Demo/DemoScan.h"
#include "../../Filmmaker.h"
#include "../../Movie/CameraBridge.h"
#include "../../Movie/CameraPath.h"
#include "../../Movie/DemoTimescale.h"
#include "../../Movie/FollowCamera.h"
#include "../../Movie/NativeDemoBar.h"
#include "../../Movie/RagdollBodies.h"
#include "../../Platform/JsonParser.h"
#include "../../Render/RenderCommand.h"
#include "../../WorldReady.h"
#include "../../../MirvTime.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "../../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../../../../Deps/release/prop/cs2/sdk_src/public/igameevents.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

using Ui::DemoModel;

// Bomb markers from the game events, as the demo plays. Main thread (the event hooks run on it).
struct Bombs {
	std::vector<DemoModel::Event> events; // by tick
	std::string demo;                     // the demo they belong to
	unsigned revision = 0;
};

Bombs& B() {
	static Bombs b;
	return b;
}

// The roster: player slot -> name, the names in roster order, the spectated controller's name.
struct Roster {
	std::string json;                       // the CustomizeTarget state it was parsed from
	unsigned revision = 0;
	std::unordered_map<int, std::string> bySlot;
	std::unordered_map<int, std::string> byController;
	std::vector<std::string> names;
	std::vector<DemoModel::Player> playerList;
	std::string spectated;
};

Roster& R() {
	static Roster r;
	return r;
}

void RefreshRoster() {
	Roster& r = R();
	const std::string& json = CustomizeTarget_StateJson();
	if (json == r.json) return;
	r.json = json;
	++r.revision;
	r.bySlot.clear();
	r.byController.clear();
	r.names.clear();
	r.playerList.clear();
	r.spectated.clear();
	JsonValue root;
	if (!JsonParse(json, root)) return;
	if (const JsonValue* players = root.Find("players")) {
		for (const JsonValue& p : players->arr) {
			const JsonValue* name = p.Find("name");
			if (!name || name->type != JsonValue::Type::String || name->str.empty()) continue;
			r.names.push_back(name->str);
			DemoModel::Player pl;
			pl.name = name->str;
			if (const JsonValue* team = p.Find("team")) pl.team = team->AsInt(0);
			if (const JsonValue* alive = p.Find("alive")) pl.alive = alive->AsBool(true);
			r.playerList.push_back(std::move(pl));
			if (const JsonValue* slot = p.Find("slot")) r.bySlot[slot->AsInt(-1)] = name->str;
			if (const JsonValue* ctl = p.Find("controller")) r.byController[ctl->AsInt(-1)] = name->str;
		}
	}
	if (const JsonValue* spec = root.Find("spectated")) {
		auto it = r.byController.find(spec->AsInt(-1));
		if (it != r.byController.end()) r.spectated = it->second;
	}
}

std::string NameOfSlot(int slot) {
	auto it = R().bySlot.find(slot);
	return it != R().bySlot.end() ? it->second : std::string();
}

std::string DemoBaseName(const char* path) {
	if (!path || !path[0]) return std::string();
	const char* lastSlash = std::strrchr(path, '/');
	const char* lastBack = std::strrchr(path, '\\');
	const char* base = path;
	if (lastSlash && lastSlash + 1 > base) base = lastSlash + 1;
	if (lastBack && lastBack + 1 > base) base = lastBack + 1;
	std::string name(base);
	if (name.size() > 4 && 0 == _stricmp(name.c_str() + name.size() - 4, ".dem"))
		name.resize(name.size() - 4);
	return name;
}

void AddBomb(int tick, DemoModel::EventKind kind) {
	Bombs& b = B();
	for (const DemoModel::Event& e : b.events)
		if (e.tick == tick && e.kind == kind) return; // seen before (a scrub back, or both hooks)
	DemoModel::Event e;
	e.tick = tick;
	e.kind = kind;
	auto at = std::upper_bound(b.events.begin(), b.events.end(), tick,
		[](int t, const DemoModel::Event& x) { return t < x.tick; });
	b.events.insert(at, std::move(e));
	++b.revision;
}

int CurrentTick() {
	int tick = 0;
	g_MirvTime.GetCurrentDemoTick(tick);
	return tick;
}

// The model's events: kills (scan), round ends (from the rounds) and bombs (played), by tick.
void BuildEvents(std::vector<DemoModel::Event>& out) {
	out.clear();
	for (const DemoKill& k : DemoScan_Kills()) {
		DemoModel::Event e;
		e.tick = k.tick;
		e.kind = k.headshot ? DemoModel::EventKind::Headshot : DemoModel::EventKind::Kill;
		e.killer = k.killer;
		e.victim = k.victim;
		e.weapon = k.weapon; // the timeline words the tooltip in the active language (EventText)
		out.push_back(std::move(e));
	}
	for (const DemoRound& r : DemoScan_Rounds()) {
		if (r.endTick <= r.startTick) continue; // a round still being played
		DemoModel::Event e;
		e.tick = r.endTick;
		e.kind = DemoModel::EventKind::RoundEnd;
		out.push_back(std::move(e));
	}
	// Bombs. A seek replays the events it skips over and they arrive stamped with the tick it landed
	// on, which for Round < > is a round start: every round then showed the last round's "Bomb planted"
	// at its start. Nothing bomb-related can happen in the first seconds of a round (freeze time alone
	// is longer), so a played bomb event that close to a round start is a replayed one and is dropped.
	// Plants come from the demo pre-scan when it is in (exact ticks for the whole demo); defuses and
	// explosions only exist as played events.
	const std::vector<FollowEventRecord> scanned = FollowCameraRef().EventsSnapshot();
	bool scannedPlants = false;
	for (const FollowEventRecord& r : scanned) {
		if (r.type != "bomb_planted" || r.tick < 0) continue;
		DemoModel::Event e;
		e.tick = r.tick;
		e.kind = DemoModel::EventKind::BombPlant;
		out.push_back(std::move(e));
		scannedPlants = true;
	}
	constexpr int kReplayWindowTicks = 64 * 10;
	for (const DemoModel::Event& e : B().events) {
		if (scannedPlants && e.kind == DemoModel::EventKind::BombPlant) continue;
		DemoRound round;
		if (DemoScan_RoundAt(e.tick, round) && e.tick >= round.startTick && e.tick - round.startTick < kReplayWindowTicks)
			continue;
		out.push_back(e);
	}
	std::stable_sort(out.begin(), out.end(), [](const DemoModel::Event& a, const DemoModel::Event& b) { return a.tick < b.tick; });
}

} // namespace

void NativeUi_OnGameEvent(SOURCESDK::CS2::CGameEvent* event) {
	if (!event || !g_pEngineToClient) return;
	auto demo = g_pEngineToClient->GetDemoFile();
	if (!demo || !(demo->IsPlayingDemo() || demo->IsDemoPaused())) return;
	const char* name = event->GetName();
	if (!name) return;
	const int tick = CurrentTick();
	if (0 == _stricmp(name, "round_start")) { DemoScan_OnRoundStart(tick); return; }
	if (0 == _stricmp(name, "round_end")) { DemoScan_OnRoundEnd(tick); return; }
	if (0 == _stricmp(name, "bomb_planted")) { AddBomb(tick, DemoModel::EventKind::BombPlant); return; }
	if (0 == _stricmp(name, "bomb_defused")) { AddBomb(tick, DemoModel::EventKind::BombDefuse); return; }
	if (0 == _stricmp(name, "bomb_exploded")) { AddBomb(tick, DemoModel::EventKind::BombExplode); return; }
	if (0 != _stricmp(name, "player_death")) return;
	DemoKill k;
	k.tick = tick;
	JsonValue r;
	if (RagdollBodies::EventJson(event, r)) {
		if (R().bySlot.empty()) RefreshRoster();
		const int attacker = RagdollBodies::JInt(r, "attacker");
		const int victim = RagdollBodies::JInt(r, "userid");
		k.victim = NameOfSlot(victim);
		if (attacker != victim) k.killer = NameOfSlot(attacker);
		k.weapon = RagdollBodies::JStr(r, "weapon");
		k.headshot = RagdollBodies::JBool(r, "headshot");
	}
	DemoScan_OnKill(k);
}

namespace Ui {

void FillDemoModel(DemoModel& out) {
	SOURCESDK::CS2::IDemoFile* demo = g_pEngineToClient ? g_pEngineToClient->GetDemoFile() : nullptr;
	const bool loaded = demo && (demo->IsPlayingDemo() || demo->IsDemoPaused());
	static ULONGLONG s_unloadedAt = 0;
	static unsigned s_lastRosterRev = ~0u;
	static unsigned s_scan = ~0u;
	static unsigned s_bombs = ~0u;
	static size_t s_scanned = ~(size_t)0;
	static int s_scannedPoll = 0;
	static const DemoModel* s_lastOut = nullptr;
	if (!loaded) {
		// Seek-blip debounce: demo_gototick briefly reports !IsPlayingDemo() && !IsDemoPaused()
		// mid-seek. Keep rounds/events/players intact across brief blips while the world is ready;
		// wipe immediately on disconnect (!WorldReady()) or once unloaded persists > 1500 ms.
		if (WorldReady() && out.loaded) {
			const ULONGLONG nowMs = GetTickCount64();
			if (!s_unloadedAt) s_unloadedAt = nowMs;
			if (nowMs - s_unloadedAt < 1500ull) {
				out.seeking = true;
				return;
			}
		}
		s_unloadedAt = 0;
		out.loaded = false;
		out.seeking = false;
		if (!out.rounds.empty() || !out.events.empty() || !out.players.empty() || !out.demoName.empty() || !out.map.empty())
			out = DemoModel();
		if (!B().events.empty()) { B().events.clear(); ++B().revision; }
		B().demo.clear();
		s_lastRosterRev = ~0u;
		s_scan = ~0u;
		s_bombs = ~0u;
		s_scanned = ~(size_t)0;
		s_scannedPoll = 0;
		s_lastOut = nullptr;
		return;
	}
	s_unloadedAt = 0;
	out.loaded = true;
	out.seeking = false;

	// A different demo: the bombs and tick bounds seen belong to the old one.
	bool demoChanged = false;
	const bool outChanged = (s_lastOut != &out);
	{
		const char* path = g_pEngineToClient->GetDemoFilePath();
		const std::string now = path ? path : "";
		if (now != B().demo) {
			demoChanged = true;
			B().demo = now;
			B().events.clear();
			++B().revision;
			out.firstTick = 0;
			out.lastTick = 0;
			out.round = 0;
			out.killsComplete = false;
			out.rounds.clear();
			out.events.clear();
			out.demoName = DemoBaseName(path);
			s_scan = ~0u;
			s_bombs = ~0u;
			s_scanned = ~(size_t)0;
			s_scannedPoll = 0;
			if (MvmDebugLog_Active()) MvmDebugLog_Linef("nativeui.model", "demo model reset for %s", now.c_str());
		} else if (outChanged) {
			out.demoName = DemoBaseName(path);
		}
	}

	out.paused = demo->IsDemoPaused();
	{
		const char* lvl = g_pEngineToClient->GetLevelNameShort();
		if (lvl && lvl[0] && std::strcmp(lvl, "<empty>") != 0) {
			if (out.map != lvl) out.map = lvl;
		} else if (demoChanged) {
			out.map.clear();
		}
	}
	out.tick = CurrentTick();
	int first = 0, last = 0;
	if (Render_GetDemoBounds(first, last)) {
		out.firstTick = first;
		out.lastTick = last;
	}
	const float ipt = g_MirvTime.interval_per_tick_get();
	out.tickRate = ipt > 0.0f ? 1.0 / (double)ipt : 64.0;
	out.timescale = DemoTimescale_Get();

	{
		// The pre-scan's bomb plants (BuildEvents) load in the background: start the load, and poll
		// less frequently once events have arrived to avoid repeated full-vector copies.
		size_t scanned = s_scanned;
		if (s_scannedPoll-- <= 0) {
			FollowCameraRef().EnsureEventsLoaded();
			scanned = FollowCameraRef().EventsSnapshot().size();
			s_scannedPoll = (scanned > 0 && scanned != ~(size_t)0) ? 300 : 60;
		}
		if (outChanged || DemoScan_Revision() != s_scan || B().revision != s_bombs || scanned != s_scanned) {
			s_scan = DemoScan_Revision();
			s_bombs = B().revision;
			s_scanned = scanned;
			out.rounds.clear();
			for (const DemoRound& r : DemoScan_Rounds()) {
				DemoModel::Round m;
				m.number = r.number;
				m.startTick = r.startTick;
				m.endTick = r.endTick;
				out.rounds.push_back(m);
			}
			BuildEvents(out.events);
			out.killsComplete = DemoScan_KillsComplete();
		}
	}
	out.round = 0;
	for (const DemoModel::Round& r : out.rounds)
		if (out.tick >= r.startTick) out.round = r.number;

	RefreshRoster();
	if (R().revision != s_lastRosterRev || outChanged) {
		s_lastRosterRev = R().revision;
		out.spectated = R().spectated;
		out.players = R().names;
		out.playerList = R().playerList;
	}
	s_lastOut = &out;

	if (CameraPathRef().OwnsView()) out.view = DemoModel::View::Path;
	else if (FollowCameraRef().OwnsView()) out.view = DemoModel::View::Follow;
	else if (CameraBridge_GetFreeCamEnabled()) out.view = DemoModel::View::FreeCam;
	else {
		const int mode = NativeDemoBar_ObserverMode();
		out.view = mode == 3 ? DemoModel::View::ThirdPerson : (mode == 4 ? DemoModel::View::FreeCam : DemoModel::View::FirstPerson);
	}
}

} // namespace Ui
} // namespace Filmmaker
