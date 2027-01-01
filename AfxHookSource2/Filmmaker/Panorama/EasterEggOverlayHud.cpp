#include "EasterEggOverlayHud.h"
#include "../Localization/Localization.h"

#include "EasterEggOverlayJs.h"
#include "EasterEggOsuJs.h"
#include "PanoramaFindPanel.h"

#include "../EasterEggs/EasterEggs.h"
#include "../EasterEggs/Osu/OsuGame.h"
#include "../EasterEggs/EasterEggSnake.h"
#include "../Debug/MvmDebugLog.h"
#include "../../DeathMsg.h" // AfxHookSource2_GetPanoramaHudPanel / MainMenuPanel
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <cstdio>
#include <cstring>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {
constexpr unsigned kIdleTeardownFrames = 120;
} // namespace

EasterEggOverlayHud& EasterEggOverlayHudRef() {
	static EasterEggOverlayHud s_instance;
	return s_instance;
}

bool EasterEggOverlayHud::BuildIfNeeded() {
	if (m_built) return true;
	if (!m_bridge.CanRunScript() || !m_bridge.ContextPanel()) return false;
	if (!m_bridge.RunScript(kEasterEggOverlayJs)) return false;
	m_symState = m_bridge.MakeSymbol("state");
	m_symSeen = m_bridge.MakeSymbol("seen");
	m_symOsuFrame = m_bridge.MakeSymbol("osuframe");
	m_symOsuObjs = m_bridge.MakeSymbol("osuobjs");
	m_symOsuList = m_bridge.MakeSymbol("osulist");
	m_symSnake = m_bridge.MakeSymbol("snake");
	m_osuObjsRev = m_osuListRev = 0;
	m_osuWasActive = false;
	m_osuBuilt = false;
	m_root = FindChildById(m_bridge.ContextPanel(), "MvmEggRoot");
	m_built = (m_root != nullptr);
	m_lastJson.clear();
	if (m_built && m_symSeen >= 0) {
		char seenBuf[64];
		std::snprintf(seenBuf, sizeof(seenBuf), "%d %d %d %d",
			m_seenHintId, m_seenVegasId, m_seenBay, m_seenChapter);
		m_bridge.SetAttributeString(m_root, m_symSeen, seenBuf);
	}
	return m_built;
}

bool EasterEggOverlayHud::BuildOsuIfNeeded() {
	if (m_osuBuilt) return true;
	if (!m_built || !m_bridge.CanRunScript() || !m_bridge.ContextPanel()) return false;
	if (!m_bridge.RunScript(kEasterEggOsuJs)) return false;
	m_osuBuilt = true;
	m_osuObjsRev = m_osuListRev = 0;
	return true;
}

void EasterEggOverlayHud::TeardownOsu() {
	if (m_osuBuilt && m_built && m_context && m_bridge.ContextPanel()) {
		m_bridge.RunScriptCached(
			"(function(){var r=$('#MvmEggRoot');var e=r&&r.FindChildTraverse?r.FindChildTraverse('MvmEggOsu'):$('#MvmEggOsu');"
			"if(e)e.DeleteAsync(0);if($.MvmEggs&&$.MvmEggs.setOsu)$.MvmEggs.setOsu(null);})();",
			"mvm/eggs.osu.teardown");
	}
	m_osuBuilt = false;
	m_osuObjsRev = m_osuListRev = 0;
	m_osuFrame.clear(); m_osuFrame.shrink_to_fit();
	m_osuObjs.clear(); m_osuObjs.shrink_to_fit();
	m_osuList.clear(); m_osuList.shrink_to_fit();
}

void EasterEggOverlayHud::Teardown() {
	if (m_built && m_context && m_bridge.ContextPanel()) {
		m_bridge.RunScriptCached(
			"(function(){var e=$('#MvmEggRoot'); if(e) e.DeleteAsync(0); if($.MvmEggs&&$.MvmEggs.unwash) $.MvmEggs.unwash(); $.MvmEggs=null;})();",
			"mvm/eggs.teardown");
	}
	m_built = false;
	m_osuBuilt = false;
	m_root = nullptr;
	m_context = nullptr;
	m_animating = false;
	m_osuWasActive = false;
	m_snakeWasActive = false;
	m_idleFrames = 0;
	m_lastJson.clear();
	m_snakeJson.clear();
	m_osuFrame.clear(); m_osuObjs.clear(); m_osuList.clear();
}

