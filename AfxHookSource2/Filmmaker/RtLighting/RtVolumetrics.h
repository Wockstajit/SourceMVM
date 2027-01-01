#pragma once
#ifndef AFX_RT_VOLUMETRICS_H
#define AFX_RT_VOLUMETRICS_H

// ============================================================================
// Phase 4: Unified Froxel Volumetric Lighting, Smoke Direct Atlas,
// DXR Roof-Occluded Backlit Rain & Wind-Advected 3D Debris
//
// Implements #28 / #52 against RtLightingAbi.h:
//   - Sync A: SmokeVolumeLightCS (16^3 x N_smokes -> 256x128 RGBA16F Texture2D
//             SmokeDirectAtlas, strictly Texture2D-only SHARED_NTHANDLE) while
//             keeping litOpaqueHdr strictly UNFOGGED through Sync A / Stage D.
//   - Sync B: ID3D12Heap-aliased Froxel Volumetrics
//             (160x90x64 Balanced default | 160x90x128 High/Offline | 128x72x64 Perf)
//             with Hi-Z culling, 1-of-4 temporal checkerboard DXR tracing
//             (RT_TRACE_WORLD_SHADOW 0xAF/0x2F sun + wind-refitted alpha foliage
//              + clustered doorway light_rects) + SampleAirAmbientL1SH (#50),
//             Dual-Lobe Henyey-Greenstein Mie forward scatter, Hillaire
//             energy-conserving integration, and exact MBOIT smoke + glass
//             depth-split composite:
//               L_transOnly = max(0, sceneHdrStageD - litOpaqueHdr * exp(-b0)).
//   - Sync B: DXR roof-occluded (RT_TRACE_RAIN_ROOF 0x67) fog-density-independent
//             backlit rain streaks + ground splashes + 2K-8K wind-advected 3D
//             curved leaves & creased newspapers writing IN_MV + optional
//             debrisBlas (RT_MASK_DYNAMIC_ACTORS 0x04).
// ============================================================================

#include "RtLightingAbi.h"

#include <d3d11_4.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker::RtLighting {

// ----------------------------------------------------------------------------
// Volumetrics & Weather Constants
// ----------------------------------------------------------------------------
static constexpr uint32_t kMaxLocalFogVolumes       = 16u;
static constexpr uint32_t kSmokeGridDim             = 16u;
static constexpr uint32_t kSmokeAtlasWidth          = 256u; // 16 (vx) * 16 (vz)
static constexpr uint32_t kSmokeAtlasHeight         = 128u; // 16 (vy) * 8 (RT_MAX_SMOKES)
static constexpr uint32_t kFogNoiseDim              = 64u;
static constexpr uint32_t kMaxRainDrops             = 49152u;
static constexpr uint32_t kMaxVisibleRainDrops      = 32768u;
static constexpr uint32_t kMaxRainSplashes          = 8192u;
static constexpr uint32_t kMaxDebrisParticles       = 8192u;
static constexpr uint32_t kMaxVisibleDebris         = 4096u;
static constexpr uint32_t kDebrisMaxTrisPerItem     = 6u;   // 4 tris leaf, 6 tris creased newspaper
static constexpr uint32_t kMaxDebrisTris            = kMaxVisibleDebris * kDebrisMaxTrisPerItem; // 24,576 tris
static constexpr uint32_t kMaxDebrisBlasVerts       = kMaxDebrisTris * 3u;                       // 73,728 verts
static constexpr uint32_t kScreenTileSize           = 16u;
static constexpr uint32_t kMaxRainPerTile           = 64u;
static constexpr uint32_t kMaxDebrisPerTile         = 96u;
static constexpr uint32_t kVolumetricsIdleEvictFrames = 300u;

// ----------------------------------------------------------------------------
// GPU Constant / Structured Buffer Layouts (Strict 32-Bit SM 6.5 Alignment)
// Must match RtFroxels.hlsl & RtRainDebris.hlsl byte-for-byte.
// ----------------------------------------------------------------------------

// 32 B CS2 volumetric smoke sphere/ellipsoid proxy (max RT_MAX_SMOKES = 8).
struct RtSmokeVolumeGpu {
    RtFloat4 centerAndRadius; // xyz = world center, w = radius (HU)
    RtFloat4 colorAndDensity; // rgb = smoke tint, a = optical density scale
};
static_assert(sizeof(RtSmokeVolumeGpu) == 32, "RtSmokeVolumeGpu ABI must be 32 bytes");

// 48 B artistic local fog volume (doorway mist pocket, courtyard fog box, steam).
struct RtLocalFogVolumeGpu {
    RtFloat4 centerAndRadius; // xyz = world center, w = outer radius (or halfExtent.x for box)
    RtFloat4 extentAndFalloff;// xyz = box half-extents (0 => sphere), w = edge softness [0.05..1]
    RtFloat4 albedoAndDensity;// rgb = scatter albedo, a = sigma_s peak density
};
static_assert(sizeof(RtLocalFogVolumeGpu) == 48, "RtLocalFogVolumeGpu ABI must be 48 bytes");

