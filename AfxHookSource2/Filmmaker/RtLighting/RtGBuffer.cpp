#define NOMINMAX
#include "RtGBuffer.h"
#include "RtGBufferShaders.h"

#include "../Environment/EnvironmentDepthRead.h"
#include "../Environment/EnvironmentNativeMaterialMath.h"
#include "../Environment/EnvironmentNativePostMath.h"
#include "../Environment/EnvironmentShaderCompiler.h"
#include "../Environment/OwnedInterface.h"
#include "../Render/RenderPrivateTextureScope.h"

#include <dxgi1_2.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace Filmmaker::RtLighting {

using Microsoft::WRL::ComPtr;

namespace {

// COM private-data GUIDs attached to CS2's ID3D11PixelShader instances (immune to raw-pointer ABA).
constexpr GUID kRtGBufferAbiInfoTag = {0x9b44e1a2, 0x3f8c, 0x4d17, {0x82, 0x19, 0x5c, 0x71, 0xa8, 0x03, 0x6e, 0x24}};
constexpr GUID kRtGBufferShaderTag  = {0x4a7e82c1, 0x6d05, 0x4b93, {0xa1, 0x22, 0x7e, 0x4f, 0x19, 0xd4, 0x80, 0x5b}};
constexpr GUID kRtGBufferMetaTag    = {0x1e63f09d, 0x8b21, 0x49c5, {0x94, 0x07, 0x3b, 0xc2, 0x6a, 0x55, 0x11, 0xe8}};
constexpr GUID kRtGBufferWantedTag      = {0x7c12a840, 0x51e9, 0x42a8, {0xb0, 0x3d, 0x66, 0x91, 0xf2, 0x0c, 0x47, 0xd3}};
constexpr GUID kRtGBufferFailedTag      = {0xd3059b77, 0x2a14, 0x4e66, {0x88, 0x41, 0x9c, 0x0a, 0x73, 0x1b, 0x5e, 0xf9}};
constexpr GUID kRtGBufferEligibilityTag = {0x51a9c3e4, 0x7d20, 0x48f1, {0x96, 0x52, 0x2a, 0x8e, 0x40, 0x1f, 0xb7, 0x6c}};

constexpr uint32_t kIdleEvictFrames = 120u;

// Thread-local recursion guard so our own CreatePixelShader calls are never re-queued.
inline thread_local bool g_creatingOwnGBufferShader = false;
struct ScopedCreatingGBufferShader {
    bool prev;
    ScopedCreatingGBufferShader() : prev(g_creatingOwnGBufferShader) { g_creatingOwnGBufferShader = true; }
    ~ScopedCreatingGBufferShader() { g_creatingOwnGBufferShader = prev; }
};

struct alignas(16) ResolveCbData {
    RtFloat4x4 invViewProj;
    RtFloat4x4 vmInvViewProj;
    RtFloat4   cameraPosAndFlags;
    RtFloat4   cameraForwardAndPad;
    RtFloat4   depthParams;
    RtUint4    dimsAndSubrect;
};

struct alignas(16) StaticVelCbData {
    RtFloat4x4 invViewProj;
    RtFloat4x4 prevViewProj;
    RtFloat4x4 vmInvViewProj;
    RtFloat4x4 prevVmViewProj;
    RtFloat4   cameraPosAndPad;
    RtFloat4   depthParams;
    RtFloat4   jitterAndFlags;
    RtFloat4   mvScaleAndFlags;
};

struct SavedCbWindow {
    ID3D11Buffer* buf   = nullptr;
    UINT          first = 0u;
    UINT          num   = 0u;
};

bool IsRgbSceneColorFormat(DXGI_FORMAT fmt) {
    // Reject CS2's 1-channel/2-channel auxiliary passes (e.g. viewmodel SSAO/normal pass binding
    // csgo_weapon.vfx_ps / csgo_character.vfx_ps onto DXGI_FORMAT_R16G16_TYPELESS [fmt33] or
    // DXGI_FORMAT_R32_TYPELESS [fmt39] at full resolution on 1x MSAA frames).
    switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32_TYPELESS:
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return true;
    default:
        return false;
    }
}

void SavePsCbWindow(ID3D11DeviceContext* ctx, UINT slot, SavedCbWindow& out) {
    out = {};
    ComPtr<ID3D11DeviceContext1> ctx1;
    if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) {
        ctx1->PSGetConstantBuffers1(slot, 1u, &out.buf, &out.first, &out.num);
        return;
    }
    ctx->PSGetConstantBuffers(slot, 1u, &out.buf);
}

void RestorePsCbWindow(ID3D11DeviceContext* ctx, UINT slot, const SavedCbWindow& in) {
    ComPtr<ID3D11DeviceContext1> ctx1;
    // D3D11.1 PSSetConstantBuffers1 rejects non-16-aligned FirstConstant/NumConstants (Error 3146020);
    // fall back to classic PSSetConstantBuffers whenever alignment isn't satisfied.
    if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1))) && in.buf &&
        (in.first != 0u || in.num != 0u) && ((in.first & 15u) == 0u) && ((in.num & 15u) == 0u)) {
        ctx1->PSSetConstantBuffers1(slot, 1u, &in.buf, &in.first, &in.num);
        return;
    }
    ctx->PSSetConstantBuffers(slot, 1u, &in.buf);
}

void SaveVsCbWindow(ID3D11DeviceContext* ctx, UINT slot, SavedCbWindow& out) {
    out = {};
    ComPtr<ID3D11DeviceContext1> ctx1;
    if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) {
        ctx1->VSGetConstantBuffers1(slot, 1u, &out.buf, &out.first, &out.num);
        return;
    }
    ctx->VSGetConstantBuffers(slot, 1u, &out.buf);
}

void RestoreVsCbWindow(ID3D11DeviceContext* ctx, UINT slot, const SavedCbWindow& in) {
    ComPtr<ID3D11DeviceContext1> ctx1;
    if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1))) && in.buf &&
        (in.first != 0u || in.num != 0u) && ((in.first & 15u) == 0u) && ((in.num & 15u) == 0u)) {
        ctx1->VSSetConstantBuffers1(slot, 1u, &in.buf, &in.first, &in.num);
        return;
    }
    ctx->VSSetConstantBuffers(slot, 1u, &in.buf);
}

struct alignas(16) DynamicVelCbData {
    RtFloat4x4 currViewProj;
    RtFloat4x4 prevViewProj;
    RtFloat4   cameraPosAndVmFlag;
    RtFloat4   cameraForwardAndScale;
    RtFloat4   jitterAndScale;
};

struct SharedTextureSlot {
    ComPtr<ID3D11Texture2D>          tex;
    ComPtr<ID3D11RenderTargetView>   rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    HANDLE                           sharedHandle = nullptr;

    void Reset() {
        if (sharedHandle) {
            ::CloseHandle(sharedHandle);
            sharedHandle = nullptr;
        }
        srv.Reset();
        rtv.Reset();
        tex.Reset();
    }
    ~SharedTextureSlot() { Reset(); }
};

struct RasterTextureSlot {
    ComPtr<ID3D11Texture2D>          tex;
    ComPtr<ID3D11RenderTargetView>   rtv;
    ComPtr<ID3D11ShaderResourceView> srv;

    void Reset() {
        srv.Reset();
        rtv.Reset();
        tex.Reset();
    }
};

enum class RtDecalBlendMode : uint8_t {
    Opaque = 0,         // RT0 BlendEnable == FALSE
    AlphaOrPremul,      // SRC_ALPHA/INV_SRC_ALPHA or premultiplied ONE/INV_SRC_ALPHA -> un-premultiplied SRC_ALPHA/INV_SRC_ALPHA on RT1..3
    Multiplicative,     // DEST_COLOR/ZERO, ZERO/SRC_COLOR, DEST_COLOR/SRC_COLOR, DEST_COLOR/INV_SRC_ALPHA -> mirror RT0 RGB blend onto RT1 only!
    SkipNonSurface      // Additive (glow/flare), subtractive, dual-source, or exotic -> skip MRT attachment (leave RT0 intact)
};

RtDecalBlendMode ClassifyDecalBlend(const D3D11_RENDER_TARGET_BLEND_DESC& rt0) {
    if (!rt0.BlendEnable) return RtDecalBlendMode::Opaque;
    if (rt0.BlendOp != D3D11_BLEND_OP_ADD) return RtDecalBlendMode::SkipNonSurface;

    // Standard alpha blend OR premultiplied alpha blend:
    // Note: CS2 premultiplies lit o0.rgb by o0.a, NOT our unlit captured DiffuseColor o1.rgb,
    // so both modes blend un-premultiplied o1.rgb with SRC_ALPHA / INV_SRC_ALPHA!
    if ((rt0.SrcBlend == D3D11_BLEND_SRC_ALPHA || rt0.SrcBlend == D3D11_BLEND_ONE) &&
        rt0.DestBlend == D3D11_BLEND_INV_SRC_ALPHA) {
        return RtDecalBlendMode::AlphaOrPremul;
    }

    // Multiplicative / modulate grime & corner-wear overlays: mirror RT0 RGB blend onto RT1
    // (WriteMask = RGB so underlying AO in RT1.a stays intact; RT2/RT3/RT4 WriteMask = 0).
    if ((rt0.SrcBlend == D3D11_BLEND_DEST_COLOR &&
         (rt0.DestBlend == D3D11_BLEND_ZERO || rt0.DestBlend == D3D11_BLEND_SRC_COLOR ||
          rt0.DestBlend == D3D11_BLEND_INV_SRC_ALPHA)) ||
        (rt0.SrcBlend == D3D11_BLEND_ZERO && rt0.DestBlend == D3D11_BLEND_SRC_COLOR)) {
        return RtDecalBlendMode::Multiplicative;
    }

    // Additive (ONE/ONE, SRC_ALPHA/ONE, ONE/INV_SRC_COLOR) or exotic modes: emissive-only, skip MRT!
    return RtDecalBlendMode::SkipNonSurface;
}

struct DecalBlendKey {
    D3D11_BLEND    srcBlend      = D3D11_BLEND_ONE;
    D3D11_BLEND    destBlend     = D3D11_BLEND_ZERO;
    D3D11_BLEND_OP blendOp       = D3D11_BLEND_OP_ADD;
    D3D11_BLEND    srcAlpha      = D3D11_BLEND_ONE;
    D3D11_BLEND    destAlpha     = D3D11_BLEND_ZERO;
    D3D11_BLEND_OP alphaOp       = D3D11_BLEND_OP_ADD;
    uint8_t        rt0WriteMask  = D3D11_COLOR_WRITE_ENABLE_ALL;
    uint8_t        alphaToCov    = 0;
    uint8_t        writesNorm    = 0;
    uint8_t        writesSpec    = 0;

