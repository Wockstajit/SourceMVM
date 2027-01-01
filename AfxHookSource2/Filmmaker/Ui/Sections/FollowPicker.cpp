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
const ImU32 kHalo = Fade(Ink::OnFill, 0.8f);
const ImU32 kChip = Fade(Ink::OnFill, 0.94f);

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
	// every name stays readable and clickable.
	const float tagH = S(24.0f);
	std::vector<TagBox> tags;
	for (size_t pi = 0; pi < pk.players.size(); ++pi) {
		const FollowModel::Picker::PickPlayer& pl = pk.players[pi];
		if (pl.entity == pk.entity || pl.x < 0.0f) continue;
		const float tw = std::min(S(180.0f), TextSize(FontRole::BodyBold, pl.name.c_str()).x + S(22.0f));
		const float tx = pl.x * w;
		float ty = pl.y * h;
		for (size_t lift = 0; lift < pk.players.size(); ++lift) {
			bool hit = false;
			for (const TagBox& b : tags)
				if (tx - tw * 0.5f < b.x1 + 2.0f && tx + tw * 0.5f > b.x0 - 2.0f && ty - tagH < b.y1 + 2.0f && ty > b.y0 - 2.0f) hit = true;
			if (!hit) break;
			ty -= tagH + S(3.0f);
		}
		tags.push_back({ (int)pi, tx - tw * 0.5f, ty - tagH, tx + tw * 0.5f, ty });
	}

	// Hover: a name tag under the pointer, else the nearest drawn dot within reach.
	Hit hover;
	if (hovered && !dragging) {
		for (const TagBox& b : tags)
			if (hover.kind == HitKind::None && lx >= b.x0 && lx <= b.x1 && ly >= b.y0 && ly <= b.y1) hover = { HitKind::Player, b.i };
		float best = S(16.0f) * S(16.0f);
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

	// Skeleton lines, then the gun's, then dots; the selection and the hover last so they draw on top.
	const float lineW = S(2.0f);
	for (const FollowModel::Picker::Bone& b : pk.bones) {
		if (!b.visible || b.parent < 0 || b.parent >= (int)pk.bones.size()) continue;
		const FollowModel::Picker::Bone& par = pk.bones[(size_t)b.parent];
		if (!par.visible || par.parent < 0) continue; // no line to the root (it sits on the floor)
		if (b.name.size() >= 3 && (b.name[0] == 'w' || b.name[0] == 'W') && (b.name[1] == 'p' || b.name[1] == 'P')
			&& (b.name[2] == 'n' || b.name[2] == 'N'))
			continue; // nor along the weapon helpers
		dl->AddLine(P(par.x, par.y), P(b.x, b.y), Rgb(0xffffff, 0x66), lineW);
	}
	for (const FollowModel::Picker::GunPoint& g : pk.gun) {
		if (!g.visible || g.parent < 0 || g.parent >= (int)pk.gun.size()) continue;
		const FollowModel::Picker::GunPoint& par = pk.gun[(size_t)g.parent];
		if (par.visible) dl->AddLine(P(par.x, par.y), P(g.x, g.y), Fade(kGun, 0.4f), lineW);
	}
	std::vector<Hit> top;
	for (size_t i = 0; i < pk.bones.size(); ++i) {
		const FollowModel::Picker::Bone& b = pk.bones[i];
		if (!bodyShown(i)) continue;
		const bool sel = !pk.selectedGun && b.name == pk.selected;
		if (sel || (hover.kind == HitKind::Body && hover.i == (int)i)) { top.push_back({ HitKind::Body, (int)i }); continue; }
		const bool common = boneCommon[i] != 0;
		const float r = S(common ? 5.5f : 3.5f);
		dl->AddCircleFilled(P(b.x, b.y), r, common ? Rgb(0xeef2f6, 0xf0) : Rgb(0xc8d3df, 0xbf));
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
			Diamond(dl, P(x, y), r * 1.2f, sel ? color : Rgb(0xffffff), true);
			Diamond(dl, P(x, y), r * 1.2f, sel ? Rgb(0x0c0e12) : color, false, S(2.0f));
		} else {
			dl->AddCircleFilled(P(x, y), r, sel ? color : Rgb(0xffffff));
			dl->AddCircle(P(x, y), r, sel ? Rgb(0x0c0e12) : color, 0, S(2.0f));
		}
		if (!sel || tagFor.kind == HitKind::None) tagFor = it;
	}

	// Name tags.
	for (const TagBox& b : tags) {
		const FollowModel::Picker::PickPlayer& pl = pk.players[(size_t)b.i];
		const bool hot = hover.kind == HitKind::Player && hover.i == b.i;
		const ImU32 team = FollowTeamColor(pl.team);
		const ImVec2 a(view.min.x + b.x0, view.min.y + b.y0), z(view.min.x + b.x1, view.min.y + b.y1);
		dl->AddRectFilled(a, z, hot ? team : Rgb(0x0c0e12, 0xd9), S(3.0f));
		dl->AddRect(a, z, hot ? team : Fade(team, 0.6f), S(3.0f), 0, 1.0f);
		char buf[160];
		TextIn(dl, FontRole::BodyBold, Rect(a, z), hot ? Rgb(0x0c0e12) : Ink::Strong,
			Ellipsize(FontRole::BodyBold, pl.name.c_str(), (z.x - a.x) - S(12.0f), buf, sizeof(buf)), 0.5f);
	}

	// The tag names what the pointer is on, or else the selection, beside its dot.
	const Hit tagIt = (hover.kind == HitKind::Body || hover.kind == HitKind::Gun) ? hover : tagFor;
	if (tagIt.kind == HitKind::Body || tagIt.kind == HitKind::Gun) {
		const bool gun = tagIt.kind == HitKind::Gun;
		const float x = gun ? pk.gun[(size_t)tagIt.i].x : pk.bones[(size_t)tagIt.i].x;
		const float y = gun ? pk.gun[(size_t)tagIt.i].y : pk.bones[(size_t)tagIt.i].y;
		const std::string text = gun ? FollowGunPointLabel(pk.gun[(size_t)tagIt.i]) : FollowBoneLabel(pk.bones[(size_t)tagIt.i].name);
		const ImVec2 sz = TextSize(FontRole::BodyBold, text.c_str());
		const float tw = sz.x + S(16.0f), th = sz.y + S(8.0f);
		const float tx = std::min(x * w + S(14.0f), w - tw - S(4.0f)), ty = std::max(0.0f, y * h - S(34.0f));
		const Rect chip(view.min.x + tx, view.min.y + ty, view.min.x + tx + tw, view.min.y + ty + th);
		dl->AddRectFilled(chip.min, chip.max, kChip, S(3.0f));
		dl->AddRect(chip.min, chip.max, Fade(gun ? kGun : Acc().base, 0.6f), S(3.0f), 0, 1.0f);
		TextIn(dl, FontRole::BodyBold, chip, gun ? kGun : Ink::Strong, text.c_str(), 0.5f);
	}

	// The hint along the bottom edge.
	{
		const char* hint = pk.preview
			? T("The shot the follow camera will hold. Drag to swing it around the point. Esc or right-click cancels.")
			: T("Click a dot to mount the camera there  \xC2\xB7  click a name to switch player  \xC2\xB7  drag to circle  \xC2\xB7  scroll to zoom  \xC2\xB7  Esc or right-click cancels");
		const ImVec2 sz = TextSize(FontRole::Body, hint);
		const float pw = sz.x + S(28.0f), ph = sz.y + S(14.0f);
		const Rect chip(view.Center().x - pw * 0.5f, view.max.y - ph - S(14.0f), view.Center().x + pw * 0.5f, view.max.y - S(14.0f));
		dl->AddRectFilled(chip.min, chip.max, Rgb(0x0c0e12, 0xe0), S(4.0f));
		TextIn(dl, FontRole::Body, chip, Ink::Soft, hint, 0.5f);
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
