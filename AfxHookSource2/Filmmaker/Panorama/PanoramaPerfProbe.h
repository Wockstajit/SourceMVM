#pragma once

// MAIN-THREAD UI AND BACKEND COST PROBE.
//
// "The FPS halves while the editor UI is open" is a claim about main-thread time, and a netcon
// reply cannot show it: the cost is spread over every frame and lives in whichever of the eight
// Panorama HUD pumps or backend systems is doing the most work. This measures them.
//
//   mvm_debug start                -> the probe arms with the log
//   mvm_debug perf on|off         -> arm it without the full debug log
//
// Every slot is a named accumulator. PanoramaPerf_Scope adds its own lifetime to one; once per
// kWindow main-thread frames PanoramaPerf_EndFrame() emits ONE line with the frame interval and
// every slot that cost anything, then clears. Nothing is measured while the probe is disarmed --
// Active() is a relaxed bool load and the scopes early-out on it, so leaving the calls in costs
// a predictable-branch per pump.
//
// Frame interval is measured HERE, on the main thread, between successive EndFrame calls. That is
// the number the user sees as FPS (CS2's main thread gates presentation), so a regression that
// shows up in the interval but in no slot means the cost is on the render thread or inside
// Panorama's own layout/paint -- which is itself a useful answer.

#include <atomic>
#include <cstdint>

namespace Filmmaker {

// Relaxed atomic fast-path gates so disarmed scopes, EndFrame, and render-thread presentation
// hooks cost zero out-of-line calls and zero QPC reads.
extern std::atomic<bool> g_panoramaPerfEnabled;
extern std::atomic<long long> g_panoramaPerfPendingParamNs;

// High-resolution monotonic timestamp in nanoseconds (QPC-backed).
long long PanoramaPerf_NowNs();

// Arm/disarm. `mvm_debug start` arms automatically; this is the explicit switch.
void PanoramaPerf_SetEnabled(bool enable);
inline bool PanoramaPerf_Enabled() { return g_panoramaPerfEnabled.load(std::memory_order_relaxed); }

// True while measurements should be taken (armed AND a sink exists).
inline bool PanoramaPerf_Active() { return g_panoramaPerfEnabled.load(std::memory_order_relaxed); }

// Configure the averaging window length in frames (clamped to [1, 600]; <= 0 resets to 120).
void PanoramaPerf_SetWindow(int frames);
int PanoramaPerf_Window();

// Adds `ns` to the named slot. `name` must be a string literal (stored by pointer).
// Dotted names (e.g. "camtl.state", "main.late", "main.post") are reported individually
// without double-counting into top-level `ourTotal`.
void PanoramaPerf_Add(const char* name, long long ns);

// Call once per main-thread frame, at the very end of the pump.
void PanoramaPerf_EndFrameSlow();
inline void PanoramaPerf_EndFrame() {
	if (g_panoramaPerfEnabled.load(std::memory_order_relaxed)) PanoramaPerf_EndFrameSlow();
}

// Formats the most recent completed window's report for a console reply (empty until one window elapses).
const char* PanoramaPerf_LastReport();

// Formats the current partial window immediately (useful at low FPS such as 24 FPS without waiting
// 120 frames). When `resetWindow` is true, logs the report to `perf.ui` and starts a fresh window;
// when false, peeks at the live window non-destructively.
const char* PanoramaPerf_DumpNow(bool resetWindow = true);

// RAII timer. Declare one at the top of a pump:  PanoramaPerf_Scope _p("camtl");
// Supports top-level slots ("community", "health", "settings", "playmenu", "scrub", "demoscan")
// as well as dotted phase/sub-slots ("main.total", "main.late", "main.post", "camtl.js").
class PanoramaPerf_Scope {
public:
	explicit PanoramaPerf_Scope(const char* name)
		: m_name(name)
		, m_start(g_panoramaPerfEnabled.load(std::memory_order_relaxed) ? PanoramaPerf_NowNs() : 0) {}
	~PanoramaPerf_Scope() {
		if (m_start != 0 && g_panoramaPerfEnabled.load(std::memory_order_relaxed))
			PanoramaPerf_Add(m_name, PanoramaPerf_NowNs() - m_start);
	}
	PanoramaPerf_Scope(const PanoramaPerf_Scope&) = delete;
	PanoramaPerf_Scope& operator=(const PanoramaPerf_Scope&) = delete;
private:
	const char* m_name;
	long long m_start;
};

// Lightweight latency distribution summary (zero idle cost; updated only on actual param edits / seeks).
struct PerfLatencyStats {
	unsigned count = 0;       // total samples recorded since last reset
	unsigned windowCount = 0; // samples retained in the ring for mean/p95/max
	double lastMs = 0.0;
	double meanMs = 0.0;
	double p95Ms = 0.0;
	double maxMs = 0.0;
};

// Parameter-update latency (64-entry ring): NativeUiHost stamps Start before RunActions(),
// Applied right after RunActions(), and Before_Present calls NoteParamPresented().
void PanoramaPerf_NoteParamStart();
void PanoramaPerf_NoteParamApplied();
void PanoramaPerf_NoteParamPresentedSlow();
inline void PanoramaPerf_NoteParamPresented() {
	if (g_panoramaPerfPendingParamNs.load(std::memory_order_relaxed) != 0)
		PanoramaPerf_NoteParamPresentedSlow();
}
void PanoramaPerf_RecordParamMs(double applyMs, double visualMs = -1.0);
PerfLatencyStats PanoramaPerf_ParamApplyStats();
PerfLatencyStats PanoramaPerf_ParamVisualStats();

// Demo seek latency (32-entry ring): DemoScrub stamps Start when it sends a seek and Landed on
// JudgeSeek == Landed, or records explicit elapsed ms via RecordSeekMs().
void PanoramaPerf_NoteSeekStart();
void PanoramaPerf_NoteSeekLanded();
void PanoramaPerf_RecordSeekMs(double ms);
PerfLatencyStats PanoramaPerf_SeekStats();

// Clears param-update and seek latency rings (called by `mirv_filmmaker health resetTiming`).
void PanoramaPerf_ResetLatencyStats();

} // namespace Filmmaker