    bool operator==(const DecalBlendKey& o) const {
        return std::memcmp(this, &o, sizeof(*this)) == 0;
    }
};

struct DecalBlendKeyHash {
    size_t operator()(const DecalBlendKey& k) const {
        return static_cast<size_t>(GBufferFnv1a64(&k, sizeof(k)));
    }
};

bool CompileHlsl(
    const char* source,
    const char* name,
    const char* entry,
    const char* profile,
    const D3D_SHADER_MACRO* macros,
    ComPtr<ID3DBlob>& outBlob)
{
    ComPtr<ID3DBlob> err;
    const HRESULT hr = Environment::CompileEnvironmentShader(
        source, std::strlen(source), name, macros, entry, profile,
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
        outBlob.ReleaseAndGetAddressOf(), err.ReleaseAndGetAddressOf());
    return SUCCEEDED(hr) && outBlob;
}

bool WaitForCommitHeadroom(const std::atomic<bool>& stopping) {
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (!::GlobalMemoryStatusEx(&mem)) return true;
    unsigned waited = 0;
    while (!stopping.load(std::memory_order_acquire) &&
           mem.ullAvailPageFile < 512ull * 1024ull * 1024ull &&
           waited < 20u) {
        ::Sleep(250);
        ++waited;
        if (!::GlobalMemoryStatusEx(&mem)) return true;
    }
    if (stopping.load(std::memory_order_acquire)) return false;
    return mem.ullAvailPageFile >= 256ull * 1024ull * 1024ull;
}

uint32_t ClassifyMaterialFromVsName(const char* vsName, bool isViewmodel, bool isDecal, uint32_t& extraFlagsOut) {
    if (!vsName || !vsName[0]) return RT_MAT_CLASS_DEFAULT;
    if (std::strstr(vsName, "csgo_weapon")) {
        extraFlagsOut |= RT_GBUF_FLAG_WEAPON_F0_02;
        if (isViewmodel) extraFlagsOut |= RT_GBUF_FLAG_VIEWMODEL;
        else extraFlagsOut |= RT_GBUF_FLAG_DYNAMIC_ACTOR;
        return RT_MAT_CLASS_WEAPON_METAL;
    }
    if (std::strstr(vsName, "csgo_character")) {
        extraFlagsOut |= RT_GBUF_FLAG_DYNAMIC_ACTOR | RT_GBUF_FLAG_SKINNED;
        if (isViewmodel) extraFlagsOut |= RT_GBUF_FLAG_VIEWMODEL;
        // CS2 agents are predominantly cloth/armor/gear; stamping the entire character as
        // RT_MAT_CLASS_SKIN flattened fabric folds via skin wrap-lighting and disabled fabric
        // rain darkening (#189). Use RT_MAT_CLASS_SKIN only for explicit skin/head/hand draws.
        if (std::strstr(vsName, "skin") || std::strstr(vsName, "head") ||
            std::strstr(vsName, "face") || std::strstr(vsName, "hand") || std::strstr(vsName, "arm")) {
            return RT_MAT_CLASS_SKIN;
        }
        return RT_MAT_CLASS_CLOTH_FABRIC;
    }
    if (std::strstr(vsName, "csgo_foliage")) {
        extraFlagsOut |= RT_GBUF_FLAG_FOLIAGE;
        return RT_MAT_CLASS_FOLIAGE_LEAF;
    }
    if (std::strstr(vsName, "csgo_glass")) {
        extraFlagsOut |= RT_GBUF_FLAG_GLASS_PROXY;
        return RT_MAT_CLASS_GLASS;
    }
    if (std::strstr(vsName, "csgo_water")) {
        extraFlagsOut |= RT_GBUF_FLAG_WATER;
        return RT_MAT_CLASS_WATER;
    }
    if (isDecal || std::strstr(vsName, "csgo_projected_decals") || std::strstr(vsName, "csgo_static_overlay")) {
        return RT_MAT_CLASS_DEFAULT;
    }
    return RT_MAT_CLASS_DEFAULT;
}

} // namespace

struct RtGBuffer::Impl {
    ComPtr<ID3D11Device> device;
    std::filesystem::path cacheDir;

    // Pre-compiled internal shaders & fixed pipeline states.
    ComPtr<ID3D11VertexShader>      fullscreenVs;
    ComPtr<ID3D11PixelShader>       fallbackMinimalPs;
    ComPtr<ID3D11PixelShader>       resolvePs1x;
    ComPtr<ID3D11PixelShader>       resolvePsMsaa;
    ComPtr<ID3D11PixelShader>       staticVelPs;
    ComPtr<ID3D11VertexShader>      dynamicVelVs;
    ComPtr<ID3D11PixelShader>       dynamicVelPs;
    ComPtr<ID3D11InputLayout>       dynamicVelLayout;

    ComPtr<ID3D11Buffer>            metaCb;
    ComPtr<ID3D11Buffer>            resolveCb;
    ComPtr<ID3D11Buffer>            staticVelCb;
    ComPtr<ID3D11Buffer>            dynamicVelCb;

    ComPtr<ID3D11RasterizerState>   rsFullscreen;
    ComPtr<ID3D11RasterizerState>   rsDynVelForward;
    ComPtr<ID3D11RasterizerState>   rsDynVelReverse;
    ComPtr<ID3D11DepthStencilState> dsDisabled;
    ComPtr<ID3D11DepthStencilState> dsDynVelForward;
    ComPtr<ID3D11DepthStencilState> dsDynVelReverse;
    ComPtr<ID3D11BlendState>        bsOpaque;

    std::unordered_map<DecalBlendKey, ComPtr<ID3D11BlendState>, DecalBlendKeyHash> decalBlends;

    // MSAA-matched raster scratch MRTs (o1..o4).
    uint32_t width       = 0u;
    uint32_t height      = 0u;
    uint32_t msaaCount   = 1u;
    uint32_t msaaQuality = 0u;
    RasterTextureSlot rasterDiffuseAo;      // o1: R8G8B8A8_TYPELESS (RTV/SRV _UNORM_SRGB)
    RasterTextureSlot rasterNormalRough;    // o2: R16G16B16A16_FLOAT
    RasterTextureSlot rasterSpecF0Metal;    // o3: R8G8B8A8_UNORM
    RasterTextureSlot rasterMatMeta;        // o4: R32_UINT

    // 1x SHARED_NTHANDLE (RTV|SRV) resolved outputs exported to DX12.
    bool sharedNtHandlesValid = false;
    SharedTextureSlot outViewZ;             // R32_FLOAT
    SharedTextureSlot outNormalRough;       // R16G16B16A16_FLOAT
    SharedTextureSlot outDiffuseAo;         // R8G8B8A8_TYPELESS (RTV/SRV _UNORM_SRGB)
    SharedTextureSlot outSpecF0Metal;       // R8G8B8A8_UNORM
    SharedTextureSlot outEmissive;          // R16G16B16A16_FLOAT
    SharedTextureSlot outMatMetaNg;         // R32_UINT
    SharedTextureSlot outRawDepth;          // R32_FLOAT
    SharedTextureSlot outMotionVectors;     // R16G16_FLOAT

    Environment::DepthReadTarget depthReader;
    ComPtr<ID3D11Texture2D>          emissiveCopyTex;
    ComPtr<ID3D11ShaderResourceView> emissiveCopySrv;
    D3D11_TEXTURE2D_DESC             emissiveCopyDesc{};

    uint32_t nativeKeepMask        = RT_GBUF_KEEP_NONE;
    uint32_t lastMetaUploaded      = 0xFFFFFFFFu;
    uint32_t lastDecalFlagUploaded = 0xFFFFFFFFu;
    uint32_t lastKeepMaskUploaded  = 0xFFFFFFFFu;
    uint32_t idleFrames            = 0u;

    // Async visible-first derivation worker pool.
    struct DeriveJob {
        ComPtr<ID3D11PixelShader> ps;
        std::vector<uint8_t>      code;
        uint64_t                  programHash = 0;
    };
    std::mutex              queueMutex;
    std::condition_variable queueWake;
    std::condition_variable queueIdle;
    std::deque<DeriveJob>   jobs;
    std::vector<std::thread> workers;
    std::atomic<bool>       stopping{false};
    uint32_t                activeWorkers = 0u;

    // Diagnostics.
    std::atomic<uint64_t> totalDraws{0};
    std::atomic<uint64_t> nativePatchedDraws{0};
    std::atomic<uint64_t> fallbackDraws{0};
    std::atomic<uint64_t> skippedDraws{0};
    std::atomic<uint64_t> cacheHits{0};
    std::atomic<uint64_t> cacheMisses{0};
    std::atomic<uint64_t> derivedCount{0};
    std::atomic<uint64_t> deriveFailed{0};
    std::atomic<uint64_t> lowMemoryRetries{0};

    void ReleaseRasterTargets() {
        rasterDiffuseAo.Reset();
        rasterNormalRough.Reset();
        rasterSpecF0Metal.Reset();
        rasterMatMeta.Reset();
    }

    bool RecreateRasterTargets(uint32_t newMsaaCount, uint32_t newMsaaQuality) {
        ReleaseRasterTargets();
        msaaCount   = (std::max)(1u, newMsaaCount);
        msaaQuality = newMsaaQuality;
        const bool okRaster =
            CreateRasterSlot(rasterDiffuseAo,   DXGI_FORMAT_R8G8B8A8_TYPELESS,  DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) &&
            CreateRasterSlot(rasterNormalRough, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT) &&
            CreateRasterSlot(rasterSpecF0Metal, DXGI_FORMAT_R8G8B8A8_UNORM,     DXGI_FORMAT_R8G8B8A8_UNORM) &&
            CreateRasterSlot(rasterMatMeta,     DXGI_FORMAT_R32_UINT,           DXGI_FORMAT_R32_UINT);
        if (!okRaster) {
            ReleaseRasterTargets();
            return false;
        }
        return true;
    }

