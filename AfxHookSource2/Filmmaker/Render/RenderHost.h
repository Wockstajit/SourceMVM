#pragma once

// What the render workspace's shared code asks the game it runs in: the settings, the console
// surface and the state (RenderCommand.cpp), the format table (RenderOutput.cpp) and the earlier
// takes (RenderTakeHistory.cpp). CS2 answers in RenderHostSource2.cpp, CS:S in
// AfxHookSource/Filmmaker/SourceRenderHost.cpp. The job itself is each game's own: both implement
// RenderSessionDriver.h.

#include "RenderRange.h"
#include "RenderTypes.h"

#include <cstddef>
#include <sstream>
#include <string>

namespace advancedfx {
class ICommandArgs;
}

namespace Filmmaker {

// ---- the demo -----------------------------------------------------------------------------------

// The playing demo's first tick and its last. False without a demo, or when its length is unknown.
bool RenderHost_DemoBounds(int& startTick, int& endTick);
// The demo tick the world is on.
int RenderHost_CurrentTick();
// Demo ticks a second.
double RenderHost_TickRate();
// The playing demo's file (empty without one), for this demo's earlier takes.
std::wstring RenderHost_PlayingDemoPath();

// ---- cameras ------------------------------------------------------------------------------------

// The camera path's keys: how many, the tick of one, and the selected one (-1 for none).
int RenderHost_PathKeyCount();
int RenderHost_PathKeyTick(int index);
int RenderHost_PathSelected();
// The span a Camera Path render flies: the edited camera's keys, or in CS2 the cut edit's span while
// camera tracks are cut together. False when nothing plays.
bool RenderHost_PathPlayRange(int& firstTick, int& lastTick);
// Fills the CURRENT ROUND range (out arrives holding the stored one). False without a round.
bool RenderHost_CurrentRound(RenderRange& out);
// The follow camera has a camera placed; a player is spectated.
bool RenderHost_FollowReady();
bool RenderHost_Spectating();
// Makes the live view what a camera source renders, so the workspace's preview is the take.
void RenderHost_ApplyCameraSource(RenderCameraSource source, const char* cmd);

// ---- the workspace ------------------------------------------------------------------------------

// The Camera Editor is open (the workspace lives inside it).
bool RenderHost_EditorActive();
// The workspace opened: the mouse goes to the UI.
void RenderHost_WorkspaceOpened();
// Shows the previewed pass live while the workspace is open, or clears it (open false).
void RenderHost_ApplyLivePreview(const RenderPasses& passes, bool open);
// Why an output format cannot be made in this game, or nullptr when it can.
const char* RenderHost_FormatUnavailable(RenderOutputFormat format);
// Why a selected pass cannot be produced by this game, or nullptr.
const char* RenderHost_PassUnavailable(const PassConfig& pass);
// Physical scene draws, including any final Beauty redraw, for these logical output streams.
int RenderHost_PhysicalRendersPerFrame(const std::vector<PassConfig>& passes);
// The picture a take gets: the size of the frame the game draws, the monitor's size, and ReShade
// (0 not running, 1 running without the SOURCE:MVM add-on, 2 in the render). Zeros where the game
// does not report them.
void RenderHost_PictureState(unsigned& sceneW, unsigned& sceneH, int& monitorW, int& monitorH, int& reshade);
// This game's own blocks of the workspace state JSON (CS2: the render queue, the kill feed and the
// selected player), each written as ,"name":{...}.
void RenderHost_AppendStateJson(std::ostringstream& o);
// A render queue is running between its shots, so a manual start must wait.
bool RenderHost_QueueRunning();

// ---- the console --------------------------------------------------------------------------------

// Subcommands only this game has (CS2's render queue, selected player and diagnostics). True when
// sub was one of them.
bool RenderHost_RunCommand(const char* sub, int argc, advancedfx::ICommandArgs* args, const char* cmd);
// Their help lines.
void RenderHost_PrintHelp(const char* cmd);
// `render pass keytolerance` and `depthdebug`: false when the game has no such setting.
bool RenderHost_PassKeyTolerance(float& tolerance);
bool RenderHost_SetPassKeyTolerance(float tolerance);
bool RenderHost_SetPassDepthDebug(bool on);
// What the job's state guard puts back afterwards, and what it does not.
void RenderHost_RestoreCoverage(std::size_t& covered, std::size_t& uncovered);
std::string RenderHost_RestoreCoverageReport();

} // namespace Filmmaker
