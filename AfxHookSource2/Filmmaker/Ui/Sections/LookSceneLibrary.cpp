// Config › Look › SCENE OBJECTS: the LIBRARY page (CS2 models, effects and your meshes, found, looked
// at, placed or painted), DECALS & MEDIA and MAP LIGHTS. Port of Panorama/ConfigHudPropsJs.h,
// ConfigHudDecalsJs.h and the Map lights page of ConfigHudEnvironmentTabJs.h. See LookSceneUi.h.
//
// The library turns the model in CS2's own player preview in the Panorama UI. The native UI has no
// such scene: the box shows the model's name and where it comes from, and `props preview` is still
// sent, so the backend's turntable state stays what the old page drove.

#include "LookSceneUi.h"
#include "RenderCommon.h"

#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Filmmaker {
namespace Ui {
namespace LookSc {

namespace {

constexpr int kFirst = 24, kMore = 20;
constexpr float kResultH = 29.0f;

const char* const kCatTokens[] = { "all", "foliage", "props", "effects", "map", "mine" };
const char* const kCatLabels[] = { TX("All"), TX("Foliage"), TX("Props"), TX("Effects"), TX("This map"), TX("Meshes") };

void Search(PanelCtx& c, const char* query, const std::string& category, int limit) {
	Props(c, "search \"%s\" %s %d", query, category.c_str(), limit);
}

// A brush mix as console lines: verb (start|models) with the first models, then `paint add` for the
// rest. One console line holds only a few model paths.
void SendBrush(PanelCtx& c, const char* verb, const std::vector<std::string>& models) {
	std::string line = verb;
	int sent = 0;
	for (const std::string& m : models) {
		if (sent && line.size() + m.size() > 180) { Props(c, "paint %s", line.c_str()); line = "add"; sent = 0; }
		line += " " + m;
		++sent;
	}
	if (sent) Props(c, "paint %s", line.c_str());
}

std::vector<std::string> BrushModels() {
	State& s = St();
	std::vector<std::string> list = s.brushSet;
	if (list.empty() && !s.previewModel.empty() && !IsEffect(s.previewModel)) list.push_back(s.previewModel);
	return list;
}

std::string LastFolder(const std::string& folder) {
	const size_t at = folder.find_last_of('/');
	return at == std::string::npos ? folder : folder.substr(at + 1);
}

bool ContainsQuery(const std::string& hay, const char* needle) {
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

std::string ShortModel(const std::string& m) {
	std::string x = m;
	const size_t at = x.find_last_of('/');
	if (at != std::string::npos) x = x.substr(at + 1);
	if (x.size() > 5 && x.compare(x.size() - 5, 5, ".vmdl") == 0) x.resize(x.size() - 5);
	std::replace(x.begin(), x.end(), '_', ' ');
	return x;
}

// A result row: kind icon, name (ticked when it is in the brush), and source · folder on the right.
// Returns 1 on a click, 2 on a double-click.
int ResultRow(const char* id, const Rect& r, Icon icon, ImU32 kindColor, const std::string& name, const std::string& detail, bool picked,
	bool inBrush) {
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(ImRect(r.min, r.max), iid);
	bool hov = false, held = false;
	const bool pressed = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hov, &held);
	const bool dbl = hov && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
	if (picked) {
		dl->AddRectFilled(r.min, r.max, Fade(kKindAsset, 0.18f), S(3.0f));
		dl->AddRect(r.min, r.max, kKindAsset, S(3.0f));
	} else if (hov) dl->AddRectFilled(r.min, r.max, Wash(0x10), S(3.0f));
	else if (inBrush) dl->AddRectFilled(r.min, r.max, Fade(Tone::Environment, 0.08f), S(3.0f));
	DrawIcon(dl, icon, ImVec2(r.min.x + S(16.0f), r.Center().y), S(13.0f), kindColor, 1.8f);
	const float detailW = std::min(r.W() * 0.44f, TextSize(FontRole::Small, detail.c_str()).x);
	char buf[256], dbuf[256];
	const std::string shown = (inBrush ? std::string("\xE2\x9C\x93 ") : std::string()) + name;
	TextIn(dl, FontRole::Body, Rect(r.min.x + S(30.0f), r.min.y, r.max.x, r.max.y), picked || inBrush ? Tone::Environment : Ink::Body,
		Ellipsize(FontRole::Body, shown.c_str(), std::max(S(20.0f), r.W() - S(40.0f) - detailW), buf, sizeof(buf)), 0.0f);
	TextIn(dl, FontRole::Small, Rect(r.min.x, r.min.y, r.max.x - S(9.0f), r.max.y), Ink::Muted,
		Ellipsize(FontRole::Small, detail.c_str(), r.W() * 0.44f, dbuf, sizeof(dbuf)), 1.0f);
	if (dbl) return 2;
	return pressed ? 1 : 0;
}

} // namespace

void ShowModel(PanelCtx& c, const std::string& model, const std::string& name, const std::string& folder) {
	State& s = St();
	if (model.empty()) return;
	s.previewName = name.empty() ? model : name;
	s.previewFolder = folder;
	if (model != s.previewModel) {
		s.previewModel = model;
		// An effect is a particle system: the model turntable's pawn is not needed.
		if (IsEffect(model)) Props(c, "preview off");
		else Props(c, "preview %s", model.c_str());
	}
}

void LibraryPage(PanelCtx& c, Column& col) {
	State& s = St();
	const SO& m = c.m.sceneObjects;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	ImGuiIO& io = ImGui::GetIO();
	if (m.total == -1 && !s.requested) { s.requested = true; Search(c, s.query, m.category, kFirst); }

	// ---- find: the search field (it searches as you type) and the category.
	{
		const Rect r = col.Row(34.0f);
		ImGui::PushID("q");
		const bool active = ImGui::GetActiveID() == ImGui::GetID("##q");
		ImGui::PopID();
		// The query can also be set by a command: mirror it while the box is not being typed in.
		if (!active && !s.mine && m.query != s.querySeen) {
			s.querySeen = m.query;
			std::snprintf(s.query, sizeof(s.query), "%s", m.query.c_str());
		}
		if (SearchField("q", r, s.query, (int)sizeof(s.query), T("Search CS2 models: wood, tree, grass, rock, car\xE2\x80\xA6"), nullptr)) {
			// Strip quotes so console argument quoting stays valid.
			char* w = s.query;
			for (const char* p = s.query; *p; ++p)
				if (*p != '"') *w++ = *p;
			*w = '\0';
			s.querySeen = s.query;
			s.resultsScroll = 0.0f;
			s.resetLibraryScroll = true;
			if (!s.mine) Search(c, s.query, m.category, kFirst);
		}
	}
	{
		const char* cats[6];
		for (int i = 0; i < 6; ++i) cats[i] = T(kCatLabels[i]);
		int cur = 0;
		for (int i = 0; i < 5; ++i)
			if (m.category == kCatTokens[i]) cur = i;
		if (s.mine) cur = 5;
		const Rect r = col.Row(Metric::SegH);
		if (Segmented("cats", r, cats, 6, cur)) {
			s.mine = cur == 5;
			s.resultsScroll = 0.0f;
			s.resetLibraryScroll = true;
			if (!s.mine) Search(c, s.query, kCatTokens[cur], kFirst);
		}
	}

	// ---- look: compact selected-model summary (native UI has no turntable viewport).
	{
		const bool fx = IsEffect(s.previewModel);
		const std::string title = s.mine ? s.meshPick : s.previewName;
		const std::string sub = s.mine ? (s.meshPick.empty() ? std::string() : std::string(T("Your mesh  \xC2\xB7  meshes folder"))) : s.previewFolder;
		const float boxH = title.empty() ? 38.0f : (fx ? 66.0f : 50.0f);
		const Rect box = col.Take(boxH);
		SurfaceBox(dl, box, S(Surf().cardRadius), Surf().well);
		dl->AddRect(box.min, box.max, Surf().lineFaint, S(Surf().cardRadius));
		char buf[256];
		if (!title.empty()) {
			Text(dl, FontRole::BodyBold, ImVec2(box.min.x + S(12.0f), box.min.y + S(8.0f)), Ink::Strong,
				Ellipsize(FontRole::BodyBold, title.c_str(), box.W() - S(24.0f), buf, sizeof(buf)));
			Text(dl, FontRole::Small, ImVec2(box.min.x + S(12.0f), box.min.y + S(27.0f)), Ink::Muted,
				Ellipsize(FontRole::Small, sub.c_str(), box.W() - S(24.0f), buf, sizeof(buf)));
			if (fx) Text(dl, FontRole::Small, ImVec2(box.min.x + S(12.0f), box.min.y + S(46.0f)), Ink::Faint,
				T("This effect has no preview: place it to see it play"));
		} else {
			TextIn(dl, FontRole::Small, box, Ink::Muted, T("Pick a model below to see it here"), 0.5f);
		}
		col.Gap(Metric::RowGap);
	}

	// ---- place or paint.
	const bool placing = m.placing, painting = m.brush.active;
	const bool fx = IsEffect(s.previewModel);
	{
		const bool picked = s.mine ? !s.meshPick.empty() : !s.previewModel.empty();
		const std::string pickName = s.mine ? s.meshPick : s.previewName;
		const std::vector<std::string> brush = BrushModels();
		std::string place = placing ? T("Cancel placing") : picked ? TF("Place {0} in scene", pickName.c_str()) : T("Place in scene");
		std::string paint = painting ? T("Done") : s.brushSet.size() > 1 ? TF("Paint {0}", (int)s.brushSet.size()) : T("Paint");
		const Rect r = col.Row(Surf().controlH);
		const float pw = ButtonWidth(paint.c_str());
		char pbuf[256];
		const char* placeText = Ellipsize(FontRole::SmallStrong, place.c_str(), r.W() - pw - S(40.0f), pbuf, sizeof(pbuf));
		// Enforce <=1 solid Primary CTA: while painting, Done painting owns Primary; top Paint toggles.
		const ButtonKind placeKind = painting ? ButtonKind::Plain : ButtonKind::Primary;
		const ButtonKind paintKind = painting ? ButtonKind::Toggled : ButtonKind::Plain;
		if (Button("place", Rect(r.min.x, r.min.y, r.max.x - pw - S(6.0f), r.max.y), placeText, placeKind, placing || picked)) {
			if (placing) Props(c, "cancel");
			else if (s.mine && !s.meshPick.empty()) Env(c, "add obj \"%s\"", s.meshPick.c_str());
			else if (!s.previewModel.empty()) Props(c, "place %s", s.previewModel.c_str());
		}
		if (Button("paint", Rect(r.max.x - pw, r.min.y, r.max.x, r.max.y), paint.c_str(), paintKind,
				!s.mine && !fx && (painting || !brush.empty()))) {
			if (painting) Props(c, "paint stop");
			else if (!brush.empty()) SendBrush(c, "start", brush);
		}
	}

	// ---- the paint panel, while a brush paints.
	if (painting) {
		const SO::Brush& b = m.brush;
		const std::string sig = [&] { std::string x; for (const std::string& md : b.models) x += md + ","; return x; }();
		if (sig != s.brushSig) { s.brushSig = sig; s.brushSet = b.models.size() > 1 ? b.models : std::vector<std::string>(); }
		const Rect head = col.Row(Surf().controlH);
		const char* done = T("Done painting");
		const float dw = ButtonWidth(done);
		char buf[256];
		TextIn(dl, FontRole::BodyBold, head, Tone::Environment,
			Ellipsize(FontRole::BodyBold, TF("Painting {0}", b.name.c_str()), head.W() - dw - S(10.0f), buf, sizeof(buf)), 0.0f);
		if (Button("donepaint", Rect(head.max.x - dw, head.min.y, head.max.x, head.max.y), done, ButtonKind::Primary)) Props(c, "paint stop");
		if (b.models.size() > 1) {
			std::string names;
			for (const std::string& md : b.models) names += (names.empty() ? "" : " \xC2\xB7 ") + ShortModel(md);
			Note(col, TF("{0}   \xC2\xB7   Ctrl-click a result to add or drop one", names.c_str()));
		} else Note(col, T("Click a result to paint it instead, Ctrl-click to mix several"));
		struct PS { const char* key; const char* label; float lo, hi; int dec; const char* unit; const char* tip; float cur; };
		const PS rows[] = {
			{ "radius", TX("Brush size"), 16, 1024, 0, "u", TX("How wide the circle paints."), b.radius },
			{ "spacing", TX("Spacing"), 4, 512, 0, "u", TX("The least distance between two copies: small packs them tight, large leaves gaps."), b.spacing },
			{ "density", TX("Density"), 5, 400, 0, "%", TX("How full a held brush makes the circle. 100% fills every gap the spacing allows; above 100% packs copies closer, so painting over a patch adds more."), (float)std::lround(b.density * 100.0f) },
			{ "size", TX("Size"), 0.1f, 5, 2, CfgCam::kTimes, TX("The copies' base size. 1\xC3\x97 is the model's size in the game."), b.size },
			{ "jitter", TX("Size variation"), 0, 0.9f, 2, "", TX("How much each copy's size differs from the base, either way."), b.jitter },
			{ "turn", TX("Turn variation"), 0, 180, 0, CfgCam::kDegree, TX("How far each copy is turned at random: 180\xC2\xB0 faces any way, 0 all the same."), b.turn },
		};
		for (const PS& p : rows) {
			float v = 0.0f;
			if (Slider(c, col, p.key, T(p.label), p.cur, p.lo, p.hi, p.dec, p.unit, T(p.tip), true, v))
				Props(c, "paint set %s %.*f", p.key, p.dec, (double)v);
		}
		const char* modes[2] = { T("Paint"), T("Erase") };
		int er = b.erasing ? 1 : 0;
		if (SegmentedRow("erase", col, T("Brush"), modes, 2, er)) Props(c, "paint set erase %d", er);
		Tooltip(T("Erase removes this brush's copies under the circle. Holding Shift erases too."));
		Note(col, T("Hold the mouse over the view to paint; Shift erases; G flies the camera; Esc is done."), Ink::Faint);
	}

	// ---- results: one list that grows as it scrolls.
	std::vector<const std::string*> filteredMeshes;
	if (s.mine) {
		filteredMeshes.reserve(m.meshFiles.size());
		for (const std::string& mf : m.meshFiles)
			if (ContainsQuery(mf, s.query)) filteredMeshes.push_back(&mf);
	}
	{
		const Rect r = col.Row(Surf().controlH);
		Caption(dl, ImVec2(r.min.x, r.Center().y - S(6.0f)), Ink::Muted, T("RESULTS"));
		ImGui::ItemAdd(ImRect(r.min, ImVec2(r.min.x + CaptionWidth(T("RESULTS")), r.max.y)), ImGui::GetID("resultscap"));
		Tooltip(T("Click to preview \xC2\xB7 double-click to place. It follows your mouse over the view until you click."));
		std::string count;
		if (s.mine) count = TN((int)filteredMeshes.size(), "{0} mesh in the meshes folder", "{0} meshes in the meshes folder");
		else if (m.total < 0) count = T("Loading the game\xE2\x80\x99s models\xE2\x80\xA6");
		else if ((int)m.results.size() < m.total) count = TF("Showing {0} of {1} \xC2\xB7 scroll for more", (int)m.results.size(), m.total);
		else count = TN(m.total, "{0} model", "{0} models");
		const char* open = T("Open folder");
		const char* refresh = T("Refresh");
		const float ow = ButtonWidth(open), rw = ButtonWidth(refresh), bh = S(Surf().controlH);
		const float countRight = s.mine ? (r.max.x - ow - rw - S(14.0f)) : r.max.x;
		char cbuf[160];
		const float countLeft = r.min.x + CaptionWidth(T("RESULTS")) + S(10.0f);
		TextIn(dl, FontRole::Small, Rect(countLeft, r.min.y, countRight, r.max.y), Ink::Muted,
			Ellipsize(FontRole::Small, count.c_str(), std::max(S(24.0f), countRight - countLeft), cbuf, sizeof(cbuf)), 1.0f);
		if (s.mine) {
			const float bx = r.max.x - ow - rw - S(6.0f);
			if (Button("openfolder", Rect(bx, r.Center().y - bh * 0.5f, bx + ow, r.Center().y + bh * 0.5f), open, ButtonKind::Plain, true)) Env(c, "folder");
			if (Button("rescan", Rect(r.max.x - rw, r.Center().y - bh * 0.5f, r.max.x, r.Center().y + bh * 0.5f), refresh, ButtonKind::Plain, true)) Env(c, "rescan");
		}
	}
	{
		const size_t n = s.mine ? filteredMeshes.size() : m.results.size();
		const float listH = kResultH * 8.5f;
		const Rect box = col.Take(listH + 6.0f);
		SurfaceBox(dl, box, S(Surf().cardRadius), Surf().well);
		dl->AddRect(box.min, box.max, Surf().lineFaint, S(Surf().cardRadius));
		const Rect area = box.Inset(S(3.0f));
		if (s.resetLibraryScroll) {
			s.resetLibraryScroll = false;
			ImGui::PushID("results");
			ImGui::GetStateStorage()->SetFloat(ImGui::GetID("scroll"), 0.0f);
			ImGui::PopID();
		}
		const float scroll = BeginScroll("results", area);
		const float rowH = S(kResultH);
		const int first = n > 0 ? std::max(0, (int)std::floor(scroll / rowH)) : 0;
		const int last = n > 0 ? std::min((int)n, std::max(0, (int)std::ceil((scroll + area.H()) / rowH))) : 0;
		for (int idx = first; idx < last; ++idx) {
			const size_t i = (size_t)idx;
			const float y = area.min.y - scroll + rowH * (float)idx;
			const Rect rr(area.min.x, y, area.max.x, y + rowH - S(1.0f));
			ImGui::PushID(idx);
			if (s.mine) {
				const std::string& name = *filteredMeshes[i];
				const int hit = ResultRow("r", rr, Icon::Diamond, kKindMesh, name, "meshes", name == s.meshPick, false);
				if (hit == 1) s.meshPick = name;
				else if (hit == 2) { s.meshPick = name; Env(c, "add obj \"%s\"", name.c_str()); }
			} else {
				const SO::Result& res = m.results[i];
				const bool rfx = IsEffect(res.model);
				const std::string from = res.source.empty() ? std::string() : res.source + "  \xC2\xB7  ";
				const bool inBrush = std::find(s.brushSet.begin(), s.brushSet.end(), res.model) != s.brushSet.end();
				const int hit = ResultRow("r", rr, rfx ? Icon::Effects : Icon::Dot, rfx ? kKindEffect : kKindAsset, res.name, from + LastFolder(res.folder),
					res.model == s.previewModel, inBrush);
				if (hit == 2) {
					ShowModel(c, res.model, res.name, from + res.folder);
					Props(c, "place %s", res.model.c_str());
				} else if (hit == 1) {
					// Ctrl-click puts it into (or takes it out of) the brush; while painting a plain
					// click switches the brush to it.
					const std::string prev = s.previewModel;
					ShowModel(c, res.model, res.name, from + res.folder);
					if (io.KeyCtrl && !rfx) {
						if (painting && s.brushSet.empty()) s.brushSet = m.brush.models;
						else if (!painting && s.brushSet.empty() && !prev.empty() && prev != res.model && !IsEffect(prev)) s.brushSet.push_back(prev);
						auto at = std::find(s.brushSet.begin(), s.brushSet.end(), res.model);
						if (at != s.brushSet.end()) s.brushSet.erase(at); else s.brushSet.push_back(res.model);
						if (painting && !s.brushSet.empty()) SendBrush(c, "models", s.brushSet);
					} else if (painting && !rfx) {
						s.brushSet.clear();
						Props(c, "paint models %s", res.model.c_str());
					} else if (!io.KeyCtrl) s.brushSet.clear();
				}
			}
			ImGui::PopID();
		}
		if (n == 0) {
			const char* empty = (s.mine && m.meshFiles.empty()) ? T("No meshes yet. Put an OBJ, GLB or glTF in the meshes folder, then Refresh.")
				: (s.mine || m.total == 0) ? T("No matches") : nullptr;
			if (empty) {
				const char* starts[8]; const char* ends[8];
				const int lines = WrapLines(FontRole::Small, empty, area.W() - S(16.0f), starts, ends, 8);
				for (int l = 0; l < lines; ++l)
					Text(dl, FontRole::Small, ImVec2(area.min.x + S(8.0f), area.min.y + S(6.0f) + S(16.0f) * (float)l), Ink::Muted, starts[l], ends[l]);
			}
		}
		const float contentH = rowH * (float)n;
		EndScroll("results", area, contentH);
		// Near its end the list asks for 20 more (the backend returns the first N matches).
		if (!s.mine && n > 0 && scroll + area.H() >= contentH - rowH * 2.0f && (int)n >= m.limit && m.limit < m.total && m.limit < 4000)
			Search(c, s.query, m.category, std::min(4000, m.limit + kMore));
		col.Gap(Metric::RowGap);
		// Zero-Filter Empty Recovery: 1-click clear when search/category filters out all items.
		const bool zeroFiltered = n == 0 && ((s.mine && !m.meshFiles.empty() && s.query[0] != '\0')
			|| (!s.mine && m.total == 0 && (s.query[0] != '\0' || m.category != "all")));
		if (zeroFiltered) {
			const char* resetLbl[1] = { s.query[0] ? T("Clear search") : T("Show all") };
			if (ButtonRow(col, "libzero", resetLbl, 1) == 0) {
				s.query[0] = '\0';
				s.querySeen.clear();
				s.resetLibraryScroll = true;
				if (!s.mine) Search(c, "", "all", kFirst);
			}
		}
	}
	if (!m.propsMessage.empty()) Note(col, m.propsMessage.c_str(), Ink::Warn);
	// Saved objects held back by the crash-loop guard: load them again or drop them (confirmed).
	if (m.held) {
		const char* labels[2] = { T("Load saved objects"), T("Clear saved objects") };
		const ButtonKind kinds[2] = { ButtonKind::Plain, ButtonKind::Danger };
		const int hit = ButtonRow(col, "held", labels, 2, kinds);
		if (hit == 0) Props(c, "restore");
		else if (hit == 1)
			Confirm(T("Clear saved objects"), T("Clear saved objects"), T("Clear"), [](PanelCtx& cc) { Props(cc, "clear"); });
	}
}

// ============================================================================================ decals

bool DecalsViewActive(PanelCtx& c) {
	const State& s = St();
	(void)c;
	return s.page == 2 && ImGui::GetFrameCount() - s.objectsFrame <= 1;
}

namespace {

void DecalMenu(const SO::Decal& d) {
	State& s = St();
	s.menu.clear(); s.menuText.clear(); s.menuActs.clear();
	const int id = d.id;
	const bool en = d.enabled;
	const char* labels[4] = { T("Duplicate"), T("Place where looking"), en ? T("Hide") : T("Show"), T("Remove") };
	s.menuText = { labels[0], "Ctrl+D", labels[1], "", labels[2], "", labels[3], "Del" };
	std::function<void(PanelCtx&)> acts[4] = {
		[id](PanelCtx& cc) { Decal(cc, "duplicate %d", id); },
		[id](PanelCtx& cc) { Decal(cc, "place %d here", id); },
		[id, en](PanelCtx& cc) { Decal(cc, "set %d enabled %d", id, en ? 0 : 1); },
		[id](PanelCtx& cc) { Decal(cc, "remove %d", id); },
	};
	for (int i = 0; i < 4; ++i) {
		if (i == 3) { Tl::MenuItem sep; sep.kind = Tl::MenuItem::Sep; s.menu.push_back(sep); }
		Tl::MenuItem it;
		it.label = s.menuText[(size_t)i * 2].c_str();
		it.hint = s.menuText[(size_t)i * 2 + 1].empty() ? nullptr : s.menuText[(size_t)i * 2 + 1].c_str();
		it.danger = i == 3;
		it.id = (int)s.menuActs.size();
		s.menuActs.push_back(acts[i]);
		s.menu.push_back(it);
	}
	Tl::OpenMenuAt(ImHashStr("lookscene.menu"), ImGui::GetIO().MousePos);
}

void DSlider(PanelCtx& c, Column& col, const SO::Decal& d, const char* field, const char* label, float cur, float lo, float hi, int dec,
	const char* unit, const char* tip) {
	float v = 0.0f;
	if (Slider(c, col, field, label, cur, lo, hi, dec, unit, tip, true, v)) Decal(c, "set %d %s %.*f", d.id, field, dec, (double)v);
}

void DToggle(PanelCtx& c, Column& col, const SO::Decal& d, const char* field, const char* label, bool on, const char* tip) {
	bool v = on;
	if (SwitchRow(field, col, label, v, on ? T("On") : T("Off"))) Decal(c, "set %d %s %d", d.id, field, on ? 0 : 1);
	Tooltip(tip);
}

// The decal's own words. Kept when the field loses focus, not only on Enter. The buffer's size keeps
// the text to 64 bytes, and ImGui never cuts a character in two.
void DecalTextField(PanelCtx& c, const Rect& r, const SO::Decal& d) {
	static char text[65] = {};
	static int textId = -1;
	static bool dirty = false;
	auto commit = [&]() {
		std::string clean;
		for (const char* p = text; *p; ++p)
			if (*p != '"' && *p != ';') clean += *p;
		Decal(c, "set %d text %s", textId, clean.c_str());
		dirty = false;
	};
	if (textId != d.id && dirty) commit();
	const ImGuiID id = ImGui::GetID("decaltext");
	if (textId != d.id || (!dirty && ImGui::GetActiveID() != id)) std::snprintf(text, sizeof(text), "%s", d.text.c_str());
	textId = d.id;

	const float h = std::min(r.H(), S(Metric::SegH)), rad = S(Surf().controlRadius);
	const Rect f(r.min.x, r.Center().y - h * 0.5f, r.max.x, r.Center().y + h * 0.5f);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(f.min, f.max, Surf().field, rad);
	ImGui::PushFont(Font(FontRole::Body));
	ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Text, Ink::Strong);
	ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, Fade(Acc().base, 0.35f));
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
	const float th = ImGui::GetFontSize(), tx = f.min.x + S(10.0f);
	ImGui::SetCursorScreenPos(ImVec2(tx, f.Center().y - th * 0.5f));
	ImGui::SetNextItemWidth(std::max(S(20.0f), f.max.x - S(6.0f) - tx));
	ImGui::InputText("decaltext", text, sizeof(text), ImGuiInputTextFlags_AutoSelectAll);
	const bool active = ImGui::IsItemActive();
	dirty = dirty || ImGui::IsItemEdited();
	if (!text[0] && !active) dl->AddText(Font(FontRole::Body), th, ImVec2(tx, f.Center().y - th * 0.5f), Ink::Faint,
		T("Click to type decal text\xE2\x80\xA6"));
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(3);
	ImGui::PopFont();
	dl->AddRect(f.min, f.max, active ? Acc().base : Surf().fieldLine, rad, 0, 1.0f);
	if (dirty && !active) commit();   // Enter, Tab or a click elsewhere
}

} // namespace

