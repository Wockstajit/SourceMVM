#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "RtGlobalIllum.h"

#include <dxgi1_2.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

// Auto-include CMake MVM_DXC-generated SM 6.5 bytecode headers when present in build dir
#if defined(__has_include)
#  if __has_include("RtSharcCacheClearBytecode.h")
#    include "RtSharcCacheClearBytecode.h"
#    define MVM_HAS_RTGI_SHARC_CLEAR_BC 1
#  endif
#  if __has_include("RtSharcCacheUpdateBytecode.h")
#    include "RtSharcCacheUpdateBytecode.h"
#    define MVM_HAS_RTGI_SHARC_UPDATE_BC 1
#  endif
#  if __has_include("RtSharcCacheResolveBytecode.h")
#    include "RtSharcCacheResolveBytecode.h"
#    define MVM_HAS_RTGI_SHARC_RESOLVE_BC 1
#  endif
#  if __has_include("RtAirAmbientUpdateBytecode.h")
#    include "RtAirAmbientUpdateBytecode.h"
#    define MVM_HAS_RTGI_AIR_UPDATE_BC 1
#  endif
#  if __has_include("RtAirAmbientFillPackBytecode.h")
#    include "RtAirAmbientFillPackBytecode.h"
#    define MVM_HAS_RTGI_AIR_FILLPACK_BC 1
#  endif
#  if __has_include("RtRestirGiInitialBytecode.h")
#    include "RtRestirGiInitialBytecode.h"
#    define MVM_HAS_RTGI_RESTIR_INITIAL_BC 1
#  endif
#  if __has_include("RtRestirGiTemporalBytecode.h")
#    include "RtRestirGiTemporalBytecode.h"
#    define MVM_HAS_RTGI_RESTIR_TEMPORAL_BC 1
#  endif
#  if __has_include("RtRestirGiSpatialBytecode.h")
#    include "RtRestirGiSpatialBytecode.h"
#    define MVM_HAS_RTGI_RESTIR_SPATIAL_BC 1
#  endif
#  if __has_include("RtRestirGiResolveBytecode.h")
#    include "RtRestirGiResolveBytecode.h"
#    define MVM_HAS_RTGI_RESTIR_RESOLVE_BC 1
#  endif
#  if __has_include("RtRestirGiOfflineBytecode.h")
#    include "RtRestirGiOfflineBytecode.h"
#    define MVM_HAS_RTGI_RESTIR_OFFLINE_BC 1
#  endif
#endif

namespace Filmmaker::RtLighting {
namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t kCbAlignBytes       = 256u;
constexpr uint32_t kFrameCbStrideBytes = ((sizeof(RtLightingFrameParams) + kCbAlignBytes - 1u) / kCbAlignBytes) * kCbAlignBytes; // 768
constexpr uint32_t kHdriCbStrideBytes  = ((sizeof(HdriLightingParams) + kCbAlignBytes - 1u) / kCbAlignBytes) * kCbAlignBytes;    // 256
constexpr uint32_t kPassCbStrideBytes  = ((sizeof(RtGiPassParams) + kCbAlignBytes - 1u) / kCbAlignBytes) * kCbAlignBytes;        // 512

constexpr uint32_t kSubSliceSharc       = 0u;
constexpr uint32_t kSubSliceAirUpdate   = 1u;
constexpr uint32_t kSubSliceAirFillPack = 2u;
constexpr uint32_t kSubSliceRestirInit  = 3u;
constexpr uint32_t kSubSliceRestirSpat  = 4u;
constexpr uint32_t kSubSliceResolveOff  = 5u;

constexpr uint32_t kLightingDirtyMask =
    RT_DIRTY_GI_ALBEDO |
    RT_DIRTY_SKY_TRANSFORM |
    RT_DIRTY_SKY_CONTENT |
    RT_DIRTY_SUN |
    RT_DIRTY_LIGHTS;

inline void SetError(std::string* errorOut, const std::string& msg) {
    if (errorOut != nullptr) {
        *errorOut = msg;
    }
}

inline uint32_t DivRoundUp(uint32_t n, uint32_t d) noexcept {
    return (n + d - 1u) / d;
}

inline uint32_t SanitizeSharcSlotCount(uint32_t requested) noexcept {
    uint32_t clamped = std::clamp(requested, kSharcMinSlotCount, kSharcHighSlotCount);
    uint32_t pow2 = kSharcMinSlotCount;
    while (pow2 < clamped && pow2 < kSharcHighSlotCount) {
        pow2 <<= 1u;
    }
    return pow2;
}

inline D3D12_CPU_DESCRIPTOR_HANDLE OffsetCpu(D3D12_CPU_DESCRIPTOR_HANDLE base, uint32_t index, uint32_t descSize) noexcept {
    D3D12_CPU_DESCRIPTOR_HANDLE h = base;
    h.ptr += static_cast<SIZE_T>(index) * static_cast<SIZE_T>(descSize);
    return h;
}

inline D3D12_GPU_DESCRIPTOR_HANDLE OffsetGpu(D3D12_GPU_DESCRIPTOR_HANDLE base, uint32_t index, uint32_t descSize) noexcept {
    D3D12_GPU_DESCRIPTOR_HANDLE h = base;
    h.ptr += static_cast<UINT64>(index) * static_cast<UINT64>(descSize);
    return h;
}

inline D3D12_RESOURCE_BARRIER MakeTransition(
    ID3D12Resource* res,
    D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource = res;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    return b;
}

inline D3D12_RESOURCE_BARRIER MakeUavBarrier(ID3D12Resource* res = nullptr) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.UAV.pResource = res;
    return b;
}

inline DXGI_FORMAT ResolveTypedSrvFormat(ID3D12Resource* res, DXGI_FORMAT overrideFmt, DXGI_FORMAT fallbackFmt) noexcept {
    if (overrideFmt != DXGI_FORMAT_UNKNOWN) {
        return overrideFmt;
    }
    if (res == nullptr) {
        return fallbackFmt;
    }
    const DXGI_FORMAT raw = res->GetDesc().Format;
    switch (raw) {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:
        return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_UNKNOWN:
        return fallbackFmt;
    default:
        return raw;
    }
}

void WriteStructuredSrv(
    ID3D12Device5* device,
    D3D12_CPU_DESCRIPTOR_HANDLE dst,
    ID3D12Resource* res,
    uint32_t elementCount,
    uint32_t strideBytes) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.FirstElement = 0;
    d.Buffer.StructureByteStride = strideBytes;
    d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;

    if (res != nullptr && elementCount > 0u) {
        const UINT64 maxElems = res->GetDesc().Width / static_cast<UINT64>(strideBytes);
        const uint32_t safeCount = static_cast<uint32_t>(std::min<UINT64>(elementCount, maxElems));
        d.Buffer.NumElements = std::max(1u, safeCount);
        device->CreateShaderResourceView(res, &d, dst);
    } else {
        d.Buffer.NumElements = 1u;
        device->CreateShaderResourceView(nullptr, &d, dst);
    }
}

void WriteTypedBufferSrv(
    ID3D12Device5* device,
    D3D12_CPU_DESCRIPTOR_HANDLE dst,
    ID3D12Resource* res,
    DXGI_FORMAT fmt,
    uint32_t elemBytes) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.FirstElement = 0;
    d.Buffer.StructureByteStride = 0u;
    d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;

    if (res != nullptr) {
        const D3D12_RESOURCE_DESC rd = res->GetDesc();
        if (rd.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && elemBytes > 0u) {
            const UINT64 count = rd.Width / static_cast<UINT64>(elemBytes);
            d.Buffer.NumElements = static_cast<UINT>(std::max<UINT64>(1ull, count));
            device->CreateShaderResourceView(res, &d, dst);
            return;
        }
    }
    d.Buffer.NumElements = 1u;
    device->CreateShaderResourceView(nullptr, &d, dst);
}

void WriteTex2DSrv(
    ID3D12Device5* device,
    D3D12_CPU_DESCRIPTOR_HANDLE dst,
    ID3D12Resource* res,
    DXGI_FORMAT overrideFmt,
    DXGI_FORMAT fallbackFmt) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = ResolveTypedSrvFormat(res, overrideFmt, fallbackFmt);
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MostDetailedMip = 0u;
    d.Texture2D.MipLevels = res != nullptr ? res->GetDesc().MipLevels : 1u;
    d.Texture2D.PlaneSlice = 0u;
    d.Texture2D.ResourceMinLODClamp = 0.0f;
    device->CreateShaderResourceView(res, &d, dst);
}

void WriteTex3DSrv(
    ID3D12Device5* device,
    D3D12_CPU_DESCRIPTOR_HANDLE dst,
    ID3D12Resource* res,
    DXGI_FORMAT fmt) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture3D.MostDetailedMip = 0u;
    d.Texture3D.MipLevels = 1u;
    d.Texture3D.ResourceMinLODClamp = 0.0f;
    device->CreateShaderResourceView(res, &d, dst);
}

void WriteStructuredUav(
    ID3D12Device5* device,
    D3D12_CPU_DESCRIPTOR_HANDLE dst,
    ID3D12Resource* res,
    uint32_t elementCount,
    uint32_t strideBytes) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements = std::max(1u, elementCount);
    d.Buffer.StructureByteStride = strideBytes;
    d.Buffer.CounterOffsetInBytes = 0;
    d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
    device->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

void WriteTex2DUav(
    ID3D12Device5* device,
    D3D12_CPU_DESCRIPTOR_HANDLE dst,
    ID3D12Resource* res,
    DXGI_FORMAT fmt) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    d.Texture2D.MipSlice = 0u;
    d.Texture2D.PlaneSlice = 0u;
    device->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

void WriteTex3DUav(
    ID3D12Device5* device,
    D3D12_CPU_DESCRIPTOR_HANDLE dst,
    ID3D12Resource* res,
    DXGI_FORMAT fmt,
    uint32_t depthSlices) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
    d.Texture3D.MipSlice = 0u;
    d.Texture3D.FirstWSlice = 0u;
    d.Texture3D.WSize = depthSlices;
    device->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

bool CreateDefaultBuffer(
    ID3D12Device5* device,
    uint64_t bytes,
    D3D12_RESOURCE_STATES initialState,
    D3D12_RESOURCE_FLAGS flags,
    ComPtr<ID3D12Resource>& out,
    const wchar_t* debugName,
    std::string* errorOut) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = bytes;
    rd.Height = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = 1u;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = flags;

    HRESULT hr = device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&out));
    if (FAILED(hr)) {
        SetError(errorOut, "RtGlobalIllum: CreateCommittedResource (default buffer) failed.");
        return false;
    }
    if (debugName != nullptr) {
        out->SetName(debugName);
    }
    return true;
}

