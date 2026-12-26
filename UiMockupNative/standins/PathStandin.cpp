// The camera path stand-in: the boards' four keys and two cameras, and every console line the Path
// section queues (camtl, marker, grapheditor mirror, camtracks), answered the way the game answers
// it: keys are added at the current tick, selection moves, values change, and undo and redo walk a
// simple history.

#include "Standins.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

using Key = CameraPathModel::Key;

// Keys of every camera. The model's `keys` is the active camera's; the others live here.
std::vector<std::vector<Key>> g_perTrack;

struct Snapshot {
	CameraPathModel path;
	std::vector<std::vector<Key>> perTrack;
	uint64_t stamp = 0;
};
std::vector<Snapshot> g_undo, g_redo;
std::vector<Key> g_copied;
bool g_inEdit = false; // between camtl editbegin and editend

std::vector<std::string> Words(const std::string& line) {
	std::vector<std::string> w;
	std::istringstream in(line);
	std::string s;
	while (in >> s) w.push_back(s);
	return w;
}

bool Is(const std::string& a, const char* b) { return a == b; }

Key MakeKey(int tick, float fov, float roll) {
	Key k;
	k.tick = tick;
	k.fov = fov;
	k.roll = roll;
	return k;
}

// Stores the active camera's keys with the others.
void SyncOut(Model& m) {
	CameraPathModel& p = m.path;
	if (p.activeTrack >= 0 && p.activeTrack < (int)g_perTrack.size()) g_perTrack[(size_t)p.activeTrack] = p.keys;
}

void SortKeys(CameraPathModel& p) {
	// Keep the selected key selected through the sort.
	const int selTick = p.Selected() ? p.Selected()->tick : -1;
	std::stable_sort(p.keys.begin(), p.keys.end(), [](const Key& a, const Key& b) { return a.tick < b.tick; });
	if (selTick >= 0)
		for (size_t i = 0; i < p.keys.size(); ++i)
			if (p.keys[i].tick == selTick) { p.selected = (int)i; break; }
}

// The cut-to cameras need two keys each for the cut edit to be playable.
void UpdateProgram(Model& m) {
	CameraPathModel& p = m.path;
	SyncOut(m);
	p.program = false;
	p.programFirst = p.programLast = 0;
	if (p.cuts.empty()) return;
	bool ok = true;
	int first = 1 << 30, last = -(1 << 30);
	for (const CameraPathModel::Cut& c : p.cuts) {
		if (c.track < 0 || c.track >= (int)g_perTrack.size() || g_perTrack[(size_t)c.track].size() < 2) { ok = false; break; }
		first = std::min(first, g_perTrack[(size_t)c.track].front().tick);
		last = std::max(last, g_perTrack[(size_t)c.track].back().tick);
	}
	if (ok) { p.program = true; p.programFirst = first; p.programLast = last; }
}

void PushUndo(Model& m) {
	SyncOut(m);
	if (g_inEdit) return;
	Snapshot s;
	s.path = m.path;
	s.perTrack = g_perTrack;
	s.stamp = EditOrder::NextStamp(EditOrder::History::Camera);
	g_undo.push_back(std::move(s));
	if (g_undo.size() > 100) g_undo.erase(g_undo.begin());
	g_redo.clear();
}

void Restore(Model& m, const Snapshot& s) {
	const CameraPathModel::Dolly dolly = m.path.dolly;
	const bool playing = m.path.playing, live = m.path.live;
	m.path = s.path;
	m.path.dolly = dolly;
	m.path.playing = playing;
	m.path.live = live;
	g_perTrack = s.perTrack;
}

void Undo(Model& m) {
	if (g_undo.empty()) return;
	SyncOut(m);
	Snapshot now;
	now.path = m.path;
	now.perTrack = g_perTrack;
	now.stamp = g_undo.back().stamp;
	g_redo.push_back(std::move(now));
	Restore(m, g_undo.back());
	g_undo.pop_back();
}

void Redo(Model& m) {
	if (g_redo.empty()) return;
	SyncOut(m);
	Snapshot now;
	now.path = m.path;
	now.perTrack = g_perTrack;
	now.stamp = g_redo.back().stamp;
	g_undo.push_back(std::move(now));
	Restore(m, g_redo.back());
	g_redo.pop_back();
}

CameraPathModel::Ease EaseFrom(const std::string& s) {
	if (s == "in") return CameraPathModel::Ease::In;
	if (s == "out") return CameraPathModel::Ease::Out;
	if (s == "inout") return CameraPathModel::Ease::InOut;
	return CameraPathModel::Ease::None;
}