void DecalsPage(PanelCtx& c, Column& col) {
	const SO& m = c.m.sceneObjects;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	{
		const char* labels[5] = { T("+ Text"), T("+ Image / Logo"), T("+ Wall Video"), T("+ Arrow"), T("+ Ground Route") };
		const int hit = ButtonRow(col, "add", labels, 5);
		Tooltip(T("Projects text, logos, images, videos, arrows, or animated routes onto walls and floors."));
		static const char* const kAdd[5] = { "text wall", "image wall", "video wall", "arrow floor", "route floor" };
		if (hit >= 0) Decal(c, "add %s", kAdd[hit]);
	}

	// The list: a NAME header, six rows at most, the rest scrolling inside it.
	{
		const float rowH = 26.0f;
		const size_t n = m.decals.size();
		const float listH = rowH * (float)std::min<size_t>(std::max<size_t>(n, 1), 6);
		const Rect box = col.Take(rowH + listH + 2.0f);
		dl->AddRectFilled(box.min, box.max, Surf().field, S(4.0f));
		dl->AddRect(box.min, box.max, Surf().fieldLine, S(4.0f));
		const Rect head(box.min.x, box.min.y, box.max.x, box.min.y + S(rowH));
		Caption(dl, ImVec2(head.min.x + S(12.0f), head.Center().y - S(6.0f)), Ink::Muted, T("NAME"));
		ImGui::ItemAdd(ImRect(head.min, head.max), ImGui::GetID("dchead"));
		Tooltip(T("Drag a decal in the view to move it. It sticks to the wall or floor under the cursor."));
		DrawIcon(dl, Icon::Eye, ImVec2(head.max.x - S(15.0f), head.Center().y), S(13.0f), Ink::Faint, 1.6f);
		dl->AddLine(ImVec2(box.min.x, head.max.y), ImVec2(box.max.x, head.max.y), Surf().lineFaint, 1.0f);
		const Rect area(box.min.x, head.max.y, box.max.x, head.max.y + S(listH));
		if (n == 0) TextIn(dl, FontRole::Small, Rect(area.min.x + S(12.0f), area.min.y, area.max.x, area.max.y), Ink::Muted, T("Nothing yet"), 0.0f);
		const float scroll = BeginScroll("decals", area);
		const float sRowH = S(rowH);
		const int first = n > 0 ? std::max(0, (int)std::floor(scroll / sRowH)) : 0;
		const int last = n > 0 ? std::min((int)n, std::max(0, (int)std::ceil((scroll + area.H()) / sRowH))) : 0;
		for (int idx = first; idx < last; ++idx) {
			const size_t i = (size_t)idx;
			const SO::Decal& d = m.decals[i];
			const float y = area.min.y - scroll + sRowH * (float)idx;
			const Rect r(area.min.x, y, area.max.x, y + sRowH);
			ImGui::PushID(idx);
			const bool on = d.id == m.selectedDecal;
			const float a = d.enabled ? 1.0f : 0.45f;
			if (on) dl->AddRectFilled(r.min, r.max, Acc().tint);
			const Rect nameR(r.min.x, r.min.y, r.max.x - S(30.0f), r.max.y);
			const ImGuiID nid = ImGui::GetID("n");
			ImGui::ItemAdd(ImRect(nameR.min, nameR.max), nid);
			bool hov = false, held = false;
			if (ImGui::ButtonBehavior(ImRect(nameR.min, nameR.max), nid, &hov, &held)) Decal(c, "select %d", d.id);
			if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) { Decal(c, "select %d", d.id); DecalMenu(d); }
			if (hov) dl->AddRectFilled(nameR.min, nameR.max, Wash(0x0d), S(3.0f));
			char tag[24];
			ToUpper(d.kind.c_str(), tag, sizeof(tag));
			TextIn(dl, FontRole::Tiny, Rect(r.min.x + S(12.0f), r.min.y, r.min.x + S(58.0f), r.max.y), Fade(Tone::Environment, a), tag, 0.0f);
			char buf[256];
			TextIn(dl, FontRole::Body, Rect(r.min.x + S(60.0f), r.min.y, nameR.max.x, r.max.y), Fade(on ? Acc().base : Ink::Strong, a),
				Ellipsize(FontRole::Body, d.name.c_str(), nameR.max.x - r.min.x - S(64.0f), buf, sizeof(buf)), 0.0f);
			const Rect eye(r.max.x - S(30.0f), r.min.y, r.max.x, r.max.y);
			if (IconButton("eye", eye, d.enabled ? Icon::Eye : Icon::EyeOff, ButtonKind::Ghost, true, d.enabled ? T("Hide in the view") : T("Show in the view")))
				Decal(c, "set %d enabled %d", d.id, d.enabled ? 0 : 1);
			ImGui::PopID();
		}
		EndScroll("decals", area, S(rowH) * (float)n);
		col.Gap(Metric::RowGap);
	}

	const SO::Decal* sel = m.SelectedDecal();
	if (!sel) return;
	const SO::Decal& d = *sel;
	// Two-row selected decal header so title is never crushed by actions on narrow/translated panels.
	{
		const Rect tr = col.Take(24.0f);
		char buf[256];
		const std::string title = d.name + "  (" + d.kind + ")";
		TextIn(dl, FontRole::BodyBold, tr, Ink::Strong, Ellipsize(FontRole::BodyBold, title.c_str(), tr.W(), buf, sizeof(buf)), 0.0f);
		col.Gap(4.0f);
		const char* labels[3] = { T("Place where looking"), T("Dup"), T("Remove") };
		const ButtonKind kinds[3] = { ButtonKind::Primary, ButtonKind::Plain, ButtonKind::Danger };
		const char* tips[3] = { T("Moves it onto the wall or floor in front of the camera."), nullptr, nullptr };
		const int hit = ButtonRow(col, "decalacts", labels, 3, kinds, nullptr, tips);
		if (hit == 0) Decal(c, "place %d here", d.id);
		else if (hit == 1) Decal(c, "duplicate %d", d.id);
		else if (hit == 2) {
			const int did = d.id;
			if (d.kind == "route" && d.routeCount > 0)
				Confirm(T("Remove"), TF("{0} waypoints placed.", d.routeCount), T("Remove"), [did](PanelCtx& cc) { Decal(cc, "remove %d", did); });
			else Decal(c, "remove %d", did);
		}
	}

	if (d.kind == "text") {
		SubHead(col, T("Text"));
		DecalTextField(c, col.Row(), d);
		DSlider(c, col, d, "fontSize", T("Font size"), d.fontSize, 18, 160, 0, "px", T("Bigger text is also sharper."));
		DToggle(c, col, d, "outline", T("Dark outline"), d.outline, T("Adds a dark border around letters so text stays readable on bright walls."));
	} else if (d.kind == "image" || d.kind == "video") {
		SubHead(col, T("Wall image / video"));
		const char* labels[2] = { T("Choose Image / Logo\xE2\x80\xA6"), T("Choose Video\xE2\x80\xA6") };
		const int hit = ButtonRow(col, "media", labels, 2);
		Tooltip(T("Pick a PNG/JPG logo or an MP4/MOV/WMV video file to project onto walls and floors."));
		if (hit == 0) Decal(c, "pickmedia %d image", d.id);
		else if (hit == 1) Decal(c, "pickmedia %d video", d.id);
		Note(col, m.decalPickerPending ? T("Choosing file\xE2\x80\xA6") : d.mediaPath.empty() ? T("No file chosen yet.") : d.mediaPath.c_str());
		if (d.kind == "video") {
			DSlider(c, col, d, "videoSpeed", T("Video speed"), d.videoSpeed, 0.1f, 3.0f, 2, "x", T("1 is normal speed. It follows demo playback."));
			DToggle(c, col, d, "videoLoop", T("Loop video"), d.videoLoop, nullptr);
		}
	} else if (d.kind == "arrow") {
		SubHead(col, T("Arrow"));
		DSlider(c, col, d, "arrowHead", T("Head size"), d.arrowHead, 0.15f, 0.7f, 2, "", nullptr);
		DSlider(c, col, d, "arrowShaft", T("Shaft width"), d.arrowShaft, 0.08f, 0.5f, 2, "", nullptr);
		DSlider(c, col, d, "arrowPulse", T("Pulse speed"), d.arrowPulse, 0, 8, 1, "", T("Animates a traveling glow along the arrow."));
		DToggle(c, col, d, "arrowDashed", T("Dashed shaft"), d.arrowDashed, T("Splits the arrow shaft into animated dashes."));
	} else if (d.kind == "route") {
		SubHead(col, T("Animated ground route"));
		const char* labels[3] = { T("+ Point here"), T("Undo point"), T("Start draw now") };
		const int hit = ButtonRow(col, "route", labels, 3);
		Tooltip(T("Adds waypoints along the floor where the camera aims, and starts the route drawing from the current demo time."));
		static const char* const kRoute[3] = { "addpoint", "undo", "startnow" };
		if (hit >= 0) Decal(c, "route %d %s", d.id, kRoute[hit]);
		Note(col, TF("{0} waypoints placed.", d.routeCount));
		float v = 0.0f;
		if (Slider(c, col, "routeProgress", T("Draw progress"), (float)std::lround(d.routeProgress * 100.0f), 0, 100, 0, "%",
				T("Used when Animate draw-on is off."), true, v))
			Decal(c, "set %d routeProgress %.3f", d.id, v / 100.0f);
		DSlider(c, col, d, "routeDuration", T("Draw duration"), d.routeDuration, 0.3f, 20, 1, "s", T("Seconds it takes the route to draw from start to finish."));
		DSlider(c, col, d, "routeWidth", T("Line width"), d.routeWidth, 4, 64, 0, "u", nullptr);
		DToggle(c, col, d, "routeAnimate", T("Animate draw-on"), d.routeAnimate, T("Draws the route smoothly across the ground over Duration seconds."));
		DToggle(c, col, d, "routeDashed", T("Dashed line"), d.routeDashed, nullptr);
		DToggle(c, col, d, "routeArrowCap", T("Arrowhead tip"), d.routeArrowCap, T("Draws a directional arrow at the leading tip as the route draws."));
	}
	if (d.kind != "route") {
		SubHead(col, T("Transform & projection"));
		DSlider(c, col, d, "width", T("Width"), d.width, 8, 512, 0, "u", nullptr);
		DSlider(c, col, d, "height", T("Height"), d.height, 8, 512, 0, "u", nullptr);
		DSlider(c, col, d, "depth", T("Depth"), d.depth, 8, 256, 0, "u", T("How deep the projection reaches into walls/floors."));
		DSlider(c, col, d, "pitch", T("Pitch"), d.ang[0], -180, 180, 0, CfgCam::kDegree, T("Tilt up or down (90\xC2\xB0 points straight into the floor)."));
		DSlider(c, col, d, "yaw", T("Yaw"), d.ang[1], -180, 180, 0, CfgCam::kDegree, T("Horizontal facing angle."));
		DSlider(c, col, d, "roll", T("Roll"), d.ang[2], -180, 180, 0, CfgCam::kDegree, T("Rotates the decal in the wall/floor plane."));
	}

	SubHead(col, T("Appearance"));
	{
		static const char* const kBlend[4] = { "alpha", "lit", "additive", "multiply" };
		const char* blends[4] = { T("Alpha"), T("Lit Paint"), T("Glow"), T("Multiply") };
		int cur = 0;
		for (int i = 0; i < 4; ++i)
			if (d.blend == kBlend[i]) cur = i;
		if (SegmentedRow("blend", col, T("Blend"), blends, 4, cur)) Decal(c, "set %d blend %s", d.id, kBlend[cur]);
		Tooltip(T("Lit Paint takes the map\xE2\x80\x99s lighting, so posters and lines darken in shadow."));
	}
	{
		float v = 0.0f;
		if (Slider(c, col, "opacity", T("Opacity"), (float)std::lround(d.color[3] * 100.0f), 0, 100, 0, "%", nullptr, true, v))
			Decal(c, "set %d opacity %.3f", d.id, v / 100.0f);
	}
	DToggle(c, col, d, "skipPlayers", T("Skip players"), d.skipPlayers, T("Keeps decals off players walking past."));
	{
		// The tint choices: the values the old page sent, and a chip of each.
		struct Tint { const char* rgb; ImU32 chip; const char* name; };
		static const Tint kTints[6] = {
			{ "1 1 1", Rgb(0xffffff), TX("White") }, { "1 0.8 0.2", Rgb(0xffcc33), TX("Gold") }, { "0.25 0.9 0.72", Rgb(0x40e6b8), TX("Teal") },
			{ "1 0.32 0.28", Rgb(0xff5247), TX("Red") }, { "0.35 0.72 1", Rgb(0x59b8ff), TX("Blue") }, { "0.85 0.45 1", Rgb(0xd973ff), TX("Violet") },
		};
		ImU32 chips[6];
		const char* names[6];
		int cur = -1;
		for (int i = 0; i < 6; ++i) {
			chips[i] = kTints[i].chip;
			names[i] = T(kTints[i].name);
			float r = 0, g = 0, b = 0;
			if (std::sscanf(kTints[i].rgb, "%f %f %f", &r, &g, &b) == 3 && std::fabs(r - d.color[0]) < 0.01f && std::fabs(g - d.color[1]) < 0.01f
				&& std::fabs(b - d.color[2]) < 0.01f)
				cur = i;
		}
		const int hit = CfgCam::Swatches(col, "tint", T("Tint colour"), chips, names, 6, cur);
		if (hit >= 0) Decal(c, "set %d color %s", d.id, kTints[hit].rgb);
	}

	SubHead(col, T("Attach to scene object"));
	{
		std::vector<std::string> caps;
		std::vector<int> ids;
		caps.push_back(T("World (none)"));
		ids.push_back(-1);
		int cur = 0;
		for (const SO::EnvObject& o : m.objects) {
			caps.push_back(!o.asset.empty() ? o.asset : o.kind + " " + std::to_string(o.id));
			ids.push_back(o.id);
			if (o.id == d.attachObjectId) cur = (int)ids.size() - 1;
		}
		std::vector<const char*> labels;
		labels.reserve(caps.size());
		for (const std::string& cap : caps) labels.push_back(cap.c_str());
		const int hit = DropdownRow("attach", col, T("Attach to"), labels.data(), (int)labels.size(), cur);
		if (hit >= 0) {
			if (ids[(size_t)hit] > 0) Decal(c, "attach %d %d", d.id, ids[(size_t)hit]);
			else Decal(c, "attach %d off", d.id);
		}
	}
}

