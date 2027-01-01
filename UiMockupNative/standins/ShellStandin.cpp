// The shell stand-in: the toggles of the top bar and the command bar (blackout, true view, x-ray,
// free cam, game UI) and the camera readout, answered with the same console lines the game takes.
// Layout, workspace and the editor's open state belong to the host (ShellState), not to the model.

#include "Standins.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>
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

// on / off / toggle (and 1 / 0) applied to a flag. Anything else toggles.
void Apply(bool& flag, const std::vector<std::string>& w, size_t at) {
	if (at < w.size() && (Is(w[at], "on") || Is(w[at], "1"))) flag = true;
	else if (at < w.size() && (Is(w[at], "off") || Is(w[at], "0"))) flag = false;
	else flag = !flag;
}

} // namespace

void InitShell(Model& m) {
	ShellModel& s = m.shell;
	s = ShellModel();
	s.context = ShellModel::Context::Demo;
	s.demoPlaying = true;
	s.map = "de_mirage";
	s.capturing = false;
	s.blackout = false;
	s.trueView = false;
	s.xray = false;
	s.freeCam = false;
	s.freeCamSpeed = 1.0f;
	s.gameUi = ShellModel::GameUi::ShowAll;
	s.camX = -214.0f; s.camY = 1337.0f; s.camZ = 145.0f;
	s.camPitch = 1.1f; s.camYaw = 70.1f; s.camRoll = -1.6f;
	s.camFov = 36.5f;
	s.configPresets = { "Clean night look", "Default movie", "Handheld frag" };
	s.configPreset = "Default movie";
	s.language = "english";
	s.version = "0.4.1";
}

bool SimulateShell(Model& m, const std::string& line) {
	ShellModel& s = m.shell;
	const std::vector<std::string> w = Words(line);
	if (w.empty()) return false;

	// The x-ray is the engine's own cvar.
	if (Is(w[0], "spec_show_xray")) {
		s.xray = w.size() >= 2 ? std::atoi(w[1].c_str()) != 0 : !s.xray;
		return true;
	}
	// True view is the engine's demo prediction: 0 off, 1 and 2 show the predicted frame.
	if (Is(w[0], "cl_demo_predict")) {
		const int level = w.size() >= 2 ? std::atoi(w[1].c_str()) : (s.trueView ? 0 : 1);
		s.trueView = level > 0;
		s.trueViewMismatch = level >= 2;
		return true;
	}
	if (Is(w[0], "cl_trueview_show_doa_predictions")) {
		s.trueViewDoa = w.size() >= 2 ? std::atoi(w[1].c_str()) != 0 : !s.trueViewDoa;
		return true;
	}
	if (!Is(w[0], "mirv_filmmaker") || w.size() < 2) return false;
	const std::string& sub = w[1];

	// Config presets: settings preset save|load|delete "<name>".
	if (Is(sub, "settings") && w.size() >= 5 && Is(w[2], "preset")) {
		const size_t open = line.find('"'), close = line.rfind('"');
		if (open == std::string::npos || close <= open) return true;
		const std::string name = line.substr(open + 1, close - open - 1);
		std::vector<std::string>& all = s.configPresets;
		const auto at = std::find(all.begin(), all.end(), name);
		if (Is(w[3], "save")) {
			if (at == all.end()) all.push_back(name);
			std::sort(all.begin(), all.end());
			s.configPreset = name;
		} else if (Is(w[3], "load") && at != all.end()) {
			s.configPreset = name;
		} else if (Is(w[3], "delete") && at != all.end()) {
			all.erase(at);
			if (s.configPreset == name) s.configPreset.clear();
		}
		return true;
	}

	// The mockup's own switch to an offline private match (the game's host picks it from MvmTest):
	// `mirv_filmmaker mockup live on|off`, e.g. capture.mjs --run "mirv_filmmaker mockup live on".
	if (Is(sub, "mockup") && w.size() >= 3 && Is(w[2], "live")) {
		bool live = s.Live();
		Apply(live, w, 3);
		s.context = live ? ShellModel::Context::Live : ShellModel::Context::Demo;
		s.demoPlaying = !live;
		s.liveCursor = live;
		s.map = live ? "de_dust2" : "de_mirage";
		return true;
	}
	// Who has the mouse in a private match (the test bar's Mouse chip; G in the game).
	if (Is(sub, "ui") && w.size() >= 3 && Is(w[2], "mouse")) {
		if (w.size() >= 4 && Is(w[3], "ui")) s.liveCursor = true;
		else if (w.size() >= 4 && Is(w[3], "game")) s.liveCursor = false;
		else s.liveCursor = !s.liveCursor;
		return true;
	}
	if (Is(sub, "blackout")) { Apply(s.blackout, w, 2); return true; }
	if (Is(sub, "xray")) { Apply(s.xray, w, 2); return true; }
	if (Is(sub, "trueview")) { Apply(s.trueView, w, 2); return true; }
	if (Is(sub, "freecam")) {
		Apply(s.freeCam, w, 2);
		m.demo.view = s.freeCam ? DemoModel::View::FreeCam : DemoModel::View::Path;
		return true;
	}
	// The shell tells the game the Render workspace came up or went away (the game prepares its
	// render backend); nothing in the mockup's model changes.
	if (Is(sub, "render") && w.size() >= 3 && (Is(w[2], "open") || Is(w[2], "close"))) return true;
	if (Is(sub, "editor") && w.size() >= 3) {
		if (Is(w[2], "scale")) { Apply(s.trueView, w, 3); return true; }
		if (Is(w[2], "hud")) {
			const std::string a = w.size() >= 4 ? w[3] : "cycle";
			if (a == "hidden" || a == "hideall" || a == "hide" || a == "none") s.gameUi = ShellModel::GameUi::Hidden;
			else if (a == "game" || a == "ingame" || a == "in-game") s.gameUi = ShellModel::GameUi::InGame;
			else if (a == "full" || a == "showall" || a == "show" || a == "all") s.gameUi = ShellModel::GameUi::ShowAll;
			else s.gameUi = (ShellModel::GameUi)(((int)s.gameUi + 1) % 3);
			return true;
		}
	}
	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
