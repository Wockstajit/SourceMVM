// ============================================================================
// RtDlssRrBackend.cpp — Zero-Hard-Link Direct NVIDIA NGX DX12 Backend for
// NVIDIA DLSS Ray Reconstruction (NVSDK_NGX_Feature_RayReconstruction)
// ============================================================================

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "RtDlssRrBackend.h"
#include "RtDlssDownload.h"

#ifdef GAME_CS2
#include "../Debug/MvmDebugLog.h"
#endif

#pragma warning(push)
#pragma warning(disable : 4100 4201 4458)
#if __has_include("nvsdk_ngx_defs.h")
#  include "nvsdk_ngx_defs.h"
#  include "nvsdk_ngx_defs_dlssd.h"
#  include "nvsdk_ngx_params.h"
#  include "nvsdk_ngx_params_dlssd.h"
#else
#  include "../../../ThirdParty/NvNgxDlss/include/nvsdk_ngx_defs.h"
#  include "../../../ThirdParty/NvNgxDlss/include/nvsdk_ngx_defs_dlssd.h"
#  include "../../../ThirdParty/NvNgxDlss/include/nvsdk_ngx_params.h"
#  include "../../../ThirdParty/NvNgxDlss/include/nvsdk_ngx_params_dlssd.h"
#endif
#pragma warning(pop)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace Filmmaker::RtLighting {
using Microsoft::WRL::ComPtr;

namespace {

// Stable GUID-formatted Project ID for SourceMVM (NVSDK_NGX_ENGINE_TYPE_CUSTOM).
constexpr const char* kSourceMvmNgxProjectId     = "7e4a9b20-5c31-4f88-a6d2-8e1f03b94c71";
constexpr const char* kSourceMvmNgxEngineVersion = "1.0.0";

// Minimum dimensions enforced by NVIDIA NGX DLSS-RR (DLSS Programming Guide §5.3).
constexpr uint32_t kMinRenderDim  = 32u;
constexpr uint32_t kMinOutputW    = 64u;
constexpr uint32_t kMinOutputH    = 32u;

// ----------------------------------------------------------------------------
// Self-contained WDDM D3DKMT structs (zero WDK header dependency)
// ----------------------------------------------------------------------------
using LocalD3dkmtHandle = UINT;
using LocalNtStatus     = LONG;

struct LocalD3dkmtAdapterInfo {
    LocalD3dkmtHandle hAdapter;
    LUID              AdapterLuid;
    ULONG             NumOfSources;
    BOOL              bPresentMoveRegionsPreferred;
};

struct LocalD3dkmtEnumAdapters2 {
    ULONG                   NumAdapters;
    LocalD3dkmtAdapterInfo* pAdapters;
};

struct LocalD3dkmtCloseAdapter {
    LocalD3dkmtHandle hAdapter;
};

struct LocalD3dkmtQueryAdapterInfo {
    LocalD3dkmtHandle hAdapter;
    UINT              Type;
    VOID*             pPrivateDriverData;
    UINT              PrivateDriverDataSize;
};

constexpr UINT kKmtQaiTypeQueryRegistry         = 48u;
constexpr UINT kD3dddiQueryRegistryServiceKey   = 0u;
constexpr UINT kD3dddiQueryRegistryStatusOk     = 0u;

struct LocalD3dddiQueryRegistryInfo {
    UINT  QueryType;
    UINT  QueryFlags;
    WCHAR ValueName[MAX_PATH];
    ULONG ValueType;
    ULONG PhysicalAdapterIndex;
    ULONG OutputValueSize;
    UINT  Status;
    union {
        DWORD  OutputDword;
        UINT64 OutputQword;
        WCHAR  OutputString[1];
        BYTE   OutputBinary[1];
    };
};

using PFN_D3dkmtEnumAdapters2    = LocalNtStatus(APIENTRY*)(LocalD3dkmtEnumAdapters2*);
using PFN_D3dkmtCloseAdapter     = LocalNtStatus(APIENTRY*)(const LocalD3dkmtCloseAdapter*);
using PFN_D3dkmtQueryAdapterInfo = LocalNtStatus(APIENTRY*)(const LocalD3dkmtQueryAdapterInfo*);

// Dynamic Advapi32 / Version.dll pointers so RtDlssRrBackend has zero extra .lib deps.
using PFN_RegOpenKeyExW    = LONG(WINAPI*)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
using PFN_RegQueryValueExW = LONG(WINAPI*)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
using PFN_RegCloseKey      = LONG(WINAPI*)(HKEY);

using PFN_GetFileVersionInfoSizeW = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
using PFN_GetFileVersionInfoW     = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
using PFN_VerQueryValueW          = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);

// ----------------------------------------------------------------------------
// Exact `_nvngx.dll` D3D12 Core ABI (verified against NVIDIA DLSS SDK v310.9.16)
//   - Init_ProjectID takes `InSDKVersion` BEFORE `InFeatureInfo`, and expects
//     `InFeatureInfo->InternalData` to point to a zero-initialized 2-byte block.
//   - Shutdown1 takes `(ID3D12Device*, unsigned int& OutNumDevicesLeft)`.
// ----------------------------------------------------------------------------
struct LocalFeatureCommonInfoInternal {
    uint8_t flag0 = 0u;
    uint8_t flag1 = 0u;
};

using PFN_Core_D3D12_Init_ProjectID = NVSDK_NGX_Result(NVSDK_CONV*)(
    const char* InProjectId,
    NVSDK_NGX_EngineType InEngineType,
    const char* InEngineVersion,
    const wchar_t* InApplicationDataPath,
    ID3D12Device* InDevice,
    NVSDK_NGX_Version InSDKVersion,
    const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo);

using PFN_Core_D3D12_Shutdown = NVSDK_NGX_Result(NVSDK_CONV*)(void);

using PFN_Core_D3D12_Shutdown1 = NVSDK_NGX_Result(NVSDK_CONV*)(
    ID3D12Device* InDevice,
    unsigned int& OutNumDevicesLeft);

using PFN_Core_D3D12_GetParameters = NVSDK_NGX_Result(NVSDK_CONV*)(
    NVSDK_NGX_Parameter** OutParameters);

using PFN_Core_D3D12_GetCapabilityParameters = NVSDK_NGX_Result(NVSDK_CONV*)(
    NVSDK_NGX_Parameter** OutParameters);

using PFN_Core_D3D12_AllocateParameters = NVSDK_NGX_Result(NVSDK_CONV*)(
    NVSDK_NGX_Parameter** OutParameters);

using PFN_Core_D3D12_DestroyParameters = NVSDK_NGX_Result(NVSDK_CONV*)(
    NVSDK_NGX_Parameter* InParameters);

using PFN_Core_D3D12_GetScratchBufferSize = NVSDK_NGX_Result(NVSDK_CONV*)(
    NVSDK_NGX_Feature InFeatureId,
    const NVSDK_NGX_Parameter* InParameters,
    size_t* OutSizeInBytes);

using PFN_Core_D3D12_CreateFeature = NVSDK_NGX_Result(NVSDK_CONV*)(
    ID3D12GraphicsCommandList* InCmdList,
    NVSDK_NGX_Feature InFeatureId,
    NVSDK_NGX_Parameter* InParameters,
    NVSDK_NGX_Handle** OutHandle);

using PFN_Core_D3D12_EvaluateFeature = NVSDK_NGX_Result(NVSDK_CONV*)(
    ID3D12GraphicsCommandList* InCmdList,
    const NVSDK_NGX_Handle* InFeatureHandle,
    const NVSDK_NGX_Parameter* InParameters,
    PFN_NVSDK_NGX_ProgressCallback InCallback);

using PFN_Core_D3D12_ReleaseFeature = NVSDK_NGX_Result(NVSDK_CONV*)(
    NVSDK_NGX_Handle* InHandle);

using PFN_Core_D3D12_GetFeatureRequirements = NVSDK_NGX_Result(NVSDK_CONV*)(
    IDXGIAdapter* InAdapter,
    const NVSDK_NGX_FeatureDiscoveryInfo* InFeatureDiscoveryInfo,
    NVSDK_NGX_FeatureRequirement* OutSupported);

// ----------------------------------------------------------------------------
// Utility Helpers
// ----------------------------------------------------------------------------
void LogDiag(const std::string& msg) {
    if (msg.empty()) return;
    std::string line = "[RtDlssRrBackend] ";
    line += msg;
    line += "\n";
    OutputDebugStringA(line.c_str());
#ifdef GAME_CS2
    Filmmaker::MvmDebugLog_LinefAlways("RtDlssRr", "%s", msg.c_str());
#endif
}

void NVSDK_CONV NgxAppLogCallback(
    const char* message,
    NVSDK_NGX_Logging_Level loggingLevel,
    NVSDK_NGX_Feature /*sourceComponent*/) {
    if (!message || !*message) return;
    // Keep output quiet in normal operation; forward only errors/warnings or verbose when requested.
    if (loggingLevel == NVSDK_NGX_LOGGING_LEVEL_VERBOSE) return;
    if (std::strstr(message, "error") || std::strstr(message, "Error") ||
        std::strstr(message, "fail") || std::strstr(message, "Fail") ||
        std::strstr(message, "WARN")) {
        LogDiag(std::string("NGX: ") + message);
    }
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

bool IsDirectoryPath(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u);
}

