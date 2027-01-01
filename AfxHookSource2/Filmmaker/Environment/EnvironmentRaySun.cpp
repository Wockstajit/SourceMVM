#define NOMINMAX
#include "EnvironmentRaySun.h"
#include "EnvironmentCasterMath.h"
#include "EnvironmentCasterAlphaMath.h"
#include "EnvironmentShaderCompiler.h"
#include "EnvironmentRaySunTraceBytecode.h"
#include "EnvironmentRaySunFilterBytecode.h"
#include "EnvironmentRaySunUnpackBytecode.h"
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace Filmmaker::Environment {
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kDynTexWidth = 1024;
constexpr UINT kDynTexHeight = 256;
constexpr UINT kMaxDynVerts = kDynTexWidth * kDynTexHeight; // 262,144 verts = 87,381 dynamic triangles
constexpr UINT kFrameSlots = 3;

inline constexpr char ResolvePosShader[] = R"HLSL(
cbuffer ResolveParams : register(b0) {
    row_major float4x4 clipToWorld;
    float4 camera;
    float4 viewport;   // origin xy, size zw
    float4 depthInfo;  // minDepth, span, reversed (1 or 0), unused
};
#if MSAA_SAMPLES > 1
Texture2DMS<float, MSAA_SAMPLES> sourceDepth : register(t0);
#else
Texture2D<float> sourceDepth : register(t0);
#endif
RWTexture2D<float4> outPosValid : register(u0);

float ReadSurfaceDepth(int2 pixel, out float farthest, out float2 sampleOffset, out float2 farOffset) {
    sampleOffset = float2(0, 0);
    farOffset = float2(0, 0);
    pixel = clamp(pixel, int2(0, 0), int2(viewport.zw) - 1);
#if MSAA_SAMPLES > 1
    float z = sourceDepth.Load(pixel, 0);
    farthest = z;
    uint nearestSample = 0, farthestSample = 0;
    [unroll] for (uint s = 1; s < MSAA_SAMPLES; ++s) {
        float v = sourceDepth.Load(pixel, s);
        if (depthInfo.z > 0 ? v > z : v < z) { z = v; nearestSample = s; }
        if (depthInfo.z > 0 ? v < farthest : v > farthest) { farthest = v; farthestSample = s; }
    }
    sampleOffset = sourceDepth.GetSamplePosition(nearestSample);
    farOffset = sourceDepth.GetSamplePosition(farthestSample);
    return z;
#else
    farthest = sourceDepth.Load(int3(pixel, 0));
    return farthest;
#endif
}

float ReadDepth(int2 pixel) {
    float farthest;
    float2 a, b;
    return ReadSurfaceDepth(pixel, farthest, a, b);
}

bool SurfacePosition(int2 pixel, out float3 p, out float z, out float farthest, out float2 farOffset) {
    float2 sampleOffset;
    z = ReadSurfaceDepth(pixel, farthest, sampleOffset, farOffset);
    bool valid = depthInfo.z > 0 ? z > depthInfo.x + 0.000001 : z < depthInfo.x + depthInfo.y - 0.000001;
    float2 ndc = (float2(pixel) + 0.5 + sampleOffset - viewport.xy) / viewport.zw * float2(2, -2) + float2(-1, 1);
    float4 h = mul(clipToWorld, float4(ndc, (z - depthInfo.x) / depthInfo.y, 1));
    p = h.xyz / h.w;
    if (!valid || abs(h.w) <= 1e-8 || !all(isfinite(p)))
        return false;
    return true;
}

[numthreads(8, 8, 1)]
void Resolve(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(viewport.zw)))
        return;
    int2 pixel = int2(id.xy);
    float3 p;
    float z, farthest;
    float2 farOffset;
    if (!SurfacePosition(pixel, p, z, farthest, farOffset)) {
        outPosValid[pixel] = float4(0, 0, 0, 0);
        return;
    }
#if MSAA_SAMPLES > 1
    bool farValid = depthInfo.z > 0 ? farthest > depthInfo.x + 0.000001 : farthest < depthInfo.x + depthInfo.y - 0.000001;
    if (!farValid) {
        outPosValid[pixel] = float4(0, 0, 0, 0);
        return;
    }
    float2 ndc = (float2(pixel) + 0.5 + farOffset - viewport.xy) / viewport.zw * float2(2, -2) + float2(-1, 1);
    float4 farH = mul(clipToWorld, float4(ndc, (farthest - depthInfo.x) / depthInfo.y, 1));
    if (abs(farH.w) <= 1e-8) {
        outPosValid[pixel] = float4(0, 0, 0, 0);
        return;
    }
    float3 farP = farH.xyz / farH.w;
    if (!all(isfinite(farP))) {
        outPosValid[pixel] = float4(0, 0, 0, 0);
        return;
    }
    if (length(farP - p) > max(0.5, length(p - camera.xyz) * 0.001)) {
        float zl = ReadDepth(pixel + int2(-1, 0));
        float zr = ReadDepth(pixel + int2(1, 0));
        float zu = ReadDepth(pixel + int2(0, -1));
        float zd = ReadDepth(pixel + int2(0, 1));
        if ((z - zl) * (zr - z) < 0 || (z - zu) * (zd - z) < 0) {
            outPosValid[pixel] = float4(0, 0, 0, 0);
            return;
        }
        float span = min(abs(z - zl), abs(zr - z)) + min(abs(z - zu), abs(zd - z));
        if (abs(farthest - z) > span * 1.1 + 1e-7) {
            outPosValid[pixel] = float4(0, 0, 0, 0);
            return;
        }
    }
#endif
    outPosValid[pixel] = float4(p, 1.0);
}
)HLSL";

inline constexpr char PackDynShader[] = R"HLSL(
cbuffer PackParams : register(b0) {
    uint dstOffset;
    uint vertCount;
    uint pad0;
    uint pad1;
};
Buffer<float> srcFloats : register(t0);
RWTexture2D<float4> dstTex : register(u0);

[numthreads(64, 1, 1)]
void Pack(uint3 id : SV_DispatchThreadID) {
    if (id.x >= vertCount)
        return;
    uint base = id.x * 3u;
    float3 p = float3(srcFloats[base], srcFloats[base + 1u], srcFloats[base + 2u]);
    uint outIdx = dstOffset + id.x;
    uint2 coord = uint2(outIdx & 1023u, outIdx >> 10u);
    dstTex[coord] = float4(p, 1.0);
}
)HLSL";

struct ResolveParams {
    Matrix clipToWorld;
    float camera[4];
    float viewport[4];
    float depthInfo[4];
};

struct PackParams {
    uint32_t dstOffset;
    uint32_t vertCount;
    uint32_t pad0;
    uint32_t pad1;
};

struct RaySunConstants {
    float sunDirTan[4];
    float cameraBias[4];
    uint32_t dims[4];
};

struct CutoutTriGpu {
    float uv0[2];
    float uv1[2];
    float uv2[2];
    uint32_t batchIndex;
    uint32_t pad;
};
static_assert(sizeof(CutoutTriGpu) == 32, "CutoutTriGpu layout");

struct CutoutBatchGpu {
    uint32_t alphaOffset;
    uint32_t width;
    uint32_t height;
    float cutoff;
    uint32_t addressU;
    uint32_t addressV;
    uint32_t animated;
    uint32_t pad1;
};
static_assert(sizeof(CutoutBatchGpu) == 32, "CutoutBatchGpu layout");

std::atomic<bool> g_enabled{false};
std::atomic<bool> g_releaseRequested{false};
std::atomic<unsigned> g_samples{8};
std::recursive_mutex g_statusMutex;
std::string g_lastError;

void SetLastError(const std::string &msg) {
    std::lock_guard<std::recursive_mutex> lock(g_statusMutex);
    g_lastError = msg;
}

void Require(HRESULT hr, const char *op) {
    if (FAILED(hr)) {
        std::ostringstream oss;
        oss << op << " failed (HRESULT=0x" << std::hex << uint32_t(hr) << ")";
        throw std::runtime_error(oss.str());
    }
}

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource *res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

D3D12_RESOURCE_BARRIER UavBarrier(ID3D12Resource *res) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    return b;
}

struct CachedStreamSrv {
    ID3D11Buffer *buffer = nullptr;
    UINT byteWidth = 0;
    ComPtr<ID3D11ShaderResourceView> srv;
};

struct FrameSlot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Resource> tlasInstances;
    UINT64 fenceValue = 0;
};

struct State {
    // D3D11 side
    ComPtr<ID3D11Device> d3d11Device;
    ComPtr<ID3D11Device5> d3d11Device5;
    ComPtr<ID3D11ComputeShader> resolveShaders[4];
    bool resolveFailed[4]{};
    ComPtr<ID3D11ComputeShader> packDynShader;
    ComPtr<ID3D11Buffer> resolveCb;
    ComPtr<ID3D11Buffer> packDynCb;
    ComPtr<ID3D11Texture2D> posPrivateD3D11;
    ComPtr<ID3D11UnorderedAccessView> posPrivateUav;
    ComPtr<ID3D11Texture2D> posSharedD3D11;
    ComPtr<ID3D11Texture2D> visSharedD3D11;
    ComPtr<ID3D11ShaderResourceView> visSharedSrv;
    ComPtr<ID3D11Texture2D> dynPrivateD3D11;
    ComPtr<ID3D11UnorderedAccessView> dynPrivateUav;
    ComPtr<ID3D11Texture2D> dynSharedD3D11;
    ComPtr<ID3D11Fence> sharedFenceD3D11;
    std::vector<CachedStreamSrv> streamSrvCache;

