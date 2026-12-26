// AsyncDurableWriter: settings, organizer and hidden-demo files are handed to one worker thread and
// their callers count them as saved at once, so a file another program holds must still be written
// when it lets go, and must not hold up the other files.
#include <Windows.h>

#include "../../AfxHookSource2/Filmmaker/Platform/AsyncDurableWriter.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace Filmmaker;

namespace {
int failed = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; ++failed; } } while (0)

std::string Read(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

HANDLE Hold(const fs::path& path) {
	return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}
}

int main() {
	const auto folder = fs::current_path() / ("AsyncDurableWriterTests-" + std::to_string(GetCurrentProcessId())
		+ "-" + std::to_string(GetTickCount64()));
	if (!fs::create_directory(folder)) return 1;
	const auto settings = folder / L"settings.json";
	const auto other = folder / L"organizer.json";

	AsyncDurableWriter_Enqueue(settings.wstring(), "first");
	CHECK(AsyncDurableWriter_Flush(5000));
	CHECK(Read(settings) == "first");

	// Held by another program: the other file lands meanwhile, this one once it is let go.
	HANDLE held = Hold(settings);
	CHECK(held != INVALID_HANDLE_VALUE);
	AsyncDurableWriter_Enqueue(settings.wstring(), "second");
	AsyncDurableWriter_Enqueue(other.wstring(), "other");
	CHECK(!AsyncDurableWriter_Flush(700));
	CHECK(Read(other) == "other");
	CHECK(Read(settings) == "first");
	CloseHandle(held);
	CHECK(AsyncDurableWriter_Flush(5000));
	CHECK(Read(settings) == "second");

	// A newer payload queued while the old one waits: the newest wins.
	held = Hold(settings);
	AsyncDurableWriter_Enqueue(settings.wstring(), "third");
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	AsyncDurableWriter_Enqueue(settings.wstring(), "fourth");
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	CloseHandle(held);
	CHECK(AsyncDurableWriter_Flush(5000));
	CHECK(Read(settings) == "fourth");

	// A custom task that fails is tried again until it works; a newer one replaces it.
	int tries = 0;
	AsyncDurableWriter_EnqueueRetry(L"task", [&tries] { return ++tries == 3; });
	CHECK(AsyncDurableWriter_Flush(5000));
	CHECK(tries == 3);
	std::atomic<int> old{ 0 }, newer{ 0 };
	AsyncDurableWriter_EnqueueRetry(L"task", [&old] { ++old; return false; });
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	AsyncDurableWriter_EnqueueRetry(L"task", [&newer] { ++newer; return true; });
	CHECK(AsyncDurableWriter_Flush(5000));
	const int stopped = old;
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	CHECK(stopped >= 1 && old == stopped && newer == 1);

	AsyncDurableWriter_Shutdown(1000);
	std::error_code ec;
	fs::remove_all(folder, ec);
	if (!failed) std::cout << "AsyncDurableWriter tests passed\n";
	return failed ? 1 : 0;
}
