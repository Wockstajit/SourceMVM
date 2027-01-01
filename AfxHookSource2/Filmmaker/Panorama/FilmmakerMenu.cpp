#include "FilmmakerMenu.h"
#include "../Localization/Localization.h"

#include "PanoramaFindPanel.h"
#include "FilmmakerGuiJs.h"
#include "../Filmmaker.h"
#include "../WorldReady.h"
#include "../Demo/DemoLibrary.h"
#include "../Demo/DemoRepair.h"
#include "../Demo/DemoCsgoPort.h"
#include "../Demo/DemoOrganizer.h"
#include "../Community/ToolVersion.h" // What's new payload + its two commands

#include "../../DeathMsg.h" // CS2::PanoramaUIPanel offsets
#include "../../UiInputGate.h" // pause-menu level for the director input gate
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <cstring>
#include <cstdlib>
#include <sstream>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

bool IsLevelLoaded() {
	const char* level = g_pEngineToClient ? g_pEngineToClient->GetLevelNameShort() : nullptr;
	return level && level[0] && std::strcmp(level, "<empty>") != 0;
}

} // namespace

void* FilmmakerMenu::FindRootPanel() {
	void* ctx = m_bridge.ContextPanel();
	if (!ctx)
		return nullptr;
	return FindChildById(ctx, "FilmmakerMenuTab");
}

void FilmmakerMenu::BuildUi() {
	m_buildAttempted = true;
	if (!m_bridge.RunScript(kFilmmakerGuiJs))
		return;

	m_rootPanel = FindRootPanel();
	m_symCmd = m_bridge.MakeSymbol("cmd");
	m_symDemos = m_bridge.MakeSymbol("demos");
	m_symOrg = m_bridge.MakeSymbol("org");
	m_symWhatsNew = m_bridge.MakeSymbol("whatsnew");
	m_symCsgoPort = m_bridge.MakeSymbol("csgoport");
	m_built = (m_rootPanel != nullptr);
	m_lastVersion = (uint64_t)-1; // force a data push
	m_lastOrgVersion = (uint64_t)-1;
	m_lastCsgoPortVersion = (uint64_t)-1;
	m_whatsNewPushed = false;
	m_lastRepairState = -1;
	m_lastRepairText.clear();

	// Intentionally do NOT pin the context to our page: $.Filmmaker lives in the
	// (stable) main-menu JS context, and keeping that context lets FindRootPanel
	// re-locate the tab every frame (it may be shown/hidden/recreated by CS2's
	// tab system once it is parented under #JsMainMenuContent).
}

void FilmmakerMenu::PushData(DemoLibrary& library) {
	if (!m_rootPanel)
		m_rootPanel = FindRootPanel();
	if (!m_rootPanel || m_symDemos < 0)
		return;

	const std::string json = library.BuildJson();
	m_bridge.SetAttributeString(m_rootPanel, m_symDemos, json.c_str());
	m_bridge.RunScriptCached("$.Filmmaker && $.Filmmaker.render();", "mvm/fm.render");
}

void FilmmakerMenu::PushOrganizer() {
	if (!m_rootPanel)
		m_rootPanel = FindRootPanel();
	if (!m_rootPanel || m_symOrg < 0)
		return;

	const std::string json = DemoOrganizer_BuildJson();
	m_bridge.SetAttributeString(m_rootPanel, m_symOrg, json.c_str());
	m_bridge.RunScriptCached("$.Filmmaker && $.Filmmaker.renderOrg();", "mvm/fm.renderOrg");
}

void FilmmakerMenu::PushCsgoPort() {
	if (!m_rootPanel)
		m_rootPanel = FindRootPanel();
	if (!m_rootPanel || m_symCsgoPort < 0)
		return;

	const std::string json = DemoCsgoPort_BuildJson();
	m_bridge.SetAttributeString(m_rootPanel, m_symCsgoPort, json.c_str());
	m_bridge.RunScriptCached("$.Filmmaker && $.Filmmaker.renderCsgoPort && $.Filmmaker.renderCsgoPort();", "mvm/fm.renderCsgoPort");
}

void FilmmakerMenu::PushWhatsNew() {
	if (!m_rootPanel || m_symWhatsNew < 0)
		return;
	const std::string json = ToolVersion_WhatsNewJson();
	m_bridge.SetAttributeString(m_rootPanel, m_symWhatsNew, json.c_str());
	m_bridge.RunScriptCached("$.Filmmaker && $.Filmmaker.renderWhatsNew && $.Filmmaker.renderWhatsNew();", "mvm/fm.renderWhatsNew");
	if (m_whatsNewOpen) {
		m_whatsNewOpen = false;
		m_bridge.RunScriptCached("$.Filmmaker && $.Filmmaker.whatsNew && $.Filmmaker.whatsNew();", "mvm/fm.whatsNew");
	}
	m_whatsNewPushed = true;
}

