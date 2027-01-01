// Camera › Customize player: the inspector's controls, in the order the work goes.
//
//   loadout     the five slots, one compact row each: the slot, a rarity dot, the item (its family or
//               weapon quiet, its finish strong), the float, and a dot while a change waits for Apply.
//               The selected row is the slot the picker edits. A picked-up firearm explains, in its
//               own row, whose loadout a new finish goes to.
//   picker      the search (it filters as you type, and the arrow keys step through the grid while it
//               has the keyboard), a calm filter beside it (rarity for a firearm, the family for a
//               knife, gloves or an agent), and a 3 x 3 grid of tiles that scrolls in its own box: the
//               item's econ picture (agents: the headshot), a strip in its rarity colour, its name, and
//               a "Current" tag on what the player has in the demo now.
//   wear        one row: the named tier (a dropdown of the tiers this finish reaches), a slider across
//               the finish's range with the tier boundaries marked, the exact float, and a lock that
//               keeps the float within that range (opened: the whole 0..1).
//   apply bar   a slim row only while something waits: Discard and Apply, the reset confirm (asked from the
//               header's Reset to demo button), or a brief "Applied"; the
//               reset confirm replaces it in place.
//
// The pictures come from the host (UiDraw.h RequestImage): it reads the econ images out of CS2's own
// packages and decodes them off the frame. Until one arrives its tile shows the rarity panel alone.
//
// Engine-free.

#include "CustomizeUi.h"
#include "RenderCommon.h"

#include "../UiFonts.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace Filmmaker {
namespace Ui {
namespace Cust {

namespace {

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }
float LineH(FontRole role) { return TextSize(role, "Ag").y; }

// A clickable rect with ImGui's hover and press. Returns true when clicked.
bool Hit(const char* id, const Rect& r, bool enabled, bool* hovered, bool* held = nullptr) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hov = false, hld = false, pressed = false;
	if (ImGui::ItemAdd(ImRect(r.min, r.max), iid) && enabled)
		pressed = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hov, &hld);
	if (hovered) *hovered = hov;
	if (held) *held = hld;
	return pressed;
}

// ASCII case-insensitive substring test (the modal lower-cased label and query the same way).
bool Matches(const std::string& name, const char* query) {
	if (!query || !*query) return true;
	const size_t qn = std::strlen(query);
	if (qn > name.size()) return false;
	auto low = [](char ch) { return (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch; };
	for (size_t i = 0; i + qn <= name.size(); ++i) {
		size_t k = 0;
		while (k < qn && low(name[i + k]) == low(query[k])) ++k;
		if (k == qn) return true;
	}
	return false;
}

// Wrapped lines of one piece of text, kept with the text as offsets (so a copy or a move keeps them).
struct Lines {
	std::string text;
	size_t so[4] = {}, eo[4] = {};
	int n = 0;
	void Wrap(FontRole role, float w, int maxLines) {
		const char* s[4];
		const char* e[4];
		n = text.empty() ? 0 : WrapLines(role, text.c_str(), std::max(S(10.0f), w), s, e, std::min(maxLines, 4));
		for (int i = 0; i < n; ++i) {
			so[i] = (size_t)(s[i] - text.c_str());
			eo[i] = (size_t)(e[i] - text.c_str());
		}
	}
	const char* B(int i) const { return text.c_str() + so[i]; }
	const char* E(int i) const { return text.c_str() + eo[i]; }
};

// The rarity dot: filled in the tier's colour, a ring for a stock item.
void RarityDot(ImDrawList* dl, ImVec2 c, const CM::Item* it, int slot, float f) {
	const float r = S(3.5f);
	if (!it || IsStock(*it, slot)) {
		dl->AddCircle(c, r, Fade(Ink::Faint, f), 12, S(1.2f));
		return;
	}
	dl->AddCircleFilled(c, r, Fade(ItemColor(*it, slot), f), 12);
}

// The selected-row look the list rows use (ListRow): the accent tint and a bar at the leading edge.
void RowFill(ImDrawList* dl, const Rect& r, bool selected, bool hovered, float rad) {
	if (selected) {
		dl->AddRectFilled(r.min, r.max, Acc().tint, rad);
		dl->AddRectFilled(r.min, ImVec2(r.min.x + S(3.0f), r.max.y), Acc().base, rad, ImDrawFlags_RoundCornersLeft);
	} else {
		dl->AddRectFilled(r.min, r.max, Wash(hovered ? 0x12 : 0x06), rad);
	}
}

} // namespace

// ------------------------------------------------------------------------------------------ loadout

