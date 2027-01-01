// Config › Scene over the game picture: the track name badges and playhead dots, the selected track's
// move arrows or yaw ring, the selected prop's box and arrows, and placing a prop. Port of
// SceneEditor/SceneEditorGizmoJs.h's renderViewportOverlay; every console line is the one it sent:
//
//   press on an arrow    sceneeditor grab x|y|z <u> <v>, then drag <u> <v> 0|1 while held, then a last
//                        drag and release
//   press on the ring    sceneeditor grab turn <u> <v>, the same drags and release
//   press on a prop's    props grab <id> x|y|z <u> <v>, props drag <u> <v> [1], props release
//   arrow
//   press on the walk    sceneeditor path grab <u> <v> (Path mode), path drag <u> <v> 0|1, path release
//   press elsewhere      sceneeditor pick <u> <v> (the backend falls back to props pick)
//   placing a prop       props hover <u> <v> as the pointer moves, props drop on the press
//
// u, v are fractions of the game picture, which is how the backend projects every point, so they map
// straight onto the game rect. Shift snaps (8 units, 15 degrees). The old editor framed the game in its
// own 16:9 preview and rescaled the HUD into it; natively the shell frames the game (Studio's viewer),
// so that part is gone.
//
// Input: while the editor is on and the pointer is the editor's (not flying with G), this opens its own
// window over the game rect, behind the Viewfinder cards, named with kGameViewWindow so holding the
// right button still flies the camera. Otherwise it only draws, on the background draw list.
//
// Engine-free.

#include "SceneUi.h"

