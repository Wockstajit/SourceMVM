#include "WindowInputHooks.h"

#include "stdafx.h"
#include "../Shared/MirvInput.h"
#include "../Shared/AfxDetours.h"
#include "Filmmaker/Filmmaker.h"
#include "Filmmaker/Debug/MvmDebugLog.h"
#include "Filmmaker/MouseCapture.h"
#include "Filmmaker/Movie/CameraRuntimeInternal.h"
#include "Filmmaker/Window/WindowResize.h"
#include "Filmmaker/Takes/Takes.h" // NoteKeyRepeat
#include "Filmmaker/EasterEggs/EasterEggs.h"
#include "Filmmaker/EasterEggs/Osu/OsuGame.h"
#include "Filmmaker/EasterEggs/EasterEggSnake.h"
#include "UiInputGate.h"
#include "Filmmaker/Input/Keybinds.h"
#include "Filmmaker/Movie/CameraBridge.h"
#include "Filmmaker/Onboarding/Onboarding.h" // Onboarding_ClickOnAssistant: Clappy's own clicks
#include "Filmmaker/Ui/Host/NativeUiHost.h" // NativeUi_ConfigUp (wheel log)
#include "Filmmaker/Ui/Host/UiInput.h"// the native UI takes presses on its panels and typing in its fields

#include <atomic>

// The free cam is being steered with the mouse -- the mouse is the game's, and no filmmaker surface
// (marker menu, console, the live panel) wants a cursor. It
// re-centres the pointer every frame to measure the movement, so a visible arrow sits jittering in
// the middle of the shot.
static bool MouseSteeredCamera() {
	return Filmmaker::CameraBridge_GetFreeCamEnabled()
		&& !Filmmaker::MouseCapture_IsFree()
		&& !Filmmaker::LiveFxMenu_WantsGameMouseReleased()
		&& !Filmmaker::MarkerMenu_WantsCursor()
		&& !Filmmaker::UiInputGate_Active();
}

bool WindowInputHooks_MouseSteersCamera() { return MouseSteeredCamera(); }

// A click while the marker menu is open is the menu's. Kept here, not in the shared
// MouseCapture.cpp, because the menu exists only in the CS2 hook.
static void GameClick() {
	if (Filmmaker::MarkerMenu_WantsCursor())
		return;
	Filmmaker::MouseCapture_OnGameClick();
}

// Raw wheel notches the director took from CS2 (WindowInputHooks_FilterRawInput), waiting for the
// main thread. Signed: +1 per notch up, -1 per notch down. A legacy WM_MOUSEWHEEL for the same
// physical notch cancels its raw copy, so a notch that arrives both ways is handled once.
alignas(64) static std::atomic<bool> s_directorOwnsWheel{ false };
alignas(64) static std::atomic<int> s_rawWheelNotches{ 0 };

// Take one raw notch of this sign back (its legacy message is being handled instead).
static bool CancelRawNotch(int sign) {
	int cur = s_rawWheelNotches.load();
	while (cur != 0 && (cur > 0) == (sign > 0)) {
		if (s_rawWheelNotches.compare_exchange_weak(cur, cur - sign))
			return true;
	}
	return false;
}

