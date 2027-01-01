#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "RenderBlender.h"
#include "RenderBlenderMath.h"
#include "RenderQueue.h"
#include "RenderSceneCapture.h"
#include "../Filmmaker.h"

#include "RenderCommand.h"
#include "RenderOutput.h"
#include "RenderRange.h"
#include "RenderResolution.h"
#include "RenderSessionDriver.h"
#include "../Demo/PlayingDemoPath.h"
#include "../Movie/CameraBridge.h"
#include "../Platform/JsonBuilder.h"
#include "../Platform/TextEncoding.h"
#include "../Cosmetics/CosmeticOverrideSystem.h"
#include "../../WrpConsole.h"
#include "../../../Shared/AfxConsole.h"
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <imgui.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <winver.h>
#pragma comment(lib, "version.lib")

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <locale>
#include <stdexcept>
#include <utility>
#include <mutex>
#include <thread>
#include <vector>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

namespace Area = RenderBlenderArea;

struct DiscoverySnapshot {
	std::wstring repo;
	std::wstring blender;
	std::wstring vrf;
	std::wstring cs2;
	std::wstring mapData;
	std::wstring cacheDir;
	std::string cacheDirUtf8;
	bool toolsReady = false;
	std::string toolsNote;
};

std::wstring g_selectionDemo;
std::mutex g_mx;
RenderBlenderState g_state;
std::wstring g_blenderExeOverride;
std::wstring g_vrfExeOverride;
std::wstring g_cacheDirOverride;
std::thread g_discoveryThread;
std::condition_variable g_discoveryCv;
std::atomic<bool> g_discoveryShutdown{ false };
bool g_discoveryStarted = false;
bool g_discoveryRunning = false;
bool g_discoveryRerun = false;
bool g_discoveryComplete = false;
uint64_t g_discoveryGen = 0;
DiscoverySnapshot g_discovery;
std::thread g_worker;
std::atomic<bool> g_cancel{ false };
// Main thread only. The importer waits for this exact recorder job to restore
// the workspace, and never issues console commands to another game session.
std::function<void()> g_afterCapture;
std::string g_ownedTake;

std::string JsonQuote(const std::string& s) {
	return "\"" + JsonBuilder::Escape(s) + "\"";
}

bool FileExistsW(const std::wstring& p) {
	if (p.empty()) return false;
	const DWORD a = GetFileAttributesW(p.c_str());
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool DirExistsW(const std::wstring& p) {
	if (p.empty()) return false;
	const DWORD a = GetFileAttributesW(p.c_str());
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring GetEnvW(const wchar_t* name) {
	wchar_t buf[32768];
	const DWORD n = GetEnvironmentVariableW(name, buf, (DWORD)_countof(buf));
	if (n == 0 || n >= _countof(buf)) return {};
	return std::wstring(buf, n);
}

std::wstring SelfModuleDirW() {
	HMODULE hm = nullptr;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCWSTR)&SelfModuleDirW, &hm))
		return {};
	wchar_t buf[MAX_PATH];
	const DWORD n = GetModuleFileNameW(hm, buf, MAX_PATH);
	if (n == 0 || n >= MAX_PATH) return {};
	std::wstring p(buf, n);
	const size_t slash = p.find_last_of(L"\\/");
	return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash);
}

std::wstring Cs2RootDirW() {
	wchar_t buf[MAX_PATH];
	const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
	if (n == 0 || n >= MAX_PATH) return {};
	// cs2.exe lives at <CS2>/game/bin/win64/cs2.exe -> go up 4 levels to <CS2>.
	std::filesystem::path exePath(std::wstring(buf, n));
	std::filesystem::path root = exePath.parent_path().parent_path().parent_path().parent_path();
	if (FileExistsW((root / L"game" / L"csgo" / L"gameinfo.gi").wstring()))
		return root.wstring();
	return {};
}

std::wstring FindRepoRootW() {
	const std::wstring env = GetEnvW(L"SOURCEMVM_REPO");
	if (!env.empty() && FileExistsW(env + L"\\Python\\blender\\blender_take.py"))
		return env;
	std::filesystem::path cur(SelfModuleDirW());
	for (int depth = 0; depth < 7 && !cur.empty(); ++depth) {
		if (FileExistsW((cur / L"Python" / L"blender" / L"blender_take.py").wstring()))
			return cur.wstring();
		if (cur == cur.parent_path()) break;
		cur = cur.parent_path();
	}
	return {};
}

// The importer needs Blender 5.0 or newer (require_blender in blender_take.py).
bool IsSupportedBlenderW(const std::wstring& exe) {
	DWORD ignored = 0;
	const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &ignored);
	if (!size) return false;
	std::vector<BYTE> data(size);
	VS_FIXEDFILEINFO* info = nullptr;
	UINT length = 0;
	return GetFileVersionInfoW(exe.c_str(), 0, size, data.data())
		&& VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length)
		&& length >= sizeof(*info) && HIWORD(info->dwFileVersionMS) >= 5;
}

std::wstring FindBlenderExeW(const std::wstring& overridePath, const std::atomic<bool>& cancel) {
	if (FileExistsW(overridePath)) return overridePath;
	const std::wstring env = GetEnvW(L"SOURCEMVM_BLENDER");
	if (FileExistsW(env)) return env;
	const wchar_t* cands[] = {
		L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Blender\\blender.exe",
		L"C:\\Program Files\\Blender Foundation\\Blender 5.3\\blender.exe",
		L"C:\\Program Files\\Blender Foundation\\Blender 5.0\\blender.exe",
	};
	for (const wchar_t* c : cands) {
		if (cancel.load(std::memory_order_relaxed)) return {};
		if (IsSupportedBlenderW(c)) return c;
	}
	// Scan Program Files\Blender Foundation for any installed version.
	std::error_code ec;
	const std::filesystem::path bf(L"C:\\Program Files\\Blender Foundation");
	if (std::filesystem::is_directory(bf, ec)) {
		std::wstring best;
		for (const auto& entry : std::filesystem::directory_iterator(bf, ec)) {
			if (cancel.load(std::memory_order_relaxed)) return {};
			if (!entry.is_directory()) continue;
			std::wstring exe = (entry.path() / L"blender.exe").wstring();
			if (exe > best && IsSupportedBlenderW(exe)) best = exe;
		}
		if (!best.empty()) return best;
	}
	return {};
}

