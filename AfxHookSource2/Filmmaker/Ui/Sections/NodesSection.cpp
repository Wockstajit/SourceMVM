// Config › Nodes: the effect node graph (EffectNodes.h, Docs/features/effect-nodes.md). This replaces the
// NODES tab of the Panorama Config panel (ConfigHudNodesTabJs.h) with the same controls and the same
// console lines:
//
//   list       EFFECT NODES with its on/off switch and active-step count in the head; the starter
//              presets, Open/Close Graph Editor and Reset; the graph's nodes (each with its own switch);
//              and the searchable Add node list.
//   head       the selected node: its name, kind and type; Duplicate and Delete.
//   inspector  NODE INSPECTOR: the node's settings; Mask input connection (Full frame or a mask node).
//   overlay    the graph editor over the game picture (NodesGraph.cpp).
//
// Rules kept from the Panorama tab: Final Output cannot be duplicated, deleted or switched off; Reset is
// unavailable while the graph is off. A row that does not apply is disabled in place (the tab hid them).

#include "ConfigCameraUi.h"
#include "EffectsButtonRow.h"
#include "NodesGraph.h"

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

using Node = NodesModel::Node;
using namespace NodesData;

constexpr const char* kTip = TX("Connects depth ranges, sky masks, fog masks, and player mattes to grades, glows, outlines, and distortions.");

const TypeInfo* TypeOf(const std::string& token) {
	for (const TypeInfo& t : Types())
		if (token == t.token) return &t;
	return nullptr;
}

// The node's type in words: "Color Grade", "Output".
const char* TypeName(const Node& n) {
	if (n.Output()) return T("Output");
	const TypeInfo* t = TypeOf(n.type);
	return t ? T(t->name) : n.type.c_str();
}

// A caption between the list's blocks ("GRAPH NODES"), as the Config Camera list sets its groups.
void ListCaption(Column& col, const char* text) {
	const Rect r = col.Take(26.0f, true);
	const float ty = r.min.y + (r.H() - TextSize(FontRole::Tiny, "A").y) * 0.5f + S(2.0f);
	Caption(ImGui::GetWindowDrawList(), ImVec2(r.min.x + S(14.0f), ty), Ink::Faint, text, 1.6f, FontRole::Tiny);
}

// One row of the Add node box, hit-tested only where the box shows it.
bool BoxRow(const char* id, const Rect& r, const Rect& box, bool* hovered) {
	const ImRect hit(ImVec2(r.min.x, std::max(r.min.y, box.min.y)), ImVec2(r.max.x, std::min(r.max.y, box.max.y)));
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(hit, iid);
	bool held = false;
	return ImGui::ButtonBehavior(hit, iid, hovered, &held);
}

// The Add node box's rows: a category head, or one type under it (or under a search).
struct AddRow {
	Cat cat;
	const TypeInfo* type;  // null on a category head
	int count;             // a head's matching types
};

constexpr float kAddRowH = 26.0f;
constexpr int kAddRowsShown = 10;

class NodesSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Config; }
	const char* Key() const override { return "config.nodes"; }
	const char* Label() const override { return TX("Nodes"); }
	Icon RailIcon() const override { return Icon::Nodes; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }
	const char* ListTitle(PanelCtx&) override { return T("EFFECT NODES"); }
	const char* ListNote(PanelCtx& c) override {
		const NodesModel& m = c.m.nodes;
		return m.on ? TF("{0} active steps", m.steps) : T("Off");
	}
	float ListActionsWidth(PanelCtx&) override { return S(Metric::SwitchW) + S(6.0f); }
	void ListActions(PanelCtx& c, const Rect& r) override {
		bool on = c.m.nodes.on;
		if (Switch("nodes.on", r, on)) c.act.Run("mirv_filmmaker nodes toggle");
		Tooltip(T(kTip));
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		NodesGraph::Sync(c);
		const NodesModel& m = c.m.nodes;
		ImDrawList* dl = ImGui::GetWindowDrawList();
		Column col(area, scroll);
		col.Gap(6.0f);

		// Starter presets: a dropdown that shows the preset the graph was last loaded from.
		const std::vector<Preset>& presets = Presets();
		std::vector<const char*> names;
		names.reserve(presets.size());
		int current = -1;
		for (size_t i = 0; i < presets.size(); ++i) {
			names.push_back(T(presets[i].name));
			if (m.preset == presets[i].key) current = (int)i;
		}
		// The name over the field, so a preset's name gets the list's whole width.
		CfgCam::RowCaption(col.Take(20.0f), T("Starter presets"), true);
		const int pick = CfgCam::PickRow(col, "preset", "", names.data(), (int)names.size(), current, T("Choose\xE2\x80\xA6"));
		// Loading a preset, or Reset, over an edited graph asks first (non-persisted transient state).
		if (!m.edited || m_replaceAsk >= (int)presets.size()) m_replaceAsk = -1;
		if (pick >= 0) {
			if (m.edited) m_replaceAsk = pick;
			else c.act.Run("mirv_filmmaker nodes preset %s", presets[(size_t)pick].key);
		}

		// The graph editor (ButtonKind::Toggled when open — never Primary) and the graph's Reset.
		const bool open = NodesGraph::IsOpen(c);
		const char* openLbl = open ? T("Close Graph Editor") : T("Open Graph Editor");
		const char* resetLbl = T("Reset");
		const bool resetEn = m.on || m.edited;
		const float avail = col.Right() - col.Left();
		const float gap = S(6.0f);
		const float ow = ButtonWidth(openLbl), rw = ButtonWidth(resetLbl);
		if (ow + rw + gap <= avail) {
			const Rect row = col.Row(Surf().controlH);
			const float w0 = std::max(ow, avail - rw - gap);
			if (Button("open", Rect(row.min.x, row.min.y, row.min.x + w0, row.max.y), openLbl,
				open ? ButtonKind::Toggled : ButtonKind::Plain))
				NodesGraph::SetOpen(c, !open);
			if (Button("reset", Rect(row.min.x + w0 + gap, row.min.y, row.max.x, row.max.y), resetLbl,
				ButtonKind::Quiet, resetEn)) {
				if (m.edited) m_replaceAsk = -2;
				else c.act.Run("mirv_filmmaker nodes reset");
			}
		} else {
			if (Button("open", col.Row(Surf().controlH), openLbl, open ? ButtonKind::Toggled : ButtonKind::Plain))
				NodesGraph::SetOpen(c, !open);
			if (Button("reset", col.Row(Surf().controlH), resetLbl, ButtonKind::Quiet, resetEn)) {
				if (m.edited) m_replaceAsk = -2;
				else c.act.Run("mirv_filmmaker nodes reset");
			}
		}
		if (m_replaceAsk != -1) {
			const int r = ConfirmRow(col, "replace", T("Replace the current graph?"), m_replaceAsk == -2 ? T("Reset") : T("Replace"));
			if (r == 1) {
				if (m_replaceAsk == -2) c.act.Run("mirv_filmmaker nodes reset");
				else c.act.Run("mirv_filmmaker nodes preset %s", presets[(size_t)m_replaceAsk].key);
			}
			if (r != 0) m_replaceAsk = -1;
		}

		// The graph's nodes. Dynamic ListRowHeight prevents clipping long translated names; when the
		// master Effect Nodes switch is OFF, child switches render disabled/desaturated (GAZE-07)
		// while rows remain selectable so users can still inspect nodes.
		col.Gap(4.0f);
		ListCaption(col, T("Graph nodes"));
		const int sel = NodesGraph::SelectedId(m);
		const float clipMinY = dl->GetClipRectMin().y;
		const float clipMaxY = dl->GetClipRectMax().y;
		for (const Node& n : m.nodes) {
			const std::string meta = std::string(TagOf(n)) + " \xC2\xB7 " + TypeName(n);
			const bool hasSw = !n.Output();
			bool on = n.enabled;
			bool toggled = false;
			ListRowSpec spec;
			spec.name = T(n.label.c_str());
			spec.meta = meta.c_str();
			spec.selected = n.id == sel;
			spec.marker = ListRowSpec::Marker::Square;
			spec.markerColor = (m.on && n.enabled) ? AccentOf(n) : Fade(AccentOf(n), m.on ? 0.40f : 0.30f);
			spec.hasSwitch = hasSw;
			spec.switchOn = &on;
			spec.switchChanged = &toggled;
			const float h = std::max(S(Metric::ListRowH), ListRowHeight(spec, area.W()));
			const Rect rowR = col.Take(h / Scale(), true);
			if (rowR.max.y < clipMinY || rowR.min.y > clipMaxY) continue;
			ImGui::PushID(n.id);
			bool clicked = false;
			if (m.on || !hasSw) {
				clicked = ListRow("node", rowR, spec);
			} else {
				const float swW = S(Metric::SwitchW) + S(14.0f);
				const Rect bodyR(rowR.min.x, rowR.min.y, rowR.max.x - swW, rowR.max.y);
				if (spec.selected) dl->AddRectFilled(ImVec2(bodyR.max.x, rowR.min.y), rowR.max, Acc().tint);
				spec.hasSwitch = false;
				clicked = ListRow("node", bodyR, spec);
				Switch("sw", Rect(rowR.max.x - S(14.0f) - S(Metric::SwitchW), rowR.min.y, rowR.max.x - S(14.0f), rowR.max.y), on, false);
			}
			ImGui::PopID();
			if (clicked && n.id != sel) c.act.Run("mirv_filmmaker nodes select %d", n.id);
			if (toggled) c.act.Run("mirv_filmmaker nodes enable %d %d", n.id, n.enabled ? 0 : 1);
		}

		// Add node: After Effects' Effects & Presets. A compact box about ten rows tall that scrolls on its
		// own; each category folds open and shut on its head, and a search lists every match flat.
		col.Gap(8.0f);
		ListCaption(col, T("Add node"));
		SearchField("search", col.Row(30.0f), m_query, (int)sizeof(m_query), T("Search"), nullptr);
		if (m_query[0] && ImGui::IsItemDeactivated()
			&& (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
			for (const TypeInfo& ty : Types()) {
				if (TypeMatches(ty, m_query)) {
					c.act.Run("mirv_filmmaker nodes add %s", ty.token);
					break;
				}
			}
		}
		AddBox(c, col, dl);
		col.Gap(8.0f);
		return col.Used();
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const NodesModel& m = c.m.nodes;
		const Node* sel = m.Find(NodesGraph::SelectedId(m));
		if (!sel) {
			h.caption = T("NODE INSPECTOR");
			h.title = T("Select a node");
			h.titleNote = nullptr;
			h.summary = nullptr;
			return;
		}
		const TypeInfo* ty = TypeOf(sel->type);
		m_caption = sel->Output() ? std::string(T("Output")) : std::string(ty ? T(CatName(ty->cat)) : "");
		m_title = T(sel->label.c_str());
		m_summary = std::string(TagOf(*sel)) + " \xC2\xB7 " + TypeName(*sel);
		if (!sel->Output()) m_summary += std::string(" \xC2\xB7 ") + (sel->enabled ? T("On") : T("Off"));
		h.caption = m_caption.c_str();
		h.title = m_title.c_str();
		h.titleNote = nullptr;
		h.summary = m_summary.c_str();
	}

	float HeadActionsWidth(PanelCtx& c) override {
		const NodesModel& m = c.m.nodes;
		const Node* sel = m.Find(NodesGraph::SelectedId(m));
		float w = ButtonWidth(T("Duplicate")) + S(8.0f) + ButtonWidth(T("Delete"));
		if (sel && !sel->Output()) w += S(8.0f) + S(Metric::SwitchW) + S(6.0f);
		return w;
	}

	void HeadActions(PanelCtx& c, const Rect& r) override {
		const NodesModel& m = c.m.nodes;
		const Node* sel = m.Find(NodesGraph::SelectedId(m));
		const bool can = sel && !sel->Output();
		const float h = S(Surf().controlH), y = r.Center().y - h * 0.5f;
		float x = r.max.x;
		if (can) {
			bool on = sel->enabled;
			const float sw = S(Metric::SwitchW) + S(6.0f);
			if (Switch("node.on", Rect(x - sw, r.min.y, x, r.max.y), on, m.on))
				c.act.Run("mirv_filmmaker nodes enable %d %d", sel->id, sel->enabled ? 0 : 1);
			Tooltip(sel->enabled ? T("Off") : T("On"), "Ctrl+B");
			x -= sw + S(8.0f);
		}
		const float dw = ButtonWidth(T("Delete"));
		if (Button("delete", Rect(x - dw, y, x, y + h), T("Delete"), ButtonKind::Danger, can) && can)
			c.act.Run("mirv_filmmaker nodes remove %d", sel->id);
		x -= dw + S(8.0f);
		const float uw = ButtonWidth(T("Duplicate"));
		if (Button("duplicate", Rect(x - uw, y, x, y + h), T("Duplicate"), ButtonKind::Plain, can) && can)
			c.act.Run("mirv_filmmaker nodes duplicate %d", sel->id);
	}

	// ------------------------------------------------------------------------------------- inspector
	void Inspector(PanelCtx& c, Column& col) override {
		NodesGraph::Sync(c);
		NodesGraph::Keys(c);
		const NodesModel& m = c.m.nodes;
		const Node* sel = m.Find(NodesGraph::SelectedId(m));

		if (!m.on) {
			const ButtonKind ctaKind = NodesGraph::IsOpen(c) ? ButtonKind::Plain : ButtonKind::Primary;
			if (NoticeBanner("nodes.off", col, NoticeTone::Info, T("EFFECT NODES"), T(kTip), T("On"), ctaKind))
				c.act.Run("mirv_filmmaker nodes toggle");
		}

		if (Group(c, col, "config.nodes.params", T("NODE INSPECTOR"), true)) {
			if (!sel) NoteRow(col, T("Select a node"));
			else Params(c, col, *sel, m.on);
		}

		// Mask input: Full frame plus one choice per mask node. Only an effect takes one; on a mask,
		// Final Output, or no selection the group collapses into a quiet secondary drawer (A-20).
		const bool wants = sel && !sel->mask && !sel->Output();
		std::vector<const char*> labels;
		std::vector<int> ids;
		labels.push_back(T("Full frame"));
		ids.push_back(-1);
		for (const Node& q : m.nodes)
			if (q.mask) {
				labels.push_back(T(q.label.c_str()));
				ids.push_back(q.id);
			}
		int cur = -1;
		const NodesModel::Edge* wire = wants ? m.EdgeInto(sel->id, 1) : nullptr;
		if (wants) {
			cur = 0;
			for (size_t i = 1; i < ids.size(); ++i)
				if (wire && ids[i] == wire->from) cur = (int)i;
		}
		const char* summary = cur >= 0 ? labels[(size_t)cur] : nullptr;
		if (Group(c, col, "config.nodes.mask", T("Mask input connection"), wants, summary)) {
			const int pick = OptionChips("maskin", col, nullptr, labels.data(), (int)labels.size(), cur, wants && m.on);
			if (pick >= 0 && wants && m.on && pick != cur) {
				if (pick == 0) {
					if (wire) c.act.Run("mirv_filmmaker nodes disconnect %d", wire->id);
				} else {
					c.act.Run("mirv_filmmaker nodes connect %d %d 1", ids[(size_t)pick], sel->id);
				}
			}
		}
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const NodesModel& m = c.m.nodes;
		const Node* sel = m.Find(NodesGraph::SelectedId(m));
		s.mode = T("EFFECT NODES");
		s.badge = nullptr;
		m_status = sel ? T(sel->label.c_str()) : T("Select a node");
		s.headline = m_status.c_str();
		s.headlineNote = nullptr;
		s.detail = m.on ? TF("{0} active steps", m.steps) : T("Off");
	}

	int Shortcuts(PanelCtx&, const Shortcut*& out) override {
		static const Shortcut keys[] = {
			{ { "Del" }, 1, TX("Delete") },
			{ { "Ctrl", "D" }, 2, TX("Duplicate") },
			{ { "Ctrl", "B" }, 2, TX("Muted") },
			{ { "Home" }, 1, TX("Frame all") },
		};
		out = keys;
		return (int)(sizeof(keys) / sizeof(keys[0]));
	}

	bool Escape(PanelCtx& c) override {
		if (NodesGraph::Escape(c)) return true;
		if (m_replaceAsk != -1) { m_replaceAsk = -1; return true; }
		if (m_query[0]) { m_query[0] = '\0'; return true; }
		return false;
	}

	void Leave(PanelCtx&) override {
		m_replaceAsk = -1;
		m_lastParam.clear();
		NodesGraph::Leave();
	}

	void Overlay(PanelCtx& c, const Rect& game) override {
		NodesGraph::Sync(c);
		NodesGraph::Overlay(c, game);
	}

private:
	void AddBox(PanelCtx& c, Column& col, ImDrawList* dl) {
		// The rows: under a search every match, flat; otherwise each category's head, then its types when open.
		const bool searching = m_query[0] != 0;
		std::vector<AddRow> rows;
		for (int k = 0; k < (int)Cat::Count; ++k) {
			const Cat cat = (Cat)k;
			int count = 0;
			for (const TypeInfo& ty : Types())
				if (ty.cat == cat && TypeMatches(ty, m_query)) ++count;
			if (!count) continue;
			if (!searching) rows.push_back({ cat, nullptr, count });
			if (!searching && !CatOpen(c, cat)) continue;
			for (const TypeInfo& ty : Types())
				if (ty.cat == cat && TypeMatches(ty, m_query)) rows.push_back({ cat, &ty, 0 });
		}
		if (rows.empty()) {
			if (EmptyState("addempty", col, Icon::Search, T("No results"), nullptr,
				searching ? T("Clear search") : nullptr, ButtonKind::Plain)) {
				m_query[0] = '\0';
			}
			return;
		}

		const float rowH = S(kAddRowH);
		const float contentH = rowH * (float)rows.size();
		const int shownRows = std::min((int)rows.size(), kAddRowsShown);
		const Rect box = col.Take((rowH * (float)shownRows + 2.0f) / Scale());
		const Surface& sf = Surf();
		dl->AddRectFilled(box.min, box.max, sf.well, S(sf.controlRadius));
		dl->AddRect(box.min, box.max, sf.line, S(sf.controlRadius), 0, 1.0f);
		const Rect inner(box.min.x + 1.0f, box.min.y + 1.0f, box.max.x - 1.0f, box.max.y - 1.0f);

		const float scroll = BeginScroll("addbox", inner);
		const float right = inner.max.x - (contentH > inner.H() + 1.0f ? S(10.0f) : 0.0f);
		const int rn = (int)rows.size();
		const int first = std::max(0, (int)std::floor(scroll / rowH));
		const int last = std::min(rn, std::max(0, (int)std::ceil((scroll + inner.H()) / rowH)));
		for (int i = first; i < last; ++i) {
			const float y = inner.min.y - scroll + rowH * (float)i;
			const Rect r(inner.min.x, y, right, y + rowH);
			const AddRow& row = rows[(size_t)i];
			bool hovered = false;
			ImGui::PushID(i);
			if (!row.type) {
				// A category head: the fold arrow, the name, and how many types it holds.
				bool& openRef = CatOpen(c, row.cat);
				const bool open = openRef;
				if (BoxRow("cat", r, inner, &hovered)) openRef = !open;
				if (hovered) dl->AddRectFilled(r.min, r.max, Wash(0x0a));
				DrawIcon(dl, open ? Icon::ChevronDown : Icon::ChevronRight, ImVec2(r.min.x + S(14.0f), r.Center().y), S(10.0f), Ink::Faint, 2.0f);
				const std::string count = std::to_string(row.count);
				const float cw = TextSize(FontRole::Tiny, count.c_str()).x;
				TextIn(dl, FontRole::SmallStrong, Rect(r.min.x + S(26.0f), r.min.y, r.max.x - cw - S(14.0f), r.max.y), Ink::Body, T(CatName(row.cat)), 0.0f);
				TextIn(dl, FontRole::Tiny, Rect(r.max.x - cw - S(8.0f), r.min.y, r.max.x - S(8.0f), r.max.y), Ink::Faint, count.c_str(), 1.0f);
			} else {
				// A type: its colour square and name, indented under its head; a click adds it to the graph.
				ImGui::PushID(row.type->token);
				if (BoxRow("add", r, inner, &hovered)) c.act.Run("mirv_filmmaker nodes add %s", row.type->token);
				ImGui::PopID();
				if (hovered) {
					dl->AddRectFilled(r.min, r.max, Wash(0x0e));
					Tooltip(T("Add to the graph"));
				}
				const ImU32 color = row.type->mask ? kMaskColor : kFxColor;
				const float x = r.min.x + (searching ? S(14.0f) : S(30.0f));
				const float q = S(4.0f);
				dl->AddRectFilled(ImVec2(x - q, r.Center().y - q), ImVec2(x + q, r.Center().y + q), color, S(1.5f));
				TextIn(dl, FontRole::Small, Rect(x + S(12.0f), r.min.y, r.max.x - S(26.0f), r.max.y), hovered ? Ink::Strong : Ink::Body, T(row.type->name), 0.0f);
				if (hovered) DrawIcon(dl, Icon::Plus, ImVec2(r.max.x - S(14.0f), r.Center().y), S(11.0f), color, 2.2f);
			}
			ImGui::PopID();
		}
		EndScroll("addbox", inner, contentH);
	}

	// A category's fold in the Add node box, folded at first (config.nodes.cat.0 … .8).
	static bool& CatOpen(PanelCtx& c, Cat cat) { return c.Flag(Fmt("config.nodes.cat.%d", (int)cat), false); }
	// The selected node's settings, one row each: a switch, a choice, or a slider (NODE_SCHEMAS).
	void Params(PanelCtx& c, Column& col, const Node& n, bool enabled) {
		const int rows = SchemaCount(n.type);
		if (!ImGui::IsAnyItemActive()) m_lastParam.clear();
		ImGui::PushID(n.id);
		for (int i = 0; i < rows; ++i) {
			const ParamDef* def = SchemaAt(n.type, i);
			if (!def) continue;
			const ParamInfo& inf = Info(*def);
			const float cur = (inf.idx >= 0 && inf.idx < 8) ? n.p[inf.idx] : 0.0f;
			ImGui::PushID(inf.idx);
			if (inf.isBool) {
				bool on = cur > 0.5f;
				if (SwitchRow("b", col, inf.name.c_str(), on, on ? T("On") : T("Off"), enabled))
					c.act.Run("mirv_filmmaker nodes param %d %d %d", n.id, inf.idx, on ? 1 : 0);
			} else if (!inf.opts.empty()) {
				std::vector<const char*> labels;
				int selIdx = -1;
				const int r = (int)std::lround(cur);
				for (size_t k = 0; k < inf.opts.size(); ++k) {
					labels.push_back(inf.opts[k].second.c_str());
					if (inf.opts[k].first == r) selIdx = (int)k;
				}
				const int pick = OptionChips("o", col, inf.name.c_str(), labels.data(), (int)labels.size(), selIdx, enabled);
				if (pick >= 0 && pick != selIdx) c.act.Run("mirv_filmmaker nodes param %d %d %d", n.id, inf.idx, inf.opts[(size_t)pick].first);
			} else {
				float v = std::clamp(cur, inf.min, inf.max);
				SliderSpec spec;
				spec.min = inf.min;
				spec.max = inf.max;
				spec.step = CfgCam::StepOf(inf.dec);
				spec.fillFromZero = inf.min < 0.0f && inf.max > 0.0f;
				spec.hasDefault = true;
				spec.defaultValue = DefaultParam(n.type, inf.idx);
				const std::string text = ParamText(inf, cur);
				if (SliderRow("s", col, inf.name.c_str(), v, spec, text.c_str(), enabled)) {
					const std::string line = Fmt("mirv_filmmaker nodes param %d %d %.*f", n.id, inf.idx, inf.dec, (double)v);
					if (line != m_lastParam) {
						m_lastParam = line;
						c.act.RunLine(line);
					}
				}
			}
			ImGui::PopID();
		}
		if (rows > 0) {
			col.Gap(Metric::SpaceXs);
			const bool canReset = enabled && !NodeAtDefault(n);
			if (Button("resetnode", col.Row(Surf().controlH), T("Reset"), ButtonKind::Quiet, canReset)) {
				m_lastParam.clear();
				for (int i = 0; i < rows; ++i) {
					const ParamDef* def = SchemaAt(n.type, i);
					if (!def || def->idx < 0 || def->idx >= 8) continue;
					const float dv = DefaultParam(n.type, def->idx);
					if (std::fabs(n.p[def->idx] - dv) > 1e-4f) {
						if (def->isBool) c.act.Run("mirv_filmmaker nodes param %d %d %d", n.id, def->idx, dv > 0.5f ? 1 : 0);
						else c.act.Run("mirv_filmmaker nodes param %d %d %.*f", n.id, def->idx, def->dec, (double)dv);
					}
				}
			}
		}
		ImGui::PopID();
	}

	int m_replaceAsk = -1;
	char m_query[64] = {};
	std::string m_caption, m_title, m_summary, m_status, m_lastParam;
};

} // namespace

Section* MakeConfigNodesSection() {
	static NodesSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
