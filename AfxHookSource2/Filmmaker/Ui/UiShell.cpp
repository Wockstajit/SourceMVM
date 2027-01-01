// The shell's two layouts over one set of sections.
//
//   Studio (B)      a top bar, a 72 px rail, the outliner, the viewer that frames the game, the
//                   inspector, and the docked timeline. The panels sit on a blurred, darkened copy
//                   of the game picture, so the frame around the viewer keeps the game's colour.
//   Viewfinder (C)  the game full screen; glass cards float over it: the status card, the command
//                   bar, the pills, the dock, the inspector card with its list flyout, the slim
//                   round timeline. Cards are dragged by their empty space and remember where they
//                   were put; a double click puts one back.
//
// Every panel is its own ImGui window over its rect, so the game picture between panels keeps its
// input. The shell sends the same console lines the old editor chrome did: `cl_demo_predict` (True
// view), `spec_show_xray` (X-ray), `mirv_filmmaker blackout toggle`, `mirv_filmmaker editor hud
// hidden|game|full` and `mirv_filmmaker editor close`.

#include "UiShell.h"

#include "UiFonts.h"
#include "UiHud.h"
#include "UiLinemap.h"
#include "UiSection.h"
#include "UiTimeline.h"
#include "Sections/BotsDeck.h"
#include "Sections/LookUi.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Filmmaker {
namespace Ui {

namespace {

constexpr Workspace kSpaces[kWorkspaceCount] = { Workspace::Camera, Workspace::Config, Workspace::Render };

const char* SpaceLabel(Workspace ws) {
	switch (ws) {
	case Workspace::Config: return TX("Config");
	case Workspace::Render: return TX("Render");
	default: return TX("Camera");
	}
}

constexpr ImGuiWindowFlags kPanelFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground
	| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav
	| ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing
	| ImGuiWindowFlags_NoBringToFrontOnFocus;

// One panel: an ImGui window exactly over r, with no padding and nothing of ImGui's own paint.
void BeginPanel(const char* name, const Rect& r) {
	ImGui::SetNextWindowPos(r.min);
	ImGui::SetNextWindowSize(ImVec2(std::max(1.0f, r.W()), std::max(1.0f, r.H())));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
	ImGui::Begin(name, nullptr, kPanelFlags);
	ImGui::PopStyleVar(3);
}

void EndPanel() { ImGui::End(); }

// A window with nothing in it: the pointer over it belongs to the UI, not the game.
void Blocker(const char* name, const Rect& r) {
	if (r.W() < 1.0f || r.H() < 1.0f) return;
	BeginPanel(name, r);
	EndPanel();
}

Rect Screen() {
	const ImVec2 d = ImGui::GetIO().DisplaySize;
	return Rect(0.0f, 0.0f, d.x, d.y);
}

// The panel's frosted chrome. Floating cards cast a shadow outside their window, so the clip rect is
// widened to the screen while it is drawn.
void Chrome(ImDrawList* dl, const Rect& r, float radius, ImU32 fill = 0, bool border = true) {
	const Rect s = Screen();
	dl->PushClipRect(s.min, s.max, false);
	FrostedPanel(dl, r, Surf(), radius, 0, fill, border);
	dl->PopClipRect();
}

// Placements are kept in 1080p px so a card stays in the same spot on any window size.
float PlaceScale() { return std::max(0.1f, ImGui::GetIO().DisplaySize.y / 1080.0f); }

// Keeps a card wholly on the screen; one larger than the screen keeps its top-left corner on it. A saved
// place is therefore never negative, which Placement::Custom() reads as "not moved".
Rect Clamp(Rect r) {
	const Rect s = Screen();
	float dx = 0.0f, dy = 0.0f;
	if (r.max.x > s.max.x) dx = s.max.x - r.max.x;
	if (r.min.x + dx < s.min.x) dx = s.min.x - r.min.x;
	if (r.max.y > s.max.y) dy = s.max.y - r.max.y;
	if (r.min.y + dy < s.min.y) dy = s.min.y - r.min.y;
	return Rect(r.min.x + dx, r.min.y + dy, r.max.x + dx, r.max.y + dy);
}

// Where a card goes: its saved place, or the default.
Rect Placed(const Placement& p, const Rect& def) {
	if (!p.Custom()) return def;
	const float k = PlaceScale();
	return Clamp(Rect::XYWH(p.x * k, p.y * k, def.W(), def.H()));
}

// The card's empty space drags it. Submitted after the card's content, so a control under the pointer
// keeps the click (ImGui gives hover to the first item submitted there).
//
// The card follows the point the press landed on, clamped to the screen, and the place kept is the
// place drawn: a pointer pushed past the screen's edge leaves the card at the edge, and coming back
// moves it again at once, with no offset built up out of sight.
// The card being dragged right now, by logical slot (never a raw pointer to a stack Placement).
enum class CardSlot : uint8_t { None, Status, Dock, List, Inspector, Timeline, LiveBar, LiveDeck };
CardSlot s_movingSlot = CardSlot::None;

// Beside `other` when more than a sliver of `r` would lie under it, or off the screen: a place saved in a
// large window can land there in a small one.
Rect Beside(const Rect& r, const Rect& other) {
	const Rect s = Screen();
	const float over = std::min(r.max.x, other.max.x) - std::max(r.min.x, other.min.x);
	const bool rows = r.min.y < other.max.y && r.max.y > other.min.y;
	if (!(rows && over > S(24.0f)) && r.min.x >= s.min.x && r.max.x <= s.max.x) return r;
	const float gap = S(12.0f), left = other.min.x - gap - r.W(), right = other.max.x + gap;
	const bool fitsRight = right + r.W() <= s.max.x;
	const float x = left >= s.min.x ? left : fitsRight ? right : std::max(s.min.x, left);
	return Rect::XYWH(x, r.min.y, r.W(), r.H());
}

void DragCard(const char* id, CardSlot slot, const Rect& r, Placement& p, ShellState& st) {
	const ImGuiID iid = ImGui::GetID(id);
	if (!ImGui::ItemAdd(ImRect(r.min, r.max), iid)) return;
	bool hovered = false, held = false;
	const bool pressed = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hovered, &held, ImGuiButtonFlags_PressedOnClick);
	if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
		p = Placement();
		st.Touch();
		return;
	}
	static ImGuiID s_grabbed = 0;
	static ImVec2 s_grab;
	const ImVec2 m = ImGui::GetIO().MousePos;
	if (pressed) {
		s_grabbed = iid;
		s_grab = ImVec2(m.x - r.min.x, m.y - r.min.y);
	}
	if (held && s_grabbed == iid) {
		const Rect to = Clamp(Rect::XYWH(m.x - s_grab.x, m.y - s_grab.y, r.W(), r.H()));
		if (to.min.x != r.min.x || to.min.y != r.min.y) {
			const float k = PlaceScale();
			p.x = std::max(0.0f, to.min.x / k);
			p.y = std::max(0.0f, to.min.y / k);
			s_movingSlot = slot;
		}
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
	}
	if (ImGui::IsItemDeactivated()) {
		s_grabbed = 0;
		s_movingSlot = CardSlot::None;
		st.Touch();
	}
}

Section* CurrentSection(ShellState& st, Workspace ws) {
	std::string& key = st.section[(int)ws];
	Section* s = FindSection(key.c_str());
	if (!s || s->Space() != ws) {
		s = FirstSection(ws);
		key = s ? s->Key() : "";
	}
	return s;
}

void SelectSection(ShellState& st, Section* s) {
	if (!s) return;
	st.workspace = s->Space();
	st.section[(int)s->Space()] = s->Key();
	st.Touch();
}

void SelectWorkspace(ShellState& st, Workspace ws) {
	if (st.workspace == ws) return;
	st.workspace = ws;
	st.Touch();
}

// ------------------------------------------------------------------------------------- shell actions

const char* GameUiLabel(ShellModel::GameUi g) {
	switch (g) {
	case ShellModel::GameUi::InGame: return T("Game UI: In game");
	case ShellModel::GameUi::Hidden: return T("Game UI: Hidden");
	default: return T("Game UI: Show all");
	}
}

void SetGameUi(Actions& act, ShellModel::GameUi g) {
	switch (g) {
	case ShellModel::GameUi::InGame: act.Run("mirv_filmmaker editor hud game"); break;
	case ShellModel::GameUi::Hidden: act.Run("mirv_filmmaker editor hud hidden"); break;
	default: act.Run("mirv_filmmaker editor hud full"); break;
	}
}

void CycleGameUi(PanelCtx& c) {
	const int next = ((int)c.m.shell.gameUi + 1) % 3;
	SetGameUi(c.act, (ShellModel::GameUi)next);
}

// True view keeps its "another demo version" choice while it is off, so on brings back the same one.
bool& MismatchChoice(PanelCtx& c) { return c.Flag("shell.trueview.mismatch", false); }
void ToggleTrueView(PanelCtx& c) {
	bool& mismatch = MismatchChoice(c);
	if (c.m.shell.trueView && mismatch != c.m.shell.trueViewMismatch) { mismatch = c.m.shell.trueViewMismatch; c.ui.Touch(); }
	c.act.Run("cl_demo_predict %d", c.m.shell.trueView ? 0 : mismatch ? 2 : 1);
}
void ToggleXray(PanelCtx& c) { c.act.Run("mirv_filmmaker xray %s", c.m.shell.xray ? "off" : "on"); }
void ToggleBlackout(PanelCtx& c) { c.act.Run("mirv_filmmaker blackout toggle"); }
// The key that toggles it, as bound now (hud.hide).
const char* BlackoutKey(const Model& m) { return m.hud.movie.keyHide.empty() ? "F8" : m.hud.movie.keyHide.c_str(); }

void SwitchLayout(ShellState& st) {
	st.layout = st.layout == Layout::Studio ? Layout::Viewfinder : Layout::Studio;
	st.Touch();
}

void Exit(PanelCtx& c) {
	c.ui.open = false;
	c.ui.search[0] = '\0';
	c.ui.Touch();
	// In a private match the UI is the test harness's menu: closing it is all there is to do, and the
	// host hands the mouse back to the player.
	if (!c.m.shell.Live()) c.act.Run("mirv_filmmaker editor close");
}

// Resets all in-demo filmmaker edits back to clean defaults: camera paths, follow, scene keys,
// cosmetics, camera/look/effects/nodes/ragdolls config, render overrides, and demo view flags.
// Preserves user-owned assets (saved presets, render output path, and UI layout preferences).
void ResetAllDemo(PanelCtx& c) {
	// Camera workspace: stop live preview/follow and clear authored keys & cosmetic overrides.
	c.act.Run("mirv_filmmaker marker previewstop");
	c.act.Run("mirv_filmmaker camtl clear");
	c.act.Run("mirv_filmmaker follow stop");
	c.act.Run("mirv_filmmaker follow clear");
	c.act.Run("mirv_filmmaker follow reset framing");
	c.act.Run("mirv_filmmaker follow reset tracking");
	c.act.Run("mirv_filmmaker scenekeys clear all");
	c.act.Run("mirv_filmmaker cosmetics clear");
	c.act.Run("mirv_filmmaker cosmetics agentpool clear");

	// Config settings snapshot + per-tab resets (Camera, Effects, World Warp, Nodes, Ragdolls).
	c.act.Run("mirv_filmmaker settings reset all");
	c.act.Run("mirv_filmmaker effects reset camera");
	c.act.Run("mirv_filmmaker effects reset effects");
	c.act.Run("mirv_filmmaker worldwarp reset");
	c.act.Run("mirv_filmmaker nodes reset");
	c.act.Run("mirv_filmmaker effects reset ragdolls");

	// Config -> Look (ray tracing, environment, props, engine sky/sun/clouds, eventfx, altenv).
	Look::ResetRayTracing(c);
	c.act.Run("mirv_filmmaker environment reset all");
	c.act.Run("mirv_relight lighteditor off");
	c.act.Run("mirv_relight lights reset");
	c.act.Run("mirv_filmmaker props clear");
	c.act.Run("mirv_filmmaker props wind 0");
	c.act.Run("mirv_filmmaker effects reset look");
	c.act.Run("mirv_filmmaker eventfx reset");
	c.act.Run("mirv_filmmaker altenv reset");

	// Scene editor, timeline loop, render overrides, and demo view flags.
	c.act.Run("mirv_filmmaker sceneeditor off");
	c.act.Run("mirv_filmmaker loop clear quiet");
	c.act.Run("mirv_filmmaker render pass preview off");
	c.act.Run("mirv_filmmaker render player clear");
	c.act.Run("mirv_filmmaker render clearrange");
	c.act.Run("mirv_filmmaker killfeed name clear");
	c.act.Run("mirv_filmmaker xray off");
	c.act.Run("cl_demo_predict 0");
	c.act.Run("cl_trueview_show_doa_predictions 0");
	c.act.Run("demo_timescale 1");
}

// ------------------------------------------------------------------------------------- the test layout

// Config's sections that work in a private match, mirroring the Config workflow rail order
// (Camera -> Look -> Scene -> Effects -> Nodes -> Bots -> Ragdolls) and excluding demo-only
// Customize. The Camera workspace (paths, follow, scene keys, customize) and Render need a demo.
const std::vector<Section*>& LiveSections() {
	static std::vector<Section*> s_list;
	if (s_list.empty()) {
		const char* const order[] = {
			"config.camera", "config.look", "config.scene", "config.effects", "config.nodes", "config.bots", "config.ragdolls",
		};
		for (const char* k : order)
			if (Section* s = FindSection(k)) s_list.push_back(s);
		// A Config section added later and not named above still shows, at the end (except demo-only customize).
		for (Section* s : Sections())
			if (s->Space() == Workspace::Config && std::strcmp(s->Key(), "config.customize") != 0
				&& std::find(s_list.begin(), s_list.end(), s) == s_list.end())
				s_list.push_back(s);
	}
	return s_list;
}

// The test layout's own cards keep their place in the shell's saved values ("live.<card>.x|y", in 1080p
// px, -1 for the default spot), so Viewfinder's placements stay as they are.
Placement ValuePlace(const ShellState& st, const char* key) {
	Placement p;
	const auto x = st.values.find(std::string(key) + ".x"), y = st.values.find(std::string(key) + ".y");
	if (x != st.values.end() && y != st.values.end()) { p.x = x->second; p.y = y->second; }
	return p;
}

// DragCard for a card whose place lives in the saved values. Double click puts it back.
void DragValueCard(const char* id, CardSlot slot, const Rect& r, const char* key, ShellState& st) {
	Placement p = ValuePlace(st, key);
	const Placement before = p;
	DragCard(id, slot, r, p, st);
	if (p.x != before.x || p.y != before.y) {
		st.values[std::string(key) + ".x"] = p.x;
		st.values[std::string(key) + ".y"] = p.y;
	}
}

// A size the user drags: kept in the shell's saved values in 1080p px at UI size 100% (so it scales with
// the UI like the default does), `def` until it is dragged (or <= 0 sentinel after reset), held within [lo, hi].
float SavedSize(const ShellState& st, const char* key, float def, float lo, float hi) {
	const auto it = st.values.find(key);
	const float raw = (it != st.values.end() && it->second > 0.0f) ? it->second : def;
	return std::clamp(raw, lo, std::max(lo, hi));
}

// The thin strip along a panel's inner edge that resizes it: sideways for a left edge, up and down for
// a top edge. The pointer's travel since the press grows the size by `sign` (-1 when the panel lies
// right of or below the strip), so the edge stays under the pointer. Submitted first in the panel's
// window, so the strip keeps the pointer over the panel's own controls. A double click puts the default
// back (persisting a -1 sentinel so the reset survives restart). Returns true while hovered or held.
bool Splitter(const char* id, const Rect& strip, bool sideways, float sign, ShellState& st, const char* key,
	float current, float lo, float hi) {
	const ImGuiID iid = ImGui::GetID(id);
	if (!ImGui::ItemAdd(ImRect(strip.min, strip.max), iid)) return false;
	bool hovered = false, held = false;
	const bool pressed = ImGui::ButtonBehavior(ImRect(strip.min, strip.max), iid, &hovered, &held, ImGuiButtonFlags_PressedOnClick);
	if (!held) Tooltip(sideways ? T("Drag to resize. Double-click for the default width.")
		: T("Drag to resize. Double-click for the default height."));
	if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
		st.values[key] = -1.0f;
		st.Touch();
		return true;
	}
	static ImGuiID s_id = 0;
	static float s_press = 0.0f, s_from = 0.0f;
	const ImVec2 m = ImGui::GetIO().MousePos;
	const float at = sideways ? m.x : m.y;
	if (pressed) {
		s_id = iid;
		s_press = at;
		s_from = current;
	}
	if (held && s_id == iid) {
		const float v = std::clamp(s_from + sign * (at - s_press) / S(1.0f), lo, std::max(lo, hi));
		if (v != current) st.values[key] = std::round(v);
	}
	if (hovered || held) ImGui::SetMouseCursor(sideways ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
	if (ImGui::IsItemDeactivated()) {
		s_id = 0;
		st.Touch();
	}
	return hovered || held;
}

// The lit edge of a splitter, drawn over the panel's content.
void SplitterEdge(ImDrawList* dl, ImVec2 a, ImVec2 b) {
	dl->PushClipRect(Screen().min, Screen().max, false);
	dl->AddLine(a, b, Acc().base, S(2.0f));
	dl->PopClipRect();
}

const char* LayoutSwitchTip(Layout l) {
	return l == Layout::Studio ? T("Switch to the Viewfinder layout") : T("Switch to the Studio layout");
}

