// Config › Nodes: the graph editor over the game picture. See NodesGraph.h.
//
// Ported from ConfigHudNodesTabJs.h's GRAPH EDITOR WINDOW: the same card geometry (graph units are
// 1080p px at 100% zoom), the same hit order (pins, then cards and their settings rows, then wires),
// the same gestures and the same console lines. The Panorama window could be moved and sized and
// stored its rect (`mirv_filmmaker settings ui nodes.graph`); here the canvas fills the game picture,
// so there is no window rect to keep.

#include "NodesGraph.h"

#include "../UiFonts.h"
#include "../UiShell.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace NodesGraph {

namespace {

using Node = NodesModel::Node;
using Edge = NodesModel::Edge;
using namespace NodesData;

// Card geometry in graph units (the Panorama NODE_W, NODE_HDR, NG_BODY, NG_ROW, NG_PIN).
constexpr float kNodeW = 200.0f;
constexpr float kHdr = 24.0f;
constexpr float kBody = 56.0f;
constexpr float kRow = 18.0f;
constexpr float kPin = 12.0f;
constexpr float kNodeHGuess = 80.0f;   // NODE_H: where a node added at the canvas centre is centred
constexpr float kTitleH = 30.0f;
constexpr int kAddRows = 10;           // rows the add menu shows before it scrolls

// ------------------------------------------------------------------------------------------- state

struct Gesture {
	enum Kind : uint8_t { None, Move, Wire, Pan, Param } kind = None;
	int id = -1;          // the node moved or whose row is dragged; the wire's source
	int row = -1;
	float ox = 0.0f, oy = 0.0f;  // where the press was inside the node (graph)
	int nx = 0, ny = 0;   // the node's place while it is dragged
	ImVec2 start;         // press, screen px
	float px = 0.0f, py = 0.0f;  // pan at the press
	bool moved = false;
};

struct Held {
	int x, y;
	double until;
};

struct Live {
	float v;
	double until;
};

struct State {
	Gesture g;
	int pendingFrom = -1;              // an output pin clicked once: the next input clicked takes it
	std::map<int, Held> dragPos;       // a dropped or arranged node shows here until the state agrees
	std::map<int, Live> live;          // id * 8 + idx: a value set on a card shows until the state agrees
	std::vector<int> ids;              // the node ids last seen, to tell a new graph from an edit
	bool idsInit = false;
	bool tidyPending = false;
	bool framed = false;               // the graph has been framed since the canvas opened
	bool viewMoved = false;            // panned, zoomed or edited by hand since the last framing
	float frameW = 0.0f, frameH = 0.0f; // the canvas size (graph units at 100%) the framing was made for
	float frameBox[4] = {};            // the graph's bounds (graph units) the framing was made for
	bool noteInit = false;
	unsigned noteSeq = 0;
	double noteUntil = 0.0;
	int selLocal = -1;                 // a press selects before the feature answers
	double selUntil = 0.0;
	bool canvasInit = false;
	bool canvasLast = false;           // the feature's canvas flag last frame
	FloatWin vfWin;                    // Viewfinder: the graph's own window, moved by its title bar, sized by its corner
	// menus
	int menuNode = -1;
	int menuEdge = -1;
	float addX = 0.0f, addY = 0.0f;    // where an added node goes (graph)
	int addLink = -1;                  // the node whose wire was dropped there
	char addQuery[32] = {};
	bool addFocus = false;
	bool addOpenNow = false;
	bool nodeMenuNow = false;
	bool wireMenuNow = false;
};

State& St() {
	static State s;
	return s;
}

double Now() { return ImGui::GetTime(); }

// ------------------------------------------------------------------------------------------- geometry

int Rows(const Node& n) { return SchemaCount(n.type); }
float NodeH(const Node& n) {
	const int r = Rows(n);
	return kHdr + kBody + (r ? (float)r * kRow + 4.0f : 0.0f);
}

ImVec2 PosOf(const State& s, const Node& n) {
	if (s.g.kind == Gesture::Move && s.g.id == n.id) return ImVec2((float)s.g.nx, (float)s.g.ny);
	const auto it = s.dragPos.find(n.id);
	if (it != s.dragPos.end()) return ImVec2((float)it->second.x, (float)it->second.y);
	return ImVec2((float)n.x, (float)n.y);
}

// port -1 is the output pin.
ImVec2 PinAt(const State& s, const Node& n, int port) {
	const ImVec2 p = PosOf(s, n);
	if (port < 0) return ImVec2(p.x + kNodeW, p.y + kHdr + 18.0f);
	return ImVec2(p.x, p.y + kHdr + (port == 1 ? 40.0f : 18.0f));
}

struct View {
	ImVec2 o;          // the canvas' top left, screen
	float k = 1.0f;    // screen px per graph unit
	float zoom = 1.0f;
	float px = 0.0f, py = 0.0f;
	ImVec2 ToScreen(ImVec2 g) const { return ImVec2(o.x + (g.x + px) * k, o.y + (g.y + py) * k); }
	ImVec2 ToGraph(ImVec2 sp) const { return ImVec2((sp.x - o.x) / k - px, (sp.y - o.y) / k - py); }
};

// A wire: a bezier with horizontal tangents (ngCurve), sampled for hit tests.
constexpr int kCurvePts = 17;
void Curve(ImVec2 a, ImVec2 b, ImVec2* pts) {
	const float kx = std::max(40.0f, std::fabs(b.x - a.x) * 0.5f);
	for (int i = 0; i < kCurvePts; ++i) {
		const float t = (float)i / (float)(kCurvePts - 1), u = 1.0f - t;
		pts[i].x = u * u * u * a.x + 3 * u * u * t * (a.x + kx) + 3 * u * t * t * (b.x - kx) + t * t * t * b.x;
		pts[i].y = u * u * u * a.y + 3 * u * u * t * a.y + 3 * u * t * t * b.y + t * t * t * b.y;
	}
}

float SegDist(ImVec2 p, ImVec2 a, ImVec2 b) {
	const float dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy;
	const float t = l2 > 0.0f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / l2, 0.0f, 1.0f) : 0.0f;
	const float qx = a.x + t * dx - p.x, qy = a.y + t * dy - p.y;
	return std::sqrt(qx * qx + qy * qy);
}

struct WirePoly {
	const Edge* e;
	ImVec2 pts[kCurvePts];
};

struct Hit {
	enum Kind : uint8_t { None, Out, In, Param, Body, Wire } kind = None;
	const Node* n = nullptr;
	int port = 0;
	int row = -1;
	const Edge* e = nullptr;
};

