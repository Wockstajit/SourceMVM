// Camera › Customize player stand-ins: ten players on de_mirage, round 8 (the Follow stand-ins' roster),
// each with a loadout, and a catalog of a few dozen agents, finishes, knives and gloves across the
// rarities. The simulator answers the `mirv_filmmaker cosmetics ...` lines the section queues the way
// Cosmetics/CosmeticCommands.cpp and CustomizeTarget.cpp do: pick moves the target, player writes a
// slot, clearPlayer / clearWeapon restore what the demo recorded, allplayers re-dresses a side.

#include "Standins.h"

#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using CM = CustomizeModel;

struct ItemDef {
	const char* name;
	const char* value;
	int def, paint, tier, team;
	float wearMin, wearMax;
	const char* model;
};

const ItemDef kAgents[] = {
	{ "Default CT Agent", "ct_default", 5037, 0, -1, 3, 0, 1, "agents/models/ctm_sas/ctm_sas.vmdl" },
	{ "Default T Agent", "t_default", 5036, 0, -1, 2, 0, 1, "agents/models/tm_phoenix/tm_phoenix.vmdl" },
	{ "FBI", "agents/models/ctm_fbi/ctm_fbi.vmdl", 5300, 0, 5, 3, 0, 1, "agents/models/ctm_fbi/ctm_fbi.vmdl" },
	{ "FBI \xC2\xB7 Variant A", "agents/models/ctm_fbi/ctm_fbi_varianta.vmdl", 5301, 0, 5, 3, 0, 1, "agents/models/ctm_fbi/ctm_fbi_varianta.vmdl" },
	{ "FBI \xC2\xB7 Variant B", "agents/models/ctm_fbi/ctm_fbi_variantb.vmdl", 0, 0, 4, 3, 0, 1, "agents/models/ctm_fbi/ctm_fbi_variantb.vmdl" },
	{ "FBI \xC2\xB7 Variant C", "agents/models/ctm_fbi/ctm_fbi_variantc.vmdl", 5302, 0, 6, 3, 0, 1, "agents/models/ctm_fbi/ctm_fbi_variantc.vmdl" },
	{ "SAS \xC2\xB7 Variant F", "agents/models/ctm_sas/ctm_sas_variantf.vmdl", 0, 0, 3, 3, 0, 1, "agents/models/ctm_sas/ctm_sas_variantf.vmdl" },
	{ "SAS \xC2\xB7 Variant G", "agents/models/ctm_sas/ctm_sas_variantg.vmdl", 0, 0, 5, 3, 0, 1, "agents/models/ctm_sas/ctm_sas_variantg.vmdl" },
	{ "Diver \xC2\xB7 Variant A", "agents/models/ctm_diver/ctm_diver_varianta.vmdl", 0, 0, 5, 3, 0, 1, "agents/models/ctm_diver/ctm_diver_varianta.vmdl" },
	{ "Diver \xC2\xB7 Variant B", "agents/models/ctm_diver/ctm_diver_variantb.vmdl", 0, 0, 6, 3, 0, 1, "agents/models/ctm_diver/ctm_diver_variantb.vmdl" },
	{ "Phoenix \xC2\xB7 Variant F", "agents/models/tm_phoenix/tm_phoenix_variantf.vmdl", 0, 0, 3, 2, 0, 1, "agents/models/tm_phoenix/tm_phoenix_variantf.vmdl" },
	{ "Phoenix \xC2\xB7 Variant G", "agents/models/tm_phoenix/tm_phoenix_variantg.vmdl", 0, 0, 4, 2, 0, 1, "agents/models/tm_phoenix/tm_phoenix_variantg.vmdl" },
	{ "Balkan \xC2\xB7 Variant F", "agents/models/tm_balkan/tm_balkan_variantf.vmdl", 0, 0, 4, 2, 0, 1, "agents/models/tm_balkan/tm_balkan_variantf.vmdl" },
	{ "Balkan \xC2\xB7 Variant G", "agents/models/tm_balkan/tm_balkan_variantg.vmdl", 0, 0, 5, 2, 0, 1, "agents/models/tm_balkan/tm_balkan_variantg.vmdl" },
	{ "Leet \xC2\xB7 Variant F", "agents/models/tm_leet/tm_leet_variantf.vmdl", 0, 0, 6, 2, 0, 1, "agents/models/tm_leet/tm_leet_variantf.vmdl" },
};

