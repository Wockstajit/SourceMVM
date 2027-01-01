// The movie director HUD: the port of Panorama/MovieHudJs.h + MovieHud.cpp.
//
// Two cards anchored cleanly inside HudSafeRect(game) clear of CS2's own HUD:
//   MOVIE DIRECTOR  right side, below CS2's killfeed + TrueView banner when CS2's HUD is shown
//                   (top-right safe corner when Game UI is hidden): camera mode, playback and fly
//                   speed, CAMERA telemetry (position, angles, FOV, tick and time), and while
//                   mvm_debug runs the MESH readout of the spectated weapon's mesh groups.
//   CONTROLS        left side, under the minimap and clamped above the bottom health/demo bar:
//                   starts collapsed as a compact clickable header pill with a chevron arrow and
//                   expands on click to show two proximity-grouped chunks of bound director keys.
//
// F8 shows and hides both (`mirv_filmmaker hud`); the editor and a path preview that hides the HUD
// hide them too (HudModel::Movie::shown), and nothing draws while the UI is up.

#include "HudCommon.h"

#include "../UiShell.h"
#include "../UiText.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

using MV = HudModel::Movie;

constexpr float kPad = 14.0f;         // card padding, 1080p px
constexpr float kKvH = 22.0f;         // a readout row
constexpr float kKillfeedClear = 0.21f; // below CS2's top-right TrueView line + 4-row killfeed
constexpr float kRadarBottom = 0.34f; // where the controls card starts: under a default-scale minimap
constexpr float kBottomHudClear = 0.14f; // reserve bottom band for CS2 health / demo bar when shown

const char* ModeName(MV::Mode m) {
	switch (m) {
	case MV::Mode::FreeCam: return T("Free cam");
	case MV::Mode::Chase: return T("Chase cam");
	default: return T("First person");
	}
}

// The director card's rows, so the width, the height and the drawing agree.
struct DirectorText {
	const char* mode;
	const char* state;
	const char* speed;
	const char* pos;
	const char* ang;
	const char* fov;
	const char* tt;
	const char* weapon;
	const char* warn;
};

DirectorText Texts(PanelCtx& c) {
	const MV& m = c.m.hud.movie;
	const ShellModel& sh = c.m.shell;
	DirectorText t;
	t.mode = ModeName(m.mode);
	t.state = m.playing ? (m.paused ? T("Paused") : T("Playing")) : T("No demo");
	t.speed = Fmt("%.1fx", m.speed);
	t.pos = Fmt("%.1f, %.1f, %.1f", sh.camX, sh.camY, sh.camZ);
	t.ang = Fmt("%.1f, %.1f, %.1f", sh.camPitch, sh.camYaw, sh.camRoll);
	t.fov = Fmt("%.1f\xC2\xB0", sh.camFov);
	t.tt = Fmt("%s  \xC2\xB7  %s", m.haveTick ? Fmt("%d", m.tick) : "-", m.haveTime ? Fmt("%.1fs", m.time) : "-");
	t.weapon = m.mesh.ok ? (m.mesh.weapon.empty() ? "-" : m.mesh.weapon.c_str())
		: (m.mesh.reason.empty() ? "-" : Fmt("(%s)", m.mesh.reason.c_str()));
	t.warn = (m.mesh.ok && !m.mesh.vmFound) ? T("First-person gun not found") : nullptr;
	return t;
}

float CaptionRowH() { return LineH(FontRole::Caption) + S(7.0f); }

float BadgeW() { return std::max(S(18.0f), TextSize(FontRole::SmallStrong, "0").x + S(12.0f)); }

