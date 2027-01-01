#pragma once

// CS2's native UI host (Docs/ui/native-ui.md): runs the engine-free UI core inside cs2.exe.
//
//   main thread    NativeUi_MainThreadFrame, once a frame from Filmmaker::RunMainThreadFrame, before
//                  the workspace preview commits: input in, model filled (Host/UiModelFill.h), the
//                  shell drawn with ImGui, the draw data copied for the render thread, the queued
//                  console lines run, the state saved, the game picture framed (WorkspacePreview).
//   render thread  NativeUi_RenderFrame, from Before_Present: the blurred backdrop and the UI drawn
//                  over the back buffer (Host/UiRenderDx11.h).
//   window thread  Host/UiInput.h.
//
// The native shell replaces the Panorama Camera Editor and CONFIG workspaces: the commands and keys
// that opened them (CameraEditor_Set / Toggle, `mirv_filmmaker config on|off|toggle`, `editor render`)
// open the shell on the matching workspace. The UI is drawn while a demo is loaded (the editor) or an
// offline private match runs (mvm_test: the test layout, Config's sections only, opened with Insert;
// it replaces the Panorama live CONFIG panel), never into a render's frames
// (RenderSessionDriver_WantsChromeHidden) and not under the F8 blackout.

#include <cstdint>
#include <string>

struct ID3D11Device;
struct IDXGISwapChain;
namespace advancedfx { class ICommandArgs; }
namespace SOURCESDK { namespace CS2 { class CGameEvent; } }

namespace Filmmaker {

// The workspaces, as Ui::Workspace numbers them.
enum class NativeUiWorkspace : int { Keep = -1, Camera = 0, Config = 1, Render = 2 };

// ---- main thread
void NativeUi_MainThreadFrame();
void NativeUi_Open(NativeUiWorkspace workspace);
void NativeUi_Close();
// Closes when open on that workspace (or on any, with Keep); opens on it otherwise.
void NativeUi_Toggle(NativeUiWorkspace workspace);
// The user's choice: a workspace is up (drawn only while a demo is loaded).
bool NativeUi_IsOpen();
NativeUiWorkspace NativeUi_CurrentWorkspace();
// `mirv_filmmaker ui open [camera|config|render|<section key>] | close | toggle [..] | status`, and
// `ui flag <id> 0|1` / `ui value <id> <n>` (panel state, as the mockup's capture sets it).
void NativeUi_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);
// `mirv_filmmaker config on|off|toggle` and `editor render`: the native shell's Config / Render
// workspace, in a demo or an offline private match (mvm_test, where the UI is Config's sections in
// the test layout). False outside both. arg is the verb ("on", "toggle", ...).
bool NativeUi_HandleConfigVerb(const char* arg);
bool NativeUi_HandleEditorVerb(const char* arg);
// Health: main-thread frames run and render-thread frames drawn.
void NativeUi_PumpCounts(uint64_t& mainFrames, uint64_t& renderFrames, uint64_t& renderCalls);
// Opens the workspace on one of its sections (`mirv_filmmaker editor customize` -> "camera.customize").
void NativeUi_OpenSection(NativeUiWorkspace workspace, const char* sectionId);
// The workspace is up and showing that section (the Customize player preview arms on it).
bool NativeUi_ShowsSection(const char* sectionId);
// The Customize player section is up, in Camera or in Config (the same section shows in both).
bool NativeUi_CustomizeUp();
// For `mirv_filmmaker editor` and friends: "open (camera, studio)", "closed", ...
std::string NativeUi_StateText();

// The last dolly zoom (MarkerCommand.cpp ReportDollyZoom), for the Path section (Host/ModelPath.cpp).
void NativeUi_NoteDollyResult(int count, int firstTick, int lastTick, bool fallback, const char* reason);
// Game events, for the demo's rounds and event markers (Host/ModelDemo.cpp). Called from both
// CGameEventManager hooks in GameEvents.cpp; duplicates are dropped.
void NativeUi_OnGameEvent(SOURCESDK::CS2::CGameEvent* event);

// ---- any thread
// The UI is drawn this frame.
bool NativeUi_Visible();
// What the engine-side code asks about the filmmaker UI (it used to ask the Panorama Camera Editor
// and CONFIG). "Up" is the user's choice while a demo is loaded or an offline private match
// (MvmTest_CanUseMenu) runs, so it holds through a render that keeps the chrome out of its frames
// (NativeUi_Visible is false then) and through the F8 blackout.
//   NativeUi_Up         a workspace is up: the filmmaker UI owns the screen
//   NativeUi_EditorUp   the Camera or Render workspace is up in a demo (what CameraEditor_Active answers)
//   NativeUi_ConfigUp   the Config workspace is up, always so in a private match (what ConfigHud_Enabled answers)
//   NativeUi_LiveUp     the UI is up in a private match
//   NativeUi_LiveWantsMouse  ... and holds the mouse: CS2 must not aim the player with it
//                        (LiveFxMenu_WantsGameMouseReleased). False: the cards stay drawn, the mouse
//                        and every click are the player's. The Scene Editor's own cursor counts while
//                        it is on.
// Mirrored from the main thread once a frame and on every open, close and switch.
bool NativeUi_Up();
bool NativeUi_EditorUp();
bool NativeUi_ConfigUp();
bool NativeUi_LiveUp();
bool NativeUi_LiveWantsMouse();
// G in a private match (MovieMode): the mouse goes between the UI and the player. The UI opens
// holding it; closing hands it back.
void NativeUi_ToggleLiveCursor();
void NativeUi_SetLiveCursor(bool ui);
// `mvm_test start [map]`: open the UI once you are in the private match, past the loading screen and the
// team choice (a demo cancels it). afterLoad: a map load was just asked for, so wait for that one.
void NativeUi_OpenWhenLive(bool afterLoad);
// A text field of the UI has the keyboard: keys are typing, not director hotkeys.
// Lock-free atomic check; always false while CameraGrab owns the keyboard.
bool NativeUi_WantsKeyboard();

// ---- render thread
void NativeUi_RenderFrame(ID3D11Device* device, IDXGISwapChain* swapChain);
// The device is ending (RenderSystemDX11Hooks' target rebuild): release everything made on it.
void NativeUi_EndDevice();

} // namespace Filmmaker
