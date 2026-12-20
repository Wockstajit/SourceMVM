// CS2's answers to the live demo scrub (DemoScrub.cpp, the rules shared with CS:S): the demo clock
// from the client's curtime, the commands through the engine's client command, the user's speed from
// DemoTimescale, keyframed copies for fast restores, and the viewport scaler's preview hold.

#include "DemoScrubHost.h"

#include "DemoScrubMath.h"  // kScrubTickRate
#include "DemoTimescale.h"
#include "TimelinePlayhead.h" // ScrubHost_EndPlayheadScrub
#include "../Demo/DemoHeaderReader.h"
#include "../Demo/PlayingDemoPath.h"
#include "../Demo/DemoProjectStoreMath.h" // IsKeyframedCopyFileName: either slot of a keyframed copy
#include "../AltEnvironment/AltEnvironment.h" // IsKeyframedCopy
#include "../Render/RenderCommand.h" // Render_IsJobActive: a render job owns the demo clock
#include "../../ViewportScaler.h"     // AfxViewportScaler::SetHoldPreview: no raw restore on screen

#include "../../MirvTime.h"

#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <cmath>
#include <cstdio>
#include <string>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

// A CS:GO-port demo plays in this far ahead of a released scrub, so its entities settle.
constexpr int kCsgoPortPlayInTicks = 64;

void Cmd(const char* c) {
	if (g_pEngineToClient) g_pEngineToClient->ExecuteClientCmd(0, c, true);
}

} // namespace

// The world's demo time in ticks, FRACTIONAL. A paused demo can rest between two ticks
// (DemoScrubMath.h) and a slow drag has to see that. The shared fractional clock reads it from the
// client clock (Filmmaker/Movie/DemoClockMath.h).
bool ScrubHost_DemoState(int& tick, double& now, bool& paused) {
	tick = 0; now = 0.0; paused = true;
	if (!g_pEngineToClient) return false;
	auto* demo = g_pEngineToClient->GetDemoFile();
	if (!demo || !(demo->IsPlayingDemo() || demo->IsDemoPaused())) return false;
	paused = demo->IsDemoPaused();
	if (!g_MirvTime.GetCurrentDemoTick(tick)) return false;
	if (!g_MirvTime.GetFractionalDemoTick(now)) return false;
	// Right after a seek the client clock can still read where the world was before it: the log of
	// 2026-12-07 shows tick 99078 with the clock at 99089.344 for 2.5 minutes. Judged by the clock,
	// every landing looked past the goal (99086) and the scrub sought back to 99078 again, thousands
	// of times: playback kept jumping back to the clicked tick. A clock more than two ticks off the
	// tick is stale; the tick is the truth then.
	if (std::fabs(now - (double)tick) > 2.0) now = (double)tick;
	return true;
}

// The shared fractional clock keeps its own offset, so CS2 has nothing to reset per scrub.
void ScrubHost_BeginScrub() {}

bool ScrubHost_FastRestores() {
	const std::wstring file = ResolvePlayingDemoPath();
	const size_t slash = file.find_last_of(L"\\/");
	return IsKeyframedCopyFileName(slash == std::wstring::npos ? file : file.substr(slash + 1))
		|| AltEnvironment::IsKeyframedCopy(file); // the other-map copy of a keyframed copy keeps its keyframes
}

int ScrubHost_SeekLandsPast() { return 1; }

int ScrubHost_ReleaseLeadTicks() {
	const std::wstring file = ResolvePlayingDemoPath();
	return !file.empty() && ReadDemoHeader(file).isCsgoPort ? kCsgoPortPlayInTicks : kScrubSettleLeadTicks;
}

bool ScrubHost_RenderActive() { return Render_IsJobActive(); }

void ScrubHost_RestoreUserTimescale() { DemoTimescale_Set(DemoTimescale_Get()); }

double ScrubHost_UserTimescale() { return DemoTimescale_Get(); }

void ScrubHost_Pause() { Cmd("demo_pause"); }

void ScrubHost_Resume() { Cmd("demo_resume"); }

void ScrubHost_Play(double timescale, bool resume) {
	char c[96];
	if (resume) _snprintf_s(c, sizeof(c), _TRUNCATE, "demo_timescale %.4f;demo_resume", timescale);
	else _snprintf_s(c, sizeof(c), _TRUNCATE, "demo_timescale %.4f", timescale);
	Cmd(c);
}

void ScrubHost_Step(int ticks, double timescale, int) {
	char c[96];
	_snprintf_s(c, sizeof(c), _TRUNCATE, "demo_timescale %.3f;demo_step_tick %d", timescale, ticks);
	Cmd(c);
}

void ScrubHost_Seek(int tick) {
	char c[64];
	_snprintf_s(c, sizeof(c), _TRUNCATE, "demo_gototick %d", tick);
	Cmd(c);
}

double ScrubHost_FrameSeconds() { return (double)g_MirvTime.absoluteframetime_get(); }

void ScrubHost_HoldPreview(bool hold) { AfxViewportScaler::SetHoldPreview(hold); }

void ScrubHost_EndPlayheadScrub() {
	if (TimelinePlayhead_Scrubbing()) TimelinePlayhead_EndScrub();
}

std::string ScrubHost_ClockText() {
	int tick = 0;
	g_MirvTime.GetCurrentDemoTick(tick);
	char c[160];
	_snprintf_s(c, sizeof(c), _TRUNCATE, "tick=%d interp=%.4f curtime=%.5f curtime*64=%.4f", tick,
		g_MirvTime.interpolation_amount_get(), g_MirvTime.curtime_get(), g_MirvTime.curtime_get() * kScrubTickRate);
	return c;
}

} // namespace Filmmaker
