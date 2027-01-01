// ============================================================================
// RtLightingPipeline.cpp — Unified Replacement RT Lighting Pipeline Orchestrator
//
// Connects all 11 SourceMVM DXR 1.1 replacement lighting modules behind the
// surgical RtLightingPipeline facade for RenderSystemDX11Hooks.cpp,
// FilmmakerCommand.cpp, and EnvironmentScene.cpp.
//
// Header & build hygiene:
//   - 100% <windows.h> (no NOMINMAX) safe: every min/max parenthesized.
//   - Compiles cleanly under /std:c++17 /W4 /WX both WITH and WITHOUT generated
//     DXC bytecode headers (auto-detected via __has_include + live disk reload).
// ============================================================================

#include "RtLightingPipeline.h"

#include "RtDxrContext.h"
#include "RtRayScene.h"
#include "RtHdriSky.h"
#include "RtDisplayBlit.h"
#include "RtMaterialOverride.h"
#include "RtDirectLight.h"
#include "RtActorSkin.h"
#include "RtDenoiser.h"
#include "RtAiDenoiser.h"
#include "RtDlssRrBackend.h"
#include "RtDlssDownload.h"
#include "RtFsrRrBackend.h"
#include "RtGlobalIllum.h"
#include "RtReflections.h"
#include "RtVolumetrics.h"
#include "RtGuiSync.h"
#include "RtTimelineKeys.h"
#include "../World/WorldTransient.h"
#include "../Debug/MvmDebugLog.h"
#include "../Render/RenderHdrCapture.h"
#include "../World/LightFx.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>

// ============================================================================
// Compile-Time DXC SM 6.5 Bytecode Auto-Detection (matches CMake/RtLightingSources.cmake)
// Pattern: Rt<Entry>Bytecode.h -> g_Rt<Entry>
// (RtRayScene, RtDirectLight, and RtGlobalIllum also auto-include their own headers.)
// ============================================================================
#if defined(__has_include)
// RtHdriCompute.hlsl (14)
#  if __has_include("RtHillaireTransmittanceCSBytecode.h")
#    include "RtHillaireTransmittanceCSBytecode.h"
#    define MVM_RT_BC_HillaireTransmittanceCS 1
#  endif
#  if __has_include("RtHillaireMultiScatterCSBytecode.h")
#    include "RtHillaireMultiScatterCSBytecode.h"
#    define MVM_RT_BC_HillaireMultiScatterCS 1
#  endif
#  if __has_include("RtHillaireSkyViewCSBytecode.h")
#    include "RtHillaireSkyViewCSBytecode.h"
#    define MVM_RT_BC_HillaireSkyViewCS 1
#  endif
#  if __has_include("RtHillaireBakeEquirectCSBytecode.h")
#    include "RtHillaireBakeEquirectCSBytecode.h"
#    define MVM_RT_BC_HillaireBakeEquirectCS 1
#  endif
#  if __has_include("RtHdriDownsampleFp32CSBytecode.h")
#    include "RtHdriDownsampleFp32CSBytecode.h"
#    define MVM_RT_BC_HdriDownsampleFp32CS 1
#  endif
#  if __has_include("RtSunPeakReduceCSBytecode.h")
#    include "RtSunPeakReduceCSBytecode.h"
#    define MVM_RT_BC_SunPeakReduceCS 1
#  endif
#  if __has_include("RtSunClusterCSBytecode.h")
#    include "RtSunClusterCSBytecode.h"
#    define MVM_RT_BC_SunClusterCS 1
#  endif
#  if __has_include("RtSunSubtractAndQuantizeCSBytecode.h")
#    include "RtSunSubtractAndQuantizeCSBytecode.h"
#    define MVM_RT_BC_SunSubtractAndQuantizeCS 1
#  endif
#  if __has_include("RtHdriBuildCdfRowCSBytecode.h")
#    include "RtHdriBuildCdfRowCSBytecode.h"
#    define MVM_RT_BC_HdriBuildCdfRowCS 1
#  endif
#  if __has_include("RtHdriBuildCdfMarginalCSBytecode.h")
#    include "RtHdriBuildCdfMarginalCSBytecode.h"
#    define MVM_RT_BC_HdriBuildCdfMarginalCS 1
#  endif
#  if __has_include("RtHdriPrefilterGgxCSBytecode.h")
#    include "RtHdriPrefilterGgxCSBytecode.h"
#    define MVM_RT_BC_HdriPrefilterGgxCS 1
#  endif
#  if __has_include("RtHdriBrdfLutCSBytecode.h")
#    include "RtHdriBrdfLutCSBytecode.h"
#    define MVM_RT_BC_HdriBrdfLutCS 1
#  endif
#  if __has_include("RtHdriIrradianceShCSBytecode.h")
#    include "RtHdriIrradianceShCSBytecode.h"
#    define MVM_RT_BC_HdriIrradianceShCS 1
#  endif
#  if __has_include("RtHillaireAerialLutCSBytecode.h")
#    include "RtHillaireAerialLutCSBytecode.h"
#    define MVM_RT_BC_HillaireAerialLutCS 1
#  endif
#  if __has_include("RtCloudNoiseShapeCSBytecode.h")
#    include "RtCloudNoiseShapeCSBytecode.h"
#    define MVM_RT_BC_CloudNoiseShapeCS 1
#  endif
#  if __has_include("RtCloudNoiseDetailCSBytecode.h")
#    include "RtCloudNoiseDetailCSBytecode.h"
#    define MVM_RT_BC_CloudNoiseDetailCS 1
#  endif
// RtSkyBackdrop.hlsl (2)
#  if __has_include("RtSkyBackdropCSBytecode.h")
#    include "RtSkyBackdropCSBytecode.h"
#    define MVM_RT_BC_SkyBackdropCS 1
#  endif
#  if __has_include("RtCloudLayerCSBytecode.h")
#    include "RtCloudLayerCSBytecode.h"
#    define MVM_RT_BC_CloudLayerCS 1
#  endif
// RtPostProcess.hlsl (6)
#  if __has_include("RtLuminanceHistogramCSBytecode.h")
#    include "RtLuminanceHistogramCSBytecode.h"
#    define MVM_RT_BC_LuminanceHistogramCS 1
#  endif
#  if __has_include("RtExposureAdaptCSBytecode.h")
#    include "RtExposureAdaptCSBytecode.h"
#    define MVM_RT_BC_ExposureAdaptCS 1
#  endif
#  if __has_include("RtBloomPrefilterKarisCSBytecode.h")
#    include "RtBloomPrefilterKarisCSBytecode.h"
#    define MVM_RT_BC_BloomPrefilterKarisCS 1
#  endif
#  if __has_include("RtBloomDownsampleCSBytecode.h")
#    include "RtBloomDownsampleCSBytecode.h"
#    define MVM_RT_BC_BloomDownsampleCS 1
#  endif
#  if __has_include("RtBloomUpsampleTentCSBytecode.h")
#    include "RtBloomUpsampleTentCSBytecode.h"
#    define MVM_RT_BC_BloomUpsampleTentCS 1
#  endif
#  if __has_include("RtTonemapAndGradeCSBytecode.h")
#    include "RtTonemapAndGradeCSBytecode.h"
#    define MVM_RT_BC_TonemapAndGradeCS 1
#  endif
// RtMaterialOverride.hlsl (2)
#  if __has_include("RtMaterialOverrideCSBytecode.h")
#    include "RtMaterialOverrideCSBytecode.h"
#    define MVM_RT_BC_MaterialOverrideCS 1
#  endif
#  if __has_include("RtVmExposureProbeCSBytecode.h")
#    include "RtVmExposureProbeCSBytecode.h"
#    define MVM_RT_BC_VmExposureProbeCS 1
#  endif
// RtActorSkinMv.hlsl (5)
#  if __has_include("RtSkinActorsCSBytecode.h")
#    include "RtSkinActorsCSBytecode.h"
#    define MVM_RT_BC_SkinActorsCS 1
#  endif
#  if __has_include("RtCopyPrevVertsCSBytecode.h")
#    include "RtCopyPrevVertsCSBytecode.h"
#    define MVM_RT_BC_CopyPrevVertsCS 1
#  endif
#  if __has_include("RtUnpackViewmodelCSBytecode.h")
#    include "RtUnpackViewmodelCSBytecode.h"
#    define MVM_RT_BC_UnpackViewmodelCS 1
#  endif
#  if __has_include("RtTier1ActorVelocityVSBytecode.h")
#    include "RtTier1ActorVelocityVSBytecode.h"
#    define MVM_RT_BC_Tier1ActorVelocityVS 1
#  endif
#  if __has_include("RtTier1ActorVelocityPSBytecode.h")
#    include "RtTier1ActorVelocityPSBytecode.h"
#    define MVM_RT_BC_Tier1ActorVelocityPS 1
#  endif
// RtSvgf.hlsl (7)
#  if __has_include("RtPackNrdNormalRoughnessCSBytecode.h")
#    include "RtPackNrdNormalRoughnessCSBytecode.h"
#    define MVM_RT_BC_PackNrdNormalRoughnessCS 1
#  endif
#  if __has_include("RtSvgfShadowTemporalCSBytecode.h")
#    include "RtSvgfShadowTemporalCSBytecode.h"
#    define MVM_RT_BC_SvgfShadowTemporalCS 1
#  endif
#  if __has_include("RtSvgfShadowAtrousCSBytecode.h")
#    include "RtSvgfShadowAtrousCSBytecode.h"
#    define MVM_RT_BC_SvgfShadowAtrousCS 1
#  endif
#  if __has_include("RtSvgfDiffuseTemporalCSBytecode.h")
#    include "RtSvgfDiffuseTemporalCSBytecode.h"
#    define MVM_RT_BC_SvgfDiffuseTemporalCS 1
#  endif
#  if __has_include("RtSvgfSpecularTemporalCSBytecode.h")
#    include "RtSvgfSpecularTemporalCSBytecode.h"
#    define MVM_RT_BC_SvgfSpecularTemporalCS 1
#  endif
#  if __has_include("RtSvgfAtrousCSBytecode.h")
#    include "RtSvgfAtrousCSBytecode.h"
#    define MVM_RT_BC_SvgfAtrousCS 1
#  endif
#  if __has_include("RtSvgfCompositeHdrCSBytecode.h")
#    include "RtSvgfCompositeHdrCSBytecode.h"
#    define MVM_RT_BC_SvgfCompositeHdrCS 1
#  endif
// RtOfflineAccum.hlsl (3)
#  if __has_include("RtOfflineAccumChunkCSBytecode.h")
#    include "RtOfflineAccumChunkCSBytecode.h"
#    define MVM_RT_BC_OfflineAccumChunkCS 1
#  endif
#  if __has_include("RtShutterAccumSubframeCSBytecode.h")
#    include "RtShutterAccumSubframeCSBytecode.h"
#    define MVM_RT_BC_ShutterAccumSubframeCS 1
#  endif
#  if __has_include("RtShutterResolveCSBytecode.h")
#    include "RtShutterResolveCSBytecode.h"
#    define MVM_RT_BC_ShutterResolveCS 1
#  endif
// RtReflections.hlsl (5)
#  if __has_include("RtBuildHiZCSBytecode.h")
#    include "RtBuildHiZCSBytecode.h"
#    define MVM_RT_BC_BuildHiZCS 1
#  endif
#  if __has_include("RtClassifyAndSsrCSBytecode.h")
#    include "RtClassifyAndSsrCSBytecode.h"
#    define MVM_RT_BC_ClassifyAndSsrCS 1
#  endif
#  if __has_include("RtPrepareIndirectCSBytecode.h")
#    include "RtPrepareIndirectCSBytecode.h"
#    define MVM_RT_BC_PrepareIndirectCS 1
#  endif
#  if __has_include("RtTraceReflectionsCSBytecode.h")
#    include "RtTraceReflectionsCSBytecode.h"
#    define MVM_RT_BC_TraceReflectionsCS 1
#  endif
#  if __has_include("RtResolveReflectionsCSBytecode.h")
#    include "RtResolveReflectionsCSBytecode.h"
#    define MVM_RT_BC_ResolveReflectionsCS 1
#  endif
// RtGlassPass.hlsl (3)
#  if __has_include("RtScanGlassTilesCSBytecode.h")
#    include "RtScanGlassTilesCSBytecode.h"
#    define MVM_RT_BC_ScanGlassTilesCS 1
#  endif
#  if __has_include("RtPrepareGlassIndirectCSBytecode.h")
#    include "RtPrepareGlassIndirectCSBytecode.h"
#    define MVM_RT_BC_PrepareGlassIndirectCS 1
#  endif
#  if __has_include("RtTraceAndCompositeGlassCSBytecode.h")
#    include "RtTraceAndCompositeGlassCSBytecode.h"
#    define MVM_RT_BC_TraceAndCompositeGlassCS 1
#  endif
// RtFroxels.hlsl (6)
#  if __has_include("RtSmokeVolumeLightCSBytecode.h")
#    include "RtSmokeVolumeLightCSBytecode.h"
#    define MVM_RT_BC_SmokeVolumeLightCS 1
#  endif
#  if __has_include("RtBuildFroxelHiZCSBytecode.h")
#    include "RtBuildFroxelHiZCSBytecode.h"
#    define MVM_RT_BC_BuildFroxelHiZCS 1
#  endif
#  if __has_include("RtFroxelDensityCSBytecode.h")
#    include "RtFroxelDensityCSBytecode.h"
#    define MVM_RT_BC_FroxelDensityCS 1
#  endif
#  if __has_include("RtFroxelLightInjectCSBytecode.h")
#    include "RtFroxelLightInjectCSBytecode.h"
#    define MVM_RT_BC_FroxelLightInjectCS 1
#  endif
#  if __has_include("RtFroxelIntegrateCSBytecode.h")
#    include "RtFroxelIntegrateCSBytecode.h"
#    define MVM_RT_BC_FroxelIntegrateCS 1
#  endif
#  if __has_include("RtFroxelCompositeCSBytecode.h")
#    include "RtFroxelCompositeCSBytecode.h"
#    define MVM_RT_BC_FroxelCompositeCS 1
#  endif
// RtRainDebris.hlsl (6)
#  if __has_include("RtRainSimAndCullCSBytecode.h")
#    include "RtRainSimAndCullCSBytecode.h"
#    define MVM_RT_BC_RainSimAndCullCS 1
#  endif
#  if __has_include("RtRainTileBinCSBytecode.h")
#    include "RtRainTileBinCSBytecode.h"
#    define MVM_RT_BC_RainTileBinCS 1
#  endif
#  if __has_include("RtRainCompositeCSBytecode.h")
#    include "RtRainCompositeCSBytecode.h"
#    define MVM_RT_BC_RainCompositeCS 1
#  endif
#  if __has_include("RtDebrisSimAndEmitCSBytecode.h")
#    include "RtDebrisSimAndEmitCSBytecode.h"
#    define MVM_RT_BC_DebrisSimAndEmitCS 1
#  endif
#  if __has_include("RtDebrisTileBinCSBytecode.h")
#    include "RtDebrisTileBinCSBytecode.h"
#    define MVM_RT_BC_DebrisTileBinCS 1
#  endif
#  if __has_include("RtDebrisCompositeCSBytecode.h")
#    include "RtDebrisCompositeCSBytecode.h"
#    define MVM_RT_BC_DebrisCompositeCS 1
#  endif
// RtAiDenoiserPack.hlsl (4 — v19 DLSS-RR / FSR-RR input pack & re-composite)
#  if __has_include("RtPackDlssRrInputsCSBytecode.h")
#    include "RtPackDlssRrInputsCSBytecode.h"
#    define MVM_RT_BC_PackDlssRrInputsCS 1
#  endif
#  if __has_include("RtPackFsrRrInputsCSBytecode.h")
#    include "RtPackFsrRrInputsCSBytecode.h"
#    define MVM_RT_BC_PackFsrRrInputsCS 1
#  endif
#  if __has_include("RtCompositeFsrRrOutputCSBytecode.h")
#    include "RtCompositeFsrRrOutputCSBytecode.h"
#    define MVM_RT_BC_CompositeFsrRrOutputCS 1
#  endif
#  if __has_include("RtFinalizeDlssRrOutputCSBytecode.h")
#    include "RtFinalizeDlssRrOutputCSBytecode.h"
#    define MVM_RT_BC_FinalizeDlssRrOutputCS 1
#  endif
#endif

namespace Filmmaker::RtLighting {
namespace {

using Microsoft::WRL::ComPtr;

// Fixed general-heap descriptor counts inside RtDxrContext::BindlessHeap() (total <= 6144):
//   HdriSky(328) + MatOverride(144) + DirectLight(216) + ActorSkin(48 actors = 1650) +
//   Denoiser(28 dispatches = 1764) + GlobalIllum(612) + Reflections(432) + Volumetrics(576) +
//   Combine(60) = 5782
// Effects that `mirv_rt path` switches from ray tracing to live path tracing (rtPathMask in the UI state).
constexpr uint32_t kRtPathShadows            = 1u << 0;
constexpr uint32_t kRtPathGi                 = 1u << 1;
constexpr uint32_t kRtPathReflections        = 1u << 2;
constexpr uint32_t kPipelineMaxActors        = 48u; // ten players with their guns and gloves, plus bodies
constexpr uint32_t kPipelineDenoiserDispSlot = 28u; // SVGF records up to 21 passes a frame; running out overwrites live ones
constexpr uint32_t kPipelineVolDescsPerSlot  = 192u;
constexpr uint32_t kHdriDescCount            = RtHdriSky::kRequiredDescriptorCount;
constexpr uint32_t kMatOverrideDescCount     = RtMaterialOverridePass::kExternalScratchDescriptors * RT_FRAME_RING_SLOTS;
constexpr uint32_t kDirectDescCount          = kRtDirectDescPerSlot * RT_FRAME_RING_SLOTS;
constexpr uint32_t kActorDescCount           = RtActorSkinSystem::RequiredDescriptorCount(kPipelineMaxActors);
constexpr uint32_t kDenoiserDescCount        = RtDenoiserSystem::RequiredDescriptorCount(kPipelineDenoiserDispSlot);
constexpr uint32_t kGiDescCount              = kGiDescriptorsPerFrameSlot * RT_FRAME_RING_SLOTS;
constexpr uint32_t kReflDescCount            = RtReflections::kRequiredDescriptorsPerFrame * RT_FRAME_RING_SLOTS;
constexpr uint32_t kVolDescCount             = kPipelineVolDescsPerSlot * RT_FRAME_RING_SLOTS;
constexpr uint32_t kCombineDescsPerSlot      = 20u; // 4 disjoint passes x (4 SRVs + 1 UAV): [0]=unpack DiffuseAO, [1]=direct/merge/eevee, [2]=sun/offlineGi, [3]=Sync B StageDNativeMerge
constexpr uint32_t kCombineDescCount         = kCombineDescsPerSlot * RT_FRAME_RING_SLOTS;

static_assert(kHdriDescCount + kMatOverrideDescCount + kDirectDescCount + kActorDescCount +
              kDenoiserDescCount + kGiDescCount + kReflDescCount + kVolDescCount + kCombineDescCount
              <= RtDxrContext::kGeneralDescCapacity - 128u,
              "Unified BindlessHeap general descriptor budget exceeded");

// Embedded SM 5.1 compute shader:
//   mode 0: combines demodulated DirectDiffuse * DiffuseAlbedo + DirectSpecular (+ Emissive if flags!=0)
//   mode 1: raw unlit PBR G-Buffer albedo*AO + emissive view into litOpaqueHdr (for mirv_rt mode gbuffer)
//   mode 2: unpacks typeless R8G8B8A8_TYPELESS (_UNORM_SRGB) G-Buffer DiffuseAO -> typed linear RGBA16F
//   mode 3: additively composites denoised sun shadows onto litOpaqueHdr:
//           litOpaqueHdr += SunUnshadowedHdr(t0) * (hasStainedGlass ? denoisedSunTrans(t2).rgb : denoisedSunVis(t1).rrr)
//   mode 4: merges demodulated local-light DirectDiffuse (+ backlit SSS) with optional RTGI into SVGF diffuse input
//           with physically-correct AO applied ONLY to indirect GI (zero 1/AO crevice haloing, #323):
//           out.rgb = (hasGi ? gi(t2).rgb * ao(t0.a) : 0) + DirectDiffuse(t1).rgb; out.a = hasGi ? gi.a : 1.0
//   mode 5: additively composites offline multi-bounce diffuse GI onto litOpaqueHdr:
//           litOpaqueHdr += OfflineGi(t1).rgb * diffAo(t0).rgb * diffAo(t0).a
//   mode 6: Raster + GI ("Eevee") pure demodulated indirect bounce pack (0 on sky pixels):
//           out.rgb = isSky ? 0 : denoisedDiff(t1).rgb * diffAo(t0).rgb * diffAo(t0).a * g_params.x
//   mode 7: Sync B native Stage-D sky/glass/smoke/particle merge when Froxels are skipped:
//           t0=stageDSceneHdr, t1=gbufEmissive12, t2=rawDepth, t3=smokeAbsorbance, u0=compositeHdr
static const char kCombineDirectHdrHlsl[] = R"(
cbuffer CombineCB : register(b0) {
    uint2  g_dims;
    uint   g_mode;
    uint   g_flags;
    float4 g_params;
};
Texture2D<float4> g_diffuseAo  : register(t0);
Texture2D<float4> g_directDiff : register(t1);
Texture2D<float4> g_directSpec : register(t2);
Texture2D<float4> g_emissive   : register(t3);
RWTexture2D<float4> g_outHdr   : register(u0);
RWStructuredBuffer<float4> g_exposure : register(u1); // [0].x = last frame's automatic exposure (mode 7, flag 64 only)

float3 UncompressNativeHdr(float3 c, bool comp) {
    c = max(c, 0.0);
    float pk = max(max(c.r, c.g), c.b);
    return comp ? (c * rcp(max(1.0 - pk, 1e-4))) : c;
}

[numthreads(8, 8, 1)]
void Main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= g_dims.x || tid.y >= g_dims.y) return;
    int3 p = int3(tid.xy, 0);
    if (g_mode == 3u) {
        float3 sunUnsh = max(g_diffuseAo.Load(p).rgb, 0.0);
        float  vis     = saturate(g_directDiff.Load(p).r);
        float3 sunFac  = (g_flags != 0u) ? saturate(g_directSpec.Load(p).rgb) : float3(vis, vis, vis);
        float4 prev    = g_outHdr[tid.xy];
        g_outHdr[tid.xy] = float4(min(max(prev.rgb, 0.0) + sunUnsh * sunFac, 65000.0), prev.a);
        return;
    }
    if (g_mode == 7u) {
        if ((g_flags & 32u) == 0u) return;
        float rawD = g_directSpec.Load(p).r;
        bool isSky = ((g_flags & 1u) != 0u) ? (rawD <= 1e-6) : (rawD >= 1.0 - 1e-6);
        float3 stageDLin = UncompressNativeHdr(g_diffuseAo.Load(p).rgb, (g_flags & 2u) != 0u);
        if (isSky) {
            if ((g_flags & 4u) == 0u) {
                g_outHdr[tid.xy] = float4(min(stageDLin, 65000.0), 1.0);
            }
            return;
        }
        float tSmoke = 1.0;
        if ((g_flags & 8u) != 0u) {
            uint sw = 1u, sh = 1u;
            g_emissive.GetDimensions(sw, sh);
            int2 sp = clamp(int2((float2(tid.xy) + 0.5) * float2(sw, sh) / max(float2(g_dims), 1.0)),
                            int2(0, 0), int2(max(int(sw) - 1, 0), max(int(sh) - 1, 0)));
            tSmoke = exp(-max(g_emissive.Load(int3(sp, 0)).r, 0.0));
        }
        float4 prev = g_outHdr[tid.xy];
        if ((g_flags & 16u) != 0u) {
            // Eevee + RT Post/Sky: u0 carries pure GI bounce; stageDLin carries native direct+spec+glass+smoke.
            g_outHdr[tid.xy] = float4(min(stageDLin + max(prev.rgb, 0.0) * tSmoke, 65000.0), 1.0);
        } else {
            // General Hybrid / Full RT with Froxels skipped: preserve native translucents/particles/glass/smoke delta.
            float3 opaqueBase = max(g_directDiff.Load(p).rgb, 0.0);
            // CS2 already dimmed its own opaque picture by the same coverage, so take the dimmed one out.
            float3 deltaTrans = max(stageDLin - opaqueBase * tSmoke, 0.0);
            float3 merged = max(prev.rgb, 0.0) * tSmoke + deltaTrans;
            // Keep the flag test on its own: && reads both sides, and without the flag there is no buffer.
            [branch] if ((g_flags & 64u) != 0u) {
                // CS2 lit this see-through layer for its own fixed exposure. Ours opens up in dark rooms,
                // which turned dark stains and wires white, so take the difference back out of that layer.
                float exposure = g_exposure[0].x;
                float keep = exposure > 1e-4 ? clamp(g_params.x / exposure, 0.1, 4.0) : 1.0;
                merged += stageDLin * (keep - 1.0) * smoothstep(0.0, 0.15, 1.0 - tSmoke);
            }
            g_outHdr[tid.xy] = float4(clamp(merged, 0.0, 65000.0), 1.0);
        }
        return;
    }
    float4 diffAo = g_diffuseAo.Load(p);
    if (g_mode == 6u) {
        float rawD = g_directSpec.Load(p).r;
        bool isSky = ((g_flags & 1u) != 0u) ? (rawD <= 1e-6) : (rawD >= 1.0 - 1e-6);
        if ((g_flags & 2u) != 0u) {
            float vz = g_emissive.Load(p).r;
            if (!isfinite(vz) || vz <= 0.0 || vz >= 50000.0) isSky = true;
        }
        float giScale = max(g_params.x, 0.0);
        float3 irr = max(g_directDiff.Load(p).rgb, 0.0);
        if ((g_flags & 4u) != 0u) {
            // Path A Eevee indoor multi-bounce exposure compensation (#457 Fix 2 / #465 / #466):
            // CS2's fixed-exposure native post_process.vfx_ps stays locked to outdoor daylight (~1.0x)
            // instead of adapting +3 EV indoors like RtPostProcess. Smoothly lifts enclosed low-irradiance
            // bounce (strictly monotonic, hue-preserving, 0->0 black crevices) while staying exact 1.0x
            // identity for open-sky outdoor GI (irrLum >= 0.20 -> zero change on de_cache 01 & de_inferno 01).
            float irrLum = dot(irr, float3(0.2126, 0.7152, 0.0722));
            const float kRefLum = 0.20;
            if (irrLum > 1e-5 && irrLum < kRefLum) {
                float rawMult = pow(max(kRefLum / max(irrLum, 1e-5), 1.0), 0.80);
                float gate = smoothstep(0.00015, 0.0015, irrLum);
                float lift = 1.0 + gate * (min(rawMult, 36.0) - 1.0);
                irr *= lift;
            }
        }
        float3 giOut = isSky ? float3(0.0, 0.0, 0.0)
                             : (irr * max(diffAo.rgb, 0.0) * saturate(diffAo.a) * giScale);
        g_outHdr[tid.xy] = float4(min(giOut, 65000.0), isSky ? 0.0 : 1.0);
        return;
    }
    if (g_mode == 5u) {
        float3 giIrr = max(g_directDiff.Load(p).rgb, 0.0);
        float4 prev  = g_outHdr[tid.xy];
        g_outHdr[tid.xy] = float4(min(max(prev.rgb, 0.0) + giIrr * max(diffAo.rgb, 0.0) * saturate(diffAo.a), 65000.0), prev.a);
        return;
    }
    if (g_mode == 4u) {
        float  ao       = saturate(diffAo.a);
        float3 localD   = max(g_directDiff.Load(p).rgb, 0.0);
        float4 giSample = (g_flags != 0u) ? g_directSpec.Load(p) : float4(0.0, 0.0, 0.0, 1.0);
        float3 merged   = max(giSample.rgb, 0.0) * ao + localD;
        float  hitNorm  = (g_flags != 0u) ? giSample.a : 1.0;
        g_outHdr[tid.xy] = float4(min(merged, 65000.0), hitNorm);
        return;
    }
    if (g_mode == 2u) {
        g_outHdr[tid.xy] = float4(max(diffAo.rgb, 0.0), saturate(diffAo.a));
        return;
    }
    float3 emis   = (g_flags != 0u) ? max(g_emissive.Load(p).rgb, 0.0) : float3(0.0, 0.0, 0.0);
    float3 hdr;
    if (g_mode == 1u) {
        hdr = max(diffAo.rgb, 0.0) * (0.25 + 0.75 * saturate(diffAo.a)) + emis;
    } else {
        float3 dDiff = max(g_directDiff.Load(p).rgb, 0.0);
        float3 dSpec = max(g_directSpec.Load(p).rgb, 0.0);
        hdr = dDiff * max(diffAo.rgb, 0.0) + dSpec + emis;
    }
    g_outHdr[tid.xy] = float4(min(hdr, 65000.0), 1.0);
}
)";

struct RawBlob {
    const void* data = nullptr;
    size_t      size = 0;
    bool Valid() const { return data != nullptr && size > 0; }
};

struct ShaderDiskStore {
    std::unordered_map<std::string, std::vector<uint8_t>> blobs;

    bool TryLoadFile(const std::filesystem::path& dir, const char* entryName) {
        if (dir.empty() || !entryName) return false;
        const std::filesystem::path candidates[3] = {
            dir / (std::string(entryName) + ".cso"),
            dir / (std::string(entryName) + ".dxil"),
            dir / ("Rt" + std::string(entryName) + ".cso"),
        };
        for (const auto& p : candidates) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(p, ec)) continue;
            std::ifstream f(p, std::ios::binary | std::ios::ate);
            if (!f) continue;
            const std::streamoff sz = f.tellg();
            if (sz <= 0) continue;
            std::vector<uint8_t> bytes(static_cast<size_t>(sz));
            f.seekg(0, std::ios::beg);
            if (f.read(reinterpret_cast<char*>(bytes.data()), sz)) {
                blobs[entryName] = std::move(bytes);
                return true;
            }
        }
        return false;
    }

    RawBlob Resolve(const char* entryName, const void* builtinData, size_t builtinSize) const {
        if (entryName) {
            const auto it = blobs.find(entryName);
            if (it != blobs.end() && !it->second.empty()) {
                return {it->second.data(), it->second.size()};
            }
        }
        return {builtinData, builtinSize};
    }
};

#define MVM_RESOLVE_BLOB(store, entry) \
    [&]() -> RawBlob { \
        const void* d = nullptr; size_t s = 0; \
        MVM_BUILTIN_##entry(d, s); \
        return (store).Resolve(#entry, d, s); \
    }()

// Macro table mapping each compiled-in bytecode symbol (or nullptr when not yet generated)
#ifdef MVM_RT_BC_HillaireTransmittanceCS
#  define MVM_BUILTIN_HillaireTransmittanceCS(d, s) do { d = g_RtHillaireTransmittanceCS; s = sizeof(g_RtHillaireTransmittanceCS); } while (0)
#else
#  define MVM_BUILTIN_HillaireTransmittanceCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HillaireMultiScatterCS
#  define MVM_BUILTIN_HillaireMultiScatterCS(d, s) do { d = g_RtHillaireMultiScatterCS; s = sizeof(g_RtHillaireMultiScatterCS); } while (0)
#else
#  define MVM_BUILTIN_HillaireMultiScatterCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HillaireSkyViewCS
#  define MVM_BUILTIN_HillaireSkyViewCS(d, s) do { d = g_RtHillaireSkyViewCS; s = sizeof(g_RtHillaireSkyViewCS); } while (0)
#else
#  define MVM_BUILTIN_HillaireSkyViewCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HillaireBakeEquirectCS
#  define MVM_BUILTIN_HillaireBakeEquirectCS(d, s) do { d = g_RtHillaireBakeEquirectCS; s = sizeof(g_RtHillaireBakeEquirectCS); } while (0)
#else
#  define MVM_BUILTIN_HillaireBakeEquirectCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HdriDownsampleFp32CS
#  define MVM_BUILTIN_HdriDownsampleFp32CS(d, s) do { d = g_RtHdriDownsampleFp32CS; s = sizeof(g_RtHdriDownsampleFp32CS); } while (0)
#else
#  define MVM_BUILTIN_HdriDownsampleFp32CS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SunPeakReduceCS
#  define MVM_BUILTIN_SunPeakReduceCS(d, s) do { d = g_RtSunPeakReduceCS; s = sizeof(g_RtSunPeakReduceCS); } while (0)
#else
#  define MVM_BUILTIN_SunPeakReduceCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SunClusterCS
#  define MVM_BUILTIN_SunClusterCS(d, s) do { d = g_RtSunClusterCS; s = sizeof(g_RtSunClusterCS); } while (0)
#else
#  define MVM_BUILTIN_SunClusterCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SunSubtractAndQuantizeCS
#  define MVM_BUILTIN_SunSubtractAndQuantizeCS(d, s) do { d = g_RtSunSubtractAndQuantizeCS; s = sizeof(g_RtSunSubtractAndQuantizeCS); } while (0)
#else
#  define MVM_BUILTIN_SunSubtractAndQuantizeCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HdriBuildCdfRowCS
#  define MVM_BUILTIN_HdriBuildCdfRowCS(d, s) do { d = g_RtHdriBuildCdfRowCS; s = sizeof(g_RtHdriBuildCdfRowCS); } while (0)
#else
#  define MVM_BUILTIN_HdriBuildCdfRowCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HdriBuildCdfMarginalCS
#  define MVM_BUILTIN_HdriBuildCdfMarginalCS(d, s) do { d = g_RtHdriBuildCdfMarginalCS; s = sizeof(g_RtHdriBuildCdfMarginalCS); } while (0)
#else
#  define MVM_BUILTIN_HdriBuildCdfMarginalCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HdriPrefilterGgxCS
#  define MVM_BUILTIN_HdriPrefilterGgxCS(d, s) do { d = g_RtHdriPrefilterGgxCS; s = sizeof(g_RtHdriPrefilterGgxCS); } while (0)
#else
#  define MVM_BUILTIN_HdriPrefilterGgxCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HdriBrdfLutCS
#  define MVM_BUILTIN_HdriBrdfLutCS(d, s) do { d = g_RtHdriBrdfLutCS; s = sizeof(g_RtHdriBrdfLutCS); } while (0)
#else
#  define MVM_BUILTIN_HdriBrdfLutCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HdriIrradianceShCS
#  define MVM_BUILTIN_HdriIrradianceShCS(d, s) do { d = g_RtHdriIrradianceShCS; s = sizeof(g_RtHdriIrradianceShCS); } while (0)
#else
#  define MVM_BUILTIN_HdriIrradianceShCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_HillaireAerialLutCS
#  define MVM_BUILTIN_HillaireAerialLutCS(d, s) do { d = g_RtHillaireAerialLutCS; s = sizeof(g_RtHillaireAerialLutCS); } while (0)
#else
#  define MVM_BUILTIN_HillaireAerialLutCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SkyBackdropCS
#  define MVM_BUILTIN_SkyBackdropCS(d, s) do { d = g_RtSkyBackdropCS; s = sizeof(g_RtSkyBackdropCS); } while (0)
#else
#  define MVM_BUILTIN_SkyBackdropCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_CloudLayerCS
#  define MVM_BUILTIN_CloudLayerCS(d, s) do { d = g_RtCloudLayerCS; s = sizeof(g_RtCloudLayerCS); } while (0)
#else
#  define MVM_BUILTIN_CloudLayerCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_CloudNoiseShapeCS
#  define MVM_BUILTIN_CloudNoiseShapeCS(d, s) do { d = g_RtCloudNoiseShapeCS; s = sizeof(g_RtCloudNoiseShapeCS); } while (0)
#else
#  define MVM_BUILTIN_CloudNoiseShapeCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_CloudNoiseDetailCS
#  define MVM_BUILTIN_CloudNoiseDetailCS(d, s) do { d = g_RtCloudNoiseDetailCS; s = sizeof(g_RtCloudNoiseDetailCS); } while (0)
#else
#  define MVM_BUILTIN_CloudNoiseDetailCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_LuminanceHistogramCS
#  define MVM_BUILTIN_LuminanceHistogramCS(d, s) do { d = g_RtLuminanceHistogramCS; s = sizeof(g_RtLuminanceHistogramCS); } while (0)
#else
#  define MVM_BUILTIN_LuminanceHistogramCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_ExposureAdaptCS
#  define MVM_BUILTIN_ExposureAdaptCS(d, s) do { d = g_RtExposureAdaptCS; s = sizeof(g_RtExposureAdaptCS); } while (0)
#else
#  define MVM_BUILTIN_ExposureAdaptCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_BloomPrefilterKarisCS
#  define MVM_BUILTIN_BloomPrefilterKarisCS(d, s) do { d = g_RtBloomPrefilterKarisCS; s = sizeof(g_RtBloomPrefilterKarisCS); } while (0)
#else
#  define MVM_BUILTIN_BloomPrefilterKarisCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_BloomDownsampleCS
#  define MVM_BUILTIN_BloomDownsampleCS(d, s) do { d = g_RtBloomDownsampleCS; s = sizeof(g_RtBloomDownsampleCS); } while (0)
#else
#  define MVM_BUILTIN_BloomDownsampleCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_BloomUpsampleTentCS
#  define MVM_BUILTIN_BloomUpsampleTentCS(d, s) do { d = g_RtBloomUpsampleTentCS; s = sizeof(g_RtBloomUpsampleTentCS); } while (0)
#else
#  define MVM_BUILTIN_BloomUpsampleTentCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_TonemapAndGradeCS
#  define MVM_BUILTIN_TonemapAndGradeCS(d, s) do { d = g_RtTonemapAndGradeCS; s = sizeof(g_RtTonemapAndGradeCS); } while (0)
#else
#  define MVM_BUILTIN_TonemapAndGradeCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_MaterialOverrideCS
#  define MVM_BUILTIN_MaterialOverrideCS(d, s) do { d = g_RtMaterialOverrideCS; s = sizeof(g_RtMaterialOverrideCS); } while (0)
#else
#  define MVM_BUILTIN_MaterialOverrideCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_VmExposureProbeCS
#  define MVM_BUILTIN_VmExposureProbeCS(d, s) do { d = g_RtVmExposureProbeCS; s = sizeof(g_RtVmExposureProbeCS); } while (0)
#else
#  define MVM_BUILTIN_VmExposureProbeCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SkinActorsCS
#  define MVM_BUILTIN_SkinActorsCS(d, s) do { d = g_RtSkinActorsCS; s = sizeof(g_RtSkinActorsCS); } while (0)
#else
#  define MVM_BUILTIN_SkinActorsCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_CopyPrevVertsCS
#  define MVM_BUILTIN_CopyPrevVertsCS(d, s) do { d = g_RtCopyPrevVertsCS; s = sizeof(g_RtCopyPrevVertsCS); } while (0)
#else
#  define MVM_BUILTIN_CopyPrevVertsCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_UnpackViewmodelCS
#  define MVM_BUILTIN_UnpackViewmodelCS(d, s) do { d = g_RtUnpackViewmodelCS; s = sizeof(g_RtUnpackViewmodelCS); } while (0)
#else
#  define MVM_BUILTIN_UnpackViewmodelCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_Tier1ActorVelocityVS
#  define MVM_BUILTIN_Tier1ActorVelocityVS(d, s) do { d = g_RtTier1ActorVelocityVS; s = sizeof(g_RtTier1ActorVelocityVS); } while (0)
#else
#  define MVM_BUILTIN_Tier1ActorVelocityVS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_Tier1ActorVelocityPS
#  define MVM_BUILTIN_Tier1ActorVelocityPS(d, s) do { d = g_RtTier1ActorVelocityPS; s = sizeof(g_RtTier1ActorVelocityPS); } while (0)
#else
#  define MVM_BUILTIN_Tier1ActorVelocityPS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_PackNrdNormalRoughnessCS
#  define MVM_BUILTIN_PackNrdNormalRoughnessCS(d, s) do { d = g_RtPackNrdNormalRoughnessCS; s = sizeof(g_RtPackNrdNormalRoughnessCS); } while (0)
#else
#  define MVM_BUILTIN_PackNrdNormalRoughnessCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SvgfShadowTemporalCS
#  define MVM_BUILTIN_SvgfShadowTemporalCS(d, s) do { d = g_RtSvgfShadowTemporalCS; s = sizeof(g_RtSvgfShadowTemporalCS); } while (0)
#else
#  define MVM_BUILTIN_SvgfShadowTemporalCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SvgfShadowAtrousCS
#  define MVM_BUILTIN_SvgfShadowAtrousCS(d, s) do { d = g_RtSvgfShadowAtrousCS; s = sizeof(g_RtSvgfShadowAtrousCS); } while (0)
#else
#  define MVM_BUILTIN_SvgfShadowAtrousCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SvgfDiffuseTemporalCS
#  define MVM_BUILTIN_SvgfDiffuseTemporalCS(d, s) do { d = g_RtSvgfDiffuseTemporalCS; s = sizeof(g_RtSvgfDiffuseTemporalCS); } while (0)
#else
#  define MVM_BUILTIN_SvgfDiffuseTemporalCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SvgfSpecularTemporalCS
#  define MVM_BUILTIN_SvgfSpecularTemporalCS(d, s) do { d = g_RtSvgfSpecularTemporalCS; s = sizeof(g_RtSvgfSpecularTemporalCS); } while (0)
#else
#  define MVM_BUILTIN_SvgfSpecularTemporalCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SvgfAtrousCS
#  define MVM_BUILTIN_SvgfAtrousCS(d, s) do { d = g_RtSvgfAtrousCS; s = sizeof(g_RtSvgfAtrousCS); } while (0)
#else
#  define MVM_BUILTIN_SvgfAtrousCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SvgfCompositeHdrCS
#  define MVM_BUILTIN_SvgfCompositeHdrCS(d, s) do { d = g_RtSvgfCompositeHdrCS; s = sizeof(g_RtSvgfCompositeHdrCS); } while (0)
#else
#  define MVM_BUILTIN_SvgfCompositeHdrCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_OfflineAccumChunkCS
#  define MVM_BUILTIN_OfflineAccumChunkCS(d, s) do { d = g_RtOfflineAccumChunkCS; s = sizeof(g_RtOfflineAccumChunkCS); } while (0)
#else
#  define MVM_BUILTIN_OfflineAccumChunkCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_ShutterAccumSubframeCS
#  define MVM_BUILTIN_ShutterAccumSubframeCS(d, s) do { d = g_RtShutterAccumSubframeCS; s = sizeof(g_RtShutterAccumSubframeCS); } while (0)
#else
#  define MVM_BUILTIN_ShutterAccumSubframeCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_ShutterResolveCS
#  define MVM_BUILTIN_ShutterResolveCS(d, s) do { d = g_RtShutterResolveCS; s = sizeof(g_RtShutterResolveCS); } while (0)
#else
#  define MVM_BUILTIN_ShutterResolveCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_BuildHiZCS
#  define MVM_BUILTIN_BuildHiZCS(d, s) do { d = g_RtBuildHiZCS; s = sizeof(g_RtBuildHiZCS); } while (0)
#else
#  define MVM_BUILTIN_BuildHiZCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_ClassifyAndSsrCS
#  define MVM_BUILTIN_ClassifyAndSsrCS(d, s) do { d = g_RtClassifyAndSsrCS; s = sizeof(g_RtClassifyAndSsrCS); } while (0)
#else
#  define MVM_BUILTIN_ClassifyAndSsrCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_PrepareIndirectCS
#  define MVM_BUILTIN_PrepareIndirectCS(d, s) do { d = g_RtPrepareIndirectCS; s = sizeof(g_RtPrepareIndirectCS); } while (0)
#else
#  define MVM_BUILTIN_PrepareIndirectCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_TraceReflectionsCS
#  define MVM_BUILTIN_TraceReflectionsCS(d, s) do { d = g_RtTraceReflectionsCS; s = sizeof(g_RtTraceReflectionsCS); } while (0)
#else
#  define MVM_BUILTIN_TraceReflectionsCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_ResolveReflectionsCS
#  define MVM_BUILTIN_ResolveReflectionsCS(d, s) do { d = g_RtResolveReflectionsCS; s = sizeof(g_RtResolveReflectionsCS); } while (0)
#else
#  define MVM_BUILTIN_ResolveReflectionsCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_ScanGlassTilesCS
#  define MVM_BUILTIN_ScanGlassTilesCS(d, s) do { d = g_RtScanGlassTilesCS; s = sizeof(g_RtScanGlassTilesCS); } while (0)
#else
#  define MVM_BUILTIN_ScanGlassTilesCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_PrepareGlassIndirectCS
#  define MVM_BUILTIN_PrepareGlassIndirectCS(d, s) do { d = g_RtPrepareGlassIndirectCS; s = sizeof(g_RtPrepareGlassIndirectCS); } while (0)
#else
#  define MVM_BUILTIN_PrepareGlassIndirectCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_TraceAndCompositeGlassCS
#  define MVM_BUILTIN_TraceAndCompositeGlassCS(d, s) do { d = g_RtTraceAndCompositeGlassCS; s = sizeof(g_RtTraceAndCompositeGlassCS); } while (0)
#else
#  define MVM_BUILTIN_TraceAndCompositeGlassCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_SmokeVolumeLightCS
#  define MVM_BUILTIN_SmokeVolumeLightCS(d, s) do { d = g_RtSmokeVolumeLightCS; s = sizeof(g_RtSmokeVolumeLightCS); } while (0)
#else
#  define MVM_BUILTIN_SmokeVolumeLightCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_BuildFroxelHiZCS
#  define MVM_BUILTIN_BuildFroxelHiZCS(d, s) do { d = g_RtBuildFroxelHiZCS; s = sizeof(g_RtBuildFroxelHiZCS); } while (0)
#else
#  define MVM_BUILTIN_BuildFroxelHiZCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_FroxelDensityCS
#  define MVM_BUILTIN_FroxelDensityCS(d, s) do { d = g_RtFroxelDensityCS; s = sizeof(g_RtFroxelDensityCS); } while (0)
#else
#  define MVM_BUILTIN_FroxelDensityCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_FroxelLightInjectCS
#  define MVM_BUILTIN_FroxelLightInjectCS(d, s) do { d = g_RtFroxelLightInjectCS; s = sizeof(g_RtFroxelLightInjectCS); } while (0)
#else
#  define MVM_BUILTIN_FroxelLightInjectCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_FroxelIntegrateCS
#  define MVM_BUILTIN_FroxelIntegrateCS(d, s) do { d = g_RtFroxelIntegrateCS; s = sizeof(g_RtFroxelIntegrateCS); } while (0)
#else
#  define MVM_BUILTIN_FroxelIntegrateCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_FroxelCompositeCS
#  define MVM_BUILTIN_FroxelCompositeCS(d, s) do { d = g_RtFroxelCompositeCS; s = sizeof(g_RtFroxelCompositeCS); } while (0)
#else
#  define MVM_BUILTIN_FroxelCompositeCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_RainSimAndCullCS
#  define MVM_BUILTIN_RainSimAndCullCS(d, s) do { d = g_RtRainSimAndCullCS; s = sizeof(g_RtRainSimAndCullCS); } while (0)
#else
#  define MVM_BUILTIN_RainSimAndCullCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_RainTileBinCS
#  define MVM_BUILTIN_RainTileBinCS(d, s) do { d = g_RtRainTileBinCS; s = sizeof(g_RtRainTileBinCS); } while (0)
#else
#  define MVM_BUILTIN_RainTileBinCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_RainCompositeCS
#  define MVM_BUILTIN_RainCompositeCS(d, s) do { d = g_RtRainCompositeCS; s = sizeof(g_RtRainCompositeCS); } while (0)
#else
#  define MVM_BUILTIN_RainCompositeCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_DebrisSimAndEmitCS
#  define MVM_BUILTIN_DebrisSimAndEmitCS(d, s) do { d = g_RtDebrisSimAndEmitCS; s = sizeof(g_RtDebrisSimAndEmitCS); } while (0)
#else
#  define MVM_BUILTIN_DebrisSimAndEmitCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_DebrisTileBinCS
#  define MVM_BUILTIN_DebrisTileBinCS(d, s) do { d = g_RtDebrisTileBinCS; s = sizeof(g_RtDebrisTileBinCS); } while (0)
#else
#  define MVM_BUILTIN_DebrisTileBinCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_DebrisCompositeCS
#  define MVM_BUILTIN_DebrisCompositeCS(d, s) do { d = g_RtDebrisCompositeCS; s = sizeof(g_RtDebrisCompositeCS); } while (0)
#else
#  define MVM_BUILTIN_DebrisCompositeCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_PackDlssRrInputsCS
#  define MVM_BUILTIN_PackDlssRrInputsCS(d, s) do { d = g_RtPackDlssRrInputsCS; s = sizeof(g_RtPackDlssRrInputsCS); } while (0)
#else
#  define MVM_BUILTIN_PackDlssRrInputsCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_PackFsrRrInputsCS
#  define MVM_BUILTIN_PackFsrRrInputsCS(d, s) do { d = g_RtPackFsrRrInputsCS; s = sizeof(g_RtPackFsrRrInputsCS); } while (0)
#else
#  define MVM_BUILTIN_PackFsrRrInputsCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_CompositeFsrRrOutputCS
#  define MVM_BUILTIN_CompositeFsrRrOutputCS(d, s) do { d = g_RtCompositeFsrRrOutputCS; s = sizeof(g_RtCompositeFsrRrOutputCS); } while (0)
#else
#  define MVM_BUILTIN_CompositeFsrRrOutputCS(d, s) do {} while (0)
#endif
#ifdef MVM_RT_BC_FinalizeDlssRrOutputCS
#  define MVM_BUILTIN_FinalizeDlssRrOutputCS(d, s) do { d = g_RtFinalizeDlssRrOutputCS; s = sizeof(g_RtFinalizeDlssRrOutputCS); } while (0)
#else
#  define MVM_BUILTIN_FinalizeDlssRrOutputCS(d, s) do {} while (0)
#endif

static std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

static std::vector<std::string> SplitArgs(const char* args) {
    std::vector<std::string> out;
    if (!args) return out;
    const char* p = args;
    while (*p) {
        while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (!*p) break;
        std::string tok;
        if (*p == '"' || *p == '\'') {
            const char q = *p++;
            while (*p && *p != q) tok.push_back(*p++);
            if (*p == q) ++p;
        } else {
            while (*p && !std::isspace(static_cast<unsigned char>(*p))) tok.push_back(*p++);
        }
        out.push_back(std::move(tok));
    }
    return out;
}

static std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

static bool ParseFloat(const std::string& s, float& out) {
    char* end = nullptr;
    const float v = std::strtof(s.c_str(), &end);
    if (!end || end == s.c_str() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

static std::filesystem::path DefaultModuleDir() {
    wchar_t modPath[MAX_PATH]{};
    HMODULE hm = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&DefaultModuleDir), &hm) &&
        GetModuleFileNameW(hm, modPath, MAX_PATH) > 0) {
        return std::filesystem::path(modPath).parent_path();
    }
    return {};
}

static std::filesystem::path DefaultShaderDir() {
    const std::filesystem::path modDir = DefaultModuleDir();
    if (!modDir.empty()) {
        return modDir / L"rt_shaders";
    }
    return std::filesystem::path(L"rt_shaders");
}

static bool AreCopyCompatibleFormats(DXGI_FORMAT srcFmt, DXGI_FORMAT dstFmt) noexcept {
    if (srcFmt == dstFmt) return true;
    if (dstFmt == DXGI_FORMAT_R16G16B16A16_FLOAT && srcFmt == DXGI_FORMAT_R16G16B16A16_TYPELESS) return true;
    if (dstFmt == DXGI_FORMAT_R32_FLOAT && srcFmt == DXGI_FORMAT_R32_TYPELESS) return true;
    if (dstFmt == DXGI_FORMAT_R16_FLOAT && srcFmt == DXGI_FORMAT_R16_TYPELESS) return true;
    return false;
}

static bool CopyD3D11ToSharedIfNeeded(ID3D11DeviceContext* ctx, ID3D11Texture2D* src, ID3D11Texture2D* dst) {
    if (!ctx || !src || !dst) return false;
    D3D11_TEXTURE2D_DESC sd{}, dd{};
    src->GetDesc(&sd);
    dst->GetDesc(&dd);
    if (sd.Width == dd.Width && sd.Height == dd.Height && AreCopyCompatibleFormats(sd.Format, dd.Format)) {
        if (sd.SampleDesc.Count > 1u) {
            ctx->ResolveSubresource(dst, 0u, src, 0u, dd.Format);
        } else {
            ctx->CopyResource(dst, src);
        }
        return true;
    }
    return false;
}

static bool IsDisplayTonemapOutputFormat(DXGI_FORMAT fmt) noexcept {
    return fmt == DXGI_FORMAT_R8G8B8A8_UNORM ||
           fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
           fmt == DXGI_FORMAT_R10G10B10A2_UNORM ||
           fmt == DXGI_FORMAT_R10G10B10A2_TYPELESS;
}

// Verifies RTV[0] is CS2's final full-res display tonemap output (matching
// EnvironmentNativeMaterial.cpp:924-934 & RenderSystemDX11Hooks.cpp:5131-5133) so an earlier
// post_process.vfx_ps bloom/luma pre-pass into a half-res or FP16 HDR scratch target can never
// hijack Path A InjectEeveeGi and prematurely latch g_RtTonemapInterceptedThisPresent (#452).
static bool IsDisplayTonemapTarget(
    ID3D11DeviceContext* ctx,
    uint32_t expectedW,
    uint32_t expectedH)
{
    if (!ctx || expectedW == 0u || expectedH == 0u) return false;
    ComPtr<ID3D11RenderTargetView> rtv0;
    ctx->OMGetRenderTargets(1u, &rtv0, nullptr);
    if (!rtv0) return false;
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rtv0->GetDesc(&rd);
    ComPtr<ID3D11Resource> res;
    rtv0->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (!res || FAILED(res.As(&tex)) || !tex) return false;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    const DXGI_FORMAT effFmt = (rd.Format != DXGI_FORMAT_UNKNOWN) ? rd.Format : td.Format;
    // Allow td.Width >= expectedW so both 100% native and FSR < 100% upscaled display targets pass
    // while strictly rejecting half-res bloom/luma pre-passes and FP16/R11G11B10 HDR targets.
    return td.ArraySize == 1u &&
           td.Width >= expectedW &&
           td.Height >= expectedH &&
           IsDisplayTonemapOutputFormat(effFmt);
}

static bool IsSceneHdrCandidateFormat(DXGI_FORMAT fmt) noexcept {
    return fmt == DXGI_FORMAT_R16G16B16A16_TYPELESS ||
           fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ||
           fmt == DXGI_FORMAT_R11G11B10_FLOAT ||
           fmt == DXGI_FORMAT_R16G16B16A16_UNORM ||
           fmt == DXGI_FORMAT_R10G10B10A2_UNORM;
}

// Probes CS2's post_process.vfx_ps input HDR SRV at PS t12 FIRST (EnvironmentNativeMaterial.cpp:918),
// falling back across PS t0..t15 for the matching 1x (width x height) HDR texture.
static bool FindPostProcessSceneHdrSrv(
    ID3D11DeviceContext* ctx,
    uint32_t expectedW,
    uint32_t expectedH,
    ID3D11Texture2D* callerHintTex,
    ComPtr<ID3D11Texture2D>& outTex,
    ComPtr<ID3D11ShaderResourceView>& outSrv,
    uint32_t& outSlot)
{
    outTex.Reset();
    outSrv.Reset();
    outSlot = 12u;
    if (!ctx || expectedW == 0u || expectedH == 0u) return false;

    auto checkSrv = [&](ID3D11ShaderResourceView* srv, ComPtr<ID3D11Texture2D>& texOut) -> bool {
        if (!srv) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        srv->GetDesc(&sd);
        if (sd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return false;
        ComPtr<ID3D11Resource> res;
        srv->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        if (!res || FAILED(res.As(&tex)) || !tex) return false;
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        if (td.Width != expectedW || td.Height != expectedH ||
            td.SampleDesc.Count != 1u || td.ArraySize != 1u ||
            !IsSceneHdrCandidateFormat(td.Format)) {
            return false;
        }
        texOut = std::move(tex);
        return true;
    };

    // 1. Canonical CS2 post_process.vfx_ps HDR input is PS t12.
    {
        ComPtr<ID3D11ShaderResourceView> srv12;
        ctx->PSGetShaderResources(12u, 1u, &srv12);
        ComPtr<ID3D11Texture2D> tex12;
        if (checkSrv(srv12.Get(), tex12)) {
            outTex = std::move(tex12);
            outSrv = std::move(srv12);
            outSlot = 12u;
            return true;
        }
    }

    // 2. Fallback scan across PS t0..t15 (preferring callerHintTex match first).
    ID3D11ShaderResourceView* rawSrvs[16]{};
    ctx->PSGetShaderResources(0u, 16u, rawSrvs);
    bool found = false;
    if (callerHintTex) {
        for (uint32_t i = 0u; i < 16u; ++i) {
            ComPtr<ID3D11Texture2D> tex;
            if (checkSrv(rawSrvs[i], tex) && tex.Get() == callerHintTex) {
                outTex = std::move(tex);
                outSrv = rawSrvs[i];
                outSlot = i;
                found = true;
                break;
            }
        }
    }
    if (!found) {
        for (uint32_t i = 0u; i < 16u; ++i) {
            ComPtr<ID3D11Texture2D> tex;
            if (checkSrv(rawSrvs[i], tex)) {
                outTex = std::move(tex);
                outSrv = rawSrvs[i];
                outSlot = i;
                found = true;
                break;
            }
        }
    }
    for (uint32_t i = 0u; i < 16u; ++i) {
        if (rawSrvs[i]) rawSrvs[i]->Release();
    }
    return found;
}

static uint32_t ComputeEffectiveGiSpp(uint32_t engineMode, uint32_t qualityPreset, uint32_t userOverride) noexcept {
    if (userOverride >= 1u && userOverride <= 4u) return userOverride;
    if (engineMode == RT_ENGINE_RASTER_GI) return 2u;
    if (qualityPreset == RT_QUALITY_PERF) return 1u;
    if (qualityPreset == RT_QUALITY_HIGH) return 3u;
    return 2u;
}

// Local copy of WKPDID_D3DDebugObjectName to avoid requiring dxguid.lib.
static constexpr GUID kD3dDebugObjectNameGuid = {
    0x429b8c22u, 0x9188u, 0x4b0cu, {0x87u, 0x42u, 0xacu, 0xb0u, 0xbfu, 0x85u, 0xc2u, 0x00u}
};

static void ReadD3D11DebugName(ID3D11DeviceChild* obj, char* outBuf, size_t cap) {
    if (!outBuf || cap == 0u) return;
    outBuf[0] = '\0';
    if (!obj) return;
    UINT sz = static_cast<UINT>(cap - 1u);
    if (SUCCEEDED(obj->GetPrivateData(kD3dDebugObjectNameGuid, &sz, outBuf)) && sz > 0u) {
        const size_t n = (std::min)(static_cast<size_t>(sz), cap - 1u);
        outBuf[n] = '\0';
    }
}

static bool IsZeroOrIdentityMatrix(const RtFloat4x4& mat) {
    float absSum = 0.0f;
    float idDiff = 0.0f;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const float v = mat.m[r][c];
            absSum += std::fabs(v);
            idDiff += std::fabs(v - ((r == c) ? 1.0f : 0.0f));
        }
    }
    return absSum < 1e-6f || idDiff < 1e-6f;
}

static bool TryInvert4x4(const RtFloat4x4& in, RtFloat4x4& out) {
    double a[4][8]{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            a[r][c] = static_cast<double>(in.m[r][c]);
            a[r][c + 4] = (r == c) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        double maxAbs = std::fabs(a[col][col]);
        for (int r = col + 1; r < 4; ++r) {
            const double v = std::fabs(a[r][col]);
            if (v > maxAbs) { maxAbs = v; pivot = r; }
        }
        if (!(maxAbs > 1e-12) || !std::isfinite(maxAbs)) return false;
        if (pivot != col) {
            for (int c = 0; c < 8; ++c) std::swap(a[col][c], a[pivot][c]);
        }
        const double invPiv = 1.0 / a[col][col];
        for (int c = 0; c < 8; ++c) a[col][c] *= invPiv;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double f = a[r][col];
            for (int c = 0; c < 8; ++c) a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const double v = a[r][c + 4];
            if (!std::isfinite(v)) return false;
            out.m[r][c] = static_cast<float>(v);
        }
    }
    return true;
}

struct OpenedSharedTex {
    HANDLE handle = nullptr;
    ComPtr<ID3D12Resource> res;

    bool NeedsReplace(HANDLE h) const {
        return res != nullptr && h != handle;
    }

    bool Sync(ID3D12Device* dev, HANDLE h) {
        if (h == handle && (h == nullptr || res != nullptr)) return res != nullptr;
        res.Reset();
        handle = h;
        if (!dev || !h) return false;
        if (FAILED(dev->OpenSharedHandle(h, IID_PPV_ARGS(&res)))) {
            res.Reset();
            handle = nullptr;
            return false;
        }
        return true;
    }

    void Reset() {
        res.Reset();
        handle = nullptr;
    }
};

// Lightweight PIX/DRED UTF-16LE event scope (PIX_EVENT_UNICODE_VERSION = 0) so DRED
// breadcrumb contexts report exact Sync A / Sync B pass names with zero pix3.h dependency.
struct ScopedDredEvent {
    ID3D12GraphicsCommandList* cmd = nullptr;
    ScopedDredEvent(ID3D12GraphicsCommandList* c, const wchar_t* label) : cmd(c) {
        if (cmd && label) {
            size_t len = 0u;
            while (label[len] != L'\0') ++len;
            cmd->BeginEvent(0u, label, static_cast<UINT>((len + 1u) * sizeof(wchar_t)));
        }
    }
    ~ScopedDredEvent() {
        if (cmd) cmd->EndEvent();
    }
    ScopedDredEvent(const ScopedDredEvent&) = delete;
    ScopedDredEvent& operator=(const ScopedDredEvent&) = delete;
};

bool MatricesNearEqual(const RtFloat4x4& a, const RtFloat4x4& b, float eps = 1e-5f) {
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (std::fabs(a.m[r][c] - b.m[r][c]) > eps) return false;
        }
    }
    return true;
}

const char* TonemapOperatorName(uint32_t op) noexcept {
    switch (op) {
    case RT_TONEMAP_AGX_BASE:    return "agx";
    case RT_TONEMAP_AGX_PUNCHY:  return "agx_punchy";
    case RT_TONEMAP_ACES:        return "aces";
    case RT_TONEMAP_PBR_NEUTRAL: return "neutral";
    default:                     return "agx_punchy";
    }
}

const char* ShutterKernelName(RtShutterKernel k) noexcept {
    switch (k) {
    case RtShutterKernel::Box:       return "box";
    case RtShutterKernel::Tent:      return "tent";
    case RtShutterKernel::Trapezoid: return "trapezoid";
    default:                         return "tent";
    }
}

std::string JsonEscapeString(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8u);
    for (unsigned char ch : in) {
        switch (ch) {
        case '\"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if (ch >= 0x20u) out.push_back(static_cast<char>(ch));
            break;
        }
    }
    return out;
}

} // namespace

// ============================================================================
// RtLightingPipeline::Impl
// ============================================================================
struct RtLightingPipeline::Impl {
    // Core devices
    ComPtr<ID3D11Device> d3d11Device;
    std::wstring         shaderDirW;
    ShaderDiskStore      diskShaders;

    // Owned 11 subsystems (Phases 0-4)
    RtDxrContext           dxr;
    RtRayScene             rayScene;
    RtGBuffer              gbuffer;
    RtHdriSky              hdriSky;
    RtDisplayBlit          displayBlit;
    RtMaterialOverrideState matOverrideState;
    RtMaterialOverridePass matOverridePass;
    RtDirectLightPass      directLight;
    RtActorSkinSystem      actorSkin;
    RtDenoiserSystem       denoiser;
    RtAiDenoiser           aiDenoiser;
    RtGlobalIllum          globalIllum;
    RtReflections          reflections;
    RtVolumetrics          volumetrics;

    // Unified general descriptor heap bases inside RtDxrContext::BindlessHeap()
    uint32_t hdriDescBase        = RT_INVALID_INDEX;
    uint32_t matOverrideDescBase = RT_INVALID_INDEX;
    uint32_t directDescBase      = RT_INVALID_INDEX;
    uint32_t actorDescBase       = RT_INVALID_INDEX;
    uint32_t denoiserDescBase    = RT_INVALID_INDEX;
    uint32_t giDescBase          = RT_INVALID_INDEX;
    uint32_t reflDescBase        = RT_INVALID_INDEX;
    uint32_t volDescBase         = RT_INVALID_INDEX;
    uint32_t combineDescBase     = RT_INVALID_INDEX;

    // Embedded SM 5.1 combine pass (DirectDiffuse*Albedo + DirectSpecular -> combinedDirectHdr; also GBuffer preview)
    ComPtr<ID3D12RootSignature> combineRootSig;
    ComPtr<ID3D12PipelineState> combinePso;

    // Imported D3D11 -> DX12 shared G-Buffer handles (cached by HANDLE)
    OpenedSharedTex gbufViewZ12;
    OpenedSharedTex gbufNormalRough12;
    OpenedSharedTex gbufDiffuseAo12;
    OpenedSharedTex gbufSpecF0Metal12;
    OpenedSharedTex gbufEmissive12;
    OpenedSharedTex gbufMatMetaNg12;
    OpenedSharedTex gbufRawDepth12;
    OpenedSharedTex gbufMotionVec12;

    // Imported D3D11 -> DX12 shared GlassGBuffer handles (cached by HANDLE)
    OpenedSharedTex glassDepth12;
    OpenedSharedTex glassTintOpacity12;
    OpenedSharedTex glassNormalRough12;
    OpenedSharedTex glassMotion12;

    // Shared interop Texture2D surfaces owned by RtDxrContext
    SharedTexture2D stageDSceneHdr;        // RGBA16F D3D11 -> DX12 Stage D HDR
    SharedTexture2D stageDSmokeAbsorb;     // R32_FLOAT D3D11 -> DX12 MBOIT b0
    SharedTexture2D postOutputShared;      // R10G10B10A2_UNORM DX12 -> D3D11 DisplayBlit
    SharedTexture2D linearHdrExportShared; // Demand-allocated 1x RGBA16F pre-tonemap EXR tee (0 MiB idle)
    SharedTexture2D eeveeGiShared;         // Demand-allocated 1x RGBA16F DX12 -> D3D11 Eevee GI bounce (0 MiB idle)

    // Cached D3D11 SRV wrapper when caller passes raw smokeAbsorbanceTex without SRV (Eevee Path A)
    ComPtr<ID3D11Texture2D>          cachedSmokeAbsTex;
    ComPtr<ID3D11ShaderResourceView> cachedSmokeAbsSrv;

    // Demand-allocated DX12 Tier-1 dynamic actor velocity targets (#340 §5, 0 MiB & 0 ms while paused)
    PrivateTexture2D            dynMvTarget;       // R16G16_FLOAT ALLOW_RENDER_TARGET
    PrivateTexture2D            dynMatMetaTarget;  // R32_UINT ALLOW_UNORDERED_ACCESS
    ComPtr<ID3D12DescriptorHeap> dynMvRtvHeap;
    D3D12_CPU_DESCRIPTOR_HANDLE  dynMvRtvHandle{};

    // Private DX12 resolution-dependent intermediate textures
    PrivateTexture2D gbufDiffuseAoLinear; // RGBA16F linear unpacked from typeless R8G8B8A8_TYPELESS G-Buffer DiffuseAO
    PrivateTexture2D combinedDirectHdr;   // RGBA16F modulated DirectDiffuse*Albedo + DirectSpecular
    PrivateTexture2D litOpaqueHdr;        // RGBA16F strictly UNFOGGED across Sync A & Stage D
    PrivateTexture2D prevLitHdr;          // RGBA16F previous frame for Hi-Z SSR
    PrivateTexture2D compositeHdr;        // RGBA16F Sync B post-glass/froxel/rain pre-tonemap HDR
    PrivateTexture2D postOutputPrivate;   // R10G10B10A2_UNORM UAV target for RtHdriSky::RecordPostProcess -> CopyPrivateToShared
    PrivateTexture2D nrdBaseNormRough;    // R10G10B10A2_UNORM packed NRD base normals
    PrivateTexture2D denoisedDiff;        // RGBA16F denoised diffuse GI
    PrivateTexture2D denoisedSpec;        // RGBA16F denoised specular
    PrivateTexture2D denoisedSunVis;      // R16_FLOAT denoised sun visibility
    PrivateTexture2D denoisedSunTrans;    // RGBA8_UNORM denoised sun translucency
    PrivateTexture2D prevDepth12;         // R32_FLOAT previous frame raw depth
    PrivateTexture2D prevNormalRough12;   // RGBA16F previous frame normal/roughness
    PrivateTexture2D prevMatMetaNg12;     // R32_UINT previous frame matMetaNg

    // Buffered startup/map-load CS2 pixel shaders created before lazy Initialize() completes
    struct PendingPixelShader {
        ComPtr<ID3D11PixelShader> ps;
        std::vector<uint8_t>      bytecode;
    };
    std::mutex                      pendingPsMutex;
    std::vector<PendingPixelShader> pendingPsQueue;
    static constexpr size_t         kPendingPsPruneMin = 8192u;
    size_t                          pendingPsPruneAt = kPendingPsPruneMin;
    std::atomic<uint32_t>           startupPsReplayed{0u};

    // Per-slot GPU smoke volume upload buffer for RtReflections (RtSmokeVolume[8])
    ComPtr<ID3D12Resource> smokesUpload[RT_FRAME_RING_SLOTS];
    uint8_t*               smokesMapped[RT_FRAME_RING_SLOTS]{};

    // Main-thread / Console-thread -> Render-thread shared state & pending command queue
    mutable std::mutex     sceneMutex;
    Relight::Scene         relightScene;
    Environment::Scene     envScene;
    double                 demoTime = 0.0;
    std::vector<RtLightOverride> lightOverrides;
    std::vector<RtEmissiveCard>  emissiveCards;
    std::vector<RtSmokeVolume>   activeSmokes;
    const Environment::OcclusionMesh* lastLoadedOcclusionPtr = nullptr;

    std::shared_ptr<const Environment::OcclusionMesh> pendingOcclusionLoad;
    bool                   pendingMapUnload = false;
    bool                   pendingShaderReload = false;
    std::wstring           pendingShaderReloadDir;
    bool                   pendingPresetDirty = false;
    uint32_t               pendingPreset = RT_QUALITY_BALANCED;
    bool                   pendingHdriSettings = false;
    bool                   pendingHdriProcedural = false;
    bool                   pendingHdriAsyncLoad = false;
    std::wstring           pendingHdriAsyncPath;
    RtHdriSettings         queuedHdriSettings{};
    bool                   pendingWetness = false;
    float                  queuedWetness = 0.0f;
    bool                   pendingPuddles = false;
    float                  queuedPuddles = 0.0f;
    bool                   pendingRain = false;
    float                  queuedRain = 0.0f;
    bool                   pendingFog = false;
    float                  queuedFog = 0.0f;
    bool                   pendingDebris = false;
    float                  queuedDebris = 0.0f;
    bool                   pendingUseEngineRain = false;
    bool                   queuedUseEngineRain = true;

    // Pending GUI per-group deltas bridged from RunMainThreadFrame -> OnBeginFrame (#252)
    RtGuiSyncTracker       guiSyncTracker;
    bool                   rtWasActiveMain = false;
    bool                   pendingGuiFog = false;
    RtGuiDelta             queuedGuiFog{};
    bool                   pendingGuiWet = false;
    RtGuiDelta             queuedGuiWet{};

    // Mirrored artist/telemetry fields for lock-safe AppendStateJson() (#252 §3 / #329 / #332)
    std::string            activeHdriPreset = "golden";
    std::string            activeHdriPath;
    float                  mirroredWetness = 0.0f;
    float                  mirroredPuddles = 0.0f;
    float                  mirroredRain = 0.0f;
    float                  mirroredFog = 0.0f;
    float                  mirroredDebris = 0.0f;
    float                  mirroredMapLightPower = 1.0f;
    bool                   mirroredFillLights = true;
    float                  mirroredGiBounce = 1.0f;
    float                  mirroredGiSky = 1.0f;
    float                  mirroredPlayerFill = 1.0f;
    float                  mirroredShadowSoftness = 1.0f;
    float                  mirroredLampAngle = 1.0f;
    float                  mirroredDetailPreserve = 0.55f;

    // Pending v18/v19 lighting/sharpness/denoiser/map-default-sky updates (console/main -> render thread)
    bool                   pendingLightTuning = false;
    float                  queuedMapLightPower = 1.0f;
    bool                   queuedFillLights = true;
    float                  queuedGiBounce = 1.0f;
    float                  queuedGiSky = 1.0f;
    float                  queuedPlayerFill = 1.0f;
    float                  queuedShadowSoftness = 1.0f;
    float                  queuedLampAngle = 1.0f;
    float                  queuedDetailPreserve = 0.55f;
    RtAiDenoiserMode       queuedDenoiserMode = RtAiDenoiserMode::Auto;
    RtAiDenoiserQuality    queuedDenoiserQuality = RtAiDenoiserQuality::DlaaNative;

    // Map-authored default sky/sun seeding (#335 #4) & native-sky SHaRC sun sync (#327 §4A)
    bool                   userEditedHdriSun = false;
    bool                   mapDefaultSkySeeded = false;
    bool                   pendingMapSkySeed = false;
    float                  queuedMapSunBrightness = 0.0f;
    float                  queuedMapSkyIntensity = 0.0f;
    RtFloat3               queuedMapSkyColor = {1.0f, 1.0f, 1.0f};
    float                  queuedMapSunAzimuthDeg = 0.0f;
    float                  queuedMapSunElevationDeg = 0.0f;
    bool                   queuedMapHasSunAngles = false;
    bool                   pendingNativeSunSync = false;
    float                  queuedNativeSunAzimuthDeg = 42.0f;
    float                  queuedNativeSunElevationDeg = 18.0f;

    // Timeline keys (RtTimelineKeys.h), render thread only: what is applied now, and the authored sky
    // underneath it. hdriSky holds the keyed copy; the queued settings above stay the authored ones.
    RtTimelineValues       timeline;
    RtHdriSettings         authoredSky{};
    // Where the sky's sun stands this frame, for the weather's own light.
    std::atomic<float>     liveSunAzimuthDeg{0.0f};
    std::atomic<float>     liveSunElevationDeg{0.0f};
    std::atomic<bool>      liveSunValid{false};

    // Saved engine/feature state while a diagnostic debug stage is active (#329 #4)
    uint32_t               savedEngineBeforeDebug = RT_ENGINE_FULL;
    uint32_t               savedFeatBeforeDebug = RT_FEAT_FULL_MASK;
    bool                   hasSavedBeforeDebug = false;

    // Phase 6 Offline multi-SPP, physical shutter & progressive preview state (#250)
    RtOfflineShutterPlan   offlinePlan{};
    RtOfflineShutterPlan   activeJobPlan{};
    bool                   pendingReleaseOfflineAccum = false;
    uint32_t               savedPreJobPreset = RT_QUALITY_BALANCED;
    bool                   hasSavedPreJobPreset = false;
    std::string            lastError;

    // Cross-thread atomic telemetry / mode switches
    std::atomic<uint32_t>  modeAtomic{static_cast<uint32_t>(RtPipelineMode::Off)};
    std::atomic<bool>      mapLoadedAtomic{false};
    std::atomic<uint32_t>  engineModeAtomic{RT_ENGINE_OFF};
    std::atomic<uint32_t>  featureMaskAtomic{RT_FEAT_NONE};
    std::atomic<uint32_t>  userFeatOverrideMaskAtomic{0u};
    std::atomic<uint32_t>  userFeatOverrideValsAtomic{0u};
    std::atomic<uint32_t>  qualityPresetAtomic{RT_QUALITY_BALANCED};
    std::atomic<uint32_t>  giSppOverrideAtomic{0u}; // 0=auto from preset (Perf=1, Balanced/Eevee=2, High=3), 1..4=explicit
    std::atomic<uint32_t>  effectiveGiSppAtomic{2u};
    std::atomic<uint32_t>  denoiserViewAtomic{RT_AI_VIEW_OFF};
    std::atomic<uint32_t>  pathMaskAtomic{0u}; // kRtPath*: effects that are path traced live instead of ray traced
    std::atomic<bool>      initialized{false};
    std::atomic<uint32_t>  readyModules{0u};
    std::atomic<uint32_t>  widthAtomic{0u};
    std::atomic<uint32_t>  heightAtomic{0u};
    std::atomic<bool>      reflRanAtomic{false};
    std::atomic<uint32_t>  reflWidthAtomic{0u};
    std::atomic<uint32_t>  reflHeightAtomic{0u};
    std::atomic<bool>      useExistingEngineRainAtomic{true};
    std::atomic<bool>      offlineJobActiveAtomic{false};
    std::atomic<uint32_t>  offlineSubFrameAtomic{0u};
    std::atomic<uint32_t>  passOrdinalAtomic{0u};
    std::atomic<bool>      progressiveEnabledAtomic{false};
    std::atomic<bool>      volActiveAtomic{false};
    std::atomic<float>     wallClockDtAtomic{0.0f};
    std::atomic<double>    lastFrameMsAtomic{0.0};
    std::atomic<uint64_t>  lastVramBytesAtomic{0u};
    std::atomic<bool>      lastEeveeInjectRanAtomic{false};
    std::atomic<uint32_t>  lastEeveeInjectSlotAtomic{12u};
    std::atomic<uint32_t>  lastEeveeInjectDiagAtomic{0u}; // 0=ok/idle, 1=noTonemapCall, 2=nonDisplayRtv, 3=noSceneHdrSrv, 4=noSharedSrv, 5=injectNull, 6=noSyncA

    // Render-thread-only live runtime configuration & per-frame state
    RtPipelineMode         frameMode = RtPipelineMode::Off;
    uint32_t               frameEngineMode = RT_ENGINE_OFF;
    uint32_t               frameFeatureMask = RT_FEAT_NONE;
    bool                   frameEeveePathA = false;
    bool                   eeveeInjectRanThisFrame = false;
    uint32_t               eeveeInjectSlot = 12u;
    uint32_t               eeveeLastDiagThisFrame = 0u;
    uint32_t               requestedPreset = RT_QUALITY_BALANCED; // What the user picked
    uint32_t               qualityPreset = RT_QUALITY_BALANCED;   // What this frame runs
    bool                   cyclesPreview = false; // Render thread only
    uint32_t               framePathMask = 0u;
    std::atomic<bool>      cyclesPreviewActive{false};
    float                  mapLightPower = 1.0f;
    bool                   includeFillLights = true;
    float                  playerFill = 1.0f;
    float                  shadowSoftness = 1.0f;
    float                  lampAngle = 1.0f;
    RtVolumetricsSettings  volSettings{};
    RtGiConfig             giConfig{};
    RtDenoiserConfig       denoiserConfig{};
    RtUnifiedLightBatch    lightBatch;
    uint32_t               width = 0u;
    uint32_t               height = 0u;
    uint32_t               gbufAllocW = 0u;
    uint32_t               gbufAllocH = 0u;
    uint32_t               gbufAllocMsaa = 0u;
    uint32_t               gbufAllocQuality = 0u;
    uint64_t               frameCounter = 0u;
    uint64_t               fenceSeq = 1u;
    uint32_t               progressiveSampleCount = 0u;
    bool                   hasPrevFrame = false;
    bool                   syncARanThisFrame = false;
    bool                   syncBRanThisFrame = false;
    bool                   matOverrideRanThisFrame = false;
    bool                   directRanThisFrame = false;
    bool                   lightsUploadedThisFrame = false;
    bool                   giRanThisFrame = false;
    bool                   denoiserBeganThisFrame = false;
    // Frames since the AI denoiser ran, and since Ray Tracing was off, for freeing their memory.
    static constexpr uint32_t kIdleReleaseFrames = 120u;
    bool                   aiDenoiserRanThisFrame = false;
    uint32_t               aiIdleFrames = 0u;
    uint32_t               offFrames = 0u;
    bool                   closedShutterSkipThisFrame = false;
    bool                   resolveShutterOnlyThisFrame = false;
    bool                   exrExternalSourceBound = false;
    bool                   debugTonemapTriggered = false;
    bool                   stageDSceneCopied = false;
    bool                   stageDSmokeCopied = false;
    bool                   hasLastWallClock = false;
    std::chrono::steady_clock::time_point lastWallClock{};
    RtLightingFrameParams  currFrame{};
    RtLightingFrameParams  prevFrame{};
    std::chrono::steady_clock::time_point frameStartTime{};
    double                 lastFrameMs = 0.0;

    // ------------------------------------------------------------------------
    // Mode & cross-thread helpers
    // ------------------------------------------------------------------------
    RtPipelineMode CurrentMode() const {
        return static_cast<RtPipelineMode>(modeAtomic.load(std::memory_order_acquire));
    }

    // What actually renders: the user's mode, or Off while no map is loaded.
    RtPipelineMode RunningMode() const {
        return mapLoadedAtomic.load(std::memory_order_acquire) ? CurrentMode() : RtPipelineMode::Off;
    }

    uint32_t CurrentEngineMode() const {
        return engineModeAtomic.load(std::memory_order_acquire);
    }

    uint32_t CurrentFeatureMask() const {
        return featureMaskAtomic.load(std::memory_order_acquire);
    }

    uint32_t ResolveEffectiveFeatureMask(RtPipelineMode mode, uint32_t feat) const {
        if (mode == RtPipelineMode::Off || IsDebugMode(mode)) return RT_FEAT_NONE;
        if (mode == RtPipelineMode::Full) return feat;
        switch (mode) {
        case RtPipelineMode::GBuffer:
            return RT_FEAT_DIRECT_SHADOWS | RT_FEAT_RTGI | RT_FEAT_REFLECTIONS | RT_FEAT_SKY_REPLACEMENT | RT_FEAT_RT_POSTPROCESS;
        case RtPipelineMode::Direct:
            return RT_FEAT_DIRECT_SHADOWS | RT_FEAT_SKY_REPLACEMENT | RT_FEAT_RT_POSTPROCESS;
        case RtPipelineMode::Rtgi:
            return RT_FEAT_DIRECT_SHADOWS | RT_FEAT_RTGI | RT_FEAT_SKY_REPLACEMENT | RT_FEAT_RT_POSTPROCESS;
        case RtPipelineMode::Reflections:
            return RT_FEAT_DIRECT_SHADOWS | RT_FEAT_RTGI | RT_FEAT_REFLECTIONS | RT_FEAT_GLASS | RT_FEAT_SKY_REPLACEMENT | RT_FEAT_RT_POSTPROCESS;
        default:
            return feat;
        }
    }

    bool IsEeveePathA(RtPipelineMode mode, uint32_t feat, bool exrNeeded) const {
        if (mode != RtPipelineMode::Full || IsDebugMode(mode)) return false;
        if (exrNeeded || offlineJobActiveAtomic.load(std::memory_order_acquire)) return false;
        if (qualityPresetAtomic.load(std::memory_order_acquire) == RT_QUALITY_OFFLINE) return false;
        const bool hasGi = (feat & RT_FEAT_RTGI) != 0u;
        const uint32_t pathBBits = RT_FEAT_DIRECT_SHADOWS | RT_FEAT_REFLECTIONS | RT_FEAT_GLASS |
                                   RT_FEAT_VOLUMETRICS | RT_FEAT_SKY_REPLACEMENT | RT_FEAT_RT_POSTPROCESS;
        return hasGi && ((feat & pathBBits) == 0u);
    }

    bool EnsureDynamicVelocityTargets() {
        ID3D12Device5* dev = dxr.Device5();
        if (!dev || width == 0u || height == 0u) return false;
        if (dynMvTarget.IsValid() && dynMatMetaTarget.IsValid() && dynMvRtvHeap &&
            dynMvTarget.width == width && dynMvTarget.height == height) {
            return true;
        }
        dxr.ReleasePrivateTexture2D(dynMvTarget);
        dxr.ReleasePrivateTexture2D(dynMatMetaTarget);
        dynMvRtvHeap.Reset();

        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = width;
        rd.Height = height;
        rd.DepthOrArraySize = 1u;
        rd.MipLevels = 1u;
        rd.Format = DXGI_FORMAT_R16G16_FLOAT;
        rd.SampleDesc = {1u, 0u};
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                IID_PPV_ARGS(&dynMvTarget.res)))) {
            return false;
        }
        dynMvTarget.format = DXGI_FORMAT_R16G16_FLOAT;
        dynMvTarget.width = width;
        dynMvTarget.height = height;
        dynMvTarget.state = D3D12_RESOURCE_STATE_COMMON;

        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 1u;
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dynMvRtvHeap)))) {
            dxr.ReleasePrivateTexture2D(dynMvTarget);
            return false;
        }
        dynMvRtvHandle = dynMvRtvHeap->GetCPUDescriptorHandleForHeapStart();
        dev->CreateRenderTargetView(dynMvTarget.res.Get(), nullptr, dynMvRtvHandle);

        if (!dxr.CreatePrivateTexture2D(width, height, DXGI_FORMAT_R32_UINT, true,
                                        dynMatMetaTarget, "RtDynMatMetaTarget")) {
            dxr.ReleasePrivateTexture2D(dynMvTarget);
            dynMvRtvHeap.Reset();
            return false;
        }
        return true;
    }

    ID3D11ShaderResourceView* GetOrCreateSmokeAbsSrv(ID3D11Texture2D* tex) {
        if (!tex || !d3d11Device) return nullptr;
        if (cachedSmokeAbsTex.Get() == tex && cachedSmokeAbsSrv) {
            return cachedSmokeAbsSrv.Get();
        }
        cachedSmokeAbsTex.Reset();
        cachedSmokeAbsSrv.Reset();
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = td.Format;
        if (sd.Format == DXGI_FORMAT_R32_TYPELESS) sd.Format = DXGI_FORMAT_R32_FLOAT;
        else if (sd.Format == DXGI_FORMAT_R16_TYPELESS) sd.Format = DXGI_FORMAT_R16_FLOAT;
        sd.ViewDimension = (td.SampleDesc.Count > 1u) ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
        if (sd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
            sd.Texture2D.MipLevels = 1u;
        }
        if (FAILED(d3d11Device->CreateShaderResourceView(tex, &sd, &cachedSmokeAbsSrv))) {
            return nullptr;
        }
        cachedSmokeAbsTex = tex;
        return cachedSmokeAbsSrv.Get();
    }

    uint32_t ReadyModules() const {
        return readyModules.load(std::memory_order_acquire);
    }

    void SetLastError(const std::string& msg) {
        std::lock_guard<std::mutex> lock(sceneMutex);
        lastError = msg;
    }

    std::string GetLastError() const {
        std::lock_guard<std::mutex> lock(sceneMutex);
        return lastError;
    }

    static bool IsDebugMode(RtPipelineMode m) {
        return m == RtPipelineMode::DebugAlbedo ||
               m == RtPipelineMode::DebugNormal ||
               m == RtPipelineMode::DebugMat;
    }

    bool IsDebugMode() const { return IsDebugMode(CurrentMode()); }

    static bool NeedsSuppressionAndGBuffer(RtPipelineMode m) {
        return m >= RtPipelineMode::GBuffer;
    }

    bool NeedsSuppressionAndGBuffer() const { return NeedsSuppressionAndGBuffer(CurrentMode()); }

    static uint32_t DebugViewCode(RtPipelineMode m) {
        switch (m) {
        case RtPipelineMode::DebugAlbedo: return RT_DEBUG_VPK_ALBEDO;
        case RtPipelineMode::DebugNormal: return RT_DEBUG_WORLD_NORMAL;
        case RtPipelineMode::DebugMat:    return RT_DEBUG_MATERIAL_CLASS;
        default:                          return RT_DEBUG_NONE;
        }
    }

    uint32_t DebugViewCode() const { return DebugViewCode(CurrentMode()); }

    // ------------------------------------------------------------------------
    // Shader Loading (Built-in __has_include + Optional Disk .cso/.dxil Overlay)
    // ------------------------------------------------------------------------
    void LoadDiskShaders(const std::filesystem::path& dir) {
        diskShaders.blobs.clear();
        if (dir.empty()) return;
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) return;

        static const char* const kEntries[] = {
            "HillaireTransmittanceCS", "HillaireMultiScatterCS", "HillaireSkyViewCS", "HillaireBakeEquirectCS",
            "HdriDownsampleFp32CS", "SunPeakReduceCS", "SunClusterCS", "SunSubtractAndQuantizeCS",
            "HdriBuildCdfRowCS", "HdriBuildCdfMarginalCS", "HdriPrefilterGgxCS", "HdriBrdfLutCS",
            "HdriIrradianceShCS", "HillaireAerialLutCS", "CloudNoiseShapeCS", "CloudNoiseDetailCS",
            "SkyBackdropCS", "CloudLayerCS",
            "LuminanceHistogramCS", "ExposureAdaptCS", "BloomPrefilterKarisCS",
            "BloomDownsampleCS", "BloomUpsampleTentCS", "TonemapAndGradeCS",
            "MaterialOverrideCS", "VmExposureProbeCS",
            "TraceDirectSun", "FilterDirectSunFallback",
            "ClearLightGrids", "BinLightsToGrids", "RestirDiInitial", "RestirDiTemporalSpatial", "RestirDiFinalShade",
            "SkinActorsCS", "CopyPrevVertsCS", "UnpackViewmodelCS", "Tier1ActorVelocityVS", "Tier1ActorVelocityPS",
            "PackNrdNormalRoughnessCS", "SvgfShadowTemporalCS", "SvgfShadowAtrousCS",
            "SvgfDiffuseTemporalCS", "SvgfSpecularTemporalCS", "SvgfAtrousCS", "SvgfCompositeHdrCS",
            "OfflineAccumChunkCS", "ShutterAccumSubframeCS", "ShutterResolveCS",
            "CacheClearCS", "CacheUpdateCS", "CacheResolveCS", "AirAmbientUpdateCS", "AirAmbientFillAndPackCS",
            "RtgiInitialTraceCS", "RtgiTemporalReuseCS", "RtgiSpatialReuseCS", "RtgiResolveUpsampleCS", "RtgiOfflinePathTraceCS",
            "BuildHiZCS", "ClassifyAndSsrCS", "PrepareIndirectCS", "TraceReflectionsCS", "ResolveReflectionsCS",
            "ScanGlassTilesCS", "PrepareGlassIndirectCS", "TraceAndCompositeGlassCS",
            "SmokeVolumeLightCS", "BuildFroxelHiZCS", "FroxelDensityCS",
            "FroxelLightInjectCS", "FroxelIntegrateCS", "FroxelCompositeCS",
            "RainSimAndCullCS", "RainTileBinCS", "RainCompositeCS",
            "DebrisSimAndEmitCS", "DebrisTileBinCS", "DebrisCompositeCS",
            "PackDlssRrInputsCS", "PackFsrRrInputsCS", "CompositeFsrRrOutputCS", "FinalizeDlssRrOutputCS",
        };
        for (const char* name : kEntries) {
            diskShaders.TryLoadFile(dir, name);
        }
    }

    bool InitCombinePipeline() {
        ID3D12Device5* dev = dxr.Device5();
        if (!dev) return false;
        using D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
        HMODULE mod = GetModuleHandleW(L"d3dcompiler_47.dll");
        if (!mod) mod = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!mod) return false;
        auto compileFn = reinterpret_cast<D3DCompileFn>(GetProcAddress(mod, "D3DCompile"));
        if (!compileFn) return false;

        ComPtr<ID3DBlob> csBlob, errBlob;
        const HRESULT chr = compileFn(
            kCombineDirectHdrHlsl, sizeof(kCombineDirectHdrHlsl) - 1, "RtCombineDirectHdr",
            nullptr, nullptr, "Main", "cs_5_1", 1u << 15 /*D3DCOMPILE_OPTIMIZATION_LEVEL3*/, 0u,
            &csBlob, &errBlob);
        if (FAILED(chr) || !csBlob) return false;

        D3D12_DESCRIPTOR_RANGE1 srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 4u;
        srvRange.BaseShaderRegister = 0u;
        srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

        D3D12_DESCRIPTOR_RANGE1 uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 1u;
        uavRange.BaseShaderRegister = 0u;
        uavRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

        D3D12_ROOT_PARAMETER1 params[4]{};
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[3].Descriptor = {1u, 0u, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0u, 0u, 8u};
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {1u, &srvRange};
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = {1u, &uavRange};

        D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        rsDesc.Desc_1_1.NumParameters = 4u;
        rsDesc.Desc_1_1.pParameters = params;

        ComPtr<ID3DBlob> rsBlob;
        if (FAILED(D3D12SerializeVersionedRootSignature(&rsDesc, &rsBlob, &errBlob))) return false;
        if (FAILED(dev->CreateRootSignature(0u, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&combineRootSig)))) {
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature = combineRootSig.Get();
        psoDesc.CS = {csBlob->GetBufferPointer(), csBlob->GetBufferSize()};
        return SUCCEEDED(dev->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&combinePso)));
    }

    void DispatchCombinePass(
        ID3D12GraphicsCommandList4* cmd,
        uint32_t slot,
        uint32_t passIndex,
        uint32_t combineMode,
        uint32_t flags,
        ID3D12Resource* diffAoRes,
        ID3D12Resource* directDiffRes,
        ID3D12Resource* directSpecRes,
        ID3D12Resource* emissiveRes,
        ID3D12Resource* outHdrUav,
        float param0 = 1.0f,
        float param1 = 0.0f,
        ID3D12Resource* exposureUav = nullptr)
    {
        if (!combinePso || !combineRootSig || combineDescBase == RT_INVALID_INDEX || !outHdrUav) return;
        ID3D12Device5* dev = dxr.Device5();
        const uint32_t base = combineDescBase + slot * kCombineDescsPerSlot + (passIndex % 4u) * 5u;
        auto writeSrv = [&](uint32_t off, ID3D12Resource* r, DXGI_FORMAT fallbackFmt) {
            D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sd.Texture2D.MipLevels = 1u;
            sd.Format = (r && r->GetDesc().Format != DXGI_FORMAT_UNKNOWN) ? r->GetDesc().Format : fallbackFmt;
            if (sd.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS) sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            dev->CreateShaderResourceView(r, &sd, dxr.CpuHandle(base + off));
        };
        writeSrv(0u, diffAoRes,     DXGI_FORMAT_R16G16B16A16_FLOAT);
        writeSrv(1u, directDiffRes, DXGI_FORMAT_R16G16B16A16_FLOAT);
        writeSrv(2u, directSpecRes, DXGI_FORMAT_R16G16B16A16_FLOAT);
        writeSrv(3u, emissiveRes,   DXGI_FORMAT_R16G16B16A16_FLOAT);

        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        dev->CreateUnorderedAccessView(outHdrUav, nullptr, &ud, dxr.CpuHandle(base + 4u));

        struct CombineRootConsts {
            uint32_t dims[2];
            uint32_t mode;
            uint32_t flags;
            float    params[4];
        };
        const CombineRootConsts rc = {{width, height}, combineMode, flags, {param0, param1, 0.0f, 0.0f}};
        cmd->SetComputeRootSignature(combineRootSig.Get());
        cmd->SetPipelineState(combinePso.Get());
        cmd->SetComputeRoot32BitConstants(0u, 8u, &rc, 0u);
        cmd->SetComputeRootDescriptorTable(1u, dxr.GpuHandle(base));
        cmd->SetComputeRootDescriptorTable(2u, dxr.GpuHandle(base + 4u));
        // Never leave this one empty: reading a missing buffer hangs the card, it does not return zero.
        if (!exposureUav) exposureUav = hdriSky.ExposureStateBuffer();
        if (!exposureUav) return;
        cmd->SetComputeRootUnorderedAccessView(3u, exposureUav->GetGPUVirtualAddress());
        cmd->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
        D3D12_RESOURCE_BARRIER ub = RtDxrContext::UavBarrier(outHdrUav);
        cmd->ResourceBarrier(1u, &ub);
    }

    bool InitDx12Subsystems() {
        ID3D12Device5* dev12 = dxr.Device5();
        ID3D11Device*  dev11 = d3d11Device.Get();
        if (!dev12 || !dev11) return false;

        std::string err;

        // 1. RtHdriSky (21 SM 6.5 shaders)
        {
            RtHdriShaderBytecode bc{};
            auto set = [](RtShaderBlobView& dst, RawBlob b) { dst.data = b.data; dst.size = b.size; };
            set(bc.hillaireTransmittance,  MVM_RESOLVE_BLOB(diskShaders, HillaireTransmittanceCS));
            set(bc.hillaireMultiScatter,   MVM_RESOLVE_BLOB(diskShaders, HillaireMultiScatterCS));
            set(bc.hillaireSkyView,        MVM_RESOLVE_BLOB(diskShaders, HillaireSkyViewCS));
            set(bc.hillaireBakeEquirect,   MVM_RESOLVE_BLOB(diskShaders, HillaireBakeEquirectCS));
            set(bc.hdriDownsampleFp32,     MVM_RESOLVE_BLOB(diskShaders, HdriDownsampleFp32CS));
            set(bc.sunPeakReduce,          MVM_RESOLVE_BLOB(diskShaders, SunPeakReduceCS));
            set(bc.sunCluster,             MVM_RESOLVE_BLOB(diskShaders, SunClusterCS));
            set(bc.sunSubtractAndQuantize, MVM_RESOLVE_BLOB(diskShaders, SunSubtractAndQuantizeCS));
            set(bc.hdriBuildCdfRow,        MVM_RESOLVE_BLOB(diskShaders, HdriBuildCdfRowCS));
            set(bc.hdriBuildCdfMarginal,   MVM_RESOLVE_BLOB(diskShaders, HdriBuildCdfMarginalCS));
            set(bc.hdriPrefilterGgx,       MVM_RESOLVE_BLOB(diskShaders, HdriPrefilterGgxCS));
            set(bc.hdriBrdfLut,            MVM_RESOLVE_BLOB(diskShaders, HdriBrdfLutCS));
            set(bc.hdriIrradianceSh,       MVM_RESOLVE_BLOB(diskShaders, HdriIrradianceShCS));
            set(bc.hillaireAerialLut,      MVM_RESOLVE_BLOB(diskShaders, HillaireAerialLutCS));
            set(bc.cloudNoiseShape,        MVM_RESOLVE_BLOB(diskShaders, CloudNoiseShapeCS));
            set(bc.cloudNoiseDetail,       MVM_RESOLVE_BLOB(diskShaders, CloudNoiseDetailCS));
            set(bc.skyBackdrop,            MVM_RESOLVE_BLOB(diskShaders, SkyBackdropCS));
            set(bc.cloudLayer,             MVM_RESOLVE_BLOB(diskShaders, CloudLayerCS));
            set(bc.luminanceHistogram,     MVM_RESOLVE_BLOB(diskShaders, LuminanceHistogramCS));
            set(bc.exposureAdapt,          MVM_RESOLVE_BLOB(diskShaders, ExposureAdaptCS));
            set(bc.bloomPrefilterKaris,    MVM_RESOLVE_BLOB(diskShaders, BloomPrefilterKarisCS));
            set(bc.bloomDownsample,        MVM_RESOLVE_BLOB(diskShaders, BloomDownsampleCS));
            set(bc.bloomUpsampleTent,      MVM_RESOLVE_BLOB(diskShaders, BloomUpsampleTentCS));
            set(bc.tonemapAndGrade,        MVM_RESOLVE_BLOB(diskShaders, TonemapAndGradeCS));

            if (bc.hillaireTransmittance.Valid() && bc.tonemapAndGrade.Valid() && hdriDescBase != RT_INVALID_INDEX) {
                if (hdriSky.Initialize(dev12, bc, dxr.BindlessHeap(), hdriDescBase)) {
                    readyModules.fetch_or(kRtModHdriSky, std::memory_order_release);
                    std::lock_guard<std::mutex> lock(sceneMutex);
                    if (!pendingHdriSettings) {
                        queuedHdriSettings = hdriSky.Settings();
                    }
                }
            }
        }

        // 2. RtMaterialOverridePass (2 SM 6.5 shaders)
        {
            const RawBlob ov = MVM_RESOLVE_BLOB(diskShaders, MaterialOverrideCS);
            const RawBlob vm = MVM_RESOLVE_BLOB(diskShaders, VmExposureProbeCS);
            if (ov.Valid()) {
                if (matOverridePass.Initialize(dev12, ov.data, ov.size, vm.data, vm.size)) {
                    readyModules.fetch_or(kRtModMaterialOverride, std::memory_order_release);
                }
            }
        }

        // 3. RtDirectLightPass (7 SM 6.5 shaders; auto-loads __has_include + optional disk overrides)
        {
            RtDirectLightBytecodes ov{};
            auto pull = [&](RtBytecodeSpan& dst, const char* name) {
                const RawBlob b = diskShaders.Resolve(name, nullptr, 0);
                if (b.Valid()) { dst.data = b.data; dst.size = b.size; }
            };
            pull(ov.directSunTrace,          "TraceDirectSun");
            pull(ov.directSunFilterFallback, "FilterDirectSunFallback");
            pull(ov.clearLightGrids,         "ClearLightGrids");
            pull(ov.binLightsToGrids,        "BinLightsToGrids");
            pull(ov.restirDiInitial,         "RestirDiInitial");
            pull(ov.restirDiTemporalSpatial, "RestirDiTemporalSpatial");
            pull(ov.restirDiFinalShade,      "RestirDiFinalShade");
            if (directLight.Initialize(dev12, &ov, &err)) {
                readyModules.fetch_or(kRtModDirectLight, std::memory_order_release);
            }
        }

        // 4. RtActorSkinSystem (5 SM 6.5 shaders)
        {
            RtActorSkinShaders bc{};
            auto set = [](RtShaderBytecodeSpan& dst, RawBlob b) { dst.data = b.data; dst.size = b.size; };
            set(bc.skinActorsCs,      MVM_RESOLVE_BLOB(diskShaders, SkinActorsCS));
            set(bc.copyPrevVertsCs,   MVM_RESOLVE_BLOB(diskShaders, CopyPrevVertsCS));
            set(bc.unpackViewmodelCs, MVM_RESOLVE_BLOB(diskShaders, UnpackViewmodelCS));
            set(bc.velocityVs,        MVM_RESOLVE_BLOB(diskShaders, Tier1ActorVelocityVS));
            set(bc.velocityPs,        MVM_RESOLVE_BLOB(diskShaders, Tier1ActorVelocityPS));
            if (bc.skinActorsCs.data && bc.velocityVs.data && actorDescBase != RT_INVALID_INDEX) {
                RtActorDescriptorSlice slice{};
                slice.heap = dxr.BindlessHeap();
                slice.baseIndex = actorDescBase;
                slice.capacity = kActorDescCount;
                slice.descriptorSize = dxr.DescriptorSize();
                if (actorSkin.Initialize(dev12, bc, err, &slice)) {
                    readyModules.fetch_or(kRtModActorSkin, std::memory_order_release);
                }
            }
        }

        // 5. RtDenoiserSystem (10 SM 6.5 shaders)
        {
            RtDenoiserShaders bc{};
            auto set = [](RtDenoiserBytecodeSpan& dst, RawBlob b) { dst.data = b.data; dst.size = b.size; };
            set(bc.packNrdNormalRoughnessCs, MVM_RESOLVE_BLOB(diskShaders, PackNrdNormalRoughnessCS));
            set(bc.shadowTemporalCs,         MVM_RESOLVE_BLOB(diskShaders, SvgfShadowTemporalCS));
            set(bc.shadowAtrousCs,           MVM_RESOLVE_BLOB(diskShaders, SvgfShadowAtrousCS));
            set(bc.diffuseTemporalCs,        MVM_RESOLVE_BLOB(diskShaders, SvgfDiffuseTemporalCS));
            set(bc.specularTemporalCs,       MVM_RESOLVE_BLOB(diskShaders, SvgfSpecularTemporalCS));
            set(bc.atrousCs,                 MVM_RESOLVE_BLOB(diskShaders, SvgfAtrousCS));
            set(bc.compositeHdrCs,           MVM_RESOLVE_BLOB(diskShaders, SvgfCompositeHdrCS));
            set(bc.offlineAccumChunkCs,      MVM_RESOLVE_BLOB(diskShaders, OfflineAccumChunkCS));
            set(bc.shutterAccumSubframeCs,   MVM_RESOLVE_BLOB(diskShaders, ShutterAccumSubframeCS));
            set(bc.shutterResolveCs,         MVM_RESOLVE_BLOB(diskShaders, ShutterResolveCS));
            if (bc.shadowTemporalCs.data && bc.atrousCs.data && denoiserDescBase != RT_INVALID_INDEX) {
                RtDenoiserDescriptorSlice slice{};
                slice.heap = dxr.BindlessHeap();
                slice.baseIndex = denoiserDescBase;
                slice.capacity = kDenoiserDescCount;
                slice.descriptorSize = dxr.DescriptorSize();
                if (denoiser.Initialize(dev12, bc, err, &slice)) {
                    denoiser.SetConfig(denoiserConfig);
                    readyModules.fetch_or(kRtModDenoiser, std::memory_order_release);
                }
            }
        }

        // 5b. Phase 7 (v19): RtAiDenoiser (Unified Auto / DLSS-RR / FSR-RR / Crisp SVGF v2 Router)
        {
            RtAiDenoiserPackShaders packBc{};
            auto set = [](RtDenoiserBytecodeSpan& dst, RawBlob b) { dst.data = b.data; dst.size = b.size; };
            set(packBc.packDlssRrCs,     MVM_RESOLVE_BLOB(diskShaders, PackDlssRrInputsCS));
            set(packBc.packFsrRrCs,      MVM_RESOLVE_BLOB(diskShaders, PackFsrRrInputsCS));
            set(packBc.compositeFsrRrCs, MVM_RESOLVE_BLOB(diskShaders, CompositeFsrRrOutputCS));
            set(packBc.finalizeDlssRrCs, MVM_RESOLVE_BLOB(diskShaders, FinalizeDlssRrOutputCS));

            aiDenoiser.SetSvgfFallback((ReadyModules() & kRtModDenoiser) ? &denoiser : nullptr);
            aiDenoiser.RegisterBackend(RtDlssRrBackend::Create());
            aiDenoiser.RegisterBackend(RtFsrRrBackend::Create());
            const std::wstring modDir = DefaultModuleDir().wstring();
            std::string aiErr;
            if (aiDenoiser.Initialize(
                    dev12, dxr.CommandQueue(), dxr.Adapter(),
                    packBc, aiErr,
                    /*externalDescSlice=*/nullptr,
                    modDir.empty() ? nullptr : modDir.c_str())) {
                RtAiDenoiserMode initMode = RtAiDenoiserMode::Auto;
                RtAiDenoiserQuality initQual = RtAiDenoiserQuality::DlaaNative;
                {
                    std::lock_guard<std::mutex> lock(sceneMutex);
                    initMode = queuedDenoiserMode;
                    initQual = queuedDenoiserQuality;
                }
                aiDenoiser.SetMode(initMode);
                aiDenoiser.SetQuality(initQual);
                readyModules.fetch_or(kRtModAiDenoiser, std::memory_order_release);
            }
        }

        // 6. RtGlobalIllum (10 SM 6.5 shaders; auto-loads __has_include + optional disk overrides)
        {
            RtGiShaderBytecode ov{};
            auto pull = [&](RtGiBytecodeSpan& dst, const char* name) {
                const RawBlob b = diskShaders.Resolve(name, nullptr, 0);
                if (b.Valid()) { dst.data = b.data; dst.size = b.size; }
            };
            pull(ov.sharcClear,       "CacheClearCS");
            pull(ov.sharcUpdate,      "CacheUpdateCS");
            pull(ov.sharcResolve,     "CacheResolveCS");
            pull(ov.airUpdate,        "AirAmbientUpdateCS");
            pull(ov.airFillAndPack,   "AirAmbientFillAndPackCS");
            pull(ov.restirInitial,    "RtgiInitialTraceCS");
            pull(ov.restirTemporal,   "RtgiTemporalReuseCS");
            pull(ov.restirSpatial,    "RtgiSpatialReuseCS");
            pull(ov.restirResolve,    "RtgiResolveUpsampleCS");
            pull(ov.offlinePathTrace, "RtgiOfflinePathTraceCS");
            giConfig.octEncodedGbufNormals = false; // RtMaterialOverride outputs RGBA16F signed world normals
            if (globalIllum.Initialize(dev12, dev11, giConfig, &ov, &err)) {
                readyModules.fetch_or(kRtModGlobalIllum, std::memory_order_release);
            }
        }

        // 7. RtReflections (8 SM 6.5 shaders)
        {
            RtReflectionsShaders bc{};
            auto set = [](RtShaderBytecodeView& dst, RawBlob b) { dst.data = b.data; dst.size = b.size; };
            set(bc.buildHiZCs,           MVM_RESOLVE_BLOB(diskShaders, BuildHiZCS));
            set(bc.classifyAndSsrCs,     MVM_RESOLVE_BLOB(diskShaders, ClassifyAndSsrCS));
            set(bc.prepareIndirectCs,    MVM_RESOLVE_BLOB(diskShaders, PrepareIndirectCS));
            set(bc.traceReflCs,          MVM_RESOLVE_BLOB(diskShaders, TraceReflectionsCS));
            set(bc.resolveReflCs,        MVM_RESOLVE_BLOB(diskShaders, ResolveReflectionsCS));
            set(bc.scanGlassTilesCs,     MVM_RESOLVE_BLOB(diskShaders, ScanGlassTilesCS));
            set(bc.prepareGlassIndirect, MVM_RESOLVE_BLOB(diskShaders, PrepareGlassIndirectCS));
            set(bc.traceCompositeGlass,  MVM_RESOLVE_BLOB(diskShaders, TraceAndCompositeGlassCS));
            if (bc.buildHiZCs.Valid() && bc.traceReflCs.Valid() && reflDescBase != RT_INVALID_INDEX) {
                RtReflectionsHeapSlice slice{};
                slice.shaderVisibleHeap = dxr.BindlessHeap();
                slice.baseSlot = reflDescBase;
                slice.slotCount = kReflDescCount;
                slice.descriptorSize = dxr.DescriptorSize();
                slice.bindlessTexSpace1    = dxr.BindlessTexTableGpuHandle();
                slice.bindlessVbSpace2     = dxr.BindlessGeoTableGpuHandle();
                slice.bindlessIbSpace3     = dxr.BindlessGeoTableGpuHandle();
                slice.bindlessTriMatSpace4 = dxr.BindlessGeoTableGpuHandle();
                if (reflections.Initialize(dev12, dev11, bc, slice, err)) {
                    readyModules.fetch_or(kRtModReflections, std::memory_order_release);
                }
            }
        }

        // 8. RtVolumetrics (12 SM 6.5 shaders)
        {
            RtVolumetricsBytecode bc{};
            auto set = [](D3D12_SHADER_BYTECODE& dst, RawBlob b) { dst.pShaderBytecode = b.data; dst.BytecodeLength = b.size; };
            set(bc.smokeVolumeLightCs,  MVM_RESOLVE_BLOB(diskShaders, SmokeVolumeLightCS));
            set(bc.buildFroxelHiZCs,    MVM_RESOLVE_BLOB(diskShaders, BuildFroxelHiZCS));
            set(bc.froxelDensityCs,     MVM_RESOLVE_BLOB(diskShaders, FroxelDensityCS));
            set(bc.froxelLightInjectCs, MVM_RESOLVE_BLOB(diskShaders, FroxelLightInjectCS));
            set(bc.froxelIntegrateCs,   MVM_RESOLVE_BLOB(diskShaders, FroxelIntegrateCS));
            set(bc.froxelCompositeCs,   MVM_RESOLVE_BLOB(diskShaders, FroxelCompositeCS));
            set(bc.rainSimAndCullCs,    MVM_RESOLVE_BLOB(diskShaders, RainSimAndCullCS));
            set(bc.rainTileBinCs,       MVM_RESOLVE_BLOB(diskShaders, RainTileBinCS));
            set(bc.rainCompositeCs,     MVM_RESOLVE_BLOB(diskShaders, RainCompositeCS));
            set(bc.debrisSimAndEmitCs,  MVM_RESOLVE_BLOB(diskShaders, DebrisSimAndEmitCS));
            set(bc.debrisTileBinCs,     MVM_RESOLVE_BLOB(diskShaders, DebrisTileBinCS));
            set(bc.debrisCompositeCs,   MVM_RESOLVE_BLOB(diskShaders, DebrisCompositeCS));
            if (bc.HasFroxelCore() && dxr.D3D11Device5()) {
                if (volumetrics.Initialize(dev12, dxr.D3D11Device5(), bc)) {
                    readyModules.fetch_or(kRtModVolumetrics, std::memory_order_release);
                }
            }
        }

        return true;
    }

    bool EnsureResolutionTargets(uint32_t w, uint32_t h) {
        if (w == 0u || h == 0u || !dxr.IsReady()) return false;
        if (width == w && height == h && postOutputShared.IsValid()) return true;

        dxr.Drain();
        ReleaseResolutionTargets();

        width = w;
        height = h;
        widthAtomic.store(w, std::memory_order_release);
        heightAtomic.store(h, std::memory_order_release);
        hasPrevFrame = false;

        dxr.OnResize(w, h);
        rayScene.OnResize(w, h);
        RtLighting::OnResize(w, h);

        if (!dxr.CreateSharedTexture2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, false, stageDSceneHdr, "RtStageDSceneHdr") ||
            !dxr.CreateSharedTexture2D(w, h, DXGI_FORMAT_R32_FLOAT, false, stageDSmokeAbsorb, "RtStageDSmokeAbsorb") ||
            !dxr.CreateSharedTexture2D(w, h, DXGI_FORMAT_R10G10B10A2_UNORM, false, postOutputShared, "RtPostOutputShared")) {
            SetLastError("RtLightingPipeline: failed to create shared interop Texture2Ds");
            return false;
        }

        if (!dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true, gbufDiffuseAoLinear, "RtGbufDiffuseAoLinear") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true, combinedDirectHdr, "RtCombinedDirectHdr") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true, litOpaqueHdr, "RtLitOpaqueHdr") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true, prevLitHdr, "RtPrevLitHdr") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true, compositeHdr, "RtCompositeHdr") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R10G10B10A2_UNORM, true, postOutputPrivate, "RtPostOutputPrivate") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R10G10B10A2_UNORM, true, nrdBaseNormRough, "RtNrdBaseNormRough") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true, denoisedDiff, "RtDenoisedDiff") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true, denoisedSpec, "RtDenoisedSpec") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R16_FLOAT, true, denoisedSunVis, "RtDenoisedSunVis") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, true, denoisedSunTrans, "RtDenoisedSunTrans") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R32_FLOAT, false, prevDepth12, "RtPrevDepth12") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, false, prevNormalRough12, "RtPrevNormalRough12") ||
            !dxr.CreatePrivateTexture2D(w, h, DXGI_FORMAT_R32_UINT, false, prevMatMetaNg12, "RtPrevMatMetaNg12")) {
            SetLastError("RtLightingPipeline: failed to create private intermediate Texture2Ds");
            return false;
        }

        std::string err;
        const uint32_t mods = ReadyModules();
        const bool fullResDi = (qualityPreset == RT_QUALITY_HIGH || qualityPreset == RT_QUALITY_OFFLINE);
        const bool halfResGi = (qualityPreset == RT_QUALITY_PERF || qualityPreset == RT_QUALITY_BALANCED);
        if (mods & kRtModHdriSky)          hdriSky.OnResize(w, h);
        if (mods & kRtModMaterialOverride) matOverridePass.ResizeOutputs(w, h);
        if (mods & kRtModDirectLight)      directLight.EnsureResolution(w, h, fullResDi, &err);
        if (mods & kRtModDenoiser)         denoiser.EnsureResolution(w, h, err);
        if (mods & kRtModAiDenoiser)       aiDenoiser.OnResize();
        if (mods & kRtModGlobalIllum)      globalIllum.EnsureResolution(w, h, qualityPreset, halfResGi, &err);
        if (mods & kRtModReflections)      reflections.Resize(w, h, err);
        if (mods & kRtModVolumetrics)      volumetrics.OnResize(w, h);

        return true;
    }

    void ResetSharedGBufferHandles() {
        gbufViewZ12.Reset();
        gbufNormalRough12.Reset();
        gbufDiffuseAo12.Reset();
        gbufSpecF0Metal12.Reset();
        gbufEmissive12.Reset();
        gbufMatMetaNg12.Reset();
        gbufRawDepth12.Reset();
        gbufMotionVec12.Reset();
    }

    void ReleaseResolutionTargets() {
        ResetSharedGBufferHandles();
        glassDepth12.Reset();
        glassTintOpacity12.Reset();
        glassNormalRough12.Reset();
        glassMotion12.Reset();
        gbufAllocW = gbufAllocH = gbufAllocMsaa = gbufAllocQuality = 0u;

        dxr.ReleaseSharedTexture2D(stageDSceneHdr);
        dxr.ReleaseSharedTexture2D(stageDSmokeAbsorb);
        dxr.ReleaseSharedTexture2D(postOutputShared);
        dxr.ReleaseSharedTexture2D(linearHdrExportShared);
        dxr.ReleaseSharedTexture2D(eeveeGiShared);
        cachedSmokeAbsTex.Reset();
        cachedSmokeAbsSrv.Reset();
        dxr.ReleasePrivateTexture2D(dynMvTarget);
        dxr.ReleasePrivateTexture2D(dynMatMetaTarget);
        dynMvRtvHeap.Reset();
        if (exrExternalSourceBound) {
            RenderHdrCapture_SetExternalLinearHdrSource(nullptr);
            exrExternalSourceBound = false;
        }

        dxr.ReleasePrivateTexture2D(gbufDiffuseAoLinear);
        dxr.ReleasePrivateTexture2D(combinedDirectHdr);
        dxr.ReleasePrivateTexture2D(litOpaqueHdr);
        dxr.ReleasePrivateTexture2D(prevLitHdr);
        dxr.ReleasePrivateTexture2D(compositeHdr);
        dxr.ReleasePrivateTexture2D(postOutputPrivate);
        dxr.ReleasePrivateTexture2D(nrdBaseNormRough);
        dxr.ReleasePrivateTexture2D(denoisedDiff);
        dxr.ReleasePrivateTexture2D(denoisedSpec);
        dxr.ReleasePrivateTexture2D(denoisedSunVis);
        dxr.ReleasePrivateTexture2D(denoisedSunTrans);
        dxr.ReleasePrivateTexture2D(prevDepth12);
        dxr.ReleasePrivateTexture2D(prevNormalRough12);
        dxr.ReleasePrivateTexture2D(prevMatMetaNg12);
    }

    void ApplyQualityPresetSettings() {
        const uint32_t mods = ReadyModules();
        const uint32_t curEng = CurrentEngineMode();
        const bool isEevee = (curEng == RT_ENGINE_RASTER_GI);
        volSettings.qualityPreset = qualityPreset;
        giConfig.halfResInteractive = (qualityPreset == RT_QUALITY_PERF || qualityPreset == RT_QUALITY_BALANCED);
        giConfig.cacheUpdateStride = (isEevee || qualityPreset == RT_QUALITY_PERF) ? 6u
                                   : ((qualityPreset == RT_QUALITY_BALANCED) ? 6u : 4u);
        giConfig.enableSpatialVisRay = (!isEevee && qualityPreset != RT_QUALITY_PERF);
        const uint32_t effSpp = ComputeEffectiveGiSpp(curEng, qualityPreset, giSppOverrideAtomic.load(std::memory_order_acquire));
        giConfig.interactiveSpp = effSpp;
        effectiveGiSppAtomic.store(effSpp, std::memory_order_release);
        denoiserConfig.atrousIterations = (isEevee || qualityPreset == RT_QUALITY_PERF) ? 2u : 3u;
        denoiserConfig.backend = (qualityPreset == RT_QUALITY_OFFLINE)
            ? RtDenoiserBackend::BypassOff : RtDenoiserBackend::SvgfBuiltin;
        if (mods & kRtModDenoiser) denoiser.SetConfig(denoiserConfig);
        if (mods & kRtModGlobalIllum) globalIllum.UpdateConfig(giConfig);
        if (width > 0u && height > 0u) {
            dxr.Drain();
            std::string err;
            const bool fullResDi = (qualityPreset == RT_QUALITY_HIGH || qualityPreset == RT_QUALITY_OFFLINE);
            if (mods & kRtModDirectLight) directLight.EnsureResolution(width, height, fullResDi, &err);
            if (mods & kRtModGlobalIllum) globalIllum.EnsureResolution(width, height, qualityPreset, giConfig.halfResInteractive, &err);
        }
    }

    void RefreshSharedGBufferHandles() {
        ID3D12Device* dev = dxr.Device5();
        const RtGBufferSharedHandles h = gbuffer.GetSharedHandles();
        if (!dev || !h.sharedNtHandlesValid) return;
        // Never release an in-flight DX12 shared G-Buffer ID3D12Resource before GPU completion!
        const bool anyReplacing =
            gbufViewZ12.NeedsReplace(h.viewZ) ||
            gbufNormalRough12.NeedsReplace(h.normalRoughness) ||
            gbufDiffuseAo12.NeedsReplace(h.diffuseAO) ||
            gbufSpecF0Metal12.NeedsReplace(h.specularF0Metallic) ||
            gbufEmissive12.NeedsReplace(h.emissive) ||
            gbufMatMetaNg12.NeedsReplace(h.matMetaNg) ||
            gbufRawDepth12.NeedsReplace(h.rawDepth) ||
            gbufMotionVec12.NeedsReplace(h.motionVectors);
        if (anyReplacing) {
            dxr.Drain();
        }
        gbufViewZ12.Sync(dev, h.viewZ);
        gbufNormalRough12.Sync(dev, h.normalRoughness);
        gbufDiffuseAo12.Sync(dev, h.diffuseAO);
        gbufSpecF0Metal12.Sync(dev, h.specularF0Metallic);
        gbufEmissive12.Sync(dev, h.emissive);
        gbufMatMetaNg12.Sync(dev, h.matMetaNg);
        gbufRawDepth12.Sync(dev, h.rawDepth);
        gbufMotionVec12.Sync(dev, h.motionVectors);
    }

    void RefreshSharedGlassHandles() {
        ID3D12Device* dev = dxr.Device5();
        const GlassGBufferViews& v = GetGlassGBufferViews();
        if (!dev) return;
        const bool anyReplacing =
            glassDepth12.NeedsReplace(v.sharedDepthHandle) ||
            glassTintOpacity12.NeedsReplace(v.sharedTintOpacityHandle) ||
            glassNormalRough12.NeedsReplace(v.sharedNormalRoughHandle) ||
            glassMotion12.NeedsReplace(v.sharedMotionHandle);
        if (anyReplacing) {
            dxr.Drain();
        }
        glassDepth12.Sync(dev, v.sharedDepthHandle);
        glassTintOpacity12.Sync(dev, v.sharedTintOpacityHandle);
        glassNormalRough12.Sync(dev, v.sharedNormalRoughHandle);
        glassMotion12.Sync(dev, v.sharedMotionHandle);
    }
};

// ============================================================================
// Public Helpers & Singleton
// ============================================================================
const char* RtPipelineModeName(RtPipelineMode mode) noexcept {
    switch (mode) {
    case RtPipelineMode::Off:         return "off";
    case RtPipelineMode::DebugAlbedo: return "debug_albedo";
    case RtPipelineMode::DebugNormal: return "debug_normal";
    case RtPipelineMode::DebugMat:    return "debug_mat";
    case RtPipelineMode::GBuffer:     return "gbuffer";
    case RtPipelineMode::Direct:      return "direct";
    case RtPipelineMode::Rtgi:        return "rtgi";
    case RtPipelineMode::Reflections: return "reflections";
    case RtPipelineMode::Full:        return "full";
    default:                          return "off";
    }
}

const char* RtQualityPresetName(uint32_t preset) noexcept {
    switch (preset) {
    case RT_QUALITY_PERF:     return "perf";
    case RT_QUALITY_BALANCED: return "balanced";
    case RT_QUALITY_HIGH:     return "high";
    case RT_QUALITY_OFFLINE:  return "offline";
    default:                  return "balanced";
    }
}

const char* RtEngineModeName(uint32_t engineMode) noexcept {
    switch (engineMode) {
    case RT_ENGINE_OFF:       return "off";
    case RT_ENGINE_RASTER_GI: return "raster_gi";
    case RT_ENGINE_HYBRID:    return "hybrid";
    case RT_ENGINE_FULL:      return "full";
    case RT_ENGINE_OFFLINE:   return "offline";
    default:                  return "off";
    }
}

uint32_t RtDefaultFeatureMaskForEngine(uint32_t engineMode, uint32_t qualityPreset) noexcept {
    switch (engineMode) {
    case RT_ENGINE_OFF:       return RT_FEAT_NONE;
    case RT_ENGINE_RASTER_GI: return RT_FEAT_EEVEE_DEFAULT;
    case RT_ENGINE_HYBRID:    return RT_FEAT_HYBRID_DEFAULT;
    case RT_ENGINE_FULL:
        return (qualityPreset == RT_QUALITY_PERF) ? RT_FEAT_PERF_DEFAULT : RT_FEAT_FULL_MASK;
    case RT_ENGINE_OFFLINE:   return RT_FEAT_FULL_MASK;
    default:                  return RT_FEAT_NONE;
    }
}

uint32_t RtNativeGBufferKeepMask(uint32_t featureMask, bool volActive) noexcept {
    if (featureMask == RT_FEAT_NONE) return RT_GBUF_KEEP_ALL_NATIVE;
    uint32_t keep = RT_GBUF_KEEP_NONE;
    if ((featureMask & RT_FEAT_DIRECT_SUN) == 0u)   keep |= RT_GBUF_KEEP_NATIVE_DIRECT_SUN;
    if ((featureMask & RT_FEAT_LOCAL_LIGHTS) == 0u) keep |= RT_GBUF_KEEP_NATIVE_LOCAL_LIGHTS;
    if ((featureMask & (RT_FEAT_RTGI | RT_FEAT_DIRECT_SUN | RT_FEAT_LOCAL_LIGHTS)) == 0u) {
        keep |= RT_GBUF_KEEP_NATIVE_GI;
    }
    if ((featureMask & RT_FEAT_REFLECTIONS) == 0u)  keep |= RT_GBUF_KEEP_NATIVE_SPEC;
    // Native fog only where native sunlight also stays; see RtSuppressionConfigFromFeatures.
    if ((featureMask & RT_FEAT_DIRECT_SUN) == 0u &&
        ((featureMask & RT_FEAT_VOLUMETRICS) == 0u || !volActive)) {
        keep |= RT_GBUF_KEEP_NATIVE_FOG;
    }
    return keep;
}

RtLightingPipeline& RtLightingPipeline::Instance() {
    static RtLightingPipeline s_instance;
    return s_instance;
}

void RtLightingPipeline::SetGroundCover(float r, float g, float b, float amount) {
    m_impl->matOverrideState.SetGroundCover(r, g, b, amount);
}

RtLightingPipeline::RtLightingPipeline() : m_impl(std::make_unique<Impl>()) {}

RtLightingPipeline::~RtLightingPipeline() {
    Shutdown();
}

// ============================================================================
// Lifecycle & Map Loading
// ============================================================================
bool RtLightingPipeline::Initialize(ID3D11Device* d3d11Device, const wchar_t* shaderDir) {
    if (!d3d11Device) {
        m_impl->SetLastError("RtLightingPipeline::Initialize: null ID3D11Device");
        return false;
    }
    if (m_impl->initialized.load(std::memory_order_acquire) && m_impl->d3d11Device.Get() == d3d11Device) {
        return true;
    }
    // Preserve CS2 pixel shaders and any queued map occlusion created at startup/map load
    // before lazy Initialize() runs (Shutdown() below resets those queues).
    std::vector<Impl::PendingPixelShader> savedStartupPs;
    {
        std::lock_guard<std::mutex> lock(m_impl->pendingPsMutex);
        savedStartupPs.swap(m_impl->pendingPsQueue);
    }
    std::shared_ptr<const Environment::OcclusionMesh> savedPendingOcc;
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        savedPendingOcc = m_impl->pendingOcclusionLoad;
    }
    Shutdown();

    m_impl->d3d11Device = d3d11Device;
    m_impl->shaderDirW = (shaderDir && shaderDir[0]) ? std::wstring(shaderDir) : DefaultShaderDir().wstring();
    m_impl->LoadDiskShaders(std::filesystem::path(m_impl->shaderDirW));

    // Phase 0: Unified DXR 1.1 context + RayScene
    if (!m_impl->dxr.Initialize(d3d11Device)) {
        m_impl->SetLastError("RtDxrContext::Initialize failed: " + m_impl->dxr.LastError());
        Shutdown();
        return false;
    }
    m_impl->readyModules.fetch_or(kRtModDxrContext, std::memory_order_release);

    if (!m_impl->rayScene.Initialize(&m_impl->dxr)) {
        m_impl->SetLastError("RtRayScene::Initialize failed: " + m_impl->rayScene.LastError());
        Shutdown();
        return false;
    }
    m_impl->readyModules.fetch_or(kRtModRayScene, std::memory_order_release);

    // Try loading disk shaders for RtRayScene too (if rt_shaders/ exists)
    if (!m_impl->shaderDirW.empty()) {
        std::error_code ec;
        if (std::filesystem::is_directory(std::filesystem::path(m_impl->shaderDirW), ec)) {
            m_impl->rayScene.ReloadShadersFromDisk(m_impl->shaderDirW.c_str());
        }
    }

    // Phase 1 D3D11 subsystems: RtGBuffer + RtDisplayBlit
    if (m_impl->gbuffer.Initialize(d3d11Device)) {
        std::vector<Impl::PendingPixelShader> latePs;
        {
            std::lock_guard<std::mutex> lock(m_impl->pendingPsMutex);
            m_impl->readyModules.fetch_or(kRtModGBuffer, std::memory_order_release);
            latePs.swap(m_impl->pendingPsQueue);
        }
        auto replayVec = [&](const std::vector<Impl::PendingPixelShader>& list) {
            for (const auto& entry : list) {
                if (!entry.ps || entry.bytecode.empty()) continue;
                ComPtr<ID3D11Device> psDev;
                entry.ps->GetDevice(&psDev);
                if (psDev.Get() == d3d11Device) {
                    m_impl->gbuffer.NotePixelShader(entry.ps.Get(), entry.bytecode.data(), entry.bytecode.size());
                }
            }
        };
        replayVec(savedStartupPs);
        replayVec(latePs);
        m_impl->startupPsReplayed.store(uint32_t(savedStartupPs.size() + latePs.size()), std::memory_order_relaxed);
    }
    if (m_impl->displayBlit.Initialize(d3d11Device)) {
        m_impl->readyModules.fetch_or(kRtModDisplayBlit, std::memory_order_release);
    }

    // Reserve disjoint descriptor slices inside the single unified BindlessHeap
    m_impl->hdriDescBase        = m_impl->dxr.AllocateGeneralRange(kHdriDescCount);
    m_impl->matOverrideDescBase = m_impl->dxr.AllocateGeneralRange(kMatOverrideDescCount);
    m_impl->directDescBase      = m_impl->dxr.AllocateGeneralRange(kDirectDescCount);
    m_impl->actorDescBase       = m_impl->dxr.AllocateGeneralRange(kActorDescCount);
    m_impl->denoiserDescBase    = m_impl->dxr.AllocateGeneralRange(kDenoiserDescCount);
    m_impl->giDescBase          = m_impl->dxr.AllocateGeneralRange(kGiDescCount);
    m_impl->reflDescBase        = m_impl->dxr.AllocateGeneralRange(kReflDescCount);
    m_impl->volDescBase         = m_impl->dxr.AllocateGeneralRange(kVolDescCount);
    m_impl->combineDescBase     = m_impl->dxr.AllocateGeneralRange(kCombineDescCount);
    m_impl->InitCombinePipeline();

    // Per-ring smoke volume upload buffers for RtReflections
    for (uint32_t s = 0; s < RT_FRAME_RING_SLOTS; ++s) {
        m_impl->smokesUpload[s] = m_impl->dxr.CreateBuffer(
            sizeof(RtSmokeVolume) * RT_MAX_SMOKES,
            D3D12_HEAP_TYPE_UPLOAD,
            D3D12_RESOURCE_STATE_GENERIC_READ);
        if (m_impl->smokesUpload[s]) {
            D3D12_RANGE empty{};
            void* mapped = nullptr;
            if (SUCCEEDED(m_impl->smokesUpload[s]->Map(0, &empty, &mapped))) {
                m_impl->smokesMapped[s] = static_cast<uint8_t*>(mapped);
            }
        }
    }

    // Phases 1-4 DX12 subsystems (each degrades gracefully if its shaders aren't compiled yet)
    m_impl->InitDx12Subsystems();

    // Restore map occlusion queued before lazy Initialize() so frame 1 builds the map BLAS
    // immediately on OnBeginFrame (unless a newer map load or unload arrived concurrently).
    if (savedPendingOcc) {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        if (!m_impl->pendingOcclusionLoad && !m_impl->pendingMapUnload) {
            m_impl->lastLoadedOcclusionPtr = savedPendingOcc.get();
            m_impl->pendingOcclusionLoad = std::move(savedPendingOcc);
        }
    }

    m_impl->initialized.store(true, std::memory_order_release);
    m_impl->SetLastError("");
    return true;
}

void RtLightingPipeline::Shutdown() {
    if (!m_impl) return;

    // Restore Layer 0 native CS2 lighting cleanly
    SetLayer0Takeover(false);

    if (m_impl->dxr.IsReady()) {
        m_impl->dxr.Drain();
    }

    m_impl->volumetrics.Shutdown();
    m_impl->reflections.Shutdown();
    m_impl->globalIllum.Shutdown();
    m_impl->aiDenoiser.Shutdown();
    m_impl->denoiser.Shutdown();
    m_impl->actorSkin.Shutdown();
    m_impl->directLight.Shutdown();
    m_impl->matOverridePass.Shutdown();
    m_impl->hdriSky.Shutdown();
    m_impl->displayBlit.Shutdown();
    m_impl->gbuffer.Shutdown();
    RtLighting::Shutdown();

    for (uint32_t s = 0; s < RT_FRAME_RING_SLOTS; ++s) {
        if (m_impl->smokesUpload[s] && m_impl->smokesMapped[s]) {
            m_impl->smokesUpload[s]->Unmap(0, nullptr);
            m_impl->smokesMapped[s] = nullptr;
        }
        m_impl->smokesUpload[s].Reset();
    }

    m_impl->ReleaseResolutionTargets();

    auto freeRange = [&](uint32_t& base, uint32_t count) {
        if (base != RT_INVALID_INDEX && m_impl->dxr.IsReady()) {
            m_impl->dxr.FreeGeneralRange(base, count);
        }
        base = RT_INVALID_INDEX;
    };
    m_impl->combinePso.Reset();
    m_impl->combineRootSig.Reset();
    freeRange(m_impl->combineDescBase,     kCombineDescCount);
    freeRange(m_impl->volDescBase,         kVolDescCount);
    freeRange(m_impl->reflDescBase,        kReflDescCount);
    freeRange(m_impl->giDescBase,          kGiDescCount);
    freeRange(m_impl->denoiserDescBase,    kDenoiserDescCount);
    freeRange(m_impl->actorDescBase,       kActorDescCount);
    freeRange(m_impl->directDescBase,      kDirectDescCount);
    freeRange(m_impl->matOverrideDescBase, kMatOverrideDescCount);
    freeRange(m_impl->hdriDescBase,        kHdriDescCount);

    m_impl->rayScene.Shutdown();
    m_impl->dxr.Shutdown();
    if (m_impl->exrExternalSourceBound) {
        RenderHdrCapture_SetExternalLinearHdrSource(nullptr);
        m_impl->exrExternalSourceBound = false;
    }

    m_impl->d3d11Device.Reset();
    m_impl->initialized.store(false, std::memory_order_release);
    m_impl->readyModules.store(0u, std::memory_order_release);
    m_impl->width = 0u;
    m_impl->height = 0u;
    m_impl->widthAtomic.store(0u, std::memory_order_release);
    m_impl->heightAtomic.store(0u, std::memory_order_release);
    m_impl->hasPrevFrame = false;
    m_impl->debugTonemapTriggered = false;
    m_impl->frameMode = RtPipelineMode::Off;
    {
        std::lock_guard<std::mutex> lock(m_impl->pendingPsMutex);
        m_impl->pendingPsQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        m_impl->lastLoadedOcclusionPtr = nullptr;
        m_impl->pendingOcclusionLoad.reset();
        m_impl->pendingMapUnload = false;
    }
}

bool RtLightingPipeline::OnResize(uint32_t width, uint32_t height) {
    if (!m_impl->initialized.load(std::memory_order_acquire)) return false;
    return m_impl->EnsureResolutionTargets(width, height);
}

bool RtLightingPipeline::OnMapLoaded(const Environment::OcclusionMesh& mesh) {
    const uint32_t mods = m_impl->ReadyModules();
    if (!m_impl->initialized.load(std::memory_order_acquire) || !(mods & kRtModRayScene)) return false;

    // #283: Consume any pending map unload / queued occlusion load BEFORE building BLASes so
    // a subsequent OnBeginFrame() can never destroy the newly-built map or build it twice.
    bool wasPendingUnload = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        wasPendingUnload = m_impl->pendingMapUnload;
        m_impl->pendingMapUnload = false;
        m_impl->pendingOcclusionLoad.reset();
        m_impl->lastLoadedOcclusionPtr = &mesh;
    }

    m_impl->dxr.Drain();
    if (wasPendingUnload) {
        m_impl->rayScene.UnloadMap();
        if (mods & kRtModActorSkin)   m_impl->actorSkin.OnMapUnloaded();
        if (mods & kRtModVolumetrics) m_impl->volumetrics.OnMapUnloaded();
    }

    const bool ok = m_impl->rayScene.OnMapLoaded(mesh);
    if (ok) {
        if (mods & kRtModGlobalIllum) m_impl->globalIllum.OnMapChanged();
        if (mods & kRtModAiDenoiser)  m_impl->aiDenoiser.ResetHistory();
        if (mods & kRtModDenoiser)    m_impl->denoiser.ResetHistory();
        m_impl->hasPrevFrame = false;
        m_impl->progressiveSampleCount = 0u;
    } else {
        m_impl->SetLastError(m_impl->rayScene.LastError());
    }
    return ok;
}

bool RtLightingPipeline::OnMapLoaded(const Environment::RtVisualScene& rtScene, const std::string& contentKey) {
    const uint32_t mods = m_impl->ReadyModules();
    if (!m_impl->initialized.load(std::memory_order_acquire) || !(mods & kRtModRayScene)) return false;

    // #283: Consume any pending map unload / queued occlusion load BEFORE building BLASes so
    // a subsequent OnBeginFrame() can never destroy the newly-built map or build it twice.
    bool wasPendingUnload = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        wasPendingUnload = m_impl->pendingMapUnload;
        m_impl->pendingMapUnload = false;
        m_impl->pendingOcclusionLoad.reset();
    }

    m_impl->dxr.Drain();
    if (wasPendingUnload) {
        m_impl->rayScene.UnloadMap();
        if (mods & kRtModActorSkin)   m_impl->actorSkin.OnMapUnloaded();
        if (mods & kRtModVolumetrics) m_impl->volumetrics.OnMapUnloaded();
    }

    const bool ok = m_impl->rayScene.OnMapLoaded(rtScene, contentKey);
    if (ok) {
        if (mods & kRtModGlobalIllum) m_impl->globalIllum.OnMapChanged();
        if (mods & kRtModAiDenoiser)  m_impl->aiDenoiser.ResetHistory();
        if (mods & kRtModDenoiser)    m_impl->denoiser.ResetHistory();
        m_impl->hasPrevFrame = false;
        m_impl->progressiveSampleCount = 0u;
    } else {
        m_impl->SetLastError(m_impl->rayScene.LastError());
    }
    return ok;
}

void RtLightingPipeline::OnMapUnloaded() {
    OnLayer0LevelInit();
    // Defer DX12 unload to the D3D11 render thread (top of OnBeginFrame) so main-thread
    // level transitions never race with an active DX12 command list.
    std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
    m_impl->guiSyncTracker.Reset();
    m_impl->lastLoadedOcclusionPtr = nullptr;
    m_impl->pendingOcclusionLoad.reset();
    m_impl->activeSmokes.clear();
    m_impl->mapDefaultSkySeeded = false;
    m_impl->pendingMapSkySeed = false;
    m_impl->pendingMapUnload = true;
}

void RtLightingPipeline::SetMapLoaded(bool loaded) {
    if (m_impl->mapLoadedAtomic.exchange(loaded, std::memory_order_acq_rel) == loaded) return;
    // Leaving a map: hand the game's own lighting back at once, without touching the old map's entities.
    if (!loaded) OnLayer0LevelInit();
}

std::shared_ptr<RtActorFrameSnapshot> RtLightingPipeline::RunMainThreadFrame(float dt, const Environment::Frame* envFrame) {
    const RtPipelineMode curMode = m_impl->RunningMode();
    const uint32_t effFeat = m_impl->ResolveEffectiveFeatureMask(curMode, m_impl->CurrentFeatureMask());
    const bool volActiveMain = m_impl->volActiveAtomic.load(std::memory_order_acquire);
    const bool suppressActive = Impl::NeedsSuppressionAndGBuffer(curMode) && (effFeat != RT_FEAT_NONE);
    const bool replaceTonemapMain = ReplacesNativeTonemap();
    const RtSuppressionConfig layer0Cfg = suppressActive
        ? RtSuppressionConfigFromFeatures(effFeat, volActiveMain, replaceTonemapMain, /*suppressFrost=*/true)
        : RtSuppressionConfig{};
    // Sole runtime caller of Layer 0 (main-thread-only).
    RunLayer0MainThreadFrame(layer0Cfg);

    if (envFrame) {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        m_impl->relightScene = envFrame->relight;
        m_impl->envScene = envFrame->scene;
        m_impl->demoTime = envFrame->time;

        m_impl->activeSmokes.clear();
        const size_t nSmokes = (std::min)(envFrame->smokes.size(), size_t(RT_MAX_SMOKES));
        m_impl->activeSmokes.reserve(nSmokes);
        for (size_t i = 0; i < nSmokes; ++i) {
            RtSmokeVolume sv{};
            sv.centerAndRadius = {
                envFrame->smokes[i].center.x,
                envFrame->smokes[i].center.y,
                envFrame->smokes[i].center.z,
                envFrame->smokes[i].radius,
            };
            sv.colorAndDensity = {0.72f, 0.74f, 0.78f, 0.018f};
            m_impl->activeSmokes.push_back(sv);
        }
        // Queue map load for the D3D11 render thread (never touch DX12/RtRayScene from main thread!).
        if (envFrame->occlusion && envFrame->occlusion.get() != m_impl->lastLoadedOcclusionPtr) {
            m_impl->lastLoadedOcclusionPtr = envFrame->occlusion.get();
            m_impl->pendingOcclusionLoad = envFrame->occlusion;
            m_impl->mapDefaultSkySeeded = false;
        }
        // Seed default procedural sky/sun ratio once per map from light_environment (#335 #4)
        // when the user hasn't explicitly overridden HDRI/sun settings.
        if (!m_impl->userEditedHdriSun && !m_impl->mapDefaultSkySeeded &&
            m_impl->queuedHdriSettings.useProcedural &&
            (envFrame->relight.sunBrightness > 0.0f || envFrame->relight.skyIntensity > 0.0f)) {
            m_impl->queuedMapSunBrightness = envFrame->relight.sunBrightness;
            m_impl->queuedMapSkyIntensity  = envFrame->relight.skyIntensity;
            m_impl->queuedMapSkyColor      = {envFrame->relight.skyColor.x, envFrame->relight.skyColor.y, envFrame->relight.skyColor.z};
            m_impl->queuedMapHasSunAngles  = envFrame->relight.hasSun;
            m_impl->queuedMapSunElevationDeg = envFrame->relight.sunAngles.x;
            m_impl->queuedMapSunAzimuthDeg   = envFrame->relight.sunAngles.y;
            m_impl->pendingMapSkySeed = true;
            m_impl->mapDefaultSkySeeded = true;
        }
    }

    // When native CS2 skybox is kept (Eevee / Hybrid without SkyReplacement) and user hasn't
    // manually overridden the sun, align SHaRC/RTGI sun direction with CS2's live map sun (#327 §4A).
    if (suppressActive && (effFeat & RT_FEAT_SKY_REPLACEMENT) == 0u) {
        float towardSun[3] = {0.0f, 0.0f, 1.0f};
        if (LightFx_SunReference(towardSun)) {
            const float len = std::sqrt(towardSun[0] * towardSun[0] + towardSun[1] * towardSun[1] + towardSun[2] * towardSun[2]);
            if (std::isfinite(len) && len > 1e-4f) {
                const float nx = towardSun[0] / len;
                const float ny = towardSun[1] / len;
                const float nz = std::clamp(towardSun[2] / len, -1.0f, 1.0f);
                const float azDeg = std::atan2(ny, nx) * kRtRadToDeg;
                const float elDeg = std::clamp(std::asin(nz) * kRtRadToDeg, 2.0f, 88.0f);
                std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
                if (!m_impl->userEditedHdriSun && m_impl->queuedHdriSettings.useProcedural) {
                    if (std::fabs(azDeg - m_impl->queuedNativeSunAzimuthDeg) > 0.25f ||
                        std::fabs(elDeg - m_impl->queuedNativeSunElevationDeg) > 0.25f) {
                        m_impl->queuedNativeSunAzimuthDeg = azDeg;
                        m_impl->queuedNativeSunElevationDeg = elDeg;
                        m_impl->pendingNativeSunSync = true;
                    }
                }
            }
        }
    }

    const bool rtNowActive = (curMode != RtPipelineMode::Off);
    const bool rtJustActivated = (rtNowActive && !m_impl->rtWasActiveMain);
    m_impl->rtWasActiveMain = rtNowActive;

    if (!rtNowActive) {
        m_impl->guiSyncTracker.Reset();
        return nullptr;
    }

    // Change-triggered GUI -> RtLightingPipeline sync (#252): untouched Look cards never clobber
    // `mirv_rt` CLI commands; SkyOrient / Color&Lens hit 0 ms paths without sky content rebuilds.
    {
        const RtGuiSnapshot guiSnap = CaptureLiveGuiSnapshot(envFrame);
        const RtGuiDelta d = m_impl->guiSyncTracker.Update(guiSnap, rtJustActivated);
        if (d.Any()) {
            if ((d.changedMask & RT_GUI_DELTA_WEATHER_RAIN) != 0u) {
                if (d.clearRainRequested) {
                    SyncEngineRainOverlayStrength(0.0f);
                } else if (d.rainActive && m_impl->useExistingEngineRainAtomic.load(std::memory_order_acquire)) {
                    SyncEngineRainOverlayStrength(d.rainStrength);
                }
            }
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            if (ApplyRtGuiDeltaToHdriSettings(d, m_impl->queuedHdriSettings)) {
                m_impl->pendingHdriSettings = true;
            }
            if ((d.changedMask & RT_GUI_DELTA_SKYBOX_SOURCE) != 0u) {
                if (d.loadCustomHdri && !d.customHdriPath.empty()) {
                    m_impl->pendingHdriAsyncPath = Utf8ToWide(d.customHdriPath);
                    m_impl->pendingHdriAsyncLoad = !m_impl->pendingHdriAsyncPath.empty();
                    m_impl->pendingHdriProcedural = false;
                    m_impl->activeHdriPreset = "custom";
                    m_impl->activeHdriPath = d.customHdriPath;
                } else if (d.switchToProceduralSky) {
                    m_impl->pendingHdriProcedural = true;
                    m_impl->pendingHdriAsyncLoad = false;
                    m_impl->activeHdriPreset = "golden";
                    m_impl->activeHdriPath.clear();
                }
            }
            if ((d.changedMask & RT_GUI_DELTA_FOG) != 0u) {
                m_impl->queuedGuiFog = d;
                m_impl->pendingGuiFog = true;
                m_impl->mirroredFog = d.fogEnabled ? std::clamp(d.fogBaseDensity / 0.002f, 0.0f, 1.0f) : 0.0f;
            }
            if ((d.changedMask & RT_GUI_DELTA_WET_PUDDLES) != 0u) {
                m_impl->queuedGuiWet = d;
                m_impl->pendingGuiWet = true;
                m_impl->mirroredWetness = d.wetness;
                m_impl->mirroredPuddles = d.puddleCoverage;
            }
            if ((d.changedMask & RT_GUI_DELTA_WEATHER_RAIN) != 0u) {
                m_impl->queuedRain = d.clearRainRequested ? 0.0f : (d.rainActive ? d.rainStrength : 0.0f);
                m_impl->pendingRain = true;
                m_impl->mirroredRain = m_impl->queuedRain;
            }
        }
    }

    // Collect Tier-1 CS2 actor poses safely on main thread; the caller queues them for this frame.
    if (!(m_impl->ReadyModules() & kRtModActorSkin)) return nullptr;
    auto poses = std::make_shared<RtActorFrameSnapshot>();
    CollectActorSnapshots_MainThread(dt > 0.0f ? dt : (1.0f / 64.0f), *poses);
    return poses;
}

void RtLightingPipeline::PublishActorPoses(std::shared_ptr<RtActorFrameSnapshot> poses) {
    if (poses && (m_impl->ReadyModules() & kRtModActorSkin))
        m_impl->actorSkin.PublishSnapshot(std::move(*poses));
}

// ============================================================================
// D3D11 Detour Hooks & Stack-Only RAII DrawScope
// ============================================================================
void RtLightingPipeline::NotePixelShaderCreated(ID3D11PixelShader* ps, const void* bytecode, size_t bytes) {
    RtLighting::NotePixelShaderCreated(ps, bytecode, bytes);
    if (m_impl->ReadyModules() & kRtModGBuffer) {
        m_impl->gbuffer.NotePixelShader(ps, bytecode, bytes);
        return;
    }
    if (!ps || !bytecode || bytes < 32u) return;
    bool forwardNow = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->pendingPsMutex);
        if (m_impl->ReadyModules() & kRtModGBuffer) {
            forwardNow = true;
        } else {
            // Never refuse one: a shader missed here stays black under ray tracing until CS2 restarts.
            // Shaders CS2 has let go of since (an earlier map or demo) are held only by this list.
            auto& queue = m_impl->pendingPsQueue;
            if (queue.size() >= m_impl->pendingPsPruneAt) {
                queue.erase(std::remove_if(queue.begin(), queue.end(), [](const Impl::PendingPixelShader& held) {
                    held.ps->AddRef();
                    return held.ps->Release() <= 1u;
                }), queue.end());
                m_impl->pendingPsPruneAt = (std::max)(Impl::kPendingPsPruneMin, queue.size() * 2u);
            }
            Impl::PendingPixelShader entry{};
            entry.ps = ps;
            entry.bytecode.assign(
                static_cast<const uint8_t*>(bytecode),
                static_cast<const uint8_t*>(bytecode) + bytes);
            m_impl->pendingPsQueue.push_back(std::move(entry));
        }
    }
    if (forwardNow) {
        m_impl->gbuffer.NotePixelShader(ps, bytecode, bytes);
    }
}

void RtLightingPipeline::NoteVertexShaderCreated(ID3D11VertexShader* vs, const char* debugName) {
    RtLighting::NoteVertexShaderCreated(vs, debugName);
}

void RtLightingPipeline::NoteBufferMutation(ID3D11Resource* resource) {
    RtLighting::NoteBufferMutation(resource);
}

void RtLightingPipeline::NoteBufferDestroyed(ID3D11Resource* resource) {
    RtLighting::NoteBufferDestroyed(resource);
}

bool RtLightingPipeline::NeedsDrawHooks() const {
    // The map check is here too: frameMode only moves on when a world frame begins.
    return m_impl->initialized.load(std::memory_order_acquire) &&
           m_impl->mapLoadedAtomic.load(std::memory_order_acquire) &&
           Impl::NeedsSuppressionAndGBuffer(m_impl->frameMode);
}

// One line per kind of draw and debug log: which shader went which way, and whether rays got to see it.
// A surface that is missing with ray tracing on shows here as captured=0.
static void LogDrawRouteOnce(ID3D11DeviceContext* ctx, DrawRoute route, bool captured) {
    static std::mutex mutex;
    static std::set<std::string> seen;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ctx->VSGetShader(&vs, nullptr, nullptr);
    ctx->PSGetShader(&ps, nullptr, nullptr);
    char vsName[256]{}, psName[256]{};
    ReadD3D11DebugName(vs.Get(), vsName, sizeof(vsName));
    ReadD3D11DebugName(ps.Get(), psName, sizeof(psName));
    ComPtr<ID3D11BlendState> blend;
    FLOAT factor[4]{};
    UINT sampleMask = 0u;
    ctx->OMGetBlendState(&blend, factor, &sampleMask);
    D3D11_BLEND_DESC bd{};
    if (blend) blend->GetDesc(&bd);
    ID3D11RenderTargetView* rtv[3]{};
    ctx->OMGetRenderTargets(3u, rtv, nullptr);
    int targets = 0;
    D3D11_RENDER_TARGET_VIEW_DESC vd{};
    for (ID3D11RenderTargetView* view : rtv) {
        if (!view) continue;
        if (++targets == 1) view->GetDesc(&vd);
        view->Release();
    }
    const FrameBoundaryState& at = GetBoundaryState();
    const D3D11_RENDER_TARGET_BLEND_DESC& b0 = bd.RenderTarget[0];
    char line[768]{};
    std::snprintf(line, sizeof(line),
                  "route=%d captured=%d seeThroughStage=%d raysDone=%d blend=%d/%d/%d coverage=%d writeMask=%u targets=%d "
                  "format=%d vs=%s ps=%s",
                  int(route), int(captured), int(at.translucentsBegan), int(at.syncADispatchedThisPresent),
                  int(b0.BlendEnable), int(b0.SrcBlend), int(b0.DestBlend), int(bd.AlphaToCoverageEnable),
                  unsigned(b0.RenderTargetWriteMask), targets, int(vd.Format), vsName, psName);
    std::lock_guard<std::mutex> lock(mutex);
    if (seen.size() < 4096u && seen.insert(line).second) MvmDebugLog_LinefAlways("rt.draw.route", "%s", line);
}

RtLightingPipeline::DrawScope::DrawScope(
    RtLightingPipeline* owner,
    ID3D11DeviceContext* ctx,
    const RtGBufferDrawDesc* gbufHint)
    : m_owner(owner),
      m_ctx(ctx),
      m_suppression(ctx, owner != nullptr && owner->NeedsDrawHooks())
{
    if (!owner || !ctx || !owner->NeedsDrawHooks() || m_suppression.ShouldSkipDraw()) {
        return;
    }
    const DrawRoute route = m_suppression.Route();
    if ((owner->m_impl->ReadyModules() & kRtModGBuffer) &&
        (route == DrawRoute::OpaqueSuppressAndGBuffer || route == DrawRoute::DecalSuppressAlbedo)) {
        RtGBufferDrawDesc desc{};
        char vsName[256]{};
        char psName[256]{};
        if (gbufHint) {
            desc = *gbufHint;
        } else {
            const auto& cls = m_suppression.Classification();
            desc.isViewmodel = cls.isViewmodel;
            desc.isSkybox3D  = cls.isSkybox3D;
            desc.isDecal     = (route == DrawRoute::DecalSuppressAlbedo);

            ComPtr<ID3D11VertexShader> vs;
            ComPtr<ID3D11PixelShader> ps;
            ctx->VSGetShader(&vs, nullptr, nullptr);
            ctx->PSGetShader(&ps, nullptr, nullptr);
            ReadD3D11DebugName(vs.Get(), vsName, sizeof(vsName));
            ReadD3D11DebugName(ps.Get(), psName, sizeof(psName));
            desc.vsDebugName = vsName[0] ? vsName : nullptr;

            const uint32_t fam = ClassifyShaderFamily(vsName, psName);
            if (fam & kFamilyWeapon) {
                desc.matClassHint = RT_MAT_CLASS_WEAPON_METAL;
                desc.extraFlags |= RT_GBUF_FLAG_WEAPON_F0_02;
            } else if (fam & kFamilyFoliage) {
                desc.matClassHint = RT_MAT_CLASS_FOLIAGE_LEAF;
                desc.extraFlags |= RT_GBUF_FLAG_FOLIAGE;
            } else if (fam & kFamilyGlass) {
                desc.matClassHint = RT_MAT_CLASS_GLASS;
                desc.extraFlags |= RT_GBUF_FLAG_GLASS_PROXY;
            } else if (fam & kFamilyWater) {
                desc.matClassHint = RT_MAT_CLASS_WATER;
                desc.extraFlags |= RT_GBUF_FLAG_WATER;
            }
            if (fam & kFamilyCharacter) {
                desc.extraFlags |= RT_GBUF_FLAG_DYNAMIC_ACTOR | RT_GBUF_FLAG_SKINNED;
            }
        }
        desc.keepNativeReflections = m_suppression.Classification().keepNativeReflections;
        owner->m_impl->gbuffer.BeginDraw(ctx, desc, m_gbufState);
    }
    if (MvmDebugLog_Active()) LogDrawRouteOnce(ctx, route, m_gbufState.active);
}

RtLightingPipeline::DrawScope::~DrawScope() {
    if (m_gbufState.active && m_owner && m_ctx) {
        m_owner->m_impl->gbuffer.EndDraw(m_ctx, m_gbufState);
    }
}

// ============================================================================
// Stage A -> F Frame Execution (Sync A + Sync B + DisplayBlit)
// ============================================================================
void RtLightingPipeline::OnBeginFrame(
    ID3D11Device* device,
    ID3D11DeviceContext* ctx,
    const RtLightingFrameParams& frameParams,
    uint32_t msaaCount,
    uint32_t msaaQuality)
{
    m_impl->frameStartTime = std::chrono::steady_clock::now();
    m_impl->syncARanThisFrame = false;
    m_impl->syncBRanThisFrame = false;
    m_impl->matOverrideRanThisFrame = false;
    m_impl->directRanThisFrame = false;
    m_impl->lightsUploadedThisFrame = false;
    m_impl->giRanThisFrame = false;
    m_impl->denoiserBeganThisFrame = false;
    m_impl->debugTonemapTriggered = false;
    m_impl->stageDSceneCopied = false;
    m_impl->stageDSmokeCopied = false;
    m_impl->eeveeInjectRanThisFrame = false;
    m_impl->eeveeLastDiagThisFrame = 1u; // 1=noTonemapCall until OnTonemapIntercept runs

    const RtPipelineMode prevMode = m_impl->frameMode;
    const RtPipelineMode activeMode = m_impl->RunningMode();
    const uint32_t prevEngineMode = m_impl->frameEngineMode;
    const uint32_t prevFeatureMask = m_impl->frameFeatureMask;
    const uint32_t activeEngineMode = m_impl->CurrentEngineMode();
    const uint32_t activeFeatureMask = m_impl->ResolveEffectiveFeatureMask(activeMode, m_impl->CurrentFeatureMask());
    m_impl->frameMode = activeMode;
    m_impl->frameEngineMode = activeEngineMode;
    m_impl->frameFeatureMask = activeFeatureMask;

    // Drain any queued map unload, offline accumulator release, or shader reload even when
    // mode == Off (if already initialized) so old map/offline VRAM is freed immediately.
    if (m_impl->initialized.load(std::memory_order_acquire)) {
        bool doUnload = false;
        bool doReloadWhileOff = false;
        bool doReleaseOfflineWhileOff = false;
        std::wstring reloadDirWhileOff;
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            if (m_impl->pendingMapUnload) {
                doUnload = true;
                m_impl->pendingMapUnload = false;
            }
            if (activeMode == RtPipelineMode::Off) {
                if (m_impl->pendingShaderReload) {
                    doReloadWhileOff = true;
                    reloadDirWhileOff = std::move(m_impl->pendingShaderReloadDir);
                    m_impl->pendingShaderReload = false;
                    m_impl->pendingShaderReloadDir.clear();
                }
                if (m_impl->pendingReleaseOfflineAccum) {
                    doReleaseOfflineWhileOff = true;
                    m_impl->pendingReleaseOfflineAccum = false;
                }
            }
        }
        if (doUnload) {
            const uint32_t mods = m_impl->ReadyModules();
            m_impl->dxr.Drain();
            m_impl->rayScene.UnloadMap();
            if (mods & kRtModActorSkin)   m_impl->actorSkin.OnMapUnloaded();
            if (mods & kRtModVolumetrics) m_impl->volumetrics.OnMapUnloaded();
            if (mods & kRtModGlobalIllum) m_impl->globalIllum.OnMapChanged();
            if (mods & kRtModAiDenoiser)  m_impl->aiDenoiser.ResetHistory();
            if (mods & kRtModDenoiser)    m_impl->denoiser.ResetHistory();
            m_impl->hasPrevFrame = false;
            m_impl->progressiveSampleCount = 0u;
        }
        if (doReleaseOfflineWhileOff) {
            m_impl->dxr.Drain();
            if (m_impl->ReadyModules() & kRtModDenoiser) {
                m_impl->denoiser.ReleaseOfflineAccumulators();
            }
            m_impl->progressiveSampleCount = 0u;
        }
        if (doReloadWhileOff) {
            ReloadShadersFromDisk(reloadDirWhileOff.empty() ? nullptr : reloadDirWhileOff.c_str(), nullptr);
        }
    }

    if (activeMode == RtPipelineMode::Off) {
        if (prevMode != RtPipelineMode::Off && m_impl->initialized.load(std::memory_order_acquire)) {
            const uint32_t mods = m_impl->ReadyModules();
            m_impl->dxr.Profiler().ResetHistory();
            if (mods & kRtModAiDenoiser) m_impl->aiDenoiser.ResetHistory();
            if (mods & kRtModDenoiser)   m_impl->denoiser.ResetHistory();
        }
        m_impl->lastFrameMs = 0.0;
        m_impl->lastFrameMsAtomic.store(0.0, std::memory_order_release);
        m_impl->hasPrevFrame = false;
        m_impl->progressiveSampleCount = 0u;
        if (m_impl->exrExternalSourceBound) {
            RenderHdrCapture_SetExternalLinearHdrSource(nullptr);
            m_impl->exrExternalSourceBound = false;
        }
        if (device && ctx) {
            RtLighting::BeginFrame(device, ctx, false, frameParams.renderDims.x, frameParams.renderDims.y,
                                   frameParams.depthParams.z > 0.5f);
        }
        return;
    }

    if (!m_impl->initialized.load(std::memory_order_acquire) && device) {
        Initialize(device, m_impl->shaderDirW.empty() ? nullptr : m_impl->shaderDirW.c_str());
    }
    if (!m_impl->initialized.load(std::memory_order_acquire) || !ctx) return;

    // Drain all main-thread / console-thread queued GPU/map/shader/preset/weather updates
    // strictly on the D3D11 render thread before any frame recording begins.
    {
        bool doReload = false;
        std::wstring reloadDir;
        bool doPreset = false;
        uint32_t newPreset = RT_QUALITY_BALANCED;
        bool doHdriSettings = false;
        bool doHdriProc = false;
        bool doHdriAsync = false;
        std::wstring hdriAsyncPath;
        RtHdriSettings nextHdriSettings{};
        bool doWet = false, doPuddle = false, doRain = false, doFog = false, doDebris = false;
        bool doEngineRain = false, engineRainVal = true;
        bool doReleaseOffline = false;
        bool doGuiFog = false, doGuiWet = false;
        RtGuiDelta guiFog{}, guiWet{};
        float wetVal = 0.0f, puddleVal = 0.0f, rainVal = 0.0f, fogVal = 0.0f, debrisVal = 0.0f;
        bool doLightTuning = false;
        float ltMapLight = 1.0f, ltGiBounce = 1.0f, ltGiSky = 1.0f, ltPlayerFill = 1.0f;
        float ltShadowSoft = 1.0f, ltLampAngle = 1.0f, ltDetailPreserve = 0.55f;
        bool ltFillLights = true;
        bool doMapSkySeed = false, mapHasSunAngles = false;
        float mapSunBright = 0.0f, mapSkyInt = 0.0f, mapSunAz = 0.0f, mapSunEl = 0.0f;
        RtFloat3 mapSkyCol = {1.0f, 1.0f, 1.0f};
        bool doNativeSunSync = false;
        float natSunAz = 42.0f, natSunEl = 18.0f;
        std::shared_ptr<const Environment::OcclusionMesh> occToLoad;
        const RtTimelineValues timeline = RtReadTimeline(WorldTransient::Read()->fields);
        const bool timelineChanged = timeline != m_impl->timeline;

        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            if (m_impl->pendingShaderReload) {
                doReload = true;
                reloadDir = std::move(m_impl->pendingShaderReloadDir);
                m_impl->pendingShaderReload = false;
                m_impl->pendingShaderReloadDir.clear();
            }
            if (m_impl->pendingPresetDirty) {
                doPreset = true;
                newPreset = m_impl->pendingPreset;
                m_impl->pendingPresetDirty = false;
            }
            if (m_impl->pendingHdriSettings) {
                doHdriSettings = true;
                nextHdriSettings = m_impl->queuedHdriSettings;
                m_impl->pendingHdriSettings = false;
            }
            if (m_impl->pendingHdriProcedural) {
                doHdriProc = true;
                m_impl->pendingHdriProcedural = false;
            }
            if (m_impl->pendingHdriAsyncLoad) {
                doHdriAsync = true;
                hdriAsyncPath = std::move(m_impl->pendingHdriAsyncPath);
                m_impl->pendingHdriAsyncLoad = false;
                m_impl->pendingHdriAsyncPath.clear();
            }
            if (m_impl->pendingWetness) { doWet = true; wetVal = m_impl->queuedWetness; m_impl->pendingWetness = false; }
            if (m_impl->pendingPuddles) { doPuddle = true; puddleVal = m_impl->queuedPuddles; m_impl->pendingPuddles = false; }
            if (m_impl->pendingRain)    { doRain = true; rainVal = m_impl->queuedRain; m_impl->pendingRain = false; }
            if (m_impl->pendingFog)     { doFog = true; fogVal = m_impl->queuedFog; m_impl->pendingFog = false; }
            if (m_impl->pendingDebris)  { doDebris = true; debrisVal = m_impl->queuedDebris; m_impl->pendingDebris = false; }
            if (m_impl->pendingUseEngineRain) { doEngineRain = true; engineRainVal = m_impl->queuedUseEngineRain; m_impl->pendingUseEngineRain = false; }
            if (m_impl->pendingReleaseOfflineAccum) { doReleaseOffline = true; m_impl->pendingReleaseOfflineAccum = false; }
            if (m_impl->pendingGuiFog)      { doGuiFog = true; guiFog = m_impl->queuedGuiFog; m_impl->pendingGuiFog = false; }
            if (m_impl->pendingGuiWet)      { doGuiWet = true; guiWet = m_impl->queuedGuiWet; m_impl->pendingGuiWet = false; }
            if (m_impl->pendingLightTuning || timelineChanged) {
                doLightTuning = true;
                ltMapLight = m_impl->queuedMapLightPower;
                ltFillLights = m_impl->queuedFillLights;
                ltGiBounce = m_impl->queuedGiBounce;
                ltGiSky = m_impl->queuedGiSky;
                ltPlayerFill = m_impl->queuedPlayerFill;
                ltShadowSoft = m_impl->queuedShadowSoftness;
                ltLampAngle = m_impl->queuedLampAngle;
                ltDetailPreserve = m_impl->queuedDetailPreserve;
                m_impl->pendingLightTuning = false;
            }
            if (m_impl->pendingMapSkySeed) {
                doMapSkySeed = true;
                mapSunBright = m_impl->queuedMapSunBrightness;
                mapSkyInt = m_impl->queuedMapSkyIntensity;
                mapSkyCol = m_impl->queuedMapSkyColor;
                mapHasSunAngles = m_impl->queuedMapHasSunAngles;
                mapSunAz = m_impl->queuedMapSunAzimuthDeg;
                mapSunEl = m_impl->queuedMapSunElevationDeg;
                m_impl->pendingMapSkySeed = false;
            }
            if (m_impl->pendingNativeSunSync) {
                doNativeSunSync = true;
                natSunAz = m_impl->queuedNativeSunAzimuthDeg;
                natSunEl = m_impl->queuedNativeSunElevationDeg;
                m_impl->pendingNativeSunSync = false;
            }
            if (m_impl->pendingOcclusionLoad) {
                occToLoad = std::move(m_impl->pendingOcclusionLoad);
                m_impl->pendingOcclusionLoad.reset();
            }
        }

        if (doReload) {
            ReloadShadersFromDisk(reloadDir.empty() ? nullptr : reloadDir.c_str(), nullptr);
        }
        if (doReleaseOffline) {
            m_impl->dxr.Drain();
            if (m_impl->ReadyModules() & kRtModDenoiser) {
                m_impl->denoiser.ReleaseOfflineAccumulators();
            }
            m_impl->progressiveSampleCount = 0u;
        }
        if (doPreset) m_impl->requestedPreset = newPreset;
        // Cycles traces every sample of a frame from scratch, about 3 fps and without a denoiser, so only a job from
        // the Render workspace that asks for many samples or shutter blur pays for it. Everything else, normal
        // recording included, gets the denoised view with every effect path traced, so it looks like the screen did.
        const RtOfflineShutterPlan jobPlan = CurrentOfflinePlan();
        const bool rawFrames = m_impl->offlineJobActiveAtomic.load(std::memory_order_acquire) &&
                               RtRenderJobWantsRawSamples(jobPlan.sppPerActiveSubFrame, jobPlan.subFramesPerOutput);
        const uint32_t wantPreset = RtEffectiveFramePreset(m_impl->requestedPreset, rawFrames);
        const bool preview = wantPreset != m_impl->requestedPreset;
        const uint32_t paths = preview ? (kRtPathShadows | kRtPathGi | kRtPathReflections)
                                       : m_impl->pathMaskAtomic.load(std::memory_order_acquire);
        const bool pathChanged = paths != m_impl->framePathMask || preview != m_impl->cyclesPreview;
        m_impl->cyclesPreview = preview;
        m_impl->framePathMask = paths;
        m_impl->cyclesPreviewActive.store(preview, std::memory_order_release);
        const bool fullCyclesSwitched =
            (wantPreset == RT_QUALITY_OFFLINE) != (m_impl->qualityPreset == RT_QUALITY_OFFLINE);
        if (doPreset || wantPreset != m_impl->qualityPreset || prevEngineMode != activeEngineMode) {
            m_impl->qualityPreset = wantPreset;
            m_impl->ApplyQualityPresetSettings();
        }
        if (fullCyclesSwitched && wantPreset != RT_QUALITY_OFFLINE && (m_impl->ReadyModules() & kRtModDenoiser)) {
            m_impl->dxr.Drain();
            m_impl->denoiser.ReleaseOfflineAccumulators();
            m_impl->progressiveSampleCount = 0u;
        }
        if (fullCyclesSwitched || pathChanged || prevEngineMode != activeEngineMode || prevFeatureMask != activeFeatureMask) {
            m_impl->progressiveSampleCount = 0u;
            const uint32_t modsNow = m_impl->ReadyModules();
            if (modsNow & kRtModAiDenoiser) m_impl->aiDenoiser.ResetHistory();
            if (modsNow & kRtModDenoiser)   m_impl->denoiser.ResetHistory();
            m_impl->hasPrevFrame = false;
        }
        if (m_impl->ReadyModules() & kRtModHdriSky) {
            // Every authored edit below starts from the authored sky, never from a keyed copy of it.
            const bool skyEdit = timelineChanged || doHdriSettings || doHdriProc || doHdriAsync || doMapSkySeed || doNativeSunSync;
            if (skyEdit && !m_impl->timeline.empty()) m_impl->hdriSky.SetSettings(m_impl->authoredSky);
            if (doHdriSettings) m_impl->hdriSky.SetSettings(nextHdriSettings);
            if (doHdriProc)     m_impl->hdriSky.SetProceduralSky();
            if (doHdriAsync && !hdriAsyncPath.empty()) m_impl->hdriSky.LoadHdriFileAsync(hdriAsyncPath);
            if (doMapSkySeed && m_impl->hdriSky.Settings().useProcedural && !m_impl->hdriSky.HasLoadedHdri()) {
                const float qNaN = std::numeric_limits<float>::quiet_NaN();
                m_impl->hdriSky.SeedMapDefaultSkySunBalance(
                    mapSunBright, mapSkyInt, mapSkyCol,
                    mapHasSunAngles ? mapSunAz : qNaN,
                    mapHasSunAngles ? mapSunEl : qNaN);
                std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
                if (!m_impl->pendingHdriSettings) {
                    m_impl->queuedHdriSettings = m_impl->hdriSky.Settings();
                }
            }
            if (doNativeSunSync && (activeFeatureMask & RT_FEAT_SKY_REPLACEMENT) == 0u &&
                m_impl->hdriSky.Settings().useProcedural && !m_impl->hdriSky.HasLoadedHdri()) {
                RtHdriSettings s = m_impl->hdriSky.Settings();
                s.procSunAzimuthDeg = natSunAz;
                s.procSunElevationDeg = natSunEl;
                m_impl->hdriSky.SetSettings(s);
                // The sun and time commands start from the queued copy.
                std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
                if (!m_impl->pendingHdriSettings) {
                    m_impl->queuedHdriSettings = m_impl->hdriSky.Settings();
                }
            }
            if (skyEdit && !timeline.empty()) {
                m_impl->authoredSky = m_impl->hdriSky.Settings();
                RtHdriSettings keyed = m_impl->authoredSky;
                RtLightTuning unused;
                RtApplyTimeline(timeline, keyed, unused);
                m_impl->hdriSky.SetSettings(keyed);
            }
            m_impl->timeline = timeline;
            const RtHdriSettings& live = m_impl->hdriSky.Settings();
            m_impl->liveSunAzimuthDeg.store(live.procSunAzimuthDeg, std::memory_order_relaxed);
            m_impl->liveSunElevationDeg.store(live.procSunElevationDeg, std::memory_order_relaxed);
            m_impl->liveSunValid.store(live.useProcedural, std::memory_order_release);
        }
        if (doGuiWet) {
            m_impl->matOverrideState.SetWetness(guiWet.wetness);
            m_impl->matOverrideState.SetPuddleCoverage(guiWet.puddleCoverage);
            m_impl->matOverrideState.SetRainRippleStrength(guiWet.rainRippleStrength);
            m_impl->matOverrideState.SetWallStreakStrength(guiWet.wallStreakStrength);
            m_impl->matOverrideState.SetWetRoughnessFloor(guiWet.wetRoughnessFloor);
            m_impl->matOverrideState.SetPuddleScale(guiWet.puddleScale);
            m_impl->matOverrideState.SetWindDirection(guiWet.windDir.x, guiWet.windDir.y, guiWet.windDir.z);
        }
        if (doWet)    m_impl->matOverrideState.SetWetness(wetVal);
        if (doPuddle) m_impl->matOverrideState.SetPuddleCoverage(puddleVal);
        if (doEngineRain) {
            m_impl->volSettings.useExistingEngineRain = engineRainVal;
        }
        if (doRain) {
            m_impl->volSettings.rainEnabled = (rainVal > 0.001f);
            m_impl->volSettings.rainDropCount = static_cast<uint32_t>(
                std::clamp(rainVal * float(kMaxRainDrops), 1024.0f, float(kMaxRainDrops)));
            m_impl->volSettings.rainBrightness = 0.8f + rainVal * 1.2f;
            m_impl->matOverrideState.SetRainRippleStrength(rainVal);
            m_impl->matOverrideState.SetWallStreakStrength(rainVal * 0.85f);
        }
        if (doGuiFog) {
            m_impl->volSettings.enabled = guiFog.fogEnabled;
            m_impl->volSettings.baseDensity = guiFog.fogBaseDensity;
            m_impl->volSettings.startFadeDist = guiFog.fogStartFadeDist;
            m_impl->volSettings.zFar = guiFog.fogFarDist;
            m_impl->volSettings.heightFalloff = guiFog.fogHeightFalloff;
            m_impl->volSettings.noiseStrength = guiFog.fogNoiseStrength;
            m_impl->volSettings.fogAlbedo = guiFog.fogAlbedo;
            m_impl->volSettings.mieForwardG = guiFog.fogMieForwardG;
            m_impl->volSettings.doorwayPortalBoost = guiFog.fogDoorwayBoost;
            m_impl->volSettings.lightScatterIntensity = guiFog.fogLightIntensity;
            m_impl->volSettings.lightShaftsEnabled = guiFog.fogLightShafts;
            m_impl->volSettings.alyxFogStyle = guiFog.fogAlyxStyle;
        }
        if (doFog) {
            m_impl->volSettings.enabled = (fogVal > 0.0001f);
            m_impl->volSettings.baseDensity = fogVal * 0.0022f;
        }
        if (doDebris) {
            m_impl->volSettings.debrisEnabled = (debrisVal > 0.001f);
            m_impl->volSettings.debrisCount = static_cast<uint32_t>(
                std::clamp(debrisVal * float(kMaxDebrisParticles), 512.0f, float(kMaxDebrisParticles)));
            m_impl->volSettings.gustTurbulence = 0.5f + debrisVal * 1.5f;
        }
        if (doLightTuning) {
            RtLightTuning light{ltMapLight, ltPlayerFill, ltGiBounce, ltGiSky, ltLampAngle, ltShadowSoft};
            RtHdriSettings unused;
            RtApplyTimeline(timeline, unused, light);
            ltMapLight = light.mapLights; ltPlayerFill = light.playerFill; ltGiBounce = light.giBounce;
            ltGiSky = light.giSky; ltLampAngle = light.lampAngle; ltShadowSoft = light.shadowSoftness;
            m_impl->mapLightPower = ltMapLight;
            m_impl->includeFillLights = ltFillLights;
            m_impl->giConfig.bounceGain = ltGiBounce;
            m_impl->giConfig.skyGain = ltGiSky;
            const uint32_t effSpp = ComputeEffectiveGiSpp(
                activeEngineMode, m_impl->qualityPreset,
                m_impl->giSppOverrideAtomic.load(std::memory_order_acquire));
            m_impl->giConfig.interactiveSpp = effSpp;
            m_impl->effectiveGiSppAtomic.store(effSpp, std::memory_order_release);
            m_impl->playerFill = ltPlayerFill;
            m_impl->shadowSoftness = ltShadowSoft;
            m_impl->lampAngle = ltLampAngle;
            m_impl->denoiserConfig.detailPreserve = ltDetailPreserve;
            if (m_impl->ReadyModules() & kRtModGlobalIllum) {
                m_impl->globalIllum.UpdateConfig(m_impl->giConfig);
            }
            if (m_impl->ReadyModules() & kRtModDenoiser) {
                m_impl->denoiser.SetConfig(m_impl->denoiserConfig);
            }
        }
        if (occToLoad) {
            OnMapLoaded(*occToLoad);
        }
    }

    const uint32_t w = (std::max)(frameParams.renderDims.x, 1u);
    const uint32_t h = (std::max)(frameParams.renderDims.y, 1u);
    if (w != m_impl->width || h != m_impl->height) {
        if (!m_impl->EnsureResolutionTargets(w, h)) return;
    }

    // Track previous-frame matrices & automatic camera-cut detection
    const uint32_t mods = m_impl->ReadyModules();
    m_impl->currFrame = frameParams;
    m_impl->currFrame.renderDims.x = w;
    m_impl->currFrame.renderDims.y = h;
    m_impl->currFrame.renderDims.z = static_cast<uint32_t>(m_impl->frameCounter);
    m_impl->currFrame.modeAndFlags.x = m_impl->qualityPreset;
    m_impl->currFrame.modeAndFlags.y = Impl::DebugViewCode(activeMode);
    m_impl->currFrame.sceneCounts.x = m_impl->rayScene.Stats().activeTlasInstances;
    m_impl->currFrame.sceneCounts.y = m_impl->rayScene.Stats().materialCount;

    uint32_t dirtyBits = m_impl->currFrame.modeAndFlags.z;
    if (!m_impl->hasPrevFrame) {
        dirtyBits |= RT_DIRTY_CAMERA_CUT;
        m_impl->currFrame.prevViewProj = m_impl->currFrame.viewProj;
        m_impl->currFrame.prevInvViewProj = m_impl->currFrame.invViewProj;
        if (IsZeroOrIdentityMatrix(m_impl->currFrame.prevVmViewProj)) {
            RtFloat4x4 vmVp{};
            if (!IsZeroOrIdentityMatrix(m_impl->currFrame.vmInvViewProj) &&
                TryInvert4x4(m_impl->currFrame.vmInvViewProj, vmVp)) {
                m_impl->currFrame.prevVmViewProj = vmVp;
            } else {
                m_impl->currFrame.prevVmViewProj = m_impl->currFrame.viewProj;
            }
        }
        // Preserve caller dt in prevCameraPosAndDt.w (never overwrite dt with wall-clock time!)
        m_impl->currFrame.prevCameraPosAndDt.x = m_impl->currFrame.cameraPosAndTime.x;
        m_impl->currFrame.prevCameraPosAndDt.y = m_impl->currFrame.cameraPosAndTime.y;
        m_impl->currFrame.prevCameraPosAndDt.z = m_impl->currFrame.cameraPosAndTime.z;
        if (!std::isfinite(m_impl->currFrame.prevCameraPosAndDt.w) || m_impl->currFrame.prevCameraPosAndDt.w < 0.0f) {
            m_impl->currFrame.prevCameraPosAndDt.w = 1.0f / 64.0f;
        }
    } else {
        if (IsZeroOrIdentityMatrix(m_impl->currFrame.prevViewProj)) {
            m_impl->currFrame.prevViewProj = m_impl->prevFrame.viewProj;
        }
        if (IsZeroOrIdentityMatrix(m_impl->currFrame.prevInvViewProj)) {
            m_impl->currFrame.prevInvViewProj = m_impl->prevFrame.invViewProj;
        }
        if (IsZeroOrIdentityMatrix(m_impl->currFrame.prevVmViewProj)) {
            RtFloat4x4 prevVmVp{};
            if (!IsZeroOrIdentityMatrix(m_impl->prevFrame.vmInvViewProj) &&
                TryInvert4x4(m_impl->prevFrame.vmInvViewProj, prevVmVp)) {
                m_impl->currFrame.prevVmViewProj = prevVmVp;
            } else if (!IsZeroOrIdentityMatrix(m_impl->prevFrame.prevVmViewProj)) {
                m_impl->currFrame.prevVmViewProj = m_impl->prevFrame.prevVmViewProj;
            } else {
                m_impl->currFrame.prevVmViewProj = m_impl->prevFrame.viewProj;
            }
        }
        const float prevCamMag =
            std::fabs(m_impl->currFrame.prevCameraPosAndDt.x) +
            std::fabs(m_impl->currFrame.prevCameraPosAndDt.y) +
            std::fabs(m_impl->currFrame.prevCameraPosAndDt.z);
        if (prevCamMag < 1e-6f) {
            m_impl->currFrame.prevCameraPosAndDt.x = m_impl->prevFrame.cameraPosAndTime.x;
            m_impl->currFrame.prevCameraPosAndDt.y = m_impl->prevFrame.cameraPosAndTime.y;
            m_impl->currFrame.prevCameraPosAndDt.z = m_impl->prevFrame.cameraPosAndTime.z;
        }
        if (!std::isfinite(m_impl->currFrame.prevCameraPosAndDt.w) || m_impl->currFrame.prevCameraPosAndDt.w < 0.0f) {
            m_impl->currFrame.prevCameraPosAndDt.w = 1.0f / 64.0f;
        }
        const float dx = m_impl->currFrame.cameraPosAndTime.x - m_impl->prevFrame.cameraPosAndTime.x;
        const float dy = m_impl->currFrame.cameraPosAndTime.y - m_impl->prevFrame.cameraPosAndTime.y;
        const float dz = m_impl->currFrame.cameraPosAndTime.z - m_impl->prevFrame.cameraPosAndTime.z;
        const float fwdDot =
            m_impl->currFrame.cameraForwardAndFov.x * m_impl->prevFrame.cameraForwardAndFov.x +
            m_impl->currFrame.cameraForwardAndFov.y * m_impl->prevFrame.cameraForwardAndFov.y +
            m_impl->currFrame.cameraForwardAndFov.z * m_impl->prevFrame.cameraForwardAndFov.z;
        // Detect camera teleports, 1st<->3rd POV toggles, and >=60 deg instant angle snaps (#325 P1-2).
        if (dx * dx + dy * dy + dz * dz > 256.0f * 256.0f || fwdDot < 0.5f) {
            dirtyBits |= RT_DIRTY_CAMERA_CUT;
        }
    }
    if (mods & kRtModHdriSky) {
        dirtyBits |= m_impl->hdriSky.ConsumeDirtyFlags();
    }
    dirtyBits |= m_impl->matOverrideState.ConsumeDirtyFlags();
    m_impl->currFrame.modeAndFlags.z = dirtyBits;

    const bool exrNeededNow = RenderHdrCapture_SequenceActive() || RenderHdrCapture_HasPendingGrab();
    const bool eeveePathA = m_impl->IsEeveePathA(activeMode, activeFeatureMask, exrNeededNow);
    m_impl->frameEeveePathA = eeveePathA;
    const bool volActiveNow = ((activeFeatureMask & RT_FEAT_VOLUMETRICS) != 0u) &&
                              RtVolumetrics::HasActiveFroxelWork(m_impl->volSettings);
    m_impl->volActiveAtomic.store(volActiveNow, std::memory_order_release);

    const bool reversedDepth = m_impl->currFrame.depthParams.z > 0.5f;
    const bool needGBuf = Impl::NeedsSuppressionAndGBuffer(activeMode) && (activeFeatureMask != RT_FEAT_NONE);
    const RtSuppressionConfig suppCfg = needGBuf
        ? RtSuppressionConfigFromFeatures(activeFeatureMask, volActiveNow, /*replaceTonemap=*/!eeveePathA, /*suppressFrost=*/true)
        : RtSuppressionConfig{};
    RtLighting::BeginFrame(device, ctx, suppCfg, w, h, reversedDepth);

    if (needGBuf && (mods & kRtModGBuffer)) {
        const uint32_t effMsaa = (std::max)(msaaCount, 1u);
        const bool gbufReallocating =
            (m_impl->gbufAllocW != 0u) &&
            (m_impl->gbufAllocW != w || m_impl->gbufAllocH != h ||
             m_impl->gbufAllocMsaa != effMsaa || m_impl->gbufAllocQuality != msaaQuality);
        if (gbufReallocating) {
            m_impl->dxr.Drain();
            m_impl->ResetSharedGBufferHandles();
        }
        if (m_impl->gbuffer.EnsureTargets(w, h, effMsaa, msaaQuality)) {
            m_impl->gbufAllocW = w;
            m_impl->gbufAllocH = h;
            m_impl->gbufAllocMsaa = effMsaa;
            m_impl->gbufAllocQuality = msaaQuality;
            const uint32_t keepMask = RtNativeGBufferKeepMask(activeFeatureMask, volActiveNow);
            m_impl->gbuffer.BeginFrame(ctx, keepMask);
        }
    }
    if (needGBuf && (mods & kRtModReflections) && ((activeFeatureMask & (RT_FEAT_REFLECTIONS | RT_FEAT_GLASS)) != 0u)) {
        m_impl->reflections.DynTexAtlas().BeginFrame(m_impl->frameCounter);
    }
}

bool RtLightingPipeline::OnBeforeMaybeDrawSmoke(
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* sceneEmissiveTex,
    ID3D11Texture2D* sceneDepthTex,
    bool nativeCompressedHdr,
    uint32_t usedDepthW,
    uint32_t usedDepthH,
    const std::vector<RtGBufferDynamicStream>* dynamicStreams,
    const RtViewmodelStreamDesc* viewmodel,
    const SurfaceCoater& coatSurfaces)
{
    const RtPipelineMode curMode = m_impl->frameMode;
    if (!m_impl->initialized.load(std::memory_order_acquire) || !ctx || curMode == RtPipelineMode::Off) return false;

    // Phase 0 live DXR Debug View fast path (works even before G-Buffer / Phase 1-4 shaders exist).
    // Exclude RT_MASK_FP_BODY so primary camera rays originating at the local player's eyes do not
    // immediately hit the inside of their own first-person head/torso capsule in DebugView.
    if (Impl::IsDebugMode(curMode)) {
        if (!m_impl->rayScene.HasScene()) return false;
        ID3D11ShaderResourceView* srv = m_impl->rayScene.RenderDebugView(
            ctx, m_impl->currFrame, Impl::DebugViewCode(curMode),
            RT_TRACE_REFLECTION_OPAQUE & ~RT_MASK_FP_BODY);
        m_impl->syncARanThisFrame = (srv != nullptr);
        return m_impl->syncARanThisFrame;
    }

    if (!RtLighting::OnBeforeMaybeDrawSmoke(ctx)) {
        return false;
    }

    // Phase 6 physical shutter sub-frame gating (#250):
    // Closed-shutter sub-frames skip ALL DXR/G-Buffer/GI/Reflection work (0 ms GPU cost).
    // If the final sub-frame (K_sub - 1) lies outside the open shutter window (e.g. 180 deg K_sub=8),
    // skip DXR tracing and resolve shutterAccumHdr -> compositeHdr -> EXR/Post in Sync B.
    const bool offlineJobActive = m_impl->offlineJobActiveAtomic.load(std::memory_order_acquire);
    m_impl->closedShutterSkipThisFrame = false;
    m_impl->resolveShutterOnlyThisFrame = false;
    if (offlineJobActive) {
        const RtOfflineShutterPlan jobPlan = CurrentOfflinePlan();
        const uint32_t subIdx = m_impl->offlineSubFrameAtomic.load(std::memory_order_acquire);
        if (!jobPlan.IsSubFrameActive(subIdx)) {
            if (jobPlan.ShouldEmitOutputFrame(subIdx)) {
                m_impl->resolveShutterOnlyThisFrame = true;
                m_impl->syncARanThisFrame = true;
            } else {
                m_impl->closedShutterSkipThisFrame = true;
                m_impl->syncARanThisFrame = false;
            }
            return true;
        }
    }

    const uint32_t mods = m_impl->ReadyModules();
    const uint32_t feat = m_impl->frameFeatureMask;
    const bool eeveePathA = m_impl->frameEeveePathA;
    const bool wantSun   = (curMode >= RtPipelineMode::Direct) && ((feat & RT_FEAT_DIRECT_SUN) != 0u);
    const bool wantLocal = (curMode >= RtPipelineMode::Direct) && ((feat & RT_FEAT_LOCAL_LIGHTS) != 0u);
    const bool wantDirectAny = wantSun || wantLocal;
    const bool wantGi    = (curMode >= RtPipelineMode::Rtgi) && ((feat & RT_FEAT_RTGI) != 0u);
    const bool wantRefl  = (curMode >= RtPipelineMode::Reflections) && ((feat & RT_FEAT_REFLECTIONS) != 0u);
    const bool wantGlass = (curMode >= RtPipelineMode::Reflections) && ((feat & RT_FEAT_GLASS) != 0u);
    const bool wantVol   = (curMode >= RtPipelineMode::Full) && ((feat & RT_FEAT_VOLUMETRICS) != 0u);
    const bool wantSky   = (feat & RT_FEAT_SKY_REPLACEMENT) != 0u;
    const bool hasStainedGlass = (m_impl->rayScene.Stats().stainedGlassTris > 0u);

    // 1. Resolve D3D11 Raw Unlit PBR G-Buffer + Motion Vectors into 1x SHARED_NTHANDLE targets.
    // Combine caller hint with RtSuppression::IsNativePostCompressedHdr() so Eevee/Hybrid
    // always uncompress D_COLORBUFFER_TONEMAPSPACE sunlit surfaces into true linear HDR!
    const bool effectiveCompressedHdr = nativeCompressedHdr || RtLighting::IsNativePostCompressedHdr();
    if ((mods & kRtModGBuffer) && sceneEmissiveTex && sceneDepthTex) {
        static const std::vector<RtGBufferDynamicStream> kEmptyStreams;
        const bool resolved = m_impl->gbuffer.ResolveAndExport(
            ctx, sceneEmissiveTex, sceneDepthTex, m_impl->currFrame, effectiveCompressedHdr,
            usedDepthW, usedDepthH, dynamicStreams ? *dynamicStreams : kEmptyStreams,
            m_impl->hasPrevFrame ? &m_impl->prevFrame.vmInvViewProj : nullptr);
        if (resolved && coatSurfaces) coatSurfaces(m_impl->gbuffer.GetSurfaces(), m_impl->currFrame);
    }
    m_impl->RefreshSharedGBufferHandles();

    // 2. Build unified CPU light batch & snapshot smokes under mutex (no ring-slot GPU writes yet!)
    std::vector<RtSmokeVolume> frameSmokes;
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        BuildUnifiedLightBatch(
            m_impl->relightScene, m_impl->envScene, m_impl->demoTime,
            m_impl->lightOverrides, m_impl->emissiveCards, m_impl->lightBatch,
            m_impl->includeFillLights, m_impl->mapLightPower);
        frameSmokes = m_impl->activeSmokes;
    }

    // Populate smokes into volSettings & pre-seed frame counts before SyncA_Begin
    const uint32_t smokeCount = static_cast<uint32_t>((std::min)(frameSmokes.size(), size_t(RT_MAX_SMOKES)));
    m_impl->volSettings.smokeCount = smokeCount;
    for (uint32_t i = 0; i < smokeCount; ++i) {
        m_impl->volSettings.smokes[i].centerAndRadius = frameSmokes[i].centerAndRadius;
        m_impl->volSettings.smokes[i].colorAndDensity = frameSmokes[i].colorAndDensity;
    }
    const bool volActive = wantVol && RtVolumetrics::HasActiveFroxelWork(m_impl->volSettings);
    m_impl->volActiveAtomic.store(volActive, std::memory_order_release);

    m_impl->currFrame.modeAndFlags.w = static_cast<uint32_t>(m_impl->lightBatch.lights.size());
    m_impl->currFrame.sceneCounts.x = m_impl->rayScene.Stats().activeTlasInstances;
    m_impl->currFrame.sceneCounts.y = m_impl->rayScene.Stats().materialCount;
    m_impl->currFrame.sceneCounts.z = smokeCount;

    // Ensure denoiser targets match (width, height) BEFORE SyncA_Begin so RecordDenoise -> EnsureResolution ->
    // PopulateDummyDescriptors() never resets dispatchCursor[slot]=0 mid-command-list after RecordPackNrdNormalRoughness!
    if ((wantDirectAny || wantGi || wantRefl) && (mods & kRtModDenoiser) &&
        m_impl->width > 0u && m_impl->height > 0u) {
        const RtDenoiserStats ds = m_impl->denoiser.GetStats();
        if (ds.width != m_impl->width || ds.height != m_impl->height) {
            m_impl->dxr.Drain();
            std::string denErr;
            m_impl->denoiser.EnsureResolution(m_impl->width, m_impl->height, denErr);
        }
    }

    // Ensure reflections targets match (width, height) BEFORE SyncA_Begin ONLY when Reflections or Glass are active.
    if ((wantRefl || wantGlass) && (mods & kRtModReflections) &&
        m_impl->width > 0u && m_impl->height > 0u) {
        if (m_impl->reflections.Width() != m_impl->width ||
            m_impl->reflections.Height() != m_impl->height ||
            m_impl->reflections.SpecRadianceHitDist() == nullptr) {
            m_impl->dxr.Drain();
            std::string reflErr;
            if (!m_impl->reflections.Resize(m_impl->width, m_impl->height, reflErr) && !reflErr.empty()) {
                m_impl->SetLastError(reflErr);
            }
        }
    }

    // Synchronize RtGlobalIllum resolution & AI-denoiser / Eevee / SVGF / Offline config BEFORE SyncA_Begin
    // (#457 Fix 1 + #463): when DLSS-RR or FSR-RR is active on this frame, feed pure 1x1 full-res
    // spatiotemporally independent GI (enableSpatialReuse=false, halfResInteractive=false, 1 SPP Perf/Bal,
    // 2 SPP High) — eliminates 4-8px correlated spatial-reuse blobs in DLSS-RR Preset F while running faster!
    // Keeps half-res + ReSTIR spatial/temporal reuse untouched for Crisp SVGF v2 & Eevee.
    if (wantGi && (mods & kRtModGlobalIllum) && m_impl->width > 0u && m_impl->height > 0u) {
        const bool isOfflineGi = (m_impl->qualityPreset == RT_QUALITY_OFFLINE);
        const bool eeveeStageDBasePre =
            !eeveePathA && (curMode == RtPipelineMode::Full) && !wantDirectAny && !wantRefl && wantGi;
        const bool aiDenoiserActiveForGi =
            !eeveePathA && !eeveeStageDBasePre && !isOfflineGi &&
            ((mods & kRtModAiDenoiser) != 0u) &&
            (m_impl->aiDenoiser.ResolvedBackendId() != RtAiDenoiserBackendId::SvgfV2);

        const bool wantSpatialReuse = !aiDenoiserActiveForGi;
        const bool wantHalfRes = (!isOfflineGi && !aiDenoiserActiveForGi) &&
                                 (m_impl->qualityPreset == RT_QUALITY_PERF || m_impl->qualityPreset == RT_QUALITY_BALANCED);
        const bool wantSpatialVisRay = wantSpatialReuse && !eeveePathA && (m_impl->qualityPreset != RT_QUALITY_PERF);
        const uint32_t userSpp = m_impl->giSppOverrideAtomic.load(std::memory_order_acquire);
        const uint32_t wantSpp = (userSpp >= 1u && userSpp <= 4u)
            ? userSpp
            : (aiDenoiserActiveForGi
                ? ((m_impl->qualityPreset == RT_QUALITY_HIGH) ? 2u : 1u)
                : ComputeEffectiveGiSpp(m_impl->frameEngineMode, m_impl->qualityPreset, 0u));

        const RtGiConfig& liveGiCfg = m_impl->globalIllum.Config();
        if (liveGiCfg.enableSpatialReuse != wantSpatialReuse ||
            liveGiCfg.enableSpatialVisRay != wantSpatialVisRay ||
            liveGiCfg.halfResInteractive != wantHalfRes ||
            liveGiCfg.interactiveSpp != wantSpp ||
            std::fabs(liveGiCfg.skyGain - m_impl->giConfig.skyGain) > 1e-4f ||
            std::fabs(liveGiCfg.bounceGain - m_impl->giConfig.bounceGain) > 1e-4f ||
            liveGiCfg.cacheUpdateStride != m_impl->giConfig.cacheUpdateStride) {
            RtGiConfig effGiCfg = m_impl->giConfig;
            effGiCfg.enableSpatialReuse  = wantSpatialReuse;
            effGiCfg.enableSpatialVisRay = wantSpatialVisRay;
            effGiCfg.halfResInteractive  = wantHalfRes;
            effGiCfg.interactiveSpp      = wantSpp;
            m_impl->globalIllum.UpdateConfig(effGiCfg);
        }
        m_impl->effectiveGiSppAtomic.store(wantSpp, std::memory_order_release);

        const uint32_t expectedGiW = wantHalfRes ? (std::max)(1u, (m_impl->width + 1u) / 2u) : m_impl->width;
        const bool needGiResize =
            (m_impl->globalIllum.Width() != m_impl->width) ||
            (m_impl->globalIllum.Height() != m_impl->height) ||
            (m_impl->globalIllum.IsOfflineMode() != isOfflineGi) ||
            (!isOfflineGi && m_impl->globalIllum.GiWidth() != expectedGiW) ||
            (isOfflineGi && m_impl->globalIllum.OfflineAccumResource() == nullptr);
        if (needGiResize) {
            m_impl->dxr.Drain();
            std::string giErr;
            m_impl->globalIllum.EnsureResolution(m_impl->width, m_impl->height, m_impl->qualityPreset, wantHalfRes, &giErr);
        }
    }

    // Demand-allocate Path A Eevee shared RGBA16F GI bounce output before SyncA_Begin (0 MiB when Full/Off).
    if (eeveePathA &&
        (!m_impl->eeveeGiShared.IsValid() ||
         m_impl->eeveeGiShared.width != m_impl->width ||
         m_impl->eeveeGiShared.height != m_impl->height)) {
        m_impl->dxr.Drain();
        m_impl->dxr.ReleaseSharedTexture2D(m_impl->eeveeGiShared);
        m_impl->dxr.CreateSharedTexture2D(
            m_impl->width, m_impl->height, DXGI_FORMAT_R16G16B16A16_FLOAT, false,
            m_impl->eeveeGiShared, "RtEeveeGiShared");
    }

    // 3. Begin DX12 Sync A FIRST (awaits frame N-3 ring-slot fence & selects the live slot safely!)
    if (!m_impl->dxr.SyncA_Begin(ctx, m_impl->currFrame)) {
        m_impl->SetLastError(m_impl->dxr.LastError());
        return false;
    }

    // ONLY AFTER SyncA_Begin has waited on the slot's fence: read CurrentSlotIndex() & upload per-slot buffers.
    const uint32_t slot = m_impl->dxr.CurrentSlotIndex();
    if (m_impl->smokesMapped[slot] && smokeCount > 0u) {
        std::memcpy(m_impl->smokesMapped[slot], frameSmokes.data(), smokeCount * sizeof(RtSmokeVolume));
    }

    std::string err;
    const bool needLightsGpu = (wantDirectAny || wantGi || wantRefl || wantGlass || volActive) && ((mods & kRtModDirectLight) != 0u);
    if (needLightsGpu) {
        m_impl->directLight.UploadLightBatch(slot, m_impl->lightBatch, &err);
    }
    if ((wantRefl || wantGlass) && (mods & kRtModReflections)) {
        m_impl->reflections.DynTexAtlas().UploadMetaToD3D12(slot);
    }

    ID3D12GraphicsCommandList4* cmd = m_impl->dxr.CmdList();
    ID3D12DescriptorHeap* heap = m_impl->dxr.BindlessHeap();
    ID3D12DescriptorHeap* heaps[] = {heap};
    cmd->SetDescriptorHeaps(1, heaps);

    const uint64_t pendingFence = ++m_impl->fenceSeq;
    const D3D12_GPU_VIRTUAL_ADDRESS frameCbVa = m_impl->dxr.FrameParamsGpuAddress();

    // 4. Update HDRI / Hillaire Physical Sky IBL (needed for sky misses even when native skybox stays!)
    HdriLightingParams hdriParams{};
    D3D12_GPU_VIRTUAL_ADDRESS hdriCbVa = 0;
    if (mods & kRtModHdriSky) {
        ScopedDredEvent ev(cmd, L"RtSyncA:HdriSky");
        m_impl->hdriSky.SetSkyTime(m_impl->demoTime);
        m_impl->hdriSky.UpdateIfDirty(cmd, slot, pendingFence);
        if (wantSky || volActive) {
            m_impl->hdriSky.UpdateAerialPerspective(cmd, m_impl->currFrame, slot);
        }
        if (pendingFence > RT_FRAME_RING_SLOTS) {
            m_impl->hdriSky.ReleaseCompletedTransients(pendingFence - RT_FRAME_RING_SLOTS);
        }
        hdriParams = m_impl->hdriSky.BuildLightingParams();
        hdriCbVa = m_impl->hdriSky.HdriParamsCbv(slot);
    }

    // 5. Transition imported D3D11 shared G-Buffer textures COMMON -> NON_PIXEL_SHADER_RESOURCE
    {
        D3D12_RESOURCE_BARRIER bars[8]{};
        uint32_t nb = 0u;
        auto addIn = [&](ID3D12Resource* r) {
            if (r) bars[nb++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        };
        addIn(m_impl->gbufViewZ12.res.Get());
        addIn(m_impl->gbufNormalRough12.res.Get());
        addIn(m_impl->gbufDiffuseAo12.res.Get());
        addIn(m_impl->gbufSpecF0Metal12.res.Get());
        addIn(m_impl->gbufEmissive12.res.Get());
        addIn(m_impl->gbufMatMetaNg12.res.Get());
        addIn(m_impl->gbufRawDepth12.res.Get());
        addIn(m_impl->gbufMotionVec12.res.Get());
        if (nb > 0u) cmd->ResourceBarrier(nb, bars);
    }

    // 6. Tier-1 GPU Actor Skinning + Dynamic Actor MVs (#340 §5) + Foliage Wind Refit + Unified TLAS Rebuild
    ID3D12Resource* activeMvRes      = m_impl->gbufMotionVec12.res.Get();
    ID3D12Resource* activeMatMetaRes = m_impl->gbufMatMetaNg12.res.Get();
    ID3D12Resource* unpackedDiffAo   = m_impl->gbufDiffuseAo12.res.Get();
    {
        auto profGbufTlas = m_impl->dxr.ScopeProfile(RtGpuScope::GbufSkinTlas);
        m_impl->rayScene.ClearDynamicInstances();
        if (mods & kRtModActorSkin) {
            RtViewmodelStreamDesc emptyVm{};
            const bool advanceActorHistory = (m_impl->passOrdinalAtomic.load(std::memory_order_acquire) == 0u);
            m_impl->actorSkin.RecordSkinAndBlasUpdate(
                cmd, slot, m_impl->currFrame, frameCbVa,
                viewmodel ? *viewmodel : emptyVm, advanceActorHistory);

            // Unpaused Tier-1 dynamic actor motion vectors (#340 §5): 0 ms & 0 MiB while paused (dt <= 0).
            const auto& skinStats = m_impl->actorSkin.GetStats();
            if ((skinStats.activeTier1Actors > 0u || skinStats.viewmodelTris > 0u) &&
                m_impl->currFrame.prevCameraPosAndDt.w > 1e-6f &&
                m_impl->gbufViewZ12.res && m_impl->gbufMotionVec12.res && m_impl->gbufMatMetaNg12.res &&
                m_impl->EnsureDynamicVelocityTargets()) {
                ScopedDredEvent velEv(cmd, L"RtSyncA:Tier1ActorVelocity");
                D3D12_RESOURCE_BARRIER preCopy[4] = {
                    RtDxrContext::Transition(m_impl->gbufMotionVec12.res.Get(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE),
                    RtDxrContext::Transition(m_impl->dynMvTarget.res.Get(),      m_impl->dynMvTarget.state,                        D3D12_RESOURCE_STATE_COPY_DEST),
                    RtDxrContext::Transition(m_impl->gbufMatMetaNg12.res.Get(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE),
                    RtDxrContext::Transition(m_impl->dynMatMetaTarget.res.Get(), m_impl->dynMatMetaTarget.state,                   D3D12_RESOURCE_STATE_COPY_DEST),
                };
                cmd->ResourceBarrier(4u, preCopy);
                cmd->CopyResource(m_impl->dynMvTarget.res.Get(), m_impl->gbufMotionVec12.res.Get());
                cmd->CopyResource(m_impl->dynMatMetaTarget.res.Get(), m_impl->gbufMatMetaNg12.res.Get());
                D3D12_RESOURCE_BARRIER preDraw[5] = {
                    RtDxrContext::Transition(m_impl->gbufMotionVec12.res.Get(),  D3D12_RESOURCE_STATE_COPY_SOURCE,                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(m_impl->gbufMatMetaNg12.res.Get(),  D3D12_RESOURCE_STATE_COPY_SOURCE,                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(m_impl->gbufViewZ12.res.Get(),      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(m_impl->dynMvTarget.res.Get(),      D3D12_RESOURCE_STATE_COPY_DEST,                   D3D12_RESOURCE_STATE_RENDER_TARGET),
                    RtDxrContext::Transition(m_impl->dynMatMetaTarget.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST,                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                };
                cmd->ResourceBarrier(5u, preDraw);
                m_impl->actorSkin.RecordTier1VelocityPass(
                    cmd, slot, m_impl->currFrame, frameCbVa,
                    m_impl->dynMvRtvHandle, D3D12_CPU_DESCRIPTOR_HANDLE{},
                    m_impl->gbufViewZ12.res.Get(), m_impl->dynMatMetaTarget.res.Get(),
                    viewmodel ? *viewmodel : emptyVm);
                D3D12_RESOURCE_BARRIER postDraw[3] = {
                    RtDxrContext::Transition(m_impl->gbufViewZ12.res.Get(),      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(m_impl->dynMvTarget.res.Get(),      D3D12_RESOURCE_STATE_RENDER_TARGET,               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(m_impl->dynMatMetaTarget.res.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                };
                cmd->ResourceBarrier(3u, postDraw);
                m_impl->dynMvTarget.state      = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                m_impl->dynMatMetaTarget.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                activeMvRes      = m_impl->dynMvTarget.res.Get();
                activeMatMetaRes = m_impl->dynMatMetaTarget.res.Get();
                // Restore unified BindlessHeap after RecordTier1VelocityPass (defensive)
                cmd->SetDescriptorHeaps(1, heaps);
            }

            std::vector<D3D12_RAYTRACING_INSTANCE_DESC> actorDescs;
            std::vector<RayInstanceInfo> actorInfos;
            // Per-ring-slot disjoint bindless geo slice in [2048..3583] (512 slots x 3 frames) so frames
            // N and N-1/N-2 never race on shader-visible actor VB/IB/TriMat descriptors in flight!
            uint32_t geoSlot = 2048u + slot * 512u;
            const uint32_t geoSlotLimit = (std::min)(geoSlot + 512u, RtDxrContext::kBindlessGeoCapacity);
            m_impl->actorSkin.AppendTlasInstances(
                actorDescs, actorInfos, geoSlot, heap, m_impl->dxr.DescriptorSize(),
                RtDxrContext::kBindlessGeoBase, geoSlotLimit);
            for (size_t i = 0; i < actorDescs.size() && i < actorInfos.size(); ++i) {
                RtDynamicInstanceDesc dyn{};
                dyn.blasGpuVa = actorDescs[i].AccelerationStructure;
                dyn.instanceMask = static_cast<uint8_t>(actorDescs[i].InstanceMask & 0xFFu);
                dyn.instanceFlags = static_cast<uint8_t>(actorDescs[i].Flags & 0xFFu);
                std::memcpy(&dyn.transform, actorDescs[i].Transform, sizeof(dyn.transform));
                dyn.info = actorInfos[i];
                m_impl->rayScene.AddDynamicInstance(dyn);
            }
        }

        // Optional debris BLAS from previous frame for glass/puddle reflections
        if (wantVol && (mods & kRtModVolumetrics) && m_impl->volSettings.debrisEnabled &&
            m_impl->volSettings.buildDebrisBlas && m_impl->volumetrics.DebrisBlasGpuVa() != 0) {
            RtDynamicInstanceDesc debrisInst{};
            debrisInst.blasGpuVa = m_impl->volumetrics.DebrisBlasGpuVa();
            debrisInst.instanceMask = RT_MASK_DYNAMIC_ACTORS;
            debrisInst.transform.m[0][0] = 1.0f;
            debrisInst.transform.m[1][1] = 1.0f;
            debrisInst.transform.m[2][2] = 1.0f;
            debrisInst.info.vbSrvIdx     = RT_INVALID_INDEX;
            debrisInst.info.ibSrvIdx     = RT_INVALID_INDEX;
            debrisInst.info.triMatSrvIdx = RT_INVALID_INDEX;
            debrisInst.info.prevVbSrvIdx = RT_INVALID_INDEX;
            debrisInst.info.uniformMatId = 0u;
            debrisInst.info.flags        = RT_INST_FLAG_DYNAMIC_ACTOR;
            debrisInst.info.vertexOffset = 0u;
            debrisInst.info.entitySlot   = RT_INVALID_INDEX;
            m_impl->rayScene.AddDynamicInstance(debrisInst);
        }

        if (m_impl->rayScene.HasScene()) {
            m_impl->rayScene.UpdateFoliageAndTlas(cmd, m_impl->currFrame);
        }
        // Stamp authoritative post-TLAS activeTlasInstances & materialCount into Sync A CBV slice 0
        // (and cachedFrameParamsA) before any raytracing/shading pass executes!
        m_impl->currFrame.sceneCounts.x = m_impl->rayScene.Stats().activeTlasInstances;
        m_impl->currFrame.sceneCounts.y = m_impl->rayScene.Stats().materialCount;
        m_impl->dxr.UpdateActiveFrameParams(m_impl->currFrame);

        // Unpack typeless R8G8B8A8_TYPELESS G-Buffer DiffuseAO (viewed as _UNORM_SRGB) into typed linear RGBA16F
        // so RtMaterialOverride / RtDirectLight / RtGlobalIllum / RtReflections / RtDenoiser never bind a *_TYPELESS SRV.
        if (unpackedDiffAo && m_impl->combinePso && m_impl->gbufDiffuseAoLinear.res &&
            unpackedDiffAo->GetDesc().Format == DXGI_FORMAT_R8G8B8A8_TYPELESS) {
            if (m_impl->gbufDiffuseAoLinear.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                    m_impl->gbufDiffuseAoLinear.res.Get(), m_impl->gbufDiffuseAoLinear.state,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                cmd->ResourceBarrier(1u, &b);
                m_impl->gbufDiffuseAoLinear.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }
            m_impl->DispatchCombinePass(
                cmd, slot, /*passIndex=*/0u, /*combineMode=*/2u, /*flags=*/0u,
                unpackedDiffAo, nullptr, nullptr, nullptr, m_impl->gbufDiffuseAoLinear.res.Get());
            D3D12_RESOURCE_BARRIER toSrv = RtDxrContext::Transition(
                m_impl->gbufDiffuseAoLinear.res.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmd->ResourceBarrier(1u, &toSrv);
            m_impl->gbufDiffuseAoLinear.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            unpackedDiffAo = m_impl->gbufDiffuseAoLinear.res.Get();
        }
    }

    const D3D12_GPU_VIRTUAL_ADDRESS tlasVa = m_impl->rayScene.TlasGpuVa();

    // Active G-Buffer SRVs (upgraded by RtMaterialOverride when needed)
    ID3D12Resource* activeDiffAo     = unpackedDiffAo;
    ID3D12Resource* activeNormRough  = m_impl->gbufNormalRough12.res.Get();
    ID3D12Resource* activeSpecF0     = m_impl->gbufSpecF0Metal12.res.Get();
    ID3D12Resource* activeCoatNW     = nullptr;
    ID3D12Resource* activeCoatRF     = nullptr;
    ID3D12Resource* activeSssTrans   = nullptr;
    bool            matOutInSrv      = false;

    // 7. Phase 2: Runtime PBR Material Override & Weather Wetness/Puddles/Clearcoat
    // In pure Raster + GI (Eevee) when dry & no artist overrides, skip entirely (0.00 ms!).
    const MaterialWeatherParams& curWeather = m_impl->matOverrideState.Weather();
    const bool hasWeatherOrOverrides =
        (curWeather.wetnessPuddle.x > 0.002f) ||
        (curWeather.wetnessPuddle.y > 0.002f) ||
        m_impl->volSettings.rainEnabled ||
        m_impl->matOverrideState.HasActiveOverrides();
    const bool runMatOverride =
        (curMode >= RtPipelineMode::Direct) &&
        ((mods & kRtModMaterialOverride) != 0u) &&
        (wantDirectAny || wantRefl || hasWeatherOrOverrides) &&
        activeDiffAo && activeNormRough && activeSpecF0 && activeMatMetaRes && m_impl->gbufRawDepth12.res;
    if (runMatOverride) {
        auto profMat = m_impl->dxr.ScopeProfile(RtGpuScope::MatOverride);
        ScopedDredEvent ev(cmd, L"RtSyncA:MaterialOverride");
        MaterialOverrideAuxCB aux{};
        aux.flagsAndCounts.x = (tlasVa != 0) ? (RT_MAT_AUX_HAS_TLAS | RT_MAT_AUX_HAS_VM_PROBE_BUF | RT_MAT_AUX_HAS_MAT_SLOT_LUT) : 0u;
        if (m_impl->volSettings.rainEnabled) aux.flagsAndCounts.x |= RT_MAT_AUX_IS_RAINING;
        if (m_impl->matOverrideState.HasActiveOverrides()) aux.flagsAndCounts.x |= RT_MAT_AUX_HAS_ACTIVE_OVERRIDES;
        m_impl->matOverridePass.UploadState(
            cmd, slot, m_impl->matOverrideState, aux, m_impl->rayScene.Stats().materialCount,
            m_impl->currFrame.modeAndFlags.z);

        const uint32_t matSlotBase = m_impl->matOverrideDescBase + slot * RtMaterialOverridePass::kExternalScratchDescriptors;
        RtMaterialOverrideInputs mIn{};
        mIn.tlasVa = tlasVa;
        mIn.frameCbVa = frameCbVa;
        mIn.inDiffuseAO = activeDiffAo;
        mIn.inNormalRough = activeNormRough;
        mIn.inSpecF0Metal = activeSpecF0;
        mIn.inMatMetaNg = activeMatMetaRes;
        mIn.inDepth = m_impl->gbufRawDepth12.res.Get();
        mIn.depthSrvFormat = DXGI_FORMAT_R32_FLOAT;
        mIn.instancesBuf = m_impl->rayScene.RayInstancesBuffer();
        mIn.instanceCount = m_impl->rayScene.Stats().activeTlasInstances;
        mIn.materialsBuf = m_impl->rayScene.RayMaterialsBuffer();
        mIn.materialCount = m_impl->rayScene.Stats().materialCount;
        mIn.blendMetasBuf = m_impl->rayScene.BlendMetasBuffer();
        mIn.blendMetaCount = m_impl->rayScene.Stats().blendMetaCount;
        mIn.externalBindlessHeap = heap;
        mIn.externalPassScratchCpu = m_impl->dxr.CpuHandle(matSlotBase);
        mIn.externalPassScratchGpu = m_impl->dxr.GpuHandle(matSlotBase);
        mIn.bindlessTexTable = m_impl->dxr.BindlessTexTableGpuHandle();
        mIn.bindlessBufTable = m_impl->dxr.BindlessGeoTableGpuHandle();
        mIn.width = m_impl->width;
        mIn.height = m_impl->height;
        mIn.frameSlot = slot;

        const RtMaterialOverrideOutputs mOut = m_impl->matOverridePass.OwnedOutputs();
        if (mOut.outDiffuseAO) {
            m_impl->matOverridePass.DispatchVmExposureProbe(cmd, mIn);
            if (m_impl->matOverridePass.Dispatch(cmd, mIn, mOut)) {
                D3D12_RESOURCE_BARRIER toSrv[6] = {
                    RtDxrContext::Transition(mOut.outDiffuseAO,        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(mOut.outNormalRough,      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(mOut.outSpecF0Metal,      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(mOut.outCoatNormalWeight, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(mOut.outCoatRoughF0Aniso, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(mOut.outSssTrans,         D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                };
                cmd->ResourceBarrier(6u, toSrv);
                activeDiffAo    = mOut.outDiffuseAO;
                activeNormRough = mOut.outNormalRough;
                activeSpecF0    = mOut.outSpecF0Metal;
                activeCoatNW    = mOut.outCoatNormalWeight;
                activeCoatRF    = mOut.outCoatRoughF0Aniso;
                activeSssTrans  = mOut.outSssTrans;
                matOutInSrv     = true;
            }
        }
    }

    const bool isOfflineChunkRun =
        (curMode >= RtPipelineMode::Direct) &&
        (m_impl->qualityPreset == RT_QUALITY_OFFLINE) &&
        ((mods & kRtModDenoiser) != 0u) &&
        (m_impl->combinePso != nullptr) &&
        (m_impl->combinedDirectHdr.res != nullptr) &&
        (activeNormRough != nullptr) &&
        (activeDiffAo != nullptr);

    const bool willRunDenoiser = !isOfflineChunkRun &&
                                 (wantDirectAny || wantGi || wantRefl) &&
                                 ((mods & kRtModDenoiser) != 0u) &&
                                 (activeNormRough != nullptr) &&
                                 (m_impl->gbufViewZ12.res != nullptr);
    const bool deferSunToDenoiser = willRunDenoiser && wantSun &&
                                    (m_impl->denoiserConfig.backend != RtDenoiserBackend::BypassOff) &&
                                    (m_impl->qualityPreset != RT_QUALITY_OFFLINE) &&
                                    (m_impl->combinePso != nullptr) &&
                                    (m_impl->denoisedSunVis.res != nullptr);
    const bool eeveeStageDBase = !eeveePathA && !isOfflineChunkRun &&
                                 (curMode == RtPipelineMode::Full) &&
                                 !wantDirectAny && !wantRefl && !wantGlass && !volActive && wantGi;

    bool directRan = false;
    bool lightsUploaded = false;
    bool directBufsInSrv = false;
    bool giRan = false;
    bool reflRan = false;
    RtReflectionsSyncAInputs reflIn{};

    if (isOfflineChunkRun) {
        // ====================================================================
        // Phase 6: TDR-Safe 4-SPP Chunked Unbiased Offline Path-Tracing Loop (#250)
        //   G-Buffer, ActorSkin, TLAS & MaterialOverride ran ONCE on this frozen tick.
        //   Each chunk traces <=4 spp of Direct + Multi-Bounce Offline GI + 4-Bounce
        //   Specular Reflections + Sky -> RGBA32F OfflineAccumChunkCS -> SubmitOfflineChunkAndReset()
        //   keeping every DX12 submission well under the 2s Windows TDR timeout even at 64 spp!
        // ====================================================================
        const RtOfflineShutterPlan offPlan = CurrentOfflinePlan();
        const uint32_t totalSpp = (std::max)(offPlan.sppPerActiveSubFrame, 1u);
        const uint32_t maxChunk = std::clamp(offPlan.maxSppPerChunk, 1u, 4u);
        const uint32_t chunkCount = (totalSpp + maxChunk - 1u) / maxChunk;
        const uint32_t baseFrameIdx = m_impl->currFrame.renderDims.z;

        auto transitionSharedGbuf = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
            D3D12_RESOURCE_BARRIER gb[8]{};
            uint32_t ng = 0u;
            auto addG = [&](ID3D12Resource* r) {
                if (r) gb[ng++] = RtDxrContext::Transition(r, before, after);
            };
            addG(m_impl->gbufViewZ12.res.Get());
            addG(m_impl->gbufNormalRough12.res.Get());
            addG(m_impl->gbufDiffuseAo12.res.Get());
            addG(m_impl->gbufSpecF0Metal12.res.Get());
            addG(m_impl->gbufEmissive12.res.Get());
            addG(m_impl->gbufMatMetaNg12.res.Get());
            addG(m_impl->gbufRawDepth12.res.Get());
            addG(m_impl->gbufMotionVec12.res.Get());
            if (ng > 0u) cmd->ResourceBarrier(ng, gb);
        };

        for (uint32_t c = 0u; c < chunkCount; ++c) {
            const uint32_t sppStart = c * maxChunk;
            const uint32_t chunkSpp = (std::min)(maxChunk, totalSpp - sppStart);
            m_impl->currFrame.renderDims.z = baseFrameIdx * 64u + c;
            m_impl->currFrame.renderDims.w = sppStart;

            if (c > 0u) {
                // #285: Shared cross-API D3D11 textures decay back to COMMON on ExecuteCommandLists;
                // bracket every chunk command list cleanly COMMON -> SRV -> COMMON.
                transitionSharedGbuf(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
                if (!m_impl->dxr.SubmitOfflineChunkAndReset(&m_impl->currFrame)) {
                    m_impl->SetLastError(m_impl->dxr.LastError());
                    return false;
                }
                cmd = m_impl->dxr.CmdList();
                cmd->SetDescriptorHeaps(1, heaps);
                transitionSharedGbuf(D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            } else {
                m_impl->dxr.UpdateActiveFrameParams(m_impl->currFrame);
            }

            m_impl->denoiser.BeginFrame(slot);
            m_impl->denoiserBeganThisFrame = true;
            if (m_impl->litOpaqueHdr.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                    m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                cmd->ResourceBarrier(1u, &b);
                m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }
            if (m_impl->combinedDirectHdr.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                    m_impl->combinedDirectHdr.res.Get(), m_impl->combinedDirectHdr.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                cmd->ResourceBarrier(1u, &b);
                m_impl->combinedDirectHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }

            // 8-off. Unbiased Direct Sun + Full-Res Local Lights (useExternalSigmaDenoiser = false)
            bool chunkDirectRan = false;
            if ((mods & kRtModDirectLight) && tlasVa != 0 && m_impl->gbufRawDepth12.res && m_impl->gbufMatMetaNg12.res) {
                ScopedDredEvent ev(cmd, L"RtOffline:Direct");
                const uint32_t dirSlotBase = m_impl->directDescBase + slot * kRtDirectDescPerSlot;
                RtDirectLightDispatchDesc dDesc{};
                dDesc.frame = m_impl->currFrame;
                dDesc.hdri = hdriParams;
                dDesc.tlasGpuVa = tlasVa;
                dDesc.shaderVisibleHeap = heap;
                dDesc.passDescCpuBase = m_impl->dxr.CpuHandle(dirSlotBase);
                dDesc.passDescGpuBase = m_impl->dxr.GpuHandle(dirSlotBase);
                dDesc.bindlessTexTable    = m_impl->dxr.BindlessTexTableGpuHandle();
                dDesc.bindlessVbTable     = m_impl->dxr.BindlessGeoTableGpuHandle();
                dDesc.bindlessIbTable     = m_impl->dxr.BindlessGeoTableGpuHandle();
                dDesc.bindlessTriMatTable = m_impl->dxr.BindlessGeoTableGpuHandle();
                dDesc.depthRes            = m_impl->gbufRawDepth12.res.Get();
                dDesc.normalRoughnessRes  = activeNormRough;
                dDesc.matMetaNgRes        = activeMatMetaRes;
                dDesc.diffuseAoRes        = activeDiffAo;
                dDesc.specF0MetalRes      = activeSpecF0;
                dDesc.coatNormalWeightRes = activeCoatNW;
                dDesc.coatRoughF0AnisoRes = activeCoatRF;
                dDesc.sssParamsRes        = activeSssTrans;
                dDesc.motionVectorsRes    = activeMvRes;
                dDesc.prevDepthRes        = m_impl->hasPrevFrame ? m_impl->prevDepth12.res.Get() : m_impl->gbufRawDepth12.res.Get();
                dDesc.prevMatMetaNgRes    = m_impl->hasPrevFrame ? m_impl->prevMatMetaNg12.res.Get() : activeMatMetaRes;
                dDesc.instancesRes        = m_impl->rayScene.RayInstancesBuffer();
                dDesc.materialsRes        = m_impl->rayScene.RayMaterialsBuffer();
                dDesc.instanceCount       = m_impl->rayScene.Stats().activeTlasInstances;
                dDesc.materialCount       = m_impl->rayScene.Stats().materialCount;
                dDesc.enableSunTrace      = wantSun;
                dDesc.enableLocalLights   = wantLocal;
                dDesc.enableStainedGlass  = hasStainedGlass;
                dDesc.sunSoftnessScale    = m_impl->shadowSoftness;
                dDesc.lampSoftnessScale   = m_impl->lampAngle;
                dDesc.sunSamples          = chunkSpp;
                dDesc.fullResDi           = true;
                dDesc.nrdOctNormalEncoding = false;
                dDesc.useExternalSigmaDenoiser = false;
                chunkDirectRan = m_impl->directLight.RecordSyncA(cmd, slot, dDesc, &err);
                directRan = directRan || chunkDirectRan;
                lightsUploaded = lightsUploaded || chunkDirectRan;
            }

            directBufsInSrv = false;
            if (chunkDirectRan) {
                D3D12_RESOURCE_BARRIER lb[2]{};
                uint32_t nlb = 0u;
                if (ID3D12Resource* r = m_impl->directLight.UnifiedLightsBuffer())
                    lb[nlb++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                if (ID3D12Resource* r = m_impl->directLight.WorldLightGridBuffer())
                    lb[nlb++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                if (nlb > 0u) {
                    cmd->ResourceBarrier(nlb, lb);
                    directBufsInSrv = true;
                }
            }

            // 9-off. Offline SHaRC Warmup (chunk 0 only) + Unbiased Multi-Bounce Diffuse Path Tracing
            bool chunkGiRan = false;
            if (curMode >= RtPipelineMode::Rtgi && (mods & kRtModGlobalIllum) &&
                tlasVa != 0 && m_impl->gbufRawDepth12.res && m_impl->gbufMatMetaNg12.res) {
                ScopedDredEvent ev(cmd, L"RtOffline:PathTraceGI");
                const uint32_t giSlotBase = m_impl->giDescBase + slot * kGiDescriptorsPerFrameSlot;
                RtGiInputs gIn{};
                gIn.frame = m_impl->currFrame;
                gIn.hdri = hdriParams;
                gIn.weather = m_impl->matOverrideState.Weather();
                for (uint32_t i = 0; i < smokeCount; ++i) {
                    gIn.smokeVolumes[i] = frameSmokes[i].centerAndRadius;
                }
                gIn.frameCbGpuVa = frameCbVa;
                gIn.hdriCbGpuVa = hdriCbVa;
                gIn.tlasGpuVa = tlasVa;
                gIn.shaderVisibleHeap = heap;
                gIn.slotDescCpuBase = m_impl->dxr.CpuHandle(giSlotBase);
                gIn.slotDescGpuBase = m_impl->dxr.GpuHandle(giSlotBase);
                gIn.bindlessTexTable    = m_impl->dxr.BindlessTexTableGpuHandle();
                gIn.bindlessVbTable     = m_impl->dxr.BindlessGeoTableGpuHandle();
                gIn.bindlessIbTable     = m_impl->dxr.BindlessGeoTableGpuHandle();
                gIn.bindlessTriMatTable = m_impl->dxr.BindlessGeoTableGpuHandle();
                gIn.instancesRes        = m_impl->rayScene.RayInstancesBuffer();
                gIn.instanceCount       = m_impl->rayScene.Stats().activeTlasInstances;
                gIn.materialsRes        = m_impl->rayScene.RayMaterialsBuffer();
                gIn.materialCount       = m_impl->rayScene.Stats().materialCount;
                gIn.blendMetasRes       = m_impl->rayScene.BlendMetasBuffer();
                gIn.blendMetaCount      = m_impl->rayScene.Stats().blendMetaCount;
                gIn.matOverridesRes     = matOutInSrv ? m_impl->matOverridePass.OverrideTableBuffer() : nullptr;
                gIn.matOverrideCount    = matOutInSrv ? RT_MAX_MATERIAL_OVERRIDES : 0u;
                gIn.lightsRes           = chunkDirectRan ? m_impl->directLight.UnifiedLightsBuffer() : nullptr;
                gIn.lightCount          = chunkDirectRan ? m_impl->directLight.ActiveLightCount() : 0u;
                if (mods & kRtModHdriSky) {
                    gIn.envMapLightingRes    = m_impl->hdriSky.EnvMapLighting();
                    gIn.envMarginalCdfRes    = m_impl->hdriSky.EnvMarginalCdf();
                    gIn.envConditionalCdfRes = m_impl->hdriSky.EnvConditionalCdf();
                    gIn.envDiffuseSh9Res     = m_impl->hdriSky.DiffuseSh9Buffer();
                }
                gIn.gbufDepthRes        = m_impl->gbufRawDepth12.res.Get();
                gIn.gbufNormalRoughRes  = activeNormRough;
                gIn.gbufDiffuseAoRes    = activeDiffAo;
                gIn.gbufMatMetaNgRes    = activeMatMetaRes;
                gIn.gbufMotionVecRes    = activeMvRes;
                gIn.prevGbufDepthRes    = m_impl->hasPrevFrame ? m_impl->prevDepth12.res.Get() : m_impl->gbufRawDepth12.res.Get();
                gIn.prevGbufNormRoughRes = m_impl->hasPrevFrame ? m_impl->prevNormalRough12.res.Get() : activeNormRough;
                gIn.prevGbufMatMetaRes  = m_impl->hasPrevFrame ? m_impl->prevMatMetaNg12.res.Get() : activeMatMetaRes;
                gIn.windRefitActive     = true;
                gIn.skipAirAmbient      = !volActive && smokeCount == 0u && !m_impl->volSettings.rainEnabled && !m_impl->volSettings.debrisEnabled;
                if (c == 0u) {
                    m_impl->globalIllum.ExecuteOfflineCacheWarmup(cmd, slot, gIn, 1u, &err);
                }
                RtGiOfflineBatch batch{};
                batch.batchStart = 0u; // Independent per-chunk mean (renderDims.z varies per chunk) -> averaged cleanly by OfflineAccumChunkCS
                batch.batchCount = chunkSpp;
                batch.maxBounces = 6u;
                batch.useTerminalSharc = true;
                chunkGiRan = m_impl->globalIllum.ExecuteOfflineBatch(cmd, slot, gIn, batch, &err);
                giRan = giRan || chunkGiRan;
            }

            // 10-off. Modulate Direct + Emissive (+ Offline Diffuse GI * Albedo * AO) -> litOpaqueHdr
            {
                D3D12_RESOURCE_BARRIER toSrv[3]{};
                uint32_t ns = 0u;
                if (chunkDirectRan) {
                    toSrv[ns++] = RtDxrContext::Transition(m_impl->directLight.DirectDiffuseTexture(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    toSrv[ns++] = RtDxrContext::Transition(m_impl->directLight.DirectSpecularTexture(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                }
                ID3D12Resource* offGiRes = chunkGiRan ? m_impl->globalIllum.OfflineAccumResource() : nullptr;
                if (offGiRes) {
                    toSrv[ns++] = RtDxrContext::Transition(offGiRes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                }
                if (ns > 0u) cmd->ResourceBarrier(ns, toSrv);

                m_impl->DispatchCombinePass(
                    cmd, slot, /*passIndex=*/1u, /*combineMode=*/chunkDirectRan ? 0u : 1u, /*addEmissive=*/true,
                    activeDiffAo,
                    chunkDirectRan ? m_impl->directLight.DirectDiffuseTexture() : nullptr,
                    chunkDirectRan ? m_impl->directLight.DirectSpecularTexture() : nullptr,
                    m_impl->gbufEmissive12.res.Get(),
                    m_impl->litOpaqueHdr.res.Get());

                if (offGiRes) {
                    m_impl->DispatchCombinePass(
                        cmd, slot, /*passIndex=*/2u, /*combineMode=*/5u, /*addEmissive=*/false,
                        activeDiffAo, offGiRes, nullptr, nullptr,
                        m_impl->litOpaqueHdr.res.Get());
                }

                D3D12_RESOURCE_BARRIER toUav[3]{};
                uint32_t nu = 0u;
                if (chunkDirectRan) {
                    toUav[nu++] = RtDxrContext::Transition(m_impl->directLight.DirectDiffuseTexture(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    toUav[nu++] = RtDxrContext::Transition(m_impl->directLight.DirectSpecularTexture(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }
                if (offGiRes) {
                    toUav[nu++] = RtDxrContext::Transition(offGiRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }
                if (nu > 0u) cmd->ResourceBarrier(nu, toUav);
            }

            // 11-off. Unbiased 4-Bounce Reflections (raw denoisedSpecSrv = nullptr directly onto litOpaqueHdr)
            if (curMode >= RtPipelineMode::Reflections && (mods & kRtModReflections) &&
                tlasVa != 0 && m_impl->gbufRawDepth12.res && activeSpecF0) {
                ScopedDredEvent ev(cmd, L"RtOffline:Reflections");
                reflIn = RtReflectionsSyncAInputs{};
                reflIn.common.ringSlot = slot;
                reflIn.common.qualityPreset = RT_QUALITY_OFFLINE;
                reflIn.common.skyGain = m_impl->giConfig.skyGain;
                reflIn.common.frameParamsCb = frameCbVa;
                reflIn.common.hdriParamsCb = hdriCbVa;
                reflIn.common.weatherCb = (mods & kRtModMaterialOverride)
                    ? m_impl->matOverridePass.WeatherParamsBuffer(slot)->GetGPUVirtualAddress() : 0;
                reflIn.common.tlasGpuVa = tlasVa;
                if (mods & kRtModHdriSky) {
                    reflIn.common.envMapLighting  = m_impl->hdriSky.EnvMapLighting();
                    reflIn.common.envMapBackdrop  = m_impl->hdriSky.EnvMapBackdrop();
                    reflIn.common.envSpecularCube = m_impl->hdriSky.EnvSpecularCube();
                    reflIn.common.brdfLut         = m_impl->hdriSky.BrdfLut();
                    reflIn.common.envDiffuseSh9Buf = m_impl->hdriSky.DiffuseSh9Buffer();
                }
                reflIn.common.instancesBuf     = m_impl->rayScene.RayInstancesBuffer();
                reflIn.common.instanceCount    = m_impl->rayScene.Stats().activeTlasInstances;
                reflIn.common.materialsBuf     = m_impl->rayScene.RayMaterialsBuffer();
                reflIn.common.materialCount    = m_impl->rayScene.Stats().materialCount;
                reflIn.common.matOverridesBuf  = matOutInSrv ? m_impl->matOverridePass.OverrideTableBuffer() : nullptr;
                reflIn.common.lightsBuf        = chunkDirectRan ? m_impl->directLight.UnifiedLightsBuffer() : nullptr;
                reflIn.common.lightCount       = chunkDirectRan ? m_impl->directLight.ActiveLightCount() : 0u;
                reflIn.common.worldLightGridBuf = chunkDirectRan ? m_impl->directLight.WorldLightGridBuffer() : nullptr;
                reflIn.common.worldGridOriginAndSize = chunkDirectRan ? m_impl->directLight.WorldGridOriginAndSize() : RtFloat4{0.0f, 0.0f, 0.0f, 0.0f};
                reflIn.common.smokesBuf        = m_impl->smokesUpload[slot].Get();
                reflIn.common.smokeCount       = smokeCount;
                if (chunkGiRan) {
                    reflIn.common.sharcHashKeysBuf = m_impl->globalIllum.SharcKeysBuffer();
                    reflIn.common.sharcRadSkyBuf   = m_impl->globalIllum.SharcResolvedBuffer();
                    reflIn.common.sharcMetaBuf     = m_impl->globalIllum.SharcMetaBuffer();
                    reflIn.common.sharcSlotCount   = m_impl->globalIllum.SharcSlotCount();
                    reflIn.common.sharcCameraPos   = {
                        m_impl->currFrame.cameraPosAndTime.x,
                        m_impl->currFrame.cameraPosAndTime.y,
                        m_impl->currFrame.cameraPosAndTime.z,
                    };
                }
                reflIn.common.writeVirtualMv   = false;
                reflIn.gbufDepth               = m_impl->gbufRawDepth12.res.Get();
                reflIn.gbufNormalRoughness     = activeNormRough;
                reflIn.gbufDiffuseAo           = activeDiffAo;
                reflIn.gbufSpecularF0Metal     = activeSpecF0;
                reflIn.gbufCoatAniso           = activeCoatRF;
                reflIn.gbufCoatNormal          = activeCoatNW;
                reflIn.gbufMatMetaNg           = activeMatMetaRes;
                reflIn.gbufMotionVec           = activeMvRes;
                reflIn.prevLitHdr              = nullptr;
                if (m_impl->reflections.RecordSyncA_PreDenoise(cmd, reflIn)) {
                    reflRan = true;
                    RtReflectionsResolveInputs resIn{};
                    resIn.syncA = reflIn;
                    resIn.denoisedSpecSrv = nullptr; // Pure raw unbiased offline specular
                    resIn.litOpaqueHdrUav = m_impl->litOpaqueHdr.res.Get();
                    m_impl->reflections.RecordSyncA_PostDenoise(cmd, resIn);
                }
            }

            // 12-off. Sky Backdrop (+ 3D Skybox relighting) into litOpaqueHdr
            if ((mods & kRtModHdriSky) && m_impl->gbufRawDepth12.res) {
                auto profSky = m_impl->dxr.ScopeProfile(RtGpuScope::Sky);
                m_impl->hdriSky.RecordSkyBackdrop(
                    cmd, frameCbVa, m_impl->gbufRawDepth12.res.Get(), DXGI_FORMAT_R32_FLOAT,
                    m_impl->litOpaqueHdr.res.Get(), m_impl->width, m_impl->height, slot,
                    activeMatMetaRes,
                    m_impl->gbufDiffuseAo12.res.Get(),
                    m_impl->gbufNormalRough12.res.Get(),
                    m_impl->gbufEmissive12.res.Get());
            }

            // 13-off. Accumulate chunk mean in RGBA32F sppAccumHdr -> combinedDirectHdr on final chunk
            {
                D3D12_RESOURCE_BARRIER toSrv = RtDxrContext::Transition(
                    m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                cmd->ResourceBarrier(1u, &toSrv);
                m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

                OfflineAccumCB acb{};
                acb.accumSampleStart = sppStart;
                acb.chunkSpp         = chunkSpp;
                acb.totalTargetSpp   = totalSpp;
                acb.accumFlags       = (c == 0u ? 1u : 0u) | 2u; // bit0=reset on chunk 0, bit1=softFireflyClamp
                acb.fireflyMaxLuma   = m_impl->denoiserConfig.fireflyMaxLuma;
                acb.subFrameCount    = 1u; // Always emit resolved multi-spp opaque scene into combinedDirectHdr on last chunk
                const bool accumOk = m_impl->denoiser.RecordOfflineAccumChunk(
                    cmd, slot, frameCbVa, acb,
                    m_impl->litOpaqueHdr.res.Get(), nullptr, m_impl->combinedDirectHdr.res.Get(),
                    m_impl->width, m_impl->height);

                if (c + 1u == chunkCount && accumOk) {
                    // Copy resolved multi-spp unfogged opaque scene into litOpaqueHdr (UAV) for Sync B
                    D3D12_RESOURCE_BARRIER pre[2] = {
                        RtDxrContext::Transition(m_impl->combinedDirectHdr.res.Get(), m_impl->combinedDirectHdr.state, D3D12_RESOURCE_STATE_COPY_SOURCE),
                        RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(),      m_impl->litOpaqueHdr.state,      D3D12_RESOURCE_STATE_COPY_DEST),
                    };
                    cmd->ResourceBarrier(2u, pre);
                    cmd->CopyResource(m_impl->litOpaqueHdr.res.Get(), m_impl->combinedDirectHdr.res.Get());
                    D3D12_RESOURCE_BARRIER post[2] = {
                        RtDxrContext::Transition(m_impl->combinedDirectHdr.res.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                        RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(),      D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                    };
                    cmd->ResourceBarrier(2u, post);
                    m_impl->combinedDirectHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                } else {
                    D3D12_RESOURCE_BARRIER restore[3]{};
                    uint32_t nr = 0u;
                    restore[nr++] = RtDxrContext::Transition(
                        m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    if (c + 1u < chunkCount && directBufsInSrv) {
                        if (ID3D12Resource* r = m_impl->directLight.UnifiedLightsBuffer())
                            restore[nr++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
                        if (ID3D12Resource* r = m_impl->directLight.WorldLightGridBuffer())
                            restore[nr++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
                        directBufsInSrv = false;
                    }
                    cmd->ResourceBarrier(nr, restore);
                }
            }
        }

        // Restore canonical frame indices for SmokeDirectAtlas / Sync B
        m_impl->currFrame.renderDims.z = baseFrameIdx;
        m_impl->currFrame.renderDims.w = 0u;
        m_impl->dxr.UpdateActiveFrameParams(m_impl->currFrame);
    } else {
    // 8. Phase 2: Independent Direct Lighting (DXR Soft Sun SIGMA + ReSTIR DI + WorldLightGrid)
    //    When DirectSun & LocalLights are OFF (Eevee / Hybrid native-direct), runs lightweight
    //    RecordUploadLightsOnly() (~0.05 ms CopyBufferRegion, 0.00 ms rays) so SHaRC/RTGI still
    //    bounces warm indoor map lamps and Reflections/Glass/Froxels still get WorldLightGrid!
    if (wantDirectAny && (mods & kRtModDirectLight) &&
        tlasVa != 0 && m_impl->gbufRawDepth12.res && activeNormRough && activeMatMetaRes) {
        auto profDir = m_impl->dxr.ScopeProfile(wantSun ? RtGpuScope::DirectSun : RtGpuScope::DirectLocal);
        ScopedDredEvent ev(cmd, L"RtSyncA:DirectLight");
        const uint32_t dirSlotBase = m_impl->directDescBase + slot * kRtDirectDescPerSlot;
        RtDirectLightDispatchDesc dDesc{};
        dDesc.frame = m_impl->currFrame;
        dDesc.hdri = hdriParams;
        dDesc.tlasGpuVa = tlasVa;
        dDesc.shaderVisibleHeap = heap;
        dDesc.passDescCpuBase = m_impl->dxr.CpuHandle(dirSlotBase);
        dDesc.passDescGpuBase = m_impl->dxr.GpuHandle(dirSlotBase);
        dDesc.bindlessTexTable    = m_impl->dxr.BindlessTexTableGpuHandle();
        dDesc.bindlessVbTable     = m_impl->dxr.BindlessGeoTableGpuHandle();
        dDesc.bindlessIbTable     = m_impl->dxr.BindlessGeoTableGpuHandle();
        dDesc.bindlessTriMatTable = m_impl->dxr.BindlessGeoTableGpuHandle();
        dDesc.depthRes            = m_impl->gbufRawDepth12.res.Get();
        dDesc.normalRoughnessRes  = activeNormRough;
        dDesc.matMetaNgRes        = activeMatMetaRes;
        dDesc.diffuseAoRes        = activeDiffAo;
        dDesc.specF0MetalRes      = activeSpecF0;
        dDesc.coatNormalWeightRes = activeCoatNW;
        dDesc.coatRoughF0AnisoRes = activeCoatRF;
        dDesc.sssParamsRes        = activeSssTrans;
        dDesc.motionVectorsRes    = activeMvRes;
        dDesc.prevDepthRes        = m_impl->hasPrevFrame ? m_impl->prevDepth12.res.Get() : m_impl->gbufRawDepth12.res.Get();
        dDesc.prevMatMetaNgRes    = m_impl->hasPrevFrame ? m_impl->prevMatMetaNg12.res.Get() : activeMatMetaRes;
        dDesc.instancesRes        = m_impl->rayScene.RayInstancesBuffer();
        dDesc.materialsRes        = m_impl->rayScene.RayMaterialsBuffer();
        dDesc.instanceCount       = m_impl->rayScene.Stats().activeTlasInstances;
        dDesc.materialCount       = m_impl->rayScene.Stats().materialCount;
        dDesc.enableSunTrace      = wantSun;
        dDesc.enableLocalLights   = wantLocal;
        dDesc.enableStainedGlass  = hasStainedGlass;
        dDesc.sunSoftnessScale    = m_impl->shadowSoftness;
        dDesc.lampSoftnessScale   = m_impl->lampAngle;
        // High can retain both sun rays in DLSS. The binary SVGF penumbra path must use one.
        dDesc.useFractionalSunVisibility = deferSunToDenoiser && (mods & kRtModAiDenoiser) &&
            m_impl->aiDenoiser.ResolvedBackendId() == RtAiDenoiserBackendId::DlssRayReconstruction;
        dDesc.sunSamples          = (m_impl->qualityPreset == RT_QUALITY_PERF) ? 1u
                                  : ((m_impl->qualityPreset == RT_QUALITY_BALANCED) ? (deferSunToDenoiser ? 1u : 2u)
                                  : ((m_impl->qualityPreset == RT_QUALITY_HIGH) ? 2u : 4u));
        dDesc.fullResDi           = (m_impl->qualityPreset == RT_QUALITY_HIGH || m_impl->qualityPreset == RT_QUALITY_OFFLINE);
        dDesc.nrdOctNormalEncoding = false;
        dDesc.useExternalSigmaDenoiser = deferSunToDenoiser;
        if ((m_impl->framePathMask & kRtPathShadows) != 0u &&
            m_impl->qualityPreset != RT_QUALITY_OFFLINE) {
            dDesc.pathTracedLamps   = true;
            // SVGF does not clean lamp highlights, and the full lamp sampling sparkles without that.
            const bool svgfOnly = (mods & kRtModAiDenoiser) == 0u ||
                                  m_impl->aiDenoiser.ResolvedBackendId() == RtAiDenoiserBackendId::SvgfV2;
            dDesc.previewLamps      = m_impl->cyclesPreview || svgfOnly;
            dDesc.offlineHeroLights = 8u; // The rest of the pixel's lamps share one random pick
        }
        directRan = m_impl->directLight.RecordSyncA(cmd, slot, dDesc, &err);
        lightsUploaded = directRan;
    } else if (!wantDirectAny && needLightsGpu && (mods & kRtModDirectLight)) {
        ScopedDredEvent ev(cmd, L"RtSyncA:UploadLightsOnly");
        const bool needWorldGrid = wantRefl || wantGlass || volActive;
        RtDirectLightDispatchDesc gDesc{};
        if (needWorldGrid) {
            const uint32_t dirSlotBase = m_impl->directDescBase + slot * kRtDirectDescPerSlot;
            gDesc.frame = m_impl->currFrame;
            gDesc.hdri = hdriParams;
            gDesc.shaderVisibleHeap = heap;
            gDesc.passDescCpuBase = m_impl->dxr.CpuHandle(dirSlotBase);
            gDesc.passDescGpuBase = m_impl->dxr.GpuHandle(dirSlotBase);
        }
        lightsUploaded = m_impl->directLight.RecordUploadLightsOnly(
            cmd, slot, needWorldGrid, needWorldGrid ? &gDesc : nullptr, &err);
    }

    // Explicitly transition UnifiedLightsBuffer & WorldLightGridBuffer COMMON -> NON_PIXEL_SHADER_RESOURCE
    // before Sync A consumers (RtGlobalIllum / RtReflections / RtVolumetrics) because DirectLight explicitly
    // transitioned them to COMMON inside this same command list (D3D12 forbids re-promoting from COMMON).
    if (lightsUploaded) {
        D3D12_RESOURCE_BARRIER lb[2]{};
        uint32_t nlb = 0u;
        if (ID3D12Resource* r = m_impl->directLight.UnifiedLightsBuffer())
            lb[nlb++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (ID3D12Resource* r = m_impl->directLight.WorldLightGridBuffer())
            lb[nlb++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (nlb > 0u) {
            cmd->ResourceBarrier(nlb, lb);
            directBufsInSrv = true;
        }
    }

    // 9. Phase 3a: Ray-Traced Global Illumination (SHaRC + Air L1 SH + ReSTIR GI)
    if (wantGi && (mods & kRtModGlobalIllum) &&
        tlasVa != 0 && m_impl->gbufRawDepth12.res && activeNormRough && activeDiffAo && activeMatMetaRes) {
        auto profGi = m_impl->dxr.ScopeProfile(RtGpuScope::GiRestir);
        ScopedDredEvent ev(cmd, L"RtSyncA:GlobalIllum");
        const uint32_t giSlotBase = m_impl->giDescBase + slot * kGiDescriptorsPerFrameSlot;
        RtGiInputs gIn{};
        gIn.frame = m_impl->currFrame;
        gIn.hdri = hdriParams;
        gIn.weather = m_impl->matOverrideState.Weather();
        for (uint32_t i = 0; i < smokeCount; ++i) {
            gIn.smokeVolumes[i] = frameSmokes[i].centerAndRadius;
        }
        gIn.frameCbGpuVa = frameCbVa;
        gIn.hdriCbGpuVa = hdriCbVa;
        gIn.tlasGpuVa = tlasVa;
        gIn.shaderVisibleHeap = heap;
        gIn.slotDescCpuBase = m_impl->dxr.CpuHandle(giSlotBase);
        gIn.slotDescGpuBase = m_impl->dxr.GpuHandle(giSlotBase);
        gIn.bindlessTexTable    = m_impl->dxr.BindlessTexTableGpuHandle();
        gIn.bindlessVbTable     = m_impl->dxr.BindlessGeoTableGpuHandle();
        gIn.bindlessIbTable     = m_impl->dxr.BindlessGeoTableGpuHandle();
        gIn.bindlessTriMatTable = m_impl->dxr.BindlessGeoTableGpuHandle();
        gIn.instancesRes        = m_impl->rayScene.RayInstancesBuffer();
        gIn.instanceCount       = m_impl->rayScene.Stats().activeTlasInstances;
        gIn.materialsRes        = m_impl->rayScene.RayMaterialsBuffer();
        gIn.materialCount       = m_impl->rayScene.Stats().materialCount;
        gIn.blendMetasRes       = m_impl->rayScene.BlendMetasBuffer();
        gIn.blendMetaCount      = m_impl->rayScene.Stats().blendMetaCount;
        gIn.matOverridesRes     = matOutInSrv ? m_impl->matOverridePass.OverrideTableBuffer() : nullptr;
        gIn.matOverrideCount    = matOutInSrv ? RT_MAX_MATERIAL_OVERRIDES : 0u;
        gIn.lightsRes           = lightsUploaded ? m_impl->directLight.UnifiedLightsBuffer() : nullptr;
        gIn.lightCount          = lightsUploaded ? m_impl->directLight.ActiveLightCount() : 0u;
        if (mods & kRtModHdriSky) {
            gIn.envMapLightingRes    = m_impl->hdriSky.EnvMapLighting();
            gIn.envMarginalCdfRes    = m_impl->hdriSky.EnvMarginalCdf();
            gIn.envConditionalCdfRes = m_impl->hdriSky.EnvConditionalCdf();
            gIn.envDiffuseSh9Res     = m_impl->hdriSky.DiffuseSh9Buffer();
        }
        gIn.gbufDepthRes        = m_impl->gbufRawDepth12.res.Get();
        gIn.gbufNormalRoughRes  = activeNormRough;
        gIn.gbufDiffuseAoRes    = activeDiffAo;
        gIn.gbufMatMetaNgRes    = activeMatMetaRes;
        gIn.gbufMotionVecRes    = activeMvRes;
        gIn.prevGbufDepthRes    = m_impl->hasPrevFrame ? m_impl->prevDepth12.res.Get() : m_impl->gbufRawDepth12.res.Get();
        gIn.prevGbufNormRoughRes = m_impl->hasPrevFrame ? m_impl->prevNormalRough12.res.Get() : activeNormRough;
        gIn.prevGbufMatMetaRes  = m_impl->hasPrevFrame ? m_impl->prevMatMetaNg12.res.Get() : activeMatMetaRes;
        gIn.windRefitActive     = true;
        // #318/#321/#343: 0.00 ms AirAmbient skip when Volumetrics/Smoke/Rain/Debris are inactive!
        gIn.skipAirAmbient      = !volActive && smokeCount == 0u &&
                                  !m_impl->volSettings.rainEnabled && !m_impl->volSettings.debrisEnabled;
        gIn.pathTraced          = (m_impl->framePathMask & kRtPathGi) != 0u;
        gIn.livePathBounces     = m_impl->cyclesPreview ? 2u : 6u;
        giRan = m_impl->globalIllum.ExecuteSyncA(cmd, slot, gIn, &err);
    }

    // 10. Phase 3b: Ray-Traced Opaque/Wet Reflections (Pre-Denoise) — 0.00 ms when RT_FEAT_REFLECTIONS == 0!
    if (wantRefl && (mods & kRtModReflections) &&
        tlasVa != 0 && m_impl->gbufRawDepth12.res && activeNormRough && activeDiffAo && activeSpecF0) {
        auto profRefl = m_impl->dxr.ScopeProfile(RtGpuScope::ReflPre);
        ScopedDredEvent ev(cmd, L"RtSyncA:ReflectionsPre");
        if (m_impl->reflections.Width() != m_impl->width || m_impl->reflections.Height() != m_impl->height) {
            std::string reflErr;
            m_impl->reflections.Resize(m_impl->width, m_impl->height, reflErr);
        }
        reflIn.common.ringSlot = slot;
        reflIn.common.qualityPreset = m_impl->qualityPreset;
        reflIn.common.skyGain = m_impl->giConfig.skyGain;
        reflIn.common.pathTraced = (m_impl->framePathMask & kRtPathReflections) != 0u;
        reflIn.common.livePathBounces = m_impl->cyclesPreview ? 2u : 4u;
        reflIn.common.frameParamsCb = frameCbVa;
        reflIn.common.hdriParamsCb = hdriCbVa;
        reflIn.common.weatherCb = (mods & kRtModMaterialOverride)
            ? m_impl->matOverridePass.WeatherParamsBuffer(slot)->GetGPUVirtualAddress() : 0;
        reflIn.common.tlasGpuVa = tlasVa;
        if (mods & kRtModHdriSky) {
            reflIn.common.envMapLighting  = m_impl->hdriSky.EnvMapLighting();
            reflIn.common.envMapBackdrop  = m_impl->hdriSky.EnvMapBackdrop();
            reflIn.common.envSpecularCube = m_impl->hdriSky.EnvSpecularCube();
            reflIn.common.brdfLut         = m_impl->hdriSky.BrdfLut();
            reflIn.common.envDiffuseSh9Buf = m_impl->hdriSky.DiffuseSh9Buffer();
        }
        reflIn.common.instancesBuf     = m_impl->rayScene.RayInstancesBuffer();
        reflIn.common.instanceCount    = m_impl->rayScene.Stats().activeTlasInstances;
        reflIn.common.materialsBuf     = m_impl->rayScene.RayMaterialsBuffer();
        reflIn.common.materialCount    = m_impl->rayScene.Stats().materialCount;
        reflIn.common.matOverridesBuf  = matOutInSrv ? m_impl->matOverridePass.OverrideTableBuffer() : nullptr;
        reflIn.common.lightsBuf        = lightsUploaded ? m_impl->directLight.UnifiedLightsBuffer() : nullptr;
        reflIn.common.lightCount       = lightsUploaded ? m_impl->directLight.ActiveLightCount() : 0u;
        reflIn.common.worldLightGridBuf = lightsUploaded ? m_impl->directLight.WorldLightGridBuffer() : nullptr;
        reflIn.common.worldGridOriginAndSize = lightsUploaded ? m_impl->directLight.WorldGridOriginAndSize() : RtFloat4{0.0f, 0.0f, 0.0f, 0.0f};
        reflIn.common.smokesBuf        = m_impl->smokesUpload[slot].Get();
        reflIn.common.smokeCount       = smokeCount;
        if (giRan) {
            reflIn.common.sharcHashKeysBuf = m_impl->globalIllum.SharcKeysBuffer();
            reflIn.common.sharcRadSkyBuf   = m_impl->globalIllum.SharcResolvedBuffer();
            reflIn.common.sharcMetaBuf     = m_impl->globalIllum.SharcMetaBuffer();
            reflIn.common.sharcSlotCount   = m_impl->globalIllum.SharcSlotCount();
            reflIn.common.sharcCameraPos   = {
                m_impl->currFrame.cameraPosAndTime.x,
                m_impl->currFrame.cameraPosAndTime.y,
                m_impl->currFrame.cameraPosAndTime.z,
            };
        }
        reflIn.common.writeVirtualMv   = true;
        reflIn.gbufDepth               = m_impl->gbufRawDepth12.res.Get();
        reflIn.gbufNormalRoughness     = activeNormRough;
        reflIn.gbufDiffuseAo           = activeDiffAo;
        reflIn.gbufSpecularF0Metal     = activeSpecF0;
        reflIn.gbufCoatAniso           = activeCoatRF;
        reflIn.gbufCoatNormal          = activeCoatNW;
        reflIn.gbufMatMetaNg           = activeMatMetaRes;
        reflIn.gbufMotionVec           = activeMvRes;
        reflIn.prevLitHdr              = m_impl->hasPrevFrame ? m_impl->prevLitHdr.res.Get() : nullptr;
        reflRan = m_impl->reflections.RecordSyncA_PreDenoise(cmd, reflIn);
    }

    // One line per main frame only during an explicit debug recording. This
    // distinguishes a change in visible draws from a lighting or pass change.
    if (MvmDebugLog_Active() && m_impl->passOrdinalAtomic.load(std::memory_order_relaxed) == 0u) {
        const auto raster = m_impl->gbuffer.GetStats();
        const auto& f = m_impl->currFrame;
        const auto& sun = hdriParams.sunColorAndSolidAngle;
        MvmDebugLog_Linef("rt.lighting.frame",
            "frame=%u eye=%.2f,%.2f,%.2f fwd=%.4f,%.4f,%.4f draws=%llu patched=%llu fallback=%llu "
            "instances=%u actors=%u lights=%u sun=%.4f,%.4f,%.4f sky=%.4f dirty=%x direct=%d gi=%d reflections=%d preview=%d",
            f.renderDims.z, f.cameraPosAndTime.x, f.cameraPosAndTime.y, f.cameraPosAndTime.z,
            f.cameraForwardAndFov.x, f.cameraForwardAndFov.y, f.cameraForwardAndFov.z,
            raster.totalDraws, raster.nativePatchedDraws, raster.fallbackDraws,
            f.sceneCounts.x, m_impl->actorSkin.GetStats().activeTier1Actors, f.modeAndFlags.w, sun.x, sun.y, sun.z, m_impl->giConfig.skyGain,
            f.modeAndFlags.z, int(directRan), int(giRan), int(reflRan), int(m_impl->cyclesPreview));
    }

    // 11. Phase 2/5: Direct Modulation + Spatiotemporal Denoiser -> strictly UNFOGGED litOpaqueHdr
    if (m_impl->litOpaqueHdr.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
        D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmd->ResourceBarrier(1u, &b);
        m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }

    const bool runDenoiser = willRunDenoiser;
    bool specAlreadyComposited = false;

    if (curMode == RtPipelineMode::GBuffer || (!runDenoiser && activeDiffAo)) {
        // Phase 1 G-Buffer diagnostic view OR Hybrid mode with zero denoised channels
        // (e.g. Sky/Glass/Volumetrics only -> pass gbufEmissive12 straight to litOpaqueHdr!).
        if (directRan) {
            D3D12_RESOURCE_BARRIER dSrv[2] = {
                RtDxrContext::Transition(m_impl->directLight.DirectDiffuseTexture(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                RtDxrContext::Transition(m_impl->directLight.DirectSpecularTexture(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            };
            cmd->ResourceBarrier(2u, dSrv);
            m_impl->DispatchCombinePass(
                cmd, slot, /*passIndex=*/1u, /*combineMode=*/0u, /*flags=*/1u,
                activeDiffAo, m_impl->directLight.DirectDiffuseTexture(), m_impl->directLight.DirectSpecularTexture(),
                m_impl->gbufEmissive12.res.Get(), m_impl->litOpaqueHdr.res.Get());
            D3D12_RESOURCE_BARRIER dUav[2] = {
                RtDxrContext::Transition(m_impl->directLight.DirectDiffuseTexture(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                RtDxrContext::Transition(m_impl->directLight.DirectSpecularTexture(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            };
            cmd->ResourceBarrier(2u, dUav);
        } else {
            const uint32_t cMode = (curMode == RtPipelineMode::GBuffer) ? 1u : 0u;
            m_impl->DispatchCombinePass(
                cmd, slot, /*passIndex=*/1u, /*combineMode=*/cMode, /*flags=*/1u,
                activeDiffAo, nullptr, nullptr,
                m_impl->gbufEmissive12.res.Get(), m_impl->litOpaqueHdr.res.Get());
        }
    } else if (runDenoiser) {
        auto profDen = m_impl->dxr.ScopeProfile(RtGpuScope::Denoiser);
        ScopedDredEvent ev(cmd, L"RtSyncA:Denoiser");

        const bool skipSvgfComposite = eeveePathA || eeveeStageDBase;
        const bool useAiRouter = !skipSvgfComposite && ((mods & kRtModAiDenoiser) != 0u);
        const RtAiDenoiserBackendId aiTargetBackend = useAiRouter
            ? m_impl->aiDenoiser.ResolvedBackendId()
            : RtAiDenoiserBackendId::SvgfV2;
        const bool willRunSvgfDirect = !useAiRouter || (aiTargetBackend == RtAiDenoiserBackendId::SvgfV2);

        if (useAiRouter) {
            // RtAiDenoiser::BeginFrame(slot) automatically advances svgfFallback->BeginFrame(slot) too.
            m_impl->aiDenoiser.BeginFrame(slot);
        } else {
            m_impl->denoiser.BeginFrame(slot);
        }
        m_impl->denoiserBeganThisFrame = true;

        // Ensure combinedDirectHdr, NRD base normal/roughness and denoiser outputs are in UAV state
        {
            D3D12_RESOURCE_BARRIER prep[6]{};
            uint32_t nb = 0u;
            auto toUav = [&](PrivateTexture2D& t) {
                if (t.res && t.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                    prep[nb++] = RtDxrContext::Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    t.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                }
            };
            toUav(m_impl->combinedDirectHdr);
            toUav(m_impl->nrdBaseNormRough);
            toUav(m_impl->denoisedDiff);
            toUav(m_impl->denoisedSpec);
            toUav(m_impl->denoisedSunVis);
            toUav(m_impl->denoisedSunTrans);
            if (nb > 0u) cmd->ResourceBarrier(nb, prep);
        }

        // Transition DirectLight (including SunUnshadowedHdr for DLSS-RR/FSR-RR/SVGF) & Reflections UAV outputs -> SRV
        const bool sunUnshTransitioned = directRan && (m_impl->directLight.SunUnshadowedHdrTexture() != nullptr);
        {
            D3D12_RESOURCE_BARRIER toSrv[9]{};
            uint32_t nb = 0u;
            if (directRan) {
                toSrv[nb++] = RtDxrContext::Transition(m_impl->directLight.InPenumbraTexture(),     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                toSrv[nb++] = RtDxrContext::Transition(m_impl->directLight.InTranslucencyTexture(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                toSrv[nb++] = RtDxrContext::Transition(m_impl->directLight.DirectDiffuseTexture(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                toSrv[nb++] = RtDxrContext::Transition(m_impl->directLight.DirectSpecularTexture(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                if (sunUnshTransitioned) {
                    toSrv[nb++] = RtDxrContext::Transition(m_impl->directLight.SunUnshadowedHdrTexture(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                }
            }
            if (reflRan) {
                if (m_impl->reflections.SpecRadianceHitDist())
                    toSrv[nb++] = RtDxrContext::Transition(m_impl->reflections.SpecRadianceHitDist(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                if (m_impl->reflections.DenoiseSpecNormalRough())
                    toSrv[nb++] = RtDxrContext::Transition(m_impl->reflections.DenoiseSpecNormalRough(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                if (m_impl->reflections.SpecValidationMask())
                    toSrv[nb++] = RtDxrContext::Transition(m_impl->reflections.SpecValidationMask(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                if (m_impl->reflections.SpecVirtualMv())
                    toSrv[nb++] = RtDxrContext::Transition(m_impl->reflections.SpecVirtualMv(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            if (nb > 0u) cmd->ResourceBarrier(nb, toSrv);
        }

        // Pre-pack SVGF-specific guides & merged diffuse buffer ONLY when targeting SVGF v2 directly
        // (saves ~0.12 ms on DLSS-RR / FSR-RR and ensures AO is applied cleanly in PackDlssRrInputsCS/PackFsrRrInputsCS).
        const bool denoiseLocalDiff = willRunSvgfDirect && directRan && wantLocal &&
                                      m_impl->directLight.DeferredSunShadowModulation() &&
                                      (m_impl->combinePso != nullptr) &&
                                      (m_impl->combinedDirectHdr.res != nullptr) &&
                                      (activeDiffAo != nullptr);
        ID3D12Resource* diffDenoiserSrv   = giRan ? m_impl->globalIllum.DiffuseRadianceHitDistResource() : nullptr;
        ID3D12Resource* combinedDirectSrv = nullptr;
        if (willRunSvgfDirect) {
            if (denoiseLocalDiff) {
                ID3D12Resource* giDiffSrc = giRan ? m_impl->globalIllum.DiffuseRadianceHitDistResource() : nullptr;
                m_impl->DispatchCombinePass(
                    cmd, slot, /*passIndex=*/1u, /*combineMode=*/4u, /*flags=*/(giDiffSrc != nullptr ? 1u : 0u),
                    activeDiffAo, m_impl->directLight.DirectDiffuseTexture(), giDiffSrc,
                    nullptr, m_impl->combinedDirectHdr.res.Get());
                D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                    m_impl->combinedDirectHdr.res.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                cmd->ResourceBarrier(1u, &b);
                m_impl->combinedDirectHdr.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                diffDenoiserSrv   = m_impl->combinedDirectHdr.res.Get();
                combinedDirectSrv = m_impl->directLight.DirectSpecularTexture();
            } else if (directRan && m_impl->combinePso && m_impl->combinedDirectHdr.res) {
                m_impl->DispatchCombinePass(
                    cmd, slot, /*passIndex=*/1u, /*combineMode=*/0u, /*flags=*/0u,
                    activeDiffAo, m_impl->directLight.DirectDiffuseTexture(), m_impl->directLight.DirectSpecularTexture(),
                    nullptr, m_impl->combinedDirectHdr.res.Get());
                D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                    m_impl->combinedDirectHdr.res.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                cmd->ResourceBarrier(1u, &b);
                m_impl->combinedDirectHdr.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                combinedDirectSrv = m_impl->combinedDirectHdr.res.Get();
            } else if (directRan) {
                combinedDirectSrv = m_impl->directLight.DirectDiffuseTexture();
            }

            m_impl->denoiser.RecordPackNrdNormalRoughness(
                cmd, slot, frameCbVa, activeNormRough, activeMatMetaRes,
                reflRan ? m_impl->reflections.SpecValidationMask() : nullptr,
                m_impl->nrdBaseNormRough.res.Get(), m_impl->width, m_impl->height);

            D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                m_impl->nrdBaseNormRough.res.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmd->ResourceBarrier(1u, &b);
            m_impl->nrdBaseNormRough.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }

        const uint32_t passOrd = m_impl->passOrdinalAtomic.load(std::memory_order_acquire);
        const bool resetHistory = !m_impl->hasPrevFrame || ((m_impl->currFrame.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) != 0u);
        const float rawSunTan = hdriParams.sunDirAndRadius.w;
        const float clampedSunHalfRad = (std::isfinite(rawSunTan) && rawSunTan > 1e-5f)
            ? std::clamp(std::atan(rawSunTan), 0.0046f, 0.0180f)
            : 0.0096f;
        const float tanSunHalfAngle = std::tan(clampedSunHalfRad);

        bool denoiserRan = false;
        bool sunAlreadyComposited = false;

        if (useAiRouter) {
            RtAiDenoiserInputs aiIn{};
            aiIn.width                   = m_impl->width;
            aiIn.height                  = m_impl->height;
            aiIn.outputWidth             = m_impl->width;
            aiIn.outputHeight            = m_impl->height;
            aiIn.frameIndex              = static_cast<uint32_t>(m_impl->frameCounter);
            aiIn.frameSlot               = slot;
            aiIn.passOrdinal             = passOrd;
            aiIn.isExtraPass             = (passOrd > 0u);
            aiIn.resetHistory            = resetHistory;
            aiIn.reversedDepth           = (m_impl->currFrame.depthParams.z > 0.5f);
            aiIn.hasStainedGlass         = hasStainedGlass;
            aiIn.aoPreApplied            = denoiseLocalDiff; // false on DLSS-RR/FSR-RR (raw GI needs matAo); true on SVGF combineMode=4
            aiIn.eeveeMode               = false;
            aiIn.compositeSpecularInAiPass = false; // DLSS-RR outputs combined HDR directly; FSR-RR feeds ResolveReflectionsCS
            aiIn.preserveSkyInOutput     = wantSky;
            aiIn.quality                 = m_impl->aiDenoiser.Quality();

            uint32_t sigMask = RT_AI_DENOISE_SIGNAL_NONE;
            if (directRan)              sigMask |= RT_AI_DENOISE_SIGNAL_DIRECT_DIFFUSE; // Also carries DirectSun backlit foliage/cloth SSS (#427)
            if (directRan && wantLocal) sigMask |= RT_AI_DENOISE_SIGNAL_DIRECT_SPECULAR;
            if (giRan)                  sigMask |= RT_AI_DENOISE_SIGNAL_INDIRECT_DIFFUSE;
            if (reflRan)                sigMask |= RT_AI_DENOISE_SIGNAL_INDIRECT_SPECULAR;
            if (directRan && wantSun)   sigMask |= RT_AI_DENOISE_SIGNAL_DOMINANT_LIGHT;
            aiIn.signalMask = sigMask;

            const float dtSec = (m_impl->currFrame.prevCameraPosAndDt.w > 1e-5f)
                ? m_impl->currFrame.prevCameraPosAndDt.w
                : m_impl->wallClockDtAtomic.load(std::memory_order_acquire);
            aiIn.frameTimeDeltaMs        = (std::isfinite(dtSec) && dtSec > 1e-4f)
                ? std::clamp(dtSec * 1000.0f, 0.5f, 250.0f) : 16.67f;
            aiIn.fireflyMaxLuma          = m_impl->denoiserConfig.fireflyMaxLuma;
            aiIn.giBounceGain            = m_impl->giConfig.bounceGain;
            aiIn.specularIntensity       = 1.0f;
            aiIn.debugView               = m_impl->denoiserViewAtomic.load(std::memory_order_acquire);
            aiIn.pathTracedReflections   = reflRan && reflIn.common.pathTraced;
            aiIn.pathTracedDiffuse       = (m_impl->framePathMask & (kRtPathGi | kRtPathShadows)) != 0u;
            aiIn.tanSunHalfAngle         = tanSunHalfAngle;
            aiIn.sunDirToLight           = {hdriParams.sunDirAndRadius.x, hdriParams.sunDirAndRadius.y, hdriParams.sunDirAndRadius.z};
            aiIn.sunEmission             = {hdriParams.sunColorAndSolidAngle.x, hdriParams.sunColorAndSolidAngle.y, hdriParams.sunColorAndSolidAngle.z};
            aiIn.frameParams             = m_impl->currFrame;
            aiIn.frameParamsCbGpuVa      = frameCbVa;

            aiIn.gbufDiffuseAo           = activeDiffAo;
            aiIn.gbufSpecF0Metal         = activeSpecF0;
            aiIn.gbufNormalRough         = activeNormRough;
            aiIn.gbufCoatNormalWeight    = activeCoatNW;
            aiIn.gbufCoatRoughF0Aniso    = activeCoatRF;
            aiIn.gbufMatMetaNg           = activeMatMetaRes;
            aiIn.gbufViewZ               = m_impl->gbufViewZ12.res.Get();
            aiIn.gbufRawDepth            = m_impl->gbufRawDepth12.res.Get();
            aiIn.gbufMotionVec           = activeMvRes;
            aiIn.gbufEmissive            = m_impl->gbufEmissive12.res.Get();

            aiIn.directDiffuse           = directRan ? m_impl->directLight.DirectDiffuseTexture() : nullptr;
            aiIn.directSpecular          = (directRan && wantLocal) ? m_impl->directLight.DirectSpecularTexture() : nullptr;
            aiIn.sunUnshadowedHdr        = (directRan && wantSun) ? m_impl->directLight.SunUnshadowedHdrTexture() : nullptr;
            aiIn.sunPenumbra             = (directRan && wantSun) ? m_impl->directLight.InPenumbraTexture() : nullptr;
            aiIn.sunTranslucency         = (directRan && wantSun &&
                (hasStainedGlass || aiTargetBackend == RtAiDenoiserBackendId::DlssRayReconstruction))
                ? m_impl->directLight.InTranslucencyTexture() : nullptr;
            aiIn.giDiffuseHitDist        = giRan ? m_impl->globalIllum.DiffuseRadianceHitDistResource() : nullptr;
            aiIn.reflSpecHitDist         = reflRan ? m_impl->reflections.SpecRadianceHitDist() : nullptr;
            aiIn.specNormalRoughNrd      = (reflRan && m_impl->reflections.DenoiseSpecNormalRough())
                ? m_impl->reflections.DenoiseSpecNormalRough()
                : (willRunSvgfDirect ? m_impl->nrdBaseNormRough.res.Get() : nullptr);
            aiIn.specDomainMask          = reflRan ? m_impl->reflections.SpecValidationMask() : nullptr;
            aiIn.specVirtualMv           = reflRan ? m_impl->reflections.SpecVirtualMv() : nullptr;

            aiIn.svgfBaseNormalRoughNrd  = willRunSvgfDirect ? m_impl->nrdBaseNormRough.res.Get() : nullptr;
            aiIn.svgfDirectLightHdr      = willRunSvgfDirect ? combinedDirectSrv : nullptr;
            aiIn.svgfDirectIsHighlights  = denoiseLocalDiff;
            aiIn.svgfDiffDenoiserIn      = willRunSvgfDirect ? diffDenoiserSrv : nullptr;

            aiIn.outLitOpaqueHdr         = m_impl->litOpaqueHdr.res.Get();
            aiIn.outIndirectDiffuse      = m_impl->denoisedDiff.res.Get();
            aiIn.outIndirectSpecular     = m_impl->denoisedSpec.res.Get();
            aiIn.outSunVis               = m_impl->denoisedSunVis.res.Get();
            aiIn.outSunTranslucency      = m_impl->denoisedSunTrans.res.Get();
            aiIn.restoreDescriptorHeap   = heap;

            RtAiDenoiserResult aiRes{};
            denoiserRan = m_impl->aiDenoiser.RecordDenoise(cmd, aiIn, aiRes);
            if (aiRes.succeeded && aiRes.executedBackend != RtAiDenoiserBackendId::SvgfV2)
                m_impl->aiDenoiserRanThisFrame = true;
            // Defensively guarantee unified BindlessHeap is bound for downstream Sync A passes.
            cmd->SetDescriptorHeaps(1, heaps);
            sunAlreadyComposited  = aiRes.sunAlreadyComposited;
            specAlreadyComposited = aiRes.specularAlreadyComposited;
        } else {
            RtNrdFrameInputs dIn{};
            dIn.inViewZ               = m_impl->gbufViewZ12.res.Get();
            dIn.inBaseNormalRoughness = m_impl->nrdBaseNormRough.res.Get();
            dIn.inSpecNormalRoughness = (reflRan && m_impl->reflections.DenoiseSpecNormalRough())
                ? m_impl->reflections.DenoiseSpecNormalRough() : m_impl->nrdBaseNormRough.res.Get();
            dIn.inMotionVectors       = activeMvRes;
            dIn.inMatMeta             = activeMatMetaRes;
            dIn.inDomainMask          = reflRan ? m_impl->reflections.SpecValidationMask() : nullptr;
            dIn.inSunPenumbra         = (directRan && wantSun) ? m_impl->directLight.InPenumbraTexture() : nullptr;
            dIn.inSunTranslucency     = (directRan && wantSun) ? m_impl->directLight.InTranslucencyTexture() : nullptr;
            dIn.inDiffRadianceHitDist = diffDenoiserSrv;
            dIn.inSpecRadianceHitDist = reflRan ? m_impl->reflections.SpecRadianceHitDist() : nullptr;
            dIn.inSpecVirtualMv       = reflRan ? m_impl->reflections.SpecVirtualMv() : nullptr;
            dIn.inDiffuseAlbedoAO     = (diffDenoiserSrv != nullptr) ? activeDiffAo : nullptr;
            dIn.inSpecEnvBrdf         = nullptr;
            dIn.inDirectLightHdr      = combinedDirectSrv;
            dIn.inEmissiveHdr         = m_impl->gbufEmissive12.res.Get();
            dIn.outSunVis             = m_impl->denoisedSunVis.res.Get();
            dIn.outSunTranslucency    = m_impl->denoisedSunTrans.res.Get();
            dIn.outDiffDenoised       = m_impl->denoisedDiff.res.Get();
            dIn.outSpecDenoised       = m_impl->denoisedSpec.res.Get();
            dIn.outLitOpaqueHdr       = skipSvgfComposite ? nullptr : m_impl->litOpaqueHdr.res.Get();
            dIn.width                 = m_impl->width;
            dIn.height                = m_impl->height;
            dIn.passOrdinal           = passOrd;
            dIn.isExtraPass           = (passOrd > 0u);
            dIn.resetHistory          = resetHistory;
            dIn.hasStainedGlass       = hasStainedGlass;
            dIn.aoPreApplied          = denoiseLocalDiff; // #323/#326: AO already applied strictly to GI in combineMode=4
            dIn.directLightIsHighlights = denoiseLocalDiff;
            dIn.pathTracedDiffuse     = (m_impl->framePathMask & (kRtPathGi | kRtPathShadows)) != 0u;
            dIn.tanSunHalfAngle       = tanSunHalfAngle;
            denoiserRan = m_impl->denoiser.RecordDenoise(cmd, slot, m_impl->currFrame, frameCbVa, dIn);
        }

        if (skipSvgfComposite && m_impl->combinePso && activeDiffAo && m_impl->gbufRawDepth12.res) {
            // Pack pure demodulated indirect bounce (0 on 2D sky & 3D skybox pixels via viewZ) for
            // Path A Eevee InjectEeveeGi or Path B Eevee+RT Post/Sky StageDNativeMerge!
            ID3D12Resource* giSrc = denoiserRan
                ? m_impl->denoisedDiff.res.Get()
                : (giRan ? m_impl->globalIllum.DiffuseRadianceHitDistResource() : nullptr);
            if (denoiserRan && m_impl->denoisedDiff.state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
                D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                    m_impl->denoisedDiff.res.Get(), m_impl->denoisedDiff.state,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                cmd->ResourceBarrier(1u, &b);
                m_impl->denoisedDiff.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            }
            uint32_t eeveeFlags = (m_impl->currFrame.depthParams.z > 0.5f) ? 1u : 0u;
            if (m_impl->gbufViewZ12.res) eeveeFlags |= 2u;
            if (eeveePathA) eeveeFlags |= 4u; // Indoor multi-bounce lift for CS2 fixed-exposure post_process (#457 Fix 2)
            m_impl->DispatchCombinePass(
                cmd, slot, /*passIndex=*/1u, /*combineMode=*/6u, /*flags=*/eeveeFlags,
                activeDiffAo, giSrc, m_impl->gbufRawDepth12.res.Get(),
                m_impl->gbufViewZ12.res.Get(),
                m_impl->litOpaqueHdr.res.Get(), m_impl->giConfig.bounceGain);
        }

        // Modulate deferred direct sun by contact-hardening denoised shadow visibility/translucency
        // and add directly onto unfogged litOpaqueHdr (skipped when DLSS-RR/FSR-RR already composited sun!).
        if (!skipSvgfComposite && denoiserRan && directRan && wantSun && !sunAlreadyComposited &&
            m_impl->directLight.DeferredSunShadowModulation() &&
            m_impl->combinePso && sunUnshTransitioned && m_impl->denoisedSunVis.res) {
            D3D12_RESOURCE_BARRIER sunSrv[2]{};
            uint32_t nss = 0u;
            if (m_impl->denoisedSunVis.state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
                sunSrv[nss++] = RtDxrContext::Transition(
                    m_impl->denoisedSunVis.res.Get(), m_impl->denoisedSunVis.state,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_impl->denoisedSunVis.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            }
            const bool useSunTrans = hasStainedGlass && (m_impl->denoisedSunTrans.res != nullptr);
            if (useSunTrans && m_impl->denoisedSunTrans.state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
                sunSrv[nss++] = RtDxrContext::Transition(
                    m_impl->denoisedSunTrans.res.Get(), m_impl->denoisedSunTrans.state,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_impl->denoisedSunTrans.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            }
            if (nss > 0u) cmd->ResourceBarrier(nss, sunSrv);

            m_impl->DispatchCombinePass(
                cmd, slot, /*passIndex=*/2u, /*combineMode=*/3u, /*flags=*/(useSunTrans ? 1u : 0u),
                m_impl->directLight.SunUnshadowedHdrTexture(),
                m_impl->denoisedSunVis.res.Get(),
                useSunTrans ? m_impl->denoisedSunTrans.res.Get() : nullptr,
                nullptr,
                m_impl->litOpaqueHdr.res.Get());
        }

        // Restore DirectLight (including SunUnshadowedHdr) / Reflections outputs back to UNORDERED_ACCESS
        {
            D3D12_RESOURCE_BARRIER restore[9]{};
            uint32_t nb = 0u;
            if (directRan) {
                restore[nb++] = RtDxrContext::Transition(m_impl->directLight.InPenumbraTexture(),     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                restore[nb++] = RtDxrContext::Transition(m_impl->directLight.InTranslucencyTexture(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                restore[nb++] = RtDxrContext::Transition(m_impl->directLight.DirectDiffuseTexture(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                restore[nb++] = RtDxrContext::Transition(m_impl->directLight.DirectSpecularTexture(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (sunUnshTransitioned) {
                    restore[nb++] = RtDxrContext::Transition(m_impl->directLight.SunUnshadowedHdrTexture(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }
            }
            if (reflRan) {
                if (m_impl->reflections.SpecRadianceHitDist())
                    restore[nb++] = RtDxrContext::Transition(m_impl->reflections.SpecRadianceHitDist(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (m_impl->reflections.DenoiseSpecNormalRough())
                    restore[nb++] = RtDxrContext::Transition(m_impl->reflections.DenoiseSpecNormalRough(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (m_impl->reflections.SpecValidationMask())
                    restore[nb++] = RtDxrContext::Transition(m_impl->reflections.SpecValidationMask(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (m_impl->reflections.SpecVirtualMv())
                    restore[nb++] = RtDxrContext::Transition(m_impl->reflections.SpecVirtualMv(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            if (nb > 0u) cmd->ResourceBarrier(nb, restore);
        }
    }

    // 12a. Reflections Resolve (wrapped in RtGpuScope::ReflPostSky ONLY when RT reflections ran & weren't
    //      already composited by DLSS-RR — guarantees exact refl = 0.00 ms when RT_FEAT_REFLECTIONS == 0!).
    if (reflRan && !specAlreadyComposited) {
        auto profReflPost = m_impl->dxr.ScopeProfile(RtGpuScope::ReflPostSky);
        ScopedDredEvent ev(cmd, L"RtSyncA:ReflectionsPost");
        const bool useDenoised = (mods & kRtModDenoiser) != 0u && m_impl->denoisedSpec.res != nullptr;
        if (useDenoised && m_impl->denoisedSpec.state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
            D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(m_impl->denoisedSpec.res.Get(), m_impl->denoisedSpec.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmd->ResourceBarrier(1u, &b);
            m_impl->denoisedSpec.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        RtReflectionsResolveInputs resIn{};
        resIn.syncA = reflIn;
        resIn.denoisedSpecSrv = useDenoised ? m_impl->denoisedSpec.res.Get() : nullptr;
        resIn.litOpaqueHdrUav = m_impl->litOpaqueHdr.res.Get();
        m_impl->reflections.RecordSyncA_PostDenoise(cmd, resIn);
    } else if (!reflRan && !eeveePathA && !eeveeStageDBase &&
               (curMode >= RtPipelineMode::Direct) &&
               (mods & kRtModReflections) && (mods & kRtModHdriSky) &&
               tlasVa != 0 && m_impl->gbufRawDepth12.res &&
               activeNormRough && activeDiffAo && activeSpecF0 && activeMatMetaRes) {
        // 12b. Zero-ray, zero-VRAM metallic EnvMap_Prefiltered IBL fallback (#403):
        //      Prevents shadowed M=1 metals (brass kickplates/doorknobs) from collapsing to #000000 black
        //      when RT_FEAT_REFLECTIONS == 0 (e.g. Full Perf 0xC7 or hybrid -refl), ~0.08 ms.
        ScopedDredEvent ev(cmd, L"RtSyncA:MetallicIblFallback");
        RtReflectionsResolveInputs resIn{};
        resIn.syncA.common.ringSlot        = slot;
        resIn.syncA.common.qualityPreset   = m_impl->qualityPreset;
        resIn.syncA.common.skyGain = m_impl->giConfig.skyGain;
        resIn.syncA.common.frameParamsCb   = frameCbVa;
        resIn.syncA.common.hdriParamsCb    = hdriCbVa;
        resIn.syncA.common.weatherCb       = (mods & kRtModMaterialOverride)
            ? m_impl->matOverridePass.WeatherParamsBuffer(slot)->GetGPUVirtualAddress() : 0;
        resIn.syncA.common.tlasGpuVa       = tlasVa;
        resIn.syncA.common.envMapLighting  = m_impl->hdriSky.EnvMapLighting();
        resIn.syncA.common.envMapBackdrop  = m_impl->hdriSky.EnvMapBackdrop();
        resIn.syncA.common.envSpecularCube = m_impl->hdriSky.EnvSpecularCube();
        resIn.syncA.common.brdfLut         = m_impl->hdriSky.BrdfLut();
        resIn.syncA.common.envDiffuseSh9Buf = m_impl->hdriSky.DiffuseSh9Buffer();
        resIn.syncA.common.instancesBuf    = m_impl->rayScene.RayInstancesBuffer();
        resIn.syncA.common.instanceCount   = m_impl->rayScene.Stats().activeTlasInstances;
        resIn.syncA.common.materialsBuf    = m_impl->rayScene.RayMaterialsBuffer();
        resIn.syncA.common.materialCount   = m_impl->rayScene.Stats().materialCount;
        resIn.syncA.gbufDepth              = m_impl->gbufRawDepth12.res.Get();
        resIn.syncA.gbufNormalRoughness    = activeNormRough;
        resIn.syncA.gbufDiffuseAo          = activeDiffAo;
        resIn.syncA.gbufSpecularF0Metal    = activeSpecF0;
        resIn.syncA.gbufCoatAniso          = activeCoatRF;
        resIn.syncA.gbufCoatNormal         = activeCoatNW;
        resIn.syncA.gbufMatMetaNg          = activeMatMetaRes;
        resIn.syncA.gbufMotionVec          = activeMvRes;
        resIn.litOpaqueHdrUav              = m_impl->litOpaqueHdr.res.Get();
        resIn.iblOnlyFallback              = true;
        m_impl->reflections.RecordSyncA_PostDenoise(cmd, resIn);
    }

    // 13. Sky Backdrop + 3D Skybox Relighting (outside ReflPostSky scope so disabled refl = 0.00 ms;
    //     passes raw G-Buffer SRVs so distant 3D skybox buildings/trees bypass MaterialOverride sky-skip!).
    if (wantSky && (mods & kRtModHdriSky) && m_impl->gbufRawDepth12.res) {
        auto profSky = m_impl->dxr.ScopeProfile(RtGpuScope::Sky);
        ScopedDredEvent ev(cmd, L"RtSyncA:SkyBackdrop");
        m_impl->hdriSky.RecordSkyBackdrop(
            cmd, frameCbVa, m_impl->gbufRawDepth12.res.Get(), DXGI_FORMAT_R32_FLOAT,
            m_impl->litOpaqueHdr.res.Get(), m_impl->width, m_impl->height, slot,
            activeMatMetaRes,
            m_impl->gbufDiffuseAo12.res.Get(),
            m_impl->gbufNormalRough12.res.Get(),
            m_impl->gbufEmissive12.res.Get());
    }

    // 13a. Path A Raster + GI ("Eevee") Fast Export: copy packed GI bounce to shared RGBA16F
    //      for 0.15 ms D3D11 InjectEeveeGi at OnTonemapIntercept (0.00 ms DX12 Sync B!).
    if (eeveePathA && m_impl->eeveeGiShared.IsValid() && m_impl->litOpaqueHdr.res) {
        m_impl->dxr.CopyPrivateToShared(cmd, m_impl->litOpaqueHdr, m_impl->eeveeGiShared);
    }

    // 13b. Phase 6 Interactive Paused Studio Progressive Refinement (`mirv_rt progressive on`, #250):
    // When paused with static camera and zero dirty flags, blends 1 fresh unbiased path-traced spp/frame
    // over the realtime denoised fallback (k=1..15 smooth crossfade, >=16 pure unbiased, auto-resets on move).
    if (m_impl->progressiveEnabledAtomic.load(std::memory_order_acquire) &&
        !m_impl->offlineJobActiveAtomic.load(std::memory_order_acquire) &&
        curMode >= RtPipelineMode::Rtgi && (mods & kRtModDenoiser) && (mods & kRtModGlobalIllum) &&
        m_impl->denoisedDiff.res && m_impl->denoisedSpec.res && m_impl->combinedDirectHdr.res &&
        tlasVa != 0 && m_impl->gbufRawDepth12.res && activeNormRough && activeDiffAo && m_impl->gbufMatMetaNg12.res) {
        const bool pausedStatic = m_impl->hasPrevFrame &&
            (m_impl->currFrame.prevCameraPosAndDt.w <= 1e-6f) &&
            m_impl->currFrame.modeAndFlags.z == 0u &&
            MatricesNearEqual(m_impl->currFrame.viewProj, m_impl->prevFrame.viewProj);
        if (!pausedStatic) {
            m_impl->progressiveSampleCount = 0u;
        } else {
            // Continue displaying the converged estimate after the sample cap.
            ScopedDredEvent ev(cmd, L"RtSyncA:PausedProgressive");
            // 1) Snapshot realtime denoised litOpaqueHdr -> denoisedDiff (SRV fallback for smooth k<16 blend)
            {
                D3D12_RESOURCE_BARRIER pre[2] = {
                    RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, D3D12_RESOURCE_STATE_COPY_SOURCE),
                    RtDxrContext::Transition(m_impl->denoisedDiff.res.Get(), m_impl->denoisedDiff.state, D3D12_RESOURCE_STATE_COPY_DEST),
                };
                cmd->ResourceBarrier(2u, pre);
                cmd->CopyResource(m_impl->denoisedDiff.res.Get(), m_impl->litOpaqueHdr.res.Get());
                D3D12_RESOURCE_BARRIER post[2] = {
                    RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(m_impl->denoisedDiff.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                };
                cmd->ResourceBarrier(2u, post);
                m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                m_impl->denoisedDiff.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            }
            // 2) Accumulate 1 sample into RGBA32F sppAccumHdr, writing crossfaded HDR into combinedDirectHdr -> litOpaqueHdr
            if (m_impl->combinedDirectHdr.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                    m_impl->combinedDirectHdr.res.Get(), m_impl->combinedDirectHdr.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                cmd->ResourceBarrier(1u, &b);
                m_impl->combinedDirectHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }
            OfflineAccumCB pcb{};
            pcb.accumSampleStart = m_impl->progressiveSampleCount;
            pcb.chunkSpp         = 1u;
            pcb.totalTargetSpp   = 256u;
            pcb.accumFlags       = (m_impl->progressiveSampleCount == 0u ? 1u : 0u) | 2u | 4u; // pausedProgressive | softFirefly
            pcb.fireflyMaxLuma   = m_impl->denoiserConfig.fireflyMaxLuma;
            pcb.subFrameCount    = 1u;
            if (!m_impl->denoiserBeganThisFrame) {
                m_impl->denoiser.BeginFrame(slot);
                m_impl->denoiserBeganThisFrame = true;
            }
            if (m_impl->denoiser.RecordOfflineAccumChunk(
                    cmd, slot, frameCbVa, pcb,
                    m_impl->litOpaqueHdr.res.Get(), m_impl->denoisedDiff.res.Get(),
                    m_impl->combinedDirectHdr.res.Get(), m_impl->width, m_impl->height)) {
                D3D12_RESOURCE_BARRIER pre[2] = {
                    RtDxrContext::Transition(m_impl->combinedDirectHdr.res.Get(), m_impl->combinedDirectHdr.state, D3D12_RESOURCE_STATE_COPY_SOURCE),
                    RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(),      m_impl->litOpaqueHdr.state,      D3D12_RESOURCE_STATE_COPY_DEST),
                };
                cmd->ResourceBarrier(2u, pre);
                cmd->CopyResource(m_impl->litOpaqueHdr.res.Get(), m_impl->combinedDirectHdr.res.Get());
                D3D12_RESOURCE_BARRIER post[2] = {
                    RtDxrContext::Transition(m_impl->combinedDirectHdr.res.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                    RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(),      D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                };
                cmd->ResourceBarrier(2u, post);
                m_impl->combinedDirectHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                if (m_impl->progressiveSampleCount < 256u) ++m_impl->progressiveSampleCount;
            } else {
                D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                    m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                cmd->ResourceBarrier(1u, &b);
                m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }
        }
    } else {
        m_impl->progressiveSampleCount = 0u;
    }
    } // end else (!isOfflineChunkRun)

    // 14. Phase 4 (Sync A): Lazy SmokeDirectAtlas (0 ms when smokeCount == 0 or Volumetrics OFF)
    if (wantVol && (mods & kRtModVolumetrics) &&
        smokeCount > 0u && tlasVa != 0) {
        const uint32_t volSlotBase = m_impl->volDescBase + slot * kPipelineVolDescsPerSlot;
        RtVolumetricsSceneBindings vBind{};
        vBind.bindlessHeap           = heap;
        vBind.bindlessHeapGpuStart   = m_impl->dxr.BindlessGeoTableGpuHandle();
        vBind.bindlessTexGpuStart    = m_impl->dxr.BindlessTexTableGpuHandle();
        vBind.bindlessGeoGpuStart    = m_impl->dxr.BindlessGeoTableGpuHandle();
        vBind.transientCpuStart      = m_impl->dxr.CpuHandle(volSlotBase);
        vBind.transientGpuStart      = m_impl->dxr.GpuHandle(volSlotBase);
        vBind.transientCapacity      = kPipelineVolDescsPerSlot;
        vBind.descriptorSize         = m_impl->dxr.DescriptorSize();
        vBind.frameParamsCbv         = frameCbVa;
        vBind.hdriParamsCbv          = hdriCbVa;
        vBind.tlasGpuVa              = tlasVa;
        vBind.rayInstancesBuf        = m_impl->rayScene.RayInstancesBuffer();
        vBind.rayInstancesCount      = m_impl->rayScene.Stats().activeTlasInstances;
        vBind.rayMaterialsBuf        = m_impl->rayScene.RayMaterialsBuffer();
        vBind.rayMaterialsCount      = m_impl->rayScene.Stats().materialCount;
        vBind.unifiedLightsBuf       = lightsUploaded ? m_impl->directLight.UnifiedLightsBuffer() : nullptr;
        vBind.unifiedLightsCount     = lightsUploaded ? m_impl->directLight.ActiveLightCount() : 0u;
        vBind.worldLightGridBuf      = lightsUploaded ? m_impl->directLight.WorldLightGridBuffer() : nullptr;
        if (lightsUploaded) {
            const RtFloat4 orig = m_impl->directLight.WorldGridOriginAndSize();
            vBind.lightGridDesc.originAndInvCell = {orig.x, orig.y, orig.z, orig.w > 0.0f ? (1.0f / orig.w) : 0.0f};
            vBind.lightGridDesc.dimsAndMaxPerCell = {kRtWorldGridX, kRtWorldGridY, kRtWorldGridZ, kRtWorldCellStrideU32};
            vBind.lightGridDesc.flagsAndCount = {1u, m_impl->directLight.ActiveLightCount(), 0u, 0u};
        }
        vBind.matMetaNgTex = activeMatMetaRes;
        m_impl->volumetrics.DispatchSyncA_SmokeDirectAtlas(cmd, slot, m_impl->currFrame, m_impl->volSettings, vBind);
    }

    // 15. Snapshot current depth/normal/matMeta (& litOpaqueHdr ONLY when Reflections/SSR active, #321 #7)
    {
        auto copyPrev = [&](ID3D12Resource* src, D3D12_RESOURCE_STATES srcState, PrivateTexture2D& dst) {
            if (!src || !dst.res) return;
            D3D12_RESOURCE_BARRIER pre[2] = {
                RtDxrContext::Transition(src, srcState, D3D12_RESOURCE_STATE_COPY_SOURCE),
                RtDxrContext::Transition(dst.res.Get(), dst.state, D3D12_RESOURCE_STATE_COPY_DEST),
            };
            cmd->ResourceBarrier(2u, pre);
            cmd->CopyResource(dst.res.Get(), src);
            D3D12_RESOURCE_BARRIER post[2] = {
                RtDxrContext::Transition(src, D3D12_RESOURCE_STATE_COPY_SOURCE, srcState),
                RtDxrContext::Transition(dst.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            };
            cmd->ResourceBarrier(2u, post);
            dst.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        };
        copyPrev(m_impl->gbufRawDepth12.res.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, m_impl->prevDepth12);
        copyPrev(activeNormRough,                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, m_impl->prevNormalRough12);
        copyPrev(activeMatMetaRes,                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, m_impl->prevMatMetaNg12);
        if (wantRefl) {
            copyPrev(m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, m_impl->prevLitHdr);
        }
    }

    // 16. Restore RtMaterialOverride outputs -> UAV and imported D3D11 shared textures -> COMMON
    if (matOutInSrv) {
        const RtMaterialOverrideOutputs mOut = m_impl->matOverridePass.OwnedOutputs();
        D3D12_RESOURCE_BARRIER toUav[6] = {
            RtDxrContext::Transition(mOut.outDiffuseAO,        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            RtDxrContext::Transition(mOut.outNormalRough,      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            RtDxrContext::Transition(mOut.outSpecF0Metal,      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            RtDxrContext::Transition(mOut.outCoatNormalWeight, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            RtDxrContext::Transition(mOut.outCoatRoughF0Aniso, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            RtDxrContext::Transition(mOut.outSssTrans,         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        cmd->ResourceBarrier(6u, toUav);
    }
    {
        D3D12_RESOURCE_BARRIER back[10]{};
        uint32_t nb = 0u;
        auto addOut = [&](ID3D12Resource* r) {
            if (r) back[nb++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        };
        addOut(m_impl->gbufViewZ12.res.Get());
        addOut(m_impl->gbufNormalRough12.res.Get());
        addOut(m_impl->gbufDiffuseAo12.res.Get());
        addOut(m_impl->gbufSpecF0Metal12.res.Get());
        addOut(m_impl->gbufEmissive12.res.Get());
        addOut(m_impl->gbufMatMetaNg12.res.Get());
        addOut(m_impl->gbufRawDepth12.res.Get());
        addOut(m_impl->gbufMotionVec12.res.Get());
        if (directBufsInSrv) {
            addOut(m_impl->directLight.UnifiedLightsBuffer());
            addOut(m_impl->directLight.WorldLightGridBuffer());
        }
        if (nb > 0u) cmd->ResourceBarrier(nb, back);
    }

    // 17. End DX12 Sync A -> hand off to CS2 Stage D (MBOIT smoke, particles, glass)
    if (!m_impl->dxr.SyncA_End(ctx)) {
        m_impl->SetLastError(m_impl->dxr.LastError());
        return false;
    }

    RtLighting::MarkSyncAComplete(ctx);
    // Seed frontmost GlassGBuffer depth from RtGBuffer's resolved 1x R32_FLOAT depth ONLY when RT_FEAT_GLASS is enabled.
    // Guard against wiping architectural glass already captured during [smoke.window] before Sync A (#226 TRAP #2).
    if (wantGlass && (mods & kRtModGBuffer) && !RtLighting::GetGlassGBufferViews().hasGlassDrawsThisFrame) {
        const RtGBufferSharedHandles h = m_impl->gbuffer.GetSharedHandles();
        if (h.rawDepthSrv) {
            ComPtr<ID3D11Resource> depthRes;
            ComPtr<ID3D11Texture2D> depthTex;
            h.rawDepthSrv->GetResource(&depthRes);
            if (depthRes && SUCCEEDED(depthRes.As(&depthTex)) && depthTex) {
                RtLighting::ClearGlassGBuffer(ctx, depthTex.Get());
            }
        }
    }
    m_impl->matOverrideRanThisFrame = matOutInSrv;
    m_impl->directRanThisFrame = directRan;
    m_impl->lightsUploadedThisFrame = lightsUploaded;
    m_impl->giRanThisFrame = giRan;
    m_impl->reflRanAtomic.store(reflRan, std::memory_order_release);
    if (mods & kRtModReflections) {
        m_impl->reflWidthAtomic.store(m_impl->reflections.Width(), std::memory_order_release);
        m_impl->reflHeightAtomic.store(m_impl->reflections.Height(), std::memory_order_release);
    }
    m_impl->syncARanThisFrame = true;
    return true;
}

bool RtLightingPipeline::OnPixelShaderBound(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps) {
    if (!m_impl->initialized.load(std::memory_order_acquire)) return false;
    const RtPipelineMode curMode = m_impl->frameMode;
    if (curMode == RtPipelineMode::Off) return false;
    // Phase 0 debug_* modes run without suppression (RtLighting::BeginFrame(..., false, ...)),
    // so detect CS2's first post_process.vfx_ps bind directly via WKPDID_D3DDebugObjectName.
    if (Impl::IsDebugMode(curMode)) {
        if (!ps || m_impl->debugTonemapTriggered) return false;
        char psName[256]{};
        ReadD3D11DebugName(ps, psName, sizeof(psName));
        if (ClassifyBoundaryShader(psName) == BoundaryShaderKind::Tonemap) {
            m_impl->debugTonemapTriggered = true;
            return true;
        }
        return false;
    }
    return RtLighting::OnPixelShaderBound(ctx, ps);
}

bool RtLightingPipeline::OnTonemapIntercept(
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* stageDSceneHdrTex,
    ID3D11Texture2D* smokeAbsorbanceTex,
    ID3D11ShaderResourceView* smokeAbsorbanceSrv)
{
    const RtPipelineMode curMode = m_impl->frameMode;
    const uint32_t mods = m_impl->ReadyModules();
    if (!m_impl->initialized.load(std::memory_order_acquire) || !ctx || curMode == RtPipelineMode::Off) return false;

    // Phase 0 Debug View fast display path: blit DebugView SRV straight onto CS2's bound RTV0!
    if (Impl::IsDebugMode(curMode)) {
        if (!m_impl->syncARanThisFrame && m_impl->rayScene.HasScene()) {
            m_impl->rayScene.RenderDebugView(ctx, m_impl->currFrame, Impl::DebugViewCode(curMode), RT_TRACE_REFLECTION_OPAQUE);
        }
        ID3D11ShaderResourceView* dbgSrv = m_impl->rayScene.DebugViewD3D11Srv();
        if (dbgSrv && (mods & kRtModDisplayBlit)) {
            const bool ok = m_impl->displayBlit.BlitToBoundTarget(
                ctx, dbgSrv, m_impl->width, m_impl->height, static_cast<uint32_t>(m_impl->frameCounter), 0.0f);
            m_impl->syncBRanThisFrame = ok;
            return ok;
        }
        return false;
    }

    if (m_impl->closedShutterSkipThisFrame) {
        // Pure closed-shutter sub-frame (0 ms GPU cost; skips CS2 native post_process and emission).
        m_impl->syncBRanThisFrame = false;
        return true;
    }

    if (!m_impl->syncARanThisFrame) {
        if (m_impl->frameEeveePathA) m_impl->eeveeLastDiagThisFrame = 6u;
        return false;
    }

    // ========================================================================
    // Path A — Pure Raster + GI ("Eevee / Fast") Native-Post Fast Path (#327/#330/#414/#452):
    //   0.00 ms DX12 Sync B! SyncA_End already queued GPU-side D3D11 fence wait.
    //   Verifies RTV[0] is CS2's final display tonemap target (rejecting half-res/FP16 pre-passes),
    //   probes PS t12 (EnvironmentNativeMaterial.cpp:918; with t0..t15 fallback), injects demodulated
    //   RTGI bounce via 0.15 ms D3D11 InjectEeveeGi, binds it back onto that exact slot (PS t12),
    //   and returns FALSE so CS2 executes its real native post_process.vfx_ps untouched!
    // ========================================================================
    if (m_impl->frameEeveePathA) {
        if (m_impl->exrExternalSourceBound) {
            RenderHdrCapture_SetExternalLinearHdrSource(nullptr);
            m_impl->exrExternalSourceBound = false;
        }
        if (!IsDisplayTonemapTarget(ctx, m_impl->width, m_impl->height)) {
            // Earlier post_process.vfx_ps pre-pass (e.g. bloom/luma into half-res/HDR scratch):
            // stay unarmed (do not set eeveeInjectRanThisFrame or MarkSyncBComplete) so the real
            // final display tonemap draw still intercepts cleanly (#450/#452).
            m_impl->eeveeLastDiagThisFrame = 2u;
            return false;
        }
        if (!(mods & kRtModDisplayBlit) || !m_impl->eeveeGiShared.d3d11Srv) {
            m_impl->eeveeLastDiagThisFrame = 4u;
            RtLighting::MarkSyncBComplete();
            m_impl->syncBRanThisFrame = false;
            return false;
        }
        ComPtr<ID3D11Texture2D> sceneTex;
        ComPtr<ID3D11ShaderResourceView> sceneSrv;
        uint32_t sceneSlot = 12u;
        if (!FindPostProcessSceneHdrSrv(
                ctx, m_impl->width, m_impl->height, stageDSceneHdrTex,
                sceneTex, sceneSrv, sceneSlot) || !sceneTex || !sceneSrv) {
            // Stay unarmed in case a subsequent post_process.vfx_ps draw binds the full-res HDR SRV.
            m_impl->eeveeLastDiagThisFrame = 3u;
            return false;
        }
        ID3D11ShaderResourceView* smokeSrv = smokeAbsorbanceSrv
            ? smokeAbsorbanceSrv
            : m_impl->GetOrCreateSmokeAbsSrv(smokeAbsorbanceTex);
        // Calibrate physical RTGI bounce (~1.35x) to CS2 native post_process.vfx_ps exposure (~1.09x
        // vs RtPostProcess ~1.5x) so indoor/shaded bounce matches Stock/Hybrid while outdoor stays unclipped.
        constexpr float kEeveeNativeExposureGiScale = 1.35f;
        ID3D11ShaderResourceView* injectedSrv = m_impl->displayBlit.InjectEeveeGi(
            m_impl->d3d11Device.Get(), ctx,
            sceneTex.Get(), sceneSrv.Get(),
            m_impl->eeveeGiShared.d3d11Srv.Get(),
            smokeSrv,
            RtLighting::IsNativePostCompressedHdr(),
            kEeveeNativeExposureGiScale);
        if (injectedSrv) {
            ctx->PSSetShaderResources(sceneSlot, 1u, &injectedSrv);
            m_impl->eeveeInjectRanThisFrame = true;
            m_impl->eeveeInjectSlot = sceneSlot;
            m_impl->eeveeLastDiagThisFrame = 0u;
            m_impl->lastEeveeInjectRanAtomic.store(true, std::memory_order_release);
            m_impl->lastEeveeInjectSlotAtomic.store(sceneSlot, std::memory_order_release);
            m_impl->lastEeveeInjectDiagAtomic.store(0u, std::memory_order_release);
        } else {
            m_impl->eeveeLastDiagThisFrame = 5u;
        }
        RtLighting::MarkSyncBComplete();
        m_impl->syncBRanThisFrame = false;
        return false; // Let CS2 execute native post_process.vfx_ps on our GI-injected PS t12!
    }

    const bool offlineJobActive = m_impl->offlineJobActiveAtomic.load(std::memory_order_acquire);
    const RtOfflineShutterPlan activePlan = CurrentOfflinePlan();
    const uint32_t subIdx = m_impl->offlineSubFrameAtomic.load(std::memory_order_acquire);
    const bool shutterMultiSub = offlineJobActive && (activePlan.subFramesPerOutput > 1u);
    const bool emitOutput = !offlineJobActive || activePlan.ShouldEmitOutputFrame(subIdx);

    // Final closed-shutter sub-frame resolve-only fast path (e.g. subIdx=7 on 180 deg K_sub=8):
    // skips all Froxels/Glass/Rain/Debris, resolves shutterAccumHdr -> compositeHdr -> EXR/Post/Blit!
    if (m_impl->resolveShutterOnlyThisFrame) {
        if (!m_impl->dxr.SyncB_Begin(ctx, &m_impl->currFrame)) {
            m_impl->SetLastError(m_impl->dxr.LastError());
            return false;
        }
        ID3D12GraphicsCommandList4* cmd = m_impl->dxr.CmdList();
        ID3D12DescriptorHeap* heap = m_impl->dxr.BindlessHeap();
        ID3D12DescriptorHeap* heaps[] = {heap};
        cmd->SetDescriptorHeaps(1, heaps);
        const uint32_t slot = m_impl->dxr.CurrentSlotIndex();
        const D3D12_GPU_VIRTUAL_ADDRESS frameCbVa = m_impl->dxr.FrameParamsGpuAddress();

        if (m_impl->compositeHdr.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                m_impl->compositeHdr.res.Get(), m_impl->compositeHdr.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmd->ResourceBarrier(1u, &b);
            m_impl->compositeHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        if (mods & kRtModDenoiser) {
            m_impl->denoiser.BeginFrame(slot);
            m_impl->denoiserBeganThisFrame = true;
            OfflineAccumCB scb{};
            scb.totalTargetSpp     = 1u;
            scb.shutterWeight      = 0.0f;
            scb.subFrameIndex      = subIdx;
            scb.subFrameCount      = activePlan.subFramesPerOutput;
            scb.shutterFirstActive = 0u;
            scb.shutterKernel      = static_cast<uint32_t>(activePlan.kernel);
            scb.shutterExposure    = std::clamp(activePlan.shutterAngleDeg / 360.0f, 0.0f, 1.0f);
            m_impl->denoiser.RecordShutterSubframe(
                cmd, slot, frameCbVa, scb, nullptr, m_impl->compositeHdr.res.Get(),
                /*resolveFinalSubFrame=*/true, m_impl->width, m_impl->height);
        }
        {
            D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                m_impl->compositeHdr.res.Get(), m_impl->compositeHdr.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmd->ResourceBarrier(1u, &b);
            m_impl->compositeHdr.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        const bool needExrTee = RenderHdrCapture_SequenceActive() || RenderHdrCapture_HasPendingGrab();
        if (needExrTee) {
            if (!m_impl->linearHdrExportShared.IsValid() ||
                m_impl->linearHdrExportShared.width != m_impl->width ||
                m_impl->linearHdrExportShared.height != m_impl->height) {
                m_impl->dxr.CreateSharedTexture2D(
                    m_impl->width, m_impl->height, DXGI_FORMAT_R16G16B16A16_FLOAT, false,
                    m_impl->linearHdrExportShared, "RtLinearHdrExport");
            }
            if (m_impl->linearHdrExportShared.IsValid()) {
                m_impl->dxr.CopyPrivateToShared(cmd, m_impl->compositeHdr, m_impl->linearHdrExportShared);
            }
        }
        bool postProcessed = false;
        if ((mods & kRtModHdriSky) && m_impl->postOutputPrivate.res && m_impl->postOutputShared.d3d12Res) {
            m_impl->hdriSky.RecordPostProcess(
                cmd, frameCbVa, m_impl->currFrame,
                m_impl->compositeHdr.res.Get(),
                m_impl->postOutputPrivate.res.Get(),
                m_impl->postOutputPrivate.state,
                m_impl->width, m_impl->height, slot);
            m_impl->postOutputPrivate.state = D3D12_RESOURCE_STATE_COMMON;
            m_impl->dxr.CopyPrivateToShared(cmd, m_impl->postOutputPrivate, m_impl->postOutputShared);
            postProcessed = true;
        }
        if (!m_impl->dxr.SyncB_End(ctx)) {
            m_impl->SetLastError(m_impl->dxr.LastError());
            return false;
        }
        if (needExrTee && m_impl->linearHdrExportShared.d3d11Tex) {
            RenderHdrCapture_SetExternalLinearHdrSource(m_impl->linearHdrExportShared.d3d11Tex.Get());
            m_impl->exrExternalSourceBound = true;
        } else if (m_impl->exrExternalSourceBound) {
            RenderHdrCapture_SetExternalLinearHdrSource(nullptr);
            m_impl->exrExternalSourceBound = false;
        }
        RtLighting::MarkSyncBComplete();
        if (postProcessed && (mods & kRtModDisplayBlit) && m_impl->postOutputShared.d3d11Srv) {
            const float rcas = (mods & kRtModHdriSky) ? m_impl->hdriSky.Settings().rcasSharpness : 0.20f;
            const bool blitted = m_impl->displayBlit.BlitToBoundTarget(
                ctx, m_impl->postOutputShared.d3d11Srv.Get(),
                m_impl->width, m_impl->height, static_cast<uint32_t>(m_impl->frameCounter), rcas);
            m_impl->syncBRanThisFrame = blitted;
            return blitted;
        }
        return true;
    }

    const uint32_t feat = m_impl->frameFeatureMask;
    const bool wantDirectAny = (curMode >= RtPipelineMode::Direct) && ((feat & RT_FEAT_DIRECT_SHADOWS) != 0u);
    const bool wantGi    = (curMode >= RtPipelineMode::Rtgi) && ((feat & RT_FEAT_RTGI) != 0u);
    const bool wantRefl  = (curMode >= RtPipelineMode::Reflections) && ((feat & RT_FEAT_REFLECTIONS) != 0u);
    const bool wantGlass = (curMode >= RtPipelineMode::Reflections) && ((feat & RT_FEAT_GLASS) != 0u);
    const bool wantVol   = (curMode >= RtPipelineMode::Full) && ((feat & RT_FEAT_VOLUMETRICS) != 0u);
    const bool wantSky   = (feat & RT_FEAT_SKY_REPLACEMENT) != 0u;
    const bool volActive = wantVol && RtVolumetrics::HasActiveFroxelWork(m_impl->volSettings);
    const bool eeveeStageDBase = (curMode == RtPipelineMode::Full) &&
                                 (m_impl->qualityPreset != RT_QUALITY_OFFLINE) &&
                                 !wantDirectAny && !wantRefl && !wantGlass && !volActive && wantGi;

    // 1. Publish GlassDepth (only when RT_FEAT_GLASS active) & Stage D copies when needed
    if (wantGlass) {
        RtLighting::PublishGlassDepthForSyncB(ctx);
        m_impl->RefreshSharedGlassHandles();
    }

    // Self-healing Stage-D HDR lookup: always prefer PS t12 (EnvironmentNativeMaterial.cpp:918)
    // if callerHintTex is null or doesn't match the resolved scene HDR size/format.
    ComPtr<ID3D11Texture2D> probedStageDTex;
    ComPtr<ID3D11ShaderResourceView> probedStageDSrv;
    ID3D11Texture2D* effectiveStageDHdrTex = stageDSceneHdrTex;
    {
        uint32_t probedSlot = 12u;
        if (FindPostProcessSceneHdrSrv(ctx, m_impl->width, m_impl->height, stageDSceneHdrTex,
                                       probedStageDTex, probedStageDSrv, probedSlot) && probedStageDTex) {
            effectiveStageDHdrTex = probedStageDTex.Get();
        }
    }

    const bool needStageDCopy = effectiveStageDHdrTex && m_impl->stageDSceneHdr.d3d11Tex &&
                                (volActive || !wantSky || !wantGlass || !wantVol || eeveeStageDBase || smokeAbsorbanceTex != nullptr);
    if (needStageDCopy) {
        m_impl->stageDSceneCopied = CopyD3D11ToSharedIfNeeded(ctx, effectiveStageDHdrTex, m_impl->stageDSceneHdr.d3d11Tex.Get());
    }
    if (smokeAbsorbanceTex && m_impl->stageDSmokeAbsorb.d3d11Tex) {
        m_impl->stageDSmokeCopied = CopyD3D11ToSharedIfNeeded(ctx, smokeAbsorbanceTex, m_impl->stageDSmokeAbsorb.d3d11Tex.Get());
    }

    // 2. Begin DX12 Sync B (pass updated post-TLAS currFrame so Sync B slice 1 has exact sceneCounts.x/y)
    if (!m_impl->dxr.SyncB_Begin(ctx, &m_impl->currFrame)) {
        m_impl->SetLastError(m_impl->dxr.LastError());
        return false;
    }

    ID3D12GraphicsCommandList4* cmd = m_impl->dxr.CmdList();
    ID3D12DescriptorHeap* heap = m_impl->dxr.BindlessHeap();
    ID3D12DescriptorHeap* heaps[] = {heap};
    cmd->SetDescriptorHeaps(1, heaps);

    const uint32_t slot = m_impl->dxr.CurrentSlotIndex();
    const D3D12_GPU_VIRTUAL_ADDRESS frameCbVa = m_impl->dxr.FrameParamsGpuAddress();
    const D3D12_GPU_VIRTUAL_ADDRESS hdriCbVa = (mods & kRtModHdriSky)
        ? m_impl->hdriSky.HdriParamsCbv(slot) : 0;
    const D3D12_GPU_VIRTUAL_ADDRESS tlasVa = m_impl->rayScene.TlasGpuVa();

    const GlassGBufferViews& glassViews = GetGlassGBufferViews();
    const bool runDebrisBlas = wantVol && (mods & kRtModVolumetrics) &&
                               m_impl->volSettings.debrisEnabled && m_impl->volSettings.buildDebrisBlas && tlasVa != 0;
    const bool runFroxels = volActive && (mods & kRtModVolumetrics) && tlasVa != 0;
    const bool runGlass = wantGlass && (mods & kRtModReflections) &&
                          glassViews.hasGlassDrawsThisFrame && m_impl->glassDepth12.res && tlasVa != 0;
    const bool runRainDebris = wantVol && (mods & kRtModVolumetrics) &&
                               (m_impl->volSettings.rainEnabled || m_impl->volSettings.debrisEnabled) && tlasVa != 0;
    const bool needStageDMerge = !runFroxels && m_impl->stageDSceneCopied &&
                                 (curMode != RtPipelineMode::GBuffer) &&
                                 (!wantSky || !wantGlass || !wantVol || eeveeStageDBase || m_impl->stageDSmokeCopied) &&
                                 (m_impl->combinePso != nullptr) && (m_impl->gbufRawDepth12.res != nullptr);
    const bool needSyncBComposite = runFroxels || needStageDMerge || runGlass || runRainDebris || shutterMultiSub;

    // Zero-Work Sync B Fast-Path (#321 §3): skip full-res CopyResource(compositeHdr, litOpaqueHdr)
    // when zero Sync B passes run and feed litOpaqueHdr directly into EXR/PostProcess!
    PrivateTexture2D* activeHdrOut = &m_impl->litOpaqueHdr;
    if (needSyncBComposite) {
        activeHdrOut = &m_impl->compositeHdr;
        D3D12_RESOURCE_BARRIER pre[2] = {
            RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, D3D12_RESOURCE_STATE_COPY_SOURCE),
            RtDxrContext::Transition(m_impl->compositeHdr.res.Get(), m_impl->compositeHdr.state, D3D12_RESOURCE_STATE_COPY_DEST),
        };
        cmd->ResourceBarrier(2u, pre);
        cmd->CopyResource(m_impl->compositeHdr.res.Get(), m_impl->litOpaqueHdr.res.Get());
        D3D12_RESOURCE_BARRIER post[2] = {
            RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            RtDxrContext::Transition(m_impl->compositeHdr.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        cmd->ResourceBarrier(2u, post);
        m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        m_impl->compositeHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }

    // Transition Sync B shared inputs & DirectLight buffers COMMON -> NON_PIXEL_SHADER_RESOURCE
    bool syncBLightBufsInSrv = false;
    bool syncBEmissiveInSrv = false;
    {
        D3D12_RESOURCE_BARRIER toSrv[11]{};
        uint32_t nb = 0u;
        auto addIn = [&](ID3D12Resource* r) {
            if (r) toSrv[nb++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        };
        if (runFroxels || runGlass || runRainDebris || needStageDMerge) {
            addIn(m_impl->gbufRawDepth12.res.Get());
            addIn(m_impl->gbufMatMetaNg12.res.Get());
        }
        if (needStageDMerge && m_impl->gbufEmissive12.res) {
            addIn(m_impl->gbufEmissive12.res.Get());
            syncBEmissiveInSrv = true;
        }
        if (runGlass) {
            addIn(m_impl->glassDepth12.res.Get());
            addIn(m_impl->glassTintOpacity12.res.Get());
            addIn(m_impl->glassNormalRough12.res.Get());
            addIn(m_impl->glassMotion12.res.Get());
        }
        if (m_impl->stageDSceneCopied && (runFroxels || needStageDMerge)) addIn(m_impl->stageDSceneHdr.d3d12Res.Get());
        if (m_impl->stageDSmokeCopied && (runFroxels || runGlass || needStageDMerge)) addIn(m_impl->stageDSmokeAbsorb.d3d12Res.Get());
        if (m_impl->lightsUploadedThisFrame && (mods & kRtModDirectLight) && (runFroxels || runGlass || runRainDebris)) {
            if (ID3D12Resource* r = m_impl->directLight.UnifiedLightsBuffer()) { addIn(r); syncBLightBufsInSrv = true; }
            if (ID3D12Resource* r = m_impl->directLight.WorldLightGridBuffer()) { addIn(r); syncBLightBufsInSrv = true; }
        }
        if (nb > 0u) cmd->ResourceBarrier(nb, toSrv);
    }

    // Prepare Volumetrics scene bindings for Sync B
    const uint32_t volSlotBase = m_impl->volDescBase + slot * kPipelineVolDescsPerSlot;
    RtVolumetricsSceneBindings vBind{};
    vBind.bindlessHeap           = heap;
    vBind.bindlessHeapGpuStart   = m_impl->dxr.BindlessGeoTableGpuHandle();
    vBind.bindlessTexGpuStart    = m_impl->dxr.BindlessTexTableGpuHandle();
    vBind.bindlessGeoGpuStart    = m_impl->dxr.BindlessGeoTableGpuHandle();
    vBind.transientCpuStart      = m_impl->dxr.CpuHandle(volSlotBase);
    vBind.transientGpuStart      = m_impl->dxr.GpuHandle(volSlotBase);
    vBind.transientCapacity      = kPipelineVolDescsPerSlot;
    vBind.descriptorSize         = m_impl->dxr.DescriptorSize();
    vBind.frameParamsCbv         = frameCbVa;
    vBind.hdriParamsCbv          = hdriCbVa;
    vBind.tlasGpuVa              = tlasVa;
    vBind.rayInstancesBuf        = m_impl->rayScene.RayInstancesBuffer();
    vBind.rayInstancesCount      = m_impl->rayScene.Stats().activeTlasInstances;
    vBind.rayMaterialsBuf        = m_impl->rayScene.RayMaterialsBuffer();
    vBind.rayMaterialsCount      = m_impl->rayScene.Stats().materialCount;
    if (m_impl->lightsUploadedThisFrame && (mods & kRtModDirectLight)) {
        vBind.unifiedLightsBuf   = m_impl->directLight.UnifiedLightsBuffer();
        vBind.unifiedLightsCount = m_impl->directLight.ActiveLightCount();
        vBind.worldLightGridBuf  = m_impl->directLight.WorldLightGridBuffer();
        const RtFloat4 orig      = m_impl->directLight.WorldGridOriginAndSize();
        vBind.lightGridDesc.originAndInvCell = {orig.x, orig.y, orig.z, orig.w > 0.0f ? (1.0f / orig.w) : 0.0f};
        vBind.lightGridDesc.dimsAndMaxPerCell = {kRtWorldGridX, kRtWorldGridY, kRtWorldGridZ, kRtWorldCellStrideU32};
        vBind.lightGridDesc.flagsAndCount = {1u, m_impl->directLight.ActiveLightCount(), 0u, 0u};
    }
    if (m_impl->giRanThisFrame && (mods & kRtModGlobalIllum) && m_impl->globalIllum.HasValidAirAmbient()) {
        vBind.airAmbientShTex[0] = m_impl->globalIllum.AirAmbientShRResource();
        vBind.airAmbientShTex[1] = m_impl->globalIllum.AirAmbientShGResource();
        vBind.airAmbientShTex[2] = m_impl->globalIllum.AirAmbientShBResource();
        vBind.airAmbientDesc.originAndInvCell = m_impl->globalIllum.AirAmbientOriginAndInvPitch();
        vBind.airAmbientDesc.extentAndValid   = m_impl->globalIllum.AirAmbientExtentAndValid();
    }
    vBind.sceneDepthTex      = m_impl->gbufRawDepth12.res.Get();
    vBind.matMetaNgTex       = m_impl->gbufMatMetaNg12.res.Get();
    vBind.litOpaqueHdrTex    = m_impl->litOpaqueHdr.res.Get();
    vBind.sceneHdrStageDTex  = m_impl->stageDSceneCopied ? m_impl->stageDSceneHdr.d3d12Res.Get() : m_impl->litOpaqueHdr.res.Get();
    vBind.smokeAbsorbanceTex = m_impl->stageDSmokeCopied ? m_impl->stageDSmokeAbsorb.d3d12Res.Get() : nullptr;
    vBind.glassDepthTex      = nullptr;
    vBind.glassLitHdrTex     = nullptr;
    vBind.compositeHdrOutTex = m_impl->compositeHdr.res.Get();

    // 3. Phase 4: Optional Debris Sim + BLAS before Froxels/Glass RT
    if (runDebrisBlas) {
        auto profDeb = m_impl->dxr.ScopeProfile(RtGpuScope::RainDebris);
        m_impl->volumetrics.DispatchSyncB_DebrisSimAndBlas(cmd, slot, m_impl->currFrame, m_impl->volSettings, vBind);
    }

    // 4. Phase 4: Unified Froxel Volumetrics (0.00 ms when Fog=0 / RT_FEAT_VOLUMETRICS==0)
    //    OR lightweight StageDNativeMergeCS preserving native sky/glass/smoke/particles when Froxels skipped!
    if (runFroxels) {
        auto profFrox = m_impl->dxr.ScopeProfile(RtGpuScope::Froxels);
        ScopedDredEvent ev(cmd, L"RtSyncB:Froxels");
        m_impl->volumetrics.DispatchSyncB_Froxels(cmd, slot, m_impl->currFrame, m_impl->volSettings, vBind);
        D3D12_RESOURCE_BARRIER ub = RtDxrContext::UavBarrier(m_impl->compositeHdr.res.Get());
        cmd->ResourceBarrier(1u, &ub);
    } else {
        // Clear stale froxel-valid flag immediately on Fog-ON -> Fog-OFF toggles (#404 #2 / #409)
        if (mods & kRtModVolumetrics) {
            m_impl->volumetrics.NotifyFroxelsSkippedThisFrame();
        }
        if (needStageDMerge) {
            ScopedDredEvent ev(cmd, L"RtSyncB:StageDNativeMerge");
            uint32_t mFlags = 32u; // hasStageD
            if (m_impl->currFrame.depthParams.z > 0.5f)  mFlags |= 1u;  // reversedDepth
            if (RtLighting::IsNativePostCompressedHdr()) mFlags |= 2u;  // compressedHdr
            if (wantSky)                                 mFlags |= 4u;  // keepRtSky
            if (m_impl->stageDSmokeCopied)               mFlags |= 8u;  // hasSmokeAbs
            if (eeveeStageDBase)                         mFlags |= 16u; // eeveeStageDBase
            // CS2's own picture is displayed at a fixed exposure of about 1.09.
            constexpr float kNativeExposure = 1.09f;
            const RtHdriSettings& camera = m_impl->hdriSky.Settings();
            ID3D12Resource* exposure = (mods & kRtModHdriSky) && ReplacesNativeTonemap() && camera.autoExposure
                ? m_impl->hdriSky.ExposureStateBuffer() : nullptr;
            if (exposure) mFlags |= 64u; // undo our automatic exposure on CS2's see-through layer
            m_impl->DispatchCombinePass(
                cmd, slot, /*passIndex=*/3u, /*combineMode=*/7u, mFlags,
                m_impl->stageDSceneHdr.d3d12Res.Get(),
                m_impl->gbufEmissive12.res.Get(),
                m_impl->gbufRawDepth12.res.Get(),
                m_impl->stageDSmokeCopied ? m_impl->stageDSmokeAbsorb.d3d12Res.Get() : nullptr,
                m_impl->compositeHdr.res.Get(),
                kNativeExposure * std::exp2(camera.exposureCompensationEv), 0.0f, exposure);
        }
    }

    // 5. Phase 3b: Sparse Architectural Glass RT Reflections & Refraction directly onto compositeHdr (0.00 ms if Glass OFF or 0 glass)
    if (runGlass) {
        auto profGlass = m_impl->dxr.ScopeProfile(RtGpuScope::Glass);
        ScopedDredEvent ev(cmd, L"RtSyncB:Glass");
        RtGlassSyncBInputs gIn{};
        gIn.common.ringSlot = slot;
        gIn.common.qualityPreset = m_impl->qualityPreset;
        gIn.common.skyGain = m_impl->giConfig.skyGain;
        gIn.common.frameParamsCb = frameCbVa;
        gIn.common.hdriParamsCb = hdriCbVa;
        gIn.common.weatherCb = (mods & kRtModMaterialOverride)
            ? m_impl->matOverridePass.WeatherParamsBuffer(slot)->GetGPUVirtualAddress() : 0;
        gIn.common.tlasGpuVa = tlasVa;
        if (mods & kRtModHdriSky) {
            gIn.common.envMapLighting  = m_impl->hdriSky.EnvMapLighting();
            gIn.common.envMapBackdrop  = m_impl->hdriSky.EnvMapBackdrop();
            gIn.common.envSpecularCube = m_impl->hdriSky.EnvSpecularCube();
            gIn.common.brdfLut         = m_impl->hdriSky.BrdfLut();
            gIn.common.envDiffuseSh9Buf = m_impl->hdriSky.DiffuseSh9Buffer();
        }
        gIn.common.instancesBuf     = m_impl->rayScene.RayInstancesBuffer();
        gIn.common.instanceCount    = m_impl->rayScene.Stats().activeTlasInstances;
        gIn.common.materialsBuf     = m_impl->rayScene.RayMaterialsBuffer();
        gIn.common.materialCount    = m_impl->rayScene.Stats().materialCount;
        gIn.common.matOverridesBuf  = m_impl->matOverrideRanThisFrame ? m_impl->matOverridePass.OverrideTableBuffer() : nullptr;
        gIn.common.lightsBuf        = vBind.unifiedLightsBuf;
        gIn.common.lightCount       = vBind.unifiedLightsCount;
        gIn.common.worldLightGridBuf = vBind.worldLightGridBuf;
        gIn.common.worldGridOriginAndSize = m_impl->lightsUploadedThisFrame
            ? m_impl->directLight.WorldGridOriginAndSize() : RtFloat4{0.0f, 0.0f, 0.0f, 0.0f};
        gIn.common.smokesBuf        = m_impl->smokesUpload[slot].Get();
        gIn.common.smokeCount       = m_impl->volSettings.smokeCount;
        if (m_impl->giRanThisFrame && (mods & kRtModGlobalIllum)) {
            gIn.common.sharcHashKeysBuf = m_impl->globalIllum.SharcKeysBuffer();
            gIn.common.sharcRadSkyBuf   = m_impl->globalIllum.SharcResolvedBuffer();
            gIn.common.sharcMetaBuf     = m_impl->globalIllum.SharcMetaBuffer();
            gIn.common.sharcSlotCount   = m_impl->globalIllum.SharcSlotCount();
            gIn.common.sharcCameraPos   = {
                m_impl->currFrame.cameraPosAndTime.x,
                m_impl->currFrame.cameraPosAndTime.y,
                m_impl->currFrame.cameraPosAndTime.z,
            };
        }
        gIn.opaqueDepth          = m_impl->gbufRawDepth12.res.Get();
        gIn.glassDepth           = m_impl->glassDepth12.res.Get();
        gIn.glassNormalRoughness = m_impl->glassNormalRough12.res.Get();
        gIn.glassTintTrans       = m_impl->glassTintOpacity12.res.Get();
        gIn.glassMotionVec       = m_impl->glassMotion12.res.Get();
        gIn.smokeAbsorbance      = vBind.smokeAbsorbanceTex;
        gIn.litOpaqueHdrSrv      = m_impl->litOpaqueHdr.res.Get();
        gIn.sceneHdrUav          = m_impl->compositeHdr.res.Get();
        gIn.directComposite      = true;
        m_impl->reflections.RecordSyncB_Glass(cmd, gIn);
        D3D12_RESOURCE_BARRIER ub = RtDxrContext::UavBarrier(m_impl->compositeHdr.res.Get());
        cmd->ResourceBarrier(1u, &ub);
    }

    // 6. Phase 4: DXR Roof-Occluded Rain & Wind Debris Composite (foreground over opaque + windows)
    if (wantVol && (mods & kRtModVolumetrics) && tlasVa != 0) {
        if (runRainDebris) {
            auto profRain = m_impl->dxr.ScopeProfile(RtGpuScope::RainDebris);
            m_impl->volumetrics.DispatchSyncB_RainAndDebrisComposite(cmd, slot, m_impl->currFrame, m_impl->volSettings, vBind);
        }
        m_impl->volumetrics.FlushRetiredResources(slot);
    }

    // 7. Phase 6 Physical Shutter Sub-Frame Integration (when K_sub > 1) + Pre-Tonemap EXR Tee
    //    + Phase 1 Auto-Exposure / Karis Bloom / Halation / AgX-ACES Tonemap
    if (activeHdrOut->state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
        D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
            activeHdrOut->res.Get(), activeHdrOut->state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmd->ResourceBarrier(1u, &b);
        activeHdrOut->state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }

    if (shutterMultiSub && (mods & kRtModDenoiser)) {
        ScopedDredEvent ev(cmd, L"RtSyncB:ShutterIntegrate");
        if (m_impl->litOpaqueHdr.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            D3D12_RESOURCE_BARRIER b = RtDxrContext::Transition(
                m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmd->ResourceBarrier(1u, &b);
            m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        if (!m_impl->denoiserBeganThisFrame) {
            m_impl->denoiser.BeginFrame(slot);
            m_impl->denoiserBeganThisFrame = true;
        }
        OfflineAccumCB scb{};
        scb.totalTargetSpp     = 1u;
        scb.shutterWeight      = activePlan.ComputeShutterWeight(subIdx);
        scb.subFrameIndex      = subIdx;
        scb.subFrameCount      = activePlan.subFramesPerOutput;
        scb.shutterFirstActive = activePlan.IsFirstActiveSubFrame(subIdx) ? 1u : 0u;
        scb.shutterKernel      = static_cast<uint32_t>(activePlan.kernel);
        scb.shutterExposure    = std::clamp(activePlan.shutterAngleDeg / 360.0f, 0.0f, 1.0f);
        m_impl->denoiser.RecordShutterSubframe(
            cmd, slot, frameCbVa, scb,
            m_impl->compositeHdr.res.Get(), m_impl->litOpaqueHdr.res.Get(),
            emitOutput, m_impl->width, m_impl->height);

        if (emitOutput) {
            D3D12_RESOURCE_BARRIER pre[2] = {
                RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(), m_impl->litOpaqueHdr.state, D3D12_RESOURCE_STATE_COPY_SOURCE),
                RtDxrContext::Transition(m_impl->compositeHdr.res.Get(), m_impl->compositeHdr.state, D3D12_RESOURCE_STATE_COPY_DEST),
            };
            cmd->ResourceBarrier(2u, pre);
            cmd->CopyResource(m_impl->compositeHdr.res.Get(), m_impl->litOpaqueHdr.res.Get());
            D3D12_RESOURCE_BARRIER post[2] = {
                RtDxrContext::Transition(m_impl->litOpaqueHdr.res.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                RtDxrContext::Transition(m_impl->compositeHdr.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            };
            cmd->ResourceBarrier(2u, post);
            m_impl->litOpaqueHdr.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            m_impl->compositeHdr.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
    }

    // Demand-allocated 1x RGBA16F pre-tonemap linear HDR EXR tee (0 MiB when EXR/hdrgrab inactive, #250)
    const bool needExrTee = emitOutput && (RenderHdrCapture_SequenceActive() || RenderHdrCapture_HasPendingGrab());
    if (needExrTee) {
        if (!m_impl->linearHdrExportShared.IsValid() ||
            m_impl->linearHdrExportShared.width != m_impl->width ||
            m_impl->linearHdrExportShared.height != m_impl->height) {
            m_impl->dxr.CreateSharedTexture2D(
                m_impl->width, m_impl->height, DXGI_FORMAT_R16G16B16A16_FLOAT, false,
                m_impl->linearHdrExportShared, "RtLinearHdrExport");
        }
        if (m_impl->linearHdrExportShared.IsValid()) {
            m_impl->dxr.CopyPrivateToShared(cmd, *activeHdrOut, m_impl->linearHdrExportShared);
        }
    }

    bool postProcessed = false;
    if (emitOutput && (mods & kRtModHdriSky) && m_impl->postOutputPrivate.res && m_impl->postOutputShared.d3d12Res) {
        auto profPost = m_impl->dxr.ScopeProfile(RtGpuScope::PostProcess);
        ScopedDredEvent ev(cmd, L"RtSyncB:PostProcess");
        m_impl->hdriSky.RecordPostProcess(
            cmd, frameCbVa, m_impl->currFrame,
            activeHdrOut->res.Get(),
            m_impl->postOutputPrivate.res.Get(),
            m_impl->postOutputPrivate.state,
            m_impl->width, m_impl->height, slot);
        // RecordPostProcess unconditionally transitions its output to COMMON on exit.
        m_impl->postOutputPrivate.state = D3D12_RESOURCE_STATE_COMMON;
        m_impl->dxr.CopyPrivateToShared(cmd, m_impl->postOutputPrivate, m_impl->postOutputShared);
        postProcessed = true;
    }

    // Restore shared Sync B inputs & DirectLight buffers back to COMMON
    {
        D3D12_RESOURCE_BARRIER back[11]{};
        uint32_t nb = 0u;
        auto addOut = [&](ID3D12Resource* r) {
            if (r) back[nb++] = RtDxrContext::Transition(r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        };
        if (runFroxels || runGlass || runRainDebris || needStageDMerge) {
            addOut(m_impl->gbufRawDepth12.res.Get());
            addOut(m_impl->gbufMatMetaNg12.res.Get());
        }
        if (syncBEmissiveInSrv) addOut(m_impl->gbufEmissive12.res.Get());
        if (runGlass) {
            addOut(m_impl->glassDepth12.res.Get());
            addOut(m_impl->glassTintOpacity12.res.Get());
            addOut(m_impl->glassNormalRough12.res.Get());
            addOut(m_impl->glassMotion12.res.Get());
        }
        if (m_impl->stageDSceneCopied && (runFroxels || needStageDMerge)) addOut(m_impl->stageDSceneHdr.d3d12Res.Get());
        if (m_impl->stageDSmokeCopied && (runFroxels || runGlass || needStageDMerge)) addOut(m_impl->stageDSmokeAbsorb.d3d12Res.Get());
        if (syncBLightBufsInSrv) {
            addOut(m_impl->directLight.UnifiedLightsBuffer());
            addOut(m_impl->directLight.WorldLightGridBuffer());
        }
        if (nb > 0u) cmd->ResourceBarrier(nb, back);
    }

    // 8. End DX12 Sync B -> Bind pre-tonemap EXR source (if active) & DisplayBlit onto CS2 RTV0!
    if (!m_impl->dxr.SyncB_End(ctx)) {
        m_impl->SetLastError(m_impl->dxr.LastError());
        return false;
    }
    if (needExrTee && m_impl->linearHdrExportShared.d3d11Tex) {
        RenderHdrCapture_SetExternalLinearHdrSource(m_impl->linearHdrExportShared.d3d11Tex.Get());
        m_impl->exrExternalSourceBound = true;
    } else if (m_impl->exrExternalSourceBound) {
        RenderHdrCapture_SetExternalLinearHdrSource(nullptr);
        m_impl->exrExternalSourceBound = false;
    }
    RtLighting::MarkSyncBComplete();

    if (!emitOutput) {
        // Non-emitting shutter sub-frame: accumulated into shutterAccumHdr, skip DisplayBlit & native post_process.
        m_impl->syncBRanThisFrame = false;
        return true;
    }

    if (postProcessed && (mods & kRtModDisplayBlit) && m_impl->postOutputShared.d3d11Srv) {
        const float rcas = (mods & kRtModHdriSky) ? m_impl->hdriSky.Settings().rcasSharpness : 0.20f;
        const bool blitted = m_impl->displayBlit.BlitToBoundTarget(
            ctx, m_impl->postOutputShared.d3d11Srv.Get(),
            m_impl->width, m_impl->height, static_cast<uint32_t>(m_impl->frameCounter), rcas);
        m_impl->syncBRanThisFrame = blitted;
        return blitted;
    }
    return false;
}

void RtLightingPipeline::OnBeforeUi(ID3D11DeviceContext* ctx) {
    if (!m_impl->initialized.load(std::memory_order_acquire) || !ctx) return;
    RtLighting::OnBeforeUi(ctx);
}

void RtLightingPipeline::EndPresent(ID3D11DeviceContext* ctx) {
    if (!m_impl->initialized.load(std::memory_order_acquire)) return;
    if (ctx) RtLighting::EndPresent(ctx);

    const RtPipelineMode curMode = m_impl->frameMode;
    const uint32_t feat = m_impl->frameFeatureMask;
    const uint32_t mods = m_impl->ReadyModules();
    const bool active = (curMode != RtPipelineMode::Off);
    const bool gbufActive = Impl::NeedsSuppressionAndGBuffer(curMode) && (feat != RT_FEAT_NONE);
    if (mods & kRtModGBuffer)     m_impl->gbuffer.PollIdleEvict(gbufActive);
    if (mods & kRtModDenoiser)    m_impl->denoiser.TickIdleEviction(active);
    if (mods & kRtModReflections) {
        const bool reflOrGlassActive = active && (curMode >= RtPipelineMode::Reflections) &&
                                       ((feat & (RT_FEAT_REFLECTIONS | RT_FEAT_GLASS)) != 0u);
        m_impl->reflections.PollIdleRelease(reflOrGlassActive);
        m_impl->reflWidthAtomic.store(m_impl->reflections.Width(), std::memory_order_release);
        m_impl->reflHeightAtomic.store(m_impl->reflections.Height(), std::memory_order_release);
        if (!reflOrGlassActive) {
            m_impl->reflRanAtomic.store(false, std::memory_order_release);
        }
    }
    if (mods & kRtModVolumetrics) {
        const bool volFeat = active && (curMode >= RtPipelineMode::Full) && ((feat & RT_FEAT_VOLUMETRICS) != 0u);
        m_impl->volumetrics.TickIdleEviction(
            volFeat && RtVolumetrics::HasActiveFroxelWork(m_impl->volSettings),
            volFeat && m_impl->volSettings.smokeCount > 0u,
            volFeat && m_impl->volSettings.rainEnabled,
            volFeat && m_impl->volSettings.debrisEnabled);
    }
    // DLSS / FSR hold hundreds of MB; free them once nothing has used them for a while.
    if (mods & kRtModAiDenoiser) {
        if (m_impl->aiDenoiserRanThisFrame) {
            m_impl->aiIdleFrames = 0u;
        } else if (m_impl->aiIdleFrames < Impl::kIdleReleaseFrames && ++m_impl->aiIdleFrames == Impl::kIdleReleaseFrames) {
            m_impl->dxr.Drain();
            m_impl->aiDenoiser.ReleaseIdle();
        }
        m_impl->aiDenoiserRanThisFrame = false;
    }
    // With Ray Tracing off, the full-screen targets go too; turning it on again rebuilds them.
    if (active) {
        m_impl->offFrames = 0u;
    } else if (m_impl->offFrames < Impl::kIdleReleaseFrames && ++m_impl->offFrames == Impl::kIdleReleaseFrames &&
               m_impl->width != 0u) {
        m_impl->dxr.Drain();
        m_impl->ReleaseResolutionTargets();
        m_impl->width = m_impl->height = 0u;
    }
    m_impl->dxr.PollRelease();
    m_impl->debugTonemapTriggered = false;

    if (active && m_impl->frameEeveePathA) {
        m_impl->lastEeveeInjectRanAtomic.store(m_impl->eeveeInjectRanThisFrame, std::memory_order_release);
        m_impl->lastEeveeInjectSlotAtomic.store(m_impl->eeveeInjectSlot, std::memory_order_release);
        m_impl->lastEeveeInjectDiagAtomic.store(
            m_impl->eeveeInjectRanThisFrame ? 0u : m_impl->eeveeLastDiagThisFrame,
            std::memory_order_release);
    } else {
        m_impl->lastEeveeInjectRanAtomic.store(false, std::memory_order_release);
        m_impl->lastEeveeInjectSlotAtomic.store(12u, std::memory_order_release);
        m_impl->lastEeveeInjectDiagAtomic.store(0u, std::memory_order_release);
    }

    if (active) {
        if (m_impl->passOrdinalAtomic.load(std::memory_order_acquire) == 0u) {
            m_impl->prevFrame = m_impl->currFrame;
            m_impl->hasPrevFrame = true;
            ++m_impl->frameCounter;
        }
        const auto elapsed = std::chrono::steady_clock::now() - m_impl->frameStartTime;
        m_impl->lastFrameMs = std::chrono::duration<double, std::milli>(elapsed).count();
        m_impl->lastFrameMsAtomic.store(m_impl->lastFrameMs, std::memory_order_release);
        const RtRaySceneStats& rs = m_impl->rayScene.Stats();
        const RtDenoiserStats ds = m_impl->denoiser.GetStats();
        const uint64_t totalVram =
            rs.blasCompactedBytes + rs.textureVramBytes +
            m_impl->directLight.AllocatedVramBytes() +
            m_impl->globalIllum.VramStats().TotalBytes() +
            m_impl->volumetrics.GetVramStats().totalBytes +
            ds.vramBytesRealtime + ds.vramBytesOffline +
            m_impl->aiDenoiser.AllocatedVramBytes();
        m_impl->lastVramBytesAtomic.store(totalVram, std::memory_order_release);
    } else {
        m_impl->hasPrevFrame = false;
        m_impl->lastFrameMs = 0.0;
        m_impl->lastFrameMsAtomic.store(0.0, std::memory_order_release);
    }
}

// ============================================================================
// Live Shader Hot-Reload (`mirv_rt reload_shaders [dir]`)
// ============================================================================
bool RtLightingPipeline::ReloadShadersFromDisk(const wchar_t* dxilDir, std::string* outReply) {
    const std::filesystem::path dir = (dxilDir && dxilDir[0])
        ? std::filesystem::path(dxilDir)
        : (m_impl->shaderDirW.empty() ? DefaultShaderDir() : std::filesystem::path(m_impl->shaderDirW));
    m_impl->shaderDirW = dir.wstring();

    if (!m_impl->initialized.load(std::memory_order_acquire) || !m_impl->dxr.IsReady()) {
        if (outReply) *outReply = "mirv_rt reload_shaders: pipeline not initialized yet (saved dir for next init)";
        return false;
    }

    const auto t0 = std::chrono::steady_clock::now();
    m_impl->dxr.Drain();

    // 1. Reload Phase 0 RtRayScene shaders
    const bool rayOk = m_impl->rayScene.ReloadShadersFromDisk(dir.c_str());

    // Snapshot live HDRI & AI denoiser settings so mirv_rt reload_shaders preserves user selections
    const RtHdriSettings savedHdriSettings = m_impl->hdriSky.Settings();
    const bool hadLoadedHdri = m_impl->hdriSky.HasLoadedHdri();
    const std::string savedHdriPath = m_impl->hdriSky.LoadedPathUtf8();
    const RtAiDenoiserMode savedAiMode = m_impl->aiDenoiser.Mode();
    const RtAiDenoiserQuality savedAiQuality = m_impl->aiDenoiser.Quality();
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        m_impl->queuedDenoiserMode = savedAiMode;
        m_impl->queuedDenoiserQuality = savedAiQuality;
    }

    // 2. Reload Phases 1-4 disk .cso/.dxil blobs and rebuild PSOs cleanly
    m_impl->LoadDiskShaders(dir);
    m_impl->volumetrics.Shutdown();
    m_impl->reflections.Shutdown();
    m_impl->globalIllum.Shutdown();
    m_impl->aiDenoiser.Shutdown();
    m_impl->denoiser.Shutdown();
    m_impl->actorSkin.Shutdown();
    m_impl->directLight.Shutdown();
    m_impl->matOverridePass.Shutdown();
    m_impl->hdriSky.Shutdown();

    m_impl->readyModules.fetch_and(
        kRtModDxrContext | kRtModRayScene | kRtModGBuffer | kRtModDisplayBlit,
        std::memory_order_release);
    m_impl->InitDx12Subsystems();

    const uint32_t mods = m_impl->ReadyModules();
    if (mods & kRtModHdriSky) {
        m_impl->hdriSky.SetSettings(savedHdriSettings);
        if (hadLoadedHdri && !savedHdriPath.empty()) {
            m_impl->hdriSky.LoadHdriFileAsync(Utf8ToWide(savedHdriPath));
        }
    }

    if (m_impl->width > 0u && m_impl->height > 0u) {
        std::string err;
        const bool fullResDi = (m_impl->qualityPreset == RT_QUALITY_HIGH || m_impl->qualityPreset == RT_QUALITY_OFFLINE);
        if (mods & kRtModHdriSky)          m_impl->hdriSky.OnResize(m_impl->width, m_impl->height);
        if (mods & kRtModMaterialOverride) m_impl->matOverridePass.ResizeOutputs(m_impl->width, m_impl->height);
        if (mods & kRtModDirectLight)      m_impl->directLight.EnsureResolution(m_impl->width, m_impl->height, fullResDi, &err);
        if (mods & kRtModDenoiser)         m_impl->denoiser.EnsureResolution(m_impl->width, m_impl->height, err);
        if (mods & kRtModGlobalIllum)      m_impl->globalIllum.EnsureResolution(m_impl->width, m_impl->height, m_impl->qualityPreset, m_impl->giConfig.halfResInteractive, &err);
        if (mods & kRtModReflections)      m_impl->reflections.Resize(m_impl->width, m_impl->height, err);
        if (mods & kRtModVolumetrics)      m_impl->volumetrics.OnResize(m_impl->width, m_impl->height);
    }

    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (outReply) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(1)
            << "mirv_rt reload_shaders: reloaded " << m_impl->diskShaders.blobs.size()
            << " disk blobs (rayScene=" << (rayOk ? "ok" : "builtin")
            << ", modules=0x" << std::hex << mods << std::dec
            << ") in " << ms << " ms";
        *outReply = oss.str();
    }
    return true;
}

// ============================================================================
// Console Command Handler (`mirv_rt ...`) — Thread-safe (queues GPU ops for render thread)
// ============================================================================
bool RtLightingPipeline::HandleCommand(const char* args, std::string* outReply) {
    auto reply = [&](const std::string& msg) {
        if (outReply) *outReply = msg;
    };

    const std::vector<std::string> tok = SplitArgs(args);
    if (tok.empty()) {
        reply("Usage: mirv_rt <engine|feat|mode|preset|denoiser|denoiser_quality|denoiser_view|path|gi_spp|sharpness|denoiser_detail|hdri|time|sun_path|sun|sun_power|sun_angle|sun_color|sky_rot|sky_tilt|sky_mirror|sky_clouds|sky_storm|sky_density|sky_height|sky_wind|sky_wind_dir|sky_wisps|sky_contrails|stars|moon|moon_phase|moon_size|sky_haze|map_lights|fill_lights|gi_bounce|gi_sky|player_fill|shadow_softness|lamp_angle|wetness|puddles|rain|rain_engine|fog|debris|tonemap|exposure|exposure_bias|offline_spp|shutter_subframes|shutter_angle|shutter_kernel|progressive|reload_shaders|status>");
        return true;
    }

    const std::string cmd = ToLowerAscii(tok[0]);

    auto parseBoolToken = [](const std::string& raw, bool& outVal) -> bool {
        const std::string s = ToLowerAscii(raw);
        if (s == "1" || s == "on" || s == "true" || s == "yes") { outVal = true; return true; }
        if (s == "0" || s == "off" || s == "false" || s == "no") { outVal = false; return true; }
        return false;
    };

    if (cmd == "status") {
        reply(StatusSummary());
        return true;
    }

    if (cmd == "engine") {
        if (tok.size() < 2) {
            std::ostringstream oss;
            oss << "mirv_rt engine = " << RtEngineModeName(EngineMode())
                << " (feat=0x" << std::hex << EffectiveFeatureMask() << std::dec << ")";
            reply(oss.str());
            return true;
        }
        const std::string e = ToLowerAscii(tok[1]);
        if      (e == "off" || e == "0" || e == "native")                       SetEngineMode(RT_ENGINE_OFF);
        else if (e == "raster_gi" || e == "eevee" || e == "fast")               SetEngineMode(RT_ENGINE_RASTER_GI);
        else if (e == "hybrid")                                                 SetEngineMode(RT_ENGINE_HYBRID);
        else if (e == "full" || e == "on" || e == "rt")                         SetEngineMode(RT_ENGINE_FULL);
        else if (e == "offline" || e == "cycles" || e == "pathtrace")           SetEngineMode(RT_ENGINE_OFFLINE);
        else {
            reply("Unknown mirv_rt engine '" + tok[1] + "'. Expected: off|raster_gi|eevee|hybrid|full|offline|cycles");
            return false;
        }
        std::ostringstream oss;
        oss << "mirv_rt engine -> " << RtEngineModeName(EngineMode())
            << " (feat=0x" << std::hex << EffectiveFeatureMask() << std::dec << ")";
        reply(oss.str());
        return true;
    }

    if (cmd == "feat" || cmd == "feature") {
        if (tok.size() < 2) {
            const uint32_t fm = EffectiveFeatureMask();
            std::ostringstream oss;
            oss << "mirv_rt feat = 0x" << std::hex << fm << std::dec
                << " [sun=" << ((fm & RT_FEAT_DIRECT_SUN) ? 1 : 0)
                << " local=" << ((fm & RT_FEAT_LOCAL_LIGHTS) ? 1 : 0)
                << " rtgi=" << ((fm & RT_FEAT_RTGI) ? 1 : 0)
                << " refl=" << ((fm & RT_FEAT_REFLECTIONS) ? 1 : 0)
                << " glass=" << ((fm & RT_FEAT_GLASS) ? 1 : 0)
                << " vol=" << ((fm & RT_FEAT_VOLUMETRICS) ? 1 : 0)
                << " sky=" << ((fm & RT_FEAT_SKY_REPLACEMENT) ? 1 : 0)
                << " post=" << ((fm & RT_FEAT_RT_POSTPROCESS) ? 1 : 0) << "]";
            reply(oss.str());
            return true;
        }
        const std::string f = ToLowerAscii(tok[1]);
        if (f == "reset" || f == "default") {
            m_impl->userFeatOverrideMaskAtomic.store(0u, std::memory_order_release);
            m_impl->userFeatOverrideValsAtomic.store(0u, std::memory_order_release);
            const uint32_t defMask = RtDefaultFeatureMaskForEngine(EngineMode(), QualityPreset());
            SetFeatureMask(defMask, /*markUserOverride=*/false);
            std::ostringstream oss;
            oss << "mirv_rt feat -> reset (0x" << std::hex << EffectiveFeatureMask() << std::dec << ")";
            reply(oss.str());
            return true;
        }
        if (f.size() > 2u && f[0] == '0' && f[1] == 'x') {
            char* endPtr = nullptr;
            const unsigned long parsed = std::strtoul(f.c_str(), &endPtr, 16);
            if (!endPtr || *endPtr != '\0') {
                reply("Invalid hex feature mask '" + tok[1] + "'");
                return false;
            }
            SetFeatureMask(static_cast<uint32_t>(parsed) & RT_FEAT_FULL_MASK, /*markUserOverride=*/true);
            std::ostringstream oss;
            oss << "mirv_rt feat -> 0x" << std::hex << EffectiveFeatureMask() << std::dec;
            reply(oss.str());
            return true;
        }
        uint32_t bits = RT_FEAT_NONE;
        if      (f == "shadows" || f == "direct" || f == "direct_shadows") bits = RT_FEAT_DIRECT_SHADOWS;
        else if (f == "sun" || f == "direct_sun")                          bits = RT_FEAT_DIRECT_SUN;
        else if (f == "local_lights" || f == "local" || f == "lamps")      bits = RT_FEAT_LOCAL_LIGHTS;
        else if (f == "rtgi" || f == "gi")                                 bits = RT_FEAT_RTGI;
        else if (f == "reflections" || f == "refl")                        bits = RT_FEAT_REFLECTIONS;
        else if (f == "glass")                                             bits = RT_FEAT_GLASS;
        else if (f == "volumetrics" || f == "vol" || f == "fog")           bits = RT_FEAT_VOLUMETRICS;
        else if (f == "sky" || f == "sky_replacement")                     bits = RT_FEAT_SKY_REPLACEMENT;
        else if (f == "post" || f == "postprocess" || f == "tonemap")      bits = RT_FEAT_RT_POSTPROCESS;
        else {
            reply("Unknown mirv_rt feat '" + tok[1] + "'. Expected: shadows|sun|local_lights|rtgi|reflections|glass|volumetrics|sky|post|reset|0x..");
            return false;
        }
        bool enable = ((FeatureMask() & bits) != bits);
        if (tok.size() >= 3 && !parseBoolToken(tok[2], enable)) {
            reply("Usage: mirv_rt feat " + tok[1] + " <0|1|on|off>");
            return false;
        }
        SetFeatureEnabled(bits, enable);
        std::ostringstream oss;
        oss << "mirv_rt feat " << f << " -> " << (enable ? "on" : "off")
            << " (mask=0x" << std::hex << EffectiveFeatureMask() << std::dec << ")";
        reply(oss.str());
        return true;
    }

    if (cmd == "denoiser") {
        if (tok.size() < 2) {
            reply("mirv_rt denoiser = " + std::string(RtAiDenoiserModeName(m_impl->aiDenoiser.Mode())) +
                  " (" + m_impl->aiDenoiser.LiveStatusText() + ")");
            return true;
        }
        if (tok[1] == "download") {
            const bool started = RtStartDlssDownload();
            reply(std::string(started ? "Downloading" : "Already downloading") + " NVIDIA's denoiser (48 MB) from " +
                  kDlssdDownloadUrl + ". NVIDIA's license: " + kDlssdLicenseUrl);
            return true;
        }
        RtAiDenoiserMode nextMode = RtAiDenoiserMode::Auto;
        if (!ParseRtAiDenoiserMode(tok[1], nextMode)) {
            reply("Unknown mirv_rt denoiser '" + tok[1] + "'. Expected: auto|dlss_rr|fsr_rr|svgf_v2|download");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedDenoiserMode = nextMode;
        }
        m_impl->aiDenoiser.SetMode(nextMode);
        reply("mirv_rt denoiser -> " + std::string(RtAiDenoiserModeName(nextMode)) +
              " (active: " + m_impl->aiDenoiser.LiveStatusText() + ")");
        return true;
    }

    if (cmd == "denoiser_quality") {
        if (tok.size() < 2) {
            reply("mirv_rt denoiser_quality = " + std::string(RtAiDenoiserQualityName(m_impl->aiDenoiser.Quality())));
            return true;
        }
        RtAiDenoiserQuality nextQuality = RtAiDenoiserQuality::DlaaNative;
        if (!ParseRtAiDenoiserQuality(tok[1], nextQuality)) {
            reply("Unknown mirv_rt denoiser_quality '" + tok[1] + "'. Expected: dlaa|quality|balanced|performance|ultra_performance");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedDenoiserQuality = nextQuality;
        }
        m_impl->aiDenoiser.SetQuality(nextQuality);
        reply("mirv_rt denoiser_quality -> " + std::string(RtAiDenoiserQualityName(nextQuality)));
        return true;
    }

    if (cmd == "gi_spp") {
        if (tok.size() < 2) {
            const uint32_t curSpp = m_impl->effectiveGiSppAtomic.load(std::memory_order_acquire);
            const uint32_t ovr = m_impl->giSppOverrideAtomic.load(std::memory_order_acquire);
            reply("mirv_rt gi_spp = " + std::to_string(curSpp) + (ovr == 0u ? " (auto)" : " (manual)"));
            return true;
        }
        const std::string arg = ToLowerAscii(tok[1]);
        if (arg == "auto" || arg == "0" || arg == "default") {
            m_impl->giSppOverrideAtomic.store(0u, std::memory_order_release);
            const uint32_t eff = ComputeEffectiveGiSpp(EngineMode(), QualityPreset(), 0u);
            m_impl->effectiveGiSppAtomic.store(eff, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
                m_impl->pendingLightTuning = true;
            }
            reply("mirv_rt gi_spp -> auto (" + std::to_string(eff) + ")");
            return true;
        }
        float sppF = 2.0f;
        if (!ParseFloat(tok[1], sppF)) {
            reply("Usage: mirv_rt gi_spp <1..4|auto>");
            return false;
        }
        const uint32_t spp = static_cast<uint32_t>(std::clamp(std::lround(sppF), 1L, 4L));
        m_impl->giSppOverrideAtomic.store(spp, std::memory_order_release);
        m_impl->effectiveGiSppAtomic.store(spp, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->pendingLightTuning = true;
        }
        reply("mirv_rt gi_spp -> " + std::to_string(spp));
        return true;
    }

    if (cmd == "sharpness" || cmd == "cas") {
        float val = 0.20f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt sharpness <0..1>");
            return false;
        }
        val = std::clamp(val, 0.0f, 1.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.rcasSharpness = val;
            m_impl->pendingHdriSettings = true;
        }
        reply("mirv_rt sharpness -> " + std::to_string(val));
        return true;
    }

    if (cmd == "path") {
        static constexpr const char* kUsage = "Usage: mirv_rt path <shadows|gi|reflections|all> <0|1> (0 = ray traced, 1 = path traced)";
        const std::string what = tok.size() > 1 ? ToLowerAscii(tok[1]) : std::string();
        uint32_t bits = 0u;
        if      (what == "shadows")     bits = kRtPathShadows;
        else if (what == "gi")          bits = kRtPathGi;
        else if (what == "reflections") bits = kRtPathReflections;
        else if (what == "all")         bits = kRtPathShadows | kRtPathGi | kRtPathReflections;
        bool enable = false;
        if (bits == 0u || tok.size() < 3 || !parseBoolToken(tok[2], enable)) {
            reply(kUsage);
            return false;
        }
        if (enable) m_impl->pathMaskAtomic.fetch_or(bits, std::memory_order_acq_rel);
        else        m_impl->pathMaskAtomic.fetch_and(~bits, std::memory_order_acq_rel);
        reply("mirv_rt path " + what + " -> " + (enable ? "path traced" : "ray traced"));
        return true;
    }

    if (cmd == "denoiser_view") {
        static constexpr const char* kViews[] = {"off", "input", "gi", "refl", "lamp_spec"};
        const std::string want = tok.size() > 1 ? ToLowerAscii(tok[1]) : std::string();
        for (uint32_t i = 0u; i < static_cast<uint32_t>(std::size(kViews)); ++i) {
            if (want == kViews[i]) {
                m_impl->denoiserViewAtomic.store(i, std::memory_order_release);
                reply("mirv_rt denoiser_view -> " + want);
                return true;
            }
        }
        reply("Usage: mirv_rt denoiser_view <off|input|gi|refl|lamp_spec> (DLSS Ray Reconstruction only)");
        return false;
    }

    if (cmd == "denoiser_detail" || cmd == "detail") {
        float val = 0.55f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt denoiser_detail <0..1>");
            return false;
        }
        val = std::clamp(val, 0.0f, 1.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedDetailPreserve = val;
            m_impl->mirroredDetailPreserve = val;
            m_impl->pendingLightTuning = true;
        }
        reply("mirv_rt denoiser_detail -> " + std::to_string(val));
        return true;
    }

    if (cmd == "mode") {
        if (tok.size() < 2) {
            reply(std::string("mirv_rt mode = ") + RtPipelineModeName(m_impl->CurrentMode()));
            return true;
        }
        const std::string m = ToLowerAscii(tok[1]);
        if      (m == "off" || m == "0")     SetMode(RtPipelineMode::Off);
        else if (m == "debug_albedo")        SetMode(RtPipelineMode::DebugAlbedo);
        else if (m == "debug_normal")        SetMode(RtPipelineMode::DebugNormal);
        else if (m == "debug_mat")           SetMode(RtPipelineMode::DebugMat);
        else if (m == "gbuffer")             SetMode(RtPipelineMode::GBuffer);
        else if (m == "direct")              SetMode(RtPipelineMode::Direct);
        else if (m == "rtgi")                SetMode(RtPipelineMode::Rtgi);
        else if (m == "reflections")         SetMode(RtPipelineMode::Reflections);
        else if (m == "full" || m == "on")   SetMode(RtPipelineMode::Full);
        else {
            reply("Unknown mirv_rt mode '" + tok[1] + "'. Expected: off|debug_albedo|debug_normal|debug_mat|gbuffer|direct|rtgi|reflections|full");
            return false;
        }
        reply(std::string("mirv_rt mode -> ") + RtPipelineModeName(m_impl->CurrentMode()));
        return true;
    }

    if (cmd == "preset") {
        if (tok.size() < 2) {
            reply(std::string("mirv_rt preset = ") + RtQualityPresetName(QualityPreset()));
            return true;
        }
        const std::string p = ToLowerAscii(tok[1]);
        if      (p == "perf")     SetQualityPreset(RT_QUALITY_PERF);
        else if (p == "balanced") SetQualityPreset(RT_QUALITY_BALANCED);
        else if (p == "high")     SetQualityPreset(RT_QUALITY_HIGH);
        else if (p == "offline")  SetQualityPreset(RT_QUALITY_OFFLINE);
        else {
            reply("Unknown mirv_rt preset '" + tok[1] + "'. Expected: perf|balanced|high|offline");
            return false;
        }
        reply(std::string("mirv_rt preset -> ") + RtQualityPresetName(QualityPreset()));
        return true;
    }

    if (cmd == "hdri") {
        if (tok.size() < 2) {
            reply("Usage: mirv_rt hdri <golden|storm|overcast|path>");
            return false;
        }
        const std::string arg = ToLowerAscii(tok[1]);
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        RtHdriSettings& s = m_impl->queuedHdriSettings;
        m_impl->userEditedHdriSun = true;
        if (arg == "golden") {
            s.useProcedural = true;
            s.procSunAzimuthDeg = 42.0f;
            s.procSunElevationDeg = 16.0f;
            s.procSunIlluminance = 14.0f;
            s.procTurbidity = 1.35f;
            s.procOzoneScale = 1.15f;
            s.skyCloudAmount = 0.48f;
            s.skyStormDarkness = 0.0f;
            m_impl->pendingHdriSettings = true;
            m_impl->pendingHdriProcedural = true;
            m_impl->pendingHdriAsyncLoad = false;
            m_impl->activeHdriPreset = "golden";
            m_impl->activeHdriPath.clear();
            reply("mirv_rt hdri -> procedural golden-hour");
            return true;
        }
        if (arg == "storm") {
            s.useProcedural = true;
            s.procSunAzimuthDeg = 35.0f;
            s.procSunElevationDeg = 12.0f;
            s.procSunIlluminance = 11.0f;
            s.procTurbidity = 1.85f;
            s.procOzoneScale = 1.40f;
            s.skyCloudAmount = 0.80f;
            s.skyStormDarkness = 0.70f;
            m_impl->pendingHdriSettings = true;
            m_impl->pendingHdriProcedural = true;
            m_impl->pendingHdriAsyncLoad = false;
            m_impl->activeHdriPreset = "storm";
            m_impl->activeHdriPath.clear();
            reply("mirv_rt hdri -> procedural storm-gold break");
            return true;
        }
        if (arg == "overcast") {
            s.useProcedural = true;
            s.procSunElevationDeg = 38.0f;
            s.procSunIlluminance = 2.5f;
            s.procTurbidity = 2.60f;
            s.skyCloudAmount = 0.96f;
            s.skyStormDarkness = 0.45f;
            m_impl->pendingHdriSettings = true;
            m_impl->pendingHdriProcedural = true;
            m_impl->pendingHdriAsyncLoad = false;
            m_impl->activeHdriPreset = "overcast";
            m_impl->activeHdriPath.clear();
            reply("mirv_rt hdri -> procedural overcast");
            return true;
        }
        m_impl->pendingHdriAsyncPath = Utf8ToWide(tok[1]);
        m_impl->pendingHdriAsyncLoad = !m_impl->pendingHdriAsyncPath.empty();
        if (m_impl->pendingHdriAsyncLoad) {
            s.useProcedural = false;
            m_impl->activeHdriPreset = "custom";
            m_impl->activeHdriPath = tok[1];
        }
        m_impl->pendingHdriProcedural = false;
        reply(m_impl->pendingHdriAsyncLoad ? ("mirv_rt hdri -> queued async load: " + tok[1])
                                           : ("mirv_rt hdri failed to queue: " + tok[1]));
        return m_impl->pendingHdriAsyncLoad;
    }

    if (cmd == "sun") {
        // Any sun or sky edit stops the sun following the map; `auto` hands it back.
        if (tok.size() == 2 && ToLowerAscii(tok[1]) == "auto") {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->userEditedHdriSun = false;
            m_impl->mapDefaultSkySeeded = false;
            m_impl->pendingNativeSunSync = false;
            m_impl->queuedNativeSunAzimuthDeg = -1000.0f; // any live map sun differs, so it syncs again
            m_impl->queuedNativeSunElevationDeg = -1000.0f;
            reply("mirv_rt sun -> auto (follows the map's sun)");
            return true;
        }
        float yaw = 0.0f, pitch = 0.0f;
        if (tok.size() < 3 || !ParseFloat(tok[1], yaw) || !ParseFloat(tok[2], pitch)) {
            reply("Usage: mirv_rt sun <yaw_deg> <pitch_deg> | auto");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.procSunAzimuthDeg = yaw;
            m_impl->queuedHdriSettings.procSunElevationDeg = std::clamp(pitch, -89.0f, 89.0f);
            m_impl->pendingHdriSettings = true;
            m_impl->userEditedHdriSun = true;
        }
        reply("mirv_rt sun -> yaw=" + tok[1] + " pitch=" + tok[2]);
        return true;
    }

    if (cmd == "time" || cmd == "sun_path") {
        float val = 0.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply(cmd == "time" ? "Usage: mirv_rt time <0..24 hours>" : "Usage: mirv_rt sun_path <0..360 deg>");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            RtHdriSettings& s = m_impl->queuedHdriSettings;
            if (cmd == "time") RtSetTimeOfDay(s, val);
            else RtSetSunPath(s, val);
            // A picture sky has its sun baked in, so moving the sun returns to the computed sky.
            if (!s.useProcedural) {
                s.useProcedural = true;
                m_impl->pendingHdriProcedural = true;
                m_impl->pendingHdriAsyncLoad = false;
                m_impl->activeHdriPreset = "custom";
                m_impl->activeHdriPath.clear();
            }
            m_impl->pendingHdriSettings = true;
            m_impl->userEditedHdriSun = true;
        }
        reply("mirv_rt " + cmd + " -> " + tok[1]);
        return true;
    }

    if (cmd == "sun_power") {
        float val = 1.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt sun_power <0..8>");
            return false;
        }
        val = std::clamp(val, 0.0f, 8.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.sunIntensityScale = val;
            m_impl->pendingHdriSettings = true;
            m_impl->userEditedHdriSun = true;
        }
        reply("mirv_rt sun_power -> " + std::to_string(val));
        return true;
    }

    if (cmd == "sun_angle") {
        float val = 1.15f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt sun_angle <0..5>");
            return false;
        }
        val = std::clamp(val, 0.0f, 5.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            RtSetSunAngle(m_impl->queuedHdriSettings, val);
            m_impl->pendingHdriSettings = true;
            m_impl->userEditedHdriSun = true;
        }
        reply("mirv_rt sun_angle -> " + std::to_string(val));
        return true;
    }

    if (cmd == "sun_color") {
        float r = 1.0f, g = 1.0f, b = 1.0f;
        if (tok.size() < 4 || !ParseFloat(tok[1], r) || !ParseFloat(tok[2], g) || !ParseFloat(tok[3], b)) {
            reply("Usage: mirv_rt sun_color <r> <g> <b>");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.sunTintOverride = {
                std::clamp(r, 0.0f, 2.0f),
                std::clamp(g, 0.0f, 2.0f),
                std::clamp(b, 0.0f, 2.0f)
            };
            m_impl->pendingHdriSettings = true;
            m_impl->userEditedHdriSun = true;
        }
        reply("mirv_rt sun_color -> " + tok[1] + " " + tok[2] + " " + tok[3]);
        return true;
    }

    if (cmd == "sky_rot") {
        float deg = 0.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], deg)) {
            reply("Usage: mirv_rt sky_rot <deg>");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.yawDeg = deg;
            m_impl->pendingHdriSettings = true;
        }
        reply("mirv_rt sky_rot -> " + tok[1] + " deg (0 ms live rotation)");
        return true;
    }

    if (cmd == "sky_tilt") {
        float deg = 0.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], deg)) {
            reply("Usage: mirv_rt sky_tilt <-89..89>");
            return false;
        }
        deg = std::clamp(deg, -89.0f, 89.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.tiltPitchDeg = deg;
            m_impl->pendingHdriSettings = true;
        }
        reply("mirv_rt sky_tilt -> " + std::to_string(deg) + " deg");
        return true;
    }

    if (cmd == "sky_mirror") {
        bool mirrorVal = false;
        if (tok.size() < 2 || !parseBoolToken(tok[1], mirrorVal)) {
            reply("Usage: mirv_rt sky_mirror <0|1|on|off>");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.mirror = mirrorVal;
            m_impl->pendingHdriSettings = true;
        }
        reply(std::string("mirv_rt sky_mirror -> ") + (mirrorVal ? "on" : "off"));
        return true;
    }

    // Weather layer and night sky: one value each.
    if (const RtSkyKey* key = RtFindSkyKey(cmd)) {
        float val = 0.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply(std::string("Usage: mirv_rt ") + key->name + " <" + std::to_string(key->lo) + ".." +
                  std::to_string(key->hi) + ">");
            return false;
        }
        val = std::clamp(val, key->lo, key->hi);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.*(key->field) = val;
            m_impl->pendingHdriSettings = true;
            // Map seeding rewrites cloud cover and storm, so an edit to those stops it.
            if (key->seededByMap) m_impl->userEditedHdriSun = true;
        }
        reply(std::string("mirv_rt ") + key->name + " -> " + std::to_string(val));
        return true;
    }

    if (cmd == "sky_haze") {
        float val = 0.5f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt sky_haze <0..2>");
            return false;
        }
        val = std::clamp(val, 0.0f, 2.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            // Maps [0..2] slider (default 0.5) to Hillaire turbidity [1.10..4.90] (default 2.05) with exact round-trip.
            m_impl->queuedHdriSettings.procTurbidity = RtHazeToTurbidity(val);
            m_impl->pendingHdriSettings = true;
            m_impl->userEditedHdriSun = true;
        }
        reply("mirv_rt sky_haze -> " + std::to_string(val));
        return true;
    }

    if (cmd == "map_lights") {
        float val = 1.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt map_lights <0..8>");
            return false;
        }
        val = std::clamp(val, 0.0f, 8.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedMapLightPower = val;
            m_impl->mirroredMapLightPower = val;
            m_impl->pendingLightTuning = true;
        }
        reply("mirv_rt map_lights -> " + std::to_string(val));
        return true;
    }

    if (cmd == "fill_lights") {
        bool val = true;
        if (tok.size() < 2 || !parseBoolToken(tok[1], val)) {
            reply("Usage: mirv_rt fill_lights <0|1|on|off>");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedFillLights = val;
            m_impl->mirroredFillLights = val;
            m_impl->pendingLightTuning = true;
        }
        reply(std::string("mirv_rt fill_lights -> ") + (val ? "on" : "off"));
        return true;
    }

    if (cmd == "gi_bounce" || cmd == "gi_strength") {
        float val = 1.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt gi_bounce <0..4>");
            return false;
        }
        val = std::clamp(val, 0.0f, 4.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedGiBounce = val;
            m_impl->mirroredGiBounce = val;
            m_impl->pendingLightTuning = true;
        }
        reply("mirv_rt gi_bounce -> " + std::to_string(val));
        return true;
    }

    if (cmd == "gi_sky") {
        float val = 1.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt gi_sky <0..2>");
            return false;
        }
        val = std::clamp(val, 0.0f, 2.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedGiSky = val;
            m_impl->mirroredGiSky = val;
            m_impl->pendingLightTuning = true;
        }
        reply("mirv_rt gi_sky -> " + std::to_string(val));
        return true;
    }

    if (cmd == "player_fill") {
        float val = 1.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt player_fill <0..2>");
            return false;
        }
        val = std::clamp(val, 0.0f, 2.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedPlayerFill = val;
            m_impl->mirroredPlayerFill = val;
            m_impl->pendingLightTuning = true;
        }
        reply("mirv_rt player_fill -> " + std::to_string(val));
        return true;
    }

    if (cmd == "shadow_softness") {
        float val = 1.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt shadow_softness <0..4>");
            return false;
        }
        val = std::clamp(val, 0.0f, 4.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedShadowSoftness = val;
            m_impl->mirroredShadowSoftness = val;
            m_impl->pendingLightTuning = true;
        }
        reply("mirv_rt shadow_softness -> " + std::to_string(val));
        return true;
    }

    if (cmd == "lamp_angle") {
        float val = 1.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt lamp_angle <0..5>");
            return false;
        }
        val = std::clamp(val, 0.0f, 5.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedLampAngle = val;
            m_impl->mirroredLampAngle = val;
            m_impl->pendingLightTuning = true;
        }
        reply("mirv_rt lamp_angle -> " + std::to_string(val));
        return true;
    }

    if (cmd == "wetness" || cmd == "puddles" || cmd == "rain" || cmd == "fog" || cmd == "debris") {
        float val = 0.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], val)) {
            reply("Usage: mirv_rt " + cmd + " <0..1>");
            return false;
        }
        val = std::clamp(val, 0.0f, 1.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            if      (cmd == "wetness") { m_impl->queuedWetness = val; m_impl->pendingWetness = true; m_impl->mirroredWetness = val; }
            else if (cmd == "puddles") { m_impl->queuedPuddles = val; m_impl->pendingPuddles = true; m_impl->mirroredPuddles = val; }
            else if (cmd == "rain")    { m_impl->queuedRain    = val; m_impl->pendingRain    = true; m_impl->mirroredRain    = val; }
            else if (cmd == "fog")     { m_impl->queuedFog     = val; m_impl->pendingFog     = true; m_impl->mirroredFog     = val; }
            else if (cmd == "debris")  { m_impl->queuedDebris  = val; m_impl->pendingDebris  = true; m_impl->mirroredDebris  = val; }
        }
        if (cmd == "rain") {
            SyncEngineRainOverlayStrength(UseExistingEngineRain() ? val : 0.0f);
        }
        reply("mirv_rt " + cmd + " -> " + std::to_string(val));
        return true;
    }

    if (cmd == "rain_engine") {
        if (tok.size() < 2) {
            reply(std::string("mirv_rt rain_engine = ") + (UseExistingEngineRain() ? "engine" : "dxr"));
            return true;
        }
        const std::string re = ToLowerAscii(tok[1]);
        if (re == "engine" || re == "existing" || re == "1") {
            SetUseExistingEngineRain(true);
            float curRain = 0.0f;
            {
                std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
                curRain = m_impl->mirroredRain;
            }
            SyncEngineRainOverlayStrength(curRain);
            reply("mirv_rt rain_engine -> engine");
            return true;
        }
        if (re == "dxr" || re == "rt" || re == "0") {
            SetUseExistingEngineRain(false);
            SyncEngineRainOverlayStrength(0.0f);
            reply("mirv_rt rain_engine -> dxr");
            return true;
        }
        reply("Usage: mirv_rt rain_engine <engine|dxr>");
        return false;
    }

    if (cmd == "tonemap") {
        if (tok.size() < 2) {
            reply("Usage: mirv_rt tonemap <agx|agx_punchy|aces|neutral>");
            return false;
        }
        const std::string t = ToLowerAscii(tok[1]);
        uint32_t op = RT_TONEMAP_AGX_BASE;
        if      (t == "agx")        op = RT_TONEMAP_AGX_BASE;
        else if (t == "agx_punchy") op = RT_TONEMAP_AGX_PUNCHY;
        else if (t == "aces")       op = RT_TONEMAP_ACES;
        else if (t == "neutral")    op = RT_TONEMAP_PBR_NEUTRAL;
        else {
            reply("Unknown tonemap '" + tok[1] + "'. Expected: agx|agx_punchy|aces|neutral");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.tonemapOperator = op;
            m_impl->pendingHdriSettings = true;
        }
        reply("mirv_rt tonemap -> " + t);
        return true;
    }

    if (cmd == "exposure") {
        if (tok.size() < 2) {
            reply("Usage: mirv_rt exposure <ev|auto>");
            return false;
        }
        if (ToLowerAscii(tok[1]) == "auto") {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.autoExposure = true;
            m_impl->pendingHdriSettings = true;
            reply("mirv_rt exposure -> auto");
            return true;
        }
        float ev = 0.0f;
        if (!ParseFloat(tok[1], ev)) {
            reply("Invalid exposure value '" + tok[1] + "'. Expected float EV or 'auto'");
            return false;
        }
        const float clampedEv = std::clamp(ev, -12.0f, 12.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.autoExposure = false;
            m_impl->queuedHdriSettings.exposureCompensationEv = clampedEv;
            m_impl->pendingHdriSettings = true;
        }
        reply("mirv_rt exposure -> manual EV " + std::to_string(clampedEv));
        return true;
    }

    if (cmd == "exposure_bias") {
        float ev = 0.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], ev)) {
            reply("Usage: mirv_rt exposure_bias <ev>");
            return false;
        }
        const float clampedEv = std::clamp(ev, -12.0f, 12.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->queuedHdriSettings.exposureCompensationEv = clampedEv;
            m_impl->pendingHdriSettings = true;
        }
        reply("mirv_rt exposure_bias -> " + std::to_string(clampedEv));
        return true;
    }

    if (cmd == "offline_spp") {
        float sppF = 32.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], sppF)) {
            reply("Usage: mirv_rt offline_spp <1..64>");
            return false;
        }
        const uint32_t spp = static_cast<uint32_t>(std::clamp(std::lround(sppF), 1L, 64L));
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->offlinePlan.sppPerActiveSubFrame = spp;
        }
        reply("mirv_rt offline_spp -> " + std::to_string(spp));
        return true;
    }

    if (cmd == "shutter_subframes") {
        float subF = 1.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], subF)) {
            reply("Usage: mirv_rt shutter_subframes <1|8|16>");
            return false;
        }
        const uint32_t kSub = static_cast<uint32_t>(std::clamp(std::lround(subF), 1L, 16L));
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->offlinePlan.subFramesPerOutput = kSub;
        }
        reply("mirv_rt shutter_subframes -> " + std::to_string(kSub));
        return true;
    }

    if (cmd == "shutter_angle") {
        float deg = 180.0f;
        if (tok.size() < 2 || !ParseFloat(tok[1], deg)) {
            reply("Usage: mirv_rt shutter_angle <0..360>");
            return false;
        }
        const float clamped = std::clamp(deg, 0.0f, 360.0f);
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->offlinePlan.shutterAngleDeg = clamped;
        }
        reply("mirv_rt shutter_angle -> " + std::to_string(clamped));
        return true;
    }

    if (cmd == "shutter_kernel") {
        if (tok.size() < 2) {
            reply("Usage: mirv_rt shutter_kernel <box|tent|trapezoid>");
            return false;
        }
        const std::string k = ToLowerAscii(tok[1]);
        RtShutterKernel kernel = RtShutterKernel::Tent;
        if      (k == "box")       kernel = RtShutterKernel::Box;
        else if (k == "tent")      kernel = RtShutterKernel::Tent;
        else if (k == "trapezoid") kernel = RtShutterKernel::Trapezoid;
        else {
            reply("Unknown shutter_kernel '" + tok[1] + "'. Expected: box|tent|trapezoid");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->offlinePlan.kernel = kernel;
        }
        reply("mirv_rt shutter_kernel -> " + k);
        return true;
    }

    if (cmd == "progressive") {
        if (tok.size() < 2) {
            reply(std::string("mirv_rt progressive = ") + (ProgressiveEnabled() ? "on" : "off"));
            return true;
        }
        const std::string p = ToLowerAscii(tok[1]);
        if (p == "on" || p == "1" || p == "true") {
            SetProgressiveEnabled(true);
            reply("mirv_rt progressive -> on");
            return true;
        }
        if (p == "off" || p == "0" || p == "false") {
            SetProgressiveEnabled(false);
            reply("mirv_rt progressive -> off");
            return true;
        }
        reply("Usage: mirv_rt progressive <on|off>");
        return false;
    }

    if (cmd == "reload_shaders") {
        // Queue shader hot-reload onto the D3D11 render thread (executed at top of next OnBeginFrame)
        // so console/netcon calls never race with in-flight DX12 command lists.
        const std::wstring wdir = (tok.size() >= 2) ? Utf8ToWide(tok[1]) : std::wstring{};
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->pendingShaderReloadDir = wdir;
            m_impl->pendingShaderReload = true;
        }
        reply("mirv_rt reload_shaders: queued for next render frame");
        return true;
    }

    reply("Unknown mirv_rt subcommand '" + tok[0] + "'. Run `mirv_rt status` or `mirv_rt` for help.");
    return false;
}

// ============================================================================
// State, Engine Mode, Feature Flags, Telemetry & Accessors
// ============================================================================
void RtLightingPipeline::SetWallClockDt(float dtSec) {
    const float clamped = (std::isfinite(dtSec) && dtSec > 0.0f) ? (std::min)(dtSec, 0.25f) : 0.0f;
    m_impl->wallClockDtAtomic.store(clamped, std::memory_order_release);
}

void RtLightingPipeline::SetEngineMode(uint32_t engineMode) {
    const uint32_t eng = (engineMode <= RT_ENGINE_OFFLINE) ? engineMode : RT_ENGINE_FULL;
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        m_impl->hasSavedBeforeDebug = false;
    }
    m_impl->userFeatOverrideMaskAtomic.store(0u, std::memory_order_release);
    m_impl->userFeatOverrideValsAtomic.store(0u, std::memory_order_release);

    if (eng == RT_ENGINE_OFF) {
        m_impl->engineModeAtomic.store(RT_ENGINE_OFF, std::memory_order_release);
        m_impl->featureMaskAtomic.store(RT_FEAT_NONE, std::memory_order_release);
        m_impl->modeAtomic.store(static_cast<uint32_t>(RtPipelineMode::Off), std::memory_order_release);
        return;
    }

    uint32_t preset = QualityPreset();
    if (eng == RT_ENGINE_OFFLINE) {
        preset = RT_QUALITY_OFFLINE;
    } else if (preset == RT_QUALITY_OFFLINE) {
        preset = RT_QUALITY_BALANCED;
    }
    m_impl->qualityPresetAtomic.store(preset, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        m_impl->pendingPreset = preset;
        m_impl->pendingPresetDirty = true;
    }
    const uint32_t defMask = RtDefaultFeatureMaskForEngine(eng, preset);
    m_impl->engineModeAtomic.store(eng, std::memory_order_release);
    m_impl->featureMaskAtomic.store(defMask, std::memory_order_release);
    m_impl->effectiveGiSppAtomic.store(
        ComputeEffectiveGiSpp(eng, preset, m_impl->giSppOverrideAtomic.load(std::memory_order_acquire)),
        std::memory_order_release);
    m_impl->modeAtomic.store(static_cast<uint32_t>(RtPipelineMode::Full), std::memory_order_release);
}

uint32_t RtLightingPipeline::EngineMode() const {
    return m_impl->CurrentEngineMode();
}

void RtLightingPipeline::SetFeatureMask(uint32_t featureMask, bool markUserOverride) {
    const uint32_t masked = featureMask & RT_FEAT_FULL_MASK;
    m_impl->featureMaskAtomic.store(masked, std::memory_order_release);
    if (markUserOverride) {
        m_impl->userFeatOverrideMaskAtomic.store(RT_FEAT_FULL_MASK, std::memory_order_release);
        m_impl->userFeatOverrideValsAtomic.store(masked, std::memory_order_release);
        const uint32_t curEng = m_impl->CurrentEngineMode();
        if (curEng == RT_ENGINE_RASTER_GI || curEng == RT_ENGINE_FULL || curEng == RT_ENGINE_OFFLINE ||
            (curEng == RT_ENGINE_OFF && masked != RT_FEAT_NONE)) {
            m_impl->engineModeAtomic.store(RT_ENGINE_HYBRID, std::memory_order_release);
            if (curEng == RT_ENGINE_OFF) {
                m_impl->modeAtomic.store(static_cast<uint32_t>(RtPipelineMode::Full), std::memory_order_release);
            }
            uint32_t preset = QualityPreset();
            if (curEng == RT_ENGINE_OFFLINE && preset == RT_QUALITY_OFFLINE) {
                preset = RT_QUALITY_BALANCED;
                m_impl->qualityPresetAtomic.store(preset, std::memory_order_release);
            }
            if (curEng == RT_ENGINE_RASTER_GI || curEng == RT_ENGINE_OFFLINE || curEng == RT_ENGINE_OFF) {
                std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
                m_impl->pendingPreset = preset;
                m_impl->pendingPresetDirty = true;
            }
        }
    }
}

void RtLightingPipeline::SetFeatureEnabled(uint32_t featureBit, bool enabled) {
    const uint32_t bits = featureBit & RT_FEAT_FULL_MASK;
    if (bits == 0u) return;
    uint32_t cur = m_impl->featureMaskAtomic.load(std::memory_order_acquire);
    uint32_t next = enabled ? (cur | bits) : (cur & ~bits);
    while (!m_impl->featureMaskAtomic.compare_exchange_weak(
        cur, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
        next = enabled ? (cur | bits) : (cur & ~bits);
    }
    m_impl->userFeatOverrideMaskAtomic.fetch_or(bits, std::memory_order_acq_rel);
    if (enabled) {
        m_impl->userFeatOverrideValsAtomic.fetch_or(bits, std::memory_order_acq_rel);
    } else {
        m_impl->userFeatOverrideValsAtomic.fetch_and(~bits, std::memory_order_acq_rel);
    }
    // Auto-transition Eevee/Full/Offline (or Off when enabling) -> Hybrid RT (#327 §1.3, #371)
    const uint32_t curEng = m_impl->CurrentEngineMode();
    if (curEng == RT_ENGINE_RASTER_GI || curEng == RT_ENGINE_FULL || curEng == RT_ENGINE_OFFLINE ||
        (curEng == RT_ENGINE_OFF && enabled)) {
        m_impl->engineModeAtomic.store(RT_ENGINE_HYBRID, std::memory_order_release);
        if (curEng == RT_ENGINE_OFF) {
            m_impl->modeAtomic.store(static_cast<uint32_t>(RtPipelineMode::Full), std::memory_order_release);
        }
        uint32_t preset = QualityPreset();
        if (curEng == RT_ENGINE_OFFLINE && preset == RT_QUALITY_OFFLINE) {
            preset = RT_QUALITY_BALANCED;
            m_impl->qualityPresetAtomic.store(preset, std::memory_order_release);
        }
        if (curEng == RT_ENGINE_RASTER_GI || curEng == RT_ENGINE_OFFLINE || curEng == RT_ENGINE_OFF) {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->pendingPreset = preset;
            m_impl->pendingPresetDirty = true;
        }
    }
}

uint32_t RtLightingPipeline::FeatureMask() const {
    return m_impl->CurrentFeatureMask();
}

uint32_t RtLightingPipeline::EffectiveFeatureMask() const {
    return m_impl->ResolveEffectiveFeatureMask(m_impl->CurrentMode(), m_impl->CurrentFeatureMask());
}

bool RtLightingPipeline::ReplacesNativeTonemap() const {
    const RtPipelineMode curMode = m_impl->RunningMode();
    if (curMode == RtPipelineMode::Off) return false;
    if (Impl::IsDebugMode(curMode)) return true;
    const uint32_t eff = m_impl->ResolveEffectiveFeatureMask(curMode, m_impl->CurrentFeatureMask());
    const bool exrNeeded = RenderHdrCapture_SequenceActive() || RenderHdrCapture_HasPendingGrab();
    return !m_impl->IsEeveePathA(curMode, eff, exrNeeded);
}

bool RtLightingPipeline::EeveeInjectRanThisFrame() const {
    return m_impl->eeveeInjectRanThisFrame;
}

bool RtLightingPipeline::OwnsHeightFog() const noexcept {
    const RtPipelineMode curMode = m_impl->RunningMode();
    if (curMode != RtPipelineMode::Full) return false;
    const uint32_t eff = m_impl->ResolveEffectiveFeatureMask(curMode, m_impl->CurrentFeatureMask());
    if ((eff & RT_FEAT_VOLUMETRICS) == 0u) return false;
    const bool exrNeeded = RenderHdrCapture_SequenceActive() || RenderHdrCapture_HasPendingGrab();
    return !m_impl->IsEeveePathA(curMode, eff, exrNeeded);
}

void RtLightingPipeline::SetMode(RtPipelineMode mode) {
    // 2-way synchronized with EngineMode & FeatureMask (#329 #4, #365 #2):
    //   - Off -> turns engine & features off cleanly.
    //   - Debug/stage mode -> snapshots active engine & featureMask once so returning to Full
    //     preserves custom Hybrid / Eevee / Full toggles & userFeatOverrideMask 100% intact.
    //   - Full -> restores saved pre-debug state if exiting a debug stage, or activates Full RT
    //     when called from Off (legacy `mirv_rt mode full` / `on` compatibility).
    const RtPipelineMode prevMode = m_impl->CurrentMode();
    const uint32_t prevEngine = m_impl->CurrentEngineMode();
    const uint32_t prevFeat = m_impl->CurrentFeatureMask();

    if (mode == RtPipelineMode::Off) {
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            m_impl->hasSavedBeforeDebug = false;
        }
        m_impl->engineModeAtomic.store(RT_ENGINE_OFF, std::memory_order_release);
        m_impl->featureMaskAtomic.store(RT_FEAT_NONE, std::memory_order_release);
        m_impl->modeAtomic.store(static_cast<uint32_t>(RtPipelineMode::Off), std::memory_order_release);
        return;
    }

    if (mode == RtPipelineMode::Full) {
        uint32_t restoreEng = prevEngine;
        uint32_t restoreFeat = prevFeat;
        bool restored = false;
        {
            std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
            if (m_impl->hasSavedBeforeDebug) {
                restoreEng = m_impl->savedEngineBeforeDebug;
                restoreFeat = m_impl->savedFeatBeforeDebug;
                m_impl->hasSavedBeforeDebug = false;
                restored = true;
            }
        }
        if (restored) {
            m_impl->engineModeAtomic.store(restoreEng, std::memory_order_release);
            m_impl->featureMaskAtomic.store(restoreFeat, std::memory_order_release);
        } else if (prevEngine == RT_ENGINE_OFF) {
            const uint32_t preset = QualityPreset();
            const uint32_t targetEng = (preset == RT_QUALITY_OFFLINE) ? RT_ENGINE_OFFLINE : RT_ENGINE_FULL;
            const uint32_t defMask = RtDefaultFeatureMaskForEngine(targetEng, preset);
            m_impl->engineModeAtomic.store(targetEng, std::memory_order_release);
            m_impl->featureMaskAtomic.store(defMask, std::memory_order_release);
        }
        m_impl->modeAtomic.store(static_cast<uint32_t>(RtPipelineMode::Full), std::memory_order_release);
        return;
    }

    // Entering a debug / partial stage (DebugAlbedo, DebugNormal, DebugMat, GBuffer, Direct, Rtgi, Reflections)
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        if (!m_impl->hasSavedBeforeDebug) {
            if (prevMode == RtPipelineMode::Full && prevEngine != RT_ENGINE_OFF) {
                m_impl->savedEngineBeforeDebug = prevEngine;
                m_impl->savedFeatBeforeDebug = prevFeat;
            } else {
                const uint32_t preset = QualityPreset();
                m_impl->savedEngineBeforeDebug = (preset == RT_QUALITY_OFFLINE) ? RT_ENGINE_OFFLINE : RT_ENGINE_FULL;
                m_impl->savedFeatBeforeDebug = RtDefaultFeatureMaskForEngine(m_impl->savedEngineBeforeDebug, preset);
            }
            m_impl->hasSavedBeforeDebug = true;
        }
    }
    if (prevEngine == RT_ENGINE_OFF) {
        const uint32_t preset = QualityPreset();
        const uint32_t eng = (preset == RT_QUALITY_OFFLINE) ? RT_ENGINE_OFFLINE : RT_ENGINE_FULL;
        m_impl->engineModeAtomic.store(eng, std::memory_order_release);
        m_impl->featureMaskAtomic.store(RtDefaultFeatureMaskForEngine(eng, preset), std::memory_order_release);
    }
    m_impl->modeAtomic.store(static_cast<uint32_t>(mode), std::memory_order_release);
}

RtPipelineMode RtLightingPipeline::Mode() const {
    return m_impl->CurrentMode();
}

void RtLightingPipeline::SetQualityPreset(uint32_t preset) {
    const uint32_t clamped = std::clamp(preset, uint32_t(RT_QUALITY_PERF), uint32_t(RT_QUALITY_OFFLINE));
    m_impl->qualityPresetAtomic.store(clamped, std::memory_order_release);

    const uint32_t curEng = m_impl->CurrentEngineMode();
    const uint32_t ovrMask = m_impl->userFeatOverrideMaskAtomic.load(std::memory_order_acquire);
    const uint32_t ovrVals = m_impl->userFeatOverrideValsAtomic.load(std::memory_order_acquire);
    if (curEng != RT_ENGINE_OFF) {
        if (clamped == RT_QUALITY_OFFLINE) {
            m_impl->engineModeAtomic.store(RT_ENGINE_OFFLINE, std::memory_order_release);
            m_impl->featureMaskAtomic.store(RT_FEAT_FULL_MASK, std::memory_order_release);
        } else if (curEng == RT_ENGINE_OFFLINE) {
            m_impl->engineModeAtomic.store(RT_ENGINE_FULL, std::memory_order_release);
            const uint32_t baseMask = RtDefaultFeatureMaskForEngine(RT_ENGINE_FULL, clamped);
            m_impl->featureMaskAtomic.store((baseMask & ~ovrMask) | (ovrVals & ovrMask), std::memory_order_release);
        } else if (curEng == RT_ENGINE_FULL) {
            const uint32_t baseMask = RtDefaultFeatureMaskForEngine(RT_ENGINE_FULL, clamped);
            m_impl->featureMaskAtomic.store((baseMask & ~ovrMask) | (ovrVals & ovrMask), std::memory_order_release);
        }
    }

    m_impl->effectiveGiSppAtomic.store(
        ComputeEffectiveGiSpp(m_impl->CurrentEngineMode(), clamped, m_impl->giSppOverrideAtomic.load(std::memory_order_acquire)),
        std::memory_order_release);

    std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
    m_impl->pendingPreset = clamped;
    m_impl->pendingPresetDirty = true;
}

uint32_t RtLightingPipeline::QualityPreset() const {
    return m_impl->qualityPresetAtomic.load(std::memory_order_acquire);
}

bool RtLightingPipeline::IsActive() const {
    return m_impl->RunningMode() != RtPipelineMode::Off;
}

bool RtLightingPipeline::IsInitialized() const {
    return m_impl->initialized.load(std::memory_order_acquire);
}

uint32_t RtLightingPipeline::ReadyModuleMask() const {
    return m_impl->ReadyModules();
}

ID3D11ShaderResourceView* RtLightingPipeline::SmokeDirectAtlasD3D11Srv() const {
    return (m_impl->ReadyModules() & kRtModVolumetrics) ? m_impl->volumetrics.SmokeDirectAtlasD3D11Srv() : nullptr;
}

ID3D11ShaderResourceView* RtLightingPipeline::AirAmbientSharedD3D11Srv() const {
    return (m_impl->ReadyModules() & kRtModGlobalIllum) ? m_impl->globalIllum.AirAmbientSharedD3D11Srv() : nullptr;
}

ID3D11ShaderResourceView* RtLightingPipeline::DebugViewD3D11Srv() const {
    return (m_impl->ReadyModules() & kRtModRayScene) ? m_impl->rayScene.DebugViewD3D11Srv() : nullptr;
}

std::string RtLightingPipeline::StatusSummary() const {
    const double mib = 1024.0 * 1024.0;
    const RtPipelineMode curMode = m_impl->CurrentMode();
    const bool isOff = (m_impl->RunningMode() == RtPipelineMode::Off);
    const uint32_t mods = m_impl->ReadyModules();
    const RtRaySceneStats& rs = m_impl->rayScene.Stats();
    const RtGBufferStats gb = m_impl->gbuffer.GetStats();
    const uint64_t aiVram = m_impl->aiDenoiser.AllocatedVramBytes();
    const uint64_t totalVram =
        rs.blasCompactedBytes + rs.textureVramBytes +
        m_impl->directLight.AllocatedVramBytes() +
        m_impl->globalIllum.VramStats().TotalBytes() +
        m_impl->volumetrics.GetVramStats().totalBytes +
        m_impl->denoiser.GetStats().vramBytesRealtime +
        aiVram;
    const std::string errStr = m_impl->GetLastError();
    const uint32_t effFeat = EffectiveFeatureMask();
    const RtGpuProfileSnapshot gpuSnap = isOff ? RtGpuProfileSnapshot{} : m_impl->dxr.Profiler().Snapshot();
    const std::string gpuBreakdown = isOff
        ? std::string("gpuMs=0.00 [gbuf=0.00 mat=0.00 sun=0.00 di=0.00 gi=0.00 refl=0.00 den=0.00 vol=0.00 glass=0.00 rain=0.00 sky=0.00 post=0.00]")
        : m_impl->dxr.Profiler().FormatStatusBreakdown();
    const double frameMsOut = isOff ? 0.0 : m_impl->lastFrameMs;

    const bool eeveeRanOut = isOff ? false : m_impl->lastEeveeInjectRanAtomic.load(std::memory_order_acquire);
    const uint32_t eeveeSlotOut = m_impl->lastEeveeInjectSlotAtomic.load(std::memory_order_acquire);
    const uint32_t eeveeDiagOut = isOff ? 0u : m_impl->lastEeveeInjectDiagAtomic.load(std::memory_order_acquire);

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2)
        << "mirv_rt status:\n"
        << "  mode=" << RtPipelineModeName(curMode)
        << " engine=" << RtEngineModeName(EngineMode())
        << " feat=0x" << std::hex << effFeat << std::dec
        << " preset=" << RtQualityPresetName(QualityPreset())
        << " gi_spp=" << m_impl->effectiveGiSppAtomic.load(std::memory_order_acquire)
        << " path=" << m_impl->pathMaskAtomic.load(std::memory_order_acquire)
        << " cyclesPreview=" << (m_impl->cyclesPreviewActive.load(std::memory_order_acquire) ? "yes" : "no")
        << " init=" << (m_impl->initialized.load(std::memory_order_acquire) ? "yes" : "no")
        << " res=" << m_impl->widthAtomic.load(std::memory_order_acquire)
        << "x" << m_impl->heightAtomic.load(std::memory_order_acquire)
        << " frameMs=" << frameMsOut
        << " cpuMs=" << frameMsOut
        << " gpuMs=" << gpuSnap.totalGpuMs << "\n"
        << (isOff && curMode != RtPipelineMode::Off ? "  standing down: no map is loaded\n" : "")
        << "  " << gpuBreakdown << "\n"
        << "  " << m_impl->aiDenoiser.StatusSummary()
        << " eeveeInject=" << (eeveeRanOut ? 1 : 0)
        << " (slot=t" << eeveeSlotOut;
    if (eeveeDiagOut != 0u) {
        oss << " diag=" << eeveeDiagOut;
    }
    oss << ")\n"
        << "  modules=0x" << std::hex << mods << std::dec
        << " [dxr=" << ((mods & kRtModDxrContext) ? 1 : 0)
        << " ray=" << ((mods & kRtModRayScene) ? 1 : 0)
        << " gbuf=" << ((mods & kRtModGBuffer) ? 1 : 0)
        << " hdri=" << ((mods & kRtModHdriSky) ? 1 : 0)
        << " blit=" << ((mods & kRtModDisplayBlit) ? 1 : 0)
        << " mat=" << ((mods & kRtModMaterialOverride) ? 1 : 0)
        << " dir=" << ((mods & kRtModDirectLight) ? 1 : 0)
        << " actor=" << ((mods & kRtModActorSkin) ? 1 : 0)
        << " den=" << ((mods & kRtModDenoiser) ? 1 : 0)
        << " ai=" << ((mods & kRtModAiDenoiser) ? 1 : 0)
        << " gi=" << ((mods & kRtModGlobalIllum) ? 1 : 0)
        << " refl=" << ((mods & kRtModReflections) ? 1 : 0)
        << " vol=" << ((mods & kRtModVolumetrics) ? 1 : 0) << "]\n"
        << "  vram=" << (double(totalVram) / mib) << " MiB"
        << " (blas=" << (double(rs.blasCompactedBytes) / mib)
        << " tex=" << (double(rs.textureVramBytes) / mib)
        << " dir=" << (double(m_impl->directLight.AllocatedVramBytes()) / mib)
        << " gi=" << (double(m_impl->globalIllum.VramStats().TotalBytes()) / mib)
        << " vol=" << (double(m_impl->volumetrics.GetVramStats().totalBytes) / mib)
        << " ai=" << (double(aiVram) / mib) << ")\n"
        << "  mvmcast8: scene=" << (m_impl->rayScene.HasScene() ? "loaded" : "none")
        << " opaqueTris=" << rs.staticOpaqueTris
        << " cutoutTris=" << rs.staticCutoutTris
        << " animFoliageTris=" << rs.animFoliageTris
        << " glassTris=" << (rs.stainedGlassTris + rs.clearGlassWaterTris)
        << " mats=" << rs.materialCount
        << " texs=" << rs.uploadedTextureCount << "\n"
        << "  gbuffer: coverage=" << gb.CoveragePct() << "% (native=" << gb.nativePatchedDraws
        << " fallback=" << gb.fallbackDraws << ")"
        << " shaders(held=" << m_impl->startupPsReplayed.load(std::memory_order_relaxed)
        << " ready=" << gb.derivedCount << " queued=" << gb.pendingQueue
        << " failed=" << gb.deriveFailed << " lowmem=" << gb.lowMemoryRetries << ")"
        << " lights=" << m_impl->directLight.ActiveLightCount()
        << " reflRan=" << (m_impl->reflRanAtomic.load(std::memory_order_acquire) ? 1 : 0)
        << " refl=" << m_impl->reflWidthAtomic.load(std::memory_order_acquire)
        << "x" << m_impl->reflHeightAtomic.load(std::memory_order_acquire);
    if (!errStr.empty()) {
        oss << "\n  lastError=" << errStr;
    }
    return oss.str();
}

std::string RtLightingPipeline::LastError() const {
    return m_impl->GetLastError();
}

RtDxrContext* RtLightingPipeline::GetDxrContext() { return &m_impl->dxr; }
RtRayScene*   RtLightingPipeline::GetRayScene()   { return &m_impl->rayScene; }
RtGBuffer*    RtLightingPipeline::GetGBuffer()    { return &m_impl->gbuffer; }
RtHdriSky*    RtLightingPipeline::GetHdriSky()    { return &m_impl->hdriSky; }

void RtLightingPipeline::AuthoredLook(RtHdriSettings& sky, RtLightTuning& light) const {
    std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
    sky = m_impl->queuedHdriSettings;
    light = {m_impl->queuedMapLightPower, m_impl->queuedPlayerFill, m_impl->queuedGiBounce,
             m_impl->queuedGiSky, m_impl->queuedLampAngle, m_impl->queuedShadowSoftness};
}

bool RtLightingPipeline::ActiveSunAngles(float& elevationDeg, float& azimuthDeg) const {
    if (!IsActive() || !m_impl->liveSunValid.load(std::memory_order_acquire)) return false;
    elevationDeg = m_impl->liveSunElevationDeg.load(std::memory_order_relaxed);
    azimuthDeg = m_impl->liveSunAzimuthDeg.load(std::memory_order_relaxed);
    return true;
}

void RtLightingPipeline::AppendStateJson(std::ostringstream& o) const {
    RtHdriSettings hs{};
    RtOfflineShutterPlan offPlan{};
    std::string hdriPreset;
    std::string hdriPath;
    float wetness = 0.0f, puddles = 0.0f, rain = 0.0f, fog = 0.0f, debris = 0.0f;
    float mapLightPower = 1.0f, giBounce = 1.0f, giSky = 1.0f, playerFill = 1.0f;
    float shadowSoftness = 1.0f, lampAngle = 1.0f, detailPreserve = 0.55f;
    bool fillLights = true;
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        hs             = m_impl->queuedHdriSettings;
        offPlan        = m_impl->offlinePlan;
        hdriPreset     = m_impl->activeHdriPreset;
        hdriPath       = m_impl->activeHdriPath;
        wetness        = m_impl->mirroredWetness;
        puddles        = m_impl->mirroredPuddles;
        rain           = m_impl->mirroredRain;
        fog            = m_impl->mirroredFog;
        debris         = m_impl->mirroredDebris;
        mapLightPower  = m_impl->mirroredMapLightPower;
        fillLights     = m_impl->mirroredFillLights;
        giBounce       = m_impl->mirroredGiBounce;
        giSky          = m_impl->mirroredGiSky;
        playerFill     = m_impl->mirroredPlayerFill;
        shadowSoftness = m_impl->mirroredShadowSoftness;
        lampAngle      = m_impl->mirroredLampAngle;
        detailPreserve = m_impl->mirroredDetailPreserve;
    }
    const RtPipelineMode curMode = m_impl->CurrentMode();
    const bool isOff = (curMode == RtPipelineMode::Off);
    const uint32_t effFeat = EffectiveFeatureMask();
    const double frameMs   = isOff ? 0.0 : m_impl->lastFrameMsAtomic.load(std::memory_order_acquire);
    const RtGpuProfileSnapshot gpuSnap = isOff ? RtGpuProfileSnapshot{} : m_impl->dxr.Profiler().Snapshot();
    const std::string passMsJson = isOff
        ? std::string("{\"gbufSkinTlas\":0.00,\"matOverride\":0.00,\"directSun\":0.00,\"directLocal\":0.00,\"giSharcAir\":0.00,\"giRestir\":0.00,\"reflPre\":0.00,\"denoiser\":0.00,\"reflPostSky\":0.00,\"froxels\":0.00,\"glass\":0.00,\"rainDebris\":0.00,\"postProcess\":0.00,\"sky\":0.00,\"totalGpuMs\":0.00}")
        : m_impl->dxr.Profiler().FormatPassMsJson();
    const double vramMiB   = double(m_impl->lastVramBytesAtomic.load(std::memory_order_acquire)) / (1024.0 * 1024.0);
    const uint32_t mods    = m_impl->ReadyModules();
    const bool isInit      = m_impl->initialized.load(std::memory_order_acquire);
    const bool engRain     = m_impl->useExistingEngineRainAtomic.load(std::memory_order_acquire);
    const bool progOn      = m_impl->progressiveEnabledAtomic.load(std::memory_order_acquire);
    const uint32_t giSpp   = m_impl->effectiveGiSppAtomic.load(std::memory_order_acquire);
    const float skyHaze    = RtTurbidityToHaze(hs.procTurbidity);
    const float sunAngle   = (hs.sunAngleOverrideDeg > 0.001f) ? hs.sunAngleOverrideDeg : hs.procSunAngularDiamDeg;
    RtHdriSettings day = hs; // the time and path the sun stands at, however it got there
    RtFollowSun(day);

    o << std::fixed << std::setprecision(3)
      << ",\"rtMode\":\"" << RtPipelineModeName(curMode) << "\""
      << ",\"rtEngine\":\"" << RtEngineModeName(EngineMode()) << "\""
      << ",\"rtFeatureMask\":" << effFeat
      << ",\"rtFeatShadows\":" << (((effFeat & RT_FEAT_DIRECT_SHADOWS) == RT_FEAT_DIRECT_SHADOWS) ? "true" : "false")
      << ",\"rtFeatSun\":" << (((effFeat & RT_FEAT_DIRECT_SUN) != 0u) ? "true" : "false")
      << ",\"rtFeatLocalLights\":" << (((effFeat & RT_FEAT_LOCAL_LIGHTS) != 0u) ? "true" : "false")
      << ",\"rtFeatGi\":" << (((effFeat & RT_FEAT_RTGI) != 0u) ? "true" : "false")
      << ",\"rtFeatReflections\":" << (((effFeat & RT_FEAT_REFLECTIONS) != 0u) ? "true" : "false")
      << ",\"rtFeatGlass\":" << (((effFeat & RT_FEAT_GLASS) != 0u) ? "true" : "false")
      << ",\"rtFeatVolumetrics\":" << (((effFeat & RT_FEAT_VOLUMETRICS) != 0u) ? "true" : "false")
      << ",\"rtFeatSky\":" << (((effFeat & RT_FEAT_SKY_REPLACEMENT) != 0u) ? "true" : "false")
      << ",\"rtFeatPost\":" << (((effFeat & RT_FEAT_RT_POSTPROCESS) != 0u) ? "true" : "false")
      << ",\"rtPreset\":\"" << RtQualityPresetName(QualityPreset()) << "\""
      << ",\"rtSharpness\":" << hs.rcasSharpness
      << ",\"rtDetailPreserve\":" << detailPreserve
      << ",\"rtTonemap\":\"" << TonemapOperatorName(hs.tonemapOperator) << "\""
      << ",\"rtHdriPreset\":\"" << JsonEscapeString(hdriPreset) << "\""
      << ",\"rtHdriPath\":\"" << JsonEscapeString(hdriPath) << "\""
      << ",\"rtHdriProcedural\":" << (hs.useProcedural ? "true" : "false")
      << ",\"rtSkyYaw\":" << hs.yawDeg
      << ",\"rtSkyTilt\":" << hs.tiltPitchDeg
      << ",\"rtSkyMirror\":" << (hs.mirror ? "true" : "false")
      << ",\"rtSkyHaze\":" << skyHaze
      << ",\"rtSunYaw\":" << hs.procSunAzimuthDeg
      << ",\"rtSunPitch\":" << hs.procSunElevationDeg
      << ",\"rtTimeOfDay\":" << day.timeOfDayHours
      << ",\"rtSunPath\":" << day.sunPathDeg
      << ",\"rtSunPower\":" << hs.sunIntensityScale
      << ",\"rtSunAngle\":" << sunAngle
      << ",\"rtSunColor\":[" << hs.sunTintOverride.x << "," << hs.sunTintOverride.y << "," << hs.sunTintOverride.z << "]"
      << ",\"rtMapLightPower\":" << mapLightPower;
    for (const RtSkyKey& key : kRtSkyKeys) {
        o << ",\"" << key.jsonKey << "\":" << hs.*(key.field);
    }
    o
      << ",\"rtFillLights\":" << (fillLights ? "true" : "false")
      << ",\"rtGiBounce\":" << giBounce
      << ",\"rtGiSky\":" << giSky
      << ",\"rtPlayerFill\":" << playerFill
      << ",\"rtShadowSoftness\":" << shadowSoftness
      << ",\"rtLampAngle\":" << lampAngle
      << ",\"rtWetness\":" << wetness
      << ",\"rtPuddles\":" << puddles
      << ",\"rtRain\":" << rain
      << ",\"rtFog\":" << fog
      << ",\"rtDebris\":" << debris
      << ",\"rtUseEngineRain\":" << (engRain ? "true" : "false")
      << ",\"rtAutoExp\":" << (hs.autoExposure ? "true" : "false")
      << ",\"rtExposureEv\":" << hs.exposureCompensationEv
      << ",\"rtFrameMs\":" << frameMs
      << ",\"rtGpuMs\":" << gpuSnap.totalGpuMs
      << ",\"rtPassMs\":" << passMsJson
      << ",\"rtVramMiB\":" << vramMiB
      << ",\"rtReadyMask\":" << mods
      << ",\"rtInitialized\":" << (isInit ? "true" : "false")
      << ",\"rtOfflineSpp\":" << offPlan.sppPerActiveSubFrame
      << ",\"rtShutterSubframes\":" << offPlan.subFramesPerOutput
      << ",\"rtShutterAngle\":" << offPlan.shutterAngleDeg
      << ",\"rtShutterKernel\":\"" << ShutterKernelName(offPlan.kernel) << "\""
      << ",\"rtProgressive\":" << (progOn ? "true" : "false")
      << ",\"rtPathMask\":" << m_impl->pathMaskAtomic.load(std::memory_order_acquire)
      << ",\"rtGiSpp\":" << giSpp;
    m_impl->aiDenoiser.AppendStateJson(o);
}

bool RtLightingPipeline::UseExistingEngineRain() const {
    return m_impl->useExistingEngineRainAtomic.load(std::memory_order_acquire);
}

void RtLightingPipeline::SetUseExistingEngineRain(bool useEngine) {
    m_impl->useExistingEngineRainAtomic.store(useEngine, std::memory_order_release);
    std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
    m_impl->queuedUseEngineRain = useEngine;
    m_impl->pendingUseEngineRain = true;
}

void RtLightingPipeline::BeginOfflineJob(const RtOfflineShutterPlan& plan) {
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        m_impl->activeJobPlan = plan;
        m_impl->savedPreJobPreset = QualityPreset();
        m_impl->hasSavedPreJobPreset = true;
    }
    m_impl->offlineSubFrameAtomic.store(0u, std::memory_order_release);
    m_impl->offlineJobActiveAtomic.store(true, std::memory_order_release);
    SetQualityPreset(RT_QUALITY_OFFLINE);
}

void RtLightingPipeline::EndOfflineJob() {
    m_impl->offlineJobActiveAtomic.store(false, std::memory_order_release);
    m_impl->offlineSubFrameAtomic.store(0u, std::memory_order_release);
    uint32_t restorePreset = RT_QUALITY_BALANCED;
    bool hasRestore = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        m_impl->pendingReleaseOfflineAccum = true;
        if (m_impl->hasSavedPreJobPreset) {
            restorePreset = m_impl->savedPreJobPreset;
            hasRestore = true;
            m_impl->hasSavedPreJobPreset = false;
        }
    }
    if (hasRestore) {
        SetQualityPreset(restorePreset);
    }
}

void RtLightingPipeline::SetOfflineSubFrame(uint32_t subFrameIndex) {
    m_impl->offlineSubFrameAtomic.store(subFrameIndex, std::memory_order_release);
}

bool RtLightingPipeline::ShouldSuppressCurrentSubFrameEmission() const {
    if (!m_impl->offlineJobActiveAtomic.load(std::memory_order_acquire)) return false;
    const RtOfflineShutterPlan plan = CurrentOfflinePlan();
    const uint32_t subIdx = m_impl->offlineSubFrameAtomic.load(std::memory_order_acquire);
    return plan.ShouldSuppressStreamEmission(subIdx);
}

bool RtLightingPipeline::OfflineJobActive() const {
    return m_impl->offlineJobActiveAtomic.load(std::memory_order_acquire);
}

RtOfflineShutterPlan RtLightingPipeline::CurrentOfflinePlan() const {
    std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
    return m_impl->offlineJobActiveAtomic.load(std::memory_order_acquire)
        ? m_impl->activeJobPlan
        : m_impl->offlinePlan;
}

void RtLightingPipeline::SetPassOrdinal(uint32_t passOrdinal) {
    m_impl->passOrdinalAtomic.store(passOrdinal, std::memory_order_release);
}

uint32_t RtLightingPipeline::PassOrdinal() const {
    return m_impl->passOrdinalAtomic.load(std::memory_order_acquire);
}

void RtLightingPipeline::SetProgressiveEnabled(bool enabled) {
    m_impl->progressiveEnabledAtomic.store(enabled, std::memory_order_release);
    if (!enabled) {
        std::lock_guard<std::mutex> lock(m_impl->sceneMutex);
        m_impl->pendingReleaseOfflineAccum = true;
    }
}

bool RtLightingPipeline::ProgressiveEnabled() const {
    return m_impl->progressiveEnabledAtomic.load(std::memory_order_acquire);
}

ID3D11Texture2D* RtLightingPipeline::LinearHdrExportD3D11Tex() const {
    return m_impl->linearHdrExportShared.d3d11Tex.Get();
}

} // namespace Filmmaker::RtLighting
