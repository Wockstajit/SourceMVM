// Config › Look › SCENE OBJECTS: the outliner, the selected object's card, the rig, the menus and the
// editing keys. Port of Panorama/ConfigHudOutlinerJs.h, ConfigHudRigJs.h and the object inspectors of
// ConfigHudEnvironmentTabJs.h / ConfigHudEnvironmentStateJs.h. See LookSceneUi.h.
//
// A group is just a name stored on each member (`props set <id> group`, `environment object <id>
// group`): a group exists while something is filed under it, and its eye / camera / lock act on all
// of its members. Open groups, the multi-selection and the isolate memo are panel state only.

#include "LookSceneUi.h"
#include "RenderCommon.h"

#include "../UiFonts.h"
#include "../UiShell.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace Filmmaker {
namespace Ui {
namespace LookSc {

// ============================================================================================ commands

namespace {

void RunV(PanelCtx& c, const char* prefix, const char* fmt, va_list ap) {
	char buf[1600];
	vsnprintf(buf, sizeof(buf), fmt, ap);
	c.act.Run("%s %s", prefix, buf);
}

} // namespace

void Props(PanelCtx& c, const char* fmt, ...) { va_list ap; va_start(ap, fmt); RunV(c, "mirv_filmmaker props", fmt, ap); va_end(ap); }
void Env(PanelCtx& c, const char* fmt, ...) { va_list ap; va_start(ap, fmt); RunV(c, "mirv_filmmaker environment", fmt, ap); va_end(ap); }
void Rig(PanelCtx& c, const char* fmt, ...) { va_list ap; va_start(ap, fmt); RunV(c, "mirv_filmmaker rig", fmt, ap); va_end(ap); }
void Decal(PanelCtx& c, const char* fmt, ...) { va_list ap; va_start(ap, fmt); RunV(c, "mirv_filmmaker decals", fmt, ap); va_end(ap); }
void Alt(PanelCtx& c, const char* fmt, ...) { va_list ap; va_start(ap, fmt); RunV(c, "mirv_filmmaker altenv", fmt, ap); va_end(ap); }

bool IsEffect(const std::string& model) {
	if (model.size() < 5) return false;
	std::string tail = model.substr(model.size() - 5);
	for (char& ch : tail) ch = (char)std::tolower((unsigned char)ch);
	return tail == ".vpcf";
}

namespace {

bool ContainsI(const std::string& hay, const char* needle) {
	if (!needle || !*needle) return true;
	const size_t nlen = std::strlen(needle);
	if (nlen > hay.size()) return false;
	const size_t limit = hay.size() - nlen;
	for (size_t i = 0; i <= limit; ++i) {
		size_t j = 0;
		while (j < nlen && std::tolower((unsigned char)hay[i + j]) == std::tolower((unsigned char)needle[j])) ++j;
		if (j == nlen) return true;
	}
	return false;
}

bool IsRiggedObj(const SO& m, int id) {
	const SO::Rig* r = m.FindRig(id);
	return r && (r->attached || r->animated);
}

void SafeRemoveOne(PanelCtx& c, const SO& m, const Item& it) {
	if (it.locked) return;
	if (!it.prop && IsRiggedObj(m, it.id)) {
		Confirm(TF("Remove {0}", 1), TN(1, "This removes {0} object from the scene.", "This removes {0} objects from the scene."), T("Remove"),
			[it](PanelCtx& cc) { RemoveAll(cc, { it }); });
		return;
	}
	RemoveAll(c, { it });
}

} // namespace

State& St() {
	static State s;
	return s;
}

// ============================================================================================ rows

void SubHead(Column& col, const char* text) {
	col.Gap(6.0f);
	const Rect r = col.Take(22.0f);
	Caption(ImGui::GetWindowDrawList(), ImVec2(r.min.x, r.Center().y - S(6.0f)), Ink::Muted, text);
	col.Gap(2.0f);
}

void Note(Column& col, const char* text, ImU32 color) {
	if (text && *text) NoteRow(col, text, color);
}

int ButtonRow(Column& col, const char* id, const char* const* labels, int n, const ButtonKind* kinds, const bool* enabled,
	const char* const* tips) {
	const float gap = S(6.0f);
	const float avail = col.Right() - col.Left();
	float widest = 0.0f;
	for (int i = 0; i < n; ++i) widest = std::max(widest, ButtonWidth(labels[i]));
	// Fit beats alignment: fewer buttons per line when the captions need it.
	int per = n;
	while (per > 1 && (avail - gap * (float)(per - 1)) / (float)per < widest) --per;
	const float w = (avail - gap * (float)(per - 1)) / (float)per;
	int hit = -1;
	ImGui::PushID(id);
	for (int i = 0; i < n; i += per) {
		const Rect row = col.Row(Surf().controlH);
		for (int k = 0; k < per && i + k < n; ++k) {
			const int j = i + k;
			const float x = row.min.x + (w + gap) * (float)k;
			ImGui::PushID(j);
			if (Button("b", Rect(x, row.min.y, x + w, row.max.y), labels[j], kinds ? kinds[j] : ButtonKind::Plain, enabled ? enabled[j] : true))
				hit = j;
			if (tips && tips[j] && *tips[j]) Tooltip(tips[j]);
			ImGui::PopID();
		}
	}
	ImGui::PopID();
	return hit;
}

bool Slider(PanelCtx&, Column& col, const char* id, const char* label, float cur, float lo, float hi, int decimals,
	const char* unit, const char* tip, bool enabled, float& out) {
	CfgCam::SliderDef d{ id, label, lo, hi, decimals, unit, false, tip };
	d.zeroFill = lo < 0.0f && hi > 0.0f;
	return CfgCam::ValueRow(col, d, cur, out, enabled);
}

bool ColourRow(Column& col, const char* id, const char* label, const float cur[3], float out[3]) {
	State& s = St();
	ImGui::PushID(id);
	const Rect row = col.Row();
	const float lw = CfgCam::LabelWidth(label);
	CfgCam::RowCaption(row, label, true);
	const Rect bar(row.min.x + lw, row.min.y + S(5.0f), row.max.x - S(Metric::ValueW), row.max.y - S(5.0f));
	int r = (int)std::lround(std::clamp(cur[0], 0.0f, 1.0f) * 255.0f), g = (int)std::lround(std::clamp(cur[1], 0.0f, 1.0f) * 255.0f),
		b = (int)std::lround(std::clamp(cur[2], 0.0f, 1.0f) * 255.0f);
	const ImGuiID iid = ImGui::GetID("bar");
	const ImRect hitR(ImVec2(bar.min.x, row.min.y), row.max);
	ImGui::ItemAdd(hitR, iid);
	bool hov = false, held = false;
	if (ImGui::ButtonBehavior(hitR, iid, &hov, &held)) s.colourOpen = !s.colourOpen;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(bar.min, bar.max, IM_COL32(r, g, b, 255), S(3.0f));
	dl->AddRect(bar.min, bar.max, hov || s.colourOpen ? Wash(0x66) : Wash(0x26), S(3.0f), 0, 1.0f);
	TextIn(dl, FontRole::NumSmall, Rect(bar.max.x, row.min.y, row.max.x, row.max.y), Ink::Strong, Fmt("#%02X%02X%02X", r, g, b), 1.0f);
	out[0] = cur[0]; out[1] = cur[1]; out[2] = cur[2];
	bool changed = false;
	if (s.colourOpen) {
		static const char* const kCh[3] = { TX("Red"), TX("Green"), TX("Blue") };
		for (int i = 0; i < 3; ++i) {
			float v = std::clamp(cur[i], 0.0f, 1.0f) * 255.0f;
			SliderSpec spec;
			spec.min = 0.0f; spec.max = 255.0f; spec.step = 1.0f;
			ImGui::PushID(i);
			if (SliderRow("ch", col, T(kCh[i]), v, spec, Fmt("%d", (int)std::lround(v)))) {
				out[i] = v / 255.0f;
				changed = true;
			}
			ImGui::PopID();
		}
	}
	ImGui::PopID();
	return changed;
}

// ============================================================================================ items

std::string ObjectName(const SO::EnvObject& o) {
	if (!o.asset.empty()) return o.asset;
	if (o.kind == "point") return TF("point light {0}", o.id);
	if (o.kind == "spot") return TF("spot light {0}", o.id);
	if (o.kind == "area") return TF("area light {0}", o.id);
	if (o.IsCamera()) return TF("Camera {0}", o.id);
	return o.kind + " " + std::to_string(o.id);
}

std::vector<Item> Items(const SO& m) {
	std::vector<Item> out;
	out.reserve(m.props.size() + m.objects.size());
	for (const SO::Prop& p : m.props) {
		Item i;
		i.key = "p" + std::to_string(p.id);
		i.prop = true;
		i.id = p.id;
		i.name = p.name;
		i.kind = "asset";
		i.group = p.group;
		i.visible = p.visible;
		i.render = p.render;
		i.locked = p.locked;
		out.push_back(std::move(i));
	}
	for (const SO::EnvObject& o : m.objects) {
		Item i;
		i.key = "e" + std::to_string(o.id);
		i.id = o.id;
		i.kind = o.IsLight() ? "light" : o.IsCamera() ? "camera" : "mesh";
		i.name = ObjectName(o);
		i.group = o.group;
		i.visible = o.enabled;
		i.render = o.render;
		i.locked = o.locked;
		out.push_back(std::move(i));
	}
	return out;
}

const Item* FindItem(const std::vector<Item>& items, const std::string& key) {
	for (const Item& i : items)
		if (i.key == key) return &i;
	return nullptr;
}

namespace {

bool IsGroupKey(const std::string& k) { return k.size() > 2 && k[0] == 'g' && k[1] == ':'; }
std::string GroupOf(const std::string& k) { return IsGroupKey(k) ? k.substr(2) : std::string(); }

std::vector<Item> Members(const std::vector<Item>& items, const std::string& group) {
	std::vector<Item> out;
	for (const Item& i : items)
		if (i.group == group) out.push_back(i);
	return out;
}

std::string Quoted(const std::string& s) {
	std::string out = "\"";
	for (char ch : s)
		if (ch != '"') out += ch;
	return out + "\"";
}

} // namespace

std::vector<Item> Picked(const std::vector<Item>& items) {
	const State& s = St();
	std::vector<Item> out;
	for (const Item& i : items)
		if (s.multi.count(i.key) || (!IsGroupKey(s.sel) && s.sel == i.key)) out.push_back(i);
	return out;
}

bool IsPicked(const std::string& key) {
	const State& s = St();
	return s.sel == key || s.multi.count(key) != 0;
}

void Select(PanelCtx& c, const Item& it) {
	St().sel = it.key;
	if (it.prop) Props(c, "select %d", it.id);
	else Env(c, "select %d", it.id);
}

void SetFlag(PanelCtx& c, const Item& it, const char* field, bool on) {
	const bool vis = std::strcmp(field, "visible") == 0;
	if (it.prop) Props(c, "set %d %s %s", it.id, vis ? "visible" : field, on ? "1" : "0");
	else Env(c, "object %d %s %s", it.id, vis ? "enabled" : field, on ? "1" : "0");
}

void SetGroup(PanelCtx& c, const Item& it, const std::string& name) {
	const std::string arg = name.empty() ? std::string("-") : Quoted(name);
	if (it.prop) Props(c, "set %d group %s", it.id, arg.c_str());
	else Env(c, "object %d group %s", it.id, arg.c_str());
}

std::string NewGroupName(const std::vector<Item>& items) {
	std::set<std::string> used;
	for (const Item& i : items)
		if (!i.group.empty()) used.insert(i.group);
	int n = 1;
	while (used.count("Group " + std::to_string(n))) ++n;
	return "Group " + std::to_string(n);
}

// A console command holds about 60 arguments: the CS2 assets go 40 ids at a time; the Environment's
// lights and meshes one by one.
void RemoveAll(PanelCtx& c, const std::vector<Item>& items) {
	State& s = St();
	std::vector<int> ids;
	for (const Item& i : items)
		if (i.prop) ids.push_back(i.id);
	for (size_t b = 0; b < ids.size(); b += 40) {
		std::string line = "remove";
		for (size_t k = b; k < std::min(ids.size(), b + 40); ++k) line += " " + std::to_string(ids[k]);
		Props(c, "%s", line.c_str());
	}
	for (const Item& i : items) {
		if (!i.prop) Env(c, "remove %d", i.id);
		s.multi.erase(i.key);
	}
	s.sel.clear();
}

void Confirm(const std::string& title, const std::string& text, const std::string& ok, std::function<void(PanelCtx&)> act) {
	State& s = St();
	s.confirmTitle = title;
	s.confirmText = text;
	s.confirmOk = ok;
	s.confirmAct = std::move(act);
	ImGui::OpenPopupEx(ImHashStr("lookscene.confirm"));
}

void ConfirmRemove(PanelCtx& c, const std::vector<Item>& items, const std::string& title) {
	if (items.empty()) return;
	if (items.size() == 1) {
		RemoveAll(c, items);
		return;
	}
	const int n = (int)items.size();
	Confirm(title, TN(n, "This removes {0} object from the scene.", "This removes {0} objects from the scene."), TF("Remove {0}", n),
		[items](PanelCtx& cc) { RemoveAll(cc, items); });
}

// Isolate hides everything outside one group and remembers what was shown, so Show all puts the scene
// back exactly as it was.
void StartIsolate(PanelCtx& c, const std::vector<Item>& items, const std::string& group) {
	State& s = St();
	s.memo.clear();
	for (const Item& i : items) {
		s.memo[i.key] = i.visible;
		if (i.group != group && i.visible) SetFlag(c, i, "visible", false);
	}
	s.memoValid = true;
	s.isolate = group;
}

void EndIsolate(PanelCtx& c, const std::vector<Item>& items) {
	State& s = St();
	if (s.memoValid)
		for (const Item& i : items) {
			auto it = s.memo.find(i.key);
			if (it != s.memo.end() && it->second != i.visible) SetFlag(c, i, "visible", it->second);
		}
	s.isolate.clear();
	s.memo.clear();
	s.memoValid = false;
}

void SyncSelection(const SO& m, const std::vector<Item>& items) {
	State& s = St();
	const int ps = m.selectedProp, es = m.selectedEnv;
	// Only clear multi-selection when the backend selection changed from outside the outliner (e.g. viewport pick),
	// not when the backend echoes back an item the user just Ctrl/Shift-clicked in the outliner.
	if (ps != s.lastProp) {
		s.lastProp = ps;
		if (ps) {
			const std::string key = "p" + std::to_string(ps);
			if (s.sel != key) { s.sel = key; s.multi.clear(); }
		}
	}
	if (es != s.lastEnv) {
		s.lastEnv = es;
		if (es) {
			const std::string key = "e" + std::to_string(es);
			if (s.sel != key) { s.sel = key; s.multi.clear(); }
		}
	}
	if (!s.sel.empty() && !IsGroupKey(s.sel) && !FindItem(items, s.sel)) s.sel.clear();
	if (IsGroupKey(s.sel) && Members(items, GroupOf(s.sel)).empty()) s.sel.clear();
	if (!s.isolate.empty() && Members(items, s.isolate).empty()) { s.isolate.clear(); s.memo.clear(); s.memoValid = false; }
	for (auto it = s.multi.begin(); it != s.multi.end();)
		it = FindItem(items, *it) ? std::next(it) : s.multi.erase(it);
}

// ============================================================================================ menus

namespace {

const ImGuiID kMenuId = ImHashStr("lookscene.menu");
const ImGuiID kConfirmId = ImHashStr("lookscene.confirm");

// Builds a menu: labels are kept in the state so the items can point at them while it is open.
struct MenuBuild {
	struct Entry { bool sep; std::string label, hint; bool danger; std::function<void(PanelCtx&)> act; };
	std::vector<Entry> entries;
	void Add(const std::string& label, std::function<void(PanelCtx&)> act, const char* hint = nullptr, bool danger = false) {
		entries.push_back({ false, label, hint ? hint : "", danger, std::move(act) });
	}
	void Sep() { entries.push_back({ true, "", "", false, nullptr }); }
	void Open(ImVec2 at) {
		State& s = St();
		s.menu.clear();
		s.menuText.clear();
		s.menuActs.clear();
		s.menuText.reserve(entries.size() * 2);
		for (const Entry& e : entries) { s.menuText.push_back(e.label); s.menuText.push_back(e.hint); }
		for (size_t i = 0; i < entries.size(); ++i) {
			const Entry& e = entries[i];
			Tl::MenuItem it;
			if (e.sep) it.kind = Tl::MenuItem::Sep;
			else {
				it.label = s.menuText[i * 2].c_str();
				it.hint = e.hint.empty() ? nullptr : s.menuText[i * 2 + 1].c_str();
				it.danger = e.danger;
				it.id = (int)s.menuActs.size();
				s.menuActs.push_back(e.act);
			}
			s.menu.push_back(it);
		}
		Tl::OpenMenuAt(kMenuId, at);
	}
};

} // namespace

void OpenItemMenu(PanelCtx& c, const std::vector<Item>& items, const Item& it0, ImVec2 at) {
	const Item it = it0;
	const std::vector<Item> picked = Picked(items);
	MenuBuild mb;
	if (picked.size() > 1 && IsPicked(it.key)) {
		mb.Add(T("New group from these"), [items, picked](PanelCtx& cc) {
			const std::string name = NewGroupName(items);
			for (const Item& i : picked) SetGroup(cc, i, name);
			St().open[name] = true;
		});
		mb.Add(T("Hide these"), [picked](PanelCtx& cc) { for (const Item& i : picked) if (i.visible) SetFlag(cc, i, "visible", false); });
		mb.Add(T("Show these"), [picked](PanelCtx& cc) { for (const Item& i : picked) if (!i.visible) SetFlag(cc, i, "visible", true); });
		mb.Sep();
		const int n = (int)picked.size();
		mb.Add(TF("Remove {0} selected", n), [picked, n](PanelCtx& cc) { ConfirmRemove(cc, picked, TF("Remove {0} selected objects?", n)); }, "Del", true);
		mb.Open(at);
		return;
	}
	mb.Add(T("Duplicate"), [it](PanelCtx& cc) { if (it.prop) Props(cc, "duplicate %d", it.id); else Env(cc, "duplicate %d", it.id); }, "Ctrl+D");
	mb.Add(T("Copy"), [it](PanelCtx&) { St().clip = it.key; }, "Ctrl+C");
	if (const Item* src = FindItem(items, St().clip)) {
		const Item s = *src;
		mb.Add(T("Paste"), [s](PanelCtx& cc) { if (s.prop) Props(cc, "paste %d", s.id); else Env(cc, "duplicate %d", s.id); }, "Ctrl+V");
	}
	if (it.kind == "asset") {
		mb.Add(T("Drop to floor"), [it](PanelCtx& cc) { Props(cc, "floor %d", it.id); });
		mb.Add(T("Move to crosshair"), [it](PanelCtx& cc) { Props(cc, "here %d", it.id); });
		mb.Add(T("Stand upright"), [it](PanelCtx& cc) { Props(cc, "set %d pitch 0", it.id); Props(cc, "set %d roll 0", it.id); });
	} else {
		mb.Add(T("Edit position"), [it](PanelCtx& cc) { Env(cc, "edit start %d", it.id); });
		if (it.kind == "camera") {
			mb.Add(T("Go to camera"), [it](PanelCtx& cc) { cc.act.Run("mirv_filmmaker rig goto %d", it.id); });
			const bool through = c.m.sceneObjects.lookThrough == it.id;
			mb.Add(through ? T("Stop looking through") : T("Look through"),
				[it, through](PanelCtx& cc) { cc.act.Run("mirv_filmmaker rig lookthrough %d %s", it.id, through ? "off" : "on"); });
		}
	}
	mb.Sep();
	mb.Add(it.visible ? T("Hide") : T("Show"), [it](PanelCtx& cc) { SetFlag(cc, it, "visible", !it.visible); });
	mb.Add(it.locked ? T("Unlock") : T("Lock"), [it](PanelCtx& cc) { SetFlag(cc, it, "locked", !it.locked); });
	if (!it.locked) {
		mb.Sep();
		mb.Add(T("Remove"), [it](PanelCtx& cc) { SafeRemoveOne(cc, cc.m.sceneObjects, it); }, "Del", true);
	}
	mb.Open(at);
}

void OpenGroupMenu(PanelCtx&, const std::vector<Item>& items, const std::string& g, ImVec2 at) {
	MenuBuild mb;
	const bool iso = St().isolate == g;
	mb.Add(iso ? T("Show all") : T("Isolate"), [items, g, iso](PanelCtx& cc) {
		if (iso) EndIsolate(cc, items);
		else { if (!St().isolate.empty()) EndIsolate(cc, items); StartIsolate(cc, items, g); }
	});
	mb.Add(T("Ungroup"), [items, g](PanelCtx& cc) {
		if (St().isolate == g) EndIsolate(cc, items);
		for (const Item& i : Members(items, g)) SetGroup(cc, i, "");
		if (St().sel == "g:" + g) St().sel.clear();
	});
	mb.Sep();
	mb.Add(T("Delete group"), [items, g](PanelCtx& cc) { ConfirmRemove(cc, Members(items, g), TF("Remove the group \xE2\x80\x9C{0}\xE2\x80\x9D?", g.c_str())); },
		"Del", true);
	mb.Open(at);
}

void OpenAddMenu(PanelCtx&, ImVec2 at) {
	MenuBuild mb;
	auto add = [](const char* kind) {
		return [kind](PanelCtx& cc) { Env(cc, "add %s", kind); St().page = 0; St().multi.clear(); };
	};
	auto decal = [](const char* what) {
		return [what](PanelCtx& cc) { Decal(cc, "add %s", what); St().page = 2; };
	};
	mb.Add(T("Point light"), add("point"), T("Shines all around"));
	mb.Add(T("Spot light"), add("spot"), T("A cone of light"));
	mb.Add(T("Area light"), add("area"), T("A soft rectangle"));
	mb.Sep();
	mb.Add(T("Spot light on the camera"), add("spot camera"), T("Lights what the camera looks at"));
	mb.Add(T("Point light on the camera"), add("point camera"), T("Glows all around the camera"));
	mb.Add(T("Area light on the camera"), add("area camera"), T("A soft panel beside the lens"));
	mb.Sep();
	mb.Add(T("Camera"), add("camera"), T("A viewpoint"));
	mb.Sep();
	mb.Add(T("Text decal"), decal("text wall"), T("Project text onto a wall or floor"));
	mb.Add(T("Wall image / logo"), decal("image wall"), T("Project a PNG/JPG logo or poster"));
	mb.Add(T("Wall video"), decal("video wall"), T("Play a video projected onto a wall"));
	mb.Add(T("Arrow / Ground route"), decal("route floor"), T("Animate a painted route across the floor"));
	mb.Open(at);
}

void DrawPopups(PanelCtx& c) {
	State& s = St();
	int clicked = -1;
	// The add menu carries a hint per row, so it is wider than a row menu.
	if (Tl::BeginMenu(kMenuId, s.menu.data(), (int)s.menu.size(), S(380.0f), &clicked)) Tl::EndMenu();
	if (clicked >= 0 && clicked < (int)s.menuActs.size()) {
		auto act = s.menuActs[(size_t)clicked];
		if (act) act(c);
	}
	Tl::MenuItem items[4];
	items[0].kind = Tl::MenuItem::Head;
	items[0].label = s.confirmTitle.c_str();
	items[0].hint = s.confirmText.c_str();
	items[1].kind = Tl::MenuItem::Sep;
	items[2].label = s.confirmOk.c_str();
	items[2].danger = true;
	items[2].id = 1;
	items[3].label = T("Cancel");
	items[3].id = 0;
	const float w = std::max({ S(300.0f), TextSize(FontRole::Small, s.confirmText.c_str()).x + S(32.0f),
		TextSize(FontRole::BodyStrong, s.confirmTitle.c_str()).x + S(32.0f) });
	clicked = -1;
	if (Tl::BeginMenu(kConfirmId, items, 4, w, &clicked)) Tl::EndMenu();
	if (clicked == 1 && s.confirmAct) {
		auto act = s.confirmAct;
		s.confirmAct = nullptr;
		act(c);
	}
}

// Delete, Ctrl+D, Ctrl+C and Ctrl+V act on the outliner's selection while SCENE OBJECTS is the card on
// screen (the Decals & Media page has its own). A pasted CS2 asset hangs under the mouse like a
// placement; a light or mesh pastes as a duplicate.
void Keys(PanelCtx& c) {
	ImGuiIO& io = ImGui::GetIO();
	if (io.WantTextInput || ImGui::IsAnyItemActive() || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return;
	State& s = St();
	const SO& m = c.m.sceneObjects;
	if (s.page == 2) {
		const SO::Decal* d = m.SelectedDecal();
		if (!d) return;
		if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) Decal(c, "remove %d", d->id);
		else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) Decal(c, "duplicate %d", d->id);
		return;
	}
	const std::vector<Item> items = Items(m);
	if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
		if (const Item* src = FindItem(items, s.clip)) {
			if (src->prop) Props(c, "paste %d", src->id); else Env(c, "duplicate %d", src->id);
		}
		return;
	}
	// Delete only where the objects are listed (the outliner), never under Library or Map lights.
	const bool del = s.page == 0 && ImGui::IsKeyPressed(ImGuiKey_Delete, false);
	if (del) {
		if (IsGroupKey(s.sel)) {
			const std::string g = GroupOf(s.sel);
			ConfirmRemove(c, Members(items, g), TF("Remove the group \xE2\x80\x9C{0}\xE2\x80\x9D?", g.c_str()));
			return;
		}
		const std::vector<Item> picked = Picked(items);
		if (picked.size() > 1) {
			ConfirmRemove(c, picked, TF("Remove {0} selected objects?", (int)picked.size()));
			return;
		}
	}
	const Item* it = FindItem(items, s.sel);
	if (!it) return;
	if (del) {
		SafeRemoveOne(c, m, *it);
	} else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {
		if (it->prop) Props(c, "duplicate %d", it->id); else Env(c, "duplicate %d", it->id);
	} else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) {
		s.clip = it->key;
	}
}

