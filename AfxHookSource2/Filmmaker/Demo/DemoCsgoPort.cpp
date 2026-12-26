#define NOMINMAX
#include "DemoCsgoPort.h"

#include "CsgoPortCheck.h"
#include "DemoHeaderReader.h"
#include "DemoHelperProcess.h"
#include "DemoInfoHelper.h"
#include "DemoKeyframes.h"
#include "DemoProjectStore.h"
#include "../Filmmaker.h"
#include "../../MirvTime.h"
#include "../AltEnvironment/AltEnvironment.h"
#include "../Debug/MvmDebugLog.h"
#include "../Environment/EnvironmentOcclusion.h"
#include "../Heatmap/RoundHeatmapMath.h"
#include "../MapData/MapCacheCodec.h"
#include "../MapData/MapEntities.h"
#include "../MapData/MapExtract.h"
#include "../MapData/MapPhysics.h"
#include "../MapData/MapSources.h"
#include "../Platform/JsonBuilder.h"
#include "../Platform/JsonParser.h"
#include "../Platform/LocalImageServer.h"
#include "../Platform/PngWrite.h"
#include "../Platform/TextEncoding.h"
#include "../../../Shared/AfxConsole.h"
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace Filmmaker {

namespace {

namespace fs = std::filesystem;
using AltEnvironment::Alignment;
using AltEnvironment::AutoAlign;
using AltEnvironment::AutoAlignOptions;
using AltEnvironment::BuildFloorRaster;
using AltEnvironment::CellFor;
using AltEnvironment::DemoToMap;
using AltEnvironment::FloorRaster;
using AltEnvironment::KeepLayer;
using AltEnvironment::NormalizeYaw;
using AltEnvironment::ShadeFloor;
using AltEnvironment::Vec3;

constexpr double kAlignCell = 16.0;
constexpr int kPreviewMax = 420;
constexpr double kPreviewMinCell = 12.0;

std::wstring FindCsgoPortHelper() {
	if (const wchar_t* env = _wgetenv(L"MIRV_FILMMAKER_CSGOPORT")) {
		if (*env && fs::exists(env)) return env;
	}
	static std::mutex s_mx;
	static bool s_probed = false;
	static std::wstring s_cached;
	std::lock_guard<std::mutex> lock(s_mx);
	if (s_probed) return s_cached;

	HMODULE self = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&FindCsgoPortHelper), &self) && self) {
		wchar_t buf[MAX_PATH] = {};
		if (GetModuleFileNameW(self, buf, MAX_PATH) > 0) {
			fs::path dir = fs::path(buf).parent_path();
			fs::path cand = dir / L"FilmmakerDemoCsgoPort" / L"FilmmakerDemoCsgoPort.exe";
			if (fs::exists(cand)) s_cached = cand.wstring();
			else {
				cand = dir / L"FilmmakerDemoCsgoPort.exe";
				if (fs::exists(cand)) s_cached = cand.wstring();
			}
		}
	}
	s_probed = true;
	return s_cached;
}

std::wstring QuoteArg(const std::wstring& s) {
	std::wstring out = L"\"";
	for (wchar_t c : s) {
		if (c == L'"') out += L"\\\"";
		else out += c;
	}
	out += L"\"";
	return out;
}

std::mutex g_procMx;
std::vector<HANDLE> g_activeProcs;
std::atomic<bool> g_shuttingDown{ false };

std::string ExtractHelperError(const std::string& stdoutStr, const char* fallback) {
	// Parse the last non-empty JSON line emitted by `-json` ({"ok":false,"error":"..."}).
	size_t end = stdoutStr.size();
	while (end > 0) {
		while (end > 0 && (stdoutStr[end - 1] == '\r' || stdoutStr[end - 1] == '\n' || stdoutStr[end - 1] == ' ' || stdoutStr[end - 1] == '\t'))
			--end;
		if (end == 0) break;
		size_t start = stdoutStr.rfind('\n', end - 1);
		start = (start == std::string::npos) ? 0 : start + 1;
		std::string line = stdoutStr.substr(start, end - start);
		JsonValue root;
		if (JsonParse(line, root)) {
			if (const JsonValue* err = root.Find("error"); err && err->type == JsonValue::Type::String && !err->str.empty())
				return err->str;
		}
		end = start;
	}
	// Fallback: first non-empty line, trimmed and capped.
	size_t p = stdoutStr.find_first_not_of(" \t\r\n");
	if (p == std::string::npos) return fallback;
	size_t eol = stdoutStr.find_first_of("\r\n", p);
	std::string first = (eol == std::string::npos) ? stdoutStr.substr(p) : stdoutStr.substr(p, eol - p);
	if (first.size() > 160) first.resize(160);
	return first.empty() ? std::string(fallback) : first;
}

