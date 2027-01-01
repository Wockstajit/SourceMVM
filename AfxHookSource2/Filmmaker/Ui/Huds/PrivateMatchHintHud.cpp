// "Press Insert for bot takes", at the top right of a private match while the menu is closed. Display
// only. F8 (the director's cards) hides it with them; a render and a take hide it on their own.

#include "HudCommon.h"

#include "../UiFonts.h"
#include "../UiText.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Filmmaker {
namespace Ui {

namespace {

class PrivateMatchHintHudImpl : public Hud {
public:
	const char* Key() const override { return "privatematch"; }

	bool Visible(PanelCtx& c) override { return c.m.hud.matchHint.shown; }

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		// The key wears a cap, so the text is laid out around it with pointer ranges (zero per-frame
		// heap allocations) and explicit symmetric margins (CJK-safe when no spaces surround "{0}").
		const char* text = T("Press {0} for bot takes and effects");
		const char* mark = std::strstr(text, "{0}");
		if (!mark) return;
		const char* beforeStart = text;
		const char* beforeEnd = mark;
		while (beforeEnd > beforeStart && beforeEnd[-1] == ' ') --beforeEnd;
		const char* afterStart = mark + 3;
		while (*afterStart == ' ') ++afterStart;
		const char* afterEnd = afterStart + std::strlen(afterStart);

		const char* key = c.m.hud.matchHint.key.empty() ? "Insert" : c.m.hud.matchHint.key.c_str();
		const bool hasBefore = beforeEnd > beforeStart;
		const bool hasAfter = afterEnd > afterStart;
		const float beforeW = hasBefore ? TextSize(FontRole::Body, beforeStart, beforeEnd).x : 0.0f;
		const float afterW = hasAfter ? TextSize(FontRole::Body, afterStart, afterEnd).x : 0.0f;
		const float capW = HudKeycapWidth(key);
		const float capH = std::max(LineH(FontRole::SmallStrong) + S(6.0f), S(20.0f));
		const float bodyH = LineH(FontRole::Body);
		const float contentH = std::max(bodyH, capH);

		const float padX = S(14.0f), padY = S(7.0f);
		const float iconS = S(13.0f), iconGap = S(7.0f);
		const float keyGap = S(6.0f);
		const float wantW = padX * 2.0f + iconS + iconGap
			+ (hasBefore ? beforeW + keyGap : 0.0f)
			+ capW
			+ (hasAfter ? keyGap + afterW : 0.0f);

		const Rect safe = HudSafeRect(game);
		const float w = std::ceil(std::min(wantW, std::max(S(160.0f), safe.W() - S(16.0f))));
		const float h = std::ceil(padY * 2.0f + contentH);
		const Rect want = Rect::XYWH(std::floor(safe.max.x - w), safe.min.y, w, h);
		const Rect pill = ClearDown(want, game, PanelRects(game));

		ImDrawList* dl = HudBackground();
		GlassPill(dl, pill);

		const float cy = pill.Center().y;
		const float textY = cy - bodyH * 0.5f + FontOpticalOffsetY(FontRole::Body);
		dl->PushClipRect(ImVec2(pill.min.x + padX, pill.min.y), ImVec2(pill.max.x - padX, pill.max.y), true);
		float cx = pill.min.x + padX;
		DrawIcon(dl, Icon::Info, ImVec2(cx + iconS * 0.5f, cy), iconS, Ink::Muted, kIconStrokeRegular);
		cx += iconS + iconGap;
		if (hasBefore) {
			Text(dl, FontRole::Body, ImVec2(cx, textY), Ink::Soft, beforeStart, beforeEnd);
			cx += beforeW + keyGap;
		}
		HudKeycap(dl, Rect::XYWH(cx, cy - capH * 0.5f, capW, capH), key);
		cx += capW;
		if (hasAfter) {
			cx += keyGap;
			Text(dl, FontRole::Body, ImVec2(cx, textY), Ink::Soft, afterStart, afterEnd);
		}
		dl->PopClipRect();
	}
};

} // namespace

Hud* PrivateMatchHintHud() {
	static PrivateMatchHintHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