// Size width from worst-case representative tabular values & all localized state labels so live
// camera coordinates and ticking clocks never wobble the right-aligned card horizontally.
void DirectorSize(PanelCtx& c, const Rect& safe, const DirectorText& t, float& w, float& h) {
	const MV& m = c.m.hud.movie;
	const float pad = S(kPad);
	const float iconPad = S(16.0f);
	float need = S(244.0f);
	need = std::max(need, CaptionWidth(T("MOVIE DIRECTOR")) + pad * 2.0f);
	for (MV::Mode mm : { MV::Mode::FirstPerson, MV::Mode::Chase, MV::Mode::FreeCam })
		need = std::max(need, KvWidth(T("Mode"), ModeName(mm)) + iconPad + pad * 2.0f);
	for (const char* st : { T("Playing"), T("Paused"), T("No demo") })
		need = std::max(need, KvWidth(T("Playback"), st) + iconPad + pad * 2.0f);
	need = std::max(need, KvWidth(T("Cam speed"), "20.0x") + pad * 2.0f);
	need = std::max(need, KvWidth(T("Pos"), "-9999.9, -9999.9, -9999.9") + pad * 2.0f);
	need = std::max(need, KvWidth(T("Ang"), "-180.0, -180.0, -180.0") + pad * 2.0f);
	need = std::max(need, KvWidth(T("FOV"), "179.9\xC2\xB0") + pad * 2.0f);
	need = std::max(need, KvWidth(T("Tick / Time"), "999999  \xC2\xB7  9999.9s") + pad * 2.0f);
	float body = S(11.0f) + LineH(FontRole::Caption) + S(11.0f)   // title
		+ S(10.0f) + S(kKvH) * 3.0f + S(10.0f)                    // primary status
		+ S(10.0f) + CaptionRowH() + S(kKvH) * 4.0f + S(10.0f);   // camera telemetry
	if (m.meshDebug) {
		need = std::max(need, KvWidth(T("Weapon"), "weapon_ak47") + pad * 2.0f);
		const float badges = (BadgeW() + S(5.0f)) * 3.0f;
		need = std::max(need, TextSize(FontRole::Body, T("World")).x + S(16.0f) + badges + pad * 2.0f);
		need = std::max(need, TextSize(FontRole::Body, T("FP")).x + S(16.0f) + badges + pad * 2.0f);
		if (t.warn) need = std::max(need, S(16.0f) + TextSize(FontRole::BodyBold, t.warn).x + pad * 2.0f);
		body += S(10.0f) + CaptionRowH() + S(kKvH) * 3.0f + (t.warn ? S(kKvH) : 0.0f) + S(10.0f);
	}
	const float maxW = std::max(S(244.0f), safe.W() * 0.40f);
	w = std::ceil(std::min(need, maxW));
	h = std::ceil(body);
}

Rect DirectorCardBounds(PanelCtx& c, const Rect& game, const DirectorText& t) {
	const Rect safe = HudSafeRect(game);
	float w = 0.0f, h = 0.0f;
	DirectorSize(c, safe, t, w, h);
	const bool cs2HudOn = c.m.shell.gameUi != ShellModel::GameUi::Hidden;
	const float wantY = cs2HudOn
		? std::max(safe.min.y, std::floor(game.min.y + game.H() * kKillfeedClear))
		: safe.min.y;
	const float bottomLimit = cs2HudOn
		? std::min(safe.max.y, std::floor(game.max.y - std::max(S(96.0f), game.H() * kBottomHudClear)))
		: safe.max.y;
	const float y = std::max(safe.min.y, std::min(wantY, bottomLimit - h));
	const float x = std::max(safe.min.x, std::floor(safe.max.x - w));
	return Rect::XYWH(x, y, w, h);
}

// The CONTROLS card's rows: up to two paired keycaps and what they do. Split into two proximity
// chunks (View/Playback vs Camera Path Keys) at kControlSplit.
struct Control {
	const char* key1;
	const char* key2; // optional second paired keycap (Skip 5s: back / forward)
	const char* desc;
};
constexpr int kControlSplit = 5;

int Controls(PanelCtx& c, Control* out) {
	const MV& m = c.m.hud.movie;
	int n = 0;
	// Group 1: View & Playback
	out[n++] = { m.keyHide.c_str(), nullptr, T("Blackout") };
	out[n++] = { T("Scroll"), nullptr, T("First person / Chase / Free cam") };
	out[n++] = { T("Hold click"), nullptr, T("Look around (Chase, Free cam)") };
	out[n++] = { m.keyBack.c_str(), m.keyForward.c_str(), T("Skip 5s") };
	out[n++] = { m.keyXray.c_str(), nullptr, T("X-ray on / off") };
	// Group 2: Camera Path Keys
	out[n++] = { m.keyPlace.c_str(), nullptr, T("Place a camera key") };
	out[n++] = { m.keyPlay.c_str(), nullptr, T("Play / stop camera path") };
	out[n++] = { m.keyDelete.c_str(), nullptr, T("Delete camera key (aim at it)") };
	out[n++] = { m.keyEdit.c_str(), nullptr, T("Edit camera key (aim at it)") };
	return n;
}

float ControlKeyWidth(const Control& r) {
	if (!r.key2 || !*r.key2) return HudKeycapWidth(r.key1);
	return HudKeycapWidth(r.key1) + S(4.0f) + HudKeycapWidth(r.key2);
}