bool RunHelperProcess(const std::wstring& exe, const std::wstring& args, std::string& outStdout, DWORD& outExitCode,
		const std::atomic<bool>* cancel = nullptr) {
	outStdout.clear();
	outExitCode = 1;
	if (g_shuttingDown.load(std::memory_order_relaxed) || (cancel && cancel->load(std::memory_order_relaxed))) return false;

	SECURITY_ATTRIBUTES sa{};
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = TRUE;

	HANDLE rd = nullptr, wr = nullptr;
	if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
	SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

	// Restrict handle inheritance to ONLY the stdout/stderr write pipe so CS2 sockets/files never leak.
	STARTUPINFOEXW siex{};
	siex.StartupInfo.cb = sizeof(siex);
	siex.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
	siex.StartupInfo.wShowWindow = SW_HIDE;
	siex.StartupInfo.hStdOutput = wr;
	siex.StartupInfo.hStdError = wr;
	siex.StartupInfo.hStdInput = nullptr;

	SIZE_T attrSize = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
	std::vector<BYTE> attrBuf(attrSize);
	bool hasAttrList = false;
	HANDLE inheritList[1] = { wr };
	if (attrSize > 0) {
		siex.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
		if (InitializeProcThreadAttributeList(siex.lpAttributeList, 1, 0, &attrSize) &&
			UpdateProcThreadAttribute(siex.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
				inheritList, sizeof(inheritList), nullptr, nullptr)) {
			hasAttrList = true;
		} else {
			siex.lpAttributeList = nullptr;
		}
	}

	PROCESS_INFORMATION pi{};
	std::wstring cmdLine = QuoteArg(exe) + L" " + args;
	std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
	cmdBuf.push_back(L'\0');

	// Suspended until it is in the job, so it cannot allocate anything before the cap applies.
	DWORD flags = CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED;
	if (hasAttrList) flags |= EXTENDED_STARTUPINFO_PRESENT;
	else siex.StartupInfo.cb = sizeof(STARTUPINFOW);

	BOOL ok = CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
		flags, nullptr, nullptr, &siex.StartupInfo, &pi);
	if (hasAttrList) DeleteProcThreadAttributeList(siex.lpAttributeList);
	CloseHandle(wr);
	if (!ok) {
		CloseHandle(rd);
		return false;
	}
	const HANDLE job = CreateDemoHelperJob(kDemoConvertMemoryLimit);
	if (!job || !AssignProcessToJobObject(job, pi.hProcess)) {
		TerminateProcess(pi.hProcess, 1); // never run it without the cap
		if (job) CloseHandle(job);
		CloseHandle(rd);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		return false;
	}
	ResumeThread(pi.hThread);

	{
		std::lock_guard<std::mutex> lock(g_procMx);
		if (g_shuttingDown.load(std::memory_order_relaxed)) {
			TerminateProcess(pi.hProcess, 1);
		} else {
			g_activeProcs.push_back(pi.hProcess);
		}
	}

	char chunk[4096];
	DWORD got = 0;
	constexpr size_t kMaxStdout = 2 * 1024 * 1024;
	// Drain pipe BEFORE waiting on the process handle so a verbose child never stalls on a full
	// pipe buffer, and honour cancel / shutdown immediately by terminating the job object.
	const ULONGLONG start = GetTickCount64();
	bool timedOut = false;
	bool cancelled = false;
	auto drainPipe = [&]() {
		DWORD avail = 0;
		while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0
			&& ReadFile(rd, chunk, sizeof(chunk), &got, nullptr) && got > 0) {
			if (outStdout.size() < kMaxStdout) {
				const size_t take = (std::min)(static_cast<size_t>(got), kMaxStdout - outStdout.size());
				outStdout.append(chunk, take);
			}
		}
	};
	for (;;) {
		drainPipe();
		if (g_shuttingDown.load(std::memory_order_relaxed) || (cancel && cancel->load(std::memory_order_relaxed))) {
			cancelled = true;
			TerminateJobObject(job, 1);
			WaitForSingleObject(pi.hProcess, 2000);
			break;
		}
		if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
			drainPipe();
			break;
		}
		if (GetTickCount64() - start > kDemoConvertTimeoutMs) {
			timedOut = true;
			TerminateJobObject(job, 1);
			WaitForSingleObject(pi.hProcess, 2000);
			break;
		}
	}
	CloseHandle(rd);
	GetExitCodeProcess(pi.hProcess, &outExitCode);
	if (timedOut)
		outStdout = "{\"ok\":false,\"error\":\"the CS:GO demo helper took too long and was stopped\"}";

	{
		std::lock_guard<std::mutex> lock(g_procMx);
		g_activeProcs.erase(std::remove(g_activeProcs.begin(), g_activeProcs.end(), pi.hProcess), g_activeProcs.end());
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	CloseHandle(job);
	return !cancelled && !g_shuttingDown.load(std::memory_order_relaxed);
}

struct TargetMapOption {
	AltEnvironment::MapInfo info;
	bool original = false;
	bool recommended = false;
	bool checked = false;
	int fitPercent = -1;
	Alignment alignment;
};

std::vector<TargetMapOption> ScanTargetMaps(const std::string& sourceMap, const std::string& sourceAddon, bool legacy) {
	std::vector<TargetMapOption> out;
	for (auto& info : AltEnvironment::ScanInstalledMaps()) {
		if (info.tiny || (info.map.size() >= 7 && info.map.compare(info.map.size() - 7, 7, "_skybox") == 0)) continue;
		if (info.map.rfind("de_cbble", 0) == 0 && info.title.find("Cobble") == std::string::npos)
			info.title = info.map == "de_cbble" ? "Cobblestone" : "Cobblestone (" + info.title + ")";
		TargetMapOption option;
		option.original = !legacy && info.map == sourceMap && info.addon == sourceAddon;
		option.recommended = AltEnvironment::NameLikeness(sourceMap, info.map, info.title) >= 0.8;
		option.info = std::move(info);
		out.push_back(std::move(option));
	}
	std::stable_sort(out.begin(), out.end(), [legacy, &sourceMap](const TargetMapOption& a, const TargetMapOption& b) {
		auto rank = [legacy, &sourceMap](const TargetMapOption& m) {
			if (m.original) return 0;
			if (legacy && m.recommended && m.info.workshop) return 1;
			if (m.info.map == sourceMap && !m.info.workshop) return 2;
			return m.recommended ? 3 : 4;
		};
		return rank(a) < rank(b);
	});
	return out;
}

// Synthesizes a FloorRaster from CS:GO walked feet so AltEnvironment::AutoAlign can match
// a CS:GO demo against any CS2 map without needing the original Source 1 .bsp!
FloorRaster BuildFeetRaster(const std::vector<Vec3>& feet, double cell) {
	FloorRaster r;
	if (feet.empty() || !(cell > 0)) return r;

	std::vector<double> xs, ys;
	xs.reserve(feet.size());
	ys.reserve(feet.size());
	for (const auto& p : feet) {
		if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
		xs.push_back(p.x);
		ys.push_back(p.y);
	}
	if (xs.empty()) return r;
	const size_t mid = xs.size() / 2;
	std::nth_element(xs.begin(), xs.begin() + mid, xs.end());
	std::nth_element(ys.begin(), ys.begin() + mid, ys.end());
	const double medX = xs[mid], medY = ys[mid];
	constexpr double kMaxOutlierDist = 12000.0;

	std::vector<Vec3> filtered;
	filtered.reserve(xs.size());
	double lx = 1e18, ly = 1e18, hx = -1e18, hy = -1e18;
	float lz = 1e9f, hz = -1e9f;
	for (const auto& p : feet) {
		if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
		if (std::fabs(p.x - medX) > kMaxOutlierDist || std::fabs(p.y - medY) > kMaxOutlierDist) continue;
		filtered.push_back(p);
		lx = std::min(lx, p.x); hx = std::max(hx, p.x);
		ly = std::min(ly, p.y); hy = std::max(hy, p.y);
		lz = std::min(lz, float(p.z)); hz = std::max(hz, float(p.z));
	}
	if (filtered.empty()) return r;

	const double pad = cell * 2.0;
	r.cell = cell;
	r.minX = std::floor((lx - pad) / cell) * cell;
	r.minY = std::floor((ly - pad) / cell) * cell;
	r.width = std::max(1, int(std::ceil((hx + pad - r.minX) / cell)));
	r.height = std::max(1, int(std::ceil((hy + pad - r.minY) / cell)));
	if (r.width <= 0 || r.height <= 0 || double(r.width) * r.height > 16.0e6) return FloorRaster{};
	r.top.assign(size_t(r.width) * size_t(r.height), NAN);
	r.layers.assign(size_t(r.width) * size_t(r.height) * FloorRaster::kLayers, NAN);
	r.lowZ = lz;
	r.highZ = hz;

	// Pass 1: stamp exact foot Z at each center cell.
	for (const auto& p : filtered) {
		const int cx = r.CellX(p.x);
		const int cy = r.CellY(p.y);
		if (!r.Inside(cx, cy)) continue;
		const size_t idx = size_t(cy) * size_t(r.width) + size_t(cx);
		KeepLayer(r.layers.data() + idx * FloorRaster::kLayers, float(p.z));
		r.top[idx] = r.layers[idx * FloorRaster::kLayers];
	}
	// Pass 2: fill only empty 8-neighbors so stairs and ramps are never smeared.
	for (const auto& p : filtered) {
		const int cx = r.CellX(p.x);
		const int cy = r.CellY(p.y);
		for (int dy = -1; dy <= 1; ++dy) {
			for (int dx = -1; dx <= 1; ++dx) {
				if (dx == 0 && dy == 0) continue;
				const int i = cx + dx, j = cy + dy;
				if (!r.Inside(i, j)) continue;
				const size_t idx = size_t(j) * size_t(r.width) + size_t(i);
				if (!std::isnan(r.top[idx])) continue;
				KeepLayer(r.layers.data() + idx * FloorRaster::kLayers, float(p.z));
				r.top[idx] = r.layers[idx * FloorRaster::kLayers];
			}
		}
	}
	return r;
}