bool CreateUploadBuffer(
    ID3D12Device5* device,
    uint64_t bytes,
    ComPtr<ID3D12Resource>& out,
    uint8_t** mappedOut,
    const wchar_t* debugName,
    std::string* errorOut) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = bytes;
    rd.Height = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = 1u;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_NONE;

    HRESULT hr = device->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&out));
    if (FAILED(hr)) {
        SetError(errorOut, "RtGlobalIllum: CreateCommittedResource (upload buffer) failed.");
        return false;
    }
    D3D12_RANGE readRange{0, 0};
    void* ptr = nullptr;
    hr = out->Map(0u, &readRange, &ptr);
    if (FAILED(hr) || ptr == nullptr) {
        SetError(errorOut, "RtGlobalIllum: Map (upload buffer) failed.");
        out.Reset();
        return false;
    }
    *mappedOut = static_cast<uint8_t*>(ptr);
    if (debugName != nullptr) {
        out->SetName(debugName);
    }
    return true;
}

bool CreateDefaultTex2D(
    ID3D12Device5* device,
    uint32_t width,
    uint32_t height,
    DXGI_FORMAT fmt,
    D3D12_RESOURCE_STATES initialState,
    D3D12_RESOURCE_FLAGS flags,
    ComPtr<ID3D12Resource>& out,
    const wchar_t* debugName,
    std::string* errorOut) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = width;
    rd.Height = height;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = 1u;
    rd.Format = fmt;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = flags;

    HRESULT hr = device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&out));
    if (FAILED(hr)) {
        SetError(errorOut, "RtGlobalIllum: CreateCommittedResource (Texture2D) failed.");
        return false;
    }
    if (debugName != nullptr) {
        out->SetName(debugName);
    }
    return true;
}

bool CreateDefaultTex3D(
    ID3D12Device5* device,
    uint32_t width,
    uint32_t height,
    uint32_t depth,
    DXGI_FORMAT fmt,
    D3D12_RESOURCE_STATES initialState,
    D3D12_RESOURCE_FLAGS flags,
    ComPtr<ID3D12Resource>& out,
    const wchar_t* debugName,
    std::string* errorOut) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    rd.Width = width;
    rd.Height = height;
    rd.DepthOrArraySize = static_cast<UINT16>(depth);
    rd.MipLevels = 1u;
    rd.Format = fmt;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = flags;

    HRESULT hr = device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&out));
    if (FAILED(hr)) {
        SetError(errorOut, "RtGlobalIllum: CreateCommittedResource (Texture3D) failed.");
        return false;
    }
    if (debugName != nullptr) {
        out->SetName(debugName);
    }
    return true;
}

RtGiShaderBytecode ResolveDefaultBytecodes(const RtGiShaderBytecode* overrideBytecodes) {
    RtGiShaderBytecode bc{};
#if defined(MVM_HAS_RTGI_SHARC_CLEAR_BC)
    bc.sharcClear = {g_RtSharcCacheClear, sizeof(g_RtSharcCacheClear)};
#endif
#if defined(MVM_HAS_RTGI_SHARC_UPDATE_BC)
    bc.sharcUpdate = {g_RtSharcCacheUpdate, sizeof(g_RtSharcCacheUpdate)};
#endif
#if defined(MVM_HAS_RTGI_SHARC_RESOLVE_BC)
    bc.sharcResolve = {g_RtSharcCacheResolve, sizeof(g_RtSharcCacheResolve)};
#endif
#if defined(MVM_HAS_RTGI_AIR_UPDATE_BC)
    bc.airUpdate = {g_RtAirAmbientUpdate, sizeof(g_RtAirAmbientUpdate)};
#endif
#if defined(MVM_HAS_RTGI_AIR_FILLPACK_BC)
    bc.airFillAndPack = {g_RtAirAmbientFillPack, sizeof(g_RtAirAmbientFillPack)};
#endif
#if defined(MVM_HAS_RTGI_RESTIR_INITIAL_BC)
    bc.restirInitial = {g_RtRestirGiInitial, sizeof(g_RtRestirGiInitial)};
#endif
#if defined(MVM_HAS_RTGI_RESTIR_TEMPORAL_BC)
    bc.restirTemporal = {g_RtRestirGiTemporal, sizeof(g_RtRestirGiTemporal)};
#endif
#if defined(MVM_HAS_RTGI_RESTIR_SPATIAL_BC)
    bc.restirSpatial = {g_RtRestirGiSpatial, sizeof(g_RtRestirGiSpatial)};
#endif
#if defined(MVM_HAS_RTGI_RESTIR_RESOLVE_BC)
    bc.restirResolve = {g_RtRestirGiResolve, sizeof(g_RtRestirGiResolve)};
#endif
#if defined(MVM_HAS_RTGI_RESTIR_OFFLINE_BC)
    bc.offlinePathTrace = {g_RtRestirGiOffline, sizeof(g_RtRestirGiOffline)};
#endif

    if (overrideBytecodes != nullptr) {
        auto apply = [](RtGiBytecodeSpan& dst, const RtGiBytecodeSpan& src) {
            if (src.IsValid()) {
                dst = src;
            }
        };
        apply(bc.sharcClear, overrideBytecodes->sharcClear);
        apply(bc.sharcUpdate, overrideBytecodes->sharcUpdate);
        apply(bc.sharcResolve, overrideBytecodes->sharcResolve);
        apply(bc.airUpdate, overrideBytecodes->airUpdate);
        apply(bc.airFillAndPack, overrideBytecodes->airFillAndPack);
        apply(bc.restirInitial, overrideBytecodes->restirInitial);
        apply(bc.restirTemporal, overrideBytecodes->restirTemporal);
        apply(bc.restirSpatial, overrideBytecodes->restirSpatial);
        apply(bc.restirResolve, overrideBytecodes->restirResolve);
        apply(bc.offlinePathTrace, overrideBytecodes->offlinePathTrace);
    }
    return bc;
}

bool CreateComputePso(
    ID3D12Device5* device,
    ID3D12RootSignature* rootSig,
    const RtGiBytecodeSpan& span,
    ComPtr<ID3D12PipelineState>& outPso,
    const char* name,
    const wchar_t* debugName,
    std::string* errorOut) {
    if (!span.IsValid()) {
        SetError(errorOut, std::string("RtGlobalIllum: missing SM 6.5 DXIL bytecode for ") + name);
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = rootSig;
    desc.CS.pShaderBytecode = span.data;
    desc.CS.BytecodeLength = span.size;
    HRESULT hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&outPso));
    if (FAILED(hr)) {
        SetError(errorOut, std::string("RtGlobalIllum: CreateComputePipelineState failed for ") + name);
        return false;
    }
    if (debugName != nullptr) {
        outPso->SetName(debugName);
    }
    return true;
}

} // namespace

// ============================================================================
// Lifecycle
// ============================================================================
RtGlobalIllum::~RtGlobalIllum() {
    Shutdown();
}

bool RtGlobalIllum::Initialize(
    ID3D12Device5* d3d12Device,
    ID3D11Device* d3d11Device,
    const RtGiConfig& config,
    const RtGiShaderBytecode* overrideBytecodes,
    std::string* errorOut) {
    Shutdown();

    if (d3d12Device == nullptr) {
        SetError(errorOut, "RtGlobalIllum::Initialize: d3d12Device is null.");
        return false;
    }

    m_device = d3d12Device;
    m_config = config;
    m_sharcSlotCount = SanitizeSharcSlotCount(config.sharcSlotCount);
    m_config.sharcSlotCount = m_sharcSlotCount;
    m_config.airCellPitch = std::max(8.0f, config.airCellPitch);
    m_config.cacheUpdateStride = std::clamp(config.cacheUpdateStride, 2u, 16u);
    m_config.interactiveSpp = std::clamp(config.interactiveSpp, 1u, 4u);
    m_descSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    const RtGiShaderBytecode codes = ResolveDefaultBytecodes(overrideBytecodes);

    if (!CreateRootSignature(errorOut) ||
        !CreatePipelines(codes, errorOut) ||
        !CreatePersistentResources(d3d11Device, errorOut) ||
        !CreateUploadRings(errorOut)) {
        Shutdown();
        return false;
    }

    m_pendingCacheClear = true;
    m_pendingTemporalReset = true;
    m_airHistoryValid = false;
    m_dirtyRampRemaining = 0u;
    m_reservoirHistorySlot = 0u;
    m_initialized = true;
    RecomputeVramStats();
    return true;
}

void RtGlobalIllum::Shutdown() {
    for (uint32_t i = 0u; i < RT_FRAME_RING_SLOTS; ++i) {
        if (m_ringSlots[i].frameCbUpload) {
            m_ringSlots[i].frameCbUpload->Unmap(0u, nullptr);
        }
        if (m_ringSlots[i].hdriCbUpload) {
            m_ringSlots[i].hdriCbUpload->Unmap(0u, nullptr);
        }
        if (m_ringSlots[i].passCbUpload) {
            m_ringSlots[i].passCbUpload->Unmap(0u, nullptr);
        }
        m_ringSlots[i] = {};
    }

    m_offlineAccum.Reset();
    m_rtgiOut.Reset();
    m_reservoirs[0].Reset();
    m_reservoirs[1].Reset();

    m_airAtlasSharedSrv.Reset();
    m_airAtlasSharedD3D11.Reset();
    m_airAtlasSharedD3D12.Reset();
    m_airAtlasPrivate.Reset();
    for (uint32_t s = 0u; s < 2u; ++s) {
        for (uint32_t c = 0u; c < 3u; ++c) {
            m_airSh[s][c].Reset();
        }
    }

    m_sharcMeta.Reset();
    m_sharcResolved.Reset();
    m_sharcAccum.Reset();
    m_sharcKeys.Reset();

    m_offlinePathTracePso.Reset();
    m_restirResolvePso.Reset();
    m_restirSpatialPso.Reset();
    m_restirTemporalPso.Reset();
    m_restirInitialPso.Reset();
    m_airFillAndPackPso.Reset();
    m_airUpdatePso.Reset();
    m_sharcResolvePso.Reset();
    m_sharcUpdatePso.Reset();
    m_sharcClearPso.Reset();

    m_rootSig.Reset();
    m_device.Reset();

    m_sharcState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    m_airState[0] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    m_airState[1] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    m_airAtlasPrivateState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    m_reservoirState[0] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    m_reservoirState[1] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    m_rtgiOutState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    m_offlineAccumState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    m_width = 0u;
    m_height = 0u;
    m_giWidth = 0u;
    m_giHeight = 0u;
    m_descSize = 0u;
    m_dirtyRampRemaining = 0u;
    m_reservoirHistorySlot = 0u;
    m_vramStats = {};
    m_pendingCacheClear = true;
    m_pendingTemporalReset = true;
    m_airHistoryValid = false;
    m_initialized = false;
}

