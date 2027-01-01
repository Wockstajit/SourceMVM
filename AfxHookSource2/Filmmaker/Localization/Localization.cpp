#include "Localization.h"

#include "LocalizationLanguages.h"
#include "../Config/FilmmakerSettingsStore.h"
#include "../Debug/MvmDebugLog.h"
#include "../Input/Keybinds.h"
#include "../Panorama/PanoramaBridge.h"
#include "../Panorama/PanoramaFindPanel.h"
#include "../Panorama/SettingsTabJs.h"
#include "../Ui/Host/UiLayoutSetting.h"

#include "../../DeathMsg.h"
#include "../../UiInputGate.h"
#include "../../../Shared/AfxConsole.h"
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <tuple>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {
namespace {

// The runtime fragment, wrapped so it can also be run on its own before a table push.
const char* const kRuntimeOpen = "(function () {\n"
#include "../Panorama/LocalizationJs.h"
	;

constexpr const char* kSettingKey = "language";
constexpr unsigned kProbeEveryFrames = 180;

// One Panorama context (menu or HUD): the panel scripts run in, and what is known to be in it.
struct Context {
	const char* name;
	const char* probeOrigin;
	PanoramaBridge bridge;
	void* panel = nullptr;
	short symStamp = -1;
	short symGameLanguage = -1;
	unsigned frames = 0;
	std::string pushedStamp;
};

Context g_menu{ "menu", "mvm/i18n.probe.menu" };
Context g_hud{ "hud", "mvm/i18n.probe.hud" };

std::string g_setting = "auto";       // as stored
std::string g_gameLanguage;           // "" until Panorama told us
std::string g_lastGameLanguage;       // Resolve() revision gate
uint64_t g_lastUiRev = UINT64_MAX;    // Resolve() revision gate against FilmmakerSettings_UiRevision()
std::string g_active = "english";     // the table in use
std::string g_tableJson = "{}";       // that table's JSON text
std::string g_tableStamp = "english:0";   // language, table size and key names: what a context holds
std::string g_keyNames = "{}";            // Keybinds_NamesJson, pushed with the table
uint64_t g_keyRevision = 0;               // Keybinds_Revision that g_keyNames was built at
uint64_t g_epoch = 1;                 // bumped by Resolve the moment the language or a key name changes
// What the panel drivers see. It follows g_epoch once the old panel roots are gone (PumpRebuild),
// so a driver that rebuilds never finds the root it is replacing.
uint64_t g_publicEpoch = 1;
int g_rebuildFrames = -1;             // frames since the roots were deleted, or -1 when idle
bool g_resolved = false;

// The settings tab (menu context only).
void* g_tabContext = nullptr;
unsigned g_tabFrames = 0;
short g_symTabPresent = -1;
short g_symTabState = -1;
std::tuple<std::string, std::string, bool, uint64_t> g_tabInputs; // what the last pushed state was built from

bool IsLevelLoaded() {
	const char* level = g_pEngineToClient ? g_pEngineToClient->GetLevelNameShort() : nullptr;
	return level && level[0] && std::strcmp(level, "<empty>") != 0;
}

std::string UpperAscii(const char* text) {
	std::string out(text);
	for (char& ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
	return out;
}

// The table for `id` out of this DLL's resources (LocalizationTables.rc names them
// MVMLANG_<ID>), or false when there is none: English, or a build without the tables.
bool LoadTable(const char* id, std::string& out) {
	HMODULE module = nullptr;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&LoadTable), &module) || !module)
		return false;
	const std::string name = "MVMLANG_" + UpperAscii(id);
	HRSRC resource = FindResourceA(module, name.c_str(), MAKEINTRESOURCEA(10) /* RT_RCDATA */);
	if (!resource) return false;
	HGLOBAL handle = LoadResource(module, resource);
	const DWORD size = SizeofResource(module, resource);
	const char* data = handle ? static_cast<const char*>(LockResource(handle)) : nullptr;
	if (!data || size < 2) return false;
	size_t skip = (size >= 3 && static_cast<unsigned char>(data[0]) == 0xEF) ? 3 : 0;   // BOM
	out.assign(data + skip, size - skip);
	return true;
}

