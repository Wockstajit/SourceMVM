// "Blackout  F8  Esc  Back", bottom centre for a few seconds after the blackout (F8) hides everything:
// it also hides the button that turned it on, so this is where the way back is told. Then the screen
// is clean. Display only; a render never has it.

#include "HudCommon.h"

#include "../UiShell.h"
#include "../UiText.h"

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

constexpr double kFadeInSec = 0.16;
constexpr double kHoldEndSec = 2.55;
constexpr double kFadeOutSec = 0.40;

class BlackoutHintHudImpl : public Hud {
public:
	const char* Key() const override { return "blackouthint"; }

	bool Visible(PanelCtx& c) override {
		if (!c.m.shell.blackoutHint) {
			m_wasShown = false;
			return false;
		}
		return true;
	}

	bool InBlackout(PanelCtx&) override { return true; }

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		const double now = ImGui::GetTime();
		if (!m_wasShown || (now - m_lastDrawAt) > 0.25) {
			m_wasShown = true;
			m_shownAt = now;
		}
		m_lastDrawAt = now;
		float alpha = 1.0f;
		if (!c.ui.reducedMotion) {
			const double elapsed = now - m_shownAt;
			if (elapsed < kFadeInSec) alpha = std::clamp((float)(elapsed / kFadeInSec), 0.0f, 1.0f);
			else if (elapsed > kHoldEndSec) alpha = std::clamp(1.0f - (float)((elapsed - kHoldEndSec) / kFadeOutSec), 0.0f, 1.0f);
		}
		if (alpha <= 0.0f) return;

		const std::string& bound = c.m.hud.movie.keyHide; // rebindable (hud.hide)
		const char* const keys[2] = { bound.empty() ? "F8" : bound.c_str(), T("Esc") };
		const char* name = T("Blackout");
		const char* back = T("Back");

		const float padX = S(14.0f), padY = S(7.0f);
		const float iconS = S(13.0f), iconGap = S(7.0f);
		const float divPad = S(10.0f), keyGap = S(5.0f), backGap = S(8.0f);
		const float capH = std::max(LineH(FontRole::SmallStrong) + S(6.0f), S(20.0f));
		const float contentH = std::max(LineH(FontRole::Body), capH);
		const float nameW = TextSize(FontRole::BodyStrong, name).x;
		const float backW = TextSize(FontRole::Body, back).x;
		const float k0W = HudKeycapWidth(keys[0]);
		const float k1W = HudKeycapWidth(keys[1]);

		const Rect safe = HudSafeRect(game);
		const float wantW = padX * 2.0f + iconS + iconGap + nameW + divPad * 2.0f + 1.0f + k0W + keyGap + k1W + backGap + backW;
		const float w = std::ceil(std::min(wantW, std::max(S(160.0f), safe.W() - S(16.0f))));
		const float h = std::ceil(padY * 2.0f + contentH);
		// Stay cleanly inside the 90% title-safe bottom band (>= 5% / 54 px at 1080p).
		const float bottomInset = std::max(S(54.0f), std::floor(game.H() * 0.05f));
		const float x = std::floor(safe.Center().x - w * 0.5f);
		const float y = std::max(safe.min.y, std::min(safe.max.y - h, std::floor(game.max.y - bottomInset - h)));
		const Rect pill = Rect::XYWH(x, y, w, h);

		ImDrawList* dl = HudBackground();
		GlassPill(dl, pill, alpha);

		const float cy = pill.Center().y;
		dl->PushClipRect(ImVec2(pill.min.x + padX, pill.min.y), ImVec2(pill.max.x - padX, pill.max.y), true);
		float cx = pill.min.x + padX;
		DrawIcon(dl, Icon::EyeOff, ImVec2(cx + iconS * 0.5f, cy), iconS, Fade(Ink::Muted, alpha), kIconStrokeRegular);
		cx += iconS + iconGap;
		TextIn(dl, FontRole::BodyStrong, Rect(cx, pill.min.y, cx + nameW, pill.max.y), Fade(Ink::Strong, alpha), name, 0.0f);
		cx += nameW + divPad;

		const float divH = std::min(contentH - S(4.0f), S(14.0f));
		dl->AddLine(ImVec2(std::floor(cx) + 0.5f, cy - divH * 0.5f),
			ImVec2(std::floor(cx) + 0.5f, cy + divH * 0.5f), Fade(HudSurface().line, alpha), 1.0f);
		cx += 1.0f + divPad;

		HudKeycap(dl, Rect::XYWH(cx, cy - capH * 0.5f, k0W, capH), keys[0], alpha);
		cx += k0W + keyGap;
		HudKeycap(dl, Rect::XYWH(cx, cy - capH * 0.5f, k1W, capH), keys[1], alpha);
		cx += k1W + backGap;
		TextIn(dl, FontRole::Body, Rect(cx, pill.min.y, cx + backW, pill.max.y), Fade(Ink::Soft, alpha), back, 0.0f);
		dl->PopClipRect();
	}

private:
	bool m_wasShown = false;
	double m_shownAt = -100.0;
	double m_lastDrawAt = -100.0;
};

} // namespace

Hud* BlackoutHintHud() {
	static BlackoutHintHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
