// A demo the info helper gives up on is parsed once, not again by the fallback or on the next launch.
// The real DemoInfoHelper.cpp runs this executable as its helper; only the project store is replaced.
#include "../../AfxHookSource2/Filmmaker/Demo/DemoInfoHelper.h"
#include "../../AfxHookSource2/Filmmaker/Demo/DemoProjectStore.h"

#include <Windows.h>
#include <cstdio>
#include <fstream>
#include <string>

namespace Filmmaker {

std::wstring DemoProjectStore_GeneratedForLoad(ProjectGame, const std::wstring& demo, ProjectGenerated kind) {
	return demo + (kind == ProjectGenerated::Scoreboard ? L".score" : L".paths");
}
std::wstring DemoProjectStore_GeneratedForSave(ProjectGame game, const std::wstring& demo, ProjectGenerated kind) {
	return DemoProjectStore_GeneratedForLoad(game, demo, kind);
}

} // namespace Filmmaker

static int g_failures = 0;

static void Check(bool ok, const char* what) {
	if (!ok) {
		std::printf("FAIL: %s\n", what);
		++g_failures;
	}
}

static int Runs(const std::wstring& demo) {
	std::ifstream log(demo + L".runs", std::ios::binary);
	int runs = 0;
	for (char c; log.get(c);) runs += c == '.';
	return runs;
}

static void SetAge(const std::wstring& path, long long secondsFromNow) {
	FILETIME now;
	GetSystemTimeAsFileTime(&now);
	ULARGE_INTEGER t{ { now.dwLowDateTime, now.dwHighDateTime } };
	t.QuadPart += secondsFromNow * 10000000LL;
	const FILETIME when{ t.LowPart, t.HighPart };
	HANDLE file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	SetFileTime(file, nullptr, nullptr, &when);
	CloseHandle(file);
}

int wmain(int argc, wchar_t** argv) {
	// As the helper: note the run, then die with no output, as a parse that hits the memory cap does.
	if (argc > 1) {
		std::ofstream(std::wstring(argv[1]) + L".runs", std::ios::binary | std::ios::app) << '.';
		return 3;
	}

	wchar_t self[MAX_PATH], temp[MAX_PATH];
	GetModuleFileNameW(nullptr, self, MAX_PATH);
	GetTempPathW(MAX_PATH, temp);
	SetEnvironmentVariableW(L"MIRV_FILMMAKER_DEMOINFO", self);

	const std::wstring demo = std::wstring(temp) + L"mvm-demo-info-cache-" + std::to_wstring(GetCurrentProcessId()) + L".dem";
	const std::wstring score = demo + L".score", paths = demo + L".paths";
	std::ofstream(demo, std::ios::binary) << "demo";
	SetAge(demo, -60);

	auto open = [&](const char* what, int expectedRuns) {
		Filmmaker::DemoHelperResult info;
		std::string bytes, error;
		Filmmaker::ReadDemoInfoAndPathsViaHelper(demo, info, bytes, error);
		Check(!info.ok && bytes.find("\"ok\":false") != std::string::npos && Runs(demo) == expectedRuns, what);
	};
	open("the combined run is not followed by a fallback parse", 1);
	open("the negative result is remembered", 1);
	DeleteFileW(paths.c_str());
	open("a demo given up on for the scoreboard is not parsed for its paths", 1);
	DeleteFileW(score.c_str());
	open("with neither cache left, one combined run", 2);
	DeleteFileW(score.c_str());
	open("a demo given up on for its paths is not parsed for the scoreboard", 2);
	SetAge(demo, 60);
	open("a changed demo is tried again", 3);

	for (const wchar_t* suffix : { L"", L".score", L".paths", L".runs" })
		DeleteFileW((demo + suffix).c_str());
	std::printf(g_failures ? "%d failure(s)\n" : "ok\n", g_failures);
	return g_failures ? 1 : 0;
}
