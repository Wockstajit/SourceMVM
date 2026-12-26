#pragma once

// MovieMode: the in-demo "camera director". It switches between CS2's own three demo cameras
// (first person, chase, free cam -- spec_mode 2 / 3 / 4) and owns the X-ray toggle, translating
// captured input (mouse wheel, LMB/RMB, X) into actions.
//
// CS2 itself handles looking around in its chase and free cameras: hold a mouse button and drag,
// let go and the cursor is yours again. So the director never captures the mouse for a camera
// and has no cursor toggle of its own; the wheel just steps CS2's camera, the same way CS2's own
// camera button on the demo bar does (`spec_mode`).
//
// Threading: input taps (On*) run on the WndProc/input thread and only ENQUEUE
// work (mode changes + console commands) under a mutex. FlushActions() runs on
// the main/UI thread (from Filmmaker::RunMainThreadFrame) and is the only place
// that touches the engine (ExecuteClientCmd, the observer mode).
//
// X-ray starts OFF in every demo: FlushActions forces spec_show_xray 0 once per demo session
// (ApplyXrayDefault), because CS2's own default of 1 paints through-wall silhouettes over every
// shot. X and the Camera Editor's X-Ray setting still turn it back on for that demo.

#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>
#include <string>

namespace Filmmaker {

class MovieMode {
public:
	// CS2's demo cameras: in-eye, chase, roaming.
	enum class Mode { Default = 0, ThirdPerson = 1, FreeCam = 2 };

	// --- input taps (WndProc / input thread). Return true if consumed. ---
	bool OnKey(int vkey, bool down);
	bool OnMouseButton(int button, bool down, int x = -1, int y = -1); // 0 = left, 1 = right; client px
	// A button came up (0 = left, 1 = right), from WM_xBUTTONUP or from raw input: while the game
	// holds the mouse no legacy release arrives. Ends a right-click look (the editor gets the mouse
	// back) and a hold-to-look on our free cam outside the workspaces. Safe to call twice.
	void OnButtonUp(int button);
	// The window lost the keyboard: no release arrives for a key held right now, so none counts as
	// held. A Ctrl kept that way turned every later wheel notch into a field of view step.
	void OnFocusLost();
	bool OnMouseWheel(int delta, bool shiftDown, bool ctrlDown, int x = -1, int y = -1);
	// Left button down at client (x, y) inside a workspace. A click on a panel in GAME mode switches
	// to UI mode and returns true: the caller hands this press (and its release) straight to the
	// game window, skipping the camera's click handling. A click in the preview in UI mode switches
	// to GAME mode and returns false, so the click carries on to the camera.
	bool OnUiClick(int button, int x, int y);

	// --- main thread ---
	void FlushActions();
	// The director takes every wheel notch in a demo (camera cycle, speed, FOV, panel scroll), so
	// the raw-input wheel is kept from CS2's own binds while this is true. The live Insert panel and
	// a foreign UI (pause menu, overlay) keep theirs.
	bool OwnsWheel();
	// Once per frame, after the workspaces committed their preview: the preview rect as window
	// fractions (WorkspacePreview), for OnUiClick and the wheel.
	void SetUiClickRegions(bool previewValid, float px0, float py0, float px1, float py1);

	// --- state for the HUD (thread-safe reads) ---
	// The camera CS2 is actually showing, read back every frame, so CS2's own camera button and
	// player stepping keep it right.
	Mode GetMode();
	bool GetXray();
	// The editor's X-ray chip: writes spec_show_xray and keeps the X key's state in step with it.
	void SetXray(bool on);
	const char* ModeName();
	// CS2's free-cam fly speed as a multiple of its default (`sv_noclipspeed` / 1200), 0 when it
	// cannot be read. Main thread.
	double NativeFreeCamSpeed() const;

	// Switch CS2 to that camera (and release our free cam / any path pose). Main-thread callers
	// and UI surfaces (Render camera source, Props placement, restoring after a render).
	void SetMode(Mode mode);