void FilmmakerMenu::RequestWhatsNew(bool forget) {
	if (forget) ToolVersion_ForgetWhatsNewSeen();
	m_whatsNewPushed = false;
	m_whatsNewOpen = true;
}

void FilmmakerMenu::PollCommands(DemoLibrary& library) {
	if (!m_rootPanel || m_symCmd < 0)
		return;

	const char* raw = m_bridge.GetAttributeCString(m_rootPanel, m_symCmd, "");
	if (!raw[0])
		return;
	std::string queued(raw);
	m_bridge.SetAttributeString(m_rootPanel, m_symCmd, "");

	std::istringstream iss(queued);
	std::string line;
	while (std::getline(iss, line)) {
		if (line.empty())
			continue;
		if (DemoOrganizer_HandleCommand(line)) {
			// Sort mode / demo folders / collapse state. Owned by DemoOrganizer, not the library.
		} else if (DemoCsgoPort_HandleCommand(line)) {
			// Pre-launch CS:GO map picker & Auto Align modal. Owned by DemoCsgoPort.
		} else if (line == "refresh") {
			RequestRescan();
		} else if (line == "addfolder") {
			RequestAddFolder();
		} else if (line == "adddemo") {
			RequestAddDemo();
		} else if (line.rfind("openfolder ", 0) == 0) {
			OpenDemoProjectFolder((size_t)std::atoi(line.c_str() + 11));
		} else if (line.rfind("renamedemo ", 0) == 0) {
			// "renamedemo <index> <new name>" -- the name is LAST and unquoted so it may contain
			// spaces, the same shape "org rename" uses. Everything after the first space that
			// follows the index is the name, verbatim.
			//
			// A malformed line hands RenameDemoFile an empty name on purpose: validating and
			// reporting belongs to the one place that already has to sanitise the name against
			// path separators, and this dispatcher stays as dumb as its neighbours.
			const std::string rest = line.substr(11);
			const size_t sp = rest.find(' ');
			RenameDemoFile((size_t)std::atoi(rest.c_str()),
				(sp == std::string::npos) ? std::string() : rest.substr(sp + 1));
		} else if (line.rfind("watch ", 0) == 0) {
			Watch((size_t)std::atoi(line.c_str() + 6));
		} else if (line.rfind("watchmap ", 0) == 0) {
			Watch((size_t)std::atoi(line.c_str() + 9), true);
		} else if (line.rfind("prepare ", 0) == 0) {
			PrepareDemo((size_t)std::atoi(line.c_str() + 8));
		} else if (line.rfind("rounds ", 0) == 0) {
			library.EnsureRounds((size_t)std::atoi(line.c_str() + 7));
		} else if (line.rfind("hide ", 0) == 0) {
			// Delete button: drops the demo from the list only -- the .dem stays on disk.
			library.HideDemo((size_t)std::atoi(line.c_str() + 5));
		} else if (line == "unhideall") {
			library.UnhideAll();
		} else if (line == "clearall") {
			// Clears the browser only. Demo files remain on disk and can be restored.
			library.HideAllVisible();
		} else if (line == "whatsnew seen") {
			ToolVersion_MarkWhatsNewSeen();
		} else if (line == "whatsnew changelog") {
			ToolVersion_OpenChangelogOnline();
		}
	}
}

