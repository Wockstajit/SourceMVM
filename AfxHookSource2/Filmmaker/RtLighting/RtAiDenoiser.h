#pragma once
#ifndef AFX_RT_AI_DENOISER_H
#define AFX_RT_AI_DENOISER_H

// ============================================================================
// RtAiDenoiser.h — Unified AI Denoiser Router, Hardware Auto-Selector &
// Shared Pluggable Backend ABI (v19)
//
// Automatically routes SourceMVM's DX12 RT renderer to the optimal denoiser
// for the user's GPU with zero link-time vendor DLL dependencies and seamless
// fallback to built-in Crisp SVGF v2:
//   - NVIDIA RTX 30-series or newer (Ampere / Ada / Blackwell, e.g. RTX 5070)
//       -> NVIDIA DLSS Ray Reconstruction (RtDlssRrBackend)
//   - AMD Radeon RX 9000-series or newer (RDNA 4+ on Windows 11+)
//       -> AMD FSR Ray Regeneration (RtFsrRrBackend)
//   - All other GPUs (AMD RX 6000/7000, Intel Arc, RTX 20 in Auto, WARP,
//     or missing vendor DLLs)
//       -> Built-in Crisp SVGF v2 (RtDenoiserSystem)
//   - Manual override: Auto | DLSS Ray Reconstruction | FSR Ray Regeneration | Crisp SVGF v2
//
// Header hygiene: 100% <windows.h> (no NOMINMAX) & /std:c++17 /W4 /WX safe.
// ============================================================================

#include "RtLightingAbi.h"
#include "RtDenoiser.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace Filmmaker::RtLighting {

// ----------------------------------------------------------------------------
// Denoiser Mode, Active Backend ID, Quality Preset & Signal Mask
// ----------------------------------------------------------------------------
enum class RtAiDenoiserMode : uint32_t {
    Auto                  = 0u, // Auto-select by GPU architecture + DLL availability
    DlssRayReconstruction = 1u, // Force NVIDIA DLSS Ray Reconstruction (fallback to SVGF v2 if unavailable)
    FsrRayRegeneration    = 2u, // Force AMD FSR Ray Regeneration (fallback to SVGF v2 if unavailable)
    SvgfV2                = 3u, // Force built-in Crisp SVGF v2
};

enum class RtAiDenoiserBackendId : uint32_t {
    None                  = 0u,
    SvgfV2                = 1u,
    DlssRayReconstruction = 2u,
    FsrRayRegeneration    = 3u,
};

enum class RtAiDenoiserQuality : uint32_t {
    DlaaNative       = 0u, // Default: 1:1 native resolution (zero CS2 projection jitter required)
    Quality          = 1u,
    Balanced         = 2u,
    Performance      = 3u,
    UltraPerformance = 4u,
};

// Decoupled ray-traced signal bitmask (maps 1:1 to FSR-RR FfxApiDenoiserSignalFlags)
inline constexpr uint32_t RT_AI_DENOISE_SIGNAL_NONE              = 0u;
inline constexpr uint32_t RT_AI_DENOISE_SIGNAL_DIRECT_DIFFUSE    = 1u << 0;
inline constexpr uint32_t RT_AI_DENOISE_SIGNAL_DIRECT_SPECULAR   = 1u << 1;
inline constexpr uint32_t RT_AI_DENOISE_SIGNAL_INDIRECT_DIFFUSE  = 1u << 2;
inline constexpr uint32_t RT_AI_DENOISE_SIGNAL_INDIRECT_SPECULAR = 1u << 3;
inline constexpr uint32_t RT_AI_DENOISE_SIGNAL_DOMINANT_LIGHT    = 1u << 4;
inline constexpr uint32_t RT_AI_DENOISE_SIGNAL_ALL_OPAQUE        = 0x1Fu;

// ----------------------------------------------------------------------------
// GPU Vendor, Architecture Tier & Hardware Capability Classification
// ----------------------------------------------------------------------------
enum class RtGpuVendor : uint32_t {
    Unknown       = 0u,
    Nvidia        = 0x10DEu,
    Amd           = 0x1002u,
    Intel         = 0x8086u,
    MicrosoftWarp = 0x1414u,
};

