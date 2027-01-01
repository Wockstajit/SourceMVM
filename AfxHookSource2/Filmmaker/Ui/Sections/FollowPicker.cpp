// Camera › Follow: the Bone Picker's names and its overlay. See FollowPicker.h.
//
// The overlay is the port of CameraEditorBonePickerJs.h's layer over the preview: the player's skeleton
// (round dots) and the held gun's points (diamonds) at the positions the backend projected, a name tag
// over every other player, and the pointer rules: a click on a dot or a tag picks it, a drag anywhere
// else circles the player, the wheel moves the camera in or out.

#include "FollowPicker.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

struct BonePart {
	const char* key;
	const char* english;
	bool common;
};

// The joints named in words (CameraEditorBonePickerJs.h FOL_BONE_PARTS).
const BonePart kParts[] = {
	{ "head", TX("Head"), true }, { "neck", TX("Neck"), true }, { "spine", TX("Spine"), true }, { "pelvis", TX("Pelvis"), true },
	{ "clavicle", TX("Collarbone"), true }, { "arm_upper", TX("Upper arm"), true }, { "arm_lower", TX("Forearm"), true },
	{ "hand", TX("Hand"), true }, { "leg_upper", TX("Thigh"), true }, { "leg_lower", TX("Shin"), true },
	{ "ankle", TX("Ankle"), true }, { "ball", TX("Toes"), true },
};

const BonePart* FindPart(const std::string& part) {
	for (const BonePart& p : kParts)
		if (part == p.key) return &p;
	return nullptr;
}

struct ParsedBone {
	std::string part, index, extra;
	char side = 0; // 'l', 'r' or 0
};

// "arm_upper_L" -> arm_upper / l, "spine_2" -> spine 2, "leg_upper_L_TWIST1" -> extra TWIST1.
ParsedBone ParseBone(const std::string& name) {
	ParsedBone out;
	std::string n = name;
	for (size_t i = 0; i + 1 < n.size(); ++i) {
		if (n[i] != '_') continue;
		const char s = (char)std::tolower((unsigned char)n[i + 1]);
		if (s != 'l' && s != 'r') continue;
		if (i + 2 == n.size()) { out.side = s; n.resize(i); break; }
		if (n[i + 2] == '_' && i + 3 < n.size()) { out.side = s; out.extra = n.substr(i + 3); n.resize(i); break; }
	}
	const size_t us = n.rfind('_');
	if (us != std::string::npos && us + 1 < n.size()) {
		bool digits = true;
		for (size_t i = us + 1; i < n.size(); ++i) digits = digits && std::isdigit((unsigned char)n[i]);
		if (digits) { out.index = n.substr(us + 1); n.resize(us); }
	}
	for (char& ch : n) ch = (char)std::tolower((unsigned char)ch);
	out.part = n;
	return out;
}

std::string SpacesFor(std::string s, bool lower) {
	for (char& ch : s) {
		if (ch == '_') ch = ' ';
		else if (lower) ch = (char)std::tolower((unsigned char)ch);
	}
	return s;
}

// The overlay sits on the game picture, not on a panel, so it uses the theme's meaning colours (Tone::)
// rather than the surfaces'.
constexpr ImU32 kGun = Tone::Gun;
constexpr ImU32 kTeamT = Tone::TeamT;
constexpr ImU32 kTeamCt = Tone::TeamCt;
constexpr ImU32 kTeamNone = Tone::TeamNone;
constexpr ImU32 kHalo = Tone::HudOutline;
constexpr ImU32 kChip = Tone::HudScrim;

const char* TeamTag(int team) { return team == 3 ? "CT" : team == 2 ? "T" : nullptr; }

enum class HitKind : unsigned char { None, Body, Gun, Player };
struct Hit {
	HitKind kind = HitKind::None;
	int i = -1;
	bool operator==(const Hit& o) const { return kind == o.kind && i == o.i; }
};

struct PickerUi {
	bool pressed = false;      // the pointer is down on the view
	bool moved = false;        // ... and has moved past the click slop
	ImVec2 start = ImVec2(0, 0);
	Hit atPress;
	double actedAt = -100.0;   // the last pick: a second one inside 0.35 s is dropped
	Hit hover;
};
PickerUi g_ui;