void LoadoutRows(PanelCtx& c, Column& col, State& st) {
	const CM& m = c.m.customize;
	const bool editable = CanEdit(m);
	const int active = ActiveSlot(c);
	ImDrawList* dl = DL();
	const float rowW = col.Right() - col.Left();
	const float padX = S(12.0f), padY = S(7.0f);
	// The slot column: as wide as its widest caption, at most a third of the row (a longer caption wraps).
	float capW = 0.0f;
	for (int s = 0; s < CM::SlotCount; ++s) capW = std::max(capW, TextSize(FontRole::Small, SlotCaption(s)).x);
	capW = std::min(capW + S(14.0f), rowW * 0.33f);
	const float numW = TextSize(FontRole::NumSmall, "0.000").x;
	const float bodyH = LineH(FontRole::BodyStrong), smallH = LineH(FontRole::Small);

	for (int s = 0; s < CM::SlotCount; ++s) {
		const bool carried = Carried(st, s);
		const CM::Item* it = carried ? Selected(m, st, s) : nullptr;
		const bool enabled = editable && carried;
		const bool on = editable && s == active;
		const bool pending = st.slot[s].touched;
		std::string base, variant;
		if (it) SplitName(*it, s, base, variant);
		// The catalog's own separator stays, quiet: "AK-47 |" Redline, "FBI ·" Variant A.
		if (!base.empty()) base += s == CM::Agent ? " \xC2\xB7" : " |";
		if (!it) variant = carried ? std::string("\xE2\x80\x94") : std::string(T("Not carried"));
		const bool finish = carried && HasFinish(m, st, s);
		std::string wear;
		if (finish) wear = Fmt("%.3f", (double)WearValue(m, st, s));

		// Layout, in client px from the row's left edge.
		const float nameX = padX + capW + S(14.0f);
		const float undoW = S(24.0f);
		const float rightW = numW + undoW + S(12.0f);   // float + pending/undo slot kept even when empty
		const float nameW = rowW - nameX - rightW - S(8.0f);
		Lines cap, b, v, note;
		cap.text = SlotCaption(s);
		cap.Wrap(FontRole::Small, capW - S(8.0f), 2);
		// One line when the family and the finish fit side by side, else each on its own lines.
		const float space = TextSize(FontRole::Body, " ").x;
		const bool oneLine = base.empty() ||
			TextSize(FontRole::Body, base.c_str()).x + space + TextSize(FontRole::BodyStrong, variant.c_str()).x <= nameW;
		if (!oneLine) {
			b.text = base;
			b.Wrap(FontRole::Body, nameW, 2);
		}
		v.text = variant;
		v.Wrap(FontRole::BodyStrong, oneLine && !base.empty() ? nameW - TextSize(FontRole::Body, base.c_str()).x - space : nameW, 2);
		note.text = PickupNote(st, s);
		note.Wrap(FontRole::Small, rowW - nameX - padX, 4);
		const int nameLines = (oneLine ? 0 : b.n) + std::max(1, v.n);
		const float textH = std::max((float)nameLines * bodyH, (float)cap.n * smallH)
			+ (note.n ? S(4.0f) + (float)note.n * smallH : 0.0f);
		const float h = std::max(S(32.0f), textH + padY * 2.0f);

		const Rect r = col.Row(h / Scale());
		const float top = r.min.y + padY;
		const Rect undoR(r.max.x - padX - undoW + S(6.0f), top + bodyH * 0.5f - undoW * 0.5f,
			r.max.x - padX + S(6.0f), top + bodyH * 0.5f + undoW * 0.5f);
		const Rect hitR = (pending && enabled) ? Rect(r.min.x, r.min.y, undoR.min.x - S(2.0f), r.max.y) : r;
		ImGui::PushID(s);
		bool hovered = false;
		if (Hit("slot", hitR, enabled, &hovered) && s != active) SelectSlot(c, st, s);
		if (hovered && pending && enabled && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) RevertSlot(m, st, s);
		if (pending) Tooltip(T("Changed. Apply sends it to the demo."));
		const float f = enabled ? 1.0f : (carried && !editable ? 0.7f : 0.45f);
		RowFill(dl, r, on, hovered, S(4.0f));
		const float x0 = r.min.x;
		// The slot.
		for (int i = 0; i < cap.n; ++i)
			Text(dl, FontRole::Small, ImVec2(x0 + padX, top + (bodyH - smallH) * 0.5f + smallH * (float)i), Fade(on ? Ink::Soft : Ink::Muted, f),
				cap.B(i), cap.E(i));
		// The dot and the name.
		if (carried) RarityDot(dl, ImVec2(x0 + nameX - S(9.0f), top + bodyH * 0.5f), it, s, f);
		float y = top;
		const ImU32 variantInk = !it ? Ink::Faint : (on ? Ink::Strong : Ink::Body);
		if (oneLine) {
			float x = x0 + nameX;
			if (!base.empty()) {
				Text(dl, FontRole::Body, ImVec2(x, y + (bodyH - LineH(FontRole::Body)) * 0.5f), Fade(Ink::Muted, f), base.c_str());
				x += TextSize(FontRole::Body, base.c_str()).x + space;
			}
			for (int i = 0; i < v.n; ++i)
				Text(dl, FontRole::BodyStrong, ImVec2(i == 0 ? x : x0 + nameX, y + bodyH * (float)i), Fade(variantInk, f), v.B(i), v.E(i));
			y += bodyH * (float)std::max(1, v.n);
		} else {
			for (int i = 0; i < b.n; ++i, y += bodyH)
				Text(dl, FontRole::Body, ImVec2(x0 + nameX, y + (bodyH - LineH(FontRole::Body)) * 0.5f), Fade(Ink::Muted, f), b.B(i), b.E(i));
			for (int i = 0; i < v.n; ++i, y += bodyH)
				Text(dl, FontRole::BodyStrong, ImVec2(x0 + nameX, y), Fade(variantInk, f), v.B(i), v.E(i));
		}
		// The float and the pending/per-slot undo control, on the first line.
		const float floatRight = undoR.min.x - S(6.0f);
		if (!wear.empty())
			TextIn(dl, FontRole::NumSmall, Rect(floatRight - numW, top, floatRight, top + bodyH), Fade(on ? Ink::Soft : Ink::Muted, f),
				wear.c_str(), 1.0f);
		if (pending && enabled) {
			if (IconButton("undo", undoR, Icon::Undo, ButtonKind::Ghost, true, T("Undo"))) RevertSlot(m, st, s);
			dl->AddCircleFilled(ImVec2(undoR.max.x - S(3.0f), undoR.min.y + S(4.0f)), S(2.5f), Acc().base, 10);
		} else if (pending) {
			dl->AddCircleFilled(undoR.Center(), S(3.5f), Acc().base, 12);
		}
		ImGui::PopID();
		// A pickup: whose loadout a new finish goes to, under the name.
		if (note.n) {
			y += S(4.0f);
			DrawIcon(dl, Icon::Info, ImVec2(x0 + nameX - S(9.0f), y + smallH * 0.5f), S(12.0f), Fade(Ink::Warn, f), 2.0f);
			for (int i = 0; i < note.n; ++i)
				Text(dl, FontRole::Small, ImVec2(x0 + nameX, y + smallH * (float)i), Fade(Ink::Soft, f), note.B(i), note.E(i));
		}
	}
}