enum class RtGpuArchTier : uint32_t {
    Unknown         = 0u,
    NvidiaPreTuring = 1u,  // Pascal / Volta / Maxwell
    NvidiaTuring    = 2u,  // RTX 20 / GTX 16 (SVGF v2 in Auto; RTX 20 allowed in manual DLSS-RR)
    NvidiaAmpere    = 3u,  // RTX 30 series (Auto -> DLSS-RR)
    NvidiaAda       = 4u,  // RTX 40 series (Auto -> DLSS-RR)
    NvidiaBlackwell = 5u,  // RTX 50 series (Auto -> DLSS-RR)
    NvidiaFuture    = 6u,  // RTX 60+ / future NVIDIA RTX (Auto -> DLSS-RR)
    AmdPreRdna2     = 7u,  // GCN / RDNA 1
    AmdRdna2        = 8u,  // RX 6000 series (Auto -> SVGF v2)
    AmdRdna3        = 9u,  // RX 7000 / RDNA 3.5 series (Auto -> SVGF v2)
    AmdRdna4        = 10u, // RX 9000 series (Auto -> FSR Ray Regeneration on Win11+)
    AmdFuture       = 11u, // RDNA 5+ / future AMD Radeon (Auto -> FSR Ray Regeneration on Win11+)
    IntelArc        = 12u, // Intel Arc Alchemist / Battlemage / Celestial (Auto -> SVGF v2)
    SoftwareWarp    = 13u, // Microsoft Basic Render Driver (Auto -> SVGF v2)
};

struct RtGpuDenoiserCaps {
    uint32_t              vendorId                  = 0u;
    uint32_t              deviceId                  = 0u;
    uint32_t              subSysId                  = 0u;
    uint32_t              revision                  = 0u;
    uint64_t              dedicatedVideoMemoryBytes = 0u;
    std::string           adapterName;
    RtGpuVendor           vendor                    = RtGpuVendor::Unknown;
    RtGpuArchTier         archTier                  = RtGpuArchTier::Unknown;
    bool                  isWindows11OrNewer        = false;
    bool                  supportsDxr11             = false;
    bool                  supportsSm66              = false;
    bool                  autoEligibleDlssRr        = false; // NVIDIA RTX 30 / 40 / 50+ (Ampere+)
    bool                  manualEligibleDlssRr      = false; // NVIDIA RTX 20+ (Turing RTX or newer)
    bool                  autoEligibleFsrRr         = false; // AMD RX 9000+ (RDNA 4+) on Windows 11+
    bool                  manualEligibleFsrRr       = false; // AMD RDNA 4+ on Windows 11+
    RtAiDenoiserBackendId recommendedAutoBackend    = RtAiDenoiserBackendId::SvgfV2;
    std::string           archName;
    std::string           autoReason;
};

// Pure OS / GPU classification & detection helpers
bool IsWindows11OrNewer() noexcept;

RtGpuDenoiserCaps ClassifyGpuDenoiserCaps(
    uint32_t vendorId,
    uint32_t deviceId,
    const char* adapterName,
    uint64_t dedicatedVideoMemoryBytes,
    bool isWindows11OrNewer,
    bool supportsDxr11 = true,
    bool supportsSm66 = true);

RtGpuDenoiserCaps DetectGpuDenoiserCaps(
    IDXGIAdapter1* adapter,
    ID3D12Device* optionalDevice = nullptr);

// Derives canonical row-major, row-vector (`v' = v * M`, translation in row 3)
// WorldToView and ViewToClip matrices from RtLightingFrameParams for BOTH
// NVIDIA DLSS-RR and AMD FidelityFX Ray Regeneration (direct memcpy, no transpose!).
// Camera view space is left-handed (+X=Right, +Y=Up, +Z=Forward -> z_view = +viewZ).
void BuildAiDenoiserCameraMatrices(
    const RtLightingFrameParams& frameParams,
    RtFloat4x4& outWorldToView,
    RtFloat4x4& outViewToClip,
    float farPlane = 32768.0f) noexcept;

// Enum string / parse helpers
const char* RtAiDenoiserModeName(RtAiDenoiserMode mode) noexcept;
const char* RtAiDenoiserModeUiLabel(RtAiDenoiserMode mode) noexcept;
bool        ParseRtAiDenoiserMode(const std::string& text, RtAiDenoiserMode& outMode) noexcept;
const char* RtAiDenoiserBackendName(RtAiDenoiserBackendId id) noexcept;
const char* RtAiDenoiserBackendUiLabel(RtAiDenoiserBackendId id) noexcept;
const char* RtAiDenoiserQualityName(RtAiDenoiserQuality quality) noexcept;
bool        ParseRtAiDenoiserQuality(const std::string& text, RtAiDenoiserQuality& outQuality) noexcept;
const char* RtGpuArchTierName(RtGpuArchTier tier) noexcept;

