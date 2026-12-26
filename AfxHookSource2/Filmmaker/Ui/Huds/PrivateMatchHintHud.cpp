// "Press Insert for bot takes", at the top right of a private match while the menu is closed. Display
// only. F8 (the director's cards) hides it with them; a render and a take hide it on their own.

#include "HudCommon.h"

#include "../UiText.h"

#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

class PrivateMatchHintHudImpl : public Hud {
public:
	const char* Key() const override { return "privatematch"; }

	bool Visible(PanelCtx& c) override { return c.m.hud.matchHint.shown; }

	void Draw(PanelCtx& c, const Rect& game) override {
		// The key wears a cap, so the text is laid out around it: "Press {0} ..." in every language.
		const char* text = T("Press {0} for bot takes and effects");
		const char* mark = std::strstr(text, "{0}");
		if (!mark) return;
		const std::string before(text, mark), after(mark + 3);
		const std::string& key = c.m.hud.matchHint.key;

		const ImVec2 b = TextSize(FontRole::Body, before.c_str()), a = TextSize(FontRole::Body, after.c_str());
		const ImVec2 k = TextSize(FontRole::BodyStrong, key.c_str());
		const float padX = S(12.0f), padY = S(7.0f), capX = S(6.0f), capY = S(2.0f), margin = S(16.0f);
		const float w = std::ceil(padX * 2.0f + b.x + capX * 2.0f + k.x + a.x), h = std::ceil(padY * 2.0f + k.y);
		const Rect pill = Rect::XYWH(std::floor(game.max.x - margin - w), std::floor(game.min.y + margin), w, h);

		ImDrawList* dl = HudBackground();
		const Surface& s = HudSurface();
		FrostedPanel(dl, pill, s, S(s.controlRadius));
		float x = pill.min.x + padX;
		const float y = pill.min.y + padY;
		Text(dl, FontRole::Body, ImVec2(x, y), Ink::Soft, before.c_str());
		x += b.x;
		const Rect cap = Rect::XYWH(x, y - capY, capX * 2.0f + k.x, k.y + capY * 2.0f);
		dl->AddRect(cap.min, cap.max, Ink::Muted, S(3.0f), 0, std::max(1.0f, S(1.0f)));
		Text(dl, FontRole::BodyStrong, ImVec2(x + capX, y), Ink::Strong, key.c_str());
		x = cap.max.x;
		Text(dl, FontRole::Body, ImVec2(x, y), Ink::Soft, after.c_str());
	}
};

} // namespace

Hud* PrivateMatchHintHud() {
	static PrivateMatchHintHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
