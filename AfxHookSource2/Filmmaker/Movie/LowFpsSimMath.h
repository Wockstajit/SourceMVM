#pragma once

// LOW FPS SIMULATION: how many physics steps CS2 runs per rendered frame, and when the hook may ask
// for more. Engine-free and header-only: Automation/tests/low-fps-sim-math-tests.cpp.
//
// CS2's client physics always steps 1/64 s per simulate, and by default the engine simulates the
// client once per rendered FRAME, however many 64 Hz ticks that frame covers. Above 64 fps that is
// one step per tick and right. Below it the ticks in between are never simulated, so ragdolls and
// physics props run at fps / 64 of real speed: 75 % at 48 fps, 37.5 % at 24.
// The engine's own switch for it is engine_allow_multiple_simulates_per_frame (see LowFpsSim.cpp).

#include <cmath>

namespace Filmmaker {
namespace LowFpsSimMath {

inline constexpr double kTickRate = 64.0;

// A larger jump of the client tick is a seek or another demo, not playback.
inline constexpr int kSeekTicks = 64;

// The most ticks one frame may simulate. CS2 clamps a frame to 0.1 s, 6.4 ticks at normal speed, so
// normal playback never gets here; fast-forward does, and simulating every tick of it would make each
// frame slower and the next one longer.
inline constexpr int kMaxTicksPerFrame = 8;

// Client ticks this frame advanced: 0 while paused, between ticks, or across a seek.
inline int TicksAdvanced(int previous, int now) {
	const long long d = (long long)now - (long long)previous;
	return d > 0 && d <= kSeekTicks ? (int)d : 0;
}

// Physics steps CS2 ran for those ticks.
inline int StepsRun(int ticks, bool simulateEveryTick) {
	if (ticks <= 0) return 0;
	return simulateEveryTick ? ticks : 1;
}

// How many steps the next frame that simulates will probably run, for features that set a ragdoll's
// velocity once per frame. Frames that ran no step say nothing. Exactly 1 at 64 fps and above.
struct StepRate {
	double mean = 1.0;
	void Add(int steps) {
		if (steps <= 0) return;
		const double s = steps < kMaxTicksPerFrame ? steps : kMaxTicksPerFrame;
		mean += (s - mean) * 0.25;
		if (std::fabs(mean - 1.0) < 0.02) mean = 1.0;
	}
	void Reset() { mean = 1.0; }
};

struct Conditions {
	bool enabled = true;      // the user's switch
	bool found = false;       // the engine convar exists
	bool demo = false;        // a demo is playing (or paused)
	bool privateMatch = false; // a match this PC hosts
	bool render = false;      // a render job or a recording runs
	bool fixedFrames = false; // host_framerate drives the frame time
	bool seeking = false;     // a seek or a timeline drag
	bool fastForward = false; // set faster than normal speed, or more ticks per frame than kMaxTicksPerFrame
};

enum class State { On, SwitchedOff, NoConvar, NoWorld, Render, FixedFrames, Seeking, FastForward };

inline State Decide(const Conditions& c) {
	if (!c.found) return State::NoConvar;
	if (!c.enabled) return State::SwitchedOff;
	if (!c.demo && !c.privateMatch) return State::NoWorld;
	if (c.render) return State::Render;
	if (c.fixedFrames) return State::FixedFrames;
	if (c.seeking) return State::Seeking;
	if (c.fastForward) return State::FastForward;
	return State::On;
}

inline const char* StateText(State s) {
	switch (s) {
	case State::On: return "on";
	case State::SwitchedOff: return "off (switched off)";
	case State::NoConvar: return "unavailable (engine convar missing)";
	case State::NoWorld: return "waiting (no demo or private match)";
	case State::Render: return "off while rendering";
	case State::FixedFrames: return "off while host_framerate is set";
	case State::Seeking: return "off while seeking";
	case State::FastForward: return "off while fast-forwarding";
	}
	return "?";
}

// One window of simulated time against wall time.
struct Window {
	int frames = 0;
	int ticks = 0; // client ticks played
	int steps = 0; // physics steps run
	double wall = 0;
	double Fps() const { return wall > 0 ? frames / wall : 0.0; }
	// Physics speed against the demo's own: 1 = right, below 1 = ragdolls in slow motion.
	double PhysicsSpeed() const { return ticks > 0 ? (double)steps / ticks : 1.0; }
	// Seconds simulated per wall second. 1 at normal speed when the PC keeps up.
	double PhysicsPerWall() const { return wall > 0 ? steps / kTickRate / wall : 0.0; }
	double DemoPerWall() const { return wall > 0 ? ticks / kTickRate / wall : 0.0; }
};

} // namespace LowFpsSimMath
} // namespace Filmmaker
