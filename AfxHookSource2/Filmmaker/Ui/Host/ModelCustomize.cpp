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

#include <cstdlib>
#include <cstring>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

using CM = CustomizeModel;

// A JSON string starting at s (the opening quote), decoded; end gets the index after its closing quote.
bool ReadString(const std::string& line, size_t s, std::string& out, size_t& end) {
	if (s >= line.size() || line[s] != '"') return false;
	size_t q = s + 1;
	while (q < line.size() && line[q] != '"') q += line[q] == '\\' ? 2 : 1;
	if (q >= line.size()) return false;
	JsonValue v;
	if (!JsonParse(line.substr(s, q - s + 1), v)) return false;
	out = v.AsString();
	end = q + 1;
	return true;
}

// `"key":<number>` in the row's meta object.
bool Number(const std::string& line, const char* key, double& out) {
	const std::string k = std::string("\"") + key + "\":";
	const size_t at = line.find(k);
	if (at == std::string::npos) return false;
	const char* p = line.c_str() + at + k.size();
	char* e = nullptr;
	const double v = std::strtod(p, &e);
	if (e == p) return false;
	out = v;
	return true;
}

// `"key":"text"` in the row's meta object.
std::string Text(const std::string& line, const char* key) {
	const std::string k = std::string("\"") + key + "\":\"";
	const size_t at = line.find(k);
	if (at == std::string::npos) return std::string();
	const size_t s = at + k.size(), e = line.find('"', s);
	return e == std::string::npos ? std::string() : line.substr(s, e - s);
}

// One catalog row: ["Name","value",{"color":rarColor(6),"def":7,"paint":801,"wearMin":0.05,...}],
bool ReadItem(const std::string& line, size_t first, CM::Item& it) {
	size_t end = 0;
	if (!ReadString(line, first + 1, it.name, end)) return false;
	const size_t v = line.find('"', end);
	if (v == std::string::npos || !ReadString(line, v, it.value, end)) return false;
	const size_t tier = line.find("rarColor(", end);
	it.tier = tier != std::string::npos ? std::atoi(line.c_str() + tier + 9) : -1;
	double n = 0.0;
	if (Number(line, "def", n)) it.def = (int)n;
	if (Number(line, "paint", n)) it.paint = (int)n;
	if (Number(line, "wearMin", n)) it.wearMin = (float)n;
	if (Number(line, "wearMax", n)) it.wearMax = (float)n;
	const std::string team = Text(line, "team");
	it.team = team == "CT" ? 3 : (team == "T" ? 2 : 0);
	it.model = Text(line, "model");
	it.img = Text(line, "img");
	return true;
}

// Every slot list of the catalog, read once.
void ReadCatalog(std::vector<CM::Item> (&out)[CM::SlotCount]) {
	static const char* const kLists[CM::SlotCount] = { "agent: [", "primary: [", "secondary: [", "knife: [", "gloves: [" };
	for (int s = 0; s < CM::SlotCount; ++s) {
		const char* p = std::strstr(CosmeticsCatalog_Text(), kLists[s]);
		if (!p) continue;
		p = std::strchr(p, '\n');
		while (p && *p) {
			++p;
			const char* end = std::strchr(p, '\n');
			const std::string line(p, end ? (size_t)(end - p) : std::strlen(p));
			p = end;
			const size_t first = line.find_first_not_of(" \t\r");
			if (first == std::string::npos) continue;
			if (line[first] == ']') break;                 // the end of this slot's list
			if (line.compare(first, 2, "[\"") != 0) continue; // the raw-string seams between rows
			CM::Item it;
			if (ReadItem(line, first, it)) out[s].push_back(std::move(it));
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

	// ---- the roster and the target, parsed when the text changed
	static std::string last;
	static const CustomizeModel* lastOut = nullptr;
	const std::string& json = CustomizeTarget_StateJson();
	if (json == last && lastOut == &out) return;
	last = json;
	lastOut = &out;
	JsonValue root;
	if (JsonParse(json, root)) ReadState(root, out);
}

} // namespace Ui
} // namespace Filmmaker
