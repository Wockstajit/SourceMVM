// Camera › Customize player: the staged loadout and the console lines. A port of the Panorama modal's
// logic (Panorama/CameraEditorCustomizeJs.h: filteredOptions, resetSelectionsFromLoadout, the wear
// range, pickCosmetic, applyCosmeticCommand, resetToDefault, randomizeAgents) onto the read model.
//
// Engine-free.

#include "CustomizeUi.h"

#include "../UiShell.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Filmmaker {
namespace Ui {
namespace Cust {

namespace {

// The separator between a grouped slot's family and its variant in a catalog name.
const char* GroupSep(int slot) { return slot == CM::Agent ? " \xC2\xB7 " : " | "; }

// The finish each wear tier falls back to before a float was set by hand (WEAR_PRESETS).
constexpr float kTierLo[kWearTiers] = { 0.00f, 0.07f, 0.15f, 0.38f, 0.45f };
constexpr float kTierHi[kWearTiers] = { 0.07f, 0.15f, 0.38f, 0.45f, 1.00f };
constexpr float kTierPreset[kWearTiers] = { 0.01f, 0.10f, 0.22f, 0.40f, 0.55f };

float Clamp01(float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; }

// WEAPON_SLOT_BY_DEF: which slot a held weapon definition is.
int SlotByDef(int def) {
	switch (def) {
	case 1: case 2: case 3: case 4: case 30: case 32: case 36: case 61: case 63: case 64:
		return CM::Secondary;
	case 7: case 8: case 9: case 10: case 11: case 13: case 14: case 16: case 17: case 19: case 23: case 24: case 25:
	case 26: case 27: case 28: case 29: case 33: case 34: case 35: case 38: case 39: case 60:
		return CM::Primary;
	case 42: case 59: case 500: case 503: case 505: case 506: case 507: case 508: case 509: case 512: case 514: case 515:
	case 516: case 517: case 518: case 519: case 520: case 521: case 522: case 523: case 525: case 526:
		return CM::Knife;
	default:
		return -1;
	}
}

Wear DefaultWear(int slot) {
	Wear w;
	if (slot == CM::Gloves) { w.preset = 2; w.custom = 0.22f; }
	return w;
}

std::string WearKey(const CM& m, const State& st, int slot) {
	const CM::Item* it = Selected(m, st, slot);
	return std::string(SlotWord(slot)) + ":" + (it ? it->value : std::string("0"));
}

void SaveWear(const CM& m, State& st, int slot) {
	if (slot == CM::Agent) return;
	st.itemWear[WearKey(m, st, slot)] = st.slot[slot].wear;
}

void LoadWear(const CM& m, State& st, int slot) {
	if (slot == CM::Agent) return;
	const auto it = st.itemWear.find(WearKey(m, st, slot));
	st.slot[slot].wear = it != st.itemWear.end() ? it->second : DefaultWear(slot);
}

int FindValue(const CM& m, const State& st, int slot, const std::string& value) {
	const SlotState& s = st.slot[slot];
	for (size_t i = 0; i < s.opts.size(); ++i)
		if (ItemOf(m, st, slot, s.opts[i]).value == value) return (int)i;
	return -1;
}

// knifeNameForDef: the model's name for a knife the catalog has no stock row for.
std::string KnifeName(const CM& m, int def) {
	if (def == 42) return T("Default CT knife");
	if (def == 59) return T("Default T knife");
	for (const CM::Item& it : m.catalog[CM::Knife]) {
		if (it.def != def) continue;
		const size_t cut = it.name.find(" | ");
		return cut != std::string::npos && cut > 0 ? it.name.substr(0, cut) : it.name;
	}
	return TF("Knife #{0}", def);
}

// filteredOptions + the families of a grouped slot (groupOf: the label before the separator, or the
// whole label when it is itself a family name, as the agent catalog's bare "FBI").
void BuildOptions(const CM& m, State& st, int slot, int team) {
	SlotState& s = st.slot[slot];
	s.opts.clear();
	s.groups.clear();
	const std::vector<CM::Item>& cat = m.catalog[slot];
	if (slot == CM::Primary || slot == CM::Secondary) {
		const int def = st.loadout[slot].def;
		if (def > 0)
			for (size_t i = 0; i < cat.size(); ++i) {
				const CM::Item& it = cat[i];
				if ((it.paint == 0 && (it.def == 0 || it.def == def)) || (it.paint != 0 && it.def == def)) s.opts.push_back({ (int)i, -1 });
			}
	} else if (slot == CM::Agent) {
		for (size_t i = 0; i < cat.size(); ++i)
			if (team == 0 || cat[i].team == 0 || cat[i].team == team) s.opts.push_back({ (int)i, -1 });
		if (s.opts.empty())
			for (size_t i = 0; i < cat.size(); ++i) s.opts.push_back({ (int)i, -1 });
	} else {
		if (slot == CM::Knife && st.loadout[CM::Knife].def > 0) {
			const int def = st.loadout[CM::Knife].def;
			const std::string value = std::to_string(def) + ":0";
			bool have = false;
			for (const CM::Item& it : cat) have = have || it.value == value;
			if (!have) {
				st.knifeExtra = CM::Item();
				st.knifeExtra.name = KnifeName(m, def);
				st.knifeExtra.value = value;
				st.knifeExtra.def = def;
				st.knifeExtra.tier = 0;
				s.opts.push_back({ -1, -1 });
			}
		}
		for (size_t i = 0; i < cat.size(); ++i) s.opts.push_back({ (int)i, -1 });
	}
	if (!Grouped(slot)) return;
	const char* sep = GroupSep(slot);
	std::vector<std::string> families;
	for (const Option& o : s.opts) {
		const std::string& name = ItemOf(m, st, slot, o).name;
		const size_t j = name.find(sep);
		if (j != std::string::npos && j > 0) {
			const std::string fam = name.substr(0, j);
			if (std::find(families.begin(), families.end(), fam) == families.end()) families.push_back(fam);
		}
	}
	for (Option& o : s.opts) {
		const std::string& name = ItemOf(m, st, slot, o).name;
		const size_t j = name.find(sep);
		std::string fam;
		if (j != std::string::npos && j > 0) fam = name.substr(0, j);
		else if (std::find(families.begin(), families.end(), name) != families.end()) fam = name;
		if (fam.empty()) continue;
		auto g = std::find(s.groups.begin(), s.groups.end(), fam);
		if (g == s.groups.end()) { s.groups.push_back(fam); g = s.groups.end() - 1; }
		o.group = (int)(g - s.groups.begin());
	}
}

std::string Signature(const CM::Player* p, const State& st) {
	if (!p) return "none";
	std::string sig = p->key + "|" + std::to_string(p->team);
	char part[64];
	for (int s = CM::Primary; s < CM::SlotCount; ++s) {
		const CM::Weapon& w = st.loadout[s];
		std::snprintf(part, sizeof(part), "|%d:%d:%.4f", w.def, w.paint, (double)w.wear);
		sig += part;
	}
	return sig + "|" + st.agentModel;
}

// applyCustomizeTargetLoadout: the read loadout, and the held weapon in its slot when the read had none.
void ReadLoadout(const CM::Player* p, State& st) {
	for (int s = 0; s < CM::SlotCount; ++s) st.loadout[s] = p ? p->weapons[s] : CM::Weapon();
	st.loadout[CM::Agent] = CM::Weapon();
	st.agentModel = p ? p->agentModel : std::string();
	if (!p) return;
	const int held = SlotByDef(p->activeWeaponDef);
	if (held >= 0 && st.loadout[held].def <= 0) {
		CM::Weapon& w = st.loadout[held];
		w.entity = p->activeWeaponIndex;
		w.def = p->activeWeaponDef;
		w.paint = 0;
		w.wear = 0.01f;
	}
}

// resetSelectionsFromLoadout.
void Reseed(PanelCtx& c, State& st, bool targetChanged) {
	const CM& m = c.m.customize;
	const CM::Player* p = m.Target();
	const int team = p ? p->team : 0;
	st.dirty = false;
	st.confirmReset = false;
	st.itemWear.clear();
	for (int s = 0; s < CM::SlotCount; ++s) {
		BuildOptions(m, st, s, team);
		SlotState& ss = st.slot[s];
		ss.touched = false;
		ss.wear = DefaultWear(s);
		const CM::Weapon& w = st.loadout[s];
		int sel = -1;
		if (s == CM::Agent) {
			if (!st.agentModel.empty())
				for (size_t i = 0; i < ss.opts.size() && sel < 0; ++i)
					if (ItemOf(m, st, s, ss.opts[i]).model == st.agentModel) sel = (int)i;
		} else if (s == CM::Gloves) {
			if (w.def > 0 && w.paint > 0)
				for (size_t i = 0; i < ss.opts.size() && sel < 0; ++i) {
					const CM::Item& it = ItemOf(m, st, s, ss.opts[i]);
					if (it.def == w.def && it.paint == w.paint) sel = (int)i;
				}
			if (sel < 0) sel = FindValue(m, st, s, team == 3 ? "5029:0" : "5028:0");
		} else if (w.def > 0) {
			if (s == CM::Knife) {
				if (w.paint > 0) sel = FindValue(m, st, s, std::to_string(w.def) + ":" + std::to_string(w.paint));
			} else if (w.paint > 0) {
				sel = FindValue(m, st, s, std::to_string(w.paint));
			}
			if (sel < 0) sel = FindValue(m, st, s, std::to_string(w.def) + ":0");
		}
		// coerceSelection: an empty firearm slot has nothing; anything else falls back to its first row.
		if (sel < 0 && !ss.opts.empty()) sel = 0;
		ss.sel = sel;
		ss.live = sel;
		// The float the demo has. (The Panorama modal showed the tier's preset float here instead.)
		const CM::Item* it = Selected(m, st, s);
		if (s != CM::Agent && it && it->paint > 0 && w.paint > 0) {
			ss.wear.preset = kWearCustom;
			ss.wear.custom = Clamp01(w.wear);
		}
		ss.liveWear = ss.wear;
		SaveWear(m, st, s);
		// A rarity filter for a tier the new list does not have would empty it with nothing to turn off.
		bool tierLive = false;
		for (const Option& o : ss.opts) tierLive = tierLive || ItemOf(m, st, s, o).tier == ss.rarity;
		if (targetChanged || !tierLive) ss.rarity = 0;
		if (targetChanged) ss.query[0] = 0;
	}
	st.scrollToSel = true;
	// initialActiveCategory: the slot the player has in hand first.
	st.holding = st.loadout[CM::Primary].def > 0 ? CM::Primary : (st.loadout[CM::Secondary].def > 0 ? CM::Secondary : CM::Knife);
	if (targetChanged) {
		c.Value(kSlotValue, (float)st.holding) = (float)st.holding;
		ShowFamily(c, kFamilyFollow);
	}
	// The picks set aside when this player stopped showing.
	const auto kept = st.kept.find(st.targetKey);
	if (kept != st.kept.end()) {
		for (int s = 0; s < CM::SlotCount; ++s) {
			const Kept& k = kept->second[(size_t)s];
			const int sel = k.has && k.def == st.loadout[s].def ? FindValue(m, st, s, k.value) : -1;
			if (sel < 0) continue;
			st.slot[s].sel = sel;
			st.slot[s].wear = k.wear;
			st.slot[s].touched = true;
			st.dirty = true;
			SaveWear(m, st, s);
		}
		st.kept.erase(kept);
	}
	// ensureActiveSlotVisible.
	if (!Carried(st, ActiveSlot(c))) {
		static const int order[] = { CM::Primary, CM::Secondary, CM::Knife, CM::Agent, CM::Gloves };
		for (int s : order)
			if (Carried(st, s)) { SelectSlot(c, st, s); break; }
	}
}

// custProfileTarget: whose profile Apply writes. Profiles are SteamID-keyed; a bot has none, and
// "current" is whoever CS2 spectates (the target when nobody was picked).
std::string ProfileTarget(const CM::Player* p) {
	if (!p) return std::string();
	if (p->key.compare(0, 6, "steam:") == 0) return p->key.substr(6);
	if (p->key.compare(0, 5, "ctrl:") == 0) return std::string();
	return "current";
}

int EffectiveDef(const State& st, int slot) {
	return (slot == CM::Primary || slot == CM::Secondary) ? std::max(0, st.loadout[slot].def) : 0;
}

std::string SlotOwnerName(const State& st, int slot) {
	const CM::Weapon& w = st.loadout[slot];
	if (w.ownerSteamId.empty()) return std::string();
	return w.ownerName.empty() ? std::string(TF("Player {0}", w.ownerSteamId.c_str())) : w.ownerName;
}

// shouldRoutePickupToOwner.
bool RouteToOwner(const CM::Player* p, const State& st, int slot) {
	if (slot != CM::Primary && slot != CM::Secondary) return false;
	const int held = std::max(0, st.loadout[slot].def);
	if (SlotPickup(st, slot)) return held > 0 && EffectiveDef(st, slot) == held;
	if (!p || !p->activeWeaponPickup || p->activeOwnerSteamId.empty() || p->activeWeaponDef <= 0) return false;
	if (SlotByDef(p->activeWeaponDef) != slot) return false;
	return EffectiveDef(st, slot) == p->activeWeaponDef;
}

std::string OwnerSteam(const CM::Player* p, const State& st, int slot) {
	if (SlotPickup(st, slot)) return st.loadout[slot].ownerSteamId;
	return p ? p->activeOwnerSteamId : std::string();
}

// The label as the console can carry it (the native "uilog" joins the tokens back).
std::string SafeLabel(const std::string& label) {
	std::string out;
	for (char ch : label) {
		const bool bad = ch == '"' || ch == '\'' || ch == ';' || ch == '\r' || ch == '\n';
		const char put = bad ? ' ' : ch;
		if (put == ' ' && !out.empty() && out.back() == ' ') continue;
		out += put;
	}
	return out;
}

// applyCosmeticCommand: the slot's selection to the demo.
void ApplyCommand(PanelCtx& c, const State& st, int slot) {
	const CM& m = c.m.customize;
	const CM::Player* p = m.Target();
	if (!p) return;
	std::string target = ProfileTarget(p);
	const bool routed = RouteToOwner(p, st, slot);
	if (routed) {
		const std::string owner = OwnerSteam(p, st, slot);
		if (!owner.empty()) target = owner;
	}
	if (target.empty()) return;   // a bot: no profile to write to, and never somebody else's
	const CM::Item* it = Selected(m, st, slot);
	const int def = it ? it->def : 0;
	const int pk = it ? it->paint : 0;
	char wear[24];
	std::snprintf(wear, sizeof(wear), "%.4f", pk > 0 ? (double)WearValue(m, st, slot) : 0.0);
	const std::string label = SafeLabel(it ? it->name : std::string("(unknown)"));
	const std::string route = routed ? " [owner " + OwnerSteam(p, st, slot) + "]" : std::string();
	c.act.Run("mirv_filmmaker cosmetics uilog [%s] %s%s (def %d paint %d wear %s)", SlotWord(slot), label.c_str(), route.c_str(), def, pk, wear);
	std::string line;
	char buf[256];
	if ((slot == CM::Primary || slot == CM::Secondary) && def > 0) {
		std::snprintf(buf, sizeof(buf), "mirv_filmmaker cosmetics player %s weapon %d paint %d wear %s seed 0", target.c_str(), def, pk, wear);
		line = buf;
	} else if (slot == CM::Knife && def > 0) {
		std::snprintf(buf, sizeof(buf), "mirv_filmmaker cosmetics player %s knife %d paint %d wear %s seed 0", target.c_str(), def, pk, wear);
		line = buf;
	} else if (slot == CM::Gloves && def > 0) {
		std::snprintf(buf, sizeof(buf), "mirv_filmmaker cosmetics player %s gloves %d paint %d wear %s seed 0", target.c_str(), def, pk, wear);
		line = buf;
	} else if (slot == CM::Agent) {
		line = "mirv_filmmaker cosmetics player " + target + " agent " + ((it && !it->model.empty()) ? it->model : std::string("default"));
	}
	if (line.empty()) return;
	c.act.Run("mirv_filmmaker cosmetics enabled 1");
	c.act.RunLine(line);
}

} // namespace

// ------------------------------------------------------------------------------------------ tables

ImU32 RarityColor(int tier) {
	static const ImU32 kRarity[] = {
		Rgb(0x6a6156), // 0 Default
		Rgb(0xb0c3d9), // 1 Consumer
		Rgb(0x5e98d9), // 2 Industrial
		Rgb(0x4b69ff), // 3 Mil-Spec
		Rgb(0x8847ff), // 4 Restricted
		Rgb(0xd32ce6), // 5 Classified
		Rgb(0xeb4b4b), // 6 Covert
		Rgb(0xe4ae39), // 7 Contraband
	};
	return kRarity[std::clamp(tier, 0, 7)];
}

const char* RarityName(int tier, int slot) {
	if (slot == CM::Agent) {
		switch (tier) {
		case 3: return T("Distinguished");
		case 4: return T("Exceptional");
		case 5: return T("Superior");
		case 6: return T("Master");
		default: return nullptr;
		}
	}
	switch (tier) {
	case 1: return T("Consumer");
	case 2: return T("Industrial");
	case 3: return T("Mil-Spec");
	case 4: return T("Restricted");
	case 5: return T("Classified");
	case 6: return T("Covert");
	case 7: return T("Contraband");
	default: return nullptr;
	}
}

int WearTierOf(float v) {
	v = Clamp01(v);
	for (int t = 0; t < kWearTiers - 1; ++t)
		if (v < kTierHi[t]) return t;
	return kWearTiers - 1;
}
float WearTierLo(int tier) { return kTierLo[std::clamp(tier, 0, kWearTiers - 1)]; }
float WearTierHi(int tier) { return kTierHi[std::clamp(tier, 0, kWearTiers - 1)]; }
float WearTierPreset(int tier) { return kTierPreset[std::clamp(tier, 0, kWearTiers - 1)]; }

const char* WearTierName(int tier) {
	switch (tier) {
	case 1: return T("Minimal Wear");
	case 2: return T("Field-Tested");
	case 3: return T("Well-Worn");
	case 4: return T("Battle-Scarred");
	default: return T("Factory New");
	}
}

// ------------------------------------------------------------------------------------------ slots

int ActiveSlot(PanelCtx& c) {
	return std::clamp((int)c.Value(kSlotValue, (float)CM::Primary), 0, CM::SlotCount - 1);
}

void SelectSlot(PanelCtx& c, State& st, int slot) {
	float& v = c.Value(kSlotValue, (float)CM::Primary);
	if ((int)v != slot) {
		v = (float)slot;
		ShowFamily(c, kFamilyFollow);
		st.scrollToSel = true;
		c.ui.Touch();
	}
	if (slot == CM::Primary || slot == CM::Secondary || slot == CM::Knife) st.holding = slot;
}

int ShownFamily(PanelCtx& c, const State& st) {
	const int slot = ActiveSlot(c);
	const SlotState& s = st.slot[slot];
	const int g = (int)std::lround(c.Value(kGroupValue, (float)kFamilyFollow));
	if (g == kFamilyStock || (g >= 0 && g < (int)s.groups.size())) return g;
	// Follow the selection: its family, or the stock picks.
	const int selGroup = (s.sel >= 0 && s.sel < (int)s.opts.size()) ? s.opts[(size_t)s.sel].group : -1;
	if (selGroup >= 0) return selGroup;
	bool stock = false;
	for (const Option& o : s.opts) stock = stock || o.group < 0;
	return stock || s.groups.empty() ? kFamilyStock : 0;
}

void ShowFamily(PanelCtx& c, int family) {
	float& v = c.Value(kGroupValue, (float)kFamilyFollow);
	if ((int)std::lround(v) != family) {
		v = (float)family;
		c.ui.Touch();
	}
}

void Sync(PanelCtx& c, State& st) {
	const int frame = ImGui::GetFrameCount();
	if (st.frame == frame) return;
	st.frame = frame;
	const CM& m = c.m.customize;
	const CM::Player* p = m.Target();
	const std::string key = p ? p->key : std::string("none");
	if (key != st.targetKey) Stash(m, st);   // while the loadout still is the old player's
	ReadLoadout(p, st);
	const std::string sig = Signature(p, st);
	if (st.seeded && key == st.targetKey && sig == st.sig && st.catalogRevision == m.catalogRevision) return;
	const bool targetChanged = st.seeded && key != st.targetKey;
	st.seeded = true;
	st.targetKey = key;
	st.sig = sig;
	st.catalogRevision = m.catalogRevision;
	Reseed(c, st, targetChanged);
}

void Discard(State& st) {
	st.seeded = false;
	st.confirmReset = false;
	st.confirmAgents = -1;
}

State& SharedState() {
	static State s;
	return s;
}

void Stash(const CM& m, State& st) {
	if (!st.seeded || !st.dirty) return;
	auto& kept = st.kept[st.targetKey];
	for (int s = 0; s < CM::SlotCount; ++s) {
		kept[(size_t)s] = Kept();
		const CM::Item* it = st.slot[s].touched ? Selected(m, st, s) : nullptr;
		if (it) kept[(size_t)s] = { true, st.loadout[s].def, it->value, st.slot[s].wear };
	}
}

const CM::Item& ItemOf(const CM& m, const State& st, int slot, const Option& o) {
	if (o.item < 0) return st.knifeExtra;
	return m.catalog[slot][(size_t)o.item];
}

const CM::Item* Selected(const CM& m, const State& st, int slot) {
	const SlotState& s = st.slot[slot];
	if (s.sel < 0 || s.sel >= (int)s.opts.size()) return nullptr;
	const Option& o = s.opts[(size_t)s.sel];
	if (o.item >= (int)m.catalog[slot].size()) return nullptr;
	return &ItemOf(m, st, slot, o);
}

bool Carried(const State& st, int slot) {
	if (slot == CM::Primary || slot == CM::Secondary) return st.loadout[slot].def > 0;
	return true;
}

bool IsStock(const CM::Item& it, int slot) {
	return slot != CM::Agent && it.tier <= 0 && it.paint <= 0;
}

ImU32 ItemColor(const CM::Item& it, int slot) {
	if (IsStock(it, slot)) return Ink::Soft;
	if (it.tier >= 0) return RarityColor(it.tier);
	return it.team == 3 ? Tone::TeamCt : (it.team == 2 ? Tone::TeamT : Ink::Body);
}

bool Grouped(int slot) { return slot == CM::Agent || slot == CM::Knife || slot == CM::Gloves; }

const char* SlotCaption(int slot) {
	switch (slot) {
	case CM::Agent: return T("Agent");
	case CM::Primary: return T("Primary");
	case CM::Secondary: return T("Secondary");
	case CM::Knife: return T("Knife");
	default: return T("Gloves");
	}
}

const char* SlotWord(int slot) {
	static const char* const kWords[CM::SlotCount] = { "agent", "primary", "secondary", "knife", "gloves" };
	return kWords[std::clamp(slot, 0, CM::SlotCount - 1)];
}

std::string WeaponName(const CM& m, const State& st, int slot) {
	for (const Option& o : st.slot[slot].opts) {
		const std::string& name = ItemOf(m, st, slot, o).name;
		const size_t cut = name.find(" | ");
		if (cut != std::string::npos && cut > 0) return name.substr(0, cut);
	}
	return slot == CM::Primary ? T("Primary") : T("Secondary");
}

void SplitName(const CM::Item& it, int slot, std::string& base, std::string& variant) {
	const char* sep = GroupSep(slot);
	const size_t cut = it.name.find(sep);
	if (cut == std::string::npos || cut == 0) {
		base.clear();
		variant = it.name;
		return;
	}
	base = it.name.substr(0, cut);
	variant = it.name.substr(cut + std::strlen(sep));
}

bool IsBot(const CM::Player* p) { return p && p->key.compare(0, 5, "ctrl:") == 0; }

bool CanEdit(const CM& m) {
	const CM::Player* p = m.Target();
	return p && !IsBot(p);
}

int PendingCount(const State& st) {
	int n = 0;
	for (const SlotState& s : st.slot) n += s.touched ? 1 : 0;
	return n;
}

// ------------------------------------------------------------------------------------------ wear

bool HasFinish(const CM& m, const State& st, int slot) {
	if (slot == CM::Agent) return false;
	const CM::Item* it = Selected(m, st, slot);
	return it && it->paint > 0;
}

void WearRange(const CM& m, const State& st, int slot, float& lo, float& hi) {
	lo = 0.0f;
	hi = 1.0f;
	if (st.slot[slot].wear.noCap) return;
	if (const CM::Item* it = Selected(m, st, slot)) {
		lo = Clamp01(it->wearMin);
		hi = Clamp01(it->wearMax);
		if (hi < lo) std::swap(lo, hi);
	}
}

float WearValue(const CM& m, const State& st, int slot) {
	const Wear& w = st.slot[slot].wear;
	const float raw = w.preset == kWearCustom ? w.custom : kTierPreset[std::clamp(w.preset, 0, kWearTiers - 1)];
	float lo = 0.0f, hi = 1.0f;
	WearRange(m, st, slot, lo, hi);
	return std::clamp(Clamp01(raw), lo, hi);
}

// ------------------------------------------------------------------------------------------ edits

namespace {

float RawWearOf(const CM& m, const State& st, int slot, const Wear& w) {
	const float raw = w.preset == kWearCustom ? w.custom : kTierPreset[std::clamp(w.preset, 0, kWearTiers - 1)];
	float lo = 0.0f, hi = 1.0f;
	if (!w.noCap) {
		if (const CM::Item* it = Selected(m, st, slot)) {
			lo = Clamp01(it->wearMin);
			hi = Clamp01(it->wearMax);
			if (hi < lo) std::swap(lo, hi);
		}
	}
	return std::clamp(Clamp01(raw), lo, hi);
}

// Normalized dirty state: reverting a slot back to its live item and live wear auto-clears touched & dirty.
void RecomputeTouched(const CM& m, State& st, int slot) {
	SlotState& s = st.slot[slot];
	bool changed = s.sel != s.live;
	if (!changed && HasFinish(m, st, slot)) {
		const float curV = WearValue(m, st, slot);
		const float liveV = RawWearOf(m, st, slot, s.liveWear);
		changed = s.wear.noCap != s.liveWear.noCap || std::fabs(curV - liveV) > 0.0005f;
	}
	s.touched = changed;
	st.dirty = PendingCount(st) > 0;
}

} // namespace

void Pick(const CM& m, State& st, int slot, int opt) {
	SlotState& s = st.slot[slot];
	if (opt < 0 || opt >= (int)s.opts.size()) return;
	SaveWear(m, st, slot);
	s.sel = opt;
	LoadWear(m, st, slot);
	RecomputeTouched(m, st, slot);
	if (slot == CM::Primary || slot == CM::Secondary || slot == CM::Knife) st.holding = slot;
}

void SetWear(const CM& m, State& st, int slot, float value) {
	Wear& w = st.slot[slot].wear;
	w.preset = kWearCustom;
	w.custom = Clamp01(value);
	SaveWear(m, st, slot);
	RecomputeTouched(m, st, slot);
	if (slot == CM::Primary || slot == CM::Secondary || slot == CM::Knife) st.holding = slot;
}

void ToggleCap(const CM& m, State& st, int slot) {
	const float current = WearValue(m, st, slot);
	Wear& w = st.slot[slot].wear;
	w.noCap = !w.noCap;
	w.preset = kWearCustom;
	float lo = 0.0f, hi = 1.0f;
	WearRange(m, st, slot, lo, hi);
	w.custom = std::clamp(current, lo, hi);
	SaveWear(m, st, slot);
	RecomputeTouched(m, st, slot);
}

void RevertSlot(const CM& m, State& st, int slot) {
	SlotState& s = st.slot[slot];
	s.sel = s.live;
	s.wear = s.liveWear;
	SaveWear(m, st, slot);
	s.touched = false;
	st.dirty = PendingCount(st) > 0;
}

// ------------------------------------------------------------------------------------------ pickups

bool SlotPickup(const State& st, int slot) {
	if (slot != CM::Primary && slot != CM::Secondary) return false;
	const CM::Weapon& w = st.loadout[slot];
	return w.def > 0 && w.pickup && !w.ownerSteamId.empty();
}

std::string PickupNote(const State& st, int slot) {
	if (!SlotPickup(st, slot)) return std::string();
	const std::string owner = SlotOwnerName(st, slot);
	return TF("Picked up from {0}. A new finish goes to {0}\xE2\x80\x99s loadout.", owner.c_str());
}

// ------------------------------------------------------------------------------------------ commands

void ApplyStaged(PanelCtx& c, State& st) {
	const CM::Player* p = c.m.customize.Target();
	int n = 0;
	bool own = false;
	for (int s = 0; s < CM::SlotCount; ++s) {
		if (!st.slot[s].touched) continue;
		// A routed pickup changes its owner's loadout, not the target's.
		if (RouteToOwner(p, st, s)) st.edited.insert("steam:" + OwnerSteam(p, st, s));
		else own = true;
		ApplyCommand(c, st, s);
		++n;
	}
	for (SlotState& s : st.slot) {
		if (s.touched) {
			s.live = s.sel;
			s.liveWear = s.wear;
			s.touched = false;
		}
	}
	st.dirty = false;
	if (p && n > 0) {
		if (own) st.edited.insert(p->key);
		st.appliedKey = p->key;
		st.appliedAt = ImGui::GetTime();
		st.appliedCount = n;
	}
}

void ResetToDefault(PanelCtx& c, State& st) {
	const CM& m = c.m.customize;
	const CM::Player* p = m.Target();
	const std::string target = ProfileTarget(p);
	c.act.Run("mirv_filmmaker cosmetics enabled 1");
	// Pickup finishes are stored under the original owner: reset only the held weapon there, keeping
	// that owner's other cosmetics, then clear the target's own profile.
	std::vector<std::string> cleared;
	for (int s : { (int)CM::Primary, (int)CM::Secondary }) {
		if (!RouteToOwner(p, st, s)) continue;
		const std::string owner = OwnerSteam(p, st, s);
		const int def = EffectiveDef(st, s);
		if (owner.empty() || owner == target || def <= 0) continue;
		const std::string key = owner + ":" + std::to_string(def);
		if (std::find(cleared.begin(), cleared.end(), key) != cleared.end()) continue;
		cleared.push_back(key);
		c.act.Run("mirv_filmmaker cosmetics clearWeapon %s %d", owner.c_str(), def);
	}
	if (!target.empty()) c.act.Run("mirv_filmmaker cosmetics clearPlayer %s", target.c_str());
	if (p) st.edited.erase(p->key);
	st.appliedAt = -1.0;
	Reseed(c, st, false);
}

void RandomizeAgents(PanelCtx& c) {
	const CM& m = c.m.customize;
	std::vector<const std::string*> models;
	for (const CM::Item& it : m.catalog[CM::Agent])
		if (!it.model.empty()) models.push_back(&it.model);
	if (models.empty()) return;
	c.act.Run("mirv_filmmaker cosmetics enabled 1");
	c.act.Run("mirv_filmmaker cosmetics agentpool clear");
	// Model paths differ in length: bound the line, not the model count.
	const std::string prefix = "mirv_filmmaker cosmetics agentpool add ";
	std::string batch = prefix;
	for (const std::string* model : models) {
		if (batch != prefix && batch.size() + 1 + model->size() > 240) {
			c.act.RunLine(batch);
			batch = prefix;
		}
		if (batch != prefix) batch += ' ';
		batch += *model;
	}
	if (batch != prefix) c.act.RunLine(batch);
	c.act.Run("mirv_filmmaker cosmetics allplayers agent random");
	c.act.Run("mirv_filmmaker cosmetics uilog [agent] randomize-all pool=%d", (int)models.size());
}

void AgentToAll(PanelCtx& c, const State& st) {
	const CM::Item* it = Selected(c.m.customize, st, CM::Agent);
	const std::string model = (it && !it->model.empty()) ? it->model : std::string("default");
	c.act.Run("mirv_filmmaker cosmetics enabled 1");
	c.act.Run("mirv_filmmaker cosmetics allplayers agent %s", model.c_str());
	c.act.Run("mirv_filmmaker cosmetics uilog [agent] apply-to-all %s", model.c_str());
}

} // namespace Cust
} // namespace Ui
} // namespace Filmmaker