	// Demo skip by the shared step (5 s): direction < 0 back, > 0 forward. Any thread.
	// Used by the arrow keys and the native bar's -/+ buttons (`mirv_filmmaker skip`).
	void SkipSeconds(int direction);

private:
	void ApplyMode(Mode m);       // main thread only
	void ApplyXrayDefault();      // main thread only: forces X-ray off once per demo
	// main thread only: Shift/Ctrl+wheel and held X / Z for CS2's own cameras
	void ApplyNativeCameraControls(Mode current, int speedSteps, int fovSteps, int roll);
	void EnqueueCmd(const std::string& c);  // any thread (locks)
	bool PreviewContains(int x, int y);      // any thread (locks): (x, y) client px is in the preview

	std::mutex m_mutex;
	Mode m_mode = Mode::Default;
	bool m_xray = false;
	bool m_controlDown = false; // input-thread modifier state for Ctrl+Z curve undo
	bool m_shiftDown = false;   // input-thread modifier state for Ctrl+Shift+Z curve redo
	bool m_spaceDown = false;   // input-thread Space state; swallows OS auto-repeat so transport toggles once per press
	bool m_leftDown = false;    // input-thread Left arrow state for auto-repeat throttling
	bool m_rightDown = false;   // input-thread Right arrow state for auto-repeat throttling
	std::chrono::steady_clock::time_point m_lastArrowSkip{};
	bool m_modeDirty = false;
	Mode m_pendingMode = Mode::Default;
	int m_pendingCycle = 0;     // wheel notches not applied yet: + next camera, - previous
	int m_pendingSpeed = 0;     // Shift+wheel notches for CS2's free-cam speed, not applied yet
	int m_pendingFov = 0;       // Ctrl+wheel notches for the FOV, not applied yet
	int m_pendingSkipSteps = 0; // coalesced Left/Right / bar skip steps (applied on main thread)
	std::atomic<bool> m_rollLeft{ false };    // Z held in CS2's free cam
	std::atomic<bool> m_rollRight{ false };   // X held in CS2's free cam
	std::atomic<bool> m_hasPendingWork{ false }; // lock-free fast-path for FlushActions()
	Mode m_mainMode = Mode::Default; // main thread only: mirror of m_mode
	int m_skipBaseTick = -1;    // main thread only: coalesced target tick for rapid skips
	std::chrono::steady_clock::time_point m_lastSkipSent{};
	float m_roll = 0.f;         // main thread only: roll added to CS2's free cam (degrees)
	// main thread only: the Ctrl+wheel zoom in one of CS2's cameras, and the camera it belongs to
	bool m_wheelFovOn = false;
	float m_wheelFov = 90.f;
	Mode m_wheelFovMode = Mode::Default;
	int m_wheelFovPawn = -1;    // the watched player it was set on, -1 in the free cam
	std::vector<std::string> m_cmdQueue;
	// The workspace preview (guarded by m_mutex; written by SetUiClickRegions).
	bool m_uiPreviewValid = false;
	float m_uiPreview[4] = {};
	std::atomic<bool> m_sceneEditorRmbLook{ false };
	// The button whose press took the mouse for our free cam outside every workspace, or -1. That free cam is steered only while the button is held, like
	// CS2's own hold-to-look: the release gives the mouse back (OnButtonUp). Before, the press
	// captured the mouse until Esc -- the free cam a right-hold look in Config left on took the
	// mouse on the first click after Config closed (mvm_debug 2026-10-17: "freecam click", then
	// the cursor stayed parked until CS2's pause menu).
	std::atomic<int> m_flyHoldButton{ -1 };

	// X-ray default-off bookkeeping (main thread only -- ApplyXrayDefault):
	std::wstring m_xrayDefaultPath;  // demo we have already forced spec_show_xray 0 for
	int m_xrayDemoGoneFrames = 0;    // consecutive demo-less frames; outlasts seek blips
};

// Singleton accessor (constructed on first use).
MovieMode& MovieModeRef();

// Roll (degrees) the view hook adds on top of CS2's own free cam; 0 in every other camera. Any
// thread.
float MovieMode_NativeCameraRoll();
// The Ctrl+wheel zoom for the CS2 camera that is showing, if one is set. Lasts only while that
// camera does (MovieMode::ApplyNativeCameraControls) and is never saved. Any thread.
bool MovieMode_NativeCameraFov(float& outFov);

} // namespace Filmmaker