// 96 B Air Ambient L1 SH volume world transform + distant EnvDiffuseSH9 fallback (#50/#30).
struct RtAirAmbientVolumeDesc {
    RtFloat4 originAndInvCell; // xyz = min corner of 32x32x16 box, w = 1 / cellPitch (1/64)
    RtFloat4 extentAndValid;   // xyz = box world extent (2048, 2048, 1024), w = 1 if bound else 0
    RtFloat4 envShL0;          // rgb = fallback sky SH L0 irradiance, a = reserved
    RtFloat4 envShL1R;         // xyz = fallback sky SH L1 (R), w = reserved
    RtFloat4 envShL1G;         // xyz = fallback sky SH L1 (G), w = reserved
    RtFloat4 envShL1B;         // xyz = fallback sky SH L1 (B), w = reserved
};
static_assert(sizeof(RtAirAmbientVolumeDesc) == 96, "RtAirAmbientVolumeDesc ABI must be 96 bytes");

// 48 B World-space light grid descriptor (1:1 match to RtDirectLight flat stride-16 StructuredBuffer<uint>).
struct RtWorldLightGridDesc {
    RtFloat4 originAndInvCell; // xyz = grid min corner (snapped), w = 1 / cellSize (1/128; 0 => brute-force fallback)
    RtUint4  dimsAndMaxPerCell;// x,y,z = grid dims (32,32,16), w = cellStride uints (16: [count, id0..id14])
    RtUint4  flagsAndCount;    // x = gridValid (1/0), y = totalLights, z = reserved, w = reserved
};
static_assert(sizeof(RtWorldLightGridDesc) == 48, "RtWorldLightGridDesc ABI must be 48 bytes");

// 2D fluid map transform (for optional DX12-migrated GroundFog & WindFluid sampling).
struct RtFluidGridDesc {
    RtFloat4 originCellAndValid; // x = originX, y = originY, z = invExtentX, w = invExtentY
    RtFloat4 heightAndStrength;  // x = baseZ, y = layerThickness, z = densityStrength, w = valid (1/0)
};
static_assert(sizeof(RtFluidGridDesc) == 32, "RtFluidGridDesc ABI must be 32 bytes");

// Main Froxel / Smoke / Composite Constant Buffer (b2 in RtFroxels.hlsl).
struct RtFroxelParamsCb {
    RtUint4  froxelDimsAndFlags;   // x=W, y=H, z=D, w=flags (bit0=particleShadows, bit1=windRefitActive, bit2=hasGlass, bit3=hasStageD)
    RtFloat4 depthRangeAndTemporal;// x=zNear, y=zFar, z=temporalAlpha, w=offlineSpp
    RtFloat4 fogHeightAndDensity;  // x=baseDensity, y=baseHeight, z=heightFalloff, w=extinctionScale (sigma_t / sigma_s)
    RtFloat4 fogAlbedoAndDistFade; // rgb=base scatter albedo, a=startFadeDist
    RtFloat4 phaseAndDoorway;      // x=gForward (0.82), y=gBack (-0.25), z=forwardWeight (0.78), w=doorwayBoost (1.5)
    RtFloat4 noiseScaleAndScroll;  // x=worldNoiseScale, y=noiseStrength, z=windScrollSpeed, w=anisotropyLocal (0.65)
    RtUint4  countsAndTile;        // x=localFogCount, y=smokeCount, z=tileW, w=tileH
    RtAirAmbientVolumeDesc airAmbient;
    RtWorldLightGridDesc   lightGrid;
    RtFluidGridDesc        groundFogGrid;
    RtFluidGridDesc        windFluidGrid;
    RtSmokeVolumeGpu       smokes[RT_MAX_SMOKES];
    RtLocalFogVolumeGpu    localFogs[kMaxLocalFogVolumes];
};
static_assert(sizeof(RtFroxelParamsCb) % 16 == 0, "RtFroxelParamsCb must be 16-byte aligned");

// Rain & Wind Debris Constant Buffer (b2 in RtRainDebris.hlsl).
struct RtRainDebrisParamsCb {
    RtUint4  countsAndFlags;       // x=rainCount, y=debrisCount, z=flags (bit0=rainOn, bit1=debrisOn, bit2=resetSim, bit3=particleShadows, bit4=windRefit, bit5=writeDebrisBlas), w=maxVisibleRain
    RtFloat4 rainBoxAndSpeed;      // x=boxHalfXY (768), y=boxMinZ (-256), z=boxMaxZ (768), w=fallSpeed (620)
    RtFloat4 rainVisualAndPhase;   // x=streakLengthSec (0.022), y=streakWidthPx (1.25), z=gForward (0.88), w=gBack (-0.20)
    RtFloat4 rainColorAndIntensity;// rgb=rain linear tint, a=brightnessScale
    RtFloat4 debrisBoxAndWind;     // x=debrisBoxHalfXY (820), y=debrisHeight (540), z=gustTurbulence, w=leafToPaperRatio (0.75)
    RtFloat4 debrisSizeAndLift;    // x=leafSize (7.5), y=paperSize (18.0), z=liftWindThreshold (0.25), w=settleDamping (0.85)
    RtFloat4 froxelDepthAndTiles;  // x=zNear, y=zFar, z=asfloat(tileCountX), w=asfloat(tileCountY)
    RtUint4  froxelDimsAndDebris;  // x=froxelW, y=froxelH, z=froxelD, w=maxVisibleDebris
    RtAirAmbientVolumeDesc airAmbient;
    RtWorldLightGridDesc   lightGrid;
    RtFluidGridDesc        windFluidGrid;
};
static_assert(sizeof(RtRainDebrisParamsCb) % 16 == 0, "RtRainDebrisParamsCb must be 16-byte aligned");

