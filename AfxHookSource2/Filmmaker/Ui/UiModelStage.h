#pragma once

// Animations shown on the real player model: Bots, Ragdolls and the Scene editor's animation list. A card
// plays one clip on a stage, and every row of a clip list has the player at its left, in a pose of that
// clip, which moves under the mouse. The host has one model and does the rest (Ui/Host/ModelStage.cpp);
// this draws the card and the rows' pictures.
//
// Engine-free.

#include "UiDraw.h"
#include "UiWidgets.h"

#include <imgui.h>

namespace Filmmaker {
namespace Ui {

enum class ClipLibrary { Actor, Death };

// What to play, and the two lines that say what it is.
struct StageClip {
	ClipLibrary library = ClipLibrary::Actor;
	const char* id = "";        // the pack's name for the clip; "" shows `empty`
	const char* name = "";
	const char* meta = nullptr;
	const char* model = "";     // the agent's model path; "" for a default agent
	double duration = 0.0;      // seconds
	const char* empty = "";
};

// Asked for every frame a stage or a row's picture is on screen.
struct StageRequest {
	Rect rect;                 // where it is drawn, display pixels
	Rect within;               // the part of the panel it scrolls in: opaque, so the model can stand behind it
	const StageClip* clip = nullptr;
	float turn = 0.0f;         // degrees the user turned it by (the stage)
	bool live = false;         // a row under the mouse, or the chosen one
	ImDrawList* dl = nullptr;  // for a host that draws the model itself (the mockup)
	bool retry = false;        // user requested a rebuild after a stalled preview load
};

struct StageReply {
	bool drawn = false;        // the host drew it
	uint64_t texture = 0;      // else the picture of it, 0 while there is none
	ImVec2 uv0, uv1;
	ImVec2 size;               // the picture's own size on screen; the stage fits it without upscaling
	double seconds = 0.0;      // how far into the clip it is
	bool stalled = false;      // retries exhausted with no preview pawn: show unavailable + Refresh
};

struct StageHost {
	StageReply (*stage)(const StageRequest& request) = nullptr;
	StageReply (*thumb)(const StageRequest& request) = nullptr;
};
void SetStageHost(const StageHost& host);

// The card. Dragging sideways on the stage turns the model.
void ModelStageCard(const char* id, Column& col, const StageClip& clip, float stageH = 230.0f);

// The player at the left of a clip's row (ListRowSpec::thumbW = ModelThumbW()).
float ModelThumbW();
void ModelThumb(const Rect& row, const StageClip& clip, bool live);

} // namespace Ui
} // namespace Filmmaker