Hit HitAt(const State& s, const NodesModel& m, ImVec2 g, float zoom, const std::vector<WirePoly>& wires) {
	Hit h;
	const float r = kPin / zoom;
	for (size_t i = m.nodes.size(); i-- > 0;) {
		const Node& n = m.nodes[i];
		if (!n.Output()) {
			const ImVec2 o = PinAt(s, n, -1);
			if (std::fabs(g.x - o.x) <= r && std::fabs(g.y - o.y) <= r) { h.kind = Hit::Out; h.n = &n; return h; }
		}
		int ins[2];
		const int k = Inputs(n, ins);
		for (int j = 0; j < k; ++j) {
			const ImVec2 ip = PinAt(s, n, ins[j]);
			if (std::fabs(g.x - ip.x) <= r && std::fabs(g.y - ip.y) <= r) { h.kind = Hit::In; h.n = &n; h.port = ins[j]; return h; }
		}
	}
	for (size_t i = m.nodes.size(); i-- > 0;) {
		const Node& n = m.nodes[i];
		const ImVec2 p = PosOf(s, n);
		if (g.x >= p.x && g.x <= p.x + kNodeW && g.y >= p.y && g.y <= p.y + NodeH(n)) {
			const int row = (int)std::floor((g.y - (p.y + kHdr + kBody)) / kRow);
			h.n = &n;
			if (row >= 0 && row < Rows(n) && g.x >= p.x + 6.0f && g.x <= p.x + kNodeW - 6.0f) { h.kind = Hit::Param; h.row = row; }
			else h.kind = Hit::Body;
			return h;
		}
	}
	for (const WirePoly& w : wires)
		for (int i = 0; i + 1 < kCurvePts; ++i)
			if (SegDist(g, w.pts[i], w.pts[i + 1]) < 6.0f / zoom) { h.kind = Hit::Wire; h.e = w.e; return h; }
	return h;
}

// ------------------------------------------------------------------------------------------- values

int LiveKey(int id, int idx) { return id * 8 + idx; }

float ParamValue(const State& s, const Node& n, int idx) {
	const auto it = s.live.find(LiveKey(n.id, idx));
	if (it != s.live.end()) return it->second.v;
	return (idx >= 0 && idx < 8) ? n.p[idx] : 0.0f;
}

void SetParam(PanelCtx& c, State& s, const Node& n, const ParamInfo& inf, float v, bool done) {
	const int key = LiveKey(n.id, inf.idx);
	const auto it = s.live.find(key);
	if (it == s.live.end() || it->second.v != v) c.act.Run("mirv_filmmaker nodes param %d %d %.*f", n.id, inf.idx, inf.dec, (double)v);
	s.live[key] = Live{ v, Now() + (done ? 1.5 : 60.0) };
}

// A row is a slider: the pointer's place along it is the value, as on Blender's node fields.
void ParamDrag(PanelCtx& c, State& s, const Node& n, int row, ImVec2 g) {
	const ParamDef* def = SchemaAt(n.type, row);
	if (!def) return;
	const ParamInfo& inf = Info(*def);
	const ImVec2 p = PosOf(s, n);
	const float frac = std::clamp((g.x - (p.x + 8.0f)) / (kNodeW - 16.0f), 0.0f, 1.0f);
	const float q = std::pow(10.0f, (float)inf.dec);
	float v = std::round((inf.min + frac * (inf.max - inf.min)) * q) / q;
	if (!inf.opts.empty()) {
		float best = (float)inf.opts[0].first;
		for (const auto& o : inf.opts)
			if (std::fabs((float)o.first - v) < std::fabs(best - v)) best = (float)o.first;
		v = best;
	}
	SetParam(c, s, n, inf, v, false);
}

void Select(PanelCtx& c, State& s, int id) {
	s.selLocal = id;
	s.selUntil = Now() + 0.5;
	c.act.Run("mirv_filmmaker nodes select %d", id);
}

// ------------------------------------------------------------------------------------------- layout

bool Overlaps(const NodesModel& m) {
	for (size_t i = 0; i < m.nodes.size(); ++i)
		for (size_t j = i + 1; j < m.nodes.size(); ++j) {
			const Node& a = m.nodes[i];
			const Node& b = m.nodes[j];
			if (a.x < b.x + kNodeW && b.x < a.x + kNodeW && a.y < b.y + NodeH(b) && b.y < a.y + NodeH(a)) return true;
		}
	return false;
}

// Columns by wires to Final Output (Output on the right), each column stacked in its old order (ngTidy).
void Tidy(PanelCtx& c, State& s, const NodesModel& m) {
	if (m.nodes.empty()) return;
	std::map<int, int> depth;
	for (const Node& q : m.nodes)
		if (q.Output()) depth[q.id] = 0;
	const int count = (int)m.nodes.size();
	for (int pass = 0; pass < count; ++pass) {
		bool grew = false;
		for (const Edge& e : m.edges) {
			const auto to = depth.find(e.to);
			if (to == depth.end()) continue;
			const int d = to->second + 1;
			const auto from = depth.find(e.from);
			if (d <= count && (from == depth.end() || from->second < d)) { depth[e.from] = d; grew = true; }
		}
		if (!grew) break;
	}
	int maxD = 0;
	for (const auto& kv : depth) maxD = std::max(maxD, kv.second);
	std::map<int, std::vector<const Node*>> cols;
	for (const Node& q : m.nodes) {
		const auto it = depth.find(q.id);
		cols[it == depth.end() ? maxD + 1 : it->second].push_back(&q);
	}
	const int span = maxD + 1;
	for (auto& col : cols) {
		std::vector<const Node*>& list = col.second;
		std::stable_sort(list.begin(), list.end(), [](const Node* a, const Node* b) { return a->y < b->y; });
		const float x = (float)std::max(0, span - col.first) * (kNodeW + 70.0f) + 40.0f;
		float y = 40.0f;
		for (const Node* q : list) {
			const int nx = (int)std::lround(x), ny = (int)std::lround(y);
			if (q->x != nx || q->y != ny) {
				s.dragPos[q->id] = Held{ nx, ny, Now() + 1.5 };
				c.act.Run("mirv_filmmaker nodes move %d %d %d", q->id, nx, ny);
			}
			y += NodeH(*q) + 28.0f;
		}
	}
	s.framed = false;
}

// The graph's bounds in graph units: x0, y0, x1, y1. False when it has no nodes.
bool GraphBox(const State& s, const NodesModel& m, float box[4]) {
	if (m.nodes.empty()) return false;
	box[0] = box[1] = FLT_MAX;
	box[2] = box[3] = -FLT_MAX;
	for (const Node& n : m.nodes) {
		const ImVec2 p = PosOf(s, n);
		box[0] = std::min(box[0], p.x);
		box[1] = std::min(box[1], p.y);
		box[2] = std::max(box[2], p.x + kNodeW);
		box[3] = std::max(box[3], p.y + NodeH(n));
	}
	return true;
}

