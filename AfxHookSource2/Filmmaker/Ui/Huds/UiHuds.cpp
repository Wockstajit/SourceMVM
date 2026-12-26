// The registry of HUDs, in drawing order (UiHud.h). Each HUD lives in its own file in this folder and
// exposes one factory (HudCommon.h); adding a HUD is one line here.

#include "HudCommon.h"

namespace Filmmaker {
namespace Ui {

const std::vector<Hud*>& Huds() {
	static const std::vector<Hud*> all = {
		CrosshairHud(),       // the true-aim crosshair, part of the game HUD
		MovieDirectorHud(),   // MOVIE DIRECTOR and CONTROLS cards
		FxDebugHud(),         // FX debug squares, under the director card
		TakesLineHud(),       // the Takes line, top centre
		PrivateMatchHintHud(), // "Press Insert for bot takes", top right of a private match
		BlackoutHintHud(),   // how to leave the blackout, for a few seconds after it starts
		CamToastHud(),       // the speed / FOV toast while the UI is up
		ViewportDebugHud(),   // `mirv_filmmaker editor debug`
		MarkerHud(),          // the camera marker's card (interactive) and prompt banner
	};
	return all;
}

} // namespace Ui
} // namespace Filmmaker
