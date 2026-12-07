// The speed / FOV toast: the port of the pill in Panorama/MovieHudJs.h (showToast). Display only.
//
// While the UI is up the director card is hidden, so a wheel step on the free cam's speed or the field
// of view would change something unseen. This quiet pill says which value moved and where it is now:
// centred across the game picture, 17% down it. It fades in fast, holds while the steps keep coming,
// then fades out slowly. A fresh start shows nothing old.

#include "HudCommon.h"

#include "../UiShell.h"
#include "../UiText.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Filmmaker {
namespace Ui {

namespace {

constexpr double kIn = 0.2, kHold = 1.1, kOut = 0.55;

// "1.25x" with trailing zeros dropped, as the old pill wrote it.
const char* TrimmedSpeed(float v) {
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%.3f", v);
	char* dot = std::strchr(buf, '.');
	if (dot) {
		char* e = buf + std::strlen(buf) - 1;
		while (e > dot && *e == '0') *e-- = '\0';
		if (e == dot) *e = '\0';
	}
	return Fmt("%sx", buf);
}

class CamToastHudImpl : public Hud {
public:
	const char* Key() const override { return "camtoast"; }

	bool Visible(PanelCtx& c) override {
		const HudModel::Toast& t = c.m.hud.toast;
		const double now = ImGui::GetTime();
		if (m_seen < 0) m_seen = t.seq; // a fresh start shows nothing old
		if (t.seq != m_seen) {
			m_seen = t.seq;
			if (c.ui.open && c.m.shell.demoPlaying && (t.kind == 1 || t.kind == 2)) {
				m_kind = t.kind;
				m_dir = t.dir;
				m_speed = t.speed;
				if (now - m_shownAt > kHold) m_inAt = now; // fading in again only from a resting pill
				m_shownAt = now;
			}
		}
		return c.ui.open && m_kind != 0 && now - m_shownAt < kHold + kOut;
	}

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		const double now = ImGui::GetTime();
		const double since = now - m_shownAt;
		float alpha = 1.0f;
		const bool reduced = c.ui.reducedMotion;
		if (!reduced && now - m_inAt < kIn) alpha = (float)((now - m_inAt) / kIn);
		if (since > kHold) alpha = reduced ? 0.0f : (float)std::max(0.0, 1.0 - (since - kHold) / kOut);
		if (alpha <= 0.0f) return;
		const float lift = reduced ? 0.0f : S(6.0f) * (1.0f - alpha);

		const bool speed = m_kind == 1;
		const char* caption = speed ? T("CAMERA SPEED") : T("FIELD OF VIEW");
		const char* value = speed ? TrimmedSpeed(m_speed) : Fmt("%d\xC2\xB0", (int)std::lround(c.m.shell.camFov));
		// Speed up is faster; the FOV wheel-up zooms in (a lower FOV), so its arrow follows the number.
		const bool up = speed ? m_dir > 0 : m_dir < 0;

		const float padX = S(16.0f), padY = S(8.0f), gap = S(12.0f), arrow = S(12.0f);
		const float capW = CaptionWidth(caption, 2.0f);
		const ImVec2 vs = TextSize(FontRole::Title, value);
		const float w = padX * 2.0f + capW + gap + vs.x + S(8.0f) + arrow;
		const float h = padY * 2.0f + vs.y;
		const float x = std::floor(game.Center().x - w * 0.5f);
		const float y = std::floor(game.min.y + game.H() * 0.17f - lift);
		std::vector<Rect> panels = PanelRects(game);
		Rect takes;
		if (TakesLineRect(takes)) panels.push_back(takes); // drawn first, near the same height
		const Rect pill = ClearDown(Rect::XYWH(x, y, w, h), game, panels);

		ImDrawList* dl = HudBackground();
		const Surface& s = HudSurface();
		dl->AddRectFilled(pill.min, pill.max, Fade(s.panel, alpha), S(6.0f));
		dl->AddRect(pill.min, pill.max, Fade(s.panelLine, alpha), S(6.0f), 0, 1.0f);
		float cx = pill.min.x + padX;
		Caption(dl, ImVec2(cx, pill.Center().y - LineH(FontRole::Caption) * 0.5f), Fade(Ink::Muted, alpha), caption, 2.0f);
		cx += capW + gap;
		Text(dl, FontRole::Title, ImVec2(cx, pill.min.y + padY), Fade(Ink::Strong, alpha), value);
		cx += vs.x + S(8.0f);
		DrawIcon(dl, up ? Icon::ChevronUp : Icon::ChevronDown, ImVec2(cx + arrow * 0.5f, pill.Center().y), arrow,
			Fade(Acc().base, alpha));
	}

private:
	int m_seen = -1;
	int m_kind = 0, m_dir = 0;
	float m_speed = 1.0f;
	double m_shownAt = -100.0, m_inAt = -100.0;
};

} // namespace

Hud* CamToastHud() {
	static CamToastHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
