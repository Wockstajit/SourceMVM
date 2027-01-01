#pragma once

// Camera › Customize player: the parts the section's files share. CustomizeState.cpp holds the staged
// loadout (what is picked per slot, its wear, what Apply would send) and every console line;
// CustomizeBrowser.cpp draws the inspector's controls (the loadout rows, the finish picker, the wear
// control and the apply bar); CustomizeSection.cpp is the section (the player list, the head, the
// inspector's order, the status).
//
// Edits are STAGED, as in the Panorama modal this replaces: a pick or a wear change only changes the
// state here, and the demo gets the `mirv_filmmaker cosmetics player ...` lines on Apply. Reset and the
// actions for every player write at once. Staged picks are kept per player while another player or
// section shows, and dropped by Discard or when the same player's loadout changes.
//
// Engine-free.

#include "../UiSection.h"

#include <imgui.h>

#include <array>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Cust {

using CM = CustomizeModel;

// ------------------------------------------------------------------------------------------ rarity

// CS2's rarity tier colours (csgostyles.css color-rarity-0..7). Drawn small: a dot beside a name.
ImU32 RarityColor(int tier);
// T(): the tier's name for the slot. Weapons, knives and gloves use "Consumer" .. "Contraband"; agents
// use their own ladder ("Distinguished" .. "Master"). nullptr for tier 0 and below.
const char* RarityName(int tier, int slot);
constexpr int kTierFirst = 1, kTierLast = 7;

// ------------------------------------------------------------------------------------------ wear

// CS2's wear tiers: Factory New 0-0.07, Minimal Wear -0.15, Field-Tested -0.38, Well-Worn -0.45,
// Battle-Scarred -1.
constexpr int kWearTiers = 5;
constexpr int kWearCustom = kWearTiers;   // Wear::preset for a float set by hand
int WearTierOf(float value);
float WearTierLo(int tier);
float WearTierHi(int tier);
float WearTierPreset(int tier);
const char* WearTierName(int tier);       // T()

struct Wear {
	int preset = 0;         // a tier (its preset float) or kWearCustom
	float custom = 0.01f;
	bool noCap = false;     // the finish's float range is off: the whole 0..1 range
};

// ------------------------------------------------------------------------------------------ state

// One entry of a slot's list: a catalog row (or the knife the player carries when the catalog has no
// stock row for it) and the family it belongs to in a grouped slot.
struct Option {
	int item = -1;          // index into the model's catalog[slot]; -1: State::knifeExtra
	int group = -1;         // index into SlotState::groups; -1: a row of its own (the stock picks)
};

struct SlotState {
	std::vector<Option> opts;
	std::vector<std::string> groups;   // the families of a grouped slot (agents, knives, gloves)
	int sel = -1;                      // into opts; -1: the slot is empty
	int live = -1;                     // into opts: what the player has in the demo now
	Wear wear;
	Wear liveWear;                     // wear of what the player has in the demo now (for normalized dirty)
	bool touched = false;              // Apply sends this slot
	char query[96] = {};               // the picker's search
	int rarity = 0;                    // the picker's rarity filter: a tier, 0 for every tier
};

// A slot's staged pick, set aside while another player or section shows.
struct Kept {
	bool has = false;
	int def = 0;            // the weapon the slot held, so a pick never lands on another gun
	std::string value;      // the catalog row
	Wear wear;
};

struct State {
	SlotState slot[CM::SlotCount];
	std::map<std::string, std::array<Kept, CM::SlotCount>> kept;   // per player key
	CM::Item knifeExtra;
	std::map<std::string, Wear> itemWear;   // per slot:value, so a finish keeps its float when you come back
	CM::Weapon loadout[CM::SlotCount];      // the target's loadout, the held weapon filled in
	std::string agentModel;
	std::string targetKey;                  // the target the state was seeded for
	std::string sig;                        // and its loadout
	unsigned catalogRevision = 0;
	int frame = -1;
	bool seeded = false;
	bool dirty = false;
	bool confirmReset = false;
	int confirmAgents = -1;                 // transient All-players confirm (-1 none, 0 randomize, 1 apply-all)
	bool scrollToSel = false;               // the finish list brings the selection into view
	bool listToTop = false;                 // the finish list starts at its top (the search or filter changed)
	bool typing = false;                    // the picker's search has the keyboard (arrows step the list)
	int listLayout = -1;                    // the layout the finish list was last drawn in (a new window scrolls anew)
	int holding = CM::Primary;              // the slot the player has in hand
	int lastTileOpt = -1;                   // double-click quick-apply tracking
	double lastTileAt = -10.0;
	int lastMatchCount = 0;                 // visible finish count in the current picker (for header summary)
	// Kept across reseeds: the players this section applied changes to in this session (their keys),
	// and the last Apply, for the apply bar's "Applied" note.
	std::set<std::string> edited;
	std::string appliedKey;
	double appliedAt = -1.0;
	int appliedCount = 0;
};

