// Input routing for the native UI. See UiInput.h.

#include "UiInput.h"

#include "../../Debug/MvmDebugLog.h"
#include "../../Input/Keybinds.h"
#include "../../MouseCapture.h"
#include "../UiTimeline.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <bitset>
#include <cfloat>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace Filmmaker {

namespace {

enum class EvKind : unsigned char { Pos, Button, Wheel, Key, Char, Focus };

struct Ev {
	EvKind kind = EvKind::Pos;
	unsigned char mods = 0;  // bit 0 ctrl, 1 shift, 2 alt, 3 super, as GetKeyState saw them
	bool hasMods = false;    // false for EvKind::Pos / off-thread raw releases (no GetKeyState call)
	bool down = false;
	int a = 0, b = 0;        // Pos: x y. Button: index. Key: vk, scancode. Char: utf-16 unit. Focus: focused
	float fx = 0.0f, fy = 0.0f; // Wheel
};

std::mutex g_queueMutex;
std::vector<Ev> g_queue;
std::atomic<bool> g_queueNonEmpty{ false };

// Published by the main thread once a frame.
std::atomic<bool> g_visible{ false };
std::atomic<bool> g_wantText{ false };
std::atomic<int> g_timelineKeys{ 0 };
std::atomic<unsigned> g_keyScope{ Ui::KeyScope_None };
std::atomic<int> g_cursor{ ImGuiMouseCursor_Arrow };
std::atomic<bool> g_popup{ false };
std::atomic<bool> g_grab{ false };   // a camera is being repositioned: input is the game's (SetCameraGrab)
std::atomic<unsigned long long> g_pendingTextUntilMs{ 0 }; // 150ms predictive typing latch on Ctrl+K
std::atomic<unsigned long long> g_imeGuardUntilMs{ 0 };    // 60ms VK_PROCESSKEY IME guard
std::atomic<unsigned> g_clearHoldsEpoch{ 0 };
std::mutex g_rectMutex;
std::vector<Ui::PanelRect> g_panels;

// Cross-thread button hold state (window thread + raw-input thread). Atomic per button so
// NativeUiInput_OnRawButtonUp / EndGamePress never data-race with WndProc.
std::atomic<bool> g_pressOnUi[3]{};
std::atomic<bool> g_pressOnGame[3]{};
std::atomic<bool> g_anyPressOnUi{ false }, g_anyPressOnGame{ false };
std::atomic<unsigned long long> g_consumed{ 0 }, g_passed{ 0 };

// Window thread only.
std::bitset<256> g_keyTaken;
std::bitset<256> g_keyPassedToGame;
unsigned g_seenClearHoldsEpoch = 0;

constexpr ULONGLONG kPredictiveTextMs = 150;
constexpr ULONGLONG kImeGuardMs = 60;
constexpr int kLookDragSlopSq = 16; // 4px drag slop for LookThrough right-click vs flick-look

bool PredictiveTextActive() {
	const unsigned long long until = g_pendingTextUntilMs.load(std::memory_order_relaxed);
	return until != 0 && GetTickCount64() <= until;
}

unsigned char CurrentMods() {
	unsigned char m = 0;
	if (GetKeyState(VK_CONTROL) & 0x8000) m |= 1;
	if (GetKeyState(VK_SHIFT) & 0x8000) m |= 2;
	if (GetKeyState(VK_MENU) & 0x8000) m |= 4;
	if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) m |= 8;
	return m;
}

int ResolveModVk(int vk, long long lParam) {
	const bool ext = (lParam & (1LL << 24)) != 0;
	if (vk == VK_CONTROL) return ext ? VK_RCONTROL : VK_LCONTROL;
	if (vk == VK_MENU) return ext ? VK_RMENU : VK_LMENU;
	if (vk == VK_SHIFT) {
		const UINT sc = (UINT)((lParam >> 16) & 0xff);
		const UINT mapped = MapVirtualKeyW(sc, MAPVK_VSC_TO_VK_EX);
		return mapped == VK_RSHIFT ? VK_RSHIFT : VK_LSHIFT;
	}
	return vk;
}

