// The FX debug squares: the port of Panorama/FxDebugHudJs.h + FxDebugHud.cpp. Display only.
//
// Labelled squares top right, one per effect class, that blink each time ParticleFx confirms a swap
// into that class (the backend decides lit: odd swap count within 1.5 s). The label sits inside the
// square so a screenshot proves which channel fired. They sit just under the MOVIE DIRECTOR card when
// it shows, right-aligned with it. A debug aid (`mirv_filmmaker fx debughud on`), never in renders.

#include "HudCommon.h"

#include "../UiText.h"

#include <algorithm>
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
		ImDrawList* dl = HudBackground();
		float w = S(72.0f);
		for (const Channel& ch : kChannels) w = std::max(w, TextSize(FontRole::Tiny, T(ch.label)).x + S(12.0f));
		const float h = S(28.0f), gap = S(4.0f);
		float right = game.max.x - S(16.0f), y = game.min.y + S(220.0f);
		Rect director;
		if (DirectorCardRect(c, game, director)) {
			right = director.max.x;
			y = director.max.y + S(8.0f);
		}
		// The column steps left of any panel it would sit under (Viewfinder's inspector card), and of the
		// camera marker card.
		std::vector<Rect> panels = PanelRects(game);
		Rect marker;
		if (MarkerCardRect(marker)) panels.push_back(marker);
		const Rect column = ClearLeft(Rect::XYWH(right - w, y, w, h * 4.0f + gap * 3.0f), game, panels);
		right = column.max.x;
		y = column.min.y;
		for (int i = 0; i < 4; ++i) {
			const bool lit = c.m.hud.fx.lit[i];
			const Rect sq = Rect::XYWH(right - w, y, w, h);
			dl->AddRectFilled(sq.min, sq.max, lit ? kChannels[i].lit : Tone::Chip, S(2.0f));
			dl->AddRect(sq.min, sq.max, Wash(0x88), S(2.0f), 0, 1.0f);
			TextIn(dl, FontRole::Tiny, sq, lit ? Ink::OnFill : Ink::Strong, T(kChannels[i].label), 0.5f);
			y += h + gap;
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
