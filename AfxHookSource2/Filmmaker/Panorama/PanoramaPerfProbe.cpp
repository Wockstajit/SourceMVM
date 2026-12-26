#include "PanoramaPerfProbe.h"

#include "../Debug/MvmDebugLog.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace Filmmaker {

std::atomic<bool> g_panoramaPerfEnabled{ false };
std::atomic<long long> g_panoramaPerfPendingParamNs{ 0 };

namespace {

// Default window of frames per report. 120 at 60 fps is two seconds: long enough that a single
// hitch does not dominate the average, short enough to see a toggle take effect while testing.
// Configurable via PanoramaPerf_SetWindow() (up to kMaxWindow) so 24 fps runs do not wait 5 s.
constexpr int kDefaultWindow = 120;
constexpr int kMaxWindow = 600;
constexpr int kMaxSlots = 64;

struct Slot {
	const char* name = nullptr;
	bool isSubSlot = false; // cached once on registration: dotted slots do not add to ourTotal
	long long ns = 0;       // accumulated over the window
	long long peakNs = 0;   // worst single frame in the window
	long long frameNs = 0;  // accumulated within the CURRENT frame, for the peak
};

Slot s_slots[kMaxSlots];
int s_slotCount = 0;
int s_window = kDefaultWindow;
int s_frames = 0;
long long s_windowStart = 0;
long long s_frameStart = 0;
long long s_worstFrameNs = 0;
double s_frameMs[kMaxWindow] = {};
double s_ourFrameMs[kMaxWindow] = {};
std::string s_report;
std::string s_peekReport;

// Lightweight fixed-capacity latency ring (zero heap allocations, thread-safe on record/sample).
template <size_t Capacity>
struct LatencyRing {
	double samples[Capacity] = {};
	size_t writePos = 0;
	unsigned count = 0;
	double lastMs = 0.0;

	void Record(double ms) {
		if (ms < 0.0) ms = 0.0;
		samples[writePos] = ms;
		writePos = (writePos + 1) % Capacity;
		++count;
		lastMs = ms;
	}

	void Reset() {
		writePos = 0;
		count = 0;
		lastMs = 0.0;
	}