// DollyZoom: keys from the current tick over secs seconds; the lens compensates for the camera's
// travel toward (push in) or away from (pull out) the subject by share of its distance.
void DollyZoom(Model& m, bool pushIn, double secs, double sharePercent) {
	CameraPathModel& p = m.path;
	CameraPathModel::Dolly d = p.dolly;
	++d.seq;
	d.count = 0;
	d.fallback = false;
	d.reason.clear();
	const int t0 = m.demo.tick;
	const int ticks = (int)std::lround(secs * m.demo.tickRate);
	double share = std::clamp(sharePercent / 100.0, 0.05, 0.90);
	if (ticks < 1) {
		d.reason = "the shot needs a length";
	} else if (std::fabs(share) < 1e-6) {
		d.reason = "the move is too small to see";
	} else {
		const float f0 = p.Selected() ? p.Selected()->fov : m.shell.camFov;
		const double half0 = std::tan(f0 * 0.5 * 3.14159265358979 / 180.0);
		const double dist1 = pushIn ? (1.0 - share) : (1.0 + share);
		const double half1 = half0 / dist1;
		double f1 = 2.0 * std::atan(half1) * 180.0 / 3.14159265358979;
		if (f1 > 170.0) { f1 = 170.0; d.reason = "shortened"; }
		if (f1 < 5.0) { f1 = 5.0; d.reason = "shortened"; }
		PushUndo(m);
		p.keys.erase(std::remove_if(p.keys.begin(), p.keys.end(), [&](const Key& k) { return k.tick >= t0 && k.tick <= t0 + ticks; }), p.keys.end());
		const int n = 4;
		for (int i = 0; i < n; ++i) {
			const double u = (double)i / (double)(n - 1);
			p.keys.push_back(MakeKey(t0 + (int)std::lround(u * ticks), (float)(f0 + (f1 - f0) * u), 0.0f));
		}
		p.selected = -1;
		SortKeys(p);
		p.selected = -1;
		for (size_t i = 0; i < p.keys.size(); ++i)
			if (p.keys[i].tick == t0 + ticks) p.selected = (int)i;
		d.count = n;
		d.firstTick = t0;
		d.lastTick = t0 + ticks;
		UpdateProgram(m);
	}
	p.dolly = d;
}

std::string NextCameraName(const CameraPathModel& p) {
	std::string name;
	for (char c = 'A'; c <= 'Z'; ++c) {
		name = std::string("Cam ") + c;
		bool used = false;
		for (const auto& t : p.tracks) used = used || t.name == name;
		if (!used) return name;
	}
	return "Cam";
}

} // namespace

void PathStamps(uint64_t& undo, uint64_t& redo) {
	undo = g_undo.empty() ? 0 : g_undo.back().stamp;
	redo = g_redo.empty() ? 0 : g_redo.back().stamp;
}

void InitPath(Model& m) {
	CameraPathModel& p = m.path;
	p = CameraPathModel();
	g_undo.clear();
	g_redo.clear();

	p.keys = { MakeKey(41900, 90.0f, 0.0f), MakeKey(42250, 78.0f, 0.0f), MakeKey(42600, 62.0f, -12.4f), MakeKey(43100, 36.5f, -161.7f) };
	p.selected = 3;
	p.smooth = true;
	p.speed = CameraPathModel::Speed::Constant;
	p.constSpeed = 1.0f;
	p.freeze = false; // Live
	p.playing = false;
	p.live = false;
	p.pauseAfterCapture = false;
	p.tracks = { { "Cam A" }, { "Cam B" } };
	p.activeTrack = 0;
	p.cuts = { { 42250, 1 } };
	p.followCuts = false;

	g_perTrack.clear();
	g_perTrack.push_back(p.keys);
	g_perTrack.push_back({ MakeKey(42250, 55.0f, 0.0f), MakeKey(42950, 40.0f, 6.0f) });
	UpdateProgram(m);
}

