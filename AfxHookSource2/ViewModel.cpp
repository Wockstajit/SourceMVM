#include "ViewModel.h"
#include "Globals.h"
#include "Filmmaker/Movie/ViewFx.h"
#include "Filmmaker/Movie/ViewFxVm.h"
#include "Filmmaker/Render/RenderSceneCapture.h"

#include <atomic>
#include <cstddef>
#include <windows.h>
#include "../Deps/release/Detours/src/detours.h"

namespace {
// Self-contained wall-clock seconds for the sway phase clock -- deliberately NOT tied to
// g_MirvTime (demo time), so idle sway keeps animating the same way whether the demo is
// playing or paused, matching the free-cam wall-clock trick main.cpp's view-setup trampoline
// already uses for the same reason. Same QueryPerformanceCounter pattern, kept local since
// this is the only place in this file that needs a clock.
float WallClockSeconds() {
	static LARGE_INTEGER s_freq = {};
	static LARGE_INTEGER s_start = {};
	if (s_freq.QuadPart == 0) {
		QueryPerformanceFrequency(&s_freq);
		QueryPerformanceCounter(&s_start);
	}
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	return (float)((double)(now.QuadPart - s_start.QuadPart) / (double)s_freq.QuadPart);
}
} // namespace

struct MirvViewmodel 
{
	std::atomic<bool> enabled{ false };
	bool hooked = false;
	std::atomic<bool> leftHandedValue{ false };
	std::atomic<float> offsetX{ 0.0f }, offsetY{ 0.0f }, offsetZ{ 0.0f };
	std::atomic<float> fovValue{ 68.0f };
	std::atomic<bool> enabledX{ false }, enabledY{ false }, enabledZ{ false }, enabledFOV{ false }, enabledLeftHanded{ false };

	// What one `set` call says about a single field.
	//
	// The enable flags used to be assigned UNCONDITIONALLY from the supplied-ness of each
	// argument, so `*` meant "leave the VALUE alone" but also "turn this axis OFF" -- which made
	// the retained value dead, and made `set 2 * * * *` followed by `set * 3 * * *` silently
	// revert the X the user had just placed. That is exactly the traffic a per-axis slider
	// generates (each drag sends its own axis and `*` for the rest), so the obvious UI on top of
	// this command could only ever move one axis at a time.
	//
	// Now: `*` leaves a field completely alone (value AND enable), a number takes the axis over,
	// and `-` hands it back to the engine -- so nothing that used to be expressible was lost.
	enum class Field { Leave, Assign, Release };

	static void applyFloat(Field f, float in, std::atomic<float>& value, std::atomic<bool>& enabled)
	{
		if (Field::Assign == f) { value.store(in, std::memory_order_relaxed); enabled.store(true, std::memory_order_release); }
		else if (Field::Release == f) enabled.store(false, std::memory_order_release);
	}

	// Readback tag for the console: whether THIS field is currently overridden by us. A per-axis
	// slider has to restore its own on/off state, and the value alone cannot say whether it is
	// live or merely the last thing that was typed.
	static const char* Own(bool enabled) { return enabled ? "[ours]" : "[engine]"; }

	static void applyBool(Field f, bool in, std::atomic<bool>& value, std::atomic<bool>& enabled)
	{
		if (Field::Assign == f) { value.store(in, std::memory_order_relaxed); enabled.store(true, std::memory_order_release); }
		else if (Field::Release == f) enabled.store(false, std::memory_order_release);
	}

	void setViewmodel
	(
		float x, float y, float z, float pFov, bool leftHanded,
		Field fX, Field fY, Field fZ, Field fFOV, Field fLeftHanded
	)
	{
		applyFloat(fX, x, offsetX, enabledX);
		applyFloat(fY, y, offsetY, enabledY);
		applyFloat(fZ, z, offsetZ, enabledZ);
		applyFloat(fFOV, pFov, fovValue, enabledFOV);
		applyBool(fLeftHanded, leftHanded, leftHandedValue, enabledLeftHanded);
	};
} g_MirvViewmodel;

typedef void(__fastcall *g_OriginalViewmodelFunc_t)(void* param_1, float* pViewmodelOffsets, float* pFov);
g_OriginalViewmodelFunc_t g_OriginalViewmodelFunc = nullptr;

