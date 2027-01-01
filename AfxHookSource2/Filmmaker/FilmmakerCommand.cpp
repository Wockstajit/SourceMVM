// Console command surface for the filmmaker demo browser: mirv_filmmaker.
// Kept in its own translation unit; registers via the CON_COMMAND macro.

#include "AgentCommand.h"          // "agent": the MCP bridge's requests
#include "FilmmakerDebugCommand.h" // MvmCommandTrace (the mvm_debug post-command state dumper)
#include "FilmmakerHealth.h"       // "health": did the version-coupled machinery resolve?
#include "Debug/GpuPassProfiler.h" // "gpuprofile": GPU time of the hook's own passes
#include "Filmmaker.h"
#include "EasterEggs/EasterEggs.h"
#include "EasterEggs/Osu/OsuGame.h"
#include "Onboarding/Onboarding.h"
#include "Demo/DemoLibrary.h"
#include "Demo/DemoEntry.h"
#include "Demo/DemoProjectStore.h"
#include "Demo/PlayingDemoPath.h"
#include <filesystem>
#include "../hlaeFolder.h"
#include "Panorama/FilmmakerMenu.h"
#include "Panorama/PanoramaBridge.h"
#include "Ui/Host/UiLayoutSetting.h" // "layout": the native UI's Studio / Viewfinder choice
#include "Ui/Host/NativeUiHost.h"// "ui": CS2's native UI; "editor" / "config" open its workspaces
#include "Localization/Localization.h"
#include "Input/Keybinds.h"
#include "Movie/GraphExpHost.h" // GraphEditor_RunCommand
#include "PlayMenu/PlayMenuHud.h"
#include "Community/CommunityHud.h"
#include "Community/ToolVersion.h"
#include "Platform/TextEncoding.h"
#include "Movie/CamPathShake.h"
#include "Movie/CameraPath.h"
#include "Movie/CameraTracks.h"
#include "Movie/SceneKeys.h"
#include "Movie/SceneRig.h"
#include "Props/Props.h"
#include "Takes/Takes.h" // "takes": bots that perform what you recorded, in a private match
#include "SceneEditor/SceneEditor.h"
#include "Movie/FollowCamera.h"
#include "Movie/ViewFx.h"
#include "Movie/SmoothView.h"
#include "Movie/DemoAimResampler.h"
#include "Movie/SmoothViewTest.h"
#include "Panorama/AimCrosshairHud.h"
#include "Movie/RecoilPivotMarker.h"
#include "Lens/LensFx.h"
#include "Movie/CameraShakeStack.h"
#include "Movie/HandheldCam.h"
#include "Movie/WeaponRecoil.h"
#include "Movie/WeaponBobProbe.h"
#include "Movie/WeaponBob.h"
#include "Movie/WeaponPivot.h"
#include "Movie/ParticleFx.h"
#include "Movie/LowFpsSim.h"      // "lowfps": ragdolls at real speed below 64 fps
#include "Movie/RagdollPhysics.h" // "ragdollphys": gravity/friction/limit/collide convar knobs
#include "Movie/RagdollWeapon.h"  // "ragdollweapon": held death weapon + visual discharge
#include "Movie/DeathAnimations.h" // "deathanim": clip-exact death animations, then ragdoll
#include "Movie/NervousSystem.h" // "nervous": post-death reactions on the ground
#include "Movie/MethodActing.h"   // "methodacting": fire squint + idle blinking on living players
#include "Movie/MovieMode.h"
#include "Debug/MvmDebugLog.h"
#include "Movie/DemoEndHold.h"
#include "Movie/PlaybackLoop.h"
#include "Movie/TimelineCues.h"   // "cue": named marks on the native timeline's ruler
#include "Movie/DemoTimescale.h"
#include "Movie/DemoScrub.h"
#include "Demo/DemoKeyframes.h"
#include "MouseCapture.h"
#include "Movie/FirstPersonLegs.h"
#include "Movie/HudBlackout.h"
#include "Movie/KillFeed.h"
#include "Cosmetics/CosmeticOverrideSystem.h"
#include "World/WorldCommand.h" // "world": lighting / atmosphere / weather + update-day health
#include "Environment/EnvironmentScene.h"
#include "RtLighting/RtLightingPipeline.h"
#include "Heatmap/RoundHeatmap.h" // "heatmap": where the round's players walked, on the floor
#include "AltEnvironment/AltEnvironment.h" // "altenv": the demo plays on another map
#include "Demo/DemoCsgoPort.h"             // "csgoport": CS:GO demo pre-launch map picker & port
#include "WorldWarp/WorldWarp.h"
#include "WorldDecals/WorldDecals.h"
#include "EffectNodes/EffectNodes.h"
#include "EventFx/EventFx.h"
#include "Config/FilmmakerSettingsStore.h"
#include "Config/EffectsPersistence.h" // "effects": carry EFFECTS settings across a demo change
#include "Render/RenderCommand.h"
#include "Window/WindowResize.h" // "window": free window resizing + size/aspect readout
#include "Panorama/UiLiveReload.h"

