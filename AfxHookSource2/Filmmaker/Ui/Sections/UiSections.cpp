// The registry of sections, in rail order. Each section lives in its own file in this folder and
// exposes one factory; adding a section is one line here.

#include "../UiSection.h"

namespace Filmmaker {
namespace Ui {

// Camera
Section* MakePathSection();
Section* MakeFollowSection();
Section* MakeSceneKeysSection();
Section* MakeCustomizeSection();
// Config
Section* MakeConfigCameraSection();
Section* MakeConfigLookSection();
Section* MakeConfigEffectsSection();
Section* MakeConfigNodesSection();
Section* MakeConfigRagdollsSection();
Section* MakeConfigBotsSection();
Section* MakeConfigSceneSection();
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
		MakeConfigEffectsSection(),
		MakeConfigNodesSection(),
		MakeConfigRagdollsSection(),
		MakeConfigBotsSection(),
		MakeConfigSceneSection(),
		MakeConfigCustomizeSection(),
		MakeRenderSection(),
	};
	return all;
}

} // namespace Ui
} // namespace Filmmaker