bool IsFilePath(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u);
}

std::wstring StripTrailingSlashes(std::wstring p) {
    while (p.size() > 3u && (p.back() == L'\\' || p.back() == L'/')) {
        p.pop_back();
    }
    return p;
}

std::wstring ParentDirOfPath(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    return path.substr(0u, pos);
}

std::wstring JoinPath(const std::wstring& a, const wchar_t* b) {
    if (a.empty()) return b ? std::wstring(b) : std::wstring();
    if (!b || !*b) return a;
    std::wstring res = StripTrailingSlashes(a);
    if (!res.empty() && res.back() != L'\\' && res.back() != L'/') {
        res.push_back(L'\\');
    }
    res += b;
    return res;
}

bool EnsureDirectoryRecursive(const std::wstring& dir) {
    if (dir.empty()) return false;
    if (IsDirectoryPath(dir)) return true;
    std::wstring parent = ParentDirOfPath(StripTrailingSlashes(dir));
    if (!parent.empty() && parent != dir && !IsDirectoryPath(parent)) {
        EnsureDirectoryRecursive(parent);
    }
    if (CreateDirectoryW(dir.c_str(), nullptr) != 0) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS && IsDirectoryPath(dir);
}

bool IsDirectoryWritable(const std::wstring& dir) {
    if (!EnsureDirectoryRecursive(dir)) return false;
    const std::wstring probeFile = JoinPath(dir, L".ngx_write_probe");
    HANDLE h = CreateFileW(
        probeFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

std::wstring ResolveWritableNgxAppDataDir() {
    wchar_t envBuf[MAX_PATH * 2]{};
    const DWORD nLocal = GetEnvironmentVariableW(L"LOCALAPPDATA", envBuf, MAX_PATH * 2);
    if (nLocal > 0u && nLocal < MAX_PATH * 2) {
        std::wstring dir = JoinPath(std::wstring(envBuf, nLocal), L"SourceMVM\\ngx");
        if (IsDirectoryWritable(dir)) return dir;
    }

    const DWORD nTemp = GetTempPathW(MAX_PATH * 2, envBuf);
    if (nTemp > 0u && nTemp < MAX_PATH * 2) {
        std::wstring dir = JoinPath(std::wstring(envBuf, nTemp), L"SourceMVM\\ngx");
        if (IsDirectoryWritable(dir)) return dir;
    }

    return L".";
}

std::wstring GetCurrentModuleDir() {
    HMODULE hSelf = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&GetCurrentModuleDir),
            &hSelf) && hSelf) {
        wchar_t buf[MAX_PATH * 2]{};
        const DWORD len = GetModuleFileNameW(hSelf, buf, MAX_PATH * 2);
        if (len > 0u && len < MAX_PATH * 2) {
            return ParentDirOfPath(std::wstring(buf, len));
        }
    }
    return {};
}

std::wstring GetProcessExeDir() {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    if (len > 0u && len < MAX_PATH * 2) {
        return ParentDirOfPath(std::wstring(buf, len));
    }
    return {};
}

bool QueryRegistryDirDynamic(const wchar_t* subkey, const wchar_t* valueName, std::wstring& outDir) {
    HMODULE advapi = LoadLibraryW(L"advapi32.dll");
    if (!advapi) return false;
    auto pOpen  = reinterpret_cast<PFN_RegOpenKeyExW>(GetProcAddress(advapi, "RegOpenKeyExW"));
    auto pQuery = reinterpret_cast<PFN_RegQueryValueExW>(GetProcAddress(advapi, "RegQueryValueExW"));
    auto pClose = reinterpret_cast<PFN_RegCloseKey>(GetProcAddress(advapi, "RegCloseKey"));
    if (!pOpen || !pQuery || !pClose) {
        FreeLibrary(advapi);
        return false;
    }

    HKEY key = nullptr;
    bool ok = false;
    if (pOpen(HKEY_LOCAL_MACHINE, subkey, 0u, KEY_READ, &key) == ERROR_SUCCESS && key) {
        wchar_t buf[MAX_PATH * 2]{};
        DWORD bytes = static_cast<DWORD>(sizeof(buf) - sizeof(wchar_t));
        DWORD type = 0u;
        if (pQuery(key, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ)) {
            std::wstring candidate(buf);
            if (IsDirectoryPath(candidate)) {
                outDir = StripTrailingSlashes(candidate);
                ok = true;
            }
        }
        pClose(key);
    }
    FreeLibrary(advapi);
    return ok;
}

bool QueryNgxDirViaD3dkmt(LUID adapterLuid, std::wstring& outDir) {
    HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    if (!gdi) return false;

    auto pEnum2 = reinterpret_cast<PFN_D3dkmtEnumAdapters2>(GetProcAddress(gdi, "D3DKMTEnumAdapters2"));
    auto pClose = reinterpret_cast<PFN_D3dkmtCloseAdapter>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
    auto pQuery = reinterpret_cast<PFN_D3dkmtQueryAdapterInfo>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
    if (!pEnum2 || !pClose || !pQuery) {
        FreeLibrary(gdi);
        return false;
    }

    LocalD3dkmtEnumAdapters2 ea{};
    if (pEnum2(&ea) < 0 || ea.NumAdapters == 0u) {
        FreeLibrary(gdi);
        return false;
    }

    std::vector<LocalD3dkmtAdapterInfo> adapters(ea.NumAdapters);
    ea.pAdapters = adapters.data();
    if (pEnum2(&ea) < 0) {
        FreeLibrary(gdi);
        return false;
    }

    LocalD3dkmtHandle hAdapter = 0u;
    for (ULONG i = 0u; i < ea.NumAdapters; ++i) {
        if (adapters[i].AdapterLuid.LowPart == adapterLuid.LowPart &&
            adapters[i].AdapterLuid.HighPart == adapterLuid.HighPart) {
            hAdapter = adapters[i].hAdapter;
            break;
        }
    }

    bool found = false;
    if (hAdapter != 0u) {
        const size_t bufSize = sizeof(LocalD3dddiQueryRegistryInfo) + MAX_PATH * sizeof(wchar_t);
        std::vector<uint8_t> storage(bufSize, 0u);
        const wchar_t* keys[2] = {
            L"Parameters\\NGXCore\\NGXPath",
            L"NGXCore\\NGXPath",
        };
        for (const wchar_t* keyName : keys) {
            std::memset(storage.data(), 0, bufSize);
            auto* info = reinterpret_cast<LocalD3dddiQueryRegistryInfo*>(storage.data());
            info->QueryType = kD3dddiQueryRegistryServiceKey;
            info->ValueType = REG_SZ;
            wcscpy_s(info->ValueName, MAX_PATH, keyName);

            LocalD3dkmtQueryAdapterInfo qai{};
            qai.hAdapter              = hAdapter;
            qai.Type                  = kKmtQaiTypeQueryRegistry;
            qai.pPrivateDriverData    = info;
            qai.PrivateDriverDataSize = static_cast<UINT>(bufSize);

            if (pQuery(&qai) >= 0 && info->Status == kD3dddiQueryRegistryStatusOk) {
                std::wstring candidate(info->OutputString);
                if (IsDirectoryPath(candidate)) {
                    outDir = StripTrailingSlashes(candidate);
                    found = true;
                    break;
                }
            }
        }
    }

    for (ULONG i = 0u; i < ea.NumAdapters; ++i) {
        LocalD3dkmtCloseAdapter ca{ adapters[i].hAdapter };
        pClose(&ca);
    }
    FreeLibrary(gdi);
    return found;
}