void WindowInputHooks_FilterRawInput(RAWINPUT* raw) {
	if (!raw || raw->header.dwType != RIM_TYPEMOUSE) return;
	RAWMOUSE& m = raw->data.mouse;
	// While the game holds the mouse for a look (a right-click look, a hold on our free cam) it
	// reads raw input only: no WM_xBUTTONUP arrives, and GetAsyncKeyState does not track the
	// button either. The raw release is the one that always comes, so it ends the look
	// (MovieMode::OnButtonUp).
	if (m.usButtonFlags & RI_MOUSE_LEFT_BUTTON_UP) Filmmaker::MovieInput_ButtonUp(0);
	if (m.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_UP) Filmmaker::MovieInput_ButtonUp(1);
	// A look-around started on the game picture under the native UI ends here too: the pointer goes
	// back to the UI (no WM_xBUTTONUP arrives while the game held the mouse).
	if (m.usButtonFlags & RI_MOUSE_LEFT_BUTTON_UP) Filmmaker::NativeUiInput_OnRawButtonUp(0);
	if (m.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_UP) Filmmaker::NativeUiInput_OnRawButtonUp(1);
	if (m.usButtonFlags & RI_MOUSE_MIDDLE_BUTTON_UP) Filmmaker::NativeUiInput_OnRawButtonUp(2);
	if (!(m.usButtonFlags & RI_MOUSE_WHEEL)) return;
	// A notch over a native UI panel scrolls the panel (its WM_MOUSEWHEEL): neither CS2 nor the
	// director gets the raw copy.
	if (Filmmaker::NativeUiInput_PointerOnUi()) {
		m.usButtonFlags &= ~(USHORT)RI_MOUSE_WHEEL;
		m.usButtonData = 0;
		return;
	}
	if (!s_directorOwnsWheel.load(std::memory_order_relaxed)) return;
	const short delta = (short)m.usButtonData;
	m.usButtonFlags &= ~(USHORT)RI_MOUSE_WHEEL;
	m.usButtonData = 0;
	if (delta == 0) return;
	s_rawWheelNotches.fetch_add(delta > 0 ? 1 : -1);
	if (Filmmaker::MvmDebugLog_Active())
		Filmmaker::MvmDebugLog_Linef("input.wheel", "raw delta=%d taken from the game (shift=%d ctrl=%d)",
			(int)delta, (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 1 : 0, (GetAsyncKeyState(VK_CONTROL) & 0x8000) ? 1 : 0);
}

void WindowInputHooks_MainThreadFrame(bool directorOwnsWheel) {
	// Keep the ReShade overlay gate cache refreshed on the main thread (never in WndProc).
	Filmmaker::UiInputGate_MainThreadFrame();
	if (s_directorOwnsWheel.load(std::memory_order_relaxed) != directorOwnsWheel)
		s_directorOwnsWheel.store(directorOwnsWheel, std::memory_order_relaxed);
	if (s_rawWheelNotches.load(std::memory_order_relaxed) == 0)
		return;
	int notches = s_rawWheelNotches.exchange(0, std::memory_order_acq_rel);
	if (!notches || !directorOwnsWheel) return;
	// A mouse button held = a look-around drag: the notch is the game's wherever CS2 parked the
	// pointer, so it goes in without a position (MovieMode::OnMouseWheel).
	POINT pt = { -1, -1 };
	const bool dragging = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000);
	if (!dragging) {
		GetCursorPos(&pt);
		if (g_UiCursorProbe.hwnd) ScreenToClient(g_UiCursorProbe.hwnd, &pt);
	}
	const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
	const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
	if (Filmmaker::MvmDebugLog_Active())
		Filmmaker::MvmDebugLog_Linef("input.wheel", "raw notches=%d dispatched (shift=%d ctrl=%d at %ld,%ld)",
			notches, shift ? 1 : 0, ctrl ? 1 : 0, pt.x, pt.y);
	for (; notches != 0; notches += notches > 0 ? -1 : 1)
		Filmmaker::MovieInput_OnMouseWheel(notches > 0 ? WHEEL_DELTA : -WHEEL_DELTA, shift, ctrl, pt.x, pt.y);
}

AfxUiCursorProbe g_UiCursorProbe;
// A press went to the UI as a click-to-UI-mode click (MovieInput_OnUiClick): its release
// follows it to the panel even though UI mode only switches on with the next frame.
static bool s_uiClickHeld = false, s_uiRightClickHeld = false;
// A press on Clappy, the tour's guide, goes to Panorama only (Filmmaker::Onboarding_ClickOnAssistant). In game mode
// the mouse is handed back to the UI first, so the bubble's button gets the click.
static bool OnboardingAssistantPress(HWND hwnd, LPARAM lParam) {
	(void)hwnd;
	int clientW = 0, clientH = 0;
	if (!Filmmaker::WindowResize_GetClientSize(clientW, clientH)) return false;
	if (!Filmmaker::Onboarding_ClickOnAssistant((short)LOWORD(lParam), (short)HIWORD(lParam), clientW, clientH)) return false;
	// For this click only: SetFree would switch click-to-capture off for good.
	Filmmaker::MouseCapture_ReleaseForUi("click on Clappy");
	return true;
}
AfxClientRectOverride g_AfxClientRectOverride;
bool g_afxWindowProcSet = false;
WNDPROC g_NextWindProc;

// The game was given the press of this button (0 left, 1 right), so it must be given the release too,
// whatever owns the mouse by then. A click into the game can hand the mouse to the free cam at once,
// which took the release: the player went on firing until something else let go for them (user report
// 2026-12-25, mvm_debug 17:14:16).
static bool s_gameHeld[2] = {};

static LRESULT PassToGame(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	switch (uMsg) {
	case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: s_gameHeld[0] = true; break;
	case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: s_gameHeld[1] = true; break;
	case WM_LBUTTONUP: s_gameHeld[0] = false; break;
	case WM_RBUTTONUP: s_gameHeld[1] = false; break;
	default: break;
	}
	return CallWindowProcW(g_NextWindProc, hwnd, uMsg, wParam, lParam);
}

