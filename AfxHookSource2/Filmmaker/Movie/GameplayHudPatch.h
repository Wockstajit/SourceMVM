#pragma once

// GAMEPLAY HUD PATCH: what the filmmaker changes on CS2's own HUD during a demo. No UI of its own.
//
// A minimal registered Panorama script ($.MvmHudPatch, Movie/GameplayHudPatchJs.h), the same pattern
// as Movie/NativeDemoBar.h. Once a frame it:
//   - hides CS2's demo bar while the native UI is up (its timeline replaces the bar), and while a
//     clean frame is wanted (a path preview with the HUD masked, a render's capture);
//   - applies the Game UI view (Movie/GameHudView.h: hidden / in game / full; hidden while the Bone
//     Picker is open) and scales the gameplay HUD into the native UI's preview (Render/
//     WorkspacePreview.h), except while recording;
//   - the F8 blackout (Movie/HudBlackout.h): CS2's bar and the whole gameplay HUD go;
//   - the kill feed's names and watched-only filter (Movie/KillFeed.h), and keeps the radar or the
//     death notices up in the hidden view while CS2's own force-draw switches say so;
//   - declutters CS2's bar (End Playback, the gear, the highlight reel, the overview map), points its
//     -15s / +15s buttons at the 5 s `mirv_filmmaker skip` and centres the speed dial.
// It changes CS2's panels only when the state says so, and hands every change back when the demo
// closes or the HUD is recreated.
//
// Main thread: GameplayHudPatch_MainThreadFrame once a frame (Filmmaker::RunMainThreadFrame), after
// NativeDemoBar (whose debounced demo flag it reads) and HudBlackout.

namespace Filmmaker {

void GameplayHudPatch_MainThreadFrame();

} // namespace Filmmaker