struct TargetPicture {
	FloorRaster align;
	FloorRaster view;
	std::string error;
};

constexpr size_t kPicCacheMaxEntries = 6;
std::mutex g_picCacheMx;
using PicCacheKey = std::pair<std::string, std::string>;
std::map<PicCacheKey, std::shared_ptr<TargetPicture>> g_picCache;
std::vector<PicCacheKey> g_picCacheLru;

void TouchPicCacheLocked(const PicCacheKey& key) {
	g_picCacheLru.erase(std::remove(g_picCacheLru.begin(), g_picCacheLru.end(), key), g_picCacheLru.end());
	g_picCacheLru.push_back(key);
}

std::shared_ptr<TargetPicture> FindCachedTargetPicture(const std::string& map, const std::string& addon, bool needView) {
	std::lock_guard<std::mutex> lock(g_picCacheMx);
	const PicCacheKey key{ map, addon };
	auto it = g_picCache.find(key);
	if (it == g_picCache.end() || !it->second || !it->second->error.empty() || !it->second->align.Valid())
		return nullptr;
	if (needView && !it->second->view.Valid())
		return nullptr;
	TouchPicCacheLocked(key);
	return it->second;
}

std::shared_ptr<TargetPicture> BuildTargetPicture(const std::string& map, const std::string& addon, const std::atomic<bool>* stop, bool needView) {
	std::shared_ptr<TargetPicture> cached;
	{
		std::lock_guard<std::mutex> lock(g_picCacheMx);
		const PicCacheKey key{ map, addon };
		auto it = g_picCache.find(key);
		if (it != g_picCache.end() && it->second && it->second->error.empty() && it->second->align.Valid()) {
			TouchPicCacheLocked(key);
			if (!needView || it->second->view.Valid()) return it->second;
			cached = it->second;
		}
	}
	auto pic = std::make_shared<TargetPicture>();
	Environment::OcclusionMesh mesh;
	if (!Environment::ReadMapCollision(map, Environment::MapDataFolder(), mesh, pic->error, stop, {}, addon)) {
		return pic;
	}
	const float* xyz = reinterpret_cast<const float*>(mesh.positions.data());
	if (cached) {
		pic->align = cached->align;
	} else {
		pic->align = BuildFloorRaster(xyz, mesh.positions.size(), mesh.indices.data(), mesh.indices.size(), kAlignCell);
	}
	if (needView) {
		const double extent = std::max(double(mesh.high.x - mesh.low.x), double(mesh.high.y - mesh.low.y));
		pic->view = BuildFloorRaster(xyz, mesh.positions.size(), mesh.indices.data(), mesh.indices.size(),
			CellFor(extent, kPreviewMax, kPreviewMinCell));
	}
	if (!pic->align.Valid() || (needView && !pic->view.Valid())) {
		pic->error = "Target map has no walkable floor geometry.";
	} else {
		std::lock_guard<std::mutex> lock(g_picCacheMx);
		const PicCacheKey key{ map, addon };
		while (g_picCache.size() >= kPicCacheMaxEntries && !g_picCacheLru.empty()) {
			g_picCache.erase(g_picCacheLru.front());
			g_picCacheLru.erase(g_picCacheLru.begin());
		}
		g_picCache[key] = pic;
		TouchPicCacheLocked(key);
	}
	return pic;
}

// The preview and percentage use the same floor tolerance as the in-game map view.
std::string RenderCompositePreviewPng(const TargetPicture& pic, const std::vector<Vec3>& feet, const Alignment& a) {
	if (!pic.view.Valid()) return {};
	auto px = ShadeFloor(pic.view, { 34, 40, 48, 255 }, { 155, 165, 178, 255 }, { 220, 228, 236, 255 });
	const int w = pic.view.width, h = pic.view.height;
	const size_t step = std::max<size_t>(1, (feet.size() + 7999) / 8000);
	for (size_t k = 0; k < feet.size(); k += step) {
		const Vec3 q = DemoToMap(a, feet[k]);
		const int i = pic.view.CellX(q.x);
		const int j = pic.view.CellY(q.y);
		if (!pic.view.Inside(i, j)) continue;
		const auto color = AltEnvironment::LandingColor(AltEnvironment::LandingAt(pic.align, q), 255);
		// Flip Y so north (+Y) is top of image (matching AltEnvironment ShadeFloor)
		const int py = h - 1 - j;
		for (int dy = -1; dy <= 1; ++dy) {
			for (int dx = -1; dx <= 1; ++dx) {
				const int xx = i + dx, yy = py + dy;
				if (xx < 0 || xx >= w || yy < 0 || yy >= h) continue;
				uint8_t* dst = px.data() + (size_t(yy) * size_t(w) + size_t(xx)) * 4;
				dst[0] = uint8_t((int(dst[0]) * 3 + int(color.r) * 7) / 10);
				dst[1] = uint8_t((int(dst[1]) * 3 + int(color.g) * 7) / 10);
				dst[2] = uint8_t((int(dst[2]) * 3 + int(color.b) * 7) / 10);
				dst[3] = 255;
			}
		}
	}
	return EncodePngRgba(w, h, px.data());
}

int FloorMatch(const FloorRaster& floor, const std::vector<Vec3>& feet, const Alignment& alignment) {
	if (feet.empty() || !floor.Valid()) return -1;
	const auto landings = AltEnvironment::CountLandings(floor, feet, alignment);
	return int(std::lround(100.0 * landings.Share(landings.on)));
}

std::mutex g_imgMx;
std::string g_previewPng;
std::atomic<unsigned> g_imgVer{ 0 };

void PublishPreviewPng(std::string png) {
	{
		std::lock_guard<std::mutex> lock(g_imgMx);
		g_previewPng = std::move(png);
	}
	++g_imgVer;
	static std::once_flag once;
	std::call_once(once, [] {
		LocalImageServer::Register("csgoport", [](const std::string& name, std::string& body, std::string& type) {
			if (name != "preview.png") return false;
			std::lock_guard<std::mutex> lock(g_imgMx);
			if (g_previewPng.empty()) return false;
			body = g_previewPng;
			type = "image/png";
			return true;
		});
	});
}

