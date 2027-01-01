#define NOMINMAX
#include "RtVolumetrics.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace Filmmaker::RtLighting {
using Microsoft::WRL::ComPtr;

namespace {

// Root parameter indices shared by both Froxel and Rain/Debris root signatures
enum RootParamIndex : UINT {
    kRootCbvFrame    = 0, // b0 (space0)
    kRootCbvHdri     = 1, // b1 (space0)
    kRootCbvPass     = 2, // b2 (space0)
    kRootSrvTlas     = 3, // t0 (space0)
    kRootTableSrvs   = 4, // t1..t21 (space0)
    kRootTableUavs   = 5, // u0..u10 (space0)
    kRootBindlessTex = 6, // t0[] (space1)
    kRootBindlessVb  = 7, // t0[] (space2)
    kRootBindlessIb  = 8, // t0[] (space3)
    kRootBindlessMat = 9, // t0[] (space4)
    kRootParamCount  = 10,
};

constexpr uint32_t kFroxelSrvCount     = 21u; // t1..t21
constexpr uint32_t kFroxelUavCount     = 6u;  // u0..u5
constexpr uint32_t kRainDebrisSrvCount = 20u; // t1..t20
constexpr uint32_t kRainDebrisUavCount = 11u; // u0..u10

inline uint32_t DivUp(uint32_t n, uint32_t d) { return (n + d - 1u) / d; }

inline uint32_t AlignUp(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

D3D12_RESOURCE_BARRIER TransitionBarrier(
    ID3D12Resource* res,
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

D3D12_RESOURCE_BARRIER UavBarrier(ID3D12Resource* res = nullptr) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    return b;
}

D3D12_RESOURCE_BARRIER AliasingBarrier(ID3D12Resource* before, ID3D12Resource* after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    b.Aliasing.pResourceBefore = before;
    b.Aliasing.pResourceAfter = after;
    return b;
}

bool CreateBuffer(
    ID3D12Device* dev,
    uint64_t byteSize,
    D3D12_HEAP_TYPE heapType,
    D3D12_RESOURCE_FLAGS flags,
    D3D12_RESOURCE_STATES initialState,
    ComPtr<ID3D12Resource>& out) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = heapType;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = (std::max)(byteSize, uint64_t(256));
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = flags;
    return SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&out)));
}

bool CreateTexture2D(
    ID3D12Device* dev,
    uint32_t width,
    uint32_t height,
    DXGI_FORMAT format,
    D3D12_RESOURCE_FLAGS flags,
    D3D12_RESOURCE_STATES initialState,
    ComPtr<ID3D12Resource>& out) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = (std::max)(width, 1u);
    rd.Height = (std::max)(height, 1u);
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Flags = flags;
    return SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&out)));
}

D3D12_RESOURCE_DESC MakeTexture3DDesc(uint32_t w, uint32_t h, uint32_t d, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    rd.Width = (std::max)(w, 1u);
    rd.Height = (std::max)(h, 1u);
    rd.DepthOrArraySize = UINT16((std::max)(d, 1u));
    rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Flags = flags;
    return rd;
}

bool CreateCommittedTexture3D(
    ID3D12Device* dev,
    uint32_t w,
    uint32_t h,
    uint32_t d,
    DXGI_FORMAT format,
    D3D12_RESOURCE_FLAGS flags,
    D3D12_RESOURCE_STATES initialState,
    ComPtr<ID3D12Resource>& out) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = MakeTexture3DDesc(w, h, d, format, flags);
    return SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&out)));
}

bool CreateComputeRootSignature(
    ID3D12Device* dev,
    uint32_t srvCount,
    uint32_t uavCount,
    ComPtr<ID3D12RootSignature>& outSig,
    std::string& outErr) {
    D3D12_DESCRIPTOR_RANGE1 ranges[6]{};

    // space0 SRVs: t1 .. t(srvCount)
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = srvCount;
    ranges[0].BaseShaderRegister = 1;
    ranges[0].RegisterSpace = 0;
    ranges[0].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;

    // space0 UAVs: u0 .. u(uavCount-1)
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = uavCount;
    ranges[1].BaseShaderRegister = 0;
    ranges[1].RegisterSpace = 0;
    ranges[1].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
    ranges[1].OffsetInDescriptorsFromTableStart = 0;

    // SM 6.5 bindless unbounded ranges (spaces 1..4 point to same global heap start)
    for (UINT s = 0; s < 4; ++s) {
        ranges[2 + s].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[2 + s].NumDescriptors = UINT_MAX;
        ranges[2 + s].BaseShaderRegister = 0;
        ranges[2 + s].RegisterSpace = 1u + s;
        ranges[2 + s].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
        ranges[2 + s].OffsetInDescriptorsFromTableStart = 0;
    }

    D3D12_ROOT_PARAMETER1 params[kRootParamCount]{};
    auto setCbv = [&](UINT idx, UINT reg) {
        params[idx].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[idx].Descriptor.ShaderRegister = reg;
        params[idx].Descriptor.RegisterSpace = 0;
        params[idx].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
        params[idx].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    };
    setCbv(kRootCbvFrame, 0);
    setCbv(kRootCbvHdri, 1);
    setCbv(kRootCbvPass, 2);

    params[kRootSrvTlas].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[kRootSrvTlas].Descriptor.ShaderRegister = 0;
    params[kRootSrvTlas].Descriptor.RegisterSpace = 0;
    params[kRootSrvTlas].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
    params[kRootSrvTlas].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    auto setTable = [&](UINT idx, const D3D12_DESCRIPTOR_RANGE1* range) {
        params[idx].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[idx].DescriptorTable.NumDescriptorRanges = 1;
        params[idx].DescriptorTable.pDescriptorRanges = range;
        params[idx].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    };
    setTable(kRootTableSrvs, &ranges[0]);
    setTable(kRootTableUavs, &ranges[1]);
    setTable(kRootBindlessTex, &ranges[2]);
    setTable(kRootBindlessVb, &ranges[3]);
    setTable(kRootBindlessIb, &ranges[4]);
    setTable(kRootBindlessMat, &ranges[5]);

    D3D12_STATIC_SAMPLER_DESC samplers[3]{};
    auto initSampler = [&](UINT i, D3D12_FILTER filter, D3D12_TEXTURE_ADDRESS_MODE addr) {
        samplers[i].Filter = filter;
        samplers[i].AddressU = addr;
        samplers[i].AddressV = addr;
        samplers[i].AddressW = addr;
        samplers[i].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[i].ShaderRegister = i;
        samplers[i].RegisterSpace = 0;
        samplers[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    };
    initSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    initSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
    initSampler(2, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);

    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
    desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    desc.Desc_1_1.NumParameters = kRootParamCount;
    desc.Desc_1_1.pParameters = params;
    desc.Desc_1_1.NumStaticSamplers = 3;
    desc.Desc_1_1.pStaticSamplers = samplers;
    desc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ComPtr<ID3DBlob> blob, errBlob;
    HRESULT hr = D3D12SerializeVersionedRootSignature(&desc, &blob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob && errBlob->GetBufferPointer()) {
            outErr.assign(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
        } else {
            outErr = "D3D12SerializeVersionedRootSignature failed";
        }
        return false;
    }
    hr = dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&outSig));
    if (FAILED(hr)) {
        outErr = "CreateRootSignature failed";
        return false;
    }
    return true;
}

bool CreateComputePso(
    ID3D12Device* dev,
    ID3D12RootSignature* rootSig,
    const D3D12_SHADER_BYTECODE& cs,
    ComPtr<ID3D12PipelineState>& outPso) {
    if (!cs.pShaderBytecode || cs.BytecodeLength == 0)
        return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = rootSig;
    desc.CS = cs;
    return SUCCEEDED(dev->CreateComputePipelineState(&desc, IID_PPV_ARGS(&outPso)));
}

