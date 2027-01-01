// The speed / FOV toast: the port of the pill in Panorama/MovieHudJs.h (showToast). Display only.
//
// While the UI is up (demo editor or private-match Scene Editor) the director card is hidden, so a
// wheel step on the free cam's speed or the field of view would change something unseen. This quiet
// single-slot pill says which value moved and where it is now: centred across the game picture,
// ducking cleanly beneath panels, TakesLine and any stationary MarkerHud prompt banner. It enters
// snappily, holds continuously while notches arrive (zero blink on re-trigger), and fades out cleanly.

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

constexpr double kIn = 0.08, kHold = 1.25, kOut = 0.35;

Rect s_toastRect;
int s_toastFrame = -100;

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
		if (!c.ui.open) {
			// Clear active toast on UI close so paused ImGui::GetTime() never replays a stale ghost on reopen.
			m_seen = t.seq;
			m_kind = 0;
			return false;
		}
		if (t.seq != m_seen) {
			m_seen = t.seq;
			if ((c.m.shell.demoPlaying || c.m.shell.Live()) && (t.kind == 1 || t.kind == 2)) {
				const double curA = AlphaAt(now, c.ui.reducedMotion);
				m_kind = t.kind;
				m_dir = t.dir;
				// Preserve opacity continuity if re-triggered mid-fade-out (no blink to 0.0).
				m_inAt = now - curA * kIn;
				m_shownAt = now;
			}
		}
		const double span = c.ui.reducedMotion ? kHold : (kHold + kOut);
		return m_kind != 0 && (now - m_shownAt) < span;
	}

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		const double now = ImGui::GetTime();
		const bool reduced = c.ui.reducedMotion;
		const float alpha = (float)AlphaAt(now, reduced);
		if (alpha <= 0.0f) return;
		const double since = now - m_shownAt;
		const float lift = reduced ? 0.0f : S(5.0f) * (1.0f - alpha);

		const bool speed = m_kind == 1;
		const char* caption = speed ? T("CAMERA SPEED") : T("FIELD OF VIEW");
		// Read live model speed & FOV every frame so async engine applies never lag one notch behind.
		const char* value = speed ? TrimmedSpeed(c.m.hud.toast.speed) : Fmt("%d\xC2\xB0", (int)std::lround(c.m.shell.camFov));
		// Speed up is faster; the FOV wheel-up zooms in (a lower FOV), so its arrow follows the number.
		const bool up = speed ? m_dir > 0 : m_dir < 0;

		const float padX = S(16.0f), padY = S(9.0f), gap = S(12.0f), arrow = S(12.0f);
		const float capW = CaptionWidth(caption, 1.8f);
		const float valH = LineH(FontRole::Title);
		// Fixed tabular slot width sized to worst-case value so the centered pill never twitches per notch.
		const float valSlotW = std::max(
			TabularTextWidth(FontRole::Title, speed ? "20.00x" : "179\xC2\xB0"),
			TabularTextWidth(FontRole::Title, value));
		const float valW = TabularTextWidth(FontRole::Title, value);
		const float w = std::ceil(padX * 2.0f + capW + gap + valSlotW + S(8.0f) + arrow);
		const float h = std::ceil(padY * 2.0f + valH + S(3.0f));
		const Rect safe = HudSafeRect(game, false);
		const float x = std::floor(game.Center().x - w * 0.5f);
		// Resolve panel/banner clearance on the resting rect BEFORE applying vertical lift so entrance
		// animation never triggers discrete jumps near panel edges.
		const float restY = std::floor(std::max(safe.min.y, game.min.y + game.H() * 0.17f));
		std::vector<Rect> panels = PanelRects(game);
		Rect takes, banner;
		if (TakesLineRect(takes)) panels.push_back(takes);
		if (MarkerBannerRect(banner)) panels.push_back(banner);
		Rect pill = ClearDown(Rect::XYWH(x, restY, w, h), game, panels);
		if (lift > 0.0f) {
			const float dy = std::min(lift, std::max(0.0f, pill.min.y - safe.min.y));
			pill.min.y -= dy;
			pill.max.y -= dy;
		}
		s_toastRect = pill;
		s_toastFrame = ImGui::GetFrameCount();

		ImDrawList* dl = HudBackground();
		GlassPill(dl, pill, alpha);
		const float contentCY = pill.min.y + (pill.H() - S(3.0f)) * 0.5f;
		float cx = pill.min.x + padX;
		Caption(dl, ImVec2(cx, contentCY - LineH(FontRole::Caption) * 0.5f), Fade(Ink::Muted, alpha), caption, 1.8f);
		cx += capW + gap;
		TabularText(dl, FontRole::Title, ImVec2(cx + (valSlotW - valW), contentCY - valH * 0.5f), Fade(Ink::Strong, alpha), value);
		cx += valSlotW + S(8.0f);
		DrawIcon(dl, up ? Icon::ChevronUp : Icon::ChevronDown, ImVec2(cx + arrow * 0.5f, contentCY), arrow,
			Fade(Acc().base, alpha));
		const float holdRemain = std::clamp(1.0f - (float)(since / kHold), 0.0f, 1.0f);
		HudProgressBar(dl, pill, holdRemain, Acc().base, alpha * 0.85f);
	}

private:
	double AlphaAt(double now, bool reduced) const {
		if (m_kind == 0) return 0.0;
		const double since = now - m_shownAt;
		if (reduced) return (since >= 0.0 && since < kHold) ? 1.0 : 0.0;
		if (since < 0.0 || since >= kHold + kOut) return 0.0;
		double a = 1.0;
		if (now - m_inAt < kIn) a = std::max(0.0, (now - m_inAt) / kIn);
		if (since > kHold) a = std::min(a, std::max(0.0, 1.0 - (since - kHold) / kOut));
		return a;
	}

	int m_seen = -1;
	int m_kind = 0, m_dir = 0;
	double m_shownAt = -100.0, m_inAt = -100.0;
};

} // namespace

bool CamToastRect(Rect& out) {
	if (s_toastFrame != ImGui::GetFrameCount()) return false;
	out = s_toastRect;
	return true;
}

Hud* CamToastHud() {
	static CamToastHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
