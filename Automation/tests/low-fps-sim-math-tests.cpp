// Low FPS simulation (LowFpsSimMath.h) and the ragdoll features that rely on it.

#include "../../AfxHookSource2/Filmmaker/Movie/LowFpsSimMath.h"
#include "../../AfxHookSource2/Filmmaker/Movie/DeathAnimationsMath.h"
#include "../../AfxHookSource2/Filmmaker/Movie/RagdollWeaponMath.h"

#include <cmath>
#include <cstdio>

using namespace Filmmaker;
using namespace Filmmaker::LowFpsSimMath;

static int g_failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++g_failures; } } while (0)

static bool Near(double a, double b, double eps = 1e-3) { return std::fabs(a - b) <= eps; }

// Ten seconds of playback at `fps`, as the hook sees it.
static Window Play(double fps, bool everyTick, StepRate* rate = nullptr) {
	Window w;
	int tick = 1000, last = 1000;
	const int frames = (int)(fps * 10);
	for (int f = 1; f <= frames; ++f) {
		tick = 1000 + (int)std::floor(f / fps * kTickRate + 1e-9);
		const int ticks = TicksAdvanced(last, tick);
		last = tick;
		const int steps = StepsRun(ticks, everyTick);
		if (rate) rate->Add(steps);
		++w.frames; w.ticks += ticks; w.steps += steps;
	}
	w.wall = frames / fps;
	return w;
}

static void TestTicks() {
	CHECK(TicksAdvanced(100, 100) == 0); // paused, or between ticks
	CHECK(TicksAdvanced(100, 103) == 3);
	CHECK(TicksAdvanced(100, 50) == 0);      // seek back
	CHECK(TicksAdvanced(100, 5000) == 0);    // seek ahead
	CHECK(TicksAdvanced(-2147483647, 2147483647) == 0);
	CHECK(StepsRun(0, true) == 0 && StepsRun(3, false) == 1 && StepsRun(3, true) == 3);
}

static void TestSpeed() {
	// CS2 as shipped: physics runs at fps / 64 below 64 fps and at full speed above.
	CHECK(Near(Play(240, false).PhysicsSpeed(), 1.0));
	CHECK(Near(Play(64, false).PhysicsSpeed(), 1.0));
	CHECK(Near(Play(48, false).PhysicsSpeed(), 0.75, 0.01));
	CHECK(Near(Play(32, false).PhysicsSpeed(), 0.5, 0.01));
	CHECK(Near(Play(24, false).PhysicsSpeed(), 0.375, 0.01));
	CHECK(Near(Play(15, false).PhysicsPerWall(), 15.0 / 64, 0.01));
	// Every tick simulated: real speed at any frame rate.
	for (double fps : { 12.0, 15.0, 24.0, 40.0, 60.0, 64.0, 144.0, 300.0 }) {
		const Window w = Play(fps, true);
		CHECK(Near(w.PhysicsSpeed(), 1.0) && Near(w.PhysicsPerWall(), 1.0, 0.01) && Near(w.Fps(), fps, 0.5));
	}
}

static void TestStepRate() {
	// 64 fps and above: exactly one, so nothing that uses it changes there.
	StepRate high; Play(240, true, &high); CHECK(high.mean == 1.0);
	StepRate exact; Play(64, true, &exact); CHECK(exact.mean == 1.0);
	// One step per frame, whatever the frame rate, when CS2 simulates once per frame (renders).
	StepRate once; Play(24, false, &once); CHECK(once.mean == 1.0);
	StepRate low; Play(24, true, &low); CHECK(Near(low.mean, 64.0 / 24, 0.35));
	// A single hitch is forgotten.
	StepRate hitch; hitch.Add(6);
	CHECK(hitch.mean > 1.5);
	for (int i = 0; i < 30; ++i) hitch.Add(1);
	CHECK(hitch.mean == 1.0);
	StepRate big; for (int i = 0; i < 100; ++i) big.Add(60);
	CHECK(big.mean <= kMaxTicksPerFrame);
}

static void TestDecide() {
	Conditions c;
	CHECK(Decide(c) == State::NoConvar);
	c.found = true;
	CHECK(Decide(c) == State::NoWorld);
	c.demo = true;
	CHECK(Decide(c) == State::On);
	c.demo = false; c.privateMatch = true;
	CHECK(Decide(c) == State::On);
	Conditions r = c; r.render = true; CHECK(Decide(r) == State::Render);
	r = c; r.fixedFrames = true; CHECK(Decide(r) == State::FixedFrames);
	r = c; r.seeking = true; CHECK(Decide(r) == State::Seeking);
	r = c; r.fastForward = true; CHECK(Decide(r) == State::FastForward);
	r = c; r.enabled = false; CHECK(Decide(r) == State::SwitchedOff);
}

// A body following a clip that moves at `speed`, one velocity write per frame of `steps` physics steps.
// Returns the largest distance from the clip after the first second.
static double FollowError(int steps, double span, double speed) {
	using namespace DeathAnimationsMath;
	double x = 0, t = 0, worst = 0;
	for (int f = 0; f < 200; ++f) {
		Pose actual, now, next;
		actual.p[0] = float(x);
		now.p[0] = float(speed * t);
		next.p[0] = float(speed * (t + span));
		float lin[3], ang[3];
		TrackVelocity(actual, now, next, span, 6000, 15000, lin, ang);
		x += lin[0] * steps * kPhysicsStep;
		t += steps * kPhysicsStep;
		if (t > 1.0) worst = (std::max)(worst, std::fabs(x - speed * t));
	}
	return worst;
}