struct ProbeResult {
	bool ok = false;
	std::string error;
	std::vector<Vec3> feet;
	FloorRaster raster;
};

ProbeResult RunLegacyProbe(const std::wstring& demoPath, const std::atomic<bool>* cancel) {
	ProbeResult r;
	const std::wstring exe = FindCsgoPortHelper();
	if (exe.empty()) {
		r.error = "FilmmakerDemoCsgoPort.exe not found";
		return r;
	}
	const std::wstring projDir = DemoProjectStore_EnsureProjectDirectory(ProjectGame::Cs2, demoPath);
	const fs::path probeFile = fs::path(projDir) / L"csgo_probe_v2.json";
	std::error_code ec;
	bool needRun = true;
	if (fs::exists(probeFile, ec) && fs::file_size(probeFile, ec) > 64) {
		const auto srcTime = fs::last_write_time(demoPath, ec);
		const auto dstTime = fs::last_write_time(probeFile, ec);
		if (!ec && dstTime >= srcTime) needRun = false;
	}
	if (needRun) {
		std::wstring args = L"-in " + QuoteArg(demoPath) + L" -probe-paths " + QuoteArg(probeFile.wstring()) + L" -json";
		std::string stdoutStr;
		DWORD exitCode = 1;
		if (!RunHelperProcess(exe, args, stdoutStr, exitCode, cancel) || exitCode != 0) {
			r.error = ExtractHelperError(stdoutStr, "Failed to scan CS:GO demo paths");
			return r;
		}
	}
	std::ifstream f(probeFile);
	if (!f.is_open()) {
		r.error = "Unable to read CS:GO probe cache";
		return r;
	}
	std::stringstream ss;
	ss << f.rdbuf();
	JsonValue root;
	if (!JsonParse(ss.str(), root)) {
		r.error = "Corrupt CS:GO probe JSON";
		return r;
	}
	if (const JsonValue* arr = root.Find("feet"); arr && arr->type == JsonValue::Type::Array) {
		r.feet.reserve(arr->arr.size());
		for (const auto& pt : arr->arr) {
			if (pt.type == JsonValue::Type::Array && pt.arr.size() >= 3) {
				r.feet.push_back({ pt.arr[0].AsNumber(), pt.arr[1].AsNumber(), pt.arr[2].AsNumber() });
			}
		}
	}
	r.raster = BuildFeetRaster(r.feet, kAlignCell);
	r.ok = !r.feet.empty();
	if (!r.ok) r.error = "No player positions found in CS:GO demo";
	return r;
}

ProbeResult RunNativeProbe(const std::wstring& demoPath, const std::atomic<bool>* cancel) {
	ProbeResult r;
	const std::string bytes = ReadRoundPathsViaHelper(demoPath, r.error, cancel);
	Heatmap::DemoPaths paths;
	if (!Heatmap::LooksLikePaths(bytes.data(), bytes.size()) || !Heatmap::ParsePaths(bytes.data(), bytes.size(), paths, r.error)) {
		if (r.error.empty()) r.error = "Could not read CS2 player paths.";
		return r;
	}
	size_t total = 0;
	for (const auto& round : paths.rounds)
		for (const auto& player : round.players)
			for (const auto& sample : player.samples)
				total += (sample.flags & Heatmap::kOnGround) != 0;
	const size_t stride = std::max<size_t>(1, (total + 39999) / 40000);
	size_t grounded = 0;
	for (const auto& round : paths.rounds)
		for (const auto& player : round.players)
			for (const auto& sample : player.samples)
				if ((sample.flags & Heatmap::kOnGround) && grounded++ % stride == 0)
					r.feet.push_back({sample.x, sample.y, sample.z});
	r.ok = !r.feet.empty();
	if (r.ok) r.raster = BuildFeetRaster(r.feet, kAlignCell);
	else r.error = "No grounded player positions found in this CS2 demo.";
	return r;
}

struct ConvertResult {
	bool ok = false;
	std::wstring original;
	std::wstring ported;
	std::string error;
};

// Beside a converted demo from the moment it is handed to CS2 until it plays. Still there next time,
// the demo crashed the game or was refused.
fs::path LoadMarker(const fs::path& converted) {
	return converted.wstring() + L".loading";
}
fs::path g_loadMarker; // main thread
std::wstring g_loadingOriginal;

void PumpLoadMarker() {
	if (g_loadMarker.empty()) return;
	int tick = -1;
	if (!g_MirvTime.GetCurrentDemoTick(tick) || tick < 1) return;
	if (0 != _wcsicmp(fs::path(PlayingDemoPath()).filename().c_str(), fs::path(g_loadingOriginal).filename().c_str())) return;
	std::error_code ec;
	fs::remove(g_loadMarker, ec);
	g_loadMarker.clear();
}