std::wstring FindVrfExeW(const std::wstring& repoRoot, const std::wstring& overridePath) {
	if (FileExistsW(overridePath)) return overridePath;
	const std::wstring env = GetEnvW(L"SOURCEMVM_VRF_CLI");
	if (FileExistsW(env)) return env;
	const std::wstring selfDir = SelfModuleDirW();
	std::vector<std::wstring> cands;
	if (!selfDir.empty()) {
		cands.push_back(selfDir + L"\\Source2Viewer-CLI.exe");
		cands.push_back(selfDir + L"\\vrf\\Source2Viewer-CLI.exe");
	}
	if (!repoRoot.empty()) {
		std::filesystem::path rp(repoRoot);
		cands.push_back((rp / L"Source2Viewer-CLI.exe").wstring());
		cands.push_back((rp.parent_path() / L"ValveResourceFormat-upstream" / L"CLI" / L"bin" / L"Release" / L"Source2Viewer-CLI.exe").wstring());
		cands.push_back((rp.parent_path() / L"ValveResourceFormat" / L"CLI" / L"bin" / L"Release" / L"Source2Viewer-CLI.exe").wstring());
	}
	for (const std::wstring& c : cands)
		if (FileExistsW(c)) return c;
	return {};
}

std::wstring FindMapDataToolW(const std::wstring& repoRoot) {
	const std::wstring selfDir = SelfModuleDirW();
	if (!selfDir.empty()) {
		if (FileExistsW(selfDir + L"\\MapDataTool.exe")) return selfDir + L"\\MapDataTool.exe";
	}
	if (!repoRoot.empty()) {
		const std::wstring p = repoRoot + L"\\build\\x64-source2-release\\AfxHookSource2\\Release\\MapDataTool.exe";
		if (FileExistsW(p)) return p;
	}
	return {};
}

std::wstring DefaultCacheDirW(const std::wstring& overridePath) {
	if (!overridePath.empty()) return overridePath;
	const auto cache = GetEnvW(L"SOURCEMVM_BLENDER_CACHE");
	if (!cache.empty()) return cache;
	const std::wstring localApp = GetEnvW(L"LOCALAPPDATA");
	if (!localApp.empty()) return localApp + L"\\SourceMVM\\blender-cache";
	return L"C:\\SourceMVM\\blender-cache";
}

std::wstring DefaultOutputDirW(const std::wstring& cacheDir) {
	const auto folder = GetEnvW(L"SOURCEMVM_BLENDER_OUTPUT");
	if (!folder.empty()) return folder;
	const RenderOutputSettings& out = RenderOutputSettingsRef();
	if (!out.folder.empty()) return out.folder;
	wchar_t docs[MAX_PATH]{};
	if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, docs)) && docs[0])
		return std::wstring(docs) + L"\\SourceMVM\\Blender";
	return cacheDir + L"\\exports";
}

