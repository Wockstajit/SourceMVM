#include "../Takes/Takes.h"
#include "../Environment/EnvironmentScene.h"
#include "../Props/Props.h"
#include "MovieMode.h"
#include "../MouseCapture.h" // MouseCapture_TakeForCamera
#include "../Window/WindowResize.h" // WindowResize_GetClientSize: place clicks / notches on the preview

#include "CameraBridge.h"
#include "CameraPath.h"
#include "FollowCamera.h"
#include "../Filmmaker.h"
#include "../MvmTest.h"              // mvm_test offline FX menu
#include "HudBlackout.h"          // F8: clear every overlay while directing
#include "NativeDemoBar.h"        // CS2's demo bar: its on-screen rect and the camera its button names
#include "../Render/RenderCommand.h"  // Render_IsModalOpen / Render_IsJobActive: Esc leaves the Render workspace
#include "../Render/RenderQueue.h"         // RenderQueue_Running: Esc stops the queue with its render
#include "../Render/RenderSessionDriver.h" // RenderSessionDriver_WantsChromeHidden: Esc cancels a hidden render
#include "../Panorama/MovieHud.h"
#include "../Ui/Host/NativeUiHost.h" // NativeUi_Up / WantsKeyboard: CS2's native UI
#include "../Debug/MvmDebugLog.h" // MvmDebugLog_*
#include "../Demo/PlayingDemoPath.h" // ResolvePlayingDemoPath: per-demo X-ray default
#include "../Relight/RelightLightEditor.h" // LightEditorKey: F/Esc while the light editor is on
#include "../../MirvTime.h"
#include "../../ClientEntitySystem.h" // AfxGetLocalObserverState: the camera CS2 is showing
#include "../../MirvCommands.h"       // MirvFov_*: Ctrl+wheel FOV in CS2's own cameras
#include "FreeCamStepMath.h"          // NextFreeCamSpeed: Shift+wheel steps sv_specspeed the same way

#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/icvar.h" // sv_specspeed

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

// Provided by main.cpp (same global the Filmmaker "Watch" action uses).
extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

// CS2's native UI takes presses on its panels, the wheel over them, typing and Esc before MovieMode
// is asked (Ui/Host/UiInput.h), so everything that reaches here while it is up is the game's,
// exactly as with no workspace open.

// Virtual-key codes for the director keys (avoid relying on <windows.h> macros
// for letters, which don't exist).
namespace {
	constexpr int kVK_X = 0x58;
	constexpr int kVK_ROLL_RIGHT = 0xE8; // KeybindsMath::kRollRightKey
	constexpr int kVK_ROLL_LEFT = 0xE9;  // KeybindsMath::kRollLeftKey
	constexpr int kVK_F8 = 0x77;    // toggle the director help/status HUD
	constexpr int kVK_SHIFT = 0x10; // hold = slow/fine free-cam movement
	constexpr int kVK_CONTROL = 0x11;
	constexpr int kVK_SPACE = 0x20; // pause / resume the demo
	constexpr int kVK_LEFT = 0x25;  // skip -15s
	constexpr int kVK_RIGHT = 0x27; // skip +15s
	constexpr int kVK_ESC = 0x1B;   // close menu / cancel reposition / stop preview
	// Camera-marker / dolly path keys (BO2-style):
	constexpr int kVK_K = 0x4B;     // place a camera marker
	constexpr int kVK_L = 0x4C;     // delete the aimed-at marker
	constexpr int kVK_F = 0x46;     // edit the aimed-at marker
	constexpr int kVK_G = 0x47;     // toggle cursor in Scene Editor
	constexpr int kVK_D = 0x44;     // free-cam movement: while a path plays, any of W/A/S/D stops it
	constexpr int kVK_INSERT = 0x2D; // mvm_test FX menu toggle (offline live match)
	constexpr int kVK_A = 0x41;
	constexpr int kVK_J = 0x4A;     // arm / play / stop the camera path
	constexpr int kVK_W = 0x57;     // free-cam movement: while a path plays, any of W/A/S/D stops it
	constexpr int kVK_S = 0x53;
	constexpr int kVK_T = 0x54;     // recoil test shot while Config is open (KeybindsMath "recoil.test")

	constexpr int kSkipSeconds = 5; // demo skip step: arrow keys and the bar's -/+ buttons

	// CS2 OBS_MODE_* enum: FIXED=1, IN_EYE=2, CHASE=3, ROAMING=4 (huddemocontroller.js). The three
	// demo cameras, in the order CS2's own camera button steps them.
	const char* SpecModeCommand(MovieMode::Mode m) {
		switch (m) {
		case MovieMode::Mode::ThirdPerson: return "spec_mode 3"; // chase
		case MovieMode::Mode::FreeCam: return "spec_mode 4";     // roaming
		default: return "spec_mode 2";                           // in-eye
		}
	}
	MovieMode::Mode ModeFromObserver(uint8_t obsMode) {
		if (obsMode == 3) return MovieMode::Mode::ThirdPerson;
		if (obsMode == 4) return MovieMode::Mode::FreeCam;
		return MovieMode::Mode::Default;
	}

	// The director input taps must do NOTHING (and must not consume the event)
	// unless a demo is actively playing. Otherwise they swallow main-menu /
	// live-game mouse and key input. Called from the WndProc thread.
	bool IsDemoActive() {
		if (!g_pEngineToClient)
			return false;
		auto pDemo = g_pEngineToClient->GetDemoFile();
		return pDemo && (pDemo->IsPlayingDemo() || pDemo->IsDemoPaused());
	}
}

// Skip the demo backward/forward by kSkipSeconds via an absolute demo_gototick (CS2 has no
// relative skip command). Coalesced on the main thread in FlushActions() so rapid taps accumulate
// cleanly instead of flooding stale pre-seek ticks.
void MovieMode::SkipSeconds(int direction) {
	if (direction == 0) return;
	std::lock_guard<std::mutex> lk(m_mutex);
	m_pendingSkipSteps += (direction > 0) ? +1 : -1;
	m_hasPendingWork.store(true, std::memory_order_release);
}

MovieMode& MovieModeRef() {
	static MovieMode s_instance;
	return s_instance;
}

void MovieMode::EnqueueCmd(const std::string& c) {
	std::lock_guard<std::mutex> lk(m_mutex);
	m_cmdQueue.push_back(c);
	m_hasPendingWork.store(true, std::memory_order_release);
}