// ----------------------------------------------------------------------------
// Backend Runtime Status (Truthful UI & Diagnostics Contract)
// ----------------------------------------------------------------------------
struct RtAiDenoiserBackendStatus {
    RtAiDenoiserBackendId id                 = RtAiDenoiserBackendId::None;
    bool                  dllPresent         = false;
    bool                  hardwareSupported  = false;
    bool                  initialized        = false;
    bool                  featureReady       = false;
    bool                  active             = false;
    bool                  lastFrameSucceeded = false;
    uint32_t              activeWidth        = 0u;
    uint32_t              activeHeight       = 0u;
    uint64_t              vramBytes          = 0u;
    std::string           backendName;
    std::string           sdkVersion;
    std::string           dllPath;
    std::string           unavailableReason; // Empty when ready; truthful reason otherwise
};

// ----------------------------------------------------------------------------
// Pack Shader Constant Buffer ABI (64 B — matches RtAiDenoiserPack.hlsl b1)
// ----------------------------------------------------------------------------
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_DIRECT_DIFF      = 1u << 0;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_DIRECT_SPEC      = 1u << 1;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_SUN_UNSHADOWED   = 1u << 2;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_SUN_PENUMBRA     = 1u << 3;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_SUN_TRANSLUCENCY = 1u << 4;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_GI_DIFFUSE       = 1u << 5;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_REFL_SPEC        = 1u << 6;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_EMISSIVE         = 1u << 7;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_COAT_MAPS        = 1u << 8;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_PREV_VIEWZ       = 1u << 9;
inline constexpr uint32_t RT_AI_PACK_FLAG_AO_PRE_APPLIED       = 1u << 10;
inline constexpr uint32_t RT_AI_PACK_FLAG_COMPOSITE_SPECULAR   = 1u << 11;
inline constexpr uint32_t RT_AI_PACK_FLAG_EEVEE_MODE           = 1u << 12;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_SPEC_DOMAIN_MASK = 1u << 13;
inline constexpr uint32_t RT_AI_PACK_FLAG_PRESERVE_SKY_OUT     = 1u << 14;
inline constexpr uint32_t RT_AI_PACK_FLAG_HAS_SKY_IN_COLOR     = 1u << 15;

// Diagnostic views (`mirv_rt denoiser_view`, DLSS-RR only): shown in place of the denoised picture.
inline constexpr uint32_t RT_AI_VIEW_OFF      = 0u;
inline constexpr uint32_t RT_AI_VIEW_INPUT    = 1u; // Noisy color exactly as DLSS-RR receives it
inline constexpr uint32_t RT_AI_VIEW_GI       = 2u; // Bounce light
inline constexpr uint32_t RT_AI_VIEW_REFL     = 3u; // Reflections
inline constexpr uint32_t RT_AI_VIEW_LAMP_SPEC = 4u; // Lamp highlights

struct AiDenoiserPackCB {
    uint32_t flags     = 0u;
    uint32_t width     = 0u;
    uint32_t height    = 0u;
    uint32_t debugView = 0u; // RT_AI_VIEW_*
    RtFloat4 stabilityParams{}; // x = reuse, y = store still color, z = still projection, w = store raw rays
    RtFloat4 tuningParams{24.0f, 1.0f, 1.0f, 1.0f};       // x=fireflyMaxLuma, y=giBounceGain, z=specIntensity, w=preExposure
    RtFloat4 roughnessFade{0.34f, 0.48f, 0.015f, 1.0f};   // x=rFadeStart, y=rFadeEnd, z=coatRoughFloor, w=worldUnitScale
};
static_assert(sizeof(AiDenoiserPackCB) == 64, "AiDenoiserPackCB ABI must match RtAiDenoiserPack.hlsl");