// Zoom out until the whole graph fits with a margin (never in past 100%), then centre it (ngFrameAll).
void FrameAll(State& s, const NodesModel& m, float cw, float ch, float& zoom, float& panX, float& panY) {
	float box[4];
	if (cw <= 0.0f || ch <= 0.0f || !GraphBox(s, m, box)) return;
	const float x0 = box[0], y0 = box[1], x1 = box[2], y1 = box[3];
	for (int i = 0; i < 4; ++i) s.frameBox[i] = box[i];
	const float margin = 40.0f;
	zoom = std::clamp(std::min((cw - margin) / std::max(x1 - x0, 1.0f), (ch - margin) / std::max(y1 - y0, 1.0f)), 0.3f, 1.0f);
	panX = std::round((cw / zoom - (x1 - x0)) * 0.5f - x0);
	panY = std::round((ch / zoom - (y1 - y0)) * 0.5f - y0);
	s.framed = true;
	s.viewMoved = false;
	s.frameW = cw;
	s.frameH = ch;
}

// ------------------------------------------------------------------------------------------- drawing

// Text at a size relative to a role (the cards scale with the zoom).
float ZSize(FontRole role, float px) { return FontDrawSize(role) * px / FontSize(role); }
ImVec2 ZMeasure(FontRole role, float size, const char* t) { return Font(role)->CalcTextSizeA(size, FLT_MAX, 0.0f, t); }
void ZText(ImDrawList* dl, FontRole role, float size, ImVec2 pos, ImU32 col, const char* t) {
	if (!t || !*t) return;
	GlobalFonts().NoteText(t);
	dl->AddText(Font(role), size, ImVec2(std::floor(pos.x + 0.5f), std::floor(pos.y + 0.5f)), col, t);
}
// UI copy is never cut: a label wider than its room is drawn smaller until it fits.
float FitSize(FontRole role, float size, const char* t, float maxW) {
	const float w = ZMeasure(role, size, t).x;
	return (w > maxW && w > 0.0f) ? std::max(size * 0.55f, size * maxW / w) : size;
}

void Pin(ImDrawList* dl, ImVec2 c, float r, ImU32 fill, ImU32 ring, float a) {
	dl->AddCircleFilled(c, r, Fade(fill, a), 16);
	dl->AddCircle(c, r, Fade(ring, a), 16, std::max(1.0f, r * 0.36f));
}

struct PinKey {
	bool valid = false;
	int nodeId = -1;
	int port = 0;
	bool isOut = false;
	bool MatchIn(int id, int p) const { return valid && !isOut && nodeId == id && port == p; }
	bool MatchOut(int id) const { return valid && isOut && nodeId == id; }
};

void DrawCard(ImDrawList* dl, const State& s, const View& v, const Node& n, bool sel, bool pending, const PinKey& hotPin,
	const NodesModel& m) {
	const ImVec2 p = PosOf(s, n);
	const float k = v.k;
	const float h = NodeH(n);
	const ImVec2 a = v.ToScreen(p);
	const Rect r(a.x, a.y, a.x + kNodeW * k, a.y + h * k);
	const ImU32 acc = AccentOf(n);
	const float al = n.enabled ? 1.0f : 0.5f;
	const float rad = 5.0f * k;
	dl->AddRectFilled(r.min, r.max, Fade(sel ? kCardFillSel : kCardFill, al), rad);
	dl->AddRectFilled(r.min, ImVec2(r.max.x, r.min.y + kHdr * k), Fade(acc, (sel ? 0.25f : 0.15f) * al), rad, ImDrawFlags_RoundCornersTop);
	dl->AddRect(r.min, r.max, Fade(acc, (sel ? 1.0f : 0.4f) * al), rad, 0, std::max(1.0f, (sel ? 2.0f : 1.0f) * k));

	// Head: the node's name (user data: shortened) and its kind.
	const char* tag = TagOf(n);
	const float tagSize = ZSize(FontRole::Tiny, 9.0f * v.zoom);
	const ImVec2 tagSz = ZMeasure(FontRole::Tiny, tagSize, tag);
	const float hy = r.min.y + kHdr * k * 0.5f;
	ZText(dl, FontRole::Tiny, tagSize, ImVec2(r.max.x - 8.0f * k - tagSz.x, hy - tagSz.y * 0.5f), Fade(acc, al), tag);
	const float titleSize = ZSize(FontRole::BodyBold, 12.0f * v.zoom);
	const float titleMax = kNodeW * k - 24.0f * k - tagSz.x;
	char buf[160];
	// Ellipsize works at the role's own size: hand it the room at that size.
	const float scaleBack = FontDrawSize(FontRole::BodyBold) / std::max(titleSize, 0.01f);
	const char* title = Ellipsize(FontRole::BodyBold, T(n.label.c_str()), titleMax * scaleBack, buf, sizeof(buf));
	ZText(dl, FontRole::BodyBold, titleSize, ImVec2(r.min.x + 8.0f * k, hy - ZMeasure(FontRole::BodyBold, titleSize, title).y * 0.5f),
		Fade(Ink::Strong, al), title);

	// Pins and their names.
	const float pinR = 5.5f * k;
	const float portSize = ZSize(FontRole::Small, 11.0f * v.zoom);
	const float half = (kNodeW * 0.5f - 14.0f) * k;
	int ins[2];
	const int nIn = Inputs(n, ins);
	for (int j = 0; j < nIn; ++j) {
		const int port = ins[j];
		const ImVec2 pc = v.ToScreen(PinAt(s, n, port));
		const ImU32 pcol = PortIsMask(n, port) ? kMaskColor : kFxColor;
		const bool hot = hotPin.MatchIn(n.id, port);
		const bool wired = m.EdgeInto(n.id, port) != nullptr;
		Pin(dl, pc, pinR, hot ? Ink::Strong : (wired ? pcol : kPinEmpty), pcol, al);
		const char* lbl = T(PortLabel(n, port));
		const float sz = FitSize(FontRole::Small, portSize, lbl, half);
		ZText(dl, FontRole::Small, sz, ImVec2(r.min.x + 11.0f * k, pc.y - ZMeasure(FontRole::Small, sz, lbl).y * 0.5f), Fade(Ink::Soft, al), lbl);
	}
	if (!n.Output()) {
		const ImVec2 pc = v.ToScreen(PinAt(s, n, -1));
		const bool hot = hotPin.MatchOut(n.id);
		Pin(dl, pc, pinR, (hot || pending) ? Ink::Strong : acc, acc, al);
		const char* lbl = T("Out");
		const float sz = FitSize(FontRole::Small, portSize, lbl, half);
		const ImVec2 ls = ZMeasure(FontRole::Small, sz, lbl);
		ZText(dl, FontRole::Small, sz, ImVec2(r.max.x - 11.0f * k - ls.x, pc.y - ls.y * 0.5f), Fade(Ink::Soft, al), lbl);
	}

	// Settings rows: a trough, the value's fill, the name and the value.
	const int rows = Rows(n);
	const float rowSize = ZSize(FontRole::Small, 10.0f * v.zoom);
	const float valSize = ZSize(FontRole::NumSmall, 10.0f * v.zoom);
	for (int i = 0; i < rows; ++i) {
		const ParamDef* def = SchemaAt(n.type, i);
		if (!def) continue;
		const ParamInfo& inf = Info(*def);
		const float val = ParamValue(s, n, inf.idx);
		const ImVec2 t0 = v.ToScreen(ImVec2(p.x + 8.0f, p.y + kHdr + kBody + (float)i * kRow));
		const Rect tr(t0.x, t0.y, t0.x + (kNodeW - 16.0f) * k, t0.y + (kRow - 3.0f) * k);
		dl->AddRectFilled(tr.min, tr.max, Fade(kPinEmpty, al), 3.0f * k);
		const float frac = inf.isBool ? (val > 0.5f ? 1.0f : 0.0f)
			: (!inf.opts.empty() ? 0.0f : std::clamp((val - inf.min) / std::max(inf.max - inf.min, 1e-6f), 0.0f, 1.0f));
		if (frac > 0.0f)
			dl->AddRectFilled(tr.min, ImVec2(tr.min.x + tr.W() * frac, tr.max.y), Fade(acc, (inf.isBool ? 0.4f : (sel ? 0.33f : 0.23f)) * al), 3.0f * k);
		const std::string vt = ParamText(inf, val);
		const ImVec2 vs = ZMeasure(FontRole::NumSmall, valSize, vt.c_str());
		ZText(dl, FontRole::NumSmall, valSize, ImVec2(tr.max.x - 6.0f * k - vs.x, tr.Center().y - vs.y * 0.5f), Fade(Ink::Strong, al), vt.c_str());
		const float nameMax = tr.W() - 18.0f * k - vs.x;
		const float ns = FitSize(FontRole::Small, rowSize, inf.name.c_str(), nameMax);
		ZText(dl, FontRole::Small, ns, ImVec2(tr.min.x + 6.0f * k, tr.Center().y - ZMeasure(FontRole::Small, ns, inf.name.c_str()).y * 0.5f),
			Fade(Ink::Soft, al), inf.name.c_str());
	}
}