std::string BuildMapSceneConfig(MapData::MapSources& sources) {
	const auto entities = MapData::ReadMapEntities(*sources.package);
	const auto skybox = MapData::FindSkyboxWorld(entities);
	const auto writeVector = [](const std::array<float, 3>& values) {
		return "[" + MapData::JsonNumber(values[0]) + "," + MapData::JsonNumber(values[1]) + "," + MapData::JsonNumber(values[2]) + "]";
	};
	const auto writeColor = [&](const std::array<float, 3>& values) {
		return writeVector({
			static_cast<float>(std::lround(std::clamp(values[0], 0.0f, 255.0f))),
			static_cast<float>(std::lround(std::clamp(values[1], 0.0f, 255.0f))),
			static_cast<float>(std::lround(std::clamp(values[2], 0.0f, 255.0f)))
		});
	};
	std::ostringstream json;
	json << "{\"World\":\"" << MapData::JsonEscape(skybox) << "\"";
	const auto writeSurface = [&](const char* key, const std::vector<MapData::MapEntity>& group) {
		for (const auto& entity : group) {
			if (entity.String("classname") != "env_sky" || entity.Integer("startdisabled", 0)) continue;
			const auto material = entity.String("skyname");
			if (material.empty()) continue;
			json << ",\"" << key << "\":{\"Material\":\"" << MapData::JsonEscape(material) << "\""
				<< ",\"Brightness\":" << MapData::JsonNumber(entity.Float("brightnessscale", 1.0f))
				<< ",\"Tint\":" << writeColor(entity.Vector("tint_color", {255, 255, 255}))
				<< ",\"Origin\":" << writeVector(entity.Vector("origin")) << "}";
			break;
		}
	};
	writeSurface("Surface", entities);
	if (!skybox.empty()) {
		const auto package = MapData::OpenReferencedPackage(sources, skybox + ".vpk");
		if (!package) throw MapData::MapDataError("Missing authored skybox package: " + skybox);
		const auto skyEntities = MapData::ReadMapEntities(*package);
		writeSurface("SkyboxSurface", skyEntities);
		for (const auto& camera : skyEntities) {
			if (camera.String("classname") != "sky_camera") continue;
			json << ",\"Camera\":{\"Origin\":" << writeVector(camera.Vector("origin"))
				<< ",\"Scale\":" << camera.Integer("scale", 16)
				<< ",\"FogEnabled\":" << (camera.Integer("fogenable", 0) ? "true" : "false")
				<< ",\"FogColor\":" << writeColor(camera.Vector("fogcolor", {255, 255, 255}))
				<< ",\"FogEnd\":" << MapData::JsonNumber(camera.Float("fogend", 0.0f))
				<< ",\"FogDensity\":" << MapData::JsonNumber(camera.Float("fogmaxdensity", 1.0f)) << "}";
			break;
		}
	}
	json << ",\"Brushes\":[";
	bool firstBrush = true;
	for (const auto& entity : entities) {
		if (entity.String("classname") != "func_brush" || entity.Integer("startdisabled", 0)) continue;
		if (fs::path(entity.resource).filename() != "default_ents.vents_c") continue;
		const auto model = entity.String("model");
		const auto renderMode = entity.Integer("rendermode", 0);
		if (fs::path(model).extension() != ".vmdl" || renderMode == 10) continue;
		if (!firstBrush) json << ',';
		firstBrush = false;
		json << "{\"Model\":\"" << MapData::JsonEscape(model) << "\""
			<< ",\"Origin\":" << writeVector(entity.Vector("origin"))
			<< ",\"Angles\":" << writeVector(entity.Vector("angles"))
			<< ",\"Color\":" << writeColor(entity.Vector("rendercolor", {255, 255, 255}))
			<< ",\"Alpha\":" << std::clamp(entity.Integer("renderamt", 255), 0, 255)
			<< ",\"RenderMode\":" << std::max(0, renderMode) << '}';
	}
	json << ']';
	json << "}";
	return json.str();
}

bool WriteCachedCollision(const std::string& map, const std::string& addon, const fs::path& collisionPath) {
	const fs::path cacheDir = Environment::MapDataFolder();
	const fs::path manifestPath = MapData::CacheManifestPath(cacheDir, map, addon);
	if (!MapData::CacheCurrent(manifestPath, map, addon)) return false;
	std::ifstream mf(manifestPath, std::ios::binary);
	if (!mf) return false;
	std::stringstream ss;
	ss << mf.rdbuf();
	JsonValue doc;
	if (!JsonParse(ss.str(), doc)) return false;
	const JsonValue* digest = doc.Find("physicsDigest");
	if (!digest || digest->AsString().size() != 64) return false;
	const fs::path physicsPath = cacheDir / (digest->AsString() + ".mvmocclusion");
	std::string err;
	auto payload = MapData::OpenCachePayload(physicsPath, err);
	if (!payload) return false;
	std::ofstream collision(collisionPath, std::ios::binary | std::ios::trunc);
	if (!collision) return false;
	collision << payload->rdbuf();
	collision.close();
	return !payload->bad() && static_cast<bool>(collision);
}

ConvertResult RunConvertJob(std::wstring original, std::string map, std::string addon, Alignment align,
		const std::atomic<bool>* cancel) {
	ConvertResult r;
	r.original = original;
	const std::wstring exe = FindCsgoPortHelper();
	if (exe.empty()) {
		r.error = "FilmmakerDemoCsgoPort.exe not found";
		return r;
	}
	const std::wstring projDir = DemoProjectStore_EnsureProjectDirectory(ProjectGame::Cs2, original);
	std::error_code ec;
	auto smokePath = fs::path(original);
	const auto smokeSuffix = "." + map + (addon.empty() ? "" : "." + addon) + ".native-smoke.dem";
	smokePath.replace_extension(Utf8ToWide(smokeSuffix));
	const bool hasSmokeCapture = fs::is_regular_file(smokePath, ec);

	// CS2 truncates a playdemo path at the final dot before appending .dem.
	char tag[192];
	snprintf(tag, sizeof(tag), "csgo_port_%s_%s_%lld_%lld_%lld_%lld%s.dem",
		map.c_str(), addon.empty() ? "official" : addon.c_str(),
		std::llround(align.x * 100), std::llround(align.y * 100),
		std::llround(align.z * 100), std::llround(align.yaw * 100),
		hasSmokeCapture ? "_smoke" : "");
	const fs::path outPath = fs::path(projDir) / Utf8ToWide(tag);

	// A conversion that is damaged, or that never got as far as playing last time, is thrown away and
	// made again from the original.
	if (fs::exists(outPath, ec) && (fs::exists(LoadMarker(outPath), ec)
		|| !DemoCsgoPort_FindDamage(outPath.wstring()).empty())) {
		MvmDebugLog_LinefAlways("csgoport", "discarding the converted demo, it did not load or is damaged");
		if (!fs::remove(outPath, ec) && fs::exists(outPath, ec)) {
			r.error = "The old converted demo is in use. Close it and try again.";
			return r;
		}
	}
	fs::remove(LoadMarker(outPath), ec);
	if (fs::exists(outPath, ec) && fs::file_size(outPath, ec) > 65536) {
		const auto srcTime = fs::last_write_time(original, ec);
		const auto dstTime = !ec ? fs::last_write_time(outPath, ec) : fs::file_time_type::min();
		const auto helperTime = !ec ? fs::last_write_time(exe, ec) : fs::file_time_type::max();
		const auto smokeTime = !ec && hasSmokeCapture ? fs::last_write_time(smokePath, ec) : fs::file_time_type::min();
		if (!ec && dstTime >= srcTime && dstTime >= helperTime && dstTime >= smokeTime) {
			r.ok = true;
			r.ported = outPath.wstring();
			return r;
		}
	}

	const fs::path cs2Root = MapData::ResolveCs2Root();
	auto scenePath = outPath;
	scenePath.replace_extension(L".map-scene.json");
	auto collisionPath = outPath;
	collisionPath.replace_extension(L".map-collision");
	bool hasCollision = false;
	try {
		auto sources = MapData::OpenMapSources(cs2Root, map, addon);
		const auto sceneConfig = BuildMapSceneConfig(sources);
		std::ofstream scene(scenePath, std::ios::binary | std::ios::trunc);
		scene << sceneConfig;
		scene.close();
		if (!scene) throw MapData::MapDataError("Could not write target map metadata");
		try {
			hasCollision = WriteCachedCollision(map, addon, collisionPath);
			if (!hasCollision) {
				const auto raw = MapData::SerializeOcclusion(MapData::BuildOcclusionMesh(*sources.package, map));
				std::ofstream collision(collisionPath, std::ios::binary | std::ios::trunc);
				collision.write(reinterpret_cast<const char*>(raw.data()), raw.size());
				collision.close();
				hasCollision = static_cast<bool>(collision);
			}
		} catch (const std::exception& e) {
			MvmDebugLog_LinefAlways("csgoport", "no map collision for blood decals: %s", e.what());
		}
	} catch (const std::exception& e) {
		r.error = e.what();
		return r;
	}

	std::wostringstream args;
	args << L"-in " << QuoteArg(original)
		 << L" -out " << QuoteArg(outPath.wstring())
		 << L" -map " << QuoteArg(Utf8ToWide(map))
		 << L" -json";
	if (!addon.empty()) args << L" -addon " << QuoteArg(Utf8ToWide(addon));
	args << L" -map-scene-file " << QuoteArg(scenePath.wstring());
	if (hasCollision) args << L" -map-collision " << QuoteArg(collisionPath.wstring());
	if (hasSmokeCapture) args << L" -native-smoke-demo " << QuoteArg(smokePath.wstring());
	if (!cs2Root.empty()) args << L" -cs2-dir " << QuoteArg(cs2Root.wstring());
	char num[128];
	snprintf(num, sizeof(num), " -ox %.2f -oy %.2f -oz %.2f -oyaw %.2f", align.x, align.y, align.z, align.yaw);
	args << Utf8ToWide(num);

	std::string stdoutStr;
	DWORD exitCode = 1;
	const bool helperRan = RunHelperProcess(exe, args.str(), stdoutStr, exitCode, cancel);
	fs::remove(collisionPath, ec);
	if (!helperRan || exitCode != 0 || !fs::exists(outPath, ec)) {
		r.error = ExtractHelperError(stdoutStr, "CS:GO demo conversion failed");
		return r;
	}
	DemoKeyframes_EmbedConvertedSeekPoints(outPath.wstring());
	if (const std::string damage = DemoCsgoPort_FindDamage(outPath.wstring()); !damage.empty()) {
		fs::remove(outPath, ec);
		r.error = "This demo could not be converted correctly (" + damage + ").";
		return r;
	}
	r.ok = true;
	r.ported = outPath.wstring();
	return r;
}

