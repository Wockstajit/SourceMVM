#pragma once

// The camera timeline and graph editor: what the timeline panel reads beyond the demo (DemoModel) and
// the camera keys (CameraPathModel): the live camera values its rows show, the per-key camera shake,
// the graph's curves and handles, the render range and the playback loop, cues, and the settings the
// old dock persisted through commands (Keyframes / Graph, the time snap, the scrub cache, AUTO).
//
// Filled by Host/ModelTimeline.cpp in the game and by UiMockupNative/standins/TimelineStandin.cpp in
// the mockup. Zoom and scroll of the visible window are UI state (PanelCtx::Value), not here.
//
// Engine-free.

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct TimelineModel {
	// The camera you are looking at, per channel, in the graph's channel order: x, y, z, pitch, yaw,
	// roll, fov. The Position / Rotation / Field of view rows show it.
	static constexpr int kChannels = 7;
	double live[kChannels] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 90.0 };

	// The shared timeline cursor (Movie/TimelinePlayhead.h): the dragged tick while a scrub is held,
	// otherwise the demo tick.
	bool scrubbing = false;
	double playhead = 0.0;

	bool autoPath = false;            // camtl autopath: the view follows the path inside its keys while the demo plays
	bool scrubCache = false;          // scrub cache: backward drags over played ticks show from the frame cache

	// Seek & scrub-cache feedback (Host/ModelTimeline.cpp from DemoScrub.h & ScrubFrameCache.h).
	bool seekInFlight = false;
	double seekTarget = 0.0;
	bool scrubCacheHit = false;

	enum class View : uint8_t { Keys = 0, Graph = 1 };
	View view = View::Keys;           // settings ui editor.timeline.view keys|graph
	std::string snap = "off";         // settings ui editor.graph.snap: "off", "auto" or a tick count

	// The render range, resolved (Full demo / Path / Round / Custom all become ticks). Out is exclusive,
	// as `render range custom` takes it.
	bool renderRange = false;
	int renderIn = 0, renderOut = 0;

	// The playback loop (Movie/PlaybackLoop.h): a review region, not the render range.
	bool loopOn = false;
	bool loopReady = false;           // the region can actually run
	int loopIn = -1, loopOut = -1;

	// Cues: named marks on the ruler (`mirv_filmmaker cue ...`).
	struct Cue {
		int tick = 0;
		std::string name;
	};
	std::vector<Cue> cues;

	// Per camera key GTA V shake (Movie/CamPathShake.h), keyed by the key's tick. Only keys that have
	// one are listed. style is an index into shakeLabels, or kShakeStop for a STOP key.
	static constexpr int kShakeStop = -2;
	struct Shake {
		int tick = 0;
		int style = -1;
		int intensity = 5;            // 1..10
		int speed = 50;               // 10..100
	};
	std::vector<Shake> shakes;
	// The style table: every style's label by engine index, the curated menu (engine indices in menu
	// order) and how many leading menu entries are the Rockstar Editor's own set.
	std::vector<std::string> shakeLabels;
	std::vector<int> shakeMenu;
	int shakeEssentials = 0;

	// The graph: the camera path's curves per channel (GraphExpModel), with Bezier handles stored
	// relative to their key: tx is the fraction of the segment toward the neighbour, dv the value
	// offset from the key's value.
	struct Handle {
		bool active = false;          // false: this side is linear
		bool autoTan = false;         // Auto Bezier (follows the neighbours)
		double tx = 1.0 / 3.0;
		double dv = 0.0;
	};
	struct GraphKey {
		int id = 0;                   // the graph model's key id (grapheditor select <ch> <id>); the key index when !graphLive
		double tick = 0.0;
		double value = 0.0;
		bool sel = false;
		Handle in, out;               // toward the previous / next key
	};
	struct Channel {
		std::vector<GraphKey> keys;   // sorted by tick
		bool visible = true;
	};
	Channel channels[kChannels];
	// True when the channels come from the graph model, so `grapheditor ...` edits apply. False: they
	// are read from the camera keys (ids are key indices) until the graph model is switched on.
	bool graphLive = false;
	int graphSelCount = 0;
	bool graphCanUndo = false, graphCanRedo = false;

	// The other keyed values the Graph view can draw beside the camera path (shown there, edited in
	// their own rows and sections): the path's shake intensity and speed, and every scene key property
	// that has keys (one curve per component of a colour). The curve is sampled the way playback
	// evaluates it; a NaN value is a gap (the value is not driven there).
	struct Curve {
		std::string id;               // stable: "shake.intensity", "env.fogDensity", "env.sunColor.1"
		std::string label;            // English, T() at draw: "Fog density"
		std::string group;            // English, T() at draw: "Camera shake", "Fog"
		std::string part;             // English component name for a colour ("Red"), "" otherwise
		double lo = 0.0, hi = 1.0;    // the value's whole range
		std::vector<double> keyTick, keyValue;
		std::vector<double> sampleTick, sampleValue;
	};
	std::vector<Curve> curves;

	const Shake* ShakeAt(int tick) const {
		for (const Shake& s : shakes)
			if (s.tick == tick) return &s;
		return nullptr;
	}
	const char* ShakeLabel(int style) const {
		return (style >= 0 && style < (int)shakeLabels.size()) ? shakeLabels[(size_t)style].c_str() : nullptr;
	}
};

} // namespace Ui
} // namespace Filmmaker
