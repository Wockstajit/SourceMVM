#include "DemoKeyframes.h"

#include "DemoHeaderReader.h"
#include "DemoHelperProcess.h"
#include "DemoProjectPath.h"
#include "DemoKeyframesMath.h"
#include "DemoProjectStore.h"
#include "DemoRepair.h" // DemoRepair_ResolvePlayable: the source of a rebuild during a session
#include "../Platform/AsyncDurableWriter.h"
#include "../Platform/TextEncoding.h"
#include "../../../Shared/AfxConsole.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace Filmmaker {

namespace {

std::mutex g_mx;
KeyframeState g_state = KeyframeState::Idle;
std::string g_status;
std::wstring g_activeDemo;
std::thread g_worker;
std::atomic<bool> g_busy{ false };
std::atomic<bool> g_cancel{ false };
std::atomic<uint64_t> g_keepOnlyEpoch{ 0 }; // invalidates queued/running async KeepOnly on demo switch/build/reset
HANDLE g_activeJob = nullptr; // guarded by g_mx while RunHelper waits
// The file the engine is playing, as DemoKeyframes_RunFrame last saw it (under g_mx). CS2 opens a
// demo with FILE_SHARE_DELETE, so deleting the copy it plays SUCCEEDS: the copy's .src went with
// it, the playing file no longer resolved to its demo (ResolveDemoProjectPath), the camera path
// took that for a new demo and dropped every marker, and KeepOnly then deleted the demo's fresh
// keyframes as another demo's (mvm_debug 2026-10-17 08:19:34). No slot it plays is ever touched.
std::wstring g_playingFile;

std::wstring PlayingFile() {
	std::lock_guard<std::mutex> lock(g_mx);
	return g_playingFile;
}

bool FileExists(const std::wstring& p) {
	const DWORD a = GetFileAttributesW(p.c_str());
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

unsigned long long FileSize(const std::wstring& p) {
	WIN32_FILE_ATTRIBUTE_DATA fad{};
	if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return 0;
	return ((unsigned long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
}

std::string FileStamp(const std::wstring& p) {
	WIN32_FILE_ATTRIBUTE_DATA fad{};
	if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return std::string();
	const ULONGLONG size = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
	const ULONGLONG mtime = ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32)
		| fad.ftLastWriteTime.dwLowDateTime;
	return std::to_string(size) + ":" + std::to_string(mtime);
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

// Same lookup shape as the repair and info helpers: env override, then the staged layouts
// (cached once per process).
std::wstring FindKeyframesExe() {
	wchar_t over[MAX_PATH];
	const DWORD n = GetEnvironmentVariableW(L"MIRV_FILMMAKER_DEMOKEYFRAMES", over, MAX_PATH);
	if (n > 0 && n < MAX_PATH && FileExists(over)) return std::wstring(over, n);

	static std::mutex s_mx;
	static bool s_probed = false;
	static std::wstring s_cached;
	std::lock_guard<std::mutex> lock(s_mx);
	if (s_probed) return s_cached;

	const std::wstring dir = SelfModuleDir();
	if (!dir.empty()) {
		const wchar_t* rels[] = {
			L"\\FilmmakerDemoKeyframes\\FilmmakerDemoKeyframes.exe",
			L"\\FilmmakerDemoKeyframes.exe",
			L"\\..\\FilmmakerDemoKeyframes\\FilmmakerDemoKeyframes.exe",
		};
		for (const wchar_t* rel : rels) {
			std::wstring cand = dir + rel;
			if (FileExists(cand)) { s_cached = std::move(cand); break; }
		}
	}
	s_probed = true;
	return s_cached;
}

// "<original size:mtime>|<helper size:mtime>|<dense windows>" beside the copy. A copy of a
// re-recorded demo, or one written by an older helper, is rebuilt rather than trusted by name; the
// windows only say where the copy is dense (KeyframeWindows::Format), never whether it is valid.
std::wstring MarkerPath(const std::wstring& copyPath) { return copyPath + L".src"; }

std::string ReadMarker(const std::wstring& copyPath) {
	FILE* f = _wfopen(MarkerPath(copyPath).c_str(), L"rb");
	if (!f) return std::string();
	std::string stored;
	char buf[4096];
	for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) stored.append(buf, n);
	fclose(f);
	return stored;
}

bool MarkerValid(const std::wstring& demoPath, const std::wstring& copyPath, const std::wstring& exePath) {
	const std::string demoStamp = FileStamp(demoPath);
	if (demoStamp.empty()) return false;
	const std::string stored = ReadMarker(copyPath);
	const size_t bar = stored.find('|');
	if (bar == std::string::npos || stored.substr(0, bar) != demoStamp) return false;
	// With no helper on disk an existing copy still beats the slow original.
	const std::string exeStamp = FileStamp(exePath);
	if (exePath.empty() || exeStamp.empty()) return true;
	const size_t bar2 = stored.find('|', bar + 1);
	return stored.substr(bar + 1, bar2 == std::string::npos ? std::string::npos : bar2 - bar - 1) == exeStamp;
}

std::vector<KeyframeWindows::Window> MarkerWindows(const std::wstring& copyPath) {
	const std::string stored = ReadMarker(copyPath);
	const size_t bar = stored.find('|');
	const size_t bar2 = bar == std::string::npos ? bar : stored.find('|', bar + 1);
	if (bar2 == std::string::npos) return {};
	return KeyframeWindows::Parse(stored.substr(bar2 + 1));
}

void WriteMarker(const std::wstring& demoPath, const std::wstring& copyPath, const std::wstring& exePath,
	const std::string& windows) {
	const std::string value = FileStamp(demoPath) + "|" + FileStamp(exePath) + "|" + windows;
	FILE* f = _wfopen(MarkerPath(copyPath).c_str(), L"wb");
	if (!f) return;
	fwrite(value.data(), 1, value.size(), f);
	fclose(f);
	InvalidateDemoProjectPathCache();
}

// Removes one slot and everything a build leaves beside it. False when the slot itself is still
// there (the engine, or another game instance, holds it open).
bool DeleteSlot(const std::wstring& copy) {
	DeleteFileW((copy + L".part").c_str());
	DeleteFileW((copy + L".log").c_str());
	DeleteFileW((copy + L".failed").c_str());
	if (FileExists(copy) && !DeleteFileW(copy.c_str())) return false;
	if (DeleteFileW(MarkerPath(copy).c_str())) InvalidateDemoProjectPathCache();
	return true;
}

void SetState(KeyframeState s, const std::string& text) {
	std::lock_guard<std::mutex> lock(g_mx);
	g_state = s;
	g_status = text;
}

// This process's environment with `name` set to `value`, as a sorted CreateProcess block.
std::vector<wchar_t> EnvironmentWith(const std::wstring& name, const std::wstring& value) {
	std::vector<std::wstring> entries;
	if (LPWCH env = GetEnvironmentStringsW()) {
		for (const wchar_t* p = env; *p; p += wcslen(p) + 1)
			if (_wcsnicmp(p, (name + L"=").c_str(), name.size() + 1) != 0) entries.emplace_back(p);
		FreeEnvironmentStringsW(env);
	}
	entries.push_back(name + L"=" + value);
	std::sort(entries.begin(), entries.end(), [](const std::wstring& a, const std::wstring& b) {
		return _wcsicmp(a.c_str(), b.c_str()) < 0;
	});
	std::vector<wchar_t> block;
	for (const std::wstring& e : entries) block.insert(block.end(), e.c_str(), e.c_str() + e.size() + 1);
	block.push_back(L'\0');
	return block;
}

// The helper's output goes to `logPath`: on failure its last line is "FAILED: <why>". Only that file's
// handle is inherited, never the game's own handles. It runs in a job capped at `capBytes` of
// commit, so it can never take the memory CS2 needs, and the job ends it if the game goes first.
// GOMEMLIMIT (`softLimitMB`) is read by the Go runtime itself, so any helper build collects harder
// before it reaches the cap; a runtime hotfix that ships only the hook still runs the old helper.
int RunHelper(const std::wstring& exe, const std::wstring& args, const std::wstring& logPath,
	unsigned long long capBytes, unsigned long long softLimitMB) {
	if (g_cancel.load()) return -1;
	DemoHelperSlotGuard slot(&g_cancel);
	if (!slot.acquired) return -1;
	std::vector<wchar_t> environment = EnvironmentWith(L"GOMEMLIMIT", std::to_wstring(softLimitMB) + L"MiB");
	std::wstring cmd = L"\"" + exe + L"\" " + args;
	std::vector<wchar_t> buf(cmd.begin(), cmd.end());
	buf.push_back(L'\0');
	SECURITY_ATTRIBUTES inherit{ sizeof(inherit), nullptr, TRUE };
	HANDLE log = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, &inherit,
		CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	STARTUPINFOEXW si{};
	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
	si.StartupInfo.wShowWindow = SW_HIDE;
	std::vector<unsigned char> attributes;
	if (log != INVALID_HANDLE_VALUE) {
		SIZE_T bytes = 0;
		InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
		attributes.resize(bytes);
		auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
		if (InitializeProcThreadAttributeList(list, 1, 0, &bytes) &&
			UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &log, sizeof(log), nullptr, nullptr)) {
			si.lpAttributeList = list;
			si.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
			si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = log;
		}
	}
	PROCESS_INFORMATION pi{};
	// Below normal: it is background work beside a running game. Suspended until it is in its job.
	const bool redirected = si.lpAttributeList != nullptr;
	const BOOL started = CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, redirected,
		CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT
			| (redirected ? EXTENDED_STARTUPINFO_PRESENT : 0),
		environment.data(), nullptr, &si.StartupInfo, &pi);
	if (redirected) DeleteProcThreadAttributeList(si.lpAttributeList);
	if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
	if (!started) return -1;
	HANDLE job = CreateJobObjectW(nullptr, nullptr);
	if (job) {
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
		limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		limit.ProcessMemoryLimit = (SIZE_T)capBytes;
		if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit))
			|| !AssignProcessToJobObject(job, pi.hProcess)) {
			advancedfx::Warning("mirv_filmmaker: scrub keyframes helper runs without its memory cap (error %lu)\n", GetLastError());
			CloseHandle(job);
			job = nullptr;
		}
	}
	bool cancelled = false;
	{
		std::lock_guard<std::mutex> lock(g_mx);
		cancelled = g_cancel.load();
		if (!cancelled) g_activeJob = job ? job : pi.hProcess;
	}
	if (cancelled) {
		if (job) { TerminateJobObject(job, 1); CloseHandle(job); }
		else TerminateProcess(pi.hProcess, 1);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		return -1;
	}
	ResumeThread(pi.hThread);
	WaitForSingleObject(pi.hProcess, INFINITE);
	{
		std::lock_guard<std::mutex> lock(g_mx);
		g_activeJob = nullptr;
	}
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	if (job) CloseHandle(job);
	return g_cancel.load() ? -1 : (int)code;
}

