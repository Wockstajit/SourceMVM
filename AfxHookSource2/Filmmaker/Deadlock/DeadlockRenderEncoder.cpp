#include "DeadlockRenderEncoder.h"
#include "DeadlockRender.h"
#include "../Render/RenderOutput.h"
#include "../Debug/MvmDebugLog.h"
#include "../Platform/TextEncoding.h"
#include <windows.h>
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <intrin.h>
#include <tmmintrin.h>
#define AFX_DEADLOCK_ENC_X86_SIMD 1
#else
#define AFX_DEADLOCK_ENC_X86_SIMD 0
#endif

namespace Filmmaker {
namespace {
constexpr size_t kMaxWriterBudgetBytes = 192u << 20;

std::mutex g_mutex;
std::condition_variable g_writerCv;
std::condition_variable g_freeCv;
HANDLE g_process = nullptr, g_input = nullptr;
unsigned g_width = 0, g_height = 0;
size_t g_maxQueuedFrames = 4;
std::string g_error;
std::deque<std::vector<BYTE>> g_writerQueue;
std::vector<std::vector<BYTE>> g_freeBuffers;
std::thread g_writerThread;
bool g_writerRunning = false;
bool g_writerDone = true;
bool g_finishRequested = false;
bool g_writeFailed = false;

#if AFX_DEADLOCK_ENC_X86_SIMD
bool CpuHasSsse3() {
    static const bool s_has = []() {
        int info[4] = { 0, 0, 0, 0 };
        __cpuid(info, 1);
        return (info[2] & (1 << 9)) != 0;
    }();
    return s_has;
}
#endif

std::wstring Quote(const std::wstring& s) { return L"\"" + s + L"\""; }
void Replace(std::string& text, const std::string& from, const std::string& to) {
    size_t at = 0;
    while ((at = text.find(from, at)) != std::string::npos) { text.replace(at, from.size(), to); at += to.size(); }
}
bool WriteBytes(HANDLE pipe, const void* data, DWORD length) {
    auto p = static_cast<const BYTE*>(data);
    while (length) {
        DWORD n = 0;
        if (!WriteFile(pipe, p, length, &n, nullptr) || !n) return false;
        p += n; length -= n;
    }
    return true;
}

void CopyPixelsToBgraFrame(const void* pixels, unsigned pitch, unsigned width, unsigned height, bool bgra, BYTE* dst) {
    const size_t rowBytes = (size_t)width * 4u;
    const BYTE* src = static_cast<const BYTE*>(pixels);
    if (bgra) {
        if (pitch == rowBytes) {
            std::memcpy(dst, src, rowBytes * height);
        } else {
            for (unsigned y = 0; y < height; ++y) {
                std::memcpy(dst + y * rowBytes, src + (size_t)y * pitch, rowBytes);
            }
        }
        return;
    }
#if AFX_DEADLOCK_ENC_X86_SIMD
    if (CpuHasSsse3()) {
        const __m128i mask = _mm_setr_epi8(2, 1, 0, -1, 6, 5, 4, -1, 10, 9, 8, -1, 14, 13, 12, -1);
        const __m128i alphaFF = _mm_set1_epi32(static_cast<int>(0xFF000000u));
        for (unsigned y = 0; y < height; ++y) {
            const BYTE* sRow = src + (size_t)y * pitch;
            BYTE* dRow = dst + y * rowBytes;
            unsigned x = 0;
            for (; x + 4 <= width; x += 4) {
                const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(sRow + (size_t)x * 4));
                const __m128i out = _mm_or_si128(_mm_shuffle_epi8(v, mask), alphaFF);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dRow + (size_t)x * 4), out);
            }
            for (; x < width; ++x) {
                dRow[x * 4 + 0] = sRow[x * 4 + 2];
                dRow[x * 4 + 1] = sRow[x * 4 + 1];
                dRow[x * 4 + 2] = sRow[x * 4 + 0];
                dRow[x * 4 + 3] = 255;
            }
        }
        return;
    }