// Picks the active language from the setting and the game's language, and loads its table. A
// change bumps the epoch so every panel rebuilds.
void Resolve() {
	const uint64_t uiRev = FilmmakerSettings_UiRevision();
	const uint64_t keyRev = Keybinds_Revision();
	if (g_resolved && uiRev == g_lastUiRev && keyRev == g_keyRevision && g_gameLanguage == g_lastGameLanguage)
		return;
	g_lastUiRev = uiRev;
	g_lastGameLanguage = g_gameLanguage;

	g_setting = FilmmakerSettings_UiString(kSettingKey, "auto");
	const LocalizationLanguage* language = nullptr;
	if (g_setting != "auto") language = LocalizationLanguage_Find(g_setting.c_str());
	if (!language) {
		if (g_setting != "auto") g_setting = "auto";
		language = LocalizationLanguage_Find(g_gameLanguage.c_str());
	}
	const char* id = language ? language->id : "english";
	// A rebound shortcut changes the key names the panels print, so it rebuilds them the way a
	// language change does.
	bool keysChanged = false;
	if (keyRev != g_keyRevision) {
		g_keyRevision = keyRev;
		std::string keyNames = Keybinds_NamesJson();
		keysChanged = keyNames != g_keyNames;
		g_keyNames = std::move(keyNames);
	}
	if (g_resolved && g_active == id) {
		if (!keysChanged) return;
		g_tableStamp = g_active + ":" + std::to_string(g_tableJson.size()) + ":" + std::to_string(std::hash<std::string>{}(g_keyNames));
		++g_epoch;
		return;
	}

	std::string table;
	const bool loaded = 0 != std::strcmp(id, "english") && LoadTable(id, table);
	g_active = id;
	g_tableJson = loaded ? table : "{}";
	g_tableStamp = g_active + ":" + std::to_string(g_tableJson.size()) + ":" + std::to_string(std::hash<std::string>{}(g_keyNames));
	if (g_resolved) ++g_epoch;
	g_resolved = true;
	if (MvmDebugLog_Active()) {
		MvmDebugLog_Linef("i18n", "resolve setting=%s game=%s active=%s tableBytes=%zu loaded=%d epoch=%llu",
			g_setting.c_str(), g_gameLanguage.c_str(), g_active.c_str(), g_tableJson.size(),
			loaded ? 1 : 0, static_cast<unsigned long long>(g_epoch));
	}
}

// Asks the context what it holds (the game's language, and the stamp of the table its script
// global carries) and pushes the active table when that is not ours. Cheap enough to repeat: the
// probe is one short script, and it is what notices a context reload that kept the panel pointer
// but threw the script globals away.
void PumpContext(Context& context, void* panel) {
	if (!panel) { context.panel = nullptr; context.pushedStamp.clear(); context.frames = 0; return; }
	context.bridge.Init();
	context.bridge.SetContextPanel(panel);
	if (!context.bridge.CanRunScript()) return;

	const bool changed = panel != context.panel;
	context.panel = panel;
	if (changed) { context.pushedStamp.clear(); context.frames = 0; }
	const bool stale = context.pushedStamp != g_tableStamp;
	if (!changed && !stale && (++context.frames % kProbeEveryFrames) != 0) return;

	if (context.symStamp < 0) {
		context.symStamp = context.bridge.MakeSymbol("mvmi18nstamp");
		context.symGameLanguage = context.bridge.MakeSymbol("mvmgamelanguage");
	}
	static const char* const kProbeJs =
		"(function(){var p=$.GetContextPanel();"
		"p.SetAttributeString('mvmi18nstamp',($.MvmI18n&&$.MvmI18n.stamp)||'');"
		"var l='';try{l=''+$.Language();}catch(e){}"
		"p.SetAttributeString('mvmgamelanguage',l);})();";
	if (!context.bridge.RunScriptCached(kProbeJs, context.probeOrigin))
		return;

	if (g_gameLanguage.empty()) {
		const char* reported = context.bridge.GetAttributeCString(panel, context.symGameLanguage, "");
		if (reported[0]) { g_gameLanguage = reported; Resolve(); }
	}
	const char* inContext = context.bridge.GetAttributeCString(panel, context.symStamp, "");
	if (g_tableStamp == inContext) { context.pushedStamp = g_tableStamp; return; }
	const std::string hadStamp = MvmDebugLog_Active() ? std::string(inContext) : std::string();

	std::string script;
	script.reserve(g_tableJson.size() + 8192);
	script += kRuntimeOpen;
	script += "$.MvmI18n.set(\"";
	script += g_active;
	script += "\", ";
	script += g_tableJson;
	script += ", \"";
	script += g_tableStamp;
	script += "\", ";
	script += g_keyNames;
	script += ");\n})();";
	const bool ok = context.bridge.RunScript(script);
	if (ok) context.pushedStamp = g_tableStamp;
	if (MvmDebugLog_Active()) {
		MvmDebugLog_Linef("i18n", "push context=%s panel=%p lang=%s stamp=%s had=\"%s\" ok=%d",
			context.name, panel, g_active.c_str(), g_tableStamp.c_str(), hadStamp.c_str(), ok ? 1 : 0);
	}
}

