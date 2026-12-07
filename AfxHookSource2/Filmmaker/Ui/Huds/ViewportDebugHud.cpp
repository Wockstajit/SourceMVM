// The viewport debug readout: the port of Panorama/CameraEditorDebugJs.h. Display only.
//
// `mirv_filmmaker editor debug` shows it. It compares the game picture the shell lays out (the `game`
// rect: Studio's viewer, or the whole screen) with what the host asked the render layer for last frame
// and the rect the scale blit actually drew, so a framed viewer can be proven to match the game
// viewport 1:1. The old readout also listed each CS2 HUD panel's rect from the Panorama tree; the
// native UI has no view of that tree, so that half is not here.
//
// The lines are a developer's readout of numbers and are kept in English, as before.

#include "HudCommon.h"

#include "../UiText.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

class ViewportDebugHudImpl : public Hud {
public:
	const char* Key() const override { return "viewportdebug"; }

	bool Visible(PanelCtx& c) override { return c.m.hud.viewport.on; }

	void Draw(PanelCtx& c, const Rect& game) override {
		const HudModel::Viewport& v = c.m.hud.viewport;
		const ImVec2 scr = ImGui::GetIO().DisplaySize;
		std::vector<std::string> lines;
		const auto add = [&](const char* s) { lines.emplace_back(s); };
		add(Fmt("window        %.0f x %.0f", scr.x, scr.y));
		add(Fmt("ui scale      %.4f", Scale()));
		add(Fmt("aspect        %.4f", scr.y > 0.0f ? scr.x / scr.y : 0.0f));
		add("-- game picture (shell) --");
		add(Fmt("px            x=%.0f y=%.0f w=%.0f h=%.0f", game.min.x, game.min.y, game.W(), game.H()));
		if (scr.x > 0.0f && scr.y > 0.0f)
			add(Fmt("frac          x0=%.4f y0=%.4f x1=%.4f y1=%.4f", game.min.x / scr.x, game.min.y / scr.y, game.max.x / scr.x,
				game.max.y / scr.y));
		add("-- request (host, last frame) --");
		if (v.requested) {
			add(Fmt("frac          x0=%.4f y0=%.4f x1=%.4f y1=%.4f", v.rx0, v.ry0, v.rx1, v.ry1));
			add(Fmt("expected px   x=%.0f y=%.0f w=%.0f h=%.0f", v.rx0 * v.bbW, v.ry0 * v.bbH, (v.rx1 - v.rx0) * v.bbW,
				(v.ry1 - v.ry0) * v.bbH));
		} else {
			add("none: the game draws full screen");
		}
		add("-- world blit (render layer) --");
		add(Fmt("blitRan=%s  rectValid=%s", v.blitRan ? "YES" : "no", v.requested ? "yes" : "no"));
		add(Fmt("render target %d x %d", v.bbW, v.bbH));
		add(Fmt("actual px     x=%.0f y=%.0f w=%.0f h=%.0f", v.vx, v.vy, v.vw, v.vh));
		if (v.blitRan) {
			// The shell's rect is in client px; the render target is the client area, so they compare 1:1.
			const float tol = 2.0f;
			const bool match = std::fabs(game.min.x - v.vx) <= tol && std::fabs(game.min.y - v.vy) <= tol
				&& std::fabs(game.W() - v.vw) <= tol && std::fabs(game.H() - v.vh) <= tol;
			add(match ? "blit rect match YES" : "blit rect match NO  <-- game picture vs blit differ");
		}

		const float pad = S(10.0f);
		const char* caption = T("VIEWPORT DEBUG");
		float w = CaptionWidth(caption);
		for (const std::string& l : lines) w = std::max(w, TextSize(FontRole::NumSmall, l.c_str()).x);
		const float lh = LineH(FontRole::NumSmall) * 1.3f;
		const float h = pad + LineH(FontRole::Caption) + S(8.0f) + lh * (float)lines.size() + pad;
		// Top left of the game picture, below any panel there (Viewfinder's status card).
		const Rect card = ClearDown(Rect::XYWH(game.min.x + S(8.0f), game.min.y + S(40.0f), w + pad * 2.0f, h), game, PanelRects(game));
		ImDrawList* dl = HudBackground();
		GlassCard(dl, card);
		Caption(dl, ImVec2(card.min.x + pad, card.min.y + pad), Ink::Ok, caption);
		float y = card.min.y + pad + LineH(FontRole::Caption) + S(8.0f);
		for (const std::string& l : lines) {
			Text(dl, FontRole::NumSmall, ImVec2(card.min.x + pad, y), Ink::Ok, l.c_str());
			y += lh;
		}
	}
};

} // namespace

Hud* ViewportDebugHud() {
	static ViewportDebugHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
