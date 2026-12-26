#include "DemoInfoHelper.h"

#include "DemoHelperProcess.h"
#include "DemoProjectStore.h"
#include "../Platform/JsonParser.h"

#include <Windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cwctype>
#include <fstream>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace Filmmaker {

namespace {

// Must match FilmmakerDemoInfo's schemaVersion. A cached scoreboard.fmjson whose
// "v" differs was produced by an older helper and is discarded.
// v5: added top-level "events" (weapon/C4 drop + pickup ticks) for Follow Camera.
// v6: parser switched to demoinfocs-golang; "team" is the real end-of-match side
//     and MVPs / per-round MVP+side are populated for every parsed demo.
// v7: per-round MVP is now attributed to the round that actually ended (the
//     m_iMVPs delta is read AFTER the round commits), fixing stars that were
//     shifted one round too early on the round-performance timeline.
// v11: weapon_drop (a death) carries killer, weapon and hs for the timeline's kill markers.
constexpr int kSchemaVersion = 11;

// The negative result for a demo the helper gave up on (memory cap or crash), cached in place of its
// output so the demo is not parsed again until it or the helper changes.
const std::string kGaveUpError = "demo info helper ran out of memory or crashed on this demo";
const std::string kGaveUpJson = "{\"ok\":false,\"error\":\"" + kGaveUpError + "\"}";

// The same for a run that hit the time limit. Never cached: a busy PC can cause it, so the next open
// tries the demo again.
const std::string kTimedOutError = "demo info helper timed out on this demo";
const std::string kTimedOutJson = "{\"ok\":false,\"error\":\"" + kTimedOutError + "\"}";

// Directory containing this DLL (HLAE's bin\x64 when injected from staging).
std::wstring SelfModuleDir() {
	HMODULE h = nullptr;
	GetModuleHandleExW(
		GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCWSTR>(&SelfModuleDir), &h);
	wchar_t buf[MAX_PATH];
	DWORD n = GetModuleFileNameW(h, buf, MAX_PATH);
	std::wstring path(buf, n);
	size_t slash = path.find_last_of(L"\\/");
	return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

bool FileExists(const std::wstring& p) {
	DWORD a = GetFileAttributesW(p.c_str());
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::string WideToUtf8(const std::wstring& s) {
	if (s.empty()) return std::string();
	int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
	if (n <= 0) return std::string();
	std::string out((size_t)n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n, nullptr, nullptr);
	return out;
}

// Locates FilmmakerDemoInfo.exe. An explicit override wins, then a few staging
// layouts relative to this DLL are tried (cached once per process).
std::wstring FindHelperExe() {
	wchar_t over[MAX_PATH];
	DWORD n = GetEnvironmentVariableW(L"MIRV_FILMMAKER_DEMOINFO", over, MAX_PATH);
	if (n > 0 && n < MAX_PATH && FileExists(over))
		return std::wstring(over, n);

	static std::mutex s_exeMx;
	static bool s_probed = false;
	static std::wstring s_cached;
	std::lock_guard<std::mutex> lock(s_exeMx);
	if (s_probed)
		return s_cached;

	std::wstring dir = SelfModuleDir();
	if (!dir.empty()) {
		const wchar_t* rels[] = {
			L"\\FilmmakerDemoInfo\\FilmmakerDemoInfo.exe", // <dir>\FilmmakerDemoInfo\...
			L"\\FilmmakerDemoInfo.exe",                    // <dir>\FilmmakerDemoInfo.exe
			L"\\..\\FilmmakerDemoInfo\\FilmmakerDemoInfo.exe", // <dir>\..\FilmmakerDemoInfo\...
		};
		for (const wchar_t* rel : rels) {
			std::wstring cand = dir + rel;
			if (FileExists(cand)) {
				s_cached = std::move(cand);
				break;
			}
		}
	}
	s_probed = true;
	return s_cached;
}

// Per-demo in-flight deduplication so concurrent callers (DemoLibrary Phase 2, DemoScan,
// RoundHeatmap) share one subprocess execution and read the freshly written cache instead of
// spawning duplicate FilmmakerDemoInfo.exe processes for the same uncached demo.
std::mutex g_inflightMx;
std::condition_variable g_inflightCv;
std::unordered_set<std::wstring> g_inflightKeys;

std::wstring MakeInflightKey(const std::wstring& demoPath, const wchar_t* mode) {
	std::wstring key;
	key.reserve(demoPath.size() + 8);
	for (wchar_t c : demoPath)
		key.push_back((wchar_t)towlower(c == L'/' ? L'\\' : c));
	key.push_back(L'|');
	key.append(mode);
	return key;
}

struct InflightSlot {
	std::wstring key;
	bool owned = false;
	bool waited = false; // true if another thread ran while we waited -> caller should re-check cache

	InflightSlot(const std::wstring& k, const std::atomic<bool>* cancel) : key(k) {
		std::unique_lock<std::mutex> lk(g_inflightMx);
		while (g_inflightKeys.count(key)) {
			waited = true;
			if (cancel && cancel->load()) return;
			g_inflightCv.wait_for(lk, std::chrono::milliseconds(50));
		}
		if (cancel && cancel->load()) return;
		g_inflightKeys.insert(key);
		owned = true;
	}
	~InflightSlot() { Release(); }
	void Release() {
		if (!owned) return;
		{
			std::lock_guard<std::mutex> lk(g_inflightMx);
			g_inflightKeys.erase(key);
		}
		owned = false;
		g_inflightCv.notify_all();
	}
	InflightSlot(const InflightSlot&) = delete;
	InflightSlot& operator=(const InflightSlot&) = delete;
};

bool GetWriteTime(const std::wstring& path, ULONGLONG& out) {
	WIN32_FILE_ATTRIBUTE_DATA fad;
	if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad))
		return false;
	ULARGE_INTEGER u;
	u.LowPart = fad.ftLastWriteTime.dwLowDateTime;
	u.HighPart = fad.ftLastWriteTime.dwHighDateTime;
	out = u.QuadPart;
	return true;
}

std::string ReadFileUtf8(const std::wstring& path) {
	std::ifstream f(path, std::ios::binary | std::ios::ate);
	if (!f)
		return std::string();
	const std::streamoff sz = f.tellg();
	if (sz <= 0)
		return std::string();
	std::string out((size_t)sz, '\0');
	f.seekg(0, std::ios::beg);
	if (!f.read(out.data(), sz))
		return std::string();
	return out;
}

// Writes a temporary file next to path, then moves it over path in one step. Two scans of the same
// demo (the UI's round list and the heat map) can finish together: each writes its own temporary
// file, and a reader never sees a half-written cache.
void WriteFileUtf8(const std::wstring& path, const std::string& data) {
	const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetCurrentThreadId()) + L".tmp";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f)
			return;
		f.write(data.data(), (std::streamsize)data.size());
		if (!f) {
			f.close();
			DeleteFileW(tmp.c_str());
			return;
		}
	}
	if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		DeleteFileW(tmp.c_str());
}

