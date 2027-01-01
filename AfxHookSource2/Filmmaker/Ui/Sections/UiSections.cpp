// The registry of sections, in rail order. Each section lives in its own file in this folder and
// exposes one factory; adding a section is one line here.
//
// Workflow order:
//   Camera  Path -> Follow -> Scene keys -> [bottom] Customize player
//   Config  Camera -> Look -> Scene -> Effects -> Nodes -> Bots -> Ragdolls -> [bottom] Customize player
//   Render  Render

#include "../UiSection.h"

namespace Filmmaker {
namespace Ui {

// Camera
Section* MakePathSection();
Section* MakeFollowSection();
Section* MakeSceneKeysSection();
Section* MakeCustomizeSection();
// Config (workflow order: Camera -> Look/Scene -> Effects/Nodes -> Cast)
Section* MakeConfigCameraSection();
Section* MakeConfigLookSection();
Section* MakeConfigSceneSection();
Section* MakeConfigEffectsSection();
Section* MakeConfigNodesSection();
Section* MakeConfigBotsSection();
Section* MakeConfigRagdollsSection();
Section* MakeConfigCustomizeSection();
// Render
Section* MakeRenderSection();

const std::vector<Section*>& Sections() {
	static const std::vector<Section*> all = {
		MakePathSection(),
		MakeFollowSection(),
		MakeSceneKeysSection(),
		MakeCustomizeSection(),
		MakeConfigCameraSection(),
		MakeConfigLookSection(),
		MakeConfigSceneSection(),
		MakeConfigEffectsSection(),
		MakeConfigNodesSection(),
		MakeConfigBotsSection(),
		MakeConfigRagdollsSection(),
		MakeConfigCustomizeSection(),
		MakeRenderSection(),
	};
	return all;
}

} // namespace Ui
} // namespace Filmmaker
