#pragma once

// The game side of the read model: one function per surface fills its part of Ui::Model from the
// feature modules, on the main thread, once a frame before the shell draws. Each lives in its own
// Host/Model<Surface>.cpp, next to nothing else, so surfaces are filled independently. The host calls
// FillModel (UiModelFill.cpp), which calls them all.
//
// Not engine-free: these read the features (CameraTimeline, FollowCamera, RenderSettings, ...).

#include "../UiModel.h"

#include <string>

namespace Filmmaker {
namespace Ui {

// Host/UiModelFill.cpp: the surfaces below. `shown` is the section key the editor shows this frame,
// nullptr while it is closed: what is on screen is filled every frame, the rest not at all. `live`: a
// private match, whose bar shows the bots and the scene editor over every section.
void FillModel(Model& m, const char* shown, bool live);

// Environment::AppendStateJson then Props_AppendStateJson (",\"key\":{...}" members), built once per
// FillModel: the Look and Scene objects surfaces both read it. Host/UiModelFill.cpp.
const std::string& SceneStateJson();

void FillShellModel(ShellModel& out);          // Host/ModelShell.cpp
void FillDemoModel(DemoModel& out);            // Host/ModelDemo.cpp
void FillPathModel(CameraPathModel& out);      // Host/ModelPath.cpp
void FillTimelineModel(TimelineModel& out);    // Host/ModelTimeline.cpp
void FillFollowModel(FollowModel& out);        // Host/ModelFollow.cpp
void FillSceneKeysModel(SceneKeysModel& out);  // Host/ModelSceneKeys.cpp
void FillCustomizeModel(CustomizeModel& out);  // Host/ModelCustomize.cpp
void FillConfigCameraModel(ConfigCameraModel& out); // Host/ModelConfigCamera.cpp
void FillLookModel(LookModel& out);            // Host/ModelLook.cpp
void FillSceneObjectsModel(SceneObjectsModel& out); // Host/ModelSceneObjects.cpp
void FillEffectsModel(EffectsModel& out);      // Host/ModelEffects.cpp
void FillNodesModel(NodesModel& out);          // Host/ModelNodes.cpp
void FillRagdollsModel(RagdollsModel& out);    // Host/ModelRagdolls.cpp
void FillBotsModel(BotsModel& out);            // Host/ModelBots.cpp
void FillRenderModel(RenderModel& out);        // Host/ModelRender.cpp
void FillHudModel(HudModel& out);              // Host/ModelHud.cpp
void FillSceneEditorModel(SceneEditorModel& out); // Host/ModelSceneEditor.cpp

} // namespace Ui
} // namespace Filmmaker