bool LocateNgxCoreDll(const LUID* optionalLuid, std::wstring& outCoreDir, std::wstring& outCoreDllPath) {
    outCoreDir.clear();
    outCoreDllPath.clear();

    auto tryDir = [&](const std::wstring& dir) -> bool {
        if (dir.empty() || !IsDirectoryPath(dir)) return false;
        const std::wstring p1 = JoinPath(dir, L"_nvngx.dll");
        if (IsFilePath(p1)) {
            outCoreDir = StripTrailingSlashes(dir);
            outCoreDllPath = p1;
            return true;
        }
        const std::wstring p2 = JoinPath(dir, L"nvngx.dll");
        if (IsFilePath(p2)) {
            outCoreDir = StripTrailingSlashes(dir);
            outCoreDllPath = p2;
            return true;
        }
        return false;
    };

    // 1. Check next to module or host executable first (matches NVIDIA loader priority).
    if (tryDir(GetCurrentModuleDir())) return true;
    if (tryDir(GetProcessExeDir())) return true;

    // 2. Query exact WDDM driver store path via D3DKMTQueryAdapterInfo for the active LUID.
    if (optionalLuid) {
        std::wstring d3dkmtDir;
        if (QueryNgxDirViaD3dkmt(*optionalLuid, d3dkmtDir) && tryDir(d3dkmtDir)) {
            return true;
        }
    }

    // 3. Registry fallbacks (DCH declarative INF + legacy/Wine/Proton key).
    std::wstring regDir;
    if (QueryRegistryDirDynamic(L"System\\CurrentControlSet\\Services\\nvlddmkm\\Parameters\\NGXCore", L"NGXPath", regDir) &&
        tryDir(regDir)) {
        return true;
    }
    if (QueryRegistryDirDynamic(L"System\\CurrentControlSet\\Services\\nvlddmkm\\NGXCore", L"NGXPath", regDir) &&
        tryDir(regDir)) {
        return true;
    }
    if (QueryRegistryDirDynamic(L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", L"FullPath", regDir) &&
        tryDir(regDir)) {
        return true;
    }

    // 4. System32 fallback.
    wchar_t sysBuf[MAX_PATH * 2]{};
    const UINT sysLen = GetSystemDirectoryW(sysBuf, MAX_PATH * 2);
    if (sysLen > 0u && sysLen < MAX_PATH * 2) {
        if (tryDir(std::wstring(sysBuf, sysLen))) return true;
    }

    return false;
}

void AppendUniqueExistingDir(std::vector<std::wstring>& dirs, const std::wstring& rawDir) {
    if (rawDir.empty()) return;
    std::wstring clean = StripTrailingSlashes(rawDir);
    if (!IsDirectoryPath(clean)) return;
    for (const auto& existing : dirs) {
        if (_wcsicmp(existing.c_str(), clean.c_str()) == 0) return;
    }
    dirs.push_back(std::move(clean));
}

std::vector<std::wstring> BuildDlssdSearchDirs(const wchar_t* searchDir, const std::wstring& ngxCoreDir) {
    std::vector<std::wstring> dirs;

    // 1. Caller-supplied search directory (plus standard subdirectories).
    if (searchDir && *searchDir) {
        std::wstring base = StripTrailingSlashes(searchDir);
        AppendUniqueExistingDir(dirs, base);
        AppendUniqueExistingDir(dirs, JoinPath(base, L"bin\\rel"));
        AppendUniqueExistingDir(dirs, JoinPath(base, L"rel"));
        AppendUniqueExistingDir(dirs, JoinPath(base, L"NvNgxDlss\\bin\\rel"));
        AppendUniqueExistingDir(dirs, JoinPath(base, L"dlss"));
    }

    // 2. Module directory (AfxHookSource2.dll when injected into cs2.exe!).
    const std::wstring modDir = GetCurrentModuleDir();
    if (!modDir.empty()) {
        AppendUniqueExistingDir(dirs, modDir);
        AppendUniqueExistingDir(dirs, JoinPath(modDir, L"dlss"));
        AppendUniqueExistingDir(dirs, JoinPath(modDir, L"rt_denoiser"));
        AppendUniqueExistingDir(dirs, JoinPath(modDir, L"ThirdParty\\NvNgxDlss\\bin\\rel"));
        // Also walk up common build layouts (e.g. build/x64-source2-release/AfxHookSource2/Release)
        std::wstring up = modDir;
        for (int depth = 0; depth < 4; ++depth) {
            up = ParentDirOfPath(up);
            if (up.empty()) break;
            AppendUniqueExistingDir(dirs, JoinPath(up, L"ThirdParty\\NvNgxDlss\\bin\\rel"));
        }
    }

    // The copy the user downloaded from NVIDIA (RtDlssDownload).
    AppendUniqueExistingDir(dirs, RtDlssDownloadDir());

    // 3. Host executable directory.
    const std::wstring exeDir = GetProcessExeDir();
    if (!exeDir.empty()) {
        AppendUniqueExistingDir(dirs, exeDir);
        AppendUniqueExistingDir(dirs, JoinPath(exeDir, L"dlss"));
    }

    // 4. NVIDIA DriverStore built-in DLSS-RR binary (`ngx-builtins\nvngx_dlssd.dll`).
    if (!ngxCoreDir.empty()) {
        AppendUniqueExistingDir(dirs, JoinPath(ngxCoreDir, L"ngx-builtins"));
        AppendUniqueExistingDir(dirs, ngxCoreDir);
    }

    // 5. ProgramData NVIDIA NGX OTA models directory.
    wchar_t pdBuf[MAX_PATH * 2]{};
    const DWORD pdLen = GetEnvironmentVariableW(L"ProgramData", pdBuf, MAX_PATH * 2);
    if (pdLen > 0u && pdLen < MAX_PATH * 2) {
        AppendUniqueExistingDir(dirs, JoinPath(std::wstring(pdBuf, pdLen), L"NVIDIA\\NGX\\models\\dlssd"));
    }

    return dirs;
}

std::wstring FindDlssdDllPath(const std::vector<std::wstring>& searchDirs) {
    for (const auto& dir : searchDirs) {
        const std::wstring candidate = JoinPath(dir, L"nvngx_dlssd.dll");
        if (IsFilePath(candidate)) {
            return candidate;
        }
    }
    return {};
}

std::string ReadDllVersionString(const std::wstring& dllPath) {
    if (dllPath.empty() || !IsFilePath(dllPath)) return {};
    HMODULE verMod = LoadLibraryW(L"version.dll");
    if (!verMod) return {};

    auto pGetSize = reinterpret_cast<PFN_GetFileVersionInfoSizeW>(GetProcAddress(verMod, "GetFileVersionInfoSizeW"));
    auto pGetInfo = reinterpret_cast<PFN_GetFileVersionInfoW>(GetProcAddress(verMod, "GetFileVersionInfoW"));
    auto pQuery   = reinterpret_cast<PFN_VerQueryValueW>(GetProcAddress(verMod, "VerQueryValueW"));
    std::string result;
    if (pGetSize && pGetInfo && pQuery) {
        DWORD handle = 0u;
        const DWORD sz = pGetSize(dllPath.c_str(), &handle);
        if (sz > 0u) {
            std::vector<uint8_t> buf(sz);
            if (pGetInfo(dllPath.c_str(), 0u, sz, buf.data())) {
                VS_FIXEDFILEINFO* ffi = nullptr;
                UINT ffiLen = 0u;
                if (pQuery(buf.data(), L"\\", reinterpret_cast<LPVOID*>(&ffi), &ffiLen) &&
                    ffi && ffiLen >= sizeof(VS_FIXEDFILEINFO)) {
                    char vbuf[64]{};
                    std::snprintf(
                        vbuf, sizeof(vbuf), "%u.%u.%u.%u",
                        unsigned(HIWORD(ffi->dwFileVersionMS)),
                        unsigned(LOWORD(ffi->dwFileVersionMS)),
                        unsigned(HIWORD(ffi->dwFileVersionLS)),
                        unsigned(LOWORD(ffi->dwFileVersionLS)));
                    result = vbuf;
                }
            }
        }
    }
    FreeLibrary(verMod);
    return result;
}

const char* NgxResultName(NVSDK_NGX_Result r) noexcept {
    switch (r) {
    case NVSDK_NGX_Result_Success:                          return "Success";
    case NVSDK_NGX_Result_Fail:                             return "Fail";
    case NVSDK_NGX_Result_FAIL_FeatureNotSupported:         return "FeatureNotSupported";
    case NVSDK_NGX_Result_FAIL_PlatformError:               return "PlatformError";
    case NVSDK_NGX_Result_FAIL_FeatureAlreadyExists:        return "FeatureAlreadyExists";
    case NVSDK_NGX_Result_FAIL_FeatureNotFound:             return "FeatureNotFound";
    case NVSDK_NGX_Result_FAIL_InvalidParameter:            return "InvalidParameter";
    case NVSDK_NGX_Result_FAIL_ScratchBufferTooSmall:       return "ScratchBufferTooSmall";
    case NVSDK_NGX_Result_FAIL_NotInitialized:              return "NotInitialized";
    case NVSDK_NGX_Result_FAIL_UnsupportedInputFormat:      return "UnsupportedInputFormat";
    case NVSDK_NGX_Result_FAIL_RWFlagMissing:               return "RWFlagMissing";
    case NVSDK_NGX_Result_FAIL_MissingInput:                return "MissingInput";
    case NVSDK_NGX_Result_FAIL_UnableToInitializeFeature:   return "UnableToInitializeFeature";
    case NVSDK_NGX_Result_FAIL_OutOfDate:                   return "OutOfDate";
    case NVSDK_NGX_Result_FAIL_OutOfGPUMemory:              return "OutOfGPUMemory";
    case NVSDK_NGX_Result_FAIL_UnsupportedFormat:           return "UnsupportedFormat";
    case NVSDK_NGX_Result_FAIL_UnableToWriteToAppDataPath:  return "UnableToWriteToAppDataPath";
    case NVSDK_NGX_Result_FAIL_UnsupportedParameter:        return "UnsupportedParameter";
    case NVSDK_NGX_Result_FAIL_Denied:                      return "Denied";
    case NVSDK_NGX_Result_FAIL_NotImplemented:              return "NotImplemented";
    default:                                                return "Unknown";
    }
}

std::string FormatNgxError(const char* op, NVSDK_NGX_Result r) {
    char buf[192]{};
    std::snprintf(buf, sizeof(buf), "%s failed (%s, 0x%08X)", op, NgxResultName(r), static_cast<uint32_t>(r));
    return std::string(buf);
}

NVSDK_NGX_PerfQuality_Value MapPerfQuality(
    RtAiDenoiserQuality quality,
    uint32_t renderWidth,
    uint32_t renderHeight,
    uint32_t outputWidth,
    uint32_t outputHeight) noexcept {
    // When render size equals output size (1:1 native CS2 render), always use DLAA mode
    // so NGX never rejects mismatched scale factors for non-DLAA presets.
    if (renderWidth == outputWidth && renderHeight == outputHeight) {
        return NVSDK_NGX_PerfQuality_Value_DLAA;
    }
    switch (quality) {
    case RtAiDenoiserQuality::DlaaNative:       return NVSDK_NGX_PerfQuality_Value_DLAA;
    case RtAiDenoiserQuality::Quality:          return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    case RtAiDenoiserQuality::Balanced:         return NVSDK_NGX_PerfQuality_Value_Balanced;
    case RtAiDenoiserQuality::Performance:      return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    case RtAiDenoiserQuality::UltraPerformance: return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
    default:                                    return NVSDK_NGX_PerfQuality_Value_DLAA;
    }
}

NVSDK_NGX_PerfQuality_Value MapPerfQualityDirect(RtAiDenoiserQuality quality) noexcept {
    switch (quality) {
    case RtAiDenoiserQuality::DlaaNative:       return NVSDK_NGX_PerfQuality_Value_DLAA;
    case RtAiDenoiserQuality::Quality:          return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    case RtAiDenoiserQuality::Balanced:         return NVSDK_NGX_PerfQuality_Value_Balanced;
    case RtAiDenoiserQuality::Performance:      return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    case RtAiDenoiserQuality::UltraPerformance: return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
    default:                                    return NVSDK_NGX_PerfQuality_Value_DLAA;
    }
}

const char* PresetParamKeyForMode(NVSDK_NGX_PerfQuality_Value pq) noexcept {
    switch (pq) {
    case NVSDK_NGX_PerfQuality_Value_DLAA:             return NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA;
    case NVSDK_NGX_PerfQuality_Value_MaxQuality:       return NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality;
    case NVSDK_NGX_PerfQuality_Value_Balanced:         return NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced;
    case NVSDK_NGX_PerfQuality_Value_MaxPerf:          return NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance;
    case NVSDK_NGX_PerfQuality_Value_UltraPerformance: return NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance;
    case NVSDK_NGX_PerfQuality_Value_UltraQuality:     return NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraQuality;
    default:                                           return NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA;
    }
}

// Mirrors NVIDIA SDK v310.9.16 `NVSDK_NGX_Parameter_Populate_Unspecified_Defaults` for RR presets.
unsigned int MapRenderPresetValue(RtDlssRrPreset preset) noexcept {
    switch (preset) {
    case RtDlssRrPreset::PresetD: return static_cast<unsigned int>(NVSDK_NGX_RayReconstruction_Hint_Render_Preset_D);
    case RtDlssRrPreset::PresetE: return static_cast<unsigned int>(NVSDK_NGX_RayReconstruction_Hint_Render_Preset_E);
    case RtDlssRrPreset::PresetF: return static_cast<unsigned int>(NVSDK_NGX_RayReconstruction_Hint_Render_Preset_F);
    case RtDlssRrPreset::Default:
    default:
        return static_cast<unsigned int>(NVSDK_NGX_RayReconstruction_Hint_Render_Preset_Default);
    }
}

// ----------------------------------------------------------------------------
// Dynamic `_nvngx.dll` Symbol Table
// ----------------------------------------------------------------------------
struct NgxDynamicApi {
    HMODULE                                 module         = nullptr;
    std::wstring                            coreDir;
    std::wstring                            coreDllPath;
    PFN_Core_D3D12_Init_ProjectID           InitProjectID  = nullptr;
    PFN_Core_D3D12_Shutdown                 Shutdown       = nullptr;
    PFN_Core_D3D12_Shutdown1                Shutdown1      = nullptr;
    PFN_Core_D3D12_GetParameters            GetParams      = nullptr;
    PFN_Core_D3D12_GetCapabilityParameters  GetCapParams   = nullptr;
    PFN_Core_D3D12_AllocateParameters       AllocParams    = nullptr;
    PFN_Core_D3D12_DestroyParameters        DestroyParams  = nullptr;
    PFN_Core_D3D12_GetScratchBufferSize     GetScratchSize = nullptr;
    PFN_Core_D3D12_CreateFeature            CreateFeature  = nullptr;
    PFN_Core_D3D12_EvaluateFeature          EvalFeature    = nullptr;
    PFN_Core_D3D12_ReleaseFeature           ReleaseFeature = nullptr;
    PFN_Core_D3D12_GetFeatureRequirements   GetFeatureReqs = nullptr;

    bool IsLoaded() const noexcept {
        return module != nullptr &&
               InitProjectID != nullptr &&
               (Shutdown1 != nullptr || Shutdown != nullptr) &&
               (GetCapParams != nullptr || GetParams != nullptr) &&
               CreateFeature != nullptr &&
               EvalFeature != nullptr &&
               ReleaseFeature != nullptr;
    }

    bool Load(const LUID* optionalLuid, std::string& outError) {
        if (IsLoaded()) return true;

        std::wstring dir;
        std::wstring dllPath;
        if (!LocateNgxCoreDll(optionalLuid, dir, dllPath)) {
            outError = "NVIDIA NGX runtime (_nvngx.dll) not found (install/update NVIDIA driver)";
            return false;
        }

        module = LoadLibraryW(dllPath.c_str());
        if (!module) {
            char buf[256]{};
            std::snprintf(buf, sizeof(buf), "LoadLibraryW(_nvngx.dll) failed (Win32 error %lu)", GetLastError());
            outError = buf;
            return false;
        }

        coreDir     = std::move(dir);
        coreDllPath = std::move(dllPath);

        InitProjectID  = reinterpret_cast<PFN_Core_D3D12_Init_ProjectID>(GetProcAddress(module, "NVSDK_NGX_D3D12_Init_ProjectID"));
        Shutdown       = reinterpret_cast<PFN_Core_D3D12_Shutdown>(GetProcAddress(module, "NVSDK_NGX_D3D12_Shutdown"));
        Shutdown1      = reinterpret_cast<PFN_Core_D3D12_Shutdown1>(GetProcAddress(module, "NVSDK_NGX_D3D12_Shutdown1"));
        GetParams      = reinterpret_cast<PFN_Core_D3D12_GetParameters>(GetProcAddress(module, "NVSDK_NGX_D3D12_GetParameters"));
        GetCapParams   = reinterpret_cast<PFN_Core_D3D12_GetCapabilityParameters>(GetProcAddress(module, "NVSDK_NGX_D3D12_GetCapabilityParameters"));
        AllocParams    = reinterpret_cast<PFN_Core_D3D12_AllocateParameters>(GetProcAddress(module, "NVSDK_NGX_D3D12_AllocateParameters"));
        DestroyParams  = reinterpret_cast<PFN_Core_D3D12_DestroyParameters>(GetProcAddress(module, "NVSDK_NGX_D3D12_DestroyParameters"));
        GetScratchSize = reinterpret_cast<PFN_Core_D3D12_GetScratchBufferSize>(GetProcAddress(module, "NVSDK_NGX_D3D12_GetScratchBufferSize"));
        CreateFeature  = reinterpret_cast<PFN_Core_D3D12_CreateFeature>(GetProcAddress(module, "NVSDK_NGX_D3D12_CreateFeature"));
        EvalFeature    = reinterpret_cast<PFN_Core_D3D12_EvaluateFeature>(GetProcAddress(module, "NVSDK_NGX_D3D12_EvaluateFeature"));
        ReleaseFeature = reinterpret_cast<PFN_Core_D3D12_ReleaseFeature>(GetProcAddress(module, "NVSDK_NGX_D3D12_ReleaseFeature"));
        GetFeatureReqs = reinterpret_cast<PFN_Core_D3D12_GetFeatureRequirements>(GetProcAddress(module, "NVSDK_NGX_D3D12_GetFeatureRequirements"));

        if (!IsLoaded()) {
            Unload();
            outError = "NVIDIA NGX runtime (_nvngx.dll) missing required D3D12 exports (update NVIDIA driver)";
            return false;
        }
        return true;
    }

    void Unload() noexcept {
        if (module) {
            FreeLibrary(module);
            module = nullptr;
        }
        coreDir.clear();
        coreDllPath.clear();
        InitProjectID  = nullptr;
        Shutdown       = nullptr;
        Shutdown1      = nullptr;
        GetParams      = nullptr;
        GetCapParams   = nullptr;
        AllocParams    = nullptr;
        DestroyParams  = nullptr;
        GetScratchSize = nullptr;
        CreateFeature  = nullptr;
        EvalFeature    = nullptr;
        ReleaseFeature = nullptr;
        GetFeatureReqs = nullptr;
    }
};

} // namespace

