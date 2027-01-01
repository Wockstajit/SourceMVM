// The FX debug squares: the port of Panorama/FxDebugHudJs.h + FxDebugHud.cpp. Display only.
//
// Labelled channel chips top right inside a compact glass card, one per effect class, that blink each
// time ParticleFx confirms a swap into that class (the backend decides lit: odd swap count within 1.5 s).
// The label sits inside the chip alongside a filled-dot / hollow-ring cue so a screenshot proves which
// channel fired even without relying on colour alone. They sit just under the MOVIE DIRECTOR card when
// it shows, right-aligned with it. A debug aid (`mirv_filmmaker fx debughud on`), never in renders.

#include "HudCommon.h"

#include "../UiText.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

struct Channel {
	const char* label;
	ImU32 lit;
};

const Channel kChannels[4] = {
	{ TX("MUZZLE"), Ink::Warn },
	{ TX("TRACER"), Ink::Ok },
	{ TX("ON-SMOKE"), Edge::Viewmodel },
	{ TX("MOD-SMK"), Tone::Gun },
};

class FxDebugHudImpl : public Hud {
public:
	const char* Key() const override { return "fxdebug"; }

	bool Visible(PanelCtx& c) override { return c.m.shell.demoPlaying && c.m.hud.fx.enabled; }

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		ImDrawList* dl = HudBackground();
		const Surface& hs = HudSurface();
		const float pad = S(8.0f), gap = S(4.0f);
		const float dotArea = S(16.0f), chipPadR = S(10.0f);
		float chipW = S(86.0f);
		for (const Channel& ch : kChannels)
			chipW = std::max(chipW, dotArea + S(6.0f) + TextSize(FontRole::SmallStrong, T(ch.label)).x + chipPadR);
		const float chipH = S(24.0f);
		const float cardW = std::ceil(chipW + pad * 2.0f);
		const float cardH = std::ceil(pad * 2.0f + chipH * 4.0f + gap * 3.0f);

		const Rect safe = HudSafeRect(game);
		float right = safe.max.x, y = safe.min.y;
		Rect director;
		if (DirectorCardRect(c, game, director)) {
			right = director.max.x;
			y = director.max.y + S(8.0f);
		}
		// Step left of any overlapping panel (Viewfinder's inspector card) and of the camera marker card;
		// ClearLeft clamps inside HudSafeRect and falls back to ClearDown on narrow viewports.
		std::vector<Rect> panels = PanelRects(game);
		Rect marker;
		if (MarkerCardRect(marker)) panels.push_back(marker);
		const Rect card = ClearLeft(Rect::XYWH(std::floor(right - cardW), std::floor(y), cardW, cardH), game, panels);

		GlassCard(dl, card);
		const float chipRad = InnerRadius(S(hs.panelRadius), pad, S(4.0f));
		float cy = card.min.y + pad;
		for (int i = 0; i < 4; ++i) {
			const bool lit = c.m.hud.fx.lit[i];
			const ImU32 chCol = kChannels[i].lit;
			const Rect chip = Rect::XYWH(card.min.x + pad, cy, chipW, chipH);
			dl->AddRectFilled(chip.min, chip.max, lit ? chCol : hs.well, chipRad);
			dl->AddRect(chip.min, chip.max, lit ? Fade(Ink::OnFill, 0.28f) : hs.line, chipRad, 0, 1.0f);

			const ImVec2 dc(chip.min.x + S(10.0f), chip.Center().y);
			if (lit)
				dl->AddCircleFilled(dc, S(3.4f), Ink::OnFill);
			else
				dl->AddCircle(dc, S(3.0f), Fade(chCol, 0.72f), 0, std::max(1.0f, S(1.25f)));

			const Rect tr(chip.min.x + dotArea + S(4.0f), chip.min.y, chip.max.x - chipPadR, chip.max.y);
			TextIn(dl, FontRole::SmallStrong, tr, lit ? Ink::OnFill : Ink::Soft, T(kChannels[i].label), 0.0f);
			cy += chipH + gap;
		}
	}
};

} // namespace

Hud* FxDebugHud() {
	static FxDebugHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
