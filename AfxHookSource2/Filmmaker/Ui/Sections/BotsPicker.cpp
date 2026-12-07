// Config › Bots › Actors and animations: the actor animation picker (the card's second half; the actor
// tools above it are BotsCards.cpp's ActorsCard). Ported from
// Panorama/ConfigHudActorAnimPickerJs.h: the playing clip and its Stop, the clip's card, Play on me /
// Stop / Place where looking / Assign to bot, Blend with CS walk and Loop, the search, the Category and
// Character filters, the paged clip list, and the timing and weapon rows, with the same console lines.
//
// The Panorama card had a 3D preview (a MapPlayerPreviewPanel posed by `takes anim view`). The native
// UI has no Panorama panel to pose, so the preview box shows what its 2D fallback showed: the clip's
// name and its category, length, travel speed and weapon. `takes anim view` is not sent.

#include "BotsUi.h"
#include "RenderCommon.h"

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

// clip speed loop start duration blendIn blendOut upper: the arguments play, place and assign share.
const char* Args(const M& m, const Picker& p) {
	return Fmt("%s %.2f %d %.2f %.2f %.2f %.2f %d", p.clip.c_str(), (double)m.localAnimSpeed, p.loop ? 1 : 0, (double)p.start,
		(double)p.duration, (double)p.blendIn, (double)p.blendOut, m.localAnimUpper ? 1 : 0);
}

void PlayOnMe(PanelCtx& c, const Picker& p) {
	if (!p.clip.empty()) c.act.Run("mirv_filmmaker takes anim play %s", Args(c.m.bots, p));
}

void AssignToBot(PanelCtx& c, const Picker& p) {
	if (p.clip.empty()) return;
	int idx = p.target >= 0 ? p.target : SelectedTake(c);
	if (idx < 0) idx = 0;
	c.act.Run("mirv_filmmaker takes anim assign %d %s", idx + 1, Args(c.m.bots, p));
}