bool MovieMode::OnMouseWheel(int delta, bool shiftDown, bool ctrlDown, int x, int y) {
	// LIVE private match: this has to come BEFORE the !IsDemoActive() bail below, or the wheel would
	// return false here and go straight to the game.
	//
	// The native UI's private-match layout scrolls its own cards (Ui/Host/UiInput.h takes the wheel
	// over them); a notch over the game while it holds the mouse is swallowed so it cannot switch the
	// player's weapon. With the mouse on the player (G) the wheel is the player's. The Scene Editor's
	// own wheel rules below apply while it is on.
	if (NativeUi_LiveUp() && !SceneEditor_Enabled())
		return NativeUi_LiveWantsMouse();
	if (SceneEditor_Enabled()) {
		if (!SceneEditor_WantsCursor() && CameraBridge_GetFreeCamEnabled()) {
			if (delta != 0) {
				if (ctrlDown) CameraBridge_AdjustFreeCamFov(delta > 0 ? +1 : -1);
				else CameraBridge_AdjustFreeCamSpeed(delta > 0 ? +1 : -1);
			}
			return true;
		}
		if (SceneEditor_WantsCursor())
			return true; // the cursor is on the scene editor's UI: the notch is not the game's
		return false;
	}
	if (!IsDemoActive())
		return false;
	if (delta == 0)
		return false;

	// In the director FREE CAM the wheel drives the camera when a modifier is held:
	//   Ctrl+scroll  = FOV zoom -- up = zoom in (lower FOV), down = zoom out (higher FOV),
	//   Shift+scroll = move SPEED (documented control).
	if (CameraBridge_GetFreeCamEnabled() && (ctrlDown || shiftDown)) {
		if (ctrlDown) CameraBridge_AdjustFreeCamFov(delta > 0 ? +1 : -1);
		else CameraBridge_AdjustFreeCamSpeed(delta > 0 ? +1 : -1);
		return true;
	}

	// Plain wheel: over the game it always steps CS2's camera. A notch over one of the native UI's
	// panels never gets here (Ui/Host/UiInput.h takes it first).
	// The caller reads the real keys. Our own m_controlDown is not asked: it can miss a release.
	const bool modifier = ctrlDown || shiftDown;
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("movie.wheel", "delta=%d at %d,%d shift=%d ctrl=%d -> %s",
			delta, x, y, shiftDown ? 1 : 0, ctrlDown ? 1 : 0,
			ctrlDown ? "fov" : (shiftDown ? "speed" : "camera"));
	// In CS2's own cameras: Ctrl+wheel = FOV in any of them, Shift+wheel = CS2's free-cam fly speed.
	// Applied on the main thread (ApplyNativeCameraControls).
	if (modifier) {
		std::lock_guard<std::mutex> lk(m_mutex);
		if (ctrlDown) m_pendingFov += delta > 0 ? +1 : -1;
		else m_pendingSpeed += delta > 0 ? +1 : -1;
		m_hasPendingWork.store(true, std::memory_order_release);
		return true;
	}

	// Steps CS2's own demo camera, wrapping around at the ends:
	// up   = First person -> Chase -> Free cam -> First person ...
	// down = First person -> Free cam -> Chase -> First person ...
	// Applied on the main thread (FlushActions).
	// A path that is playing or armed ends first: stepping the camera takes the view away from it,
	// and it would otherwise run on unseen and jump the view back at its last key.
	{
		const CameraPath::Mode cpMode = CameraPathRef().GetMode();
		if (cpMode == CameraPath::Mode::PreviewPlaying || cpMode == CameraPath::Mode::PreviewArmed) {
			EnqueueCmd("mirv_filmmaker marker previewstop");
			if (MvmDebugLog_Active()) MvmDebugLog_Linef("movie.input", "path stopped by the wheel");
		}
	}
	std::lock_guard<std::mutex> lk(m_mutex);
	m_pendingCycle += delta > 0 ? +1 : -1;
	m_hasPendingWork.store(true, std::memory_order_release);
	return true;
}

void MovieMode::SetUiClickRegions(bool previewValid, float px0, float py0, float px1, float py1) {
	std::lock_guard<std::mutex> lk(m_mutex);
	m_uiPreviewValid = previewValid;
	m_uiPreview[0] = px0; m_uiPreview[1] = py0; m_uiPreview[2] = px1; m_uiPreview[3] = py1;
}

// Where (x, y) falls this frame against the native UI's game preview (the rect the world blit uses).
// True when there is no preview: a point that cannot be placed is not outside it.
bool MovieMode::PreviewContains(int x, int y) {
	int clientW = 0, clientH = 0;
	WindowResize_GetClientSize(clientW, clientH);
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_uiPreviewValid || clientW <= 0 || clientH <= 0 || !(m_uiPreview[2] > m_uiPreview[0]) || !(m_uiPreview[3] > m_uiPreview[1]))
		return true;
	return (float)x >= m_uiPreview[0] * (float)clientW && (float)x < m_uiPreview[2] * (float)clientW
		&& (float)y >= m_uiPreview[1] * (float)clientH && (float)y < m_uiPreview[3] * (float)clientH;
}

bool MovieMode::OnUiClick(int button, int x, int y) {
	if (!IsDemoActive())
		return false;
	// Surfaces that place something with the click, or own every click while they are up, are left
	// to OnMouseButton exactly as before.
	if (FollowCameraRef().Repositioning() || CameraPathRef().GetMode() == CameraPath::Mode::Reposition
		|| CameraPathRef().MenuOpen())
		return false;

	// Right clicks reach the camera and scene-tool handling in OnMouseButton.
	if (button == 1)
		return false;

	// CS2's own demo bar (scrubber, camera button) is the UI on screen when the native UI is closed,
	// and a press on it is the bar's, press and release. In the free cam it used to become a
	// hold-to-look (OnMouseButton swallows every click there), so the bar's buttons were dead until
	// the wheel cycled back to one of CS2's own cameras (mvm_debug 2026-10-17 08:13).
	if (NativeDemoBar_Contains(x, y)) {
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("input.uiclick", "x=%d y=%d on the demo bar -> the bar's (no look, no capture)", x, y);
		return true;
	}

	// A camera path playing (J) drives the view by itself; it never needs the mouse. A click
	// while it plays hands the mouse back to the UI instead of capturing it for free look, which
	// left users stuck looking through the dolly with a captured cursor and no way out.
	if (CameraPathRef().GetMode() == CameraPath::Mode::PreviewPlaying && !CameraPathRef().AutoWaiting()) {
		// Hand the mouse to the UI for now: NOT MouseCapture_SetFree, which also switches
		// click-to-capture off for good, so no later click gave CS2 the mouse back (2026-10-17).
		MouseCapture_ReleaseForUi("click while a camera path plays");
		return true;
	}
	return false;
}

