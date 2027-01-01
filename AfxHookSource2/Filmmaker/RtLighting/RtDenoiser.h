#pragma once

// ============================================================================
// RtDenoiser.h — Phase-2 Production SVGF / A-Trous Spatiotemporal Denoiser
// (Sun Penumbra SIGMA-Format, Diffuse RTGI, Lobe-Matched Specular Reflections),
// Phase-5 MIT NVIDIA NRD Drop-In Adapter Interface (R10G10B10A2_UNORM), and
// Phase-6 TDR-Safe Chunked Offline Multi-SPP & Linear-HDR Shutter Integrator.
// ============================================================================

#include "RtLightingAbi.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace Filmmaker::RtLighting {

// 48 B constant buffer matching SvgfPassCB (b1) in RtSvgf.hlsl.
struct SvgfPassCB {
    uint32_t stepSize = 1u;
    uint32_t channelMode = 0u; // 0=Diffuse, 1=Specular, 2=Shadow
    uint32_t flags = 0u;       // bit0=resetHistory, bit1=spatialOnly, bit2=hasTranslucency, bit3=glassPass, bit4=hasSpecVirtualMv, bit5=writeSunVisOut, bit6=aoPreApplied, bit7=isLastAtrousIter, bit8=pathTracedDiffuse, bit9=lampHighlights
    uint32_t maxHistoryFrames = 18u;
    float    phiColor = 2.25f;
    float    phiNormal = 24.0f;
    float    phiDepth = 1.0f;
    float    tanSunHalfAngle = 0.00465f;
    float    historyAlphaMin = 0.06f;
    float    virtualMotionBias = 1.0f;
    float    fireflyMaxLuma = 20.0f;
    float    detailPreserve = 0.55f; // [0..1] anti-fuzz detail/crispness weight (0=smooth, 1=ultra-crisp)
};
static_assert(sizeof(SvgfPassCB) == 48, "SvgfPassCB ABI must match HLSL");

// 48 B constant buffer matching OfflineAccumCB (b1) in RtOfflineAccum.hlsl.
struct OfflineAccumCB {
    uint32_t accumSampleStart = 0u;
    uint32_t chunkSpp = 4u;
    uint32_t totalTargetSpp = 32u;
    uint32_t accumFlags = 0u; // bit0=resetAccum, bit1=softFireflyClamp, bit2=pausedProgressiveMode, bit3=varianceNlmResolvePass
    float    fireflyMaxLuma = 20.0f;
    float    shutterWeight = 1.0f;
    uint32_t subFrameIndex = 0u;
    uint32_t subFrameCount = 1u;
    uint32_t shutterFirstActive = 1u;
    uint32_t shutterKernel = 1u; // 0=Box, 1=Tent, 2=Trapezoid
    float    shutterExposure = 0.5f;
    float    reserved = 0.0f;
};
static_assert(sizeof(OfflineAccumCB) == 48, "OfflineAccumCB ABI must match HLSL");

enum class RtDenoiserBackend : uint32_t {
    SvgfBuiltin = 0u, // Owned Phase-2 SM 6.5 SVGF / A-Trous (default Phase 2 & Perf/Low-VRAM preset)
    NrdReblur   = 1u, // Phase-5 MIT NRD SIGMA_SHADOW + ReBLUR_DIFFUSE + ReBLUR_SPECULAR
    NrdRelax    = 2u, // Phase-5 MIT NRD SIGMA_SHADOW + ReLAX_DIFFUSE_SPECULAR (zero-lag dynamic fire/flashes)
    BypassOff   = 3u  // Unbiased offline path tracing (32-64+ spp)
};

enum class RtShutterKernel : uint32_t {
    Box       = 0u,
    Tent      = 1u,
    Trapezoid = 2u
};