HCURSOR CursorForImGui(int cursor) {
	static HCURSOR s_arrow = LoadCursor(nullptr, IDC_ARROW);
	static HCURSOR s_ibeam = LoadCursor(nullptr, IDC_IBEAM);
	static HCURSOR s_all = LoadCursor(nullptr, IDC_SIZEALL);
	static HCURSOR s_ns = LoadCursor(nullptr, IDC_SIZENS);
	static HCURSOR s_ew = LoadCursor(nullptr, IDC_SIZEWE);
	static HCURSOR s_nesw = LoadCursor(nullptr, IDC_SIZENESW);
	static HCURSOR s_nwse = LoadCursor(nullptr, IDC_SIZENWSE);
	static HCURSOR s_hand = LoadCursor(nullptr, IDC_HAND);
	static HCURSOR s_no = LoadCursor(nullptr, IDC_NO);
	switch (cursor) {
	case ImGuiMouseCursor_None: return nullptr;
	case ImGuiMouseCursor_TextInput: return s_ibeam;
	case ImGuiMouseCursor_ResizeAll: return s_all;
	case ImGuiMouseCursor_ResizeNS: return s_ns;
	case ImGuiMouseCursor_ResizeEW: return s_ew;
	case ImGuiMouseCursor_ResizeNESW: return s_nesw;
	case ImGuiMouseCursor_ResizeNWSE: return s_nwse;
	case ImGuiMouseCursor_Hand: return s_hand;
	case ImGuiMouseCursor_NotAllowed: return s_no;
	default: return s_arrow;
	}
}

void Push(Ev ev, bool readMods = true) {
	if (readMods && ev.kind != EvKind::Pos) {
		ev.mods = CurrentMods();
		ev.hasMods = true;
	}
	std::lock_guard<std::mutex> lk(g_queueMutex);
	// Coalesce consecutive cursor moves so high-polling-rate mice (1-8 kHz) do not pile up
	// thousands of stale Pos events between frames.
	if (ev.kind == EvKind::Pos && !g_queue.empty() && g_queue.back().kind == EvKind::Pos) {
		g_queue.back().a = ev.a;
		g_queue.back().b = ev.b;
		return;
	}
	// A stalled main thread (a level load) must not grow this without end; moves are the ones to lose.
	if (g_queue.size() >= 4096 && ev.kind == EvKind::Pos) return;
	g_queue.push_back(ev);
	g_queueNonEmpty.store(true, std::memory_order_release);
}

void PushPos(int x, int y) { Ev e; e.kind = EvKind::Pos; e.a = x; e.b = y; Push(e, false); }

enum class Hit : unsigned char { None, Panel, LookThrough };

// What a press at x, y lands on: a panel (or an open popup), a look-through view and nothing else, or
// the bare game picture.
Hit HitAt(float x, float y) {
	if (g_popup.load(std::memory_order_relaxed)) return Hit::Panel;
	std::lock_guard<std::mutex> lk(g_rectMutex);
	Hit hit = Hit::None;
	for (const Ui::PanelRect& r : g_panels) {
		if (!(x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1)) continue;
		if (!r.lookThrough) return Hit::Panel;
		hit = Hit::LookThrough;
	}
	return hit;
}

bool OnPanel(float x, float y) { return HitAt(x, y) != Hit::None; }

// A right press on a look-through view goes to the game for its look-around. A short one without
// drag (>4px slop) is also the view's own click (a pick, its menu): on release it reaches the UI
// as a click where it was pressed, preserving press-time modifiers even from the raw-input thread.
// Guarded by g_lookMutex so window-thread presses and raw-input-thread releases cannot race.
struct LookPress {
	bool held = false;
	int x = 0, y = 0;
	unsigned char mods = 0;
	bool dragged = false;
	ULONGLONG at = 0;
};
std::mutex g_lookMutex;
LookPress g_lookPress;
std::atomic<bool> g_lookHeld{ false };
constexpr ULONGLONG kLookClickMs = 250;

void NoteLookMove(HWND hwnd, int x, int y) {
	if (!g_lookHeld.load(std::memory_order_relaxed)) return;
	// Ignore CS2's synthetic center-cursor warp when raw mouse capture starts so a stationary short
	// right-click is not misclassified as a drag.
	RECT rc = {};
	if (hwnd && GetClientRect(hwnd, &rc)) {
		const int cx = (rc.left + rc.right) / 2;
		const int cy = (rc.top + rc.bottom) / 2;
		if (std::abs(x - cx) <= 2 && std::abs(y - cy) <= 2) return;
	}
	std::lock_guard<std::mutex> lk(g_lookMutex);
	if (!g_lookPress.held || g_lookPress.dragged) return;
	const int dx = x - g_lookPress.x;
	const int dy = y - g_lookPress.y;
	if (dx * dx + dy * dy > kLookDragSlopSq) g_lookPress.dragged = true;
}

