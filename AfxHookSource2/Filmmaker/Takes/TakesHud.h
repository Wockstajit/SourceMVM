#pragma once

// The Takes line's one job left in CS2's own HUD. The line itself is drawn by the native UI
// (Ui/Huds/TakesLineHud.cpp, from GetHudStatus). While it shows, CS2's HudAlerts panel is switched
// off: warmup ending restarts the round once, and CS2 answers that with a big MATCH START banner
// right where the line sits. HudAlerts is a Panorama panel, so this stays a small Panorama script
// with nothing of its own on screen.

namespace Filmmaker::Takes {

// Main thread, once per frame.
void RunHudFrame();

} // namespace Filmmaker::Takes