void FilmmakerMenu::RunFrame(DemoLibrary& library) {
	m_bridge.Init();

	// Drain any queued ui_eval scripts (live REPL). Runs on the main thread here,
	// independent of whether our tab is built, as long as the bridge can run JS.
	if (!m_evalQueue.empty() && m_bridge.CanRunScript() && m_bridge.ContextPanel()) {
		for (const std::string& js : m_evalQueue)
			m_bridge.RunScript(js);
		m_evalQueue.clear();
	}

	// Pause-menu tracker for the director input gate: CS2's own CSGOShow/HidePauseMenu (and
	// MainMenu) Panorama events are the only reliable "is the menu actually on screen" signal
	// (see UiInputGate.h for the two cheaper signals that measured wrong). A tiny subscriber in
	// this stable menu context records the level into a context-panel attribute; polled every
	// frame, independent of the Demos-tab lifecycle below.
	if (m_bridge.CanRunScript() && m_bridge.ContextPanel()) {
		if (!m_pauseTrackerInstalled) {
			// NOTE: Panorama JS has no `window`; referencing it throws and silently aborts the
			// whole script (cf. the style='' crash note) -- the install guard is an attribute.
			static const char* kPauseMenuTrackerJs =
				"(function(){"
				" var cp = $.GetContextPanel();"
				" if (cp.GetAttributeString('mvmPauseTracker','') === '1') return;"
				" cp.SetAttributeString('mvmPauseTracker','1');"
				" var set = function(v){ try { cp.SetAttributeString('mvmPauseMenuOpen', v); } catch(e){} };"
				" set('0');" // The menu context can exist while hidden; only a show event claims input.
				" $.RegisterForUnhandledEvent('CSGOShowPauseMenu', function(){ set('1'); });"
				" $.RegisterForUnhandledEvent('CSGOHidePauseMenu', function(){ set('0'); });"
				" $.RegisterForUnhandledEvent('CSGOShowMainMenu', function(){ set('1'); });"
				" $.RegisterForUnhandledEvent('CSGOHideMainMenu', function(){ set('0'); });"
				// The loading screen (WorldReadyMath::Cover). It is unloaded twice: emptied as a load
				// begins, and again once it has faded out over the running map. This may start in the
				// middle of a load, so only one seen to finish counts.
				" var done = false, cover = function(v){ try { cp.SetAttributeString('mvmLoadingScreen', v); } catch(e){} };"
				" $.RegisterForUnhandledEvent('JsOnMapLoadStarted', function(){ done = false; cover('1'); });"
				" $.RegisterForUnhandledEvent('JsOnMapLoadFinished', function(){ done = true; });"
				" $.RegisterForUnhandledEvent('UnloadLoadingScreenAndReinit', function(){ if (done) cover('2'); });"
				"})();";
			if (m_bridge.RunScript(kPauseMenuTrackerJs)) {
				m_pauseTrackerInstalled = true;
				m_symPauseMenu = m_bridge.MakeSymbol("mvmPauseMenuOpen");
				m_symLoadingScreen = m_bridge.MakeSymbol("mvmLoadingScreen");
			}
		} else if (m_symPauseMenu >= 0) {
			const char* v =
				m_bridge.GetAttributeCString(m_bridge.ContextPanel(), m_symPauseMenu, "");
			if (v[0])
				UiInputGate_SupplyPauseMenuOpen(v[0] == '1' && v[1] == '\0');
			if (m_symLoadingScreen >= 0)
				WorldReady_SupplyLoadingScreen(std::atoi(m_bridge.GetAttributeCString(m_bridge.ContextPanel(), m_symLoadingScreen, "0")));
		}
	}

	// Build the UI once, when the bridge is configured (engine + RunScript +
	// context). Only one attempt per context availability, to avoid per-frame
	// re-injection (which would spam). RequestRebuild() resets this.
	// A language change rebuilds the script, which is what re-reads its text (Localization.h).
	{ static uint64_t uiEpoch = 0; if (Localization_TakeUiEpoch(uiEpoch)) { m_built = false; m_buildAttempted = false; } }

	// While playing a demo/map with the pause menu closed, the Demos tab is hidden behind the
	// level. Skip per-frame panel tree walks, repair/organizer polls, and command polling until
	// the menu becomes visible (or an explicit console command opens it).
	const bool menuInteractive = !IsLevelLoaded() || UiInputGate_PauseMenuOpen();
	if (!menuInteractive && !m_showRequested && !m_whatsNewOpen)
		return;

	if (!m_built) {
		if (!m_buildAttempted && m_bridge.CanRunScript() && m_bridge.ContextPanel())
			BuildUi();
		if (!m_built)
			return; // nothing to drive yet (safe)
	}

	// Re-locate the tab every frame: it can be shown/hidden by the tab system or
	// dropped on a menu reload. A stale cached pointer would be a use-after-free,
	// so always re-find. If it has truly vanished, rebuild it next frame.
	m_rootPanel = FindRootPanel();
	if (!m_rootPanel) {
		m_built = false;
		m_buildAttempted = false;
		return;
	}

	// Repair runs independently of the library scan, so its status must also
	// invalidate the UI payload or the Watch-row label would never advance.
	const uint64_t version = library.Version();
	const int repairState = (int)DemoRepair_State();
	const std::string repairText = DemoRepair_StatusText();
	if (version != m_lastVersion || repairState != m_lastRepairState || repairText != m_lastRepairText) {
		PushData(library);
		m_lastVersion = version;
		m_lastRepairState = repairState;
		m_lastRepairText = repairText;
	}

	// Organiser state (sort mode, demo folders, last-played times) moves independently of the
	// library, so it gets its own version gate rather than riding the scan version.
	const uint64_t orgVersion = DemoOrganizer_Version();
	if (orgVersion != m_lastOrgVersion) {
		PushOrganizer();
		m_lastOrgVersion = orgVersion;
	}

	const uint64_t csgoPortVersion = DemoCsgoPort_Version();
	if (csgoPortVersion != m_lastCsgoPortVersion) {
		PushCsgoPort();
		m_lastCsgoPortVersion = csgoPortVersion;
	}

	if (!m_whatsNewPushed)
		PushWhatsNew();

	PollCommands(library);

	// Show the page on request (console "mirv_filmmaker ui").
	if (m_showRequested) {
		m_showRequested = false;
		m_bridge.RunScriptCached("$.Filmmaker && $.Filmmaker.show();", "mvm/fm.show");
	}
}

} // namespace Filmmaker