// "de_mirage · Round 8 · Spectating poo" (or shorter tier when narrow, ellipsizing user names only).
const char* ContextLine(const Model& m, float maxW = 0.0f) {
	if (!m.demo.loaded) return T("No demo loaded");
	const DemoModel::Round* r = m.demo.RoundAt(m.demo.tick);
	const int round = r ? r->number : m.demo.round;
	const char* map = m.demo.map.c_str();
	char full[256];
	int n = snprintf(full, sizeof(full), "%s", map);
	if (round > 0 && n >= 0 && n < (int)sizeof(full))
		n += snprintf(full + n, sizeof(full) - n, " \xC2\xB7 %s", TF("Round {0}", round));
	if (!m.demo.spectated.empty() && n >= 0 && n < (int)sizeof(full))
		snprintf(full + n, sizeof(full) - n, " \xC2\xB7 %s", TF("Spectating {0}", m.demo.spectated.c_str()));
	if (maxW <= 0.0f || TextSize(FontRole::Small, full).x <= maxW) return Fmt("%s", full);
	// Drop to map + round when the full line (with spectated player) is too wide.
	if (round > 0) {
		char mid[192];
		snprintf(mid, sizeof(mid), "%s \xC2\xB7 %s", map, TF("Round {0}", round));
		if (TextSize(FontRole::Small, mid).x <= maxW) return Fmt("%s", mid);
	}
	char cut[160];
	return Fmt("%s", Ellipsize(FontRole::Small, map, maxW, cut, (int)sizeof(cut)));
}

// ------------------------------------------------------------------------------------- small parts

// Studio's viewer chips: uses ButtonKind::Toggled while active and ButtonKind::Quiet when off.
bool Chip(const char* id, const Rect& r, const char* label, bool on, const char* note = nullptr, bool enabled = true) {
	return Button(id, r, label, on ? ButtonKind::Toggled : ButtonKind::Quiet, enabled, note);
}

float PillWidth(const char* label, const char* note) {
	float w = TextSize(FontRole::SmallStrong, label).x + S(24.0f);
	if (note && *note) w += S(6.0f) + TextSize(FontRole::Tiny, note).x;
	return w;
}

// Viewfinder's pills: glass, round ends; tinted and outlined in the accent while on. An icon pill has
// no label. Optional `dot` draws a small status pip in the upper-right corner (e.g. active view override).
bool Pill(const char* id, const Rect& r, const char* label, bool on, const char* note = nullptr, Icon icon = Icon::Count,
	const char* tooltip = nullptr, bool dot = false, bool danger = false, bool enabled = true) {
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered = false, held = false, pressed = false;
	if (ImGui::ItemAdd(ImRect(r.min, r.max), iid))
		pressed = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hovered, &held);
	if (!enabled) { hovered = false; held = false; pressed = false; }
	const float hot = Tween(iid + 1, hovered ? 1.0f : 0.0f, Motion::Hover);
	const float rad = r.H() * 0.5f;
	const Surface& s = Surf();
	const Rect sc = Screen();
	dl->PushClipRect(sc.min, sc.max, false);
	BackdropFill(dl, r, s.backdropDim, rad);
	dl->PopClipRect();
	ImU32 fill = on ? Mix(s.bar, Acc().base, 0.22f)
		: (danger ? Mix(s.bar, Ink::DangerSolid, 0.24f * hot) : Mix(s.bar, s.controlHover, hot));
	ImU32 line = on ? Acc().base
		: (danger ? Mix(Ink::DangerLine, Ink::Danger, 0.55f * hot) : s.controlLine);
	if (held && enabled && danger) fill = Mix(s.bar, Ink::DangerSolid, 0.36f);
	if (!enabled) { fill = Fade(fill, 0.55f); line = Fade(line, 0.45f); }
	dl->AddRectFilled(r.min, r.max, fill, rad);
	dl->AddRect(r.min, r.max, line, rad, 0, 1.0f);
	if (icon != Icon::Count) {
		const ImU32 iconCol = on ? Acc().base : (danger ? Ink::Danger : Mix(Ink::Soft, Ink::Strong, hot));
		DrawIcon(dl, icon, r.Center(), S(15.0f), enabled ? iconCol : Fade(iconCol, 0.45f));
		if (dot && !on) dl->AddCircleFilled(ImVec2(r.max.x - S(6.0f), r.min.y + S(6.0f)), S(3.0f), Acc().base);
	} else {
		const float lw = TextSize(FontRole::SmallStrong, label).x;
		const float nw = (note && *note) ? S(6.0f) + TextSize(FontRole::Tiny, note).x : 0.0f;
		const float x = r.Center().x - (lw + nw) * 0.5f;
		const ImU32 labelCol = danger ? Mix(Ink::Danger, Ink::Strong, 0.25f * hot) : Ink::Strong;
		TextIn(dl, FontRole::SmallStrong, Rect(x, r.min.y, x + lw, r.max.y), enabled ? labelCol : Fade(labelCol, 0.45f), label, 0.0f);
		if (nw > 0.0f) TextIn(dl, FontRole::Tiny, Rect(x + lw + S(6.0f), r.min.y, r.max.x, r.max.y), Ink::Muted, note, 0.0f);
	}
	if (tooltip && hovered) Tooltip(tooltip);
	return pressed;
}

// "SOURCE:MVM", the colon in the workspace accent.
float BrandWidth() {
	return CaptionWidth("SOURCE", 2.4f, FontRole::BodyBold) + CaptionWidth(":", 2.4f, FontRole::BodyBold)
		+ CaptionWidth("MVM", 2.4f, FontRole::BodyBold);
}

void Brand(ImDrawList* dl, ImVec2 pos) {
	Caption(dl, pos, Ink::Strong, "SOURCE", 2.4f, FontRole::BodyBold);
	pos.x += CaptionWidth("SOURCE", 2.4f, FontRole::BodyBold);
	Caption(dl, pos, Acc().base, ":", 2.4f, FontRole::BodyBold);
	pos.x += CaptionWidth(":", 2.4f, FontRole::BodyBold);
	Caption(dl, pos, Ink::Strong, "MVM", 2.4f, FontRole::BodyBold);
}

float LineH(FontRole role) { return TextSize(role, "Ag").y; }

// Studio's shortcut block: a caption, then key caps and actions, one per line.
float ShortcutsBlockH(int n) { return n > 0 ? S(32.0f) + S(Metric::ShortcutH) * (float)n + S(14.0f) : 0.0f; }

void ShortcutsBlock(ImDrawList* dl, const Rect& r, const Shortcut* keys, int n) {
	if (n <= 0) return;
	dl->AddLine(r.min, ImVec2(r.max.x, r.min.y), Surf().line, 1.0f);
	const float x = r.min.x + S(Metric::PadX);
	Caption(dl, ImVec2(x, r.min.y + (S(32.0f) - LineH(FontRole::Caption)) * 0.5f), Ink::Muted, T("Shortcuts"));
	float y = r.min.y + S(32.0f);
	for (int i = 0; i < n; ++i) {
		ShortcutRow(dl, Rect(x, y, r.max.x - S(Metric::PadX), y + S(Metric::ShortcutH)), keys[i].keys, keys[i].nKeys,
			T(keys[i].action));
		y += S(Metric::ShortcutH);
	}
}

// Viewfinder's hint line: "K place  J play path  ...", wrapped to the width. Returns its height.
float ShortcutHints(ImDrawList* dl, const Rect& r, const Shortcut* keys, int n, bool draw) {
	if (n <= 0) return 0.0f;
	const float lh = LineH(FontRole::Small) + S(6.0f);
	float x = r.min.x, y = r.min.y;
	for (int i = 0; i < n; ++i) {
		char k[64] = {};
		int kn = 0;
		for (int j = 0; j < keys[i].nKeys; ++j)
			kn += snprintf(k + kn, sizeof(k) - kn, "%s%s", j ? "+" : "", keys[i].keys[j]);
		const char* action = T(keys[i].action);
		const float kw = TextSize(FontRole::SmallStrong, k).x;
		const float aw = TextSize(FontRole::Small, action).x;
		const float w = kw + S(5.0f) + aw;
		if (x > r.min.x && x + w > r.max.x) { x = r.min.x; y += lh; }
		if (draw) {
			Text(dl, FontRole::SmallStrong, ImVec2(x, y), Ink::Strong, k);
			Text(dl, FontRole::Small, ImVec2(x + kw + S(5.0f), y), Ink::Muted, action);
		}
		x += w + S(12.0f);
	}
	return y + lh - r.min.y;
}

// Reads one UTF-8 letter and moves `p` past it, in lower case: Latin, Greek and Cyrillic, so a Russian
// search finds a word that starts with a capital.
unsigned FoldedChar(const char*& p) {
	unsigned ch = 0;
	p += std::max(1, ImTextCharFromUtf8(&ch, p, nullptr));
	if (ch < 0x80) return (unsigned)std::tolower((int)ch);
	if ((ch >= 0xC0 && ch <= 0xDE && ch != 0xD7) || (ch >= 0x391 && ch <= 0x3A9) || (ch >= 0x410 && ch <= 0x42F)) return ch + 32;
	if (ch >= 0x400 && ch <= 0x40F) return ch + 80;
	return ch;
}

bool StartsWithNoCase(const char* hay, const char* needle) {
	if (!needle || !*needle) return true;
	if (!hay) return false;
	const char* a = hay;
	const char* b = needle;
	while (*b) {
		if (!*a || FoldedChar(a) != FoldedChar(b)) return false;
	}
	return true;
}

bool ContainsNoCase(const char* hay, const char* needle) {
	if (!needle || !*needle) return true;
	if (!hay) return false;
	while (*hay) {
		const char* a = hay;
		const char* b = needle;
		bool same = true;
		while (same && *b) same = *a && FoldedChar(a) == FoldedChar(b);
		if (same) return true;
		FoldedChar(hay);
	}
	return false;
}

// Search words for the settings each section holds, by Section::Key(): mostly the labels of its own
// controls, so they are already translated. Keep them in step with the section.
struct SectionWords { const char* key; const char* words[36]; };
const SectionWords kSearchWords[] = {
	{ "camera.path", { TX("FOV"), TX("Roll"), TX("Lens"), TX("Speed"), TX("Ease"), TX("Timing"), TX("Dolly zoom"),
		TX("Follow cuts"), TX("Curve"), TX("Key table"), TX("Pause on add"), TX("Duration") } },
	{ "camera.follow", { TX("Target"), TX("Aim"), TX("Framing"), TX("Tracking"), TX("Bone picker"), TX("Mount"),
		TX("Offset"), TX("On death"), TX("Lock vertical aim"), TX("Keep clear of the body") } },
	{ "camera.scenekeys", { TX("TIME OF DAY"), TX("KEYS & HISTORY") } },
	{ "camera.customize", { TX("Loadout"), TX("Agents"), TX("Knife"), TX("Gloves"), TX("skins"), TX("OG viewmodel") } },
	{ "config.customize", { TX("Loadout"), TX("Agents"), TX("Knife"), TX("Gloves"), TX("skins"), TX("OG viewmodel") } },
	{ "config.camera", { TX("Field of view"), TX("Weapon FOV"), TX("Viewmodel"), TX("First-person legs"),
		TX("Depth of field"), TX("Bokeh"), TX("Focus distance"), TX("Aperture"), TX("Focal length"), TX("Lens flare"),
		TX("Lens rain"), TX("Lens dirt"), TX("Camera Shake"), TX("Handheld camera"), TX("Smooth view"),
		TX("Weapon recoil"), TX("Weapon bob"), TX("Left-handed"), TX("Fisheye Lens"), TX("Strafe Tilt"), TX("Breathing") } },
	{ "config.look", { TX("Ray Tracing"), TX("Eevee"), TX("Cycles"), TX("GI"), TX("Reflections"), TX("Path-traced reflections"), TX("Sharpness"),
		TX("Sky"), TX("HDRI"), TX("Tone map"), TX("Volumetric"), TX("Wetness"), TX("Puddles"), TX("Debris"),
		TX("Fog"), TX("Lighting"), TX("Weather"), TX("Sun"), TX("Time of day"), TX("Skybox"),
		TX("Clouds"), TX("Moon"), TX("Stars"), TX("Rain"), TX("Snow"), TX("Sand"), TX("Storm"), TX("Shadows"), TX("Exposure"), TX("Bloom"),
		TX("Vignette"), TX("Film grain"), TX("Contrast"), TX("Saturation"), TX("Color") } },
	{ "config.effects", { TX("Smoke"), TX("Flashbang"), TX("HE grenade"), TX("Molotov"), TX("Bullet tracers"),
		TX("Bullet impacts"), TX("Muzzle & shells"), TX("Nade trails"), TX("World tint"), TX("Little Planet"),
		TX("Inception"), TX("Money on headshot") } },
	{ "config.nodes", { TX("Color Grade"), TX("Depth Blur"), TX("Chromatic Aberration"), TX("Letterbox"), TX("Glitch"),
		TX("VHS tape"), TX("Outline"), TX("Night Vision"), TX("Thermal"), TX("Film Grain") } },
	{ "config.ragdolls", { TX("Physics"), TX("Gravity"), TX("Death animations"), TX("Death weapon"), TX("Reactions"),
		TX("Twitches"), TX("Writhing"), TX("Natural eye reactions") } },
	{ "config.bots", { TX("Record and play"), TX("Takes"), TX("Animations"), TX("Place props"), TX("Gun randomness") } },
	{ "config.scene", { TX("Add actor"), TX("Animation cues"), TX("Props"), TX("Fly camera"), TX("Gizmo") } },
	{ "render", { TX("codec"), TX("Encoder"), TX("Bitrate"), TX("Quality"), TX("Frame rate"), TX("MP4"), TX("Folder"),
		TX("RANGE"), TX("Passes"), TX("Depth"), TX("Matte"), TX("Green-screen sky"), TX("GAME HUD"), TX("crosshair"),
		TX("Kill feed"), TX("Blood"), TX("After Effects camera"), TX("BLENDER EXPORT"), TX("Play a sound") } },
};

// The section's first search word (English) holding needle, in the shown language or in English; nullptr
// when none.
const char* MatchedWord(const char* sectionKey, const char* needle) {
	if (strlen(needle) < 2) return nullptr; // one letter is in nearly every section
	for (const SectionWords& s : kSearchWords) {
		if (strcmp(s.key, sectionKey) != 0) continue;
		for (const char* word : s.words)
			if (word && (ContainsNoCase(T(word), needle) || ContainsNoCase(word, needle))) return word;
	}
	return nullptr;
}

// The inspector's title with its note, cut with an ellipsis at `right`, where the head's buttons start.
void HeadTitle(ImDrawList* dl, ImVec2 at, float right, const char* title, const char* note, ImU32 ink, ImU32 noteInk) {
	char cut[160], cutNote[160];
	const char* shown = Ellipsize(FontRole::Title, title, right - at.x, cut, (int)sizeof(cut));
	Text(dl, FontRole::Title, at, ink, shown);
	const float nx = at.x + TextSize(FontRole::Title, shown).x + S(6.0f);
	if (!note || !*note || right - nx < S(24.0f)) return; // a long title leaves the note no room
	Text(dl, FontRole::BodyStrong, ImVec2(nx, at.y + LineH(FontRole::Title) - LineH(FontRole::BodyStrong) - S(1.0f)), noteInk,
		Ellipsize(FontRole::BodyStrong, note, right - nx, cutNote, (int)sizeof(cutNote)));
}

} // namespace

void ResetLayout(ShellState& st) {
	st.status = Placement();
	st.dock = Placement();
	st.list = Placement();
	st.inspector = Placement();
	st.timeline = Placement();
	st.timelineExpanded = false;
	st.listOpen = true;
	st.flags["studio.inspCollapsed"] = false;
	st.flags["studio.tlSlim"] = false;
	static const char* const kResetVals[] = {
		"studio.listW", "studio.inspW", "studio.timelineH",
		"vf.inspW", "vf.inspH", "vf.listW", "vf.listH",
		"live.bar.x", "live.bar.y", "live.deck.x", "live.deck.y",
	};
	for (const char* k : kResetVals) st.values[k] = -1.0f;
	st.Touch();
}

// ============================================================================================ Frame

void Shell::Frame(const Model& m, Actions& act, ShellState& st) {
	st.timelineKeys = 0; // set again by the timeline when it draws
	const Rect scr = Screen();
	m_gameRect = scr;
	m_gameFramed = false;
	m_visible = false;

	// The render feature holds its live preview and its encoder probe until the Render workspace is
	// showing, as it did for the old page: tell it when that changes. A running render hides the UI but
	// keeps the workspace open.
	const bool renderShown = st.open && st.workspace == Workspace::Render && m.shell.demoPlaying;
	if (renderShown != m_renderShown) {
		m_renderShown = renderShown;
		act.Run(renderShown ? "mirv_filmmaker render open" : "mirv_filmmaker render close");
	}

	// A private match always uses the test layout, drawn with Viewfinder's floating cards; its
	// workspace is Config (the host shows nothing else there).
	const bool live = m.shell.Live();
	if (st.workspace != Workspace::Render) m_beforeRender = st.workspace;
	Scope scope;
	scope.layout = live ? Layout::Viewfinder : st.layout;
	scope.workspace = live ? Workspace::Config : st.workspace;
	scope.reducedMotion = st.reducedMotion;
	SetScope(scope);
	PanelCtx c{ m, act, st };

	// A section that stops showing (another one picked, the UI closed) ends its tools first.
	// Respect the user's explicit listOpen state across section switches rather than force-reopening it.
	Section* const shown = st.open ? CurrentSection(st, st.workspace) : nullptr;
	if (m_shown != shown) {
		if (m_shown) m_shown->Leave(c);
	}
	m_shown = shown;

	// Resolve a pending group queued by NavigateTo() once the target section is active (auto-expires
	// after pendingGroupFrames so stale or missing ids never linger).
	if (!st.pendingGroup.empty()) {
		if (shown && st.pendingGroupFrames > 0) {
			const InspectorTab* tabs = nullptr;
			const int nTabs = shown->Tabs(c, tabs);
			bool matched = false;
			const size_t len = st.pendingGroup.size();
			for (int i = 0; nTabs >= 2 && i < nTabs && !matched; ++i) {
				const char* g = tabs[i].groups;
				for (const char* p = g; p && (p = std::strstr(p, st.pendingGroup.c_str())) != nullptr; p += len) {
					if ((p == g || p[-1] == ' ') && (p[len] == ' ' || p[len] == '\0')) { matched = true; break; }
				}
			}
			ShowGroup(c, st.pendingGroup.c_str());
			if (matched || nTabs < 2 || st.pendingGroupFrames <= 1) {
				st.pendingGroup.clear();
				st.pendingGroupFrames = 0;
			} else {
				--st.pendingGroupFrames;
			}
		} else {
			st.pendingGroup.clear();
			st.pendingGroupFrames = 0;
		}
	}

	// A render records the clean frame, and blackout (F8) clears every overlay, ours included. The HUDs
	// still draw on their own while the editor is closed.
	if (!st.open || m.shell.capturing || m.shell.blackout) {
		SetBackdrop(scr.max, scr.W() / std::max(1.0f, scr.H()), false);
		DrawHuds(c);
		return;
	}
	m_visible = true;

	Keys(c);
	if (!st.open) { // Esc closed it
		m_visible = false;
		DrawHuds(c);
		return;
	}

	if (live) Live(c);
	else if (st.layout == Layout::Studio) Studio(c);
	else Viewfinder(c);
	DrawHuds(c);
}