#include "../ClientEntitySystem.h"
#include "../RenderSystemDX11Hooks.h"
#include "../WrpConsole.h"
#include "../../Shared/AfxConsole.h"

#include <string>
#include <unordered_map>
#include <vector>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <cstring>
namespace {

struct SubcmdHash {
	size_t operator()(const char* s) const noexcept {
		if (!s) return 0;
		uint64_t h = 14695981039346656037ULL;
		for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
			unsigned char c = *p;
			if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + ('a' - 'A'));
			h ^= c;
			h *= 1099511628211ULL;
		}
		return static_cast<size_t>(h);
	}
};

struct SubcmdEq {
	bool operator()(const char* a, const char* b) const noexcept {
		if (a == b) return true;
		if (!a || !b) return false;
		return 0 == _stricmp(a, b);
	}
};

using SubcmdHandler = void(*)(int argc, advancedfx::ICommandArgs* args, const char* cmd);

std::string FormatDuration(int seconds) {
	if (seconds <= 0)
		return "?";
	char buf[32];
	snprintf(buf, sizeof(buf), "%d:%02d", seconds / 60, seconds % 60);
	return buf;
}

void PrintHelp(const char* cmd) {
	advancedfx::Message(
		"%s scan - (re)scan the CS2 install + your folders for demos.\n"
		"%s list - list discovered demos with their index.\n"
		"%s folders - show the scanned folders.\n"
		"%s addfolder [path] - add a quoted folder path, or open a folder picker.\n"
		"%s removefolder <index> - remove a saved folder (see 'folders').\n"
		"%s watch <index> - play the demo at <index> (see 'list').\n"
		"%s project [status] - show the source_mvm project folder for the playing demo.\n"
		"%s hide <index> - remove a demo from the list (the .dem file is KEPT on disk).\n"
		"%s hidden - list removed demos.\n"
		"%s unhideall - restore every removed demo.\n"
		, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd
	);
	advancedfx::Message(
		"Panorama UI:\n"
		"%s ui - open the demos page (while a demo/map is loaded).\n"
		"%s ui_status - show Panorama bridge status.\n"
		"%s ui_rebuild - rebuild the Panorama UI next frame.\n"
		"%s ui_eval <panorama js> - run Panorama JS in the UI context (live REPL).\n"
		"%s ui_context <hex> - (advanced) pin a context CUIPanel* by address.\n"
		"%s play [status|rebuild|rescan|ws ...|eval <js>] - main-menu Play page: the\n"
		"   Practice + Workshop Maps strip and the workshop map sort/filter sidebar.\n"
		"%s health [verbose] - did the version-coupled machinery resolve against THIS CS2\n"
		"   build? Run it first when things broke after a game update (see\n"
		"   Docs/agent/cs2-update-recovery.md).\n"
		"%s whatsnew [reset] - print the installed version and open the What's new popup on the\n"
		"   main menu; reset first forgets the version last seen, as after an update.\n"
		, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd
	);
	advancedfx::Message(
		"%s gpuprofile [on|off|reset] - GPU time of the hook's own render passes, most\n"
		"   expensive first, beside the GPU frame (also in health while on).\n"
		, cmd
	);
	advancedfx::Message(
		"Movie director (in a demo):\n"
		"%s hud [on|off|toggle] - show/hide the camera help/status panel (also F8).\n"
		"   Scroll = cycle CS2's First person / Chase / Free cam (hold a mouse button to look around);\n"
		"   LMB/RMB = next/prev player; X = X-ray, off by default in demos;\n"
		"   Space = pause/resume; Left/Right = skip -/+5s.\n"
		"%s speedbar [on|off|toggle] - inline demo-bar speed buttons (off = native dropdown).\n"
		"%s mouse free|click|game|toggle|state - cursor modes. Default is CLICK: the desktop cursor\n"
		"                             stays yours until you click into the game. `game` = CS2's normal grab.\n"
		"%s timescale [<v>]         - demo playback speed; keeps all three speed scrubbers in step.\n"
		"%s endhold [on|off|toggle|status|postgame on|off|phase <n>] - stop before CS2's end-of-match\n"
		"                             screens (and before the demo's stop record); play again = restart.\n"
		"%s skip back|forward      - skip the demo -/+5s (also the demo bar's -5s / +5s buttons).\n"
		// SIX %s above (hud / speedbar / mouse / timescale / endhold / skip) -- count them
		// against this list whenever a line is added. A short list here is not a cosmetic bug: the
		// missing argument is read as a char* and dereferenced.
		, cmd, cmd, cmd, cmd, cmd, cmd
	);
	advancedfx::Message(
		"Camera markers / dolly path (in free cam):\n"
		"   K = place, L = delete aimed, F = edit aimed.\n"
		"%s marker [...] - full marker/path control (run for sub-help).\n"
		"%s camtl [...] - camera timeline scrubber (scrub, keys, easing; run for sub-help).\n"
		"mirv_filmmaker camtracks [...] - more cameras per demo (Cam A, Cam B, ...) and the cuts between them (run for sub-help).\n"
		"%s editor [on|off|toggle] - dedicated CAMERA EDITOR workspace (preview + inspector + graph editor).\n"
		"%s editor scale [on|off|toggle] - TRUE scaled preview viewport (whole frame shrunk, not a crop).\n"
		"%s layout [studio|viewfinder|toggle] - the UI's panels docked around the framed game (Studio), or glass cards over the full-screen game (Viewfinder).\n"
		"mirv_filmmaker ui open [camera|config|render|<section key>] | close | toggle [..] | status - the native filmmaker UI in a demo.\n"
		"mirv_filmmaker ui flag <id> 0|1 | value <id> <n> - set a native panel's state (open a group, pick a card: value config.look.card 5).\n"
		"mirv_filmmaker cue add <tick> [name] | remove <tick> | rename <tick> [name] | clear | list - named marks on the timeline ruler.\n"
		"%s editor hud [hidden|game|full|cycle] - game UI behind the editor: hide all, in-game (the player's own HUD: round radar, their crosshair, no spectator panels), or full.\n"
		"%s editor debug [on|off|toggle] - viewport/HUD debug overlay (window/render-target/viewport numbers; compare vs normal game viewport).\n"
		"%s config [on|off|toggle] - the native UI's CONFIG workspace (a demo or a private match).\n"
		"%s viewfx sway|deadzone [<0-150>|off] - viewmodel-feel modifiers, as an intensity percent.\n"
		"%s smoothview [...] - Smooth View camera module: aim follow, breathing, tilt, fall/jump (run for sub-help).\n"
		"%s aimresample [on|off|lag|state] - rebuild the demo's recorded aim into a continuous per-frame signal (fixes viewmodel/crosshair jitter).\n"
		"%s smoothtest [start|stop] - one-shot capture for a live-vs-demo Smooth View comparison (run for sub-help).\n"
		"%s fx [...] - particle-effect toggles: impacts/tracers/muzzle/blood/explosions/molotov per-category On|Less|Off (run for sub-help; also in the Config panel).\n"
		"%s effects [keep on|off] [on|off] [reapply] [status] - carry the whole EFFECTS tab into the next demo (default on). `effects off` makes the module inert.\n"
		"%s ragdoll [on|off|toggle|preset|impact|grip|resistance|momentum|collapse|weight|variation|motion|status|reset] - procedural death physics and optional CS2-body motion guidance (also in Config).\n"
		"%s ragdollweapon keep|fire|chance|firems|holdms|state|reset - timed death weapon and visual discharge.\n"
		"%s methodacting [on|off|toggle|blink|squint|hold|attack|release|blinkrate] - players squint while\n"
		"    firing and blink while idle; eyes only (run for sub-help; also in Config).\n"
		"%s fisheye [on|off|toggle|state] - barrel-distortion lens pass (GoPro-style wide-angle look).\n"
		"%s pivotorb recoil|bob [on|off|toggle] [auto on|off] - world-space marker at that effect's\n"
		"    hinge; amber for recoil, cyan for bob.\n"
		"%s follow [...] - place and control a Follow / Lock-On camera.\n"
		"%s handheld [...] - handheld camera: procedural drift + baked motion-capture curves (run for sub-help; also in Config).\n"
		"%s recoil [...] - camera + weapon kick on the spectated player's shots (run for sub-help; also in Config).\n"
		"%s camshake state|reset|off - shared diagnostics for the shake layers above.\n"
		"%s pathshake [...] - GTA V shake styles ON A CAMERA KEYFRAME (right-click a timeline diamond; run for sub-help).\n"
		"%s render [...] - camera-editor render workflow (status, range, camera, start, cancel; run for sub-help).\n"
		"%s window [...] - free window resizing + the live size/aspect-ratio readout (run for sub-help).\n"
		"%s onboarding [...] - Clappy's short tour, also mvm_onboarding (restart, off, reset, status).\n"
		, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd
	);
	advancedfx::Message("%s legs [on|off|toggle] - draw your legs in first person (also in Config > Viewmodel).\n", cmd);
}