// Caches a helper result, except a timed out one.
void CacheResult(const std::wstring& path, const std::string& json) {
	if (!path.empty() && json != kTimedOutJson)
		WriteFileUtf8(path, json);
}

// Runs exe with its arguments (empty ones are skipped), returns its stdout. Empty when the run was
// cancelled or could not start. A helper that died without printing (it hit the memory cap, or
// crashed) returns kGaveUpJson instead, which the callers cache so the same demo is not parsed again
// on every launch. One that hit the time limit returns kTimedOutJson.
std::string RunCaptureStdoutArgs(const std::wstring& exe, const std::vector<std::wstring>& args,
	const std::atomic<bool>* cancel) {
	std::wstring cmd = L"\"" + exe + L"\"";
	for (const std::wstring& a : args) {
		if (!a.empty()) cmd += L" \"" + a + L"\"";
	}

	constexpr ULONGLONG kMaxRunMs = 120000; // hard ceiling against a hung/runaway helper
	DemoHelperRun run = RunDemoHelper(exe, cmd, kDemoHelperMemoryLimit, kMaxRunMs, cancel);
	if (run.timedOut)
		return kTimedOutJson;
	if (run.exited && run.exitCode != 0 && run.out.empty())
		return kGaveUpJson;
	return run.out;
}