// The clip's card where the 3D preview was: its name, and what it is.
void ClipCard(Column& col, const M& m, const Picker& p) {
	const Rect r = col.Take(84.0f);
	col.Gap(Metric::RowGap);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Surface& s = Surf();
	dl->AddRectFilled(r.min, r.max, s.field, S(s.controlRadius));
	dl->AddRect(r.min, r.max, s.fieldLine, S(s.controlRadius), 0, 1.0f);
	const M::Clip* clip = FindClip(m, p.clip);
	if (!clip) {
		TextIn(dl, FontRole::Small, r, Ink::Faint, m.catalogLoaded ? T("Pick an animation below to preview") : T("LOADING..."), 0.5f);
		return;
	}
	const float x = r.min.x + S(12.0f), w = r.W() - S(24.0f);
	char name[160];
	Text(dl, FontRole::BodyBold, ImVec2(x, r.min.y + S(12.0f)), Ink::Strong, Ellipsize(FontRole::BodyBold, clip->name.c_str(), w, name, sizeof(name)));
	const std::string meta = std::string(CategoryName(clip->category)) + kDot + Fmt("%.2fs", (double)clip->duration) + kDot + SpeedLabel(*clip)
		+ kDot + WeaponClassName(clip->weaponClass);
	Text(dl, FontRole::Small, ImVec2(x, r.min.y + S(34.0f)), Ink::Muted, meta.c_str());
	Text(dl, FontRole::Small, ImVec2(x, r.min.y + S(54.0f)), Ink::Faint,
		(std::string(clip->loopable ? T("Loop") : T("One-shot")) + kDot + clip->id).c_str());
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

	// The catalog loads the first time the picker is on screen.
	if (!m.catalogLoaded && !p.catalogAsked) {
		p.catalogAsked = true;
		c.act.Run("mirv_filmmaker takes anim catalog");
	}
	Filter(m, p);
	if (p.clip.empty() && m.catalogLoaded && !p.filtered.empty()) Select(m, p, m.clips[p.filtered[0]].id);

	if (Group(c, col, "config.bots.anims.clip", T("Animations"), true, PickerSummary(m).c_str())) {
		// What is playing on you now, and its Stop (the row stays when nothing plays).
		{
			const Rect row = col.Row();
			const float bw = ButtonWidth(T("Stop"));
			const bool playing = !m.localAnim.empty();
			if (playing) {
				char clip[160];
				const float avail = row.W() - bw - S(10.0f);
				TextIn(ImGui::GetWindowDrawList(), FontRole::Body, Rect(row.min.x, row.min.y, row.min.x + avail, row.max.y), Ink::Strong,
					TF("Playing: {0}", Ellipsize(FontRole::Body, m.localAnim.c_str(), avail - S(80.0f), clip, sizeof(clip))), 0.0f);
			}
			const float h = S(Surf().controlH), y = row.Center().y - h * 0.5f;
			if (Button("livestop", Rect(row.max.x - bw, y, row.max.x, y + h), T("Stop"), ButtonKind::Danger, playing))
				c.act.Run("mirv_filmmaker takes anim stop");
		}

		ClipCard(col, m, p);

		const bool has = ok && !p.clip.empty();
		{
			const char* labels[2] = { T("Play on me"), T("Stop") };
			const bool on[2] = { true, false };
			const bool enabled[2] = { has, ok };
			const int press = FitButtonRow(col, "play", nullptr, labels, 2, on, enabled);
			if (press == 0) PlayOnMe(c, p);
			else if (press == 1) c.act.Run("mirv_filmmaker takes anim stop");
		}
		{
			const int target = p.target >= 0 ? p.target : SelectedTake(c);
			const char* labels[2] = { T("Place where looking"), T("Assign to bot") };
			const bool enabled[2] = { has, has && !m.takes.empty() };
			const char* tips[2] = { nullptr,
				(target >= 0 && target < (int)m.takes.size()) ? m.takes[target].name.c_str() : nullptr };
			const int press = FitButtonRow(col, "place", nullptr, labels, 2, nullptr, enabled, tips);
			if (press == 0) c.act.Run("mirv_filmmaker takes actor place %s", Args(m, p));
			else if (press == 1) AssignToBot(c, p);
		}

		if (Look::SwitchPress(col, "upper", TX("Blend with CS walk"), m.localAnimUpper,
			TX("Plays this animation on your upper body only, so you can still walk, run, crouch and jump."), ok))
			c.act.Run("mirv_filmmaker takes anim walkblend %s", m.localAnimUpper ? "off" : "on");
		// Loop is the picker's own: it goes out with the next Play, Place or Assign.
		if (Look::SwitchPress(col, "loop", TX("Loop"), p.loop,
			TX("Repeats the clip. One-shot clips, such as reactions, start with this off.")))
			p.loop = !p.loop;
	}

	if (Group(c, col, "config.bots.anims.browse", T("Browse"), true,
		m.catalogLoaded ? TN((int)p.filtered.size(), "{0} clip", "{0} clips") : T("LOADING..."))) {
		{
			const Rect row = col.Row(32.0f);
			if (SearchField("search", row, p.query, (int)sizeof(p.query), T("Search animations: shoot, signal, walk, explosion\xE2\x80\xA6"), nullptr)) {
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
				: (m.catalogStatus.empty() ? T("LOADING...") : m.catalogStatus.c_str());
			Caption(dl, ImVec2(row.min.x, row.Center().y - TextSize(FontRole::Caption, "A").y * 0.5f), Ink::Muted, caption);
			const float bw = S(24.0f), bh = S(20.0f), y = row.Center().y - bh * 0.5f;
			const Rect next(row.max.x - bw, y, row.max.x, y + bh);
			const Rect prev(next.min.x - S(3.0f) - bw, y, next.min.x - S(3.0f), y + bh);
			if (IconButton("prev", prev, Icon::ChevronLeft, ButtonKind::Plain, p.top > 0)) p.top = std::max(0, p.top - kRows);
			if (IconButton("next", next, Icon::ChevronRight, ButtonKind::Plain, p.top + kRows < count)) p.top += kRows;
			const char* pageText = Fmt("%d / %d", page, pages);
			// A slot as wide as the widest page reading: the page number changes, the arrows stay put.
			const float tw = TextSize(FontRole::NumSmall, "000 / 000").x;
			TextIn(dl, FontRole::NumSmall, Rect(prev.min.x - S(8.0f) - tw, row.min.y, prev.min.x - S(8.0f), row.max.y), Ink::Muted, pageText, 1.0f);
		}

		// The page: always kRows rows tall, so the rows under it stay where they are.
		const double now = ImGui::GetTime();
		for (int k = 0; k < kRows; ++k) {
			const Rect r = col.Row(Metric::ListRowH, true);
			const int fi = p.top + k;
			if (fi >= count) {
				if (k == 0 && m.catalogLoaded)
					TextIn(ImGui::GetWindowDrawList(), FontRole::Small, Rect(col.Left(), r.min.y, col.Right(), r.max.y), Ink::Muted,
						T("No animations match your search."), 0.0f);
				continue;
			}
			const M::Clip& clip = m.clips[p.filtered[fi]];
			const std::string meta = std::string(CategoryName(clip.category)) + kDot + (clip.loopable ? T("Loop") : T("One-shot")) + kDot
				+ WeaponClassName(clip.weaponClass);
			const char* dur = DurationLabel(clip);
			ListRowSpec spec;
			spec.name = clip.name.c_str(); // long clip names wrap in the row
			spec.meta = meta.c_str();
			spec.trailing = dur;
			spec.selected = clip.id == p.clip;
			spec.marker = ListRowSpec::Marker::None;
			ImGui::PushID(k);
			if (ListRow("clip", r, spec)) {
				// A second click on the same clip plays it (or gives it to the take the picker was opened for).
				const bool twice = p.lastClick == clip.id && now - p.lastClickAt <= 0.45;
				Select(m, p, clip.id);
				if (twice) {
					p.lastClick.clear();
					if (ok) {
						if (p.target >= 0) AssignToBot(c, p);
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
		CfgCam::ValueRow(col, { "start", TX("Start time"), 0, 15, 2, "s", false, nullptr }, p.start, p.start);
		CfgCam::ValueRow(col, { "duration", TX("Duration"), 0, 30, 2, "s", false, TX("0 plays the full animation length.") }, p.duration, p.duration);
		CfgCam::ValueRow(col, { "blendin", TX("Blend in"), 0, 1.5f, 2, "s", false, nullptr }, p.blendIn, p.blendIn);
		CfgCam::ValueRow(col, { "blendout", TX("Blend out"), 0, 1.5f, 2, "s", false, nullptr }, p.blendOut, p.blendOut);
	}
}

} // namespace Bots
} // namespace Ui
} // namespace Filmmaker
