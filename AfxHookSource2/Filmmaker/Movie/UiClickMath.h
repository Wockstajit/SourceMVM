#pragma once

// Where the mouse belongs inside a workspace (Camera Editor, demo Config), decided by where you
// click -- there is no mouse toggle:
//   * click the game preview  -> GAME: the click is the camera's (CS2's look-around drag, or our
//                                free cam), and our panels stop catching clicks;
//   * click anywhere else     -> UI: the click goes to the panel.
// The wheel follows the same split: over the preview it steps CS2's camera (first person / chase /
// free cam), over a panel it scrolls that panel. Outside a workspace the whole window is the game.
//
// In game mode the arrow stays free and visible between looks, so the click position is where the
// user aimed. While a look is in progress the free cam pins a hidden cursor to the window centre --
// inside the preview -- so such a click answers "game" by position alone.
//
// MODULAR layout (Panorama/UiLayout.h): the game is the whole window and the panels float over it,
// so the "preview" is the whole client area and `onPanel` says the point is on a window, the header
// bar or a dock. A point on a panel is never the game's, whatever is behind it.
//
// Engine-free so Automation/tests/ui-click-math-tests.cpp can pin it; MovieMode gathers the inputs.
// An unknown preview rect answers "leave it as it is": a click or notch that cannot be placed
// never flips the mode.

namespace Filmmaker {
namespace UiClick {

struct Rect {
	bool valid = false;
	float x0 = 0, y0 = 0, x1 = 0, y1 = 0; // client px, x1/y1 exclusive
	bool Contains(float x, float y) const { return valid && x >= x0 && x < x1 && y >= y0 && y < y1; }
};

struct Input {
	bool uiModeOn = false;  // the UI has the mouse right now
	bool workspace = false; // Camera Editor or demo Config is open
	Rect preview;           // the workspace's game preview
	bool popupOpen = false; // a popup that covers the window (Editor Settings) is up
	bool viewEdit = false;  // the workspace edits in the preview (Config's ENVIRONMENT tab)
	bool onPanel = false;   // MODULAR layout: the point is on a floating panel, not the game
	float x = 0, y = 0;     // the click / wheel position, client px
};

// The point is the game's: inside the preview and not on a panel floating over it.
inline bool InGame(const Input& in) {
	return !in.onPanel && in.preview.Contains(in.x, in.y);
}

// GAME mode, a click on a panel: hand the mouse to the UI and give the panel the click. With a
// popup up, every click is the popup's, even one over the preview it sits on.
inline bool ClickSwitchesToUiMode(const Input& in) {
	if (!in.workspace || in.uiModeOn) return false;
	if (in.popupOpen) return true;
	return in.preview.valid && !InGame(in);
}

// UI mode, a click in the preview: hand the mouse to the camera; the click carries on to the game.
// Not while the workspace edits in the preview: there a left click picks and drags scene objects.
inline bool ClickSwitchesToGameMode(const Input& in) {
	return in.workspace && in.uiModeOn && !in.popupOpen && !in.viewEdit && InGame(in);
}

// While the workspace edits in the preview, the left button is the editor's, so looking around is
// the right button: held in the preview, it hands the mouse to the camera until it is released.
inline bool RightPressLooks(const Input& in) {
	return in.workspace && in.viewEdit && in.uiModeOn && !in.popupOpen && InGame(in);
}

// A right press that waits to see what it is (RightPressLooks): let go within kRightLookHoldMs
// without moving more than kRightLookSlopPx (Manhattan) and it is a click; held or moved, it
// becomes the look. Shared by CS2 (MovieMode) and the CS:S hook, so both games feel the same.
constexpr int kRightLookHoldMs = 200;
constexpr int kRightLookSlopPx = 4;
inline bool RightPressBecomesLook(int heldMs, int dx, int dy) {
	const int moved = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
	return heldMs >= kRightLookHoldMs || moved > kRightLookSlopPx;
}

// While a camera path PLAYS (or is about to), the path flies the camera. A press in the preview
// must neither flip the workspace to GAME mode -- free-look would fight the path for the view --
// nor reach CS2, whose right-click look-around and left-click player step both take the pointer.
// Either button, either mouse mode; panels and popups keep their clicks. The caller swallows the
// matching release too.
inline bool PathPlaybackSwallowsPress(const Input& in, bool pathPlaying) {
	return pathPlaying && in.workspace && !in.popupOpen && InGame(in);
}

// Does this wheel notch step CS2's camera (true) or scroll the panel under it (false)?
inline bool WheelCyclesCamera(const Input& in) {
	if (!in.workspace) return !in.onPanel;
	return !in.popupOpen && InGame(in);
}

// A rect given as window fractions (how the workspaces publish their preview) in client px.
inline Rect FromFractions(float fx0, float fy0, float fx1, float fy1, float clientW, float clientH) {
	Rect r;
	r.valid = clientW > 0 && clientH > 0 && fx1 > fx0 && fy1 > fy0;
	r.x0 = fx0 * clientW; r.y0 = fy0 * clientH; r.x1 = fx1 * clientW; r.y1 = fy1 * clientH;
	return r;
}

} // namespace UiClick
} // namespace Filmmaker
