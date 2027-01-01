#pragma once

// Runs a demo helper (FilmmakerDemoInfo.exe) and captures its stdout, inside a Windows job object
// that caps the memory it may commit. A demo the parser cannot follow can make it ask for tens of
// gigabytes in under a second, which took down CS2 and sometimes the whole PC (issue #235).
// The repair, upgrade and CS:GO port helpers run in the same kind of job (CreateDemoHelperJob).
// Engine-free, so Automation/tests/demo-helper-process-tests.cpp runs it for real.

#include <Windows.h>
#include <atomic>
#include <string>
#include <vector>

namespace Filmmaker {

// A healthy parse of a 400 MB demo peaks near 100 MB, so only a runaway one reaches this.
constexpr SIZE_T kDemoHelperMemoryLimit = (SIZE_T)2048 * 1024 * 1024;

// The repair and upgrade helpers hold the whole demo plus Go's garbage (repair peaks near 620 MB on
// a 355 MB demo). The CS:GO converter builds everything in memory: it peaked at 5.8 GB on a 338 MB
// demo, 9.4 GB on 451 MB and 12.4 GB on 570 MB (about 22x the demo), so its cap has to be far above
// the info helper's. All three get a time limit that only a stuck process reaches (the 570 MB
// conversion takes about a minute).
constexpr SIZE_T kDemoRepairMemoryLimit = (SIZE_T)8 * 1024 * 1024 * 1024;
constexpr SIZE_T kDemoConvertMemoryLimit = (SIZE_T)24 * 1024 * 1024 * 1024;
constexpr DWORD kDemoConvertTimeoutMs = 30 * 60 * 1000;

// At most this many RunDemoHelper children at once, whoever asks (each may commit up to the cap,
// next to a running CS2).
constexpr LONG kDemoHelperConcurrency = 3;

struct DemoHelperRun {
	std::string out;         // stdout; empty when the run was aborted or could not start
	bool exited = false;     // the child ended by itself (not cancelled, timed out or never started)
	bool timedOut = false;   // stopped at the time limit
	DWORD exitCode = 0;
};

// A job that caps the memory of the process put in it and kills it when the handle is closed, so a
// helper never outlives CS2. nullptr on failure.
inline HANDLE CreateDemoHelperJob(SIZE_T memoryLimit) {
	HANDLE job = CreateJobObjectW(nullptr, nullptr);
	if (!job)
		return nullptr;
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
	limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	limits.ProcessMemoryLimit = memoryLimit;
	if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
		CloseHandle(job);
		return nullptr;
	}
	return job;
}

// Shared process-wide concurrency semaphore for all demo helper subprocesses (Info, Repair,
// Keyframes) so parallel background helpers stay bounded beside a running CS2.
inline HANDLE DemoHelperConcurrencySemaphore() {
	static const HANDLE slots = CreateSemaphoreW(nullptr, kDemoHelperConcurrency, kDemoHelperConcurrency, nullptr);
	return slots;
}

struct DemoHelperSlotGuard {
	HANDLE semaphore = nullptr;
	bool acquired = false;
	explicit DemoHelperSlotGuard(const std::atomic<bool>* cancel) : semaphore(DemoHelperConcurrencySemaphore()) {
		if (!semaphore) return;
		for (;;) {
			if (cancel && cancel->load()) return;
			const DWORD wait = WaitForSingleObject(semaphore, 50);
			if (wait == WAIT_OBJECT_0) { acquired = true; return; }
			if (wait != WAIT_TIMEOUT) return;
		}
	}
	~DemoHelperSlotGuard() {
		if (acquired && semaphore) ReleaseSemaphore(semaphore, 1, nullptr);
	}
	DemoHelperSlotGuard(const DemoHelperSlotGuard&) = delete;
	DemoHelperSlotGuard& operator=(const DemoHelperSlotGuard&) = delete;
};

// Waits for one of the kDemoHelperConcurrency slots, so call RunDemoHelper from a worker thread only,
// never the main or render thread. The wait ends early when cancel is set; maxRunMs starts after it.
// cmdLine is the full command line, program name included. The drain is bounded and poll-based: a
// demo the helper can't handle must never block the caller forever (the scan pool and
// DemoLibrary::Shutdown() join these threads). We cap the total run time and also abort promptly
// when the caller is cancelling. The child's stderr is sent to NUL so a stray runtime message
// can't be interleaved into the JSON we capture on stdout.
inline DemoHelperRun RunDemoHelper(const std::wstring& exe, const std::wstring& cmdLine,
	SIZE_T memoryLimit, ULONGLONG maxRunMs, const std::atomic<bool>* cancel) {
	DemoHelperRun run;

	DemoHelperSlotGuard slot(cancel);
	if (!slot.acquired)
		return run;

	HANDLE job = CreateDemoHelperJob(memoryLimit);
	if (!job)
		return run;

	SECURITY_ATTRIBUTES sa{};
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = TRUE;

	HANDLE readPipe = nullptr, writePipe = nullptr;
	if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
		CloseHandle(job);
		return run;
	}
	SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

	// Separate inheritable handle to the NUL device for the child's stderr. If NUL can't be opened
	// (never expected on Windows) we fall back to the stdout pipe.
	HANDLE nulHandle = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
		&sa, OPEN_EXISTING, 0, nullptr);

	std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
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

	// Suspended until it is in the job, so it cannot allocate anything before the cap applies.
	PROCESS_INFORMATION pi{};
	const DWORD creationFlags = CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED
		| (si.lpAttributeList ? EXTENDED_STARTUPINFO_PRESENT : 0);
	BOOL ok = CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
		creationFlags, nullptr, nullptr, &si.StartupInfo, &pi);
	if (si.lpAttributeList) DeleteProcThreadAttributeList(si.lpAttributeList);
	CloseHandle(writePipe); // parent keeps only the read end
	if (nulHandle != INVALID_HANDLE_VALUE)
		CloseHandle(nulHandle);
	if (ok && !AssignProcessToJobObject(job, pi.hProcess)) {
		TerminateProcess(pi.hProcess, 1); // never run it without the cap
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		ok = FALSE;
	}
	if (!ok) {
		CloseHandle(readPipe);
		CloseHandle(job);
		return run;
	}
	ResumeThread(pi.hThread);

	const ULONGLONG start = GetTickCount64();
	char buf[4096];
	bool aborted = false;
	for (;;) {
		if (cancel && cancel->load()) { aborted = true; break; }
		if (GetTickCount64() - start > maxRunMs) { aborted = true; run.timedOut = true; break; }

		// PeekNamedPipe so a stuck child (no output, not exited) can't block ReadFile.
		DWORD avail = 0, got = 0;
		if (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
			if (ReadFile(readPipe, buf, sizeof(buf), &got, nullptr) && got > 0) {
				run.out.append(buf, got);
				continue; // drain everything buffered before waiting again
			}
		}

		if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
			// Child exited: drain any final buffered output, then stop.
			while (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0
				&& ReadFile(readPipe, buf, sizeof(buf), &got, nullptr) && got > 0)
				run.out.append(buf, got);
			break;
		}
	}

	if (aborted) {
		TerminateProcess(pi.hProcess, 1);
		WaitForSingleObject(pi.hProcess, 2000); // let the kill settle before closing handles
		run.out.clear(); // a partial/aborted parse is not trustworthy JSON
	} else {
		run.exited = true;
		GetExitCodeProcess(pi.hProcess, &run.exitCode);
	}

	CloseHandle(readPipe);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	CloseHandle(job);
	return run;
}

} // namespace Filmmaker
