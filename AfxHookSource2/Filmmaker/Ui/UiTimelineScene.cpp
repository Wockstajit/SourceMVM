// The timeline's scene rows: every animated setting, every placed camera and light, and the camera
// shake's Strength and Speed. Their values at the playhead are edited in the tracks column (drag,
// double-click to type, a colour picker, a list), their keys in the lanes (UiTimelineLanes.cpp) and in
// the graph (UiTimelineGraph.cpp); this file holds what those share: the rows, the selection, the
// actions and the menus.
//
// The scene track (Movie/SceneKeys.cpp) owns the keys, the selection and the undo steps; every edit is a
// `scenekeys ...` line. A drag runs between `editbegin` and `editend`, so it is one undo step, and Esc
// sends `editcancel`. Shake keys sit on camera keys and are written with `pathshake set @tick ...`.
//
// Engine-free.

#include "UiTimelineInternal.h"

#include "Sections/RenderCommon.h"
#include "UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Tl {

namespace {

using SK = SceneKeysModel;

// ---- number cells: one is dragged or typed into at a time.

struct CellState {
	ImGuiID active = 0, editing = 0;
	int editFrames = 0;
	float x0 = 0.0f;
	double v0 = 0.0, last = 0.0;
	bool moved = false, fine = false;
} g_cell;

struct CellResult {
	bool begin = false, change = false, end = false, cancel = false; // a drag: begin, changes, then one of the last two
	bool typed = false;                                              // Enter in the field
	double v = 0.0;
};

struct CellSpec { double min = 0.0, max = 1.0, perPx = 1.0; int decimals = 1; const char* unit = ""; };

// Live 0ms drag readout pill on the foreground draw list while scrubbing a number cell.
void CellDragPill(ImVec2 anchor, const char* text) {
	if (!text || !*text) return;
	const ImVec2 sz = TextSize(FontRole::NumSmall, text);
	const float padX = S(8.0f), padY = S(4.0f);
	const float w = std::ceil(sz.x + padX * 2.0f), h = std::ceil(sz.y + padY * 2.0f);
	const ImVec2 ds = ImGui::GetIO().DisplaySize;
	float x = anchor.x + S(12.0f), y = anchor.y - h - S(10.0f);
	if (x + w > ds.x - S(6.0f)) x = anchor.x - w - S(12.0f);
	if (y < S(6.0f)) y = anchor.y + S(18.0f);
	x = std::clamp(x, S(4.0f), std::max(S(4.0f), ds.x - w - S(4.0f)));
	y = std::clamp(y, S(4.0f), std::max(S(4.0f), ds.y - h - S(4.0f)));
	const Rect box(x, y, x + w, y + h);
	ImDrawList* fg = ImGui::GetForegroundDrawList();
	ElevatedSurface(fg, box, Surf(), S(Surf().controlRadius));
	TextIn(fg, FontRole::NumSmall, box, Ink::Strong, text, 0.5f);
}

double RoundTo(double v, int decimals) {
	const double q = std::pow(10.0, decimals);
	return std::round(v * q) / q;
}

CellResult NumberCell(const char* id, const Rect& r, double value, const CellSpec& sp, ImU32 ink, bool enabled = true,
	ImU32 accent = 0, const char* channelLabel = nullptr) {
	CellResult out;
	ImGui::PushID(id);
	const ImGuiID cid = ImGui::GetID("v");
	const ImGuiIO& io = ImGui::GetIO();
	ImDrawList* dl = DL();
	if (g_cell.editing == cid) {
		if (g_cell.editFrames == 0) ImGui::SetKeyboardFocusHere();
		std::string typed;
		const bool entered = RenderParts::TextField("edit", r, Fmt("%.*f", sp.decimals, value), nullptr, true, true, typed);
		ImGui::PushID("edit");
		const ImGuiID input = ImGui::GetID("##in");
		ImGui::PopID();
		++g_cell.editFrames;
		if (entered) {
			for (char& ch : typed)
				if (ch == ',') ch = '.';
			char* end = nullptr;
			const double d = std::strtod(typed.c_str(), &end);
			if (end != typed.c_str() && std::isfinite(d)) { out.typed = true; out.v = std::clamp(d, sp.min, sp.max); }
			g_cell.editing = 0;
		} else if (g_cell.editFrames > 2 && ImGui::GetActiveID() != input) {
			g_cell.editing = 0;
		}
		ImGui::PopID();
		return out;
	}
	bool hov = false, held = false;
	if (enabled) {
		ImGui::ItemAdd(ImRect(r.min, r.max), cid);
		if (ImGui::ButtonBehavior(ImRect(r.min, r.max), cid, &hov, &held, ImGuiButtonFlags_PressedOnClick)) {
			if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
				g_cell.editing = cid;
				g_cell.editFrames = 0;
				g_cell.active = 0;
			} else {
				g_cell.active = cid;
				g_cell.x0 = io.MousePos.x;
				g_cell.v0 = g_cell.last = value;
				g_cell.moved = false;
				g_cell.fine = io.KeyShift;
			}
		}
	}
	if (g_cell.active == cid) {
		if (held && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
			out.cancel = g_cell.moved;
			g_cell.active = 0;
		} else if (held) {
			if (io.KeyShift != g_cell.fine) { // the speed changes from here on, never the value under the pointer
				g_cell.fine = io.KeyShift;
				g_cell.x0 = io.MousePos.x;
				g_cell.v0 = g_cell.last;
			}
			if (!g_cell.moved && std::fabs(io.MousePos.x - g_cell.x0) > S(3.0f)) {
				g_cell.moved = true;
				g_cell.x0 = io.MousePos.x;
				out.begin = true;
			}
			if (g_cell.moved) {
				// Divide by Scale() so scrub sensitivity is invariant across 720p..4K and UI scale settings.
				const double dx = (double)(io.MousePos.x - g_cell.x0) / (double)std::max(0.25f, Scale());
				const double per = sp.perPx * (g_cell.fine ? 0.2 : 1.0);
				const double nv = std::clamp(RoundTo(g_cell.v0 + dx * per, sp.decimals + 1), sp.min, sp.max);
				if (nv != g_cell.last) { out.change = true; g_cell.last = nv; }
			}
		} else {
			out.end = g_cell.moved;
			g_cell.active = 0;
		}
	}
	const bool dragging = g_cell.active == cid && g_cell.moved;
	out.v = g_cell.last;
	const Surface& s = Surf();
	if (hov || dragging) {
		dl->AddRectFilled(r.min, r.max, s.field, S(3.0f));
		dl->AddRect(r.min, r.max, dragging ? Acc().base : s.fieldLine, S(3.0f), 0, 1.0f);
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
	} else if (enabled) {
		dl->AddRectFilled(r.min, r.max, Fade(s.field, 0.55f), S(3.0f));
		dl->AddRect(r.min, r.max, s.lineFaint, S(3.0f), 0, 1.0f);
	}
	if (accent != 0) {
		const float barInset = S(4.0f);
		const float barH = S(1.8f);
		if (r.W() > barInset * 2.0f + S(4.0f))
			dl->AddRectFilled(ImVec2(r.min.x + barInset, r.max.y - barH), ImVec2(r.max.x - barInset, r.max.y),
				Fade(accent, dragging ? 1.0f : (hov ? 0.85f : 0.55f)), barH * 0.5f);
	}
	TextIn(dl, FontRole::Num, Rect(r.min.x, r.min.y, r.max.x - S(4.0f), r.max.y), ink,
		Num(dragging ? g_cell.last : value, sp.decimals, sp.unit), 1.0f);
	if (dragging) {
		const char* valStr = Num(g_cell.last, sp.decimals, sp.unit);
		CellDragPill(io.MousePos, channelLabel ? Fmt("%s %s", channelLabel, valStr) : valStr);
	} else if (hov && !held) {
		const char* tip = T("Drag to change \xC2\xB7 Shift is finer \xC2\xB7 double-click to type a value");
		Tooltip(channelLabel ? Fmt("%s \xC2\xB7 %s", channelLabel, tip) : tip);
	}
	ImGui::PopID();
	return out;
}

