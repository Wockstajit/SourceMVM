#include "DemoRepair.h"

#include "DemoCsgoPort.h"
#include "DemoHeaderReader.h"
#include "DemoProjectPath.h"
#include "DemoProjectStore.h"
#include "../Platform/TextEncoding.h"
#include "../../../Shared/AfxConsole.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "DemoHelperProcess.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

namespace Filmmaker {

namespace {

std::mutex g_mx;
RepairState g_state = RepairState::Idle;
std::string g_status;
std::wstring g_activeDemo;   // demo currently being checked/repaired
std::wstring g_resolved;     // playable path once known
std::thread g_worker;
std::atomic<bool> g_busy{ false };
std::atomic<bool> g_cancel{ false };
HANDLE g_activeJob = nullptr; // guarded by g_mx while RunHelper waits
struct PortVerdict { std::string stamp; bool damaged = false; };
std::map<std::wstring, PortVerdict> g_portVerdicts; // converted demos read this session, under g_mx

constexpr int kDecalBugFixedFromProtocol = 14172;
constexpr int kRejectedAtOrBelowProtocol = 14141;
constexpr int kMinUpgradeableProtocol = 13948;

bool FileExists(const std::wstring& p) {
	const DWORD a = GetFileAttributesW(p.c_str());
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// size:mtime of a file, as a comparable string. Empty on failure.
std::string FileStamp(const std::wstring& p) {
	WIN32_FILE_ATTRIBUTE_DATA fad{};
	if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return std::string();
	const ULONGLONG size = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
	const ULONGLONG mtime = ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32)
		| fad.ftLastWriteTime.dwLowDateTime;
	return std::to_string(size) + ":" + std::to_string(mtime);
}

// A known-clean verdict persisted beside the (never-created) repaired copy:
//   <project>\repaired.dem.clean   containing the original's size:mtime.
// Without it every clean demo was re-parsed end to end on its first play of EVERY session --
// seconds of "repairing demo" for demos that never needed anything. Only repaired copies were
// remembered (they exist as files); clean verdicts were forgotten at shutdown.
std::wstring CleanMarkerPath(const std::wstring& repairedPath) {
	return repairedPath + L".clean";
}

bool HasValidCleanMarker(const std::wstring& demoPath, const std::wstring& repairedPath) {
	const std::string stamp = FileStamp(demoPath);
	if (stamp.empty()) return false;
	FILE* f = _wfopen(CleanMarkerPath(repairedPath).c_str(), L"rb");
	if (!f) return false;
	char buf[128]{};
	const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	return n > 0 && stamp == std::string(buf, n);
}

void WriteCleanMarker(const std::wstring& demoPath, const std::wstring& repairedPath) {
	const std::string stamp = FileStamp(demoPath);
	if (stamp.empty()) return;
	FILE* f = _wfopen(CleanMarkerPath(repairedPath).c_str(), L"wb");
	if (!f) return;
	fwrite(stamp.data(), 1, stamp.size(), f);
	fclose(f);
}

// The same idea for a REPAIRED copy. Without it, "if (FileExists(repaired)) return repaired;"
// trusted any file that merely had the right NAME: re-record or re-download a demo to the same
// name (routine for match730_*.dem) and the copy built from the PREVIOUS file was played
// forever -- the wrong match, silently, with no error. It also meant updating the repair helper
// never regenerated anything, because nothing recorded which helper produced a copy.
//
// Stores "<demo size:mtime>|<helper size:mtime>". A copy written by an older build carries no
// marker at all and is therefore rebuilt once, which is the honest answer: we cannot verify it.
std::wstring RepairedMarkerPath(const std::wstring& repairedPath) {
	return repairedPath + L".src";
}

bool HasValidRepairedMarker(const std::wstring& demoPath, const std::wstring& repairedPath,
		const std::wstring& exePath, const std::wstring& upgradeExePath) {
	const std::string demoStamp = FileStamp(demoPath);
	if (demoStamp.empty()) return false;
	FILE* f = _wfopen(RepairedMarkerPath(repairedPath).c_str(), L"rb");
	if (!f) return false;
	char buf[384]{};
	const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	if (0 == n) return false;
	const std::string stored(buf, n);
	const size_t bar1 = stored.find('|');
	if (std::string::npos == bar1) return false;
	if (stored.substr(0, bar1) != demoStamp) return false;
	const size_t bar2 = stored.find('|', bar1 + 1);
	const std::string storedRepair = bar2 == std::string::npos
		? stored.substr(bar1 + 1)
		: stored.substr(bar1 + 1, bar2 - bar1 - 1);
	// The helper stamp only invalidates when a helper is actually resolvable NOW: with no
	// helper on disk, replaying an existing repaired copy still beats refusing to play.
	const std::string exeStamp = FileStamp(exePath);
	if (!exePath.empty() && !exeStamp.empty() && storedRepair != exeStamp) return false;
	if (bar2 != std::string::npos) {
		const std::string storedUpgrade = stored.substr(bar2 + 1);
		const std::string upgradeStamp = FileStamp(upgradeExePath);
		if (!upgradeExePath.empty() && !upgradeStamp.empty() && storedUpgrade != upgradeStamp)
			return false;
	}
	return true;
}

void WriteRepairedMarker(const std::wstring& demoPath, const std::wstring& repairedPath,
		const std::wstring& exePath, const std::wstring& upgradeExePath = std::wstring()) {
	const std::string demoStamp = FileStamp(demoPath);
	if (demoStamp.empty()) return;
	std::string value = demoStamp + "|" + FileStamp(exePath);
	if (!upgradeExePath.empty()) value += "|" + FileStamp(upgradeExePath);
	FILE* f = _wfopen(RepairedMarkerPath(repairedPath).c_str(), L"wb");
	if (!f) return;
	fwrite(value.data(), 1, value.size(), f);
	fclose(f);
	InvalidateDemoProjectPathCache();
}

std::wstring SelfModuleDir() {
	HMODULE hm = nullptr;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCWSTR)&SelfModuleDir, &hm))
		return std::wstring();
	wchar_t buf[MAX_PATH];
	const DWORD n = GetModuleFileNameW(hm, buf, MAX_PATH);
	if (n == 0 || n >= MAX_PATH) return std::wstring();
	std::wstring p(buf, n);
	const size_t slash = p.find_last_of(L"\\/");
	return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash);
}