	PerfLatencyStats Snapshot() const {
		PerfLatencyStats out;
		out.count = count;
		if (count == 0) return out;
		const size_t n = (count < Capacity) ? static_cast<size_t>(count) : Capacity;
		out.windowCount = static_cast<unsigned>(n);
		out.lastMs = lastMs;
		double sorted[Capacity];
		double sum = 0.0;
		for (size_t i = 0; i < n; ++i) {
			sorted[i] = samples[i];
			sum += samples[i];
		}
		std::sort(sorted, sorted + n);
		size_t p95Idx = (n * 95) / 100;
		if (p95Idx >= n) p95Idx = n - 1;
		out.meanMs = sum / static_cast<double>(n);
		out.p95Ms = sorted[p95Idx];
		out.maxMs = sorted[n - 1];
		return out;
	}
};

std::mutex g_latencyMutex;
LatencyRing<64> g_paramApplyRing;
LatencyRing<64> g_paramVisualRing;
LatencyRing<32> g_seekRing;
std::atomic<long long> g_paramApplyStartNs{ 0 };
std::atomic<long long> g_seekStartNs{ 0 };

long long QpcFreq() {
	static long long s_freq = [] {
		LARGE_INTEGER f; QueryPerformanceFrequency(&f); return (long long)f.QuadPart;
	}();
	return s_freq;
}

Slot* Find(const char* name) {
	for (int i = 0; i < s_slotCount; ++i)
		if (s_slots[i].name == name || 0 == strcmp(s_slots[i].name, name))
			return &s_slots[i];
	if (s_slotCount >= kMaxSlots) return nullptr;
	Slot* s = &s_slots[s_slotCount++];
	s->name = name;
	s->isSubSlot = (std::strchr(name, '.') != nullptr);
	s->ns = 0;
	s->peakNs = 0;
	s->frameNs = 0;
	return s;
}

double ComputeP95(const double* values, int count) {
	if (count <= 0) return 0.0;
	double tmp[kMaxWindow];
	const int n = std::min(count, kMaxWindow);
	std::memcpy(tmp, values, static_cast<size_t>(n) * sizeof(double));
	std::sort(tmp, tmp + n);
	int idx = (n * 95) / 100;
	if (idx >= n) idx = n - 1;
	return tmp[idx];
}

void FormatWindow(long long now, std::string& out) {
	const double windowMs = (s_windowStart > 0 && now > s_windowStart)
		? static_cast<double>(now - s_windowStart) / 1e6
		: 0.0;
	const double perFrameMs = (s_frames > 0) ? (windowMs / static_cast<double>(s_frames)) : 0.0;
	const double frameP95Ms = ComputeP95(s_frameMs, s_frames);
	const double ourP95Ms = ComputeP95(s_ourFrameMs, s_frames);

	char buf[4096];
	int used = _snprintf_s(buf, _TRUNCATE,
		"frames=%d frame=%.2fms (%.0f fps) frameP95=%.2fms ourP95=%.2fms ourPeak=%.2fms |",
		s_frames, perFrameMs, perFrameMs > 0.0 ? 1000.0 / perFrameMs : 0.0,
		frameP95Ms, ourP95Ms, static_cast<double>(s_worstFrameNs) / 1e6);
	if (used < 0) used = 0;
	// Slots NEST: "camtl" is the whole pump and "camtl.state"/"camtl.js" are parts of it, so summing
	// every slot counts the inner ones twice (it read 72% of frame for work that was really 38%).
	// A dot in the name marks a sub-slot (cached in isSubSlot); only top-level slots go into ourTotal.
	double ourTotalMs = 0.0;
	for (int i = 0; i < s_slotCount; ++i) {
		const double avgMs = (s_frames > 0)
			? static_cast<double>(s_slots[i].ns) / 1e6 / static_cast<double>(s_frames)
			: 0.0;
		if (!s_slots[i].isSubSlot) ourTotalMs += avgMs;
		if (avgMs < 0.005) continue; // below the noise floor of a QPC pair
		const int n = _snprintf_s(buf + used, sizeof(buf) - used, _TRUNCATE,
			" %s=%.2f/%.2f", s_slots[i].name, avgMs, static_cast<double>(s_slots[i].peakNs) / 1e6);
		if (n <= 0) break;
		used += n;
	}
	_snprintf_s(buf + used, sizeof(buf) - used, _TRUNCATE,
		" | ourTotal=%.2fms (%.0f%% of frame)",
		ourTotalMs, perFrameMs > 0.0 ? 100.0 * ourTotalMs / perFrameMs : 0.0);

	out.assign(buf);
}

void EmitWindow(long long now) {
	FormatWindow(now, s_report);
	// Never deduplicated: the payload is a measurement, and two identical windows are two facts.
	MvmDebugLog_LinefAlways("perf.ui", "%s", s_report.c_str());

	for (int i = 0; i < s_slotCount; ++i) { s_slots[i].ns = 0; s_slots[i].peakNs = 0; }
	s_frames = 0;
	s_worstFrameNs = 0;
	s_windowStart = now;
}

} // namespace

long long PanoramaPerf_NowNs() {
	LARGE_INTEGER c; QueryPerformanceCounter(&c);
	return (long long)((double)c.QuadPart * 1e9 / (double)QpcFreq());
}

void PanoramaPerf_SetEnabled(bool enable) {
	if (g_panoramaPerfEnabled.load(std::memory_order_relaxed) == enable) return;
	if (!enable) g_panoramaPerfEnabled.store(false, std::memory_order_release);
	s_slotCount = 0;
	s_frames = 0;
	s_windowStart = 0;
	s_frameStart = 0;
	s_worstFrameNs = 0;
	s_report.clear();
	s_peekReport.clear();
	if (enable) g_panoramaPerfEnabled.store(true, std::memory_order_release);
}

void PanoramaPerf_SetWindow(int frames) {
	if (frames <= 0) s_window = kDefaultWindow;
	else if (frames > kMaxWindow) s_window = kMaxWindow;
	else s_window = frames;
}

int PanoramaPerf_Window() { return s_window; }

void PanoramaPerf_Add(const char* name, long long ns) {
	if (!g_panoramaPerfEnabled.load(std::memory_order_relaxed) || !name) return;
	Slot* s = Find(name);
	if (!s) return;
	s->ns += ns;
	s->frameNs += ns;
}

