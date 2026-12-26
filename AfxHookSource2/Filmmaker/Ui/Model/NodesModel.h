#pragma once

// Config › Nodes: what the node graph editor reads. Filled by Host/ModelNodes.cpp in the game (from the
// same state EffectNodes::AppendStateJson hands the Panorama tab) and by
// UiMockupNative/standins/NodesStandin.cpp in the mockup.
//
// Engine-free.

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct NodesModel {
	struct Node {
		int id = 0;
		std::string type;       // the type token: "depth_range", "grade", "output", ...
		std::string label;
		bool mask = false;      // produces a mask
		bool enabled = true;
		int x = 0, y = 0;       // graph position
		float p[8] = {};        // the eight parameter slots
		bool Output() const { return type == "output"; }
	};
	struct Edge {
		int id = 0;
		int from = 0, fromPort = 0;
		int to = 0, toPort = 0;
	};

	bool on = false;            // the whole graph is applied
	bool canvasOpen = false;    // the Panorama graph window's flag; the native section keeps its own
	std::string preset;         // the starter preset the graph was last loaded from, "" when none
	int selected = -1;
	bool edited = false;        // the graph differs from the preset it was loaded from
	int steps = 0;              // compiled steps
	std::string note;           // the last refused edit ("that wire would make a loop")
	unsigned noteSeq = 0;       // advances with every new note
	std::vector<Node> nodes;
	std::vector<Edge> edges;

	const Node* Find(int id) const {
		for (const Node& n : nodes)
			if (n.id == id) return &n;
		return nullptr;
	}
	const Node* Selected() const { return Find(selected); }
	const Edge* EdgeInto(int id, int port) const {
		const Edge* hit = nullptr;
		for (const Edge& e : edges)
			if (e.to == id && e.toPort == port) hit = &e;
		return hit;
	}
};

} // namespace Ui
} // namespace Filmmaker
