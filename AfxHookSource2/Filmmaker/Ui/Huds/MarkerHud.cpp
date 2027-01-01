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
constexpr double kClearArmSec = 3.0;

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

	bool Visible(PanelCtx& c) override {
		if (!CardUp(c)) m_clearArmedAt = -100.0;
		return c.m.shell.demoPlaying && (CardUp(c) || BannerUp(c));
	}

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
	double m_clearArmedAt = -100.0; // Remove All: a second press within three seconds confirms
	int m_lastSelected = -1;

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
		const bool isNotice = !k.notice.empty();
		const char* title;
		const char* sub;
		const char* keys = nullptr;
		if (isNotice) {
			title = T("CAMERA PATH");
			sub = T(k.notice.c_str());
		} else {
			title = TF("REPOSITIONING CAMERA #{0}", k.selected >= 0 ? k.selected + 1 : 0);
			sub = T("Move to the new position, then left-click to place.");
			keys = T("LEFT CLICK  place        ESC  cancel");
		}
		const Rect safe = HudSafeRect(game);
		ImDrawList* dl = HudBackground();
		const float pad = S(16.0f);
		const float iconW = S(18.0f);
		const float baseW = isNotice ? S(440.0f) : S(380.0f);
		float w = std::max(baseW, iconW + CaptionWidth(title) + pad * 2.0f);
		if (keys) w = std::max(w, TextSize(FontRole::SmallStrong, keys).x + pad * 2.0f);
		w = std::ceil(std::min(w, std::max(S(200.0f), safe.W() - S(16.0f))));
		const float inner = w - pad * 2.0f;
		const float subH = WrapHeight(FontRole::Body, sub, inner);
		const float keysH = keys ? WrapHeight(FontRole::SmallStrong, keys, inner) : 0.0f;
		const float h = std::ceil(S(11.0f) + LineH(FontRole::Caption) + S(8.0f) + subH
			+ (keys ? S(10.0f) + S(8.0f) + keysH : 0.0f) + S(12.0f));
		const float x = std::floor(safe.Center().x - w * 0.5f);
		const float y = std::floor(std::max(safe.min.y, game.min.y + game.H() * 0.11f));
		// Clear panels and TakesLine (stationary Banner wins over transient CamToastHud, which ducks
		// beneath MarkerBannerRect so the banner never jumps toward the reticle).
		std::vector<Rect> panels = PanelRects(game);
		Rect takes;
		if (TakesLineRect(takes)) panels.push_back(takes);
		const Rect card = ClearDown(Rect::XYWH(x, y, w, h), game, panels);
		SetMarkerBannerRect(card);

		GlassCard(dl, card);
		const ImU32 accent = isNotice ? Ink::Warn : Acc().base;
		const float stripeX = card.min.x + S(3.0f);
		const float stripePad = S(8.0f);
		dl->AddRectFilled(ImVec2(stripeX, card.min.y + stripePad),
			ImVec2(stripeX + S(2.5f), card.max.y - stripePad), accent, S(1.25f));

		float cy = card.min.y + S(11.0f);
		const float capH = LineH(FontRole::Caption);
		DrawIcon(dl, isNotice ? Icon::Info : Icon::Path, ImVec2(card.min.x + pad + S(6.0f), cy + capH * 0.5f),
			S(13.0f), accent, kIconStrokeStrong);
		Caption(dl, ImVec2(card.min.x + pad + iconW, cy), accent, title);
		cy += capH + S(8.0f);
		WrapDraw(dl, FontRole::Body, ImVec2(card.min.x + pad, cy), inner, Ink::Strong, sub);
		cy += subH;
		if (keys) {
			cy += S(10.0f);
			CardRule(dl, card, cy);
			cy += S(8.0f);
			WrapDraw(dl, FontRole::SmallStrong, ImVec2(card.min.x + pad, cy), inner, Ink::Body, keys);
		}
	}

	// --------------------------------------------------------------------------------------- card

	void Card(PanelCtx& c, const Rect& game) {
		const MK& k = c.m.hud.marker;
		if (k.selected != m_lastSelected) {
			m_lastSelected = k.selected;
			m_clearArmedAt = -100.0;
		}
		const int n = k.selected >= 0 ? k.selected + 1 : 0;
		const char* title = TF("CAMERA KEY #{0}  \xC2\xB7  {1} TOTAL", n, k.count);
		const char* titleMax = TF("CAMERA KEY #{0}  \xC2\xB7  {1} TOTAL", std::max(99, n), std::max(99, k.count));

		// Labels of the PLAYBACK rows and actions, measured upfront for deterministic 0px-shift sizing.
		const char* lSpeed = T("Speed mode");
		const char* lCurve = T("Path curve");
		const char* lTiming = T("Timing (all cameras)");
		const char* lSnap = T("Auto-snap to selected");
		const char* lConst = T("Constant speed");
		const char* lSeg = T("Segment speed (to next)");
		const char* link = T("Edit path settings in the Camera Editor  \xE2\x80\xBA");
		const char* bRepos = T("Reposition Camera");
		const char* bDel = T("Remove Camera Key");
		const char* bAllIdle = T("Remove All Camera Keys");
		const char* bAllArmed = T("Remove All \xE2\x80\x94 click again to confirm");
		const double now = ImGui::GetTime();
		const bool armed = (now - m_clearArmedAt) < kClearArmSec;
		const char* bAll = armed ? bAllArmed : bAllIdle;
		const char* done = TF("{0} / ESC   Done", c.m.hud.movie.keyEdit.c_str());
		const char* note = T("No outgoing segment \xE2\x80\x94 the last camera key ends the path.");

		const Surface& hs = HudSurface();
		const Rect safe = HudSafeRect(game, false);
		const float pad = S(Metric::PadX);
		const float scale = std::max(0.25f, Scale());
		const float summaryPadX = S(10.0f);
		float need = S(392.0f);
		const char* editLabels[] = { lSnap, lSeg };
		for (const char* l : editLabels)
			need = std::max(need, pad * 2.0f + std::max(S(Metric::LabelW), TextSize(FontRole::Body, l).x + S(10.0f)) + S(140.0f));
		const char* timingLabel = k.freeze ? T("FREEZE") : T("LIVE");
		need = std::max(need, pad * 2.0f + summaryPadX * 2.0f + KvWidth(lSpeed, SpeedName(k.speed), FontRole::BodyStrong));
		need = std::max(need, pad * 2.0f + summaryPadX * 2.0f + KvWidth(lCurve, k.smooth ? T("Smooth") : T("Linear"), FontRole::BodyStrong));
		need = std::max(need, pad * 2.0f + summaryPadX * 2.0f + TextSize(FontRole::Body, lTiming).x + S(16.0f) + BadgeWidth(timingLabel));
		need = std::max(need, pad * 2.0f + summaryPadX * 2.0f + KvWidth(lConst, Fmt("%.1fx", k.constSpeed), FontRole::Num));
		need = std::max(need, pad * 2.0f + S(32.0f) * 2.0f + S(20.0f) + std::max(CaptionWidth(title), CaptionWidth(titleMax)));
		need = std::max(need, pad * 2.0f + ButtonWidth(link));
		// Reserve the wider of idle/armed Remove All so arming never widens the card under the pointer.
		need = std::max(need, pad * 2.0f + std::max(ButtonWidth(bAllIdle), ButtonWidth(bAllArmed)));
		need = std::max(need, pad * 2.0f + ButtonWidth(bRepos));
		need = std::max(need, pad * 2.0f + ButtonWidth(bDel));
		need = std::max(need, pad * 2.0f + ButtonWidth(done));

		const float w = std::ceil(std::min(need, std::max(S(240.0f), safe.W())));
		const float inner = w - pad * 2.0f;
		// Reserve the last-key note's room only in Freeze + Per-Segment (where stepping to the last key
		// toggles it), eliminating dead height in Manual / Constant / Live while keeping zero jump.
		const bool showNoteSlot = k.freeze && k.speed == MK::Speed::PerSegment;
		const float noteH = showNoteSlot ? WrapHeight(FontRole::Small, note, inner) : 0.0f;

		const float headH = S(46.0f);
		const float footH = S(8.0f + hs.controlH + 10.0f);
		const float capRowU = LineH(FontRole::Caption) / scale + 7.0f;
		const float readoutRowU = 24.0f;
		const float summaryBoxU = 6.0f + readoutRowU * 4.0f + 6.0f;
		const float bodyU = 10.0f
			+ capRowU
			+ summaryBoxU
			+ Metric::SpaceMd
			+ (Metric::RowH + Metric::RowGap) * 2.0f
			+ (showNoteSlot ? (noteH / scale + 3.0f + 4.0f) : 0.0f)
			+ 4.0f + (hs.controlH + Metric::RowGap)
			+ Metric::SpaceSm + Metric::SpaceMd
			+ capRowU
			+ (hs.controlH + Metric::RowGap)
			+ Metric::SpaceSm // >= 12 px total separation before destructive actions
			+ (hs.controlH + Metric::RowGap) * 2.0f
			+ 6.0f;
		const float wantH = std::ceil(headH + S(bodyU) + footH + S(2.0f));
		const float maxH = std::max(S(200.0f), safe.H());
		const float cardH = std::min(wantH, maxH);
		const float x = std::floor(safe.Center().x - w * 0.5f);
		const float y = std::floor(std::max(safe.min.y, safe.Center().y - cardH * 0.5f));
		const Rect card = Rect::XYWH(x, y, w, cardH);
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
		ImGui::SetNextItemAllowOverlap();
		ImGui::InvisibleButton("##catch", ImVec2(game.W(), game.H()));

		ImDrawList* dl = ImGui::GetWindowDrawList();
		// Calm viewport scrim separates the modal card cleanly from noisy 3D world geometry.
		dl->AddRectFilled(game.min, game.max, Fade(Tone::HudOutline, 0.34f));
		GlassCard(dl, card);

		// Header: ‹  CAMERA KEY #n · N TOTAL  › (pinned at top)
		const bool canStep = k.count > 1;
		const float aw = S(30.0f), ah = S(28.0f);
		const float hy = card.min.y + (headH - ah) * 0.5f;
		if (IconButton("prev", Rect::XYWH(card.min.x + S(12.0f), hy, aw, ah), Icon::ChevronLeft, ButtonKind::Ghost, canStep))
			c.act.Run("mirv_filmmaker marker prev");
		if (IconButton("next", Rect::XYWH(card.max.x - S(12.0f) - aw, hy, aw, ah), Icon::ChevronRight, ButtonKind::Ghost, canStep))
			c.act.Run("mirv_filmmaker marker next");
		const float tw = CaptionWidth(title);
		Caption(dl, ImVec2(std::floor(card.Center().x - tw * 0.5f), std::floor(card.min.y + (headH - LineH(FontRole::Caption)) * 0.5f)),
			Acc().base, title);
		CardRule(dl, card, card.min.y + headH);

		// Scrollable middle body when the viewport is too short (720p / 1.5x scale / Studio split-pane);
		// fits cleanly with zero scrollbar at normal 1080p+.
		const Rect bodyArea(card.min.x, card.min.y + headH, card.max.x, card.max.y - footH);
		const bool needsScroll = wantH > maxH + 1.0f;
		const float scrollY = needsScroll ? BeginScroll("marker.body", bodyArea) : 0.0f;

		Column col(bodyArea, scrollY);
		col.Gap(10.0f);
		const Rect cap1 = col.Take(capRowU);
		Caption(dl, cap1.min, Ink::Muted, T("PLAYBACK"));

		// Grouped read-only Path Summary inside a subtle borderless tonal surface (depth <= 1), clearly
		// separated from the editable per-key controls below.
		{
			const Rect box(col.Left(), col.Y(), col.Right(), col.Y() + S(summaryBoxU));
			SurfaceBox(dl, box, S(hs.cardRadius));
			col.Gap(6.0f);
			const auto readout = [&](const char* label, const char* value, FontRole role, ImU32 color, bool enabled) {
				const Rect r = col.Take(readoutRowU);
				const Rect ir(r.min.x + summaryPadX, r.min.y, r.max.x - summaryPadX, r.max.y);
				TextIn(dl, FontRole::Body, ir, enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), label, 0.0f);
				TextIn(dl, role, ir, enabled ? color : Fade(color, 0.45f), value, 1.0f);
			};
			readout(lSpeed, SpeedName(k.speed), FontRole::BodyStrong, Ink::Strong, true);
			readout(lCurve, k.smooth ? T("Smooth") : T("Linear"), FontRole::BodyStrong, Ink::Strong, true);
			{
				const Rect r = col.Take(readoutRowU);
				const Rect ir(r.min.x + summaryPadX, r.min.y, r.max.x - summaryPadX, r.max.y);
				TextIn(dl, FontRole::Body, ir, Ink::Soft, lTiming, 0.0f);
				const float bw = BadgeWidth(timingLabel);
				const float bh = std::min(ir.H() - S(4.0f), S(18.0f));
				const Rect br(ir.max.x - bw, ir.Center().y - bh * 0.5f, ir.max.x, ir.Center().y + bh * 0.5f);
				const ImU32 tc = k.freeze ? Edge::View : Acc().base;
				dl->AddRectFilled(br.min, br.max, Fade(tc, 0.16f), br.H() * 0.5f);
				dl->AddRect(br.min, br.max, Fade(tc, 0.48f), br.H() * 0.5f, 0, 1.0f);
				TextIn(dl, FontRole::Tiny, br, tc, timingLabel, 0.5f);
			}
			readout(lConst, Fmt("%.1fx", k.constSpeed), FontRole::Num, Ink::Strong, k.speed == MK::Speed::Constant);
			col.Gap(6.0f);
		}

		// Editable per-key controls (>= 2x proximity gap below the read-only summary).
		col.Gap(Metric::SpaceMd);
		bool snap = k.autoSnap;
		if (SwitchRow("autosnap", col, lSnap, snap, k.autoSnap ? T("ON") : T("OFF")))
			c.act.Run("mirv_filmmaker marker autosnap toggle");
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
		if (showNoteSlot) {
			const Rect r = col.Take(noteH / scale + 3.0f);
			if (k.isLast)
				WrapDraw(dl, FontRole::Small, ImVec2(r.min.x, r.min.y + S(3.0f)), inner, Ink::Faint, note);
			col.Gap(4.0f);
		}
		col.Gap(4.0f);
		{
			const Rect r = col.Row(hs.controlH);
			if (Button("pathlink", r, link, ButtonKind::Quiet)) c.act.Run("mirv_filmmaker ui open camera.path");
		}
		col.Gap(Metric::SpaceSm);
		CardRule(dl, card, col.Y());
		col.Gap(Metric::SpaceMd);

		const Rect cap2 = col.Take(capRowU);
		Caption(dl, cap2.min, Ink::Muted, T("ACTIONS"));
		if (Button("reposition", col.Row(hs.controlH), bRepos, ButtonKind::Primary))
			c.act.Run("mirv_filmmaker marker reposition");
		// >= 12 px separation (RowGap 4 + SpaceSm 8) between primary Reposition and destructive removals.
		col.Gap(Metric::SpaceSm);
		if (Button("delete", col.Row(hs.controlH), bDel, ButtonKind::Danger, k.selected >= 0))
			c.act.Run("mirv_filmmaker marker delete %d", k.selected);
		{
			const Rect allR = col.Row(hs.controlH);
			if (Button("deleteall", allR, bAll, armed ? ButtonKind::DangerFill : ButtonKind::Danger, k.count > 0)) {
				if (armed) { c.act.Run("mirv_filmmaker marker deleteall confirm"); m_clearArmedAt = -100.0; }
				else m_clearArmedAt = now;
			}
			if (armed) {
				const float remain = std::clamp(1.0f - (float)((now - m_clearArmedAt) / kClearArmSec), 0.0f, 1.0f);
				HudProgressBar(dl, allR, remain, Ink::Strong, 0.85f);
			}
		}
		col.Gap(6.0f);
		const float usedH = col.Used();

		if (needsScroll) EndScroll("marker.body", bodyArea, usedH);

		// Pinned footer: Done, at the right.
		CardRule(dl, card, card.max.y - footH);
		{
			const float bw = ButtonWidth(done);
			const Rect br = Rect::XYWH(card.max.x - pad - bw, card.max.y - footH + S(8.0f), bw, S(hs.controlH));
			if (Button("done", br, done, ButtonKind::Quiet))
				c.act.Run("mirv_filmmaker marker close");
		}

		// Keyboard stepping (Left / Right) while the card is open and no popup/text field is active.
		if (canStep && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) && !ImGui::GetIO().WantTextInput) {
			if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)) c.act.Run("mirv_filmmaker marker prev");
			else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false)) c.act.Run("mirv_filmmaker marker next");
		}

		// Esc is Done, as the card says, and only that: with the editor open the shell would also take it
		// to leave. First Esc disarms Remove All if armed; otherwise closes the card. Claimed every frame
		// the card shows so the shell never eats the press ahead of this card.
		const ImGuiID escOwner = ImGui::GetID("##marker.esc");
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, escOwner) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
			if (armed) m_clearArmedAt = -100.0;
			else c.act.Run("mirv_filmmaker marker close");
		}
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
