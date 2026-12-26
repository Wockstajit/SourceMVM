// Config › Nodes stand-ins: the effect node graph, run by the engine's own graph code. EffectNodesMath.h
// is engine-free, so the mockup builds the same starter presets, refuses the same wires with the same
// notes and compiles the same steps as the game. The simulator mirrors EffectNodes::RunCommand for
// every `mirv_filmmaker nodes ...` line the section and its graph canvas queue: on, off, toggle, reset,
// preset, canvas, add (with x y and link), select, duplicate, unlink, remove, enable, move, param,
// connect and disconnect.
//
// The mockup starts with the default starter preset switched on (the game starts with it off), so the
// list and the canvas have a working graph to show.

#include "Standins.h"

#if !defined(_WIN32)
#include <strings.h>
#define _stricmp strcasecmp
#endif
#include "../../AfxHookSource2/Filmmaker/EffectNodes/EffectNodesMath.h"

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

namespace EN = Filmmaker::EffectNodes;

struct Sim {
	EN::NodeGraph graph;
	bool canvasOpen = false;
	std::string note;
	unsigned noteSeq = 0;
};

Sim& G() {
	static Sim s;
	return s;
}

std::vector<std::string> Words(const std::string& line) {
	std::vector<std::string> out;
	std::string cur;
	for (char ch : line) {
		if (ch == ' ') {
			if (!cur.empty()) out.push_back(cur);
			cur.clear();
		} else {
			cur += ch;
		}
	}
	if (!cur.empty()) out.push_back(cur);
	return out;
}

int Int(const std::string& s) { return std::atoi(s.c_str()); }
float Num(const std::string& s) { return (float)std::atof(s.c_str()); }

EN::Node* Find(int id) {
	for (EN::Node& n : G().graph.nodes)
		if (n.id == id) return &n;
	return nullptr;
}

// EffectNodes.cpp ConnectLocked: the same check, the same note when it refuses.
bool Connect(int fromId, int toId, int toPort) {
	Sim& s = G();
	const EN::ConnectCheck chk = EN::CheckConnect(s.graph, fromId, toId, toPort);
	if (chk != EN::ConnectCheck::Ok) {
		s.note = EN::ConnectCheckText(chk);
		++s.noteSeq;
		return false;
	}
	auto& e = s.graph.edges;
	e.erase(std::remove_if(e.begin(), e.end(), [&](const EN::Edge& x) { return x.toNode == toId && x.toPort == toPort; }), e.end());
	e.push_back(EN::Edge{ s.graph.nextEdgeId++, fromId, 0, toId, toPort });
	return true;
}

// The model as Host/ModelNodes.cpp fills it from the feature's state.
void Publish(Model& m) {
	const Sim& s = G();
	NodesModel& out = m.nodes;
	out = NodesModel();
	out.on = s.graph.enabled;
	out.canvasOpen = s.canvasOpen;
	out.preset = s.graph.presetName;
	out.edited = EN::EditedFromPreset(s.graph);
	out.selected = s.graph.selectedNodeId;
	out.steps = (int)EN::CompileGraph(s.graph).steps.size();
	out.note = s.note;
	out.noteSeq = s.noteSeq;
	for (const EN::Node& n : s.graph.nodes) {
		NodesModel::Node q;
		q.id = n.id;
		q.type = EN::NodeTypeToken(n.type);
		q.label = n.label;
		q.mask = EN::IsMaskNode(n.type);
		q.enabled = n.enabled;
		q.x = (int)n.x;
		q.y = (int)n.y;
		for (int i = 0; i < 8; ++i) q.p[i] = n.p[i];
		out.nodes.push_back(q);
	}
	for (const EN::Edge& e : s.graph.edges) {
		NodesModel::Edge q;
		q.id = e.id;
		q.from = e.fromNode;
		q.fromPort = e.fromPort;
		q.to = e.toNode;
		q.toPort = e.toPort;
		out.edges.push_back(q);
	}
}