// ============================================================================
// Phase 6 Offline Multi-SPP & Physical Shutter Sub-Frame Plan (for RenderSessionDriver)
// ============================================================================
struct RtOfflineShutterPlan {
    int             outputFps = 60;
    double          tickRate = 64.0;
    uint32_t        subFramesPerOutput = 1u; // K_sub (1 = off, 8 or 16 = shutter motion blur)
    uint32_t        sppPerActiveSubFrame = 32u; // e.g. 32 spp @ K_sub=1, or 8 spp x 4 active = 32 eff. spp
    uint32_t        maxSppPerChunk = 4u;        // TDR-safe <= 50 ms per D3D12 command list
    float           shutterAngleDeg = 180.0f;   // 0..360 deg (180 deg -> exposure = 0.5)
    RtShutterKernel kernel = RtShutterKernel::Tent;

    int CaptureFps() const {
        const int k = int((std::max)(subFramesPerOutput, 1u));
        const int out = (std::max)(outputFps, 1);
        return (std::min)(out * k, 1000000);
    }

    double TicksPerSubFrame() const {
        return tickRate / double(CaptureFps());
    }

    double CenterShutterOffsetTicks() const {
        if (subFramesPerOutput <= 1u) return 0.0;
        const double exposure = std::clamp(double(shutterAngleDeg) / 360.0, 0.0, 1.0);
        return -0.5 * exposure * (tickRate / double((std::max)(outputFps, 1)));
    }

    float ComputeShutterWeight(uint32_t subIdx) const {
        if (subFramesPerOutput <= 1u) return 1.0f;
        if (subIdx >= subFramesPerOutput) return 0.0f;
        const float exposure = std::clamp(shutterAngleDeg / 360.0f, 0.0f, 1.0f);
        if (exposure <= 1e-4f) return (subIdx == subFramesPerOutput / 2u) ? 1.0f : 0.0f;

        const float u = (float(subIdx) + 0.5f) / float(subFramesPerOutput);
        const float halfExp = 0.5f * exposure;
        const float dist = std::fabs(u - 0.5f);
        if (dist > halfExp) return 0.0f;

        const float norm = dist / (std::max)(halfExp, 1e-5f); // 0 at center, 1 at shutter edge
        switch (kernel) {
        case RtShutterKernel::Box:
            return 1.0f;
        case RtShutterKernel::Tent:
            return (std::max)(0.0f, 1.0f - norm);
        case RtShutterKernel::Trapezoid:
            // 25% rotary blade open/close ramp, 50% flat plateau
            return (norm <= 0.5f) ? 1.0f : (std::max)(0.0f, 2.0f * (1.0f - norm));
        default:
            return 1.0f;
        }
    }

    bool IsSubFrameActive(uint32_t subIdx) const {
        return ComputeShutterWeight(subIdx) > 0.0f;
    }

    bool IsFirstActiveSubFrame(uint32_t subIdx) const {
        if (!IsSubFrameActive(subIdx)) return false;
        for (uint32_t i = 0u; i < subIdx; ++i)
            if (IsSubFrameActive(i)) return false;
        return true;
    }

    // Suppresses CAfxCapture & RenderHdrCapture emission on sub-frames 0 .. K_sub - 2 (#43 §5).
    bool ShouldSuppressStreamEmission(uint32_t subIdx) const {
        return subFramesPerOutput > 1u && (subIdx + 1u) < subFramesPerOutput;
    }

    bool ShouldEmitOutputFrame(uint32_t subIdx) const {
        return (subIdx + 1u) >= (std::max)(subFramesPerOutput, 1u);
    }

    // Center-shutter sub-frame supplies camera metadata for frames.csv / camera.json / scene.jsonl.
    bool ShouldCaptureCenterMetadata(uint32_t subIdx) const {
        return subIdx == (subFramesPerOutput / 2u);
    }

    uint32_t ChunkCountForActiveSubFrame() const {
        const uint32_t spp = (std::max)(sppPerActiveSubFrame, 1u);
        const uint32_t step = (std::max)(maxSppPerChunk, 1u);
        return (spp + step - 1u) / step;
    }
};

