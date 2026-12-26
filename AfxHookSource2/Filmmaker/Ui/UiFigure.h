#pragma once

// Paints the body map of UiFigureMath.h: the person whose parts are pointed at to pick a hit area
// (Ragdolls › per-player death animations). Animations play on the real player model instead
// (UiModelStage.h).
//
// Engine-free.

#include "UiDraw.h"
#include "UiFigureMath.h"

#include <imgui.h>

namespace Filmmaker {
namespace Ui {

struct FigureLook {
	float yaw = 0.0f, pitch = 6.0f;       // degrees
	// These parts take the accent, the rest stay quiet.
	FigurePart selected = FigurePart::None, hovered = FigurePart::None;
	bool allSelected = false;
};

// The camera that fits a person into r. `room` is how many units of height it shows (76 a person standing).
Figure::Camera FigureCamera(const Rect& r, const FigureLook& look, float room = 82.0f);
void DrawFigure(ImDrawList* dl, const Rect& clip, const FigurePose& pose, const Figure::Camera& cam, const FigureLook& look);

} // namespace Ui
} // namespace Filmmaker
