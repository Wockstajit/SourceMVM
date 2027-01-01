#include "stdafx.h"

#include "UiInputGate.h"

#include "Filmmaker/Debug/MvmDebugLog.h"

#include <Windows.h>
#include <wchar.h>

#include <atomic>
#include <cstdint>

bool AfxConsoleVisible(); // main.cpp: the engine's IGameUIService::Con_IsVisible

namespace {

// --- CS2 pause/main menu ---------------------------------------------------------------------
// Level supplied by the menu pump from CS2's own Panorama show/hide events. The staleness
// guard releases the gate if polling stops (menu JS context torn down while the flag was
// open), so a dead context can never wedge input off.
alignas(64) std::atomic<bool> g_pauseMenuOpen{false};
alignas(64) std::atomic<unsigned long long> g_lastMenuSampleMs{0};
constexpr unsigned long long kMenuStaleMs = 1000;

// --- ReShade overlay -------------------------------------------------------------------------
// Ground truth comes from our own ReShade addon (ReShadeStateAddon/): it tracks the
// `reshade_open_overlay` open/close event and exports the level. The key mirror below is only
// the FALLBACK when the addon is not installed -- mirroring the toggle key was measured
// unreliable (double/missed toggles desynced it, 2026-08-31).
//
// ReShade loads and frees its add-ons itself (at the latest while CS2 quits), so no pointer into
// the addon may outlive one call: a cached export called after ReShade freed the addon crashed in
// SDL's SetCursor during quit (crash report 1565165641030439023). Each query looks the addon up
// again and takes NO loader reference. Any reference of ours, even for one call, can be the one
// that makes ReShade's FreeLibrary skip the addon's detach; ReShade then edits its registration
// record while our FreeLibrary runs that detach on another thread. Without a reference the handle
// is not guaranteed valid once the lookup returns, so the export lookup and the call both run
// under the SEH guard: if ReShade frees the addon between them, the fault reads as "not loaded".
//
// PERFORMANCE: Calling GetModuleHandleExW (PEB loader lock + ~200-DLL scan) + GetProcAddress from
// UiInputGate_Active() runs 2k-16k/sec on high-polling mice and stalls WndProc whenever any thread
// loads a DLL. Instead:
//   1. UiInputGate_Active() / UiInputGate_ForeignUiOpen() read ONLY lock-free atomics.
//   2. LdrRegisterDllNotification (ntdll) tracks whether mvm_reshade_state.addon64 is mapped at
//      all -> zero GetModuleHandleExW calls per frame when the addon is absent.
//   3. While the addon IS loaded, UiInputGate_MainThreadFrame() refreshes g_cachedAddonOverlay on
//      a 33 ms cadence (and immediately after the overlay toggle key), still taking no refcount
//      and keeping every call under SEH.
//   4. Optional MvmUiInputGate_SetReShadeOverlay() export lets an updated addon push state directly
//      with zero polling at all.
typedef unsigned long long (*MvmReShadeOverlayOpen_t)();

constexpr wchar_t kAddonName[] = L"mvm_reshade_state.addon64";
constexpr size_t kAddonNameChars = (sizeof(kAddonName) / sizeof(kAddonName[0])) - 1;
constexpr unsigned long long kAddonPresentPollMs = 33;
constexpr unsigned long long kAddonAbsentPollMs = 2000;

struct AfxUnicodeString {
	USHORT Length;
	USHORT MaximumLength;
	PWSTR Buffer;
};

struct AfxLdrDllNotificationEntry {
	ULONG Flags;
	const AfxUnicodeString* FullDllName;
	const AfxUnicodeString* BaseDllName;
	PVOID DllBase;
	ULONG SizeOfImage;
};

union AfxLdrDllNotificationData {
	AfxLdrDllNotificationEntry Loaded;
	AfxLdrDllNotificationEntry Unloaded;
};

constexpr ULONG kLdrDllNotificationReasonLoaded = 1;
constexpr ULONG kLdrDllNotificationReasonUnloaded = 2;

using FnLdrDllNotification = VOID (CALLBACK*)(ULONG reason, const AfxLdrDllNotificationData* data, PVOID context);
using FnLdrRegisterDllNotification = LONG (NTAPI*)(ULONG flags, FnLdrDllNotification callback, PVOID context, PVOID* cookie);

// Packed single-word addon state eliminates any TOCTOU window between OnLdrDllNotification
// (unload/load on another thread) and main-thread QueryReShadeAddonOverlay():
//   bits [63..3]: 61-bit loader generation, incremented on every LOADED/UNLOADED notification
//   bit  [2]:     present (1 = addon mapped, 0 = absent)
//   bits [1..0]:  overlayCode (0 = absent/unknown -> key-mirror fallback, 1 = closed, 2 = open)
constexpr int kAddonCodeAbsent = 0;
constexpr int kAddonCodeClosed = 1;
constexpr int kAddonCodeOpen   = 2;

constexpr uint64_t PackAddonState(uint64_t gen, bool present, int code) {
	return (gen << 3) | (present ? 4ull : 0ull) | (uint64_t)(code & 3);
}
constexpr uint64_t AddonGen(uint64_t packed) { return packed >> 3; }
constexpr bool AddonPresent(uint64_t packed) { return (packed & 4ull) != 0; }
constexpr int AddonCode(uint64_t packed) { return (int)(packed & 3ull); }

alignas(64) std::atomic<int> g_pushedAddonOverlay{-1}; // -1 = not pushed by addon, 0 = closed, 1 = open
std::atomic<uint64_t> g_addonState{0};
std::atomic<bool> g_refreshUrgent{false};
std::atomic<bool> g_addonSeen{false};

std::atomic<bool> g_overlayOpen{false};
std::atomic<int> g_toggleVk{-1}; // -1 = not initialised, 0 = disabled (no ReShade present)

// Main-thread only state.
bool g_mainInitDone = false;
bool g_ldrNotifyActive = false;
unsigned long long g_lastAddonRefreshMs = 0;

int CallOverlayOpen(HMODULE addon) {
	__try {
		auto fn = (MvmReShadeOverlayOpen_t)GetProcAddress(addon, "MvmReShadeOverlayOpen");
		return fn ? (fn() != 0 ? 1 : 0) : -1;
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		return -1;
	}
}

// 1 = open, 0 = closed, -1 = the addon is not loaded right now.
int QueryReShadeAddonOverlay() {
	HMODULE m = nullptr;
	int open = -1;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, kAddonName, &m) && m)
		open = CallOverlayOpen(m);
	if (g_addonSeen.exchange(open >= 0, std::memory_order_relaxed) != (open >= 0) && Filmmaker::MvmDebugLog_Active())
		Filmmaker::MvmDebugLog_Linef("input.capture", "reshade state addon %s", open >= 0 ? "loaded" : "gone (key mirror fallback)");
	return open;
}