bool EndsWith(const std::string& s, const char* tail) {
	const size_t n = std::strlen(tail);
	return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

// How a property reads and how far a pixel moves it (the old dock's scrub steps).
CellSpec SpecOf(const SK::Property& p) {
	CellSpec sp;
	sp.min = p.min;
	sp.max = p.max;
	const double span = std::max(1e-6, p.max - p.min);
	if (p.object >= 0 && p.part == 0) { sp.perPx = 1.0; sp.decimals = 0; return sp; }
	if (p.kind == SK::Kind::Angle || EndsWith(p.id, ".cone")) { sp.perPx = 0.25; sp.decimals = 1; sp.unit = "\xC2\xB0"; return sp; }
	if (EndsWith(p.id, ".fov")) { sp.perPx = 0.1; sp.decimals = 1; return sp; }
	sp.perPx = std::min(span / 600.0, 1.0);
	sp.decimals = span >= 2000.0 ? 0 : span >= 50.0 ? 1 : span >= 2.0 ? 2 : 3;
	return sp;
}

// ---- value edits on the scene track

int g_editTick = INT_MIN; // the tick the running drag keys

void Pause(PanelCtx& c) {
	// A value is keyed at the playhead: it has to stand still.
	if (!c.m.demo.paused) c.act.Run("demo_pause");
}

void BeginEdit(PanelCtx& c) {
	Pause(c);
	ClearKeySelection(); // the key being written becomes the selection
	c.act.Run("mirv_filmmaker scenekeys editbegin");
	g_editTick = (int)std::lround(PlayheadTick(c));
}

// The demo runs on for a tick or two after it is told to pause: a drag that began before that starts
// over on the tick it stopped at, so it never leaves a key behind on the way.
void HoldEditTick(PanelCtx& c) {
	const int tick = (int)std::lround(PlayheadTick(c));
	if (tick == g_editTick) return;
	c.act.Run("mirv_filmmaker scenekeys editcancel");
	c.act.Run("mirv_filmmaker scenekeys editbegin");
	g_editTick = tick;
}

void SendNumber(PanelCtx& c, const SK::Property& p, const CellResult& r) {
	if (r.begin) BeginEdit(c);
	if (r.change) {
		HoldEditTick(c);
		c.act.Run("mirv_filmmaker scenekeys set %s %.4f", p.id.c_str(), r.v);
	}
	if (r.end) c.act.Run("mirv_filmmaker scenekeys editend");
	if (r.cancel) c.act.Run("mirv_filmmaker scenekeys editcancel");
	if (r.typed) {
		Pause(c);
		ClearKeySelection();
		c.act.Run("mirv_filmmaker scenekeys set %s %.4f", p.id.c_str(), r.v);
	}
}

// ---- colours: a property of 3 or 4 components, or an object's Red, Green and Blue.

struct ColourTarget { std::string id; int first = -1, count = 0; }; // id of the first property
ColourTarget g_colour;
float g_rgba[4] = { 1, 1, 1, 1 };
bool g_colourEdit = false, g_colourDead = false; // a drag in the picker; Esc ended it with the button still down
ImVec2 g_colourAt;
ImGuiID ColourId() { return ImHashStr("tl.scene.colour"); }

int ReadColour(const SK& m, int first, int count, float out[4]) {
	const SK::Property& p = m.props[(size_t)first];
	const int n = count >= 3 ? 3 : p.components;
	out[3] = 1.0f;
	for (int i = 0; i < n && i < 4; ++i)
		out[i] = (float)std::clamp((count >= 3 ? m.props[(size_t)(first + i)].value[0] : p.value[i]) / 255.0, 0.0, 1.0);
	return n;
}

void SendColour(PanelCtx& c, const SK& m, int first, int count, int n) {
	int v[4];
	for (int i = 0; i < 4; ++i) v[i] = (int)std::lround(std::clamp(g_rgba[i], 0.0f, 1.0f) * 255.0f);
	const SK::Property& p = m.props[(size_t)first];
	if (count >= 3)
		for (int i = 0; i < 3; ++i) c.act.Run("mirv_filmmaker scenekeys set %s %d", m.props[(size_t)(first + i)].id.c_str(), v[i]);
	else if (n == 4) c.act.Run("mirv_filmmaker scenekeys set %s %d %d %d %d", p.id.c_str(), v[0], v[1], v[2], v[3]);
	else c.act.Run("mirv_filmmaker scenekeys set %s %d %d %d", p.id.c_str(), v[0], v[1], v[2]);
}

void ColourPopup(PanelCtx& c) {
	if (!ImGui::IsPopupOpen(ColourId(), ImGuiPopupFlags_None)) {
		if (g_colourEdit) { c.act.Run("mirv_filmmaker scenekeys editend"); g_colourEdit = false; }
		return;
	}
	const SK& m = c.m.sceneKeys;
	int first = -1;
	for (size_t i = 0; i < m.props.size(); ++i)
		if (m.props[i].id == g_colour.id) { first = (int)i; break; }
	const float w = S(232.0f), pad = S(10.0f);
	const int n = first < 0 ? 3 : (g_colour.count >= 3 ? 3 : m.props[(size_t)first].components);
	const float bar = S(16.0f);
	const float side = w - pad * 2.0f - (bar + S(6.0f)) * (n == 4 ? 2.0f : 1.0f);
	const float h = pad * 2.0f + side + S(8.0f) + S(26.0f);
	const ImVec2 disp = ImGui::GetIO().DisplaySize;
	const ImVec2 at(std::clamp(g_colourAt.x, S(4.0f), std::max(S(4.0f), disp.x - w - S(4.0f))),
		std::clamp(g_colourAt.y, S(4.0f), std::max(S(4.0f), disp.y - h - S(4.0f))));
	ImGui::SetNextWindowPos(at);
	ImGui::SetNextWindowSize(ImVec2(w, h));
	ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
	const bool open = ImGui::BeginPopupEx(ColourId(), ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
	if (open) {
		const Rect pr(ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x + w, ImGui::GetWindowPos().y + h));
		ElevatedSurface(DL(), pr, Surf(), S(Surf().popupRadius));
		if (first < 0) ImGui::CloseCurrentPopup();
		else {
			if (!g_colourEdit && !ImGui::IsAnyItemActive()) ReadColour(m, first, g_colour.count, g_rgba);
			ImGui::SetCursorScreenPos(ImVec2(pr.min.x + pad, pr.min.y + pad));
			ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(S(6.0f), S(6.0f)));
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
			ImGui::PushFont(Font(FontRole::Small));
			ImGui::SetNextItemWidth(w - pad * 2.0f);
			ImGuiColorEditFlags flags = ImGuiColorEditFlags_PickerHueBar | ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoInputs
				| ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_NoOptions | ImGuiColorEditFlags_NoTooltip;
			flags |= n == 4 ? ImGuiColorEditFlags_AlphaBar : ImGuiColorEditFlags_NoAlpha;
			const bool moved = ImGui::ColorPicker4("##picker", g_rgba, flags);
			ImGui::PopFont();
			ImGui::PopStyleVar(2);
			const bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
			if (!down) g_colourDead = false;
			if (moved && !g_colourDead) {
				if (!g_colourEdit) { BeginEdit(c); g_colourEdit = true; }
				HoldEditTick(c);
				SendColour(c, m, first, g_colour.count, n);
			}
			const bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
			if (g_colourEdit && esc) {
				c.act.Run("mirv_filmmaker scenekeys editcancel");
				g_colourEdit = false;
				g_colourDead = true;
			} else if (g_colourEdit && !down) {
				c.act.Run("mirv_filmmaker scenekeys editend");
				g_colourEdit = false;
			} else if (esc && !ImGui::GetIO().WantTextInput) ImGui::CloseCurrentPopup();
			// The same colour as text (with subtle alpha checkerboard behind RGBA swatches).
			const int r8 = (int)std::lround(g_rgba[0] * 255.0f), g8 = (int)std::lround(g_rgba[1] * 255.0f),
				b8 = (int)std::lround(g_rgba[2] * 255.0f), a8 = n == 4 ? (int)std::lround(g_rgba[3] * 255.0f) : 255;
			const Rect hex(pr.min.x + pad, pr.max.y - pad - S(26.0f), pr.max.x - pad, pr.max.y - pad);
			const Rect sw(hex.min.x, hex.min.y, hex.min.x + S(40.0f), hex.max.y);
			if (n == 4) {
				const float cs = S(6.5f);
				DL()->PushClipRect(sw.min, sw.max, true);
				DL()->AddRectFilled(sw.min, sw.max, Surf().well, S(3.0f));
				for (int cy = 0; cy < 4; ++cy)
					for (int cx = 0; cx < 7; ++cx)
						if ((cx + cy) & 1)
							DL()->AddRectFilled(ImVec2(sw.min.x + cx * cs, sw.min.y + cy * cs),
								ImVec2(sw.min.x + (cx + 1) * cs, sw.min.y + (cy + 1) * cs), Surf().control);
				DL()->PopClipRect();
			}
			DL()->AddRectFilled(sw.min, sw.max, IM_COL32(r8, g8, b8, a8), S(3.0f));
			DL()->AddRect(sw.min, sw.max, Surf().controlLine, S(3.0f), 0, 1.0f);
			std::string typed;
			if (RenderParts::TextField("hex", Rect(sw.max.x + S(8.0f), hex.min.y, hex.max.x, hex.max.y), Fmt("#%02X%02X%02X", r8, g8, b8), nullptr, false, true, typed)) {
				unsigned rgb = 0;
				const char* s = typed.c_str();
				if (*s == '#') ++s;
				if (std::string(s).size() == 6 && std::sscanf(s, "%x", &rgb) == 1) {
					g_rgba[0] = (float)((rgb >> 16) & 255) / 255.0f;
					g_rgba[1] = (float)((rgb >> 8) & 255) / 255.0f;
					g_rgba[2] = (float)(rgb & 255) / 255.0f;
					BeginEdit(c);
					SendColour(c, m, first, g_colour.count, n);
					c.act.Run("mirv_filmmaker scenekeys editend");
				}
			}
		}
		ImGui::EndPopup();
	}
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(2);
}

