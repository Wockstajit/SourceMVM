// The demo stand-in: the boards' demo (de_mirage, round 8, 11:09.08 of 36:09, spectating poo) and the
// transport lines the shell's controls queue (the same console lines the old Panorama demo bar and
// camera timeline sent). Tick() plays the demo: it advances the tick while the demo is not paused,
// runs a playing camera path, and keeps the camera readout in step with the path.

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

constexpr double kTickRate = 64.0;
constexpr double kSkipSeconds = 5.0;

double g_tickFrac = 0.0;     // sub-tick remainder while playing
int g_pathPlayStart = 0;

std::vector<std::string> Words(const std::string& line) {
	std::vector<std::string> w;
	std::istringstream in(line);
	std::string s;
	while (in >> s) w.push_back(s);
	return w;
}

bool Is(const std::string& a, const char* b) { return a == b; }

void SetTick(Model& m, int tick, bool keepFraction = false) {
	DemoModel& d = m.demo;
	d.tick = std::clamp(tick, d.firstTick, d.lastTick);
	if (!keepFraction) g_tickFrac = 0.0;
	const DemoModel::Round* r = d.RoundAt(d.tick);
	d.round = r ? r->number : 0;
}

void AddEvent(DemoModel& d, int tick, DemoModel::EventKind kind) {
	DemoModel::Event e;
	e.tick = tick;
	e.kind = kind;
	d.events.push_back(e);
}

void AddKill(DemoModel& d, int tick, const std::string& killer, const std::string& victim, const char* weapon, bool hs) {
	DemoModel::Event e;
	e.tick = tick;
	e.kind = hs ? DemoModel::EventKind::Headshot : DemoModel::EventKind::Kill;
	e.killer = killer;
	e.victim = victim;
	e.weapon = weapon;
	d.events.push_back(e);
}

// A small deterministic generator so the events never change between runs.
unsigned g_seed = 12345u;
unsigned Rand() {
	g_seed = g_seed * 1664525u + 1013904223u;
	return g_seed >> 8;
}

const char* kWeapons[] = { "AK-47", "M4A1-S", "AWP", "Desert Eagle", "USP-S", "Glock-18", "MP9", "Galil AR", "FAMAS", "SSG 08" };

// The path's value at a tick, for the camera readout: FOV and roll between keys.
void UpdateCamera(Model& m) {
	ShellModel& s = m.shell;
	const CameraPathModel& p = m.path;
	const double t = (double)m.demo.tick;
	// A stand-in flight over Mirage's A site: four waypoints the camera passes through.
	static const double wp[4][6] = {
		{ -1196.0, 1722.0, -137.0, 8.0, 41.0, 0.0 },
		{ -980.0, 1410.0, -118.0, 4.0, 52.0, 0.0 },
		{ -610.0, 1190.0, -96.0, 2.0, 63.0, 0.0 },
		{ -214.0, 1337.0, 145.0, 1.1, 70.1, -1.6 },
	};
	if (p.keys.size() >= 2) {
		const int first = p.keys.front().tick, last = p.keys.back().tick;
		const double f = std::clamp((t - first) / std::max(1.0, (double)(last - first)), 0.0, 1.0) * 3.0;
		const int i = std::min(2, (int)f);
		const double u = f - i;
		const double* a = wp[i];
		const double* b = wp[i + 1];
		s.camX = (float)(a[0] + (b[0] - a[0]) * u);
		s.camY = (float)(a[1] + (b[1] - a[1]) * u);
		s.camZ = (float)(a[2] + (b[2] - a[2]) * u);
		s.camPitch = (float)(a[3] + (b[3] - a[3]) * u);
		s.camYaw = (float)(a[4] + (b[4] - a[4]) * u);
		s.camRoll = (float)(a[5] + (b[5] - a[5]) * u);
		// FOV and roll from the keys.
		size_t k = 0;
		while (k + 1 < p.keys.size() && (double)p.keys[k + 1].tick <= t) ++k;
		if (t <= p.keys.front().tick) { s.camFov = p.keys.front().fov; s.camRoll = p.keys.front().roll; }
		else if (k + 1 >= p.keys.size()) { s.camFov = p.keys.back().fov; s.camRoll = p.keys.back().roll; }
		else {
			const CameraPathModel::Key& ka = p.keys[k];
			const CameraPathModel::Key& kb = p.keys[k + 1];
			double uu = (t - ka.tick) / std::max(1.0, (double)(kb.tick - ka.tick));
			if (p.smooth) uu = uu * uu * (3.0 - 2.0 * uu);
			s.camFov = (float)(ka.fov + (kb.fov - ka.fov) * uu);
			s.camRoll = (float)(ka.roll + (kb.roll - ka.roll) * uu);
		}
	}
}

} // namespace

