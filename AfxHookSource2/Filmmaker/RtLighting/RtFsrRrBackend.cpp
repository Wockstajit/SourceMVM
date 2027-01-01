// ============================================================================
// RtFsrRrBackend.cpp — Zero-Hard-Link DX12 AMD FSR Ray Regeneration ("Redstone" /
// FidelityFX SDK v2.4.0, FSR Ray Regeneration 1.2.1) Backend for SourceMVM
// ============================================================================

#include "RtFsrRrBackend.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <softpub.h>
#include <wintrust.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

// Official unmodified AMD FidelityFX SDK v2.4.0 (FSR Ray Regeneration 1.2.1) C headers.
// Zero link-time dependency on amd_fidelityfx_loader_dx12.lib: only struct layouts,
// constants, helper inlines (ffxApiGetResourceDX12), and PfnFfx* typedefs are used.
#pragma warning(push)
#pragma warning(disable : 4201) // nonstandard extension used: nameless struct/union
#if defined(__has_include)
#  if __has_include(<FidelityFX/api/include/ffx_api.h>)
#    include <FidelityFX/api/include/ffx_api.h>
#    include <FidelityFX/api/include/ffx_api_types.h>
#    include <FidelityFX/api/include/dx12/ffx_api_dx12.h>
#    include <FidelityFX/denoisers/include/ffx_denoiser.h>
#  else
#    include "../../../ThirdParty/FidelityFX/api/include/ffx_api.h"
#    include "../../../ThirdParty/FidelityFX/api/include/ffx_api_types.h"
#    include "../../../ThirdParty/FidelityFX/api/include/dx12/ffx_api_dx12.h"
#    include "../../../ThirdParty/FidelityFX/denoisers/include/ffx_denoiser.h"
#  endif
#else
#  include "../../../ThirdParty/FidelityFX/api/include/ffx_api.h"
#  include "../../../ThirdParty/FidelityFX/api/include/ffx_api_types.h"
#  include "../../../ThirdParty/FidelityFX/api/include/dx12/ffx_api_dx12.h"
#  include "../../../ThirdParty/FidelityFX/denoisers/include/ffx_denoiser.h"
#endif
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <mutex>
#include <sstream>
#include <utility>
#include <vector>

namespace Filmmaker::RtLighting {

namespace {

static_assert(sizeof(FfxApiMatrix4x4) == sizeof(RtFloat4x4),
              "FfxApiMatrix4x4 and RtFloat4x4 must have identical 64-byte row-major layout");
static_assert(sizeof(FfxApiMatrix4x4) == 64u, "FfxApiMatrix4x4 must be 64 bytes");
static_assert(FFX_DENOISER_VERSION_MAJOR == 1u && FFX_DENOISER_VERSION_MINOR == 2u && FFX_DENOISER_VERSION_PATCH == 1u,
              "Expected AMD FidelityFX SDK v2.4.0 / FSR Ray Regeneration 1.2.1 headers");

constexpr wchar_t kLoaderDllName[]   = L"amd_fidelityfx_loader_dx12.dll";
constexpr wchar_t kDenoiserDllName[] = L"amd_fidelityfx_denoiser_dx12.dll";

constexpr uint32_t kVendorIdAmd = 0x1002u;

// Function pointer table resolved dynamically via GetProcAddress from amd_fidelityfx_loader_dx12.dll.
struct FfxDynamicApi {
    PfnFfxCreateContext  createContext  = nullptr;
    PfnFfxDestroyContext destroyContext = nullptr;
    PfnFfxConfigure      configure      = nullptr;
    PfnFfxQuery          query          = nullptr;
    PfnFfxDispatch       dispatch       = nullptr;

    bool IsComplete() const noexcept {
        return createContext && destroyContext && configure && query && dispatch;
    }

    void Clear() noexcept {
        createContext  = nullptr;
        destroyContext = nullptr;
        configure      = nullptr;
        query          = nullptr;
        dispatch       = nullptr;
    }
};

// Dynamic WinVerifyTrust loader so we never add a link-time dependency on wintrust.lib.
using PfnWinVerifyTrust = LONG(WINAPI*)(HWND, GUID*, LPVOID);

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string ToLowerAscii(const char* text) {
    if (!text) {
        return {};
    }
    std::string out;
    out.reserve(std::strlen(text));
    for (const char* p = text; *p != '\0'; ++p) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
    }
    return out;
}

bool FileExistsW(const std::wstring& path) noexcept {
    if (path.empty()) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u);
}

std::wstring JoinPathW(const std::wstring& dir, const wchar_t* leaf) {
    if (dir.empty()) {
        return leaf ? std::wstring(leaf) : std::wstring();
    }
    std::wstring res = dir;
    const wchar_t back = res.back();
    if (back != L'\\' && back != L'/') {
        res.push_back(L'\\');
    }
    if (leaf) {
        res.append(leaf);
    }
    return res;
}

std::wstring ParentDirW(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return {};
    }
    return path.substr(0u, pos);
}

std::wstring GetModuleDirectoryW(HMODULE mod) {
    std::wstring buf(512u, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0u) {
            return {};
        }
        if (len < buf.size() - 1u) {
            buf.resize(len);
            return ParentDirW(buf);
        }
        if (buf.size() >= 32768u) {
            return {};
        }
        buf.resize(buf.size() * 2u);
    }
}

std::wstring GetSelfModuleDirectoryW() {
    HMODULE selfMod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&GetSelfModuleDirectoryW),
            &selfMod)) {
        return {};
    }
    return GetModuleDirectoryW(selfMod);
}

bool VerifyAuthenticodeSignatureOffline(const std::wstring& filePath) {
    if (!FileExistsW(filePath)) {
        return false;
    }
    HMODULE wintrustMod = LoadLibraryW(L"wintrust.dll");
    if (!wintrustMod) {
        return false;
    }
    const auto pWinVerifyTrust = reinterpret_cast<PfnWinVerifyTrust>(
        GetProcAddress(wintrustMod, "WinVerifyTrust"));
    if (!pWinVerifyTrust) {
        FreeLibrary(wintrustMod);
        return false;
    }

    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct      = sizeof(WINTRUST_FILE_INFO);
    fileInfo.pcwszFilePath = filePath.c_str();

    WINTRUST_DATA trustData{};
    trustData.cbStruct            = sizeof(WINTRUST_DATA);
    trustData.dwUIChoice          = WTD_UI_NONE;
    trustData.fdwRevocationChecks = WTD_REVOKE_NONE;
    trustData.dwUnionChoice       = WTD_CHOICE_FILE;
    trustData.pFile               = &fileInfo;
    trustData.dwStateAction       = WTD_STATEACTION_VERIFY;
    // Offline-only verification: avoids network CRL stalls in air-gapped or injected CS2 sessions.
    trustData.dwProvFlags         = WTD_REVOCATION_CHECK_NONE | WTD_CACHE_ONLY_URL_RETRIEVAL;

    GUID actionId = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = pWinVerifyTrust(
        static_cast<HWND>(INVALID_HANDLE_VALUE), &actionId, &trustData);

    trustData.dwStateAction = WTD_STATEACTION_CLOSE;
    (void)pWinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &actionId, &trustData);

    FreeLibrary(wintrustMod);
    return status == ERROR_SUCCESS;
}

struct LocatedFfxDlls {
    std::wstring loaderPath;
    std::wstring denoiserPath;
    bool         loaderFound       = false;
    bool         denoiserFound     = false;
    bool         loaderSigned      = false;
    bool         denoiserSigned    = false;
    bool         signaturesValid   = false;
};

