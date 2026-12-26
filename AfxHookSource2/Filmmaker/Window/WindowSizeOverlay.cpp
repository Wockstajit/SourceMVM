#include "WindowSizeOverlay.h"

#include <windows.h>

#include <climits>
#include <string>

namespace Filmmaker {

namespace {

const wchar_t* const kClassName = L"SourceMvmWindowSizeOverlay";
constexpr UINT_PTR kHideTimerId = 1;

// Design sizes at 96 DPI; scaled by the anchor window's DPI at show time.
// Wide enough for the longest secondary line the readout produces, which is the un-snapped case
// with the hint: "7:5 . closest 1.43:1 (-2.1%) . SHIFT to snap".
constexpr int kBaseWidth = 380;
constexpr int kBaseHeight = 104;
constexpr int kBaseCorner = 14;
constexpr int kBasePrimaryFont = 34;
constexpr int kBaseSecondaryFont = 16;

struct Overlay {
	HWND hwnd = nullptr;
	ATOM classAtom = 0;
	bool visible = false;
	ULONGLONG hideAt = 0;
	int dpi = 96;
	HFONT primaryFont = nullptr;
	HFONT secondaryFont = nullptr;
	int fontDpi = 0;
	std::wstring primary;
	std::wstring secondary;
	// Deduplication & cached GDI paint objects (avoids per-drag-pixel SetWindowRgn + 4 GDI allocs).
	int lastX = INT_MIN, lastY = INT_MIN;
	int lastW = 0, lastH = 0;
	int rgnW = 0, rgnH = 0, rgnDpi = 0;
	std::string lastPrimaryUtf8;
	std::string lastSecondaryUtf8;
	HDC memDC = nullptr;
	HBITMAP memBitmap = nullptr;
	HGDIOBJ memOldBitmap = nullptr;
	int memW = 0, memH = 0;
	HBRUSH bgBrush = nullptr;
	HPEN borderPen = nullptr;
};

Overlay& Get() {
	static Overlay s_overlay;
	return s_overlay;
}

int Scaled(int value, int dpi) {
	return MulDiv(value, dpi, 96);
}

std::wstring Widen(const std::string& utf8) {
	if (utf8.empty())
		return std::wstring();
	const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), nullptr, 0);
	if (needed <= 0)
		return std::wstring();
	std::wstring out((size_t)needed, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &out[0], needed);
	return out;
}

// GetDpiForWindow is Windows 10 1607+. Resolved dynamically so the DLL still loads on anything
// older; the fallback is the desktop DC, which is correct for a single-monitor 96 DPI setup and
// merely imprecise otherwise.
int DpiForWindow(HWND hwnd) {
	using Fn = UINT (WINAPI*)(HWND);
	static Fn s_getDpiForWindow = nullptr;
	static bool s_resolved = false;
	if (!s_resolved) {
		s_resolved = true;
		if (HMODULE user32 = GetModuleHandleW(L"user32.dll"))
			s_getDpiForWindow = (Fn)GetProcAddress(user32, "GetDpiForWindow");
	}
	if (s_getDpiForWindow && hwnd) {
		const UINT dpi = s_getDpiForWindow(hwnd);
		if (dpi >= 72 && dpi <= 480)
			return (int)dpi;
	}
	if (HDC screen = GetDC(nullptr)) {
		const int dpi = GetDeviceCaps(screen, LOGPIXELSX);
		ReleaseDC(nullptr, screen);
		if (dpi >= 72 && dpi <= 480)
			return dpi;
	}
	return 96;
}