// A panel driver that rebuilds re-runs its script, and the script deletes its own old root first.
// That delete is asynchronous: until it lands two panels carry the id, the driver's lookup returns
// the OLD one, pushes the panel state to it, and the new root never gets it. The header bar and
// the director readout came back hidden or blank after a language change that way (measured in
// game). So the roots are deleted here first, and the drivers are told in the frame the engine
// reports them gone: each then builds exactly once, into a context with no old root in it.
// Telling them on a fixed delay was not enough: a driver that noticed its root missing rebuilt on
// its own, and the late epoch rebuilt it a second time straight into the same race.
// The ids are the ones each live Panorama driver looks its root up by.
const char* const kRebuildRoots[] = {
	"MvmEggRoot", "MvmOnboardingRoot",
	"FilmmakerMenuTab", "MvmPlayMenuHost", "MvmCommunityHost",
};

bool AnyRebuildRootLeft(void* contextPanel) {
	if (!contextPanel) return false;
	for (const char* id : kRebuildRoots) if (FindChildById(contextPanel, id)) return true;
	return false;
}

void PumpRebuild() {
	if (g_publicEpoch == g_epoch) { g_rebuildFrames = -1; return; }
	if (g_rebuildFrames < 0) {
		static const char* const kRebuildDeleteJs =
			"(function(){"
			"var ids=['MvmEggRoot','MvmOnboardingRoot','FilmmakerMenuTab','MvmPlayMenuHost','MvmCommunityHost'];"
			"for(var i=0;i<ids.length;i++){try{var p=$('#'+ids[i]);if(p)p.DeleteAsync(0);}catch(e){}}})();";
		if (g_menu.panel && g_menu.bridge.CanRunScript())
			g_menu.bridge.RunScriptCached(kRebuildDeleteJs, "mvm/i18n.rebuild.menu");
		if (g_hud.panel && g_hud.bridge.CanRunScript())
			g_hud.bridge.RunScriptCached(kRebuildDeleteJs, "mvm/i18n.rebuild.hud");
		g_rebuildFrames = 0;
		if (MvmDebugLog_Active()) MvmDebugLog_Linef("i18n", "rebuild: roots deleted for epoch %llu", static_cast<unsigned long long>(g_epoch));
		return;
	}
	// Normally the next frame. The cap is for a panel something else keeps alive: better a late
	// rebuild than none.
	++g_rebuildFrames;
	if (g_rebuildFrames < 30 && (AnyRebuildRootLeft(g_menu.panel) || AnyRebuildRootLeft(g_hud.panel))) return;
	if (MvmDebugLog_Active()) MvmDebugLog_Linef("i18n", "rebuild: drivers told after %d frame(s)", g_rebuildFrames);
	g_publicEpoch = g_epoch;
	g_rebuildFrames = -1;
}

std::string TabStateJson() {
	std::string json = "{\"language\":\"" + g_setting + "\",\"gameLanguage\":\""
		+ (LocalizationLanguage_Find(g_gameLanguage.c_str()) ? LocalizationLanguage_Find(g_gameLanguage.c_str())->id : "english")
		+ "\",\"layout\":\"" + (UiLayout_Viewfinder() ? "viewfinder" : "studio") + "\",\"binds\":" + Keybinds_PageJson()
		+ ",\"languages\":[";
	for (size_t i = 0; i < kLocalizationLanguageCount; ++i) {
		if (i) json += ',';
		json += "[\"";
		json += kLocalizationLanguages[i].id;
		json += "\",\"";
		json += kLocalizationLanguages[i].name;   // native names: no quotes or backslashes in them
		json += "\"]";
	}
	json += "]}";
	return json;
}