bool MovieMode::OnMouseButton(int button, bool down, int x, int y) {
	if (!down) OnButtonUp(button);
	// Follow Camera reposition uses the same free-look + left-click placement model
	// as path-marker repositioning.
	if (button == 0 && IsDemoActive() && FollowCameraRef().Repositioning()) {
		if (down) EnqueueCmd("mirv_filmmaker follow repositionplace");
		return true;
	}
	// While repositioning a camera marker, left-click places the selected marker at
	// the current camera pose. Consume both down+up so MirvInput doesn't treat it as
	// a free-cam drag and the game doesn't switch spectator targets.
	if (button == 0 && IsDemoActive()
		&& CameraPathRef().GetMode() == CameraPath::Mode::Reposition) {
		if (down) EnqueueCmd("mirv_filmmaker marker repositionplace");
		return true;
	}
	// Private-match clicks are PASSED THROUGH either way, on purpose.
	//
	// What stops a click from shooting is not this function -- it is the CCSGOInput::
	// MouseInputEnabled detour in main.cpp, which returns false while
	// LiveFxMenu_WantsGameMouseReleased() holds, so the engine stops consuming the mouse for
	// aim and the native UI gets the click.
	if (SceneEditor_Enabled()) {
		// Flying the scene editor's camera: the left button has nothing to do there, and passed on it
		// fired the player's gun out of sight. It still takes the mouse back after Alt+Tab.
		if (button == 0 && !SceneEditor_WantsCursor() && CameraBridge_GetFreeCamEnabled()) {
			if (down) MouseCapture_TakeForCamera("sceneeditor click while flying");
			return true;
		}
		if (button == 1) {
			if (down && SceneEditor_WantsCursor()) {
				if (!PreviewContains(x, y)) return true;
				m_sceneEditorRmbLook.store(true, std::memory_order_relaxed);
				SceneEditor_SetCursor(false);
				MouseCapture_TakeForCamera("sceneeditor rmb fly");
				return true;
			}
			if (!down && m_sceneEditorRmbLook.exchange(false, std::memory_order_relaxed)) {
				SceneEditor_SetCursor(true);
				MouseCapture_ReleaseForUi("sceneeditor rmb fly end");
				return true;
			}
		}
		return false;
	}
	// While OUR free cam owns the view (camera editor, camera paths, follow camera), swallow
	// LMB/RMB so CS2's spectator doesn't yank the view to a different player. CS2's own chase
	// and free cameras are NOT gated here: there a held button is CS2's look-around drag.
	// EXCEPTION: when the marker edit menu is open the click must reach Panorama (its buttons).
	// NOTE: consuming here (return true) makes main.cpp's WndProc `return 0` BEFORE
	// CallWindowProcW, so Panorama never sees the click.
	if (IsDemoActive()
		&& CameraBridge_GetFreeCamEnabled()
		&& !CameraPathRef().MenuOpen()) {
		// The click is swallowed (no player switch), but it still means "I want to steer":
		// take the mouse, which the swallow would otherwise keep MouseCapture from ever seeing.
		// Not while a camera path plays: then the click gives the mouse back (see OnUiClick).
		if (down && CameraPathRef().GetMode() == CameraPath::Mode::PreviewPlaying && !CameraPathRef().AutoWaiting()) {
			MouseCapture_ReleaseForUi("freecam click while a camera path plays");
		} else if (down) {
			MouseCapture_TakeForCamera("freecam click");
			// The click is a hold-to-look (m_flyHoldButton): the release gives the mouse back. Under
			// CS2's native UI (its Render workspace included) a press on the game is a hold too.
			if (!Render_IsModalOpen() || NativeUi_Up())
				m_flyHoldButton = button;
		}
		return true;
	}
	// Otherwise never consume clicks: CS2 steps players or drags its camera with them, and the
	// native demo UI (demoui) needs clicks to reach Panorama.
	return false;
}

void MovieMode::OnButtonUp(int button) {
	int held = button;
	if (m_flyHoldButton.compare_exchange_strong(held, -1)) {
		MouseCapture_ReleaseForUi("freecam hold released");
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("input.uiclick", "button=%d released -> free cam hold ends, mouse back", button);
	}
}

void MovieMode::OnFocusLost() {
	m_controlDown = m_shiftDown = m_spaceDown = m_leftDown = m_rightDown = false;
	m_rollLeft.store(false, std::memory_order_relaxed);
	m_rollRight.store(false, std::memory_order_relaxed);
}