// Same lookup shape as DemoInfoHelper's: env override wins, then staging layouts next to us
// (cached once per process).
std::wstring FindRepairExe() {
	wchar_t over[MAX_PATH];
	const DWORD n = GetEnvironmentVariableW(L"MIRV_FILMMAKER_DEMOREPAIR", over, MAX_PATH);
	if (n > 0 && n < MAX_PATH && FileExists(over)) return std::wstring(over, n);

	static std::mutex s_mx;
	static bool s_probed = false;
	static std::wstring s_cached;
	std::lock_guard<std::mutex> lock(s_mx);
	if (s_probed) return s_cached;

	const std::wstring dir = SelfModuleDir();
	if (!dir.empty()) {
		const wchar_t* rels[] = {
			L"\\FilmmakerDemoRepair\\FilmmakerDemoRepair.exe",
			L"\\FilmmakerDemoRepair.exe",
			L"\\..\\FilmmakerDemoRepair\\FilmmakerDemoRepair.exe",
		};
		for (const wchar_t* rel : rels) {
			std::wstring cand = dir + rel;
			if (FileExists(cand)) { s_cached = std::move(cand); break; }
		}
	}
	s_probed = true;
	return s_cached;
}

// Pre-AG2 legacy demo upgrader lookup (env override, then staged beside AfxHookSource2.dll;
// cached once per process).
std::wstring FindUpgradeExe() {
	wchar_t over[MAX_PATH];
	const DWORD n = GetEnvironmentVariableW(L"MIRV_FILMMAKER_DEMOUPGRADE", over, MAX_PATH);
	if (n > 0 && n < MAX_PATH && FileExists(over)) return std::wstring(over, n);

	static std::mutex s_mx;
	static bool s_probed = false;
	static std::wstring s_cached;
	std::lock_guard<std::mutex> lock(s_mx);
	if (s_probed) return s_cached;

	const std::wstring dir = SelfModuleDir();
	if (!dir.empty()) {
		const wchar_t* rels[] = {
			L"\\FilmmakerDemoUpgrade\\cs2-demo-upgrade.exe",
			L"\\cs2-demo-upgrade.exe",
			L"\\..\\FilmmakerDemoUpgrade\\cs2-demo-upgrade.exe",
		};
		for (const wchar_t* rel : rels) {
			std::wstring cand = dir + rel;
			if (FileExists(cand)) { s_cached = std::move(cand); break; }
		}
	}
	s_probed = true;
	return s_cached;
}