namespace {
bool IsResizeHitTest(LPARAM lParam) {
	switch (LOWORD(lParam)) {
	case HTLEFT: case HTRIGHT: case HTTOP: case HTBOTTOM:
	case HTTOPLEFT: case HTTOPRIGHT: case HTBOTTOMLEFT: case HTBOTTOMRIGHT:
		return true;
	default: return false;
	}
}

HCURSOR CachedArrowCursor() {
	static const HCURSOR s_arrow = LoadCursor(nullptr, IDC_ARROW);
	return s_arrow;
}

bool IsResizeCursor(HCURSOR cursor) {
	if (!cursor) return false;
	static const HCURSOR s_we   = LoadCursor(nullptr, IDC_SIZEWE);
	static const HCURSOR s_ns   = LoadCursor(nullptr, IDC_SIZENS);
	static const HCURSOR s_nwse = LoadCursor(nullptr, IDC_SIZENWSE);
	static const HCURSOR s_nesw = LoadCursor(nullptr, IDC_SIZENESW);
	static const HCURSOR s_all  = LoadCursor(nullptr, IDC_SIZEALL);
	return cursor == s_we || cursor == s_ns || cursor == s_nwse || cursor == s_nesw || cursor == s_all;
}

bool IsWindowResizeMessage(UINT uMsg) {
	switch (uMsg) {
	case WM_ACTIVATEAPP: case WM_ACTIVATE: case WM_ENTERSIZEMOVE: case WM_SYSCOMMAND:
	case WM_SIZING: case WM_WINDOWPOSCHANGING: case WM_SIZE: case WM_MOVING:
	case WM_MOVE: case WM_EXITSIZEMOVE:
		return true;
	default:
		return false;
	}
}

bool IsEasterEggsMessage(UINT uMsg) {
	switch (uMsg) {
	case WM_KEYDOWN: case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MOUSEWHEEL: case WM_CHAR:
		return true;
	default:
		return false;
	}
}

bool IsSnakeMessage(UINT uMsg) {
	return uMsg == WM_KEYDOWN || uMsg == WM_KEYUP || uMsg == WM_SYSKEYDOWN;
}

bool IsOsuMessage(UINT uMsg) {
	switch (uMsg) {
	case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_CHAR:
	case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_LBUTTONUP:
	case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: case WM_RBUTTONUP:
	case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MOUSEWHEEL:
		return true;
	default:
		return false;
	}
}

bool IsForeignUiGatedMessage(UINT uMsg) {
	switch (uMsg) {
	case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR: case WM_MOUSEWHEEL:
	case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
	case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
	case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
	case WM_MOUSEMOVE:
		return true;
	default:
		return false;
	}
}

bool IsNativeUiMessage(UINT uMsg) {
	switch (uMsg) {
	case WM_KILLFOCUS: case WM_ACTIVATEAPP: case WM_SETFOCUS:
	case WM_SETCURSOR: case WM_MOUSEMOVE:
	case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_LBUTTONUP:
	case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: case WM_RBUTTONUP:
	case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: case WM_MBUTTONUP:
	case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
	case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: case WM_CHAR:
		return true;
	default:
		return false;
	}
}
}

// MEASURED 2026-08-01 -- do not resurrect the startup arming that used to live here.
//
// Spoofing the client rect from startup DOES reach the engine, but it only moves the VIEWPORT,
// not the scene render target: the engine then rendered a 2560x1440 viewport into a 1600x1200
// target, i.e. the visible image was cropped/zoomed with the HUD running off the right edge,
// while `render.capsize` still reported captured=1600x1200. The scene render target is sized
// from the engine's VIDEO MODE (the -w/-h launch size), which this layer cannot reach.
// See Filmmaker/Render/RenderResolution.h for the full size-ownership map.
BOOL WINAPI new_GetClientRect(
	__in HWND hWnd,
	__out LPRECT lpRect
)
{
	if (!g_AfxClientRectOverride.active)
		return GetClientRect(hWnd, lpRect);

	BOOL result = GetClientRect(hWnd, lpRect);

	// Only the GAME window is ever lied to about, and only while the render-resolution override
	// is engaged. Every other window (and the override at rest) sees the truth.
	// During STARTUP the WndProc has not captured the game HWND yet, and that is exactly when the
	// engine sizes its render targets -- so before the probe knows the window, accept any window
	// rather than miss the creation-time queries this experiment exists to influence.
	const bool windowMatches = hWnd
		&& (g_UiCursorProbe.hwnd == nullptr || hWnd == g_UiCursorProbe.hwnd);
	if (result && lpRect
		&& g_AfxClientRectOverride.width > 0 && g_AfxClientRectOverride.height > 0
		&& windowMatches)
	{
		lpRect->right = lpRect->left + g_AfxClientRectOverride.width;
		lpRect->bottom = lpRect->top + g_AfxClientRectOverride.height;
	}

	return result;
}