// ============================================================================
// Phase-5 MIT NVIDIA NRD Drop-In Adapter Interface (R10G10B10A2_UNORM)
// ============================================================================
struct RtNrdFrameInputs {
    ID3D12Resource* inViewZ                 = nullptr; // R32_FLOAT linear viewZ
    ID3D12Resource* inBaseNormalRoughness   = nullptr; // R10G10B10A2_UNORM (NRD_FrontEnd_PackNormalAndRoughness)
    ID3D12Resource* inSpecNormalRoughness   = nullptr; // R10G10B10A2_UNORM (lobe-matched clearcoat/base, #33/#49)
    ID3D12Resource* inMotionVectors         = nullptr; // R16G16B16A16_FLOAT (prevUv-currUv, dViewZ, conf)
    ID3D12Resource* inMatMeta               = nullptr; // R32_UINT RT_MatMeta_Ng
    ID3D12Resource* inDomainMask            = nullptr; // R8_UINT rtSpecValidationMask (isViewmodel|isCoatLobe|isGlass|dynHit)

    ID3D12Resource* inSunPenumbra           = nullptr; // R16_FLOAT SIGMA IN_PENUMBRA
    ID3D12Resource* inSunTranslucency       = nullptr; // RGBA8_UNORM optional SIGMA IN_TRANSLUCENCY
    ID3D12Resource* inDiffRadianceHitDist   = nullptr; // RGBA16F demodulated diffuse + normHitDist
    ID3D12Resource* inSpecRadianceHitDist   = nullptr; // RGBA16F demodulated specular + world hit distance
    ID3D12Resource* inSpecVirtualMv         = nullptr; // Optional RG16F/RGBA16F precomputed prevUv-currUv from RtReflections/RtGlassPass

    // Optional re-composite inputs (for SvgfCompositeHdrCS -> unfogged litOpaqueHdr)
    ID3D12Resource* inDiffuseAlbedoAO       = nullptr; // RGBA8_UNORM_SRGB / RGBA16F
    ID3D12Resource* inSpecEnvBrdf           = nullptr; // RGBA16F F_traced
    ID3D12Resource* inDirectLightHdr        = nullptr; // RGBA16F
    ID3D12Resource* inEmissiveHdr           = nullptr; // RGBA16F

    // Outputs
    ID3D12Resource* outSunVis               = nullptr; // R16_FLOAT (Sync A shared sunVisOut)
    ID3D12Resource* outSunTranslucency      = nullptr; // RGBA8_UNORM optional
    ID3D12Resource* outDiffDenoised         = nullptr; // RGBA16F
    ID3D12Resource* outSpecDenoised         = nullptr; // RGBA16F
    ID3D12Resource* outLitOpaqueHdr         = nullptr; // RGBA16F optional composite target

    uint32_t        width = 0u;
    uint32_t        height = 0u;
    uint32_t        passOrdinal = 0u;  // Temporal History Guard: history advances ONLY when passOrdinal==0 && !isExtraPass
    bool            isExtraPass = false;
    bool            resetHistory = false;
    bool            spatialOnly = false;
    bool            hasStainedGlass = false;
    bool            isGlassPass = false;
    bool            aoPreApplied = false; // true when caller pre-applied AO to GI only (combineMode=4, avoids 1/AO crevice halo)
    bool            directLightIsHighlights = false; // inDirectLightHdr is raw lamp highlights, one random lamp per pixel
    bool            pathTracedDiffuse = false; // diffuse input is raw paths: a few very bright samples among dark ones
    float           tanSunHalfAngle = 0.00465f;
};

