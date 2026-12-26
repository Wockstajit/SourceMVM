#pragma once

#include "EconExtrasMath.h"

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