static void TestDrive() {
	using namespace DeathAnimationsMath;
	CHECK(DriveSpan(1.0) == kPhysicsStep && DriveSpan(0.0) == kPhysicsStep && Near(DriveSpan(3.0), 3.0 / 64, 1e-9));
	// The clip is followed at 64, 21 and 10 fps when the drive aims across the frame's own steps.
	for (int steps : { 1, 3, 6 }) CHECK(FollowError(steps, DriveSpan(steps), 100.0) < 0.05);
	// Off the pose, aiming across one step while six run overshoots; across all six it settles.
	const auto settle = [](int steps, double span) {
		double x = -4.0, over = 0;
		for (int f = 0; f < 40; ++f) {
			Pose actual, still;
			actual.p[0] = float(x);
			float lin[3], ang[3];
			TrackVelocity(actual, still, still, span, 6000, 15000, lin, ang);
			x += lin[0] * steps * kPhysicsStep;
			over = (std::max)(over, x);
		}
		return over;
	};
	CHECK(settle(6, kPhysicsStep) > 0.5);
	CHECK(settle(6, DriveSpan(6)) < 0.01 && settle(1, DriveSpan(1)) < 0.01);

	// The contact check. One step per frame: as before (velocity drive one step, placed bodies dt).
	CHECK(MovedSeconds(true, 0.004, 1) == kPhysicsStep && MovedSeconds(true, 0.004, 0) == kPhysicsStep);
	CHECK(MovedSeconds(false, 0.004, 0) == 0.004 && MovedSeconds(false, 0.004, 1) == 0.004);
	// Low fps: the steps that ran, not the frame time and not one step.
	CHECK(Near(MovedSeconds(true, 0.0417, 3), 3.0 / 64, 1e-9) && Near(MovedSeconds(false, 0.0417, 3), 3.0 / 64, 1e-9));
	CHECK(MovedSeconds(false, 0.0417, 1) == kPhysicsStep); // CS2 simulating once per frame
}

// Shots fired in one second of a dead player's burst at `fps`.
static int Shots(double fps, double cycle) {
	double due = 0;
	int shots = 0;
	for (int f = 0; f < (int)fps; ++f) {
		const double now = f / fps;
		if (!RagdollWeaponShotDue(now, 10.0, (unsigned)shots, now, due)) continue;
		++shots;
		due = RagdollWeaponNextShot(now, due, cycle, shots == 1);
		CHECK(due > now); // the late and post passes of one frame cannot both fire
	}
	return shots;
}

static void TestFireRate() {
	// An AK's 0.1 s cycle: ten a second at any frame rate that can show them.
	CHECK(Shots(240, 0.1) == 10);
	for (double fps : { 24.0, 32.0, 48.0, 60.0 }) CHECK(std::abs(Shots(fps, 0.1) - 10) <= 1);
	// Slower frames than the cycle: one shot per frame, no burst to catch up.
	CHECK(Shots(8, 0.1) == 8);
	CHECK(RagdollWeaponNextShot(5.0, 1.0, 0.1, false) == 5.1);
	CHECK(RagdollWeaponNextShot(5.03, 5.0, 0.1, true) == 5.13);
}

// A dropped gun that met the floor or a wall.
static void TestGunBounce() {
	const float floor[3] = { 0, 0, 1 }, surface[3] = { 10, 20, 64 };
	const float under[3] = { 50, -30, 59 }, above[3] = { 0, 0, 66 };
	CHECK(Near(RagdollWeaponDepth(surface, floor, under), 5));
	CHECK(Near(RagdollWeaponDepth(surface, floor, above), -2));

	float fast[3] = { 100, 0, -400 };
	RagdollWeaponBounce(fast, floor, 0.35f, 70);
	CHECK(Near(fast[0], 100) && Near(fast[2], 140, 0.01)); // slides on, and comes back up
	float still[3] = { 0, 0, 0 };
	RagdollWeaponBounce(still, floor, 0.35f, 70);
	CHECK(Near(still[2], 70)); // held inside the floor: still hops out
	float leaving[3] = { 5, 0, 200 };
	RagdollWeaponBounce(leaving, floor, 0.35f, 70);
	CHECK(Near(leaving[0], 5) && Near(leaving[2], 200));

	const float wall[3] = { -0.6f, 0.8f, 0 };
	float across[3] = { 300, 0, -50 };
	RagdollWeaponBounce(across, wall, 0.35f, 70);
	CHECK(Near(across[0] * wall[0] + across[1] * wall[1], 70, 0.01)); // 180 in, 63 back: the minimum
	CHECK(Near(across[2], -50)); // keeps falling along the wall
}

int main() {
	TestGunBounce();
	TestTicks();
	TestSpeed();
	TestStepRate();
	TestDecide();
	TestDrive();
	TestFireRate();
	if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
	std::printf("LowFpsSimMathTests passed\n");
	return 0;
}