// ------------------------------------------------------------------------------------------ picker

const char* PickerTitle(PanelCtx& c, const State& st) {
	const int slot = ActiveSlot(c);
	switch (slot) {
	case CM::Agent: return T("Agent");
	case CM::Knife: return T("Knife");
	case CM::Gloves: return T("Gloves");
	default: return TF("{0} finish", WeaponName(c.m.customize, st, slot).c_str());
	}
}

void PickerControls(PanelCtx& c, Column& col, State& st) {
	const CM& m = c.m.customize;
	const int slot = ActiveSlot(c);
	SlotState& s = st.slot[slot];
	const bool grouped = Grouped(slot);
	const float rowW = col.Right() - col.Left();
	const float gap = S(8.0f);
	ImGui::PushID(slot);

	// The filter beside the search: the family for a grouped slot, the rarity for a firearm. Its width
	// is what its longest option needs, at most half the row; below that it gets a row of its own.
	std::vector<const char*> options;
	std::vector<int> values;
	int current = 0;
	if (grouped) {
		bool stock = false;
		for (const Option& o : s.opts) stock = stock || o.group < 0;
		if (stock) { options.push_back(slot == CM::Agent ? T("Default agents") : T("Default")); values.push_back(kFamilyStock); }
		for (size_t g = 0; g < s.groups.size(); ++g) { options.push_back(s.groups[g].c_str()); values.push_back((int)g); }
		const int fam = ShownFamily(c, st);
		for (size_t i = 0; i < values.size(); ++i)
			if (values[i] == fam) current = (int)i;
	} else {
		options.push_back(T("All rarities"));
		values.push_back(0);
		for (int t = kTierFirst; t <= kTierLast; ++t) {
			bool have = false;
			for (const Option& o : s.opts) have = have || ItemOf(m, st, slot, o).tier == t;
			if (!have) continue;
			if (t == s.rarity) current = (int)options.size();
			options.push_back(RarityName(t, slot));
			values.push_back(t);
		}
	}
	float filterW = 0.0f;
	for (const char* o : options) filterW = std::max(filterW, TextSize(FontRole::BodyStrong, o).x);
	filterW += S(36.0f);
	const bool showFilter = options.size() > 1;
	const bool sameRow = showFilter && filterW <= rowW * 0.5f;
	filterW = std::min(filterW, rowW);

	const char* hint = slot == CM::Agent ? T("Search all agents") : slot == CM::Knife ? T("Search all knives")
		: slot == CM::Gloves ? T("Search all gloves") : TF("Search {0} finishes", WeaponName(m, st, slot).c_str());
	const Rect row = col.Row(Metric::RowH + 2.0f);
	const Rect searchR(row.min.x, row.min.y, sameRow ? row.max.x - filterW - gap : row.max.x, row.max.y);
	if (SearchField("search", searchR, s.query, (int)sizeof(s.query), hint, nullptr)) st.listToTop = true;
	st.typing = ImGui::IsItemActive();
	if (showFilter) {
		const Rect fr = sameRow ? Rect(row.max.x - filterW, row.min.y, row.max.x, row.max.y) : col.Row(Metric::RowH);
		const Rect dd = sameRow ? fr : Rect(fr.min.x, fr.min.y, fr.min.x + filterW, fr.max.y);
		// A search reaches every family, so the family filter rests while there is one.
		const bool famOn = !grouped || !s.query[0];
		const int picked = Dropdown("filter", dd, options.data(), (int)options.size(), current, famOn);
		if (!famOn) Tooltip(hint);
		if (picked >= 0) {
			if (grouped) ShowFamily(c, values[(size_t)picked]);
			else s.rarity = values[(size_t)picked];
			st.listToTop = true;
		}
	}
	ImGui::PopID();
}