// 32 B persistent GPU raindrop state.
struct RtRainDropGpu {
    RtFloat3 pos;
    float    phase;
    RtFloat3 vel;
    uint32_t flags; // bit0=alive, bit1=roofOccluded, bits[8..31]=seed
};
static_assert(sizeof(RtRainDropGpu) == 32, "RtRainDropGpu ABI must be 32 bytes");

// 32 B compacted visible backlit raindrop instance.
struct RtRainVisibleGpu {
    RtFloat3 pos;
    float    depthCam;
    RtFloat3 tailPos;
    uint32_t packedColor; // R11G11B10F or RGBE8888 HDR color
};
static_assert(sizeof(RtRainVisibleGpu) == 32, "RtRainVisibleGpu ABI must be 32 bytes");

// 32 B ground impact splash ring.
struct RtRainSplashGpu {
    RtFloat3 pos;
    float    age;     // [0..1], >=1 inactive
    RtFloat3 normal;
    uint32_t packedColor;
};
static_assert(sizeof(RtRainSplashGpu) == 32, "RtRainSplashGpu ABI must be 32 bytes");

// 64 B persistent wind-advected 3D debris particle (curved leaf or creased newspaper).
struct RtDebrisParticleGpu {
    RtFloat3 pos;
    float    scale;
    RtFloat3 prevPos;
    float    phase;
    RtFloat3 vel;
    uint32_t typeAndFlags; // bit0: 0=leaf, 1=newspaper; bit1: settled; bits[8..31]: seed
    RtFloat4 rotQuat;      // current orientation quaternion (xyzw)
    RtFloat4 prevRotQuat;  // previous-frame orientation quaternion for exact IN_MV
};
static_assert(sizeof(RtDebrisParticleGpu) == 80, "RtDebrisParticleGpu ABI must be 80 bytes");

// 128 B projected screen-space 3D debris triangle for DebrisTileBinCS / DebrisCompositeCS.
struct RtDebrisScreenTriGpu {
    RtFloat4 v0Curr;       // xy=px, z=linearCamDepth, w=invW
    RtFloat4 v1Curr;
    RtFloat4 v2Curr;
    RtFloat2 v0PrevUv;     // previous-frame screen UV for exact IN_MV
    RtFloat2 v1PrevUv;
    RtFloat2 v2PrevUv;
    RtFloat2 uv0;          // local leaf/paper UV
    RtFloat2 uv1;
    RtFloat2 uv2;
    RtFloat4 prevLinZAndPad; // xyz = previous-frame linear cam depth (v0,v1,v2) for IN_MV dViewZ, w = 0
    uint32_t packedFrontColor;
    uint32_t packedBackColor;
    uint32_t typeAndSeed;
    float    facingSign;   // >0 front face, <=0 back face
};
static_assert(sizeof(RtDebrisScreenTriGpu) == 128, "RtDebrisScreenTriGpu ABI must be 128 bytes");

// ----------------------------------------------------------------------------
// Shader Bytecode Bundle (populated from MVM_DXC -T cs_6_5 -O3 outputs)
// ----------------------------------------------------------------------------
struct RtVolumetricsBytecode {
    // RtFroxels.hlsl entry points
    D3D12_SHADER_BYTECODE smokeVolumeLightCs{};
    D3D12_SHADER_BYTECODE buildFroxelHiZCs{};
    D3D12_SHADER_BYTECODE froxelDensityCs{};
    D3D12_SHADER_BYTECODE froxelLightInjectCs{};
    D3D12_SHADER_BYTECODE froxelIntegrateCs{};
    D3D12_SHADER_BYTECODE froxelCompositeCs{};

    // RtRainDebris.hlsl entry points
    D3D12_SHADER_BYTECODE rainSimAndCullCs{};
    D3D12_SHADER_BYTECODE rainTileBinCs{};
    D3D12_SHADER_BYTECODE rainCompositeCs{};
    D3D12_SHADER_BYTECODE debrisSimAndEmitCs{};
    D3D12_SHADER_BYTECODE debrisTileBinCs{};
    D3D12_SHADER_BYTECODE debrisCompositeCs{};

