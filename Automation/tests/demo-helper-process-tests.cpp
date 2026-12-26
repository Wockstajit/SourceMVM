// The demo helper runner really starts a child (this executable again) and caps its memory.
#include "../../AfxHookSource2/Filmmaker/Demo/DemoHelperProcess.h"

#include <cstdio>
#include <cstring>
#include <thread>

using Filmmaker::DemoHelperRun;
using Filmmaker::RunDemoHelper;

static int g_failures = 0;

static void Check(bool ok, const char* what) {
	if (!ok) {
		std::printf("FAIL: %s\n", what);
		++g_failures;
	}
}

// Child modes. "alloc" commits 1 MB at a time up to 1 GB and prints only if it got all of it.
static int RunChild(const char* mode) {
	if (0 == std::strcmp(mode, "echo")) {
		std::printf("{\"ok\":true}");
		return 0;
	}
	if (0 == std::strcmp(mode, "alloc")) {
		for (int i = 0; i < 1024; ++i)
			if (!VirtualAlloc(nullptr, 1024 * 1024, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))
				return 3;
		std::printf("allocated everything");
		return 0;
	}
	Sleep(30000); // "hang"
	return 0;
}

int main(int argc, char** argv) {
	if (argc > 1)
		return RunChild(argv[1]);

	wchar_t self[MAX_PATH];
	GetModuleFileNameW(nullptr, self, MAX_PATH);
	const std::wstring exe = self;
	const std::wstring quoted = L"\"" + exe + L"\" ";
	const SIZE_T limit = (SIZE_T)128 * 1024 * 1024;

	DemoHelperRun echo = RunDemoHelper(exe, quoted + L"echo", limit, 20000, nullptr);
	Check(echo.exited && echo.exitCode == 0 && echo.out == "{\"ok\":true}", "output of a healthy helper");

	DemoHelperRun alloc = RunDemoHelper(exe, quoted + L"alloc", limit, 20000, nullptr);
	Check(alloc.exited && alloc.exitCode == 3 && alloc.out.empty(), "allocations past the cap fail in the child");

	DemoHelperRun hang = RunDemoHelper(exe, quoted + L"hang", limit, 300, nullptr);
	Check(!hang.exited && hang.timedOut && hang.out.empty(), "a hung helper is stopped at the time limit");

	std::atomic<bool> cancel{ true };
	DemoHelperRun cancelled = RunDemoHelper(exe, quoted + L"hang", limit, 20000, &cancel);
	Check(!cancelled.exited && !cancelled.timedOut, "cancel stops the helper");

	// Only kDemoHelperConcurrency helpers run at once, and a caller waiting for a turn can be cancelled.
	std::atomic<bool> release[Filmmaker::kDemoHelperConcurrency]{};
	std::vector<std::thread> holders;
	for (auto& stop : release)
		holders.emplace_back([&] { RunDemoHelper(exe, quoted + L"hang", limit, 20000, &stop); });
	Sleep(500); // every holder has its slot

	std::atomic<bool> giveUp{ false };
	std::thread stopWaiting([&] { Sleep(300); giveUp.store(true); });
	DemoHelperRun waited = RunDemoHelper(exe, quoted + L"echo", limit, 20000, &giveUp);
	stopWaiting.join();
	Check(!waited.exited && waited.out.empty(), "a caller over the limit waits, and cancel ends the wait");

	const ULONGLONG queued = GetTickCount64();
	std::thread freeOne([&] { Sleep(300); release[0].store(true); });
	DemoHelperRun turn = RunDemoHelper(exe, quoted + L"echo", limit, 20000, nullptr);
	freeOne.join();
	Check(turn.out == "{\"ok\":true}" && GetTickCount64() - queued >= 250, "a queued helper runs once a slot is free");

	for (auto& stop : release) stop.store(true);
	for (std::thread& holder : holders) holder.join();

	std::printf(g_failures ? "%d failure(s)\n" : "ok\n", g_failures);
	return g_failures ? 1 : 0;
}
