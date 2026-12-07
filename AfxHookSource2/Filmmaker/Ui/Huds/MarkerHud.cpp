// The camera marker HUD: the port of Panorama/MarkerHudJs.h + MarkerHud.cpp.
//
// One of two things, by the camera path's mode:
//   the SETTINGS CARD  while editing with a key's card open (F on a key): centred over the game
//                      picture, takes the pointer, and a click that misses it is swallowed so CS2's
//                      spectator does not switch players under it;
//   the PROMPT BANNER  while repositioning a key, or while the path has a notice to show: click-through,
//                      centred across the game picture 11% down, so it sits over the shot.
// Nothing shows while a path preview is armed or playing.
//
// Every control sends the console line the old card sent (`mirv_filmmaker marker ...`). The path-wide
// settings (speed mode, curve, timing, constant speed) are read-outs here, as on the old card: their
// one home is Camera › Path, which the link opens.

#include "HudCommon.h"

#include "../UiShell.h"
#include "../UiText.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

using MK = HudModel::Marker;

const float kSpeedSteps[] = { 0.2f, 0.5f, 0.8f, 1.0f };

// The card's rect when it last drew (MarkerCardRect), and that frame.
Rect s_cardRect;
int s_cardFrame = -100;

const char* SpeedName(MK::Speed s) {
	switch (s) {
	case MK::Speed::Constant: return T("Constant");
	case MK::Speed::PerSegment: return T("Per-Segment");
	default: return T("Manual");
	}
}

class MarkerHudImpl : public Hud {
public:
	const char* Key() const override { return "marker"; }

	bool Visible(PanelCtx& c) override { return c.m.shell.demoPlaying && (CardUp(c) || BannerUp(c)); }
	bool Interactive(PanelCtx& c) override { return CardUp(c); }

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		// A section's overlay (the Nodes graph, Look's scene) is see-through over the game picture, so a
		// card under it would show through the graph: it waits, still open, until the overlay closes.
		// Only the editor opens an overlay, and the editor keeps the pointer anyway.
		if (CardUp(c)) {
			if (!OverlayUp(game)) Card(c, game);
		}
		else Banner(c, game);
	}