void DoUiStatus() {
	auto& b = Filmmaker::Menu().Bridge();
	advancedfx::Message(
		"filmmaker Panorama UI:\n"
		"  engine resolved   : %s\n"
		"  RunScript resolved: %s\n"
		"  context panel     : %p %s\n"
		"  built             : %s\n",
		b.HasEngine() ? "yes" : "no",
		b.HasRunScript() ? "yes" : "no",
		b.ContextPanel(),
		b.ContextPanel() ? "" : "(none yet - load a demo/map so the HUD panel exists)",
		Filmmaker::Menu().IsBuilt() ? "yes" : "no");
}

void DoList() {
	auto entries = Filmmaker::Library().Snapshot();
	if (Filmmaker::Library().IsScanning())
		advancedfx::Message("(scan in progress, list may be incomplete)\n");
	if (entries.empty()) {
		advancedfx::Message("No demos found yet. Try 'mirv_filmmaker scan'.\n");
		return;
	}
	advancedfx::Message("idx | map | length | scoreboard | file\n");
	for (size_t i = 0; i < entries.size(); ++i) {
		const Filmmaker::DemoEntry& e = entries[i];
		advancedfx::Message("%zu | %s | %s | %s | %s\n",
			i,
			e.map.empty() ? "?" : e.map.c_str(),
			FormatDuration(e.durationSeconds).c_str(),
			e.hasScoreboard ? "yes" : "no",
			e.fileName.c_str());
	}
	advancedfx::Message("%zu demo(s).\n", entries.size());
}