void FinishList(PanelCtx& c, Column& col, State& st, float height) {
	const CM& m = c.m.customize;
	const int slot = ActiveSlot(c);
	SlotState& s = st.slot[slot];
	const bool grouped = Grouped(slot);
	const bool searching = s.query[0] != 0;
	const int fam = grouped ? ShownFamily(c, st) : kFamilyStock;
	ImDrawList* dl = DL();

	// The tiles that pass the search and the filter: three to a row, each the item's picture (the econ
	// image the host loads; a rarity-tinted panel until it arrives), a strip in the rarity colour, and the
	// name under it. Cached across frames while slot/catalog/target/filter/width/scale are unchanged so we
	// do not split and word-wrap 1,000+ skins every frame.
	struct Entry {
		int opt;
		Lines name;
		bool live, sel;
		float x, y, w, h;
	};
	struct FinishCache {
		int slot = -1;
		unsigned catRev = 0;
		size_t optCount = 0;
		int loadDef = -1;
		int targetTeam = -1;
		std::string targetKey;
		std::string knifeExtraName;
		std::string query;
		int rarity = -1;
		int fam = -999;
		float gridL = 0.0f, tileW = 0.0f, imgH = 0.0f, nameH = 0.0f, scale = 0.0f;
		float contentH = 0.0f;
		std::vector<Entry> entries;
	};
	static FinishCache cache;
	constexpr int kCols = 3;
	const float inset = S(4.0f), gap = S(6.0f);
	const float gridL = col.Left() + inset, gridR = col.Right() - inset - S(8.0f);   // room for the scroll thumb
	const float tileW = std::floor((gridR - gridL - gap * (float)(kCols - 1)) / (float)kCols);
	const float imgH = std::floor(tileW * 0.7f);
	const float padX = S(6.0f);
	const float nameH = LineH(FontRole::SmallStrong);
	const char* currentTag = T("Current");
	const int loadDef = st.loadout[slot].def;
	const CM::Player* targetPlayer = m.Target();
	const int targetTeam = targetPlayer ? targetPlayer->team : 0;
	const bool rebuild = cache.slot != slot || cache.catRev != m.catalogRevision || cache.optCount != s.opts.size()
		|| cache.loadDef != loadDef || cache.targetTeam != targetTeam || cache.targetKey != st.targetKey
		|| cache.knifeExtraName != st.knifeExtra.name || cache.query != s.query || cache.rarity != s.rarity
		|| cache.fam != fam || cache.gridL != gridL || cache.tileW != tileW || cache.imgH != imgH
		|| cache.nameH != nameH || cache.scale != Scale();
	if (rebuild) {
		cache.slot = slot;
		cache.catRev = m.catalogRevision;
		cache.optCount = s.opts.size();
		cache.loadDef = loadDef;
		cache.targetTeam = targetTeam;
		cache.targetKey = st.targetKey;
		cache.knifeExtraName = st.knifeExtra.name;
		cache.query = s.query;
		cache.rarity = s.rarity;
		cache.fam = fam;
		cache.gridL = gridL;
		cache.tileW = tileW;
		cache.imgH = imgH;
		cache.nameH = nameH;
		cache.scale = Scale();
		cache.entries.clear();
		for (size_t i = 0; i < s.opts.size(); ++i) {
			const Option& o = s.opts[i];
			const CM::Item& it = ItemOf(m, st, slot, o);
			if (!Matches(it.name, s.query)) continue;
			if (!grouped && s.rarity && it.tier != s.rarity) continue;
			if (grouped && !searching && (fam == kFamilyStock ? o.group >= 0 : o.group != fam)) continue;
			Entry e;
			e.opt = (int)i;
			std::string base, variant;
			SplitName(it, slot, base, variant);
			// In a family (or a weapon's list) the finish alone; across families (a search) the whole name.
			e.name.text = (grouped && searching) ? it.name : variant;
			e.live = (int)i == s.live;
			e.sel = (int)i == s.sel;
			e.name.Wrap(FontRole::SmallStrong, tileW - padX * 2.0f, 4);
			cache.entries.push_back(std::move(e));
		}
		float contentH = inset;
		for (size_t r0 = 0; r0 < cache.entries.size(); r0 += kCols) {
			int lines = 1;
			for (size_t k = r0; k < std::min(cache.entries.size(), r0 + kCols); ++k) lines = std::max(lines, cache.entries[k].name.n);
			const float h = imgH + S(5.0f) + nameH * (float)lines + S(7.0f);
			for (size_t k = r0; k < std::min(cache.entries.size(), r0 + kCols); ++k) {
				Entry& e = cache.entries[k];
				e.x = gridL + (tileW + gap) * (float)(k - r0);
				e.y = contentH;
				e.w = tileW;
				e.h = h;
			}
			contentH += h + gap;
		}
		cache.contentH = contentH + inset;
	} else {
		for (Entry& e : cache.entries) {
			e.live = e.opt == s.live;
			e.sel = e.opt == s.sel;
		}
	}
	std::vector<Entry>& entries = cache.entries;
	const float contentH = cache.contentH;
	st.lastMatchCount = (int)entries.size();

	// Size the box tightly to short lists (e.g. Default knives) so no hollow empty void sits above the wear
	// block, while letting long lists fill the available Studio inspector height instead of capping at 3 rows.
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	const float grid3 = [&] {
		const float row = imgH + S(5.0f) + nameH * 2.0f + S(7.0f);
		return (row * 3.0f + gap * 2.0f + inset * 2.0f) / Scale();
	}();
	const float maxBoxH = vf ? std::min(height, grid3) : height;
	const float wantH = entries.empty() ? std::min(maxBoxH, 148.0f)
		: std::min(maxBoxH, std::max(96.0f, contentH / Scale()));
	const Rect box = col.Row(wantH);
	const float rad = S(vf ? Surf().cardRadius : Surf().controlRadius);
	dl->AddRectFilled(box.min, box.max, Surf().well, rad);
	if (!vf) dl->AddRect(box.min, box.max, Surf().fieldLine, rad, 0, 1.0f);

	ImGui::PushID(slot);
	ImGui::PushID("finishes");
	ImGuiStorage* store = ImGui::GetStateStorage();
	float& scrollRef = *store->GetFloatRef(ImGui::GetID("scroll"), 0.0f);
	// BeginScroll clamps to last frame's content height: give it this frame's, so a scroll set below
	// (the selection brought into view on the first frame) is not clamped away.
	store->SetFloat(ImGui::GetID("content"), contentH);
	ImGui::PopID();

	// The arrows step through the grid while the search has the keyboard (a pick, so it stays staged):
	// left and right one tile, up and down one row.
	int sel = -1;
	bool nudge = false;
	for (size_t i = 0; i < entries.size(); ++i)
		if (entries[i].sel) sel = (int)i;
	if (st.typing && !entries.empty() && CanEdit(m)) {
		int step = 0;
		if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) step = kCols;
		if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) step = -kCols;
		if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) step = 1;
		if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) step = -1;
		if (step) {
			const int next = sel < 0 ? (step > 0 ? 0 : (int)entries.size() - 1) : std::clamp(sel + step, 0, (int)entries.size() - 1);
			if (next != sel) {
				for (Entry& e : entries) e.sel = false;
				entries[(size_t)next].sel = true;
				Pick(m, st, slot, entries[(size_t)next].opt);
				sel = next;
				nudge = true;
			}
		}
		// Enter while searching applies the highlighted tile immediately (eliminates mouse-homing to Apply).
		if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
			if (sel < 0) {
				Pick(m, st, slot, entries[0].opt);
				entries[0].sel = true;
				sel = 0;
			}
			if (st.dirty) ApplyStaged(c, st);
		}
	}
	// An arrow step scrolls only as far as the new row needs.
	if (nudge) {
		const Entry& e = entries[(size_t)sel];
		if (e.y < scrollRef + inset) scrollRef = std::max(0.0f, e.y - inset);
		else if (e.y + e.h > scrollRef + box.H() - inset) scrollRef = e.y + e.h - box.H() + inset;
	}
	if (st.listLayout != (int)CurrentScope().layout) {
		st.listLayout = (int)CurrentScope().layout;
		st.scrollToSel = true;
	}
	if (st.listToTop) {
		scrollRef = 0.0f;
		st.listToTop = false;
	}
	if (st.scrollToSel) {
		st.scrollToSel = false;
		// Out of view: centred in the box, so the rows around it show too.
		if (sel >= 0) {
			const Entry& e = entries[(size_t)sel];
			if (e.y < scrollRef + inset || e.y + e.h > scrollRef + box.H() - inset)
				scrollRef = std::clamp(e.y + e.h * 0.5f - box.H() * 0.5f, 0.0f, std::max(0.0f, contentH - box.H()));
		}
	}

	const float scroll = BeginScroll("finishes", box);
	const bool editable = CanEdit(m);
	const float tileRad = S(4.0f);
	// Entries are sorted by ascending y: binary-search the first visible tile and break past box.max.y.
	auto startIt = std::lower_bound(entries.begin(), entries.end(), scroll,
		[](const Entry& e, float topY) { return e.y + e.h < topY; });
	for (auto itE = startIt; itE != entries.end(); ++itE) {
		const Entry& e = *itE;
		const Rect r(e.x, box.min.y - scroll + e.y, e.x + e.w, box.min.y - scroll + e.y + e.h);
		if (r.min.y > box.max.y) break;
		if (r.max.y < box.min.y) continue;
		const CM::Item& it = ItemOf(m, st, slot, s.opts[(size_t)e.opt]);
		const bool stock = IsStock(it, slot);
		const ImU32 tier = stock ? Ink::Faint : ItemColor(it, slot);
		ImGui::PushID(e.opt);
		bool hovered = false;
		if (Hit("tile", r, editable, &hovered)) {
			const double now = ImGui::GetTime();
			const bool dbl = st.lastTileOpt == e.opt && (now - st.lastTileAt) <= 0.42;
			if (!e.sel) Pick(m, st, slot, e.opt);
			if (dbl) {
				st.lastTileOpt = -1;
				if (st.dirty) ApplyStaged(c, st);
			} else {
				st.lastTileOpt = e.opt;
				st.lastTileAt = now;
			}
		}
		if (hovered) {
			const char* rarity = stock ? nullptr : RarityName(it.tier, slot);
			Tooltip(rarity ? Fmt("%s \xC2\xB7 %s", it.name.c_str(), rarity) : it.name.c_str());
		}
		ImGui::PopID();

		// The tile: selected in the accent, hovered a shade lighter.
		dl->AddRectFilled(r.min, r.max, e.sel ? Acc().tint : Wash(hovered ? 0x12 : 0x06), tileRad);
		dl->AddRect(r.min, r.max, e.sel ? Acc().base : Wash(hovered ? 0x30 : 0x12), tileRad, 0, e.sel ? S(1.5f) : 1.0f);

		// The picture on a panel that fades to the rarity colour at its foot, as the game's inventory does.
		const Rect pic(r.min.x + S(3.0f), r.min.y + S(3.0f), r.max.x - S(3.0f), r.min.y + imgH);
		dl->AddRectFilledMultiColor(pic.min, pic.max, Fade(tier, 0.0f), Fade(tier, 0.0f), Fade(tier, 0.22f), Fade(tier, 0.22f));
		const Rect art(pic.min.x + S(3.0f), pic.min.y + S(3.0f), pic.max.x - S(3.0f), pic.max.y - S(5.0f));
		const ImageInfo img = RequestImage(slot == CM::Agent ? Fmt("agent:%s", it.img.c_str()) : it.img.c_str());
		if (img.texture && img.w > 0 && img.h > 0 && art.Valid()) {
			// Contained in the panel above the rarity strip: never cropped, never stretched, never overlapped by strip.
			const float k = std::min(art.W() / (float)img.w, art.H() / (float)img.h);
			const float w = (float)img.w * k, h = (float)img.h * k;
			const ImVec2 o(std::floor(art.Center().x - w * 0.5f), std::floor(art.Center().y - h * 0.5f));
			dl->AddImage((ImTextureID)img.texture, o, ImVec2(o.x + w, o.y + h));
		} else if (art.Valid()) {
			// Calm placeholder silhouette while the econ thumbnail decodes off-frame (or when unavailable).
			DrawIcon(dl, slot == CM::Agent ? Icon::Player : Icon::Diamond, art.Center(),
				std::min(art.W(), art.H()) * 0.34f, Fade(Ink::Faint, 0.45f), kIconStrokeRegular);
		}
		dl->AddRectFilled(ImVec2(pic.min.x, pic.max.y - S(2.0f)), pic.max, tier);

		// What the player has in the demo now, and a subtle pending dot for a staged-but-unapplied pick.
		if (e.live) {
			const float tw = CaptionWidth(currentTag, 1.0f, FontRole::Tiny);
			const Rect tag(pic.min.x + S(3.0f), pic.min.y + S(3.0f), pic.min.x + S(3.0f) + tw + S(10.0f), pic.min.y + S(19.0f));
			dl->AddRectFilled(tag.min, tag.max, Tone::HudScrim, S(3.0f));
			Caption(dl, ImVec2(tag.min.x + S(5.0f), tag.Center().y - LineH(FontRole::Tiny) * 0.5f), Ink::Strong, currentTag, 1.0f, FontRole::Tiny);
		}
		if (e.sel && !e.live && s.touched) {
			dl->AddCircleFilled(ImVec2(pic.max.x - S(6.0f), pic.min.y + S(6.0f)), S(3.5f), Acc().base, 12);
		}

		float y = pic.max.y + S(4.0f);
		for (int i = 0; i < e.name.n; ++i, y += nameH)
			Text(dl, FontRole::SmallStrong, ImVec2(r.min.x + padX, y), e.sel ? Ink::Strong : Ink::Body, e.name.B(i), e.name.E(i));
	}

	// Nothing passes: distinguish empty catalog from single/compound filters and never show a dead no-op button.
	if (entries.empty()) {
		const bool hasRarity = !grouped && s.rarity != 0;
		const bool hasBoth = searching && hasRarity;
		const bool canClear = !s.opts.empty() && (searching || hasRarity || grouped);
		std::string msg;
		const char* clear = nullptr;
		if (s.opts.empty()) {
			msg = T("No results");
		} else if (hasBoth) {
			const char* rn = RarityName(s.rarity, slot);
			msg = std::string(TF("No match for \xE2\x80\x9C{0}\xE2\x80\x9D.", s.query))
				+ (rn ? std::string(" (") + rn + ")" : std::string());
			clear = T("Clear all");
		} else if (searching) {
			msg = TF("No match for \xE2\x80\x9C{0}\xE2\x80\x9D.", s.query);
			clear = T("Clear search");
		} else if (hasRarity) {
			msg = T("Nothing of this rarity for this weapon.");
			clear = T("Show all rarities");
		} else {
			msg = T("No results");
			clear = T("Clear");
		}
		Lines l;
		l.text = msg;
		l.Wrap(FontRole::Body, box.W() - S(32.0f), 4);
		const float lh = LineH(FontRole::Body);
		const float bw = (canClear && clear) ? ButtonWidth(clear) : 0.0f;
		const float bh = (canClear && clear) ? S(Surf().controlH) : 0.0f;
		const float blockH = (float)l.n * lh + (bh > 0.0f ? S(10.0f) + bh : 0.0f);
		float y = box.Center().y - blockH * 0.5f;
		for (int i = 0; i < l.n; ++i, y += lh) {
			const float w = TextSize(FontRole::Body, l.B(i), l.E(i)).x;
			Text(dl, FontRole::Body, ImVec2(box.Center().x - w * 0.5f, y), Ink::Muted, l.B(i), l.E(i));
		}
		if (canClear && clear) {
			y += S(10.0f);
			if (Button("clear", Rect(box.Center().x - bw * 0.5f, y, box.Center().x + bw * 0.5f, y + bh), clear, ButtonKind::Plain)) {
				if (hasBoth) { s.query[0] = 0; s.rarity = 0; }
				else if (searching) s.query[0] = 0;
				else if (hasRarity) s.rarity = 0;
				else if (grouped) ShowFamily(c, kFamilyStock);
				st.listToTop = true;
				st.scrollToSel = true;
			}
		}
	}
	EndScroll("finishes", box, contentH);
	ImGui::PopID();
}

