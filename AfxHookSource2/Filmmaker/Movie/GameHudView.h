#pragma once

// How much of CS2's gameplay HUD shows while the filmmaker UI is up: the "Game UI" view.
//
//   HideAll  a clean frame: the whole gameplay HUD is hidden;
//   InGame   the watched player's own HUD: the spectator observer panel (avatar / name bar) is
//            stripped, the round radar and their crosshair stay (Movie/GameplayHudLook.h);
//   ShowAll  the full spectator HUD (default).
//
// Movie/GameplayHudPatch.h applies it to CS2's panels; the native UI shows and sets it
// (Ui/Host/ModelShell.cpp, `mirv_filmmaker editor hud ...`). The user's pick is persisted in the
// settings store as editor.hudView ("hidden" | "game" | "full"). A render job sets its HUD mode as an
// OVERRIDE instead of overwriting the pick, so a job that never finishes cleanly (a crash, a quit
// mid-render) cannot leave the pick stuck on the job's "hide everything".
//
// Also kept here, because they are the same kind of persisted editor display switch:
//   * the viewport / HUD debug overlay (editor.debugOverlay, `mirv_filmmaker editor debug`), drawn
//     by the native HUD (Ui/Host/ModelHud.cpp);
//   * the old "scaled preview" toggle (editor.scale, `mirv_filmmaker editor scale`). Scaling is not
//     optional any more (Render/WorkspacePreview.h); the flag is kept so the setting and the verb
//     still answer.
//
// Main thread for the setters; the getters are plain reads.

namespace Filmmaker {

enum class GameHudView { HideAll = 0, InGame = 1, ShowAll = 2 };

// What is applied: a running render job's override while it lasts, otherwise the user's pick.
GameHudView GameHudView_Get();
// The user's pick: the only value that is persisted.
GameHudView GameHudView_User();
void GameHudView_Set(GameHudView view);
void GameHudView_Cycle();
void GameHudView_SetOverride(GameHudView view);
void GameHudView_ClearOverride();

// The applied view as a name: "hidden" | "game" | "full".
const char* GameHudView_Name();
// The settings store's spelling, and back ("hidden" | "game" | anything else = full).
const char* GameHudView_SettingName(GameHudView view);
GameHudView GameHudView_FromSettingName(const char* name);

bool GameHudView_DebugOverlay();
void GameHudView_SetDebugOverlay(bool on);
void GameHudView_ToggleDebugOverlay();

bool GameHudView_ScaledPreview();
void GameHudView_SetScaledPreview(bool on);
void GameHudView_ToggleScaledPreview();

} // namespace Filmmaker
