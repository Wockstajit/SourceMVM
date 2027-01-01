// ============================================================================
// RtAiDenoiser.cpp — Unified AI Denoiser Router, Hardware Auto-Selector &
// SM 6.5 Input-Packing / Re-Composite Orchestrator (v19)
//
// Compiles cleanly under /std:c++17 /W4 /WX with <windows.h> (no NOMINMAX).
// ============================================================================

#include "RtAiDenoiser.h"
#include "RtDlssDownload.h"
#include "RtGBufferMath.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <sstream>

namespace Filmmaker::RtLighting {
namespace {

using Microsoft::WRL::ComPtr;

std::string WideToUtf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::string ToLowerAscii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool ContainsAscii(const std::string& haystackLower, const char* needleLower) {
    return haystackLower.find(needleLower) != std::string::npos;
}

std::string JsonEscape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8u);
    for (unsigned char ch : in) {
        switch (ch) {
        case '\"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if (ch >= 0x20u) out.push_back(static_cast<char>(ch));
            break;
        }
    }
    return out;
}

std::string FormatHr(HRESULT hr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << static_cast<uint32_t>(hr);
    return oss.str();
}

constexpr uint32_t AlignUp256(uint32_t v) noexcept {
    return (v + 255u) & ~255u;
}

struct TrackedTex2D {
    ComPtr<ID3D12Resource> res;
    DXGI_FORMAT            format = DXGI_FORMAT_UNKNOWN;
    uint32_t               width  = 0u;
    uint32_t               height = 0u;
    D3D12_RESOURCE_STATES  state  = D3D12_RESOURCE_STATE_COMMON;
    uint64_t               bytes  = 0u;

    void Reset() {
        res.Reset();
        format = DXGI_FORMAT_UNKNOWN;
        width  = 0u;
        height = 0u;
        state  = D3D12_RESOURCE_STATE_COMMON;
        bytes  = 0u;
    }
};

uint32_t BytesPerPixel(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8u;
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:     return 4u;
    case DXGI_FORMAT_R16_FLOAT:          return 2u;
    case DXGI_FORMAT_R8_UINT:            return 1u;
    default:                             return 4u;
    }
}

DXGI_FORMAT ResolveSrvFormat(DXGI_FORMAT resFmt, DXGI_FORMAT fallbackFmt) noexcept {
    switch (resFmt) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32_TYPELESS:          return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_D32_FLOAT:             return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16_TYPELESS:          return DXGI_FORMAT_R16_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:       return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R8_TYPELESS:           return DXGI_FORMAT_R8_UINT;
    case DXGI_FORMAT_UNKNOWN:               return fallbackFmt;
    default:                                return resFmt;
    }
}

DXGI_FORMAT ResolveUavFormat(DXGI_FORMAT resFmt) noexcept {
    switch (resFmt) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:   return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32_TYPELESS:          return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16_TYPELESS:          return DXGI_FORMAT_R16_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:       return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
    default:                                return resFmt;
    }
}

bool CreateTex2D(
    ID3D12Device* device,
    uint32_t w,
    uint32_t h,
    DXGI_FORMAT fmt,
    D3D12_RESOURCE_FLAGS flags,
    D3D12_RESOURCE_STATES initState,
    const wchar_t* debugName,
    TrackedTex2D& out,
    std::string& outErr)
{
    out.Reset();
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width            = w;
    rd.Height           = h;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels        = 1u;
    rd.Format           = fmt;
    rd.SampleDesc.Count = 1u;
    rd.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags            = flags;

    const HRESULT hr = device->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd, initState, nullptr, IID_PPV_ARGS(&out.res));
    if (FAILED(hr)) {
        outErr = "RtAiDenoiser: CreateCommittedResource failed (" + FormatHr(hr) + ")";
        return false;
    }
    if (debugName && *debugName) {
        out.res->SetName(debugName);
    }
    out.format = fmt;
    out.width  = w;
    out.height = h;
    out.state  = initState;
    out.bytes  = uint64_t(w) * uint64_t(h) * uint64_t(BytesPerPixel(fmt));
    return true;
}

D3D12_RESOURCE_BARRIER MakeTransition(
    ID3D12Resource* res,
    D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after) noexcept
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource   = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter  = after;
    return b;
}

D3D12_RESOURCE_BARRIER MakeUavBarrier(ID3D12Resource* res = nullptr) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    return b;
}

void PushTransitionIfNeeded(
    TrackedTex2D& tex,
    D3D12_RESOURCE_STATES target,
    std::vector<D3D12_RESOURCE_BARRIER>& barriers)
{
    if (!tex.res || tex.state == target) return;
    barriers.push_back(MakeTransition(tex.res.Get(), tex.state, target));
    tex.state = target;
}

void FlushBarriers(ID3D12GraphicsCommandList* cmd, std::vector<D3D12_RESOURCE_BARRIER>& barriers) {
    if (!barriers.empty()) {
        cmd->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        barriers.clear();
    }
}

void Normalize3(float& x, float& y, float& z, float fx, float fy, float fz) noexcept {
    const float l2 = x * x + y * y + z * z;
    if (!std::isfinite(l2) || l2 <= 1e-10f) {
        x = fx; y = fy; z = fz;
        return;
    }
    const float inv = 1.0f / std::sqrt(l2);
    x *= inv; y *= inv; z *= inv;
}

// ----------------------------------------------------------------------------
// NVIDIA & AMD PCI Device ID + Adapter Name Architecture Classifiers
// ----------------------------------------------------------------------------
void ClassifyNvidiaGpu(
    uint32_t deviceId,
    const std::string& lowerName,
    RtGpuArchTier& outTier,
    bool& outHasTensorCores)
{
    outTier           = RtGpuArchTier::Unknown;
    outHasTensorCores = false;

    const bool nameSaysGtx = ContainsAscii(lowerName, "gtx ");
    const bool nameSaysRtx = ContainsAscii(lowerName, "rtx") || ContainsAscii(lowerName, "titan rtx");

    // 1. Authoritative PCI Device ID ranges (NVIDIA desktop, laptop, workstation)
    if (deviceId >= 0x3000u) {
        outTier           = RtGpuArchTier::NvidiaFuture;
        outHasTensorCores = !nameSaysGtx;
    } else if (deviceId >= 0x2900u && deviceId <= 0x2FFFu) {
        // Blackwell: GB100/GB102 (0x29xx), GB202/203/205/206/207 (0x2Bxx..0x2Fxx; RTX 5070 = 0x2F04)
        outTier           = RtGpuArchTier::NvidiaBlackwell;
        outHasTensorCores = !nameSaysGtx;
    } else if (deviceId >= 0x2600u && deviceId <= 0x28FFu) {
        // Ada Lovelace: AD102 (0x268x), AD103 (0x270x), AD104 (0x278x), AD106 (0x280x), AD107 (0x288x)
        outTier           = RtGpuArchTier::NvidiaAda;
        outHasTensorCores = !nameSaysGtx;
    } else if ((deviceId >= 0x2200u && deviceId <= 0x25FFu) ||
               (deviceId >= 0x2080u && deviceId <= 0x20FFu)) {
        // Ampere: GA100 (0x208x), GA102 (0x220x), GA103 (0x241x), GA104 (0x248x), GA106 (0x250x), GA107 (0x258x)
        outTier           = RtGpuArchTier::NvidiaAmpere;
        outHasTensorCores = !nameSaysGtx;
    } else if (deviceId >= 0x1E00u && deviceId <= 0x1F7Fu) {
        // Turing RTX: TU102 (0x1E0x), TU104 (0x1E8x), TU106 (0x1F0x) -> RTX 20 / Quadro RTX / Titan RTX
        outTier           = RtGpuArchTier::NvidiaTuring;
        outHasTensorCores = !nameSaysGtx;
    } else if ((deviceId >= 0x1F80u && deviceId <= 0x1FFFu) ||
               (deviceId >= 0x2180u && deviceId <= 0x21FFu)) {
        // Turing GTX / T-series: TU116 / TU117 (GTX 1660 / 1650 / T1000) -> NO Tensor/RT cores
        outTier           = RtGpuArchTier::NvidiaTuring;
        outHasTensorCores = false;
    } else if (deviceId > 0u && deviceId < 0x1E00u) {
        // Pre-Turing: Pascal / Volta / Maxwell / Kepler
        outTier           = RtGpuArchTier::NvidiaPreTuring;
        outHasTensorCores = false;
    }

    // 2. Name fallback / refinement when deviceId is 0 or falls in an unmapped gap
    if (outTier == RtGpuArchTier::Unknown) {
        if (nameSaysGtx) {
            outTier           = ContainsAscii(lowerName, "gtx 16") ? RtGpuArchTier::NvidiaTuring
                                                                    : RtGpuArchTier::NvidiaPreTuring;
            outHasTensorCores = false;
        } else if (ContainsAscii(lowerName, "rtx 60") || ContainsAscii(lowerName, "rtx 70")) {
            outTier           = RtGpuArchTier::NvidiaFuture;
            outHasTensorCores = true;
        } else if (ContainsAscii(lowerName, "rtx 50") || ContainsAscii(lowerName, "blackwell")) {
            outTier           = RtGpuArchTier::NvidiaBlackwell;
            outHasTensorCores = true;
        } else if (ContainsAscii(lowerName, "rtx 40") || ContainsAscii(lowerName, "ada generation")) {
            outTier           = RtGpuArchTier::NvidiaAda;
            outHasTensorCores = true;
        } else if (ContainsAscii(lowerName, "rtx 30") || ContainsAscii(lowerName, "rtx a")) {
            outTier           = RtGpuArchTier::NvidiaAmpere;
            outHasTensorCores = true;
        } else if (ContainsAscii(lowerName, "rtx 20") || ContainsAscii(lowerName, "quadro rtx") ||
                   ContainsAscii(lowerName, "titan rtx")) {
            outTier           = RtGpuArchTier::NvidiaTuring;
            outHasTensorCores = true;
        } else if (nameSaysRtx) {
            // Unrecognized future RTX branding -> conservative Ampere+ assumption only if DXR 1.1 supported
            outTier           = RtGpuArchTier::NvidiaFuture;
            outHasTensorCores = true;
        } else {
            outTier           = RtGpuArchTier::NvidiaPreTuring;
            outHasTensorCores = false;
        }
    }
}

void ClassifyAmdGpu(
    uint32_t deviceId,
    const std::string& lowerName,
    RtGpuArchTier& outTier)
{
    outTier = RtGpuArchTier::Unknown;

    // 1. Authoritative PCI Device ID ranges (AMD Navi / RDNA discrete + APU)
    if (deviceId >= 0x7600u && deviceId <= 0x7FFFu) {
        outTier = RtGpuArchTier::AmdFuture;
    } else if (deviceId >= 0x7550u && deviceId <= 0x75FFu) {
        // RDNA 4 (GFX12): Navi 48 (0x7550..0x755F: RX 9070 XT / 9070 / 9070 GRE / AI PRO R9700)
        //                 Navi 44 (0x7590..0x759F: RX 9060 XT / 9060 / 9050)
        outTier = RtGpuArchTier::AmdRdna4;
    } else if (deviceId >= 0x7440u && deviceId <= 0x749Fu) {
        // RDNA 3 (GFX11): Navi 31 (0x744C: RX 7900 XTX/XT/GRE), Navi 32 (0x747x: RX 7800/7700 XT),
        //                 Navi 33 (0x748x: RX 7600/7600 XT)
        outTier = RtGpuArchTier::AmdRdna3;
    } else if (deviceId == 0x15BFu || deviceId == 0x15C8u || deviceId == 0x150Eu ||
               deviceId == 0x1586u || deviceId == 0x1900u || deviceId == 0x1114u) {
        // RDNA 3 / 3.5 integrated GPUs (Phoenix / Hawk Point / Strix Point / Strix Halo / Krackan)
        outTier = RtGpuArchTier::AmdRdna3;
    } else if ((deviceId >= 0x73A0u && deviceId <= 0x743Fu) ||
               deviceId == 0x164Eu || deviceId == 0x13C0u || deviceId == 0x1681u) {
        // RDNA 2 (GFX10.3): Navi 21/22/23/24 (RX 6950..6400) + Raphael/Rembrandt iGPU (0x13C0 / 0x164E)
        outTier = RtGpuArchTier::AmdRdna2;
    } else if (deviceId > 0u && deviceId < 0x73A0u) {
        outTier = RtGpuArchTier::AmdPreRdna2;
    }

    // 2. Adapter-name check for synthetic/unmapped/future RX 9000+ SKUs
    if (outTier == RtGpuArchTier::Unknown || outTier == RtGpuArchTier::AmdPreRdna2) {
        if (ContainsAscii(lowerName, "rx 90") || ContainsAscii(lowerName, "r9700") ||
            ContainsAscii(lowerName, "rx 9") || ContainsAscii(lowerName, "rdna 4")) {
            outTier = RtGpuArchTier::AmdRdna4;
        } else if (ContainsAscii(lowerName, "rx 10") || ContainsAscii(lowerName, "rdna 5")) {
            outTier = RtGpuArchTier::AmdFuture;
        } else if (ContainsAscii(lowerName, "rx 7") || ContainsAscii(lowerName, "w7") ||
                   ContainsAscii(lowerName, "890m") || ContainsAscii(lowerName, "880m") ||
                   ContainsAscii(lowerName, "780m") || ContainsAscii(lowerName, "760m")) {
            outTier = RtGpuArchTier::AmdRdna3;
        } else if (ContainsAscii(lowerName, "rx 6") || ContainsAscii(lowerName, "w6") ||
                   ContainsAscii(lowerName, "680m") || ContainsAscii(lowerName, "660m")) {
            outTier = RtGpuArchTier::AmdRdna2;
        } else if (outTier == RtGpuArchTier::Unknown) {
            outTier = RtGpuArchTier::AmdPreRdna2;
        }
    }
}

} // namespace

// ============================================================================
// Pure OS / GPU Capability Detection & Camera Matrix Builders
// ============================================================================
bool IsWindows11OrNewer() noexcept {
    // Query RtlGetVersion directly from ntdll.dll so app manifest shims cannot mask Win11 build >= 22000.
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
        if (fn) {
            OSVERSIONINFOW vi{};
            vi.dwOSVersionInfoSize = sizeof(vi);
            if (fn(&vi) == 0) {
                if (vi.dwMajorVersion > 10u) return true;
                if (vi.dwMajorVersion == 10u && vi.dwBuildNumber >= 22000u) return true;
                return false;
            }
        }
    }
    return false;
}

