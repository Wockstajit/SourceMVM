#pragma once

// Fetches NVIDIA's DLSS Ray Reconstruction library for users whose copy of SOURCE:MVM does not carry it.
//
// NVIDIA's license does not let this repository share the file on its own, so the user downloads it from NVIDIA's
// own release page. It starts only when the user asks (the button in Config > Look > Ray Tracing, or
// `mirv_rt denoiser download`), and a file that is not exactly the release this build was made for is thrown away.

#include <string>

namespace Filmmaker::RtLighting {

inline constexpr char kDlssdDownloadUrl[] =
    "https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.16/lib/Windows_x86_64/rel/nvngx_dlssd.dll";
inline constexpr char kDlssdLicenseUrl[] = "https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt";
inline constexpr size_t kDlssdBytes = 48343664u;
inline constexpr char kDlssdSha256[] = "b49435ae346f227feafe7bbe937d88277ea0ee7323975ec06488f377fdb46cee";

enum class RtDlssDownloadState { Idle, Running, Done, Failed };

struct RtDlssDownloadStatus {
    RtDlssDownloadState state = RtDlssDownloadState::Idle;
    std::string error; // why it failed, in plain words
};

// Where the download is kept. The Ray Reconstruction backend looks here too.
std::wstring RtDlssDownloadDir();

// Starts the download on its own thread. False when one is already running.
bool RtStartDlssDownload();
RtDlssDownloadStatus RtGetDlssDownloadStatus();
const char* RtDlssDownloadStateName(RtDlssDownloadState state) noexcept;

// True when `body` is exactly the file this build expects.
bool RtIsExpectedDlssFile(const std::string& body);

} // namespace Filmmaker::RtLighting