// The HUDs (UiHud.h) over the game picture. Display-only ones draw on the background list, so they sit
// under every panel; an interactive one keeps the pointer for the UI while it shows.
void Shell::DrawHuds(PanelCtx& c) {
	if (c.m.shell.worldCovered) return;
	const bool capturing = c.m.shell.capturing;
	for (Hud* h : Huds()) {
		if (c.m.shell.blackout && !h->InBlackout(c)) continue;
		if (!h->Visible(c)) continue;
		if (capturing && !h->InRenders(c)) continue;
		if (!capturing && h->Interactive(c)) m_visible = true;
		h->Draw(c, m_gameRect);
	}
}

// Keys the shell owns: Ctrl+K searches (in Demo layouts); Esc goes back one LIFO layer a press.
// From the top: an armed preset confirm inside PresetsPopup, an open popup, a text field being typed
// in, the section's tool (placing, dragging), the search, a playing camera path, an expanded Viewfinder
// timeline, the Render workspace (back to the one before it), and last the editor itself.
// (Blackout is ahead of all of them: it hides the UI, so MovieMode.cpp takes that Esc.)
void Shell::Keys(PanelCtx& c) {
	ImGuiIO& io = ImGui::GetIO();
	const bool live = c.m.shell.Live();
	if (!live && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_K, false)) c.ui.focusSearch = true;
	if (!ImGui::IsKeyPressed(ImGuiKey_Escape, false)) return;
	if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
		// A field in the popup takes the press itself.
		if (!io.WantTextInput) {
			if (!m_presetAsk.empty()) m_presetAsk.clear();
			else ImGui::ClosePopupToLevel(ImGui::GetCurrentContext()->OpenPopupStack.Size - 1, true);
		}
		return;
	}
	if (io.WantTextInput && !m_searchTyping) return; // the field being typed in takes it
	if (m_shown && !io.WantTextInput && m_shown->Escape(c)) return;
	if (c.ui.search[0]) { c.ui.search[0] = '\0'; ImGui::ClearActiveID(); }
	else if (ImGui::IsAnyItemActive()) return;
	else if (!live && c.m.path.live) c.act.Run("mirv_filmmaker marker previewstop");
	else if (!live && c.ui.layout == Layout::Viewfinder && c.ui.timelineExpanded) {
		c.ui.timelineExpanded = false;
		c.ui.Touch();
	}
	else if (!live && c.ui.workspace == Workspace::Render) {
		// A running render keeps its workspace: its Cancel button is the way out.
		if (!c.m.render.jobActive) SelectWorkspace(c.ui, m_beforeRender);
	}
	else Exit(c);
}

// ============================================================================================ Search

void Shell::Search(PanelCtx& c, const Rect& field, const char* hint) {
	ShellState& st = c.ui;
	const bool focus = st.focusSearch;
	st.focusSearch = false;
	if (SearchField("search", field, st.search, (int)sizeof(st.search), hint, T("Ctrl K"), focus)) m_searchPick = 0;
	m_searchTyping = ImGui::IsItemActive();
	const bool typing = m_searchTyping || ImGui::IsItemDeactivated();
	if (!st.search[0]) return;

	// Trim leading/trailing whitespace so accidental spaces do not produce false "No matches".
	std::string query = st.search;
	while (!query.empty() && query.back() == ' ') query.pop_back();
	const size_t firstNonSpace = query.find_first_not_of(' ');
	if (firstNonSpace == std::string::npos) return;
	query.erase(0, firstNonSpace);
	const char* needle = query.c_str();

	// What can be found: prefix section matches first, then substring section/workspace matches,
	// then settings each section holds (MatchedWord), then the shell's own actions.
	struct Hit { const char* name; const char* where; Section* sec; int action; const char* word = nullptr; };
	Hit hits[28];
	int n = 0;
	auto hasSec = [&](Section* s) {
		for (int i = 0; i < n; ++i)
			if (hits[i].sec == s) return true;
		return false;
	};
	for (Section* s : Sections()) {
		if (n >= 20) break;
		const char* name = T(s->Label());
		if (StartsWithNoCase(name, needle) || StartsWithNoCase(s->Label(), needle))
			hits[n++] = { name, T(SpaceLabel(s->Space())), s, -1 };
	}
	for (Section* s : Sections()) {
		if (n >= 20) break;
		if (hasSec(s)) continue;
		const char* name = T(s->Label());
		if (ContainsNoCase(name, needle) || ContainsNoCase(s->Label(), needle)
			|| ContainsNoCase(T(SpaceLabel(s->Space())), needle))
			hits[n++] = { name, T(SpaceLabel(s->Space())), s, -1 };
	}
	for (Section* s : Sections()) {
		if (n >= 20) break;
		if (hasSec(s)) continue;
		if (const char* word = MatchedWord(s->Key(), needle))
			hits[n++] = { T(s->Label()), Fmt("%s \xC2\xB7 %s", T(SpaceLabel(s->Space())), T(word)), s, -1, word };
	}
	const char* actions[] = {
		st.layout == Layout::Studio ? T("Switch to the Viewfinder layout") : T("Switch to the Studio layout"),
		T("True view"), T("X-ray"), T("Blackout"), T("Game UI"), T("Config presets"),
		st.listOpen ? T("Hide the list") : T("Show the list"), T("Reset to defaults"), T("Exit"),
		"Reset all",
	};
	for (int i = 0; i < 10 && n < 28; ++i) {
		if (i == 9 && (!c.m.shell.demoPlaying || c.m.render.jobActive)) continue;
		if (ContainsNoCase(actions[i], needle)) hits[n++] = { actions[i], T("Action"), nullptr, i };
	}
	m_searchPick = n > 0 ? std::clamp(m_searchPick, 0, n - 1) : 0;

	bool run = false;
	if (typing && n > 0) {
		if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) m_searchPick = (m_searchPick + 1) % n;
		if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) m_searchPick = (m_searchPick + n - 1) % n;
		if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) run = true;
	}

	// The results, under the field, above every panel.
	const float rowH = S(34.0f);
	const float w = std::max(field.W(), S(320.0f));
	const float h = S(8.0f) + std::max(1, n) * rowH + S(8.0f);
	float x = field.min.x;
	if (x + w > Screen().max.x - S(8.0f)) x = Screen().max.x - S(8.0f) - w;
	const Rect box = Rect::XYWH(x, field.max.y + S(6.0f), w, h);
	BeginPanel("##shell.search", box);
	ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Surface& s = Surf();
	const float rad = S(s.popupRadius);
	Chrome(dl, box, rad, s.popup);
	dl->AddLine(ImVec2(box.min.x + rad, box.min.y + 1.0f), ImVec2(box.max.x - rad, box.min.y + 1.0f), s.topRim, 1.0f);
	if (n == 0) {
		TextIn(dl, FontRole::Body, Rect(box.min.x + S(14.0f), box.min.y, box.max.x, box.max.y), Ink::Muted, T("No matches"));
	}
	for (int i = 0; i < n; ++i) {
		const Rect r(box.min.x + S(4.0f), box.min.y + S(8.0f) + rowH * i, box.max.x - S(4.0f), box.min.y + S(8.0f) + rowH * (i + 1));
		ImGui::PushID(i);
		const ImGuiID iid = ImGui::GetID("hit");
		bool hovered = false, held = false;
		bool pressed = false;
		if (ImGui::ItemAdd(ImRect(r.min, r.max), iid)) pressed = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hovered, &held);
		ImGui::PopID();
		if (hovered) m_searchPick = i;
		if (i == m_searchPick) {
			dl->AddRectFilled(r.min, r.max, Acc().tint, S(s.controlRadius));
			dl->AddRectFilled(ImVec2(r.min.x, r.min.y + S(5.0f)), ImVec2(r.min.x + S(2.5f), r.max.y - S(5.0f)), Acc().base, S(1.5f));
		}
		const Rect tr(r.min.x + S(10.0f), r.min.y, r.max.x - S(10.0f), r.max.y);
		TextIn(dl, FontRole::BodyStrong, tr, i == m_searchPick ? Ink::Strong : Ink::Body, hits[i].name, 0.0f);
		TextIn(dl, FontRole::Small, tr, Ink::Muted, hits[i].where, 1.0f);
		if (pressed) { m_searchPick = i; run = true; }
	}
	EndPanel();

	// Dismiss the search results dropdown when the user clicks anywhere outside the field and box.
	const ImVec2 mp = ImGui::GetIO().MousePos;
	const bool clickedOutside = (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
		&& !box.Contains(mp) && !field.Contains(mp);
	if (clickedOutside && !run) {
		st.search[0] = '\0';
		ImGui::ClearActiveID();
		return;
	}

	if (run && n > 0) {
		const Hit& hit = hits[m_searchPick];
		if (hit.sec) {
			SelectSection(st, hit.sec);
			if (hit.word) ShowTabFor(c, *hit.sec, hit.word);
		} else switch (hit.action) {
			case 0: SwitchLayout(st); break;
			case 1: ToggleTrueView(c); break;
			case 2: ToggleXray(c); break;
			case 3: ToggleBlackout(c); break;
			case 4: CycleGameUi(c); break;
			case 5: m_openPresets = true; break;
			case 6: st.listOpen = !st.listOpen; st.Touch(); break;
			case 7: ResetLayout(st); break;
			case 8: Exit(c); break;
			case 9: m_openResetAll = true; break;
			default: break;
		}
		st.search[0] = '\0';
		ImGui::ClearActiveID();
	}
}

// ============================================================================================ Popups

// A bar's popup: a card under its button (over it when the bar was dragged to the bottom), right edges in
// line. Opened with ImGui::OpenPopup(id) in the same ID scope; EndPopup closes the frame when true.
static bool BeginBarPopup(const char* id, const Rect& anchor, float w, float h, Rect& box) {
	const Rect scr = Screen();
	const float edge = S(8.0f);
	const float x = std::max(scr.min.x + edge, std::min(anchor.max.x - w, scr.max.x - edge - w));
	float y = anchor.max.y + edge;
	if (y + h > scr.max.y - edge) y = std::max(scr.min.y + edge, anchor.min.y - edge - h);
	box = Rect::XYWH(x, y, w, h);
	ImGui::SetNextWindowPos(box.min);
	ImGui::SetNextWindowSize(ImVec2(w, h));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
	ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(0, 0, 0, 0));
	const bool open = ImGui::BeginPopup(id, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav);
	ImGui::PopStyleColor();
	ImGui::PopStyleVar(2);
	if (open) {
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const Surface& s = Surf();
		const float rad = S(s.popupRadius);
		Chrome(dl, box, rad, s.popup);
		dl->AddLine(ImVec2(box.min.x + rad, box.min.y + 1.0f), ImVec2(box.max.x - rad, box.min.y + 1.0f), s.topRim, 1.0f);
	}
	return open;
}

static void PopupTitle(Column& col, const char* title) {
	const Rect r = col.Take(18.0f);
	Caption(ImGui::GetWindowDrawList(), ImVec2(r.min.x, r.Center().y - LineH(FontRole::Caption) * 0.5f), Ink::Muted, title);
	col.Gap(6.0f);
}

// The gear's popup: interface preferences (layout, UI size, motion, layout reset) separated by
// proximity + hairline from in-game view overrides (game HUD, true view options, blackout).
void Shell::DisplayPopup(PanelCtx& c, const Rect& anchor) {
	ShellState& st = c.ui;
	const bool demo = !c.m.shell.Live(); // true view replays a demo's own predictions
	const float rows = demo ? 9.0f : 6.0f;
	const float groupSep = S(14.0f);
	const float h = S(14.0f) + S(18.0f) + S(6.0f) + (S(Metric::RowH) + S(Metric::RowGap)) * rows + groupSep + S(12.0f);
	Rect box;
	if (!BeginBarPopup("display", anchor, S(360.0f), h, box)) return;

	Column col(Rect(box.min.x, box.min.y + S(14.0f), box.max.x, box.max.y));
	PopupTitle(col, T("Display"));
	{
		const char* labels[] = { T("Studio"), T("Viewfinder") };
		int v = (int)st.layout;
		if (SegmentedRow("layout", col, T("Layout"), labels, 2, v)) { st.layout = (Layout)v; st.Touch(); }
	}
	{
		static const float kSizes[] = { 0.75f, 0.875f, 1.0f, 1.125f, 1.25f, 1.5f };
		int cur = 2;
		for (int i = 0; i < 6; ++i) if (std::fabs(kSizes[i] - st.uiSize) < 0.01f) cur = i;
		const int d = StepperRow("size", col, T("UI size"), Fmt("%d%%", (int)std::lround(st.uiSize * 100.0f)));
		if (d != 0) { st.uiSize = kSizes[std::clamp(cur + d, 0, 5)]; st.Touch(); }
	}
	{
		bool rm = st.reducedMotion;
		if (SwitchRow("motion", col, T("Reduced motion"), rm, rm ? T("On") : T("Off"))) { st.reducedMotion = rm; st.Touch(); }
	}
	{
		const char* labels[] = { T("Reset") };
		const ButtonKind kinds[] = { ButtonKind::Quiet };
		if (ButtonsRow("resetlayout", col, T("Window layout"), labels, kinds, 1) == 0) ResetLayout(st);
	}
	// Group break (>=2x row gap) separating UI preferences from CS2 view overrides.
	{
		col.Gap(6.0f);
		const float ly = col.Y();
		ImGui::GetWindowDrawList()->AddLine(ImVec2(col.Left(), ly), ImVec2(col.Right(), ly), Surf().line, 1.0f);
		col.Gap(8.0f);
	}
	{
		const char* labels[] = { T("Show all"), T("In game"), T("Hidden") };
		int v = (int)c.m.shell.gameUi;
		if (SegmentedRow("gameui", col, T("Game UI"), labels, 3, v)) SetGameUi(c.act, (ShellModel::GameUi)v);
	}
	if (demo) {
		const ShellModel& m = c.m.shell;
		bool on = m.trueView;
		if (SwitchRow("trueview", col, T("True view"), on)) ToggleTrueView(c);
		Tooltip(T("Smooths player movement between ticks. It changes what the video shows."));
		// Subordinate True View child toggles via subtle left indent.
		Column sub(Rect(box.min.x + S(12.0f), col.Y(), box.max.x, box.max.y));
		bool doa = m.trueViewDoa;
		if (SwitchRow("doa", sub, T("Include DOA actions"), doa, nullptr, m.trueView))
			c.act.Run("cl_trueview_show_doa_predictions %d", m.trueViewDoa ? 0 : 1);
		Tooltip(T("Predict dead-or-alive actions (needs True View)."));
		bool mismatch = m.trueView ? m.trueViewMismatch : MismatchChoice(c);
		if (SwitchRow("mismatch", sub, T("Allow demo mismatch versions"), mismatch, nullptr, m.trueView)) {
			MismatchChoice(c) = !m.trueViewMismatch;
			st.Touch();
			c.act.Run("cl_demo_predict %d", m.trueViewMismatch ? 1 : 2);
		}
		Tooltip(T("Apply True View even on a mismatched demo build."));
		col.Gap(sub.Used() / Scale());
	}
	{
		bool b = c.m.shell.blackout;
		if (SwitchRow("blackout", col, T("Blackout"), b, BlackoutKey(c.m))) ToggleBlackout(c);
	}
	ImGui::EndPopup();
}

// The config presets' names go into a console line and name a folder: ASCII letters, digits, space, - and _
// (ValidPresetName, Config/FilmmakerSettingsStore.cpp).
static int PresetNameFilter(ImGuiInputTextCallbackData* d) {
	const ImWchar ch = d->EventChar;
	return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == ' ' || ch == '-' || ch == '_' ? 0 : 1;
}

