// HUD stand-ins (UiHud.h, Model/HudModel.h): every HUD shows in the mockup. The camera marker's card is
// on key 2 of 4 but closed (`marker edit 1` opens it), the movie director HUD is on (it shows once the editor is closed), the true-aim
// crosshair sits off centre, two FX debug squares are lit and a take is recording.
//
// SimulateHud answers the lines the marker card sends (`mirv_filmmaker marker ...`) and the switches
// that turn the HUDs on and off (`hud`, `xhair`, `fx debughud`, `editor debug`, and `mvm_debug start`
// for the MESH readout), the way the game does.
// `marker reposition` starts repositioning the selected key (the banner shows; `repositionplace` or
// `repositioncancel` ends it); `marker play` with fewer than two keys raises the path's notice, which
// shows the banner too.

#include "Standins.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using MK = HudModel::Marker;

std::vector<std::string> Words(const std::string& line) {
	std::istringstream in(line);
	std::vector<std::string> w;
	std::string s;
	while (in >> s) w.push_back(s);
	return w;
}

bool Is(const std::string& a, const char* b) { return a == b; }

// on / off / toggle (or 1 / 0) applied to v; false when the word is none of them.
bool Switch(bool& v, const std::string& word) {
	if (Is(word, "on") || Is(word, "1")) v = true;
	else if (Is(word, "off") || Is(word, "0")) v = false;
	else if (Is(word, "toggle")) v = !v;
	else return false;
	return true;
}

void Reselect(MK& k, int i) {
	if (k.count <= 0) { k.selected = -1; k.isLast = false; return; }
	k.selected = std::max(0, std::min(k.count - 1, i));
	k.isLast = k.selected == k.count - 1;
	k.speedMul = k.selected == 1 ? 0.5f : 1.0f;
}

} // namespace

void InitHud(Model& m) {
	HudModel& h = m.hud;

	MK& k = h.marker;
	// Closed, as in the game until F on a key opens it: `--run "mirv_filmmaker marker edit 1"` shows it.
	k.mode = MK::Mode::Editing;
	k.menuOpen = false;
	k.count = 4;
	Reselect(k, 1);
	k.speed = MK::Speed::PerSegment;
	k.smooth = true;
	k.freeze = false;
	k.constSpeed = 1.0f;
	k.autoSnap = true;

	HudModel::Movie& mv = h.movie;
	mv.shown = true;
	mv.mode = HudModel::Movie::Mode::FreeCam;
	mv.ownFreeCam = true;
	mv.playing = true;
	mv.paused = true;
	mv.speed = 1.5f;
	mv.haveTick = true;
	mv.tick = 43100;
	mv.haveTime = true;
	mv.time = 512.4f;

	h.toast.seq = 0;
	h.toast.speed = 1.5f;

	HudModel::Crosshair& x = h.crosshair;
	x.active = true;
	x.valid = true;
	x.front = true;
	x.sx = 0.63f;
	x.sy = 0.56f;

	h.fx.enabled = true;
	h.fx.lit[0] = true;
	h.fx.lit[1] = true;

	h.takes.kind = HudModel::Takes::Kind::Recording;
	h.takes.a = "0:12";
	h.takes.b = "1:30";

	// The menu's key in a private match: `mvm_test menu off` shows it, as closing the menu does.
	h.matchHint.shown = false;

	HudModel::Viewport& v = h.viewport;
	v.on = false;
	v.bbW = 1920;
	v.bbH = 1080;
}

