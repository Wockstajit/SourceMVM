// Config › Ragdolls › per-player death animations: the picker the death animations card opens. Ported
// from Panorama/ConfigHudDeathAnimPickerJs.h. The Panorama picker was a three-column card over the
// Config panel (filters | clips | preview and assign); here the section's list holds the clips, a page
// of ten at a time with the same count and page arrows, and the inspector holds the preview card, the
// players to assign the clip to (T on the left, CT on the right) with ASSIGN and USE AUTOMATIC PICK,
// the body map and cause chips (HIT AREA), and the source, stance and weapon filters. Same console lines:
// `deathanim catalog` when the library is missing, `deathanim player <key> <clip|auto>`.
//
// The Panorama preview posed the selected player's agent in a MapPlayerPreviewPanel through
// `deathanim view <clip>` (Panorama/DeathAnimPreview.cpp). The native UI has no such panel, so the
// preview card shows the clip's name, what it is and how long it runs, with the loop line the Panorama
// box had (clip plus the 0.8 s hold on the last frame), and `deathanim view` is not sent.
//
// LAYOUT IS FIXED, as it was in Panorama: the page is always ten rows tall, the team columns always
// five cells, the note always two lines, so nothing under the pointer moves when a value changes.

#include "RagdollsUi.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Filmmaker {
namespace Ui {
namespace Rag {

namespace {

constexpr int kRows = 10;          // clips per page
constexpr int kTeamRows = 5;       // player cells per team
constexpr double kLoopHold = 0.8;  // DeathAnimPreview.cpp kLoopHold: the last frame holds this long

// The filters' values: the catalog's own words, and how each is shown. Index 0 is All.
struct Choice { const char* key; const char* label; };

const Choice kAreas[] = { { "All", TX("All areas") }, { "head", TX("Head") }, { "neck", TX("Neck") }, { "torso", TX("Torso") },
	{ "leftarm", TX("Left arm") }, { "rightarm", TX("Right arm") }, { "leftleg", TX("Left leg") }, { "rightleg", TX("Right leg") },
	{ "explosion", TX("Explosion") }, { "fire", TX("Fire") }, { "melee", TX("Melee") }, { "generic", TX("Generic") }, { "manual", TX("Manual") } };
constexpr int kAreaCount = (int)(sizeof(kAreas) / sizeof(kAreas[0]));
constexpr int kFirstCause = 8;     // explosion..manual: the causes that are not a place on the body

const Choice kSourceFilter[] = { { "All", TX("All") }, { "MW2019", TX("MW2019") }, { "Classic CoD", TX("Classic CoD") }, { "Extra", TX("Extra") },
	{ "HL: Alyx", TX("HL: Alyx") } };
// Only tags the library carries: no clip is prone, and none is sniper-only (the heavy clips serve sniper kills).
const Choice kStanceFilter[] = { { "All", TX("All") }, { "standing", TX("Standing") }, { "crouched", TX("Crouched") }, { "running", TX("Running") } };
const Choice kWeaponFilter[] = { { "All", TX("All") }, { "any", TX("Universal") }, { "shotgun", TX("Shotgun") }, { "heavy", TX("Heavy") } };
constexpr int kSourceCount = 5, kStanceCount = 4, kWeaponCount = 4;

int AreaIndex(const std::string& key) {
	for (int i = 1; i < kAreaCount; ++i)
		if (key == kAreas[i].key) return i;
	return -1;
}

const char* AreaName(const std::string& key) {
	const int i = AreaIndex(key);
	return i >= 0 ? T(kAreas[i].label) : key.c_str();
}

// The catalog's tag values, translated where they are shown (DAP_*_NAMES).
const char* SourceName(const std::string& s) {
	if (s == "Classic CoD") return T("Classic CoD");
	if (s == "Extra") return T("Extra");
	if (s == "HL: Alyx") return T("HL: Alyx");
	return s.c_str();
}
const char* StanceName(const std::string& s) {
	if (s == "standing") return T("standing");
	if (s == "crouched") return T("crouched");
	if (s == "prone") return T("prone");
	if (s == "running") return T("running");
	return s.c_str();
}
const char* WeaponName(const std::string& s) {
	if (s == "shotgun") return T("shotgun");
	if (s == "sniper") return T("sniper");
	if (s == "heavy") return T("heavy");
	return s.c_str();
}
const char* FromName(const std::string& s) {
	if (s == "any") return T("from any");
	if (s == "front") return T("from front");
	if (s == "back") return T("from back");
	if (s == "left") return T("from left");
	if (s == "right") return T("from right");
	return TF("from {0}", s.c_str());
}
const char* HitFromName(const std::string& s) {
	if (s == "any") return T("hit from any");
	if (s == "front") return T("hit from front");
	if (s == "back") return T("hit from back");
	if (s == "left") return T("hit from left");
	if (s == "right") return T("hit from right");
	return TF("hit from {0}", s.c_str());
}
const char* KillsName(const std::string& s) {
	if (s == "shotgun") return T("shotgun kills");
	if (s == "sniper") return T("sniper kills");
	if (s == "heavy") return T("heavy kills");
	return TF("{0} kills", s.c_str());
}

const char* Seconds(const M::Clip& c) { return Fmt("%.2f", c.Seconds()); }

// The card line of a clip: stance, area, side, and the weapon when it is not universal.
std::string Tags(const M::Clip& c) {
	std::string s = std::string(StanceName(c.stance)) + kDot + AreaName(c.area) + kDot + FromName(c.side);
	if (c.weapon != "any") s += std::string(kDot) + WeaponName(c.weapon);
	return s;
}

// The preview's meta line: source, stance, area, side, kills and (unless the caller shows it) length.
std::string Meta(const M::Clip& c, bool withLength = true) {
	std::string s = std::string(SourceName(c.source)) + kDot + StanceName(c.stance) + kDot + AreaName(c.area) + kDot + HitFromName(c.side);
	if (c.weapon != "any") s += std::string(kDot) + KillsName(c.weapon);
	if (withLength) s += std::string(kDot) + Seconds(c) + " s";
	return s;
}

std::string Lower(const char* s) {
	std::string out = s ? s : "";
	for (char& ch : out)
		if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
	return out;
}

// A pressable rect: hit test, hover and click through ImGui, the paint left to the caller.
bool Press(const char* id, const Rect& r, bool enabled, bool* hovered) {
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(ImRect(r.min, r.max), iid);
	bool hot = false, held = false;
	bool pressed = false;
	if (enabled) pressed = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hot, &held);
	if (hovered) *hovered = hot;
	return pressed;
}

// Up to maxLines wrapped lines of text in r (a note that keeps its height whatever it says).
void FixedText(const Rect& r, FontRole role, const char* text, ImU32 color, int maxLines) {
	if (!text || !*text) return;
	const char* starts[8];
	const char* ends[8];
	const int lines = WrapLines(role, text, r.W(), starts, ends, std::min(maxLines, 8));
	const float lh = TextSize(role, "Ag").y * 1.25f;
	for (int i = 0; i < lines; ++i) Text(ImGui::GetWindowDrawList(), role, ImVec2(r.min.x, r.min.y + lh * (float)i), color, starts[i], ends[i]);
}

// The body map (DAP_BODY): seven regions on a 140 x 238 grid, in 1080p px. The player faces you, so
// their right arm is on your left.
struct Region { int area; float x, y, w, h, radius; };
const Region kBody[] = {
	{ 1, 51, 0, 38, 38, 19 },     // head
	{ 2, 58, 42, 24, 12, 3 },     // neck
	{ 3, 34, 58, 72, 84, 9 },     // torso
	{ 5, 0, 58, 30, 84, 7 },      // right arm
	{ 4, 110, 58, 30, 84, 7 },    // left arm
	{ 7, 34, 146, 34, 92, 6 },    // right leg
	{ 6, 72, 146, 34, 92, 6 },    // left leg
};
constexpr float kMapW = 140.0f, kMapH = 238.0f;

} // namespace

// -------------------------------------------------------------------------------------------- state

// Open or closed is the panel flag kPickerFlag, so a capture or `mirv_filmmaker ui flag` can open it
// and the shell saves it with the rest of the panel state.
constexpr char kPickerFlag[] = "config.ragdolls.picker";

void Picker::SetOpen(PanelCtx& c, bool open) {
	bool& flag = c.Flag(kPickerFlag, false);
	if (flag != open) { flag = open; c.ui.Touch(); }
	if (open == m_open) return;
	m_open = open;
	if (open && !c.m.ragdolls.catalogLoaded) c.act.Run("mirv_filmmaker deathanim catalog");
	if (open) m_viewStart = ImGui::GetTime();
}

void Picker::Sync(PanelCtx& c) {
	const M& m = c.m.ragdolls;
	const bool want = c.Flag(kPickerFlag, false);
	if (want != m_open) SetOpen(c, want);
	if (m_open) Refresh(m);
}

bool Picker::Filtering() const { return m_fSource || m_fStance || m_fWeapon || m_fArea || m_search[0]; }

void Picker::SetFilter(int& filter, int value) {
	if (filter == value) return;
	filter = value;
	m_top = 0;
}

void Picker::Scroll(int delta) {
	const int n = (int)m_filtered.size();
	const int maxTop = n > 0 ? ((n - 1) / kRows) * kRows : 0;
	m_top = std::clamp(m_top + delta, 0, maxTop);
}

// Rebuilds the filtered list and the per-area counts when the library, a filter or the search changed.
void Picker::Refresh(const M& m) {
	const std::string sig = std::to_string(m.catalogRev) + "|" + (m.catalogLoaded ? "L" : "-") + "|" + std::to_string(m_fSource) + "|"
		+ std::to_string(m_fStance) + "|" + std::to_string(m_fWeapon) + "|" + std::to_string(m_fArea) + "|" + m_search;
	if (sig == m_sig) return;
	m_sig = sig;
	m_filtered.clear();
	m_areaCounts.assign(kAreaCount, 0);
	if (!m.catalog) return;
	const std::string q = Lower(m_search);
	const std::vector<M::Clip>& all = *m.catalog;
	for (int i = 0; i < (int)all.size(); ++i) {
		const M::Clip& c = all[i];
		// A clip passes every filter except the area: the map's counts are "what this area would show".
		if (m_fSource && c.source != kSourceFilter[m_fSource].key) continue;
		if (m_fStance && c.stance != kStanceFilter[m_fStance].key) continue;
		if (m_fWeapon && c.weapon != kWeaponFilter[m_fWeapon].key) continue;
		if (!q.empty() && Lower(c.name.c_str()).find(q) == std::string::npos) continue;
		const int area = AreaIndex(c.area);
		if (area > 0) ++m_areaCounts[area];
		if (m_fArea && area != m_fArea) continue;
		m_filtered.push_back(i);
	}
	if (m_top >= (int)m_filtered.size()) m_top = 0;
}

const M::Clip* Picker::FindClip(const M& m, const std::string& name) const {
	if (!m.catalog || name.empty()) return nullptr;
	for (const M::Clip& c : *m.catalog)
		if (c.name == name) return &c;
	return nullptr;
}

const M::Player* Picker::SelectedPlayer(const M& m) {
	for (const M::Player& p : m.players)
		if (p.key == m_playerKey) return &p;
	// None chosen (or gone): the first player, as the Panorama picker did.
	if (!m.players.empty()) {
		m_playerKey = m.players[0].key;
		return &m.players[0];
	}
	return nullptr;
}

void Picker::SelectClip(const M&, const std::string& name) {
	m_clip = name;
	m_viewStart = ImGui::GetTime();   // a new clip restarts the loop
}

std::string Picker::Note(const M& m) {
	const M::Player* p = SelectedPlayer(m);
	if (!p) return T("Choose a player.");
	if (!p->clip.empty() && p->clip == m_clip) return TF("{0} plays this clip on every death.", p->name.c_str());
	if (!p->clip.empty()) return TF("{0} plays {1}. Stance and weapon rules do not apply.", p->name.c_str(), p->clip.c_str());
	if (m_clip.empty()) return TF("Choose a clip for {0}.", p->name.c_str());
	return TF("{0} uses the automatic pick.", p->name.c_str());
}

// -------------------------------------------------------------------------------------------- list

const char* Picker::ListTitle(PanelCtx& c) {
	const M& m = c.m.ragdolls;
	const int n = (int)m_filtered.size();
	if (!m.catalogLoaded) m_title = T("CLIPS");
	else if (!n) m_title = T("0 CLIPS");
	else {
		char a[16], b[16];
		std::snprintf(a, sizeof(a), "%d", m_top + 1);
		std::snprintf(b, sizeof(b), "%d", std::min(n, m_top + kRows));
		m_title = TN(n, "{1}\xE2\x80\x93{2} OF {0} CLIP", "{1}\xE2\x80\x93{2} OF {0} CLIPS", a, b);
	}
	return m_title.c_str();
}

float Picker::ListActionsWidth() { return S(24.0f) * 2.0f + S(4.0f); }

void Picker::ListActions(PanelCtx&, const Rect& r) {
	const int n = (int)m_filtered.size();
	const float bw = S(24.0f), bh = std::min(r.H(), S(22.0f)), y = r.Center().y - bh * 0.5f;
	const Rect next(r.max.x - bw, y, r.max.x, y + bh);
	const Rect prev(next.min.x - S(4.0f) - bw, y, next.min.x - S(4.0f), y + bh);
	if (IconButton("prev", prev, Icon::ChevronLeft, ButtonKind::Plain, m_top > 0)) Scroll(-kRows);
	if (IconButton("next", next, Icon::ChevronRight, ButtonKind::Plain, m_top + kRows < n)) Scroll(kRows);
}

float Picker::List(PanelCtx& c, const Rect& area, float scroll) {
	const M& m = c.m.ragdolls;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float top = area.min.y - scroll;
	float y = top + S(2.0f);
	const float padX = S(14.0f);
	const int n = (int)m_filtered.size();

	// The page line, or why the list is empty. One line either way, so the rows never move.
	{
		const Rect line(area.min.x + padX, y, area.max.x - padX, y + S(22.0f));
		if (n) {
			TextIn(dl, FontRole::Small, line, Ink::Faint, TF("Page {0} / {1}", m_top / kRows + 1, (n + kRows - 1) / kRows), 0.0f);
			y = line.max.y;
		} else {
			const char* why = !m.catalogLoaded ? T("Loading clips\xE2\x80\xA6")
				: TF("No clips match these filters. Clear filters to see all {0}.", m.catalog ? (int)m.catalog->size() : 0);
			const Rect wrap(line.min.x, line.min.y + S(4.0f), line.max.x, line.min.y + S(60.0f));
			FixedText(wrap, FontRole::Small, why, Ink::Muted, 3);
			y = wrap.max.y;
		}
	}

	const float rowH = S(Metric::ListRowH);
	for (int k = 0; k < kRows; ++k) {
		const int fi = m_top + k;
		if (fi >= n || !m.catalog) { y += rowH; continue; }
		const M::Clip& clip = (*m.catalog)[m_filtered[fi]];
		const std::string tags = Tags(clip);
		const char* dur = Fmt("%ss", Seconds(clip));
		ListRowSpec spec;
		spec.name = clip.name.c_str(); // long clip names wrap in the row, which grows for them
		spec.meta = tags.c_str();
		spec.trailing = dur;
		spec.selected = clip.name == m_clip;
		spec.marker = ListRowSpec::Marker::None;
		const float h = std::max(rowH, ListRowHeight(spec, area.W()));
		const Rect r(area.min.x, y, area.max.x, y + h);
		y += h;
		ImGui::PushID(k);
		if (ListRow("clip", r, spec)) SelectClip(m, clip.name);
		ImGui::PopID();
	}
	y += S(8.0f);
	return y - top;
}

// -------------------------------------------------------------------------------------------- head

void Picker::Head(PanelCtx& c, InspectorHead& h) {
	// The title is the player being set up (short, never cut); the clip's full name and what it is are
	// in the preview card right under the head, where they can wrap.
	const M& m = c.m.ragdolls;
	const M::Player* p = SelectedPlayer(m);
	m_headTitle = p ? p->name : std::string(T("Choose a player."));
	m_headSummary.clear();
	h.caption = T("PER-PLAYER DEATH ANIMATIONS");
	h.title = m_headTitle.c_str();
	h.titleNote = nullptr;
	h.summary = nullptr;
}

float Picker::HeadActionsWidth() { return ButtonWidth(T("Close")); }

void Picker::HeadActions(PanelCtx& c, const Rect& r) {
	const float h = S(Surf().controlH), y = r.Center().y - h * 0.5f;
	const float w = ButtonWidth(T("Close"));
	if (Button("close", Rect(r.max.x - w, y, r.max.x, y + h), T("Close"), ButtonKind::Quiet)) SetOpen(c, false);
}

// -------------------------------------------------------------------------------------------- inspector

// Where the 3D preview was: the clip's name, what it is, and the loop line along the bottom edge.
void Picker::PreviewCard(PanelCtx& c, Column& col) {
	const M& m = c.m.ragdolls;
	const M::Clip* clip = FindClip(m, m_clip);
	// The name (it wraps at '_' when long) with the length beside it, then what the clip is. The card
	// keeps its 92 px unless the text needs more, so nothing runs into the loop bar.
	const float w = col.Right() - col.Left() - S(24.0f);
	const std::string lenStr = clip ? std::string(Seconds(*clip)) + " s" : std::string();
	const float lw = clip ? TextSize(FontRole::NumSmall, lenStr.c_str()).x : 0.0f;
	const std::string meta = clip ? Meta(*clip, false) : std::string();
	const char *ns[3], *ne[3], *ms[4], *me[4];
	const int nn = clip ? WrapLines(FontRole::BodyBold, clip->name.c_str(), w - lw - S(10.0f), ns, ne, 3) : 0;
	const int mn = clip ? WrapLines(FontRole::Small, meta.c_str(), w, ms, me, 4) : 0;
	const float nameLH = TextSize(FontRole::BodyBold, "Ag").y, metaLH = TextSize(FontRole::Small, "Ag").y * 1.2f;
	const float need = S(10.0f) + nameLH * (float)nn + S(8.0f) + metaLH * (float)mn + S(14.0f);
	const Rect r = col.Take(std::max(92.0f, need / Scale()));
	col.Gap(Metric::RowGap + 4.0f);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Surface& s = Surf();
	const float rad = S(s.controlRadius);
	dl->AddRectFilled(r.min, r.max, s.field, rad);
	dl->AddRect(r.min, r.max, s.fieldLine, rad, 0, 1.0f);
	// The loop bar runs along the bottom edge inside the border, clear of the rounded corners.
	const Rect bar(r.min.x + rad, r.max.y - S(4.0f), r.max.x - rad, r.max.y - S(1.0f));
	dl->AddRectFilled(bar.min, bar.max, Wash(0x14), bar.H() * 0.5f);
	if (!clip) {
		TextIn(dl, FontRole::Small, Rect(r.min.x, r.min.y, r.max.x, bar.min.y), Ink::Faint,
			m.catalogLoaded || m_clip.empty() ? T("Select a clip to preview it") : T("Loading clips\xE2\x80\xA6"), 0.5f);
		return;
	}
	const float x = r.min.x + S(12.0f);
	const double len = clip->Seconds();
	float y = r.min.y + S(10.0f);
	for (int i = 0; i < nn; ++i) Text(dl, FontRole::BodyBold, ImVec2(x, y + nameLH * (float)i), Ink::Strong, ns[i], ne[i]);
	TextIn(dl, FontRole::NumSmall, Rect(r.max.x - S(12.0f) - lw, y, r.max.x - S(12.0f), y + nameLH), Ink::Muted, lenStr.c_str(), 1.0f);
	y += nameLH * (float)nn + S(8.0f);
	for (int i = 0; i < mn; ++i) Text(dl, FontRole::Small, ImVec2(x, y + metaLH * (float)i), Ink::Muted, ms[i], me[i]);

	// The loop: how far through clip + hold the preview is.
	const double cycle = len + kLoopHold;
	double t = ImGui::GetTime() - m_viewStart;
	const double frac = cycle > 0.0 ? std::fmod(std::max(0.0, t), cycle) / cycle : 0.0;
	dl->AddRectFilled(bar.min, ImVec2(bar.min.x + bar.W() * (float)frac, bar.max.y), Acc().base, bar.H() * 0.5f);
}

// ASSIGN TO: T on the left, CT on the right, never interleaved; the note, ASSIGN and USE AUTOMATIC PICK.
void Picker::PlayersGroup(PanelCtx& c, Column& col) {
	const M& m = c.m.ragdolls;
	const M::Player* sel = SelectedPlayer(m);
	if (!Group(c, col, "config.ragdolls.picker.assign", T("ASSIGN TO"), true, sel ? sel->name.c_str() : nullptr)) return;

	std::vector<const M::Player*> teams[2];
	for (const M::Player& p : m.players) teams[p.team == 2 ? 0 : 1].push_back(&p);

	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float gap = S(6.0f), cellH = S(22.0f), cellGap = S(2.0f), capH = S(14.0f);
	// Five rows a side at least, so the block does not jump while players join; more when a team has more.
	const int rows = std::max(kTeamRows, (int)std::max(teams[0].size(), teams[1].size()));
	const Rect block = col.Take(14.0f + (22.0f + 2.0f) * (float)rows);
	col.Gap(4.0f);
	const float colW = (block.W() - gap) * 0.5f;
	if (m.players.empty()) {
		FixedText(Rect(block.min.x, block.min.y + S(2.0f), block.max.x, block.max.y), FontRole::Small,
			T("Players appear here once the demo is playing."), Ink::Faint, 2);
	} else {
		static const char* const caps[2] = { "T", "CT" };
		for (int t = 0; t < 2; ++t) {
			const float x0 = block.min.x + (colW + gap) * (float)t;
			const ImU32 teamInk = Tone::Team(t == 0 ? 2 : 3);
			Caption(dl, ImVec2(x0 + S(2.0f), block.min.y + (capH - TextSize(FontRole::Tiny, "A").y) * 0.5f), teamInk, T(caps[t]), 1.4f, FontRole::Tiny);
			for (int i = 0; i < (int)teams[t].size(); ++i) {
				const M::Player& p = *teams[t][i];
				const float y0 = block.min.y + capH + (cellH + cellGap) * (float)i;
				const Rect cell(x0, y0, x0 + colW, y0 + cellH);
				const bool on = p.key == m_playerKey;
				bool hot = false;
				ImGui::PushID(t * 64 + i);
				if (Press("player", cell, true, &hot)) {
					m_playerKey = p.key;
					if (!p.clip.empty()) SelectClip(m, p.clip);
				}
				ImGui::PopID();
				Tooltip(p.name.c_str());
				const float rad = S(3.0f);
				dl->AddRectFilled(cell.min, cell.max, on ? Acc().tint : (hot ? Wash(0x10) : Wash(0x06)), rad);
				if (on) dl->AddRect(cell.min, cell.max, Fade(Acc().base, 0.5f), rad, 0, 1.0f);
				dl->AddRectFilled(cell.min, ImVec2(cell.min.x + S(3.0f), cell.max.y), on ? Acc().base : Fade(teamInk, 0.4f), rad,
					ImDrawFlags_RoundCornersLeft);
				const float dotW = p.clip.empty() ? 0.0f : S(19.0f);
				char name[96];
				const float nx = cell.min.x + S(9.0f), room = cell.max.x - S(6.0f) - dotW - nx;
				// A long name steps down a size before anything is cut; the tooltip always has it whole.
				const FontRole role = TextSize(FontRole::BodyStrong, p.name.c_str()).x <= room ? FontRole::BodyStrong : FontRole::SmallStrong;
				TextIn(dl, role, Rect(nx, cell.min.y, cell.max.x - S(6.0f) - dotW, cell.max.y), on ? Ink::Strong : Ink::Body,
					Ellipsize(role, p.name.c_str(), room, name, sizeof(name)), 0.0f);
				if (!p.clip.empty()) {
					const ImVec2 dc(cell.max.x - S(10.0f), cell.Center().y);
					dl->AddRectFilled(ImVec2(dc.x - S(3.0f), dc.y - S(3.0f)), ImVec2(dc.x + S(3.0f), dc.y + S(3.0f)), Acc().base, S(1.0f));
				}
			}
		}
	}

	// The note: as many lines as it needs (a translation may wrap), with tight gaps.
	{
		const std::string text = Note(m);
		const char *st[4], *en[4];
		const int lines = std::max(1, WrapLines(FontRole::Small, text.c_str(), col.Right() - col.Left(), st, en, 4));
		const float lh = TextSize(FontRole::Small, "Ag").y * 1.25f;
		const Rect note = col.Take(lh * (float)lines / Scale());
		col.Gap(4.0f);
		FixedText(note, FontRole::Small, text.c_str(), Ink::Muted, lines);
	}

	// Assign to <name>: the picker's one solid action, disabled when there is nothing to do.
	{
		const Rect row = col.Row(30.0f);
		const bool can = sel && !m_clip.empty() && sel->clip != m_clip;
		std::string label = T("Assign");
		if (sel && !m_clip.empty()) {
			const float base = ButtonWidth(TF("Assign to {0}", ""));
			char name[96];
			label = TF("Assign to {0}", Ellipsize(FontRole::SmallStrong, sel->name.c_str(), std::max(S(30.0f), row.W() - base - S(4.0f)), name, sizeof(name)));
		}
		if (Button("assign", row, label.c_str(), ButtonKind::Primary, can))
			c.act.Run("mirv_filmmaker deathanim player %s %s", sel->key.c_str(), m_clip.c_str());
	}
	{
		const Rect row = col.Row(Surf().controlH);
		if (Button("auto", row, T("Use the automatic pick"), ButtonKind::Plain, sel && !sel->clip.empty()))
			c.act.Run("mirv_filmmaker deathanim player %s auto", sel->key.c_str());
	}
}

// HIT AREA: the body map and the cause chips, each with the clips it would show under the other filters.
void Picker::AreaGroup(PanelCtx& c, Column& col) {
	if (!Group(c, col, "config.ragdolls.picker.area", T("HIT AREA"), true, T(kAreas[m_fArea].label))) return;
	const M& m = c.m.ragdolls;
	const bool loaded = m.catalog != nullptr;
	ImDrawList* dl = ImGui::GetWindowDrawList();

	// One box: the figure on the left at a bit over half its old size, the causes that are not a place on
	// the body in a column of chips to its right, the area line under both. Same field, line and radius.
	constexpr float k = 0.6f;   // the figure's scale against its 140 x 238 drawing
	const float figH = kMapH * k;
	const Rect box = col.Take(8.0f + figH + 6.0f + 18.0f + 4.0f);
	col.Gap(Metric::RowGap + 2.0f);
	const float boxRad = S(Surf().controlRadius);
	dl->AddRectFilled(box.min, box.max, Surf().field, boxRad);
	dl->AddRect(box.min, box.max, Surf().fieldLine, boxRad, 0, 1.0f);
	const float tagW = S(10.0f), tagGap = S(4.0f);
	const float mapX = box.min.x + S(8.0f) + tagW + tagGap, mapY = box.min.y + S(8.0f);
	// The side tags sit level with the arms they name, not halfway down the legs.
	const float armY0 = mapY + S(58.0f * k), armY1 = mapY + S(142.0f * k);
	TextIn(dl, FontRole::Tiny, Rect(mapX - tagGap - tagW, armY0, mapX - tagGap, armY1), Ink::Faint, T("R"), 0.5f);
	TextIn(dl, FontRole::Tiny, Rect(mapX + S(kMapW * k) + tagGap, armY0, mapX + S(kMapW * k) + tagGap + tagW, armY1), Ink::Faint, T("L"), 0.5f);
	for (const Region& g : kBody) {
		const Rect r = Rect::XYWH(mapX + S(g.x * k), mapY + S(g.y * k), S(g.w * k), S(g.h * k));
		const bool on = m_fArea == g.area;
		bool hot = false;
		ImGui::PushID(g.area);
		if (Press("region", r, true, &hot)) SetFilter(m_fArea, on ? 0 : g.area);
		ImGui::PopID();
		const int n = loaded ? m_areaCounts[g.area] : 0;
		if (hot) Tooltip(TN(n, "{1} \xC2\xB7 {0} clip", "{1} \xC2\xB7 {0} clips", T(kAreas[g.area].label)));
		const float rad = std::min(S(g.radius * k), r.H() * 0.5f);
		dl->AddRectFilled(r.min, r.max, on ? Fade(Acc().base, 0.33f) : (hot ? Wash(0x16) : Wash(0x0a)), rad);
		dl->AddRect(r.min, r.max, (on || hot) ? Acc().base : Wash(0x1f), rad, 0, 1.0f);
		// The count shows where it fits; the tooltip always has it.
		const char* count = Fmt("%d", n);
		if (loaded && r.H() >= TextSize(FontRole::NumSmall, "8").y && r.W() >= TextSize(FontRole::NumSmall, count).x + S(2.0f))
			TextIn(dl, FontRole::NumSmall, r, on ? Ink::Strong : Ink::Muted, count, 0.5f);
	}
	{
		const char* area = T(kAreas[m_fArea].label);
		const char* hint = T("\xC2\xB7 player facing you");
		const float aw = TextSize(FontRole::SmallStrong, area).x, hw = TextSize(FontRole::Small, hint).x;
		const float lineY = mapY + S(figH) + S(6.0f);
		const float x0 = box.min.x + S(10.0f);
		TextIn(dl, FontRole::SmallStrong, Rect(x0, lineY, x0 + aw, lineY + S(18.0f)), m_fArea ? Acc().base : Ink::Soft, area, 0.0f);
		TextIn(dl, FontRole::Small, Rect(x0 + aw + S(6.0f), lineY, x0 + aw + S(6.0f) + hw, lineY + S(18.0f)), Ink::Faint, hint, 0.0f);
	}

	// The causes that are not a place on the body: chips with their counts, flowing in the room right
	// of the figure. When that room is too narrow for the widest chip (a long translation), they go
	// under the box instead, as a wrapping row.
	{
		const float chipH = S(22.0f), gapX = S(4.0f), gapY = S(4.0f);
		float widths[kAreaCount] = {};
		float widest = 0.0f;
		for (int i = kFirstCause; i < kAreaCount; ++i) {
			widths[i] = TextSize(FontRole::SmallStrong, T(kAreas[i].label)).x + S(8.0f) * 2.0f
				+ (loaded ? TextSize(FontRole::NumSmall, Fmt("%d", m_areaCounts[i])).x + S(5.0f) : 0.0f);
			widest = std::max(widest, widths[i]);
		}
		Rect block(mapX + S(kMapW * k) + tagGap + tagW + S(12.0f), mapY, box.max.x - S(8.0f), mapY + S(figH));
		auto rowsFor = [&](float avail) {
			int lines = 1;
			float x = 0.0f;
			for (int i = kFirstCause; i < kAreaCount; ++i) {
				if (x > 0.0f && x + widths[i] > avail) { ++lines; x = 0.0f; }
				x += widths[i] + gapX;
			}
			return lines;
		};
		const bool beside = block.W() >= widest && (chipH + gapY) * (float)rowsFor(block.W()) - gapY <= block.H();
		if (!beside) {
			const float avail = col.Right() - col.Left();
			block = col.Take(((22.0f + 4.0f) * (float)rowsFor(avail)) - 4.0f);
			col.Gap(Metric::RowGap + 2.0f);
		}
		float x = block.min.x;
		float y = block.min.y;
		for (int i = kFirstCause; i < kAreaCount; ++i) {
			if (x > block.min.x && x + widths[i] > block.max.x) { x = block.min.x; y += chipH + gapY; }
			const Rect r(x, y, x + widths[i], y + chipH);
			x += widths[i] + gapX;
			const bool on = m_fArea == i;
			bool hot = false;
			ImGui::PushID(i);
			if (Press("cause", r, true, &hot)) SetFilter(m_fArea, on ? 0 : i);
			ImGui::PopID();
			const float rad = S(3.0f);
			dl->AddRectFilled(r.min, r.max, on ? Acc().tint : (hot ? Wash(0x12) : Wash(0x08)), rad);
			dl->AddRect(r.min, r.max, on ? Fade(Acc().base, 0.5f) : Wash(hot ? 0x40 : 0x1a), rad, 0, 1.0f);
			const char* label = T(kAreas[i].label);
			const float lx = r.min.x + S(8.0f);
			const float lw = TextSize(FontRole::SmallStrong, label).x;
			TextIn(dl, FontRole::SmallStrong, Rect(lx, r.min.y, lx + lw, r.max.y), (on || hot) ? Ink::Strong : Ink::Body, label, 0.0f);
			if (loaded)
				TextIn(dl, FontRole::NumSmall, Rect(lx + lw + S(5.0f), r.min.y, r.max.x, r.max.y), Ink::Faint, Fmt("%d", m_areaCounts[i]), 0.0f);
		}
	}
}

// Source and stance: stacked pick-one strips with small captions, and the name search.
void Picker::FilterGroup(PanelCtx& c, Column& col) {
	std::string summary;
	auto add = [&](int v, const Choice* table) {
		if (!v) return;
		if (!summary.empty()) summary += kDot;
		summary += T(table[v].label);
	};
	add(m_fSource, kSourceFilter);
	add(m_fStance, kStanceFilter);
	if (summary.empty()) summary = T("All");
	if (!Group(c, col, "config.ragdolls.picker.filter", T("Filter"), true, summary.c_str())) return;

	auto strip = [&](const char* id, const char* caption, const Choice* table, int n, int& value) {
		RenderParts::SubCaption(col, caption);
		const char* labels[8];
		for (int i = 0; i < n; ++i) labels[i] = T(table[i].label);
		int v = value;
		if (RenderParts::ChoiceRow(id, col, "", labels, n, v)) SetFilter(value, v);
	};
	strip("source", T("SOURCE"), kSourceFilter, kSourceCount, m_fSource);
	// No weapon strip: the owner asked for it gone (stance stays). m_fWeapon stays 0, so it filters nothing.
	strip("stance", T("STANCE"), kStanceFilter, kStanceCount, m_fStance);
	col.Gap(4.0f);
	// The name search, and CLEAR beside it: it puts every filter back (the hit area too), disabled, not
	// hidden, while nothing is filtered. It used to sit inside the body map's box, on top of the figure.
	const Rect row = col.Row(32.0f);
	const float cw = ButtonWidth(T("Clear"));
	if (SearchField("search", Rect(row.min.x, row.min.y, row.max.x - cw - S(6.0f), row.max.y), m_search, (int)sizeof(m_search), T("Search"), nullptr))
		m_top = 0;
	if (Button("clear", Rect(row.max.x - cw, row.min.y, row.max.x, row.max.y), T("Clear"), ButtonKind::Plain, Filtering())) {
		m_fSource = m_fStance = m_fWeapon = m_fArea = 0;
		m_search[0] = 0;
		m_top = 0;
	}
}

void Picker::Inspector(PanelCtx& c, Column& col) {
	// No clip card or loop bar at the top (the owner asked for them gone): the clip's name is the list
	// row and the status line, and the preview is the floating one over the game.
	PlayersGroup(c, col);
	AreaGroup(c, col);
	FilterGroup(c, col);
}

void Picker::Status(PanelCtx& c, StatusLine& s) {
	const M& m = c.m.ragdolls;
	const M::Player* p = SelectedPlayer(m);
	s.mode = T("PER-PLAYER DEATH ANIMATIONS");
	s.badge = nullptr;
	m_headline = p ? p->name : std::string(T("Choose a player."));
	s.headline = m_headline.c_str();
	s.headlineNote = nullptr;
	// The status card is a fixed width and does not wrap: the clip's name, not the note's sentence.
	m_detail = m_clip;
	s.detail = m_detail.empty() ? nullptr : m_detail.c_str();
}

} // namespace Rag
} // namespace Ui
} // namespace Filmmaker