// Everything set in Config under a name: save it, load it back, delete it. Loading replaces what is set now
// and has no undo, so it asks first, as deleting does.
void Shell::PresetsPopup(PanelCtx& c, const Rect& anchor) {
	const std::vector<std::string>& all = c.m.shell.configPresets;
	const int kRows = 8; // more than these scroll
	const float popupW = S(360.0f);
	const float step = S(Metric::RowH) + S(Metric::RowGap);
	const float listH = step * (float)std::min((int)all.size(), kRows);
	const float innerW = popupW - S(Metric::PadX) * 2.0f;
	const float smallLH = LineH(FontRole::Small) * 1.3f;
	// Compute deterministic height before BeginBarPopup so arming confirmation never jumps 1 frame late.
	float bodyH = step; // name + save row
	if (all.empty()) {
		const char* s0[8]; const char* e0[8];
		const int nL = std::max(1, WrapLines(FontRole::Small, T("No saved presets yet."), innerW, s0, e0, 8));
		bodyH += (float)nL * smallLH + S(Metric::RowGap + 4.0f);
	} else {
		bodyH += listH;
	}
	if (!m_presetAsk.empty()) {
		const char* q = m_presetAskDelete ? TF("Delete the preset {0}?", m_presetAsk.c_str())
			: TF("Load {0}? It replaces everything set in Config.", m_presetAsk.c_str());
		const char* s0[8]; const char* e0[8];
		const int nL = std::max(1, WrapLines(FontRole::Small, q, innerW, s0, e0, 8));
		bodyH += S(4.0f) + (float)nL * smallLH + S(Metric::RowGap + 4.0f) + step;
	}
	const float h = S(14.0f + 18.0f + 6.0f + 12.0f) + bodyH;
	Rect box;
	if (!BeginBarPopup("presets", anchor, popupW, h, box)) {
		m_presetAsk.clear();
		return;
	}
	if (ImGui::IsWindowAppearing()) snprintf(m_presetName, sizeof(m_presetName), "%s", c.m.shell.configPreset.c_str());
	ImDrawList* dl = ImGui::GetWindowDrawList();
	Column col(Rect(box.min.x, box.min.y + S(14.0f), box.max.x, box.max.y));
	PopupTitle(col, T("Config presets"));

	const float bh = S(Surf().controlH), gap = S(6.0f);
	{
		std::string name = m_presetName;
		while (!name.empty() && name.back() == ' ') name.pop_back();
		name.erase(0, std::min(name.find_first_not_of(' '), name.size()));
		const Rect row = col.Row();
		const float bw = ButtonWidth(T("Save"));
		const float y = row.Center().y - bh * 0.5f;
		bool save = TextField("name", Rect(row.min.x, row.min.y, row.max.x - bw - gap, row.max.y), m_presetName,
			(int)sizeof(m_presetName), T("Name this preset"), true,
			ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCharFilter, PresetNameFilter);
		save = Button("save", Rect(row.max.x - bw, y, row.max.x, y + bh), T("Save"), ButtonKind::Primary, !name.empty()) || save;
		Tooltip(T("Saves everything set in Config under this name. A preset with the same name is replaced."));
		if (save && !name.empty()) {
			c.act.Run("mirv_filmmaker settings preset save \"%s\"", name.c_str());
			m_presetAsk.clear();
		}
	}

	if (all.empty()) NoteRow(col, T("No saved presets yet."));
	else {
		const Rect area = col.Take(listH / Scale());
		const float right = area.max.x - ((int)all.size() > kRows ? S(12.0f) : 0.0f); // the scroll bar's room
		const float scroll = BeginScroll("list", area);
		for (size_t i = 0; i < all.size(); ++i) {
			const Rect row = Rect::XYWH(area.min.x, area.min.y - scroll + step * (float)i, right - area.min.x, S(Metric::RowH));
			if (row.max.y < area.min.y || row.min.y > area.max.y) continue;
			const std::string& name = all[i];
			ImGui::PushID((int)i);
			const float y = row.Center().y - bh * 0.5f, lw = ButtonWidth(T("Load"));
			const Rect text(row.min.x, row.min.y, right - bh - gap - lw - gap, row.max.y);
			char cut[96];
			const char* shown = Ellipsize(FontRole::BodyStrong, name.c_str(), text.W(), cut, (int)sizeof(cut));
			TextIn(dl, FontRole::BodyStrong, text, name == c.m.shell.configPreset ? Acc().base : Ink::Body, shown);
			if (name != shown && ImGui::ItemAdd(ImRect(text.min, text.max), ImGui::GetID("name"))) Tooltip(name.c_str());
			if (Button("load", Rect(right - bh - gap - lw, y, right - bh - gap, y + bh), T("Load"), ButtonKind::Quiet)) {
				m_presetAsk = name;
				m_presetAskDelete = false;
			}
			if (IconButton("delete", Rect(right - bh, y, right, y + bh), Icon::Trash, ButtonKind::Quiet)) {
				m_presetAsk = name;
				m_presetAskDelete = true;
			}
			Tooltip(T("Delete this preset"));
			ImGui::PopID();
		}
		EndScroll("list", area, step * (float)all.size());
	}

	if (!m_presetAsk.empty()) {
		// The answers sit under the list, away from the button that asked.
		col.Gap(4.0f);
		NoteRow(col, m_presetAskDelete ? TF("Delete the preset {0}?", m_presetAsk.c_str())
			: TF("Load {0}? It replaces everything set in Config.", m_presetAsk.c_str()), Ink::Warn);
		const char* labels[2] = { m_presetAskDelete ? T("Delete for good") : T("Load"), m_presetAskDelete ? T("Keep it") : T("Cancel") };
		const ButtonKind kinds[2] = { m_presetAskDelete ? ButtonKind::DangerFill : ButtonKind::Primary, ButtonKind::Plain };
		const int hit = ButtonsRow("ask", col, "", labels, kinds, 2);
		if (hit == 0) {
			c.act.Run("mirv_filmmaker settings preset %s \"%s\"", m_presetAskDelete ? "delete" : "load", m_presetAsk.c_str());
			if (!m_presetAskDelete) ImGui::CloseCurrentPopup(); // the picture shows the result
		}
		if (hit >= 0) m_presetAsk.clear();
	}
	ImGui::EndPopup();
}