const ItemDef kPrimary[] = {
	{ "Default AK-47 skin", "7:0", 7, 0, 0, 0, 0, 1, "" },
	{ "AK-47 | Safari Mesh", "72", 7, 72, 1, 0, 0.06f, 0.8f, "" },
	{ "AK-47 | Jungle Spray", "122", 7, 122, 2, 0, 0.06f, 0.8f, "" },
	{ "AK-47 | Elite Build", "422", 7, 422, 3, 0, 0, 1, "" },
	{ "AK-47 | Blue Laminate", "226", 7, 226, 4, 0, 0.02f, 0.4f, "" },
	{ "AK-47 | Redline", "282", 7, 282, 5, 0, 0.1f, 0.7f, "" },
	{ "AK-47 | Frontside Misty", "490", 7, 490, 5, 0, 0.02f, 0.87f, "" },
	{ "AK-47 | Asiimov", "801", 7, 801, 6, 0, 0.05f, 0.7f, "" },
	{ "AK-47 | Fire Serpent", "180", 7, 180, 6, 0, 0.06f, 0.76f, "" },
	{ "Default M4A4 skin", "16:0", 16, 0, 0, 0, 0, 1, "" },
	{ "M4A4 | Urban DDPAT", "17", 16, 17, 2, 0, 0.06f, 0.8f, "" },
	{ "M4A4 | Desert-Strike", "336", 16, 336, 4, 0, 0, 1, "" },
	{ "M4A4 | Asiimov", "255", 16, 255, 6, 0, 0.18f, 1, "" },
	{ "M4A4 | Howl", "309", 16, 309, 7, 0, 0, 0.4f, "" },
	{ "Default AWP skin", "9:0", 9, 0, 0, 0, 0, 1, "" },
	{ "AWP | Safari Mesh", "72", 9, 72, 1, 0, 0.06f, 0.8f, "" },
	{ "AWP | Redline", "259", 9, 259, 5, 0, 0.1f, 0.7f, "" },
	{ "AWP | Asiimov", "279", 9, 279, 6, 0, 0.18f, 1, "" },
	{ "AWP | Dragon Lore", "344", 9, 344, 6, 0, 0, 0.7f, "" },
};

const ItemDef kSecondary[] = {
	{ "Default Desert Eagle skin", "1:0", 1, 0, 0, 0, 0, 1, "" },
	{ "Desert Eagle | Blaze", "37", 1, 37, 4, 0, 0, 0.08f, "" },
	{ "Desert Eagle | Printstream", "962", 1, 962, 6, 0, 0, 1, "" },
	{ "Default USP-S skin", "61:0", 61, 0, 0, 0, 0, 1, "" },
	{ "USP-S | Forest Leaves", "25", 61, 25, 1, 0, 0.06f, 0.8f, "" },
	{ "USP-S | Cortex", "705", 61, 705, 4, 0, 0, 1, "" },
	{ "USP-S | Kill Confirmed", "504", 61, 504, 6, 0, 0, 1, "" },
	{ "Default Glock-18 skin", "4:0", 4, 0, 0, 0, 0, 1, "" },
	{ "Glock-18 | Sand Dune", "208", 4, 208, 1, 0, 0.06f, 0.8f, "" },
	{ "Glock-18 | Water Elemental", "353", 4, 353, 4, 0, 0, 1, "" },
	{ "Glock-18 | Fade", "38", 4, 38, 5, 0, 0, 0.08f, "" },
};