// ----------------------------------------------------------------------------
// Shared Evaluation Inputs (Locked Contract Across Router, DLSS-RR & FSR-RR)
//
// Resource State Contract for IRtAiDenoiserBackend::Evaluate():
//   - All `packed*` and source signal input resources are in
//     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE on entry & exit.
//   - All `out*` output resources are in
//     D3D12_RESOURCE_STATE_UNORDERED_ACCESS on entry & exit.
//   - If `restoreDescriptorHeap != nullptr`, the backend MUST call
//     `cmdList->SetDescriptorHeaps(1, &restoreDescriptorHeap)` before returning!
// ----------------------------------------------------------------------------
struct RtAiDenoiserInputs {
    // Frame dimensions, timing & temporal reset
    uint32_t width             = 0u; // Render width
    uint32_t height            = 0u; // Render height
    uint32_t outputWidth       = 0u; // Output width (0 -> defaults to width for 1:1 native)
    uint32_t outputHeight      = 0u; // Output height (0 -> defaults to height for 1:1 native)
    uint32_t frameIndex        = 0u; // Monotonic frame counter (jump triggers FSR-RR implicit reset)
    uint32_t frameSlot         = 0u; // Ring slot [0..RT_FRAME_RING_SLOTS-1]
    uint32_t passOrdinal       = 0u; // Temporal History Guard: history advances only when passOrdinal==0 && !isExtraPass
    bool     isExtraPass       = false;
    bool     resetHistory      = false;
    bool     reversedDepth     = true;
    bool     depthIsLinear     = false; // DLSS-RR depth mode: false = remapped HW depth (default), true = linear ViewZ
    bool     hasStainedGlass   = false;
    bool     aoPreApplied      = false; // true when GI diffuse already includes AO (SVGF/combineMode=4 parity)
    bool     eeveeMode         = false; // Raster + GI mode (diffuse bounce only)
    bool     compositeSpecularInAiPass = false; // FSR-RR: false -> caller runs ResolveReflectionsCS; true -> CompositeFsrRrOutputCS adds specular
    bool     preserveSkyInOutput = true; // true -> keep sky pixels untouched in outLitOpaqueHdr so SkyBackdropCS writes crisp sky
    bool     specularCheckerboard = false;

    // Quality & camera scalars
    RtAiDenoiserQuality quality = RtAiDenoiserQuality::DlaaNative;
    uint32_t signalMask         = RT_AI_DENOISE_SIGNAL_ALL_OPAQUE;
    float    jitterOffsetX      = 0.0f;   // Screen pixels (0 for native 1:1 CS2)
    float    jitterOffsetY      = 0.0f;
    float    mvScaleX           = 1.0f;   // DLSS-RR MV scale (1.0 when packedMotionVectorsPx is pixel-space; +W if UV-space)
    float    mvScaleY           = 1.0f;   // DLSS-RR MV scale (1.0 when packedMotionVectorsPx is pixel-space; +H if UV-space)
    float    frameTimeDeltaMs   = 16.67f; // Frame delta in milliseconds (>0)
    float    preExposure        = 1.0f;   // Linear pre-exposure multiplier (default 1.0)
    float    linearDepthMin     = 0.01f;  // FSR-RR linearDepthBounds.min (Hammer units)
    float    linearDepthMax     = 40000.0f; // FSR-RR linearDepthBounds.max (sky=1e6 -> automatic passthrough)
    float    fireflyMaxLuma     = 24.0f;
    float    giBounceGain       = 1.0f;
    float    specularIntensity  = 1.0f;
    uint32_t debugView          = 0u;     // RT_AI_VIEW_*
    bool     pathTracedReflections = false; // Reflections were traced on every surface: no roughness fade
    bool     svgfDirectIsHighlights = false; // svgfDirectLightHdr holds only raw lamp highlights, for SVGF to clean
    bool     pathTracedDiffuse  = false; // Bounce light or lamp shadows are raw paths: SVGF must average, not clamp

    // Dominant light (sun) parameters
    float    tanSunHalfAngle    = 0.0096f;
    RtFloat3 sunDirToLight      = {0.0f, 0.0f, 1.0f}; // Unit vector FROM surface TOWARD sun (FSR-RR negates to light->target)
    RtFloat3 sunEmission        = {1.0f, 1.0f, 1.0f}; // Linear sun illuminance RGB

    // Canonical camera matrices: ROW-MAJOR storage, ROW-VECTOR convention (v' = v * M, translation in row 3).
    // Directly accepted by BOTH NVIDIA DLSS-RR and AMD FidelityFX Ray Regeneration without transposition.
    bool       hasExplicitCameraMatrices = false; // If false, RtAiDenoiser derives from frameParams automatically
    RtFloat4x4 worldToView{};
    RtFloat4x4 viewToClip{};
    RtFloat3   cameraPosDeltaPrevMinusCurr{};     // prevCameraPos - currCameraPos (world units)