// The SOURCE:MVM tab lives in CS2's settings menu, which is part of the main-menu tree at the
// main menu and in a map (there it is the pause menu). A lightweight cached probe checks whether
// $.MvmSettingsTab is still alive instead of recompiling the 25.5 KB script every 120 frames, and
// state updates ride a panel attribute + cached 1-liner.
void PumpSettingsTab(bool menuInteractive) {
	if (!g_menu.panel || !g_menu.bridge.CanRunScript()) { g_tabContext = nullptr; g_tabFrames = 0; return; }
	const bool changed = g_menu.panel != g_tabContext;
	if (!menuInteractive && !changed) return;
	g_tabContext = g_menu.panel;
	++g_tabFrames;

	if (g_symTabPresent < 0) {
		g_symTabPresent = g_menu.bridge.MakeSymbol("mvmsettab");
		g_symTabState = g_menu.bridge.MakeSymbol("mvmsettabstate");
	}

	bool needInject = changed;
	if (!needInject && (g_tabFrames % kProbeEveryFrames) == 0) {
		static const char* const kTabProbeJs =
			"(function(){var p=$.GetContextPanel();"
			"p.SetAttributeString('mvmsettab',($.MvmSettingsTab&&$.MvmSettingsTab.version===1)?'1':'0');})();";
		if (g_menu.bridge.RunScriptCached(kTabProbeJs, "mvm/settab.probe")) {
			const char* present = g_menu.bridge.GetAttributeCString(g_menu.panel, g_symTabPresent, "");
			needInject = (std::strcmp(present, "1") != 0);
		}
	}
	if (needInject && !g_menu.bridge.RunScript(kSettingsTabJs)) return;

	// Everything TabStateJson reads; a key capture or a bind bumps the revision.
	const bool viewfinder = UiLayout_Viewfinder();
	const uint64_t revision = Keybinds_Revision();
	if (!needInject && std::tie(g_setting, g_gameLanguage, viewfinder, revision) == g_tabInputs) return;
	g_tabInputs = std::tie(g_setting, g_gameLanguage, viewfinder, revision);
	const std::string state = TabStateJson();
	g_menu.bridge.SetAttributeString(g_menu.panel, g_symTabState, state.c_str());
	g_menu.bridge.RunScriptCached("$.MvmSettingsTab && $.MvmSettingsTab.onState && $.MvmSettingsTab.onState();", "mvm/settab.state");
}

} // namespace

void Localization_RunMainThreadFrame() {
	Keybinds_MainThreadFrame();
	Resolve();
	const bool loaded = IsLevelLoaded();
	const bool menuInteractive = !loaded || UiInputGate_PauseMenuOpen();
	unsigned char* menuPanel = AfxHookSource2_GetPanoramaMainMenuPanel();
	if (menuInteractive || !menuPanel || g_menu.panel != menuPanel || g_menu.pushedStamp != g_tableStamp)
		PumpContext(g_menu, menuPanel);
	PumpContext(g_hud, AfxHookSource2_GetPanoramaHudPanel());
	PumpRebuild();
	PumpSettingsTab(menuInteractive);
}

bool Localization_TakeUiEpoch(uint64_t& seen) {
	if (seen == g_publicEpoch) return false;
	const bool first = seen == 0;
	seen = g_publicEpoch;
	return !first;
}

const char* Localization_ActiveLanguage() { return g_active.c_str(); }

void Localization_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* arg = (argc >= 3) ? args->ArgV(2) : nullptr;
	if (!arg) {
		advancedfx::Message("%s language is \"%s\" (showing %s, CS2 runs in %s).\nusage: %s language <auto|id>\nids:",
			cmd, g_setting.c_str(), g_active.c_str(), g_gameLanguage.empty() ? "?" : g_gameLanguage.c_str(), cmd);
		for (const LocalizationLanguage& language : kLocalizationLanguages) advancedfx::Message(" %s", language.id);
		advancedfx::Message("\n");
		return;
	}
	std::string value;
	if (0 == _stricmp(arg, "auto")) value = "auto";
	else if (const LocalizationLanguage* language = LocalizationLanguage_Find(arg)) value = language->id;
	else {
		advancedfx::Warning("%s language: unknown \"%s\". Run \"%s language\" for the list.\n", cmd, arg, cmd);
		return;
	}
	FilmmakerSettings_SetUi(kSettingKey, value.c_str());
	Resolve();
	advancedfx::Message("mirv_filmmaker: language = %s (showing %s).\n", g_setting.c_str(), g_active.c_str());
}

} // namespace Filmmaker