const ItemDef kKnives[] = {
	{ "Default CT knife", "42:0", 42, 0, 0, 3, 0, 1, "" },
	{ "Default T knife", "59:0", 59, 0, 0, 2, 0, 1, "" },
	{ "Bayonet | Autotronic", "500:573", 500, 573, 6, 0, 0, 0.85f, "" },
	{ "Bayonet | Doppler", "500:417", 500, 417, 6, 0, 0, 0.08f, "" },
	{ "Butterfly Knife | Fade", "515:38", 515, 38, 6, 0, 0, 0.08f, "" },
	{ "Butterfly Knife | Slaughter", "515:59", 515, 59, 6, 0, 0.01f, 0.26f, "" },
	{ "Karambit | Doppler", "507:417", 507, 417, 6, 0, 0, 0.08f, "" },
	{ "Karambit | Fade", "507:38", 507, 38, 6, 0, 0, 0.08f, "" },
	{ "Karambit | Tiger Tooth", "507:409", 507, 409, 6, 0, 0, 0.08f, "" },
	{ "Karambit | Crimson Web", "507:12", 507, 12, 6, 0, 0.06f, 0.8f, "" },
	{ "M9 Bayonet | Marble Fade", "508:413", 508, 413, 6, 0, 0, 0.08f, "" },
	{ "M9 Bayonet | Lore", "508:562", 508, 562, 6, 0, 0, 0.7f, "" },
	{ "Skeleton Knife | Case Hardened", "525:44", 525, 44, 6, 0, 0, 1, "" },
};

const ItemDef kGloves[] = {
	{ "Default CT Gloves", "5029:0", 5029, 0, 0, 3, 0, 1, "" },
	{ "Default T Gloves", "5028:0", 5028, 0, 0, 2, 0, 1, "" },
	{ "Sport Gloves | Pandora's Box", "5030:10037", 5030, 10037, 6, 0, 0.06f, 0.8f, "" },
	{ "Sport Gloves | Vice", "5030:10048", 5030, 10048, 6, 0, 0.06f, 0.8f, "" },
	{ "Specialist Gloves | Crimson Kimono", "5034:10033", 5034, 10033, 6, 0, 0.06f, 0.8f, "" },
	{ "Specialist Gloves | Fade", "5034:10063", 5034, 10063, 6, 0, 0.06f, 0.8f, "" },
	{ "Moto Gloves | Spearmint", "5033:10026", 5033, 10026, 6, 0, 0.06f, 0.8f, "" },
	{ "Hand Wraps | Slaughter", "5032:10021", 5032, 10021, 6, 0, 0.06f, 0.8f, "" },
};

template <size_t N>
void Fill(std::vector<CM::Item>& out, const ItemDef (&defs)[N]) {
	out.clear();
	for (const ItemDef& d : defs) {
		CM::Item it;
		it.name = d.name;
		it.value = d.value;
		it.def = d.def;
		it.paint = d.paint;
		it.tier = d.tier;
		it.team = d.team;
		it.wearMin = d.wearMin;
		it.wearMax = d.wearMax;
		it.model = d.model;
		out.push_back(std::move(it));
	}
}

CM::Weapon W(int def, int paint = 0, float wear = 0.0f) {
	CM::Weapon w;
	w.entity = 200 + def;
	w.def = def;
	w.paint = paint;
	w.wear = wear;
	return w;
}

// What the demo recorded, so clearPlayer can put it back.
std::vector<CM::Player> g_recorded;

CM::Player MakePlayer(int controller, const char* name, int team, bool alive, uint64_t steam, CM::Weapon primary, CM::Weapon secondary,
	CM::Weapon knife, CM::Weapon gloves, const char* agent, int active) {
	CM::Player p;
	p.controller = controller;
	p.pawn = controller + 100;
	p.alive = alive;
	p.team = team;
	p.name = name;
	p.steamId = steam ? std::to_string(steam) : std::string();
	p.key = steam ? "steam:" + p.steamId : "ctrl:" + std::to_string(controller);
	p.lastSeen = !alive;
	p.hasLoadout = true;
	p.weapons[CM::Primary] = primary;
	p.weapons[CM::Secondary] = secondary;
	p.weapons[CM::Knife] = knife;
	p.weapons[CM::Gloves] = gloves;
	p.agentModel = agent;
	p.activeWeaponDef = active;
	p.activeWeaponIndex = 200 + active;
	return p;
}

CM::Player* FindTarget(CM& m, const std::string& who) {
	for (CM::Player& p : m.players) {
		if (who == "current" ? p.controller == m.target : p.steamId == who) return &p;
	}
	return nullptr;
}

std::vector<std::string> Split(const std::string& line) {
	std::istringstream in(line);
	std::vector<std::string> out;
	std::string t;
	while (in >> t) out.push_back(t);
	return out;
}