std::string CurrentMapShortName() {
	if (!g_pEngineToClient) return {};
	const auto demo = g_pEngineToClient->GetDemoFile();
	if (!demo || !(demo->IsPlayingDemo() || demo->IsDemoPaused())) return {};
	const char* raw = g_pEngineToClient->GetLevelNameShort();
	if (!raw || !*raw) return {};
	std::string s(raw);
	const size_t slash = s.find_last_of("\\/");
	if (slash != std::string::npos) s = s.substr(slash + 1);
	if (s.size() > 4 && 0 == _stricmp(s.c_str() + s.size() - 4, ".vpk")) s.resize(s.size() - 4);
	if (s.empty() || s.size() > 200 || s.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") != std::string::npos)
		return {};
	return s;
}

uint64_t CurrentSpectatedSteamId() {
	return CosmeticsRef().CurrentSpectatedSteamId();
}

std::string TimestampSuffix() {
	std::time_t t = std::time(nullptr);
	std::tm tm{};
	localtime_s(&tm, &t);
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d_%02d-%02d-%02d",
		tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
	return buf;
}

bool ResolutionForPreset(int preset, int& outW, int& outH) {
	switch (preset) {
	case 1: outW = 960; outH = 540; return true;
	case 2: outW = 640; outH = 360; return true;
	case 3: outW = 1280; outH = 720; return true;
	case 4: outW = 1920; outH = 1080; return true;
	default: {
		unsigned w = 0, h = 0;
		if (RenderResolution_SwapChainSize(w, h) && w >= 320 && h >= 240) {
			outW = (int)w; outH = (int)h;
			return true;
		}
		return false;
	}
	}
}

int MaxTextureForQuality(int quality) {
	switch (quality) {
	case 0: return 1024;
	case 2: return 4096;
	default: return 2048;
	}
}

void RefreshMapLocked() {
	const auto map = CurrentMapShortName();
	if (map != g_state.mapName || (g_state.areaCenterSet && g_selectionDemo != CurrentDemoPath())) {
		g_state.areaCenterSet = g_state.areaPreview = false;
		std::fill_n(g_state.areaCenter, 3, 0.0f);
		g_selectionDemo.clear();
		g_state.mapName = map;
		// Never silently switch a previously scoped export to a wider mode.
	}
}

DiscoverySnapshot RunToolDiscovery(const std::wstring& blenderOverride, const std::wstring& vrfOverride,
	const std::wstring& cacheOverride, const std::atomic<bool>& cancel) {
	DiscoverySnapshot out;
	out.cacheDir = DefaultCacheDirW(cacheOverride);
	out.cacheDirUtf8 = WideToUtf8(out.cacheDir);
	out.repo = FindRepoRootW();
	out.blender = FindBlenderExeW(blenderOverride, cancel);
	if (cancel.load(std::memory_order_relaxed)) return out;
	out.vrf = FindVrfExeW(out.repo, vrfOverride);
	out.cs2 = Cs2RootDirW();
	out.mapData = FindMapDataToolW(out.repo);
	if (out.blender.empty()) {
		out.toolsReady = false;
		out.toolsNote = "Blender 5.0 or newer was not found. Install it to its default folder, or export from the launcher: Advanced > Blender.";
	} else if (out.vrf.empty()) {
		out.toolsReady = false;
		out.toolsNote = "Source 2 Viewer CLI was not found. Export from the launcher, where you can choose it: Advanced > Blender.";
	} else if (out.repo.empty()) {
		out.toolsReady = false;
		out.toolsNote = "SourceMVM's Blender scripts were not found. Start CS2 with GO in the launcher, or reinstall SourceMVM.";
	} else if (out.cs2.empty()) {
		out.toolsReady = false;
		out.toolsNote = "The CS2 install folder was not found.";
	} else {
		out.toolsReady = true;
		out.toolsNote = "Ready. Blender, Source 2 Viewer and CS2 were found.";
	}
	return out;
}

void ApplyDiscoveryLocked(DiscoverySnapshot&& snap) {
	g_discovery = std::move(snap);
	g_state.cacheDir = g_discovery.cacheDirUtf8;
	g_state.toolsReady = g_discovery.toolsReady;
	g_state.toolsNote = g_discovery.toolsNote;
	g_discoveryComplete = true;
}

// Schedules one-shot background tool discovery without touching the filesystem on the main thread.
// Caller must hold g_mx and join `outFinishedThread` (if joinable) AFTER releasing g_mx.
void StartDiscoveryLocked(bool force, std::thread& outFinishedThread) {
	if (g_discoveryShutdown.load(std::memory_order_acquire)) return;
	if (!force && g_discoveryStarted) return;
	if (force) ++g_discoveryGen;
	g_discoveryStarted = true;
	if (g_discoveryRunning) {
		g_discoveryRerun = true;
		return;
	}
	if (g_discoveryThread.joinable())
		outFinishedThread = std::move(g_discoveryThread);
	if (!g_discoveryComplete && g_state.toolsNote.empty())
		g_state.toolsNote = "Checking Blender and Source 2 Viewer...";
	g_discoveryRunning = true;
	g_discoveryThread = std::thread([]() {
		for (;;) {
			std::wstring blenderOv, vrfOv, cacheOv;
			uint64_t gen = 0;
			{
				std::lock_guard<std::mutex> lk(g_mx);
				g_discoveryRerun = false;
				blenderOv = g_blenderExeOverride;
				vrfOv = g_vrfExeOverride;
				cacheOv = g_cacheDirOverride;
				gen = g_discoveryGen;
			}
			if (g_discoveryShutdown.load(std::memory_order_acquire)) break;
			DiscoverySnapshot snap = RunToolDiscovery(blenderOv, vrfOv, cacheOv, g_discoveryShutdown);
			{
				std::lock_guard<std::mutex> lk(g_mx);
				if (gen == g_discoveryGen && !g_discoveryShutdown.load(std::memory_order_acquire))
					ApplyDiscoveryLocked(std::move(snap));
				if (!g_discoveryRerun || g_discoveryShutdown.load(std::memory_order_acquire)) {
					g_discoveryRunning = false;
					g_discoveryCv.notify_all();
					return;
				}
			}
		}
		std::lock_guard<std::mutex> lk(g_mx);
		g_discoveryRunning = false;
		g_discoveryCv.notify_all();
	});
}

// Synchronous wait/refresh used ONLY by explicit user commands (`render blender start` or status).
// Never called from the per-frame HUD state JSON path.
void EnsureDiscoveryReadySync(bool force) {
	std::thread finishedThread;
	{
		std::unique_lock<std::mutex> lk(g_mx);
		if (force) StartDiscoveryLocked(true, finishedThread);
		else if (!g_discoveryStarted) StartDiscoveryLocked(false, finishedThread);
		g_discoveryCv.wait(lk, []() { return !g_discoveryRunning; });
		if (g_discoveryThread.joinable() && !finishedThread.joinable())
			finishedThread = std::move(g_discoveryThread);
	}
	if (finishedThread.joinable()) finishedThread.join();
}

std::wstring QuoteArg(const std::wstring& value) {
	// All paths here are local filenames. Reject quotes and double trailing
	// backslashes so Windows doesn't consume the closing quote.
	if (value.find_first_of(L"\"\r\n") != std::wstring::npos)
		throw std::invalid_argument("Invalid character in Blender path.");
	const size_t slash = value.find_last_not_of(L'\\');
	const size_t trailing = slash == std::wstring::npos ? value.size() : value.size() - 1 - slash;
	return L"\"" + value + std::wstring(trailing, L'\\') + L"\"";
}

std::wstring AreaArguments(const RenderBlenderState& s, bool powerShell) {
	std::wostringstream v;
	v.imbue(std::locale::classic());
	// Enough digits for a round-trip of the exact floats used by the overlay.
	v << std::fixed << std::setprecision(9);
	const wchar_t sep = powerShell ? L',' : L' ';
	v << (powerShell ? L" -AreaCenterCsv xyz:" : L" --area-center ")
	  << s.areaCenter[0] << sep << s.areaCenter[1] << sep << s.areaCenter[2]
	  << (powerShell ? L" -AreaRadiusMetres " : L" --area-radius ") << s.areaRadiusMetres;
	return v.str();
}

const wchar_t* WorkspaceCamera(RenderCameraSource source) {
	switch (source) {
	case RenderCameraSource::CurrentViewer: return L"currentViewer";
	case RenderCameraSource::Pov: return L"pov";
	case RenderCameraSource::ThirdPerson: return L"thirdPerson";
	case RenderCameraSource::FreeCamera: return L"freeCamera";
	case RenderCameraSource::CameraPath: return L"cameraPath";
	case RenderCameraSource::FollowCamera: return L"followCamera";
	}
	return L"";
}

bool StartNativeCapture(const std::wstring& folder, int fps, uint64_t pov, std::string& error) {
	// Start() snapshots these settings synchronously into its own RenderJob.
	// Never persist our temporary output, passes, HUD, scene flags or POV. The
	// user's range, camera source and path extension remain entirely untouched.
	struct Restore {
		RenderOutputSettings output = RenderOutputSettingsRef();
		RenderPasses passes = RenderPassesRef();
		bool scene = RenderSceneCapture_Enabled();
		uint64_t viewer = RenderSceneCapture_Pov();
		~Restore() {
			RenderOutputSettingsRef() = std::move(output);
			RenderPassesRef() = std::move(passes);
			RenderSceneCapture_SetEnabled(scene, viewer);
		}
	} restore;
	auto& output = RenderOutputSettingsRef();
	output.folder = folder;
	output.project = "Blender";
	output.format = RenderOutputFormat::Mp4;
	output.fps = fps;
	auto& passes = RenderPassesRef();
	passes.hud = RenderHudMode::None;
	passes.killFeed = passes.keySky = false;
	passes.cameraData = true;
	passes.passes = {{PassType::Beauty, VisibleElements::Everything},
		{PassType::Matte, VisibleElements::OnlyWeapon}, {PassType::Beauty, VisibleElements::WithoutEffects}};
	RenderSceneCapture_SetEnabled(true, pov);
	return RenderSessionDriver_Start(error);
}

void FailExport(std::string reason) {
	std::lock_guard<std::mutex> lk(g_mx);
	g_state.running = false;
	g_state.percent = 0;
	g_state.phase = g_cancel.load() ? "Export canceled." : "Export failed.";
	g_state.lastError = std::move(reason);
}

void StartWorker(std::function<void()> task) {
	try {
		g_worker = std::thread([work = std::move(task)] {
			try {
				work();
			} catch (const std::exception& e) {
				FailExport(e.what());
			} catch (...) {
				FailExport("Unexpected failure preparing Blender export.");
			}
		});
	} catch (const std::exception& e) {
		FailExport(e.what());
	}
}

int RunTrackedProcess(const std::wstring& exe, const std::wstring& cmdLine, const std::wstring& cancelFilePath,
		std::string& outLastLine, std::string& outTail) {
	SECURITY_ATTRIBUTES sa{};
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = TRUE;

	HANDLE readPipe = nullptr, writePipe = nullptr;
	if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return -1;
	SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

	// The cancel marker is a per-child argument, never a change to the game process environment.

	std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
	buf.push_back(L'\0');

	STARTUPINFOW si{};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	si.hStdOutput = writePipe;
	si.hStdError = writePipe;
	si.hStdInput = nullptr;

	PROCESS_INFORMATION pi{};
	if (!CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, TRUE,
			CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED,
			nullptr, nullptr, &si, &pi)) {
		CloseHandle(readPipe);
		CloseHandle(writePipe);
		return -1;
	}
	CloseHandle(writePipe);

	HANDLE job = CreateJobObjectW(nullptr, nullptr);
	if (job) {
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
		limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit))
			|| !AssignProcessToJobObject(job, pi.hProcess)) {
			CloseHandle(job);
			job = nullptr;
		}
	}
	// Never start an untracked helper. All cancellation is confined to the
	// disposable export job, never to Blender sessions or the game itself.
	if (!job || g_cancel.load() || ResumeThread(pi.hThread) == DWORD(-1)) {
		if (job) CloseHandle(job);
		else TerminateProcess(pi.hProcess, 1); // this newly-created suspended process only
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		CloseHandle(readPipe);
		return g_cancel.load() ? -2 : -1;
	}
	CloseHandle(pi.hThread);
	struct Cleanup {
		HANDLE job, process, pipe;
		~Cleanup() { CloseHandle(job); CloseHandle(process); CloseHandle(pipe); }
	} cleanup{job, pi.hProcess, readPipe};

	std::string pending;
	char chunk[4096];
	ULONGLONG requested = 0;
	for (;;) {
		if (g_cancel.load()) {
			if (!requested) {
				requested = GetTickCount64();
				HANDLE marker = CreateFileW(cancelFilePath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
					nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (marker != INVALID_HANDLE_VALUE) CloseHandle(marker);
			} else if (GetTickCount64() - requested >= 5000) {
				// An unresponsive converter may not have reached another checkpoint.
				TerminateJobObject(job, 1);
				WaitForSingleObject(pi.hProcess, 1000);
				return -2;
			}
		}
		DWORD available = 0, got = 0;
		if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr) || !available) {
			const DWORD status = WaitForSingleObject(pi.hProcess, 35);
			if (status == WAIT_FAILED) return -1;
			if (status == WAIT_OBJECT_0) {
				if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr) || !available) break;
			} else continue;
		}
		if (!ReadFile(readPipe, chunk, std::min<DWORD>(available, sizeof(chunk)), &got, nullptr) || !got) continue;
		pending.append(chunk, got);
		if (pending.size() > 16384) pending.erase(0, pending.size() - 16384);
		outTail.append(chunk, got);
		if (outTail.size() > 4000) outTail.erase(0, outTail.size() - 4000);
		size_t nl;
		while ((nl = pending.find('\n')) != std::string::npos) {
			std::string line = pending.substr(0, nl);
			pending.erase(0, nl + 1);
			while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
			if (line.empty()) continue;
			if (line.rfind("SourceMVM:", 0) == 0 || line.rfind("Launching CS2", 0) == 0 || line.rfind("Demo ready", 0) == 0) {
				outLastLine = line;
				std::lock_guard<std::mutex> lk(g_mx);
				g_state.phase = line;
				if (line.find("Loading") != std::string::npos) g_state.percent = std::max(g_state.percent, 15);
				else if (line.find("Preparing map") != std::string::npos) g_state.percent = std::max(g_state.percent, 30);
				else if (line.find("Preparing surface") != std::string::npos) g_state.percent = std::max(g_state.percent, 55);
				else if (line.find("Preparing recorded") != std::string::npos) g_state.percent = std::max(g_state.percent, 72);
				else if (line.find("Finalizing") != std::string::npos) g_state.percent = std::max(g_state.percent, 88);
				else if (line.find("Saved") != std::string::npos) g_state.percent = 98;
			}
		}
	}
	DWORD exitCode = 1;
	if (!GetExitCodeProcess(pi.hProcess, &exitCode)) return -1;
	return g_cancel.load() ? -2 : (int)exitCode;
}