void __fastcall setViewmodel(void* param_1, float* pViewmodelOffsets, float* pFov)
{
    g_OriginalViewmodelFunc(param_1, pViewmodelOffsets, pFov);

    if (g_MirvViewmodel.enabled.load(std::memory_order_acquire)) {
        if (pViewmodelOffsets != nullptr) {
            if (g_MirvViewmodel.enabledX.load(std::memory_order_acquire)) pViewmodelOffsets[0] = g_MirvViewmodel.offsetX.load(std::memory_order_relaxed); // x
            if (g_MirvViewmodel.enabledY.load(std::memory_order_acquire)) pViewmodelOffsets[1] = g_MirvViewmodel.offsetY.load(std::memory_order_relaxed); // y
            if (g_MirvViewmodel.enabledZ.load(std::memory_order_acquire)) pViewmodelOffsets[2] = g_MirvViewmodel.offsetZ.load(std::memory_order_relaxed); // z
        }
        if (pFov != nullptr && g_MirvViewmodel.enabledFOV.load(std::memory_order_acquire)) {
            pFov[0] = g_MirvViewmodel.fovValue.load(std::memory_order_relaxed);
        }
    }

    // ViewFx viewmodel modifiers: ADD on top of whichever offset is already in the buffer --
    // the engine's own default, or the static override just above -- so they compose with
    // mirv_viewmodel instead of fighting it. Skip WallClockSeconds() (QPC) and redundant
    // buffer writes when every ViewFx modifier is disabled.
    if (pViewmodelOffsets != nullptr) {
        auto& viewFx = Filmmaker::ViewFxRef();
        const bool swayOn = viewFx.WeaponSway().Enabled();
        const bool floatOn = viewFx.WeaponFloat().Enabled();
        const bool deadzoneOn = viewFx.DeadzoneAim().Enabled();
        static bool s_wasSwayOn = false;
        if (swayOn || floatOn || deadzoneOn || s_wasSwayOn) {
            float dx = 0.0f, dy = 0.0f, dz = 0.0f;
            if (swayOn || floatOn || s_wasSwayOn) {
                viewFx.SwayOffset(swayOn ? WallClockSeconds() : 0.0f, dx, dy, dz);
            }
            if (deadzoneOn) {
                float dzX = 0.0f, dzY = 0.0f, dzZ = 0.0f;
                viewFx.DeadzoneViewmodelShift(dzX, dzY, dzZ);
                dx += dzX;
                dy += dzY;
                dz += dzZ;
            }
            if (dx != 0.0f || dy != 0.0f || dz != 0.0f) {
                pViewmodelOffsets[0] += dx;
                pViewmodelOffsets[1] += dy;
                pViewmodelOffsets[2] += dz;
            }
            s_wasSwayOn = swayOn;
        }
    }

    // ViewFxVm write-site 1 (helper-post): we are INSIDE CS2's viewmodel calc right now.
    Filmmaker::ViewFxVm_OnViewmodelCalc();
    Filmmaker::RenderSceneCapture_ViewmodelProjection(pViewmodelOffsets, pFov);
};

typedef bool(__fastcall *g_OriginalHandFunc_t)(int64_t param_1);
g_OriginalHandFunc_t g_OriginalHandFunc = nullptr;

bool __fastcall setHand(int64_t param_1)
{
	bool res = g_OriginalHandFunc(param_1);

	if (g_MirvViewmodel.enabled.load(std::memory_order_acquire)
		&& g_MirvViewmodel.enabledLeftHanded.load(std::memory_order_acquire)) {
		res = g_MirvViewmodel.leftHandedValue.load(std::memory_order_relaxed);
	}
	Filmmaker::RenderSceneCapture_ViewmodelHand(res);

	return res;
};

void HookViewmodel(HMODULE clientDll)
{
	if (g_MirvViewmodel.hooked) return;

	// This function references the cvars viewmodel_offset_x, viewmodel_offset_y, viewmodel_offset_z, viewmodel_offset_fov (usually 3rd reference).
	// can be also found with 00 00 88 42 (68.0 in float), which is max limit for fov
	// there are 2 similiar functions, make sure to test if it breakes again to not confuse them:
	// the right one takes (this, float* offsets, float* fov), copies the per-player offsets stored on
	// `this` when present and only falls back to the cvars otherwise. The other one takes
	// (float* offsets, float* fov, bool) and reads only the cvars.
	// 2026-11-20 build: client.dll+0x8cafa0; the function that calls it at +0x10c5320 calls the hand
	// function right after it, at +0x10c5328.
	size_t viewmodelAddr = getAddress(clientDll, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 49 8B E8 48 8B F2 48 8B F9 E8 ?? ?? ?? ?? 48 8B D8 48 85 C0 74 ?? 48 8B 00 48 8B CB FF 90");
	if (0 == viewmodelAddr) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));	//TODO
		return;
	}
	// vtable byte offset 0xac8 for "C_CSGO_TeamPreviewModel" class (4th from end.).
	// This function is called right after the first call to viewmodelAddr function.
	size_t handAddr = getAddress(clientDll, "40 53 48 83 EC ?? 80 B9 ?? ?? ?? ?? ?? 48 8B D9 0F 84 ?? ?? ?? ?? 48 8B 89 ?? ?? ?? ?? 48 85 C9 75");
	if (0 == handAddr) {
		ErrorBox(MkErrStr(__FILE__, __LINE__));	
		return;
	}

    g_OriginalViewmodelFunc = (g_OriginalViewmodelFunc_t)(viewmodelAddr);
	g_OriginalHandFunc = (g_OriginalHandFunc_t)(handAddr);

	// Share the (pre-detour) helper address so ViewFxVm's site 4 can locate + detour its CALLER
	// (CS2's CalcViewModelView) -- Detours patches the function body, not call sites, so scanning
	// for E8 calls to this address keeps working after the detour below.
	Filmmaker::ViewFxVm_NoteViewmodelHelper(viewmodelAddr);

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    DetourAttach(&(PVOID&)g_OriginalViewmodelFunc, setViewmodel);
	DetourAttach(&(PVOID&)g_OriginalHandFunc, setHand);

	if(NO_ERROR != DetourTransactionCommit()) {
		ErrorBox("Failed to detour Viewmodel functions.");
		return;
	};

	g_MirvViewmodel.hooked = true;
};