// The last non-empty line of the helper's log, shortened for a console line: "" when there is none.
std::string LastLogLine(const std::wstring& logPath) {
	FILE* f = _wfopen(logPath.c_str(), L"rb");
	if (!f) return std::string();
	std::string text;
	char chunk[4096];
	for (size_t n; (n = fread(chunk, 1, sizeof(chunk), f)) > 0;) {
		text.append(chunk, n);
		if (text.size() > 64 * 1024) text.erase(0, text.size() - 16 * 1024);
	}
	fclose(f);
	while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
	// A Go runtime failure (out of its memory cap) ends in a stack dump; its "fatal error:" line says why.
	const size_t fatal = text.rfind("fatal error: ");
	const size_t start = fatal != std::string::npos ? fatal - 1 : text.find_last_of('\n');
	std::string line = start == std::string::npos ? text : text.substr(start + 1);
	if (fatal != std::string::npos) line = line.substr(0, line.find('\n'));
	if (!line.empty() && line.back() == '\r') line.pop_back();
	if (line.size() > 200) line = line.substr(0, 200) + "...";
	return line;
}

} // namespace

namespace {

unsigned long long LastWrite(const std::wstring& p) {
	WIN32_FILE_ATTRIBUTE_DATA d{};
	if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return 0;
	return (static_cast<unsigned long long>(d.ftLastWriteTime.dwHighDateTime) << 32) | d.ftLastWriteTime.dwLowDateTime;
}

const ProjectGenerated kSlots[2] = { ProjectGenerated::Keyframed, ProjectGenerated::KeyframedB };

std::wstring SlotPath(const std::wstring& demoPath, int slot, bool forSave) {
	return forSave ? DemoProjectStore_GeneratedForSave(ProjectGame::Cs2, demoPath, kSlots[slot])
		: DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, kSlots[slot]);
}