void StartExportJob() {
	RenderBlenderState snap;
	std::wstring blender, vrf, repo, cs2, mapData, cacheDir, outDir, demoPath;
	int inTick = 0, outTick = 0, w = 0, h = 0;
	uint64_t steamId = 0;
	std::wstring camera;
	EnsureDiscoveryReadySync(true);
	{
		std::lock_guard<std::mutex> lk(g_mx);
		if (g_state.running) return;
		auto reject = [](const char* message) {
			g_state.lastError = message;
			advancedfx::Warning("mirv_filmmaker render blender: %s\n", message);
		};
		if (Render_IsJobActive() || RenderSessionDriver_IsActive() || RenderQueue_Running())
			return reject("Finish or cancel the current render queue first.");
		RefreshMapLocked();
		if (!g_state.toolsReady) {
			g_state.lastError = g_state.toolsNote;
			advancedfx::Warning("mirv_filmmaker render blender: %s\n", g_state.toolsNote.c_str());
			return;
		}
		if (g_state.mapName.empty()) {
			g_state.lastError = "No map is currently loaded in CS2.";
			advancedfx::Warning("mirv_filmmaker render blender: %s\n", g_state.lastError.c_str());
			return;
		}
		snap = g_state;
		repo = g_discovery.repo;
		blender = g_discovery.blender;
		vrf = g_discovery.vrf;
		cs2 = g_discovery.cs2;
		mapData = g_discovery.mapData;
		cacheDir = g_discovery.cacheDir;
		outDir = DefaultOutputDirW(cacheDir);
		if (snap.lighting < 2 && mapData.empty())
			return reject("Baked and authored lighting need the CS2 runtime's MapDataTool. Reinstall the runtime, or choose Basic lighting.");
		if (!FileExistsW(cs2 + L"\\game\\csgo\\maps\\" + Utf8ToWide(snap.mapName) + L".vpk"))
			return reject("This map is not in CS2's own maps folder. Export Workshop maps from the launcher: Advanced > Blender.");
		const auto scope = Area::ExportScope(snap.mode, snap.mapScope);
		if (scope < 0) return reject("Invalid export scope.");
		if (scope == Area::Selected && (!snap.areaCenterSet ||
			!Area::ValidCenter(snap.areaCenter[0], snap.areaCenter[1], snap.areaCenter[2]) ||
			!Area::ValidRadius(snap.areaRadiusMetres)))
			return reject("Set a valid map area from the camera before exporting.");
		if (!ResolutionForPreset(snap.resPreset, w, h))
			return reject("The game resolution is not available yet.");
		if (snap.mode == 2) {
			demoPath = ResolvePlayingDemoPath();
			if (!FileExistsW(demoPath)) return reject("The active demo could not be verified.");
			if (!Render_IsModalOpen()) return reject("Open the Render workspace before starting a recording.");
			unsigned actualW = 0, actualH = 0;
			if (!RenderResolution_SwapChainSize(actualW, actualH) || w != int(actualW) || h != int(actualH))
				return reject("Native recording uses the game's resolution. Match it or select Game.");
			RenderRange range;
			if (!Render_ResolveRangeForDisplay(range) || !range.Valid())
				return reject("Set a valid In/Out range before recording.");
			inTick = range.startTick;
			outTick = range.endTickExclusive;
			int ds = 0, de = 0;
			const bool bounds = Render_GetDemoBounds(ds, de);
			if (inTick < 64 || (bounds && (inTick - 64 < ds || outTick > de)))
				return reject("Keep the range in the demo with at least 64 ticks for pre-roll.");
			const auto source = Render_GetCameraSource();
			camera = WorkspaceCamera(source);
			if (camera.empty()) return reject("Unsupported camera source.");
			if (source == RenderCameraSource::Pov) {
				steamId = CurrentSpectatedSteamId();
				if (!steamId) return reject("Pick a valid spectated player before recording a POV.");
			}
		}

		g_cancel.store(false);
		g_state.running = true;
		g_state.percent = 5;
		g_state.phase = "Starting Blender export...";
		g_state.lastError.clear();
	}

	if (g_worker.joinable()) g_worker.join();
	const auto stamp = TimestampSuffix() + "_" + std::to_string(GetCurrentProcessId())
		+ "_" + std::to_string(GetTickCount64());
	const auto tag = snap.mode == 0 ? "map" : (snap.mode == 1 ? "area" : "take");
	const std::wstring stem = outDir + L"\\" + Utf8ToWide(snap.mapName + "_" + tag + "_" + stamp);
	const std::wstring outBlend = stem + L".blend";
	const std::wstring cancelFile = cacheDir + L"\\cancel_" + Utf8ToWide(stamp) + L".flag";
	std::error_code ec;
	std::filesystem::create_directories(cacheDir, ec);
	if (ec || !DirExistsW(cacheDir)) return FailExport("Cannot create the Blender asset cache.");
	std::filesystem::create_directories(outDir, ec);
	if (ec || !DirExistsW(outDir)) return FailExport("Cannot create the Blender output directory.");
	if (FileExistsW(cancelFile) || FileExistsW(outBlend)) return FailExport("Output already exists. Please try again.");
	// The recorder can shorten the range (Camera Path set to Clamp, the demo's first second), so the
	// importer is told the ticks the job really records. Filled in below, before the work runs.
	const auto recorded = std::make_shared<std::pair<int, int>>(inTick, outTick);
	// The hook runs from <runtime>\bin\x64, where the demo readers sit too.
	const std::wstring runtimeBin = std::filesystem::path(SelfModuleDirW()).parent_path().wstring();
	auto work = [=]() {
		std::error_code ec;
		if (g_cancel.load()) return FailExport("Export was canceled.");
		const std::wstring mapVpk = cs2 + L"\\game\\csgo\\maps\\" + Utf8ToWide(snap.mapName) + L".vpk";
		const std::wstring gameinfo = cs2 + L"\\game\\csgo\\gameinfo.gi";
		const std::wstring engineToken = snap.engine == 1 ? L"eevee" : L"cycles";
		const int maxTex = MaxTextureForQuality(snap.quality);

		std::wstring exe;
		std::wstring cmd;

		if (snap.mode == 0 || snap.mode == 1) {
			// Standalone Current Map or Selected Map Area export directly in background Blender.
			const std::wstring importer = repo + L"\\Python\\blender\\blender_take.py";
			exe = blender;
			cmd = QuoteArg(blender)
				+ L" -b --factory-startup -Y --python-exit-code 1 --python " + QuoteArg(importer) + L" --"
				+ L" --map " + QuoteArg(mapVpk)
				+ L" --gameinfo " + QuoteArg(gameinfo)
				+ L" --vrf " + QuoteArg(vrf)
				+ L" --cache " + QuoteArg(cacheDir)
				+ L" --output " + QuoteArg(outBlend)
				+ L" --cancel-file " + QuoteArg(cancelFile)
				+ L" --map-resolution " + std::to_wstring(w) + L" " + std::to_wstring(h)
				+ L" --map-fps " + std::to_wstring(snap.fps)
				+ L" --engine " + engineToken
				+ L" --max-texture " + std::to_wstring(maxTex);
			if (snap.packTextures) cmd += L" --pack-textures";
			if (!mapData.empty() && snap.lighting < 2) {
				cmd += L" --map-data-tool " + QuoteArg(mapData) + L" --map-sounds";
				if (snap.lighting == 0) cmd += L" --baked-lighting";
			}
			if (snap.mode == 1) cmd += AreaArguments(snap, false);
			else cmd += L" --full-map";
		} else {
			// The capture is already complete. This process validates it and
			// imports it only; it has no control over the live render workspace.
			const std::wstring script = repo + L"\\Automation\\cinematics\\export-blender-take.ps1";
			exe = L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
			const std::wstring sidStr = std::to_wstring(steamId);
			cmd = QuoteArg(exe)
				+ L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + QuoteArg(script)
				+ L" -Cs2Dir " + QuoteArg(cs2)
				+ L" -Demo " + QuoteArg(demoPath)
				+ L" -SteamId " + sidStr
				+ L" -InTick " + std::to_wstring(recorded->first)
				+ L" -OutTick " + std::to_wstring(recorded->second)
				+ L" -Fps " + std::to_wstring(snap.fps)
				+ L" -Width " + std::to_wstring(w)
				+ L" -Height " + std::to_wstring(h)
				+ L" -Engine " + engineToken
				+ L" -MaxTexture " + std::to_wstring(maxTex)
				+ L" -Output " + QuoteArg(outBlend)
				+ L" -Cache " + QuoteArg(cacheDir)
				+ L" -Blender " + QuoteArg(blender)
				+ L" -Vrf " + QuoteArg(vrf)
				+ L" -PaddingMetres 4 -NativeCapture -WorkspaceCamera " + camera
				+ L" -CancelFile " + QuoteArg(cancelFile);
			if (FileExistsW(runtimeBin + L"\\x64\\FilmmakerDemoInfo\\BlenderSmokeDemo.exe"))
				cmd += L" -RuntimeBinOverride " + QuoteArg(runtimeBin);
			if (snap.mapScope == Area::Selected) cmd += AreaArguments(snap, true);
			else if (snap.mapScope == Area::FullMap) cmd += L" -FullMap";
			else cmd += L" -VisibleArea";
			if (snap.packTextures) cmd += L" -PackTextures";
			if (!mapData.empty() && snap.lighting < 2) {
				cmd += L" -MapDataTool " + QuoteArg(mapData) + L" -MapSounds";
				if (snap.lighting == 1) cmd += L" -LightingMode authored";
			} else cmd += L" -LightingMode basic";
		}

		std::string lastLine, tail;
		const int rc = RunTrackedProcess(exe, cmd, cancelFile, lastLine, tail);
		if (g_cancel.load()) DeleteFileW(cancelFile.c_str());
		const bool saved = rc == 0 && FileExistsW(outBlend) && std::filesystem::file_size(outBlend, ec) && !ec;
		bool comparisonFailed = false;

		// Optional matching comparison render (renders key frames in Blender & produces Compare.html).
		if (saved && snap.matchComparison && !g_cancel.load()) {
			{
				std::lock_guard<std::mutex> lk(g_mx);
				g_state.phase = "Rendering Blender comparison preview...";
				g_state.percent = 92;
			}
			const std::wstring cmpScript = repo + L"\\Python\\blender\\blender_take_compare.py";
			const std::wstring cmpDir = outDir + L"\\" + Utf8ToWide(snap.mapName + "_compare_" + stamp);
			std::filesystem::create_directories(cmpDir, ec);
			const std::wstring cmpCmd = QuoteArg(blender)
				+ L" -b --factory-startup -Y " + QuoteArg(outBlend)
				+ L" --python-exit-code 1 --python " + QuoteArg(cmpScript) + L" --"
				+ L" --frames 1 --output " + QuoteArg(cmpDir)
				+ L" --engine " + (snap.engine == 1 ? L"BLENDER_EEVEE" : L"CYCLES")
				+ L" --percentage 75 --samples 4 --editable-only";
			std::string cmpLast, cmpTail;
			comparisonFailed = RunTrackedProcess(blender, cmpCmd, cancelFile, cmpLast, cmpTail) != 0;
			if (g_cancel.load()) DeleteFileW(cancelFile.c_str());
		}

		std::lock_guard<std::mutex> lk(g_mx);
		g_state.running = false;
		if (saved) {
			g_state.percent = 100;
			g_state.lastOutput = WideToUtf8(outBlend);
			g_state.phase = "Saved " + WideToUtf8(std::filesystem::path(outBlend).filename().wstring());
			g_state.lastError = comparisonFailed ? "Saved the project, but comparison rendering did not finish." : "";
		} else if (rc == -2 || g_cancel.load()) {
			g_state.percent = 0;
			g_state.phase = "Export canceled.";
			g_state.lastError = "Export was canceled by user.";
		} else {
			g_state.percent = 0;
			g_state.phase = "Export failed.";
			const auto mark = tail.rfind("SourceMVM:");
			if (mark != std::string::npos && tail.find("Error", mark) == std::string::npos)
				tail = tail.substr(mark);
			g_state.lastError = !tail.empty() ? tail.substr(tail.size() > 360 ? tail.size() - 360 : 0)
				: "Blender export exited without a project. Check the selected tool and output paths.";
		}
	};
	if (snap.mode != 2) return StartWorker(std::move(work));

	const std::wstring folder = stem + L"-capture";
	if (!std::filesystem::create_directory(folder, ec) || ec)
		return FailExport("Cannot create a new recording folder.");
	g_afterCapture = std::move(work);
	std::string error;
	if (!StartNativeCapture(folder, snap.fps, steamId, error)) {
		g_afterCapture = {};
		return FailExport("Native capture: " + error);
	}
	const RenderProgress& started = RenderSessionDriver_Progress();
	g_ownedTake = started.takeDirUtf8;
	*recorded = { started.startTick, started.endTickExclusive };
	std::lock_guard<std::mutex> lk(g_mx);
	g_state.phase = "Recording the selected range...";
}

