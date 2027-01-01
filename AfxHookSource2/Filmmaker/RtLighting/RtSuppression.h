#pragma once
#ifndef AFX_RT_SUPPRESSION_H
#define AFX_RT_SUPPRESSION_H

// ============================================================================
// Complete Native Lighting Suppression Runtime (Layer 0, Layer 1/2, Frontmost
// GlassGBuffer Capture, and Stage A-F Frame Boundary Orchestrator).
//
// Threading contract:
//   - Layer 0 functions (`SetLayer0Takeover`, `RunLayer0MainThreadFrame`,
//     `OnLayer0LevelInit`) run on the CS2 main/engine thread.
//   - Render-thread functions (`NotePixelShaderCreated`, `NoteBufferMutation`,
//     `BeginFrame`, `DrawSuppressionScope`, `OnBeforeMaybeDrawSmoke`,
//     `OnPixelShaderBound`, `OnBeforeUi`, `EndPresent`, `OnResize`, `Shutdown`)
//     run on the D3D11 immediate-context render thread.
// ============================================================================

#include "RtSuppressionMath.h"

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>

#include <cstddef>
#include <cstdint>

namespace Filmmaker::RtLighting {

// ----------------------------------------------------------------------------
// Layer 0: Engine-Side Suppression (Main Thread)
// ----------------------------------------------------------------------------
struct Layer0Status {
    bool takeoverActive = false;
    bool fogSuppressed = false;
    bool frostSuppressed = false;
    int  gradientFogCount = 0;
    int  cubemapFogCount = 0;
    int  fakeEmissiveCount = 0;
};

// Enables/disables Layer 0 native lighting takeover (selective per-feature config):
//   - LightFx (sun / scene lights), BakedShadowFx, DynamicShadowFx, SunFx + CloudFx
//   - C_GradientFog & C_EnvCubemapFog entity suppression via runtime schema lookup
//   - Fake daytime baked-emissive material suppression via SceneSystem_FindMaterialParam
//   - Native character/weapon frost suppression (r_csgo_frost_force + cooperative Hook_FrostPack)
// Restores EVERY snapshotted cvar/entity/material cleanly when features or `enabled` turn off.
void SetLayer0Takeover(const RtSuppressionConfig& config);
void SetLayer0Takeover(bool enabled, bool suppressFrost = true, bool hideClouds = true);

// Main-thread per-frame refresh: catches late-spawned fog entities and fake-emissive materials
// while active, and guarantees clean per-feature restore when toggling Eevee/Hybrid/Full/Off.
void RunLayer0MainThreadFrame(const RtSuppressionConfig& config);
void RunLayer0MainThreadFrame(bool active, bool suppressFrost = true, bool hideClouds = true);

// Level change / map unload: discards entity & material pointers without touching freed memory,
// while releasing cvar/hook ownership cleanly.
void OnLayer0LevelInit();

bool IsLayer0TakeoverActive();
Layer0Status GetLayer0Status();

// ----------------------------------------------------------------------------
// Layer 1/2: Synchronous Shader Classification & CB Mutation Tracking
// ----------------------------------------------------------------------------

// Called inside `New_CreatePixelShader` (synchronous Frame-0 ABI tagging, zero D3DReflect stall).
void NotePixelShaderCreated(ID3D11PixelShader* ps, const void* bytecode, size_t bytes);

// Reads the synchronously tagged ABI info from `ps` private data.
bool GetPixelShaderAbi(ID3D11PixelShader* ps, SuppressionAbiInfo& outInfo);

// Optional VS debug-name cache helper (can also lazy-read WKPDID_D3DDebugObjectName at draw time).
void NoteVertexShaderCreated(ID3D11VertexShader* vs, const char* debugName);

// Called from `New_Map` (writable), `New_UpdateSubresource`, `UpdateSubresource1`,
// `CopyResource`, and `CopySubresourceRegion` to invalidate cached sub-range CB clones.
void NoteBufferMutation(ID3D11Resource* resource);
void NoteBufferDestroyed(ID3D11Resource* resource);

// ----------------------------------------------------------------------------
// Stage A-F Frame Boundary State Machine (Render Thread)
// ----------------------------------------------------------------------------

// Arm per-frame selective suppression state and ensure device-scoped immutable null resources exist.
void BeginFrame(ID3D11Device* device, ID3D11DeviceContext* ctx, const RtSuppressionConfig& config,
                uint32_t renderWidth, uint32_t renderHeight, bool reversedDepth);
void BeginFrame(ID3D11Device* device, ID3D11DeviceContext* ctx, bool enabled,
                uint32_t renderWidth, uint32_t renderHeight, bool reversedDepth);

// True when CS2's active post_process.vfx_ps / opaque lit shaders use reversible
// D_COLORBUFFER_TONEMAPSPACE HDR compression (`c / (1 + max(c))`).
bool IsNativePostCompressedHdr();

const RtSuppressionConfig& GetActiveSuppressionConfig();

// Triggered at `CAfxRenderCallbackBeforeMaybeDrawSmoke`: flushes PixelStateLayer and
// transitions Stage B -> Stage C (Sync A boundary). Returns true if Sync A should dispatch.
// CS2 finished its opaque world: blended draws from here on belong to its see-through layer.
void MarkTranslucentsBegan();
bool OnBeforeMaybeDrawSmoke(ID3D11DeviceContext* ctx);

// Transitions Stage C -> Stage D (Translucents: glass, water, smoke, particles) and clears
// frontmost GlassGBuffer targets for Stage D capture.
void MarkSyncAComplete(ID3D11DeviceContext* ctx);

// Triggered from `New_PSSetShader`: updates `g_WorldTonemappedThisPresent` and Stage E/F latches.
// Returns true on the first `post_process.vfx_ps` bind of the frame (caller runs Sync B + blit).
bool OnPixelShaderBound(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps);

// Transitions Stage E -> Stage F after Sync B blit replaces `post_process.vfx_ps`.
void MarkSyncBComplete();

// Triggered at `BeforeUi`: flushes PixelStateLayer and latches `g_BeforeUiFiredThisPresent`.
void OnBeforeUi(ID3D11DeviceContext* ctx);

// Triggered at Present: flushes PixelStateLayer, clears transient per-frame state.
void EndPresent(ID3D11DeviceContext* ctx);

const FrameBoundaryState& GetBoundaryState();

// Guardrail #1: Resize recreates resolution-dependent GlassGBuffer only; keeps device singletons.
void OnResize(uint32_t newWidth, uint32_t newHeight);

// Guardrail #5: Releases all D3D11 GPU resources and shared handles on device teardown/disable.
void Shutdown();

// ----------------------------------------------------------------------------
// Hardware Z-Tested Frontmost GlassGBuffer Views (Render Thread / DX12 Interop)
// ----------------------------------------------------------------------------
struct GlassGBufferViews {
    // Non-shared R32_TYPELESS depth target (D3D11 forbids BIND_DEPTH_STENCIL + SHARED_NTHANDLE).
    ID3D11Texture2D*          depthTex = nullptr;
    ID3D11DepthStencilView*   depthDsv = nullptr;
    ID3D11ShaderResourceView* depthSrv = nullptr;