// Confirmation popup for the in-demo top-bar Reset all button. Transient (not persisted): dismisses
// on Cancel, click-outside, Esc (Shell::Keys), or leaving demo mode.
void Shell::ResetAllPopup(PanelCtx& c, const Rect& anchor) {
	static constexpr const char* kTitle = "Reset all";
	static constexpr const char* kQuestion = "Are you sure you want to reset all?";
	static constexpr const char* kDetail =
		"Clears camera paths, follow, scene keys, cosmetics, look, effects, nodes, and ragdolls. "
		"Saved presets and render output are kept.";
	const float popupW = S(348.0f);
	const float innerW = popupW - S(Metric::PadX) * 2.0f;
	const float qLH = LineH(FontRole::BodyStrong) * 1.25f;
	const float dLH = LineH(FontRole::Small) * 1.3f;
	const char* qStarts[4]; const char* qEnds[4];
	const char* dStarts[8]; const char* dEnds[8];
	const int qLines = std::max(1, WrapLines(FontRole::BodyStrong, kQuestion, innerW, qStarts, qEnds, 4));
	const int dLines = std::max(1, WrapLines(FontRole::Small, kDetail, innerW, dStarts, dEnds, 8));
	const float titleH = S(18.0f + 6.0f);
	const float qH = (float)qLines * qLH + S(2.0f) + S(6.0f);
	const float dH = (float)dLines * dLH + S(Metric::RowGap + 4.0f);
	const float btnH = S(4.0f) + S(Metric::RowH) + S(Metric::RowGap);
	const float h = S(14.0f) + titleH + qH + dH + btnH + S(10.0f);
	Rect box;
	if (!BeginBarPopup("resetall", anchor, popupW, h, box)) return;
	if (!c.m.shell.demoPlaying) {
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		return;
	}

	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float rad = S(Surf().popupRadius);
	dl->AddLine(ImVec2(box.min.x + rad, box.min.y + 1.0f), ImVec2(box.max.x - rad, box.min.y + 1.0f), Ink::DangerLine, 1.5f);

	Column col(Rect(box.min.x, box.min.y + S(14.0f), box.max.x, box.max.y));
	{
		const Rect tr = col.Take(18.0f);
		const float ico = S(13.0f);
		DrawIcon(dl, Icon::Warning, ImVec2(tr.min.x + ico * 0.5f, tr.Center().y), ico, Ink::Danger, kIconStrokeStrong);
		Caption(dl, ImVec2(tr.min.x + ico + S(6.0f), tr.Center().y - LineH(FontRole::Caption) * 0.5f), Ink::Danger, kTitle);
		col.Gap(6.0f);
	}
	{
		const Rect qr = col.Take((float)qLines * qLH / Scale() + 2.0f);
		for (int i = 0; i < qLines; ++i)
			Text(dl, FontRole::BodyStrong, ImVec2(qr.min.x, qr.min.y + qLH * (float)i), Ink::Strong, qStarts[i], qEnds[i]);
		col.Gap(6.0f);
	}
	NoteRow(col, kDetail, Ink::Muted);
	col.Gap(4.0f);
	const char* labels[2] = { "Reset all", T("Cancel") };
	const ButtonKind kinds[2] = { ButtonKind::DangerFill, ButtonKind::Plain };
	const bool enabled[2] = { !c.m.render.jobActive, true };
	const int hit = ButtonsRow("ask", col, "", labels, kinds, 2, enabled);
	if (hit == 0) {
		ResetAllDemo(c);
		m_presetAsk.clear();
		ImGui::CloseCurrentPopup();
	} else if (hit == 1) {
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndPopup();
}

// ============================================================================================ Studio

void Shell::Studio(PanelCtx& c) {
	const Model& m = c.m;
	ShellState& st = c.ui;
	const Surface& s = Surf();
	const Rect scr = Screen();
	Section* sec = CurrentSection(st, st.workspace);
	const bool hasList = sec && sec->HasList(c);
	const bool showList = hasList && st.listOpen;
	bool& inspCollapsed = c.Flag("studio.inspCollapsed", false);
	const bool showInsp = !inspCollapsed;
	bool& tlSlim = c.Flag("studio.tlSlim", false);

	// Hide the 72 px rail on single-section workspaces (Render) to reclaim viewer width.
	int wsSections = 0;
	for (Section* it : Sections())
		if (it->Space() == st.workspace) ++wsSections;
	const bool showRail = wsSections > 1;

	// The frame: top bar, rail, outliner, viewer, inspector over the docked timeline. Side column
	// widths and timeline height are user-resizable (1080p px at UI size 100%) and collapsible for
	// extra CS2 gameplay breathing room. On narrow/4:3 or high-scale viewports, minimum widths scale
	// proportionally so columns never invert or overlap the viewer.
	const float unit = S(1.0f);
	const float railW1080 = showRail ? 72.0f : 0.0f;
	const float availW = std::max(320.0f, scr.W() / unit - railW1080);
	const float viewerLo = std::min(420.0f, availW * 0.36f);
	const float sides = std::max(0.0f, availW - viewerLo);
	float listLo = 200.0f, inspLo = 320.0f;
	if (showList && showInsp && listLo + inspLo > sides) {
		const float k = sides / std::max(1.0f, listLo + inspLo);
		listLo = std::floor(listLo * k);
		inspLo = std::floor(inspLo * k);
	} else if (showList && !showInsp) {
		listLo = std::min(listLo, sides);
	} else if (!showList && showInsp) {
		inspLo = std::min(inspLo, sides);
	}
	const float inspHint = showInsp ? SavedSize(st, "studio.inspW", 380.0f, inspLo, std::min(860.0f, sides)) : 0.0f;
	const float listHi = std::max(listLo, std::min(620.0f, sides - inspHint));
	const float listW1080 = showList ? SavedSize(st, "studio.listW", 248.0f, listLo, listHi) : 0.0f;
	const float inspHi = std::max(inspLo, std::min(860.0f, sides - listW1080));
	const float inspW1080 = showInsp ? SavedSize(st, "studio.inspW", 380.0f, inspLo, inspHi) : 0.0f;
	const float tlLo = 190.0f, tlHi = std::max(tlLo, (scr.H() - S(44.0f)) / unit - 320.0f);
	const float tlH1080 = tlSlim ? TimelineHeight(TimelineMode::Slim)
		: SavedSize(st, "studio.timelineH", TimelineHeight(TimelineMode::Docked), tlLo, tlHi);
	const float topH = S(44.0f), railW = std::floor(railW1080 * unit);
	const float listW = std::floor(listW1080 * unit), inspW = std::floor(inspW1080 * unit);
	const float tlH = std::floor(tlH1080 * unit);
	const Rect top(scr.min.x, scr.min.y, scr.max.x, scr.min.y + topH);
	const Rect tl(scr.min.x, scr.max.y - tlH, scr.max.x, scr.max.y);
	const Rect body(scr.min.x, top.max.y, scr.max.x, tl.min.y);
	const Rect rail(body.min.x, body.min.y, body.min.x + railW, body.max.y);
	const Rect list(rail.max.x, body.min.y, rail.max.x + listW, body.max.y);
	const Rect insp(body.max.x - inspW, body.min.y, body.max.x, body.max.y);
	const Rect viewer(list.max.x, body.min.y, insp.min.x, body.max.y);

	// The game, scaled into the viewer at its own aspect, centred under the toolbar.
	const Rect frameArea(viewer.min.x + S(16.0f), viewer.min.y + S(40.0f), viewer.max.x - S(16.0f), viewer.max.y - S(12.0f));
	const float aspect = scr.W() / std::max(1.0f, scr.H());
	float fw = frameArea.W(), fh = fw / aspect;
	if (fh > frameArea.H()) { fh = frameArea.H(); fw = fh * aspect; }
	fw = std::floor(std::max(0.0f, fw));
	fh = std::floor(std::max(0.0f, fh));
	// Centred both ways: a shorter timeline leaves the picture in the middle of the space, not stuck under the
	// bar. The viewer panel above it grows down to the frame, so the gap stays UI and keeps its backdrop band.
	const float fx = std::floor(frameArea.min.x + (frameArea.W() - fw) * 0.5f);
	const float fy = std::floor(frameArea.min.y + (frameArea.H() - fh) * 0.5f);
	const Rect frame(fx, fy, fx + fw, fy + fh);
	m_gameRect = frame;
	m_gameFramed = frame.W() > 8.0f && frame.H() > 8.0f;
	SetBackdrop(scr.max, aspect, true);

	// Behind the viewer margins: the blurred game, darkened, so the frame around the viewer keeps its
	// colour, and over it the line map washed in the workspace's accent. Clipped strictly to `viewer`
	// (the docked panels — top, rail, list, inspector, timeline — each draw their own opaque BackdropFill
	// in Chrome(), so drawing full-screen bands behind them was 100% invisible double-overdraw).
	{
		ImDrawList* bg = ImGui::GetBackgroundDrawList();
		const Rect bands[4] = {
			Rect(viewer.min.x, viewer.min.y, viewer.max.x, m_gameFramed ? frame.min.y : viewer.max.y),
			Rect(viewer.min.x, frame.max.y, viewer.max.x, viewer.max.y),
			Rect(viewer.min.x, frame.min.y, frame.min.x, frame.max.y),
			Rect(frame.max.x, frame.min.y, viewer.max.x, frame.max.y),
		};
		const ImU32 wash = Fade(Acc().base, 0.18f);
		const double now = st.reducedMotion ? 0.0 : ImGui::GetTime();
		for (int i = 0; i < (m_gameFramed ? 4 : 1); ++i) {
			if (bands[i].W() <= 0.0f || bands[i].H() <= 0.0f) continue;
			BackdropFill(bg, bands[i], s.backdropDim);
			bg->AddRectFilled(bands[i].min, bands[i].max, s.canvas);
			Linemap_Draw(bg, bands[i], wash, now);
		}
		if (m_gameFramed) bg->AddRect(ImVec2(frame.min.x - 1.0f, frame.min.y - 1.0f), ImVec2(frame.max.x + 1.0f, frame.max.y + 1.0f),
			s.panelLine, S(s.controlRadius), 0, 1.0f);
	}

	PanelCtx& ctx = c;

	// ---------------------------------------------------------------------------------- top bar
	BeginPanel("##studio.top", top);
	{
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, top, 0.0f, s.bar, false);
		dl->AddLine(ImVec2(top.min.x, top.max.y - 1.0f), ImVec2(top.max.x, top.max.y - 1.0f), s.panelLine, 1.0f);
		const float pad = S(14.0f);
		float x = top.min.x + pad;
		Brand(dl, ImVec2(x, top.Center().y - LineH(FontRole::BodyBold) * 0.5f));
		x += BrandWidth() + S(28.0f);

		const char* labels[kWorkspaceCount] = { T("Camera"), T("Config"), T("Render") };
		float tabsW = S(6.0f);
		for (int i = 0; i < kWorkspaceCount; ++i) tabsW += TextSize(FontRole::BodyBold, labels[i]).x + S(32.0f) + S(2.0f);
		const Rect tabs(x, top.Center().y - S(17.0f), x + tabsW, top.Center().y + S(17.0f));
		const int hit = TabStrip("ws", tabs, labels, kSpaces, kWorkspaceCount, (int)st.workspace);
		if (hit >= 0) SelectWorkspace(st, kSpaces[hit]);
		x = tabs.max.x;

		// Right to left: Exit, the gear, the layout switch, Game UI, Presets, the search field.
		const float bh = S(s.controlH);
		const float by = top.Center().y - bh * 0.5f;
		float r = top.max.x - pad;
		const float exitW = ButtonWidth(T("Exit"), T("Esc"));
		if (Button("exit", Rect(r - exitW, by, r, by + bh), T("Exit"), ButtonKind::Plain, true, T("Esc"))) Exit(ctx);
		r -= exitW + S(8.0f);
		const Rect gear(r - bh, by, r, by + bh);
		if (IconButton("gear", gear, Icon::Gear, ButtonKind::Ghost, true, T("Display"))) ImGui::OpenPopup("display");
		DisplayPopup(ctx, gear);
		r -= bh + S(4.0f);
		if (IconButton("layout", Rect(r - bh, by, r, by + bh), Icon::Layout, ButtonKind::Ghost, true, LayoutSwitchTip(st.layout)))
			SwitchLayout(st);
		r -= bh + S(8.0f);
		const char* gameUi = GameUiLabel(m.shell.gameUi);
		const float guW = ButtonWidth(gameUi);
		if (Button("gameui", Rect(r - guW, by, r, by + bh), gameUi, ButtonKind::Quiet)) CycleGameUi(ctx);
		Tooltip(T("The game's own HUD behind the editor: all of it, the in-game view only, or none."));
		r -= guW + S(8.0f);
		const float prW = ButtonWidth(T("Presets"));
		const Rect presets(r - prW, by, r, by + bh);
		const bool presetOn = !m.shell.configPreset.empty();
		if (Button("presetsbtn", presets, T("Presets"), presetOn ? ButtonKind::Toggled : ButtonKind::Quiet)) ImGui::OpenPopup("presets");
		Tooltip(presetOn ? Fmt("%s \xC2\xB7 %s", T("Config presets"), m.shell.configPreset.c_str()) : T("Config presets"));
		if (m_openPresets) { m_openPresets = false; ImGui::OpenPopup("presets"); }
		PresetsPopup(ctx, presets);
		r -= prW;
		if (m.shell.demoPlaying) {
			r -= S(12.0f);
			const float raW = ButtonWidth("Reset all");
			const Rect resetAll(r - raW, by, r, by + bh);
			if (Button("resetallbtn", resetAll, "Reset all", ButtonKind::Danger, !m.render.jobActive))
				ImGui::OpenPopup("resetall");
			Tooltip("Reset all demo camera, look, effects, and config overrides back to defaults.");
			if (m_openResetAll) { m_openResetAll = false; ImGui::OpenPopup("resetall"); }
			ResetAllPopup(ctx, resetAll);
			r -= raW;
		} else {
			m_openResetAll = false;
		}
		r -= S(14.0f);

		// Clamp the search field strictly inside the space right of the workspace tabs (no tab overlap on 4:3 / i18n).
		const float maxSearch = std::max(0.0f, r - x - S(16.0f));
		const float searchW = std::min(S(300.0f), std::min(maxSearch, std::max(S(160.0f), (r - x) * 0.45f)));
		float searchLeft = r;
		if (searchW >= S(88.0f)) {
			const Rect field(r - searchW, top.Center().y - S(15.0f), r, top.Center().y + S(15.0f));
			Search(ctx, field, T("Search settings and actions"));
			searchLeft = field.min.x;
		} else if (maxSearch >= bh) {
			const Rect sb(r - bh, by, r, by + bh);
			if (IconButton("searchbtn", sb, Icon::Search, ButtonKind::Ghost, true, T("Search"))) st.focusSearch = true;
			searchLeft = sb.min.x;
		}

		// The context line, centred in the space left between the tabs and the search field; degrades
		// gracefully (full -> map+round -> ellipsized map) with a live/paused/unloaded status dot.
		const float gapL = x + S(14.0f), gapR = searchLeft - S(14.0f);
		const float dotSpan = S(13.0f);
		if (gapR - gapL >= S(72.0f)) {
			const char* context = ContextLine(m, gapR - gapL - dotSpan);
			const float cw = TextSize(FontRole::Small, context).x;
			const float totalW = dotSpan + cw;
			const float startX = std::floor(gapL + std::max(0.0f, (gapR - gapL - totalW) * 0.5f));
			const ImU32 dotCol = !m.demo.loaded ? Ink::Warn : (!m.demo.paused ? Ink::Ok : Ink::Muted);
			const ImU32 textCol = !m.demo.loaded ? Ink::Warn : Ink::Muted;
			dl->AddCircleFilled(ImVec2(startX + S(3.5f), top.Center().y), S(3.5f), dotCol);
			TextIn(dl, FontRole::Small, Rect(startX + dotSpan, top.min.y, gapR, top.max.y), textCol, context, 0.0f);
		}
	}
	EndPanel();

	// ---------------------------------------------------------------------------------- rail
	if (showRail) {
		BeginPanel("##studio.rail", rail);
		{
			ImDrawList* dl = ImGui::GetWindowDrawList();
			Chrome(dl, rail, 0.0f, s.bar, false);
			dl->AddLine(ImVec2(rail.max.x - 1.0f, rail.min.y), ImVec2(rail.max.x - 1.0f, rail.max.y), s.panelLine, 1.0f);
			// The items shrink to fit a short rail, so none is drawn under another.
			int items = 0;
			for (Section* it : Sections())
				if (it->Space() == st.workspace) ++items;
			const float ih = std::min(S(62.0f), std::floor((rail.H() - S(14.0f)) / (float)std::max(1, items)));
			float y = rail.min.y + S(6.0f);
			float yb = rail.max.y - S(8.0f);
			for (Section* it : Sections()) {
				if (it->Space() != st.workspace || it->RailBottom()) continue;
				if (RailItem(it->Key(), Rect(rail.min.x, y, rail.max.x, y + ih), it->RailIcon(), T(it->Label()), it == sec))
					SelectSection(st, it);
				y += ih;
			}
			const auto& all = Sections();
			for (auto i = all.rbegin(); i != all.rend(); ++i) {
				Section* it = *i;
				if (it->Space() != st.workspace || !it->RailBottom()) continue;
				if (RailItem(it->Key(), Rect(rail.min.x, yb - ih, rail.max.x, yb), it->RailIcon(), T(it->Label()), it == sec))
					SelectSection(st, it);
				yb -= ih;
			}
		}
		EndPanel();
	}

	const Shortcut* keys = nullptr;
	const int nKeys = sec ? sec->Shortcuts(ctx, keys) : 0;

	// ---------------------------------------------------------------------------------- outliner
	if (showList) {
		BeginPanel("##studio.list", list);
		const bool listEdge = Splitter("split", Rect(list.max.x - S(5.0f), list.min.y, list.max.x, list.max.y), true, 1.0f, st,
			"studio.listW", listW1080, listLo, listHi);
		ImGui::PushID(sec->Key());
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, list, 0.0f, s.panel, false);
		dl->AddLine(ImVec2(list.max.x - 1.0f, list.min.y), ImVec2(list.max.x - 1.0f, list.max.y), s.panelLine, 1.0f);
		const char* title = sec->ListTitle(ctx);
		const float aw = sec->ListActionsWidth(ctx);
		const float fb = S(24.0f);
		const Rect capRow(list.min.x, list.min.y, list.max.x, list.min.y + S(44.0f));
		const Rect foldBtn(list.max.x - S(8.0f) - fb, capRow.Center().y - fb * 0.5f, list.max.x - S(8.0f), capRow.Center().y + fb * 0.5f);
		if (IconButton("listfold", foldBtn, Icon::ChevronLeft, ButtonKind::Ghost, true, T("Hide the list"))) {
			st.listOpen = false;
			st.Touch();
		}
		const float ar = foldBtn.min.x - S(4.0f);
		float x = list.min.x + S(14.0f);
		// Fit beats alignment: when the caption and the buttons do not share one row (a long
		// translation), the buttons take a row of their own under the caption.
		const bool ownRow = aw > 0.0f && x + CaptionWidth(title) + S(14.0f) > ar - aw;
		const Rect head(list.min.x, list.min.y, list.max.x, capRow.max.y + (ownRow ? S(36.0f) : 0.0f));
		const float actY = ownRow ? capRow.max.y + S(13.0f) : capRow.Center().y;
		Caption(dl, ImVec2(x, capRow.Center().y - LineH(FontRole::Caption) * 0.5f), Ink::Muted, title);
		x += CaptionWidth(title) + S(8.0f);
		if (const char* note = sec->ListNote(ctx)) {
			const Rect nr(x, capRow.min.y, ownRow ? ar : ar - aw - S(6.0f), capRow.max.y);
			char cut[120];
			TextIn(dl, FontRole::Small, nr, Ink::Faint, Ellipsize(FontRole::Small, note, nr.W(), cut, (int)sizeof(cut)), 0.0f);
		}
		if (aw > 0.0f) {
			const float actRight = ownRow ? list.max.x - S(10.0f) : ar;
			sec->ListActions(ctx, Rect(actRight - aw, actY - S(13.0f), actRight, actY + S(13.0f)));
		}

		const float keysH = ShortcutsBlockH(nKeys);
		const Rect area(list.min.x, head.max.y, list.max.x, std::max(head.max.y, list.max.y - keysH));
		const float scroll = BeginScroll("list", area);
		const float used = sec->List(ctx, area, scroll);
		EndScroll("list", area, used);
		ShortcutsBlock(dl, Rect(list.min.x, list.max.y - keysH, list.max.x, list.max.y), keys, nKeys);
		ImGui::PopID();
		if (listEdge) SplitterEdge(dl, ImVec2(list.max.x - 1.0f, list.min.y), ImVec2(list.max.x - 1.0f, list.max.y));
		EndPanel();
	}

	// ---------------------------------------------------------------------------------- viewer
	{
		StatusLine sl;
		if (sec) sec->Status(ctx, sl);
		const Rect bar(viewer.min.x, viewer.min.y, viewer.max.x, viewer.min.y + S(36.0f));
		BeginPanel("##studio.viewer", Rect(viewer.min.x, viewer.min.y, viewer.max.x, frame.min.y));
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const float ch = S(26.0f), cy = bar.Center().y - ch * 0.5f;
		float x = bar.min.x + S(16.0f);
		if (hasList && !showList) {
			if (IconButton("listopen", Rect(x, cy, x + ch, cy + ch), Icon::ChevronRight, ButtonKind::Quiet, true, T("Show the list"))) {
				st.listOpen = true;
				st.Touch();
			}
			x += ch + S(8.0f);
		}

		// Right: panel expand/compact controls and the view chips.
		float r = bar.max.x - S(16.0f);
		if (!showInsp) {
			if (IconButton("inspopen", Rect(r - ch, cy, r, cy + ch), Icon::ChevronLeft, ButtonKind::Quiet, true, T("Show"))) {
				inspCollapsed = false;
				st.Touch();
			}
			r -= ch + S(6.0f);
		}
		if (IconButton("tltoggle", Rect(r - ch, cy, r, cy + ch), tlSlim ? Icon::ChevronUp : Icon::ChevronDown, ButtonKind::Quiet, true,
			tlSlim ? T("Open timeline") : T("Timeline"))) {
			tlSlim = !tlSlim;
			st.Touch();
		}
		r -= ch + S(8.0f);
		const char* key = BlackoutKey(m);
		const float bw = ButtonWidth(T("Blackout"), key);
		if (Chip("blackout", Rect(r - bw, cy, r, cy + ch), T("Blackout"), m.shell.blackout, key)) ToggleBlackout(ctx);
		std::string tip = T("Clear every overlay, the editor included. F8 brings it back.");
		if (const size_t at = tip.find("F8"); at != std::string::npos) tip.replace(at, 2, key);
		Tooltip(tip.c_str());
		r -= bw + S(6.0f);
		const float xw = ButtonWidth(T("X-ray"));
		if (Chip("xray", Rect(r - xw, cy, r, cy + ch), T("X-ray"), m.shell.xray)) ToggleXray(ctx);
		Tooltip(T("See players through walls."));
		r -= xw + S(6.0f);
		const float tw = ButtonWidth(T("True view"));
		if (Chip("trueview", Rect(r - tw, cy, r, cy + ch), T("True view"), m.shell.trueView)) ToggleTrueView(ctx);
		Tooltip(T("Smooths player movement between ticks. It changes what the video shows."));
		r -= tw + S(12.0f);

		// Left: what the viewer shows, ellipsized cleanly so it never draws over the chips, keeping badge visible.
		const char* mode = (sl.mode && *sl.mode) ? sl.mode : (sec ? T(sec->Label()) : "");
		const char* line = (sl.headline && *sl.headline) ? Fmt("%s \xC2\xB7 %s", mode, sl.headline) : mode;
		const bool hasBadge = sl.badge && *sl.badge;
		const float badgeW = hasBadge ? CaptionWidth(sl.badge, 1.3f, FontRole::Tiny) + S(10.0f) : 0.0f;
		const float availLine = std::max(0.0f, r - x - badgeW);
		char lineCut[200];
		const char* shownLine = Ellipsize(FontRole::Small, line, availLine, lineCut, (int)sizeof(lineCut));
		const float lw = TextSize(FontRole::Small, shownLine).x;
		if (availLine > S(12.0f)) TextIn(dl, FontRole::Small, Rect(x, bar.min.y, x + availLine, bar.max.y), Ink::Body, shownLine, 0.0f);
		if (hasBadge && x + lw + S(10.0f) < r) {
			const float capY = bar.Center().y - LineH(FontRole::Tiny) * 0.5f;
			Caption(dl, ImVec2(x + lw + S(10.0f), capY), Acc().base, sl.badge, 1.3f, FontRole::Tiny);
		}
		EndPanel();
		// The margins around the frame belong to the UI; only the frame passes input to the game.
		Blocker("##studio.viewer.l", Rect(viewer.min.x, frame.min.y, frame.min.x, viewer.max.y));
		Blocker("##studio.viewer.r", Rect(frame.max.x, frame.min.y, viewer.max.x, viewer.max.y));
		Blocker("##studio.viewer.b", Rect(frame.min.x, frame.max.y, frame.max.x, viewer.max.y));
	}

	// ---------------------------------------------------------------------------------- inspector
	if (showInsp) {
		BeginPanel("##studio.inspector", insp);
		const bool inspEdge = Splitter("split", Rect(insp.min.x, insp.min.y, insp.min.x + S(5.0f), insp.max.y), true, -1.0f, st,
			"studio.inspW", inspW1080, inspLo, inspHi);
		if (sec) {
			ImGui::PushID(sec->Key());
			ImDrawList* dl = ImGui::GetWindowDrawList();
			Chrome(dl, insp, 0.0f, s.panel, false);
			dl->AddLine(ImVec2(insp.min.x, insp.min.y), ImVec2(insp.min.x, insp.max.y), s.panelLine, 1.0f);

			InspectorHead h;
			sec->Head(ctx, h);
			const float capH = LineH(FontRole::Caption), titleH = LineH(FontRole::Title);
			const float headH = S(12.0f) + capH + S(2.0f) + titleH + S(10.0f);
			const Rect head(insp.min.x, insp.min.y, insp.max.x, insp.min.y + headH);
			const float x = head.min.x + S(Metric::PadX);
			const float fb = S(24.0f);
			const float fyBtn = head.Center().y - fb * 0.5f;
			const Rect foldBtn(head.max.x - S(8.0f) - fb, fyBtn, head.max.x - S(8.0f), fyBtn + fb);
			if (IconButton("inspfold", foldBtn, Icon::ChevronRight, ButtonKind::Ghost, true, T("Hide"))) {
				inspCollapsed = true;
				st.Touch();
			}
			const float aw = sec->HeadActionsWidth(ctx);
			const float ar = foldBtn.min.x - S(6.0f);
			float y = head.min.y + S(12.0f);
			if (h.caption && *h.caption) Caption(dl, ImVec2(x, y), Ink::Muted, h.caption);
			y += capH + S(2.0f);
			HeadTitle(dl, ImVec2(x, y), aw > 0.0f ? ar - aw - S(8.0f) : ar, h.title, h.titleNote, Ink::Strong, Ink::Muted);
			if (aw > 0.0f) sec->HeadActions(ctx, Rect(ar - aw, head.min.y + S(12.0f), ar, head.max.y - S(10.0f)));

			const float keysH = showList ? 0.0f : ShortcutsBlockH(nKeys);
			const float tabsH = InspectorTabs(ctx, *sec, Rect(x, head.max.y, head.max.x - S(Metric::PadX), insp.max.y), true);
			const Rect area(insp.min.x, head.max.y + tabsH, insp.max.x, insp.max.y - keysH);
			const char* page = BeginTabs(ctx, *sec);
			const float scroll = BeginScroll(page, area);
			Column col(area, scroll);
			sec->Inspector(ctx, col);
			col.Gap(12.0f);
			EndScroll(page, area, col.Used());
			EndTabs();
			if (!showList) ShortcutsBlock(dl, Rect(insp.min.x, insp.max.y - keysH, insp.max.x, insp.max.y), keys, nKeys);
			ImGui::PopID();
		}
		if (inspEdge) SplitterEdge(ImGui::GetWindowDrawList(), ImVec2(insp.min.x + 1.0f, insp.min.y), ImVec2(insp.min.x + 1.0f, insp.max.y));
		EndPanel();
	}

	// ---------------------------------------------------------------------------------- timeline
	BeginPanel("##studio.timeline", tl);
	{
		const bool tlEdge = !tlSlim && Splitter("split", Rect(tl.min.x, tl.min.y, tl.max.x, tl.min.y + S(5.0f)), false, -1.0f, st,
			"studio.timelineH", tlH1080, tlLo, tlHi);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, tl, 0.0f, s.panel, false);
		dl->AddLine(tl.min, ImVec2(tl.max.x, tl.min.y), s.panelLine, 1.0f);
		if (tlSlim) {
			// Bridge Viewfinder's timelineExpanded so Slim's ExpandButton expands Studio's timeline back
			// to Docked cleanly without mutating Viewfinder's saved state.
			const Rect tlArea(tl.min.x + S(16.0f), tl.min.y, tl.max.x - S(16.0f), tl.max.y);
			const bool vfExp = st.timelineExpanded;
			st.timelineExpanded = false;
			if (sec && sec->OwnsTimeline(ctx)) sec->Timeline(ctx, tlArea, TimelineMode::Slim);
			else Timeline(ctx, tlArea, TimelineMode::Slim);
			if (st.timelineExpanded) { tlSlim = false; st.Touch(); }
			st.timelineExpanded = vfExp;
		} else {
			if (sec && sec->OwnsTimeline(ctx)) sec->Timeline(ctx, tl, TimelineMode::Docked);
			else Timeline(ctx, tl, TimelineMode::Docked);
		}
		if (tlEdge) SplitterEdge(dl, ImVec2(tl.min.x, tl.min.y + 1.0f), ImVec2(tl.max.x, tl.min.y + 1.0f));
	}
	EndPanel();

	if (sec && m_gameFramed) sec->Overlay(ctx, m_gameRect);
}

// ============================================================================================ Viewfinder