// Is the freshly written copy actually a demo? The helper reported success, but "os.WriteFile
// returned nil" is not the same claim -- a truncated or half-written file passes that and then
// fails in CS2, after we have cached it and told the user it was repaired. Cheap structural
// check rather than a full re-parse (which would cost seconds on a 300 MB demo): the header must
// read, it must name the SAME map as the original, and the copy must not have collapsed in size.
// Catches the failure modes that actually happen -- empty, truncated, or a copy of the wrong
// demo -- without doubling the repair time.
bool RepairedCopyLooksValid(const std::wstring& demoPath, const std::wstring& repairedPath,
		bool requireProtocolUpgrade, std::string& outWhy) {
	const DemoHeaderInfo src = ReadDemoHeader(demoPath);
	const DemoHeaderInfo out = ReadDemoHeader(repairedPath);
	if (!out.ok) { outWhy = "the repaired copy has no readable demo header"; return false; }
	if (requireProtocolUpgrade && out.networkProtocol > 0 && out.networkProtocol <= kRejectedAtOrBelowProtocol) {
		outWhy = "the upgraded copy still carries legacy protocol " + std::to_string(out.networkProtocol);
		return false;
	}
	if (src.ok && !src.map.empty() && out.map != src.map) {
		outWhy = "the repaired copy names map '" + out.map + "', the original names '" + src.map + "'";
		return false;
	}
	WIN32_FILE_ATTRIBUTE_DATA a{}, b{};
	if (GetFileAttributesExW(demoPath.c_str(), GetFileExInfoStandard, &a)
			&& GetFileAttributesExW(repairedPath.c_str(), GetFileExInfoStandard, &b)) {
		const ULONGLONG srcSize = ((ULONGLONG)a.nFileSizeHigh << 32) | a.nFileSizeLow;
		const ULONGLONG outSize = ((ULONGLONG)b.nFileSizeHigh << 32) | b.nFileSizeLow;
		// Stripping a handful of decal messages or upgrading schema keeps the bulk of the file.
		if (srcSize > 0 && outSize < srcSize / 2) {
			outWhy = "the repaired copy is less than half the size of the original";
			return false;
		}
	}
	return true;
}

// Caller holds g_mx. Shared by the per-demo switch in ResolvePlayable and DemoRepair_Reset.
void ClearStateLocked() {
	g_state = RepairState::Idle;
	g_status.clear();
	g_activeDemo.clear();
	g_resolved.clear();
}

// Caller holds g_mx. The verdict on a converted CS:GO demo that CS2 could not survive.
void SetPortDamagedLocked(const std::wstring& demoPath) {
	g_activeDemo = demoPath;
	g_resolved = demoPath;
	g_state = RepairState::Unsupported;
	g_status = "This converted demo is damaged and would freeze CS2. Play the original CS:GO demo to convert it again.";
}

void SetState(RepairState s, const std::string& text) {
	std::lock_guard<std::mutex> lock(g_mx);
	g_state = s;
	g_status = text;
}