#endif
    for (unsigned y = 0; y < height; ++y) {
        const BYTE* sRow = src + (size_t)y * pitch;
        BYTE* dRow = dst + y * rowBytes;
        for (unsigned x = 0; x < width; ++x) {
            dRow[x * 4 + 0] = sRow[x * 4 + 2];
            dRow[x * 4 + 1] = sRow[x * 4 + 1];
            dRow[x * 4 + 2] = sRow[x * 4 + 0];
            dRow[x * 4 + 3] = 255;
        }
    }
}

void WriterThreadMain(HANDLE pipe) {
    bool failed = false;
    for (;;) {
        std::vector<BYTE> frame;
        {
            std::unique_lock<std::mutex> lock(g_mutex);
            g_writerCv.wait(lock, []() { return !g_writerQueue.empty() || g_finishRequested; });
            if (g_writerQueue.empty()) {
                if (g_finishRequested) break;
                continue;
            }
            frame = std::move(g_writerQueue.front());
            g_writerQueue.pop_front();
        }

        if (!failed && !frame.empty()) {
            if (!WriteBytes(pipe, frame.data(), static_cast<DWORD>(frame.size()))) {
                failed = true;
                std::lock_guard<std::mutex> lock(g_mutex);
                g_writeFailed = true;
                if (g_error.empty()) g_error = "Encoder write failed; see encoder.log in the take folder.";
                g_writerQueue.clear();
                g_freeCv.notify_all();
                break;
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (!g_finishRequested && g_freeBuffers.size() < g_maxQueuedFrames)
                g_freeBuffers.push_back(std::move(frame));
            g_freeCv.notify_one();
        }
    }

    CloseHandle(pipe);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_input == pipe) g_input = nullptr;
        g_writerQueue.clear();
        std::vector<std::vector<BYTE>>().swap(g_freeBuffers);
        g_writerRunning = false;
        g_writerDone = true;
        g_freeCv.notify_all();
    }
}
}
std::wstring DeadlockEncoder_ResolveExe() {
    wchar_t value[32768]{};
    if (GetEnvironmentVariableW(L"SOURCEMVM_FFMPEG", value, _countof(value)) > 0
        && GetFileAttributesW(value) != INVALID_FILE_ATTRIBUTES) return value;
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&DeadlockEncoder_ResolveExe), &module);
    GetModuleFileNameW(module, value, _countof(value));
    auto base = std::filesystem::path(value).parent_path();
    for (int level = 0; level < 7 && !base.empty(); ++level, base = base.parent_path()) {
        for (const auto* relative : { L"ffmpeg", L"bin/ffmpeg", L"build/source2-release/bin/ffmpeg", L"Resources/ffmpeg" }) {
            const auto root = base / relative;
            const auto ini = (root / L"ffmpeg.ini").wstring();
            if (GetPrivateProfileStringW(L"Ffmpeg", L"Path", L"", value, _countof(value), ini.c_str()) > 0
                && GetFileAttributesW(value) != INVALID_FILE_ATTRIBUTES) return value;
            const auto exe = root / L"bin/ffmpeg.exe";
            if (std::filesystem::is_regular_file(exe)) return exe.wstring();
        }
    }
    if (SearchPathW(nullptr, L"ffmpeg.exe", nullptr, _countof(value), value, nullptr)) return value;
    return {};
}
bool DeadlockEncoder_Start(const RenderSettings& settings, const std::wstring& take, int width, int height) {
    std::thread staleThread;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_process || g_writerRunning) { g_error = "The previous encoder is still finishing."; return false; }
        if (g_writerThread.joinable()) staleThread = std::move(g_writerThread);
    }
    if (staleThread.joinable()) staleThread.join();

    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_process || g_writerRunning) { g_error = "The previous encoder is still finishing."; return false; }
    g_error.clear();
    g_writeFailed = false;
    g_finishRequested = false;
    auto exe = DeadlockEncoder_ResolveExe();
    if (exe.empty()) { g_error = "FFmpeg was not found. Configure ffmpeg.ini or SOURCEMVM_FFMPEG."; return false; }
    if (settings.format == "gif" && settings.fps > 100) { g_error = "GIF supports at most 100 fps. Choose a lower frame rate or MP4."; return false; }
    if (settings.format == "exr") {
        g_error = "HDR EXR capture requires a pre-tonemap source; Deadlock currently exposes the display image.";
        return false;
    }
    g_width = width; g_height = height;
    int w = settings.width > 0 ? (std::min)(settings.width, width) : width;
    int h = settings.height > 0 ? (std::min)(settings.height, height) : height;
    if (settings.format == "mp4") { w -= w % 2; h -= h % 2; }
    if (w < 2 || h < 2) { g_error = "The output size is too small."; return false; }
    std::string filter = "scale=" + std::to_string(w) + ":" + std::to_string(h)
        + ":force_original_aspect_ratio=decrease:flags=lanczos,pad=" + std::to_string(w)
        + ":" + std::to_string(h) + ":(ow-iw)/2:(oh-ih)/2";
    std::string options;
    std::string file;
    if (settings.format == "mp4") {
        RenderOutputSettings output;
        output.crf = settings.quality; output.bitrateKbps = settings.bitrateKbps;
        output.speed = settings.speed == "fast" ? RenderEncodeSpeed::Fast
            : settings.speed == "quality" ? RenderEncodeSpeed::Quality : RenderEncodeSpeed::Balanced;
        // Explicit GPU requests are honoured; Auto uses the reliable CPU path until a probe proves GPU.
        options = BuildFfmpegVideoOptions(output, settings.encoder == "gpu", "video", filter);
        Replace(options, "{QUOTE}", "\""); Replace(options, "{AFX_STREAM_PATH}", WideToUtf8(take));
    } else {
        if (settings.format == "avi") { options = "-c:v huffyuv"; file = "video.avi"; }
        else if (settings.format == "gif") { options = "-loop 0"; file = "video.gif"; }
        else {
            const auto codec = settings.format == "tga" ? "targa" : settings.format == "jpg" ? "mjpeg" : settings.format.c_str();
            options = "-c:v " + std::string(codec) + " -f image2 -start_number 0";
            file = "frame_%06d." + settings.format;
        }
        options += " -vf " + filter + " \"" + WideToUtf8(take) + "\\" + file + "\"";
    }
    const std::wstring command = Quote(exe) + L" -hide_banner -loglevel warning -nostdin -y -f rawvideo -pixel_format bgra -video_size "
        + std::to_wstring(width) + L"x" + std::to_wstring(height) + L" -framerate " + std::to_wstring(settings.fps)
        + L" -i pipe:0 -an " + Utf8ToWide(options);
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE read = nullptr;
    const size_t frameBytes = (size_t)width * (size_t)height * 4u;
    const size_t desiredPipe = frameBytes > 0 ? frameBytes * 2u : (16u << 20);
    const DWORD pipeBytes = static_cast<DWORD>(std::clamp<size_t>(desiredPipe, 4u << 20, 32u << 20));
    if (!CreatePipe(&read, &g_input, &security, pipeBytes)) { g_error = "Could not create the encoder pipe."; return false; }
    SetHandleInformation(g_input, HANDLE_FLAG_INHERIT, 0);
    HANDLE log = CreateFileW((take + L"\\encoder.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        CloseHandle(read); CloseHandle(g_input); g_input = nullptr;
        g_error = "Could not create encoder.log in the output folder."; return false;
    }
    // Inherit only stdin and the log, never unrelated Steam/game handles.
    SIZE_T attributeBytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
    std::vector<BYTE> attributes(attributeBytes);
    STARTUPINFOEXW startup{}; startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    bool initialized = InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attributeBytes) != FALSE;
    HANDLE inherited[] = {read, log};
    bool configured = initialized && UpdateProcThreadAttribute(startup.lpAttributeList, 0,
        PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = read; startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError = log;
    PROCESS_INFORMATION process{}; auto mutableCommand = command;
    const bool ok = configured && CreateProcessW(exe.c_str(), mutableCommand.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &process) != FALSE;
    if (initialized) DeleteProcThreadAttributeList(startup.lpAttributeList);
    CloseHandle(read); if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    if (!ok) { CloseHandle(g_input); g_input = nullptr; g_error = "FFmpeg could not be started."; return false; }
    CloseHandle(process.hThread); g_process = process.hProcess;
    g_maxQueuedFrames = frameBytes > 0 ? std::clamp<size_t>(kMaxWriterBudgetBytes / frameBytes, 2, 6) : 4;
    g_writerQueue.clear();
    g_freeBuffers.clear();
    g_writerRunning = true;
    g_writerDone = false;
    g_writerThread = std::thread(WriterThreadMain, g_input);
    if (MvmDebugLog_Active()) MvmDebugLog_LinefAlways("deadlock.encoder", "%s", WideToUtf8(command).c_str());
    return true;
}
bool DeadlockEncoder_Write(const void* pixels, unsigned pitch, unsigned width, unsigned height, bool bgra) {
    if (!pixels || width == 0 || height == 0 || pitch < width * 4) return false;
    const size_t frameBytes = (size_t)width * (size_t)height * 4u;
    std::vector<BYTE> frame;
    {
        std::unique_lock<std::mutex> lock(g_mutex);
        if (!g_writerRunning || g_finishRequested || g_writeFailed || width != g_width || height != g_height)
            return false;
        g_freeCv.wait(lock, []() {
            return g_writerQueue.size() < g_maxQueuedFrames || g_finishRequested || g_writeFailed || !g_writerRunning;
        });
        if (!g_writerRunning || g_finishRequested || g_writeFailed) return false;
        if (!g_freeBuffers.empty()) {
            frame = std::move(g_freeBuffers.back());
            g_freeBuffers.pop_back();
        }
    }
    if (frame.size() != frameBytes) frame.resize(frameBytes);
    CopyPixelsToBgraFrame(pixels, pitch, width, height, bgra, frame.data());
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_writerRunning || g_finishRequested || g_writeFailed) return false;
        g_writerQueue.push_back(std::move(frame));
        g_writerCv.notify_one();
    }
    return true;
}
void DeadlockEncoder_Finish() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_finishRequested = true;
    g_writerCv.notify_all();
    g_freeCv.notify_all();
    if (!g_writerRunning && g_input) { CloseHandle(g_input); g_input = nullptr; }
}
int DeadlockEncoder_Poll() {
    std::thread finishedWriter;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_writerDone) return 0;
        if (g_writerThread.joinable()) finishedWriter = std::move(g_writerThread);
    }
    if (finishedWriter.joinable()) finishedWriter.join();

    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_process) return g_error.empty() && !g_writeFailed ? 1 : -1;
    DWORD code = STILL_ACTIVE;
    if (!GetExitCodeProcess(g_process, &code)) code = 1;
    if (code == STILL_ACTIVE) return 0;
    CloseHandle(g_process); g_process = nullptr;
    if (g_input) { CloseHandle(g_input); g_input = nullptr; }
    if (code != 0 && g_error.empty()) g_error = "FFmpeg failed; see encoder.log in the take folder.";
    return code == 0 && g_error.empty() && !g_writeFailed ? 1 : -1;
}
const char* DeadlockEncoder_Error() { thread_local std::string copy; std::lock_guard<std::mutex> lock(g_mutex); copy = g_error; return copy.c_str(); }
}