// Newest valid slot: -1 when there is none. A rebuild always writes the newer one with the windows
// the markers needed when it started, so newest is also best covered.
int ReadySlot(const std::wstring& demoPath) {
	if (demoPath.empty()) return -1;
	const std::wstring exe = FindKeyframesExe();
	int best = -1;
	unsigned long long bestTime = 0;
	for (int slot = 0; slot < 2; ++slot) {
		const std::wstring copy = SlotPath(demoPath, slot, false);
		if (copy.empty() || !FileExists(copy) || !MarkerValid(demoPath, copy, exe)) continue;
		const unsigned long long t = LastWrite(MarkerPath(copy));
		if (best < 0 || t > bestTime) { best = slot; bestTime = t; }
	}
	return best;
}

// The engine reports its own spelling of the playing file (forward slashes, its own case).
bool SamePath(const std::wstring& a, const std::wstring& b) {
	if (a.empty() || a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i) {
		const wchar_t ca = a[i] == L'/' ? L'\\' : (wchar_t)towlower(a[i]);
		const wchar_t cb = b[i] == L'/' ? L'\\' : (wchar_t)towlower(b[i]);
		if (ca != cb) return false;
	}
	return true;
}

// Set by a finished build, read by DemoKeyframes_RunFrame on the main thread.
std::atomic<bool> g_announce{ false };
std::wstring g_announceDemo; // guarded by g_mx