// Discovers amd_fidelityfx_loader_dx12.dll and amd_fidelityfx_denoiser_dx12.dll without
// mutating global DLL search paths. Matches FSR SDK v2.4.0 loader lookup order:
//   1. Caller-provided searchDir (explicit override)
//   2. Already-loaded module in process
//   3. AfxHookSource2.dll / calling module directory (+ FidelityFX/ & signedbin/ subdirs)
//   4. Host executable directory
//   5. Dev-tree fallback (ThirdParty/FidelityFX/signedbin relative to module dir)
LocatedFfxDlls LocateFfxDlls(const wchar_t* searchDir) {
    LocatedFfxDlls out{};

    std::vector<std::wstring> candidateDirs;
    auto pushUniqueDir = [&candidateDirs](const std::wstring& dir) {
        if (dir.empty()) {
            return;
        }
        for (const auto& existing : candidateDirs) {
            if (_wcsicmp(existing.c_str(), dir.c_str()) == 0) {
                return;
            }
        }
        candidateDirs.push_back(dir);
    };

    if (searchDir && searchDir[0] != L'\0') {
        const std::wstring explicitDir(searchDir);
        pushUniqueDir(explicitDir);
        pushUniqueDir(JoinPathW(explicitDir, L"signedbin"));
        pushUniqueDir(JoinPathW(explicitDir, L"FidelityFX"));
        pushUniqueDir(JoinPathW(explicitDir, L"FidelityFX\\signedbin"));
    } else {
        const std::wstring selfDir = GetSelfModuleDirectoryW();
        const std::wstring exeDir  = GetModuleDirectoryW(nullptr);
        pushUniqueDir(selfDir);
        pushUniqueDir(JoinPathW(selfDir, L"FidelityFX"));
        pushUniqueDir(JoinPathW(selfDir, L"signedbin"));
        pushUniqueDir(exeDir);
        pushUniqueDir(JoinPathW(exeDir, L"FidelityFX"));

        // Walk up at most 4 parents to check ThirdParty/FidelityFX/signedbin in dev builds
        std::wstring walk = selfDir;
        for (int depth = 0; depth < 4 && !walk.empty(); ++depth) {
            pushUniqueDir(JoinPathW(walk, L"ThirdParty\\FidelityFX\\signedbin"));
            const std::wstring parent = ParentDirW(walk);
            if (parent == walk) {
                break;
            }
            walk = parent;
        }
    }

    // Prefer a directory where BOTH DLLs sit side-by-side (required by FSR SDK v2.4.0 plugin lookup).
    for (const auto& dir : candidateDirs) {
        const std::wstring lPath = JoinPathW(dir, kLoaderDllName);
        const std::wstring dPath = JoinPathW(dir, kDenoiserDllName);
        if (FileExistsW(lPath) && FileExistsW(dPath)) {
            out.loaderPath    = lPath;
            out.denoiserPath  = dPath;
            out.loaderFound   = true;
            out.denoiserFound = true;
            break;
        }
    }

    // If not found as a pair, locate whichever individual DLL exists so unavailableReason is exact.
    if (!out.loaderFound) {
        for (const auto& dir : candidateDirs) {
            const std::wstring lPath = JoinPathW(dir, kLoaderDllName);
            if (FileExistsW(lPath)) {
                out.loaderPath  = lPath;
                out.loaderFound = true;
                break;
            }
        }
    }
    if (!out.denoiserFound) {
        // Also honor AMD's rule #1: if denoiser DLL is already loaded in process (unless an explicit
        // isolated searchDir was specified for missing-DLL testing).
        if (!searchDir || searchDir[0] == L'\0') {
            HMODULE existingDenoiser = GetModuleHandleW(kDenoiserDllName);
            if (existingDenoiser) {
                std::wstring p(512u, L'\0');
                const DWORD n = GetModuleFileNameW(existingDenoiser, p.data(), static_cast<DWORD>(p.size()));
                if (n > 0u && n < p.size()) {
                    p.resize(n);
                    out.denoiserPath  = p;
                    out.denoiserFound = true;
                }
            }
        }
        if (!out.denoiserFound) {
            for (const auto& dir : candidateDirs) {
                const std::wstring dPath = JoinPathW(dir, kDenoiserDllName);
                if (FileExistsW(dPath)) {
                    out.denoiserPath  = dPath;
                    out.denoiserFound = true;
                    break;
                }
            }
        }
    }

    if (out.loaderFound && out.denoiserFound) {
        out.loaderSigned    = VerifyAuthenticodeSignatureOffline(out.loaderPath);
        out.denoiserSigned  = VerifyAuthenticodeSignatureOffline(out.denoiserPath);
        out.signaturesValid = out.loaderSigned && out.denoiserSigned;
    }

    return out;
}

bool LoadFfxApiFunctions(HMODULE loaderMod, FfxDynamicApi& outApi) noexcept {
    outApi.Clear();
    if (!loaderMod) {
        return false;
    }
    outApi.createContext  = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(loaderMod, "ffxCreateContext"));
    outApi.destroyContext = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(loaderMod, "ffxDestroyContext"));
    outApi.configure      = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(loaderMod, "ffxConfigure"));
    outApi.query          = reinterpret_cast<PfnFfxQuery>(GetProcAddress(loaderMod, "ffxQuery"));
    outApi.dispatch       = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(loaderMod, "ffxDispatch"));
    return outApi.IsComplete();
}

const char* FfxReturnCodeName(ffxReturnCode_t rc) noexcept {
    switch (rc) {
    case FFX_API_RETURN_OK:                              return "FFX_API_RETURN_OK";
    case FFX_API_RETURN_ERROR:                           return "FFX_API_RETURN_ERROR";
    case FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE:          return "FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE";
    case FFX_API_RETURN_ERROR_RUNTIME_ERROR:             return "FFX_API_RETURN_ERROR_RUNTIME_ERROR";
    case FFX_API_RETURN_NO_PROVIDER:                     return "FFX_API_RETURN_NO_PROVIDER";
    case FFX_API_RETURN_ERROR_MEMORY:                    return "FFX_API_RETURN_ERROR_MEMORY";
    case FFX_API_RETURN_ERROR_PARAMETER:                 return "FFX_API_RETURN_ERROR_PARAMETER";
    case FFX_API_RETURN_PROVIDER_NO_SUPPORT_NEW_DESCTYPE:return "FFX_API_RETURN_PROVIDER_NO_SUPPORT_NEW_DESCTYPE";
    default:                                             return "FFX_API_RETURN_UNKNOWN";
    }
}

bool CheckDeviceSupportsSm66(ID3D12Device* device) noexcept {
    if (!device) {
        return false;
    }
    D3D12_FEATURE_DATA_SHADER_MODEL sm{};
    sm.HighestShaderModel = D3D_SHADER_MODEL_6_6;
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))) {
        return false;
    }
    return sm.HighestShaderModel >= D3D_SHADER_MODEL_6_6;
}

// Queries available FSR Ray Regeneration provider versions on `device`.
// Follows AMD denoising.md §2.3 (createDescType = FFX_API_EFFECT_ID_DENOISER) with defensive
// fallback to FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER if count == 0.
struct FfxVersionQueryResult {
    ffxReturnCode_t          returnCode = FFX_API_RETURN_ERROR;
    uint64_t                 count      = 0u;
    std::vector<uint64_t>    versionIds;
    std::vector<std::string> versionNames;
};

FfxVersionQueryResult QueryDenoiserVersions(const FfxDynamicApi& api, ID3D12Device* device) {
    FfxVersionQueryResult out{};
    if (!api.query || !device) {
        out.returnCode = FFX_API_RETURN_ERROR_PARAMETER;
        return out;
    }

    const uint64_t descTypes[2] = {
        FFX_API_EFFECT_ID_DENOISER,
        FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER,
    };

    for (uint64_t descType : descTypes) {
        uint64_t count = 0u;
        ffxQueryDescGetVersions q{};
        q.header.type    = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        q.createDescType = descType;
        q.device         = device;
        q.outputCount    = &count;

        const ffxReturnCode_t rc = api.query(nullptr, &q.header);
        out.returnCode = rc;
        if (rc != FFX_API_RETURN_OK) {
            continue;
        }
        if (count == 0u) {
            continue;
        }

        std::vector<uint64_t>    ids(static_cast<size_t>(count), 0u);
        std::vector<const char*> rawNames(static_cast<size_t>(count), nullptr);
        q.versionIds   = ids.data();
        q.versionNames = rawNames.data();
        const ffxReturnCode_t rc2 = api.query(nullptr, &q.header);
        out.returnCode = rc2;
        if (rc2 != FFX_API_RETURN_OK) {
            continue;
        }

        const size_t returned = static_cast<size_t>((std::min)(count, static_cast<uint64_t>(ids.size())));
        out.count = returned;
        out.versionIds.assign(ids.begin(), ids.begin() + returned);
        out.versionNames.clear();
        out.versionNames.reserve(returned);
        // Copy names immediately per ffx-api.md (provider strings may live in shared static storage).
        for (size_t i = 0u; i < returned; ++i) {
            out.versionNames.emplace_back(rawNames[i] ? rawNames[i] : "");
        }
        return out;
    }

    return out;
}