bool ParseJsonRoot(const JsonValue& root, DemoHelperResult& out) {
	if (root.type != JsonValue::Type::Object) {
		out.error = "helper output was not valid JSON";
		return false;
	}
	const JsonValue* okv = root.Find("ok");
	if (!okv || !okv->AsBool(false)) {
		if (const JsonValue* e = root.Find("error")) out.error = e->AsString("helper returned ok=false");
		if (out.error.empty()) out.error = "helper returned ok=false";
		return false;
	}

	out.ok = true;
	if (const JsonValue* v = root.Find("v")) out.schemaVersion = v->AsInt();
	if (const JsonValue* v = root.Find("namesOnly")) out.namesOnly = v->AsBool();
	if (const JsonValue* v = root.Find("map")) out.map = v->AsString();
	if (const JsonValue* v = root.Find("durationSeconds")) out.durationSeconds = v->AsInt();
	if (const JsonValue* v = root.Find("teamScore0")) out.teamScore0 = v->AsInt();
	if (const JsonValue* v = root.Find("teamScore1")) out.teamScore1 = v->AsInt();
	if (const JsonValue* v = root.Find("hasScoreboard")) out.hasScoreboard = v->AsBool();

	if (const JsonValue* players = root.Find("players"); players && players->type == JsonValue::Type::Array) {
		for (const auto& pj : players->arr) {
			if (pj.type != JsonValue::Type::Object) continue;
			ScoreboardPlayer p;
			if (const JsonValue* v = pj.Find("name")) p.name = v->AsString("[unknown]");
			if (const JsonValue* v = pj.Find("accountId")) p.accountId = (uint32_t)v->AsNumber();
			if (const JsonValue* v = pj.Find("k")) p.kills = v->AsInt();
			if (const JsonValue* v = pj.Find("a")) p.assists = v->AsInt();
			if (const JsonValue* v = pj.Find("d")) p.deaths = v->AsInt();
			if (const JsonValue* v = pj.Find("score")) p.score = v->AsInt();
			if (const JsonValue* v = pj.Find("mvps")) p.mvps = v->AsInt();
			if (const JsonValue* v = pj.Find("team")) p.teamIndex = v->AsInt();
			if (const JsonValue* pr = pj.Find("perRound"); pr && pr->type == JsonValue::Type::Array) {
				p.perRound.reserve(pr->arr.size());
				for (const auto& rj : pr->arr) {
					if (rj.type != JsonValue::Type::Object) continue;
					RoundStat rs;
					if (const JsonValue* v = rj.Find("k")) rs.kills = v->AsInt();
					if (const JsonValue* v = rj.Find("hs")) rs.headshots = v->AsInt();
					if (const JsonValue* v = rj.Find("d")) rs.died = v->AsInt();
					if (const JsonValue* v = rj.Find("w")) rs.won = v->AsInt();
					if (const JsonValue* v = rj.Find("side")) rs.side = v->AsInt();
					if (const JsonValue* v = rj.Find("mvp")) rs.mvp = v->AsInt();
					p.perRound.push_back(rs);
				}
			}
			out.players.push_back(std::move(p));
		}
	}
	if (!out.players.empty())
		out.hasScoreboard = true;

	if (const JsonValue* events = root.Find("events"); events && events->type == JsonValue::Type::Array) {
		out.events.reserve(events->arr.size());
		for (const auto& ej : events->arr) {
			if (ej.type != JsonValue::Type::Object) continue;
			DemoEvent e;
			if (const JsonValue* v = ej.Find("tick")) e.tick = v->AsInt();
			if (const JsonValue* v = ej.Find("type")) e.type = v->AsString();
			if (const JsonValue* v = ej.Find("item")) e.item = v->AsString();
			if (const JsonValue* v = ej.Find("accountId")) e.accountId = (uint32_t)v->AsNumber();
			if (const JsonValue* v = ej.Find("killer")) e.killerAccountId = (uint32_t)v->AsNumber();
			if (const JsonValue* v = ej.Find("weapon")) e.weapon = v->AsString();
			if (const JsonValue* v = ej.Find("hs")) e.headshot = v->AsBool();
			out.events.push_back(std::move(e));
		}
	}
	return true;
}