// A demo the helper failed on is not rebuilt until the demo or the helper changes. A failing demo
// used to rebuild after every marker change and every reopen, each run loading the whole demo
// beside the game: one crash report shows 12 runs in 15 minutes, then CS2 out of memory. The
// helper's own verdict (exit 1, "FAILED: ...") is kept beside the demo's copies across sessions;
// no room to run (memory, disk) is retried after kRoomRetryMs in the same session.
constexpr unsigned long long kRoomRetryMs = 10 * 60 * 1000;
struct SessionFailure { std::string stamps, why; unsigned long long atMs = 0; };
std::map<std::wstring, SessionFailure> g_sessionFailures; // demo path -> failure, under g_mx

std::string FailureStamps(const std::wstring& demoPath, const std::wstring& exe) {
	return FileStamp(demoPath) + "|" + FileStamp(exe);
}

std::wstring FailureMarkerPath(const std::wstring& demoPath, bool forSave) {
	const std::wstring slot = SlotPath(demoPath, 0, forSave);
	return slot.empty() ? std::wstring() : slot + L".failed";
}

// Why this demo's last build failed, while that still holds; "" when it may be built.
std::string KnownFailure(const std::wstring& demoPath, const std::wstring& exe) {
	const std::string stamps = FailureStamps(demoPath, exe);
	{
		std::lock_guard<std::mutex> lock(g_mx);
		auto it = g_sessionFailures.find(demoPath);
		if (it != g_sessionFailures.end() && it->second.stamps == stamps
			&& GetTickCount64() - it->second.atMs < kRoomRetryMs)
			return it->second.why;
	}
	const std::wstring marker = FailureMarkerPath(demoPath, false);
	FILE* f = marker.empty() ? nullptr : _wfopen(marker.c_str(), L"rb");
	if (!f) return std::string();
	std::string stored;
	char buf[1024];
	for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0 && stored.size() < 8192;) stored.append(buf, n);
	fclose(f);
	const size_t newline = stored.find('\n');
	if (newline == std::string::npos || stored.substr(0, newline) != stamps) return std::string();
	return stored.substr(newline + 1);
}

void RecordFailure(const std::wstring& demoPath, const std::wstring& exe, const std::string& why, bool helperVerdict) {
	const std::string stamps = FailureStamps(demoPath, exe);
	if (helperVerdict) {
		const std::wstring marker = FailureMarkerPath(demoPath, true);
		if (FILE* f = marker.empty() ? nullptr : _wfopen(marker.c_str(), L"wb")) {
			const std::string value = stamps + "\n" + why;
			fwrite(value.data(), 1, value.size(), f);
			fclose(f);
		}
		return;
	}
	std::lock_guard<std::mutex> lock(g_mx);
	g_sessionFailures[demoPath] = { stamps, why, GetTickCount64() };
}

void ForgetFailure(const std::wstring& demoPath) {
	{
		std::lock_guard<std::mutex> lock(g_mx);
		g_sessionFailures.erase(demoPath);
	}
	const std::wstring marker = FailureMarkerPath(demoPath, false);
	if (!marker.empty()) DeleteFileW(marker.c_str());
}

} // namespace

std::wstring DemoKeyframes_ReadyPath(const std::wstring& demoPath) {
	const int slot = ReadySlot(demoPath);
	return slot < 0 ? std::wstring() : SlotPath(demoPath, slot, false);
}

bool DemoKeyframes_HelperAvailable() { return !FindKeyframesExe().empty(); }

