#pragma once

// CAMERA TRACKS: several cameras per demo (Cam A, Cam B, ...) and the cuts between them.
//
// Each track is a whole camera path: its keys and its path settings (speed mode, timing, curve). One
// track at a time is the one being EDITED: it lives in CameraPath, so every editor, the graph, the
// in-world drawer and the console work on it exactly as they always did. The others are kept here as
// their saved campath JSON plus a parsed copy that flies on its own spline (CamPathEval::UsePrivatePath).
//
// The cuts (CameraCutsMath.h) say which camera is live from which tick on. While "Follow cuts" is on and
// the cuts are playable (every camera they show has two keys or more), Live path playback, AUTO and a
// Camera Path render show the cut edit: at each tick the pose of the camera live there. Scrubbing and
// editing still show the camera being edited. Freeze timing plays the edited camera alone (it runs on
// wall time, and cuts are demo ticks).
//
// Saved per demo: CameraPath keeps the edited track in the project's "campath" section, as before; the
// "camtracks" section holds the names, which one is edited, the other tracks' paths, the cuts and the
// Follow switch. A demo without that section has one track, Cam A.
//
// Main thread only.

#include "CamPathEval.h"
#include "CameraCutsMath.h"

#include <string>
#include <vector>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

int CameraTracks_Count();
int CameraTracks_Active();
const std::vector<CameraCut>& CameraTracks_Cuts();

// The program: cuts exist, Follow cuts is on and every camera the cuts show has 2+ keys.
bool CameraTracks_ProgramActive();
// The program's tick span (CameraCutsRange). False when it is not active.
bool CameraTracks_ProgramRange(int& first, int& last);
// The pose of the camera live at `tick`. `trackOut` (optional) gets that camera. False when the program
// is not active or the tick is before the first cut.
bool CameraTracks_ProgramPose(double tick, CamPathEval::Pose& out, int* trackOut = nullptr);
// The camera the program shows at `tick`, or -1.
int CameraTracks_TrackAt(double tick);
// Makes the camera live at `tick` the one being edited (playback finishing, J landing on the program's
// first key). No-op when the program is not active or it already is.
void CameraTracks_EditTrackAt(double tick);

// CameraPath::RunFrame calls this after it loaded the edited track of a newly opened demo, and
// CameraTracks_Reset when a practice session drops the project from memory.
void CameraTracks_OnDemoLoaded(const std::wstring& demoPath);
void CameraTracks_Reset();
// Every key tick of the cameras that are not being edited (CameraPath_SavedMarkerTicks adds them).
std::vector<int> CameraTracks_SavedOtherTicks(const std::wstring& demoPath);

// {"active":i,"follow":b,"program":b,"list":[{"name":..,"keys":n,"first":t,"last":t}],"cuts":[{"tick":t,"track":i}]}
std::string CameraTracks_StateJson();

// mirv_filmmaker camtracks ...
void CameraTracks_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

} // namespace Filmmaker