// ============================================================================
// RtDlssRrBackend::Impl
// ============================================================================
struct RtDlssRrBackend::Impl {
    mutable std::recursive_mutex mutex;

    ComPtr<ID3D12Device5>        device;
    ComPtr<ID3D12CommandQueue>   cmdQueue;
    ComPtr<ID3D12Fence>          drainFence;
    HANDLE                       drainEvent = nullptr;
    UINT64                       drainValue = 0u;

    NgxDynamicApi                api;
    bool                         ngxInited              = false;
    bool                         ownsCapParams          = false;
    bool                         ownsEvalParams         = false;
    NVSDK_NGX_Parameter*         capParams              = nullptr;
    NVSDK_NGX_Parameter*         evalParams             = nullptr;
    NVSDK_NGX_Handle*            featureHandle          = nullptr;

    RtGpuDenoiserCaps            gpuCaps{};
    RtAiDenoiserBackendStatus    status{};
    RtDlssRrPreset               preset                 = RtDlssRrPreset::Default;

    std::wstring                 appDataDir;
    std::wstring                 dlssdDllPath;
    std::vector<std::wstring>    searchDirs;

    // Active feature creation state (for exact change detection)
    uint32_t                     createdRenderW         = 0u;
    uint32_t                     createdRenderH         = 0u;
    uint32_t                     createdOutputW         = 0u;
    uint32_t                     createdOutputH         = 0u;
    NVSDK_NGX_PerfQuality_Value  createdPerfQuality     = NVSDK_NGX_PerfQuality_Value_DLAA;
    bool                         createdReversedDepth   = true;
    bool                         createdDepthIsLinear   = false;
    bool                         createdPackedRoughness = true;
    RtDlssRrPreset               createdPreset          = RtDlssRrPreset::Default;