void CancelExportJob() {
	std::lock_guard<std::mutex> lk(g_mx);
	if (!g_state.running) return;
	g_cancel.store(true);
	g_state.phase = "Canceling export...";
	if (g_afterCapture && RenderSessionDriver_IsActive() && !g_ownedTake.empty()
			&& RenderSessionDriver_Progress().takeDirUtf8 == g_ownedTake)
		Render_RequestCancel();
}

void SetAreaLocked(const float point[3]) {
	std::copy_n(point, 3, g_state.areaCenter);
	g_state.areaCenterSet = true;
	g_state.areaPreview = true;
	g_selectionDemo = CurrentDemoPath();
	g_state.lastError.clear();
}

void AreaCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* a = args->ArgV(4);
	std::lock_guard<std::mutex> lk(g_mx);
	RefreshMapLocked();
	auto fail = [&](const char* message) {
		g_state.lastError = message;
		advancedfx::Warning("%s render blender: %s\n", cmd, message);
	};
	if (g_state.mapName.empty()) return fail("Set an area in a playing demo.");
	if (argc == 6 && 0 == _stricmp(a, "radius")) {
		float r;
		if (!Area::ParseNumber(args->ArgV(5), r) || !Area::ValidRadius(r))
			return fail("Area radius must be between 4 and 150 metres.");
		g_state.areaRadiusMetres = r;
		g_state.lastError.clear();
		return;
	}
	const bool preview = argc == 6 && 0 == _stricmp(a, "preview");
	if (preview) {
		const char* value = args->ArgV(5);
		if (std::strcmp(value, "0") == 0) { g_state.areaPreview = false; return; }
		if (std::strcmp(value, "1") != 0) return fail("Area preview must be 0 or 1.");
		if (g_state.areaCenterSet) { g_state.areaPreview = true; return; }
	}
	float point[3]{};
	if (preview || (argc == 5 && 0 == _stricmp(a, "here"))) {
		double org[3]{}, ang[3]{}, fov = 0;
		CameraBridge_GetCurrentCamera(org, ang, fov);
		if (!(fov > 0.0 && fov < 180.0)) return fail("Wait for a valid demo camera.");
		for (int i = 0; i < 3; ++i) point[i] = static_cast<float>(org[i]);
	} else if (argc == 8 && 0 == _stricmp(a, "center")) {
		for (int i = 0; i < 3; ++i)
			if (!Area::ParseNumber(args->ArgV(5 + i), point[i])) return fail("Invalid area centre.");
	} else {
		return fail("Use area here, center X Y Z, radius METRES, or preview 0|1.");
	}
	if (!Area::ValidCenter(point[0], point[1], point[2])) return fail("Invalid area centre.");
	SetAreaLocked(point);
	advancedfx::Message("%s render blender: area center set to (%.1f, %.1f, %.1f).\n",
		cmd, point[0], point[1], point[2]);
}

} // namespace