    // SourceMVM frame params & GPU CBV address (for pack/composite shaders and SVGF fallback)
    RtLightingFrameParams     frameParams{};
    D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa = 0;

    // ------------------------------------------------------------------------
    // (A) Raw SourceMVM G-Buffer & Ray-Traced Signal Inputs
    //     Consumed by RtAiDenoiserPack.hlsl & SVGF v2 fallback.
    // ------------------------------------------------------------------------
    ID3D12Resource* gbufDiffuseAo        = nullptr; // RGBA16F linear DiffuseColor.rgb + AO.a
    ID3D12Resource* gbufSpecF0Metal      = nullptr; // RGBA16F / RGBA8_UNORM SpecularF0.rgb + Metallic.a
    ID3D12Resource* gbufNormalRough      = nullptr; // RGBA16F world shading normal.xyz + linear roughness.w
    ID3D12Resource* gbufCoatNormalWeight = nullptr; // Optional RGBA16F coat normal.xyz + coatWeight.w
    ID3D12Resource* gbufCoatRoughF0Aniso = nullptr; // Optional RGBA16F (coatRough, coatF0, aniso, puddleMask)
    ID3D12Resource* gbufMatMetaNg        = nullptr; // R32_UINT (class | flags | snorm8x2 oct N_g)
    ID3D12Resource* gbufViewZ            = nullptr; // R32_FLOAT positive linear ViewZ (sky >= 50000)
    ID3D12Resource* gbufPrevViewZ        = nullptr; // Optional R32_FLOAT previous frame ViewZ
    ID3D12Resource* gbufRawDepth         = nullptr; // R32_FLOAT CS2 raw HW depth (world + [0..0.1] viewmodel)
    ID3D12Resource* gbufMotionVec        = nullptr; // R16G16_FLOAT UV-space (prevUv - currUv)
    ID3D12Resource* gbufEmissive         = nullptr; // Optional RGBA16F linear HDR emissive

    ID3D12Resource* directDiffuse        = nullptr; // Optional RGBA16F demodulated local-light diffuse + SSS
    ID3D12Resource* directSpecular       = nullptr; // Optional RGBA16F shaded local-light specular radiance
    ID3D12Resource* sunUnshadowedHdr     = nullptr; // Optional RGBA16F pre-shadow linear HDR direct sun
    ID3D12Resource* sunPenumbra          = nullptr; // Optional R16_FLOAT world hit dist [0, 65504] (65504 = lit)
    ID3D12Resource* sunTranslucency      = nullptr; // Optional RGBA8_UNORM stained glass RGB shadow transmittance
    ID3D12Resource* giDiffuseHitDist     = nullptr; // Optional RGBA16F demodulated GI irradiance + world hit dist
    ID3D12Resource* reflSpecHitDist      = nullptr; // Optional RGBA16F demodulated refl spec + world hit distance
    ID3D12Resource* specNormalRoughNrd   = nullptr; // Optional R10G10B10A2_UNORM lobe-matched spec normal/rough
    ID3D12Resource* specDomainMask       = nullptr; // Optional R8_UINT rtSpecValidationMask
    ID3D12Resource* specVirtualMv        = nullptr; // Optional RG16F precomputed specular virtual MV

    // Optional pre-built NRD/SVGF direct buffer when falling back directly to RtDenoiserSystem
    ID3D12Resource* svgfBaseNormalRoughNrd = nullptr; // R10G10B10A2_UNORM
    ID3D12Resource* svgfDirectLightHdr     = nullptr; // RGBA16F combined direct HDR for SvgfCompositeHdrCS
    ID3D12Resource* svgfDiffDenoiserIn     = nullptr; // RGBA16F merged localDiff + GI input for SVGF

