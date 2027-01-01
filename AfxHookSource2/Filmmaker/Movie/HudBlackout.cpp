#include "HudBlackout.h"

#include "../../WrpConsole.h"
#include "../../../Shared/AfxConsole.h"

#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/icvar.h" // read/restore the crosshair convar

#include <atomic>
#include <cstring>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

std::atomic<bool> g_active{ false };
std::atomic<unsigned long long> g_since{ 0 }; // GetTickCount64 when it was turned on

// A PAUSED demo is still an active demo. IsPlayingDemo() alone flips false on pause, and pausing
// to compose a shot is exactly when a clean screen is wanted -- reading it that way would drop the
// blackout at the worst possible moment.
bool DemoIsLoaded() {
	if (!g_pEngineToClient) return false;
	if (auto pDemo = g_pEngineToClient->GetDemoFile())
		return pDemo->IsPlayingDemo() || pDemo->IsDemoPaused();
	return false;
}

// THE CROSSHAIR IS NOT A PANORAMA PANEL. Hiding the HUD panels leaves it drawn, and a crosshair
// sitting in the middle of an otherwise clean frame is exactly the thing F8 is meant to remove.
// It is a convar, so it is saved and put back rather than assumed to have been on: someone who
// directs with `crosshair 0` must not have it switched ON by turning a blackout off.
bool g_crosshairSaved = false;
bool g_crosshairWasOn = true;

void ExecClientCmd(const char* cmd) {
	if (g_pEngineToClient)
		g_pEngineToClient->ExecuteClientCmd(0, cmd, true);
}

bool ReadCrosshairOn() {
	using namespace SOURCESDK::CS2;
	if (!g_pCVar) return true;
	static ConVarHandle s_handle;
	if (!s_handle.IsValid()) {
		s_handle = g_pCVar->FindConVar("crosshair", false);
		if (!s_handle.IsValid()) return true;
	}
	Cvar_s* cvar = g_pCVar->GetCvar(s_handle.Get());
	if (!cvar) return true;
	return cvar->m_Value.m_bValue;
}

// Called on the ON and OFF edges only -- never per frame. Writing a convar every frame would
// fight anyone changing it and spam the console.
void ApplyCrosshair(bool blackedOut) {
	if (blackedOut) {
		if (!g_crosshairSaved) {
			g_crosshairWasOn = ReadCrosshairOn();
			g_crosshairSaved = true;
		}
		if (ReadCrosshairOn())
			ExecClientCmd("crosshair 0");
	} else if (g_crosshairSaved) {
		g_crosshairSaved = false;
		if (ReadCrosshairOn() != g_crosshairWasOn)
			ExecClientCmd(g_crosshairWasOn ? "crosshair 1" : "crosshair 0");
	}
}

} // namespace

bool HudBlackout_Active() { return g_active.load(std::memory_order_relaxed); }

bool HudBlackout_HintShowing() {
	return HudBlackout_Active() && GetTickCount64() - g_since.load(std::memory_order_relaxed) < 3000;
}

void HudBlackout_Set(bool on) {
	if (on && !HudBlackout_Active()) g_since.store(GetTickCount64(), std::memory_order_relaxed);
	const bool was = g_active.exchange(on, std::memory_order_relaxed);
	if (was != on) ApplyCrosshair(on);
}

void HudBlackout_Toggle() { HudBlackout_Set(!HudBlackout_Active()); }

int HudBlackout_ForceDrawSetting(const char* cvarName) {
	using namespace SOURCESDK::CS2;
	if (!g_pCVar || !cvarName || !*cvarName) return 0;

	struct CachedHandle {
		char name[64]{};
		ConVarHandle handle;
	};
	static CachedHandle s_cache[8]{};
	static int s_cacheCount = 0;

	ConVarHandle handle;
	bool found = false;
	for (int i = 0; i < s_cacheCount; ++i) {
		if (0 == std::strcmp(s_cache[i].name, cvarName)) {
			if (!s_cache[i].handle.IsValid())
				s_cache[i].handle = g_pCVar->FindConVar(cvarName, false);
			handle = s_cache[i].handle;
			found = true;
			break;
		}
	}
	if (!found) {
		handle = g_pCVar->FindConVar(cvarName, false);
		if (handle.IsValid() && s_cacheCount < (int)(sizeof(s_cache) / sizeof(s_cache[0]))) {
			const size_t len = std::strlen(cvarName);
			if (len < sizeof(s_cache[0].name)) {
				auto& slot = s_cache[s_cacheCount++];
				std::memcpy(slot.name, cvarName, len + 1);
				slot.handle = handle;
			}
		}
	}
	if (!handle.IsValid()) return 0;
	Cvar_s* cvar = g_pCVar->GetCvar(handle.Get());
	if (!cvar) return 0;
	switch (cvar->m_eVarType) {
	case EConVarType_Bool: return cvar->m_Value.m_bValue ? 1 : 0;
	case EConVarType_Int16: return cvar->m_Value.m_i16Value;
	case EConVarType_Int32: return cvar->m_Value.m_i32Value;
	case EConVarType_Int64: return (int)cvar->m_Value.m_i64Value;
	case EConVarType_Float32: return (int)cvar->m_Value.m_flValue;
	default: return 0;
	}
}

void HudBlackout_RunFrame() {
	// Never let a blackout outlive the demo it was turned on in. The toggle that clears it is
	// itself one of the things it hides, so a blackout stuck on in the main menu would look like
	// the UI had simply broken.
	if (g_active.load(std::memory_order_relaxed) && !DemoIsLoaded())
		HudBlackout_Set(false); // through Set so the crosshair is restored too
}

void HudBlackout_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* action = (argc >= 3) ? args->ArgV(2) : "toggle";

	if (0 == _stricmp(action, "status")) {
		advancedfx::Message("%s hud: screen is %s.\n", cmd,
			HudBlackout_Active() ? "BLACKED OUT (F8 restores it)" : "showing all UI");
		return;
	}
	if (0 == _stricmp(action, "on") || 0 == _stricmp(action, "1")) HudBlackout_Set(true);
	else if (0 == _stricmp(action, "off") || 0 == _stricmp(action, "0")) HudBlackout_Set(false);
	else if (0 == _stricmp(action, "toggle")) HudBlackout_Toggle();
	else {
		advancedfx::Warning("usage: %s hud [on|off|toggle|status]\n", cmd);
		return;
	}
	advancedfx::Message("%s hud: %s.\n", cmd,
		HudBlackout_Active()
			? "screen cleared -- every overlay hidden (F8 restores)"
			: "UI restored");
}

} // namespace Filmmaker