// Local self-contained fallback matrix builder (mirrors BuildAiDenoiserCameraMatrices in
// RtAiDenoiser.cpp so RtFsrRrBackend.cpp has zero cross-TU link dependency in standalone tests).
// Output convention: row-major storage, row-vector multiplication (v' = v * M, translation in row 3),
// LH camera view space (+X = Right, +Y = Up, +Z = Forward -> z_view = +viewZ).
void BuildFallbackFfxCameraMatrices(
    const RtLightingFrameParams& fp,
    bool reversedDepth,
    FfxApiMatrix4x4& outView,
    FfxApiMatrix4x4& outProj) noexcept {

    auto norm3 = [](float x, float y, float z, float fx, float fy, float fz) noexcept {
        const float len2 = x * x + y * y + z * z;
        if (!std::isfinite(len2) || len2 < 1e-10f) {
            return RtFloat3{fx, fy, fz};
        }
        const float inv = 1.0f / std::sqrt(len2);
        return RtFloat3{x * inv, y * inv, z * inv};
    };
    auto dot3 = [](const RtFloat3& a, const RtFloat3& b) noexcept {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    };

    const RtFloat3 pos{fp.cameraPosAndTime.x, fp.cameraPosAndTime.y, fp.cameraPosAndTime.z};
    const RtFloat3 right = norm3(fp.cameraRightAndAspect.x, fp.cameraRightAndAspect.y, fp.cameraRightAndAspect.z, 1.0f, 0.0f, 0.0f);
    const RtFloat3 up    = norm3(fp.cameraUpAndNear.x,      fp.cameraUpAndNear.y,      fp.cameraUpAndNear.z,      0.0f, 1.0f, 0.0f);
    const RtFloat3 fwd   = norm3(fp.cameraForwardAndFov.x,  fp.cameraForwardAndFov.y,  fp.cameraForwardAndFov.z,  0.0f, 0.0f, 1.0f);

    outView.rows[0] = {right.x, up.x, fwd.x, 0.0f};
    outView.rows[1] = {right.y, up.y, fwd.y, 0.0f};
    outView.rows[2] = {right.z, up.z, fwd.z, 0.0f};
    outView.rows[3] = {-dot3(pos, right), -dot3(pos, up), -dot3(pos, fwd), 1.0f};

    const float tanHalfFov = (std::isfinite(fp.cameraForwardAndFov.w) && fp.cameraForwardAndFov.w > 1e-4f)
        ? fp.cameraForwardAndFov.w : 0.7002075f; // ~70 deg vertical FOV fallback
    const float aspect = (std::isfinite(fp.cameraRightAndAspect.w) && fp.cameraRightAndAspect.w > 1e-3f)
        ? fp.cameraRightAndAspect.w : (16.0f / 9.0f);
    const float nearZ = (std::isfinite(fp.cameraUpAndNear.w) && fp.cameraUpAndNear.w > 1e-4f)
        ? fp.cameraUpAndNear.w : 4.0f;
    const float farZ  = 32768.0f;

    const float fy = 1.0f / tanHalfFov;
    const float fx = fy / aspect;
    const float span = (std::max)(farZ - nearZ, 1.0f);

    outProj = {};
    outProj.rows[0] = {fx, 0.0f, 0.0f, 0.0f};
    outProj.rows[1] = {0.0f, fy, 0.0f, 0.0f};
    if (reversedDepth) {
        // z_ndc = (far*near / span) / z_view - near / span  (1 at nearZ, 0 at farZ)
        outProj.rows[2] = {0.0f, 0.0f, -nearZ / span, 1.0f};
        outProj.rows[3] = {0.0f, 0.0f, (farZ * nearZ) / span, 0.0f};
    } else {
        // z_ndc = far / span - (far*near / span) / z_view   (0 at nearZ, 1 at farZ)
        outProj.rows[2] = {0.0f, 0.0f, farZ / span, 1.0f};
        outProj.rows[3] = {0.0f, 0.0f, -(farZ * nearZ) / span, 0.0f};
    }
}

void FfxGlobalLogCallback(uint32_t type, const wchar_t* message) {
    if (!message || message[0] == L'\0') {
        return;
    }
    const wchar_t* prefix = (type == FFX_API_MESSAGE_TYPE_ERROR)
        ? L"[SourceMVM][FSR-RR][ERR] "
        : L"[SourceMVM][FSR-RR][WARN] ";
    OutputDebugStringW(prefix);
    OutputDebugStringW(message);
    OutputDebugStringW(L"\n");
}

struct ScopeDescriptorHeapRestore {
    ID3D12GraphicsCommandList4* cmdList = nullptr;
    ID3D12DescriptorHeap*       heap    = nullptr;

    ~ScopeDescriptorHeapRestore() {
        if (cmdList && heap) {
            ID3D12DescriptorHeap* heaps[1] = {heap};
            cmdList->SetDescriptorHeaps(1u, heaps);
        }
    }
};

} // namespace

// ============================================================================
// RtFsrRrBackend::Impl
// ============================================================================
struct RtFsrRrBackend::Impl {
    mutable std::recursive_mutex mutex;

    Microsoft::WRL::ComPtr<ID3D12Device5> device;
    HMODULE                               loaderModule = nullptr;
    FfxDynamicApi                         api{};
    ffxContext                            context = nullptr;

    RtGpuDenoiserCaps                     gpuCaps{};
    RtFsrRrTuningConfig                   tuning{};
    RtAiDenoiserBackendStatus             status{};

    uint32_t                              maxRenderWidth       = 0u;
    uint32_t                              maxRenderHeight      = 0u;
    uint32_t                              activeRtSignalMask   = RT_AI_DENOISE_SIGNAL_NONE;
    uint32_t                              activeFfxSignalFlags = FFX_DENOISER_SIGNAL_NONE;
    uint32_t                              ffxFrameIndex        = 0u;
    uint32_t                              lastInputFrameIndex  = 0u;
    bool                                  hasDispatchedOnce    = false;
    bool                                  forceResetNextFrame  = true;
    bool                                  debugCallbackArmed   = false;
    std::string                           providerVersion;
    std::wstring                          loaderPathW;

    Impl() {
        status.id          = RtAiDenoiserBackendId::FsrRayRegeneration;
        status.backendName = "AMD FSR Ray Regeneration";
        status.sdkVersion  = "1.2.1";
    }

    ~Impl() {
        ShutdownLocked();
    }

    void DestroyContextLocked() {
        if (context != nullptr && api.destroyContext != nullptr) {
            (void)api.destroyContext(&context, nullptr);
            context = nullptr;
        }
        maxRenderWidth       = 0u;
        maxRenderHeight      = 0u;
        activeRtSignalMask   = RT_AI_DENOISE_SIGNAL_NONE;
        activeFfxSignalFlags = FFX_DENOISER_SIGNAL_NONE;
        hasDispatchedOnce    = false;
        forceResetNextFrame  = true;
        status.featureReady  = false;
        status.active        = false;
        status.activeWidth   = 0u;
        status.activeHeight  = 0u;
        status.vramBytes     = 0u;
    }

    void ShutdownLocked() {
        DestroyContextLocked();

        if (debugCallbackArmed && api.configure != nullptr) {
            ffxConfigureDescGlobalDebug silence{};
            silence.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG;
            silence.effectId    = FFX_API_EFFECT_ID_DENOISER;
            silence.fpMessage   = nullptr;
            silence.debugLevel  = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_SILENCE;
            (void)api.configure(nullptr, &silence.header);
            debugCallbackArmed = false;
        }

        device.Reset();
        api.Clear();

        if (loaderModule != nullptr) {
            FreeLibrary(loaderModule);
            loaderModule = nullptr;
        }

        status.initialized        = false;
        status.featureReady       = false;
        status.active             = false;
        status.lastFrameSucceeded = false;
        status.vramBytes          = 0u;
    }