void InitDemo(Model& m) {
	DemoModel& d = m.demo;
	d = DemoModel();
	d.loaded = true;
	d.paused = true;
	d.map = "de_mirage";
	d.tickRate = kTickRate;
	d.timescale = 1.0;
	d.firstTick = 0;
	d.lastTick = (int)std::lround((36.0 * 60.0 + 9.0) * kTickRate); // 36:09

	// Round lengths in seconds. Round 8 runs 10:40 to 11:40 and holds the camera keys.
	static const int kLen[24] = { 88, 95, 82, 101, 90, 97, 87, 60, 92, 85, 98, 90, 94, 88, 96, 91, 89, 97, 93, 87, 95, 90, 92, 92 };
	double start = 0.0;
	for (int i = 0; i < 24; ++i) {
		DemoModel::Round r;
		r.number = i + 1;
		r.startTick = (int)std::lround(start * kTickRate);
		start += kLen[i];
		r.endTick = i == 23 ? d.lastTick : (int)std::lround(start * kTickRate) - 1;
		d.rounds.push_back(r);
	}
	// Round 8 is the one on the boards: its start is 10:40 (tick 40960) and it holds 41900..43100.
	d.players = { "poo", "Ryder", "Twisteez", "Gellyz", "JONA", "Wilford Brimley", "Mr M?", "Kaelen", "y@$h", "atlanta gaming" };

	g_seed = 12345u;
	for (const DemoModel::Round& r : d.rounds) {
		const int span = r.endTick - r.startTick;
		if (r.number == 8) {
			// The boards' nine kills of round 8, in seconds on the demo clock. poo (watched) gets three
			// and dies once; players 0-4 and 5-9 are the two teams.
			static const double ks[9] = { 652.05, 655.75, 656.2, 662.75, 667.0, 670.75, 675.0, 675.5, 682.25 };
			static const int killers[9] = { 0, 7, 0, 1, 9, 7, 0, 7, 4 };
			static const int victims[9] = { 5, 2, 6, 8, 3, 1, 9, 0, 7 };
			for (int i = 0; i < 9; ++i) {
				const int tick = (int)std::lround(ks[i] * kTickRate);
				AddKill(d, tick, d.players[(size_t)killers[i]], d.players[(size_t)victims[i]], kWeapons[(i + 2) % 10], i == 4 || i == 6);
			}
			AddEvent(d, d.rounds[7].startTick + (int)(span * 0.50), DemoModel::EventKind::BombPlant);
			AddEvent(d, r.endTick - 90, DemoModel::EventKind::RoundEnd);
			continue;
		}
		const int kills = 5 + (int)(Rand() % 5u);
		for (int i = 0; i < kills; ++i) {
			const int tick = r.startTick + (int)(span * (0.12 + 0.7 * ((double)(Rand() % 1000u) / 1000.0)));
			const bool hs = (Rand() % 4u) == 0u;
			const unsigned killer = Rand() % 10u;
			const unsigned victim = (killer < 5u ? 5u : 0u) + Rand() % 5u;
			AddKill(d, tick, d.players[killer], d.players[victim], kWeapons[Rand() % 10u], hs);
		}
		if (r.number % 3 == 0) {
			AddEvent(d, r.startTick + (int)(span * 0.55), DemoModel::EventKind::BombPlant);
			if (r.number % 2 == 0) AddEvent(d, r.startTick + (int)(span * 0.85), DemoModel::EventKind::BombDefuse);
			else AddEvent(d, r.startTick + (int)(span * 0.92), DemoModel::EventKind::BombExplode);
		}
		AddEvent(d, r.endTick - 90, DemoModel::EventKind::RoundEnd);
	}
	std::sort(d.events.begin(), d.events.end(), [](const DemoModel::Event& a, const DemoModel::Event& b) { return a.tick < b.tick; });

	d.spectated = "poo";
	d.view = DemoModel::View::Path;
	d.tick = 42821; // 11:09.08
	SetTick(m, 42821);
	g_tickFrac = 0.0;
}

