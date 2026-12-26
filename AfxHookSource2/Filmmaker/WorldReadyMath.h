#pragma once

// Whether the player can see the world, or a menu or loading screen still covers it. CS2 prints a line
// on every change ("ChangeGameUIState: CSGO_GAME_UI_STATE_LOADINGSCREEN -> CSGO_GAME_UI_STATE_INGAME");
// the level name and the demo's own state are set seconds before that. Engine-free (WorldReady.h).

#include <cstring>

namespace Filmmaker {
namespace WorldReadyMath {

enum class Screen : int {
	Unknown = 0, // no line seen yet
	Covered,     // main menu, loading screen
	World,       // in the match or the demo, with or without the Esc menu over it
};

// Reads a console line. False when it says nothing about the screen.
inline bool ReadLine(const char* line, Screen& out) {
	if (!line) return false;
	const char* at = std::strstr(line, "ChangeGameUIState:");
	if (!at) return false;
	const char* to = std::strstr(at, "->");
	if (!to) return false;
	if (std::strstr(to, "_INGAME") || std::strstr(to, "_PAUSEMENU")) out = Screen::World;
	else if (std::strstr(to, "_LOADINGSCREEN") || std::strstr(to, "_MAINMENU") || std::strstr(to, "_INVALID")) out = Screen::Covered;
	else return false; // a state this does not know: keep what was known
	return true;
}

// The loading screen itself, from its own Panorama events (Panorama/FilmmakerMenu.cpp).
enum class Cover : int {
	Unknown = 0, // no load seen from its start
	Up,          // a load has begun and its screen has not gone yet
	Gone,        // it has faded out
};

// Called once a frame. CS2 says "in game" when the world runs, but the loading screen stays over it: for
// a second and a half in a match, three seconds and more in a demo. So the world counts once that screen
// is gone. The way into a map also passes through "in game" for a moment before the loading screen, so it
// has to stay for a few frames. No answer may hide the UI for good: each has a limit.
struct Gate {
	static constexpr int kSettleFrames = 10;
	static constexpr unsigned long long kUnknownMs = 6000; // no word from the loading screen
	static constexpr unsigned long long kUpMs = 20000;     // it never said that it went
	Screen last = Screen::Unknown;
	unsigned lastCovers = 0;
	unsigned long long since = 0;
	int frames = 0;

	// `covers`: how many times something has covered the world so far. A whole load can pass between two
	// frames, so `now` alone may not show it.
	bool Ready(Screen now, unsigned covers, Cover cover, unsigned long long nowMs) {
		if (now != last || covers != lastCovers) { last = now; lastCovers = covers; since = nowMs; frames = 0; }
		else if (frames < kSettleFrames) ++frames;
		if (now == Screen::Unknown) return cover != Cover::Up; // a game that never prints the line: early rather than never
		if (now != Screen::World || frames < kSettleFrames) return false;
		return cover == Cover::Gone || nowMs - since >= (cover == Cover::Up ? kUpMs : kUnknownMs);
	}
};

} // namespace WorldReadyMath
} // namespace Filmmaker