    void ApplyTuningLocked() {
        if (!context || !api.configure) {
            return;
        }
        auto setFloatKey = [this](FfxApiConfigureDenoiserKey key, float val) {
            if (!std::isfinite(val) || val < 0.0f) {
                return;
            }
            ffxConfigureDescDenoiserKeyValue cfg{};
            cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_DENOISER_KEYVALUE;
            cfg.key         = static_cast<uint64_t>(key);
            cfg.count       = 1u;
            cfg.data        = &val;
            (void)api.configure(&context, &cfg.header);
        };

        setFloatKey(FFX_API_CONFIGURE_DENOISER_KEY_CROSS_BILATERAL_NORMAL_STRENGTH, tuning.crossBilateralNormalStrength);
        setFloatKey(FFX_API_CONFIGURE_DENOISER_KEY_STABILITY_BIAS,                  tuning.stabilityBias);
        setFloatKey(FFX_API_CONFIGURE_DENOISER_KEY_MAX_RADIANCE,                    tuning.maxRadiance);
        setFloatKey(FFX_API_CONFIGURE_DENOISER_KEY_RADIANCE_CLIP_STD_K,             tuning.radianceClipStdK);
        setFloatKey(FFX_API_CONFIGURE_DENOISER_KEY_GAUSSIAN_KERNEL_RELAXATION,      tuning.gaussianKernelRelaxation);
        setFloatKey(FFX_API_CONFIGURE_DENOISER_KEY_DISOCCLUSION_THRESHOLD,          tuning.disocclusionThreshold);
    }
};

// ============================================================================
// Public Static Helpers (Hardware Gating, Signal Mapping, ABI Fingerprint)
// ============================================================================
bool RtFsrRrBackend::IsAmdRdna4OrNewer(
    uint32_t vendorId,
    uint32_t deviceId,
    const char* adapterName) noexcept {

    if (vendorId != kVendorIdAmd) {
        return false;
    }

    // Explicit RDNA 4 (GFX12: Navi 48 RX 9070/9070 XT/R9700, Navi 44 RX 9060/9060 XT/9050)
    // and future RDNA 4+ / RDNA 5+ discrete GPU PCI Device ID ranges.
    if (deviceId >= 0x7550u && deviceId <= 0x75FFu) {
        return true;
    }
    if (deviceId >= 0x7600u && deviceId <= 0x7FFFu) {
        return true;
    }

    // Explicitly reject known pre-RDNA4 AMD PCI ID ranges regardless of name string:
    //   - Ryzen APUs / iGPUs: 0x13xx (Raphael), 0x15xx (Phoenix/Hawk/Strix), 0x16xx, 0x19xx
    //   - GCN / Polaris / Vega / RDNA 1: 0x6600..0x736F
    //   - RDNA 2 (RX 6000): 0x73A0..0x73FF
    //   - RDNA 3 (RX 7000) & CDNA MI300: 0x7400..0x74FF
    if (deviceId != 0u) {
        const uint32_t hi8 = (deviceId >> 8u) & 0xFFu;
        if (hi8 == 0x13u || hi8 == 0x15u || hi8 == 0x16u || hi8 == 0x19u ||
            (deviceId >= 0x6600u && deviceId <= 0x74FFu)) {
            return false;
        }
    }

    // Name-based fallback for synthetic or uncatalogued future RDNA 4+ SKUs (when deviceId==0 or unknown).
    const std::string lower = ToLowerAscii(adapterName);
    if (lower.empty()) {
        return false;
    }
    if (lower.find("rx 90") != std::string::npos ||
        lower.find("rx 91") != std::string::npos ||
        lower.find("rx 10") != std::string::npos ||
        lower.find("r9700") != std::string::npos ||
        lower.find("rdna 4") != std::string::npos ||
        lower.find("rdna4") != std::string::npos) {
        return true;
    }

    return false;
}

RtFsrRrBackend::HardwareGateResult RtFsrRrBackend::EvaluateHardwareGate(
    const RtGpuDenoiserCaps& caps,
    bool loaderDllPresent,
    bool denoiserDllPresent,
    bool dllSignaturesValid) {

    HardwareGateResult res{};

    const bool isAmdVendor = (caps.vendorId == kVendorIdAmd) || (caps.vendor == RtGpuVendor::Amd);
    const bool isRdna4Tier = (caps.archTier == RtGpuArchTier::AmdRdna4) ||
                             (caps.archTier == RtGpuArchTier::AmdFuture) ||
                             IsAmdRdna4OrNewer(caps.vendorId, caps.deviceId, caps.adapterName.c_str());

    if (!isAmdVendor || !isRdna4Tier) {
        res.passed = false;
        res.reason = "Requires AMD RX 9000 (RDNA 4+) GPU";
        return res;
    }

    if (!caps.isWindows11OrNewer) {
        res.passed = false;
        res.reason = "Requires Windows 11 (build 22000+)";
        return res;
    }

    if (!caps.supportsSm66) {
        res.passed = false;
        res.reason = "Requires DirectX 12 Shader Model 6.6+";
        return res;
    }

    if (!loaderDllPresent) {
        res.passed = false;
        res.reason = "amd_fidelityfx_loader_dx12.dll not found";
        return res;
    }

    if (!denoiserDllPresent) {
        res.passed = false;
        res.reason = "amd_fidelityfx_denoiser_dx12.dll not found";
        return res;
    }

    if (!dllSignaturesValid) {
        res.passed = false;
        res.reason = "FidelityFX DX12 DLL signature invalid";
        return res;
    }

    res.passed = true;
    res.reason.clear();
    return res;
}

uint32_t RtFsrRrBackend::MapRtSignalMaskToFfx(uint32_t rtSignalMask) noexcept {
    uint32_t ffxFlags = FFX_DENOISER_SIGNAL_NONE;
    if ((rtSignalMask & RT_AI_DENOISE_SIGNAL_DIRECT_DIFFUSE) != 0u) {
        ffxFlags |= FFX_DENOISER_SIGNAL_DIRECT_DIFFUSE;
    }
    if ((rtSignalMask & RT_AI_DENOISE_SIGNAL_DIRECT_SPECULAR) != 0u) {
        ffxFlags |= FFX_DENOISER_SIGNAL_DIRECT_SPECULAR;
    }
    if ((rtSignalMask & RT_AI_DENOISE_SIGNAL_INDIRECT_DIFFUSE) != 0u) {
        ffxFlags |= FFX_DENOISER_SIGNAL_INDIRECT_DIFFUSE;
    }
    if ((rtSignalMask & RT_AI_DENOISE_SIGNAL_INDIRECT_SPECULAR) != 0u) {
        ffxFlags |= FFX_DENOISER_SIGNAL_INDIRECT_SPECULAR;
    }
    if ((rtSignalMask & RT_AI_DENOISE_SIGNAL_DOMINANT_LIGHT) != 0u) {
        ffxFlags |= FFX_DENOISER_SIGNAL_DOMINANT_LIGHT_VISIBILITY;
    }
    return ffxFlags;
}

RtFsrRrBackend::CompiledAbiInfo RtFsrRrBackend::QueryCompiledAbiInfo() noexcept {
    CompiledAbiInfo info{};
    info.denoiserVersionMajor       = FFX_DENOISER_VERSION_MAJOR;
    info.denoiserVersionMinor       = FFX_DENOISER_VERSION_MINOR;
    info.denoiserVersionPatch       = FFX_DENOISER_VERSION_PATCH;
    info.denoiserVersionPacked      = FFX_DENOISER_VERSION;
    info.effectIdDenoiser           = FFX_API_EFFECT_ID_DENOISER;
    info.createDescTypeDenoiser     = FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER;
    info.dispatchDescTypeDenoiser   = FFX_API_DISPATCH_DESC_TYPE_DENOISER;
    info.flagDispatchReset          = FFX_DENOISER_DISPATCH_RESET;
    info.flagNonEncodedAlbedo       = FFX_DENOISER_DISPATCH_NON_ENCODED_ALBEDO;
    info.sizeofCreateContextDesc    = sizeof(ffxCreateContextDescDenoiser);
    info.sizeofDispatchDesc         = sizeof(ffxDispatchDescDenoiser);
    info.sizeofDirectDiffuseDesc    = sizeof(ffxDispatchDescDenoiserDirectDiffuse);
    info.sizeofDirectSpecularDesc   = sizeof(ffxDispatchDescDenoiserDirectSpecular);
    info.sizeofIndirectDiffuseDesc  = sizeof(ffxDispatchDescDenoiserIndirectDiffuse);
    info.sizeofIndirectSpecularDesc = sizeof(ffxDispatchDescDenoiserIndirectSpecular);
    info.sizeofDominantLightDesc    = sizeof(ffxDispatchDescDenoiserDominantLight);
    info.sizeofApiResource          = sizeof(FfxApiResource);
    info.sizeofApiMatrix4x4         = sizeof(FfxApiMatrix4x4);
    return info;
}