    bool                         pendingReset           = true;
    bool                         hasEvaluatedOnce       = false;
    bool                         evalRecordedSinceDrain = false;

    Impl() {
        status.id = RtAiDenoiserBackendId::DlssRayReconstruction;
        status.backendName = "NVIDIA DLSS Ray Reconstruction";
    }

    ~Impl() {
        Shutdown();
    }

    void WaitQueueIdleLocked() noexcept {
        if (!cmdQueue || !drainFence || !drainEvent || !evalRecordedSinceDrain) return;
        ++drainValue;
        if (SUCCEEDED(cmdQueue->Signal(drainFence.Get(), drainValue))) {
            if (drainFence->GetCompletedValue() < drainValue) {
                if (SUCCEEDED(drainFence->SetEventOnCompletion(drainValue, drainEvent))) {
                    WaitForSingleObject(drainEvent, 5000u);
                }
            }
        }
        evalRecordedSinceDrain = false;
    }

    void RefreshVramStatsLocked() noexcept {
        if (!capParams) return;
        void* cbPtr = nullptr;
        if (NVSDK_NGX_FAILED(capParams->Get(NVSDK_NGX_Parameter_DLSSDGetStatsCallback, &cbPtr)) || !cbPtr) {
            return;
        }
        auto cb = reinterpret_cast<PFN_NVSDK_NGX_DLSS_GetStatsCallback>(cbPtr);
        if (NVSDK_NGX_SUCCEED(cb(capParams))) {
            unsigned long long bytes = 0ull;
            if (NVSDK_NGX_SUCCEED(capParams->Get(NVSDK_NGX_Parameter_SizeInBytes, &bytes))) {
                status.vramBytes = static_cast<uint64_t>(bytes);
            }
        }
    }

    void ReleaseFeatureLocked() noexcept {
        if (featureHandle) {
            WaitQueueIdleLocked();
            if (evalParams) {
                evalParams->Set(NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
            }
            if (capParams) {
                capParams->Set(NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
            }
            if (api.ReleaseFeature) {
                api.ReleaseFeature(featureHandle);
            }
            featureHandle = nullptr;
        }
        createdRenderW   = 0u;
        createdRenderH   = 0u;
        createdOutputW   = 0u;
        createdOutputH   = 0u;
        pendingReset     = true;
        hasEvaluatedOnce = false;
        status.featureReady = false;
        status.active       = false;
        status.activeWidth  = 0u;
        status.activeHeight = 0u;
        RefreshVramStatsLocked();
    }

    bool EnsureFeatureInternalLocked(
        ID3D12GraphicsCommandList4* cmdList,
        uint32_t renderWidth,
        uint32_t renderHeight,
        uint32_t outputWidth,
        uint32_t outputHeight,
        RtAiDenoiserQuality quality,
        bool reversedDepth,
        bool depthIsLinear,
        bool packedRoughness,
        std::string& outError) {
        if (!ngxInited || !api.IsLoaded() || !evalParams) {
            outError = status.unavailableReason.empty()
                ? "DLSS-RR backend is not initialized"
                : status.unavailableReason;
            return false;
        }
        if (!cmdList) {
            outError = "DLSS-RR EnsureFeature requires an open ID3D12GraphicsCommandList";
            return false;
        }

        if (outputWidth == 0u) outputWidth = renderWidth;
        if (outputHeight == 0u) outputHeight = renderHeight;

        if (renderWidth < kMinRenderDim || renderHeight < kMinRenderDim ||
            outputWidth < kMinOutputW || outputHeight < kMinOutputH) {
            outError = "DLSS-RR requires minimum resolution 64x32";
            return false;
        }

        const NVSDK_NGX_PerfQuality_Value pq =
            MapPerfQuality(quality, renderWidth, renderHeight, outputWidth, outputHeight);

        if (featureHandle &&
            createdRenderW == renderWidth &&
            createdRenderH == renderHeight &&
            createdOutputW == outputWidth &&
            createdOutputH == outputHeight &&
            createdPerfQuality == pq &&
            createdReversedDepth == reversedDepth &&
            createdDepthIsLinear == depthIsLinear &&
            createdPackedRoughness == packedRoughness &&
            createdPreset == preset) {
            return true;
        }

        ReleaseFeatureLocked();

        evalParams->Reset();

        // Note: DLSS-RR Integration Guide section 3.7 notes AutoExposure is currently ignored by
        // nvngx_dlssd v310.9.16 (verified bit-exact & 0 D3D12 errors on RTX 5070), kept set
        // alongside IsHDR for OTA/future-model consistency when no ExposureTexture is bound.
        int createFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
                          NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                          NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
        if (!depthIsLinear && reversedDepth) {
            createFlags |= NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
        }

        evalParams->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
        evalParams->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
        evalParams->Set(NVSDK_NGX_Parameter_Width, renderWidth);
        evalParams->Set(NVSDK_NGX_Parameter_Height, renderHeight);
        evalParams->Set(NVSDK_NGX_Parameter_OutWidth, outputWidth);
        evalParams->Set(NVSDK_NGX_Parameter_OutHeight, outputHeight);
        evalParams->Set(NVSDK_NGX_Parameter_PerfQualityValue, static_cast<int>(pq));
        evalParams->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, createFlags);
        evalParams->Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 0);
        evalParams->Set(NVSDK_NGX_Parameter_DLSS_Denoise_Mode, static_cast<int>(NVSDK_NGX_DLSS_Denoise_Mode_DLUnified));
        evalParams->Set(
            NVSDK_NGX_Parameter_DLSS_Roughness_Mode,
            static_cast<unsigned int>(packedRoughness
                ? NVSDK_NGX_DLSS_Roughness_Mode_Packed
                : NVSDK_NGX_DLSS_Roughness_Mode_Unpacked));
        evalParams->Set(
            NVSDK_NGX_Parameter_Use_HW_Depth,
            static_cast<unsigned int>(depthIsLinear
                ? NVSDK_NGX_DLSS_Depth_Type_Linear
                : NVSDK_NGX_DLSS_Depth_Type_HW));
        evalParams->Set(NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);

        // Apply Transformer render preset hint for the active quality mode.
        evalParams->Set(PresetParamKeyForMode(pq), MapRenderPresetValue(preset));

        NVSDK_NGX_Handle* newHandle = nullptr;
        const NVSDK_NGX_Result r = api.CreateFeature(
            cmdList, NVSDK_NGX_Feature_RayReconstruction, evalParams, &newHandle);
        if (NVSDK_NGX_FAILED(r) || !newHandle) {
            outError = FormatNgxError("NVSDK_NGX_D3D12_CreateFeature(RayReconstruction)", r);
            status.unavailableReason = outError;
            status.featureReady = false;
            LogDiag(outError);
            return false;
        }

        featureHandle          = newHandle;
        createdRenderW         = renderWidth;
        createdRenderH         = renderHeight;
        createdOutputW         = outputWidth;
        createdOutputH         = outputHeight;
        createdPerfQuality     = pq;
        createdReversedDepth   = reversedDepth;
        createdDepthIsLinear   = depthIsLinear;
        createdPackedRoughness = packedRoughness;
        createdPreset          = preset;
        pendingReset           = true;
        hasEvaluatedOnce       = false;

        status.featureReady      = true;
        status.activeWidth       = outputWidth;
        status.activeHeight      = outputHeight;
        status.unavailableReason.clear();
        RefreshVramStatsLocked();

        char msg[256]{};
        std::snprintf(
            msg, sizeof(msg),
            "Created DLSS-RR feature: %ux%u -> %ux%u (pq=%d depth=%s revZ=%d rough=%s vram=%.1f MiB)",
            renderWidth, renderHeight, outputWidth, outputHeight, static_cast<int>(pq),
            depthIsLinear ? "Linear" : "HW", reversedDepth ? 1 : 0,
            packedRoughness ? "Packed" : "Unpacked",
            static_cast<double>(status.vramBytes) / (1024.0 * 1024.0));
        LogDiag(msg);
        return true;
    }

