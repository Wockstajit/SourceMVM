// Fills Ui::ShellModel: what the shell's bars show from the engine, and whether the UI may draw.

#include "UiModelFill.h"

#include "../../Community/ToolVersion.h"
#include "../../Localization/Localization.h"
#include "../../Movie/CameraBridge.h"
#include "../../Movie/GameHudView.h"
#include "../../Movie/HudBlackout.h"
#include "../../Movie/MovieMode.h"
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

// cl_demo_predict (the "True view" switch the shell toggles), read without a lookup per frame. SEH
// guarded like the other raw cvar reads (Cosmetics/CosmeticPaintKitBridge.cpp).
bool ReadDemoPredict(bool fallback) {
	static SOURCESDK::CS2::Cvar_s* s_cvar = nullptr;
	static bool s_looked = false;
	if (!s_looked && SOURCESDK::CS2::g_pCVar) {
		s_looked = true;
		SOURCESDK::CS2::ConVarHandle handle = SOURCESDK::CS2::g_pCVar->FindConVar("cl_demo_predict", false);
		if (handle.IsValid()) s_cvar = SOURCESDK::CS2::g_pCVar->GetCvar(handle.Get());
	}
	if (!s_cvar) return fallback;
	__try {
		switch (s_cvar->m_eVarType) {
		case SOURCESDK::CS2::EConVarType_Bool: return s_cvar->m_Value.m_bValue;
		case SOURCESDK::CS2::EConVarType_Int32: return s_cvar->m_Value.m_i32Value != 0;
		case SOURCESDK::CS2::EConVarType_Float32: return s_cvar->m_Value.m_flValue != 0.0f;
		default: return fallback;
		}
	} __except (1) {
		s_cvar = nullptr;
		return fallback;
	}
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
	out.trueView = ReadDemoPredict(out.trueView);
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

	const char* lang = Localization_ActiveLanguage();
	if (lang && out.language != lang) out.language = lang;
	if (out.version.empty()) out.version = ToolVersion_Label();
}

} // namespace Ui
} // namespace Filmmaker