    void ClearRasterTargets(ID3D11DeviceContext* ctx) {
        if (!ctx || !rasterDiffuseAo.rtv) return;
        const float clearDiffAo[4]   = {0.0f, 0.0f, 0.0f, 1.0f};
        const float clearNormR[4]    = {0.0f, 0.0f, 1.0f, 1.0f};
        const float clearSpecM[4]    = {0.0f, 0.0f, 0.0f, 0.0f};
        const float clearMetaZero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        ctx->ClearRenderTargetView(rasterDiffuseAo.rtv.Get(),   clearDiffAo);
        ctx->ClearRenderTargetView(rasterNormalRough.rtv.Get(), clearNormR);
        ctx->ClearRenderTargetView(rasterSpecF0Metal.rtv.Get(), clearSpecM);
        ctx->ClearRenderTargetView(rasterMatMeta.rtv.Get(),     clearMetaZero);
    }

    void ReleaseTargets() {
        ReleaseRasterTargets();

        outViewZ.Reset();
        outNormalRough.Reset();
        outDiffuseAo.Reset();
        outSpecF0Metal.Reset();
        outEmissive.Reset();
        outMatMetaNg.Reset();
        outRawDepth.Reset();
        outMotionVectors.Reset();

        emissiveCopySrv.Reset();
        emissiveCopyTex.Reset();
        emissiveCopyDesc = {};
        sharedNtHandlesValid = false;
        width = height = 0u;
    }

    bool TryLoadCache(uint64_t programHash, NativeGBufferInfo& infoOut, std::vector<uint8_t>& dxbcOut) {
        if (cacheDir.empty()) return false;
        const auto path = cacheDir / GBufferCacheFilename(programHash, kGBufferPatcherVersion);
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f.is_open()) return false;
        const auto sz = f.tellg();
        if (sz <= 0 || sz > 16ll * 1024ll * 1024ll) return false;
        std::vector<uint8_t> blob(static_cast<size_t>(sz));
        f.seekg(0, std::ios::beg);
        if (!f.read(reinterpret_cast<char*>(blob.data()), sz)) return false;
        return DeserializeGBufferCacheBlob(blob.data(), blob.size(), programHash, infoOut, dxbcOut);
    }

    void SaveCacheAtomic(const NativeGBufferInfo& info, const std::vector<uint8_t>& dxbc) {
        if (cacheDir.empty()) return;
        std::vector<uint8_t> blob;
        if (!SerializeGBufferCacheBlob(info, dxbc, blob)) return;
        std::error_code ec;
        std::filesystem::create_directories(cacheDir, ec);
        const auto finalPath = cacheDir / GBufferCacheFilename(info.programHash, kGBufferPatcherVersion);
        const auto tmpPath = finalPath.wstring() + L".tmp." + std::to_wstring(::GetCurrentThreadId());
        {
            std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) return;
            out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
            if (!out.good()) return;
        }
        std::filesystem::rename(tmpPath, finalPath, ec);
        if (ec) std::filesystem::remove(tmpPath, ec);
    }

    // Leaves job.ps set and returns false when the PC is short of memory: the caller queues it again,
    // because a material whose shader is dropped here would stay black until CS2 restarts.
    bool ProcessDeriveJob(DeriveJob& job) {
        if (!job.ps || !device || stopping.load(std::memory_order_acquire)) return true;
        if (!WaitForCommitHeadroom(stopping)) return stopping.load(std::memory_order_acquire);
        DeriveShader(job);
        return true;
    }

    void DeriveShader(DeriveJob& job) {

        NativeGBufferInfo info{};
        std::vector<uint8_t> patched;
        bool loadedFromCache = TryLoadCache(job.programHash, info, patched);
        if (loadedFromCache) {
            cacheHits.fetch_add(1, std::memory_order_relaxed);
        } else {
            cacheMisses.fetch_add(1, std::memory_order_relaxed);
            if (!NativeGBufferProgram(job.code.data(), job.code.size(), patched, &info)) {
                const uint32_t failed = 1u;
                job.ps->SetPrivateData(kRtGBufferFailedTag, sizeof(failed), &failed);
                deriveFailed.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            SaveCacheAtomic(info, patched);
        }

        ComPtr<ID3D11PixelShader> derived;
        HRESULT hr = E_FAIL;
        {
            ScopedCreatingGBufferShader guard;
            hr = device->CreatePixelShader(patched.data(), patched.size(), nullptr, &derived);
        }
        if (SUCCEEDED(hr) && derived) {
            job.ps->SetPrivateData(kRtGBufferMetaTag, sizeof(info), &info);
            Filmmaker::SetOwnedInterface(Filmmaker::RawOwner(job.ps), kRtGBufferShaderTag, derived.Get());
            derivedCount.fetch_add(1, std::memory_order_relaxed);
        } else {
            // If a corrupted cache entry failed driver creation, invalidate and retry once.
            if (loadedFromCache) {
                std::error_code ec;
                std::filesystem::remove(cacheDir / GBufferCacheFilename(job.programHash, kGBufferPatcherVersion), ec);
            }
            const uint32_t failed = 1u;
            job.ps->SetPrivateData(kRtGBufferFailedTag, sizeof(failed), &failed);
            deriveFailed.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void WorkerLoop() {
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        for (;;) {
            DeriveJob job;
            {
                std::unique_lock<std::mutex> lock(queueMutex);
                queueWake.wait(lock, [&] { return stopping.load(std::memory_order_acquire) || !jobs.empty(); });
                if (stopping.load(std::memory_order_acquire)) break;
                job = std::move(jobs.front());
                jobs.pop_front();
                ++activeWorkers;
            }
            bool finished = true;
            try {
                finished = ProcessDeriveJob(job);
            } catch (...) {
                deriveFailed.fetch_add(1, std::memory_order_relaxed);
            }
            if (finished) job.ps.Reset();
            else lowMemoryRetries.fetch_add(1, std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lock(queueMutex);
                if (!finished) jobs.push_back(std::move(job));
                if (activeWorkers > 0u) --activeWorkers;
                if (activeWorkers == 0u && jobs.empty()) queueIdle.notify_all();
            }
        }
    }

    void StartWorkersLocked() {
        if (!workers.empty()) return;
        const unsigned count = std::clamp(std::thread::hardware_concurrency() / 4u, 1u, 4u);
        workers.reserve(count);
        for (unsigned i = 0; i < count; ++i) {
            workers.emplace_back([this] { WorkerLoop(); });
        }
    }

    bool CreateRasterSlot(RasterTextureSlot& slot, DXGI_FORMAT texFmt, DXGI_FORMAT viewFmt) {
        slot.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width              = width;
        td.Height             = height;
        td.MipLevels          = 1u;
        td.ArraySize          = 1u;
        td.Format             = texFmt;
        td.SampleDesc.Count   = msaaCount;
        td.SampleDesc.Quality = msaaQuality;
        td.Usage              = D3D11_USAGE_DEFAULT;
        td.BindFlags          = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        RenderPrivateTextureScope privateScope;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &slot.tex))) return false;

        D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
        rtvd.Format        = viewFmt;
        rtvd.ViewDimension = (msaaCount > 1u) ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(device->CreateRenderTargetView(slot.tex.Get(), &rtvd, &slot.rtv))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format        = viewFmt;
        srvd.ViewDimension = (msaaCount > 1u) ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1u;
        if (FAILED(device->CreateShaderResourceView(slot.tex.Get(), &srvd, &slot.srv))) return false;
        return true;
    }

    bool CreateSharedSlot(SharedTextureSlot& slot, DXGI_FORMAT texFmt, DXGI_FORMAT viewFmt, bool tryNtShare) {
        slot.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width              = width;
        td.Height             = height;
        td.MipLevels          = 1u;
        td.ArraySize          = 1u;
        td.Format             = texFmt;
        td.SampleDesc.Count   = 1u;
        td.SampleDesc.Quality = 0u;
        td.Usage              = D3D11_USAGE_DEFAULT;
        td.BindFlags          = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags          = tryNtShare ? (D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE) : 0u;

        RenderPrivateTextureScope privateScope;
        HRESULT hr = device->CreateTexture2D(&td, nullptr, &slot.tex);
        if (FAILED(hr) && tryNtShare) {
            // Graceful non-shared fallback (e.g. WARP software adapter in unit tests).
            td.MiscFlags = 0u;
            hr = device->CreateTexture2D(&td, nullptr, &slot.tex);
            sharedNtHandlesValid = false;
        }
        if (FAILED(hr)) return false;

        D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
        rtvd.Format        = viewFmt;
        rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(device->CreateRenderTargetView(slot.tex.Get(), &rtvd, &slot.rtv))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format              = viewFmt;
        srvd.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1u;
        if (FAILED(device->CreateShaderResourceView(slot.tex.Get(), &srvd, &slot.srv))) return false;

        if (td.MiscFlags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) {
            ComPtr<IDXGIResource1> res1;
            if (SUCCEEDED(slot.tex.As(&res1))) {
                if (FAILED(res1->CreateSharedHandle(
                        nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                        nullptr, &slot.sharedHandle))) {
                    slot.sharedHandle = nullptr;
                    sharedNtHandlesValid = false;
                }
            } else {
                sharedNtHandlesValid = false;
            }
        }
        return true;
    }

    ID3D11ShaderResourceView* EnsureEmissiveSrv(ID3D11DeviceContext* ctx, ID3D11Texture2D* srcTex) {
        if (!srcTex) return nullptr;
        D3D11_TEXTURE2D_DESC sd{};
        srcTex->GetDesc(&sd);
        DXGI_FORMAT viewFmt = sd.Format;
        if (viewFmt == DXGI_FORMAT_R16G16B16A16_TYPELESS) viewFmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
        else if (viewFmt == DXGI_FORMAT_R8G8B8A8_TYPELESS) viewFmt = DXGI_FORMAT_R8G8B8A8_UNORM;

        if (!emissiveCopyTex ||
            emissiveCopyDesc.Width != sd.Width || emissiveCopyDesc.Height != sd.Height ||
            emissiveCopyDesc.Format != sd.Format ||
            emissiveCopyDesc.SampleDesc.Count != sd.SampleDesc.Count ||
            emissiveCopyDesc.SampleDesc.Quality != sd.SampleDesc.Quality) {
            emissiveCopySrv.Reset();
            emissiveCopyTex.Reset();
            D3D11_TEXTURE2D_DESC cd = sd;
            cd.Usage          = D3D11_USAGE_DEFAULT;
            cd.BindFlags      = D3D11_BIND_SHADER_RESOURCE;
            cd.CPUAccessFlags = 0u;
            cd.MiscFlags      = 0u;
            RenderPrivateTextureScope privateScope;
            if (FAILED(device->CreateTexture2D(&cd, nullptr, &emissiveCopyTex))) return nullptr;
            D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
            srvd.Format = viewFmt;
            srvd.ViewDimension = (cd.SampleDesc.Count > 1u)
                ? D3D11_SRV_DIMENSION_TEXTURE2DMS
                : D3D11_SRV_DIMENSION_TEXTURE2D;
            srvd.Texture2D.MipLevels = 1u;
            if (FAILED(device->CreateShaderResourceView(emissiveCopyTex.Get(), &srvd, &emissiveCopySrv))) {
                emissiveCopyTex.Reset();
                return nullptr;
            }
            emissiveCopyDesc = sd;
        }
        ctx->CopyResource(emissiveCopyTex.Get(), srcTex);
        return emissiveCopySrv.Get();
    }

    ID3D11BlendState* GetOrCreateDecalBlend(const D3D11_BLEND_DESC& src, RtDecalBlendMode mode, bool writesNorm, bool writesSpec) {
        const bool isMul = (mode == RtDecalBlendMode::Multiplicative);
        DecalBlendKey key{};
        key.srcBlend     = src.RenderTarget[0].SrcBlend;
        key.destBlend    = src.RenderTarget[0].DestBlend;
        key.blendOp      = src.RenderTarget[0].BlendOp;
        key.srcAlpha     = src.RenderTarget[0].SrcBlendAlpha;
        key.destAlpha    = src.RenderTarget[0].DestBlendAlpha;
        key.alphaOp      = src.RenderTarget[0].BlendOpAlpha;
        key.rt0WriteMask = src.RenderTarget[0].RenderTargetWriteMask;
        key.alphaToCov   = src.AlphaToCoverageEnable ? 1u : 0u;
        key.writesNorm   = (!isMul && writesNorm) ? 1u : 0u;
        key.writesSpec   = (!isMul && writesSpec) ? 1u : 0u;

        auto it = decalBlends.find(key);
        if (it != decalBlends.end()) return it->second.Get();

        D3D11_BLEND_DESC bd{};
        bd.AlphaToCoverageEnable  = src.AlphaToCoverageEnable;
        bd.IndependentBlendEnable = TRUE;

        // RT0 (Emissive): preserve CS2's exact blend state.
        bd.RenderTarget[0] = src.RenderTarget[0];

        // RT1 (DiffuseColor_AO, _UNORM_SRGB): RGB-only (underlying AO in .a preserved!).
        //   - Alpha / Premultiplied: SRC_ALPHA / INV_SRC_ALPHA (o1.rgb is un-premultiplied albedo, o1.a = o0.a).
        //   - Multiplicative grunge/stain: mirror CS2's exact RT0 RGB blend (DEST_COLOR/ZERO, ZERO/SRC_COLOR, etc.)!
        bd.RenderTarget[1].BlendEnable           = TRUE;
        bd.RenderTarget[1].SrcBlend              = isMul ? src.RenderTarget[0].SrcBlend  : D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[1].DestBlend             = isMul ? src.RenderTarget[0].DestBlend : D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[1].BlendOp               = isMul ? src.RenderTarget[0].BlendOp   : D3D11_BLEND_OP_ADD;
        bd.RenderTarget[1].SrcBlendAlpha         = D3D11_BLEND_ZERO;
        bd.RenderTarget[1].DestBlendAlpha        = D3D11_BLEND_ONE;
        bd.RenderTarget[1].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[1].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;

        // RT2 (Normal_Roughness, unpacked FP16 XYZ): multiplicative stains do NOT overwrite normals;
        // alpha decals blend XYZ normals when writesNorm is true while preserving roughness in .a!
        bd.RenderTarget[2].BlendEnable           = (!isMul && writesNorm) ? TRUE : FALSE;
        bd.RenderTarget[2].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[2].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[2].BlendOp               = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[2].SrcBlendAlpha         = D3D11_BLEND_ZERO;
        bd.RenderTarget[2].DestBlendAlpha        = D3D11_BLEND_ONE;
        bd.RenderTarget[2].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[2].RenderTargetWriteMask = (!isMul && writesNorm)
            ? (D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE)
            : 0u;

        // RT3 (SpecularF0_Metallic): multiplicative stains do NOT overwrite F0/metallic.
        bd.RenderTarget[3].BlendEnable           = (!isMul && writesSpec) ? TRUE : FALSE;
        bd.RenderTarget[3].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[3].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[3].BlendOp               = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[3].SrcBlendAlpha         = D3D11_BLEND_ZERO;
        bd.RenderTarget[3].DestBlendAlpha        = D3D11_BLEND_ONE;
        bd.RenderTarget[3].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[3].RenderTargetWriteMask = (!isMul && writesSpec)
            ? (D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE)
            : 0u;

        // RT4 (MatMeta_Ng, R32_UINT): D3D11 FORBIDS blending on UINT RTVs -> BlendEnable=FALSE, WriteMask=0
        // (preserves underlying surface N_g and material flags!).
        bd.RenderTarget[4].BlendEnable           = FALSE;
        bd.RenderTarget[4].RenderTargetWriteMask = 0u;

        ComPtr<ID3D11BlendState> bs;
        if (FAILED(device->CreateBlendState(&bd, &bs))) return nullptr;
        decalBlends.emplace(key, bs);
        return bs.Get();
    }
};