struct TagBox {
	int i;
	float x0, y0, x1, y1;
};

} // namespace

std::string FollowBoneMountName(const std::string& id) { return id.rfind("bone:", 0) == 0 ? id.substr(5) : std::string(); }
std::string FollowGunMountName(const std::string& id) { return id.rfind("gun:", 0) == 0 ? id.substr(4) : std::string(); }

bool FollowBoneIsCommon(const std::string& name) {
	size_t len = name.size();
	for (size_t i = 0; i + 1 < len; ++i) {
		if (name[i] != '_') continue;
		const char s = (char)std::tolower((unsigned char)name[i + 1]);
		if (s != 'l' && s != 'r') continue;
		if (i + 2 == len) { len = i; break; }
		if (name[i + 2] == '_' && i + 3 < len) return false;
	}
	size_t us = len;
	while (us > 0 && name[us - 1] != '_') --us;
	if (us > 0 && us < len) {
		bool digits = true;
		for (size_t i = us; i < len; ++i) digits = digits && std::isdigit((unsigned char)name[i]);
		if (digits) len = us - 1;
	}
	if (len == 0 || len > 16) return false;
	char part[17];
	for (size_t i = 0; i < len; ++i) part[i] = (char)std::tolower((unsigned char)name[i]);
	part[len] = '\0';
	for (const BonePart& p : kParts)
		if (std::strcmp(part, p.key) == 0) return true;
	return false;
}

std::string FollowBoneLabel(const std::string& name, bool shortForm) {
	const ParsedBone p = ParseBone(name);
	const BonePart* known = FindPart(p.part);
	std::string word = known ? std::string(T(known->english)) : SpacesFor(p.part, false);
	// A numbered chain (spine_0..3) keeps its number; a lone numbered bone (head_0) drops it.
	if (!p.index.empty() && p.part == "spine") word += " " + p.index;
	else if (!p.index.empty() && !known) word += " " + p.index;
	if (!p.extra.empty()) word += " (" + SpacesFor(p.extra, true) + ")";
	if (shortForm || !p.side) return word;
	return p.side == 'l' ? std::string(TF("{0} \xC2\xB7 left", word.c_str())) : std::string(TF("{0} \xC2\xB7 right", word.c_str()));
}

std::string FollowGunLabel(const std::string& id) {
	std::string lower = id;
	for (char& ch : lower) ch = (char)std::tolower((unsigned char)ch);
	if (lower == "weapon") return T("Gun body");
	std::string s = SpacesFor(id, false);
	if (!s.empty()) s[0] = (char)std::toupper((unsigned char)s[0]);
	return s;
}

std::string FollowGunPointLabel(const FollowModel::Picker::GunPoint& point) {
	return point.label.empty() ? FollowGunLabel(point.id) : point.label;
}

ImU32 FollowTeamColor(int team) { return team == 3 ? kTeamCt : team == 2 ? kTeamT : kTeamNone; }
ImU32 FollowGunColor() { return kGun; }

// ------------------------------------------------------------------------------------------- overlay

