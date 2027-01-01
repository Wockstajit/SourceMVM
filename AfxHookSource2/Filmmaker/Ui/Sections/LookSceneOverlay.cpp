// Config › Look's scene cards over the game picture: the object markers, the hover outline, the
// selected prop's arrows and rings, a light's or mesh's move arrows, placing and the paint brush, the
// decal drags, and the MAP view. Port of Panorama/ConfigHudPropsGizmoJs.h,
// ConfigHudEnvironmentGizmoJs.h, the view half of ConfigHudDecalsJs.h and the map view of
// ConfigHudAltEnvironmentJs.h. Every console line is the one those scripts sent.
//
// The backend projects every point (SceneObjectsModel::Pt) as a fraction of the game picture, so
// they map straight onto the game rect. Engine-free.
//
// Input: while the view is interactive (SCENE OBJECTS on screen, or something the pointer started:
// placing, painting, a grab, a light being moved, a pending right-click menu) this opens its own
// window over the game rect, behind the Viewfinder cards, the way FollowPicker does. Otherwise it
// only draws the markers, on the background draw list, so the game keeps its clicks. The window is a
// kGameViewWindow: holding the right button on it still looks around (a short press is its click).
// Esc and leaving the section end what the view started (ViewEscape, ViewLeave).

#include "LookSceneUi.h"
#include "RenderCommon.h"