// ---- lists

std::string g_choiceId; // the property whose list is open
ImGuiID ChoiceId() { return ImHashStr("tl.scene.choice"); }

const char* OptionLabel(const SK::Property& p) {
	for (const SK::Option& o : p.options)
		if (o.value == p.choice) return T(o.label.c_str());
	return p.choice.c_str();
}

void ChoicePopup(PanelCtx& c) {
	if (!ImGui::IsPopupOpen(ChoiceId(), ImGuiPopupFlags_None)) return;
	const SK::Property* p = nullptr;
	for (const SK::Property& q : c.m.sceneKeys.props)
		if (q.id == g_choiceId) p = &q;
	if (!p) { ImGui::ClosePopupToLevel(0, true); return; }
	static std::vector<std::string> names;
	static std::vector<const char*> labels;
	names.clear();
	labels.clear();
	int cur = -1;
	for (const SK::Option& o : p->options) {
		if (o.value == p->choice) cur = (int)names.size();
		names.push_back(T(o.label.c_str()));
	}
	for (const std::string& s : names) labels.push_back(s.c_str());
	const int pick = ListMenu(ChoiceId(), labels.data(), (int)labels.size(), cur, S(170.0f));
	if (pick < 0) return;
	Pause(c);
	ClearKeySelection();
	c.act.Run("mirv_filmmaker scenekeys set %s %s", p->id.c_str(), p->options[(size_t)pick].value.c_str());
}

// ---- rows

const char* RowName(const SK& m, const SceneRow& sr) {
	if (sr.kind == SceneRow::Object) return m.objects[(size_t)sr.object].name.c_str();
	if (sr.kind == SceneRow::Group) return T(m.groups[(size_t)sr.group].title.c_str());
	const SK::Property& p = m.props[(size_t)sr.first];
	if (sr.kind == SceneRow::Part && sr.count > 1) return p.part == 0 ? T("Position") : p.part == 1 ? T("Rotation") : T("Color");
	if (EndsWith(p.id, ".radius") && p.object >= 0) return T("Emitter size");
	return T(p.label.c_str());
}

// What `scenekeys mute` and `clear` call the row, "" for one that has to be named property by property.
std::string RowTarget(const SK& m, const SceneRow& sr) {
	if (sr.kind == SceneRow::Object) return "objects." + std::to_string(m.objects[(size_t)sr.object].id);
	if (sr.kind == SceneRow::Group) return m.groups[(size_t)sr.group].id;
	return sr.count == 1 ? m.props[(size_t)sr.first].id : std::string();
}

std::vector<int> g_props; // RowProps' reusable buffer

bool RowMuted(const SK& m, const SceneRow& sr) {
	RowProps(m, &sr, g_props);
	for (int i : g_props)
		if (!m.props[(size_t)i].muted) return false;
	return !g_props.empty();
}

int RowKeyCount(const SK& m, const SceneRow& sr) {
	RowProps(m, &sr, g_props);
	int n = 0;
	for (int i : g_props) n += (int)m.props[(size_t)i].keys.size();
	return n;
}

// Runs one scenekeys verb over a row as one undo step.
void OverRow(PanelCtx& c, const SceneRow& sr, const char* verb, const char* tail) {
	const SK& m = c.m.sceneKeys;
	const std::string target = RowTarget(m, sr);
	if (!target.empty()) { c.act.Run("mirv_filmmaker scenekeys %s %s%s", verb, target.c_str(), tail); return; }
	c.act.Run("mirv_filmmaker scenekeys editbegin");
	for (int i = 0; i < sr.count; ++i) c.act.Run("mirv_filmmaker scenekeys %s %s%s", verb, m.props[(size_t)(sr.first + i)].id.c_str(), tail);
	c.act.Run("mirv_filmmaker scenekeys editend");
}

// Keys the row at a tick with the values it has there.
void AddRowKeys(PanelCtx& c, const SceneRow& sr, int tick) {
	const SK& m = c.m.sceneKeys;
	ClearKeySelection();
	RowProps(m, &sr, g_props);
	c.act.Run("mirv_filmmaker scenekeys editbegin");
	for (int i : g_props) c.act.Run("mirv_filmmaker scenekeys graphadd %s %d", m.props[(size_t)i].id.c_str(), tick);
	c.act.Run("mirv_filmmaker scenekeys editend");
}

// A small icon in the row; true when pressed.
bool RowIcon(const char* id, const Rect& r, Icon icon, ImU32 ink, const char* tip, bool enabled = true, bool filledDiamond = false) {
	bool hov = false, held = false;
	ImGuiID iid;
	const bool pressed = Hit(id, r, &hov, &held, &iid) && PressedButton() == 0 && enabled;
	if (enabled && hov) {
		ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		DL()->AddRectFilled(ImVec2(r.min.x + S(1.0f), r.min.y + S(3.0f)), ImVec2(r.max.x - S(1.0f), r.max.y - S(3.0f)),
			Surf().controlHover, S(3.0f));
	}
	const ImU32 col = !enabled ? Fade(Ink::Faint, 0.4f) : (hov ? Ink::Strong : ink);
	if (icon == Icon::Diamond) Diamond(DL(), r.Center(), S(4.5f), col, filledDiamond, S(1.3f));
	else DrawIcon(DL(), icon, r.Center(), S(12.0f), col, 2.2f);
	if (hov && tip) Tooltip(tip);
	return pressed;
}