    void Shutdown() noexcept {
        std::lock_guard<std::recursive_mutex> lock(mutex);

        ReleaseFeatureLocked();

        if (evalParams) {
            if (ownsEvalParams && api.DestroyParams) {
                api.DestroyParams(evalParams);
            }
            evalParams = nullptr;
            ownsEvalParams = false;
        }
        if (capParams) {
            if (ownsCapParams && api.DestroyParams) {
                api.DestroyParams(capParams);
            }
            capParams = nullptr;
            ownsCapParams = false;
        }

        if (ngxInited && api.IsLoaded()) {
            unsigned int devicesLeft = 0u;
            if (api.Shutdown1) {
                api.Shutdown1(device.Get(), devicesLeft);
            } else if (api.Shutdown) {
                api.Shutdown();
            }
            ngxInited = false;
        }

        api.Unload();

        if (drainEvent) {
            CloseHandle(drainEvent);
            drainEvent = nullptr;
        }
        drainFence.Reset();
        cmdQueue.Reset();
        device.Reset();

        status.initialized        = false;
        status.featureReady       = false;
        status.active             = false;
        status.lastFrameSucceeded = false;
        status.activeWidth        = 0u;
        status.activeHeight       = 0u;
        status.vramBytes          = 0u;
    }
};

// ============================================================================
// RtDlssRrBackend Public Methods
// ============================================================================
RtDlssRrBackend::RtDlssRrBackend()
    : m_impl(std::make_unique<Impl>()) {}

RtDlssRrBackend::~RtDlssRrBackend() = default;

std::unique_ptr<IRtAiDenoiserBackend> RtDlssRrBackend::Create() {
    return std::make_unique<RtDlssRrBackend>();
}

bool RtDlssRrBackend::IsAutoEligible(const RtGpuDenoiserCaps& gpuCaps) noexcept {
    return gpuCaps.vendor == RtGpuVendor::Nvidia && gpuCaps.autoEligibleDlssRr;
}

bool RtDlssRrBackend::IsManualEligible(const RtGpuDenoiserCaps& gpuCaps) noexcept {
    return gpuCaps.vendor == RtGpuVendor::Nvidia && gpuCaps.manualEligibleDlssRr;
}

RtAiDenoiserBackendId RtDlssRrBackend::Id() const noexcept {
    return RtAiDenoiserBackendId::DlssRayReconstruction;
}

const char* RtDlssRrBackend::Name() const noexcept {
    return "NVIDIA DLSS Ray Reconstruction";
}

bool RtDlssRrBackend::OutputsCombinedHdr() const noexcept {
    return true;
}

RtAiDenoiserBackendStatus RtDlssRrBackend::Probe(
    ID3D12Device* device,
    const RtGpuDenoiserCaps& gpuCaps,
    const wchar_t* searchDir) {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);

    RtAiDenoiserBackendStatus st{};
    st.id          = RtAiDenoiserBackendId::DlssRayReconstruction;
    st.backendName = "NVIDIA DLSS Ray Reconstruction";

    // Strict hardware gate FIRST: never touch NGX or LoadLibrary on non-NVIDIA / non-RTX adapters.
    if (gpuCaps.vendor != RtGpuVendor::Nvidia) {
        st.hardwareSupported = false;
        st.unavailableReason = "Requires NVIDIA RTX GPU (detected " +
            (gpuCaps.adapterName.empty() ? std::string("non-NVIDIA adapter") : gpuCaps.adapterName) + ")";
        return st;
    }

    if (!gpuCaps.manualEligibleDlssRr) {
        st.hardwareSupported = false;
        st.unavailableReason = "Requires NVIDIA RTX GPU with Tensor Cores (RTX 30+ Auto, RTX 20+ manual; detected " +
            (gpuCaps.adapterName.empty() ? std::string(RtGpuArchTierName(gpuCaps.archTier)) : gpuCaps.adapterName) + ")";
        return st;
    }

    st.hardwareSupported = true;

    LUID luid{};
    const LUID* luidPtr = nullptr;
    if (device) {
        luid = device->GetAdapterLuid();
        luidPtr = &luid;
    }

    std::wstring coreDir;
    std::wstring coreDll;
    if (!LocateNgxCoreDll(luidPtr, coreDir, coreDll)) {
        st.dllPresent = false;
        st.unavailableReason = "NVIDIA NGX runtime (_nvngx.dll) not found (install/update NVIDIA driver)";
        return st;
    }

    const std::vector<std::wstring> searchDirs = BuildDlssdSearchDirs(searchDir, coreDir);
    const std::wstring dlssdPath = FindDlssdDllPath(searchDirs);
    if (dlssdPath.empty()) {
        st.dllPresent = false;
        st.unavailableReason = "nvngx_dlssd.dll not found";
        return st;
    }

    st.dllPresent = true;
    st.dllPath    = WideToUtf8(dlssdPath);
    const std::string ver = ReadDllVersionString(dlssdPath);
    st.sdkVersion = ver.empty() ? "DLSS-RR (NGX)" : ("DLSS-RR " + ver + " (NGX)");

    // Preserve live runtime flags if already initialized on this device.
    if (m_impl->ngxInited && (!device || m_impl->device.Get() == device)) {
        st.initialized        = true;
        st.featureReady       = m_impl->status.featureReady;
        st.active             = m_impl->status.active;
        st.lastFrameSucceeded = m_impl->status.lastFrameSucceeded;
        st.activeWidth        = m_impl->status.activeWidth;
        st.activeHeight       = m_impl->status.activeHeight;
        st.vramBytes          = m_impl->status.vramBytes;
        st.unavailableReason  = m_impl->status.unavailableReason;
    }

    return st;
}

bool RtDlssRrBackend::Initialize(
    ID3D12Device5* device,
    ID3D12CommandQueue* cmdQueue,
    const RtGpuDenoiserCaps& gpuCaps,
    const wchar_t* searchDir,
    std::string& outError) {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);

    outError.clear();
    m_impl->Shutdown();

    m_impl->gpuCaps            = gpuCaps;
    m_impl->status             = RtAiDenoiserBackendStatus{};
    m_impl->status.id          = RtAiDenoiserBackendId::DlssRayReconstruction;
    m_impl->status.backendName = "NVIDIA DLSS Ray Reconstruction";

    if (!device) {
        outError = "DLSS-RR Initialize requires a valid ID3D12Device5";
        m_impl->status.unavailableReason = outError;
        return false;
    }

    // Strict hardware gate: zero LoadLibrary calls on AMD/Intel/WARP or non-RTX GPUs.
    if (gpuCaps.vendor != RtGpuVendor::Nvidia) {
        outError = "Requires NVIDIA RTX GPU (detected " +
            (gpuCaps.adapterName.empty() ? std::string("non-NVIDIA adapter") : gpuCaps.adapterName) + ")";
        m_impl->status.hardwareSupported = false;
        m_impl->status.unavailableReason = outError;
        return false;
    }

    if (!gpuCaps.manualEligibleDlssRr) {
        outError = "Requires NVIDIA RTX GPU with Tensor Cores (RTX 30+ Auto, RTX 20+ manual)";
        m_impl->status.hardwareSupported = false;
        m_impl->status.unavailableReason = outError;
        return false;
    }

    m_impl->status.hardwareSupported = true;

    const LUID luid = device->GetAdapterLuid();
    if (!m_impl->api.Load(&luid, outError)) {
        m_impl->status.dllPresent        = false;
        m_impl->status.unavailableReason = outError;
        return false;
    }

    m_impl->searchDirs   = BuildDlssdSearchDirs(searchDir, m_impl->api.coreDir);
    m_impl->dlssdDllPath = FindDlssdDllPath(m_impl->searchDirs);
    if (m_impl->dlssdDllPath.empty()) {
        outError = "nvngx_dlssd.dll not found";
        m_impl->status.dllPresent        = false;
        m_impl->status.unavailableReason = outError;
        m_impl->api.Unload();
        return false;
    }

    m_impl->status.dllPresent = true;
    m_impl->status.dllPath    = WideToUtf8(m_impl->dlssdDllPath);
    const std::string ver     = ReadDllVersionString(m_impl->dlssdDllPath);
    m_impl->status.sdkVersion = ver.empty() ? "DLSS-RR (NGX)" : ("DLSS-RR " + ver + " (NGX)");

    m_impl->appDataDir = ResolveWritableNgxAppDataDir();

    std::vector<const wchar_t*> rawPaths;
    rawPaths.reserve(m_impl->searchDirs.size());
    for (const auto& d : m_impl->searchDirs) {
        rawPaths.push_back(d.c_str());
    }

    LocalFeatureCommonInfoInternal internalInfo{};
    NVSDK_NGX_FeatureCommonInfo commonInfo{};
    commonInfo.PathListInfo.Path                  = rawPaths.empty() ? nullptr : rawPaths.data();
    commonInfo.PathListInfo.Length                = static_cast<unsigned int>(rawPaths.size());
    commonInfo.InternalData                       = reinterpret_cast<NVSDK_NGX_FeatureCommonInfo_Internal*>(&internalInfo);
    commonInfo.LoggingInfo.LoggingCallback        = &NgxAppLogCallback;
    commonInfo.LoggingInfo.MinimumLoggingLevel    = NVSDK_NGX_LOGGING_LEVEL_ON;
    commonInfo.LoggingInfo.DisableOtherLoggingSinks = true;

    const NVSDK_NGX_Result rInit = m_impl->api.InitProjectID(
        kSourceMvmNgxProjectId,
        NVSDK_NGX_ENGINE_TYPE_CUSTOM,
        kSourceMvmNgxEngineVersion,
        m_impl->appDataDir.c_str(),
        device,
        NVSDK_NGX_Version_API,
        &commonInfo);
    if (NVSDK_NGX_FAILED(rInit)) {
        outError = FormatNgxError("NVSDK_NGX_D3D12_Init_ProjectID", rInit);
        m_impl->status.unavailableReason = outError;
        m_impl->api.Unload();
        LogDiag(outError);
        return false;
    }

    m_impl->device    = device;
    m_impl->cmdQueue  = cmdQueue;
    m_impl->ngxInited = true;

    // Create private safety fence for guaranteed GPU idle prior to feature teardown/resize.
    if (cmdQueue) {
        if (SUCCEEDED(device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_impl->drainFence)))) {
            m_impl->drainEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        }
    }

    // Acquire capability parameters (with legacy fallback if older driver returns OutOfDate).
    NVSDK_NGX_Result rCap = NVSDK_NGX_Result_Fail;
    if (m_impl->api.GetCapParams) {
        rCap = m_impl->api.GetCapParams(&m_impl->capParams);
        if (NVSDK_NGX_SUCCEED(rCap) && m_impl->capParams) {
            m_impl->ownsCapParams = true;
        }
    }
    if ((NVSDK_NGX_FAILED(rCap) || !m_impl->capParams) && m_impl->api.GetParams) {
        rCap = m_impl->api.GetParams(&m_impl->capParams);
        m_impl->ownsCapParams = false;
    }
    if (NVSDK_NGX_FAILED(rCap) || !m_impl->capParams) {
        outError = FormatNgxError("NVSDK_NGX_D3D12_GetCapabilityParameters", rCap);
        m_impl->Shutdown();
        m_impl->status.unavailableReason = outError;
        LogDiag(outError);
        return false;
    }

    // Verify DLSS Ray Reconstruction driver & feature readiness.
    int needsUpdatedDriver = 0;
    if (NVSDK_NGX_SUCCEED(m_impl->capParams->Get(
            NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &needsUpdatedDriver)) &&
        needsUpdatedDriver != 0) {
        unsigned int minMajor = 0u, minMinor = 0u;
        m_impl->capParams->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMajor, &minMajor);
        m_impl->capParams->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMinor, &minMinor);
        char buf[160]{};
        if (minMajor > 0u) {
            std::snprintf(buf, sizeof(buf), "NVIDIA driver update required for DLSS-RR (min %u.%u)", minMajor, minMinor);
        } else {
            std::snprintf(buf, sizeof(buf), "NVIDIA driver update required for DLSS-RR");
        }
        outError = buf;
        m_impl->Shutdown();
        m_impl->status.unavailableReason = outError;
        LogDiag(outError);
        return false;
    }

    int rrAvailable = 0;
    const NVSDK_NGX_Result rAvail = m_impl->capParams->Get(
        NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &rrAvailable);
    if (NVSDK_NGX_FAILED(rAvail) || rrAvailable == 0) {
        outError = "DLSS Ray Reconstruction not supported on this adapter/driver";
        m_impl->Shutdown();
        m_impl->status.unavailableReason = outError;
        LogDiag(outError);
        return false;
    }

    int rrInitResult = 0;
    const NVSDK_NGX_Result rFeatRes = m_impl->capParams->Get(
        NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, &rrInitResult);
    if (NVSDK_NGX_SUCCEED(rFeatRes) && rrInitResult != 0 &&
        NVSDK_NGX_FAILED(static_cast<NVSDK_NGX_Result>(rrInitResult))) {
        outError = FormatNgxError(
            "SuperSamplingDenoising.FeatureInitResult",
            static_cast<NVSDK_NGX_Result>(rrInitResult));
        m_impl->Shutdown();
        m_impl->status.unavailableReason = outError;
        LogDiag(outError);
        return false;
    }

    // Allocate dedicated parameter map for CreateFeature / EvaluateFeature.
    if (m_impl->api.AllocParams &&
        NVSDK_NGX_SUCCEED(m_impl->api.AllocParams(&m_impl->evalParams)) &&
        m_impl->evalParams) {
        m_impl->ownsEvalParams = true;
    } else {
        m_impl->evalParams     = m_impl->capParams;
        m_impl->ownsEvalParams = false;
    }

    m_impl->status.initialized = true;
    m_impl->status.unavailableReason.clear();
    LogDiag("Initialized Direct NGX DLSS-RR (" + m_impl->status.sdkVersion + ") from " + m_impl->status.dllPath);
    return true;
}