void ViewModel_Console(advancedfx::ICommandArgs* args)
{
	int argc = args->ArgC();
	const auto cmd = args->ArgV(0);

	if (argc > 1) {
		char const* subcmd = args->ArgV(1);
		if (0 == _stricmp("enabled", subcmd) ) {
			if (3 == argc) {
				g_MirvViewmodel.enabled = 0 != atoi(args->ArgV(2));
				return;
			};
			advancedfx::Message(
				"%s enabled 0|1 - enable (1) / disable (0) custom viewmodel.\n"
				"Current value: %s\n"
				, cmd
				, g_MirvViewmodel.enabled ? "1 (enabled)" : "0 (disabled)"
			);
		} else
		if (0 == _stricmp("reset", subcmd)) {
			Filmmaker::Viewmodel_Reset();
			advancedfx::Message("Viewmodel reset: every player keeps the viewmodel the game built for them.\n");
			return;
		} else
		if (0 == _stricmp("set", subcmd)) {
			if (argc == 7) {
				auto field = [](const char* a) {
					if (0 == strcmp("*", a)) return MirvViewmodel::Field::Leave;
					if (0 == strcmp("-", a)) return MirvViewmodel::Field::Release;
					return MirvViewmodel::Field::Assign;
				};
				g_MirvViewmodel.setViewmodel(
					(float)atof(args->ArgV(2)),
					(float)atof(args->ArgV(3)),
					(float)atof(args->ArgV(4)),
					(float)atof(args->ArgV(5)),
					atoi(args->ArgV(6)) == 0 ? false : true,
					field(args->ArgV(2)),
					field(args->ArgV(3)),
					field(args->ArgV(4)),
					field(args->ArgV(5)),
					field(args->ArgV(6))
				);
				return;
			};
			advancedfx::Message(
				"%s set <OffsetX|*|-> <OffsetY|*|-> <OffsetZ|*|-> <FOV|*|-> <Hand|*|->\n"
				"Set viewmodel. * leaves a field exactly as it is; - hands it back to the engine.\n"
				"Hand: 0 = Right Handed, 1 = Left Handed\n"
				"Current value: OffsetX: %.1f %s, OffsetY: %.1f %s, OffsetZ: %.1f %s, FOV: %.1f %s, Hand: %i %s\n"
				"Example:\n"
				"%s set 2 2.5 -2 68 0\n"
				, cmd
				, g_MirvViewmodel.offsetX.load(std::memory_order_relaxed), MirvViewmodel::Own(g_MirvViewmodel.enabledX.load(std::memory_order_relaxed))
				, g_MirvViewmodel.offsetY.load(std::memory_order_relaxed), MirvViewmodel::Own(g_MirvViewmodel.enabledY.load(std::memory_order_relaxed))
				, g_MirvViewmodel.offsetZ.load(std::memory_order_relaxed), MirvViewmodel::Own(g_MirvViewmodel.enabledZ.load(std::memory_order_relaxed))
				, g_MirvViewmodel.fovValue.load(std::memory_order_relaxed), MirvViewmodel::Own(g_MirvViewmodel.enabledFOV.load(std::memory_order_relaxed))
				, (int)g_MirvViewmodel.leftHandedValue.load(std::memory_order_relaxed), MirvViewmodel::Own(g_MirvViewmodel.enabledLeftHanded.load(std::memory_order_relaxed))
				, cmd
			);
		};
	} else {
		advancedfx::Message(
			"%s enabled <0|1> - enable (1) / disable (0) custom viewmodel\n"
			"%s reset - hand every field back to the engine (per-player viewmodels)\n"
			"%s set <OffsetX|*|-> <OffsetY|*|-> <OffsetZ|*|-> <FOV|*|-> <Hand|*|->\n"
			"Set viewmodel. * leaves a field exactly as it is -- value AND whether we own it;\n"
			"- hands that field back to the engine. A per-axis slider can therefore send its\n"
			"own axis and * for the rest without disturbing the others.\n"
			"Hand: 0 = Right Handed, 1 = Left Handed\n"
			"\n"
			"Example 1 - set custom viewmodel\n"
			"%s set 2 2.5 -2 68 0\n"
			"%s enabled 1\n"
			"\n"
			"Example 2 - set custom viewmodel partially\n"
			"%s set 2 2.5 -2 68 *\n"
			"%s enabled 1\n"
			"Note the * in the end: that field is left exactly as it is -- engine-controlled,\n"
			"unless an earlier set took it over. Use - to hand a field back to the engine.\n"
			, cmd, cmd, cmd, cmd, cmd, cmd, cmd
		);
	};
};