SceneRow g_menuRow;
bool g_menuHasRow = false, g_menuOnKey = false;
int g_menuTick = 0;
std::string g_menuProp; // the row's first property: the rows are rebuilt while the menu is open
std::vector<SceneKeyRef> g_refs;
std::vector<int> g_shakeSel;
bool g_slim = false;

ImGuiID SceneMenuId() { return ImHashStr("tl.scenemenu"); }
ImGuiID TrackMenuId() { return ImHashStr("tl.trackmenu"); }

// ---- camera values: a drag between keys places a key first, so the value waits for it to exist.

struct CameraEdit {
	bool open = false, dirty = false, ending = false;
	int tick = 0, ch = 0;
	double v = 0.0, until = 0.0;
} g_camEdit;

void BeginCameraEdit(PanelCtx& c, int ch) {
	Pause(c);
	ClearSceneSelection(c);
	g_camEdit = CameraEdit();
	g_camEdit.open = true;
	g_camEdit.ch = ch;
	g_camEdit.tick = (int)std::lround(PlayheadTick(c));
	c.act.Run("mirv_filmmaker camtl editbegin");
	if (KeyAtTick(c.m.path, g_camEdit.tick) < 0) c.act.Run("mirv_filmmaker camtl addkey");
}

void CameraEditPump(PanelCtx& c) {
	CameraEdit& e = g_camEdit;
	if (!e.open) return;
	// Told to pause, the demo runs on for a tick or two: the key is where it stood when it was placed.
	int idx = -1;
	for (int d = 0; d <= 4 && idx < 0; ++d) idx = KeyAtTick(c.m.path, e.tick + d);
	if (idx >= 0 && e.dirty) {
		c.act.Run("mirv_filmmaker camtl setvalpreview %d %d %.4f", idx, e.ch, e.v);
		e.dirty = false;
	}
	if (e.ending && (!e.dirty || ImGui::GetTime() > e.until)) {
		c.act.Run("mirv_filmmaker camtl editend");
		e.open = false;
	}
}

// The path's value on a channel at the playhead: its key's there, else what the camera shows.
double CameraValue(const PanelCtx& c, int ch) {
	const int ph = (int)std::lround(PlayheadTick(c));
	for (const TimelineModel::GraphKey& k : c.m.timeline.channels[ch].keys)
		if ((int)std::lround(k.tick) == ph) return k.value;
	return c.m.timeline.live[ch];
}

// ---- ◂ ◆ ▸

struct Nav {
	int prev = INT_MIN, next = INT_MAX;
	bool here = false;
	void Add(int tick, int ph) {
		if (tick < ph) prev = std::max(prev, tick);
		else if (tick > ph) next = std::min(next, tick);
		else here = true;
	}
};

// Draws the three at the row's right end and seeks for the arrows. True when the middle one was pressed.
bool DrawNav(PanelCtx& c, const Rect& row, const Nav& nav, bool key, float* left) {
	const float nw = row.W() >= S(312.0f) ? S(18.0f) : S(16.0f);
	const float right = row.max.x - S(6.0f);
	const Rect rn(right - nw, row.min.y, right, row.max.y), rk(rn.min.x - nw, row.min.y, rn.min.x, row.max.y), rp(rk.min.x - nw, row.min.y, rk.min.x, row.max.y);
	if (RowIcon("prev", rp, Icon::ChevronLeft, Ink::Muted, T("Previous key"), nav.prev != INT_MIN)) SeekTo(c, nav.prev);
	if (RowIcon("next", rn, Icon::ChevronRight, Ink::Muted, T("Next key"), nav.next != INT_MAX)) SeekTo(c, nav.next);
	*left = rp.min.x - S(4.0f);
	return key && RowIcon("key", rk, Icon::Diamond, nav.here ? Acc().base : Ink::Muted,
		nav.here ? T("Remove the key at the playhead") : T("Add a key at the playhead"), true, nav.here);
}

} // namespace

MenuItem Row(const char* label, int id, const char* hint, bool enabled) {
	MenuItem it;
	it.label = label;
	it.id = id;
	it.hint = hint;
	it.enabled = enabled;
	return it;
}
MenuItem Line() { MenuItem it; it.kind = MenuItem::Sep; return it; }
MenuItem Title(const char* label) { MenuItem it; it.kind = MenuItem::Caption; it.label = label; return it; }

float MenuWidth(const std::vector<MenuItem>& items, float least) {
	float w = least;
	for (const MenuItem& it : items) {
		if (it.kind != MenuItem::Item) continue;
		w = std::max(w, TextSize(FontRole::Body, it.label).x + (it.hint ? TextSize(FontRole::Small, it.hint).x + S(16.0f) : 0.0f) + S(48.0f));
	}
	return std::ceil(w);
}

bool& SlimMode() { return g_slim; }

bool AddKeyHeld() { return ImGui::GetIO().KeyShift || ImGui::GetIO().KeyCtrl; }

void BuildSceneRows(PanelCtx& c, std::vector<SceneRow>& out) {
	const SK& m = c.m.sceneKeys;
	out.clear();
	const bool keyedOnly = c.Flag("tl.onlyKeyed", false);
	auto shown = [&](const SceneRow& r) {
		if (keyedOnly && RowKeyCount(m, r) == 0) return false;
		const auto it = c.ui.flags.find("tl.hide." + RowId(m, r));
		return it == c.ui.flags.end() || !it->second;
	};
	for (size_t g = 0; g < m.groups.size(); ++g) {
		SceneRow r;
		r.kind = SceneRow::Group;
		r.group = (int)g;
		RowProps(m, &r, g_props);
		if (g_props.empty() || !shown(r)) continue;
		out.push_back(r);
		if (!*FoldOf(c, r)) continue;
		RowProps(m, &r, g_props);
		const std::vector<int> props = g_props;
		for (int i : props) {
			SceneRow p;
			p.first = i;
			p.group = (int)g;
			if (shown(p)) out.push_back(p);
		}
	}
	for (size_t o = 0; o < m.objects.size(); ++o) {
		const SK::Object& ob = m.objects[o];
		SceneRow r;
		r.kind = SceneRow::Object;
		r.first = ob.first;
		r.count = ob.count;
		r.object = (int)o;
		if (!shown(r)) continue;
		out.push_back(r);
		if (!*FoldOf(c, r)) continue;
		for (int i = 0; i < ob.count;) {
			int n = 1;
			while (i + n < ob.count && m.props[(size_t)(ob.first + i + n)].part == m.props[(size_t)(ob.first + i)].part) ++n;
			r.kind = SceneRow::Part;
			r.first = ob.first + i;
			r.count = n;
			if (shown(r)) out.push_back(r);
			i += n;
		}
	}
}

std::string RowId(const SK& m, const SceneRow& sr) {
	if (sr.kind == SceneRow::Group) return "g." + m.groups[(size_t)sr.group].id;
	if (sr.kind == SceneRow::Object) return "o." + std::to_string(m.objects[(size_t)sr.object].id);
	return "p." + m.props[(size_t)sr.first].id;
}

