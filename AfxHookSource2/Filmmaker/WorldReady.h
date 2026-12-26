#pragma once

// True once the player is in the demo or the match: no main menu and no loading screen over the world.
// Our UI waits for it (Ui/Host/NativeUiHost.cpp, MvmTest_CanUseMenu). WorldReadyMath.h has the rules.

#include <string>

namespace Filmmaker {

// Any thread: a line from the engine's console (ConsoleCapture.cpp).
void WorldReady_NoteConsoleLine(const char* line);

// Main thread: what the loading screen last said, a WorldReadyMath::Cover (Panorama/FilmmakerMenu.cpp).
void WorldReady_SupplyLoadingScreen(int cover);

// Main thread, once a frame, before anything asks.
void WorldReady_RunFrame();

// Any thread.
bool WorldReady();

// Main thread: the answer and what it rests on, for `mirv_filmmaker health`.
std::string WorldReady_Describe();

} // namespace Filmmaker