    bool HasFroxelCore() const {
        return smokeVolumeLightCs.pShaderBytecode && smokeVolumeLightCs.BytecodeLength > 0 &&
               buildFroxelHiZCs.pShaderBytecode && buildFroxelHiZCs.BytecodeLength > 0 &&
               froxelDensityCs.pShaderBytecode && froxelDensityCs.BytecodeLength > 0 &&
               froxelLightInjectCs.pShaderBytecode && froxelLightInjectCs.BytecodeLength > 0 &&
               froxelIntegrateCs.pShaderBytecode && froxelIntegrateCs.BytecodeLength > 0 &&
               froxelCompositeCs.pShaderBytecode && froxelCompositeCs.BytecodeLength > 0;
    }

    bool HasRainDebris() const {
        return rainSimAndCullCs.pShaderBytecode && rainSimAndCullCs.BytecodeLength > 0 &&
               rainTileBinCs.pShaderBytecode && rainTileBinCs.BytecodeLength > 0 &&
               rainCompositeCs.pShaderBytecode && rainCompositeCs.BytecodeLength > 0 &&
               debrisSimAndEmitCs.pShaderBytecode && debrisSimAndEmitCs.BytecodeLength > 0 &&
               debrisTileBinCs.pShaderBytecode && debrisTileBinCs.BytecodeLength > 0 &&
               debrisCompositeCs.pShaderBytecode && debrisCompositeCs.BytecodeLength > 0;
    }
};

// ----------------------------------------------------------------------------
// Runtime User / Preset Controls (bridged from Environment::Climate & UI)
// ----------------------------------------------------------------------------
struct RtVolumetricsSettings {
    bool     enabled              = false; // Default OFF when Look Fog is off (0.00 ms, 0 MiB froxels!)
    uint32_t qualityPreset        = RT_QUALITY_BALANCED; // Perf:128x72x48, Balanced:160x90x64, High/Offline:160x90x96
    float    zNear                = 24.0f;
    float    zFar                 = 6400.0f;
    float    baseDensity          = 0.0f;     // 0.0 default (enabled explicitly via mirv_rt fog <val> or Look Fog slider)
    float    baseHeight           = 0.0f;     // 0.0 => auto-anchor to street level (cam.z - 80 HU)
    float    heightFalloff        = 0.0011f;  // Street-to-canopy volumetric layer (1.0 ground -> 0.65 canopy -> clear high sky)
    float    extinctionScale      = 1.05f;
    RtFloat3 fogAlbedo            = {0.98f, 0.90f, 0.74f};
    float    startFadeDist        = 110.0f;   // Keep foreground shadows crisp & deep (zero near-camera grey veil!)
    float    mieForwardG          = 0.84f;    // Crisp golden god rays through tree canopy & bright doorways
    float    mieBackG             = -0.18f;
    float    mieForwardWeight     = 0.82f;
    float    doorwayPortalBoost   = 2.60f;
    float    localLightPhaseG     = 0.62f;
    float    worldNoiseScale      = 0.0024f;
    float    noiseStrength        = 0.38f;
    float    windScrollSpeed      = 24.0f;
    float    temporalAlpha        = 0.28f;
    uint32_t offlineFroxelSpp     = 4u;
    float    lightScatterIntensity = 1.0f;  // Look > Fog > Fog light intensity (scales sun + all map & scene lights in fog)
    bool     lightShaftsEnabled   = true;   // Look > Fog > Light shafts (gates DXR shadow rays on sun & local lights in fog)
    bool     alyxFogStyle         = true;   // Half-Life: Alyx drifting dual-octave air currents & dual-lobe HG phase
    bool     enableParticleShadows = false;
    bool     windRefitActive      = true;

    // Rain & Wind Debris
    bool     useExistingEngineRain = true;  // Default true: let SourceMVM's existing Environment rain+splashes draw rain (zero double-draw!)
    bool     rainEnabled          = false;
    uint32_t rainDropCount        = 32768u; // <= kMaxRainDrops (used only when useExistingEngineRain == false)
    float    rainFallSpeed        = 620.0f;
    float    rainStreakLengthSec  = 0.026f;
    float    rainStreakWidthPx    = 0.95f;  // fine misty threads if custom fallback rain is explicitly enabled
    float    rainBrightness       = 0.85f;
    RtFloat3 rainTint             = {0.95f, 0.97f, 1.00f};

    bool     debrisEnabled        = false;
    uint32_t debrisCount          = 1024u; // Ground-hugging leaves & rare weathered newspapers (tumble/skim/wall-bounce)
    float    leafToPaperRatio     = 0.965f;// ~96.5% organic fallen leaves, ~3.5% crumpled newspapers (2-6 per view)
    float    leafSize             = 4.2f;  // ~10.5 cm real Mediterranean autumn/olive leaf in Hammer Units
    float    paperSize            = 9.0f;  // ~23 cm compact folded damp broadsheet newspaper in Hammer Units
    float    gustTurbulence       = 1.15f;
    bool     buildDebrisBlas      = false; // optional RT_MASK_DYNAMIC_ACTORS BLAS for glass/puddle reflections

