#include "VideoSettingsResolution.h"

#include "PanoramaBridge.h"
#include "VideoSettingsResolutionJs.h"
#include "../Config/FilmmakerSettingsStore.h"
#include "../Localization/Localization.h"
#include "../../UiInputGate.h"
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <cstdint>
#include <cstring>
#include <string>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {
namespace {

constexpr unsigned kProbeEveryFrames = 180;

PanoramaBridge g_bridge;
void* g_context = nullptr;
unsigned g_refreshFrames = 0;
short g_symPresent = -1;
short g_symPresets = -1;
uint64_t g_lastUiRev = UINT64_MAX;
uint64_t g_lastUiEpoch = 0;
std::string g_lastSaved;

bool IsLevelLoaded() {
	const char* level = g_pEngineToClient ? g_pEngineToClient->GetLevelNameShort() : nullptr;
	return level && level[0] && std::strcmp(level, "<empty>") != 0;
}

} // namespace

void VideoSettingsResolution_RunMainThreadFrame() {
	const bool loaded = IsLevelLoaded();
	const bool menuInteractive = !loaded || UiInputGate_PauseMenuOpen();
	if (!menuInteractive && g_context != nullptr)
		return;

	g_bridge.Init();
	void* context = g_bridge.ContextPanel();
	if (!context || !g_bridge.CanRunScript()) {
		g_context = nullptr;
		g_refreshFrames = 0;
		return;
	}

	const bool contextChanged = context != g_context;
	const bool epochChanged = Localization_TakeUiEpoch(g_lastUiEpoch);
	if (!menuInteractive && !contextChanged && !epochChanged)
		return;

	g_context = context;
	++g_refreshFrames;

	if (g_symPresent < 0) {
		g_symPresent = g_bridge.MakeSymbol("mvmvidres");
		g_symPresets = g_bridge.MakeSymbol("mvmvidrespresets");
	}

	// Lightweight cached existence probe instead of unconditionally recompiling 32.4 KB of JS
	// every 120 frames. Full script runs only on context creation, language change, or reload.
	bool needInject = contextChanged || epochChanged;
	if (!needInject && (g_refreshFrames % kProbeEveryFrames) == 0) {
		static const char* const kProbeJs =
			"(function(){var p=$.GetContextPanel();"
			"var r=$.MvmResolutionSettings;"
			"var rev=($.MvmI18n&&$.MvmI18n.rev)||0;"
			"p.SetAttributeString('mvmvidres',(r&&r.version===3&&r.rev===rev)?'1':'0');})();";
		if (g_bridge.RunScriptCached(kProbeJs, "mvm/vidres.probe")) {
			const char* present = g_bridge.GetAttributeCString(context, g_symPresent, "");
			needInject = (std::strcmp(present, "1") != 0);
		}
	}

	if (needInject) {
		if (!g_bridge.RunScript(kVideoSettingsResolutionJs))
			return;
	}

	const uint64_t uiRev = FilmmakerSettings_UiRevision();
	if (!needInject && uiRev == g_lastUiRev)
		return;
	g_lastUiRev = uiRev;
	const std::string saved = FilmmakerSettings_UiString("video.customResolutions", "");
	if (!needInject && saved == g_lastSaved)
		return;
	g_lastSaved = saved;
	g_bridge.SetAttributeString(context, g_symPresets, saved.c_str());
	g_bridge.RunScriptCached(
		"$.MvmResolutionSettings && $.MvmResolutionSettings.onPresets && $.MvmResolutionSettings.onPresets();",
		"mvm/vidres.presets");
}

} // namespace Filmmaker