#include "../Huds/HudCommon.h"
#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace Filmmaker {
namespace Ui {
namespace LookSc {

namespace {

constexpr float kMark = 26.0f;       // a marker's disc, 1080p px
constexpr float kPi = 3.14159265f;
const char* const kRingNames[3] = { "turn", "tilt", "roll" };
const char* const kAxisNames[3] = { "x", "y", "z" };
const ImU32 kAxisColors[3] = { kAxisX, kAxisY, kAxisZ };
// Turn about the vertical (blue, like Z), tilt about the side (green, Y), roll about forward (red, X).
const ImU32 kRingColors[3] = { Fade(kAxisZ, 0.87f), Fade(kAxisY, 0.87f), Fade(kAxisX, 0.87f) };

struct View {
	Rect game;
	ImVec2 P(const SO::Pt& p) const { return ImVec2(game.min.x + p.x * game.W(), game.min.y + p.y * game.H()); }
};

void Line(ImDrawList* dl, const View& v, const SO::Pt& a, const SO::Pt& b, ImU32 color, float th) {
	if (!a.visible || !b.visible) return;
	dl->AddLine(v.P(a), v.P(b), color, S(th));
}

// The 12 edges of a box given by its 8 corners (corner bits: x 1, y 2, z 4).
void Box(ImDrawList* dl, const View& v, const SO::Pt* bounds, ImU32 color, float th) {
	for (int corner = 0; corner < 8; ++corner)
		for (int bit = 1; bit <= 4; bit *= 2)
			if (!(corner & bit)) Line(dl, v, bounds[corner], bounds[corner | bit], color, th);
}

// A small arrowhead cone at tip along origin->tip, plus a dark outline for bright-sky readability.
void ArrowTip(ImDrawList* dl, const View& v, const SO::Pt& origin, const SO::Pt& tip, ImU32 color, float scale = 1.0f) {
	if (!origin.visible || !tip.visible) return;
	const ImVec2 o = v.P(origin), t = v.P(tip);
	const float dx = t.x - o.x, dy = t.y - o.y, len = std::sqrt(dx * dx + dy * dy);
	if (len < S(10.0f)) return;
	const float ux = dx / len, uy = dy / len, px = -uy, py = ux;
	const float ah = S(9.0f * scale), aw = S(4.5f * scale);
	const ImVec2 base(t.x - ux * ah, t.y - uy * ah);
	const ImVec2 a(t.x + ux * S(2.0f), t.y + uy * S(2.0f));
	const ImVec2 b(base.x + px * aw, base.y + py * aw);
	const ImVec2 c(base.x - px * aw, base.y - py * aw);
	dl->AddTriangleFilled(a, b, c, color);
	dl->AddTriangle(a, b, c, Tone::HudOutline, S(1.0f));
}

// The axis letter in a crisp dark scrim pill just past a handle's tip (readable on bright skies/snow).
void AxisTag(ImDrawList* dl, const View& v, const SO::Pt& origin, const SO::Pt& tip, const char* text, ImU32 color) {
	if (!tip.visible) return;
	const ImVec2 o = v.P(origin), t = v.P(tip);
	const float dx = t.x - o.x, dy = t.y - o.y, len = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
	const ImVec2 at(t.x + dx / len * S(16.0f), t.y + dy / len * S(16.0f));
	const ImVec2 sz = TextSize(FontRole::BodyBold, text);
	const float padX = S(5.0f), padY = S(2.0f);
	const Rect pill(at.x - sz.x * 0.5f - padX, at.y - sz.y * 0.5f - padY, at.x + sz.x * 0.5f + padX, at.y + sz.y * 0.5f + padY);
	dl->AddRectFilled(pill.min, pill.max, Tone::HudScrim, S(3.0f));
	dl->AddRect(pill.min, pill.max, Fade(color, 0.72f), S(3.0f), 0, 1.0f);
	TextIn(dl, FontRole::BodyBold, pill, color, text, 0.5f);
}

void DrawOriginDot(ImDrawList* dl, const View& v, const SO::Pt& origin) {
	if (!origin.visible) return;
	const ImVec2 o = v.P(origin);
	dl->AddCircleFilled(o, S(4.0f), Ink::Strong);
	dl->AddCircle(o, S(4.0f), Tone::HudOutline, 0, S(1.5f));
}

float SegDist(float px, float py, float dx, float dy) {
	const float len = dx * dx + dy * dy;
	const float t = len > 0.0f ? std::max(0.0f, std::min(1.0f, (px * dx + py * dy) / len)) : 0.0f;
	return std::sqrt((px - t * dx) * (px - t * dx) + (py - t * dy) * (py - t * dy));
}

// The arrow nearest (u, v) within reach, aspect-corrected: 0 x, 1 y, 2 z, -1 none.
int AxisHit(const SO::Gizmo& g, float u, float v, float aspect) {
	int best = -1;
	float reach = 0.025f;
	if (!g.valid || !g.origin.visible) return best;
	for (int i = 0; i < 3; ++i) {
		const SO::Pt& a = g.origin;
		const SO::Pt& b = g.axes[i];
		if (!b.visible) continue;
		const float dx = (b.x - a.x) * aspect, dy = b.y - a.y;
		if (dx * dx + dy * dy < 0.000025f) continue;
		const float d = SegDist((u - a.x) * aspect, v - a.y, dx, dy);
		if (d < reach) { reach = d; best = i; }
	}
	return best;
}

// The ring nearest (u, v) within reach: 0 turn, 1 tilt, 2 roll, -1 none.
int RingHit(const SO::Gizmo& g, float u, float v, float aspect) {
	int best = -1;
	float reach = 0.02f;
	for (int r = 0; r < 3; ++r) {
		const std::vector<SO::Pt>& ring = g.rings[r];
		for (size_t i = 0; i < ring.size(); ++i) {
			const SO::Pt& a = ring[i];
			const SO::Pt& b = ring[(i + 1) % ring.size()];
			if (!a.visible || !b.visible) continue;
			const float dx = (b.x - a.x) * aspect, dy = b.y - a.y;
			if (dx * dx + dy * dy < 0.0000001f) continue;
			const float d = SegDist((u - a.x) * aspect, v - a.y, dx, dy);
			if (d < reach) { reach = d; best = r; }
		}
	}
	return best;
}

// ---------------------------------------------------------------------------------------- markers

// The glyph for one kind, in the 26 px disc's own pixels (the Panorama glyphs, drawn as lines).
void Glyph(ImDrawList* dl, ImVec2 c, const std::string& kind, ImU32 color) {
	const auto P = [&](float x, float y) { return ImVec2(c.x + S(x - 13.0f), c.y + S(y - 13.0f)); };
	const auto L = [&](float x1, float y1, float x2, float y2, float th = 2.0f) { dl->AddLine(P(x1, y1), P(x2, y2), color, S(th)); };
	if (kind == "point") {
		dl->AddCircle(c, S(4.0f), color, 0, S(2.0f));
		for (int i = 0; i < 8; ++i) {
			const float a = (float)i * kPi / 4.0f, ca = std::cos(a), sa = std::sin(a);
			L(13 + ca * 7, 13 + sa * 7, 13 + ca * 10, 13 + sa * 10);
		}
	} else if (kind == "spot") {
		dl->AddCircle(P(13, 7), S(2.0f), color, 0, S(2.0f));
		L(13, 8, 7, 19); L(13, 8, 19, 19); L(7, 19, 19, 19);
	} else if (kind == "camera") {
		L(5, 9, 15, 9); L(5, 17, 15, 17); L(5, 9, 5, 17); L(15, 9, 15, 17);
		L(15, 11, 21, 8); L(15, 15, 21, 18); L(21, 8, 21, 18);
	} else if (kind == "effect") {
		L(13, 4, 16, 13); L(16, 13, 13, 22); L(13, 22, 10, 13); L(10, 13, 13, 4);
		L(4, 13, 8, 13); L(18, 13, 22, 13);
		L(6, 6, 8, 8, 1.5f); L(20, 6, 18, 8, 1.5f); L(6, 20, 8, 18, 1.5f); L(20, 20, 18, 18, 1.5f);
	} else if (kind == "area") {
		L(6, 7, 20, 7); L(6, 12, 20, 12); L(6, 6, 6, 13); L(20, 6, 20, 13);
		L(9, 15, 8, 20); L(13, 15, 13, 20); L(17, 15, 18, 20);
	} else {
		// An isometric cube: the outline, then the three edges meeting at the near corner.
		const float pts[6][2] = { { 13, 5 }, { 20, 9 }, { 20, 17 }, { 13, 21 }, { 6, 17 }, { 6, 9 } };
		for (int k = 0; k < 6; ++k) L(pts[k][0], pts[k][1], pts[(k + 1) % 6][0], pts[(k + 1) % 6][1], 1.5f);
		L(13, 13, 6, 9, 1.5f); L(13, 13, 20, 9, 1.5f); L(13, 13, 13, 21, 1.5f);
	}
}

const char* PlayTag(const std::string& play) {
	if (play == "kill") return T("ON KILL");
	if (play == "headshot") return T("ON HEADSHOT");
	if (play == "flashbang") return T("ON FLASHBANG");
	if (play == "hegrenade") return T("ON HE");
	if (play == "smoke") return T("ON SMOKE");
	if (play == "molotov") return T("ON MOLOTOV");
	if (play == "bomb") return T("ON BOMB");
	if (play == "marker") return T("ON MARKER");
	if (play == "tick") return T("AT TICK");
	return T("EFFECT");
}

const char* KindTag(const std::string& kind) {
	if (kind == "point") return T("POINT");
	if (kind == "spot") return T("SPOT");
	if (kind == "area") return T("AREA");
	if (kind == "mesh") return T("MESH");
	if (kind == "camera") return T("CAMERA");
	if (kind == "effect") return T("EFFECT");
	return T("LIGHT");
}

void Markers(ImDrawList* dl, const View& v, const SO& m, bool hoverShown) {
	for (const SO::Marker& mk : m.markers) {
		if (!mk.at.visible) continue;
		const bool mesh = mk.kind == "mesh";
		const bool hot = hoverShown && m.hover.valid && m.hover.name == mk.name && std::fabs(m.hover.at.x - mk.at.x) < 0.0001f
			&& std::fabs(m.hover.at.y - mk.at.y) < 0.0001f;
		const ImU32 color = mesh ? kKindMesh : Rgb(mk.color);
		const ImU32 accent = mk.accent ? Rgb(mk.accent) : 0;
		const ImVec2 c = v.P(mk.at);
		const float r = S(kMark * 0.5f);
		dl->AddCircleFilled(c, r, mk.selected ? Fade(Surf().controlHover, 0.95f) : Tone::Chip);
		dl->AddCircle(c, r, mk.selected ? Ink::Strong : hot ? Tone::Environment : accent ? accent : Wash(0x40), 0,
			S(mk.selected || hot || accent ? 2.0f : 1.0f));
		Glyph(dl, c, mk.kind, color);
		const std::string tag = mesh ? mk.name
			: mk.kind == "effect" && !mk.play.empty() ? std::string(mk.playing ? T("PLAYING") : PlayTag(mk.play))
			: std::string(KindTag(mk.kind));
		char buf[128];
		const char* shown = Ellipsize(FontRole::Tiny, tag.c_str(), S(160.0f), buf, sizeof(buf));
		const ImVec2 ts = TextSize(FontRole::Tiny, shown);
		const ImVec2 tp(c.x + r + S(4.0f), c.y - S(8.0f));
		dl->AddRectFilled(tp, ImVec2(tp.x + ts.x + S(8.0f), tp.y + ts.y + S(2.0f)), Tone::Chip, S(3.0f));
		Text(dl, FontRole::Tiny, ImVec2(tp.x + S(4.0f), tp.y + S(1.0f)), accent ? accent : Ink::Body, shown);
	}
}

void HoverTag(ImDrawList* dl, const View& v, const SO& m, ImVec2 mouse) {
	const SO::Hover& h = m.hover;
	if (!h.valid) return;
	if (h.hasBounds) Box(dl, v, h.bounds, Wash(0xcc), 2.0f);
	if (h.name.empty()) return;
	const std::string text = h.name + (h.kind.empty() ? std::string() : "   \xC2\xB7   " + h.kind);
	char buf[200];
	const char* shown = Ellipsize(FontRole::Body, text.c_str(), S(360.0f), buf, sizeof(buf));
	const ImVec2 ts = TextSize(FontRole::Body, shown);
	const float w = ts.x + S(16.0f), hh = ts.y + S(6.0f);
	const Rect lim = v.game.Inset(S(8.0f));
	float px = mouse.x + S(16.0f), py = mouse.y + S(18.0f);
	if (px + w > lim.max.x) px = std::max(lim.min.x, mouse.x - S(10.0f) - w);
	if (py + hh > lim.max.y) py = std::max(lim.min.y, mouse.y - S(10.0f) - hh);
	const Rect r(px, py, px + w, py + hh);
	dl->AddRectFilled(r.min, r.max, Tone::HudScrim, S(4.0f));
	dl->AddRect(r.min, r.max, Wash(0x36), S(4.0f));
	Text(dl, FontRole::Body, ImVec2(px + S(8.0f), py + S(3.0f)), Ink::Strong, shown);
}

// The hint at the top of the view, centred: whole sentences, so each translates. A long one wraps, because
// its end says how to stop (Esc). The floating layouts have the top bar and cards over the picture there,
// so it is narrower and takes the nearest free place.
void Hint(ImDrawList* dl, const View& v, const char* text) {
	if (!text || !*text) return;
	const bool floating = CurrentScope().layout != Layout::Studio;
	const float room = v.game.W() - S(68.0f), maxW = floating ? std::min(room, S(420.0f)) : room;
	const char* starts[6];
	const char* ends[6];
	const int lines = WrapLines(FontRole::Body, text, maxW, starts, ends, 6);
	float textW = 0.0f;
	for (int i = 0; i < lines; ++i) textW = std::max(textW, TextSize(FontRole::Body, starts[i], ends[i]).x);
	const float lh = LineH(FontRole::Body), w = textW + S(28.0f), h = lh * (float)lines + S(16.0f);
	Rect r = Rect::XYWH(v.game.Center().x - w * 0.5f, v.game.min.y + S(floating ? 150.0f : 24.0f), w, h);
	if (floating) r = ClearDown(r, v.game, PanelRects(v.game));
	dl->AddRectFilled(r.min, r.max, Tone::HudScrim, S(5.0f));
	dl->AddRect(r.min, r.max, Wash(0x28), S(5.0f), 0, 1.0f);
	for (int i = 0; i < lines; ++i) {
		const float lw = TextSize(FontRole::Body, starts[i], ends[i]).x;
		Text(dl, FontRole::Body, ImVec2(r.Center().x - lw * 0.5f, r.min.y + S(8.0f) + lh * (float)i), Ink::Strong, starts[i], ends[i]);
	}
}

const char* RingHint(int ring, bool snap) {
	if (ring == 0) return snap ? T("Turning in 15\xC2\xB0 steps   \xC2\xB7   Esc: put it back") : T("Turning   \xC2\xB7   Shift: 15\xC2\xB0 steps   \xC2\xB7   Esc: put it back");
	if (ring == 1) return snap ? T("Tilting in 15\xC2\xB0 steps   \xC2\xB7   Esc: put it back") : T("Tilting   \xC2\xB7   Shift: 15\xC2\xB0 steps   \xC2\xB7   Esc: put it back");
	return snap ? T("Rolling in 15\xC2\xB0 steps   \xC2\xB7   Esc: put it back") : T("Rolling   \xC2\xB7   Shift: 15\xC2\xB0 steps   \xC2\xB7   Esc: put it back");
}

int RingIndex(const std::string& grab) {
	for (int i = 0; i < 3; ++i)
		if (grab == kRingNames[i]) return i;
	return -1;
}

// Ends what the pointer started when the view stops taking it (the card closed, a menu opened).
void LetGo(PanelCtx& c) {
	State& s = St();
	if (s.hoverSent) { Props(c, "hoverat -1 -1"); s.hoverSent = false; }
	if (s.paintDown) { Props(c, "paint release"); s.paintDown = false; }
	if (s.grabbing) { Props(c, "release"); s.grabbing = false; }
	if (s.decalGrabbing) { Decal(c, "release"); s.decalGrabbing = false; }
	s.grabAxis = -1;
	s.menuPending = false;
}

// A right-click's pick lands a few states later: a changed selection is the answer at once, an
// unchanged one after 250 ms, and 600 ms of nothing (empty ground deselects) drops the menu.
void MenuPending(PanelCtx& c) {
	State& s = St();
	if (!s.menuPending) return;
	const SO& m = c.m.sceneObjects;
	const double age = ImGui::GetTime() - s.menuAt;
	std::string key;
	if (m.selectedProp && (m.selectedProp != s.menuWas || age >= 0.25)) key = "p" + std::to_string(m.selectedProp);
	else if (!m.selectedProp && m.selectedEnv && (m.selectedEnv != s.menuWasEnv || age >= 0.25)) key = "e" + std::to_string(m.selectedEnv);
	else if (age >= 0.6) s.menuPending = false;
	if (key.empty()) return;
	s.menuPending = false;
	const std::vector<Item> items = Items(m);
	if (const Item* it = FindItem(items, key)) {
		s.sel = it->key;
		OpenItemMenu(c, items, *it, s.menuPos);
	}
}

} // namespace

// ======================================================================================= objects

void ObjectsOverlay(PanelCtx& c, const Rect& game, bool interactive) {
	State& s = St();
	const SO& m = c.m.sceneObjects;
	if (!game.Valid()) return;
	View v{ game };
	ImGuiIO& io = ImGui::GetIO();
	MenuPending(c);

	if (!interactive) {
		LetGo(c);
		ImDrawList* bg = ImGui::GetBackgroundDrawList();
		bg->PushClipRect(game.min, game.max, true);
		Markers(bg, v, m, false);
		bg->PopClipRect();
		return;
	}

	const float w = game.W(), h = game.H();
	ImGui::SetNextWindowPos(game.min);
	ImGui::SetNextWindowSize(ImVec2(w, h));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus
		| ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
	// Holding the right button looks around through it (kGameViewWindow).
	char viewWin[64];
	std::snprintf(viewWin, sizeof(viewWin), "%s_lookscene", kGameViewWindow);
	const bool shown = ImGui::Begin(viewWin, nullptr, flags);
	ImGui::PopStyleVar(2);
	if (!shown) {
		ImGui::End();
		return;
	}
	if (CurrentScope().layout == Layout::Viewfinder) ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());
	ImGui::SetCursorScreenPos(game.min);
	ImGui::InvisibleButton("##view", ImVec2(w, h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
	const bool hovered = ImGui::IsItemHovered();
	ImDrawList* dl = ImGui::GetWindowDrawList();

	const float u = (io.MousePos.x - game.min.x) / w, vv = (io.MousePos.y - game.min.y) / h, aspect = w / h;
	const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
	const bool free = hovered && !popup;
	const bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
	const bool pressed = free && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
	const bool moved = std::fabs(u - s.lastU) + std::fabs(vv - s.lastV) > 0.0015f;
	const bool snap = io.KeyShift;
	const bool placing = m.placing, painting = m.brush.active;
	const SO::Gizmo& pg = m.propGizmo;
	const SO::Gizmo& eg = m.envGizmo;
	char uv[48];
	std::snprintf(uv, sizeof(uv), "%.4f %.4f", (double)u, (double)vv);
	const char* hint = nullptr;
	std::string hintBuf;

	// ---- DECALS & MEDIA owns the view while it shows: a press grabs the decal under the cursor.
	if (DecalsViewActive(c)) {
		if (s.hoverSent) { Props(c, "hoverat -1 -1"); s.hoverSent = false; }
		if (pressed) {
			Decal(c, "grab %s", uv);
			s.decalGrabbing = true;
			s.decalU = u; s.decalV = vv;
		} else if (s.decalGrabbing && down) {
			if (std::fabs(u - s.decalU) + std::fabs(vv - s.decalV) > 0.0015f) {
				Decal(c, "drag %s", uv);
				s.decalU = u; s.decalV = vv;
			}
		} else if (s.decalGrabbing && !down) {
			Decal(c, "release");
			s.decalGrabbing = false;
		}
		Markers(dl, v, m, false);
		if (moved) { s.lastU = u; s.lastV = vv; }
		ImGui::End();
		return;
	}

	// ---- a quick right-click: pick there, then open the picked object's menu once the pick lands.
	if (hovered && !popup && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] < S(6.0f) * S(6.0f)
		&& !placing && !painting && !s.grabbing) {
		Props(c, "pick %s", uv);
		s.menuPending = true;
		s.menuWas = m.selectedProp;
		s.menuWasEnv = m.selectedEnv;
		s.menuAt = ImGui::GetTime();
		s.menuPos = io.MousePos;
	}

	// ---- a light or mesh being moved owns the clicks: its arrows, or a click elsewhere picks again.
	if (m.editing) {
		if (s.hoverSent) { Props(c, "hoverat -1 -1"); s.hoverSent = false; }
		const int hit = free ? AxisHit(eg, u, vv, aspect) : -1;
		if (s.envDragLocal) {
			if (m.editDragging) s.envDragAck = true;
			if (m.editRevision > s.envDragRevision && !m.editDragging) { s.envDragLocal = false; s.grabAxis = -1; }
		}
		if (pressed && hit >= 0) {
			s.envDragLocal = true;
			s.envDragAck = false;
			s.envDragRevision = m.editRevision;
			s.grabAxis = hit;
			Env(c, "edit begin %s %.4f %.4f %.4f", kAxisNames[hit], (double)u, (double)vv, (double)aspect);
		} else if (pressed && !s.envDragLocal) {
			Props(c, "pick %s", uv);
		} else if (s.envDragLocal && down && s.envDragAck) {
			if (moved) Env(c, "edit drag %s", uv);
		} else if (s.envDragLocal && !down) {
			Env(c, "edit drag %s", uv);
			Env(c, "edit commit");
			s.envDragLocal = false;
			s.grabAxis = -1;
		}
		if (s.envDragLocal) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
		else if (hit >= 0) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		if (eg.valid) {
			if (eg.hasBounds) Box(dl, v, eg.bounds, kBoundsEnv, 1.0f);
			const int activeAxis = s.envDragLocal ? s.grabAxis : -1;
			for (int i = 0; i < 3; ++i) {
				const bool dimmed = activeAxis >= 0 && activeAxis != i;
				const bool hot = activeAxis == i || (activeAxis < 0 && hit == i);
				const ImU32 col = dimmed ? Fade(kAxisColors[i], 0.35f) : kAxisColors[i];
				Line(dl, v, eg.origin, eg.axes[i], col, hot ? 5.0f : (dimmed ? 2.0f : 3.0f));
				ArrowTip(dl, v, eg.origin, eg.axes[i], col, hot ? 1.15f : 0.95f);
				if (!dimmed) AxisTag(dl, v, eg.origin, eg.axes[i], i == 0 ? "X" : i == 1 ? "Y" : "Z", col);
			}
			DrawOriginDot(dl, v, eg.origin);
		}
		Markers(dl, v, m, false);
		Hint(dl, v, T("Drag an arrow to move   \xC2\xB7   release to keep   \xC2\xB7   Esc: cancel   \xC2\xB7   click elsewhere to deselect"));
		if (moved) { s.lastU = u; s.lastV = vv; }
		ImGui::End();
		return;
	}
	s.envDragLocal = false;

	// ---- hover: what a click here would pick, asked for as the cursor moves.
	const bool hovering = free && !down && !placing && !painting && !s.grabbing;
	if (hovering && (moved || !s.hoverSent)) { Props(c, "hoverat %s", uv); s.hoverSent = true; }
	else if (!hovering && s.hoverSent) { Props(c, "hoverat -1 -1"); s.hoverSent = false; }

	int axis = -1, ring = -1;
	const bool selected = m.selectedProp != 0;
	const bool moving = s.grabbing && selected && !m.grab.empty();
	if (painting) {
		const bool erasing = snap || m.brush.erasing;
		hintBuf = erasing
			? TF("Erasing {0}   \xC2\xB7   hold the mouse   \xC2\xB7   Shift: erase   \xC2\xB7   hold right-click: look around   \xC2\xB7   Esc: done", m.brush.name.c_str())
			: TF("Painting {0}   \xC2\xB7   hold the mouse   \xC2\xB7   Shift: erase   \xC2\xB7   hold right-click: look around   \xC2\xB7   Esc: done", m.brush.name.c_str());
		hint = hintBuf.c_str();
		if (free && down) { Props(c, "paint %s %s", erasing ? "erase" : "stroke", uv); s.paintDown = true; }
		else if (free && moved) Props(c, "paint hover %s", uv);
		if (!down && s.paintDown) { Props(c, "paint release"); s.paintDown = false; }
	} else if (placing) {
		if (!m.placingName.empty()) {
			hintBuf = TF("Click to drop {0}   \xC2\xB7   hold right-click: look around   \xC2\xB7   Esc: cancel", m.placingName.c_str());
			hint = hintBuf.c_str();
		} else hint = T("Click to drop it   \xC2\xB7   hold right-click: look around   \xC2\xB7   Esc: cancel");
		if (free && moved) Props(c, "hover %s", uv);
		if (pressed) Props(c, "drop");
	} else {
		const int grabbed = RingIndex(m.grab);
		// Keep the 3D viewport unobstructed while idle; only display Hint during active drag/place/paint tools.
		hint = moving ? (grabbed >= 0 ? RingHint(grabbed, snap)
				: m.grab == "move" ? T("Moving over the ground   \xC2\xB7   Esc: put it back")
				: snap ? T("Moving on the floor   \xC2\xB7   Esc: put it back") : T("Moving   \xC2\xB7   Shift: snap to the floor   \xC2\xB7   Esc: put it back"))
			: nullptr;
		if (!s.grabbing && free && pg.valid && selected) {
			axis = AxisHit(pg, u, vv, aspect);
			ring = axis < 0 ? RingHit(pg, u, vv, aspect) : -1;
		}
		// An Event FX icon: a click on it selects that entry and shows the Event FX card.
		const SO::Marker* evHit = nullptr;
		if (pressed && axis < 0 && ring < 0) {
			const float reach = S(kMark * 0.5f + 4.0f);
			for (const SO::Marker& mk : m.markers) {
				if (!mk.eventFx || !mk.at.visible) continue;
				const float dx = (mk.at.x - u) * w, dy = (mk.at.y - vv) * h;
				if (dx * dx + dy * dy <= reach * reach) evHit = &mk;
			}
		}
		if (evHit) {
			c.act.Run("mirv_filmmaker eventfx select %d", evHit->eventFx);
			OpenLookCard(c, LookCard::EventFx);
		} else if (pressed) {
			if (axis >= 0 || ring >= 0) {
				Props(c, "grab %d %s %s", m.selectedProp, ring >= 0 ? kRingNames[ring] : kAxisNames[axis], uv);
				s.grabAxis = ring >= 0 ? -1 : axis;
			}
			// A click on an asset picks it AND grabs it: dragging slides it over whatever is under the
			// cursor. A light, a mesh or empty ground just picks.
			else { Props(c, "pickgrab %s", uv); s.grabAxis = -1; }
			s.grabbing = true;
		} else if (s.grabbing && down && (moved || snap != s.lastSnap)) {
			Props(c, "drag %s%s", uv, snap ? " 1" : "");
		} else if (s.grabbing && !down) {
			Props(c, "drag %s%s", uv, snap ? " 1" : "");
			Props(c, "release");
			s.grabbing = false;
			s.grabAxis = -1;
		}
		if (moving) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
		else if (axis >= 0 || ring >= 0) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	}
	if (moved) { s.lastU = u; s.lastV = vv; }
	s.lastSnap = snap;
	// Esc (handled by the backend) ends a grab; the state then reports none.
	if (s.grabbing && m.grab.empty() && !down) { s.grabbing = false; s.grabAxis = -1; }

	// ---- drawing
	Markers(dl, v, m, s.hoverSent);
	if (s.hoverSent) HoverTag(dl, v, m, io.MousePos);
	if (pg.valid && pg.hasBounds) Box(dl, v, pg.bounds, placing ? kPlaceBox : kBoundsBox, placing ? 2.0f : 1.0f);
	if (painting) {
		const ImU32 bc = (snap || m.brush.erasing) ? kBrushErase : kBrushPaint;
		const std::vector<SO::Pt>& ring2 = m.brush.ring;
		for (size_t i = 0; i < ring2.size(); ++i) Line(dl, v, ring2[i], ring2[(i + 1) % ring2.size()], bc, 2.0f);
		if (!snap)
			for (size_t i = 0; i < m.brush.dots.size() && i < 6; ++i) {
				const SO::Pt& d = m.brush.dots[i];
				if (!d.visible) continue;
				dl->AddCircleFilled(v.P(d), S(4.5f), kBrushPaint);
				dl->AddCircle(v.P(d), S(4.5f), Ink::OnFill, 0, S(1.0f));
			}
	}
	if (!placing && pg.valid) {
		const int grabbedRing = RingIndex(m.grab);
		const int activeAxis = (moving && grabbedRing < 0) ? s.grabAxis : -1;
		for (int rn = 0; rn < 3; ++rn) {
			// While one ring or axis is dragged the others step back, so the one in use is unmistakable.
			if (grabbedRing >= 0 && grabbedRing != rn) continue;
			if (activeAxis >= 0) continue;
			const bool hot = ring == rn || grabbedRing == rn;
			const std::vector<SO::Pt>& rp = pg.rings[rn];
			for (size_t i = 0; i < rp.size(); ++i) Line(dl, v, rp[i], rp[(i + 1) % rp.size()], kRingColors[rn], hot ? 4.0f : 2.0f);
		}
		if (grabbedRing < 0) {
			for (int i = 0; i < 3; ++i) {
				const bool dimmed = activeAxis >= 0 && activeAxis != i;
				const bool hot = activeAxis == i || (activeAxis < 0 && axis == i);
				const ImU32 col = dimmed ? Fade(kAxisColors[i], 0.35f) : kAxisColors[i];
				Line(dl, v, pg.origin, pg.axes[i], col, hot ? 5.0f : (dimmed ? 2.0f : 3.0f));
				ArrowTip(dl, v, pg.origin, pg.axes[i], col, hot ? 1.15f : 0.95f);
				if (!dimmed) AxisTag(dl, v, pg.origin, pg.axes[i], i == 0 ? "X" : i == 1 ? "Y" : "Z", col);
			}
			DrawOriginDot(dl, v, pg.origin);
		}
	}
	Hint(dl, v, hint);
	ImGui::End();
}

// ======================================================================================= map view

namespace {

struct Frame {
	bool ok = false;
	float x0 = 0, y1 = 0, k = 1, fit = 1;
	Rect canvas;
	ImVec2 ToCanvas(float x, float y) const { return ImVec2(canvas.min.x + (x - x0) * k + St().mvPanX, canvas.min.y + (y1 - y) * k + St().mvPanY); }
};

ImVec2 Rot(float x, float y, float deg) {
	const float r = deg * kPi / 180.0f, cs = std::cos(r), sn = std::sin(r);
	return ImVec2(cs * x - sn * y, sn * x + cs * y);
}

ImVec2 DemoToMap(const float* d, float x, float y) {
	const ImVec2 r = Rot(x, y, d[3]);
	return ImVec2(r.x + d[0], r.y + d[1]);
}

// The pivot keeps its place on the map while the demo turns (AltEnvironmentMath.h RotateAbout).
void RotateAbout(const float* base, float px, float py, float deg, float* out) {
	const ImVec2 anchored = DemoToMap(base, px, py);
	float yaw = base[3] + deg;
	yaw = std::isfinite(yaw) ? std::fmod(yaw, 360.0f) : 0.0f;
	if (yaw <= -180.0f) yaw += 360.0f;
	if (yaw > 180.0f) yaw -= 360.0f;
	const ImVec2 turned = Rot(px, py, yaw);
	out[0] = anchored.x - turned.x;
	out[1] = anchored.y - turned.y;
	out[2] = base[2];
	out[3] = yaw;
}

Frame Fit(const SO::AltEnv& a, const Rect& canvas) {
	State& s = St();
	Frame f;
	f.canvas = canvas;
	const SO::MapPic& pic = a.mapPic.valid ? a.mapPic : a.demoPic;
	if (!pic.valid || pic.w <= 0.0f || pic.h <= 0.0f) return f;
	char key[160];
	std::snprintf(key, sizeof(key), "%u|%u|%.0fx%.0f|%.1f %.1f %.1f %.1f", a.mapPic.version, a.demoPic.version, canvas.W(), canvas.H(),
		(double)pic.x0, (double)pic.y0, (double)pic.w, (double)pic.h);
	if (s.mvKey != key) { s.mvKey = key; s.mvZoom = 1.0f; s.mvPanX = 0.0f; s.mvPanY = 0.0f; }
	const float cw = canvas.W(), ch = canvas.H();
	f.fit = std::min(cw / pic.w, ch / pic.h) * 0.94f;
	f.x0 = pic.x0 - (cw / f.fit - pic.w) * 0.5f;
	f.y1 = pic.y0 + pic.h + (ch / f.fit - pic.h) * 0.5f;
	f.k = f.fit * s.mvZoom;
	f.ok = true;
	return f;
}

// Zoom about a canvas point: the map point under it stays under it.
void ZoomAt(Frame& f, float cx, float cy, float factor) {
	State& s = St();
	const float atx = f.x0 + (cx - s.mvPanX) / f.k, aty = f.y1 - (cy - s.mvPanY) / f.k;
	const float z = std::max(1.0f, std::min(16.0f, s.mvZoom * factor));
	if (z == s.mvZoom) return;
	s.mvZoom = z;
	f.k = f.fit * z;
	s.mvPanX = z == 1.0f ? 0.0f : cx - (atx - f.x0) * f.k;
	s.mvPanY = z == 1.0f ? 0.0f : cy - (f.y1 - aty) * f.k;
}

std::string MapSub(const SO::MapEntry& e, const std::string& sort) {
	std::string sub = e.tiny ? TF("{0} \xC2\xB7 a placeholder, not a playable map", e.map.c_str()) : e.map;
	if (!e.tiny && sort == "alike" && e.alike >= 50) {
		const std::string pct = std::to_string(e.alike);
		sub = e.layout >= 0 && e.layout >= e.alike ? TF("{0} \xC2\xB7 layout {1}% alike", sub.c_str(), pct.c_str())
			: TF("{0} \xC2\xB7 {1}% alike", sub.c_str(), pct.c_str());
	}
	else if (!e.tiny && sort == "recent" && e.added > 0) {
		const std::time_t t = (std::time_t)e.added;
		char date[16] = "";
		if (const std::tm* tm = std::localtime(&t)) std::strftime(date, sizeof(date), "%Y-%m-%d", tm);
		sub = TF("{0} \xC2\xB7 added {1}", sub.c_str(), date);
	}
	return sub;
}

void MapList(PanelCtx& c, const SO::AltEnv& a, const Rect& area) {
	State& s = St();
	ImDrawList* dl = ImGui::GetWindowDrawList();
	Column col(Rect(area.min.x, area.min.y + S(8.0f), area.max.x, area.max.y), 0.0f, 8.0f);
	{
		const char* tabs[3] = { T("ALL"), T("WORKSHOP"), T("INSTALLED") };
		int k = s.mvKind;
		if (Segmented("kind", col.Row(Metric::SegH), tabs, 3, k)) { s.mvKind = k; s.mvPage = 0; }
	}
	{
		// The search C++ holds (it outlives a rebuild of the view) shows in the field.
		const Rect r = col.Row(32.0f);
		ImGui::PushID("mvq");
		const bool active = ImGui::GetActiveID() == ImGui::GetID("##q");
		ImGui::PopID();
		if (!active && a.listQuery != s.mvQuerySeen) {
			s.mvQuerySeen = a.listQuery;
			std::snprintf(s.mvQuery, sizeof(s.mvQuery), "%s", a.listQuery.c_str());
		}
		if (SearchField("mvq", r, s.mvQuery, 41, T("Search maps by name"), nullptr)) {
			s.mvQuerySeen = s.mvQuery;
			s.mvPage = 0;
			Alt(c, "list find %s quiet", s.mvQuery);
		}
	}
	{
		static const char* const kSort[3] = { "alike", "name", "recent" };
		const char* sorts[3] = { T("Most alike"), T("Name"), T("Newest") };
		int cur = a.listSort == "name" ? 1 : a.listSort == "recent" ? 2 : 0;
		if (SegmentedRow("sort", col, T("Sort"), sorts, 3, cur)) { s.mvPage = 0; Alt(c, "list sort %s quiet", kSort[cur]); }
		Tooltip(T("The maps most like the demo's own come first: a remake of the same map, or one whose layout matches best."));
	}
	{
		const std::string own = TF("{0} (the demo's own map)", (!a.demoTitle.empty() ? a.demoTitle : !a.demoMap.empty() ? a.demoMap : std::string(T("Its own map"))).c_str());
		const Rect r = col.Row(Surf().controlH);
		char buf[256];
		if (Button("own", r, Ellipsize(FontRole::SmallStrong, own.c_str(), r.W() - S(24.0f), buf, sizeof(buf)), a.pick.empty() ? ButtonKind::Primary : ButtonKind::Plain)) Alt(c, "pick none");
	}
	std::vector<const SO::MapEntry*> maps;
	for (const SO::MapEntry& e : a.maps)
		if ((s.mvKind == 0 || (s.mvKind == 1) == !e.addon.empty()) && e.map != a.demoMap) maps.push_back(&e);
	const float rowH = 44.0f;
	const float pagerH = Surf().controlH + 6.0f;
	const float listTop = col.Y();
	const int perPage = std::max(3, (int)std::floor((area.max.y - listTop - S(pagerH) - S(8.0f)) / S(rowH + 4.0f)));
	const int pages = std::max(1, ((int)maps.size() + perPage - 1) / perPage);
	if (s.mvPage >= pages) s.mvPage = pages - 1;
	if (maps.empty()) {
		const char* none = a.mapsBusy ? T("Looking for maps...")
			: nullptr;
		std::string noneBuf;
		if (!none) {
			noneBuf = !a.listQuery.empty() ? TF("No map matches \"{0}\".", a.listQuery.c_str())
				: s.mvKind == 1 ? std::string(T("No Workshop maps are installed. Subscribe to one in the Workshop and it shows up here."))
				: std::string(T("No other maps found."));
			none = noneBuf.c_str();
		}
		NoteRow(col, none);
		if (!a.mapsBusy && (!a.listQuery.empty() || s.mvKind != 0)) {
			const char* resetLbl = !a.listQuery.empty() ? T("Clear search") : T("Show all");
			if (Button("mvreset", col.Row(Surf().controlH), resetLbl, ButtonKind::Plain)) {
				s.mvQuery[0] = '\0';
				s.mvQuerySeen.clear();
				s.mvKind = 0;
				s.mvPage = 0;
				Alt(c, "list find  quiet");
			}
		}
	}
	for (int i = s.mvPage * perPage; i < std::min((int)maps.size(), (s.mvPage + 1) * perPage); ++i) {
		const SO::MapEntry& e = *maps[(size_t)i];
		const Rect r = col.Take(rowH);
		col.Gap(4.0f);
		ImGui::PushID(i);
		const ImGuiID id = ImGui::GetID("map");
		ImGui::ItemAdd(ImRect(r.min, r.max), id);
		bool hov = false, held = false;
		if (ImGui::ButtonBehavior(ImRect(r.min, r.max), id, &hov, &held)) {
			if (e.addon.empty()) Alt(c, "pick %s", e.map.c_str());
			else Alt(c, "pick %s %s", e.map.c_str(), e.addon.c_str());
		}
		// Two Workshop items can hold a map of the same name: the row is the map in its item.
		const bool on = e.map == a.pick && (e.addon.empty() || a.pickAddon.empty() || e.addon == a.pickAddon);
		dl->AddRectFilled(r.min, r.max, on ? Fade(Edge::View, 0.14f) : hov ? Wash(0x12) : Wash(0x06), S(3.0f));
		char buf[256];
		Text(dl, FontRole::BodyBold, ImVec2(r.min.x + S(8.0f), r.min.y + S(5.0f)), on ? Edge::View : Ink::Strong,
			Ellipsize(FontRole::BodyBold, e.title.empty() ? e.map.c_str() : e.title.c_str(), r.W() - S(16.0f), buf, sizeof(buf)));
		const std::string sub = MapSub(e, a.listSort);
		Text(dl, FontRole::Small, ImVec2(r.min.x + S(8.0f), r.min.y + S(24.0f)), e.tiny ? Ink::Warn : Ink::Muted,
			Ellipsize(FontRole::Small, sub.c_str(), r.W() - S(16.0f), buf, sizeof(buf)));
		ImGui::PopID();
	}
	// The pager sits at the foot of the list.
	const Rect pr(area.min.x + S(8.0f), area.max.y - S(pagerH), area.max.x - S(8.0f), area.max.y - S(6.0f));
	const float bw = ButtonWidth("\xE2\x97\x80");
	if (Button("prev", Rect(pr.min.x, pr.min.y, pr.min.x + bw, pr.max.y), "\xE2\x97\x80", ButtonKind::Plain, s.mvPage > 0)) --s.mvPage;
	if (Button("next", Rect(pr.max.x - bw, pr.min.y, pr.max.x, pr.max.y), "\xE2\x96\xB6", ButtonKind::Plain, s.mvPage < pages - 1)) ++s.mvPage;
	if (!maps.empty()) {
		const std::string page = TN((int)maps.size(), "Page {1} of {2} \xC2\xB7 {0} map", "Page {1} of {2} \xC2\xB7 {0} maps",
			std::to_string(s.mvPage + 1).c_str(), std::to_string(pages).c_str());
		TextIn(dl, FontRole::Small, Rect(pr.min.x + bw, pr.min.y, pr.max.x - bw, pr.max.y), Ink::Muted, page.c_str(), 0.5f);
	}
}

// A picture of a map from above: the host's texture, or its outline while there is none.
void Picture(ImDrawList* dl, const SO::MapPic& pic, const ImVec2 quad[4], ImU32 outline, ImU32 fill) {
	if (pic.texture) {
		dl->AddImageQuad((ImTextureID)pic.texture, quad[0], quad[1], quad[2], quad[3], ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1));
		return;
	}
	dl->AddQuadFilled(quad[0], quad[1], quad[2], quad[3], fill);
	dl->AddQuad(quad[0], quad[1], quad[2], quad[3], outline, S(1.5f));
}

void Canvas(PanelCtx& c, const SO::AltEnv& a, const Rect& canvas) {
	State& s = St();
	ImGuiIO& io = ImGui::GetIO();
	ImDrawList* dl = ImGui::GetWindowDrawList();
	dl->PushClipRect(canvas.min, canvas.max, true);
	ImGui::SetCursorScreenPos(canvas.min);
	ImGui::InvisibleButton("##canvas", ImVec2(canvas.W(), canvas.H()),ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
	const bool over = ImGui::IsItemHovered();
	Frame f = Fit(a, canvas);
	const bool picking = !a.pick.empty();
	const bool canDrag = a.demoPic.valid && picking && a.mapPic.valid;

	if (f.ok) {
		// The wheel over the map zooms it.
		if (over && io.MouseWheel != 0.0f) ZoomAt(f, io.MousePos.x - canvas.min.x, io.MousePos.y - canvas.min.y, io.MouseWheel > 0.0f ? 1.25f : 0.8f);
		const bool pressL = over && ImGui::IsMouseClicked(ImGuiMouseButton_Left), pressR = over && ImGui::IsMouseClicked(ImGuiMouseButton_Right);
		if (!s.mvDrag && pressL && io.KeyCtrl && s.mvZoom > 1.0f) {
			s.mvDrag = 3;
			s.mvStart = io.MousePos;
			s.mvPan0[0] = s.mvPanX; s.mvPan0[1] = s.mvPanY;
		}
		if (!s.mvDrag && canDrag && (pressL || pressR)) {
			s.mvDrag = pressL ? 1 : 2;
			s.mvStart = io.MousePos;
			for (int i = 0; i < 4; ++i) s.mvBase[i] = s.altDraft[i];
			s.mvPivot[0] = a.demoPic.x0 + a.demoPic.w * 0.5f;
			s.mvPivot[1] = a.demoPic.y0 + a.demoPic.h * 0.5f;
			const ImVec2 pm = DemoToMap(s.altDraft, s.mvPivot[0], s.mvPivot[1]);
			s.mvPivotScreen = f.ToCanvas(pm.x, pm.y);
			s.mvA0 = std::atan2(io.MousePos.y - s.mvPivotScreen.y, io.MousePos.x - s.mvPivotScreen.x);
		}
		if (s.mvDrag == 3) {
			if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) s.mvDrag = 0;
			else { s.mvPanX = s.mvPan0[0] + io.MousePos.x - s.mvStart.x; s.mvPanY = s.mvPan0[1] + io.MousePos.y - s.mvStart.y; }
		} else if (s.mvDrag == 1 || s.mvDrag == 2) {
			const bool turn = s.mvDrag == 2;
			if (!ImGui::IsMouseDown(turn ? ImGuiMouseButton_Right : ImGuiMouseButton_Left)) {
				s.mvDrag = 0;
				SendAltDraft(c);
				s.altDragging = true;
				s.altLastSend = ImGui::GetTime();
			} else {
				if (turn) {
					const float a1 = std::atan2(io.MousePos.y - s.mvPivotScreen.y, io.MousePos.x - s.mvPivotScreen.x);
					// Screen y runs down, map y up: a clockwise drag on screen turns the demo clockwise.
					float deg = -(a1 - s.mvA0) * 180.0f / kPi;
					if (io.KeyShift) deg = std::round(deg / 15.0f) * 15.0f;
					RotateAbout(s.mvBase, s.mvPivot[0], s.mvPivot[1], deg, s.altDraft);
				} else {
					const float dx = (io.MousePos.x - s.mvStart.x) / f.k, dy = (io.MousePos.y - s.mvStart.y) / f.k;
					s.altDraft[0] = s.mvBase[0] + dx;
					s.altDraft[1] = s.mvBase[1] - dy;
					s.altDraft[2] = s.mvBase[2];
					s.altDraft[3] = s.mvBase[3];
				}
				s.altDragging = true;
				if (ImGui::GetTime() - s.altLastSend > 0.033) {
					s.altLastSend = ImGui::GetTime();
					SendAltDraft(c);
				}
			}
		}
	}

	// ---- the pictures
	std::string msg;
	if (!f.ok) msg = !a.picStatus.empty() ? a.picStatus : std::string(T("Reading the maps..."));
	else if (picking && !a.mapPic.valid) msg = !a.picStatus.empty() ? a.picStatus : TF("Reading {0}...", (!a.pickTitle.empty() ? a.pickTitle : a.pick).c_str());
	if (f.ok && a.mapPic.valid) {
		const SO::MapPic& p = a.mapPic;
		const ImVec2 q[4] = { f.ToCanvas(p.x0, p.y0 + p.h), f.ToCanvas(p.x0 + p.w, p.y0 + p.h), f.ToCanvas(p.x0 + p.w, p.y0), f.ToCanvas(p.x0, p.y0) };
		Picture(dl, p, q, Wash(0x60), Wash(0x10));
	}
	if (f.ok && a.demoPic.valid) {
		const SO::MapPic& p = a.demoPic;
		static const float kZero[4] = { 0, 0, 0, 0 };
		const float* d = picking ? s.altDraft : kZero;
		const float cx[4] = { p.x0, p.x0 + p.w, p.x0 + p.w, p.x0 }, cy[4] = { p.y0 + p.h, p.y0 + p.h, p.y0, p.y0 };
		ImVec2 q[4];
		for (int i = 0; i < 4; ++i) {
			const ImVec2 mp = DemoToMap(d, cx[i], cy[i]);
			q[i] = f.ToCanvas(mp.x, mp.y);
		}
		Picture(dl, p, q, Edge::Flare, Fade(Edge::Flare, 0.12f));
		// The players now, turned with the demo layer.
		for (const SO::AltEnv::Player& pl : a.players) {
			const ImVec2 mp = DemoToMap(d, pl.x, pl.y);
			const ImVec2 at = f.ToCanvas(mp.x, mp.y);
			dl->AddCircleFilled(at, S(5.0f), Tone::Team(pl.team == 3 ? 3 : 2));
			dl->AddCircle(at, S(5.0f), Ink::OnFill, 0, S(2.0f));
		}
	}
	if (!msg.empty()) {
		char buf[512];
		TextIn(dl, FontRole::Body, canvas, Ink::Body, Ellipsize(FontRole::Body, msg.c_str(), canvas.W() * 0.7f, buf, sizeof(buf)), 0.5f);
	}
	if (f.ok) {
		// Top left: where the walked paths land under the alignment being edited, then how to drag.
		float y = canvas.min.y + S(8.0f);
		const float x = canvas.min.x + S(10.0f);
		if (picking && a.haveLanding) {
			const float shares[4] = { a.landOn, a.landFloating, a.landUnder, a.landOutside };
			const ImU32 colors[4] = { kLandOn, kLandFloating, kLandUnder, kLandOutside };
			const char* const keys[4] = { TX("{0}% on the map"), TX("{0}% floating"), TX("{0}% under it"), TX("{0}% outside it") };
			std::string parts[4];
			float tw = S(16.0f);
			for (int i = 0; i < 4; ++i) {
				parts[i] = TF(keys[i], (int)std::lround(shares[i] * 100.0f));
				tw += S(15.0f) + TextSize(FontRole::Small, parts[i].c_str()).x + (i ? S(12.0f) : 0.0f);
			}
			const float hh = S(22.0f);
			dl->AddRectFilled(ImVec2(x, y), ImVec2(x + tw, y + hh), Tone::Chip, S(3.0f));
			float px = x + S(8.0f);
			for (int i = 0; i < 4; ++i) {
				if (i) px += S(12.0f);
				dl->AddRectFilled(ImVec2(px, y + hh * 0.5f - S(5.0f)), ImVec2(px + S(10.0f), y + hh * 0.5f + S(5.0f)), colors[i], S(2.0f));
				px += S(15.0f);
				TextIn(dl, FontRole::Small, Rect(px, y, px + S(400.0f), y + hh), Ink::Body, parts[i].c_str(), 0.0f);
				px += TextSize(FontRole::Small, parts[i].c_str()).x;
			}
			y += hh + S(4.0f);
		}
		if (canDrag) {
			const char* hint = T("Drag to move \xC2\xB7 right-drag to turn (Shift: 15\xC2\xB0 steps) \xC2\xB7 wheel to zoom \xC2\xB7 Ctrl-drag to pan");
			const ImVec2 ts = TextSize(FontRole::Small, hint);
			dl->AddRectFilled(ImVec2(x, y), ImVec2(x + ts.x + S(16.0f), y + ts.y + S(8.0f)), Tone::Chip, S(3.0f));
			Text(dl, FontRole::Small, ImVec2(x + S(8.0f), y + S(4.0f)), Ink::Muted, hint);
		}
		// Bottom left: what the layers are.
		const std::string demoName = !a.demoTitle.empty() ? a.demoTitle : !a.demoMap.empty() ? a.demoMap : std::string(T("the demo's map"));
		const std::string pickName = !a.pickTitle.empty() ? a.pickTitle : a.pick;
		const std::string legend = picking && a.haveLanding
			? TF("Grey: {0}, lighter is higher. Coloured: {1}'s floor and where its players walked, by where they land. Light lines: its walls. Dots: the players now (orange T, blue CT).", pickName.c_str(), demoName.c_str())
			: picking ? TF("Grey: {0}, lighter is higher. Orange: {1}'s walls and where its players walked. Dots: the players now (orange T, blue CT).", pickName.c_str(), demoName.c_str())
			: TF("Orange: {0}'s walls and where its players walked. Dots: the players now. Choose a map on the left.", demoName.c_str());
		const float lw = canvas.W() * 0.8f;
		const char* starts[8]; const char* ends[8];
		const int lines = WrapLines(FontRole::Small, legend.c_str(), lw - S(16.0f), starts, ends, 8);
		float maxLineW = 0.0f;
		for (int l = 0; l < lines; ++l) maxLineW = std::max(maxLineW, TextSize(FontRole::Small, starts[l], ends[l]).x);
		const float boxW = std::min(lw, maxLineW + S(16.0f));
		const float lh = S(16.0f) * (float)lines + S(12.0f);
		const ImVec2 lp(x, canvas.max.y - S(8.0f) - lh);
		dl->AddRectFilled(lp, ImVec2(lp.x + boxW, lp.y + lh), Tone::HudScrim, S(3.0f));
		dl->AddRect(lp, ImVec2(lp.x + boxW, lp.y + lh), Wash(0x24), S(3.0f), 0, 1.0f);
		for (int l = 0; l < lines; ++l) Text(dl, FontRole::Small, ImVec2(lp.x + S(8.0f), lp.y + S(6.0f) + S(16.0f) * (float)l), Ink::Body, starts[l], ends[l]);
	}
	dl->PopClipRect();
}

} // namespace

bool MapViewShown(PanelCtx& c) {
	const SO::AltEnv& a = c.m.sceneObjects.alt;
	return a.view && a.demo && ImGui::GetFrameCount() - St().mapFrame <= 1;
}

// Esc ends what the view is doing, as the old page's Esc did. A light's or mesh's move arrows: `edit
// cancel` puts a drag back, or closes the arrows. A placement, a paint or an asset being dragged:
// `props cancel` stops it and puts the asset back, so nothing is released first (a release keeps the
// move). The map view closes, and so does the light editor (its own Esc never arrives while the UI is
// up: the UI takes Esc). Nothing going on: the shell gets the press.
bool ViewEscape(PanelCtx& c) {
	State& s = St();
	const SO& m = c.m.sceneObjects;
	s.menuPending = false;
	if (s.mapLightsResetArmed) {
		const bool active = ImGui::GetTime() - s.mapLightsResetAt <= 4.0;
		s.mapLightsResetArmed = false;
		if (active) return true;
	}
	if (c.m.look.lightEditor) {
		c.act.Run("mirv_relight lighteditor off");
		return true;
	}
	if (MapViewShown(c)) {
		s.mvDrag = 0;
		Alt(c, "view off");
		return true;
	}
	if (m.editing) {
		s.envDragLocal = false;
		s.grabAxis = -1;
		Env(c, "edit cancel");
		return true;
	}
	if (m.placing || m.brush.active || !m.grab.empty() || s.grabbing || s.paintDown) {
		s.grabbing = false;
		s.grabAxis = -1;
		s.paintDown = false;
		Props(c, "cancel");
		return true;
	}
	return false;
}

// Leaving Config › Look ends a placement or a paint, which would otherwise carry on unseen (the old
// page did the same), and lets go of whatever the pointer held.
void ViewLeave(PanelCtx& c) {
	const SO& m = c.m.sceneObjects;
	St().mapLightsResetArmed = false;
	LetGo(c);
	if (m.placing || m.brush.active) Props(c, "cancel");
}

void MapViewOverlay(PanelCtx& c, const Rect& game) {
	State& s = St();
	const SO::AltEnv& a = c.m.sceneObjects.alt;
	// The pointer is the view's while it is open: nothing behind it picks or hovers.
	LetGo(c);
	if (!game.Valid() || game.W() < S(200.0f) || game.H() < S(160.0f)) { s.mvDrag = 0; return; }
	SyncAltDraft(c);
	// Studio: the view takes the game picture. Viewfinder: a window of its own over the picture and the
	// panels, moved by its head and sized by its corner, so the map list never hides behind the UI.
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	// First time: centred over the picture, at most 900 x 600.
	const Rect win = vf ? FloatWinRect(s.mvWin, game, ImVec2(900.0f, 600.0f), ImVec2(640.0f, 420.0f)) : game;
	if (!a.view) s.mvWinFront = false;
	ImGui::SetNextWindowPos(win.min);
	ImGui::SetNextWindowSize(ImVec2(win.W(), win.H()));
	if (vf && !s.mvWinFront) { ImGui::SetNextWindowFocus(); s.mvWinFront = true; }
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
	if (!vf) flags |= ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus;
	const bool shown = ImGui::Begin("##lookscene_mapview", nullptr, flags);
	ImGui::PopStyleVar(2);
	if (!shown) {
		ImGui::End();
		return;
	}
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Surface& sf = Surf();
	if (vf) {
		Shadow(dl, win, S(10.0f), S(18.0f), Rgb(0x000000, 0x70));
		FrostedPanel(dl, win, sf, S(10.0f));
	} else {
		dl->AddRectFilled(win.min, win.max, Fade(sf.panel, 0.97f), S(4.0f));
		dl->AddRect(win.min, win.max, sf.panelLine, S(4.0f));
	}

	// ---- head: MAP VIEW, what plays on what, CLOSE. In Viewfinder the head moves the window.
	const float headH = S(46.0f), listW = S(vf ? 320.0f : 300.0f);
	const Rect head(win.min.x, win.min.y, win.max.x, win.min.y + headH);
	if (vf) FloatWinHandles(s.mvWin, win, head, S(110.0f));
	dl->AddLine(ImVec2(head.min.x, head.max.y), ImVec2(head.max.x, head.max.y), sf.line, 1.0f);
	const char* title = T("MAP VIEW");
	Caption(dl, ImVec2(head.min.x + S(14.0f), head.Center().y - S(6.0f)), Ink::Strong, title);
	const char* closeLabel = T("Close");
	const float cw = ButtonWidth(closeLabel), bh = S(sf.controlH);
	const float tx = head.min.x + S(14.0f) + CaptionWidth(title) + S(12.0f);
	const std::string sub = !a.pick.empty()
		? TF("{0} on {1}", (!a.demoTitle.empty() ? a.demoTitle : a.demoMap).c_str(), (!a.pickTitle.empty() ? a.pickTitle : a.pick).c_str())
		: std::string(T("Choose the map to play this demo on."));
	char buf[256];
	TextIn(dl, FontRole::Small, Rect(tx, head.min.y, head.max.x - cw - S(16.0f), head.max.y), Ink::Muted,
		Ellipsize(FontRole::Small, sub.c_str(), head.max.x - S(8.0f) - cw - S(12.0f) - tx, buf, sizeof(buf)), 0.0f);
	if (Button("close", Rect(head.max.x - S(8.0f) - cw, head.Center().y - bh * 0.5f, head.max.x - S(8.0f), head.Center().y + bh * 0.5f), closeLabel))
		Alt(c, "view off");

	// ---- the list (left) and both maps from above (right). Viewfinder's window has no Map card beside
	// it, so the alignment rows sit under the list.
	Rect list(win.min.x, head.max.y, win.min.x + listW, win.max.y);
	dl->AddLine(ImVec2(list.max.x, list.min.y), ImVec2(list.max.x, list.max.y), sf.line, 1.0f);
	if (vf) {
		// Measured last frame: the rows' own height (a translation may wrap the note).
		const float alignH = std::min(s.mvAlignH > 0.0f ? s.mvAlignH : S(260.0f), list.H() * 0.6f);
		const Rect align(list.min.x, list.max.y - alignH, list.max.x, list.max.y - S(14.0f));
		list.max.y = align.min.y;
		dl->AddLine(ImVec2(align.min.x, align.min.y), ImVec2(align.max.x, align.min.y), sf.line, 1.0f);
		Column col(Rect(align.min.x, align.min.y + S(8.0f), align.max.x, align.max.y), 0.0f, 10.0f);
		Caption(dl, ImVec2(col.Left(), col.Y()), Ink::Muted, T("LINE THEM UP"));
		col.Gap(18.0f);
		AlignRows(c, col, true);
		s.mvAlignH = col.Used() + S(8.0f + 14.0f + 4.0f);
	}
	MapList(c, a, list);
	Canvas(c, a, Rect(list.max.x, head.max.y, win.max.x, win.max.y));
	ImGui::End();
}

} // namespace LookSc
} // namespace Ui
} // namespace Filmmaker
