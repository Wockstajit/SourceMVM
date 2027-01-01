#pragma once

#include "Globals.h"
#include <atomic>
#include <unordered_map>
#include <windows.h>
#include "../Deps/release/Detours/src/detours.h"

void HookMirvCommands(HMODULE clientDll);

bool shouldGlowProjectile(const char* className, int team);

struct MirvGlow {
	enum NadeKind {
		Nade_Smokes = 0,
		Nade_Grenades,
		Nade_Flashbangs,
		Nade_Molotovs,
		Nade_Decoys,
		Nade_Count
	};

	std::unordered_map<uint64_t, bool> players;
	std::unordered_map<int32_t, bool> entities;

	// [nadeKind][0 = T, 1 = CT]; all enabled by default.
	bool nades[Nade_Count][2] = {
		{ true, true },
		{ true, true },
		{ true, true },
		{ true, true },
		{ true, true },
	};

	std::atomic<bool> anyNadeDisabled{ false };
	std::atomic<bool> hasAnyOverride{ false };

	void RefreshFlags() {
		bool nadeOff = false;
		for (int i = 0; i < Nade_Count; ++i) {
			if (!nades[i][0] || !nades[i][1]) {
				nadeOff = true;
				break;
			}
		}
		anyNadeDisabled.store(nadeOff, std::memory_order_relaxed);
		hasAnyOverride.store(nadeOff || !players.empty() || !entities.empty(), std::memory_order_relaxed);
	}
};

extern MirvGlow g_MirvGlow;

namespace Filmmaker {
// `mirv_fov` -- the CAMERA's field of view, i.e. the shot itself. Distinct from the viewmodel
// FOV the VIEWMODEL card carries, which only changes how the weapon is projected and leaves the
// framing alone. Off means the game's own FOV is used untouched. The stored value is whole
// degrees; the CONFIG slider and the settings file both round to that.
bool MirvFov_Enabled();
float MirvFov_Value();
void MirvFov_Set(bool enabled, float value);
// The game's own FOV is a weapon zoom (a scope): FOV overrides leave it alone, same rule as `mirv_fov`.
bool MirvFov_IsZoomedFov(float gameFov);
} // namespace Filmmaker