// ------------------------------------------------------------------------------------------- menus

bool MenuBegin(const char* id, ImVec2 size, Rect& out) {
	ImGui::SetNextWindowSize(size);
	ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
	const bool open = ImGui::BeginPopup(id, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(2);
	if (!open) return false;
	const ImVec2 wp = ImGui::GetWindowPos();
	out = Rect(wp.x, wp.y, wp.x + size.x, wp.y + size.y);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	const float rad = S(vf ? 8.0f : Surf().controlRadius);
	Shadow(dl, out, rad, S(14.0f), Fade(Ink::OnFill, 0.5f));
	dl->AddRectFilled(out.min, out.max, Surf().panel, rad);
	dl->AddRect(out.min, out.max, Fade(Acc().base, 0.4f), rad, 0, 1.0f);
	return true;
}

// One menu line: its label, a shortcut on the right. Returns true when clicked.
bool MenuRow(const char* id, const Rect& r, const char* label, const char* shortcut, bool danger) {
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(ImRect(r.min, r.max), iid);
	bool hovered = false, held = false;
	const bool pressed = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hovered, &held);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	if (hovered) dl->AddRectFilled(r.min, r.max, Surf().controlHover, S(4.0f));
	TextIn(dl, FontRole::Body, Rect(r.min.x + S(10.0f), r.min.y, r.max.x, r.max.y), danger ? Ink::Danger : Ink::Body, label, 0.0f);
	if (shortcut && *shortcut) TextIn(dl, FontRole::Small, Rect(r.min.x, r.min.y, r.max.x - S(10.0f), r.max.y), Ink::Faint, shortcut, 1.0f);
	return pressed;
}

float MenuWidth(const char* const* labels, const char* const* keys, int n) {
	float w = S(160.0f);
	for (int i = 0; i < n; ++i) {
		const float kw = (keys && keys[i] && *keys[i]) ? TextSize(FontRole::Small, keys[i]).x + S(24.0f) : 0.0f;
		w = std::max(w, TextSize(FontRole::Body, labels[i]).x + kw + S(36.0f));
	}
	return w;
}

void NodeMenu(PanelCtx& c, State& s, const NodesModel& m) {
	if (!ImGui::IsPopupOpen("##nodes.nodemenu", ImGuiPopupFlags_None)) return;
	const Node* n = m.Find(s.menuNode);
	const float rowH = S(28.0f), pad = S(4.0f);
	if (!n) {
		if (ImGui::BeginPopup("##nodes.nodemenu")) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); }
		return;
	}
	if (n->Output()) {
		const char* labels[] = { T("Disconnect") };
		Rect r;
		if (MenuBegin("##nodes.nodemenu", ImVec2(MenuWidth(labels, nullptr, 1), rowH + pad * 2.0f), r)) {
			if (MenuRow("unlink", Rect(r.min.x + pad, r.min.y + pad, r.max.x - pad, r.min.y + pad + rowH), labels[0], nullptr, false)) {
				c.act.Run("mirv_filmmaker nodes unlink %d", n->id);
				ImGui::CloseCurrentPopup();
			} else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}
		return;
	}
	const char* labels[] = { n->enabled ? T("Off") : T("On"), T("Duplicate"), T("Disconnect"), T("Delete") };
	const char* keys[] = { nullptr, "Ctrl+D", nullptr, "Del" };
	const float sepH = S(9.0f);
	Rect r;
	if (MenuBegin("##nodes.nodemenu", ImVec2(MenuWidth(labels, keys, 4), rowH * 4.0f + sepH + pad * 2.0f), r)) {
		float y = r.min.y + pad;
		const int id = n->id;
		const bool enabled = n->enabled;
		for (int i = 0; i < 4; ++i) {
			if (i == 3) {
				ImGui::GetWindowDrawList()->AddLine(ImVec2(r.min.x + S(8.0f), y + sepH * 0.5f), ImVec2(r.max.x - S(8.0f), y + sepH * 0.5f),
					Surf().line, 1.0f);
				y += sepH;
			}
			ImGui::PushID(i);
			const bool hit = MenuRow("row", Rect(r.min.x + pad, y, r.max.x - pad, y + rowH), labels[i], keys[i], i == 3);
			ImGui::PopID();
			y += rowH;
			if (!hit) continue;
			if (i == 1 || i == 3) St().viewMoved = true; // an edit: keep the view
			if (i == 0) c.act.Run("mirv_filmmaker nodes enable %d %d", id, enabled ? 0 : 1);
			else if (i == 1) c.act.Run("mirv_filmmaker nodes duplicate %d", id);
			else if (i == 2) c.act.Run("mirv_filmmaker nodes unlink %d", id);
			else c.act.Run("mirv_filmmaker nodes remove %d", id);
			ImGui::CloseCurrentPopup();
		}
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}
}