void PanoramaPerf_EndFrameSlow() {
	if (!g_panoramaPerfEnabled.load(std::memory_order_relaxed)) return;
	const long long now = PanoramaPerf_NowNs();

	// Per-frame peaks: fold this frame's per-slot total into its peak, then reset.
	long long thisFrameNs = 0;
	for (int i = 0; i < s_slotCount; ++i) {
		if (s_slots[i].frameNs > s_slots[i].peakNs) s_slots[i].peakNs = s_slots[i].frameNs;
		if (!s_slots[i].isSubSlot) thisFrameNs += s_slots[i].frameNs;
		s_slots[i].frameNs = 0;
	}
	if (thisFrameNs > s_worstFrameNs) s_worstFrameNs = thisFrameNs;

	if (0 == s_windowStart) { s_windowStart = now; s_frameStart = now; s_frames = 0; return; }
	const double frameMs = static_cast<double>(now - s_frameStart) / 1e6;
	s_frameStart = now;
	if (s_frames < kMaxWindow) {
		s_frameMs[s_frames] = frameMs;
		s_ourFrameMs[s_frames] = static_cast<double>(thisFrameNs) / 1e6;
	}
	if (++s_frames < s_window) return;

	EmitWindow(now);
}

const char* PanoramaPerf_LastReport() { return s_report.c_str(); }

const char* PanoramaPerf_DumpNow(bool resetWindow) {
	if (!g_panoramaPerfEnabled.load(std::memory_order_relaxed) || s_frames <= 0)
		return s_report.c_str();
	const long long now = PanoramaPerf_NowNs();
	if (resetWindow) {
		EmitWindow(now);
		return s_report.c_str();
	}
	FormatWindow(now, s_peekReport);
	return s_peekReport.c_str();
}

void PanoramaPerf_NoteParamStart() {
	const long long now = PanoramaPerf_NowNs();
	g_paramApplyStartNs.store(now, std::memory_order_relaxed);
	g_panoramaPerfPendingParamNs.store(now, std::memory_order_release);
}

void PanoramaPerf_NoteParamApplied() {
	const long long start = g_paramApplyStartNs.exchange(0, std::memory_order_relaxed);
	if (start <= 0) return;
	const double ms = static_cast<double>(PanoramaPerf_NowNs() - start) / 1e6;
	std::lock_guard<std::mutex> lock(g_latencyMutex);
	g_paramApplyRing.Record(ms);
}

void PanoramaPerf_NoteParamPresentedSlow() {
	const long long start = g_panoramaPerfPendingParamNs.exchange(0, std::memory_order_acq_rel);
	if (start <= 0) return;
	const double ms = static_cast<double>(PanoramaPerf_NowNs() - start) / 1e6;
	std::lock_guard<std::mutex> lock(g_latencyMutex);
	g_paramVisualRing.Record(ms);
}

void PanoramaPerf_RecordParamMs(double applyMs, double visualMs) {
	std::lock_guard<std::mutex> lock(g_latencyMutex);
	if (applyMs >= 0.0) g_paramApplyRing.Record(applyMs);
	if (visualMs >= 0.0) g_paramVisualRing.Record(visualMs);
}

PerfLatencyStats PanoramaPerf_ParamApplyStats() {
	std::lock_guard<std::mutex> lock(g_latencyMutex);
	return g_paramApplyRing.Snapshot();
}

PerfLatencyStats PanoramaPerf_ParamVisualStats() {
	std::lock_guard<std::mutex> lock(g_latencyMutex);
	return g_paramVisualRing.Snapshot();
}

void PanoramaPerf_NoteSeekStart() {
	g_seekStartNs.store(PanoramaPerf_NowNs(), std::memory_order_release);
}

void PanoramaPerf_NoteSeekLanded() {
	if (g_seekStartNs.load(std::memory_order_relaxed) == 0) return;
	const long long start = g_seekStartNs.exchange(0, std::memory_order_acq_rel);
	if (start <= 0) return;
	const double ms = static_cast<double>(PanoramaPerf_NowNs() - start) / 1e6;
	std::lock_guard<std::mutex> lock(g_latencyMutex);
	g_seekRing.Record(ms);
}

void PanoramaPerf_RecordSeekMs(double ms) {
	if (ms < 0.0) return;
	std::lock_guard<std::mutex> lock(g_latencyMutex);
	g_seekRing.Record(ms);
}

PerfLatencyStats PanoramaPerf_SeekStats() {
	std::lock_guard<std::mutex> lock(g_latencyMutex);
	return g_seekRing.Snapshot();
}

void PanoramaPerf_ResetLatencyStats() {
	g_paramApplyStartNs.store(0, std::memory_order_relaxed);
	g_panoramaPerfPendingParamNs.store(0, std::memory_order_release);
	g_seekStartNs.store(0, std::memory_order_release);
	std::lock_guard<std::mutex> lock(g_latencyMutex);
	g_paramApplyRing.Reset();
	g_paramVisualRing.Reset();
	g_seekRing.Reset();
}

} // namespace Filmmaker
