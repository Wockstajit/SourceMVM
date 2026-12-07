#pragma once

// The timeline panel and its transport, drawn by the shell in both layouts:
//
//   mode       where                                  what
//   Docked     Studio, full width under the viewer    transport row, tracks column, ruler and lanes
//                                                     (or the graph), whole-demo strip, footer line
//   Slim       Viewfinder, the bottom glass card      transport row and the current round's strip
//   Expanded   Viewfinder, the card opened ("⤢")      the Docked content inside the floating card
//
// The shell owns the panel's frame (fill, border, placement); these functions draw only inside the
// rect they are given. Like a section, the timeline reads the Model and writes only through Actions.
//
// Engine-free.

#include "UiSection.h"

namespace Filmmaker {
namespace Ui {

enum class TimelineMode : uint8_t { Docked, Slim, Expanded };

// The height the shell gives the timeline in each mode, in 1080p px (before S()).
float TimelineHeight(TimelineMode mode);

// Draws the timeline into area. In Slim mode the transport row carries a button that sets
// ui.timelineExpanded; in Expanded mode one that clears it.
void Timeline(PanelCtx& c, const Rect& area, TimelineMode mode);

} // namespace Ui
} // namespace Filmmaker
