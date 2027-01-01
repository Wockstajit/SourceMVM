#include "MvmTest.h"

#include "WorldReady.h"

#include "Movie/ParticleFx.h"
#include "Takes/Takes.h"          // JoinedMatch: past the team choice
#include "Ui/Host/NativeUiHost.h" // the native UI's private-match layout is this harness's menu

#include "../WrpConsole.h"
#include "../../Shared/AfxConsole.h"

#include "../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <atomic>
#include <cstring>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

std::atomic<bool> g_mvmTestActive{ false };

bool PlayingDemo() {
	if (g_pEngineToClient) {
		if (auto pDemo = g_pEngineToClient->GetDemoFile())
			return pDemo->IsPlayingDemo() || pDemo->IsDemoPaused();
	}
	return false;
}

void ExecClientCmd(const char* cmd) {
	if (g_pEngineToClient)
		g_pEngineToClient->ExecuteClientCmd(0, cmd, true);
}

void ExecPracticeSetup(const char* map) {
	ExecClientCmd("mirv_cvar_unlock_sv_cheats");
	ExecClientCmd("sv_cheats 1");
	ExecClientCmd("tv_enable 1"); // bot takes record demos through GOTV, which starts with the map
	if (map && map[0]) {
		char buf[128];
		std::snprintf(buf, sizeof(buf), "map %s", map);
		ExecClientCmd(buf);
	}
	ExecClientCmd("bot_kick");
	ExecClientCmd("bot_quota 4");
	ExecClientCmd("bot_add");
	ExecClientCmd("mp_freezetime 0");
	ExecClientCmd("mp_warmup_end");
	ExecClientCmd("mp_respawn_on_death_ct 1");
	ExecClientCmd("mp_respawn_on_death_t 1");
	ExecClientCmd("mp_buy_anywhere 1");
	ExecClientCmd("mp_buytime 99999");
}

void ArmIfNeeded() {
	if (MvmTest_Active())
		return;
	MvmTest_SetActive(true);
	ExecClientCmd("mirv_cvar_unlock_sv_cheats");
	ExecClientCmd("sv_cheats 1");
}

} // namespace

bool MvmTest_Active() { return g_mvmTestActive.load(std::memory_order_relaxed); }

void MvmTest_SetActive(bool on) { g_mvmTestActive.store(on, std::memory_order_relaxed); }

bool MvmTest_LevelLoaded() {
	if (!g_pEngineToClient)
		return false;
	const char* lvl = g_pEngineToClient->GetLevelNameShort();
	// The main menu is a level of its own, called <empty>: nothing meant for a map may run there.
	return lvl && lvl[0] != '\0' && std::strcmp(lvl, "<empty>") != 0;
}

bool MvmTest_CanUseMenu() {
	return MvmTest_Active() && MvmTest_LevelLoaded() && !PlayingDemo() && WorldReady();
}

void MvmTest_EnsureArmed() { ArmIfNeeded(); }

bool MvmTest_HandleInsertKey() {
	if (PlayingDemo() || !MvmTest_LevelLoaded() || !Takes::JoinedMatch())
		return false;
	ArmIfNeeded();
	// The menu is up but the mouse is on the player or the camera: Insert means "let me use the menu".
	if (NativeUi_LiveUp() && !NativeUi_LiveWantsMouse()) {
		NativeUi_SetLiveCursor(true);
		return true;
	}
	// The native UI's private-match layout (Ui/Host/NativeUiHost.h); it opens holding the mouse.
	NativeUi_HandleConfigVerb("toggle");
	return true;
}

void MvmTest_RunCommand(int argc, advancedfx::ICommandArgs* args) {
	const char* sub = (argc >= 2) ? args->ArgV(1) : "status";

	if (0 == _stricmp(sub, "start")) {
		const char* map = (argc >= 3) ? args->ArgV(2) : nullptr;
		// Private-match only: never arm the FX test harness onto demo playback. Starting
		// with an explicit map is fine (the `map` command leaves the demo), but arming on
		// the CURRENT level while a demo is playing would attach to the demo -- refuse it.
		if ((!map || !map[0]) && PlayingDemo()) {
			advancedfx::Warning("mvm_test: cannot start during demo playback (private-match only). "
				"Pass a map to leave the demo (mvm_test start de_dust2), or use the demo Config panel.\n");
			return;
		}
		MvmTest_SetActive(true);
		if (map && map[0]) {
			ExecPracticeSetup(map);
			advancedfx::Message("mvm_test: started on map '%s'. Camera + Effects menu opening (Insert toggles).\n", map);
		} else if (MvmTest_LevelLoaded()) {
			ExecClientCmd("mirv_cvar_unlock_sv_cheats");
			ExecClientCmd("sv_cheats 1");
			advancedfx::Message("mvm_test: armed on current map. Camera + Effects menu opening (Insert toggles).\n");
		} else {
			ExecPracticeSetup("de_dust2");
			advancedfx::Message("mvm_test: loading de_dust2 with bots. Camera + Effects menu opening (Insert toggles).\n");
		}
		// Open now when the match is already up; after a map load, once it is.
		if (map && map[0]) {
			if (NativeUi_LiveUp()) NativeUi_HandleConfigVerb("off");
			NativeUi_OpenWhenLive(true);
		} else if (!NativeUi_HandleConfigVerb("on")) NativeUi_OpenWhenLive(false); // still loading, or no team yet
		return;
	}

	if (0 == _stricmp(sub, "stop")) {
		if (NativeUi_LiveUp()) NativeUi_HandleConfigVerb("off");
		MvmTest_SetActive(false);
		advancedfx::Message("mvm_test: stopped.\n");
		return;
	}

	if (0 == _stricmp(sub, "menu")) {
		const char* verb = argc >= 3 ? args->ArgV(2) : "toggle";
		if (!MvmTest_CanUseMenu()) {
			advancedfx::Warning("mvm_test menu: needs a running private match (mvm_test start [map]).\n");
			return;
		}
		if (!Takes::JoinedMatch()) {
			advancedfx::Warning("mvm_test menu: pick a team first.\n");
			return;
		}
		if (!NativeUi_HandleConfigVerb(verb))
			advancedfx::Warning("usage: mvm_test menu on|off|toggle\n");
		return;
	}

	if (0 == _stricmp(sub, "status")) {
		const char* lvl = g_pEngineToClient ? g_pEngineToClient->GetLevelNameShort() : nullptr;
		ParticleFx& fx = ParticleFxRef();
		advancedfx::Message(
			"mvm_test: active=%s map='%s' menu=%s fx_master=%s fx_hook=%s\n"
			"Usage: mvm_test start [map] | stop | menu on|off|toggle | status\n",
			MvmTest_Active() ? "yes" : "no",
			lvl ? lvl : "(none)",
			NativeUi_LiveUp() ? (NativeUi_LiveWantsMouse() ? "open (mouse ui)" : "open (mouse game)") : "closed",
			fx.Enabled() ? "on" : "off",
			fx.Installed() ? "armed" : "not armed");
		return;
	}

	advancedfx::Warning("mvm_test: unknown subcommand '%s'. Usage: mvm_test start [map] | stop | menu | status\n", sub);
}

} // namespace Filmmaker

CON_COMMAND(mvm_test, "Offline live-match Camera + Effects testing (mvm_test start [map] | stop | menu | status).") {
	const int argc = args->ArgC();
	Filmmaker::MvmTest_RunCommand(argc, args);
}