void EndLookPress(bool fromWindowThread) {
	int lx = 0, ly = 0;
	unsigned char lmods = 0;
	bool dragged = false;
	ULONGLONG at = 0;
	{
		std::lock_guard<std::mutex> lk(g_lookMutex);
		if (!g_lookPress.held) return;
		g_lookPress.held = false;
		g_lookHeld.store(false, std::memory_order_relaxed);
		lx = g_lookPress.x;
		ly = g_lookPress.y;
		lmods = g_lookPress.mods;
		dragged = g_lookPress.dragged;
		at = g_lookPress.at;
	}
	if (dragged || GetTickCount64() - at > kLookClickMs) return;
	PushPos(lx, ly);
	Ev e;
	e.kind = EvKind::Button;
	e.a = 1;
	e.mods = fromWindowThread ? CurrentMods() : lmods;
	e.hasMods = true;
	e.down = true;
	Push(e, false);
	e.down = false;
	Push(e, false);
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("nativeui.input", "short right press on a view at %d,%d -> UI click", lx, ly);
}

void SyncHeldFlags() {
	g_anyPressOnUi.store(
		g_pressOnUi[0].load(std::memory_order_relaxed)
			|| g_pressOnUi[1].load(std::memory_order_relaxed)
			|| g_pressOnUi[2].load(std::memory_order_relaxed),
		std::memory_order_relaxed);
	g_anyPressOnGame.store(
		g_pressOnGame[0].load(std::memory_order_relaxed)
			|| g_pressOnGame[1].load(std::memory_order_relaxed)
			|| g_pressOnGame[2].load(std::memory_order_relaxed),
		std::memory_order_relaxed);
}

void ResetHeld(const char* why) {
	const bool any = g_anyPressOnUi.load(std::memory_order_relaxed)
		|| g_anyPressOnGame.load(std::memory_order_relaxed)
		|| g_keyTaken.any()
		|| g_keyPassedToGame.any();
	for (int i = 0; i < 3; ++i) {
		g_pressOnUi[i].store(false, std::memory_order_relaxed);
		g_pressOnGame[i].store(false, std::memory_order_relaxed);
	}
	{
		std::lock_guard<std::mutex> lk(g_lookMutex);
		g_lookPress.held = false;
		g_lookPress.dragged = false;
		g_lookHeld.store(false, std::memory_order_relaxed);
	}
	g_pendingTextUntilMs.store(0, std::memory_order_relaxed);
	g_keyTaken.reset();
	g_keyPassedToGame.reset();
	SyncHeldFlags();
	if (any && MvmDebugLog_Active()) MvmDebugLog_Linef("nativeui.input", "held presses cleared (%s)", why);
}

// A press on the game picture ended: once no button holds the game, the pointer is the UI's again
// when a full UI/modal owns the cursor (KeyScope_UiCursor — not a closed-editor MovieHud pill).
// Returns false when that button had no press on the game. Atomic exchange avoids cross-thread races
// between WndProc and NativeUiInput_OnRawButtonUp.
bool EndGamePress(int b, const char* why) {
	if (b < 0 || b > 2) return false;
	if (!g_pressOnGame[b].exchange(false, std::memory_order_acq_rel)) return false;
	SyncHeldFlags();
	if (g_visible.load(std::memory_order_relaxed)
		&& (g_keyScope.load(std::memory_order_relaxed) & Ui::KeyScope_UiCursor) != 0
		&& !g_anyPressOnGame.load(std::memory_order_relaxed)) {
		MouseCapture_ReleaseForUi(why);
		if (MvmDebugLog_Active()) MvmDebugLog_Linef("nativeui.input", "game press %d ended (%s): pointer back to the UI", b, why);
	}
	return true;
}