RtGpuDenoiserCaps ClassifyGpuDenoiserCaps(
    uint32_t vendorId,
    uint32_t deviceId,
    const char* adapterName,
    uint64_t dedicatedVideoMemoryBytes,
    bool isWindows11OrNewer,
    bool supportsDxr11,
    bool supportsSm66)
{
    RtGpuDenoiserCaps caps{};
    caps.vendorId                  = vendorId;
    caps.deviceId                  = deviceId;
    caps.dedicatedVideoMemoryBytes = dedicatedVideoMemoryBytes;
    caps.adapterName               = (adapterName && *adapterName) ? adapterName : "Unknown GPU";
    caps.isWindows11OrNewer        = isWindows11OrNewer;
    caps.supportsDxr11             = supportsDxr11;
    caps.supportsSm66              = supportsSm66;
    caps.recommendedAutoBackend    = RtAiDenoiserBackendId::SvgfV2;

    const std::string lowerName = ToLowerAscii(caps.adapterName);

    if (vendorId == static_cast<uint32_t>(RtGpuVendor::MicrosoftWarp) ||
        ContainsAscii(lowerName, "basic render driver") ||
        ContainsAscii(lowerName, "warp")) {
        caps.vendor     = RtGpuVendor::MicrosoftWarp;
        caps.archTier   = RtGpuArchTier::SoftwareWarp;
        caps.archName   = RtGpuArchTierName(caps.archTier);
        caps.autoReason = "Software WARP adapter -> Crisp SVGF v2";
        return caps;
    }

    if (vendorId == static_cast<uint32_t>(RtGpuVendor::Nvidia)) {
        caps.vendor = RtGpuVendor::Nvidia;
        bool hasTensorCores = false;
        ClassifyNvidiaGpu(deviceId, lowerName, caps.archTier, hasTensorCores);
        caps.archName = RtGpuArchTierName(caps.archTier);

        const bool isAmpereOrNewer =
            caps.archTier == RtGpuArchTier::NvidiaAmpere ||
            caps.archTier == RtGpuArchTier::NvidiaAda ||
            caps.archTier == RtGpuArchTier::NvidiaBlackwell ||
            caps.archTier == RtGpuArchTier::NvidiaFuture;
        const bool isTuringRtx =
            caps.archTier == RtGpuArchTier::NvidiaTuring && hasTensorCores;

        caps.autoEligibleDlssRr   = isAmpereOrNewer && hasTensorCores && supportsDxr11;
        caps.manualEligibleDlssRr = (isAmpereOrNewer || isTuringRtx) && hasTensorCores && supportsDxr11;

        if (caps.autoEligibleDlssRr) {
            caps.recommendedAutoBackend = RtAiDenoiserBackendId::DlssRayReconstruction;
            caps.autoReason = "Auto: " + caps.adapterName + " (" + caps.archName + " >= RTX 30) -> DLSS Ray Reconstruction";
        } else if (isTuringRtx) {
            caps.recommendedAutoBackend = RtAiDenoiserBackendId::SvgfV2;
            caps.autoReason = "Auto: " + caps.adapterName + " (RTX 20 Turing uses SVGF v2 in Auto; DLSS-RR available manually)";
        } else {
            caps.recommendedAutoBackend = RtAiDenoiserBackendId::SvgfV2;
            caps.autoReason = "Auto: " + caps.adapterName + " (" + caps.archName + ") -> Crisp SVGF v2 (DLSS-RR requires RTX 30+)";
        }
        return caps;
    }

    if (vendorId == static_cast<uint32_t>(RtGpuVendor::Amd)) {
        caps.vendor = RtGpuVendor::Amd;
        ClassifyAmdGpu(deviceId, lowerName, caps.archTier);
        caps.archName = RtGpuArchTierName(caps.archTier);

        const bool isRdna4OrNewer =
            caps.archTier == RtGpuArchTier::AmdRdna4 ||
            caps.archTier == RtGpuArchTier::AmdFuture;

        caps.autoEligibleFsrRr   = isRdna4OrNewer && isWindows11OrNewer && supportsDxr11 && supportsSm66;
        caps.manualEligibleFsrRr = caps.autoEligibleFsrRr;

        if (caps.autoEligibleFsrRr) {
            caps.recommendedAutoBackend = RtAiDenoiserBackendId::FsrRayRegeneration;
            caps.autoReason = "Auto: " + caps.adapterName + " (" + caps.archName + " + Win11) -> FSR Ray Regeneration";
        } else if (isRdna4OrNewer && !isWindows11OrNewer) {
            caps.recommendedAutoBackend = RtAiDenoiserBackendId::SvgfV2;
            caps.autoReason = "Auto: " + caps.adapterName + " (RDNA 4) -> Crisp SVGF v2 (FSR Ray Regeneration requires Windows 11)";
        } else {
            caps.recommendedAutoBackend = RtAiDenoiserBackendId::SvgfV2;
            caps.autoReason = "Auto: " + caps.adapterName + " (" + caps.archName + ") -> Crisp SVGF v2 (FSR-RR requires RX 9000 / RDNA 4+)";
        }
        return caps;
    }

    if (vendorId == static_cast<uint32_t>(RtGpuVendor::Intel)) {
        caps.vendor     = RtGpuVendor::Intel;
        caps.archTier   = RtGpuArchTier::IntelArc;
        caps.archName   = RtGpuArchTierName(caps.archTier);
        caps.autoReason = "Auto: " + caps.adapterName + " (Intel) -> Crisp SVGF v2";
        return caps;
    }

    caps.vendor     = RtGpuVendor::Unknown;
    caps.archTier   = RtGpuArchTier::Unknown;
    caps.archName   = RtGpuArchTierName(caps.archTier);
    caps.autoReason = "Auto: " + caps.adapterName + " -> Crisp SVGF v2";
    return caps;
}

RtGpuDenoiserCaps DetectGpuDenoiserCaps(IDXGIAdapter1* adapter, ID3D12Device* optionalDevice) {
    bool supportsDxr11 = true;
    bool supportsSm66  = true;

    if (optionalDevice) {
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 opts5{};
        if (SUCCEEDED(optionalDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opts5, sizeof(opts5)))) {
            supportsDxr11 = (opts5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1);
        }
        D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_6};
        if (SUCCEEDED(optionalDevice->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))) {
            supportsSm66 = (sm.HighestShaderModel >= D3D_SHADER_MODEL_6_6);
        } else {
            supportsSm66 = false;
        }
    }

    if (!adapter) {
        return ClassifyGpuDenoiserCaps(0u, 0u, "Unknown GPU", 0ull, IsWindows11OrNewer(), supportsDxr11, supportsSm66);
    }

    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc))) {
        return ClassifyGpuDenoiserCaps(0u, 0u, "Unknown GPU", 0ull, IsWindows11OrNewer(), supportsDxr11, supportsSm66);
    }

    const bool isSoft = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u;
    const uint32_t effVendor = isSoft ? static_cast<uint32_t>(RtGpuVendor::MicrosoftWarp) : desc.VendorId;
    const std::string nameUtf8 = WideToUtf8(desc.Description);

    RtGpuDenoiserCaps caps = ClassifyGpuDenoiserCaps(
        effVendor,
        desc.DeviceId,
        nameUtf8.c_str(),
        static_cast<uint64_t>(desc.DedicatedVideoMemory),
        IsWindows11OrNewer(),
        supportsDxr11,
        supportsSm66);
    caps.subSysId = desc.SubSysId;
    caps.revision = desc.Revision;
    return caps;
}

void BuildAiDenoiserCameraMatrices(
    const RtLightingFrameParams& frameParams,
    RtFloat4x4& outWorldToView,
    RtFloat4x4& outViewToClip,
    float farPlane) noexcept
{
    float rx = frameParams.cameraRightAndAspect.x;
    float ry = frameParams.cameraRightAndAspect.y;
    float rz = frameParams.cameraRightAndAspect.z;
    float ux = frameParams.cameraUpAndNear.x;
    float uy = frameParams.cameraUpAndNear.y;
    float uz = frameParams.cameraUpAndNear.z;
    float fx = frameParams.cameraForwardAndFov.x;
    float fy = frameParams.cameraForwardAndFov.y;
    float fz = frameParams.cameraForwardAndFov.z;

    Normalize3(fx, fy, fz, 1.0f, 0.0f, 0.0f);
    Normalize3(rx, ry, rz, 0.0f, -1.0f, 0.0f);
    Normalize3(ux, uy, uz, 0.0f, 0.0f, 1.0f);

    const float px = frameParams.cameraPosAndTime.x;
    const float py = frameParams.cameraPosAndTime.y;
    const float pz = frameParams.cameraPosAndTime.z;

    const float tx = -(rx * px + ry * py + rz * pz);
    const float ty = -(ux * px + uy * py + uz * pz);
    const float tz = -(fx * px + fy * py + fz * pz);

    // Row-major, row-vector (`v_view = v_world * worldToView`, translation in row 3)
    // LH view space: +X = Right, +Y = Up, +Z = Forward (so z_view == +viewZ)
    outWorldToView = {};
    outWorldToView.m[0][0] = rx; outWorldToView.m[0][1] = ux; outWorldToView.m[0][2] = fx; outWorldToView.m[0][3] = 0.0f;
    outWorldToView.m[1][0] = ry; outWorldToView.m[1][1] = uy; outWorldToView.m[1][2] = fy; outWorldToView.m[1][3] = 0.0f;
    outWorldToView.m[2][0] = rz; outWorldToView.m[2][1] = uz; outWorldToView.m[2][2] = fz; outWorldToView.m[2][3] = 0.0f;
    outWorldToView.m[3][0] = tx; outWorldToView.m[3][1] = ty; outWorldToView.m[3][2] = tz; outWorldToView.m[3][3] = 1.0f;

    if (RtCapturedViewToClip(frameParams, outWorldToView, outViewToClip)) return;

    // Fallback for synthetic inputs without a captured perspective matrix.
    const float tanHalfFovY = (std::isfinite(frameParams.cameraForwardAndFov.w) && frameParams.cameraForwardAndFov.w > 1e-4f)
                            ? frameParams.cameraForwardAndFov.w : 0.7002075f;
    const float aspect      = (std::isfinite(frameParams.cameraRightAndAspect.w) && frameParams.cameraRightAndAspect.w > 1e-4f)
                            ? frameParams.cameraRightAndAspect.w : (16.0f / 9.0f);
    const float nearP       = (std::isfinite(frameParams.cameraUpAndNear.w) && frameParams.cameraUpAndNear.w > 1e-3f)
                            ? frameParams.cameraUpAndNear.w : 7.0f;
    const float farP        = (std::isfinite(farPlane) && farPlane > nearP + 1.0f) ? farPlane : 32768.0f;
    const bool  reversedZ   = frameParams.depthParams.z > 0.5f;

    const float sy = 1.0f / tanHalfFovY;
    const float sx = sy / aspect;

    // Row-major, row-vector (`v_clip = v_view * viewToClip`, LH +Z forward, D3D [0..1] depth)
    outViewToClip = {};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            outViewToClip.m[r][c] = 0.0f;

    outViewToClip.m[0][0] = sx;
    outViewToClip.m[1][1] = sy;
    outViewToClip.m[2][3] = 1.0f; // clip.w = +z_view

    if (reversedZ) {
        // nearP -> 1.0, farP -> 0.0
        const float denom = farP - nearP;
        outViewToClip.m[2][2] = -nearP / denom;
        outViewToClip.m[3][2] = (farP * nearP) / denom;
    } else {
        // nearP -> 0.0, farP -> 1.0
        const float denom = farP - nearP;
        outViewToClip.m[2][2] = farP / denom;
        outViewToClip.m[3][2] = -(farP * nearP) / denom;
    }
}

// ============================================================================
// String / Enum Helpers
// ============================================================================
const char* RtAiDenoiserModeName(RtAiDenoiserMode mode) noexcept {
    switch (mode) {
    case RtAiDenoiserMode::Auto:                  return "auto";
    case RtAiDenoiserMode::DlssRayReconstruction: return "dlss_rr";
    case RtAiDenoiserMode::FsrRayRegeneration:    return "fsr_rr";
    case RtAiDenoiserMode::SvgfV2:                return "svgf_v2";
    default:                                      return "auto";
    }
}

const char* RtAiDenoiserModeUiLabel(RtAiDenoiserMode mode) noexcept {
    switch (mode) {
    case RtAiDenoiserMode::Auto:                  return "Auto";
    case RtAiDenoiserMode::DlssRayReconstruction: return "DLSS Ray Reconstruction";
    case RtAiDenoiserMode::FsrRayRegeneration:    return "FSR Ray Regeneration";
    case RtAiDenoiserMode::SvgfV2:                return "Crisp SVGF v2";
    default:                                      return "Auto";
    }
}

bool ParseRtAiDenoiserMode(const std::string& text, RtAiDenoiserMode& outMode) noexcept {
    const std::string s = ToLowerAscii(text);
    if (s == "auto" || s == "default") {
        outMode = RtAiDenoiserMode::Auto;
        return true;
    }
    if (s == "dlss" || s == "dlss_rr" || s == "dlss-rr" || s == "dlssd" || s == "dlss_ray_reconstruction") {
        outMode = RtAiDenoiserMode::DlssRayReconstruction;
        return true;
    }
    if (s == "fsr" || s == "fsr_rr" || s == "fsr-rr" || s == "redstone" || s == "fsr_ray_regeneration") {
        outMode = RtAiDenoiserMode::FsrRayRegeneration;
        return true;
    }
    if (s == "svgf" || s == "svgf_v2" || s == "svgf2" || s == "crisp_svgf" || s == "builtin") {
        outMode = RtAiDenoiserMode::SvgfV2;
        return true;
    }
    return false;
}

const char* RtAiDenoiserBackendName(RtAiDenoiserBackendId id) noexcept {
    switch (id) {
    case RtAiDenoiserBackendId::SvgfV2:                return "svgf_v2";
    case RtAiDenoiserBackendId::DlssRayReconstruction: return "dlss_rr";
    case RtAiDenoiserBackendId::FsrRayRegeneration:    return "fsr_rr";
    case RtAiDenoiserBackendId::None:
    default:                                           return "none";
    }
}