LRESULT CALLBACK new_Afx_WindowProc(
	__in HWND hwnd,
	__in UINT uMsg,
	__in WPARAM wParam,
	__in LPARAM lParam
)
{
	if (g_UiCursorProbe.hwnd != hwnd)
		g_UiCursorProbe.hwnd = hwnd;

	// Free window resizing + the size/aspect readout. OBSERVES ONLY -- it never consumes a message,
	// so it cannot change what the game sees, and it must run before the switch below because the
	// resize messages arrive from inside Windows' modal resize loop (where the game's own frame
	// loop is parked and nothing else of ours runs). See Filmmaker/Window/WindowResize.h.
	static HWND s_resizeHwnd = nullptr;
	if (s_resizeHwnd != hwnd || IsWindowResizeMessage(uMsg)) {
		s_resizeHwnd = hwnd;
		Filmmaker::WindowResize_OnWindowMessage(hwnd, uMsg, (unsigned long long)wParam, (long long)lParam);
	}
	// Easter eggs: Konami detector, Clippy's idle timer, sparkle click bursts. Observe only.
	if (IsEasterEggsMessage(uMsg))
		Filmmaker::EasterEggs_OnWindowMessage(uMsg, (unsigned long long)wParam);
	// The osu easter egg owns the keyboard and mouse buttons while it is open, and long-render Snake
	// its arrows / W A S D: nothing they use may reach the demo (or the free cam) underneath. Escape
	// is not theirs (below), and neither is anything typed into the console or a text field.
	if (IsOsuMessage(uMsg) && (Filmmaker::Snake_Active() || Filmmaker::Osu_Active())
		&& !Filmmaker::EasterEggs_KeyboardElsewhere()) {
		if (IsSnakeMessage(uMsg) && Filmmaker::Snake_OnWindowMessage(uMsg, (unsigned long long)wParam))
			return 0;
		if (Filmmaker::Osu_OnWindowMessage(uMsg, (unsigned long long)wParam, (long long)lParam))
			return 0;
	}
	if (uMsg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT && Filmmaker::Osu_HidesOsCursor()) {
		SetCursor(nullptr); // the game draws its own cursor
		return 1;
	}

	// Track releases before the foreign-UI gate: a button can be pressed in the
	// game and released over a menu (or outside the window after Alt+Tab).
	if (uMsg == WM_LBUTTONUP) { g_UiCursorProbe.lmb = false; g_UiCursorProbe.seq++; }
	if (uMsg == WM_RBUTTONUP) { g_UiCursorProbe.rmb = false; g_UiCursorProbe.seq++; }
	if (uMsg == WM_KILLFOCUS
		|| (uMsg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)
		|| (uMsg == WM_ACTIVATEAPP && !wParam)) {
		s_uiClickHeld = s_uiRightClickHeld = false;
		g_UiCursorProbe.lmb = g_UiCursorProbe.rmb = false;
		g_UiCursorProbe.seq++;
		Filmmaker::MouseCapture_OnActivate(false);
		Filmmaker::MovieInput_FocusLost();
		g_MirvInputEx.m_MirvInput->Supply_Focus(false);
		if (Filmmaker::MvmDebugLog_Active())
			Filmmaker::MvmDebugLog_Linef("input.capture", "focus/cancel msg=%u: cleared button state", uMsg);
	}

	// Query IGameUIService::Con_IsVisible() at most once per message and only for messages that
	// consult the foreign-UI gate, native UI, or director key handler.
	bool consoleChecked = false;
	bool consoleOpen = false;
	auto getConsoleOpen = [&]() -> bool {
		if (!consoleChecked) {
			consoleOpen = g_pGameUIService && g_pGameUIService->Con_IsVisible();
			consoleChecked = true;
		}
		return consoleOpen;
	};

	// While a foreign UI owns the screen (CS2's pause menu, the ReShade overlay), EVERY
	// filmmaker input tap below stands down: no wheel camera-mode cycle, no Space pause
	// toggle, no click player-switching, no director hotkeys, no MirvInput free-cam look.
	// Input passes straight through; the menu/overlay handles it itself. See UiInputGate.h.
	if (uMsg == WM_MOUSEWHEEL && Filmmaker::MvmDebugLog_Active())
		Filmmaker::MvmDebugLog_Linef("config.input", "wheel delta=%d gated=%d config=%d", GET_WHEEL_DELTA_WPARAM(wParam), int(Filmmaker::UiInputGate_ForeignUiOpen(getConsoleOpen())), int(Filmmaker::NativeUi_ConfigUp()));
	if (uMsg == WM_KEYDOWN) {
		Filmmaker::UiInputGate_OnKeyDown((unsigned)wParam, (long long)lParam);
		// The settings page is waiting for the key of a shortcut being rebound. Ahead of the menu
		// gate, because that page is CS2's own menu, where every other director key stands down.
		if (Filmmaker::Keybinds_OnKeyDown((int)wParam))
			return 0;
	}
	// Escape ends an easter egg, or Clappy's tour, and goes no further: not to CS2's Esc menu and not
	// to our UI. With neither up it is untouched, and it stays with whatever else has the keyboard.
	if (wParam == VK_ESCAPE && (uMsg == WM_KEYDOWN || uMsg == WM_KEYUP)) {
		const bool repeat = uMsg == WM_KEYDOWN && (lParam & (1 << 30)) != 0;
		const bool elsewhere = Filmmaker::EasterEggs_KeyboardElsewhere();
		if (Filmmaker::EasterEggs_OnEscape(uMsg, repeat, elsewhere)
			|| Filmmaker::Onboarding_OnEscape(uMsg, repeat, elsewhere))
			return 0;
	}
	if (IsForeignUiGatedMessage(uMsg)) {
		if (Filmmaker::UiInputGate_ForeignUiOpen(getConsoleOpen()))
			return PassToGame(hwnd, uMsg, wParam, lParam);
	}

	// The native UI (Filmmaker/Ui/Host/UiInput.h): a press on one of its panels, the wheel over one,
	// and typing while one of its fields is active are its alone. Everything else goes on below
	// unchanged, so the game picture keeps the free cam, player clicks and director hotkeys.
	{
		static HWND s_nativeUiHwnd = nullptr;
		const bool needNativeUi = (s_nativeUiHwnd != hwnd)
			|| (IsNativeUiMessage(uMsg)
				&& (Filmmaker::NativeUiInput_Visible()
					|| (uMsg != WM_MOUSEMOVE && uMsg != WM_SETCURSOR && uMsg != WM_MOUSEWHEEL
						&& uMsg != WM_MOUSEHWHEEL && uMsg != WM_KEYDOWN && uMsg != WM_SYSKEYDOWN
						&& uMsg != WM_CHAR)));
		if (needNativeUi) {
			s_nativeUiHwnd = hwnd;
			long long nativeResult = 0;
			if (Filmmaker::NativeUiInput_OnWindowMessage(hwnd, uMsg, (unsigned long long)wParam, (long long)lParam,
					getConsoleOpen(), nativeResult))
				return (LRESULT)nativeResult;
		}
	}

	switch(uMsg)
	{
	case WM_SETCURSOR:
		// CS2's relative-input path can immediately reinstall its invisible cursor after
		// the UI has released the mouse. Keep the normal arrow while the mouse is the UI's.
		if (!IsResizeHitTest(lParam) && Filmmaker::MouseCapture_IsFree()) {
			SetCursor(CachedArrowCursor());
			return 1;
		}
		// STEERING A CAMERA WITH THE MOUSE (free cam, third-person orbit): no cursor. While
		// spectating a demo CS2 does not consume the mouse itself, so it never hides the pointer,
		// and the re-centring left an arrow parked (and jittering) in the middle of the shot.
		// Hidden only while nothing of ours wants a cursor -- G back to UI mode shows it again
		// through the branch above.
		if (!IsResizeHitTest(lParam) && MouseSteeredCamera()) {
			SetCursor(nullptr);
			return 1;
		}
		break;
	case WM_ACTIVATE:
		{
			const bool active = LOWORD(wParam) != WA_INACTIVE;
			Filmmaker::MouseCapture_OnActivate(active);
			g_MirvInputEx.m_MirvInput->Supply_Focus(active);
		}
		break;
	case WM_CHAR:
		// Typing in the native UI's fields was taken above (NativeUiInput_OnWindowMessage).
		if(g_MirvInputEx.m_MirvInput->Supply_CharEvent(wParam, lParam))
			return 0;
		break;
	case WM_KEYDOWN:
		// Typing in CS2's console is not a director key: Space there toggled the demo (user report
		// 2026-10-13). The release still goes through below so held-key state stays balanced.
		Filmmaker::Takes::NoteKeyRepeat(0 != (lParam & (1LL << 30))); // F6 / F7 act once per press
		if(!getConsoleOpen() && Filmmaker::MovieInput_OnKey((int)wParam, true))
			return 0;
		if(g_MirvInputEx.m_MirvInput->Supply_KeyEvent(MirvInput::KS_DOWN, (WPARAM)Filmmaker::Keybinds_FreeCamKey((int)wParam), lParam))
			return 0;
		break;
	case WM_KEYUP:
		if(Filmmaker::MovieInput_OnKey((int)wParam, false))
			return 0;
		if(g_MirvInputEx.m_MirvInput->Supply_KeyEvent(MirvInput::KS_UP, (WPARAM)Filmmaker::Keybinds_FreeCamKey((int)wParam), lParam))
			return 0;
		break;
	case WM_MOUSEWHEEL:
		{
			POINT pt = { (int)(short)LOWORD(lParam), (int)(short)HIWORD(lParam) };
			ScreenToClient(hwnd, &pt);
			// Modifiers from every source: GetKeyState goes stale while CS2 holds the mouse for a
			// look-around drag, and a stale "no Shift" turned Shift+wheel into a camera switch.
			const WORD keys = GET_KEYSTATE_WPARAM(wParam);
			const bool shift = (keys & MK_SHIFT) || (GetKeyState(VK_SHIFT) & 0x8000) || (GetAsyncKeyState(VK_SHIFT) & 0x8000);
			const bool ctrl = (keys & MK_CONTROL) || (GetKeyState(VK_CONTROL) & 0x8000) || (GetAsyncKeyState(VK_CONTROL) & 0x8000);
			// This notch may also have come in raw (FilterRawInput): handle it here, once.
			const int wheelDelta = GET_WHEEL_DELTA_WPARAM(wParam);
			const bool hadRaw = wheelDelta != 0 && CancelRawNotch(wheelDelta > 0 ? 1 : -1);
			if (Filmmaker::MvmDebugLog_Active())
				Filmmaker::MvmDebugLog_Linef("input.wheel", "message delta=%d (raw copy cancelled=%d)", wheelDelta, hadRaw ? 1 : 0);
			// A button held = a look-around drag: the notch is the game's (no position, see above).
			if (keys & (MK_LBUTTON | MK_RBUTTON)) pt = { -1, -1 };
			if(Filmmaker::MovieInput_OnMouseWheel(wheelDelta, shift, ctrl, pt.x, pt.y))
				return 0;
		}
		if (g_MirvInputEx.m_MirvInput->Supply_MouseEvent(uMsg, wParam, lParam))
			return 0;
		break;
	case WM_LBUTTONDOWN:
		g_UiCursorProbe.lmb = true; g_UiCursorProbe.x = (short)LOWORD(lParam); g_UiCursorProbe.y = (short)HIWORD(lParam); g_UiCursorProbe.seq++;
		// On Clappy: Panorama's alone, press and release (the release rides s_uiClickHeld).
		if (OnboardingAssistantPress(hwnd, lParam)) { s_uiClickHeld = true; break; }
		// GAME mode, and the click is on our UI: switch to UI mode and let the
		// panel have the click (press AND release) instead of the camera grabbing the mouse.
		if (Filmmaker::MovieInput_OnUiClick(0, (short)LOWORD(lParam), (short)HIWORD(lParam))) {
			s_uiClickHeld = true;
			break;
		}
		if(Filmmaker::MovieInput_OnMouseButton(0, true, (short)LOWORD(lParam), (short)HIWORD(lParam))) return 0;
		if (g_MirvInputEx.m_MirvInput->Supply_MouseEvent(uMsg, wParam, lParam)) return 0;
		GameClick();
		break;
	case WM_LBUTTONUP:
		// s_gameHeld: everyone still hears of the release, and the game gets it as well.
		g_UiCursorProbe.lmb = false; g_UiCursorProbe.x = (short)LOWORD(lParam); g_UiCursorProbe.y = (short)HIWORD(lParam); g_UiCursorProbe.seq++;
		if (s_uiClickHeld) { s_uiClickHeld = false; break; } // the release of a click-to-UI-mode press
		if(Filmmaker::MovieInput_OnMouseButton(0, false, (short)LOWORD(lParam), (short)HIWORD(lParam)) && !s_gameHeld[0]) return 0;
		if (g_MirvInputEx.m_MirvInput->Supply_MouseEvent(uMsg, wParam, lParam) && !s_gameHeld[0]) return 0;
		break;
	case WM_RBUTTONDOWN:
		g_UiCursorProbe.rmb = true; g_UiCursorProbe.x = (short)LOWORD(lParam); g_UiCursorProbe.y = (short)HIWORD(lParam); g_UiCursorProbe.seq++;
		if (Filmmaker::MovieInput_OnUiClick(1, (short)LOWORD(lParam), (short)HIWORD(lParam))) {
			s_uiRightClickHeld = true;
			break;
		}
		if(Filmmaker::MovieInput_OnMouseButton(1, true, (short)LOWORD(lParam), (short)HIWORD(lParam))) return 0;
		if (g_MirvInputEx.m_MirvInput->Supply_MouseEvent(uMsg, wParam, lParam)) return 0;
		GameClick();
		break;
	case WM_RBUTTONUP:
		g_UiCursorProbe.rmb = false; g_UiCursorProbe.x = (short)LOWORD(lParam); g_UiCursorProbe.y = (short)HIWORD(lParam); g_UiCursorProbe.seq++;
		if (s_uiRightClickHeld) { s_uiRightClickHeld = false; break; }
		if(Filmmaker::MovieInput_OnMouseButton(1, false, (short)LOWORD(lParam), (short)HIWORD(lParam)) && !s_gameHeld[1]) return 0;
		if (g_MirvInputEx.m_MirvInput->Supply_MouseEvent(uMsg, wParam, lParam) && !s_gameHeld[1]) return 0;
		break;
	case WM_LBUTTONDBLCLK:
	case WM_MBUTTONDBLCLK:
	case WM_MBUTTONDOWN:
	case WM_MBUTTONUP:
	case WM_RBUTTONDBLCLK:
	case WM_MOUSEMOVE:
		if (uMsg == WM_MOUSEMOVE) { g_UiCursorProbe.x = (short)LOWORD(lParam); g_UiCursorProbe.y = (short)HIWORD(lParam); g_UiCursorProbe.seq++; }
		// The second press of a quick double-click arrives as xBUTTONDBLCLK when the window class asks
		// for it. To the cursor pipe it is a press like any other.
		if (uMsg == WM_LBUTTONDBLCLK) { g_UiCursorProbe.lmb = true; g_UiCursorProbe.x = (short)LOWORD(lParam); g_UiCursorProbe.y = (short)HIWORD(lParam); g_UiCursorProbe.seq++; }
		if (uMsg == WM_RBUTTONDBLCLK) { g_UiCursorProbe.rmb = true; g_UiCursorProbe.x = (short)LOWORD(lParam); g_UiCursorProbe.y = (short)HIWORD(lParam); g_UiCursorProbe.seq++; }
		if (g_MirvInputEx.m_MirvInput->Supply_MouseEvent(uMsg, wParam, lParam))
			return 0;
		break;
	}
	return PassToGame(hwnd, uMsg, wParam, lParam);
}

