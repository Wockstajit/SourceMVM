#pragma once

// Shared main-thread preview-pawn snapshot for DeathAnimPreview, PreviewRenderFlag, and
// PreviewAnimTick. All three previously walked client-only entity slots 0x4000..0x8000 (16,384
// SEH-guarded lookups each) independently while a preview was open; sharing one timestamped
// snapshot cuts active scan work by up to 3x while preserving identical discovery behavior.

#include "../../ClientEntitySystem.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstring>

namespace Filmmaker {

constexpr int kPreviewPawnClientOnlyBase = 0x4000;
constexpr int kPreviewPawnMaxHandleIndex = 0x8000;
constexpr int kPreviewPawnMaxCount = 16;

struct PreviewPawnSnapshot {
	int indices[kPreviewPawnMaxCount] = {};
	int count = 0;
	ULONGLONG scannedAtMs = 0;
};

inline CEntityInstance* PreviewPawn_WideResolve(int index) {
	if (index < 0 || index >= kPreviewPawnMaxHandleIndex || !g_pEntityList || !*g_pEntityList || !g_GetEntityFromIndex)
		return nullptr;
	__try { return (CEntityInstance*)g_GetEntityFromIndex(*g_pEntityList, index); }
	__except (1) { return nullptr; }
}

inline const char* PreviewPawn_SafeClassName(CEntityInstance* e) {
	if (!e) return nullptr;
	__try { return e->GetClassName(); } __except (1) { return nullptr; }
}

inline const char* PreviewPawn_SafeClientClassName(CEntityInstance* e) {
	if (!e) return nullptr;
	__try { return e->GetClientClassName(); } __except (1) { return nullptr; }
}

inline bool PreviewPawn_ContainsNoCase(const char* haystack, const char* needle) {
	if (!haystack || !needle || !*needle) return false;
	const size_t n = std::strlen(needle);
	for (const char* p = haystack; *p; ++p)
		if (0 == _strnicmp(p, needle, n)) return true;
	return false;
}

inline bool PreviewPawn_IsPreview(CEntityInstance* e) {
	if (!e) return false;
	return PreviewPawn_ContainsNoCase(PreviewPawn_SafeClassName(e), "previewplayer")
		|| PreviewPawn_ContainsNoCase(PreviewPawn_SafeClientClassName(e), "previewplayer");
}

inline PreviewPawnSnapshot& PreviewPawnCache_Storage() {
	static PreviewPawnSnapshot s_snap;
	return s_snap;
}

// Main-thread only. Reuses the cached scan within 450 ms (~27-30 frames) when pawns are already
// known, or 120 ms when empty; `force = true` always performs a fresh scan immediately.
inline const PreviewPawnSnapshot& PreviewPawnCache_Get(bool force = false) {
	PreviewPawnSnapshot& snap = PreviewPawnCache_Storage();
	const ULONGLONG now = GetTickCount64();
	const ULONGLONG ttl = (snap.count > 0) ? 450ull : 120ull;
	if (!force && snap.scannedAtMs != 0 && (now - snap.scannedAtMs) < ttl)
		return snap;
	snap.count = 0;
	for (int i = kPreviewPawnClientOnlyBase; i < kPreviewPawnMaxHandleIndex && snap.count < kPreviewPawnMaxCount; ++i) {
		CEntityInstance* e = PreviewPawn_WideResolve(i);
		if (e && PreviewPawn_IsPreview(e))
			snap.indices[snap.count++] = i;
	}
	snap.scannedAtMs = now;
	return snap;
}

} // namespace Filmmaker