void RtGlobalIllum::UpdateConfig(const RtGiConfig& config) {
    const uint32_t keepSlots = m_sharcSlotCount;
    const float keepPitch = m_config.airCellPitch;
    const bool keepShared = m_config.createSharedD3D11AirAtlas;
    const bool prevSpatial = m_config.enableSpatialReuse;
    m_config = config;
    m_config.sharcSlotCount = keepSlots;
    m_config.airCellPitch = keepPitch;
    m_config.createSharedD3D11AirAtlas = keepShared;
    m_config.cacheUpdateStride = std::clamp(config.cacheUpdateStride, 2u, 16u);
    m_config.interactiveSpp = std::clamp(config.interactiveSpp, 1u, 4u);
    if (prevSpatial != m_config.enableSpatialReuse) {
        m_pendingTemporalReset = true;
    }
}

void RtGlobalIllum::OnMapChanged() {
    m_pendingCacheClear = true;
    m_pendingTemporalReset = true;
    m_airHistoryValid = false;
    m_dirtyRampRemaining = 0u;
    m_reservoirHistorySlot = 0u;
}

void RtGlobalIllum::NotifyLightingDirty(uint32_t dirtyFlags) {
    if ((dirtyFlags & kLightingDirtyMask) != 0u) {
        m_dirtyRampRemaining = std::max(m_dirtyRampRemaining, std::max(1u, m_config.dirtyRampFrameCount));
    }
    if ((dirtyFlags & RT_DIRTY_CAMERA_CUT) != 0u) {
        m_pendingTemporalReset = true;
        m_airHistoryValid = false;
    }
}

bool RtGlobalIllum::EnsureResolution(
    uint32_t width,
    uint32_t height,
    uint32_t qualityMode,
    bool halfResInteractive,
    std::string* errorOut) {
    if (!m_initialized || !m_device) {
        SetError(errorOut, "RtGlobalIllum::EnsureResolution: not initialized.");
        return false;
    }
    if (width == 0u || height == 0u) {
        SetError(errorOut, "RtGlobalIllum::EnsureResolution: invalid zero dimensions.");
        return false;
    }

    const bool offline = (qualityMode == RT_QUALITY_OFFLINE);
    const bool useHalf = !offline && halfResInteractive;
    const uint32_t targetGiW = useHalf ? DivRoundUp(width, 2u) : width;
    const uint32_t targetGiH = useHalf ? DivRoundUp(height, 2u) : height;

    const bool sameDims = (m_width == width && m_height == height && m_giWidth == targetGiW && m_giHeight == targetGiH);
    const bool sameMode = (offline == (m_qualityMode == RT_QUALITY_OFFLINE)) && (useHalf == m_halfResActive);
    const bool hasRequired = offline
        ? (m_offlineAccum != nullptr && m_reservoirs[0] == nullptr && m_reservoirs[1] == nullptr)
        : (m_rtgiOut != nullptr && m_reservoirs[0] != nullptr && m_reservoirs[1] != nullptr);
    if (sameDims && sameMode && hasRequired) {
        m_qualityMode = qualityMode;
        return true;
    }

    m_reservoirs[0].Reset();
    m_reservoirs[1].Reset();
    m_rtgiOut.Reset();
    m_offlineAccum.Reset();

    if (offline) {
        // Offline mode frees ReSTIR GI reservoir buffers (0 MiB) and allocates RGBA32F accumulation target.
        if (!CreateDefaultTex2D(
                m_device.Get(), width, height, DXGI_FORMAT_R32G32B32A32_FLOAT,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                m_offlineAccum, L"RtGi_OfflineAccum_RGBA32F", errorOut)) {
            return false;
        }
        m_offlineAccumState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    } else {
        const uint64_t reservoirBytes = static_cast<uint64_t>(targetGiW) * static_cast<uint64_t>(targetGiH) * sizeof(RtGiReservoir);
        if (!CreateDefaultBuffer(
                m_device.Get(), reservoirBytes, D3D12_RESOURCE_STATE_COMMON,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_reservoirs[0], L"RtGi_Reservoirs_0", errorOut) ||
            !CreateDefaultBuffer(
                m_device.Get(), reservoirBytes, D3D12_RESOURCE_STATE_COMMON,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_reservoirs[1], L"RtGi_Reservoirs_1", errorOut) ||
            !CreateDefaultTex2D(
                m_device.Get(), width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                m_rtgiOut, L"RtGi_InDiffRadianceHitDist_RGBA16F", errorOut)) {
            m_reservoirs[0].Reset();
            m_reservoirs[1].Reset();
            m_rtgiOut.Reset();
            return false;
        }
        m_reservoirState[0] = D3D12_RESOURCE_STATE_COMMON;
        m_reservoirState[1] = D3D12_RESOURCE_STATE_COMMON;
        m_rtgiOutState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        m_reservoirHistorySlot = 0u;
        m_pendingTemporalReset = true;
    }

    m_width = width;
    m_height = height;
    m_giWidth = targetGiW;
    m_giHeight = targetGiH;
    m_qualityMode = qualityMode;
    m_halfResActive = useHalf;
    RecomputeVramStats();
    return true;
}

// ============================================================================
// Root Signature, PSOs & Persistent GPU Allocation
// ============================================================================
bool RtGlobalIllum::CreateRootSignature(std::string* errorOut) {
    D3D12_DESCRIPTOR_RANGE1 srvRange{};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = kGiSrvTableCount; // t1..t24, space0
    srvRange.BaseShaderRegister = 1u;
    srvRange.RegisterSpace = 0u;
    srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
    srvRange.OffsetInDescriptorsFromTableStart = 0u;

    D3D12_DESCRIPTOR_RANGE1 uavRange{};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = kGiUavTableCount; // u0..u9, space0
    uavRange.BaseShaderRegister = 0u;
    uavRange.RegisterSpace = 0u;
    uavRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
    uavRange.OffsetInDescriptorsFromTableStart = 0u;

    D3D12_DESCRIPTOR_RANGE1 bindlessRanges[4]{};
    for (uint32_t i = 0u; i < 4u; ++i) {
        bindlessRanges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        bindlessRanges[i].NumDescriptors = UINT_MAX;
        bindlessRanges[i].BaseShaderRegister = 0u;
        bindlessRanges[i].RegisterSpace = i + 1u; // space1..space4
        bindlessRanges[i].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
        bindlessRanges[i].OffsetInDescriptorsFromTableStart = 0u;
    }

    D3D12_ROOT_PARAMETER1 params[10]{};
    // Params 0..2: Root CBVs (b0 = frame, b1 = hdri, b2 = giPass)
    for (uint32_t i = 0u; i < 3u; ++i) {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[i].Descriptor.ShaderRegister = i;
        params[i].Descriptor.RegisterSpace = 0u;
        params[i].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
    }
    // Param 3: Root SRV (t0 = TLAS)
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[3].Descriptor.ShaderRegister = 0u;
    params[3].Descriptor.RegisterSpace = 0u;
    params[3].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

    // Param 4: SRV table t1..t24, space0
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[4].DescriptorTable.NumDescriptorRanges = 1u;
    params[4].DescriptorTable.pDescriptorRanges = &srvRange;

    // Param 5: UAV table u0..u9, space0
    params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[5].DescriptorTable.NumDescriptorRanges = 1u;
    params[5].DescriptorTable.pDescriptorRanges = &uavRange;

    // Params 6..9: SM 6.5 unbounded bindless SRV tables (space1..space4)
    for (uint32_t i = 0u; i < 4u; ++i) {
        params[6u + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[6u + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[6u + i].DescriptorTable.NumDescriptorRanges = 1u;
        params[6u + i].DescriptorTable.pDescriptorRanges = &bindlessRanges[i];
    }

    D3D12_STATIC_SAMPLER_DESC samplers[3]{};
    // s0: LinearWrap
    samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
    samplers[0].ShaderRegister = 0u;
    samplers[0].RegisterSpace = 0u;
    samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // s1: LinearClamp
    samplers[1] = samplers[0];
    samplers[1].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].ShaderRegister = 1u;

    // s2: PointClamp
    samplers[2] = samplers[1];
    samplers[2].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samplers[2].ShaderRegister = 2u;

    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    rsDesc.Desc_1_1.NumParameters = static_cast<UINT>(std::size(params));
    rsDesc.Desc_1_1.pParameters = params;
    rsDesc.Desc_1_1.NumStaticSamplers = static_cast<UINT>(std::size(samplers));
    rsDesc.Desc_1_1.pStaticSamplers = samplers;
    rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ComPtr<ID3DBlob> serialized;
    ComPtr<ID3DBlob> errors;
    HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &serialized, &errors);
    if (FAILED(hr)) {
        std::string msg = "RtGlobalIllum: D3D12SerializeVersionedRootSignature failed";
        if (errors && errors->GetBufferPointer()) {
            msg += ": ";
            msg.append(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
        }
        SetError(errorOut, msg);
        return false;
    }

    hr = m_device->CreateRootSignature(
        0u, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&m_rootSig));
    if (FAILED(hr)) {
        SetError(errorOut, "RtGlobalIllum: CreateRootSignature failed.");
        return false;
    }
    m_rootSig->SetName(L"RtGi_UnifiedRootSig");
    return true;
}

bool RtGlobalIllum::CreatePipelines(const RtGiShaderBytecode& codes, std::string* errorOut) {
    if (!CreateComputePso(m_device.Get(), m_rootSig.Get(), codes.sharcClear, m_sharcClearPso, "CacheClearCS", L"RtGi_CacheClearPSO", errorOut) ||
        !CreateComputePso(m_device.Get(), m_rootSig.Get(), codes.sharcUpdate, m_sharcUpdatePso, "CacheUpdateCS", L"RtGi_CacheUpdatePSO", errorOut) ||
        !CreateComputePso(m_device.Get(), m_rootSig.Get(), codes.sharcResolve, m_sharcResolvePso, "CacheResolveCS", L"RtGi_CacheResolvePSO", errorOut) ||
        !CreateComputePso(m_device.Get(), m_rootSig.Get(), codes.airUpdate, m_airUpdatePso, "AirAmbientUpdateCS", L"RtGi_AirUpdatePSO", errorOut) ||
        !CreateComputePso(m_device.Get(), m_rootSig.Get(), codes.airFillAndPack, m_airFillAndPackPso, "AirAmbientFillAndPackCS", L"RtGi_AirFillPackPSO", errorOut) ||
        !CreateComputePso(m_device.Get(), m_rootSig.Get(), codes.restirInitial, m_restirInitialPso, "RtgiInitialTraceCS", L"RtGi_RestirInitialPSO", errorOut) ||
        !CreateComputePso(m_device.Get(), m_rootSig.Get(), codes.restirTemporal, m_restirTemporalPso, "RtgiTemporalReuseCS", L"RtGi_RestirTemporalPSO", errorOut) ||
        !CreateComputePso(m_device.Get(), m_rootSig.Get(), codes.restirSpatial, m_restirSpatialPso, "RtgiSpatialReuseCS", L"RtGi_RestirSpatialPSO", errorOut) ||
        !CreateComputePso(m_device.Get(), m_rootSig.Get(), codes.restirResolve, m_restirResolvePso, "RtgiResolveUpsampleCS", L"RtGi_RestirResolvePSO", errorOut)) {
        return false;
    }

    if (codes.offlinePathTrace.IsValid()) {
        // RtgiOfflinePathTraceCS performs typed UAV loads on RGBA32F accumulation target
        D3D12_FEATURE_DATA_D3D12_OPTIONS opt{};
        const bool supportsTypedUavLoad =
            SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opt, sizeof(opt))) &&
            opt.TypedUAVLoadAdditionalFormats != FALSE;
        if (!supportsTypedUavLoad) {
            SetError(errorOut, "RtGlobalIllum: device lacks TypedUAVLoadAdditionalFormats required for RtgiOfflinePathTraceCS.");
            return false;
        }
        if (!CreateComputePso(
                m_device.Get(), m_rootSig.Get(), codes.offlinePathTrace, m_offlinePathTracePso,
                "RtgiOfflinePathTraceCS", L"RtGi_OfflinePathTracePSO", errorOut)) {
            return false;
        }
    }
    return true;
}

