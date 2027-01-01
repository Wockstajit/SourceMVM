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
		if (!game.Valid()) return;
		const XH& x = c.m.hud.crosshair;
		ImDrawList* dl = HudBackground();
		// Clip strictly to the game picture so Smooth View lag near viewer edges never bleeds into
		// Studio's surrounding panels or frame.
		dl->PushClipRect(game.min, game.max, true);

		if (x.debugBg) dl->AddRectFilled(game.min, game.max, Fade(Ink::Danger, 0.25f));

		// The geometry scales with the game picture, as the game HUD does in Studio's viewer.
		const ImVec2 screen = ImGui::GetIO().DisplaySize;
		float k = 1.0f;
		if (screen.x > 0.0f && screen.y > 0.0f) k = std::min(game.W() / screen.x, game.H() / screen.y);
		k = std::max(0.05f, std::min(1.0f, k));

		// Optional screen-centre reference mark: four symmetric non-overlapping ticks with a quiet
		// dark backing so centre drift stays legible on both dark interiors and bright skies without
		// creating a double-blended centre blob.
		if (x.centre) {
			const float ct = std::max(1.0f, std::round(S(1.0f) * k));
			const float cl = std::max(3.0f, std::round(S(4.0f) * k));
			const float cg = std::max(2.0f, std::round(S(2.0f) * k));
			const float mx0 = std::floor(game.Center().x - ct * 0.5f + 0.5f);
			const float my0 = std::floor(game.Center().y - ct * 0.5f + 0.5f);
			const ImU32 back = Fade(Tone::HudOutline, 0.52f);
			const ImU32 fg = Wash(0x7a);
			const auto tick = [&](float x0, float y0, float w, float h, ImU32 col) {
				dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), col);
			};
			const auto drawCenterTicks = [&](float grow, ImU32 col) {
				tick(mx0 - cg - cl - grow, my0 - grow, cl + grow * 2.0f, ct + grow * 2.0f, col);
				tick(mx0 + ct + cg - grow, my0 - grow, cl + grow * 2.0f, ct + grow * 2.0f, col);
				tick(mx0 - grow, my0 - cg - cl - grow, ct + grow * 2.0f, cl + grow * 2.0f, col);
				tick(mx0 - grow, my0 + ct + cg - grow, ct + grow * 2.0f, cl + grow * 2.0f, col);
			};
			drawCenterTicks(1.0f, back);
			drawCenterTicks(0.0f, fg);
		}

		// sy 1 is the top; screen y grows downward.
		const float px = game.min.x + x.sx * game.W();
		const float py = game.min.y + (1.0f - x.sy) * game.H();
		if (!x.front || !std::isfinite(px) || !std::isfinite(py)) {
			dl->PopClipRect();
			return;
		}

		// Integer-snapped symmetric geometry eliminates sub-pixel shimmer during motion and keeps all
		// four arms identical in thickness.
		const float t = std::max(1.0f, std::round(S(x.thick) * k));
		const float size = x.size > 0.0f ? std::max(1.0f, std::round(S(x.size) * k)) : 0.0f;
		const float rawGap = std::max(0.0f, std::round(S(x.gap) * k));
		const float armGap = std::max(0.0f, std::round(rawGap - t * 0.5f));
		const float extent = armGap + size + t + 2.0f;
		if (px + extent < game.min.x || px - extent > game.max.x || py + extent < game.min.y || py - extent > game.max.y) {
			dl->PopClipRect();
			return;
		}

		const float x0 = std::floor(px - t * 0.5f + 0.5f);
		const float y0 = std::floor(py - t * 0.5f + 0.5f);
		const auto drawCrosshair = [&](float grow, ImU32 col) {
			const auto bar = [&](float bx, float by, float bw, float bh) {
				dl->AddRectFilled(ImVec2(bx - grow, by - grow), ImVec2(bx + bw + grow, by + bh + grow), col);
			};
			if (size > 0.0f) {
				bar(x0 - armGap - size, y0, size, t);
				bar(x0 + t + armGap, y0, size, t);
				bar(x0, y0 - armGap - size, t, size);
				bar(x0, y0 + t + armGap, t, size);
			}
			if (x.dot) bar(x0, y0, t, t);
		};

		// Two-pass draw: restrained 1 px dark contrast outline behind all shapes before colored fill
		// guarantees >= 4.5:1 legibility over bright skies/sand without cutting across zero-gap joins.
		if (x.a > 0) {
			const float alphaFrac = (float)x.a / 255.0f;
			drawCrosshair(1.0f, Fade(Tone::HudOutline, 0.72f * alphaFrac));
			drawCrosshair(0.0f, IM_COL32(x.r, x.g, x.b, x.a));
		}

		dl->PopClipRect();
	}
};

} // namespace

Hud* CrosshairHud() {
	static CrosshairHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
