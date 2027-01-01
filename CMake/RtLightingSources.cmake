# ============================================================================
# CMake/RtLightingSources.cmake
#
# Modular CMake fragment for the SourceMVM Replacement Ray-Traced Lighting
# Renderer (`AfxHookSource2/Filmmaker/RtLighting/`).
#
# Designed to be included from `AfxHookSource2/CMakeLists.txt` (after `MapData`
# and `MVM_DXC` setup):
#
#   include("${CMAKE_CURRENT_SOURCE_DIR}/../CMake/RtLightingSources.cmake")
#   mvm_configure_rt_lighting_target(AfxHookSource2)
#   mvm_add_rt_lighting_tests()
#
# Exports:
#   - RT_LIGHTING_SOURCES          : C++17 implementation files (.cpp)
#   - RT_LIGHTING_HEADERS          : C++17 / shared ABI headers (.h)
#   - RT_LIGHTING_SHADER_HEADERS   : 84 DXC-generated SM 6.5 bytecode headers (.h)
#   - RT_LIGHTING_SHADER_CSOS      : 84 raw DXIL .cso files in ${RT_LIGHTING_CSO_DIR}
#   - RT_LIGHTING_CSO_DIR          : ${CMAKE_CURRENT_BINARY_DIR}/rt_shaders
#   - RT_LIGHTING_TEST_TARGETS     : Unit & GPU test executable target names
#   - RtLightingShaders            : Custom target building all 84 SM 6.5 shaders
# ============================================================================

include_guard(GLOBAL)