// ============================================================================================ the tree

namespace {

constexpr float kRowH = 26.0f;
constexpr float kCellW = 30.0f;

Icon KindIcon(const std::string& kind) {
	if (kind == "light") return Icon::Circle;
	if (kind == "mesh") return Icon::Diamond;
	if (kind == "camera") return Icon::Camera;
	return Icon::Dot;
}
ImU32 KindColor(const std::string& kind) {
	if (kind == "light") return kKindLight;
	if (kind == "mesh") return kKindMesh;
	if (kind == "camera") return kKindCamera;
	return kKindAsset;
}

// A square icon cell; true when pressed.
bool IconCell(const char* id, const Rect& r, Icon icon, ImU32 color, const char* tip, bool slash = false) {
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(ImRect(r.min, r.max), iid);
	bool hov = false, held = false;
	const bool pressed = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hov, &held);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	if (hov) dl->AddRectFilled(r.min, r.max, Wash(0x14), S(3.0f));
	DrawIcon(dl, icon, r.Center(), S(15.0f), color, 1.8f);
	if (slash) dl->AddLine(ImVec2(r.Center().x - S(7.0f), r.Center().y + S(7.0f)), ImVec2(r.Center().x + S(7.0f), r.Center().y - S(7.0f)), color, S(1.8f));
	if (tip && *tip) Tooltip(tip);
	return pressed;
}

