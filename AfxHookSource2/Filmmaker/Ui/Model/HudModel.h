#pragma once

// What the HUDs (UiHud.h) read: the camera marker, the movie director HUD and its speed / FOV toast,
// the true-aim crosshair, the FX debug squares, the Takes line and the viewport debug readout. Filled
// by Host/ModelHud.cpp in the game and by UiMockupNative/standins/HudStandin.cpp in the mockup.
//
// Engine-free.

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct HudModel {
	// The camera marker's settings card and prompt banner (was Panorama/MarkerHudJs.h).
	struct Marker {
		enum class Mode : uint8_t { Editing = 0, Reposition = 1, PreviewArmed = 2, PreviewPlaying = 3 };
		enum class Speed : uint8_t { Manual = 0, Constant = 1, PerSegment = 2 };
		Mode mode = Mode::Editing;
		bool menuOpen = false;        // F on a key opened its card (CameraPath::MenuOpen)
		int count = 0;                // camera keys on the path
		int selected = -1;            // 0-based, -1 none
		bool isLast = false;          // the selected key ends the path
		Speed speed = Speed::Manual;
		bool smooth = false;          // the path curve: Smooth (true) or Linear
		bool freeze = false;          // timing: Freeze (true) or Live
		float speedMul = 1.0f;        // the selected key's outgoing segment speed
		float constSpeed = 1.0f;
		bool autoSnap = false;
		std::string notice;           // a transient message from the path ("Need at least 2 ..."), English
	} marker;

	// The MOVIE DIRECTOR and CONTROLS cards (was Panorama/MovieHudJs.h). The camera itself is
	// Model::shell's camera readout.
	struct Movie {
		bool shown = false;           // F8's choice, and nothing covers the game (the editor, a path preview)
		enum class Mode : uint8_t { FirstPerson = 0, Chase = 1, FreeCam = 2 };
		Mode mode = Mode::FirstPerson;
		bool ownFreeCam = false;      // our free cam drives the view (the mode reads in the accent)
		bool playing = false;         // a demo is loaded
		bool paused = false;
		float speed = 1.0f;           // fly speed of whichever free cam is up
		bool haveTick = false;
		int tick = 0;
		bool haveTime = false;
		float time = 0.0f;            // demo seconds

		// The mesh-group readout, only while mvm_debug runs.
		bool meshDebug = false;
		struct Mesh {
			bool ok = false;
			std::string weapon;       // "ak47"
			std::string reason;       // why not ok: "dead", "no-weapon", ...
			uint64_t world = 0;       // mesh-group masks: bit 0 body_hd, 1 body_legacy, 2 body_hidden
			uint64_t vm = 0;
			bool vmFound = false;
		} mesh;

		// The keys the CONTROLS card names, as the user bound them (Input/Keybinds.h).
		std::string keyHide = "F8", keyBack = "\xE2\x86\x90", keyForward = "\xE2\x86\x92", keyXray = "X";
		std::string keyPlace = "K", keyPlay = "J", keyDelete = "L", keyEdit = "F", keyEase = "F9";
		int easeKey = 0;              // keyEase as an ImGuiKey, 0 = F9
		std::vector<int> directorKeys; // every key a director action is on, as ImGuiKeys
	} movie;

	// The quiet pill that answers a wheel step on the free cam's speed or the field of view.
	struct Toast {
		int seq = 0;                  // bumps on every step (CameraBridge_LastFreeCamAdjust)
		int kind = 0;                 // 1 speed, 2 field of view
		int dir = 0;                  // +1 wheel up, -1 down
		float speed = 1.0f;           // the fly speed after the step; the FOV is Model::shell.camFov
	} toast;

	// The true-aim crosshair (was Panorama/AimCrosshairHudJs.h).
	struct Crosshair {
		bool active = false;          // switched on, and Smooth View moves the camera off the recorded aim
		bool valid = false;           // the aim was projected this frame
		bool front = false;           // the aim point is in front of the camera
		float sx = 0.5f, sy = 0.5f;   // where it lands, as fractions of the game picture; sy 1 is the top
		float size = 7.0f, gap = 4.0f, thick = 2.0f; // 1080p px
		bool dot = true;
		bool centre = false;          // also mark the screen centre
		bool debugBg = false;         // tint the whole picture (is the overlay reaching the screen?)
		uint8_t r = 0, g = 255, b = 120, a = 255; // the user's colour
		bool gameHudHidden = false;   // the game HUD is off (the crosshair is part of it)
	} crosshair;

	// The FX debug squares (was Panorama/FxDebugHudJs.h).
	struct Fx {
		bool enabled = false;         // `mirv_filmmaker fx debughud on`
		bool lit[4] = {};             // muzzle, tracer, on-smoke, mod-smoke
	} fx;

	// The line at the top while a take records or plays (Takes::GetHudStatus). Offline matches only.
	struct Takes {
		enum class Kind : uint8_t { None = 0, Recording, Playing, DemoRecording, AddingBots, GettingReady, Dead, DeadPlays };
		Kind kind = Kind::None;
		std::string a, b;             // clocks: elapsed and length ("0:12", "1:30"); b empty: runs until stopped
		std::string recordKey = "F6", playKey = "F7";
		int elapsedSec = -1;          // seconds elapsed (-1 when none), for progress bar & change-gated formatting
		int lengthSec = -1;           // total length in seconds (-1 runs until stopped)
	} takes;

	// The line that says which key opens the menu, in a private match while it is closed.
	struct MatchHint {
		bool shown = false;
		std::string key = "Insert";
	} matchHint;

	// The viewport debug readout (`mirv_filmmaker editor debug`, was Panorama/CameraEditorDebugJs.h):
	// the game picture the shell lays out against the rect the render layer actually blitted.
	struct Viewport {
		bool on = false;
		bool requested = false;       // the host asked for a scaled game picture last frame
		float rx0 = 0, ry0 = 0, rx1 = 1, ry1 = 1; // that request, as window fractions
		bool blitRan = false;         // the scale blit ran
		int bbW = 0, bbH = 0;         // the render target
		float vx = 0, vy = 0, vw = 0, vh = 0; // the blit's rect, render-target px
	} viewport;
};

} // namespace Ui
} // namespace Filmmaker