// Mirrors EffectNodes::RunCommand; w[0..1] are "mirv_filmmaker nodes".
bool Run(const std::vector<std::string>& w) {
	Sim& s = G();
	EN::NodeGraph& g = s.graph;
	const size_t argc = w.size();
	if (argc < 3) return true;
	const std::string& sub = w[2];
	if (sub == "on") { g.enabled = true; return true; }
	if (sub == "off") { g.enabled = false; return true; }
	if (sub == "toggle") { g.enabled = !g.enabled; return true; }
	if (sub == "reset") {
		g = EN::BuildPreset("color_subject_desat_world", false);
		s.canvasOpen = false;
		return true;
	}
	if (sub == "preset" && argc >= 4) { g = EN::BuildPreset(w[3], true); return true; }
	if (sub == "canvas" && argc >= 4) {
		if (w[3] == "open" || w[3] == "on") s.canvasOpen = true;
		else if (w[3] == "close" || w[3] == "off") s.canvasOpen = false;
		else if (w[3] == "toggle") s.canvasOpen = !s.canvasOpen;
		return true;
	}
	if (sub == "add" && argc >= 4) {
		EN::NodeType t = EN::NodeType::ColorGrade;
		if (!EN::NodeTypeFromToken(w[3].c_str(), t) || t == EN::NodeType::Output) return true;
		const float x = argc >= 6 ? Num(w[4]) : (180.0f + (float)((g.nodes.size() * 48) % 360));
		const float y = argc >= 6 ? Num(w[5]) : (90.0f + (float)((g.nodes.size() * 38) % 240));
		int linkFrom = -1;
		if (argc >= 8 && w[6] == "link") linkFrom = Int(w[7]);
		EN::Node n = EN::MakeDefaultNode(g.nextNodeId++, t, x, y);
		const int newId = n.id;
		g.nodes.push_back(n);
		g.selectedNodeId = newId;
		if (linkFrom > 0) {
			if (const EN::Node* src = Find(linkFrom)) {
				const int port = EN::DefaultLinkPort(src->type, t);
				if (port >= 0) Connect(linkFrom, newId, port);
			}
			return true;
		}
		// An effect is spliced in right before Final Output.
		if (EN::IsEffectNode(t)) {
			int outId = -1;
			for (const EN::Node& q : g.nodes)
				if (q.type == EN::NodeType::Output) { outId = q.id; break; }
			if (outId > 0) {
				int prevFrom = -1;
				for (EN::Edge& e : g.edges)
					if (e.toNode == outId && e.toPort == 0) { prevFrom = e.fromNode; e.fromNode = newId; break; }
				if (prevFrom > 0) g.edges.push_back(EN::Edge{ g.nextEdgeId++, prevFrom, 0, newId, 0 });
				else g.edges.push_back(EN::Edge{ g.nextEdgeId++, newId, 0, outId, 0 });
			}
		}
		return true;
	}
	if (sub == "select" && argc >= 4) { g.selectedNodeId = Int(w[3]); return true; }
	if (sub == "duplicate" && argc >= 4) {
		const EN::Node* src = Find(Int(w[3]));
		if (!src || src->type == EN::NodeType::Output) return true;
		EN::Node copy = *src;
		copy.id = g.nextNodeId++;
		copy.x = src->x + 36.0f;
		copy.y = src->y + 36.0f;
		g.nodes.push_back(copy);
		g.selectedNodeId = copy.id;
		return true;
	}
	if (sub == "unlink" && argc >= 4) {
		const int id = Int(w[3]);
		g.edges.erase(std::remove_if(g.edges.begin(), g.edges.end(), [id](const EN::Edge& e) { return e.fromNode == id || e.toNode == id; }),
			g.edges.end());
		return true;
	}
	if (sub == "remove" && argc >= 4) {
		const int id = Int(w[3]);
		const EN::Node* target = Find(id);
		if (!target || target->type == EN::NodeType::Output) return true;
		int up = -1, down = -1;
		for (const EN::Edge& e : g.edges) {
			if (e.toNode == id && e.toPort == 0) up = e.fromNode;
			if (e.fromNode == id && e.toPort == 0) down = e.toNode;
		}
		g.edges.erase(std::remove_if(g.edges.begin(), g.edges.end(), [id](const EN::Edge& e) { return e.fromNode == id || e.toNode == id; }),
			g.edges.end());
		if (up > 0 && down > 0 && up != down) g.edges.push_back(EN::Edge{ g.nextEdgeId++, up, 0, down, 0 });
		g.nodes.erase(std::remove_if(g.nodes.begin(), g.nodes.end(), [id](const EN::Node& n) { return n.id == id; }), g.nodes.end());
		if (g.selectedNodeId == id) g.selectedNodeId = g.nodes.empty() ? -1 : g.nodes.front().id;
		return true;
	}
	if (sub == "enable" && argc >= 5) {
		if (EN::Node* n = Find(Int(w[3]))) n->enabled = Int(w[4]) != 0;
		return true;
	}
	if (sub == "move" && argc >= 6) {
		if (EN::Node* n = Find(Int(w[3]))) {
			n->x = std::clamp(Num(w[4]), -4000.0f, 8000.0f);
			n->y = std::clamp(Num(w[5]), -4000.0f, 8000.0f);
		}
		return true;
	}
	if (sub == "param" && argc >= 6) {
		const int idx = Int(w[4]);
		if (idx >= 0 && idx < 8)
			if (EN::Node* n = Find(Int(w[3]))) n->p[idx] = Num(w[5]);
		return true;
	}
	if (sub == "connect" && argc >= 5) {
		const int toPort = argc >= 6 ? std::clamp(Int(w[5]), 0, 1) : 0;
		Connect(Int(w[3]), Int(w[4]), toPort);
		return true;
	}
	if (sub == "disconnect" && argc >= 4) {
		const int eid = Int(w[3]);
		g.edges.erase(std::remove_if(g.edges.begin(), g.edges.end(), [eid](const EN::Edge& e) { return e.id == eid; }), g.edges.end());
		return true;
	}
	return true;
}

} // namespace

void InitNodes(Model& m) {
	Sim& s = G();
	s = Sim();
	s.graph = EN::BuildPreset("color_subject_desat_world", true);
	Publish(m);
}

bool SimulateNodes(Model& m, const std::string& line) {
	const std::vector<std::string> w = Words(line);
	if (w.size() < 2 || w[0] != "mirv_filmmaker" || w[1] != "nodes") return false;
	Run(w);
	Publish(m);
	return true;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