void RenderBlender_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	if (argc < 4) {
		EnsureDiscoveryReadySync(false);
		std::lock_guard<std::mutex> lk(g_mx);
		RefreshMapLocked();
		advancedfx::Message("%s render blender: mode=%d engine=%s fps=%d running=%d map=%s status='%s' scope=%d centerSet=%d radius=%.2f preview=%d error='%s' output='%s'\n",
			cmd, g_state.mode, g_state.engine == 1 ? "eevee" : "cycles", g_state.fps,
			g_state.running ? 1 : 0, g_state.mapName.c_str(), g_state.phase.c_str(),
			Area::ExportScope(g_state.mode, g_state.mapScope), int(g_state.areaCenterSet), g_state.areaRadiusMetres,
			int(g_state.areaPreview), g_state.lastError.c_str(), g_state.lastOutput.c_str());
		return;
	}
	const char* sub = args->ArgV(3);
	if (0 != _stricmp(sub, "cancel")) {
		std::lock_guard<std::mutex> lk(g_mx);
		if (g_state.running) {
			advancedfx::Warning("%s render blender: export is already running.\n", cmd);
			return;
		}
		RefreshMapLocked();
	}
	if (0 == _stricmp(sub, "mode") && argc >= 5) {
		const char* v = args->ArgV(4);
		std::lock_guard<std::mutex> lk(g_mx);
		if (0 == _stricmp(v, "map") || 0 == strcmp(v, "0")) g_state.mode = 0;
		else if (0 == _stricmp(v, "area") || 0 == strcmp(v, "1")) g_state.mode = 1;
		else if (0 == _stricmp(v, "demo") || 0 == strcmp(v, "2")) g_state.mode = 2;
		else { advancedfx::Warning("usage: %s render blender mode map|area|demo\n", cmd); return; }
	} else if (0 == _stricmp(sub, "scope") && argc == 5) {
		const char* v = args->ArgV(4);
		std::lock_guard<std::mutex> lk(g_mx);
		if (0 == _stricmp(v, "shot")) g_state.mapScope = Area::Shot;
		else if (0 == _stricmp(v, "area")) g_state.mapScope = Area::Selected;
		else if (0 == _stricmp(v, "full")) g_state.mapScope = Area::FullMap;
		else { advancedfx::Warning("usage: %s render blender scope shot|area|full\n", cmd); return; }
	} else if (0 == _stricmp(sub, "engine") && argc >= 5) {
		const char* v = args->ArgV(4);
		std::lock_guard<std::mutex> lk(g_mx);
		if (0 == _stricmp(v, "cycles") || 0 == strcmp(v, "0")) g_state.engine = 0;
		else if (0 == _stricmp(v, "eevee") || 0 == strcmp(v, "1")) g_state.engine = 1;
		else { advancedfx::Warning("usage: %s render blender engine cycles|eevee\n", cmd); return; }
	} else if (0 == _stricmp(sub, "res") && argc >= 5) {
		const char* v = args->ArgV(4);
		std::lock_guard<std::mutex> lk(g_mx);
		if (0 == _stricmp(v, "game") || 0 == strcmp(v, "0")) g_state.resPreset = 0;
		else if (0 == _stricmp(v, "540p") || 0 == strcmp(v, "1")) g_state.resPreset = 1;
		else if (0 == _stricmp(v, "360p") || 0 == strcmp(v, "2")) g_state.resPreset = 2;
		else if (0 == _stricmp(v, "720p") || 0 == strcmp(v, "3")) g_state.resPreset = 3;
		else if (0 == _stricmp(v, "1080p") || 0 == strcmp(v, "4")) g_state.resPreset = 4;
	} else if (0 == _stricmp(sub, "fps") && argc >= 5) {
		const int f = std::clamp(std::atoi(args->ArgV(4)), 1, 1000);
		std::lock_guard<std::mutex> lk(g_mx);
		g_state.fps = f;
	} else if (0 == _stricmp(sub, "lighting") && argc >= 5) {
		const char* v = args->ArgV(4);
		std::lock_guard<std::mutex> lk(g_mx);
		if (0 == _stricmp(v, "baked") || 0 == strcmp(v, "0")) g_state.lighting = 0;
		else if (0 == _stricmp(v, "authored") || 0 == strcmp(v, "1")) g_state.lighting = 1;
		else if (0 == _stricmp(v, "basic") || 0 == strcmp(v, "2")) g_state.lighting = 2;
	} else if (0 == _stricmp(sub, "quality") && argc >= 5) {
		const char* v = args->ArgV(4);
		std::lock_guard<std::mutex> lk(g_mx);
		if (0 == _stricmp(v, "preview") || 0 == strcmp(v, "0")) g_state.quality = 0;
		else if (0 == _stricmp(v, "balanced") || 0 == strcmp(v, "1")) g_state.quality = 1;
		else if (0 == _stricmp(v, "full") || 0 == strcmp(v, "2")) g_state.quality = 2;
	} else if (0 == _stricmp(sub, "pack") && argc >= 5) {
		std::lock_guard<std::mutex> lk(g_mx);
		g_state.packTextures = std::atoi(args->ArgV(4)) != 0;
	} else if (0 == _stricmp(sub, "compare") && argc >= 5) {
		std::lock_guard<std::mutex> lk(g_mx);
		g_state.matchComparison = std::atoi(args->ArgV(4)) != 0;
	} else if (0 == _stricmp(sub, "area") && argc >= 5) {
		AreaCommand(argc, args, cmd);
	} else if (0 == _stricmp(sub, "rendernative")) {
		// Render the same selected area/range directly through CS2's native renderer.
		std::string err;
		if (!RenderSessionDriver_Start(err)) {
			std::lock_guard<std::mutex> lk(g_mx);
			g_state.lastError = "Native render cannot start: " + err;
			advancedfx::Warning("%s render blender: %s\n", cmd, g_state.lastError.c_str());
		} else {
			std::lock_guard<std::mutex> lk(g_mx);
			g_state.phase = "Rendering selected area through CS2 native renderer...";
			g_state.lastError.clear();
		}
	} else if (0 == _stricmp(sub, "start")) {
		try {
			StartExportJob();
		} catch (const std::exception& e) {
			g_afterCapture = {};
			FailExport(e.what());
		}
	} else if (0 == _stricmp(sub, "cancel")) {
		CancelExportJob();
	} else if (0 == _stricmp(sub, "blender") && argc >= 5) {
		std::thread finishedDiscovery;
		{
			std::lock_guard<std::mutex> lk(g_mx);
			g_blenderExeOverride = Utf8ToWide(args->ArgV(4));
			StartDiscoveryLocked(true, finishedDiscovery);
		}
		if (finishedDiscovery.joinable()) finishedDiscovery.join();
	} else if (0 == _stricmp(sub, "vrf") && argc >= 5) {
		std::thread finishedDiscovery;
		{
			std::lock_guard<std::mutex> lk(g_mx);
			g_vrfExeOverride = Utf8ToWide(args->ArgV(4));
			StartDiscoveryLocked(true, finishedDiscovery);
		}
		if (finishedDiscovery.joinable()) finishedDiscovery.join();
	} else if (0 == _stricmp(sub, "cache") && argc >= 5) {
		std::thread finishedDiscovery;
		{
			std::lock_guard<std::mutex> lk(g_mx);
			g_cacheDirOverride = Utf8ToWide(args->ArgV(4));
			StartDiscoveryLocked(true, finishedDiscovery);
		}
		if (finishedDiscovery.joinable()) finishedDiscovery.join();
	} else {
		advancedfx::Warning("usage: %s render blender mode|scope|engine|res|fps|lighting|quality|pack|compare|area|rendernative|start|cancel\n", cmd);
	}
}

