#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

// The stickers, charm and StatTrak count an econ item carries, decoded from its attributes.
// The attribute ids and which values are stored as raw integers come from the "attributes"
// section of the game's scripts/items/items_game.txt.

namespace Filmmaker {

constexpr int kEconStickerSlots = 6;

// Every value is optional: the has* flag is false when the item carries no such attribute.
struct EconValue {
	bool has = false;
	float value = 0.0f;
};

struct EconSticker {
	uint32_t kit = 0; // 0 = the slot is empty
	EconValue wear, scale, rotation; // rotation in degrees
	EconValue offsetX, offsetY;      // moved from the slot position, in sticker UV units
	bool hasSchema = false;
	uint32_t schema = 0;             // the weapon's slot position this sticker was placed from
};

struct EconCharm {
	uint32_t kit = 0; // 0 = no charm
	EconValue offsetX, offsetY, offsetZ; // position on the weapon model, in Source units
	bool hasSeed = false;
	uint32_t seed = 0;                   // the charm's pattern
	uint32_t sticker = 0;                // sticker kit inside a sticker slab charm, 0 = none
};

struct EconExtras {
	EconSticker stickers[kEconStickerSlots];
	EconCharm charm;
	bool hasStatTrak = false;
	uint32_t statTrak = 0;

	bool Empty() const {
		for (const EconSticker& sticker : stickers)
			if (sticker.kit) return false;
		return !charm.kit && !hasStatTrak;
	}
};

inline uint32_t EconRawInteger(float stored) {
	uint32_t raw = 0;
	std::memcpy(&raw, &stored, sizeof(raw));
	return raw;
}

// Records one attribute. A value that is already set is kept, so read the list that wins first.
inline void ApplyEconAttribute(EconExtras& out, int definition, float stored) {
	const uint32_t raw = EconRawInteger(stored);
	const auto number = [stored](EconValue& field) {
		if (!field.has && std::isfinite(stored)) field = { true, stored };
	};
	const auto integer = [raw](bool& has, uint32_t& field) {
		if (!has) { has = true; field = raw; }
	};
	const auto identifier = [raw](uint32_t& field) {
		if (!field) field = raw;
	};
	// Sticker slot n: id, wear, scale, rotation at 113 + 4n.
	if (definition >= 113 && definition < 113 + 4 * kEconStickerSlots) {
		EconSticker& sticker = out.stickers[(definition - 113) / 4];
		switch ((definition - 113) % 4) {
		case 0: identifier(sticker.kit); break;
		case 1: number(sticker.wear); break;
		case 2: number(sticker.scale); break;
		default: number(sticker.rotation); break;
		}
		return;
	}
	// Sticker slot n: offset x, y at 278 + 2n.
	if (definition >= 278 && definition < 278 + 2 * kEconStickerSlots) {
		EconSticker& sticker = out.stickers[(definition - 278) / 2];
		number((definition - 278) % 2 ? sticker.offsetY : sticker.offsetX);
		return;
	}
	if (definition >= 290 && definition < 290 + kEconStickerSlots) {
		EconSticker& sticker = out.stickers[definition - 290];
		integer(sticker.hasSchema, sticker.schema);
		return;
	}
	switch (definition) {
	case 80: integer(out.hasStatTrak, out.statTrak); break;
	case 299: identifier(out.charm.kit); break;
	case 300: number(out.charm.offsetX); break;
	case 301: number(out.charm.offsetY); break;
	case 302: number(out.charm.offsetZ); break;
	case 306: integer(out.charm.hasSeed, out.charm.seed); break;
	case 321: identifier(out.charm.sticker); break;
	default: break;
	}
}

} // namespace Filmmaker