    // ------------------------------------------------------------------------
    // (B) Packed Backend-Ready Guide & Signal Inputs
    //     Auto-populated by RtAiDenoiserPack.hlsl before backend->Evaluate(),
    //     OR populated directly by standalone backend unit/GPU tests!
    // ------------------------------------------------------------------------
    // DLSS-RR packed inputs (NVIDIA NGX DLSS-D):
    ID3D12Resource* packedNoisyColor       = nullptr; // RGBA16F linear HDR combined noisy radiance
    ID3D12Resource* packedDiffuseAlbedo    = nullptr; // RGBA16F linear RGB (non-sRGB; DLSS sky=(0.5,0.5,0.5), FSR sky=(0,0,0)), .a=AO
    ID3D12Resource* packedSpecularAlbedo   = nullptr; // RGBA16F linear EnvBRDF specular albedo F_traced (sky=(0,0,0))
    ID3D12Resource* packedNormalsRoughness = nullptr; // RGBA16F world normal.xyz [-1,1] + linearRoughness.w (sky=(0,0,0,0))
    ID3D12Resource* packedRoughness        = nullptr; // R16_FLOAT standalone linear roughness (optional alongside packedNormalsRoughness)
    ID3D12Resource* packedDepth            = nullptr; // R32_FLOAT normalized HW depth [0..1] (CS2 [0..0.1] VM remapped to camera space!)
    ID3D12Resource* packedMotionVectorsPx  = nullptr; // R16G16_FLOAT pixel-space (prevUv - currUv) * dims (mvScale = {+1, +1})
    ID3D12Resource* packedSpecHitDist      = nullptr; // R16_FLOAT world-space specular hit distance (sky=65504.0)
    ID3D12Resource* packedDiffHitDist      = nullptr; // Optional R16_FLOAT world-space diffuse hit distance (sky=65504.0)

    // FSR-RR packed inputs (AMD FidelityFX Denoiser 1.2.1):
    //   Albedos are linear non-encoded -> backend sets FFX_DENOISER_DISPATCH_NON_ENCODED_ALBEDO!
    ID3D12Resource* packedLinearDepth          = nullptr; // R32_FLOAT positive linear ViewZ (sky=1e6 -> passthrough)
    ID3D12Resource* packedMotionVectors3D      = nullptr; // RGBA16F: RG=prevUv-currUv, B=prevViewZ-currViewZ, A=1 (scale={+1,+1,+1})
    ID3D12Resource* packedNormalsOct10A2       = nullptr; // R10G10B10A2_UNORM: RG=oct world N [0,1], B=rough, A=matType/3
    ID3D12Resource* packedDirectDiffuseDemod   = nullptr; // RGBA16F demodulated direct diffuse (non-negative finite)
    ID3D12Resource* packedDirectSpecularDemod  = nullptr; // RGBA16F demodulated direct specular (directSpec / max(specAlbedo, 0.02))
    ID3D12Resource* packedIndirectDiffuseHit   = nullptr; // RGBA16F demodulated indirect diffuse + world hitDist
    ID3D12Resource* packedIndirectSpecWorldHit = nullptr; // RGBA16F demodulated indirect specular + world hitDist
    ID3D12Resource* packedDominantLightHitDist = nullptr; // R16_FLOAT sun hit dist [0, 65504] (65504 = unshadowed)

    // ------------------------------------------------------------------------
    // (C) Output Targets (UNORDERED_ACCESS state on entry & exit)
    // ------------------------------------------------------------------------
    ID3D12Resource* outLitOpaqueHdr     = nullptr; // RGBA16F final unfogged opaque HDR (DLSS-RR writes directly; FSR-RR & SVGF composite)
    ID3D12Resource* outDirectDiffuse    = nullptr; // Optional RGBA16F denoised direct diffuse (FSR-RR)
    ID3D12Resource* outDirectSpecular   = nullptr; // Optional RGBA16F denoised direct specular (FSR-RR)
    ID3D12Resource* outIndirectDiffuse  = nullptr; // Optional RGBA16F denoised indirect diffuse (FSR-RR / SVGF)
    ID3D12Resource* outIndirectSpecular = nullptr; // Optional RGBA16F denoised indirect specular (FSR-RR / SVGF)
    ID3D12Resource* outSunVis           = nullptr; // Optional R16_FLOAT denoised sun visibility [0..1] (FSR-RR / SVGF)
    ID3D12Resource* outSunTranslucency  = nullptr; // Optional RGBA8_UNORM denoised stained glass translucency (SVGF)

    // Caller's unified shader-visible CBV/SRV/UAV descriptor heap to restore after vendor Evaluate().
    ID3D12DescriptorHeap* restoreDescriptorHeap = nullptr;
};