bool RtGlobalIllum::CreatePersistentResources(ID3D11Device* d3d11Device, std::string* errorOut) {
    const uint64_t slots = static_cast<uint64_t>(m_sharcSlotCount);
    // SHaRC: keys (8B) + accum (16B) + resolved FP16 (8B) + meta (4B) = 36 B/slot (72.0 MiB @ 2M)
    if (!CreateDefaultBuffer(
            m_device.Get(), slots * 8ull, D3D12_RESOURCE_STATE_COMMON,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_sharcKeys, L"RtGi_SharcKeys", errorOut) ||
        !CreateDefaultBuffer(
            m_device.Get(), slots * 16ull, D3D12_RESOURCE_STATE_COMMON,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_sharcAccum, L"RtGi_SharcAccum", errorOut) ||
        !CreateDefaultBuffer(
            m_device.Get(), slots * 8ull, D3D12_RESOURCE_STATE_COMMON,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_sharcResolved, L"RtGi_SharcResolved", errorOut) ||
        !CreateDefaultBuffer(
            m_device.Get(), slots * 4ull, D3D12_RESOURCE_STATE_COMMON,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_sharcMeta, L"RtGi_SharcMeta", errorOut)) {
        return false;
    }
    m_sharcState = D3D12_RESOURCE_STATE_COMMON;

    // Air Ambient 32x32x16 RGBA16F ping-pong sets (set 0 = finalized SRV, set 1 = raw UAV)
    static constexpr const wchar_t* kAirNames[2][3] = {
        {L"RtGi_AirSh0_R", L"RtGi_AirSh0_G", L"RtGi_AirSh0_B"},
        {L"RtGi_AirSh1_R", L"RtGi_AirSh1_G", L"RtGi_AirSh1_B"},
    };
    const D3D12_RESOURCE_STATES airInitStates[2] = {
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
    };
    for (uint32_t s = 0u; s < 2u; ++s) {
        for (uint32_t c = 0u; c < 3u; ++c) {
            if (!CreateDefaultTex3D(
                    m_device.Get(), kAirAmbientDimX, kAirAmbientDimY, kAirAmbientDimZ,
                    DXGI_FORMAT_R16G16B16A16_FLOAT, airInitStates[s],
                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, m_airSh[s][c], kAirNames[s][c], errorOut)) {
                return false;
            }
        }
        m_airState[s] = airInitStates[s];
    }

    // Private 512x96 RGBA16F Texture2D slice-atlas UAV
    if (!CreateDefaultTex2D(
            m_device.Get(), kAirAtlasWidth, kAirAtlasHeight, DXGI_FORMAT_R16G16B16A16_FLOAT,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            m_airAtlasPrivate, L"RtGi_AirAtlasPrivate_512x96", errorOut)) {
        return false;
    }
    m_airAtlasPrivateState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    // Optional D3D11 <-> D3D12 strictly Texture2D-only SHARED_NTHANDLE 512x96 RGBA16F atlas
    if (m_config.createSharedD3D11AirAtlas && d3d11Device != nullptr) {
        if (!CreateSharedAirAtlas(d3d11Device, errorOut)) {
            return false;
        }
    }
    return true;
}

