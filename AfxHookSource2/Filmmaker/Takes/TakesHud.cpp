#include "TakesHud.h"

#include "Takes.h"

#include "../Panorama/PanoramaBridge.h"
#include "../../DeathMsg.h" // AfxHookSource2_GetPanoramaHudPanel

#include <cstdio>

namespace Filmmaker::Takes {
namespace {

// Hides or restores CS2's HudAlerts (the MATCH START banner). No panel of its own.
const char *const kHideAlertsJs =
	"(function(){var a=$.GetContextPanel().FindChildTraverse('HudAlerts'); if(a) a.visible=%s;})();";

PanoramaBridge g_bridge;
void *g_hud = nullptr;
int g_hidden = -1; // what was last written for this HUD: 1 hidden, 0 restored, -1 nothing yet

} // namespace

void RunHudFrame() {
	const bool hide = GetHudStatus().kind != HudStatus::Kind::None;
	if (!hide && g_hidden != 1) return; // nothing to put back
	g_bridge.Init();
	unsigned char *hud = AfxHookSource2_GetPanoramaHudPanel();
	if (!hud) { g_hud = nullptr; g_hidden = -1; return; }
	if (hud != g_hud) { g_hud = hud; g_hidden = -1; }
	if ((hide ? 1 : 0) == g_hidden) return;
	g_bridge.SetContextPanel(hud);
	if (!g_bridge.CanRunScript() || !g_bridge.ContextPanel()) return;
	char script[192];
	snprintf(script, sizeof(script), kHideAlertsJs, hide ? "false" : "true");
	if (g_bridge.RunScript(script)) g_hidden = hide ? 1 : 0;
}

} // namespace Filmmaker::Takes