// Three mesh-group badges; bit i of mask lights badge i. known false greys the row out.
void MeshBadges(ImDrawList* dl, const Rect& row, uint64_t mask, bool known) {
	const float bw = BadgeW(), bh = S(18.0f), gap = S(5.0f);
	float x = row.max.x - (bw * 3.0f + gap * 2.0f);
	const float y = row.Center().y - bh * 0.5f;
	for (int i = 0; i < 3; ++i) {
		const bool on = known && (mask & (1ull << i)) != 0;
		const Rect b = Rect::XYWH(x, y, bw, bh);
		dl->AddRectFilled(b.min, b.max, on ? Ink::Ok : HudSurface().keycap, S(4.0f));
		if (!on) dl->AddRect(b.min, b.max, HudSurface().fieldLine, S(4.0f), 0, 1.0f);
		TextIn(dl, FontRole::SmallStrong, b, on ? Ink::OnFill : Ink::Body, Fmt("%d", i), 0.5f);
		x += bw + gap;
	}
}

class MovieHudImpl : public Hud {
public:
	const char* Key() const override { return "movie"; }

	bool Visible(PanelCtx& c) override { return Shown(c); }
	bool Interactive(PanelCtx& c) override { return Shown(c) && !MarkerModalUp(c); }

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		ImDrawList* dl = HudBackground();
		Director(c, game, dl);
		ControlsCard(c, game);
	}

	static bool Shown(PanelCtx& c) { return c.m.shell.demoPlaying && c.m.hud.movie.shown && !c.ui.open; }
	static bool MarkerModalUp(PanelCtx& c) {
		return c.m.hud.marker.mode == HudModel::Marker::Mode::Editing && c.m.hud.marker.menuOpen;
	}

