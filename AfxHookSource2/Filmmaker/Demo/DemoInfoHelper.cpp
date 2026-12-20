#include "DemoInfoHelper.h"

#include "DemoProjectStore.h"
#include "../Platform/JsonParser.h"

#include <Windows.h>
#include <atomic>
#include <fstream>
#include <sstream>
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
// layouts relative to this DLL are tried.
std::wstring FindHelperExe() {
	wchar_t over[MAX_PATH];
	DWORD n = GetEnvironmentVariableW(L"MIRV_FILMMAKER_DEMOINFO", over, MAX_PATH);
	if (n > 0 && n < MAX_PATH && FileExists(over))
		return std::wstring(over, n);

	std::wstring dir = SelfModuleDir();
	if (dir.empty())
		return std::wstring();

	const wchar_t* rels[] = {
		L"\\FilmmakerDemoInfo\\FilmmakerDemoInfo.exe", // <dir>\FilmmakerDemoInfo\...
		L"\\FilmmakerDemoInfo.exe",                    // <dir>\FilmmakerDemoInfo.exe
		L"\\..\\FilmmakerDemoInfo\\FilmmakerDemoInfo.exe", // <dir>\..\FilmmakerDemoInfo\...
	};
	for (const wchar_t* rel : rels) {
		std::wstring cand = dir + rel;
		if (FileExists(cand))
			return cand;
	}
	return std::wstring();
}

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
	std::ifstream f(path, std::ios::binary);
	if (!f)
		return std::string();
	std::ostringstream ss;
	ss << f.rdbuf();
	return ss.str();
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

// Runs exe with one or two arguments, returns its stdout. Empty on failure.
// arg2 is appended (quoted) only when non-empty.
//
// The drain is bounded and poll-based: a demo the helper can't handle must never block
// the caller forever (the scan pool and DemoLibrary::Shutdown() join these threads). We
// cap the total run time and also abort promptly when the caller is cancelling. The
// child's stderr is sent to NUL so a stray .NET runtime message can't be interleaved
// into the JSON we capture on stdout.
std::string RunCaptureStdoutArgs(const std::wstring& exe, const std::vector<std::wstring>& args,
	const std::atomic<bool>* cancel) {
	SECURITY_ATTRIBUTES sa{};
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = TRUE;

	HANDLE readPipe = nullptr, writePipe = nullptr;
	if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
		return std::string();
	SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

	HANDLE nulHandle = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
		&sa, OPEN_EXISTING, 0, nullptr);

	std::wstring cmd = L"\"" + exe + L"\"";
	for (const std::wstring& a : args) {
		if (!a.empty()) cmd += L" \"" + a + L"\"";
	}
	std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
	cmdBuf.push_back(L'\0');

	STARTUPINFOEXW si{};
	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
	si.StartupInfo.wShowWindow = SW_HIDE;
	si.StartupInfo.hStdOutput = writePipe;
	si.StartupInfo.hStdError = (nulHandle != INVALID_HANDLE_VALUE) ? nulHandle : writePipe;
	si.StartupInfo.hStdInput = nullptr;

	HANDLE inheritList[2] = { writePipe, nulHandle };
	DWORD inheritCount = (nulHandle != INVALID_HANDLE_VALUE) ? 2 : 1;
	std::vector<unsigned char> attrBuf;
	SIZE_T attrBytes = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &attrBytes);
	if (attrBytes > 0) {
		attrBuf.resize(attrBytes);
		auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
		if (InitializeProcThreadAttributeList(list, 1, 0, &attrBytes) &&
			UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
				inheritList, sizeof(HANDLE) * inheritCount, nullptr, nullptr)) {
			si.lpAttributeList = list;
		}
	}

	PROCESS_INFORMATION pi{};
	const DWORD creationFlags = CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS
		| (si.lpAttributeList ? EXTENDED_STARTUPINFO_PRESENT : 0);
	BOOL ok = CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
		creationFlags, nullptr, nullptr, &si.StartupInfo, &pi);
	if (si.lpAttributeList) DeleteProcThreadAttributeList(si.lpAttributeList);
	CloseHandle(writePipe); // parent keeps only the read end
	if (nulHandle != INVALID_HANDLE_VALUE)
		CloseHandle(nulHandle);
	if (!ok) {
		CloseHandle(readPipe);
		return std::string();
	}

	constexpr ULONGLONG kMaxRunMs = 120000; // hard ceiling against a hung/runaway helper
	const ULONGLONG start = GetTickCount64();
	std::string out;
	char buf[4096];
	bool aborted = false;
	for (;;) {
		if (cancel && cancel->load()) { aborted = true; break; }
		if (GetTickCount64() - start > kMaxRunMs) { aborted = true; break; }

		// PeekNamedPipe so a stuck child (no output, not exited) can't block ReadFile.
		DWORD avail = 0, got = 0;
		if (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
			if (ReadFile(readPipe, buf, sizeof(buf), &got, nullptr) && got > 0) {
				out.append(buf, got);
				continue; // drain everything buffered before waiting again
			}
		}

		if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
			// Child exited: drain any final buffered output, then stop.
			while (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0
				&& ReadFile(readPipe, buf, sizeof(buf), &got, nullptr) && got > 0)
				out.append(buf, got);
			break;
		}
	}

	if (aborted) {
		TerminateProcess(pi.hProcess, 1);
		WaitForSingleObject(pi.hProcess, 2000); // let the kill settle before closing handles
		out.clear(); // a partial/aborted parse is not trustworthy JSON
	}

	CloseHandle(readPipe);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return out;
}

