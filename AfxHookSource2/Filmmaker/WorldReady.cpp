#include "WorldReady.h"

#include "WorldReadyMath.h"

#include "Debug/MvmDebugLog.h"

#include <windows.h>

#include <atomic>
#include <cstdio>

namespace Filmmaker {

namespace {

std::atomic<int> g_screen{ (int)WorldReadyMath::Screen::Unknown };
std::atomic<int> g_cover{ (int)WorldReadyMath::Cover::Unknown };
std::atomic<unsigned> g_covers{ 0 };
std::atomic<bool> g_ready{ false };
unsigned long long g_waitedMs = 0; // from "in game" to the last time the answer became yes
WorldReadyMath::Gate g_gate;

} // namespace

void WorldReady_NoteConsoleLine(const char* line) {
	WorldReadyMath::Screen screen;
	if (!WorldReadyMath::ReadLine(line, screen)) return;
	if (screen == WorldReadyMath::Screen::Covered) {
		g_covers.fetch_add(1, std::memory_order_relaxed);
		g_ready.store(false, std::memory_order_relaxed); // the frame that notices may come after the load
	}
	g_screen.store((int)screen, std::memory_order_relaxed);
}

void WorldReady_SupplyLoadingScreen(int cover) {
	g_cover.store(cover, std::memory_order_relaxed);
}

void WorldReady_RunFrame() {
	static bool s_logged = false;
	const int screen = g_screen.load(std::memory_order_relaxed), cover = g_cover.load(std::memory_order_relaxed);
	const unsigned long long now = GetTickCount64();
	const bool ready = g_gate.Ready((WorldReadyMath::Screen)screen, g_covers.load(std::memory_order_relaxed),
		(WorldReadyMath::Cover)cover, now);
	g_ready.store(ready, std::memory_order_relaxed);
	if (ready != s_logged) {
		s_logged = ready;
		if (ready) g_waitedMs = now - g_gate.since;
		MvmDebugLog_LinefAlways("worldready", "%s (screen %d, loading screen %d)", ready ? "in the world" : "covered by a menu or a loading screen", screen, cover);
	}
}

bool WorldReady() {
	// Covered counts at once, between two frames too.
	return g_ready.load(std::memory_order_relaxed)
		&& g_screen.load(std::memory_order_relaxed) != (int)WorldReadyMath::Screen::Covered;
}

std::string WorldReady_Describe() {
	static const char* const kScreens[] = { "nothing said yet", "a menu or a loading screen", "in game" };
	static const char* const kCovers[] = { "unknown", "up", "gone" };
	char line[160];
	std::snprintf(line, sizeof line, "%s (the game: %s, loading screen: %s, waited %llu ms for it, loads %u)", WorldReady() ? "yes" : "no",
		kScreens[g_screen.load() % 3], kCovers[(unsigned)g_cover.load() % 3], g_waitedMs, g_covers.load());
	return line;
}

} // namespace Filmmaker