void RenderBlender_AppendStateJson(std::ostringstream& ss) {
	std::thread finishedDiscovery;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		RefreshMapLocked();
		StartDiscoveryLocked(false, finishedDiscovery);
		ss << ",\"blender\":{"
		   << "\"mode\":" << g_state.mode
		   << ",\"mapScope\":" << g_state.mapScope
		   << ",\"engine\":" << g_state.engine
		   << ",\"resPreset\":" << g_state.resPreset
		   << ",\"fps\":" << g_state.fps
		   << ",\"lighting\":" << g_state.lighting
		   << ",\"quality\":" << g_state.quality
		   << ",\"packTextures\":" << (g_state.packTextures ? "true" : "false")
		   << ",\"matchComparison\":" << (g_state.matchComparison ? "true" : "false")
		   << ",\"areaCenter\":[" << g_state.areaCenter[0] << "," << g_state.areaCenter[1] << "," << g_state.areaCenter[2] << "]"
		   << ",\"areaCenterSet\":" << (g_state.areaCenterSet ? "true" : "false")
		   << ",\"areaRadius\":" << g_state.areaRadiusMetres
		   << ",\"areaPreview\":" << (g_state.areaPreview ? "true" : "false")
		   << ",\"running\":" << (g_state.running ? "true" : "false")
		   << ",\"percent\":" << g_state.percent
		   << ",\"phase\":" << JsonQuote(g_state.phase)
		   << ",\"lastError\":" << JsonQuote(g_state.lastError)
		   << ",\"lastOutput\":" << JsonQuote(g_state.lastOutput)
		   << ",\"mapName\":" << JsonQuote(g_state.mapName)
		   << ",\"cacheDir\":" << JsonQuote(g_state.cacheDir)
		   << ",\"toolsReady\":" << (g_state.toolsReady ? "true" : "false")
		   << ",\"toolsNote\":" << JsonQuote(g_state.toolsNote)
		   << "}";
	}
	if (finishedDiscovery.joinable()) finishedDiscovery.join();
}

