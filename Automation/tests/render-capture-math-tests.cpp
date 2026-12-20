#include "../../AfxHookSource2/Filmmaker/Render/RenderCaptureMath.h"

#include <cmath>
#include <iostream>
#include <vector>

using namespace Filmmaker;

namespace {

int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { std::cerr << "FAILED line " << __LINE__ << ": " #cond "\n"; ++g_failed; } } while (0)

constexpr double kTicksPerFrame = 64.0 / 60.0; // 64-tick demo captured at 60 fps
constexpr int kStart = 40550;

// One engine frame of a capture, as measured on 2026-12-06: the demo clock the frame is drawn at,
// and whether the recorder had counted the frame when the main thread asked (it had not on two of
// the 40 frames, and it never counted them).
struct EngineFrame {
	double demoClock;
	bool counted;
};

std::vector<EngineFrame> MeasuredCapture() {
	std::vector<EngineFrame> frames;
	for (int i = 0; i < 40; ++i) {
		EngineFrame f;
		f.demoClock = kStart + i * kTicksPerFrame;
		f.counted = i != 6 && i != 9;
		frames.push_back(f);
	}
	return frames;
}

// The camera of every recorded frame sits at the demo clock that frame is drawn at, through the
// frames the recorder did not count. The old frame-count clock fell 1.07 ticks further behind at
// each of them.
void TestCameraFollowsTheDrawnClockThroughUncountedFrames() {
	RenderCaptureClock clock;
	clock.startTick = kStart;
	clock.ticksPerFrame = kTicksPerFrame;
	int recorded = 0;
	double oldLag = 0.0;
	for (const EngineFrame& f : MeasuredCapture()) {
		const double camera = RenderCaptureCameraTick(clock, true, f.demoClock, recorded);
		if (!f.counted) continue;
		CHECK(std::fabs(camera - f.demoClock) < 1e-9);
		oldLag = f.demoClock - (kStart + recorded * kTicksPerFrame);
		++recorded;
	}
	CHECK(recorded == 38);
	// The last recorded frame: the frame-count clock put the camera two frames behind the world.
	CHECK(std::fabs(oldLag - 2.0 * kTicksPerFrame) < 1e-9);
}

// Until the demo clock is known, the frame count is the only position there is.
void TestFallsBackToTheFrameCountWithoutADemoClock() {
	RenderCaptureClock clock;
	clock.startTick = kStart;
	clock.ticksPerFrame = kTicksPerFrame;
	CHECK(std::fabs(RenderCaptureCameraTick(clock, false, 99999.0, 0) - kStart) < 1e-9);
	CHECK(std::fabs(RenderCaptureCameraTick(clock, false, 99999.0, 30) - (kStart + 32.0)) < 1e-9);
	CHECK(std::fabs(RenderCaptureCameraTick(clock, true, NAN, 30) - (kStart + 32.0)) < 1e-9);
}

// A frames.csv row reports the tick its frame is in. The engine's own whole tick ran up to a frame
// ahead (40553 on a frame drawn at 40552.13), so the row is taken from the camera clock.
void TestRowTickIsTheTickTheFrameIsIn() {
	CHECK(RenderCaptureRowTick(40552.133) == 40552);
	CHECK(RenderCaptureRowTick(40550.0) == 40550);
	CHECK(RenderCaptureRowTick(40550.9999997) == 40551);
	CHECK(RenderCaptureRowTick(40550.99) == 40550);
}

} // namespace

int main() {
	TestCameraFollowsTheDrawnClockThroughUncountedFrames();
	TestFallsBackToTheFrameCountWithoutADemoClock();
	TestRowTickIsTheTickTheFrameIsIn();
	if (g_failed) {
		std::cerr << g_failed << " check(s) failed\n";
		return 1;
	}
	std::cout << "render capture math: all checks passed\n";
	return 0;
}
