// Camera › Follow: the follow camera. One camera that either locks onto a target from a placed spot
// (Lock-on) or rides a bone, attachment or weapon point of it (Attached), with its framing, tracking
// and what it does when the target dies. The commands are the ones FollowCommand.cpp answers to;
// Docs/features/camera-editor-feature.md owns what each does. The Bone Picker (FollowPicker.cpp) is
// part of this section: its controls are the "Bone picker" group, its dots are drawn over the game
// picture by Overlay().

#include "../UiFonts.h"
#include "../UiSection.h"
#include "../UiShell.h"
#include "FollowPicker.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

using FM = FollowModel;

constexpr const char* kDash = "\xE2\x80\x94";
constexpr const char* kDot = " \xC2\xB7 ";
constexpr const char* kDeg = "\xC2\xB0";

// ---------------------------------------------------------------------------------------------- words

const char* TypeWord(const FM& f) {
	if (f.mode == FM::Mode::Attach) {
		switch (f.type) {
		case FM::Type::Grenade: return T("Grenade");
		case FM::Type::Weapon: return T("Weapon attach");
		default: return T("Player bone");
		}
	}
	switch (f.type) {
	case FM::Type::Grenade: return T("Grenade");
	case FM::Type::Weapon: return T("Weapon / C4");
	default: return T("Player");
	}
}

// The type as the status line shows it (always the plain type, not the mount's word).
const char* TypeShown(const FM& f) {
	switch (f.type) {
	case FM::Type::Grenade: return T("Grenade");
	case FM::Type::Weapon: return T("Weapon / C4");
	default: return T("Player");
	}
}

// Recorded grenades carry a non-zero targetHandle even when not spawned on the current tick
// (targetIndex == -1, targetValid == false). Recognize them so the UI shows the selected throw
// instead of falsely claiming "No target".
bool HaveTarget(const FM& f) {
	return f.targetIndex >= 0
		|| (f.type == FM::Type::Weapon && f.weaponPlayerIndex >= 0)
		|| (f.type == FM::Type::Grenade && f.targetHandle != 0);
}

// A recorded grenade that is not spawned on the current tick: FollowCamera::Preview() requires
// seeking to the throw tick first via `follow previewtick` ("Go To Throw").
bool IsRecordedGrenade(const FM& f) {
	return f.type == FM::Type::Grenade && f.targetHandle != 0 && f.targetIndex < 0 && !f.targetValid;
}

// Matches FollowCamera::Preview()'s exact readiness rules.
bool CanGoLive(const FM& f) {
	if (f.mode == FM::Mode::LockOn && !f.hasCamera) return false;
	return f.targetIndex >= 0 || (f.type == FM::Type::Weapon && f.weaponPlayerIndex >= 0);
}

bool IsSelected(const FM& f, const FM::Candidate& c) {
	if (f.type == FM::Type::Grenade && c.handle != 0 && c.handle == f.targetHandle) return true;
	return f.targetValid && ((c.index == f.targetIndex && f.targetIndex >= 0) || (c.handle != 0 && c.handle == f.targetHandle));
}

std::string TargetShown(const FM& f) {
	if (!f.targetName.empty()) return f.targetName;
	for (const FM::Candidate& c : f.candidates) {
		const bool match = (f.targetHandle != 0 && c.handle == f.targetHandle)
			|| (f.targetIndex >= 0 && c.index == f.targetIndex);
		if (!match) continue;
		if (f.type == FM::Type::Grenade && !c.grenadeType.empty()) return c.grenadeType;
		if (!c.name.empty()) return c.name;
	}
	if (f.type == FM::Type::Weapon && f.weaponPlayerIndex >= 0) {
		for (const FM::Player& p : f.players)
			if (p.index == f.weaponPlayerIndex && !p.name.empty()) return p.name;
	}
	return std::string(TF("Target #{0}", f.targetIndex));
}

// The candidate states FollowTargetProviders.cpp reports as plain words. A composed status (a
// weapon's "current · <slot>") is not one of them and is shown as it arrives.
std::string StatusText(const std::string& s) {
	if (s == "active projectile") return T("active projectile");
	if (s == "recorded nearby") return T("recorded nearby");
	if (s == "alive") return T("alive");
	if (s == "dead") return T("dead");
	if (s == "C4 on the ground") return T("C4 on the ground");
	if (s == "dropped on floor") return T("dropped on floor");
	return s;
}

bool Teamed(const std::string& team) { return !team.empty() && team != "-"; }

ImU32 TeamColorForStr(const std::string& team) {
	return team == "CT" ? FollowTeamColor(3) : team == "T" ? FollowTeamColor(2) : Tone::TeamNone;
}

const char* TeamTagForInt(int team) { return team == 3 ? "CT" : team == 2 ? "T" : nullptr; }

// Strips engine "weapon_" prefix and humanizes dynamic event item tokens cleanly.
std::string CleanItemName(const std::string& raw) {
	if (raw.empty()) return raw;
	if (raw == "c4" || raw == "C4") return "C4";
	const char* s = raw.c_str();
	if (std::strncmp(s, "weapon_", 7) == 0 && s[7]) s += 7;
	return std::string(HumanizeToken(s));
}

// True when another candidate in the list shares the same friendly name (e.g., multiple knives),
// so engine class disambiguation is genuinely needed.
bool HasDuplicateName(const FM& f, const FM::Candidate& target) {
	int hits = 0;
	for (const FM::Candidate& c : f.candidates)
		if (c.name == target.name && ++hits > 1) return true;
	return false;
}

// A candidate as a name and meta line for dropdowns (no duplicate distance when the list renders
// distance in its own right-aligned tabular column).
void CandidateParts(const FM& f, const FM::Candidate& c, std::string& name, std::string& meta, bool includeDistance) {
	if (f.type == FM::Type::Grenade) {
		name = c.grenadeType.empty() ? c.name : c.grenadeType;
		const std::string delta = c.tickDelta >= 0 ? Fmt("+%dt", c.tickDelta) : Fmt("%dt", c.tickDelta);
		meta = c.ownerName.empty() ? std::string(T("unknown thrower")) : c.ownerName;
		if (includeDistance && Teamed(c.team)) meta += kDot + c.team;
		if (includeDistance) meta += kDot + std::string(TF("tick {0}", c.throwTick)) + " (" + delta + ")";
		meta += kDot + (c.status.empty() ? std::string(T("nearby")) : StatusText(c.status));
		if (!includeDistance && c.alive && c.distance > 0.0f) meta += kDot + std::string(Fmt("%.0fu", c.distance));
		return;
	}
	name = c.name;
	if (c.isWeapon || c.isBomb) {
		if (c.current && c.status.empty()) meta = T("Current");
		else meta = c.status.empty() ? std::string(c.dropped ? T("dropped") : T("held")) : StatusText(c.status);
		if (!c.className.empty() && (includeDistance || HasDuplicateName(f, c))) meta += kDot + c.className;
		return;
	}
	meta.clear();
	if (includeDistance && Teamed(c.team)) meta = c.team;
	if (f.type == FM::Type::Player) {
		const char* life = c.alive ? T("alive") : T("Dead");
		if (!includeDistance || !c.alive) meta += (meta.empty() ? "" : kDot) + std::string(life);
	}
	if (includeDistance) meta += (meta.empty() ? "" : kDot) + std::string(Fmt("%.0fu", c.distance));
}

std::string CandidateText(const FM& f, const FM::Candidate& c) {
	std::string name, meta;
	CandidateParts(f, c, name, meta, true);
	return meta.empty() ? name : (name + kDot + meta);
}

std::string EventText(const FM::Event& e) {
	std::string label = e.type;
	if (label == "weapon_drop") label = T("death drop");
	else if (label == "bomb_dropped") label = T("C4 drop");
	else if (label == "bomb_pickup") label = T("C4 pickup");
	else if (label == "bomb_planted") label = T("C4 plant");
	else if (label == "item_pickup") label = T("pickup");
	else label = HumanizeToken(e.type.c_str());
	std::string out = std::string(TF("tick {0}", e.tick)) + "  " + label;
	if (!e.item.empty()) out += "  " + CleanItemName(e.item);
	if (!e.ownerName.empty()) out += "  " + e.ownerName;
	return out;
}

std::string PlayerText(const FM::Player& p) {
	std::string s = p.name;
	if (Teamed(p.team)) s += kDot + p.team;
	if (!p.alive) s += kDot + std::string(T("dead"));
	return s;
}

// The Mount list: what the selected target offers, plus the saved mount when it is not among them (a
// bone picked on the body, or a point of the held gun, names its joint or point instead).
struct MountOption {
	std::string id, label;
};
std::vector<MountOption> MountOptions(const FM& f) {
	std::vector<MountOption> out;
	bool hasCurrent = false;
	for (const FM::AttachPoint& p : f.attachPoints) {
		MountOption o;
		o.id = p.id.empty() ? p.label : p.id;
		o.label = p.label.empty() ? o.id : p.label;
		if (!p.kind.empty() && p.kind != "attachment") o.label += kDot + p.kind;
		if (!p.valid && !p.kind.empty()) o.label += kDot + std::string(T("unavailable"));
		if (o.id == f.attachment) hasCurrent = true;
		out.push_back(o);
	}
	if (!f.attachment.empty() && !hasCurrent) {
		MountOption o;
		o.id = f.attachment;
		const std::string bone = FollowBoneMountName(f.attachment), gun = FollowGunMountName(f.attachment);
		if (!bone.empty()) o.label = TF("Bone: {0}", FollowBoneLabel(bone).c_str());
		else if (!gun.empty()) o.label = TF("Gun: {0}", FollowGunLabel(gun).c_str());
		else o.label = TF("{0} (saved; unavailable here)", f.attachment.c_str());
		out.insert(out.begin(), o);
	}
	return out;
}

