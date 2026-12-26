#pragma once

// Public entry points for the filmmaker demo-browser feature.
// This is the single integration surface the rest of AfxHookSource2 touches.

#include <string>
#include <cstddef>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

class DemoLibrary;
class FilmmakerMenu;

// Lazily initialized; safe to call repeatedly.
void EnsureInitialized();

// Called once per rendered frame from the Present hook (RENDER thread).
// Pumps thread-safe backend work only (start scans, apply picked folders).
// Must NOT touch Panorama (V8 lives on the main thread).
void RunFrame();

// Called once per frame from FrameStageNotify (MAIN/UI thread). Drives the
// Panorama menu (RunScript / panel IO), which must run on the main thread.
void RunMainThreadFrame();

// Called from FrameStageNotify (MAIN thread) AFTER the engine's own handler has run, i.e. as
// late in the frame as we can still get before the draw.
//
// Why this exists: the client re-applies each weapon's recorded mesh-group mask from the demo
// snapshot during its own FRAME_RENDER_PASS work. RunMainThreadFrame runs BEFORE that, so a
// legacy-vs-CS2 mesh selection written there was overwritten every frame and the renderer always
// drew the recorded group (proved live: "live=1 wanted=2" on every one of six native attempts,
// while the same-frame read-back showed postMask=4). Re-asserting here makes our write the last
// one before the draw. Mesh-group reassert ONLY -- no Panorama, no econ writes.
void RunMainThreadLateFrame();

// Called after the advancedfx Rust callback queue. Publishes ragdoll draw-probe targets after
// applying the hand pose. Engine scene transforms can still be lazily rebuilt afterward, so
// RagdollWeapon must keep the interpolated source pose coherent with the final transform.
void RunMainThreadPostFrame();

// Releases the worker thread on shutdown.
void Shutdown();

// Actions (callable from the console thread or the UI command queue).
void RequestRescan();
void RequestAddFolder();
// Opens a multi-select .dem file dialog. Lists exactly the chosen files, without pulling in
// everything else sitting next to them (which is what RequestAddFolder would do).
void RequestAddDemo();

// Hide the first-person viewmodel + suppress its _fp weapon FX while the free cam is detached.
// Default OFF so flying the free cam into a player still shows the arms/gun (the standard
// "latched inside them" shot). See the block in RunMainThreadFrame.
void SetFpHideWhenDetached(bool on);
bool FpHideWhenDetached();

// Pump heartbeats, for diagnosing "the demo list is empty and nothing happens". outRenderCalls
// counts Filmmaker::RunFrame() (render thread, via Before_Present); outMainCalls counts
// RunMainThreadFrame(). A render count of 0 means the Present/scenesystem hooks did not install.
void PumpStatus(uint64_t& outRenderCalls, uint64_t& outMainCalls, uint64_t& outScansStarted);
void Watch(std::size_t index);
void Watch(std::size_t index, bool chooseMap);
void WatchDemoPath(const std::wstring& path);
// Opens the Source MVM project directory for the selected demo (`source_mvm/demos/cs2/<demo>/`).
void OpenDemoProjectFolder(std::size_t index);

// Renames the demo at `index` on disk. Authored state lives in the source_mvm project
// folder's project.mvm and follows via DemoProjectStore_NoteRenamed. A leftover Valve
// .dem.info beside the file is renamed with it. The name is sanitised and forced to end in .dem; an existing target, or a
// demo the engine currently has open, is refused with a message and changes nothing.
void RenameDemoFile(std::size_t index, const std::string& newNameUtf8);
// Starts the one-time compatibility check for a selected legacy demo without starting
// playback. Watch() later reuses the cached clean/repaired verdict.
void PrepareDemo(std::size_t index);

DemoLibrary& Library();
FilmmakerMenu& Menu();

// Absolute path of the demo most recently launched via OUR Watch(), or empty if a
// demo was started another way (e.g. console playdemo or the native Your Matches tab).
// Returns a copy (thread-safe). Prefer PlayingDemoPath() for the camera-path sidecar.
std::wstring CurrentDemoPath();

// Canonical logical project path of the demo the ENGINE is actually playing, irrespective of
// how it started (our Downloaded tab, native Your Matches, or console playdemo). A repaired
// cache copy with a valid source marker maps back to the original .dem so both copies share
// the same source_mvm project folder. Falls back to CurrentDemoPath() (canonicalized) when the
// engine path can't be recovered. Cheap to call per frame.
std::wstring PlayingDemoPath();

// Reopens the playing demo on its newest finished scrub keyframe copy, at the next quiet pause,
// landing back on the same tick (`mirv_filmmaker keyframes switch`). Never automatic: a copy that
// finishes mid-session is otherwise used from the next open. False when there is nothing to switch to.
bool DemoKeyframes_SwitchNow();

// Plays `original` from `playable` (the repaired or keyframed copy the caller resolved, or an
// alternative-environment copy of one): tears down a demo that is open first, and plays the
// environment copy when the demo's project asks for another map (AltEnvironment/AltEnvironment.h).
void PlayResolvedDemo(const std::wstring& original, const std::wstring& playable);
// Reopens the open demo `original` from `file`, one of its copies, landing on the same tick and
// keeping it playing or paused. waitForQuiet holds the switch until a quiet pause (the keyframes
// switch); without it the switch runs at once, except during a render job or a scrub.
bool SwitchPlayingCopy(const std::wstring& original, const std::wstring& file, bool waitForQuiet);
// A switch is waiting, reloading or landing.
bool SwitchingPlayingCopy();
// The copy switch has landed on its tick and is only settling the pause state: the world is there.
// False while another switch is queued behind it, since that one loads a different world.
bool PlayingCopyLanded();

