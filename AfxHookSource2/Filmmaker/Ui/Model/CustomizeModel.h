#pragma once

// Camera › Customize player: what the Customize section reads. The demo's players (T and CT, alive or
// dead) with the loadout read off each one, which of them the edits go to, and the cosmetics catalog
// (every agent, weapon finish, knife and glove the generated catalog lists).
//
// Filled by Host/ModelCustomize.cpp in the game (Cosmetics/CustomizeTarget.h's roster and the generated
// Cosmetics/CosmeticsCatalog.inc, parsed once) and by UiMockupNative/standins/
// CustomizeStandin.cpp in the mockup.
//
// Engine-free.

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct CustomizeModel {
	// The five loadout slots, in the order the section lists them.
	enum Slot : int { Agent = 0, Primary, Secondary, Knife, Gloves, SlotCount };

	// One catalog row: ["AK-47 | Redline", "282", {color: rarColor(4), def: 7, paint: 282, ...}].
	struct Item {
		std::string name;        // "AK-47 | Redline", "Karambit | Doppler", "Balkan \xC2\xB7 Variant F"
		std::string value;       // the catalog's key: "282" (firearm paint), "507:417" (def:paint), a model path (agent)
		int def = 0;             // item definition index (0: none)
		int paint = 0;           // paint kit (0: the stock item)
		int tier = -1;           // CS2 rarity tier 0..7 (rarColor(N)); -1: the row has its own colour (the default agents)
		int team = 0;            // 0 any side, 2 T, 3 CT
		float wearMin = 0.0f;    // the finish's float cap
		float wearMax = 1.0f;
		std::string model;       // agents: the .vmdl path the "agent" command takes
		std::string img;         // the econ image, relative to panorama/images/ (the grid's thumbnail)
	};
	std::vector<Item> catalog[SlotCount];
	unsigned catalogRevision = 0;   // bumped when the catalog was (re)read

	// One weapon of a loadout (BuildCustomizeTargetJson's weapons.<slot>).
	struct Weapon {
		int entity = -1;
		int def = 0;             // 0: the slot is empty
		int paint = 0;
		float wear = 0.0f;
		bool pickup = false;     // the weapon belongs to another player (picked up)
		std::string ownerSteamId;
		std::string ownerName;
	};

	struct Player {
		int controller = -1;
		int pawn = -1;
		bool alive = true;
		int team = 0;            // 2 T, 3 CT
		std::string name;
		std::string key;         // "steam:<id>", "ctrl:<n>" (a bot), "pawn:<n>"
		std::string steamId;
		bool lastSeen = false;   // the loadout is the last one read while alive
		bool hasLoadout = false;
		Weapon weapons[SlotCount];   // Primary, Secondary, Knife, Gloves (Agent unused)
		std::string agentModel;
		int activeWeaponDef = 0;
		int activeWeaponIndex = -1;
		bool activeWeaponPickup = false;
		std::string activeOwnerSteamId;
		std::string activeOwnerName;
	};
	std::vector<Player> players;     // T first, then CT, each by name
	int target = -1;                 // controller whose loadout the edits go to (-1: nobody yet)
	int spectated = -1;              // controller CS2 is watching
	std::string source;              // "pick", "spectated", "last", "none"
	bool ogViewmodel = false;        // Bowie knife (def 514): hide left arm like classic viewmodel

	const Player* Target() const {
		for (const Player& p : players)
			if (p.controller == target) return &p;
		return nullptr;
	}
};

} // namespace Ui
} // namespace Filmmaker
