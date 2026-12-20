// Console command surface for the dedicated camera-editor workspace: "mirv_filmmaker
// editor ...". Bind it to a key, e.g. bind "F9" "mirv_filmmaker editor toggle".
//
// Split out of FilmmakerCommand.cpp per the Cosmetics_RunCommand file-per-feature pattern
// (the RunCommand entry point is declared in Filmmaker.h).
//
// The hud / debug / scale verbs write Movie/GameHudView.h.

#include "Filmmaker.h"
#include "Movie/GameHudView.h"
#include "Render/RenderCommand.h"
#include "Ui/Host/NativeUiHost.h" // the editor is CS2's native UI: customize, state

#include "../../Shared/AfxConsole.h"

#include <cstring>
#include <string>

namespace Filmmaker {

void CameraEditor_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* arg = (argc >= 3) ? args->ArgV(2) : "toggle";
	if (0 == _stricmp(arg, "customize")) {
		// The native UI's Camera > Customize player section.
		Filmmaker::NativeUi_OpenSection(Filmmaker::NativeUiWorkspace::Camera, "camera.customize");
		advancedfx::Message("mirv_filmmaker: native UI %s, section camera.customize.\n", Filmmaker::NativeUi_StateText().c_str());
	} else if (0 == _stricmp(arg, "render")) {
		Filmmaker::Render_SetModalOpen(true);
		Filmmaker::CameraEditor_Set(true);
	} else if (0 == _stricmp(arg, "scale")) {
		// TRUE scaled preview viewport (render-layer). Falls back to the crop when off.
		const char* a2 = (argc >= 4) ? args->ArgV(3) : "toggle";
		if (0 == _stricmp(a2, "on") || 0 == _stricmp(a2, "1")) Filmmaker::CameraEditor_SetScale(true);
		else if (0 == _stricmp(a2, "off") || 0 == _stricmp(a2, "0")) Filmmaker::CameraEditor_SetScale(false);
		else Filmmaker::CameraEditor_ToggleScale();
		advancedfx::Message("mirv_filmmaker: camera editor scaled preview %s (auto-off while recording).\n",
			Filmmaker::CameraEditor_ScaleActive() ? "ON" : "off");
	} else if (0 == _stricmp(arg, "hud")) {
		// Game-HUD visibility behind the editor: hide all / in-game (radar + HP/ammo, no
		// spectator observer panel) / show all (full spectator HUD).
		using HV = Filmmaker::GameHudView;
		const char* a2 = (argc >= 4) ? args->ArgV(3) : "cycle";
		if (0 == _stricmp(a2, "hidden") || 0 == _stricmp(a2, "hideall") || 0 == _stricmp(a2, "hide") || 0 == _stricmp(a2, "none"))
			Filmmaker::GameHudView_Set(HV::HideAll);
		else if (0 == _stricmp(a2, "game") || 0 == _stricmp(a2, "ingame") || 0 == _stricmp(a2, "in-game"))
			Filmmaker::GameHudView_Set(HV::InGame);
		else if (0 == _stricmp(a2, "full") || 0 == _stricmp(a2, "showall") || 0 == _stricmp(a2, "show") || 0 == _stricmp(a2, "all"))
			Filmmaker::GameHudView_Set(HV::ShowAll);
		else Filmmaker::GameHudView_Cycle();
		advancedfx::Message("mirv_filmmaker: editor game-HUD = %s.\n", Filmmaker::CameraEditor_HudViewName());
	} else if (0 == _stricmp(arg, "debug")) {
		// Viewport/HUD debug overlay: on-screen window/render-target/viewport readout so the
		// custom editor viewport can be compared 1:1 against the normal game viewport.
		const char* a2 = (argc >= 4) ? args->ArgV(3) : "toggle";
		if (0 == _stricmp(a2, "on") || 0 == _stricmp(a2, "1")) Filmmaker::GameHudView_SetDebugOverlay(true);
		else if (0 == _stricmp(a2, "off") || 0 == _stricmp(a2, "0")) Filmmaker::GameHudView_SetDebugOverlay(false);
		else Filmmaker::GameHudView_ToggleDebugOverlay();
		advancedfx::Message("mirv_filmmaker: editor debug overlay %s.\n",
			Filmmaker::GameHudView_DebugOverlay() ? "ON" : "off");
	} else {
		if (0 == _stricmp(arg, "on") || 0 == _stricmp(arg, "open") || 0 == _stricmp(arg, "1")) Filmmaker::CameraEditor_Set(true);
		else if (0 == _stricmp(arg, "off") || 0 == _stricmp(arg, "close") || 0 == _stricmp(arg, "0")) Filmmaker::CameraEditor_Set(false);
		else Filmmaker::CameraEditor_Toggle();
		// The editor is CS2's native UI now (Ui/Host/NativeUiHost.h).
		advancedfx::Message("mirv_filmmaker: native UI %s; camera editor %s (must be in a demo).\n",
			Filmmaker::NativeUi_StateText().c_str(), Filmmaker::CameraEditor_Active() ? "ON" : "off");
	}
}

} // namespace Filmmaker
