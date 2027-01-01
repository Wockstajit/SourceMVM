#define NOMINMAX
#include "RtDenoiser.h"

#include <algorithm>
#include <cstring>

namespace Filmmaker::RtLighting {
using Microsoft::WRL::ComPtr;

namespace {

D3D12_RESOURCE_BARRIER TransitionBarrier(ID3D12Resource* res,
                                         D3D12_RESOURCE_STATES before,
                                         D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

D3D12_RESOURCE_BARRIER UavBarrier(ID3D12Resource* res) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    return b;
}

uint64_t AlignUp64(uint64_t v, uint64_t a) {
    return (v + a - 1ull) & ~(a - 1ull);
}

uint32_t BytesPerPixel(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_UNORM: return 1u;
    case DXGI_FORMAT_R16_FLOAT: return 2u;
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM: return 4u;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8u;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16u;
    default: return 4u;
    }
}

} // namespace

// ============================================================================
// RtDenoiserSystem::Impl
// ============================================================================
struct RtDenoiserSystem::Impl {
    // Descriptor table per dispatch:
    //   [0..16]  SRV table t0..t16 (17 SRVs)
    //   [17..20] UAV table u0..u3  (4 UAVs)
    // Max dispatches per frame: 1 pack + 1 shadowT + 3 shadowA + 1 diffT + 3 diffA +
    //                           1 specT + 3 specA + 1 comp + 4 offline = 18 -> reserve 24.
    static constexpr uint32_t kSrvsPerDispatch           = 17u;
    static constexpr uint32_t kUavsPerDispatch           = 4u;
    static constexpr uint32_t kDescsPerDispatch          = kSrvsPerDispatch + kUavsPerDispatch; // 21
    static constexpr uint32_t kPrivateDispatchesPerFrame = 48u;

    ComPtr<ID3D12Device5>       device;
    ComPtr<ID3D12RootSignature> rootSig;

    ComPtr<ID3D12PipelineState> packNormalPso;
    ComPtr<ID3D12PipelineState> shadowTempPso;
    ComPtr<ID3D12PipelineState> shadowAtrousPso;
    ComPtr<ID3D12PipelineState> diffTempPso;
    ComPtr<ID3D12PipelineState> specTempPso;
    ComPtr<ID3D12PipelineState> atrousPso;
    ComPtr<ID3D12PipelineState> compositePso;
    ComPtr<ID3D12PipelineState> offlineAccumPso;
    ComPtr<ID3D12PipelineState> shutterAccumPso;
    ComPtr<ID3D12PipelineState> shutterResolvePso;

    ComPtr<ID3D12DescriptorHeap> privateDescHeap;
    ID3D12DescriptorHeap*        activeDescHeap = nullptr; // external unified heap or private fallback
    uint32_t                     descBaseIndex = 0u;
    uint32_t                     dispatchesPerFrame = kPrivateDispatchesPerFrame;
    uint32_t                     descsPerFrame = kPrivateDispatchesPerFrame * kDescsPerDispatch;
    uint32_t                     descInc = 0u;
    bool                         usingExternalHeap = false;
    uint32_t                     dispatchCursor[RT_FRAME_RING_SLOTS]{};

    // Persistent temporal history targets (committed)
    ComPtr<ID3D12Resource> shadowHist[2];       // RGBA16F (vis, penumbraPx, hitDist, valid)
    ComPtr<ID3D12Resource> shadowMoments[2];    // RGBA16F (m1, m2, histLen, var)
    ComPtr<ID3D12Resource> shadowTransHist[2];  // RGBA8_UNORM stained-glass translucency
    ComPtr<ID3D12Resource> diffHist[2];         // RGBA16F
    ComPtr<ID3D12Resource> diffMoments[2];      // RGBA16F
    ComPtr<ID3D12Resource> specHist[2];         // RGBA16F
    ComPtr<ID3D12Resource> specMoments[2];      // RGBA16F
    ComPtr<ID3D12Resource> lampHist[2];         // RGBA16F lamp highlights, made on the first SVGF frame that needs them
    ComPtr<ID3D12Resource> lampMoments[2];      // RGBA16F
    ComPtr<ID3D12Resource> lampOut;             // RGBA16F cleaned highlights for the composite

    // Previous-frame geometric/material guides
    ComPtr<ID3D12Resource> prevViewZ;           // R32_FLOAT
    ComPtr<ID3D12Resource> prevBaseNormRough;   // R10G10B10A2_UNORM
    ComPtr<ID3D12Resource> prevSpecNormRough;   // R10G10B10A2_UNORM
    ComPtr<ID3D12Resource> prevDomainMask;      // R8_UINT
    ComPtr<ID3D12Resource> prevMatMeta;         // R32_UINT (RT_MatMeta_Ng for Ng-guided temporal validation)

    // Transient A-Trous ping-pong targets aliased on a single ID3D12Heap (CreatePlacedResource)
    ComPtr<ID3D12Heap>     transientHeap;
    ComPtr<ID3D12Resource> atrousTempColor[2];  // RGBA16F
    ComPtr<ID3D12Resource> atrousTempMom[2];    // RGBA16F
    ComPtr<ID3D12Resource> atrousTempTrans[2];  // RGBA8_UNORM

    // Demand-allocated Phase 6 offline accumulators (0 MiB in realtime!)
    ComPtr<ID3D12Resource> sppAccumHdr;         // RGBA32F (.rgb = mean, .a = sampleCount)
    ComPtr<ID3D12Resource> sppVarHdr;           // RG32F   (.r = weighted Welford M2_rgb, .g = sumW2)
    ComPtr<ID3D12Resource> shutterAccumHdr;     // RGBA32F
    uint32_t               offlineWidth = 0u;
    uint32_t               offlineHeight = 0u;

    // 1x1 dummy resources so unused descriptor slots are always valid on all drivers
    ComPtr<ID3D12Resource> dummyTexFloat;       // 1x1 RGBA16F
    ComPtr<ID3D12Resource> dummyTexR32F;        // 1x1 R32_FLOAT (viewZ / prevViewZ)
    ComPtr<ID3D12Resource> dummyTexUint;        // 1x1 R32_UINT
    ComPtr<ID3D12Resource> dummyTexUav;         // 1x1 RGBA16F UAV
    ComPtr<ID3D12Resource> dummyTexUavR16F;     // 1x1 R16_FLOAT UAV (non-final shadow u2)

    std::unique_ptr<IRtNrdAdapter> nrdAdapter;
    RtDenoiserConfig               config{};
    RtDenoiserStats                stats{};

    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t historySlot = 0u; // index written this frame; (1 - historySlot) is previous
    uint32_t idleFrames = 0u;
    bool     historyValid = false;
    bool     specHistoryValid = false;
    bool     lampHistoryValid = false;
    bool     initialized = false;

