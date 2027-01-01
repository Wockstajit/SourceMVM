#pragma once

// Low FPS simulation: ragdolls and physics props at real speed below 64 fps.
//
// CS2 simulates the client once per rendered frame and each simulate steps physics 1/64 s, so below
// 64 fps they fall in slow motion. This holds the engine's own switch
// (engine_allow_multiple_simulates_per_frame, default off) on during demo playback and in matches this
// PC hosts, and gives the engine its value back while a render, host_framerate, a seek or fast-forward
// runs. Docs/effects/ragdoll-physics.md has the numbers. Default on.
//
// Main thread only.

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

// Once per rendered frame, before the features that move ragdoll bodies.
void LowFpsSim_RunFrame();

// Physics steps CS2 ran since the last rendered frame (0 between ticks or while paused).
int LowFpsSim_StepsThisFrame();
// Steps the next simulating frame is expected to run: exactly 1 at 64 fps and above. A velocity set
// once per frame stands for this many steps.
double LowFpsSim_StepsPerFrame();

void LowFpsSim_PrintHealth();
// mirv_filmmaker lowfps [on|off|status]
void LowFpsSim_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

} // namespace Filmmaker
