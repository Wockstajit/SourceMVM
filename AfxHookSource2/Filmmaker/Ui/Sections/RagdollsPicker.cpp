// Config › Ragdolls › per-player death animations: the picker the death animations card opens. The
// section's list holds the clips, a page of ten at a time, each with the player in a pose of the fall. The
// inspector holds the preview, the players to assign the clip to (T on the left, CT on the right) with
// ASSIGN and USE AUTOMATIC PICK, the body map with its list and the causes (HIT AREA), and the source and
// stance filters. Console lines: `deathanim catalog` when the library is missing, `deathanim player <key>
// <clip|auto>`.
//
// The preview is the chosen player's own model playing the clip (UiModelStage.h): the row under the mouse,
// else the chosen clip. The body map is drawn (UiFigure.h).
//
// LAYOUT IS FIXED: the page is always ten rows tall, the team columns always five cells, so nothing
// under the pointer moves when a value changes.

#include "RagdollsUi.h"

#include "../UiFigure.h"
#include "../UiModelStage.h"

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

// The filters' values: the catalog's own words, and how each is shown. Index 0 is All.
struct Choice { const char* key; const char* label; };

const Choice kAreas[] = { { "All", TX("All areas") }, { "head", TX("Head") }, { "neck", TX("Neck") }, { "torso", TX("Torso") },
	{ "leftarm", TX("Left arm") }, { "rightarm", TX("Right arm") }, { "leftleg", TX("Left leg") }, { "rightleg", TX("Right leg") },
	{ "explosion", TX("Explosion") }, { "fire", TX("Fire") }, { "melee", TX("Melee") }, { "generic", TX("Any hit") }, { "manual", TX("Hand-picked") } };
constexpr int kAreaCount = (int)(sizeof(kAreas) / sizeof(kAreas[0]));
constexpr int kFirstCause = 8;     // explosion..manual: the causes that are not a place on the body
constexpr int kAnyHit = 11, kHandPicked = 12;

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

const char* Seconds(const M::Clip& c) { return Fmt("%.2f", c.Seconds()); }

// The card line of a clip: stance, area, side, and the weapon when it is not universal.
std::string Tags(const M::Clip& c) {
	std::string s = std::string(StanceName(c.stance)) + kDot + AreaName(c.area) + kDot + FromName(c.side);
	if (c.weapon != "any") s += std::string(kDot) + WeaponName(c.weapon);
	return s;
}

// The clip on the player it is for.
StageClip OnStage(const M::Clip& clip, const M::Player* player) {
	StageClip s;
	s.library = ClipLibrary::Death;
	s.id = s.name = clip.name.c_str();
	s.duration = clip.Seconds();
	if (player) s.model = player->model.c_str();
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

// The first areas are the figure's parts, in the figure's order.
static_assert((int)FigurePart::Head == 1 && (int)FigurePart::Count == kFirstCause, "kAreas lists the body parts first, in FigurePart's order");

// One line of the hit area lists: a name, and how many clips it would show at the right.
void AreaRow(ImDrawList* dl, const Rect& r, const char* label, int count, bool on, bool hot) {
	const float rad = S(3.0f);
	if (on) dl->AddRectFilled(r.min, r.max, Acc().tint, rad);
	else if (hot) dl->AddRectFilled(r.min, r.max, Wash(0x10), rad);
	if (on) dl->AddRectFilled(r.min, ImVec2(r.min.x + S(3.0f), r.max.y), Acc().base, rad, ImDrawFlags_RoundCornersLeft);
	const Rect t = r.Inset(S(10.0f), 0.0f);
	const char* num = count < 0 ? "" : Fmt("%d", count);
	const float nw = TextSize(FontRole::NumSmall, num).x;
	char cut[96];
	const bool none = count == 0;
	TextIn(dl, FontRole::Body, t, on || hot ? Ink::Strong : (none ? Ink::Faint : Ink::Body),
		Ellipsize(FontRole::Body, label, t.W() - nw - S(6.0f), cut, sizeof(cut)), 0.0f);
	TextIn(dl, FontRole::NumSmall, t, on ? Ink::Strong : (none ? Ink::Faint : Ink::Muted), num, 1.0f);
}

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
}

