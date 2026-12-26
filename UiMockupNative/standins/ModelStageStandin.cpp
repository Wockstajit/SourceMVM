// The player model in the browser: the model is the game's own, which only CS2 can draw, so a plain
// standing person marks where it goes and how big it is. The clip's time runs, so the loop line moves.

#include "Standins.h"

#include "../../AfxHookSource2/Filmmaker/Ui/UiFigure.h"
#include "../../AfxHookSource2/Filmmaker/Ui/UiModelStage.h"

#include <cmath>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

StageReply Person(const StageRequest& q, float inset) {
	FigureLook look;
	look.yaw = q.turn;
	const Figure::Camera cam = FigureCamera(q.rect.Inset(0.0f, inset), look, 84.0f);
	DrawFigure(q.dl, q.rect.Inset(1.0f), Figure::Standing(), cam, look);
	StageReply r;
	r.drawn = true;
	r.seconds = std::fmod(ImGui::GetTime(), 2.0);
	return r;
}

StageReply Stage(const StageRequest& q) { return Person(q, 12.0f); }
StageReply Row(const StageRequest& q) { return Person(q, 2.0f); }

} // namespace

void InstallModelStage() {
	StageHost host;
	host.stage = &Stage;
	host.thumb = &Row;
	SetStageHost(host);
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