bool RtGlobalIllum::CreateSharedAirAtlas(ID3D11Device* d3d11Device, std::string* errorOut) {
    // Strictly Texture2D-only SHARED_NTHANDLE interop (#49 / #50 / #52)
    D3D11_TEXTURE2D_DESC td{};
    td.Width = kAirAtlasWidth;
    td.Height = kAirAtlasHeight;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1u;
    td.SampleDesc.Quality = 0u;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = 0u;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

    HRESULT hr = d3d11Device->CreateTexture2D(&td, nullptr, &m_airAtlasSharedD3D11);
    if (FAILED(hr)) {
        SetError(errorOut, "RtGlobalIllum: CreateTexture2D (SHARED_NTHANDLE 512x96 AirAtlas) failed.");
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = td.Format;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MostDetailedMip = 0u;
    srvd.Texture2D.MipLevels = 1u;
    hr = d3d11Device->CreateShaderResourceView(m_airAtlasSharedD3D11.Get(), &srvd, &m_airAtlasSharedSrv);
    if (FAILED(hr)) {
        SetError(errorOut, "RtGlobalIllum: CreateShaderResourceView (AirAtlas D3D11 SRV) failed.");
        return false;
    }

    ComPtr<IDXGIResource1> dxgiRes;
    hr = m_airAtlasSharedD3D11.As(&dxgiRes);
    if (FAILED(hr)) {
        SetError(errorOut, "RtGlobalIllum: QueryInterface(IDXGIResource1) failed on AirAtlas.");
        return false;
    }

    HANDLE sharedHandle = nullptr;
    hr = dxgiRes->CreateSharedHandle(
        nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &sharedHandle);
    if (FAILED(hr) || sharedHandle == nullptr) {
        SetError(errorOut, "RtGlobalIllum: CreateSharedHandle failed on AirAtlas.");
        return false;
    }

    hr = m_device->OpenSharedHandle(sharedHandle, IID_PPV_ARGS(&m_airAtlasSharedD3D12));
    CloseHandle(sharedHandle);
    if (FAILED(hr)) {
        SetError(errorOut, "RtGlobalIllum: ID3D12Device::OpenSharedHandle failed on AirAtlas.");
        return false;
    }
    m_airAtlasSharedD3D12->SetName(L"RtGi_AirAtlasShared_512x96");
    return true;
}

bool RtGlobalIllum::CreateUploadRings(std::string* errorOut) {
    const uint64_t passRingBytes = static_cast<uint64_t>(kPassCbStrideBytes) * static_cast<uint64_t>(kGiMaxPassCbsPerFrame);
    for (uint32_t i = 0u; i < RT_FRAME_RING_SLOTS; ++i) {
        if (!CreateUploadBuffer(m_device.Get(), kFrameCbStrideBytes, m_ringSlots[i].frameCbUpload, &m_ringSlots[i].frameCbMapped, L"RtGi_FrameCbUpload", errorOut) ||
            !CreateUploadBuffer(m_device.Get(), kHdriCbStrideBytes, m_ringSlots[i].hdriCbUpload, &m_ringSlots[i].hdriCbMapped, L"RtGi_HdriCbUpload", errorOut) ||
            !CreateUploadBuffer(m_device.Get(), passRingBytes, m_ringSlots[i].passCbUpload, &m_ringSlots[i].passCbMapped, L"RtGi_PassCbUpload", errorOut)) {
            return false;
        }
        m_ringSlots[i].nextPassCbIdx = 0u;
    }
    return true;
}

// ============================================================================
// VRAM Accounting & Consumer Transforms
// ============================================================================
RtGiVramStats RtGlobalIllum::EstimateVram(
    uint32_t width,
    uint32_t height,
    uint32_t qualityMode,
    bool halfResInteractive,
    uint32_t sharcSlotCount) {
    RtGiVramStats st{};
    const uint64_t slots = static_cast<uint64_t>(SanitizeSharcSlotCount(sharcSlotCount));
    st.sharcBytes = slots * (8ull + 16ull + 8ull + 4ull); // 36 B/slot (72.0 MiB @ 2M)

    const uint64_t air3dOne = static_cast<uint64_t>(kAirAmbientDimX) * kAirAmbientDimY * kAirAmbientDimZ * 8ull;
    const uint64_t airAtlasOne = static_cast<uint64_t>(kAirAtlasWidth) * kAirAtlasHeight * 8ull;
    st.airAmbientBytes = (air3dOne * 6ull) + (airAtlasOne * 2ull); // 0.75 + 0.75 = 1.50 MiB

    const uint64_t cbOneSlot = static_cast<uint64_t>(kFrameCbStrideBytes) + kHdriCbStrideBytes +
                               static_cast<uint64_t>(kPassCbStrideBytes) * kGiMaxPassCbsPerFrame;
    st.cbUploadBytes = cbOneSlot * RT_FRAME_RING_SLOTS;

    if (width > 0u && height > 0u) {
        if (qualityMode == RT_QUALITY_OFFLINE) {
            st.offlineAccumBytes = static_cast<uint64_t>(width) * height * 16ull; // RGBA32F
        } else {
            const uint32_t giW = halfResInteractive ? DivRoundUp(width, 2u) : width;
            const uint32_t giH = halfResInteractive ? DivRoundUp(height, 2u) : height;
            st.restirReservoirBytes = static_cast<uint64_t>(giW) * giH * sizeof(RtGiReservoir) * 2ull;
            st.rtgiOutputBytes = static_cast<uint64_t>(width) * height * 8ull; // RGBA16F
        }
    }
    return st;
}

void RtGlobalIllum::RecomputeVramStats() {
    m_vramStats = EstimateVram(m_width, m_height, m_qualityMode, m_halfResActive, m_sharcSlotCount);
    if (!m_airAtlasSharedD3D12) {
        const uint64_t airAtlasOne = static_cast<uint64_t>(kAirAtlasWidth) * kAirAtlasHeight * 8ull;
        if (m_vramStats.airAmbientBytes >= airAtlasOne) {
            m_vramStats.airAmbientBytes -= airAtlasOne;
        }
    }
}

RtFloat4 RtGlobalIllum::AirAmbientOriginAndPitch() const {
    return {m_airOrigin.x, m_airOrigin.y, m_airOrigin.z, m_config.airCellPitch};
}

RtFloat4 RtGlobalIllum::AirAmbientOriginAndInvPitch() const {
    const float invPitch = m_config.airCellPitch > 1e-4f ? (1.0f / m_config.airCellPitch) : (1.0f / kAirAmbientCellPitch);
    return {m_airOrigin.x, m_airOrigin.y, m_airOrigin.z, invPitch};
}

RtFloat4 RtGlobalIllum::AirAmbientExtentAndValid() const {
    const float pitch = m_config.airCellPitch;
    return {
        pitch * static_cast<float>(kAirAmbientDimX),
        pitch * static_cast<float>(kAirAmbientDimY),
        pitch * static_cast<float>(kAirAmbientDimZ),
        m_airHistoryValid ? 1.0f : 0.0f,
    };
}

// ============================================================================
// Per-Frame Parameter & Descriptor Helpers
// ============================================================================
void RtGlobalIllum::AdvanceDirtyRamp(uint32_t dirtyFlags) {
    if ((dirtyFlags & kLightingDirtyMask) != 0u) {
        m_dirtyRampRemaining = std::max(1u, m_config.dirtyRampFrameCount);
    } else if (m_dirtyRampRemaining > 0u) {
        --m_dirtyRampRemaining;
    }
}

void RtGlobalIllum::UpdateAirOriginForCamera(const RtFloat3& camPos, bool cameraCut) {
    const float pitch = std::max(8.0f, m_config.airCellPitch);
    const float halfX = 0.5f * pitch * static_cast<float>(kAirAmbientDimX);
    const float halfY = 0.5f * pitch * static_cast<float>(kAirAmbientDimY);
    const float halfZ = 0.5f * pitch * static_cast<float>(kAirAmbientDimZ);

    const RtFloat3 snapped{
        std::floor(camPos.x / pitch) * pitch - halfX,
        std::floor(camPos.y / pitch) * pitch - halfY,
        std::floor(camPos.z / pitch) * pitch - halfZ,
    };

    if (!m_airHistoryValid || cameraCut) {
        m_prevAirOrigin = snapped;
    } else {
        m_prevAirOrigin = m_airOrigin;
    }
    m_airOrigin = snapped;
}

RtGiPassParams RtGlobalIllum::BuildPassParams(
    const RtGiInputs& inputs,
    uint32_t spatialPassIdx,
    uint32_t offlineBatchStart,
    uint32_t offlineBatchCount,
    uint32_t offlineMaxBounces,
    bool offlineUseTermCache) const {
    RtGiPassParams p{};
    p.weather = inputs.weather;
    for (uint32_t i = 0u; i < RT_MAX_SMOKES; ++i) {
        p.smokeVolumes[i] = inputs.smokeVolumes[i];
    }

    const bool fastRamp = (m_dirtyRampRemaining > 0u);
    const float maxSamples = fastRamp ? m_config.sharcMaxSamplesDirty : m_config.sharcMaxSamplesSteady;
    const float airBlend = fastRamp ? m_config.airBlendDirty : m_config.airBlendSteady;

    p.sharcParams = {
        std::max(2.0f, m_config.sharcBaseCellSize),
        std::max(32.0f, m_config.sharcBaseDist),
        std::max(1.0f, maxSamples),
        std::max(64.0f, m_config.sharcFixedScale),
    };
    p.airOriginAndPitch = {m_airOrigin.x, m_airOrigin.y, m_airOrigin.z, m_config.airCellPitch};
    p.prevAirOriginAndBlend = {m_prevAirOrigin.x, m_prevAirOrigin.y, m_prevAirOrigin.z, std::clamp(airBlend, 0.01f, 1.0f)};
    p.giTuning = {
        std::max(0.0f, m_config.bounceGain),
        std::max(0.0f, m_config.skyGain),
        std::max(0.001f, m_config.smokeExtinction),
        static_cast<float>(std::clamp(offlineMaxBounces, 2u, 8u)),
    };
    p.giDims = {
        m_giWidth,
        m_giHeight,
        SharcSlotMask(),
        std::clamp(m_config.cacheUpdateStride, 2u, 16u),
    };

    uint32_t flags = 0u;
    if (m_halfResActive) flags |= kGiFlagHalfRes;
    if (inputs.windRefitActive) flags |= kGiFlagWindRefitActive;
    if (m_config.enableSpatialVisRay) flags |= kGiFlagSpatialVisRay;
    if (offlineUseTermCache) flags |= kGiFlagOfflineTermCache;
    if (m_config.octEncodedGbufNormals) flags |= kGiFlagOctGbufNormal;
    if (m_pendingTemporalReset) flags |= kGiFlagResetTemporal;
    if (!m_airHistoryValid || m_pendingTemporalReset) flags |= kGiFlagResetAirHistory;
    if (!m_config.enableSpatialReuse) flags |= kGiFlagAiDenoiserInput;
    const uint32_t spp = std::clamp(m_config.interactiveSpp, 1u, 4u);
    flags |= (spp & kGiFlagSppMask) << kGiFlagSppShift;

    p.giFlags = {flags, spatialPassIdx, offlineBatchStart, offlineBatchCount};
    return p;
}

D3D12_GPU_VIRTUAL_ADDRESS RtGlobalIllum::UploadPassParams(uint32_t ringSlot, const RtGiPassParams& passParams) {
    RingUploadSlot& slot = m_ringSlots[ringSlot];
    const uint32_t idx = slot.nextPassCbIdx % kGiMaxPassCbsPerFrame;
    ++slot.nextPassCbIdx;
    const uint64_t offset = static_cast<uint64_t>(idx) * static_cast<uint64_t>(kPassCbStrideBytes);
    std::memcpy(slot.passCbMapped + offset, &passParams, sizeof(RtGiPassParams));
    return slot.passCbUpload->GetGPUVirtualAddress() + offset;
}

void RtGlobalIllum::ResolveCbAddresses(
    uint32_t ringSlot,
    const RtGiInputs& inputs,
    const RtGiPassParams& passParams,
    D3D12_GPU_VIRTUAL_ADDRESS& outFrameVa,
    D3D12_GPU_VIRTUAL_ADDRESS& outHdriVa,
    D3D12_GPU_VIRTUAL_ADDRESS& outPassVa) {
    RingUploadSlot& slot = m_ringSlots[ringSlot];
    if (inputs.frameCbGpuVa != 0) {
        outFrameVa = inputs.frameCbGpuVa;
    } else {
        std::memcpy(slot.frameCbMapped, &inputs.frame, sizeof(RtLightingFrameParams));
        outFrameVa = slot.frameCbUpload->GetGPUVirtualAddress();
    }
    if (inputs.hdriCbGpuVa != 0) {
        outHdriVa = inputs.hdriCbGpuVa;
    } else {
        std::memcpy(slot.hdriCbMapped, &inputs.hdri, sizeof(HdriLightingParams));
        outHdriVa = slot.hdriCbUpload->GetGPUVirtualAddress();
    }
    outPassVa = UploadPassParams(ringSlot, passParams);
}

void RtGlobalIllum::WriteSubSliceDescriptors(
    const RtGiInputs& inputs,
    uint32_t subSliceIndex,
    bool bindSharcSrvs,
    bool bindSharcUavs,
    int airSrvSet,
    int airUavSet,
    bool bindAirAtlasUav,
    int reservoirSrvSlot,
    int reservoirUavSlot,
    ID3D12Resource* rtgiOutUavRes,
    DXGI_FORMAT rtgiOutUavFmt) const {
    const uint32_t baseOffset = subSliceIndex * kGiDescriptorsPerSubSlice;
    const D3D12_CPU_DESCRIPTOR_HANDLE srvBase = OffsetCpu(inputs.slotDescCpuBase, baseOffset, m_descSize);
    const D3D12_CPU_DESCRIPTOR_HANDLE uavBase = OffsetCpu(inputs.slotDescCpuBase, baseOffset + kGiSrvTableCount, m_descSize);

    // SRV table: t1..t24 (offsets 0..23)
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 0u, m_descSize), inputs.instancesRes, inputs.instanceCount, sizeof(RayInstanceInfo));
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 1u, m_descSize), inputs.materialsRes, inputs.materialCount, sizeof(RayMaterial));
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 2u, m_descSize), inputs.blendMetasRes, inputs.blendMetaCount, sizeof(BlendMaterialMeta));
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 3u, m_descSize), inputs.matOverridesRes, inputs.matOverrideCount, sizeof(MaterialOverrideEntry));
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 4u, m_descSize), inputs.lightsRes, inputs.lightCount, sizeof(UnifiedLight));

    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 5u, m_descSize), inputs.envMapLightingRes, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16G16B16A16_FLOAT);
    WriteTypedBufferSrv(m_device.Get(), OffsetCpu(srvBase, 6u, m_descSize), inputs.envMarginalCdfRes, DXGI_FORMAT_R32_FLOAT, 4u);
    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 7u, m_descSize), inputs.envConditionalCdfRes, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32_FLOAT);
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 8u, m_descSize), inputs.envDiffuseSh9Res, 7u, sizeof(RtFloat4));

    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 9u, m_descSize), inputs.gbufDepthRes, inputs.gbufDepthSrvFormat, DXGI_FORMAT_R32_FLOAT);
    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 10u, m_descSize), inputs.gbufNormalRoughRes, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16G16B16A16_FLOAT);
    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 11u, m_descSize), inputs.gbufDiffuseAoRes, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16G16B16A16_FLOAT);
    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 12u, m_descSize), inputs.gbufMatMetaNgRes, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32_UINT);
    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 13u, m_descSize), inputs.gbufMotionVecRes, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16G16_FLOAT);

    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 14u, m_descSize), inputs.prevGbufDepthRes, inputs.gbufDepthSrvFormat, DXGI_FORMAT_R32_FLOAT);
    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 15u, m_descSize), inputs.prevGbufNormRoughRes, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16G16B16A16_FLOAT);
    WriteTex2DSrv(m_device.Get(), OffsetCpu(srvBase, 16u, m_descSize), inputs.prevGbufMatMetaRes, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32_UINT);

    // t18..t20: SHaRC SRVs (offsets 17..19)
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 17u, m_descSize), bindSharcSrvs ? m_sharcKeys.Get() : nullptr, m_sharcSlotCount, 8u);
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 18u, m_descSize), bindSharcSrvs ? m_sharcResolved.Get() : nullptr, m_sharcSlotCount, 8u);
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 19u, m_descSize), bindSharcSrvs ? m_sharcMeta.Get() : nullptr, m_sharcSlotCount, 4u);

    // t21..t23: Air Ambient L1 SH 3D SRVs (offsets 20..22)
    for (uint32_t c = 0u; c < 3u; ++c) {
        ID3D12Resource* airRes = (airSrvSet == 0 || airSrvSet == 1) ? m_airSh[airSrvSet][c].Get() : nullptr;
        WriteTex3DSrv(m_device.Get(), OffsetCpu(srvBase, 20u + c, m_descSize), airRes, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }

    // t24: ReSTIR GI Reservoir SRV (offset 23)
    const uint32_t giCount = m_giWidth * m_giHeight;
    ID3D12Resource* resSrv = (reservoirSrvSlot == 0 || reservoirSrvSlot == 1) ? m_reservoirs[reservoirSrvSlot].Get() : nullptr;
    WriteStructuredSrv(m_device.Get(), OffsetCpu(srvBase, 23u, m_descSize), resSrv, giCount, sizeof(RtGiReservoir));

    // UAV table: u0..u9 (offsets 0..9)
    WriteStructuredUav(m_device.Get(), OffsetCpu(uavBase, 0u, m_descSize), bindSharcUavs ? m_sharcKeys.Get() : nullptr, m_sharcSlotCount, 8u);
    WriteStructuredUav(m_device.Get(), OffsetCpu(uavBase, 1u, m_descSize), bindSharcUavs ? m_sharcAccum.Get() : nullptr, m_sharcSlotCount * 4u, 4u);
    WriteStructuredUav(m_device.Get(), OffsetCpu(uavBase, 2u, m_descSize), bindSharcUavs ? m_sharcResolved.Get() : nullptr, m_sharcSlotCount, 8u);
    WriteStructuredUav(m_device.Get(), OffsetCpu(uavBase, 3u, m_descSize), bindSharcUavs ? m_sharcMeta.Get() : nullptr, m_sharcSlotCount, 4u);

    for (uint32_t c = 0u; c < 3u; ++c) {
        ID3D12Resource* airUav = (airUavSet == 0 || airUavSet == 1) ? m_airSh[airUavSet][c].Get() : nullptr;
        WriteTex3DUav(m_device.Get(), OffsetCpu(uavBase, 4u + c, m_descSize), airUav, DXGI_FORMAT_R16G16B16A16_FLOAT, kAirAmbientDimZ);
    }

    WriteTex2DUav(m_device.Get(), OffsetCpu(uavBase, 7u, m_descSize), bindAirAtlasUav ? m_airAtlasPrivate.Get() : nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);

    ID3D12Resource* resUav = (reservoirUavSlot == 0 || reservoirUavSlot == 1) ? m_reservoirs[reservoirUavSlot].Get() : nullptr;
    WriteStructuredUav(m_device.Get(), OffsetCpu(uavBase, 8u, m_descSize), resUav, giCount, sizeof(RtGiReservoir));

    WriteTex2DUav(m_device.Get(), OffsetCpu(uavBase, 9u, m_descSize), rtgiOutUavRes, rtgiOutUavFmt);
}