LONG_PTR WINAPI new_GetWindowLongPtrW(
  __in HWND hWnd,
  __in int  nIndex
)
{
	if(nIndex == GWLP_WNDPROC)
	{
		if(g_afxWindowProcSet)
		{
			return (LONG_PTR)g_NextWindProc;
		}
	}

	return GetWindowLongPtrW(hWnd, nIndex);
}

LONG_PTR WINAPI new_SetWindowLongPtrW(
  __in HWND     hWnd,
  __in int      nIndex,
  __in LONG_PTR dwNewLong
)
{
	if(nIndex == GWLP_WNDPROC)
	{
		LONG_PTR lResult = SetWindowLongPtrW(hWnd, nIndex, (LONG_PTR)new_Afx_WindowProc);

		if(!g_afxWindowProcSet)
		{
			g_afxWindowProcSet = true;
		}
		else
		{
			lResult = (LONG_PTR)g_NextWindProc;
		}

		g_NextWindProc = (WNDPROC)dwNewLong;

		return lResult;
	}

	return SetWindowLongPtrW(hWnd, nIndex, dwNewLong);
}

BOOL WINAPI new_GetCursorPos(
	__out LPPOINT lpPoint
)
{
	BOOL result = GetCursorPos(lpPoint);

	g_MirvInputEx.m_MirvInput->Supply_GetCursorPos(lpPoint);

	return result;
}

