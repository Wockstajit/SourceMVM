// Fills Ui::NodesModel for Config › Nodes from the effect node graph (EffectNodes.h).
//
// The graph lives behind EffectNodes.cpp's lock and its one published description is the JSON it hands
// the Panorama NODES tab (AppendStateJson: on, canvasOpen, preset, selected, steps, note, noteSeq, the
// nodes and the edges). This reads that same text, so the native section and the tab cannot disagree.
// The text is written every frame (a few hundred bytes under the graph's lock) but parsed only when it
// changed since the last frame.

#include "UiModelFill.h"

#include "../../EffectNodes/EffectNodes.h"
#include "../../Platform/JsonParser.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

int Int(const JsonValue* o, const char* key, int def = 0) {
	const JsonValue* v = o ? o->Find(key) : nullptr;
	return v ? (int)std::lround(v->AsNumber(def)) : def;
}
bool Bool(const JsonValue* o, const char* key, bool def = false) {
	const JsonValue* v = o ? o->Find(key) : nullptr;
	return v ? v->AsBool(def) : def;
}
std::string Str(const JsonValue* o, const char* key) {
	const JsonValue* v = o ? o->Find(key) : nullptr;
	return v ? v->AsString() : std::string();
}

void Read(const JsonValue& g, NodesModel& out) {
	out.on = Bool(&g, "on");
	out.canvasOpen = Bool(&g, "canvasOpen");
	out.preset = Str(&g, "preset");
	out.edited = Bool(&g, "edited");
	out.selected = Int(&g, "selected", -1);
	out.steps = Int(&g, "steps");
	out.note = Str(&g, "note");
	out.noteSeq = (unsigned)std::max(0, Int(&g, "noteSeq"));
	if (const JsonValue* nodes = g.Find("nodes"))
		if (nodes->type == JsonValue::Type::Array)
			for (const JsonValue& n : nodes->arr) {
				NodesModel::Node q;
				q.id = Int(&n, "id");
				q.type = Str(&n, "type");
				q.label = Str(&n, "label");
				q.mask = Bool(&n, "mask");
				q.enabled = Bool(&n, "enabled", true);
				q.x = Int(&n, "x");
				q.y = Int(&n, "y");
				if (const JsonValue* p = n.Find("p"))
					if (p->type == JsonValue::Type::Array)
						for (size_t i = 0; i < p->arr.size() && i < 8; ++i) q.p[i] = (float)p->arr[i].AsNumber(0.0);
				out.nodes.push_back(q);
			}
	if (const JsonValue* edges = g.Find("edges"))
		if (edges->type == JsonValue::Type::Array)
			for (const JsonValue& e : edges->arr) {
				NodesModel::Edge q;
				q.id = Int(&e, "id");
				q.from = Int(&e, "from");
				q.fromPort = Int(&e, "fromPort");
				q.to = Int(&e, "to");
				q.toPort = Int(&e, "toPort");
				out.edges.push_back(q);
			}
}

} // namespace

void FillNodesModel(NodesModel& out) {
	// AppendStateJson writes one member with a leading comma: `,"effectNodes":{...}`.
	static std::ostringstream s_members;
	s_members.str("");
	s_members.clear();
	EffectNodes::AppendStateJson(s_members);

	static std::string s_text;
	static NodesModel s_parsed;
	static const NodesModel* s_lastOut = nullptr;
	std::string text = s_members.str();
	const bool changed = (text != s_text);
	if (changed) {
		s_text.swap(text);
		s_parsed = NodesModel();
		JsonValue root;
		if (s_text.size() >= 2 && s_text[0] == ',' && JsonParse("{" + s_text.substr(1) + "}", root))
			if (const JsonValue* g = root.Find("effectNodes")) Read(*g, s_parsed);
	}
	if (changed || s_lastOut != &out) {
		out = s_parsed;
		s_lastOut = &out;
	}
}

} // namespace Ui
} // namespace Filmmaker