void Shell::Viewfinder(PanelCtx& c) {
	const Model& m = c.m;
	ShellState& st = c.ui;
	const Surface& s = Surf();
	const Rect scr = Screen();
	Section* sec = CurrentSection(st, st.workspace);
	const float rad = S(s.panelRadius);
	const float margin = S(48.0f);
	const float hudK = scr.H() / 1080.0f;
	const bool showAll = m.shell.gameUi == ShellModel::GameUi::ShowAll;

	m_gameRect = scr;
	m_gameFramed = false;
	SetBackdrop(scr.max, scr.W() / std::max(1.0f, scr.H()), true);

	// The viewfinder's corner brackets (quiet framing ticks that never compete with live gameplay).
	{
		ImDrawList* bg = ImGui::GetBackgroundDrawList();
		const float in = S(28.0f), len = S(32.0f), t = std::max(1.0f, S(1.5f));
		const ImU32 col = Wash(0x2e);
		const ImVec2 corners[4] = { ImVec2(in, in), ImVec2(scr.max.x - in, in), ImVec2(in, scr.max.y - in),
			ImVec2(scr.max.x - in, scr.max.y - in) };
		for (int i = 0; i < 4; ++i) {
			const float sx = (i & 1) ? -1.0f : 1.0f, sy = (i & 2) ? -1.0f : 1.0f;
			const ImVec2 p = corners[i];
			bg->AddRectFilled(ImVec2(std::min(p.x, p.x + sx * len), std::min(p.y, p.y + sy * t)),
				ImVec2(std::max(p.x, p.x + sx * len), std::max(p.y, p.y + sy * t)), col);
			bg->AddRectFilled(ImVec2(std::min(p.x, p.x + sx * t), std::min(p.y, p.y + sy * len)),
				ImVec2(std::max(p.x, p.x + sx * t), std::max(p.y, p.y + sy * len)), col);
		}
	}

	PanelCtx& ctx = c;
	const Shortcut* keys = nullptr;
	const int nKeys = sec ? sec->Shortcuts(ctx, keys) : 0;

	// ---------------------------------------------------------------------------------- top layout
	// When CS2's full spectator HUD is up (GameUi::ShowAll), keep every default Viewfinder card out of
	// CS2's radar (x <= 276), top 10-player scoreboard (center ±334, y <= 196), TrueView/killfeed
	// (top-right y <= 152), and bottom player bar (y <= 976). When Game UI is InGame or Hidden, use
	// the classic top-center command bar row.
	const float radarRight = std::floor(304.0f * hudK);
	const float sbHalfW = std::floor(348.0f * hudK);
	const float sbLeft = std::floor(scr.Center().x - sbHalfW);
	const float sbRight = std::floor(scr.Center().x + sbHalfW);
	const float sbBottom = std::floor(202.0f * hudK);
	const float kfBottom = std::floor(112.0f * hudK);

	StatusLine sl;
	if (sec) sec->Status(ctx, sl);
	// Suppress the top-left status card while a section's floating cards are already open in normal
	// demo editing (avoids duplicating "PATH CAMERA / No camera keys" and cluttering the radar lane);
	// keep it visible when no demo is loaded, no section card is open, or an active state badge
	// (PREVIEW / LIVE / RENDERING) needs ambient visibility.
	const bool showStatus = !sec || !m.demo.loaded || (sl.badge && *sl.badge);
	const char* mode = (sl.mode && *sl.mode) ? sl.mode : (sec ? T(sec->Label()) : T(SpaceLabel(st.workspace)));
	const char* headline = (sl.headline && *sl.headline) ? sl.headline : (sec ? T(sec->Label()) : "");
	const float statusPad = S(14.0f);
	const float statusX = (m.shell.gameUi == ShellModel::GameUi::Hidden) ? margin : std::max(margin, radarRight);
	const float statusMaxCap = (showAll && !st.status.Custom())
		? std::max(S(200.0f), std::min(S(440.0f), sbLeft - statusX - S(12.0f))) : S(440.0f);
	float statusW = std::min(S(276.0f), statusMaxCap);
	{
		float need = S(17.0f) + CaptionWidth(mode, 1.6f, FontRole::BodyBold);
		if (sl.badge && *sl.badge) need += S(10.0f) + TextSize(FontRole::SmallStrong, sl.badge).x;
		float head = TextSize(FontRole::Display, headline).x;
		if (sl.headlineNote && *sl.headlineNote) head += S(6.0f) + TextSize(FontRole::Body, Fmt("\xC2\xB7 %s", sl.headlineNote)).x;
		need = std::max(need, head);
		statusW = std::max(statusW, std::min(need + statusPad * 2.0f, statusMaxCap));
		// Keep the widest width seen for this section so changing numbers never shift adjacent bars.
		const std::string forKey = sec ? sec->Key() : "";
		if (forKey != m_statusFor) { m_statusFor = forKey; m_statusMax = 0.0f; }
		m_statusMax = std::max(m_statusMax, statusW / S(1.0f));
		statusW = std::min(std::ceil(m_statusMax * S(1.0f)), statusMaxCap);
	}

	const char* labels[kWorkspaceCount] = { T("Camera"), T("Config"), T("Render") };
	float tabsW = S(6.0f);
	for (int i = 0; i < kWorkspaceCount; ++i) tabsW += TextSize(FontRole::BodyBold, labels[i]).x + S(32.0f) + S(2.0f);
	const float pillH = S(30.0f), pillGap = S(8.0f);
	const bool showResetAll = m.shell.demoPlaying;
	const float resetAllW = showResetAll ? PillWidth("Reset all", nullptr) : 0.0f;
	const float exitW = PillWidth(T("Exit"), T("Esc"));
	const float tvW = PillWidth(T("True view"), nullptr), xrW = PillWidth(T("X-ray"), nullptr);
	const float pillsW = (showResetAll ? resetAllW + S(12.0f) : 0.0f)
		+ tvW + xrW + pillH * 3.0f + exitW + pillGap * 5.0f;
	const float rowGap = S(12.0f);
	const float minBarW = tabsW + S(16.0f) + S(180.0f);
	const float rightLaneL = sbRight + S(12.0f);
	const float rightLaneW = scr.max.x - margin - rightLaneL;
	const bool useRightLane = showAll && rightLaneW >= std::min(minBarW, S(340.0f));

	bool statusBelow = false, pillsBelow = false;
	Rect bar;
	float cardsTop = S(108.0f);
	if (useRightLane) {
		// Right-aligned command bar neatly below the killfeed (y=112) and clear of the 10-player scoreboard.
		const float barW = std::min(rightLaneW, std::max(minBarW, S(640.0f)));
		bar = Rect::XYWH(scr.max.x - margin - barW, kfBottom, barW, S(44.0f));
		cardsTop = bar.max.y + S(10.0f);
	} else if (showAll) {
		// Narrow/4:3 with ShowAll: drop the command bar below the scoreboard so it never overlaps avatars.
		const float barW = std::min(scr.W() - margin * 2.0f, std::max(minBarW, S(640.0f)));
		bar = Rect::XYWH(std::floor((scr.W() - barW) * 0.5f), sbBottom, barW, S(44.0f));
		cardsTop = bar.max.y + rowGap;
	} else {
		float barW = std::max(S(700.0f), tabsW + S(360.0f));
		float left = (!showStatus || st.status.Custom()) ? margin : statusX + statusW + rowGap;
		float right = scr.max.x - margin - pillsW - rowGap;
		if (right - left < minBarW && showStatus && !st.status.Custom()) { statusBelow = true; left = margin; }
		if (right - left < minBarW) { pillsBelow = true; right = scr.max.x - margin; }
		barW = std::max(std::min(barW, right - left), std::min(minBarW, scr.W() - margin * 2.0f));
		const float barX = std::floor(std::clamp((scr.W() - barW) * 0.5f, left, std::max(left, right - barW)));
		bar = Rect::XYWH(barX, S(40.0f), barW, S(48.0f));
		cardsTop = pillsBelow ? bar.max.y + rowGap + pillH + rowGap : S(108.0f);
	}

	// ---------------------------------------------------------------------------------- command bar
	BeginPanel("##vf.command", bar);
	{
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, bar, bar.H() * 0.5f);
		const Rect tabs(bar.min.x + S(8.0f), bar.Center().y - S(18.0f), bar.min.x + S(8.0f) + tabsW, bar.Center().y + S(18.0f));
		const int hit = TabStrip("ws", tabs, labels, kSpaces, kWorkspaceCount, (int)st.workspace);
		if (hit >= 0) SelectWorkspace(st, kSpaces[hit]);
		const Rect field(tabs.max.x + S(10.0f), bar.Center().y - S(17.0f), bar.max.x - S(8.0f), bar.Center().y + S(17.0f));
		Search(ctx, field, T("Search any setting or action"));
	}
	EndPanel();

	// ---------------------------------------------------------------------------------- pills, top right
	{
		const float ph = pillH, gap = pillGap, total = pillsW;
		// In ShowAll, park cleanly at y=32 (1080p) between CS2's TrueView text (y<=28) and killfeed (y>=70).
		const float py = showAll ? std::floor(32.0f * hudK) : (pillsBelow ? bar.max.y + rowGap : S(48.0f));
		const Rect row(std::max(margin, scr.max.x - margin - total), py, scr.max.x - margin, py + ph);
		BeginPanel("##vf.pills", row);
		float x = row.min.x;
		if (showResetAll) {
			const Rect resetAll(x, row.min.y, x + resetAllW, row.max.y);
			if (Pill("resetallbtn", resetAll, "Reset all", false, nullptr, Icon::Count,
				"Reset all demo camera, look, effects, and config overrides back to defaults.", false, true, !m.render.jobActive))
				ImGui::OpenPopup("resetall");
			if (m_openResetAll) { m_openResetAll = false; ImGui::OpenPopup("resetall"); }
			ResetAllPopup(ctx, resetAll);
			x += resetAllW + S(12.0f);
		} else {
			m_openResetAll = false;
		}
		if (Pill("trueview", Rect(x, row.min.y, x + tvW, row.max.y), T("True view"), m.shell.trueView, nullptr, Icon::Count,
			T("Smooths player movement between ticks. It changes what the video shows.")))
			ToggleTrueView(ctx);
		x += tvW + gap;
		if (Pill("xray", Rect(x, row.min.y, x + xrW, row.max.y), T("X-ray"), m.shell.xray, nullptr, Icon::Count,
			T("See players through walls.")))
			ToggleXray(ctx);
		x += xrW + gap;
		const Rect presets(x, row.min.y, x + ph, row.max.y);
		const bool presetOn = !m.shell.configPreset.empty();
		if (Pill("presetsbtn", presets, "", presetOn, nullptr, Icon::Folder,
			presetOn ? Fmt("%s \xC2\xB7 %s", T("Config presets"), m.shell.configPreset.c_str()) : T("Config presets")))
			ImGui::OpenPopup("presets");
		if (m_openPresets) { m_openPresets = false; ImGui::OpenPopup("presets"); }
		PresetsPopup(ctx, presets);
		x += ph + gap;
		if (Pill("layout", Rect(x, row.min.y, x + ph, row.max.y), "", false, nullptr, Icon::Layout, LayoutSwitchTip(st.layout)))
			SwitchLayout(st);
		x += ph + gap;
		const Rect gear(x, row.min.y, x + ph, row.max.y);
		const bool viewOverride = m.shell.gameUi != ShellModel::GameUi::ShowAll;
		if (Pill("gear", gear, "", false, nullptr, Icon::Gear, T("Display"), viewOverride)) ImGui::OpenPopup("display");
		DisplayPopup(ctx, gear);
		x += ph + gap;
		if (Pill("exit", Rect(x, row.min.y, x + exitW, row.max.y), T("Exit"), false, T("Esc"))) Exit(ctx);
		EndPanel();
	}

	// ---------------------------------------------------------------------------------- status card
	if (showStatus) {
		const float w = statusW;
		const float h1 = LineH(FontRole::BodyBold), h2 = LineH(FontRole::Display), h3 = LineH(FontRole::Body);
		const bool hasSecDetail = sl.detail && *sl.detail;
		const char* fallbackDetail = !hasSecDetail ? (!m.demo.loaded ? T("No demo loaded") : ContextLine(m, w - statusPad * 2.0f)) : nullptr;
		const char* detailText = hasSecDetail ? sl.detail : fallbackDetail;
		const ImU32 detailInk = (!hasSecDetail && !m.demo.loaded) ? Ink::Warn : (hasSecDetail ? Ink::Soft : Ink::Muted);
		// The detail line wraps inside the card rather than running past its edge.
		const char* dStarts[3];
		const char* dEnds[3];
		const int dLines = (detailText && *detailText) ? WrapLines(FontRole::Body, detailText, w - statusPad * 2.0f, dStarts, dEnds, 3) : 0;
		const float h = S(12.0f) + h1 + S(6.0f) + h2 + (dLines ? S(2.0f) + h3 * (float)dLines : 0.0f) + S(12.0f);
		const float sy = showAll ? std::floor(54.0f * hudK) : (statusBelow ? bar.max.y + rowGap : S(44.0f));
		Rect card = Placed(st.status, Rect::XYWH(statusX, sy, w, h));
		if (s_movingSlot != CardSlot::Status && m.shell.gameUi != ShellModel::GameUi::Hidden) {
			// Keep a stale saved placement clear of CS2's top-left radar circle (and top scoreboard in ShowAll).
			const float radarBottom = std::floor(332.0f * hudK);
			if (card.min.x < radarRight && card.min.y < radarBottom) {
				const float nx = std::max(margin, radarRight);
				const float ny = showAll ? std::max(card.min.y, std::floor(54.0f * hudK)) : card.min.y;
				card = Clamp(Rect::XYWH(nx, ny, card.W(), card.H()));
			}
			if (showAll && card.min.y < sbBottom && card.max.x > sbLeft - S(12.0f) && card.min.x < sbRight + S(12.0f)) {
				const float laneL = std::max(margin, radarRight);
				const float laneW = sbLeft - S(12.0f) - laneL;
				if (card.W() <= laneW) card = Clamp(Rect::XYWH(laneL, std::max(card.min.y, std::floor(54.0f * hudK)), card.W(), card.H()));
				else card = Clamp(Rect::XYWH(card.min.x, sbBottom, card.W(), card.H()));
			}
		}
		BeginPanel("##vf.status", card);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, card, rad);
		const float x = card.min.x + statusPad, right = card.max.x - statusPad;
		float y = card.min.y + S(12.0f);
		dl->AddCircleFilled(ImVec2(x + S(4.5f), y + h1 * 0.5f), S(4.5f), Acc().base);
		Caption(dl, ImVec2(x + S(17.0f), y), Ink::Strong, mode, 1.6f, FontRole::BodyBold);
		if (sl.badge && *sl.badge) TextIn(dl, FontRole::SmallStrong, Rect(x, y, right, y + h1), Acc().base, sl.badge, 1.0f);
		y += h1 + S(6.0f);
		char fitted[160], noteFitted[160];
		const char* shownHead = Ellipsize(FontRole::Display, headline, right - x, fitted, (int)sizeof(fitted));
		Text(dl, FontRole::Display, ImVec2(x, y), Ink::Strong, shownHead);
		if (sl.headlineNote && *sl.headlineNote) {
			const float nx = x + TextSize(FontRole::Display, shownHead).x + S(6.0f);
			const float nh = LineH(FontRole::Body);
			if (right - nx > S(24.0f)) // a long headline leaves it no room
				Text(dl, FontRole::Body, ImVec2(nx, y + h2 - nh - S(2.0f)), Ink::Muted,
					Ellipsize(FontRole::Body, Fmt("\xC2\xB7 %s", sl.headlineNote), right - nx, noteFitted, (int)sizeof(noteFitted)));
		}
		y += h2;
		for (int i = 0; i < dLines; ++i) Text(dl, FontRole::Body, ImVec2(x, y + S(2.0f) + h3 * (float)i), detailInk, dStarts[i], dEnds[i]);
		DragCard("drag", CardSlot::Status, card, st.status, st);
		EndPanel();
	}

	// ---------------------------------------------------------------------------------- dock
	{
		const float item = S(56.0f), gap = S(4.0f), pad = S(8.0f);
		int top = 0, bottom = 0;
		for (Section* it : Sections())
			if (it->Space() == st.workspace) (it->RailBottom() ? bottom : top)++;
		if (top + bottom > 1) {
			const float divider = (top > 0 && bottom > 0) ? S(9.0f) + gap : 0.0f;
			const float gaps = (float)std::max(0, top + bottom - 1) * gap + divider;
			const float dockY = std::floor(std::max(S(140.0f), scr.H() * (348.0f / 1080.0f)));
			// The items get shorter when the dock would run off the screen (a large UI size).
			const float room = scr.H() - S(8.0f) - (st.dock.Custom() ? 0.0f : dockY) - pad * 2.0f - gaps;
			const float itemH = std::min(item, std::floor(room / (float)std::max(1, top + bottom)));
			const float h = pad * 2.0f + (float)(top + bottom) * itemH + gaps;
			const float w = S(72.0f);
			Rect card = Placed(st.dock, Rect::XYWH(margin, dockY, w, h));
			BeginPanel("##vf.dock", card);
			ImDrawList* dl = ImGui::GetWindowDrawList();
			Chrome(dl, card, rad);
			float y = card.min.y + pad;
			const float x0 = card.min.x + (w - item) * 0.5f;
			for (int pass = 0; pass < 2; ++pass) {
				if (pass == 1 && divider > 0.0f) {
					const float cx = card.Center().x;
					dl->AddLine(ImVec2(cx - S(18.0f), y + S(4.0f)), ImVec2(cx + S(18.0f), y + S(4.0f)), s.line, 1.0f);
					y += divider;
				}
				for (Section* it : Sections()) {
					if (it->Space() != st.workspace || it->RailBottom() != (pass == 1)) continue;
					if (RailItem(it->Key(), Rect(x0, y, x0 + item, y + itemH), it->RailIcon(), T(it->Label()), it == sec))
						SelectSection(st, it);
					y += itemH + gap;
				}
			}
			DragCard("drag", CardSlot::Dock, card, st.dock, st);
			EndPanel();
		}
	}

	// ---------------------------------------------------------------------------------- timeline, cards
	const Rect tlCard = TimelineCard(ctx, sec, false);
	InspectorCards(ctx, sec, cardsTop, tlCard.min.y, bar, keys, nKeys);

	if (sec) sec->Overlay(ctx, m_gameRect);
}