const char* RtAiDenoiserBackendUiLabel(RtAiDenoiserBackendId id) noexcept {
    switch (id) {
    case RtAiDenoiserBackendId::SvgfV2:                return "Crisp SVGF v2";
    case RtAiDenoiserBackendId::DlssRayReconstruction: return "DLSS Ray Reconstruction";
    case RtAiDenoiserBackendId::FsrRayRegeneration:    return "FSR Ray Regeneration";
    case RtAiDenoiserBackendId::None:
    default:                                           return "None";
    }
}

const char* RtAiDenoiserQualityName(RtAiDenoiserQuality quality) noexcept {
    switch (quality) {
    case RtAiDenoiserQuality::DlaaNative:       return "dlaa";
    case RtAiDenoiserQuality::Quality:          return "quality";
    case RtAiDenoiserQuality::Balanced:         return "balanced";
    case RtAiDenoiserQuality::Performance:      return "performance";
    case RtAiDenoiserQuality::UltraPerformance: return "ultra_performance";
    default:                                    return "dlaa";
    }
}

bool ParseRtAiDenoiserQuality(const std::string& text, RtAiDenoiserQuality& outQuality) noexcept {
    const std::string s = ToLowerAscii(text);
    if (s == "dlaa" || s == "native" || s == "dlaa_native" || s == "1:1") {
        outQuality = RtAiDenoiserQuality::DlaaNative;
        return true;
    }
    if (s == "quality" || s == "q") {
        outQuality = RtAiDenoiserQuality::Quality;
        return true;
    }
    if (s == "balanced" || s == "b") {
        outQuality = RtAiDenoiserQuality::Balanced;
        return true;
    }
    if (s == "performance" || s == "perf" || s == "p") {
        outQuality = RtAiDenoiserQuality::Performance;
        return true;
    }
    if (s == "ultra_performance" || s == "ultra_perf" || s == "up") {
        outQuality = RtAiDenoiserQuality::UltraPerformance;
        return true;
    }
    return false;
}

const char* RtGpuArchTierName(RtGpuArchTier tier) noexcept {
    switch (tier) {
    case RtGpuArchTier::NvidiaPreTuring: return "NVIDIA Pre-Turing";
    case RtGpuArchTier::NvidiaTuring:    return "NVIDIA Turing (RTX 20 / GTX 16)";
    case RtGpuArchTier::NvidiaAmpere:    return "NVIDIA Ampere (RTX 30)";
    case RtGpuArchTier::NvidiaAda:       return "NVIDIA Ada (RTX 40)";
    case RtGpuArchTier::NvidiaBlackwell: return "NVIDIA Blackwell (RTX 50)";
    case RtGpuArchTier::NvidiaFuture:    return "NVIDIA RTX (Future)";
    case RtGpuArchTier::AmdPreRdna2:     return "AMD Pre-RDNA 2";
    case RtGpuArchTier::AmdRdna2:        return "AMD RDNA 2 (RX 6000)";
    case RtGpuArchTier::AmdRdna3:        return "AMD RDNA 3 (RX 7000)";
    case RtGpuArchTier::AmdRdna4:        return "AMD RDNA 4 (RX 9000)";
    case RtGpuArchTier::AmdFuture:       return "AMD RDNA (Future)";
    case RtGpuArchTier::IntelArc:        return "Intel Arc";
    case RtGpuArchTier::SoftwareWarp:    return "Microsoft WARP";
    case RtGpuArchTier::Unknown:
    default:                             return "Unknown";
    }
}

// ============================================================================
// RtAiDenoiser::Impl
// ============================================================================
struct RtAiDenoiser::Impl {
    static constexpr uint32_t kSrvCount      = 20u;
    static constexpr uint32_t kUavCount      = 10u;
    static constexpr uint32_t kPackCbStride  = 256u;
    static constexpr uint32_t kFrameCbStride = AlignUp256(sizeof(RtLightingFrameParams)); // 768 B

    mutable std::mutex mutex;

    ComPtr<ID3D12Device5>       device;
    ComPtr<ID3D12CommandQueue>  cmdQueue;
    ComPtr<ID3D12RootSignature> rootSig;
    ComPtr<ID3D12PipelineState> packDlssPso;
    ComPtr<ID3D12PipelineState> packFsrPso;
    ComPtr<ID3D12PipelineState> compositeFsrPso;
    ComPtr<ID3D12PipelineState> finalizeDlssPso;

    // Descriptor heap (external unified BindlessHeap slice OR private standalone heap)
    ComPtr<ID3D12DescriptorHeap> privateHeap;
    ID3D12DescriptorHeap*        activeHeap     = nullptr;
    uint32_t                     descBaseIndex  = 0u;
    uint32_t                     descCapacity   = 0u;
    uint32_t                     descSize       = 0u;
    uint32_t                     dispatchesPerSlot = kDispatchesPerSlot;
    uint32_t                     slotDispatchCursor[RT_FRAME_RING_SLOTS]{};

    // Per-frame-slot upload ring for AiDenoiserPackCB & fallback FrameParamsCB
    ComPtr<ID3D12Resource> packCbUpload;
    uint8_t*               packCbMapped  = nullptr;
    ComPtr<ID3D12Resource> frameCbUpload;
    uint8_t*               frameCbMapped = nullptr;

    // 1x1 fallback SRV/UAV textures so unbound optional slots never trigger Debug Layer warnings
    TrackedTex2D fallbackFloat4Srv;
    TrackedTex2D fallbackFloat1Srv;
    TrackedTex2D fallbackUint1Srv;
    TrackedTex2D fallbackFloat4Uav;

    // Demand-allocated DLSS-RR packed scratch textures (0 MiB when SVGF / FSR active)
    TrackedTex2D dlssNoisyColor;
    TrackedTex2D dlssDiffAlbedo;
    TrackedTex2D dlssSpecAlbedo;
    TrackedTex2D dlssNormalsRough;
    TrackedTex2D dlssRoughness;
    TrackedTex2D dlssDepth;
    TrackedTex2D dlssMvPx;
    TrackedTex2D dlssSpecHitDist;
    TrackedTex2D dlssDiffHitDist;
    TrackedTex2D dlssRawOutHdr;
    TrackedTex2D dlssStillHistory;
    TrackedTex2D dlssRawRayHistory;
    uint32_t stillFrame = 0u;
    bool stillValid = false;
    uint32_t     dlssPoolW = 0u;
    uint32_t     dlssPoolH = 0u;

    // Demand-allocated FSR-RR packed scratch & output textures (0 MiB when SVGF / DLSS active)
    TrackedTex2D fsrLinearDepth;
    TrackedTex2D fsrMv3D;
    TrackedTex2D fsrNormalsOct10A2;
    TrackedTex2D fsrDiffAlbedo;
    TrackedTex2D fsrSpecAlbedo;
    TrackedTex2D fsrDirectDiffIn;
    TrackedTex2D fsrDirectSpecIn;
    TrackedTex2D fsrIndirDiffIn;
    TrackedTex2D fsrIndirSpecIn;
    TrackedTex2D fsrDomLightHitIn;
    TrackedTex2D fsrDirectDiffOut;
    TrackedTex2D fsrDirectSpecOut;
    TrackedTex2D fsrIndirDiffOut;
    TrackedTex2D fsrIndirSpecOut;
    TrackedTex2D fsrSunVisOut;
    uint32_t     fsrPoolW = 0u;
    uint32_t     fsrPoolH = 0u;

    // Demand-allocated NRD normal/roughness pack target used only if caller falls back to SVGF without pre-packing it
    TrackedTex2D svgfAutoNrdNormRough;

    // Deferred releases cleared when the same ring slot comes back around after GPU fence wait.
    std::vector<ComPtr<ID3D12Resource>> deferredReleases[RT_FRAME_RING_SLOTS];
    uint32_t                            lastRingSlot = 0u;

    void DeferReleaseTex(TrackedTex2D& t) {
        if (t.res) {
            deferredReleases[lastRingSlot % RT_FRAME_RING_SLOTS].push_back(std::move(t.res));
        }
        t.Reset();
    }

    // Registered vendor backends + non-owning SVGF fallback
    std::unique_ptr<IRtAiDenoiserBackend> dlssBackend;
    std::unique_ptr<IRtAiDenoiserBackend> fsrBackend;
    RtDenoiserSystem*                     svgfFallback = nullptr;
    RtAiDenoiserBackendStatus             dlssStatus{};
    RtAiDenoiserBackendStatus             fsrStatus{};
    RtAiDenoiserBackendStatus             svgfStatus{};

    // Hardware & routing state
    RtGpuDenoiserCaps     gpuCaps{};
    std::wstring          searchDirW;
    RtAiDenoiserMode      requestedMode   = RtAiDenoiserMode::Auto;
    RtAiDenoiserQuality   quality         = RtAiDenoiserQuality::DlaaNative;
    RtAiDenoiserBackendId resolvedBackend = RtAiDenoiserBackendId::SvgfV2;
    RtAiDenoiserBackendId lastExecuted    = RtAiDenoiserBackendId::None;
    std::string           lastFallbackReason;
    bool                  initialized     = false;
    bool                  pendingReset    = true;
    uint32_t              activeWidth     = 0u;
    uint32_t              activeHeight    = 0u;

    void InitDefaultStatuses() {
        dlssStatus             = {};
        dlssStatus.id          = RtAiDenoiserBackendId::DlssRayReconstruction;
        dlssStatus.backendName = "NVIDIA DLSS Ray Reconstruction";
        dlssStatus.hardwareSupported = gpuCaps.manualEligibleDlssRr;
        dlssStatus.unavailableReason = gpuCaps.manualEligibleDlssRr
            ? "DLSS-RR backend not registered"
            : "Requires NVIDIA RTX GPU (RTX 30+ for Auto)";

        fsrStatus             = {};
        fsrStatus.id          = RtAiDenoiserBackendId::FsrRayRegeneration;
        fsrStatus.backendName = "AMD FSR Ray Regeneration";
        fsrStatus.hardwareSupported = gpuCaps.manualEligibleFsrRr;
        fsrStatus.unavailableReason = gpuCaps.manualEligibleFsrRr
            ? "FSR-RR backend not registered"
            : "Requires AMD Radeon RX 9000 (RDNA 4+) on Windows 11";

        svgfStatus                   = {};
        svgfStatus.id                = RtAiDenoiserBackendId::SvgfV2;
        svgfStatus.backendName       = "Crisp SVGF v2";
        svgfStatus.sdkVersion        = "Built-in SM 6.5";
        svgfStatus.dllPresent        = true;
        svgfStatus.hardwareSupported = true;
        svgfStatus.initialized       = (svgfFallback != nullptr);
        svgfStatus.featureReady      = (svgfFallback != nullptr);
        svgfStatus.unavailableReason = (svgfFallback != nullptr) ? "" : "Built-in SVGF fallback not attached";
    }

    bool CreateRootSignature(std::string& outErr) {
        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors                    = kSrvCount;
        srvRange.BaseShaderRegister                = 0u;
        srvRange.RegisterSpace                     = 0u;
        srvRange.OffsetInDescriptorsFromTableStart = 0u;

        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors                    = kUavCount;
        uavRange.BaseShaderRegister                = 0u;
        uavRange.RegisterSpace                     = 0u;
        uavRange.OffsetInDescriptorsFromTableStart = 0u;

        D3D12_ROOT_PARAMETER params[4]{};
        params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0u;
        params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].Descriptor.ShaderRegister = 1u;
        params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

        params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1u;
        params[2].DescriptorTable.pDescriptorRanges   = &srvRange;
        params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