bool MessageIsWarn(const std::string& msg) {
	return msg.rfind("Place", 0) == 0 || msg.rfind("Select ", 0) == 0 || msg.rfind("Switch ", 0) == 0
		|| msg.rfind("That ", 0) == 0 || msg.rfind("The selected", 0) == 0
		|| msg.rfind("Selected attach", 0) == 0 || msg.rfind("Selected grenade", 0) == 0
		|| msg.rfind("Tracking stopped", 0) == 0;
}

// ---------------------------------------------------------------------------------------------- widgets

// The label column of a row, the one the shared rows use.
float LabelCol(const char* label) { return RowLabelWidth(label); }

void RowLabelText(const Rect& row, const char* label, bool enabled) {
	if (label && *label)
		TextIn(ImGui::GetWindowDrawList(), FontRole::Body, row, enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), label, 0.0f);
}

Rect CenterH(const Rect& r, float h) {
	const float y = r.min.y + (r.H() - h) * 0.5f;
	return Rect(r.min.x, y, r.max.x, y + h);
}

// The trailing buttons of the dropdown rows (Go To, Pick) share one width, so the dropdowns above and
// below each other end at the same x.
float TrailButtonW() { return std::max(ButtonWidth(T("Go To")), ButtonWidth(T("Pick"))); }

// A dropdown row with a button after it ("Target [..........] [Go To]"). Returns the picked index or
// -1; sets pressed when the button was.
int DropdownButtonRow(const char* id, Column& col, const char* label, const char* const* options, int n, int current,
	bool enabled, const char* buttonLabel, bool buttonEnabled, bool& pressed, const char* placeholder = nullptr) {
	const Rect row = col.Row();
	const float lw = LabelCol(label);
	RowLabelText(row, label, enabled);
	const float bw = std::max(TrailButtonW(), ButtonWidth(buttonLabel));
	ImGui::PushID(id);
	const Rect dd(row.min.x + lw, row.min.y, row.max.x - bw - S(6.0f), row.max.y);
	const int pick = Dropdown("dd", dd, options, n, current, enabled, placeholder);
	const float bh = std::min(row.H(), S(Surf().controlH));
	pressed = Button("btn", CenterH(Rect(row.max.x - bw, row.min.y, row.max.x, row.max.y), bh), buttonLabel, ButtonKind::Plain, buttonEnabled);
	ImGui::PopID();
	return pick;
}

// Compact inline team pill ("CT" / "T") so team identity never relies on colour alone.
float DrawTeamPill(ImDrawList* dl, float x, float cy, const char* tag, ImU32 color, bool dimmed) {
	if (!tag || !*tag) return x;
	const float w = TextSize(FontRole::Tiny, tag).x + S(8.0f);
	const float h = S(14.0f);
	const Rect pr(x, cy - h * 0.5f, x + w, cy + h * 0.5f);
	const ImU32 ink = dimmed ? Fade(color, 0.55f) : color;
	dl->AddRectFilled(pr.min, pr.max, Fade(color, dimmed ? 0.10f : 0.18f), S(3.0f));
	dl->AddRect(pr.min, pr.max, Fade(color, dimmed ? 0.25f : 0.45f), S(3.0f), 0, 1.0f);
	TextIn(dl, FontRole::Tiny, pr, ink, tag, 0.5f);
	return pr.max.x + S(6.0f);
}

// Scannable non-color-alone candidate row: shape-coded status marker (filled alive/active/equipped vs
// hollow dead/recorded/dropped), preserved CT/T team colour + text badge even on far targets, single
// right-aligned tabular metric (distance for players/weapons, tick delta for grenades), and click /
// double-click ("Go To") hit handling. Returns 1 on single-click, 2 on double-click, 0 otherwise.
int CandidateRow(const char* id, const Rect& r, const FM& f, const FM::Candidate& cand, bool selected, bool pendingFar) {
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImGuiID iid = ImGui::GetID(id);
	const Accent& a = Acc();
	const Surface& s = Surf();
	ImGui::ItemAdd(ImRect(r.min, r.max), iid);
	bool hovered = false, held = false;
	const bool clicked = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hovered, &held);
	const bool dblClicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
	const float hot = Tween(iid + 1, hovered ? 1.0f : 0.0f, Motion::Hover);
	if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

	if (selected) {
		dl->AddRectFilled(r.min, r.max, a.tint);
		const float barW = S(3.0f);
		dl->AddRectFilled(ImVec2(r.min.x, r.min.y + S(6.0f)), ImVec2(r.min.x + barW, r.max.y - S(6.0f)), a.base, barW * 0.5f);
	} else if (pendingFar) {
		dl->AddRectFilled(r.min, r.max, Ink::WarnTint);
		const float barW = S(3.0f);
		dl->AddRectFilled(ImVec2(r.min.x, r.min.y + S(6.0f)), ImVec2(r.min.x + barW, r.max.y - S(6.0f)), Ink::Warn, barW * 0.5f);
	} else if (held) {
		dl->AddRectFilled(r.min, r.max, Wash(0x10));
	} else if (hot > 0.0f) {
		dl->AddRectFilled(r.min, r.max, Wash((uint32_t)(0x0a * hot)));
	}
	ImGuiContext* g = ImGui::GetCurrentContext();
	const bool kbFocus = g && g->NavCursorVisible && g->NavId == iid;
	if (kbFocus) FocusRing(dl, r.Inset(S(2.0f)), S(s.controlRadius));

	const bool dimmed = (f.type == FM::Type::Player && !cand.alive) || (f.type == FM::Type::Grenade && !cand.alive);
	const float cy = r.Center().y;
	float x = r.min.x + S(14.0f);

	// Left status marker: shape encodes state (filled = live/active/held; hollow = dead/recorded/dropped),
	// colour encodes team or weapon role — NEVER overwritten by distance warning.
	const ImVec2 mc(x + S(4.0f), cy);
	if (f.type == FM::Type::Player) {
		const ImU32 tc = TeamColorForStr(cand.team);
		if (cand.alive) dl->AddCircleFilled(mc, S(4.0f), tc);
		else dl->AddCircle(mc, S(4.0f), Fade(tc, 0.52f), 0, S(1.6f));
	} else if (f.type == FM::Type::Grenade) {
		if (cand.alive) dl->AddCircleFilled(mc, S(4.0f), Ink::Ok);
		else dl->AddCircle(mc, S(4.0f), Fade(Ink::Muted, 0.65f), 0, S(1.6f));
	} else {
		const ImVec2 a0(x, cy - S(4.0f)), b0(x + S(8.0f), cy + S(4.0f));
		if (cand.current) dl->AddRectFilled(a0, b0, Tone::Gun, S(2.0f));
		else if (cand.held) dl->AddRectFilled(a0, b0, Ink::Soft, S(2.0f));
		else dl->AddRect(a0, b0, cand.isBomb ? Ink::Warn : Fade(Ink::Muted, 0.75f), S(2.0f), 0, S(1.6f));
	}
	x += S(18.0f);

	std::string name, meta;
	CandidateParts(f, cand, name, meta, false);

	// Single right-aligned tabular readout (zero duplicate distances!).
	const bool farWarn = f.type != FM::Type::Grenade && cand.distanceLevel >= 2;
	std::string trailing;
	ImU32 trailInk = dimmed ? Ink::Faint : Ink::Muted;
	if (f.type == FM::Type::Grenade) {
		trailing = cand.tickDelta >= 0 ? Fmt("+%dt", cand.tickDelta) : Fmt("%dt", cand.tickDelta);
		trailInk = cand.alive ? Ink::Ok : Ink::Muted;
	} else {
		trailing = farWarn ? Fmt("! %.0fu", cand.distance) : Fmt("%.0fu", cand.distance);
		if (farWarn) trailInk = Ink::Warn;
	}

	const float right = r.max.x - S(12.0f);
	const float tw = TextSize(FontRole::NumSmall, trailing.c_str()).x;
	const float nameRight = right - tw - S(8.0f);
	const float nameLH = FontLineHeight(FontRole::BodyStrong);
	const float metaLH = FontLineHeight(FontRole::Small);
	const float blockH = nameLH + S(2.0f) + metaLH;
	const float top = std::floor(cy - blockH * 0.5f);

	const ImU32 nameInk = selected ? Ink::Strong : (dimmed ? Ink::Muted : Ink::Body);
	const ImU32 metaInk = dimmed ? Ink::Faint : Ink::Muted;
	char cut[256];
	TextIn(dl, FontRole::BodyStrong, Rect(x, top, nameRight, top + nameLH), nameInk,
		Ellipsize(FontRole::BodyStrong, name.c_str(), std::max(S(24.0f), nameRight - x), cut, sizeof(cut)), 0.0f);
	TabularTextIn(dl, FontRole::NumSmall, Rect(right - tw - S(2.0f), top, right, top + nameLH), trailInk, trailing.c_str(), 1.0f);

	float mx = x;
	const float metaY = top + nameLH + S(2.0f);
	if (Teamed(cand.team))
		mx = DrawTeamPill(dl, mx, metaY + metaLH * 0.5f, cand.team.c_str(), TeamColorForStr(cand.team), dimmed);
	if (!meta.empty()) {
		TextIn(dl, FontRole::Small, Rect(mx, metaY, right, metaY + metaLH), metaInk,
			Ellipsize(FontRole::Small, meta.c_str(), std::max(S(20.0f), right - mx), cut, sizeof(cut)), 0.0f);
	}

	// Subtle bottom divider between rows.
	dl->AddLine(ImVec2(x, r.max.y - 0.5f), ImVec2(right, r.max.y - 0.5f), s.lineFaint, 1.0f);

	if (hovered || kbFocus) {
		std::string tip = CandidateText(f, cand);
		if (farWarn) tip += std::string("\n") + T("Target is far away");
		if (f.type != FM::Type::Grenade || cand.alive)
			tip += std::string("\n") + T("Double-click") + kDot + T("Go To");
		Tooltip(tip.c_str());
	}
	return dblClicked ? 2 : (clicked ? 1 : 0);
}

class FollowSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Camera; }
	const char* Key() const override { return "camera.follow"; }
	const char* Label() const override { return TX("Follow"); }
	Icon RailIcon() const override { return Icon::Follow; }

	// ------------------------------------------------------------------------------------- list
	// Target candidates with inline 3-way Type switcher and context-aware quick filter strip.
	bool HasList(PanelCtx&) override { return true; }
	const char* ListTitle(PanelCtx& c) override {
		switch (c.m.follow.type) {
		case FM::Type::Grenade: return T("Grenade");
		case FM::Type::Weapon: return T("Weapon / C4");
		default: return T("Players");
		}
	}
	const char* ListNote(PanelCtx& c) override {
		const FM& f = c.m.follow;
		SyncTypeFilter(f);
		const int total = (int)f.candidates.size();
		if (m_listFilter == 0 || f.type == FM::Type::Weapon) return Fmt("%d", total);
		int shown = 0;
		for (const FM::Candidate& cand : f.candidates)
			if (MatchesFilter(f, cand)) ++shown;
		return Fmt("%d/%d", shown, total);
	}
	float ListActionsWidth(PanelCtx& c) override { return ButtonWidth(NearestLabel(c.m.follow)); }
	void ListActions(PanelCtx& c, const Rect& r) override {
		// Secondary Plain action: strictly <=1 solid Primary CTA per viewport (Live / Place / Go To Throw).
		const bool any = !c.m.follow.candidates.empty();
		if (Button("nearest", r, NearestLabel(c.m.follow), ButtonKind::Plain, any))
			c.act.Run("mirv_filmmaker follow nearest");
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const FM& f = c.m.follow;
		SyncTypeFilter(f);

		const float padX = S(Metric::PadX);
		const float innerL = area.min.x + padX, innerR = area.max.x - padX;
		float y = area.min.y - scroll + S(4.0f);

		// Inline 3-way Target Type switcher right at the top of the list (-2 clicks / -1 M on RR-1).
		{
			const char* types[] = { T("Player"), T("Grenade"), T("Weapon") };
			static const char* const kTypeCmd[] = { "player", "grenade", "weapon" };
			int cur = (int)f.type;
			const float segH = S(Metric::SegH);
			if (Segmented("ltype", Rect(innerL, y, innerR, y + segH), types, 3, cur)) {
				m_listFilter = 0;
				m_pendingFarIndex = -1;
				c.act.Run("mirv_filmmaker follow type %s", kTypeCmd[std::clamp(cur, 0, 2)]);
			}
			y += segH + S(6.0f);
		}

		// Context-aware quick filter strip (Players: All|alive|CT|T, Grenades: All|Live, Weapons: Auto|Held|Dropped).
		{
			const float fh = S(24.0f);
			const Rect fr(innerL, y, innerR, y + fh);
			if (f.type == FM::Type::Player) {
				const char* filters[] = { T("All"), T("alive"), "CT", "T" };
				int v = std::clamp(m_listFilter, 0, 3);
				if (Segmented("lfilt", fr, filters, 4, v)) m_listFilter = v;
			} else if (f.type == FM::Type::Grenade) {
				const char* filters[] = { T("All"), T("Live") };
				int v = std::clamp(m_listFilter, 0, 1);
				if (Segmented("lfilt", fr, filters, 2, v)) m_listFilter = v;
			} else {
				const char* sources[] = { T("Auto"), T("Held"), T("Dropped") };
				static const char* const kSrcCmd[] = { "auto", "held", "dropped" };
				int src = (int)f.weaponSource;
				if (Segmented("lsrc", fr, sources, 3, src))
					c.act.Run("mirv_filmmaker follow weaponsource %s", kSrcCmd[std::clamp(src, 0, 2)]);
			}
			y += fh + S(8.0f);
		}

		// Filtered candidate indices.
		std::vector<int> shown;
		shown.reserve(f.candidates.size());
		for (size_t i = 0; i < f.candidates.size(); ++i)
			if (MatchesFilter(f, f.candidates[i])) shown.push_back((int)i);

		const float rowH = S(Metric::ListRowH);
		const bool zeroFilter = (!f.candidates.empty() && shown.empty())
			|| (f.type == FM::Type::Weapon && f.candidates.empty() && f.weaponSource != FM::WeaponSource::Auto);

		if (zeroFilter) {
			Column emptyCol(Rect(area.min.x, y, area.max.x, y + S(200.0f)), 0.0f, Metric::PadX);
			if (EmptyState("zfilt", emptyCol, Icon::Search, T("No matches"), nullptr, T("Show all"), ButtonKind::Plain)) {
				if (f.type == FM::Type::Weapon) c.act.Run("mirv_filmmaker follow weaponsource auto");
				else m_listFilter = 0;
			}
			y += emptyCol.Used();
		} else if (shown.empty()) {
			Column emptyCol(Rect(area.min.x, y, area.max.x, y + S(220.0f)), 0.0f, Metric::PadX);
			const bool grenade = f.type == FM::Type::Grenade;
			const char* title = grenade ? T("No throws nearby") : T("No target");
			const char* detail = grenade ? T("Drops and pickups from the whole round, not just what is on screen.")
				: (f.mode == FM::Mode::Attach ? T("Select a target to ride.") : T("Place a camera, then select a target."));
			const char* cta = f.type != FM::Type::Player ? T("Players") : nullptr;
			if (EmptyState("tempty", emptyCol, Icon::Follow, title, detail, cta, ButtonKind::Plain))
				c.act.Run("mirv_filmmaker follow type player");
			y += emptyCol.Used();
		} else {
			const int n = (int)shown.size();
			const float listTop = y;
			const int first = std::max(0, (int)std::floor((area.min.y - listTop) / rowH));
			const int last = std::min(n, std::max(0, (int)std::ceil((area.max.y - listTop) / rowH)));
			for (int i = first; i < last; ++i) {
				const float ry = listTop + (float)i * rowH;
				const FM::Candidate& cand = f.candidates[(size_t)shown[(size_t)i]];
				const bool sel = IsSelected(f, cand);
				const bool pend = m_pendingFarIndex >= 0 && cand.index == m_pendingFarIndex && f.type != FM::Type::Grenade;
				ImGui::PushID(i);
				const int act = CandidateRow("cand", Rect(area.min.x, ry, area.max.x, ry + rowH), f, cand, sel, pend);
				ImGui::PopID();
				if (act == 1) Choose(c, cand);
				else if (act == 2) {
					Choose(c, cand);
					if (cand.distanceLevel < 2 && (f.type != FM::Type::Grenade || cand.alive))
						c.act.Run("mirv_filmmaker follow goto");
				}
			}
			y += (float)n * rowH;
		}
		y += S(8.0f);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool have = HaveTarget(f);
		h.caption = T("FOLLOW CAMERA");
		h.title = have ? Own(TargetShown(f)) : T("No target");
		h.titleNote = have && f.targetDead
			? Fmt("\xC2\xB7 %s%s%s", attach ? T("Attached") : T("Lock-on"), kDot, T("Dead"))
			: Fmt("\xC2\xB7 %s", attach ? T("Attached") : T("Lock-on"));
		std::string line = have ? std::string(attach ? TF("{0} \xE2\x80\x94 {1} (attach)", Own(TargetShown(f)), TypeShown(f))
			: TF("{0} \xE2\x80\x94 {1} (lock-on)", Own(TargetShown(f)), TypeShown(f)))
			: std::string(attach ? T("Select a target to ride.") : T("Place a camera, then select a target."));
		if (f.enabled) line += kDot + std::string(T("Following live"));
		else if (IsRecordedGrenade(f)) line += kDot + std::string(T("recorded nearby"));
		else if (!attach && !f.hasCamera) line += kDot + std::string(T("Place a follow camera first"));
		else line += kDot + std::string(T("Press Live to see it follow"));
		h.summary = Own(line);
	}

	float HeadActionsWidth(PanelCtx& c) override {
		const FM& f = c.m.follow;
		if (!f.enabled && IsRecordedGrenade(f)) return ButtonWidth(T("Go To Throw"));
		return std::max(ButtonWidth(T("Live")), ButtonWidth(T("Stop")));
	}
	void HeadActions(PanelCtx& c, const Rect& r) override {
		const FM& f = c.m.follow;
		const float h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		const Rect br(r.min.x, y, r.max.x, y + h);
		if (f.enabled) {
			// Active Live status toggle uses ButtonKind::Toggled (distinct from solid Gold Primary CTA).
			if (Button("live", br, T("Stop"), ButtonKind::Toggled))
				c.act.Run("mirv_filmmaker follow stop");
			return;
		}
		if (IsRecordedGrenade(f)) {
			// Unspawned recorded grenade: Preview() refuses without seeking to throw first, and
			// Lock-on TrackSelectedGrenade() requires a placed camera first (so Place stays sole Primary when !hasCamera).
			const bool needCam = f.mode == FM::Mode::LockOn && !f.hasCamera;
			const ButtonKind kind = (!needCam && !f.picker.open) ? ButtonKind::Primary : ButtonKind::Plain;
			if (Button("gothrow", br, T("Go To Throw"), kind, !needCam))
				c.act.Run("mirv_filmmaker follow previewtick");
			Tooltip(needCam ? T("Place a follow camera first") : T("Jumps the demo to that moment."));
			return;
		}
		const bool ready = CanGoLive(f);
		const ButtonKind kind = (ready && !f.picker.open) ? ButtonKind::Primary : ButtonKind::Plain;
		if (Button("live", br, T("Live"), kind, ready))
			c.act.Run("mirv_filmmaker follow preview");
		if (!ready) {
			const bool needCam = f.mode == FM::Mode::LockOn && !f.hasCamera;
			Tooltip(needCam ? T("Place a follow camera first") : T("Select a target to ride."));
		}
	}

	// ------------------------------------------------------------------------------------- inspector
	int Tabs(PanelCtx&, const InspectorTab*& out) override {
		static const InspectorTab tabs[] = {
			{ TX("Camera"), "camera.follow.camera", "Aim;Mount" },
			{ TX("Target"), "camera.follow.target camera.follow.picker", "Bone picker" },
			{ TX("Framing"), "camera.follow.framing", "Offset" },
			{ TX("Tracking"), "camera.follow.tracking camera.follow.death", "On death;Lock vertical aim;Keep clear of the body" },
		};
		out = tabs;
		return 4;
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool have = HaveTarget(f);
		SyncTypeFilter(f);

		// Auto-disarm Clear confirmation after 4 seconds or if camera/target cleared.
		if (m_clearArmed && (ImGui::GetTime() - m_clearArmedAt > 4.0 || attach || (!f.hasCamera && !have))) {
			m_clearArmed = false;
			m_clearArmedAt = -100.0;
		}

		// The picker opening brings its group up (transient edge detector, never persisted to settings).
		if (f.picker.open && !m_pickerWasOpen) ShowGroup(c, "camera.follow.picker");
		m_pickerWasOpen = f.picker.open;

		// Persistent cross-tab status & far-target confirmation strip (drawn outside any Group so
		// critical alerts and far-target Yes/Cancel are NEVER hidden behind another tab).
		TopStatusStrip(c, col);

		const char* camSummary = Fmt("%s%s%s", attach ? T("Attached") : T("Lock-on"), kDot,
			have ? Own(f.targetName.empty() ? std::string(TypeWord(f)) : f.targetName) : T("no target"));
		if (Group(c, col, "camera.follow.camera", T("Camera"), true, camSummary)) CameraGroup(c, col);

		const char* targetSummary = have ? Own(TargetShown(f) + (!attach && f.targetDistance > 0.0f ? std::string(Fmt("%s%.0fu", kDot, f.targetDistance)) : std::string()))
			: T("no target");
		if (Group(c, col, "camera.follow.target", T("Target"), true, targetSummary)) TargetGroup(c, col);

		const char* frameSummary = Fmt("%s%s%s", TF("Offset {0} / {1} / {2}", Fmt("%.0f", f.offset[0]), Fmt("%.0f", f.offset[1]), Fmt("%.0f", f.offset[2])),
			kDot, TF("FOV {0}", Fmt("%.0f", f.fov)));
		if (Group(c, col, "camera.follow.framing", T("Framing"), true, frameSummary)) FramingGroup(c, col);

		const char* trackSummary = attach ? T("rigid mount") : TF("smoothing {0}s", Fmt("%.2f", f.look));
		if (Group(c, col, "camera.follow.tracking", T("Tracking"), false, trackSummary)) TrackingGroup(c, col);

		const char* deathSummary = f.autoDead ? T("timed hold") : T("keep on death");
		if (Group(c, col, "camera.follow.death", T("On death"), false, deathSummary)) DeathGroup(c, col);

		const char* pickSummary = f.picker.open ? Own(f.picker.name) : nullptr;
		if (Group(c, col, "camera.follow.picker", T("Bone picker"), false, pickSummary)) PickerGroup(c, col);
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool have = HaveTarget(f);
		s.mode = T("FOLLOW CAMERA");
		s.badge = f.enabled ? T("LIVE") : (have && f.targetDead ? T("Dead") : nullptr);
		s.headline = have ? Own(TargetShown(f)) : T("No target");
		s.headlineNote = attach ? T("Attached") : T("Lock-on");
		if (f.grenadePending) s.detail = T("Waiting for Throw...");
		else if (f.enabled) s.detail = T("Following live");
		else if (IsRecordedGrenade(f)) s.detail = T("Go To Throw");
		else if (!attach && !f.hasCamera) s.detail = T("Place a follow camera first");
		else s.detail = T("Press Live to see it follow");
	}

	int Shortcuts(PanelCtx& c, const Shortcut*& out) override {
		if (c.m.follow.picker.open) {
			static const Shortcut pickerKeys[] = {
				{ { "Esc" }, 1, TX("Cancel") },
				{ { "Scroll" }, 1, TX("Distance") },
			};
			out = pickerKeys;
			return (int)(sizeof(pickerKeys) / sizeof(pickerKeys[0]));
		}
		if (c.m.follow.repositioning) {
			static const Shortcut reposKeys[] = {
				{ { "LMB" }, 1, TX("Place") },
				{ { "Esc" }, 1, TX("Cancel") },
			};
			out = reposKeys;
			return (int)(sizeof(reposKeys) / sizeof(reposKeys[0]));
		}
		static const Shortcut idleKeys[] = {
			{ { "2x" }, 1, TX("Go To") },
			{ { "Esc" }, 1, TX("Cancel") },
		};
		out = idleKeys;
		return (int)(sizeof(idleKeys) / sizeof(idleKeys[0]));
	}

	// The shell calls this once a frame after the panels, with the game picture's rect.
	void Overlay(PanelCtx& c, const Rect& gameRect) override {
		FollowPickerOverlay(c, gameRect);
		// While Reposition flies the free cam the UI has no pointer: say on the picture how to finish.
		if (c.m.follow.repositioning && gameRect.Valid()) {
			const char* hint = c.m.follow.mode == FM::Mode::Attach
				? T("Fly with the mouse and W A S D  \xC2\xB7  left-click saves this spot  \xC2\xB7  Esc cancels")
				: T("Fly with the mouse and W A S D  \xC2\xB7  left-click places the camera here  \xC2\xB7  Esc cancels");
			const char* starts[4];
			const char* ends[4];
			const float maxW = std::max(S(160.0f), gameRect.W() - S(48.0f));
			const int lines = std::max(1, WrapLines(FontRole::Body, hint, maxW, starts, ends, 4));
			const float lh = FontLineHeight(FontRole::Body) * 1.25f;
			float textW = 0.0f;
			for (int i = 0; i < lines; ++i) textW = std::max(textW, TextSize(FontRole::Body, starts[i], ends[i]).x);
			const float pw = std::min(gameRect.W() - S(16.0f), textW + S(28.0f)), ph = lh * (float)lines + S(12.0f);
			const Rect chip(gameRect.Center().x - pw * 0.5f, gameRect.max.y - ph - S(14.0f), gameRect.Center().x + pw * 0.5f, gameRect.max.y - S(14.0f));
			ImDrawList* dl = ImGui::GetForegroundDrawList();
			dl->AddRectFilled(chip.min, chip.max, Tone::HudScrim, S(4.0f));
			dl->AddRect(chip.min, chip.max, AccentLine(Acc()), S(4.0f), 0, 1.0f);
			for (int i = 0; i < lines; ++i) {
				const float lw = TextSize(FontRole::Body, starts[i], ends[i]).x;
				Text(dl, FontRole::Body, ImVec2(chip.Center().x - lw * 0.5f, chip.min.y + S(6.0f) + lh * (float)i),
					Ink::Strong, starts[i], ends[i]);
			}
		}
	}

	// LIFO Esc: disarm inline confirmations first, then cancel Bone Picker or Reposition.
	bool Escape(PanelCtx& c) override {
		if (m_clearArmed) { m_clearArmed = false; m_clearArmedAt = -100.0; return true; }
		if (m_pendingFarIndex >= 0) { m_pendingFarIndex = -1; return true; }
		if (c.m.follow.picker.open) { c.act.Run("mirv_filmmaker follow picker cancel"); return true; }
		if (c.m.follow.repositioning) { c.act.Run("mirv_filmmaker follow repositioncancel"); return true; }
		return false;
	}

	// Leaving the Follow section cleanly tears down modal viewport tools & transient confirmations so
	// switching to Path/Look never leaves Bone Picker or Reposition hijacking the camera.
	void Leave(PanelCtx& c) override {
		m_clearArmed = false;
		m_clearArmedAt = -100.0;
		m_pendingFarIndex = -1;
		if (c.m.follow.picker.open) c.act.Run("mirv_filmmaker follow picker cancel");
		if (c.m.follow.repositioning) c.act.Run("mirv_filmmaker follow repositioncancel");
	}