#include "LookSceneUi.h"
#include "../Huds/HudCommon.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Filmmaker {
namespace Ui {
namespace SceneEd {

namespace {

using SO = SceneObjectsModel;
const char* const kAxisNames[3] = { "x", "y", "z" };
const ImU32 kAxisColors[3] = { LookSc::kAxisX, LookSc::kAxisY, LookSc::kAxisZ };

struct State {
	bool grabTrack = false, grabProp = false, grabPath = false;
	int grabAxis = -1;
	float lastU = -1.0f, lastV = -1.0f;
	bool lastSnap = false;
};
State g_st;

struct View {
	Rect game;
	ImVec2 P(float x, float y) const { return ImVec2(game.min.x + x * game.W(), game.min.y + y * game.H()); }
	ImVec2 P(const SE::Pt& p) const { return P(p.x, p.y); }
	ImVec2 P(const SO::Pt& p) const { return P(p.x, p.y); }
};

template <typename Pt>
void Line(ImDrawList* dl, const View& v, const Pt& a, const Pt& b, ImU32 color, float th) {
	if (!a.visible || !b.visible) return;
	dl->AddLine(v.P(a), v.P(b), color, S(th));
}

template <typename Pt>
void ArrowTip(ImDrawList* dl, const View& v, const Pt& origin, const Pt& tip, ImU32 color, float scale = 1.0f) {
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

template <typename Pt>
void AxisTag(ImDrawList* dl, const View& v, const Pt& origin, const Pt& tip, const char* text, ImU32 color) {
	if (!tip.visible || !origin.visible) return;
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

template <typename Pt>
void DrawOriginDot(ImDrawList* dl, const View& v, const Pt& origin) {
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

// The arrow nearest (u, v) within the old reach (0.028 of the picture height, aspect-corrected).
template <typename Pt>
int AxisHit(const Pt& origin, const Pt* axes, float u, float v, float aspect) {
	if (!origin.visible) return -1;
	int best = -1;
	float reach = 0.028f;
	for (int i = 0; i < 3; ++i) {
		const Pt& b = axes[i];
		if (!b.visible) continue;
		const float dx = (b.x - origin.x) * aspect, dy = b.y - origin.y;
		if (dx * dx + dy * dy < 0.000025f) continue;
		const float d = SegDist((u - origin.x) * aspect, v - origin.y, dx, dy);
		if (d < reach) { reach = d; best = i; }
	}
	return best;
}

bool RingHit(const std::vector<SE::Pt>& ring, float u, float v, float aspect) {
	for (size_t i = 0; i < ring.size(); ++i) {
		const SE::Pt& a = ring[i];
		const SE::Pt& b = ring[(i + 1) % ring.size()];
		if (!a.visible || !b.visible) continue;
		const float dx = (b.x - a.x) * aspect, dy = b.y - a.y;
		if (dx * dx + dy * dy < 0.00001f) continue;
		if (SegDist((u - a.x) * aspect, v - a.y, dx, dy) < 0.025f) return true;
	}
	return false;
}

// The nearest point of the walk within reach of (u, v). False when none is.
bool PathHit(const SE& se, float u, float v, float aspect, ImVec2& at) {
	float reach = 0.03f;
	bool hit = false;
	for (const SE::PathMark& k : se.pathMarks) { // a pulled point wins over the line through it
		if (!k.at.visible) continue;
		const float d = std::hypot((u - k.at.x) * aspect, v - k.at.y);
		if (d < reach) { reach = d; at = ImVec2(k.at.x, k.at.y); hit = true; }
	}
	if (hit) return true;
	for (size_t i = 0; i + 1 < se.pathLine.size(); ++i) {
		const SE::Pt &a = se.pathLine[i], &b = se.pathLine[i + 1];
		if (!a.visible || !b.visible) continue;
		const float dx = (b.x - a.x) * aspect, dy = b.y - a.y, len = dx * dx + dy * dy;
		const float t = len > 0.0f ? std::clamp(((u - a.x) * aspect * dx + (v - a.y) * dy) / len, 0.0f, 1.0f) : 0.0f;
		const ImVec2 p(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
		const float d = std::hypot((u - p.x) * aspect, v - p.y);
		if (d < reach) { reach = d; at = p; hit = true; }
	}
	return hit;
}

// The hint chip at the top of the picture, centred: whole sentences, so each translates. Shown in both
// Studio and Viewfinder (in Viewfinder it clears the floating top bar via ClearDown), and ONLY for active
// tools (placing, dragging, flying); while idle the picture stays clear.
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

// The name badges over each enabled track's actor and the dot where it stands at the playhead.
void Badges(ImDrawList* dl, const View& v, const SE& se) {
	for (size_t i = 0; i < se.tracks.size(); ++i) {
		const SE::Track& t = se.tracks[i];
		if (!t.enabled) continue;
		const bool sel = se.selKind == SE::Sel::Track && se.selTrack == (int)i;
		const ImU32 ink = TrackInk(t);
		if (t.scrubScreen.visible) {
			const ImVec2 p = v.P(t.scrubScreen);
			dl->AddCircleFilled(p, S(5.5f), sel ? Ink::Strong : ink);
			dl->AddCircle(p, S(5.5f), Ink::Strong, 0, S(2.0f));
		}
		if (!t.startScreen.visible) continue;
		const char* text = std::fabs(t.offsetYaw) > 0.5f ? Fmt("%s  %d\xC2\xB0", t.name.c_str(), (int)std::lround(t.offsetYaw)) : t.name.c_str();
		char buf[128];
		const char* shown = Ellipsize(FontRole::BodyBold, text, S(220.0f), buf, sizeof(buf));
		const ImVec2 ts = TextSize(FontRole::BodyBold, shown);
		const ImVec2 at = v.P(t.startScreen);
		const Rect r(at.x - S(28.0f), at.y - S(26.0f), at.x - S(28.0f) + ts.x + S(14.0f), at.y - S(26.0f) + ts.y + S(4.0f));
		dl->AddRectFilled(r.min, r.max, sel ? Fade(Surf().controlHover, 0.95f) : Tone::Chip, S(3.0f));
		dl->AddRect(r.min, r.max, sel ? Ink::Strong : ink, S(3.0f), 0, S(sel ? 2.0f : 1.0f));
		Text(dl, FontRole::BodyBold, ImVec2(r.min.x + S(7.0f), r.min.y + S(2.0f)), sel ? Ink::Strong : ink, shown);
	}
}

const SO::Gizmo* PropGizmo(const PanelCtx& c) {
	const SE& se = c.m.sceneEditor;
	const SO& so = c.m.sceneObjects;
	if (!so.propGizmo.valid) return nullptr;
	if (so.placing || se.selKind == SE::Sel::Prop) return &so.propGizmo;
	return nullptr;
}

void Draw(ImDrawList* dl, const View& v, const PanelCtx& c, int hotAxis, bool hotRing, int propHot) {
	const SE& se = c.m.sceneEditor;
	const SO& so = c.m.sceneObjects;
	Badges(dl, v, se);
	const SE::Gizmo& tg = se.trackGizmo;
	if (se.selKind == SE::Sel::Track && se.pathMode) {
		const SE::Track* t = se.SelectedTrack();
		const ImU32 ink = t ? TrackInk(*t) : Ink::Strong;
		for (size_t i = 0; i + 1 < se.pathLine.size(); ++i) Line(dl, v, se.pathLine[i], se.pathLine[i + 1], ink, 3.0f);
		for (const SE::PathMark& k : se.pathMarks) {
			if (!k.at.visible) continue;
			dl->AddCircleFilled(v.P(k.at), S(6.5f), k.selected ? Ink::Strong : ink);
			dl->AddCircle(v.P(k.at), S(6.5f), Ink::OnFill, 0, S(1.5f));
		}
	} else if (se.selKind == SE::Sel::Track && tg.valid && tg.origin.visible) {
		if (!se.rotate) {
			const int activeAxis = g_st.grabTrack ? g_st.grabAxis : -1;
			for (int i = 0; i < 3; ++i) {
				const bool dimmed = activeAxis >= 0 && activeAxis != i;
				const bool hot = activeAxis == i || (activeAxis < 0 && hotAxis == i);
				const ImU32 col = dimmed ? Fade(kAxisColors[i], 0.35f) : kAxisColors[i];
				Line(dl, v, tg.origin, tg.axes[i], col, hot ? 5.0f : (dimmed ? 2.0f : 3.0f));
				ArrowTip(dl, v, tg.origin, tg.axes[i], col, hot ? 1.15f : 0.95f);
				if (!dimmed) AxisTag(dl, v, tg.origin, tg.axes[i], i == 0 ? "X" : i == 1 ? "Y" : "Z", col);
			}
			DrawOriginDot(dl, v, tg.origin);
		} else {
			const float th = (hotRing || (se.dragging && se.dragTurn)) ? 4.0f : 2.0f;
			for (size_t i = 0; i < tg.yawRing.size(); ++i)
				Line(dl, v, tg.yawRing[i], tg.yawRing[(i + 1) % tg.yawRing.size()], Fade(LookSc::kAxisZ, 0.87f), th);
		}
	}
	if (const SO::Gizmo* pg = PropGizmo(c)) {
		if (pg->hasBounds)
			for (int corner = 0; corner < 8; ++corner)
				for (int bit = 1; bit <= 4; bit *= 2)
					if (!(corner & bit)) Line(dl, v, pg->bounds[corner], pg->bounds[corner | bit], so.placing ? LookSc::kPlaceBox : LookSc::kBoundsBox,
						so.placing ? 2.0f : 1.0f);
		if (!so.placing) {
			const int activeAxis = g_st.grabProp ? g_st.grabAxis : -1;
			for (int i = 0; i < 3; ++i) {
				const bool dimmed = activeAxis >= 0 && activeAxis != i;
				const bool hot = activeAxis == i || (activeAxis < 0 && propHot == i);
				const ImU32 col = dimmed ? Fade(kAxisColors[i], 0.35f) : kAxisColors[i];
				Line(dl, v, pg->origin, pg->axes[i], col, hot ? 5.0f : (dimmed ? 2.0f : 3.0f));
				ArrowTip(dl, v, pg->origin, pg->axes[i], col, hot ? 1.15f : 0.95f);
				if (!dimmed) AxisTag(dl, v, pg->origin, pg->axes[i], i == 0 ? "X" : i == 1 ? "Y" : "Z", col);
			}
			DrawOriginDot(dl, v, pg->origin);
		}
	}
}

} // namespace

void Overlay(PanelCtx& c, const Rect& game) {
	const SE& se = c.m.sceneEditor;
	const SO& so = c.m.sceneObjects;
	if (!se.enabled || !game.Valid()) {
		g_st = State();
		return;
	}
	View v{ game };

	// Flying (G, or a held right button): the picture is the camera's; only draw.
	if (!se.cursor) {
		if (g_st.grabPath) c.act.Run("mirv_filmmaker sceneeditor path release");
		g_st.grabTrack = g_st.grabProp = g_st.grabPath = false;
		g_st.grabAxis = -1;
		ImDrawList* bg = ImGui::GetBackgroundDrawList();
		bg->PushClipRect(game.min, game.max, true);
		Draw(bg, v, c, -1, false, -1);
		Hint(bg, v, T("Flying   \xC2\xB7   W, A, S, D and the mouse   \xC2\xB7   Release the right button or press G for the pointer"));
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
	char name[64];
	std::snprintf(name, sizeof(name), "%s_scene", kGameViewWindow);
	const bool shown = ImGui::Begin(name, nullptr, flags);
	ImGui::PopStyleVar(2);
	if (!shown) {
		ImGui::End();
		return;
	}
	if (CurrentScope().layout == Layout::Viewfinder) ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());
	ImGui::SetCursorScreenPos(game.min);
	ImGui::InvisibleButton("##view", ImVec2(w, h), ImGuiButtonFlags_MouseButtonLeft);
	const bool hovered = ImGui::IsItemHovered();
	ImDrawList* dl = ImGui::GetWindowDrawList();
	ImGuiIO& io = ImGui::GetIO();

	const float u = (io.MousePos.x - game.min.x) / w, vv = (io.MousePos.y - game.min.y) / h, aspect = w / h;
	const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
	const bool inside = hovered && !popup;
	const bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
	const bool pressed = inside && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
	const bool moved = std::fabs(u - g_st.lastU) + std::fabs(vv - g_st.lastV) > 0.0012f;
	const bool snap = io.KeyShift;
	const bool grabbing = g_st.grabTrack || g_st.grabProp || g_st.grabPath;

	const SE::Gizmo& tg = se.trackGizmo;
	const bool trackGizmo = se.selKind == SE::Sel::Track && tg.valid && tg.origin.visible && !se.pathMode;
	ImVec2 pathAt;
	const bool pathHot = !grabbing && inside && se.selKind == SE::Sel::Track && se.pathMode && se.pathEditable && PathHit(se, u, vv, aspect, pathAt);
	const int hotAxis = (!grabbing && inside && trackGizmo && !se.rotate) ? AxisHit(tg.origin, tg.axes, u, vv, aspect) : -1;
	const bool hotRing = (!grabbing && inside && trackGizmo && se.rotate) ? RingHit(tg.yawRing, u, vv, aspect) : false;
	const SO::Gizmo* pg = PropGizmo(c);
	const int propHot = (!grabbing && inside && pg && !so.placing) ? AxisHit(pg->origin, pg->axes, u, vv, aspect) : -1;

	const char* hint = nullptr;
	if (so.placing) {
		hint = T("Click to place the model   \xC2\xB7   Hold the right button and press W, A, S, D to fly   \xC2\xB7   Esc cancels");
		if (inside && moved) c.act.Run("mirv_filmmaker props hover %.4f %.4f", u, vv);
		if (pressed) c.act.Run("mirv_filmmaker props drop");
	} else {
		// While nothing is held the picture stays clear: the shortcuts list says how to select and fly.
		hint = g_st.grabTrack ? (se.rotate ? T("Turning   \xC2\xB7   Hold Shift to snap to 15\xC2\xB0   \xC2\xB7   Esc puts it back")
				: T("Moving   \xC2\xB7   Hold Shift to snap to 8 units   \xC2\xB7   Esc puts it back"))
			: g_st.grabPath ? T("Changing the walk   \xC2\xB7   Hold Shift to snap to 8 units   \xC2\xB7   Esc puts it back")
			: nullptr;
		if (pressed) {
			if (pathHot) {
				// The point on the line, not the pointer beside it: the backend picks the same one.
				c.act.Run("mirv_filmmaker sceneeditor path grab %.4f %.4f", pathAt.x, pathAt.y);
				g_st.grabPath = true;
				g_st.grabAxis = -1;
			} else if (hotAxis >= 0) {
				c.act.Run("mirv_filmmaker sceneeditor grab %s %.4f %.4f", kAxisNames[hotAxis], u, vv);
				g_st.grabTrack = true;
				g_st.grabAxis = hotAxis;
			} else if (hotRing) {
				c.act.Run("mirv_filmmaker sceneeditor grab turn %.4f %.4f", u, vv);
				g_st.grabTrack = true;
				g_st.grabAxis = -1;
			} else if (propHot >= 0 && so.selectedProp) {
				c.act.Run("mirv_filmmaker props grab %d %s %.4f %.4f", so.selectedProp, kAxisNames[propHot], u, vv);
				g_st.grabProp = true;
				g_st.grabAxis = propHot;
			} else {
				c.act.Run("mirv_filmmaker sceneeditor pick %.4f %.4f", u, vv);
			}
		} else if (g_st.grabPath && down && (moved || snap != g_st.lastSnap)) {
			c.act.Run("mirv_filmmaker sceneeditor path drag %.4f %.4f %d", u, vv, snap ? 1 : 0);
		} else if (g_st.grabPath && !down) {
			c.act.Run("mirv_filmmaker sceneeditor path release");
			g_st.grabPath = false;
			g_st.grabAxis = -1;
		} else if (g_st.grabTrack && down && (moved || snap != g_st.lastSnap)) {
			c.act.Run("mirv_filmmaker sceneeditor drag %.4f %.4f %d", u, vv, snap ? 1 : 0);
		} else if (g_st.grabTrack && !down) {
			c.act.Run("mirv_filmmaker sceneeditor drag %.4f %.4f %d", u, vv, snap ? 1 : 0);
			c.act.Run("mirv_filmmaker sceneeditor release");
			g_st.grabTrack = false;
			g_st.grabAxis = -1;
		} else if (g_st.grabProp && down && (moved || snap != g_st.lastSnap)) {
			c.act.Run("mirv_filmmaker props drag %.4f %.4f%s", u, vv, snap ? " 1" : "");
		} else if (g_st.grabProp && !down) {
			c.act.Run("mirv_filmmaker props release");
			g_st.grabProp = false;
			g_st.grabAxis = -1;
		}
	}
	if (moved) { g_st.lastU = u; g_st.lastV = vv; }
	g_st.lastSnap = snap;

	dl->PushClipRect(game.min, game.max, true);
	Draw(dl, v, c, hotAxis, hotRing, propHot);
	if (pathHot) { // where a drag would take hold
		dl->AddCircleFilled(v.P(pathAt.x, pathAt.y), S(6.5f), Ink::Strong);
		dl->AddCircle(v.P(pathAt.x, pathAt.y), S(6.5f), Ink::OnFill, 0, S(1.5f));
	}
	if (grabbing) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
	else if (pathHot || hotAxis >= 0 || hotRing || propHot >= 0) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	Hint(dl, v, hint);
	dl->PopClipRect();
	ImGui::End();
}

bool GizmoEscape(PanelCtx& c) {
	const SE& se = c.m.sceneEditor;
	const SO& so = c.m.sceneObjects;
	if (!se.enabled) return false;
	if (g_st.grabTrack || g_st.grabProp || g_st.grabPath || se.dragging || so.placing || !so.grab.empty()) {
		g_st.grabTrack = g_st.grabProp = g_st.grabPath = false;
		g_st.grabAxis = -1;
		// The old Esc: puts a dragged track or prop back and ends a placement (Props_StopEditing).
		c.act.Run("mirv_filmmaker sceneeditor cancel");
		return true;
	}
	return false;
}

void GizmoLeave(PanelCtx& c) {
	if (g_st.grabTrack) c.act.Run("mirv_filmmaker sceneeditor release");
	if (g_st.grabProp) c.act.Run("mirv_filmmaker props release");
	if (g_st.grabPath) c.act.Run("mirv_filmmaker sceneeditor path release");
	if (c.m.sceneEditor.enabled && c.m.sceneObjects.placing) c.act.Run("mirv_filmmaker props cancel");
	g_st = State();
}

} // namespace SceneEd
} // namespace Ui
} // namespace Filmmaker