void DoFolders() {
	advancedfx::Message("install root (always scanned): %s\n",
		Filmmaker::WideToUtf8(Filmmaker::Library().InstallRoot()).c_str());
	auto folders = Filmmaker::Library().Folders();
	if (folders.empty()) {
		advancedfx::Message("no extra folders added.\n");
		return;
	}
	for (size_t i = 0; i < folders.size(); ++i)
		advancedfx::Message("%zu | %s\n", i, Filmmaker::WideToUtf8(folders[i]).c_str());
}

// Offline demo-only cosmetics override. All parsing + application now lives in the Cosmetics
// module (Filmmaker/Cosmetics/*). The override store is keyed by SteamID so cosmetics follow the
// player across pawn recreation / round resets / death / observer switches / demo seeks. See
// Filmmaker::Cosmetics_RunCommand for the full grammar
// (enabled|status|debug|clear|clearPlayer|target|player <steamId> weapon|knife|gloves|agent ...).
void DoCosmetics(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	Filmmaker::Cosmetics_RunCommand(argc, args, cmd);
}

void DoRemoveFolder(const char* arg) {
	int index = atoi(arg);
	auto folders = Filmmaker::Library().Folders();
	if (index < 0 || index >= (int)folders.size()) {
		advancedfx::Warning("mirv_filmmaker: no folder at index %d (see 'folders')\n", index);
		return;
	}
	if (Filmmaker::Library().RemoveFolder(folders[index])) {
		advancedfx::Message("removed folder %s\n", Filmmaker::WideToUtf8(folders[index]).c_str());
		Filmmaker::RequestRescan();
	}
}

} // namespace