    // D3D12 DXR side
    ComPtr<ID3D12Device5> d3d12Device;
    ComPtr<ID3D12CommandQueue> queue;
    FrameSlot slots[kFrameSlots];
    UINT nextSlot = 0;
    ComPtr<ID3D12GraphicsCommandList4> list;
    ComPtr<ID3D12Fence> sharedFenceD3D12;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> tracePso;
    ComPtr<ID3D12PipelineState> filterPso;
    ComPtr<ID3D12PipelineState> unpackDynPso;
    ComPtr<ID3D12DescriptorHeap> srvUavHeap;
    UINT descriptorSize = 0;

    // Shared & private D3D12 textures
    ComPtr<ID3D12Resource> posSharedD3D12;
    ComPtr<ID3D12Resource> rawVisUavD3D12;
    ComPtr<ID3D12Resource> filteredVisUavD3D12;
    ComPtr<ID3D12Resource> visSharedD3D12;
    ComPtr<ID3D12Resource> dynSharedD3D12;

    // Static rigid & cutout BLAS + cutout data
    ComPtr<ID3D12Resource> staticBlas;
    ComPtr<ID3D12Resource> cutoutBlas;
    ComPtr<ID3D12Resource> cutoutTrisBuf;
    ComPtr<ID3D12Resource> cutoutBatchesBuf;
    ComPtr<ID3D12Resource> cutoutAlphaBuf;

    // Dynamic actors vertex buffer + BLAS + first-person head BLAS + TLAS
    ComPtr<ID3D12Resource> dynVertsBuf;
    ComPtr<ID3D12Resource> dynBlas;
    ComPtr<ID3D12Resource> dynBlasScratch;
    ComPtr<ID3D12Resource> headBlas;
    ComPtr<ID3D12Resource> tlas;
    ComPtr<ID3D12Resource> tlasScratch;

    std::shared_ptr<const OcclusionMesh> builtMesh;
    size_t builtTriangles = 0;
    size_t builtCutoutTriangles = 0;
    size_t lastDynamicTriangles = 0;
    size_t skippedDynamicTriangles = 0;
    unsigned effectiveSamples = 0;
    bool lastTraceSucceeded = false;
    bool failedSubmission = false;
    bool builtUsingVisual = false;
    bool lastHasFirstPersonHead = false;

    HANDLE fenceEvent = nullptr;
    UINT64 fenceValue = 0;
    UINT64 lastD3D12Submitted = 0;
    UINT width = 0, height = 0;
    bool d3d12Attempted = false;
    bool d3d12Ready = false;
    std::string adapterName;

    ~State() {
        Drain();
        if (fenceEvent) CloseHandle(fenceEvent);
    }

    // Wait until a specific D3D12 fence value completes (ring-slot reuse or full drain).
    void WaitForFence(UINT64 target) {
        if (!sharedFenceD3D12 || !target) return;
        auto complete = [&]() {
            const auto value = sharedFenceD3D12->GetCompletedValue();
            if (value == UINT64_MAX) throw std::runtime_error("DXR device removed");
            return value >= target;
        };
        if (complete()) return;
        Require(sharedFenceD3D12->SetEventOnCompletion(target, fenceEvent), "Register DXR completion");
        const DWORD result = WaitForSingleObject(fenceEvent, 2000);
        if (result != WAIT_OBJECT_0 || !complete())
            throw std::runtime_error(result == WAIT_TIMEOUT ? "DXR fence timeout" : "DXR fence wait failed");
    }

    // Drain every in-flight slot before target resize, map BLAS rebuild, or teardown.
    void WaitIdle() { WaitForFence(lastD3D12Submitted); }

    // Temporary build buffers and device teardown cannot fall through a timed
    // wait. D3D12 blocks on a null event until completion or device removal.
    void Drain() noexcept {
        if (!sharedFenceD3D12 || !lastD3D12Submitted) return;
        while (sharedFenceD3D12->GetCompletedValue() < lastD3D12Submitted) {
            if (FAILED(sharedFenceD3D12->SetEventOnCompletion(lastD3D12Submitted, nullptr)))
                Sleep(1);
        }
    }