bool RtDlssRrBackend::EnsureFeature(
    ID3D12GraphicsCommandList4* cmdList,
    uint32_t renderWidth,
    uint32_t renderHeight,
    uint32_t outputWidth,
    uint32_t outputHeight,
    RtAiDenoiserQuality quality,
    bool reversedDepth,
    uint32_t /*signalMask*/,
    std::string& outError) {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    outError.clear();
    return m_impl->EnsureFeatureInternalLocked(
        cmdList,
        renderWidth,
        renderHeight,
        outputWidth,
        outputHeight,
        quality,
        reversedDepth,
        m_impl->createdDepthIsLinear,
        m_impl->createdPackedRoughness,
        outError);
}

bool RtDlssRrBackend::Evaluate(
    ID3D12GraphicsCommandList4* cmdList,
    const RtAiDenoiserInputs& inputs,
    std::string& outError) {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    outError.clear();

    // RAII guard: unconditionally restore caller's unified shader-visible descriptor heap
    // on EVERY exit path (DLSS Programming Guide §5.2.5 / §5.4).
    struct HeapRestoreGuard {
        ID3D12GraphicsCommandList4* cmd;
        ID3D12DescriptorHeap*       heap;
        ~HeapRestoreGuard() {
            if (cmd && heap) {
                ID3D12DescriptorHeap* heaps[1] = { heap };
                cmd->SetDescriptorHeaps(1u, heaps);
            }
        }
    } heapGuard{ cmdList, inputs.restoreDescriptorHeap };

    if (!m_impl->ngxInited || !m_impl->api.IsLoaded() || !m_impl->evalParams) {
        outError = m_impl->status.unavailableReason.empty()
            ? "DLSS-RR backend is not initialized"
            : m_impl->status.unavailableReason;
        m_impl->status.lastFrameSucceeded = false;
        m_impl->status.active = false;
        return false;
    }

    if (!cmdList) {
        outError = "DLSS-RR Evaluate requires a valid ID3D12GraphicsCommandList4";
        m_impl->status.lastFrameSucceeded = false;
        return false;
    }

    const uint32_t renderW = inputs.width;
    const uint32_t renderH = inputs.height;
    const uint32_t outputW = (inputs.outputWidth > 0u) ? inputs.outputWidth : renderW;
    const uint32_t outputH = (inputs.outputHeight > 0u) ? inputs.outputHeight : renderH;

    // Resolve depth & roughness modes safely from provided buffers.
    const bool useLinearDepth =
        inputs.depthIsLinear || (inputs.packedDepth == nullptr && inputs.packedLinearDepth != nullptr);
    ID3D12Resource* depthRes = useLinearDepth ? inputs.packedLinearDepth : inputs.packedDepth;

    // Prefer packed normals+roughness (RGBA16F .xyz normal, .w roughness); fall back to unpacked if needed.
    const bool usePackedRoughness = (inputs.packedNormalsRoughness != nullptr);
    ID3D12Resource* mvRes = inputs.packedMotionVectorsPx ? inputs.packedMotionVectorsPx : inputs.gbufMotionVec;

    // Validate all required buffers before invoking NGX.
    if (!inputs.packedNoisyColor || !inputs.outLitOpaqueHdr ||
        !inputs.packedDiffuseAlbedo || !inputs.packedSpecularAlbedo ||
        !inputs.packedNormalsRoughness || !depthRes || !mvRes) {
        outError = "DLSS-RR Evaluate missing required input/output resource(s)";
        m_impl->status.lastFrameSucceeded = false;
        return false;
    }

    // Lazily create or recreate feature if resolution, quality, depth mode, or preset changed.
    if (!m_impl->EnsureFeatureInternalLocked(
            cmdList,
            renderW, renderH, outputW, outputH,
            inputs.quality,
            inputs.reversedDepth,
            useLinearDepth,
            usePackedRoughness,
            outError)) {
        m_impl->status.lastFrameSucceeded = false;
        m_impl->status.active = false;
        return false;
    }

    // Resolve row-major camera matrices (required by DLSS-RR when specular hit distance is supplied).
    RtFloat4x4 w2v = inputs.worldToView;
    RtFloat4x4 v2c = inputs.viewToClip;
    if (!inputs.hasExplicitCameraMatrices) {
        BuildAiDenoiserCameraMatrices(inputs.frameParams, w2v, v2c);
    }

    // Resolve motion vector scale:
    //   - `packedMotionVectorsPx` is already in render-pixel units (`mvScale = 1.0f`).
    //   - Fallback raw `gbufMotionVec` is in UV units (`prevUv - currUv`) -> scale by `(renderW, renderH)`.
    float mvScaleX = (inputs.mvScaleX == 0.0f) ? 1.0f : inputs.mvScaleX;
    float mvScaleY = (inputs.mvScaleY == 0.0f) ? 1.0f : inputs.mvScaleY;
    if (inputs.packedMotionVectorsPx == nullptr && inputs.gbufMotionVec != nullptr &&
        std::fabs(mvScaleX) <= 1.01f && std::fabs(mvScaleY) <= 1.01f) {
        mvScaleX *= static_cast<float>(renderW);
        mvScaleY *= static_cast<float>(renderH);
    }

    const float preExposure = (std::isfinite(inputs.preExposure) && inputs.preExposure > 1e-6f)
        ? inputs.preExposure
        : 1.0f;
    const float frameDtMs = (std::isfinite(inputs.frameTimeDeltaMs) && inputs.frameTimeDeltaMs > 0.0f)
        ? inputs.frameTimeDeltaMs
        : 16.6667f;

    const bool doReset =
        inputs.resetHistory || m_impl->pendingReset || !m_impl->hasEvaluatedOnce ||
        inputs.isExtraPass || inputs.passOrdinal > 0u;

    NVSDK_NGX_Parameter* p = m_impl->evalParams;

    // Bind mandatory inputs/outputs
    p->Set(NVSDK_NGX_Parameter_Color, inputs.packedNoisyColor);
    p->Set(NVSDK_NGX_Parameter_Output, inputs.outLitOpaqueHdr);
    p->Set(NVSDK_NGX_Parameter_Depth, depthRes);
    p->Set(NVSDK_NGX_Parameter_MotionVectors, mvRes);
    p->Set(NVSDK_NGX_Parameter_DiffuseAlbedo, inputs.packedDiffuseAlbedo);
    p->Set(NVSDK_NGX_Parameter_SpecularAlbedo, inputs.packedSpecularAlbedo);
    p->Set(NVSDK_NGX_Parameter_GBuffer_Normals, inputs.packedNormalsRoughness);
    p->Set(NVSDK_NGX_Parameter_GBuffer_Roughness,
           usePackedRoughness ? static_cast<ID3D12Resource*>(nullptr) : inputs.packedRoughness);

    // Optional reflection & ray hit distance guides (always explicitly set/clear to prevent stale pointers).
    // Per DLSS-RR Integration Guide §3.4.8/§3.4.9, SpecularHitDistance + WorldToView/ViewToClip and
    // MotionVectorsReflection are mutually exclusive: prefer SpecularHitDistance + camera matrices whenever
    // provided so UV-space virtual MVs (e.g. RtReflections::SpecVirtualMv) can never override reflection reprojection.
    ID3D12Resource* const specMvecRes = (inputs.packedSpecHitDist != nullptr) ? nullptr : inputs.specVirtualMv;
    p->Set(NVSDK_NGX_Parameter_DLSSD_SpecularHitDistance, inputs.packedSpecHitDist);
    p->Set(NVSDK_NGX_Parameter_DLSSD_DiffuseHitDistance, inputs.packedDiffHitDist);
    p->Set(NVSDK_NGX_Parameter_GBuffer_SpecularMvec, specMvecRes);
    p->Set(NVSDK_NGX_Parameter_MotionVectorsReflection, specMvecRes);
    p->Set(NVSDK_NGX_Parameter_DLSS_WORLD_TO_VIEW_MATRIX, static_cast<void*>(w2v.m));
    p->Set(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, static_cast<void*>(v2c.m));

    // Clear unused optional overlay/mask slots so no stale handles ever persist across calls.
    p->Set(NVSDK_NGX_Parameter_ExposureTexture, static_cast<ID3D12Resource*>(nullptr));
    p->Set(NVSDK_NGX_Parameter_TransparencyMask, static_cast<ID3D12Resource*>(nullptr));
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_Mask, static_cast<ID3D12Resource*>(nullptr));
    p->Set(NVSDK_NGX_Parameter_DLSS_DisocclusionMask, static_cast<ID3D12Resource*>(nullptr));
    p->Set(NVSDK_NGX_Parameter_DLSSD_ResponsivityMask, static_cast<ID3D12Resource*>(nullptr));

    // Subrect dimensions & base offsets (full-frame [0, 0, renderW, renderH])
    p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, renderW);
    p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, renderH);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_DiffuseAlbedo_Subrect_Base_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_DiffuseAlbedo_Subrect_Base_Y, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_SpecularAlbedo_Subrect_Base_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_SpecularAlbedo_Subrect_Base_Y, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_Normals_Subrect_Base_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_Normals_Subrect_Base_Y, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_Roughness_Subrect_Base_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Input_Roughness_Subrect_Base_Y, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSSD_SpecularHitDistance_Subrect_Base_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSSD_SpecularHitDistance_Subrect_Base_Y, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSSD_DiffuseHitDistance_Subrect_Base_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSSD_DiffuseHitDistance_Subrect_Base_Y, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, 0u);
    p->Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y, 0u);

    // Temporal & camera scalars
    p->Set(NVSDK_NGX_Parameter_Jitter_Offset_X, inputs.jitterOffsetX);
    p->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, inputs.jitterOffsetY);
    p->Set(NVSDK_NGX_Parameter_MV_Scale_X, mvScaleX);
    p->Set(NVSDK_NGX_Parameter_MV_Scale_Y, mvScaleY);
    p->Set(NVSDK_NGX_Parameter_Reset, doReset ? 1 : 0);
    p->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, preExposure);
    p->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.0f);
    p->Set(NVSDK_NGX_Parameter_FrameTimeDeltaInMsec, frameDtMs);

    const NVSDK_NGX_Result rEval = m_impl->api.EvalFeature(cmdList, m_impl->featureHandle, p, nullptr);
    if (NVSDK_NGX_FAILED(rEval)) {
        outError = FormatNgxError("NVSDK_NGX_D3D12_EvaluateFeature(RayReconstruction)", rEval);
        m_impl->status.lastFrameSucceeded = false;
        m_impl->status.active             = false;
        m_impl->status.unavailableReason  = outError;
        LogDiag(outError);
        return false;
    }

    // Ensure UAV write visibility on output before downstream FinalizeDlssRrOutputCS / post-process.
    D3D12_RESOURCE_BARRIER uavBarrier{};
    uavBarrier.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uavBarrier.Flags         = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    uavBarrier.UAV.pResource = inputs.outLitOpaqueHdr;
    cmdList->ResourceBarrier(1u, &uavBarrier);

    m_impl->evalRecordedSinceDrain    = true;
    m_impl->hasEvaluatedOnce          = true;
    if (!inputs.isExtraPass && inputs.passOrdinal == 0u) {
        m_impl->pendingReset = false;
    }

    m_impl->status.active             = true;
    m_impl->status.lastFrameSucceeded = true;
    m_impl->status.activeWidth        = outputW;
    m_impl->status.activeHeight       = outputH;
    m_impl->status.unavailableReason.clear();
    return true;
}

