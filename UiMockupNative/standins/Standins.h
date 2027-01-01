#pragma once

// The mockup side of the read model. Each surface has a stand-in file here that fills its part of
// Ui::Model with the boards' data (de_mirage, round 8, the four camera keys, ...) and a simulator that
// applies the console lines its controls queue, so a control in the browser changes what it shows the
// same way the game would.
//
// mockup-host.cpp calls InitAll once, Tick every frame, and Simulate for every queued line
// (Standins.cpp), which offers the line to each surface's Simulate* in turn until one takes it. A
// line nobody takes is logged as unhandled. A new surface adds its two functions here and in
// Standins.cpp, and nowhere else.

#include "../../AfxHookSource2/Filmmaker/Ui/UiModel.h"

#include "../../AfxHookSource2/Filmmaker/Movie/EditOrderMath.h"

#include <cstdint>
#include <string>

namespace Filmmaker {
namespace Ui {
namespace Mock {

void InitAll(Model& m);                                       // Standins.cpp
bool Simulate(Model& m, const std::string& line);             // Standins.cpp: true when a surface took it
void InstallModelStage();                                     // ModelStageStandin.cpp: who stands on the animation cards

void InitShell(Model& m);       bool SimulateShell(Model& m, const std::string& line);       // ShellStandin.cpp
void InitDemo(Model& m);        bool SimulateDemo(Model& m, const std::string& line);        // DemoStandin.cpp
void InitPath(Model& m);        bool SimulatePath(Model& m, const std::string& line);        // PathStandin.cpp
void InitTimeline(Model& m);    bool SimulateTimeline(Model& m, const std::string& line);    // TimelineStandin.cpp
void InitFollow(Model& m);      bool SimulateFollow(Model& m, const std::string& line);      // FollowStandin.cpp
void InitSceneKeys(Model& m);   bool SimulateSceneKeys(Model& m, const std::string& line);   // SceneKeysStandin.cpp
void InitCustomize(Model& m);   bool SimulateCustomize(Model& m, const std::string& line);   // CustomizeStandin.cpp
// Gives every catalog item called `name` its econ picture (the page reads thumbs/index.json).
void SetCustomizeImage(Model& m, const std::string& name, const std::string& img);
void InitConfigCamera(Model& m);bool SimulateConfigCamera(Model& m, const std::string& line);// ConfigCameraStandin.cpp
void InitLook(Model& m);        bool SimulateLook(Model& m, const std::string& line);        // LookStandin.cpp
void InitSceneObjects(Model& m);bool SimulateSceneObjects(Model& m, const std::string& line);// SceneObjectsStandin.cpp
void InitEffects(Model& m);     bool SimulateEffects(Model& m, const std::string& line);     // EffectsStandin.cpp
void InitNodes(Model& m);       bool SimulateNodes(Model& m, const std::string& line);       // NodesStandin.cpp
void InitRagdolls(Model& m);    bool SimulateRagdolls(Model& m, const std::string& line);    // RagdollsStandin.cpp
void InitBots(Model& m);        bool SimulateBots(Model& m, const std::string& line);        // BotsStandin.cpp
void InitRender(Model& m);      bool SimulateRender(Model& m, const std::string& line);      // RenderStandin.cpp
void InitHud(Model& m);         bool SimulateHud(Model& m, const std::string& line);         // HudStandin.cpp
void InitSceneEditor(Model& m); bool SimulateSceneEditor(Model& m, const std::string& line); // SceneEditorStandin.cpp

// When the camera path's next undo and redo steps were made, 0 none (Movie/EditOrderMath.h).
void PathStamps(uint64_t& undo, uint64_t& redo); // PathStandin.cpp

// Advances time-based stand-in state (demo playback, a playing path) by dt seconds.
void Tick(Model& m, float dt);  // DemoStandin.cpp
// Rebuilds the timeline's tracks from the path and demo models, so a line another stand-in took
// (movekey, delkey, undo) shows on the timeline the same frame. Tick calls it last.
void SyncTimeline(Model& m);    // TimelineStandin.cpp
// The scene keys' values at the playhead, and their curves for the graph. Tick calls it after that.
void SyncSceneKeys(Model& m);   // SceneKeysStandin.cpp

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