BOOL WINAPI new_SetCursorPos(
	__in int X,
	__in int Y
)
{
	if (Filmmaker::MvmDebugLog_Active()) {
		static unsigned s_setCursorPosCount = 0;
		if ((s_setCursorPosCount++ % 15) == 0)
			Filmmaker::MvmDebugLog_Linef("input.capture",
				"SetCursorPos x=%d y=%d free=%d liveUi=%d action=%s",
				X, Y, Filmmaker::MouseCapture_IsFree() ? 1 : 0,
				Filmmaker::LiveFxMenu_WantsGameMouseReleased() ? 1 : 0,
				(Filmmaker::MouseCapture_IsFree() || Filmmaker::LiveFxMenu_WantsGameMouseReleased())
					? "swallow" : "forward");
	}

	// While HLAE explicitly owns the mouse (the live mvm_test Config sidebar or global
	// free-mouse mode), SWALLOW the engine's cursor warps. CS2's relative-input path re-centres
	// the cursor every frame; Panorama meanwhile tracks the real pointer, so the two fight and
	// the UI cursor visibly oscillates between where the mouse is and screen centre -- the
	// "two mice stuck in the middle" symptom, and why the cursor sat pinned at centre after
	// closing the panel.
	//
	// Reported as success so the caller does not retry or treat it as an input-system failure,
	// and MirvInput is NOT told about a warp that never happened (feeding it a phantom centre
	// position is what made the free cam jerk on the next real mouse delta).
	//
	// UiInputGate_Active covers the ReShade overlay / CS2 pause menu: the engine's re-centre
	// warps fighting the overlay's pointer is the "two mouses on my screen" symptom.
	if (Filmmaker::MouseCapture_IsFree() || Filmmaker::LiveFxMenu_WantsGameMouseReleased()
		|| Filmmaker::UiInputGate_Active())
		return TRUE;

	BOOL result = SetCursorPos(X, Y);
	if(result) g_MirvInputEx.m_MirvInput->Supply_SetCursorPos(X, Y);
	return result;
}