    // Separate 1x R32_FLOAT SHARED_NTHANDLE texture populated via PublishGlassDepthForSyncB().
    ID3D11Texture2D*          depthSharedTex = nullptr;

    ID3D11Texture2D*          tintOpacityTex = nullptr;  // o0 (kGlassRtvSlotTintOpacity)
    ID3D11RenderTargetView*   tintOpacityRtv = nullptr;
    ID3D11ShaderResourceView* tintOpacitySrv = nullptr;

    ID3D11Texture2D*          normalRoughTex = nullptr;  // o1 (kGlassRtvSlotNormalRough)
    ID3D11RenderTargetView*   normalRoughRtv = nullptr;
    ID3D11ShaderResourceView* normalRoughSrv = nullptr;

    ID3D11Texture2D*          motionTex = nullptr;       // o2 (kGlassRtvSlotMotion)
    ID3D11RenderTargetView*   motionRtv = nullptr;
    ID3D11ShaderResourceView* motionSrv = nullptr;

    // 1x D3D11_RESOURCE_MISC_SHARED_NTHANDLE handles for DX12 `RtGlassPass.hlsl`
    HANDLE sharedDepthHandle = nullptr;        // from depthSharedTex (1x R32_FLOAT)
    HANDLE sharedTintOpacityHandle = nullptr;  // from tintOpacityTex (1x RGBA16F)
    HANDLE sharedNormalRoughHandle = nullptr;  // from normalRoughTex (1x RGBA16F)
    HANDLE sharedMotionHandle = nullptr;       // from motionTex      (1x RG16F)

    uint32_t width = 0u;
    uint32_t height = 0u;
    bool     reversedDepth = true;
    bool     hasGlassDrawsThisFrame = false;
};

// Optional 3-MRT pixel shader override supplied by RtGBuffer for glass draws
// (o0 = tintOpacity, o1 = normalRough, o2 = motion). When nullptr, DrawSuppressionScope
// binds ONLY 1 RTV (glassTintOpacityRtv) + glassDepthDsv (#324 Fix 1) so multi-RT MBOIT
// csgo_glass.vfx_ps never corrupts normalRough (o1) or motion (o2) while preserving
// exact discard-carved glassDepth.
void SetGlassCapturePixelShader(ID3D11PixelShader* glassCapturePs);

// Clears GlassGBuffer color targets to zero and GlassDepth to polarity-aware farthest depth
// (`reversed ? 0.0f : 1.0f`). On MSAA or D24_UNORM_S8_UINT frames, callers MUST pass
// RtGBuffer's resolved 1x R32_FLOAT depth as `opaqueDepthSeed` so behind-wall glass is
// hardware Early-Z culled (D3D11 CopyResource copies R32_FLOAT -> R32_TYPELESS cleanly).
bool ClearGlassGBuffer(ID3D11DeviceContext* ctx, ID3D11Texture2D* opaqueDepthSeed = nullptr);

// Copies non-shared `glassDepthTex` (R32_TYPELESS) -> `glassDepthSharedTex` (1x R32_FLOAT
// SHARED_NTHANDLE) immediately before Sync B so DX12 `RtGlassPass.hlsl` reads fresh GlassDepth.
bool PublishGlassDepthForSyncB(ID3D11DeviceContext* ctx);

const GlassGBufferViews& GetGlassGBufferViews();

// ----------------------------------------------------------------------------
// RAII Per-Draw Suppression & Glass Redirect Scope (Render Thread)
// ----------------------------------------------------------------------------
class DrawSuppressionScope {
public:
    DrawSuppressionScope(ID3D11DeviceContext* ctx, bool enabled);
    ~DrawSuppressionScope();

    DrawSuppressionScope(const DrawSuppressionScope&) = delete;
    DrawSuppressionScope& operator=(const DrawSuppressionScope&) = delete;

    bool Active() const { return m_active; }
    bool ShouldSkipDraw() const { return m_result.skipNativeDraw; }
    DrawRoute Route() const { return m_result.route; }
    const DrawClassificationResult& Classification() const { return m_result; }

private:
    struct Impl;
    static Impl* AcquireScratch();
    ID3D11DeviceContext* m_ctx = nullptr;
    bool m_active = false;
    DrawClassificationResult m_result{};
    Impl* m_impl = nullptr;
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_SUPPRESSION_H