RtFsrRrBackend::RuntimeLoaderProbeResult RtFsrRrBackend::ProbeRuntimeLoader(
    ID3D12Device* device,
    const wchar_t* searchDir,
    bool testCreateContextRejection) {

    RuntimeLoaderProbeResult res{};
    const LocatedFfxDlls dlls = LocateFfxDlls(searchDir);
    res.loaderFound      = dlls.loaderFound;
    res.denoiserDllFound = dlls.denoiserFound;
    res.signaturesValid  = dlls.signaturesValid;
    res.loaderPath       = WideToUtf8(dlls.loaderPath);
    res.denoiserPath     = WideToUtf8(dlls.denoiserPath);

    if (!dlls.loaderFound) {
        res.detail = "amd_fidelityfx_loader_dx12.dll not found";
        return res;
    }
    if (!dlls.denoiserFound) {
        res.detail = "amd_fidelityfx_denoiser_dx12.dll not found";
        return res;
    }

    HMODULE loaderMod = LoadLibraryW(dlls.loaderPath.c_str());
    if (!loaderMod) {
        std::ostringstream oss;
        oss << "LoadLibraryW failed for loader DLL (Win32 error " << GetLastError() << ")";
        res.detail = oss.str();
        return res;
    }
    res.loaderLoaded = true;

    FfxDynamicApi api{};
    res.exportsResolved = LoadFfxApiFunctions(loaderMod, api);
    if (!res.exportsResolved) {
        res.detail = "amd_fidelityfx_loader_dx12.dll missing required FFX API exports";
        FreeLibrary(loaderMod);
        return res;
    }

    if (device != nullptr) {
        const FfxVersionQueryResult verRes = QueryDenoiserVersions(api, device);
        res.queryReturnCode       = verRes.returnCode;
        res.supportedVersionCount = verRes.count;
        if (!verRes.versionNames.empty()) {
            res.providerVersion = verRes.versionNames.front();
        }
        res.denoiserModuleLoaded = (GetModuleHandleW(kDenoiserDllName) != nullptr);

        if (testCreateContextRejection) {
            ffxCreateBackendDX12Desc dx12Desc{};
            dx12Desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
            dx12Desc.device      = device;

            ffxCreateContextDescDenoiser createDesc{};
            createDesc.header.type             = FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER;
            createDesc.header.pNext            = &dx12Desc.header;
            createDesc.version                 = FFX_DENOISER_VERSION;
            createDesc.maxRenderSize           = {1280u, 720u};
            createDesc.signalFlags             = FFX_DENOISER_SIGNAL_INDIRECT_DIFFUSE | FFX_DENOISER_SIGNAL_INDIRECT_SPECULAR;
            createDesc.checkerboardSignalFlags = FFX_DENOISER_SIGNAL_NONE;
            createDesc.flags                   = 0u;

            ffxContext tmpCtx = nullptr;
            res.createReturnCode = api.createContext(&tmpCtx, &createDesc.header, nullptr);
            if (tmpCtx != nullptr) {
                (void)api.destroyContext(&tmpCtx, nullptr);
            }
        }

        std::ostringstream oss;
        oss << "ffxQuery=" << FfxReturnCodeName(res.queryReturnCode)
            << " versions=" << res.supportedVersionCount;
        if (!res.providerVersion.empty()) {
            oss << " (" << res.providerVersion << ")";
        }
        if (testCreateContextRejection) {
            oss << " ffxCreateContext=" << FfxReturnCodeName(res.createReturnCode);
        }
        res.detail = oss.str();
    } else {
        res.detail = "Loader loaded and all 5 FFX API exports resolved (no D3D12 device passed)";
    }

    FreeLibrary(loaderMod);
    return res;
}

// ============================================================================
// RtFsrRrBackend Lifecycle & IRtAiDenoiserBackend Methods
// ============================================================================
RtFsrRrBackend::RtFsrRrBackend()
    : m_impl(std::make_unique<Impl>()) {}

RtFsrRrBackend::~RtFsrRrBackend() = default;

std::unique_ptr<IRtAiDenoiserBackend> RtFsrRrBackend::Create() {
    return std::make_unique<RtFsrRrBackend>();
}

RtAiDenoiserBackendStatus RtFsrRrBackend::Probe(
    ID3D12Device* device,
    const RtGpuDenoiserCaps& gpuCaps,
    const wchar_t* searchDir) {

    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);

    RtAiDenoiserBackendStatus st{};
    st.id          = RtAiDenoiserBackendId::FsrRayRegeneration;
    st.backendName = "AMD FSR Ray Regeneration";
    st.sdkVersion  = "1.2.1";

    const LocatedFfxDlls dlls = LocateFfxDlls(searchDir);
    st.dllPresent = dlls.loaderFound && dlls.denoiserFound && dlls.signaturesValid;
    if (dlls.loaderFound) {
        st.dllPath = WideToUtf8(dlls.loaderPath);
    }

    RtGpuDenoiserCaps effectiveCaps = gpuCaps;
    if (device != nullptr && !CheckDeviceSupportsSm66(device)) {
        effectiveCaps.supportsSm66 = false;
    }

    const HardwareGateResult gate = EvaluateHardwareGate(
        effectiveCaps, dlls.loaderFound, dlls.denoiserFound, dlls.signaturesValid);
    if (!gate.passed) {
        st.hardwareSupported = false;
        st.unavailableReason = gate.reason;
        m_impl->status = st;
        return st;
    }

    // Hardware, OS (Win 11), SM 6.6, and AMD-signed DLLs all pass!
    // If a live D3D12 device is supplied, confirm via live ffxQuery(GET_VERSIONS).
    if (device != nullptr) {
        HMODULE tempLoader = LoadLibraryW(dlls.loaderPath.c_str());
        if (!tempLoader) {
            st.hardwareSupported = false;
            std::ostringstream oss;
            oss << "Failed to load amd_fidelityfx_loader_dx12.dll (Win32 error " << GetLastError() << ")";
            st.unavailableReason = oss.str();
            m_impl->status = st;
            return st;
        }

        FfxDynamicApi tempApi{};
        if (!LoadFfxApiFunctions(tempLoader, tempApi)) {
            FreeLibrary(tempLoader);
            st.hardwareSupported = false;
            st.unavailableReason = "amd_fidelityfx_loader_dx12.dll missing required FFX API exports";
            m_impl->status = st;
            return st;
        }

        const FfxVersionQueryResult ver = QueryDenoiserVersions(tempApi, device);
        FreeLibrary(tempLoader);

        if (ver.returnCode != FFX_API_RETURN_OK || ver.count == 0u) {
            st.hardwareSupported = false;
            st.unavailableReason = "AMD FSR Ray Regeneration provider unavailable on this GPU/driver (requires RX 9000 RDNA 4+ & Adrenalin driver)";
            m_impl->status = st;
            return st;
        }

        if (!ver.versionNames.empty() && !ver.versionNames.front().empty()) {
            st.sdkVersion = ver.versionNames.front();
        }
    }

    st.hardwareSupported = true;
    st.unavailableReason.clear();
    m_impl->status = st;
    return st;
}