bool ParseJson(const std::string& json, DemoHelperResult& out) {
	JsonValue root;
	if (!JsonParse(json, root) || root.type != JsonValue::Type::Object) {
		out.error = "helper output was not valid JSON";
		return false;
	}
	return ParseJsonRoot(root, out);
}

bool TryLoadCachedScoreboard(const std::wstring& cachePath, const std::wstring& exe,
	bool haveDemoTime, ULONGLONG demoTime, bool haveHelperTime, ULONGLONG helperTime,
	bool wantNamesFast, DemoHelperResult& out) {
	ULONGLONG cacheTime = 0;
	if (!GetWriteTime(cachePath, cacheTime)
		|| (haveDemoTime && cacheTime < demoTime)
		|| (haveHelperTime && cacheTime < helperTime))
		return false;
	std::string cachedJson = ReadFileUtf8(cachePath);
	JsonValue cachedRoot;
	if (cachedJson.empty() || !JsonParse(cachedJson, cachedRoot)
		|| cachedRoot.type != JsonValue::Type::Object)
		return false;
	const JsonValue* okv = cachedRoot.Find("ok");
	if (!okv || !okv->AsBool(false)) {
		if (const JsonValue* e = cachedRoot.Find("error"))
			out.error = e->AsString("cached helper result is ok=false");
		else
			out.error = "cached helper result is ok=false";
		return true; // cached negative result (ok == false)
	}
	DemoHelperResult cached;
	if (ParseJsonRoot(cachedRoot, cached)
		&& cached.schemaVersion == kSchemaVersion
		&& (wantNamesFast || !cached.namesOnly)) {
		cached.helperPath = WideToUtf8(exe);
		out = std::move(cached);
		return true;
	}
	return false;
}

} // namespace

DemoHelperResult ReadDemoInfoViaHelper(const std::wstring& demoPath,
	const std::vector<uint32_t>& wantedAccountIds,
	const std::atomic<bool>* cancel) {
	DemoHelperResult result;

	const bool wantNamesFast = !wantedAccountIds.empty();
	std::wstring cachePath = DemoProjectStore_GeneratedForLoad(
		ProjectGame::Cs2, demoPath, ProjectGenerated::Scoreboard);
	const std::wstring exe = FindHelperExe();
	result.helperPath = WideToUtf8(exe);

	ULONGLONG demoTime = 0, helperTime = 0;
	const bool haveDemoTime = GetWriteTime(demoPath, demoTime);
	const bool haveHelperTime = !exe.empty() && GetWriteTime(exe, helperTime);

	// Reuse the cache only if it is newer than BOTH the demo and the helper exe
	// (so rebuilding/updating the helper transparently regenerates stale results),
	// matches the current schema, and actually has the data this call needs (a
	// names-only cache cannot satisfy a full-parse request from a demo that has no
	// matchmaking sidecar).
	if (TryLoadCachedScoreboard(cachePath, exe, haveDemoTime, demoTime, haveHelperTime, helperTime, wantNamesFast, result))
		return result;

	if (exe.empty()) {
		result.error = "FilmmakerDemoInfo helper executable was not found";
		return result; // no helper -> caller falls back to the sidecar
	}

	// Deduplicate concurrent parses of the same uncached demo across threads.
	InflightSlot inflight(MakeInflightKey(demoPath, L"info"), cancel);
	if (!inflight.owned) {
		result.error = "demo info helper was cancelled";
		return result;
	}
	if (inflight.waited) {
		cachePath = DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, ProjectGenerated::Scoreboard);
		if (TryLoadCachedScoreboard(cachePath, exe, haveDemoTime, demoTime, haveHelperTime, helperTime, wantNamesFast, result))
			return result;
	}

	std::wstring idsArg;
	if (wantNamesFast) {
		std::string ids;
		for (size_t i = 0; i < wantedAccountIds.size(); ++i) {
			if (i) ids.push_back(',');
			ids += std::to_string(wantedAccountIds[i]);
		}
		idsArg.assign(ids.begin(), ids.end()); // decimal digits/commas: ASCII-safe
	}

	std::string json = RunCaptureStdoutArgs(exe, idsArg.empty() ? std::vector<std::wstring>{ demoPath } : std::vector<std::wstring>{ demoPath, idsArg }, cancel);
	if (json.empty()) {
		result.error = cancel && cancel->load()
			? "demo info helper was cancelled"
			: "demo info helper produced no JSON";
		return result;
	}

	// Cache whatever the helper produced (including ok:false negative results, so
	// unparseable demos are not re-run every scan).
	const std::wstring savePath = DemoProjectStore_GeneratedForSave(
		ProjectGame::Cs2, demoPath, ProjectGenerated::Scoreboard);
	CacheResult(savePath, json);
	ParseJson(json, result);
	result.helperPath = WideToUtf8(exe);
	return result;
}

