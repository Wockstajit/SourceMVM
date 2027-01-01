#include "DemoBarButtons.h"
#include "../Localization/Localization.h"

#include "PanoramaFindPanel.h"

#include "DemoBarButtonsJs.h"
#include "DemoBarScrubJs.h"

#include "../../DeathMsg.h" // AfxHookSource2_GetPanoramaHudPanel + PanoramaUIPanel offsets
#include "../Movie/CameraBridge.h" // CameraBridge_GetUiCursor (raw drag input for the scrubber)
#include "../Movie/DemoTimescale.h" // one demo speed, shared by all three scrubbers

#include <string>

#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <cstring>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {


} // namespace

DemoBarButtons& DemoBarButtonsRef() {
	static DemoBarButtons s_instance;
	return s_instance;
}

bool DemoBarButtons::Inject() {
	if (!m_bridge.CanRunScript() || !m_bridge.ContextPanel())
		return false;
	if (!m_bridge.RunScript(kDemoBarButtonsJs))
		return false;
	// Live scrubbing on the native slider: independent of the speed row, so its result is not
	// part of "injected" (Movie/DemoScrub.h).
	m_bridge.RunScript(kDemoBarScrubJs);
	// Confirm our row actually got created. If the native panel structure
	// changed and the JS couldn't find #SpeedControls, this stays false and we
	// retry next frame (native dropdown remains usable in the meantime).
	return FindChildById(m_bridge.ContextPanel(), "MirvSpeedRow") != nullptr;
}

void DemoBarButtons::RestoreNative() {
	// Delete our button row and un-hide the native dropdown. Only run while the
	// context panel is valid (a demo is playing); the caller guarantees that.
	if (m_injected && m_bridge.ContextPanel()) {
		m_bridge.RunScriptCached(
			"(function(){var c=$.GetContextPanel();"
			"var r=c.FindChildTraverse('MirvSpeedRow'); if(r) r.DeleteAsync(0);"
			"var t=c.FindChildTraverse('TimeScale'); if(t) t.visible=true;"
			"var s=c.FindChildTraverse('SpeedSliderContainer'); if(s) s.visible=true;})();",
			"mvm/speedbar.restore");
	}
	m_injected = false;
	m_anchor = nullptr;
	m_hasPublished = false;
}

void DemoBarButtons::RunFrame() {
	m_bridge.Init(); // resolve engine + RunScript (idempotent)

	bool playingDemo = false;
	if (g_pEngineToClient) {
		if (auto pDemo = g_pEngineToClient->GetDemoFile())
			playingDemo = pDemo->IsPlayingDemo() || pDemo->IsDemoPaused();
	}
	if (!playingDemo) {
		// Demo gone -> the native bar is destroyed with the HUD; just drop state
		// (no script: the context panel may already be invalid).
		m_injected = false;
		m_anchor = nullptr;
		m_hudPanel = nullptr;
		return;
	}

	unsigned char* hud = AfxHookSource2_GetPanoramaHudPanel();
	if (!hud) {
		m_injected = false;
		m_anchor = nullptr;
		m_hudPanel = nullptr;
		return;
	}
	if (hud != m_hudPanel) { // HUD (re)created -> reinject against the new context
		m_hudPanel = hud;
		m_injected = false;
		m_anchor = nullptr;
	}
	// A language change rebuilds the script, which is what re-reads its text (Localization.h).
	{ static uint64_t uiEpoch = 0; if (Localization_TakeUiEpoch(uiEpoch)) { m_injected = false; } }
	m_bridge.SetContextPanel(hud);

	if (!m_enabled) { // toggled off while a demo plays -> restore native dropdown
		RestoreNative();
		return;
	}

	// Locate the native speed-controls container. Once injected, re-verify every 30 frames
	// instead of walking the full HUD panel tree every frame (and refresh mirvcursor at 2 Hz
	// so livejs hot-reloads pick up the live timescale even when the mouse is stationary).
	if (!m_injected || (++m_anchorCheckFrames % 30) == 0) {
		void* anchor = FindChildById(hud, "SpeedControls");
		if (!anchor) {
			m_injected = false;
			m_anchor = nullptr;
			m_hasPublished = false;
			return;
		}
		if (anchor != m_anchor) { // demo bar (re)built -> (re)inject
			m_anchor = anchor;
			m_injected = false;
		}
		m_hasPublished = false;
	}

	if (!m_injected) {
		m_injected = Inject();
		m_hasPublished = false;
		if (m_injected && m_symCursor < 0)
			m_symCursor = m_bridge.MakeSymbol("mirvcursor");
	}
	if (m_injected)
		PublishCursor(hud);
}

// Hand the injected script the raw OS cursor, once per frame.
//
// WHY NOT A SLIDER. The scrubber used a native Panorama Slider as its drag mechanism. That made
// the control feel delayed and intermittently "glitchy" on fast drags for two compounding
// reasons: CS2's slider eases its own thumb, so `sl.value` already trails the pointer, and the
// value only arrives on SliderValueChanged, whose cadence is not the frame rate -- so a quick
// flick delivered a few coarse jumps instead of a smooth sweep. Reading the cursor directly makes
// the drag exact and frame-locked.
//
// Coordinates are CLIENT device pixels (CameraBridge_GetUiCursor runs ScreenToClient), which is
// the same space Panorama's GetPositionWithinWindow() reports in -- so the script compares them
// without any uiscale conversion.
void DemoBarButtons::PublishCursor(void* hud) {
	if (m_symCursor < 0)
		return;
	int x = 0, y = 0; bool lmb = false, rmb = false, shift = false; unsigned seq = 0;
	CameraBridge_GetUiCursor(x, y, lmb, rmb, shift, seq);
	const double timescale = DemoTimescale_Get();
	if (m_hasPublished && x == m_lastCursorX && y == m_lastCursorY && lmb == m_lastCursorLmb
		&& seq == m_lastCursorSeq && timescale == m_lastTimescale)
		return;
	// LOOK IT UP WHEN PUBLISHING -- never cache the panel across frames (livejs can replace it).
	void* row = FindChildById(hud, "MirvSpeedRow");
	if (!row)
		return;
	m_lastCursorX = x;
	m_lastCursorY = y;
	m_lastCursorLmb = lmb;
	m_lastCursorSeq = seq;
	m_lastTimescale = timescale;
	m_hasPublished = true;
	// Field 5 is the engine's demo speed, appended to this same per-frame string rather than given
	// its own attribute: the script already parses this one every frame, and the two values are
	// read together. It is here because the SAME scrubber is also mounted in the camera timeline
	// and the graph editor, and all three have to show one speed -- Panorama's own
	// GetDemoControllerState() is not available on this context panel (Movie/DemoTimescale.h).
	char buf[128];
	_snprintf_s(buf, sizeof(buf), _TRUNCATE, "%d %d %d %u %g", x, y, lmb ? 1 : 0, seq,
		timescale);
	m_bridge.SetAttributeString(row, m_symCursor, buf);
}

} // namespace Filmmaker