struct MapCheck {
	std::shared_ptr<TargetPicture> picture;
	Alignment alignment;
	int fitPercent = -1;
};

struct State {
	bool open = false;
	bool legacy = false;
	uint64_t session = 0;
	std::wstring requestedDemo;
	std::wstring demoPath;
	std::string sourceMap;
	std::vector<TargetMapOption> maps;
	std::vector<int> mapsToCheck;
	bool mapsScanned = false;
	int selectedIndex = -1;
	Alignment align;
	int fitPercent = -1;
	std::string error;
	bool probing = false;
	bool loadingMap = false;
	bool converting = false;
	std::shared_ptr<const ProbeResult> paths;
	std::shared_ptr<TargetPicture> targetPic;
	std::atomic<bool> cancel{false};

	int checkingIndex = -1;
	bool previewDirty = false;
	bool idleCleaned = true;
	std::future<std::vector<TargetMapOption>> mapsJob;
	std::future<ProbeResult> probeJob;
	std::future<MapCheck> mapJob;
	std::future<ConvertResult> convertJob;
	std::future<std::pair<AltEnvironment::MapInfo, std::string>> resolveJob;
	std::future<std::string> previewJob;
	std::atomic<uint64_t> version{1};
};

State& S() {
	static State s;
	return s;
}

void Bump() {
	S().version.fetch_add(1, std::memory_order_relaxed);
}

void StartPreviewJobIfNeeded() {
	auto& s = S();
	if (!s.open || !s.previewDirty || s.previewJob.valid()) return;
	if (!s.targetPic || !s.targetPic->view.Valid()) { s.previewDirty = false; return; }
	s.previewDirty = false;
	auto pic = s.targetPic;
	auto paths = s.paths;
	const Alignment align = s.align;
	s.previewJob = std::async(std::launch::async, [pic = std::move(pic), paths = std::move(paths), align]() {
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
		static const std::vector<Vec3> empty;
		const auto& feet = paths ? paths->feet : empty;
		return RenderCompositePreviewPng(*pic, feet, align);
	});
}

void RefreshPreview() {
	auto& s = S();
	if (!s.targetPic || !s.targetPic->view.Valid()) return;
	static const std::vector<Vec3> empty;
	const auto& feet = s.paths ? s.paths->feet : empty;
	s.fitPercent = FloorMatch(s.targetPic->align, feet, s.align);
	s.previewDirty = true;
	StartPreviewJobIfNeeded();
}

void SelectMap(int index) {
	auto& s = S();
	if (index == s.selectedIndex) return;
	s.selectedIndex = index;
	s.align = s.maps[index].alignment;
	s.fitPercent = s.maps[index].fitPercent;
	s.error.clear();
	if (s.maps[index].checked) {
		if (auto cached = FindCachedTargetPicture(s.maps[index].info.map, s.maps[index].info.addon, true)) {
			s.targetPic = std::move(cached);
			s.loadingMap = false;
			RefreshPreview();
			Bump();
			return;
		}
	}
	s.loadingMap = true;
	s.targetPic.reset();
	Bump();
}

void StartNextMapCheck() {
	auto& s = S();
	if (!s.open || s.probing || s.mapJob.valid() || s.converting) return;
	int index = s.loadingMap ? s.selectedIndex : -1;
	if (index < 0 && s.paths && s.paths->ok) {
		for (const int candidate : s.mapsToCheck) {
			if (!s.maps[candidate].checked) {
				index = candidate;
				break;
			}
		}
	}
	if (index < 0) return;
	const bool needView = (index == s.selectedIndex);
	s.checkingIndex = index;
	s.mapJob = std::async(std::launch::async, [option = s.maps[index], paths = s.paths, &cancel = s.cancel, needView]() {
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
		MapCheck result;
		result.picture = BuildTargetPicture(option.info.map, option.info.addon, &cancel, needView);
		result.alignment = option.alignment;
		if (cancel || !paths || !paths->ok || !result.picture->align.Valid()) return result;
		if (!option.checked && !option.original && paths->raster.Valid()) {
			AutoAlignOptions opts;
			opts.threads = std::clamp(int(std::thread::hardware_concurrency()) - 2, 2, 8);
			opts.workerInit = [] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); };
			const auto match = AutoAlign(paths->raster, result.picture->align, paths->feet, opts);
			if (match.ok) result.alignment = match.alignment;
		}
		result.fitPercent = FloorMatch(result.picture->align, paths->feet, result.alignment);
		return result;
	});
}

