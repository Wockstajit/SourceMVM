// The HUDs' shared card, scope and rows. See HudCommon.h.

#include "HudCommon.h"

#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Filmmaker {
namespace Ui {

HudScope::HudScope() : m_saved(CurrentScope()) {
	Scope s = m_saved;
	s.layout = Layout::Viewfinder;
	s.workspace = Workspace::Camera;
	SetScope(s);
}

HudScope::~HudScope() { SetScope(m_saved); }

void HudBackgroundMark(const ImDrawList*, const ImDrawCmd*) {}

ImDrawList* HudBackground() {
	ImDrawList* dl = ImGui::GetBackgroundDrawList();
	static int s_markedFrame = -1;
	if (s_markedFrame != ImGui::GetFrameCount()) {
		s_markedFrame = ImGui::GetFrameCount();
		dl->AddCallback(&HudBackgroundMark, nullptr);
	}
	return dl;
}

const Surface& HudSurface() { return SurfaceFor(Layout::Viewfinder); }

namespace {

void DrawHudChrome(ImDrawList* dl, const Rect& r, float radius, float spread, float alpha, ImU32 borderColor) {
	if (!r.Valid() || alpha <= 0.0f) return;
	const Surface& s = HudSurface();
	const bool hasBackdrop = BackdropAvailable();
	if (s.panelShadow) Shadow(dl, r, radius, S(spread), Fade(Tone::HudOutline, 0.42f * alpha));
	if (hasBackdrop && alpha >= 0.999f) BackdropFill(dl, r, s.backdropDim, radius);
	// When closed (!BackdropAvailable), use high-contrast dark scrim so sharp bright 3D world edges
	// (skies, flashbangs, fire) cannot bleed unblurred behind small HUD typography.
	const ImU32 fill = hasBackdrop ? Fade(s.panel, alpha) : Fade(Tone::HudScrim | IM_COL32_A_MASK, 0.92f * alpha);
	dl->AddRectFilled(r.min, r.max, fill, radius);
	// Dual contrast rim: 1 px dark outer rim separates the silhouette over bright skies/snow, while
	// the inner 1 px light/accent hairline + top specular rim define the edge over dark interiors.
	dl->AddRect(ImVec2(r.min.x - 1.0f, r.min.y - 1.0f), ImVec2(r.max.x + 1.0f, r.max.y + 1.0f),
		Fade(Tone::HudOutline, 0.72f * alpha), radius + 1.0f, 0, 1.0f);
	dl->AddRect(r.min, r.max, borderColor ? Fade(borderColor, alpha) : Fade(s.panelLine, alpha), radius, 0, 1.0f);
	if (!borderColor && r.W() > radius * 2.0f + 4.0f)
		dl->AddLine(ImVec2(r.min.x + radius, r.min.y + 1.0f), ImVec2(r.max.x - radius, r.min.y + 1.0f),
			Fade(s.topRim, alpha), 1.0f);
}

Rect s_markerBanner;
int s_markerBannerFrame = -100;

} // namespace

void GlassCard(ImDrawList* dl, const Rect& r, float alpha) {
	const Surface& s = HudSurface();
	DrawHudChrome(dl, r, S(s.panelRadius), 20.0f, alpha, 0);
}

void GlassPill(ImDrawList* dl, const Rect& r, float alpha, ImU32 accentBorder) {
	const Surface& s = HudSurface();
	DrawHudChrome(dl, r, S(s.controlRadius + 2.0f), 14.0f, alpha, accentBorder);
}

float HudKeycapWidth(const char* key) {
	return std::max(S(26.0f), TextSize(FontRole::SmallStrong, key).x + S(16.0f));
}

void HudKeycap(ImDrawList* dl, const Rect& r, const char* key, float alpha) {
	if (!r.Valid() || alpha <= 0.0f) return;
	const Surface& s = HudSurface();
	const float rad = S(s.keycapRadius);
	dl->AddRectFilled(r.min, r.max, Fade(s.keycap, alpha), rad);
	dl->AddRect(r.min, r.max, Fade(s.controlLine, 0.85f * alpha), rad, 0, 1.0f);
	TextIn(dl, FontRole::SmallStrong, r, Fade(Ink::Strong, alpha), key, 0.5f);
}

void HudProgressBar(ImDrawList* dl, const Rect& card, float fraction, ImU32 fillColor, float alpha) {
	if (!card.Valid() || alpha <= 0.0f) return;
	const float f = std::clamp(fraction, 0.0f, 1.0f);
	const float inset = std::min(S(8.0f), card.W() * 0.15f);
	const float h = std::max(2.0f, std::floor(S(2.0f) + 0.5f));
	const Rect track(card.min.x + inset, card.max.y - S(3.0f) - h, card.max.x - inset, card.max.y - S(3.0f));
	if (!track.Valid()) return;
	const float rad = h * 0.5f;
	dl->AddRectFilled(track.min, track.max, Fade(HudSurface().track, 0.75f * alpha), rad);
	if (f > 0.001f) {
		const float fw = std::max(h, track.W() * f);
		dl->AddRectFilled(track.min, ImVec2(std::min(track.max.x, track.min.x + fw), track.max.y),
			Fade(fillColor, alpha), rad);
	}
}

Rect HudSafeRect(const Rect& game, bool clampUltrawide) {
	if (!game.Valid()) return game;
	float x0 = game.min.x, x1 = game.max.x;
	if (clampUltrawide && game.H() > 0.0f) {
		const float maxW = game.H() * (21.0f / 9.0f);
		if (game.W() > maxW + 1.0f) {
			const float cx = game.Center().x;
			x0 = std::floor(cx - maxW * 0.5f);
			x1 = std::ceil(cx + maxW * 0.5f);
		}
	}
	const float spanW = x1 - x0;
	const float mx = std::min(spanW * 0.1f, std::clamp(std::floor(spanW * 0.015f), S(12.0f), S(36.0f)));
	const float my = std::min(game.H() * 0.1f, std::clamp(std::floor(game.H() * 0.02f), S(12.0f), S(28.0f)));
	return Rect(x0 + mx, game.min.y + my, x1 - mx, game.max.y - my);
}

void SetMarkerBannerRect(const Rect& r) {
	s_markerBanner = r;
	s_markerBannerFrame = ImGui::GetFrameCount();
}

bool MarkerBannerRect(Rect& out) {
	if (s_markerBannerFrame < ImGui::GetFrameCount() - 1) return false;
	out = s_markerBanner;
	return true;
}

float LineH(FontRole role) { return FontLineHeight(role); }

namespace {

// Walks the wrapped lines of text in width w, calling fn(start, end, index) for each.
template <class Fn>
int ForEachLine(FontRole role, const char* text, float w, Fn fn) {
	if (!text || !*text) return 0;
	ImFont* f = Font(role);
	const float ts = GlobalFonts().TextScale();
	const char* p = text;
	const char* end = text + std::strlen(text);
	int lines = 0;
	while (p < end) {
		const char* nl = static_cast<const char*>(std::memchr(p, '\n', (size_t)(end - p)));
		const char* stop = nl ? nl : end;
		const char* wrap = f->CalcWordWrapPositionA(ts, p, stop, w);
		if (wrap == p) {
			unsigned cp = 0;
			const int step = ImTextCharFromUtf8(&cp, p, stop);
			wrap = p + (step > 0 ? step : 1);
		}
		fn(p, wrap, lines);
		++lines;
		p = wrap;
		while (p < end && *p == ' ') ++p;
		if (p < end && *p == '\n') ++p;
	}
	return lines;
}

} // namespace

float WrapHeight(FontRole role, const char* text, float w, float lineGap) {
	const int lines = ForEachLine(role, text, w, [](const char*, const char*, int) {});
	if (!lines) return 0.0f;
	const float fs = LineH(role);
	return fs + (float)(lines - 1) * fs * lineGap;
}

void WrapDraw(ImDrawList* dl, FontRole role, ImVec2 pos, float w, ImU32 color, const char* text, float lineGap) {
	const float step = LineH(role) * lineGap;
	ForEachLine(role, text, w, [&](const char* a, const char* b, int i) {
		Text(dl, role, ImVec2(pos.x, pos.y + step * (float)i), color, a, b);
	});
}

void KvRow(ImDrawList* dl, const Rect& r, const char* label, const char* value, ImU32 valueColor, FontRole valueRole) {
	TextIn(dl, FontRole::Body, r, Ink::Soft, label, 0.0f);
	TextIn(dl, valueRole, r, valueColor, value, 1.0f);
}

float KvWidth(const char* label, const char* value, FontRole valueRole) {
	return TextSize(FontRole::Body, label).x + S(16.0f) + TextSize(valueRole, value).x;
}

namespace {

bool Overlaps(const Rect& a, const Rect& b) {
	return a.min.x < b.max.x && a.max.x > b.min.x && a.min.y < b.max.y && a.max.y > b.min.y;
}

// Clamps r inside bounds without resizing it (if wider/taller than bounds, anchors its top-left).
Rect ClampIn(Rect r, const Rect& bounds) {
	const float w = r.W(), h = r.H();
	float x = r.min.x, y = r.min.y;
	if (x + w > bounds.max.x) x = bounds.max.x - w;
	if (x < bounds.min.x) x = bounds.min.x;
	if (y + h > bounds.max.y) y = bounds.max.y - h;
	if (y < bounds.min.y) y = bounds.min.y;
	return Rect::XYWH(std::floor(x), std::floor(y), w, h);
}

// The panel windows begun this frame: top-level, shown, not a HUD's own and not the game view's.
template <class F>
void EachPanel(F&& f) {
	ImGuiContext& g = *GImGui;
	for (ImGuiWindow* w : g.Windows) {
		if (!w || !w->Active || w->Hidden || w->IsFallbackWindow) continue;
		if (w->Flags & (ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_ChildWindow)) continue;
		if (w->Name && (!std::strncmp(w->Name, "##hud_", 6) || !std::strncmp(w->Name, kGameViewWindow, sizeof(kGameViewWindow) - 1)))
			continue;
		const Rect r(w->Pos, ImVec2(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y));
		if (r.Valid()) f(r);
	}
}

// A section's overlay over the game picture (the Nodes graph, the bone picker, Look's scene): a window
// that lies almost wholly inside the game picture and covers more than a quarter of it. Viewfinder's
// cards are far smaller; Studio's columns and timeline lie outside its viewer.
bool IsOverlay(const Rect& r, const Rect& game) {
	const float ix = std::min(r.max.x, game.max.x) - std::max(r.min.x, game.min.x);
	const float iy = std::min(r.max.y, game.max.y) - std::max(r.min.y, game.min.y);
	if (ix <= 0.0f || iy <= 0.0f) return false;
	const float inside = ix * iy;
	return inside >= r.W() * r.H() * 0.9f && inside > std::max(1.0f, game.W() * game.H()) * 0.25f;
}

} // namespace

std::vector<Rect> PanelRects(const Rect& game) {
	std::vector<Rect> out;
	EachPanel([&](const Rect& r) {
		if (!IsOverlay(r, game)) out.push_back(r);
	});
	return out;
}

bool OverlayUp(const Rect& game) {
	bool up = false;
	EachPanel([&](const Rect& r) { up = up || IsOverlay(r, game); });
	return up;
}

Rect ClearDown(Rect r, const Rect& game, const std::vector<Rect>& panels) {
	const Rect safe = HudSafeRect(game, false);
	const Rect want = ClampIn(r, safe);
	r = want;
	const float gap = S(8.0f);
	for (int guard = 0; guard < 24; ++guard) {
		bool moved = false;
		for (const Rect& p : panels) {
			if (!Overlaps(r, p)) continue;
			const float dy = p.max.y + gap - r.min.y;
			r.min.y += dy; r.max.y += dy;
			moved = true;
		}
		if (!moved) break;
	}
	if (r.max.y <= safe.max.y) return r;
	// No room straight below in a small window: the free place nearest to where it was asked for,
	// checking below, above, left and right of blocking panels, strictly inside safe bounds.
	const float w = want.W(), h = want.H();
	std::vector<float> xs{ want.min.x }, ys{ want.min.y };
	for (const Rect& p : panels) {
		xs.push_back(p.min.x - gap - w);
		xs.push_back(p.max.x + gap);
		ys.push_back(p.max.y + gap);
		ys.push_back(p.min.y - gap - h);
	}
	Rect best = want;
	float bestD = -1.0f;
	for (const float y : ys) {
		if (y < safe.min.y || y + h > safe.max.y) continue;
		for (const float x : xs) {
			if (x < safe.min.x || x + w > safe.max.x) continue;
			const float d = std::fabs(x - want.min.x) + std::fabs(y - want.min.y);
			if (bestD >= 0.0f && d >= bestD) continue;
			const Rect at = Rect::XYWH(std::floor(x), std::floor(y), w, h);
			if (std::any_of(panels.begin(), panels.end(), [&](const Rect& p) { return Overlaps(at, p); })) continue;
			best = at;
			bestD = d;
		}
	}
	return best;
}

Rect ClearLeft(Rect r, const Rect& game, const std::vector<Rect>& panels) {
	const Rect safe = HudSafeRect(game, false);
	const Rect want = ClampIn(r, safe);
	r = want;
	const float gap = S(8.0f);
	for (int guard = 0; guard < 24; ++guard) {
		bool moved = false;
		for (const Rect& p : panels) {
			if (!Overlaps(r, p)) continue;
			const float dx = r.max.x - (p.min.x - gap);
			r.min.x -= dx; r.max.x -= dx;
			moved = true;
		}
		if (!moved || r.min.x < safe.min.x) break;
	}
	if (r.min.x >= safe.min.x) return r;
	// Stepping left ran off the safe edge: fall back to ClearDown inside safe bounds.
	return ClearDown(want, game, panels);
}

void CardRule(ImDrawList* dl, const Rect& card, float y) {
	dl->AddLine(ImVec2(card.min.x + S(1.0f), y), ImVec2(card.max.x - S(1.0f), y), HudSurface().line, 1.0f);
}

} // namespace Ui
} // namespace Filmmaker