set(RT_LIGHTING_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Filmmaker/RtLighting")
set(RT_LIGHTING_CSO_DIR "${CMAKE_CURRENT_BINARY_DIR}/rt_shaders")
file(MAKE_DIRECTORY "${RT_LIGHTING_CSO_DIR}")

# ----------------------------------------------------------------------------
# 1. Windows SDK x64 DXC discovery (matches AfxHookSource2/CMakeLists.txt:1264)
# ----------------------------------------------------------------------------
if(NOT MVM_DXC)
    get_filename_component(MVM_WINDOWS_KITS_ROOT
        "[HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows Kits\\Installed Roots;KitsRoot10]" ABSOLUTE)
    file(GLOB MVM_DXC_CANDIDATES "${MVM_WINDOWS_KITS_ROOT}/bin/*/x64/dxc.exe")
    list(SORT MVM_DXC_CANDIDATES COMPARE NATURAL ORDER DESCENDING)
    find_program(MVM_DXC dxc HINTS ${MVM_DXC_CANDIDATES})
    if(NOT MVM_DXC AND MVM_DXC_CANDIDATES)
        list(GET MVM_DXC_CANDIDATES 0 MVM_DXC)
    endif()
    if(NOT MVM_DXC)
        message(FATAL_ERROR "The Windows SDK x64 DXC compiler is required for RtLighting SM 6.5 shaders")
    endif()
endif()

# ----------------------------------------------------------------------------
# 2. C++17 Sources & Headers (Phases 0-6)
# ----------------------------------------------------------------------------
set(RT_LIGHTING_SOURCES
    # Phase 0: Unified DXR 1.1 Context, GPU Timestamp Profiler & MVMCAST8 Scene/TLAS
    Filmmaker/RtLighting/RtGpuProfiler.cpp
    Filmmaker/RtLighting/RtDxrContext.cpp
    Filmmaker/RtLighting/RtRayScene.cpp
    # Phase 1: Native Lighting Suppression, G-Buffer & HDRI/Sky/Post-Process
    Filmmaker/RtLighting/RtSuppression.cpp
    Filmmaker/RtLighting/RtGBuffer.cpp
    Filmmaker/RtLighting/RtHdriSky.cpp
    Filmmaker/RtLighting/RtDisplayBlit.cpp
    # Phase 2: PBR Weather/Material Override, Direct Sun/ReSTIR-DI, Skinning & SVGF/Offline
    Filmmaker/RtLighting/RtMaterialOverride.cpp
    Filmmaker/RtLighting/RtDirectLight.cpp
    Filmmaker/RtLighting/RtActorModelLoader.cpp
    Filmmaker/RtLighting/RtActorSkin.cpp
    Filmmaker/RtLighting/RtDenoiser.cpp
    # Phase 3: SHaRC + Air L1 SH + ReSTIR GI & Hi-Z SSR + DXR Reflections / Sparse Glass
    Filmmaker/RtLighting/RtGlobalIllum.cpp
    Filmmaker/RtLighting/RtReflections.cpp
    # Phase 4: Froxel Volumetrics, Smoke Direct Atlas & DXR Rain/Debris
    Filmmaker/RtLighting/RtVolumetrics.cpp
    # Phase 6: Change-Triggered GUI -> RT Pipeline Sync
    Filmmaker/RtLighting/RtGuiSync.cpp
    # Phase 7 (v19): Unified AI Denoiser Router + Zero-Hard-Link DLSS-RR & FSR-RR Backends
    Filmmaker/RtLighting/RtAiDenoiser.cpp
    Filmmaker/RtLighting/RtDlssDownload.cpp
    Filmmaker/RtLighting/RtDlssRrBackend.cpp
    Filmmaker/RtLighting/RtFsrRrBackend.cpp
)

set(RT_LIGHTING_HEADERS
    Filmmaker/RtLighting/RtLightingAbi.h
    Filmmaker/RtLighting/RtGpuProfiler.h
    Filmmaker/RtLighting/RtDxrContext.h
    Filmmaker/RtLighting/RtRayScene.h
    Filmmaker/RtLighting/RtSuppression.h
    Filmmaker/RtLighting/RtSuppressionMath.h
    Filmmaker/RtLighting/RtGBuffer.h
    Filmmaker/RtLighting/RtGBufferMath.h
    Filmmaker/RtLighting/RtGBufferShaders.h
    Filmmaker/RtLighting/RtHdriMath.h
    Filmmaker/RtLighting/RtHdriSky.h
    Filmmaker/RtLighting/RtDisplayBlit.h
    Filmmaker/RtLighting/RtMaterialOverride.h
    Filmmaker/RtLighting/RtDirectLight.h
    Filmmaker/RtLighting/RtActorModelLoader.h
    Filmmaker/RtLighting/RtActorSkin.h
    Filmmaker/RtLighting/RtDenoiser.h
    Filmmaker/RtLighting/RtGlobalIllum.h
    Filmmaker/RtLighting/RtReflections.h
    Filmmaker/RtLighting/RtVolumetrics.h
    Filmmaker/RtLighting/RtGuiSync.h
    Filmmaker/RtLighting/RtAiDenoiser.h
    Filmmaker/RtLighting/RtDlssDownload.h
    Filmmaker/RtLighting/RtDlssRrBackend.h
    Filmmaker/RtLighting/RtFsrRrBackend.h
)

# Unified pipeline facade (picked up automatically once RtLightingPipeline.cpp/.h land).
if(EXISTS "${RT_LIGHTING_SRC_DIR}/RtLightingPipeline.cpp")
    list(APPEND RT_LIGHTING_SOURCES Filmmaker/RtLighting/RtLightingPipeline.cpp)
endif()
if(EXISTS "${RT_LIGHTING_SRC_DIR}/RtLightingPipeline.h")
    list(APPEND RT_LIGHTING_HEADERS Filmmaker/RtLighting/RtLightingPipeline.h)
endif()

# ----------------------------------------------------------------------------
# 3. SM 6.5 DXC Shader Compilation Rules (strict 32-bit, NO -enable-16bit-types)
#    Single dxc.exe invocation emits BOTH:
#      - Embedded C++ bytecode header: ${CMAKE_CURRENT_BINARY_DIR}/<HeaderName>
#      - Raw hot-reload DXIL binary:   ${RT_LIGHTING_CSO_DIR}/<CsoName>
# ----------------------------------------------------------------------------
set(RT_LIGHTING_SHADER_HEADERS "")
set(RT_LIGHTING_SHADER_CSOS "")

macro(_mvm_add_rt_shader HLSL_FILE ENTRY_POINT PROFILE HEADER_NAME SYMBOL_NAME CSO_NAME)
    set(_rt_src "${RT_LIGHTING_SRC_DIR}/${HLSL_FILE}")
    set(_rt_hdr "${CMAKE_CURRENT_BINARY_DIR}/${HEADER_NAME}")
    set(_rt_cso "${RT_LIGHTING_CSO_DIR}/${CSO_NAME}")
    add_custom_command(
        OUTPUT "${_rt_hdr}" "${_rt_cso}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${RT_LIGHTING_CSO_DIR}"
        COMMAND "${MVM_DXC}"
            -T "${PROFILE}"
            -E "${ENTRY_POINT}"
            -O3
            -WX
            -I "${RT_LIGHTING_SRC_DIR}"
            -Fh "${_rt_hdr}"
            -Vn "${SYMBOL_NAME}"
            -Fo "${_rt_cso}"
            "${_rt_src}"
        DEPENDS "${_rt_src}" "${RT_LIGHTING_SRC_DIR}/RtLightingAbi.h" "${RT_LIGHTING_SRC_DIR}/RtSkyClouds.hlsli"
                "${RT_LIGHTING_SRC_DIR}/RtSmoothFacet.hlsli" "${RT_LIGHTING_SRC_DIR}/RtSharcBlend.hlsli"
                "${RT_LIGHTING_SRC_DIR}/RtGroundCover.hlsli"
        COMMENT "DXC (${PROFILE}) ${HLSL_FILE}::${ENTRY_POINT} -> ${HEADER_NAME} + rt_shaders/${CSO_NAME}"
        VERBATIM
    )
    list(APPEND RT_LIGHTING_SHADER_HEADERS "${_rt_hdr}")
    list(APPEND RT_LIGHTING_SHADER_CSOS "${_rt_cso}")
endmacro()

# --- Phase 0: RtRayScene (matches RtRayScene.cpp __has_include & ReloadShadersFromDisk) ---
_mvm_add_rt_shader(RtDeformFoliage.hlsl Main cs_6_5 RtDeformFoliageBytecode.h g_RtDeformFoliage RtDeformFoliage.cso)
_mvm_add_rt_shader(RtDebugView.hlsl     Main cs_6_5 RtDebugViewBytecode.h     g_RtDebugView     RtDebugView.cso)

# --- Phase 1: RtHdriSky (24 entry points: RtHdriCompute 16 + RtSkyBackdrop 2 + RtPostProcess 6) ---
_mvm_add_rt_shader(RtHdriCompute.hlsl HillaireTransmittanceCS  cs_6_5 RtHillaireTransmittanceCSBytecode.h  g_RtHillaireTransmittanceCS  HillaireTransmittanceCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HillaireMultiScatterCS   cs_6_5 RtHillaireMultiScatterCSBytecode.h   g_RtHillaireMultiScatterCS   HillaireMultiScatterCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HillaireSkyViewCS        cs_6_5 RtHillaireSkyViewCSBytecode.h        g_RtHillaireSkyViewCS        HillaireSkyViewCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HillaireBakeEquirectCS   cs_6_5 RtHillaireBakeEquirectCSBytecode.h   g_RtHillaireBakeEquirectCS   HillaireBakeEquirectCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HdriDownsampleFp32CS     cs_6_5 RtHdriDownsampleFp32CSBytecode.h     g_RtHdriDownsampleFp32CS     HdriDownsampleFp32CS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl SunPeakReduceCS          cs_6_5 RtSunPeakReduceCSBytecode.h          g_RtSunPeakReduceCS          SunPeakReduceCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl SunClusterCS             cs_6_5 RtSunClusterCSBytecode.h             g_RtSunClusterCS             SunClusterCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl SunSubtractAndQuantizeCS cs_6_5 RtSunSubtractAndQuantizeCSBytecode.h g_RtSunSubtractAndQuantizeCS SunSubtractAndQuantizeCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HdriBuildCdfRowCS        cs_6_5 RtHdriBuildCdfRowCSBytecode.h        g_RtHdriBuildCdfRowCS        HdriBuildCdfRowCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HdriBuildCdfMarginalCS   cs_6_5 RtHdriBuildCdfMarginalCSBytecode.h   g_RtHdriBuildCdfMarginalCS   HdriBuildCdfMarginalCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HdriPrefilterGgxCS       cs_6_5 RtHdriPrefilterGgxCSBytecode.h       g_RtHdriPrefilterGgxCS       HdriPrefilterGgxCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HdriBrdfLutCS            cs_6_5 RtHdriBrdfLutCSBytecode.h            g_RtHdriBrdfLutCS            HdriBrdfLutCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HdriIrradianceShCS       cs_6_5 RtHdriIrradianceShCSBytecode.h       g_RtHdriIrradianceShCS       HdriIrradianceShCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl HillaireAerialLutCS      cs_6_5 RtHillaireAerialLutCSBytecode.h      g_RtHillaireAerialLutCS      HillaireAerialLutCS.cso)

_mvm_add_rt_shader(RtSkyBackdrop.hlsl SkyBackdropCS            cs_6_5 RtSkyBackdropCSBytecode.h            g_RtSkyBackdropCS            SkyBackdropCS.cso)
_mvm_add_rt_shader(RtSkyBackdrop.hlsl CloudLayerCS             cs_6_5 RtCloudLayerCSBytecode.h             g_RtCloudLayerCS             CloudLayerCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl CloudNoiseShapeCS        cs_6_5 RtCloudNoiseShapeCSBytecode.h        g_RtCloudNoiseShapeCS        CloudNoiseShapeCS.cso)
_mvm_add_rt_shader(RtHdriCompute.hlsl CloudNoiseDetailCS       cs_6_5 RtCloudNoiseDetailCSBytecode.h       g_RtCloudNoiseDetailCS       CloudNoiseDetailCS.cso)

_mvm_add_rt_shader(RtPostProcess.hlsl LuminanceHistogramCS     cs_6_5 RtLuminanceHistogramCSBytecode.h     g_RtLuminanceHistogramCS     LuminanceHistogramCS.cso)
_mvm_add_rt_shader(RtPostProcess.hlsl ExposureAdaptCS          cs_6_5 RtExposureAdaptCSBytecode.h          g_RtExposureAdaptCS          ExposureAdaptCS.cso)
_mvm_add_rt_shader(RtPostProcess.hlsl BloomPrefilterKarisCS    cs_6_5 RtBloomPrefilterKarisCSBytecode.h    g_RtBloomPrefilterKarisCS    BloomPrefilterKarisCS.cso)
_mvm_add_rt_shader(RtPostProcess.hlsl BloomDownsampleCS        cs_6_5 RtBloomDownsampleCSBytecode.h        g_RtBloomDownsampleCS        BloomDownsampleCS.cso)
_mvm_add_rt_shader(RtPostProcess.hlsl BloomUpsampleTentCS      cs_6_5 RtBloomUpsampleTentCSBytecode.h      g_RtBloomUpsampleTentCS      BloomUpsampleTentCS.cso)
_mvm_add_rt_shader(RtPostProcess.hlsl TonemapAndGradeCS        cs_6_5 RtTonemapAndGradeCSBytecode.h        g_RtTonemapAndGradeCS        TonemapAndGradeCS.cso)

# --- Phase 2a: RtMaterialOverride (2 entry points) ---
_mvm_add_rt_shader(RtMaterialOverride.hlsl MaterialOverrideCS  cs_6_5 RtMaterialOverrideCSBytecode.h       g_RtMaterialOverrideCS       MaterialOverrideCS.cso)
_mvm_add_rt_shader(RtMaterialOverride.hlsl VmExposureProbeCS   cs_6_5 RtVmExposureProbeCSBytecode.h        g_RtVmExposureProbeCS        VmExposureProbeCS.cso)

# --- Phase 2b: RtDirectLight (7 entry points; matches RtDirectLight.cpp __has_include exact names) ---
_mvm_add_rt_shader(RtDirectSun.hlsl TraceDirectSun             cs_6_5 RtDirectSunTraceBytecode.h           g_RtDirectSunTrace           TraceDirectSun.cso)
_mvm_add_rt_shader(RtDirectSun.hlsl FilterDirectSunFallback    cs_6_5 RtDirectSunFilterFallbackBytecode.h  g_RtDirectSunFilterFallback  FilterDirectSunFallback.cso)
_mvm_add_rt_shader(RtRestirDi.hlsl  ClearLightGrids            cs_6_5 RtRestirDiClearGridsBytecode.h       g_RtRestirDiClearGrids       ClearLightGrids.cso)
_mvm_add_rt_shader(RtRestirDi.hlsl  BinLightsToGrids           cs_6_5 RtRestirDiBinLightsBytecode.h        g_RtRestirDiBinLights        BinLightsToGrids.cso)
_mvm_add_rt_shader(RtRestirDi.hlsl  RestirDiInitial            cs_6_5 RtRestirDiInitialBytecode.h          g_RtRestirDiInitial          RestirDiInitial.cso)
_mvm_add_rt_shader(RtRestirDi.hlsl  RestirDiTemporalSpatial    cs_6_5 RtRestirDiTemporalSpatialBytecode.h  g_RtRestirDiTemporalSpatial  RestirDiTemporalSpatial.cso)
_mvm_add_rt_shader(RtRestirDi.hlsl  RestirDiFinalShade         cs_6_5 RtRestirDiFinalShadeBytecode.h       g_RtRestirDiFinalShade       RestirDiFinalShade.cso)

# --- Phase 2c / 5 / 6: RtActorSkin + RtDenoiser + RtOfflineAccum (15 entry points) ---
_mvm_add_rt_shader(RtActorSkinMv.hlsl  SkinActorsCS             cs_6_5 RtSkinActorsCSBytecode.h             g_RtSkinActorsCS             SkinActorsCS.cso)
_mvm_add_rt_shader(RtActorSkinMv.hlsl  CopyPrevVertsCS          cs_6_5 RtCopyPrevVertsCSBytecode.h          g_RtCopyPrevVertsCS          CopyPrevVertsCS.cso)
_mvm_add_rt_shader(RtActorSkinMv.hlsl  UnpackViewmodelCS        cs_6_5 RtUnpackViewmodelCSBytecode.h        g_RtUnpackViewmodelCS        UnpackViewmodelCS.cso)
_mvm_add_rt_shader(RtActorSkinMv.hlsl  Tier1ActorVelocityVS     vs_6_5 RtTier1ActorVelocityVSBytecode.h     g_RtTier1ActorVelocityVS     Tier1ActorVelocityVS.cso)
_mvm_add_rt_shader(RtActorSkinMv.hlsl  Tier1ActorVelocityPS     ps_6_5 RtTier1ActorVelocityPSBytecode.h     g_RtTier1ActorVelocityPS     Tier1ActorVelocityPS.cso)

_mvm_add_rt_shader(RtSvgf.hlsl         PackNrdNormalRoughnessCS cs_6_5 RtPackNrdNormalRoughnessCSBytecode.h g_RtPackNrdNormalRoughnessCS PackNrdNormalRoughnessCS.cso)
_mvm_add_rt_shader(RtSvgf.hlsl         SvgfShadowTemporalCS     cs_6_5 RtSvgfShadowTemporalCSBytecode.h     g_RtSvgfShadowTemporalCS     SvgfShadowTemporalCS.cso)
_mvm_add_rt_shader(RtSvgf.hlsl         SvgfShadowAtrousCS       cs_6_5 RtSvgfShadowAtrousCSBytecode.h       g_RtSvgfShadowAtrousCS       SvgfShadowAtrousCS.cso)
_mvm_add_rt_shader(RtSvgf.hlsl         SvgfDiffuseTemporalCS    cs_6_5 RtSvgfDiffuseTemporalCSBytecode.h    g_RtSvgfDiffuseTemporalCS    SvgfDiffuseTemporalCS.cso)
_mvm_add_rt_shader(RtSvgf.hlsl         SvgfSpecularTemporalCS   cs_6_5 RtSvgfSpecularTemporalCSBytecode.h   g_RtSvgfSpecularTemporalCS   SvgfSpecularTemporalCS.cso)
_mvm_add_rt_shader(RtSvgf.hlsl         SvgfAtrousCS             cs_6_5 RtSvgfAtrousCSBytecode.h             g_RtSvgfAtrousCS             SvgfAtrousCS.cso)
_mvm_add_rt_shader(RtSvgf.hlsl         SvgfCompositeHdrCS       cs_6_5 RtSvgfCompositeHdrCSBytecode.h       g_RtSvgfCompositeHdrCS       SvgfCompositeHdrCS.cso)

_mvm_add_rt_shader(RtOfflineAccum.hlsl OfflineAccumChunkCS      cs_6_5 RtOfflineAccumChunkCSBytecode.h      g_RtOfflineAccumChunkCS      OfflineAccumChunkCS.cso)
_mvm_add_rt_shader(RtOfflineAccum.hlsl ShutterAccumSubframeCS   cs_6_5 RtShutterAccumSubframeCSBytecode.h   g_RtShutterAccumSubframeCS   ShutterAccumSubframeCS.cso)
_mvm_add_rt_shader(RtOfflineAccum.hlsl ShutterResolveCS         cs_6_5 RtShutterResolveCSBytecode.h         g_RtShutterResolveCS         ShutterResolveCS.cso)

# --- Phase 3a: RtGlobalIllum (10 entry points; matches RtGlobalIllum.cpp __has_include exact names) ---
_mvm_add_rt_shader(RtSharcCache.hlsl CacheClearCS             cs_6_5 RtSharcCacheClearBytecode.h    g_RtSharcCacheClear    CacheClearCS.cso)
_mvm_add_rt_shader(RtSharcCache.hlsl CacheUpdateCS            cs_6_5 RtSharcCacheUpdateBytecode.h   g_RtSharcCacheUpdate   CacheUpdateCS.cso)
_mvm_add_rt_shader(RtSharcCache.hlsl CacheResolveCS           cs_6_5 RtSharcCacheResolveBytecode.h  g_RtSharcCacheResolve  CacheResolveCS.cso)
_mvm_add_rt_shader(RtAirAmbient.hlsl AirAmbientUpdateCS       cs_6_5 RtAirAmbientUpdateBytecode.h   g_RtAirAmbientUpdate   AirAmbientUpdateCS.cso)
_mvm_add_rt_shader(RtAirAmbient.hlsl AirAmbientFillAndPackCS  cs_6_5 RtAirAmbientFillPackBytecode.h g_RtAirAmbientFillPack AirAmbientFillAndPackCS.cso)
_mvm_add_rt_shader(RtRestirGi.hlsl   RtgiInitialTraceCS       cs_6_5 RtRestirGiInitialBytecode.h    g_RtRestirGiInitial    RtgiInitialTraceCS.cso)
_mvm_add_rt_shader(RtRestirGi.hlsl   RtgiTemporalReuseCS      cs_6_5 RtRestirGiTemporalBytecode.h   g_RtRestirGiTemporal   RtgiTemporalReuseCS.cso)
_mvm_add_rt_shader(RtRestirGi.hlsl   RtgiSpatialReuseCS       cs_6_5 RtRestirGiSpatialBytecode.h    g_RtRestirGiSpatial    RtgiSpatialReuseCS.cso)
_mvm_add_rt_shader(RtRestirGi.hlsl   RtgiResolveUpsampleCS    cs_6_5 RtRestirGiResolveBytecode.h    g_RtRestirGiResolve    RtgiResolveUpsampleCS.cso)
_mvm_add_rt_shader(RtRestirGi.hlsl   RtgiOfflinePathTraceCS   cs_6_5 RtRestirGiOfflineBytecode.h    g_RtRestirGiOffline    RtgiOfflinePathTraceCS.cso)

# --- Phase 3b: RtReflections + RtGlassPass (8 entry points) ---
_mvm_add_rt_shader(RtReflections.hlsl BuildHiZCS               cs_6_5 RtBuildHiZCSBytecode.h               g_RtBuildHiZCS               BuildHiZCS.cso)
_mvm_add_rt_shader(RtReflections.hlsl ClassifyAndSsrCS         cs_6_5 RtClassifyAndSsrCSBytecode.h         g_RtClassifyAndSsrCS         ClassifyAndSsrCS.cso)
_mvm_add_rt_shader(RtReflections.hlsl PrepareIndirectCS        cs_6_5 RtPrepareIndirectCSBytecode.h        g_RtPrepareIndirectCS        PrepareIndirectCS.cso)
_mvm_add_rt_shader(RtReflections.hlsl TraceReflectionsCS       cs_6_5 RtTraceReflectionsCSBytecode.h       g_RtTraceReflectionsCS       TraceReflectionsCS.cso)
_mvm_add_rt_shader(RtReflections.hlsl ResolveReflectionsCS     cs_6_5 RtResolveReflectionsCSBytecode.h     g_RtResolveReflectionsCS     ResolveReflectionsCS.cso)
_mvm_add_rt_shader(RtGlassPass.hlsl   ScanGlassTilesCS         cs_6_5 RtScanGlassTilesCSBytecode.h         g_RtScanGlassTilesCS         ScanGlassTilesCS.cso)
_mvm_add_rt_shader(RtGlassPass.hlsl   PrepareGlassIndirectCS   cs_6_5 RtPrepareGlassIndirectCSBytecode.h   g_RtPrepareGlassIndirectCS   PrepareGlassIndirectCS.cso)
_mvm_add_rt_shader(RtGlassPass.hlsl   TraceAndCompositeGlassCS cs_6_5 RtTraceAndCompositeGlassCSBytecode.h g_RtTraceAndCompositeGlassCS TraceAndCompositeGlassCS.cso)

# --- Phase 4: RtVolumetrics (12 entry points: RtFroxels 6 + RtRainDebris 6) ---
_mvm_add_rt_shader(RtFroxels.hlsl    SmokeVolumeLightCS cs_6_5 RtSmokeVolumeLightCSBytecode.h g_RtSmokeVolumeLightCS SmokeVolumeLightCS.cso)
_mvm_add_rt_shader(RtFroxels.hlsl    BuildFroxelHiZCS   cs_6_5 RtBuildFroxelHiZCSBytecode.h   g_RtBuildFroxelHiZCS   BuildFroxelHiZCS.cso)
_mvm_add_rt_shader(RtFroxels.hlsl    FroxelDensityCS    cs_6_5 RtFroxelDensityCSBytecode.h    g_RtFroxelDensityCS    FroxelDensityCS.cso)
_mvm_add_rt_shader(RtFroxels.hlsl    FroxelLightInjectCS cs_6_5 RtFroxelLightInjectCSBytecode.h g_RtFroxelLightInjectCS FroxelLightInjectCS.cso)
_mvm_add_rt_shader(RtFroxels.hlsl    FroxelIntegrateCS  cs_6_5 RtFroxelIntegrateCSBytecode.h  g_RtFroxelIntegrateCS  FroxelIntegrateCS.cso)
_mvm_add_rt_shader(RtFroxels.hlsl    FroxelCompositeCS  cs_6_5 RtFroxelCompositeCSBytecode.h  g_RtFroxelCompositeCS  FroxelCompositeCS.cso)
_mvm_add_rt_shader(RtRainDebris.hlsl RainSimAndCullCS   cs_6_5 RtRainSimAndCullCSBytecode.h   g_RtRainSimAndCullCS   RainSimAndCullCS.cso)
_mvm_add_rt_shader(RtRainDebris.hlsl RainTileBinCS      cs_6_5 RtRainTileBinCSBytecode.h      g_RtRainTileBinCS      RainTileBinCS.cso)
_mvm_add_rt_shader(RtRainDebris.hlsl RainCompositeCS    cs_6_5 RtRainCompositeCSBytecode.h    g_RtRainCompositeCS    RainCompositeCS.cso)
_mvm_add_rt_shader(RtRainDebris.hlsl DebrisSimAndEmitCS cs_6_5 RtDebrisSimAndEmitCSBytecode.h g_RtDebrisSimAndEmitCS DebrisSimAndEmitCS.cso)
_mvm_add_rt_shader(RtRainDebris.hlsl DebrisTileBinCS    cs_6_5 RtDebrisTileBinCSBytecode.h    g_RtDebrisTileBinCS    DebrisTileBinCS.cso)
_mvm_add_rt_shader(RtRainDebris.hlsl DebrisCompositeCS  cs_6_5 RtDebrisCompositeCSBytecode.h  g_RtDebrisCompositeCS  DebrisCompositeCS.cso)

# --- Phase 7 (v19): Unified AI Denoiser (DLSS-RR / FSR-RR) Input Pack & Re-Composite (4 entry points) ---
_mvm_add_rt_shader(RtAiDenoiserPack.hlsl PackDlssRrInputsCS     cs_6_5 RtPackDlssRrInputsCSBytecode.h     g_RtPackDlssRrInputsCS     PackDlssRrInputsCS.cso)
_mvm_add_rt_shader(RtAiDenoiserPack.hlsl PackFsrRrInputsCS      cs_6_5 RtPackFsrRrInputsCSBytecode.h      g_RtPackFsrRrInputsCS      PackFsrRrInputsCS.cso)
_mvm_add_rt_shader(RtAiDenoiserPack.hlsl CompositeFsrRrOutputCS cs_6_5 RtCompositeFsrRrOutputCSBytecode.h g_RtCompositeFsrRrOutputCS CompositeFsrRrOutputCS.cso)
_mvm_add_rt_shader(RtAiDenoiserPack.hlsl FinalizeDlssRrOutputCS cs_6_5 RtFinalizeDlssRrOutputCSBytecode.h g_RtFinalizeDlssRrOutputCS FinalizeDlssRrOutputCS.cso)

add_custom_target(RtLightingShaders
    DEPENDS ${RT_LIGHTING_SHADER_HEADERS} ${RT_LIGHTING_SHADER_CSOS}
)

# ----------------------------------------------------------------------------
# 4. Target Wiring Helper for AfxHookSource2
# ----------------------------------------------------------------------------
function(mvm_configure_rt_lighting_target TARGET_NAME)
    set(_rt_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_sources(${TARGET_NAME} PRIVATE
        ${RT_LIGHTING_SOURCES}
        ${RT_LIGHTING_HEADERS}
        ${RT_LIGHTING_SHADER_HEADERS}
    )
    add_dependencies(${TARGET_NAME} RtLightingShaders)
    # Header-only ThirdParty SDK includes for dynamic DLSS-RR / FSR-RR backends (ZERO vendor .lib links).
    target_include_directories(${TARGET_NAME} PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${_rt_repo_root}/ThirdParty"
        "${_rt_repo_root}/ThirdParty/NvNgxDlss/include"
        "${_rt_repo_root}/ThirdParty/FidelityFX/api/include"
        "${_rt_repo_root}/ThirdParty/FidelityFX/denoisers/include"
    )
    target_link_libraries(${TARGET_NAME} PRIVATE d3d12 dxgi d3dcompiler)
    source_group("AfxHookSource2/Filmmaker/RtLighting" FILES ${RT_LIGHTING_SOURCES} ${RT_LIGHTING_HEADERS})
    source_group("Generated/RtLightingShaders" FILES ${RT_LIGHTING_SHADER_HEADERS})

    # Optional runtime AI denoiser DLLs copied beside AfxHookSource2.dll when present (missing DLLs degrade cleanly to Crisp SVGF v2).
    set(_rt_optional_ai_dlls
        "${_rt_repo_root}/ThirdParty/NvNgxDlss/bin/rel/nvngx_dlssd.dll"
        "${_rt_repo_root}/ThirdParty/FidelityFX/signedbin/amd_fidelityfx_loader_dx12.dll"
        "${_rt_repo_root}/ThirdParty/FidelityFX/signedbin/amd_fidelityfx_denoiser_dx12.dll"
    )
    foreach(_rt_dll IN LISTS _rt_optional_ai_dlls)
        if(EXISTS "${_rt_dll}")
            get_filename_component(_rt_dll_name "${_rt_dll}" NAME)
            add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_rt_dll}" "$<TARGET_FILE_DIR:${TARGET_NAME}>/${_rt_dll_name}"
                COMMENT "Copy optional AI denoiser runtime DLL ${_rt_dll_name} -> $<TARGET_FILE_DIR:${TARGET_NAME}>"
                VERBATIM
            )
        endif()
    endforeach()
