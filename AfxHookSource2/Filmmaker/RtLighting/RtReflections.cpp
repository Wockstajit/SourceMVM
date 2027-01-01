#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "RtReflections.h"

#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <unordered_map>

namespace Filmmaker::RtLighting {

using Microsoft::WRL::ComPtr;

namespace {

constexpr uint32_t kFixedSrvCount       = 29u; // t1 .. t29 in space0
constexpr uint32_t kFixedUavCount       = 9u;  // u0 .. u8 in space0 (u6=counter, u8=indirectArgs)
constexpr uint32_t kMaxHiZMips          = 12u;
constexpr uint32_t kWorldLightGridWords = 32u * 32u * 16u * 16u; // 262,144 uints (RtDirectLight.h)

// D3D11 CS 5.0 shader: downsamples arbitrary CS2 color-pass diffuse SRV into the
// 256x256 private RGBA8_UNORM UAV (applying linear->sRGB so CopySubresourceRegion
// into RGBA8_UNORM_SRGB g_dynTexAtlas preserves exact linear albedo on DX12 reads).
constexpr char kBlitToSharedAtlasHlsl[] = R"HLSL(
Texture2D<float4> srcDiffuse : register(t0);
SamplerState linearClamp : register(s0);
RWTexture2D<unorm float4> dstTile : register(u0);
cbuffer BlitParams : register(b0) {
    uint2 tileDim;
    uint  isSrcSrgb;
    uint  pad0;
};
float3 LinearToSrgb(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(max(c, 1e-6), 1.0 / 2.4) - 0.055;
    return float3(c.r <= 0.0031308 ? lo.r : hi.r,
                  c.g <= 0.0031308 ? lo.g : hi.g,
                  c.b <= 0.0031308 ? lo.b : hi.b);
}
[numthreads(8, 8, 1)]
void BlitToSharedAtlasCS(uint3 id : SV_DispatchThreadID) {
    if (id.x >= tileDim.x || id.y >= tileDim.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(tileDim);
    // 2x2 supersampled box tap for crisp mip reduction
    float2 halfTexel = 0.25 / float2(tileDim);
    float4 c = 0.25 * (srcDiffuse.SampleLevel(linearClamp, uv + float2(-halfTexel.x, -halfTexel.y), 0)
                     + srcDiffuse.SampleLevel(linearClamp, uv + float2( halfTexel.x, -halfTexel.y), 0)
                     + srcDiffuse.SampleLevel(linearClamp, uv + float2(-halfTexel.x,  halfTexel.y), 0)
                     + srcDiffuse.SampleLevel(linearClamp, uv + float2( halfTexel.x,  halfTexel.y), 0));
    float3 encoded = isSrcSrgb != 0u ? LinearToSrgb(c.rgb) : saturate(c.rgb);
    dstTile[id.xy] = float4(encoded, saturate(c.a));
}
)HLSL";

struct BlitParamsD3D11 {
    uint32_t tileDimX = 128u;
    uint32_t tileDimY = 128u;
    uint32_t isSrcSrgb = 1u;
    uint32_t pad0 = 0u;
};

bool IsSrgbFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return true;
    default:
        return false;
    }
}

uint32_t ComputeMipCount(uint32_t w, uint32_t h) {
    uint32_t m = 1u;
    uint32_t d = (std::max)(w, h);
    while (d > 1u && m < kMaxHiZMips) {
        d >>= 1u;
        ++m;
    }
    return m;
}

uint64_t AlignUp(uint64_t v, uint64_t a) {
    return (v + a - 1ull) & ~(a - 1ull);
}

D3D12_RESOURCE_BARRIER MakeTransition(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

D3D12_RESOURCE_BARRIER MakeUavBarrier(ID3D12Resource* res) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    return b;
}

std::string FormatHresult(const char* op, HRESULT hr) {
    std::ostringstream oss;
    oss << op << " failed (HRESULT=0x" << std::hex << static_cast<uint32_t>(hr) << ")";
    return oss.str();
}

ComPtr<ID3D12Resource> CreateDefaultBuffer(ID3D12Device5* dev, uint64_t bytes,
                                           D3D12_RESOURCE_STATES initialState,
                                           D3D12_RESOURCE_FLAGS flags,
                                           std::string& error, const char* label) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = (std::max<uint64_t>)(bytes, 16ull);
    desc.Height = 1u;
    desc.DepthOrArraySize = 1u;
    desc.MipLevels = 1u;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1u;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;

    ComPtr<ID3D12Resource> res;
    HRESULT hr = dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initialState, nullptr, IID_PPV_ARGS(&res));
    if (FAILED(hr)) {
        error = FormatHresult(label, hr);
        return nullptr;
    }
    return res;
}

ComPtr<ID3D12Resource> CreateUploadBuffer(ID3D12Device5* dev, uint64_t bytes,
                                          std::string& error, const char* label) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = AlignUp((std::max<uint64_t>)(bytes, 256ull), 256ull);
    desc.Height = 1u;
    desc.DepthOrArraySize = 1u;
    desc.MipLevels = 1u;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1u;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ComPtr<ID3D12Resource> res;
    HRESULT hr = dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&res));
    if (FAILED(hr)) {
        error = FormatHresult(label, hr);
        return nullptr;
    }
    return res;
}

ComPtr<ID3D12Resource> CreateTexture2D(ID3D12Device5* dev, uint32_t w, uint32_t h, uint16_t mips,
                                       DXGI_FORMAT fmt, D3D12_RESOURCE_STATES initialState,
                                       D3D12_RESOURCE_FLAGS flags,
                                       std::string& error, const char* label) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = (std::max)(w, 1u);
    desc.Height = (std::max)(h, 1u);
    desc.DepthOrArraySize = 1u;
    desc.MipLevels = mips;
    desc.Format = fmt;
    desc.SampleDesc.Count = 1u;
    desc.Flags = flags;

    ComPtr<ID3D12Resource> res;
    HRESULT hr = dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initialState, nullptr, IID_PPV_ARGS(&res));
    if (FAILED(hr)) {
        error = FormatHresult(label, hr);
        return nullptr;
    }
    return res;
}

D3D12_CPU_DESCRIPTOR_HANDLE CpuHandleAt(ID3D12DescriptorHeap* heap, uint32_t slot, uint32_t descSize) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(slot) * static_cast<SIZE_T>(descSize);
    return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE GpuHandleAt(ID3D12DescriptorHeap* heap, uint32_t slot, uint32_t descSize) {
    D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<UINT64>(slot) * static_cast<UINT64>(descSize);
    return h;
}

void WriteNullTex2DSrv(ID3D12Device5* dev, D3D12_CPU_DESCRIPTOR_HANDLE dst, DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels = 1u;
    dev->CreateShaderResourceView(nullptr, &d, dst);
}

DXGI_FORMAT SanitizeSrvFormat(DXGI_FORMAT fmt, DXGI_FORMAT fallbackFmt) {
    switch (fmt) {
    case DXGI_FORMAT_UNKNOWN:              return fallbackFmt;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:    return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:      return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:            return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:    return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    default:                               return fmt;
    }
}

void WriteTex2DSrv(ID3D12Device5* dev, ID3D12Resource* res, D3D12_CPU_DESCRIPTOR_HANDLE dst,
                   DXGI_FORMAT fallbackFmt = DXGI_FORMAT_R16G16B16A16_FLOAT, uint32_t mipLevels = UINT32_MAX) {
    if (!res) {
        WriteNullTex2DSrv(dev, dst, fallbackFmt);
        return;
    }
    const D3D12_RESOURCE_DESC rd = res->GetDesc();
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = SanitizeSrvFormat(rd.Format, fallbackFmt);
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MostDetailedMip = 0u;
    d.Texture2D.MipLevels = (mipLevels == UINT32_MAX) ? rd.MipLevels : mipLevels;
    dev->CreateShaderResourceView(res, &d, dst);
}

void WriteTexCubeSrv(ID3D12Device5* dev, ID3D12Resource* res, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = res ? res->GetDesc().Format : DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.TextureCube.MostDetailedMip = 0u;
    d.TextureCube.MipLevels = res ? res->GetDesc().MipLevels : 1u;
    dev->CreateShaderResourceView(res, &d, dst);
}

void WriteStructuredSrv(ID3D12Device5* dev, ID3D12Resource* res, uint32_t count, uint32_t stride,
                        D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.NumElements = (res && count > 0u) ? count : 1u;
    d.Buffer.StructureByteStride = stride;
    dev->CreateShaderResourceView(res, &d, dst);
}

void WriteRawBufferSrv(ID3D12Device5* dev, ID3D12Resource* res, uint32_t wordCount, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.NumElements = (res && wordCount > 0u) ? wordCount : 1u;
    d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    dev->CreateShaderResourceView(res, &d, dst);
}

void WriteTex2DUav(ID3D12Device5* dev, ID3D12Resource* res, D3D12_CPU_DESCRIPTOR_HANDLE dst,
                   DXGI_FORMAT fallbackFmt = DXGI_FORMAT_R16G16B16A16_FLOAT, uint32_t mipSlice = 0u) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = res ? res->GetDesc().Format : fallbackFmt;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    d.Texture2D.MipSlice = mipSlice;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