struct RowSpec {
	std::string key;          // item key, or "" for a group
	bool group = false, open = false, child = false;
	std::string name, kind, count;
	bool selected = false, dim = false;
	bool visible = true, render = true, locked = false;
};

enum RowHit { RowNone = 0, RowClick, RowMenu, RowToggleOpen, RowEye, RowRender, RowLock };

RowHit TreeRow(const char* id, const Rect& r, const RowSpec& o) {
	ImDrawList* dl = ImGui::GetWindowDrawList();
	RowHit hit = RowNone;
	ImGui::PushID(id);
	const float alpha = o.dim ? 0.45f : 1.0f;
	if (o.selected) dl->AddRectFilled(r.min, r.max, Fade(Acc().tint, 1.0f));
	const float cells = S(kCellW) * 3.0f;
	float x = r.min.x + S(o.group ? 4.0f : (o.child ? 34.0f : 30.0f));
	if (o.child) dl->AddLine(ImVec2(x - S(15.0f), r.min.y), ImVec2(x - S(15.0f), r.max.y), Wash(0x22), 1.0f);
	if (o.group) {
		const Rect tw(x, r.min.y, x + S(22.0f), r.max.y);
		if (IconCell("open", tw, o.open ? Icon::ChevronDown : Icon::ChevronRight, Ink::Muted, nullptr)) hit = RowToggleOpen;
		x += S(22.0f);
	}
	const Rect name(x, r.min.y + S(1.0f), r.max.x - cells, r.max.y - S(1.0f));
	const ImGuiID nid = ImGui::GetID("name");
	ImGui::ItemAdd(ImRect(name.min, name.max), nid);
	bool hov = false, held = false;
	if (ImGui::ButtonBehavior(ImRect(name.min, name.max), nid, &hov, &held)) hit = RowClick;
	if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) hit = RowMenu;
	if (hov) dl->AddRectFilled(name.min, name.max, Wash(0x0d), S(3.0f));
	float tx = name.min.x + S(6.0f);
	if (o.group) DrawIcon(dl, Icon::Folder, ImVec2(tx + S(7.0f), r.Center().y), S(15.0f), Fade(kKindGroup, alpha), 1.8f);
	else DrawIcon(dl, KindIcon(o.kind), ImVec2(tx + S(7.0f), r.Center().y), S(14.0f), Fade(KindColor(o.kind), alpha), 1.8f);
	tx += S(22.0f);
	const FontRole role = o.group ? FontRole::BodyBold : FontRole::Body;
	const float countW = o.count.empty() ? 0.0f : TextSize(FontRole::NumSmall, o.count.c_str()).x + S(8.0f);
	char buf[256];
	const char* shown = Ellipsize(role, o.name.c_str(), std::max(S(20.0f), name.max.x - tx - countW - S(4.0f)), buf, sizeof(buf));
	TextIn(dl, role, Rect(tx, r.min.y, name.max.x, r.max.y), Fade(o.selected ? Acc().base : Ink::Strong, alpha), shown, 0.0f);
	if (!o.count.empty())
		TextIn(dl, FontRole::NumSmall, Rect(tx + TextSize(role, shown).x + S(8.0f), r.min.y, name.max.x, r.max.y), Ink::Muted, o.count.c_str(), 0.0f);
	float cx = r.max.x - cells;
	if (IconCell("eye", Rect(cx, r.min.y, cx + S(kCellW), r.max.y), o.visible ? Icon::Eye : Icon::EyeOff, o.visible ? Ink::Muted : Ink::Strong,
			o.visible ? T("Hide in the view") : T("Show in the view")))
		hit = RowEye;
	cx += S(kCellW);
	if (IconCell("cam", Rect(cx, r.min.y, cx + S(kCellW), r.max.y), Icon::Camera, o.render ? Ink::Muted : kRenderOff,
			o.render ? T("Leave out of renders") : T("Put back in renders"), !o.render))
		hit = RowRender;
	cx += S(kCellW);
	if (IconCell("lock", Rect(cx, r.min.y, cx + S(kCellW), r.max.y), o.locked ? Icon::Lock : Icon::Unlock, o.locked ? kKindGroup : Ink::Faint,
			o.locked ? T("Unlock") : T("Lock: cannot be picked or dragged in the view")))
		hit = RowLock;
	ImGui::PopID();
	return hit;
}