void RtDlssRrBackend::ResetHistory() {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    m_impl->pendingReset = true;
}

void RtDlssRrBackend::Shutdown() {
    m_impl->Shutdown();
}

void RtDlssRrBackend::ReleaseFeature() {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    m_impl->ReleaseFeatureLocked();
}

RtAiDenoiserBackendStatus RtDlssRrBackend::GetStatus() const {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    return m_impl->status;
}

void RtDlssRrBackend::SetRenderPreset(RtDlssRrPreset preset) {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    m_impl->preset = preset;
}

RtDlssRrPreset RtDlssRrBackend::RenderPreset() const noexcept {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    return m_impl->preset;
}

bool RtDlssRrBackend::QueryOptimalSettings(
    uint32_t outputWidth,
    uint32_t outputHeight,
    RtAiDenoiserQuality quality,
    RtDlssRrOptimalSettings& outSettings) const {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    outSettings = RtDlssRrOptimalSettings{};

    if (!m_impl->ngxInited || !m_impl->capParams ||
        outputWidth < kMinOutputW || outputHeight < kMinOutputH) {
        return false;
    }

    void* cbPtr = nullptr;
    if (NVSDK_NGX_FAILED(m_impl->capParams->Get(NVSDK_NGX_Parameter_DLSSDOptimalSettingsCallback, &cbPtr)) || !cbPtr) {
        return false;
    }

    const NVSDK_NGX_PerfQuality_Value pq = MapPerfQualityDirect(quality);
    m_impl->capParams->Set(NVSDK_NGX_Parameter_Width, outputWidth);
    m_impl->capParams->Set(NVSDK_NGX_Parameter_Height, outputHeight);
    m_impl->capParams->Set(NVSDK_NGX_Parameter_PerfQualityValue, static_cast<int>(pq));
    m_impl->capParams->Set(NVSDK_NGX_Parameter_RTXValue, 0);

    auto cb = reinterpret_cast<PFN_NVSDK_NGX_DLSS_GetOptimalSettingsCallback>(cbPtr);
    if (NVSDK_NGX_FAILED(cb(m_impl->capParams))) {
        return false;
    }

    unsigned int optW = 0u, optH = 0u;
    m_impl->capParams->Get(NVSDK_NGX_Parameter_OutWidth, &optW);
    m_impl->capParams->Get(NVSDK_NGX_Parameter_OutHeight, &optH);
    if (optW == 0u || optH == 0u) {
        return false;
    }

    unsigned int maxW = optW, maxH = optH, minW = optW, minH = optH;
    m_impl->capParams->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width, &maxW);
    m_impl->capParams->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height, &maxH);
    m_impl->capParams->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width, &minW);
    m_impl->capParams->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height, &minH);

    outSettings.supported     = true;
    outSettings.optimalWidth  = optW;
    outSettings.optimalHeight = optH;
    outSettings.minWidth      = minW;
    outSettings.minHeight     = minH;
    outSettings.maxWidth      = maxW;
    outSettings.maxHeight     = maxH;
    return true;
}

} // namespace Filmmaker::RtLighting
