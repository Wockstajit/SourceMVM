#include "Filmmaker.h"
#include "FilmmakerHealth.h" // FilmmakerHealth_Heartbeat
#include "Props/Props.h"
#include "Lens/LensRain.h"
#include "Takes/Takes.h"
#include "Takes/ActorAnimations.h"
#include "SceneEditor/SceneEditor.h"
#include "Environment/EnvironmentScene.h"
#include "Environment/EnvironmentNativeMaterial.h"
#include "../WrpConsole.h"
#include "../ViewportScaler.h" // AfxViewportScaler::SetWorldReloading: no held preview over a loading screen

#include "Demo/DemoLibrary.h"
#include "Demo/DemoProjectPath.h"
#include "Demo/DemoProjectStore.h"
#include "Demo/DemoKeyframes.h"
#include "Demo/DemoHeaderReader.h"
#include "Demo/DemoCsgoPort.h"
#include "Demo/DemoRepair.h"
#include "Demo/DemoOrganizer.h"
#include "Demo/DemoScan.h"
#include "Config/DemoOrganizerStore.h" // NormalizeDemoKey, for re-keying a renamed demo
#include "Demo/PlayingDemoPath.h"
#include "WorldReady.h"
#include "Demo/DemoPathCacheMath.h"
#include "Panorama/FilmmakerMenu.h"
#include "Panorama/VideoSettingsResolution.h"
#include "Localization/Localization.h"
#include "Input/Keybinds.h"
#include "Panorama/MovieHud.h"
#include "Ui/Host/UiLayoutSetting.h"      // the native UI's Studio / Viewfinder choice
#include "Panorama/MarkerHud.h"
#include "Render/WorkspacePreview.h"
#include "Ui/Host/NativeUiHost.h"        // CS2's native UI: the in-demo filmmaker workspaces
#include "Ui/Host/ModelStage.h"          // the player model on the animation cards
#include "Ui/Host/UiInput.h"             // NativeUiInput_SetCameraGrab: a Reposition flies with the game's input
#include "Panorama/UiLiveReload.h"
#include "Panorama/AimCrosshairHud.h"
#include "Panorama/EasterEggOverlayHud.h"
#include "Panorama/OnboardingHud.h"
#include "EasterEggs/EasterEggs.h"
#include "Movie/FirstPersonLegs.h"
#include "Movie/HudBlackout.h"
#include "Movie/GameplayHudLook.h"
#include "Movie/GameHudView.h"        // the Game UI view (hidden / in game / full)
#include "Movie/GameplayHudPatch.h"   // what the filmmaker changes on CS2's own HUD in a demo
#include "Movie/GraphExpHost.h"        // the camera graph's model, Drive and view ownership
#include "Panorama/DemoBarButtons.h"
#include "Panorama/PanoramaPerfProbe.h" // main-thread UI cost probe (mvm_debug / `mirv_filmmaker perf`)
#include "PlayMenu/PlayMenuHud.h"
#include "Community/BugReport.h"
#include "Community/CommunityHud.h"
#include "MvmTest.h"
#include "Workshop/WorkshopOrganizer.h"
#include "Movie/CameraBridge.h"
#include "MouseCapture.h" // MouseCapture_ReleaseForUi: the UI cursor takes the mouse back from CS2
#include "Render/RenderCommand.h"
#include "Render/RenderBlender.h" // Render_IsJobActive: no keyframe rebuild during a render job
#include "Movie/TimelinePlayhead.h" // TimelinePlayhead_Scrubbing: no copy switch mid-drag
#include "../ClientEntitySystem.h"  // ClientEntitySystem_OnLevelInit: clear caches on sustained unload
#include "../MirvTime.h"            // g_MirvTime: the tick a copy switch lands back on
#include "../RenderSystemDX11Hooks.h" // AfxStreams_IsRcording: lazy recording thread-pool trigger
#include "Debug/MvmDebugLog.h"      // MvmDebugLog_*: keyframes.switch
#include "../SceneSystem.h"
#include "../UiInputGate.h" // UiInputGate_Active: a foreign UI keeps the wheel
#include "../WindowInputHooks.h" // WindowInputHooks_MainThreadFrame: raw-input wheel notches

#include <cmath>
#include <filesystem> // RenameDemoFile moves the demo and its sidecars
#include "Platform/ShellOpen.h" // ShowInExplorerAsync
#include <system_error>
#include "Movie/MovieMode.h"
#include "Movie/CamPathShake.h"
#include "Movie/CameraPath.h"
#include "Movie/SceneKeys.h"
#include "Movie/SceneRig.h"
#include "Movie/FollowCamera.h"
#include "Movie/ViewFx.h"
#include "Movie/ViewFxVm.h"
#include "Movie/SmoothView.h"
#include "Movie/CameraShakeStack.h"
#include "Movie/ParticleFx.h"
#include "Movie/LowFpsSim.h"      // ragdolls and physics props at real speed below 64 fps
#include "Movie/RagdollPhysics.h" // ragdoll gravity/friction/limit (convar-driven)
#include "World/WorldCommand.h" // World_RunFrame: lighting / atmosphere / weather modules
#include "World/SunFx.h"        // SunFx_RefreshVisibleSun: the lens flare's sun
#include "Lens/LensSunLocator.h" // LensSunLocator_SetWanted: the flare's sun is the disc CS2 draws
#include "Lens/LensFx.h"        // LensFx_FlareOn
#include "Movie/RagdollWeapon.h"
#include "Movie/DeathAnimations.h"
#include "Movie/NervousSystem.h"
#include "Movie/MethodActing.h"
#include "Panorama/PreviewSceneProbe.h"
#include "Panorama/PreviewAnimClock.h"
#include "Panorama/PreviewAnimTick.h"
#include "Panorama/PreviewRenderProbe.h"
#include "Panorama/PreviewRenderFlag.h"
#include "Panorama/DeathAnimPreview.h"
#include "Props/PropPreview.h"
#include "Movie/DemoEndHold.h"
#include "Movie/PlaybackLoop.h"
#include "Movie/DemoScrub.h"
#include "Movie/NativeDemoBar.h"
#include "Movie/ScrubFrameCache.h"
#include "Movie/WeaponBobProbe.h"
#include "Render/RenderBlender.h"
#include "Render/RenderSessionDriver.h"
#include "Render/RenderQueue.h"
#include "Render/RenderEngineSize.h"
#include "Render/RenderWorldOnly.h"
#include "Render/RenderWorldPlayersNoGun.h"
#include "Render/RenderPlayersOnlyGreen.h"
#include "Render/RenderPlayerMatte.h"
#include "WorldWarp/WorldWarp.h"
#include "WorldDecals/WorldDecals.h"
#include "EventFx/EventFx.h"
#include "Window/WindowResize.h"
#include "Window/UnfocusedRate.h"
#include "../EngineLogQuiet.h"
#include "../FisheyePass.h" // AfxFisheye::SetRequest â€” fisheye lens D3D pass (decoupled from deleted ActionCam)
#include "Cosmetics/CosmeticOverrideSystem.h"
#include "Cosmetics/CosmeticModelSwap.h"   // WarmSwapModels_*: load swap models ahead of a pick
#include "Cosmetics/CosmeticUiQueries.h"
#include "Cosmetics/CustomizeTarget.h"
#include "Config/FilmmakerSettingsStore.h"
#include "Config/EffectsPersistence.h" // EFFECTS state carry-over across a demo change
#include "Heatmap/RoundHeatmap.h"
#include "AltEnvironment/AltEnvironment.h" // the demo plays on another map
#include "Platform/AsyncDurableWriter.h"
#include "Platform/LocalImageServer.h"
#include "Platform/SystemUsage.h"
#include "Platform/FolderPicker.h"
#include "Platform/DemoFilePicker.h"
#include "Platform/TextEncoding.h"

#include "../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../../Shared/AfxConsole.h"

#include <Windows.h>
#include <shellapi.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include <algorithm>

// Provided by main.cpp.
extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;
extern void AfxEnsureRecordingThreadPool();

