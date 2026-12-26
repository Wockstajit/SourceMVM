// The timeline stand-in: the boards' camera timeline (Studio's docked timeline and Viewfinder's slim
// round card): the live camera of the Position / Rotation / Field of view rows, the four camera keys'
// curves for the graph, a render range of 0:00.00 - 30:00.00, the camera shake table and two shake
// keys, and the lines the timeline queues that the shell, demo and path stand-ins leave alone:
// `grapheditor ...` (the shared playhead, and the graph model's edits), the dock's settings, the
// scrub cache, AUTO, cues, the path shake, the CS2 spectator commands and `camtl setval / interp /
// pause`. Render range lines are read here and passed on to the render stand-in.

#include "Standins.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <utility>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

std::vector<std::string> Words(const std::string& line) {
	std::vector<std::string> w;
	std::istringstream in(line);
	std::string s;
	while (in >> s) w.push_back(s);
	return w;
}

bool Is(const std::string& a, const char* b) { return a == b; }

// The camera keys' x, y, z, pitch and yaw, by key index (the path stand-in owns fov and roll). The
// boards' flight over Mirage's A site: the four waypoints the demo stand-in's camera passes through.
const double kWaypoints[4][5] = {
	{ -1196.0, 1722.0, -137.0, 8.0, 41.0 },
	{ -980.0, 1410.0, -118.0, 4.0, 52.0 },
	{ -610.0, 1190.0, -96.0, 2.0, 63.0 },
	{ -214.0, 1337.0, 145.0, 1.1, 70.1 },
};
std::vector<std::array<double, 5>> g_vals;
bool g_followRender = false;   // a render range line came by: mirror the render stand-in's span

std::array<double, 5> WaypointAt(double f) {
	f = std::clamp(f, 0.0, 1.0) * 3.0;
	const int i = std::min(2, (int)f);
	const double u = f - i;
	std::array<double, 5> out{};
	for (int c = 0; c < 5; ++c) out[(size_t)c] = kWaypoints[i][c] + (kWaypoints[i + 1][c] - kWaypoints[i][c]) * u;
	return out;
}

void SetDemoTick(Model& m, int tick) {
	DemoModel& d = m.demo;
	d.tick = std::clamp(tick, d.firstTick, d.lastTick);
	const DemoModel::Round* r = d.RoundAt(d.tick);
	d.round = r ? r->number : 0;
}

// Brings the timeline's copies in step with the path, the camera and the render range: the curves
// are rebuilt from the camera keys (ids are key indices, as in the game while the graph model is
// off), shake keys whose camera key went away go with it.
void Sync(Model& m) {
	const CameraPathModel& p = m.path;
	TimelineModel& tl = m.timeline;
	const size_t n = p.keys.size();
	if (g_vals.size() != n) {
		const size_t old = g_vals.size();
		g_vals.resize(n);
		const double first = n ? p.keys.front().tick : 0.0, last = n ? p.keys.back().tick : 1.0;
		for (size_t i = old; i < n; ++i) g_vals[i] = WaypointAt((p.keys[i].tick - first) / std::max(1.0, last - first));
	}
	for (int ch = 0; ch < TimelineModel::kChannels; ++ch) {
		TimelineModel::Channel& c = tl.channels[ch];
		c.keys.resize(n);
		for (size_t i = 0; i < n; ++i) {
			TimelineModel::GraphKey& k = c.keys[i];
			k.id = (int)i;
			k.tick = p.keys[i].tick;
			k.value = ch < 5 ? g_vals[i][(size_t)ch] : (ch == 5 ? p.keys[i].roll : p.keys[i].fov);
			k.sel = false;
		}
	}
	tl.shakes.erase(std::remove_if(tl.shakes.begin(), tl.shakes.end(), [&](const TimelineModel::Shake& s) {
		return std::none_of(p.keys.begin(), p.keys.end(), [&](const CameraPathModel::Key& k) { return k.tick == s.tick; });
	}), tl.shakes.end());

	// The shake's two curves for the graph (Host/ModelTimeline.cpp ShakeCurve, without its easing).
	for (TimelineModel::Curve& cv : tl.curves) {
		if (cv.id.compare(0, 6, "shake.") != 0) continue;
		const bool speed = cv.id == "shake.speed";
		cv.keyTick.clear(); cv.keyValue.clear(); cv.sampleTick.clear(); cv.sampleValue.clear();
		for (size_t i = 0; i < tl.shakes.size(); ++i) {
			const TimelineModel::Shake& a = tl.shakes[i];
			if (a.style == TimelineModel::kShakeStop) continue;
			const double va = speed ? a.speed : a.intensity;
			cv.keyTick.push_back(a.tick);
			cv.keyValue.push_back(va);
			const TimelineModel::Shake* b = i + 1 < tl.shakes.size() ? &tl.shakes[i + 1] : nullptr;
			cv.sampleTick.push_back(a.tick);
			cv.sampleValue.push_back(va);
			cv.sampleTick.push_back(b ? b->tick : p.keys.empty() ? a.tick : std::max(a.tick, p.keys.back().tick));
			cv.sampleValue.push_back(b && b->style == a.style ? (double)(speed ? b->speed : b->intensity) : va);
		}
	}

	const ShellModel& s = m.shell;
	tl.live[0] = s.camX; tl.live[1] = s.camY; tl.live[2] = s.camZ;
	tl.live[3] = s.camPitch; tl.live[4] = s.camYaw; tl.live[5] = s.camRoll; tl.live[6] = s.camFov;

	if (g_followRender && m.render.resOk) {
		tl.renderRange = true;
		tl.renderIn = m.render.resStart;
		tl.renderOut = m.render.resEnd;
	}
}