// Runs the helper in a capped job and waits. Returns its exit code (1 when stopped at the time
// limit), or -1 if it could not be started or was cancelled. No helper slot: the user is waiting for
// this demo to play, so it never queues behind the library's background parses.
int RunHelper(const std::wstring& exe, const std::wstring& args) {
	if (g_cancel.load()) return -1;
	std::wstring cmd = L"\"" + exe + L"\" " + args;
	std::vector<wchar_t> buf(cmd.begin(), cmd.end());
	buf.push_back(L'\0');

	STARTUPINFOW si{};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	PROCESS_INFORMATION pi{};
	if (!CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, FALSE,
			CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED,
			nullptr, nullptr, &si, &pi))
		return -1;
	HANDLE job = CreateDemoHelperJob(kDemoRepairMemoryLimit);
	bool cancelled = !job || !AssignProcessToJobObject(job, pi.hProcess); // never run it without the cap
	if (!cancelled) {
		std::lock_guard<std::mutex> lock(g_mx);
		cancelled = g_cancel.load();
		if (!cancelled) g_activeJob = job;
	}
	if (cancelled) {
		TerminateProcess(pi.hProcess, 1);
		if (job) CloseHandle(job);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		return -1;
	}
	ResumeThread(pi.hThread);
	if (WaitForSingleObject(pi.hProcess, kDemoConvertTimeoutMs) == WAIT_TIMEOUT) {
		TerminateJobObject(job, 1);
		WaitForSingleObject(pi.hProcess, 2000);
	}
	{
		std::lock_guard<std::mutex> lock(g_mx);
		g_activeJob = nullptr;
	}
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	CloseHandle(job);
	return g_cancel.load() ? -1 : (int)code;
}

} // namespace

std::wstring DemoRepair_RepairedPathFor(const std::wstring& demoPath) {
	return DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, ProjectGenerated::Repaired);
}

bool DemoRepair_HelperAvailable() { return !FindRepairExe().empty(); }

bool DemoRepair_UpgradeHelperAvailable() { return !FindUpgradeExe().empty(); }

DemoCompatibility DemoRepair_ClassifyProtocol(int networkProtocol) {
	if (networkProtocol <= 0) return DemoCompatibility::Unknown;
	if (networkProtocol <= kRejectedAtOrBelowProtocol) {
		if (networkProtocol >= kMinUpgradeableProtocol && DemoRepair_UpgradeHelperAvailable())
			return DemoCompatibility::LegacyCheck;
		return DemoCompatibility::Unsupported;
	}
	if (networkProtocol < kDecalBugFixedFromProtocol) return DemoCompatibility::LegacyCheck;
	return DemoCompatibility::Supported;
}

DemoRepairCacheState DemoRepair_CacheState(const std::wstring& demoPath) {
	if (demoPath.empty()) return DemoRepairCacheState::None;
	const std::wstring repaired = DemoRepair_RepairedPathFor(demoPath);
	if (repaired.empty()) return DemoRepairCacheState::None;
	if (FileExists(repaired) && HasValidRepairedMarker(demoPath, repaired, FindRepairExe(), FindUpgradeExe()))
		return DemoRepairCacheState::Repaired;
	if (HasValidCleanMarker(demoPath, repaired))
		return DemoRepairCacheState::Clean;
	return DemoRepairCacheState::None;
}

void DemoRepair_Reset() {
    // The worker executes code and touches globals owned by this DLL. Detaching here allows it
    // to outlive module shutdown and resume inside unloaded code. Terminate any active helper so
    // shutdown does not wait on a long repair pass, then join outside g_mx.
    g_cancel.store(true);
    {
        std::lock_guard<std::mutex> lock(g_mx);
        if (g_activeJob)
            TerminateJobObject(g_activeJob, 1);
    }
    if (g_worker.joinable()) g_worker.join();
    g_cancel.store(false);
    g_busy.store(false);
    std::lock_guard<std::mutex> lock(g_mx);
    ClearStateLocked();
}