namespace Filmmaker {

namespace {

DemoLibrary g_library;
FilmmakerMenu g_menu;

std::once_flag g_backendInitOnce;
std::once_flag g_mainInitOnce;
std::atomic<bool> g_rescanRequested{ false };

// Hide the first-person viewmodel + suppress its _fp weapon FX while the free cam is detached.
// OFF by default: hiding them removes the arms/gun you fly the free cam INTO for an
// inside-the-player shot, which is a normal filmmaking move. `mirv_filmmaker fphide on`
// restores the old behaviour (no floating arms / camera-anchored muzzle FX at distance).
bool g_fpHideWhenDetached = false;

// --- Fisheye lens toggle (decoupled from deleted ActionCam) ---
bool s_fisheyeEnabled = false;
bool s_fisheyeRequested = false;

void PublishFisheye() {
	if (s_fisheyeEnabled == s_fisheyeRequested) return;
	s_fisheyeRequested = s_fisheyeEnabled;
	AfxFisheye::SetRequest(s_fisheyeEnabled, 1.0f);
}

// Pump heartbeats. RunFrame() rides the render thread (Before_Present); RunMainThreadFrame()
// rides the main thread. Cache-line isolated so cross-thread increments never false-share.
alignas(64) std::atomic<uint64_t> g_renderPumpCalls{ 0 };
alignas(64) std::atomic<uint64_t> g_mainPumpCalls{ 0 };
alignas(64) std::atomic<uint64_t> g_scansStarted{ 0 };
std::atomic<bool> g_pickerOpen{ false };
std::atomic<bool> g_shuttingDown{ false }; // set by Shutdown(); picker thread checks before committing
std::atomic<bool> g_shutdownCalled{ false };

std::mutex g_pendingMutex;
std::atomic<bool> g_hasPendingPicks{ false };
std::vector<std::wstring> g_pendingFolders;
std::vector<std::wstring> g_pendingDemoFiles;

// A Watch() that is waiting on a background demo repair. Polled from the main pump; cleared
// once the repair resolves and playback is issued.
std::mutex g_pendingWatchMutex;
std::atomic<bool> g_hasPendingWatch{ false };
std::wstring g_pendingWatchPath;

// A demo switch waiting for the CURRENT demo to finish tearing down.
//
// WHY THIS EXISTS. CS2's native demo bar (huddemocontroller.js) keeps module-level latches that
// an in-place demo switch does not survive: `nSpectatingPlayerId` is never reset on a demo
// change, so CreateTimelineEvents() -- the kill/death skulls -- is simply never called again,
// and `bRoundsMarked` latches true on the first frame the marker panel has width, so if the new
// demo's RoundIntervals are not populated yet it builds nothing and never retries ("Round: 0",
// no round shading). Valve never hits this because you normally return to the main menu between
// demos, which recreates the panel and resets the latches.
//
// Measured 2026-09-04 with matched screenshots (same demo, same tick, first person throughout):
// straight playdemo -> no skulls, no shading, "Round: 0"; disconnect first -> full skull row,
// shading, "Round: 6". Disconnecting drives GetDemoControllerState() to null, which nulls their
// lastState and forces the clean rebuild.
//
// It has to be DEFERRED. Sending `disconnect` and `playdemo` back-to-back loses the playdemo to
// the host-state transition and lands on the main menu -- verified, it is not a theoretical race.
std::mutex g_pendingSwitchMutex;
std::atomic<bool> g_hasPendingSwitch{ false };
std::wstring g_pendingSwitchOriginal;  // what the marker sidecar keys off
std::wstring g_pendingSwitchPlayable;  // what the engine loads
int g_pendingSwitchFrames = 0;         // frames waited, for the give-up fallback

std::mutex g_demoPathMutex;
std::wstring g_currentDemoPath; // last demo launched via Watch (for the marker sidecar)

// SWITCH ONTO A KEYFRAMED COPY THAT FINISHED WHILE ITS DEMO IS OPEN. Without it the copy waited
// for the next open, and the session that built it scrubbed backward from Valve's snapshot a minute
// back (~0.75 s a step, measured 2026-10-16). The switch is a level load, so it waits for a quiet
// moment -- paused, no render job, no scrub, no path playback -- then reopens on the copy and lands
// back on the same tick, paused. Main thread only.
//
// ONLY ON REQUEST (`mirv_filmmaker keyframes switch`). It used to start by itself whenever a copy
// finished, and copies finish on every demo open and 5 s after every camera marker change -- so the
// demo reloaded under the user at the next pause, again and again ("why does the demo keep
// restarting", 2026-10-17). A finished copy is otherwise used from the next open of the demo.
//
// The alternative environment (AltEnvironment.h) reuses it to swap the playing file for its other-map
// copy and back: then it switches as soon as it is asked (no quiet pause needed) and keeps the demo
// playing if it was. SwitchPlayingCopy is the one entry point.
struct CopySwitch {
	enum class State { Idle, Waiting, Loading, Seeking, Settling };
	State state = State::Idle;
	std::wstring original, copy;
	bool waitQuiet = true;      // wait for a quiet pause (the keyframes switch)
	bool resumePlaying = false; // it was playing when it switched: keep playing after the seek
	std::wstring next;          // asked for during a reload: runs after it lands
	bool nextWaits = true;
	int tick = -1;
	int frames = 0;       // since the state began (give-up fallbacks)
	int loadedFrames = 0; // since the copy was seen playing (settle before the seek)
	int stable = 0, lastToggle = -1000; // Settling: frames the pause state has been right, last toggle
};
CopySwitch g_copySwitch;

// Thread-safe backend init: may run from either RunFrame() (render thread) or main thread.
void DoBackendInit() {
	g_library.Init();
	DemoOrganizer_Init(); // demo-list sort mode, user demo folders, last-played history
	WorkshopOrganizer_Init(); // workshop map sort mode, category filters, last-played history
	g_rescanRequested.store(true, std::memory_order_release); // initial scan happens on next pump
}

// Main-thread-only init: loads persisted settings that invoke main-thread subsystem setters
// (FilmmakerSettings_Load -> CameraFeel_Load / LoadLighting / FirstPersonLegs_SetShown,
// CosmeticsRef().Init(), ParticleFxRef().LoadSettings()). Never called from Before_Present.
void DoMainThreadInit() {
	CosmeticsRef().Init(); // load persisted offline-demo cosmetic profiles (%APPDATA%\HLAE\)
	ParticleFxRef().LoadSettings(); // effect toggles (%APPDATA%\HLAE\filmmaker_fx.json); hook arms lazily
	ParticleFxRef().SyncAtomics();
	FilmmakerSettings_Load(); // reusable Config + Camera Editor preferences
}

void EnsureMainThreadInitialized() {
	std::call_once(g_backendInitOnce, DoBackendInit);
	std::call_once(g_mainInitOnce, DoMainThreadInit);
}

// Builds a "playdemo" command for a demo path. Prefers a path relative to the
// game's csgo/ content root (which the engine resolves reliably); otherwise
// falls back to the absolute path. Strips the .dem extension, forward slashes.
std::string BuildPlaydemoCommand(const std::wstring& path) {
	std::wstring install = g_library.InstallRoot();
	if (!install.empty() && install.back() != L'\\' && install.back() != L'/')
		install += L'\\';
	std::wstring csgo = install + L"csgo\\";

	auto startsWithCI = [](const std::wstring& s, const std::wstring& prefix) {
		if (s.size() < prefix.size())
			return false;
		for (size_t i = 0; i < prefix.size(); ++i)
			if (towlower(s[i]) != towlower(prefix[i]))
				return false;
		return true;
	};

	std::wstring rel;
	if (startsWithCI(path, csgo))
		rel = path.substr(csgo.size());
	else
		rel = path;

	std::string u8 = WideToUtf8(rel);
	std::replace(u8.begin(), u8.end(), '\\', '/');
	if (u8.size() >= 4) {
		std::string tail = u8.substr(u8.size() - 4);
		std::transform(tail.begin(), tail.end(), tail.begin(), [](char c) { return (char)tolower(c); });
		if (tail == ".dem")
			u8.resize(u8.size() - 4);
	}

	return std::string("playdemo \"") + u8 + "\"";
}

} // namespace

void EnsureInitialized() {
	std::call_once(g_backendInitOnce, DoBackendInit);
}

DemoLibrary& Library() {
	EnsureInitialized();
	return g_library;
}

FilmmakerMenu& Menu() {
	EnsureInitialized();
	return g_menu;
}

void RequestRescan() {
	EnsureInitialized();
	g_rescanRequested.store(true);
}

void RequestAddFolder() {
	EnsureInitialized();
	bool expected = false;
	if (!g_pickerOpen.compare_exchange_strong(expected, true))
		return; // a picker is already open

	// The folder dialog is modal and can't be cleanly joined on shutdown, so this stays
	// detached; instead it checks g_shuttingDown before touching the shared queue so a quit
	// while the picker is open can't push into (soon-to-be) torn-down state.
	std::thread([] {
		std::wstring picked;
		const bool ok = PickFolderBlocking(picked, L"Select a demo folder");
		if (ok && !picked.empty() && !g_shuttingDown.load()) {
			std::lock_guard<std::mutex> lock(g_pendingMutex);
			g_pendingFolders.push_back(picked);
			g_hasPendingPicks.store(true, std::memory_order_release);
		}
		g_pickerOpen.store(false);
	}).detach();
}

void RequestAddDemo() {
	EnsureInitialized();
	bool expected = false;
	if (!g_pickerOpen.compare_exchange_strong(expected, true))
		return; // a picker is already open

	// Detached for the same reason as RequestAddFolder: the file dialog is modal and cannot be
	// cleanly joined on shutdown, so it checks g_shuttingDown before touching shared state.
	std::thread([] {
		std::vector<std::wstring> picked;
		const bool ok = PickDemoFilesBlocking(picked, L"Select demo files");
		if (ok && !picked.empty() && !g_shuttingDown.load()) {
			std::lock_guard<std::mutex> lock(g_pendingMutex);
			g_pendingDemoFiles.insert(g_pendingDemoFiles.end(), picked.begin(), picked.end());
			g_hasPendingPicks.store(true, std::memory_order_release);
		}
		g_pickerOpen.store(false);
	}).detach();
}

namespace {

// Applies everything the (detached) picker threads have queued. Fast-paths via atomic flag so
// idle frames take zero mutex locks.
void DrainPendingPicks() {
	if (!g_hasPendingPicks.load(std::memory_order_acquire))
		return;
	std::vector<std::wstring> folders, files;
	{
		std::lock_guard<std::mutex> lock(g_pendingMutex);
		folders.swap(g_pendingFolders);
		files.swap(g_pendingDemoFiles);
		g_hasPendingPicks.store(false, std::memory_order_release);
	}
	for (const auto& folder : folders) {
		if (g_library.AddFolder(folder))
			advancedfx::Message("mirv_filmmaker: added demo folder %s\n", WideToUtf8(folder).c_str());
		else
			advancedfx::Message("mirv_filmmaker: demo folder already added, rescanning %s\n", WideToUtf8(folder).c_str());
		g_rescanRequested.store(true);
	}
	for (const auto& file : files) {
		if (g_library.AddDemoFile(file))
			advancedfx::Message("mirv_filmmaker: added demo %s\n", WideToUtf8(file).c_str());
		else
			advancedfx::Message("mirv_filmmaker: demo already added, rescanning %s\n", WideToUtf8(file).c_str());
		g_rescanRequested.store(true);
	}
}

} // namespace

void PlayResolvedDemo(const std::wstring& original, const std::wstring& playable);

void PrepareDemo(std::size_t index) {
	EnsureInitialized();
	std::wstring path;
	if (!g_library.PathByIndex(index, path)) {
		advancedfx::Warning("mirv_filmmaker: no demo at index %zu\n", index);
		return;
	}
	// ResolvePlayable is deliberately non-blocking. Preparation only warms the caches; it must
	// never begin playback. Once the repair verdict is in, the keyframed copy starts building --
	// dense around the camera markers saved with the demo. Build is a no-op when a valid copy
	// already covers them.
	const std::wstring playable = DemoRepair_ResolvePlayable(path);
	if (!playable.empty())
		DemoKeyframes_Build(path, playable, CameraPath_SavedMarkerTicks(path));
}

// RENAME THE DEMO FILE ITSELF.
//
// The name the browser shows in the detail title IS the file name, so editing it there has to
// move the file -- and only move it. Nothing here copies, re-encodes or rewrites a .dem; a
// failed rename leaves every byte where it was.
//
// WHAT TRAVELS WITH IT. The original .dem stays in its demo folder. Every sidecar lives in
// the source_mvm project directory, which DemoProjectStore_NoteRenamed rekeys. A leftover
// Valve `<name>.dem.info` that CS2 dropped beside the file since the last scan still moves
// with the rename so the scoreboard is not orphaned before the next claim.
namespace {

// Everything Windows will not accept in a file name, plus the separators -- a rename must never
// be able to walk out of the demo's own folder.
bool DemoNameCharAllowed(wchar_t c) {
	if (c < 32) return false;
	switch (c) {
	case L'<': case L'>': case L':': case L'"': case L'/': case L'\\':
	case L'|': case L'?': case L'*':
		return false;
	default:
		return true;
	}
}

// Returns "" when nothing usable is left. Always ends in .dem: the extension is what makes the
// file a demo to every other part of this tool, and it is not the user's to drop.
std::wstring SanitizeDemoFileName(const std::wstring& raw) {
	std::wstring name;
	name.reserve(raw.size());
	for (wchar_t c : raw)
		if (DemoNameCharAllowed(c))
			name.push_back(c);
	// Leading/trailing spaces and trailing dots are legal to type and illegal (or invisible and
	// confusing) on disk.
	while (!name.empty() && (name.front() == L' ')) name.erase(name.begin());
	while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
	if (name.empty()) return L"";
	// Accept a typed ".dem" instead of appending a second one.
	const bool hasExt = name.size() > 4
		&& 0 == _wcsicmp(name.c_str() + name.size() - 4, L".dem");
	if (!hasExt) name += L".dem";
	return name;
}

} // namespace

void RenameDemoFile(std::size_t index, const std::string& newNameUtf8) {
	EnsureInitialized();
	std::wstring oldPath;
	if (!g_library.PathByIndex(index, oldPath)) {
		advancedfx::Warning("mirv_filmmaker: no demo at index %zu\n", index);
		return;
	}
	const std::wstring wanted = SanitizeDemoFileName(Utf8ToWide(newNameUtf8));
	if (wanted.empty()) {
		advancedfx::Warning("mirv_filmmaker: that demo name has no usable characters.\n");
		return;
	}

	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path oldFs(oldPath);
	const fs::path dir = oldFs.parent_path();
	const std::wstring oldName = oldFs.filename().wstring();
	if (0 == _wcsicmp(oldName.c_str(), wanted.c_str()))
		return; // same name (possibly different case only) -- nothing to do, and no error either
	const fs::path newFs = dir / wanted;
	if (fs::exists(newFs, ec)) {
		advancedfx::Warning("mirv_filmmaker: %s already exists in that folder.\n",
			WideToUtf8(wanted).c_str());
		return;
	}

	// The .dem FIRST. If it cannot move -- the usual reason being that this is the demo currently
	// playing, so the engine holds the handle -- nothing else is touched and the set stays
	// consistent under the old name.
	fs::rename(oldFs, newFs, ec);
	if (ec) {
		advancedfx::Warning("mirv_filmmaker: could not rename the demo (%s). "
			"If it is the demo you are watching, stop playback first.\n", ec.message().c_str());
		return;
	}

	int carried = 0;
	const fs::path leftoverInfo = dir / (oldName + L".info");
	if (fs::is_regular_file(leftoverInfo, ec)) {
		std::error_code moveEc;
		fs::rename(leftoverInfo, dir / (wanted + L".info"), moveEc);
		if (!moveEc) ++carried;
	}

	// Carry the user-side state across to the new path, then rescan so the list shows the new
	// name. Both stores key on the normalised full path (see DemoOrganizerStore.h).
	DemoOrganizer_NoteRenamed(oldPath, newFs.wstring());
	g_library.NoteRenamed(oldPath, newFs.wstring());
	DemoProjectStore_NoteRenamed(ProjectGame::Cs2, oldPath, newFs.wstring());
	g_rescanRequested.store(true);
	advancedfx::Message("mirv_filmmaker: renamed to %s (%d companion file%s moved).\n",
		WideToUtf8(wanted).c_str(), carried, carried == 1 ? "" : "s");
}

// Showing a file in Explorer lives in Platform/ShellOpen (shared with the bug report).

void OpenDemoProjectFolder(std::size_t index) {
	EnsureInitialized();
	std::wstring demoPath;
	if (!g_library.PathByIndex(index, demoPath)) {
		advancedfx::Warning("mirv_filmmaker: no demo at index %zu\n", index);
		return;
	}
	std::wstring showPath = DemoProjectStore_EnsureProjectFile(ProjectGame::Cs2, demoPath);
	if (showPath.empty()) showPath = demoPath;
	const size_t separator = showPath.find_last_of(L"\\/");
	if (separator == std::wstring::npos) {
		advancedfx::Warning("mirv_filmmaker: demo has no containing folder\n");
		return;
	}
	// We own the foreground when the user clicks this, so we are allowed to hand that right to
	// whatever is about to show the window. Without it Windows refuses the activation outright and
	// the window opens behind the game.
	AllowSetForegroundWindow(ASFW_ANY);
	ShowInExplorerAsync(showPath);
	advancedfx::Message("mirv_filmmaker: showing %s in Explorer.\n", WideToUtf8(showPath).c_str());
}

void Watch(std::size_t index) {
	Watch(index, false);
}

void Watch(std::size_t index, bool chooseMap) {
	EnsureInitialized();
	std::wstring path;
	if (!g_library.PathByIndex(index, path)) {
		advancedfx::Warning("mirv_filmmaker: no demo at index %zu\n", index);
		return;
	}
	if (chooseMap) {
		DemoCsgoPort_Open(path);
		return;
	}
	WatchDemoPath(path);
}

void WatchDemoPath(const std::wstring& path) {
	if (!g_pEngineToClient) {
		advancedfx::Warning("mirv_filmmaker: engine not ready, cannot play demo\n");
		return;
	}
	// Source 1 HL2DEMO (CS:GO) demos cannot be loaded directly by CS2: open the compact
	// pre-launch map picker & Auto Map Alignment modal so the user can choose a Workshop port
	// or CS2 map and align it before converting & playing.
	if (ReadDemoHeader(path).isCsgo) {
		DemoCsgoPort_Open(path);
		return;
	}
	// A keyframed copy (built from the repaired-or-original demo, see DemoKeyframes.h) is already
	// playable: nothing to check or repair.
	const std::wstring keyframed = DemoKeyframes_ReadyPath(path);
	if (!keyframed.empty()) {
		PlayResolvedDemo(path, keyframed);
		return;
	}
	// CS2 14172 broke playback of demos containing legacy entity message 138; resolve to a
	// repaired copy first so this is automatic instead of a manual step. Returns the original
	// straight back for a clean demo, a cached copy if one already exists, or empty while the
	// background check/repair runs -- in which case the pending play below picks it up.
	const std::wstring playable = DemoRepair_ResolvePlayable(path);
	if (DemoRepair_State() == RepairState::Unsupported) {
		advancedfx::Warning("mirv_filmmaker: %s (not sending incompatible demo to CS2).\n",
			DemoRepair_StatusText().c_str());
		return;
	}
	if (playable.empty()) {
		std::lock_guard<std::mutex> lock(g_pendingWatchMutex);
		g_pendingWatchPath = path;
		g_hasPendingWatch.store(true, std::memory_order_release);
		advancedfx::Message("mirv_filmmaker: %s -- playback starts when it finishes.\n",
			DemoRepair_StatusText().c_str());
		return;
	}
	PlayResolvedDemo(path, playable);
}

// Issues the actual playdemo. `original` is what the camera-marker sidecar keys off (so markers
// follow the demo, not the repaired copy); `playable` is what the engine loads.
// True while the engine has a demo loaded (playing or paused).
bool EngineHasDemoLoaded() {
	if (!g_pEngineToClient) return false;
	if (auto pDemo = g_pEngineToClient->GetDemoFile())
		return pDemo->IsPlayingDemo() || pDemo->IsDemoPaused();
	return false;
}

// A demo reload the hook started (a map switch, another demo): the workspace preview must not keep
// the old world's last frame over the loading screen (AfxViewportScaler::SetWorldReloading). It
// ends once the old demo has gone and the new one plays, or after two minutes whatever happens.
ULONGLONG g_worldReloadAt = 0;
bool g_worldReloadSawUnload = false;

void BeginWorldReload() {
	AfxViewportScaler::SetWorldReloading(true);
	g_worldReloadAt = GetTickCount64();
	g_worldReloadSawUnload = false;
}

void PumpWorldReload() {
	if (!g_worldReloadAt) return;
	const bool loaded = EngineHasDemoLoaded();
	if (!loaded) g_worldReloadSawUnload = true;
	int tick = -1;
	const bool playing = g_worldReloadSawUnload && loaded && g_MirvTime.GetCurrentDemoTick(tick) && tick >= 1;
	if (playing || GetTickCount64() - g_worldReloadAt > 120000) {
		AfxViewportScaler::SetWorldReloading(false);
		g_worldReloadAt = 0;
	}
}

void IssuePlaydemo(const std::wstring& original, const std::wstring& playable) {
	{
		std::lock_guard<std::mutex> lock(g_demoPathMutex);
		g_currentDemoPath = original;
	}
	DemoOrganizer_NotePlayed(original);
	std::string cmd = BuildPlaydemoCommand(playable);
	advancedfx::Message("mirv_filmmaker: %s\n", cmd.c_str());
	g_pEngineToClient->ExecuteClientCmd(0, cmd.c_str(), true);
}

void PlayResolvedDemo(const std::wstring& original, const std::wstring& resolved) {
	if (!g_pEngineToClient) return;
	// An alternative-environment copy plays in place of the file it was written from; everything
	// below about repair and keyframes is about that file, never the copy (AltEnvironment.h).
	const std::wstring envSource = AltEnvironment::SourceOf(resolved);
	const std::wstring playable = envSource.empty() ? resolved : envSource;
	// One copy: opening this demo removes every other demo's (DemoKeyframes.h).
	DemoKeyframes_KeepOnly(original, ResolvePlayingDemoPath());
	AltEnvironment::KeepOnly(original, ResolvePlayingDemoPath());
	// Not the keyframed copy yet, or one that is not dense where the camera markers now are: play
	// what we have now and build in the background, so the NEXT play of this demo scrubs backward
	// in one frame. Playback is never held for it. The source is never the keyframed copy itself.
	const std::vector<int> markerTicks = CameraPath_SavedMarkerTicks(original);
	if (playable != DemoKeyframes_ReadyPath(original))
		DemoKeyframes_Build(original, playable, markerTicks);
	else
		DemoKeyframes_Build(original, DemoRepair_ResolvePlayable(original), markerTicks);
	// The file the engine loads: the environment copy when the demo's project plays it on another
	// map. Empty while that copy is being written; the build starts playback when it is done.
	const std::wstring file = envSource.empty() ? AltEnvironment::ResolvePlayable(original, playable) : resolved;
	if (file.empty()) return;
	// The engine reports the COPY's path while it plays; the folder's project.mvm is what maps
	// it back to `original` (ResolveDemoProjectPath), so it has to exist before playback starts.
	if (!WideEqualsI(file, original))
		DemoProjectStore_EnsureProjectFile(ProjectGame::Cs2, original);
	// Switching demo-to-demo: tear the current one down FIRST so the native demo bar rebuilds its
	// round shading and kill markers (see g_pendingSwitch above). The playdemo is issued from the
	// main pump once the demo is actually gone; issuing both together loses it.
	if (EngineHasDemoLoaded()) {
		{
			std::lock_guard<std::mutex> lock(g_pendingSwitchMutex);
			g_pendingSwitchOriginal = original;
			g_pendingSwitchPlayable = file;
			g_pendingSwitchFrames = 0;
			g_hasPendingSwitch.store(true, std::memory_order_release);
		}
		BeginWorldReload();
		g_pEngineToClient->ExecuteClientCmd(0, "disconnect", true);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(g_demoPathMutex);
		g_currentDemoPath = original;
	}
	// "Last played" for the demo browser's Recently played sort. Recorded against the ORIGINAL
	// demo (the one the list shows), never the repaired copy it may actually load.
	DemoOrganizer_NotePlayed(original);
	std::string cmd = BuildPlaydemoCommand(file);
	advancedfx::Message("mirv_filmmaker: %s\n", cmd.c_str());
	g_pEngineToClient->ExecuteClientCmd(0, cmd.c_str(), true);
}

std::wstring CurrentDemoPath() {
	std::lock_guard<std::mutex> lock(g_demoPathMutex);
	return g_currentDemoPath;
}

namespace {

std::wstring PlayingDemoPathFromRaw(const std::wstring& eng) {
	{
		static std::mutex mutex;
		static DemoPathCache<std::wstring> projectPath;
		std::lock_guard<std::mutex> lock(mutex);
		if (!eng.empty())
			return projectPath.Get(eng, 0, DemoProjectPathRevision(), GetTickCount64(), [&] {
				return CanonicalDemoPath(ResolveDemoProjectPath(eng));
			});
		projectPath.Clear();
	}

	// If no demo is currently loaded (playing or paused), do NOT fall back to the last Watch()
	// path. Returning a stale path here keeps CameraPath bound to the previous demo while CS2 is
	// between demos, which lets the old markers bleed into the next session.
	bool loaded = false;
	if (g_pEngineToClient) {
		if (auto pDemo = g_pEngineToClient->GetDemoFile())
			loaded = pDemo->IsPlayingDemo() || pDemo->IsDemoPaused();
	}
	if (!loaded)
		return L"";

	// Fallback: a demo is loaded but the engine path couldn't be recovered. Use the path our
	// own Watch() recorded (canonicalized so it matches the engine form when it does resolve),
	// so a demo opened from our Downloaded tab is never worse off than before. Cached on the
	// input string to avoid a CreateFile() every frame in this degraded path.
	std::wstring our = CurrentDemoPath();
	if (our.empty())
		return L"";
	static std::mutex s_m;
	std::lock_guard<std::mutex> lk(s_m);
	static std::wstring s_lastIn, s_lastOut;
	if (our != s_lastIn) { s_lastIn = our; s_lastOut = CanonicalDemoPath(our); }
	return s_lastOut;
}

} // namespace

std::wstring PlayingDemoPath() {
	// Authoritative source: the demo the engine is actually playing (works for our tab,
	// native Your Matches, and console playdemo alike).
	return PlayingDemoPathFromRaw(ResolvePlayingDemoPath());
}

bool DemoKeyframes_SwitchNow() {
	const std::wstring demo = PlayingDemoPath();
	const std::wstring copy = demo.empty() ? std::wstring() : DemoKeyframes_ReadyPath(demo);
	if (copy.empty()) {
		advancedfx::Message("mirv_filmmaker: no finished scrub keyframe copy for the open demo.\n");
		return false;
	}
	std::wstring playing = ResolvePlayingDemoPath();
	for (auto& c : playing) if (c == L'/') c = L'\\';
	std::wstring target = copy;
	for (auto& c : target) if (c == L'/') c = L'\\';
	if (_wcsicmp(playing.c_str(), target.c_str()) == 0) {
		advancedfx::Message("mirv_filmmaker: the demo is already playing its newest scrub keyframes.\n");
		return false;
	}
	// On another map, the finer keyframes come as a new environment copy of the keyframed one.
	// While it is written there is nothing to switch to yet; the build switches when it is done.
	const std::wstring file = AltEnvironment::ResolvePlayable(demo, copy);
	if (file.empty()) return true;
	std::wstring fileTarget = file;
	for (auto& c : fileTarget) if (c == L'/') c = L'\\';
	if (_wcsicmp(playing.c_str(), fileTarget.c_str()) == 0) {
		advancedfx::Message("mirv_filmmaker: the demo is already playing its newest scrub keyframes.\n");
		return false;
	}
	SwitchPlayingCopy(demo, file, true);
	advancedfx::Message("mirv_filmmaker: switching to the finer scrub keyframes when the demo is paused.\n");
	return true;
}

bool SwitchPlayingCopy(const std::wstring& original, const std::wstring& file, bool waitForQuiet) {
	if (original.empty() || file.empty()) return false;
	if (g_copySwitch.state == CopySwitch::State::Loading || g_copySwitch.state == CopySwitch::State::Seeking ||
		g_copySwitch.state == CopySwitch::State::Settling) {
		// A reload is already under way; land it, then this one runs from the copy it loaded.
		g_copySwitch.next = file;
		g_copySwitch.nextWaits = waitForQuiet;
		return true;
	}
	g_copySwitch = CopySwitch();
	g_copySwitch.original = original;
	g_copySwitch.copy = file;
	g_copySwitch.waitQuiet = waitForQuiet;
	g_copySwitch.state = CopySwitch::State::Waiting;
	return true;
}

bool SwitchingPlayingCopy() { return g_copySwitch.state != CopySwitch::State::Idle; }
// Not while another switch is queued: the world that landed is the first map, not the one asked for.
bool PlayingCopyLanded() { return g_copySwitch.state == CopySwitch::State::Settling && g_copySwitch.next.empty(); }

// g_copySwitch, one step per main-thread frame (see the struct).
void PumpCopySwitch() {
	CopySwitch& s = g_copySwitch;
	if (s.state == CopySwitch::State::Idle || !g_pEngineToClient)
		return;
	auto* demoFile = g_pEngineToClient->GetDemoFile();
	const bool playing = demoFile && demoFile->IsPlayingDemo() && !demoFile->IsDemoPaused();
	const bool paused = demoFile && demoFile->IsDemoPaused();
	int tick = -1;
	const bool haveTick = g_MirvTime.GetCurrentDemoTick(tick);
	auto log = [&](const char* what) {
		if (MvmDebugLog_Active())
			MvmDebugLog_LinefAlways("keyframes.switch", "%s tick=%d target=%d frames=%d copy=%s",
				what, tick, s.tick, s.frames, WideToUtf8(s.copy).c_str());
	};
	// The engine reports its own spelling of a path (forward slashes, its own case).
	auto sameFile = [](std::wstring a, std::wstring b) {
		for (auto& c : a) if (c == L'/') c = L'\\';
		for (auto& c : b) if (c == L'/') c = L'\\';
		if (a.empty() || b.empty()) return false;
		// The engine can also report the real place of a file reached through a linked folder.
		return _wcsicmp(a.c_str(), b.c_str()) == 0
			|| _wcsicmp(CanonicalDemoPath(a).c_str(), CanonicalDemoPath(b).c_str()) == 0;
	};

	switch (s.state) {
	case CopySwitch::State::Waiting: {
		// Gone, or a different demo now: nothing to switch.
		if (!sameFile(PlayingDemoPath(), s.original)) { log("dropped: demo changed"); s = CopySwitch(); return; }
		// The keyframes switch waits for a quiet pause. The alternative environment switches when
		// it is asked to (the user pressed the button), but never inside a render job or a scrub.
		const bool busy = Render_IsJobActive() || DemoScrub_Active() || TimelinePlayhead_Scrubbing();
		const bool quiet = paused && haveTick && !busy && !CameraPathRef().IsPlaying() && !CameraPathRef().PlaybackPending();
		if (s.waitQuiet ? !quiet : (busy || !haveTick || !(playing || paused))) return;
		s.tick = tick;
		s.resumePlaying = playing;
		s.frames = 0;
		s.state = CopySwitch::State::Loading;
		log("switching");
		advancedfx::Message("mirv_filmmaker: reopening the demo from %s at tick %d...\n", WideToUtf8(s.copy).c_str(), tick);
		PlayResolvedDemo(s.original, s.copy);
		return;
	}
	case CopySwitch::State::Loading:
		// The copy is loaded once the engine plays it and the clock runs. A few frames more let the
		// HUD and our panels settle before the seek. It was 30 frames (about 0.5 s of every map
		// switch); 8 were measured to land the seek the same way (2026-11-21).
		if (++s.frames > 64 * 60) { log("gave up: the copy never started"); s = CopySwitch(); return; }
		if (!sameFile(ResolvePlayingDemoPath(), s.copy) || !haveTick || tick < 1 || !(playing || paused)) { s.loadedFrames = 0; return; }
		if (++s.loadedFrames < 8) return;
		// A demo_gototick from a PAUSED demo lands paused on its tick (DemoScrubMath.h). One sent
		// while the demo plays lands under a seek pause that the engine lifts about two seconds
		// later, long after the switch has finished (measured 2026-10-24). So pause, then seek.
		if (playing) {
			if (s.loadedFrames - s.lastToggle > 16) {
				g_pEngineToClient->ExecuteClientCmd(0, "demo_pause", true); // a toggle: only while playing
				s.lastToggle = s.loadedFrames;
			}
			return;
		}
		{
			char cmd[64];
			snprintf(cmd, sizeof(cmd), "demo_gototick %d", s.tick);
			g_pEngineToClient->ExecuteClientCmd(0, cmd, true);
		}
		s.frames = 0;
		s.lastToggle = -1000;
		s.state = CopySwitch::State::Seeking;
		log("seeking");
		return;
	case CopySwitch::State::Seeking:
		if (++s.frames > 64 * 10) { log("gave up: the seek never landed"); s = CopySwitch(); return; }
		if (!haveTick || std::abs(tick - s.tick) > 1) return;
		s.frames = 0;
		s.state = CopySwitch::State::Settling;
		log("landed");
		return;
	case CopySwitch::State::Settling: {
		// Back the way it was: paused stays paused, playing goes on playing. A toggle takes effect a
		// frame or more after it is sent, so the state is held until it has stayed right for 24
		// frames (it was 64: half a second more of "Loading" after the world was already there).
		++s.frames;
		const bool wantPaused = !s.resumePlaying;
		const bool right = wantPaused ? paused : playing;
		if (!right && s.frames - s.lastToggle > 16) {
			// demo_pause is a toggle: only sent while playing, demo_resume only while paused.
			if (wantPaused && playing) g_pEngineToClient->ExecuteClientCmd(0, "demo_pause", true);
			else if (!wantPaused && paused) g_pEngineToClient->ExecuteClientCmd(0, "demo_resume", true);
			s.lastToggle = s.frames;
		}
		s.stable = right ? s.stable + 1 : 0;
		if (s.stable < 24 && s.frames < 64 * 5) return;
		log(s.stable >= 24 ? "done" : "done, pause state unsettled");
		advancedfx::Message("mirv_filmmaker: the demo plays from %s (tick %d).\n", WideToUtf8(s.copy).c_str(), tick);
		const std::wstring original = s.original, next = s.next;
		const bool nextWaits = s.nextWaits;
		s = CopySwitch();
		if (!next.empty()) SwitchPlayingCopy(original, next, nextWaits);
		return;
	}
	default:
		return;
	}
}

void RunFrame() {
	g_renderPumpCalls.fetch_add(1, std::memory_order_relaxed);
	EnsureInitialized();
	// Lazily spin up the recording worker pool before BeforePresent captures its first frame.
	if (AfxStreams_IsRcording())
		AfxEnsureRecordingThreadPool();
	// Before any map loads: a demo given at launch loads without a single main-thread frame.
	static const bool s_listening = MvmConsoleCapture_Listen();
	(void)s_listening;

	// ViewFxVm write-site 3 (render-thread pump; viewmodel-rotation experiment).
	ViewFxVm_RenderPump();

	// Keep disk-flushing folder picks and DemoLibrary::TryStartScan (which joins the previous
	// scan thread) off Before_Present whenever the main-thread pump is alive. Only fall back
	// here if the main-thread pump has never ticked.
	if (g_mainPumpCalls.load(std::memory_order_relaxed) == 0) {
		DrainPendingPicks();

		bool wantScan = true;
		if (g_rescanRequested.compare_exchange_strong(wantScan, false)) {
			if (g_library.TryStartScan()) {
				g_scansStarted.fetch_add(1, std::memory_order_relaxed);
			}
			else
				g_rescanRequested.store(true); // retry next frame
		}
	}
}

void SetFpHideWhenDetached(bool on) { g_fpHideWhenDetached = on; }
bool FpHideWhenDetached() { return g_fpHideWhenDetached; }

void PumpStatus(uint64_t& outRenderCalls, uint64_t& outMainCalls, uint64_t& outScansStarted) {
	outRenderCalls = g_renderPumpCalls.load(std::memory_order_relaxed);
	outMainCalls = g_mainPumpCalls.load(std::memory_order_relaxed);
	outScansStarted = g_scansStarted.load(std::memory_order_relaxed);
}

// Last main-thread hook point before the draw. See Filmmaker.h for why the mesh-group selection has
// to be re-asserted here rather than in RunMainThreadFrame.
void RunMainThreadLateFrame() {
	PanoramaPerf_Scope lateCost("main.late");
	CosmeticsRef().ReassertMeshMasksLate();
	// Paused-demo client animation clock. Same reason the mesh-mask reassert lives here: a write in
	// RunMainThreadFrame is re-applied by the client's own FRAME_RENDER_PASS handler afterwards
	// (measured). This is the last write before the draw. See Panorama/PreviewAnimClock.h.
	PreviewAnimClock_RunLateFrame();
	// The client updates the weapon's interpolated pose during FRAME_RENDER_PASS.
	// Apply both its source pose and derived world transform after that update.
	RagdollWeapon_RunLateFrame();
	DeathAnimations_RunLateFrame();
	// Config picker: the death clip on the player-model preview. Local-pose write, so it has to be the
	// last write before the draw like the ones above. Own module: Panorama/DeathAnimPreview.h.
	DeathAnimPreview_RunLateFrame(NativeUi_ConfigUp());
	Takes::RunMainThreadLateFrame(NativeUi_ConfigUp() || SceneEditor::Enabled());
	// SCENE OBJECTS > CS2 ASSETS preview: turns the browsed model (same late local-pose write).
	PropPreview_RunLateFrame();
	// Reassert the final facial weights and eye pose after the engine frame handler.
	MethodActing_RunLateFrame(true);
	// Easter eggs: Big Head's head_0 local-pose scale (same last-write-before-draw rule).
	EasterEggs_RunLateFrame();
	// Bowie knife "OG viewmodel": hides the left arm on C_CS2HudModelArms when holding a Bowie knife.
	BowieOgViewmodel_RunLateFrame();
}

void RunMainThreadPostFrame() {
	PanoramaPerf_Scope postCost("main.post");
	// Publish the final hand target for independent read-only scene-draw diagnostics.
	RagdollWeapon_RunPostFrame();
	Takes::RunMainThreadPostFrame(NativeUi_ConfigUp() || SceneEditor::Enabled());
}

void RunMainThreadFrame() {
	{
	PanoramaPerf_Scope mainCost("main.total");
	g_mainPumpCalls.fetch_add(1, std::memory_order_relaxed);
	EnsureMainThreadInitialized();
	WorldReady_RunFrame();
	EditOrder::TheClock().NewFrame();

	// Sustained disconnect / world-unload transition: once both demo playback and offline live
	// maps stay unloaded for ~1 second (ignoring brief seek blips and copy switches), reset
	// entity-registry caches and the fractional demo clock so stale handles/offsets never linger.
	{
		static bool s_wasWorldLoaded = false;
		static int s_unloadedFrames = 0;
		const bool worldNow = EngineHasDemoLoaded() || MvmTest_LevelLoaded() || WorldReady();
		if (worldNow) {
			s_wasWorldLoaded = true;
			s_unloadedFrames = 0;
		} else if (s_wasWorldLoaded && !SwitchingPlayingCopy()) {
			if (++s_unloadedFrames >= 60) {
				s_wasWorldLoaded = false;
				s_unloadedFrames = 0;
				ClientEntitySystem_OnLevelInit();
				g_MirvTime.ResetFractionalClock();
			}
		}
	}

	// RenderDoc F12 capture can drop our ConCommands from ICvar while the DLL stays mapped.
	WrpEnsureCommandsRegistered();

	// Alt-tab must not throttle the game (one-shot; inert once applied).
	UnfocusedRate_MainThreadTick();

	// A Reposition (the follow camera's, or a path key's) flies the free cam: the native UI hands the
	// mouse and keys to the game until it is placed or cancelled. Read from the camera systems every
	// frame, so however a reposition ends (place, Esc, a mode change) the UI gets its input back.
	NativeUiInput_SetCameraGrab(FollowCameraRef().Repositioning() || CameraPathRef().GetMode() == CameraPath::Mode::Reposition);

	// Silence the per-frame RenderSystem/SceneSystem console spam (one-shot; inert once applied).
	EngineLogQuiet_RunMainThreadFrame();

	// Frame times, VRAM and GPU into the always-on recorder every few seconds (crash reports).
	FilmmakerHealth_Heartbeat();

	// Effects > Flash blindness off: zero every pawn's flash so flashbangs never blind anyone
	// (the demo re-networks it each detonation, so it is cleared every frame).
	if (!ParticleFxRef().FlashBlind()) CustomizeSuppressFlashTick();

	// The playing demo's rounds and kills (the timeline and the render range's Round mode read them).
	DemoScan_Frame();

	// Safety net: the demo scan is normally started by RunFrame() on the render thread, but
	// that pump depends on the Present/scenesystem hooks being installed. If those ever fail
	// (a CS2 update moving their signatures is the usual cause) the render pump goes silent and
	// the demo list stays permanently empty with no other symptom. Starting the scan from the
	// main-thread pump too costs nothing when the render pump is healthy (the flag is already
	// consumed by then) and keeps the Demos tab working when it is not.
	{
		bool wantScan = true;
		if (g_rescanRequested.compare_exchange_strong(wantScan, false)) {
			if (g_library.TryStartScan()) {
				g_scansStarted.fetch_add(1, std::memory_order_relaxed);
			} else {
				g_rescanRequested.store(true);
			}
		}
	}

	// Same reasoning for picks made in the native dialogs: applying them only on the render
	// pump means "Add folder" / "Add demo" silently do nothing whenever that pump is down.
	DrainPendingPicks();
	// Demos opened from CS2's own Your Matches page or from a console `playdemo` never go
	// through our Watch(), so the Recently played sort also watches what the engine is actually
	// playing. Sampled once a second, not per frame: PlayingDemoPath() canonicalises a path and
	// a "last played" stamp has no use for sub-second precision.
	{
		static ULONGLONG s_lastPlayingPollMs = 0;
		const ULONGLONG now = GetTickCount64();
		if (now - s_lastPlayingPollMs >= 1000) {
			s_lastPlayingPollMs = now;
			const std::wstring rawDemo = ResolvePlayingDemoPath();
			const std::wstring demo = PlayingDemoPathFromRaw(rawDemo);
			DemoOrganizer_PollPlaying(demo);
			// Scrub keyframes follow the camera markers: a rebuild with denser windows once they
			// have settled outside the copy's (Docs/features/filmmaker_demo_scrubbing.md), and a
			// switch onto a copy that finished while its demo is open.
			{
				std::vector<int> markerTicks;
				for (const CamMarker& m : CameraPathRef().Markers()) markerTicks.push_back(m.tick);
				// A finished copy is announced, never switched to by itself (see CopySwitch).
				DemoKeyframes_RunFrame(demo, rawDemo, markerTicks, Render_IsJobActive());
			}
			// Same idea for workshop maps: the Play page's "Recently played" sort needs to know
			// which map is loaded, and a map started from CS2's own UI never goes through us.
			// Rides the same one-second sample -- a "last played" stamp has no use for sub-second
			// precision, and the level name only changes on a map change anyway.
			if (g_pEngineToClient) {
				const char* lvl = g_pEngineToClient->GetLevelNameShort();
				WorkshopOrganizer_PollLevel(lvl ? lvl : "");
			}
		}
	}

	// Panorama work (RunScript + panel IO) must run on the main/UI thread.
	// The language table goes in first: a panel script that builds this frame reads it.
	Localization_RunMainThreadFrame();
	{ PanoramaPerf_Scope _p("menu"); g_menu.RunFrame(g_library); }

	// Play-page takeover (main menu only): strips the page to Practice + Workshop Maps and
	// drives the workshop map sidebar. Cheap no-op while a demo/map is loaded.
	PlayMenu_RunMainThreadFrame();
	// HC Tracker badge + Report Bugs on the main menu (and so on the in-game pause menu).
	Community_RunMainThreadFrame();

	// Extend CS2's own Video > Resolution dropdown with filmmaker custom sizes. This stays in
	// the native pause/settings flow and is independent from the Filmmaker Config sidebar.
	VideoSettingsResolution_RunMainThreadFrame();

	// Client animation clock for the paused-demo player preview. Runs FIRST so the injected
	// curtime/frametime are in place before anything else this frame reads them. No-op unless
	// enabled AND the demo is paused; never touches the demo tick. See Panorama/PreviewAnimClock.h.
	PreviewAnimClock_RunFrame();

	// End-of-demo hold: pause on the last tick instead of letting the engine disconnect to the
	// main menu; a play press while held restarts the demo from the beginning. Runs early so
	// the pause lands the same frame the tick crosses the hold point.
	DemoEndHold_RunFrame();

	// Playback loop: seeks back to Loop In when playback reaches Loop Out. Runs right after
	// the end-of-demo hold so the hold gets first refusal -- a loop parked at the very end of
	// a demo must not fight the pause that stops the engine disconnecting. Inert unless a loop
	// is armed AND its region is usable.
	PlaybackLoop_RunFrame();

	// Live scrubbing: the world follows a timeline drag (plays forward, seeks back). Inert unless a
	// scrub surface is being dragged. The scrub frame cache reads the world and takes first, so a
	// backward drag can be shown from frames already played; its EndFrame below publishes this
	// frame's identity once the camera drivers have run.
	ScrubFrameCache_BeginFrame();
	DemoScrub_RunFrame();

	// World Only: refresh the planted-bomb bit BEFORE the render driver steps, so a job's first
	// captured frame already has the right verdict for C4 draws. Inert (and does not touch the
	// entity list at all) unless World Only is armed.
	RenderWorldOnly_RunMainThreadFrame();

	// Render-job driver: walks an active render session through seek â†’ warm-up â†’ capture â†’
	// restore, one state step per frame. Cheap no-op while no job is running. Runs right after
	// DemoEndHold so an end-of-demo pause is already applied when the driver reads the tick.
	RenderSessionDriver_RunFrame();
	RenderBlender_RunFrame(); // Start the importer only after its own native job finishes.
	// Render queue: lines the next shot up once a job has ended (inert while the queue is idle).
	RenderQueue_RunFrame();

	// Free window resizing: applies the resizable window style once SDL and the window exist (and
	// removes it again for fullscreen), then runs the "did the engine follow the new size?" check
	// after a resize. Cheap: two SDL flag reads per frame while idle. See Window/WindowResize.h.
	WindowResize_PumpMainThread();

	// Engine render-size hook: installs itself as soon as client.dll's render-device interface
	// exists, so it is already in place when a demo/map build its render targets. The install is
	// a one-shot; after it succeeds this is a single atomic read. Inert until a factor is set.
	RenderEngineSize_EnsureInstalled();

	// Phase 0 weapon-bob / reload-impact research probe: samples the first-person weapon's
	// muzzle attachment and the spectated pawn's movement state into the mvm_debug log.
	// Read-only, and returns immediately unless BOTH `bobprobe on` and a log are active.
	WeaponBobProbe_RunMainThreadFrame();

	// Wheel notches that came in as raw input (CS2's look-around drag holds the mouse, so no wheel
	// message arrives): hand them to the director before it applies this frame's actions.
	WindowInputHooks_MainThreadFrame(MovieModeRef().OwnsWheel() && !UiInputGate_Active());

	// Movie director: apply queued input actions (engine commands / free-cam
	// toggle) on this thread, then refresh the in-game help/status HUD panel.
	MovieModeRef().FlushActions();

	// Camera detached from the spectated eye (FREE CAM ONLY): hide the first-person viewmodel
	// and suppress its _fp weapon FX. Both are anchored to the CAMERA, so once the view leaves
	// the eye they render as giant floating arms and mid-air muzzle flashes/smoke. Restored the
	// frame the camera re-attaches.
	//
	// Third-person orbit was REMOVED from this on purpose (undoing part of d5eebb2d): treating
	// it as detached forced spec_mode 3 + r_drawviewmodel false, so pushing the orbit camera
	// INSIDE the player showed nothing at all. Left in-eye, the engine renders the FP legs when
	// the camera enters the pawn and the viewmodel arms/gun stay drawn -- the "camera latched
	// inside the player" shot. The cost, accepted deliberately: at orbit DISTANCE the FP arms
	// float at the camera again and the spectated player's own muzzle FX anchor to the camera
	// (the exact artifacts this block was added to fix).
	//
	// FREE CAM was removed from it too, for the same reason: flying the free cam INTO a player
	// is the standard way to get the "latched inside them" shot, and forcing r_drawviewmodel
	// false + spec_mode 3 the moment free cam engages means there are never any first-person
	// hands to fly into. Hiding is now opt-in via `mirv_filmmaker fphide on`, default off, so
	// the arms/gun behave the way they do without the mod. Turn it on if floating arms at
	// distance bother you more than losing the inside-the-player view.
	{
		static bool s_fpViewHidden = false;
		static ULONGLONG s_lastSpecAssertMs = 0;
		const bool camDetached = g_fpHideWhenDetached && CameraBridge_GetFreeCamEnabled();
		if (camDetached != s_fpViewHidden) {
			s_fpViewHidden = camDetached;
			s_lastSpecAssertMs = 0;
			ParticleFx_SetFirstPersonFxSuppressed(camDetached);
			if (g_pEngineToClient) {
				g_pEngineToClient->ExecuteClientCmd(0,
					camDetached ? "r_drawviewmodel false" : "r_drawviewmodel true", true);
				// CHASE while detached: in-eye spectating spawns ONLY the _fp viewmodel
				// weapon FX for the spectated player (suppressed above -> no flashes at
				// all on their gun). Chase makes the engine spawn the THIRD-PERSON
				// world-model FX -- which the ParticleFx swap tables (Modern/Insurgency)
				// then apply to, same as for every other player. The rendered view stays
				// ours either way (the view-setup override outranks the chase camera).
				g_pEngineToClient->ExecuteClientCmd(0,
					camDetached ? "spec_mode 3" : "spec_mode 2", true);
			}
		}
		// Re-assert chase while detached: spec_mode does NOT apply while the demo is
		// paused (verified live), and the engine resets the observer mode on round
		// changes / player switches -- a one-shot exec at the transition silently
		// reverts to in-eye and the spectated player's weapon FX vanish again.
		if (camDetached && g_pEngineToClient) {
			const ULONGLONG now = GetTickCount64();
			if (now - s_lastSpecAssertMs >= 2000) {
				s_lastSpecAssertMs = now;
				g_pEngineToClient->ExecuteClientCmd(0, "spec_mode 3", true);
			}
		}
	}

	// World + Players / No Gun is a render-subject policy, not a camera-detached policy. Apply it
	// after the detached-camera helper so that helper cannot re-enable the viewmodel while a job or
	// live Render workspace has explicitly selected the no-gun subject set.
	RenderWorldPlayersNoGun_RunMainThreadFrame();
	// Players Only / Green prepares its already-precached chroma material on the main thread and
	// reconciles live-preview state. The render job itself arms the policy through reliable pass
	// commands, so this never paints the beauty pass while a capture is running.
	RenderPlayersOnlyGreen_RunMainThreadFrame();
	RenderPlayerMatte_RunMainThreadFrame();
	WorldWarp_RunMainThreadFrame();
	WorldDecals::RunMainThreadFrame();
	EventFx_RunMainThreadFrame();
	// The native UI replaces the Panorama editor, which hid the Movie Director card while it was
	// open. Keep doing that with the editor's own hider bit while the native UI is open (the
	// Panorama editor is forced off, so nothing else drives that bit).
	{
		static bool s_nativeHidesMovieHud = false;
		const bool hide = NativeUi_IsOpen();
		if (hide != s_nativeHidesMovieHud) {
			MovieHudRef().HideFor(MovieHud::HiderEditor, hide);
			s_nativeHidesMovieHud = hide;
		}
	}

	// Camera-marker / dolly path: hover picking, playback driver, auto-save, then
	// the BO2-style marker-edit menu. Both run on this (main/UI) thread.
	{ PanoramaPerf_Scope _p("campath"); CameraPathRef().RunFrame(); }
	// Per-keyframe GTA V camera shake: follows the active demo's sidecar and keyframe retimes.
	// Must run AFTER CameraPathRef().RunFrame() -- it syncs against the keyframe list that call
	// has just loaded/rebuilt, so running first would sync against the previous demo's keys.
	{ PanoramaPerf_Scope _p("pathshake"); CamPathShake_RunFrame(); }
	// Follow camera treats EITHER workspace as "the editor is up": opening Config closes the
	// Camera Editor (they share the right column), but that swap must not kill a running
	// Follow Live preview -- Config's scaled workspace shows the same follow-driven camera.
	{ PanoramaPerf_Scope _p("follow"); FollowCameraRef().RunFrame(CameraEditor_Active() || NativeUi_ConfigUp()); }
	// Fisheye lens D3D pass â€” publish the current toggle state every main-thread frame.
	PublishFisheye();
	// ViewFxVm write-site 2 (main-thread pump; viewmodel-rotation experiment).
	ViewFxVm_MainPump();
	// Camera-shake layers: housekeeping only (drops integrated springs when the demo closes).
	// The actual per-frame solve rides the view-setup trampoline in main.cpp.
	CameraShake_RunFrame();
	// Smooth View: advance breathing phase, FOV recovery. Camera/weapon apply runs in main.cpp.
	SmoothViewRef().Pump(0.016, 0.0);

	// A Watch() that was waiting on the background demo repair: start playback the moment the
	// repaired copy (or the "no repair needed" verdict) lands.
	if (g_hasPendingWatch.load(std::memory_order_acquire)) {
		std::wstring pending;
		{
			std::lock_guard<std::mutex> lock(g_pendingWatchMutex);
			pending = g_pendingWatchPath;
			if (pending.empty())
				g_hasPendingWatch.store(false, std::memory_order_release);
		}
		if (!pending.empty()) {
			const std::wstring playable = DemoRepair_ResolvePlayable(pending);
			if (DemoRepair_State() == RepairState::Unsupported) {
				std::lock_guard<std::mutex> lock(g_pendingWatchMutex);
				if (g_pendingWatchPath == pending) {
					g_pendingWatchPath.clear();
					g_hasPendingWatch.store(false, std::memory_order_release);
				}
				advancedfx::Warning("mirv_filmmaker: %s (not sending incompatible demo to CS2).\n",
					DemoRepair_StatusText().c_str());
			} else if (!playable.empty()) {
				{
					std::lock_guard<std::mutex> lock(g_pendingWatchMutex);
					if (g_pendingWatchPath == pending) {
						g_pendingWatchPath.clear();
						g_hasPendingWatch.store(false, std::memory_order_release);
					}
				}
				PlayResolvedDemo(pending, playable);
			}
		}
	}
	// Deferred demo switch: the previous demo has been told to disconnect, so issue the queued
	// playdemo as soon as the engine reports no demo loaded. The frame counter is a give-up
	// fallback -- if the teardown never reports done, play it anyway rather than swallow the
	// user's click (worst case is the old behaviour, a demo with no round markers).
	if (g_hasPendingSwitch.load(std::memory_order_acquire)) {
		std::wstring original, playable;
		bool fire = false;
		{
			std::lock_guard<std::mutex> lock(g_pendingSwitchMutex);
			if (!g_pendingSwitchPlayable.empty()) {
				++g_pendingSwitchFrames;
				// ~4 s at 64 fps. A cold disconnect takes well under a second in practice.
				if (!EngineHasDemoLoaded() || g_pendingSwitchFrames > 256) {
					original = g_pendingSwitchOriginal;
					playable = g_pendingSwitchPlayable;
					g_pendingSwitchOriginal.clear();
					g_pendingSwitchPlayable.clear();
					g_pendingSwitchFrames = 0;
					g_hasPendingSwitch.store(false, std::memory_order_release);
					fire = true;
				}
			} else {
				g_hasPendingSwitch.store(false, std::memory_order_release);
			}
		}
		if (fire) IssuePlaydemo(original, playable);
	}
	PumpCopySwitch();
	PumpWorldReload();
	{ PanoramaPerf_Scope _p("markerhud"); MarkerHudRef().RunFrame(); }

	// Offline demo skin-changer: re-assert any per-player weapon-skin overrides on this frame's
	// entities. Cheap no-op when nothing is overridden. Entity-touching, so it rides the main
	// thread alongside the camera/follow passes above.
	{ PanoramaPerf_Scope _p("cosmetics"); Cosmetics_RunFrame(); }
	// Cache each living player's active weapon before the engine processes this frame. The actual
	// corpse-hand transform is written by RunMainThreadLateFrame after dropped-weapon physics.
	{ PanoramaPerf_Scope _p("ragdoll"); RagdollWeapon_RunFrame(); }
	// Supply eyelid weights before animation/render preparation, then reassert the final eye bones late.
	{ PanoramaPerf_Scope _p("acting"); MethodActing_RunLateFrame(false); }
	// Low FPS: physics steps once per tick instead of once per frame. Before the ragdoll features
	// below, which ask it how many steps their velocities stand for.
	LowFpsSim_RunFrame();
	// Ragdoll PHYSICS (gravity/friction/limit/collide). Convar-driven, own module.
	// No-op unless something is overridden.
	RagdollPhysics_RunFrame();
	// Death Animations: a dying player plays its clip exactly (keyframed ragdoll bodies), then
	// the native ragdoll takes over. Own module; no-op while off and idle.
	DeathAnimations_RunFrame();
	// Nervous System: a shot body keeps reacting on the ground for a few seconds (reach for the wound,
	// breathe, writhe, twitch). After Death Animations, which it waits for. Own module; no-op while off.
	NervousSystem_RunFrame();
	// World/Effects: lighting, atmosphere, weather. Entity-touching like the passes above, so it
	// rides this thread. Fans out to its own modules; every one is a no-op while disabled.
	{ PanoramaPerf_Scope _p("world"); World_RunFrame(); }
	// The lens flare's sun comes from the sky material (SunFx_VisibleSunDirection); keep it fresh while the flare is on.
	if (LensFx_FlareOn()) SunFx_RefreshVisibleSun();
	// ...and look for the sun disc CS2 draws (the sprite on Dust 2, Mirage and most maps), only then.
	LensSunLocator_SetWanted(LensFx_SunFlares());
	// Player-preview scene probe (read-only instrumentation, own module). No-op unless armed with
	// `mvm_previewprobe watch`; exists to settle which clock the preview animgraph follows.
	PreviewSceneProbe_RunFrame();
	// Customize player preview: run the client's own animgraph tick for the preview pawns while the
	// demo is paused, so the character renders and keeps idling WITHOUT the old resume/re-pause of
	// playback. Armed purely by the native UI's Customize player section being up (it replaced the
	// Panorama modal). Own module -- see Panorama/PreviewAnimTick.h.
	const bool customizeUp = NativeUi_CustomizeUp();
	PreviewAnimTick_RunFrame(customizeUp);
	// While Customize is up, load the knife (and catalog agent) models a pick can swap to, one a frame,
	// so an Apply does not pay a blocking load (Cosmetics/CosmeticModelSwap.h, WarmSwapModels_*).
	if (customizeUp) {
		static bool s_knivesQueued = false;
		if (!s_knivesQueued) {
			s_knivesQueued = true;
			WarmSwapModels_AddKnives();
		}
		WarmSwapModels_Step();
	}
	// A flashbang's whiteout covers the UI too: none while a player is being customized.
	if (customizeUp && ParticleFxRef().FlashBlind()) CustomizeSuppressFlashTick();
	// Read-only evidence for the remaining black composition-layer bug. This does not invoke any
	// render path or manipulate playback; it only observes engine-owned per-frame calls.
	// The CS2 ASSETS preview (Props/PropPreview.h) is the same kind of panel and needs the same arming.
	// So does the player-model stage of the animation pickers (Ui/Host/ModelStage.h).
	const bool stagePreview = Ui::ModelStage_Active() || (NativeUi_ConfigUp() && PropPreview_Active());
	PreviewRenderProbe_RunFrame(customizeUp, stagePreview);
	// ...and the entity-side half of the same symptom: a preview pawn SPAWNED while the demo is
	// paused never interpolates, so the renderer skips its body and only the held weapon shows.
	// Sets the engine's own m_bRenderEvenWhenNotSuccessfullyInterpolated override on preview pawns.
	// Own module -- see Panorama/PreviewRenderFlag.h.
	PreviewRenderFlag_RunFrame(customizeUp || stagePreview);

	// Pick up a layout written straight to the settings store before any panel reads it.
	UiLayout_MainThreadFrame();

	// Native demo-bar inline speed buttons (replaces the timescale dropdown).
	{ PanoramaPerf_Scope _p("speedbar"); DemoBarButtonsRef().RunFrame(); }

	// CS2's own demo bar, read for the engine side: spectated player, observer mode, roster, camera
	// label, on-screen rect (Movie/NativeDemoBar.h). Non-visual.
	{ PanoramaPerf_Scope _p("demobar"); NativeDemoBar_MainThreadFrame(); }

	// What the filmmaker changes on CS2's own HUD in a demo -- the demo bar hidden under the native UI
	// and decluttered, the Game UI view and its HUD scaling, the F8 blackout, the kill feed -- is
	// Movie/GameplayHudPatch.h, after NativeDemoBar (its debounced demo flag).
	{ PanoramaPerf_Scope _p("hudpatch"); GameplayHudPatch_MainThreadFrame(); }

	// Customize Player's target and roster, from what NativeDemoBar just read off CS2's demo bar.
	{ PanoramaPerf_Scope _p("customize"); CustomizeTarget_RunFrame(NativeUi_ConfigUp() || CameraEditor_Enabled() || customizeUp); }

	{ PanoramaPerf_Scope _p("aimxhair"); AimCrosshairHudRef().RunFrame(); }

	// The Scene Editor's UI is the native Config > Scene section (Ui/Sections/SceneSection.cpp).
	// SceneEditor::RunMainThreadFrame still runs the feature whenever it is on.

	// Drops the F8 blackout when demo playback ends -- the toggle that clears it is itself one
	// of the things it hides, so a stuck blackout would read as broken UI.
	HudBlackout_RunFrame();
	FirstPersonLegs_RunFrame();

	// The In-game HUD view as the player saw it: round radar, spotted enemies only, their own
	// crosshair (Movie/GameplayHudLook.h). The native UI's "Game UI: In game" (its display popup sends
	// `mirv_filmmaker editor hud game`, kept by Movie/GameHudView.h); Movie/GameplayHudPatch.h applies
	// the same view to CS2's panels while the native UI is up.
	GameplayHudLook_RunFrame(EngineHasDemoLoaded() && NativeUi_Up() && !HudBlackout_Active()
		&& GameHudView_Get() == GameHudView::InGame);

	// Easter eggs: rare hints, secret modes, the paperclip, the Sony Vegas intervention. The overlay is
	// the topmost root (z900) in whichever context is up, in-game HUD or main menu.
	{ PanoramaPerf_Scope _p("eggsbackend"); EasterEggs_RunMainThreadFrame(); }
	{ PanoramaPerf_Scope _p("eggs"); EasterEggOverlayHudRef().RunFrame(); }

	// Clappy's tour: opens by itself on the first launch of 1.0, or with `mvm_onboarding`, and
	// follows whichever context is up, like the egg overlay.
	{ PanoramaPerf_Scope _p("onboarding"); OnboardingHudRef().RunFrame(); }

	// Development hot-reload: re-runs a watched Panorama JS file when it changes on disk.
	// No-op unless "mirv_filmmaker livejs watch <path>" is active.
	UiLive_PumpMainThread();

	// CS2's native UI (Ui/Host/NativeUiHost.h): input in, model filled, the shell drawn, the draw data
	// handed to the render thread, its queued commands run. Before the commit: Studio submits the viewer.
	{ PanoramaPerf_Scope _p("nativeui"); NativeUi_MainThreadFrame(); }
	// The player model an animation card asked for this frame, stood under it; put away when none did.
	{ PanoramaPerf_Scope _p("modelstage"); Ui::ModelStage_MainThreadFrame(); }

	{ PanoramaPerf_Scope _p("previewcommit"); WorkspacePreviewRef().Commit(); }
	{
		// Where the game preview is this frame: clicks and the wheel split on it (MovieMode, input thread).
		float px0 = 0, py0 = 0, px1 = 0, py1 = 0;
		const bool preview = WorkspacePreviewRef().Active(px0, py0, px1, py1);
		MovieModeRef().SetUiClickRegions(preview, px0, py0, px1, py1);
	}

	// The camera graph's model (Movie/GraphExpHost.h): after the native UI host, which says whether
	// its timeline shows the Graph view.
	{ PanoramaPerf_Scope _p("graphhost"); GraphExpHostRef().RunFrame(); }

	// Particle-effect modifiers: lazy hook-arm and one-resource-per-frame resolver. Fresh
	// defaults are fully Off, so startup/demo entry performs no custom particle loading.
	ParticleFxRef().PumpMainThread();
	// A demo change tears down the level-owned half of the EFFECTS settings (sky precache, cloud
	// and sun material parameters). Re-assert them onto the new level, or -- when the operator
	// turned the carry-over off -- reset every EFFECTS group to the map default. No-op unless a
	// level init armed it.
	EffectsPersistence_RunFrame();
	{ PanoramaPerf_Scope _p("scenekeys"); SceneKeys_RunFrame(); }
	// After the keys (their applied tick and the pose channels) and before the Environment reads
	// where each rigged object is (scene-object-rigs.md).
	{ PanoramaPerf_Scope _p("scenerig"); SceneRig_RunMainThreadFrame(); }
	float rainIntensity;
	{ PanoramaPerf_Scope _p("environment"); rainIntensity = Environment::RunMainThreadFrame(); }
	{ PanoramaPerf_Scope _p("props"); Props_RunMainThreadFrame(); }
	// Lens rain: the drops on the glass follow the camera this frame (inert while off).
	{ PanoramaPerf_Scope _p("lensrain"); LensRain_RunMainThreadFrame(rainIntensity); }
	// Bot takes: the scene clock and bots of a private match (inert until someone uses them).
	{ PanoramaPerf_Scope _p("takes"); Takes::RunMainThreadFrame(); }
	{ PanoramaPerf_Scope _p("sceneeditor"); SceneEditor::RunMainThreadFrame(NativeUi_ConfigUp()); }
	// Round heat map: follows the demo to its round and the camera to its area (inert while off).
	{ PanoramaPerf_Scope _p("heatmap"); Heatmap::RunMainThreadFrame(); }
	// Alternative environment: its pictures, AUTO ALIGN and copy builds land here (inert while unused).
	{ PanoramaPerf_Scope _p("altenv"); AltEnvironment::RunMainThreadFrame(); }
	{ PanoramaPerf_Scope _p("csgoport"); DemoCsgoPort_Tick(); }
	// Debounced persistence for reusable Config / Camera Editor preferences. Shot-specific
	// camera, path and Follow/Attach state stays in its owning subsystem.
	FilmmakerSettings_RunFrame();
	// After every camera driver: what this frame renders, for the scrub frame cache.
	ScrubFrameCache_EndFrame();

	} // main.total includes the UI and backend work above.
	// Close the measurement window for this main-thread frame (no-op unless the probe is armed).
	PanoramaPerf_EndFrame();
}

void Shutdown() {
	if (g_shutdownCalled.exchange(true, std::memory_order_acq_rel))
		return;
	g_shuttingDown.store(true, std::memory_order_release);

	// Phase A: fast, non-blocking main-thread flushes and lightweight cleanups. Always complete
	// before waiting on any background workers so user edits and settings are never lost on quit.
	FilmmakerSettings_Flush();
	SceneKeys_Flush();
	Environment::FlushCommittedEdits();
	WindowResize_Shutdown(); // destroys the resize readout window before the DLL goes away
	WorldDecals::Shutdown();
	SceneEditor::Shutdown();
	LocalImageServer::Shutdown();
	SystemUsage_Shutdown(100);

	// Phase B: worker/helper teardown under a strict wall-clock ceiling (<= 200 ms here + <= 100 ms
	// SystemUsage + <= 200 ms AsyncDurableWriter = <= 500 ms total) so quit cannot reintroduce the
	// 2026-10-15 shutdown hang even if an external helper or worker stalls.
	struct ShutdownSync {
		std::mutex mx;
		std::condition_variable cv;
		bool done = false;
	};
	auto sync = std::make_shared<ShutdownSync>();
	std::thread worker([sync]() {
		RenderBlender_Shutdown();
		DemoRepair_Reset();
		DemoCsgoPort_Shutdown();
		DemoKeyframes_Reset();
		Environment::ShutdownNativeMaterialDerivation();
		FollowCameraRef().Shutdown();
		Heatmap::Shutdown();
		AltEnvironment::Shutdown();
		g_library.Shutdown();
		{
			std::lock_guard<std::mutex> lock(sync->mx);
			sync->done = true;
		}
		sync->cv.notify_one();
	});

	bool finished = false;
	{
		std::unique_lock<std::mutex> lock(sync->mx);
		finished = sync->cv.wait_for(lock, std::chrono::milliseconds(200), [&]() { return sync->done; });
	}
	if (finished) {
		worker.join();
	} else {
		BugReport_Record("shutdown", "Filmmaker::Shutdown worker teardown exceeded 200 ms ceiling; detaching");
		worker.detach();
	}

	// Drain and stop the coalescing durable file writer last so every edit flushed above lands on
	// disk before new_CCS2_Client_Shutdown -> CrashReport_CleanExit().
	AsyncDurableWriter_Shutdown(200);
}

// --- Movie director input taps (forward to the MovieMode singleton) ---
// The pressed key is translated to the key(s) the handler tests, which is how a rebound shortcut
// reaches it (Input/KeybindsMath.h). A key carrying two actions is shown as each in turn until the
// handler takes one.
bool MovieInput_OnKey(int vkey, bool down) {
	int keys[3];
	const int count = Keybinds_Dispatch(vkey, keys);
	for (int i = 0; i < count; ++i) if (MovieModeRef().OnKey(keys[i], down)) return true;
	return false;
}
bool MovieInput_OnMouseButton(int button, bool down, int x, int y) { return MovieModeRef().OnMouseButton(button, down, x, y); }
void MovieInput_ButtonUp(int button) { MovieModeRef().OnButtonUp(button); }
void MovieInput_FocusLost() { MovieModeRef().OnFocusLost(); }
bool MovieInput_OnUiClick(int button, int x, int y) { return MovieModeRef().OnUiClick(button, x, y); }
bool MovieInput_OnMouseWheel(int delta, bool shiftDown, bool ctrlDown, int x, int y) { return MovieModeRef().OnMouseWheel(delta, shiftDown, ctrlDown, x, y); }

// --- HUD panel show/hide ---
void MovieHud_Set(bool visible) { MovieHudRef().SetVisible(visible); }
void MovieHud_Toggle() { MovieHudRef().Toggle(); }
bool MovieHud_Visible() { return MovieHudRef().Visible(); }

// --- Native demo-bar speed buttons on/off ---
void DemoSpeedBar_Set(bool enabled) { DemoBarButtonsRef().SetEnabled(enabled); }
void DemoSpeedBar_Toggle() { DemoBarButtonsRef().Toggle(); }
bool DemoSpeedBar_Enabled() { return DemoBarButtonsRef().Enabled(); }

// --- Camera-marker menu: cursor/suspend hook for main.cpp ---
bool MarkerMenu_WantsCursor() { return CameraPathRef().WantsCursor(); }

// --- Live-match FX test menu: release the GAME mouse so the cursor drives the panel ---
// main.cpp detours CCSGOInput::MouseInputEnabled and returns false while this is true, so
// the engine stops consuming the mouse for player aim and shows the cursor on a LIVE map
// (GetSuspendMirvInput only suspends HLAE's own free-cam look, which does nothing about the
// live player's aim capture). Gated on:
//   - MvmTest_CanUseMenu(): an offline live match with a map loaded and NOT demo playback --
//     the FX menu is a private-match-only harness and must never touch demo playback; and
//   - the live UI actually open with the mouse on it -- the native UI's private-match layout
//     (NativeUi_LiveWantsMouse, Ui/Host/NativeUiHost.h): G (Mouse: Game) drops its flag so
//     aiming/shooting returns. While the Scene Editor is on, its own cursor flag decides.
bool LiveFxMenu_WantsGameMouseReleased() {
	return (NativeUi_LiveWantsMouse() && MvmTest_CanUseMenu()) ||
	       (SceneEditor::Enabled() && SceneEditor::WantsCursor());
}

// --- camera-path view ownership + debug gate (read by main.cpp's view-setup hook) ---
bool CameraPathOwnsView() { return CameraPathRef().OwnsView() || FollowCameraRef().OwnsView(); }
bool CampathDebug() { return CameraPathRef().Debug(); }

// --- Camera Editor Mode (CS2's native UI, Camera and Render workspaces) ---
// Every command and key that opened the old editor opens the native shell on its Camera workspace
// (Ui/Host/NativeUiHost.h).
void CameraEditor_Set(bool enabled) {
	if (enabled) NativeUi_Open(NativeUiWorkspace::Camera);
	else if (NativeUi_IsOpen() && NativeUi_CurrentWorkspace() == NativeUiWorkspace::Camera) NativeUi_Close();
}
// "The editor is up" is the native UI's Camera or Render workspace (NativeUi_EditorUp).
bool CameraEditor_Enabled() { return NativeUi_EditorUp(); }
void CameraEditor_Toggle() { NativeUi_Toggle(NativeUiWorkspace::Camera); }
bool CameraEditor_Active() { return NativeUi_EditorUp(); }
void CameraEditor_SetCursorMode(bool uiCursor) {
	// ONE-DIRECTIONAL on purpose. "Does the user hold the UI cursor?" was being used to mean
	// "may the graph fly the camera?" as well, so EVERY path that handed the cursor back to
	// Panorama -- placing or cancelling a reposition in either camera system, closing Render,
	// restoring after a render job, opening the editor with the Graph panel -- silently RE-ARMED
	// a per-frame absolute pose push. That is the mechanism behind four of the six "camera paths
	// keep taking control of the viewport" triggers in the tester report.
	//
	// Taking free-look still disarms it, which is what the user means by grabbing the camera.
	// Arming stays explicit: `mirv_filmmaker graph drive on`, or a follow/attach preview.
	if (!uiCursor) {
		GraphExpHostRef().SetDrive(false);
		CameraPathRef().StopScrub();
	} else {
		// The cursor is the panel's now, so the mouse is too. Without this, one click into the game
		// earlier in the session left CS2's mouse input live under the UI, and the next right-click
		// over the preview started CS2's own look-around and took the pointer away.
		MouseCapture_ReleaseForUi("ui cursor on");
	}
}

// The old scaled-preview preference (`editor scale`, saved as editor.scale). Scaling is not optional
// any more (Render/WorkspacePreview.h); the flag lives in Movie/GameHudView.h so the verb and the
// setting still answer.
void CameraEditor_SetScale(bool enabled) { GameHudView_SetScaledPreview(enabled); }
void CameraEditor_ToggleScale() { GameHudView_ToggleScaledPreview(); }
bool CameraEditor_ScaleActive() { return GameHudView_ScaledPreview(); }
const char* CameraEditor_HudViewName() { return GameHudView_Name(); }

// --- Camera-path preview: HUD masked (Tab) -> MovieHud hides itself this frame ---
bool CameraPath_PreviewHudHidden() { return CameraPathRef().PreviewHudHidden(); }

// --- Standalone 3D Scene Editor ---
bool SceneEditor_Enabled() { return SceneEditor::Enabled(); }
bool SceneEditor_WantsCursor() { return SceneEditor::WantsCursor(); }
void SceneEditor_SetCursor(bool cursor) { SceneEditor::SetCursor(cursor); }
void SceneEditor_ToggleCursor() { SceneEditor::ToggleCursor(); }
bool SceneEditor_BusyEditing() { return SceneEditor::BusyEditing(); }
bool SceneEditor_FlyCam() { return SceneEditor::FlyCam(); }

// --- Camera graph: the model's owner (Movie/GraphExpHost.h) ---
bool GraphEditorExperiment_OwnsView() { return GraphExpHostRef().OwnsView(); }
bool GraphEditorExperiment_Drive() { return GraphExpHostRef().Drive(); }

// --- Fisheye lens (barrel-distortion D3D pass, decoupled from deleted ActionCam) ---
bool Fisheye_Enabled() { return s_fisheyeEnabled; }
void Fisheye_SetEnabled(bool on) { s_fisheyeEnabled = on; PublishFisheye(); }
void Fisheye_Toggle() { Fisheye_SetEnabled(!s_fisheyeEnabled); }
void Fisheye_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* arg = (argc >= 3) ? args->ArgV(2) : "toggle";
	if (0 == _stricmp(arg, "state")) {
		advancedfx::Message("[fisheye][state] %s\n", s_fisheyeEnabled ? "on" : "off");
		return;
	}
	if (0 == _stricmp(arg, "on") || 0 == _stricmp(arg, "1")) Fisheye_SetEnabled(true);
	else if (0 == _stricmp(arg, "off") || 0 == _stricmp(arg, "0")) Fisheye_SetEnabled(false);
	else Fisheye_Toggle();
	advancedfx::Message("mirv_filmmaker: fisheye lens %s.\n", s_fisheyeEnabled ? "ON" : "off");
}

} // namespace Filmmaker
