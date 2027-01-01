#pragma once

// A HUD is something drawn over the game picture on its own, whether or not the editor is open: the
// camera marker's settings card and prompt banner, the movie director HUD, the true-aim crosshair, the
// FX debug squares, the viewport debug readout. They replace the Panorama HUD scripts of the same
// names.
//
// The shell draws every visible HUD each frame over Shell::GameRect(): Studio's viewer frame while the
// editor is open in Studio, the whole screen otherwise. HUDs draw under the editor's panels and cards.
// Nothing draws while a render records (unless the HUD says it belongs in renders) or while blackout
// (F8) is on, except the note that says how to leave it.
//
// A display-only HUD draws on ImGui's background draw list and never takes the pointer. An interactive
// one (Interactive() true while it shows) opens its own window over the game rect, the way
// Sections/FollowPicker.cpp does, and while it shows the host keeps CS2's mouse-look off it.
//
// HUDs read Model::hud (Model/HudModel.h) and write through Actions, like sections. Each lives in its
// own file in Huds/, listed in Huds/UiHuds.cpp.
//
// Engine-free.

#include "UiSection.h"

#include <vector>

namespace Filmmaker {
namespace Ui {

class Hud {
public:
	virtual ~Hud() = default;

	virtual const char* Key() const = 0;                 // "marker", "movie", ...
	// Whether it draws this frame.
	virtual bool Visible(PanelCtx& c) = 0;
	// Whether it takes the pointer this frame (only asked while Visible).
	virtual bool Interactive(PanelCtx&) { return false; }
	// Whether it belongs in the recorded frames (only asked while a render records).
	virtual bool InRenders(PanelCtx&) { return false; }
	// Whether it draws through the blackout (F8), which clears everything else.
	virtual bool InBlackout(PanelCtx&) { return false; }
	virtual void Draw(PanelCtx& c, const Rect& game) = 0;
};

// Every HUD, in drawing order (Huds/UiHuds.cpp).
const std::vector<Hud*>& Huds();

} // namespace Ui
} // namespace Filmmaker