    // Active scene volumes (copied per frame)
    uint32_t smokeCount           = 0u;
    std::array<RtSmokeVolumeGpu, RT_MAX_SMOKES> smokes{};
    uint32_t localFogCount        = 0u;
    std::array<RtLocalFogVolumeGpu, kMaxLocalFogVolumes> localFogs{};
};

// ----------------------------------------------------------------------------
// External DX12 Bindings Supplied by RtDxrContext / RtRayScene / RtGlobalIllum
// ----------------------------------------------------------------------------
struct RtVolumetricsSceneBindings {
    // Global bindless shader-visible CBV/SRV/UAV descriptor heap (matches RtDxrContext:
    //   bindlessTexGpuStart = space1 textures [kBindlessTexBase = 8192]
    //   bindlessGeoGpuStart = space2/3/4 VBs/IBs/TriMats [kBindlessGeoBase = 4096]
    //   optional per-space overrides fall back to bindlessGeoGpuStart -> bindlessHeapGpuStart)
    ID3D12DescriptorHeap*       bindlessHeap           = nullptr;
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessHeapGpuStart   = {};
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessTexGpuStart    = {};
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessGeoGpuStart    = {};
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessVbGpuStart     = {};
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessIbGpuStart     = {};
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessTriMatGpuStart = {};
    // Per-frame transient descriptor slice inside bindlessHeap (>= 192 descriptors) so space0
    // tables and space1..4 bindless tables share the single active DX12 CBV/SRV/UAV heap.
    // If transientCapacity == 0, RtVolumetrics falls back to its internal descriptor arena.
    D3D12_CPU_DESCRIPTOR_HANDLE transientCpuStart      = {};
    D3D12_GPU_DESCRIPTOR_HANDLE transientGpuStart      = {};
    uint32_t                    transientCapacity      = 0;
    uint32_t                    descriptorSize         = 0;

    // Core per-frame CBV GPU virtual addresses (matching RtLightingAbi.h)
    D3D12_GPU_VIRTUAL_ADDRESS  frameParamsCbv        = 0; // b0: RtLightingFrameParams
    D3D12_GPU_VIRTUAL_ADDRESS  hdriParamsCbv         = 0; // b1: HdriLightingParams

    // Shared TLAS & scene tables
    D3D12_GPU_VIRTUAL_ADDRESS  tlasGpuVa             = 0; // t0 (space0)
    ID3D12Resource*            rayInstancesBuf       = nullptr;
    uint32_t                   rayInstancesCount     = 0;
    ID3D12Resource*            rayMaterialsBuf       = nullptr;
    uint32_t                   rayMaterialsCount     = 0;
    ID3D12Resource*            unifiedLightsBuf      = nullptr;
    uint32_t                   unifiedLightsCount    = 0;

    // Optional flat WorldLightGrid from RtDirectLight (StructuredBuffer<uint>, stride=16: [count, id0..id14])
    // Null => bounded direct scan fallback over unifiedLightsBuf.
    ID3D12Resource*            worldLightGridBuf     = nullptr;
    RtWorldLightGridDesc       lightGridDesc{};

    // #50 Air Ambient L1 SH volume (3 x Texture3D<float4> 32x32x16, null => envShL0/L1 fallback)
    ID3D12Resource*            airAmbientShTex[3]    = {nullptr, nullptr, nullptr};
    RtAirAmbientVolumeDesc     airAmbientDesc{};

    // Optional 2D fluids (DX12-resident GroundFog & WindFluid, null => disabled)
    ID3D12Resource*            groundFogFluidTex     = nullptr;
    RtFluidGridDesc            groundFogDesc{};
    ID3D12Resource*            windFluidTex          = nullptr;
    RtFluidGridDesc            windFluidDesc{};

    // Sync B screen-space inputs & outputs (all 1x single-sample DX12 resources)
    ID3D12Resource*            sceneDepthTex         = nullptr; // R32_FLOAT opaque depth
    ID3D12Resource*            matMetaNgTex          = nullptr; // Optional R32_UINT RT_MatMeta_Ng (guards [0,0.1] reversed-Z viewmodels)
    ID3D12Resource*            litOpaqueHdrTex       = nullptr; // RGBA16F strictly UNFOGGED opaque + sky
    ID3D12Resource*            sceneHdrStageDTex     = nullptr; // RGBA16F post-MBOIT/particles (optional; null => litOpaqueHdrTex)
    ID3D12Resource*            smokeAbsorbanceTex    = nullptr; // R16F/R32F b0 from mboit_mixed_combine (optional)
    ID3D12Resource*            glassDepthTex         = nullptr; // R32_FLOAT sparse frontmost glass depth (optional)
    ID3D12Resource*            glassLitHdrTex        = nullptr; // RGBA16F glass RT reflection + opacity/tint (optional)
    ID3D12Resource*            compositeHdrOutTex    = nullptr; // RGBA16F UAV output (Linear HDR pre-tonemap)
    ID3D12Resource*            motionVectorsIoTex    = nullptr; // R16G16_FLOAT UAV (IN_MV; debris writes exact velocities)
};