        params[3].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable.NumDescriptorRanges = 1u;
        params[3].DescriptorTable.pDescriptorRanges   = &uavRange;
        params[3].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 4u;
        desc.pParameters   = params;
        desc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        ComPtr<ID3DBlob> sigBlob;
        ComPtr<ID3DBlob> errBlob;
        HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
        if (FAILED(hr)) {
            outErr = "RtAiDenoiser: D3D12SerializeRootSignature failed (" + FormatHr(hr) + ")";
            if (errBlob) {
                outErr += ": ";
                outErr.append(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
            }
            return false;
        }
        hr = device->CreateRootSignature(
            0u, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&rootSig));
        if (FAILED(hr)) {
            outErr = "RtAiDenoiser: CreateRootSignature failed (" + FormatHr(hr) + ")";
            return false;
        }
        rootSig->SetName(L"RtAiDenoiser_RootSig");
        return true;
    }

    bool CreateComputePso(
        const RtDenoiserBytecodeSpan& span,
        const wchar_t* name,
        ComPtr<ID3D12PipelineState>& outPso,
        std::string& outErr)
    {
        outPso.Reset();
        if (!span.data || span.size == 0u) return true; // Optional shader omitted

        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature     = rootSig.Get();
        desc.CS.pShaderBytecode = span.data;
        desc.CS.BytecodeLength  = span.size;

        const HRESULT hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&outPso));
        if (FAILED(hr)) {
            outErr = "RtAiDenoiser: CreateComputePipelineState failed (" + FormatHr(hr) + ")";
            return false;
        }
        if (name && *name) outPso->SetName(name);
        return true;
    }

    bool CreateStaticResources(std::string& outErr) {
        D3D12_HEAP_PROPERTIES upHeap{};
        upHeap.Type = D3D12_HEAP_TYPE_UPLOAD;

        auto makeUploadBuf = [&](uint64_t bytes, const wchar_t* name,
                                 ComPtr<ID3D12Resource>& outBuf, uint8_t*& outMapped) -> bool {
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width            = bytes;
            rd.Height           = 1u;
            rd.DepthOrArraySize = 1u;
            rd.MipLevels        = 1u;
            rd.Format           = DXGI_FORMAT_UNKNOWN;
            rd.SampleDesc.Count = 1u;
            rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            const HRESULT hr = device->CreateCommittedResource(
                &upHeap, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&outBuf));
            if (FAILED(hr)) {
                outErr = "RtAiDenoiser: upload buffer allocation failed (" + FormatHr(hr) + ")";
                return false;
            }
            outBuf->SetName(name);
            D3D12_RANGE readRange{0u, 0u};
            if (FAILED(outBuf->Map(0u, &readRange, reinterpret_cast<void**>(&outMapped)))) {
                outErr = "RtAiDenoiser: upload buffer Map failed";
                return false;
            }
            std::memset(outMapped, 0, static_cast<size_t>(bytes));
            return true;
        };

        const uint64_t packBytes = uint64_t(RT_FRAME_RING_SLOTS) * uint64_t(dispatchesPerSlot) * uint64_t(kPackCbStride);
        const uint64_t frameBytes = uint64_t(RT_FRAME_RING_SLOTS) * uint64_t(kFrameCbStride);
        if (!makeUploadBuf(packBytes, L"RtAiDenoiser_PackCbRing", packCbUpload, packCbMapped) ||
            !makeUploadBuf(frameBytes, L"RtAiDenoiser_FrameCbRing", frameCbUpload, frameCbMapped)) {
            return false;
        }

        // 1x1 zero-initialized fallback SRV/UAV textures (DEFAULT heap textures start zeroed in D3D12)
        if (!CreateTex2D(device.Get(), 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                         L"RtAiDenoiser_FallbackFloat4Srv", fallbackFloat4Srv, outErr) ||
            !CreateTex2D(device.Get(), 1u, 1u, DXGI_FORMAT_R32_FLOAT,
                         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                         L"RtAiDenoiser_FallbackFloat1Srv", fallbackFloat1Srv, outErr) ||
            !CreateTex2D(device.Get(), 1u, 1u, DXGI_FORMAT_R32_UINT,
                         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                         L"RtAiDenoiser_FallbackUint1Srv", fallbackUint1Srv, outErr) ||
            !CreateTex2D(device.Get(), 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                         L"RtAiDenoiser_FallbackFloat4Uav", fallbackFloat4Uav, outErr)) {
            return false;
        }

        return true;
    }

    void ReleaseDlssPool(bool defer = false) {
        auto drop = [&](TrackedTex2D& t) { if (defer) DeferReleaseTex(t); else t.Reset(); };
        drop(dlssNoisyColor);
        drop(dlssDiffAlbedo);
        drop(dlssSpecAlbedo);
        drop(dlssNormalsRough);
        drop(dlssRoughness);
        drop(dlssDepth);
        drop(dlssMvPx);
        drop(dlssSpecHitDist);
        drop(dlssDiffHitDist);
        drop(dlssRawOutHdr);
        drop(dlssStillHistory);
        drop(dlssRawRayHistory);
        stillValid = false;
        dlssPoolW = 0u;
        dlssPoolH = 0u;
    }

    void ReleaseFsrPool(bool defer = false) {
        auto drop = [&](TrackedTex2D& t) { if (defer) DeferReleaseTex(t); else t.Reset(); };
        drop(fsrLinearDepth);
        drop(fsrMv3D);
        drop(fsrNormalsOct10A2);
        drop(fsrDiffAlbedo);
        drop(fsrSpecAlbedo);
        drop(fsrDirectDiffIn);
        drop(fsrDirectSpecIn);
        drop(fsrIndirDiffIn);
        drop(fsrIndirSpecIn);
        drop(fsrDomLightHitIn);
        drop(fsrDirectDiffOut);
        drop(fsrDirectSpecOut);
        drop(fsrIndirDiffOut);
        drop(fsrIndirSpecOut);
        drop(fsrSunVisOut);
        fsrPoolW = 0u;
        fsrPoolH = 0u;
    }

    bool EnsureDlssPool(uint32_t w, uint32_t h, std::string& outErr) {
        if (dlssPoolW == w && dlssPoolH == h && dlssNoisyColor.res) return true;
        ReleaseDlssPool();
        constexpr D3D12_RESOURCE_FLAGS kUav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        constexpr D3D12_RESOURCE_STATES kInit = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

        if (!CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_DlssNoisyColor",   dlssNoisyColor,   outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_DlssDiffAlbedo",   dlssDiffAlbedo,   outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_DlssSpecAlbedo",   dlssSpecAlbedo,   outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_DlssNormRough",    dlssNormalsRough, outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16_FLOAT,          kUav, kInit, L"RtAi_DlssRoughness",    dlssRoughness,    outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R32_FLOAT,          kUav, kInit, L"RtAi_DlssDepth",        dlssDepth,        outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16_FLOAT,       kUav, kInit, L"RtAi_DlssMvPx",         dlssMvPx,         outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16_FLOAT,          kUav, kInit, L"RtAi_DlssSpecHitDist",  dlssSpecHitDist,  outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16_FLOAT,          kUav, kInit, L"RtAi_DlssDiffHitDist",  dlssDiffHitDist,  outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_DlssRawOutHdr",    dlssRawOutHdr,    outErr)) {
            ReleaseDlssPool();
            return false;
        }
        // Optional. Keep DLSS available even if the extra texture cannot be
        // allocated, or the adapter cannot read typed FP16 UAVs.
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R16G16B16A16_FLOAT};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) &&
            (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD)) {
            std::string ignored;
            CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit,
                        L"RtAi_DlssStillHistory", dlssStillHistory, ignored);
            if (dlssStillHistory.res) {
                CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit,
                            L"RtAi_RawRayHistory", dlssRawRayHistory, ignored);
            }
        }
        dlssPoolW = w;
        dlssPoolH = h;
        return true;
    }

    bool EnsureFsrPool(uint32_t w, uint32_t h, std::string& outErr) {
        if (fsrPoolW == w && fsrPoolH == h && fsrLinearDepth.res) return true;
        ReleaseFsrPool();
        constexpr D3D12_RESOURCE_FLAGS kUav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        constexpr D3D12_RESOURCE_STATES kInit = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

        if (!CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R32_FLOAT,          kUav, kInit, L"RtAi_FsrLinearDepth",   fsrLinearDepth,    outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrMv3D",          fsrMv3D,           outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R10G10B10A2_UNORM,  kUav, kInit, L"RtAi_FsrNormalsOct",    fsrNormalsOct10A2, outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrDiffAlbedo",    fsrDiffAlbedo,     outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrSpecAlbedo",    fsrSpecAlbedo,     outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrDirDiffIn",     fsrDirectDiffIn,   outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrDirSpecIn",     fsrDirectSpecIn,   outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrIndDiffIn",     fsrIndirDiffIn,    outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrIndSpecIn",     fsrIndirSpecIn,    outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16_FLOAT,          kUav, kInit, L"RtAi_FsrDomLightIn",    fsrDomLightHitIn,  outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrDirDiffOut",    fsrDirectDiffOut,  outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrDirSpecOut",    fsrDirectSpecOut,  outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrIndDiffOut",    fsrIndirDiffOut,   outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, kUav, kInit, L"RtAi_FsrIndSpecOut",    fsrIndirSpecOut,   outErr) ||
            !CreateTex2D(device.Get(), w, h, DXGI_FORMAT_R16_FLOAT,          kUav, kInit, L"RtAi_FsrSunVisOut",     fsrSunVisOut,      outErr)) {
            ReleaseFsrPool();
            return false;
        }
        fsrPoolW = w;
        fsrPoolH = h;
        return true;
    }

    void ProbeAndTryInitBackend(IRtAiDenoiserBackend* backend, RtAiDenoiserBackendStatus& status, bool allowInit) {
        if (!backend) return;
        const wchar_t* sdir = searchDirW.empty() ? nullptr : searchDirW.c_str();
        status = backend->Probe(device.Get(), gpuCaps, sdir);
        if (allowInit && status.dllPresent && status.hardwareSupported && !status.initialized && device && cmdQueue) {
            std::string err;
            if (backend->Initialize(device.Get(), cmdQueue.Get(), gpuCaps, sdir, err)) {
                status = backend->GetStatus();
            } else {
                status = backend->GetStatus();
                if (status.unavailableReason.empty()) {
                    status.unavailableReason = err.empty() ? "Backend initialization failed" : err;
                }
            }
        }
    }

    // Determines which backend SHOULD run for the current mode, hardware caps, and runtime availability.
    RtAiDenoiserBackendId ResolveBackendLocked(std::string& outFallbackReason) {
        outFallbackReason.clear();

        if (requestedMode == RtAiDenoiserMode::SvgfV2) {
            return RtAiDenoiserBackendId::SvgfV2;
        }

        auto tryDlss = [&](bool isAuto) -> bool {
            if (!dlssBackend) {
                outFallbackReason = "DLSS-RR backend not registered";
                return false;
            }
            if (isAuto && !gpuCaps.autoEligibleDlssRr) {
                outFallbackReason = gpuCaps.autoReason;
                return false;
            }
            if (!isAuto && !gpuCaps.manualEligibleDlssRr) {
                outFallbackReason = "DLSS-RR requires NVIDIA RTX GPU (" + gpuCaps.adapterName + ")";
                return false;
            }
            if (!dlssStatus.initialized) {
                ProbeAndTryInitBackend(dlssBackend.get(), dlssStatus, true);
            } else {
                dlssStatus = dlssBackend->GetStatus();
            }
            if (!dlssStatus.initialized) {
                outFallbackReason = dlssStatus.unavailableReason.empty()
                    ? "DLSS-RR initialization failed"
                    : dlssStatus.unavailableReason;
                return false;
            }
            return true;
        };

        auto tryFsr = [&](bool isAuto) -> bool {
            if (!fsrBackend) {
                outFallbackReason = "FSR-RR backend not registered";
                return false;
            }
            if (isAuto && !gpuCaps.autoEligibleFsrRr) {
                outFallbackReason = gpuCaps.autoReason;
                return false;
            }
            if (!isAuto && !gpuCaps.manualEligibleFsrRr) {
                outFallbackReason = gpuCaps.isWindows11OrNewer
                    ? ("FSR-RR requires AMD RX 9000 / RDNA 4+ (" + gpuCaps.adapterName + ")")
                    : "FSR-RR requires Windows 11 and AMD RX 9000 (RDNA 4+)";
                return false;
            }
            if (!fsrStatus.initialized) {
                ProbeAndTryInitBackend(fsrBackend.get(), fsrStatus, true);
            } else {
                fsrStatus = fsrBackend->GetStatus();
            }
            if (!fsrStatus.initialized) {
                outFallbackReason = fsrStatus.unavailableReason.empty()
                    ? "FSR-RR initialization failed"
                    : fsrStatus.unavailableReason;
                return false;
            }
            return true;
        };

        if (requestedMode == RtAiDenoiserMode::DlssRayReconstruction) {
            if (tryDlss(false)) return RtAiDenoiserBackendId::DlssRayReconstruction;
            return RtAiDenoiserBackendId::SvgfV2;
        }
        if (requestedMode == RtAiDenoiserMode::FsrRayRegeneration) {
            if (tryFsr(false)) return RtAiDenoiserBackendId::FsrRayRegeneration;
            // Not an AMD RX 9000. Ray Reconstruction is far cleaner than SVGF, so use it where it runs.
            const std::string fsrReason = outFallbackReason;
            const bool dlssReady = tryDlss(false);
            outFallbackReason = fsrReason;
            if (dlssReady) return RtAiDenoiserBackendId::DlssRayReconstruction;
            return RtAiDenoiserBackendId::SvgfV2;
        }

        // Auto mode: strictly follow user hardware policy
        if (gpuCaps.recommendedAutoBackend == RtAiDenoiserBackendId::DlssRayReconstruction) {
            if (tryDlss(true)) return RtAiDenoiserBackendId::DlssRayReconstruction;
            return RtAiDenoiserBackendId::SvgfV2;
        }
        if (gpuCaps.recommendedAutoBackend == RtAiDenoiserBackendId::FsrRayRegeneration) {
            if (tryFsr(true)) return RtAiDenoiserBackendId::FsrRayRegeneration;
            return RtAiDenoiserBackendId::SvgfV2;
        }
        return RtAiDenoiserBackendId::SvgfV2;
    }

    D3D12_GPU_VIRTUAL_ADDRESS ResolveFrameCbVa(uint32_t slot, const RtAiDenoiserInputs& inputs) {
        if (inputs.frameParamsCbGpuVa != 0) {
            return inputs.frameParamsCbGpuVa;
        }
        const uint32_t s = slot % RT_FRAME_RING_SLOTS;
        uint8_t* dst = frameCbMapped + size_t(s) * kFrameCbStride;
        std::memcpy(dst, &inputs.frameParams, sizeof(RtLightingFrameParams));
        return frameCbUpload->GetGPUVirtualAddress() + uint64_t(s) * kFrameCbStride;
    }

    bool DispatchPass(
        ID3D12GraphicsCommandList4* cmd,
        uint32_t frameSlot,
        ID3D12PipelineState* pso,
        D3D12_GPU_VIRTUAL_ADDRESS frameCbVa,
        const AiDenoiserPackCB& packCb,
        ID3D12Resource* const srvs[kSrvCount],
        ID3D12Resource* const uavs[kUavCount],
        uint32_t width,
        uint32_t height)
    {
        if (!cmd || !pso || !activeHeap || !rootSig || width == 0u || height == 0u) {
            return false;
        }
        const uint32_t slot = frameSlot % RT_FRAME_RING_SLOTS;
        uint32_t& cursor = slotDispatchCursor[slot];
        if (cursor >= dispatchesPerSlot) {
            return false;
        }
        const uint32_t dispIdx = cursor++;

        // Upload pack CB
        const uint32_t cbLinearIdx = slot * dispatchesPerSlot + dispIdx;
        std::memcpy(packCbMapped + size_t(cbLinearIdx) * kPackCbStride, &packCb, sizeof(AiDenoiserPackCB));
        const D3D12_GPU_VIRTUAL_ADDRESS packCbVa =
            packCbUpload->GetGPUVirtualAddress() + uint64_t(cbLinearIdx) * kPackCbStride;

        // Write contiguous 30-descriptor slice: [0..19] SRVs, [20..29] UAVs
        const uint32_t tableBaseIdx = descBaseIndex + cbLinearIdx * kDescsPerDispatch;
        D3D12_CPU_DESCRIPTOR_HANDLE cpuStart = activeHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE gpuStart = activeHeap->GetGPUDescriptorHandleForHeapStart();

        auto cpuAt = [&](uint32_t offset) -> D3D12_CPU_DESCRIPTOR_HANDLE {
            D3D12_CPU_DESCRIPTOR_HANDLE h = cpuStart;
            h.ptr += SIZE_T(tableBaseIdx + offset) * SIZE_T(descSize);
            return h;
        };
        auto gpuAt = [&](uint32_t offset) -> D3D12_GPU_DESCRIPTOR_HANDLE {
            D3D12_GPU_DESCRIPTOR_HANDLE h = gpuStart;
            h.ptr += UINT64(tableBaseIdx + offset) * UINT64(descSize);
            return h;
        };

        auto fallbackSrvForSlot = [&](uint32_t i) -> ID3D12Resource* {
            if (i == 5u || i == 18u) return fallbackUint1Srv.res.Get();
            if (i == 6u || i == 7u || i == 8u || i == 14u) return fallbackFloat1Srv.res.Get();
            return fallbackFloat4Srv.res.Get();
        };
        auto fallbackFmtForSlot = [&](uint32_t i) -> DXGI_FORMAT {
            if (i == 5u || i == 18u) return DXGI_FORMAT_R32_UINT;
            if (i == 6u || i == 7u || i == 8u || i == 14u) return DXGI_FORMAT_R32_FLOAT;
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        };

        for (uint32_t i = 0u; i < kSrvCount; ++i) {
            ID3D12Resource* res = srvs[i] ? srvs[i] : fallbackSrvForSlot(i);
            const D3D12_RESOURCE_DESC rd = res->GetDesc();
            D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Shader4ComponentMapping   = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sv.Format                    = ResolveSrvFormat(rd.Format, fallbackFmtForSlot(i));
            sv.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels       = 1u;
            sv.Texture2D.MostDetailedMip = 0u;
            device->CreateShaderResourceView(res, &sv, cpuAt(i));
        }

        for (uint32_t i = 0u; i < kUavCount; ++i) {
            ID3D12Resource* res = uavs[i] ? uavs[i] : fallbackFloat4Uav.res.Get();
            const D3D12_RESOURCE_DESC rd = res->GetDesc();
            D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
            uv.Format             = ResolveUavFormat(rd.Format);
            uv.ViewDimension      = D3D12_UAV_DIMENSION_TEXTURE2D;
            uv.Texture2D.MipSlice = 0u;
            device->CreateUnorderedAccessView(res, nullptr, &uv, cpuAt(kSrvCount + i));
        }

        ID3D12DescriptorHeap* heaps[1] = {activeHeap};
        cmd->SetDescriptorHeaps(1u, heaps);
        cmd->SetComputeRootSignature(rootSig.Get());
        cmd->SetPipelineState(pso);
        cmd->SetComputeRootConstantBufferView(0u, frameCbVa);
        cmd->SetComputeRootConstantBufferView(1u, packCbVa);
        cmd->SetComputeRootDescriptorTable(2u, gpuAt(0u));
        cmd->SetComputeRootDescriptorTable(3u, gpuAt(kSrvCount));
        cmd->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
        return true;
    }

    AiDenoiserPackCB BuildPackCb(const RtAiDenoiserInputs& in) const noexcept {
        AiDenoiserPackCB cb{};
        cb.width  = in.width;
        cb.height = in.height;
        uint32_t f = 0u;
        if (in.directDiffuse)           f |= RT_AI_PACK_FLAG_HAS_DIRECT_DIFF;
        if (in.directSpecular)          f |= RT_AI_PACK_FLAG_HAS_DIRECT_SPEC;
        if (in.sunUnshadowedHdr)        f |= RT_AI_PACK_FLAG_HAS_SUN_UNSHADOWED;
        if (in.sunPenumbra)             f |= RT_AI_PACK_FLAG_HAS_SUN_PENUMBRA;
        if (in.sunTranslucency)       f |= RT_AI_PACK_FLAG_HAS_SUN_TRANSLUCENCY;
        if (in.giDiffuseHitDist)        f |= RT_AI_PACK_FLAG_HAS_GI_DIFFUSE;
        if (in.reflSpecHitDist)         f |= RT_AI_PACK_FLAG_HAS_REFL_SPEC;
        if (in.gbufEmissive)            f |= RT_AI_PACK_FLAG_HAS_EMISSIVE;
        if (in.gbufCoatNormalWeight && in.gbufCoatRoughF0Aniso) f |= RT_AI_PACK_FLAG_HAS_COAT_MAPS;
        if (in.gbufPrevViewZ)           f |= RT_AI_PACK_FLAG_HAS_PREV_VIEWZ;
        if (in.aoPreApplied)            f |= RT_AI_PACK_FLAG_AO_PRE_APPLIED;
        if (in.compositeSpecularInAiPass) f |= RT_AI_PACK_FLAG_COMPOSITE_SPECULAR;
        if (in.eeveeMode)               f |= RT_AI_PACK_FLAG_EEVEE_MODE;
        if (in.specDomainMask)          f |= RT_AI_PACK_FLAG_HAS_SPEC_DOMAIN_MASK;
        if (in.preserveSkyInOutput)     f |= RT_AI_PACK_FLAG_PRESERVE_SKY_OUT;
        cb.flags            = f;
        cb.debugView        = in.debugView;
        cb.tuningParams     = {in.fireflyMaxLuma, in.giBounceGain, in.specularIntensity, in.preExposure};
        const auto preset = in.frameParams.modeAndFlags.x;
        if (in.pathTracedReflections || preset == RT_QUALITY_OFFLINE)
            cb.roughnessFade = {1.00f, 1.01f, 0.015f, 1.0f};
        else if (preset == RT_QUALITY_HIGH)
            cb.roughnessFade = {0.50f, 0.68f, 0.015f, 1.0f};
        else if (preset == RT_QUALITY_PERF)
            cb.roughnessFade = {0.18f, 0.30f, 0.015f, 1.0f};
        else
            cb.roughnessFade = {0.42f, 0.56f, 0.015f, 1.0f};
        return cb;
    }

    void FillCommonPackSrvs(const RtAiDenoiserInputs& in, ID3D12Resource* srvs[kSrvCount]) const noexcept {
        for (uint32_t i = 0u; i < kSrvCount; ++i) srvs[i] = nullptr;
        srvs[0]  = in.gbufDiffuseAo;
        srvs[1]  = in.gbufSpecF0Metal;
        srvs[2]  = in.gbufNormalRough;
        srvs[3]  = in.gbufCoatNormalWeight;
        srvs[4]  = in.gbufCoatRoughF0Aniso;
        srvs[5]  = in.gbufMatMetaNg;
        srvs[6]  = in.gbufViewZ;
        srvs[7]  = in.gbufPrevViewZ;
        srvs[8]  = in.gbufRawDepth;
        srvs[9]  = in.gbufMotionVec;
        srvs[10] = in.gbufEmissive;
        srvs[11] = in.directDiffuse;
        srvs[12] = in.directSpecular;
        srvs[13] = in.sunUnshadowedHdr;
        srvs[14] = in.sunPenumbra;
        srvs[15] = in.sunTranslucency;
        srvs[16] = in.giDiffuseHitDist;
        srvs[17] = in.reflSpecHitDist;
        srvs[18] = in.specDomainMask;
    }

    bool RunDlssPath(
        ID3D12GraphicsCommandList4* cmd,
        const RtAiDenoiserInputs& userIn,
        RtAiDenoiserResult& outRes,
        std::string& outErr)
    {
        if (!dlssBackend) {
            outErr = "DLSS-RR backend missing";
            return false;
        }
        const uint32_t w    = userIn.width;
        const uint32_t h    = userIn.height;
        const uint32_t outW = userIn.outputWidth ? userIn.outputWidth : w;
        const uint32_t outH = userIn.outputHeight ? userIn.outputHeight : h;

        const bool callerSuppliedPacked =
            (userIn.packedNoisyColor != nullptr &&
             userIn.packedDiffuseAlbedo != nullptr &&
             userIn.packedSpecularAlbedo != nullptr &&
             userIn.packedNormalsRoughness != nullptr &&
             userIn.packedMotionVectorsPx != nullptr &&
             (userIn.packedDepth != nullptr || userIn.packedLinearDepth != nullptr));

        if (!callerSuppliedPacked && !packDlssPso) {
            outErr = "PackDlssRrInputsCS PSO not loaded";
            return false;
        }
        if (!EnsureDlssPool(w, h, outErr)) {
            return false;
        }
        if (!dlssBackend->EnsureFeature(cmd, w, h, outW, outH, quality, userIn.reversedDepth, userIn.signalMask, outErr)) {
            dlssStatus = dlssBackend->GetStatus();
            return false;
        }

        RtAiDenoiserInputs evalIn = userIn;
        evalIn.outputWidth  = outW;
        evalIn.outputHeight = outH;
        evalIn.quality      = quality;
        evalIn.resetHistory = userIn.resetHistory || pendingReset;
        if (!evalIn.hasExplicitCameraMatrices) {
            BuildAiDenoiserCameraMatrices(evalIn.frameParams, evalIn.worldToView, evalIn.viewToClip);
            evalIn.cameraPosDeltaPrevMinusCurr = {
                evalIn.frameParams.prevCameraPosAndDt.x - evalIn.frameParams.cameraPosAndTime.x,
                evalIn.frameParams.prevCameraPosAndDt.y - evalIn.frameParams.cameraPosAndTime.y,
                evalIn.frameParams.prevCameraPosAndDt.z - evalIn.frameParams.cameraPosAndTime.z,
            };
            evalIn.hasExplicitCameraMatrices = true;
        }

        std::vector<D3D12_RESOURCE_BARRIER> barriers;
        barriers.reserve(12u);

        const D3D12_GPU_VIRTUAL_ADDRESS frameCbVa = ResolveFrameCbVa(userIn.frameSlot, evalIn);
        const bool useFinalize = (finalizeDlssPso != nullptr) && (evalIn.outLitOpaqueHdr != nullptr) &&
                                 (evalIn.gbufViewZ != nullptr) && (w == outW && h == outH);
        const bool primary = !evalIn.isExtraPass && evalIn.passOrdinal == 0u;
        const bool storeStill = primary && useFinalize && !callerSuppliedPacked && dlssStillHistory.res &&
                                userIn.gbufMatMetaNg && !evalIn.debugView &&
                                evalIn.frameParams.modeAndFlags.x != RT_QUALITY_OFFLINE;
        const auto history = RtDlssHistoryForFrame(evalIn.frameParams, storeStill && stillValid,
                                                   stillFrame, evalIn.frameIndex, evalIn.resetHistory);
        if (primary) stillValid = false;
        const bool storeRays = storeStill && dlssRawRayHistory.res;
        AiDenoiserPackCB packCb = BuildPackCb(evalIn);
        const bool reuseRays = storeRays && history.reprojectRays && userIn.gbufMotionVec;
        packCb.stabilityParams = {reuseRays ? 1.0f : 0.0f, 0.0f, history.blendStillColor ? 1.0f : 0.0f, 0.0f};

        if (!callerSuppliedPacked) {
            PushTransitionIfNeeded(dlssNoisyColor,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(dlssDiffAlbedo,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(dlssSpecAlbedo,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(dlssNormalsRough, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(dlssRoughness,    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(dlssDepth,        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(dlssMvPx,         D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(dlssSpecHitDist,  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(dlssDiffHitDist,  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            if (reuseRays)
                PushTransitionIfNeeded(dlssRawRayHistory, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            FlushBarriers(cmd, barriers);

            ID3D12Resource* srvs[kSrvCount]{};
            FillCommonPackSrvs(evalIn, srvs);
            // Pack may read any previous pixel. Overwrite the history only
            // after this dispatch, during finalize, to avoid read/write races.
            if (reuseRays) srvs[19] = dlssRawRayHistory.res.Get();
            ID3D12Resource* uavs[kUavCount]{
                dlssNoisyColor.res.Get(),
                dlssDiffAlbedo.res.Get(),
                dlssSpecAlbedo.res.Get(),
                dlssNormalsRough.res.Get(),
                dlssRoughness.res.Get(),
                dlssDepth.res.Get(),
                dlssMvPx.res.Get(),
                dlssSpecHitDist.res.Get(),
                dlssDiffHitDist.res.Get(),
                nullptr
            };

            if (!DispatchPass(cmd, evalIn.frameSlot, packDlssPso.Get(), frameCbVa, packCb, srvs, uavs, w, h)) {
                outErr = "PackDlssRrInputsCS dispatch failed";
                return false;
            }

            PushTransitionIfNeeded(dlssNoisyColor,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(dlssDiffAlbedo,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(dlssSpecAlbedo,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(dlssNormalsRough, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(dlssRoughness,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(dlssDepth,        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(dlssMvPx,         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(dlssSpecHitDist,  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(dlssDiffHitDist,  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);

            evalIn.packedNoisyColor       = dlssNoisyColor.res.Get();
            evalIn.packedDiffuseAlbedo    = dlssDiffAlbedo.res.Get();
            evalIn.packedSpecularAlbedo   = dlssSpecAlbedo.res.Get();
            evalIn.packedNormalsRoughness = dlssNormalsRough.res.Get();
            evalIn.packedRoughness        = dlssRoughness.res.Get();
            evalIn.packedDepth            = dlssDepth.res.Get();
            evalIn.packedLinearDepth      = evalIn.gbufViewZ;
            evalIn.packedMotionVectorsPx  = dlssMvPx.res.Get();
            evalIn.packedSpecHitDist      = dlssSpecHitDist.res.Get();
            evalIn.packedDiffHitDist      = dlssDiffHitDist.res.Get();
            evalIn.specVirtualMv          = nullptr; // RtReflections virtual MV is UV-space; DLSS-RR reprojects natively from specHitDist + camera matrices
            evalIn.mvScaleX               = 1.0f;
            evalIn.mvScaleY               = 1.0f;
        }

        if (useFinalize) {
            PushTransitionIfNeeded(dlssRawOutHdr, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            evalIn.outLitOpaqueHdr = dlssRawOutHdr.res.Get();
        }
        FlushBarriers(cmd, barriers);

        evalIn.restoreDescriptorHeap = userIn.restoreDescriptorHeap ? userIn.restoreDescriptorHeap : activeHeap;

        if (!dlssBackend->Evaluate(cmd, evalIn, outErr)) {
            dlssStatus = dlssBackend->GetStatus();
            if (userIn.restoreDescriptorHeap) {
                ID3D12DescriptorHeap* hRestore[1] = {userIn.restoreDescriptorHeap};
                cmd->SetDescriptorHeaps(1u, hRestore);
            }
            return false;
        }

        if (useFinalize) {
            PushTransitionIfNeeded(dlssRawOutHdr, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            if (storeRays)
                PushTransitionIfNeeded(dlssRawRayHistory, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            FlushBarriers(cmd, barriers);

            ID3D12Resource* finSrvs[kSrvCount]{};
            finSrvs[0] = dlssRawOutHdr.res.Get();
            finSrvs[1] = evalIn.packedNoisyColor;
            finSrvs[6] = userIn.gbufViewZ;
            finSrvs[7] = userIn.sunPenumbra;
            finSrvs[5] = userIn.gbufMatMetaNg;
            finSrvs[9] = evalIn.packedMotionVectorsPx;
            finSrvs[15] = userIn.sunTranslucency;
            finSrvs[16] = userIn.giDiffuseHitDist;
            finSrvs[17] = userIn.reflSpecHitDist;
            finSrvs[18] = userIn.specDomainMask;

            ID3D12Resource* finUavs[kUavCount]{};
            finUavs[0] = userIn.outLitOpaqueHdr;
            finUavs[1] = dlssStillHistory.res.Get();
            finUavs[4] = userIn.outSunVis;
            if (storeRays) finUavs[9] = dlssRawRayHistory.res.Get();

            AiDenoiserPackCB finCb = packCb;
            finCb.stabilityParams = {history.blendStillColor ? 1.0f : 0.0f, storeStill ? 1.0f : 0.0f,
                                     0.0f, storeRays ? 1.0f : 0.0f};
            if (!userIn.outSunVis) {
                finCb.flags &= ~RT_AI_PACK_FLAG_HAS_SUN_PENUMBRA;
            }
            if (!DispatchPass(cmd, evalIn.frameSlot, finalizeDlssPso.Get(), frameCbVa, finCb, finSrvs, finUavs, outW, outH)) {
                outErr = "FinalizeDlssRrOutputCS dispatch failed";
                return false;
            }
            D3D12_RESOURCE_BARRIER ub[3] = {MakeUavBarrier(userIn.outLitOpaqueHdr)};
            uint32_t count = 1u;
            if (storeRays) ub[count++] = MakeUavBarrier(dlssRawRayHistory.res.Get());
            if (storeStill) {
                ub[count++] = MakeUavBarrier(dlssStillHistory.res.Get());
                stillFrame = evalIn.frameIndex;
                stillValid = true;
            }
            cmd->ResourceBarrier(count, ub);
        }

        if (userIn.restoreDescriptorHeap) {
            ID3D12DescriptorHeap* hRestore[1] = {userIn.restoreDescriptorHeap};
            cmd->SetDescriptorHeaps(1u, hRestore);
        }

        if (userIn.passOrdinal == 0u && !userIn.isExtraPass) {
            pendingReset = false;
        }
        dlssStatus = dlssBackend->GetStatus();
        dlssStatus.active = true;
        dlssStatus.lastFrameSucceeded = true;

        outRes.executedBackend           = RtAiDenoiserBackendId::DlssRayReconstruction;
        outRes.succeeded                 = true;
        outRes.fellBackToSvgf            = false;
        outRes.litOpaqueHdrWritten       = (userIn.outLitOpaqueHdr != nullptr);
        outRes.specularAlreadyComposited = (!userIn.eeveeMode) && (userIn.reflSpecHitDist != nullptr);
        outRes.sunAlreadyComposited      = !userIn.eeveeMode;
        outRes.sunVisWritten             = useFinalize && (userIn.outSunVis != nullptr) && (userIn.sunPenumbra != nullptr);
        outRes.statusMessage             = "DLSS Ray Reconstruction";
        return true;
    }

    bool RunFsrPath(
        ID3D12GraphicsCommandList4* cmd,
        const RtAiDenoiserInputs& userIn,
        RtAiDenoiserResult& outRes,
        std::string& outErr)
    {
        if (!fsrBackend) {
            outErr = "FSR-RR backend missing";
            return false;
        }
        const uint32_t w = userIn.width;
        const uint32_t h = userIn.height;

        const bool callerSuppliedPacked =
            (userIn.packedLinearDepth != nullptr &&
             userIn.packedMotionVectors3D != nullptr &&
             userIn.packedNormalsOct10A2 != nullptr &&
             userIn.packedDiffuseAlbedo != nullptr &&
             userIn.packedSpecularAlbedo != nullptr);

        if (!callerSuppliedPacked && !packFsrPso) {
            outErr = "PackFsrRrInputsCS PSO not loaded";
            return false;
        }
        if (!EnsureFsrPool(w, h, outErr)) {
            return false;
        }

        uint32_t effSignals = userIn.signalMask;
        if (effSignals == RT_AI_DENOISE_SIGNAL_NONE) {
            if (userIn.directDiffuse)    effSignals |= RT_AI_DENOISE_SIGNAL_DIRECT_DIFFUSE;
            if (userIn.directSpecular)   effSignals |= RT_AI_DENOISE_SIGNAL_DIRECT_SPECULAR;
            if (userIn.giDiffuseHitDist) effSignals |= RT_AI_DENOISE_SIGNAL_INDIRECT_DIFFUSE;
            if (userIn.reflSpecHitDist)  effSignals |= RT_AI_DENOISE_SIGNAL_INDIRECT_SPECULAR;
            if (userIn.sunPenumbra)      effSignals |= RT_AI_DENOISE_SIGNAL_DOMINANT_LIGHT;
            if (effSignals == RT_AI_DENOISE_SIGNAL_NONE) effSignals = RT_AI_DENOISE_SIGNAL_INDIRECT_DIFFUSE;
        }

        if (!fsrBackend->EnsureFeature(cmd, w, h, w, h, quality, userIn.reversedDepth, effSignals, outErr)) {
            fsrStatus = fsrBackend->GetStatus();
            return false;
        }

        RtAiDenoiserInputs evalIn = userIn;
        evalIn.outputWidth  = w;
        evalIn.outputHeight = h;
        evalIn.signalMask   = effSignals;
        evalIn.quality      = quality;
        evalIn.resetHistory = userIn.resetHistory || pendingReset;
        if (!evalIn.hasExplicitCameraMatrices) {
            BuildAiDenoiserCameraMatrices(evalIn.frameParams, evalIn.worldToView, evalIn.viewToClip);
            evalIn.cameraPosDeltaPrevMinusCurr = {
                evalIn.frameParams.prevCameraPosAndDt.x - evalIn.frameParams.cameraPosAndTime.x,
                evalIn.frameParams.prevCameraPosAndDt.y - evalIn.frameParams.cameraPosAndTime.y,
                evalIn.frameParams.prevCameraPosAndDt.z - evalIn.frameParams.cameraPosAndTime.z,
            };
            evalIn.hasExplicitCameraMatrices = true;
        }

        std::vector<D3D12_RESOURCE_BARRIER> barriers;
        barriers.reserve(16u);

        const D3D12_GPU_VIRTUAL_ADDRESS frameCbVa = ResolveFrameCbVa(userIn.frameSlot, evalIn);
        const AiDenoiserPackCB packCb = BuildPackCb(evalIn);

        if (!callerSuppliedPacked) {
            PushTransitionIfNeeded(fsrMv3D,            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(fsrNormalsOct10A2,  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(fsrDiffAlbedo,      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(fsrSpecAlbedo,      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(fsrLinearDepth,     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(fsrDomLightHitIn,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(fsrDirectDiffIn,    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(fsrDirectSpecIn,    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(fsrIndirDiffIn,     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            PushTransitionIfNeeded(fsrIndirSpecIn,     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            FlushBarriers(cmd, barriers);

            ID3D12Resource* srvs[kSrvCount]{};
            FillCommonPackSrvs(evalIn, srvs);
            ID3D12Resource* uavs[kUavCount]{
                fsrMv3D.res.Get(),
                fsrNormalsOct10A2.res.Get(),
                fsrDiffAlbedo.res.Get(),
                fsrSpecAlbedo.res.Get(),
                fsrLinearDepth.res.Get(),
                fsrDomLightHitIn.res.Get(),
                fsrDirectDiffIn.res.Get(),
                fsrDirectSpecIn.res.Get(),
                fsrIndirDiffIn.res.Get(),
                fsrIndirSpecIn.res.Get(),
            };

            if (!DispatchPass(cmd, evalIn.frameSlot, packFsrPso.Get(), frameCbVa, packCb, srvs, uavs, w, h)) {
                outErr = "PackFsrRrInputsCS dispatch failed";
                return false;
            }

            PushTransitionIfNeeded(fsrMv3D,            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(fsrNormalsOct10A2,  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(fsrDiffAlbedo,      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(fsrSpecAlbedo,      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(fsrLinearDepth,     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(fsrDomLightHitIn,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(fsrDirectDiffIn,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(fsrDirectSpecIn,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(fsrIndirDiffIn,     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);
            PushTransitionIfNeeded(fsrIndirSpecIn,     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, barriers);

            evalIn.packedMotionVectors3D      = fsrMv3D.res.Get();
            evalIn.packedNormalsOct10A2       = fsrNormalsOct10A2.res.Get();
            evalIn.packedDiffuseAlbedo        = fsrDiffAlbedo.res.Get();
            evalIn.packedSpecularAlbedo       = fsrSpecAlbedo.res.Get();
            evalIn.packedLinearDepth          = fsrLinearDepth.res.Get();
            evalIn.packedDominantLightHitDist = fsrDomLightHitIn.res.Get();
            evalIn.packedDirectDiffuseDemod   = fsrDirectDiffIn.res.Get();
            evalIn.packedDirectSpecularDemod  = fsrDirectSpecIn.res.Get();
            evalIn.packedIndirectDiffuseHit   = fsrIndirDiffIn.res.Get();
            evalIn.packedIndirectSpecWorldHit = fsrIndirSpecIn.res.Get();
        }

        // Bind caller outputs or owned scratch outputs (guaranteed UNORDERED_ACCESS)
        if (!evalIn.outDirectDiffuse) {
            PushTransitionIfNeeded(fsrDirectDiffOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            evalIn.outDirectDiffuse = fsrDirectDiffOut.res.Get();
        }
        if (!evalIn.outDirectSpecular) {
            PushTransitionIfNeeded(fsrDirectSpecOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            evalIn.outDirectSpecular = fsrDirectSpecOut.res.Get();
        }
        if (!evalIn.outIndirectDiffuse) {
            PushTransitionIfNeeded(fsrIndirDiffOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            evalIn.outIndirectDiffuse = fsrIndirDiffOut.res.Get();
        }
        if (!evalIn.outIndirectSpecular) {
            PushTransitionIfNeeded(fsrIndirSpecOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            evalIn.outIndirectSpecular = fsrIndirSpecOut.res.Get();
        }
        if (!evalIn.outSunVis) {
            PushTransitionIfNeeded(fsrSunVisOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, barriers);
            evalIn.outSunVis = fsrSunVisOut.res.Get();
        }
        FlushBarriers(cmd, barriers);

        evalIn.restoreDescriptorHeap = userIn.restoreDescriptorHeap ? userIn.restoreDescriptorHeap : activeHeap;

        if (!fsrBackend->Evaluate(cmd, evalIn, outErr)) {
            fsrStatus = fsrBackend->GetStatus();
            if (userIn.restoreDescriptorHeap) {
                ID3D12DescriptorHeap* hRestore[1] = {userIn.restoreDescriptorHeap};
                cmd->SetDescriptorHeaps(1u, hRestore);
            }
            return false;
        }

        // Re-modulate & composite FSR-RR denoised channels into outLitOpaqueHdr
        bool composited = false;
        if (!fsrBackend->OutputsCombinedHdr() && compositeFsrPso && userIn.outLitOpaqueHdr) {
            // Transition denoised channel outputs UAV -> SRV (restoring caller-owned resources back to UAV after!)
            std::vector<D3D12_RESOURCE_BARRIER> preComp;
            std::vector<D3D12_RESOURCE_BARRIER> postComp;
            auto prepRead = [&](ID3D12Resource* res, TrackedTex2D& owned) {
                if (!res) return;
                if (res == owned.res.Get()) {
                    PushTransitionIfNeeded(owned, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, preComp);
                } else {
                    preComp.push_back(MakeTransition(res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
                    postComp.push_back(MakeTransition(res, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
                }
            };
            prepRead(evalIn.outDirectDiffuse,    fsrDirectDiffOut);
            prepRead(evalIn.outDirectSpecular,   fsrDirectSpecOut);
            prepRead(evalIn.outIndirectDiffuse,  fsrIndirDiffOut);
            prepRead(evalIn.outIndirectSpecular, fsrIndirSpecOut);
            prepRead(evalIn.outSunVis,           fsrSunVisOut);
            FlushBarriers(cmd, preComp);

            ID3D12Resource* compSrvs[kSrvCount]{};
            compSrvs[0]  = evalIn.outDirectDiffuse;
            compSrvs[1]  = evalIn.outDirectSpecular;
            compSrvs[2]  = evalIn.outIndirectDiffuse;
            compSrvs[3]  = evalIn.outIndirectSpecular;
            compSrvs[4]  = evalIn.packedDiffuseAlbedo ? evalIn.packedDiffuseAlbedo : evalIn.gbufDiffuseAo;
            compSrvs[6]  = evalIn.packedLinearDepth ? evalIn.packedLinearDepth : evalIn.gbufViewZ;
            compSrvs[7]  = evalIn.outSunVis;
            compSrvs[9]  = evalIn.packedSpecularAlbedo;
            compSrvs[10] = evalIn.gbufEmissive;
            compSrvs[11] = evalIn.sunUnshadowedHdr;
            compSrvs[12] = evalIn.sunTranslucency;

            ID3D12Resource* compUavs[kUavCount]{};
            compUavs[0] = userIn.outLitOpaqueHdr;

            composited = DispatchPass(cmd, evalIn.frameSlot, compositeFsrPso.Get(), frameCbVa, packCb, compSrvs, compUavs, w, h);
            if (!composited) {
                FlushBarriers(cmd, postComp);
                outErr = "CompositeFsrRrOutputCS dispatch failed";
                return false;
            }
            postComp.push_back(MakeUavBarrier(userIn.outLitOpaqueHdr));
            FlushBarriers(cmd, postComp);
        }

        if (userIn.restoreDescriptorHeap) {
            ID3D12DescriptorHeap* hRestore[1] = {userIn.restoreDescriptorHeap};
            cmd->SetDescriptorHeaps(1u, hRestore);
        }

        if (userIn.passOrdinal == 0u && !userIn.isExtraPass) {
            pendingReset = false;
        }
        fsrStatus = fsrBackend->GetStatus();
        fsrStatus.active = true;
        fsrStatus.lastFrameSucceeded = true;

        outRes.executedBackend           = RtAiDenoiserBackendId::FsrRayRegeneration;
        outRes.succeeded                 = true;
        outRes.fellBackToSvgf            = false;
        outRes.litOpaqueHdrWritten       = composited || fsrBackend->OutputsCombinedHdr();
        outRes.specularAlreadyComposited = userIn.compositeSpecularInAiPass || fsrBackend->OutputsCombinedHdr();
        outRes.sunAlreadyComposited      = composited && (userIn.sunUnshadowedHdr != nullptr);
        outRes.sunVisWritten             = (userIn.outSunVis != nullptr) && ((effSignals & RT_AI_DENOISE_SIGNAL_DOMINANT_LIGHT) != 0u);
        outRes.statusMessage             = "FSR Ray Regeneration";
        return true;
    }

    bool RunSvgfFallback(
        ID3D12GraphicsCommandList4* cmd,
        const RtAiDenoiserInputs& in,
        bool isFallback,
        const std::string& fallbackReason,
        RtAiDenoiserResult& outRes)
    {
        outRes = {};
        outRes.executedBackend           = RtAiDenoiserBackendId::SvgfV2;
        outRes.fellBackToSvgf            = isFallback;
        outRes.specularAlreadyComposited = false;
        outRes.sunAlreadyComposited      = false;

        if (!svgfFallback) {
            outRes.succeeded     = false;
            outRes.statusMessage = fallbackReason.empty()
                ? "Crisp SVGF v2 fallback not attached"
                : ("Crisp SVGF v2 fallback not attached (" + fallbackReason + ")");
            return false;
        }

        const D3D12_GPU_VIRTUAL_ADDRESS frameCbVa = ResolveFrameCbVa(in.frameSlot, in);
        ID3D12Resource* baseNrdNormRough = in.svgfBaseNormalRoughNrd ? in.svgfBaseNormalRoughNrd : in.packedNormalsOct10A2;
        if (!baseNrdNormRough && in.gbufNormalRough && in.width > 0u && in.height > 0u) {
            std::string allocErr;
            if (svgfAutoNrdNormRough.width != in.width || svgfAutoNrdNormRough.height != in.height || !svgfAutoNrdNormRough.res) {
                CreateTex2D(device.Get(), in.width, in.height, DXGI_FORMAT_R10G10B10A2_UNORM,
                            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                            L"RtAi_SvgfAutoNrdNormRough", svgfAutoNrdNormRough, allocErr);
            }
            if (svgfAutoNrdNormRough.res) {
                std::vector<D3D12_RESOURCE_BARRIER> sb;
                PushTransitionIfNeeded(svgfAutoNrdNormRough, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, sb);
                FlushBarriers(cmd, sb);
                svgfFallback->RecordPackNrdNormalRoughness(
                    cmd, in.frameSlot, frameCbVa,
                    in.gbufNormalRough, in.gbufMatMetaNg, in.specDomainMask,
                    svgfAutoNrdNormRough.res.Get(), in.width, in.height);
                PushTransitionIfNeeded(svgfAutoNrdNormRough, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sb);
                FlushBarriers(cmd, sb);
                baseNrdNormRough = svgfAutoNrdNormRough.res.Get();
            }
        }

        RtNrdFrameInputs dIn{};
        dIn.inViewZ               = in.gbufViewZ;
        dIn.inBaseNormalRoughness = baseNrdNormRough;
        dIn.inSpecNormalRoughness = in.specNormalRoughNrd ? in.specNormalRoughNrd : dIn.inBaseNormalRoughness;
        dIn.inMotionVectors       = in.gbufMotionVec;
        dIn.inMatMeta             = in.gbufMatMetaNg;
        dIn.inDomainMask          = in.specDomainMask;
        dIn.inSunPenumbra         = in.sunPenumbra;
        dIn.inSunTranslucency     = in.sunTranslucency;
        dIn.inDiffRadianceHitDist = in.svgfDiffDenoiserIn ? in.svgfDiffDenoiserIn : in.giDiffuseHitDist;
        dIn.inSpecRadianceHitDist = in.reflSpecHitDist;
        dIn.inSpecVirtualMv       = in.specVirtualMv;
        dIn.inDiffuseAlbedoAO     = in.gbufDiffuseAo;
        dIn.inDirectLightHdr      = in.svgfDirectLightHdr ? in.svgfDirectLightHdr : in.directSpecular;
        dIn.inEmissiveHdr         = in.gbufEmissive;
        dIn.outSunVis             = in.outSunVis;
        dIn.outSunTranslucency    = in.outSunTranslucency;
        dIn.outDiffDenoised       = in.outIndirectDiffuse;
        dIn.outSpecDenoised       = in.outIndirectSpecular;
        dIn.outLitOpaqueHdr       = in.eeveeMode ? nullptr : in.outLitOpaqueHdr;
        dIn.width                 = in.width;
        dIn.height                = in.height;
        dIn.passOrdinal           = in.passOrdinal;
        dIn.isExtraPass           = in.isExtraPass;
        dIn.resetHistory          = in.resetHistory || pendingReset;
        dIn.hasStainedGlass       = in.hasStainedGlass;
        dIn.aoPreApplied          = in.aoPreApplied;
        dIn.pathTracedDiffuse     = in.pathTracedDiffuse;
        dIn.directLightIsHighlights = in.svgfDirectIsHighlights || !in.svgfDirectLightHdr;
        dIn.tanSunHalfAngle       = in.tanSunHalfAngle;

        const bool ok = svgfFallback->RecordDenoise(cmd, in.frameSlot, in.frameParams, frameCbVa, dIn);

        if (ok && in.passOrdinal == 0u && !in.isExtraPass) {
            pendingReset = false;
        }

        svgfStatus.initialized        = true;
        svgfStatus.featureReady       = true;
        svgfStatus.active             = ok;
        svgfStatus.lastFrameSucceeded = ok;
        svgfStatus.activeWidth        = in.width;
        svgfStatus.activeHeight       = in.height;
        svgfStatus.vramBytes          = svgfFallback->GetStats().vramBytesRealtime;

        outRes.succeeded           = ok;
        outRes.litOpaqueHdrWritten = ok && (dIn.outLitOpaqueHdr != nullptr);
        outRes.sunVisWritten       = ok && (in.outSunVis != nullptr) && (in.sunPenumbra != nullptr);
        outRes.statusMessage       = isFallback && !fallbackReason.empty()
            ? ("Crisp SVGF v2 (Fallback: " + fallbackReason + ")")
            : "Crisp SVGF v2";
        return ok;
    }

    uint64_t PoolVramBytes() const noexcept {
        uint64_t total = 0ull;
        auto add = [&](const TrackedTex2D& t) { total += t.bytes; };
        add(dlssNoisyColor);   add(dlssDiffAlbedo);   add(dlssSpecAlbedo);
        add(dlssNormalsRough); add(dlssRoughness);    add(dlssDepth);
        add(dlssMvPx);         add(dlssSpecHitDist);  add(dlssDiffHitDist);
        add(dlssRawOutHdr);
        add(dlssStillHistory);
        add(dlssRawRayHistory);
        add(fsrLinearDepth);   add(fsrMv3D);          add(fsrNormalsOct10A2);
        add(fsrDiffAlbedo);    add(fsrSpecAlbedo);    add(fsrDirectDiffIn);
        add(fsrDirectSpecIn);  add(fsrIndirDiffIn);   add(fsrIndirSpecIn);
        add(fsrDomLightHitIn); add(fsrDirectDiffOut); add(fsrDirectSpecOut);
        add(fsrIndirDiffOut);  add(fsrIndirSpecOut);  add(fsrSunVisOut);
        return total;
    }
};

// ============================================================================
// RtAiDenoiser Public API
// ============================================================================
RtAiDenoiser::RtAiDenoiser() : m_impl(std::make_unique<Impl>()) {}
RtAiDenoiser::~RtAiDenoiser() { Shutdown(); }

bool RtAiDenoiser::Initialize(
    ID3D12Device5* device,
    ID3D12CommandQueue* cmdQueue,
    IDXGIAdapter1* adapter,
    const RtAiDenoiserPackShaders& packShaders,
    std::string& outError,
    const RtAiDenoiserDescriptorSlice* externalDescSlice,
    const wchar_t* backendSearchDir)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    outError.clear();

    if (!device) {
        outError = "RtAiDenoiser::Initialize: device is null";
        return false;
    }

    m_impl->device   = device;
    m_impl->cmdQueue = cmdQueue;
    m_impl->descSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_impl->gpuCaps  = DetectGpuDenoiserCaps(adapter, device);
    m_impl->searchDirW = (backendSearchDir && *backendSearchDir) ? backendSearchDir : L"";
    m_impl->InitDefaultStatuses();

    if (externalDescSlice && externalDescSlice->heap && externalDescSlice->capacity >= RequiredDescriptorCount()) {
        m_impl->activeHeap        = externalDescSlice->heap;
        m_impl->descBaseIndex     = externalDescSlice->baseIndex;
        m_impl->descCapacity      = externalDescSlice->capacity;
        m_impl->dispatchesPerSlot = externalDescSlice->capacity / (RT_FRAME_RING_SLOTS * kDescsPerDispatch);
        if (externalDescSlice->descriptorSize > 0u) {
            m_impl->descSize = externalDescSlice->descriptorSize;
        }
    } else {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = RequiredDescriptorCount();
        hd.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        const HRESULT hr  = device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_impl->privateHeap));
        if (FAILED(hr)) {
            outError = "RtAiDenoiser: CreateDescriptorHeap failed (" + FormatHr(hr) + ")";
            return false;
        }
        m_impl->privateHeap->SetName(L"RtAiDenoiser_PrivateHeap");
        m_impl->activeHeap        = m_impl->privateHeap.Get();
        m_impl->descBaseIndex     = 0u;
        m_impl->descCapacity      = hd.NumDescriptors;
        m_impl->dispatchesPerSlot = kDispatchesPerSlot;
    }

    if (!m_impl->CreateRootSignature(outError) ||
        !m_impl->CreateComputePso(packShaders.packDlssRrCs,     L"RtAi_PackDlssRrCS",     m_impl->packDlssPso,     outError) ||
        !m_impl->CreateComputePso(packShaders.packFsrRrCs,      L"RtAi_PackFsrRrCS",      m_impl->packFsrPso,      outError) ||
        !m_impl->CreateComputePso(packShaders.compositeFsrRrCs, L"RtAi_CompositeFsrRrCS", m_impl->compositeFsrPso, outError) ||
        !m_impl->CreateComputePso(packShaders.finalizeDlssRrCs, L"RtAi_FinalizeDlssRrCS", m_impl->finalizeDlssPso, outError) ||
        !m_impl->CreateStaticResources(outError)) {
        return false;
    }

    // Probe any backends already registered before Initialize()
    m_impl->ProbeAndTryInitBackend(m_impl->dlssBackend.get(), m_impl->dlssStatus, m_impl->gpuCaps.autoEligibleDlssRr);
    m_impl->ProbeAndTryInitBackend(m_impl->fsrBackend.get(),  m_impl->fsrStatus,  m_impl->gpuCaps.autoEligibleFsrRr);

    m_impl->resolvedBackend = m_impl->ResolveBackendLocked(m_impl->lastFallbackReason);
    m_impl->initialized     = true;
    m_impl->pendingReset    = true;
    return true;
}

void RtAiDenoiser::RegisterBackend(std::unique_ptr<IRtAiDenoiserBackend> backend) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!backend) return;

    const RtAiDenoiserBackendId id = backend->Id();
    if (id == RtAiDenoiserBackendId::DlssRayReconstruction) {
        if (m_impl->dlssBackend) m_impl->dlssBackend->Shutdown();
        m_impl->dlssBackend = std::move(backend);
        if (m_impl->initialized) {
            const bool eagerInit = m_impl->gpuCaps.autoEligibleDlssRr ||
                                   m_impl->requestedMode == RtAiDenoiserMode::DlssRayReconstruction;
            m_impl->ProbeAndTryInitBackend(m_impl->dlssBackend.get(), m_impl->dlssStatus, eagerInit);
            m_impl->resolvedBackend = m_impl->ResolveBackendLocked(m_impl->lastFallbackReason);
        }
    } else if (id == RtAiDenoiserBackendId::FsrRayRegeneration) {
        if (m_impl->fsrBackend) m_impl->fsrBackend->Shutdown();
        m_impl->fsrBackend = std::move(backend);
        if (m_impl->initialized) {
            const bool eagerInit = m_impl->gpuCaps.autoEligibleFsrRr ||
                                   m_impl->requestedMode == RtAiDenoiserMode::FsrRayRegeneration;
            m_impl->ProbeAndTryInitBackend(m_impl->fsrBackend.get(), m_impl->fsrStatus, eagerInit);
            m_impl->resolvedBackend = m_impl->ResolveBackendLocked(m_impl->lastFallbackReason);
        }
    }
}

void RtAiDenoiser::SetSvgfFallback(RtDenoiserSystem* svgf) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->svgfFallback            = svgf;
    m_impl->svgfStatus.initialized  = (svgf != nullptr);
    m_impl->svgfStatus.featureReady = (svgf != nullptr);
    m_impl->svgfStatus.unavailableReason = (svgf != nullptr) ? "" : "Built-in SVGF fallback not attached";
}

void RtAiDenoiser::SetMode(RtAiDenoiserMode mode) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->requestedMode == mode) return;
    m_impl->requestedMode = mode;
    m_impl->pendingReset  = true;
    if (m_impl->initialized) {
        m_impl->resolvedBackend = m_impl->ResolveBackendLocked(m_impl->lastFallbackReason);
        // Defer-evict unused AI pools when explicitly forcing SVGF v2 (0 extra MiB after ring retires!)
        if (m_impl->resolvedBackend == RtAiDenoiserBackendId::SvgfV2) {
            m_impl->ReleaseDlssPool(true);
            m_impl->ReleaseFsrPool(true);
        }
    }
}

RtAiDenoiserMode RtAiDenoiser::Mode() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->requestedMode;
}

void RtAiDenoiser::SetQuality(RtAiDenoiserQuality quality) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->quality == quality) return;
    m_impl->quality      = quality;
    m_impl->pendingReset = true;
}

RtAiDenoiserQuality RtAiDenoiser::Quality() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->quality;
}

void RtAiDenoiser::BeginFrame(uint32_t frameSlot) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const uint32_t s = frameSlot % RT_FRAME_RING_SLOTS;
    m_impl->lastRingSlot = s;
    m_impl->deferredReleases[s].clear();
    m_impl->slotDispatchCursor[s] = 0u;
    if (m_impl->svgfFallback) {
        m_impl->svgfFallback->BeginFrame(frameSlot);
    }
}

bool RtAiDenoiser::EnsureResolution(
    ID3D12GraphicsCommandList4* cmdList,
    uint32_t width,
    uint32_t height,
    bool reversedDepth,
    uint32_t signalMask,
    std::string& outError)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    outError.clear();
    if (!m_impl->initialized || width == 0u || height == 0u) {
        outError = "RtAiDenoiser::EnsureResolution: invalid state or dimensions";
        return false;
    }

    m_impl->activeWidth     = width;
    m_impl->activeHeight    = height;
    m_impl->resolvedBackend = m_impl->ResolveBackendLocked(m_impl->lastFallbackReason);

    if (m_impl->resolvedBackend == RtAiDenoiserBackendId::DlssRayReconstruction && m_impl->dlssBackend) {
        m_impl->ReleaseFsrPool();
        if (!m_impl->EnsureDlssPool(width, height, outError) ||
            (cmdList && !m_impl->dlssBackend->EnsureFeature(cmdList, width, height, width, height, m_impl->quality, reversedDepth, signalMask, outError))) {
            m_impl->lastFallbackReason = outError;
            m_impl->resolvedBackend    = RtAiDenoiserBackendId::SvgfV2;
            m_impl->ReleaseDlssPool();
        }
    } else if (m_impl->resolvedBackend == RtAiDenoiserBackendId::FsrRayRegeneration && m_impl->fsrBackend) {
        m_impl->ReleaseDlssPool();
        if (!m_impl->EnsureFsrPool(width, height, outError) ||
            !m_impl->fsrBackend->EnsureFeature(cmdList, width, height, width, height, m_impl->quality, reversedDepth, signalMask, outError)) {
            m_impl->lastFallbackReason = outError;
            m_impl->resolvedBackend    = RtAiDenoiserBackendId::SvgfV2;
            m_impl->ReleaseFsrPool();
        }
    }

    if (m_impl->resolvedBackend == RtAiDenoiserBackendId::SvgfV2 && m_impl->svgfFallback) {
        return m_impl->svgfFallback->EnsureResolution(width, height, outError);
    }
    return true;
}

void RtAiDenoiser::OnResize() {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->ReleaseDlssPool(false);
    m_impl->ReleaseFsrPool(false);
    m_impl->svgfAutoNrdNormRough.Reset();
    for (uint32_t i = 0u; i < RT_FRAME_RING_SLOTS; ++i) {
        m_impl->deferredReleases[i].clear();
    }
    m_impl->pendingReset = true;
    if (m_impl->dlssBackend) m_impl->dlssBackend->ResetHistory();
    if (m_impl->fsrBackend)  m_impl->fsrBackend->ResetHistory();
    if (m_impl->svgfFallback) m_impl->svgfFallback->OnResize();
}

void RtAiDenoiser::ReleaseIdle() {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->ReleaseDlssPool(false);
    m_impl->ReleaseFsrPool(false);
    for (uint32_t i = 0u; i < RT_FRAME_RING_SLOTS; ++i) {
        m_impl->deferredReleases[i].clear();
    }
    if (m_impl->dlssBackend) m_impl->dlssBackend->ReleaseFeature();
    if (m_impl->fsrBackend)  m_impl->fsrBackend->ReleaseFeature();
    m_impl->pendingReset = true;
}

void RtAiDenoiser::ResetHistory() {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->pendingReset = true;
    m_impl->stillValid = false;
    if (m_impl->dlssBackend)  m_impl->dlssBackend->ResetHistory();
    if (m_impl->fsrBackend)   m_impl->fsrBackend->ResetHistory();
    if (m_impl->svgfFallback) m_impl->svgfFallback->ResetHistory();
}

void RtAiDenoiser::Shutdown() {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->dlssBackend) m_impl->dlssBackend->Shutdown();
    if (m_impl->fsrBackend)  m_impl->fsrBackend->Shutdown();

    m_impl->ReleaseDlssPool(false);
    m_impl->ReleaseFsrPool(false);
    m_impl->svgfAutoNrdNormRough.Reset();
    for (uint32_t i = 0u; i < RT_FRAME_RING_SLOTS; ++i) {
        m_impl->deferredReleases[i].clear();
    }

    if (m_impl->packCbUpload && m_impl->packCbMapped) {
        m_impl->packCbUpload->Unmap(0u, nullptr);
        m_impl->packCbMapped = nullptr;
    }
    if (m_impl->frameCbUpload && m_impl->frameCbMapped) {
        m_impl->frameCbUpload->Unmap(0u, nullptr);
        m_impl->frameCbMapped = nullptr;
    }
    m_impl->packCbUpload.Reset();
    m_impl->frameCbUpload.Reset();
    m_impl->fallbackFloat4Srv.Reset();
    m_impl->fallbackFloat1Srv.Reset();
    m_impl->fallbackUint1Srv.Reset();
    m_impl->fallbackFloat4Uav.Reset();
    m_impl->packDlssPso.Reset();
    m_impl->packFsrPso.Reset();
    m_impl->compositeFsrPso.Reset();
    m_impl->finalizeDlssPso.Reset();
    m_impl->rootSig.Reset();
    m_impl->privateHeap.Reset();
    m_impl->activeHeap = nullptr;
    m_impl->cmdQueue.Reset();
    m_impl->device.Reset();
    m_impl->initialized = false;
}

bool RtAiDenoiser::RecordDenoise(
    ID3D12GraphicsCommandList4* cmdList,
    const RtAiDenoiserInputs& inputs,
    RtAiDenoiserResult& outResult)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    outResult = {};
    if (!m_impl->initialized || !cmdList || inputs.width == 0u || inputs.height == 0u) {
        outResult.statusMessage = "RtAiDenoiser not initialized or invalid dimensions";
        return false;
    }

    m_impl->activeWidth  = inputs.width;
    m_impl->activeHeight = inputs.height;

    // Clear per-frame active flags before routing
    m_impl->dlssStatus.active = false;
    m_impl->fsrStatus.active  = false;
    m_impl->svgfStatus.active = false;

    std::string fallbackReason;
    const RtAiDenoiserBackendId target = m_impl->ResolveBackendLocked(fallbackReason);
    m_impl->resolvedBackend = target;

    if (target == RtAiDenoiserBackendId::DlssRayReconstruction) {
        std::string err;
        if (m_impl->RunDlssPath(cmdList, inputs, outResult, err)) {
            m_impl->lastExecuted = RtAiDenoiserBackendId::DlssRayReconstruction;
            m_impl->lastFallbackReason.clear();
            return true;
        }
        // Seamless same-frame fallback to Crisp SVGF v2 on any runtime error
        fallbackReason = err.empty() ? "DLSS-RR runtime failure" : err;
        m_impl->lastFallbackReason = fallbackReason;
        m_impl->resolvedBackend    = RtAiDenoiserBackendId::SvgfV2;
        m_impl->lastExecuted       = RtAiDenoiserBackendId::SvgfV2;
        return m_impl->RunSvgfFallback(cmdList, inputs, true, fallbackReason, outResult);
    }

    if (target == RtAiDenoiserBackendId::FsrRayRegeneration) {
        std::string err;
        if (m_impl->RunFsrPath(cmdList, inputs, outResult, err)) {
            m_impl->lastExecuted = RtAiDenoiserBackendId::FsrRayRegeneration;
            m_impl->lastFallbackReason.clear();
            return true;
        }
        fallbackReason = err.empty() ? "FSR-RR runtime failure" : err;
        m_impl->lastFallbackReason = fallbackReason;
        m_impl->resolvedBackend    = RtAiDenoiserBackendId::SvgfV2;
        m_impl->lastExecuted       = RtAiDenoiserBackendId::SvgfV2;
        return m_impl->RunSvgfFallback(cmdList, inputs, true, fallbackReason, outResult);
    }

    const bool isFallback =
        (m_impl->requestedMode == RtAiDenoiserMode::DlssRayReconstruction) ||
        (m_impl->requestedMode == RtAiDenoiserMode::FsrRayRegeneration) ||
        (m_impl->requestedMode == RtAiDenoiserMode::Auto &&
         m_impl->gpuCaps.recommendedAutoBackend != RtAiDenoiserBackendId::SvgfV2);

    m_impl->lastFallbackReason = fallbackReason;
    m_impl->lastExecuted       = RtAiDenoiserBackendId::SvgfV2;
    return m_impl->RunSvgfFallback(cmdList, inputs, isFallback, fallbackReason, outResult);
}

const RtGpuDenoiserCaps& RtAiDenoiser::GpuCaps() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->gpuCaps;
}

RtAiDenoiserBackendId RtAiDenoiser::ResolvedBackendId() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->resolvedBackend;
}

RtAiDenoiserBackendStatus RtAiDenoiser::BackendStatus(RtAiDenoiserBackendId id) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    switch (id) {
    case RtAiDenoiserBackendId::DlssRayReconstruction:
        return m_impl->dlssBackend ? m_impl->dlssBackend->GetStatus() : m_impl->dlssStatus;
    case RtAiDenoiserBackendId::FsrRayRegeneration:
        return m_impl->fsrBackend ? m_impl->fsrBackend->GetStatus() : m_impl->fsrStatus;
    case RtAiDenoiserBackendId::SvgfV2:
        return m_impl->svgfStatus;
    case RtAiDenoiserBackendId::None:
    default:
        return {};
    }
}

bool RtAiDenoiser::IsBackendAvailable(RtAiDenoiserBackendId id) const {
    const RtAiDenoiserBackendStatus st = BackendStatus(id);
    return st.dllPresent && st.hardwareSupported;
}

uint64_t RtAiDenoiser::AllocatedVramBytes() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    uint64_t bytes = m_impl->PoolVramBytes();
    if (m_impl->resolvedBackend == RtAiDenoiserBackendId::DlssRayReconstruction && m_impl->dlssBackend) {
        bytes += m_impl->dlssBackend->GetStatus().vramBytes;
    } else if (m_impl->resolvedBackend == RtAiDenoiserBackendId::FsrRayRegeneration && m_impl->fsrBackend) {
        bytes += m_impl->fsrBackend->GetStatus().vramBytes;
    }
    return bytes;
}

std::string RtAiDenoiser::LiveStatusText() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);

    const RtAiDenoiserBackendId active = m_impl->resolvedBackend;
    const std::string activeLabel = RtAiDenoiserBackendUiLabel(active);
    const std::string gpuShort    = m_impl->gpuCaps.adapterName.empty() ? "Unknown GPU" : m_impl->gpuCaps.adapterName;

    if (m_impl->requestedMode == RtAiDenoiserMode::SvgfV2) {
        return activeLabel + " (Manual)";
    }

    if (m_impl->requestedMode == RtAiDenoiserMode::Auto) {
        if (active == RtAiDenoiserBackendId::DlssRayReconstruction ||
            active == RtAiDenoiserBackendId::FsrRayRegeneration) {
            return activeLabel + " (Auto · " + gpuShort + ")";
        }
        if (m_impl->gpuCaps.recommendedAutoBackend != RtAiDenoiserBackendId::SvgfV2 &&
            !m_impl->lastFallbackReason.empty()) {
            return activeLabel + " (Fallback · " + m_impl->lastFallbackReason + ")";
        }
        return activeLabel + " (Auto · " + gpuShort + ")";
    }

    // Manual DLSS-RR or FSR-RR override
    const RtAiDenoiserBackendId wanted =
        (m_impl->requestedMode == RtAiDenoiserMode::DlssRayReconstruction)
            ? RtAiDenoiserBackendId::DlssRayReconstruction
            : RtAiDenoiserBackendId::FsrRayRegeneration;

    if (active == wanted) {
        return activeLabel + " (Manual · " + gpuShort + ")";
    }
    const std::string reason = m_impl->lastFallbackReason.empty()
        ? (std::string(RtAiDenoiserBackendUiLabel(wanted)) + " unavailable")
        : m_impl->lastFallbackReason;
    return activeLabel + " (Fallback · " + reason + ")";
}

std::string RtAiDenoiser::StatusSummary() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::ostringstream oss;
    oss << "ai_denoiser=" << RtAiDenoiserBackendName(m_impl->resolvedBackend)
        << " mode=" << RtAiDenoiserModeName(m_impl->requestedMode)
        << " quality=" << RtAiDenoiserQualityName(m_impl->quality)
        << " gpu_arch=\"" << m_impl->gpuCaps.archName << "\""
        << " dlss_avail=" << (m_impl->dlssStatus.dllPresent && m_impl->dlssStatus.hardwareSupported ? 1 : 0)
        << " fsr_avail=" << (m_impl->fsrStatus.dllPresent && m_impl->fsrStatus.hardwareSupported ? 1 : 0);
    if (!m_impl->lastFallbackReason.empty()) {
        oss << " fallback=\"" << m_impl->lastFallbackReason << "\"";
    }
    return oss.str();
}

void RtAiDenoiser::AppendStateJson(std::ostringstream& o) const {
    const std::string statusText = LiveStatusText();
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const RtAiDenoiserBackendStatus dlssSt = m_impl->dlssBackend ? m_impl->dlssBackend->GetStatus() : m_impl->dlssStatus;
    const RtAiDenoiserBackendStatus fsrSt  = m_impl->fsrBackend  ? m_impl->fsrBackend->GetStatus()  : m_impl->fsrStatus;

    const RtDlssDownloadStatus download = RtGetDlssDownloadStatus();
    o << ",\"rtDenoiserMode\":\""      << RtAiDenoiserModeName(m_impl->requestedMode) << "\""
      << ",\"rtDenoiserActive\":\""    << RtAiDenoiserBackendName(m_impl->resolvedBackend) << "\""
      << ",\"rtDenoiserQuality\":\""   << RtAiDenoiserQualityName(m_impl->quality) << "\""
      << ",\"rtDenoiserStatus\":\""    << JsonEscape(statusText) << "\""
      << ",\"rtDenoiserDlssAvail\":"   << ((dlssSt.dllPresent && dlssSt.hardwareSupported) ? "true" : "false")
      << ",\"rtDenoiserFsrAvail\":"    << ((fsrSt.dllPresent && fsrSt.hardwareSupported) ? "true" : "false")
      << ",\"rtDlssMissing\":"         << ((m_impl->gpuCaps.manualEligibleDlssRr && !dlssSt.dllPresent) ? "true" : "false")
      << ",\"rtDlssDownload\":\""      << RtDlssDownloadStateName(download.state) << "\""
      << ",\"rtDlssDownloadError\":\"" << JsonEscape(download.error) << "\""
      << ",\"rtDenoiserGpuArch\":\""   << JsonEscape(m_impl->gpuCaps.archName) << "\"";
}

} // namespace Filmmaker::RtLighting