void RowProps(const SK& m, const SceneRow* row, std::vector<int>& out) {
	out.clear();
	if (row && row->kind == SceneRow::Group) {
		for (int i : m.groups[(size_t)row->group].props)
			if (m.props[(size_t)i].on) out.push_back(i);
		return;
	}
	const int a = row ? row->first : 0, b = row ? row->first + row->count : (int)m.props.size();
	for (int i = a; i < b && i < (int)m.props.size(); ++i)
		if (row || m.props[(size_t)i].on) out.push_back(i);
}

const SK::Property* SceneProperty(const SK& m, int channel) {
	for (const SK::Property& p : m.props)
		if (p.channel == channel) return &p;
	return nullptr;
}

void RowKeys(const SK& m, const SceneRow* row, int tick, bool all, std::vector<SceneKeyRef>& out) {
	out.clear();
	RowProps(m, row, g_props);
	for (int i : g_props) {
		const SK::Property& p = m.props[(size_t)i];
		for (const SK::Key& k : p.keys)
			if (all || k.tick == tick) out.push_back({ p.channel, k.id, k.tick });
	}
}

// ============================================================================================ the column

void SceneRowColumn(PanelCtx& c, const Rect& row, const SceneRow& sr) {
	const SK& m = c.m.sceneKeys;
	ImDrawList* dl = DL();
	const int ph = (int)std::lround(PlayheadTick(c));
	const bool object = sr.Folds(); // a card of settings or an object: a layer with rows of its own
	const bool muted = RowMuted(m, sr);

	Nav nav;
	RowProps(m, &sr, g_props);
	for (int i : g_props)
		for (const SK::Key& k : m.props[(size_t)i].keys) nav.Add(k.tick, ph);
	const bool here = nav.here;
	float x = 0.0f;
	if (DrawNav(c, row, nav, true, &x)) {
		if (here) {
			RowKeys(m, &sr, ph, false, g_refs);
			SelectSceneKeys(c, g_refs, SelMode::Replace);
			c.act.Run("mirv_filmmaker scenekeys graph delsel");
		} else {
			Pause(c);
			AddRowKeys(c, sr, ph);
		}
	}

	// The value at the playhead.
	const float y0 = row.min.y + S(3.0f), y1 = row.max.y - S(3.0f);
	const ImU32 ink = muted ? Ink::Faint : Ink::Strong;
	const SK::Property& p = m.props[(size_t)sr.first];
	if (!object && sr.kind == SceneRow::Part && sr.count >= 3 && p.part >= 100) {
		// An object's colour: Red, Green and Blue as one.
		float rgba[4];
		ReadColour(m, sr.first, sr.count, rgba);
		const Rect cell(x - S(56.0f), y0 + S(2.0f), x, y1 - S(2.0f));
		bool hov, held;
		ImGuiID iid;
		if (Hit("colour", cell, &hov, &held, &iid) && PressedButton() == 0) {
			g_colour = { p.id, sr.first, sr.count };
			g_colourAt = ImVec2(cell.min.x, cell.max.y + S(4.0f));
			ImGui::OpenPopupEx(ColourId());
		}
		if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		dl->AddRectFilled(cell.min, cell.max, ImGui::ColorConvertFloat4ToU32(ImVec4(rgba[0], rgba[1], rgba[2], 1.0f)), S(3.0f));
		dl->AddRect(cell.min, cell.max, hov ? Ink::Strong : Surf().controlLine, S(3.0f), 0, 1.0f);
		x = cell.min.x;
	} else if (!object && sr.count > 1) {
		const bool narrow = row.W() < S(312.0f);
		const float cw = narrow ? S(42.0f) : S(p.part == 1 ? 48.0f : 46.0f);
		const float gap = S(2.0f);
		for (int i = sr.count; i-- > 0;) {
			const SK::Property& q = m.props[(size_t)(sr.first + i)];
			const int chIdx = (p.part == 0 && i < 3) ? i : (p.part == 1 && i < 3) ? (3 + i) : -1;
			const ImU32 accent = chIdx >= 0 ? kChannelColor[chIdx] : 0;
			const char* chName = chIdx >= 0 ? T(kChannelName[chIdx]) : nullptr;
			SendNumber(c, q, NumberCell(q.id.c_str(), Rect(x - cw, y0, x, y1), q.value[0], SpecOf(q), ink, true, accent, chName));
			x -= cw + (i > 0 ? gap : 0.0f);
		}
	} else if (!object) {
		switch (p.kind) {
		case SK::Kind::Colour: {
			float rgba[4];
			ReadColour(m, sr.first, 1, rgba);
			const Rect cell(x - S(56.0f), y0 + S(2.0f), x, y1 - S(2.0f));
			bool hov, held;
			ImGuiID iid;
			if (Hit("colour", cell, &hov, &held, &iid) && PressedButton() == 0) {
				g_colour = { p.id, sr.first, 1 };
				g_colourAt = ImVec2(cell.min.x, cell.max.y + S(4.0f));
				ImGui::OpenPopupEx(ColourId());
			}
			if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			dl->AddRectFilled(cell.min, cell.max, ImGui::ColorConvertFloat4ToU32(ImVec4(rgba[0], rgba[1], rgba[2], 1.0f)), S(3.0f));
			dl->AddRect(cell.min, cell.max, hov ? Ink::Strong : Surf().controlLine, S(3.0f), 0, 1.0f);
			x = cell.min.x;
			break;
		}
		case SK::Kind::Toggle:
		case SK::Kind::Choice: {
			const bool list = p.kind == SK::Kind::Choice;
			const char* label = list ? OptionLabel(p) : (p.value[0] >= 0.5 ? T("On") : T("Off"));
			char buf[128];
			const float arrow = list ? S(16.0f) : 0.0f;
			const float w = std::min(S(112.0f), std::max(S(44.0f), std::ceil(TextSize(FontRole::SmallStrong, label).x) + S(14.0f) + arrow));
			const Rect cell(x - w, y0, x, y1);
			bool hov, held;
			ImGuiID iid;
			if (Hit("pick", cell, &hov, &held, &iid) && PressedButton() == 0) {
				if (list) {
					g_choiceId = p.id;
					OpenMenuAt(ChoiceId(), ImVec2(cell.min.x, cell.max.y + S(2.0f)));
				} else {
					Pause(c);
					ClearKeySelection();
					c.act.Run("mirv_filmmaker scenekeys set %s %d", p.id.c_str(), p.value[0] >= 0.5 ? 0 : 1);
				}
			}
			if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			dl->AddRectFilled(cell.min, cell.max, hov ? Surf().controlHover : Surf().field, S(3.0f));
			dl->AddRect(cell.min, cell.max, hov ? Surf().fieldLine : Surf().lineFaint, S(3.0f), 0, 1.0f);
			TextIn(dl, FontRole::SmallStrong, Rect(cell.min.x + S(7.0f), cell.min.y, cell.max.x - S(7.0f) - arrow, cell.max.y), ink,
				Ellipsize(FontRole::SmallStrong, label, w - S(14.0f) - arrow, buf, sizeof(buf)), list ? 0.0f : 0.5f);
			if (list) DrawIcon(dl, Icon::ChevronDown, ImVec2(cell.max.x - S(11.0f), cell.Center().y), S(10.0f), Ink::Muted, 2.2f);
			x = cell.min.x;
			break;
		}
		default: {
			const float w = S(68.0f);
			SendNumber(c, p, NumberCell(p.id.c_str(), Rect(x - w, y0, x, y1), p.value[0], SpecOf(p), ink));
			x -= w;
			break;
		}
		}
	} else {
		const char* n = TN(RowKeyCount(m, sr), "{0} key", "{0} keys");
		const float w = TextSize(FontRole::Small, n).x;
		TextIn(dl, FontRole::Small, Rect(x - w, row.min.y, x, row.max.y), Ink::Muted, n, 0.0f);
		x -= w;
	}

	// The gutter: an object's fold, or the eye that turns the keys off.
	const float in = S(14.0f); // the rows of the Scene keys layer sit one step in, their own rows two
	const Rect gut(row.min.x + in + S(object ? 0.0f : 14.0f), row.min.y, row.min.x + in + S(object ? 20.0f : 34.0f), row.max.y);
	bool* open = FoldOf(c, sr);
	if (object) {
		if (RowIcon("fold", gut, *open ? Icon::ChevronDown : Icon::ChevronRight, Ink::Soft, nullptr)) { *open = !*open; c.ui.Touch(); }
	} else if (RowIcon("eye", gut, muted ? Icon::EyeOff : Icon::Eye, muted ? Ink::Faint : Ink::Muted,
				   muted ? T("Turn these keys on") : T("Turn these keys off. They are kept"))) {
		OverRow(c, sr, "mute", muted ? " off" : " on");
	}

	// The name: a click picks the row's keys, a double click folds a layer, a right click opens its menu.
	const Rect name(gut.max.x + S(2.0f), row.min.y, x - S(6.0f), row.max.y);
	bool hov = false, held = false;
	ImGuiID iid;
	const bool pressed = name.W() > 0.0f && Hit("name", name, &hov, &held, &iid);
	const char* text = RowName(m, sr);
	char buf[256];
	const char* shown = Ellipsize(FontRole::Body, text, name.W(), buf, sizeof(buf));
	TextIn(dl, FontRole::Body, name, muted ? Ink::Faint : object ? Ink::Strong : Ink::Soft, shown, 0.0f);
	if (hov && TextSize(FontRole::Body, text).x > name.W()) Tooltip(text);
	if (pressed && PressedButton() == 1) OpenSceneMenu(m, &sr, ph, here, ImGui::GetIO().MousePos);
	else if (pressed && PressedButton() == 0) {
		if (object && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
			*open = !*open;
			c.ui.Touch();
		} else {
			RowKeys(m, &sr, 0, true, g_refs);
			if (!AddKeyHeld()) ClearSelection(c);
			SelectSceneKeys(c, g_refs, AddKeyHeld() ? SelMode::Add : SelMode::Replace);
			if (c.m.timeline.view == TimelineModel::View::Graph && !AddKeyHeld()) ShowOnGraph(c, kRowScene, &sr);
		}
	}
}

