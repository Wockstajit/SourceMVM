#pragma once

// What the shell itself shows from the engine: the view toggles in the bars, the camera readout,
// and whether the UI may draw at all. Filled by the host (Host/ModelShell.cpp).
//
// Engine-free.

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct ShellModel {
	// Where the UI runs. Demo: the full editor (Studio or Viewfinder). Live: an offline private match
	// (mvm_test): the test layout, Config's sections only, as floating cards over the full game. None:
	// only the HUDs draw. The host sets it (Host/NativeUiHost.cpp), after the fill.
	enum class Context : uint8_t { None = 0, Demo = 1, Live = 2 };
	Context context = Context::None;
	bool demoPlaying = false;     // context == Demo (the HUDs that only make sense in a demo ask this)
	bool liveCursor = false;      // Live: the UI holds the mouse (false: the mouse aims the player, G)
	std::string map;              // the loaded level ("de_dust2"), "" when none
	bool Live() const { return context == Context::Live; }
	bool worldCovered = false;    // the main menu or a loading screen is up: not even the HUDs draw
	bool capturing = false;       // a render is recording: the UI hides itself
	bool blackout = false;        // F8: every overlay is hidden
	bool blackoutHint = false;    // the first seconds of it: a note says how to leave
	bool trueView = false;        // the viewer shows the frame the render will record
	bool trueViewMismatch = false; // ... on a demo from another game version too (cl_demo_predict 2)
	bool trueViewDoa = false;     // ... with dead-or-alive actions (cl_trueview_show_doa_predictions)
	bool xray = false;            // walls see-through (path editing aid)
	bool freeCam = false;
	float freeCamSpeed = 1.0f;

	// CS2's own HUD over the game frame: all of it, the in-game view only, or none.
	enum class GameUi : uint8_t { ShowAll = 0, InGame = 1, Hidden = 2 };
	GameUi gameUi = GameUi::ShowAll;

	// The current camera, for the Viewfinder status card.
	float camX = 0, camY = 0, camZ = 0, camPitch = 0, camYaw = 0, camRoll = 0, camFov = 90.0f;

	// The config presets (`settings preset`): everything set in Config, saved under a name.
	std::vector<std::string> configPresets;
	std::string configPreset;     // the one last saved or loaded, "" for none

	std::string keyRecoilTest = "T"; // the key bound to a recoil test shot (recoil.test)

	std::string language = "english";
	std::string version;          // the tool's version, for the settings card
};

} // namespace Ui
} // namespace Filmmaker