// Deterministic tileable 3D value-FBM noise for volumetric mist (64^3 R8_UNORM = 0.25 MiB)
float Hash3D(int x, int y, int z, int period) {
    int wx = ((x % period) + period) % period;
    int wy = ((y % period) + period) % period;
    int wz = ((z % period) + period) % period;
    uint32_t h = uint32_t(wx) * 374761393u + uint32_t(wy) * 668265263u + uint32_t(wz) * 2147483647u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return float(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

float TileableValueNoise3D(float x, float y, float z, int period) {
    float sx = x * float(period);
    float sy = y * float(period);
    float sz = z * float(period);
    int x0 = int(std::floor(sx));
    int y0 = int(std::floor(sy));
    int z0 = int(std::floor(sz));
    float fx = sx - float(x0);
    float fy = sy - float(y0);
    float fz = sz - float(z0);
    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    fz = fz * fz * (3.0f - 2.0f * fz);

    auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
    float c000 = Hash3D(x0, y0, z0, period);
    float c100 = Hash3D(x0 + 1, y0, z0, period);
    float c010 = Hash3D(x0, y0 + 1, z0, period);
    float c110 = Hash3D(x0 + 1, y0 + 1, z0, period);
    float c001 = Hash3D(x0, y0, z0 + 1, period);
    float c101 = Hash3D(x0 + 1, y0, z0 + 1, period);
    float c011 = Hash3D(x0, y0 + 1, z0 + 1, period);
    float c111 = Hash3D(x0 + 1, y0 + 1, z0 + 1, period);

    float c00 = lerp(c000, c100, fx);
    float c10 = lerp(c010, c110, fx);
    float c01 = lerp(c001, c101, fx);
    float c11 = lerp(c011, c111, fx);
    return lerp(lerp(c00, c10, fy), lerp(c01, c11, fy), fz);
}

void WriteBufferSrv(ID3D12Device* dev, ID3D12Resource* res, uint32_t count, uint32_t stride, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    const uint32_t safeStride = (std::max)(stride, 1u);
    const uint64_t bufBytes   = res ? res->GetDesc().Width : 0ull;
    const uint32_t maxElems   = (bufBytes >= safeStride)
                              ? uint32_t((std::min)(bufBytes / safeStride, uint64_t(UINT32_MAX)))
                              : 1u;
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements = (std::min)((std::max)(count, 1u), maxElems);
    d.Buffer.StructureByteStride = safeStride;
    dev->CreateShaderResourceView(res, &d, dst);
}

void WriteBufferUav(ID3D12Device* dev, ID3D12Resource* res, uint32_t count, uint32_t stride, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    const uint32_t safeStride = (std::max)(stride, 1u);
    const uint64_t bufBytes   = res ? res->GetDesc().Width : 0ull;
    const uint32_t maxElems   = (bufBytes >= safeStride)
                              ? uint32_t((std::min)(bufBytes / safeStride, uint64_t(UINT32_MAX)))
                              : 1u;
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements = (std::min)((std::max)(count, 1u), maxElems);
    d.Buffer.StructureByteStride = safeStride;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

void WriteTex2DSrv(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Format = format;
    d.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(res, &d, dst);
}

void WriteTex2DUav(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    d.Format = format;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

void WriteTex3DSrv(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Format = format;
    d.Texture3D.MipLevels = 1;
    dev->CreateShaderResourceView(res, &d, dst);
}

void WriteTex3DUav(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT format, uint32_t depth, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
    d.Format = format;
    d.Texture3D.WSize = depth;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

DXGI_FORMAT ResolveTexFormat(ID3D12Resource* res, DXGI_FORMAT fallback) {
    if (!res) return fallback;
    DXGI_FORMAT fmt = res->GetDesc().Format;
    if (fmt == DXGI_FORMAT_R32_TYPELESS || fmt == DXGI_FORMAT_D32_FLOAT) return DXGI_FORMAT_R32_FLOAT;
    if (fmt == DXGI_FORMAT_R16_TYPELESS) return DXGI_FORMAT_R16_FLOAT;
    return fmt;
}

struct BindlessTableBases {
    D3D12_GPU_DESCRIPTOR_HANDLE tex{};    // space1 (e.g. RtDxrContext::kBindlessTexBase = 8192)
    D3D12_GPU_DESCRIPTOR_HANDLE vb{};     // space2 (e.g. RtDxrContext::kBindlessGeoBase = 4096)
    D3D12_GPU_DESCRIPTOR_HANDLE ib{};     // space3 (e.g. RtDxrContext::kBindlessGeoBase = 4096)
    D3D12_GPU_DESCRIPTOR_HANDLE triMat{}; // space4 (e.g. RtDxrContext::kBindlessGeoBase = 4096)
};

void WriteWorldLightGridAndMetaSrvs(
    ID3D12Device* dev,
    const RtVolumetricsSceneBindings& bindings,
    ID3D12Resource* dummyBuf,
    ID3D12Resource* dummyUintTex,
    D3D12_CPU_DESCRIPTOR_HANDLE gridDst,
    D3D12_CPU_DESCRIPTOR_HANDLE matMetaDst) {
    const uint32_t gridCells = (std::max)(
        bindings.lightGridDesc.dimsAndMaxPerCell.x *
        bindings.lightGridDesc.dimsAndMaxPerCell.y *
        bindings.lightGridDesc.dimsAndMaxPerCell.z, 1u);
    const uint32_t cellStride = (std::max)(bindings.lightGridDesc.dimsAndMaxPerCell.w, 16u);
    const uint32_t totalUints = bindings.worldLightGridBuf ? (gridCells * cellStride) : 1u;
    WriteBufferSrv(dev, bindings.worldLightGridBuf ? bindings.worldLightGridBuf : dummyBuf, totalUints, 4u, gridDst);
    ID3D12Resource* metaRes = bindings.matMetaNgTex ? bindings.matMetaNgTex : dummyUintTex;
    WriteTex2DSrv(dev, metaRes, ResolveTexFormat(metaRes, DXGI_FORMAT_R32_UINT), matMetaDst);
}

struct TransientSlice {
    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
    uint32_t  stride    = 0;
    uint32_t  capacity  = 0;
    uint32_t* cursorPtr = nullptr;

    void Alloc(uint32_t count, D3D12_CPU_DESCRIPTOR_HANDLE& outCpu, D3D12_GPU_DESCRIPTOR_HANDLE& outGpu) {
        const uint32_t cur = cursorPtr ? *cursorPtr : 0u;
        outCpu.ptr = cpu.ptr + SIZE_T(cur) * stride;
        outGpu.ptr = gpu.ptr + UINT64(cur) * stride;
        if (cursorPtr) {
            *cursorPtr = cur + count;
        }
    }
};

} // namespace

// ----------------------------------------------------------------------------
// Pure Predicates & Preset Geometry Helpers
// ----------------------------------------------------------------------------
bool RtVolumetrics::HasActiveFroxelWork(const RtVolumetricsSettings& settings) {
    return settings.enabled && (
        settings.baseDensity > 1e-6f ||
        settings.localFogCount > 0u ||
        settings.smokeCount > 0u);
}

bool RtVolumetrics::HasActiveFroxelWork(
    const RtVolumetricsSettings& settings,
    const RtVolumetricsSceneBindings& bindings) {
    return HasActiveFroxelWork(settings) || (
        settings.enabled && (
            bindings.groundFogDesc.heightAndStrength.w > 0.5f ||
            bindings.windFluidDesc.heightAndStrength.w > 0.5f));
}

void RtVolumetrics::FroxelDimsForQuality(uint32_t qualityPreset, uint32_t& outW, uint32_t& outH, uint32_t& outD) {
    switch (qualityPreset) {
    case RT_QUALITY_PERF:
        outW = 128u; outH = 72u; outD = 48u;
        break;
    case RT_QUALITY_HIGH:
    case RT_QUALITY_OFFLINE:
        outW = 160u; outH = 90u; outD = 96u;
        break;
    case RT_QUALITY_BALANCED:
    default:
        outW = 160u; outH = 90u; outD = 64u;
        break;
    }
}

RtVolumetrics::RtVolumetrics() = default;

RtVolumetrics::~RtVolumetrics() {
    Shutdown();
}

// ----------------------------------------------------------------------------
// Lifecycle
// ----------------------------------------------------------------------------
bool RtVolumetrics::Initialize(
    ID3D12Device5* d3d12Device,
    ID3D11Device5* d3d11Device,
    const RtVolumetricsBytecode& bytecode) {
    Shutdown();
    m_lastError.clear();

    if (!d3d12Device) {
        m_lastError = "RtVolumetrics::Initialize: null D3D12Device5";
        return false;
    }

    m_device12 = d3d12Device;
    m_device11 = d3d11Device;

    // Verify TypedUAVLoadAdditionalFormats (required by RainCompositeCS reading RGBA16F g_ioCompositeHdr)
    D3D12_FEATURE_DATA_D3D12_OPTIONS d3d12Opts{};
    if (SUCCEEDED(m_device12->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &d3d12Opts, sizeof(d3d12Opts)))) {
        m_typedUavLoadSupported = (d3d12Opts.TypedUAVLoadAdditionalFormats == TRUE);
    } else {
        m_typedUavLoadSupported = false;
    }
    if (!m_typedUavLoadSupported) {
        m_lastError = "RtVolumetrics::Initialize: adapter lacks TypedUAVLoadAdditionalFormats (RGBA16F UAV load required)";
        return false;
    }

    if (!CreateRootSignaturesAndPsos(bytecode))
        return false;

    if (!CreateDescriptorArena(m_descriptorsPerRingSlot * RT_FRAME_RING_SLOTS)) {
        m_lastError = "RtVolumetrics::Initialize: failed to create fallback descriptor arena";
        return false;
    }

    if (!EnsureDummyResources()) {
        m_lastError = "RtVolumetrics::Initialize: failed to create dummy resources";
        return false;
    }

    // Allocate persistent 3-slot x 2-slice upload CBs (prevents SyncA/SyncB & DebrisSim/RainDebris CBV races!)
    m_froxelCbSliceStride     = AlignUp(uint32_t(sizeof(RtFroxelParamsCb)), 256u);
    m_rainDebrisCbSliceStride = AlignUp(uint32_t(sizeof(RtRainDebrisParamsCb)), 256u);
    const uint32_t froxelCbBytes = m_froxelCbSliceStride * 2u;     // slice 0 = Sync A Smoke, slice 1 = Sync B Froxels
    const uint32_t rainCbBytes   = m_rainDebrisCbSliceStride * 2u; // slice 0 = DebrisSim, slice 1 = Rain+DebrisComposite
    for (uint32_t s = 0; s < RT_FRAME_RING_SLOTS; ++s) {
        if (!CreateBuffer(m_device12.Get(), froxelCbBytes, D3D12_HEAP_TYPE_UPLOAD,
                          D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, m_froxelCbUpload[s]) ||
            !CreateBuffer(m_device12.Get(), rainCbBytes, D3D12_HEAP_TYPE_UPLOAD,
                          D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, m_rainDebrisCbUpload[s])) {
            m_lastError = "RtVolumetrics::Initialize: failed to create CB upload ring";
            Shutdown();
            return false;
        }
        D3D12_RANGE emptyRead{0, 0};
        void* pF = nullptr;
        void* pR = nullptr;
        if (FAILED(m_froxelCbUpload[s]->Map(0, &emptyRead, &pF)) ||
            FAILED(m_rainDebrisCbUpload[s]->Map(0, &emptyRead, &pR))) {
            m_lastError = "RtVolumetrics::Initialize: failed to map CB upload ring";
            Shutdown();
            return false;
        }
        m_froxelCbMapped[s] = static_cast<uint8_t*>(pF);
        m_rainDebrisCbMapped[s] = static_cast<uint8_t*>(pR);
    }

    // 16 B zero upload buffer used for GPU counter resets (visible rain / debris counts)
    if (!CreateBuffer(m_device12.Get(), 256u, D3D12_HEAP_TYPE_UPLOAD,
                      D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, m_zeroClearUploadBuf)) {
        m_lastError = "RtVolumetrics::Initialize: failed to create zero-clear upload buffer";
        Shutdown();
        return false;
    }
    {
        D3D12_RANGE r{0, 0};
        void* ptr = nullptr;
        if (SUCCEEDED(m_zeroClearUploadBuf->Map(0, &r, &ptr))) {
            std::memset(ptr, 0, 256);
            m_zeroClearUploadBuf->Unmap(0, nullptr);
        }
    }

    m_initialized = true;
    return true;
}

void RtVolumetrics::OnResize(uint32_t renderWidth, uint32_t renderHeight) {
    if (renderWidth == 0 || renderHeight == 0)
        return;
    if (renderWidth == m_renderW && renderHeight == m_renderH)
        return;
    m_renderW = renderWidth;
    m_renderH = renderHeight;
    m_historyValid = false;

    // Tile bins depend on screen resolution; defer-release so in-flight cmdlists stay valid
    RetireObject(m_rainTileCountBuf.Get(), false);
    RetireObject(m_rainTileListBuf.Get(), false);
    m_rainTileCountBuf.Reset();
    m_rainTileListBuf.Reset();
    m_rainTileW = m_rainTileH = 0;

    RetireObject(m_debrisTileCountBuf.Get(), false);
    RetireObject(m_debrisTileListBuf.Get(), false);
    m_debrisTileCountBuf.Reset();
    m_debrisTileListBuf.Reset();
    m_debrisTileW = m_debrisTileH = 0;
}

void RtVolumetrics::OnMapUnloaded() {
    m_historyValid = false;
    m_rainNeedsReset = true;
    m_debrisNeedsReset = true;
    ReleaseSmokeAtlasResources(false);
}

void RtVolumetrics::RetireObject(ID3D12Pageable* obj, bool immediate) {
    if (!obj || immediate)
        return;
    m_retiredObjects[m_currentRingSlot % RT_FRAME_RING_SLOTS].push_back(obj);
}

void RtVolumetrics::FlushRetiredResources(uint32_t ringSlot) {
    m_currentRingSlot = ringSlot % RT_FRAME_RING_SLOTS;
    m_retiredObjects[m_currentRingSlot].clear();
}

void RtVolumetrics::Shutdown() {
    for (uint32_t s = 0; s < RT_FRAME_RING_SLOTS; ++s) {
        m_retiredObjects[s].clear();
        if (m_froxelCbUpload[s] && m_froxelCbMapped[s]) {
            m_froxelCbUpload[s]->Unmap(0, nullptr);
        }
        if (m_rainDebrisCbUpload[s] && m_rainDebrisCbMapped[s]) {
            m_rainDebrisCbUpload[s]->Unmap(0, nullptr);
        }
        m_froxelCbMapped[s] = nullptr;
        m_rainDebrisCbMapped[s] = nullptr;
        m_froxelCbUpload[s].Reset();
        m_rainDebrisCbUpload[s].Reset();
    }

    ReleaseFroxelResources(true);
    ReleaseSmokeAtlasResources(true);
    ReleaseRainResources(true);
    ReleaseDebrisResources(true);

    m_fogNoiseUpload.Reset();
    m_fogNoise3D.Reset();
    m_fogNoiseUploaded = false;

    m_zeroClearUploadBuf.Reset();
    m_dummyTex2D.Reset();
    m_dummyTex2DR32.Reset();
    m_dummyTex2DRg.Reset();
    m_dummyTex2DUint.Reset();
    m_dummyTex3D.Reset();
    m_dummyStructBuf.Reset();
    m_descArena = {};

    m_psoSmokeVolumeLight.Reset();
    m_psoBuildFroxelHiZ.Reset();
    m_psoFroxelDensity.Reset();
    m_psoFroxelLightInject.Reset();
    m_psoFroxelIntegrate.Reset();
    m_psoFroxelComposite.Reset();
    m_psoRainSimAndCull.Reset();
    m_psoRainTileBin.Reset();
    m_psoRainComposite.Reset();
    m_psoDebrisSimAndEmit.Reset();
    m_psoDebrisTileBin.Reset();
    m_psoDebrisComposite.Reset();
    m_froxelRootSig.Reset();
    m_rainDebrisRootSig.Reset();

    m_device11.Reset();
    m_device12.Reset();
    m_initialized = false;
}

bool RtVolumetrics::CreateRootSignaturesAndPsos(const RtVolumetricsBytecode& bc) {
    if (!CreateComputeRootSignature(m_device12.Get(), kFroxelSrvCount, kFroxelUavCount, m_froxelRootSig, m_lastError))
        return false;
    if (!CreateComputeRootSignature(m_device12.Get(), kRainDebrisSrvCount, kRainDebrisUavCount, m_rainDebrisRootSig, m_lastError))
        return false;

    if (bc.HasFroxelCore()) {
        if (!CreateComputePso(m_device12.Get(), m_froxelRootSig.Get(), bc.smokeVolumeLightCs, m_psoSmokeVolumeLight) ||
            !CreateComputePso(m_device12.Get(), m_froxelRootSig.Get(), bc.buildFroxelHiZCs, m_psoBuildFroxelHiZ) ||
            !CreateComputePso(m_device12.Get(), m_froxelRootSig.Get(), bc.froxelDensityCs, m_psoFroxelDensity) ||
            !CreateComputePso(m_device12.Get(), m_froxelRootSig.Get(), bc.froxelLightInjectCs, m_psoFroxelLightInject) ||
            !CreateComputePso(m_device12.Get(), m_froxelRootSig.Get(), bc.froxelIntegrateCs, m_psoFroxelIntegrate) ||
            !CreateComputePso(m_device12.Get(), m_froxelRootSig.Get(), bc.froxelCompositeCs, m_psoFroxelComposite)) {
            m_lastError = "RtVolumetrics: failed creating froxel compute PSOs";
            return false;
        }
    }

    if (bc.HasRainDebris()) {
        if (!CreateComputePso(m_device12.Get(), m_rainDebrisRootSig.Get(), bc.rainSimAndCullCs, m_psoRainSimAndCull) ||
            !CreateComputePso(m_device12.Get(), m_rainDebrisRootSig.Get(), bc.rainTileBinCs, m_psoRainTileBin) ||
            !CreateComputePso(m_device12.Get(), m_rainDebrisRootSig.Get(), bc.rainCompositeCs, m_psoRainComposite) ||
            !CreateComputePso(m_device12.Get(), m_rainDebrisRootSig.Get(), bc.debrisSimAndEmitCs, m_psoDebrisSimAndEmit) ||
            !CreateComputePso(m_device12.Get(), m_rainDebrisRootSig.Get(), bc.debrisTileBinCs, m_psoDebrisTileBin) ||
            !CreateComputePso(m_device12.Get(), m_rainDebrisRootSig.Get(), bc.debrisCompositeCs, m_psoDebrisComposite)) {
            m_lastError = "RtVolumetrics: failed creating rain/debris compute PSOs";
            return false;
        }
    }
    return true;
}

bool RtVolumetrics::CreateDescriptorArena(uint32_t totalDescriptors) {
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.NumDescriptors = totalDescriptors;
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(m_device12->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_descArena.heap))))
        return false;
    m_descArena.descriptorSize = m_device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_descArena.capacity = totalDescriptors;
    m_descArena.cursor = 0;
    m_descArena.cpuStart = m_descArena.heap->GetCPUDescriptorHandleForHeapStart();
    m_descArena.gpuStart = m_descArena.heap->GetGPUDescriptorHandleForHeapStart();
    return true;
}

void RtVolumetrics::ResetRingDescriptors(uint32_t ringSlot) {
    m_descArena.cursor = (ringSlot % RT_FRAME_RING_SLOTS) * m_descriptorsPerRingSlot;
}

void RtVolumetrics::AllocTable(uint32_t count, D3D12_CPU_DESCRIPTOR_HANDLE& outCpu, D3D12_GPU_DESCRIPTOR_HANDLE& outGpu) {
    outCpu.ptr = m_descArena.cpuStart.ptr + SIZE_T(m_descArena.cursor) * m_descArena.descriptorSize;
    outGpu.ptr = m_descArena.gpuStart.ptr + UINT64(m_descArena.cursor) * m_descArena.descriptorSize;
    m_descArena.cursor += count;
}