void WriteStructuredUav(ID3D12Device5* dev, ID3D12Resource* res, uint32_t count, uint32_t stride,
                        D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.NumElements = (res && count > 0u) ? count : 1u;
    d.Buffer.StructureByteStride = stride;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

void WriteRawBufferUav(ID3D12Device5* dev, ID3D12Resource* res, uint32_t wordCount, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.NumElements = (res && wordCount > 0u) ? wordCount : 1u;
    d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

} // namespace

// ============================================================================
// RtDynTexAtlas Implementation
// ============================================================================
struct RtDynTexAtlas::Impl {
    struct Key {
        ID3D11Resource* resource = nullptr;
        uint32_t width = 0u;
        uint32_t height = 0u;
        uint32_t format = 0u;
        bool operator==(const Key& o) const {
            return resource == o.resource && width == o.width && height == o.height && format == o.format;
        }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const {
            size_t h = std::hash<const void*>{}(k.resource);
            h ^= size_t(k.width) * 2654435761u + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= size_t(k.height) * 2246822519u + (size_t(k.format) << 16);
            return h;
        }
    };
    struct TileSlot {
        bool occupied = false;
        Key key{};
        uint64_t lastUsedFrame = 0ull;
        uint32_t metaIdx = RT_INVALID_INDEX;
    };

    ComPtr<ID3D11Device>              d3d11Device;
    ComPtr<ID3D12Device5>             d3d12Device;
    ComPtr<ID3D11Texture2D>           atlasD3D11;      // 2048x2048 RGBA8_UNORM_SRGB SHARED_NTHANDLE (16 MiB)
    ComPtr<ID3D12Resource>            atlasD3D12;      // Opened shared handle
    ComPtr<ID3D11Texture2D>           downsampleUavTex;// 256x256 RGBA8_UNORM private UAV (0.25 MiB)
    ComPtr<ID3D11UnorderedAccessView> downsampleUav;
    ComPtr<ID3D11ComputeShader>       blitCs;
    ComPtr<ID3D11Buffer>              blitCb;
    ComPtr<ID3D11SamplerState>        linearClamp;
    ComPtr<ID3D12Resource>            metaUpload[RT_FRAME_RING_SLOTS];

    uint32_t tileDim = kDefaultTileDim;
    uint32_t tilesPerAxis = kAtlasDim / kDefaultTileDim;
    uint32_t maxTiles = (kAtlasDim / kDefaultTileDim) * (kAtlasDim / kDefaultTileDim);
    uint64_t currentFrame = 0ull;
    uint32_t uploadsThisFrame = 0u;
    bool     initialized = false;
    bool     metaDirty[RT_FRAME_RING_SLOTS]{true, true, true};

    std::vector<TileSlot> tiles;
    std::unordered_map<Key, uint32_t, KeyHash> keyToTile;
    std::vector<RtDynMaterialMeta> metaTable;
    std::unordered_map<Key, uint32_t, KeyHash> fallbackKeyToMeta;

    void MarkMetaDirty() {
        for (bool& d : metaDirty) d = true;
    }

    uint32_t AllocateMetaEntry(const RtDynMaterialMeta& m) {
        if (metaTable.size() >= kMaxMaterialMeta) {
            return kMaxMaterialMeta - 1u;
        }
        const uint32_t idx = static_cast<uint32_t>(metaTable.size());
        metaTable.push_back(m);
        MarkMetaDirty();
        return idx;
    }

    uint32_t FindOrEvictTile() {
        uint32_t lruIdx = 0u;
        uint64_t oldestFrame = UINT64_MAX;
        for (uint32_t i = 0u; i < maxTiles; ++i) {
            if (!tiles[i].occupied) return i;
            if (tiles[i].lastUsedFrame < oldestFrame) {
                oldestFrame = tiles[i].lastUsedFrame;
                lruIdx = i;
            }
        }
        // Evict LRU tile: invalidate previous metadata tile flag so it falls back cleanly to meanAlbedo
        TileSlot& victim = tiles[lruIdx];
        keyToTile.erase(victim.key);
        if (victim.metaIdx < metaTable.size()) {
            metaTable[victim.metaIdx].atlasUvRect = {0.0f, 0.0f, 0.0f, 0.0f};
            metaTable[victim.metaIdx].flags &= ~1u;
            MarkMetaDirty();
        }
        victim = TileSlot{};
        return lruIdx;
    }
};

RtDynTexAtlas::RtDynTexAtlas() : impl_(std::make_unique<Impl>()) {}
RtDynTexAtlas::~RtDynTexAtlas() { Shutdown(); }

bool RtDynTexAtlas::Initialize(ID3D11Device* d3d11Device, ID3D12Device5* d3d12Device,
                               uint32_t tileDim, std::string& error) {
    Shutdown();
    if (!d3d11Device || !d3d12Device) {
        error = "RtDynTexAtlas::Initialize requires valid D3D11 and D3D12 devices";
        return false;
    }
    if (tileDim != 128u && tileDim != 256u) {
        tileDim = kDefaultTileDim;
    }

    impl_->d3d11Device = d3d11Device;
    impl_->d3d12Device = d3d12Device;
    impl_->tileDim = tileDim;
    impl_->tilesPerAxis = kAtlasDim / tileDim;
    impl_->maxTiles = impl_->tilesPerAxis * impl_->tilesPerAxis;
    impl_->tiles.assign(impl_->maxTiles, Impl::TileSlot{});
    impl_->metaTable.clear();
    impl_->metaTable.reserve(kMaxMaterialMeta);

    // 1. Create 2048x2048 RGBA8_UNORM_SRGB shared atlas on D3D11 and open on D3D12 (16.0 MiB)
    D3D11_TEXTURE2D_DESC atlasDesc{};
    atlasDesc.Width = kAtlasDim;
    atlasDesc.Height = kAtlasDim;
    atlasDesc.MipLevels = 1u;
    atlasDesc.ArraySize = 1u;
    atlasDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    atlasDesc.SampleDesc.Count = 1u;
    atlasDesc.Usage = D3D11_USAGE_DEFAULT;
    atlasDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    atlasDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    HRESULT hr = d3d11Device->CreateTexture2D(&atlasDesc, nullptr, &impl_->atlasD3D11);
    if (FAILED(hr)) {
        error = FormatHresult("CreateTexture2D(g_dynTexAtlas)", hr);
        Shutdown();
        return false;
    }

    ComPtr<IDXGIResource1> dxgiRes;
    hr = impl_->atlasD3D11.As(&dxgiRes);
    if (FAILED(hr)) {
        error = FormatHresult("QueryInterface(IDXGIResource1, g_dynTexAtlas)", hr);
        Shutdown();
        return false;
    }
    HANDLE sharedHandle = nullptr;
    hr = dxgiRes->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                     nullptr, &sharedHandle);
    if (FAILED(hr) || !sharedHandle) {
        error = FormatHresult("CreateSharedHandle(g_dynTexAtlas)", hr);
        Shutdown();
        return false;
    }
    hr = d3d12Device->OpenSharedHandle(sharedHandle, IID_PPV_ARGS(&impl_->atlasD3D12));
    CloseHandle(sharedHandle);
    if (FAILED(hr)) {
        error = FormatHresult("OpenSharedHandle(g_dynTexAtlas)", hr);
        Shutdown();
        return false;
    }

    // 2. Single tiny 256x256 private D3D11 downsample UAV (0.25 MiB — no 32 MiB full-atlas doubling!)
    D3D11_TEXTURE2D_DESC uavTexDesc{};
    uavTexDesc.Width = kDownsampleUavDim;
    uavTexDesc.Height = kDownsampleUavDim;
    uavTexDesc.MipLevels = 1u;
    uavTexDesc.ArraySize = 1u;
    uavTexDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    uavTexDesc.SampleDesc.Count = 1u;
    uavTexDesc.Usage = D3D11_USAGE_DEFAULT;
    uavTexDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    hr = d3d11Device->CreateTexture2D(&uavTexDesc, nullptr, &impl_->downsampleUavTex);
    if (FAILED(hr)) {
        error = FormatHresult("CreateTexture2D(downsampleUavTex)", hr);
        Shutdown();
        return false;
    }
    hr = d3d11Device->CreateUnorderedAccessView(impl_->downsampleUavTex.Get(), nullptr, &impl_->downsampleUav);
    if (FAILED(hr)) {
        error = FormatHresult("CreateUnorderedAccessView(downsampleUav)", hr);
        Shutdown();
        return false;
    }

    // 3. Compile tiny D3D11 BlitToSharedAtlasCS (cs_5_0)
    ComPtr<ID3DBlob> code, errBlob;
    hr = D3DCompile(kBlitToSharedAtlasHlsl, sizeof(kBlitToSharedAtlasHlsl) - 1u, "RtDynTexAtlasBlit",
                    nullptr, nullptr, "BlitToSharedAtlasCS", "cs_5_0",
                    D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u,
                    &code, &errBlob);
    if (FAILED(hr) || !code) {
        error = errBlob ? std::string(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize())
                        : FormatHresult("D3DCompile(BlitToSharedAtlasCS)", hr);
        Shutdown();
        return false;
    }
    hr = d3d11Device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &impl_->blitCs);
    if (FAILED(hr)) {
        error = FormatHresult("CreateComputeShader(BlitToSharedAtlasCS)", hr);
        Shutdown();
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(BlitParamsD3D11);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = d3d11Device->CreateBuffer(&cbDesc, nullptr, &impl_->blitCb);
    if (FAILED(hr)) {
        error = FormatHresult("CreateBuffer(blitCb)", hr);
        Shutdown();
        return false;
    }

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    hr = d3d11Device->CreateSamplerState(&samp, &impl_->linearClamp);
    if (FAILED(hr)) {
        error = FormatHresult("CreateSamplerState(linearClamp)", hr);
        Shutdown();
        return false;
    }

    // 4. Create DX12 3-slot UPLOAD ring buffers for RtDynMaterialMeta[]
    const uint64_t metaBytes = static_cast<uint64_t>(kMaxMaterialMeta) * sizeof(RtDynMaterialMeta);
    for (uint32_t s = 0u; s < RT_FRAME_RING_SLOTS; ++s) {
        impl_->metaUpload[s] = CreateUploadBuffer(d3d12Device, metaBytes, error, "CreateUploadBuffer(dynMatMeta)");
        if (!impl_->metaUpload[s]) {
            Shutdown();
            return false;
        }
        impl_->metaDirty[s] = true;
    }

    impl_->initialized = true;
    return true;
}

void RtDynTexAtlas::Shutdown() {
    if (!impl_) return;
    for (uint32_t s = 0u; s < RT_FRAME_RING_SLOTS; ++s) impl_->metaUpload[s].Reset();
    impl_->linearClamp.Reset();
    impl_->blitCb.Reset();
    impl_->blitCs.Reset();
    impl_->downsampleUav.Reset();
    impl_->downsampleUavTex.Reset();
    impl_->atlasD3D12.Reset();
    impl_->atlasD3D11.Reset();
    impl_->d3d12Device.Reset();
    impl_->d3d11Device.Reset();
    impl_->tiles.clear();
    impl_->keyToTile.clear();
    impl_->metaTable.clear();
    impl_->fallbackKeyToMeta.clear();
    impl_->initialized = false;
}

void RtDynTexAtlas::BeginFrame(uint64_t frameIndex) {
    impl_->currentFrame = frameIndex;
    impl_->uploadsThisFrame = 0u;
}

uint32_t RtDynTexAtlas::RegisterOrAcquireDrawTexture(ID3D11DeviceContext* d3d11Ctx,
                                                     ID3D11ShaderResourceView* diffuseSrv,
                                                     const RtFloat3& fallbackMeanAlbedo,
                                                     bool isEmissive) {
    if (!impl_->initialized || !d3d11Ctx || !diffuseSrv) {
        return RT_INVALID_INDEX;
    }

    ComPtr<ID3D11Resource> res;
    diffuseSrv->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex2d;
    if (!res || FAILED(res.As(&tex2d))) {
        return RT_INVALID_INDEX;
    }
    D3D11_TEXTURE2D_DESC td{};
    tex2d->GetDesc(&td);
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    diffuseSrv->GetDesc(&srvDesc);

    const Impl::Key key{res.Get(), td.Width, td.Height, static_cast<uint32_t>(srvDesc.Format)};

    // Fast path: already cached in g_dynTexAtlas (0 ms/frame steady-state!)
    const auto hit = impl_->keyToTile.find(key);
    if (hit != impl_->keyToTile.end()) {
        Impl::TileSlot& slot = impl_->tiles[hit->second];
        slot.lastUsedFrame = impl_->currentFrame;
        return slot.metaIdx;
    }

    // Rate-limit first-encounter uploads to kMaxUploadsPerFrame to prevent spawn hitches
    if (impl_->uploadsThisFrame >= kMaxUploadsPerFrame) {
        auto fb = impl_->fallbackKeyToMeta.find(key);
        if (fb != impl_->fallbackKeyToMeta.end()) return fb->second;
        RtDynMaterialMeta m{};
        m.meanAlbedo = fallbackMeanAlbedo;
        m.flags = isEmissive ? 2u : 0u;
        const uint32_t idx = impl_->AllocateMetaEntry(m);
        impl_->fallbackKeyToMeta.emplace(key, idx);
        return idx;
    }

    // Allocate or evict an LRU tile
    const uint32_t tileIdx = impl_->FindOrEvictTile();
    const uint32_t tileX = tileIdx % impl_->tilesPerAxis;
    const uint32_t tileY = tileIdx / impl_->tilesPerAxis;

    // Save D3D11 CS state (zero state leaks into CS2)
    ComPtr<ID3D11ComputeShader> prevCs;
    ID3D11ClassInstance* prevInst[256]{};
    UINT prevInstCount = 256u;
    d3d11Ctx->CSGetShader(&prevCs, prevInst, &prevInstCount);
    ID3D11Buffer* prevCb = nullptr;
    d3d11Ctx->CSGetConstantBuffers(0u, 1u, &prevCb);
    ID3D11ShaderResourceView* prevSrv = nullptr;
    d3d11Ctx->CSGetShaderResources(0u, 1u, &prevSrv);
    ID3D11SamplerState* prevSamp = nullptr;
    d3d11Ctx->CSGetSamplers(0u, 1u, &prevSamp);
    ID3D11UnorderedAccessView* prevUav = nullptr;
    d3d11Ctx->CSGetUnorderedAccessViews(0u, 1u, &prevUav);

    // Dispatch BlitToSharedAtlasCS into 256x256 private UAV
    const BlitParamsD3D11 bp{impl_->tileDim, impl_->tileDim, IsSrgbFormat(srvDesc.Format) ? 1u : 0u, 0u};
    d3d11Ctx->UpdateSubresource(impl_->blitCb.Get(), 0u, nullptr, &bp, 0u, 0u);
    ID3D11Buffer* cb = impl_->blitCb.Get();
    ID3D11SamplerState* samp = impl_->linearClamp.Get();
    ID3D11UnorderedAccessView* uav = impl_->downsampleUav.Get();
    d3d11Ctx->CSSetShader(impl_->blitCs.Get(), nullptr, 0u);
    d3d11Ctx->CSSetConstantBuffers(0u, 1u, &cb);
    d3d11Ctx->CSSetShaderResources(0u, 1u, &diffuseSrv);
    d3d11Ctx->CSSetSamplers(0u, 1u, &samp);
    d3d11Ctx->CSSetUnorderedAccessViews(0u, 1u, &uav, nullptr);
    const UINT groups = (impl_->tileDim + 7u) / 8u;
    d3d11Ctx->Dispatch(groups, groups, 1u);

    // Restore D3D11 CS state before CopySubresourceRegion
    ID3D11UnorderedAccessView* nullUav = nullptr;
    ID3D11ShaderResourceView* nullSrv = nullptr;
    d3d11Ctx->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    d3d11Ctx->CSSetShaderResources(0u, 1u, &nullSrv);
    const UINT keepCount = ~0u;
    d3d11Ctx->CSSetUnorderedAccessViews(0u, 1u, &prevUav, &keepCount);
    d3d11Ctx->CSSetSamplers(0u, 1u, &prevSamp);
    d3d11Ctx->CSSetShaderResources(0u, 1u, &prevSrv);
    d3d11Ctx->CSSetConstantBuffers(0u, 1u, &prevCb);
    d3d11Ctx->CSSetShader(prevCs.Get(), prevInst, prevInstCount);
    for (UINT i = 0u; i < prevInstCount; ++i) {
        if (prevInst[i]) prevInst[i]->Release();
    }
    if (prevUav) prevUav->Release();
    if (prevSamp) prevSamp->Release();
    if (prevSrv) prevSrv->Release();
    if (prevCb) prevCb->Release();

    // Copy downsampled tile into g_dynTexAtlas shared texture
    const D3D11_BOX srcBox{0u, 0u, 0u, impl_->tileDim, impl_->tileDim, 1u};
    d3d11Ctx->CopySubresourceRegion(impl_->atlasD3D11.Get(), 0u,
                                    tileX * impl_->tileDim, tileY * impl_->tileDim, 0u,
                                    impl_->downsampleUavTex.Get(), 0u, &srcBox);
    ++impl_->uploadsThisFrame;

    // Inset UV rect by half a texel to eliminate cross-tile bilinear bleeding
    const float invAtlas = 1.0f / static_cast<float>(kAtlasDim);
    const float inset = 0.5f * invAtlas;
    const float tileSpan = static_cast<float>(impl_->tileDim) * invAtlas;
    RtDynMaterialMeta meta{};
    meta.atlasUvRect = {
        static_cast<float>(tileX * impl_->tileDim) * invAtlas + inset,
        static_cast<float>(tileY * impl_->tileDim) * invAtlas + inset,
        tileSpan - 2.0f * inset,
        tileSpan - 2.0f * inset,
    };
    meta.meanAlbedo = fallbackMeanAlbedo;
    meta.flags = 1u | (isEmissive ? 2u : 0u);

    uint32_t metaIdx = RT_INVALID_INDEX;
    const auto fbIt = impl_->fallbackKeyToMeta.find(key);
    if (fbIt != impl_->fallbackKeyToMeta.end()) {
        metaIdx = fbIt->second;
        impl_->metaTable[metaIdx] = meta;
        impl_->fallbackKeyToMeta.erase(fbIt);
        impl_->MarkMetaDirty();
    } else {
        metaIdx = impl_->AllocateMetaEntry(meta);
    }

    Impl::TileSlot& slot = impl_->tiles[tileIdx];
    slot.occupied = true;
    slot.key = key;
    slot.lastUsedFrame = impl_->currentFrame;
    slot.metaIdx = metaIdx;
    impl_->keyToTile[key] = tileIdx;
    return metaIdx;
}

