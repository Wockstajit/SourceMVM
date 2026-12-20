#pragma once

// The bot takes as the private-match layout shows them: the same state, the same console lines and the
// same take rows Config > Bots uses (BotsCards.cpp owns them), so the test bar and the floating takes
// card in Shell::Live never carry a second copy of the record and play loop.
//
// Engine-free.

#include "../UiSection.h"
#include "../UiWidgets.h"

#include <string>

namespace Filmmaker {
namespace Ui {
namespace Bots {

// The record and play loop. Recording closes the UI (it needs the game); the rest keep it open.
void RecordTake(PanelCtx& c);
void StopTakes(PanelCtx& c);
void PlayTakes(PanelCtx& c);
void ToggleLoop(PanelCtx& c);

// What the bots are doing now, for a status chip: "Recording 0:12", "Playing 0:04 of 0:09", "Ready",
// "No takes yet". The tone is the chip's dot colour, Progress the played share of the scene (-1 when
// no pass is running) and Active whether a take is recording or a pass is running.
// StateLabel is the words ("Recording", "Playing", "Ready"), StateClock the changing time ("0:12",
// "0:04 / 0:09", "" when none), StateTitle both in one string for a summary line. StateRow draws the label
// on the left and the clock right-aligned in a slot as wide as the widest clock (tabular figures), so a
// running clock never moves anything; a bar that lays out around it reserves StateSlotWidth() and
// StateLabelWidth(role) (the widest label), never the current text's width.
std::string StateLabel(const BotsModel& m);
std::string StateClock(const BotsModel& m);
std::string StateTitle(const BotsModel& m);
void StateRow(ImDrawList* dl, const Rect& r, const BotsModel& m, bool ok, FontRole labelRole);
float StateSlotWidth();
float StateLabelWidth(FontRole role);
ImU32 StateTone(const BotsModel& m);
float Progress(const BotsModel& m);
bool Active(const BotsModel& m);

// How many takes the next pass plays, and how long it is.
int PlayCount(const BotsModel& m);

// The take rows (one per take: its side, length, guns, a switch that leaves it out of the pass), the
// plan for the next pass, Loop, and a way into Config > Bots. The floating takes card's body.
void Deck(PanelCtx& c, Column& col);

} // namespace Bots
} // namespace Ui
} // namespace Filmmaker