HCURSOR WINAPI new_SetCursor(__in_opt HCURSOR hCursor)
{
	// Same rule as WM_SETCURSOR: the engine re-shows its arrow while spectating; not while steering.
	if (MouseSteeredCamera() && !IsResizeCursor(hCursor)) return SetCursor(nullptr);
	const bool releaseMouse = Filmmaker::MouseCapture_IsFree()
		|| Filmmaker::LiveFxMenu_WantsGameMouseReleased();
	if (Filmmaker::MvmDebugLog_Active())
		Filmmaker::MvmDebugLog_Linef("input.capture", "SetCursor cursor=%p free=%d liveUi=%d",
			hCursor, Filmmaker::MouseCapture_IsFree() ? 1 : 0,
			Filmmaker::LiveFxMenu_WantsGameMouseReleased() ? 1 : 0);
	return SetCursor(releaseMouse && !IsResizeCursor(hCursor) ? CachedArrowCursor() : hCursor);
}

int WINAPI new_ShowCursor(BOOL bShow)
{
	if (Filmmaker::MvmDebugLog_Active())
		Filmmaker::MvmDebugLog_Linef("input.capture", "ShowCursor show=%d free=%d liveUi=%d",
			bShow ? 1 : 0, Filmmaker::MouseCapture_IsFree() ? 1 : 0,
			Filmmaker::LiveFxMenu_WantsGameMouseReleased() ? 1 : 0);
	return ShowCursor(bShow);
}