ImGuiKey KeyFromVk(int vk) {
	if (vk >= '0' && vk <= '9') return (ImGuiKey)(ImGuiKey_0 + (vk - '0'));
	if (vk >= 'A' && vk <= 'Z') return (ImGuiKey)(ImGuiKey_A + (vk - 'A'));
	if (vk >= VK_F1 && vk <= VK_F12) return (ImGuiKey)(ImGuiKey_F1 + (vk - VK_F1));
	if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return (ImGuiKey)(ImGuiKey_Keypad0 + (vk - VK_NUMPAD0));
	switch (vk) {
	case VK_TAB: return ImGuiKey_Tab;
	case VK_LEFT: return ImGuiKey_LeftArrow;
	case VK_RIGHT: return ImGuiKey_RightArrow;
	case VK_UP: return ImGuiKey_UpArrow;
	case VK_DOWN: return ImGuiKey_DownArrow;
	case VK_PRIOR: return ImGuiKey_PageUp;
	case VK_NEXT: return ImGuiKey_PageDown;
	case VK_HOME: return ImGuiKey_Home;
	case VK_END: return ImGuiKey_End;
	case VK_INSERT: return ImGuiKey_Insert;
	case VK_DELETE: return ImGuiKey_Delete;
	case VK_BACK: return ImGuiKey_Backspace;
	case VK_SPACE: return ImGuiKey_Space;
	case VK_RETURN: return ImGuiKey_Enter;
	case VK_ESCAPE: return ImGuiKey_Escape;
	case VK_OEM_7: return ImGuiKey_Apostrophe;
	case VK_OEM_COMMA: return ImGuiKey_Comma;
	case VK_OEM_MINUS: return ImGuiKey_Minus;
	case VK_OEM_PERIOD: return ImGuiKey_Period;
	case VK_OEM_2: return ImGuiKey_Slash;
	case VK_OEM_1: return ImGuiKey_Semicolon;
	case VK_OEM_PLUS: return ImGuiKey_Equal;
	case VK_OEM_4: return ImGuiKey_LeftBracket;
	case VK_OEM_5: return ImGuiKey_Backslash;
	case VK_OEM_6: return ImGuiKey_RightBracket;
	case VK_OEM_3: return ImGuiKey_GraveAccent;
	case VK_DECIMAL: return ImGuiKey_KeypadDecimal;
	case VK_DIVIDE: return ImGuiKey_KeypadDivide;
	case VK_MULTIPLY: return ImGuiKey_KeypadMultiply;
	case VK_SUBTRACT: return ImGuiKey_KeypadSubtract;
	case VK_ADD: return ImGuiKey_KeypadAdd;
	case VK_SHIFT: case VK_LSHIFT: return ImGuiKey_LeftShift;
	case VK_RSHIFT: return ImGuiKey_RightShift;
	case VK_CONTROL: case VK_LCONTROL: return ImGuiKey_LeftCtrl;
	case VK_RCONTROL: return ImGuiKey_RightCtrl;
	case VK_MENU: case VK_LMENU: return ImGuiKey_LeftAlt;
	case VK_RMENU: return ImGuiKey_RightAlt;
	case VK_LWIN: return ImGuiKey_LeftSuper;
	case VK_RWIN: return ImGuiKey_RightSuper;
	default: return ImGuiKey_None;
	}
}

int ButtonOf(unsigned msg) {
	switch (msg) {
	case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_LBUTTONUP: return 0;
	case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: case WM_RBUTTONUP: return 1;
	case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: case WM_MBUTTONUP: return 2;
	default: return -1;
	}
}

bool PointerOnUiAt(HWND hwnd, POINT screen) {
	if (!g_visible.load(std::memory_order_relaxed)) return false;
	POINT pt = screen;
	if (hwnd) ScreenToClient(hwnd, &pt);
	return OnPanel((float)pt.x, (float)pt.y);
}

std::atomic<HWND> g_hwnd{ nullptr };

} // namespace

bool NativeUiInput_Visible() { return g_visible.load(std::memory_order_relaxed); }

bool NativeUiInput_CameraGrab() { return g_grab.load(std::memory_order_relaxed); }

void NativeUiInput_SetCameraGrab(bool on) {
	if (g_grab.load(std::memory_order_relaxed) == on) return;
	g_grab.store(on, std::memory_order_relaxed);
	if (on) {
		g_pendingTextUntilMs.store(0, std::memory_order_relaxed);
		g_wantText.store(false, std::memory_order_relaxed);
	}
	// The free cam flies with the mouse: take it now, as a click into the game would. Ending hands the
	// pointer back to the UI when a full UI/modal owns the cursor (placing and cancelling also do,
	// through CameraEditor_SetCursorMode).
	if (on) MouseCapture_TakeForCamera("reposition: fly to the new place");
	else if (g_visible.load(std::memory_order_relaxed)
		&& (g_keyScope.load(std::memory_order_relaxed) & Ui::KeyScope_UiCursor) != 0)
		MouseCapture_ReleaseForUi("reposition ended");
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("nativeui.input", "camera grab %s: mouse, wheel and keys %s", on ? "on" : "off", on ? "go to the game" : "back to normal routing");
}

void NativeUiInput_OnRawButtonUp(int button) {
	// Raw input may be read off the window thread; atomic button flags and g_lookMutex make this safe.
	EndGamePress(button, "native ui: game press released (raw)");
	if (button == 1) EndLookPress(false);
}

bool NativeUiInput_PointerOnUi() {
	if (!g_visible.load(std::memory_order_relaxed)) return false;
	if (g_anyPressOnUi.load(std::memory_order_relaxed)) return true;
	POINT pt = {};
	if (!GetCursorPos(&pt)) return false;
	return PointerOnUiAt(g_hwnd.load(std::memory_order_relaxed), pt);
}