void ShakeRowColumn(PanelCtx& c, const Rect& row, bool speed) {
	const TimelineModel& tl = c.m.timeline;
	const int rowIdx = speed ? kRowSpeed : kRowStrength;
	// The shake running at the playhead: its key carries the value.
	const double ph = PlayheadTick(c);
	const TimelineModel::Shake* s = nullptr;
	for (const TimelineModel::Shake& k : tl.shakes)
		if (k.tick <= ph + 0.5 && (!s || k.tick > s->tick)) s = &k;
	const Rect cell(row.max.x - S(12.0f) - S(56.0f), row.min.y + S(3.0f), row.max.x - S(8.0f), row.max.y - S(3.0f));
	if (!s || s->style < 0) {
		bool chov = false, cheld = false;
		ImGuiID ciid;
		if (Hit("shakeempty", cell, &chov, &cheld, &ciid) && PressedButton() == 1)
			OpenRowMenu(rowIdx, (int)std::lround(ph), ImGui::GetIO().MousePos);
		if (chov) Tooltip(T("No shake key"));
		TextIn(DL(), FontRole::Num, Rect(cell.min.x, cell.min.y, cell.max.x - S(4.0f), cell.max.y), Ink::Muted, "\xE2\x80\x93", 1.0f);
	} else {
		CellSpec sp;
		sp.min = speed ? 10.0 : 1.0;
		sp.max = speed ? 100.0 : 10.0;
		sp.perPx = speed ? 0.5 : 0.08;
		sp.decimals = 0;
		const CellResult r = NumberCell(speed ? "speed" : "strength", cell, speed ? s->speed : s->intensity, sp, Ink::Strong,
			true, 0, speed ? T("Speed") : T("Strength"));
		if (r.begin) c.act.Run("mirv_filmmaker camtl editbegin"); // the whole drag is one undo step
		if (r.change || r.typed) SetShake(c, *s, speed, (int)std::lround(r.v));
		if (r.end) c.act.Run("mirv_filmmaker camtl editend");
		if (r.cancel) c.act.Run("mirv_filmmaker camtl editcancel");
	}
	// Row name hit target: left-click selects shake keys / focuses graph, right-click opens RowMenuId.
	const Rect nameR(row.min.x + S(44.0f), row.min.y, cell.min.x - S(6.0f), row.max.y);
	bool nhov = false, nheld = false;
	ImGuiID niid;
	const bool npress = nameR.W() > 0.0f && Hit("shakerow", nameR, &nhov, &nheld, &niid);
	TextIn(DL(), FontRole::Body, nameR, Ink::Soft, speed ? T("Speed") : T("Strength"), 0.0f);
	if (npress) {
		if (PressedButton() == 1) OpenRowMenu(rowIdx, (int)std::lround(ph), ImGui::GetIO().MousePos);
		else if (PressedButton() == 0) {
			SelectRow(c, rowIdx);
			if (c.m.timeline.view == TimelineModel::View::Graph) ShowOnGraph(c, rowIdx, nullptr);
		}
	}
}

float CameraRowColumn(PanelCtx& c, const Rect& row, int which) {
	int chs[7];
	const int n = RowChannels(which, chs);
	const bool narrow = row.W() < S(312.0f);
	const float gap = S(2.0f);
	float x = row.max.x - S(8.0f);
	for (int i = n; i-- > 0;) {
		const int ch = chs[i];
		CellSpec sp;
		if (ch < 3) { sp.min = -32768.0; sp.max = 32768.0; sp.perPx = 1.0; sp.decimals = 0; }
		else if (ch < 6) { sp.min = ch == 3 ? -89.0 : -180.0; sp.max = -sp.min; sp.perPx = 0.25; sp.decimals = 1; sp.unit = "\xC2\xB0"; }
		else { sp.min = 1.0; sp.max = 170.0; sp.perPx = 0.1; sp.decimals = 1; }
		const float w = narrow
			? S(n == 1 ? 64.0f : ch < 3 ? 44.0f : 48.0f)
			: S(n == 1 ? 68.0f : ch < 3 ? 48.0f : 52.0f);
		// An edit still on its way shows the value it is going to.
		const bool pending = g_camEdit.open && g_camEdit.ch == ch && (g_camEdit.dirty || g_camEdit.ending);
		const CellResult r = NumberCell(kChannelName[ch], Rect(x - w, row.min.y + S(3.0f), x, row.max.y - S(3.0f)),
			pending ? g_camEdit.v : CameraValue(c, ch), sp, Ink::Strong, true, kChannelColor[ch], T(kChannelName[ch]));
		if (r.begin || r.typed) BeginCameraEdit(c, ch);
		if (g_camEdit.open && g_camEdit.ch == ch) {
			if (r.change || r.typed) { g_camEdit.v = r.v; g_camEdit.dirty = true; }
			if (r.end || r.typed) { g_camEdit.ending = true; g_camEdit.until = ImGui::GetTime() + 2.0; }
			if (r.cancel) { c.act.Run("mirv_filmmaker camtl editcancel"); g_camEdit.open = false; }
		}
		x -= w + (i > 0 ? gap : 0.0f);
	}
	return x;
}

float CameraNav(PanelCtx& c, const Rect& row) {
	const CameraPathModel& p = c.m.path;
	const int ph = (int)std::lround(PlayheadTick(c));
	Nav nav;
	for (const CameraPathModel::Key& k : p.keys) nav.Add(k.tick, ph);
	float x;
	if (DrawNav(c, row, nav, true, &x)) {
		if (nav.here) c.act.Run("mirv_filmmaker camtl delkey %d", KeyAtTick(p, ph));
		else PlaceCameraKey(c, ph, Then::Nothing, ImVec2());
	}
	return x;
}