std::wstring DemoRepair_ResolvePlayable(const std::wstring& demoPath) {
	if (demoPath.empty()) return demoPath;

	// Repair state belongs to ONE demo. It used to be a process-global latch that nothing ever
	// cleared (DemoRepair_Reset had zero callers), so a single failure -- a missing helper exe is
	// enough -- left every demo the user selected afterwards showing "REPAIR FAILED", including
	// perfectly healthy ones, for the rest of the session. Ready never fell back to Idle either.
	{
		std::lock_guard<std::mutex> lock(g_mx);
		if (!g_activeDemo.empty() && g_activeDemo != demoPath && !g_busy.load())
			ClearStateLocked();
	}

	// Already repaired on a previous run? Use it straight away -- but only if the marker still
	// matches this exact demo file AND the helper(s) that produced it (see RepairedMarkerPath).
	const std::wstring exe = FindRepairExe();
	const std::wstring upgradeExe = FindUpgradeExe();
	const std::wstring repaired = DemoRepair_RepairedPathFor(demoPath);
	if (!repaired.empty() && FileExists(repaired)
			&& HasValidRepairedMarker(demoPath, repaired, exe, upgradeExe))
		return repaired;

	// CLASSIFY BEFORE PARSING. Reading CDemoFileHeader is a few KB; the scan below is a full
	// parse of a 300 MB file. The header alone settles most demos:
	//
	//   * At or above kDecalBugFixedFromProtocol the demo was recorded by a client that no
	//     longer emits the legacy decal message the repair exists to strip, so it CANNOT need
	//     repairing.
	//   * Between kMinUpgradeableProtocol and kRejectedAtOrBelowProtocol (1.39.4.8..=1.41.4.1),
	//     the pre-AG2 demo can be upgraded automatically to post-AG2 format when the upgrade
	//     helper is present, followed by the decal-stripping pass. Without the helper (or below
	//     kMinUpgradeableProtocol), this client refuses the demo outright.
	//
	// Both constants are CS2-version-coupled; see Docs/agent/cs2-update-recovery.md. Between
	// them the answer is genuinely unknown, so those demos still get the full scan.
	const DemoHeaderInfo header = ReadDemoHeader(demoPath);
	const bool needsProtocolUpgrade = header.ok
		&& header.networkProtocol >= kMinUpgradeableProtocol
		&& header.networkProtocol <= kRejectedAtOrBelowProtocol
		&& !upgradeExe.empty();
	if (header.ok && header.isCsgoPort) {
		// A converted demo opened by itself, without its original. CS2 crashes or freezes on data it
		// cannot decode, so read all of it once per session before CS2 does.
		const std::string stamp = FileStamp(demoPath);
		bool known = false, damaged = false;
		{
			std::lock_guard<std::mutex> lock(g_mx);
			const auto it = g_portVerdicts.find(demoPath);
			known = it != g_portVerdicts.end() && it->second.stamp == stamp;
			damaged = known && it->second.damaged;
			if (damaged) SetPortDamagedLocked(demoPath);
		}
		if (damaged) return demoPath;
		if (!known) {
			bool expected = false;
			if (!g_busy.compare_exchange_strong(expected, true)) return std::wstring();
			if (g_worker.joinable()) g_worker.join();
			{
				std::lock_guard<std::mutex> lock(g_mx);
				g_activeDemo = demoPath;
				g_resolved.clear();
				g_state = RepairState::Checking;
				g_status = "Checking this converted CS:GO demo...";
			}
			g_worker = std::thread([demoPath, stamp] {
				const std::string damage = DemoCsgoPort_FindDamage(demoPath);
				if (!damage.empty()) advancedfx::Warning("mirv_filmmaker: converted demo is damaged: %s\n", damage.c_str());
				{
					std::lock_guard<std::mutex> lock(g_mx);
					g_portVerdicts[demoPath] = { stamp, !damage.empty() };
					// The Demos page asks for this check once and never polls, so the verdict has to
					// end the Checking state here: left in it, Watch stayed disabled for good. A clean
					// one goes back to Idle, and playing the demo runs what is left of the checks.
					if (damage.empty()) ClearStateLocked();
					else SetPortDamagedLocked(demoPath);
				}
				g_busy.store(false);
			});
			return std::wstring();
		}
	}
	if (header.ok && header.networkProtocol > 0) {
		char note[192];
		const DemoCompatibility compatibility = DemoRepair_ClassifyProtocol(header.networkProtocol);
		if (compatibility == DemoCompatibility::Supported) {
			snprintf(note, sizeof(note), "demo is current (protocol %d, build %d); no check needed",
				header.networkProtocol, header.buildNum);
			std::lock_guard<std::mutex> lock(g_mx);
			g_activeDemo = demoPath;
			g_resolved = demoPath;
			g_state = RepairState::Ready;
			g_status = note;
			return demoPath;
		}
		if (compatibility == DemoCompatibility::Unsupported) {
			snprintf(note, sizeof(note),
				"recorded by CS2 build %d (protocol %d), which this client refuses; repair cannot fix a protocol mismatch",
				header.buildNum, header.networkProtocol);
			advancedfx::Warning("mirv_filmmaker: %s\n", note);
			std::lock_guard<std::mutex> lock(g_mx);
			g_activeDemo = demoPath;
			g_resolved = demoPath; // still hand back the original: let CS2 give its own verdict
			g_state = RepairState::Unsupported;
			g_status = note;
			return demoPath;
		}
	}

	// Known clean from a previous session (marker matches the demo's current size+mtime): play
	// the original immediately instead of re-parsing the whole file again.
	if (!needsProtocolUpgrade && !repaired.empty() && HasValidCleanMarker(demoPath, repaired))
		return demoPath;

	{
		std::lock_guard<std::mutex> lock(g_mx);
		// A finished decision for THIS demo.
		if (g_activeDemo == demoPath && !g_resolved.empty())
			return g_resolved;
		// Work already in flight for this demo: caller should poll again.
		if (g_activeDemo == demoPath && g_busy.load())
			return std::wstring();
	}

	if (!needsProtocolUpgrade && exe.empty()) {
		// No helper: play the original. A demo that needs repair will still parse-error, but
		// that is strictly better than refusing to play anything.
		SetState(RepairState::Failed, "FilmmakerDemoRepair.exe not found; playing the demo unrepaired");
		std::lock_guard<std::mutex> lock(g_mx);
		g_activeDemo = demoPath;
		g_resolved = demoPath;
		return demoPath;
	}

	bool expected = false;
	if (!g_busy.compare_exchange_strong(expected, true))
		return std::wstring(); // another demo is mid-repair; poll again

	{
		std::lock_guard<std::mutex> lock(g_mx);
		g_activeDemo = demoPath;
		g_resolved.clear();
		g_state = needsProtocolUpgrade ? RepairState::Repairing : RepairState::Checking;
		g_status = needsProtocolUpgrade
			? "upgrading legacy demo format..."
			: "checking demo for the CS2 14172 playback bug...";
	}
    // compare_exchange above proved there is no active job. A joinable worker here is therefore
    // the completed previous job; reap it before assigning the next std::thread.
    if (g_worker.joinable()) g_worker.join();

	g_worker = std::thread([exe, upgradeExe, needsProtocolUpgrade, demoPath]() {
		const std::wstring repaired = DemoProjectStore_GeneratedForSave(
			ProjectGame::Cs2, demoPath, ProjectGenerated::Repaired);
		if (repaired.empty()) {
			SetState(RepairState::Failed, "could not create the demo project folder; playing unrepaired");
			std::lock_guard<std::mutex> lock(g_mx);
			g_resolved = demoPath;
			g_busy.store(false);
			return;
		}

		// Pre-AG2 legacy demos: upgrade schema/entities first, then run the fast decal stripper
		// so the output plays cleanly on current CS2 builds (which reject legacy type-138 decals).
		std::wstring scanInput = demoPath;
		std::wstring upgradedTmp;
		if (needsProtocolUpgrade) {
			upgradedTmp = repaired + L".upgraded.tmp";
			DeleteFileW(upgradedTmp.c_str());
			DeleteFileW(repaired.c_str());
			SetState(RepairState::Repairing, "upgrading legacy demo format...");
			advancedfx::Message("mirv_filmmaker: upgrading legacy demo format...\n");
			// --json selects headless NDJSON mode so the helper never blocks on an interactive
			// "press Enter" exit prompt when spawned under CREATE_NO_WINDOW without a console.
			const int upgradeCode = RunHelper(upgradeExe,
				L"\"" + demoPath + L"\" -o \"" + upgradedTmp + L"\" --force --json");
			if (upgradeCode != 0 || !FileExists(upgradedTmp)) {
				DeleteFileW(upgradedTmp.c_str());
				std::lock_guard<std::mutex> lock(g_mx);
				g_resolved = demoPath;
				g_state = RepairState::Failed;
				g_status = "legacy demo upgrade failed; playing the demo unrepaired";
				advancedfx::Warning("mirv_filmmaker: legacy demo upgrade failed (exit %d); playing unrepaired.\n", upgradeCode);
				g_busy.store(false);
				return;
			}
			scanInput = upgradedTmp;
			SetState(RepairState::Repairing, "finishing demo repair...");
		} else {
			SetState(RepairState::Checking, "checking demo for the CS2 playback bug...");
			advancedfx::Message("mirv_filmmaker: checking demo for the CS2 playback bug...\n");
		}

		// ONE pass: -out parses the whole demo and writes only when something was actually
		// stripped (exit 0 either way; non-zero only on a real failure).
		int repairCode = 0;
		if (!exe.empty()) {
			repairCode = RunHelper(exe, L"-in \"" + scanInput + L"\" -out \"" + repaired + L"\"");
		}
		if (needsProtocolUpgrade) {
			if (repairCode == 0 && !FileExists(repaired) && FileExists(upgradedTmp)) {
				// No legacy decals needed stripping: promote the upgraded copy directly.
				if (!MoveFileExW(upgradedTmp.c_str(), repaired.c_str(), MOVEFILE_REPLACE_EXISTING)) {
					repairCode = 1;
				}
			}
			DeleteFileW(upgradedTmp.c_str());
		}

		std::lock_guard<std::mutex> lock(g_mx);
		std::string invalidWhy;
		if (repairCode == 0 && FileExists(repaired)
				&& !RepairedCopyLooksValid(demoPath, repaired, needsProtocolUpgrade, invalidWhy)) {
			// Never cache or play a copy we could not verify. Delete it so the next attempt starts
			// clean rather than trusting it on filename alone, and fall back to the original.
			DeleteFileW(repaired.c_str());
			DeleteFileW(RepairedMarkerPath(repaired).c_str());
			g_resolved = demoPath;
			g_state = RepairState::Failed;
			g_status = "repair produced an invalid demo (" + invalidWhy + "); playing the original";
			advancedfx::Warning("mirv_filmmaker: %s\n", g_status.c_str());
			g_busy.store(false);
			return;
		}
		if (repairCode == 0 && FileExists(repaired)) {
			WriteRepairedMarker(demoPath, repaired, exe, needsProtocolUpgrade ? upgradeExe : std::wstring());
			g_resolved = repaired;
			g_state = RepairState::Ready;
			g_status = needsProtocolUpgrade ? "legacy demo upgraded and validated" : "demo repaired and validated";
			advancedfx::Message("mirv_filmmaker: %s -> %s\n", g_status.c_str(), WideToUtf8(repaired).c_str());
		} else if (repairCode == 0 && !needsProtocolUpgrade) {
			// No output written == nothing to strip == the demo is already fine. Remember that
			// verdict on disk so the next session never re-scans this demo.
			WriteCleanMarker(demoPath, repaired);
			g_resolved = demoPath;
			g_state = RepairState::Ready;
			g_status = "demo needs no repair";
			advancedfx::Message("mirv_filmmaker: demo needs no repair.\n");
		} else {
			g_resolved = demoPath;
			g_state = RepairState::Failed;
			g_status = "repair failed; playing the demo unrepaired";
			advancedfx::Warning("mirv_filmmaker: demo repair failed; playing unrepaired.\n");
		}
		g_busy.store(false);
	});

	return std::wstring(); // poll again next frame
}

RepairState DemoRepair_State() {
	std::lock_guard<std::mutex> lock(g_mx);
	return g_state;
}

std::string DemoRepair_StatusText() {
	std::lock_guard<std::mutex> lock(g_mx);
	return g_status;
}

std::wstring DemoRepair_ActiveDemo() {
	std::lock_guard<std::mutex> lock(g_mx);
	return g_activeDemo;
}


} // namespace Filmmaker
