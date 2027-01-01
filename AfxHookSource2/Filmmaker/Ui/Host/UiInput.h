#pragma once

// Input for the native UI. Messages arrive on the window thread (new_Afx_WindowProc in
// WindowInputHooks.cpp); they are queued and fed to ImGui at the start of the next main frame.
//
// Who gets a message, while the UI is drawn:
//   a press on a panel (or anywhere while an ImGui popup is open), and its release   the UI only
//   the wheel over a panel (or while a press on a panel is held)                     the UI only
//   keys and characters while a text field is active, and Esc                        the UI only
//   the timeline's own shortcuts while the pointer is over it (TimelineTakesKey)     the UI only
//   pointer moves, other keys, and every press on the game picture                   both / the game
//   a right press on a look-through view (a section's view over the game)            the game; a short
//                                                                                    one also reaches
//                                                                                    the UI as a click
//   anything while a camera is repositioned (NativeUiInput_SetCameraGrab)             the game only
// So a click on the game in Viewfinder (or in Studio's viewer) still flies the free cam or steps
// players exactly as without the UI, and director hotkeys keep working while no field is typed in.
// A press on the game picture is a hold: CS2 takes the mouse for it (MouseCapture_OnGameClick), and
// its release hands the pointer back to the UI (MouseCapture_ReleaseForUi).
//
// Where the panels are comes from the last main frame (Publish): the rects of ImGui's windows. The
// window thread hit-tests a press against them, so a fast click lands where it was aimed even before
// ImGui has seen the pointer arrive.
//
// Not engine-free (Win32).

#include <imgui.h>

#include <vector>

namespace Filmmaker {

// Window thread. Offered every message after the foreign-UI gate (CS2's pause menu, the ReShade
// overlay). True when the message is the native UI's alone: the caller returns outResult without
// passing it on. consoleOpen: CS2's console is up and keeps the keyboard and the pointer.
bool NativeUiInput_OnWindowMessage(void* hwnd, unsigned msg, unsigned long long wParam, long long lParam, bool consoleOpen,
	long long& outResult);
// Raw input thread: a button went up while the game held the mouse (no WM_xBUTTONUP comes then).
// Ends a press on the game picture the same way its message would.
void NativeUiInput_OnRawButtonUp(int button);
// Any thread: the native UI is drawn, and the pointer (GetCursorPos) is on one of its panels or a
// popup is open. The raw-input wheel filter asks it so CS2 does not also get the notch.
bool NativeUiInput_PointerOnUi();
// Any thread: the native UI is drawn this frame.
bool NativeUiInput_Visible();
// Main thread, once a frame: a camera is being flown to a new place (the follow camera's or a path
// key's Reposition). While it is, the mouse, the wheel and every key (Esc included) are the game's:
// the free cam flies with mouse look and W A S D, a left click sets the place and Esc cancels
// (MovieMode). The UI keeps drawing but sees no pointer and no keys. Starting it takes the mouse for
// the camera; ending it hands the pointer back to the UI.
void NativeUiInput_SetCameraGrab(bool on);
bool NativeUiInput_CameraGrab();

namespace Ui {

// lookThrough: a section's view over the game picture (its window is named with kGameViewWindow,
// UiSection.h). Holding the right button there looks around as it does on the bare game picture.
struct PanelRect { float x0, y0, x1, y1; bool lookThrough = false; };

// Bitmask of active UI shortcut scopes published each frame so WndProc consumes UI-owned
// chords/keys without leaking them into CS2 or MovieMode.
enum UiKeyScope : unsigned {
	KeyScope_None        = 0,
	KeyScope_ShellSearch = 1u << 0, // Ctrl+K (published ONLY when editor open && !live!) + 150ms predictive text latch
	KeyScope_GlobalUndo  = 1u << 1, // Ctrl+Z, Ctrl+Shift+Z, Ctrl+Y
	KeyScope_SectionEdit = 1u << 2, // Delete, Ctrl+D, Ctrl+C, Ctrl+V
	KeyScope_ArrowNav    = 1u << 3, // Up/Down/Left/Right/Enter (browser/search/popups)
	KeyScope_Escape      = 1u << 4, // Esc (editor open, ImGui popup, or interactive MarkerHud card; NOT closed-editor MovieHud)
	KeyScope_UiCursor    = 1u << 5, // Full UI/modal owns cursor on game-press/reposition end (NOT closed-editor MovieHud)
};

// Main thread, start of the frame: feeds what the window thread queued. pointerAvailable false:
// the pointer belongs to the camera (CS2 holds the mouse), so ImGui sees no pointer at all.
void InputApply(ImGuiIO& io, bool pointerAvailable);
// Main thread, closed-UI fast-path: drops any stale queued events without requiring an ImGui frame.
void InputDiscard();
// Main thread, after the frame: what the window thread routes by until the next one.
// timelineKeys: ShellState::timelineKeys.
void InputPublish(bool visible, bool wantText, bool popupOpen, const std::vector<PanelRect>& panels,
	int timelineKeys = 0, unsigned keyScope = KeyScope_None, int mouseCursor = ImGuiMouseCursor_Arrow);
// Any thread (lock-free): true while the UI is actively accepting typed input (never while
// CameraGrab owns the keyboard).
bool InputWantsText();
// Any thread (lock-free): true during/immediately after VK_PROCESSKEY IME composition (60ms guard).
bool InputImeGuardActive();
// Any thread: clears orphaned game/UI button and key holds safely across threads (e.g. when a
// foreign UI opens, world is covered, or Live cursor hands back to the player).
void InputClearHolds(const char* why);
// The ImGuiKey a virtual-key code arrives as, 0 for one the UI is never sent.
int InputKeyOf(int vk);
// Main thread: the window thread's capture state, for `mirv_filmmaker ui status` and the log.
struct InputState {
	bool visible = false, wantText = false, popupOpen = false;
	int panels = 0;
	bool pressOnUi = false;    // a press that went to the UI is held
	bool pressOnGame = false;  // a press that went to the game is held
	unsigned long long consumed = 0, passed = 0; // mouse and key messages, since start
};
InputState InputStatus();

} // namespace Ui
} // namespace Filmmaker