bool NativeUiInput_OnWindowMessage(void* hwndV, unsigned msg, unsigned long long wParam, long long lParam, bool consoleOpen,
	long long& outResult) {
	HWND hwnd = (HWND)hwndV;
	g_hwnd.store(hwnd, std::memory_order_relaxed);
	const unsigned clearEpoch = g_clearHoldsEpoch.load(std::memory_order_acquire);
	if (clearEpoch != g_seenClearHoldsEpoch) {
		g_seenClearHoldsEpoch = clearEpoch;
		g_keyTaken.reset();
		g_keyPassedToGame.reset();
	}
	const bool visible = g_visible.load(std::memory_order_relaxed);
	const int x = (short)LOWORD((DWORD)lParam), y = (short)HIWORD((DWORD)lParam);
	// A reposition flies the free cam: the mouse, the wheel and the keys are the game's alone (MovieMode
	// places on a left click and cancels on Esc). A release whose press went to the UI before the
	// grab still ends there, so ImGui is never left holding a button.
	const bool grab = visible && !consoleOpen && g_grab.load(std::memory_order_relaxed);
	if (grab) {
		switch (msg) {
		case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
			const int b = ButtonOf(msg);
			if (b < 0 || !g_pressOnUi[b].load(std::memory_order_relaxed)) { g_passed.fetch_add(1); return false; }
			break;
		}
		case WM_KEYUP: case WM_SYSKEYUP: {
			const size_t vk = (size_t)(wParam & 0xff);
			if (g_keyTaken.test(vk) && !g_keyPassedToGame.test(vk)) break;
			g_keyPassedToGame.reset(vk);
			g_passed.fetch_add(1);
			return false;
		}
		case WM_SETCURSOR: case WM_MOUSEMOVE: case WM_CHAR:
			return false;
		case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
		case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
		case WM_KEYDOWN: case WM_SYSKEYDOWN:
			g_passed.fetch_add(1);
			if (MvmDebugLog_Active() && msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN)
				MvmDebugLog_Linef("nativeui.input", "msg=0x%x at %d,%d -> game (camera grab)", msg, x, y);
			return false;
		default:
			break;
		}
	}

	switch (msg) {
	case WM_KILLFOCUS:
		ResetHeld("focus lost");
		{ Ev e; e.kind = EvKind::Focus; e.a = 0; Push(e); }
		return false;
	case WM_ACTIVATEAPP:
		if (!wParam) { ResetHeld("app deactivated"); Ev e; e.kind = EvKind::Focus; e.a = 0; Push(e); }
		return false;
	case WM_ACTIVATE:
		if (LOWORD((DWORD)wParam) == WA_INACTIVE) {
			ResetHeld("window deactivated");
			Ev e; e.kind = EvKind::Focus; e.a = 0; Push(e);
		}
		return false;
	case WM_CANCELMODE:
		ResetHeld("cancel mode");
		return false;
	case WM_CAPTURECHANGED:
		if ((HWND)lParam != hwnd) ResetHeld("capture changed");
		return false;
	case WM_SETFOCUS:
		{ Ev e; e.kind = EvKind::Focus; e.a = 1; Push(e); }
		return false;

	case WM_SETCURSOR:
		// ImGui's active cursor (arrow, I-beam, resize splitters, drag, hand) over our panels.
		if (visible && LOWORD((DWORD)lParam) == HTCLIENT && !consoleOpen) {
			POINT pt = {};
			if (GetCursorPos(&pt) && PointerOnUiAt(hwnd, pt)) {
				SetCursor(CursorForImGui(g_cursor.load(std::memory_order_relaxed)));
				outResult = 1;
				return true;
			}
		}
		return false;

	case WM_MOUSEMOVE:
		NoteLookMove(hwnd, x, y);
		// A press on the game is a look-around or a drag of CS2's: the pointer is parked and warped
		// for it, so the UI must not hover whatever it passes.
		if (!visible || g_anyPressOnGame.load(std::memory_order_relaxed)) return false;
		PushPos(x, y);
		return false;

	case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
	case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
	case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: {
		const int b = ButtonOf(msg);
		if (!visible || consoleOpen) { g_passed.fetch_add(1); return false; }
		const Hit hit = HitAt((float)x, (float)y);
		if (hit == Hit::Panel || (hit == Hit::LookThrough && b != 1)) {
			g_pressOnGame[b].store(false, std::memory_order_relaxed);
			g_pressOnUi[b].store(true, std::memory_order_relaxed);
			SyncHeldFlags();
			PushPos(x, y);
			Ev e; e.kind = EvKind::Button; e.a = b; e.down = true; Push(e);
			g_consumed.fetch_add(1);
			if (MvmDebugLog_Active())
				MvmDebugLog_Linef("nativeui.input", "press button=%d at %d,%d -> UI", b, x, y);
			outResult = 0;
			return true;
		}
		if (hit == Hit::LookThrough) {
			std::lock_guard<std::mutex> lk(g_lookMutex);
			g_lookPress.held = true;
			g_lookPress.x = x;
			g_lookPress.y = y;
			g_lookPress.mods = CurrentMods();
			g_lookPress.dragged = false;
			g_lookPress.at = GetTickCount64();
			g_lookHeld.store(true, std::memory_order_relaxed);
		}
		g_pressOnUi[b].store(false, std::memory_order_relaxed);
		g_pressOnGame[b].store(true, std::memory_order_relaxed);
		SyncHeldFlags();
		g_passed.fetch_add(1);
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("nativeui.input", "press button=%d at %d,%d -> game%s", b, x, y, hit == Hit::LookThrough ? " (through a view)" : "");
		return false;
	}

	case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
		const int b = ButtonOf(msg);
		if (b >= 0 && g_pressOnUi[b].exchange(false, std::memory_order_acq_rel)) {
			SyncHeldFlags();
			PushPos(x, y);
			Ev e; e.kind = EvKind::Button; e.a = b; e.down = false; Push(e);
			g_consumed.fetch_add(1);
			outResult = 0;
			return true;
		}
		if (EndGamePress(b, "native ui: game press released") && visible) PushPos(x, y);
		if (b == 1) EndLookPress(true);
		g_passed.fetch_add(1);
		return false;
	}

	case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
		if (!visible || consoleOpen) return false;
		POINT pt = { x, y }; // screen coordinates for wheel messages
		if (!g_anyPressOnUi.load(std::memory_order_relaxed) && !PointerOnUiAt(hwnd, pt)) { g_passed.fetch_add(1); return false; }
		const float notches = (float)GET_WHEEL_DELTA_WPARAM((WPARAM)wParam) / (float)WHEEL_DELTA;
		Ev e; e.kind = EvKind::Wheel;
		if (msg == WM_MOUSEWHEEL) e.fy = notches; else e.fx = -notches;
		Push(e);
		g_consumed.fetch_add(1);
		outResult = 0;
		return true;
	}

	case WM_KEYDOWN: case WM_SYSKEYDOWN: {
		const int vk = (int)(wParam & 0xff);
		if (!visible || consoleOpen) return false;
		const bool isRepeat = (lParam & (1LL << 30)) != 0;
		const bool wantText = g_wantText.load(std::memory_order_relaxed) || PredictiveTextActive();
		const unsigned scope = g_keyScope.load(std::memory_order_relaxed);
		const bool popup = g_popup.load(std::memory_order_relaxed);
		// IME composition safety (60ms VK_PROCESSKEY guard enforced here so engine-free UiShell stays
		// decoupled from Host/UiInput.h): never fire UI Esc/Enter dismiss/submit mid-IME composition.
		if (msg == WM_KEYDOWN && vk == VK_PROCESSKEY) {
			g_imeGuardUntilMs.store(GetTickCount64() + kImeGuardMs, std::memory_order_relaxed);
			if (wantText) {
				if (!isRepeat && !g_keyPassedToGame.test((size_t)vk)) g_keyTaken.set((size_t)vk);
				g_consumed.fetch_add(1);
				outResult = 0;
				return true;
			}
			g_passed.fetch_add(1);
			return false;
		}
		if (msg == WM_KEYDOWN && Ui::InputImeGuardActive()
			&& (wantText || (vk == VK_ESCAPE && (scope & Ui::KeyScope_Escape) != 0))
			&& (vk == VK_ESCAPE || vk == VK_RETURN)) {
			if (!isRepeat && !g_keyPassedToGame.test((size_t)vk)) g_keyTaken.set((size_t)vk);
			g_consumed.fetch_add(1);
			outResult = 0;
			return true;
		}

		Ev e;
		e.kind = EvKind::Key;
		e.a = ResolveModVk(vk, lParam);
		e.b = (int)((lParam >> 16) & 0x1ff);
		e.down = true;
		Push(e);

		if (vk == VK_ESCAPE) g_pendingTextUntilMs.store(0, std::memory_order_relaxed);
		const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
		const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
		// Typing goes to the field alone (no director hotkey fires under it); Esc is the UI's only
		// when a surface that owns Esc is up (editor, popup, or MarkerHud card), so closed-editor
		// interactive HUD pills (MovieHud) still let Esc open CS2's pause menu.
		bool take = msg == WM_KEYDOWN && (wantText || (vk == VK_ESCAPE && (scope & Ui::KeyScope_Escape) != 0));
		// Shell / section / popup UI shortcuts so chords never leak into CS2 or MovieMode.
		if (!take && msg == WM_KEYDOWN && (scope & Ui::KeyScope_ShellSearch) && ctrl && !alt && vk == 'K') {
			take = true;
			g_pendingTextUntilMs.store(GetTickCount64() + kPredictiveTextMs, std::memory_order_relaxed);
		}
		if (!take && msg == WM_KEYDOWN && (scope & Ui::KeyScope_GlobalUndo) && ctrl && !alt && (vk == 'Z' || vk == 'Y')) {
			take = true;
		}
		if (!take && msg == WM_KEYDOWN && (scope & Ui::KeyScope_SectionEdit) && !alt
			&& (vk == VK_DELETE || (ctrl && (vk == 'D' || vk == 'C' || vk == 'V')))) {
			take = true;
		}
		if (!take && msg == WM_KEYDOWN && ((scope & Ui::KeyScope_ArrowNav) || popup) && !ctrl && !alt
			&& (vk == VK_UP || vk == VK_DOWN || vk == VK_RETURN || (popup && (vk == VK_LEFT || vk == VK_RIGHT)))) {
			take = true;
		}
		// The timeline's shortcuts, or CS2 would open its team menu under M and the director seek under
		// Alt+arrow. A director key the user moved onto a plain one of them wins.
		if (!take) {
			take = Ui::TimelineTakesKey(g_timelineKeys.load(std::memory_order_relaxed), Ui::InputKeyOf(vk), ctrl, alt)
				&& (ctrl || alt || !Keybinds_Uses(vk));
		}
		if (!take) {
			if (!isRepeat) g_keyPassedToGame.set((size_t)vk);
			g_passed.fetch_add(1);
			return false;
		}
		// Only take ownership of a fresh press that did not originally go to the game; if a key was
		// held for movement/roll when typing started, its WM_KEYUP MUST still reach the game.
		if (!isRepeat && !g_keyPassedToGame.test((size_t)vk))
			g_keyTaken.set((size_t)vk);
		g_consumed.fetch_add(1);
		outResult = 0;
		return true;
	}

	case WM_KEYUP: case WM_SYSKEYUP: {
		const int vk = (int)(wParam & 0xff);
		const bool taken = g_keyTaken.test((size_t)vk);
		const bool passedToGame = g_keyPassedToGame.test((size_t)vk);
		g_keyTaken.reset((size_t)vk);
		g_keyPassedToGame.reset((size_t)vk);
		if (visible || taken) {
			Ev e;
			e.kind = EvKind::Key;
			e.a = ResolveModVk(vk, lParam);
			e.b = (int)((lParam >> 16) & 0x1ff);
			e.down = false;
			Push(e);
		}
		if (taken && !passedToGame) {
			g_consumed.fetch_add(1);
			outResult = 0;
			return true;
		}
		g_passed.fetch_add(1);
		return false;
	}

	case WM_CHAR: {
		if (!visible || consoleOpen) return false;
		const bool wantText = g_wantText.load(std::memory_order_relaxed) || PredictiveTextActive();
		if (!wantText) return false;
		if (wParam >= 0x20 && wParam != 0x7F && wParam < 0x10000) {
			Ev e; e.kind = EvKind::Char; e.a = (int)wParam; Push(e);
		}
		outResult = 0;
		return true;
	}

	default:
		return false;
	}
}