void EasterEggOverlayHud::RunFrame() {
	const bool needed = EasterEggs_OverlayNeeded();
	// Completely idle and unbuilt: zero Panorama/V8/DOM work.
	if (!needed && !m_built && !m_animating && !m_osuWasActive && !m_snakeWasActive)
		return;

	m_bridge.Init();

	// CS2 keeps a HUD pointer at the main menu, but that tree has a 0x0 layout.
	// Pointer existence does not mean a map is loaded or the HUD can display the overlay.
	unsigned char* hud = AfxHookSource2_GetPanoramaHudPanel();
	unsigned char* menu = AfxHookSource2_GetPanoramaMainMenuPanel();
	const char* level = g_pEngineToClient ? g_pEngineToClient->GetLevelNameShort() : nullptr;
	// Retail CS2 reports the literal "<empty>" for its menu's local background server.
	const bool loaded = level && level[0] && std::strcmp(level, "<empty>") != 0;
	unsigned char* ctx = loaded && hud ? hud : menu;
	if (!ctx) { m_built = false; m_osuBuilt = false; m_root = nullptr; m_context = nullptr; return; }

	// A language change rebuilds the script only if it is currently built.
	{
		static uint64_t uiEpoch = 0;
		if (Localization_TakeUiEpoch(uiEpoch) && m_built) {
			m_bridge.SetContextPanel(ctx);
			Teardown();
			m_context = ctx;
		}
	}
	if (ctx != m_context) {
		// Menu and HUD can both survive the transition. Remove our old overlay before
		// creating another, but never execute a script against an expired context.
		if (m_built && m_context && (m_context == hud || m_context == menu)) {
			m_bridge.SetContextPanel(m_context);
			Teardown();
		}
		m_built = false; m_osuBuilt = false; m_root = nullptr; m_context = ctx;
		if (needed) {
			MvmDebugLog_LinefAlways("egg.overlay", "context=%s panel=%p level=%s",
				ctx == hud ? "hud" : "menu", ctx, level ? level : "");
		}
	}

	if (!needed && !m_animating && !m_osuWasActive && !m_snakeWasActive) {
		if (m_built && ++m_idleFrames >= kIdleTeardownFrames) {
			m_bridge.SetContextPanel(ctx);
			Teardown();
		}
		return;
	}
	m_idleFrames = 0;

	m_bridge.SetContextPanel(ctx);
	const bool freshBuild = !m_built;
	if (!BuildIfNeeded()) return;

	m_root = FindChildById(ctx, "MvmEggRoot");
	if (!m_root) { m_built = false; m_osuBuilt = false; return; }

	std::string json;
	bool animating = EasterEggs_BuildOverlayJson(json);
	const bool stateChanged = (json != m_lastJson);
	if (stateChanged) {
		m_bridge.SetAttributeString(m_root, m_symState, json.c_str());
		m_lastJson = json;
	}
	EasterEggs_GetEventIds(m_seenHintId, m_seenVegasId, m_seenBay, m_seenChapter);

	// osu!: lazily inject the 102 KB Osu UI only when Osu opens, and tear down #MvmEggOsu
	// (680+ panels) as soon as it closes.
	const bool osu = Osu_Active();
	if (osu) {
		if (BuildOsuIfNeeded()) {
			uint64_t objsRev = m_osuObjsRev, listRev = m_osuListRev;
			Osu_BuildJson(m_osuFrame, m_osuObjs, objsRev, m_osuList, listRev);
			m_bridge.SetAttributeString(m_root, m_symOsuFrame, m_osuFrame.c_str());
			if (objsRev != m_osuObjsRev) { m_bridge.SetAttributeString(m_root, m_symOsuObjs, m_osuObjs.c_str()); m_osuObjsRev = objsRev; }
			if (listRev != m_osuListRev) { m_bridge.SetAttributeString(m_root, m_symOsuList, m_osuList.c_str()); m_osuListRev = listRev; }
			animating = true;
		}
	} else if (m_osuWasActive || m_osuBuilt) {
		TeardownOsu();
	}
	m_osuWasActive = osu;

	// Snake: its state every frame while the board is up (and once more as it closes).
	const bool snake = Snake_Active();
	if (snake || m_snakeWasActive) {
		Snake_BuildJson(m_snakeJson);
		m_bridge.SetAttributeString(m_root, m_symSnake, m_snakeJson.c_str());
		animating = true;
	}
	m_snakeWasActive = snake;

	// Per-frame only while something moves, on a fresh build, when overlay state changed
	// (e.g. ChromeHidden flip during UI capture or a blast), plus one settle frame after motion stops.
	if (animating || m_animating || stateChanged || freshBuild)
		m_bridge.RunScriptCached("$.MvmEggs && $.MvmEggs.render();", "mvm/eggs.render");
	m_animating = animating;
}

} // namespace Filmmaker