bool RtVolumetrics::EnsureDummyResources() {
    if (!CreateTexture2D(m_device12.Get(), 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_dummyTex2D))
        return false;
    if (!CreateTexture2D(m_device12.Get(), 1u, 1u, DXGI_FORMAT_R32_FLOAT,
                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_dummyTex2DR32))
        return false;
    if (!CreateTexture2D(m_device12.Get(), 1u, 1u, DXGI_FORMAT_R16G16_FLOAT,
                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_dummyTex2DRg))
        return false;
    if (!CreateTexture2D(m_device12.Get(), 1u, 1u, DXGI_FORMAT_R32_UINT,
                         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON, m_dummyTex2DUint))
        return false;
    if (!CreateCommittedTexture3D(m_device12.Get(), 1u, 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_dummyTex3D))
        return false;
    if (!CreateBuffer(m_device12.Get(), 1024u, D3D12_HEAP_TYPE_DEFAULT,
                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_dummyStructBuf))
        return false;
    return true;
}

// ----------------------------------------------------------------------------
// Core Froxel Volumetrics Allocation (ID3D12Heap-Aliased Density <-> Integrated)
// ----------------------------------------------------------------------------
bool RtVolumetrics::EnsureCoreFroxelResources(uint32_t qualityPreset) {
    uint32_t w = 0, h = 0, d = 0;
    FroxelDimsForQuality(qualityPreset, w, h, d);
    if (m_vbufDensity && m_vbufIntegrated && m_vbufScatterHistory[0] &&
        m_froxelW == w && m_froxelH == h && m_froxelD == d) {
        return true;
    }

    ReleaseFroxelResources();

    const D3D12_RESOURCE_DESC froxelDesc = MakeTexture3DDesc(
        w, h, d, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

    // Try ID3D12Heap placement aliasing: VBufferDensity and VBufferIntegrated have
    // strictly disjoint lifetimes (Density dies before FroxelIntegrateCS writes Integrated).
    // Cuts 160x90x128 froxels from 56.25 MiB (4x) to 42.19 MiB (3x), and 160x90x64 to 21.09 MiB.
    const D3D12_RESOURCE_ALLOCATION_INFO allocInfo = m_device12->GetResourceAllocationInfo(0, 1, &froxelDesc);
    D3D12_HEAP_DESC heapDesc{};
    heapDesc.SizeInBytes = allocInfo.SizeInBytes;
    heapDesc.Alignment = allocInfo.Alignment;
    heapDesc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    heapDesc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;

    bool placedOk = false;
    if (SUCCEEDED(m_device12->CreateHeap(&heapDesc, IID_PPV_ARGS(&m_froxelAliasHeap)))) {
        if (SUCCEEDED(m_device12->CreatePlacedResource(
                m_froxelAliasHeap.Get(), 0, &froxelDesc, D3D12_RESOURCE_STATE_COMMON,
                nullptr, IID_PPV_ARGS(&m_vbufDensity))) &&
            SUCCEEDED(m_device12->CreatePlacedResource(
                m_froxelAliasHeap.Get(), 0, &froxelDesc, D3D12_RESOURCE_STATE_COMMON,
                nullptr, IID_PPV_ARGS(&m_vbufIntegrated)))) {
            placedOk = true;
            m_froxelsAliased = true;
        }
    }

    if (!placedOk) {
        m_vbufDensity.Reset();
        m_vbufIntegrated.Reset();
        m_froxelAliasHeap.Reset();
        m_froxelsAliased = false;
        if (!CreateCommittedTexture3D(m_device12.Get(), w, h, d, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_vbufDensity) ||
            !CreateCommittedTexture3D(m_device12.Get(), w, h, d, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_vbufIntegrated)) {
            m_lastError = "RtVolumetrics: failed allocating VBufferDensity/VBufferIntegrated";
            ReleaseFroxelResources();
            return false;
        }
    }

    for (uint32_t i = 0; i < 2; ++i) {
        if (!CreateCommittedTexture3D(m_device12.Get(), w, h, d, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_vbufScatterHistory[i])) {
            m_lastError = "RtVolumetrics: failed allocating VBufferScatterHistory";
            ReleaseFroxelResources();
            return false;
        }
    }

    if (!CreateTexture2D(m_device12.Get(), w, h, DXGI_FORMAT_R32_FLOAT,
                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, m_froxelHiZ)) {
        m_lastError = "RtVolumetrics: failed allocating froxelHiZ";
        ReleaseFroxelResources();
        return false;
    }

    m_activeQuality = qualityPreset;
    m_froxelW = w;
    m_froxelH = h;
    m_froxelD = d;
    m_historyValid = false;
    return true;
}

void RtVolumetrics::ReleaseFroxelResources(bool immediate) {
    RetireObject(m_froxelHiZ.Get(), immediate);
    RetireObject(m_vbufScatterHistory[0].Get(), immediate);
    RetireObject(m_vbufScatterHistory[1].Get(), immediate);
    RetireObject(m_vbufDensity.Get(), immediate);
    RetireObject(m_vbufIntegrated.Get(), immediate);
    RetireObject(m_froxelAliasHeap.Get(), immediate);
    m_froxelHiZ.Reset();
    m_vbufScatterHistory[0].Reset();
    m_vbufScatterHistory[1].Reset();
    m_vbufDensity.Reset();
    m_vbufIntegrated.Reset();
    m_froxelAliasHeap.Reset();
    m_froxelW = m_froxelH = m_froxelD = 0;
    m_activeQuality = UINT32_MAX;
    m_froxelsAliased = false;
    m_historyValid = false;
    m_froxelsRanThisFrame = false;
    m_froxelsRanFrameIdx = UINT32_MAX;
}

bool RtVolumetrics::EnsureFogNoiseTexture(ID3D12GraphicsCommandList4* cmdList) {
    if (m_fogNoiseUploaded && m_fogNoise3D)
        return true;

    if (!m_fogNoise3D) {
        if (!CreateCommittedTexture3D(m_device12.Get(), kFogNoiseDim, kFogNoiseDim, kFogNoiseDim,
                                      DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_NONE,
                                      D3D12_RESOURCE_STATE_COPY_DEST, m_fogNoise3D)) {
            return false;
        }
    }

    D3D12_RESOURCE_DESC dstDesc = m_fogNoise3D->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT numRows = 0;
    UINT64 rowSize = 0, totalBytes = 0;
    m_device12->GetCopyableFootprints(&dstDesc, 0, 1, 0, &footprint, &numRows, &rowSize, &totalBytes);

    if (!CreateBuffer(m_device12.Get(), totalBytes, D3D12_HEAP_TYPE_UPLOAD,
                      D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, m_fogNoiseUpload)) {
        return false;
    }

    D3D12_RANGE empty{0, 0};
    void* mapped = nullptr;
    if (FAILED(m_fogNoiseUpload->Map(0, &empty, &mapped)))
        return false;

    uint8_t* dst = static_cast<uint8_t*>(mapped);
    const uint64_t slicePitch = uint64_t(footprint.Footprint.RowPitch) * numRows;
    for (uint32_t z = 0; z < kFogNoiseDim; ++z) {
        const float fz = (float(z) + 0.5f) / float(kFogNoiseDim);
        for (uint32_t y = 0; y < kFogNoiseDim; ++y) {
            const float fy = (float(y) + 0.5f) / float(kFogNoiseDim);
            uint8_t* row = dst + footprint.Offset + slicePitch * z + uint64_t(footprint.Footprint.RowPitch) * y;
            for (uint32_t x = 0; x < kFogNoiseDim; ++x) {
                const float fx = (float(x) + 0.5f) / float(kFogNoiseDim);
                float n = 0.50f * TileableValueNoise3D(fx, fy, fz, 4)
                        + 0.30f * TileableValueNoise3D(fx, fy, fz, 8)
                        + 0.20f * TileableValueNoise3D(fx, fy, fz, 16);
                row[x] = uint8_t(std::clamp(int(std::lround(n * 255.0f)), 0, 255));
            }
        }
    }
    m_fogNoiseUpload->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = m_fogNoiseUpload.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLoc.PlacedFootprint = footprint;

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = m_fogNoise3D.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = 0;

    cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
    auto b = TransitionBarrier(m_fogNoise3D.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    cmdList->ResourceBarrier(1, &b);

    m_fogNoiseUploaded = true;
    return true;
}

// ----------------------------------------------------------------------------
// Sync A Lazy SmokeDirectAtlas (256x128 RGBA16F, D3D11 SHARED_NTHANDLE Texture2D)
// ----------------------------------------------------------------------------
bool RtVolumetrics::EnsureSmokeAtlasResources() {
    if (m_smokeDirectUav12 && (!m_device11 || m_smokeDirectShared12))
        return true;

    if (!CreateTexture2D(m_device12.Get(), kSmokeAtlasWidth, kSmokeAtlasHeight,
                         DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                         D3D12_RESOURCE_STATE_COMMON, m_smokeDirectUav12)) {
        m_lastError = "RtVolumetrics: failed creating DX12 SmokeDirectAtlas UAV";
        return false;
    }

    // Strictly Texture2D-only SHARED_NTHANDLE (matching EnvironmentRaySun.cpp & #49/#52)
    if (m_device11) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kSmokeAtlasWidth;
        td.Height = kSmokeAtlasHeight;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

        if (FAILED(m_device11->CreateTexture2D(&td, nullptr, &m_smokeDirectShared11)) ||
            FAILED(m_device11->CreateShaderResourceView(m_smokeDirectShared11.Get(), nullptr, &m_smokeDirectSrv11))) {
            ReleaseSmokeAtlasResources();
            m_lastError = "RtVolumetrics: failed creating D3D11 shared SmokeDirectAtlas";
            return false;
        }

        ComPtr<IDXGIResource1> dxgiRes;
        if (FAILED(m_smokeDirectShared11.As(&dxgiRes)) ||
            FAILED(dxgiRes->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &m_smokeSharedHandle)) ||
            FAILED(m_device12->OpenSharedHandle(m_smokeSharedHandle, IID_PPV_ARGS(&m_smokeDirectShared12)))) {
            ReleaseSmokeAtlasResources();
            m_lastError = "RtVolumetrics: failed opening SmokeDirectAtlas NT handle on D3D12";
            return false;
        }
    }
    return true;
}

void RtVolumetrics::ReleaseSmokeAtlasResources(bool immediate) {
    RetireObject(m_smokeDirectUav12.Get(), immediate);
    RetireObject(m_smokeDirectShared12.Get(), immediate);
    m_smokeDirectUav12.Reset();
    m_smokeDirectShared12.Reset();
    m_smokeDirectSrv11.Reset();
    m_smokeDirectShared11.Reset();
    if (m_smokeSharedHandle) {
        CloseHandle(m_smokeSharedHandle);
        m_smokeSharedHandle = nullptr;
    }
    m_smokeIdleFrames = 0;
}

// ----------------------------------------------------------------------------
// Sync B Lazy Rain & Debris Resource Pools (0 MiB when disabled)
// ----------------------------------------------------------------------------
bool RtVolumetrics::EnsureRainResources(uint32_t renderWidth, uint32_t renderHeight) {
    const uint32_t tileW = DivUp((std::max)(renderWidth, 1u), kScreenTileSize);
    const uint32_t tileH = DivUp((std::max)(renderHeight, 1u), kScreenTileSize);
    const uint32_t numTiles = tileW * tileH;

    if (!m_rainDropPoolBuf) {
        if (!CreateBuffer(m_device12.Get(), uint64_t(kMaxRainDrops) * sizeof(RtRainDropGpu),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_rainDropPoolBuf) ||
            !CreateBuffer(m_device12.Get(), uint64_t(kMaxVisibleRainDrops) * sizeof(RtRainVisibleGpu),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_rainVisibleBuf) ||
            !CreateBuffer(m_device12.Get(), uint64_t(kMaxRainSplashes) * sizeof(RtRainSplashGpu),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_rainSplashBuf) ||
            !CreateBuffer(m_device12.Get(), 256u,
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_rainCounterBuf)) {
            ReleaseRainResources();
            m_lastError = "RtVolumetrics: failed allocating rain GPU pool";
            return false;
        }
        m_rainNeedsReset = true;
    }

    if (!m_rainTileCountBuf || m_rainTileW != tileW || m_rainTileH != tileH) {
        m_rainTileCountBuf.Reset();
        m_rainTileListBuf.Reset();
        if (!CreateBuffer(m_device12.Get(), uint64_t(numTiles) * sizeof(uint32_t),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_rainTileCountBuf) ||
            !CreateBuffer(m_device12.Get(), uint64_t(numTiles) * kMaxRainPerTile * sizeof(uint32_t),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_rainTileListBuf)) {
            ReleaseRainResources();
            m_lastError = "RtVolumetrics: failed allocating rain screen tile bins";
            return false;
        }
        m_rainTileW = tileW;
        m_rainTileH = tileH;
    }
    return true;
}

void RtVolumetrics::ReleaseRainResources(bool immediate) {
    RetireObject(m_rainDropPoolBuf.Get(), immediate);
    RetireObject(m_rainVisibleBuf.Get(), immediate);
    RetireObject(m_rainSplashBuf.Get(), immediate);
    RetireObject(m_rainCounterBuf.Get(), immediate);
    RetireObject(m_rainTileCountBuf.Get(), immediate);
    RetireObject(m_rainTileListBuf.Get(), immediate);
    m_rainDropPoolBuf.Reset();
    m_rainVisibleBuf.Reset();
    m_rainSplashBuf.Reset();
    m_rainCounterBuf.Reset();
    m_rainTileCountBuf.Reset();
    m_rainTileListBuf.Reset();
    m_rainTileW = m_rainTileH = 0;
    m_rainNeedsReset = true;
    m_rainIdleFrames = 0;
}