// ----------------------------------------------------------------------------
// VRAM Telemetry Breakdown (Binary MiB, 1024^2 bytes)
// ----------------------------------------------------------------------------
struct RtVolumetricsVramStats {
    uint64_t froxelBytes           = 0; // Aliased 3x RGBA16F (Density<->Integrated + 2x ScatterHistory) + HiZ + 3D noise
    uint64_t smokeAtlasBytes       = 0; // Lazy 256x128 RGBA16F (DX12 UAV + D3D11 SHARED_NTHANDLE copy)
    uint64_t rainPoolBytes         = 0; // Lazy rain drop + visible + splash + tile bins
    uint64_t debrisPoolBytes       = 0; // Lazy debris particles + screen tris + tile bins + optional debrisBlas
    uint64_t totalBytes            = 0;
    uint32_t froxelW               = 0;
    uint32_t froxelH               = 0;
    uint32_t froxelD               = 0;
    bool     froxelsAliased        = false;
    bool     smokeAtlasAllocated   = false;
    bool     rainAllocated         = false;
    bool     debrisAllocated       = false;
    bool     debrisBlasAllocated   = false;
};

// ----------------------------------------------------------------------------
// Unified Froxel Volumetrics, Smoke Lighting & DXR Rain/Debris Subsystem
// ----------------------------------------------------------------------------
class RtVolumetrics {
public:
    RtVolumetrics();
    ~RtVolumetrics();

    RtVolumetrics(const RtVolumetrics&) = delete;
    RtVolumetrics& operator=(const RtVolumetrics&) = delete;

    // Lifecycle (mirrors EnvironmentRaySun / RtDxrContext guardrails)
    bool Initialize(ID3D12Device5* d3d12Device, ID3D11Device5* d3d11Device, const RtVolumetricsBytecode& bytecode);
    void OnResize(uint32_t renderWidth, uint32_t renderHeight);
    void OnMapUnloaded();
    void Shutdown();

    // Sync A (Post-Opaque+Viewmodel, Pre-MBOIT Smoke/Glass):
    // Dispatches SmokeVolumeLightCS ONLY when settings.smokeCount > 0, copying
    // into SmokeDirectAtlas (256x128 RGBA16F SHARED_NTHANDLE Texture2D) while
    // leaving litOpaqueHdr strictly UNFOGGED. Zero GPU work when smokeCount == 0.
    bool DispatchSyncA_SmokeDirectAtlas(
        ID3D12GraphicsCommandList4* cmdList,
        uint32_t ringSlot,
        const RtLightingFrameParams& frameParams,
        const RtVolumetricsSettings& settings,
        const RtVolumetricsSceneBindings& bindings);

    // Sync B (Pre-post_process.vfx_ps):
    // Runs BuildFroxelHiZCS -> FroxelDensityCS -> FroxelLightInjectCS (1-of-4
    // temporal checkerboard) -> FroxelIntegrateCS -> FroxelCompositeCS (exact
    // MBOIT smoke & glass depth-split composite in linear HDR pre-tonemap).
    bool DispatchSyncB_Froxels(
        ID3D12GraphicsCommandList4* cmdList,
        uint32_t ringSlot,
        const RtLightingFrameParams& frameParams,
        const RtVolumetricsSettings& settings,
        const RtVolumetricsSceneBindings& bindings);

    // Sync B (Pre-post_process.vfx_ps, after DispatchSyncB_Froxels):
    // Runs DXR roof-occluded (0x67) fog-independent RainSimAndCullCS +
    // RainTileBinCS + RainCompositeCS, and DebrisSimAndEmitCS + optional
    // debrisBlas build + DebrisTileBinCS + DebrisCompositeCS (writing IN_MV).
    // Note: if settings.buildDebrisBlas is true, callers may invoke
    // DispatchSyncB_DebrisSimAndBlas() BEFORE Glass RT Reflections so fluttering
    // leaves/newspapers reflect in windows and puddles, then call
    // DispatchSyncB_RainAndDebrisComposite() after FroxelCompositeCS.
    bool DispatchSyncB_DebrisSimAndBlas(
        ID3D12GraphicsCommandList4* cmdList,
        uint32_t ringSlot,
        const RtLightingFrameParams& frameParams,
        const RtVolumetricsSettings& settings,
        const RtVolumetricsSceneBindings& bindings);

    bool DispatchSyncB_RainAndDebrisComposite(
        ID3D12GraphicsCommandList4* cmdList,
        uint32_t ringSlot,
        const RtLightingFrameParams& frameParams,
        const RtVolumetricsSettings& settings,
        const RtVolumetricsSceneBindings& bindings);

    // Evicts idle lazy pools (smoke atlas, rain, debris) after kVolumetricsIdleEvictFrames.
    void TickIdleEviction(bool volumetricsActive, bool smokeActive, bool rainActive, bool debrisActive);

    // Releases GPU resources retired on `ringSlot` once caller's WaitForFence(ringSlot) completes.
    void FlushRetiredResources(uint32_t ringSlot);