void Picker::Sync(PanelCtx& c) {
	const M& m = c.m.ragdolls;
	const bool want = c.Flag(kPickerFlag, false);
	if (want != m_open) SetOpen(c, want);
	if (m_open) Refresh(m);
}

void Picker::ClearFilters() {
	m_fSource = m_fStance = m_fWeapon = m_fArea = 0;
	m_search[0] = 0;
	m_top = 0;
}

bool Picker::Escape(PanelCtx& c) {
	if (m_search[0]) {
		m_search[0] = 0;
		m_top = 0;
		return true;
	}
	SetOpen(c, false);
	return true;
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
	const float bw = S(24.0f), bh = std::min(r.H(), S(24.0f)), y = r.Center().y - bh * 0.5f;
	const Rect next(r.max.x - bw, y, r.max.x, y + bh);
	const Rect prev(next.min.x - S(4.0f) - bw, y, next.min.x - S(4.0f), y + bh);
	if (IconButton("prev", prev, Icon::ChevronLeft, ButtonKind::Plain, m_top > 0)) Scroll(-kRows);
	if (IconButton("next", next, Icon::ChevronRight, ButtonKind::Plain, m_top + kRows < n)) Scroll(kRows);
}

float Picker::List(PanelCtx& c, const Rect& area, float scroll) {
	const M& m = c.m.ragdolls;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float top = area.min.y - scroll;
	float y = top + S(6.0f);
	const float padX = S(14.0f);
	const int n = (int)m_filtered.size();

	// Always-visible search bar (+ Clear when filtering) right above the clip list so search-and-assign
	// needs zero tab switches back and forth to the Filter tab.
	{
		const float sh = S(30.0f);
		const bool filt = Filtering();
		const float cw = filt ? ButtonWidth(T("Clear")) : 0.0f;
		const float cGap = filt ? S(6.0f) : 0.0f;
		const Rect sr(area.min.x + padX, y, area.max.x - padX - cw - cGap, y + sh);
		if (SearchField("listsearch", sr, m_search, (int)sizeof(m_search), T("Search"), nullptr)) m_top = 0;
		if (filt && Button("listclear", Rect(sr.max.x + cGap, y, area.max.x - padX, y + sh), T("Clear"), ButtonKind::Plain))
			ClearFilters();
		y += sh + S(4.0f);
	}

	// The page line, or actionable empty/loading/error state.
	{
		const Rect line(area.min.x + padX, y, area.max.x - padX, y + S(22.0f));
		if (n) {
			TextIn(dl, FontRole::Small, line, Ink::Faint, TF("Page {0} / {1}", m_top / kRows + 1, (n + kRows - 1) / kRows), 0.0f);
			y = line.max.y;
		} else {
			const bool missingPack = m.catalogLoaded && (!m.catalog || m.catalog->empty());
			const char* why = !m.catalogLoaded ? T("Loading clips\xE2\x80\xA6")
				: missingPack ? TF("No clips for this source: {0}", m.daStatus.empty() ? "?" : m.daStatus.c_str())
				: TF("No clips match these filters. Clear filters to see all {0}.", (int)m.catalog->size());
			const Rect wrap(line.min.x, line.min.y + S(4.0f), line.max.x, line.min.y + S(58.0f));
			FixedText(wrap, FontRole::Small, why, missingPack ? Ink::Warn : Ink::Muted, 3);
			y = wrap.max.y;
			if (!missingPack && m.catalogLoaded && Filtering()) {
				const float bw = ButtonWidth(T("Clear")), bh = S(Surf().controlH);
				if (Button("emptyclear", Rect(line.min.x, y + S(2.0f), line.min.x + bw, y + S(2.0f) + bh), T("Clear"), ButtonKind::Plain))
					ClearFilters();
				y += bh + S(10.0f);
			}
		}
	}

	const float rowH = S(Metric::ListRowH);
	const double now = ImGui::GetTime();
	m_hover.clear();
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
		spec.thumbW = ModelThumbW();
		const float h = std::max(rowH, ListRowHeight(spec, area.W()));
		const Rect r(area.min.x, y, area.max.x, y + h);
		y += h;
		ImGui::PushID(k);
		if (ListRow("clip", r, spec)) {
			const bool dbl = m_lastClick == clip.name && (now - m_lastClickAt) <= 0.45;
			m_clip = clip.name;
			if (dbl) {
				m_lastClick.clear();
				if (const M::Player* sel = SelectedPlayer(m))
					c.act.Run("mirv_filmmaker deathanim player %s %s", sel->key.c_str(), m_clip.c_str());
			} else {
				m_lastClick = clip.name;
				m_lastClickAt = now;
			}
		}
		const bool hot = ImGui::IsItemHovered();
		if (hot) m_hover = clip.name;
		ModelThumb(r, OnStage(clip, SelectedPlayer(m)), hot || spec.selected);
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

// The fall itself: the row under the mouse, else the chosen clip, else the first of the page.
void Picker::PreviewCard(PanelCtx& c, Column& col) {
	const M& m = c.m.ragdolls;
	const M::Clip* clip = FindClip(m, m_hover);
	if (!clip) clip = FindClip(m, m_clip);
	if (!clip && m.catalog && m_top < (int)m_filtered.size()) clip = &(*m.catalog)[m_filtered[m_top]];
	StageClip s;
	std::string meta;
	if (clip) {
		s = OnStage(*clip, SelectedPlayer(m));
		meta = std::string(Seconds(*clip)) + " s" + kDot + Tags(*clip);
		s.meta = meta.c_str();
	}
	s.empty = m.catalogLoaded ? T("Select a clip to preview it") : T("Loading clips\xE2\x80\xA6");
	ModelStageCard("preview", col, s, 195.0f);
}

// ASSIGN TO: T on the left, CT on the right, never interleaved; the note, ASSIGN and USE AUTOMATIC PICK.
void Picker::PlayersGroup(PanelCtx& c, Column& col) {
	const M& m = c.m.ragdolls;
	const M::Player* sel = SelectedPlayer(m);
	if (!Group(c, col, "config.ragdolls.picker.assign", T("ASSIGN TO"), true, sel ? sel->name.c_str() : nullptr)) return;

	if (!m.daOn) {
		if (NoticeBanner("pickerda", col, NoticeTone::Warn, T("Off \xC2\xB7 needs Death animations"),
				T("Dying players play a death animation before they go limp. Nervous system needs this on."),
				T("Death animations"), ButtonKind::Plain))
			c.act.Run("mirv_filmmaker deathanim on");
	}

	std::vector<const M::Player*> teams[2];
	for (const M::Player& p : m.players) teams[p.team == 2 ? 0 : 1].push_back(&p);

	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float gap = S(6.0f), cellH = S(26.0f), cellGap = S(2.0f), capH = S(14.0f);
	// Five rows a side at least, so the block does not jump while players join; more when a team has more.
	const int rows = std::max(kTeamRows, (int)std::max(teams[0].size(), teams[1].size()));
	const Rect block = col.Take(14.0f + (26.0f + 2.0f) * (float)rows);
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
					if (!p.clip.empty()) m_clip = p.clip;
				}
				ImGui::PopID();
				Tooltip(p.clip.empty() ? p.name.c_str() : Fmt("%s \xC2\xB7 %s", p.name.c_str(), p.clip.c_str()));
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
	if (m.daAssigned > 1) {
		const Rect row = col.Row(Surf().controlH);
		if (Button("autoall", row, Fmt("%s (%d)", T("Clear all"), m.daAssigned), ButtonKind::Quiet)) {
			for (const M::Player& pl : m.players)
				if (!pl.clip.empty()) c.act.Run("mirv_filmmaker deathanim player %s auto", pl.key.c_str());
		}
	}
}