void RtGlobalIllum::BindCommonRootAndTables(
    ID3D12GraphicsCommandList4* cmd,
    const RtGiInputs& inputs,
    D3D12_GPU_VIRTUAL_ADDRESS frameCbVa,
    D3D12_GPU_VIRTUAL_ADDRESS hdriCbVa,
    D3D12_GPU_VIRTUAL_ADDRESS passCbVa,
    uint32_t subSliceIndex) const {
    const uint32_t baseOffset = subSliceIndex * kGiDescriptorsPerSubSlice;
    const D3D12_GPU_DESCRIPTOR_HANDLE srvTable = OffsetGpu(inputs.slotDescGpuBase, baseOffset, m_descSize);
    const D3D12_GPU_DESCRIPTOR_HANDLE uavTable = OffsetGpu(inputs.slotDescGpuBase, baseOffset + kGiSrvTableCount, m_descSize);

    cmd->SetComputeRootConstantBufferView(0u, frameCbVa);
    cmd->SetComputeRootConstantBufferView(1u, hdriCbVa);
    cmd->SetComputeRootConstantBufferView(2u, passCbVa);
    cmd->SetComputeRootShaderResourceView(3u, inputs.tlasGpuVa);
    cmd->SetComputeRootDescriptorTable(4u, srvTable);
    cmd->SetComputeRootDescriptorTable(5u, uavTable);
    if (inputs.bindlessTexTable.ptr != 0) cmd->SetComputeRootDescriptorTable(6u, inputs.bindlessTexTable);
    if (inputs.bindlessVbTable.ptr != 0) cmd->SetComputeRootDescriptorTable(7u, inputs.bindlessVbTable);
    if (inputs.bindlessIbTable.ptr != 0) cmd->SetComputeRootDescriptorTable(8u, inputs.bindlessIbTable);
    if (inputs.bindlessTriMatTable.ptr != 0) cmd->SetComputeRootDescriptorTable(9u, inputs.bindlessTriMatTable);
}