bool MovieMode::OnKey(int vkey, bool down) {
	if (vkey == kVK_CONTROL) {
		const bool changed = m_controlDown != down;
		m_controlDown = down;
		// CS2 binds Ctrl to the overview/map panel during demos. Consume both edges in
		// every director mode, while retaining the state for our own shortcuts (Ctrl+Z,
		// Ctrl+A, Ctrl+Shift+Z). Live play and menus still use their normal input path.
		const bool consumed = IsDemoActive();
		if (changed && MvmDebugLog_Active())
			MvmDebugLog_Linef("movie.input", "ctrl down=%d consumed=%d", down ? 1 : 0, consumed ? 1 : 0);
		return consumed;
	}
	// Track Shift for chord detection (Ctrl+Shift+Z = redo). Don't return -- Shift still drives
	// the free-cam slow modifier further below.
	if (vkey == kVK_SHIFT)
		m_shiftDown = down;

	// Insert belongs exclusively to the offline live-game test panel. During demos Config is
	// opened from the native demo bar, so swallow both key edges and never let an Insert bind
	// leak through to the game.
	if (vkey == kVK_INSERT) {
		if (IsDemoActive())
			return true;
		if (down && MvmTest_HandleInsertKey())
			return true;
	}

	// Bot takes: F6 records, F7 plays. Only claimed in a private match; a demo keeps these keys.
	if (Takes::HandleKey(vkey, down))
		return true;

	// Config is also available in the offline mvm_test harness, so its typed fields must claim
	// keyboard input BEFORE the demo-only early return below. Otherwise digits reach the game in
	// test/live mode even though WM_CHAR is simultaneously filling Width or Height.
	// A render that records the game's HUD hides the editor, its Cancel button with it: Esc cancels
	// there. Ahead of every other Esc, and both edges are held so the release never reaches the game.
	static bool renderEscapeHeld = false;
	if (vkey == kVK_ESC && (renderEscapeHeld || RenderSessionDriver_WantsChromeHidden())) {
		if (down && !renderEscapeHeld) {
			if (RenderQueue_Running()) EnqueueCmd("mirv_filmmaker render queue stop");
			EnqueueCmd("mirv_filmmaker render cancel");
		}
		renderEscapeHeld = down;
		return true;
	}
	// The blackout (F8) hides everything that could end it, cards, tools and modes included, so Esc ends
	// the blackout before it closes anything the user cannot see. Both edges are held.
	if (vkey == kVK_ESC) {
		static bool blackoutEscapeHeld = false;
		if (!down && blackoutEscapeHeld) {
			blackoutEscapeHeld = false;
			return true;
		}
		if (down && HudBlackout_Active()) {
			HudBlackout_Set(false);
			blackoutEscapeHeld = true;
		}
		if (down && blackoutEscapeHeld) return true; // key repeat of the same press
	}

    // The light editor (Lighting > Edit lights) owns F and Esc while it is on.
    if (!(m_controlDown && vkey == kVK_F) && Relight::LightEditorKey(vkey, down))
        return true;
    // Placing or dragging a CS2 asset in the view: Esc drops the placement / puts the prop back.
    static bool propsEscapeHeld = false;
    if (vkey == kVK_ESC && (propsEscapeHeld || Props_EditorBusy())) {
        if (down && !propsEscapeHeld) EnqueueCmd("mirv_filmmaker props cancel");
        propsEscapeHeld = down;
        return true;
    }
    static bool environmentEscapeHeld = false;
    if (vkey == kVK_ESC && (environmentEscapeHeld || Environment::PositionEditing())) {
        if (down && !environmentEscapeHeld) EnqueueCmd("mirv_filmmaker environment edit cancel");
        environmentEscapeHeld = down;
        return true;
    }

	static bool sceneEditorEscapeHeld = false;
	if (vkey == kVK_ESC && (sceneEditorEscapeHeld || SceneEditor_Enabled())) {
		if (down && !sceneEditorEscapeHeld) {
			if (SceneEditor_BusyEditing()) EnqueueCmd("mirv_filmmaker sceneeditor cancel");
			else EnqueueCmd("mirv_filmmaker sceneeditor off");
		}
		sceneEditorEscapeHeld = down;
		return true;
	}
	if (vkey == kVK_G && !m_controlDown && SceneEditor_Enabled() && !IsDemoActive()) {
		static bool sceneEditorGHeld = false;
		if (down && !sceneEditorGHeld) {
			const bool nextCursor = !SceneEditor_WantsCursor();
			EnqueueCmd(nextCursor ? "mirv_filmmaker sceneeditor cursor on" : "mirv_filmmaker sceneeditor cursor off");
			if (nextCursor) MouseCapture_ReleaseForUi("sceneeditor G cursor on");
			else MouseCapture_TakeForCamera("sceneeditor G fly on");
		}
		sceneEditorGHeld = down;
		return true;
	}
	// G in a private match with the native UI up: the mouse goes between the UI and the player
	// (the test bar shows which). The Scene Editor's G above wins while it is on.
	if (vkey == kVK_G && !m_controlDown && !IsDemoActive() && NativeUi_LiveUp()) {
		static bool liveGHeld = false;
		if (down && !liveGHeld) NativeUi_ToggleLiveCursor();
		liveGHeld = down;
		return true;
	}
	// While Scene Editor Fly Cam is armed in cursor mode (no RMB held), swallow movement/action keys
	// so WASD/Space do not walk the local player body while hovering UI controls.
	if (SceneEditor_Enabled() && SceneEditor_FlyCam() && SceneEditor_WantsCursor() && !m_sceneEditorRmbLook.load()) {
		if (vkey == 0x57 || vkey == 0x41 || vkey == 0x53 || vkey == 0x44 ||
		    vkey == 0x51 || vkey == 0x45 || vkey == 0x52 || vkey == kVK_F || vkey == kVK_SPACE) {
			return true;
		}
	}
	// A typed field in the native UI (the Render workspace's number boxes too): the same physical key
	// must not also run a director binding (it paused the demo on every "6" typed into an fps box).
	// Its input layer already keeps the keys while one has the keyboard.
	if (NativeUi_WantsKeyboard())
		return true;

	// Config also opens in the offline live-test harness, outside any demo: Esc closes it there too
	// (see the demo-side Esc handling below for the full rule).
	if (vkey == kVK_ESC && !IsDemoActive()) {
		static bool liveConfigEscapeHeld = false;
		if (!down && liveConfigEscapeHeld) { liveConfigEscapeHeld = false; return true; }
		if (down && NativeUi_ConfigUp()) {
			if (!liveConfigEscapeHeld) EnqueueCmd("mirv_filmmaker config close");
			liveConfigEscapeHeld = true;
			return true;
		}
	}

	// T fires one kick with the recoil settings being edited, while Config is up (Config > Camera, Test
	// Shot). In a private match only while the UI has the mouse: with it on the player, T is the game's.
	{
		static bool testShotHeld = false;
		if (vkey == kVK_T && (down || testShotHeld)) {
			const bool ours = NativeUi_ConfigUp() && !m_controlDown && !HudBlackout_Active() && !Render_IsJobActive()
				&& (IsDemoActive() || NativeUi_LiveWantsMouse());
			if (testShotHeld || ours) {
				if (!testShotHeld) EnqueueCmd("mirv_filmmaker weaponrecoil test");
				testShotHeld = down;
				return true;
			}
		}
	}

	if (!IsDemoActive())
		return false; // director keys only act while a demo plays

	// A running render owns the keyboard: any key reaching CS2 can draw into the capture (Shift+F2
	// opened the native demo bar over a render, user report 2026-10-13; Tab, binds, ...). The job's
	// own Cancel button is the way out, or Esc above while the render hides it.
	if (Render_IsJobActive())
		return true;
	// Swallow OS keyboard AUTO-REPEAT for Space: held Space streams WM_KEYDOWN (down=true)
	// with no intervening up, and every camera-path transport branch below toggles on down,
	// so a held key would start then immediately pause/restart. Act once per physical press;
	// repeats are consumed (return true) so the game never sees them.
	if (vkey == kVK_SPACE) {
		if (down && m_spaceDown) return true;
		m_spaceDown = down;
	}

	// Ctrl chords are not the single-letter director keys: Ctrl+K searches the editor and must not
	// place a camera key as well. While the editor is up the chord is its own, not the game's.
	if (m_controlDown && (vkey == kVK_J || vkey == kVK_K || vkey == kVK_L || vkey == kVK_F))
		return NativeUi_Up();

	using CPMode = CameraPath::Mode;
	const CPMode cpMode = CameraPathRef().GetMode();

	// J plays the camera path from its first key: it lands the demo there and starts the dolly by
	// itself, and the next press stops it. The older two-step flow (J arms, Space plays) read as "J
	// does nothing" to anyone who did not know the second step (user report 2026-11-08). Space still
	// starts a path that was armed from the console.
	// Trying to fly while a camera path plays ends the playback: the user wants the camera back.
	// The key is not swallowed, so the free cam moves on the same press.
	if (down && cpMode == CPMode::PreviewPlaying && !m_controlDown
		&& (vkey == kVK_W || vkey == kVK_A || vkey == kVK_S || vkey == kVK_D)) {
		EnqueueCmd("mirv_filmmaker marker previewstop");
		if (MvmDebugLog_Active()) MvmDebugLog_Linef("movie.input", "path stopped by movement key %d", vkey);
	}

	if (vkey == kVK_J) {
		if (down) {
			// While AUTO is following the path, J still means "play it from the first key".
			if ((cpMode == CPMode::PreviewPlaying && !CameraPathRef().AutoPlaying())
				|| (cpMode == CPMode::PreviewArmed && CameraPathRef().PlaybackPending()))
				EnqueueCmd("mirv_filmmaker marker previewstop");
			else if (cpMode == CPMode::PreviewArmed)
				EnqueueCmd("mirv_filmmaker marker play");
			else
				EnqueueCmd("mirv_filmmaker marker playfromstart");
		}
		return true;
	}

	// --- camera-path sub-modes take priority over the normal director keys ---
	if (FollowCameraRef().Repositioning()) {
		// Esc only. X is free-cam roll and the xray toggle, and repositioning is a free-look
		// mode -- binding cancel to it meant rolling the camera aborted the reposition.
		if (vkey == kVK_ESC) {
			if (down) EnqueueCmd("mirv_filmmaker follow repositioncancel");
			return true;
		}
		if (vkey == kVK_LEFT || vkey == kVK_RIGHT) return true;
	}
	if (cpMode == CPMode::Reposition) {
		// Free-look to position; left-click places (OnMouseButton); Esc cancels.
		if (vkey == kVK_ESC) {
			if (down) EnqueueCmd("mirv_filmmaker marker repositioncancel");
			return true;
		}
		if (vkey == kVK_LEFT || vkey == kVK_RIGHT) return true; // don't scrub the demo
	} else if (cpMode == CPMode::PreviewArmed) {
		// Armed camera-path preview: Space starts the dolly, Esc cancels.
		if (vkey == kVK_SPACE) { if (down) EnqueueCmd("mirv_filmmaker marker play"); return true; }
		if (vkey == kVK_ESC) { if (down) EnqueueCmd("mirv_filmmaker marker previewstop"); return true; }
		if (vkey == kVK_LEFT || vkey == kVK_RIGHT) return true;
	} else if (cpMode == CPMode::PreviewPlaying) {
		// Keep pause/stop routed through CameraPath so demo playback and pose pushing stay in sync.
		if (vkey == kVK_SPACE) { if (down) EnqueueCmd("mirv_filmmaker camtl pause"); return true; }
		if (vkey == kVK_ESC) { if (down) EnqueueCmd("mirv_filmmaker marker previewstop"); return true; }
		if (vkey == kVK_LEFT || vkey == kVK_RIGHT) return true;
	}

	// ESC closes the marker edit menu (and is consumed so CS2's pause menu doesn't
	// pop). Only acts while the menu is open; otherwise ESC passes through normally so
	// CS2's pause menu opens as usual -- the camera editor/timeline stays visible behind
	// it (the HUD no longer tears down while paused), which is the intended behaviour.
	if (vkey == kVK_ESC) {
		if (CameraPathRef().MenuOpen()) {
			if (down) EnqueueCmd("mirv_filmmaker marker close");
			return true;
		}
		// Esc closes ONE layer at a time, from topmost popup/modal inward, and is consumed so CS2's
		// pause menu does not open on the same press; once no filmmaker UI is open, the next Esc
		// reaches CS2 as usual. Both edges are held so the release never leaks to the game either.
		// A running render keeps its workspace: its own Cancel button is the way out.
		static bool uiEscapeHeld = false;
		if (!down && uiEscapeHeld) {
			uiEscapeHeld = false;
			return true;
		}
		const bool anyUi = Render_IsModalOpen();
		if (down && anyUi) {
			if (!uiEscapeHeld && !Render_IsJobActive())
				EnqueueCmd("mirv_filmmaker render close");
			uiEscapeHeld = true;
			return true;
		}
		return false;
	}

	if (vkey == kVK_F8) {
		// CLEAR THE WHOLE SCREEN, not just the CONTROLS card. F8 used to toggle only the floating
		// director panel, which is a small part of what is actually drawn while directing -- the
		// timeline, the editor workspace, the Config sidebar, the native gameplay HUD (crosshair,
		// radar, health/ammo, spectator strip) and the native demo bar all stayed up. For framing
		// or recording a shot the useful action is "hide everything", so that is what it does.
		// Nothing is closed: see HudBlackout.h, it is a render-time flag, so a second press puts
		// the screen back exactly as it was.
		// A director panel that was switched off (outside a demo, or `mirv_filmmaker hud off`) comes
		// back on the next F8 instead: blackout alone never re-showed it, so it stayed gone for good.
		if (down) {
			if (!IsDemoActive()) MovieHudRef().Toggle(); // outside a demo there is no game HUD to clear
			else if (!MovieHud_Visible()) { MovieHud_Set(true); HudBlackout_Set(false); }
			else HudBlackout_Toggle();
		}
		return true;
	}

	// Space plays the DEMO. The camera path layer's AUTO button makes the view follow the path while
	// the playhead is inside it (CameraPath::RunAutoPath), and J plays the path.
	if (vkey == kVK_SPACE) {
		// Toggle demo pause. Read the LIVE pause state (not a cached bool) so we
		// stay in sync when the native demo bar / console also pauses.
		if (down) {
			bool paused = false;
			if (g_pEngineToClient) {
				if (auto pDemo = g_pEngineToClient->GetDemoFile())
					paused = pDemo->IsDemoPaused();
			}
			EnqueueCmd(paused ? "demo_resume" : "demo_pause");
		}
		return true; // consume up+down so the game never sees Space (no jump)
	}

	if (vkey == kVK_LEFT || vkey == kVK_RIGHT) {
		bool& keyDown = (vkey == kVK_RIGHT) ? m_rightDown : m_leftDown;
		if (!down) {
			keyDown = false;
			return true;
		}
		const auto now = std::chrono::steady_clock::now();
		if (!keyDown || now - m_lastArrowSkip >= std::chrono::milliseconds(200)) {
			keyDown = true;
			m_lastArrowSkip = now;
			SkipSeconds(vkey == kVK_RIGHT ? +1 : -1);
		}
		return true;
	}

	if (vkey == kVK_SHIFT) {
		// Slow/fine movement while held — only meaningful in free cam (our
		// camera). Always release-restore so sensitivity can't get stuck low.
		// Don't consume: Shift may be bound elsewhere and MirvInput ignores it.
		if (down) {
			if (CameraBridge_GetFreeCamEnabled())
				CameraBridge_SetFreeCamSlow(true);
		} else {
			CameraBridge_SetFreeCamSlow(false);
		}
		return false;
	}

	// Held X / Z roll CS2's own free cam (ApplyNativeCameraControls), like they roll ours. A release
	// always clears, so a camera change mid-hold cannot leave the roll running.
	// Roll has its own two codes (Input/KeybindsMath.h): X and Z out of the box, wherever the
	// user put them otherwise.
	if ((vkey == kVK_ROLL_RIGHT || vkey == kVK_ROLL_LEFT) && !CameraBridge_GetFreeCamEnabled()) {
		std::atomic<bool>& held = vkey == kVK_ROLL_RIGHT ? m_rollRight : m_rollLeft;
		if (!down && held.load(std::memory_order_relaxed)) {
			held.store(false, std::memory_order_relaxed);
			return true;
		}
		if (down && !m_controlDown) {
			Mode cur;
			{
				std::lock_guard<std::mutex> lk(m_mutex);
				cur = m_mode;
			}
			if (cur == Mode::FreeCam) {
				held.store(true, std::memory_order_relaxed);
				return true;
			}
		}
	}

	if (vkey == kVK_X) {
		// In free cam, X is already roll (MirvInput) -> don't steal it.
		if (CameraBridge_GetFreeCamEnabled() || m_controlDown)
			return false;
		if (down) {
			bool nowOn;
			{
				std::lock_guard<std::mutex> lk(m_mutex);
				m_xray = !m_xray;
				nowOn = m_xray;
			}
			EnqueueCmd(nowOn ? "spec_show_xray 1" : "spec_show_xray 0");
		}
		return true;
	}

	// --- camera-marker / dolly path keys (normal editing mode only) ---
	// All marker mutation runs on the main thread via the mirv_filmmaker console
	// dispatch (FlushActions executes the queued command there). We only enqueue
	// here and read the atomic "aimed-at" marker index for L/F targeting.
	if (cpMode == CPMode::Editing) {
		if (vkey == kVK_K) {
			// Place a marker at the current camera pose (any camera mode).
			if (down) EnqueueCmd("mirv_filmmaker marker place");
			return true;
		}

		if (vkey == kVK_L) {
			// Delete the marker the camera is aimed at (consume only when targeting).
			int h = CameraPathRef().HoveredAtomic();
			if (h >= 0) {
				if (down) EnqueueCmd(std::string("mirv_filmmaker marker delete ") + std::to_string(h));
				return true;
			}
			return false;
		}

		if (vkey == kVK_F) {
			// F toggles the marker settings menu: close it if open, else open it for
			// the aimed-at marker. Otherwise defer so MirvInput keeps F = free-cam down.
			if (CameraPathRef().MenuOpen()) {
				if (down) EnqueueCmd("mirv_filmmaker marker close");
				return true;
			}
			int h = CameraPathRef().HoveredAtomic();
			if (h >= 0) {
				if (down) EnqueueCmd(std::string("mirv_filmmaker marker edit ") + std::to_string(h));
				return true;
			}
			return false;
		}
	}

	return false;
}

