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
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

struct DebugRow {
	const char* label;
	const char* value; // nullptr marks a group section header
	ImU32 color;
};

class ViewportDebugHudImpl : public Hud {
public:
	const char* Key() const override { return "viewportdebug"; }

	bool Visible(PanelCtx& c) override { return c.m.hud.viewport.on; }

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		const HudModel::Viewport& v = c.m.hud.viewport;
		const ImVec2 scr = ImGui::GetIO().DisplaySize;
		const float tol = 2.0f;
		const bool match = v.blitRan && std::fabs(game.min.x - v.vx) <= tol && std::fabs(game.min.y - v.vy) <= tol
			&& std::fabs(game.W() - v.vw) <= tol && std::fabs(game.H() - v.vh) <= tol;
		const bool mismatch = v.blitRan && !match;

		// Fixed stack row table backed by Fmt()'s ring buffer (zero per-frame heap allocations).
		DebugRow rows[16];
		int n = 0;
		const auto kv = [&](const char* label, const char* value, ImU32 color) {
			if (n < 16) rows[n++] = { label, value, color };
		};
		const auto sec = [&](const char* title) {
			if (n < 16) rows[n++] = { title, nullptr, Ink::Muted };
		};

		const float aspect = scr.y > 0.0f ? scr.x / scr.y : 0.0f;
		kv("Window", Fmt("%.0f x %.0f  (%.3f)", scr.x, scr.y, aspect), Ink::Body);
		kv("UI scale", Fmt("%.4f", Scale()), Ink::Body);

		sec("SHELL GAME RECT");
		kv("Rect px", Fmt("%.0f, %.0f  %.0fx%.0f", game.min.x, game.min.y, game.W(), game.H()), Ink::Strong);
		if (scr.x > 0.0f && scr.y > 0.0f) {
			kv("Frac", Fmt("%.3f, %.3f .. %.3f, %.3f",
				game.min.x / scr.x, game.min.y / scr.y, game.max.x / scr.x, game.max.y / scr.y), Ink::Soft);
		}

		sec("HOST REQUEST");
		if (v.requested) {
			kv("Expected", Fmt("%.0f, %.0f  %.0fx%.0f",
				v.rx0 * v.bbW, v.ry0 * v.bbH, (v.rx1 - v.rx0) * v.bbW, (v.ry1 - v.ry0) * v.bbH), Ink::Strong);
			kv("Frac", Fmt("%.3f, %.3f .. %.3f, %.3f", v.rx0, v.ry0, v.rx1, v.ry1), Ink::Soft);
		} else {
			kv("Request", "Full screen (none)", Ink::Muted);
		}

		sec("RENDER BLIT");
		kv("Target", Fmt("%d x %d  (%s)", v.bbW, v.bbH, v.blitRan ? "blit" : "off"), v.blitRan ? Ink::Ok : Ink::Muted);
		kv("Actual px", Fmt("%.0f, %.0f  %.0fx%.0f", v.vx, v.vy, v.vw, v.vh),
			v.blitRan ? (match ? Ink::Ok : Ink::Danger) : Ink::Muted);
		if (mismatch) {
			kv("Delta", Fmt("dx%+.0f dy%+.0f dw%+.0f dh%+.0f",
				v.vx - game.min.x, v.vy - game.min.y, v.vw - game.W(), v.vh - game.H()), Ink::Danger);
		}

		const char* caption = T("VIEWPORT DEBUG");
		const char* statusText = mismatch ? "MISMATCH" : (v.blitRan ? "MATCH" : "NO BLIT");
		const NoticeTone statusTone = mismatch ? NoticeTone::Danger : (v.blitRan ? NoticeTone::Ok : NoticeTone::Info);

		const float pad = S(12.0f);
		const float kvGap = S(16.0f);
		const float rowH = S(19.0f);
		const float secH = S(20.0f);
		const float headH = S(10.0f) + std::max(LineH(FontRole::Caption), S(18.0f)) + S(10.0f);

		// Size width from worst-case representative tabular strings so dragging splitters never
		// wobbles the card horizontally.
		float w = CaptionWidth(caption) + S(14.0f) + std::max(BadgeWidth("MISMATCH"), BadgeWidth(statusText)) + pad * 2.0f;
		w = std::max(w, TextSize(FontRole::Small, "Actual px").x + kvGap
			+ TextSize(FontRole::NumSmall, "0.000, 0.000 .. 1.000, 1.000").x + pad * 2.0f);
		for (int i = 0; i < n; ++i) {
			if (!rows[i].value) w = std::max(w, CaptionWidth(rows[i].label, 1.3f, FontRole::Tiny) + pad * 2.0f);
			else w = std::max(w, TextSize(FontRole::Small, rows[i].label).x + kvGap
				+ TextSize(FontRole::NumSmall, rows[i].value).x + pad * 2.0f);
		}

		float bodyH = S(8.0f);
		for (int i = 0; i < n; ++i) bodyH += rows[i].value ? rowH : (S(6.0f) + secH);
		bodyH += S(8.0f);

		const Rect safe = HudSafeRect(game);
		w = std::ceil(std::min(w, std::max(S(240.0f), safe.W() - S(16.0f))));
		const float h = std::ceil(headH + bodyH);

		// Top left inside safe bounds, clear of Viewfinder's status card and any open Marker card.
		std::vector<Rect> panels = PanelRects(game);
		Rect marker;
		if (MarkerCardRect(marker)) panels.push_back(marker);
		const Rect card = ClearDown(Rect::XYWH(safe.min.x, safe.min.y, w, h), game, panels);

		ImDrawList* dl = HudBackground();
		GlassCard(dl, card);
		if (mismatch)
			dl->AddRect(card.min, card.max, Ink::DangerLine, S(HudSurface().panelRadius), 0, 1.0f);

		const float x0 = card.min.x + pad, x1 = card.max.x - pad;
		const float headCY = card.min.y + headH * 0.5f;
		Caption(dl, ImVec2(x0, headCY - LineH(FontRole::Caption) * 0.5f), mismatch ? Ink::Danger : Ink::Strong, caption);
		const float bw = BadgeWidth(statusText);
		const float bh = S(18.0f);
		Badge(dl, Rect::XYWH(x1 - bw, headCY - bh * 0.5f, bw, bh), statusText, statusTone);
		CardRule(dl, card, card.min.y + headH);

		dl->PushClipRect(ImVec2(x0, card.min.y + headH), ImVec2(x1, card.max.y), true);
		float y = card.min.y + headH + S(8.0f);
		for (int i = 0; i < n; ++i) {
			if (!rows[i].value) {
				y += S(3.0f);
				CardRule(dl, card, y);
				y += S(3.0f);
				const Rect sr(x0, y, x1, y + secH);
				Caption(dl, ImVec2(x0, sr.Center().y - LineH(FontRole::Tiny) * 0.5f), Ink::Muted, rows[i].label, 1.3f, FontRole::Tiny);
				y += secH;
				continue;
			}
			const Rect r(x0, y, x1, y + rowH);
			TextIn(dl, FontRole::Small, r, Ink::Soft, rows[i].label, 0.0f);
			TextIn(dl, FontRole::NumSmall, r, rows[i].color, rows[i].value, 1.0f);
			y += rowH;
		}
		dl->PopClipRect();
	}
};

} // namespace

Hud* ViewportDebugHud() {
	static ViewportDebugHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