// Shared across both Camera › Customize and Config › Customize so staged picks and "Changed" badges stay unified.
State& SharedState();

// UI-only values (PanelCtx::Value): the slot being edited and the family the picker shows for it
// (-1: the family of the selection, -2: the stock picks, 0..: a family).
constexpr const char* kSlotValue = "camera.customize.slot";
constexpr const char* kGroupValue = "camera.customize.group";
constexpr int kFamilyFollow = -1, kFamilyStock = -2;
int ActiveSlot(PanelCtx& c);
void SelectSlot(PanelCtx& c, State& st, int slot);
int ShownFamily(PanelCtx& c, const State& st);   // kFamilyStock or a family index
void ShowFamily(PanelCtx& c, int family);

// Once a frame: reseeds the staged loadout when the target, its loadout or the catalog changed.
void Sync(PanelCtx& c, State& st);
// Drops what is staged (Discard): reseeded from the loadout on the next Sync.
void Discard(State& st);
// Sets the staged picks aside under their player; the reseed for that player brings them back.
void Stash(const CM& m, State& st);

const CM::Item& ItemOf(const CM& m, const State& st, int slot, const Option& o);
const CM::Item* Selected(const CM& m, const State& st, int slot);
bool Carried(const State& st, int slot);   // the slot has something to edit (a firearm only when carried)
bool IsStock(const CM::Item& it, int slot);
ImU32 ItemColor(const CM::Item& it, int slot);
bool Grouped(int slot);
const char* SlotCaption(int slot);         // T(): "Agent", "Primary", ...
const char* SlotWord(int slot);            // the console's: "agent", "primary", ...
std::string WeaponName(const CM& m, const State& st, int slot);   // "AK-47" for a firearm slot
// A catalog name in its two parts: "AK-47" and "Redline", "Karambit" and "Doppler", "FBI" and
// "Variant A". A name without the slot's separator is all variant ("Default CT knife").
void SplitName(const CM::Item& it, int slot, std::string& base, std::string& variant);

// Who can be edited: a bot has no profile, so its loadout cannot be written (agents for every player
// still reach it).
bool IsBot(const CM::Player* p);
bool CanEdit(const CM& m);
int PendingCount(const State& st);

// Wear of a slot's selected finish.
bool HasFinish(const CM& m, const State& st, int slot);
void WearRange(const CM& m, const State& st, int slot, float& lo, float& hi);
float WearValue(const CM& m, const State& st, int slot);

// Edits (staged).
void Pick(const CM& m, State& st, int slot, int opt);
void SetWear(const CM& m, State& st, int slot, float value);
void ToggleCap(const CM& m, State& st, int slot);
void RevertSlot(const CM& m, State& st, int slot);

// Pickups: a firearm that belongs to another player is written to that player's profile.
bool SlotPickup(const State& st, int slot);
std::string PickupNote(const State& st, int slot);   // the loadout row's explanation, "" without a pickup

// Commands.
void ApplyStaged(PanelCtx& c, State& st);
void ResetToDefault(PanelCtx& c, State& st);
void RandomizeAgents(PanelCtx& c);
void AgentToAll(PanelCtx& c, const State& st);

// ------------------------------------------------------------------------------------------ drawing

void LoadoutRows(PanelCtx& c, Column& col, State& st);
const char* PickerTitle(PanelCtx& c, const State& st);   // "AK-47 finish", "Knife", "Gloves", "Agent"
void PickerControls(PanelCtx& c, Column& col, State& st);
void FinishList(PanelCtx& c, Column& col, State& st, float height);   // height in 1080p px
float WearBlockHeight(PanelCtx& c, const State& st, float availW);    // 1080p px, gaps included
void WearBlock(PanelCtx& c, Column& col, State& st);
constexpr float kApplyBarH = 42.0f;                                 // 1080p px, gaps included
void ApplyBar(PanelCtx& c, Column& col, State& st);

} // namespace Cust
} // namespace Ui
} // namespace Filmmaker