endfunction()

# Optional install rule helper so raw .cso files and optional AI denoiser DLLs ship beside the DLL.
function(mvm_install_rt_lighting_shaders)
    set(_rt_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/..")
    install(DIRECTORY "${RT_LIGHTING_CSO_DIR}/"
        DESTINATION "bin/x64/rt_shaders"
        COMPONENT x64-source2
        FILES_MATCHING PATTERN "*.cso"
    )
    set(_rt_optional_ai_dlls
        "${_rt_repo_root}/ThirdParty/NvNgxDlss/bin/rel/nvngx_dlssd.dll"
        "${_rt_repo_root}/ThirdParty/FidelityFX/signedbin/amd_fidelityfx_loader_dx12.dll"
        "${_rt_repo_root}/ThirdParty/FidelityFX/signedbin/amd_fidelityfx_denoiser_dx12.dll"
    )
    foreach(_rt_dll IN LISTS _rt_optional_ai_dlls)
        if(EXISTS "${_rt_dll}")
            install(FILES "${_rt_dll}"
                DESTINATION "bin/x64"
                COMPONENT x64-source2
                OPTIONAL
            )
        endif()
    endforeach()
endfunction()

# ----------------------------------------------------------------------------
# 5. RT Lighting Unit & GPU Test Targets
# ----------------------------------------------------------------------------
set(RT_LIGHTING_TEST_TARGETS
    RtMvmCast8Tests
    RtSuppressionMathTests
    RtGBufferMathTests
    RtHdriMathTests
    RtMaterialOverrideTests
    RtGuiSyncTests
)

function(mvm_add_rt_lighting_tests)
    if(NOT TARGET RtMvmCast8Tests)
        add_executable(RtMvmCast8Tests ../Automation/tests/rt-mvmcast8-tests.cpp)
        target_compile_features(RtMvmCast8Tests PRIVATE cxx_std_17)
        target_link_libraries(RtMvmCast8Tests PRIVATE MapData)
        add_test(NAME RtMvmCast8Tests COMMAND RtMvmCast8Tests)
    endif()

    if(NOT TARGET RtSuppressionMathTests)
        add_executable(RtSuppressionMathTests ../Automation/tests/rt-suppression-math-tests.cpp)
        target_compile_features(RtSuppressionMathTests PRIVATE cxx_std_17)
        add_test(NAME RtSuppressionMathTests COMMAND RtSuppressionMathTests)
    endif()

    if(NOT TARGET RtGBufferMathTests)
        add_executable(RtGBufferMathTests
            ../Automation/tests/rt-gbuffer-math-tests.cpp
            Filmmaker/RtLighting/RtGBuffer.cpp
        )
        target_compile_features(RtGBufferMathTests PRIVATE cxx_std_17)
        target_link_libraries(RtGBufferMathTests PRIVATE d3d11 dxgi d3dcompiler dxguid)
        add_test(NAME RtGBufferMathTests COMMAND RtGBufferMathTests)
    endif()

    if(NOT TARGET RtHdriMathTests)
        add_executable(RtHdriMathTests ../Automation/tests/rt-hdri-math-tests.cpp)
        target_compile_features(RtHdriMathTests PRIVATE cxx_std_17)
        add_test(NAME RtHdriMathTests COMMAND RtHdriMathTests)
    endif()

    if(NOT TARGET RtTimelineKeysTests)
        add_executable(RtTimelineKeysTests ../Automation/tests/rt-timeline-keys-tests.cpp)
        target_compile_features(RtTimelineKeysTests PRIVATE cxx_std_17)
        add_test(NAME RtTimelineKeysTests COMMAND RtTimelineKeysTests)
    endif()

    if(NOT TARGET RtMaterialOverrideTests)
        add_executable(RtMaterialOverrideTests
            ../Automation/tests/rt-material-override-tests.cpp
            Filmmaker/RtLighting/RtMaterialOverride.cpp
        )
        add_dependencies(RtMaterialOverrideTests RtLightingShaders)
        target_compile_features(RtMaterialOverrideTests PRIVATE cxx_std_17)
        target_link_libraries(RtMaterialOverrideTests PRIVATE d3d12 dxgi)
        add_test(NAME RtMaterialOverrideTests
            COMMAND RtMaterialOverrideTests
                "--cs=${RT_LIGHTING_CSO_DIR}/MaterialOverrideCS.cso"
                "--vmcs=${RT_LIGHTING_CSO_DIR}/VmExposureProbeCS.cso"
        )
    endif()

    if(NOT TARGET RtGuiSyncTests)
        add_executable(RtGuiSyncTests ../Automation/tests/rt-gui-sync-tests.cpp)
        target_compile_features(RtGuiSyncTests PRIVATE cxx_std_17)
        add_test(NAME RtGuiSyncTests COMMAND RtGuiSyncTests)
    endif()
endfunction()
