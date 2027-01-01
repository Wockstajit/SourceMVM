#include "OnboardingHud.h"
#include "../Localization/Localization.h"

#include "OnboardingJs.h"
#include "PanoramaFindPanel.h"

#include "../Movie/HudBlackout.h"
#include "../Onboarding/Onboarding.h"
#include "../Render/RenderSessionDriver.h"
#include "../Platform/JsonBuilder.h"
#include "../Debug/MvmDebugLog.h"
#include "../../DeathMsg.h" // AfxHookSource2_GetPanoramaHudPanel / MainMenuPanel
#include "../../RenderSystemDX11Hooks.h" // AfxStreams_RecordingCapturesAfterUi
#include "../../WindowInputHooks.h" // g_UiCursorProbe: game HWND
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <windows.h>
#include <cstring>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

OnboardingHud& OnboardingHudRef() {
	static OnboardingHud s_instance;
	return s_instance;
}

bool OnboardingHud::BuildIfNeeded() {
	if (m_built) return true;
	if (!m_bridge.CanRunScript() || !m_bridge.ContextPanel()) return false;
	if (!m_bridge.RunScript(kOnboardingJs)) return false;
	m_symState = m_bridge.MakeSymbol("state");
	m_root = FindChildById(m_bridge.ContextPanel(), "MvmOnboardingRoot");
	m_built = (m_root != nullptr);
	m_lastJson.clear();
	MvmDebugLog_LinefAlways("onboarding", "panel build %s root=%p", m_built ? "ok" : "FAILED", m_root);
	return m_built;
}

void OnboardingHud::Teardown() {
	if (m_built && m_context && m_bridge.ContextPanel()) {
		m_bridge.RunScriptCached(
			"(function(){var e=$('#MvmOnboardingRoot'); if(e) e.DeleteAsync(0); $.MvmOnboarding=null;})();",
			"mvm/onboarding.teardown");
	}
	m_built = false;
	m_root = nullptr;
	m_context = nullptr;
	m_lastJson.clear();
}

void OnboardingHud::RunFrame() {
	const char* level = g_pEngineToClient ? g_pEngineToClient->GetLevelNameShort() : nullptr;
	const bool loaded = level && level[0] && std::strcmp(level, "<empty>") != 0;
	// CS2 keeps a HUD pointer at the main menu, but that tree has a 0x0 layout, so a loaded level
	// decides which of the two is up.
	unsigned char* hud = AfxHookSource2_GetPanoramaHudPanel();
	unsigned char* menu = AfxHookSource2_GetPanoramaMainMenuPanel();

	// Nothing of ours may reach a recording that is taken after the UI is drawn, or a cleared screen (F8).
	const bool hidden = RenderSessionDriver_WantsChromeHidden() || AfxStreams_RecordingCapturesAfterUi()
		|| HudBlackout_Active();
	Onboarding_RunFrame(!loaded && menu && !RenderSessionDriver_IsActive(), !hidden, GetTickCount64());

	const OnboardingState& st = Onboarding_State();
	// Never opened: no panel, no script, no work.
	if (!st.on && !m_built) { m_wasOn = false; return; }

	m_bridge.Init();

	// Closed after being open: tear down immediately to restore true zero idle cost.
	if (!st.on) {
		if (m_context && (m_context == hud || m_context == menu)) {
			m_bridge.SetContextPanel(m_context);
			Teardown();
		} else {
			m_built = false; m_root = nullptr; m_context = nullptr; m_lastJson.clear();
		}
		m_wasOn = false;
		return;
	}
	// Same context choice as the easter-egg overlay: whichever of the two is up.
	unsigned char* ctx = loaded && hud ? hud : menu;
	if (!ctx) { m_built = false; m_root = nullptr; m_context = nullptr; return; }
	// A language change rebuilds the script, which is what re-reads its text (Localization.h).
	{ static uint64_t uiEpoch = 0; if (Localization_TakeUiEpoch(uiEpoch)) { m_built = false; } }
	if (ctx != m_context) {
		if (m_context && (m_context == hud || m_context == menu)) {
			m_bridge.SetContextPanel(m_context);
			Teardown();
		}
		m_built = false; m_root = nullptr; m_context = ctx;
		MvmDebugLog_LinefAlways("onboarding", "context=%s panel=%p level=%s",
			ctx == hud ? "hud" : "menu", ctx, level ? level : "");
	}
	m_bridge.SetContextPanel(ctx);
	if (!BuildIfNeeded()) return;

	m_root = FindChildById(ctx, "MvmOnboardingRoot");
	if (!m_root) { m_built = false; return; }

	// Cursor in client fractions, whether a pointer is on screen, and whether the left button is
	// held: the panel fades while the user works other controls and steps aside on a hover.
	double cx = -1.0, cy = -1.0;
	bool cvis = false, lmb = false;
	HWND hwnd = g_UiCursorProbe.hwnd;
	RECT rc{};
	if (hwnd && GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0) {
		POINT pt{};
		CURSORINFO ci{}; ci.cbSize = sizeof(ci);
		const bool foreground = GetForegroundWindow() == hwnd;
		if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt)) {
			cx = (double)pt.x / rc.right;
			cy = (double)pt.y / rc.bottom;
			cvis = foreground && GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor
				&& cx >= 0.0 && cx <= 1.0 && cy >= 0.0 && cy <= 1.0;
		}
		lmb = foreground && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
	}

	const bool inHud = (ctx == hud);
	JsonBuilder j;
	j.BeginObject();
	j.BoolField("on", st.on);
	j.BoolField("bye", st.leaving);
	j.BoolField("voice", st.voice);
	j.StringField("route", st.route);
	j.IntField("step", st.step);
	j.IntField("rev", (int64_t)st.rev);
	j.DoubleField("px", st.posX);
	j.DoubleField("py", st.posY);
	j.BoolField("hidden", hidden);
	j.StringField("ctx", inHud ? "hud" : "menu");
	// The bottom band he must sit above, in 1080-tall design units: CS2's demo bar in game (126),
	// nothing at the main menu.
	j.IntField("dockH", inHud ? 126 : 0);
	j.DoubleField("cx", cx);
	j.DoubleField("cy", cy);
	j.BoolField("cvis", cvis);
	j.BoolField("lmb", lmb);
	j.BoolField("dbg", MvmDebugLog_Active()); // the panel logs its first chatter sound only then
	j.EndObject();

	if (j.Str() != m_lastJson) {
		m_bridge.SetAttributeString(m_root, m_symState, j.Str().c_str());
		m_lastJson = j.Str();
	}
	// Per frame while he is up (typing, the clapper, blinking); one more frame after `off` lets
	// the script hide the root.
	if (st.on || m_wasOn)
		m_bridge.RunScriptCached("$.MvmOnboarding && $.MvmOnboarding.render();", "mvm/onboarding.render");
	m_wasOn = st.on;
}

} // namespace Filmmaker