// ============================================================================
// Core SHaRC + Mid-Air L1 SH Ambient Execution Sequence
// ============================================================================
bool RtGlobalIllum::RecordSharcAndAirPasses(
    ID3D12GraphicsCommandList4* cmd,
    uint32_t /*ringSlot*/,
    const RtGiInputs& inputs,
    bool runCacheClear,
    bool runAirAmbient,
    D3D12_GPU_VIRTUAL_ADDRESS frameVa,
    D3D12_GPU_VIRTUAL_ADDRESS hdriVa,
    D3D12_GPU_VIRTUAL_ADDRESS passVa) {
    // 1. Transition SHaRC keys/resolved/meta (and accum on first COMMON use) to UNORDERED_ACCESS
    if (m_sharcState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
        D3D12_RESOURCE_BARRIER b[4]{};
        UINT n = 0u;
        b[n++] = MakeTransition(m_sharcKeys.Get(), m_sharcState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        b[n++] = MakeTransition(m_sharcResolved.Get(), m_sharcState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        b[n++] = MakeTransition(m_sharcMeta.Get(), m_sharcState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (m_sharcState == D3D12_RESOURCE_STATE_COMMON) {
            b[n++] = MakeTransition(m_sharcAccum.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        cmd->ResourceBarrier(n, b);
        m_sharcState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }

    // Sub-slice 0: SHaRC Clear -> Update -> Resolve (all 4 SHaRC buffers strictly UAV; zero SRV aliasing)
    WriteSubSliceDescriptors(
        inputs, kSubSliceSharc,
        /*bindSharcSrvs*/ false, /*bindSharcUavs*/ true,
        /*airSrvSet*/ -1, /*airUavSet*/ -1, /*bindAirAtlasUav*/ false,
        /*reservoirSrvSlot*/ -1, /*reservoirUavSlot*/ -1,
        nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);

    BindCommonRootAndTables(cmd, inputs, frameVa, hdriVa, passVa, kSubSliceSharc);

    const uint32_t sharcGroups = DivRoundUp(m_sharcSlotCount, 256u);
    if (runCacheClear) {
        cmd->SetPipelineState(m_sharcClearPso.Get());
        cmd->Dispatch(sharcGroups, 1u, 1u);
        D3D12_RESOURCE_BARRIER uavB[4] = {
            MakeUavBarrier(m_sharcKeys.Get()),
            MakeUavBarrier(m_sharcAccum.Get()),
            MakeUavBarrier(m_sharcResolved.Get()),
            MakeUavBarrier(m_sharcMeta.Get()),
        };
        cmd->ResourceBarrier(4u, uavB);
    }

    // CacheUpdateCS: sparse screen stride (stride x stride tiles -> 8x8 threadgroups)
    const uint32_t stride = std::clamp(m_config.cacheUpdateStride, 2u, 16u);
    const uint32_t sparseW = DivRoundUp(m_width, stride);
    const uint32_t sparseH = DivRoundUp(m_height, stride);
    cmd->SetPipelineState(m_sharcUpdatePso.Get());
    cmd->Dispatch(DivRoundUp(sparseW, 8u), DivRoundUp(sparseH, 8u), 1u);

    {
        D3D12_RESOURCE_BARRIER uavB[2] = {
            MakeUavBarrier(m_sharcKeys.Get()),
            MakeUavBarrier(m_sharcAccum.Get()),
        };
        cmd->ResourceBarrier(2u, uavB);
    }

    // CacheResolveCS: atomic accumulation -> FP16 RGB + skyVis + 120-frame LRU
    cmd->SetPipelineState(m_sharcResolvePso.Get());
    cmd->Dispatch(sharcGroups, 1u, 1u);

    // Transition SHaRC keys/resolved/meta to NON_PIXEL_SHADER_RESOURCE for Air Ambient + ReSTIR/Offline + downstream consumers
    {
        D3D12_RESOURCE_BARRIER b[3] = {
            MakeTransition(m_sharcKeys.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            MakeTransition(m_sharcResolved.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            MakeTransition(m_sharcMeta.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmd->ResourceBarrier(3u, b);
        m_sharcState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }

    // 0.00 ms fast-path: skip mid-air L1 SH volume + 512x96 D3D11 atlas copy when Eevee / Fog-Off / no smoke/rain/debris
    if (!runAirAmbient) {
        m_airHistoryValid = false;
        return true;
    }

    // 2. AirAmbientUpdateCS: read finalized airSh[0] SRV, write raw airSh[1] UAV
    {
        std::vector<D3D12_RESOURCE_BARRIER> airBarriers;
        airBarriers.reserve(6u);
        if (m_airState[0] != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
            for (uint32_t c = 0u; c < 3u; ++c) {
                airBarriers.push_back(MakeTransition(m_airSh[0][c].Get(), m_airState[0], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            }
            m_airState[0] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        if (m_airState[1] != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            for (uint32_t c = 0u; c < 3u; ++c) {
                airBarriers.push_back(MakeTransition(m_airSh[1][c].Get(), m_airState[1], D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
            }
            m_airState[1] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        if (!airBarriers.empty()) {
            cmd->ResourceBarrier(static_cast<UINT>(airBarriers.size()), airBarriers.data());
        }
    }

    WriteSubSliceDescriptors(
        inputs, kSubSliceAirUpdate,
        /*bindSharcSrvs*/ true, /*bindSharcUavs*/ false,
        /*airSrvSet*/ 0, /*airUavSet*/ 1, /*bindAirAtlasUav*/ false,
        /*reservoirSrvSlot*/ -1, /*reservoirUavSlot*/ -1,
        nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);

    BindCommonRootAndTables(cmd, inputs, frameVa, hdriVa, passVa, kSubSliceAirUpdate);
    cmd->SetPipelineState(m_airUpdatePso.Get());
    cmd->Dispatch(DivRoundUp(kAirAmbientDimX, 4u), DivRoundUp(kAirAmbientDimY, 4u), DivRoundUp(kAirAmbientDimZ, 4u));

    // 3. AirAmbientFillAndPackCS: read raw airSh[1] SRV, write finalized airSh[0] UAV + airAtlasPrivate (512x96)
    {
        D3D12_RESOURCE_BARRIER b[7]{};
        UINT n = 0u;
        for (uint32_t c = 0u; c < 3u; ++c) {
            b[n++] = MakeTransition(m_airSh[1][c].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            b[n++] = MakeTransition(m_airSh[0][c].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        if (m_airAtlasPrivateState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            b[n++] = MakeTransition(m_airAtlasPrivate.Get(), m_airAtlasPrivateState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_airAtlasPrivateState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        cmd->ResourceBarrier(n, b);
        m_airState[1] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        m_airState[0] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }

    WriteSubSliceDescriptors(
        inputs, kSubSliceAirFillPack,
        /*bindSharcSrvs*/ true, /*bindSharcUavs*/ false,
        /*airSrvSet*/ 1, /*airUavSet*/ 0, /*bindAirAtlasUav*/ true,
        /*reservoirSrvSlot*/ -1, /*reservoirUavSlot*/ -1,
        nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);

    BindCommonRootAndTables(cmd, inputs, frameVa, hdriVa, passVa, kSubSliceAirFillPack);
    cmd->SetPipelineState(m_airFillAndPackPso.Get());
    cmd->Dispatch(DivRoundUp(kAirAmbientDimX, 4u), DivRoundUp(kAirAmbientDimY, 4u), DivRoundUp(kAirAmbientDimZ, 4u));

    // Finalize airSh[0] -> NON_PIXEL_SHADER_RESOURCE and copy private 512x96 atlas -> SHARED_NTHANDLE (COMMON)
    {
        D3D12_RESOURCE_BARRIER b[5]{};
        UINT n = 0u;
        for (uint32_t c = 0u; c < 3u; ++c) {
            b[n++] = MakeTransition(m_airSh[0][c].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (m_airAtlasSharedD3D12) {
            b[n++] = MakeTransition(m_airAtlasPrivate.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            b[n++] = MakeTransition(m_airAtlasSharedD3D12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            m_airAtlasPrivateState = D3D12_RESOURCE_STATE_COPY_SOURCE;
        }
        cmd->ResourceBarrier(n, b);
        m_airState[0] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }

    if (m_airAtlasSharedD3D12) {
        cmd->CopyResource(m_airAtlasSharedD3D12.Get(), m_airAtlasPrivate.Get());
        D3D12_RESOURCE_BARRIER endShared = MakeTransition(
            m_airAtlasSharedD3D12.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        cmd->ResourceBarrier(1u, &endShared);
    }

    m_airHistoryValid = true;
    return true;
}

// ============================================================================
// Sync A Interactive RTGI Dispatch
// ============================================================================
bool RtGlobalIllum::ExecuteSyncA(
    ID3D12GraphicsCommandList4* cmd,
    uint32_t ringSlot,
    const RtGiInputs& inputs,
    std::string* errorOut) {
    if (!m_initialized || !m_device) {
        SetError(errorOut, "RtGlobalIllum::ExecuteSyncA: not initialized.");
        return false;
    }
    if (cmd == nullptr || ringSlot >= RT_FRAME_RING_SLOTS) {
        SetError(errorOut, "RtGlobalIllum::ExecuteSyncA: invalid command list or ringSlot.");
        return false;
    }
    if (inputs.shaderVisibleHeap == nullptr || inputs.tlasGpuVa == 0 ||
        inputs.slotDescCpuBase.ptr == 0 || inputs.slotDescGpuBase.ptr == 0) {
        SetError(errorOut, "RtGlobalIllum::ExecuteSyncA: missing shader-visible heap, TLAS, or descriptor slice.");
        return false;
    }

    const uint32_t frameW = inputs.frame.renderDims.x;
    const uint32_t frameH = inputs.frame.renderDims.y;
    const uint32_t qualityMode = inputs.frame.modeAndFlags.x;
    if (m_width == 0u || m_height == 0u) {
        if (!EnsureResolution(frameW, frameH, qualityMode, m_config.halfResInteractive, errorOut)) {
            return false;
        }
    } else if (m_width != frameW || m_height != frameH) {
        SetError(errorOut, "RtGlobalIllum::ExecuteSyncA: renderDims mismatch; call EnsureResolution() after GPU drain.");
        return false;
    }

    if (m_qualityMode == RT_QUALITY_OFFLINE || qualityMode == RT_QUALITY_OFFLINE) {
        return ExecuteOfflineCacheWarmup(cmd, ringSlot, inputs, 1u, errorOut);
    }

    m_ringSlots[ringSlot].nextPassCbIdx = 0u;
    const uint32_t dirtyFlags = inputs.frame.modeAndFlags.z;
    const bool livePath = inputs.pathTraced && m_offlinePathTracePso != nullptr;
    if (!livePath && m_reservoirsStale) m_pendingTemporalReset = true;
    m_reservoirsStale = livePath;
    AdvanceDirtyRamp(dirtyFlags);
    UpdateAirOriginForCamera(
        {inputs.frame.cameraPosAndTime.x, inputs.frame.cameraPosAndTime.y, inputs.frame.cameraPosAndTime.z},
        ((dirtyFlags & RT_DIRTY_CAMERA_CUT) != 0u) || m_pendingTemporalReset);

    RtGiPassParams baseParams = BuildPassParams(
        inputs, 0u, 0u, livePath ? std::clamp(m_config.interactiveSpp, 1u, 4u) : 1u, livePath ? inputs.livePathBounces : 4u, true);
    if (livePath) baseParams.giFlags.x |= kGiFlagLivePath;
    m_lastSharcParams = baseParams.sharcParams;
    m_pendingTemporalReset = false;

    D3D12_GPU_VIRTUAL_ADDRESS frameVa = 0;
    D3D12_GPU_VIRTUAL_ADDRESS hdriVa = 0;
    D3D12_GPU_VIRTUAL_ADDRESS passVa = 0;
    ResolveCbAddresses(ringSlot, inputs, baseParams, frameVa, hdriVa, passVa);

    ID3D12DescriptorHeap* heaps[1] = {inputs.shaderVisibleHeap};
    cmd->SetDescriptorHeaps(1u, heaps);
    cmd->SetComputeRootSignature(m_rootSig.Get());

    const bool doClear = m_pendingCacheClear || inputs.forceCacheClear;
    m_pendingCacheClear = false;
    const bool runAir = m_config.enableAirAmbient && !inputs.skipAirAmbient;
    if (!RecordSharcAndAirPasses(cmd, ringSlot, inputs, doClear, runAir, frameVa, hdriVa, passVa)) {
        return false;
    }

    // 4a. Live path tracing: whole bounce paths straight into the same output the denoiser reads. The light
    //     cache above still updates, because reflections, glass and the end of long paths read it.
    if (livePath) {
        if (m_rtgiOutState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            D3D12_RESOURCE_BARRIER toUav = MakeTransition(m_rtgiOut.Get(), m_rtgiOutState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmd->ResourceBarrier(1u, &toUav);
        }
        WriteSubSliceDescriptors(
            inputs, kSubSliceResolveOff,
            /*bindSharcSrvs*/ true, /*bindSharcUavs*/ false,
            /*airSrvSet*/ 0, /*airUavSet*/ -1, /*bindAirAtlasUav*/ false,
            /*reservoirSrvSlot*/ -1, /*reservoirUavSlot*/ -1,
            m_rtgiOut.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
        BindCommonRootAndTables(cmd, inputs, frameVa, hdriVa, passVa, kSubSliceResolveOff);
        cmd->SetPipelineState(m_offlinePathTracePso.Get());
        cmd->Dispatch(DivRoundUp(m_width, 8u), DivRoundUp(m_height, 8u), 1u);
        D3D12_RESOURCE_BARRIER toSrv = MakeTransition(
            m_rtgiOut.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmd->ResourceBarrier(1u, &toSrv);
        m_rtgiOutState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        return true;
    }

    // 4. Interactive 2-Buffer Ping-Pong ReSTIR GI (#50):
    //    p = historySlot (frame N-1 post-temporal SRV), c = 1 - p (frame N UAV)
    const uint32_t p = m_reservoirHistorySlot & 1u;
    const uint32_t c = 1u - p;
    {
        std::vector<D3D12_RESOURCE_BARRIER> rb;
        rb.reserve(2u);
        if (m_reservoirState[p] != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
            rb.push_back(MakeTransition(m_reservoirs[p].Get(), m_reservoirState[p], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            m_reservoirState[p] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        if (m_reservoirState[c] != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            rb.push_back(MakeTransition(m_reservoirs[c].Get(), m_reservoirState[c], D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
            m_reservoirState[c] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        if (!rb.empty()) {
            cmd->ResourceBarrier(static_cast<UINT>(rb.size()), rb.data());
        }
    }

    // Sub-slice 3: RtgiInitialTraceCS + RtgiTemporalReuseCS (read prev p, write/RMW curr c)
    WriteSubSliceDescriptors(
        inputs, kSubSliceRestirInit,
        /*bindSharcSrvs*/ true, /*bindSharcUavs*/ false,
        /*airSrvSet*/ 0, /*airUavSet*/ -1, /*bindAirAtlasUav*/ false,
        /*reservoirSrvSlot*/ static_cast<int>(p), /*reservoirUavSlot*/ static_cast<int>(c),
        nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);

    BindCommonRootAndTables(cmd, inputs, frameVa, hdriVa, passVa, kSubSliceRestirInit);

    const uint32_t giGroupsX = DivRoundUp(m_giWidth, 8u);
    const uint32_t giGroupsY = DivRoundUp(m_giHeight, 8u);

    cmd->SetPipelineState(m_restirInitialPso.Get());
    cmd->Dispatch(giGroupsX, giGroupsY, 1u);

    // Transition clean reservoirs[c] -> SRV (skip BOTH Temporal & Spatial ReSTIR reuse when feeding
    // neural AI denoisers DLSS-RR / FSR-RR per NVIDIA DLSS-RR Guide §3.5: guarantees 100% spatiotemporally
    // independent 1x1 inputs with zero spatial blobs, zero double-temporal ghosting, and faster GPU time!).
    uint32_t resolvedReadSlot = c;
    if (m_config.enableSpatialReuse) {
        {
            D3D12_RESOURCE_BARRIER uavC = MakeUavBarrier(m_reservoirs[c].Get());
            cmd->ResourceBarrier(1u, &uavC);
        }

        cmd->SetPipelineState(m_restirTemporalPso.Get());
        cmd->Dispatch(giGroupsX, giGroupsY, 1u);

        D3D12_RESOURCE_BARRIER b[2] = {
            MakeTransition(m_reservoirs[c].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            MakeTransition(m_reservoirs[p].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        cmd->ResourceBarrier(2u, b);
        m_reservoirState[c] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        m_reservoirState[p] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

        // Sub-slice 4: RtgiSpatialReuseCS reads clean c, writes spatially reused p (N-1 history is dead)
        WriteSubSliceDescriptors(
            inputs, kSubSliceRestirSpat,
            /*bindSharcSrvs*/ true, /*bindSharcUavs*/ false,
            /*airSrvSet*/ 0, /*airUavSet*/ -1, /*bindAirAtlasUav*/ false,
            /*reservoirSrvSlot*/ static_cast<int>(c), /*reservoirUavSlot*/ static_cast<int>(p),
            nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);

        BindCommonRootAndTables(cmd, inputs, frameVa, hdriVa, passVa, kSubSliceRestirSpat);
        cmd->SetPipelineState(m_restirSpatialPso.Get());
        cmd->Dispatch(giGroupsX, giGroupsY, 1u);

        D3D12_RESOURCE_BARRIER spatDone = MakeTransition(
            m_reservoirs[p].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmd->ResourceBarrier(1u, &spatDone);
        m_reservoirState[p] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        resolvedReadSlot = p;
    } else {
        D3D12_RESOURCE_BARRIER cToSrv = MakeTransition(
            m_reservoirs[c].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmd->ResourceBarrier(1u, &cToSrv);
        m_reservoirState[c] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }

    // 5. RtgiResolveUpsampleCS -> full-res demodulated IN_DIFF_RADIANCE_HITDIST (RGBA16F)
    if (m_rtgiOutState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
        D3D12_RESOURCE_BARRIER outToUav = MakeTransition(m_rtgiOut.Get(), m_rtgiOutState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmd->ResourceBarrier(1u, &outToUav);
        m_rtgiOutState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }

    WriteSubSliceDescriptors(
        inputs, kSubSliceResolveOff,
        /*bindSharcSrvs*/ true, /*bindSharcUavs*/ false,
        /*airSrvSet*/ 0, /*airUavSet*/ -1, /*bindAirAtlasUav*/ false,
        /*reservoirSrvSlot*/ static_cast<int>(resolvedReadSlot), /*reservoirUavSlot*/ -1,
        m_rtgiOut.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);

    BindCommonRootAndTables(cmd, inputs, frameVa, hdriVa, passVa, kSubSliceResolveOff);
    cmd->SetPipelineState(m_restirResolvePso.Get());
    cmd->Dispatch(DivRoundUp(m_width, 8u), DivRoundUp(m_height, 8u), 1u);

    // Transition IN_DIFF_RADIANCE_HITDIST -> NON_PIXEL_SHADER_RESOURCE for NRD RELAX / RtSvgf
    {
        D3D12_RESOURCE_BARRIER outToSrv = MakeTransition(
            m_rtgiOut.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmd->ResourceBarrier(1u, &outToSrv);
        m_rtgiOutState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }

    // Flip history slot to clean uncorrelated post-temporal reservoirs[c]
    m_reservoirHistorySlot = c;
    return true;
}

// ============================================================================
// Offline Cinematic Cache Warmup & TDR-Safe Multi-SPP Path-Traced Batches
// ============================================================================
bool RtGlobalIllum::ExecuteOfflineCacheWarmup(
    ID3D12GraphicsCommandList4* cmd,
    uint32_t ringSlot,
    const RtGiInputs& inputs,
    uint32_t warmupPasses,
    std::string* errorOut) {
    if (!m_initialized || !m_device) {
        SetError(errorOut, "RtGlobalIllum::ExecuteOfflineCacheWarmup: not initialized.");
        return false;
    }
    if (cmd == nullptr || ringSlot >= RT_FRAME_RING_SLOTS) {
        SetError(errorOut, "RtGlobalIllum::ExecuteOfflineCacheWarmup: invalid command list or ringSlot.");
        return false;
    }
    if (inputs.shaderVisibleHeap == nullptr || inputs.tlasGpuVa == 0 ||
        inputs.slotDescCpuBase.ptr == 0 || inputs.slotDescGpuBase.ptr == 0) {
        SetError(errorOut, "RtGlobalIllum::ExecuteOfflineCacheWarmup: missing shader-visible heap, TLAS, or descriptor slice.");
        return false;
    }

    const uint32_t frameW = inputs.frame.renderDims.x;
    const uint32_t frameH = inputs.frame.renderDims.y;
    if (m_width == 0u || m_height == 0u) {
        if (!EnsureResolution(frameW, frameH, RT_QUALITY_OFFLINE, false, errorOut)) {
            return false;
        }
    }

    m_ringSlots[ringSlot].nextPassCbIdx = 0u;
    const uint32_t dirtyFlags = inputs.frame.modeAndFlags.z;
    AdvanceDirtyRamp(dirtyFlags);
    UpdateAirOriginForCamera(
        {inputs.frame.cameraPosAndTime.x, inputs.frame.cameraPosAndTime.y, inputs.frame.cameraPosAndTime.z},
        ((dirtyFlags & RT_DIRTY_CAMERA_CUT) != 0u) || m_pendingTemporalReset);

    const RtGiPassParams baseParams = BuildPassParams(inputs, 0u, 0u, 1u, 6u, true);
    m_lastSharcParams = baseParams.sharcParams;
    m_pendingTemporalReset = false;

    D3D12_GPU_VIRTUAL_ADDRESS frameVa = 0;
    D3D12_GPU_VIRTUAL_ADDRESS hdriVa = 0;
    D3D12_GPU_VIRTUAL_ADDRESS passVa = 0;
    ResolveCbAddresses(ringSlot, inputs, baseParams, frameVa, hdriVa, passVa);

    ID3D12DescriptorHeap* heaps[1] = {inputs.shaderVisibleHeap};
    cmd->SetDescriptorHeaps(1u, heaps);
    cmd->SetComputeRootSignature(m_rootSig.Get());

    const uint32_t passes = std::clamp(warmupPasses, 1u, 4u);
    const bool runAir = m_config.enableAirAmbient && !inputs.skipAirAmbient;
    for (uint32_t p = 0u; p < passes; ++p) {
        const bool doClear = (p == 0u) && (m_pendingCacheClear || inputs.forceCacheClear);
        if (doClear) {
            m_pendingCacheClear = false;
        }
        if (!RecordSharcAndAirPasses(cmd, ringSlot, inputs, doClear, runAir, frameVa, hdriVa, passVa)) {
            return false;
        }
    }
    return true;
}

bool RtGlobalIllum::ExecuteOfflineBatch(
    ID3D12GraphicsCommandList4* cmd,
    uint32_t ringSlot,
    const RtGiInputs& inputs,
    const RtGiOfflineBatch& batch,
    std::string* errorOut) {
    if (!m_initialized || !m_device) {
        SetError(errorOut, "RtGlobalIllum::ExecuteOfflineBatch: not initialized.");
        return false;
    }
    if (!m_offlinePathTracePso) {
        SetError(errorOut, "RtGlobalIllum::ExecuteOfflineBatch: RtgiOfflinePathTraceCS PSO not loaded.");
        return false;
    }
    if (cmd == nullptr || ringSlot >= RT_FRAME_RING_SLOTS) {
        SetError(errorOut, "RtGlobalIllum::ExecuteOfflineBatch: invalid command list or ringSlot.");
        return false;
    }
    if (inputs.shaderVisibleHeap == nullptr || inputs.tlasGpuVa == 0 ||
        inputs.slotDescCpuBase.ptr == 0 || inputs.slotDescGpuBase.ptr == 0) {
        SetError(errorOut, "RtGlobalIllum::ExecuteOfflineBatch: missing shader-visible heap, TLAS, or descriptor slice.");
        return false;
    }

    const uint32_t frameW = inputs.frame.renderDims.x;
    const uint32_t frameH = inputs.frame.renderDims.y;
    if (m_width == 0u || m_height == 0u) {
        if (!EnsureResolution(frameW, frameH, RT_QUALITY_OFFLINE, false, errorOut)) {
            return false;
        }
    }

    ID3D12Resource* outRes = batch.overrideOutputUav != nullptr ? batch.overrideOutputUav : m_offlineAccum.Get();
    if (outRes == nullptr) {
        SetError(errorOut, "RtGlobalIllum::ExecuteOfflineBatch: no RGBA32F accumulation target (call EnsureResolution with RT_QUALITY_OFFLINE or set overrideOutputUav).");
        return false;
    }

    // Ensure SHaRC & Air Ambient are readable as SRVs
    {
        std::vector<D3D12_RESOURCE_BARRIER> preB;
        preB.reserve(7u);
        if (m_sharcState != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
            preB.push_back(MakeTransition(m_sharcKeys.Get(), m_sharcState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            preB.push_back(MakeTransition(m_sharcResolved.Get(), m_sharcState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            preB.push_back(MakeTransition(m_sharcMeta.Get(), m_sharcState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            m_sharcState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        if (m_airState[0] != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
            for (uint32_t c = 0u; c < 3u; ++c) {
                preB.push_back(MakeTransition(m_airSh[0][c].Get(), m_airState[0], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            }
            m_airState[0] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        if (batch.overrideOutputUav != nullptr) {
            if (batch.overrideOutputStateBefore != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                preB.push_back(MakeTransition(outRes, batch.overrideOutputStateBefore, D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
            }
        } else if (m_offlineAccumState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            preB.push_back(MakeTransition(outRes, m_offlineAccumState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
            m_offlineAccumState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        if (!preB.empty()) {
            cmd->ResourceBarrier(static_cast<UINT>(preB.size()), preB.data());
        }
    }

    const uint32_t safeBatchCount = std::max(1u, batch.batchCount);
    const RtGiPassParams passParams = BuildPassParams(
        inputs, 0u, batch.batchStart, safeBatchCount, batch.maxBounces, batch.useTerminalSharc);

    D3D12_GPU_VIRTUAL_ADDRESS frameVa = 0;
    D3D12_GPU_VIRTUAL_ADDRESS hdriVa = 0;
    D3D12_GPU_VIRTUAL_ADDRESS passVa = 0;
    ResolveCbAddresses(ringSlot, inputs, passParams, frameVa, hdriVa, passVa);

    ID3D12DescriptorHeap* heaps[1] = {inputs.shaderVisibleHeap};
    cmd->SetDescriptorHeaps(1u, heaps);
    cmd->SetComputeRootSignature(m_rootSig.Get());

    const DXGI_FORMAT outFmt = outRes->GetDesc().Format != DXGI_FORMAT_UNKNOWN
        ? outRes->GetDesc().Format
        : DXGI_FORMAT_R32G32B32A32_FLOAT;

    WriteSubSliceDescriptors(
        inputs, kSubSliceResolveOff,
        /*bindSharcSrvs*/ true, /*bindSharcUavs*/ false,
        /*airSrvSet*/ 0, /*airUavSet*/ -1, /*bindAirAtlasUav*/ false,
        /*reservoirSrvSlot*/ -1, /*reservoirUavSlot*/ -1,
        outRes, outFmt);

    BindCommonRootAndTables(cmd, inputs, frameVa, hdriVa, passVa, kSubSliceResolveOff);
    cmd->SetPipelineState(m_offlinePathTracePso.Get());
    cmd->Dispatch(DivRoundUp(frameW, 8u), DivRoundUp(frameH, 8u), 1u);

    if (batch.overrideOutputUav != nullptr) {
        if (batch.overrideOutputStateAfter != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            D3D12_RESOURCE_BARRIER postB = MakeTransition(outRes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, batch.overrideOutputStateAfter);
            cmd->ResourceBarrier(1u, &postB);
        } else {
            D3D12_RESOURCE_BARRIER uavB = MakeUavBarrier(outRes);
            cmd->ResourceBarrier(1u, &uavB);
        }
    } else {
        D3D12_RESOURCE_BARRIER uavB = MakeUavBarrier(outRes);
        cmd->ResourceBarrier(1u, &uavB);
    }
    return true;
}

} // namespace Filmmaker::RtLighting
