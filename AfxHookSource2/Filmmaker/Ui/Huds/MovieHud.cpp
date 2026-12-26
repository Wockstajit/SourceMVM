// The movie director HUD: the port of Panorama/MovieHudJs.h + MovieHud.cpp. Display only.
//
// Two cards over the game, where the old ones sat relative to CS2's own HUD:
//   MOVIE DIRECTOR  top right, its top level with CS2's team counter: the camera mode, playback and
//                   fly speed, the CAMERA readout (position, angles, FOV, tick and time), and while
//                   mvm_debug runs the MESH readout of the spectated weapon's mesh groups.
//   CONTROLS        top left, under the minimap: the director's keys, as the user bound them.
// The director card keeps the controls card's side inset on the right, so both sides match.
//
// F8 shows and hides both (`mirv_filmmaker hud`); the editor and a path preview that hides the HUD
// hide them too (HudModel::Movie::shown), and nothing draws while the UI is up.

#include "HudCommon.h"

#include "../UiShell.h"
#include "../UiText.h"

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

using MV = HudModel::Movie;

constexpr float kPad = 14.0f;       // card padding, 1080p px
constexpr float kKvH = 22.0f;       // a readout row
constexpr float kSide = 20.0f;      // both cards' inset from the side of the game picture
constexpr float kTop = 4.0f;        // the director card's top, level with CS2's team counter
constexpr float kRadarBottom = 0.34f; // where the controls card starts: under a default-scale minimap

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
	t.fov = Fmt("%.1f", sh.camFov);
	t.tt = Fmt("%s  \xC2\xB7  %s", m.haveTick ? Fmt("%d", m.tick) : "-", m.haveTime ? Fmt("%.1fs", m.time) : "-");
	t.weapon = m.mesh.ok ? (m.mesh.weapon.empty() ? "-" : m.mesh.weapon.c_str())
		: (m.mesh.reason.empty() ? "-" : Fmt("(%s)", m.mesh.reason.c_str()));
	t.warn = (m.mesh.ok && !m.mesh.vmFound) ? T("First-person gun not found") : nullptr;
	return t;
}

float CaptionRowH() { return LineH(FontRole::Caption) + S(7.0f); }

float BadgeW() { return std::max(S(18.0f), TextSize(FontRole::SmallStrong, "0").x + S(12.0f)); }

void DirectorSize(PanelCtx& c, const DirectorText& t, float& w, float& h) {
	const MV& m = c.m.hud.movie;
	const float pad = S(kPad);
	float need = S(240.0f);
	need = std::max(need, CaptionWidth(T("MOVIE DIRECTOR")) + pad * 2.0f);
	need = std::max(need, KvWidth(T("Mode"), t.mode) + pad * 2.0f);
	need = std::max(need, KvWidth(T("Playback"), t.state) + pad * 2.0f);
	need = std::max(need, KvWidth(T("Cam speed"), t.speed) + pad * 2.0f);
	need = std::max(need, KvWidth(T("Pos"), t.pos) + pad * 2.0f);
	need = std::max(need, KvWidth(T("Ang"), t.ang) + pad * 2.0f);
	need = std::max(need, KvWidth(T("FOV"), t.fov) + pad * 2.0f);
	need = std::max(need, KvWidth(T("Tick / Time"), t.tt) + pad * 2.0f);
	float body = S(11.0f) + LineH(FontRole::Caption) + S(11.0f)  // title
		+ S(8.0f) + S(kKvH) * 3.0f + S(8.0f)                    // status
		+ S(8.0f) + CaptionRowH() + S(kKvH) * 4.0f + S(8.0f);   // camera
	if (m.meshDebug) {
		need = std::max(need, KvWidth(T("Weapon"), t.weapon) + pad * 2.0f);
		const float badges = (BadgeW() + S(5.0f)) * 3.0f;
		need = std::max(need, TextSize(FontRole::Body, T("World")).x + S(16.0f) + badges + pad * 2.0f);
		need = std::max(need, TextSize(FontRole::Body, T("FP")).x + S(16.0f) + badges + pad * 2.0f);
		if (t.warn) need = std::max(need, TextSize(FontRole::BodyBold, t.warn).x + pad * 2.0f);
		body += S(8.0f) + CaptionRowH() + S(kKvH) * 3.0f + (t.warn ? S(kKvH) : 0.0f) + S(8.0f);
	}
	w = need;
	h = body;
}

// The CONTROLS card's rows: key, what it does.
struct Control { const char* key; const char* desc; };

int Controls(PanelCtx& c, Control* out) {
	const MV& m = c.m.hud.movie;
	int n = 0;
	out[n++] = { m.keyHide.c_str(), T("Blackout") };
	out[n++] = { T("Scroll"), T("First person / Chase / Free cam") };
	out[n++] = { T("Hold click"), T("Look around (Chase, Free cam)") };
	out[n++] = { Fmt("%s / %s", m.keyBack.c_str(), m.keyForward.c_str()), T("Skip 5s") };
	out[n++] = { m.keyXray.c_str(), T("X-ray on / off") };
	out[n++] = { m.keyPlace.c_str(), T("Place a camera key") };
	out[n++] = { m.keyPlay.c_str(), T("Play / stop camera path") };
	out[n++] = { m.keyDelete.c_str(), T("Delete camera key (aim at it)") };
	out[n++] = { m.keyEdit.c_str(), T("Edit camera key (aim at it)") };
	return n;
}

float KeyBadgeW(const char* key) { return std::max(S(46.0f), TextSize(FontRole::SmallStrong, key).x + S(14.0f)); }