void SetShake(TimelineModel& tl, int tick, int style, int intensity, int speed) {
	for (TimelineModel::Shake& s : tl.shakes)
		if (s.tick == tick) { s.style = style; s.intensity = intensity; s.speed = speed; return; }
	TimelineModel::Shake s;
	s.tick = tick;
	s.style = style;
	s.intensity = intensity;
	s.speed = speed;
	tl.shakes.push_back(s);
	std::sort(tl.shakes.begin(), tl.shakes.end(), [](const TimelineModel::Shake& a, const TimelineModel::Shake& b) { return a.tick < b.tick; });
}

int AtTick(const std::string& s) { return (!s.empty() && s[0] == '@') ? std::atoi(s.c_str() + 1) : -1; }

} // namespace

// For Tick (DemoStandin.cpp) once Standins.h declares it: path edits the path stand-in takes never
// reach SimulateTimeline, so the curves catch up on the next timeline line until then.
void SyncTimeline(Model& m) { Sync(m); }

void InitTimeline(Model& m) {
	TimelineModel& tl = m.timeline;
	tl = TimelineModel();
	g_vals.clear();
	g_followRender = false;

	// The boards' readout: -214, 1337, 145 / 1.1, 70.1, -1.6 / 36.5.
	const double live[7] = { -214.0, 1337.0, 145.0, 1.1, 70.1, -1.6, 36.5 };
	for (int i = 0; i < 7; ++i) tl.live[i] = live[i];
	tl.scrubbing = false;
	tl.playhead = 42821.0;
	tl.autoPath = false;
	tl.scrubCache = true;
	tl.view = TimelineModel::View::Keys;
	tl.snap = "auto";

	// 0:00.00 - 30:00.00 at 64 tick, Out exclusive.
	tl.renderRange = true;
	tl.renderIn = 0;
	tl.renderOut = 30 * 60 * 64;
	tl.loopOn = false;
	tl.loopReady = false;

	// The shake table: the Rockstar Editor's five, then ours (Movie/RageShakeStyles.cpp kMenu).
	tl.shakeLabels = { "Hand", "Drunk", "Explosion", "Air Turbulence", "Ground Vibration", "Hand Soft", "Hand Stunt",
		"Hand Roll", "Running", "Turbulence", "Road Vibration", "Vibrate", "Water Bob", "Parachuting", "Wobbly",
		"Drug Trip", "Explosion Small", "Explosion Large", "Jolt" };
	tl.shakeMenu.clear();
	for (int i = 0; i < (int)tl.shakeLabels.size(); ++i) tl.shakeMenu.push_back(i);
	tl.shakeEssentials = 5;
	// A hand shake from the second key, stopped on the last.
	tl.shakes.clear();
	SetShake(tl, 42250, 0, 4, 50);
	SetShake(tl, 43100, TimelineModel::kShakeStop, 5, 50);

	// The graph's other curves (Host/ModelTimeline.cpp FillCurves): the shake's two here (Sync keeps
	// them up to date), the keyed scene settings from SyncSceneKeys.
	for (int param = 0; param < 2; ++param) {
		TimelineModel::Curve cv;
		cv.id = param == 0 ? "shake.intensity" : "shake.speed";
		cv.label = param == 0 ? "Shake intensity" : "Shake speed";
		cv.group = "Camera shake";
		cv.lo = param == 0 ? 1.0 : 10.0;
		cv.hi = param == 0 ? 10.0 : 100.0;
		tl.curves.push_back(cv);
	}

	tl.graphLive = false;
	tl.graphSelCount = 0;
	tl.graphCanUndo = tl.graphCanRedo = false;
	Sync(m);
	// The boards' readout, not the demo stand-in's (it moves once the demo plays).
	for (int i = 0; i < 7; ++i) tl.live[i] = live[i];
}