// ------------------------------------------------------------------------------------------ wear

namespace {

// The tiers a range reaches (a range of one float reaches the tier it sits in).
int ReachableTiers(float lo, float hi, int* out) {
	int n = 0;
	for (int t = 0; t < kWearTiers; ++t)
		if (std::min(hi, WearTierHi(t)) > std::max(lo, WearTierLo(t)) || (hi <= lo && t == WearTierOf(lo))) out[n++] = t;
	return n;
}

// The wear row's pieces: the tier dropdown is as wide as the longest tier name it lists.
float TierDropdownW(float lo, float hi) {
	int tiers[kWearTiers];
	const int n = ReachableTiers(lo, hi, tiers);
	float w = 0.0f;
	for (int i = 0; i < n; ++i) w = std::max(w, TextSize(FontRole::BodyStrong, WearTierName(tiers[i])).x);
	return w + S(36.0f);
}
float FloatFieldW() { return TextSize(FontRole::Body, "0.00000").x + S(20.0f); }
constexpr float kWearLockW = 28.0f, kWearGap = 6.0f, kMinWearSlider = 90.0f;   // 1080p px
// What a one-row wear control leaves its slider: the row less the tier, the float and the lock.
float WearSliderRoom(float rowW, float lo, float hi) {
	return rowW - TierDropdownW(lo, hi) - FloatFieldW() - S(kWearLockW) - S(kWearGap) * 3.0f;
}

bool ShowBowieOgRow(const CM& m, const State& st, int slot) {
	if (slot != CM::Knife) return false;
	if (const CM::Item* it = Selected(m, st, slot))
		if (it->def == 514) return true;
	return st.loadout[CM::Knife].def == 514;
}

} // namespace

