#include "RtDlssDownload.h"

#include "../Debug/MvmDebugLog.h"
#include "../MapData/MapDataIo.h"
#include "../Platform/HttpRequest.h"

#include <Windows.h>

#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

namespace Filmmaker::RtLighting {
namespace {

std::mutex g_mutex;
RtDlssDownloadStatus g_status;

void Finish(RtDlssDownloadState state, std::string error) {
    MvmDebugLog_LinefAlways("rt.dlss.download", "state=%s error=%s", RtDlssDownloadStateName(state), error.c_str());
    std::lock_guard<std::mutex> lock(g_mutex);
    g_status.state = state;
    g_status.error = std::move(error);
}

void Download() {
    const HttpResponse r = HttpRequest("GET", kDlssdDownloadUrl, {}, {}, kDlssdBytes + 1);
    if (r.status == 0) return Finish(RtDlssDownloadState::Failed, r.error);
    if (r.status != 200) return Finish(RtDlssDownloadState::Failed, "NVIDIA's download page answered " + std::to_string(r.status));
    if (!RtIsExpectedDlssFile(r.body))
        return Finish(RtDlssDownloadState::Failed, "the file did not arrive whole or is not the expected release");

    const std::filesystem::path dir = RtDlssDownloadDir();
    if (dir.empty()) return Finish(RtDlssDownloadState::Failed, "no folder to save it in");
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto part = dir / L"nvngx_dlssd.dll.part";
    bool written = false;
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
        out.close();
        written = bool(out);
    }
    // The renderer looks for the final name, so it never sees half a file.
    if (!written || !MoveFileExW(part.c_str(), (dir / L"nvngx_dlssd.dll").c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::filesystem::remove(part, ec);
        return Finish(RtDlssDownloadState::Failed, "could not save it to disk");
    }
    Finish(RtDlssDownloadState::Done, {});
}

} // namespace

std::wstring RtDlssDownloadDir() {
    wchar_t local[MAX_PATH * 2]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH * 2);
    if (n == 0u || n >= MAX_PATH * 2) return {};
    return std::wstring(local, n) + L"\\SourceMVM\\dlss";
}

bool RtIsExpectedDlssFile(const std::string& body) {
    if (body.size() != kDlssdBytes) return false;
    MapData::Sha256Hasher sha;
    sha.Update(body.data(), body.size());
    return sha.FinishHex() == kDlssdSha256;
}

bool RtStartDlssDownload() {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_status.state == RtDlssDownloadState::Running) return false;
        g_status = {RtDlssDownloadState::Running, {}};
    }
    std::thread([] {
        try {
            Download();
        } catch (const std::exception& e) {
            Finish(RtDlssDownloadState::Failed, e.what());
        }
    }).detach();
    return true;
}

RtDlssDownloadStatus RtGetDlssDownloadStatus() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_status;
}

const char* RtDlssDownloadStateName(RtDlssDownloadState state) noexcept {
    switch (state) {
    case RtDlssDownloadState::Running: return "running";
    case RtDlssDownloadState::Done:    return "done";
    case RtDlssDownloadState::Failed:  return "failed";
    default:                           return "idle";
    }
}

} // namespace Filmmaker::RtLighting
