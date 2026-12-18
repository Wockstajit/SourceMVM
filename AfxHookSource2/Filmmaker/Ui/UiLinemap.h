#pragma once

// The line map: a faint topographic contour map over a fine grid, with grid cells that light up and
// fade out again, washed in the workspace accent. Studio draws it in the frame around the game viewer,
// where the old Panorama editor showed CS2's animated line map behind its preview, and (through the
// panels' fill) as a whisper under the side columns.
//
// The pattern is our own: contours of a domain-warped periodic noise field, baked once per font atlas
// build into a custom rect of the atlas. Both renderers (the game's D3D11 and the mockup's WebGL)
// already draw the atlas, so the map needs no texture or shader of its own. The tile repeats from the
// screen's origin, so separate rects drawn side by side join without a seam.
//
// Engine-free.

#include "UiDraw.h"

#include <imgui.h>

namespace Filmmaker {
namespace Ui {

struct LinemapData {
	int rect = -1;
	int fine = 8;
	int tile = 384;
	bool ready = false;
	ImVec2 uv0 = ImVec2(0.0f, 0.0f);
	ImVec2 uv1 = ImVec2(0.0f, 0.0f);
};

// Fonts::Build calls these: Reserve before the atlas is built (after its Clear), Bake after.
void Linemap_Reserve(ImFontAtlas* atlas, float scale);
void Linemap_Bake(ImFontAtlas* atlas);

// Thread-safe variants for building a font atlas on a worker thread, then adopting on the main thread.
void Linemap_Reserve(ImFontAtlas* atlas, float scale, LinemapData& out);
void Linemap_Bake(ImFontAtlas* atlas, LinemapData& data);
void Linemap_Adopt(const LinemapData& data);

// Fills r with the map in `tint` (its alpha is how strong the contour lines are); `time` in seconds
// drives the cells that light up. Nothing before the first bake.
void Linemap_Draw(ImDrawList* dl, const Rect& r, ImU32 tint, double time);

} // namespace Ui
} // namespace Filmmaker
