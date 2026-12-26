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

void GlassCard(ImDrawList* dl, const Rect& r) {
	const Surface& s = HudSurface();
	FrostedPanel(dl, r, s, S(s.panelRadius));
}

float LineH(FontRole role) { return Font(role)->FontSize; }

namespace {

// Walks the wrapped lines of text in width w, calling fn(start, end, index) for each.
template <class Fn>
int ForEachLine(FontRole role, const char* text, float w, Fn fn) {
	if (!text || !*text) return 0;
	ImFont* f = Font(role);
	const char* p = text;
	const char* end = text + std::strlen(text);
	int lines = 0;
	while (p < end) {
		const char* nl = static_cast<const char*>(std::memchr(p, '\n', (size_t)(end - p)));
		const char* stop = nl ? nl : end;
		const char* wrap = f->CalcWordWrapPositionA(1.0f, p, stop, w);
		if (wrap == p) wrap = p + 1;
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
	const Rect want = r;
	for (int guard = 0; guard < 24; ++guard) {
		bool moved = false;
		for (const Rect& p : panels) {
			if (!Overlaps(r, p)) continue;
			const float dy = p.max.y + S(8.0f) - r.min.y;
			r.min.y += dy; r.max.y += dy;
			moved = true;
		}
		if (!moved) break;
	}
	if (r.max.y <= game.max.y) return r;
	// No room straight below in a small window: the free place nearest to where it was asked for, with an
	// edge against a panel. Never off the picture; with no free place at all, where it was asked for.
	const float w = want.W(), h = want.H(), gap = S(8.0f);
	std::vector<float> xs{ want.min.x }, ys{ want.min.y };
	for (const Rect& p : panels) {
		xs.push_back(p.min.x - gap - w);
		xs.push_back(p.max.x + gap);
		ys.push_back(p.max.y + gap);
	}
	Rect best = want;
	float bestD = -1.0f;
	for (const float y : ys) {
		if (y < want.min.y || y + h > game.max.y) continue;
		for (const float x : xs) {
			if (x < game.min.x || x + w > game.max.x) continue;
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
	for (int guard = 0; guard < 24; ++guard) {
		bool moved = false;
		for (const Rect& p : panels) {
			if (!Overlaps(r, p)) continue;
			const float dx = r.max.x - (p.min.x - S(8.0f));
			r.min.x -= dx; r.max.x -= dx;
			moved = true;
		}
		if (!moved || r.min.x < game.min.x) break;
	}
	return r;
}

void CardRule(ImDrawList* dl, const Rect& card, float y) {
	dl->AddLine(ImVec2(card.min.x + S(1.0f), y), ImVec2(card.max.x - S(1.0f), y), HudSurface().line, 1.0f);
}

} // namespace Ui
} // namespace Filmmaker
