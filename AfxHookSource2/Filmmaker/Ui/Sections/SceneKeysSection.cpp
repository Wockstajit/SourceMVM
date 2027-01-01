// Camera › Scene keys: which properties of the scene animate. This section is a selector, not a second
// value editor: turning a property on gives it a strip in the timeline, and its values, keys and curves
// live there; CONFIG stays the baseline for every property that is off and for every tick outside a
// keyed span. One line per property, no values: where the property stands against its own keys is the
// one thing the timeline cannot tell you while you pick what to animate.
//
// Ported from CameraEditorSceneKeysJs.h. The commands are the ones SceneKeys_RunCommand answers to
// (`mirv_filmmaker scenekeys ...`). The Panorama rail listed one card per catalog group; here the list
// holds the groups and the inspector shows the chosen one's properties.

#include "../UiFonts.h"
#include "../UiSection.h"
#include "../UiShell.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

using SM = SceneKeysModel;

constexpr const char* kDot = " \xC2\xB7 ";

const char* FamilyName(int family) {
	switch (family) {
	case 0: return T("Camera");
	case 1: return T("Look");
	case 2: return T("Effects");
	default: return T("Scene objects");
	}
}

const char* FamilySectionKey(int family) {
	switch (family) {
	case 0: return "config.camera";
	case 1: return "config.look";
	default: return "config.effects";
	}
}

bool ContainsI(const char* hay, const char* needle) {
	if (!needle || !*needle) return true;
	if (!hay || !*hay) return false;
	const size_t hlen = std::strlen(hay), nlen = std::strlen(needle);
	if (nlen > hlen) return false;
	for (size_t i = 0; i <= hlen - nlen; ++i) {
		size_t j = 0;
		while (j < nlen && std::tolower((unsigned char)hay[i + j]) == std::tolower((unsigned char)needle[j])) ++j;
		if (j == nlen) return true;
	}
	return false;
}

// A count with its noun in the right number ("1 key", "3 keys").
const char* Keys(int n) { return TN(n, "{0} key", "{0} keys"); }
const char* Strips(int n) { return TN(n, "{0} strip", "{0} strips"); }

struct RowState {
	std::string text;
	ImU32 color;
};

// What the row says on its right-hand side: never a value, only where the property stands against its
// own keys.
RowState StateOf(const SM::Property& p, int tick) {
	const int n = (int)p.keys.size();
	if (n == 0) return p.on ? RowState{ T("on \xC2\xB7 no keys yet"), Ink::Soft } : RowState{ T("off"), Ink::Faint };
	if (n == 1) return { T("1 key \xC2\xB7 needs another"), Ink::Warn };
	for (const SM::Key& k : p.keys)
		if (k.tick == tick) return { TN(n, "{0} key \xC2\xB7 at key", "{0} keys \xC2\xB7 at key"), Acc().base };
	if (tick > p.keys.front().tick && tick < p.keys.back().tick)
		return { TN(n, "{0} key \xC2\xB7 between keys", "{0} keys \xC2\xB7 between keys"), Ink::Strong };
	return { TN(n, "{0} key \xC2\xB7 follows CONFIG", "{0} keys \xC2\xB7 follows CONFIG"), Ink::Muted };
}

struct Counts {
	int on = 0, keys = 0;
};
Counts CountGroup(const SM& m, const SM::Group& g) {
	Counts c;
	for (int i : g.props) {
		const SM::Property& p = m.props[(size_t)i];
		if (p.on) ++c.on;
		c.keys += (int)p.keys.size();
	}
	return c;
}
Counts CountObject(const SM& m, const SM::Object& o) {
	Counts c;
	for (int i = o.first; i < o.first + o.count && i < (int)m.props.size(); ++i) {
		const SM::Property& p = m.props[(size_t)i];
		if (p.on) ++c.on;
		c.keys += (int)p.keys.size();
	}
	return c;
}
Counts CountAll(const SM& m) {
	Counts c;
	for (const SM::Property& p : m.props) {
		if (p.on) ++c.on;
		c.keys += (int)p.keys.size();
	}
	return c;
}

// One string kept for the frame (a std::string built from parts outlives the Fmt/TF ring).
const char* Own(const std::string& s) {
	static std::string ring[16];
	static int pos = 0;
	std::string& slot = ring[pos];
	pos = (pos + 1) % 16;
	slot = s;
	return slot.c_str();
}

class SceneKeysSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Camera; }
	const char* Key() const override { return "camera.scenekeys"; }
	const char* Label() const override { return TX("Scene keys"); }
	Icon RailIcon() const override { return Icon::SceneKeys; }

	// ------------------------------------------------------------------------------------- list
	// The groups of properties, under the Camera, Look and Effects tabs of CONFIG they come from.
	bool HasList(PanelCtx&) override { return true; }
	const char* ListNote(PanelCtx& c) override {
		const Counts all = CountAll(c.m.sceneKeys);
		return all.on ? TF("{0} animated", all.on) : T("Nothing animated");
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const SM& m = c.m.sceneKeys;
		const float padX = S(Metric::PadX);
		const float activeRowH = S(Metric::ListRowH);
		const float quietRowH = S(32.0f);
		const float capH = TextSize(FontRole::Caption, "A").y;
		float y = area.min.y - scroll + S(6.0f);
		const int sel = Selected(c);
		ImDrawList* dl = ImGui::GetWindowDrawList();

		// Compact search + All / On filter at the top of the outliner (defeats 13-row zero-state scan wall).
		{
			const float sh = S(Metric::SegH);
			const Rect sr(area.min.x + padX, y, area.max.x - padX, y + sh);
			if (sr.max.y >= area.min.y && sr.min.y <= area.max.y)
				SearchField("sksearch", sr, m_search, (int)sizeof(m_search), T("Search"), nullptr);
			y += sh + S(6.0f);
			const char* modes[2] = { T("All"), T("On") };
			int filt = m_onlyOn ? 1 : 0;
			const Rect fr(area.min.x + padX, y, area.max.x - padX, y + sh);
			if (fr.max.y >= area.min.y && fr.min.y <= area.max.y) {
				if (Segmented("skfilt", fr, modes, 2, filt)) m_onlyOn = filt == 1;
			}
			y += sh + S(6.0f);
		}

		auto groupMatches = [&](const SM::Group& g) {
			if (m_search[0] == '\0') return true;
			if (ContainsI(T(g.title.c_str()), m_search)) return true;
			for (int pi : g.props)
				if (ContainsI(T(m.props[(size_t)pi].label.c_str()), m_search)) return true;
			return false;
		};

		int shownRows = 0;
		int firstMatch = -1;
		bool selMatched = false;
		int family = -1;
		for (int i = 0; i < (int)m.groups.size(); ++i) {
			const SM::Group& g = m.groups[(size_t)i];
			const Counts n = CountGroup(m, g);
			if (m_onlyOn && n.on == 0 && n.keys == 0) continue;
			if (!groupMatches(g)) continue;
			if (firstMatch < 0) firstMatch = i;
			if (i == sel) selMatched = true;
			++shownRows;
			if (g.family != family) {
				family = g.family;
				y += S(6.0f);
				if (y + capH + S(10.0f) >= area.min.y && y <= area.max.y)
					Caption(dl, ImVec2(area.min.x + padX, y + S(4.0f)), Ink::Muted, FamilyName(family));
				y += capH + S(10.0f);
			}
			const bool active = n.on > 0 || n.keys > 0;
			const float rowH = active ? activeRowH : quietRowH;
			const float ry = y;
			y += rowH;
			if (ry + rowH < area.min.y || ry > area.max.y) continue;
			// Quiet single-line row when nothing is animated; diamond + rich meta pops for animated groups (GAZE-10).
			std::string meta = active ? (std::string(TF("{0} of {1} on", n.on, (int)g.props.size())) + kDot + Keys(n.keys)) : std::string();
			const std::string trailing = active ? std::string(Fmt("%d", n.on)) : std::string(Fmt("%d", (int)g.props.size()));
			ListRowSpec spec;
			spec.name = T(g.title.c_str());
			spec.meta = active ? meta.c_str() : nullptr;
			spec.trailing = trailing.c_str();
			spec.selected = i == sel;
			spec.marker = active ? ListRowSpec::Marker::Diamond : ListRowSpec::Marker::None;
			spec.markerColor = active ? Acc().base : 0;
			ImGui::PushID(i);
			if (ListRow("group", Rect(area.min.x, ry, area.max.x, ry + rowH), spec)) {
				c.Value("camera.scenekeys.group", 0.0f) = (float)i;
				c.ui.Touch();
			}
			ImGui::PopID();
		}

		// Placed lights & cameras with scene-key tracks (fixes CountAll vs List() mismatch, A-04).
		bool objCapDrawn = false;
		const int groupCount = (int)m.groups.size();
		for (int oi = 0; oi < (int)m.objects.size(); ++oi) {
			const SM::Object& o = m.objects[(size_t)oi];
			const Counts n = CountObject(m, o);
			if (m_onlyOn && n.on == 0 && n.keys == 0) continue;
			if (m_search[0] != '\0' && !ContainsI(o.name.c_str(), m_search)) continue;
			if (firstMatch < 0) firstMatch = groupCount + oi;
			if (groupCount + oi == sel) selMatched = true;
			++shownRows;
			if (!objCapDrawn) {
				objCapDrawn = true;
				y += S(6.0f);
				if (y + capH + S(10.0f) >= area.min.y && y <= area.max.y)
					Caption(dl, ImVec2(area.min.x + padX, y + S(4.0f)), Ink::Muted, T("Scene objects"));
				y += capH + S(10.0f);
			}
			const bool active = n.on > 0 || n.keys > 0;
			const float rowH = active ? activeRowH : quietRowH;
			const float ry = y;
			y += rowH;
			if (ry + rowH < area.min.y || ry > area.max.y) continue;
			std::string meta = active ? (std::string(TF("{0} of {1} on", n.on, o.count)) + kDot + Keys(n.keys)) : std::string();
			const std::string trailing = active ? std::string(Fmt("%d", n.on)) : std::string(Fmt("%d", o.count));
			ListRowSpec spec;
			spec.name = o.name.c_str();
			spec.meta = active ? meta.c_str() : nullptr;
			spec.trailing = trailing.c_str();
			spec.selected = (groupCount + oi) == sel;
			spec.marker = active ? ListRowSpec::Marker::Diamond : ListRowSpec::Marker::None;
			spec.markerColor = active ? Acc().base : 0;
			ImGui::PushID(10000 + oi);
			if (ListRow("obj", Rect(area.min.x, ry, area.max.x, ry + rowH), spec)) {
				c.Value("camera.scenekeys.group", 0.0f) = (float)(groupCount + oi);
				c.ui.Touch();
			}
			ImGui::PopID();
		}

		if ((m_search[0] != '\0' || m_onlyOn) && !selMatched && firstMatch >= 0) {
			c.Value("camera.scenekeys.group", 0.0f) = (float)firstMatch;
		}
		if (shownRows == 0 && (m_search[0] != '\0' || m_onlyOn)) {
			y += S(8.0f);
			const float bh = S(Surf().controlH);
			const Rect nr(area.min.x + padX, y, area.max.x - padX, y + S(20.0f));
			if (nr.max.y >= area.min.y && nr.min.y <= area.max.y)
				TextIn(dl, FontRole::Small, nr, Ink::Muted, m_onlyOn && !m_search[0] ? T("Nothing animated") : T("No matches"), 0.5f);
			y += S(24.0f);
			const Rect br(area.min.x + padX, y, area.max.x - padX, y + bh);
			if (br.max.y >= area.min.y && br.min.y <= area.max.y) {
				if (Button("skclear", br, m_search[0] ? T("Clear search") : T("Show all"), ButtonKind::Plain)) {
					m_search[0] = '\0';
					m_onlyOn = false;
				}
			}
			y += bh + S(6.0f);
		}
		y += S(8.0f);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const SM& m = c.m.sceneKeys;
		const SM::Group* g = CurrentGroup(c);
		const SM::Object* o = CurrentObject(c);
		const Counts all = CountAll(m);
		h.caption = T("Scene keys");
		h.title = g ? T(g->title.c_str()) : o ? o->name.c_str() : T("Scene keys");
		h.titleNote = g ? Own(std::string("\xC2\xB7 ") + Own(FamilyName(g->family)))
			: o ? Own(std::string("\xC2\xB7 ") + T("Scene objects")) : nullptr;
		h.summary = Own(std::string(all.on ? TF("{0} animated", all.on) : T("Nothing animated")) + kDot
			+ (m.save == SM::Save::Failed ? T("save failed") : T("saved")));
	}

	float HeadActionsWidth(PanelCtx&) override { return S(28.0f) * 2.0f + S(6.0f); }
	void HeadActions(PanelCtx& c, const Rect& r) override {
		const SM& m = c.m.sceneKeys;
		const float w = S(28.0f), h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		if (IconButton("undo", Rect(r.max.x - w * 2.0f - S(6.0f), y, r.max.x - w - S(6.0f), y + h), Icon::Undo, ButtonKind::Plain, m.canUndo,
			T("Undo the last scene-key edit")))
			c.act.Run("mirv_filmmaker scenekeys undo");
		if (IconButton("redo", Rect(r.max.x - w, y, r.max.x, y + h), Icon::Redo, ButtonKind::Plain, m.canRedo, T("Redo the last undone scene-key edit")))
			c.act.Run("mirv_filmmaker scenekeys redo");
	}

	// ------------------------------------------------------------------------------------- inspector
	int Tabs(PanelCtx&, const InspectorTab*& out) override {
		static const InspectorTab tabs[] = {
			{ TX("Properties"), "camera.scenekeys.props" },
			{ TX("History"), "camera.scenekeys.quick", "KEYS & HISTORY" },
			{ TX("Time of day"), "camera.scenekeys.tod", "TIME OF DAY" },
		};
		out = tabs;
		return 3;
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const SM& m = c.m.sceneKeys;
		const Counts all = CountAll(m);
		const SM::Group* g = CurrentGroup(c);
		const SM::Object* o = CurrentObject(c);

		const char* quickSummary = Fmt("%s%s%s", all.on ? TF("{0} animated", all.on) : T("Nothing animated"), kDot,
			m.save == SM::Save::Failed ? T("save failed") : T("saved"));
		if (Group(c, col, "camera.scenekeys.quick", T("KEYS & HISTORY"), true, quickSummary)) QuickGroup(c, col, all);

		if (Group(c, col, "camera.scenekeys.tod", T("TIME OF DAY"), false, T("Key a look at this tick"))) TimeOfDayGroup(c, col);

		if (g) {
			const Counts n = CountGroup(m, *g);
			const char* sum = (n.on || n.keys) ? Own(std::string(TF("{0} of {1} on", n.on, (int)g->props.size())) + kDot + Keys(n.keys))
				: T("Nothing animated");
			if (Group(c, col, "camera.scenekeys.props", T(g->title.c_str()), true, sum)) {
				PropsQuickBar(c, col, all, g->family);
				PropertyRows(c, col, *g);
			}
		} else if (o) {
			const Counts n = CountObject(m, *o);
			const char* sum = (n.on || n.keys) ? Own(std::string(TF("{0} of {1} on", n.on, o->count)) + kDot + Keys(n.keys))
				: T("Nothing animated");
			if (Group(c, col, "camera.scenekeys.props", o->name.c_str(), true, sum)) {
				PropsQuickBar(c, col, all, 3);
				ObjectPropertyRows(c, col, *o);
			}
		} else if (GroupOnTab("camera.scenekeys.props")) {
			NoteRow(col, T("No properties"));
		}
	}

	bool Escape(PanelCtx&) override {
		const double now = ImGui::GetTime();
		const bool rowArmed = m_offIdx >= 0 && (now - m_offAt < 3.0);
		const bool allArmed = now - m_offAllAt < 3.0;
		m_offIdx = -1;
		m_offAllAt = -100.0;
		return rowArmed || allArmed;
	}
	void Leave(PanelCtx&) override {
		m_offIdx = -1;
		m_offAllAt = -100.0;
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const SM& m = c.m.sceneKeys;
		const Counts all = CountAll(m);
		s.mode = T("SCENE KEYS");
		s.badge = m.save == SM::Save::Failed ? T("Save failed") : nullptr;
		s.headline = all.on ? Strips(all.on) : T("Nothing animated");
		s.headlineNote = all.on ? Keys(all.keys) : nullptr;
		s.detail = m.save == SM::Save::Saving ? T("Saving\xE2\x80\xA6") : (m.save == SM::Save::Failed ? T("Save failed") : T("Saved"));
	}

