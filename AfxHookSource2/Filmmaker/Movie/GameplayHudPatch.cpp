#include "GameplayHudPatch.h"
#include "GameplayHudPatchJs.h"

#include "BonePicker.h"     // the picker clears the gameplay HUD while open
#include "CameraPath.h"     // PreviewHudHidden: a path preview with the HUD masked
#include "GameHudView.h"    // the Game UI view
#include "HudBlackout.h"    // F8, and CS2's own force-draw switches
#include "KillFeed.h"       // the death notices' shown names and filter
#include "NativeDemoBar.h"  // the debounced demo flag

#include "../Panorama/PanoramaBridge.h"
#include "../Render/RenderCommand.h"       // Render_KeepsKillFeed
#include "../Render/RenderSessionDriver.h" // WantsChromeHidden (capture chrome gate)
#include "../Render/WorkspacePreview.h"    // the preview rect the world blit uses
#include "../Ui/Host/NativeUiHost.h"       // NativeUi_Up

#include "../../DeathMsg.h"                // AfxHookSource2_GetPanoramaHudPanel
#include "../../RenderSystemDX11Hooks.h"   // AfxStreams_IsRcording (the CSS and D3D scale paths must match)

#include <sstream>
#include <string>

namespace Filmmaker {

namespace {

PanoramaBridge g_bridge;
void* g_hud = nullptr;      // the HUD panel the script last ran in
bool g_defined = false;     // $.MvmHudPatch may exist in g_hud's context
bool g_applied = false;     // apply() ran since the last restore()
short g_symState = -1;
std::string g_lastState;

const char kRestoreAndForget[] = "if($.MvmHudPatch){$.MvmHudPatch.restore();$.MvmHudPatch=null;}";

std::string BuildState() {
	std::ostringstream o;
	o << "{\"nativeUi\":" << (NativeUi_Up() ? "true" : "false");
	o << ",\"blackout\":" << (HudBlackout_Active() ? "true" : "false");
	o << ",\"hudView\":\"" << GameHudView_Name() << "\"";
	o << ",\"bonePicker\":" << (BonePicker_IsOpen() ? "true" : "false");
	// CS2's own "draw with the HUD off" switches: the hidden views keep the kill feed or the radar
	// while its switch is 1. A No HUD render with the Kill feed switch on keeps the feed the same way.
	{
		const int force = HudBlackout_ForceDrawSetting("cl_drawhud_force_deathnotices");
		o << ",\"forceDeathNotices\":" << ((force != -1 && Render_KeepsKillFeed()) ? 1 : force);
	}
	o << ",\"forceRadar\":" << HudBlackout_ForceDrawSetting("cl_drawhud_force_radar");
	KillFeed_AppendStateJson(o);
	{
		// While recording the D3D world blit is skipped, so the HUD half must not scale either.
		float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		const bool hudScale = !AfxStreams_IsRcording() && WorkspacePreviewRef().Active(x0, y0, x1, y1);
		o << ",\"hudScale\":" << (hudScale ? "true" : "false");
		o << ",\"previewRect\":[" << x0 << "," << y0 << "," << x1 << "," << y1 << "]";
	}
	const bool captureHud = RenderSessionDriver_WantsChromeHidden();
	o << ",\"captureHud\":" << (captureHud ? "true" : "false");
	o << ",\"previewHudHidden\":" << ((CameraPathRef().PreviewHudHidden() || captureHud) ? "true" : "false");
	o << "}";
	return o.str();
}

} // namespace

void GameplayHudPatch_MainThreadFrame() {
	g_bridge.Init();

	void* live = (void*)AfxHookSource2_GetPanoramaHudPanel();
	void* hud = NativeDemoBar_DemoLoaded() ? live : nullptr;
	if (!hud) {
		// The demo closed: hand CS2's panels back while the HUD that holds them still exists.
		if (g_defined && g_hud && g_hud == live && g_bridge.ContextPanel() && g_bridge.CanRunScript())
			g_bridge.RunScript(kRestoreAndForget);
		g_bridge.SetContextPanel(nullptr);
		g_hud = nullptr;
		g_defined = false;
		g_applied = false;
		g_lastState.clear();
		return;
	}
	if (hud != g_hud) {
		// A recreated HUD: the old panels went with it. Drop any definition left in this context by an
		// earlier session, so the script starts over against the new panels.
		g_hud = hud;
		g_bridge.SetContextPanel(hud);
		if (g_defined && g_bridge.CanRunScript()) g_bridge.RunScript(kRestoreAndForget);
		g_defined = false;
		g_applied = false;
		g_lastState.clear();
	}
	if (!g_bridge.CanRunScript() || !g_bridge.ContextPanel()) return;

	if (!g_defined) {
		if (!g_bridge.RunScript(kGameplayHudPatchJs)) return;
		g_defined = true;
		g_lastState.clear();
	}
	if (g_symState < 0) g_symState = g_bridge.MakeSymbol("mvmhudpatch_state");

	const std::string state = BuildState();
	if (state != g_lastState) {
		g_bridge.SetAttributeString(hud, g_symState, state.c_str());
		g_lastState = state;
	}
	g_bridge.RunScriptCached("$.MvmHudPatch && $.MvmHudPatch.apply();", "mvm/hudpatch.apply");
	g_applied = true;
}

} // namespace Filmmaker