void WireMenu(PanelCtx& c, State& s) {
	if (!ImGui::IsPopupOpen("##nodes.wiremenu", ImGuiPopupFlags_None)) return;
	const char* labels[] = { T("Disconnect") };
	const float rowH = S(28.0f), pad = S(4.0f);
	Rect r;
	if (MenuBegin("##nodes.wiremenu", ImVec2(MenuWidth(labels, nullptr, 1), rowH + pad * 2.0f), r)) {
		if (MenuRow("disconnect", Rect(r.min.x + pad, r.min.y + pad, r.max.x - pad, r.min.y + pad + rowH), labels[0], nullptr, true)) {
			c.act.Run("mirv_filmmaker nodes disconnect %d", s.menuEdge);
			ImGui::CloseCurrentPopup();
		} else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}

void OpenAddMenu(State& s, float gx, float gy, int linkFrom) {
	s.addX = gx;
	s.addY = gy;
	s.addLink = linkFrom;
	s.addQuery[0] = 0;
	s.addFocus = true;
	s.addOpenNow = true;
}

// The add menu: a search line over every node type that fits, at the pointer (Nuke's Tab menu,
// Blender's Shift+A search). With a wire dropped on empty space it lists only the types that take it.
void AddMenu(PanelCtx& c, State& s, const NodesModel& m) {
	if (!ImGui::IsPopupOpen("##nodes.addmenu", ImGuiPopupFlags_None)) return;
	const Node* from = s.addLink > 0 ? m.Find(s.addLink) : nullptr;
	std::vector<const TypeInfo*> shown;
	for (const TypeInfo& ty : Types())
		if (TypeMatches(ty, s.addQuery) && (!from || LinkPort(*from, ty) >= 0)) shown.push_back(&ty);
	const bool cats = !s.addQuery[0];
	const float capH = S(20.0f), rowH = S(26.0f), pad = S(4.0f), boxH = S(28.0f);
	float contentH = 0.0f;
	{
		int last = -1;
		for (const TypeInfo* ty : shown) {
			if (cats && (int)ty->cat != last) { last = (int)ty->cat; contentH += capH; }
			contentH += rowH;
		}
		if (shown.empty()) contentH = rowH;
	}
	float w = S(236.0f);
	for (const TypeInfo* ty : shown) w = std::max(w, TextSize(FontRole::Body, T(ty->name)).x + S(48.0f));
	const float viewH = std::min(contentH, rowH * (float)kAddRows);
	Rect r;
	if (!MenuBegin("##nodes.addmenu", ImVec2(w, pad + boxH + pad + viewH + pad), r)) return;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Rect box(r.min.x + pad, r.min.y + pad, r.max.x - pad, r.min.y + pad + boxH);
	SearchField("q", box, s.addQuery, (int)sizeof(s.addQuery), T("Search"), nullptr, s.addFocus);
	s.addFocus = false;
	const TypeInfo* pick = nullptr;
	if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
		pick = shown.empty() ? nullptr : shown.front();
		// Enter ends ImGui's text edit; with nothing to add, keep typing in the same field.
		if (!pick) s.addFocus = true;
	}
	const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
	const Rect area(r.min.x + pad, box.max.y + pad, r.max.x - pad, box.max.y + pad + viewH);
	const float scroll = BeginScroll("list", area);
	float y = area.min.y - scroll;
	int last = -1;
	for (size_t i = 0; i < shown.size(); ++i) {
		const TypeInfo* ty = shown[i];
		if (cats && (int)ty->cat != last) {
			last = (int)ty->cat;
			if (y + capH >= area.min.y && y <= area.max.y)
				Caption(dl, ImVec2(area.min.x + S(8.0f), y + capH - TextSize(FontRole::Tiny, "A").y - S(3.0f)), Ink::Faint, T(CatName(ty->cat)), 1.0f,
					FontRole::Tiny);
			y += capH;
		}
		const Rect row(area.min.x, y, area.max.x, y + rowH);
		y += rowH;
		if (row.max.y < area.min.y || row.min.y > area.max.y) continue;
		ImGui::PushID((int)i);
		const ImGuiID iid = ImGui::GetID("t");
		ImGui::ItemAdd(ImRect(row.min, row.max), iid);
		bool hovered = false, held = false;
		if (ImGui::ButtonBehavior(ImRect(row.min, row.max), iid, &hovered, &held)) pick = ty;
		ImGui::PopID();
		if (hovered) dl->AddRectFilled(row.min, row.max, Surf().controlHover, S(3.0f));
		else if (i == 0) dl->AddRectFilled(row.min, row.max, Wash(0x10), S(3.0f));
		dl->AddCircleFilled(ImVec2(row.min.x + S(12.0f), row.Center().y), S(4.0f), ty->mask ? kMaskColor : kFxColor);
		TextIn(dl, FontRole::Body, Rect(row.min.x + S(25.0f), row.min.y, row.max.x, row.max.y), Ink::Body, T(ty->name), 0.0f);
	}
	if (shown.empty()) TextIn(dl, FontRole::Small, Rect(area.min.x + S(8.0f), y, area.max.x, y + rowH), Ink::Muted, T("No results"), 0.0f);
	EndScroll("list", area, contentH);
	if (pick) {
		s.viewMoved = true; // the new node goes where the user put it: keep the view
		if (s.addLink > 0)
			c.act.Run("mirv_filmmaker nodes add %s %d %d link %d", pick->token, (int)std::lround(s.addX), (int)std::lround(s.addY), s.addLink);
		else
			c.act.Run("mirv_filmmaker nodes add %s %d %d", pick->token, (int)std::lround(s.addX), (int)std::lround(s.addY));
		ImGui::CloseCurrentPopup();
	} else if (escape) {
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndPopup();
}

// Where the canvas goes. Studio frames the game in its viewer: the canvas fills it. Viewfinder's game
// is the whole screen: the canvas takes the open middle, clear of the dock, the status card, the list
// and inspector cards and the timeline (the cards stay over it and keep the pointer where they overlap).
Rect CanvasWindow(const Rect& game) {
	if (CurrentScope().layout != Layout::Viewfinder) return game;
	Rect r(game.min.x + S(136.0f), game.min.y + S(170.0f), game.max.x - S(724.0f), game.max.y - S(152.0f));
	if (r.W() < S(560.0f) || r.H() < S(320.0f)) r = game.Inset(S(12.0f));
	return r;
}

} // namespace

// ------------------------------------------------------------------------------------------- API

bool IsOpen(PanelCtx& c) { return c.Flag(kOpenFlag, true); }

void SetOpen(PanelCtx& c, bool open) {
	bool& f = c.Flag(kOpenFlag, true);
	if (f != open) {
		f = open;
		c.ui.Touch();
	}
	c.act.Run("mirv_filmmaker nodes canvas %s", open ? "open" : "close");
	St().canvasLast = open;
	if (!open) St().g = Gesture();
}

int SelectedId(const NodesModel& m) {
	const State& s = St();
	if (s.g.kind == Gesture::Move) return s.g.id;
	if (s.selLocal != -1 && Now() < s.selUntil && s.selLocal != m.selected) return s.selLocal;
	return m.selected;
}