    ComPtr<ID3D12Resource> CreateBuffer(UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES initialState,
                                        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE,
                                        const void *data = nullptr) {
        D3D12_HEAP_PROPERTIES h{};
        h.Type = heap;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = std::max<UINT64>(bytes, 16);
        d.Height = d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        d.Flags = flags;
        ComPtr<ID3D12Resource> res;
        Require(d3d12Device->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d, initialState, nullptr,
                                                     IID_PPV_ARGS(&res)),
                "CreateCommittedResource(buffer)");
        if (data && bytes > 0) {
            void *p = nullptr;
            D3D12_RANGE empty{};
            Require(res->Map(0, &empty, &p), "Map upload buffer");
            std::memcpy(p, data, size_t(bytes));
            res->Unmap(0, nullptr);
        }
        return res;
    }

    ID3D11ShaderResourceView *StreamSrv(ID3D11Buffer *buf) {
        if (!buf)
            return nullptr;
        D3D11_BUFFER_DESC bd{};
        buf->GetDesc(&bd);
        for (auto &c : streamSrvCache) {
            if (c.buffer == buf && c.byteWidth == bd.ByteWidth)
                return c.srv.Get();
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R32_FLOAT;
        sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sd.Buffer.FirstElement = 0;
        sd.Buffer.NumElements = bd.ByteWidth / 4;
        ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(d3d11Device->CreateShaderResourceView(buf, &sd, &srv)))
            return nullptr;
        if (streamSrvCache.size() >= 16)
            streamSrvCache.clear();
        streamSrvCache.push_back({buf, bd.ByteWidth, srv});
        return srv.Get();
    }

    void WriteCutoutDescriptors(UINT triCount, UINT batchCount, UINT alphaBytes) {
        D3D12_CPU_DESCRIPTOR_HANDLE hBase = srvUavHeap->GetCPUDescriptorHandleForHeapStart();

        D3D12_CPU_DESCRIPTOR_HANDLE hTris = {hBase.ptr + 3ull * descriptorSize};
        D3D12_SHADER_RESOURCE_VIEW_DESC trisSrv{};
        trisSrv.Format = DXGI_FORMAT_UNKNOWN;
        trisSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        trisSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        trisSrv.Buffer.NumElements = std::max(triCount, 1u);
        trisSrv.Buffer.StructureByteStride = sizeof(CutoutTriGpu);
        d3d12Device->CreateShaderResourceView(cutoutTrisBuf.Get(), &trisSrv, hTris);

        D3D12_CPU_DESCRIPTOR_HANDLE hBatches = {hBase.ptr + 4ull * descriptorSize};
        D3D12_SHADER_RESOURCE_VIEW_DESC batchSrv{};
        batchSrv.Format = DXGI_FORMAT_UNKNOWN;
        batchSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        batchSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        batchSrv.Buffer.NumElements = std::max(batchCount, 1u);
        batchSrv.Buffer.StructureByteStride = sizeof(CutoutBatchGpu);
        d3d12Device->CreateShaderResourceView(cutoutBatchesBuf.Get(), &batchSrv, hBatches);

        D3D12_CPU_DESCRIPTOR_HANDLE hAlpha = {hBase.ptr + 5ull * descriptorSize};
        D3D12_SHADER_RESOURCE_VIEW_DESC alphaSrv{};
        alphaSrv.Format = DXGI_FORMAT_R32_TYPELESS;
        alphaSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        alphaSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        alphaSrv.Buffer.NumElements = std::max((alphaBytes + 3u) / 4u, 1u);
        alphaSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        d3d12Device->CreateShaderResourceView(cutoutAlphaBuf.Get(), &alphaSrv, hAlpha);
    }

    bool InitD3D11Base() {
        if (resolveCb && packDynShader && packDynCb)
            return true;
        {
            ComPtr<ID3DBlob> code, err;
            if (FAILED(CompileEnvironmentShader(PackDynShader, sizeof(PackDynShader) - 1,
                                                "EnvironmentRaySunPackDyn", nullptr, "Pack", "cs_5_0",
                                                D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
                                                &code, &err))) {
                SetLastError(err ? std::string(static_cast<const char *>(err->GetBufferPointer()), err->GetBufferSize())
                                 : "PackDyn shader compile failed");
                return false;
            }
            if (FAILED(d3d11Device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                        &packDynShader))) {
                SetLastError("CreateComputeShader(PackDyn) failed");
                return false;
            }
        }
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(ResolveParams);
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(d3d11Device->CreateBuffer(&cb, nullptr, &resolveCb)))
            return false;
        cb.ByteWidth = sizeof(PackParams);
        if (FAILED(d3d11Device->CreateBuffer(&cb, nullptr, &packDynCb)))
            return false;
        return true;
    }

    bool EnsureResolveShader(unsigned shaderIdx) {
        if (resolveShaders[shaderIdx])
            return true;
        if (resolveFailed[shaderIdx])
            return false;
        const std::string count = std::to_string(1u << shaderIdx);
        const D3D_SHADER_MACRO macros[]{{"MSAA_SAMPLES", count.c_str()}, {nullptr, nullptr}};
        ComPtr<ID3DBlob> code, err;
        if (FAILED(CompileEnvironmentShader(ResolvePosShader, sizeof(ResolvePosShader) - 1,
                                            "EnvironmentRaySunResolve", macros, "Resolve", "cs_5_0",
                                            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
                                            &code, &err))) {
            resolveFailed[shaderIdx] = true;
            SetLastError(err ? std::string(static_cast<const char *>(err->GetBufferPointer()), err->GetBufferSize())
                             : "Resolve shader compile failed");
            return false;
        }
        if (FAILED(d3d11Device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                    &resolveShaders[shaderIdx]))) {
            resolveFailed[shaderIdx] = true;
            SetLastError("CreateComputeShader(Resolve) failed");
            return false;
        }
        return true;
    }

    bool InitD3D12() {
        if (d3d12Attempted)
            return d3d12Ready;
        d3d12Attempted = true;
        try {
            if (!d3d11Device)
                throw std::runtime_error("No D3D11 device");
            Require(d3d11Device.As(&d3d11Device5), "Query ID3D11Device5");

            ComPtr<IDXGIDevice> dxgi;
            ComPtr<IDXGIAdapter> adapter;
            Require(d3d11Device.As(&dxgi), "Query IDXGIDevice");
            Require(dxgi->GetAdapter(&adapter), "GetAdapter");

            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc))) {
                char buf[256]{};
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, buf, sizeof(buf), nullptr, nullptr);
                adapterName = buf;
            }

            Require(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&d3d12Device)),
                    "D3D12CreateDevice");

            D3D12_FEATURE_DATA_D3D12_OPTIONS5 opt5{};
            Require(d3d12Device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opt5, sizeof(opt5)),
                    "CheckFeatureSupport(OPTIONS5)");
            if (opt5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
                throw std::runtime_error("DXR 1.1 not supported on adapter");

            D3D12_COMMAND_QUEUE_DESC qd{};
            qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            Require(d3d12Device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
            for (UINT s = 0; s < kFrameSlots; ++s) {
                Require(d3d12Device->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&slots[s].allocator)),
                        "CreateCommandAllocator");
            }
            Require(d3d12Device->CreateCommandList(0, qd.Type, slots[0].allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
                    "CreateCommandList");
            Require(list->Close(), "Close initial command list");

            Require(d3d12Device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&sharedFenceD3D12)),
                    "CreateFence(SHARED)");
            HANDLE fenceHandle = nullptr;
            Require(d3d12Device->CreateSharedHandle(sharedFenceD3D12.Get(), nullptr, GENERIC_ALL, nullptr, &fenceHandle),
                    "CreateSharedHandle(fence)");
            HRESULT openHr = d3d11Device5->OpenSharedFence(fenceHandle, IID_PPV_ARGS(&sharedFenceD3D11));
            CloseHandle(fenceHandle);
            Require(openHr, "OpenSharedFence");

            fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!fenceEvent)
                throw std::runtime_error("CreateEventW failed");

            // Root signature:
            //   [0] Root SRV t0 (TLAS)
            //   [1] SRV table t1..t6 (posValid, rawVis, dynTex, cutoutTris, cutoutBatches, cutoutAlpha)
            //   [2] UAV table u0 (outVis)
            //   [3] UAV table u1 (dynVertsOut)
            //   [4] 32-bit constants b0 (RaySunConstants)
            D3D12_DESCRIPTOR_RANGE srvRange{};
            srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvRange.NumDescriptors = 6;
            srvRange.BaseShaderRegister = 1;

            D3D12_DESCRIPTOR_RANGE uav0Range{};
            uav0Range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            uav0Range.NumDescriptors = 1;
            uav0Range.BaseShaderRegister = 0;

            D3D12_DESCRIPTOR_RANGE uav1Range{};
            uav1Range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            uav1Range.NumDescriptors = 1;
            uav1Range.BaseShaderRegister = 1;

            D3D12_ROOT_PARAMETER params[5]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[0].Descriptor.ShaderRegister = 0;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1].DescriptorTable.NumDescriptorRanges = 1;
            params[1].DescriptorTable.pDescriptorRanges = &srvRange;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[2].DescriptorTable.NumDescriptorRanges = 1;
            params[2].DescriptorTable.pDescriptorRanges = &uav0Range;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[3].DescriptorTable.NumDescriptorRanges = 1;
            params[3].DescriptorTable.pDescriptorRanges = &uav1Range;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            params[4].Constants.ShaderRegister = 0;
            params[4].Constants.Num32BitValues = sizeof(RaySunConstants) / 4;

            D3D12_ROOT_SIGNATURE_DESC rsDesc{};
            rsDesc.NumParameters = 5;
            rsDesc.pParameters = params;
            ComPtr<ID3DBlob> sigBlob, errBlob;
            Require(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob),
                    "D3D12SerializeRootSignature");
            Require(d3d12Device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                                     IID_PPV_ARGS(&root)),
                    "CreateRootSignature");

            auto makePso = [&](const unsigned char *bytes, size_t size, ComPtr<ID3D12PipelineState> &out, const char *name) {
                D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
                pd.pRootSignature = root.Get();
                pd.CS = {bytes, size};
                Require(d3d12Device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&out)), name);
            };
            makePso(g_EnvironmentRaySunTrace, sizeof(g_EnvironmentRaySunTrace), tracePso, "CreatePSO(Trace)");
            makePso(g_EnvironmentRaySunFilter, sizeof(g_EnvironmentRaySunFilter), filterPso, "CreatePSO(Filter)");
            makePso(g_EnvironmentRaySunUnpack, sizeof(g_EnvironmentRaySunUnpack), unpackDynPso, "CreatePSO(UnpackDyn)");

            // Heap layout:
            // [0]=posValid SRV, [1]=rawVis SRV, [2]=dynShared SRV,
            // [3]=cutoutTris SRV, [4]=cutoutBatches SRV, [5]=cutoutAlpha SRV,
            // [6]=rawVis UAV, [7]=filteredVis UAV, [8]=dynVertsBuf UAV
            D3D12_DESCRIPTOR_HEAP_DESC hd{};
            hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            hd.NumDescriptors = 9;
            hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            Require(d3d12Device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvUavHeap)), "CreateDescriptorHeap");
            descriptorSize = d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

            // Dynamic actors shared texture (1024 x 256 RGBA32F) + D3D12 vertex buffer + dynamic BLAS + TLAS
            D3D11_TEXTURE2D_DESC d11{};
            d11.Width = kDynTexWidth;
            d11.Height = kDynTexHeight;
            d11.MipLevels = 1;
            d11.ArraySize = 1;
            d11.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            d11.SampleDesc.Count = 1;
            d11.Usage = D3D11_USAGE_DEFAULT;
            d11.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            Require(d3d11Device->CreateTexture2D(&d11, nullptr, &dynPrivateD3D11), "Create dynPrivateD3D11");
            Require(d3d11Device->CreateUnorderedAccessView(dynPrivateD3D11.Get(), nullptr, &dynPrivateUav),
                    "Create dynPrivateUav");

            d11.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            d11.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
            Require(d3d11Device->CreateTexture2D(&d11, nullptr, &dynSharedD3D11), "Create dynSharedD3D11");
            ComPtr<IDXGIResource1> dynDxgi;
            Require(dynSharedD3D11.As(&dynDxgi), "Query IDXGIResource1(dyn)");
            HANDLE dynHandle = nullptr;
            Require(dynDxgi->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                nullptr, &dynHandle),
                    "CreateSharedHandle(dyn)");
            HRESULT hrDyn = d3d12Device->OpenSharedHandle(dynHandle, IID_PPV_ARGS(&dynSharedD3D12));
            CloseHandle(dynHandle);
            Require(hrDyn, "OpenSharedHandle(dyn)");

            dynVertsBuf = CreateBuffer(UINT64(kMaxDynVerts) * 12, D3D12_HEAP_TYPE_DEFAULT,
                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

            // Preallocate dynamic BLAS & TLAS buffers for worst-case dynamic triangle count + 3 TLAS instances
            D3D12_RAYTRACING_GEOMETRY_DESC dynGeom{};
            dynGeom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
            dynGeom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
            dynGeom.Triangles.VertexBuffer.StartAddress = dynVertsBuf->GetGPUVirtualAddress();
            dynGeom.Triangles.VertexBuffer.StrideInBytes = 12;
            dynGeom.Triangles.VertexCount = kMaxDynVerts;
            dynGeom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS dynInputs{};
            dynInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
            dynInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
            dynInputs.NumDescs = 1;
            dynInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
            dynInputs.pGeometryDescs = &dynGeom;
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO dynInfo{};
            d3d12Device->GetRaytracingAccelerationStructurePrebuildInfo(&dynInputs, &dynInfo);
            dynBlas = CreateBuffer(dynInfo.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                   D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            dynBlasScratch = CreateBuffer(dynInfo.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                          D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs{};
            tlasInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
            tlasInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
            tlasInputs.NumDescs = 4;
            tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlasInfo{};
            d3d12Device->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &tlasInfo);
            tlas = CreateBuffer(tlasInfo.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            tlasScratch = CreateBuffer(tlasInfo.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                       D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            for (UINT s = 0; s < kFrameSlots; ++s) {
                slots[s].tlasInstances = CreateBuffer(4 * sizeof(D3D12_RAYTRACING_INSTANCE_DESC),
                                                      D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
            }

            // Dummy cutout buffers in VRAM (DEFAULT heap) so descriptors [3..5] are always valid
            // even on maps without cutouts; staged together with the head BLAS build below.
            CutoutTriGpu dummyTri{};
            CutoutBatchGpu dummyBatch{};
            uint32_t dummyAlpha = 0xFFFFFFFFu;
            auto dummyTriUpload = CreateBuffer(sizeof(dummyTri), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                               D3D12_RESOURCE_FLAG_NONE, &dummyTri);
            auto dummyBatchUpload = CreateBuffer(sizeof(dummyBatch), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                 D3D12_RESOURCE_FLAG_NONE, &dummyBatch);
            auto dummyAlphaUpload = CreateBuffer(sizeof(dummyAlpha), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                 D3D12_RESOURCE_FLAG_NONE, &dummyAlpha);
            cutoutTrisBuf = CreateBuffer(sizeof(dummyTri), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
            cutoutBatchesBuf = CreateBuffer(sizeof(dummyBatch), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
            cutoutAlphaBuf = CreateBuffer(sizeof(dummyAlpha), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);

            // Build static anatomical helmeted head + neck BLAS once (placed via TLAS transform in first person)
            {
                std::vector<Vec3> headVerts;
                constexpr int kLon = 12, kLat = 8;
                constexpr float kPi = 3.14159265358979323846f;
                constexpr float kRx = 4.7f, kRy = 4.9f, kRz = 5.5f;
                auto spherePt = [&](int la, int lo) -> Vec3 {
                    float phi = kPi * float(la) / float(kLat);
                    float theta = 2.0f * kPi * float(lo % kLon) / float(kLon);
                    float sp = std::sin(phi), cp = std::cos(phi);
                    return {kRx * sp * std::cos(theta), kRy * sp * std::sin(theta), kRz * cp};
                };
                for (int la = 0; la < kLat; ++la) {
                    for (int lo = 0; lo < kLon; ++lo) {
                        Vec3 p00 = spherePt(la, lo);
                        Vec3 p10 = spherePt(la + 1, lo);
                        Vec3 p11 = spherePt(la + 1, lo + 1);
                        Vec3 p01 = spherePt(la, lo + 1);
                        if (la > 0) {
                            headVerts.push_back(p00);
                            headVerts.push_back(p10);
                            headVerts.push_back(p11);
                        }
                        if (la + 1 < kLat) {
                            headVerts.push_back(p00);
                            headVerts.push_back(p11);
                            headVerts.push_back(p01);
                        }
                    }
                }
                // Tapered neck cylinder bridging cranium down into torso collar (z = -9.5 .. -1.5)
                constexpr float kNeckTopZ = -1.5f, kNeckBotZ = -9.5f;
                constexpr float kNeckTopR = 3.2f, kNeckBotR = 3.8f;
                for (int lo = 0; lo < kLon; ++lo) {
                    float t0 = 2.0f * kPi * float(lo) / float(kLon);
                    float t1 = 2.0f * kPi * float((lo + 1) % kLon) / float(kLon);
                    Vec3 b0{kNeckBotR * std::cos(t0), kNeckBotR * std::sin(t0), kNeckBotZ};
                    Vec3 b1{kNeckBotR * std::cos(t1), kNeckBotR * std::sin(t1), kNeckBotZ};
                    Vec3 u0{kNeckTopR * std::cos(t0), kNeckTopR * std::sin(t0), kNeckTopZ};
                    Vec3 u1{kNeckTopR * std::cos(t1), kNeckTopR * std::sin(t1), kNeckTopZ};
                    headVerts.push_back(b0); headVerts.push_back(b1); headVerts.push_back(u1);
                    headVerts.push_back(b0); headVerts.push_back(u1); headVerts.push_back(u0);
                }
                auto headUpload = CreateBuffer(headVerts.size() * sizeof(Vec3), D3D12_HEAP_TYPE_UPLOAD,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE,
                                               headVerts.data());
                D3D12_RAYTRACING_GEOMETRY_DESC hg{};
                hg.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
                hg.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
                hg.Triangles.VertexBuffer.StartAddress = headUpload->GetGPUVirtualAddress();
                hg.Triangles.VertexBuffer.StrideInBytes = sizeof(Vec3);
                hg.Triangles.VertexCount = UINT(headVerts.size());
                hg.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS hi{};
                hi.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                hi.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
                hi.NumDescs = 1;
                hi.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
                hi.pGeometryDescs = &hg;
                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO hinfo{};
                d3d12Device->GetRaytracingAccelerationStructurePrebuildInfo(&hi, &hinfo);
                headBlas = CreateBuffer(hinfo.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                        D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                auto hScratch = CreateBuffer(hinfo.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                             D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                Require(slots[0].allocator->Reset(), "Reset allocator (head BLAS)");
                Require(list->Reset(slots[0].allocator.Get(), nullptr), "Reset list (head BLAS)");
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC hbuild{};
                hbuild.Inputs = hi;
                hbuild.DestAccelerationStructureData = headBlas->GetGPUVirtualAddress();
                hbuild.ScratchAccelerationStructureData = hScratch->GetGPUVirtualAddress();
                list->BuildRaytracingAccelerationStructure(&hbuild, 0, nullptr);
                list->CopyBufferRegion(cutoutTrisBuf.Get(), 0, dummyTriUpload.Get(), 0, sizeof(dummyTri));
                list->CopyBufferRegion(cutoutBatchesBuf.Get(), 0, dummyBatchUpload.Get(), 0, sizeof(dummyBatch));
                list->CopyBufferRegion(cutoutAlphaBuf.Get(), 0, dummyAlphaUpload.Get(), 0, sizeof(dummyAlpha));
                D3D12_RESOURCE_BARRIER dummyReady[3] = {
                    Transition(cutoutTrisBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    Transition(cutoutBatchesBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    Transition(cutoutAlphaBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                };
                list->ResourceBarrier(3, dummyReady);
                Require(list->Close(), "Close list (head BLAS)");
                ID3D12CommandList *hLists[] = {list.Get()};
                queue->ExecuteCommandLists(1, hLists);
                const UINT64 hFence = ++fenceValue;
                Require(queue->Signal(sharedFenceD3D12.Get(), hFence), "Signal fence (head BLAS)");
                lastD3D12Submitted = hFence;
                slots[0].fenceValue = hFence;
                Drain();
                WaitIdle();
            }

            // Populate fixed descriptors [2]=dynSharedD3D12 SRV, [3..5]=cutout dummy SRVs, [8]=dynVertsBuf UAV
            D3D12_CPU_DESCRIPTOR_HANDLE hBase = srvUavHeap->GetCPUDescriptorHandleForHeapStart();
            D3D12_SHADER_RESOURCE_VIEW_DESC dynSrv{};
            dynSrv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            dynSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            dynSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            dynSrv.Texture2D.MipLevels = 1;
            d3d12Device->CreateShaderResourceView(dynSharedD3D12.Get(), &dynSrv, {hBase.ptr + 2ull * descriptorSize});

            WriteCutoutDescriptors(1, 1, 4);

            D3D12_UNORDERED_ACCESS_VIEW_DESC dynUav{};
            dynUav.Format = DXGI_FORMAT_R32_TYPELESS;
            dynUav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            dynUav.Buffer.NumElements = kMaxDynVerts * 3;
            dynUav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            d3d12Device->CreateUnorderedAccessView(dynVertsBuf.Get(), nullptr, &dynUav, {hBase.ptr + 8ull * descriptorSize});

            if (!InitD3D11Base())
                return false;

            d3d12Ready = true;
            SetLastError("");
            return true;
        } catch (const std::exception &e) {
            SetLastError(e.what());
            d3d12Ready = false;
            return false;
        }
    }

    bool EnsureTargets(UINT w, UINT h) {
        if (width == w && height == h && posSharedD3D11 && visSharedSrv)
            return true;
        try {
            WaitIdle();
            posPrivateD3D11.Reset();
            posPrivateUav.Reset();
            posSharedD3D11.Reset();
            visSharedD3D11.Reset();
            visSharedSrv.Reset();
            posSharedD3D12.Reset();
            rawVisUavD3D12.Reset();
            filteredVisUavD3D12.Reset();
            visSharedD3D12.Reset();

            D3D12_HEAP_PROPERTIES defaultHeap{};
            defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

            // 1. Shared RGBA32F posValid (created on D3D11 with SHARED_NTHANDLE, opened on D3D12)
            D3D11_TEXTURE2D_DESC sharedPos11{};
            sharedPos11.Width = w;
            sharedPos11.Height = h;
            sharedPos11.MipLevels = 1;
            sharedPos11.ArraySize = 1;
            sharedPos11.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            sharedPos11.SampleDesc.Count = 1;
            sharedPos11.Usage = D3D11_USAGE_DEFAULT;
            sharedPos11.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            sharedPos11.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
            Require(d3d11Device->CreateTexture2D(&sharedPos11, nullptr, &posSharedD3D11), "Create posSharedD3D11");

            ComPtr<IDXGIResource1> posDxgi;
            Require(posSharedD3D11.As(&posDxgi), "Query IDXGIResource1(pos)");
            HANDLE posHandle = nullptr;
            Require(posDxgi->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                nullptr, &posHandle),
                    "CreateSharedHandle(pos)");
            HRESULT hrPos = d3d12Device->OpenSharedHandle(posHandle, IID_PPV_ARGS(&posSharedD3D12));
            CloseHandle(posHandle);
            Require(hrPos, "OpenSharedHandle(pos)");

            D3D11_TEXTURE2D_DESC p11{};
            p11.Width = w;
            p11.Height = h;
            p11.MipLevels = 1;
            p11.ArraySize = 1;
            p11.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            p11.SampleDesc.Count = 1;
            p11.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            Require(d3d11Device->CreateTexture2D(&p11, nullptr, &posPrivateD3D11), "Create posPrivateD3D11");
            Require(d3d11Device->CreateUnorderedAccessView(posPrivateD3D11.Get(), nullptr, &posPrivateUav),
                    "Create posPrivateUav");

            // 2. Shared RGBA8_UNORM visShared (created on D3D11 with SHARED_NTHANDLE, opened on D3D12)
            D3D11_TEXTURE2D_DESC sharedVis11{};
            sharedVis11.Width = w;
            sharedVis11.Height = h;
            sharedVis11.MipLevels = 1;
            sharedVis11.ArraySize = 1;
            sharedVis11.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sharedVis11.SampleDesc.Count = 1;
            sharedVis11.Usage = D3D11_USAGE_DEFAULT;
            sharedVis11.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            sharedVis11.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
            Require(d3d11Device->CreateTexture2D(&sharedVis11, nullptr, &visSharedD3D11), "Create visSharedD3D11");
            Require(d3d11Device->CreateShaderResourceView(visSharedD3D11.Get(), nullptr, &visSharedSrv),
                    "Create visSharedSrv");

            ComPtr<IDXGIResource1> visDxgi;
            Require(visSharedD3D11.As(&visDxgi), "Query IDXGIResource1(vis)");
            HANDLE visHandle = nullptr;
            Require(visDxgi->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                nullptr, &visHandle),
                    "CreateSharedHandle(vis)");
            HRESULT hrVis = d3d12Device->OpenSharedHandle(visHandle, IID_PPV_ARGS(&visSharedD3D12));
            CloseHandle(visHandle);
            Require(hrVis, "OpenSharedHandle(vis)");

            // 3. Private D3D12 UAVs for Trace & Filter
            D3D12_RESOURCE_DESC uavDesc{};
            uavDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            uavDesc.Width = w;
            uavDesc.Height = h;
            uavDesc.DepthOrArraySize = 1;
            uavDesc.MipLevels = 1;
            uavDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            uavDesc.SampleDesc.Count = 1;
            uavDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            Require(d3d12Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &uavDesc,
                                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                         IID_PPV_ARGS(&rawVisUavD3D12)),
                    "Create rawVisUavD3D12");
            Require(d3d12Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &uavDesc,
                                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                         IID_PPV_ARGS(&filteredVisUavD3D12)),
                    "Create filteredVisUavD3D12");

            // Update resolution-dependent descriptors: [0]=posValid SRV, [1]=rawVis SRV, [6]=rawVis UAV, [7]=filteredVis UAV
            D3D12_CPU_DESCRIPTOR_HANDLE hBase = srvUavHeap->GetCPUDescriptorHandleForHeapStart();

            D3D12_SHADER_RESOURCE_VIEW_DESC posSrv{};
            posSrv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            posSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            posSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            posSrv.Texture2D.MipLevels = 1;
            d3d12Device->CreateShaderResourceView(posSharedD3D12.Get(), &posSrv, hBase);

            D3D12_SHADER_RESOURCE_VIEW_DESC rawSrv{};
            rawSrv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            rawSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            rawSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            rawSrv.Texture2D.MipLevels = 1;
            d3d12Device->CreateShaderResourceView(rawVisUavD3D12.Get(), &rawSrv, {hBase.ptr + descriptorSize});

            D3D12_UNORDERED_ACCESS_VIEW_DESC uavView{};
            uavView.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            uavView.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            d3d12Device->CreateUnorderedAccessView(rawVisUavD3D12.Get(), nullptr, &uavView,
                                                   {hBase.ptr + 6ull * descriptorSize});
            d3d12Device->CreateUnorderedAccessView(filteredVisUavD3D12.Get(), nullptr, &uavView,
                                                   {hBase.ptr + 7ull * descriptorSize});

            width = w;
            height = h;
            return true;
        } catch (const std::exception &e) {
            SetLastError(e.what());
            return false;
        }
    }

    bool EnsureStaticGeometry(const std::shared_ptr<const OcclusionMesh> &mesh) {
        if (!mesh)
            return false;
        const bool hasVisual = mesh->visual && mesh->visual->renderGeometry &&
                               mesh->visual->rigidPositions.size() >= 3 &&
                               mesh->visual->rigidIndices.size() >= 3 &&
                               (mesh->visual->rigidIndices.size() % 3 == 0);
        const auto &rigidPos = hasVisual ? mesh->visual->rigidPositions : mesh->positions;
        const auto &rigidIdx = hasVisual ? mesh->visual->rigidIndices : mesh->indices;
        if (rigidPos.size() < 3 || rigidIdx.empty() || (rigidIdx.size() % 3 != 0))
            return false;
        if (builtMesh == mesh && staticBlas)
            return true;

        try {
            WaitIdle();
            staticBlas.Reset();
            cutoutBlas.Reset();
            builtMesh = nullptr;
            builtTriangles = 0;
            builtCutoutTriangles = 0;
            builtUsingVisual = false;

            auto vertices = CreateBuffer(rigidPos.size() * sizeof(Vec3), D3D12_HEAP_TYPE_UPLOAD,
                                         D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, rigidPos.data());
            auto indices = CreateBuffer(rigidIdx.size() * sizeof(uint32_t), D3D12_HEAP_TYPE_UPLOAD,
                                        D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, rigidIdx.data());

            D3D12_RAYTRACING_GEOMETRY_DESC staticGeom{};
            staticGeom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
            staticGeom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
            staticGeom.Triangles.VertexBuffer.StartAddress = vertices->GetGPUVirtualAddress();
            staticGeom.Triangles.VertexBuffer.StrideInBytes = sizeof(Vec3);
            staticGeom.Triangles.VertexCount = UINT(rigidPos.size());
            staticGeom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
            staticGeom.Triangles.IndexBuffer = indices->GetGPUVirtualAddress();
            staticGeom.Triangles.IndexCount = UINT(rigidIdx.size());
            staticGeom.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;

            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS staticInputs{};
            staticInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
            staticInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
            staticInputs.NumDescs = 1;
            staticInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
            staticInputs.pGeometryDescs = &staticGeom;

            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO staticInfo{};
            d3d12Device->GetRaytracingAccelerationStructurePrebuildInfo(&staticInputs, &staticInfo);

            auto newStaticBlas = CreateBuffer(staticInfo.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                              D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

            // Pack static alpha-cutout foliage / vines / grates if present, deduplicating identical
            // alpha masks (SharedAlphaMask pointer fast-path + CasterAlphaImageIndex exact content match).
            std::vector<Vec3> cutPos;
            std::vector<CutoutTriGpu> cutTris;
            std::vector<CutoutBatchGpu> cutBatches;
            std::vector<uint8_t> cutAlpha;
            if (mesh->visual && !mesh->visual->batches.empty()) {
                CasterAlphaImageIndex alphaIndex;
                struct AlphaPtrKey {
                    const std::vector<unsigned char> *ptr;
                    uint32_t width, height;
                    bool operator==(const AlphaPtrKey &o) const { return ptr == o.ptr && width == o.width && height == o.height; }
                };
                struct AlphaPtrKeyHash {
                    size_t operator()(const AlphaPtrKey &k) const {
                        return std::hash<const void *>{}(k.ptr) ^ (size_t(k.width) * 2654435761u) ^ (size_t(k.height) * 2246822519u);
                    }
                };
                std::unordered_map<AlphaPtrKey, unsigned, AlphaPtrKeyHash> alphaPtrCache;
                std::vector<uint32_t> uniqueAlphaOffsets;
                for (const auto &b : mesh->visual->batches) {
                    if (b.vertices.empty() || b.indices.size() < 3)
                        continue;
                    if (mesh->visual->renderGeometry && b.cutoff <= 0.f && !b.animation.Active())
                        continue;
                    const size_t expectedAlpha = size_t(b.width) * size_t(b.height);
                    if (b.cutoff > 0.f && (b.width == 0 || b.height == 0 || b.alpha.size() < expectedAlpha))
                        continue;
                    uint32_t batchIdx = uint32_t(cutBatches.size());
                    CutoutBatchGpu bg{};
                    bg.width = b.cutoff > 0.f ? b.width : 0u;
                    bg.height = b.cutoff > 0.f ? b.height : 0u;
                    bg.cutoff = b.cutoff;
                    bg.addressU = b.addressU;
                    bg.addressV = b.addressV;
                    bg.animated = b.animation.Active() ? 1u : 0u;
                    if (b.cutoff > 0.f) {
                        if (b.alpha.size() == expectedAlpha) {
                            unsigned image = ~0u;
                            const auto *sharedPtr = b.alpha.Shared().get();
                            if (sharedPtr) {
                                const auto it = alphaPtrCache.find(AlphaPtrKey{sharedPtr, b.width, b.height});
                                if (it != alphaPtrCache.end()) image = it->second;
                            }
                            if (image == ~0u) {
                                const auto fp = CasterAlphaFingerprint(b.width, b.height, b.alpha.Vector());
                                image = alphaIndex.Intern(b.width, b.height, b.alpha.Vector(), fp);
                                if (sharedPtr) alphaPtrCache.emplace(AlphaPtrKey{sharedPtr, b.width, b.height}, image);
                            }
                            if (image < uniqueAlphaOffsets.size()) {
                                bg.alphaOffset = uniqueAlphaOffsets[image];
                            } else {
                                while (cutAlpha.size() & 3u)
                                    cutAlpha.push_back(0);
                                bg.alphaOffset = uint32_t(cutAlpha.size());
                                uniqueAlphaOffsets.push_back(bg.alphaOffset);
                                cutAlpha.insert(cutAlpha.end(), b.alpha.begin(), b.alpha.begin() + expectedAlpha);
                            }
                        } else {
                            while (cutAlpha.size() & 3u)
                                cutAlpha.push_back(0);
                            bg.alphaOffset = uint32_t(cutAlpha.size());
                            cutAlpha.insert(cutAlpha.end(), b.alpha.begin(), b.alpha.begin() + expectedAlpha);
                        }
                    }
                    cutBatches.push_back(bg);

                    for (size_t i = 0; i + 2 < b.indices.size(); i += 3) {
                        const auto &v0 = b.vertices[b.indices[i]];
                        const auto &v1 = b.vertices[b.indices[i + 1]];
                        const auto &v2 = b.vertices[b.indices[i + 2]];
                        cutPos.push_back(v0.position);
                        cutPos.push_back(v1.position);
                        cutPos.push_back(v2.position);
                        CutoutTriGpu tg{};
                        tg.uv0[0] = v0.u; tg.uv0[1] = v0.v;
                        tg.uv1[0] = v1.u; tg.uv1[1] = v1.v;
                        tg.uv2[0] = v2.u; tg.uv2[1] = v2.v;
                        tg.batchIndex = batchIdx;
                        cutTris.push_back(tg);
                    }
                }
                while (cutAlpha.size() & 3u)
                    cutAlpha.push_back(0);
            }

            ComPtr<ID3D12Resource> cutVertsUpload;
            ComPtr<ID3D12Resource> newCutoutBlas;
            ComPtr<ID3D12Resource> cutTrisUpload, cutBatchesUpload, cutAlphaUpload;
            ComPtr<ID3D12Resource> newCutoutTrisBuf, newCutoutBatchesBuf, newCutoutAlphaBuf;
            D3D12_RAYTRACING_GEOMETRY_DESC cutGeom{};
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS cutInputs{};
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO cutInfo{};

            if (!cutTris.empty()) {
                if (cutAlpha.empty())
                    cutAlpha.resize(4, 0);
                cutVertsUpload = CreateBuffer(cutPos.size() * sizeof(Vec3), D3D12_HEAP_TYPE_UPLOAD,
                                              D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE,
                                              cutPos.data());
                cutGeom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
                cutGeom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE; // non-opaque -> alpha-tested in RayQuery!
                cutGeom.Triangles.VertexBuffer.StartAddress = cutVertsUpload->GetGPUVirtualAddress();
                cutGeom.Triangles.VertexBuffer.StrideInBytes = sizeof(Vec3);
                cutGeom.Triangles.VertexCount = UINT(cutPos.size());
                cutGeom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;

                cutInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                cutInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
                cutInputs.NumDescs = 1;
                cutInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
                cutInputs.pGeometryDescs = &cutGeom;
                d3d12Device->GetRaytracingAccelerationStructurePrebuildInfo(&cutInputs, &cutInfo);

                newCutoutBlas = CreateBuffer(cutInfo.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                             D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

                const UINT64 trisBytes = cutTris.size() * sizeof(CutoutTriGpu);
                const UINT64 batchesBytes = cutBatches.size() * sizeof(CutoutBatchGpu);
                const UINT64 alphaBytes = cutAlpha.size();
                cutTrisUpload = CreateBuffer(trisBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                             D3D12_RESOURCE_FLAG_NONE, cutTris.data());
                cutBatchesUpload = CreateBuffer(batchesBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                D3D12_RESOURCE_FLAG_NONE, cutBatches.data());
                cutAlphaUpload = CreateBuffer(alphaBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                              D3D12_RESOURCE_FLAG_NONE, cutAlpha.data());
                newCutoutTrisBuf = CreateBuffer(trisBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
                newCutoutBatchesBuf = CreateBuffer(batchesBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
                newCutoutAlphaBuf = CreateBuffer(alphaBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
            }

            UINT64 scratchBytes = std::max(staticInfo.ScratchDataSizeInBytes, cutInfo.ScratchDataSizeInBytes);
            auto scratch = CreateBuffer(scratchBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

            Require(slots[0].allocator->Reset(), "Reset allocator (static BLAS)");
            Require(list->Reset(slots[0].allocator.Get(), nullptr), "Reset list (static BLAS)");

            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC staticBuild{};
            staticBuild.Inputs = staticInputs;
            staticBuild.DestAccelerationStructureData = newStaticBlas->GetGPUVirtualAddress();
            staticBuild.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
            list->BuildRaytracingAccelerationStructure(&staticBuild, 0, nullptr);

            if (newCutoutBlas) {
                D3D12_RESOURCE_BARRIER b = UavBarrier(scratch.Get());
                list->ResourceBarrier(1, &b);
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC cutBuild{};
                cutBuild.Inputs = cutInputs;
                cutBuild.DestAccelerationStructureData = newCutoutBlas->GetGPUVirtualAddress();
                cutBuild.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
                list->BuildRaytracingAccelerationStructure(&cutBuild, 0, nullptr);
                list->CopyBufferRegion(newCutoutTrisBuf.Get(), 0, cutTrisUpload.Get(), 0,
                                       cutTris.size() * sizeof(CutoutTriGpu));
                list->CopyBufferRegion(newCutoutBatchesBuf.Get(), 0, cutBatchesUpload.Get(), 0,
                                       cutBatches.size() * sizeof(CutoutBatchGpu));
                list->CopyBufferRegion(newCutoutAlphaBuf.Get(), 0, cutAlphaUpload.Get(), 0, cutAlpha.size());
                D3D12_RESOURCE_BARRIER cutReady[3] = {
                    Transition(newCutoutTrisBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    Transition(newCutoutBatchesBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    Transition(newCutoutAlphaBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                };
                list->ResourceBarrier(3, cutReady);
            }

            Require(list->Close(), "Close list (static BLAS)");
            ID3D12CommandList *lists[] = {list.Get()};
            queue->ExecuteCommandLists(1, lists);
            const UINT64 buildFence = ++fenceValue;
            Require(queue->Signal(sharedFenceD3D12.Get(), buildFence), "Signal fence (static BLAS)");
            lastD3D12Submitted = buildFence;
            slots[0].fenceValue = buildFence;
            Drain();
            WaitIdle();

            if (newCutoutBlas) {
                cutoutTrisBuf = std::move(newCutoutTrisBuf);
                cutoutBatchesBuf = std::move(newCutoutBatchesBuf);
                cutoutAlphaBuf = std::move(newCutoutAlphaBuf);
                WriteCutoutDescriptors(UINT(cutTris.size()), UINT(cutBatches.size()), UINT(cutAlpha.size()));
            }
            staticBlas = std::move(newStaticBlas);
            cutoutBlas = std::move(newCutoutBlas);
            builtMesh = mesh;
            builtTriangles = rigidIdx.size() / 3;
            builtCutoutTriangles = cutTris.size();
            builtUsingVisual = hasVisual;
            SetLastError("");
            return true;
        } catch (const std::exception &e) {
            SetLastError(e.what());
            return false;
        }
    }
} state;

} // namespace

void BeginRaySun(ID3D11Device *device) {
    std::lock_guard<std::recursive_mutex> lock(g_statusMutex);
    EndRaySun();
    if (!device)
        return;
    state.d3d11Device = device;
}

void EndRaySun() {
    std::lock_guard<std::recursive_mutex> lock(g_statusMutex);
    state.Drain();
    if (state.fenceEvent) CloseHandle(state.fenceEvent);
    state.fenceEvent = nullptr;
    state = State{};
    g_lastError.clear();
}

void SetDxrSunEnabled(bool enabled) {
    g_enabled.store(enabled, std::memory_order_relaxed);
    if (!enabled) g_releaseRequested.store(true, std::memory_order_release);
}
bool DxrSunEnabled() { return g_enabled.load(std::memory_order_relaxed); }

void PollRaySunRelease() {
    if (!g_releaseRequested.exchange(false, std::memory_order_acquire))
        return;
    if (g_enabled.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::recursive_mutex> lock(g_statusMutex);
    if (g_enabled.load(std::memory_order_relaxed))
        return;
    if (!state.d3d12Attempted && !state.d3d12Device && !state.builtMesh && !state.resolveCb)
        return;
    ComPtr<ID3D11Device> keepDevice = state.d3d11Device;
    state.Drain();
    if (state.fenceEvent) CloseHandle(state.fenceEvent);
    state.fenceEvent = nullptr;
    state = State{};
    state.d3d11Device = std::move(keepDevice);
    g_lastError.clear();
}

void SetDxrSunSamples(unsigned samples) {
    g_samples.store(std::clamp(samples, 1u, 16u), std::memory_order_relaxed);
}
unsigned DxrSunSamples() { return g_samples.load(std::memory_order_relaxed); }

std::string DxrSunStatus() {
    std::lock_guard<std::recursive_mutex> lock(g_statusMutex);
    std::ostringstream oss;
    oss << "enabled=" << (DxrSunEnabled() ? "on" : "off")
        << " ready=" << (state.d3d12Ready ? 1 : 0)
        << " samples=" << DxrSunSamples()
        << " effectiveSamples=" << state.effectiveSamples
        << " mode=" << (DxrSunEnabled() && state.lastTraceSucceeded ? "dxr" : "raster")
        << " skippedDynTris=" << state.skippedDynamicTriangles
        << " visualGeo=" << (state.builtUsingVisual ? 1 : 0)
        << " staticTris=" << state.builtTriangles
        << " cutoutTris=" << state.builtCutoutTriangles
        << " dynTris=" << state.lastDynamicTriangles
        << " fpHead=" << (state.lastHasFirstPersonHead ? 1 : 0)
        << " target=" << state.width << "x" << state.height;
    if (!state.adapterName.empty())
        oss << " adapter=\"" << state.adapterName << "\"";
    if (!g_lastError.empty())
        oss << " error=\"" << g_lastError << "\"";
    return oss.str();
}

ID3D11ShaderResourceView *RaySunVisibility(
    ID3D11DeviceContext *immediate,
    ID3D11ShaderResourceView *depthSrv,
    UINT width,
    UINT height,
    unsigned msaaSamples,
    bool reversedDepth,
    const D3D11_VIEWPORT &vp,
    const Matrix &clipToWorld,
    Vec3 camera,
    Vec3 sunDirection,
    float tanHalfAngle,
    const std::shared_ptr<const OcclusionMesh> &occlusion,
    const std::vector<DynamicCasterStream> &dynamicStreams,
    bool hasFirstPersonHead,
    Vec3 firstPersonHead,
    Vec3 firstPersonNeck) {

    std::lock_guard<std::recursive_mutex> lock(g_statusMutex);
    state.lastTraceSucceeded = false;
    state.effectiveSamples = 0;
    state.lastDynamicTriangles = 0;
    state.skippedDynamicTriangles = 0;
    if (!DxrSunEnabled()) {
        PollRaySunRelease();
        return nullptr;
    }
    if (state.failedSubmission) return nullptr;
    if (!immediate || !depthSrv || !occlusion || width == 0 || height == 0)
        return nullptr;

    unsigned shaderIdx = 0;
    while (shaderIdx < 4 && (1u << shaderIdx) != msaaSamples)
        ++shaderIdx;
    if (shaderIdx == 4)
        return nullptr;

    if (!state.d3d11Device) {
        immediate->GetDevice(&state.d3d11Device);
        if (!state.d3d11Device)
            return nullptr;
    }

    if (!state.InitD3D12() || !state.EnsureResolveShader(shaderIdx))
        return nullptr;
    auto &slot = state.slots[state.nextSlot];
    try {
        state.WaitForFence(slot.fenceValue);
    } catch (const std::exception &e) {
        SetLastError(e.what());
        state.failedSubmission = true;
        return nullptr;
    }
    if (!state.EnsureTargets(width, height))
        return nullptr;
    if (!state.EnsureStaticGeometry(occlusion))
        return nullptr;

    ComPtr<ID3D11DeviceContext4> ctx4;
    if (FAILED(immediate->QueryInterface(IID_PPV_ARGS(&ctx4)))) {
        SetLastError("Query ID3D11DeviceContext4 failed");
        return nullptr;
    }

    // Save D3D11 CS state once for both Resolve and PackDyn
    ComPtr<ID3D11ComputeShader> prevShader;
    ID3D11ClassInstance *prevInstances[256];
    UINT prevInstanceCount = 256;
    immediate->CSGetShader(prevShader.GetAddressOf(), prevInstances, &prevInstanceCount);
    ID3D11Buffer *prevCb = nullptr;
    immediate->CSGetConstantBuffers(0, 1, &prevCb);
    ID3D11ShaderResourceView *prevSrv = nullptr;
    immediate->CSGetShaderResources(0, 1, &prevSrv);
    ID3D11UnorderedAccessView *prevUav = nullptr;
    immediate->CSGetUnorderedAccessViews(0, 1, &prevUav);

    // 1A. D3D11: resolve MSAA depth -> worldPos + continuity validity
    ResolveParams rp{};
    rp.clipToWorld = clipToWorld;
    rp.camera[0] = camera.x;
    rp.camera[1] = camera.y;
    rp.camera[2] = camera.z;
    rp.viewport[0] = vp.TopLeftX;
    rp.viewport[1] = vp.TopLeftY;
    rp.viewport[2] = vp.Width;
    rp.viewport[3] = vp.Height;
    rp.depthInfo[0] = vp.MinDepth;
    rp.depthInfo[1] = vp.MaxDepth - vp.MinDepth;
    rp.depthInfo[2] = reversedDepth ? 1.0f : 0.0f;

    immediate->UpdateSubresource(state.resolveCb.Get(), 0, nullptr, &rp, 0, 0);
    ID3D11Buffer *cb = state.resolveCb.Get();
    immediate->CSSetConstantBuffers(0, 1, &cb);
    immediate->CSSetShaderResources(0, 1, &depthSrv);
    ID3D11UnorderedAccessView *uav = state.posPrivateUav.Get();
    immediate->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    immediate->CSSetShader(state.resolveShaders[shaderIdx].Get(), nullptr, 0);
    immediate->Dispatch((width + 7) / 8, (height + 7) / 8, 1);

    // 1B. D3D11: pack dynamic players / weapons / doors / props into shared RGBA32F texture
    UINT dynVertCount = 0;
    if (!dynamicStreams.empty()) {
        ID3D11Buffer *packCb = state.packDynCb.Get();
        ID3D11UnorderedAccessView *dynUav = state.dynPrivateUav.Get();
        immediate->CSSetConstantBuffers(0, 1, &packCb);
        immediate->CSSetUnorderedAccessViews(0, 1, &dynUav, nullptr);
        immediate->CSSetShader(state.packDynShader.Get(), nullptr, 0);

        for (const auto &s : dynamicStreams) {
            if (!s.buffer || s.vertexCount < 3)
                continue;
            UINT room = kMaxDynVerts - dynVertCount;
            room -= room % 3;
            if (room < 3) {
                state.skippedDynamicTriangles += s.vertexCount / 3;
                continue;
            }
            UINT take = std::min(s.vertexCount, room);
            take -= take % 3;
            if (take < 3)
                continue;
            ID3D11ShaderResourceView *streamSrv = state.StreamSrv(s.buffer);
            if (!streamSrv) {
                state.skippedDynamicTriangles += s.vertexCount / 3;
                continue;
            }
            state.skippedDynamicTriangles += (s.vertexCount - take) / 3;
            PackParams pp{dynVertCount, take, 0, 0};
            immediate->UpdateSubresource(state.packDynCb.Get(), 0, nullptr, &pp, 0, 0);
            immediate->CSSetShaderResources(0, 1, &streamSrv);
            immediate->Dispatch((take + 63) / 64, 1, 1);
            dynVertCount += take;
        }
    }
    state.lastDynamicTriangles = dynVertCount / 3;

    // Unbind & restore D3D11 CS state
    ID3D11UnorderedAccessView *nullUav = nullptr;
    ID3D11ShaderResourceView *nullSrv = nullptr;
    immediate->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
    immediate->CSSetShaderResources(0, 1, &nullSrv);
    UINT keepCounter = ~0u;
    immediate->CSSetUnorderedAccessViews(0, 1, &prevUav, &keepCounter);
    immediate->CSSetShaderResources(0, 1, &prevSrv);
    immediate->CSSetConstantBuffers(0, 1, &prevCb);
    immediate->CSSetShader(prevShader.Get(), prevInstances, prevInstanceCount);
    for (UINT i = 0; i < prevInstanceCount; ++i)
        if (prevInstances[i])
            prevInstances[i]->Release();
    if (prevSrv)
        prevSrv->Release();
    if (prevCb)
        prevCb->Release();
    if (prevUav)
        prevUav->Release();

    if (state.skippedDynamicTriangles) {
        // A partial BLAS makes shadows depend on actor submission order. The
        // caller still owns the raster atlas and can shade this entire frame.
        SetLastError("Incomplete dynamic casters, using raster for this frame");
        return nullptr;
    }

    // Copy resolved positions (and used rows of dynamic vertices) into shared textures
    immediate->CopyResource(state.posSharedD3D11.Get(), state.posPrivateD3D11.Get());
    if (dynVertCount >= 3) {
        UINT rows = (dynVertCount + kDynTexWidth - 1) / kDynTexWidth;
        rows = std::min(rows, kDynTexHeight);
        D3D11_BOX box{0, 0, 0, kDynTexWidth, rows, 1};
        immediate->CopySubresourceRegion(state.dynSharedD3D11.Get(), 0, 0, 0, 0, state.dynPrivateD3D11.Get(), 0, &box);
    }

    // Signal GPU fence from D3D11 and flush so D3D12's Queue::Wait sees the submitted work immediately
    const UINT64 d3d11ReadyValue = ++state.fenceValue;
    if (FAILED(ctx4->Signal(state.sharedFenceD3D11.Get(), d3d11ReadyValue))) {
        SetLastError("D3D11 fence Signal failed");
        return nullptr;
    }
    immediate->Flush();

    // 2. D3D12: unpack dynamic actors, build dynamic BLAS + 3-instance TLAS, trace & filter
    try {
        Require(state.queue->Wait(state.sharedFenceD3D12.Get(), d3d11ReadyValue), "D3D12 Queue::Wait");
        Require(slot.allocator->Reset(), "Reset allocator");
        Require(state.list->Reset(slot.allocator.Get(), nullptr), "Reset command list");

        ID3D12DescriptorHeap *heaps[] = {state.srvUavHeap.Get()};
        state.list->SetDescriptorHeaps(1, heaps);
        state.list->SetComputeRootSignature(state.root.Get());

        D3D12_GPU_DESCRIPTOR_HANDLE gpuBase = state.srvUavHeap->GetGPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE gpuRawUav = {gpuBase.ptr + 6ull * state.descriptorSize};
        D3D12_GPU_DESCRIPTOR_HANDLE gpuFilteredUav = {gpuBase.ptr + 7ull * state.descriptorSize};
        D3D12_GPU_DESCRIPTOR_HANDLE gpuDynUav = {gpuBase.ptr + 8ull * state.descriptorSize};

        // 2A. Dynamic actors BLAS rebuild (players, weapons, doors, props)
        if (dynVertCount >= 3) {
            D3D12_RESOURCE_BARRIER dynIn =
                Transition(state.dynSharedD3D12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            state.list->ResourceBarrier(1, &dynIn);

            RaySunConstants unpackRc{};
            unpackRc.dims[2] = dynVertCount;
            state.list->SetPipelineState(state.unpackDynPso.Get());
            state.list->SetComputeRootDescriptorTable(1, gpuBase);
            state.list->SetComputeRootDescriptorTable(3, gpuDynUav);
            state.list->SetComputeRoot32BitConstants(4, sizeof(RaySunConstants) / 4, &unpackRc, 0);
            state.list->Dispatch((dynVertCount + 63) / 64, 1, 1);

            D3D12_RESOURCE_BARRIER dynToAs[2] = {
                UavBarrier(state.dynVertsBuf.Get()),
                Transition(state.dynVertsBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            };
            state.list->ResourceBarrier(2, dynToAs);

            D3D12_RAYTRACING_GEOMETRY_DESC dynGeom{};
            dynGeom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
            dynGeom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
            dynGeom.Triangles.VertexBuffer.StartAddress = state.dynVertsBuf->GetGPUVirtualAddress();
            dynGeom.Triangles.VertexBuffer.StrideInBytes = 12;
            dynGeom.Triangles.VertexCount = dynVertCount;
            dynGeom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;

            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC dynBuild{};
            dynBuild.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
            dynBuild.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
            dynBuild.Inputs.NumDescs = 1;
            dynBuild.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
            dynBuild.Inputs.pGeometryDescs = &dynGeom;
            dynBuild.DestAccelerationStructureData = state.dynBlas->GetGPUVirtualAddress();
            dynBuild.ScratchAccelerationStructureData = state.dynBlasScratch->GetGPUVirtualAddress();
            state.list->BuildRaytracingAccelerationStructure(&dynBuild, 0, nullptr);

            D3D12_RESOURCE_BARRIER dynDone[3] = {
                UavBarrier(state.dynBlas.Get()),
                Transition(state.dynVertsBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                Transition(state.dynSharedD3D12.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
            };
            state.list->ResourceBarrier(3, dynDone);
        }

        // 2B. Rebuild 1..4-instance TLAS (0=static rigid visual, 1=cutout foliage, 2=dynamic actors, 3=first-person head)
        D3D12_RAYTRACING_INSTANCE_DESC insts[4]{};
        UINT instCount = 0;
        auto pushInst = [&](UINT id, ID3D12Resource *blasRes) {
            auto &d = insts[instCount++];
            d.Transform[0][0] = d.Transform[1][1] = d.Transform[2][2] = 1.0f;
            d.InstanceID = id;
            d.InstanceMask = 0xFF;
            d.AccelerationStructure = blasRes->GetGPUVirtualAddress();
        };
        pushInst(0, state.staticBlas.Get());
        if (state.cutoutBlas)
            pushInst(1, state.cutoutBlas.Get());
        if (dynVertCount >= 3)
            pushInst(2, state.dynBlas.Get());
        state.lastHasFirstPersonHead = false;
        if (hasFirstPersonHead && state.headBlas) {
            Vec3 up = firstPersonHead - firstPersonNeck;
            float upLen = std::sqrt(up.x * up.x + up.y * up.y + up.z * up.z);
            if (upLen > 1e-3f) {
                up = {up.x / upLen, up.y / upLen, up.z / upLen};
            } else {
                up = {0.f, 0.f, 1.f};
            }
            Vec3 ref = std::abs(up.x) < 0.9f ? Vec3{1.f, 0.f, 0.f} : Vec3{0.f, 1.f, 0.f};
            Vec3 right{up.y * ref.z - up.z * ref.y, up.z * ref.x - up.x * ref.z, up.x * ref.y - up.y * ref.x};
            float rLen = std::sqrt(right.x * right.x + right.y * right.y + right.z * right.z);
            right = rLen > 1e-4f ? Vec3{right.x / rLen, right.y / rLen, right.z / rLen} : Vec3{1.f, 0.f, 0.f};
            Vec3 fwd{right.y * up.z - right.z * up.y, right.z * up.x - right.x * up.z, right.x * up.y - right.y * up.x};
            auto &d = insts[instCount++];
            d.Transform[0][0] = right.x; d.Transform[0][1] = fwd.x; d.Transform[0][2] = up.x; d.Transform[0][3] = firstPersonHead.x;
            d.Transform[1][0] = right.y; d.Transform[1][1] = fwd.y; d.Transform[1][2] = up.y; d.Transform[1][3] = firstPersonHead.y;
            d.Transform[2][0] = right.z; d.Transform[2][1] = fwd.z; d.Transform[2][2] = up.z; d.Transform[2][3] = firstPersonHead.z;
            d.InstanceID = 3;
            d.InstanceMask = 0xFF;
            d.AccelerationStructure = state.headBlas->GetGPUVirtualAddress();
            state.lastHasFirstPersonHead = true;
        }

        void *mappedInst = nullptr;
        D3D12_RANGE emptyRange{};
        Require(slot.tlasInstances->Map(0, &emptyRange, &mappedInst), "Map tlasInstances");
        std::memcpy(mappedInst, insts, instCount * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
        slot.tlasInstances->Unmap(0, nullptr);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasBuild{};
        tlasBuild.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        tlasBuild.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        tlasBuild.Inputs.NumDescs = instCount;
        tlasBuild.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        tlasBuild.Inputs.InstanceDescs = slot.tlasInstances->GetGPUVirtualAddress();
        tlasBuild.DestAccelerationStructureData = state.tlas->GetGPUVirtualAddress();
        tlasBuild.ScratchAccelerationStructureData = state.tlasScratch->GetGPUVirtualAddress();
        state.list->BuildRaytracingAccelerationStructure(&tlasBuild, 0, nullptr);

        D3D12_RESOURCE_BARRIER preTrace[2] = {
            UavBarrier(state.tlas.Get()),
            Transition(state.posSharedD3D12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        state.list->ResourceBarrier(2, preTrace);

        // 2C. Pass A: DXR Trace
        RaySunConstants rc{};
        rc.sunDirTan[0] = sunDirection.x;
        rc.sunDirTan[1] = sunDirection.y;
        rc.sunDirTan[2] = sunDirection.z;
        rc.sunDirTan[3] = std::max(tanHalfAngle, 0.0f);
        rc.cameraBias[0] = camera.x;
        rc.cameraBias[1] = camera.y;
        rc.cameraBias[2] = camera.z;
        rc.cameraBias[3] = 0.45f;
        rc.dims[0] = width;
        rc.dims[1] = height;
        rc.dims[2] = state.effectiveSamples = rc.sunDirTan[3] <= 1e-5f ? 1u : DxrSunSamples();
        rc.dims[3] = 16384;

        state.list->SetPipelineState(state.tracePso.Get());
        state.list->SetComputeRootShaderResourceView(0, state.tlas->GetGPUVirtualAddress());
        state.list->SetComputeRootDescriptorTable(1, gpuBase);
        state.list->SetComputeRootDescriptorTable(2, gpuRawUav);
        state.list->SetComputeRoot32BitConstants(4, sizeof(RaySunConstants) / 4, &rc, 0);
        state.list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);

        // 2D. Pass B: Edge+normal-aware 3x3 bilateral filter
        D3D12_RESOURCE_BARRIER midBarriers[2] = {
            UavBarrier(state.rawVisUavD3D12.Get()),
            Transition(state.rawVisUavD3D12.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        state.list->ResourceBarrier(2, midBarriers);

        state.list->SetPipelineState(state.filterPso.Get());
        state.list->SetComputeRootDescriptorTable(2, gpuFilteredUav);
        state.list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);

        // 2E. Copy filtered visibility to shared texture and restore resource states
        D3D12_RESOURCE_BARRIER preCopy[2] = {
            Transition(state.filteredVisUavD3D12.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
            Transition(state.visSharedD3D12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
        };
        state.list->ResourceBarrier(2, preCopy);

        state.list->CopyResource(state.visSharedD3D12.Get(), state.filteredVisUavD3D12.Get());

        D3D12_RESOURCE_BARRIER postCopy[4] = {
            Transition(state.posSharedD3D12.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
            Transition(state.rawVisUavD3D12.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            Transition(state.filteredVisUavD3D12.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            Transition(state.visSharedD3D12.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON),
        };
        state.list->ResourceBarrier(4, postCopy);

        Require(state.list->Close(), "Close command list");
        ID3D12CommandList *lists[] = {state.list.Get()};
        state.queue->ExecuteCommandLists(1, lists);

        const UINT64 d3d12DoneValue = ++state.fenceValue;
        Require(state.queue->Signal(state.sharedFenceD3D12.Get(), d3d12DoneValue), "D3D12 Queue::Signal");
        slot.fenceValue = d3d12DoneValue;
        state.lastD3D12Submitted = d3d12DoneValue;
        state.nextSlot = (state.nextSlot + 1) % kFrameSlots;
        Require(ctx4->Wait(state.sharedFenceD3D11.Get(), d3d12DoneValue), "D3D11 Context::Wait");

        state.lastTraceSucceeded = true;
        SetLastError("");
        return state.visSharedSrv.Get();
    } catch (const std::exception &e) {
        state.failedSubmission = true;
        SetLastError(e.what());
        return nullptr;
    }
}

} // namespace Filmmaker::Environment