// Hand the view to one of CS2's demo cameras. Our own free cam (camera paths, the editor, the
// follow camera) lets go first, so the camera CS2 switches to is the one on screen.
void MovieMode::ApplyMode(Mode m) {
	CameraBridge_SetFreeCamEnabled(false);
	m_roll = 0.f;
	if (g_pEngineToClient)
		g_pEngineToClient->ExecuteClientCmd(0, SpecModeCommand(m), true);
}

namespace {
	std::atomic<float> g_nativeRoll{ 0.f }; // render thread reads it (MovieMode_NativeCameraRoll)
	std::atomic<float> g_nativeFov{ 0.f };  // Ctrl+wheel FOV in CS2's cameras; 0 = off (MovieMode_NativeCameraFov)

	// A float convar's value, 0 when it cannot be read.
	double ReadFloatCvarHandle(SOURCESDK::CS2::ConVarHandle h) {
		if (!SOURCESDK::CS2::g_pCVar || !h.IsValid()) return 0.0;
		const SOURCESDK::CS2::Cvar_s* cv = SOURCESDK::CS2::g_pCVar->GetCvar(h.Get());
		if (!cv) return 0.0;
		if (cv->m_eVarType == SOURCESDK::CS2::EConVarType_Float32) return cv->m_Value.m_flValue;
		if (cv->m_eVarType == SOURCESDK::CS2::EConVarType_Float64) return cv->m_Value.m_dbValue;
		return 0.0;
	}
	double ReadFloatCvar(const char* name) {
		if (!SOURCESDK::CS2::g_pCVar) return 0.0;
		return ReadFloatCvarHandle(SOURCESDK::CS2::g_pCVar->FindConVar(name, false));
	}
	// CS2's demo free cam flies at `sv_noclipspeed` units/s (sv_specspeed has no effect on it,
	// measured 2026-10-15). Shown and stepped as a multiple of the 1200 default, like our free cam.
	constexpr double kNoclipSpeedDefault = 1200.0;
	double ReadNativeFreeCamSpeed() {
		static SOURCESDK::CS2::ICvar* s_cvar = nullptr;
		static SOURCESDK::CS2::ConVarHandle s_noclipHandle{};
		if (SOURCESDK::CS2::g_pCVar != s_cvar || !s_noclipHandle.IsValid()) {
			s_cvar = SOURCESDK::CS2::g_pCVar;
			s_noclipHandle = s_cvar ? s_cvar->FindConVar("sv_noclipspeed", false) : SOURCESDK::CS2::ConVarHandle{};
		}
		return ReadFloatCvarHandle(s_noclipHandle) / kNoclipSpeedDefault;
	}

