#pragma once

// The generated cosmetics catalog (Cosmetics/CosmeticsCatalog.inc, written by
// Python/cosmetics/generate_cosmetics_catalog.py): every agent, finish, knife and glove the
// Customize and Bots sections offer, as the JS object literal the generator emits. One copy is
// compiled into the DLL (CosmeticsCatalogText.cpp); the native UI parses it (Ui/Host/ModelCustomize.cpp,
// Ui/Host/ModelBots.cpp). Read-only, null-terminated, any thread.

#include <string>
#include <vector>

namespace Filmmaker {

const char* CosmeticsCatalog_Text();

enum class CosmeticCatalogSlot : int {
	Agent = 0,
	Primary = 1,
	Secondary = 2,
	Knife = 3,
	Gloves = 4,
	Count = 5
};

struct CosmeticCatalogEntry {
	std::string name;
	std::string value;
	int tier = -1;
	int def = 0;
	int paint = 0;
	float wearMin = 0.0f;
	float wearMax = 1.0f;
	int team = 0; // 0 = any, 2 = T, 3 = CT
	std::string model;
	std::string img;
};

// Single-parse, read-only entries decoded once from CosmeticsCatalog_Text() (no JsonParse,
// shared across Customize and Bots UI consumers). Safe from any thread.
const std::vector<CosmeticCatalogEntry>& CosmeticsCatalog_Entries(CosmeticCatalogSlot slot);

} // namespace Filmmaker