bool SimulateDemo(Model& m, const std::string& line) {
	DemoModel& d = m.demo;
	const std::vector<std::string> w = Words(line);
	if (w.empty()) return false;

	auto num = [&](size_t i, double fallback) { return i < w.size() ? std::atof(w[i].c_str()) : fallback; };

	if (Is(w[0], "demo_pause")) { d.paused = true; return true; }
	if (Is(w[0], "demo_resume")) { d.paused = false; return true; }
	if (Is(w[0], "demo_togglepause")) { d.paused = !d.paused; return true; }
	if (Is(w[0], "demo_gototick")) {
		if (w.size() < 2) return true;
		bool relative = false, pause = false;
		for (size_t i = 2; i < w.size(); ++i) {
			if (Is(w[i], "relative")) relative = true;
			if (Is(w[i], "pause")) pause = true;
		}
		const int t = (int)std::lround(num(1, d.tick));
		SetTick(m, relative ? d.tick + t : t);
		if (pause) d.paused = true;
		return true;
	}
	if (Is(w[0], "demo_timescale")) { d.timescale = std::clamp(num(1, 1.0), 0.01, 16.0); return true; }

	if (!Is(w[0], "mirv_filmmaker") || w.size() < 2) return false;
	const std::string& sub = w[1];

	if (Is(sub, "timescale")) { d.timescale = std::clamp(num(2, 1.0), 0.01, 16.0); return true; }
	if (Is(sub, "skip")) {
		if (w.size() >= 3 && Is(w[2], "back")) SetTick(m, d.tick - (int)std::lround(kSkipSeconds * d.tickRate));
		else if (w.size() >= 3 && Is(w[2], "forward")) SetTick(m, d.tick + (int)std::lround(kSkipSeconds * d.tickRate));
		else return false;
		return true;
	}
	if (Is(sub, "scrub") && w.size() >= 3) {
		if (Is(w[2], "drag") || Is(w[2], "release")) {
			// The slider's value is a tick (release) or a tick fraction of the demo (drag).
			const double v = num(3, d.tick);
			SetTick(m, (int)std::lround(Is(w[2], "drag") && v >= 0.0 && v <= 1.0 ? d.firstTick + v * (d.lastTick - d.firstTick) : v));
			return true;
		}
		return false;
	}
	if (Is(sub, "camtl") && w.size() >= 4) {
		if (Is(w[2], "scrub")) { SetTick(m, (int)std::lround(num(3, d.tick))); return true; }
		if (Is(w[2], "scrubpreview")) {
			// Glides the camera only: the demo clock stays.
			return true;
		}
		if (Is(w[2], "playfrom")) {
			SetTick(m, (int)std::lround(num(3, d.tick)));
			m.path.playing = true;
			m.path.live = true;
			g_pathPlayStart = d.tick;
			return true;
		}
	}
	return false;
}

void Tick(Model& m, float dt) {
	DemoModel& d = m.demo;
	CameraPathModel& p = m.path;
	if (d.loaded && dt > 0.0f) {
		if (p.playing && !p.keys.empty()) {
			// The camera path plays from its first key to its last at demo speed, whatever the pause.
			if (d.tick < p.keys.front().tick || d.tick >= p.keys.back().tick) {
				SetTick(m, p.keys.front().tick);
				g_pathPlayStart = d.tick;
			}
			g_tickFrac += d.tickRate * d.timescale * dt;
			const int whole = (int)g_tickFrac;
			g_tickFrac -= whole;
			SetTick(m, d.tick + whole, true);
			if (d.tick >= p.keys.back().tick) { p.playing = false; p.live = false; }
		} else if (!d.paused) {
			g_tickFrac += d.tickRate * d.timescale * dt;
			const int whole = (int)g_tickFrac;
			g_tickFrac -= whole;
			const int before = d.tick;
			SetTick(m, d.tick + whole, true);
			if (d.tick >= d.lastTick && before < d.lastTick) d.paused = true;
		}
	}
	UpdateCamera(m);
	SyncTimeline(m);
	SyncSceneKeys(m);
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