HWND WINAPI new_SetCapture(__in HWND hWnd)
{
	if (Filmmaker::MvmDebugLog_Active()) {
		static unsigned s_setCaptureCount = 0;
		if ((s_setCaptureCount++ % 15) == 0)
			Filmmaker::MvmDebugLog_Linef("input.capture",
				"SetCapture hwnd=%p free=%d liveUi=%d action=%s",
				hWnd, Filmmaker::MouseCapture_IsFree() ? 1 : 0,
				Filmmaker::LiveFxMenu_WantsGameMouseReleased() ? 1 : 0,
				(Filmmaker::MouseCapture_IsFree() || Filmmaker::LiveFxMenu_WantsGameMouseReleased())
					? "swallow" : "forward");
	}

	// SDL/CS2 may try to reacquire the gameplay capture immediately after a click or
	// activation. In free-mouse mode, report success without installing that capture;
	// the main-thread release pass is still kept as a second line of defence.
	if (Filmmaker::MouseCapture_IsFree() || Filmmaker::LiveFxMenu_WantsGameMouseReleased()
		|| Filmmaker::UiInputGate_Active())
		return hWnd;
	return SetCapture(hWnd);
}

BOOL WINAPI new_ReleaseCapture()
{
	return ReleaseCapture();
}

BOOL WINAPI new_ClipCursor(__in_opt const RECT* lpRect)
{
	if (Filmmaker::MvmDebugLog_Active()) {
		static unsigned s_clipCursorCount = 0;
		if ((s_clipCursorCount++ % 15) == 0) {
			const long left = lpRect ? lpRect->left : 0;
			const long top = lpRect ? lpRect->top : 0;
			const long right = lpRect ? lpRect->right : 0;
			const long bottom = lpRect ? lpRect->bottom : 0;
			Filmmaker::MvmDebugLog_Linef("input.capture",
				"ClipCursor rect=%p bounds=%ld,%ld,%ld,%ld free=%d liveUi=%d action=%s",
				lpRect, left, top, right, bottom,
				Filmmaker::MouseCapture_IsFree() ? 1 : 0,
				Filmmaker::LiveFxMenu_WantsGameMouseReleased() ? 1 : 0,
				(Filmmaker::MouseCapture_IsFree() || Filmmaker::LiveFxMenu_WantsGameMouseReleased())
					? "swallow" : "forward");
		}
	}

	// Releasing a clip must always reach Windows, including during focus loss.
	// Swallowing nullptr preserved the old gameplay clip while the UI was free.
	if (!lpRect) return ClipCursor(nullptr);

	// Returning success prevents CS2 from re-clipping the desktop cursor between
	// main-thread release passes.
	if (Filmmaker::MouseCapture_IsFree() || Filmmaker::LiveFxMenu_WantsGameMouseReleased()
		|| Filmmaker::UiInputGate_Active())
		return TRUE;
	return ClipCursor(lpRect);
}