    // Accessors for D3D11 Stage D (NativeSmokeLightingShader t120) & DX12 TLAS (debrisBlas)
    ID3D11ShaderResourceView* SmokeDirectAtlasD3D11Srv() const;
    ID3D12Resource*           SmokeDirectAtlasD3D12() const;
    ID3D12Resource*           FroxelIntegratedTex() const;
    D3D12_GPU_VIRTUAL_ADDRESS DebrisBlasGpuVa() const;
    ID3D12Resource*           DebrisBlasVertsBuffer() const;
    uint32_t                  DebrisMaxVertexCount() const { return kMaxDebrisBlasVerts; }

    RtVolumetricsVramStats GetVramStats() const;
    const std::string&     LastError() const { return m_lastError; }
    bool                   IsInitialized() const { return m_initialized; }
    bool                   FroxelsRanThisFrame() const { return m_froxelsRanThisFrame; }
    // Call when host pipeline skips DispatchSyncB_Froxels for the current frame (e.g. RT_FEAT_VOLUMETRICS == 0).
    void                   NotifyFroxelsSkippedThisFrame() { m_froxelsRanThisFrame = false; m_froxelsRanFrameIdx = UINT32_MAX; }

    // Pure predicates / math helpers (unit-testable, zero GPU work when false)
    static bool HasActiveFroxelWork(const RtVolumetricsSettings& settings);
    static bool HasActiveFroxelWork(const RtVolumetricsSettings& settings, const RtVolumetricsSceneBindings& bindings);
    static void FroxelDimsForQuality(uint32_t qualityPreset, uint32_t& outW, uint32_t& outH, uint32_t& outD);

private:
    bool CreateRootSignaturesAndPsos(const RtVolumetricsBytecode& bytecode);
    bool EnsureCoreFroxelResources(uint32_t qualityPreset);
    bool EnsureFogNoiseTexture(ID3D12GraphicsCommandList4* cmdList);
    bool EnsureSmokeAtlasResources();
    bool EnsureRainResources(uint32_t renderWidth, uint32_t renderHeight);
    bool EnsureDebrisResources(uint32_t renderWidth, uint32_t renderHeight, bool needBlas);
    bool EnsureDummyResources();
    void ReleaseFroxelResources(bool immediate = false);
    void ReleaseSmokeAtlasResources(bool immediate = false);
    void ReleaseRainResources(bool immediate = false);
    void ReleaseDebrisResources(bool immediate = false);
    void RetireObject(ID3D12Pageable* obj, bool immediate);

    void FillFroxelCb(
        RtFroxelParamsCb& cb,
        const RtLightingFrameParams& frameParams,
        const RtVolumetricsSettings& settings,
        const RtVolumetricsSceneBindings& bindings) const;

    void FillRainDebrisCb(
        RtRainDebrisParamsCb& cb,
        const RtLightingFrameParams& frameParams,
        const RtVolumetricsSettings& settings,
        const RtVolumetricsSceneBindings& bindings,
        bool resetRain,
        bool resetDebris) const;

    struct DescriptorArena {
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
        uint32_t descriptorSize = 0;
        uint32_t capacity       = 0;
        uint32_t cursor         = 0;
        D3D12_CPU_DESCRIPTOR_HANDLE cpuStart{};
        D3D12_GPU_DESCRIPTOR_HANDLE gpuStart{};
    };

    bool CreateDescriptorArena(uint32_t totalDescriptors);
    void ResetRingDescriptors(uint32_t ringSlot);
    void AllocTable(uint32_t count, D3D12_CPU_DESCRIPTOR_HANDLE& outCpu, D3D12_GPU_DESCRIPTOR_HANDLE& outGpu);

    // Core devices
    Microsoft::WRL::ComPtr<ID3D12Device5> m_device12;
    Microsoft::WRL::ComPtr<ID3D11Device5> m_device11;
    bool m_initialized = false;
    std::string m_lastError;

    // Root signatures & PSOs
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_froxelRootSig;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rainDebrisRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoSmokeVolumeLight;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoBuildFroxelHiZ;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoFroxelDensity;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoFroxelLightInject;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoFroxelIntegrate;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoFroxelComposite;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoRainSimAndCull;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoRainTileBin;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoRainComposite;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoDebrisSimAndEmit;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoDebrisTileBin;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoDebrisComposite;

    // Per-ring-slot CB upload buffers (3 slots x 2 slices = zero SyncA/SyncB & DebrisSim/Rain overwrite races)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_froxelCbUpload[RT_FRAME_RING_SLOTS];
    Microsoft::WRL::ComPtr<ID3D12Resource> m_rainDebrisCbUpload[RT_FRAME_RING_SLOTS];
    uint8_t* m_froxelCbMapped[RT_FRAME_RING_SLOTS]     = {};
    uint8_t* m_rainDebrisCbMapped[RT_FRAME_RING_SLOTS] = {};
    uint32_t m_froxelCbSliceStride                     = 0u;
    uint32_t m_rainDebrisCbSliceStride                 = 0u;
    bool     m_typedUavLoadSupported                   = false;

