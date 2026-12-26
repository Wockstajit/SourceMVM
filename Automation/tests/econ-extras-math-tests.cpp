// The econ attribute decoder behind the Blender take's stickers, charms and StatTrak count.
// The attribute values below are the ones a CS2 demo records.

#include "../../AfxHookSource2/Filmmaker/Cosmetics/EconExtrasMath.h"

#include <cstdio>
#include <limits>

using namespace Filmmaker;

static int g_failures = 0;
#define CHECK(cond)                                                     \
	do {                                                                \
		if (!(cond)) {                                                  \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			++g_failures;                                               \
		}                                                               \
	} while (0)

// Ids, seeds and counts reach the client as integer bits inside the attribute's float.
static float Stored(uint32_t raw) {
	float value = 0.0f;
	std::memcpy(&value, &raw, sizeof(value));
	return value;
}

static void TestStickers() {
	EconExtras extras;
	CHECK(extras.Empty());
	ApplyEconAttribute(extras, 113, Stored(8542));
	ApplyEconAttribute(extras, 114, 0.55f);
	ApplyEconAttribute(extras, 116, -39.0f);
	ApplyEconAttribute(extras, 278, -0.060444325f);
	ApplyEconAttribute(extras, 279, 0.004922658f);
	ApplyEconAttribute(extras, 290, Stored(1));
	ApplyEconAttribute(extras, 129, Stored(3950));
	ApplyEconAttribute(extras, 294, Stored(0));
	CHECK(!extras.Empty());
	const EconSticker& first = extras.stickers[0];
	CHECK(first.kit == 8542);
	CHECK(first.wear.has && first.wear.value == 0.55f);
	CHECK(!first.scale.has);
	CHECK(first.rotation.has && first.rotation.value == -39.0f);
	CHECK(first.offsetX.has && first.offsetX.value == -0.060444325f);
	CHECK(first.offsetY.has && first.offsetY.value == 0.004922658f);
	CHECK(first.hasSchema && first.schema == 1);
	const EconSticker& last = extras.stickers[4];
	CHECK(last.kit == 3950);
	CHECK(!last.wear.has && !last.offsetX.has);
	CHECK(last.hasSchema && last.schema == 0); // position 0 is a recorded value, not an absent one
	CHECK(extras.stickers[1].kit == 0);
}

static void TestCharmAndStatTrak() {
	EconExtras extras;
	ApplyEconAttribute(extras, 299, Stored(71));
	ApplyEconAttribute(extras, 300, 18.024086f);
	ApplyEconAttribute(extras, 301, 0.7418252f);
	ApplyEconAttribute(extras, 302, 3.9846318f);
	ApplyEconAttribute(extras, 306, Stored(88420));
	ApplyEconAttribute(extras, 80, Stored(132));
	CHECK(extras.charm.kit == 71);
	CHECK(extras.charm.offsetX.value == 18.024086f && extras.charm.offsetZ.value == 3.9846318f);
	CHECK(extras.charm.hasSeed && extras.charm.seed == 88420);
	CHECK(extras.charm.sticker == 0);
	CHECK(extras.hasStatTrak && extras.statTrak == 132);
}

// A list read second never replaces what the first one recorded.
static void TestFirstListWins() {
	EconExtras extras;
	ApplyEconAttribute(extras, 80, Stored(0));
	ApplyEconAttribute(extras, 80, Stored(500));
	ApplyEconAttribute(extras, 117, Stored(12));
	ApplyEconAttribute(extras, 117, Stored(99));
	ApplyEconAttribute(extras, 118, 0.25f);
	ApplyEconAttribute(extras, 118, 0.75f);
	CHECK(extras.hasStatTrak && extras.statTrak == 0);
	CHECK(extras.stickers[1].kit == 12);
	CHECK(extras.stickers[1].wear.value == 0.25f);
}

static void TestUnrelatedAndInvalid() {
	EconExtras extras;
	ApplyEconAttribute(extras, 6, 44.0f);    // paint kit
	ApplyEconAttribute(extras, 8, 0.2f);     // paint wear
	ApplyEconAttribute(extras, 137, 1.0f);   // past the six sticker slots
	ApplyEconAttribute(extras, 289 + 1, Stored(0));
	ApplyEconAttribute(extras, 113, Stored(0)); // an empty slot
	CHECK(extras.Empty());
	ApplyEconAttribute(extras, 114, std::numeric_limits<float>::quiet_NaN());
	CHECK(!extras.stickers[0].wear.has);
}

int main() {
	TestStickers();
	TestCharmAndStatTrak();
	TestFirstListWins();
	TestUnrelatedAndInvalid();
	if (g_failures) {
		std::printf("%d failure(s)\n", g_failures);
		return 1;
	}
	std::printf("EconExtrasMathTests passed\n");
	return 0;
}