// A click on an item row, with the modifiers held now.
void ClickItem(PanelCtx& c, const std::vector<Item>& items, const Item& it) {
	State& s = St();
	ImGuiIO& io = ImGui::GetIO();
	if (io.KeyShift && !s.anchor.empty() && s.anchor != it.key) {
		auto a = std::find(s.order.begin(), s.order.end(), s.anchor), b = std::find(s.order.begin(), s.order.end(), it.key);
		if (a != s.order.end() && b != s.order.end()) {
			if (a > b) std::swap(a, b);
			for (auto k = a; k <= b; ++k) s.multi.insert(*k);
		}
	} else if (io.KeyCtrl) {
		if (s.multi.count(it.key)) s.multi.erase(it.key); else s.multi.insert(it.key);
		if (!s.sel.empty() && !IsGroupKey(s.sel)) s.multi.insert(s.sel);
		s.anchor = it.key;
	} else {
		s.multi.clear();
		s.anchor = it.key;
	}
	(void)items;
	Select(c, it);
}

} // namespace

void OutlinerPage(PanelCtx& c, Column& col) {
	State& s = St();
	const SO& m = c.m.sceneObjects;
	const std::vector<Item> items = Items(m);
	ImDrawList* dl = ImGui::GetWindowDrawList();

	if (!items.empty()) {
		SearchField("olsearch", col.Row(Metric::SegH + 2.0f), s.outlinerQuery, (int)sizeof(s.outlinerQuery), T("Search"), nullptr);
		static const char* const kFilters[] = { TX("All"), TX("CS2 assets"), TX("Lights"), TX("Your meshes"), TX("Cameras") };
		const char* filters[5];
		for (int i = 0; i < 5; ++i) filters[i] = T(kFilters[i]);
		const Rect r = col.Row(Metric::SegH);
		int f = std::clamp(s.filter, 0, 4);
		if (Segmented("filter", r, filters, 5, f)) s.filter = f;
	}
	static const char* const kFilterKind[] = { "", "asset", "light", "mesh", "camera" };
	const bool filtered = s.filter != 0 || s.outlinerQuery[0] != '\0';
	auto match = [&](const Item& i) {
		if (s.filter != 0 && i.kind != kFilterKind[std::clamp(s.filter, 0, 4)]) return false;
		if (s.outlinerQuery[0] != '\0' && !ContainsI(i.name, s.outlinerQuery) && !ContainsI(i.group, s.outlinerQuery)) return false;
		return true;
	};

	if (!s.isolate.empty()) {
		const Rect r = col.Row(Surf().controlH + 8.0f);
		dl->AddRectFilled(r.min, r.max, Fade(kKindGroup, 0.1f), S(4.0f));
		dl->AddRect(r.min, r.max, Fade(kKindGroup, 0.45f), S(4.0f));
		const char* sa = T("Show all");
		const float bw = ButtonWidth(sa);
		TextIn(dl, FontRole::BodyBold, Rect(r.min.x + S(10.0f), r.min.y, r.max.x - bw - S(14.0f), r.max.y), kKindLight,
			TF("Isolating {0} \xE2\x80\x94 everything else is hidden", s.isolate.c_str()), 0.0f);
		const float bh = S(Surf().controlH);
		if (Button("showall", Rect(r.max.x - bw - S(4.0f), r.Center().y - bh * 0.5f, r.max.x - S(4.0f), r.Center().y + bh * 0.5f), sa))
			EndIsolate(c, items);
	}

	if (items.empty()) {
		Note(col, T("Nothing placed yet. Add CS2 assets on Assets & Lights, or a light above."));
		const char* acts[2] = { T("Library"), T("+ Add") };
		const int hit = ButtonRow(col, "emptyacts", acts, 2);
		if (hit == 0) s.page = 1;
		else if (hit == 1) OpenAddMenu(c, ImGui::GetIO().MousePos);
	} else {
		// The rows, groups first (sorted, case-insensitive), then the loose items.
		std::vector<std::string> groups;
		std::vector<const Item*> loose;
		for (const Item& i : items) {
			if (i.group.empty()) { loose.push_back(&i); continue; }
			if (std::find(groups.begin(), groups.end(), i.group) == groups.end()) groups.push_back(i.group);
		}
		std::sort(groups.begin(), groups.end(), [](const std::string& a, const std::string& b) {
			const size_t n = std::min(a.size(), b.size());
			for (size_t i = 0; i < n; ++i) {
				const int ca = std::tolower((unsigned char)a[i]);
				const int cb = std::tolower((unsigned char)b[i]);
				if (ca != cb) return ca < cb;
			}
			return a.size() < b.size();
		});
		struct Line { RowSpec spec; const Item* item; std::string group; };
		std::vector<Line> lines;
		for (const std::string& g : groups) {
			const std::vector<Item> members = Members(items, g);
			std::vector<const Item*> shown;
			for (const Item& i : items)
				if (i.group == g && match(i)) shown.push_back(&i);
			if (filtered && shown.empty()) continue;
			bool anyVisible = false, allRender = true, allLocked = true;
			for (const Item& i : members) { anyVisible |= i.visible; allRender &= i.render; allLocked &= i.locked; }
			// A big group (a painted patch) starts closed; active search auto-expands matching groups.
			if (!s.open.count(g)) s.open[g] = members.size() <= 8;
			const bool groupOpen = s.outlinerQuery[0] != '\0' ? true : s.open[g];
			Line gl;
			gl.spec.group = true; gl.spec.open = groupOpen; gl.spec.name = g; gl.spec.count = std::to_string(members.size());
			gl.spec.selected = s.sel == "g:" + g; gl.spec.dim = !anyVisible;
			gl.spec.visible = anyVisible; gl.spec.render = allRender; gl.spec.locked = allLocked;
			gl.item = nullptr; gl.group = g;
			lines.push_back(gl);
			if (groupOpen)
				for (const Item* i : shown) {
					Line il;
					il.spec.key = i->key; il.spec.child = true; il.spec.name = i->name; il.spec.kind = i->kind;
					il.spec.selected = IsPicked(i->key); il.spec.dim = !i->visible || !anyVisible;
					il.spec.visible = i->visible; il.spec.render = i->render; il.spec.locked = i->locked;
					il.item = i;
					lines.push_back(il);
				}
		}
		for (const Item* i : loose) {
			if (!match(*i)) continue;
			Line il;
			il.spec.key = i->key; il.spec.name = i->name; il.spec.kind = i->kind;
			il.spec.selected = IsPicked(i->key); il.spec.dim = !i->visible;
			il.spec.visible = i->visible; il.spec.render = i->render; il.spec.locked = i->locked;
			il.item = i;
			lines.push_back(il);
		}
		s.order.clear();
		for (const Line& l : lines)
			if (l.item) s.order.push_back(l.item->key);

		if (lines.empty()) {
			if (EmptyState("olzero", col, Icon::Search, T("No matches"), nullptr,
					s.outlinerQuery[0] ? T("Clear search") : T("Show all"), ButtonKind::Plain)) {
				s.outlinerQuery[0] = '\0';
				s.filter = 0;
			}
		} else {
		// The box: a NAME header, ten rows at most, the rest scrolls inside it.
		const bool hasLight = std::any_of(items.begin(), items.end(), [](const Item& i) { return i.kind == "light"; });
		const float listH = kRowH * (float)std::min<size_t>(std::max<size_t>(lines.size(), 1), 10);
		const Rect box = col.Take(kRowH + listH + (hasLight ? 30.0f : 0.0f) + 2.0f);
		SurfaceBox(dl, box, S(Surf().cardRadius), Surf().well);
		dl->AddRect(box.min, box.max, Surf().lineFaint, S(Surf().cardRadius));
		const Rect head(box.min.x, box.min.y, box.max.x, box.min.y + S(kRowH));
		Caption(dl, ImVec2(head.min.x + S(12.0f), head.Center().y - S(6.0f)), Ink::Muted, T("NAME"));
		{
			float cx = head.max.x - S(kCellW) * 3.0f;
			const Icon ic[3] = { Icon::Eye, Icon::Camera, Icon::Lock };
			const char* tips[3] = { nullptr, T("Kept in renders"), T("Locked: cannot be picked or dragged in the view") };
			for (int k = 0; k < 3; ++k) {
				const Rect cell(cx, head.min.y, cx + S(kCellW), head.max.y);
				DrawIcon(dl, ic[k], cell.Center(), S(13.0f), Ink::Faint, 1.6f);
				ImGui::PushID(k);
				ImGui::ItemAdd(ImRect(cell.min, cell.max), ImGui::GetID("headcell"));
				ImGui::PopID();
				if (tips[k]) Tooltip(tips[k]);
				cx += S(kCellW);
			}
		}
		dl->AddLine(ImVec2(box.min.x, head.max.y), ImVec2(box.max.x, head.max.y), Surf().lineFaint, 1.0f);
		const Rect area(box.min.x, head.max.y, box.max.x, head.max.y + S(listH));
		const float scroll = BeginScroll("olrows", area);
		const float rowPx = S(kRowH);
		const size_t first = (size_t)std::max(0, (int)std::floor(scroll / rowPx));
		const size_t last = std::min(lines.size(), (size_t)std::max(0, (int)std::ceil((scroll + area.H()) / rowPx) + 1));
		for (size_t li = first; li < last; ++li) {
			const Line& l = lines[li];
			const float y = area.min.y - scroll + rowPx * (float)li;
			const Rect r(area.min.x, y, area.max.x, y + rowPx);
			if (r.max.y < area.min.y || r.min.y > area.max.y) continue;
			ImGui::PushID((int)li);
			const RowHit hit = TreeRow("row", r, l.spec);
			ImGui::PopID();
			if (hit == RowNone) continue;
			if (l.item) {
				const Item& i = *l.item;
				if (hit == RowClick) ClickItem(c, items, i);
				else if (hit == RowMenu) {
					if (!IsPicked(i.key)) { s.multi.clear(); Select(c, i); }
					OpenItemMenu(c, items, i, ImGui::GetIO().MousePos);
				} else if (hit == RowEye) SetFlag(c, i, "visible", !i.visible);
				else if (hit == RowRender) SetFlag(c, i, "render", !i.render);
				else if (hit == RowLock) SetFlag(c, i, "locked", !i.locked);
			} else {
				const std::string& g = l.group;
				const std::vector<Item> members = Members(items, g);
				if (hit == RowToggleOpen) s.open[g] = !s.open[g];
				else if (hit == RowClick) { s.sel = "g:" + g; s.groupName = g; }
				else if (hit == RowMenu) { s.sel = "g:" + g; OpenGroupMenu(c, items, g, ImGui::GetIO().MousePos); }
				else if (hit == RowEye) { for (const Item& i : members) if (i.visible == l.spec.visible) SetFlag(c, i, "visible", !l.spec.visible); }
				else if (hit == RowRender) { for (const Item& i : members) if (i.render == l.spec.render) SetFlag(c, i, "render", !l.spec.render); }
				else if (hit == RowLock) { for (const Item& i : members) if (i.locked == l.spec.locked) SetFlag(c, i, "locked", !l.spec.locked); }
			}
		}
		EndScroll("olrows", area, S(kRowH) * (float)lines.size());

		// Lights draw with Ray Tracing (or legacy Environment lighting): one line, and the way to it.
		if (hasLight) {
			const Rect lit(box.min.x, area.max.y, box.max.x, box.max.y);
			dl->AddLine(ImVec2(lit.min.x, lit.min.y), ImVec2(lit.max.x, lit.min.y), Surf().lineFaint, 1.0f);
			const bool litActive = m.lit || c.m.look.rt.Active();
			dl->AddCircleFilled(ImVec2(lit.min.x + S(15.0f), lit.Center().y), S(3.5f), litActive ? Tone::Environment : kKindGroup);
			const char* link = T("Ray Tracing \xE2\x80\xBA");
			const float lw = TextSize(FontRole::BodyBold, link).x;
			TextIn(dl, FontRole::Small, Rect(lit.min.x + S(26.0f), lit.min.y, lit.max.x - lw - S(16.0f), lit.max.y), Ink::Faint,
				litActive ? T("Lights draw with Ray Tracing") : T("Lights need Ray Tracing (off now)"), 0.0f);
			const Rect lr(lit.max.x - lw - S(12.0f), lit.min.y, lit.max.x - S(8.0f), lit.max.y);
			const ImGuiID lid = ImGui::GetID("litlink");
			ImGui::ItemAdd(ImRect(lr.min, lr.max), lid);
			bool hov = false, held = false;
			if (ImGui::ButtonBehavior(ImRect(lr.min, lr.max), lid, &hov, &held)) OpenLookCard(c, LookCard::RayTracing);
			TextIn(dl, FontRole::BodyBold, lr, hov ? Ink::Strong : Edge::View, link, 1.0f);
		}
		col.Gap(Metric::RowGap);
		}
	}

	// Under the tree: group the selection, and Undo (the same history as Ctrl+Z).
	{
		const std::vector<Item> picked = IsGroupKey(s.sel) ? std::vector<Item>() : Picked(items);
		const bool canGroup = !picked.empty() && !(picked.size() == 1 && !picked[0].group.empty());
		const char* labels[2] = { T("New group from selection"), T("Undo") };
		const bool en[2] = { canGroup, true };
		const char* tips[2] = { T("Shift / Ctrl-click to pick several"), T("Undo") };
		const int hit = ButtonRow(col, "under", labels, 2, nullptr, en, tips);
		if (hit == 0) {
			const std::string name = NewGroupName(items);
			for (const Item& i : picked) SetGroup(c, i, name);
			s.open[name] = true;
			s.sel = "g:" + name;
			s.groupName = name;
			s.multi.clear();
		} else if (hit == 1) Props(c, "undo");
	}
}