    D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle(uint32_t localIdx) const {
        D3D12_CPU_DESCRIPTOR_HANDLE h = activeDescHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(descBaseIndex + localIdx) * descInc;
        return h;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE GpuHandle(uint32_t localIdx) const {
        D3D12_GPU_DESCRIPTOR_HANDLE h = activeDescHeap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64(descBaseIndex + localIdx) * descInc;
        return h;
    }

    void PopulateDummyDescriptors(bool preserveActiveSlots = false) {
        if (!activeDescHeap || !device || !dummyTexFloat || !dummyTexR32F ||
            !dummyTexUint || !dummyTexUav || !dummyTexUavR16F)
            return;
        for (uint32_t r = 0u; r < RT_FRAME_RING_SLOTS; ++r) {
            const uint32_t startSlot = preserveActiveSlots ? (std::min)(dispatchCursor[r], dispatchesPerFrame) : 0u;
            if (!preserveActiveSlots)
                dispatchCursor[r] = 0u;
            for (uint32_t d = startSlot; d < dispatchesPerFrame; ++d) {
                const uint32_t base = r * descsPerFrame + d * kDescsPerDispatch;
                for (uint32_t t = 0u; t < kSrvsPerDispatch; ++t) {
                    if (t == 0u || t == 1u)
                        WriteSrv2D(base + t, dummyTexR32F.Get(), DXGI_FORMAT_R32_FLOAT);
                    else if (t == 5u || t == 6u || t == 7u)
                        WriteSrv2D(base + t, dummyTexUint.Get(), DXGI_FORMAT_R32_UINT);
                    else
                        WriteSrv2D(base + t, dummyTexFloat.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
                }
                for (uint32_t u = 0u; u < kUavsPerDispatch; ++u) {
                    const bool isScalar = (u == 2u);
                    WriteUav2D(base + kSrvsPerDispatch + u,
                               isScalar ? dummyTexUavR16F.Get() : dummyTexUav.Get(),
                               isScalar ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT);
                }
            }
        }
    }

    ComPtr<ID3D12Resource> CreateTex2D(uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                                       D3D12_RESOURCE_STATES initState,
                                       D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = (std::max)(w, 1u);
        rd.Height = (std::max)(h, 1u);
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = fmt;
        rd.SampleDesc.Count = 1;
        rd.Flags = flags;
        ComPtr<ID3D12Resource> res;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                   initState, nullptr, IID_PPV_ARGS(&res))))
            return nullptr;
        return res;
    }

    void ReleaseResolutionTargets(bool preserveActiveSlots = false) {
        const bool hadTargets = (width > 0u || height > 0u || transientHeap != nullptr || diffHist[0] != nullptr);
        for (int k = 0; k < 2; ++k) {
            shadowHist[k].Reset();
            shadowMoments[k].Reset();
            shadowTransHist[k].Reset();
            diffHist[k].Reset();
            diffMoments[k].Reset();
            specHist[k].Reset();
            specMoments[k].Reset();
            lampHist[k].Reset();
            lampMoments[k].Reset();
            atrousTempColor[k].Reset();
            atrousTempMom[k].Reset();
            atrousTempTrans[k].Reset();
        }
        prevViewZ.Reset();
        prevBaseNormRough.Reset();
        prevSpecNormRough.Reset();
        prevDomainMask.Reset();
        prevMatMeta.Reset();
        transientHeap.Reset();
        lampOut.Reset();
        width = height = 0u;
        historyValid = false;
        specHistoryValid = false;
        lampHistoryValid = false;
        stats.width = stats.height = 0u;
        stats.vramBytesRealtime = 0u;
        stats.historyValid = false;
        // Re-populate unused descriptors so no stale table slot references freed pre-resize textures,
        // without clobbering dispatches already recorded earlier on the current command list
        // (e.g. RecordPackNrdNormalRoughness recorded right before RecordDenoise on Frame 0!).
        if (hadTargets || !preserveActiveSlots)
            PopulateDummyDescriptors(preserveActiveSlots);
    }

    void ReleaseOfflineTargets(bool preserveActiveSlots = false) {
        const bool hadTargets = (offlineWidth > 0u || offlineHeight > 0u || sppAccumHdr != nullptr || sppVarHdr != nullptr);
        sppAccumHdr.Reset();
        sppVarHdr.Reset();
        shutterAccumHdr.Reset();
        offlineWidth = offlineHeight = 0u;
        stats.vramBytesOffline = 0u;
        stats.progressiveSampleCount = 0u;
        if (hadTargets || !preserveActiveSlots)
            PopulateDummyDescriptors(preserveActiveSlots);
    }

    bool EnsureOfflineTargets(uint32_t w, uint32_t h) {
        if (sppAccumHdr && sppVarHdr && shutterAccumHdr && offlineWidth == w && offlineHeight == h)
            return true;
        ReleaseOfflineTargets(true);
        sppAccumHdr     = CreateTex2D(w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        sppVarHdr       = CreateTex2D(w, h, DXGI_FORMAT_R32G32_FLOAT,       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        shutterAccumHdr = CreateTex2D(w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (!sppAccumHdr || !sppVarHdr || !shutterAccumHdr) {
            ReleaseOfflineTargets(true);
            return false;
        }
        offlineWidth = w;
        offlineHeight = h;
        stats.vramBytesOffline = uint64_t(w) * uint64_t(h) * (16ull + 8ull + 16ull);
        return true;
    }

    void WriteSrv2D(uint32_t descIdx, ID3D12Resource* res, DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN) const {
        ID3D12Resource* target = res ? res : dummyTexFloat.Get();
        D3D12_RESOURCE_DESC rd = target->GetDesc();
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = (fmt != DXGI_FORMAT_UNKNOWN) ? fmt : rd.Format;
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(target, &sd, CpuHandle(descIdx));
    }

    void WriteUav2D(uint32_t descIdx, ID3D12Resource* res, DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN) const {
        ID3D12Resource* target = res ? res : dummyTexUav.Get();
        D3D12_RESOURCE_DESC rd = target->GetDesc();
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = (fmt != DXGI_FORMAT_UNKNOWN) ? fmt : rd.Format;
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(target, nullptr, &ud, CpuHandle(descIdx));
    }

    uint32_t AllocDispatchTable(uint32_t ringIdx) {
        const uint32_t local = dispatchCursor[ringIdx]++;
        const uint32_t clamped = local % (std::max)(dispatchesPerFrame, 1u);
        return ringIdx * descsPerFrame + clamped * kDescsPerDispatch;
    }

    void BindCommonGuides(uint32_t tableBase,
                          ID3D12Resource* viewZ,
                          ID3D12Resource* prevZ,
                          ID3D12Resource* normRough,
                          ID3D12Resource* prevNormRough,
                          ID3D12Resource* mv,
                          ID3D12Resource* matMeta,
                          ID3D12Resource* domMask,
                          ID3D12Resource* prevDomMask) const {
        WriteSrv2D(tableBase + 0u, viewZ ? viewZ : dummyTexR32F.Get(), DXGI_FORMAT_R32_FLOAT);
        WriteSrv2D(tableBase + 1u, prevZ ? prevZ : dummyTexR32F.Get(), DXGI_FORMAT_R32_FLOAT);
        WriteSrv2D(tableBase + 2u, normRough, DXGI_FORMAT_R10G10B10A2_UNORM);
        WriteSrv2D(tableBase + 3u, prevNormRough, DXGI_FORMAT_R10G10B10A2_UNORM);
        // Use DXGI_FORMAT_UNKNOWN so both RtGBuffer's RG16F and IN_MV's RGBA16F bind cleanly.
        WriteSrv2D(tableBase + 4u, mv, DXGI_FORMAT_UNKNOWN);
        WriteSrv2D(tableBase + 5u, matMeta ? matMeta : dummyTexUint.Get(), DXGI_FORMAT_R32_UINT);
        WriteSrv2D(tableBase + 6u, domMask ? domMask : dummyTexUint.Get(),
                   domMask ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R32_UINT);
        WriteSrv2D(tableBase + 7u, prevDomMask ? prevDomMask : dummyTexUint.Get(),
                   prevDomMask ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R32_UINT);
    }
};

RtDenoiserSystem::RtDenoiserSystem() : m_impl(std::make_unique<Impl>()) {}
RtDenoiserSystem::~RtDenoiserSystem() { Shutdown(); }

bool RtDenoiserSystem::Initialize(ID3D12Device5* device,
                                  const RtDenoiserShaders& shaders,
                                  std::string& outError,
                                  const RtDenoiserDescriptorSlice* externalDescSlice) {
    Shutdown();
    outError.clear();
    if (!device) {
        outError = "RtDenoiserSystem::Initialize: null ID3D12Device5";
        return false;
    }
    if (!shaders.packNrdNormalRoughnessCs.data || !shaders.shadowTemporalCs.data ||
        !shaders.shadowAtrousCs.data || !shaders.diffuseTemporalCs.data ||
        !shaders.specularTemporalCs.data || !shaders.atrousCs.data ||
        !shaders.compositeHdrCs.data) {
        outError = "RtDenoiserSystem::Initialize: missing required SVGF shader bytecode";
        return false;
    }

    auto& s = *m_impl;
    s.device = device;

    // Unified compute root signature shared by RtSvgf.hlsl and RtOfflineAccum.hlsl:
    //   [0] Root CBV b0 (RtLightingFrameParams)
    //   [1] 32-bit Root Constants b1 (12 DWORDs = 48 B: SvgfPassCB or OfflineAccumCB)
    //   [2] SRV Descriptor Table: t0..t16 (space0) + t0 (space1, aliased at offset 16 for prevMatMeta UINT) -> 17 slots total
    //   [3] UAV Descriptor Table u0..u3  (4 UAVs)
    {
        D3D12_DESCRIPTOR_RANGE srvRanges[2]{};
        srvRanges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRanges[0].NumDescriptors = Impl::kSrvsPerDispatch;
        srvRanges[0].BaseShaderRegister = 0;
        srvRanges[0].RegisterSpace = 0;
        srvRanges[0].OffsetInDescriptorsFromTableStart = 0;

        // Alias t0 (space1) onto slot 16 (shared with shadow-only t16 historyTranslucency)
        // so Diffuse/Specular temporal passes read Texture2D<uint> prevMatMeta with 0 extra heap slots!
        srvRanges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRanges[1].NumDescriptors = 1;
        srvRanges[1].BaseShaderRegister = 0;
        srvRanges[1].RegisterSpace = 1;
        srvRanges[1].OffsetInDescriptorsFromTableStart = 16;

        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = Impl::kUavsPerDispatch;
        uavRange.BaseShaderRegister = 0;

        D3D12_ROOT_PARAMETER params[4]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[1].Constants.ShaderRegister = 1;
        params[1].Constants.Num32BitValues = sizeof(SvgfPassCB) / 4u;

        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 2;
        params[2].DescriptorTable.pDescriptorRanges = srvRanges;

        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable.NumDescriptorRanges = 1;
        params[3].DescriptorTable.pDescriptorRanges = &uavRange;

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 4;
        rsDesc.pParameters = params;

        ComPtr<ID3DBlob> sig, err;
        if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) ||
            FAILED(device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(),
                                               IID_PPV_ARGS(&s.rootSig)))) {
            outError = "RtDenoiserSystem: failed to create root signature";
            Shutdown();
            return false;
        }
    }

    auto makePso = [&](const RtDenoiserBytecodeSpan& span, ComPtr<ID3D12PipelineState>& out) -> bool {
        if (!span.data || span.size == 0) return true; // optional offline shader
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = s.rootSig.Get();
        pd.CS = {span.data, span.size};
        return SUCCEEDED(device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&out)));
    };

    if (!makePso(shaders.packNrdNormalRoughnessCs, s.packNormalPso) ||
        !makePso(shaders.shadowTemporalCs,         s.shadowTempPso) ||
        !makePso(shaders.shadowAtrousCs,           s.shadowAtrousPso) ||
        !makePso(shaders.diffuseTemporalCs,        s.diffTempPso) ||
        !makePso(shaders.specularTemporalCs,       s.specTempPso) ||
        !makePso(shaders.atrousCs,                 s.atrousPso) ||
        !makePso(shaders.compositeHdrCs,           s.compositePso) ||
        !makePso(shaders.offlineAccumChunkCs,      s.offlineAccumPso) ||
        !makePso(shaders.shutterAccumSubframeCs,   s.shutterAccumPso) ||
        !makePso(shaders.shutterResolveCs,         s.shutterResolvePso)) {
        outError = "RtDenoiserSystem: failed to create compute PSOs";
        Shutdown();
        return false;
    }

    if (externalDescSlice && externalDescSlice->heap) {
        const uint32_t minRequired = RT_FRAME_RING_SLOTS * Impl::kDescsPerDispatch;
        if (externalDescSlice->capacity < minRequired) {
            outError = "RtDenoiserSystem: externalDescSlice capacity too small";
            Shutdown();
            return false;
        }
        s.activeDescHeap     = externalDescSlice->heap;
        s.descBaseIndex      = externalDescSlice->baseIndex;
        s.dispatchesPerFrame = externalDescSlice->capacity / (RT_FRAME_RING_SLOTS * Impl::kDescsPerDispatch);
        s.descsPerFrame      = s.dispatchesPerFrame * Impl::kDescsPerDispatch;
        s.descInc            = externalDescSlice->descriptorSize
            ? externalDescSlice->descriptorSize
            : device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        s.usingExternalHeap  = true;
    } else {
        s.dispatchesPerFrame = Impl::kPrivateDispatchesPerFrame;
        s.descsPerFrame      = s.dispatchesPerFrame * Impl::kDescsPerDispatch;
        s.descBaseIndex      = 0u;
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = RT_FRAME_RING_SLOTS * s.descsPerFrame;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s.privateDescHeap)))) {
            outError = "RtDenoiserSystem: failed to create descriptor heap";
            Shutdown();
            return false;
        }
        s.activeDescHeap    = s.privateDescHeap.Get();
        s.descInc           = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        s.usingExternalHeap = false;
    }

    s.dummyTexFloat   = s.CreateTex2D(1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                      D3D12_RESOURCE_FLAG_NONE);
    s.dummyTexR32F    = s.CreateTex2D(1, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                      D3D12_RESOURCE_FLAG_NONE);
    s.dummyTexUint    = s.CreateTex2D(1, 1, DXGI_FORMAT_R32_UINT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                      D3D12_RESOURCE_FLAG_NONE);
    s.dummyTexUav     = s.CreateTex2D(1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    s.dummyTexUavR16F = s.CreateTex2D(1, 1, DXGI_FORMAT_R16_FLOAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (!s.dummyTexFloat || !s.dummyTexR32F || !s.dummyTexUint || !s.dummyTexUav || !s.dummyTexUavR16F) {
        outError = "RtDenoiserSystem: failed to create dummy fallback textures";
        Shutdown();
        return false;
    }

    // Pre-populate every descriptor slot across all frame rings with valid typed dummy views
    // so unbound optional slots (t11..t16, u1..u3) never contain uninitialized descriptors.
    s.PopulateDummyDescriptors();

    if (s.nrdAdapter) {
        std::string nrdErr;
        if (!s.nrdAdapter->Initialize(device, nrdErr)) {
            s.nrdAdapter.reset(); // graceful fallback to SvgfBuiltin
        }
    }

    s.initialized = true;
    return true;
}

bool RtDenoiserSystem::EnsureResolution(uint32_t width, uint32_t height, std::string& outError) {
    outError.clear();
    auto& s = *m_impl;
    if (!s.initialized || width == 0u || height == 0u) {
        outError = "RtDenoiserSystem::EnsureResolution: invalid state or dimensions";
        return false;
    }
    if (s.width == width && s.height == height && s.diffHist[0] && s.transientHeap)
        return true;

    s.ReleaseResolutionTargets(true);

    uint64_t totalVram = 0u;
    auto allocHist = [&](ComPtr<ID3D12Resource>& dst, DXGI_FORMAT fmt) -> bool {
        dst = s.CreateTex2D(width, height, fmt, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (!dst) return false;
        totalVram += uint64_t(width) * uint64_t(height) * BytesPerPixel(fmt);
        return true;
    };

    for (int k = 0; k < 2; ++k) {
        if (!allocHist(s.shadowHist[k],      DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !allocHist(s.shadowMoments[k],   DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !allocHist(s.shadowTransHist[k], DXGI_FORMAT_R8G8B8A8_UNORM) ||
            !allocHist(s.diffHist[k],        DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !allocHist(s.diffMoments[k],     DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !allocHist(s.specHist[k],        DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !allocHist(s.specMoments[k],     DXGI_FORMAT_R16G16B16A16_FLOAT)) {
            s.ReleaseResolutionTargets();
            outError = "RtDenoiserSystem: failed to allocate SVGF history textures";
            return false;
        }
    }

    if (!allocHist(s.prevViewZ,         DXGI_FORMAT_R32_FLOAT) ||
        !allocHist(s.prevBaseNormRough, DXGI_FORMAT_R10G10B10A2_UNORM) ||
        !allocHist(s.prevSpecNormRough, DXGI_FORMAT_R10G10B10A2_UNORM) ||
        !allocHist(s.prevDomainMask,    DXGI_FORMAT_R8_UINT) ||
        !allocHist(s.prevMatMeta,       DXGI_FORMAT_R32_UINT)) {
        s.ReleaseResolutionTargets(true);
        outError = "RtDenoiserSystem: failed to allocate previous-frame guide textures";
        return false;
    }

    // Place transient A-Trous ping-pong buffers sequentially inside ONE ID3D12Heap
    // so they never overlap each other during ping-pong while remaining reusable across
    // Shadow, Diffuse, and Specular passes (saves ~66% vs dedicated per-signal A-Trous temps!).
    D3D12_RESOURCE_DESC colorDesc{};
    colorDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    colorDesc.Width = width;
    colorDesc.Height = height;
    colorDesc.DepthOrArraySize = 1;
    colorDesc.MipLevels = 1;
    colorDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    colorDesc.SampleDesc.Count = 1;
    colorDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    D3D12_RESOURCE_DESC transDesc = colorDesc;
    transDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

    const D3D12_RESOURCE_ALLOCATION_INFO colorInfo = s.device->GetResourceAllocationInfo(0, 1, &colorDesc);
    const D3D12_RESOURCE_ALLOCATION_INFO transInfo = s.device->GetResourceAllocationInfo(0, 1, &transDesc);

    uint64_t heapOffset = 0u;
    uint64_t offColor[2]{}, offMom[2]{}, offTrans[2]{};
    for (int k = 0; k < 2; ++k) {
        heapOffset = AlignUp64(heapOffset, colorInfo.Alignment);
        offColor[k] = heapOffset;
        heapOffset += colorInfo.SizeInBytes;

        heapOffset = AlignUp64(heapOffset, colorInfo.Alignment);
        offMom[k] = heapOffset;
        heapOffset += colorInfo.SizeInBytes;

        heapOffset = AlignUp64(heapOffset, transInfo.Alignment);
        offTrans[k] = heapOffset;
        heapOffset += transInfo.SizeInBytes;
    }

    D3D12_HEAP_DESC heapDesc{};
    heapDesc.SizeInBytes = AlignUp64(heapOffset, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT);
    heapDesc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    heapDesc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    heapDesc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    if (FAILED(s.device->CreateHeap(&heapDesc, IID_PPV_ARGS(&s.transientHeap)))) {
        s.ReleaseResolutionTargets();
        outError = "RtDenoiserSystem: failed to create transient ID3D12Heap";
        return false;
    }
    totalVram += heapDesc.SizeInBytes;

    for (int k = 0; k < 2; ++k) {
        if (FAILED(s.device->CreatePlacedResource(s.transientHeap.Get(), offColor[k], &colorDesc,
                                                  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                  IID_PPV_ARGS(&s.atrousTempColor[k]))) ||
            FAILED(s.device->CreatePlacedResource(s.transientHeap.Get(), offMom[k], &colorDesc,
                                                  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                  IID_PPV_ARGS(&s.atrousTempMom[k]))) ||
            FAILED(s.device->CreatePlacedResource(s.transientHeap.Get(), offTrans[k], &transDesc,
                                                  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                  IID_PPV_ARGS(&s.atrousTempTrans[k])))) {
            s.ReleaseResolutionTargets();
            outError = "RtDenoiserSystem: CreatePlacedResource for A-Trous scratch failed";
            return false;
        }
    }

    if (s.nrdAdapter) {
        std::string nrdErr;
        s.nrdAdapter->OnResize(width, height, nrdErr);
    }

    s.width = width;
    s.height = height;
    s.historyValid = false;
    s.idleFrames = 0u;
    s.stats.width = width;
    s.stats.height = height;
    s.stats.vramBytesRealtime = totalVram;
    s.stats.historyValid = false;
    return true;
}

void RtDenoiserSystem::OnResize() {
    m_impl->ReleaseResolutionTargets();
    m_impl->ReleaseOfflineTargets();
}

void RtDenoiserSystem::ResetHistory() {
    m_impl->historyValid = false;
    m_impl->specHistoryValid = false;
    m_impl->lampHistoryValid = false;
    m_impl->stats.historyValid = false;
    m_impl->stats.progressiveSampleCount = 0u;
    if (m_impl->nrdAdapter) m_impl->nrdAdapter->ResetHistory();
}

void RtDenoiserSystem::TickIdleEviction(bool activeThisFrame) {
    auto& s = *m_impl;
    if (activeThisFrame) {
        s.idleFrames = 0u;
        return;
    }
    if ((s.width > 0u || s.offlineWidth > 0u) && ++s.idleFrames >= kIdleEvictFrames) {
        s.ReleaseResolutionTargets();
        s.ReleaseOfflineTargets();
        s.idleFrames = 0u;
    }
}

void RtDenoiserSystem::Shutdown() {
    auto& s = *m_impl;
    if (s.nrdAdapter) {
        s.nrdAdapter->Shutdown();
        s.nrdAdapter.reset();
    }
    s.activeDescHeap = nullptr;
    s.usingExternalHeap = false;
    s.ReleaseResolutionTargets();
    s.ReleaseOfflineTargets();
    s.dummyTexUavR16F.Reset();
    s.dummyTexUav.Reset();
    s.dummyTexUint.Reset();
    s.dummyTexR32F.Reset();
    s.dummyTexFloat.Reset();
    s.privateDescHeap.Reset();
    s.shutterResolvePso.Reset();
    s.shutterAccumPso.Reset();
    s.offlineAccumPso.Reset();
    s.compositePso.Reset();
    s.atrousPso.Reset();
    s.specTempPso.Reset();
    s.diffTempPso.Reset();
    s.shadowAtrousPso.Reset();
    s.shadowTempPso.Reset();
    s.packNormalPso.Reset();
    s.rootSig.Reset();
    s.device.Reset();
    s.initialized = false;
    s.stats = {};
}

void RtDenoiserSystem::SetNrdAdapter(std::unique_ptr<IRtNrdAdapter> adapter) {
    auto& s = *m_impl;
    if (s.nrdAdapter) s.nrdAdapter->Shutdown();
    s.nrdAdapter = std::move(adapter);
    if (s.nrdAdapter && s.initialized && s.device) {
        std::string err;
        if (!s.nrdAdapter->Initialize(s.device.Get(), err)) {
            s.nrdAdapter.reset();
        } else if (s.width > 0u && s.height > 0u) {
            s.nrdAdapter->OnResize(s.width, s.height, err);
        }
    }
}

void RtDenoiserSystem::SetConfig(const RtDenoiserConfig& cfg) {
    m_impl->config = cfg;
}

const RtDenoiserConfig& RtDenoiserSystem::Config() const {
    return m_impl->config;
}

void RtDenoiserSystem::BeginFrame(uint32_t frameSlot) {
    m_impl->dispatchCursor[frameSlot % RT_FRAME_RING_SLOTS] = 0u;
}

void RtDenoiserSystem::RecordPackNrdNormalRoughness(ID3D12GraphicsCommandList4* cmdList,
                                                    uint32_t frameSlot,
                                                    D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                                    ID3D12Resource* srcFloatNormalRough,
                                                    ID3D12Resource* matMeta,
                                                    ID3D12Resource* domainMask,
                                                    ID3D12Resource* dstPacked10A2,
                                                    uint32_t width,
                                                    uint32_t height) {
    auto& s = *m_impl;
    if (!s.initialized || !cmdList || !srcFloatNormalRough || !dstPacked10A2 || width == 0u || height == 0u)
        return;

    const uint32_t ringIdx = frameSlot % RT_FRAME_RING_SLOTS;
    const uint32_t tBase = s.AllocDispatchTable(ringIdx);

    s.WriteSrv2D(tBase + 5u, matMeta ? matMeta : s.dummyTexUint.Get(), DXGI_FORMAT_R32_UINT);
    s.WriteSrv2D(tBase + 6u, domainMask ? domainMask : s.dummyTexUint.Get(),
                 domainMask ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R32_UINT);
    s.WriteSrv2D(tBase + 8u, srcFloatNormalRough);
    s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 0u, dstPacked10A2, DXGI_FORMAT_R10G10B10A2_UNORM);

    ID3D12DescriptorHeap* heaps[] = {s.activeDescHeap};
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(s.rootSig.Get());
    cmdList->SetComputeRootConstantBufferView(0, frameParamsCbGpuVa);
    SvgfPassCB cb{};
    cmdList->SetComputeRoot32BitConstants(1, sizeof(SvgfPassCB) / 4u, &cb, 0);
    cmdList->SetComputeRootDescriptorTable(2, s.GpuHandle(tBase));
    cmdList->SetComputeRootDescriptorTable(3, s.GpuHandle(tBase + Impl::kSrvsPerDispatch));
    cmdList->SetPipelineState(s.packNormalPso.Get());
    cmdList->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1);
}

bool RtDenoiserSystem::RecordDenoise(ID3D12GraphicsCommandList4* cmdList,
                                     uint32_t frameSlot,
                                     const RtLightingFrameParams& frameParams,
                                     D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                     const RtNrdFrameInputs& inputs) {
    auto& s = *m_impl;
    if (!s.initialized || !cmdList || !inputs.inViewZ || !inputs.inBaseNormalRoughness || !inputs.inMotionVectors)
        return false;

    const uint32_t w = inputs.width ? inputs.width : frameParams.renderDims.x;
    const uint32_t h = inputs.height ? inputs.height : frameParams.renderDims.y;
    if (w == 0u || h == 0u) return false;

    // Bypass in unbiased offline mode (32-64 spp).
    if (s.config.backend == RtDenoiserBackend::BypassOff ||
        (frameParams.modeAndFlags.x == RT_QUALITY_OFFLINE && frameParams.sceneCounts.w >= 32u)) {
        s.stats.activeBackend = RtDenoiserBackend::BypassOff;
        return true;
    }

    // Route to Phase-5 MIT NRD plugin if requested and registered.
    if ((s.config.backend == RtDenoiserBackend::NrdReblur || s.config.backend == RtDenoiserBackend::NrdRelax) &&
        s.nrdAdapter) {
        if (s.nrdAdapter->RecordDenoise(cmdList, frameSlot, s.config.backend, frameParams, inputs)) {
            s.stats.activeBackend = s.config.backend;
            return true;
        }
    }

    std::string err;
    if (!EnsureResolution(w, h, err)) return false;

    const uint32_t ringIdx = frameSlot % RT_FRAME_RING_SLOTS;

    // Temporal History Guard (#49): never advance or overwrite history during auxiliary
    // multi-pass renders (WorldOnly, NoGun, Depth, LiveWorldRef).
    const bool advanceHistory = (inputs.passOrdinal == 0u && !inputs.isExtraPass);
    const uint32_t currSlot = s.historySlot;
    const uint32_t prevSlot = 1u - currSlot;
    const bool doReset = inputs.resetHistory || !s.historyValid;
    const uint32_t baseFlags = (doReset ? 1u : 0u)
                             | (inputs.spatialOnly ? 2u : 0u)
                             | (inputs.hasStainedGlass && inputs.inSunTranslucency ? 4u : 0u)
                             | (inputs.isGlassPass ? 8u : 0u)
                             | (inputs.aoPreApplied ? 64u : 0u);
    const float detailPreserve = std::clamp(s.config.detailPreserve, 0.0f, 1.0f);

    const uint32_t gx = (w + 7u) / 8u;
    const uint32_t gy = (h + 7u) / 8u;
    const uint32_t iters = std::clamp(s.config.atrousIterations, 1u, 3u);
    const uint32_t diffIters = std::clamp(s.config.diffuseAtrousIterations, 1u, 5u);
    static constexpr uint32_t kStepSizes[5] = {1u, 2u, 4u, 8u, 16u};

    // Track exact UAV/SRV state of placed transient A-Trous buffers across all channels
    // so barriers stay 100% consistent for any iteration count (1, 2, or 3).
    bool tempColorIsSrv[2] = {false, false};
    bool tempMomIsSrv[2]   = {false, false};
    bool tempTransIsSrv[2] = {false, false};

    auto setTempState = [&](ID3D12Resource* res, bool& isSrv, bool wantSrv) {
        if (isSrv == wantSrv) return;
        D3D12_RESOURCE_BARRIER b = TransitionBarrier(
            res,
            isSrv ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            wantSrv ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &b);
        isSrv = wantSrv;
    };
    auto restoreAllTempsToUav = [&]() {
        for (int k = 0; k < 2; ++k) {
            setTempState(s.atrousTempColor[k].Get(), tempColorIsSrv[k], false);
            setTempState(s.atrousTempMom[k].Get(),   tempMomIsSrv[k],   false);
            setTempState(s.atrousTempTrans[k].Get(), tempTransIsSrv[k], false);
        }
    };

    ID3D12DescriptorHeap* heaps[] = {s.activeDescHeap};
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(s.rootSig.Get());
    cmdList->SetComputeRootConstantBufferView(0, frameParamsCbGpuVa);

    ID3D12Resource* specNormRough = inputs.inSpecNormalRoughness ? inputs.inSpecNormalRoughness : inputs.inBaseNormalRoughness;

    auto dispatchPass = [&](ID3D12PipelineState* pso, uint32_t tBase, const SvgfPassCB& cb) {
        cmdList->SetPipelineState(pso);
        cmdList->SetComputeRoot32BitConstants(1, sizeof(SvgfPassCB) / 4u, &cb, 0);
        cmdList->SetComputeRootDescriptorTable(2, s.GpuHandle(tBase));
        cmdList->SetComputeRootDescriptorTable(3, s.GpuHandle(tBase + Impl::kSrvsPerDispatch));
        cmdList->Dispatch(gx, gy, 1);
    };

    // ------------------------------------------------------------------------
    // 1. Sun Penumbra Temporal + Contact-Hardening A-Trous (SIGMA contract)
    // ------------------------------------------------------------------------
    if (inputs.inSunPenumbra && inputs.outSunVis) {
        D3D12_RESOURCE_BARRIER bIn[3] = {
            TransitionBarrier(s.shadowHist[currSlot].Get(),      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(s.shadowMoments[currSlot].Get(),   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(s.shadowTransHist[currSlot].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        cmdList->ResourceBarrier(3, bIn);

        uint32_t tBase = s.AllocDispatchTable(ringIdx);
        s.BindCommonGuides(tBase, inputs.inViewZ, s.prevViewZ.Get(),
                           inputs.inBaseNormalRoughness, s.prevBaseNormRough.Get(),
                           inputs.inMotionVectors, inputs.inMatMeta,
                           inputs.inDomainMask, s.prevDomainMask.Get());
        s.WriteSrv2D(tBase + 8u,  inputs.inSunPenumbra, DXGI_FORMAT_R16_FLOAT);
        s.WriteSrv2D(tBase + 9u,  s.shadowHist[prevSlot].Get());
        s.WriteSrv2D(tBase + 10u, s.shadowMoments[prevSlot].Get());
        s.WriteSrv2D(tBase + 11u, inputs.inSunTranslucency);
        s.WriteSrv2D(tBase + 16u, s.shadowTransHist[prevSlot].Get());
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 0u, s.shadowHist[currSlot].Get());
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 1u, s.shadowMoments[currSlot].Get());
        // Bind dummy R16F UAV on non-final passes to avoid WAW races on inputs.outSunVis.
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 2u, s.dummyTexUavR16F.Get(), DXGI_FORMAT_R16_FLOAT);
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 3u, s.shadowTransHist[currSlot].Get());

        SvgfPassCB cb{};
        cb.channelMode = 2u;
        cb.flags = baseFlags; // bit5 (writeSunVisOut) = 0 on temporal & intermediate passes
        cb.maxHistoryFrames = (std::max)(s.config.maxShadowHistory, 1u);
        cb.phiColor = 1.1f;
        cb.phiNormal = 64.0f;
        cb.phiDepth = 1.0f;
        cb.tanSunHalfAngle = inputs.tanSunHalfAngle;
        cb.historyAlphaMin = 1.0f / float(cb.maxHistoryFrames);
        cb.detailPreserve = detailPreserve;
        dispatchPass(s.shadowTempPso.Get(), tBase, cb);

        D3D12_RESOURCE_BARRIER bMid[3] = {
            TransitionBarrier(s.shadowHist[currSlot].Get(),      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            TransitionBarrier(s.shadowMoments[currSlot].Get(),   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            TransitionBarrier(s.shadowTransHist[currSlot].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmdList->ResourceBarrier(3, bMid);

        ID3D12Resource* srcSig   = s.shadowHist[currSlot].Get();
        ID3D12Resource* srcMom   = s.shadowMoments[currSlot].Get();
        ID3D12Resource* srcTrans = s.shadowTransHist[currSlot].Get();

        for (uint32_t it = 0u; it < iters; ++it) {
            const uint32_t dstIdx = it & 1u;
            const bool isLast = (it + 1u == iters);
            if (it > 0u) {
                const uint32_t prevTempIdx = (it - 1u) & 1u;
                setTempState(s.atrousTempColor[prevTempIdx].Get(), tempColorIsSrv[prevTempIdx], true);
                setTempState(s.atrousTempMom[prevTempIdx].Get(),   tempMomIsSrv[prevTempIdx],   true);
                setTempState(s.atrousTempTrans[prevTempIdx].Get(), tempTransIsSrv[prevTempIdx], true);
            }
            if (!isLast) {
                setTempState(s.atrousTempColor[dstIdx].Get(), tempColorIsSrv[dstIdx], false);
                setTempState(s.atrousTempMom[dstIdx].Get(),   tempMomIsSrv[dstIdx],   false);
            }
            if (!isLast || !inputs.outSunTranslucency)
                setTempState(s.atrousTempTrans[dstIdx].Get(), tempTransIsSrv[dstIdx], false);

            ID3D12Resource* dstSig   = isLast ? s.dummyTexUav.Get() : s.atrousTempColor[dstIdx].Get();
            ID3D12Resource* dstMom   = isLast ? s.dummyTexUav.Get() : s.atrousTempMom[dstIdx].Get();
            ID3D12Resource* dstTrans = (isLast && inputs.outSunTranslucency) ? inputs.outSunTranslucency : s.atrousTempTrans[dstIdx].Get();

            tBase = s.AllocDispatchTable(ringIdx);
            s.BindCommonGuides(tBase, inputs.inViewZ, s.prevViewZ.Get(),
                               inputs.inBaseNormalRoughness, s.prevBaseNormRough.Get(),
                               inputs.inMotionVectors, inputs.inMatMeta,
                               inputs.inDomainMask, s.prevDomainMask.Get());
            s.WriteSrv2D(tBase + 8u,  srcSig);
            s.WriteSrv2D(tBase + 10u, srcMom);
            s.WriteSrv2D(tBase + 11u, srcTrans);
            s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 0u, dstSig);
            s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 1u, dstMom);
            s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 2u,
                         isLast ? inputs.outSunVis : s.dummyTexUavR16F.Get(), DXGI_FORMAT_R16_FLOAT);
            s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 3u, dstTrans);

            cb.stepSize = kStepSizes[it];
            cb.flags = baseFlags | (isLast ? 32u : 0u);
            dispatchPass(s.shadowAtrousPso.Get(), tBase, cb);

            srcSig   = dstSig;
            srcMom   = dstMom;
            srcTrans = s.atrousTempTrans[dstIdx].Get();
        }

        restoreAllTempsToUav();
        D3D12_RESOURCE_BARRIER uavEnd[2] = {
            UavBarrier(inputs.outSunVis),
            UavBarrier(inputs.outSunTranslucency),
        };
        cmdList->ResourceBarrier(inputs.outSunTranslucency ? 2u : 1u, uavEnd);
    }

    // Helper running Temporal + N-pass A-Trous for Diffuse (mode=0) or Specular (mode=1).
    auto runRadianceChannel = [&](uint32_t channelMode,
                                  ID3D12PipelineState* temporalPso,
                                  ID3D12Resource* noisyIn,
                                  ID3D12Resource* guideNormRough,
                                  ID3D12Resource* prevGuideNormRough,
                                  ID3D12Resource* histArr[2],
                                  ID3D12Resource* momArr[2],
                                  ID3D12Resource* finalOut,
                                  uint32_t maxHist,
                                  float phiColor,
                                  float phiNormal,
                                  float alphaMin,
                                  bool lampHighlights = false) {
        if (!noisyIn || !finalOut) return;
        // Lamp highlights go through the diffuse shaders as raw paths: a few bright pixels among dark ones.
        const uint32_t passIters = lampHighlights ? 4u : (channelMode == 0u ? diffIters : iters);
        const uint32_t channelFlags = baseFlags
            | (lampHighlights ? (256u | 512u | (s.lampHistoryValid ? 0u : 1u))
                              : (channelMode == 0u && inputs.pathTracedDiffuse ? 256u : 0u));

        D3D12_RESOURCE_BARRIER bIn[2] = {
            TransitionBarrier(histArr[currSlot], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(momArr[currSlot],  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        cmdList->ResourceBarrier(2, bIn);

        uint32_t tBase = s.AllocDispatchTable(ringIdx);
        s.BindCommonGuides(tBase, inputs.inViewZ, s.prevViewZ.Get(),
                           guideNormRough, prevGuideNormRough,
                           inputs.inMotionVectors, inputs.inMatMeta,
                           inputs.inDomainMask, s.prevDomainMask.Get());
        s.WriteSrv2D(tBase + 8u,  noisyIn);
        s.WriteSrv2D(tBase + 9u,  histArr[prevSlot]);
        s.WriteSrv2D(tBase + 10u, momArr[prevSlot]);
        const bool bindSpecVirtMv = (channelMode == 1u && inputs.inSpecVirtualMv != nullptr);
        if (bindSpecVirtMv)
            s.WriteSrv2D(tBase + 11u, inputs.inSpecVirtualMv, DXGI_FORMAT_UNKNOWN);
        // Bind prevMatMeta (R32_UINT) at slot 16 (aliased as t0, space1) for Ng-guided temporal validation.
        s.WriteSrv2D(tBase + 16u, s.prevMatMeta ? s.prevMatMeta.Get() : s.dummyTexUint.Get(), DXGI_FORMAT_R32_UINT);
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 0u, histArr[currSlot]);
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 1u, momArr[currSlot]);

        const bool specNeedsReset = (channelMode == 1u && !s.specHistoryValid);
        SvgfPassCB cb{};
        cb.channelMode = channelMode;
        cb.flags = channelFlags | (bindSpecVirtMv ? 16u : 0u) | (specNeedsReset ? 1u : 0u);
        cb.maxHistoryFrames = maxHist;
        cb.phiColor = phiColor;
        cb.phiNormal = phiNormal;
        cb.phiDepth = 1.0f;
        cb.historyAlphaMin = alphaMin;
        cb.virtualMotionBias = 1.0f;
        // Diffuse denoiser carries both RTGI + demodulated local indoor lights (e.g. bright ceiling
        // lamps & cellar pendant bulbs > 8.0 linear); preserve full fireflyMaxLuma (default 20.0)
        // headroom for smooth bright lamp pools while stride-2 trimmed neighborhood crushes outliers.
        cb.fireflyMaxLuma = s.config.fireflyMaxLuma;
        cb.detailPreserve = detailPreserve;
        dispatchPass(temporalPso, tBase, cb);

        D3D12_RESOURCE_BARRIER bMid[2] = {
            TransitionBarrier(histArr[currSlot], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            TransitionBarrier(momArr[currSlot],  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmdList->ResourceBarrier(2, bMid);

        ID3D12Resource* srcSig = histArr[currSlot];
        ID3D12Resource* srcMom = momArr[currSlot];

        for (uint32_t it = 0u; it < passIters; ++it) {
            const uint32_t dstIdx = it & 1u;
            const bool isLast = (it + 1u == passIters);
            if (it > 0u) {
                const uint32_t prevTempIdx = (it - 1u) & 1u;
                setTempState(s.atrousTempColor[prevTempIdx].Get(), tempColorIsSrv[prevTempIdx], true);
                setTempState(s.atrousTempMom[prevTempIdx].Get(),   tempMomIsSrv[prevTempIdx],   true);
            }
            if (!isLast) {
                setTempState(s.atrousTempColor[dstIdx].Get(), tempColorIsSrv[dstIdx], false);
                setTempState(s.atrousTempMom[dstIdx].Get(), tempMomIsSrv[dstIdx], false);
            }

            ID3D12Resource* dstSig = isLast ? finalOut : s.atrousTempColor[dstIdx].Get();
            ID3D12Resource* dstMom = isLast ? s.dummyTexUav.Get() : s.atrousTempMom[dstIdx].Get();

            tBase = s.AllocDispatchTable(ringIdx);
            s.BindCommonGuides(tBase, inputs.inViewZ, s.prevViewZ.Get(),
                               guideNormRough, prevGuideNormRough,
                               inputs.inMotionVectors, inputs.inMatMeta,
                               inputs.inDomainMask, s.prevDomainMask.Get());
            s.WriteSrv2D(tBase + 8u,  srcSig);
            s.WriteSrv2D(tBase + 10u, srcMom);
            s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 0u, dstSig);
            s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 1u, dstMom);

            cb.stepSize = kStepSizes[it];
            cb.flags = channelFlags | (isLast ? 128u : 0u);
            dispatchPass(s.atrousPso.Get(), tBase, cb);

            srcSig = dstSig;
            srcMom = dstMom;
        }

        restoreAllTempsToUav();
        D3D12_RESOURCE_BARRIER uavEnd = UavBarrier(finalOut);
        cmdList->ResourceBarrier(1, &uavEnd);
    };

    // ------------------------------------------------------------------------
    // 2. Diffuse RTGI + Local-Light Temporal + Geometric-Normal-Guided A-Trous
    // ------------------------------------------------------------------------
    {
        ID3D12Resource* dHist[2] = {s.diffHist[0].Get(), s.diffHist[1].Get()};
        ID3D12Resource* dMom[2]  = {s.diffMoments[0].Get(), s.diffMoments[1].Get()};
        const float diffPhiColor = 2.8f - 1.0f * detailPreserve; // lerp(2.8, 1.8, detailPreserve) -> 2.25 default
        runRadianceChannel(0u, s.diffTempPso.Get(),
                           inputs.inDiffRadianceHitDist,
                           inputs.inBaseNormalRoughness, s.prevBaseNormRough.Get(),
                           dHist, dMom, inputs.outDiffDenoised,
                           s.config.maxDiffuseHistory, diffPhiColor, 24.0f, 0.03f);
    }

    // ------------------------------------------------------------------------
    // 3. Lobe-Matched Specular Reflections Temporal + Roughness-Adaptive A-Trous
    // ------------------------------------------------------------------------
    {
        ID3D12Resource* sHist[2] = {s.specHist[0].Get(), s.specHist[1].Get()};
        ID3D12Resource* sMom[2]  = {s.specMoments[0].Get(), s.specMoments[1].Get()};
        runRadianceChannel(1u, s.specTempPso.Get(),
                           inputs.inSpecRadianceHitDist,
                           specNormRough, s.prevSpecNormRough.Get(),
                           sHist, sMom, inputs.outSpecDenoised,
                           s.config.maxSpecularHistory, 1.8f, 128.0f, 0.08f);
    }

    // ------------------------------------------------------------------------
    // 3b. Lamp highlights. Every pixel samples one random lamp, so added raw they boil on beams, tiles and metal.
    // ------------------------------------------------------------------------
    bool lampsCleaned = false;
    if (inputs.directLightIsHighlights && inputs.inDirectLightHdr) {
        auto ensure = [&](ComPtr<ID3D12Resource>& t) {
            if (!t) {
                t = s.CreateTex2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                if (t) s.stats.vramBytesRealtime += uint64_t(w) * uint64_t(h) * 8ull;
            }
            return t != nullptr;
        };
        if (ensure(s.lampHist[0]) && ensure(s.lampHist[1]) && ensure(s.lampMoments[0]) && ensure(s.lampMoments[1]) &&
            ensure(s.lampOut)) {
            D3D12_RESOURCE_BARRIER b = TransitionBarrier(
                s.lampOut.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmdList->ResourceBarrier(1, &b);
            ID3D12Resource* lHist[2] = {s.lampHist[0].Get(), s.lampHist[1].Get()};
            ID3D12Resource* lMom[2]  = {s.lampMoments[0].Get(), s.lampMoments[1].Get()};
            runRadianceChannel(0u, s.diffTempPso.Get(), inputs.inDirectLightHdr,
                               inputs.inBaseNormalRoughness, s.prevBaseNormRough.Get(),
                               lHist, lMom, s.lampOut.Get(),
                               s.config.maxDiffuseHistory, 2.0f, 24.0f, 0.03f, /*lampHighlights=*/true);
            b = TransitionBarrier(
                s.lampOut.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmdList->ResourceBarrier(1, &b);
            lampsCleaned = true;
        }
    }

    // ------------------------------------------------------------------------
    // 4. Optional Linear HDR Re-Modulation Composite -> Unfogged litOpaqueHdr
    // ------------------------------------------------------------------------
    if (s.config.enableCompositePass && inputs.outLitOpaqueHdr && inputs.outDiffDenoised && inputs.outSpecDenoised) {
        D3D12_RESOURCE_BARRIER toSrv[2] = {
            TransitionBarrier(inputs.outDiffDenoised, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            TransitionBarrier(inputs.outSpecDenoised, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmdList->ResourceBarrier(2, toSrv);

        const uint32_t tBase = s.AllocDispatchTable(ringIdx);
        s.WriteSrv2D(tBase + 0u,  inputs.inViewZ, DXGI_FORMAT_R32_FLOAT);
        s.WriteSrv2D(tBase + 8u,  inputs.outDiffDenoised);
        s.WriteSrv2D(tBase + 9u,  inputs.outSpecDenoised);
        s.WriteSrv2D(tBase + 12u, inputs.inDiffuseAlbedoAO);
        s.WriteSrv2D(tBase + 13u, inputs.inSpecEnvBrdf);
        s.WriteSrv2D(tBase + 14u, lampsCleaned ? s.lampOut.Get() : inputs.inDirectLightHdr);
        s.WriteSrv2D(tBase + 15u, inputs.inEmissiveHdr);
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 0u, inputs.outLitOpaqueHdr);

        SvgfPassCB cb{};
        cb.flags = baseFlags;
        cb.detailPreserve = detailPreserve;
        dispatchPass(s.compositePso.Get(), tBase, cb);

        D3D12_RESOURCE_BARRIER backUav[3] = {
            TransitionBarrier(inputs.outDiffDenoised, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(inputs.outSpecDenoised, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            UavBarrier(inputs.outLitOpaqueHdr),
        };
        cmdList->ResourceBarrier(3, backUav);
    }

    // ------------------------------------------------------------------------
    // 5. Commit Current Guides to Previous-Frame Buffers (Temporal History Guard)
    // ------------------------------------------------------------------------
    if (advanceHistory) {
        auto copyGuide = [&](ID3D12Resource* src, ID3D12Resource* dst) {
            if (!src || !dst) return;
            D3D12_RESOURCE_BARRIER pre[2] = {
                TransitionBarrier(src, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE),
                TransitionBarrier(dst, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
            };
            cmdList->ResourceBarrier(2, pre);
            cmdList->CopyResource(dst, src);
            D3D12_RESOURCE_BARRIER post[2] = {
                TransitionBarrier(src, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                TransitionBarrier(dst, D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            };
            cmdList->ResourceBarrier(2, post);
        };

        copyGuide(inputs.inViewZ,               s.prevViewZ.Get());
        copyGuide(inputs.inBaseNormalRoughness, s.prevBaseNormRough.Get());
        if (inputs.inSpecRadianceHitDist)
            copyGuide(specNormRough,            s.prevSpecNormRough.Get());
        if (inputs.inDomainMask)
            copyGuide(inputs.inDomainMask,      s.prevDomainMask.Get());
        if (inputs.inMatMeta)
            copyGuide(inputs.inMatMeta,         s.prevMatMeta.Get());

        s.historySlot      = prevSlot;
        s.historyValid     = true;
        s.specHistoryValid = (inputs.inSpecRadianceHitDist != nullptr);
        s.lampHistoryValid = lampsCleaned;
    }

    s.idleFrames = 0u;
    s.stats.activeBackend = RtDenoiserBackend::SvgfBuiltin;
    s.stats.historyValid  = s.historyValid;
    return true;
}

bool RtDenoiserSystem::RecordOfflineAccumChunk(ID3D12GraphicsCommandList4* cmdList,
                                               uint32_t frameSlot,
                                               D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                               const OfflineAccumCB& params,
                                               ID3D12Resource* chunkInputHdr,
                                               ID3D12Resource* denoisedFallbackHdr,
                                               ID3D12Resource* finalLinearHdrOut,
                                               uint32_t width,
                                               uint32_t height) {
    auto& s = *m_impl;
    if (!s.initialized || !s.offlineAccumPso || !cmdList || !chunkInputHdr || !finalLinearHdrOut ||
        width == 0u || height == 0u)
        return false;

    if (!s.EnsureOfflineTargets(width, height))
        return false;

    const uint32_t ringIdx = frameSlot % RT_FRAME_RING_SLOTS;
    const uint32_t gx = (width + 7u) / 8u;
    const uint32_t gy = (height + 7u) / 8u;
    const uint32_t tBase = s.AllocDispatchTable(ringIdx);

    s.WriteSrv2D(tBase + 0u, chunkInputHdr);
    s.WriteSrv2D(tBase + 1u, denoisedFallbackHdr);
    s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 0u, s.sppAccumHdr.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT);
    s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 1u, s.shutterAccumHdr.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT);
    s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 2u, finalLinearHdrOut);
    s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 3u, s.sppVarHdr.Get(), DXGI_FORMAT_R32G32_FLOAT);

    ID3D12DescriptorHeap* heaps[] = {s.activeDescHeap};
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(s.rootSig.Get());
    cmdList->SetComputeRootConstantBufferView(0, frameParamsCbGpuVa);
    cmdList->SetComputeRoot32BitConstants(1, sizeof(OfflineAccumCB) / 4u, &params, 0);
    cmdList->SetComputeRootDescriptorTable(2, s.GpuHandle(tBase));
    cmdList->SetComputeRootDescriptorTable(3, s.GpuHandle(tBase + Impl::kSrvsPerDispatch));
    cmdList->SetPipelineState(s.offlineAccumPso.Get());
    cmdList->Dispatch(gx, gy, 1);

    const uint32_t newSampleCount = ((params.accumFlags & 1u) != 0u || params.accumSampleStart == 0u)
        ? params.chunkSpp
        : (params.accumSampleStart + params.chunkSpp);

    const bool pausedMode = (params.accumFlags & 4u) != 0u;
    const bool runVarianceNlm = !pausedMode
        && (params.accumFlags & 8u) == 0u
        && params.subFrameCount <= 1u
        && params.accumSampleStart > 0u
        && newSampleCount >= params.totalTargetSpp
        && params.totalTargetSpp < 64u;

    if (runVarianceNlm) {
        // Pass 2 (bit3 = 8u): Welford Variance-Guided NLM resolve for 8..48 spp offline renders
        // (keeps >= 64 spp 100% raw unbiased; leaves low-variance mirror puddles & highlights sharp).
        D3D12_RESOURCE_BARRIER toSrv[2] = {
            TransitionBarrier(s.sppAccumHdr.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            TransitionBarrier(s.sppVarHdr.Get(),   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmdList->ResourceBarrier(2, toSrv);

        const uint32_t tResolve = s.AllocDispatchTable(ringIdx);
        s.WriteSrv2D(tResolve + 0u, s.sppAccumHdr.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT);
        s.WriteSrv2D(tResolve + 1u, s.sppVarHdr.Get(),   DXGI_FORMAT_R32G32_FLOAT);
        // Bind dummy UAVs to u0/u1/u3 so sppAccumHdr/sppVarHdr are never simultaneously bound SRV+UAV.
        s.WriteUav2D(tResolve + Impl::kSrvsPerDispatch + 0u, s.dummyTexUav.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
        s.WriteUav2D(tResolve + Impl::kSrvsPerDispatch + 1u, s.dummyTexUav.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
        s.WriteUav2D(tResolve + Impl::kSrvsPerDispatch + 2u, finalLinearHdrOut);
        s.WriteUav2D(tResolve + Impl::kSrvsPerDispatch + 3u, s.dummyTexUav.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);

        OfflineAccumCB resolveCb = params;
        resolveCb.accumFlags |= 8u;
        cmdList->SetComputeRoot32BitConstants(1, sizeof(OfflineAccumCB) / 4u, &resolveCb, 0);
        cmdList->SetComputeRootDescriptorTable(2, s.GpuHandle(tResolve));
        cmdList->SetComputeRootDescriptorTable(3, s.GpuHandle(tResolve + Impl::kSrvsPerDispatch));
        cmdList->Dispatch(gx, gy, 1);

        D3D12_RESOURCE_BARRIER post[3] = {
            TransitionBarrier(s.sppAccumHdr.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(s.sppVarHdr.Get(),   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            UavBarrier(finalLinearHdrOut),
        };
        cmdList->ResourceBarrier(3, post);
    } else {
        D3D12_RESOURCE_BARRIER uavs[3] = {
            UavBarrier(s.sppAccumHdr.Get()),
            UavBarrier(s.sppVarHdr.Get()),
            UavBarrier(finalLinearHdrOut),
        };
        cmdList->ResourceBarrier(3, uavs);
    }

    s.stats.progressiveSampleCount = newSampleCount;
    return true;
}

bool RtDenoiserSystem::RecordShutterSubframe(ID3D12GraphicsCommandList4* cmdList,
                                             uint32_t frameSlot,
                                             D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                             const OfflineAccumCB& params,
                                             ID3D12Resource* subFrameHdr,
                                             ID3D12Resource* finalLinearHdrOut,
                                             bool resolveFinalSubFrame,
                                             uint32_t width,
                                             uint32_t height) {
    auto& s = *m_impl;
    if (!s.initialized || !s.shutterAccumPso || !s.shutterResolvePso || !cmdList ||
        !finalLinearHdrOut || width == 0u || height == 0u)
        return false;

    if (!s.EnsureOfflineTargets(width, height))
        return false;

    const uint32_t ringIdx = frameSlot % RT_FRAME_RING_SLOTS;
    const uint32_t gx = (width + 7u) / 8u;
    const uint32_t gy = (height + 7u) / 8u;

    ID3D12DescriptorHeap* heaps[] = {s.activeDescHeap};
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(s.rootSig.Get());
    cmdList->SetComputeRootConstantBufferView(0, frameParamsCbGpuVa);

    if (params.shutterWeight > 0.0f) {
        const uint32_t tBase = s.AllocDispatchTable(ringIdx);
        s.WriteSrv2D(tBase + 0u, subFrameHdr);
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 0u, s.sppAccumHdr.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT);
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 1u, s.shutterAccumHdr.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT);
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 2u, finalLinearHdrOut);

        cmdList->SetComputeRoot32BitConstants(1, sizeof(OfflineAccumCB) / 4u, &params, 0);
        cmdList->SetComputeRootDescriptorTable(2, s.GpuHandle(tBase));
        cmdList->SetComputeRootDescriptorTable(3, s.GpuHandle(tBase + Impl::kSrvsPerDispatch));
        cmdList->SetPipelineState(s.shutterAccumPso.Get());
        cmdList->Dispatch(gx, gy, 1);

        D3D12_RESOURCE_BARRIER uav = UavBarrier(s.shutterAccumHdr.Get());
        cmdList->ResourceBarrier(1, &uav);
    }

    if (resolveFinalSubFrame) {
        const uint32_t tBase = s.AllocDispatchTable(ringIdx);
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 1u, s.shutterAccumHdr.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT);
        s.WriteUav2D(tBase + Impl::kSrvsPerDispatch + 2u, finalLinearHdrOut);

        cmdList->SetComputeRoot32BitConstants(1, sizeof(OfflineAccumCB) / 4u, &params, 0);
        cmdList->SetComputeRootDescriptorTable(2, s.GpuHandle(tBase));
        cmdList->SetComputeRootDescriptorTable(3, s.GpuHandle(tBase + Impl::kSrvsPerDispatch));
        cmdList->SetPipelineState(s.shutterResolvePso.Get());
        cmdList->Dispatch(gx, gy, 1);

        D3D12_RESOURCE_BARRIER uavs[2] = {
            UavBarrier(s.shutterAccumHdr.Get()),
            UavBarrier(finalLinearHdrOut),
        };
        cmdList->ResourceBarrier(2, uavs);
    }
    return true;
}

void RtDenoiserSystem::ReleaseOfflineAccumulators() {
    m_impl->ReleaseOfflineTargets();
}

RtDenoiserStats RtDenoiserSystem::GetStats() const {
    return m_impl->stats;
}

} // namespace Filmmaker::RtLighting
