// Fills Ui::ShellModel: what the shell's bars show from the engine, and whether the UI may draw.

#include "UiModelFill.h"

#include "../../Community/ToolVersion.h"
#include "../../Config/FilmmakerSettingsStore.h"
#include "../../Input/Keybinds.h"
#include "../../Localization/Localization.h"
#include "../../Movie/CameraBridge.h"
#include "../../Movie/GameHudView.h"
#include "../../Movie/HudBlackout.h"
#include "../../Movie/MovieMode.h"
#include "../../Platform/JsonParser.h"
#include "../../Render/RenderSessionDriver.h"
#include "../../../RenderSystemDX11Hooks.h"

#include "../../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../../../../Deps/release/prop/cs2/sdk_src/public/icvar.h"

#include <string>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {
namespace Ui {

namespace {

// A whole-number cvar the shell shows, looked up once and then read without a lookup per frame. SEH
// guarded like the other raw cvar reads (Cosmetics/CosmeticPaintKitBridge.cpp).
struct ShellCvar {
	const char* name;
	SOURCESDK::CS2::Cvar_s* cvar = nullptr;
	bool looked = false;
};

int ReadCvar(ShellCvar& c, int fallback) {
	if (!c.looked && SOURCESDK::CS2::g_pCVar) {
		c.looked = true;
		SOURCESDK::CS2::ConVarHandle handle = SOURCESDK::CS2::g_pCVar->FindConVar(c.name, false);
		if (handle.IsValid()) c.cvar = SOURCESDK::CS2::g_pCVar->GetCvar(handle.Get());
	}
	if (!c.cvar) return fallback;
	__try {
		switch (c.cvar->m_eVarType) {
		case SOURCESDK::CS2::EConVarType_Bool: return c.cvar->m_Value.m_bValue ? 1 : 0;
		case SOURCESDK::CS2::EConVarType_Int32: return c.cvar->m_Value.m_i32Value;
		case SOURCESDK::CS2::EConVarType_Float32: return (int)c.cvar->m_Value.m_flValue;
		default: return fallback;
		}
	} __except (1) {
		c.cvar = nullptr;
		return fallback;
	}
}

// The key bound to a recoil test shot, for the shell's texts, re-read when a binding changes.
void FillKeys(ShellModel& out) {
	static uint64_t s_revision = ~0ull;
	if (s_revision == Keybinds_Revision()) return;
	s_revision = Keybinds_Revision();
	JsonValue names;
	if (!JsonParse(Keybinds_NamesJson(), names)) return;
	const JsonValue* key = names.Find("recoil.test");
	if (key && !key->AsString().empty()) out.keyRecoilTest = key->AsString();
}

} // namespace

void FillShellModel(ShellModel& out) {
	bool demo = false;
	if (g_pEngineToClient)
		if (auto d = g_pEngineToClient->GetDemoFile()) demo = d->IsPlayingDemo() || d->IsDemoPaused();
	out.demoPlaying = demo;
	// The context and the live cursor are the host's (NativeUiHost.cpp sets them after the fill).
	const char* level = g_pEngineToClient ? g_pEngineToClient->GetLevelNameShort() : nullptr;
	if (out.map != (level ? level : "")) out.map = level ? level : "";
	// A render job hides the chrome; a screen recording would otherwise bake the UI into its frames.
	out.capturing = RenderSessionDriver_WantsChromeHidden() || AfxStreams_RecordingCapturesAfterUi();
	out.blackout = HudBlackout_Active();
	out.blackoutHint = HudBlackout_HintShowing();
	// True view is CS2's demo prediction: 0 off, 1 on, 2 on for a demo from another version too.
	static ShellCvar s_predict{ "cl_demo_predict" }, s_doa{ "cl_trueview_show_doa_predictions" };
	const int predict = ReadCvar(s_predict, 0);
	out.trueView = predict > 0;
	out.trueViewMismatch = predict >= 2;
	out.trueViewDoa = ReadCvar(s_doa, 0) != 0;
	out.xray = MovieModeRef().GetXray();
	out.freeCam = CameraBridge_GetFreeCamEnabled();
	out.freeCamSpeed = CameraBridge_GetFreeCamSpeed();

	switch (GameHudView_User()) {
	case GameHudView::HideAll: out.gameUi = ShellModel::GameUi::Hidden; break;
	case GameHudView::InGame: out.gameUi = ShellModel::GameUi::InGame; break;
	default: out.gameUi = ShellModel::GameUi::ShowAll; break;
	}

	double origin[3] = { 0, 0, 0 }, angles[3] = { 0, 0, 0 }, fov = 90.0;
	CameraBridge_GetCurrentCamera(origin, angles, fov);
	out.camX = (float)origin[0]; out.camY = (float)origin[1]; out.camZ = (float)origin[2];
	out.camPitch = (float)angles[0]; out.camYaw = (float)angles[1]; out.camRoll = (float)angles[2];
	out.camFov = (float)fov;

	if (out.configPresets != FilmmakerSettings_Presets()) out.configPresets = FilmmakerSettings_Presets();
	if (out.configPreset != FilmmakerSettings_Preset()) out.configPreset = FilmmakerSettings_Preset();
	FillKeys(out);

	const char* lang = Localization_ActiveLanguage();
	if (lang && out.language != lang) out.language = lang;
	if (out.version.empty()) out.version = ToolVersion_Label();
}

} // namespace Ui
} // namespace Filmmaker