// Main-thread helper: snapshots the packed (generation, present, code) before querying the addon
// and commits via CAS so a concurrent LOADED/UNLOADED loader notification can never be overwritten
// by a stale probe result.
void RefreshAddonState() {
	uint64_t expected = g_addonState.load(std::memory_order_acquire);
	const uint64_t gen = AddonGen(expected);
	const int open = QueryReShadeAddonOverlay();
	const bool nowPresent = (open >= 0);
	const int nowCode = (open < 0) ? kAddonCodeAbsent : (open != 0 ? kAddonCodeOpen : kAddonCodeClosed);
	const uint64_t desired = PackAddonState(gen, nowPresent, nowCode);
	if (!g_addonState.compare_exchange_strong(expected, desired, std::memory_order_acq_rel, std::memory_order_acquire)) {
		// OnLdrDllNotification advanced the generation mid-query; re-probe on next frame if loaded.
		if (AddonPresent(expected))
			g_refreshUrgent.store(true, std::memory_order_release);
	}
}

VOID CALLBACK OnLdrDllNotification(ULONG reason, const AfxLdrDllNotificationData* data, PVOID) {
	if (!data)
		return;
	const AfxUnicodeString* base = nullptr;
	if (reason == kLdrDllNotificationReasonLoaded)
		base = data->Loaded.BaseDllName;
	else if (reason == kLdrDllNotificationReasonUnloaded)
		base = data->Unloaded.BaseDllName;
	else
		return;
	if (!base || !base->Buffer || base->Length != kAddonNameChars * sizeof(wchar_t))
		return;
	if (_wcsnicmp(base->Buffer, kAddonName, kAddonNameChars) != 0)
		return;
	const bool loaded = (reason == kLdrDllNotificationReasonLoaded);
	uint64_t cur = g_addonState.load(std::memory_order_relaxed);
	while (!g_addonState.compare_exchange_weak(
		cur, PackAddonState(AddonGen(cur) + 1, loaded, kAddonCodeAbsent),
		std::memory_order_acq_rel, std::memory_order_relaxed)) {}
	if (loaded) {
		g_refreshUrgent.store(true, std::memory_order_release);
	} else {
		g_pushedAddonOverlay.store(-1, std::memory_order_release);
	}
}