bool SimulateHud(Model& m, const std::string& line) {
	const std::vector<std::string> w = Words(line);
	HudModel& h = m.hud;
	// mvm_debug start|stop: the director card's MESH readout runs with the debug log.
	if (w.size() >= 2 && Is(w[0], "mvm_debug") && (Is(w[1], "start") || Is(w[1], "stop"))) {
		HudModel::Movie& mv = h.movie;
		mv.meshDebug = Is(w[1], "start");
		mv.mesh.ok = true;
		mv.mesh.weapon = "ak47";
		mv.mesh.world = 1;
		mv.mesh.vm = 0;
		mv.mesh.vmFound = false;
		return true;
	}
	if (w.size() < 2 || !Is(w[0], "mirv_filmmaker")) return false;
	const std::string& sub = w[1];
	const std::string verb = w.size() >= 3 ? w[2] : "";
	const std::string arg = w.size() >= 4 ? w[3] : "";

	if (Is(sub, "marker")) {
		MK& k = h.marker;
		if (Is(verb, "prev")) { Reselect(k, k.selected - 1); return true; }
		if (Is(verb, "next")) { Reselect(k, k.selected + 1); return true; }
		if (Is(verb, "select")) { Reselect(k, std::atoi(arg.c_str())); return true; }
		if (Is(verb, "edit")) { Reselect(k, std::atoi(arg.c_str())); k.mode = MK::Mode::Editing; k.menuOpen = true; return true; }
		if (Is(verb, "close") || Is(verb, "done")) { k.menuOpen = false; return true; }
		if (Is(verb, "autosnap")) { if (!Switch(k.autoSnap, arg.empty() ? "toggle" : arg)) k.autoSnap = !k.autoSnap; return true; }
		if (Is(verb, "speedmul") && !arg.empty()) { k.speedMul = (float)std::atof(arg.c_str()); return true; }
		if (Is(verb, "reposition")) {
			if (k.selected < 0) return true;
			k.mode = MK::Mode::Reposition;
			k.menuOpen = false;
			return true;
		}
		if (Is(verb, "repositionplace") || Is(verb, "repositioncancel")) { k.mode = MK::Mode::Editing; return true; }
		if (Is(verb, "delete")) {
			if (k.count <= 0) return true;
			--k.count;
			Reselect(k, k.selected);
			if (k.count == 0) k.menuOpen = false;
			return true;
		}
		if (Is(verb, "deleteall")) {
			if (!Is(arg, "confirm")) return true;
			k.count = 0;
			Reselect(k, -1);
			k.menuOpen = false;
			return true;
		}
		if (Is(verb, "play") || Is(verb, "previewplay")) {
			if (k.count < 2) { k.notice = "Need at least 2 camera keys to play the path."; return true; }
			k.notice.clear();
			k.mode = MK::Mode::PreviewPlaying;
			return true;
		}
		if (Is(verb, "previewstop") || Is(verb, "stop")) { k.mode = MK::Mode::Editing; return true; }
		return false;
	}
	if (Is(sub, "hud")) {
		if (verb.empty()) { h.movie.shown = !h.movie.shown; return true; }
		return Switch(h.movie.shown, verb);
	}
	if (Is(sub, "xhair")) {
		HudModel::Crosshair& x = h.crosshair;
		if (Switch(x.active, verb.empty() ? "toggle" : verb)) return true;
		if ((Is(verb, "centre") || Is(verb, "center")) && !arg.empty()) { x.centre = std::atoi(arg.c_str()) != 0; return true; }
		if (Is(verb, "dot") && !arg.empty()) { x.dot = std::atoi(arg.c_str()) != 0; return true; }
		if (Is(verb, "debugbg") && !arg.empty()) { x.debugBg = std::atoi(arg.c_str()) != 0; return true; }
		if (Is(verb, "size") && !arg.empty()) { x.size = std::max(0.0f, std::min(60.0f, (float)std::atof(arg.c_str()))); return true; }
		if (Is(verb, "gap") && !arg.empty()) { x.gap = std::max(0.0f, std::min(60.0f, (float)std::atof(arg.c_str()))); return true; }
		if (Is(verb, "thick") && !arg.empty()) { x.thick = std::max(1.0f, std::min(10.0f, (float)std::atof(arg.c_str()))); return true; }
		return false;
	}
	if (Is(sub, "fx") && Is(verb, "debughud")) return Switch(h.fx.enabled, arg);
	if (Is(sub, "editor") && Is(verb, "debug")) return Switch(h.viewport.on, arg.empty() ? "toggle" : arg);
	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