void DemoKeyframes_EmbedConvertedSeekPoints(const std::wstring& demoPath) {
	const std::wstring exe = FindKeyframesExe();
	if (exe.empty()) return;
	bool expected = false;
	if (!g_busy.compare_exchange_strong(expected, true)) return;
	struct ReleaseBuildSlot { ~ReleaseBuildSlot() { g_busy.store(false); } } release;
	const unsigned long long bytes = FileSize(demoPath);
	ULARGE_INTEGER disk{};
	if (!GetDiskFreeSpaceExW(demoPath.substr(0, demoPath.find_last_of(L"\\/")).c_str(), &disk, nullptr, nullptr))
		disk.QuadPart = ~0ull;
	MEMORYSTATUSEX memory{ sizeof(memory) };
	if (!GlobalMemoryStatusEx(&memory)) memory.ullAvailPageFile = ~0ull;
	if (!KeyframeHelperBudget::WhyNotEnough(bytes, disk.QuadPart, memory.ullAvailPageFile).empty()) return;

	// Two seconds between native keyframes bounds the seek on first playback while keeping
	// the port compact. The existing background builder can still add the denser editor grid.
	const std::wstring temp = demoPath + L".seek.part";
	const std::wstring log = demoPath + L".seek.log";
	const int code = RunHelper(exe, L"-interval 128 -verify-every 16 \"" + demoPath + L"\" \"" + temp + L"\"", log,
		KeyframeHelperBudget::HardCapBytes(bytes), KeyframeHelperBudget::SoftLimitMB(bytes));
	if (code != 0 || !ReadDemoHeader(temp).ok || FileSize(temp) < bytes ||
		!MoveFileExW(temp.c_str(), demoPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
		DeleteFileW(temp.c_str());
		advancedfx::Warning("mirv_filmmaker: could not write seek points into the converted demo (exit %d).\n", code);
		return;
	}
	DeleteFileW(log.c_str());
}

std::string DemoKeyframes_FindDamage(const std::wstring& demoPath) {
	const std::wstring exe = FindKeyframesExe();
	if (exe.empty()) return {};
	const unsigned long long bytes = FileSize(demoPath);
	const std::wstring log = demoPath + L".check.log";
	const int code = RunHelper(exe, L"-check \"" + demoPath + L"\"", log,
		KeyframeHelperBudget::HardCapBytes(bytes), KeyframeHelperBudget::SoftLimitMB(bytes));
	const std::string said = LastLogLine(log);
	DeleteFileW(log.c_str());
	if (code != 1) return {}; // only exit 1 is a verdict on the demo
	return said.empty() ? "its data cannot be read" : said;
}

// ONE COPY. Every keyframed copy is ~1.8x its demo and nothing ever removed them, so a few weeks
// of demos held gigabytes of copies the user never asked for, and a three-copy LRU still held two
// copies nobody had open. Only the demo being opened keeps one; a demo whose copy was deleted
// rebuilds it in the background the next time it plays.
namespace {
void KeepOnlyImpl(const std::wstring& demoPath, const std::wstring& playingFile, bool asyncCleanup, uint64_t expectedEpoch) {
	auto aborted = [&]() {
		return asyncCleanup && (g_keepOnlyEpoch.load(std::memory_order_acquire) != expectedEpoch
			|| g_busy.load(std::memory_order_acquire)
			|| g_cancel.load(std::memory_order_acquire));
	};
	if (aborted()) return;

	for (const std::wstring& dir : DemoProjectStore_OtherProjectDirectories(ProjectGame::Cs2, demoPath)) {
		if (aborted()) return;
		bool removed = false;
		const std::wstring livePlaying = PlayingFile();
		for (int slot = 0; slot < 2; ++slot) {
			if (aborted()) return;
			const std::wstring copy = dir + L"\\" + ProjectGeneratedFileName(kSlots[slot]);
			if (SamePath(copy, playingFile) || SamePath(copy, livePlaying)) continue;
			// A first build that failed leaves only its .failed marker; opening this demo clears it too.
			if (FileExists(copy) || FileExists(MarkerPath(copy)) || FileExists(copy + L".part") || FileExists(copy + L".failed"))
				removed = DeleteSlot(copy) || removed;
		}
		if (removed)
			advancedfx::Message("mirv_filmmaker: removed the scrub keyframes of another demo (%s)\n",
				WideToUtf8(dir).c_str());
	}

	if (aborted()) return;
	// This demo: the newest valid slot and the one the engine is playing stay. A superseded slot
	// goes once the engine lets go of it (the next RunFrame after the play switches).
	const int ready = ReadySlot(demoPath);
	const std::wstring livePlaying = PlayingFile();
	for (int slot = 0; slot < 2; ++slot) {
		if (slot == ready) continue;
		if (aborted()) return;
		const std::wstring copy = SlotPath(demoPath, slot, false);
		if (copy.empty() || SamePath(copy, playingFile) || SamePath(copy, livePlaying) || !FileExists(copy)) continue;
		if (g_busy.load(std::memory_order_acquire)) continue; // a build may be writing this slot right now
		DeleteSlot(copy);
	}
}
} // namespace

void DemoKeyframes_KeepOnly(const std::wstring& demoPath, const std::wstring& playingFile) {
	// A cleanup still queued for the demo that was open would delete this one's copy.
	g_keepOnlyEpoch.fetch_add(1, std::memory_order_acq_rel);
	KeepOnlyImpl(demoPath, playingFile, false, 0);
}

void DemoKeyframes_Build(const std::wstring& demoPath, const std::wstring& sourcePath,
	const std::vector<int>& markerTicks) {
	if (demoPath.empty() || sourcePath.empty()) return;
	const int ready = ReadySlot(demoPath);
	if (ready >= 0 && KeyframeWindows::Covers(MarkerWindows(SlotPath(demoPath, ready, false)), markerTicks))
		return;
	const std::wstring exe = FindKeyframesExe();
	if (exe.empty()) {
		SetState(KeyframeState::Failed, "FilmmakerDemoKeyframes.exe not found; backward seeks stay slow");
		return;
	}
	const std::string failedBefore = KnownFailure(demoPath, exe);
	if (!failedBefore.empty()) {
		SetState(KeyframeState::Failed, "scrub keyframes not rebuilt for this demo: " + failedBefore);
		return;
	}
	bool expected = false;
	if (!g_busy.compare_exchange_strong(expected, true))
		return; // one build at a time; the next play, prepare or marker change asks again
	g_keepOnlyEpoch.fetch_add(1, std::memory_order_acq_rel);
	if (g_worker.joinable()) g_worker.join();
	{
		std::lock_guard<std::mutex> lock(g_mx);
		g_activeDemo = demoPath;
		g_state = KeyframeState::Building;
		g_status = "building scrub keyframes...";
	}
	const KeyframeWindows::Plan plan = KeyframeWindows::PlanFor(markerTicks);
	// The slot that is not the ready one. The engine may still be playing it (the copy a rebuild
	// superseded, until the demo is reopened): then there is no slot to write, and the next play
	// builds instead. Overwriting it would pull the demo out from under the engine.
	const int target = ready == 0 ? 1 : 0;
	if (SamePath(SlotPath(demoPath, target, false), PlayingFile())) {
		g_busy.store(false);
		SetState(KeyframeState::Idle, "scrub keyframes: the copy being played is in use; reopen the demo to rebuild");
		return;
	}
	g_worker = std::thread([exe, demoPath, sourcePath, plan, target, ready]() {
		const std::wstring copy = SlotPath(demoPath, target, true);
		if (copy.empty()) {
			SetState(KeyframeState::Failed, "could not create the demo project folder");
			g_busy.store(false);
			return;
		}
		// One copy: the other demos' go before the helper writes another few hundred MB.
		DemoKeyframes_KeepOnly(demoPath, PlayingFile());
		if (!DeleteSlot(copy)) {
			SetState(KeyframeState::Failed, "scrub keyframes: the previous copy is still open");
			g_busy.store(false);
			return;
		}
		// Only with room to spare: the helper beside a game that has already used up the PC's
		// memory is what ran CS2 out of it.
		const unsigned long long demoBytes = FileSize(sourcePath);
		ULARGE_INTEGER freeDisk{};
		if (!GetDiskFreeSpaceExW(copy.substr(0, copy.find_last_of(L"\\/")).c_str(), &freeDisk, nullptr, nullptr))
			freeDisk.QuadPart = ~0ull; // unknown: the helper's own write fails cleanly if it is short
		MEMORYSTATUSEX memory{ sizeof(memory) };
		if (!GlobalMemoryStatusEx(&memory)) memory.ullAvailPageFile = ~0ull;
		const std::string noRoom = KeyframeHelperBudget::WhyNotEnough(demoBytes, freeDisk.QuadPart, memory.ullAvailPageFile);
		if (!noRoom.empty()) {
			RecordFailure(demoPath, exe, noRoom + ", retried in 10 minutes", false);
			SetState(KeyframeState::Failed, "scrub keyframes not built: " + noRoom);
			advancedfx::Warning("mirv_filmmaker: scrub keyframes not built: %s\n", noRoom.c_str());
			g_busy.store(false);
			return;
		}
		// Write beside the final name, then swap in: a half-written copy is never visible under
		// the name the next play would pick up.
		const std::wstring temp = copy + L".part";
		const auto t0 = std::chrono::steady_clock::now();
		const std::string windows = KeyframeWindows::Format(plan.windows);
		advancedfx::Message("mirv_filmmaker: building scrub keyframes for %s (dense %s)...\n",
			WideToUtf8(demoPath).c_str(), windows.empty() ? "nowhere yet: no camera markers" : windows.c_str());
		const std::wstring log = copy + L".log";
		std::wstring args = L"-verify-every 16";
		if (!plan.windows.empty())
			args += L" -dense " + Utf8ToWide(windows) + L" -dense-every " + std::to_wstring(plan.step);
		const int code = RunHelper(exe, args + L" \"" + sourcePath + L"\" \"" + temp + L"\"", log,
			KeyframeHelperBudget::HardCapBytes(demoBytes), KeyframeHelperBudget::SoftLimitMB(demoBytes));
		const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		// A player report only said "exit 1" (2026-10-15); the helper's own last line says why.
		const std::string helperSaid = code != 0 ? LastLogLine(log) : std::string();
		DeleteFileW(log.c_str());

		const DemoHeaderInfo src = ReadDemoHeader(sourcePath);
		const DemoHeaderInfo out = ReadDemoHeader(temp);
		std::string why;
		if (code != 0) why = "the helper failed (exit " + std::to_string(code) + (helperSaid.empty() ? "" : ": " + helperSaid) + ")";
		else if (!out.ok) why = "the copy has no readable demo header";
		else if (src.ok && out.map != src.map) why = "the copy names a different map";
		else if (FileSize(temp) < FileSize(sourcePath)) why = "the copy is smaller than its source";
		if (!why.empty()) {
			DeleteFileW(temp.c_str());
			// Exit 1 is the helper's verdict on this demo (its checks failed): the same demo and
			// helper fail again. Anything else may pass later: exit 3 is a read or write that failed
			// (the disk filled up after the check), exit 2 is out of its memory cap or killed.
			RecordFailure(demoPath, exe, why + (code == 1 ? "; not retried until the demo or the helper changes"
				: ", retried in 10 minutes"), code == 1);
			SetState(KeyframeState::Failed, "scrub keyframes failed: " + why);
			advancedfx::Warning("mirv_filmmaker: scrub keyframes failed: %s\n", why.c_str());
			g_busy.store(false);
			return;
		}
		ForgetFailure(demoPath);
		DeleteFileW(MarkerPath(copy).c_str());
		if (!MoveFileExW(temp.c_str(), copy.c_str(), MOVEFILE_REPLACE_EXISTING)) {
			DeleteFileW(temp.c_str());
			SetState(KeyframeState::Failed, "scrub keyframes: could not replace the previous copy (in use?)");
			g_busy.store(false);
			return;
		}
		WriteMarker(demoPath, copy, exe, windows);
		// The slot this one supersedes goes now unless the engine is playing it; then it goes once
		// the engine lets go of it (DemoKeyframes_KeepOnly from the next play). Its open handle does
		// not stop the delete (see g_playingFile).
		if (ready >= 0) {
			const std::wstring superseded = SlotPath(demoPath, ready, false);
			if (!SamePath(superseded, PlayingFile())) DeleteSlot(superseded);
		}
		char text[200];
		snprintf(text, sizeof(text), "scrub keyframes ready (%.0f s, %.0f MB%s); used from the next play of this demo",
			secs, (double)FileSize(copy) / 1e6, windows.empty() ? "" : ", dense around the camera markers");
		SetState(KeyframeState::Ready, text);
		advancedfx::Message("mirv_filmmaker: %s\n", text);
		{
			std::lock_guard<std::mutex> lock(g_mx);
			g_announceDemo = demoPath;
		}
		g_announce.store(true);
		g_busy.store(false);
	});
}

bool DemoKeyframes_RunFrame(const std::wstring& demoPath, const std::wstring& playingFile,
	const std::vector<int>& markerTicks, bool renderJobActive) {
	// Markers settle before a rebuild starts: placing five keys must not start five builds.
	constexpr unsigned long long kSettleMs = 5000;
	static std::wstring s_demo, s_playing;
	static std::vector<int> s_ticks;
	static unsigned long long s_changedAtMs = 0;
	const unsigned long long now = GetTickCount64();
	{
		std::lock_guard<std::mutex> lock(g_mx);
		if (g_playingFile != playingFile) g_playingFile = playingFile;
	}

	if (!SamePath(demoPath, s_demo) || !SamePath(playingFile, s_playing)) {
		// A new demo, or the same demo on its other slot: the open-time build already covered the
		// markers saved with it, so only later changes count. Tidy what the engine just let go of.
		const bool sameDemo = SamePath(demoPath, s_demo);
		s_demo = demoPath;
		s_playing = playingFile;
		const uint64_t epoch = g_keepOnlyEpoch.fetch_add(1, std::memory_order_acq_rel) + 1;
		if (!sameDemo) { s_ticks = markerTicks; s_changedAtMs = 0; }
		if (!demoPath.empty()) {
			// Offload multi-hundred-MB stale copy cleanup so demo open/switch never stalls the main thread.
			AsyncDurableWriter_EnqueueCustom(L"keyframes.keeponly", [demoPath, playingFile, epoch]() {
				KeepOnlyImpl(demoPath, playingFile, true, epoch);
			});
		}
	}
	if (demoPath.empty()) return false;
	if (markerTicks != s_ticks) {
		s_ticks = markerTicks;
		s_changedAtMs = now;
	}

	if (s_changedAtMs != 0 && now - s_changedAtMs >= kSettleMs && !renderJobActive && !g_busy.load()) {
		s_changedAtMs = 0;
		const int ready = ReadySlot(demoPath);
		if (ready < 0 || !KeyframeWindows::Covers(MarkerWindows(SlotPath(demoPath, ready, false)), markerTicks)) {
			const std::wstring source = DemoRepair_ResolvePlayable(demoPath);
			if (!source.empty()) DemoKeyframes_Build(demoPath, source, markerTicks);
		}
	}

	if (g_announce.load()) {
		std::wstring finished;
		{
			std::lock_guard<std::mutex> lock(g_mx);
			finished = g_announceDemo;
		}
		g_announce.store(false);
		// Only worth saying while that demo is open on something other than the new copy.
		const std::wstring copy = DemoKeyframes_ReadyPath(demoPath);
		if (SamePath(finished, demoPath) && !SamePath(copy, playingFile)) {
			advancedfx::Message("mirv_filmmaker: finer scrub keyframes are ready for this demo -- used the next time it opens"
				" (mirv_filmmaker keyframes switch to reload onto them now).\n");
			return true;
		}
	}
	return false;
}

KeyframeState DemoKeyframes_State() {
	std::lock_guard<std::mutex> lock(g_mx);
	return g_state;
}

std::string DemoKeyframes_StatusText() {
	std::lock_guard<std::mutex> lock(g_mx);
	return g_status;
}

void DemoKeyframes_Reset() {
	g_keepOnlyEpoch.fetch_add(1, std::memory_order_acq_rel);
	g_cancel.store(true);
	{
		std::lock_guard<std::mutex> lock(g_mx);
		if (g_activeJob) {
			if (!TerminateJobObject(g_activeJob, 1))
				TerminateProcess(g_activeJob, 1);
		}
	}
	if (g_worker.joinable()) g_worker.join();
	g_cancel.store(false);
	g_busy.store(false);
	std::lock_guard<std::mutex> lock(g_mx);
	g_state = KeyframeState::Idle;
	g_status.clear();
	g_activeDemo.clear();
}

void DemoKeyframes_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	(void)argc;
	(void)args;
	std::wstring active;
	{
		std::lock_guard<std::mutex> lock(g_mx);
		active = g_activeDemo;
	}
	advancedfx::Message("%s keyframes [switch]: %s%s%s\n  helper: %s\n"
		"  switch: reload the open demo onto its newest finished copy, at the next pause (never automatic)\n", cmd,
		DemoKeyframes_StatusText().empty() ? "idle" : DemoKeyframes_StatusText().c_str(),
		active.empty() ? "" : " -- ", WideToUtf8(active).c_str(),
		DemoKeyframes_HelperAvailable() ? "found" : "MISSING (FilmmakerDemoKeyframes.exe)");
}


} // namespace Filmmaker