// Only arm when a ReShade module is actually in the process. It loads as a d3d11.dll proxy
// here, so the module NAME is ambiguous -- probe for a ReShade-specific export instead. Then
// read the overlay toggle key from ReShade.ini beside the exe ([INPUT] KeyOverlay=vk,...).
int ResolveToggleVk() {
	const wchar_t* const candidates[] = {L"d3d11.dll", L"dxgi.dll", L"ReShade64.dll"};
	bool reshadePresent = false;
	for (const wchar_t* name : candidates) {
		if (HMODULE m = GetModuleHandleW(name)) {
			if (GetProcAddress(m, "ReShadeRegisterAddon")) { reshadePresent = true; break; }
		}
	}
	if (!reshadePresent) return 0;

	wchar_t ini[MAX_PATH] = L"";
	GetModuleFileNameW(nullptr, ini, MAX_PATH);
	if (wchar_t* slash = wcsrchr(ini, L'\\')) *slash = 0;
	wcscat_s(ini, L"\\ReShade.ini");
	wchar_t value[64] = L"";
	GetPrivateProfileStringW(L"INPUT", L"KeyOverlay", L"36", value, 64, ini);
	const int vk = _wtoi(value); // first comma-separated field; _wtoi stops at the comma
	return vk > 0 ? vk : 36;     // VK_HOME is ReShade's default
}

void EnsureMainThreadInit() {
	if (g_mainInitDone)
		return;
	g_mainInitDone = true;

	// Resolve ReShade.ini on the main thread, never synchronously inside WndProc on first keypress.
	if (g_toggleVk.load(std::memory_order_relaxed) < 0)
		g_toggleVk.store(ResolveToggleVk(), std::memory_order_relaxed);

	// Register DLL load/unload notifications before the initial probe so no concurrent load is missed.
	if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
		auto regFn = (FnLdrRegisterDllNotification)GetProcAddress(ntdll, "LdrRegisterDllNotification");
		PVOID cookie = nullptr;
		if (regFn && regFn(0, &OnLdrDllNotification, nullptr, &cookie) == 0 && cookie)
			g_ldrNotifyActive = true;
	}

	RefreshAddonState();
	g_lastAddonRefreshMs = GetTickCount64();
}

} // namespace

// Optional push entry point for an updated mvm_reshade_state.addon64 (-1 = detached, 0 = closed, 1 = open).
extern "C" __declspec(dllexport) void MvmUiInputGate_SetReShadeOverlay(int state) {
	g_pushedAddonOverlay.store(state < 0 ? -1 : (state != 0 ? 1 : 0), std::memory_order_relaxed);
}

