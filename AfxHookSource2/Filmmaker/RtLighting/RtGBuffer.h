#pragma once
#ifndef AFX_RT_GBUFFER_H
#define AFX_RT_GBUFFER_H

// ============================================================================
// DX11 Raw Unlit PBR G-Buffer & 1x SHARED_NTHANDLE Export Subsystem
// (Filmmaker::RtLighting::RtGBuffer)
//
// Owns:
//   - Single-variant visible-first async derivation queue + persistent disk
//     cache (%APPDATA%\HLAE\source_mvm\cache\gbuffer_dxbc\)
//   - Frame-0 pre-compiled fallback G-Buffer PS (zero cold-compile blackout)
//   - MSAA-matched DX11 raster MRT scratch targets (o1..o4)
//   - Cached IndependentBlendEnable blend states for alpha-blended decals
//     (RT4 R32_UINT BlendEnable=FALSE, WriteMask=0)
//   - 1x SHARED_NTHANDLE (RTV|SRV) resolved G-Buffer + MotionVectors + Depth
//     textures written directly by GBufferResolvePS & StaticVelocityPS
//   - DynamicVelocityPass (curr+prev SO + viewmodel streams, linear-Z guard)
// ============================================================================

#include "RtLightingAbi.h"
#include "RtGBufferMath.h"

#include <d3d11_1.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace Filmmaker::RtLighting {

// Shared 1x G-Buffer surfaces exported from D3D11 to DX12 at Sync A (#44/#49).
// Every texture is 1x single-sample RTV|SRV with D3D11_RESOURCE_MISC_SHARED_NTHANDLE
// when supported by the adapter (and non-shared fallback on WARP for unit tests).
struct RtGBufferSharedHandles {
    uint32_t width  = 0u;
    uint32_t height = 0u;
    bool     sharedNtHandlesValid = false;

    HANDLE viewZ              = nullptr; // R32_FLOAT
    HANDLE normalRoughness    = nullptr; // R16G16B16A16_FLOAT
    HANDLE diffuseAO          = nullptr; // R8G8B8A8_TYPELESS (RTV/SRV: _UNORM_SRGB)
    HANDLE specularF0Metallic = nullptr; // R8G8B8A8_UNORM
    HANDLE emissive           = nullptr; // R16G16B16A16_FLOAT (linear HDR emissive / Eevee+Hybrid native direct+spec)
    HANDLE matMetaNg          = nullptr; // R32_UINT
    HANDLE rawDepth           = nullptr; // R32_FLOAT
    HANDLE motionVectors      = nullptr; // R16G16_FLOAT

    ID3D11ShaderResourceView* viewZSrv              = nullptr;
    ID3D11ShaderResourceView* normalRoughnessSrv    = nullptr;
    ID3D11ShaderResourceView* diffuseAOSrv          = nullptr;
    ID3D11ShaderResourceView* specularF0MetallicSrv = nullptr;
    ID3D11ShaderResourceView* emissiveSrv           = nullptr;
    ID3D11ShaderResourceView* matMetaNgSrv          = nullptr;
    ID3D11ShaderResourceView* rawDepthSrv           = nullptr;
    ID3D11ShaderResourceView* motionVectorsSrv      = nullptr;
};

// The resolved surfaces a D3D11 pass may write between ResolveAndExport and the first ray: normal and
// roughness, colour and ambient occlusion, reflectance and metalness, glow.
struct RtGBufferSurfaces {
    ID3D11RenderTargetView*   rtv[4]{};
    ID3D11ShaderResourceView* srv[4]{};
    ID3D11ShaderResourceView* matMetaNg = nullptr;
    ID3D11ShaderResourceView* rawDepth  = nullptr;
};

struct RtGBufferDrawDesc {
    const char* vsDebugName     = nullptr;
    uint32_t    matClassHint    = RT_MAT_CLASS_DEFAULT;
    uint32_t    extraFlags      = 0u;
    bool        isViewmodel     = false;
    bool        isSkybox3D      = false;
    bool        isDecal         = false;
    bool        decalWritesNorm = false;
    bool        decalWritesSpec = false;
    bool        keepNativeReflections = false; // painted window: its cube maps are the picture
};

struct RtGBufferDynamicStream {
    ID3D11Buffer* currVertices = nullptr; // 12 B/vert, world or eye-relative for the viewmodel
    ID3D11Buffer* prevVertices = nullptr; // In the previous frame's axes
    uint32_t      vertexCount  = 0u;
    bool          isViewmodel  = false;
};

struct RtGBufferStats {
    uint64_t totalDraws         = 0;
    uint64_t nativePatchedDraws = 0;
    uint64_t fallbackDraws      = 0;
    uint64_t skippedDraws       = 0;
    uint64_t cacheHits          = 0;
    uint64_t cacheMisses        = 0;
    uint64_t derivedCount       = 0;
    uint64_t deriveFailed       = 0;
    uint64_t lowMemoryRetries   = 0;
    uint32_t pendingQueue       = 0;

    float CoveragePct() const {
        const uint64_t denom = nativePatchedDraws + fallbackDraws;
        return denom ? (100.0f * float(nativePatchedDraws) / float(denom)) : 100.0f;
    }
};