	// mvm_debug: how fast CS2's free cam actually moves (units/s, measured from the rendered camera)
	// next to the convars that might drive it. Twice a second.
	void LogNativeFreeCamSpeed() {
		using Clock = std::chrono::steady_clock;
		static Clock::time_point s_t;
		static double s_o[3] = {};
		static bool s_have = false;
		const Clock::time_point now = Clock::now();
		if (s_have && now - s_t < std::chrono::milliseconds(500)) return;
		double o[3], a[3], fov = 0;
		CameraBridge_GetCurrentCamera(o, a, fov);
		if (s_have) {
			const double secs = std::chrono::duration<double>(now - s_t).count();
			const double dx = o[0] - s_o[0], dy = o[1] - s_o[1], dz = o[2] - s_o[2];
			const double ups = secs > 0 ? std::sqrt(dx * dx + dy * dy + dz * dz) / secs : 0;
			if (ups > 1.0)
				MvmDebugLog_Linef("movie.freecam.speed", "moved %.0f u/s  sv_specspeed=%g sv_noclipspeed=%g sv_specaccelerate=%g sv_maxspeed=%g",
					ups, ReadFloatCvar("sv_specspeed"), ReadFloatCvar("sv_noclipspeed"),
					ReadFloatCvar("sv_specaccelerate"), ReadFloatCvar("sv_maxspeed"));
		}
		s_t = now; s_o[0] = o[0]; s_o[1] = o[1]; s_o[2] = o[2]; s_have = true;
	}
}