bool RtFsrRrBackend::Initialize(
    ID3D12Device5* device,
    ID3D12CommandQueue* /*cmdQueue*/,
    const RtGpuDenoiserCaps& gpuCaps,
    const wchar_t* searchDir,
    std::string& outError) {

    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    outError.clear();

    m_impl->ShutdownLocked();
    m_impl->gpuCaps = gpuCaps;

    if (!device) {
        outError = "RtFsrRrBackend::Initialize: null ID3D12Device5";
        m_impl->status.unavailableReason = outError;
        return false;
    }

    const LocatedFfxDlls dlls = LocateFfxDlls(searchDir);
    m_impl->status.dllPresent = dlls.loaderFound && dlls.denoiserFound && dlls.signaturesValid;
    m_impl->status.dllPath    = dlls.loaderFound ? WideToUtf8(dlls.loaderPath) : std::string();

    RtGpuDenoiserCaps effectiveCaps = gpuCaps;
    if (!CheckDeviceSupportsSm66(device)) {
        effectiveCaps.supportsSm66 = false;
    }

    const HardwareGateResult gate = EvaluateHardwareGate(
        effectiveCaps, dlls.loaderFound, dlls.denoiserFound, dlls.signaturesValid);
    if (!gate.passed) {
        m_impl->status.hardwareSupported = false;
        m_impl->status.unavailableReason = gate.reason;
        outError = gate.reason;
        return false;
    }

    HMODULE mod = LoadLibraryW(dlls.loaderPath.c_str());
    if (!mod) {
        std::ostringstream oss;
        oss << "Failed to load amd_fidelityfx_loader_dx12.dll (Win32 error " << GetLastError() << ")";
        outError = oss.str();
        m_impl->status.unavailableReason = outError;
        return false;
    }

    FfxDynamicApi api{};
    if (!LoadFfxApiFunctions(mod, api)) {
        FreeLibrary(mod);
        outError = "amd_fidelityfx_loader_dx12.dll missing required FFX API exports";
        m_impl->status.unavailableReason = outError;
        return false;
    }

    // Configure denoiser debug logging callback (warnings/errors -> OutputDebugStringW).
    ffxConfigureDescGlobalDebug dbg{};
    dbg.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG;
    dbg.effectId    = FFX_API_EFFECT_ID_DENOISER;
    dbg.fpMessage   = &FfxGlobalLogCallback;
    dbg.debugLevel  = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_ERRORS | FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_WARNINGS;
    const ffxReturnCode_t dbgRc = api.configure(nullptr, &dbg.header);

    // Live ffxQuery capability check against this ID3D12Device5.
    const FfxVersionQueryResult ver = QueryDenoiserVersions(api, device);
    if (ver.returnCode != FFX_API_RETURN_OK || ver.count == 0u) {
        if (dbgRc == FFX_API_RETURN_OK) {
            ffxConfigureDescGlobalDebug silence{};
            silence.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG;
            silence.effectId    = FFX_API_EFFECT_ID_DENOISER;
            silence.fpMessage   = nullptr;
            silence.debugLevel  = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_SILENCE;
            (void)api.configure(nullptr, &silence.header);
        }
        FreeLibrary(mod);
        outError = "AMD FSR Ray Regeneration provider unavailable on this GPU/driver (requires RX 9000 RDNA 4+ & Adrenalin driver)";
        m_impl->status.hardwareSupported = false;
        m_impl->status.unavailableReason = outError;
        return false;
    }

    m_impl->device             = device;
    m_impl->loaderModule       = mod;
    m_impl->api                = api;
    m_impl->loaderPathW        = dlls.loaderPath;
    m_impl->debugCallbackArmed = (dbgRc == FFX_API_RETURN_OK);
    m_impl->providerVersion    = (!ver.versionNames.empty() && !ver.versionNames.front().empty())
        ? ver.versionNames.front() : "1.2.1";

    m_impl->status.hardwareSupported = true;
    m_impl->status.initialized       = true;
    m_impl->status.sdkVersion        = m_impl->providerVersion;
    m_impl->status.unavailableReason.clear();
    return true;
}

bool RtFsrRrBackend::EnsureFeature(
    ID3D12GraphicsCommandList4* /*cmdList*/,
    uint32_t renderWidth,
    uint32_t renderHeight,
    uint32_t /*outputWidth*/,
    uint32_t /*outputHeight*/,
    RtAiDenoiserQuality /*quality*/,
    bool /*reversedDepth*/,
    uint32_t signalMask,
    std::string& outError) {

    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    outError.clear();

    if (!m_impl->status.initialized || !m_impl->device || !m_impl->api.IsComplete()) {
        outError = m_impl->status.unavailableReason.empty()
            ? "RtFsrRrBackend::EnsureFeature: backend not initialized"
            : m_impl->status.unavailableReason;
        return false;
    }

    if (renderWidth == 0u || renderHeight == 0u) {
        outError = "RtFsrRrBackend::EnsureFeature: invalid zero render dimensions";
        return false;
    }

    const uint32_t effectiveMask = (signalMask != RT_AI_DENOISE_SIGNAL_NONE)
        ? signalMask
        : RT_AI_DENOISE_SIGNAL_ALL_OPAQUE;
    const uint32_t ffxSignals = MapRtSignalMaskToFfx(effectiveMask);
    if (ffxSignals == FFX_DENOISER_SIGNAL_NONE) {
        outError = "RtFsrRrBackend::EnsureFeature: signalMask mapped to zero FSR-RR signals";
        return false;
    }

    // Fast path: reuse active context when resolution & signal set are unchanged.
    if (m_impl->context != nullptr &&
        m_impl->maxRenderWidth == renderWidth &&
        m_impl->maxRenderHeight == renderHeight &&
        m_impl->activeFfxSignalFlags == ffxSignals) {
        return true;
    }

    // Caller guarantees GPU idle before resolution / feature recreation (IRtAiDenoiserBackend contract).
    m_impl->DestroyContextLocked();

    ffxCreateBackendDX12Desc dx12Desc{};
    dx12Desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    dx12Desc.device      = m_impl->device.Get();

    ffxCreateContextDescDenoiser createDesc{};
    createDesc.header.type             = FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER;
    createDesc.header.pNext            = &dx12Desc.header;
    createDesc.version                 = FFX_DENOISER_VERSION;
    createDesc.maxRenderSize           = {renderWidth, renderHeight};
    createDesc.signalFlags             = ffxSignals;
    createDesc.checkerboardSignalFlags = FFX_DENOISER_SIGNAL_NONE; // 1:1 native full-res
    createDesc.flags                   = 0u;

    ffxContext newCtx = nullptr;
    const ffxReturnCode_t rc = m_impl->api.createContext(&newCtx, &createDesc.header, nullptr);
    if (rc != FFX_API_RETURN_OK || newCtx == nullptr) {
        std::ostringstream oss;
        oss << "ffxCreateContext(DENOISER " << renderWidth << "x" << renderHeight
            << ", signals=0x" << std::hex << ffxSignals << std::dec
            << ") failed: " << FfxReturnCodeName(rc) << " (" << rc << ")";
        outError = oss.str();
        m_impl->status.featureReady      = false;
        m_impl->status.unavailableReason = outError;
        return false;
    }

    m_impl->context              = newCtx;
    m_impl->maxRenderWidth       = renderWidth;
    m_impl->maxRenderHeight      = renderHeight;
    m_impl->activeRtSignalMask   = effectiveMask;
    m_impl->activeFfxSignalFlags = ffxSignals;
    m_impl->hasDispatchedOnce    = false;
    m_impl->forceResetNextFrame  = true;

    // Query active provider version string (e.g. "1.2.1" or driver-provided "1.2.x *").
    ffxQueryGetProviderVersion provVer{};
    provVer.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (m_impl->api.query(&m_impl->context, &provVer.header) == FFX_API_RETURN_OK &&
        provVer.versionName != nullptr && provVer.versionName[0] != '\0') {
        m_impl->providerVersion  = provVer.versionName;
        m_impl->status.sdkVersion = m_impl->providerVersion;
    }

    // Query actual GPU VRAM usage for truthful UI / diagnostics reporting.
    FfxApiEffectMemoryUsage memUsage{};
    ffxQueryDescDenoiserGetGPUMemoryUsage memQuery{};
    memQuery.header.type             = FFX_API_QUERY_DESC_TYPE_DENOISER_GPU_MEMORY_USAGE;
    memQuery.device                  = m_impl->device.Get();
    memQuery.maxRenderSize           = {renderWidth, renderHeight};
    memQuery.signalFlags             = ffxSignals;
    memQuery.checkerboardSignalFlags = FFX_DENOISER_SIGNAL_NONE;
    memQuery.flags                   = 0u;
    memQuery.gpuMemoryUsage          = &memUsage;
    if (m_impl->api.query(&m_impl->context, &memQuery.header) == FFX_API_RETURN_OK) {
        m_impl->status.vramBytes = memUsage.totalUsageInBytes;
    }

    m_impl->ApplyTuningLocked();

    m_impl->status.featureReady = true;
    m_impl->status.activeWidth  = renderWidth;
    m_impl->status.activeHeight = renderHeight;
    m_impl->status.unavailableReason.clear();
    return true;
}

