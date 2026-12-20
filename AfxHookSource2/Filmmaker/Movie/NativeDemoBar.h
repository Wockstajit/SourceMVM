#pragma once

// NATIVE DEMO BAR: what CS2's own demo bar knows, read for the engine-side features. Non-visual.
//
// CS2's demo bar panel (HudDemoController) is the one source that names the spectated player in a
// GOTV demo: such a demo reports no local observer (AfxGetLocalObserverState reads mode 0 / target
// -1, see ClientEntitySystem.cpp AfxGetSpectatedPawnIndex) and the render-eye match only works in
// first person. Its GetDemoControllerState / GetDemoPlayers / SpectatePlayer calls live on that
// panel only, so a tiny registered Panorama script ($.MvmDemoBar) reads it once a frame and writes
// the answers as attributes on the HUD context panel. It builds no panel of its own and changes
// nothing on screen. The same script reads the bar's camera label and its on-screen rect.
//
// Main thread: NativeDemoBar_MainThreadFrame once a frame (Filmmaker::RunMainThreadFrame) and every
// getter except NativeDemoBar_Contains, which any thread may call. Values hold through the few
// frames a demo_gototick seek reports no demo, and reset when the demo really closes.

#include <string>

namespace Filmmaker {

void NativeDemoBar_MainThreadFrame();

// The spectated player's PAWN entity index, -1 in free cam or when unknown.
int NativeDemoBar_SpectatedPawn();
// The observer mode (2 first person, 3 chase, 4 roaming), -1 when unknown.
int NativeDemoBar_ObserverMode();
// GetDemoPlayers as "controller,pawn,alive,team,slot;..." (CustomizeTargetMath::ParseDemoPlayers).
// Empty while no demo controller answers. Refreshed a few times a second.
const std::string& NativeDemoBar_Players();
// The camera the bar's camera button names: 0 first person, 1 chase, 2 free cam, -1 unknown.
int NativeDemoBar_CameraMode();
// Spectate this player controller the way CS2's own player list does, on the next frame. The engine
// ignores a dead player.
void NativeDemoBar_RequestSpectate(int controllerIndex);

// A demo is loaded (playing or paused), riding out the few frames a demo_gototick seek reports none:
// only 30 frames in a row without a demo count as a close. Updated by NativeDemoBar_MainThreadFrame,
// so pumps after it read this frame's answer (Movie/GraphExpHost, Movie/GameplayHudPatch).
bool NativeDemoBar_DemoLoaded();

// Any thread: a client-px point is on the bar. False while the bar is hidden or no demo plays.
bool NativeDemoBar_Contains(int x, int y);

} // namespace Filmmaker
