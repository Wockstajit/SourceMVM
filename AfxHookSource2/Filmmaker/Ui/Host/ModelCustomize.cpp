// Fills Ui::CustomizeModel: the demo's players with their loadouts, the target, and the cosmetics
// catalog. Main thread.
//
// The roster is Cosmetics/CustomizeTarget.h's state, the same `customize` JSON the Panorama modal read
// (CustomizeTarget_StateJson, loadouts from BuildCustomizeTargetJson). It is parsed only when its text
// changed. The loadouts in it are read only while CustomizeTarget_RunFrame is asked for them, which
// Filmmaker.cpp has to do while the native Customize section shows (see the section's report).
//
// The catalog is the generated Cosmetics/CosmeticsCatalog.inc (CosmeticsCatalog_Text, the same text
// Host/ModelBots.cpp reads for its agent list), parsed once on the first fill and copied into the
// model once: the section keeps indices into it.

#include "UiModelFill.h"

#include "../../Cosmetics/CosmeticModelSwap.h"
#include "../../Cosmetics/CosmeticsCatalogText.h"
#include "../../Cosmetics/CustomizeTarget.h"
#include "../../Platform/JsonParser.h"

#include <cstdint>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

using CM = CustomizeModel;

// Every slot list of the catalog, read once from CosmeticsCatalog_Entries (shared single-parse).
void ReadCatalog(std::vector<CM::Item> (&out)[CM::SlotCount]) {
	for (int s = 0; s < CM::SlotCount; ++s) {
		const auto& src = CosmeticsCatalog_Entries(static_cast<CosmeticCatalogSlot>(s));
		out[s].reserve(src.size());
		for (const CosmeticCatalogEntry& e : src) {
			CM::Item it;
			it.name = e.name;
			it.value = e.value;
			it.def = e.def;
			it.paint = e.paint;
			it.tier = e.tier;
			it.team = e.team;
			it.wearMin = e.wearMin;
			it.wearMax = e.wearMax;
			it.model = e.model;
			it.img = e.img;
			out[s].push_back(std::move(it));
		}
	}
}

std::string Str(const JsonValue& o, const char* key) {
	const JsonValue* v = o.Find(key);
	if (!v) return std::string();
	if (v->type == JsonValue::Type::Number) return std::to_string((long long)v->number);
	return v->AsString();
}
int Int(const JsonValue& o, const char* key, int def = 0) {
	const JsonValue* v = o.Find(key);
	return v ? v->AsInt(def) : def;
}
bool Bool(const JsonValue& o, const char* key) {
	const JsonValue* v = o.Find(key);
	return v && v->AsBool(false);
}

void ReadWeapon(const JsonValue* w, CM::Weapon& out) {
	out = CM::Weapon();
	if (!w || w->type != JsonValue::Type::Object) return;
	out.entity = Int(*w, "entityIndex", -1);
	out.def = Int(*w, "defIndex");
	out.paint = Int(*w, "paintKit");
	if (const JsonValue* wear = w->Find("wear")) out.wear = (float)wear->AsNumber(0.0);
	out.pickup = Bool(*w, "pickup");
	out.ownerSteamId = Str(*w, "ownerSteamId");
	out.ownerName = Str(*w, "ownerName");
	if (out.def <= 0) out = CM::Weapon();
}

void ReadState(const JsonValue& root, CM& out) {
	out.target = Int(root, "target", -1);
	out.spectated = Int(root, "spectated", -1);
	out.source = Str(root, "source");
	out.players.clear();
	const JsonValue* list = root.Find("players");
	if (!list) return;
	for (const JsonValue& j : list->arr) {
		CM::Player p;
		p.controller = Int(j, "controller", -1);
		p.pawn = Int(j, "pawn", -1);
		p.alive = Bool(j, "alive");
		p.team = Int(j, "team");
		p.name = Str(j, "name");
		p.key = Str(j, "key");
		p.steamId = Str(j, "steamId");
		p.lastSeen = Bool(j, "lastSeen");
		const JsonValue* l = j.Find("loadout");
		if (l && l->type == JsonValue::Type::Object) {
			p.hasLoadout = true;
			p.agentModel = Str(*l, "agentModel");
			p.activeWeaponDef = Int(*l, "activeWeaponDefIndex");
			p.activeWeaponIndex = Int(*l, "activeWeaponIndex", -1);
			p.activeWeaponPickup = Bool(*l, "activeWeaponPickup");
			p.activeOwnerSteamId = Str(*l, "activeWeaponOwnerSteamId");
			p.activeOwnerName = Str(*l, "activeWeaponOwnerName");
			if (const JsonValue* w = l->Find("weapons")) {
				ReadWeapon(w->Find("primary"), p.weapons[CM::Primary]);
				ReadWeapon(w->Find("secondary"), p.weapons[CM::Secondary]);
				ReadWeapon(w->Find("knife"), p.weapons[CM::Knife]);
				ReadWeapon(w->Find("gloves"), p.weapons[CM::Gloves]);
			}
		}
		out.players.push_back(std::move(p));
	}
}

} // namespace

void FillCustomizeModel(CustomizeModel& out) {
	// ---- the catalog: parsed once, copied into the model once (the model persists across frames)
	static std::vector<CM::Item> catalog[CM::SlotCount];
	static bool read = false;
	if (!read) {
		read = true;
		ReadCatalog(catalog);
	}
	if (out.catalogRevision == 0) {
		for (int s = 0; s < CM::SlotCount; ++s) out.catalog[s] = catalog[s];
		out.catalogRevision = 1;
	}

	out.ogViewmodel = BowieOgViewmodel_Enabled();

	// ---- the roster and the target, parsed only when the published revision changed
	static bool haveRev = false;
	static uint64_t lastRev = 0;
	static const CustomizeModel* lastOut = nullptr;
	const uint64_t rev = CustomizeTarget_StateRevision();
	if (haveRev && rev == lastRev && lastOut == &out) return;
	haveRev = true;
	lastRev = rev;
	lastOut = &out;
	const std::string& json = CustomizeTarget_StateJson();
	JsonValue root;
	if (!json.empty() && JsonParse(json, root)) {
		ReadState(root, out);
	} else {
		out.target = -1;
		out.spectated = -1;
		out.source.clear();
		out.players.clear();
	}
}

} // namespace Ui
} // namespace Filmmaker
