// "Blackout  F8  Esc  Back", bottom centre for a few seconds after the blackout (F8) hides everything:
// it also hides the button that turned it on, so this is where the way back is told. Then the screen
// is clean. Display only; a render never has it.

#include "HudCommon.h"

#include "../UiText.h"

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

class BlackoutHintHudImpl : public Hud {
public:
	const char* Key() const override { return "blackouthint"; }
	bool Visible(PanelCtx& c) override { return c.m.shell.blackoutHint; }
	bool InBlackout(PanelCtx&) override { return true; }

	void Draw(PanelCtx& c, const Rect& game) override {
		const std::string& bound = c.m.hud.movie.keyHide; // rebindable (hud.hide)
		const char* const keys[] = { bound.empty() ? "F8" : bound.c_str(), T("Esc") };
		const char* name = T("Blackout");
		const char* back = T("Back");
		const float padX = S(12.0f), padY = S(7.0f), capX = S(6.0f), capY = S(2.0f), gap = S(8.0f);
		const ImVec2 n = TextSize(FontRole::Body, name), b = TextSize(FontRole::Body, back);
		float w = padX * 2.0f + n.x + gap * 3.0f + S(4.0f) + b.x + S(4.0f);
		for (const char* k : keys) w += capX * 2.0f + TextSize(FontRole::BodyStrong, k).x;
		w = std::ceil(w);
		const float h = std::ceil(padY * 2.0f + n.y);
		const Rect pill = Rect::XYWH(std::floor(game.Center().x - w * 0.5f), std::floor(game.max.y - S(48.0f) - h), w, h);

		ImDrawList* dl = HudBackground();
		const Surface& s = HudSurface();
		FrostedPanel(dl, pill, s, S(s.controlRadius));
		float x = pill.min.x + padX;
		const float y = pill.min.y + padY;
		Text(dl, FontRole::Body, ImVec2(x, y), Ink::Soft, name);
		x += n.x + gap + S(4.0f);
		for (const char* k : keys) {
			const ImVec2 ks = TextSize(FontRole::BodyStrong, k);
			const Rect cap = Rect::XYWH(x, y - capY, capX * 2.0f + ks.x, ks.y + capY * 2.0f);
			dl->AddRect(cap.min, cap.max, Ink::Muted, S(3.0f), 0, std::max(1.0f, S(1.0f)));
			Text(dl, FontRole::BodyStrong, ImVec2(x + capX, y), Ink::Strong, k);
			x = cap.max.x + gap;
		}
		Text(dl, FontRole::Body, ImVec2(x, y), Ink::Soft, back);
	}
};

} // namespace

Hud* BlackoutHintHud() {
	static BlackoutHintHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