// ============================================================================================ map lights

void MapLightsPage(PanelCtx& c, Column& col) {
	State& s = St();
	const LookModel& lk = c.m.look;
	const double now = ImGui::GetTime();
	if (s.mapLightsResetArmed && (lk.lightsOff == 0 || now - s.mapLightsResetAt > 4.0)) s.mapLightsResetArmed = false;
	const char* labels[2] = { T("Edit lights"), Either(s.mapLightsResetArmed, T("Click again to confirm"), T("Turn all back on")) };
	const ButtonKind kinds[2] = { lk.lightEditor ? ButtonKind::Toggled : ButtonKind::Primary,
		s.mapLightsResetArmed ? ButtonKind::DangerFill : ButtonKind::Danger };
	const bool en[2] = { true, lk.lightsOff > 0 };
	const char* tips[2] = {
		T("Shows a marker on every map light. Aim at one and press F to switch it off or on; Esc finishes. Saved for this map."),
		nullptr };
	const int hit = ButtonRow(col, "maplights", labels, 2, kinds, en, tips);
	// The UI stays up: the view is the game picture, and Esc there ends the editor (ViewEscape).
	if (hit == 0) { s.mapLightsResetArmed = false; c.act.Run("mirv_relight lighteditor on"); }
	else if (hit == 1) {
		if (s.mapLightsResetArmed) { s.mapLightsResetArmed = false; c.act.Run("mirv_relight lights reset"); }
		else { s.mapLightsResetArmed = true; s.mapLightsResetAt = now; }
	}
	Note(col, lk.lightEditor ? T("Editing lights: aim at a light and press F, Esc to finish.")
		: lk.lightsOff ? TN(lk.lightsOff, "{0} light switched off on this map.", "{0} lights switched off on this map.") : T("Every map light is on."));
}

} // namespace LookSc
} // namespace Ui
} // namespace Filmmaker