float WearBlockHeight(PanelCtx& c, const State& st, float availW) {
	const CM& m = c.m.customize;
	const int slot = ActiveSlot(c);
	if (slot == CM::Agent) return 0.0f;
	const float ogH = ShowBowieOgRow(m, st, slot) ? (Metric::RowH + Metric::RowGap) : 0.0f;
	if (!HasFinish(m, st, slot)) return 6.0f + 24.0f + ogH;
	// The same fit test WearBlock makes, using actual column width so frame 1 never jumps.
	float lo = 0.0f, hi = 1.0f;
	WearRange(m, st, slot, lo, hi);
	const float rowW = availW > 0.0f ? availW : S(300.0f);
	const bool split = WearSliderRoom(rowW, lo, hi) < S(kMinWearSlider);
	return 6.0f + (Metric::RowH + Metric::RowGap) * (split ? 2.0f : 1.0f) + ogH;
}

void WearBlock(PanelCtx& c, Column& col, State& st) {
	const CM& m = c.m.customize;
	const int slot = ActiveSlot(c);
	if (slot == CM::Agent) return;
	col.Gap(6.0f);
	if (!HasFinish(m, st, slot)) {
		NoteRow(col, T("A stock item has no wear. Pick a finish to set it."), Ink::Faint);
		if (ShowBowieOgRow(m, st, slot)) {
			bool og = m.ogViewmodel;
			if (SwitchRow("ogvm", col, T("OG viewmodel"), og, og ? T("On") : T("Off")))
				c.act.Run("mirv_filmmaker cosmetics og_viewmodel %d", og ? 1 : 0);
			Tooltip(T("Hides the left arm when holding a Bowie knife, like the classic viewmodel."));
		}
		return;
	}
	ImDrawList* dl = DL();
	const bool enabled = CanEdit(m);
	const CM::Item* it = Selected(m, st, slot);
	const float v = WearValue(m, st, slot);
	float lo = 0.0f, hi = 1.0f;
	WearRange(m, st, slot, lo, hi);
	ImGui::PushID("wear");
	ImGui::PushID(slot);

	// One row: [tier ▾] [slider ......] [0.1500] [lock]. The tier names the wear, so it needs no label.
	// Only an inspector too narrow for a usable slider gives the slider a row of its own under it.
	const float ddW = TierDropdownW(lo, hi), fieldW = FloatFieldW(), gap = S(kWearGap), lockW = S(kWearLockW);
	const Rect row = col.Row(Metric::RowH);
	const bool split = WearSliderRoom(row.W(), lo, hi) < S(kMinWearSlider);
	int tiers[kWearTiers];
	const int nTiers = ReachableTiers(lo, hi, tiers);
	const char* names[kWearTiers];
	int current = 0;
	for (int i = 0; i < nTiers; ++i) {
		names[i] = WearTierName(tiers[i]);
		if (tiers[i] == WearTierOf(v)) current = i;
	}
	const Rect dd(row.min.x, row.min.y, row.min.x + ddW, row.max.y);
	const Rect lr(row.max.x - lockW, row.min.y, row.max.x, row.max.y);
	const Rect field(lr.min.x - gap - fieldW, row.min.y, lr.min.x - gap, row.max.y);
	const int picked = Dropdown("tier", dd, names, nTiers, current, enabled);
	if (picked >= 0) {
		// The tier's usual float when this finish reaches it, else the middle of what it reaches.
		const int t = tiers[picked];
		const float a = std::max(lo, WearTierLo(t)), b = std::min(hi, WearTierHi(t));
		const float p = WearTierPreset(t);
		SetWear(m, st, slot, (p >= a && p < b) ? p : (a + b) * 0.5f);
	}
	std::string typed;
	if (RenderParts::TextField("float", field, Fmt("%.4f", (double)v), "0.0000", true, enabled, typed)) {
		char* end = nullptr;
		const double n = std::strtod(typed.c_str(), &end);
		if (end != typed.c_str() && std::isfinite(n)) SetWear(m, st, slot, std::clamp((float)n, lo, hi));
	}
	Tooltip(T("Type an exact float and press Enter."));

	// The lock keeps the float within the finish's range (open: the whole 0..1).
	{
		const bool keep = !st.slot[slot].wear.noCap;
		const std::string range = Fmt("%.2f\xE2\x80\x93%.2f", (double)(it ? it->wearMin : 0.0f), (double)(it ? it->wearMax : 1.0f));
		const std::string tip = keep ? TF("The float stays within this finish\xE2\x80\x99s range, {0}. Click to allow 0\xE2\x80\x93" "1.", range.c_str())
			: TF("The float can use the whole 0\xE2\x80\x93" "1 range. Click to keep it within {0}.", range.c_str());
		if (IconButton("range", lr, keep ? Icon::Lock : Icon::Unlock, keep ? ButtonKind::Ghost : ButtonKind::Toggled, enabled, tip.c_str()))
			ToggleCap(m, st, slot);
	}
	// The slider across the finish's range, a tick at each tier boundary inside it: between the tier and
	// the float, or in a row of its own when the inspector is narrow.
	const Rect track = split ? col.Row(Metric::RowH) : Rect(dd.max.x + gap, row.min.y, field.min.x - gap, row.max.y);
	if (hi > lo) {
		const Rect travel = SliderTravel(track);
		for (int t = 1; t < kWearTiers; ++t) {
			const float b = WearTierLo(t);
			if (b <= lo || b >= hi) continue;
			const float x = std::floor(travel.min.x + travel.W() * (b - lo) / (hi - lo)) + 0.5f;
			dl->AddLine(ImVec2(x, track.Center().y - S(7.0f)), ImVec2(x, track.Center().y + S(7.0f)), Wash(enabled ? 0x4d : 0x26), 1.0f);
		}
	}
	SliderSpec spec;
	spec.min = lo;
	spec.max = hi > lo ? hi : lo + 0.0001f;
	float nv = v;
	if (Slider("slider", track, nv, spec, enabled && hi > lo)) SetWear(m, st, slot, nv);
	ImGui::PopID();
	ImGui::PopID();
	if (ShowBowieOgRow(m, st, slot)) {
		bool og = m.ogViewmodel;
		if (SwitchRow("ogvm", col, T("OG viewmodel"), og, og ? T("On") : T("Off")))
			c.act.Run("mirv_filmmaker cosmetics og_viewmodel %d", og ? 1 : 0);
		Tooltip(T("Hides the left arm when holding a Bowie knife, like the classic viewmodel."));
	}
}