float MovieMode_NativeCameraRoll() { return g_nativeRoll.load(std::memory_order_relaxed); }

bool MovieMode_NativeCameraFov(float& outFov) {
	const float fov = g_nativeFov.load(std::memory_order_relaxed);
	if (fov <= 0.f) return false;
	outFov = fov;
	return true;
}

double MovieMode::NativeFreeCamSpeed() const { return ReadNativeFreeCamSpeed(); }

// Shift+wheel speed, Ctrl+wheel FOV and held X / Z roll for CS2's own cameras (main thread). Our
// free cam keeps its own handling (MirvInput); this only runs while it is off.
//   * speed: CS2's free-cam speed, `sv_noclipspeed`, stepped on the same ladder as our free cam;
//   * FOV:   a zoom for the camera it was set in, 1 degree a notch, applied in the view hook
//            (MovieMode_NativeCameraFov). Leaving that camera hands the FOV back -- to the game,
//            or to a deliberate `mirv_fov` from Config or the console;
//   * roll:  added on top of CS2's free cam in the view hook (MovieMode_NativeCameraRoll); CS2's
//            camera has no roll of its own. Cleared whenever the camera changes.
void MovieMode::ApplyNativeCameraControls(Mode current, int speedSteps, int fovSteps, int roll) {
	using Clock = std::chrono::steady_clock;
	static Clock::time_point s_last = Clock::now();
	const Clock::time_point now = Clock::now();
	const double dt = (std::min)(0.1, std::chrono::duration<double>(now - s_last).count());
	s_last = now;

	// THE WHEEL FOV BELONGS TO ONE CAMERA. It used to be written into `mirv_fov` -- the global,
	// saved shot override -- so a zoom in the chase cam followed you into first person, and into
	// the next session through the settings file, with nothing to turn it off but Config's reset.
	// Now it ends the moment its camera does: the wheel, CS2's camera button, a player step, or our
	// free cam taking the view. The roll below follows the same rule.
	const bool native = IsDemoActive() && !CameraBridge_GetFreeCamEnabled();
	const int watched = m_wheelFovOn && native && current != Mode::FreeCam ? AfxGetSpectatedPawnIndexHeld() : -1;
	const bool stepped = watched >= 0 && m_wheelFovPawn >= 0 && watched != m_wheelFovPawn;
	if (m_wheelFovOn && (!native || current != m_wheelFovMode || stepped)) {
		m_wheelFovOn = false;
		g_nativeFov.store(0.f, std::memory_order_relaxed);
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("movie.fov", "wheel fov released: %s (camera %s, native %d)",
				!native ? "our camera took the view" : stepped ? "another player" : "camera changed",
				SpecModeCommand(current), native ? 1 : 0);
	}
	if (!native) {
		g_nativeRoll.store(0.f, std::memory_order_relaxed);
		return;
	}
	if (current == Mode::FreeCam && MvmDebugLog_Active())
		LogNativeFreeCamSpeed();

	if (speedSteps != 0 && current == Mode::FreeCam) {
		double speed = ReadNativeFreeCamSpeed();
		if (speed <= 0.0) speed = 1.0;
		const int dir = speedSteps > 0 ? +1 : -1;
		for (int i = 0; i < std::abs(speedSteps); ++i) speed = NextFreeCamSpeed(speed, dir);
		char cmd[64];
		snprintf(cmd, sizeof(cmd), "sv_noclipspeed %g", speed * kNoclipSpeedDefault);
		if (g_pEngineToClient) g_pEngineToClient->ExecuteClientCmd(0, cmd, true);
		CameraBridge_NoteFreeCamAdjust(1, dir);
	}

	// A scope's zoom is the game's: a step from it would be kept as the zoom for after the scope.
	if (fovSteps != 0 && !CameraBridge_GameIsZoomed()) {
		// From what is on screen: this zoom, else the shot override, else the game's own FOV.
		const float base = m_wheelFovOn ? m_wheelFov
			: (MirvFov_Enabled() ? MirvFov_Value() : CameraBridge_GetGameCameraFov());
		float fov = base - (float)(fovSteps * kFreeCamFovStepDeg); // up = zoom in
		fov = (std::max)(1.f, (std::min)(170.f, std::round(fov)));
		m_wheelFov = fov;
		m_wheelFovOn = true;
		m_wheelFovMode = current;
		m_wheelFovPawn = current != Mode::FreeCam ? AfxGetSpectatedPawnIndexHeld() : -1;
		g_nativeFov.store(fov, std::memory_order_relaxed);
		CameraBridge_NoteFreeCamAdjust(2, fovSteps > 0 ? +1 : -1);
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("movie.fov", "wheel %+d -> %.0f in %s (base %.1f, mirv_fov %d)",
				fovSteps, fov, SpecModeCommand(current), base, MirvFov_Enabled() ? 1 : 0);
	}

	constexpr float kRollDegPerSec = 90.f;
	if (current == Mode::FreeCam) {
		m_roll += (float)(roll * kRollDegPerSec * dt);
		if (m_roll > 180.f) m_roll -= 360.f;
		if (m_roll < -180.f) m_roll += 360.f;
	} else {
		m_roll = 0.f;
	}
	g_nativeRoll.store(m_roll, std::memory_order_relaxed);
}

bool MovieMode::OwnsWheel() {
	return IsDemoActive();
}