CON_COMMAND(mirv_filmmaker, "Browse and play CS2 demos (filmmaker tool).") {
	const char* cmd = args->ArgV(0);
	const int argc = args->ArgC();
	// Before the trace: a request arrives in many pieces, and the commands it runs are traced themselves.
	if (argc >= 2 && 0 == _stricmp(args->ArgV(1), "agent")) {
		Filmmaker::Agent_RunCommand(args);
		return;
	}
	Filmmaker::MvmCommandTrace trace(args);

	if (argc < 2) {
		PrintHelp(cmd);
		return;
	}

	const char* sub = args->ArgV(1);
	if (!sub) {
		PrintHelp(cmd);
		return;
	}

	auto handleScan = [](int, advancedfx::ICommandArgs*, const char*) {
		Filmmaker::RequestRescan();
		advancedfx::Message("mirv_filmmaker: scan requested.\n");
	};

	static const std::unordered_map<const char*, SubcmdHandler, SubcmdHash, SubcmdEq> kDispatch = {
		{ "scan", handleScan },
		{ "rescan", handleScan },
		{ "list", [](int, advancedfx::ICommandArgs*, const char*) { DoList(); } },
		{ "folders", [](int, advancedfx::ICommandArgs*, const char*) { DoFolders(); } },
		{ "addfolder", [](int argc, advancedfx::ICommandArgs* args, const char*) {
			if (argc >= 3) {
				const auto folder = Filmmaker::Utf8ToWide(args->ArgV(2));
				std::error_code ec;
				if (!std::filesystem::is_directory(std::filesystem::path(folder), ec)) {
					advancedfx::Warning("mirv_filmmaker: folder does not exist or cannot be read.\n");
					return;
				}
				Filmmaker::Library().AddFolder(folder);
				Filmmaker::RequestRescan();
				advancedfx::Message("mirv_filmmaker: demo folder added; scan requested.\n");
			} else {
				Filmmaker::RequestAddFolder();
				advancedfx::Message("mirv_filmmaker: opening folder picker...\n");
			}
		} },
		{ "removefolder", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			if (argc < 3) { advancedfx::Warning("usage: %s removefolder <index>\n", cmd); return; }
			DoRemoveFolder(args->ArgV(2));
		} },
		{ "watch", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			if (argc < 3) { advancedfx::Warning("usage: %s watch <index>\n", cmd); return; }
			Filmmaker::Watch((size_t)atoi(args->ArgV(2)));
		} },
		{ "project", [](int, advancedfx::ICommandArgs*, const char*) {
			const std::wstring root = Filmmaker::DemoProjectStore_Root();
			const std::wstring playing = Filmmaker::PlayingDemoPath();
			std::wstring dir;
			if (!playing.empty())
				dir = Filmmaker::DemoProjectStore_ProjectDirectory(Filmmaker::ProjectGame::Cs2, playing);
			advancedfx::Message("mirv_filmmaker: project root %s\n", Filmmaker::WideToUtf8(root).c_str());
			if (!playing.empty())
				advancedfx::Message("  playing %s\n  folder  %s\n",
					Filmmaker::WideToUtf8(playing).c_str(), Filmmaker::WideToUtf8(dir).c_str());
			else
				advancedfx::Message("  no demo playing\n");
		} },
		{ "hide", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			if (argc < 3) { advancedfx::Warning("usage: %s hide <index>\n", cmd); return; }
			const size_t idx = (size_t)atoi(args->ArgV(2));
			if (Filmmaker::Library().HideDemo(idx))
				advancedfx::Message("mirv_filmmaker: removed demo %zu from the list (file kept on disk).\n", idx);
			else
				advancedfx::Warning("mirv_filmmaker: no demo at index %zu (or already removed).\n", idx);
		} },
		{ "fphide", [](int argc, advancedfx::ICommandArgs* args, const char*) {
			if (argc < 3) {
				advancedfx::Message("mirv_filmmaker: fphide = %s (hide first-person arms/gun while free cam is detached).\n",
					Filmmaker::FpHideWhenDetached() ? "on" : "off");
				return;
			}
			const char* v = args->ArgV(2);
			const bool on = (0 == _stricmp(v, "toggle")) ? !Filmmaker::FpHideWhenDetached() : (0 == _stricmp(v, "on"));
			Filmmaker::SetFpHideWhenDetached(on);
			advancedfx::Message("mirv_filmmaker: fphide = %s.\n", on ? "on" : "off");
		} },
		{ "legs", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			if (argc >= 3) {
				const char* v = args->ArgV(2);
				if (0 == _stricmp(v, "toggle")) Filmmaker::FirstPersonLegs_SetShown(!Filmmaker::FirstPersonLegs_Shown());
				else if (0 == _stricmp(v, "on")) Filmmaker::FirstPersonLegs_SetShown(true);
				else if (0 == _stricmp(v, "off")) Filmmaker::FirstPersonLegs_SetShown(false);
				else { advancedfx::Warning("usage: %s legs [on|off|toggle]\n", cmd); return; }
			}
			advancedfx::Message("mirv_filmmaker: first-person legs = %s (third person always keeps them).\n",
				Filmmaker::FirstPersonLegs_Shown() ? "on" : "off");
		} },
		{ "world", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::World_RunCommand(argc, args, cmd); } },
		{ "environment", [](int, advancedfx::ICommandArgs* args, const char*) { Filmmaker::Environment::RunCommand(args); } },
		{ "heatmap", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Heatmap::RunCommand(argc, args, cmd); } },
		{ "altenv", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::AltEnvironment::RunCommand(argc, args, cmd); } },
		{ "csgoport", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::DemoCsgoPort_RunCommand(argc, args, cmd); } },
		{ "worldwarp", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::WorldWarp_RunCommand(argc, args, cmd); } },
		{ "decals", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::WorldDecals::RunCommand(argc, args, cmd); } },
		{ "nodes", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::EffectNodes::RunCommand(argc, args, cmd); } },
		{ "eventfx", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::EventFx_RunCommand(argc, args, cmd); } },
		{ "lowfps", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::LowFpsSim_RunCommand(argc, args, cmd); } },
		{ "ragdollphys", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::RagdollPhysics_RunCommand(argc, args, cmd); } },
		{ "deathanim", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::DeathAnimations_RunCommand(argc, args, cmd); } },
		{ "nervous", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::NervousSystem_RunCommand(argc, args, cmd); } },
		{ "ragdollweapon", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::RagdollWeapon_RunCommand(argc, args, cmd); } },
		{ "methodacting", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::MethodActing_RunCommand(argc, args, cmd); } },
		{ "health", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Filmmaker_RunHealthCommand(argc, args, cmd); } },
		{ "gpuprofile", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			const char* mode = argc >= 3 ? args->ArgV(2) : "";
			if (0 == _stricmp(mode, "on")) Filmmaker::GpuProfile::SetEnabled(true);
			else if (0 == _stricmp(mode, "off")) Filmmaker::GpuProfile::SetEnabled(false);
			else if (0 == _stricmp(mode, "reset")) Filmmaker::GpuProfile::Reset();
			else if (*mode) { advancedfx::Message("%s gpuprofile [on|off|reset]\n", cmd); return; }
			Filmmaker::GpuProfile::Print();
		} },
		{ "pumpstatus", [](int, advancedfx::ICommandArgs*, const char*) {
			uint64_t renderCalls = 0, mainCalls = 0, scans = 0;
			Filmmaker::PumpStatus(renderCalls, mainCalls, scans);
			auto entries = Filmmaker::Library().Snapshot();
			advancedfx::Message("filmmaker pumps:\n");
			advancedfx::Message("  render pump (Before_Present): %llu\n", (unsigned long long)renderCalls);
			advancedfx::Message("  main pump                   : %llu\n", (unsigned long long)mainCalls);
			advancedfx::Message("  scans started               : %llu\n", (unsigned long long)scans);
			advancedfx::Message("  scanning now                : %s\n", Filmmaker::Library().IsScanning() ? "yes" : "no");
			advancedfx::Message("  demos in list               : %zu\n", entries.size());
			if (renderCalls == 0)
				advancedfx::Warning("  RENDER PUMP IS DEAD - the Present/scenesystem hooks did not install.\n");
		} },
		{ "hidden", [](int, advancedfx::ICommandArgs*, const char*) {
			auto hidden = Filmmaker::Library().HiddenDemos();
			if (hidden.empty()) {
				advancedfx::Message("mirv_filmmaker: no removed demos.\n");
			} else {
				advancedfx::Message("mirv_filmmaker: %zu removed demo(s) (re-add the folder to restore):\n", hidden.size());
				for (const auto& p : hidden)
					advancedfx::Message("  %s\n", Filmmaker::WideToUtf8(p).c_str());
			}
		} },
		{ "unhideall", [](int, advancedfx::ICommandArgs*, const char*) {
			const size_t n = Filmmaker::Library().UnhideAll();
			advancedfx::Message("mirv_filmmaker: restored %zu removed demo(s).\n", n);
			Filmmaker::RequestRescan();
		} },
		{ "ui", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			if (argc >= 3) {
				// CS2's native UI: open [camera|config|render] | close | toggle | status (Ui/Host/NativeUiHost.h).
				Filmmaker::NativeUi_RunCommand(argc, args, cmd);
			} else {
				Filmmaker::Menu().RequestShow();
				advancedfx::Message("mirv_filmmaker: opening demos page (must be in a demo/map).\n");
			}
		} },
		{ "whatsnew", [](int argc, advancedfx::ICommandArgs* args, const char*) {
			const bool reset = argc >= 3 && 0 == _stricmp(args->ArgV(2), "reset");
			Filmmaker::Menu().RequestWhatsNew(reset);
			advancedfx::Message("mirv_filmmaker: SOURCE:MVM %s%s. What's new opens on the main menu.\n",
				Filmmaker::ToolVersion_Label().c_str(), reset ? ", last seen version forgotten" : "");
		} },
		{ "demoprobe", [](int, advancedfx::ICommandArgs*, const char*) {
			// Diagnostic: dump the demo-path candidates the engine-scan finds for the playing demo,
			// plus the final resolved path. Used to verify / tune ResolvePlayingDemoPath().
			Filmmaker::DebugProbePlayingDemoPath();
		} },
		{ "ui_status", [](int, advancedfx::ICommandArgs*, const char*) { DoUiStatus(); } },
		{ "ui_context", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			if (argc < 3) { advancedfx::Warning("usage: %s ui_context <hex>\n", cmd); return; }
			Filmmaker::Menu().Bridge().SetContextPanel((void*)(uintptr_t)strtoull(args->ArgV(2), nullptr, 16));
			Filmmaker::Menu().RequestRebuild();
			DoUiStatus();
		} },
		{ "ui_rebuild", [](int, advancedfx::ICommandArgs*, const char*) {
			Filmmaker::Menu().RequestRebuild();
			advancedfx::Message("mirv_filmmaker: UI rebuild requested.\n");
		} },
		{ "ui_eval", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			if (argc < 3) { advancedfx::Warning("usage: %s ui_eval <panorama js>\n", cmd); return; }
			std::string js;
			for (int i = 2; i < argc; ++i) { if (i > 2) js += ' '; js += args->ArgV(i); }
			Filmmaker::Menu().RequestEval(js);
			advancedfx::Message("mirv_filmmaker: queued ui_eval (%zu chars).\n", js.size());
		} },
		{ "hud", [](int argc, advancedfx::ICommandArgs* args, const char*) {
			// Show/hide the in-game movie-director help/status panel.
			// Bind it to a key, e.g.  bind "h" "mirv_filmmaker hud toggle"
			const char* arg = (argc >= 3) ? args->ArgV(2) : "toggle";
			if (0 == _stricmp(arg, "on") || 0 == _stricmp(arg, "1")) Filmmaker::MovieHud_Set(true);
			else if (0 == _stricmp(arg, "off") || 0 == _stricmp(arg, "0")) Filmmaker::MovieHud_Set(false);
			else Filmmaker::MovieHud_Toggle();
			advancedfx::Message("mirv_filmmaker: movie HUD %s.\n", Filmmaker::MovieHud_Visible() ? "shown" : "hidden");
		} },
		{ "speedbar", [](int argc, advancedfx::ICommandArgs* args, const char*) {
			// Inline demo-bar speed buttons; off restores the native timescale dropdown.
			const char* arg = (argc >= 3) ? args->ArgV(2) : "toggle";
			if (0 == _stricmp(arg, "on") || 0 == _stricmp(arg, "1")) Filmmaker::DemoSpeedBar_Set(true);
			else if (0 == _stricmp(arg, "off") || 0 == _stricmp(arg, "0")) Filmmaker::DemoSpeedBar_Set(false);
			else Filmmaker::DemoSpeedBar_Toggle();
			advancedfx::Message("mirv_filmmaker: demo speed buttons %s.\n", Filmmaker::DemoSpeedBar_Enabled() ? "on" : "off");
		} },
		{ "play", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::PlayMenu_RunCommand(argc, args, cmd); } },
		{ "community", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Community_RunCommand(argc, args, cmd); } },
		{ "killfeed", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::KillFeed_RunCommand(argc, args, cmd); } },
		{ "blackout", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			// F8's console twin: clear every overlay (ours, the gameplay HUD and the demo bar).
			// NOT named "hud" -- that subcommand already exists above and toggles only the
			// movie-director CONTROLS card, so a second "hud" branch here was simply unreachable.
			Filmmaker::HudBlackout_RunCommand(argc, args, cmd);
		} },
		{ "xray", [](int argc, advancedfx::ICommandArgs* args, const char*) {
			// The X-ray chip: on / off / toggle. Goes through MovieMode so the X key and the chip share one state
			// (a bare spec_show_xray left the chip reading "off" forever, so it could only ever turn X-ray on).
			Filmmaker::MovieMode& mm = Filmmaker::MovieModeRef();
			const char* how = argc >= 3 ? args->ArgV(2) : "toggle";
			const bool on = 0 == _stricmp(how, "on") || 0 == strcmp(how, "1") ? true
				: 0 == _stricmp(how, "off") || 0 == strcmp(how, "0") ? false : !mm.GetXray();
			mm.SetXray(on);
			if (Filmmaker::MvmDebugLog_Active()) Filmmaker::MvmDebugLog_Linef("movie.xray", "chip -> %s", on ? "on" : "off");
		} },
		{ "mouse", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::MouseCapture_RunCommand(argc, args, cmd); } },
		{ "window", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::WindowResize_RunCommand(argc, args, cmd); } },
		{ "keyframes", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			// Keyframed demo copies for one-frame backward seeks -- see Demo/DemoKeyframes.h.
			if (argc >= 4 && 0 == _stricmp(args->ArgV(3), "switch")) Filmmaker::DemoKeyframes_SwitchNow();
			else Filmmaker::DemoKeyframes_RunCommand(argc, args, cmd);
		} },
		{ "scrub", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::DemoScrub_RunCommand(argc, args, cmd); } },
		{ "timescale", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::DemoTimescale_RunCommand(argc, args, cmd); } },
		{ "endhold", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::DemoEndHold_RunCommand(argc, args, cmd); } },
		{ "skip", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			// The native bar's -/+ buttons and the arrow keys share one step and one path.
			const char* dir = (argc >= 3) ? args->ArgV(2) : "";
			if (0 == _stricmp(dir, "back")) Filmmaker::MovieModeRef().SkipSeconds(-1);
			else if (0 == _stricmp(dir, "forward")) Filmmaker::MovieModeRef().SkipSeconds(+1);
			else advancedfx::Message("%s skip back|forward\n", cmd);
		} },
		{ "loop", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::PlaybackLoop_RunCommand(argc, args, cmd); } },
		{ "cue", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::TimelineCues_RunCommand(argc, args, cmd); } },
		{ "marker", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Marker_RunCommand(argc, args, cmd); } },
		{ "camtl", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::CameraTimeline_RunCommand(argc, args, cmd); } },
		{ "camtracks", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::CameraTracks_RunCommand(argc, args, cmd); } },
		{ "follow", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Follow_RunCommand(argc, args, cmd); } },
		{ "cosmetics", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { DoCosmetics(argc, args, cmd); } },
		{ "grapheditor", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::GraphEditor_RunCommand(argc, args, cmd); } },
		{ "scenekeys", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::SceneKeys_RunCommand(argc, args, cmd); } },
		{ "rig", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::SceneRig_RunCommand(argc, args, cmd); } },
		{ "takes", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Takes::RunCommand(argc, args, cmd); } },
		{ "props", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Props_RunCommand(argc, args, cmd); } },
		{ "layout", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::UiLayout_RunCommand(argc, args, cmd); } },
		{ "keybind", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Keybinds_RunCommand(argc, args, cmd); } },
		{ "language", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Localization_RunCommand(argc, args, cmd); } },
		{ "editor", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			// Dedicated camera-editor workspace. Bind it to a key, e.g.
			//   bind "F9" "mirv_filmmaker editor toggle"
			// `editor render` opens the native UI's Render workspace (on/off/toggle reach it through
			// CameraEditor_Set).
			if (!Filmmaker::NativeUi_HandleEditorVerb(argc >= 3 ? args->ArgV(2) : nullptr))
				Filmmaker::CameraEditor_RunCommand(argc, args, cmd);
		} },
		{ "config", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			// In a demo or a private match, on/off/toggle open the native UI's Config workspace.
			const char* what = argc >= 3 ? args->ArgV(2) : "toggle";
			if (!Filmmaker::NativeUi_HandleConfigVerb(what)) {
				if (0 == _stricmp(what, "on") || 0 == _stricmp(what, "open") || 0 == _stricmp(what, "1")
					|| 0 == _stricmp(what, "off") || 0 == _stricmp(what, "close") || 0 == _stricmp(what, "0")
					|| 0 == _stricmp(what, "toggle") || 0 == _stricmp(what, "customize"))
					advancedfx::Message("mirv_filmmaker: the editor opens in a demo or a private match.\n");
				else
					advancedfx::Warning("%s config: unknown action '%s' (on|off|toggle).\n", cmd, what);
			}
		} },
		{ "settings", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::FilmmakerSettings_RunCommand(argc, args, cmd); } },
		{ "viewfx", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::ViewFx_RunCommand(argc, args, cmd); } },
		{ "fx", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::ParticleFx_RunCommand(argc, args, cmd); } },
		{ "effects", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::EffectsPersistence_RunCommand(argc, args, cmd); } },
		{ "fisheye", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Fisheye_RunCommand(argc, args, cmd); } },
		{ "lens", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::LensFx_RunCommand(argc, args, cmd); } },
		{ "pivotorb", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::RecoilPivotMarker_RunCommand(argc, args, cmd); } },
		{ "osu", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Osu_RunCommand(argc, args, cmd); } },
		{ "egg", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::EasterEggs_RunCommand(argc, args, cmd); } },
		{ "onboarding", [](int argc, advancedfx::ICommandArgs* args, const char*) {
			Filmmaker::Onboarding_RunCommand(argc, args, "mirv_filmmaker onboarding", 2);
		} },
		{ "xhair", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::AimCrosshair_RunCommand(argc, args, cmd); } },
		{ "smoothview", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::SmoothView_RunCommand(argc, args, cmd); } },
		{ "aimresample", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::DemoAimResampler_RunCommand(argc, args, cmd); } },
		{ "smoothtest", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::SmoothViewTest_RunCommand(argc, args, cmd); } },
		{ "handheld", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::HandheldCam_RunCommand(argc, args, cmd); } },
		{ "weaponrecoil", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::WeaponRecoil_RunCommand(argc, args, cmd); } },
		{ "pivot", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::WeaponPivot_RunCommand(argc, args, cmd); } },
		{ "weaponbob", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::WeaponBob_RunCommand(argc, args, cmd); } },
		{ "bobprobe", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::WeaponBobProbe_RunCommand(argc, args, cmd); } },
		{ "camshake", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::CameraShake_RunCommand(argc, args, cmd); } },
		{ "pathshake", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::CamPathShake_RunCommand(argc, args, cmd); } },
		{ "render", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::Render_RunCommand(argc, args, cmd); } },
		{ "sceneeditor", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::SceneEditor::RunCommand(argc, args, cmd); } },
		{ "snapshot", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) {
			if (argc >= 3) RenderSystemDX11_RequestPresentSnapshot(args->ArgV(2));
			else advancedfx::Warning("usage: %s snapshot <path.bmp>\n", cmd);
		} },
		{ "livejs", [](int argc, advancedfx::ICommandArgs* args, const char* cmd) { Filmmaker::UiLive_RunCommand(argc, args, cmd); } },
	};

	auto it = kDispatch.find(sub);
	if (it != kDispatch.end()) {
		it->second(argc, args, cmd);
	} else {
		PrintHelp(cmd);
	}
}

