#define NOMINMAX
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentShaderPrograms.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentAmbientOcclusionShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentCasterBoundsShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentCasterCullShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentIndirectCasterShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentParticleShadowShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentGroundFogShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentSunVisibilityShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentNativeSkyShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentLightingProofShaders.h"
#include "../../AfxHookSource2/Filmmaker/Relight/RelightProbeGiShaders.h"
#include "../../AfxHookSource2/Filmmaker/Relight/RelightClusterShaders.h"
#include <wrl/client.h>
#include <atomic>
#include <cwctype>
#include <deque>
#include <functional>
#include <stdexcept>
#include <thread>
#include <process.h>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <iostream>
#include <algorithm>
#include <unordered_map>
#include <sstream>

using namespace Filmmaker::Environment;
using Microsoft::WRL::ComPtr;

namespace {

struct ShaderJob {
    const char *sourceName = nullptr;
    const char *data = nullptr;
    size_t size = 0;
    const char *entry = nullptr;
    const char *profile = nullptr;
    UINT flags = 0;
    int ms = -1, cm = -1;
    std::string msaaSamples;
    bool allowWholeFallback = false;
    int weight = 0;
};

struct ShaderJobStorage {
    std::deque<std::string> ownedSources;
    std::vector<ShaderJob> jobs;
};

int EstimateJobWeight(const char *sourceName, const char *entry) {
    const std::string_view src(sourceName);
    const std::string_view e(entry);
    if (src == "EnvironmentShaders") {
        if (e == "MeshSnowPS") return 100;
        if (e == "AtmosphereSnowPS" || e == "AtmosphereSnowPixelPS") return 90;
        if (e == "MeshWetPS") return 80;
        if (e == "AtmosphereWetPS" || e == "AtmosphereWetPixelPS") return 75;
        if (e == "AtmosphereBasePS" || e == "AtmosphereBasePixelPS") return 65;
        if (e == "MeshDryPS") return 50;
        if (e == "AtmosphereDebugPS") return 45;
        if (e == "GustFroxelCS" || e == "SplashPS" || e == "WeatherPrepassCS" ||
            e == "WeatherVeilPS" || e == "VolumeGroundFogPS")
            return 40;
        if (e == "MeshWetOverlayPS" || e == "CompositeFastPS" || e == "CompositeFastPixelPS" ||
            e == "ExactListV2PS" || e == "TumbleweedLightCS" || e == "VolumeGustPS" ||
            e == "VolumeHeightFogPS" || e == "AlyxVolumeHeightFogPS" || e == "VolumeCloudsPS" ||
            e == "TumbleweedMeshPS")
            return 25;
        if (e == "WeatherPS" || e == "SplashCompactPrepassCS" || e == "StormPS" ||
            e == "VolumeGeometryPS" || e == "FootSplashVS" || e == "FootSplashPrepassCS")
            return 20;
        return 10;
    }
    if (src == "EnvironmentSunVisibility" || src == "RelightProbeGi" || src == "RelightCluster") return 35;
    if (src == "EnvironmentAmbientOcclusion" && e == "Horizon") return 20;
    return 10;
}

ShaderJobStorage BuildShaderJobs() {
    ShaderJobStorage storage;
    const auto requests = EnvironmentShaderRequests();
    if (!requests.empty()) (void)EnvironmentShaderProgramSource(requests[0].entry);

    storage.jobs.reserve(requests.size() + 64);

    for (const auto &r : requests) {
        const auto &program = EnvironmentShaderProgramSource(r.entry);
        storage.jobs.push_back({"EnvironmentShaders", program.data(), program.size(), r.entry, r.profile,
                                EnvironmentShaderFlags, r.ms, r.cm, {}, true,
                                EstimateJobWeight("EnvironmentShaders", r.entry)});
    }

    // Ambient Occlusion: match runtime EnvironmentAmbientOcclusion.cpp flags (0x8800 = /O3 + strict)
    // and entries: Horizon(1), Filter(1), PreparePositions(1, 2, 4, 8), reach-pruned per entry.
    constexpr UINT kStrictO3Flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    const std::string_view aoWhole(AmbientOcclusionShader, sizeof(AmbientOcclusionShader) - 1);
    const auto aoParsed = ParseShaderReach(aoWhole);
    auto addAoSource = [&](const char *entry) -> const std::string & {
        auto text = ShaderReachText(aoParsed, entry);
        storage.ownedSources.push_back(text.empty() ? std::string(aoWhole) : std::move(text));
        return storage.ownedSources.back();
    };
    const auto &aoHorizon = addAoSource("Horizon");
    const auto &aoFilter = addAoSource("Filter");
    const auto &aoPrepare = addAoSource("PreparePositions");
    storage.jobs.push_back({"EnvironmentAmbientOcclusion", aoHorizon.data(), aoHorizon.size(),
                            "Horizon", "cs_5_0", kStrictO3Flags, -1, -1, "1", false,
                            EstimateJobWeight("EnvironmentAmbientOcclusion", "Horizon")});
    storage.jobs.push_back({"EnvironmentAmbientOcclusion", aoFilter.data(), aoFilter.size(),
                            "Filter", "cs_5_0", kStrictO3Flags, -1, -1, "1", false,
                            EstimateJobWeight("EnvironmentAmbientOcclusion", "Filter")});
    for (unsigned i = 0; i < 4; ++i) {
        storage.jobs.push_back({"EnvironmentAmbientOcclusion", aoPrepare.data(), aoPrepare.size(),
                                "PreparePositions", "cs_5_0", kStrictO3Flags, -1, -1, std::to_string(1u << i), false,
                                EstimateJobWeight("EnvironmentAmbientOcclusion", "PreparePositions")});
    }

    storage.jobs.push_back({"EnvironmentCasterBounds", CasterBoundsShader, sizeof(CasterBoundsShader) - 1,
                            "Main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, -1, -1, {}, false, 10});
    storage.jobs.push_back({"EnvironmentCasterCull", CasterBoundsShader, sizeof(CasterBoundsShader) - 1,
                            "SpatialBounds", "cs_5_0", kStrictO3Flags, -1, -1, {}, false, 15});
    storage.jobs.push_back({"EnvironmentCasterCull", CasterCullShader, sizeof(CasterCullShader) - 1,
                            "Cull", "cs_5_0", kStrictO3Flags, -1, -1, {}, false, 15});
    storage.jobs.push_back({"EnvironmentIndirectCasterArguments", IndirectCasterArgumentsShader,
                            sizeof(IndirectCasterArgumentsShader) - 1, "Main", "cs_5_0",
                            D3DCOMPILE_ENABLE_STRICTNESS, -1, -1, {}, false, 10});
    for (const auto *entry : {"VS", "PS"}) {
        storage.jobs.push_back({"ParticleShadow", ParticleShadowShader, std::strlen(ParticleShadowShader),
                                entry, entry[0] == 'V' ? "vs_5_0" : "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS,
                                -1, -1, {}, false, 10});
    }

    // GroundFog: reach-prune each of the 15 entries identically to EnvironmentGroundFog.cpp.
    const std::string_view gfWhole(GroundFogShader, sizeof(GroundFogShader) - 1);
    const auto gfParsed = ParseShaderReach(gfWhole);
    auto addGfJob = [&](const char *entry, const char *profile) {
        auto text = ShaderReachText(gfParsed, entry);
        storage.ownedSources.push_back(text.empty() ? std::string(gfWhole) : std::move(text));
        const auto &src = storage.ownedSources.back();
        storage.jobs.push_back({"EnvironmentGroundFog", src.data(), src.size(), entry, profile,
                                kStrictO3Flags, -1, -1, {}, false, 10});
    };
    addGfJob("OverlayVS", "vs_5_0");
    addGfJob("OverlayPS", "ps_5_0");
    for (const auto *entry : GroundFogShaderEntries) addGfJob(entry, "cs_5_0");

    // Fast sync-RT runtime shaders (exact source bytes, sourceName, macros, and flags matching runtime callers).
    for (unsigned i = 0; i < 4; ++i) {
        storage.jobs.push_back({"EnvironmentSunVisibility", SunVisibilityShader, sizeof(SunVisibilityShader) - 1,
                                "Visibility", "cs_5_0", kStrictO3Flags, -1, -1, std::to_string(1u << i), false,
                                EstimateJobWeight("EnvironmentSunVisibility", "Visibility")});
    }
    const size_t probeGiSize = std::strlen(Filmmaker::Relight::kProbeGiShader);
    constexpr std::pair<const char *, const char *> kProbeGiEntries[] = {
        {"VoxelVS", "vs_5_0"}, {"VoxelGS", "gs_5_0"}, {"VoxelStaticPS", "ps_5_0"},
        {"InjectCS", "cs_5_0"}, {"CompactBricksCS", "cs_5_0"}, {"InjectCompactCS", "cs_5_0"},
        {"ProbeCS", "cs_5_0"}, {"ShiftCS", "cs_5_0"}, {"ComposeCS", "cs_5_0"},
        {"ReflectionCS", "cs_5_0"}, {"ReflectionNormCS", "cs_5_0"}, {"MarkVisibleCS", "cs_5_0"},
        {"CarryCS", "cs_5_0"}};
    for (const auto [entry, profile] : kProbeGiEntries) {
        storage.jobs.push_back({"RelightProbeGi", Filmmaker::Relight::kProbeGiShader, probeGiSize,
                                entry, profile, kStrictO3Flags, -1, -1, {}, false,
                                EstimateJobWeight("RelightProbeGi", entry)});
    }
    for (const char *entry : {"Bounds", "Fill"}) {
        storage.jobs.push_back({"RelightCluster", Filmmaker::Relight::ClusterShader,
                                sizeof(Filmmaker::Relight::ClusterShader) - 1, entry, "cs_5_0",
                                D3DCOMPILE_ENABLE_STRICTNESS, -1, -1, {}, false,
                                EstimateJobWeight("RelightCluster", entry)});
    }
    storage.jobs.push_back({"EnvironmentNativeSky", NativeSkyShader, sizeof(NativeSkyShader) - 1,
                            "NativeSkyPS", "ps_5_0", kStrictO3Flags, -1, -1, {}, false, 15});
    storage.jobs.push_back({"LightingProofRebase", LightingProofRebaseShader, sizeof(LightingProofRebaseShader) - 1,
                            "Main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, -1, -1, {}, false, 10});

    return storage;
}

const D3D_SHADER_MACRO *BuildJobMacros(const ShaderJob &j, D3D_SHADER_MACRO (&macros)[3]) {
    macros[0] = {};
    macros[1] = {};
    macros[2] = {};
    if (j.ms >= 0) {
        macros[0] = {"DEPTH_MS", j.ms ? "1" : "0"};
        macros[1] = {"COLOR_MS", j.cm ? "1" : "0"};
        return macros;
    }
    if (!j.msaaSamples.empty()) {
        macros[0] = {"MSAA_SAMPLES", j.msaaSamples.c_str()};
        return macros;
    }
    return nullptr;
}

bool ValidateCachedFile(const std::filesystem::path &filePath, const std::string &key, uint64_t &codeSizeOut) {
    struct Header {
        uint64_t magic, inputSize, codeSize, checksum;
    };
    constexpr uint64_t magic = 0x324f53434d564dull;
    try {
        std::ifstream in(filePath, std::ios::binary);
        Header h{};
        in.read(reinterpret_cast<char *>(&h), sizeof(h));
        if (!in || h.magic != magic || h.inputSize != key.size() || h.codeSize == 0 ||
            h.codeSize > 16 * 1024 * 1024)
            return false;
        std::string stored(key.size(), '\0');
        in.read(stored.data(), stored.size());
        if (!in || stored != key) return false;
        std::vector<char> bytes(static_cast<size_t>(h.codeSize));
        in.read(bytes.data(), bytes.size());
        if (!in || in.peek() != std::char_traits<char>::eof()) return false;
        if (EnvironmentShaderHash(bytes.data(), bytes.size()) != h.checksum) return false;
        codeSizeOut = h.codeSize;
        return true;
    } catch (...) {
        return false;
    }
}

std::filesystem::path ResolveSharedBuildCacheDir() {
    if (const wchar_t *overrideDir = _wgetenv(L"MVM_SHADER_CACHE_DIR")) {
        std::wstring v(overrideDir);
        std::wstring lower = v;
        for (auto &ch : lower) ch = towlower(ch);
        if (lower.empty() || lower == L"off" || lower == L"0" || lower == L"none") return {};
        return std::filesystem::path(v).lexically_normal();
    }
    if (const wchar_t *localAppData = _wgetenv(L"LOCALAPPDATA")) {
        if (*localAppData)
            return (std::filesystem::path(localAppData) / L"HLAE" / L"source_mvm" / L"build-shader-cache")
                .lexically_normal();
    }
    return {};
}

void PruneSharedCacheIfOversized(const std::filesystem::path &cacheDir, uint64_t maxBytes) {
    if (cacheDir.empty()) return;
    try {
        struct Entry {
            std::filesystem::path path;
            std::filesystem::file_time_type mtime;
            uint64_t size;
        };
        std::vector<Entry> entries;
        uint64_t total = 0;
        std::error_code ec;
        for (const auto &it : std::filesystem::directory_iterator(cacheDir, ec)) {
            if (!it.is_regular_file(ec)) continue;
            const std::wstring wname = it.path().filename().wstring();
            if (wname.size() <= 4 || wname.size() > 20 || wname.substr(wname.size() - 4) != L".cso") continue;
            if (wname.substr(0, wname.size() - 4).find_first_not_of(L"0123456789abcdef") != std::wstring::npos)
                continue;
            const auto sz = it.file_size(ec);
            const auto mt = it.last_write_time(ec);
            if (ec) {
                ec.clear();
                continue;
            }
            total += sz;
            entries.push_back({it.path(), mt, sz});
        }
        if (total <= maxBytes) return;
        std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) { return a.mtime < b.mtime; });
        const uint64_t target = (maxBytes * 3) / 4;
        for (const auto &e : entries) {
            if (total <= target) break;
            std::filesystem::remove(e.path, ec);
            if (!ec) total -= e.size;
            ec.clear();
        }
    } catch (...) {
    }
}

void ApplyRequestedPriority() {
    DWORD priority = NORMAL_PRIORITY_CLASS;
    if (const char *asked = std::getenv("MVM_SHADER_PRIORITY")) {
        const std::string level = asked;
        priority = level == "idle"    ? IDLE_PRIORITY_CLASS
                 : level == "below"   ? BELOW_NORMAL_PRIORITY_CLASS
                 : level == "high"    ? HIGH_PRIORITY_CLASS
                                      : NORMAL_PRIORITY_CLASS;
    }
    SetPriorityClass(GetCurrentProcess(), priority);
}

std::string SanitizeSingleLine(std::string s) {
    for (char &c : s) {
        if (c == '\r' || c == '\n') c = ' ';
    }
    if (s.size() > 512) s.resize(512);
    return s;
}

bool CompileSingleJobOnDeepStack(const ShaderJob &j, const std::string &wholeEnvSource,
                                 const EnvironmentShaderCachePaths &paths, bool &cachedOut,
                                 uint64_t &elapsedMsOut, std::string &errorOut) {
    D3D_SHADER_MACRO macros[3]{};
    const D3D_SHADER_MACRO *macroPtr = BuildJobMacros(j, macros);
    const auto key = EnvironmentShaderKey(j.data, j.size, j.sourceName, macroPtr, j.entry, j.profile, j.flags);
    const auto filename = EnvironmentShaderFilename(key);
    ComPtr<ID3DBlob> code, error;
    cachedOut = false;
    const auto began = GetTickCount64();
    const HRESULT hr = CompileEnvironmentShader(j.data, j.size, j.sourceName, macroPtr, j.entry, j.profile,
                                                j.flags, &code, &error, &cachedOut, &paths);
    elapsedMsOut = GetTickCount64() - began;
    if (FAILED(hr) || !code) {
        ComPtr<ID3DBlob> wholeCode, wholeError;
        if (j.allowWholeFallback && j.data != wholeEnvSource.data()) {
            HMODULE compilerMod = EnvironmentShaderCompiler();
            if (const auto compile = compilerMod ? reinterpret_cast<pD3DCompile>(GetProcAddress(compilerMod, "D3DCompile"))
                                                 : nullptr)
                CompileOnDeepStack(compile, wholeEnvSource.data(), wholeEnvSource.size(), j.sourceName, macroPtr,
                                   j.entry, j.profile, j.flags, &wholeCode, &wholeError);
        }
        const auto &shown = wholeError ? wholeError : error;
        errorOut = shown ? static_cast<const char *>(shown->GetBufferPointer()) : "compile failed";
        if (wholeCode)
            errorOut += " [compiles from whole source but not reach text; see EnvironmentShaderReachMath.h]";
        return false;
    }
    const auto expected = 32 + key.size() + code->GetBufferSize();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(paths.writable / filename, ec) ||
        std::filesystem::file_size(paths.writable / filename, ec) != expected) {
        errorOut = "output cache file verification failed";
        return false;
    }
    return true;
}

int RunWorkerMode(const std::filesystem::path &folder, const std::filesystem::path &sharedCache) {
    ApplyRequestedPriority();
    // Run the worker loop on a single 256 MB reserved-stack thread with g_EnvironmentShaderOnDeepStack=true
    // so every shader compile avoids spawning a redundant inner thread while staying stack-safe.
    struct WorkerArgs {
        std::filesystem::path folder;
        std::filesystem::path sharedCache;
        int exitCode = 0;
    } args{folder, sharedCache, 0};

    const auto thread = reinterpret_cast<HANDLE>(_beginthreadex(
        nullptr, EnvironmentShaderStackBytes,
        [](void *raw) -> unsigned {
            auto &a = *static_cast<WorkerArgs *>(raw);
            g_EnvironmentShaderOnDeepStack = true;
            try {
                const auto &wholeEnvSource = EnvironmentShaderSource();
                const auto storage = BuildShaderJobs();
                (void)EnvironmentShaderCompiler(); // pre-load compiler once per worker process
                EnvironmentShaderCachePaths paths{a.folder, {}, a.sharedCache};
                std::string line;
                while (std::getline(std::cin, line)) {
                    if (line.empty()) continue;
                    if (line == "QUIT") break;
                    size_t idx = 0;
                    try {
                        idx = std::stoull(line);
                    } catch (...) {
                        std::cout << "FAIL 0 invalid job index\n" << std::flush;
                        continue;
                    }
                    if (idx >= storage.jobs.size()) {
                        std::cout << "FAIL " << idx << " out of range\n" << std::flush;
                        continue;
                    }
                    bool cached = false;
                    uint64_t ms = 0;
                    std::string err;
                    if (CompileSingleJobOnDeepStack(storage.jobs[idx], wholeEnvSource, paths, cached, ms, err)) {
                        std::cout << "OK " << idx << ' ' << ms << ' ' << (cached ? 1 : 0) << '\n' << std::flush;
                    } else {
                        std::cout << "FAIL " << idx << ' ' << SanitizeSingleLine(err) << '\n' << std::flush;
                    }
                }
            } catch (const std::exception &e) {
                std::cout << "FAIL 0 " << SanitizeSingleLine(e.what()) << '\n' << std::flush;
                a.exitCode = 1;
            }
            g_EnvironmentShaderOnDeepStack = false;
            return 0;
        },
        &args, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
    if (!thread) return 1;
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    return args.exitCode;
}

std::wstring QuoteArg(const std::wstring &arg) {
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out += L'"';
            backslashes = 0;
        } else {
            if (backslashes) {
                out.append(backslashes, L'\\');
                backslashes = 0;
            }
            out += c;
        }
    }
    if (backslashes) out.append(backslashes * 2, L'\\');
    out += L'"';
    return out;
}

std::mutex g_workerSpawnMutex;

struct ChildWorker {
    HANDLE process = nullptr;
    HANDLE stdinWrite = nullptr;
    HANDLE stdoutRead = nullptr;
    std::string readBuf;

    bool Start(const std::wstring &exePath, const std::filesystem::path &folder,
               const std::filesystem::path &sharedCache) {
        // Serialize pipe creation + inheritable CreateProcessW + child-end close so concurrent
        // spawns cannot inherit another worker's pipe ends and deadlock ReadFile on exit.
        std::lock_guard<std::mutex> spawnLock(g_workerSpawnMutex);
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE stdinRead = nullptr, stdoutWrite = nullptr;
        if (!CreatePipe(&stdinRead, &stdinWrite, &sa, 0)) return false;
        SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0);
        if (!CreatePipe(&stdoutRead, &stdoutWrite, &sa, 0)) {
            CloseHandle(stdinRead);
            CloseHandle(stdinWrite);
            stdinWrite = nullptr;
            return false;
        }
        SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = stdinRead;
        si.hStdOutput = stdoutWrite;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

        PROCESS_INFORMATION pi{};
        std::wstring cmd = QuoteArg(exePath) + L" --worker " + QuoteArg(folder.wstring()) + L" " +
                           QuoteArg(sharedCache.wstring());
        const BOOL ok = CreateProcessW(exePath.c_str(), cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                                       &si, &pi);
        CloseHandle(stdinRead);
        CloseHandle(stdoutWrite);
        if (!ok) {
            CloseHandle(stdinWrite);
            CloseHandle(stdoutRead);
            stdinWrite = stdoutRead = nullptr;
            return false;
        }
        CloseHandle(pi.hThread);
        process = pi.hProcess;
        return true;
    }

    bool WriteLine(const std::string &line) {
        const std::string data = line + "\n";
        DWORD written = 0;
        return WriteFile(stdinWrite, data.data(), DWORD(data.size()), &written, nullptr) &&
               written == data.size();
    }

    bool ReadLine(std::string &out) {
        for (;;) {
            const size_t nl = readBuf.find('\n');
            if (nl != std::string::npos) {
                out = readBuf.substr(0, nl);
                if (!out.empty() && out.back() == '\r') out.pop_back();
                readBuf.erase(0, nl + 1);
                return true;
            }
            char chunk[1024];
            DWORD got = 0;
            if (!ReadFile(stdoutRead, chunk, sizeof(chunk), &got, nullptr) || got == 0) return false;
            readBuf.append(chunk, got);
        }
    }

    void Stop() {
        if (stdinWrite) {
            WriteLine("QUIT");
            CloseHandle(stdinWrite);
            stdinWrite = nullptr;
        }
        if (stdoutRead) {
            CloseHandle(stdoutRead);
            stdoutRead = nullptr;
        }
        if (process) {
            if (WaitForSingleObject(process, 5000) == WAIT_TIMEOUT) {
                TerminateProcess(process, 1);
                WaitForSingleObject(process, 2000);
            }
            CloseHandle(process);
            process = nullptr;
        }
    }

    ~ChildWorker() { Stop(); }
};

} // namespace