void KeyBadge(ImDrawList* dl, const Rect& r, const char* key) {
	dl->AddRectFilled(r.min, r.max, HudSurface().keycap, S(4.0f));
	TextIn(dl, FontRole::SmallStrong, r, Ink::Body, key, 0.5f);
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
		TextIn(dl, FontRole::SmallStrong, b, on ? Ink::OnFill : Ink::Body, Fmt("%d", i), 0.5f);
		x += bw + gap;
	}
}

class MovieHudImpl : public Hud {
public:
	const char* Key() const override { return "movie"; }

	bool Visible(PanelCtx& c) override { return Shown(c); }

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		ImDrawList* dl = HudBackground();
		Director(c, game, dl);
		ControlsCard(c, game, dl);
	}

	static bool Shown(PanelCtx& c) { return c.m.shell.demoPlaying && c.m.hud.movie.shown && !c.ui.open; }

private:
	void Director(PanelCtx& c, const Rect& game, ImDrawList* dl) {
		const MV& m = c.m.hud.movie;
		const DirectorText t = Texts(c);
		float w = 0.0f, h = 0.0f;
		DirectorSize(c, t, w, h);
		const Rect card = Rect::XYWH(game.max.x - S(kSide) - w, game.min.y + S(kTop), w, h);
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
		y += S(8.0f);
		kv(T("Mode"), t.mode, m.ownFreeCam ? Acc().base : Ink::Strong);
		kv(T("Playback"), t.state, m.paused ? Acc().base : Ink::Strong);
		kv(T("Cam speed"), t.speed, Ink::Strong);
		y += S(8.0f);
		CardRule(dl, card, y);

		y += S(8.0f);
		Caption(dl, ImVec2(x0, y), Ink::Muted, T("CAMERA"));
		y += CaptionRowH();
		kv(T("Pos"), t.pos, Ink::Strong);
		kv(T("Ang"), t.ang, Ink::Strong);
		kv(T("FOV"), t.fov, Ink::Strong);
		kv(T("Tick / Time"), t.tt, Ink::Strong);
		y += S(8.0f);

		if (!m.meshDebug) return;
		CardRule(dl, card, y);
		y += S(8.0f);
		Caption(dl, ImVec2(x0, y), Ink::Muted, T("MESH"));
		y += CaptionRowH();
		kv(T("Weapon"), t.weapon, Ink::Strong);
		Rect row(x0, y, x1, y + S(kKvH));
		TextIn(dl, FontRole::Body, row, Ink::Soft, T("World"), 0.0f);
		MeshBadges(dl, row, m.mesh.world, m.mesh.ok);
		y += S(kKvH);
		row = Rect(x0, y, x1, y + S(kKvH));
		TextIn(dl, FontRole::Body, row, Ink::Soft, T("FP"), 0.0f);
		MeshBadges(dl, row, m.mesh.vm, m.mesh.ok && m.mesh.vmFound);
		y += S(kKvH);
		if (t.warn) TextIn(dl, FontRole::BodyBold, Rect(x0, y, x1, y + S(kKvH)), Ink::Muted, t.warn, 0.0f);
	}

	void ControlsCard(PanelCtx& c, const Rect& game, ImDrawList* dl) {
		Control rows[12];
		const int n = Controls(c, rows);
		const float pad = S(kPad);
		float keyW = 0.0f, descW = 0.0f;
		for (int i = 0; i < n; ++i) {
			keyW = std::max(keyW, KeyBadgeW(rows[i].key));
			descW = std::max(descW, TextSize(FontRole::Body, rows[i].desc).x);
		}
		float w = std::max(S(220.0f), keyW + S(9.0f) + descW + pad * 2.0f);
		w = std::max(w, CaptionWidth(T("CONTROLS")) + pad * 2.0f);
		const float h = S(11.0f) + LineH(FontRole::Caption) + S(11.0f) + S(8.0f) + S(kKvH) * (float)n + S(8.0f);
		const float x = game.min.x + S(kSide);
		const float y = std::floor(game.min.y + game.H() * kRadarBottom);
		const Rect card = Rect::XYWH(x, y, w, h);
		GlassCard(dl, card);
		float cy = card.min.y + S(11.0f);
		Caption(dl, ImVec2(card.min.x + pad, cy), Acc().base, T("CONTROLS"));
		cy += LineH(FontRole::Caption) + S(11.0f);
		CardRule(dl, card, cy);
		cy += S(8.0f);
		for (int i = 0; i < n; ++i) {
			const float bh = S(18.0f);
			const float by = cy + (S(kKvH) - bh) * 0.5f;
			const float bw = KeyBadgeW(rows[i].key);
			KeyBadge(dl, Rect::XYWH(card.min.x + pad, by, bw, bh), rows[i].key);
			TextIn(dl, FontRole::Body, Rect(card.min.x + pad + keyW + S(9.0f), cy, card.max.x - pad, cy + S(kKvH)), Ink::Soft,
				rows[i].desc, 0.0f);
			cy += S(kKvH);
		}
	}
};

} // namespace

bool DirectorCardRect(PanelCtx& c, const Rect& game, Rect& out) {
	if (!MovieHudImpl::Shown(c)) return false;
	const DirectorText t = Texts(c);
	float w = 0.0f, h = 0.0f;
	DirectorSize(c, t, w, h);
	out = Rect::XYWH(game.max.x - S(kSide) - w, game.min.y + S(kTop), w, h);
	return true;
}

Hud* MovieDirectorHud() {
	static MovieHudImpl s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