void Sync(PanelCtx& c) {
	// Once a frame, whichever part of the section draws first.
	static int s_frame = -1;
	if (ImGui::GetFrameCount() == s_frame) return;
	s_frame = ImGui::GetFrameCount();
	State& s = St();
	const NodesModel& m = c.m.nodes;
	const double now = Now();

	// The feature's canvas flag: told ours the first time, then followed when something else changes it
	// (a graph reset closes the canvas, as it closed the Panorama window).
	if (!s.canvasInit) {
		s.canvasInit = true;
		s.canvasLast = m.canvasOpen;
		if (m.canvasOpen != IsOpen(c)) {
			c.act.Run("mirv_filmmaker nodes canvas %s", IsOpen(c) ? "open" : "close");
			s.canvasLast = IsOpen(c);
		}
	} else if (m.canvasOpen != s.canvasLast) {
		s.canvasLast = m.canvasOpen;
		bool& f = c.Flag(kOpenFlag, true);
		if (f != m.canvasOpen) {
			f = m.canvasOpen;
			c.ui.Touch();
		}
	}

	if (s.selLocal != -1 && (now >= s.selUntil || s.selLocal == m.selected)) s.selLocal = -1;
	for (auto it = s.dragPos.begin(); it != s.dragPos.end();) {
		const Node* n = m.Find(it->first);
		if (!n || (n->x == it->second.x && n->y == it->second.y) || now > it->second.until) it = s.dragPos.erase(it);
		else ++it;
	}
	for (auto it = s.live.begin(); it != s.live.end();) {
		const int id = it->first / 8, idx = it->first % 8;
		const Node* n = m.Find(id);
		const bool dragging = s.g.kind == Gesture::Param && s.g.id == id;
		if (!n || now > it->second.until || (!dragging && std::fabs(n->p[idx] - it->second.v) < 1e-4f)) it = s.live.erase(it);
		else ++it;
	}
	if (s.pendingFrom > 0 && !m.Find(s.pendingFrom)) s.pendingFrom = -1;

	// A whole new graph (a preset, a reset, a load) whose cards overlap is laid out again.
	std::vector<int> ids;
	ids.reserve(m.nodes.size());
	for (const Node& n : m.nodes) ids.push_back(n.id);
	if (!s.idsInit || ids != s.ids) {
		bool fresh = m.nodes.size() > 1;
		if (s.idsInit)
			for (int id : ids)
				if (std::find(s.ids.begin(), s.ids.end(), id) != s.ids.end()) { fresh = false; break; }
		if (fresh && Overlaps(m)) s.tidyPending = true;
		if (s.idsInit && fresh) s.framed = false;
		s.idsInit = true;
		s.ids.swap(ids);
	}
	if (s.tidyPending && s.g.kind == Gesture::None) {
		s.tidyPending = false;
		Tidy(c, s, m);
	}
}

void Keys(PanelCtx& c) {
	const ImGuiIO& io = ImGui::GetIO();
	if (io.WantTextInput || ImGui::IsAnyItemActive() || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return;
	const Node* n = c.m.nodes.Find(SelectedId(c.m.nodes));
	if (!n || n->Output()) return;
	if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
		St().viewMoved = true; // an edit: keep the view
		c.act.Run("mirv_filmmaker nodes remove %d", n->id);
		// The press is spent: a reader later in the frame (the timeline's Del) must not act on it too.
		ImGui::SetKeyOwner(ImGuiKey_Delete, ImGui::GetID("##nodes.keys"), ImGuiInputFlags_LockThisFrame | ImGuiInputFlags_LockUntilRelease);
	} else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {
		St().viewMoved = true; // an edit: keep the view
		c.act.Run("mirv_filmmaker nodes duplicate %d", n->id);
	}
}