template <class T> bool Ready(const std::future<T>& f) {
	return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

bool HasJobs(const State& s) {
	return s.mapsJob.valid() || s.probeJob.valid() || s.mapJob.valid() || s.convertJob.valid()
		|| s.resolveJob.valid() || s.previewJob.valid();
}

void ReleaseIdleBuffers(State& s) {
	if (s.paths) s.paths.reset();
	if (s.targetPic) s.targetPic.reset();
	if (!s.maps.empty()) { s.maps.clear(); s.maps.shrink_to_fit(); }
	if (!s.mapsToCheck.empty()) { s.mapsToCheck.clear(); s.mapsToCheck.shrink_to_fit(); }
	{
		std::lock_guard<std::mutex> lock(g_imgMx);
		if (!g_previewPng.empty()) { g_previewPng.clear(); g_previewPng.shrink_to_fit(); }
	}
	{
		std::lock_guard<std::mutex> lock(g_picCacheMx);
		g_picCache.clear();
		g_picCacheLru.clear();
	}
}

void StartPicker(const std::wstring& demoPath) {
	auto& s = S();
	const auto header = ReadDemoHeader(demoPath);
	s.open = true;
	s.idleCleaned = false;
	++s.session;
	s.legacy = header.isCsgo;
	s.demoPath = demoPath;
	s.sourceMap = header.map;
	s.maps.clear();
	s.mapsToCheck.clear();
	s.mapsScanned = !header.ok;
	s.selectedIndex = -1;
	s.align = {};
	s.fitPercent = -1;
	s.error = header.ok ? "" : "Could not read this demo.";
	s.paths.reset();
	s.targetPic.reset();
	s.probing = header.ok;
	s.loadingMap = false;
	s.converting = false;
	s.cancel = false;
	if (header.ok) {
		s.mapsJob = std::async(std::launch::async, [header] {
			return ScanTargetMaps(header.map, header.addons, header.isCsgo);
		});
		s.probeJob = std::async(std::launch::async, [demoPath, legacy = s.legacy, &cancel = s.cancel] {
			return legacy ? RunLegacyProbe(demoPath, &cancel) : RunNativeProbe(demoPath, &cancel);
		});
	}
	Bump();
	MvmDebugLog_LinefAlways("csgoport", "map picker demo=%s map=%s legacy=%d", WideToUtf8(demoPath).c_str(), header.map.c_str(), s.legacy);
}

void PlayNativeWithMap(const AltEnvironment::MapInfo& map) {
	auto& s = S();
	if (!AltEnvironment::SavePlaybackMap(s.demoPath, map, s.align)) {
		s.error = "Could not save the demo's playback map.";
		Bump();
		return;
	}
	const std::wstring original = s.demoPath;
	DemoCsgoPort_Close();
	WatchDemoPath(original);
}

} // namespace

void DemoCsgoPort_Open(const std::wstring& demoPath) {
	if (S().open && S().demoPath == demoPath) return;
	DemoCsgoPort_Close();
	if (HasJobs(S())) S().requestedDemo = demoPath;
	else StartPicker(demoPath);
}

void DemoCsgoPort_Close() {
	auto& s = S();
	s.requestedDemo.clear();
	if (!s.open) return;
	s.open = false;
	s.previewDirty = false;
	s.cancel = true;
	s.mapsToCheck.clear();
	{
		std::lock_guard<std::mutex> lock(g_imgMx);
		g_previewPng.clear();
		g_previewPng.shrink_to_fit();
	}
	if (!HasJobs(s)) {
		ReleaseIdleBuffers(s);
		s.idleCleaned = true;
	}
	Bump();
}

bool DemoCsgoPort_IsOpen() {
	return S().open;
}

uint64_t DemoCsgoPort_Version() {
	return S().version.load(std::memory_order_relaxed);
}

std::string DemoCsgoPort_BuildJson() {
	const auto& s = S();
	JsonBuilder j;
	j.BeginObject();
	j.BoolField("open", s.open);
	j.BoolField("legacy", s.legacy);
	j.IntField("session", s.session);
	j.StringField("sourceMap", s.sourceMap);
	j.BoolField("mapsScanned", s.mapsScanned);
	j.IntField("selectedIndex", s.selectedIndex);
	j.BoolField("probing", s.probing);
	j.BoolField("hasPaths", s.paths && s.paths->ok);
	j.BoolField("loadingMap", s.loadingMap);
	j.BoolField("converting", s.converting);
	j.BoolField("canLaunch", s.selectedIndex >= 0 && (!s.loadingMap || s.maps[s.selectedIndex].checked));
	j.BoolField("canAlign", s.targetPic && s.targetPic->align.Valid() && s.paths && s.paths->ok
		&& s.selectedIndex >= 0 && !s.maps[s.selectedIndex].original);
	j.IntField("fitPercent", s.fitPercent);
	j.StringField("mapError", s.targetPic ? s.targetPic->error : "");
	j.StringField("probeError", s.paths ? s.paths->error : "");
	j.StringField("error", s.error);
	j.DoubleField("ox", s.align.x);
	j.DoubleField("oy", s.align.y);
	j.DoubleField("oz", s.align.z);
	j.DoubleField("oyaw", s.align.yaw);
	const auto base = s.targetPic && s.targetPic->view.Valid() ? LocalImageServer::Url("csgoport") : std::string();
	j.StringField("previewUrl", base.empty() ? "" : (base + "preview.png?v=" + std::to_string(g_imgVer.load())));
	j.Key("maps");
	j.BeginArray();
	for (size_t i = 0; i < s.maps.size(); ++i) {
		const auto& m = s.maps[i];
		j.BeginObject();
		j.IntField("index", int64_t(i));
		j.StringField("map", m.info.map);
		j.StringField("title", m.info.title);
		j.StringField("addon", m.info.addon);
		j.BoolField("original", m.original);
		j.BoolField("workshop", m.info.workshop);
		j.BoolField("recommended", m.recommended);
		j.BoolField("checked", m.checked);
		j.IntField("fitPercent", m.fitPercent);
		j.EndObject();
	}
	j.EndArray();
	j.EndObject();
	return j.Str();
}