class RtGBuffer {
public:
    RtGBuffer();
    ~RtGBuffer();

    RtGBuffer(const RtGBuffer&) = delete;
    RtGBuffer& operator=(const RtGBuffer&) = delete;

    // Device lifecycle (render thread only; safe across resize / device reset).
    bool Initialize(ID3D11Device* device, const std::filesystem::path& cacheDirOverride = {});
    void Shutdown();

    // Idle eviction (call once per Present when inactive; evicts targets after 120 idle frames).
    void PollIdleEvict(bool activeThisFrame);

    // Resize / MSAA match check (allocates MSAA raster scratch + 1x SHARED_NTHANDLE targets).
    bool EnsureTargets(uint32_t width, uint32_t height, uint32_t msaaCount = 1u, uint32_t msaaQuality = 0u);

    // Shader hook entry points:
    //   NotePixelShader: called from CreatePixelShader detour (synchronous <0.05ms ABI scan +
    //                    disk cache lookup + async derivation queue).
    //   PrioritizePixelShader: called on-draw when a visible PS is still queued.
    void NotePixelShader(ID3D11PixelShader* ps, const void* dxbc, size_t bytes);
    void PrioritizePixelShader(ID3D11PixelShader* ps);

    // Wait until all queued background derivations drain (useful for deterministic tests / shutdown).
    void WaitForPendingDerivations();

    // Returns true if the replacement G-Buffer PS is ready for `ps` (and fills infoOut).
    bool LookupDerivedPixelShader(
        ID3D11PixelShader* ps,
        Microsoft::WRL::ComPtr<ID3D11PixelShader>& outDerived,
        NativeGBufferInfo* infoOut = nullptr) const;

    // Frame begin: clears raster MRT scratch o1..o4, resets per-frame draw counters,
    // and sets the v5 wavefront-uniform native lighting keep-mask (RT_GBUF_KEEP_* in cb{meta}[0].z).
    // Default = RT_GBUF_KEEP_NONE (0u, Full RT Emissive-only o0).
    void BeginFrame(ID3D11DeviceContext* ctx, uint32_t nativeKeepMask = RT_GBUF_KEEP_NONE);
    void SetNativeKeepMask(uint32_t nativeKeepMask);
    uint32_t NativeKeepMask() const;

    // Per-draw MRT binding around an opaque/cutout/decal/viewmodel CS2 draw call.
    // Preserves CS2's RTV0 (which receives pure linear emissive) + DSV, binds o1..o4,
    // swaps in derived NativeGBufferProgram PS (or Frame-0 FallbackMinimal PS),
    // updates cb{metaCbSlot}, and applies cached IndependentBlendEnable on decals.
    struct DrawScopeState {
        bool active = false;
        ID3D11PixelShader*      savedPs = nullptr;
        ID3D11Buffer*           savedMetaCb = nullptr;
        UINT                    savedMetaCbFirst = 0u;
        UINT                    savedMetaCbNum = 0u;
        uint32_t                metaCbSlot = 10u;
        ID3D11BlendState*       savedBlend = nullptr;
        FLOAT                   savedBlendFactor[4]{};
        UINT                    savedSampleMask = 0xFFFFFFFFu;
        bool                    blendModified = false;
        ID3D11RenderTargetView* savedRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        ID3D11DepthStencilView* savedDsv = nullptr;
    };

    bool BeginDraw(ID3D11DeviceContext* ctx, const RtGBufferDrawDesc& desc, DrawScopeState& state);
    void EndDraw(ID3D11DeviceContext* ctx, DrawScopeState& state);

    // Sync A resolve + motion vector generation (post-opaque+viewmodel, pre-MBOIT/glass/UI):
    //   1. GBufferResolvePS -> writes directly to 1x SHARED_NTHANDLE RTV|SRV targets
    //   2. StaticVelocityPS -> analytic world / viewmodel / sky MV -> shared R16G16_FLOAT
    //   3. DynamicVelocityPass -> overwrites dynamic actor & viewmodel pixels with linear-Z guard
    bool ResolveAndExport(
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* sceneEmissiveTex,
        ID3D11Texture2D* sceneDepthTex,
        const RtLightingFrameParams& frame,
        bool nativePostCompressedHdr,
        uint32_t usedDepthWidth = 0u,
        uint32_t usedDepthHeight = 0u,
        const std::vector<RtGBufferDynamicStream>& dynamicStreams = {},
        const RtFloat4x4* prevVmInvViewProj = nullptr);

    // Accessors for DX12 interop & diagnostics.
    RtGBufferSharedHandles GetSharedHandles() const;
    // The resolved surfaces, open for a pass that changes them before the first ray.
    RtGBufferSurfaces GetSurfaces() const;
    RtGBufferStats GetStats() const;

    // Raster MRT RTVs exposed for unit tests / integration harness.
    ID3D11RenderTargetView* GetRasterRtv(uint32_t slot1To4) const;

    // Default persistent disk cache directory: %APPDATA%\HLAE\source_mvm\cache\gbuffer_dxbc
    static std::filesystem::path DefaultCacheDirectory();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_GBUFFER_H