private:
	float m_cardH = 0.0f;        // last frame's measured card height (the card centres on it)
	float m_bannerH = 0.0f;
	double m_clearArmedAt = -100.0; // Remove All: a second press within three seconds confirms

	static bool CardUp(PanelCtx& c) {
		const MK& k = c.m.hud.marker;
		return k.mode == MK::Mode::Editing && k.menuOpen;
	}
	static bool BannerUp(PanelCtx& c) {
		const MK& k = c.m.hud.marker;
		if (CardUp(c)) return false;
		return !k.notice.empty() || k.mode == MK::Mode::Reposition;
	}

	// ------------------------------------------------------------------------------------- banner

	void Banner(PanelCtx& c, const Rect& game) {
		const MK& k = c.m.hud.marker;
		const char* title;
		const char* sub;
		const char* keys = nullptr;
		if (!k.notice.empty()) {
			title = T("CAMERA PATH");
			sub = T(k.notice.c_str());
		} else {
			title = TF("REPOSITIONING CAMERA #{0}", k.selected >= 0 ? k.selected + 1 : 0);
			sub = T("Move to the new position, then left-click to place.");
			keys = T("LEFT CLICK  place        ESC  cancel");
		}
		ImDrawList* dl = HudBackground();
		const float pad = S(16.0f);
		// 360 px as before, wider when the title or the key line needs it (never clipped).
		float w = std::max(S(360.0f), CaptionWidth(title) + pad * 2.0f);
		if (keys) w = std::max(w, TextSize(FontRole::Small, keys).x + pad * 2.0f);
		w = std::min(w, std::max(S(200.0f), game.W() - S(24.0f)));
		const float inner = w - pad * 2.0f;
		const float h = S(10.0f) + LineH(FontRole::Caption) + S(8.0f) + WrapHeight(FontRole::Body, sub, inner)
			+ (keys ? S(6.0f) + WrapHeight(FontRole::Small, keys, inner) : 0.0f) + S(11.0f);
		m_bannerH = h;
		const float x = std::floor(game.Center().x - w * 0.5f);
		const float y = std::floor(game.min.y + game.H() * 0.11f);
		// Below the panels, and below the Takes line, which draws first at the same height.
		std::vector<Rect> panels = PanelRects(game);
		Rect takes;
		if (TakesLineRect(takes)) panels.push_back(takes);
		const Rect card = ClearDown(Rect::XYWH(x, y, w, h), game, panels);
		GlassCard(dl, card);
		float cy = card.min.y + S(10.0f);
		Caption(dl, ImVec2(card.min.x + pad, cy), Acc().base, title);
		cy += LineH(FontRole::Caption) + S(8.0f);
		WrapDraw(dl, FontRole::Body, ImVec2(card.min.x + pad, cy), inner, Ink::Strong, sub);
		cy += WrapHeight(FontRole::Body, sub, inner);
		if (keys) WrapDraw(dl, FontRole::Small, ImVec2(card.min.x + pad, cy + S(6.0f)), inner, Ink::Soft, keys);
	}

	// --------------------------------------------------------------------------------------- card

	void Card(PanelCtx& c, const Rect& game) {
		const MK& k = c.m.hud.marker;
		const int n = k.selected >= 0 ? k.selected + 1 : 0;
		const char* title = TF("CAMERA KEY #{0}  \xC2\xB7  {1} TOTAL", n, k.count);

		// Labels of the PLAYBACK rows and their values, for the width.
		const char* lSpeed = T("Speed mode");
		const char* lCurve = T("Path curve");
		const char* lTiming = T("Timing (all cameras)");
		const char* lSnap = T("Auto-snap to selected");
		const char* lConst = T("Constant speed");
		const char* lSeg = T("Segment speed (to next)");
		const char* link = T("Edit path settings in the Camera Editor  \xE2\x80\xBA");
		const char* bRepos = T("Reposition Camera");
		const char* bDel = T("Remove Camera Key");
		const double now = ImGui::GetTime();
		const bool armed = now - m_clearArmedAt < 3.0;
		const char* bAll = armed ? T("Remove All \xE2\x80\x94 click again to confirm") : T("Remove All Camera Keys");
		const char* done = TF("{0} / ESC   Done", c.m.hud.movie.keyEdit.c_str());
		const char* note = T("No outgoing segment \xE2\x80\x94 the last camera key ends the path.");

		// Width: 384 px as before, wider when a label and its 140 px control need it.
		const float pad = S(Metric::PadX);
		float need = S(384.0f);
		const char* labels[] = { lSpeed, lCurve, lTiming, lSnap, lConst, lSeg };
		for (const char* l : labels)
			need = std::max(need, pad * 2.0f + std::max(S(Metric::LabelW), TextSize(FontRole::Body, l).x + S(10.0f)) + S(140.0f));
		need = std::max(need, pad * 2.0f + S(30.0f) * 2.0f + S(20.0f) + CaptionWidth(title));
		need = std::max(need, pad * 2.0f + ButtonWidth(link));
		need = std::max(need, pad * 2.0f + ButtonWidth(bAll));
		need = std::max(need, pad * 2.0f + ButtonWidth(bRepos));
		need = std::max(need, pad * 2.0f + ButtonWidth(bDel));
		const float w = std::min(need, std::max(S(240.0f), game.W() - S(16.0f)));
		const float inner = w - pad * 2.0f;
		// The note's room is kept whether it shows or not, so nothing below it moves under the pointer.
		const float noteH = WrapHeight(FontRole::Small, note, inner);
		if (m_cardH <= 0.0f) m_cardH = S(520.0f);
		const float x = std::floor(game.Center().x - w * 0.5f);
		const float y = std::floor(std::max(game.min.y + S(8.0f), game.Center().y - m_cardH * 0.5f));
		const Rect card = Rect::XYWH(x, y, w, m_cardH);
		s_cardRect = card;
		s_cardFrame = ImGui::GetFrameCount();

		// Its own window over the game picture: the card's controls, and a catcher for clicks that miss.
		ImGui::SetNextWindowPos(game.min);
		ImGui::SetNextWindowSize(ImVec2(game.W(), game.H()));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground
			| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing
			| ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
		const bool shown = ImGui::Begin("##hud_marker", nullptr, flags);
		ImGui::PopStyleVar(2);
		if (!shown) { ImGui::End(); return; }
		// Behind every other window, in both layouts: Viewfinder's floating cards, and any section's own
		// overlay over the game picture (the Nodes graph, Look's scene), which this card never covers.
		ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());

		// The catcher first, so the card's controls (added after it) win their own clicks.
		ImGui::SetCursorScreenPos(game.min);
		ImGui::InvisibleButton("##catch", ImVec2(game.W(), game.H()));

		ImDrawList* dl = ImGui::GetWindowDrawList();
		dl->ChannelsSplit(2);
		dl->ChannelsSetCurrent(1);

		// Header: ‹  CAMERA KEY #n · N TOTAL  ›
		const float headH = S(46.0f);
		const float aw = S(30.0f), ah = S(26.0f);
		const float hy = card.min.y + (headH - ah) * 0.5f;
		if (IconButton("prev", Rect::XYWH(card.min.x + S(12.0f), hy, aw, ah), Icon::ChevronLeft, ButtonKind::Ghost))
			c.act.Run("mirv_filmmaker marker prev");
		if (IconButton("next", Rect::XYWH(card.max.x - S(12.0f) - aw, hy, aw, ah), Icon::ChevronRight, ButtonKind::Ghost))
			c.act.Run("mirv_filmmaker marker next");
		const float tw = CaptionWidth(title);
		Caption(dl, ImVec2(std::floor(card.Center().x - tw * 0.5f), std::floor(card.min.y + (headH - LineH(FontRole::Caption)) * 0.5f)),
			Acc().base, title);
		CardRule(dl, card, card.min.y + headH);

		Column col(Rect(card.min.x, card.min.y + headH + S(9.0f), card.max.x, card.min.y + S(4000.0f)));
		const Rect cap1 = col.Take(LineH(FontRole::Caption) / Scale() + 7.0f);
		Caption(dl, cap1.min, Ink::Muted, T("PLAYBACK"));

		// The read-outs: label ........ value.
		const auto readout = [&](const char* label, const char* value, ImU32 color, bool enabled) {
			const Rect r = col.Row();
			TextIn(dl, FontRole::Body, r, enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), label, 0.0f);
			TextIn(dl, FontRole::Num, r, enabled ? color : Fade(color, 0.45f), value, 1.0f);
		};
		readout(lSpeed, SpeedName(k.speed), Ink::Strong, true);
		readout(lCurve, k.smooth ? T("Smooth") : T("Linear"), Ink::Strong, true);
		readout(lTiming, k.freeze ? T("FREEZE") : T("LIVE"), k.freeze ? Edge::View : Acc().base, true);
		bool snap = k.autoSnap;
		if (SwitchRow("autosnap", col, lSnap, snap, k.autoSnap ? T("ON") : T("OFF")))
			c.act.Run("mirv_filmmaker marker autosnap toggle");
		// Constant speed only applies in Constant mode, the segment speed only per segment and not on the
		// last key: both stay in place, dimmed when they do not apply.
		readout(lConst, Fmt("%.1fx", k.constSpeed), Ink::Strong, k.speed == MK::Speed::Constant);
		const bool segOn = k.speed == MK::Speed::PerSegment && !k.isLast;
		if (const int dir = StepperRow("segspeed", col, lSeg, Fmt("%.1fx", k.speedMul), segOn)) {
			int idx = 0;
			float best = 1e9f;
			for (int i = 0; i < 4; ++i) {
				const float d = std::fabs(kSpeedSteps[i] - k.speedMul);
				if (d < best) { best = d; idx = i; }
			}
			idx = std::max(0, std::min(3, idx + dir));
			c.act.Run("mirv_filmmaker marker speedmul %.2f", kSpeedSteps[idx]);
		}
		// Only the one state worth saying: a last key has nothing to time.
		{
			const Rect r = col.Take(noteH / Scale() + 3.0f);
			if (k.freeze && k.speed == MK::Speed::PerSegment && k.isLast)
				WrapDraw(dl, FontRole::Small, ImVec2(r.min.x, r.min.y + S(3.0f)), inner, Ink::Faint, note);
			col.Gap(4.0f);
		}
		{
			const Rect r = col.Row(HudSurface().controlH);
			if (Button("pathlink", r, link, ButtonKind::Quiet)) c.act.Run("mirv_filmmaker ui open camera.path");
		}
		col.Gap(5.0f);
		CardRule(dl, card, col.Y());
		col.Gap(9.0f);

		const Rect cap2 = col.Take(LineH(FontRole::Caption) / Scale() + 7.0f);
		Caption(dl, cap2.min, Ink::Muted, T("ACTIONS"));
		if (Button("reposition", col.Row(HudSurface().controlH), bRepos, ButtonKind::Primary))
			c.act.Run("mirv_filmmaker marker reposition");
		if (Button("delete", col.Row(HudSurface().controlH), bDel, ButtonKind::Plain, k.selected >= 0))
			c.act.Run("mirv_filmmaker marker delete %d", k.selected);
		if (Button("deleteall", col.Row(HudSurface().controlH), bAll, armed ? ButtonKind::Danger : ButtonKind::Plain, k.count > 0)) {
			if (armed) { c.act.Run("mirv_filmmaker marker deleteall confirm"); m_clearArmedAt = -100.0; }
			else m_clearArmedAt = now;
		}
		col.Gap(5.0f);
		CardRule(dl, card, col.Y());
		col.Gap(8.0f);

		// Footer: Done, at the right.
		{
			const Rect r = col.Take(HudSurface().controlH);
			const float bw = ButtonWidth(done);
			if (Button("done", Rect(r.max.x - bw, r.min.y, r.max.x, r.max.y), done, ButtonKind::Quiet))
				c.act.Run("mirv_filmmaker marker close");
			col.Gap(10.0f);
		}
		m_cardH = col.Y() - card.min.y;

		dl->ChannelsSetCurrent(0);
		GlassCard(dl, Rect::XYWH(card.min.x, card.min.y, card.W(), m_cardH));
		dl->ChannelsMerge();

		// Esc is Done, as the card says, and only that: with the editor open the shell would also take it
		// to leave. The shell reads Esc before the HUDs draw, so the card claims it a frame ahead: owned
		// until released, the press that lands next frame reaches only this card (UpdateKeyRouting keeps
		// the lock while the key is down). Claimed every frame the card shows.
		const ImGuiID escOwner = ImGui::GetID("##marker.esc");
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, escOwner) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId))
			c.act.Run("mirv_filmmaker marker close");
		ImGui::SetKeyOwner(ImGuiKey_Escape, escOwner, ImGuiInputFlags_LockUntilRelease);

		ImGui::End();
	}
};

} // namespace

Hud* MarkerHud() {
	static MarkerHudImpl s;
	return &s;
}

bool MarkerCardRect(Rect& out) {
	if (s_cardFrame < ImGui::GetFrameCount() - 1) return false;
	out = s_cardRect;
	return true;
}

} // namespace Ui
} // namespace Filmmaker