float ShakeNav(PanelCtx& c, const Rect& row) {
	const TimelineModel& tl = c.m.timeline;
	const int ph = (int)std::lround(PlayheadTick(c));
	Nav nav;
	const TimelineModel::Shake* run = nullptr;
	for (const TimelineModel::Shake& s : tl.shakes) {
		nav.Add(s.tick, ph);
		if (s.tick <= ph && (!run || s.tick > run->tick)) run = &s;
	}
	float x;
	if (DrawNav(c, row, nav, true, &x)) {
		if (nav.here) c.act.Run("mirv_filmmaker pathshake clear @%d", ph);
		else if (KeyAtTick(c.m.path, ph) >= 0) AddShakeKey(c, ph);
		else PlaceCameraKey(c, ph, Then::AddShake, ImVec2());
	}
	// The running shake's name opens the list: for the camera key under the playhead, else the key it began on.
	const char* on = run && run->style >= 0 ? tl.ShakeLabel(run->style) : nullptr;
	const char* label = on ? on : T("Off");
	char buf[96];
	const float w = std::min(S(118.0f), std::ceil(TextSize(FontRole::SmallStrong, label).x) + S(28.0f));
	const Rect cell(x - w, row.min.y + S(3.0f), x, row.max.y - S(3.0f));
	bool hov, held;
	ImGuiID iid;
	if (Hit("style", cell, &hov, &held, &iid) && PressedButton() == 0) {
		const ImVec2 at(cell.min.x, cell.max.y + S(2.0f));
		if (KeyAtTick(c.m.path, ph) >= 0) OpenShakeMenu(ph, at);
		else if (on) OpenShakeMenu(run->tick, at);
		else PlaceCameraKey(c, ph, Then::ShakeMenu, at);
	}
	if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	DL()->AddRectFilled(cell.min, cell.max, hov ? Surf().controlHover : Surf().field, S(3.0f));
	DL()->AddRect(cell.min, cell.max, hov ? Surf().fieldLine : Surf().lineFaint, S(3.0f), 0, 1.0f);
	TextIn(DL(), FontRole::SmallStrong, Rect(cell.min.x + S(7.0f), cell.min.y, cell.max.x - S(18.0f), cell.max.y), on ? Ink::Strong : Ink::Muted,
		Ellipsize(FontRole::SmallStrong, label, w - S(26.0f), buf, sizeof(buf)), 0.0f);
	DrawIcon(DL(), Icon::ChevronDown, ImVec2(cell.max.x - S(11.0f), cell.Center().y), S(10.0f), Ink::Muted, 2.2f);
	return cell.min.x;
}

// ============================================================================================ selection

int SceneSelCount(const PanelCtx& c) { return g_slim ? 0 : c.m.sceneKeys.selCount; }

void SelectSceneKeys(PanelCtx& c, const std::vector<SceneKeyRef>& keys, SelMode how) {
	if (how == SelMode::Replace && keys.empty()) { ClearSceneSelection(c); return; }
	// A console line holds 64 words and 512 characters: a long list goes out in parts.
	bool first = true;
	for (size_t i = 0; i < keys.size();) {
		char line[480];
		int len = std::snprintf(line, sizeof line, "mirv_filmmaker scenekeys graph %s",
			how == SelMode::Remove ? "selrem" : (how == SelMode::Replace && first ? "selset" : "seladd"));
		for (int n = 0; n < 20 && i < keys.size(); ++n, ++i)
			len += std::snprintf(line + len, sizeof line - (size_t)len, " %d %d", keys[i].ch, keys[i].id);
		c.act.Run("%s", line);
		first = false;
	}
}

void ClearSceneSelection(PanelCtx& c) {
	if (c.m.sceneKeys.selCount > 0) c.act.Run("mirv_filmmaker scenekeys graph selclear");
}

int ClampSceneShift(const SK& m, int firstTick, int dt) {
	int lo = INT_MIN / 2, hi = INT_MAX / 2;
	for (const SK::Property& p : m.props) {
		const int n = (int)p.keys.size();
		for (int i = 0; i < n; ++i) {
			if (!p.keys[(size_t)i].sel) continue;
			const int t = p.keys[(size_t)i].tick;
			lo = std::max(lo, std::max(0, firstTick) - t);
			if (i > 0 && !p.keys[(size_t)i - 1].sel) lo = std::max(lo, p.keys[(size_t)i - 1].tick + 1 - t);
			if (i + 1 < n && !p.keys[(size_t)i + 1].sel) hi = std::min(hi, p.keys[(size_t)i + 1].tick - 1 - t);
		}
	}
	if (lo > 0 || hi < 0 || lo > hi) return 0;
	return std::clamp(dt, lo, hi);
}

void MoveSceneSelection(PanelCtx& c, int dt) {
	if (dt == 0) return;
	c.act.Run("mirv_filmmaker scenekeys editbegin");
	c.act.Run("mirv_filmmaker scenekeys graph movesel %d 0", dt);
	c.act.Run("mirv_filmmaker scenekeys editend");
}

void AddSceneKeys(PanelCtx& c, const SceneRow& row, int tick) { AddRowKeys(c, row, tick); }

// ============================================================================================ shake keys

bool ShakeSelected(int tick) { return std::find(g_shakeSel.begin(), g_shakeSel.end(), tick) != g_shakeSel.end(); }
int ShakeSelCount() { return g_slim ? 0 : (int)g_shakeSel.size(); }
void SelectShake(int tick, bool add) {
	if (!add) g_shakeSel.clear();
	auto it = std::find(g_shakeSel.begin(), g_shakeSel.end(), tick);
	if (it != g_shakeSel.end()) g_shakeSel.erase(it);
	else g_shakeSel.push_back(tick);
}
void ClearShakeSelection() { g_shakeSel.clear(); }
void DeleteShakeSelection(PanelCtx& c) {
	for (int t : g_shakeSel) c.act.Run("mirv_filmmaker pathshake clear @%d", t);
	g_shakeSel.clear();
}
void SetShake(PanelCtx& c, const TimelineModel::Shake& s, bool speed, int value) {
	c.act.Run("mirv_filmmaker pathshake set @%d %d %d %d", s.tick, s.style, speed ? s.intensity : std::clamp(value, 1, 10),
		speed ? std::clamp(value, 10, 100) : s.speed);
}
void DragShake(PanelCtx& c, const TimelineModel::Shake& s, int value) {
	Gesture& g = G();
	if (value == g.r1) return;
	if (g.lastTick < 0.0) { c.act.Run("mirv_filmmaker camtl editbegin"); g.lastTick = 0.0; } // one undo step for the drag
	SetShake(c, s, g.key == 1, value);
	g.r1 = value;
}

// ============================================================================================ menus

void OpenSceneMenu(const SK& m, const SceneRow* row, int tick, bool onKey, ImVec2 at) {
	g_menuHasRow = row != nullptr;
	if (row) {
		g_menuRow = *row;
		g_menuProp = RowId(m, *row);
	}
	g_menuTick = tick;
	g_menuOnKey = onKey;
	OpenMenuAt(SceneMenuId(), at);
}

void OpenTrackMenu(ImVec2 at) { OpenMenuAt(TrackMenuId(), at); }

