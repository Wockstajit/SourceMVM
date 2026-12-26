// When our UI may draw: the lines are the ones CS2 printed on the way into a private match and a demo.

#include "../../AfxHookSource2/Filmmaker/WorldReadyMath.h"

#include <cstdio>

using namespace Filmmaker::WorldReadyMath;

static int g_failures = 0;
#define CHECK(cond)                                                     \
	do {                                                                \
		if (!(cond)) {                                                  \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			++g_failures;                                               \
		}                                                               \
	} while (0)

int main() {
	Screen s = Screen::Unknown;
	Gate gate;
	unsigned covers = 0;
	// The answer after `frames` more frames, 16 ms apart.
	unsigned long long now = 0;
	const auto After = [&](int frames, Cover cover) {
		bool ready = false;
		for (int i = 0; i < frames; ++i) ready = gate.Ready(s, covers, cover, now += 16);
		return ready;
	};
	CHECK(After(1, Cover::Unknown)); // a game that never says anything shows the UI

	// Into a match: "in game" for a moment, then the loading screen, then the match.
	CHECK(ReadLine("ChangeGameUIState: CSGO_GAME_UI_STATE_INVALID -> CSGO_GAME_UI_STATE_MAINMENU\n", s) && s == Screen::Covered);
	++covers;
	CHECK(!After(100, Cover::Unknown));
	CHECK(ReadLine("ChangeGameUIState: CSGO_GAME_UI_STATE_MAINMENU -> CSGO_GAME_UI_STATE_INGAME\n", s) && s == Screen::World);
	CHECK(!After(2, Cover::Gone)); // the word is left from the load before
	CHECK(ReadLine("ChangeGameUIState: CSGO_GAME_UI_STATE_INGAME -> CSGO_GAME_UI_STATE_LOADINGSCREEN\n", s) && s == Screen::Covered);
	++covers;
	CHECK(!After(1000, Cover::Up)); // however long it loads
	CHECK(ReadLine("ChangeGameUIState: CSGO_GAME_UI_STATE_LOADINGSCREEN -> CSGO_GAME_UI_STATE_INGAME", s));
	CHECK(!After(300, Cover::Up)); // it lies over the running world for seconds
	CHECK(After(1, Cover::Gone));

	// The Esc menu lies over the world. The UI is back in the next moment after it.
	CHECK(ReadLine("ChangeGameUIState: CSGO_GAME_UI_STATE_INGAME -> CSGO_GAME_UI_STATE_PAUSEMENU", s) && s == Screen::World);
	CHECK(After(1, Cover::Gone));

	// Another demo: the hook gets no frame while it loads, and sees only the world before and after.
	covers += 2;
	CHECK(!After(1, Cover::Up));
	CHECK(!After(180, Cover::Up));
	CHECK(After(1, Cover::Gone));

	// A loading screen that never says it went, or says nothing at all, cannot keep the UI away.
	++covers;
	CHECK(!After(200, Cover::Up) && After(1200, Cover::Up));
	++covers;
	CHECK(!After(200, Cover::Unknown) && After(200, Cover::Unknown));

	// Everything else says nothing.
	CHECK(!ReadLine(nullptr, s) && !ReadLine("CSGO_GAME_UI_STATE_LOADINGSCREEN", s));
	CHECK(!ReadLine("ChangeGameUIState: CSGO_GAME_UI_STATE_INGAME", s));
	CHECK(!ReadLine("ChangeGameUIState: CSGO_GAME_UI_STATE_INGAME -> CSGO_GAME_UI_STATE_SOMETHING", s) && s == Screen::World);

	if (g_failures) {
		std::printf("world-ready-math-tests: %d failure(s)\n", g_failures);
		return 1;
	}
	std::printf("world-ready-math-tests: all passed\n");
	return 0;
}