bool DemoCsgoPort_HandleCommand(const std::string& line) {
	if (line.rfind("csgoport ", 0) != 0 && line != "csgoport") return false;
	auto& s = S();
	const std::string arg = line.size() > 9 ? line.substr(9) : "";
	if (arg == "close" || arg == "cancel") {
		DemoCsgoPort_Close();
		return true;
	}
	if (!s.open || s.converting) return true;
	if (arg == "checks" || arg.rfind("checks ", 0) == 0) {
		std::istringstream input(arg.size() > 7 ? arg.substr(7) : std::string());
		s.mapsToCheck.clear();
		int index;
		while (input >> index)
			if (index >= 0 && index < int(s.maps.size())) s.mapsToCheck.push_back(index);
		return true;
	}
	if (arg.rfind("pick ", 0) == 0) {
		int index;
		const char* end = arg.data() + arg.size();
		const auto parsed = std::from_chars(arg.data() + 5, end, index);
		if (parsed.ec == std::errc{} && parsed.ptr == end && index >= 0 && index < int(s.maps.size())) SelectMap(index);
		return true;
	}
	if (arg == "original" && !s.legacy && !s.sourceMap.empty()) {
		PlayNativeWithMap({});
		return true;
	}
	if (s.selectedIndex < 0) return true;
	const auto& m = s.maps[s.selectedIndex];
	if (s.loadingMap && (arg != "launch" || !m.checked)) return true;
	if ((arg == "align" || arg == "reset") && !m.original) {
		s.align = arg == "align" ? m.alignment : Alignment{};
		RefreshPreview();
		Bump();
		return true;
	}
	if (arg.rfind("nudge ", 0) == 0 && !m.original) {
		double dx = 0, dy = 0, dz = 0, dyaw = 0;
		if (sscanf(arg.c_str() + 6, "%lf %lf %lf %lf", &dx, &dy, &dz, &dyaw) >= 1 &&
			std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dz) && std::isfinite(dyaw)) {
			s.align.x += dx;
			s.align.y += dy;
			s.align.z += dz;
			s.align.yaw = NormalizeYaw(s.align.yaw + dyaw);
			RefreshPreview();
			Bump();
		}
		return true;
	}
	if (arg == "launch") {
		if (m.original) {
			PlayNativeWithMap({});
			return true;
		}
		s.converting = true;
		s.error.clear();
		if (s.legacy) {
			s.convertJob = std::async(std::launch::async, [orig = s.demoPath, info = m.info, al = s.align, &cancel = s.cancel] {
				return RunConvertJob(orig, info.map, info.addon, al, &cancel);
			});
		} else {
			s.resolveJob = std::async(std::launch::async, [info = m.info]() mutable {
				std::string error;
				AltEnvironment::ResolveInstalledMap(info, error);
				return std::make_pair(std::move(info), std::move(error));
			});
		}
		Bump();
	}
	return true;
}

void DemoCsgoPort_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* /*cmd*/) {
	if (argc < 3) {
		advancedfx::Message("Usage: mirv_filmmaker csgoport <open <path> | status | checks <indices> | pick <idx> | align | reset | launch | close>\n");
		return;
	}
	std::string sub = args->ArgV(2);
	if (0 == _stricmp(sub.c_str(), "open") && argc >= 4) {
		DemoCsgoPort_Open(Utf8ToWide(args->ArgV(3)));
		return;
	}
	if (sub == "status") {
		advancedfx::Message("%s\n", DemoCsgoPort_BuildJson().c_str());
		return;
	}
	std::string line = "csgoport " + sub;
	for (int i = 3; i < argc; ++i) {
		line += " ";
		line += args->ArgV(i);
	}
	DemoCsgoPort_HandleCommand(line);
}

std::string DemoCsgoPort_FindDamage(const std::wstring& convertedDemo) {
	{
		std::ifstream file(fs::path(convertedDemo), std::ios::binary);
		const std::string missing = CsgoPortMissingBaseline(file);
		if (!missing.empty()) return missing + " data is missing";
	}
	return DemoKeyframes_FindDamage(convertedDemo);
}

void DemoCsgoPort_Tick() {
	PumpLoadMarker();
	auto& s = S();
	if (Ready(s.mapsJob)) {
		auto maps = s.mapsJob.get();
		if (s.open) {
			s.maps = std::move(maps);
			s.mapsScanned = true;
			if (!s.maps.empty()) SelectMap(0);
			else Bump();
		}
	}
	if (Ready(s.probeJob)) {
		auto result = s.probeJob.get();
		s.probing = false;
		if (s.open) {
			s.paths = std::make_shared<ProbeResult>(std::move(result));
			Bump();
		}
	}
	if (Ready(s.mapJob)) {
		auto result = s.mapJob.get();
		if (s.open) {
			auto& map = s.maps[s.checkingIndex];
			map.checked = true;
			map.fitPercent = result.fitPercent;
			map.alignment = result.alignment;
			if (s.checkingIndex == s.selectedIndex) {
				s.align = result.alignment;
				s.fitPercent = result.fitPercent;
				if (result.picture && (result.picture->view.Valid() || !result.picture->error.empty())) {
					s.targetPic = std::move(result.picture);
					s.loadingMap = false;
					RefreshPreview();
				}
			}
			MvmDebugLog_LinefAlways("csgoport", "floor match %s addon=%s fit=%d samples=%zu align=(%.2f %.2f %.2f %.2f) %s",
				map.info.map.c_str(), map.info.addon.c_str(), map.fitPercent, s.paths ? s.paths->feet.size() : 0,
				map.alignment.x, map.alignment.y, map.alignment.z, map.alignment.yaw,
				s.checkingIndex == s.selectedIndex ? "selected" : "");
			Bump();
		}
	}
	if (Ready(s.convertJob)) {
		ConvertResult cr = s.convertJob.get();
		s.converting = false;
		if (s.open) {
			if (cr.ok) {
				DemoCsgoPort_Close();
				MvmDebugLog_LinefAlways("csgoport", "ported %s -> %s", WideToUtf8(cr.original).c_str(), WideToUtf8(cr.ported).c_str());
				g_loadMarker = LoadMarker(cr.ported);
				g_loadingOriginal = cr.original;
				std::ofstream(g_loadMarker).put('1');
				PlayResolvedDemo(cr.original, cr.ported);
			} else {
				s.error = cr.error;
				Bump();
			}
		}
	}
	if (Ready(s.resolveJob)) {
		auto [map, error] = s.resolveJob.get();
		s.converting = false;
		if (s.open) {
			if (error.empty()) PlayNativeWithMap(map);
			else {
				s.error = std::move(error);
				Bump();
			}
		}
	}
	if (Ready(s.previewJob)) {
		std::string png = s.previewJob.get();
		if (s.open && !png.empty()) {
			PublishPreviewPng(std::move(png));
			Bump();
		}
		if (s.open && s.previewDirty)
			StartPreviewJobIfNeeded();
	}
	if (!s.open && s.requestedDemo.empty() && !HasJobs(s)) {
		if (!s.idleCleaned) {
			ReleaseIdleBuffers(s);
			s.idleCleaned = true;
		}
		return;
	}
	if (!s.requestedDemo.empty() && !HasJobs(s)) {
		auto path = std::exchange(s.requestedDemo, {});
		StartPicker(path);
	}
	StartNextMapCheck();
}

void DemoCsgoPort_Shutdown() {
	g_shuttingDown.store(true, std::memory_order_relaxed);
	{
		std::lock_guard<std::mutex> lock(g_procMx);
		for (HANDLE h : g_activeProcs) {
			if (h) TerminateProcess(h, 1);
		}
	}
	DemoCsgoPort_Close();
	auto& s = S();
	if (s.mapsJob.valid()) s.mapsJob.wait();
	if (s.probeJob.valid()) s.probeJob.wait();
	if (s.mapJob.valid()) s.mapJob.wait();
	if (s.convertJob.valid()) s.convertJob.wait();
	if (s.resolveJob.valid()) s.resolveJob.wait();
	if (s.previewJob.valid()) s.previewJob.wait();
	ReleaseIdleBuffers(s);
}

} // namespace Filmmaker