// "paint 282 wear 0.2200 seed 0" after the def.
void ReadOptions(const std::vector<std::string>& t, size_t from, int& paint, float& wear) {
	for (size_t i = from; i + 1 < t.size(); i += 2) {
		if (t[i] == "paint") paint = std::atoi(t[i + 1].c_str());
		else if (t[i] == "wear") wear = (float)std::atof(t[i + 1].c_str());
	}
}

} // namespace

void SetCustomizeImage(Model& model, const std::string& name, const std::string& img) {
	CM& m = model.customize;
	for (auto& slot : m.catalog)
		for (CM::Item& it : slot)
			if (it.name == name) it.img = img;
	++m.catalogRevision;
}

void InitCustomize(Model& model) {
	CM& m = model.customize;
	Fill(m.catalog[CM::Agent], kAgents);
	Fill(m.catalog[CM::Primary], kPrimary);
	Fill(m.catalog[CM::Secondary], kSecondary);
	Fill(m.catalog[CM::Knife], kKnives);
	Fill(m.catalog[CM::Gloves], kGloves);
	m.catalogRevision = 1;

	m.players.clear();
	// T first, then CT, each by name (CustomizeTarget's order).
	m.players.push_back(MakePlayer(9, "Brix", 2, true, 76561198000000009ull, W(7, 282, 0.182f), W(4), W(59), W(5028), "agents/models/tm_phoenix/tm_phoenix_variantf.vmdl", 7));
	m.players.push_back(MakePlayer(8, "Juno", 2, true, 76561198000000008ull, W(7), W(4, 38, 0.031f), W(507, 417, 0.012f), W(5030, 10037, 0.41f), "agents/models/tm_balkan/tm_balkan_variantg.vmdl", 7));
	m.players.push_back(MakePlayer(10, "Odin", 2, false, 76561198000000010ull, W(9, 279, 0.27f), W(4), W(59), W(5028), "agents/models/tm_leet/tm_leet_variantf.vmdl", 9));
	m.players.push_back(MakePlayer(11, "Pike", 2, true, 0, CM::Weapon(), W(4, 208, 0.33f), W(59), W(5028), "agents/models/tm_phoenix/tm_phoenix.vmdl", 4));
	m.players.push_back(MakePlayer(7, "Vale", 2, true, 76561198000000007ull, W(7, 801, 0.09f), W(1, 37, 0.02f), W(515, 38, 0.02f), W(5034, 10033, 0.35f), "agents/models/tm_balkan/tm_balkan_variantf.vmdl", 7));
	m.players.push_back(MakePlayer(6, "Dax", 3, true, 76561198000000006ull, W(16, 309, 0.07f), W(61, 504, 0.12f), W(508, 413, 0.01f), W(5033, 10026, 0.28f), "agents/models/ctm_fbi/ctm_fbi_variantc.vmdl", 16));
	m.players.push_back(MakePlayer(4, "Kline", 3, true, 76561198000000004ull, W(9), W(61), W(42), W(5029), "agents/models/ctm_sas/ctm_sas.vmdl", 9));
	m.players.push_back(MakePlayer(5, "Mox", 3, false, 76561198000000005ull, W(16, 255, 0.44f), W(61, 705, 0.2f), W(42), W(5029), "agents/models/ctm_sas/ctm_sas_variantg.vmdl", 16));
	m.players.push_back(MakePlayer(2, "poo", 3, true, 76561198000000002ull, W(7, 282, 0.15f), W(61, 504, 0.04f), W(507, 0, 0.0f), W(5030, 10048, 0.18f), "agents/models/ctm_fbi/ctm_fbi_varianta.vmdl", 7));
	m.players.push_back(MakePlayer(3, "Ryder", 3, true, 76561198000000003ull, W(16), W(1), W(500, 573, 0.3f), W(5029), "agents/models/ctm_diver/ctm_diver_varianta.vmdl", 16));
	// poo carries an AK-47 Juno dropped: its finish belongs to Juno's profile (a pickup).
	{
		CM::Weapon& ak = m.players[8].weapons[CM::Primary];
		ak.pickup = true;
		ak.ownerSteamId = "76561198000000008";
		ak.ownerName = "Juno";
	}
	g_recorded = m.players;
	m.target = 2;
	m.spectated = 2;
	m.source = "spectated";
}