void SceneMenus(PanelCtx& c, View* v) {
	const SK& m = c.m.sceneKeys;
	const std::string ease = c.m.hud.movie.keyEase;
	static std::vector<MenuItem> items;
	enum : int { kGo = 1, kAdd, kCopy, kPaste, kDel, kInOut, kIn, kOut, kSmooth, kLinear, kHold, kAlign, kAll, kMute, kClear, kLook, kRemove,
		kHide, kGraph, kSettings, kCamera, kPoint, kSpot, kArea, kRide };
	auto addObject = [&](int id) {
		if (id == kSettings) {
			c.ui.workspace = Workspace::Camera;
			c.ui.section[(int)Workspace::Camera] = "camera.scenekeys";
			c.ui.Touch();
		}
		if (id == kCamera) c.act.Run("mirv_filmmaker environment add camera");
		if (id == kPoint) c.act.Run("mirv_filmmaker environment add point");
		if (id == kSpot) c.act.Run("mirv_filmmaker environment add spot");
		if (id == kArea) c.act.Run("mirv_filmmaker environment add area");
		if (id == kRide) c.act.Run("mirv_filmmaker environment add spot camera");
	};

	if (ImGui::IsPopupOpen(SceneMenuId(), ImGuiPopupFlags_None)) {
		// The rows may have been rebuilt since it opened (an object placed or removed).
		const bool valid = !g_menuHasRow || (g_menuRow.first + g_menuRow.count <= (int)m.props.size() && g_menuRow.object < (int)m.objects.size()
			&& g_menuRow.group < (int)m.groups.size() && RowId(m, g_menuRow) == g_menuProp);
		if (!valid) ImGui::ClosePopupToLevel(0, true);
		else {
			const SceneRow* row = g_menuHasRow ? &g_menuRow : nullptr;
			const SK::Object* ob = row && row->kind == SceneRow::Object ? &m.objects[(size_t)row->object] : nullptr;
			const bool sel = m.selCount > 0;
			// The key pressed on: the others move onto its tick, and its hold state checks Hold below.
			const SK::Property* lead = nullptr;
			const SK::Key* leadKey = nullptr;
			bool leadHold = false;
			if (row && g_menuOnKey) {
				RowProps(m, row, g_props);
				for (int i : g_props)
					if (const SK::Key* k = m.props[(size_t)i].KeyAt(g_menuTick)) {
						leadHold = leadHold || k->hold;
						if (m.selCount > 1 && g_props.size() == 1) { lead = &m.props[(size_t)i]; leadKey = k; }
					}
			}
			const std::string in = "Shift+" + ease, outKey = "Ctrl+Shift+" + ease;
			items.clear();
			MenuItem head;
			head.kind = MenuItem::Head;
			head.label = row ? RowName(m, *row) : T("Scene keys");
			head.hint = Fmt("%s \xC2\xB7 %s", TimeText(c.m.demo, g_menuTick, true), TF("tick {0}", g_menuTick));
			items.push_back(head);
			items.push_back(Line());
			if (g_menuOnKey) items.push_back(Row(T("Go to this key"), kGo, T("Double-click")));
			else if (row) items.push_back(Row(T("Add a key here"), kAdd, ob ? nullptr : T("Double-click")));
			items.push_back(Row(T("Copy"), kCopy, "Ctrl+C", sel));
			items.push_back(Row(T("Paste"), kPaste, "Ctrl+V", CanPaste(c)));
			MenuItem delIt = Row(T("Delete Keyframe"), kDel, "Del", sel);
			delIt.danger = true;
			items.push_back(delIt);
			if (sel) {
				items.push_back(Line());
				items.push_back(Title(T("Keyframe Assistant")));
				items.push_back(Row(T("Easy Ease"), kInOut, ease.c_str()));
				items.push_back(Row(T("Easy Ease In"), kIn, in.c_str()));
				items.push_back(Row(T("Easy Ease Out"), kOut, outKey.c_str()));
				items.push_back(Row(T("Smooth"), kSmooth));
				items.push_back(Row(T("Linear"), kLinear));
				MenuItem holdIt = Row(T("Hold"), kHold);
				holdIt.check = leadHold;
				items.push_back(holdIt);
				if (lead) items.push_back(Row(T("Align the selected keys here"), kAlign));
			}
			if (row) {
				const int n = RowKeyCount(m, *row);
				items.push_back(Line());
				items.push_back(Row(T("Select all keyframes"), kAll, nullptr, n > 0));
				items.push_back(Row(RowMuted(m, *row) ? T("Turn these keys on") : T("Turn these keys off. They are kept"), kMute));
				items.push_back(Row(T("Show on the graph"), kGraph, nullptr, n > 0));
				items.push_back(Row(T("Hide"), kHide));
				MenuItem clear = Row(T("Remove keys"), kClear, nullptr, n > 0 || !ob);
				clear.danger = true;
				items.push_back(clear);
				if (ob) {
					items.push_back(Line());
					if (ob->camera) items.push_back(Row(T("Look through"), kLook));
					MenuItem rm = Row(T("Remove"), kRemove, ob->name.c_str());
					rm.danger = true;
					items.push_back(rm);
				}
			}
			int hit = -1;
			if (BeginMenu(SceneMenuId(), items.data(), (int)items.size(), MenuWidth(items, S(240.0f)), &hit)) EndMenu();
			switch (hit) {
			case kGo: SeekTo(c, g_menuTick); break;
			case kAdd: AddRowKeys(c, *row, g_menuTick); break;
			case kCopy: CopySelection(c); break;
			case kPaste: PasteAt(c, g_menuTick); break;
			case kAlign: c.act.Run("mirv_filmmaker scenekeys graph align %d %d", lead->channel, leadKey->id); break;
			case kHide: HideRow(c, kRowScene, row); break;
			case kGraph: ShowOnGraph(c, kRowScene, row); break;
			case kDel: c.act.Run("mirv_filmmaker scenekeys graph delsel"); break;
			case kInOut: c.act.Run("mirv_filmmaker scenekeys graph ease inout"); break;
			case kIn: c.act.Run("mirv_filmmaker scenekeys graph ease in"); break;
			case kOut: c.act.Run("mirv_filmmaker scenekeys graph ease out"); break;
			case kSmooth: c.act.Run("mirv_filmmaker scenekeys graph smooth"); break;
			case kLinear: c.act.Run("mirv_filmmaker scenekeys graph linear"); break;
			case kHold: c.act.Run("mirv_filmmaker scenekeys graph hold"); break;
			case kAll:
				RowKeys(m, row, 0, true, g_refs);
				ClearKeySelection();
				SelectSceneKeys(c, g_refs, SelMode::Replace);
				break;
			case kMute: OverRow(c, *row, "mute", RowMuted(m, *row) ? " off" : " on"); break;
			case kClear: OverRow(c, *row, "clear", ""); break;
			case kLook: c.act.Run("mirv_filmmaker rig lookthrough %d on", ob->id); break;
			case kRemove: c.act.Run("mirv_filmmaker environment remove %d", ob->id); break;
			default: break;
			}
		}
	}

	if (ImGui::IsPopupOpen(TrackMenuId(), ImGuiPopupFlags_None)) {
		items.clear();
		items.push_back(Row(T("Scene keys"), kSettings));
		items.push_back(Line());
		items.push_back(Row(T("Camera"), kCamera));
		items.push_back(Row(T("Point light"), kPoint));
		items.push_back(Row(T("Spot light"), kSpot));
		items.push_back(Row(T("Area light"), kArea));
		items.push_back(Row(T("Spot light on the camera"), kRide));
		int hit = -1;
		if (BeginMenu(TrackMenuId(), items.data(), (int)items.size(), MenuWidth(items, S(200.0f)), &hit)) EndMenu();
		if (hit > 0) addObject(hit);
	}
	RowMenus(c, v);
	ColourPopup(c);
	ChoicePopup(c);
	CameraEditPump(c);
}

} // namespace Tl
} // namespace Ui
} // namespace Filmmaker
