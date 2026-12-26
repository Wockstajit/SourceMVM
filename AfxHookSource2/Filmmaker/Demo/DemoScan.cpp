#include "DemoScan.h"

#include "DemoInfoHelper.h"
#include "../Debug/MvmDebugLog.h"
#include "../Filmmaker.h"
#include "../Heatmap/RoundHeatmapMath.h"
#include "../Movie/DemoScrub.h"

#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

// One run of both scans for one demo. The worker is detached and shares this with the main thread,
// so a scan that outlives its demo (or the process) touches nothing freed.
struct Job {
	std::atomic<bool> cancel{ false };
	std::mutex mutex;
	bool roundsDone = false, killsDone = false;
	bool killsOk = false;
	std::vector<DemoRound> rounds; // match rounds only, by start tick
	std::vector<DemoKill> kills;   // by tick
};

struct State {
	std::shared_ptr<Job> job;
	std::wstring jobDemo;              // the demo the job belongs to
	bool haveRounds = false, haveKills = false;
	std::vector<DemoRound> scannedRounds;
	std::vector<DemoKill> scannedKills;
	std::vector<DemoRound> collectedRounds; // from round_start / round_end
	std::vector<DemoKill> collectedKills;   // from player_death
	int openRoundStart = -1;                // a round_start without its round_end yet
	std::string collectedDemo;              // the demo the collected lists belong to
	int closedFrames = 0;                   // consecutive !DemoPlaying() frames; outlasts seek blips
	unsigned revision = 0;
};

State& St() {
	static State s;
	return s;
}

bool DemoPlaying() {
	if (!g_pEngineToClient) return false;
	auto demo = g_pEngineToClient->GetDemoFile();
	return demo && (demo->IsPlayingDemo() || demo->IsDemoPaused());
}

void ScanBoth(const std::shared_ptr<Job>& job, const std::wstring& demo) {
	DemoHelperResult result;
	std::string bytes;
	std::string error;
	ReadDemoInfoAndPathsViaHelper(demo, result, bytes, error, &job->cancel);
	if (job->cancel.load()) return;

	// Publish rounds.
	std::vector<DemoRound> rounds;
	Heatmap::DemoPaths paths;
	const bool roundsOk = !bytes.empty() && Heatmap::LooksLikePaths(bytes.data(), bytes.size()) &&
		Heatmap::ParsePaths(bytes.data(), bytes.size(), paths, error);
	if (roundsOk) {
		for (int i = 0; i < (int)paths.rounds.size(); ++i) {
			const int number = Heatmap::MatchRoundNumber(paths, i);
			if (number <= 0) continue;
			DemoRound r;
			r.number = number;
			r.startTick = paths.rounds[(size_t)i].startTick;
			r.endTick = std::max(r.startTick, paths.rounds[(size_t)i].endTick - 1);
			rounds.push_back(r);
		}
	}
	MvmDebugLog_LinefAlways("demo.scan", "round scan %s: %zu rounds%s%s", roundsOk ? "ready" : "failed", rounds.size(),
		error.empty() ? "" : ", ", error.c_str());

	// Publish kills.
	std::unordered_map<uint32_t, std::string> names;
	for (const ScoreboardPlayer& p : result.players) names[p.accountId] = p.name;
	auto nameOf = [&](uint32_t id) {
		auto it = names.find(id);
		return it != names.end() ? it->second : std::string();
	};
	std::vector<DemoKill> kills;
	for (const DemoEvent& e : result.events) {
		if (e.type != "weapon_drop") continue;
		DemoKill k;
		k.tick = e.tick;
		k.victimAccount = e.accountId;
		k.killerAccount = e.killerAccountId;
		k.victim = nameOf(e.accountId);
		k.killer = e.killerAccountId ? nameOf(e.killerAccountId) : std::string();
		k.weapon = e.weapon;
		k.headshot = e.headshot;
		kills.push_back(std::move(k));
	}
	std::stable_sort(kills.begin(), kills.end(), [](const DemoKill& a, const DemoKill& b) { return a.tick < b.tick; });
	MvmDebugLog_LinefAlways("demo.scan", "kill scan %s: %zu kills%s%s", result.ok ? "ready" : "failed", kills.size(),
		result.error.empty() ? "" : ", ", result.error.c_str());

	std::lock_guard<std::mutex> lk(job->mutex);
	job->rounds = std::move(rounds);
	job->roundsDone = true;
	job->kills = std::move(kills);
	job->killsOk = result.ok;
	job->killsDone = true;
}

void StartJob(const std::wstring& demo) {
	State& s = St();
	if (s.job) s.job->cancel.store(true);
	s.job.reset();
	s.jobDemo = demo;
	if (s.haveRounds || s.haveKills) {
		s.haveRounds = s.haveKills = false;
		s.scannedRounds.clear();
		s.scannedKills.clear();
		++s.revision;
	}
	if (demo.empty()) return;
	auto job = std::make_shared<Job>();
	s.job = job;
	std::thread([job, demo] { ScanBoth(job, demo); }).detach();
}