void Overlay(PanelCtx& c, const Rect& game) {
	State& s = St();
	const NodesModel& m = c.m.nodes;
	if (!IsOpen(c) || !game.Valid()) {
		s.g = Gesture();
		s.framed = false;
		return;
	}
	// Studio: the viewer. Viewfinder: a window of the user's own place and size, first put in the open
	// middle of the screen; a click brings it in front of the cards, as the map view does.
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	Rect win = CanvasWindow(game);
	if (!win.Valid()) return;
	if (vf) win = FloatWinRect(s.vfWin, win, ImVec2(win.W() / Scale(), win.H() / Scale()), ImVec2(480.0f, 300.0f));

	ImGui::SetNextWindowPos(win.min);
	ImGui::SetNextWindowSize(ImVec2(win.W(), win.H()));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
	if (!vf) flags |= ImGuiWindowFlags_NoBringToFrontOnFocus;
	const bool shown = ImGui::Begin("##nodes_graph", nullptr, flags);
	ImGui::PopStyleVar(2);
	if (!shown) {
		ImGui::End();
		return;
	}
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImGuiIO& io = ImGui::GetIO();
	const double now = Now();

	// ---- frame: see-through, so the shot under the graph stays visible; the cards stay solid.
	const float rad = S(6.0f);
	dl->AddRectFilled(win.min, win.max, Fade(Ink::OnFill, 0.5f), rad);
	const Rect bar(win.min.x, win.min.y, win.max.x, win.min.y + S(kTitleH));
	dl->AddRectFilled(bar.min, bar.max, Surf().panel, rad, ImDrawFlags_RoundCornersTop);
	dl->AddLine(ImVec2(bar.min.x, bar.max.y), ImVec2(bar.max.x, bar.max.y), Surf().line, 1.0f);

	// ---- title bar: caption, the last refused edit, + Add node, Arrange, Frame all, Close.
	const char* caption = T("EFFECT NODE GRAPH");
	Caption(dl, ImVec2(bar.min.x + S(12.0f), bar.Center().y - TextSize(FontRole::Caption, "A").y * 0.5f), Acc().base, caption, 1.6f);
	const float bh = S(22.0f), gap = S(4.0f);
	const float by = bar.Center().y - bh * 0.5f;
	float x = bar.max.x - S(6.0f);
	const Rect closeR(x - bh, by, x, by + bh);
	if (IconButton("close", closeR, Icon::Close, ButtonKind::Ghost, true, T("Close Graph Editor"))) SetOpen(c, false);
	x -= bh + gap;
	const char* frameLabel = T("Frame all");
	const char* arrangeLabel = T("Arrange");
	const std::string addLabel = std::string("+ ") + T("Add node");
	const float fw = ButtonWidth(frameLabel), aw = ButtonWidth(arrangeLabel), nw = ButtonWidth(addLabel.c_str());
	const Rect canvas(win.min.x, bar.max.y, win.max.x, win.max.y);
	float& zoom = c.Value("config.nodes.zoom", 1.0f);
	float& panX = c.Value("config.nodes.panx", 0.0f);
	float& panY = c.Value("config.nodes.pany", 0.0f);
	zoom = std::clamp(zoom, 0.25f, 2.0f);
	const float cwG = canvas.W() / Scale(), chG = canvas.H() / Scale();   // the canvas in graph units at 100%
	bool frameNow = false;
	if (Button("frame", Rect(x - fw, by, x, by + bh), frameLabel, ButtonKind::Plain)) frameNow = true;
	x -= fw + gap;
	if (Button("arrange", Rect(x - aw, by, x, by + bh), arrangeLabel, ButtonKind::Plain)) Tidy(c, s, m);
	x -= aw + gap;
	if (Button("add", Rect(x - nw, by, x, by + bh), addLabel.c_str(), ButtonKind::Plain)) {
		OpenAddMenu(s, std::round(cwG * 0.5f / zoom - panX - kNodeW * 0.5f), std::round(chG * 0.5f / zoom - panY - kNodeHGuess * 0.5f), -1);
	}
	x -= nw + gap;
	// Viewfinder: the title bar left of its buttons moves the window, the corner sizes it (before the
	// canvas, so the corner's press is not a pan).
	if (vf) {
		FloatWinHandles(s.vfWin, win, bar, bar.max.x - x);
		if (s.vfWin.drag) s.g = Gesture();
	}
	// The note a refused edit leaves ("that wire would make a loop"), for 3.5 s.
	if (!s.noteInit) {
		s.noteInit = true;
		s.noteSeq = m.noteSeq;
	} else if (m.noteSeq != s.noteSeq) {
		s.noteSeq = m.noteSeq;
		if (!m.note.empty()) s.noteUntil = now + 3.5;
	}
	if (now < s.noteUntil && !m.note.empty()) {
		const float nx = bar.min.x + S(12.0f) + CaptionWidth(caption, 1.6f) + S(14.0f);
		char nb[256];
		const char* note = Ellipsize(FontRole::Small, T(m.note.c_str()), std::max(0.0f, x - S(10.0f) - nx), nb, sizeof(nb));
		TextIn(dl, FontRole::Small, Rect(nx, bar.min.y, x - S(10.0f), bar.max.y), Ink::Danger, note, 0.0f);
	}

	// ---- view: pan in graph units, zoom about the canvas' top left. A framing the user has not moved
	// is made again when the canvas changes size (a layout switch, a window resize) or the graph's
	// bounds change by themselves (positions the feature publishes after the canvas opened, a preset).
	// Moving, adding or arranging a node counts as moving the view, so an edit never makes it jump.
	if (s.framed && !s.viewMoved && (std::fabs(cwG - s.frameW) > 1.0f || std::fabs(chG - s.frameH) > 1.0f)) s.framed = false;
	if (s.framed && !s.viewMoved && s.g.kind == Gesture::None) {
		float box[4];
		if (GraphBox(s, m, box))
			for (int i = 0; i < 4; ++i)
				if (std::fabs(box[i] - s.frameBox[i]) > 1.0f) { s.framed = false; break; }
	}
	if (!s.framed || frameNow) {
		FrameAll(s, m, cwG, chG, zoom, panX, panY);
		if (s.framed) c.ui.Touch();
	}
	View v;
	v.o = canvas.min;
	v.zoom = zoom;
	v.k = zoom * Scale();
	v.px = panX;
	v.py = panY;

	// The wires, sampled in graph units for drawing and for the hit test.
	std::vector<WirePoly> wires;
	wires.reserve(m.edges.size());
	for (const Edge& e : m.edges) {
		const Node* a = m.Find(e.from);
		const Node* b = m.Find(e.to);
		if (!a || !b) continue;
		WirePoly w;
		w.e = &e;
		Curve(PinAt(s, *a, -1), PinAt(s, *b, e.toPort), w.pts);
		wires.push_back(w);
	}

	// ---- pointer
	ImGui::SetCursorScreenPos(canvas.min);
	ImGui::InvisibleButton("##canvas", ImVec2(canvas.W(), canvas.H()));
	const bool hovered = ImGui::IsItemHovered();
	const bool pressed = ImGui::IsItemActivated();
	const bool active = ImGui::IsItemActive();
	const bool released = ImGui::IsItemDeactivated();
	const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
	const ImVec2 mouse = io.MousePos;
	const ImVec2 g = v.ToGraph(mouse);
	const Hit hit = (hovered && !popup) ? HitAt(s, m, g, zoom, wires) : Hit();
	const float sc = Scale();
	bool viewChanged = false;

	if (pressed && !popup) {
		s.g = Gesture();
		s.g.start = mouse;
		if (hit.kind == Hit::Out) {
			s.g.kind = Gesture::Wire;
			s.g.id = hit.n->id;
		} else if (hit.kind == Hit::In) {
			const Edge* into = m.EdgeInto(hit.n->id, hit.port);
			if (s.pendingFrom > 0) {
				c.act.Run("mirv_filmmaker nodes connect %d %d %d", s.pendingFrom, hit.n->id, hit.port);
				s.pendingFrom = -1;
			} else if (into) {
				// Pick the wire up from its input, as in Blender and Nuke.
				c.act.Run("mirv_filmmaker nodes disconnect %d", into->id);
				s.g.kind = Gesture::Wire;
				s.g.id = into->from;
				s.g.moved = true;
			}
		} else if (hit.kind == Hit::Param) {
			if (hit.n->id != SelectedId(m)) Select(c, s, hit.n->id);
			const ParamDef* def = SchemaAt(hit.n->type, hit.row);
			if (def) {
				const ParamInfo& inf = Info(*def);
				if (inf.isBool) {
					SetParam(c, s, *hit.n, inf, ParamValue(s, *hit.n, inf.idx) > 0.5f ? 0.0f : 1.0f, true);
				} else {
					s.g.kind = Gesture::Param;
					s.g.id = hit.n->id;
					s.g.row = hit.row;
					if (inf.opts.empty()) ParamDrag(c, s, *hit.n, hit.row, g);
				}
			}
		} else if (hit.kind == Hit::Body) {
			if (hit.n->id != SelectedId(m)) Select(c, s, hit.n->id);
			const ImVec2 p0 = PosOf(s, *hit.n);
			s.g.kind = Gesture::Move;
			s.g.id = hit.n->id;
			s.g.ox = g.x - p0.x;
			s.g.oy = g.y - p0.y;
			s.g.nx = (int)p0.x;
			s.g.ny = (int)p0.y;
		} else {
			s.g.kind = Gesture::Pan;
			s.g.px = panX;
			s.g.py = panY;
		}
	} else if (active && s.g.kind != Gesture::None) {
		const float dx = (mouse.x - s.g.start.x) / sc, dy = (mouse.y - s.g.start.y) / sc;
		if (std::fabs(dx) + std::fabs(dy) > 3.0f) s.g.moved = true;
		if (s.g.kind == Gesture::Move && s.g.moved) {
			s.g.nx = (int)std::lround(g.x - s.g.ox);
			s.g.ny = (int)std::lround(g.y - s.g.oy);
		} else if (s.g.kind == Gesture::Param) {
			const Node* dn = m.Find(s.g.id);
			const ParamDef* def = dn ? SchemaAt(dn->type, s.g.row) : nullptr;
			if (def && (s.g.moved || Info(*def).opts.empty())) ParamDrag(c, s, *dn, s.g.row, g);
		} else if (s.g.kind == Gesture::Pan) {
			panX = std::round(s.g.px + dx / zoom);
			panY = std::round(s.g.py + dy / zoom);
			v.px = panX;
			v.py = panY;
		}
	}
	if (released && s.g.kind != Gesture::None) {
		const Gesture ge = s.g;
		s.g = Gesture();
		const bool inCanvas = canvas.Contains(mouse);
		if (ge.kind == Gesture::Move && ge.moved) {
			s.viewMoved = true; // the user works in this view: keep it
			s.dragPos[ge.id] = Held{ ge.nx, ge.ny, now + 1.5 };
			c.act.Run("mirv_filmmaker nodes move %d %d %d", ge.id, ge.nx, ge.ny);
		} else if (ge.kind == Gesture::Param) {
			const Node* un = m.Find(ge.id);
			const ParamDef* def = un ? SchemaAt(un->type, ge.row) : nullptr;
			if (def) {
				const ParamInfo& inf = Info(*def);
				if (!inf.opts.empty() && !ge.moved) SetParam(c, s, *un, inf, (float)NextOption(inf, ParamValue(s, *un, inf.idx)), true);
				const auto lk = s.live.find(LiveKey(un->id, inf.idx));
				if (lk != s.live.end()) lk->second.until = now + 1.5;
			}
		} else if (ge.kind == Gesture::Pan) {
			if (!ge.moved && SelectedId(m) > 0) {
				s.pendingFrom = -1;
				Select(c, s, -1);
			}
			if (ge.moved) viewChanged = true;
		} else if (ge.kind == Gesture::Wire) {
			const Hit tgt = inCanvas ? HitAt(s, m, g, zoom, wires) : Hit();
			if (tgt.kind == Hit::In) {
				c.act.Run("mirv_filmmaker nodes connect %d %d %d", ge.id, tgt.n->id, tgt.port);
			} else if (tgt.kind == Hit::Out && tgt.n->id == ge.id && !ge.moved) {
				s.pendingFrom = s.pendingFrom == ge.id ? -1 : ge.id;
			} else if (ge.moved && inCanvas && tgt.kind != Hit::Body && tgt.kind != Hit::Param) {
				OpenAddMenu(s, g.x, g.y - kHdr - 18.0f, ge.id);
			}
		}
	}
	if (hovered && !popup && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
		if (hit.kind == Hit::Body || hit.kind == Hit::Param || hit.kind == Hit::In || hit.kind == Hit::Out) {
			if (hit.n->id != SelectedId(m)) Select(c, s, hit.n->id);
			s.menuNode = hit.n->id;
			s.nodeMenuNow = true;
		} else if (hit.kind == Hit::Wire) {
			s.menuEdge = hit.e->id;
			s.wireMenuNow = true;
		} else {
			OpenAddMenu(s, g.x - kNodeW * 0.5f, g.y - 12.0f, -1);
		}
	}
	// The wheel, as in Blender and Nuke: zoom about the pointer (25% to 200%); Shift pans sideways,
	// Ctrl up and down.
	if (hovered && !popup && io.MouseWheel != 0.0f && s.g.kind == Gesture::None) {
		const float notches = io.MouseWheel;
		if (io.KeyShift) panX += notches * 60.0f / zoom;
		else if (io.KeyCtrl) panY += notches * 60.0f / zoom;
		else {
			const float cx = (mouse.x - canvas.min.x) / sc, cy = (mouse.y - canvas.min.y) / sc;
			const float gx = cx / zoom - panX, gy = cy / zoom - panY;
			zoom = std::clamp(zoom * std::pow(1.15f, notches), 0.25f, 2.0f);
			panX = cx / zoom - gx;
			panY = cy / zoom - gy;
		}
		v.zoom = zoom;
		v.k = zoom * sc;
		v.px = panX;
		v.py = panY;
		viewChanged = true;
	}
	if (viewChanged) {
		s.viewMoved = true;
		c.ui.Touch();
	}

	PinKey hotPin;
	if (hit.kind == Hit::Out) hotPin = { true, hit.n->id, 0, true };
	else if (hit.kind == Hit::In) hotPin = { true, hit.n->id, hit.port, false };

	// ---- draw: wires under the cards, the live wire over them.
	dl->PushClipRect(canvas.min, canvas.max, true);
	const float wireW = std::max(1.0f, S(2.0f) * zoom);
	for (const WirePoly& w : wires) {
		ImVec2 pts[kCurvePts];
		float minX = FLT_MAX, minY = FLT_MAX, maxX = -FLT_MAX, maxY = -FLT_MAX;
		for (int i = 0; i < kCurvePts; ++i) {
			pts[i] = v.ToScreen(w.pts[i]);
			minX = std::min(minX, pts[i].x);
			minY = std::min(minY, pts[i].y);
			maxX = std::max(maxX, pts[i].x);
			maxY = std::max(maxY, pts[i].y);
		}
		if (maxX + wireW < canvas.min.x || minX - wireW > canvas.max.x || maxY + wireW < canvas.min.y || minY - wireW > canvas.max.y) continue;
		const Node* a = m.Find(w.e->from);
		const ImU32 col = Fade(a && a->mask ? kMaskColor : kFxColor, a && a->enabled ? 0.87f : 0.4f);
		dl->AddPolyline(pts, kCurvePts, col, 0, wireW);
	}
	const int sel = SelectedId(m);
	for (const Node& n : m.nodes) {
		const ImVec2 p = PosOf(s, n);
		const ImVec2 a = v.ToScreen(p);
		if (a.x > canvas.max.x || a.y > canvas.max.y || a.x + kNodeW * v.k < canvas.min.x || a.y + NodeH(n) * v.k < canvas.min.y) continue;
		const bool pending = s.pendingFrom == n.id || (s.g.kind == Gesture::Wire && s.g.id == n.id);
		DrawCard(dl, s, v, n, n.id == sel, pending, hotPin, m);
	}
	if (s.g.kind == Gesture::Wire) {
		if (const Node* from = m.Find(s.g.id)) {
			ImVec2 pts[kCurvePts];
			Curve(PinAt(s, *from, -1), g, pts);
			for (ImVec2& q : pts) q = v.ToScreen(q);
			dl->AddPolyline(pts, kCurvePts, from->mask ? kMaskColor : kFxColor, 0, wireW);
		}
	}
	dl->PopClipRect();
	dl->AddRect(win.min, win.max, Fade(Acc().base, 0.4f), rad, 0, 1.0f);

	// ---- menus
	if (s.nodeMenuNow) { s.nodeMenuNow = false; ImGui::OpenPopup("##nodes.nodemenu"); }
	if (s.wireMenuNow) { s.wireMenuNow = false; ImGui::OpenPopup("##nodes.wiremenu"); }
	if (s.addOpenNow) { s.addOpenNow = false; ImGui::OpenPopup("##nodes.addmenu"); }
	NodeMenu(c, s, m);
	WireMenu(c, s);
	AddMenu(c, s, m);

	ImGui::End();
}

} // namespace NodesGraph
} // namespace Ui
} // namespace Filmmaker