bool RtVolumetrics::EnsureDebrisResources(uint32_t renderWidth, uint32_t renderHeight, bool needBlas) {
    const uint32_t tileW = DivUp((std::max)(renderWidth, 1u), kScreenTileSize);
    const uint32_t tileH = DivUp((std::max)(renderHeight, 1u), kScreenTileSize);
    const uint32_t numTiles = tileW * tileH;

    if (!m_debrisParticleBuf) {
        if (!CreateBuffer(m_device12.Get(), uint64_t(kMaxDebrisParticles) * sizeof(RtDebrisParticleGpu),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_debrisParticleBuf) ||
            !CreateBuffer(m_device12.Get(), uint64_t(kMaxDebrisTris) * sizeof(RtDebrisScreenTriGpu),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_debrisScreenTriBuf) ||
            !CreateBuffer(m_device12.Get(), uint64_t(kMaxDebrisBlasVerts) * sizeof(RayVertex),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_debrisBlasVertsBuf) ||
            !CreateBuffer(m_device12.Get(), 256u,
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_debrisCounterBuf)) {
            ReleaseDebrisResources();
            m_lastError = "RtVolumetrics: failed allocating debris GPU pool";
            return false;
        }
        m_debrisNeedsReset = true;
    }

    if (!m_debrisTileCountBuf || m_debrisTileW != tileW || m_debrisTileH != tileH) {
        m_debrisTileCountBuf.Reset();
        m_debrisTileListBuf.Reset();
        if (!CreateBuffer(m_device12.Get(), uint64_t(numTiles) * sizeof(uint32_t),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_debrisTileCountBuf) ||
            !CreateBuffer(m_device12.Get(), uint64_t(numTiles) * kMaxDebrisPerTile * sizeof(uint32_t),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_debrisTileListBuf)) {
            ReleaseDebrisResources();
            m_lastError = "RtVolumetrics: failed allocating debris screen tile bins";
            return false;
        }
        m_debrisTileW = tileW;
        m_debrisTileH = tileH;
    }

    if (needBlas && !m_debrisBlasBuf) {
        D3D12_RAYTRACING_GEOMETRY_DESC geom{};
        geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geom.Triangles.VertexCount = kMaxDebrisBlasVerts;
        geom.Triangles.VertexBuffer.StartAddress = m_debrisBlasVertsBuf->GetGPUVirtualAddress();
        geom.Triangles.VertexBuffer.StrideInBytes = sizeof(RayVertex);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        inputs.NumDescs = 1;
        inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.pGeometryDescs = &geom;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
        m_device12->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);

        if (!CreateBuffer(m_device12.Get(), prebuild.ResultDataMaxSizeInBytes,
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, m_debrisBlasBuf) ||
            !CreateBuffer(m_device12.Get(), prebuild.ScratchDataSizeInBytes,
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, m_debrisBlasScratchBuf)) {
            m_debrisBlasBuf.Reset();
            m_debrisBlasScratchBuf.Reset();
            m_lastError = "RtVolumetrics: failed allocating optional debrisBlas";
            return false;
        }
    } else if (!needBlas && m_debrisBlasBuf) {
        m_debrisBlasBuf.Reset();
        m_debrisBlasScratchBuf.Reset();
    }
    return true;
}

void RtVolumetrics::ReleaseDebrisResources(bool immediate) {
    RetireObject(m_debrisParticleBuf.Get(), immediate);
    RetireObject(m_debrisScreenTriBuf.Get(), immediate);
    RetireObject(m_debrisBlasVertsBuf.Get(), immediate);
    RetireObject(m_debrisCounterBuf.Get(), immediate);
    RetireObject(m_debrisTileCountBuf.Get(), immediate);
    RetireObject(m_debrisTileListBuf.Get(), immediate);
    RetireObject(m_debrisBlasBuf.Get(), immediate);
    RetireObject(m_debrisBlasScratchBuf.Get(), immediate);
    m_debrisParticleBuf.Reset();
    m_debrisScreenTriBuf.Reset();
    m_debrisBlasVertsBuf.Reset();
    m_debrisCounterBuf.Reset();
    m_debrisTileCountBuf.Reset();
    m_debrisTileListBuf.Reset();
    m_debrisBlasBuf.Reset();
    m_debrisBlasScratchBuf.Reset();
    m_debrisTileW = m_debrisTileH = 0;
    m_debrisNeedsReset = true;
    m_debrisIdleFrames = 0;
}

void RtVolumetrics::TickIdleEviction(bool volumetricsActive, bool smokeActive, bool rainActive, bool debrisActive) {
    if (volumetricsActive) {
        m_froxelIdleFrames = 0;
    } else if ((m_vbufDensity || m_vbufScatterHistory[0]) && ++m_froxelIdleFrames >= kVolumetricsIdleEvictFrames) {
        ReleaseFroxelResources();
        m_froxelIdleFrames = 0;
    }

    if (smokeActive) {
        m_smokeIdleFrames = 0;
    } else if (m_smokeDirectUav12 && ++m_smokeIdleFrames >= kVolumetricsIdleEvictFrames) {
        ReleaseSmokeAtlasResources();
    }

    if (rainActive) {
        m_rainIdleFrames = 0;
    } else if (m_rainDropPoolBuf && ++m_rainIdleFrames >= kVolumetricsIdleEvictFrames) {
        ReleaseRainResources();
    }

    if (debrisActive) {
        m_debrisIdleFrames = 0;
    } else if (m_debrisParticleBuf && ++m_debrisIdleFrames >= kVolumetricsIdleEvictFrames) {
        ReleaseDebrisResources();
    }
}

// ----------------------------------------------------------------------------
// Constant Buffer Population
// ----------------------------------------------------------------------------
void RtVolumetrics::FillFroxelCb(
    RtFroxelParamsCb& cb,
    const RtLightingFrameParams& frameParams,
    const RtVolumetricsSettings& settings,
    const RtVolumetricsSceneBindings& bindings) const {
    cb = {};
    uint32_t flags = 0u;
    if (settings.enableParticleShadows) flags |= (1u << 0);
    if (settings.windRefitActive)       flags |= (1u << 1);
    if (bindings.glassDepthTex && bindings.glassLitHdrTex) flags |= (1u << 2);
    if (bindings.sceneHdrStageDTex)     flags |= (1u << 3);
    const bool settingsChanged =
        (m_lastBaseDensity < 0.0f) ||
        (std::fabs(settings.baseDensity - m_lastBaseDensity) > 1e-5f) ||
        (m_lastLightScatterIntensity < 0.0f) ||
        (std::fabs(settings.lightScatterIntensity - m_lastLightScatterIntensity) > 1e-4f) ||
        (settings.lightShaftsEnabled != m_lastLightShaftsEnabled) ||
        (settings.alyxFogStyle != m_lastAlyxFogStyle);
    const bool historyValidNow = m_historyValid && !settingsChanged &&
                                 ((frameParams.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) == 0u);
    if (historyValidNow)                flags |= (1u << 4);
    if (settings.lightShaftsEnabled)    flags |= (1u << 5); // kFroxelFlagLightShafts
    if (settings.alyxFogStyle)          flags |= (1u << 6); // kFroxelFlagAlyxStyle

    cb.froxelDimsAndFlags = {m_froxelW, m_froxelH, m_froxelD, flags};
    cb.depthRangeAndTemporal = {
        (std::max)(settings.zNear, 1.0f),
        (std::max)(settings.zFar, settings.zNear + 64.0f),
        historyValidNow ? std::clamp(settings.temporalAlpha, 0.05f, 1.0f) : 1.0f,
        float(std::clamp(settings.offlineFroxelSpp, 4u, 8u))
    };
    cb.fogHeightAndDensity = {
        (std::max)(settings.baseDensity, 0.0f),
        settings.baseHeight,
        (std::max)(settings.heightFalloff, 0.0f),
        (std::max)(settings.extinctionScale, 1.0f)
    };
    cb.fogAlbedoAndDistFade = {
        settings.fogAlbedo.x, settings.fogAlbedo.y, settings.fogAlbedo.z,
        (std::max)(settings.startFadeDist, 1.0f)
    };
    cb.phaseAndDoorway = {
        settings.mieForwardG,
        settings.mieBackG,
        settings.mieForwardWeight,
        settings.doorwayPortalBoost
    };
    cb.noiseScaleAndScroll = {
        settings.worldNoiseScale,
        settings.noiseStrength,
        settings.windScrollSpeed,
        settings.localLightPhaseG
    };
    const uint32_t tileW = DivUp((std::max)(frameParams.renderDims.x, 1u), kScreenTileSize);
    const uint32_t tileH = DivUp((std::max)(frameParams.renderDims.y, 1u), kScreenTileSize);
    cb.countsAndTile = {
        (std::min)(settings.localFogCount, kMaxLocalFogVolumes),
        (std::min)(settings.smokeCount, RT_MAX_SMOKES),
        tileW,
        tileH
    };
    cb.airAmbient = bindings.airAmbientDesc;
    cb.lightGrid = bindings.lightGridDesc;
    // Pack lightScatterIntensity into unused RtWorldLightGridDesc::flagsAndCount.z (bit0 in .w marks valid, zero CBV size change!)
    const float scatterGain = std::clamp(settings.lightScatterIntensity, 0.0f, 8.0f);
    uint32_t scatterBits = 0u;
    std::memcpy(&scatterBits, &scatterGain, sizeof(uint32_t));
    cb.lightGrid.flagsAndCount.z = scatterBits;
    cb.lightGrid.flagsAndCount.w |= 1u;
    cb.groundFogGrid = bindings.groundFogDesc;
    cb.windFluidGrid = bindings.windFluidDesc;
    for (uint32_t i = 0; i < RT_MAX_SMOKES; ++i) cb.smokes[i] = settings.smokes[i];
    for (uint32_t i = 0; i < kMaxLocalFogVolumes; ++i) cb.localFogs[i] = settings.localFogs[i];
}

void RtVolumetrics::FillRainDebrisCb(
    RtRainDebrisParamsCb& cb,
    const RtLightingFrameParams& frameParams,
    const RtVolumetricsSettings& settings,
    const RtVolumetricsSceneBindings& bindings,
    bool resetRain,
    bool resetDebris) const {
    cb = {};
    const bool customRainOn = settings.rainEnabled && !settings.useExistingEngineRain;
    uint32_t flags = 0u;
    if (customRainOn)                   flags |= (1u << 0);
    if (settings.debrisEnabled)         flags |= (1u << 1);
    if (resetRain)                      flags |= (1u << 2);
    if (resetDebris)                    flags |= (1u << 3);
    if (settings.enableParticleShadows) flags |= (1u << 4);
    if (settings.windRefitActive)       flags |= (1u << 5);
    if (settings.buildDebrisBlas && m_debrisBlasBuf) flags |= (1u << 6);
    if (settings.rainEnabled)           flags |= (1u << 7); // Damp/wet darkening for ground-hugging leaves & newsprint
    const bool froxelValid = m_froxelsRanThisFrame &&
                             (m_froxelsRanFrameIdx == frameParams.renderDims.z) &&
                             HasActiveFroxelWork(settings, bindings) &&
                             (m_vbufIntegrated != nullptr);
    if (froxelValid) flags |= (1u << 8); // kRdFlagFroxelValid: fog.a is valid for THIS frame!

    // Throttle raw caller debrisCount (e.g. mirv_rt debris 0.5 -> 4096) to natural street spacing (~1024 across 1640^2 HU)
    // so wind-blown leaves & newspapers never carpet-pile in gutters or overflow screen tiles.
    const uint32_t effectiveDebris = settings.debrisEnabled
        ? std::clamp(settings.debrisCount / 4u, 128u, 1600u)
        : 0u;

    cb.countsAndFlags = {
        customRainOn ? (std::min)(settings.rainDropCount, kMaxRainDrops) : 0u,
        effectiveDebris,
        flags,
        kMaxVisibleRainDrops
    };
    cb.rainBoxAndSpeed = {580.0f, -220.0f, 640.0f, settings.rainFallSpeed};
    cb.rainVisualAndPhase = {settings.rainStreakLengthSec, settings.rainStreakWidthPx, 0.86f, -0.20f};
    cb.rainColorAndIntensity = {settings.rainTint.x, settings.rainTint.y, settings.rainTint.z, settings.rainBrightness};
    cb.debrisBoxAndWind = {820.0f, 115.0f, settings.gustTurbulence, settings.leafToPaperRatio};
    cb.debrisSizeAndLift = {settings.leafSize, settings.paperSize, 0.25f, 0.82f};

    const uint32_t tileW = DivUp((std::max)(frameParams.renderDims.x, 1u), kScreenTileSize);
    const uint32_t tileH = DivUp((std::max)(frameParams.renderDims.y, 1u), kScreenTileSize);
    float tileWf = 0.0f, tileHf = 0.0f;
    std::memcpy(&tileWf, &tileW, sizeof(float));
    std::memcpy(&tileHf, &tileH, sizeof(float));
    cb.froxelDepthAndTiles = {
        (std::max)(settings.zNear, 1.0f),
        (std::max)(settings.zFar, settings.zNear + 64.0f),
        tileWf,
        tileHf
    };
    cb.froxelDimsAndDebris = {m_froxelW, m_froxelH, m_froxelD, kMaxVisibleDebris};
    cb.airAmbient = bindings.airAmbientDesc;
    cb.lightGrid = bindings.lightGridDesc;
    cb.windFluidGrid = bindings.windFluidDesc;
}

// ----------------------------------------------------------------------------
// Helper to select active single shader-visible descriptor heap + transient slice
// ----------------------------------------------------------------------------
static TransientSlice PrepareDescriptorSlice(
    ID3D12GraphicsCommandList4* cmdList,
    const RtVolumetricsSceneBindings& bindings,
    ID3D12DescriptorHeap* fallbackHeap,
    D3D12_CPU_DESCRIPTOR_HANDLE fallbackCpu,
    D3D12_GPU_DESCRIPTOR_HANDLE fallbackGpu,
    uint32_t fallbackStride,
    uint32_t fallbackCap,
    uint32_t ringSlot,
    uint32_t perSlotCount,
    uint32_t frameIndex,
    uint32_t& lastFrameIndex,
    uint32_t& extCursor,
    uint32_t& fallbackCursor,
    BindlessTableBases& outBindless) {
    if (frameIndex != lastFrameIndex) {
        lastFrameIndex = frameIndex;
        extCursor = 0u;
        fallbackCursor = (ringSlot % RT_FRAME_RING_SLOTS) * perSlotCount;
    }
    TransientSlice slice{};
    if (bindings.bindlessHeap && bindings.transientCapacity >= 192u && bindings.descriptorSize > 0u) {
        ID3D12DescriptorHeap* heaps[1] = {bindings.bindlessHeap};
        cmdList->SetDescriptorHeaps(1, heaps);
        slice.cpu = bindings.transientCpuStart;
        slice.gpu = bindings.transientGpuStart;
        slice.stride = bindings.descriptorSize;
        slice.capacity = bindings.transientCapacity;
        slice.cursorPtr = &extCursor;

        const D3D12_GPU_DESCRIPTOR_HANDLE heapBase = bindings.bindlessHeapGpuStart.ptr
            ? bindings.bindlessHeapGpuStart
            : bindings.bindlessHeap->GetGPUDescriptorHandleForHeapStart();
        const D3D12_GPU_DESCRIPTOR_HANDLE geoBase = bindings.bindlessGeoGpuStart.ptr
            ? bindings.bindlessGeoGpuStart : heapBase;
        outBindless.tex    = bindings.bindlessTexGpuStart.ptr    ? bindings.bindlessTexGpuStart    : heapBase;
        outBindless.vb     = bindings.bindlessVbGpuStart.ptr     ? bindings.bindlessVbGpuStart     : geoBase;
        outBindless.ib     = bindings.bindlessIbGpuStart.ptr     ? bindings.bindlessIbGpuStart     : geoBase;
        outBindless.triMat = bindings.bindlessTriMatGpuStart.ptr ? bindings.bindlessTriMatGpuStart : geoBase;
    } else {
        ID3D12DescriptorHeap* heaps[1] = {fallbackHeap};
        cmdList->SetDescriptorHeaps(1, heaps);
        slice.cpu = fallbackCpu;
        slice.gpu = fallbackGpu;
        slice.stride = fallbackStride;
        slice.capacity = fallbackCap;
        slice.cursorPtr = &fallbackCursor;
        outBindless.tex = outBindless.vb = outBindless.ib = outBindless.triMat = fallbackGpu;
    }
    return slice;
}