// HIT AREA: the body map and its list, and the causes, each with the clips it would show under the other
// filters.
void Picker::AreaGroup(PanelCtx& c, Column& col) {
	if (!Group(c, col, "config.ragdolls.picker.area", T("HIT AREA"), true, T(kAreas[m_fArea].label))) return;
	const M& m = c.m.ragdolls;
	const bool loaded = m.catalog != nullptr;
	ImDrawList* dl = ImGui::GetWindowDrawList();

	const bool hasCounts = loaded && (int)m_areaCounts.size() >= kAreaCount;
	int total = 0;
	if (hasCounts)
		for (int i = 1; i < kAreaCount; ++i) total += m_areaCounts[i];
	const auto count = [&](int i) { return !hasCounts ? -1 : i ? m_areaCounts[i] : total; };

	// The person on the left and the same places by name on the right. Pointing at either lights both, so
	// the neck is as easy to pick as the chest and nobody has to work out whose left is left.
	constexpr float kLine = 26.0f;
	const Rect box = col.Take(kLine * (float)kFirstCause);
	col.Gap(Metric::RowGap + 2.0f);
	const Rect stage(box.min.x, box.min.y, box.min.x + std::floor(box.W() * 0.42f), box.max.y);
	const float listX = stage.max.x + S(8.0f);
	const auto lineRect = [&](int i) { return Rect::XYWH(listX, box.min.y + S(kLine) * (float)i, box.max.x - listX, S(kLine) - S(2.0f)); };

	int hot = -1;
	for (int i = 0; i < kFirstCause; ++i) {
		bool over = false;
		ImGui::PushID(i);
		if (Press("area", lineRect(i), true, &over)) SetFilter(m_fArea, i);
		ImGui::PopID();
		if (over) hot = i;
	}
	FigureLook look;
	const FigurePose pose = Figure::Standing();
	const Figure::Camera cam = FigureCamera(stage.Inset(0.0f, S(6.0f)), look, 78.0f);
	{
		bool over = false;
		const bool pressed = Press("body", stage, true, &over);
		if (over) {
			const ImVec2 at = ImGui::GetIO().MousePos;
			const int part = (int)Figure::HitPart(pose, cam, at.x, at.y, S(7.0f));
			if (part) {
				hot = part;
				ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
				if (pressed) SetFilter(m_fArea, m_fArea == part ? 0 : part);
			}
		}
	}

	const float boxRad = S(Surf().controlRadius);
	dl->AddRectFilled(stage.min, stage.max, Surf().field, boxRad);
	dl->AddRect(stage.min, stage.max, Surf().fieldLine, boxRad, 0, 1.0f);
	look.selected = m_fArea < kFirstCause ? (FigurePart)m_fArea : FigurePart::None;
	look.hovered = hot > 0 ? (FigurePart)hot : FigurePart::None;
	look.allSelected = m_fArea == 0;
	DrawFigure(dl, stage.Inset(1.0f), pose, cam, look);
	for (int i = 0; i < kFirstCause; ++i) AreaRow(dl, lineRect(i), T(kAreas[i].label), count(i), m_fArea == i, hot == i);

	// Deaths filed by what did it, not by where it landed: the same lines, two to a row.
	RenderParts::SubCaption(col, T("OTHER CAUSES"));
	const int causes = kAreaCount - kFirstCause, lines = (causes + 1) / 2;
	const Rect grid = col.Take(kLine * (float)lines);
	col.Gap(Metric::RowGap + 2.0f);
	const float gap = S(8.0f), cellW = (grid.W() - gap) * 0.5f;
	for (int i = kFirstCause; i < kAreaCount; ++i) {
		const int k = i - kFirstCause;
		const Rect r = Rect::XYWH(grid.min.x + (cellW + gap) * (float)(k % 2), grid.min.y + S(kLine) * (float)(k / 2), cellW, S(kLine) - S(2.0f));
		bool over = false;
		ImGui::PushID(i);
		if (Press("cause", r, true, &over)) SetFilter(m_fArea, m_fArea == i ? 0 : i);
		ImGui::PopID();
		if (i == kAnyHit) Tooltip(T("Deaths that fit a hit anywhere on the body."));
		if (i == kHandPicked) Tooltip(T("These start on the ground or in the air, so they only play when you assign them to a player."));
		AreaRow(dl, r, T(kAreas[i].label), count(i), m_fArea == i, over);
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
	if (m_fArea) {
		if (!summary.empty()) summary += kDot;
		summary += T(kAreas[m_fArea].label);
	}
	if (m_search[0]) {
		if (!summary.empty()) summary += kDot;
		summary += m_search;
	}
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
	if (Button("clear", Rect(row.max.x - cw, row.min.y, row.max.x, row.max.y), T("Clear"), ButtonKind::Plain, Filtering()))
		ClearFilters();
}

void Picker::Inspector(PanelCtx& c, Column& col) {
	PreviewCard(c, col);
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