void EnsureFonts(Overlay& overlay) {
	if (overlay.fontDpi == overlay.dpi && overlay.primaryFont && overlay.secondaryFont)
		return;

	if (overlay.primaryFont) { DeleteObject(overlay.primaryFont); overlay.primaryFont = nullptr; }
	if (overlay.secondaryFont) { DeleteObject(overlay.secondaryFont); overlay.secondaryFont = nullptr; }

	auto make = [&](int basePx, int weight) -> HFONT {
		return CreateFontW(-Scaled(basePx, overlay.dpi), 0, 0, 0, weight, FALSE, FALSE, FALSE,
			DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
			DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
	};
	overlay.primaryFont = make(kBasePrimaryFont, FW_SEMIBOLD);
	overlay.secondaryFont = make(kBaseSecondaryFont, FW_NORMAL);
	overlay.fontDpi = overlay.dpi;
}

void ReleasePaintCache(Overlay& overlay) {
	if (overlay.memDC) {
		if (overlay.memOldBitmap) {
			SelectObject(overlay.memDC, overlay.memOldBitmap);
			overlay.memOldBitmap = nullptr;
		}
		DeleteDC(overlay.memDC);
		overlay.memDC = nullptr;
	}
	if (overlay.memBitmap) {
		DeleteObject(overlay.memBitmap);
		overlay.memBitmap = nullptr;
	}
	overlay.memW = 0;
	overlay.memH = 0;
	if (overlay.bgBrush) { DeleteObject(overlay.bgBrush); overlay.bgBrush = nullptr; }
	if (overlay.borderPen) { DeleteObject(overlay.borderPen); overlay.borderPen = nullptr; }
}

bool EnsurePaintCache(Overlay& overlay, HDC hdc, int width, int height) {
	if (width <= 0 || height <= 0)
		return false;
	if (!overlay.bgBrush)
		overlay.bgBrush = CreateSolidBrush(RGB(16, 17, 20));
	if (!overlay.borderPen)
		overlay.borderPen = CreatePen(PS_SOLID, 1, RGB(72, 76, 84));
	if (!overlay.bgBrush || !overlay.borderPen)
		return false;
	if (overlay.memDC && overlay.memBitmap && overlay.memW == width && overlay.memH == height)
		return true;

	if (overlay.memDC) {
		if (overlay.memOldBitmap) {
			SelectObject(overlay.memDC, overlay.memOldBitmap);
			overlay.memOldBitmap = nullptr;
		}
		DeleteDC(overlay.memDC);
		overlay.memDC = nullptr;
	}
	if (overlay.memBitmap) {
		DeleteObject(overlay.memBitmap);
		overlay.memBitmap = nullptr;
	}
	overlay.memW = 0;
	overlay.memH = 0;

	HDC mem = CreateCompatibleDC(hdc);
	if (!mem)
		return false;
	HBITMAP bitmap = CreateCompatibleBitmap(hdc, width, height);
	if (!bitmap) {
		DeleteDC(mem);
		return false;
	}
	overlay.memDC = mem;
	overlay.memBitmap = bitmap;
	overlay.memOldBitmap = SelectObject(mem, bitmap);
	overlay.memW = width;
	overlay.memH = height;
	return true;
}

void Paint(HWND hwnd) {
	Overlay& overlay = Get();

	PAINTSTRUCT ps;
	HDC hdc = BeginPaint(hwnd, &ps);
	if (!hdc)
		return;

	RECT client;
	GetClientRect(hwnd, &client);
	const int width = client.right - client.left;
	const int height = client.bottom - client.top;

	// Double buffered with cached DC/bitmap/brush/pen (recreated only on size/DPI change).
	if (!EnsurePaintCache(overlay, hdc, width, height)) {
		EndPaint(hwnd, &ps);
		return;
	}
	HDC mem = overlay.memDC;

	FillRect(mem, &client, overlay.bgBrush);

	HGDIOBJ oldPen = SelectObject(mem, overlay.borderPen);
	HGDIOBJ oldBrush = SelectObject(mem, GetStockObject(NULL_BRUSH));
	Rectangle(mem, 0, 0, width, height);
	SelectObject(mem, oldBrush);
	SelectObject(mem, oldPen);

	EnsureFonts(overlay);
	SetBkMode(mem, TRANSPARENT);

	const int pad = Scaled(10, overlay.dpi);
	RECT primaryRect = { pad, pad, width - pad, height / 2 + Scaled(10, overlay.dpi) };
	HGDIOBJ oldFont = SelectObject(mem, overlay.primaryFont);
	SetTextColor(mem, RGB(240, 242, 245));
	DrawTextW(mem, overlay.primary.c_str(), (int)overlay.primary.size(), &primaryRect,
		DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

	RECT secondaryRect = { pad, primaryRect.bottom, width - pad, height - pad };
	SelectObject(mem, overlay.secondaryFont);
	SetTextColor(mem, RGB(158, 165, 176));
	DrawTextW(mem, overlay.secondary.c_str(), (int)overlay.secondary.size(), &secondaryRect,
		DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
	SelectObject(mem, oldFont);

	BitBlt(hdc, 0, 0, width, height, mem, 0, 0, SRCCOPY);
	EndPaint(hwnd, &ps);
}

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	switch (msg) {
	case WM_PAINT:
		Paint(hwnd);
		return 0;
	case WM_ERASEBKGND:
		return 1; // fully painted in WM_PAINT
	case WM_TIMER:
		if (wParam == kHideTimerId) {
			KillTimer(hwnd, kHideTimerId);
			WindowSizeOverlay_Hide();
			return 0;
		}
		break;
	case WM_NCHITTEST:
		return HTTRANSPARENT; // never steal a click from the game window underneath
	case WM_DESTROY: {
		Overlay& o = Get();
		o.hwnd = nullptr;
		o.visible = false;
		o.lastX = INT_MIN; o.lastY = INT_MIN;
		o.lastW = o.lastH = 0;
		o.rgnW = o.rgnH = o.rgnDpi = 0;
		ReleasePaintCache(o);
		return 0;
	}
	}
	return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HINSTANCE SelfModule() {
	HMODULE self = nullptr;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		(LPCWSTR)&OverlayWndProc, &self);
	return (HINSTANCE)self;
}

bool EnsureWindow(Overlay& overlay) {
	if (overlay.hwnd)
		return true;

	HINSTANCE instance = SelfModule();
	if (!overlay.classAtom) {
		WNDCLASSEXW wc = {};
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = &OverlayWndProc;
		wc.hInstance = instance;
		wc.hCursor = nullptr;
		wc.hbrBackground = nullptr;
		wc.lpszClassName = kClassName;
		overlay.classAtom = RegisterClassExW(&wc);
		if (!overlay.classAtom && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
			return false;
	}

	overlay.hwnd = CreateWindowExW(
		WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOPMOST,
		kClassName, L"", WS_POPUP,
		0, 0, Scaled(kBaseWidth, overlay.dpi), Scaled(kBaseHeight, overlay.dpi),
		nullptr, nullptr, instance, nullptr);
	if (!overlay.hwnd)
		return false;

	// Constant alpha rather than per-pixel: GDI text drawing zeroes the alpha channel, so a
	// per-pixel layered window would need the whole "premultiply and repair alpha" dance for no
	// visible gain on an opaque card.
	SetLayeredWindowAttributes(overlay.hwnd, 0, 235, LWA_ALPHA);
	return true;
}

void ApplyRoundedRegion(Overlay& overlay, int width, int height) {
	if (overlay.rgnW == width && overlay.rgnH == height && overlay.rgnDpi == overlay.dpi)
		return;
	const int corner = Scaled(kBaseCorner, overlay.dpi);
	HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, corner, corner);
	if (region) {
		SetWindowRgn(overlay.hwnd, region, FALSE); // window owns the region now
		overlay.rgnW = width;
		overlay.rgnH = height;
		overlay.rgnDpi = overlay.dpi;
	}
}

} // namespace

void WindowSizeOverlay_Show(void* anchorHwnd, int centerX, int centerY,
	const std::string& primary, const std::string& secondary) {
	Overlay& overlay = Get();
	HWND anchor = (HWND)anchorHwnd;

	const int prevDpi = overlay.dpi;
	overlay.dpi = DpiForWindow(anchor);
	if (!EnsureWindow(overlay))
		return;

	const int width = Scaled(kBaseWidth, overlay.dpi);
	const int height = Scaled(kBaseHeight, overlay.dpi);
	const int x = centerX - width / 2;
	const int y = centerY - height / 2;

	const bool wasVisible = overlay.visible;
	const bool posChanged = (x != overlay.lastX || y != overlay.lastY);
	const bool sizeChanged = (width != overlay.lastW || height != overlay.lastH || prevDpi != overlay.dpi);
	const bool textChanged = (primary != overlay.lastPrimaryUtf8 || secondary != overlay.lastSecondaryUtf8);

	if (overlay.hideAt != 0) {
		KillTimer(overlay.hwnd, kHideTimerId);
		overlay.hideAt = 0;
	}

	// Shift-snapped drags emit many identical WM_SIZING steps in a row: skip Win32/GDI work entirely.
	if (wasVisible && !posChanged && !sizeChanged && !textChanged)
		return;

	if (textChanged || (overlay.primary.empty() && !primary.empty())) {
		overlay.lastPrimaryUtf8 = primary;
		overlay.lastSecondaryUtf8 = secondary;
		overlay.primary = Widen(primary);
		overlay.secondary = Widen(secondary);
	}

	if (!wasVisible || posChanged || sizeChanged) {
		UINT flags = SWP_NOACTIVATE;
		if (!wasVisible) flags |= SWP_SHOWWINDOW;
		if (wasVisible && !sizeChanged) flags |= SWP_NOSIZE;
		if (wasVisible && !posChanged) flags |= SWP_NOMOVE;
		SetWindowPos(overlay.hwnd, HWND_TOPMOST, x, y, width, height, flags);
		overlay.lastX = x;
		overlay.lastY = y;
		overlay.lastW = width;
		overlay.lastH = height;
	}
	ApplyRoundedRegion(overlay, width, height);
	overlay.visible = true;

	// Synchronous repaint only when newly shown or text/size/DPI actually changed.
	if (!wasVisible || textChanged || sizeChanged)
		RedrawWindow(overlay.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
}

void WindowSizeOverlay_MoveTo(int centerX, int centerY) {
	Overlay& overlay = Get();
	if (!overlay.hwnd || !overlay.visible)
		return;

	const int width = Scaled(kBaseWidth, overlay.dpi);
	const int height = Scaled(kBaseHeight, overlay.dpi);
	const int x = centerX - width / 2;
	const int y = centerY - height / 2;
	if (x == overlay.lastX && y == overlay.lastY)
		return;

	// Position only: SWP_NOSIZE keeps the card as it is, and the hide timer is deliberately left
	// running -- moving the window is not a reason for the readout to live longer.
	SetWindowPos(overlay.hwnd, HWND_TOPMOST, x, y, 0, 0,
		SWP_NOACTIVATE | SWP_NOSIZE);
	overlay.lastX = x;
	overlay.lastY = y;
}

void WindowSizeOverlay_HideAfter(unsigned holdMs) {
	Overlay& overlay = Get();
	if (!overlay.hwnd || !overlay.visible)
		return;
	overlay.hideAt = GetTickCount64() + holdMs;
	SetTimer(overlay.hwnd, kHideTimerId, holdMs, nullptr);
}

void WindowSizeOverlay_Pump() {
	Overlay& overlay = Get();
	// SDL may only dispatch messages for its own window after the modal loop.
	// Keep the same deadline on the main-frame pump as well as the native timer.
	if (overlay.visible && overlay.hideAt && GetTickCount64() >= overlay.hideAt)
		WindowSizeOverlay_Hide();
}

void WindowSizeOverlay_Hide() {
	Overlay& overlay = Get();
	if (!overlay.hwnd)
		return;
	KillTimer(overlay.hwnd, kHideTimerId);
	overlay.hideAt = 0;
	ShowWindow(overlay.hwnd, SW_HIDE);
	overlay.visible = false;
	// Release cached offscreen GDI bitmap/DC while hidden so idle GDI memory stays zero.
	ReleasePaintCache(overlay);
}

bool WindowSizeOverlay_Visible() {
	return Get().visible;
}

void WindowSizeOverlay_Shutdown() {
	Overlay& overlay = Get();
	if (overlay.hwnd) {
		KillTimer(overlay.hwnd, kHideTimerId);
		DestroyWindow(overlay.hwnd);
		overlay.hwnd = nullptr;
	}
	overlay.visible = false;
	overlay.lastX = INT_MIN; overlay.lastY = INT_MIN;
	overlay.lastW = overlay.lastH = 0;
	overlay.rgnW = overlay.rgnH = overlay.rgnDpi = 0;
	overlay.lastPrimaryUtf8.clear();
	overlay.lastSecondaryUtf8.clear();
	ReleasePaintCache(overlay);
	if (overlay.primaryFont) { DeleteObject(overlay.primaryFont); overlay.primaryFont = nullptr; }
	if (overlay.secondaryFont) { DeleteObject(overlay.secondaryFont); overlay.secondaryFont = nullptr; }
	overlay.fontDpi = 0;
	if (overlay.classAtom) {
		UnregisterClassW(kClassName, SelfModule());
		overlay.classAtom = 0;
	}
}

} // namespace Filmmaker