bool SimulatePath(Model& m, const std::string& line) {
	CameraPathModel& p = m.path;
	const std::vector<std::string> w = Words(line);
	if (w.size() < 3 || !Is(w[0], "mirv_filmmaker")) return false;
	const std::string& sub = w[1];
	const std::string& verb = w[2];
	auto num = [&](size_t i, double fallback) { return i < w.size() ? std::atof(w[i].c_str()) : fallback; };
	auto valid = [&](int i) { return i >= 0 && i < (int)p.keys.size(); };

	if (Is(sub, "camtl")) {
		if (Is(verb, "addkey")) {
			PushUndo(m);
			const int tick = m.demo.tick;
			// A key already on this tick is replaced by the new one, as the game's add does.
			p.keys.erase(std::remove_if(p.keys.begin(), p.keys.end(), [&](const Key& k) { return k.tick == tick; }), p.keys.end());
			p.keys.push_back(MakeKey(tick, m.shell.camFov, 0.0f));
			p.selected = -1;
			SortKeys(p);
			for (size_t i = 0; i < p.keys.size(); ++i)
				if (p.keys[i].tick == tick) p.selected = (int)i;
			if (p.pauseAfterCapture && !m.demo.paused) m.demo.paused = true;
			UpdateProgram(m);
			return true;
		}
		if (Is(verb, "select")) {
			const int i = (int)num(3, -1);
			if (valid(i)) p.selected = i;
			return true;
		}
		if (Is(verb, "selectdelta")) {
			const int n = (int)p.keys.size();
			if (n == 0) return true;
			const int dlt = (int)num(3, 1);
			if (p.selected < 0) p.selected = dlt > 0 ? 0 : n - 1;
			else p.selected = std::clamp(p.selected + dlt, 0, n - 1);
			return true;
		}
		if (Is(verb, "movekey")) {
			const int i = (int)num(3, -1);
			if (!valid(i)) return true;
			PushUndo(m);
			p.selected = i;
			p.keys[(size_t)i].tick = (int)std::lround(num(4, p.keys[(size_t)i].tick));
			SortKeys(p);
			UpdateProgram(m);
			return true;
		}
		if (Is(verb, "delkey")) {
			const int i = (int)num(3, -1);
			if (!valid(i)) return true;
			PushUndo(m);
			p.keys.erase(p.keys.begin() + i);
			p.selected = p.keys.empty() ? -1 : std::min(i, (int)p.keys.size() - 1);
			UpdateProgram(m);
			return true;
		}
		if (Is(verb, "setvalpreview")) {
			const int i = (int)num(3, -1);
			const int ch = (int)num(4, -1);
			const float v = (float)num(5, 0.0);
			if (!valid(i)) return true;
			if (ch == 5) p.keys[(size_t)i].roll = v;
			else if (ch == 6) p.keys[(size_t)i].fov = v;
			else return false;
			return true;
		}
		if (Is(verb, "editbegin")) { PushUndo(m); g_inEdit = true; return true; } // everything up to editend is one step
		if (Is(verb, "editend")) { g_inEdit = false; return true; }
		if (Is(verb, "editcancel")) {
			if (g_inEdit) { Undo(m); g_redo.clear(); }
			g_inEdit = false;
			return true;
		}
		if (Is(verb, "ease")) {
			const int i = (int)num(3, -1);
			if (!valid(i) || w.size() < 5) return true;
			PushUndo(m);
			p.keys[(size_t)i].ease = EaseFrom(w[4]);
			return true;
		}
		if (Is(verb, "speed")) {
			const int i = (int)num(3, -1);
			if (!valid(i)) return true;
			PushUndo(m);
			p.keys[(size_t)i].speedMul = (float)num(4, 1.0);
			return true;
		}
		if (Is(verb, "pausecapture")) {
			if (w.size() >= 4 && Is(w[3], "on")) p.pauseAfterCapture = true;
			else if (w.size() >= 4 && Is(w[3], "off")) p.pauseAfterCapture = false;
			else p.pauseAfterCapture = !p.pauseAfterCapture;
			return true;
		}
		if (Is(verb, "copy") && w.size() >= 4) {
			const bool more = Is(w[3], "more");
			if (!more) g_copied.clear();
			for (size_t i = more ? 4 : 3; i < w.size(); ++i) if (valid(std::atoi(w[i].c_str()))) g_copied.push_back(p.keys[(size_t)std::atoi(w[i].c_str())]);
			return true;
		}
		if (Is(verb, "paste")) {
			if (g_copied.empty()) return true;
			PushUndo(m);
			for (Key k : g_copied) {
				k.tick += (int)num(3, m.demo.tick) - g_copied.front().tick;
				p.keys.erase(std::remove_if(p.keys.begin(), p.keys.end(), [&](const Key& q) { return q.tick == k.tick; }), p.keys.end());
				p.keys.push_back(k);
			}
			SortKeys(p);
			UpdateProgram(m);
			return true;
		}
		if (Is(verb, "undo")) { Undo(m); return true; }
		if (Is(verb, "redo")) { Redo(m); return true; }
		if (Is(verb, "clear")) {
			PushUndo(m);
			p.keys.clear();
			p.selected = -1;
			UpdateProgram(m);
			return true;
		}
		if (Is(verb, "play") || Is(verb, "playtest") || Is(verb, "playpath") || Is(verb, "playtimeline")) {
			if (p.keys.size() < 2) return true;
			p.playing = true;
			p.live = true;
			m.demo.view = DemoModel::View::Path;
			return true;
		}
		if (Is(verb, "stop")) { p.playing = false; p.live = false; return true; }
		return false;
	}

	if (Is(sub, "marker")) {
		// `reposition` is the marker HUD's (HudStandin.cpp): the camera flies to the key and its banner shows.
		if (Is(verb, "reposition")) return false;
		if (Is(verb, "previewstop")) { p.playing = false; p.live = false; return false; } // and the HUD's own mode
		if (Is(verb, "interp")) {
			if (w.size() >= 4 && Is(w[3], "linear")) p.smooth = false;
			else if (w.size() >= 4 && Is(w[3], "smooth")) p.smooth = true;
			else p.smooth = !p.smooth;
			return true;
		}
		if (Is(verb, "speedmode") && w.size() >= 4) {
			if (Is(w[3], "manual")) p.speed = CameraPathModel::Speed::Manual;
			else if (Is(w[3], "persegment")) p.speed = CameraPathModel::Speed::PerSegment;
			else if (Is(w[3], "constant")) p.speed = CameraPathModel::Speed::Constant;
			else return false;
			return true;
		}
		if (Is(verb, "constspeed")) { p.constSpeed = (float)num(3, 1.0); return true; }
		if (Is(verb, "timing")) {
			if (w.size() >= 4 && Is(w[3], "freeze")) p.freeze = true;
			else if (w.size() >= 4 && Is(w[3], "live")) p.freeze = false;
			else p.freeze = !p.freeze;
			return true;
		}
		if (Is(verb, "dollyzoom") && w.size() >= 6) {
			DollyZoom(m, Is(w[3], "in"), num(4, 3.0), num(5, 50.0));
			return true;
		}
		return false;
	}

	if (Is(sub, "grapheditor")) {
		// The graph editor mirrors the path's curve and ease; the stand-in keeps one value for both.
		if (Is(verb, "linear")) { p.smooth = false; return true; }
		if (Is(verb, "smooth")) { p.smooth = true; return true; }
		if (Is(verb, "ease")) return true;
		return false;
	}

	if (Is(sub, "camtracks")) {
		if (Is(verb, "add")) {
			PushUndo(m);
			SyncOut(m);
			p.tracks.push_back({ NextCameraName(p) });
			g_perTrack.push_back({});
			p.activeTrack = (int)p.tracks.size() - 1;
			p.keys.clear();
			p.selected = -1;
			UpdateProgram(m);
			return true;
		}
		if (Is(verb, "edit")) {
			const int i = (int)num(3, -1);
			if (i < 0 || i >= (int)p.tracks.size()) return true;
			SyncOut(m);
			p.activeTrack = i;
			p.keys = g_perTrack[(size_t)i];
			p.selected = p.keys.empty() ? -1 : 0;
			return true;
		}
		if (Is(verb, "cut")) {
			const int tick = (int)std::lround(num(3, m.demo.tick));
			const int track = (int)num(4, p.activeTrack);
			PushUndo(m);
			p.cuts.erase(std::remove_if(p.cuts.begin(), p.cuts.end(), [&](const CameraPathModel::Cut& c) { return c.tick == tick; }), p.cuts.end());
			p.cuts.push_back({ tick, track });
			std::sort(p.cuts.begin(), p.cuts.end(), [](const CameraPathModel::Cut& a, const CameraPathModel::Cut& b) { return a.tick < b.tick; });
			UpdateProgram(m);
			return true;
		}
		if (Is(verb, "remove")) {
			const int i = (int)num(3, -1);
			if (i < 0 || i >= (int)p.tracks.size() || p.tracks.size() < 2) return true;
			PushUndo(m);
			SyncOut(m);
			p.tracks.erase(p.tracks.begin() + i);
			g_perTrack.erase(g_perTrack.begin() + i);
			p.cuts.erase(std::remove_if(p.cuts.begin(), p.cuts.end(), [&](const CameraPathModel::Cut& c) { return c.track == i; }), p.cuts.end());
			for (CameraPathModel::Cut& c : p.cuts)
				if (c.track > i) --c.track;
			p.activeTrack = std::clamp(p.activeTrack > i ? p.activeTrack - 1 : (p.activeTrack == i ? std::max(0, i - 1) : p.activeTrack), 0, (int)p.tracks.size() - 1);
			p.keys = g_perTrack[(size_t)p.activeTrack];
			p.selected = p.keys.empty() ? -1 : 0;
			UpdateProgram(m);
			return true;
		}
		if (Is(verb, "uncut")) {
			const int i = (int)num(3, -1);
			if (i < 0 || i >= (int)p.cuts.size()) return true;
			PushUndo(m);
			p.cuts.erase(p.cuts.begin() + i);
			UpdateProgram(m);
			return true;
		}
		if (Is(verb, "follow")) {
			if (w.size() >= 4 && Is(w[3], "on")) p.followCuts = true;
			else if (w.size() >= 4 && Is(w[3], "off")) p.followCuts = false;
			else p.followCuts = !p.followCuts;
			return true;
		}
		return false;
	}

	return false;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