// ============================================================================================ the card

namespace {

void CardTop(Column& col, const char* title, const char* chip, ImU32 chipColor, const char* sub) {
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Rect r = col.Take(28.0f);
	const float cw = CaptionWidth(chip) + S(16.0f);
	char buf[256];
	TextIn(dl, FontRole::Title, Rect(r.min.x, r.min.y, r.max.x - cw - S(8.0f), r.max.y), Ink::Strong,
		Ellipsize(FontRole::Title, title, std::max(S(30.0f), r.W() - cw - S(10.0f)), buf, sizeof(buf)), 0.0f);
	const Rect chipR(r.max.x - cw, r.Center().y - S(10.0f), r.max.x, r.Center().y + S(10.0f));
	dl->AddRectFilled(chipR.min, chipR.max, Fade(chipColor, 0.12f), S(3.0f));
	Caption(dl, ImVec2(chipR.min.x + S(8.0f), chipR.Center().y - S(6.0f)), chipColor, chip, 1.0f);
	if (sub && *sub) {
		const Rect sr = col.Take(18.0f);
		TextIn(dl, FontRole::Small, sr, Ink::Muted, Ellipsize(FontRole::Small, sub, sr.W(), buf, sizeof(buf)), 0.0f);
	}
	col.Gap(6.0f);
}

const char* const kPlayTokens[] = { "-", "kill", "headshot", "flashbang", "hegrenade", "smoke", "molotov", "bomb", "marker", "tick" };
const char* const kPlayLabels[] = { TX("All the time"), TX("On a kill"), TX("On a headshot"), TX("On a flashbang"), TX("On an HE grenade"), TX("On a smoke grenade"),
	TX("On a molotov"), TX("When the bomb explodes"), TX("At a timeline marker"), TX("At a tick") };
constexpr int kPlayCount = 10;

void AssetCard(PanelCtx& c, Column& col, const SO::Prop& p) {
	const bool fx = IsEffect(p.model);
	float v = 0.0f;
	if (!fx) {
		if (Slider(c, col, "size", T("Size"), p.scale, 0.1f, 5.0f, 2, CfgCam::kTimes, nullptr, true, v)) Props(c, "set %d scale %.2f", p.id, v);
	}
	if (Slider(c, col, "turn", T("Turn"), p.ang[1], -180.0f, 180.0f, 0, CfgCam::kDegree, nullptr, true, v)) Props(c, "set %d yaw %.0f", p.id, v);
	if (!fx) {
		if (Slider(c, col, "pitch", T("Pitch"), p.ang[0], -180.0f, 180.0f, 0, CfgCam::kDegree, nullptr, true, v)) Props(c, "set %d pitch %.0f", p.id, v);
		if (Slider(c, col, "roll", T("Roll"), p.ang[2], -180.0f, 180.0f, 0, CfgCam::kDegree, nullptr, true, v)) Props(c, "set %d roll %.0f", p.id, v);
		bool solid = p.solid;
		if (SwitchRow("solid", col, T("Solid"), solid, p.solid ? T("On") : T("Off"))) Props(c, "set %d solid %s", p.id, p.solid ? "0" : "1");
		Tooltip(T("In a private match, you and the bots collide with it and can stand on it."));
		const std::string tilt = std::to_string((int)std::lround(p.ang[0])) + CfgCam::kDegree;
		const std::string roll = std::to_string((int)std::lround(p.ang[2])) + CfgCam::kDegree;
		const std::string uprightTip = TF("Tilt {0}   Roll {1}   \xC2\xB7   drag the rings in the view", tilt.c_str(), roll.c_str());
		const bool upright = std::fabs(p.ang[0]) < 0.5f && std::fabs(p.ang[2]) < 0.5f;
		const char* labels[3] = { T("Drop to floor"), T("To crosshair"), T("Stand upright") };
		const bool en[3] = { true, true, !upright };
		const char* tips[3] = {
			T("Drag it to move it over the ground   \xC2\xB7   an arrow for one axis   \xC2\xB7   a ring to turn   \xC2\xB7   right-click: its menu   \xC2\xB7   hold right-click: look around"),
			nullptr, uprightTip.c_str() };
		const int hit = ButtonRow(col, "acts", labels, 3, nullptr, en, tips);
		if (hit == 0) Props(c, "floor %d", p.id);
		else if (hit == 1) Props(c, "here %d", p.id);
		else if (hit == 2) { Props(c, "set %d pitch 0", p.id); Props(c, "set %d roll 0", p.id); }
		return;
	}
	// An effect plays all the time, or on a demo event or a tick, for a few seconds each time.
	const char* plays[kPlayCount];
	for (int i = 0; i < kPlayCount; ++i) plays[i] = T(kPlayLabels[i]);
	int cur = 0;
	for (int i = 1; i < kPlayCount; ++i)
		if (p.play == kPlayTokens[i]) cur = i;
	const int picked = DropdownRow("plays", col, T("Plays"), plays, kPlayCount, cur);
	if (picked >= 0) Props(c, "set %d play %s", p.id, kPlayTokens[picked]);
	if (Slider(c, col, "life", T("Plays for"), p.playLife, 0.0f, 30.0f, 1, "s", T("How long it plays each time. 0 is 6 seconds."), !p.play.empty(), v))
		Props(c, "set %d playlife %.1f", p.id, v);
	Note(col, p.play.empty() ? T("All the time") : p.playing ? T("Playing now")
		: p.play == "tick" ? TF("Plays when the playhead crosses tick {0}", p.playTick) : T("Waits for its event"));
	const char* labels[3] = { T("Set to playhead"), T("Play now"), T("Go to") };
	const bool en[3] = { p.play == "tick", !p.play.empty(), true };
	const char* tips[3] = { nullptr, nullptr, T("Moves the camera to look at it.") };
	const int hit = ButtonRow(col, "fxacts", labels, 3, nullptr, en, tips);
	if (hit == 0) Props(c, "set %d playtick here", p.id);
	else if (hit == 1) Props(c, "fire %d", p.id);
	else if (hit == 2) Props(c, "goto %d", p.id);
}

const char* ObjTip(const char* key) {
	struct K { const char* k; const char* tip; };
	static const K kTips[] = {
		{ "pitch", TX("Rotation about the object\xE2\x80\x99s side axis.") },
		{ "yaw", TX("Rotation about the object\xE2\x80\x99s vertical axis.") },
		{ "roll", TX("Rotation about the object\xE2\x80\x99s forward axis.") },
		{ "sx", TX("Half-width of the prop along X, before rotation.") },
		{ "sy", TX("Half-depth of the prop along Y, before rotation.") },
		{ "sz", TX("Half-height of the prop along Z, before rotation.") },
		{ "roughness", TX("How diffuse the surface is. 0 is a mirror, 1 is fully matte.") },
		{ "metallic", TX("0 is plastic or stone, 1 is bare metal.") },
		{ "emission", TX("How much light the prop gives off. It also lights nearby surfaces.") },
		{ "range", TX("How far the light reaches before it falls off to nothing.") },
		{ "cone", TX("Spot and area lights: the full angle of the beam.") },
	};
	for (const K& k : kTips)
		if (!std::strcmp(k.k, key)) return T(k.tip);
	return nullptr;
}

// One `environment object <id> <key> <value>` slider.
void ObjSlider(PanelCtx& c, Column& col, const SO::EnvObject& o, const char* key, const char* label, float cur, float lo, float hi,
	int decimals, const char* unit, bool enabled = true, const char* tip = nullptr) {
	float v = 0.0f;
	if (Slider(c, col, key, label, cur, lo, hi, decimals, unit, tip ? tip : ObjTip(key), enabled, v))
		Env(c, "object %d %s %.*f", o.id, key, decimals, (double)v);
}

void TurnRows(PanelCtx& c, Column& col, const SO::EnvObject& o) {
	// A rigged object's turn is its rig's: the rows show its angles in the frame it rides, or at the playhead.
	const SO::Rig* r = c.m.sceneObjects.FindRig(o.id);
	const bool rigged = r && (r->attached || r->animated);
	static const char* const kKeys[3] = { "pitch", "yaw", "roll" };
	static const char* const kLabels[3] = { TX("Pitch"), TX("Yaw"), TX("Roll") };
	for (int i = 0; i < 3; ++i)
		ObjSlider(c, col, o, kKeys[i], T(kLabels[i]), rigged ? r->local[3 + i] : o.angles[i], -180.0f, 180.0f, 0, CfgCam::kDegree);
}

void ObjectActions(PanelCtx& c, Column& col, const SO::EnvObject& o) {
	const SO& m = c.m.sceneObjects;
	const char* labels[3] = { Either(m.editing, T("Done moving"), T("Edit position")),T("Duplicate"), T("Remove") };
	const ButtonKind kinds[3] = { m.editing ? ButtonKind::Toggled : ButtonKind::Plain, ButtonKind::Plain, ButtonKind::Danger };
	const bool en[3] = { !o.locked || m.editing, true, !o.locked };
	const char* tips[3] = { nullptr, nullptr, o.locked ? T("Locked: cannot be picked or dragged in the view") : nullptr };
	const int hit = ButtonRow(col, "objacts", labels, 3, kinds, en, tips);
	if (hit == 0) { if (m.editing) Env(c, "edit stop"); else Env(c, "edit start %d", o.id); }
	else if (hit == 1) Env(c, "duplicate %d", o.id);
	else if (hit == 2) {
		const int id = o.id;
		if (IsRiggedObj(m, id))
			Confirm(TF("Remove {0}", 1), TN(1, "This removes {0} object from the scene.", "This removes {0} objects from the scene."), T("Remove"),
				[id](PanelCtx& cc) { Env(cc, "remove %d", id); St().sel.clear(); });
		else Env(c, "remove %d", id);
	}
}

void ColourField(PanelCtx& c, Column& col, const SO::EnvObject& o, const char* label) {
	float out[3];
	if (ColourRow(col, "colour", label, o.color, out)) {
		static const char* const kCh[3] = { "r", "g", "b" };
		for (int i = 0; i < 3; ++i) Env(c, "object %d %s %.4f", o.id, kCh[i], (double)out[i]);
	}
}

void LightCard(PanelCtx& c, Column& col, const SO::EnvObject& o) {
	TurnRows(c, col, o);
	ObjSlider(c, col, o, "intensity", T("Brightness"), o.intensity, 0.0f, 8.0f, 2, "");
	ObjSlider(c, col, o, "range", T("Range"), o.range, 16.0f, 4096.0f, 0, "u");
	if (o.kind != "point") ObjSlider(c, col, o, "cone", T("Beam angle"), o.cone, 5.0f, 170.0f, 0, CfgCam::kDegree);
	if (o.kind == "area") {
		ObjSlider(c, col, o, "width", T("Emitter width"), o.width, 1.0f, 1024.0f, 0, "u");
		ObjSlider(c, col, o, "height", T("Emitter height"), o.height, 1.0f, 1024.0f, 0, "u");
	}
	ObjSlider(c, col, o, "sourceRadius", T("Source radius"), o.sourceRadius, 0.0f, 64.0f, 1, "u", true,
		T("Softens shadow edges. Large values can wash out thin shadows."));
	const char* onOff[2] = { T("Off"), T("On") };
	int sh = o.shadows ? 1 : 0;
	if (SegmentedRow("shadows", col, T("Dynamic shadows"), onOff, 2, sh)) Env(c, "object %d shadows %d", o.id, sh);
	Tooltip(T("Map walls and added props block this light. Up to four added lights cast shadows at once."));
	ColourField(c, col, o, T("Light color"));
	ObjectActions(c, col, o);
}

void MeshCard(PanelCtx& c, Column& col, const SO::EnvObject& o) {
	State& s = St();
	const SO& m = c.m.sceneObjects;
	TurnRows(c, col, o);
	ObjSlider(c, col, o, "sx", T("Half width"), o.scale[0], 0.1f, 512.0f, 1, "u");
	ObjSlider(c, col, o, "sy", T("Half depth"), o.scale[1], 0.1f, 512.0f, 1, "u");
	ObjSlider(c, col, o, "sz", T("Half height"), o.scale[2], 0.1f, 512.0f, 1, "u");
	const char* seen[2] = { T("Visible"), T("Blocker only") };
	int cv = o.cameraVisible ? 0 : 1;
	if (SegmentedRow("seen", col, T("Seen by the camera"), seen, 2, cv)) Env(c, "object %d cameraVisible %s", o.id, cv == 0 ? "1" : "0");
	Tooltip(T("A blocker-only prop is not drawn but still blocks and bounces added light."));

	// A GLB's animations: which one plays, and how fast (only for a mesh that carries clips).
	if (!o.clips.empty()) {
		SubHead(col, T("ANIMATION"));
		Note(col, o.clip.empty() ? T("Rest pose (not animated)") : TF("Playing {0}", o.clip.c_str()));
		std::vector<const char*> names;
		names.push_back(T("Rest pose"));
		for (const std::string& n : o.clips) names.push_back(n.c_str());
		std::vector<ButtonKind> kinds(names.size(), ButtonKind::Plain);
		kinds[0] = o.clip.empty() ? ButtonKind::Toggled : ButtonKind::Plain;
		for (size_t i = 0; i < o.clips.size(); ++i)
			if (o.clips[i] == o.clip) kinds[i + 1] = ButtonKind::Toggled;
		const int hit = ButtonRow(col, "clips", names.data(), (int)names.size(), kinds.data());
		Tooltip(T("Rest pose holds it still."));
		if (hit == 0) Env(c, "object %d clip -", o.id);
		else if (hit > 0) Env(c, "object %d clip %s", o.id, o.clips[(size_t)hit - 1].c_str());
		float v = 0.0f;
		if (Slider(c, col, "clipspeed", T("Speed"), o.clip.empty() ? 1.0f : o.clipSpeed, -4.0f, 4.0f, 2, CfgCam::kTimes,
				T("1 is normal speed, negative plays it backwards. It follows the demo, so renders match what you scrub."),
				!o.clip.empty(), v))
			Env(c, "object %d clipSpeed %.2f", o.id, v);
	}

	SubHead(col, T("MATERIAL"));
	const char* shading[2] = { T("Simple"), T("Material") };
	int me = o.materialEnabled ? 1 : 0;
	if (SegmentedRow("shading", col, T("Shading"), shading, 2, me)) Env(c, "object %d materialEnabled %d", o.id, me);
	Tooltip(T("Material shading unlocks roughness, metallic, emission and textures."));
	if (o.materialEnabled) {
		ObjSlider(c, col, o, "roughness", T("Roughness"), o.roughness, 0.05f, 1.0f, 2, "", true);
		ObjSlider(c, col, o, "metallic", T("Metallic"), o.metallic, 0.0f, 1.0f, 2, "", true);
		ObjSlider(c, col, o, "emission", T("Emission"), o.emission, 0.0f, 16.0f, 2, "", true);
		const char* none = T("none");
		Note(col, TF("Color {0} \xC2\xB7 Normal {1} \xC2\xB7 Roughness {2}", o.albedoTexture.empty() ? none : o.albedoTexture.c_str(),
			o.normalTexture.empty() ? none : o.normalTexture.c_str(), o.roughnessTexture.empty() ? none : o.roughnessTexture.c_str()));
		static const char* const kSlots[3] = { "albedo", "normal", "roughness" };
		const char* slots[3] = { T("Color"), T("Normal"), T("Roughness") };
		int slot = s.texChannel == "normal" ? 1 : s.texChannel == "roughness" ? 2 : 0;
		if (SegmentedRow("slot", col, T("Texture slot"), slots, 3, slot)) s.texChannel = kSlots[slot];
		Tooltip(T("Color is sRGB; normal and roughness are linear. Normal maps use the +Y tangent convention."));
		const std::string& curTex = slot == 1 ? o.normalTexture : slot == 2 ? o.roughnessTexture : o.albedoTexture;
		std::vector<std::string> texLabels;
		texLabels.reserve(m.textures.size() + 1);
		texLabels.push_back(none);
		int curTexIdx = 0;
		for (size_t i = 0; i < m.textures.size(); ++i) {
			texLabels.push_back(TF("Use {0}", m.textures[i].c_str()));
			if (m.textures[i] == curTex) curTexIdx = (int)i + 1;
		}
		std::vector<const char*> texOpts;
		texOpts.reserve(texLabels.size());
		for (const std::string& lbl : texLabels) texOpts.push_back(lbl.c_str());
		const int pickedTex = DropdownRow("texpick", col, T("TEXTURE"), texOpts.data(), (int)texOpts.size(), curTexIdx, !m.textures.empty() || !curTex.empty());
		if (pickedTex == 0 && !curTex.empty()) Env(c, "texture %d %s -", o.id, s.texChannel.c_str());
		else if (pickedTex > 0) Env(c, "texture %d %s \"%s\"", o.id, s.texChannel.c_str(), m.textures[(size_t)pickedTex - 1].c_str());
		if (!curTex.empty()) {
			const char* lbl[1] = { T("Clear texture") };
			if (ButtonRow(col, "cleartex", lbl, 1) == 0) Env(c, "texture %d %s -", o.id, s.texChannel.c_str());
		}
	}
	ColourField(c, col, o, T("Object color"));
	ObjectActions(c, col, o);
}

// ---------------------------------------------------------------------------------------------- rig

struct KindDef { const char* key; const char* label; const char* rides; const char* choose; };
const KindDef kRigKinds[] = {
	{ "none", TX("Nothing (stays in the world)"), "", "" },
	{ "player", TX("A player"), TX("a player"), TX("Choose a player to attach to") },
	{ "held", TX("A player's weapon"), TX("a player's weapon"), TX("Choose a player's weapon to attach to") },
	{ "dropped", TX("A dropped weapon"), TX("a dropped weapon"), TX("Choose a dropped weapon to attach to") },
	{ "grenade", TX("A thrown grenade"), TX("a grenade"), TX("Choose a grenade to attach to") },
	{ "object", TX("Another scene object"), TX("a scene object"), TX("Choose a scene object to attach to") },
	{ "camera", TX("The camera (moves with the view)"), TX("the camera"), "" },
};
constexpr int kRigKindCount = 7;
const KindDef* RigKind(const std::string& k) {
	for (const KindDef& d : kRigKinds)
		if (k == d.key) return &d;
	return &kRigKinds[0];
}

std::string GrenadeText(const SO::RigGrenade& g) {
	const std::string tick = std::to_string(g.throwTick);
	if (!g.thrower.empty())
		return g.active ? TF("{0} by {1}  \xC2\xB7  thrown at {2}  \xC2\xB7  in the air", g.type.c_str(), g.thrower.c_str(), tick.c_str())
			: TF("{0} by {1}  \xC2\xB7  thrown at {2}", g.type.c_str(), g.thrower.c_str(), tick.c_str());
	return g.active ? TF("{0}  \xC2\xB7  thrown at {1}  \xC2\xB7  in the air", g.type.c_str(), tick.c_str())
		: TF("{0}  \xC2\xB7  thrown at {1}", g.type.c_str(), tick.c_str());
}

void RigCard(PanelCtx& c, Column& col, const SO::EnvObject& o) {
	State& s = St();
	const SO& m = c.m.sceneObjects;
	SO::Rig def;
	const SO::Rig& r = m.FindRig(o.id) ? *m.FindRig(o.id) : def;
	const bool camera = o.IsCamera();
	if (s.pendingFor != o.id) s.pendingKind.clear();
	const std::string kind = !s.pendingKind.empty() ? s.pendingKind : (r.parent.empty() ? std::string("none") : r.parent);
	const bool light = o.IsLight();

	SubHead(col, T("Rig"));
	// The line saying what it rides.
	{
		const std::string mount = [&] { std::string x = r.mount; std::replace(x.begin(), x.end(), '_', ' '); return x; }();
		std::string keys;
		if (r.animated) keys = std::string("  \xC2\xB7  ") + TN(r.keys, "{0} pose key, linear between keys", "{0} pose keys, linear between keys");
		const std::string rides = kind == "camera" ? std::string(T(RigKind("camera")->rides)) : (!r.who.empty() ? r.who : std::string(T(RigKind(kind)->rides)));
		std::string note;
		if (!s.pendingKind.empty()) note = T("Pick which one in the list below.");
		else if (r.attached && kind == "camera")
			note = std::string(T("Rides the camera and moves with the view. Offset places it from the lens.")) + keys;
		else if (r.attached) {
			if (r.valid)
				note = std::string(!mount.empty() && kind != "grenade" && kind != "object" ? TF("Rides {0} at the {1}", rides.c_str(), mount.c_str())
					: TF("Rides {0}", rides.c_str())) + keys;
			else if (!r.who.empty())
				note = r.visible ? TF("{0} is not in the demo at this tick: held at its last pose.", r.who.c_str())
					: TF("{0} is not in the demo at this tick: hidden until it is back.", r.who.c_str());
			else
				note = r.visible ? T("What it rides is not in the demo at this tick: held at its last pose.")
					: T("What it rides is not in the demo at this tick: hidden until it is back.");
		} else if (r.animated)
			note = TN(r.keys, "Keyed in the world  \xC2\xB7  {0} pose key, linear between keys.", "Keyed in the world  \xC2\xB7  {0} pose keys, linear between keys.");
		else note = T("Sits where you put it. Attach it to ride something in the demo, or Animate it to key its pose.");
		Note(col, note.c_str());
	}

	// Attach to: only a light rides the camera.
	{
		const char* labels[kRigKindCount];
		const char* keys[kRigKindCount];
		int n = 0, cur = 0;
		for (const KindDef& d : kRigKinds) {
			if (!light && !std::strcmp(d.key, "camera")) continue;
			if (kind == d.key) cur = n;
			keys[n] = d.key;
			labels[n++] = T(d.label);
		}
		const int picked = DropdownRow("attach", col, T("Attach to"), labels, n, cur);
		Tooltip(T("It keeps its place on screen and follows from there."));
		if (picked >= 0) {
			const std::string k = keys[picked];
			if (k == "none") { s.pendingKind.clear(); Rig(c, "parent %d none", o.id); }
			else if (k == "camera") { s.pendingKind.clear(); Rig(c, "parent %d camera", o.id); }
			else { s.pendingKind = k; s.pendingFor = o.id; }
		}
	}

	// Which: the live candidates for the kind.
	{
		std::vector<std::string> values, texts;
		if (kind == "player" || kind == "held")
			for (const SO::RigPlayer& p : m.rigPlayers) {
				const std::string who = p.name + (p.team == 2 ? "  \xC2\xB7  T" : p.team == 3 ? "  \xC2\xB7  CT" : "");
				values.push_back(std::to_string(p.pawn));
				texts.push_back(p.alive ? who : std::string(TF("{0}  (dead)", who.c_str())));
			}
		else if (kind == "dropped")
			for (const SO::RigDropped& d : m.rigDropped) { values.push_back(std::to_string(d.index)); texts.push_back(d.name + "  \xC2\xB7  #" + std::to_string(d.index)); }
		else if (kind == "grenade")
			for (const SO::RigGrenade& g : m.rigGrenades) { values.push_back(g.active ? std::to_string(g.index) : "h" + g.handle); texts.push_back(GrenadeText(g)); }
		else if (kind == "object")
			for (const SO::EnvObject& other : m.objects) {
				if (other.id == o.id) continue;
				values.push_back(std::to_string(other.id));
				texts.push_back(other.IsLight() || other.IsCamera() ? ObjectName(other) : (other.asset.empty() ? other.kind : other.asset) + " " + std::to_string(other.id));
			}
		std::vector<const char*> opts;
		for (const std::string& t : texts) opts.push_back(t.c_str());
		std::string shown;
		bool warn = false;
		if (!s.pendingKind.empty()) shown = values.empty() ? T("None at this tick") : T(RigKind(kind)->choose);
		else if (r.attached) { shown = !r.who.empty() ? r.who : !r.player.empty() ? r.player : std::string(T("Not in the demo at this tick")); warn = !r.valid; }
		else if (values.empty() && kind != "none" && kind != "camera") shown = T("Nothing of that kind at this tick. Scrub to where it is in the demo.");
		const bool enabled = kind != "none" && kind != "camera" && !values.empty();
		Rect row;
		const int picked = CfgCam::PickRow(col, "which", T("Which"), opts.data(), (int)opts.size(), -1, shown.c_str(), enabled, nullptr, 0.0f, &row);
		if (warn) Tooltip(T("Not in the demo at this tick"));
		if (picked >= 0 && kind != "none" && kind != "camera") {
			const char* mount = kind == "player" ? " head" : kind == "held" ? " muzzle" : "";
			Rig(c, "parent %d %s %s%s", o.id, kind.c_str(), values[(size_t)picked].c_str(), mount);
			s.pendingKind.clear();
		}
	}

	// Mount: the point on it to ride.
	{
		const bool mountable = r.attached && s.pendingKind.empty() && (kind == "player" || kind == "held" || kind == "dropped");
		const std::vector<SO::Mount>& mounts = !r.mounts.empty() ? r.mounts : (kind == "player" ? m.playerMounts : m.weaponMounts);
		std::vector<const char*> opts;
		int cur = -1;
		for (size_t i = 0; i < mounts.size(); ++i) {
			opts.push_back(mounts[i].label.c_str());
			if (mounts[i].id == r.mount) cur = (int)i;
		}
		const int picked = CfgCam::PickRow(col, "mount", T("Mount"), opts.data(), (int)opts.size(), cur, "", mountable && !opts.empty(),
			TX("The point it rides, such as a player's head or a weapon's muzzle."));
		if (picked >= 0) Rig(c, "mount %d %s", o.id, mounts[(size_t)picked].id.c_str());
	}
	{
		const char* gone[2] = { T("Hide"), T("Hold last pose") };
		int g = r.missing == "hold" ? 1 : 0;
		const bool en = r.attached && s.pendingKind.empty() && kind != "camera";
		if (SegmentedRow("missing", col, T("While it is gone"), gone, 2, g, en)) Rig(c, "missing %d %s", o.id, g ? "hold" : "hide");
		Tooltip(T("Before a grenade is thrown or after it ends, or while a player is not in the demo."));
	}

	// The pose: the offset when it rides something; a camera's turn and view.
	const bool rigged = r.attached || r.animated;
	SubHead(col, r.attached ? T("Offset") : r.animated ? T("Pose at the playhead") : T("View"));
	struct RS { const char* key; const char* label; float lo, hi; int dec; const char* unit; const char* tip; };
	static const RS kRows[] = {
		{ "x", TX("Forward"), -256, 256, 1, "u", TX("Along the mount: forward is where it faces.") },
		{ "y", TX("Right"), -256, 256, 1, "u", TX("To the mount\xE2\x80\x99s right.") },
		{ "z", TX("Up"), -256, 256, 1, "u", TX("Above the mount.") },
		{ "pitch", TX("Pitch"), -180, 180, 0, "\xC2\xB0", nullptr },
		{ "yaw", TX("Yaw"), -180, 180, 0, "\xC2\xB0", nullptr },
		{ "roll", TX("Roll"), -180, 180, 0, "\xC2\xB0", nullptr },
		{ "fov", TX("Field of view"), 1, 179, 0, "\xC2\xB0", nullptr },
	};
	for (int i = 0; i < 7; ++i) {
		// A light or mesh turns from its own card's Pitch / Yaw / Roll; a camera's turn lives here.
		if (i >= 3 && !camera) continue;
		const RS& d = kRows[i];
		const float cur = (i == 6 && !rigged) ? o.fov : (i <= 2 || rigged) ? r.local[i] : o.angles[i - 3];
		float v = 0.0f;
		ImGui::PushID(i);
		if (Slider(c, col, d.key, T(d.label), cur, d.lo, d.hi, d.dec, d.unit, d.tip ? T(d.tip) : nullptr, i <= 2 ? r.attached : true, v))
			Rig(c, "set %d %s %.*f", o.id, d.key, d.dec, (double)v);
		ImGui::PopID();
	}

	// Keys: place it at the camera, animate it.
	{
		const char* labels[2] = { T("Place at camera"), Either(r.animated, T("Animate: on"), T("Animate: off")) };
		const bool en[2] = { !(r.attached && kind == "camera"), true };
		const char* tips[2] = { T("Moves it to where the camera is, facing where it looks. With Animate on, that is a key at the playhead."),
			T("When on, Place at camera and pose edits add a key at the playhead. Set hold or ease on the TIMELINE.") };
		const int hit = ButtonRow(col, "rigkeys", labels, 2, nullptr, en, tips);
		if (hit == 0) Rig(c, "place %d", o.id);
		else if (hit == 1) {
			const int id = o.id;
			if (!r.animated) Rig(c, "animate %d on", id);
			else if (r.keys > 1)
				Confirm(T("Stop animating?"), TN(r.keys, "Its {0} pose key is removed. It keeps the pose it has at the playhead.",
					"Its {0} pose keys are removed. It keeps the pose it has at the playhead."), T("Remove keys"),
					[id](PanelCtx& cc) { Rig(cc, "animate %d off", id); });
			else Rig(c, "animate %d off", id);
		}
	}
	// Studio always shows the timeline, and a private match has none; Viewfinder folds it into a strip.
	if (c.ui.layout == Layout::Viewfinder && !c.m.shell.Live()) {
		const char* lbl[1] = { T("Open timeline") };
		const bool en[1] = { r.animated && !c.ui.timelineExpanded };
		if (ButtonRow(col, "opentl", lbl, 1, nullptr, en) == 0) { c.ui.timelineExpanded = true; c.ui.Touch(); }
	}
	if (camera) {
		const bool through = m.lookThrough == o.id;
		const char* labels[2] = { T("Go to camera"), Either(through, T("Stop looking through"), T("Look through")) };
		const char* tips[2] = { T("Goes to its tick and puts the free cam where it looks from."),
			T("Goes to its tick and views from this camera, over the camera path and free cam, until you stop.") };
		const int hit = ButtonRow(col, "camview", labels, 2, nullptr, nullptr, tips);
		if (hit == 0) Rig(c, "goto %d", o.id);
		else if (hit == 1) Rig(c, "lookthrough %d %s", o.id, through ? "off" : "on");
		// A camera has no light or mesh card, so its card carries the object actions too.
		const char* acts[3] = { Either(m.editing, T("Done"), T("Edit position")),T("Duplicate"), T("Remove") };
		const ButtonKind kinds[3] = { m.editing ? ButtonKind::Toggled : ButtonKind::Plain, ButtonKind::Plain, ButtonKind::Danger };
		const bool en[3] = { !o.locked || m.editing, true, !o.locked };
		const char* actTips[3] = { nullptr, nullptr, o.locked ? T("Locked: cannot be picked or dragged in the view") : nullptr };
		const int a = ButtonRow(col, "camacts", acts, 3, kinds, en, actTips);
		if (a == 0) { if (m.editing) Env(c, "edit stop"); else Env(c, "edit start %d", o.id); }
		else if (a == 1) Env(c, "duplicate %d", o.id);
		else if (a == 2) {
			const int id = o.id;
			if (IsRiggedObj(m, id))
				Confirm(TF("Remove {0}", 1), TN(1, "This removes {0} object from the scene.", "This removes {0} objects from the scene."), T("Remove"),
					[id](PanelCtx& cc) { Env(cc, "remove %d", id); St().sel.clear(); });
			else Env(c, "remove %d", id);
		}
	}
	if (!m.rigMessage.empty()) Note(col, m.rigMessage.c_str());
}

void GroupDropdown(PanelCtx& c, Column& col, const std::vector<Item>& items, const Item& it) {
	std::vector<std::string> names;
	for (const Item& i : items)
		if (!i.group.empty() && std::find(names.begin(), names.end(), i.group) == names.end()) names.push_back(i.group);
	std::sort(names.begin(), names.end());
	std::vector<const char*> opts;
	opts.push_back(T("None"));
	int cur = 0;
	for (size_t i = 0; i < names.size(); ++i) {
		opts.push_back(names[i].c_str());
		if (names[i] == it.group) cur = (int)i + 1;
	}
	opts.push_back(T("+ New group"));
	const int picked = DropdownRow("group", col, T("Group"), opts.data(), (int)opts.size(), cur);
	if (picked < 0) return;
	if (picked == 0) SetGroup(c, it, "");
	else if (picked == (int)opts.size() - 1) {
		const std::string name = NewGroupName(items);
		SetGroup(c, it, name);
		St().open[name] = true;
	} else SetGroup(c, it, names[(size_t)picked - 1]);
}

} // namespace

