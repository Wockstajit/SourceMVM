#pragma once

// Config › Bots: the card bodies the section (BotsSection.cpp) draws, and the summaries its list and
// head read. Takes (the transport, the take rows and the selected take), Playback, Solid objects and
// Gun randomness live in BotsCards.cpp; Actors and animations is the actor group in BotsCards.cpp and
// then the animation picker in BotsPicker.cpp. The console lines are the ones the Panorama BOTS tab
// sent (ConfigHudBotsTabJs.h, ConfigHudActorAnimPickerJs.h).
//
// The cards follow the test loop: record a take, see what will play, play it, then the actor tools,
// then the rules (solid props, gun randomness). Bots need a private match (a demo has no server to put
// them on); the section stays outside one and its controls are disabled in place.
//
// Engine-free.

#include "BotsDeck.h"
#include "EffectsButtonRow.h"
#include "LookUi.h"

#include "../Model/BotsModel.h"

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Bots {

constexpr const char* kDot = " \xC2\xB7 ";

enum Card { kTakes = 0, kPlayback, kActors, kObjects, kGun, kCardCount };

// The selected card and take: UI-only state, kept with the shell's values so a layout switch keeps it.
int SelectedCard(PanelCtx& c);
void SelectCard(PanelCtx& c, int card);
int SelectedTake(PanelCtx& c);          // the first take until another is picked; -1 with no takes
void SelectTake(PanelCtx& c, int take);

// What the picker holds for this game session (the Panorama closure's variables). Not saved.
struct Picker {
	std::string clip;                    // the selected clip's id
	std::string hover;                   // the clip under the mouse last frame: the preview shows it first
	int target = -1;                     // the take "Assign to bot" writes to (-1: the open take, else the first)
	bool loop = true;
	float start = 0.0f, duration = 0.0f, blendIn = 0.14f, blendOut = 0.22f;
	int category = -1;                   // -1 all, else BotsModel::ClipCategory
	int source = 0;                      // 0 all, 1 grunt, 2 heavy, 3 suppressor, 4 metrocop
	char query[48] = {};
	int top = 0;                         // first row of the page
	bool catalogAsked = false;
	// The filter's result, rebuilt when its inputs change.
	std::vector<int> filtered;
	std::string filterSig;
	// Double-click on a clip row.
	std::string lastClick;
	double lastClickAt = -10.0;
};
Picker& LocalPicker();

// Opens the Actors and animations card, aimed at take (or at no take with -1).
void OpenPicker(PanelCtx& c, int take);

// Cancels any armed in-place confirmation (delete take, load scene, clear all takes). True if one was armed.
bool CancelPendingConfirm();
// Clears transient confirmation state when leaving the Bots section.
void ClearTransientState();

// "Bots need a private match ..." when they cannot be used here; nothing otherwise.
void UnavailableNote(PanelCtx& c, Column& col);

// The gun names the panel shows for a weapon class ("weapon_ak47" -> "AK-47").
const char* WeaponName(const std::string& cls);

// m:ss
const char* Clock(float seconds);

// The status sentence the scene card leads with (and the status line repeats).
std::string StatusSentence(const BotsModel& m);

void TakesCard(PanelCtx& c, Column& col);
void PlaybackCard(PanelCtx& c, Column& col);
void ActorsCard(PanelCtx& c, Column& col);
void PickerCard(PanelCtx& c, Column& col);   // the animation picker, the second half of ActorsCard
void ObjectsCard(PanelCtx& c, Column& col);
void GunCard(PanelCtx& c, Column& col);

std::string TakesCardSummary(const BotsModel& m);   // what the Takes row in the list says
std::string PlaybackSummary(const BotsModel& m);
std::string TakesSummary(const BotsModel& m);
std::string PickerSummary(const BotsModel& m);
std::string ObjectsSummary(const BotsModel& m);
std::string GunSummary(const BotsModel& m);

} // namespace Bots
} // namespace Ui
} // namespace Filmmaker