// ============================================================================================ Floating cards

Rect Shell::TimelineCard(PanelCtx& c, Section* sec, bool ownOnly) {
	ShellState& st = c.ui;
	const Rect scr = Screen();
	if (ownOnly && !(sec && sec->OwnsTimeline(c))) return Rect(scr.min.x, scr.max.y - S(24.0f), scr.max.x, scr.max.y - S(24.0f));
	const bool expanded = st.timelineExpanded;
	const TimelineMode tmode = expanded ? TimelineMode::Expanded : TimelineMode::Slim;
	// The slim round-by-round bar hugs its transport controls + Timeline button so it does not leave
	// a wide empty strip across the bottom of Viewfinder; expanding it opens the full-width timeline.
	const float tlW = expanded
		? std::min(scr.W() - S(96.0f), std::max(S(900.0f), scr.W() - S(460.0f)))
		: std::min(scr.W() - S(96.0f), S(1040.0f));
	const float tlH = S(TimelineHeight(tmode));
	// In ShowAll Slim mode, tuck closer to the bottom edge so it clears CS2's 100 HP / weapon bar cleanly.
	const bool showAllSlim = !expanded && !ownOnly && c.m.shell.gameUi == ShellModel::GameUi::ShowAll;
	const float bottomPad = showAllSlim ? S(10.0f) : S(36.0f);
	Rect tlCard = Rect::XYWH(std::floor((scr.W() - tlW) * 0.5f), scr.max.y - bottomPad - tlH, tlW, tlH);
	if (st.timeline.Custom()) {
		// Its saved place is where its bottom edge sits, so expanding grows it upward.
		const float k = PlaceScale();
		tlCard = Clamp(Rect::XYWH(st.timeline.x * k, st.timeline.y * k - tlH, tlW, tlH));
	}
	if (showAllSlim && s_movingSlot != CardSlot::Timeline) {
		// Keep a stale saved Slim timeline clear of CS2's bottom-center HP / weapon HUD (y <= 976 at 1080p).
		const float hudK = scr.H() / 1080.0f;
		const float hudTop = std::floor(892.0f * hudK);
		const float hudBot = std::floor(984.0f * hudK);
		const float hudL = std::floor(scr.Center().x - 355.0f * hudK);
		const float hudR = std::floor(scr.Center().x + 355.0f * hudK);
		if (tlCard.max.x > hudL && tlCard.min.x < hudR && tlCard.min.y < hudBot && tlCard.max.y > hudTop
			&& hudBot + tlH <= scr.max.y - S(4.0f)) {
			tlCard = Clamp(Rect::XYWH(tlCard.min.x, hudBot, tlW, tlH));
		}
	}
	BeginPanel("##vf.timeline", tlCard);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	Chrome(dl, tlCard, S(Surf().panelRadius));
	const Rect tlArea(tlCard.min.x + S(16.0f), tlCard.min.y, tlCard.max.x - S(16.0f), tlCard.max.y);
	if (sec && sec->OwnsTimeline(c)) sec->Timeline(c, tlArea, tmode);
	else Timeline(c, tlArea, tmode);
	// Dragged by its empty space like the other cards; the place kept is the bottom-left corner.
	Placement p = st.timeline;
	if (p.Custom()) p.y -= tlH / PlaceScale();
	const Placement before = p;
	DragCard("drag", CardSlot::Timeline, tlCard, p, st);
	if (p.x != before.x || p.y != before.y || !p.Custom() != !before.Custom()) {
		st.timeline = p;
		if (st.timeline.Custom()) st.timeline.y += tlH / PlaceScale();
	}
	EndPanel();
	return tlCard;
}

void Shell::InspectorCards(PanelCtx& c, Section* sec, float topY, float bottom, const Rect& avoidBar, const Shortcut* keys, int nKeys) {
	PanelCtx& ctx = c;
	ShellState& st = c.ui;
	const Surface& s = Surf();
	const float rad = S(s.panelRadius);
	const float margin = S(48.0f);
	const Rect scr = Screen();
	const bool hasList = sec && sec->HasList(c);
	const Rect tlCard(scr.min.x, bottom, scr.max.x, bottom); // the cards end above it
	if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) s_movingSlot = CardSlot::None; // also when the menu closed mid-drag
	const auto clearAvoidBar = [&](Rect r, CardSlot slot) -> Rect {
		if (!avoidBar.Valid() || s_movingSlot == slot) return r;
		const bool hitX = r.min.x < avoidBar.max.x + S(8.0f) && r.max.x > avoidBar.min.x - S(8.0f);
		const bool hitY = r.min.y < avoidBar.max.y + S(10.0f) && r.max.y > avoidBar.min.y - S(8.0f);
		if (hitX && hitY) {
			const float ny = std::max(topY, avoidBar.max.y + S(10.0f));
			return Clamp(Rect::XYWH(r.min.x, ny, r.W(), r.H()));
		}
		return r;
	};

	// ---------------------------------------------------------------------------------- inspector card
	// Its width is the user's, dragged by its left edge (1080p px at UI size 100%).
	const float inspLo = 320.0f, inspHi = std::min(760.0f, scr.W() / S(1.0f) * 0.45f);
	const float inspW1080 = SavedSize(st, "vf.inspW", 392.0f, inspLo, inspHi);
	const float inspW = std::floor(inspW1080 * S(1.0f));
	const Rect inspDef = Rect::XYWH(scr.max.x - margin - inspW, std::max(S(108.0f), topY), inspW, 10.0f);
	Rect insp = clearAvoidBar(Placed(st.inspector, inspDef), CardSlot::Inspector);
	const float maxH = std::max(S(200.0f), tlCard.min.y - S(16.0f) - insp.min.y);
	if (sec) {
		InspectorHead h;
		sec->Head(ctx, h);
		const float padX = S(16.0f), padT = S(14.0f), padB = S(16.0f);
		const float capH = LineH(FontRole::Tiny), titleH = LineH(FontRole::Title), sumH = LineH(FontRole::Small);
		const bool hasCap = h.caption && *h.caption, hasSum = h.summary && *h.summary;
		const float hintW = inspW - padX * 2.0f;
		// The head actions sit beside the caption and title; the summary runs the card's full width
		// under them and wraps, so it never slides under a button or gets cut.
		const float topH = (hasCap ? capH + S(4.0f) : 0.0f) + titleH;
		const char* sumStarts[8];
		const char* sumEnds[8];
		const int sumLines = hasSum ? WrapLines(FontRole::Small, h.summary, hintW, sumStarts, sumEnds, 8) : 0;
		const float headH = topH + (float)sumLines * sumH + S(6.0f);
		const float hintsH = nKeys > 0 ? S(14.0f) + ShortcutHints(nullptr, Rect(0, 0, hintW, 0), keys, nKeys, false) : 0.0f;
		const float tabsH = InspectorTabs(ctx, *sec, Rect(0.0f, 0.0f, hintW, 0.0f), false);
		const float want = padT + headH + tabsH + m_inspectorH + hintsH + padB;
		// Its height fits the content, unless the user dragged the bottom edge (then the body scrolls).
		const float fitH = std::min(maxH, std::max(S(160.0f), want));
		const auto heldH = st.values.find("vf.inspH");
		const float cardH = (heldH != st.values.end() && heldH->second > 0.0f)
			? std::clamp(heldH->second * S(1.0f), S(160.0f), maxH) : fitH;
		insp = clearAvoidBar(Placed(st.inspector, Rect::XYWH(inspDef.min.x, inspDef.min.y, inspW, cardH)), CardSlot::Inspector);

		BeginPanel("##vf.inspector", insp);
		// The left edge resizes the card; a moved card keeps its right edge where it is. The bottom edge
		// sets its height.
		const bool edge = Splitter("split", Rect(insp.min.x, insp.min.y + rad, insp.min.x + S(5.0f), insp.max.y - rad), true, -1.0f,
			st, "vf.inspW", inspW1080, inspLo, inspHi);
		const bool edgeB = Splitter("splitb", Rect(insp.min.x + rad, insp.max.y - S(5.0f), insp.max.x - rad, insp.max.y), false, 1.0f,
			st, "vf.inspH", cardH / S(1.0f), 160.0f, maxH / S(1.0f));
		{
			const float nowW = SavedSize(st, "vf.inspW", 392.0f, inspLo, inspHi);
			if (nowW != inspW1080 && st.inspector.Custom())
				st.inspector.x = std::max(0.0f, st.inspector.x - (nowW - inspW1080) * S(1.0f) / PlaceScale());
		}
		ImGui::PushID(sec->Key());
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, insp, rad);
		const float x = insp.min.x + padX, right = insp.max.x - padX;
		float y = insp.min.y + padT;

		// Head: caption, title and note, the summary; the section's head actions and the list toggle on
		// the right.
		const float aw = sec->HeadActionsWidth(ctx);
		const float bh = S(s.controlH);
		float ar = right;
		if (aw > 0.0f) {
			sec->HeadActions(ctx, Rect(ar - aw, y, ar, y + topH));
			ar -= aw + S(6.0f);
		}
		if (hasList) {
			const Rect tg(ar - bh, y + (topH - bh) * 0.5f, ar, y + (topH + bh) * 0.5f);
			if (IconButton("listtoggle", tg, st.listOpen ? Icon::ChevronRight : Icon::ChevronLeft, ButtonKind::Plain, true,
				st.listOpen ? T("Hide the list") : T("Show the list"))) {
				st.listOpen = !st.listOpen;
				st.Touch();
			}
			ar -= bh + S(6.0f);
		}
		if (hasCap) { Caption(dl, ImVec2(x, y), Ink::Muted, h.caption, 1.6f, FontRole::Tiny); y += capH + S(4.0f); }
		HeadTitle(dl, ImVec2(x, y), ar, h.title, h.titleNote, Ink::Strong, Ink::Muted);
		y += titleH;
		for (int i = 0; i < sumLines; ++i) {
			Text(dl, FontRole::Small, ImVec2(x, y), Ink::Muted, sumStarts[i], sumEnds[i]);
			y += sumH;
		}
		y += S(6.0f);

		y += InspectorTabs(ctx, *sec, Rect(x, y, right, insp.max.y), true);

		// Body, scrolled when the card is at its tallest.
		const Rect area(insp.min.x, y, insp.max.x, insp.max.y - padB - hintsH);
		const char* page = BeginTabs(ctx, *sec);
		const float scroll = BeginScroll(page, area);
		Column col(area, scroll, 16.0f);
		sec->Inspector(ctx, col);
		EndScroll(page, area, col.Used());
		EndTabs();
		m_inspectorH = col.Used();

		if (nKeys > 0) {
			const float hy = insp.max.y - padB - hintsH;
			dl->AddLine(ImVec2(x, hy + S(2.0f)), ImVec2(right, hy + S(2.0f)), s.line, 1.0f);
			ShortcutHints(dl, Rect(x, hy + S(14.0f), right, insp.max.y), keys, nKeys, true);
		}
		DragCard("drag", CardSlot::Inspector, insp, st.inspector, st);
		ImGui::PopID();
		if (edge) SplitterEdge(dl, ImVec2(insp.min.x + 1.0f, insp.min.y + rad), ImVec2(insp.min.x + 1.0f, insp.max.y - rad));
		if (edgeB) SplitterEdge(dl, ImVec2(insp.min.x + rad, insp.max.y - 1.0f), ImVec2(insp.max.x - rad, insp.max.y - 1.0f));
		EndPanel();
	}

	// ---------------------------------------------------------------------------------- list flyout
	if (hasList && st.listOpen) {
		// Its width and height are the user's too: the left edge and the bottom edge.
		const float listLo = 220.0f, listHi = std::min(560.0f, scr.W() / S(1.0f) * 0.4f);
		const float listW1080 = SavedSize(st, "vf.listW", 256.0f, listLo, listHi);
		const float w = std::floor(listW1080 * S(1.0f));
		// As in Studio: buttons that do not share the caption's row get a row of their own.
		const char* title = sec->ListTitle(ctx);
		const float aw = sec->ListActionsWidth(ctx);
		const bool ownRow = aw > 0.0f && S(14.0f) + CaptionWidth(title, 1.6f, FontRole::Tiny) + S(14.0f) > w - S(10.0f) - aw;
		const float capH = S(40.0f);
		const float headH = capH + (ownRow ? S(34.0f) : 0.0f);
		const float want = headH + m_listH + S(10.0f);
		const float maxListH = std::max(S(160.0f), tlCard.min.y - S(16.0f) - insp.min.y);
		const auto heldH = st.values.find("vf.listH");
		const float h = (heldH != st.values.end() && heldH->second > 0.0f)
			? std::clamp(heldH->second * S(1.0f), S(120.0f), maxListH)
			: std::min(maxListH, std::max(S(120.0f), want));
		const Rect def = Rect::XYWH(insp.min.x - S(12.0f) - w, insp.min.y, w, h);
		Rect card = clearAvoidBar(Placed(st.list, def), CardSlot::List);
		if (s_movingSlot != CardSlot::List) {
			card = clearAvoidBar(Beside(card, insp), CardSlot::List);
			// In ShowAll (Demo Viewfinder), if a wide list flyout reaches into CS2's top-center
			// scoreboard (y <= 196 at 1080p), drop it cleanly below the scoreboard.
			if (!c.m.shell.Live() && c.m.shell.gameUi == ShellModel::GameUi::ShowAll) {
				const float hudK = scr.H() / 1080.0f;
				const float sbRight = std::floor(scr.Center().x + 348.0f * hudK);
				const float sbBottom = std::floor(202.0f * hudK);
				if (card.min.x < sbRight + S(8.0f) && card.min.y < sbBottom)
					card = Clamp(Rect::XYWH(card.min.x, sbBottom, card.W(), card.H()));
			}
		}
		BeginPanel("##vf.list", card);
		const bool edgeL = Splitter("splitl", Rect(card.min.x, card.min.y + rad, card.min.x + S(5.0f), card.max.y - rad), true, -1.0f,
			st, "vf.listW", listW1080, listLo, listHi);
		{
			// A moved card keeps its right edge where it is.
			const float nowW = SavedSize(st, "vf.listW", 256.0f, listLo, listHi);
			if (nowW != listW1080 && st.list.Custom())
				st.list.x = std::max(0.0f, st.list.x - (nowW - listW1080) * S(1.0f) / PlaceScale());
		}
		const bool edgeB = Splitter("splitb", Rect(card.min.x + rad, card.max.y - S(5.0f), card.max.x - rad, card.max.y), false, 1.0f,
			st, "vf.listH", h / S(1.0f), 120.0f, maxListH / S(1.0f));
		ImGui::PushID(sec->Key());
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, card, rad);
		const Rect head(card.min.x, card.min.y, card.max.x, card.min.y + headH);
		const Rect capRow(card.min.x, card.min.y, card.max.x, card.min.y + capH);
		float x = head.min.x + S(14.0f);
		Caption(dl, ImVec2(x, capRow.Center().y - LineH(FontRole::Tiny) * 0.5f), Ink::Muted, title, 1.6f, FontRole::Tiny);
		x += CaptionWidth(title, 1.6f, FontRole::Tiny) + S(8.0f);
		const float ar = head.max.x - S(10.0f);
		const float actY = ownRow ? capRow.max.y + S(12.0f) : capRow.Center().y;
		if (const char* note = sec->ListNote(ctx)) {
			const Rect nr(x, capRow.min.y, ownRow ? ar : ar - aw - S(6.0f), capRow.max.y);
			char cut[120];
			TextIn(dl, FontRole::Small, nr, Ink::Muted, Ellipsize(FontRole::Small, note, nr.W(), cut, (int)sizeof(cut)), 0.0f);
		}
		if (aw > 0.0f) sec->ListActions(ctx, Rect(ar - aw, actY - S(13.0f), ar, actY + S(13.0f)));
		const Rect area(card.min.x, head.max.y, card.max.x, card.max.y - S(10.0f));
		const float scroll = BeginScroll("list", area);
		m_listH = sec->List(ctx, area, scroll);
		EndScroll("list", area, m_listH);
		DragCard("drag", CardSlot::List, card, st.list, st);
		ImGui::PopID();
		if (edgeL) SplitterEdge(dl, ImVec2(card.min.x + 1.0f, card.min.y + rad), ImVec2(card.min.x + 1.0f, card.max.y - rad));
		if (edgeB) SplitterEdge(dl, ImVec2(card.min.x + rad, card.max.y - 1.0f), ImVec2(card.max.x - rad, card.max.y - 1.0f));
		EndPanel();
	}
}

// ============================================================================================ Live

