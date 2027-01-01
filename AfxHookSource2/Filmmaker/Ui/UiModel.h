#pragma once

// Everything the native UI draws, in one place: the read side of the presentation layer.
//
// The host builds it on the main thread once a frame from the feature modules (Host/Model*.cpp); the
// browser mockup builds it from stand-ins (UiMockupNative/mockup-host.cpp). Panels only read it, and
// change things only through Actions (UiActions.h), so a panel cannot tell the game from the mockup.
//
// Each surface keeps its fields in its own header under Model/, so surfaces can grow independently.
//
// Engine-free.

#include "Model/BotsModel.h"
#include "Model/CameraPathModel.h"
#include "Model/ConfigCameraModel.h"
#include "Model/CustomizeModel.h"
#include "Model/DemoModel.h"
#include "Model/EffectsModel.h"
#include "Model/FollowModel.h"
#include "Model/HudModel.h"
#include "Model/LookModel.h"
#include "Model/NodesModel.h"
#include "Model/RagdollsModel.h"
#include "Model/RenderModel.h"
#include "Model/SceneEditorModel.h"
#include "Model/SceneKeysModel.h"
#include "Model/SceneObjectsModel.h"
#include "Model/ShellModel.h"
#include "Model/TimelineModel.h"

namespace Filmmaker {
namespace Ui {

struct Model {
	// Always-filled core (filled on every active/open frame by Host/UiModelFill.cpp):
	//   shell, hud, demo, path, timeline, sceneKeys
	//
	// Lazy-filled section surfaces (filled ONLY while their section is active, or while `live` is
	// active for bots/sceneEditor):
	//   follow, customize, configCamera, look, sceneObjects, effects, nodes, ragdolls, bots, render,
	//   sceneEditor
	// Cross-section UI code must NOT read lazy-filled surfaces belonging to another section; use
	// the always-fresh query helpers below instead.

	ShellModel shell;
	DemoModel demo;
	CameraPathModel path;
	TimelineModel timeline;
	FollowModel follow;
	SceneKeysModel sceneKeys;
	CustomizeModel customize;
	ConfigCameraModel configCamera;
	LookModel look;
	SceneObjectsModel sceneObjects;
	EffectsModel effects;
	NodesModel nodes;
	RagdollsModel ragdolls;
	BotsModel bots;
	RenderModel render;
	HudModel hud;
	SceneEditorModel sceneEditor;

	// Always-fresh workflow query helpers (derived strictly from the 6 always-filled core models).
	bool InDemo() const { return shell.context == ShellModel::Context::Demo && demo.loaded; }
	bool InLive() const { return shell.Live(); }
	bool HasPlayablePath() const { return path.keys.size() >= 2; }
	bool HasCustomRenderRange() const { return timeline.renderRange && timeline.renderOut > timeline.renderIn; }
	bool FollowViewActive() const { return demo.view == DemoModel::View::Follow; }
	const std::string& ActiveMap() const { return !demo.map.empty() ? demo.map : shell.map; }
};

} // namespace Ui
} // namespace Filmmaker