RtGBuffer::RtGBuffer() : m_impl(std::make_unique<Impl>()) {}

RtGBuffer::~RtGBuffer() {
    Shutdown();
}

std::filesystem::path RtGBuffer::DefaultCacheDirectory() {
    wchar_t appData[32768]{};
    const DWORD len = ::GetEnvironmentVariableW(L"APPDATA", appData, 32768);
    if (!len || len >= 32768) return {};
    return std::filesystem::path(appData) / L"HLAE" / L"source_mvm" / L"cache" / L"gbuffer_dxbc";
}

bool RtGBuffer::Initialize(ID3D11Device* device, const std::filesystem::path& cacheDirOverride) {
    Shutdown();
    if (!device) return false;
    m_impl->device = device;
    m_impl->cacheDir = cacheDirOverride.empty() ? DefaultCacheDirectory() : cacheDirOverride;
    m_impl->stopping.store(false, std::memory_order_release);

    ScopedCreatingGBufferShader guard;

    ComPtr<ID3DBlob> blob;
    if (!CompileHlsl(GBufferShaders::kFullscreenTriangleVsHlsl, "RtGBufferFullscreenVS", "main", "vs_5_0", nullptr, blob) ||
        FAILED(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &m_impl->fullscreenVs))) {
        Shutdown(); return false;
    }
    if (!CompileHlsl(GBufferShaders::kFallbackGBufferPsHlsl, "RtGBufferFallbackPS", "main", "ps_5_0", nullptr, blob) ||
        FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &m_impl->fallbackMinimalPs))) {
        Shutdown(); return false;
    }

    const D3D_SHADER_MACRO msaaOff[] = {{"RT_MSAA_ENABLED", "0"}, {nullptr, nullptr}};
    const D3D_SHADER_MACRO msaaOn[]  = {{"RT_MSAA_ENABLED", "1"}, {nullptr, nullptr}};
    if (!CompileHlsl(GBufferShaders::kGBufferResolvePsHlsl, "RtGBufferResolvePS_1x", "main", "ps_5_0", msaaOff, blob) ||
        FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &m_impl->resolvePs1x))) {
        Shutdown(); return false;
    }
    if (!CompileHlsl(GBufferShaders::kGBufferResolvePsHlsl, "RtGBufferResolvePS_Msaa", "main", "ps_5_0", msaaOn, blob) ||
        FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &m_impl->resolvePsMsaa))) {
        Shutdown(); return false;
    }
    if (!CompileHlsl(GBufferShaders::kStaticVelocityPsHlsl, "RtGBufferStaticVelPS", "main", "ps_5_0", nullptr, blob) ||
        FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &m_impl->staticVelPs))) {
        Shutdown(); return false;
    }
    if (!CompileHlsl(GBufferShaders::kDynamicVelocityVsHlsl, "RtGBufferDynVelVS", "main", "vs_5_0", nullptr, blob) ||
        FAILED(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &m_impl->dynamicVelVs))) {
        Shutdown(); return false;
    }
    const D3D11_INPUT_ELEMENT_DESC dynElems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"POSITION", 1, DXGI_FORMAT_R32G32B32_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device->CreateInputLayout(dynElems, 2u, blob->GetBufferPointer(), blob->GetBufferSize(), &m_impl->dynamicVelLayout))) {
        Shutdown(); return false;
    }
    if (!CompileHlsl(GBufferShaders::kDynamicVelocityPsHlsl, "RtGBufferDynVelPS", "main", "ps_5_0", nullptr, blob) ||
        FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &m_impl->dynamicVelPs))) {
        Shutdown(); return false;
    }

    auto makeCb = [&](UINT bytes, ComPtr<ID3D11Buffer>& out) -> bool {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth      = (bytes + 15u) & ~15u;
        bd.Usage          = D3D11_USAGE_DEFAULT;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(device->CreateBuffer(&bd, nullptr, &out));
    };
    if (!makeCb(16u, m_impl->metaCb) ||
        !makeCb(sizeof(ResolveCbData), m_impl->resolveCb) ||
        !makeCb(sizeof(StaticVelCbData), m_impl->staticVelCb) ||
        !makeCb(sizeof(DynamicVelCbData), m_impl->dynamicVelCb)) {
        Shutdown(); return false;
    }

    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode        = D3D11_FILL_SOLID;
    rsd.CullMode        = D3D11_CULL_NONE;
    rsd.DepthClipEnable = TRUE;
    if (FAILED(device->CreateRasterizerState(&rsd, &m_impl->rsFullscreen))) { Shutdown(); return false; }

    // DynamicVelocityPass uses D3D11_CULL_BACK so back-facing actor triangles within the
    // 1.5 HU linear-Z epsilon cannot overwrite front-face motion vectors.
    rsd.CullMode             = D3D11_CULL_BACK;
    rsd.DepthBias            = DynamicVelocityDepthBias(false);
    rsd.SlopeScaledDepthBias = DynamicVelocitySlopeBias(false);
    if (FAILED(device->CreateRasterizerState(&rsd, &m_impl->rsDynVelForward))) { Shutdown(); return false; }

    rsd.DepthBias            = DynamicVelocityDepthBias(true);
    rsd.SlopeScaledDepthBias = DynamicVelocitySlopeBias(true);
    if (FAILED(device->CreateRasterizerState(&rsd, &m_impl->rsDynVelReverse))) { Shutdown(); return false; }

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable    = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc      = D3D11_COMPARISON_ALWAYS;
    if (FAILED(device->CreateDepthStencilState(&dsd, &m_impl->dsDisabled))) { Shutdown(); return false; }

    dsd.DepthEnable    = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc      = D3D11_COMPARISON_LESS_EQUAL;
    if (FAILED(device->CreateDepthStencilState(&dsd, &m_impl->dsDynVelForward))) { Shutdown(); return false; }

    dsd.DepthFunc      = D3D11_COMPARISON_GREATER_EQUAL;
    if (FAILED(device->CreateDepthStencilState(&dsd, &m_impl->dsDynVelReverse))) { Shutdown(); return false; }

    D3D11_BLEND_DESC bsd{};
    bsd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device->CreateBlendState(&bsd, &m_impl->bsOpaque))) { Shutdown(); return false; }

    return true;
}

