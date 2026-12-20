// The demo helper runner really starts a child (this executable again) and caps its memory.
#include "../../AfxHookSource2/Filmmaker/Demo/DemoHelperProcess.h"

#include <cstdio>
#include <cstring>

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
	Check(!hang.exited && hang.out.empty(), "a hung helper is stopped at the time limit");

	std::atomic<bool> cancel{ true };
	DemoHelperRun cancelled = RunDemoHelper(exe, quoted + L"hang", limit, 20000, &cancel);
	Check(!cancelled.exited, "cancel stops the helper");

	std::printf(g_failures ? "%d failure(s)\n" : "ok\n", g_failures);
	return g_failures ? 1 : 0;
}