std::string ReadRoundPathsViaHelper(const std::wstring& demoPath, std::string& error,
	const std::atomic<bool>* cancel) {
	const std::wstring exe = FindHelperExe();
	ULONGLONG demoTime = 0, cacheTime = 0, helperTime = 0;
	const bool haveDemoTime = GetWriteTime(demoPath, demoTime);
	const bool haveHelperTime = !exe.empty() && GetWriteTime(exe, helperTime);
	const std::wstring cachePath = DemoProjectStore_GeneratedForLoad(
		ProjectGame::Cs2, demoPath, ProjectGenerated::RoundPaths);
	if (GetWriteTime(cachePath, cacheTime)
		&& (!haveDemoTime || cacheTime >= demoTime)
		&& (!haveHelperTime || cacheTime >= helperTime)) {
		std::string cached = ReadFileUtf8(cachePath);
		if (!cached.empty())
			return cached;
	}
	if (exe.empty()) {
		error = "FilmmakerDemoInfo helper executable was not found";
		return {};
	}
	InflightSlot inflight(MakeInflightKey(demoPath, L"paths"), cancel);
	if (!inflight.owned) {
		error = "round paths scan was cancelled";
		return {};
	}
	if (inflight.waited) {
		const std::wstring refreshed = DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, ProjectGenerated::RoundPaths);
		if (GetWriteTime(refreshed, cacheTime)
			&& (!haveDemoTime || cacheTime >= demoTime)
			&& (!haveHelperTime || cacheTime >= helperTime)) {
			std::string cached = ReadFileUtf8(refreshed);
			if (!cached.empty())
				return cached;
		}
	}
	std::string out = RunCaptureStdoutArgs(exe, { demoPath, L"-paths" }, cancel);
	if (out.empty()) {
		error = cancel && cancel->load() ? "round paths scan was cancelled" : "round paths scan produced nothing";
		return {};
	}
	const std::wstring savePath = DemoProjectStore_GeneratedForSave(
		ProjectGame::Cs2, demoPath, ProjectGenerated::RoundPaths);
	CacheResult(savePath, out);
	return out;
}