bool ParseJson(const std::string& json, DemoHelperResult& out) {
	JsonValue root;
	if (!JsonParse(json, root) || root.type != JsonValue::Type::Object) {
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

	ULONGLONG demoTime = 0, cacheTime = 0, helperTime = 0;
	const bool haveDemoTime = GetWriteTime(demoPath, demoTime);
	const bool haveHelperTime = !exe.empty() && GetWriteTime(exe, helperTime);

	// Reuse the cache only if it is newer than BOTH the demo and the helper exe
	// (so rebuilding/updating the helper transparently regenerates stale results),
	// matches the current schema, and actually has the data this call needs (a
	// names-only cache cannot satisfy a full-parse request from a demo that has no
	// matchmaking sidecar).
	if (GetWriteTime(cachePath, cacheTime)
		&& (!haveDemoTime || cacheTime >= demoTime)
		&& (!haveHelperTime || cacheTime >= helperTime)) {
		std::string cachedJson = ReadFileUtf8(cachePath);
		JsonValue cachedRoot;
		if (!cachedJson.empty() && JsonParse(cachedJson, cachedRoot)
			&& cachedRoot.type == JsonValue::Type::Object) {
			const JsonValue* okv = cachedRoot.Find("ok");
			if (!okv || !okv->AsBool(false)) {
				// Cached NEGATIVE: the helper ran but couldn't parse this demo. The
				// freshness gate above already discards it once the demo or helper exe
				// changes, so honoring it here stops us re-launching the (slow, external)
				// helper on every scan for a permanently unparseable demo.
				if (const JsonValue* e = cachedRoot.Find("error"))
					result.error = e->AsString("cached helper result is ok=false");
				else
					result.error = "cached helper result is ok=false";
				return result; // ok == false
			}
			DemoHelperResult cached;
			if (ParseJson(cachedJson, cached)
				&& cached.schemaVersion == kSchemaVersion
				&& (wantNamesFast || !cached.namesOnly)) {
				cached.helperPath = WideToUtf8(exe);
				return cached;
			}
		}
	}

	if (exe.empty()) {
		result.error = "FilmmakerDemoInfo helper executable was not found";
		return result; // no helper -> caller falls back to the sidecar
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
			: "demo info helper produced no JSON before timeout";
		return result;
	}

	// Cache whatever the helper produced (including ok:false negative results, so
	// unparseable demos are not re-run every scan).
	const std::wstring savePath = DemoProjectStore_GeneratedForSave(
		ProjectGame::Cs2, demoPath, ProjectGenerated::Scoreboard);
	if (!savePath.empty())
		WriteFileUtf8(savePath, json);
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
	std::string out = RunCaptureStdoutArgs(exe, { demoPath, L"-paths" }, cancel);
	if (out.empty()) {
		error = cancel && cancel->load() ? "round paths scan was cancelled" : "round paths scan produced nothing before timeout";
		return {};
	}
	const std::wstring savePath = DemoProjectStore_GeneratedForSave(
		ProjectGame::Cs2, demoPath, ProjectGenerated::RoundPaths);
	if (!savePath.empty())
		WriteFileUtf8(savePath, out);
	return out;
}

void ReadDemoInfoAndPathsViaHelper(const std::wstring& demoPath,
	DemoHelperResult& outInfo, std::string& outPathsBytes, std::string& outPathsError,
	const std::atomic<bool>* cancel) {
	const std::wstring exe = FindHelperExe();
	ULONGLONG demoTime = 0, scoreTime = 0, pathsTime = 0, helperTime = 0;
	const bool haveDemoTime = GetWriteTime(demoPath, demoTime);
	const bool haveHelperTime = !exe.empty() && GetWriteTime(exe, helperTime);
	const std::wstring scoreCache = DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, ProjectGenerated::Scoreboard);
	const std::wstring pathsCache = DemoProjectStore_GeneratedForLoad(ProjectGame::Cs2, demoPath, ProjectGenerated::RoundPaths);

	const bool scoreFresh = GetWriteTime(scoreCache, scoreTime)
		&& (!haveDemoTime || scoreTime >= demoTime)
		&& (!haveHelperTime || scoreTime >= helperTime);
	const bool pathsFresh = GetWriteTime(pathsCache, pathsTime)
		&& (!haveDemoTime || pathsTime >= demoTime)
		&& (!haveHelperTime || pathsTime >= helperTime);

	// Fast path: when BOTH caches are missing/stale and the helper is available, run ONE -both pass.
	if (!scoreFresh && !pathsFresh && !exe.empty()) {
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

	// One or both caches are already warm (or -both fell back): read each through its normal path.
	outInfo = ReadDemoInfoViaHelper(demoPath, {}, cancel);
	if (cancel && cancel->load()) return;
	outPathsBytes = ReadRoundPathsViaHelper(demoPath, outPathsError, cancel);
}

} // namespace Filmmaker