bool SimulateTimeline(Model& m, const std::string& line) {
	TimelineModel& tl = m.timeline;
	DemoModel& d = m.demo;
	CameraPathModel& p = m.path;
	const std::vector<std::string> w = Words(line);
	if (w.empty()) return false;
	Sync(m);

	auto num = [&](size_t i, double fallback) { return i < w.size() ? std::atof(w[i].c_str()) : fallback; };
	auto inum = [&](size_t i, int fallback) { return i < w.size() ? std::atoi(w[i].c_str()) : fallback; };

	// CS2's spectator commands (the Player and view pickers).
	if (!d.players.empty()) {
		auto at = [&]() {
			auto it = std::find(d.players.begin(), d.players.end(), d.spectated);
			return it == d.players.end() ? 0 : (int)(it - d.players.begin());
		};
		const int count = (int)d.players.size();
		if (Is(w[0], "spec_next")) { d.spectated = d.players[(size_t)((at() + 1) % count)]; return true; }
		if (Is(w[0], "spec_prev")) { d.spectated = d.players[(size_t)((at() + count - 1) % count)]; return true; }
		if (Is(w[0], "spec_player")) {
			// The name is quoted and may hold spaces: everything after the command.
			std::string name = line.substr(line.find("spec_player") + 11);
			name.erase(0, name.find_first_not_of(" \""));
			while (!name.empty() && (name.back() == '"' || name.back() == ' ')) name.pop_back();
			if (std::find(d.players.begin(), d.players.end(), name) != d.players.end()) d.spectated = name;
			return true;
		}
	}
	if (Is(w[0], "spec_mode")) {
		const int mode = inum(1, 2);
		d.view = mode == 2 ? DemoModel::View::FirstPerson : (mode == 3 ? DemoModel::View::ThirdPerson : DemoModel::View::FreeCam);
		return true;
	}

	if (!Is(w[0], "mirv_filmmaker") || w.size() < 2) return false;
	const std::string& sub = w[1];
	const std::string verb = w.size() >= 3 ? w[2] : std::string();

	if (Is(sub, "grapheditor")) {
		if (Is(verb, "playhead")) {
			if (w.size() >= 4 && Is(w[3], "release")) { tl.scrubbing = false; tl.playhead = d.tick; return true; }
			tl.scrubbing = true;
			tl.playhead = num(3, d.tick);
			SetDemoTick(m, (int)std::lround(tl.playhead)); // the world follows the cursor
			return true;
		}
		// The graph model's edits: the stand-in runs without it (graphLive is false), as the game does
		// until `grapheditor on`. Taken so they are not logged as unknown.
		static const char* kGraph[] = { "select", "selset", "selclear", "selall", "movesel", "movekey", "setval", "handle",
			"editbegin", "delsel", "ease", "undo", "redo", "chan", "clearhandles", "addkey", "delkey" };
		for (const char* k : kGraph)
			if (verb == k) return true;
		return false;
	}

	if (Is(sub, "settings") && Is(verb, "ui") && w.size() >= 5) {
		if (Is(w[3], "editor.timeline.view")) { tl.view = Is(w[4], "graph") ? TimelineModel::View::Graph : TimelineModel::View::Keys; return true; }
		if (Is(w[3], "editor.graph.snap")) { tl.snap = w[4]; return true; }
		return false;
	}

	if (Is(sub, "scrub") && Is(verb, "cache") && w.size() >= 4) {
		tl.scrubCache = Is(w[3], "on") || (Is(w[3], "toggle") && !tl.scrubCache);
		return true;
	}

	if (Is(sub, "camtl")) {
		if (Is(verb, "autopath")) {
			const std::string how = w.size() >= 4 ? w[3] : "toggle";
			tl.autoPath = Is(how, "on") || (!Is(how, "off") && !tl.autoPath);
			return true;
		}
		if (Is(verb, "pause")) { p.playing = false; p.live = false; return true; }
		if (Is(verb, "interp") && w.size() >= 4) { p.smooth = !Is(w[3], "linear"); return true; }
		if ((Is(verb, "setval") || Is(verb, "setvalpreview")) && w.size() >= 6) {
			const int i = inum(3, -1), ch = inum(4, -1);
			const double v = num(5, 0.0);
			if (i < 0 || i >= (int)p.keys.size() || ch < 0 || ch >= TimelineModel::kChannels) return true;
			if (ch < 5) g_vals[(size_t)i][(size_t)ch] = v;
			else if (ch == 5) p.keys[(size_t)i].roll = (float)v;
			else p.keys[(size_t)i].fov = (float)std::clamp(v, 1.0, 170.0);
			Sync(m);
			return true;
		}
		return false;
	}

	// The playback loop (Movie/PlaybackLoop.h).
	if (Is(sub, "loop")) {
		const int t = inum(3, d.tick);
		if (Is(verb, "in")) { tl.loopIn = t; if (tl.loopOut <= t) tl.loopOut = -1; }
		else if (Is(verb, "out")) { tl.loopOut = t; if (tl.loopIn >= t) tl.loopIn = -1; }
		else if (Is(verb, "fromrender")) { tl.loopIn = tl.renderIn; tl.loopOut = tl.renderOut; }
		else if (Is(verb, "clear")) { tl.loopIn = tl.loopOut = -1; tl.loopOn = false; }
		else if (Is(verb, "on") || Is(verb, "off")) tl.loopOn = Is(verb, "on");
		else return false;
		tl.loopReady = tl.loopIn >= 0 && tl.loopOut > tl.loopIn;
		return true;
	}

	if (Is(sub, "cue") && Is(verb, "rename") && w.size() >= 4) {
		for (TimelineModel::Cue& c : tl.cues) {
			if (c.tick != inum(3, -1)) continue;
			c.name.clear();
			for (size_t i = 4; i < w.size(); ++i) c.name += (c.name.empty() ? "" : " ") + w[i];
		}
		return true;
	}

	// Cues (Movie/TimelineCues.h: `mirv_filmmaker cue add <tick> [name]|remove <tick>`).
	if (Is(sub, "cue") && w.size() >= 4) {
		const int t = inum(3, d.tick);
		if (Is(verb, "add")) {
			if (std::none_of(tl.cues.begin(), tl.cues.end(), [&](const TimelineModel::Cue& c) { return c.tick == t; })) {
				TimelineModel::Cue c;
				c.tick = t;
				for (size_t i = 4; i < w.size(); ++i) {
					if (!c.name.empty()) c.name += ' ';
					c.name += w[i];
				}
				tl.cues.push_back(c);
				std::sort(tl.cues.begin(), tl.cues.end(), [](const TimelineModel::Cue& a, const TimelineModel::Cue& b) { return a.tick < b.tick; });
			}
			return true;
		}
		if (Is(verb, "remove")) {
			tl.cues.erase(std::remove_if(tl.cues.begin(), tl.cues.end(), [&](const TimelineModel::Cue& c) { return c.tick == t; }), tl.cues.end());
			return true;
		}
		return false;
	}

	// The path shake (CamPathShakeCommand.cpp): keys addressed by @tick, on camera keys only.
	if (Is(sub, "pathshake") && w.size() >= 4) {
		const int t = AtTick(w[3]);
		if (t < 0 || std::none_of(p.keys.begin(), p.keys.end(), [&](const CameraPathModel::Key& k) { return k.tick == t; })) return true;
		if (Is(verb, "set")) {
			SetShake(tl, t, std::clamp(inum(4, 0), 0, (int)tl.shakeLabels.size() - 1), std::clamp(inum(5, 5), 1, 10), std::clamp(inum(6, 50), 10, 100));
			return true;
		}
		if (Is(verb, "stop")) { SetShake(tl, t, TimelineModel::kShakeStop, 5, 50); return true; }
		if (Is(verb, "clear")) {
			tl.shakes.erase(std::remove_if(tl.shakes.begin(), tl.shakes.end(), [&](const TimelineModel::Shake& s) { return s.tick == t; }), tl.shakes.end());
			return true;
		}
		if (Is(verb, "applyall")) {
			const TimelineModel::Shake* from = tl.ShakeAt(t);
			if (!from) return true;
			const TimelineModel::Shake copy = *from;
			for (const CameraPathModel::Key& k : p.keys) SetShake(tl, k.tick, copy.style, copy.intensity, copy.speed);
			return true;
		}
		return false;
	}

	// The render range: shown on the ruler and in the footer. The render stand-in owns the line.
	if (Is(sub, "render")) {
		if (Is(verb, "range") && w.size() >= 6 && Is(w[3], "custom")) {
			tl.renderRange = true;
			tl.renderIn = inum(4, tl.renderIn);
			tl.renderOut = inum(5, tl.renderOut);
		} else if (Is(verb, "range")) {
			g_followRender = true; // resolved by the render stand-in after this line
		}
		return false;
	}
	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
