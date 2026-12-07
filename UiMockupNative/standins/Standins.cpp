// Every surface's stand-ins in one place: InitAll fills the model, Simulate offers a console line to
// each surface in turn. A new surface adds one line to each function.

#include "Standins.h"

namespace Filmmaker {
namespace Ui {
namespace Mock {

void InitAll(Model& m) {
	InitShell(m);
	InitDemo(m);
	InitPath(m);
	InitTimeline(m);
	InitFollow(m);
	InitSceneKeys(m);
	InitCustomize(m);
	InitConfigCamera(m);
	InitLook(m);
	InitSceneObjects(m);
	InitEffects(m);
	InitNodes(m);
	InitRagdolls(m);
	InitBots(m);
	InitRender(m);
	InitHud(m);
	InitSceneEditor(m);
}

bool Simulate(Model& m, const std::string& line) {
	return SimulateShell(m, line) || SimulateDemo(m, line) || SimulatePath(m, line) || SimulateTimeline(m, line)
		|| SimulateFollow(m, line) || SimulateSceneKeys(m, line) || SimulateCustomize(m, line)
		|| SimulateConfigCamera(m, line) || SimulateLook(m, line) || SimulateSceneObjects(m, line) || SimulateEffects(m, line) || SimulateNodes(m, line)
		|| SimulateRagdolls(m, line) || SimulateSceneEditor(m, line) || SimulateBots(m, line) || SimulateRender(m, line) || SimulateHud(m, line);
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