void RtGBuffer::Shutdown() {
    if (!m_impl) return;
    {
        std::lock_guard<std::mutex> lock(m_impl->queueMutex);
        m_impl->stopping.store(true, std::memory_order_release);
        m_impl->jobs.clear();
    }
    m_impl->queueWake.notify_all();
    for (auto& t : m_impl->workers) {
        if (t.joinable()) t.join();
    }
    m_impl->workers.clear();
    m_impl->ReleaseTargets();
    m_impl->decalBlends.clear();

    m_impl->bsOpaque.Reset();
    m_impl->dsDynVelReverse.Reset();
    m_impl->dsDynVelForward.Reset();
    m_impl->dsDisabled.Reset();
    m_impl->rsDynVelReverse.Reset();
    m_impl->rsDynVelForward.Reset();
    m_impl->rsFullscreen.Reset();
    m_impl->dynamicVelCb.Reset();
    m_impl->staticVelCb.Reset();
    m_impl->resolveCb.Reset();
    m_impl->metaCb.Reset();
    m_impl->dynamicVelPs.Reset();
    m_impl->dynamicVelLayout.Reset();
    m_impl->dynamicVelVs.Reset();
    m_impl->staticVelPs.Reset();
    m_impl->resolvePsMsaa.Reset();
    m_impl->resolvePs1x.Reset();
    m_impl->fallbackMinimalPs.Reset();
    m_impl->fullscreenVs.Reset();
    m_impl->device.Reset();
    m_impl->nativeKeepMask = RT_GBUF_KEEP_NONE;
    m_impl->lastMetaUploaded = 0xFFFFFFFFu;
    m_impl->lastDecalFlagUploaded = 0xFFFFFFFFu;
    m_impl->lastKeepMaskUploaded = 0xFFFFFFFFu;
}

void RtGBuffer::PollIdleEvict(bool activeThisFrame) {
    if (activeThisFrame) {
        m_impl->idleFrames = 0u;
        return;
    }
    if (m_impl->idleFrames < kIdleEvictFrames) ++m_impl->idleFrames;
    if (m_impl->idleFrames >= kIdleEvictFrames && m_impl->width != 0u) {
        m_impl->ReleaseTargets();
    }
}

bool RtGBuffer::EnsureTargets(uint32_t width, uint32_t height, uint32_t msaaCount, uint32_t msaaQuality) {
    if (!m_impl->device || !width || !height) return false;
    msaaCount = (std::max)(1u, msaaCount);
    if (m_impl->width == width && m_impl->height == height && m_impl->outViewZ.rtv) {
        if (m_impl->msaaCount == msaaCount && m_impl->msaaQuality == msaaQuality &&
            m_impl->rasterDiffuseAo.rtv) {
            return true;
        }
        // Only MSAA changed at the same (width, height): preserve all 8 1x SHARED_NTHANDLE
        // outputs untouched so DX12 never sees a shared handle freed or replaced mid-flight!
        return m_impl->RecreateRasterTargets(msaaCount, msaaQuality);
    }

    m_impl->ReleaseTargets();
    m_impl->width       = width;
    m_impl->height      = height;
    m_impl->msaaCount   = msaaCount;
    m_impl->msaaQuality = msaaQuality;
    m_impl->sharedNtHandlesValid = true;

    const bool okRaster = m_impl->RecreateRasterTargets(msaaCount, msaaQuality);

    const bool okShared =
        m_impl->CreateSharedSlot(m_impl->outViewZ,          DXGI_FORMAT_R32_FLOAT,               DXGI_FORMAT_R32_FLOAT,         true) &&
        m_impl->CreateSharedSlot(m_impl->outNormalRough,    DXGI_FORMAT_R16G16B16A16_FLOAT,      DXGI_FORMAT_R16G16B16A16_FLOAT,true) &&
        m_impl->CreateSharedSlot(m_impl->outDiffuseAo,      DXGI_FORMAT_R8G8B8A8_TYPELESS,       DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,true) &&
        m_impl->CreateSharedSlot(m_impl->outSpecF0Metal,    DXGI_FORMAT_R8G8B8A8_UNORM,          DXGI_FORMAT_R8G8B8A8_UNORM,    true) &&
        m_impl->CreateSharedSlot(m_impl->outEmissive,       DXGI_FORMAT_R16G16B16A16_FLOAT,      DXGI_FORMAT_R16G16B16A16_FLOAT,true) &&
        m_impl->CreateSharedSlot(m_impl->outMatMetaNg,      DXGI_FORMAT_R32_UINT,                DXGI_FORMAT_R32_UINT,          true) &&
        m_impl->CreateSharedSlot(m_impl->outRawDepth,       DXGI_FORMAT_R32_FLOAT,               DXGI_FORMAT_R32_FLOAT,         true) &&
        m_impl->CreateSharedSlot(m_impl->outMotionVectors,  DXGI_FORMAT_R16G16_FLOAT,            DXGI_FORMAT_R16G16_FLOAT,      true);

    if (!okRaster || !okShared) {
        m_impl->ReleaseTargets();
        return false;
    }
    return true;
}

void RtGBuffer::NotePixelShader(ID3D11PixelShader* ps, const void* dxbc, size_t bytes) {
    if (!ps || !dxbc || bytes < 32u || g_creatingOwnGBufferShader ||
        !m_impl->device || m_impl->stopping.load(std::memory_order_acquire)) {
        return;
    }

    // Synchronous fast (<0.05 ms) ABI + discard/oMask/oDepth scan so Frame-0 BeginDraw
    // never substitutes fallbackMinimalPs onto non-lit utility or discard shaders!
    PixelShaderGBufferEligibility elig{};
    ScanPixelShaderGBufferEligibility(dxbc, bytes, elig);
    ps->SetPrivateData(kRtGBufferEligibilityTag, sizeof(elig), &elig);

    Environment::NativeSunAbiInfo abi{};
    const bool sunAbi = Environment::HasNativeSunMaterialAbi(dxbc, bytes, &abi);
    ps->SetPrivateData(kRtGBufferAbiInfoTag, sizeof(abi), &abi);

    if (!elig.isLitMaterial && !sunAbi && !abi.lightSlot && !abi.lightmapArrayMask && !abi.probeSlot) {
        return; // Non-lit utility/UI/effect shader; never queued and never given fallbackMinimalPs.
    }

    Impl::DeriveJob job;
    job.ps          = ps;
    job.programHash = abi.programHash ? abi.programHash : elig.programHash;
    job.code.assign(static_cast<const uint8_t*>(dxbc), static_cast<const uint8_t*>(dxbc) + bytes);

    {
        std::lock_guard<std::mutex> lock(m_impl->queueMutex);
        if (m_impl->stopping.load(std::memory_order_acquire)) return;
        m_impl->jobs.push_back(std::move(job));
        m_impl->StartWorkersLocked();
    }
    m_impl->queueWake.notify_one();
}

void RtGBuffer::PrioritizePixelShader(ID3D11PixelShader* ps) {
    if (!ps || m_impl->stopping.load(std::memory_order_acquire)) return;
    UINT wanted = 1u, sz = sizeof(wanted);
    if (SUCCEEDED(ps->GetPrivateData(kRtGBufferWantedTag, &sz, &wanted))) return;
    ps->SetPrivateData(kRtGBufferWantedTag, sizeof(wanted), &wanted);

    std::lock_guard<std::mutex> lock(m_impl->queueMutex);
    for (auto it = m_impl->jobs.begin(); it != m_impl->jobs.end(); ++it) {
        if (it->ps.Get() == ps) {
            if (it != m_impl->jobs.begin()) {
                auto moved = std::move(*it);
                m_impl->jobs.erase(it);
                m_impl->jobs.push_front(std::move(moved));
            }
            break;
        }
    }
}

void RtGBuffer::WaitForPendingDerivations() {
    std::unique_lock<std::mutex> lock(m_impl->queueMutex);
    m_impl->queueIdle.wait(lock, [&] { return m_impl->jobs.empty() && m_impl->activeWorkers == 0u; });
}

bool RtGBuffer::LookupDerivedPixelShader(
    ID3D11PixelShader* ps,
    ComPtr<ID3D11PixelShader>& outDerived,
    NativeGBufferInfo* infoOut) const
{
    outDerived.Reset();
    if (!ps) return false;
    UINT bytes = sizeof(ID3D11PixelShader*);
    if (FAILED(Filmmaker::GetOwnedInterface(ps, kRtGBufferShaderTag, &bytes,
                                            reinterpret_cast<void**>(outDerived.GetAddressOf()))) || !outDerived) {
        return false;
    }
    if (infoOut) {
        UINT infoBytes = sizeof(NativeGBufferInfo);
        if (FAILED(ps->GetPrivateData(kRtGBufferMetaTag, &infoBytes, infoOut))) {
            *infoOut = {};
        }
    }
    return true;
}

void RtGBuffer::BeginFrame(ID3D11DeviceContext* ctx, uint32_t nativeKeepMask) {
    m_impl->totalDraws.store(0, std::memory_order_relaxed);
    m_impl->nativePatchedDraws.store(0, std::memory_order_relaxed);
    m_impl->fallbackDraws.store(0, std::memory_order_relaxed);
    m_impl->skippedDraws.store(0, std::memory_order_relaxed);
    m_impl->nativeKeepMask = nativeKeepMask & RT_GBUF_KEEP_ALL_NATIVE;
    m_impl->lastMetaUploaded = 0xFFFFFFFFu;
    m_impl->lastDecalFlagUploaded = 0xFFFFFFFFu;
    m_impl->lastKeepMaskUploaded = 0xFFFFFFFFu;

    m_impl->ClearRasterTargets(ctx);
}