namespace Ui {

int InputKeyOf(int vk) { return (int)KeyFromVk(vk); }

namespace { bool g_skippedFrames = false; } // main thread: InputDiscard ran since the last InputApply

void InputApply(ImGuiIO& io, bool pointerAvailable) {
	static std::vector<Ev> s_events;
	s_events.clear();
	if (g_queueNonEmpty.load(std::memory_order_acquire)) {
		std::lock_guard<std::mutex> lk(g_queueMutex);
		s_events.swap(g_queue);
		g_queueNonEmpty.store(false, std::memory_order_relaxed);
	}
	static unsigned char s_mods = 0;
	if (g_skippedFrames) {
		// Releases may have gone by while no frame ran: nothing pressed back then is still held here, or a
		// slider would go on following the pointer and the first Esc would be taken for a held one.
		g_skippedFrames = false;
		io.ClearEventsQueue();
		io.ClearInputKeys();
		io.ClearInputMouse();
		s_mods = 0;
	}
	static bool s_pointerWasAvailable = true;
	const bool uiPress = g_anyPressOnUi.load(std::memory_order_relaxed);
	const bool pointer = pointerAvailable || uiPress;
	for (const Ev& e : s_events) {
		if (e.hasMods && e.mods != s_mods) {
			io.AddKeyEvent(ImGuiMod_Ctrl, (e.mods & 1) != 0);
			io.AddKeyEvent(ImGuiMod_Shift, (e.mods & 2) != 0);
			io.AddKeyEvent(ImGuiMod_Alt, (e.mods & 4) != 0);
			io.AddKeyEvent(ImGuiMod_Super, (e.mods & 8) != 0);
			s_mods = e.mods;
		}
		switch (e.kind) {
		case EvKind::Pos:
			if (pointer) io.AddMousePosEvent((float)e.a, (float)e.b);
			break;
		case EvKind::Button:
			io.AddMouseButtonEvent(e.a, e.down);
			break;
		case EvKind::Wheel:
			io.AddMouseWheelEvent(e.fx, e.fy);
			break;
		case EvKind::Key: {
			const ImGuiKey key = KeyFromVk(e.a);
			if (key != ImGuiKey_None) {
				io.AddKeyEvent(key, e.down);
				io.SetKeyEventNativeData(key, e.a, e.b);
			}
			break;
		}
		case EvKind::Char:
			io.AddInputCharacterUTF16((ImWchar16)e.a);
			break;
		case EvKind::Focus:
			io.AddFocusEvent(e.a != 0);
			break;
		}
	}
	// The camera holds the mouse: no pointer for the UI (no hover under a warping, hidden cursor).
	if (!pointer && s_pointerWasAvailable) io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
	s_pointerWasAvailable = pointer;
}

void InputDiscard() {
	g_skippedFrames = true;
	if (!g_queueNonEmpty.load(std::memory_order_acquire)) return;
	std::lock_guard<std::mutex> lk(g_queueMutex);
	g_queue.clear();
	g_queueNonEmpty.store(false, std::memory_order_relaxed);
}

void InputPublish(bool visible, bool wantText, bool popupOpen, const std::vector<PanelRect>& panels,
	int timelineKeys, unsigned keyScope, int mouseCursor) {
	g_timelineKeys.store(visible && !popupOpen ? timelineKeys : 0, std::memory_order_relaxed);
	g_keyScope.store(visible ? keyScope : KeyScope_None, std::memory_order_relaxed);
	g_cursor.store(visible ? mouseCursor : (int)ImGuiMouseCursor_Arrow, std::memory_order_relaxed);
	static std::vector<PanelRect> s_lastPanels;
	static bool s_hasPublished = false;
	const bool panelsChanged = !s_hasPublished || panels.size() != s_lastPanels.size()
		|| (!panels.empty() && std::memcmp(panels.data(), s_lastPanels.data(), panels.size() * sizeof(PanelRect)) != 0);
	if (panelsChanged) {
		s_hasPublished = true;
		s_lastPanels = panels;
		std::lock_guard<std::mutex> lk(g_rectMutex);
		g_panels = panels;
	}
	const bool grab = g_grab.load(std::memory_order_relaxed);
	const bool effWantText = visible && wantText && !grab;
	if (!visible || effWantText || grab)
		g_pendingTextUntilMs.store(0, std::memory_order_relaxed);
	g_wantText.store(effWantText, std::memory_order_relaxed);
	g_popup.store(visible && popupOpen, std::memory_order_relaxed);
	g_visible.store(visible, std::memory_order_relaxed);
}

bool InputWantsText() {
	if (!g_visible.load(std::memory_order_relaxed) || g_grab.load(std::memory_order_relaxed)) return false;
	return g_wantText.load(std::memory_order_relaxed) || PredictiveTextActive();
}

bool InputImeGuardActive() {
	const unsigned long long until = g_imeGuardUntilMs.load(std::memory_order_relaxed);
	return until != 0 && GetTickCount64() <= until;
}

void InputClearHolds(const char* why) {
	const bool any = g_anyPressOnUi.load(std::memory_order_relaxed)
		|| g_anyPressOnGame.load(std::memory_order_relaxed)
		|| g_lookHeld.load(std::memory_order_relaxed);
	for (int i = 0; i < 3; ++i) {
		g_pressOnUi[i].store(false, std::memory_order_relaxed);
		g_pressOnGame[i].store(false, std::memory_order_relaxed);
	}
	{
		std::lock_guard<std::mutex> lk(g_lookMutex);
		g_lookPress.held = false;
		g_lookPress.dragged = false;
		g_lookHeld.store(false, std::memory_order_relaxed);
	}
	g_pendingTextUntilMs.store(0, std::memory_order_relaxed);
	g_clearHoldsEpoch.fetch_add(1, std::memory_order_release);
	SyncHeldFlags();
	if (any && MvmDebugLog_Active())
		MvmDebugLog_Linef("nativeui.input", "orphaned holds cleared (%s)", why ? why : "host");
}

InputState InputStatus() {
	InputState s;
	s.visible = g_visible.load();
	s.wantText = InputWantsText();
	s.popupOpen = g_popup.load();
	{
		std::lock_guard<std::mutex> lk(g_rectMutex);
		s.panels = (int)g_panels.size();
	}
	s.pressOnUi = g_anyPressOnUi.load();
	s.pressOnGame = g_anyPressOnGame.load();
	s.consumed = g_consumed.load();
	s.passed = g_passed.load();
	return s;
}

} // namespace Ui
} // namespace Filmmaker