void RtDynTexAtlas::UploadMetaToD3D12(uint32_t ringSlot) {
    if (!impl_->initialized) return;
    const uint32_t slot = ringSlot % RT_FRAME_RING_SLOTS;
    if (!impl_->metaDirty[slot] || impl_->metaTable.empty()) return;

    void* mapped = nullptr;
    const D3D12_RANGE emptyRange{0, 0};
    if (SUCCEEDED(impl_->metaUpload[slot]->Map(0u, &emptyRange, &mapped)) && mapped) {
        std::memcpy(mapped, impl_->metaTable.data(), impl_->metaTable.size() * sizeof(RtDynMaterialMeta));
        impl_->metaUpload[slot]->Unmap(0u, nullptr);
        impl_->metaDirty[slot] = false;
    }
}

bool RtDynTexAtlas::Initialized() const { return impl_->initialized; }
ID3D12Resource* RtDynTexAtlas::AtlasResourceD3D12() const { return impl_->atlasD3D12.Get(); }
ID3D12Resource* RtDynTexAtlas::MaterialMetaBufferD3D12(uint32_t ringSlot) const {
    return impl_->metaUpload[ringSlot % RT_FRAME_RING_SLOTS].Get();
}
uint32_t RtDynTexAtlas::MaterialMetaCount() const { return static_cast<uint32_t>(impl_->metaTable.size()); }
uint32_t RtDynTexAtlas::ActiveTileCount() const { return static_cast<uint32_t>(impl_->keyToTile.size()); }

// ============================================================================
// RtReflections Implementation
// ============================================================================
struct RtReflections::Impl {
    ComPtr<ID3D12Device5>        d3d12Device;
    ComPtr<ID3D11Device>         d3d11Device;
    RtReflectionsHeapSlice       heapSlice{};
    RtDynTexAtlas                dynTexAtlas;

    ComPtr<ID3D12RootSignature>  rootSig;
    ComPtr<ID3D12RootSignature>  rootSigHiZ;
    ComPtr<ID3D12CommandSignature> dispatchSig;

    ComPtr<ID3D12PipelineState>  psoBuildHiZ;
    ComPtr<ID3D12PipelineState>  psoClassifyAndSsr;
    ComPtr<ID3D12PipelineState>  psoPrepareIndirect;
    ComPtr<ID3D12PipelineState>  psoTraceRefl;
    ComPtr<ID3D12PipelineState>  psoResolveRefl;
    ComPtr<ID3D12PipelineState>  psoScanGlassTiles;
    ComPtr<ID3D12PipelineState>  psoPrepareGlassIndirect;
    ComPtr<ID3D12PipelineState>  psoTraceCompositeGlass;

    // Per-ring upload CBVs (144 B each, aligned to 256 B)
    // Layout per ring slot: [0..11] Hi-Z mip CBs, [12] SyncA CB, [13..15] SyncB Stage 0/1/2 CBs
    static constexpr uint32_t kCbStrideBytes = 256u;
    static constexpr uint32_t kCbsPerRing    = kMaxHiZMips + 4u;
    ComPtr<ID3D12Resource>       passCbUpload[RT_FRAME_RING_SLOTS];
    uint8_t*                     passCbMapped[RT_FRAME_RING_SLOTS]{};

    // Tiny zero-init staging upload buffer (16 B) to reset atomic counters on GPU without CPU stalls
    ComPtr<ID3D12Resource>       zeroCounterUpload;

    // Resolution-dependent DX12 targets (~68 MiB @ 1080p)
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t hizMipCount = 0u;
    uint32_t rayQueueCapacity = 0u;
    uint32_t glassTilesX = 0u;
    uint32_t glassTilesY = 0u;
    uint32_t glassMaxTiles = 0u;

    ComPtr<ID3D12Resource> hizDepth;                 // R32_FLOAT mip chain (10.55 MiB @ 1080p)
    ComPtr<ID3D12Resource> rtSpecRadianceHitDist;    // RGBA16F (15.82 MiB)
    ComPtr<ID3D12Resource> denoiseSpecNormalRough;   // R10G10B10A2_UNORM (7.91 MiB)
    ComPtr<ID3D12Resource> rtSpecValidationMask;     // R8_UINT (1.98 MiB)
    ComPtr<ID3D12Resource> rtSpecVirtualMv;          // RG16F (demand-allocated only if writeVirtualMv)
    ComPtr<ID3D12Resource> rayQueueBuf;              // 8 B * W * H (15.82 MiB, 0 overflow!)
    ComPtr<ID3D12Resource> rayCounterBuf;            // 4 B atomic counter
    ComPtr<ID3D12Resource> rayIndirectArgsBuf;       // 12 B D3D12_DISPATCH_ARGUMENTS

    ComPtr<ID3D12Resource> glassActiveTilesBuf;      // 4 B * tilesX * tilesY (0.13 MiB)
    ComPtr<ID3D12Resource> glassTileCounterBuf;      // 4 B atomic counter
    ComPtr<ID3D12Resource> glassIndirectArgsBuf;     // 12 B D3D12_DISPATCH_ARGUMENTS
    ComPtr<ID3D12Resource> rtGlassSpecRadHitDist;    // RGBA16F (15.82 MiB)
    ComPtr<ID3D12Resource> rtGlassNormalRough;       // R10G10B10A2_UNORM (7.91 MiB)
    ComPtr<ID3D12Resource> rtGlassValidMask;         // R8_UINT (1.98 MiB)
    ComPtr<ID3D12Resource> rtGlassVirtualMv;         // RG16F (demand-allocated)

    // Demand-allocated Sync B 3-pass sparse glass denoiser targets (0 MiB on glass-free maps!)
    ComPtr<ID3D12Resource> rtGlassMetaTint;          // RGBA16F (u0: recovered glass tint + transmittance)
    ComPtr<ID3D12Resource> rtGlassHist[2];           // RGBA16F ping-pong (t8 prev / u4 curr: rgb=refl, a=histLen)
    ComPtr<ID3D12Resource> prevGlassDepth;           // R32_FLOAT (t9: prev-frame glass depth)
    ComPtr<ID3D12Resource> prevGlassNormRough;       // R10G10B10A2_UNORM (t10: prev-frame packed glass normal+rough)
    D3D12_RESOURCE_STATES  glassHistState[2]{
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
    };
    uint32_t               glassHistWriteIdx = 0u;
    bool                   hasPrevGlassHistory = false;
    uint32_t               framesSinceGlass = 0u;

    uint32_t lastRequestedWidth = 0u;
    uint32_t lastRequestedHeight = 0u;
    uint32_t idleFrames = 0u;
    uint32_t idleReallocCount = 0u;
    bool     initialized = false;

    D3D12_RESOURCE_STATES rayQueueState = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES rayCounterState = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES rayIndirectArgsState = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES glassActiveTilesState = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES glassTileCounterState = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES glassIndirectArgsState = D3D12_RESOURCE_STATE_COMMON;

    static void PushBufferTransition(D3D12_RESOURCE_BARRIER* out, uint32_t& nb, ID3D12Resource* res,
                                     D3D12_RESOURCE_STATES& curState, D3D12_RESOURCE_STATES dstState) {
        if (!res || curState == dstState) return;
        out[nb++] = MakeTransition(res, curState, dstState);
        curState = dstState;
    }

    void ReleaseResolutionTargets() {
        hizDepth.Reset();
        rtSpecRadianceHitDist.Reset();
        denoiseSpecNormalRough.Reset();
        rtSpecValidationMask.Reset();
        rtSpecVirtualMv.Reset();
        rayQueueBuf.Reset();
        rayCounterBuf.Reset();
        rayIndirectArgsBuf.Reset();
        glassActiveTilesBuf.Reset();
        glassTileCounterBuf.Reset();
        glassIndirectArgsBuf.Reset();
        rtGlassSpecRadHitDist.Reset();
        rtGlassNormalRough.Reset();
        rtGlassValidMask.Reset();
        rtGlassVirtualMv.Reset();
        rtGlassMetaTint.Reset();
        rtGlassHist[0].Reset();
        rtGlassHist[1].Reset();
        prevGlassDepth.Reset();
        prevGlassNormRough.Reset();
        glassHistState[0] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        glassHistState[1] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        glassHistWriteIdx = 0u;
        hasPrevGlassHistory = false;
        framesSinceGlass = 0u;
        width = height = hizMipCount = rayQueueCapacity = 0u;
        glassTilesX = glassTilesY = glassMaxTiles = 0u;
        rayQueueState = D3D12_RESOURCE_STATE_COMMON;
        rayCounterState = D3D12_RESOURCE_STATE_COMMON;
        rayIndirectArgsState = D3D12_RESOURCE_STATE_COMMON;
        glassActiveTilesState = D3D12_RESOURCE_STATE_COMMON;
        glassTileCounterState = D3D12_RESOURCE_STATE_COMMON;
        glassIndirectArgsState = D3D12_RESOURCE_STATE_COMMON;
    }

    bool EnsureVirtualMvTargets(std::string& error) {
        if (rtSpecVirtualMv && rtGlassVirtualMv) return true;
        if (width == 0u || height == 0u) return false;
        rtSpecVirtualMv = CreateTexture2D(d3d12Device.Get(), width, height, 1u, DXGI_FORMAT_R16G16_FLOAT,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                          error, "CreateTexture2D(rtSpecVirtualMv)");
        if (!rtSpecVirtualMv) return false;
        rtGlassVirtualMv = CreateTexture2D(d3d12Device.Get(), width, height, 1u, DXGI_FORMAT_R16G16_FLOAT,
                                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                           error, "CreateTexture2D(rtGlassVirtualMv)");
        return rtGlassVirtualMv != nullptr;
    }