class IRtNrdAdapter {
public:
    virtual ~IRtNrdAdapter() = default;
    virtual bool Initialize(ID3D12Device5* device, std::string& outError) = 0;
    virtual bool OnResize(uint32_t width, uint32_t height, std::string& outError) = 0;
    virtual bool RecordDenoise(ID3D12GraphicsCommandList4* cmdList,
                               uint32_t frameSlot,
                               RtDenoiserBackend backend,
                               const RtLightingFrameParams& frameParams,
                               const RtNrdFrameInputs& inputs) = 0;
    virtual void ResetHistory() = 0;
    virtual void Shutdown() = 0;
};

struct RtDenoiserBytecodeSpan {
    const void* data = nullptr;
    size_t      size = 0;
};

struct RtDenoiserShaders {
    RtDenoiserBytecodeSpan packNrdNormalRoughnessCs;
    RtDenoiserBytecodeSpan shadowTemporalCs;
    RtDenoiserBytecodeSpan shadowAtrousCs;
    RtDenoiserBytecodeSpan diffuseTemporalCs;
    RtDenoiserBytecodeSpan specularTemporalCs;
    RtDenoiserBytecodeSpan atrousCs;
    RtDenoiserBytecodeSpan compositeHdrCs;
    // Phase 6 offline multi-spp & shutter accumulator shaders (optional if offline unused)
    RtDenoiserBytecodeSpan offlineAccumChunkCs;
    RtDenoiserBytecodeSpan shutterAccumSubframeCs;
    RtDenoiserBytecodeSpan shutterResolveCs;
};

struct RtDenoiserConfig {
    RtDenoiserBackend backend = RtDenoiserBackend::SvgfBuiltin;
    uint32_t          atrousIterations = 3u;     // 3 iterations: step 1, 2, 4 (2 for Perf / Eevee)
    uint32_t          diffuseAtrousIterations = 5u; // bounce light is smooth and noisier, so it reaches step 16
    uint32_t          maxDiffuseHistory = 32u;
    uint32_t          maxSpecularHistory = 12u;
    uint32_t          maxShadowHistory = 24u;      // moving shadows drop their history in the shader
    float             fireflyMaxLuma = 20.0f;
    float             detailPreserve = 0.55f;    // [0..1] Crisp SVGF v2 detail preservation (default 0.55)
    bool              enableCompositePass = true;
};

struct RtDenoiserStats {
    RtDenoiserBackend activeBackend = RtDenoiserBackend::SvgfBuiltin;
    uint32_t          width = 0u;
    uint32_t          height = 0u;
    uint64_t          vramBytesRealtime = 0u;
    uint64_t          vramBytesOffline = 0u;
    uint32_t          progressiveSampleCount = 0u;
    bool              historyValid = false;
};

// Optional caller-owned slice inside RtDxrContext::BindlessHeap() so RtDenoiserSystem
// never swaps ID3D12DescriptorHeap away from the unified Sync A/B bindless heap.
struct RtDenoiserDescriptorSlice {
    ID3D12DescriptorHeap* heap = nullptr;      // e.g. RtDxrContext::BindlessHeap()
    uint32_t              baseIndex = 0u;      // e.g. ctx.AllocateGeneralRange(RequiredDescriptorCount())
    uint32_t              capacity = 0u;       // total descriptors reserved at [baseIndex .. baseIndex+capacity)
    uint32_t              descriptorSize = 0u; // optional (queried from device if 0)
};

class RtDenoiserSystem {
public:
    static constexpr uint32_t kIdleEvictFrames          = 120u;
    static constexpr uint32_t kDescsPerDispatch         = 21u; // 17 SRVs + 4 UAVs
    static constexpr uint32_t kDefaultDispatchesPerSlot = 28u; // covers 2 packs + shadow + diff + spec + lamp highlights + composite + offline

    static constexpr uint32_t RequiredDescriptorCount(uint32_t dispatchesPerSlot = kDefaultDispatchesPerSlot) {
        return RT_FRAME_RING_SLOTS * dispatchesPerSlot * kDescsPerDispatch;
    }

    RtDenoiserSystem();
    ~RtDenoiserSystem();