struct RtAiDenoiserResult {
    RtAiDenoiserBackendId executedBackend           = RtAiDenoiserBackendId::None;
    bool                  succeeded                 = false;
    bool                  fellBackToSvgf            = false;
    bool                  litOpaqueHdrWritten       = false; // true when outLitOpaqueHdr holds denoised opaque HDR
    bool                  specularAlreadyComposited = false; // true for DLSS-RR (skip ResolveReflectionsCS)
    bool                  sunAlreadyComposited      = false; // true when sun shadow modulation is already baked into outLitOpaqueHdr
    bool                  sunVisWritten             = false; // true when outSunVis holds valid [0..1] visibility
    std::string           statusMessage;
};

// ----------------------------------------------------------------------------
// Pluggable Vendor AI Denoiser Backend Interface
//   Implemented by:
//     - RtDlssRrBackend (@dlss-rr-arch): OutputsCombinedHdr() == true
//     - RtFsrRrBackend  (@fsr-rr-arch):  OutputsCombinedHdr() == false
// ----------------------------------------------------------------------------
class IRtAiDenoiserBackend {
public:
    virtual ~IRtAiDenoiserBackend() = default;

    virtual RtAiDenoiserBackendId Id() const noexcept = 0;
    virtual const char*           Name() const noexcept = 0;

    // true  = backend writes combined reconstructed HDR directly into inputs.outLitOpaqueHdr (DLSS-RR)
    // false = backend writes per-signal denoised buffers; RtAiDenoiser composites into outLitOpaqueHdr (FSR-RR)
    virtual bool OutputsCombinedHdr() const noexcept = 0;

    // Zero-crash hardware + DLL probe (safe on ANY GPU; never throws or hard-links vendor DLLs).
    virtual RtAiDenoiserBackendStatus Probe(
        ID3D12Device* device,
        const RtGpuDenoiserCaps& gpuCaps,
        const wchar_t* searchDir = nullptr) = 0;

    // Runtime SDK initialization (LoadLibrary / NGX Init / FFX loader). Returns false cleanly if unavailable.
    virtual bool Initialize(
        ID3D12Device5* device,
        ID3D12CommandQueue* cmdQueue,
        const RtGpuDenoiserCaps& gpuCaps,
        const wchar_t* searchDir,
        std::string& outError) = 0;

    // Creates or recreates resolution/quality/signal-dependent feature context.
    // Note: `cmdList` is open for recording (required by NGX CreateFeature; ignored by FSR-RR).
    // Caller guarantees GPU idle before any resolution change or feature teardown.
    virtual bool EnsureFeature(
        ID3D12GraphicsCommandList4* cmdList,
        uint32_t renderWidth,
        uint32_t renderHeight,
        uint32_t outputWidth,
        uint32_t outputHeight,
        RtAiDenoiserQuality quality,
        bool reversedDepth,
        uint32_t signalMask,
        std::string& outError) = 0;

    // Executes AI ray reconstruction / denoising on `cmdList`.
    // Must honor resource state contract and restore `inputs.restoreDescriptorHeap` before returning!
    virtual bool Evaluate(
        ID3D12GraphicsCommandList4* cmdList,
        const RtAiDenoiserInputs& inputs,
        std::string& outError) = 0;

    virtual void ResetHistory() = 0;
    virtual void Shutdown() = 0;
    // Frees the vendor feature and its video memory; the next EnsureFeature creates it again.
    // The caller has drained the GPU queue.
    virtual void ReleaseFeature() = 0;

    virtual RtAiDenoiserBackendStatus GetStatus() const = 0;
};

// ----------------------------------------------------------------------------
// Pack / Composite SM 6.5 Compute Shader Bytecodes & Descriptor Slice
// ----------------------------------------------------------------------------
struct RtAiDenoiserPackShaders {
    RtDenoiserBytecodeSpan packDlssRrCs;     // PackDlssRrInputsCS
    RtDenoiserBytecodeSpan packFsrRrCs;      // PackFsrRrInputsCS
    RtDenoiserBytecodeSpan compositeFsrRrCs; // CompositeFsrRrOutputCS
    RtDenoiserBytecodeSpan finalizeDlssRrCs; // FinalizeDlssRrOutputCS
};

struct RtAiDenoiserDescriptorSlice {
    ID3D12DescriptorHeap* heap           = nullptr;
    uint32_t              baseIndex      = 0u;
    uint32_t              capacity       = 0u;
    uint32_t              descriptorSize = 0u;
};