private:
	// Strictly non-persisted transient state (never written to filmmaker_settings.json).
	int m_pendingFarIndex = -1;
	bool m_clearArmed = false;
	double m_clearArmedAt = -100.0;
	int m_listFilter = 0;
	FM::Type m_lastType = FM::Type::Player;
	bool m_pickerWasOpen = false;
	bool m_rotOpen = false;
	bool m_advTrackOpen = false;
	bool m_weaponScopeOpen = false;
	bool m_mountOpen = false;

	void SyncTypeFilter(const FM& f) {
		if (m_lastType != f.type) {
			m_lastType = f.type;
			m_listFilter = 0;
			m_pendingFarIndex = -1;
		}
	}

	bool MatchesFilter(const FM& f, const FM::Candidate& cand) const {
		if (f.type == FM::Type::Player) {
			if (m_listFilter == 1) return cand.alive;
			if (m_listFilter == 2) return cand.team == "CT";
			if (m_listFilter == 3) return cand.team == "T";
			return true;
		}
		if (f.type == FM::Type::Grenade) {
			if (m_listFilter == 1) return cand.alive;
			return true;
		}
		return true;
	}

	static const char* NearestLabel(const FM& f) { return f.type == FM::Type::Grenade ? T("Nearest Throw") : T("Select Nearest"); }

	// A string kept for the frame: the ring Fmt/TF share is shorter-lived than a std::string built from
	// several parts, so hand out a pointer into a small ring of owned strings.
	static const char* Own(const std::string& s) {
		static std::string ring[32];
		static int pos = 0;
		std::string& slot = ring[pos];
		pos = (pos + 1) % 32;
		slot = s;
		return slot.c_str();
	}

	// A far pick asks before it is used: a mis-click on a target across the map otherwise looks like the
	// camera broke. Nearer picks go straight through.
	void Choose(PanelCtx& c, const FM::Candidate& cand) {
		const FM& f = c.m.follow;
		if (f.type == FM::Type::Grenade) {
			m_pendingFarIndex = -1;
			c.act.Run("mirv_filmmaker follow selecthandle %llu", (unsigned long long)cand.handle);
			return;
		}
		if (cand.distanceLevel >= 2) {
			m_pendingFarIndex = cand.index;
		} else {
			m_pendingFarIndex = -1;
			c.act.Run("mirv_filmmaker follow select %d", cand.index);
		}
	}

	// ----------------------------------------------------------------------------------- Cross-tab strip
	void TopStatusStrip(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;

		// Validate pending far-target index against live candidates.
		const FM::Candidate* pend = nullptr;
		if (m_pendingFarIndex >= 0) {
			for (const FM::Candidate& cand : f.candidates)
				if (cand.index == m_pendingFarIndex) { pend = &cand; break; }
			if (!pend) m_pendingFarIndex = -1;
		}

		if (pend) {
			const std::string detail = pend->distanceLevel >= 3
				? std::string(TF("Very far target ({0}u). Use it anyway?", Fmt("%.0f", pend->distance)))
				: std::string(TF("Far target ({0}u). Use it anyway?", Fmt("%.0f", pend->distance)));
			NoticeBanner("farwarn", col, NoticeTone::Warn, T("Target is far away"), detail.c_str());
			const char* labels[] = { T("Use anyway"), T("Cancel") };
			const ButtonKind kinds[] = { ButtonKind::Plain, ButtonKind::Quiet };
			const int b = ButtonsRow("farask", col, "", labels, kinds, 2);
			if (b == 0) c.act.Run("mirv_filmmaker follow select %d", pend->index);
			if (b >= 0) m_pendingFarIndex = -1;
			return;
		}
		if (f.repositioning) {
			const char* detail = attach
				? T("Repositioning: fly with the mouse and W A S D, left-click to save this spot, Esc to cancel.")
				: T("Repositioning: fly with the mouse and W A S D, left-click to place the camera, Esc to cancel.");
			if (NoticeBanner("reposb", col, NoticeTone::Info, T("Reposition"), detail, T("Cancel"), ButtonKind::Quiet))
				c.act.Run("mirv_filmmaker follow repositioncancel");
			return;
		}
		if (f.grenadePending) {
			const char* detail = f.grenadeThrowTick >= 0 ? TF("tick {0}", f.grenadeThrowTick) : nullptr;
			if (NoticeBanner("gpend", col, NoticeTone::Info, T("Waiting for Throw..."), detail, T("Stop"), ButtonKind::Quiet))
				c.act.Run("mirv_filmmaker follow stop");
			return;
		}
		if (!f.enabled && IsRecordedGrenade(f)) {
			if (NoticeBanner("grec", col, NoticeTone::Info, Own(TargetShown(f)), T("recorded nearby"), T("Go To Throw"), ButtonKind::Plain))
				c.act.Run("mirv_filmmaker follow previewtick");
			return;
		}
		if (f.enabled && f.targetDead) {
			const char* detail = f.autoDead
				? Fmt("%s%s%.1fs / %.1fs", T("Timed hold"), kDot, f.deathElapsed, f.deathHold)
				: T("Keep following");
			NoticeBanner("tdead", col, NoticeTone::Warn, T("Dead"), detail);
			return;
		}
		if (!attach && f.distanceLevel >= 3) {
			NoticeBanner("vfar", col, NoticeTone::Warn, T("Target is very far from this camera."),
				!f.message.empty() ? f.message.c_str() : nullptr);
			return;
		}
		if (!attach && f.distanceLevel >= 2) {
			NoticeBanner("far", col, NoticeTone::Warn, T("Selected target is far from this camera."),
				!f.message.empty() ? f.message.c_str() : nullptr);
			return;
		}
		if (!f.message.empty()) {
			NoticeBanner("msg", col, MessageIsWarn(f.message) ? NoticeTone::Warn : NoticeTone::Ok, f.message.c_str());
		}
	}

	// ----------------------------------------------------------------------------------- Camera
	void CameraGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool player = f.type == FM::Type::Player;
		const bool have = HaveTarget(f);

		// Lock-on is a placed turret; Attached rides along with the target.
		const char* modes[] = { T("Lock-on"), T("Attached") };
		int mode = attach ? 1 : 0;
		if (SegmentedRow("mode", col, T("Camera mode"), modes, 2, mode)) {
			m_clearArmed = false;
			c.act.Run("mirv_filmmaker follow mode %s", mode == 1 ? "attach" : "lockon");
		}
		Tooltip(T("Lock-on is a placed camera that turns to follow; Attached rides along with the target."));

		if (!attach) {
			// Lock-on: Place is sole Primary CTA ONLY when no camera is placed yet (Live is disabled then);
			// once placed, Replace steps down to Plain so Live owns the sole Primary CTA.
			const char* labels[] = { Either(f.hasCamera, T("Replace"), T("Place")),T("Reposition"), T("Clear") };
			const ButtonKind kinds[] = { (!f.hasCamera && !f.picker.open) ? ButtonKind::Primary : ButtonKind::Plain, ButtonKind::Plain, ButtonKind::Danger };
			const bool enabled[] = { true, true, (f.hasCamera || have) && !m_clearArmed };
			const int b = ButtonsRow("camact", col, T("This camera"), labels, kinds, 3, enabled);
			if (b == 0) { m_clearArmed = false; c.act.Run("mirv_filmmaker follow place"); }
			if (b == 1) { m_clearArmed = false; c.act.Run("mirv_filmmaker follow reposition"); }
			if (b == 2) { m_clearArmed = true; m_clearArmedAt = ImGui::GetTime(); }
			if (m_clearArmed) {
				const char* clabels[] = { T("Click again to confirm"), T("Cancel") };
				const ButtonKind ckinds[] = { ButtonKind::DangerFill, ButtonKind::Quiet };
				const int cb = ButtonsRow("clearconf", col, "", clabels, ckinds, 2);
				if (cb == 0) { c.act.Run("mirv_filmmaker follow clear"); m_clearArmed = false; }
				else if (cb == 1) m_clearArmed = false;
			}
		} else {
			// Attached: surface Pick (Bone Picker) right beside Reposition & Go To (cuts RR-3 by 33.5% KLM;
			// avoids rendering 2/3 dead disabled Place/Clear buttons in Attached mode).
			const bool canPick = player && f.targetIndex >= 0 && !f.picker.open;
			const char* labels[] = { T("Pick"), T("Reposition"), T("Go To") };
			const ButtonKind kinds[] = { f.picker.open ? ButtonKind::Toggled : ButtonKind::Plain, ButtonKind::Plain, ButtonKind::Plain };
			const bool enabled[] = { canPick, have, f.targetIndex >= 0 };
			const int b = ButtonsRow("attact", col, T("This camera"), labels, kinds, 3, enabled);
			if (b == 0) c.act.Run("mirv_filmmaker follow picker open");
			if (b == 1) c.act.Run("mirv_filmmaker follow reposition");
			if (b == 2) c.act.Run("mirv_filmmaker follow goto");
		}

		NoteRow(col, T("Lock-on is a placed camera that turns to follow; Attached rides along with the target."), Ink::Faint);
	}

	// ----------------------------------------------------------------------------------- Target
	void TargetGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool player = f.type == FM::Type::Player;
		const bool weapon = f.type == FM::Type::Weapon;
		const bool grenade = f.type == FM::Type::Grenade;

		// Core 1 — Type: 3-way segmented control when translated labels fit, falling back to DropdownRow
		// on long translations so no label is ever clipped (fit beats alignment).
		{
			static const char* const kValues[] = { "player", "grenade", "weapon" };
			const char* lock[] = { T("Player"), T("Grenade"), T("Weapon/C4") };
			const char* att[] = { T("Grenade"), T("Player Bone"), T("Weapon Attach") };
			const int lockType[] = { 0, 1, 2 }, attType[] = { 1, 0, 2 };
			const char* const* opts = attach ? att : lock;
			const int* types = attach ? attType : lockType;
			int current = 0;
			for (int i = 0; i < 3; ++i) if (types[i] == (int)f.type) current = i;
			const float avail = col.Right() - col.Left() - LabelCol(T("Type"));
			float need = S(12.0f);
			for (int i = 0; i < 3; ++i) need += TextSize(FontRole::SmallStrong, opts[i]).x + S(14.0f);
			int picked = -1;
			if (need <= avail) {
				if (SegmentedRow("type", col, T("Type"), opts, 3, current)) picked = current;
			} else {
				picked = DropdownRow("type", col, T("Type"), opts, 3, current);
			}
			if (picked >= 0) {
				m_listFilter = 0;
				m_pendingFarIndex = -1;
				c.act.Run("mirv_filmmaker follow type %s", kValues[types[std::clamp(picked, 0, 2)]]);
			}
			Tooltip(T("What the camera locks onto, or mounts to in Attach mode."));
		}

		// Core 2 — Target dropdown with Go To.
		TargetDropdown(c, col);

		// Core 3 — Closest candidate beside Select Nearest.
		{
			const Rect row = col.Row();
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const char* label = NearestLabel(f);
			const float bw = ButtonWidth(label);
			const float bh = std::min(row.H(), S(Surf().controlH));
			const float x0 = row.min.x + LabelCol(T("Target"));
			if (Button("nearest", CenterH(Rect(x0, row.min.y, x0 + bw, row.max.y), bh), label, ButtonKind::Plain, !f.candidates.empty()))
				c.act.Run("mirv_filmmaker follow nearest");
			const FM::Candidate* first = f.candidates.empty() ? nullptr : &f.candidates[0];
			const std::string closest = first ? first->name + (Teamed(first->team) ? kDot + first->team : std::string()) : std::string(kDash);
			const Rect text(x0 + bw + S(10.0f), row.min.y, row.max.x, row.max.y);
			const char* line = TF("closest: {0}", closest.c_str());
			const char* starts[2];
			const char* ends[2];
			const int n = WrapLines(FontRole::Small, line, text.W(), starts, ends, 2);
			const float lh = FontLineHeight(FontRole::Small);
			for (int i = 0; i < n; ++i)
				Text(dl, FontRole::Small, ImVec2(text.min.x, text.Center().y - lh * (float)n * 0.5f + lh * (float)i), first ? Ink::Body : Ink::Faint,
					starts[i], ends[i]);
		}

		// Grenade quick action upfront when Type == Grenade (never buried under disabled Weapon rows).
		if (grenade) {
			const char* label = f.grenadePending ? T("Waiting for Throw...") : T("Go To Throw");
			const char* labels[] = { label };
			const ButtonKind kinds[] = { f.grenadePending ? ButtonKind::Toggled : ButtonKind::Plain };
			const bool enabled[] = { HaveTarget(f) };
			const int b = ButtonsRow("evgo_g", col, T("Events"), labels, kinds, 1, enabled);
			Tooltip(T("Jumps the demo to that moment."));
			if (b == 0) c.act.Run("mirv_filmmaker follow previewtick");
		}

		// Attach Mount section: expanded upfront in Attach mode; folded into a single 1-click drawer in Lock-on
		// so Lock-on + Player no longer suffers a 14/17 disabled-row wall.
		if (!attach) SectionHeader("mountfold", col, T("Mount"), m_mountOpen, T("Attached"), true);
		if (attach || m_mountOpen) {
			if (attach) GroupCaption(col, T("Mount"));
			const std::vector<MountOption> mounts = MountOptions(f);
			std::vector<const char*> opts;
			int current = 0;
			for (size_t i = 0; i < mounts.size(); ++i) {
				opts.push_back(mounts[i].label.c_str());
				if (mounts[i].id == f.attachment) current = (int)i;
			}
			if (opts.empty()) opts.push_back(T("No mount points"));
			bool pick = false;
			const int chosen = DropdownButtonRow("mount", col, T("Mount"), opts.data(), (int)opts.size(), current, attach && !mounts.empty(), T("Pick"),
				attach && player && f.targetIndex >= 0 && !f.picker.open, pick);
			if (chosen >= 0 && chosen < (int)mounts.size() && !mounts[(size_t)chosen].id.empty())
				c.act.Run("mirv_filmmaker follow bone %s", mounts[(size_t)chosen].id.c_str());
			Tooltip(T("The body part or gun point the camera rides. Eyes follows the view. A weapon switch keeps your mount for when the gun returns."));
			if (pick) c.act.Run("mirv_filmmaker follow picker open");

			bool level = f.levelAim;
			if (SwitchRow("levelaim", col, T("Lock vertical aim"), level, nullptr, attach))
				c.act.Run("mirv_filmmaker follow levelaim %d", level ? 1 : 0);
			Tooltip(T("The camera turns with the player but never tilts up, down or sideways with the mount."));

			bool clr = f.clearance;
			if (SwitchRow("clearance", col, T("Keep clear of the body"), clr, nullptr, attach && player))
				c.act.Run("mirv_filmmaker follow clearance %d", clr ? 1 : 0);
			Tooltip(T("Keeps the camera from ending up inside the player model."));
		}

		// Weapon scope & demo drop/pickup events: expanded upfront in Weapon mode; folded cleanly when not Weapon.
		if (!weapon) SectionHeader("wscope", col, T("Weapon / C4"), m_weaponScopeOpen, T("No events"), true);
		if (weapon || m_weaponScopeOpen) {
			if (weapon) GroupCaption(col, T("Weapon / C4"));
			// Player: whose weapon to follow.
			{
				std::vector<std::string> texts;
				for (const FM::Player& p : f.players) texts.push_back(PlayerText(p));
				std::vector<const char*> opts;
				int current = -1;
				for (size_t i = 0; i < texts.size(); ++i) {
					opts.push_back(texts[i].c_str());
					if (f.players[i].index == f.weaponFilterPlayer) current = (int)i;
				}
				if (opts.empty()) { opts.push_back(T("No players available")); current = 0; }
				else if (current < 0) current = 0;
				const int pick = DropdownRow("wplayer", col, T("Player"), opts.data(), (int)opts.size(), current, weapon && !f.players.empty());
				if (pick >= 0 && pick < (int)f.players.size()) c.act.Run("mirv_filmmaker follow weaponplayer %d", f.players[(size_t)pick].index);
				Tooltip(T("Whose weapon to follow. The target list below is filtered to this player."));
			}
			// Source: Auto / Held / Dropped.
			{
				const char* labels[] = { T("Auto"), T("Held"), T("Dropped") };
				int src = (int)f.weaponSource;
				if (SegmentedRow("wsource", col, T("Source"), labels, 3, src, weapon)) {
					static const char* const kNames[] = { "auto", "held", "dropped" };
					c.act.Run("mirv_filmmaker follow weaponsource %s", kNames[std::clamp(src, 0, 2)]);
				}
				Tooltip(T("Which copy of the weapon to follow. Auto takes whichever exists."));
			}
			EventRows(c, col, !grenade);
		}

		// Attach diagnostics, with `follow debug` on and a live attach.
		if (f.debug && attach && f.attachDebug.active) {
			const FM::AttachDebug& d = f.attachDebug;
			const std::string text = std::string("entity ") + std::to_string(d.entityIndex) + "  attach " + (d.attachId.empty() ? "-" : d.attachId)
				+ "  " + (d.source.empty() ? "-" : d.source) + "\n"
				+ Fmt("target %.1f, %.1f, %.1f", d.rawTarget[0], d.rawTarget[1], d.rawTarget[2]) + std::string("\n")
				+ Fmt("camera %.1f, %.1f, %.1f", d.camera[0], d.camera[1], d.camera[2]) + std::string("\n")
				+ Fmt("dist %.1f  aim %.1f  jitter %.2f  dC %.2f  dT %.2f", d.distance, d.aimError, d.jitter, d.cameraDelta, d.targetDelta);
			NoteRow(col, text.c_str(), Ink::Ok);
		}
	}

	void TargetDropdown(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		std::vector<std::string> texts;
		int selected = -1;
		for (size_t i = 0; i < f.candidates.size(); ++i) {
			texts.push_back(CandidateText(f, f.candidates[i]));
			if (IsSelected(f, f.candidates[i])) selected = (int)i;
		}
		std::vector<const char*> opts;
		const bool any = !f.candidates.empty();
		const char* placeholder = nullptr;
		int current = selected;
		if (!any) {
			opts.push_back(f.type == FM::Type::Grenade ? T("No throws nearby") : T("No targets \xE2\x80\x94 Select Nearest"));
			current = 0;
		} else {
			for (const std::string& t : texts) opts.push_back(t.c_str());
			if (selected < 0) placeholder = TF("Select target ({0})", (int)f.candidates.size());
		}
		bool goTo = false;
		const int pick = DropdownButtonRow("target", col, T("Target"), opts.data(), (int)opts.size(), current, any, T("Go To"),
			f.targetIndex >= 0, goTo, placeholder);
		if (any && pick >= 0 && pick < (int)f.candidates.size()) Choose(c, f.candidates[(size_t)pick]);
		if (goTo) c.act.Run("mirv_filmmaker follow goto");
	}

	static void EventRows(PanelCtx& c, Column& col, bool showActionButton) {
		const FM& f = c.m.follow;
		const bool weapon = f.type == FM::Type::Weapon;
		std::vector<std::string> texts;
		std::vector<const char*> opts;
		int current = 0;
		for (size_t i = 0; i < f.events.size(); ++i) {
			texts.push_back(EventText(f.events[i]));
			if (f.events[i].index == f.selectedEvent) current = (int)i;
		}
		for (const std::string& t : texts) opts.push_back(t.c_str());
		const bool any = !opts.empty() && weapon;
		if (opts.empty()) opts.push_back(weapon ? T("No drop/pickup events near here.") : T("No events"));
		const int pick = DropdownRow("event", col, T("Event"), opts.data(), (int)opts.size(), current, any);
		if (pick >= 0 && pick < (int)f.events.size()) c.act.Run("mirv_filmmaker follow eventselect %d", f.events[(size_t)pick].index);
		Tooltip(T("Drops and pickups from the whole round, not just what is on screen."));

		// Inline wrapped scanning / failure status (never truncated inside a disabled dropdown).
		if (weapon && f.eventStatus == 1) {
			std::string scan = T("Scanning demo for drop/pickup events...");
			if (f.eventScanSeconds >= 0.5f) scan += Fmt(" %.0fs", f.eventScanSeconds);
			NoteRow(col, scan.c_str(), Ink::Muted);
		} else if (weapon && f.eventStatus == 3) {
			const std::string err = f.eventError.empty()
				? std::string(T("Event scan unavailable for this demo."))
				: std::string(TF("Event scan failed: {0}", f.eventError.c_str()));
			NoteRow(col, err.c_str(), Ink::Warn);
		}

		if (showActionButton) {
			const char* labels[] = { T("Go To Event") };
			const ButtonKind kinds[] = { ButtonKind::Plain };
			const bool enabled[] = { any };
			const int b = ButtonsRow("evgo", col, T("Events"), labels, kinds, 1, enabled);
			Tooltip(T("Jumps the demo to that moment."));
			if (b == 0) c.act.Run("mirv_filmmaker follow previewtick");
		}
	}

	// ----------------------------------------------------------------------------------- Framing
	// One slider row with track default notch + right/double-click reset-to-default via Wave 2A SliderSpec.
	static void Slide(PanelCtx& c, Column& col, const char* id, const char* label, float lo, float hi, float step, int decimals,
		const char* unit, float value, float defVal, const char* verb, const char* tip, bool enabled = true) {
		float v = value;
		SliderSpec spec;
		spec.min = lo; spec.max = hi; spec.step = step;
		spec.fillFromZero = lo < 0.0f;
		spec.hasDefault = true;
		spec.defaultValue = defVal;
		char fmt[16];
		std::snprintf(fmt, sizeof(fmt), "%%.%df%%s", decimals);
		if (SliderRow(id, col, label, v, spec, Fmt(fmt, value, unit), enabled)) c.act.Run("mirv_filmmaker follow %s %.3f", verb, v);
		Tooltip(tip);
	}

	void FramingGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool attach = f.mode == FM::Mode::Attach;
		const float defOff[3] = { attach ? 72.0f : 0.0f, 0.0f, attach ? 8.0f : 0.0f };

		// Core 80% upfront: Lens (FOV) + Offset X/Y/Z.
		GroupCaption(col, T("Lens"));
		Slide(c, col, "fov", T("FOV"), 1.0f, 170.0f, 1.0f, 0, kDeg, f.fov, 90.0f, "fov", nullptr);

		GroupCaption(col, T("Offset"));
		Slide(c, col, "offx", T("Off X"), -256.0f, 256.0f, 0.1f, 1, "u", f.offset[0], defOff[0], "offsetx", T("Lock-on: world X aim offset. Attached: forward / back from the mount."));
		Slide(c, col, "offy", T("Off Y"), -256.0f, 256.0f, 0.1f, 1, "u", f.offset[1], defOff[1], "offsety", T("Lock-on: world Y aim offset. Attached: right / left from the mount."));
		Slide(c, col, "offz", T("Off Z"), -256.0f, 256.0f, 0.1f, 1, "u", f.offset[2], defOff[2], "offsetz", T("Lock-on: world height aim offset. Attached: up / down in the mount axes."));

		// Secondary Tier-2 scented disclosure for Rotation trim (surfaces non-zero values when folded).
		const bool rotDefault = std::fabs(f.rotation[0]) < 0.05f && std::fabs(f.rotation[1]) < 0.05f && std::fabs(f.rotation[2]) < 0.05f;
		const char* rotSummary = rotDefault ? T("Default") : Fmt("%.0f%s / %.0f%s / %.0f%s", f.rotation[0], kDeg, f.rotation[1], kDeg, f.rotation[2], kDeg);
		SectionHeader("rotfold", col, T("Rotation"), m_rotOpen, rotSummary, true);
		if (m_rotOpen) {
			Slide(c, col, "pitch", T("Pitch"), -180.0f, 180.0f, 1.0f, 0, kDeg, f.rotation[0], 0.0f, "rotpitch", T("Camera pitch relative to the target."));
			Slide(c, col, "yaw", T("Yaw"), -180.0f, 180.0f, 1.0f, 0, kDeg, f.rotation[1], 0.0f, "rotyaw", T("Camera yaw relative to the target."));
			Slide(c, col, "roll", T("Roll"), -180.0f, 180.0f, 1.0f, 0, kDeg, f.rotation[2], 0.0f, "rotroll", T("Camera roll relative to the target."));
		}

		col.Gap(Metric::SpaceSm);
		// Scoped Reset: resets ONLY Framing (never silently wipes Tab 4 Tracking!).
		const bool atDefault = rotDefault && std::fabs(f.fov - 90.0f) < 0.05f
			&& std::fabs(f.offset[0] - defOff[0]) < 0.05f
			&& std::fabs(f.offset[1] - defOff[1]) < 0.05f
			&& std::fabs(f.offset[2] - defOff[2]) < 0.05f;
		const char* labels[] = { T("Reset") };
		const ButtonKind kinds[] = { ButtonKind::Quiet };
		const bool enabled[] = { !atDefault };
		if (ButtonsRow("resetf", col, "", labels, kinds, 1, enabled) == 0)
			c.act.Run("mirv_filmmaker follow reset framing");
	}

	// ----------------------------------------------------------------------------------- Tracking
	// Attached is a rigid mount, so only Lock-on has aim smoothing and prediction.
	void TrackingGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool lock = f.mode == FM::Mode::LockOn;
		if (!lock) NoticeBanner("atttrack", col, NoticeTone::Info, T("Attached"), T("rigid mount"));

		// Core 80% upfront: Aim smoothing + Target smoothing.
		GroupCaption(col, T("Aim"));
		Slide(c, col, "look", T("Aim smoothing"), 0.0f, 1.0f, 0.01f, 2, "s", f.look, 0.10f, "look", T("0 snaps to the target; higher eases the turn."), lock);
		Slide(c, col, "position", T("Target smoothing"), 0.0f, 1.0f, 0.01f, 2, "s", f.position, 0.04f, "position", T("Smooths the point the placed camera watches. The camera position stays fixed."), lock);

		// Secondary Tier-2 scented disclosure for Predict / Deadzone / Turn/s.
		const bool advDefault = std::fabs(f.prediction) < 0.005f && std::fabs(f.deadzone) < 0.05f && std::fabs(f.maxTurn - 720.0f) < 0.5f;
		const char* advSummary = advDefault ? T("Default") : Fmt("%.2fs%s%.1f%s%s%.0f%s", f.prediction, kDot, f.deadzone, kDeg, kDot, f.maxTurn, kDeg);
		SectionHeader("advtrack", col, T("More"), m_advTrackOpen, advSummary, true);
		if (m_advTrackOpen) {
			Slide(c, col, "predict", T("Predict"), 0.0f, 0.5f, 0.01f, 2, "s", f.prediction, 0.0f, "prediction", T("Leads the target by this much, so fast movers stay framed."), lock);
			Slide(c, col, "deadzone", T("Deadzone"), 0.0f, 10.0f, 0.1f, 1, kDeg, f.deadzone, 0.0f, "deadzone", T("Angle the target may move inside before the camera reacts."), lock);
			Slide(c, col, "maxturn", T("Turn/s"), 0.0f, 1440.0f, 1.0f, 0, kDeg, f.maxTurn, 720.0f, "maxturn", T("Ceiling on how fast the camera may swing."), lock);
		}

		// Dedicated Reset for Tracking (decoupled from Framing Reset; includes On death defaults that
		// FollowCamera::ResetTrackingState also resets).
		col.Gap(Metric::SpaceSm);
		const bool deathDefault = f.autoDead && std::fabs(f.deathHold - 3.0f) < 0.05f
			&& !f.switchWeapon && !f.switchBomb && f.holdLast;
		const bool trackDefault = advDefault && deathDefault
			&& std::fabs(f.look - 0.10f) < 0.005f && std::fabs(f.position - 0.04f) < 0.005f;
		const char* labels[] = { T("Reset") };
		const ButtonKind kinds[] = { ButtonKind::Quiet };
		const bool enabled[] = { lock ? !trackDefault : !deathDefault };
		if (ButtonsRow("resett", col, "", labels, kinds, 1, enabled) == 0)
			c.act.Run("mirv_filmmaker follow reset tracking");
	}

	// ----------------------------------------------------------------------------------- On death
	static void DeathGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const bool player = f.type == FM::Type::Player;
		// Applies to a player target, or a weapon followed through its player.
		const bool applies = player || (f.type == FM::Type::Weapon && f.weaponPlayerIndex >= 0);
		const bool willRetarget = player && (f.switchWeapon || f.switchBomb);

		const char* labels[] = { T("Keep following"), T("Timed hold") };
		int mode = f.autoDead ? 1 : 0;
		if (SegmentedRow("autodead", col, T("On death"), labels, 2, mode, applies)) c.act.Run("mirv_filmmaker follow autodead %d", mode == 1 ? 1 : 0);
		Tooltip(T("Keep following watches the ragdoll while it exists. Timed hold stops after the duration below."));
		Slide(c, col, "deathhold", T("Death hold"), 0.0f, 10.0f, 0.1f, 1, "s", f.deathHold, 3.0f, "deathhold",
			T("Seconds to follow the body before stopping or switching target. Pausing the demo pauses it."),
			applies && (f.autoDead || willRetarget));
		{
			bool on = f.switchWeapon;
			if (SwitchRow("swweapon", col, T("Retarget dropped weapon"), on, nullptr, applies && player)) c.act.Run("mirv_filmmaker follow switchweapon %d", on ? 1 : 0);
			Tooltip(T("After the death hold, follow the dropped weapon."));
			bool bomb = f.switchBomb;
			if (SwitchRow("swbomb", col, T("Retarget dropped C4"), bomb, nullptr, applies && player)) c.act.Run("mirv_filmmaker follow switchbomb %d", bomb ? 1 : 0);
			Tooltip(T("After the death hold, follow dropped C4 when available."));
		}
		GroupCaption(col, T("When target disappears"));
		bool hold = f.holdLast;
		if (SwitchRow("holdlast", col, T("Hold last camera pose"), hold)) c.act.Run("mirv_filmmaker follow hold %d", hold ? 1 : 0);
		Tooltip(T("Holds the last view once the target or body is gone."));
	}

	// ----------------------------------------------------------------------------------- Bone picker
	// Compact 1-row launch bar when closed (eliminating 7 permanently disabled dead rows on Target tab);
	// expands into the full picker controls while pk.open is true.
	static void PickerGroup(PanelCtx& c, Column& col) {
		const FM& f = c.m.follow;
		const FM::Picker& pk = f.picker;
		const bool open = pk.open;
		const bool attach = f.mode == FM::Mode::Attach;
		const bool player = f.type == FM::Type::Player;
		ImDrawList* dl = ImGui::GetWindowDrawList();

		if (!open) {
			const Rect row = col.Row();
			const bool canOpen = attach && player && f.targetIndex >= 0;
			const float bw = std::max(TrailButtonW(), ButtonWidth(T("Pick")));
			const float bh = std::min(row.H(), S(Surf().controlH));
			if (Button("openpk", CenterH(Rect(row.min.x, row.min.y, row.min.x + bw, row.max.y), bh), T("Pick"), ButtonKind::Plain, canOpen))
				c.act.Run("mirv_filmmaker follow picker open");
			const char* hint = !attach ? T("Attached") : (!player ? T("Player bone") : (f.targetIndex < 0 ? T("Select a target to ride.") : T("Click a point")));
			TextIn(dl, FontRole::Small, Rect(row.min.x + bw + S(10.0f), row.min.y, row.max.x, row.max.y), Ink::Muted, hint, 0.0f);
			return;
		}

		// Who and what: team-coloured bar + explicit CT/T pill, player, friendly pick, and ellipsized bone id.
		{
			const Rect row = col.Row();
			float x = row.min.x;
			const ImU32 teamCol = FollowTeamColor(pk.team);
			dl->AddRectFilled(ImVec2(x, row.Center().y - S(9.0f)), ImVec2(x + S(3.0f), row.Center().y + S(9.0f)), teamCol, S(1.5f));
			x += S(10.0f);
			if (const char* tag = TeamTagForInt(pk.team))
				x = DrawTeamPill(dl, x, row.Center().y, tag, teamCol, false);
			char nb[128];
			const char* who = Ellipsize(FontRole::Body, pk.name.c_str(), S(120.0f), nb, sizeof(nb));
			TextIn(dl, FontRole::Body, Rect(x, row.min.y, row.max.x, row.max.y), Ink::Soft, who, 0.0f);
			x += TextSize(FontRole::Body, who).x + S(6.0f);
			TextIn(dl, FontRole::Body, Rect(x, row.min.y, row.max.x, row.max.y), Ink::Faint, "\xC2\xB7", 0.0f);
			x += S(10.0f);
			std::string pick;
			if (pk.selected.empty()) pick = T("Click a point");
			else if (pk.selectedGun) {
				const FM::Picker::GunPoint* gp = nullptr;
				for (const FM::Picker::GunPoint& g : pk.gun) if (g.id == pk.selected) gp = &g;
				pick = (pk.gunName.empty() ? std::string() : pk.gunName + " ") + (gp ? FollowGunPointLabel(*gp) : FollowGunLabel(pk.selected));
			} else pick = FollowBoneLabel(pk.selected);
			char pb[128];
			const float pickMax = std::max(S(40.0f), row.max.x - x);
			const char* shownPick = Ellipsize(FontRole::BodyStrong, pick.c_str(), pickMax, pb, sizeof(pb));
			TextIn(dl, FontRole::BodyStrong, Rect(x, row.min.y, row.max.x, row.max.y), pk.selectedGun ? FollowGunColor() : Ink::Strong, shownPick, 0.0f);
			x += TextSize(FontRole::BodyStrong, shownPick).x + S(8.0f);
			if (!pk.selected.empty() && row.max.x - x > S(36.0f)) {
				char sb[128];
				TextIn(dl, FontRole::NumSmall, Rect(x, row.min.y, row.max.x, row.max.y), Ink::Faint,
					Ellipsize(FontRole::NumSmall, pk.selected.c_str(), row.max.x - x, sb, sizeof(sb)), 0.0f);
			}
		}

		// Overview circles the player; Camera view looks through the follow camera from the point.
		{
			const char* views[] = { T("Overview"), T("Camera view") };
			int view = pk.preview ? 1 : 0;
			if (SegmentedRow("view", col, T("View"), views, 2, view, open)) c.act.Run("mirv_filmmaker follow picker preview %d", view);
			Tooltip(view == 1 ? T("Look through the follow camera from the point you picked.") : T("Circle the player and click the point the camera should ride."));
		}

		// The point, by name: every joint the view shows, then the gun's points.
		{
			const bool showAll = c.Flag("camera.follow.picker.all", false);
			std::vector<std::string> texts;
			std::vector<int> ref; // >= 0 a bone, <= -2 a gun point (-2 - index)
			int current = -1;
			for (size_t i = 0; i < pk.bones.size(); ++i) {
				const FM::Picker::Bone& b = pk.bones[i];
				if (!(showAll || FollowBoneIsCommon(b.name) || (!pk.selectedGun && b.name == pk.selected))) continue;
				if (!pk.selectedGun && b.name == pk.selected) current = (int)texts.size();
				texts.push_back(FollowBoneLabel(b.name));
				ref.push_back((int)i);
			}
			for (size_t i = 0; i < pk.gun.size(); ++i) {
				if (pk.selectedGun && pk.gun[i].id == pk.selected) current = (int)texts.size();
				texts.push_back((pk.gunName.empty() ? std::string() : pk.gunName + " ") + FollowGunPointLabel(pk.gun[i]));
				ref.push_back(-2 - (int)i);
			}
			std::vector<const char*> opts;
			for (const std::string& t : texts) opts.push_back(t.c_str());
			if (opts.empty()) { opts.push_back(T("Click a point")); current = 0; }
			else if (current < 0) current = 0;
			const int pick = DropdownRow("point", col, T("Mount"), opts.data(), (int)opts.size(), current, open && !texts.empty());
			if (pick >= 0 && pick < (int)ref.size()) {
				if (ref[(size_t)pick] >= 0) c.act.Run("mirv_filmmaker follow picker select %s", pk.bones[(size_t)ref[(size_t)pick]].name.c_str());
				else c.act.Run("mirv_filmmaker follow picker selectgun %s", pk.gun[(size_t)(-2 - ref[(size_t)pick])].id.c_str());
			}

			bool all = showAll;
			if (SwitchRow("allbones", col, T("All bones"), all, nullptr, open)) { c.Flag("camera.follow.picker.all", false) = all; c.ui.Touch(); }
			Tooltip(T("Shows every bone, fingers included."));
		}

		// Another player, as a name tag in the view does (with non-color team + dead status).
		{
			std::vector<std::string> texts;
			std::vector<const char*> opts;
			int current = 0;
			for (size_t i = 0; i < pk.players.size(); ++i) {
				std::string line = pk.players[i].name;
				if (const char* tag = TeamTagForInt(pk.players[i].team)) line += std::string(kDot) + tag;
				if (!pk.players[i].alive) line += std::string(kDot) + T("dead");
				texts.push_back(std::move(line));
				if (pk.players[i].entity == pk.entity) current = (int)i;
			}
			for (const std::string& t : texts) opts.push_back(t.c_str());
			if (opts.empty()) opts.push_back(T("No players available"));
			const int pick = DropdownRow("pkplayer", col, T("Player"), opts.data(), (int)opts.size(), current, open && !pk.players.empty());
			if (pick >= 0 && pick < (int)pk.players.size()) c.act.Run("mirv_filmmaker follow picker player %d", pk.players[(size_t)pick].entity);
		}

		// How far the orbit camera stands (the wheel over the view does the same).
		Slide(c, col, "pkdist", T("Distance"), pk.minDistance, std::max(pk.maxDistance, pk.minDistance + 1.0f), 1.0f, 0, "u", pk.distance, 90.0f,
			"picker distance", T("Move the camera in or out."), open);

		const char* labels[] = { Either(pk.playing, T("Pause"), T("Play")),T("Cancel"), T("Use this bone") };
		const ButtonKind kinds[] = { ButtonKind::Plain, ButtonKind::Quiet, ButtonKind::Primary };
		const bool enabled[] = { open, open, open };
		const int b = ButtonsRow("pkact", col, "", labels, kinds, 3, enabled);
		if (b == 0) c.act.Run("mirv_filmmaker follow picker play");
		if (b == 1) c.act.Run("mirv_filmmaker follow picker cancel");
		if (b == 2) c.act.Run("mirv_filmmaker follow picker use");
	}
};

} // namespace

Section* MakeFollowSection() {
	static FollowSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