void Filmmaker::UiInputGate_SupplyPauseMenuOpen(bool open) {
	const bool prev = g_pauseMenuOpen.load(std::memory_order_relaxed);
	if (open != prev && MvmDebugLog_Active())
		MvmDebugLog_Linef("input.capture", "cs2 pause/main menu %s -- director taps %s",
			open ? "OPEN" : "closed", open ? "standing down" : "active");
	// Only refresh the staleness timestamp while the menu is open: UiInputGate_PauseMenuOpen()
	// short-circuits immediately when g_pauseMenuOpen is false, so writing every closed frame is
	// unused work that dirties a cache line read by the render thread.
	if (open) {
		g_lastMenuSampleMs.store(GetTickCount64(), std::memory_order_relaxed);
		if (!prev)
			g_pauseMenuOpen.store(true, std::memory_order_release);
	} else if (prev) {
		g_pauseMenuOpen.store(false, std::memory_order_release);
	}
}

void Filmmaker::UiInputGate_MainThreadFrame() {
	EnsureMainThreadInit();
	if (g_pushedAddonOverlay.load(std::memory_order_relaxed) >= 0)
		return;

	const bool present = AddonPresent(g_addonState.load(std::memory_order_acquire));
	const bool urgent = g_refreshUrgent.load(std::memory_order_relaxed)
		&& g_refreshUrgent.exchange(false, std::memory_order_relaxed);

	if (!present && g_ldrNotifyActive && !urgent)
		return;

	const unsigned long long now = GetTickCount64();
	const unsigned long long interval = present ? kAddonPresentPollMs : kAddonAbsentPollMs;
	if (!urgent && (now - g_lastAddonRefreshMs) < interval)
		return;

	g_lastAddonRefreshMs = now;
	RefreshAddonState();
}

bool Filmmaker::UiInputGate_ForeignUiOpen(bool consoleOpen) {
	// The developer console: its scroll, clicks and typing are its own (user report 2026-10-18:
	// the wheel over an open console moved the camera instead of scrolling the console).
	if (consoleOpen)
		return true;
	const int pushed = g_pushedAddonOverlay.load(std::memory_order_relaxed);
	if (pushed >= 0) {
		if (pushed != 0)
			return true;
	} else {
		const int code = AddonCode(g_addonState.load(std::memory_order_relaxed));
		if (code == kAddonCodeOpen)
			return true;
		if (code == kAddonCodeAbsent && g_overlayOpen.load(std::memory_order_relaxed))
			return true; // key-mirror fallback, only without the state addon
	}
	return UiInputGate_PauseMenuOpen();
}

bool Filmmaker::UiInputGate_Active() {
	return UiInputGate_ForeignUiOpen(AfxConsoleVisible());
}

bool Filmmaker::UiInputGate_PauseMenuOpen() {
	if (!g_pauseMenuOpen.load(std::memory_order_acquire)) return false;
	const unsigned long long stamp = g_lastMenuSampleMs.load(std::memory_order_relaxed);
	return stamp != 0 && (GetTickCount64() - stamp) < kMenuStaleMs;
}

void Filmmaker::UiInputGate_OnKeyDown(unsigned vk, long long lParam) {
	// g_toggleVk is initialized once on the main thread in UiInputGate_MainThreadFrame() so the
	// first keypress never hits synchronous ReShade.ini disk I/O inside WndProc.
	const int toggleVk = g_toggleVk.load(std::memory_order_relaxed);
	if (toggleVk <= 0 || (int)vk != toggleVk) return;
	if (lParam & (1ll << 30)) return; // autorepeat -- only the initial press toggles

	const bool open = !g_overlayOpen.load(std::memory_order_relaxed);
	g_overlayOpen.store(open, std::memory_order_relaxed);
	if (AddonPresent(g_addonState.load(std::memory_order_relaxed)))
		g_refreshUrgent.store(true, std::memory_order_relaxed);
	if (MvmDebugLog_Active())
		MvmDebugLog_Linef("input.capture", "reshade overlay believed %s (vk=%d)",
			open ? "OPEN -- director taps standing down" : "closed", toggleVk);
}