void RtGBuffer::SetNativeKeepMask(uint32_t nativeKeepMask) {
    m_impl->nativeKeepMask = nativeKeepMask & RT_GBUF_KEEP_ALL_NATIVE;
}

uint32_t RtGBuffer::NativeKeepMask() const {
    return m_impl->nativeKeepMask;
}

bool RtGBuffer::BeginDraw(ID3D11DeviceContext* ctx, const RtGBufferDrawDesc& desc, DrawScopeState& state) {
    state = {};
    if (!ctx || !m_impl->device || !m_impl->fallbackMinimalPs) return false;
    m_impl->totalDraws.fetch_add(1, std::memory_order_relaxed);

    // Inspect active RTVs + DSV: only attach G-Buffer MRTs to single-RTV color+depth draws.
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, state.savedRtvs, &state.savedDsv);
    if (!state.savedRtvs[0] || !state.savedDsv || state.savedRtvs[1] != nullptr) {
        EndDraw(ctx, state);
        m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    ComPtr<ID3D11Resource> res0;
    state.savedRtvs[0]->GetResource(&res0);
    ComPtr<ID3D11Texture2D> tex0;
    if (FAILED(res0.As(&tex0))) {
        EndDraw(ctx, state);
        m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    D3D11_TEXTURE2D_DESC td{};
    tex0->GetDesc(&td);
    if (td.ArraySize != 1u || td.MipLevels != 1u || !IsRgbSceneColorFormat(td.Format)) {
        EndDraw(ctx, state);
        m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    // NEVER destroy or reallocate 1x SHARED_NTHANDLE targets mid-frame inside BeginDraw!
    // Auxiliary CS2 draws with mismatched dimensions are cleanly skipped (#167). If only MSAA
    // differs at matching (width, height), skip once any scene draw has written this frame;
    // before the first eligible scene draw we may adapt ONLY the 4 D3D11-only raster MRTs
    // (after PS/blend eligibility succeeds) without touching any SHARED_NTHANDLE texture.
    const bool msaaMismatch =
        (m_impl->width != 0u) &&
        (td.SampleDesc.Count != m_impl->msaaCount || td.SampleDesc.Quality != m_impl->msaaQuality);
    if (m_impl->width != 0u) {
        if (td.Width != m_impl->width || td.Height != m_impl->height) {
            EndDraw(ctx, state);
            m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (msaaMismatch &&
            (m_impl->nativePatchedDraws.load(std::memory_order_relaxed) != 0u ||
             m_impl->fallbackDraws.load(std::memory_order_relaxed) != 0u)) {
            EndDraw(ctx, state);
            m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
    }

    ctx->PSGetShader(&state.savedPs, nullptr, nullptr);
    if (!state.savedPs) {
        EndDraw(ctx, state);
        m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    // Inspect blend state BEFORE choosing fallback:
    //   1. Depth/stencil-only draws (RenderTargetWriteMask == 0 on RT0) never write color G-Buffer.
    //   2. Additive/emissive-only or exotic blend draws (glows/flares/subtractive) never write surface G-Buffer.
    //   3. Alpha/premultiplied/multiplicative decals must never bind fallbackMinimalPs or uncaptured diffuse!
    ctx->OMGetBlendState(&state.savedBlend, state.savedBlendFactor, &state.savedSampleMask);
    D3D11_BLEND_DESC bd{};
    if (state.savedBlend) {
        state.savedBlend->GetDesc(&bd);
        if (bd.RenderTarget[0].RenderTargetWriteMask == 0u) {
            EndDraw(ctx, state);
            m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
    }
    const RtDecalBlendMode blendMode = ClassifyDecalBlend(bd.RenderTarget[0]);
    if (blendMode == RtDecalBlendMode::SkipNonSurface) {
        EndDraw(ctx, state);
        m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const bool isHardwareBlended = (blendMode != RtDecalBlendMode::Opaque);
    const bool isBlendedOrDecal  = isHardwareBlended || desc.isDecal;

    // Look up compiled 1-variant NativeGBufferProgram PS; on miss, NEVER bind fallbackMinimalPs
    // onto non-lit utility shaders, discard shaders (e.g. CS2 first-person body-clip shader
    // discarding the local player's head near the camera!), oMask/oDepth shaders, or decals!
    ComPtr<ID3D11PixelShader> activePs;
    NativeGBufferInfo psInfo{};
    bool usedFallback = false;
    if (LookupDerivedPixelShader(state.savedPs, activePs, &psInfo)) {
        // Never blend a decal whose DiffuseColor wasn't captured (would stamp black over walls/roads!).
        if (isBlendedOrDecal && !psInfo.capturedDiffuse) {
            EndDraw(ctx, state);
            m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        state.metaCbSlot = psInfo.metaCbSlot;
    } else {
        PixelShaderGBufferEligibility elig{};
        UINT eligSize = sizeof(elig);
        const bool hasElig = SUCCEEDED(state.savedPs->GetPrivateData(kRtGBufferEligibilityTag, &eligSize, &elig)) &&
                             eligSize == sizeof(elig) && elig.valid != 0u;
        if (hasElig && elig.isLitMaterial) {
            PrioritizePixelShader(state.savedPs);
        }
        if (!hasElig || !elig.isLitMaterial || elig.hasDiscard || elig.hasOMask || elig.hasODepth || isBlendedOrDecal) {
            EndDraw(ctx, state);
            m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        activePs = m_impl->fallbackMinimalPs;
        state.metaCbSlot = 10u;
        usedFallback = true;
    }

    if (m_impl->width == 0u) {
        if (!EnsureTargets(td.Width, td.Height, td.SampleDesc.Count, td.SampleDesc.Quality)) {
            EndDraw(ctx, state);
            m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        m_impl->ClearRasterTargets(ctx);
    } else if (msaaMismatch) {
        if (!m_impl->RecreateRasterTargets(td.SampleDesc.Count, td.SampleDesc.Quality)) {
            EndDraw(ctx, state);
            m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        m_impl->ClearRasterTargets(ctx);
    }
    if (!m_impl->rasterDiffuseAo.rtv) {
        EndDraw(ctx, state);
        m_impl->skippedDraws.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    if (usedFallback) {
        m_impl->fallbackDraws.fetch_add(1, std::memory_order_relaxed);
    } else {
        m_impl->nativePatchedDraws.fetch_add(1, std::memory_order_relaxed);
    }

    // Build low-16-bit MaterialMeta word for cb{metaCbSlot}[0].x + decalBlendFlag in .y.
    uint32_t dynFlags = desc.extraFlags;
    const uint32_t vsClass = ClassifyMaterialFromVsName(desc.vsDebugName, desc.isViewmodel, desc.isDecal, dynFlags);
    const uint32_t matClass = (desc.matClassHint != RT_MAT_CLASS_DEFAULT) ? desc.matClassHint : vsClass;
    if (desc.isViewmodel) dynFlags |= RT_GBUF_FLAG_VIEWMODEL;
    if (usedFallback)     dynFlags |= RT_GBUF_FLAG_FALLBACK_HEUR | RT_GBUF_FLAG_NO_MATERIAL_AO;
    else {
        if (!psInfo.capturedMatAo)   dynFlags |= RT_GBUF_FLAG_NO_MATERIAL_AO;
        if (!psInfo.capturedDiffuse) dynFlags |= RT_GBUF_FLAG_FALLBACK_HEUR;
    }

    const uint32_t metaLow16  = RtPackGBufferMetaLow16(matClass, dynFlags);
    const uint32_t decalFlag  = isHardwareBlended ? 1u : 0u;
    // The patched shader zeroes cube samples unless this bit is set, so unbinding alone is not enough.
    const uint32_t keepMask   = m_impl->nativeKeepMask |
                                (desc.keepNativeReflections ? RT_GBUF_KEEP_NATIVE_SPEC : 0u);
    if (metaLow16 != m_impl->lastMetaUploaded ||
        decalFlag != m_impl->lastDecalFlagUploaded ||
        keepMask  != m_impl->lastKeepMaskUploaded) {
        const uint32_t row[4] = {metaLow16, decalFlag, keepMask, 0u};
        ctx->UpdateSubresource(m_impl->metaCb.Get(), 0u, nullptr, row, 0u, 0u);
        m_impl->lastMetaUploaded      = metaLow16;
        m_impl->lastDecalFlagUploaded = decalFlag;
        m_impl->lastKeepMaskUploaded  = keepMask;
    }

    SavedCbWindow metaSaved{};
    SavePsCbWindow(ctx, state.metaCbSlot, metaSaved);
    state.savedMetaCb      = metaSaved.buf;
    state.savedMetaCbFirst = metaSaved.first;
    state.savedMetaCbNum   = metaSaved.num;
    ID3D11Buffer* metaCbRaw = m_impl->metaCb.Get();
    ctx->PSSetConstantBuffers(state.metaCbSlot, 1u, &metaCbRaw);
    ctx->PSSetShader(activePs.Get(), nullptr, 0u);

    // Handle hardware-blended decals (alpha, premultiplied, multiplicative) via cached IndependentBlendEnable
    // state (RT4 R32_UINT unblended, RT1..3 RGB-only preserving underlying AO/roughness!).
    if (isHardwareBlended) {
        if (ID3D11BlendState* decalBs = m_impl->GetOrCreateDecalBlend(bd, blendMode, desc.decalWritesNorm, desc.decalWritesSpec)) {
            ctx->OMSetBlendState(decalBs, state.savedBlendFactor, state.savedSampleMask);
            state.blendModified = true;
        }
    }

    // Bind 5 simultaneous MRTs: CS2's RTV0 (Emissive) + our o1..o4 + CS2's DSV!
    ID3D11RenderTargetView* mrt[5] = {
        state.savedRtvs[0],
        m_impl->rasterDiffuseAo.rtv.Get(),
        m_impl->rasterNormalRough.rtv.Get(),
        m_impl->rasterSpecF0Metal.rtv.Get(),
        m_impl->rasterMatMeta.rtv.Get()
    };
    ctx->OMSetRenderTargets(5u, mrt, state.savedDsv);
    state.active = true;
    return true;
}

void RtGBuffer::EndDraw(ID3D11DeviceContext* ctx, DrawScopeState& state) {
    if (ctx && state.active) {
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, state.savedRtvs, state.savedDsv);
        if (state.blendModified) {
            ctx->OMSetBlendState(state.savedBlend, state.savedBlendFactor, state.savedSampleMask);
        }
        const SavedCbWindow metaRestore{state.savedMetaCb, state.savedMetaCbFirst, state.savedMetaCbNum};
        RestorePsCbWindow(ctx, state.metaCbSlot, metaRestore);
        ctx->PSSetShader(state.savedPs, nullptr, 0u);
    }
    if (state.savedPs)      { state.savedPs->Release(); state.savedPs = nullptr; }
    if (state.savedMetaCb)  { state.savedMetaCb->Release(); state.savedMetaCb = nullptr; }
    state.savedMetaCbFirst = 0u;
    state.savedMetaCbNum   = 0u;
    if (state.savedBlend)   { state.savedBlend->Release(); state.savedBlend = nullptr; }
    if (state.savedDsv)     { state.savedDsv->Release(); state.savedDsv = nullptr; }
    for (auto*& rtv : state.savedRtvs) {
        if (rtv) { rtv->Release(); rtv = nullptr; }
    }
    state.active = false;
}

bool RtGBuffer::ResolveAndExport(
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* sceneEmissiveTex,
    ID3D11Texture2D* sceneDepthTex,
    const RtLightingFrameParams& frame,
    bool nativePostCompressedHdr,
    uint32_t usedDepthWidth,
    uint32_t usedDepthHeight,
    const std::vector<RtGBufferDynamicStream>& dynamicStreams,
    const RtFloat4x4* prevVmInvViewProj)
{
    if (!ctx || !m_impl->device || !sceneEmissiveTex || !sceneDepthTex || !m_impl->outViewZ.rtv) {
        return false;
    }
    if (!m_impl->depthReader.Prepare(m_impl->device.Get(), sceneDepthTex)) return false;

    D3D11_TEXTURE2D_DESC depthDesc{};
    sceneDepthTex->GetDesc(&depthDesc);
    D3D11_TEXTURE2D_DESC emissiveDesc{};
    sceneEmissiveTex->GetDesc(&emissiveDesc);
    if ((depthDesc.SampleDesc.Count > 1u) != (emissiveDesc.SampleDesc.Count > 1u)) {
        return false;
    }
    if ((depthDesc.SampleDesc.Count > 1u) != (m_impl->msaaCount > 1u)) {
        if (m_impl->nativePatchedDraws.load(std::memory_order_relaxed) != 0u ||
            m_impl->fallbackDraws.load(std::memory_order_relaxed) != 0u) {
            return false;
        }
        if (!m_impl->RecreateRasterTargets(depthDesc.SampleDesc.Count, depthDesc.SampleDesc.Quality)) {
            return false;
        }
        m_impl->ClearRasterTargets(ctx);
    }
    if (!m_impl->rasterDiffuseAo.srv) return false;
    const uint32_t effW = usedDepthWidth  ? (std::min)(usedDepthWidth,  depthDesc.Width)  : depthDesc.Width;
    const uint32_t effH = usedDepthHeight ? (std::min)(usedDepthHeight, depthDesc.Height) : depthDesc.Height;

    // Copy CS2's RTV0 emissive texture before sampling so we never hazard-alias an active RTV.
    ID3D11ShaderResourceView* emissiveSrv = m_impl->EnsureEmissiveSrv(ctx, sceneEmissiveTex);
    if (!emissiveSrv) return false;

    // Save D3D11 context state cleanly around fullscreen resolve + velocity passes.
    ID3D11RenderTargetView* savedRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ComPtr<ID3D11DepthStencilView> savedDsv;
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, savedRtvs, &savedDsv);

    D3D11_VIEWPORT savedVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT savedVpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ctx->RSGetViewports(&savedVpCount, savedVps);

    ComPtr<ID3D11RasterizerState>   savedRs;   ctx->RSGetState(&savedRs);
    ComPtr<ID3D11DepthStencilState> savedDs;   UINT savedStencilRef = 0; ctx->OMGetDepthStencilState(&savedDs, &savedStencilRef);
    ComPtr<ID3D11BlendState>        savedBs;   FLOAT savedBf[4]{}; UINT savedMask = 0xFFFFFFFFu; ctx->OMGetBlendState(&savedBs, savedBf, &savedMask);
    ComPtr<ID3D11VertexShader>      savedVs;   ctx->VSGetShader(&savedVs, nullptr, nullptr);
    ComPtr<ID3D11PixelShader>       savedPs;   ctx->PSGetShader(&savedPs, nullptr, nullptr);
    ComPtr<ID3D11InputLayout>       savedIl;   ctx->IAGetInputLayout(&savedIl);
    D3D11_PRIMITIVE_TOPOLOGY        savedTopo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    ctx->IAGetPrimitiveTopology(&savedTopo);
    ID3D11ShaderResourceView*       savedSrvs[6]{}; ctx->PSGetShaderResources(0u, 6u, savedSrvs);
    SavedCbWindow                   savedPsCb0{}; SavePsCbWindow(ctx, 0u, savedPsCb0);
    SavedCbWindow                   savedVsCb0{}; SaveVsCbWindow(ctx, 0u, savedVsCb0);
    ID3D11Buffer*                   savedVbs[2]{}; UINT savedVbStrides[2]{}; UINT savedVbOffsets[2]{};
    ctx->IAGetVertexBuffers(0u, 2u, savedVbs, savedVbStrides, savedVbOffsets);

    const bool reversed = frame.depthParams.z > 0.5f;
    // Sanitize depthParams so callers omitting span/vmMaxDepth still get safe defaults.
    const RtFloat4 effDepthParams{
        frame.depthParams.x,
        (frame.depthParams.y > 1e-6f) ? frame.depthParams.y : 1.0f,
        reversed ? 1.0f : 0.0f,
        (frame.depthParams.w > 1e-6f) ? frame.depthParams.w : 0.1f
    };
    // Unlike rigid fallback reprojection, each captured vertex already contains all
    // weapon and camera motion. Project it with the actual axes from its own frame.
    RtFloat4x4 vmViewProj{}, prevVmViewProj{};
    const bool pairedVm = !dynamicStreams.empty() && prevVmInvViewProj &&
        (frame.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) == 0u &&
        InvertMatrix4x4(frame.vmInvViewProj, vmViewProj) &&
        InvertMatrix4x4(*prevVmInvViewProj, prevVmViewProj);
    const D3D11_VIEWPORT fullVp{0.0f, 0.0f, float(m_impl->width), float(m_impl->height), 0.0f, 1.0f};

    // Unbind CS2's DSV via DepthReadScope so direct SRV sampling of sceneDepthTex is hazard-free.
    {
        Environment::DepthReadScope depthScope(ctx, m_impl->depthReader);

        // ---- Pass 1: GBufferResolvePS (writes directly to 7x 1x SHARED_NTHANDLE RTV|SRV targets) ----
        ResolveCbData rcb{};
        rcb.invViewProj   = frame.invViewProj;
        rcb.vmInvViewProj = frame.vmInvViewProj;
        const uint32_t rFlags = (reversed ? 1u : 0u) | (nativePostCompressedHdr ? 2u : 0u);
        float rFlagsFloat = 0.0f;
        std::memcpy(&rFlagsFloat, &rFlags, 4);
        rcb.cameraPosAndFlags   = {frame.cameraPosAndTime.x, frame.cameraPosAndTime.y, frame.cameraPosAndTime.z, rFlagsFloat};
        rcb.cameraForwardAndPad = {frame.cameraForwardAndFov.x, frame.cameraForwardAndFov.y, frame.cameraForwardAndFov.z, 0.0f};
        rcb.depthParams         = effDepthParams;
        rcb.dimsAndSubrect      = {m_impl->width, m_impl->height, effW, effH};
        ctx->UpdateSubresource(m_impl->resolveCb.Get(), 0u, nullptr, &rcb, 0u, 0u);

        ID3D11RenderTargetView* resolveRtvs[7] = {
            m_impl->outViewZ.rtv.Get(),
            m_impl->outNormalRough.rtv.Get(),
            m_impl->outDiffuseAo.rtv.Get(),
            m_impl->outSpecF0Metal.rtv.Get(),
            m_impl->outEmissive.rtv.Get(),
            m_impl->outMatMetaNg.rtv.Get(),
            m_impl->outRawDepth.rtv.Get()
        };
        ctx->OMSetRenderTargets(7u, resolveRtvs, nullptr);
        ctx->RSSetViewports(1u, &fullVp);
        ctx->RSSetState(m_impl->rsFullscreen.Get());
        ctx->OMSetDepthStencilState(m_impl->dsDisabled.Get(), 0u);
        ctx->OMSetBlendState(m_impl->bsOpaque.Get(), nullptr, 0xFFFFFFFFu);

        ID3D11ShaderResourceView* resolveSrvs[6] = {
            emissiveSrv,
            m_impl->rasterDiffuseAo.srv.Get(),
            m_impl->rasterNormalRough.srv.Get(),
            m_impl->rasterSpecF0Metal.srv.Get(),
            m_impl->rasterMatMeta.srv.Get(),
            m_impl->depthReader.View()
        };
        ID3D11Buffer* resolveCbRaw = m_impl->resolveCb.Get();
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(m_impl->fullscreenVs.Get(), nullptr, 0u);
        ctx->PSSetShader((m_impl->msaaCount > 1u) ? m_impl->resolvePsMsaa.Get() : m_impl->resolvePs1x.Get(), nullptr, 0u);
        ctx->PSSetConstantBuffers(0u, 1u, &resolveCbRaw);
        ctx->PSSetShaderResources(0u, 6u, resolveSrvs);
        ctx->Draw(3u, 0u);

        // Unbind SRVs before binding outRawDepth & outMatMetaNg as SRVs in StaticVelocityPS.
        ID3D11ShaderResourceView* nullSrvs[6]{};
        ctx->PSSetShaderResources(0u, 6u, nullSrvs);

        // ---- Pass 2: StaticVelocityPS (writes directly to 1x SHARED_NTHANDLE MotionVectors RTV) ----
        StaticVelCbData svcb{};
        svcb.invViewProj     = frame.invViewProj;
        svcb.prevViewProj    = frame.prevViewProj;
        svcb.vmInvViewProj   = frame.vmInvViewProj;
        svcb.prevVmViewProj  = frame.prevVmViewProj;
        svcb.cameraPosAndPad = {frame.cameraPosAndTime.x, frame.cameraPosAndTime.y, frame.cameraPosAndTime.z, 0.0f};
        svcb.depthParams     = effDepthParams;
        const float invW = 1.0f / float((std::max)(1u, m_impl->width));
        const float invH = 1.0f / float((std::max)(1u, m_impl->height));
        svcb.jitterAndFlags = {
            frame.jitterAndShutter.x * invW, frame.jitterAndShutter.y * invH,
            frame.jitterAndShutter.z * invW, frame.jitterAndShutter.w * invH
        };
        const uint32_t revBit = reversed ? 1u : 0u;
        float revFloat = 0.0f;
        std::memcpy(&revFloat, &revBit, 4);
        svcb.mvScaleAndFlags = {1.0f, 1.0f, revFloat, RtStationaryProjection(frame) ? 1.0f : 0.0f}; // UV-space delta (prevUv - currUv)
        ctx->UpdateSubresource(m_impl->staticVelCb.Get(), 0u, nullptr, &svcb, 0u, 0u);

        ID3D11RenderTargetView* mvRtv = m_impl->outMotionVectors.rtv.Get();
        ctx->OMSetRenderTargets(1u, &mvRtv, nullptr);
        ID3D11Buffer* staticVelCbRaw = m_impl->staticVelCb.Get();
        ID3D11ShaderResourceView* svSrvs[2] = {m_impl->outRawDepth.srv.Get(), m_impl->outMatMetaNg.srv.Get()};
        ctx->PSSetShader(m_impl->staticVelPs.Get(), nullptr, 0u);
        ctx->PSSetConstantBuffers(0u, 1u, &staticVelCbRaw);
        ctx->PSSetShaderResources(0u, 2u, svSrvs);
        ctx->Draw(3u, 0u);
        ctx->PSSetShaderResources(0u, 2u, nullSrvs);

        // ---- Pass 3: DynamicVelocityPass (curr+prev SO actor & viewmodel streams) ----
        if (!dynamicStreams.empty()) {
            ctx->IASetInputLayout(m_impl->dynamicVelLayout.Get());
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(m_impl->dynamicVelVs.Get(), nullptr, 0u);
            ctx->PSSetShader(m_impl->dynamicVelPs.Get(), nullptr, 0u);
            ctx->RSSetState(reversed ? m_impl->rsDynVelReverse.Get() : m_impl->rsDynVelForward.Get());
            // Use linear-Z epsilon guard against outViewZ (always 1x!) so this works identically
            // under 1x and MSAA without needing a separate 1x DSV!
            ctx->OMSetDepthStencilState(m_impl->dsDisabled.Get(), 0u);
            ID3D11ShaderResourceView* dvSrvs[2] = {m_impl->outViewZ.srv.Get(), m_impl->outMatMetaNg.srv.Get()};
            ctx->PSSetShaderResources(0u, 2u, dvSrvs);

            ID3D11Buffer* dynCbRaw = m_impl->dynamicVelCb.Get();
            ctx->VSSetConstantBuffers(0u, 1u, &dynCbRaw);
            ctx->PSSetConstantBuffers(0u, 1u, &dynCbRaw);

            for (const auto& stream : dynamicStreams) {
                if (!stream.currVertices || !stream.prevVertices || stream.vertexCount < 3u) continue;
                if (stream.isViewmodel && !pairedVm) continue;
                DynamicVelCbData dvcb{};
                dvcb.currViewProj = stream.isViewmodel ? vmViewProj : frame.viewProj;
                dvcb.prevViewProj = stream.isViewmodel ? prevVmViewProj : frame.prevViewProj;
                const uint32_t vmBit = stream.isViewmodel ? 1u : 0u;
                float vmBitF = 0.0f;
                std::memcpy(&vmBitF, &vmBit, 4);
                dvcb.cameraPosAndVmFlag = stream.isViewmodel ? RtFloat4{0.f, 0.f, 0.f, vmBitF}
                    : RtFloat4{frame.cameraPosAndTime.x, frame.cameraPosAndTime.y, frame.cameraPosAndTime.z, vmBitF};
                dvcb.cameraForwardAndScale = {frame.cameraForwardAndFov.x, frame.cameraForwardAndFov.y, frame.cameraForwardAndFov.z, 0.0f};
                dvcb.jitterAndScale        = {
                    (frame.jitterAndShutter.x - frame.jitterAndShutter.z) * invW,
                    (frame.jitterAndShutter.y - frame.jitterAndShutter.w) * invH,
                    1.0f, 1.0f
                };
                ctx->UpdateSubresource(m_impl->dynamicVelCb.Get(), 0u, nullptr, &dvcb, 0u, 0u);

                ID3D11Buffer* vbs[2] = {stream.currVertices, stream.prevVertices};
                const UINT strides[2] = {12u, 12u};
                const UINT offsets[2] = {0u, 0u};
                ctx->IASetVertexBuffers(0u, 2u, vbs, strides, offsets);
                ctx->Draw(stream.vertexCount - (stream.vertexCount % 3u), 0u);
            }
            ctx->PSSetShaderResources(0u, 2u, nullSrvs);
        }
    }

    // Restore D3D11 pipeline state cleanly.
    ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, savedRtvs, savedDsv.Get());
    for (auto*& rtv : savedRtvs) { if (rtv) rtv->Release(); }
    if (savedVpCount) ctx->RSSetViewports(savedVpCount, savedVps);
    ctx->RSSetState(savedRs.Get());
    ctx->OMSetDepthStencilState(savedDs.Get(), savedStencilRef);
    ctx->OMSetBlendState(savedBs.Get(), savedBf, savedMask);
    ctx->VSSetShader(savedVs.Get(), nullptr, 0u);
    ctx->PSSetShader(savedPs.Get(), nullptr, 0u);
    ctx->IASetInputLayout(savedIl.Get());
    ctx->IASetPrimitiveTopology(savedTopo);
    ctx->PSSetShaderResources(0u, 6u, savedSrvs);
    for (auto*& srv : savedSrvs) { if (srv) srv->Release(); }
    RestorePsCbWindow(ctx, 0u, savedPsCb0);
    if (savedPsCb0.buf) savedPsCb0.buf->Release();
    RestoreVsCbWindow(ctx, 0u, savedVsCb0);
    if (savedVsCb0.buf) savedVsCb0.buf->Release();
    ctx->IASetVertexBuffers(0u, 2u, savedVbs, savedVbStrides, savedVbOffsets);
    for (auto*& vb : savedVbs) { if (vb) vb->Release(); }

    return true;
}

RtGBufferSharedHandles RtGBuffer::GetSharedHandles() const {
    RtGBufferSharedHandles h{};
    h.width                = m_impl->width;
    h.height               = m_impl->height;
    h.sharedNtHandlesValid = m_impl->sharedNtHandlesValid;
    h.viewZ                = m_impl->outViewZ.sharedHandle;
    h.normalRoughness      = m_impl->outNormalRough.sharedHandle;
    h.diffuseAO            = m_impl->outDiffuseAo.sharedHandle;
    h.specularF0Metallic   = m_impl->outSpecF0Metal.sharedHandle;
    h.emissive             = m_impl->outEmissive.sharedHandle;
    h.matMetaNg            = m_impl->outMatMetaNg.sharedHandle;
    h.rawDepth             = m_impl->outRawDepth.sharedHandle;
    h.motionVectors        = m_impl->outMotionVectors.sharedHandle;

    h.viewZSrv              = m_impl->outViewZ.srv.Get();
    h.normalRoughnessSrv    = m_impl->outNormalRough.srv.Get();
    h.diffuseAOSrv          = m_impl->outDiffuseAo.srv.Get();
    h.specularF0MetallicSrv = m_impl->outSpecF0Metal.srv.Get();
    h.emissiveSrv           = m_impl->outEmissive.srv.Get();
    h.matMetaNgSrv          = m_impl->outMatMetaNg.srv.Get();
    h.rawDepthSrv           = m_impl->outRawDepth.srv.Get();
    h.motionVectorsSrv      = m_impl->outMotionVectors.srv.Get();
    return h;
}

RtGBufferSurfaces RtGBuffer::GetSurfaces() const {
    RtGBufferSurfaces s{};
    const SharedTextureSlot* slots[4] = {
        &m_impl->outNormalRough, &m_impl->outDiffuseAo, &m_impl->outSpecF0Metal, &m_impl->outEmissive};
    for (int i = 0; i < 4; ++i) {
        s.rtv[i] = slots[i]->rtv.Get();
        s.srv[i] = slots[i]->srv.Get();
    }
    s.matMetaNg = m_impl->outMatMetaNg.srv.Get();
    s.rawDepth  = m_impl->outRawDepth.srv.Get();
    return s;
}

RtGBufferStats RtGBuffer::GetStats() const {
    RtGBufferStats s{};
    s.totalDraws         = m_impl->totalDraws.load(std::memory_order_relaxed);
    s.nativePatchedDraws = m_impl->nativePatchedDraws.load(std::memory_order_relaxed);
    s.fallbackDraws      = m_impl->fallbackDraws.load(std::memory_order_relaxed);
    s.skippedDraws       = m_impl->skippedDraws.load(std::memory_order_relaxed);
    s.cacheHits          = m_impl->cacheHits.load(std::memory_order_relaxed);
    s.cacheMisses        = m_impl->cacheMisses.load(std::memory_order_relaxed);
    s.derivedCount       = m_impl->derivedCount.load(std::memory_order_relaxed);
    s.deriveFailed       = m_impl->deriveFailed.load(std::memory_order_relaxed);
    s.lowMemoryRetries   = m_impl->lowMemoryRetries.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(m_impl->queueMutex);
        s.pendingQueue = static_cast<uint32_t>(m_impl->jobs.size()) + m_impl->activeWorkers;
    }
    return s;
}

ID3D11RenderTargetView* RtGBuffer::GetRasterRtv(uint32_t slot1To4) const {
    switch (slot1To4) {
    case 1u: return m_impl->rasterDiffuseAo.rtv.Get();
    case 2u: return m_impl->rasterNormalRough.rtv.Get();
    case 3u: return m_impl->rasterSpecF0Metal.rtv.Get();
    case 4u: return m_impl->rasterMatMeta.rtv.Get();
    default: return nullptr;
    }
}

} // namespace Filmmaker::RtLighting