void ObjectsCard(PanelCtx& c, Column& col);

void ObjectsCard(PanelCtx& c, Column& col) {
	State& s = St();
	const SO& m = c.m.sceneObjects;
	const std::vector<Item> items = Items(m);
	const bool isGroup = IsGroupKey(s.sel);
	const Item* it = isGroup ? nullptr : FindItem(items, s.sel);
	const std::vector<Item> picked = isGroup ? std::vector<Item>() : Picked(items);

	if (!Group(c, col, "config.look.scene.selected", T("Selected"), true,
			isGroup ? GroupOf(s.sel).c_str() : picked.size() > 1 ? TN((int)picked.size(), "{0} object selected", "{0} objects selected")
			: it ? it->name.c_str() : nullptr))
		return;
	if (!isGroup && !it) {
		Note(col, T("Click an asset, or a light's or mesh's icon, to select it   \xC2\xB7   right-click: its menu   \xC2\xB7   hold right-click: look around"));
		return;
	}

	if (picked.size() > 1) {
		const int n = (int)picked.size();
		CardTop(col, TN(n, "{0} object selected", "{0} objects selected"), T("SELECTION"), kKindGroup, T("Shift-click adds a range, Ctrl-click one more."));
		const char* labels[3] = { T("New group from these"), T("Hide these"), TF("Remove {0}", n) };
		const ButtonKind kinds[3] = { ButtonKind::Plain, ButtonKind::Plain, ButtonKind::Danger };
		const int hit = ButtonRow(col, "multi", labels, 3, kinds);
		if (hit == 0) {
			const std::string name = NewGroupName(items);
			for (const Item& i : picked) SetGroup(c, i, name);
			s.open[name] = true;
			s.sel = "g:" + name;
			s.groupName = name;
			s.multi.clear();
		} else if (hit == 1) {
			for (const Item& i : picked) if (i.visible) SetFlag(c, i, "visible", false);
		} else if (hit == 2) ConfirmRemove(c, picked, TF("Remove {0} selected objects?", n));
		return;
	}

	if (isGroup) {
		const std::string g = GroupOf(s.sel);
		const std::vector<Item> members = Members(items, g);
		CardTop(col, g.c_str(), T("GROUP"), kKindGroup,
			TN((int)members.size(), "{0} object  \xC2\xB7  rename, isolate or ungroup", "{0} objects  \xC2\xB7  rename, isolate or ungroup"));
		// Rename: typed into the card, Enter renames every member.
		const Rect r = col.Row();
		std::string typed;
		if (RenderParts::TextField("rename", r, g.c_str(), "", false, true, typed) && !typed.empty() && typed != g) {
			for (const Item& i : members) SetGroup(c, i, typed);
			s.open[typed] = s.open[g];
			s.sel = "g:" + typed;
			if (s.isolate == g) s.isolate = typed;
		}
		const bool iso = s.isolate == g;
		const char* labels[3] = { Either(iso, T("Show all"), T("Isolate")),T("Ungroup"), T("Delete group") };
		const ButtonKind kinds[3] = { ButtonKind::Plain, ButtonKind::Plain, ButtonKind::Danger };
		const int hit = ButtonRow(col, "groupacts", labels, 3, kinds);
		if (hit == 0) {
			if (iso) EndIsolate(c, items);
			else { if (!s.isolate.empty()) EndIsolate(c, items); StartIsolate(c, items, g); }
		} else if (hit == 1) {
			if (iso) EndIsolate(c, items);
			for (const Item& i : members) SetGroup(c, i, "");
			s.sel.clear();
		} else if (hit == 2) ConfirmRemove(c, members, TF("Remove the group \xE2\x80\x9C{0}\xE2\x80\x9D?", g.c_str()));
		return;
	}

	const SO::Prop* prop = it->prop ? m.FindProp(it->id) : nullptr;
	const SO::EnvObject* obj = it->prop ? nullptr : m.FindObject(it->id);
	const bool fx = prop && IsEffect(prop->model);
	const char* chip = fx ? T("EFFECT") : it->kind == "asset" ? T("CS2 ASSET") : it->kind == "light" ? T("LIGHT") : it->kind == "camera" ? T("CAMERA") : T("YOUR MESH");
	const ImU32 chipColor = fx ? kKindEffect : KindColor(it->kind);
	std::string sub;
	if (prop) sub = (prop->source.empty() ? std::string() : prop->source + "  \xC2\xB7  ") + prop->folder;
	else if (it->kind == "light") sub = T("Lit by the Environment lighting");
	else if (it->kind == "camera") sub = T("A viewpoint: attach it, key it or look through it");
	else sub = T("Your mesh");
	CardTop(col, it->name.c_str(), chip, chipColor, sub.c_str());

	if (prop) AssetCard(c, col, *prop);
	else if (obj && obj->IsLight()) LightCard(c, col, *obj);
	else if (obj && !obj->IsCamera()) MeshCard(c, col, *obj);
	if (obj) RigCard(c, col, *obj);
	col.Gap(6.0f);
	GroupDropdown(c, col, items, *it);
	Note(col, T("Right-click for more  \xC2\xB7  Del  \xC2\xB7  Ctrl+C / V  \xC2\xB7  Ctrl+D"), Ink::Faint);
}