void ReadDemoInfoAndPathsViaHelper(const std::wstring& demoPath,
	DemoHelperResult& outInfo, std::string& outPathsBytes, std::string& outPathsError,
	const std::atomic<bool>* cancel) {
	const std::wstring exe = FindHelperExe();
	ULONGLONG demoTime = 0, scoreTime = 0, pathsTime = 0, helperTime = 0;
	const bool haveDemoTime = GetWriteTime(demoPath, demoTime);
	const bool haveHelperTime = !exe.empty() && GetWriteTime(exe, helperTime);
	std::wstring scoreCache = DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, ProjectGenerated::Scoreboard);
	std::wstring pathsCache = DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, ProjectGenerated::RoundPaths);

	bool scoreFresh = GetWriteTime(scoreCache, scoreTime)
		&& (!haveDemoTime || scoreTime >= demoTime)
		&& (!haveHelperTime || scoreTime >= helperTime);
	bool pathsFresh = GetWriteTime(pathsCache, pathsTime)
		&& (!haveDemoTime || pathsTime >= demoTime)
		&& (!haveHelperTime || pathsTime >= helperTime);

	// Fast path: when BOTH caches are missing/stale and the helper is available, run ONE -both pass.
	if (!scoreFresh && !pathsFresh && !exe.empty()) {
		InflightSlot infoSlot(MakeInflightKey(demoPath, L"info"), cancel);
		if (!infoSlot.owned) return;
		InflightSlot pathsSlot(MakeInflightKey(demoPath, L"paths"), cancel);
		if (!pathsSlot.owned) return;
		if (infoSlot.waited || pathsSlot.waited) {
			scoreCache = DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, ProjectGenerated::Scoreboard);
			pathsCache = DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, ProjectGenerated::RoundPaths);
			scoreFresh = GetWriteTime(scoreCache, scoreTime)
				&& (!haveDemoTime || scoreTime >= demoTime)
				&& (!haveHelperTime || scoreTime >= helperTime);
			pathsFresh = GetWriteTime(pathsCache, pathsTime)
				&& (!haveDemoTime || pathsTime >= demoTime)
				&& (!haveHelperTime || pathsTime >= helperTime);
		}
		if (!scoreFresh && !pathsFresh) {
			const std::wstring scoreSave = DemoProjectStore_GeneratedForSave(ProjectGame::Cs2, demoPath, ProjectGenerated::Scoreboard);
			const std::wstring pathsSave = DemoProjectStore_GeneratedForSave(ProjectGame::Cs2, demoPath, ProjectGenerated::RoundPaths);
			if (!scoreSave.empty() && !pathsSave.empty()) {
				const std::wstring suffix = L"." + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetCurrentThreadId()) + L".tmp";
				const std::wstring scoreTmp = scoreSave + suffix;
				const std::wstring pathsTmp = pathsSave + suffix;
				std::string stdoutJson = RunCaptureStdoutArgs(exe, { demoPath, L"-both", scoreTmp, pathsTmp }, cancel);
				if (cancel && cancel->load()) {
					DeleteFileW(scoreTmp.c_str());
					DeleteFileW(pathsTmp.c_str());
					return;
				}
				if (stdoutJson == kGaveUpJson || stdoutJson == kTimedOutJson) {
					// Running either single mode now would parse the demo that just failed again.
					DeleteFileW(scoreTmp.c_str());
					DeleteFileW(pathsTmp.c_str());
					CacheResult(scoreSave, stdoutJson);
					CacheResult(pathsSave, stdoutJson);
					ParseJson(stdoutJson, outInfo);
					outInfo.helperPath = WideToUtf8(exe);
					outPathsBytes = stdoutJson;
					return;
				}
				std::string pathsBytes = ReadFileUtf8(pathsTmp);
				if (!stdoutJson.empty() && !pathsBytes.empty()) {
					MoveFileExW(scoreTmp.c_str(), scoreSave.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
					MoveFileExW(pathsTmp.c_str(), pathsSave.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
					ParseJson(stdoutJson, outInfo);
					outInfo.helperPath = WideToUtf8(exe);
					outPathsBytes = std::move(pathsBytes);
					return;
				}
				DeleteFileW(scoreTmp.c_str());
				DeleteFileW(pathsTmp.c_str());
			}
		}
	}

	// One or both caches are already warm (or -both fell back): read each through its normal path.
	// A demo the helper has already given up on for one of them is not parsed again for the other.
	if (pathsFresh && !scoreFresh && ReadFileUtf8(pathsCache) == kGaveUpJson) {
		outInfo.error = kGaveUpError;
		outPathsBytes = kGaveUpJson;
		return;
	}
	outInfo = ReadDemoInfoViaHelper(demoPath, {}, cancel);
	if (cancel && cancel->load()) return;
	if (!pathsFresh && (outInfo.error == kGaveUpError || outInfo.error == kTimedOutError)) {
		outPathsBytes = outInfo.error == kTimedOutError ? kTimedOutJson : kGaveUpJson;
		return;
	}
	outPathsBytes = ReadRoundPathsViaHelper(demoPath, outPathsError, cancel);
}

} // namespace Filmmaker
