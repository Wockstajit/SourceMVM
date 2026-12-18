#pragma once

// Shared capture-rate clamp for CS2 and Deadlock render jobs, and the demo position a CS2
// Camera Path render evaluates its camera at.
//
// Locked recording semantics:
//   * `fps` is both OUTPUT / mux FPS and the demo sampling rate (`host_framerate`).
//   * Choosing FPS and starting a take is enough — the timeline speed dial is NOT part of
//     render math. During the job, `demo_timescale` is forced to 1 so preview dial speed
//     cannot stretch or compress the capture clock.
//   * Watching the file at 1x plays real-time motion at the chosen frame density (high FPS
//     = more samples per demo-second for smooth scrub / high-fps playback).
//
// Engine-free; unit-tested in Automation/tests/render-capture-math-tests.cpp.

#include <cmath>

namespace Filmmaker {

inline int RenderCaptureFps(int fps) {
	if (fps < 1) return 1;
	if (fps > 1000000) return 1000000;
	return fps;
}

// WHERE THE CAMERA IS EVALUATED IN A CAMERA PATH RENDER. The camera has to sit at the moment the
// world in the same frame is drawn at: the fractional demo clock (DemoClockMath.h), the one the
// engine interpolates players with and live path playback follows.
//
// It used to be the range start plus the recorder's frame count times the ticks per frame. That
// is the wrong clock twice over, measured 2026-12-06 (40 engine frames at 60 fps, 40550..40590):
//   * the recorder counts a frame when the render thread prepares it. On two of the 40 frames the
//     count had not moved yet when the main thread read it, so the plan held still for a frame
//     while the demo moved on, and the camera fell another 1.07 ticks behind each time;
//   * the recorder kept 38 of those 40 frames, so a count of recorded frames is not the demo time
//     of the frame being drawn even when it is read on time.
// The frame count stays only as the fallback for a frame where the demo clock is not known.
struct RenderCaptureClock {
	int startTick = 0;           // the range start (the held first frame)
	double ticksPerFrame = 1.0;  // tick rate / capture fps
};

inline double RenderCaptureCameraTick(const RenderCaptureClock& clock, bool haveDemoClock,
	double demoClockTick, int framesRecorded) {
	if (haveDemoClock && std::isfinite(demoClockTick))
		return demoClockTick;
	return (double)clock.startTick + (double)framesRecorded * clock.ticksPerFrame;
}

// The whole tick a frames.csv row reports for a frame drawn at `cameraTick`: the tick that frame
// is in, not the engine's whole tick, which may already be a frame ahead. The tolerance keeps a
// clock that reads a hair under a whole tick (40550.9999997) on that tick.
inline int RenderCaptureRowTick(double cameraTick) {
	return (int)std::floor(cameraTick + 1e-6);
}

} // namespace Filmmaker