// --- Movie director (camera modes + in-game help HUD) ---
// Input taps, called from the WndProc / input thread. Return true if the event
// was consumed (the caller should then swallow it). Safe no-ops if unused.
bool MovieInput_OnKey(int vkey, bool down);
bool MovieInput_OnMouseButton(int button, bool down, int x, int y); // 0 = left, 1 = right; client px
void MovieInput_ButtonUp(int button); // raw-input release, 0 = left, 1 = right (MovieMode::OnButtonUp)
void MovieInput_FocusLost();          // the window lost the keyboard (MovieMode::OnFocusLost)
// Left press at client (x, y): true = a game-mode click on our UI, now switching to UI mode; the
// caller passes the press and its release straight to the game window (MovieMode::OnUiClick).
bool MovieInput_OnUiClick(int button, int x, int y);
bool MovieInput_OnMouseWheel(int delta, bool shiftDown, bool ctrlDown, int x = -1, int y = -1);

// HUD panel show/hide (driven by the mirv_filmmaker hud console command).
void MovieHud_Set(bool visible);
void MovieHud_Toggle();
bool MovieHud_Visible();

// Native demo-bar inline speed buttons (mirv_filmmaker speedbar). When off, the
// native timescale dropdown is restored.
void DemoSpeedBar_Set(bool enabled);
void DemoSpeedBar_Toggle();
bool DemoSpeedBar_Enabled();

// True while the BO2-style camera-marker SETTINGS menu is open (Editing mode).
// main.cpp ORs this into GetSuspendMirvInput() so the OS cursor is shown and
// free-cam mouse-look is suspended while the menu is up (exactly like the
// console-open case), making the menu's Panorama buttons clickable. Free cam
// itself stays enabled, so the camera holds its pose and look resumes when the
// menu closes. Cheap; safe to call every frame from the input/render path.
bool MarkerMenu_WantsCursor();

// True while the offline mvm_test FX menu is open in UI-cursor mode. main.cpp's
// CCSGOInput::MouseInputEnabled detour returns false while this holds so a LIVE match
// releases the mouse to the cursor (see the .cpp comment for why suspend alone can't).
bool LiveFxMenu_WantsGameMouseReleased();

// True while the camera PATH is actively driving the final view (dolly playing + free cam
// engaged). main.cpp's view-setup hook uses this to block CS2's demo-view-override
// (TrueView) from re-owning the view each frame the demo advances. CampathDebug() gates the
// verbose [campath]/[setupview] instrumentation (toggle via "camtl debug 0|1").
bool CameraPathOwnsView();
bool CampathDebug();

// --- Camera Editor Mode (the native UI's Camera and Render workspaces) ---
// Toggleable workspace that frames the live game as a preview and surrounds it with the
// camera inspector + timeline. Driven by "mirv_filmmaker editor on|off|toggle".
void CameraEditor_Set(bool enabled);
bool CameraEditor_Enabled();
// "mirv_filmmaker editor ..." (CameraEditorCommand.cpp), forwarded from FilmmakerCommand.cpp.
void CameraEditor_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);
// "mirv_filmmaker camtl ..." (CameraTimelineCommand.cpp): the camera path's console surface.
void CameraTimeline_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);
void CameraEditor_Toggle();
// True while Camera Editor Mode is active (NativeUi_EditorUp).
bool CameraEditor_Active();
// Hand the mouse to the UI (true) or back to game/free-cam mouse look (false). Taking free-look
// also stops graph-editor view driving and any scrub so mouse look is not overwritten.
void CameraEditor_SetCursorMode(bool uiCursor);

// The old scaled-preview preference, "mirv_filmmaker editor scale on|off|toggle" (saved as
// editor.scale). Kept by Movie/GameHudView.h; scaling itself is no longer optional.
void CameraEditor_SetScale(bool enabled);
void CameraEditor_ToggleScale();
bool CameraEditor_ScaleActive();

// Game-HUD visibility while the UI is up ("hidden" | "game" | "full"): GameHudView_Name
// (Movie/GameHudView.h), which Movie/GameplayHudPatch.h applies to CS2's panels.
const char* CameraEditor_HudViewName();

// --- Camera graph: the model (Movie/GraphExpHost.h) ---
// OwnsView() and Drive() are the host's: the camera path's live drive, read by the view-setup hook.
bool GraphEditorExperiment_OwnsView();
// The TIMELINE's CAMERA PATH layer switch: may scrubbing and Space fly the camera path.
bool GraphEditorExperiment_Drive();

// --- mvm_test offline live-match FX testing ---
bool MvmTest_Active();
bool MvmTest_CanUseMenu();

// --- Fisheye lens (standalone barrel-distortion D3D pass, GoPro-style look) ---
bool Fisheye_Enabled();
void Fisheye_SetEnabled(bool on);
void Fisheye_Toggle();
void Fisheye_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

// True when non-preview UI should be hidden: always during full path playback,
// and while the armed preview has its background HUD toggled off with Tab.
bool CameraPath_PreviewHudHidden();

// --- Standalone 3D Scene Editor ---
bool SceneEditor_Enabled();
bool SceneEditor_WantsCursor();
void SceneEditor_SetCursor(bool cursor);
void SceneEditor_ToggleCursor();
bool SceneEditor_BusyEditing();
bool SceneEditor_FlyCam();

} // namespace Filmmaker