    bool EnsureGlassDenoiseTargets(std::string& error) {
        if (rtGlassMetaTint && rtGlassHist[0] && rtGlassHist[1] && prevGlassDepth && prevGlassNormRough) {
            return true;
        }
        if (width == 0u || height == 0u || !d3d12Device) return false;
        auto* dev = d3d12Device.Get();
        rtGlassMetaTint = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                          error, "CreateTexture2D(rtGlassMetaTint)");
        rtGlassHist[0] = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                         error, "CreateTexture2D(rtGlassHist0)");
        rtGlassHist[1] = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                         error, "CreateTexture2D(rtGlassHist1)");
        prevGlassDepth = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R32_FLOAT,
                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_FLAG_NONE,
                                         error, "CreateTexture2D(prevGlassDepth)");
        prevGlassNormRough = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R10G10B10A2_UNORM,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_FLAG_NONE,
                                             error, "CreateTexture2D(prevGlassNormRough)");
        if (!rtGlassMetaTint || !rtGlassHist[0] || !rtGlassHist[1] || !prevGlassDepth || !prevGlassNormRough) {
            rtGlassMetaTint.Reset();
            rtGlassHist[0].Reset();
            rtGlassHist[1].Reset();
            prevGlassDepth.Reset();
            prevGlassNormRough.Reset();
            return false;
        }
        glassHistState[0] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        glassHistState[1] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        glassHistWriteIdx = 0u;
        hasPrevGlassHistory = false;
        return true;
    }

    bool CreateRootSignature(std::string& error) {
        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = kFixedSrvCount;
        srvRange.BaseShaderRegister = 1u; // t1..t29, space0
        srvRange.RegisterSpace = 0u;
        srvRange.OffsetInDescriptorsFromTableStart = 0u;

        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = kFixedUavCount;
        uavRange.BaseShaderRegister = 0u; // u0..u7, space0
        uavRange.RegisterSpace = 0u;
        uavRange.OffsetInDescriptorsFromTableStart = 0u;

        // SM 6.5 Tier 3 unbounded bindless spaces 1..4
        D3D12_DESCRIPTOR_RANGE bindlessRanges[4]{};
        for (uint32_t i = 0u; i < 4u; ++i) {
            bindlessRanges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            bindlessRanges[i].NumDescriptors = UINT_MAX; // unbounded
            bindlessRanges[i].BaseShaderRegister = 0u;
            bindlessRanges[i].RegisterSpace = i + 1u; // space1..space4
            bindlessRanges[i].OffsetInDescriptorsFromTableStart = 0u;
        }

        D3D12_ROOT_PARAMETER params[11]{};
        // 0..3: Root CBVs b0..b3
        for (uint32_t i = 0u; i < 4u; ++i) {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[i].Descriptor.ShaderRegister = i;
            params[i].Descriptor.RegisterSpace = 0u;
            params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }
        // 4: Root SRV t0 (TLAS)
        params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[4].Descriptor.ShaderRegister = 0u;
        params[4].Descriptor.RegisterSpace = 0u;
        params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        // 5: Fixed SRV table t1..t29
        params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[5].DescriptorTable.NumDescriptorRanges = 1u;
        params[5].DescriptorTable.pDescriptorRanges = &srvRange;
        params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        // 6: Fixed UAV table u0..u7
        params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[6].DescriptorTable.NumDescriptorRanges = 1u;
        params[6].DescriptorTable.pDescriptorRanges = &uavRange;
        params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        // 7..10: Unbounded bindless tables (space1..space4)
        for (uint32_t i = 0u; i < 4u; ++i) {
            params[7u + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[7u + i].DescriptorTable.NumDescriptorRanges = 1u;
            params[7u + i].DescriptorTable.pDescriptorRanges = &bindlessRanges[i];
            params[7u + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }

        D3D12_STATIC_SAMPLER_DESC samplers[5]{};
        auto setSampler = [](D3D12_STATIC_SAMPLER_DESC& s, UINT reg, D3D12_FILTER f, D3D12_TEXTURE_ADDRESS_MODE addr) {
            s.Filter = f;
            s.AddressU = s.AddressV = s.AddressW = addr;
            s.MaxLOD = D3D12_FLOAT32_MAX;
            s.MaxAnisotropy = 1u;
            s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
            s.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
            s.ShaderRegister = reg;
            s.RegisterSpace = 0u;
            s.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        };
        setSampler(samplers[0], 0u, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
        setSampler(samplers[1], 1u, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
        setSampler(samplers[2], 2u, D3D12_FILTER_MIN_MAG_MIP_POINT,  D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
        setSampler(samplers[3], 3u, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_MIRROR);
        setSampler(samplers[4], 4u, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_BORDER);

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = static_cast<UINT>(std::size(params));
        rsDesc.pParameters = params;
        rsDesc.NumStaticSamplers = static_cast<UINT>(std::size(samplers));
        rsDesc.pStaticSamplers = samplers;
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        ComPtr<ID3DBlob> sigBlob, errBlob;
        HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
        if (FAILED(hr)) {
            error = errBlob ? std::string(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize())
                            : FormatHresult("D3D12SerializeRootSignature(RtReflections)", hr);
            return false;
        }
        hr = d3d12Device->CreateRootSignature(0u, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&rootSig));
        if (FAILED(hr)) {
            error = FormatHresult("CreateRootSignature(RtReflections)", hr);
            return false;
        }

        // Dedicated lean Root Signature for BuildHiZCS: b0, b3, SRV(t30), UAV(u0).
        // Keeping Hi-Z src at t30 leaves t27 cleanly dedicated to WorldLightGrid in rootSig (0 extra slots).
        D3D12_DESCRIPTOR_RANGE hizSrv{};
        hizSrv.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        hizSrv.NumDescriptors = 1u;
        hizSrv.BaseShaderRegister = 30u;
        hizSrv.RegisterSpace = 0u;
        D3D12_DESCRIPTOR_RANGE hizUav{};
        hizUav.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        hizUav.NumDescriptors = 1u;
        hizUav.BaseShaderRegister = 0u;
        hizUav.RegisterSpace = 0u;

        D3D12_ROOT_PARAMETER hizParams[4]{};
        hizParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        hizParams[0].Descriptor.ShaderRegister = 0u;
        hizParams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        hizParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        hizParams[1].Descriptor.ShaderRegister = 3u;
        hizParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        hizParams[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        hizParams[2].DescriptorTable.NumDescriptorRanges = 1u;
        hizParams[2].DescriptorTable.pDescriptorRanges = &hizSrv;
        hizParams[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        hizParams[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        hizParams[3].DescriptorTable.NumDescriptorRanges = 1u;
        hizParams[3].DescriptorTable.pDescriptorRanges = &hizUav;
        hizParams[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC hizRsDesc{};
        hizRsDesc.NumParameters = 4u;
        hizRsDesc.pParameters = hizParams;
        ComPtr<ID3DBlob> hizSigBlob, hizErrBlob;
        hr = D3D12SerializeRootSignature(&hizRsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &hizSigBlob, &hizErrBlob);
        if (FAILED(hr)) {
            error = hizErrBlob ? std::string(static_cast<const char*>(hizErrBlob->GetBufferPointer()), hizErrBlob->GetBufferSize())
                               : FormatHresult("D3D12SerializeRootSignature(RtReflectionsHiZ)", hr);
            return false;
        }
        hr = d3d12Device->CreateRootSignature(0u, hizSigBlob->GetBufferPointer(), hizSigBlob->GetBufferSize(), IID_PPV_ARGS(&rootSigHiZ));
        if (FAILED(hr)) {
            error = FormatHresult("CreateRootSignature(RtReflectionsHiZ)", hr);
            return false;
        }
        return true;
    }

    bool CreateComputePsoWithSig(ID3D12RootSignature* rs, const RtShaderBytecodeView& bc,
                                 ComPtr<ID3D12PipelineState>& outPso,
                                 const char* name, std::string& error) {
        if (!bc.Valid()) {
            outPso.Reset();
            return true;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = rs;
        d.CS.pShaderBytecode = bc.data;
        d.CS.BytecodeLength = bc.size;
        HRESULT hr = d3d12Device->CreateComputePipelineState(&d, IID_PPV_ARGS(&outPso));
        if (FAILED(hr)) {
            error = FormatHresult(name, hr);
            return false;
        }
        return true;
    }

    bool CreateComputePso(const RtShaderBytecodeView& bc, ComPtr<ID3D12PipelineState>& outPso,
                          const char* name, std::string& error) {
        return CreateComputePsoWithSig(rootSig.Get(), bc, outPso, name, error);
    }

    uint32_t RingDescriptorBase(uint32_t ringSlot) const {
        return heapSlice.baseSlot + (ringSlot % RT_FRAME_RING_SLOTS) * kRequiredDescriptorsPerFrame;
    }

    void BindCommonRootParameters(ID3D12GraphicsCommandList4* cmd, const RtReflectionsCommonInputs& common,
                                  D3D12_GPU_VIRTUAL_ADDRESS passCbVa,
                                  uint32_t srvTableSlot, uint32_t uavTableSlot) {
        cmd->SetComputeRootSignature(rootSig.Get());
        cmd->SetComputeRootConstantBufferView(0u, common.frameParamsCb);
        cmd->SetComputeRootConstantBufferView(1u, common.hdriParamsCb);
        cmd->SetComputeRootConstantBufferView(2u, common.weatherCb);
        cmd->SetComputeRootConstantBufferView(3u, passCbVa);
        cmd->SetComputeRootShaderResourceView(4u, common.tlasGpuVa);
        cmd->SetComputeRootDescriptorTable(5u, GpuHandleAt(heapSlice.shaderVisibleHeap, srvTableSlot, heapSlice.descriptorSize));
        cmd->SetComputeRootDescriptorTable(6u, GpuHandleAt(heapSlice.shaderVisibleHeap, uavTableSlot, heapSlice.descriptorSize));
        cmd->SetComputeRootDescriptorTable(7u, heapSlice.bindlessTexSpace1);
        cmd->SetComputeRootDescriptorTable(8u, heapSlice.bindlessVbSpace2);
        cmd->SetComputeRootDescriptorTable(9u, heapSlice.bindlessIbSpace3);
        cmd->SetComputeRootDescriptorTable(10u, heapSlice.bindlessTriMatSpace4);
    }

    void WriteCommonSharedSrvs(uint32_t srvBase, const RtReflectionsCommonInputs& c) {
        auto* dev = d3d12Device.Get();
        auto* heap = heapSlice.shaderVisibleHeap;
        const uint32_t ds = heapSlice.descriptorSize;
        // t11..t23, t28 (slots offset by (tReg - 1))
        WriteTex2DSrv(dev, c.envMapLighting,   CpuHandleAt(heap, srvBase + 10u, ds));
        WriteTex2DSrv(dev, c.envMapBackdrop,   CpuHandleAt(heap, srvBase + 11u, ds));
        WriteTexCubeSrv(dev, c.envSpecularCube,CpuHandleAt(heap, srvBase + 12u, ds));
        WriteTex2DSrv(dev, c.brdfLut,          CpuHandleAt(heap, srvBase + 13u, ds), DXGI_FORMAT_R16G16_FLOAT);
        WriteStructuredSrv(dev, c.instancesBuf, c.instanceCount, sizeof(RayInstanceInfo), CpuHandleAt(heap, srvBase + 14u, ds));
        WriteStructuredSrv(dev, c.materialsBuf, c.materialCount, sizeof(RayMaterial),     CpuHandleAt(heap, srvBase + 15u, ds));
        WriteStructuredSrv(dev, c.matOverridesBuf, RT_MAX_MATERIAL_OVERRIDES, sizeof(MaterialOverrideEntry), CpuHandleAt(heap, srvBase + 16u, ds));
        WriteStructuredSrv(dev, c.lightsBuf,    c.lightCount, sizeof(UnifiedLight),       CpuHandleAt(heap, srvBase + 17u, ds));
        WriteStructuredSrv(dev, c.smokesBuf,    (std::max)(c.smokeCount, 1u), sizeof(RtSmokeVolume), CpuHandleAt(heap, srvBase + 18u, ds));
        WriteStructuredSrv(dev, c.sharcHashKeysBuf, (std::max)(c.sharcSlotCount, 1u), 8u, CpuHandleAt(heap, srvBase + 19u, ds));
        WriteStructuredSrv(dev, c.sharcRadSkyBuf,   (std::max)(c.sharcSlotCount, 1u), 8u, CpuHandleAt(heap, srvBase + 20u, ds));
        WriteTex2DSrv(dev, dynTexAtlas.AtlasResourceD3D12(), CpuHandleAt(heap, srvBase + 21u, ds), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
        WriteStructuredSrv(dev, dynTexAtlas.MaterialMetaBufferD3D12(c.ringSlot),
                           (std::max)(dynTexAtlas.MaterialMetaCount(), 1u), sizeof(RtDynMaterialMeta),
                           CpuHandleAt(heap, srvBase + 22u, ds));
        WriteStructuredSrv(dev, c.worldLightGridBuf,
                           c.worldLightGridBuf ? kWorldLightGridWords : 1u, 4u,
                           CpuHandleAt(heap, srvBase + 26u, ds)); // t27: WorldLightGrid
        WriteStructuredSrv(dev, c.envDiffuseSh9Buf, 7u, 16u, CpuHandleAt(heap, srvBase + 27u, ds));
        WriteStructuredSrv(dev, c.sharcMetaBuf,     (std::max)(c.sharcSlotCount, 1u), 4u, CpuHandleAt(heap, srvBase + 28u, ds));
    }
};

RtReflections::RtReflections() : impl_(std::make_unique<Impl>()) {}
RtReflections::~RtReflections() { Shutdown(); }

bool RtReflections::Initialize(ID3D12Device5* d3d12Device,
                               ID3D11Device* d3d11Device,
                               const RtReflectionsShaders& shaders,
                               const RtReflectionsHeapSlice& heapSlice,
                               std::string& error) {
    Shutdown();
    if (!d3d12Device || !heapSlice.shaderVisibleHeap ||
        heapSlice.slotCount < kRequiredDescriptorsPerFrame * RT_FRAME_RING_SLOTS ||
        heapSlice.descriptorSize == 0u) {
        error = "RtReflections::Initialize invalid device or descriptor heap slice";
        return false;
    }

    impl_->d3d12Device = d3d12Device;
    impl_->d3d11Device = d3d11Device;
    impl_->heapSlice = heapSlice;

    // Verify TypedUAVLoadAdditionalFormats (required for R8_UINT / RGBA16F UAV read-modify-write in
    // TraceReflectionsCS, ResolveReflectionsCS, and TraceAndCompositeGlassCS).
    D3D12_FEATURE_DATA_D3D12_OPTIONS opts{};
    if (FAILED(d3d12Device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts))) ||
        !opts.TypedUAVLoadAdditionalFormats) {
        error = "RtReflections::Initialize requires D3D12 TypedUAVLoadAdditionalFormats support";
        Shutdown();
        return false;
    }

    if (!impl_->CreateRootSignature(error)) {
        Shutdown();
        return false;
    }

    // Create ExecuteIndirect Dispatch command signature
    D3D12_INDIRECT_ARGUMENT_DESC argDesc{};
    argDesc.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    D3D12_COMMAND_SIGNATURE_DESC sigDesc{};
    sigDesc.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
    sigDesc.NumArgumentDescs = 1u;
    sigDesc.pArgumentDescs = &argDesc;
    HRESULT hr = d3d12Device->CreateCommandSignature(&sigDesc, nullptr, IID_PPV_ARGS(&impl_->dispatchSig));
    if (FAILED(hr)) {
        error = FormatHresult("CreateCommandSignature(Dispatch)", hr);
        Shutdown();
        return false;
    }

    // Create Compute PSOs (BuildHiZ uses dedicated rootSigHiZ)
    if (!impl_->CreateComputePsoWithSig(impl_->rootSigHiZ.Get(), shaders.buildHiZCs, impl_->psoBuildHiZ, "PSO(BuildHiZCS)", error) ||
        !impl_->CreateComputePso(shaders.classifyAndSsrCs,     impl_->psoClassifyAndSsr,       "PSO(ClassifyAndSsrCS)", error) ||
        !impl_->CreateComputePso(shaders.prepareIndirectCs,    impl_->psoPrepareIndirect,      "PSO(PrepareIndirectCS)", error) ||
        !impl_->CreateComputePso(shaders.traceReflCs,          impl_->psoTraceRefl,            "PSO(TraceReflectionsCS)", error) ||
        !impl_->CreateComputePso(shaders.resolveReflCs,        impl_->psoResolveRefl,          "PSO(ResolveReflectionsCS)", error) ||
        !impl_->CreateComputePso(shaders.scanGlassTilesCs,     impl_->psoScanGlassTiles,       "PSO(ScanGlassTilesCS)", error) ||
        !impl_->CreateComputePso(shaders.prepareGlassIndirect, impl_->psoPrepareGlassIndirect, "PSO(PrepareGlassIndirectCS)", error) ||
        !impl_->CreateComputePso(shaders.traceCompositeGlass,  impl_->psoTraceCompositeGlass,  "PSO(TraceAndCompositeGlassCS)", error)) {
        Shutdown();
        return false;
    }

    // Per-frame-ring CB upload buffers (persistently mapped)
    const uint64_t cbBytes = static_cast<uint64_t>(Impl::kCbsPerRing) * Impl::kCbStrideBytes;
    for (uint32_t s = 0u; s < RT_FRAME_RING_SLOTS; ++s) {
        impl_->passCbUpload[s] = CreateUploadBuffer(d3d12Device, cbBytes, error, "CreateUploadBuffer(passCb)");
        if (!impl_->passCbUpload[s]) {
            Shutdown();
            return false;
        }
        void* p = nullptr;
        const D3D12_RANGE emptyRange{0, 0};
        hr = impl_->passCbUpload[s]->Map(0u, &emptyRange, &p);
        if (FAILED(hr) || !p) {
            error = FormatHresult("Map(passCbUpload)", hr);
            Shutdown();
            return false;
        }
        impl_->passCbMapped[s] = static_cast<uint8_t*>(p);
    }

    // 16-byte GPU zero buffer for atomic counter resets
    impl_->zeroCounterUpload = CreateUploadBuffer(d3d12Device, 256u, error, "CreateUploadBuffer(zeroCounter)");
    if (!impl_->zeroCounterUpload) {
        Shutdown();
        return false;
    }
    void* zp = nullptr;
    const D3D12_RANGE emptyRange{0, 0};
    if (SUCCEEDED(impl_->zeroCounterUpload->Map(0u, &emptyRange, &zp)) && zp) {
        std::memset(zp, 0, 16u);
        impl_->zeroCounterUpload->Unmap(0u, nullptr);
    }

    // Initialize D3D11->D3D12 LRU econ-skin texture atlas when D3D11 device is supplied
    if (d3d11Device) {
        if (!impl_->dynTexAtlas.Initialize(d3d11Device, d3d12Device, RtDynTexAtlas::kDefaultTileDim, error)) {
            Shutdown();
            return false;
        }
    }

    impl_->initialized = true;
    return true;
}

bool RtReflections::Resize(uint32_t width, uint32_t height, std::string& error) {
    if (!impl_->initialized || !impl_->d3d12Device) {
        error = "RtReflections::Resize called before Initialize";
        return false;
    }
    if (width == 0u || height == 0u) {
        impl_->lastRequestedWidth = 0u;
        impl_->lastRequestedHeight = 0u;
        impl_->ReleaseResolutionTargets();
        return true;
    }
    impl_->lastRequestedWidth = width;
    impl_->lastRequestedHeight = height;
    impl_->idleFrames = 0u;
    if (impl_->width == width && impl_->height == height && impl_->rtSpecRadianceHitDist) {
        return true;
    }

    impl_->ReleaseResolutionTargets();

    auto* dev = impl_->d3d12Device.Get();
    const uint32_t mips = ComputeMipCount(width, height);
    const uint32_t rayCap = width * height;
    const uint32_t tilesX = (width + 7u) / 8u;
    const uint32_t tilesY = (height + 7u) / 8u;
    const uint32_t maxTiles = tilesX * tilesY;

    impl_->hizDepth = CreateTexture2D(dev, width, height, static_cast<uint16_t>(mips), DXGI_FORMAT_R32_FLOAT,
                                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateTexture2D(hizDepth)");
    impl_->rtSpecRadianceHitDist = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateTexture2D(rtSpecRadHitDist)");
    impl_->denoiseSpecNormalRough = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R10G10B10A2_UNORM,
                                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateTexture2D(denoiseNormRough)");
    impl_->rtSpecValidationMask = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R8_UINT,
                                                  D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateTexture2D(specValidMask)");

    impl_->rayQueueBuf = CreateDefaultBuffer(dev, static_cast<uint64_t>(rayCap) * sizeof(RtReflectionRayItem),
                                             D3D12_RESOURCE_STATE_COMMON,
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateBuffer(rayQueue)");
    impl_->rayCounterBuf = CreateDefaultBuffer(dev, 16u, D3D12_RESOURCE_STATE_COMMON,
                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateBuffer(rayCounter)");
    impl_->rayIndirectArgsBuf = CreateDefaultBuffer(dev, 16u, D3D12_RESOURCE_STATE_COMMON,
                                                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateBuffer(rayIndirectArgs)");

    impl_->glassActiveTilesBuf = CreateDefaultBuffer(dev, static_cast<uint64_t>(maxTiles) * sizeof(uint32_t),
                                                     D3D12_RESOURCE_STATE_COMMON,
                                                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateBuffer(glassActiveTiles)");
    impl_->glassTileCounterBuf = CreateDefaultBuffer(dev, 16u, D3D12_RESOURCE_STATE_COMMON,
                                                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateBuffer(glassTileCounter)");
    impl_->glassIndirectArgsBuf = CreateDefaultBuffer(dev, 16u, D3D12_RESOURCE_STATE_COMMON,
                                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateBuffer(glassIndirectArgs)");
    impl_->rtGlassSpecRadHitDist = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateTexture2D(rtGlassSpecRadHitDist)");
    impl_->rtGlassNormalRough = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R10G10B10A2_UNORM,
                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateTexture2D(rtGlassNormRough)");
    impl_->rtGlassValidMask = CreateTexture2D(dev, width, height, 1u, DXGI_FORMAT_R8_UINT,
                                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, error, "CreateTexture2D(rtGlassValidMask)");

    if (!impl_->hizDepth || !impl_->rtSpecRadianceHitDist || !impl_->denoiseSpecNormalRough ||
        !impl_->rtSpecValidationMask || !impl_->rayQueueBuf || !impl_->rayCounterBuf ||
        !impl_->rayIndirectArgsBuf || !impl_->glassActiveTilesBuf || !impl_->glassTileCounterBuf ||
        !impl_->glassIndirectArgsBuf || !impl_->rtGlassSpecRadHitDist || !impl_->rtGlassNormalRough ||
        !impl_->rtGlassValidMask) {
        impl_->ReleaseResolutionTargets();
        return false;
    }

    impl_->width = width;
    impl_->height = height;
    impl_->hizMipCount = mips;
    impl_->rayQueueCapacity = rayCap;
    impl_->glassTilesX = tilesX;
    impl_->glassTilesY = tilesY;
    impl_->glassMaxTiles = maxTiles;
    return true;
}

void RtReflections::Shutdown() {
    if (!impl_) return;
    impl_->ReleaseResolutionTargets();
    impl_->dynTexAtlas.Shutdown();
    for (uint32_t s = 0u; s < RT_FRAME_RING_SLOTS; ++s) {
        if (impl_->passCbUpload[s] && impl_->passCbMapped[s]) {
            impl_->passCbUpload[s]->Unmap(0u, nullptr);
            impl_->passCbMapped[s] = nullptr;
        }
        impl_->passCbUpload[s].Reset();
    }
    impl_->zeroCounterUpload.Reset();
    impl_->psoBuildHiZ.Reset();
    impl_->psoClassifyAndSsr.Reset();
    impl_->psoPrepareIndirect.Reset();
    impl_->psoTraceRefl.Reset();
    impl_->psoResolveRefl.Reset();
    impl_->psoScanGlassTiles.Reset();
    impl_->psoPrepareGlassIndirect.Reset();
    impl_->psoTraceCompositeGlass.Reset();
    impl_->dispatchSig.Reset();
    impl_->rootSigHiZ.Reset();
    impl_->rootSig.Reset();
    impl_->d3d11Device.Reset();
    impl_->d3d12Device.Reset();
    impl_->lastRequestedWidth = 0u;
    impl_->lastRequestedHeight = 0u;
    impl_->idleFrames = 0u;
    impl_->idleReallocCount = 0u;
    impl_->initialized = false;
}

void RtReflections::PollIdleRelease(bool activeThisFrame) {
    if (activeThisFrame) {
        impl_->idleFrames = 0u;
        return;
    }
    if (++impl_->idleFrames >= kIdleReleaseFrames && impl_->rtSpecRadianceHitDist) {
        impl_->ReleaseResolutionTargets();
    }
}

RtReflectionsPassParams RtReflections::BuildSyncAPassParams(const RtReflectionsCommonInputs& common,
                                                            uint32_t width, uint32_t height,
                                                            uint32_t hizMipCount, uint32_t rayCapacity,
                                                            uint32_t dynMatCount) {
    RtReflectionsPassParams p{};
    uint32_t flags = 0u;
    if (common.sharcSlotCount > 0u && common.sharcHashKeysBuf && common.sharcRadSkyBuf && common.sharcMetaBuf) {
        flags |= RT_REFL_FLAG_SHARC_ENABLED;
    }
    if (common.writeVirtualMv)   flags |= RT_REFL_FLAG_WRITE_VIRTUAL_MV;
    if (common.windRefitActive)  flags |= RT_REFL_FLAG_WIND_REFIT_ACTIVE;
    if (common.particleShadows)  flags |= RT_REFL_FLAG_PARTICLE_SHADOWS;
    if (common.worldLightGridBuf && common.worldGridOriginAndSize.w > 0.0f) {
        flags |= RT_REFL_FLAG_WORLD_LIGHT_GRID;
    }

    uint32_t maxBounces = 1u;
    uint32_t maxHitLocalShadows = 1u;
    switch (common.qualityPreset) {
    case RT_QUALITY_PERF:
        p.roughnessParams = {0.18f, 0.30f, 0.28f, 3072.0f};
        flags |= RT_REFL_FLAG_USE_SSR | RT_REFL_FLAG_HALF_RES;
        p.dispatchMeta.z = 20u;
        maxHitLocalShadows = 0u;
        break;
    case RT_QUALITY_HIGH:
        p.roughnessParams = {0.50f, 0.68f, 0.14f, 6144.0f};
        flags |= RT_REFL_FLAG_USE_SSR | RT_REFL_FLAG_ALLOW_MIRROR_B2;
        maxBounces = 2u;
        p.dispatchMeta.z = 36u;
        maxHitLocalShadows = 2u;
        break;
    case RT_QUALITY_OFFLINE:
        p.roughnessParams = {1.00f, 1.01f, 0.00f, 16384.0f};
        flags |= RT_REFL_FLAG_ALLOW_MIRROR_B2; // SSR disabled, trim=0, full unbiased bounces
        maxBounces = 4u;
        p.dispatchMeta.z = 0u;
        maxHitLocalShadows = 2u;
        break;
    case RT_QUALITY_BALANCED:
    default:
        p.roughnessParams = {0.42f, 0.56f, 0.20f, 4096.0f};
        flags |= RT_REFL_FLAG_USE_SSR | RT_REFL_FLAG_ALLOW_MIRROR_B2;
        p.dispatchMeta.z = 28u;
        maxHitLocalShadows = 1u;
        break;
    }
    if (common.pathTraced && common.qualityPreset != RT_QUALITY_OFFLINE) {
        // Every surface traces its real lobe over several bounces: no roughness fade, screen-space or half-res shortcut.
        p.roughnessParams = {1.00f, 1.01f, 0.00f, 16384.0f};
        flags &= ~(RT_REFL_FLAG_USE_SSR | RT_REFL_FLAG_HALF_RES);
        flags |= RT_REFL_FLAG_ALLOW_MIRROR_B2 | RT_REFL_FLAG_PATH_TRACED;
        maxBounces = std::clamp(common.livePathBounces, 1u, 4u);
        p.dispatchMeta.z = 0u;
        maxHitLocalShadows = 2u;
    }

    p.environmentParams.x = (std::max)(0.0f, common.skyGain);
    p.sharcParams = {common.sharcCameraPos.x, common.sharcCameraPos.y, common.sharcCameraPos.z, common.sharcBaseCellSize};
    p.glassParams = {1.52f, 1.5f, common.sharcBaseDist, common.specularIntensity};
    p.hizAndQueue = {width, height, width, height};
    p.passFlags = {flags, maxBounces, (common.sharcSlotCount > 0u) ? (common.sharcSlotCount - 1u) : 0u, dynMatCount};
    p.dispatchMeta.x = hizMipCount;
    p.dispatchMeta.y = rayCapacity;
    p.dispatchMeta.w = maxHitLocalShadows;
    p.sharcExtra = {common.pixelSpreadAngle, 0.025f, 0.015f, static_cast<float>(common.envCubeMipCount > 0u ? common.envCubeMipCount - 1u : 0u)};
    p.worldGridOriginAndSize = (flags & RT_REFL_FLAG_WORLD_LIGHT_GRID) ? common.worldGridOriginAndSize : RtFloat4{};
    return p;
}

RtGlassPassParams RtReflections::BuildSyncBPassParams(const RtGlassSyncBInputs& in,
                                                      uint32_t width, uint32_t height,
                                                      uint32_t dynMatCount) {
    RtGlassPassParams p{};
    const auto& c = in.common;
    uint32_t flags = 0u;
    if (c.sharcSlotCount > 0u && c.sharcHashKeysBuf && c.sharcRadSkyBuf && c.sharcMetaBuf) flags |= RT_GLASS_FLAG_SHARC_ENABLED;
    if (c.windRefitActive)     flags |= RT_GLASS_FLAG_WIND_REFIT_ACTIVE;
    if (in.allowGlassBounce)   flags |= RT_GLASS_FLAG_ALLOW_GLASS_BOUNCE;
    if (c.particleShadows)     flags |= RT_GLASS_FLAG_PARTICLE_SHADOWS;
    if (in.writeDenoiseOutputs) flags |= RT_GLASS_FLAG_WRITE_DENOISE_BUF;
    if (in.directComposite)    flags |= RT_GLASS_FLAG_DIRECT_COMPOSITE;
    if (c.worldLightGridBuf && c.worldGridOriginAndSize.w > 0.0f) {
        flags |= RT_GLASS_FLAG_WORLD_LIGHT_GRID;
    }

    const bool offline = (c.qualityPreset == RT_QUALITY_OFFLINE);
    const uint32_t maxHitLocalShadows = (c.qualityPreset == RT_QUALITY_PERF) ? 0u
                                      : ((c.qualityPreset == RT_QUALITY_BALANCED) ? 1u : 2u);
    p.roughnessParams = {0.40f, 0.60f, offline ? 0.0f : 0.10f, offline ? 16384.0f : 4096.0f};
    p.environmentParams.x = (std::max)(0.0f, c.skyGain);
    p.sharcParams = {c.sharcCameraPos.x, c.sharcCameraPos.y, c.sharcCameraPos.z, c.sharcBaseCellSize};
    p.glassParams = {in.ior, in.thinSlabThickness, in.glassF0, c.specularIntensity};
    const uint32_t tilesX = (width + 7u) / 8u;
    const uint32_t tilesY = (height + 7u) / 8u;
    uint32_t baseDistBits = 0u;
    std::memcpy(&baseDistBits, &c.sharcBaseDist, sizeof(baseDistBits));
    p.tileDims = {tilesX, tilesY, tilesX * tilesY, baseDistBits};
    p.passFlags = {flags, offline ? 4u : 1u, (c.sharcSlotCount > 0u) ? (c.sharcSlotCount - 1u) : 0u, dynMatCount};
    p.dispatchMeta = {std::clamp(in.offlineSppPerPass, 1u, 8u), 0u, 0u, maxHitLocalShadows};
    p.sharcExtra = {c.pixelSpreadAngle, in.dustDiffuseGain, 0.015f, static_cast<float>(c.envCubeMipCount > 0u ? c.envCubeMipCount - 1u : 0u)};
    p.worldGridOriginAndSize = (flags & RT_GLASS_FLAG_WORLD_LIGHT_GRID) ? c.worldGridOriginAndSize : RtFloat4{};
    return p;
}

bool RtReflections::RecordSyncA_PreDenoise(ID3D12GraphicsCommandList4* cmd, const RtReflectionsSyncAInputs& in) {
    if (!impl_->initialized || !cmd ||
        !impl_->psoBuildHiZ || !impl_->psoClassifyAndSsr || !impl_->psoPrepareIndirect || !impl_->psoTraceRefl) {
        return false;
    }

    // Self-healing lazy reallocation after PollIdleRelease() or resolution change (never permanently disable!)
    impl_->idleFrames = 0u;
    if (++impl_->framesSinceGlass > 2u) {
        impl_->hasPrevGlassHistory = false;
    }
    uint32_t reqW = impl_->lastRequestedWidth;
    uint32_t reqH = impl_->lastRequestedHeight;
    if (in.gbufDepth) {
        const D3D12_RESOURCE_DESC d = in.gbufDepth->GetDesc();
        if (d.Width > 0u && d.Height > 0u) {
            reqW = static_cast<uint32_t>(d.Width);
            reqH = d.Height;
        }
    }
    if (reqW == 0u || reqH == 0u) {
        return false;
    }
    if (impl_->width != reqW || impl_->height != reqH || !impl_->rtSpecRadianceHitDist) {
        const bool wasEvicted = (impl_->width == 0u && impl_->lastRequestedWidth > 0u);
        std::string ignoredErr;
        if (!Resize(reqW, reqH, ignoredErr)) {
            return false;
        }
        if (wasEvicted) {
            ++impl_->idleReallocCount;
        }
    }

    const uint32_t ring = in.common.ringSlot % RT_FRAME_RING_SLOTS;
    impl_->dynTexAtlas.UploadMetaToD3D12(ring);

    if (in.common.writeVirtualMv) {
        std::string ignoredErr;
        if (!impl_->EnsureVirtualMvTargets(ignoredErr)) return false;
    }

    auto* dev = impl_->d3d12Device.Get();
    auto* heap = impl_->heapSlice.shaderVisibleHeap;
    const uint32_t ds = impl_->heapSlice.descriptorSize;
    const uint32_t ringBase = impl_->RingDescriptorBase(ring);

    // Disjoint slot layout inside ringBase (144 slots total — EVERY slot written at most once/frame!):
    //   [  0.. 23] : 12 Hi-Z mip build (SRV, UAV) pairs
    //   [ 24.. 52] : Sync A fixed SRVs (t1..t29)
    //   [ 53.. 61] : Sync A fixed UAVs (u0..u8: u6=rayCounter, u8=rayIndirectArgs)
    //   [ 62.. 70] : Resolve fixed UAVs (u0..u8: u7=litOpaqueHdr)
    //   [ 71.. 99] : Resolve fixed SRVs (t1..t29)
    //   [100..128] : Sync B fixed SRVs (t1..t29)
    //   [129..137] : Sync B fixed UAVs (u0..u8: u6=glassCounter, u7=sceneHdr, u8=glassIndirectArgs)
    const uint32_t hizPairBase  = ringBase + 0u;
    const uint32_t syncASrvBase = ringBase + 24u;
    const uint32_t syncAUavBase = ringBase + 53u;

    // 1. Write Sync A fixed SRVs (t1..t29)
    WriteTex2DSrv(dev, in.gbufDepth,           CpuHandleAt(heap, syncASrvBase + 0u, ds), DXGI_FORMAT_R32_FLOAT);
    WriteTex2DSrv(dev, in.gbufNormalRoughness, CpuHandleAt(heap, syncASrvBase + 1u, ds));
    WriteTex2DSrv(dev, in.gbufDiffuseAo,       CpuHandleAt(heap, syncASrvBase + 2u, ds));
    WriteTex2DSrv(dev, in.gbufSpecularF0Metal, CpuHandleAt(heap, syncASrvBase + 3u, ds));
    WriteTex2DSrv(dev, in.gbufCoatAniso,       CpuHandleAt(heap, syncASrvBase + 4u, ds));
    WriteTex2DSrv(dev, in.gbufCoatNormal,      CpuHandleAt(heap, syncASrvBase + 5u, ds));
    WriteTex2DSrv(dev, in.gbufMatMetaNg,       CpuHandleAt(heap, syncASrvBase + 6u, ds), DXGI_FORMAT_R32_UINT);
    WriteTex2DSrv(dev, in.gbufMotionVec,       CpuHandleAt(heap, syncASrvBase + 7u, ds), DXGI_FORMAT_R16G16_FLOAT);
    WriteTex2DSrv(dev, in.prevLitHdr,          CpuHandleAt(heap, syncASrvBase + 8u, ds));
    WriteTex2DSrv(dev, impl_->hizDepth.Get(),  CpuHandleAt(heap, syncASrvBase + 9u, ds), DXGI_FORMAT_R32_FLOAT, impl_->hizMipCount);
    impl_->WriteCommonSharedSrvs(syncASrvBase, in.common);
    WriteStructuredSrv(dev, impl_->rayQueueBuf.Get(), impl_->rayQueueCapacity, sizeof(RtReflectionRayItem), CpuHandleAt(heap, syncASrvBase + 23u, ds));
    WriteRawBufferSrv(dev, impl_->rayCounterBuf.Get(), 1u, CpuHandleAt(heap, syncASrvBase + 24u, ds));
    WriteNullTex2DSrv(dev, CpuHandleAt(heap, syncASrvBase + 25u, ds));
    // Note: syncASrvBase + 26u (t27) is WorldLightGrid written by WriteCommonSharedSrvs above!

    // 2. Write Sync A fixed UAVs (u0..u8) — u6 = rayCounter, u8 = rayIndirectArgs (disjoint, never mutated!)
    WriteTex2DUav(dev, nullptr,                             CpuHandleAt(heap, syncAUavBase + 0u, ds), DXGI_FORMAT_R32_FLOAT, 0u);
    WriteTex2DUav(dev, impl_->rtSpecRadianceHitDist.Get(),  CpuHandleAt(heap, syncAUavBase + 1u, ds));
    WriteTex2DUav(dev, impl_->denoiseSpecNormalRough.Get(), CpuHandleAt(heap, syncAUavBase + 2u, ds), DXGI_FORMAT_R10G10B10A2_UNORM);
    WriteTex2DUav(dev, impl_->rtSpecValidationMask.Get(),   CpuHandleAt(heap, syncAUavBase + 3u, ds), DXGI_FORMAT_R8_UINT);
    WriteTex2DUav(dev, impl_->rtSpecVirtualMv.Get(),        CpuHandleAt(heap, syncAUavBase + 4u, ds), DXGI_FORMAT_R16G16_FLOAT);
    WriteStructuredUav(dev, impl_->rayQueueBuf.Get(), impl_->rayQueueCapacity, sizeof(RtReflectionRayItem), CpuHandleAt(heap, syncAUavBase + 5u, ds));
    WriteRawBufferUav(dev, impl_->rayCounterBuf.Get(), 4u, CpuHandleAt(heap, syncAUavBase + 6u, ds));
    WriteTex2DUav(dev, nullptr,                             CpuHandleAt(heap, syncAUavBase + 7u, ds));
    WriteRawBufferUav(dev, impl_->rayIndirectArgsBuf.Get(), 4u, CpuHandleAt(heap, syncAUavBase + 8u, ds));

    RtReflectionsPassParams baseParams = BuildSyncAPassParams(
        in.common, impl_->width, impl_->height, impl_->hizMipCount,
        impl_->rayQueueCapacity, impl_->dynTexAtlas.MaterialMetaCount());
    // Skip 12-pass BuildHiZCS & SSR whenever prevLitHdr is unavailable (0 wasted Hi-Z passes!)
    if (!in.prevLitHdr) {
        baseParams.passFlags.x &= ~RT_REFL_FLAG_USE_SSR;
    }

    // 3. Zero atomic rayCounterBuf on GPU (0 CPU stalls) + ensure rayQueueBuf UAV + dynTexAtlas SRV
    {
        D3D12_RESOURCE_BARRIER b[3]{};
        uint32_t nb = 0u;
        Impl::PushBufferTransition(b, nb, impl_->rayCounterBuf.Get(), impl_->rayCounterState, D3D12_RESOURCE_STATE_COPY_DEST);
        Impl::PushBufferTransition(b, nb, impl_->rayQueueBuf.Get(),   impl_->rayQueueState,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (ID3D12Resource* atlas = impl_->dynTexAtlas.AtlasResourceD3D12()) {
            b[nb++] = MakeTransition(atlas, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (nb > 0u) cmd->ResourceBarrier(nb, b);
        cmd->CopyBufferRegion(impl_->rayCounterBuf.Get(), 0u, impl_->zeroCounterUpload.Get(), 0u, 4u);
        D3D12_RESOURCE_BARRIER back[1]{};
        uint32_t nbBack = 0u;
        Impl::PushBufferTransition(back, nbBack, impl_->rayCounterBuf.Get(), impl_->rayCounterState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (nbBack > 0u) cmd->ResourceBarrier(nbBack, back);
    }

    // 4. Build Hi-Z conservative depth mip chain (when SSR enabled) using immutable per-mip (SRV, UAV) pairs
    const bool useSsr = (baseParams.passFlags.x & RT_REFL_FLAG_USE_SSR) != 0u;
    if (useSsr) {
        D3D12_RESOURCE_BARRIER toUav = MakeTransition(impl_->hizDepth.Get(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmd->ResourceBarrier(1u, &toUav);
        cmd->SetComputeRootSignature(impl_->rootSigHiZ.Get());
        cmd->SetPipelineState(impl_->psoBuildHiZ.Get());
        cmd->SetComputeRootConstantBufferView(0u, in.common.frameParamsCb);

        uint32_t srcW = impl_->width, srcH = impl_->height;
        for (uint32_t mip = 0u; mip < impl_->hizMipCount; ++mip) {
            const uint32_t dstW = (mip == 0u) ? impl_->width : (std::max)(srcW >> 1u, 1u);
            const uint32_t dstH = (mip == 0u) ? impl_->height : (std::max)(srcH >> 1u, 1u);

            RtReflectionsPassParams mipParams = baseParams;
            mipParams.hizAndQueue = {srcW, srcH, dstW, dstH};
            std::memcpy(impl_->passCbMapped[ring] + mip * Impl::kCbStrideBytes, &mipParams, sizeof(mipParams));
            const D3D12_GPU_VIRTUAL_ADDRESS mipCbVa = impl_->passCbUpload[ring]->GetGPUVirtualAddress() + mip * Impl::kCbStrideBytes;

            const uint32_t pairSrvSlot = hizPairBase + mip * 2u;
            const uint32_t pairUavSlot = pairSrvSlot + 1u;

            if (mip == 0u) {
                WriteTex2DSrv(dev, in.gbufDepth, CpuHandleAt(heap, pairSrvSlot, ds), DXGI_FORMAT_R32_FLOAT);
            } else {
                D3D12_RESOURCE_BARRIER prevSub{};
                prevSub.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                prevSub.Transition.pResource = impl_->hizDepth.Get();
                prevSub.Transition.Subresource = mip - 1u;
                prevSub.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                prevSub.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                cmd->ResourceBarrier(1u, &prevSub);

                D3D12_SHADER_RESOURCE_VIEW_DESC prevMipSrv{};
                prevMipSrv.Format = DXGI_FORMAT_R32_FLOAT;
                prevMipSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                prevMipSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                prevMipSrv.Texture2D.MostDetailedMip = mip - 1u;
                prevMipSrv.Texture2D.MipLevels = 1u;
                dev->CreateShaderResourceView(impl_->hizDepth.Get(), &prevMipSrv, CpuHandleAt(heap, pairSrvSlot, ds));
            }
            WriteTex2DUav(dev, impl_->hizDepth.Get(), CpuHandleAt(heap, pairUavSlot, ds), DXGI_FORMAT_R32_FLOAT, mip);

            cmd->SetComputeRootConstantBufferView(1u, mipCbVa);
            cmd->SetComputeRootDescriptorTable(2u, GpuHandleAt(heap, pairSrvSlot, ds));
            cmd->SetComputeRootDescriptorTable(3u, GpuHandleAt(heap, pairUavSlot, ds));
            cmd->Dispatch((dstW + 7u) / 8u, (dstH + 7u) / 8u, 1u);

            srcW = dstW;
            srcH = dstH;
        }
        D3D12_RESOURCE_BARRIER lastSub{};
        lastSub.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        lastSub.Transition.pResource = impl_->hizDepth.Get();
        lastSub.Transition.Subresource = impl_->hizMipCount - 1u;
        lastSub.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        lastSub.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        cmd->ResourceBarrier(1u, &lastSub);
    }

    // 5. Upload Sync A Pass CB & Dispatch ClassifyAndSsrCS
    std::memcpy(impl_->passCbMapped[ring] + kMaxHiZMips * Impl::kCbStrideBytes, &baseParams, sizeof(baseParams));
    const D3D12_GPU_VIRTUAL_ADDRESS syncACbVa =
        impl_->passCbUpload[ring]->GetGPUVirtualAddress() + kMaxHiZMips * Impl::kCbStrideBytes;

    cmd->SetPipelineState(impl_->psoClassifyAndSsr.Get());
    impl_->BindCommonRootParameters(cmd, in.common, syncACbVa, syncASrvBase, syncAUavBase);
    cmd->Dispatch((impl_->width + 7u) / 8u, (impl_->height + 7u) / 8u, 1u);

    // 6. PrepareIndirectCS: reads rayCounterSrv (t25), writes rayIndirectArgsBuf (u8) — zero descriptor mutation!
    {
        D3D12_RESOURCE_BARRIER b[3]{};
        uint32_t nb = 0u;
        Impl::PushBufferTransition(b, nb, impl_->rayCounterBuf.Get(),      impl_->rayCounterState,      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Impl::PushBufferTransition(b, nb, impl_->rayQueueBuf.Get(),        impl_->rayQueueState,        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Impl::PushBufferTransition(b, nb, impl_->rayIndirectArgsBuf.Get(), impl_->rayIndirectArgsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (nb > 0u) cmd->ResourceBarrier(nb, b);
    }
    cmd->SetPipelineState(impl_->psoPrepareIndirect.Get());
    impl_->BindCommonRootParameters(cmd, in.common, syncACbVa, syncASrvBase, syncAUavBase);
    cmd->Dispatch(1u, 1u, 1u);

    // 7. ExecuteIndirect(TraceReflectionsCS): coherent DXR 1.1 RayQuery over compacted rayQueueBuf
    // Explicit UAV barriers on ALL textures written by ClassifyAndSsrCS and R/M/W by TraceReflectionsCS!
    {
        D3D12_RESOURCE_BARRIER b[4]{};
        uint32_t nb = 0u;
        Impl::PushBufferTransition(b, nb, impl_->rayIndirectArgsBuf.Get(), impl_->rayIndirectArgsState, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        b[nb++] = MakeUavBarrier(impl_->rtSpecRadianceHitDist.Get());
        b[nb++] = MakeUavBarrier(impl_->rtSpecValidationMask.Get());
        if (impl_->rtSpecVirtualMv) {
            b[nb++] = MakeUavBarrier(impl_->rtSpecVirtualMv.Get());
        }
        cmd->ResourceBarrier(nb, b);
    }
    cmd->SetPipelineState(impl_->psoTraceRefl.Get());
    impl_->BindCommonRootParameters(cmd, in.common, syncACbVa, syncASrvBase, syncAUavBase);
    cmd->ExecuteIndirect(impl_->dispatchSig.Get(), 1u, impl_->rayIndirectArgsBuf.Get(), 0u, nullptr, 0u);

    // 8. Restore rayQueue/rayCounter + shared dynTexAtlas COMMON state + UAV barrier on outputs for NRD/SVGF
    {
        D3D12_RESOURCE_BARRIER b[6]{};
        uint32_t nb = 0u;
        Impl::PushBufferTransition(b, nb, impl_->rayCounterBuf.Get(), impl_->rayCounterState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Impl::PushBufferTransition(b, nb, impl_->rayQueueBuf.Get(),   impl_->rayQueueState,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        b[nb++] = MakeUavBarrier(impl_->rtSpecRadianceHitDist.Get());
        b[nb++] = MakeUavBarrier(impl_->denoiseSpecNormalRough.Get());
        b[nb++] = MakeUavBarrier(impl_->rtSpecValidationMask.Get());
        if (ID3D12Resource* atlas = impl_->dynTexAtlas.AtlasResourceD3D12()) {
            b[nb++] = MakeTransition(atlas, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        }
        cmd->ResourceBarrier(nb, b);
    }
    return true;
}

bool RtReflections::RecordSyncA_PostDenoise(ID3D12GraphicsCommandList4* cmd, const RtReflectionsResolveInputs& in) {
    if (!impl_->initialized || !cmd || !impl_->psoResolveRefl || !in.litOpaqueHdrUav) {
        return false;
    }
    uint32_t dispW = impl_->width;
    uint32_t dispH = impl_->height;
    if (in.iblOnlyFallback) {
        const D3D12_RESOURCE_DESC ld = in.litOpaqueHdrUav->GetDesc();
        if (ld.Width > 0u && ld.Height > 0u) {
            dispW = static_cast<uint32_t>(ld.Width);
            dispH = ld.Height;
        }
    }
    if (dispW == 0u || dispH == 0u) {
        return false;
    }
    if (!in.iblOnlyFallback) {
        impl_->idleFrames = 0u;
    }

    const uint32_t ring = in.syncA.common.ringSlot % RT_FRAME_RING_SLOTS;
    auto* dev = impl_->d3d12Device.Get();
    auto* heap = impl_->heapSlice.shaderVisibleHeap;
    const uint32_t ds = impl_->heapSlice.descriptorSize;
    const uint32_t ringBase = impl_->RingDescriptorBase(ring);

    const uint32_t resolveUavBase  = ringBase + 62u;
    const uint32_t resolveSrvBase  = ringBase + 71u;

    // Bind G-Buffer + shared env/SHaRC + denoised (or raw) specular SRV at t26
    WriteTex2DSrv(dev, in.syncA.gbufDepth,           CpuHandleAt(heap, resolveSrvBase + 0u, ds), DXGI_FORMAT_R32_FLOAT);
    WriteTex2DSrv(dev, in.syncA.gbufNormalRoughness, CpuHandleAt(heap, resolveSrvBase + 1u, ds));
    WriteTex2DSrv(dev, in.syncA.gbufDiffuseAo,       CpuHandleAt(heap, resolveSrvBase + 2u, ds));
    WriteTex2DSrv(dev, in.syncA.gbufSpecularF0Metal, CpuHandleAt(heap, resolveSrvBase + 3u, ds));
    WriteTex2DSrv(dev, in.syncA.gbufCoatAniso,       CpuHandleAt(heap, resolveSrvBase + 4u, ds));
    WriteTex2DSrv(dev, in.syncA.gbufCoatNormal,      CpuHandleAt(heap, resolveSrvBase + 5u, ds));
    WriteTex2DSrv(dev, in.syncA.gbufMatMetaNg,       CpuHandleAt(heap, resolveSrvBase + 6u, ds), DXGI_FORMAT_R32_UINT);
    WriteNullTex2DSrv(dev, CpuHandleAt(heap, resolveSrvBase + 7u, ds), DXGI_FORMAT_R16G16_FLOAT);
    WriteNullTex2DSrv(dev, CpuHandleAt(heap, resolveSrvBase + 8u, ds));
    WriteNullTex2DSrv(dev, CpuHandleAt(heap, resolveSrvBase + 9u, ds), DXGI_FORMAT_R32_FLOAT);
    impl_->WriteCommonSharedSrvs(resolveSrvBase, in.syncA.common);
    WriteStructuredSrv(dev, nullptr, 1u, sizeof(RtReflectionRayItem), CpuHandleAt(heap, resolveSrvBase + 23u, ds));
    WriteRawBufferSrv(dev, nullptr, 1u, CpuHandleAt(heap, resolveSrvBase + 24u, ds));

    const bool useRaw = (!in.iblOnlyFallback && in.denoisedSpecSrv == nullptr && impl_->rtSpecRadianceHitDist != nullptr);
    if (useRaw) {
        D3D12_RESOURCE_BARRIER b = MakeTransition(impl_->rtSpecRadianceHitDist.Get(),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmd->ResourceBarrier(1u, &b);
    }
    if (in.iblOnlyFallback) {
        WriteNullTex2DSrv(dev, CpuHandleAt(heap, resolveSrvBase + 25u, ds)); // t26 unused in IBL-only fallback
        RtReflectionsPassParams iblParams = BuildSyncAPassParams(in.syncA.common, dispW, dispH, 1u, 0u, 0u);
        iblParams.passFlags.x |= RT_REFL_FLAG_IBL_ONLY;
        std::memcpy(impl_->passCbMapped[ring] + kMaxHiZMips * Impl::kCbStrideBytes, &iblParams, sizeof(iblParams));
    } else {
        WriteTex2DSrv(dev, useRaw ? impl_->rtSpecRadianceHitDist.Get() : in.denoisedSpecSrv,
                      CpuHandleAt(heap, resolveSrvBase + 25u, ds)); // t26
    }
    // Note: resolveSrvBase + 26u (t27) is WorldLightGrid written by WriteCommonSharedSrvs above!

    // Disjoint Resolve UAV table (u0..u8): match exact shader view dimensions for D3D12 Debug Layer hygiene
    WriteTex2DUav(dev, nullptr,            CpuHandleAt(heap, resolveUavBase + 0u, ds), DXGI_FORMAT_R32_FLOAT);
    WriteTex2DUav(dev, nullptr,            CpuHandleAt(heap, resolveUavBase + 1u, ds), DXGI_FORMAT_R16G16B16A16_FLOAT);
    WriteTex2DUav(dev, nullptr,            CpuHandleAt(heap, resolveUavBase + 2u, ds), DXGI_FORMAT_R10G10B10A2_UNORM);
    WriteTex2DUav(dev, nullptr,            CpuHandleAt(heap, resolveUavBase + 3u, ds), DXGI_FORMAT_R8_UINT);
    WriteTex2DUav(dev, nullptr,            CpuHandleAt(heap, resolveUavBase + 4u, ds), DXGI_FORMAT_R16G16_FLOAT);
    WriteStructuredUav(dev, nullptr, 1u, sizeof(RtReflectionRayItem), CpuHandleAt(heap, resolveUavBase + 5u, ds));
    WriteRawBufferUav(dev, nullptr, 4u,    CpuHandleAt(heap, resolveUavBase + 6u, ds));
    WriteTex2DUav(dev, in.litOpaqueHdrUav, CpuHandleAt(heap, resolveUavBase + 7u, ds));
    WriteRawBufferUav(dev, nullptr, 4u,    CpuHandleAt(heap, resolveUavBase + 8u, ds));

    const D3D12_GPU_VIRTUAL_ADDRESS syncACbVa =
        impl_->passCbUpload[ring]->GetGPUVirtualAddress() + kMaxHiZMips * Impl::kCbStrideBytes;

    cmd->SetPipelineState(impl_->psoResolveRefl.Get());
    impl_->BindCommonRootParameters(cmd, in.syncA.common, syncACbVa, resolveSrvBase, resolveUavBase);
    cmd->Dispatch((dispW + 7u) / 8u, (dispH + 7u) / 8u, 1u);

    if (useRaw) {
        D3D12_RESOURCE_BARRIER b[2] = {
            MakeTransition(impl_->rtSpecRadianceHitDist.Get(),
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            MakeUavBarrier(in.litOpaqueHdrUav),
        };
        cmd->ResourceBarrier(2u, b);
    } else {
        D3D12_RESOURCE_BARRIER b = MakeUavBarrier(in.litOpaqueHdrUav);
        cmd->ResourceBarrier(1u, &b);
    }
    return true;
}

bool RtReflections::RecordSyncB_Glass(ID3D12GraphicsCommandList4* cmd, const RtGlassSyncBInputs& in) {
    if (!impl_->initialized || !cmd ||
        !impl_->psoScanGlassTiles || !impl_->psoPrepareGlassIndirect || !impl_->psoTraceCompositeGlass ||
        !in.glassDepth || !in.opaqueDepth) {
        return false;
    }

    // Self-healing lazy reallocation after PollIdleRelease() or resolution change
    impl_->idleFrames = 0u;
    uint32_t reqW = impl_->lastRequestedWidth;
    uint32_t reqH = impl_->lastRequestedHeight;
    {
        const D3D12_RESOURCE_DESC d = in.opaqueDepth->GetDesc();
        if (d.Width > 0u && d.Height > 0u) {
            reqW = static_cast<uint32_t>(d.Width);
            reqH = d.Height;
        }
    }
    if (reqW == 0u || reqH == 0u) {
        return false;
    }
    if (impl_->width != reqW || impl_->height != reqH || !impl_->rtGlassSpecRadHitDist) {
        const bool wasEvicted = (impl_->width == 0u && impl_->lastRequestedWidth > 0u);
        std::string ignoredErr;
        if (!Resize(reqW, reqH, ignoredErr)) {
            return false;
        }
        if (wasEvicted) {
            ++impl_->idleReallocCount;
        }
    }

    const uint32_t ring = in.common.ringSlot % RT_FRAME_RING_SLOTS;
    impl_->dynTexAtlas.UploadMetaToD3D12(ring); // Flush any Phase 2 / Stage D econ-skin atlas updates
    {
        std::string ignoredErr;
        if (!impl_->EnsureGlassDenoiseTargets(ignoredErr)) return false;
    }

    if (impl_->framesSinceGlass > 2u) {
        impl_->hasPrevGlassHistory = false;
    }
    const uint32_t currHistIdx = impl_->glassHistWriteIdx & 1u;
    const uint32_t prevHistIdx = 1u - currHistIdx;
    const uint32_t histFlags   = impl_->hasPrevGlassHistory ? 1u : 0u;

    auto* dev = impl_->d3d12Device.Get();
    auto* heap = impl_->heapSlice.shaderVisibleHeap;
    const uint32_t ds = impl_->heapSlice.descriptorSize;
    const uint32_t ringBase = impl_->RingDescriptorBase(ring);

    const uint32_t syncBSrvBase = ringBase + 100u;
    const uint32_t syncBUavBase = ringBase + 129u;

    // 1. Write Sync B fixed SRVs (matches locked #339 3-pass sparse glass contract t1..t29)
    WriteTex2DSrv(dev, in.opaqueDepth,                  CpuHandleAt(heap, syncBSrvBase + 0u, ds), DXGI_FORMAT_R32_FLOAT);
    WriteTex2DSrv(dev, in.glassDepth,                   CpuHandleAt(heap, syncBSrvBase + 1u, ds), DXGI_FORMAT_R32_FLOAT);
    WriteTex2DSrv(dev, in.glassNormalRoughness,         CpuHandleAt(heap, syncBSrvBase + 2u, ds));
    WriteTex2DSrv(dev, in.glassTintTrans,               CpuHandleAt(heap, syncBSrvBase + 3u, ds));
    WriteTex2DSrv(dev, in.glassMotionVec,               CpuHandleAt(heap, syncBSrvBase + 4u, ds), DXGI_FORMAT_R16G16_FLOAT);
    WriteTex2DSrv(dev, in.smokeAbsorbance,              CpuHandleAt(heap, syncBSrvBase + 5u, ds), DXGI_FORMAT_R32_FLOAT);
    WriteTex2DSrv(dev, in.litOpaqueHdrSrv,              CpuHandleAt(heap, syncBSrvBase + 6u, ds));
    WriteTex2DSrv(dev, impl_->rtGlassHist[prevHistIdx].Get(), CpuHandleAt(heap, syncBSrvBase + 7u, ds)); // t8: prevGlassHist
    WriteTex2DSrv(dev, impl_->prevGlassDepth.Get(),     CpuHandleAt(heap, syncBSrvBase + 8u, ds), DXGI_FORMAT_R32_FLOAT); // t9: prevGlassDepth
    WriteTex2DSrv(dev, impl_->prevGlassNormRough.Get(), CpuHandleAt(heap, syncBSrvBase + 9u, ds), DXGI_FORMAT_R10G10B10A2_UNORM); // t10: prevGlassNormRough
    impl_->WriteCommonSharedSrvs(syncBSrvBase, in.common); // includes t27 WorldLightGrid!
    WriteStructuredSrv(dev, impl_->glassActiveTilesBuf.Get(), impl_->glassMaxTiles, sizeof(uint32_t), CpuHandleAt(heap, syncBSrvBase + 23u, ds));
    WriteRawBufferSrv(dev, impl_->glassTileCounterBuf.Get(), 1u, CpuHandleAt(heap, syncBSrvBase + 24u, ds));
    WriteNullTex2DSrv(dev, CpuHandleAt(heap, syncBSrvBase + 25u, ds));

    // 2. Write Sync B UAVs (u0..u8, single immutable table across all 3 sparse-glass ExecuteIndirect stages!)
    WriteTex2DUav(dev, impl_->rtGlassMetaTint.Get(),          CpuHandleAt(heap, syncBUavBase + 0u, ds)); // u0: recovered glassMetaTint
    WriteTex2DUav(dev, impl_->rtGlassSpecRadHitDist.Get(),    CpuHandleAt(heap, syncBUavBase + 1u, ds)); // u1: raw -> filtered refl+hitDist
    WriteTex2DUav(dev, impl_->rtGlassNormalRough.Get(),       CpuHandleAt(heap, syncBUavBase + 2u, ds), DXGI_FORMAT_R10G10B10A2_UNORM); // u2
    WriteTex2DUav(dev, impl_->rtGlassValidMask.Get(),         CpuHandleAt(heap, syncBUavBase + 3u, ds), DXGI_FORMAT_R8_UINT); // u3
    WriteTex2DUav(dev, impl_->rtGlassHist[currHistIdx].Get(), CpuHandleAt(heap, syncBUavBase + 4u, ds)); // u4: currGlassHist
    WriteStructuredUav(dev, impl_->glassActiveTilesBuf.Get(), impl_->glassMaxTiles, sizeof(uint32_t), CpuHandleAt(heap, syncBUavBase + 5u, ds));
    WriteRawBufferUav(dev, impl_->glassTileCounterBuf.Get(), 4u, CpuHandleAt(heap, syncBUavBase + 6u, ds));
    WriteTex2DUav(dev, in.sceneHdrUav,                        CpuHandleAt(heap, syncBUavBase + 7u, ds));
    WriteRawBufferUav(dev, impl_->glassIndirectArgsBuf.Get(), 4u, CpuHandleAt(heap, syncBUavBase + 8u, ds));

    // Upload 3 distinct Pass CB slots for Stage 0 (Trace), Stage 1 (TemporalReuse), Stage 2 (BilateralComposite)
    RtGlassPassParams glassParams = BuildSyncBPassParams(
        in, impl_->width, impl_->height, impl_->dynTexAtlas.MaterialMetaCount());
    glassParams.dispatchMeta.z = histFlags;
    D3D12_GPU_VIRTUAL_ADDRESS syncBCbVa[3]{};
    for (uint32_t st = 0u; st < 3u; ++st) {
        glassParams.dispatchMeta.y = st;
        const uint32_t cbIdx = kMaxHiZMips + 1u + st;
        std::memcpy(impl_->passCbMapped[ring] + cbIdx * Impl::kCbStrideBytes, &glassParams, sizeof(glassParams));
        syncBCbVa[st] = impl_->passCbUpload[ring]->GetGPUVirtualAddress() + cbIdx * Impl::kCbStrideBytes;
    }

    // 3. Zero glassTileCounterBuf + ensure glassActiveTilesBuf UAV + ping-pong hist states + dynTexAtlas SRV
    {
        D3D12_RESOURCE_BARRIER b[5]{};
        uint32_t nb = 0u;
        Impl::PushBufferTransition(b, nb, impl_->glassTileCounterBuf.Get(), impl_->glassTileCounterState, D3D12_RESOURCE_STATE_COPY_DEST);
        Impl::PushBufferTransition(b, nb, impl_->glassActiveTilesBuf.Get(), impl_->glassActiveTilesState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Impl::PushBufferTransition(b, nb, impl_->rtGlassHist[currHistIdx].Get(), impl_->glassHistState[currHistIdx], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Impl::PushBufferTransition(b, nb, impl_->rtGlassHist[prevHistIdx].Get(), impl_->glassHistState[prevHistIdx], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (ID3D12Resource* atlas = impl_->dynTexAtlas.AtlasResourceD3D12()) {
            b[nb++] = MakeTransition(atlas, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (nb > 0u) cmd->ResourceBarrier(nb, b);
        cmd->CopyBufferRegion(impl_->glassTileCounterBuf.Get(), 0u, impl_->zeroCounterUpload.Get(), 0u, 4u);
        D3D12_RESOURCE_BARRIER back[1]{};
        uint32_t nbBack = 0u;
        Impl::PushBufferTransition(back, nbBack, impl_->glassTileCounterBuf.Get(), impl_->glassTileCounterState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (nbBack > 0u) cmd->ResourceBarrier(nbBack, back);
    }

    // 4. ScanGlassTilesCS: 8x8 tile ballot -> active glass tile queue + clear validMask on non-glass pixels
    cmd->SetPipelineState(impl_->psoScanGlassTiles.Get());
    impl_->BindCommonRootParameters(cmd, in.common, syncBCbVa[0], syncBSrvBase, syncBUavBase);
    cmd->Dispatch(impl_->glassTilesX, impl_->glassTilesY, 1u);

    // 5. PrepareGlassIndirectCS: reads glassTileCounterSrv (t25), writes glassIndirectArgs (u8)
    {
        D3D12_RESOURCE_BARRIER b[5]{};
        uint32_t nb = 0u;
        Impl::PushBufferTransition(b, nb, impl_->glassTileCounterBuf.Get(),  impl_->glassTileCounterState,  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Impl::PushBufferTransition(b, nb, impl_->glassActiveTilesBuf.Get(),  impl_->glassActiveTilesState,  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Impl::PushBufferTransition(b, nb, impl_->glassIndirectArgsBuf.Get(), impl_->glassIndirectArgsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        b[nb++] = MakeUavBarrier(impl_->rtGlassNormalRough.Get());
        b[nb++] = MakeUavBarrier(impl_->rtGlassValidMask.Get());
        if (nb > 0u) cmd->ResourceBarrier(nb, b);
    }
    cmd->SetPipelineState(impl_->psoPrepareGlassIndirect.Get());
    impl_->BindCommonRootParameters(cmd, in.common, syncBCbVa[0], syncBSrvBase, syncBUavBase);
    cmd->Dispatch(1u, 1u, 1u);

    // 6a. ExecuteIndirect Stage 0 (Trace): 0 ms early-out when tileCount == 0!
    {
        D3D12_RESOURCE_BARRIER b[1]{};
        uint32_t nb = 0u;
        Impl::PushBufferTransition(b, nb, impl_->glassIndirectArgsBuf.Get(), impl_->glassIndirectArgsState, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        if (nb > 0u) cmd->ResourceBarrier(nb, b);
    }
    cmd->SetPipelineState(impl_->psoTraceCompositeGlass.Get());
    impl_->BindCommonRootParameters(cmd, in.common, syncBCbVa[0], syncBSrvBase, syncBUavBase);
    cmd->ExecuteIndirect(impl_->dispatchSig.Get(), 1u, impl_->glassIndirectArgsBuf.Get(), 0u, nullptr, 0u);

    // 6b. UAV barriers on u0..u3 -> ExecuteIndirect Stage 1 (TemporalReuse -> u4 currGlassHist)
    {
        D3D12_RESOURCE_BARRIER b[4] = {
            MakeUavBarrier(impl_->rtGlassMetaTint.Get()),
            MakeUavBarrier(impl_->rtGlassSpecRadHitDist.Get()),
            MakeUavBarrier(impl_->rtGlassNormalRough.Get()),
            MakeUavBarrier(impl_->rtGlassValidMask.Get()),
        };
        cmd->ResourceBarrier(4u, b);
    }
    cmd->SetComputeRootConstantBufferView(3u, syncBCbVa[1]);
    cmd->ExecuteIndirect(impl_->dispatchSig.Get(), 1u, impl_->glassIndirectArgsBuf.Get(), 0u, nullptr, 0u);

    // 6c. UAV barrier on u4 (currGlassHist) -> ExecuteIndirect Stage 2 (BilateralComposite -> u1, u7)
    {
        D3D12_RESOURCE_BARRIER b = MakeUavBarrier(impl_->rtGlassHist[currHistIdx].Get());
        cmd->ResourceBarrier(1u, &b);
    }
    cmd->SetComputeRootConstantBufferView(3u, syncBCbVa[2]);
    cmd->ExecuteIndirect(impl_->dispatchSig.Get(), 1u, impl_->glassIndirectArgsBuf.Get(), 0u, nullptr, 0u);

    // 7. Copy current glass depth + packed normal/roughness into prev-frame history buffers & ping-pong!
    const D3D12_RESOURCE_DESC gd = in.glassDepth->GetDesc();
    const bool canCopyGlassDepth =
        gd.Width == impl_->width && gd.Height == impl_->height && gd.SampleDesc.Count == 1u &&
        (gd.Format == DXGI_FORMAT_R32_FLOAT || gd.Format == DXGI_FORMAT_R32_TYPELESS);
    if (canCopyGlassDepth) {
        D3D12_RESOURCE_BARRIER preCopy[4] = {
            MakeTransition(in.glassDepth,                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE),
            MakeTransition(impl_->prevGlassDepth.Get(),     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
            MakeTransition(impl_->rtGlassNormalRough.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,          D3D12_RESOURCE_STATE_COPY_SOURCE),
            MakeTransition(impl_->prevGlassNormRough.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
        };
        cmd->ResourceBarrier(4u, preCopy);

        D3D12_TEXTURE_COPY_LOCATION dstDepth{}, srcDepth{};
        dstDepth.pResource = impl_->prevGlassDepth.Get();
        dstDepth.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstDepth.SubresourceIndex = 0u;
        srcDepth.pResource = in.glassDepth;
        srcDepth.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcDepth.SubresourceIndex = 0u;
        cmd->CopyTextureRegion(&dstDepth, 0u, 0u, 0u, &srcDepth, nullptr);
        cmd->CopyResource(impl_->prevGlassNormRough.Get(), impl_->rtGlassNormalRough.Get());

        D3D12_RESOURCE_BARRIER postCopy[4] = {
            MakeTransition(in.glassDepth,                   D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            MakeTransition(impl_->prevGlassDepth.Get(),     D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            MakeTransition(impl_->rtGlassNormalRough.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            MakeTransition(impl_->prevGlassNormRough.Get(), D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmd->ResourceBarrier(4u, postCopy);
    }
    impl_->glassHistWriteIdx = prevHistIdx;
    impl_->hasPrevGlassHistory = canCopyGlassDepth;
    impl_->framesSinceGlass = 0u;

    // 8. Restore glass tile buffers + shared dynTexAtlas COMMON state + UAV barrier on outputs
    {
        D3D12_RESOURCE_BARRIER b[5]{};
        uint32_t nb = 0u;
        Impl::PushBufferTransition(b, nb, impl_->glassTileCounterBuf.Get(), impl_->glassTileCounterState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Impl::PushBufferTransition(b, nb, impl_->glassActiveTilesBuf.Get(), impl_->glassActiveTilesState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        b[nb++] = MakeUavBarrier(impl_->rtGlassSpecRadHitDist.Get());
        b[nb++] = MakeUavBarrier(in.sceneHdrUav ? in.sceneHdrUav : impl_->rtGlassValidMask.Get());
        if (ID3D12Resource* atlas = impl_->dynTexAtlas.AtlasResourceD3D12()) {
            b[nb++] = MakeTransition(atlas, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        }
        cmd->ResourceBarrier(nb, b);
    }
    return true;
}

RtDynTexAtlas& RtReflections::DynTexAtlas() { return impl_->dynTexAtlas; }
const RtDynTexAtlas& RtReflections::DynTexAtlas() const { return impl_->dynTexAtlas; }
ID3D12Resource* RtReflections::SpecRadianceHitDist() const { return impl_->rtSpecRadianceHitDist.Get(); }
ID3D12Resource* RtReflections::DenoiseSpecNormalRough() const { return impl_->denoiseSpecNormalRough.Get(); }
ID3D12Resource* RtReflections::SpecValidationMask() const { return impl_->rtSpecValidationMask.Get(); }
ID3D12Resource* RtReflections::SpecVirtualMv() const { return impl_->rtSpecVirtualMv.Get(); }
ID3D12Resource* RtReflections::HiZDepth() const { return impl_->hizDepth.Get(); }
ID3D12Resource* RtReflections::GlassSpecRadianceHitDist() const { return impl_->rtGlassSpecRadHitDist.Get(); }
ID3D12Resource* RtReflections::GlassNormalRough() const { return impl_->rtGlassNormalRough.Get(); }
ID3D12Resource* RtReflections::GlassValidationMask() const { return impl_->rtGlassValidMask.Get(); }
uint32_t RtReflections::Width() const { return impl_->width; }
uint32_t RtReflections::Height() const { return impl_->height; }
uint32_t RtReflections::HiZMipCount() const { return impl_->hizMipCount; }
bool RtReflections::Initialized() const { return impl_->initialized; }

std::string RtReflections::StatusSummary() const {
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "rt-reflections: init=%u %ux%u hizMips=%u rayCap=%u realloc=%u dynAtlasTiles=%u/%u",
                  static_cast<unsigned>(impl_->initialized), impl_->width, impl_->height,
                  impl_->hizMipCount, impl_->rayQueueCapacity, impl_->idleReallocCount,
                  impl_->dynTexAtlas.ActiveTileCount(), impl_->dynTexAtlas.MaterialMetaCount());
    return buf;
}

} // namespace Filmmaker::RtLighting