int wmain(int argc, wchar_t **argv) {
    if (argc == 4 && std::wstring_view(argv[1]) == L"--worker") {
        const auto folder = std::filesystem::absolute(argv[2]).lexically_normal();
        const std::filesystem::path sharedCache =
            wcslen(argv[3]) ? std::filesystem::absolute(argv[3]).lexically_normal() : std::filesystem::path{};
        return RunWorkerMode(folder, sharedCache);
    }
    if (argc != 2) {
        std::cerr << "Usage: EnvironmentShaderBuilder <output-directory>\n";
        return 1;
    }
    try {
        const auto folder = std::filesystem::absolute(argv[1]).lexically_normal();
        std::filesystem::create_directories(folder);
        auto sharedCache = ResolveSharedBuildCacheDir();
        if (!sharedCache.empty()) {
            std::error_code cacheEc;
            std::filesystem::create_directories(sharedCache, cacheEc);
            if (cacheEc) sharedCache.clear();
        }

        const auto &wholeEnvSource = EnvironmentShaderSource();
        // MVM_SHADER_DUMP=<file> writes the whole program text there and stops: for timing one
        // entry with fxc by hand when the bundle gets slow.
        if (const char *dump = std::getenv("MVM_SHADER_DUMP")) {
            std::ofstream out(dump, std::ios::binary | std::ios::trunc);
            out.write(wholeEnvSource.data(), std::streamsize(wholeEnvSource.size()));
            return out ? 0 : 1;
        }

        const auto started = GetTickCount64();
        ApplyRequestedPriority();
        const auto storage = BuildShaderJobs();
        const auto &jobsSpec = storage.jobs;
        std::vector<std::string> filenames(jobsSpec.size());
        std::vector<size_t> misses;
        misses.reserve(jobsSpec.size());

        // Fast cache check across bundle folder + shared persistent build cache before spawning any workers.
        unsigned reused = 0, reusedShared = 0;
        for (size_t i = 0; i < jobsSpec.size(); ++i) {
            const auto &j = jobsSpec[i];
            D3D_SHADER_MACRO macros[3]{};
            const D3D_SHADER_MACRO *macroPtr = BuildJobMacros(j, macros);
            const auto key = EnvironmentShaderKey(j.data, j.size, j.sourceName, macroPtr, j.entry, j.profile, j.flags);
            const auto filename = EnvironmentShaderFilename(key);
            filenames[i] = filename;

            uint64_t codeSize = 0;
            if (ValidateCachedFile(folder / filename, key, codeSize)) {
                ++reused;
                if (!sharedCache.empty() && !std::filesystem::exists(sharedCache / filename))
                    MaterializeCachedShaderFile(folder / filename, sharedCache / filename);
                continue;
            }
            if (!sharedCache.empty() && ValidateCachedFile(sharedCache / filename, key, codeSize) &&
                MaterializeCachedShaderFile(sharedCache / filename, folder / filename)) {
                ++reused;
                ++reusedShared;
                continue;
            }
            misses.push_back(i);
        }

        std::atomic<unsigned> failures{0};
        if (!misses.empty()) {
            // Sort misses by true LPT weight (slowest first) so stragglers never tail-block the build.
            std::stable_sort(misses.begin(), misses.end(),
                             [&](size_t a, size_t b) { return jobsSpec[a].weight > jobsSpec[b].weight; });

            const unsigned cores = (std::max)(1u, std::thread::hardware_concurrency());
            unsigned wanted = (std::min)(16u, (std::max)(2u, cores));
            if (const char *asked = std::getenv("MVM_SHADER_WORKERS")) {
                const int parsed = std::atoi(asked);
                wanted = parsed > 0 ? unsigned((std::min)(parsed, 64)) : 1u;
            }
            const unsigned workers = (std::max)(1u, (std::min)(unsigned(misses.size()), wanted));

            std::cout << "Environment shader bundle: compiling " << misses.size() << "/" << jobsSpec.size()
                      << " misses (" << reused << " cached, " << reusedShared << " from shared cache) on "
                      << workers << " worker process" << (workers == 1 ? "" : "es") << std::endl;

            wchar_t selfPathBuf[32768];
            const DWORD selfLen = GetModuleFileNameW(nullptr, selfPathBuf, 32768);
            const std::wstring selfExe(selfLen && selfLen < 32768 ? selfPathBuf : L"");

            std::atomic<size_t> nextMiss{0};
            std::atomic<size_t> completed{reused};
            std::atomic<bool> allDone{false};
            std::mutex output;

            auto logJobResult = [&](size_t idx, bool ok, uint64_t ms, bool cached, const std::string &err) {
                const auto done = completed.fetch_add(1) + 1;
                const auto &j = jobsSpec[idx];
                std::lock_guard<std::mutex> lock(output);
                if (!ok) {
                    ++failures;
                    std::cerr << "[" << done << "/" << jobsSpec.size() << "] FAILED " << j.entry << ": " << err
                              << std::endl;
                } else if (!cached) {
                    std::cout << "[" << done << "/" << jobsSpec.size() << "] compiled " << j.entry;
                    if (j.ms >= 0) std::cout << " (ms=" << j.ms << ",cm=" << j.cm << ")";
                    else if (!j.msaaSamples.empty()) std::cout << " (msaa=" << j.msaaSamples << ")";
                    std::cout << " in " << ms << " ms" << std::endl;
                }
            };

            // Heartbeat thread so long compiles still report progress every 10s.
            std::thread heartbeat([&] {
                while (!allDone.load(std::memory_order_acquire)) {
                    for (int step = 0; step < 100 && !allDone.load(std::memory_order_acquire); ++step)
                        Sleep(100);
                    if (allDone.load(std::memory_order_acquire)) break;
                    std::lock_guard<std::mutex> lock(output);
                    std::cout << "  ... " << completed.load() << "/" << jobsSpec.size() << " done (" << reused
                              << " cached), " << (GetTickCount64() - started) / 1000 << "s elapsed" << std::endl;
                }
            });

            // Each worker runs in its own child process for a private Windows heap (eliminating
            // d3dcompiler_47.dll process-heap lock contention at 12-16 workers). Fallback to an
            // in-process 256 MB deep-stack thread if only 1 worker is needed or process launch fails.
            EnvironmentShaderCachePaths paths{folder, {}, sharedCache};
            auto runInProcessLoop = [&] {
                struct LocalArgs {
                    const std::function<void()> *fn;
                };
                const std::function<void()> body = [&] {
                    g_EnvironmentShaderOnDeepStack = true;
                    for (;;) {
                        const size_t turn = nextMiss.fetch_add(1);
                        if (turn >= misses.size()) break;
                        const size_t idx = misses[turn];
                        bool cached = false;
                        uint64_t ms = 0;
                        std::string err;
                        const bool ok = CompileSingleJobOnDeepStack(jobsSpec[idx], wholeEnvSource, paths, cached, ms, err);
                        logJobResult(idx, ok, ms, cached, err);
                    }
                    g_EnvironmentShaderOnDeepStack = false;
                };
                LocalArgs la{&body};
                const auto th = reinterpret_cast<HANDLE>(_beginthreadex(
                    nullptr, EnvironmentShaderStackBytes,
                    [](void *raw) -> unsigned {
                        (*static_cast<LocalArgs *>(raw)->fn)();
                        return 0;
                    },
                    &la, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
                if (th) {
                    WaitForSingleObject(th, INFINITE);
                    CloseHandle(th);
                } else {
                    body();
                }
            };

            if (workers == 1 || selfExe.empty()) {
                runInProcessLoop();
            } else {
                std::vector<std::thread> dispatchers;
                dispatchers.reserve(workers);
                for (unsigned w = 0; w < workers; ++w) {
                    dispatchers.emplace_back([&] {
                        ChildWorker child;
                        if (!child.Start(selfExe, folder, sharedCache)) {
                            runInProcessLoop();
                            return;
                        }
                        for (;;) {
                            const size_t turn = nextMiss.fetch_add(1);
                            if (turn >= misses.size()) break;
                            const size_t idx = misses[turn];
                            if (!child.WriteLine(std::to_string(idx))) {
                                bool cached = false;
                                uint64_t ms = 0;
                                std::string err;
                                const bool ok = CompileSingleJobOnDeepStack(jobsSpec[idx], wholeEnvSource, paths,
                                                                            cached, ms, err);
                                logJobResult(idx, ok, ms, cached, err);
                                continue;
                            }
                            std::string reply;
                            if (!child.ReadLine(reply)) {
                                logJobResult(idx, false, 0, false, "worker process exited unexpectedly");
                                break;
                            }
                            if (reply.rfind("OK ", 0) == 0) {
                                std::istringstream iss(reply.substr(3));
                                size_t gotIdx = 0;
                                uint64_t ms = 0;
                                int cached = 0;
                                if ((iss >> gotIdx >> ms >> cached) && gotIdx == idx) {
                                    logJobResult(idx, true, ms, cached != 0, {});
                                } else {
                                    logJobResult(idx, false, 0, false, "malformed worker OK reply: " + reply);
                                }
                            } else {
                                std::string err = reply.rfind("FAIL ", 0) == 0 ? reply.substr(5) : reply;
                                logJobResult(idx, false, 0, false, err);
                            }
                        }
                        child.Stop();
                    });
                }
                for (auto &t : dispatchers) t.join();
            }

            allDone.store(true, std::memory_order_release);
            heartbeat.join();
        }

        if (failures.load()) {
            std::cerr << "Shader bundle preparation failed: " << failures.load() << " entries\n";
            return 1;
        }

        // Remove obsolete hash-named .cso files in this bundle folder not in the current manifest.
        // Non-recursive, regular files only, strict hex-name check: never touches unrelated files.
        const std::set<std::string> current(filenames.begin(), filenames.end());
        if (!current.empty()) {
            std::error_code iterEc;
            for (const auto &entry : std::filesystem::directory_iterator(folder, iterEc)) {
                std::error_code ec;
                if (!entry.is_regular_file(ec)) continue;
                const std::string name = entry.path().filename().string();
                if (name.size() <= 4 || name.size() > 20 || name.substr(name.size() - 4) != ".cso") continue;
                if (name.substr(0, name.size() - 4).find_first_not_of("0123456789abcdef") != std::string::npos)
                    continue;
                if (!current.count(name)) std::filesystem::remove(entry.path(), ec);
            }
        }
        std::ofstream manifest(folder / "manifest.txt", std::ios::trunc);
        for (const auto &file : filenames) manifest << file << '\n';
        manifest.close();
        if (!manifest) throw std::runtime_error("Could not write shader manifest");
        std::ofstream stamp(folder / "ready.stamp", std::ios::trunc);
        stamp << filenames.size() << '\n';
        stamp.close();
        if (!stamp) throw std::runtime_error("Could not write shader completion stamp");

        // Keep shared build cache bounded to 2 GiB (LRU eviction of oldest .cso files).
        if (!sharedCache.empty() && !misses.empty())
            PruneSharedCacheIfOversized(sharedCache, 2ull << 30);

        std::cout << "Environment shader bundle: " << filenames.size() << " programs, " << reused << " reused ("
                  << reusedShared << " shared), " << (GetTickCount64() - started) << " ms\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