// ----------------------------------------------------------------------------
// SYNC A: SmokeVolumeLightCS (16^3 x N_smokes -> 256x128 RGBA16F Texture2D)
// Leaves litOpaqueHdr strictly UNFOGGED through Sync A / Stage D!
// ----------------------------------------------------------------------------
bool RtVolumetrics::DispatchSyncA_SmokeDirectAtlas(
    ID3D12GraphicsCommandList4* cmdList,
    uint32_t ringSlot,
    const RtLightingFrameParams& frameParams,
    const RtVolumetricsSettings& settings,
    const RtVolumetricsSceneBindings& bindings) {
    if (!m_initialized || !cmdList || !m_psoSmokeVolumeLight)
        return false;

    const uint32_t smokeCount = (std::min)(settings.smokeCount, RT_MAX_SMOKES);
    if (smokeCount == 0u) {
        return true; // Zero GPU work when no CS2 smoke grenades are active
    }

    if (!EnsureSmokeAtlasResources())
        return false;

    const uint32_t slot = ringSlot % RT_FRAME_RING_SLOTS;
    m_currentRingSlot = slot;
    RtFroxelParamsCb cb{};
    FillFroxelCb(cb, frameParams, settings, bindings);
    // Slice 0 dedicated to Sync A SmokeVolumeLightCS (never overwritten by Sync B Froxels slice 1!)
    std::memcpy(m_froxelCbMapped[slot], &cb, sizeof(cb));

    BindlessTableBases bindless{};
    TransientSlice slice = PrepareDescriptorSlice(
        cmdList, bindings, m_descArena.heap.Get(), m_descArena.cpuStart, m_descArena.gpuStart,
        m_descArena.descriptorSize, m_descriptorsPerRingSlot, slot, m_descriptorsPerRingSlot,
        frameParams.renderDims.z, m_lastFrameIndex, m_extTransientCursor, m_descArena.cursor, bindless);

    // Populate space0 SRV table (t1..t21) + UAV table (u0..u5)
    D3D12_CPU_DESCRIPTOR_HANDLE srvCpu{}, uavCpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpu{}, uavGpu{};
    slice.Alloc(kFroxelSrvCount, srvCpu, srvGpu);
    slice.Alloc(kFroxelUavCount, uavCpu, uavGpu);

    auto srvAt = [&](uint32_t regMinus1) {
        return D3D12_CPU_DESCRIPTOR_HANDLE{srvCpu.ptr + SIZE_T(regMinus1) * slice.stride};
    };
    auto uavAt = [&](uint32_t reg) {
        return D3D12_CPU_DESCRIPTOR_HANDLE{uavCpu.ptr + SIZE_T(reg) * slice.stride};
    };

    WriteBufferSrv(m_device12.Get(), bindings.rayInstancesBuf ? bindings.rayInstancesBuf : m_dummyStructBuf.Get(),
                   bindings.rayInstancesBuf ? (std::max)(bindings.rayInstancesCount, 1u) : 1u, sizeof(RayInstanceInfo), srvAt(0));
    WriteBufferSrv(m_device12.Get(), bindings.rayMaterialsBuf ? bindings.rayMaterialsBuf : m_dummyStructBuf.Get(),
                   bindings.rayMaterialsBuf ? (std::max)(bindings.rayMaterialsCount, 1u) : 1u, sizeof(RayMaterial), srvAt(1));
    WriteBufferSrv(m_device12.Get(), bindings.unifiedLightsBuf ? bindings.unifiedLightsBuf : m_dummyStructBuf.Get(),
                   bindings.unifiedLightsBuf ? (std::max)(bindings.unifiedLightsCount, 1u) : 1u, sizeof(UnifiedLight), srvAt(2));
    WriteWorldLightGridAndMetaSrvs(m_device12.Get(), bindings, m_dummyStructBuf.Get(), m_dummyTex2DUint.Get(), srvAt(3), srvAt(4));
    for (uint32_t i = 0; i < 3; ++i) {
        WriteTex3DSrv(m_device12.Get(), bindings.airAmbientShTex[i] ? bindings.airAmbientShTex[i] : m_dummyTex3D.Get(),
                      DXGI_FORMAT_R16G16B16A16_FLOAT, srvAt(5 + i));
    }
    WriteTex3DSrv(m_device12.Get(), m_dummyTex3D.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, srvAt(8));
    for (uint32_t i = 9; i < kFroxelSrvCount; ++i) {
        if (i == 13 || i == 14 || i == 15) {
            WriteTex3DSrv(m_device12.Get(), m_dummyTex3D.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, srvAt(i));
        } else {
            WriteTex2DSrv(m_device12.Get(), m_dummyTex2D.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, srvAt(i));
        }
    }

    WriteTex2DUav(m_device12.Get(), m_smokeDirectUav12.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, uavAt(0));
    WriteTex2DUav(m_device12.Get(), m_dummyTex2DR32.Get(), DXGI_FORMAT_R32_FLOAT, uavAt(1));
    WriteTex3DUav(m_device12.Get(), m_dummyTex3D.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 1u, uavAt(2));
    WriteTex3DUav(m_device12.Get(), m_dummyTex3D.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 1u, uavAt(3));
    WriteTex3DUav(m_device12.Get(), m_dummyTex3D.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 1u, uavAt(4));
    WriteTex2DUav(m_device12.Get(), m_dummyTex2D.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, uavAt(5));

    auto toUav = TransitionBarrier(m_smokeDirectUav12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cmdList->ResourceBarrier(1, &toUav);

    cmdList->SetComputeRootSignature(m_froxelRootSig.Get());
    cmdList->SetPipelineState(m_psoSmokeVolumeLight.Get());
    cmdList->SetComputeRootConstantBufferView(kRootCbvFrame, bindings.frameParamsCbv);
    cmdList->SetComputeRootConstantBufferView(kRootCbvHdri, bindings.hdriParamsCbv);
    cmdList->SetComputeRootConstantBufferView(kRootCbvPass, m_froxelCbUpload[slot]->GetGPUVirtualAddress());
    cmdList->SetComputeRootShaderResourceView(kRootSrvTlas, bindings.tlasGpuVa);
    cmdList->SetComputeRootDescriptorTable(kRootTableSrvs, srvGpu);
    cmdList->SetComputeRootDescriptorTable(kRootTableUavs, uavGpu);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessTex, bindless.tex);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessVb, bindless.vb);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessIb, bindless.ib);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessMat, bindless.triMat);

    // 4x4x4 groups: X = 4 * smokeCount (16 voxels per smoke), Y = 4, Z = 4
    cmdList->Dispatch(4u * smokeCount, 4u, 4u);

    // Copy into D3D11-shared Texture2D (COMMON state on exit for cross-API fence handoff!)
    if (m_smokeDirectShared12) {
        D3D12_RESOURCE_BARRIER preCopy[2] = {
            TransitionBarrier(m_smokeDirectUav12.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
            TransitionBarrier(m_smokeDirectShared12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST)
        };
        cmdList->ResourceBarrier(2, preCopy);
        cmdList->CopyResource(m_smokeDirectShared12.Get(), m_smokeDirectUav12.Get());
        D3D12_RESOURCE_BARRIER postCopy[2] = {
            TransitionBarrier(m_smokeDirectUav12.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON),
            TransitionBarrier(m_smokeDirectShared12.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON)
        };
        cmdList->ResourceBarrier(2, postCopy);
    } else {
        auto toCommon = TransitionBarrier(m_smokeDirectUav12.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        cmdList->ResourceBarrier(1, &toCommon);
    }

    m_smokeIdleFrames = 0;
    return true;
}

// ----------------------------------------------------------------------------
// SYNC B: Unified Froxel Volumetrics + Exact MBOIT Smoke & Glass Composite
// ----------------------------------------------------------------------------
bool RtVolumetrics::DispatchSyncB_Froxels(
    ID3D12GraphicsCommandList4* cmdList,
    uint32_t ringSlot,
    const RtLightingFrameParams& frameParams,
    const RtVolumetricsSettings& settings,
    const RtVolumetricsSceneBindings& bindings) {
    m_froxelsRanThisFrame = false;
    m_froxelsRanFrameIdx = UINT32_MAX;
    if (!m_initialized || !cmdList || !m_psoFroxelComposite || !bindings.sceneDepthTex ||
        !bindings.litOpaqueHdrTex || !bindings.compositeHdrOutTex) {
        return false;
    }

    // #321 #3 true 0.00 ms / 0 MiB fast-path when fog/volumetrics are disabled or empty
    // (skip all froxel allocations, barriers, and compute dispatches completely!).
    const bool debugVolView = (frameParams.modeAndFlags.y == RT_DEBUG_FROXEL_VOLUMETRICS);
    if (!debugVolView && !HasActiveFroxelWork(settings, bindings)) {
        m_historyValid = false;
        m_lastBaseDensity = 0.0f;
        return true;
    }

    const uint32_t slot = ringSlot % RT_FRAME_RING_SLOTS;
    m_currentRingSlot = slot;
    if (!EnsureCoreFroxelResources(settings.qualityPreset))
        return false;
    if (!EnsureFogNoiseTexture(cmdList))
        return false;
    const uint32_t curHist  = m_historyIndex & 1u;
    const uint32_t prevHist = (m_historyIndex ^ 1u) & 1u;
    ID3D12Resource* scatterCur  = m_vbufScatterHistory[curHist].Get();
    ID3D12Resource* scatterPrev = m_vbufScatterHistory[prevHist].Get();

    RtFroxelParamsCb cb{};
    FillFroxelCb(cb, frameParams, settings, bindings);
    // Slice 1 dedicated to Sync B Froxels (disjoint from Sync A SmokeVolumeLightCS slice 0!)
    std::memcpy(m_froxelCbMapped[slot] + m_froxelCbSliceStride, &cb, sizeof(cb));
    const D3D12_GPU_VIRTUAL_ADDRESS froxelSyncBCbv =
        m_froxelCbUpload[slot]->GetGPUVirtualAddress() + m_froxelCbSliceStride;

    BindlessTableBases bindless{};
    TransientSlice slice = PrepareDescriptorSlice(
        cmdList, bindings, m_descArena.heap.Get(), m_descArena.cpuStart, m_descArena.gpuStart,
        m_descArena.descriptorSize, m_descriptorsPerRingSlot, slot, m_descriptorsPerRingSlot,
        frameParams.renderDims.z, m_lastFrameIndex, m_extTransientCursor, m_descArena.cursor, bindless);

    // Table A: BuildHiZ + Density + LightInject (reads scatterPrev, writes Density & scatterCur)
    D3D12_CPU_DESCRIPTOR_HANDLE srvCpuA{}, uavCpuA{};
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpuA{}, uavGpuA{};
    slice.Alloc(kFroxelSrvCount, srvCpuA, srvGpuA);
    slice.Alloc(kFroxelUavCount, uavCpuA, uavGpuA);

    auto writeCommonSrvs = [&](D3D12_CPU_DESCRIPTOR_HANDLE baseCpu, ID3D12Resource* scatterSrvRes) {
        auto at = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{baseCpu.ptr + SIZE_T(i) * slice.stride}; };
        WriteBufferSrv(m_device12.Get(), bindings.rayInstancesBuf ? bindings.rayInstancesBuf : m_dummyStructBuf.Get(),
                       bindings.rayInstancesBuf ? (std::max)(bindings.rayInstancesCount, 1u) : 1u, sizeof(RayInstanceInfo), at(0));
        WriteBufferSrv(m_device12.Get(), bindings.rayMaterialsBuf ? bindings.rayMaterialsBuf : m_dummyStructBuf.Get(),
                       bindings.rayMaterialsBuf ? (std::max)(bindings.rayMaterialsCount, 1u) : 1u, sizeof(RayMaterial), at(1));
        WriteBufferSrv(m_device12.Get(), bindings.unifiedLightsBuf ? bindings.unifiedLightsBuf : m_dummyStructBuf.Get(),
                       bindings.unifiedLightsBuf ? (std::max)(bindings.unifiedLightsCount, 1u) : 1u, sizeof(UnifiedLight), at(2));
        WriteWorldLightGridAndMetaSrvs(m_device12.Get(), bindings, m_dummyStructBuf.Get(), m_dummyTex2DUint.Get(), at(3), at(4));
        for (uint32_t i = 0; i < 3; ++i) {
            WriteTex3DSrv(m_device12.Get(), bindings.airAmbientShTex[i] ? bindings.airAmbientShTex[i] : m_dummyTex3D.Get(),
                          DXGI_FORMAT_R16G16B16A16_FLOAT, at(5 + i));
        }
        WriteTex3DSrv(m_device12.Get(), m_fogNoise3D.Get(), DXGI_FORMAT_R8_UNORM, at(8));
        ID3D12Resource* gfRes = bindings.groundFogFluidTex ? bindings.groundFogFluidTex : m_dummyTex2D.Get();
        WriteTex2DSrv(m_device12.Get(), gfRes, ResolveTexFormat(gfRes, DXGI_FORMAT_R16G16B16A16_FLOAT), at(9));
        ID3D12Resource* wfRes = bindings.windFluidTex ? bindings.windFluidTex : m_dummyTex2D.Get();
        WriteTex2DSrv(m_device12.Get(), wfRes, ResolveTexFormat(wfRes, DXGI_FORMAT_R16G16B16A16_FLOAT), at(10));
        WriteTex2DSrv(m_device12.Get(), bindings.sceneDepthTex, ResolveTexFormat(bindings.sceneDepthTex, DXGI_FORMAT_R32_FLOAT), at(11));
        WriteTex2DSrv(m_device12.Get(), m_froxelHiZ.Get(), DXGI_FORMAT_R32_FLOAT, at(12));
        WriteTex3DSrv(m_device12.Get(), m_vbufDensity.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, at(13));
        WriteTex3DSrv(m_device12.Get(), scatterSrvRes, DXGI_FORMAT_R16G16B16A16_FLOAT, at(14));
        WriteTex3DSrv(m_device12.Get(), m_vbufIntegrated.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, at(15));
        WriteTex2DSrv(m_device12.Get(), bindings.litOpaqueHdrTex, ResolveTexFormat(bindings.litOpaqueHdrTex, DXGI_FORMAT_R16G16B16A16_FLOAT), at(16));
        ID3D12Resource* stageDRes = bindings.sceneHdrStageDTex ? bindings.sceneHdrStageDTex : bindings.litOpaqueHdrTex;
        WriteTex2DSrv(m_device12.Get(), stageDRes, ResolveTexFormat(stageDRes, DXGI_FORMAT_R16G16B16A16_FLOAT), at(17));
        ID3D12Resource* smokeB0Res = bindings.smokeAbsorbanceTex ? bindings.smokeAbsorbanceTex : m_dummyTex2DR32.Get();
        WriteTex2DSrv(m_device12.Get(), smokeB0Res, ResolveTexFormat(smokeB0Res, DXGI_FORMAT_R32_FLOAT), at(18));
        ID3D12Resource* glassDRes = bindings.glassDepthTex ? bindings.glassDepthTex : m_dummyTex2DR32.Get();
        WriteTex2DSrv(m_device12.Get(), glassDRes, ResolveTexFormat(glassDRes, DXGI_FORMAT_R32_FLOAT), at(19));
        ID3D12Resource* glassLitRes = bindings.glassLitHdrTex ? bindings.glassLitHdrTex : m_dummyTex2D.Get();
        WriteTex2DSrv(m_device12.Get(), glassLitRes, ResolveTexFormat(glassLitRes, DXGI_FORMAT_R16G16B16A16_FLOAT), at(20));
    };

    writeCommonSrvs(srvCpuA, scatterPrev);

    auto uavAtA = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{uavCpuA.ptr + SIZE_T(i) * slice.stride}; };
    WriteTex2DUav(m_device12.Get(), m_dummyTex2D.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, uavAtA(0));
    WriteTex2DUav(m_device12.Get(), m_froxelHiZ.Get(), DXGI_FORMAT_R32_FLOAT, uavAtA(1));
    WriteTex3DUav(m_device12.Get(), m_vbufDensity.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, m_froxelD, uavAtA(2));
    WriteTex3DUav(m_device12.Get(), scatterCur, DXGI_FORMAT_R16G16B16A16_FLOAT, m_froxelD, uavAtA(3));
    WriteTex3DUav(m_device12.Get(), m_vbufIntegrated.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, m_froxelD, uavAtA(4));
    WriteTex2DUav(m_device12.Get(), bindings.compositeHdrOutTex,
                  ResolveTexFormat(bindings.compositeHdrOutTex, DXGI_FORMAT_R16G16B16A16_FLOAT), uavAtA(5));

    // Table B: FroxelIntegrateCS + FroxelCompositeCS (reads scatterCur on t15, writes Integrated & CompositeHdr)
    D3D12_CPU_DESCRIPTOR_HANDLE srvCpuB{};
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpuB{};
    slice.Alloc(kFroxelSrvCount, srvCpuB, srvGpuB);
    writeCommonSrvs(srvCpuB, scatterCur);

    cmdList->SetComputeRootSignature(m_froxelRootSig.Get());
    cmdList->SetComputeRootConstantBufferView(kRootCbvFrame, bindings.frameParamsCbv);
    cmdList->SetComputeRootConstantBufferView(kRootCbvHdri, bindings.hdriParamsCbv);
    cmdList->SetComputeRootConstantBufferView(kRootCbvPass, froxelSyncBCbv);
    cmdList->SetComputeRootShaderResourceView(kRootSrvTlas, bindings.tlasGpuVa);
    cmdList->SetComputeRootDescriptorTable(kRootTableSrvs, srvGpuA);
    cmdList->SetComputeRootDescriptorTable(kRootTableUavs, uavGpuA);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessTex, bindless.tex);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessVb, bindless.vb);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessIb, bindless.ib);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessMat, bindless.triMat);

    // Pass 1: BuildFroxelHiZCS
    {
        D3D12_RESOURCE_BARRIER b[3]{};
        UINT nb = 0;
        b[nb++] = TransitionBarrier(m_froxelHiZ.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (m_froxelsAliased) {
            b[nb++] = AliasingBarrier(m_vbufIntegrated.Get(), m_vbufDensity.Get());
        }
        b[nb++] = TransitionBarrier(m_vbufDensity.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(nb, b);

        cmdList->SetPipelineState(m_psoBuildFroxelHiZ.Get());
        cmdList->Dispatch(DivUp(m_froxelW, 8u), DivUp(m_froxelH, 8u), 1u);
    }

    // Pass 2: FroxelDensityCS
    {
        auto b = TransitionBarrier(m_froxelHiZ.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &b);

        cmdList->SetPipelineState(m_psoFroxelDensity.Get());
        cmdList->Dispatch(DivUp(m_froxelW, 4u), DivUp(m_froxelH, 4u), DivUp(m_froxelD, 4u));
    }

    // Pass 3: FroxelLightInjectCS (1-of-4 temporal checkerboard DXR sun/foliage/local + Air SH)
    {
        D3D12_RESOURCE_BARRIER b[3] = {
            TransitionBarrier(m_vbufDensity.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            TransitionBarrier(scatterCur, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(scatterPrev, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
        };
        cmdList->ResourceBarrier(3, b);

        cmdList->SetPipelineState(m_psoFroxelLightInject.Get());
        cmdList->Dispatch(DivUp(m_froxelW, 4u), DivUp(m_froxelH, 4u), DivUp(m_froxelD, 4u));
    }

    // Pass 4: FroxelIntegrateCS (VBufferDensity dies here -> alias barrier -> VBufferIntegrated!)
    {
        D3D12_RESOURCE_BARRIER b[4]{};
        UINT nb = 0;
        b[nb++] = TransitionBarrier(m_vbufDensity.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        if (m_froxelsAliased) {
            b[nb++] = AliasingBarrier(m_vbufDensity.Get(), m_vbufIntegrated.Get());
        }
        b[nb++] = TransitionBarrier(m_vbufIntegrated.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        b[nb++] = TransitionBarrier(scatterCur, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(nb, b);

        cmdList->SetComputeRootDescriptorTable(kRootTableSrvs, srvGpuB);
        cmdList->SetPipelineState(m_psoFroxelIntegrate.Get());
        cmdList->Dispatch(DivUp(m_froxelW, 8u), DivUp(m_froxelH, 8u), 1u);
    }

    // Pass 5: FroxelCompositeCS (Exact MBOIT Smoke + Architectural Glass Depth-Split Linear HDR)
    {
        auto b = TransitionBarrier(m_vbufIntegrated.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &b);

        cmdList->SetPipelineState(m_psoFroxelComposite.Get());
        cmdList->Dispatch(DivUp(frameParams.renderDims.x, 8u), DivUp(frameParams.renderDims.y, 8u), 1u);
    }

    // Return internal froxel resources cleanly to COMMON (keep VBufferIntegrated SRV if rain/debris follows, or return all to COMMON)
    {
        D3D12_RESOURCE_BARRIER endB[4] = {
            TransitionBarrier(m_froxelHiZ.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
            TransitionBarrier(scatterCur, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
            TransitionBarrier(scatterPrev, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
            TransitionBarrier(m_vbufIntegrated.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON)
        };
        cmdList->ResourceBarrier(4, endB);
    }

    m_historyIndex ^= 1u;
    m_historyValid = true;
    m_froxelsRanThisFrame = true;
    m_froxelsRanFrameIdx = frameParams.renderDims.z;
    m_froxelIdleFrames = 0;
    m_lastBaseDensity = settings.baseDensity;
    m_lastLightScatterIntensity = settings.lightScatterIntensity;
    m_lastLightShaftsEnabled = settings.lightShaftsEnabled;
    m_lastAlyxFogStyle = settings.alyxFogStyle;
    return true;
}

// ----------------------------------------------------------------------------
// SYNC B (Step 1): DebrisSimAndEmitCS + Optional debrisBlas Build (0x04)
// ----------------------------------------------------------------------------
bool RtVolumetrics::DispatchSyncB_DebrisSimAndBlas(
    ID3D12GraphicsCommandList4* cmdList,
    uint32_t ringSlot,
    const RtLightingFrameParams& frameParams,
    const RtVolumetricsSettings& settings,
    const RtVolumetricsSceneBindings& bindings) {
    m_debrisSimRanThisFrame = false;
    if (!m_initialized || !cmdList || !settings.debrisEnabled || !m_psoDebrisSimAndEmit)
        return true;

    if (!EnsureDebrisResources(frameParams.renderDims.x, frameParams.renderDims.y, settings.buildDebrisBlas))
        return false;

    const uint32_t slot = ringSlot % RT_FRAME_RING_SLOTS;
    m_currentRingSlot = slot;
    RtRainDebrisParamsCb cb{};
    FillRainDebrisCb(cb, frameParams, settings, bindings, false, m_debrisNeedsReset);
    // Slice 0 dedicated to DebrisSimAndBlas (never overwritten by RainAndDebrisComposite slice 1!)
    std::memcpy(m_rainDebrisCbMapped[slot], &cb, sizeof(cb));

    // Zero debris counters [0]=triCount, [1]=blasVertCount
    {
        auto b0 = TransitionBarrier(m_debrisCounterBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        cmdList->ResourceBarrier(1, &b0);
        cmdList->CopyBufferRegion(m_debrisCounterBuf.Get(), 0, m_zeroClearUploadBuf.Get(), 0, 16);
        D3D12_RESOURCE_BARRIER b1[5] = {
            TransitionBarrier(m_debrisCounterBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(m_debrisParticleBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(m_debrisScreenTriBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(m_debrisBlasVertsBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            TransitionBarrier(m_debrisTileCountBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        };
        cmdList->ResourceBarrier(5, b1);
    }

    BindlessTableBases bindless{};
    TransientSlice slice = PrepareDescriptorSlice(
        cmdList, bindings, m_descArena.heap.Get(), m_descArena.cpuStart, m_descArena.gpuStart,
        m_descArena.descriptorSize, m_descriptorsPerRingSlot, slot, m_descriptorsPerRingSlot,
        frameParams.renderDims.z, m_lastFrameIndex, m_extTransientCursor, m_descArena.cursor, bindless);

    D3D12_CPU_DESCRIPTOR_HANDLE srvCpu{}, uavCpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpu{}, uavGpu{};
    slice.Alloc(kRainDebrisSrvCount, srvCpu, srvGpu);
    slice.Alloc(kRainDebrisUavCount, uavCpu, uavGpu);

    auto srvAt = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{srvCpu.ptr + SIZE_T(i) * slice.stride}; };
    auto uavAt = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{uavCpu.ptr + SIZE_T(i) * slice.stride}; };

    WriteBufferSrv(m_device12.Get(), bindings.rayInstancesBuf ? bindings.rayInstancesBuf : m_dummyStructBuf.Get(),
                   bindings.rayInstancesBuf ? (std::max)(bindings.rayInstancesCount, 1u) : 1u, sizeof(RayInstanceInfo), srvAt(0));
    WriteBufferSrv(m_device12.Get(), bindings.rayMaterialsBuf ? bindings.rayMaterialsBuf : m_dummyStructBuf.Get(),
                   bindings.rayMaterialsBuf ? (std::max)(bindings.rayMaterialsCount, 1u) : 1u, sizeof(RayMaterial), srvAt(1));
    WriteBufferSrv(m_device12.Get(), bindings.unifiedLightsBuf ? bindings.unifiedLightsBuf : m_dummyStructBuf.Get(),
                   bindings.unifiedLightsBuf ? (std::max)(bindings.unifiedLightsCount, 1u) : 1u, sizeof(UnifiedLight), srvAt(2));
    WriteWorldLightGridAndMetaSrvs(m_device12.Get(), bindings, m_dummyStructBuf.Get(), m_dummyTex2DUint.Get(), srvAt(3), srvAt(4));
    for (uint32_t i = 0; i < 3; ++i) {
        WriteTex3DSrv(m_device12.Get(), bindings.airAmbientShTex[i] ? bindings.airAmbientShTex[i] : m_dummyTex3D.Get(),
                      DXGI_FORMAT_R16G16B16A16_FLOAT, srvAt(5 + i));
    }
    ID3D12Resource* wfRes = bindings.windFluidTex ? bindings.windFluidTex : m_dummyTex2D.Get();
    WriteTex2DSrv(m_device12.Get(), wfRes, ResolveTexFormat(wfRes, DXGI_FORMAT_R16G16B16A16_FLOAT), srvAt(8));
    ID3D12Resource* depthRes = bindings.sceneDepthTex ? bindings.sceneDepthTex : m_dummyTex2DR32.Get();
    WriteTex2DSrv(m_device12.Get(), depthRes, ResolveTexFormat(depthRes, DXGI_FORMAT_R32_FLOAT), srvAt(9));
    WriteTex3DSrv(m_device12.Get(), m_vbufIntegrated ? m_vbufIntegrated.Get() : m_dummyTex3D.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, srvAt(10));
    WriteBufferSrv(m_device12.Get(), m_dummyStructBuf.Get(), 1u, sizeof(RtRainVisibleGpu), srvAt(11));
    WriteBufferSrv(m_device12.Get(), m_dummyStructBuf.Get(), 1u, sizeof(RtRainSplashGpu), srvAt(12));
    WriteBufferSrv(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 4u, srvAt(13));
    WriteBufferSrv(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 4u, srvAt(14));
    WriteBufferSrv(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 4u, srvAt(15));
    WriteBufferSrv(m_device12.Get(), m_dummyStructBuf.Get(), 1u, sizeof(RtDebrisScreenTriGpu), srvAt(16));
    WriteBufferSrv(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 4u, srvAt(17));
    WriteBufferSrv(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 4u, srvAt(18));
    WriteBufferSrv(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 4u, srvAt(19));

    WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 32u, uavAt(0));
    WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 32u, uavAt(1));
    WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 32u, uavAt(2));
    WriteBufferUav(m_device12.Get(), m_debrisCounterBuf.Get(), 4u, 4u, uavAt(3));
    WriteBufferUav(m_device12.Get(), m_debrisTileCountBuf.Get(), m_debrisTileW * m_debrisTileH, 4u, uavAt(4));
    WriteBufferUav(m_device12.Get(), m_debrisTileListBuf.Get(), m_debrisTileW * m_debrisTileH * kMaxDebrisPerTile, 4u, uavAt(5));
    ID3D12Resource* compOutRes = bindings.compositeHdrOutTex ? bindings.compositeHdrOutTex : m_dummyTex2D.Get();
    WriteTex2DUav(m_device12.Get(), compOutRes, ResolveTexFormat(compOutRes, DXGI_FORMAT_R16G16B16A16_FLOAT), uavAt(6));
    ID3D12Resource* mvOutRes = bindings.motionVectorsIoTex ? bindings.motionVectorsIoTex : m_dummyTex2DRg.Get();
    WriteTex2DUav(m_device12.Get(), mvOutRes, ResolveTexFormat(mvOutRes, DXGI_FORMAT_R16G16_FLOAT), uavAt(7));
    WriteBufferUav(m_device12.Get(), m_debrisParticleBuf.Get(), kMaxDebrisParticles, sizeof(RtDebrisParticleGpu), uavAt(8));
    WriteBufferUav(m_device12.Get(), m_debrisScreenTriBuf.Get(), kMaxDebrisTris, sizeof(RtDebrisScreenTriGpu), uavAt(9));
    WriteBufferUav(m_device12.Get(), m_debrisBlasVertsBuf.Get(), kMaxDebrisBlasVerts, sizeof(RayVertex), uavAt(10));

    cmdList->SetComputeRootSignature(m_rainDebrisRootSig.Get());
    cmdList->SetPipelineState(m_psoDebrisSimAndEmit.Get());
    cmdList->SetComputeRootConstantBufferView(kRootCbvFrame, bindings.frameParamsCbv);
    cmdList->SetComputeRootConstantBufferView(kRootCbvHdri, bindings.hdriParamsCbv);
    cmdList->SetComputeRootConstantBufferView(kRootCbvPass, m_rainDebrisCbUpload[slot]->GetGPUVirtualAddress());
    cmdList->SetComputeRootShaderResourceView(kRootSrvTlas, bindings.tlasGpuVa);
    cmdList->SetComputeRootDescriptorTable(kRootTableSrvs, srvGpu);
    cmdList->SetComputeRootDescriptorTable(kRootTableUavs, uavGpu);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessTex, bindless.tex);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessVb, bindless.vb);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessIb, bindless.ib);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessMat, bindless.triMat);

    const uint32_t debrisCount = std::clamp(settings.debrisCount / 4u, 128u, 1600u);
    const uint32_t tileTotal   = m_debrisTileW * m_debrisTileH;
    const uint32_t blasMin     = settings.buildDebrisBlas ? kMaxVisibleDebris : 0u;
    const uint32_t debrisWork  = (std::max)({debrisCount, tileTotal, blasMin});
    cmdList->Dispatch(DivUp(debrisWork, 64u), 1u, 1u);

    // Optional debrisBlas build for glass & wet-puddle reflections (RT_MASK_DYNAMIC_ACTORS 0x04)
    if (settings.buildDebrisBlas && m_debrisBlasBuf && m_debrisBlasScratchBuf) {
        D3D12_RESOURCE_BARRIER preBlas[2] = {
            TransitionBarrier(m_debrisBlasVertsBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            TransitionBarrier(m_debrisBlasScratchBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        };
        cmdList->ResourceBarrier(2, preBlas);

        D3D12_RAYTRACING_GEOMETRY_DESC geom{};
        geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geom.Triangles.VertexCount = kMaxDebrisBlasVerts;
        geom.Triangles.VertexBuffer.StartAddress = m_debrisBlasVertsBuf->GetGPUVirtualAddress();
        geom.Triangles.VertexBuffer.StrideInBytes = sizeof(RayVertex);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
        buildDesc.DestAccelerationStructureData = m_debrisBlasBuf->GetGPUVirtualAddress();
        buildDesc.ScratchAccelerationStructureData = m_debrisBlasScratchBuf->GetGPUVirtualAddress();
        buildDesc.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        buildDesc.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        buildDesc.Inputs.NumDescs = 1;
        buildDesc.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        buildDesc.Inputs.pGeometryDescs = &geom;
        cmdList->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);

        D3D12_RESOURCE_BARRIER postBlas[3] = {
            UavBarrier(m_debrisBlasBuf.Get()),
            TransitionBarrier(m_debrisBlasVertsBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
            TransitionBarrier(m_debrisBlasScratchBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON)
        };
        cmdList->ResourceBarrier(3, postBlas);
    } else {
        auto b = TransitionBarrier(m_debrisBlasVertsBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        cmdList->ResourceBarrier(1, &b);
    }

    D3D12_RESOURCE_BARRIER doneB[4] = {
        TransitionBarrier(m_debrisCounterBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
        TransitionBarrier(m_debrisParticleBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
        TransitionBarrier(m_debrisScreenTriBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
        TransitionBarrier(m_debrisTileCountBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON)
    };
    cmdList->ResourceBarrier(4, doneB);

    m_debrisNeedsReset = false;
    m_debrisIdleFrames = 0;
    m_debrisSimRanThisFrame = true;
    return true;
}

// ----------------------------------------------------------------------------
// SYNC B (Step 4): Backlit Rain Sim/Bin/Composite + Debris Bin/Composite (IN_MV)
// ----------------------------------------------------------------------------
bool RtVolumetrics::DispatchSyncB_RainAndDebrisComposite(
    ID3D12GraphicsCommandList4* cmdList,
    uint32_t ringSlot,
    const RtLightingFrameParams& frameParams,
    const RtVolumetricsSettings& settings,
    const RtVolumetricsSceneBindings& bindings) {
    const bool customRainOn = settings.rainEnabled && !settings.useExistingEngineRain;
    if (!m_initialized || !cmdList || (!customRainOn && !settings.debrisEnabled))
        return true;
    if (!m_psoRainComposite || !bindings.sceneDepthTex || !bindings.compositeHdrOutTex)
        return false;

    // If caller didn't pre-run DispatchSyncB_DebrisSimAndBlas before Glass RT, run it now
    if (settings.debrisEnabled && !m_debrisSimRanThisFrame) {
        if (!DispatchSyncB_DebrisSimAndBlas(cmdList, ringSlot, frameParams, settings, bindings))
            return false;
    }

    const uint32_t slot = ringSlot % RT_FRAME_RING_SLOTS;
    m_currentRingSlot = slot;
    if (customRainOn && !EnsureRainResources(frameParams.renderDims.x, frameParams.renderDims.y))
        return false;
    if (settings.debrisEnabled && !EnsureDebrisResources(frameParams.renderDims.x, frameParams.renderDims.y, settings.buildDebrisBlas))
        return false;

    RtRainDebrisParamsCb cb{};
    FillRainDebrisCb(cb, frameParams, settings, bindings, m_rainNeedsReset, false);
    // Slice 1 dedicated to Rain+DebrisComposite (never overwrites DebrisSimAndBlas slice 0!)
    std::memcpy(m_rainDebrisCbMapped[slot] + m_rainDebrisCbSliceStride, &cb, sizeof(cb));
    const D3D12_GPU_VIRTUAL_ADDRESS rainCompositeCbv =
        m_rainDebrisCbUpload[slot]->GetGPUVirtualAddress() + m_rainDebrisCbSliceStride;

    BindlessTableBases bindless{};
    TransientSlice slice = PrepareDescriptorSlice(
        cmdList, bindings, m_descArena.heap.Get(), m_descArena.cpuStart, m_descArena.gpuStart,
        m_descArena.descriptorSize, m_descriptorsPerRingSlot, slot, m_descriptorsPerRingSlot,
        frameParams.renderDims.z, m_lastFrameIndex, m_extTransientCursor, m_descArena.cursor, bindless);

    // Clear tile counts via UAV clear (CPU non-visible clear or fast clear) + prepare VBufferIntegrated SRV
    const bool froxelValid = m_froxelsRanThisFrame &&
                             (m_froxelsRanFrameIdx == frameParams.renderDims.z) &&
                             HasActiveFroxelWork(settings, bindings) &&
                             (m_vbufIntegrated != nullptr);
    ID3D12Resource* froxelInt = froxelValid ? m_vbufIntegrated.Get() : m_dummyTex3D.Get();
    if (froxelValid) {
        auto bInt = TransitionBarrier(m_vbufIntegrated.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &bInt);
    }

    cmdList->SetComputeRootSignature(m_rainDebrisRootSig.Get());
    cmdList->SetComputeRootConstantBufferView(kRootCbvFrame, bindings.frameParamsCbv);
    cmdList->SetComputeRootConstantBufferView(kRootCbvHdri, bindings.hdriParamsCbv);
    cmdList->SetComputeRootConstantBufferView(kRootCbvPass, rainCompositeCbv);
    cmdList->SetComputeRootShaderResourceView(kRootSrvTlas, bindings.tlasGpuVa);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessTex, bindless.tex);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessVb, bindless.vb);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessIb, bindless.ib);
    cmdList->SetComputeRootDescriptorTable(kRootBindlessMat, bindless.triMat);

    auto bindCommonSrvs = [&](D3D12_CPU_DESCRIPTOR_HANDLE baseCpu) {
        auto at = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{baseCpu.ptr + SIZE_T(i) * slice.stride}; };
        WriteBufferSrv(m_device12.Get(), bindings.rayInstancesBuf ? bindings.rayInstancesBuf : m_dummyStructBuf.Get(),
                       bindings.rayInstancesBuf ? (std::max)(bindings.rayInstancesCount, 1u) : 1u, sizeof(RayInstanceInfo), at(0));
        WriteBufferSrv(m_device12.Get(), bindings.rayMaterialsBuf ? bindings.rayMaterialsBuf : m_dummyStructBuf.Get(),
                       bindings.rayMaterialsBuf ? (std::max)(bindings.rayMaterialsCount, 1u) : 1u, sizeof(RayMaterial), at(1));
        WriteBufferSrv(m_device12.Get(), bindings.unifiedLightsBuf ? bindings.unifiedLightsBuf : m_dummyStructBuf.Get(),
                       bindings.unifiedLightsBuf ? (std::max)(bindings.unifiedLightsCount, 1u) : 1u, sizeof(UnifiedLight), at(2));
        WriteWorldLightGridAndMetaSrvs(m_device12.Get(), bindings, m_dummyStructBuf.Get(), m_dummyTex2DUint.Get(), at(3), at(4));
        for (uint32_t i = 0; i < 3; ++i) {
            WriteTex3DSrv(m_device12.Get(), bindings.airAmbientShTex[i] ? bindings.airAmbientShTex[i] : m_dummyTex3D.Get(),
                          DXGI_FORMAT_R16G16B16A16_FLOAT, at(5 + i));
        }
        ID3D12Resource* wfRes = bindings.windFluidTex ? bindings.windFluidTex : m_dummyTex2D.Get();
        WriteTex2DSrv(m_device12.Get(), wfRes, ResolveTexFormat(wfRes, DXGI_FORMAT_R16G16B16A16_FLOAT), at(8));
        WriteTex2DSrv(m_device12.Get(), bindings.sceneDepthTex, ResolveTexFormat(bindings.sceneDepthTex, DXGI_FORMAT_R32_FLOAT), at(9));
        WriteTex3DSrv(m_device12.Get(), froxelInt, DXGI_FORMAT_R16G16B16A16_FLOAT, at(10));
        WriteBufferSrv(m_device12.Get(), m_rainVisibleBuf ? m_rainVisibleBuf.Get() : m_dummyStructBuf.Get(),
                       m_rainVisibleBuf ? kMaxVisibleRainDrops : 1u, sizeof(RtRainVisibleGpu), at(11));
        WriteBufferSrv(m_device12.Get(), m_rainSplashBuf ? m_rainSplashBuf.Get() : m_dummyStructBuf.Get(),
                       m_rainSplashBuf ? kMaxRainSplashes : 1u, sizeof(RtRainSplashGpu), at(12));
        WriteBufferSrv(m_device12.Get(), m_rainCounterBuf ? m_rainCounterBuf.Get() : m_dummyStructBuf.Get(),
                       m_rainCounterBuf ? 4u : 1u, 4u, at(13));
        WriteBufferSrv(m_device12.Get(), m_rainTileCountBuf ? m_rainTileCountBuf.Get() : m_dummyStructBuf.Get(),
                       m_rainTileCountBuf ? (std::max)(m_rainTileW * m_rainTileH, 1u) : 1u, 4u, at(14));
        WriteBufferSrv(m_device12.Get(), m_rainTileListBuf ? m_rainTileListBuf.Get() : m_dummyStructBuf.Get(),
                       m_rainTileListBuf ? (std::max)(m_rainTileW * m_rainTileH * kMaxRainPerTile, 1u) : 1u, 4u, at(15));
        WriteBufferSrv(m_device12.Get(), m_debrisScreenTriBuf ? m_debrisScreenTriBuf.Get() : m_dummyStructBuf.Get(),
                       m_debrisScreenTriBuf ? kMaxDebrisTris : 1u, sizeof(RtDebrisScreenTriGpu), at(16));
        WriteBufferSrv(m_device12.Get(), m_debrisCounterBuf ? m_debrisCounterBuf.Get() : m_dummyStructBuf.Get(),
                       m_debrisCounterBuf ? 4u : 1u, 4u, at(17));
        WriteBufferSrv(m_device12.Get(), m_debrisTileCountBuf ? m_debrisTileCountBuf.Get() : m_dummyStructBuf.Get(),
                       m_debrisTileCountBuf ? (std::max)(m_debrisTileW * m_debrisTileH, 1u) : 1u, 4u, at(18));
        WriteBufferSrv(m_device12.Get(), m_debrisTileListBuf ? m_debrisTileListBuf.Get() : m_dummyStructBuf.Get(),
                       m_debrisTileListBuf ? (std::max)(m_debrisTileW * m_debrisTileH * kMaxDebrisPerTile, 1u) : 1u, 4u, at(19));
    };

    // --- A. Backlit DXR Roof-Occluded Rain Streaks & Splashes (skipped when useExistingEngineRain == true) ---
    if (customRainOn) {
        D3D12_CPU_DESCRIPTOR_HANDLE srvCpu{}, uavCpu{};
        D3D12_GPU_DESCRIPTOR_HANDLE srvGpu{}, uavGpu{};
        slice.Alloc(kRainDebrisSrvCount, srvCpu, srvGpu);
        slice.Alloc(kRainDebrisUavCount, uavCpu, uavGpu);
        bindCommonSrvs(srvCpu);

        auto uavAt = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{uavCpu.ptr + SIZE_T(i) * slice.stride}; };
        WriteBufferUav(m_device12.Get(), m_rainDropPoolBuf.Get(), kMaxRainDrops, sizeof(RtRainDropGpu), uavAt(0));
        WriteBufferUav(m_device12.Get(), m_rainVisibleBuf.Get(), kMaxVisibleRainDrops, sizeof(RtRainVisibleGpu), uavAt(1));
        WriteBufferUav(m_device12.Get(), m_rainSplashBuf.Get(), kMaxRainSplashes, sizeof(RtRainSplashGpu), uavAt(2));
        WriteBufferUav(m_device12.Get(), m_rainCounterBuf.Get(), 4u, 4u, uavAt(3));
        WriteBufferUav(m_device12.Get(), m_rainTileCountBuf.Get(), m_rainTileW * m_rainTileH, 4u, uavAt(4));
        WriteBufferUav(m_device12.Get(), m_rainTileListBuf.Get(), m_rainTileW * m_rainTileH * kMaxRainPerTile, 4u, uavAt(5));
        WriteTex2DUav(m_device12.Get(), bindings.compositeHdrOutTex,
                      ResolveTexFormat(bindings.compositeHdrOutTex, DXGI_FORMAT_R16G16B16A16_FLOAT), uavAt(6));
        ID3D12Resource* mvOutRes = bindings.motionVectorsIoTex ? bindings.motionVectorsIoTex : m_dummyTex2DRg.Get();
        WriteTex2DUav(m_device12.Get(), mvOutRes, ResolveTexFormat(mvOutRes, DXGI_FORMAT_R16G16_FLOAT), uavAt(7));
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, sizeof(RtDebrisParticleGpu), uavAt(8));
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, sizeof(RtDebrisScreenTriGpu), uavAt(9));
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, sizeof(RayVertex), uavAt(10));

        // Reset visible rain count (keep splash cursor [1] wrapping)
        {
            auto b0 = TransitionBarrier(m_rainCounterBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            cmdList->ResourceBarrier(1, &b0);
            cmdList->CopyBufferRegion(m_rainCounterBuf.Get(), 0, m_zeroClearUploadBuf.Get(), 0, 4);

            D3D12_RESOURCE_BARRIER b1[6] = {
                TransitionBarrier(m_rainCounterBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                TransitionBarrier(m_rainDropPoolBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                TransitionBarrier(m_rainVisibleBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                TransitionBarrier(m_rainSplashBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                TransitionBarrier(m_rainTileCountBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                TransitionBarrier(m_rainTileListBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
            };
            cmdList->ResourceBarrier(6, b1);
        }

        cmdList->SetComputeRootDescriptorTable(kRootTableSrvs, srvGpu);
        cmdList->SetComputeRootDescriptorTable(kRootTableUavs, uavGpu);

        // 1. RainSimAndCullCS (clears tile counts in-place + 0x67 roof cull + fog-independent direct sun/local/AirSH)
        cmdList->SetPipelineState(m_psoRainSimAndCull.Get());
        const uint32_t rainTileTotal = m_rainTileW * m_rainTileH;
        const uint32_t rainThreads = (std::max)({(std::min)(settings.rainDropCount, kMaxRainDrops), kMaxRainSplashes, rainTileTotal});
        cmdList->Dispatch(DivUp(rainThreads, 64u), 1u, 1u);

        // 2. RainTileBinCS
        {
            D3D12_RESOURCE_BARRIER b[4] = {
                TransitionBarrier(m_rainVisibleBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                TransitionBarrier(m_rainSplashBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                TransitionBarrier(m_rainCounterBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                UavBarrier(m_rainTileCountBuf.Get())
            };
            cmdList->ResourceBarrier(4, b);

            cmdList->SetPipelineState(m_psoRainTileBin.Get());
            cmdList->Dispatch(DivUp(kMaxVisibleRainDrops + kMaxRainSplashes, 64u), 1u, 1u);
        }

        // 3. RainCompositeCS
        {
            D3D12_RESOURCE_BARRIER b[2] = {
                TransitionBarrier(m_rainTileCountBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                TransitionBarrier(m_rainTileListBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
            };
            cmdList->ResourceBarrier(2, b);

            cmdList->SetPipelineState(m_psoRainComposite.Get());
            cmdList->Dispatch(DivUp(frameParams.renderDims.x, 8u), DivUp(frameParams.renderDims.y, 8u), 1u);
        }

        // Restore rain buffers to COMMON
        {
            D3D12_RESOURCE_BARRIER b[6] = {
                TransitionBarrier(m_rainDropPoolBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON),
                TransitionBarrier(m_rainVisibleBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                TransitionBarrier(m_rainSplashBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                TransitionBarrier(m_rainCounterBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                TransitionBarrier(m_rainTileCountBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                TransitionBarrier(m_rainTileListBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON)
            };
            cmdList->ResourceBarrier(6, b);
        }

        m_rainNeedsReset = false;
        m_rainIdleFrames = 0;
    }

    // --- B. Wind-Advected 3D Curved Leaves & Creased Newspapers (Bin + Composite + IN_MV) ---
    if (settings.debrisEnabled && m_psoDebrisTileBin && m_psoDebrisComposite) {
        D3D12_CPU_DESCRIPTOR_HANDLE srvCpu{}, uavCpu{};
        D3D12_GPU_DESCRIPTOR_HANDLE srvGpu{}, uavGpu{};
        slice.Alloc(kRainDebrisSrvCount, srvCpu, srvGpu);
        slice.Alloc(kRainDebrisUavCount, uavCpu, uavGpu);
        bindCommonSrvs(srvCpu);

        auto uavAt = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{uavCpu.ptr + SIZE_T(i) * slice.stride}; };
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 32u, uavAt(0));
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 32u, uavAt(1));
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, 32u, uavAt(2));
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 4u, 4u, uavAt(3));
        WriteBufferUav(m_device12.Get(), m_debrisTileCountBuf.Get(), m_debrisTileW * m_debrisTileH, 4u, uavAt(4));
        WriteBufferUav(m_device12.Get(), m_debrisTileListBuf.Get(), m_debrisTileW * m_debrisTileH * kMaxDebrisPerTile, 4u, uavAt(5));
        WriteTex2DUav(m_device12.Get(), bindings.compositeHdrOutTex,
                      ResolveTexFormat(bindings.compositeHdrOutTex, DXGI_FORMAT_R16G16B16A16_FLOAT), uavAt(6));
        ID3D12Resource* mvOutRes = bindings.motionVectorsIoTex ? bindings.motionVectorsIoTex : m_dummyTex2DRg.Get();
        WriteTex2DUav(m_device12.Get(), mvOutRes, ResolveTexFormat(mvOutRes, DXGI_FORMAT_R16G16_FLOAT), uavAt(7));
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, sizeof(RtDebrisParticleGpu), uavAt(8));
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, sizeof(RtDebrisScreenTriGpu), uavAt(9));
        WriteBufferUav(m_device12.Get(), m_dummyStructBuf.Get(), 1u, sizeof(RayVertex), uavAt(10));

        {
            D3D12_RESOURCE_BARRIER b[4] = {
                TransitionBarrier(m_debrisScreenTriBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                TransitionBarrier(m_debrisCounterBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                TransitionBarrier(m_debrisTileCountBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                TransitionBarrier(m_debrisTileListBuf.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
            };
            cmdList->ResourceBarrier(4, b);
        }

        cmdList->SetComputeRootDescriptorTable(kRootTableSrvs, srvGpu);
        cmdList->SetComputeRootDescriptorTable(kRootTableUavs, uavGpu);

        cmdList->SetPipelineState(m_psoDebrisTileBin.Get());
        cmdList->Dispatch(DivUp(kMaxDebrisTris, 64u), 1u, 1u);

        {
            D3D12_RESOURCE_BARRIER b[2] = {
                TransitionBarrier(m_debrisTileCountBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                TransitionBarrier(m_debrisTileListBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
            };
            cmdList->ResourceBarrier(2, b);
        }

        cmdList->SetPipelineState(m_psoDebrisComposite.Get());
        cmdList->Dispatch(DivUp(frameParams.renderDims.x, 8u), DivUp(frameParams.renderDims.y, 8u), 1u);

        {
            D3D12_RESOURCE_BARRIER b[4] = {
                TransitionBarrier(m_debrisScreenTriBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                TransitionBarrier(m_debrisCounterBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                TransitionBarrier(m_debrisTileCountBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
                TransitionBarrier(m_debrisTileListBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON)
            };
            cmdList->ResourceBarrier(4, b);
        }
    }

    if (froxelValid) {
        auto bDone = TransitionBarrier(m_vbufIntegrated.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        cmdList->ResourceBarrier(1, &bDone);
    }

    m_debrisSimRanThisFrame = false;
    return true;
}

// ----------------------------------------------------------------------------
// Accessors & Exact Binary-Byte VRAM Telemetry
// ----------------------------------------------------------------------------
ID3D11ShaderResourceView* RtVolumetrics::SmokeDirectAtlasD3D11Srv() const {
    return m_smokeDirectSrv11.Get();
}

ID3D12Resource* RtVolumetrics::SmokeDirectAtlasD3D12() const {
    return m_smokeDirectShared12 ? m_smokeDirectShared12.Get() : m_smokeDirectUav12.Get();
}

ID3D12Resource* RtVolumetrics::FroxelIntegratedTex() const {
    return m_vbufIntegrated.Get();
}

D3D12_GPU_VIRTUAL_ADDRESS RtVolumetrics::DebrisBlasGpuVa() const {
    return m_debrisBlasBuf ? m_debrisBlasBuf->GetGPUVirtualAddress() : 0;
}

ID3D12Resource* RtVolumetrics::DebrisBlasVertsBuffer() const {
    return m_debrisBlasVertsBuf.Get();
}

RtVolumetricsVramStats RtVolumetrics::GetVramStats() const {
    RtVolumetricsVramStats st{};
    st.froxelW = m_froxelW;
    st.froxelH = m_froxelH;
    st.froxelD = m_froxelD;
    st.froxelsAliased = m_froxelsAliased;

    if (m_froxelW > 0 && m_froxelH > 0 && m_froxelD > 0) {
        const uint64_t oneTexBytes = uint64_t(m_froxelW) * m_froxelH * m_froxelD * 8ull; // RGBA16F
        const uint64_t froxelCount = m_froxelsAliased ? 3ull : 4ull;
        st.froxelBytes = oneTexBytes * froxelCount
                       + uint64_t(m_froxelW) * m_froxelH * 4ull // HiZ R32_FLOAT
                       + uint64_t(kFogNoiseDim) * kFogNoiseDim * kFogNoiseDim; // 64^3 R8
    }

    if (m_smokeDirectUav12) {
        st.smokeAtlasAllocated = true;
        st.smokeAtlasBytes = uint64_t(kSmokeAtlasWidth) * kSmokeAtlasHeight * 8ull * (m_smokeDirectShared12 ? 2ull : 1ull);
    }

    if (m_rainDropPoolBuf) {
        st.rainAllocated = true;
        st.rainPoolBytes = uint64_t(kMaxRainDrops) * sizeof(RtRainDropGpu)
                         + uint64_t(kMaxVisibleRainDrops) * sizeof(RtRainVisibleGpu)
                         + uint64_t(kMaxRainSplashes) * sizeof(RtRainSplashGpu)
                         + uint64_t(m_rainTileW) * m_rainTileH * (1ull + kMaxRainPerTile) * 4ull;
    }

    if (m_debrisParticleBuf) {
        st.debrisAllocated = true;
        st.debrisPoolBytes = uint64_t(kMaxDebrisParticles) * sizeof(RtDebrisParticleGpu)
                           + uint64_t(kMaxDebrisTris) * sizeof(RtDebrisScreenTriGpu)
                           + uint64_t(kMaxDebrisBlasVerts) * sizeof(RayVertex)
                           + uint64_t(m_debrisTileW) * m_debrisTileH * (1ull + kMaxDebrisPerTile) * 4ull;
        if (m_debrisBlasBuf) {
            st.debrisBlasAllocated = true;
            st.debrisPoolBytes += m_debrisBlasBuf->GetDesc().Width;
            if (m_debrisBlasScratchBuf)
                st.debrisPoolBytes += m_debrisBlasScratchBuf->GetDesc().Width;
        }
    }

    st.totalBytes = st.froxelBytes + st.smokeAtlasBytes + st.rainPoolBytes + st.debrisPoolBytes;
    return st;
}

} // namespace Filmmaker::RtLighting
