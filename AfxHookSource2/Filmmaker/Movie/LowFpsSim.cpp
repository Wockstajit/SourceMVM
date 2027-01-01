#include "LowFpsSim.h"

#include "LowFpsSimMath.h"
#include "DemoScrub.h"     // seek / drag state
#include "DemoTimescale.h" // DemoTimescale_Get
#include "../Debug/MvmDebugLog.h"
#include "../Platform/CvarUtil.h"
#include "../Render/RenderCommand.h" // Render_IsJobActive
#include "../Takes/Takes.h"          // PrivateMatch
#include "../../MirvTime.h"
#include "../../RenderSystemDX11Hooks.h" // AfxStreams_IsRcording
#include "../../WrpConsole.h"
#include "../../../Shared/AfxConsole.h"
#include "../../../Shared/binutils.h"

// SourceSdkShared.h must precede cdll_int.h (see RagdollPhysics.cpp).
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../../../Deps/release/Detours/src/detours.h"

#include <atomic>
#include <cstring>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {
namespace {

using namespace LowFpsSimMath;

// Read by the engine's tick loop (CLoopTypeClientServer::Update) on every tick, straight from the
// value byte: off, it skips the client simulate events of every tick but the frame's last.
constexpr const char* kConvar = "engine_allow_multiple_simulates_per_frame";

bool g_enabled = true;
SOURCESDK::CS2::Cvar_s* g_cvar = nullptr;
SOURCESDK::CS2::Cvar_s* g_hostFramerate = nullptr;
unsigned long long g_nextLookupMs = 0;
bool g_holding = false;   // the convar is on because this module set it
State g_state = State::NoConvar;

int g_lastTick = 0;
bool g_haveTick = false;
int g_stepsThisFrame = 0;
StepRate g_rate;
unsigned long long g_fastUntilMs = 0; // hold off after a frame of more than kMaxTicksPerFrame ticks

// The probe's window (one second of wall time) and the last finished one, for health.
Window g_window, g_last;
double g_windowStart = 0;
float g_windowCurtime = 0;
double g_windowDemoTime = 0;

// Independent count of CS2's physics steps, for the probe only: a detour that counts
// CPhysicsGameSystem::OnSimulate(bool first, bool last), installed the first time the debug log runs in
// a demo or private match. Without the log nothing is hooked. Found 2026-12-26 from the function's own
// profile name; the pattern matched once in client.dll.
typedef void(__fastcall* OnSimulate_t)(void* self, bool first, bool last);
const char* const kOnSimulatePattern =
	"44 88 44 24 18 88 54 24 10 48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41 57 "
	"48 8D AC 24 ?? ?? ?? ?? 48 81 EC ?? ?? ?? ?? 48 8D 05";
OnSimulate_t g_origOnSimulate = nullptr;
bool g_hookTried = false, g_hooked = false;
std::atomic<int> g_measuredSteps{ 0 };

void __fastcall Hook_OnSimulate(void* self, bool first, bool last) {
	g_measuredSteps.fetch_add(1, std::memory_order_relaxed);
	g_origOnSimulate(self, first, last);
}

void InstallStepCounter() {
	if (g_hookTried) return;
	HMODULE client = GetModuleHandleA("client.dll");
	if (!client) return;
	g_hookTried = true;
	using namespace Afx::BinUtils;
	ImageSectionsReader sections(client);
	if (sections.Eof()) return;
	const MemRange text = sections.GetMemRange();
	const MemRange hit = FindPatternString(text, kOnSimulatePattern);
	if (hit.IsEmpty() || !FindPatternString(MemRange(hit.Start + 1, text.End), kOnSimulatePattern).IsEmpty()) {
		MvmDebugLog_LinefAlways("lowfps", "physics step counter: pattern %s, measured= stays -1",
			hit.IsEmpty() ? "NOT FOUND" : "matched more than once");
		return;
	}
	g_origOnSimulate = (OnSimulate_t)hit.Start;
	DetourTransactionBegin();
	DetourUpdateThread(GetCurrentThread());
	DetourAttach(&(PVOID&)g_origOnSimulate, Hook_OnSimulate);
	g_hooked = NO_ERROR == DetourTransactionCommit();
	MvmDebugLog_LinefAlways("lowfps", "physics step counter %s at client+0x%llx", g_hooked ? "installed" : "DETOUR FAILED",
		(unsigned long long)(hit.Start - (size_t)client));
}

double WallSeconds() {
	static LARGE_INTEGER s_freq = {};
	if (!s_freq.QuadPart) QueryPerformanceFrequency(&s_freq);
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	return (double)now.QuadPart / (double)s_freq.QuadPart;
}

bool WriteConvar(SOURCESDK::CS2::Cvar_s* cvar, bool on) {
	__try {
		if (cvar->m_eVarType != SOURCESDK::CS2::EConVarType_Bool) return false;
		cvar->m_Value.m_bValue = on;
		return true;
	} __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void ResolveConvars() {
	if (g_cvar && g_hostFramerate) return;
	const unsigned long long now = GetTickCount64();
	if (now < g_nextLookupMs) return;
	g_nextLookupMs = now + 2000;
	if (!g_cvar) g_cvar = FindCvar(kConvar);
	if (!g_hostFramerate) g_hostFramerate = FindCvar("host_framerate");
}

bool PlayingDemo() {
	if (!g_pEngineToClient) return false;
	auto* demo = g_pEngineToClient->GetDemoFile();
	return demo && (demo->IsPlayingDemo() || demo->IsDemoPaused());
}

State ReadState() {
	Conditions c;
	c.enabled = g_enabled;
	bool value = false;
	c.found = TryReadCvarBool(g_cvar, &value);
	c.demo = PlayingDemo();
	c.privateMatch = !c.demo && Takes::PrivateMatch();
	c.render = Render_IsJobActive() || AfxStreams_IsRcording();
	bool fixedFrames = false;
	c.fixedFrames = TryReadCvarBool(g_hostFramerate, &fixedFrames) && fixedFrames;
	c.seeking = c.demo && (DemoScrub_SeekInFlight() || DemoScrub_Active());
	c.fastForward = (c.demo && DemoTimescale_Get() > 1.01f) || GetTickCount64() < g_fastUntilMs;
	return Decide(c);
}

void Apply(State state) {
	const bool want = state == State::On;
	if (state != g_state) {
		MvmDebugLog_Linef("lowfps", "%s -> %s", StateText(g_state), StateText(state));
		g_state = state;
	}
	bool value = false;
	if (!TryReadCvarBool(g_cvar, &value)) return;
	if (want && !value) {
		if (WriteConvar(g_cvar, true)) g_holding = true;
	} else if (!want && g_holding) {
		WriteConvar(g_cvar, false); // CS2's default, and what it read before this module set it
		g_holding = false;
	}
}

void Probe(int ticks, int steps, bool everyTick) {
	const double now = WallSeconds();
	double demoTime = 0;
	g_MirvTime.GetFractionalDemoTime(demoTime);
	const float curtime = g_MirvTime.curtime_get();
	++g_window.frames;
	g_window.ticks += ticks;
	g_window.steps += steps;
	g_window.wall = now - g_windowStart;
	if (g_window.wall < 1.0) return;
	const int measured = g_measuredSteps.exchange(0, std::memory_order_relaxed);
	if (g_window.wall < 5.0 && g_window.ticks > 0) {
		g_last = g_window;
		if (MvmDebugLog_Active())
			MvmDebugLog_Linef("lowfps.sim",
				"fps=%.1f wall=%.3fs curtime=%.3fs demo=%.3fs ticks=%d steps=%d measured=%d perWall=%.3f speed=%.3f measuredSpeed=%.3f everyTick=%d stepsPerFrame=%.2f timescale=%.3g state=%s",
				g_window.Fps(), g_window.wall, curtime - g_windowCurtime, demoTime - g_windowDemoTime,
				g_window.ticks, g_window.steps, g_hooked ? measured : -1, g_window.PhysicsPerWall(), g_window.PhysicsSpeed(),
				g_hooked ? (double)measured / g_window.ticks : -1.0, everyTick ? 1 : 0, g_rate.mean,
				DemoTimescale_Get(), StateText(g_state));
	}
	g_window = Window{};
	g_windowStart = now;
	g_windowCurtime = curtime;
	g_windowDemoTime = demoTime;
}

} // namespace

void LowFpsSim_RunFrame() {
	ResolveConvars();

	// What CS2 did for the frame being drawn: the ticks it covered, under the value it read.
	const int tick = g_MirvTime.tickcount_get();
	const int ticks = g_haveTick ? TicksAdvanced(g_lastTick, tick) : 0;
	g_lastTick = tick;
	g_haveTick = true;
	bool everyTick = false;
	TryReadCvarBool(g_cvar, &everyTick);
	g_stepsThisFrame = StepsRun(ticks, everyTick);
	g_rate.Add(g_stepsThisFrame);
	if (ticks > kMaxTicksPerFrame) g_fastUntilMs = GetTickCount64() + 500;

	const State state = ReadState();
	if (state == State::NoWorld) g_rate.Reset();
	else if (MvmDebugLog_Active()) InstallStepCounter();
	Apply(state);
	Probe(ticks, g_stepsThisFrame, everyTick);
}

int LowFpsSim_StepsThisFrame() { return g_stepsThisFrame; }
double LowFpsSim_StepsPerFrame() { return g_rate.mean; }

void LowFpsSim_PrintHealth() {
	advancedfx::Message("  low fps simulation           : %s; last second %.0f fps, physics at %.0f%% of demo speed (%d steps for %d ticks)\n",
		StateText(g_state), g_last.Fps(), g_last.PhysicsSpeed() * 100.0, g_last.steps, g_last.ticks);
}

void LowFpsSim_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* sub = argc >= 3 ? args->ArgV(2) : "status";
	if (0 == _stricmp(sub, "on") || 0 == _stricmp(sub, "off")) {
		g_enabled = 0 == _stricmp(sub, "on");
		advancedfx::Message("%s lowfps: %s.\n", cmd, g_enabled ? "on" : "off");
		return;
	}
	LowFpsSim_PrintHealth();
	advancedfx::Message("%s lowfps on|off - keep ragdolls and physics props at real speed below 64 fps (default on).\n"
		"  Off during renders, host_framerate, seeks and fast-forward. mvm_debug logs lowfps.sim once a second.\n", cmd);
}

} // namespace Filmmaker