// ------------------------------------------------------------------------------------------ apply bar

void ApplyBar(PanelCtx& c, Column& col, State& st) {
	const CM& m = c.m.customize;
	const CM::Player* p = m.Target();
	if (!p || !CanEdit(m)) return;
	const int pending = PendingCount(st);
	const bool justApplied = !st.dirty && st.appliedKey == p->key && st.appliedAt >= 0.0 && ImGui::GetTime() - st.appliedAt < 4.0;
	// Nothing waiting: no bar (the owner found the idle "Nothing to apply / Reset to demo" row too big).
	// Reset to demo lives in the header beside View player; a fresh apply shows here for a moment.
	if (!st.confirmReset && !(st.dirty && pending > 0) && !justApplied) return;
	col.Gap(6.0f);

	// What the bar says, and its buttons.
	std::string title, detail;
	ImU32 dot = Ink::Faint;
	const char* labels[2] = {};
	ButtonKind kinds[2] = { ButtonKind::Plain, ButtonKind::Plain };
	int nb = 0;
	if (st.confirmReset) {
		title = TF("Reset {0} to the demo\xE2\x80\x99s loadout?", p->name.c_str());
		detail = T("This removes every finish, knife, glove and agent change for this player.");
		dot = Ink::Danger;
		labels[0] = T("Cancel");
		labels[1] = T("Reset");
		kinds[0] = ButtonKind::Quiet;
		kinds[1] = ButtonKind::DangerFill;
		nb = 2;
	} else if (st.dirty && pending > 0) {
		title = TN(pending, "{0} change not applied", "{0} changes not applied");
		dot = Acc().base;
		labels[0] = T("Discard");
		labels[1] = T("Apply");
		kinds[1] = ButtonKind::Primary;
		nb = 2;
	} else {
		title = T("Applied to the demo");
		dot = Ink::Ok;
		nb = 0;
	}

	const float padX = S(10.0f), padY = S(4.0f);
	const float gap = S(st.confirmReset ? Metric::SpaceMd : Metric::SpaceSm);
	const float rowW = col.Right() - col.Left();
	float buttonsW = nb ? gap * (float)(nb - 1) : 0.0f;
	for (int i = 0; i < nb; ++i) buttonsW += ButtonWidth(labels[i]);
	const float dotW = S(16.0f);
	float textW = rowW - padX * 2.0f - dotW - buttonsW - S(12.0f);
	const bool stacked = textW < S(120.0f);
	if (stacked) textW = rowW - padX * 2.0f - dotW;
	Lines t, d;
	t.text = title;
	t.Wrap(FontRole::BodyStrong, textW, 3);
	d.text = detail;
	d.Wrap(FontRole::Small, textW, 4);
	const float th = LineH(FontRole::BodyStrong), dh = LineH(FontRole::Small);
	const float textH = (float)t.n * th + (d.n ? S(2.0f) + (float)d.n * dh : 0.0f);
	const float bh = S(Surf().controlH);
	const float h = stacked ? padY * 2.0f + textH + S(6.0f) + bh : padY * 2.0f + std::max(textH, nb ? bh : 0.0f);
	const Rect r = col.Row(h / Scale());
	ImDrawList* dl = DL();
	const float rad = S(Surf().cardRadius);
	dl->AddRectFilled(r.min, r.max, st.confirmReset ? Ink::DangerTint : (st.dirty ? Surf().card : Wash(0x06)), rad);
	if (st.dirty || st.confirmReset) dl->AddRect(r.min, r.max, Fade(st.confirmReset ? Ink::Danger : Acc().base, 0.45f), rad, 0, 1.0f);

	const float textTop = stacked ? r.min.y + padY : r.Center().y - textH * 0.5f;
	const float tx = r.min.x + padX + dotW;
	dl->AddCircleFilled(ImVec2(r.min.x + padX + S(4.0f), textTop + th * 0.5f), S(4.0f), dot, 12);
	float y = textTop;
	for (int i = 0; i < t.n; ++i, y += th) Text(dl, FontRole::BodyStrong, ImVec2(tx, y), Ink::Strong, t.B(i), t.E(i));
	if (d.n) y += S(2.0f);
	for (int i = 0; i < d.n; ++i, y += dh) Text(dl, FontRole::Small, ImVec2(tx, y), Ink::Muted, d.B(i), d.E(i));

	const float by = stacked ? r.max.y - padY - bh : r.Center().y - bh * 0.5f;
	float x = r.max.x - padX;
	int pressed = -1;
	ImGui::PushID("applybar");
	for (int i = nb - 1; i >= 0; --i) {
		const float w = ButtonWidth(labels[i]);
		ImGui::PushID(i);
		if (Button("b", Rect(x - w, by, x, by + bh), labels[i], kinds[i], true)) pressed = i;
		ImGui::PopID();
		x -= w + gap;
	}
	ImGui::PopID();
	if (pressed < 0) return;
	if (st.confirmReset) {
		st.confirmReset = false;
		if (pressed == 1) ResetToDefault(c, st);
	} else if (st.dirty && pending > 0) {
		if (pressed == 0) Discard(st);
		else ApplyStaged(c, st);
	}
}

} // namespace Cust
} // namespace Ui
} // namespace Filmmaker
