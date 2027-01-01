#include "MirvTime.h"
#include "Filmmaker/Movie/DemoClockMath.h"
#include "../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <atomic>
#include <mutex>

typedef void * Cs2Gloabls_t;
extern Cs2Gloabls_t g_pGlobals;

extern SOURCESDK::CS2::ISource2EngineToClient * g_pEngineToClient;

CMirvTime g_MirvTime;
//DemoPausedData g_DemoPausedData;

float CMirvTime::curtime_get(void)
{
	/*if(g_DemoPausedData.IsPaused) {
		return g_DemoPausedData.FirstPausedCurtime;
	}*/

	return g_pGlobals ? *(float *)((unsigned char *)g_pGlobals + 12*4) : 0;
}

void CMirvTime::curtime_set(float value) {
	if(g_pGlobals) *(float*)((unsigned char*)g_pGlobals + 12 * 4) = value;
}

int CMirvTime::framecount_get(void)
{
	return g_pGlobals ? *(int *)((unsigned char *)g_pGlobals + 1*4) : 0;
}

int CMirvTime::tickcount_get(void)
{
	return g_pGlobals ? *(int *)((unsigned char *)g_pGlobals + 17*4) : 0;
}

float CMirvTime::frametime_get(void)
{
	return g_pGlobals ? *(float *)((unsigned char *)g_pGlobals +2*4) : 0;
}

void CMirvTime::frametime_set(float value)
{
	if(g_pGlobals) *(float *)((unsigned char *)g_pGlobals +2*4) = value;
}

float CMirvTime::absoluteframetime_get(void)
{
	return g_pGlobals ? *(float *)((unsigned char *)g_pGlobals +3*4) : 0;
}

float CMirvTime::interval_per_tick_get(void)
{
	const int default_value = 64;
//	if(nullptr == g_pGlobals) return default_value;
//	int value = *(int *)((unsigned char *)g_pGlobals +4*4);
//	if(value <= 1) value = default_value; // In menu it's 1.
//	return 1.0f / value;
	return 1.0f / default_value;
}

float CMirvTime::interpolation_amount_get(void)
{
	/*if(g_DemoPausedData.IsPaused) {
		return g_DemoPausedData.FirstPausedInterpolationAmount;
	}*/

	return g_pGlobals ? *(float *)((unsigned char *)g_pGlobals +14) : 0;
}

bool CMirvTime::GetCurrentDemoTick(int& outTick) {
	if(g_pEngineToClient) {
		if(auto pDemoFile = g_pEngineToClient->GetDemoFile()) {
			outTick = pDemoFile->GetDemoTick();
			return true;
		}
	}
	return false;
}

bool CMirvTime::GetCurrentDemoTime(double& outDemoTime) {
	int tick;
	if(GetCurrentDemoTick(tick)) {
		outDemoTime = (tick + interpolation_amount_get()) * (double)interval_per_tick_get();
		return true;
	}

	return false;
}

namespace {
// One clock for the process: the main thread (demo scrub) and the engine thread (Environment frame
// capture) both sample it. Repeat queries within the same frame with identical inputs hit the
// lock-free atomic snapshot instead of taking g_fractionalClockMutex.
std::mutex g_fractionalClockMutex;
Filmmaker::FractionalDemoClock g_fractionalClock;
const void* g_lastDemoFile = nullptr;

std::atomic<uint64_t> g_clockSnapSeq{ 0 };
std::atomic<bool> g_clockSnapValid{ false };
std::atomic<const void*> g_clockSnapDemo{ nullptr };
std::atomic<int> g_clockSnapTick{ 0 };
std::atomic<bool> g_clockSnapPaused{ false };
std::atomic<double> g_clockSnapClientTicks{ 0.0 };
std::atomic<double> g_clockSnapOutTick{ 0.0 };
}

void CMirvTime::ResetFractionalClock(void) {
	std::lock_guard<std::mutex> lock(g_fractionalClockMutex);
	const uint64_t seq = g_clockSnapSeq.load(std::memory_order_relaxed);
	g_clockSnapSeq.store(seq + 1, std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_release);
	g_fractionalClock.Reset();
	g_lastDemoFile = nullptr;
	g_clockSnapValid.store(false, std::memory_order_relaxed);
	g_clockSnapDemo.store(nullptr, std::memory_order_relaxed);
	g_clockSnapSeq.store(seq + 2, std::memory_order_release);
}

bool CMirvTime::GetFractionalDemoTick(double& outTick) {
	if(!g_pEngineToClient) return false;
	auto pDemoFile = g_pEngineToClient->GetDemoFile();
	if(!pDemoFile) return false;
	const int tick = pDemoFile->GetDemoTick();
	const bool paused = pDemoFile->IsDemoPaused();
	const double clientTicks = (double)curtime_get() / (double)interval_per_tick_get();

	// Lock-free seqlock fast-path for repeated same-frame samples (e.g. multiple VFX events +
	// Environment CaptureFrame reading the same tick/curtime).
	const uint64_t seq1 = g_clockSnapSeq.load(std::memory_order_acquire);
	if ((seq1 & 1u) == 0u) {
		const bool valid = g_clockSnapValid.load(std::memory_order_relaxed);
		const void* snapDemo = g_clockSnapDemo.load(std::memory_order_relaxed);
		const int snapTick = g_clockSnapTick.load(std::memory_order_relaxed);
		const bool snapPaused = g_clockSnapPaused.load(std::memory_order_relaxed);
		const double snapClient = g_clockSnapClientTicks.load(std::memory_order_relaxed);
		const double snapOut = g_clockSnapOutTick.load(std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_acquire);
		if (g_clockSnapSeq.load(std::memory_order_relaxed) == seq1
			&& valid && snapDemo == pDemoFile && snapTick == tick
			&& snapPaused == paused && snapClient == clientTicks) {
			outTick = snapOut;
			return true;
		}
	}

	std::lock_guard<std::mutex> lock(g_fractionalClockMutex);
	if (pDemoFile != g_lastDemoFile) {
		g_fractionalClock.Reset();
		g_lastDemoFile = pDemoFile;
	}
	outTick = g_fractionalClock.Sample(tick, clientTicks, paused);

	const uint64_t seq = g_clockSnapSeq.load(std::memory_order_relaxed);
	g_clockSnapSeq.store(seq + 1, std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_release);
	g_clockSnapDemo.store(pDemoFile, std::memory_order_relaxed);
	g_clockSnapTick.store(tick, std::memory_order_relaxed);
	g_clockSnapPaused.store(paused, std::memory_order_relaxed);
	g_clockSnapClientTicks.store(clientTicks, std::memory_order_relaxed);
	g_clockSnapOutTick.store(outTick, std::memory_order_relaxed);
	g_clockSnapValid.store(true, std::memory_order_relaxed);
	g_clockSnapSeq.store(seq + 2, std::memory_order_release);
	return true;
}

bool CMirvTime::GetFractionalDemoTime(double& outDemoTime) {
	double tick;
	if(!GetFractionalDemoTick(tick)) return false;
	outDemoTime = tick * (double)interval_per_tick_get();
	return true;
}