private:
	bool m_controlsOpen = false; // automatically hidden/collapsed first until clicked to expand
	void Director(PanelCtx& c, const Rect& game, ImDrawList* dl) {
		const MV& m = c.m.hud.movie;
		const DirectorText t = Texts(c);
		const Rect card = DirectorCardBounds(c, game, t);
		GlassCard(dl, card);
		const float pad = S(kPad);
		const float x0 = card.min.x + pad, x1 = card.max.x - pad;
		float y = card.min.y + S(11.0f);
		Caption(dl, ImVec2(x0, y), Acc().base, T("MOVIE DIRECTOR"));
		y += LineH(FontRole::Caption) + S(11.0f);
		CardRule(dl, card, y);

		const auto kv = [&](const char* label, const char* value, ImU32 color) {
			KvRow(dl, Rect(x0, y, x1, y + S(kKvH)), label, value, color);
			y += S(kKvH);
		};
		// Primary status block: non-color-only state cues (dot/icon + label) lead the card.
		y += S(10.0f);
		{
			const Rect row(x0, y, x1, y + S(kKvH));
			TextIn(dl, FontRole::Body, row, Ink::Soft, T("Mode"), 0.0f);
			const float vw = TextSize(FontRole::Num, t.mode).x;
			if (m.ownFreeCam)
				dl->AddCircleFilled(ImVec2(x1 - vw - S(9.0f), row.Center().y), S(3.5f), Acc().base);
			TextIn(dl, FontRole::Num, row, m.ownFreeCam ? Acc().base : Ink::Strong, t.mode, 1.0f);
			y += S(kKvH);
		}
		{
			const Rect row(x0, y, x1, y + S(kKvH));
			TextIn(dl, FontRole::Body, row, Ink::Soft, T("Playback"), 0.0f);
			const float vw = TextSize(FontRole::Num, t.state).x;
			const ImVec2 ic(x1 - vw - S(10.0f), row.Center().y);
			if (!m.playing)
				DrawIcon(dl, Icon::Circle, ic, S(10.0f), Ink::Muted);
			else if (m.paused)
				DrawIcon(dl, Icon::Pause, ic, S(11.0f), Acc().base);
			else
				DrawIcon(dl, Icon::Play, ic, S(11.0f), Ink::Ok);
			const ImU32 stCol = !m.playing ? Ink::Muted : (m.paused ? Acc().base : Ink::Ok);
			TextIn(dl, FontRole::Num, row, stCol, t.state, 1.0f);
			y += S(kKvH);
		}
		kv(T("Cam speed"), t.speed, Ink::Strong);
		y += S(10.0f);
		CardRule(dl, card, y);

		// Secondary camera telemetry block: calmer Ink::Body values so status leads the hierarchy.
		y += S(10.0f);
		Caption(dl, ImVec2(x0, y), Ink::Muted, T("CAMERA"));
		y += CaptionRowH();
		kv(T("Pos"), t.pos, Ink::Body);
		kv(T("Ang"), t.ang, Ink::Body);
		kv(T("FOV"), t.fov, Ink::Body);
		kv(T("Tick / Time"), t.tt, Ink::Body);
		y += S(10.0f);

		if (!m.meshDebug) return;
		CardRule(dl, card, y);
		y += S(10.0f);
		Caption(dl, ImVec2(x0, y), Ink::Muted, T("MESH"));
		y += CaptionRowH();
		{
			const Rect row(x0, y, x1, y + S(kKvH));
			const float lw = TextSize(FontRole::Body, T("Weapon")).x;
			char fit[96];
			const char* shown = Ellipsize(FontRole::Num, t.weapon, std::max(S(32.0f), (x1 - x0) - lw - S(16.0f)), fit, (int)sizeof(fit));
			TextIn(dl, FontRole::Body, row, Ink::Soft, T("Weapon"), 0.0f);
			TextIn(dl, FontRole::Num, row, Ink::Body, shown, 1.0f);
			y += S(kKvH);
		}
		Rect row(x0, y, x1, y + S(kKvH));
		TextIn(dl, FontRole::Body, row, Ink::Soft, T("World"), 0.0f);
		MeshBadges(dl, row, m.mesh.world, m.mesh.ok);
		y += S(kKvH);
		row = Rect(x0, y, x1, y + S(kKvH));
		TextIn(dl, FontRole::Body, row, Ink::Soft, T("FP"), 0.0f);
		MeshBadges(dl, row, m.mesh.vm, m.mesh.ok && m.mesh.vmFound);
		y += S(kKvH);
		if (t.warn) {
			const Rect wr(x0, y, x1, y + S(kKvH));
			DrawIcon(dl, Icon::Warning, ImVec2(x0 + S(6.0f), wr.Center().y), S(12.0f), Ink::Warn);
			TextIn(dl, FontRole::BodyBold, Rect(x0 + S(16.0f), wr.min.y, x1, wr.max.y), Ink::Warn, t.warn, 0.0f);
		}
	}

	void ControlsCard(PanelCtx& c, const Rect& game) {
		const Rect safe = HudSafeRect(game);
		const bool open = m_controlsOpen;
		const float pad = S(kPad);
		const float gutter = S(12.0f);
		const float chevSize = S(12.0f);
		const float chevGap = S(6.0f);
		const float capH = LineH(FontRole::Caption);
		const float headH = std::ceil(std::max(S(32.0f), S(10.0f) + capH + S(10.0f)));
		const float headerNeedW = pad + chevSize + chevGap + CaptionWidth(T("CONTROLS")) + pad;

		Control rows[12];
		int n = 0;
		float keyW = 0.0f, descW = 0.0f;
		float w = std::ceil(headerNeedW);
		float h = headH;
		float bodyPad = S(10.0f);
		float rowH = S(kKvH);
		const float groupGap = S(12.0f); // >= 2x proximity separation between View/Playback & Camera Path chunks
		const bool cs2HudOn = c.m.shell.gameUi != ShellModel::GameUi::Hidden;
		const float wantY = std::max(safe.min.y, std::floor(game.min.y + game.H() * kRadarBottom));
		const float bottomLimit = cs2HudOn
			? std::min(safe.max.y, std::floor(game.max.y - std::max(S(96.0f), game.H() * kBottomHudClear)))
			: safe.max.y;

		if (open) {
			n = Controls(c, rows);
			for (int i = 0; i < n; ++i) {
				keyW = std::max(keyW, ControlKeyWidth(rows[i]));
				descW = std::max(descW, TextSize(FontRole::Body, rows[i].desc).x);
			}
			w = std::max(S(232.0f), keyW + gutter + descW + pad * 2.0f);
			w = std::max(w, headerNeedW);
			w = std::ceil(std::min(w, std::max(S(220.0f), safe.W() * 0.42f)));

			h = headH + bodyPad + rowH * (float)n + groupGap + bodyPad;
			if (h > bottomLimit - safe.min.y && n > 0) {
				bodyPad = S(8.0f);
				rowH = std::max(LineH(FontRole::Body) + S(2.0f), (bottomLimit - safe.min.y - headH - bodyPad * 2.0f - groupGap) / (float)n);
				h = headH + bodyPad + rowH * (float)n + groupGap + bodyPad;
			}
			h = std::ceil(h);
		}

		const float x = safe.min.x;
		const float y = std::max(safe.min.y, std::min(wantY, bottomLimit - h));
		const Rect card = Rect::XYWH(x, y, w, h);

		// While MarkerHud's camera-key modal is open, paint passively on HudBackground() so its full-screen
		// scrim dims both MovieHud cards cleanly and owns all clicks.
		const bool passive = MarkerModalUp(c);
		bool hovered = false, held = false, pressed = false;
		float hot = 0.0f;
		ImDrawList* dl = nullptr;
		const Rect head(card.min.x, card.min.y, card.max.x, card.min.y + headH);
		if (passive) {
			dl = HudBackground();
			GlassCard(dl, card);
		} else {
			// Tight window over ONLY the controls pill/card so clicks anywhere else pass straight to CS2.
			ImGui::SetNextWindowPos(card.min);
			ImGui::SetNextWindowSize(ImVec2(std::max(1.0f, card.W()), std::max(1.0f, card.H())));
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
			ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
			const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground
				| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing
				| ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
			const bool shown = ImGui::Begin("##hud_movie_controls", nullptr, flags);
			ImGui::PopStyleVar(3);
			if (!shown) { ImGui::End(); return; }
			ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());

			const ImGuiID tid = ImGui::GetID("##controls.toggle");
			if (ImGui::ItemAdd(ImRect(head.min, head.max), tid))
				pressed = ImGui::ButtonBehavior(ImRect(head.min, head.max), tid, &hovered, &held);
			if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			hot = Tween(tid + 1, hovered ? 1.0f : 0.0f, Motion::Hover);

			dl = ImGui::GetWindowDrawList();
			// Widen clip rect to the game picture around GlassCard so its soft shadow & 1 px outer rim are not clipped.
			dl->PushClipRect(game.min, game.max, false);
			GlassCard(dl, card);
			dl->PopClipRect();
		}

		const float rad = S(HudSurface().panelRadius);
		const ImDrawFlags headCorners = open ? ImDrawFlags_RoundCornersTop : ImDrawFlags_RoundCornersAll;
		if (hot > 0.001f || held) {
			dl->AddRectFilled(head.min, head.max, Fade(Wash(held ? 0x22 : 0x16), held ? 1.0f : hot), rad, headCorners);
			if (!open) dl->AddRect(card.min, card.max, Fade(Acc().base, 0.55f * hot), rad, 0, 1.0f);
		}

		const float headCY = head.Center().y;
		DrawIcon(dl, open ? Icon::ChevronDown : Icon::ChevronRight,
			ImVec2(card.min.x + pad + chevSize * 0.5f, headCY), chevSize,
			Mix(open ? Acc().base : Ink::Soft, Acc().base, hot), kIconStrokeRegular);
		Caption(dl, ImVec2(card.min.x + pad + chevSize + chevGap, headCY - capH * 0.5f), Acc().base, T("CONTROLS"));

		if (open) {
			float cy = card.min.y + headH;
			CardRule(dl, card, cy);
			cy += bodyPad;

			const float keyRight = card.min.x + pad + keyW;
			const float descX = keyRight + gutter;
			const float descRight = card.max.x - pad;
			const float bh = std::min(rowH - S(3.0f), S(19.0f));
			for (int i = 0; i < n; ++i) {
				if (i == kControlSplit) {
					CardRule(dl, card, cy + groupGap * 0.5f);
					cy += groupGap;
				}
				const float by = cy + (rowH - bh) * 0.5f;
				// Right-align keycaps flush against the description rail so single-letter keys never leave a ragged hole.
				if (rows[i].key2 && *rows[i].key2) {
					const float w2 = HudKeycapWidth(rows[i].key2);
					const float w1 = HudKeycapWidth(rows[i].key1);
					HudKeycap(dl, Rect::XYWH(keyRight - w2, by, w2, bh), rows[i].key2);
					HudKeycap(dl, Rect::XYWH(keyRight - w2 - S(4.0f) - w1, by, w1, bh), rows[i].key1);
				} else {
					const float bw = HudKeycapWidth(rows[i].key1);
					HudKeycap(dl, Rect::XYWH(keyRight - bw, by, bw, bh), rows[i].key1);
				}
				dl->PushClipRect(ImVec2(descX, cy), ImVec2(descRight, cy + rowH), true);
				TextIn(dl, FontRole::Body, Rect(descX, cy, descRight, cy + rowH), Ink::Body, rows[i].desc, 0.0f);
				dl->PopClipRect();
				cy += rowH;
			}
		}

		if (!passive) ImGui::End();
		if (pressed) m_controlsOpen = !m_controlsOpen;
	}
};

} // namespace

bool DirectorCardRect(PanelCtx& c, const Rect& game, Rect& out) {
	if (!MovieHudImpl::Shown(c)) return false;
	const DirectorText t = Texts(c);
	out = DirectorCardBounds(c, game, t);
	return true;
}

Hud* MovieDirectorHud() {
	static MovieHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
