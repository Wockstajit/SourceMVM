// Config › Bots › Actors and animations: the actor animation picker (the card's second half; the actor
// tools above it are BotsCards.cpp's ActorsCard): the playing clip and its Stop, the preview, Play on me /
// Stop / Place where looking / Assign to bot, Blend with CS walk and Loop, the search, the Category and
// Character filters, the paged clip list, and the timing and weapon rows.
//
// The preview is the real player model playing the clip (UiModelStage.h): the row under the mouse, else the
// chosen one. Every row has the player in a pose of its clip at its left.

#include "BotsUi.h"
#include "RenderCommon.h"

#include "../UiModelStage.h"

#include <cmath>
#include <cstring>

namespace Filmmaker {
namespace Ui {
namespace Bots {

namespace {

using M = BotsModel;

constexpr int kRows = 8;   // clips per page, as the Panorama list showed them

const char* const kCategories[M::CategoryCount] = { TX("Locomotion"), TX("Crouch"), TX("Weapon"), TX("Gestures"), TX("Idle"), TX("Reactions"), TX("Cinematic") };

struct Source { const char* key; const char* label; };
const Source kSources[] = { { "all", TX("All characters") }, { "grunt", TX("Grunt") }, { "heavy", TX("Heavy") },
	{ "suppressor", TX("Suppressor") }, { "metrocop", TX("Metrocop") } };
constexpr int kSourceCount = (int)(sizeof(kSources) / sizeof(kSources[0]));

struct AnimWeapon { const char* key; const char* label; };
const AnimWeapon kWeapons[] = { { "auto", TX("Auto") }, { "weapon_ak47", TX("AK-47") }, { "weapon_m4a1_silencer", TX("M4A1-S") },
	{ "weapon_awp", TX("AWP") }, { "weapon_deagle", TX("Deagle") }, { "keep", TX("Keep mine") } };
constexpr int kWeaponCount = (int)(sizeof(kWeapons) / sizeof(kWeapons[0]));

const char* CategoryName(int cat) {
	if (cat < 0) return T("All categories");
	return cat < M::CategoryCount ? T(kCategories[cat]) : T("Other");
}

const char* WeaponClassName(int w) {
	return w == 1 ? T("Rifle") : (w == 3 ? T("Grenade") : (w == 2 ? T("Pistol") : T("Unarmed")));
}

bool StartsWith(const std::string& s, const char* prefix) { return s.compare(0, std::strlen(prefix), prefix) == 0; }

// Which Half-Life: Alyx character a clip comes from, by its id or its display name.
int SourceOf(const M::Clip& c) {
	if (StartsWith(c.id, "hla_hea_") || StartsWith(c.id, "hla_heavy_") || StartsWith(c.name, "Heavy:")) return 2;
	if (StartsWith(c.id, "hla_sup_") || StartsWith(c.name, "Suppressor:")) return 3;
	if (StartsWith(c.id, "hla_mc_") || StartsWith(c.id, "hla_met_") || StartsWith(c.id, "hla_run_") || StartsWith(c.id, "hla_crouch_walk_")
		|| StartsWith(c.name, "Metrocop:"))
		return 4;
	return 1;
}

std::string Lower(const std::string& s) {
	std::string out = s;
	for (char& ch : out)
		if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
	return out;
}

const char* DurationLabel(const M::Clip& c) {
	return c.rootSpeed > 5.0f ? Fmt("%.1fs \xC2\xB7 %d u/s", (double)c.duration, (int)std::lround(c.rootSpeed))
		: Fmt("%.1fs", (double)c.duration);
}

const char* SpeedLabel(const M::Clip& c) {
	return c.rootSpeed > 5.0f ? Fmt("%d u/s", (int)std::lround(c.rootSpeed)) : T("In-place");
}

const M::Clip* FindClip(const M& m, const std::string& id) {
	for (const M::Clip& c : m.clips)
		if (c.id == id) return &c;
	return nullptr;
}

// Rebuilds the filtered list when the query, the filters or the catalog changed.
void Filter(const M& m, Picker& p) {
	const std::string sig = std::string(p.query) + "|" + std::to_string(p.category) + "|" + std::to_string(p.source) + "|"
		+ std::to_string(m.clips.size()) + (m.catalogLoaded ? "L" : "");
	if (sig == p.filterSig) return;
	p.filterSig = sig;
	p.filtered.clear();
	const std::string q = Lower(p.query);
	for (int i = 0; i < (int)m.clips.size(); ++i) {
		const M::Clip& c = m.clips[i];
		if (p.category >= 0 && c.category != p.category) continue;
		if (p.source > 0 && SourceOf(c) != p.source) continue;
		if (!q.empty() && Lower(c.name).find(q) == std::string::npos && Lower(c.id).find(q) == std::string::npos) continue;
		p.filtered.push_back(i);
	}
	if (p.top >= (int)p.filtered.size()) p.top = 0;
}

void Select(const M& m, Picker& p, const std::string& id) {
	p.clip = id;
	// Loop follows the clip's own flag, so a one-shot (Explosion Wince) frees movement when it ends.
	if (const M::Clip* c = FindClip(m, id)) p.loop = c->loopable;
}

// clip speed loop start duration blendIn blendOut: the arguments play, place and assign share.
const char* Args(const M& m, const Picker& p) {
	return Fmt("%s %.2f %d %.2f %.2f %.2f %.2f", p.clip.c_str(), (double)m.localAnimSpeed, p.loop ? 1 : 0, (double)p.start,
		(double)p.duration, (double)p.blendIn, (double)p.blendOut);
}

void PlayOnMe(PanelCtx& c, const Picker& p) {
	if (!p.clip.empty()) c.act.Run("mirv_filmmaker takes anim play %s", Args(c.m.bots, p));
}

int ResolvedTarget(PanelCtx& c, const M& m, const Picker& p) {
	if (m.takes.empty()) return -1;
	if (p.target >= 0 && p.target < (int)m.takes.size()) return p.target;
	return SelectedTake(c);
}

void AssignToBot(PanelCtx& c, const Picker& p) {
	const M& m = c.m.bots;
	if (p.clip.empty() || m.takes.empty()) return;
	const int idx = ResolvedTarget(c, m, p);
	if (idx < 0 || idx >= (int)m.takes.size()) return;
	c.act.Run("mirv_filmmaker takes anim assign %d %s", idx + 1, Args(m, p));
}

// The catalog only loads where bots can be used: say that instead of loading for ever.
const char* LoadingText(const M& m) { return m.available ? T("LOADING...") : T("Bots need a private match."); }

StageClip OnStage(const M::Clip& clip) {
	StageClip s;
	s.id = clip.id.c_str();
	s.name = clip.name.c_str();
	s.duration = (double)clip.duration;
	return s;
}

// The clip playing, its name, and what it is.
void ClipCard(Column& col, const M& m, const Picker& p) {
	const M::Clip* clip = p.hover.empty() ? nullptr : FindClip(m, p.hover);
	if (!clip) clip = FindClip(m, p.clip);
	StageClip s;
	std::string meta;
	if (clip) {
		s = OnStage(*clip);
		meta = std::string(CategoryName(clip->category)) + kDot + Fmt("%.2fs", (double)clip->duration) + kDot + SpeedLabel(*clip)
			+ kDot + WeaponClassName(clip->weaponClass);
		s.meta = meta.c_str();
	}
	s.empty = m.catalogLoaded ? T("Pick an animation below to preview") : LoadingText(m);
	ModelStageCard("preview", col, s, 200.0f);
}

} // namespace

std::string PickerSummary(const M& m) {
	if (!m.localAnim.empty()) return m.localAnim;
	return m.catalogLoaded ? std::string(TN((int)m.clips.size(), "{0} clip", "{0} clips")) : std::string(T("Browse"));
}

void PickerCard(PanelCtx& c, Column& col) {
	const M& m = c.m.bots;
	const bool ok = m.available;
	Picker& p = LocalPicker();

	// The catalog loads the first time the picker is on screen in an available private match.
	if (ok && !m.catalogLoaded && !p.catalogAsked) {
		p.catalogAsked = true;
		c.act.Run("mirv_filmmaker takes anim catalog");
	}
	Filter(m, p);
	if (!GroupOnTab("config.bots.anims.browse")) p.hover.clear();   // on another tab: no row to be over
	if (p.clip.empty() && m.catalogLoaded && !p.filtered.empty()) Select(m, p, m.clips[p.filtered[0]].id);

	if (Group(c, col, "config.bots.anims.clip", T("Animations"), true, PickerSummary(m).c_str())) {
		const bool playing = !m.localAnim.empty();
		// Show what is currently playing on you (single Stop lives cleanly in the transport row below).
		if (playing) {
			const Rect row = col.Row(22.0f);
			char clip[160];
			TextIn(ImGui::GetWindowDrawList(), FontRole::BodyStrong, row, Ink::Ok,
				TF("Playing: {0}", Ellipsize(FontRole::BodyStrong, m.localAnim.c_str(), row.W() - S(64.0f), clip, sizeof(clip))), 0.0f);
		}

		ClipCard(col, m, p);

		const bool has = ok && !p.clip.empty();
		{
			const float gap = S(Metric::SpaceSm);
			const char* playLbl = T("Play on me");
			const char* stopLbl = T("Stop");
			const float playW = ButtonWidth(playLbl), stopW = ButtonWidth(stopLbl);
			const float avail = col.Right() - col.Left();
			const ButtonKind playKind = playing ? ButtonKind::Toggled : ButtonKind::Primary;
			const ButtonKind stopKind = playing ? ButtonKind::Danger : ButtonKind::Plain;
			if (playW + gap + stopW <= avail) {
				const Rect row = col.Row(Surf().controlH);
				const float half = (avail - gap) * 0.5f;
				const float w0 = playW > half ? std::min(playW, avail - stopW - gap) : (stopW > half ? avail - stopW - gap : half);
				if (Button("playme", Rect(row.min.x, row.min.y, row.min.x + w0, row.max.y), playLbl, playKind, has))
					PlayOnMe(c, p);
				if (Button("stopme", Rect(row.min.x + w0 + gap, row.min.y, row.max.x, row.max.y), stopLbl, stopKind, ok && playing))
					c.act.Run("mirv_filmmaker takes anim stop");
			} else {
				if (Button("playme", col.Row(Surf().controlH), playLbl, playKind, has)) PlayOnMe(c, p);
				if (Button("stopme", col.Row(Surf().controlH), stopLbl, stopKind, ok && playing))
					c.act.Run("mirv_filmmaker takes anim stop");
			}
		}
		{
			const int target = ResolvedTarget(c, m, p);
			const char* targetName = (target >= 0 && target < (int)m.takes.size()) ? m.takes[target].name.c_str() : nullptr;
			const char* labels[2] = { T("Place where looking"), T("Assign to bot") };
			const bool enabled[2] = { has, has && targetName != nullptr };
			const char* tips[2] = { nullptr, targetName };
			const int press = FitButtonRow(col, "place", nullptr, labels, 2, nullptr, enabled, tips);
			if (press == 0) c.act.Run("mirv_filmmaker takes actor place %s", Args(m, p));
			else if (press == 1) AssignToBot(c, p);
			if (targetName)
				NoteRow(col, Fmt("%s: %s", T("Target"), targetName), Ink::Muted);
		}

		if (Look::SwitchPress(col, "alyxwalk", TX("Alyx walking"), m.alyxWalk,
			TX("You and the bots walk, run and crouch like in Half-Life: Alyx. Aiming, shooting and reloading stay as in CS2."), ok))
			c.act.Run("mirv_filmmaker takes anim legs %s", m.alyxWalk ? "off" : "on");
		// Loop is the picker's own: it goes out with the next Play, Place or Assign.
		if (Look::SwitchPress(col, "loop", TX("Loop"), p.loop,
			TX("Repeats the clip. One-shot clips, such as reactions, start with this off."), ok))
			p.loop = !p.loop;
	}

	if (Group(c, col, "config.bots.anims.browse", T("Browse"), true,
		m.catalogLoaded ? TN((int)p.filtered.size(), "{0} clip", "{0} clips") : LoadingText(m))) {
		const bool filtering = p.query[0] != 0 || p.category >= 0 || p.source > 0;
		{
			const Rect row = col.Row(32.0f);
			const float cw = ButtonWidth(T("Clear")), gap = S(6.0f);
			if (SearchField("search", Rect(row.min.x, row.min.y, row.max.x - cw - gap, row.max.y), p.query, (int)sizeof(p.query),
					T("Search animations: shoot, signal, walk, explosion\xE2\x80\xA6"), nullptr)) {
				p.top = 0;
				Filter(m, p);
			}
			if (Button("clearfilters", Rect(row.max.x - cw, row.min.y, row.max.x, row.max.y), T("Clear"), ButtonKind::Plain, filtering)) {
				p.query[0] = 0;
				p.category = -1;
				p.source = 0;
				p.top = 0;
				Filter(m, p);
			}
		}
		{
			const char* cats[M::CategoryCount + 1];
			cats[0] = T("All categories");
			for (int i = 0; i < M::CategoryCount; ++i) cats[i + 1] = T(kCategories[i]);
			const int pick = DropdownRow("category", col, T("Category"), cats, M::CategoryCount + 1, p.category + 1);
			if (pick >= 0) {
				p.category = pick - 1;
				p.top = 0;
				Filter(m, p);
			}
			const char* sources[kSourceCount];
			for (int i = 0; i < kSourceCount; ++i) sources[i] = T(kSources[i].label);
			const int src = DropdownRow("source", col, T("Character"), sources, kSourceCount, p.source);
			if (src >= 0) {
				p.source = src;
				p.top = 0;
				Filter(m, p);
			}
		}

		// The list head: the count, then the page and its arrows.
		const int count = (int)p.filtered.size();
		const int pages = std::max(1, (count + kRows - 1) / kRows);
		const int page = p.top / kRows + 1;
		{
			const Rect row = col.Row(24.0f);
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const char* caption = m.catalogLoaded ? TN(count, "{0} CLIP", "{0} CLIPS")
				: (m.catalogStatus.empty() ? LoadingText(m) : m.catalogStatus.c_str());
			Caption(dl, ImVec2(row.min.x, row.Center().y - TextSize(FontRole::Caption, "A").y * 0.5f), Ink::Muted, caption);
			const float bw = S(24.0f), bh = S(24.0f), y = row.Center().y - bh * 0.5f;
			const Rect next(row.max.x - bw, y, row.max.x, y + bh);
			const Rect prev(next.min.x - S(3.0f) - bw, y, next.min.x - S(3.0f), y + bh);
			if (IconButton("prev", prev, Icon::ChevronLeft, ButtonKind::Plain, p.top > 0)) p.top = std::max(0, p.top - kRows);
			if (IconButton("next", next, Icon::ChevronRight, ButtonKind::Plain, p.top + kRows < count)) p.top += kRows;
			const char* pageText = Fmt("%d / %d", page, pages);
			// A slot as wide as the widest page reading: the page number changes, the arrows stay put.
			const float tw = TextSize(FontRole::NumSmall, "000 / 000").x;
			TextIn(dl, FontRole::NumSmall, Rect(prev.min.x - S(8.0f) - tw, row.min.y, prev.min.x - S(8.0f), row.max.y), Ink::Muted, pageText, 1.0f);
		}

		const double now = ImGui::GetTime();
		p.hover.clear();
		if (count == 0) {
			if (!m.catalogLoaded) {
				EmptyState("loading", col, Icon::Bots, LoadingText(m));
			} else if (m.clips.empty()) {
				NoticeBanner("packerr", col, NoticeTone::Warn, m.catalogStatus.empty() ? T("No results") : m.catalogStatus.c_str());
			} else if (EmptyState("empty", col, Icon::Search, T("No animations match your search."), nullptr,
					filtering ? T("Clear") : nullptr)) {
				p.query[0] = 0;
				p.category = -1;
				p.source = 0;
				p.top = 0;
				Filter(m, p);
			}
		} else {
			const int shown = std::min(kRows, count - p.top);
			for (int k = 0; k < shown; ++k) {
				const int fi = p.top + k;
				const M::Clip& clip = m.clips[p.filtered[fi]];
				const std::string meta = std::string(CategoryName(clip.category)) + kDot + (clip.loopable ? T("Loop") : T("One-shot")) + kDot
					+ WeaponClassName(clip.weaponClass);
				const char* dur = DurationLabel(clip);
				ListRowSpec spec;
				spec.name = clip.name.c_str(); // long clip names wrap cleanly in the row
				spec.meta = meta.c_str();
				spec.trailing = dur;
				spec.selected = clip.id == p.clip;
				spec.marker = ListRowSpec::Marker::None;
				spec.thumbW = ModelThumbW();
				const float h = std::max(S(Metric::ListRowH), ListRowHeight(spec, col.Area().W()));
				const Rect r = col.Row(h / Scale(), true);
				ImGui::PushID(k);
				const bool pressed = ListRow("clip", r, spec);
				const bool hot = ImGui::IsItemHovered();
				if (hot) p.hover = clip.id;
				ModelThumb(r, OnStage(clip), hot || spec.selected);
				if (pressed) {
					// A second click on the same clip plays it (or gives it to the take the picker was opened for).
					const bool twice = p.lastClick == clip.id && now - p.lastClickAt <= 0.45;
					Select(m, p, clip.id);
					if (twice) {
						p.lastClick.clear();
						if (ok) {
							if (p.target >= 0 && p.target < (int)m.takes.size()) AssignToBot(c, p);
							else PlayOnMe(c, p);
						}
					} else {
						p.lastClick = clip.id;
						p.lastClickAt = now;
					}
				}
				ImGui::PopID();
			}
		}
	}

	// Timing and the gun: the values Play, Place and Assign send.
	int weapon = -1;
	for (int i = 0; i < kWeaponCount; ++i)
		if (m.animWeapon == kWeapons[i].key) weapon = i;
	const char* summary = Fmt("%s \xC2\xB7 %.2fx", weapon >= 0 ? T(kWeapons[weapon].label) : m.animWeapon.c_str(), (double)m.localAnimSpeed);
	if (Group(c, col, "config.bots.anims.timing", T("Timing and weapon"), false, summary)) {
		const char* weapons[kWeaponCount];
		for (int i = 0; i < kWeaponCount; ++i) weapons[i] = T(kWeapons[i].label);
		const int pick = CfgCam::PickRow(col, "weapon", T("Weapon"), weapons, kWeaponCount, weapon, m.animWeapon.c_str(), ok);
		if (pick >= 0) c.act.Run("mirv_filmmaker takes anim weapon %s", kWeapons[pick].key);
		float v = m.localAnimSpeed;
		if (CfgCam::ValueRow(col, { "speed", TX("Speed"), 0.1f, 3.0f, 2, "x", false, nullptr }, m.localAnimSpeed, v, ok))
			c.act.Run("mirv_filmmaker takes anim speed %.2f", (double)v);
		CfgCam::ValueRow(col, { "start", TX("Start time"), 0, 15, 2, "s", false, nullptr }, p.start, p.start, ok);
		CfgCam::ValueRow(col, { "duration", TX("Duration"), 0, 30, 2, "s", false, TX("0 plays the full animation length.") }, p.duration, p.duration, ok);
		CfgCam::ValueRow(col, { "blendin", TX("Blend in"), 0, 1.5f, 2, "s", false, nullptr }, p.blendIn, p.blendIn, ok);
		CfgCam::ValueRow(col, { "blendout", TX("Blend out"), 0, 1.5f, 2, "s", false, nullptr }, p.blendOut, p.blendOut, ok);
		const bool canReset = ok && (p.start != 0.0f || p.duration != 0.0f
			|| std::fabs(p.blendIn - 0.14f) > 0.001f || std::fabs(p.blendOut - 0.22f) > 0.001f
			|| std::fabs(m.localAnimSpeed - 1.0f) > 0.001f || m.animWeapon != "auto");
		const Rect rr = col.Row(Surf().controlH);
		const float rw = ButtonWidth(T("Reset"));
		if (Button("timingreset", Rect(rr.max.x - rw, rr.min.y, rr.max.x, rr.max.y), T("Reset"), ButtonKind::Quiet, canReset)) {
			p.start = 0.0f;
			p.duration = 0.0f;
			p.blendIn = 0.14f;
			p.blendOut = 0.22f;
			c.act.Run("mirv_filmmaker takes anim weapon auto");
			c.act.Run("mirv_filmmaker takes anim speed 1.00");
		}
	}
}

} // namespace Bots
} // namespace Ui
} // namespace Filmmaker