void ObjectsInspector(PanelCtx& c, Column& col) {
	State& s = St();
	const SO& m = c.m.sceneObjects;
	SyncSelection(m, Items(m));
	s.objectsFrame = ImGui::GetFrameCount();

	static const char* const kPages[] = { TX("Outliner"), TX("Library"), TX("Decals & Media"), TX("Map lights") };
	const char* pages[4];
	for (int i = 0; i < 4; ++i) pages[i] = T(kPages[i]);
	{
		const Rect r = col.Row(Metric::SegH);
		int p = s.page;
		if (Segmented("page", r, pages, 4, p)) s.page = p;
	}
	switch (s.page) {
	case 1:
		if (Group(c, col, "config.look.scene.library", T("Library"), true)) LibraryPage(c, col);
		break;
	case 2:
		if (Group(c, col, "config.look.scene.decals", T("Decals & Media"), true)) DecalsPage(c, col);
		break;
	case 3:
		if (Group(c, col, "config.look.scene.maplights", T("Map lights"), true)) MapLightsPage(c, col);
		break;
	default:
		if (Group(c, col, "config.look.scene.outliner", T("Outliner"), true)) OutlinerPage(c, col);
		ObjectsCard(c, col);
		break;
	}
	// The backend's last message (envMessage) is the Look tab footer's line, under every card.
	Keys(c);
}

} // namespace LookSc
} // namespace Ui
} // namespace Filmmaker