void ForgetCollected() {
	State& s = St();
	if (s.collectedRounds.empty() && s.collectedKills.empty() && s.openRoundStart < 0) return;
	s.collectedRounds.clear();
	s.collectedKills.clear();
	s.openRoundStart = -1;
	++s.revision;
}

void AddCollectedRound(int start, int end) {
	State& s = St();
	for (DemoRound& r : s.collectedRounds) {
		if (r.startTick == start) {
			if (end > r.endTick) { r.endTick = end; ++s.revision; }
			return;
		}
	}
	DemoRound r;
	r.startTick = start;
	r.endTick = end;
	auto at = std::upper_bound(s.collectedRounds.begin(), s.collectedRounds.end(), start,
		[](int t, const DemoRound& x) { return t < x.startTick; });
	s.collectedRounds.insert(at, r);
	for (size_t i = 0; i < s.collectedRounds.size(); ++i) s.collectedRounds[i].number = (int)i + 1;
	++s.revision;
}

} // namespace

void DemoScan_Frame() {
	State& s = St();
	if (!DemoPlaying()) {
		// IsPlayingDemo()/IsDemoPaused() both blip false for a few frames during demo_gototick
		// seeks. Keep the cached rounds/kills and any in-flight scan alive across seek blips.
		if (DemoScrub_Active() || s.closedFrames < 60) {
			if (!DemoScrub_Active()) ++s.closedFrames;
			return;
		}
		ForgetCollected();
		s.collectedDemo.clear();
		if (!s.jobDemo.empty()) StartJob(std::wstring());
		return;
	}
	s.closedFrames = 0;
	// A different demo: what was collected belongs to the old one.
	{
		const char* path = g_pEngineToClient->GetDemoFilePath();
		const std::string now = path ? path : "";
		if (!now.empty() && now != s.collectedDemo) {
			s.collectedDemo = now;
			ForgetCollected();
		}
	}
	const std::wstring demo = PlayingDemoPath();
	if (!demo.empty() && demo != s.jobDemo) StartJob(demo);
	const std::shared_ptr<Job> job = s.job; // keeps the job (and its mutex) alive past reset()
	if (!job) return;
	bool finished = false;
	{
		std::lock_guard<std::mutex> lk(job->mutex);
		if (job->roundsDone && !s.haveRounds) {
			s.scannedRounds = std::move(job->rounds);
			s.haveRounds = true;
			++s.revision;
		}
		if (job->killsDone && !s.haveKills) {
			if (job->killsOk) s.scannedKills = std::move(job->kills);
			s.haveKills = job->killsOk;
			++s.revision;
		}
		finished = job->roundsDone && job->killsDone;
	}
	if (finished) s.job.reset();
}

void DemoScan_OnRoundStart(int tick) {
	St().openRoundStart = tick;
	AddCollectedRound(tick, tick);
}

void DemoScan_OnRoundEnd(int tick) {
	State& s = St();
	const int start = s.openRoundStart >= 0 ? s.openRoundStart
		: (s.collectedRounds.empty() ? tick : s.collectedRounds.back().startTick);
	AddCollectedRound(start, tick);
	s.openRoundStart = -1;
}

void DemoScan_OnKill(const DemoKill& kill) {
	State& s = St();
	for (const DemoKill& k : s.collectedKills)
		if (k.tick == kill.tick && k.victim == kill.victim) return; // seen before (a scrub back, or both hooks)
	auto at = std::upper_bound(s.collectedKills.begin(), s.collectedKills.end(), kill.tick,
		[](int t, const DemoKill& x) { return t < x.tick; });
	s.collectedKills.insert(at, kill);
	if (!s.haveKills) ++s.revision;
}

unsigned DemoScan_Revision() { return St().revision; }

const std::vector<DemoRound>& DemoScan_Rounds() {
	const State& s = St();
	return s.haveRounds && !s.scannedRounds.empty() ? s.scannedRounds : s.collectedRounds;
}

bool DemoScan_RoundAt(int tick, DemoRound& out) {
	const DemoRound* last = nullptr;
	for (const DemoRound& r : DemoScan_Rounds()) {
		if (r.startTick > tick) break;
		last = &r;
		if (tick <= r.endTick) break;
	}
	if (!last) return false;
	out = *last;
	return true;
}

const std::vector<DemoKill>& DemoScan_Kills() {
	const State& s = St();
	return s.haveKills ? s.scannedKills : s.collectedKills;
}

bool DemoScan_KillsComplete() { return St().haveKills; }

} // namespace Filmmaker