bool SimulateCustomize(Model& model, const std::string& line) {
	const std::string prefix = "mirv_filmmaker cosmetics ";
	if (line.compare(0, prefix.size(), prefix) != 0) return false;
	CM& m = model.customize;
	const std::vector<std::string> t = Split(line.substr(prefix.size()));
	if (t.empty()) return true;
	const std::string& sub = t[0];
	if (sub == "pick" && t.size() >= 2) {
		const int controller = std::atoi(t[1].c_str());
		for (const CM::Player& p : m.players)
			if (p.controller == controller) {
				m.target = controller;
				m.source = "pick";
				if (p.alive) m.spectated = controller;
			}
		return true;
	}
	if (sub == "enabled" || sub == "uilog" || sub == "agentpool") return true;
	if (sub == "player" && t.size() >= 4) {
		CM::Player* p = FindTarget(m, t[1]);
		const std::string& slot = t[2];
		if (slot == "agent") {
			if (!p) return true;
			if (t[3] != "default") p->agentModel = t[3];
			else
				for (const CM::Player& r : g_recorded)
					if (r.controller == p->controller) p->agentModel = r.agentModel;
			return true;
		}
		const int def = std::atoi(t[3].c_str());
		int paint = 0;
		float wear = 0.0f;
		ReadOptions(t, 4, paint, wear);
		if (slot == "weapon") {
			// A finish is stored in its owner's profile, so it shows on whoever carries that owner's weapon.
			for (CM::Player& c : m.players)
				for (int k : { (int)CM::Primary, (int)CM::Secondary }) {
					CM::Weapon& w = c.weapons[k];
					if (w.def != def || !(w.pickup ? w.ownerSteamId == t[1] : &c == p)) continue;
					w.paint = paint;
					w.wear = wear;
				}
			return true;
		}
		if (!p) return true;
		const int k = slot == "knife" ? CM::Knife : (slot == "gloves" ? CM::Gloves : -1);
		if (k < 0) return false;
		p->weapons[k].def = def;
		p->weapons[k].paint = paint;
		p->weapons[k].wear = wear;
		return true;
	}
	if (sub == "clearPlayer" && t.size() >= 2) {
		CM::Player* p = FindTarget(m, t[1]);
		if (!p) return true;
		for (const CM::Player& r : g_recorded)
			if (r.controller == p->controller) {
				for (int k = CM::Primary; k < CM::SlotCount; ++k)
					if (!p->weapons[k].pickup) p->weapons[k] = r.weapons[k];
				p->agentModel = r.agentModel;
			}
		return true;
	}
	if (sub == "clearWeapon" && t.size() >= 3) {
		const int def = std::atoi(t[2].c_str());
		for (CM::Player& p : m.players)
			for (int k : { (int)CM::Primary, (int)CM::Secondary }) {
				CM::Weapon& w = p.weapons[k];
				if (w.def != def || !w.pickup || w.ownerSteamId != t[1]) continue;
				for (const CM::Player& r : g_recorded)
					if (r.controller == p.controller) w = r.weapons[k];
			}
		return true;
	}
	if (sub == "allplayers" && t.size() >= 3 && t[1] == "agent") {
		size_t pick = 0;
		for (CM::Player& p : m.players) {
			if (t[2] == "random") {
				// The backend keeps the pick on the player's side.
				std::vector<const CM::Item*> pool;
				for (const CM::Item& it : m.catalog[CM::Agent])
					if (it.team == p.team && it.def == 0) pool.push_back(&it);
				if (!pool.empty()) p.agentModel = pool[(pick++ * 7 + (size_t)p.controller) % pool.size()]->model;
			} else if (t[2] == "default") {
				for (const CM::Player& r : g_recorded)
					if (r.controller == p.controller) p.agentModel = r.agentModel;
			} else {
				for (const CM::Item& it : m.catalog[CM::Agent])
					if (it.model == t[2] && (it.team == 0 || it.team == p.team)) p.agentModel = it.model;
			}
		}
		return true;
	}
	return false;   // a cosmetics line this stand-in does not know: logged as unhandled
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
