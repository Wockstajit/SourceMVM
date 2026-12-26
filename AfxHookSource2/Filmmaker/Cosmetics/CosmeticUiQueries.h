#pragma once

#include "EconExtrasMath.h"

#include <cstdint>
#include <cstring>
#include <string>

class CEntityInstance;

namespace Filmmaker {

// Cosmetics-side queries for the Camera Editor's CUSTOMIZE (LOADOUT) modal: live
// weapon/glove/agent econ reads for the spectated pawn, surfaced to Panorama as JSON.
// Lives in Cosmetics/ (moved from Panorama/CameraEditorCustomizeState) because these are
// pure entity/econ reads with no HUD/bridge involvement -- the Panorama side (see
// CameraEditorHud.cpp, which stays focused on Panorama build/teardown + per-frame state
// push) only calls them and pushes the JSON into the modal.

// The finish an econ item is drawn with: its item definition and paint kit, with the pattern seed
// and wear that place and age that paint.
struct EconFinish {
	int def = 0;
	int paintKit = 0;
	int seed = 0;
	float wear = 0.0f;
};

// The live finish of a weapon entity (carried, dropped, knife), and of the gloves a pawn wears.
// False when the item is unpainted or cannot be read.
bool ReadEconEntityFinish(CEntityInstance* entity, EconFinish& out);
bool ReadPawnGloveFinish(CEntityInstance* pawn, EconFinish& out);

// The stickers, charm, StatTrak count and name tag a weapon entity carries, painted or not.
// False when it carries none of them or cannot be read.
struct EconItemExtras {
	EconExtras extras;
	char nameTag[161] = "";
};
bool ReadEconEntityExtras(CEntityInstance* entity, EconItemExtras& out);

// Self-contained POD weapon & loadout snapshots for single-pass batch queries (CustomizeTarget).
struct CosmeticWeaponSnapshot {
	int entityIndex = -1;
	int defIndex = 0;
	int paintKit = 0;
	float wear = 0.0f;
	int64_t wearCenti = 0;
	uint64_t ownerXuid = 0;
	char ownerName[128] = "";

	bool operator==(const CosmeticWeaponSnapshot& o) const {
		return entityIndex == o.entityIndex && defIndex == o.defIndex
			&& paintKit == o.paintKit && wearCenti == o.wearCenti
			&& ownerXuid == o.ownerXuid && std::strcmp(ownerName, o.ownerName) == 0;
	}
	bool operator!=(const CosmeticWeaponSnapshot& o) const { return !(*this == o); }
};

struct CosmeticLoadoutSnapshot {
	bool valid = false;
	int pawnIndex = -1;
	int controllerIndex = -1;
	int team = 0;
	uint64_t steamId = 0;
	int activeWeaponIndex = -1;
	int activeWeaponDefIndex = 0;
	uint64_t activeWeaponOwnerXuid = 0;
	bool hasGloves = false;
	CosmeticWeaponSnapshot primary;
	CosmeticWeaponSnapshot secondary;
	CosmeticWeaponSnapshot knife;
	CosmeticWeaponSnapshot gloves;
	char name[128] = "";
	char activeWeaponOwnerName[128] = "";
	char agentModel[256] = "";

	bool HasGun() const { return primary.defIndex > 0 || secondary.defIndex > 0; }
	bool operator==(const CosmeticLoadoutSnapshot& o) const {
		return valid == o.valid && pawnIndex == o.pawnIndex
			&& controllerIndex == o.controllerIndex && team == o.team
			&& steamId == o.steamId && activeWeaponIndex == o.activeWeaponIndex
			&& activeWeaponDefIndex == o.activeWeaponDefIndex
			&& activeWeaponOwnerXuid == o.activeWeaponOwnerXuid
			&& hasGloves == o.hasGloves
			&& primary == o.primary && secondary == o.secondary
			&& knife == o.knife && gloves == o.gloves
			&& std::strcmp(name, o.name) == 0
			&& std::strcmp(activeWeaponOwnerName, o.activeWeaponOwnerName) == 0
			&& std::strcmp(agentModel, o.agentModel) == 0;
	}
	bool operator!=(const CosmeticLoadoutSnapshot& o) const { return !(*this == o); }
};

// Single-pass batch loadout query for `count` pawns: walks tracked weapons ONCE and player
// controllers ONCE instead of O(P * N) per-pawn entity scans.
void BuildCustomizeLoadoutsBatch(const int* pawnIndices, int count, CosmeticLoadoutSnapshot* out);

// Appends the exact JSON representation of a snapshot (or "null" if !snap.valid) directly to `out`.
void AppendCustomizeLoadoutJson(std::string& out, const CosmeticLoadoutSnapshot& snap);

// Appends a JSON-escaped string body (no surrounding quotes) directly to `out`.
void AppendCustomizeJsonEscaped(std::string& out, const char* value);

// pawnIndex -> full loadout JSON (weapons/gloves/agent model + active-weapon pickup info) for the
// CUSTOMIZE modal. Returns the literal string "null" if pawnIndex isn't a valid player pawn.
std::string BuildCustomizeTargetJson(int pawnIndex);

// A JSON string body (no quotes) for a demo-supplied name. CustomizeTarget.cpp writes its roster
// with it.
std::string CustomizeJsonEscape(const char* value);

// Zeroes every pawn's flashbang whiteout fields for this frame. Called per main-thread frame by
// CameraEditorHud while the Customize modal is open so the flash overlay never covers the modal.
void CustomizeSuppressFlashTick();

} // namespace Filmmaker