// ----------------------------------------------------------------------------
// RtAiDenoiser — Unified Router, Hardware Auto-Selector & Input/Output Packer
// ----------------------------------------------------------------------------
class RtAiDenoiser {
public:
    static constexpr uint32_t kDescsPerDispatch  = 30u; // 20 SRVs (t0..t19) + 10 UAVs (u0..u9)
    static constexpr uint32_t kDispatchesPerSlot = 3u;  // pack + finalize/composite + headroom

    static constexpr uint32_t RequiredDescriptorCount(uint32_t dispatchesPerSlot = kDispatchesPerSlot) noexcept {
        return RT_FRAME_RING_SLOTS * dispatchesPerSlot * kDescsPerDispatch;
    }

    RtAiDenoiser();
    ~RtAiDenoiser();

    RtAiDenoiser(const RtAiDenoiser&) = delete;
    RtAiDenoiser& operator=(const RtAiDenoiser&) = delete;

    // Initializes GPU capability detection, pack/composite PSOs, and probes registered backends.
    // Call RegisterBackend(...) either before or after Initialize() (if after, Initialize() state
    // is applied automatically to the newly registered backend).
    bool Initialize(
        ID3D12Device5* device,
        ID3D12CommandQueue* cmdQueue,
        IDXGIAdapter1* adapter,
        const RtAiDenoiserPackShaders& packShaders,
        std::string& outError,
        const RtAiDenoiserDescriptorSlice* externalDescSlice = nullptr,
        const wchar_t* backendSearchDir = nullptr);

    // Registers an optional AI denoiser backend (e.g. RtDlssRrBackend, RtFsrRrBackend).
    void RegisterBackend(std::unique_ptr<IRtAiDenoiserBackend> backend);

    // Attaches non-owning pointer to RtLightingPipeline's built-in Crisp SVGF v2 system.
    void SetSvgfFallback(RtDenoiserSystem* svgf);

    // User mode & quality controls (Auto | DLSS-RR | FSR-RR | Crisp SVGF v2)
    void                 SetMode(RtAiDenoiserMode mode);
    RtAiDenoiserMode     Mode() const;
    void                 SetQuality(RtAiDenoiserQuality quality);
    RtAiDenoiserQuality  Quality() const;

    // Frame lifecycle
    void BeginFrame(uint32_t frameSlot);
    bool EnsureResolution(
        ID3D12GraphicsCommandList4* cmdList,
        uint32_t width,
        uint32_t height,
        bool reversedDepth,
        uint32_t signalMask,
        std::string& outError);
    void OnResize();
    void ResetHistory();
    void Shutdown();
    // Frees the AI pools and vendor features while nothing is using them (Ray Tracing off, Eevee,
    // SVGF). The caller has drained the GPU queue.
    void ReleaseIdle();

    // Unified Sync A entry point:
    //   1. Resolves active backend (Auto hardware gating or manual override) with safe SVGF v2 fallback.
    //   2. If DLSS-RR: dispatches PackDlssRrInputsCS -> DlssRr::Evaluate -> FinalizeDlssRrOutputCS.
    //   3. If FSR-RR:  dispatches PackFsrRrInputsCS  -> FsrRr::Evaluate  -> CompositeFsrRrOutputCS.
    //   4. If SVGF v2 (or fallback on any AI failure): delegates seamlessly to RtDenoiserSystem.
    bool RecordDenoise(
        ID3D12GraphicsCommandList4* cmdList,
        const RtAiDenoiserInputs& inputs,
        RtAiDenoiserResult& outResult);

    // Diagnostics & truthful UI state
    const RtGpuDenoiserCaps&  GpuCaps() const;
    RtAiDenoiserBackendId     ResolvedBackendId() const;
    RtAiDenoiserBackendStatus BackendStatus(RtAiDenoiserBackendId id) const;
    bool                      IsBackendAvailable(RtAiDenoiserBackendId id) const;
    uint64_t                  AllocatedVramBytes() const;

    // Truthful live UI status string (e.g. "DLSS Ray Reconstruction (Auto — RTX 5070)"
    // or "Crisp SVGF v2 (Fallback — DLSS-RR unavailable: nvngx_dlssd.dll not found)")
    std::string LiveStatusText() const;
    std::string StatusSummary() const;
    void        AppendStateJson(std::ostringstream& o) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_AI_DENOISER_H