private:
	char m_search[48] = {};
	bool m_onlyOn = false;
	int m_offIdx = -1;
	double m_offAt = -100.0;
	double m_offAllAt = -100.0;

	static int Selected(PanelCtx& c) {
		const int n = (int)c.m.sceneKeys.groups.size() + (int)c.m.sceneKeys.objects.size();
		if (n == 0) return -1;
		return std::clamp((int)std::lround(c.Value("camera.scenekeys.group", 0.0f)), 0, n - 1);
	}
	static const SM::Group* CurrentGroup(PanelCtx& c) {
		const int i = Selected(c);
		return (i >= 0 && i < (int)c.m.sceneKeys.groups.size()) ? &c.m.sceneKeys.groups[(size_t)i] : nullptr;
	}
	static const SM::Object* CurrentObject(PanelCtx& c) {
		const int i = Selected(c);
		const int g = (int)c.m.sceneKeys.groups.size();
		return (i >= g && i < g + (int)c.m.sceneKeys.objects.size()) ? &c.m.sceneKeys.objects[(size_t)(i - g)] : nullptr;
	}

	// Quick action bar on the Properties tab: Key every strip + Viewfinder Timeline / Config jump.
	static void PropsQuickBar(PanelCtx& c, Column& col, const Counts& all, int family) {
		const bool vfTl = c.ui.layout == Layout::Viewfinder && !c.ui.timelineExpanded;
		const char* labels[2] = { T("Key every strip"), vfTl ? T("Open Timeline") : FamilyName(family) };
		const ButtonKind kinds[2] = { all.on > 0 ? ButtonKind::Primary : ButtonKind::Plain, ButtonKind::Quiet };
		const bool enabled[2] = { all.on > 0, true };
		const int b = ButtonsRow("qbar", col, "", labels, kinds, 2, enabled);
		if (b == 0) c.act.Run("mirv_filmmaker scenekeys add");
		else if (b == 1) {
			if (vfTl) { c.ui.timelineExpanded = true; c.ui.Touch(); }
			else if (family < 3) NavigateTo(c, FamilySectionKey(family));
			else NavigateTo(c, "config.look", nullptr, 6);
		}
		col.Gap(4.0f);
	}

	// ----------------------------------------------------------------------------------- Keys & history
	void QuickGroup(PanelCtx& c, Column& col, const Counts& all) {
		const SM& m = c.m.sceneKeys;
		{
			// Scene keys are layers on the one timeline, next to the camera path. Studio always shows it;
			// Viewfinder folds it into a strip, so there the first button opens it.
			const char* labels[] = { T("Key every strip"), T("Open Timeline") };
			const ButtonKind kinds[] = { all.on > 0 ? ButtonKind::Primary : ButtonKind::Plain, ButtonKind::Plain };
			const bool enabled[] = { all.on > 0, !c.ui.timelineExpanded };
			const int b = ButtonsRow("tools", col, "", labels, kinds, c.ui.layout == Layout::Viewfinder ? 2 : 1, enabled);
			if (b == 0) c.act.Run("mirv_filmmaker scenekeys add");
			if (b == 1) { c.ui.timelineExpanded = true; c.ui.Touch(); }
		}
		// ONE line: what is on, and whether it is saved.
		{
			std::string text = all.on ? std::string(Strips(all.on)) + kDot + Keys(all.keys) : std::string(T("Nothing on \xC2\xB7 every property follows CONFIG"));
			text += std::string(kDot) + (m.save == SM::Save::Saving ? T("Saving\xE2\x80\xA6") : m.save == SM::Save::Failed ? T("Save failed") : T("Saved"));
			if (!m.error.empty()) text += kDot + m.error;
			NoteRow(col, text.c_str(), m.save == SM::Save::Failed ? Ink::Danger : Ink::Muted);
		}
		{
			// Turning everything off removes every strip and key; a second press within three seconds
			// confirms (undo brings them back).
			const double now = ImGui::GetTime();
			const bool armed = now - m_offAllAt < 3.0;
			const char* labels[] = { T("Delete selected keys"), Either(armed, T("Click again to confirm"), T("Turn everything off")) };
			const ButtonKind kinds[] = { ButtonKind::Plain, armed ? ButtonKind::DangerFill : ButtonKind::Danger };
			const bool enabled[] = { m.selCount > 0, all.on > 0 || all.keys > 0 };
			const int b = ButtonsRow("clear", col, "", labels, kinds, 2, enabled);
			if (b == 0) c.act.Run("mirv_filmmaker scenekeys delsel");
			if (b == 1) {
				if (armed) { c.act.Run("mirv_filmmaker scenekeys clear all"); m_offAllAt = -100.0; }
				else m_offAllAt = now;
			}
		}
	}

	// ----------------------------------------------------------------------------------- Time of day
	static void TimeOfDayGroup(PanelCtx& c, Column& col) {
		static const char* const kNames[] = { "dawn", "day", "golden", "dusk", "night", "moonlit" };
		const char* labels[] = { T("Dawn"), T("Day"), T("Golden"), T("Dusk"), T("Night"), T("Moonlit") };
		for (int row = 0; row < 2; ++row) {
			ImGui::PushID(row);
			const int b = ButtonsRow("tod", col, "", labels + row * 3, nullptr, 3);
			ImGui::PopID();
			if (b >= 0) c.act.Run("mirv_filmmaker scenekeys macro %s", kNames[row * 3 + b]);
		}
		NoteRow(col, T("Keys the lighting, sky and fog at this tick. Edit or delete the keys in GRAPH."), Ink::Faint);
	}

	// ----------------------------------------------------------------------------------- Properties
	void PropertyRows(PanelCtx& c, Column& col, const SM::Group& g) {
		const SM& m = c.m.sceneKeys;
		const int tick = c.m.demo.tick;
		const bool searching = m_search[0] != '\0';
		const bool groupTitleMatches = searching && ContainsI(T(g.title.c_str()), m_search);
		auto propVisible = [&](const SM::Property& p) {
			if (m_onlyOn && !p.on && p.keys.empty()) return false;
			if (searching && !groupTitleMatches && !ContainsI(T(p.label.c_str()), m_search)) return false;
			return true;
		};
		std::vector<int> extras;
		int drawn = 0;
		for (int i : g.props) {
			const SM::Property& p = m.props[(size_t)i];
			if (!propVisible(p)) continue;
			if (p.common || searching) { PropertyRow(c, col, i, tick); ++drawn; }
			else extras.push_back(i);
		}
		if (extras.empty()) {
			if (drawn == 0 && (searching || m_onlyOn)) {
				if (EmptyState("skpzero", col, Icon::Search, T("No matches"), nullptr, searching ? T("Clear search") : T("Show all"))) {
					m_search[0] = '\0';
					m_onlyOn = false;
				}
			}
			return;
		}
		// What CONFIG itself shows is listed by default; the rest sits under More settings. Properties
		// that are on or keyed are listed either way. Hide the drawer header when hidden == 0.
		bool& more = c.Flag(Fmt("camera.scenekeys.more.%s", g.id.c_str()), false);
		int hidden = 0;
		for (int i : extras) {
			const SM::Property& p = m.props[(size_t)i];
			if (!p.on && p.keys.empty()) ++hidden;
		}
		if (hidden > 0) {
			const Rect r = col.Row(Metric::SectionH - 4.0f);
			ImGui::PushID("more");
			const ImGuiID id = ImGui::GetID("btn");
			ImGui::ItemAdd(ImRect(r.min, r.max), id);
			bool hovered = false, held = false;
			if (ImGui::ButtonBehavior(ImRect(r.min, r.max), id, &hovered, &held)) { more = !more; c.ui.Touch(); }
			ImGui::PopID();
			ImDrawList* dl = ImGui::GetWindowDrawList();
			dl->AddRectFilled(r.min, r.max, hovered ? Wash(0x0c) : Wash(0x05), S(3.0f));
			DrawIcon(dl, more ? Icon::Minus : Icon::Plus, ImVec2(r.min.x + S(14.0f), r.Center().y), S(12.0f), Ink::Muted, 2.0f);
			TextIn(dl, FontRole::BodyStrong, Rect(r.min.x + S(30.0f), r.min.y, r.max.x, r.max.y), hovered ? Ink::Strong : Ink::Soft,
				more ? T("Fewer settings") : T("More settings"), 0.0f);
			if (!more) TextIn(dl, FontRole::NumSmall, Rect(r.min.x, r.min.y, r.max.x - S(10.0f), r.max.y), Ink::Faint, Fmt("%d", hidden), 1.0f);
		}
		for (int i : extras) {
			const SM::Property& p = m.props[(size_t)i];
			if (more || hidden == 0 || p.on || !p.keys.empty()) PropertyRow(c, col, i, tick);
		}
	}

	void ObjectPropertyRows(PanelCtx& c, Column& col, const SM::Object& o) {
		const SM& m = c.m.sceneKeys;
		const int tick = c.m.demo.tick;
		for (int i = o.first; i < o.first + o.count && i < (int)m.props.size(); ++i) {
			const SM::Property& p = m.props[(size_t)i];
			if (m_onlyOn && !p.on && p.keys.empty()) continue;
			PropertyRow(c, col, i, tick);
		}
	}

	// One line per property: diamond, name, state. The whole row is the hit target, the switch says on
	// or off at a glance.
	void PropertyRow(PanelCtx& c, Column& col, int index, int tick) {
		const SM::Property& p = c.m.sceneKeys.props[(size_t)index];
		const Rect r = col.Row(40.0f);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		ImGui::PushID(index);
		const float swW = S(Metric::SwitchW) + S(14.0f);
		const Rect hit(r.min.x, r.min.y, r.max.x - swW, r.max.y);
		const ImGuiID id = ImGui::GetID("row");
		ImGui::ItemAdd(ImRect(hit.min, hit.max), id);
		bool hovered = false, held = false;
		const bool pressed = ImGui::ButtonBehavior(ImRect(hit.min, hit.max), id, &hovered, &held);

		// Armed for removal: a second press turns a keyed property off and removes its keys.
		const bool armed = m_offIdx == index && ImGui::GetTime() - m_offAt < 3.0;
		dl->AddRectFilled(r.min, r.max, armed ? Ink::DangerTint : (hovered ? Wash(0x0c) : Wash(0x05)), S(3.0f));
		if (armed) dl->AddRect(r.min, r.max, Ink::DangerLine, S(3.0f), 0, 1.0f);
		const float cy = r.Center().y;
		Diamond(dl, ImVec2(r.min.x + S(15.0f), cy), S(6.0f), p.on ? Acc().base : Ink::Soft, p.on, 1.5f);

		RowState st = armed ? RowState{ T("Click again to confirm"), Ink::Danger } : StateOf(p, tick);

		const float nameH = TextSize(FontRole::BodyStrong, "Ag").y, stateH = TextSize(FontRole::Small, "Ag").y;
		const float top = cy - (nameH + stateH) * 0.5f;
		const float x = r.min.x + S(30.0f);
		char nb[256];
		const std::string label = T(p.label.c_str());
		Text(dl, FontRole::BodyStrong, ImVec2(x, top), Ink::Body, Ellipsize(FontRole::BodyStrong, label.c_str(), hit.max.x - x - S(8.0f), nb, sizeof(nb)));
		Text(dl, FontRole::Small, ImVec2(x, top + nameH), st.color, st.text.c_str());
		Tooltip(TF("Animate {0} in the Scene Graph", label.c_str()));

		bool on = p.on;
		const bool sw = Switch("sw", Rect(r.max.x - S(14.0f) - S(Metric::SwitchW), r.min.y, r.max.x - S(14.0f), r.max.y), on);
		if (pressed || sw) Toggle(c, p, index);
		ImGui::PopID();
	}

	// Turning a property off removes its keys with it (`scenekeys clear <id>` disarms as well), so on
	// and off mean exactly one thing: is this property animated? Keys are never left behind driving the
	// scene from a row that reads off. A keyed property asks for a second press first.
	void Toggle(PanelCtx& c, const SM::Property& p, int index) {
		const double now = ImGui::GetTime();
		if (p.on && !p.keys.empty()) {
			if (m_offIdx == index && now - m_offAt < 3.0) {
				c.act.Run("mirv_filmmaker scenekeys clear %s", p.id.c_str());
				m_offIdx = -1;
			} else {
				m_offIdx = index;
				m_offAt = now;
			}
			return;
		}
		c.act.Run("mirv_filmmaker scenekeys strip %s %s", p.id.c_str(), p.on ? "off" : "on");
	}
};

} // namespace

Section* MakeSceneKeysSection() {
	static SceneKeysSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
