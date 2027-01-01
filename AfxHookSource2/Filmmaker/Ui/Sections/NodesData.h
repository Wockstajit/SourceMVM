#pragma once

// Config › Nodes: the tables the section and its graph window share. Every node type the graph can add
// (with the words its search matches), the starter presets, each type's parameter schema (the rows of
// the inspector and of the cards on the canvas), the input ports a node takes, and the colours that
// tell a mask from an effect from the output. They are the Panorama tab's tables
// (ConfigHudNodesTabJs.h NODE_TYPES, NODE_PRESETS, NODE_SCHEMAS), unchanged.
//
// Engine-free.

#include "../UiSection.h"

#include <string>
#include <utility>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace NodesData {

// The wire and node colours mapped to UiTheme tokens: a mask is teal, an effect amber, the output blue.
constexpr ImU32 kMaskColor = Tone::Environment;
constexpr ImU32 kFxColor = Edge::Recoil;
constexpr ImU32 kOutColor = Edge::View;
inline ImU32 PinEmptyColor() { return Surf().well; }
inline ImU32 CardFillColor() { return Surf().card; }
inline ImU32 CardFillSelColor() { return Surf().cardHover; }

inline ImU32 AccentOf(const NodesModel::Node& n) { return n.Output() ? kOutColor : (n.mask ? kMaskColor : kFxColor); }
// "MASK", "OUT", "FX": the tag a node wears in the list and on its card.
inline const char* TagOf(const NodesModel::Node& n) { return n.mask ? "MASK" : (n.Output() ? "OUT" : "FX"); }

// ---------------------------------------------------------------------------------------------- types

enum class Cat : uint8_t { Masks, Color, Light, Blur, Distort, Stylize, Time, Damage, Device, Count };
const char* CatName(Cat c);  // English; T() at draw

struct TypeInfo {
	const char* token;   // "depth_range"
	const char* name;    // English; T() at draw
	bool mask;
	const char* keys;    // extra search words
	Cat cat;
};
// Every addable type, ordered by category and then by the Panorama order.
const std::vector<TypeInfo>& Types();
// True when query (any case) is in the translated name, the keys or the token. An empty query matches.
bool TypeMatches(const TypeInfo& type, const char* query);

struct Preset {
	const char* key;     // the argument of "nodes preset"
	const char* name;    // English; T() at draw
};
const std::vector<Preset>& Presets();

// ---------------------------------------------------------------------------------------------- ports

// The input a new node takes from a wire dropped on empty space (EffectNodesMath.h DefaultLinkPort):
// a mask lands on the mask input, an image on the image input, -1 when it takes nothing from it.
bool IsMaskProcessor(const std::string& type);
int LinkPort(const NodesModel::Node& from, const TypeInfo& added);

// The ports a node takes: 0 is the image (or Mask A), 1 the mask (or Mask B).
int Inputs(const NodesModel::Node& n, int out[2]);
const char* PortLabel(const NodesModel::Node& n, int port);  // English; T() at draw
bool PortIsMask(const NodesModel::Node& n, int port);

// ---------------------------------------------------------------------------------------------- params

struct ParamDef {
	int idx;
	const char* label;   // English; T() at draw. A trailing "(0 Name, 1 Name)" lists a choice.
	float min, max;
	int dec;
	const char* unit;
	bool isBool;
};
int SchemaCount(const std::string& type);
const ParamDef* SchemaAt(const std::string& type, int row);

// One schema row as it reads in the active language: a choice list is split out of the label.
struct ParamInfo {
	int idx = 0;
	std::string name;
	float min = 0.0f, max = 1.0f;
	int dec = 0;
	std::string unit;
	bool isBool = false;
	std::vector<std::pair<int, std::string>> opts;  // value, name; empty for a number
};
const ParamInfo& Info(const ParamDef& def);
// The value as a card or a row reads it: On/Off, the option's name, or the number and its unit.
std::string ParamText(const ParamInfo& info, float v);
// The option after the one v is on (wraps).
int NextOption(const ParamInfo& info, float v);

// Engine-free parameter defaults matching EffectNodesMath.h MakeDefaultNode (keeps UiMockupNative WASM clean).
float DefaultParam(const std::string& type, int idx);
bool NodeAtDefault(const NodesModel::Node& n);

} // namespace NodesData
} // namespace Ui
} // namespace Filmmaker