CON_COMMAND(mirv_viewmodel, "Set custom viewmodel")
{
	ViewModel_Console(args);
};

namespace Filmmaker {

ViewmodelState Viewmodel_State()
{
	ViewmodelState s;
	s.universal = g_MirvViewmodel.enabled;
	s.offsetX = g_MirvViewmodel.offsetX;
	s.offsetY = g_MirvViewmodel.offsetY;
	s.offsetZ = g_MirvViewmodel.offsetZ;
	s.fov = g_MirvViewmodel.fovValue;
	s.leftHanded = g_MirvViewmodel.leftHandedValue;
	s.ownX = g_MirvViewmodel.enabledX;
	s.ownY = g_MirvViewmodel.enabledY;
	s.ownZ = g_MirvViewmodel.enabledZ;
	s.ownFov = g_MirvViewmodel.enabledFOV;
	s.ownLeftHanded = g_MirvViewmodel.enabledLeftHanded;
	return s;
}

void Viewmodel_SetUniversal(bool universal)
{
	g_MirvViewmodel.enabled = universal;
}

void Viewmodel_Assign(ViewmodelField field, float value)
{
	switch (field) {
	case ViewmodelField::OffsetX: g_MirvViewmodel.offsetX = value; g_MirvViewmodel.enabledX = true; break;
	case ViewmodelField::OffsetY: g_MirvViewmodel.offsetY = value; g_MirvViewmodel.enabledY = true; break;
	case ViewmodelField::OffsetZ: g_MirvViewmodel.offsetZ = value; g_MirvViewmodel.enabledZ = true; break;
	case ViewmodelField::Fov: g_MirvViewmodel.fovValue = value; g_MirvViewmodel.enabledFOV = true; break;
	case ViewmodelField::LeftHanded: g_MirvViewmodel.leftHandedValue = value != 0; g_MirvViewmodel.enabledLeftHanded = true; break;
	}
}

void Viewmodel_Release(ViewmodelField field)
{
	switch (field) {
	case ViewmodelField::OffsetX: g_MirvViewmodel.enabledX = false; break;
	case ViewmodelField::OffsetY: g_MirvViewmodel.enabledY = false; break;
	case ViewmodelField::OffsetZ: g_MirvViewmodel.enabledZ = false; break;
	case ViewmodelField::Fov: g_MirvViewmodel.enabledFOV = false; break;
	case ViewmodelField::LeftHanded: g_MirvViewmodel.enabledLeftHanded = false; break;
	}
}

bool Viewmodel_IsDefault()
{
	// Default is "the game's own viewmodel, per player". Retained values behind a released field
	// do not count as a change: nothing about them reaches the frame.
	return !g_MirvViewmodel.enabled && !g_MirvViewmodel.enabledX && !g_MirvViewmodel.enabledY &&
		!g_MirvViewmodel.enabledZ && !g_MirvViewmodel.enabledFOV && !g_MirvViewmodel.enabledLeftHanded;
}

void Viewmodel_Reset()
{
	g_MirvViewmodel.enabled.store(false, std::memory_order_release);
	g_MirvViewmodel.enabledX.store(false, std::memory_order_release);
	g_MirvViewmodel.enabledY.store(false, std::memory_order_release);
	g_MirvViewmodel.enabledZ.store(false, std::memory_order_release);
	g_MirvViewmodel.enabledFOV.store(false, std::memory_order_release);
	g_MirvViewmodel.enabledLeftHanded.store(false, std::memory_order_release);
	g_MirvViewmodel.offsetX.store(0.0f, std::memory_order_relaxed);
	g_MirvViewmodel.offsetY.store(0.0f, std::memory_order_relaxed);
	g_MirvViewmodel.offsetZ.store(0.0f, std::memory_order_relaxed);
	g_MirvViewmodel.fovValue.store(68.0f, std::memory_order_relaxed);
	g_MirvViewmodel.leftHandedValue.store(false, std::memory_order_relaxed);
}

} // namespace Filmmaker