    // Staging descriptor heap for space0 tables when caller does not sub-allocate descriptors
    DescriptorArena m_descArena;
    uint32_t m_descriptorsPerRingSlot = 256u;
    uint32_t m_lastFrameIndex         = UINT32_MAX;
    uint32_t m_extTransientCursor     = 0u;

    // Dummy 1x1 / 1x1x1 / 256B zero resources for optional unbound inputs (format-matched)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_dummyTex2D;      // RGBA16F
    Microsoft::WRL::ComPtr<ID3D12Resource> m_dummyTex2DR32;   // R32_FLOAT (depth / HiZ / b0)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_dummyTex2DRg;    // R16G16_FLOAT (motion vectors)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_dummyTex2DUint;  // R32_UINT (matMetaNgTex fallback = 0u)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_dummyTex3D;      // RGBA16F
    Microsoft::WRL::ComPtr<ID3D12Resource> m_dummyStructBuf;

    // Core Froxel Volumetrics resources (ID3D12Heap-aliased Density <-> Integrated)
    uint32_t m_activeQuality  = UINT32_MAX;
    uint32_t m_froxelW        = 0;
    uint32_t m_froxelH        = 0;
    uint32_t m_froxelD        = 0;
    uint32_t m_renderW        = 1920u;
    uint32_t m_renderH        = 1080u;
    uint32_t m_historyIndex   = 0;
    bool     m_historyValid        = false;
    bool     m_froxelsAliased      = false;
    bool     m_froxelsRanThisFrame = false;
    uint32_t m_froxelsRanFrameIdx  = UINT32_MAX;
    float    m_lastBaseDensity           = -1.0f;
    float    m_lastLightScatterIntensity = -1.0f;
    bool     m_lastLightShaftsEnabled    = true;
    bool     m_lastAlyxFogStyle          = true;

    Microsoft::WRL::ComPtr<ID3D12Heap>     m_froxelAliasHeap;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_vbufDensity;          // Placed on m_froxelAliasHeap (or committed fallback)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_vbufIntegrated;       // Placed on m_froxelAliasHeap (aliased with Density!)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_vbufScatterHistory[2];// Ping-pong temporal scatter + sigma_t
    Microsoft::WRL::ComPtr<ID3D12Resource> m_froxelHiZ;            // froxelW x froxelH R32_FLOAT
    Microsoft::WRL::ComPtr<ID3D12Resource> m_fogNoise3D;           // 64^3 R8_UNORM
    Microsoft::WRL::ComPtr<ID3D12Resource> m_fogNoiseUpload;       // Freed after first upload
    bool m_fogNoiseUploaded = false;

    // Sync A Lazy SmokeDirectAtlas (256x128 RGBA16F, D3D11 SHARED_NTHANDLE Texture2D + DX12 UAV)
    Microsoft::WRL::ComPtr<ID3D12Resource>          m_smokeDirectUav12;
    Microsoft::WRL::ComPtr<ID3D12Resource>          m_smokeDirectShared12;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>         m_smokeDirectShared11;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_smokeDirectSrv11;
    HANDLE m_smokeSharedHandle = nullptr;

    // Sync B Lazy Rain GPU Pool
    Microsoft::WRL::ComPtr<ID3D12Resource> m_rainDropPoolBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_rainVisibleBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_rainSplashBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_rainCounterBuf;      // [0]=visibleRainCount, [1]=splashCursor
    Microsoft::WRL::ComPtr<ID3D12Resource> m_rainTileCountBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_rainTileListBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_zeroClearUploadBuf;  // 16B zero buffer for counter reset
    uint32_t m_rainTileW = 0;
    uint32_t m_rainTileH = 0;
    bool     m_rainNeedsReset = true;

    // Sync B Lazy Debris GPU Pool + Optional debrisBlas (RT_MASK_DYNAMIC_ACTORS 0x04)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_debrisParticleBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_debrisScreenTriBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_debrisBlasVertsBuf;  // RayVertex[kMaxDebrisBlasVerts] (28 B/vert)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_debrisCounterBuf;    // [0]=visibleTriCount, [1]=blasVertCount
    Microsoft::WRL::ComPtr<ID3D12Resource> m_debrisTileCountBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_debrisTileListBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_debrisBlasBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_debrisBlasScratchBuf;
    uint32_t m_debrisTileW = 0;
    uint32_t m_debrisTileH = 0;
    bool     m_debrisNeedsReset = true;
    bool     m_debrisSimRanThisFrame = false;

    // Idle frame counters for lazy teardown (300 frames per EnvironmentGroundFog/WindFluid)
    uint32_t m_froxelIdleFrames = 0;
    uint32_t m_smokeIdleFrames  = 0;
    uint32_t m_rainIdleFrames   = 0;
    uint32_t m_debrisIdleFrames = 0;

    // 3-slot deferred retirement queue so mid-frame quality changes / resizes / idle evictions
    // never destroy ID3D12Resource/ID3D12Heap objects still referenced by an in-flight command list.
    uint32_t m_currentRingSlot = 0;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Pageable>> m_retiredObjects[RT_FRAME_RING_SLOTS];
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_VOLUMETRICS_H