bool RtFsrRrBackend::Evaluate(
    ID3D12GraphicsCommandList4* cmdList,
    const RtAiDenoiserInputs& inputs,
    std::string& outError) {

    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    outError.clear();

    // Always restore caller's unified bindless descriptor heap on exit (even on error!).
    ScopeDescriptorHeapRestore heapRestore{cmdList, inputs.restoreDescriptorHeap};

    if (!m_impl->status.initialized || !m_impl->status.featureReady ||
        m_impl->context == nullptr || !m_impl->api.dispatch) {
        outError = "RtFsrRrBackend::Evaluate: FSR-RR feature context not ready";
        m_impl->status.lastFrameSucceeded = false;
        return false;
    }

    if (!cmdList) {
        outError = "RtFsrRrBackend::Evaluate: null command list";
        m_impl->status.lastFrameSucceeded = false;
        return false;
    }

    if (inputs.width == 0u || inputs.height == 0u ||
        inputs.width > m_impl->maxRenderWidth || inputs.height > m_impl->maxRenderHeight) {
        std::ostringstream oss;
        oss << "RtFsrRrBackend::Evaluate: renderSize " << inputs.width << "x" << inputs.height
            << " exceeds context maxRenderSize " << m_impl->maxRenderWidth << "x" << m_impl->maxRenderHeight;
        outError = oss.str();
        m_impl->status.lastFrameSucceeded = false;
        return false;
    }

    // Validate required common guides.
    ID3D12Resource* linearDepthRes = inputs.packedLinearDepth ? inputs.packedLinearDepth : inputs.gbufViewZ;
    ID3D12Resource* motionVecRes   = inputs.packedMotionVectors3D;
    ID3D12Resource* normalsRes     = inputs.packedNormalsOct10A2;
    if (!linearDepthRes || !motionVecRes || !normalsRes) {
        outError = "RtFsrRrBackend::Evaluate: missing required guide texture (linearDepth/motionVectors3D/normalsOct10A2)";
        m_impl->status.lastFrameSucceeded = false;
        return false;
    }

    const uint32_t sigs = m_impl->activeFfxSignalFlags;
    const bool needsDiffuseAlbedo =
        (sigs & (FFX_DENOISER_SIGNAL_DIRECT_DIFFUSE |
                 FFX_DENOISER_SIGNAL_INDIRECT_DIFFUSE |
                 FFX_DENOISER_SIGNAL_DOMINANT_LIGHT_VISIBILITY)) != 0u;
    const bool needsSpecAlbedo =
        (sigs & (FFX_DENOISER_SIGNAL_DIRECT_SPECULAR |
                 FFX_DENOISER_SIGNAL_INDIRECT_SPECULAR |
                 FFX_DENOISER_SIGNAL_DOMINANT_LIGHT_VISIBILITY)) != 0u;

    if (needsDiffuseAlbedo && !inputs.packedDiffuseAlbedo) {
        outError = "RtFsrRrBackend::Evaluate: missing packedDiffuseAlbedo for enabled diffuse/dominant-light signals";
        m_impl->status.lastFrameSucceeded = false;
        return false;
    }
    if (needsSpecAlbedo && !inputs.packedSpecularAlbedo) {
        outError = "RtFsrRrBackend::Evaluate: missing packedSpecularAlbedo for enabled specular/dominant-light signals";
        m_impl->status.lastFrameSucceeded = false;
        return false;
    }

    // Build head ffxDispatchDescDenoiser (all chained structs remain alive across ffxDispatch).
    ffxDispatchDescDenoiser dispatchDesc{};
    dispatchDesc.header.type  = FFX_API_DISPATCH_DESC_TYPE_DENOISER;
    dispatchDesc.commandList  = cmdList;

    // Resource states match RtAiDenoiser.h contract:
    //   - Inputs:  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE == FFX_API_RESOURCE_STATE_COMPUTE_READ
    //   - Outputs: D3D12_RESOURCE_STATE_UNORDERED_ACCESS          == FFX_API_RESOURCE_STATE_UNORDERED_ACCESS
    dispatchDesc.linearDepth   = ffxApiGetResourceDX12(linearDepthRes, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    dispatchDesc.motionVectors = ffxApiGetResourceDX12(motionVecRes,   FFX_API_RESOURCE_STATE_COMPUTE_READ);
    dispatchDesc.normals       = ffxApiGetResourceDX12(normalsRes,     FFX_API_RESOURCE_STATE_COMPUTE_READ);
    if (needsDiffuseAlbedo) {
        dispatchDesc.diffuseAlbedo  = ffxApiGetResourceDX12(inputs.packedDiffuseAlbedo,  FFX_API_RESOURCE_STATE_COMPUTE_READ);
    }
    if (needsSpecAlbedo) {
        dispatchDesc.specularAlbedo = ffxApiGetResourceDX12(inputs.packedSpecularAlbedo, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    }

    // Motion vectors packed in UV space (RG = PrevUV - CurrUV, B = PrevViewZ - CurrViewZ).
    dispatchDesc.motionVectorScale = {1.0f, 1.0f, 1.0f};
    dispatchDesc.jitterOffsets     = {inputs.jitterOffsetX, inputs.jitterOffsetY}; // 0 for 1:1 native CS2

    if (inputs.hasExplicitCameraMatrices) {
        std::memcpy(&dispatchDesc.view,       &inputs.worldToView, sizeof(FfxApiMatrix4x4));
        std::memcpy(&dispatchDesc.projection, &inputs.viewToClip,  sizeof(FfxApiMatrix4x4));
        dispatchDesc.cameraPositionDelta = {
            inputs.cameraPosDeltaPrevMinusCurr.x,
            inputs.cameraPosDeltaPrevMinusCurr.y,
            inputs.cameraPosDeltaPrevMinusCurr.z,
        };
    } else {
        BuildFallbackFfxCameraMatrices(
            inputs.frameParams, inputs.reversedDepth, dispatchDesc.view, dispatchDesc.projection);
        dispatchDesc.cameraPositionDelta = {
            inputs.frameParams.prevCameraPosAndDt.x - inputs.frameParams.cameraPosAndTime.x,
            inputs.frameParams.prevCameraPosAndDt.y - inputs.frameParams.cameraPosAndTime.y,
            inputs.frameParams.prevCameraPosAndDt.z - inputs.frameParams.cameraPosAndTime.z,
        };
    }

    const float minDepth = (std::isfinite(inputs.linearDepthMin) && inputs.linearDepthMin >= 0.0f)
        ? inputs.linearDepthMin : 0.01f;
    float maxDepth = std::isfinite(inputs.linearDepthMax) ? inputs.linearDepthMax : 40000.0f;
    if (maxDepth <= minDepth) {
        maxDepth = minDepth + 1000.0f;
    }
    dispatchDesc.linearDepthBounds = {minDepth, maxDepth};
    dispatchDesc.renderSize        = {inputs.width, inputs.height};

    // Temporal reset & monotonic frame index handling:
    //   - Reset explicitly on camera cut / resize / map switch / first frame / non-contiguous frameIndex.
    //   - Temporal History Guard: secondary/extra passes never pollute primary history.
    const bool frameJumped = m_impl->hasDispatchedOnce &&
                             (inputs.frameIndex != m_impl->lastInputFrameIndex + 1u);
    const bool isExtraOrSecondary = (inputs.passOrdinal != 0u) || inputs.isExtraPass;
    const bool doReset = inputs.resetHistory || m_impl->forceResetNextFrame || frameJumped || isExtraOrSecondary;

    const uint32_t dispatchFrameIdx = m_impl->hasDispatchedOnce ? (m_impl->ffxFrameIndex + 1u) : 0u;
    dispatchDesc.frameIndex = dispatchFrameIdx;

    // RtAiDenoiserPack.hlsl outputs linear (non-sqrt-encoded) diffuse & specular albedo.
    dispatchDesc.flags = FFX_DENOISER_DISPATCH_NON_ENCODED_ALBEDO;
    if (doReset) {
        dispatchDesc.flags |= FFX_DENOISER_DISPATCH_RESET;
    }

    // Chain EVERY signal enabled at context creation (strict AMD precondition: passed iff enabled).
    ffxDispatchDescHeader* tail = &dispatchDesc.header;
    auto linkDesc = [&tail](ffxDispatchDescHeader& hdr) noexcept {
        hdr.pNext   = nullptr;
        tail->pNext = &hdr;
        tail        = &hdr;
    };

    std::array<D3D12_RESOURCE_BARRIER, 5> uavBarriers{};
    UINT uavBarrierCount = 0u;
    auto addOutputUavBarrier = [&](ID3D12Resource* res) noexcept {
        if (res && uavBarrierCount < uavBarriers.size()) {
            D3D12_RESOURCE_BARRIER& b = uavBarriers[uavBarrierCount++];
            b.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            b.Flags         = D3D12_RESOURCE_BARRIER_FLAG_NONE;
            b.UAV.pResource = res;
        }
    };

    ffxDispatchDescDenoiserDirectDiffuse    descDirectDiffuse{};
    ffxDispatchDescDenoiserDirectSpecular   descDirectSpecular{};
    ffxDispatchDescDenoiserIndirectDiffuse  descIndirectDiffuse{};
    ffxDispatchDescDenoiserIndirectSpecular descIndirectSpecular{};
    ffxDispatchDescDenoiserDominantLight    descDominantLight{};

    if ((sigs & FFX_DENOISER_SIGNAL_DIRECT_DIFFUSE) != 0u) {
        if (!inputs.packedDirectDiffuseDemod || !inputs.outDirectDiffuse) {
            outError = "RtFsrRrBackend::Evaluate: DIRECT_DIFFUSE signal missing input/output resource";
            m_impl->status.lastFrameSucceeded = false;
            return false;
        }
        descDirectDiffuse.header.type               = FFX_API_DISPATCH_DESC_TYPE_DENOISER_DIRECT_DIFFUSE;
        descDirectDiffuse.signal.input              = ffxApiGetResourceDX12(inputs.packedDirectDiffuseDemod, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        descDirectDiffuse.signal.output             = ffxApiGetResourceDX12(inputs.outDirectDiffuse,         FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        descDirectDiffuse.signal.checkerboardOrigin = 0u;
        linkDesc(descDirectDiffuse.header);
        addOutputUavBarrier(inputs.outDirectDiffuse);
    }

    if ((sigs & FFX_DENOISER_SIGNAL_DIRECT_SPECULAR) != 0u) {
        if (!inputs.packedDirectSpecularDemod || !inputs.outDirectSpecular) {
            outError = "RtFsrRrBackend::Evaluate: DIRECT_SPECULAR signal missing input/output resource";
            m_impl->status.lastFrameSucceeded = false;
            return false;
        }
        descDirectSpecular.header.type               = FFX_API_DISPATCH_DESC_TYPE_DENOISER_DIRECT_SPECULAR;
        descDirectSpecular.signal.input              = ffxApiGetResourceDX12(inputs.packedDirectSpecularDemod, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        descDirectSpecular.signal.output             = ffxApiGetResourceDX12(inputs.outDirectSpecular,         FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        descDirectSpecular.signal.checkerboardOrigin = 0u;
        linkDesc(descDirectSpecular.header);
        addOutputUavBarrier(inputs.outDirectSpecular);
    }

    if ((sigs & FFX_DENOISER_SIGNAL_INDIRECT_DIFFUSE) != 0u) {
        if (!inputs.packedIndirectDiffuseHit || !inputs.outIndirectDiffuse) {
            outError = "RtFsrRrBackend::Evaluate: INDIRECT_DIFFUSE signal missing input/output resource";
            m_impl->status.lastFrameSucceeded = false;
            return false;
        }
        descIndirectDiffuse.header.type               = FFX_API_DISPATCH_DESC_TYPE_DENOISER_INDIRECT_DIFFUSE;
        descIndirectDiffuse.signal.input              = ffxApiGetResourceDX12(inputs.packedIndirectDiffuseHit, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        descIndirectDiffuse.signal.output             = ffxApiGetResourceDX12(inputs.outIndirectDiffuse,       FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        descIndirectDiffuse.signal.checkerboardOrigin = 0u;
        linkDesc(descIndirectDiffuse.header);
        addOutputUavBarrier(inputs.outIndirectDiffuse);
    }

    if ((sigs & FFX_DENOISER_SIGNAL_INDIRECT_SPECULAR) != 0u) {
        if (!inputs.packedIndirectSpecWorldHit || !inputs.outIndirectSpecular) {
            outError = "RtFsrRrBackend::Evaluate: INDIRECT_SPECULAR signal missing input/output resource";
            m_impl->status.lastFrameSucceeded = false;
            return false;
        }
        descIndirectSpecular.header.type               = FFX_API_DISPATCH_DESC_TYPE_DENOISER_INDIRECT_SPECULAR;
        descIndirectSpecular.signal.input              = ffxApiGetResourceDX12(inputs.packedIndirectSpecWorldHit, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        descIndirectSpecular.signal.output             = ffxApiGetResourceDX12(inputs.outIndirectSpecular,        FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        descIndirectSpecular.signal.checkerboardOrigin = 0u;
        linkDesc(descIndirectSpecular.header);
        addOutputUavBarrier(inputs.outIndirectSpecular);
    }

    if ((sigs & FFX_DENOISER_SIGNAL_DOMINANT_LIGHT_VISIBILITY) != 0u) {
        if (!inputs.packedDominantLightHitDist || !inputs.outSunVis) {
            outError = "RtFsrRrBackend::Evaluate: DOMINANT_LIGHT_VISIBILITY signal missing input/output resource";
            m_impl->status.lastFrameSucceeded = false;
            return false;
        }
        // Normalize sunDirToLight and negate: FFX expects propagation direction FROM light TO target.
        float sx = inputs.sunDirToLight.x;
        float sy = inputs.sunDirToLight.y;
        float sz = inputs.sunDirToLight.z;
        const float sLen = std::sqrt(sx * sx + sy * sy + sz * sz);
        if (!std::isfinite(sLen) || sLen < 1e-6f) {
            sx = 0.0f;
            sy = 0.0f;
            sz = 1.0f;
        } else {
            sx /= sLen;
            sy /= sLen;
            sz /= sLen;
        }
        const float tanHalf = std::isfinite(inputs.tanSunHalfAngle)
            ? std::clamp(inputs.tanSunHalfAngle, 1e-4f, 0.5f)
            : 0.00465f;

        descDominantLight.header.type               = FFX_API_DISPATCH_DESC_TYPE_DENOISER_DOMINANT_LIGHT;
        descDominantLight.signal.input              = ffxApiGetResourceDX12(inputs.packedDominantLightHitDist, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        descDominantLight.signal.output             = ffxApiGetResourceDX12(inputs.outSunVis,                  FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        descDominantLight.signal.checkerboardOrigin = 0u;
        descDominantLight.direction                 = {-sx, -sy, -sz};
        descDominantLight.emission                  = {
            (std::isfinite(inputs.sunEmission.x) && inputs.sunEmission.x > 0.0f) ? inputs.sunEmission.x : 0.0f,
            (std::isfinite(inputs.sunEmission.y) && inputs.sunEmission.y > 0.0f) ? inputs.sunEmission.y : 0.0f,
            (std::isfinite(inputs.sunEmission.z) && inputs.sunEmission.z > 0.0f) ? inputs.sunEmission.z : 0.0f,
        };
        descDominantLight.angularRadius             = std::atan(tanHalf);
        linkDesc(descDominantLight.header);
        addOutputUavBarrier(inputs.outSunVis);
    }

    const ffxReturnCode_t rc = m_impl->api.dispatch(&m_impl->context, &dispatchDesc.header);
    if (rc != FFX_API_RETURN_OK) {
        std::ostringstream oss;
        oss << "ffxDispatch(DENOISER) failed: " << FfxReturnCodeName(rc) << " (" << rc << ")";
        outError = oss.str();
        m_impl->status.lastFrameSucceeded = false;
        m_impl->status.active             = false;
        return false;
    }

    // Ensure denoised UAV writes are visible before downstream CompositeFsrRrOutputCS transitions/reads.
    if (uavBarrierCount > 0u) {
        cmdList->ResourceBarrier(uavBarrierCount, uavBarriers.data());
    }

    m_impl->ffxFrameIndex        = dispatchFrameIdx;
    m_impl->lastInputFrameIndex  = inputs.frameIndex;
    m_impl->hasDispatchedOnce    = true;
    m_impl->forceResetNextFrame  = isExtraOrSecondary; // If extra pass ran, force clean reset on next primary frame
    m_impl->status.active             = true;
    m_impl->status.lastFrameSucceeded = true;
    m_impl->status.unavailableReason.clear();
    return true;
}

void RtFsrRrBackend::ResetHistory() {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    m_impl->forceResetNextFrame = true;
}

void RtFsrRrBackend::Shutdown() {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    m_impl->ShutdownLocked();
}

void RtFsrRrBackend::ReleaseFeature() {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    m_impl->DestroyContextLocked();
}

RtAiDenoiserBackendStatus RtFsrRrBackend::GetStatus() const {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    return m_impl->status;
}

void RtFsrRrBackend::SetTuningConfig(const RtFsrRrTuningConfig& cfg) {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    m_impl->tuning = cfg;
    m_impl->ApplyTuningLocked();
}

RtFsrRrTuningConfig RtFsrRrBackend::TuningConfig() const {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mutex);
    return m_impl->tuning;
}

} // namespace Filmmaker::RtLighting