void FollowPickerOverlay(PanelCtx& c, const Rect& view) {
	const FollowModel::Picker& pk = c.m.follow.picker;
	if (!pk.open || !view.Valid()) {
		g_ui = PickerUi();
		return;
	}
	ImGuiIO& io = ImGui::GetIO();
	const float w = view.W(), h = view.H();

	ImGui::SetNextWindowPos(view.min);
	ImGui::SetNextWindowSize(ImVec2(w, h));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus
		| ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
	const bool shown = ImGui::Begin("##follow_picker", nullptr, flags);
	ImGui::PopStyleVar(2);
	if (!shown) {
		ImGui::End();
		return;
	}
	// In Viewfinder the view is the whole screen: sit behind the floating cards so they keep the pointer.
	if (CurrentScope().layout == Layout::Viewfinder) ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());

	ImGui::SetCursorScreenPos(view.min);
	ImGui::InvisibleButton("##view", ImVec2(w, h));
	const bool hovered = ImGui::IsItemHovered();
	const bool activated = ImGui::IsItemActivated();
	const bool active = ImGui::IsItemActive();
	const bool deactivated = ImGui::IsItemDeactivated();
	ImDrawList* dl = ImGui::GetWindowDrawList();

	const float lx = io.MousePos.x - view.min.x, ly = io.MousePos.y - view.min.y;
	const auto P = [&](float fx, float fy) { return ImVec2(view.min.x + fx * w, view.min.y + fy * h); };
	const bool dragging = g_ui.pressed && g_ui.moved;
	const bool showAll = c.Flag("camera.follow.picker.all", false);

	std::vector<unsigned char> boneCommon(pk.bones.size(), 0);
	for (size_t i = 0; i < pk.bones.size(); ++i)
		if (pk.bones[i].visible) boneCommon[i] = FollowBoneIsCommon(pk.bones[i].name) ? 1 : 0;

	const auto bodyShown = [&](size_t idx) {
		const FollowModel::Picker::Bone& b = pk.bones[idx];
		return b.visible && (showAll || boneCommon[idx] != 0 || (!pk.selectedGun && b.name == pk.selected));
	};

	// Name tags over the other players, first so the hover test can use their boxes. Players far off
	// stand close together on screen: a tag that would cover one already placed goes up above it, so
	// every name stays readable and clickable, and every tag stays clamped inside `view`.
	const float tagH = S(24.0f);
	const float padEdge = S(6.0f);
	const float bottomKeep = S(52.0f);
	std::vector<TagBox> tags;
	for (size_t pi = 0; pi < pk.players.size(); ++pi) {
		const FollowModel::Picker::PickPlayer& pl = pk.players[pi];
		if (pl.entity == pk.entity || pl.x < 0.0f) continue;
		const char* teamTag = TeamTag(pl.team);
		const float badgeW = teamTag ? TextSize(FontRole::Tiny, teamTag).x + S(12.0f) : 0.0f;
		const float tw = std::min(S(210.0f), badgeW + TextSize(FontRole::BodyBold, pl.name.c_str()).x + S(24.0f));
		const float tx = std::clamp(pl.x * w, padEdge + tw * 0.5f, std::max(padEdge + tw * 0.5f, w - padEdge - tw * 0.5f));
		float ty = std::clamp(pl.y * h, padEdge + tagH, std::max(padEdge + tagH, h - bottomKeep));
		for (size_t lift = 0; lift < pk.players.size(); ++lift) {
			bool hit = false;
			for (const TagBox& b : tags)
				if (tx - tw * 0.5f < b.x1 + 2.0f && tx + tw * 0.5f > b.x0 - 2.0f && ty - tagH < b.y1 + 2.0f && ty > b.y0 - 2.0f) hit = true;
			if (!hit) break;
			const float nextTy = ty - (tagH + S(3.0f));
			if (nextTy - tagH < padEdge) break;
			ty = nextTy;
		}
		tags.push_back({ (int)pi, tx - tw * 0.5f, ty - tagH, tx + tw * 0.5f, ty });
	}

	// Hover: a name tag under the pointer, else the nearest drawn dot within reach.
	Hit hover;
	if (hovered && !dragging) {
		for (const TagBox& b : tags)
			if (hover.kind == HitKind::None && lx >= b.x0 && lx <= b.x1 && ly >= b.y0 && ly <= b.y1) hover = { HitKind::Player, b.i };
		float best = S(18.0f) * S(18.0f);
		if (hover.kind != HitKind::Player) {
			for (size_t i = 0; i < pk.bones.size(); ++i) {
				if (!bodyShown(i)) continue;
				const float dx = pk.bones[i].x * w - lx, dy = pk.bones[i].y * h - ly, d2 = dx * dx + dy * dy;
				if (d2 < best) { best = d2; hover = { HitKind::Body, (int)i }; }
			}
			for (size_t i = 0; i < pk.gun.size(); ++i) {
				if (!pk.gun[i].visible) continue;
				const float dx = pk.gun[i].x * w - lx, dy = pk.gun[i].y * h - ly, d2 = dx * dx + dy * dy;
				if (d2 < best) { best = d2; hover = { HitKind::Gun, (int)i }; }
			}
		}
	}
	g_ui.hover = hover;

	// Skeleton lines (with dark contrast casing for bright CS2 sky/sandstone maps), then the gun's,
	// then dots; the selection and the hover last so they draw on top.
	const float lineW = S(2.0f);
	const float caseW = lineW + S(2.0f);
	const ImU32 caseCol = Fade(Tone::HudOutline, 0.70f);
	for (const FollowModel::Picker::Bone& b : pk.bones) {
		if (!b.visible || b.parent < 0 || b.parent >= (int)pk.bones.size()) continue;
		const FollowModel::Picker::Bone& par = pk.bones[(size_t)b.parent];
		if (!par.visible || par.parent < 0) continue; // no line to the root (it sits on the floor)
		if (b.name.size() >= 3 && (b.name[0] == 'w' || b.name[0] == 'W') && (b.name[1] == 'p' || b.name[1] == 'P')
			&& (b.name[2] == 'n' || b.name[2] == 'N'))
			continue; // nor along the weapon helpers
		const ImVec2 p0 = P(par.x, par.y), p1 = P(b.x, b.y);
		dl->AddLine(p0, p1, caseCol, caseW);
		dl->AddLine(p0, p1, Wash(0x99), lineW);
	}
	for (const FollowModel::Picker::GunPoint& g : pk.gun) {
		if (!g.visible || g.parent < 0 || g.parent >= (int)pk.gun.size()) continue;
		const FollowModel::Picker::GunPoint& par = pk.gun[(size_t)g.parent];
		if (par.visible) {
			const ImVec2 p0 = P(par.x, par.y), p1 = P(g.x, g.y);
			dl->AddLine(p0, p1, caseCol, caseW);
			dl->AddLine(p0, p1, Fade(kGun, 0.65f), lineW);
		}
	}
	std::vector<Hit> top;
	for (size_t i = 0; i < pk.bones.size(); ++i) {
		const FollowModel::Picker::Bone& b = pk.bones[i];
		if (!bodyShown(i)) continue;
		const bool sel = !pk.selectedGun && b.name == pk.selected;
		if (sel || (hover.kind == HitKind::Body && hover.i == (int)i)) { top.push_back({ HitKind::Body, (int)i }); continue; }
		const bool common = boneCommon[i] != 0;
		const float r = S(common ? 5.5f : 3.5f);
		dl->AddCircleFilled(P(b.x, b.y), r, common ? Fade(Ink::Strong, 0.94f) : Fade(Ink::Soft, 0.78f));
		dl->AddCircle(P(b.x, b.y), r, kHalo, 0, S(2.0f));
	}
	for (size_t i = 0; i < pk.gun.size(); ++i) {
		const FollowModel::Picker::GunPoint& g = pk.gun[i];
		if (!g.visible) continue;
		const bool sel = pk.selectedGun && g.id == pk.selected;
		if (sel || (hover.kind == HitKind::Gun && hover.i == (int)i)) { top.push_back({ HitKind::Gun, (int)i }); continue; }
		Diamond(dl, P(g.x, g.y), S(6.5f), kGun, true);
		Diamond(dl, P(g.x, g.y), S(6.5f), kHalo, false, S(2.0f));
	}
	Hit tagFor;
	for (const Hit& it : top) {
		const bool gun = it.kind == HitKind::Gun;
		const float x = gun ? pk.gun[(size_t)it.i].x : pk.bones[(size_t)it.i].x;
		const float y = gun ? pk.gun[(size_t)it.i].y : pk.bones[(size_t)it.i].y;
		const std::string& id = gun ? pk.gun[(size_t)it.i].id : pk.bones[(size_t)it.i].name;
		const bool sel = id == pk.selected && gun == pk.selectedGun;
		const ImU32 color = gun ? kGun : Acc().base;
		const float r = S(sel ? 8.5f : 7.5f);
		if (gun) {
			Diamond(dl, P(x, y), r * 1.2f, sel ? color : Ink::Strong, true);
			Diamond(dl, P(x, y), r * 1.2f, sel ? Ink::OnFill : color, false, S(2.0f));
		} else {
			dl->AddCircleFilled(P(x, y), r, sel ? color : Ink::Strong);
			dl->AddCircle(P(x, y), r, sel ? Ink::OnFill : color, 0, S(2.0f));
		}
		if (!sel || tagFor.kind == HitKind::None) tagFor = it;
	}

	// Name tags (team colour + explicit CT/T text cue so identity never relies on colour alone).
	for (const TagBox& b : tags) {
		const FollowModel::Picker::PickPlayer& pl = pk.players[(size_t)b.i];
		const bool hot = hover.kind == HitKind::Player && hover.i == b.i;
		const ImU32 team = FollowTeamColor(pl.team);
		const ImVec2 a(view.min.x + b.x0, view.min.y + b.y0), z(view.min.x + b.x1, view.min.y + b.y1);
		dl->AddRectFilled(a, z, hot ? team : kChip, S(4.0f));
		dl->AddRect(a, z, hot ? Ink::OnFill : Fade(team, 0.72f), S(4.0f), 0, 1.0f);
		float tx = a.x + S(7.0f);
		if (const char* teamTag = TeamTag(pl.team)) {
			const float bw = TextSize(FontRole::Tiny, teamTag).x + S(6.0f);
			const Rect tr(tx, a.y + S(4.0f), tx + bw, z.y - S(4.0f));
			dl->AddRectFilled(tr.min, tr.max, hot ? Fade(Ink::OnFill, 0.22f) : Fade(team, 0.22f), S(2.5f));
			TextIn(dl, FontRole::Tiny, tr, hot ? Ink::OnFill : team, teamTag, 0.5f);
			tx = tr.max.x + S(5.0f);
		}
		char buf[160];
		TextIn(dl, FontRole::BodyBold, Rect(tx, a.y, z.x - S(6.0f), z.y), hot ? Ink::OnFill : Ink::Strong,
			Ellipsize(FontRole::BodyBold, pl.name.c_str(), std::max(S(16.0f), z.x - S(6.0f) - tx), buf, sizeof(buf)), 0.0f);
	}

	// The tag names what the pointer is on, or else the selection, beside its dot (clamped to view).
	const Hit tagIt = (hover.kind == HitKind::Body || hover.kind == HitKind::Gun) ? hover : tagFor;
	if (tagIt.kind == HitKind::Body || tagIt.kind == HitKind::Gun) {
		const bool gun = tagIt.kind == HitKind::Gun;
		const float x = gun ? pk.gun[(size_t)tagIt.i].x : pk.bones[(size_t)tagIt.i].x;
		const float y = gun ? pk.gun[(size_t)tagIt.i].y : pk.bones[(size_t)tagIt.i].y;
		const std::string text = gun ? FollowGunPointLabel(pk.gun[(size_t)tagIt.i]) : FollowBoneLabel(pk.bones[(size_t)tagIt.i].name);
		const ImVec2 sz = TextSize(FontRole::BodyBold, text.c_str());
		const float tw = sz.x + S(16.0f), th = sz.y + S(8.0f);
		float tx = x * w + S(14.0f);
		if (tx + tw > w - padEdge) tx = x * w - S(14.0f) - tw;
		tx = std::clamp(tx, padEdge, std::max(padEdge, w - tw - padEdge));
		const float ty = std::clamp(y * h - S(34.0f), padEdge, std::max(padEdge, h - th - bottomKeep));
		const Rect chip(view.min.x + tx, view.min.y + ty, view.min.x + tx + tw, view.min.y + ty + th);
		dl->AddRectFilled(chip.min, chip.max, kChip, S(4.0f));
		dl->AddRect(chip.min, chip.max, Fade(gun ? kGun : Acc().base, 0.72f), S(4.0f), 0, 1.0f);
		TextIn(dl, FontRole::BodyBold, chip, gun ? kGun : Ink::Strong, text.c_str(), 0.5f);
	}

	// The hint along the bottom edge (wraps cleanly inside narrow Studio viewports).
	{
		const char* hint = pk.preview
			? T("The shot the follow camera will hold. Drag to swing it around the point. Esc or right-click cancels.")
			: T("Click a dot to mount the camera there  \xC2\xB7  click a name to switch player  \xC2\xB7  drag to circle  \xC2\xB7  scroll to zoom  \xC2\xB7  Esc or right-click cancels");
		const char* starts[4];
		const char* ends[4];
		const float maxW = std::max(S(160.0f), w - S(48.0f));
		const int lines = std::max(1, WrapLines(FontRole::Body, hint, maxW, starts, ends, 4));
		const float lh = TextSize(FontRole::Body, "Ag").y * 1.25f;
		float textW = 0.0f;
		for (int i = 0; i < lines; ++i) textW = std::max(textW, TextSize(FontRole::Body, starts[i], ends[i]).x);
		const float pw = std::min(w - S(16.0f), textW + S(28.0f)), ph = lh * (float)lines + S(12.0f);
		const Rect chip(view.Center().x - pw * 0.5f, view.max.y - ph - S(12.0f), view.Center().x + pw * 0.5f, view.max.y - S(12.0f));
		dl->AddRectFilled(chip.min, chip.max, kChip, S(4.0f));
		dl->AddRect(chip.min, chip.max, Tone::HudOutline, S(4.0f), 0, 1.0f);
		for (int i = 0; i < lines; ++i) {
			const float lw = TextSize(FontRole::Body, starts[i], ends[i]).x;
			Text(dl, FontRole::Body, ImVec2(chip.Center().x - lw * 0.5f, chip.min.y + S(6.0f) + lh * (float)i),
				Ink::Body, starts[i], ends[i]);
		}
	}

	// Lost-release guard: releasing the pointer outside the window must never leave drag stuck.
	if (g_ui.pressed && !active && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
		g_ui.pressed = false;
		g_ui.moved = false;
	}

	// A right click on the view cancels the pick: the follow camera goes back to what it was.
	if (hovered && !g_ui.pressed && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
		c.act.Run("mirv_filmmaker follow picker cancel");
		ImGui::End();
		return;
	}

	// The wheel moves the camera in or out.
	if (hovered && io.MouseWheel != 0.0f) {
		const float d = std::clamp(pk.distance * std::pow(0.88f, io.MouseWheel), pk.minDistance, pk.maxDistance);
		c.act.Run("mirv_filmmaker follow picker distance %.0f", d);
	}

	// A pick acts at release: on a dot or a tag, unless the press turned into a drag. A second pick
	// inside 0.35 s is dropped (a double report of one click).
	const auto act = [&](const Hit& hit) {
		const double now = ImGui::GetTime();
		if (hit.kind == HitKind::None || now - g_ui.actedAt < 0.35) return;
		g_ui.actedAt = now;
		// A dot is the choice: select it and use it, which mounts the camera there and closes the picker
		// (the owner's report, 2026-12-07: the dots and the hint stayed up after a click on Head).
		if (hit.kind == HitKind::Body && hit.i < (int)pk.bones.size()) {
			c.act.Run("mirv_filmmaker follow picker select %s", pk.bones[(size_t)hit.i].name.c_str());
			c.act.Run("mirv_filmmaker follow picker use");
		} else if (hit.kind == HitKind::Gun && hit.i < (int)pk.gun.size()) {
			c.act.Run("mirv_filmmaker follow picker selectgun %s", pk.gun[(size_t)hit.i].id.c_str());
			c.act.Run("mirv_filmmaker follow picker use");
		} else if (hit.kind == HitKind::Player && hit.i < (int)pk.players.size())
			c.act.Run("mirv_filmmaker follow picker player %d", pk.players[(size_t)hit.i].entity);
	};
	if (activated) {
		g_ui.pressed = true;
		g_ui.moved = false;
		g_ui.start = io.MousePos;
		g_ui.atPress = hover;
	}
	if (active && g_ui.pressed) {
		const float dx = io.MousePos.x - g_ui.start.x, dy = io.MousePos.y - g_ui.start.y;
		const float slop = S(4.0f);
		if (!g_ui.moved && dx * dx + dy * dy > slop * slop) g_ui.moved = true;
		if (g_ui.moved && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f))
			c.act.Run("mirv_filmmaker follow picker orbit %.1f %.1f", io.MouseDelta.x, io.MouseDelta.y);
	}
	if (deactivated && g_ui.pressed) {
		if (!g_ui.moved) act(g_ui.atPress);
		else g_ui.actedAt = ImGui::GetTime(); // the click that ends a drag picks nothing
		g_ui.pressed = false;
		g_ui.moved = false;
	}
	ImGui::End();
}

} // namespace Ui
} // namespace Filmmaker
