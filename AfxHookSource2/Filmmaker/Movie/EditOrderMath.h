#pragma once

// The timeline shows three histories: the camera path's curve edits (CameraPath), the graph model's
// (GraphExpModel) and the scene keys' (SceneKeyframeTrack). Each keeps its own undo stack; every step
// carries a stamp from one shared clock, so Ctrl+Z takes the newest edit whichever history holds it and
// Ctrl+Y brings them back in the order they were made. A step keeps its stamp when it moves between
// undo and redo.
//
// One action can edit both sides (camera and scene keys dragged, eased, pasted or deleted together).
// The UI sends its lines in one frame, so a camera step and a scene step of the same frame share a
// stamp and are undone and redone together.
//
// Engine-free. Main thread.

#include <algorithm>
#include <cstdint>

namespace Filmmaker::EditOrder {

// The graph model's steps count as the camera's: only one of the two is in use at a time.
enum class History { None = 0, Camera, Scene, Both };

struct Clock {
	uint64_t last = 0;
	uint64_t frameFirst = 1; // the first stamp this frame can hand out
	History open = History::None; // whose step this frame can still get a partner from the other side

	uint64_t Next(History of) {
		if (open != History::None && open != of) { open = History::None; return last; }
		open = of;
		return ++last;
	}
	void NewFrame() { open = History::None; frameFirst = last + 1; }
	// A step made this frame: another line of the same action joins it instead of adding its own.
	bool FromThisFrame(uint64_t stamp) const { return stamp >= frameFirst; }
};

inline Clock& TheClock() {
	static Clock s_clock;
	return s_clock;
}

inline uint64_t NextStamp(History of) { return TheClock().Next(of); }

// Stamps of the step each history would undo next, 0 when it has none.
inline History NextUndo(uint64_t camera, uint64_t scene) {
	if (!camera && !scene) return History::None;
	if (camera == scene) return History::Both;
	return camera > scene ? History::Camera : History::Scene;
}

// Stamps of the step each history would redo next (0 none). The oldest one goes first. A step undone
// before a newer edit was made in the other history no longer follows from what is on screen, so it is
// not offered.
inline History NextRedo(uint64_t cameraRedo, uint64_t sceneRedo, uint64_t cameraUndo, uint64_t sceneUndo) {
	const uint64_t newest = (std::max)(cameraUndo, sceneUndo);
	const uint64_t c = cameraRedo > newest ? cameraRedo : 0, s = sceneRedo > newest ? sceneRedo : 0;
	if (!c && !s) return History::None;
	if (!c) return History::Scene;
	if (!s) return History::Camera;
	if (c == s) return History::Both;
	return c < s ? History::Camera : History::Scene;
}

} // namespace Filmmaker::EditOrder