void Shell::Live(PanelCtx& c) {
	const Model& m = c.m;
	ShellState& st = c.ui;
	const Surface& s = Surf();
	const Rect scr = Screen();
	const float rad = S(s.panelRadius);
	const float margin = S(48.0f);
	const std::vector<Section*>& sections = LiveSections();
	Section* sec = CurrentSection(st, Workspace::Config);
	// If a demo left Config on demo-only Customize, show the first Live section without clobbering saved state.
	if (!sections.empty() && std::find(sections.begin(), sections.end(), sec) == sections.end()) sec = sections.front();
	PanelCtx& ctx = c;
	const Shortcut* keys = nullptr;
	const int nKeys = sec ? sec->Shortcuts(ctx, keys) : 0;
	const bool mouseUi = m.shell.liveCursor;
	bool& deckShow = c.Flag("live.deck.show", true);
	float deckTop = S(112.0f);
	float liveCardsTop = S(108.0f);
	Rect liveBarRect;

	m_gameRect = scr;
	m_gameFramed = false;
	SetBackdrop(scr.max, scr.W() / std::max(1.0f, scr.H()), true);

	// While the UI holds the mouse, a click between the cards does nothing: on the bare game it would
	// fire the player's gun. Behind every card. The Scene Editor's own view takes those clicks while it
	// is on (picking, dragging, placing), so it is left alone then.
	const bool sceneView = sec && std::strcmp(sec->Key(), "config.scene") == 0 && m.sceneEditor.enabled;
	if (mouseUi && !sceneView) {
		BeginPanel("##live.catch", scr);
		ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());
		EndPanel();
	}

	// ---------------------------------------------------------------------------------- test bar
	{
		// Left to right, in the order a test runs: where you are, what the bots are doing, the record and
		// play loop (the same lines and the same state as Config > Bots), the two cards it can show, who
		// has the mouse, and the way out. Groups are told apart by space.
		const BotsModel& b = m.bots;
		const bool ok = b.available;
		const bool busy = b.phase != "idle" && b.phase != "finished";
		const char* title = T("Private match");
		const char* map = m.shell.map.empty() ? T("No map loaded") : m.shell.map.c_str();
		const char* mouse = mouseUi ? T("Mouse: UI") : m.sceneEditor.enabled ? T("Mouse: Camera") : T("Mouse: Game");
		const float pad = S(16.0f), gap = S(6.0f);
		float groupGap = S(16.0f);
		const float bh = S(s.controlH);
		const float infoW = std::max(S(17.0f) + CaptionWidth(title, 1.6f, FontRole::Tiny), TextSize(FontRole::BodyBold, map).x);
		// The state chip reserves its widest label and the widest clock (tabular figures), never the
		// current text, so nothing in the bar moves as the pass runs or the state changes.
		const float pillW = S(34.0f) + Bots::StateLabelWidth(FontRole::Body) + S(10.0f) + Bots::StateSlotWidth();
		const float recW = ButtonWidth(T("Record"), b.recordKey.c_str()), stopW = ButtonWidth(T("Stop"));
		const float playW = ButtonWidth(T("Play"), b.playKey.c_str());
		const float loopW = ButtonWidth(T("Loop")), takesW = ButtonWidth(T("Takes"));
		const float mouseW = ButtonWidth(mouse, "G");
		const float exitW = ButtonWidth(T("Exit"), "Ins");
		const auto widthOf = [&](bool info, float gg) {
			return pad + (info ? infoW + gg : 0.0f) + pillW + gg + recW + gap + stopW + gap + playW + gg + loopW + gap
				+ takesW + gg + mouseW + gg + (bh + gap) * 2.0f + exitW + pad;
		};
		// Tighten group spacing before dropping the map on narrow/4:3/scaled screens so the bar stays on-screen.
		const float maxBarW = scr.W() - S(24.0f);
		bool showInfo = widthOf(true, groupGap) <= maxBarW;
		if (!showInfo && widthOf(false, groupGap) > maxBarW) groupGap = S(8.0f);
		if (!showInfo && widthOf(true, groupGap) <= maxBarW) showInfo = true;
		const float w0 = widthOf(showInfo, groupGap);
		// With the mouse on the player the cards stay up but take nothing: the bar grows a line that says
		// how to get it back.
		//
		// Out of the player's own eyes (the Scene Editor's camera, the view from behind) the line stays up
		// whoever has the mouse, says which view this is, and holds the way back.
		const bool flying = m.shell.freeCam || m.sceneEditor.enabled;
		const bool away = flying || b.thirdPerson;
		const char* aimHint = T("The mouse aims the player. Press G to use the menu.");
		const char* gameHint = flying ? T("The mouse flies the camera. Press G to use the menu, or Esc to go back to your own view.") : aimHint;
		const char* awayHint = flying ? T("You are looking through the free camera. Hold the right mouse button and use W, A, S, D to fly.")
			: T("You are looking at your player from behind.");
		const char* hint = mouseUi && away ? awayHint : gameHint;
		const float rowH = S(54.0f);
		const bool backBtn = away && mouseUi;
		const char* backL = T("Back to my view");
		const float backW = ButtonWidth(backL) + S(12.0f);
		// One size for as long as the view is away: holding the right button to fly must not make it jump.
		const float hintH = away ? bh + S(18.0f) : mouseUi ? 0.0f : LineH(FontRole::Small) + S(14.0f);
		const float hintW = away ? std::max(TextSize(FontRole::Small, awayHint).x + backW, TextSize(FontRole::Small, gameHint).x)
			: TextSize(FontRole::Small, aimHint).x;
		const float w = std::min(maxBarW, std::max(w0, hintW + pad * 2.0f));
		const Rect barDefault = Rect::XYWH(std::floor((scr.W() - w) * 0.5f), S(28.0f), w, rowH + hintH);
		deckTop = barDefault.min.y + rowH + S(14.0f);   // under the bar's row, so the G hint line does not move it
		if (away) deckTop += hintH;
		liveCardsTop = away ? deckTop : S(108.0f);      // the section's cards start under it too
		const Rect bar = Placed(ValuePlace(st, "live.bar"), barDefault);
		liveBarRect = bar;
		const float rowC = bar.min.y + rowH * 0.5f;
		BeginPanel("##live.bar", bar);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, bar, rad);
		if (!mouseUi || away) {
			const Rect line(bar.min.x + pad, bar.min.y + rowH, bar.max.x - pad, bar.max.y - S(backBtn ? 4.0f : 6.0f));
			dl->AddLine(ImVec2(line.min.x, line.min.y), ImVec2(line.max.x, line.min.y), s.line);
			if (backBtn) {
				// The sentence and its button read as one, centred under the bar's row.
				const float tw = TextSize(FontRole::Small, hint).x, cy = line.Center().y;
				const float x0 = std::floor(line.Center().x - (tw + backW) * 0.5f);
				TextIn(dl, FontRole::Small, Rect(x0, line.min.y, x0 + tw, line.max.y), Ink::Body, hint, 0.0f);
				if (Button("myview", Rect(x0 + tw + S(12.0f), cy - bh * 0.5f, x0 + tw + backW, cy + bh * 0.5f), backL, ButtonKind::Primary))
					c.act.Run("mirv_filmmaker sceneeditor myview");
				Tooltip(T("Puts you back in your player's eyes. Closing the menu does the same for the free camera."));
			} else {
				TextIn(dl, FontRole::Small, line, Ink::Warn, hint, 0.5f);
			}
		}
		float x = bar.min.x + std::max(0.0f, std::floor((w - w0) * 0.5f)) + pad;
		const float by = rowC - bh * 0.5f;
		if (showInfo) {
			const float capH = LineH(FontRole::Tiny), mapH = LineH(FontRole::BodyBold);
			const float y0 = rowC - (capH + S(3.0f) + mapH) * 0.5f;
			dl->AddCircleFilled(ImVec2(x + S(4.0f), y0 + capH * 0.5f), S(4.0f), Ink::Ok);
			Caption(dl, ImVec2(x + S(14.0f), y0), Ink::Muted, title, 1.6f, FontRole::Tiny);
			Text(dl, FontRole::BodyBold, ImVec2(x, y0 + capH + S(3.0f)), Ink::Strong, map);
			x += infoW + groupGap;
		}

		// What the bots are doing: a dot and a sentence, with the pass's progress along the bottom edge.
		{
			const Rect pill(x, by, x + pillW, by + bh);
			const float prad = S(s.controlRadius);
			const ImU32 tone = ok ? Bots::StateTone(b) : Ink::Faint;
			dl->AddRectFilled(pill.min, pill.max, Wash(0x0d), prad);
			if (ok && Bots::Active(b)) dl->AddRect(pill.min, pill.max, Fade(tone, 0.55f), prad, 0, 1.0f);
			dl->AddCircleFilled(ImVec2(pill.min.x + S(14.0f), pill.Center().y - S(1.0f)), S(4.5f), tone);
			Bots::StateRow(dl, Rect(pill.min.x + S(26.0f), pill.min.y, pill.max.x - S(8.0f), pill.max.y - S(3.0f)), b, ok, FontRole::Body);
			const Rect track(pill.min.x + S(8.0f), pill.max.y - S(4.0f), pill.max.x - S(8.0f), pill.max.y - S(2.0f));
			dl->AddRectFilled(track.min, track.max, Wash(0x14), S(1.0f));
			const float p = Bots::Progress(b);
			if (ok && b.recording) dl->AddRectFilled(track.min, track.max, Fade(Ink::Danger, 0.8f), S(1.0f));
			else if (ok && p > 0.0f) dl->AddRectFilled(track.min, ImVec2(track.min.x + track.W() * p, track.max.y), Ink::Ok, S(1.0f));
			x += pillW + groupGap;
		}

		// The record and play loop, the thing testers run most. The next move is the accent one: Record
		// with nothing recorded, Stop while something runs, else Play. Recording closes the UI (it needs
		// the game).
		const bool stopIsNext = b.recording || busy;
		if (Button("rec", Rect(x, by, x + recW, by + bh), T("Record"),
			b.recording ? ButtonKind::Danger : (b.takes.empty() ? ButtonKind::Primary : ButtonKind::Plain), ok && !b.recording,
			b.recordKey.c_str()))
			Bots::RecordTake(ctx);
		Tooltip(TF("Closes this panel and records everything you do from where you stand. Takes you already recorded play along. {0} does the same.",
			b.recordKey.c_str()));
		x += recW + gap;
		if (Button("stop", Rect(x, by, x + stopW, by + bh), T("Stop"), stopIsNext ? ButtonKind::Primary : ButtonKind::Plain,
			ok && (b.recording || busy)))
			Bots::StopTakes(ctx);
		Tooltip(T("Ends the recording and keeps it, or stops the bots where they are."));
		x += stopW + gap;
		if (Button("play", Rect(x, by, x + playW, by + bh), T("Play"),
			(!stopIsNext && !b.takes.empty()) ? ButtonKind::Primary : ButtonKind::Plain, ok && !b.takes.empty() && !b.recording,
			b.playKey.c_str()))
			Bots::PlayTakes(ctx);
		Tooltip(TF("Plays every take once as a real bot, while you stay where you are. A bot you killed comes back at its start. {0} does the same.",
			b.playKey.c_str()));
		x += playW + groupGap;

		// Loop, and the takes card (disabled cleanly when bots are unavailable so neither chip is a dead no-op).
		if (Chip("loop", Rect(x, by, x + loopW, by + bh), T("Loop"), b.loop, nullptr, ok) && ok) Bots::ToggleLoop(ctx);
		Tooltip(T("Plays again from the start after the last take ends. When this is off, bots stay where their takes ended."));
		x += loopW + gap;
		if (Chip("takes", Rect(x, by, x + takesW, by + bh), T("Takes"), ok && deckShow, nullptr, ok) && ok) {
			deckShow = !deckShow;
			st.Touch();
		}
		x += takesW + groupGap;

		// Who has the mouse. Clicking it hands the mouse to the player; G brings it back.
		if (Chip("mouse", Rect(x, by, x + mouseW, by + bh), mouse, mouseUi, "G")) c.act.Run("mirv_filmmaker ui mouse game");
		Tooltip(m.sceneEditor.enabled ? T("G switches the mouse between this menu and flying the camera.")
			: T("G switches the mouse between this menu and aiming the player."));
		x += mouseW + groupGap;

		const Rect presets(x, by, x + bh, by + bh);
		const bool presetOn = !m.shell.configPreset.empty();
		if (IconButton("presetsbtn", presets, Icon::Folder, presetOn ? ButtonKind::Toggled : ButtonKind::Ghost, true,
			presetOn ? Fmt("%s \xC2\xB7 %s", T("Config presets"), m.shell.configPreset.c_str()) : T("Config presets")))
			ImGui::OpenPopup("presets");
		if (m_openPresets) { m_openPresets = false; ImGui::OpenPopup("presets"); }
		PresetsPopup(ctx, presets);
		x += bh + gap;
		const Rect gear(x, by, x + bh, by + bh);
		if (IconButton("gear", gear, Icon::Gear, ButtonKind::Ghost, true, T("Display"))) ImGui::OpenPopup("display");
		DisplayPopup(ctx, gear);
		x += bh + gap;
		if (Button("exit", Rect(x, by, x + exitW, by + bh), T("Exit"), ButtonKind::Plain, true, "Ins")) Exit(ctx);
		Tooltip(T("Closes the menu and gives the mouse back to the player. Insert opens it again."));
		DragValueCard("drag", CardSlot::LiveBar, bar, "live.bar", st);
		EndPanel();
	}

	// ---------------------------------------------------------------------------------- dock
	{
		const float item = S(56.0f), gap = S(4.0f), pad = S(8.0f);
		const int n = (int)sections.size();
		const float dockY = std::floor(std::max(S(140.0f), scr.H() * (300.0f / 1080.0f)));
		const float gaps = (float)std::max(0, n - 1) * gap;
		// Shrink items on short/scaled screens matching Viewfinder's dock so none clip past the bottom edge.
		const float room = scr.H() - S(8.0f) - (st.dock.Custom() ? 0.0f : dockY) - pad * 2.0f - gaps;
		const float itemH = std::min(item, std::floor(room / (float)std::max(1, n)));
		const float h = pad * 2.0f + (float)n * itemH + gaps;
		const float w = S(72.0f);
		Rect card = Placed(st.dock, Rect::XYWH(margin, dockY, w, h));
		BeginPanel("##live.dock", card);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, card, rad);
		float y = card.min.y + pad;
		const float x0 = card.min.x + (w - item) * 0.5f;
		for (Section* it : sections) {
			if (RailItem(it->Key(), Rect(x0, y, x0 + item, y + itemH), it->RailIcon(), T(it->Label()), it == sec)) SelectSection(st, it);
			// Bots wears the state while a take records or a pass plays, whichever card is up.
			if (m.bots.available && Bots::Active(m.bots) && std::strcmp(it->Key(), "config.bots") == 0) {
				const ImVec2 at(x0 + item - S(13.0f), y + S(11.0f));
				dl->AddCircleFilled(at, S(6.0f), Ink::OnFill);
				dl->AddCircleFilled(at, S(4.0f), Bots::StateTone(m.bots));
			}
			y += itemH + gap;
		}
		DragCard("drag", CardSlot::Dock, card, st.dock, st);
		EndPanel();
	}

	// ---------------------------------------------------------------------------------- takes card
	// The takes stay in reach while another section is up: Effects or Look open on the right, the takes
	// on the left, so a change and the take it affects are on screen together. The Takes chip in the test
	// bar shows and hides it.
	if (deckShow && m.bots.available) {
		const BotsModel& b = m.bots;
		const float headH = S(46.0f);
		bool& fold = c.Flag("live.deck.fold", false);
		// Right of the dock and of CS2's radar, clamped clear of the right-side Inspector/List on narrow screens.
		float x0 = std::max(margin + S(72.0f) + S(14.0f), std::floor(scr.H() * (296.0f / 1080.0f)));
		float w = S(344.0f);
		const Placement deckPlace = ValuePlace(st, "live.deck");
		if (!deckPlace.Custom()) {
			const float inspWEst = std::floor(SavedSize(st, "vf.inspW", 392.0f, 320.0f, 760.0f) * S(1.0f));
			const bool hasList = sec && sec->HasList(ctx) && st.listOpen;
			const float listWEst = hasList ? std::floor(SavedSize(st, "vf.listW", 256.0f, 220.0f, 560.0f) * S(1.0f)) + S(12.0f) : 0.0f;
			const float rightLimit = scr.max.x - margin - inspWEst - listWEst - S(12.0f);
			if (x0 + w > rightLimit) {
				const float minX = margin + S(72.0f) + S(10.0f);
				x0 = std::max(minX, rightLimit - w);
				if (x0 + w > rightLimit) w = std::max(S(240.0f), rightLimit - x0);
			}
		}
		const float maxH = std::max(S(160.0f), scr.H() - deckTop - S(40.0f));
		const float h = std::min(maxH, headH + (fold ? 0.0f : m_deckH + S(14.0f)));
		const Rect card = Placed(deckPlace, Rect::XYWH(x0, deckTop, w, h));
		BeginPanel("##live.deck", card);
		ImGui::PushID("live.deck");
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Chrome(dl, card, rad);
		const float x = card.min.x + S(16.0f), right = card.max.x - S(10.0f);
		const float cy = card.min.y + headH * 0.5f;
		const float fb = S(26.0f);
		const Rect foldBtn(right - fb, cy - fb * 0.5f, right, cy + fb * 0.5f);
		if (IconButton("fold", foldBtn, fold ? Icon::ChevronDown : Icon::ChevronUp, ButtonKind::Ghost, true,
			fold ? T("Show the takes") : T("Fold the takes"))) {
			fold = !fold;
			st.Touch();
		}
		const char* cap = T("Takes");
		Caption(dl, ImVec2(x, cy - LineH(FontRole::Tiny) * 0.5f), Ink::Muted, cap, 1.6f, FontRole::Tiny);
		const char* sum = b.takes.empty() ? T("None") : TF("{0} of {1} play", Bots::PlayCount(b), (int)b.takes.size());
		// Right-aligned against the fold button, in tabular figures: nothing else is placed from its width.
		TextIn(dl, FontRole::NumSmall, Rect(x + CaptionWidth(cap, 1.6f, FontRole::Tiny) + S(10.0f), card.min.y, foldBtn.min.x - S(6.0f), card.min.y + headH),
			Ink::Muted, sum, 1.0f);
		if (!fold) {
			const Rect area(card.min.x, card.min.y + headH, card.max.x, card.max.y - S(14.0f));
			const float scroll = BeginScroll("deck", area);
			Column col(area, scroll, 16.0f);
			Bots::Deck(ctx, col);
			EndScroll("deck", area, col.Used());
			m_deckH = col.Used();
		}
		DragValueCard("drag", CardSlot::LiveDeck, card, "live.deck", st);
		ImGui::PopID();
		EndPanel();
	}

	// ---------------------------------------------------------------------------------- timeline, cards
	// Only a section's own timeline (the Scene Editor's): a private match has no demo to scrub.
	const Rect tlCard = TimelineCard(ctx, sec, true);
	InspectorCards(ctx, sec, liveCardsTop, tlCard.min.y, liveBarRect, keys, nKeys);
	if (sec) sec->Overlay(ctx, m_gameRect);
}

} // namespace Ui
} // namespace Filmmaker
