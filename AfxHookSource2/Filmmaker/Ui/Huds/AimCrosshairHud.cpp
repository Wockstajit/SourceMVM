// The true-aim crosshair: the port of Panorama/AimCrosshairHudJs.h + AimCrosshairHud.cpp. Display only.
//
// Four arms and an optional dot around where the spectated player actually aims (the backend projects
// the recorded aim into the rendered camera: HudModel::Crosshair::sx, sy), in the user's colour and
// size. It is part of the game HUD: it stands in for CS2's own centre crosshair (which the backend
// turns off while it shows), hides when the game HUD is hidden, and scales into the game picture with
// it. So it belongs in renders whose HUD keeps the game HUD, as CS2's crosshair does.

#include "HudCommon.h"

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

using XH = HudModel::Crosshair;

class CrosshairHudImpl : public Hud {
public:
	const char* Key() const override { return "crosshair"; }

	bool Visible(PanelCtx& c) override {
		const XH& x = c.m.hud.crosshair;
		return x.active && x.valid && !x.gameHudHidden;
	}

	// The game HUD is in a render whose HUD mode keeps it (game, full); then CS2's own crosshair is in
	// the frames too, and this one stands in for it.
	bool InRenders(PanelCtx& c) override { return !c.m.hud.crosshair.gameHudHidden; }

	void Draw(PanelCtx& c, const Rect& game) override {
		const XH& x = c.m.hud.crosshair;
		ImDrawList* dl = HudBackground();
		if (x.debugBg) dl->AddRectFilled(game.min, game.max, Fade(Ink::Danger, 0.25f));

		// The geometry scales with the game picture, as the game HUD does in Studio's viewer.
		const ImVec2 screen = ImGui::GetIO().DisplaySize;
		float k = 1.0f;
		if (screen.x > 0.0f && screen.y > 0.0f) k = std::min(game.W() / screen.x, game.H() / screen.y);
		k = std::max(0.05f, std::min(1.0f, k));

		if (x.centre) {
			const ImVec2 m = game.Center();
			const ImU32 cc = Wash(0x59);
			dl->AddRectFilled(ImVec2(m.x - S(5.0f) * k, m.y), ImVec2(m.x + S(6.0f) * k, m.y + std::max(1.0f, S(1.0f) * k)), cc);
			dl->AddRectFilled(ImVec2(m.x, m.y - S(5.0f) * k), ImVec2(m.x + std::max(1.0f, S(1.0f) * k), m.y + S(6.0f) * k), cc);
		}

		// sy 1 is the top; screen y grows downward.
		const float px = game.min.x + x.sx * game.W();
		const float py = game.min.y + (1.0f - x.sy) * game.H();
		if (!std::isfinite(px) || !std::isfinite(py)) return;
		// Behind the camera, or so far off-axis the projection means nothing: no reticle rather than one
		// smeared along the edge.
		if (!x.front || px < game.min.x - game.W() || px > game.max.x + game.W() || py < game.min.y - game.H()
			|| py > game.max.y + game.H())
			return;

		const ImU32 col = IM_COL32(x.r, x.g, x.b, x.a);
		const float size = S(x.size) * k, gap = S(x.gap) * k, t = std::max(1.0f, S(x.thick) * k), half = t * 0.5f;
		const auto bar = [&](float x0, float y0, float w, float h) { dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), col); };
		if (size > 0.0f) {
			bar(px - gap - size, py - half, size, t);
			bar(px + gap, py - half, size, t);
			bar(px - half, py - gap - size, t, size);
			bar(px - half, py + gap, t, size);
		}
		if (x.dot) bar(px - half, py - half, t, t);
	}
};

} // namespace

Hud* CrosshairHud() {
	static CrosshairHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