void RenderBlender_DrawAreaOverlay(ImDrawList* drawList, float viewX, float viewY, float viewW, float viewH) {
	if (!drawList || viewW < 32.0f || viewH < 32.0f) return;
	float cx, cy, cz, radM;
	bool show = false;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		show = g_state.areaPreview && g_state.areaCenterSet && !g_state.running
			&& Area::ExportScope(g_state.mode, g_state.mapScope) == Area::Selected;
		cx = g_state.areaCenter[0];
		cy = g_state.areaCenter[1];
		cz = g_state.areaCenter[2];
		radM = g_state.areaRadiusMetres;
	}
	if (!show) return;

	double camOrg[3]{}, camAng[3]{}, fov = 90.0;
	CameraBridge_GetCurrentCamera(camOrg, camAng, fov);

	Area::View view{};
	if (!Area::MakeView({camOrg[0], camOrg[1], camOrg[2]}, camAng[0], camAng[1], camAng[2],
			fov, viewW, viewH, view)) return;
	const Area::Point centre{cx, cy, cz};
	const ImU32 lineCol = IM_COL32(86, 214, 255, 220);
	const ImU32 fillCol = IM_COL32(86, 214, 255, 26);
	drawList->PushClipRect(ImVec2(viewX, viewY), ImVec2(viewX + viewW, viewY + viewH), true);
	auto pixel = [&](Area::Pixel p) { return ImVec2(viewX + p.x, viewY + p.y); };
	auto project = [&](Area::Point p, ImVec2& screen) {
		p = view.ToClip(p);
		Area::Pixel result{}, other{};
		if (!Area::ClipEdge(p, p, viewW, viewH, result, other)) return false;
		screen = pixel(result);
		return true;
	};
	ImVec2 floor[4];
	if (project(Area::Corner(centre, radM, 0), floor[0]) && project(Area::Corner(centre, radM, 1), floor[1])
			&& project(Area::Corner(centre, radM, 3), floor[2]) && project(Area::Corner(centre, radM, 2), floor[3]))
		drawList->AddQuadFilled(floor[0], floor[1], floor[2], floor[3], fillCol);
	ImVec2 anchor(viewX + viewW, viewY + viewH);
	const unsigned visible = Area::DrawBounds(view, centre, radM, [&](Area::Pixel a, Area::Pixel b) {
		drawList->AddLine(pixel(a), pixel(b), lineCol, 2.0f);
		for (auto p : {pixel(a), pixel(b)})
			if (p.y < anchor.y || (p.y == anchor.y && p.x < anchor.x)) anchor = p;
	});
	const bool centreVisible = project(centre, anchor);
	if (centreVisible) drawList->AddCircleFilled(anchor, 4.0f, IM_COL32(255, 210, 80, 240));
	if (centreVisible || visible) {
		char label[96];
		std::snprintf(label, sizeof(label), "BLENDER AREA  %.0fm x %.0fm", radM * 2.0f, radM * 2.0f);
		const ImVec2 size = ImGui::CalcTextSize(label);
		const auto x = std::clamp(anchor.x + 8.0f, viewX, viewX + std::max(0.0f, viewW - size.x));
		const auto y = std::clamp(anchor.y - 8.0f, viewY, viewY + std::max(0.0f, viewH - size.y));
		drawList->AddText(ImVec2(x, y), IM_COL32(240, 248, 255, 240), label);
	}
	drawList->PopClipRect();
}

void RenderBlender_RunFrame() {
	if (!g_afterCapture) return;
	const auto& progress = RenderSessionDriver_Progress();
	if (progress.takeDirUtf8 != g_ownedTake) {
		g_afterCapture = {};
		g_ownedTake.clear();
		FailExport("The active recording changed. No other job was touched.");
		return;
	}
	if (RenderSessionDriver_IsActive()) {
		if (g_cancel.load()) Render_RequestCancel();
		std::lock_guard<std::mutex> lk(g_mx);
		g_state.percent = std::clamp(static_cast<int>(progress.percent * 0.25), 1, 25);
		return;
	}
	auto task = std::exchange(g_afterCapture, {});
	g_ownedTake.clear();
	if (g_cancel.load() || progress.phase != "completed" || progress.framesDone != progress.framesTotal) {
		FailExport(progress.lastError.empty() ? "Native recording did not finish." : progress.lastError);
		return;
	}
	StartWorker(std::move(task));
}

void RenderBlender_Shutdown() {
	g_discoveryShutdown.store(true, std::memory_order_release);
	CancelExportJob();
	g_afterCapture = {};
	g_ownedTake.clear();
	if (g_worker.joinable()) g_worker.join();
	std::thread disc;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		if (g_discoveryThread.joinable()) disc = std::move(g_discoveryThread);
	}
	if (disc.joinable()) disc.join();
}

} // namespace Filmmaker