void MovieMode::FlushActions() {
	const bool demoActive = IsDemoActive();
	const int roll = (m_rollRight.load(std::memory_order_relaxed) ? 1 : 0)
		- (m_rollLeft.load(std::memory_order_relaxed) ? 1 : 0);

	// Lock-free idle fast path at main menu / live game when nothing is queued.
	if (!demoActive && roll == 0 && !m_hasPendingWork.load(std::memory_order_acquire)) {
		if (m_wheelFovOn || m_roll != 0.f)
			ApplyNativeCameraControls(m_mainMode, 0, 0, 0);
		if (!m_xrayDefaultPath.empty())
			ApplyXrayDefault();
		return;
	}

	std::vector<std::string> cmds;
	bool modeDirty = false;
	Mode pending = Mode::Default;
	int cycle = 0, speedSteps = 0, fovSteps = 0, skipSteps = 0;
	if (m_hasPendingWork.exchange(false, std::memory_order_acq_rel)) {
		std::lock_guard<std::mutex> lk(m_mutex);
		cmds.swap(m_cmdQueue);
		modeDirty = m_modeDirty;
		pending = m_pendingMode;
		cycle = m_pendingCycle;
		speedSteps = m_pendingSpeed;
		fovSteps = m_pendingFov;
		skipSteps = m_pendingSkipSteps;
		m_pendingCycle = 0;
		m_pendingSpeed = 0;
		m_pendingFov = 0;
		m_pendingSkipSteps = 0;
		m_modeDirty = false;
	}

	// The camera CS2 is showing right now, read every frame: CS2's own camera button and its player
	// stepping (which leaves free cam for first person) change it without us. POV demos report it
	// through the local observer; GOTV demos report observer mode 0, so there the demo bar's own
	// camera label is the source (NativeDemoBar.h reads it). A mode we just asked for takes a few
	// frames to land, so for a short while after a switch it stands in for the stale read.
	static int s_holdFrames = 0;
	const uint8_t obs = demoActive ? AfxGetLocalObserverState(nullptr) : 0;
	const int label = demoActive ? NativeDemoBar_CameraMode() : -1;
	Mode current = m_mainMode;
	if (obs != 0 || label >= 0) {
		const Mode live = obs != 0 ? ModeFromObserver(obs) : (Mode)label;
		if (s_holdFrames > 0 && live != current) --s_holdFrames;
		else { s_holdFrames = 0; current = live; }
	}

	if (modeDirty) {
		ApplyMode(pending);
		current = pending;
		s_holdFrames = 30;
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("movie.mode", "apply %s (observer %d, label %d)", SpecModeCommand(pending), (int)obs, label);
	} else if (cycle != 0) {
		// Exactly what CS2's own camera button does (`spec_mode` with no argument steps CS2's real
		// camera), so the step is right even when we could not read the mode. Back is two steps
		// forward round the three cameras.
		constexpr int kModeCount = (int)Mode::FreeCam + 1;
		const int forward = ((cycle % kModeCount) + kModeCount) % kModeCount;
		CameraBridge_SetFreeCamEnabled(false);
		if (g_pEngineToClient)
			for (int i = 0; i < forward; ++i)
				g_pEngineToClient->ExecuteClientCmd(0, "spec_mode", true);
		current = (Mode)(((int)current + forward) % kModeCount);
		s_holdFrames = 30;
		m_roll = 0.f;
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("movie.mode", "wheel %+d -> spec_mode x%d, expect %s (observer %d, label %d)",
				cycle, forward, SpecModeCommand(current), (int)obs, label);
	}
	if (current != m_mainMode) {
		m_mainMode = current;
		std::lock_guard<std::mutex> lk(m_mutex);
		if (!m_modeDirty && m_pendingCycle == 0) m_mode = current;
	}

	if (demoActive || m_wheelFovOn || m_roll != 0.f || speedSteps != 0 || fovSteps != 0 || roll != 0)
		ApplyNativeCameraControls(current, speedSteps, fovSteps, roll);

	if (demoActive || !m_xrayDefaultPath.empty())
		ApplyXrayDefault();

	if (skipSteps != 0 && g_pEngineToClient) {
		int tick = 0;
		if (g_MirvTime.GetCurrentDemoTick(tick)) {
			const float ipt = g_MirvTime.interval_per_tick_get();
			const int ticksPerSec = (ipt > 0.0f) ? (int)(1.0f / ipt + 0.5f) : 64;
			const int delta = kSkipSeconds * ticksPerSec;
			const auto now = std::chrono::steady_clock::now();
			const bool chain = m_skipBaseTick >= 0 && (now - m_lastSkipSent) < std::chrono::milliseconds(600);
			int target = (chain ? m_skipBaseTick : tick) + skipSteps * delta;
			if (target < 0) target = 0;
			m_skipBaseTick = target;
			m_lastSkipSent = now;
			char cmd[64];
			snprintf(cmd, sizeof(cmd), "demo_gototick %d", target);
			g_pEngineToClient->ExecuteClientCmd(0, cmd, true);
		}
	}

	if (g_pEngineToClient)
		for (const std::string& c : cmds)
			g_pEngineToClient->ExecuteClientCmd(0, c.c_str(), true);
}

// X-ray OFF is the default for every demo (main thread, once per demo session).
//
// CS2 ships spec_show_xray at 1, so a freshly loaded demo paints team-coloured through-wall
// silhouettes over the whole shot -- noise for filming, and the first thing that had to be turned
// off by hand every single time. Forcing it off once per demo makes OFF the default without taking
// the toggle away: X here, and the Camera Editor's X-Ray setting, still turn it back on and are
// never fought again for the rest of that demo.
//
// Keyed on the resolved demo PATH, not on "is a demo active": IsPlayingDemo() blips false for a
// few frames during every demo_gototick seek (see DemoEndHold.cpp), so an active/inactive edge
// would re-force X-ray off mid-scrub and stomp a deliberate X press. For the same reason an empty
// path only counts as a real close after kXrayDemoGoneFrames consecutive frames -- long enough to
// outlast a seek blip, short enough that re-opening the SAME demo re-applies the default.
void MovieMode::ApplyXrayDefault() {
	constexpr int kXrayDemoGoneFrames = 120;

	std::wstring demoPath = ResolvePlayingDemoPath(); // cached per demo object; cheap per frame

	if (demoPath.empty()) {
		// No demo (or a transient seek blip). Only re-arm once it has been gone a while.
		if (m_xrayDemoGoneFrames < kXrayDemoGoneFrames && ++m_xrayDemoGoneFrames >= kXrayDemoGoneFrames)
			m_xrayDefaultPath.clear();
		return;
	}

	m_xrayDemoGoneFrames = 0;
	if (demoPath == m_xrayDefaultPath)
		return; // already defaulted for this demo -- the user's own toggle owns it from here

	m_xrayDefaultPath = demoPath;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		m_xray = false; // keep the X toggle and the HUD readout in sync with what we just wrote
	}
	if (g_pEngineToClient)
		g_pEngineToClient->ExecuteClientCmd(0, "spec_show_xray 0", true);

	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("movie.xray", "demo default -> off");
}

MovieMode::Mode MovieMode::GetMode() { std::lock_guard<std::mutex> lk(m_mutex); return m_mode; }
bool MovieMode::GetXray() { std::lock_guard<std::mutex> lk(m_mutex); return m_xray; }
void MovieMode::SetXray(bool on) {
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		m_xray = on;
	}
	EnqueueCmd(on ? "spec_show_xray 1" : "spec_show_xray 0");
}
void MovieMode::SetMode(Mode mode) {
	Mode prev;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		prev = m_mode;
		m_mode = mode;
		m_pendingMode = mode;
		m_pendingCycle = 0;
		m_modeDirty = true;
		m_hasPendingWork.store(true, std::memory_order_release);
	}
	// Logged OUTSIDE the lock (the log takes its own mutex and flushes per line).
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("movie.mode", "set %d -> %d", (int)prev, (int)mode);
}

// The same names CS2's demo bar shows for its camera button.
const char* MovieMode::ModeName() {
	switch (GetMode()) {
	case Mode::FreeCam: return "Free cam";
	case Mode::ThirdPerson: return "Chase cam";
	default: return "First person";
	}
}

} // namespace Filmmaker