void AfxRtSetRequestedRainStrength(float strength);

CON_COMMAND(mirv_rt, "SourceMVM DXR 1.1 Replacement Lighting Renderer (mirv_rt status | engine | feat | mode | preset | denoiser | denoiser_quality | gi_spp | hdri | sun | sun_power | sun_angle | sun_color | time | sun_path | sky_rot | sky_tilt | sky_mirror | sky_clouds | sky_haze | map_lights | fill_lights | gi_bounce | gi_sky | player_fill | shadow_softness | lamp_angle | sharpness | denoiser_detail | wetness | puddles | rain | rain_engine | fog | debris | tonemap | exposure | exposure_bias | offline_spp | shutter_subframes | shutter_angle | shutter_kernel | progressive | reload_shaders).") {
	const int argc = args->ArgC();
	std::string joined;
	for (int i = 1; i < argc; ++i) {
		const char* tok = args->ArgV(i);
		if (!tok) continue;
		if (!joined.empty()) joined.push_back(' ');
		const bool hasSpace = std::strchr(tok, ' ') != nullptr || std::strchr(tok, '\t') != nullptr;
		if (hasSpace) joined.push_back('"');
		joined.append(tok);
		if (hasSpace) joined.push_back('"');
	}
	std::string reply;
	const bool ok = Filmmaker::RtLighting::RtLightingPipeline::Instance().HandleCommand(joined.c_str(), &reply);
	if (ok && argc >= 3 && args->ArgV(1) && args->ArgV(2)) {
		if (_stricmp(args->ArgV(1), "rain") == 0) {
			char* endPtr = nullptr;
			const float val = std::strtof(args->ArgV(2), &endPtr);
			if (endPtr != args->ArgV(2) && std::isfinite(val)) {
				AfxRtSetRequestedRainStrength(val);
			}
		} else if ((_stricmp(args->ArgV(1), "mode") == 0 || _stricmp(args->ArgV(1), "engine") == 0)
			&& _stricmp(args->ArgV(2), "off") == 0) {
			AfxRtSetRequestedRainStrength(0.0f);
		}
	}
	if (!reply.empty()) {
		if (ok) advancedfx::Message("%s\n", reply.c_str());
		else advancedfx::Warning("%s\n", reply.c_str());
	}
}