    RtDenoiserSystem(const RtDenoiserSystem&) = delete;
    RtDenoiserSystem& operator=(const RtDenoiserSystem&) = delete;

    // Render-thread lifecycle (Guardrail #5).
    // Pass `externalDescSlice` from RtDxrContext::BindlessHeap() to share the unified Sync A/B heap;
    // omit (nullptr) only for standalone tests to allocate a private fallback heap.
    bool Initialize(ID3D12Device5* device,
                    const RtDenoiserShaders& shaders,
                    std::string& outError,
                    const RtDenoiserDescriptorSlice* externalDescSlice = nullptr);
    bool EnsureResolution(uint32_t width, uint32_t height, std::string& outError);
    void OnResize();
    void ResetHistory();
    void TickIdleEviction(bool activeThisFrame);
    void Shutdown();

    // Optional Phase-5 MIT NRD plugin injection (falls back to SvgfBuiltin if null/unavailable).
    void SetNrdAdapter(std::unique_ptr<IRtNrdAdapter> adapter);
    void SetConfig(const RtDenoiserConfig& cfg);
    const RtDenoiserConfig& Config() const;

    // Resets per-frame-slot descriptor ring cursor once at the start of a frame's command list.
    void BeginFrame(uint32_t frameSlot);

    // Packs float4(N_world, linearRoughness) + RT_MatMeta_Ng into NRD R10G10B10A2_UNORM.
    void RecordPackNrdNormalRoughness(ID3D12GraphicsCommandList4* cmdList,
                                      uint32_t frameSlot,
                                      D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                      ID3D12Resource* srcFloatNormalRough,
                                      ID3D12Resource* matMeta,
                                      ID3D12Resource* domainMask,
                                      ID3D12Resource* dstPacked10A2,
                                      uint32_t width,
                                      uint32_t height);

    // Sync A / Sync B denoising entry point.
    // Routes to NRD adapter when configured and attached, else executes built-in SVGF:
    //   1. Sun Penumbra Temporal + Contact-Hardening A-Trous
    //   2. Diffuse RTGI Temporal + Variance-Guided A-Trous
    //   3. Lobe-Matched Specular Temporal (with virtual motion & dynamic-hit clamp) + Domain-Isolated A-Trous
    //   4. Optional Linear HDR Demodulation Re-Composite into outLitOpaqueHdr
    //   5. Copies current guides into prevViewZ / prevNormalRoughness / prevDomainMask ONLY when
    //      inputs.passOrdinal == 0 && !inputs.isExtraPass (Temporal History Guard).
    bool RecordDenoise(ID3D12GraphicsCommandList4* cmdList,
                       uint32_t frameSlot,
                       const RtLightingFrameParams& frameParams,
                       D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                       const RtNrdFrameInputs& inputs);

    // Phase 6: Demand-allocates RGBA32F accumulators (0 MiB in realtime) and executes
    // TDR-safe 4-spp chunk accumulation, paused progressive blending, or shutter integration.
    bool RecordOfflineAccumChunk(ID3D12GraphicsCommandList4* cmdList,
                                 uint32_t frameSlot,
                                 D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                 const OfflineAccumCB& params,
                                 ID3D12Resource* chunkInputHdr,
                                 ID3D12Resource* denoisedFallbackHdr,
                                 ID3D12Resource* finalLinearHdrOut,
                                 uint32_t width,
                                 uint32_t height);

    bool RecordShutterSubframe(ID3D12GraphicsCommandList4* cmdList,
                               uint32_t frameSlot,
                               D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                               const OfflineAccumCB& params,
                               ID3D12Resource* subFrameHdr,
                               ID3D12Resource* finalLinearHdrOut,
                               bool resolveFinalSubFrame,
                               uint32_t width,
                               uint32_t height);

    // Releases demand-allocated RGBA32F offline accumulators immediately when export/pause ends.
    void ReleaseOfflineAccumulators();

    RtDenoiserStats GetStats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Filmmaker::RtLighting
