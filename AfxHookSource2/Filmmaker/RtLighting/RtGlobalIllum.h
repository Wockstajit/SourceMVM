#pragma once
#ifndef AFX_RT_GLOBAL_ILLUM_H
#define AFX_RT_GLOBAL_ILLUM_H

// ============================================================================
// RtGlobalIllum.h - Phase 3 Ray-Traced Global Illumination (RTGI) Manager
//
// Implements the locked Phase 1-2 RTGI architecture (#29 / #50 / #53) against
// RtLightingAbi.h (SM 6.5 -T cs_6_5 -O3, NO -enable-16bit-types):
//
//   1. World-Space SHaRC Radiance Cache (RtSharcCache.hlsl):
//      - Surface-only camera-distance-adaptive spatial hash grid (default 2M
//        slots = 72.0 MiB: keys 16 + accum 32 + resolved FP16 16 + meta 8).
//      - Sparse 2-bounce NEE + terminal bounce-2 SHaRC closure (provably
//        convergent Neumann series), MaterialOverride porosity-only wet
//        darkening, analytical smokeVolumes[8] attenuation, 120-frame LRU, and
//        10-frame fast-converge ramp on RT_DIRTY_* lighting/albedo changes.
//   2. Mid-Air 32x32x16 L1 SH Ambient Volume + 512x96 Atlas (RtAirAmbient.hlsl):
//      - 64 HU cell pitch (2048x2048x1024 HU snapped around camera), 4
//        spherical-Fibonacci rays/cell (16 in offline), inside-solid backface
//        detection + 6-neighbor fill.
//      - Copies packed 512x96 RGBA16F Texture2D slice-atlas into a strictly
//        Texture2D-only SHARED_NTHANDLE resource for D3D11 Stage D
//        NativeSmokeProgram (#49 / #50 / #52).
//   3. Interactive ReSTIR GI (RtRestirGi.hlsl):
//      - Half-res default (Balanced) or full-res (High) 2-buffer ping-pong
//        reservoirs (32 B/px; released to 0 MiB in RT_QUALITY_OFFLINE).
//      - 1 cosine diffuse bounce ray/px (0xAF world; 0x01 VM wall guard + 0xA7
//        VM bounce), temporal reuse with zero-ray SHaRC/HDRI anti-staleness
//        refresh & strict viewmodel isolation, pairwise MIS spatial reuse +
//        thin-wall visibility ray, and 2x2 joint-bilateral resolve to full-res
//        demodulated IN_DIFF_RADIANCE_HITDIST (RGBA16F) with backlit foliage
//        transmission RTGI_Irradiance(-N).
//   4. Offline Cinematic Path-Traced GI (RtRestirGi.hlsl :: RtgiOfflinePathTraceCS):
//      - TDR-safe 2-4 spp batches driven by RenderSessionDriver into RGBA32F
//        accumulation target, 4-8 bounces with Russian Roulette, NEE + exact
//        2D-CDF HDRI MIS, and optional terminal SHaRC closure at bounce >= 4.
//
// CMake MVM_DXC bytecode header conventions (auto-detected via __has_include):
//   - RtSharcCacheClearBytecode.h   -> g_RtSharcCacheClear   (-E CacheClearCS)
//   - RtSharcCacheUpdateBytecode.h  -> g_RtSharcCacheUpdate  (-E CacheUpdateCS)
//   - RtSharcCacheResolveBytecode.h -> g_RtSharcCacheResolve (-E CacheResolveCS)
//   - RtAirAmbientUpdateBytecode.h  -> g_RtAirAmbientUpdate  (-E AirAmbientUpdateCS)
//   - RtAirAmbientFillPackBytecode.h-> g_RtAirAmbientFillPack(-E AirAmbientFillAndPackCS)
//   - RtRestirGiInitialBytecode.h   -> g_RtRestirGiInitial   (-E RtgiInitialTraceCS)
//   - RtRestirGiTemporalBytecode.h  -> g_RtRestirGiTemporal  (-E RtgiTemporalReuseCS)
//   - RtRestirGiSpatialBytecode.h   -> g_RtRestirGiSpatial   (-E RtgiSpatialReuseCS)
//   - RtRestirGiResolveBytecode.h   -> g_RtRestirGiResolve   (-E RtgiResolveUpsampleCS)
//   - RtRestirGiOfflineBytecode.h   -> g_RtRestirGiOffline   (-E RtgiOfflinePathTraceCS)
// ============================================================================

#include "RtLightingAbi.h"

#include <d3d11.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace Filmmaker::RtLighting {

// ----------------------------------------------------------------------------
// RTGI Constants & Descriptor Budget
// ----------------------------------------------------------------------------
inline constexpr uint32_t kSharcMinSlotCount         = 1u << 18; // 262,144 slots   (9.0 MiB)
inline constexpr uint32_t kSharcLowSlotCount         = 1u << 20; // 1,048,576 slots (36.0 MiB)
inline constexpr uint32_t kSharcDefaultSlotCount     = 1u << 21; // 2,097,152 slots (72.0 MiB)
inline constexpr uint32_t kSharcHighSlotCount        = 1u << 22; // 4,194,304 slots (144.0 MiB)

inline constexpr uint32_t kAirAmbientDimX            = 32u;
inline constexpr uint32_t kAirAmbientDimY            = 32u;
inline constexpr uint32_t kAirAmbientDimZ            = 16u;
inline constexpr float    kAirAmbientCellPitch       = 64.0f;    // 2048 x 2048 x 1024 HU
inline constexpr uint32_t kAirAtlasWidth             = 512u;     // 32 * 16 Z-slices
inline constexpr uint32_t kAirAtlasHeight            = 96u;      // 32 * 3 RGB L1 SH bands

inline constexpr uint32_t kGiSrvTableCount           = 24u;      // t1..t24, space0
inline constexpr uint32_t kGiUavTableCount           = 10u;      // u0..u9, space0
inline constexpr uint32_t kGiDescriptorsPerSubSlice  = kGiSrvTableCount + kGiUavTableCount; // 34
inline constexpr uint32_t kGiSubSlicesPerFrame       = 6u;       // 0:SHaRC 1:AirUpd 2:AirPack 3:Init+Temp 4:Spatial 5:Resolve/Offline
inline constexpr uint32_t kGiDescriptorsPerFrameSlot = kGiSubSlicesPerFrame * kGiDescriptorsPerSubSlice; // 204
inline constexpr uint32_t kGiMaxPassCbsPerFrame      = 32u;      // Non-overlapping upload CBV slots per frame ring slot

// Bit flags in RtGiPassParams::giFlags.x (must match all 3 RTGI HLSL files)
inline constexpr uint32_t kGiFlagHalfRes             = 1u << 0;
inline constexpr uint32_t kGiFlagWindRefitActive     = 1u << 1;
inline constexpr uint32_t kGiFlagSpatialVisRay       = 1u << 2;
inline constexpr uint32_t kGiFlagOfflineTermCache    = 1u << 3;
inline constexpr uint32_t kGiFlagOctGbufNormal       = 1u << 4;
inline constexpr uint32_t kGiFlagResetTemporal       = 1u << 5;
inline constexpr uint32_t kGiFlagResetAirHistory     = 1u << 6;
inline constexpr uint32_t kGiFlagAiDenoiserInput     = 1u << 7;  // Auto-set when !enableSpatialReuse (pure 1x1/<=2x2 uncorrelated GI for DLSS-RR / FSR-RR)
inline constexpr uint32_t kGiFlagSppShift            = 8u;       // Bits [8..10]: interactiveSpp in [1..4]
inline constexpr uint32_t kGiFlagSppMask             = 0x7u;
inline constexpr uint32_t kGiFlagLivePath            = 1u << 11; // RtgiOfflinePathTraceCS runs live, a few paths per pixel

// ----------------------------------------------------------------------------
// GPU ABI Structs (Bit-Exact with RtSharcCache / RtAirAmbient / RtRestirGi)
// ----------------------------------------------------------------------------

// 32 B ReSTIR GI Reservoir (matches RtGiReservoir in RtRestirGi.hlsl).
struct RtGiReservoir {
    RtFloat3 hitPos;       //  0..11: world bounce hit pos, or unit sky dir if sky flag set
    uint32_t hitNormalOct; // 12..15: RtPackOctNormal(hitNormal)
    RtUint2  radAndDist16; // 16..23: packed FP16 (rad.r, rad.g) in .x, (rad.b, hitDist) in .y
    float    W;            // 24..27: unbiased reservoir weight
    uint32_t mAndFlags;    // 28..31: low16 = M, high16 = reservoir flags
};
static_assert(sizeof(RtGiReservoir) == 32, "RtGiReservoir ABI must be 32 bytes");

// 304 B RTGI Pass Constant Buffer (b2, space0 across all 3 RTGI HLSL shaders).
struct RtGiPassParams {
    MaterialWeatherParams weather{};               //   0..79
    RtFloat4 smokeVolumes[RT_MAX_SMOKES]{};        //  80..207: xyz=center, w=radius (<=0 inactive)
    RtFloat4 sharcParams{};                        // 208..223: x=baseCell, y=baseDist, z=maxSamples, w=fixedScale
    RtFloat4 airOriginAndPitch{};                  // 224..239: xyz=snapped world min corner, w=cellPitch (64)
    RtFloat4 prevAirOriginAndBlend{};              // 240..255: xyz=prev snapped min corner, w=airBlendAlpha
    RtFloat4 giTuning{};                           // 256..271: x=bounceGain, y=skyGain, z=smokeExtinction, w=offlineMaxBounces
    RtUint4  giDims{};                             // 272..287: x=giW, y=giH, z=sharcSlotMask, w=cacheUpdateStride
    RtUint4  giFlags{};                            // 288..303: x=flags, y=spatialPassIdx, z=offlineBatchStart, w=offlineBatchCount
};
static_assert(sizeof(RtGiPassParams) == 304, "RtGiPassParams ABI must be 304 bytes");

// ----------------------------------------------------------------------------
// Shader Bytecode, Config, Dispatch Inputs & VRAM Diagnostics
// ----------------------------------------------------------------------------
struct RtGiBytecodeSpan {
    const void* data = nullptr;
    size_t      size = 0;

    bool IsValid() const noexcept { return data != nullptr && size > 0; }
};

struct RtGiShaderBytecode {
    RtGiBytecodeSpan sharcClear;
    RtGiBytecodeSpan sharcUpdate;
    RtGiBytecodeSpan sharcResolve;
    RtGiBytecodeSpan airUpdate;
    RtGiBytecodeSpan airFillAndPack;
    RtGiBytecodeSpan restirInitial;
    RtGiBytecodeSpan restirTemporal;
    RtGiBytecodeSpan restirSpatial;
    RtGiBytecodeSpan restirResolve;
    RtGiBytecodeSpan offlinePathTrace;
};

struct RtGiConfig {
    uint32_t sharcSlotCount            = kSharcDefaultSlotCount; // Power of 2 in [2^18 .. 2^22]
    float    sharcBaseCellSize         = 8.0f;                   // Hammer units at LOD 0
    float    sharcBaseDist             = 256.0f;                 // Hammer units before LOD doubles
    float    sharcMaxSamplesSteady     = 48.0f;                  // Steady-state EMA cap (24 left single cells visibly flickering)
    float    sharcMaxSamplesDirty      = 4.0f;                   // Fast-converge cap on RT_DIRTY_*
    float    sharcFixedScale           = 1024.0f;                // Fixed-point atomic scale
    uint32_t dirtyRampFrameCount       = 10u;                    // Frames to keep fast-converge ramp active
    float    airCellPitch              = kAirAmbientCellPitch;   // 64 HU (2048x2048x1024 box)
    float    airBlendSteady            = 0.15f;                  // Steady temporal blend alpha
    float    airBlendDirty             = 0.50f;                  // Fast-converge temporal blend alpha
    uint32_t cacheUpdateStride         = 4u;                     // Sparse screen stride (4 => 1/16 pixels/frame for fast >=6-sample SHaRC convergence)
    uint32_t interactiveSpp            = 2u;                     // Stratified bounce rays/px in interactive mode [1..4] (Perf=1, Balanced/Eevee=2, High=3)
    float    bounceGain                = 1.0f;
    float    skyGain                   = 1.0f;
    float    smokeExtinction           = 0.018f;
    bool     halfResInteractive        = true;                   // Balanced default (#49/#50)
    bool     enableSpatialReuse        = true;
    bool     enableSpatialVisRay       = true;
    bool     enableAirAmbient          = true;                   // Set false in Eevee / fog-off to skip AirAmbient (0.00 ms)
    bool     octEncodedGbufNormals     = true;
    bool     createSharedD3D11AirAtlas = true;                   // 512x96 RGBA16F SHARED_NTHANDLE Texture2D
};

struct RtGiInputs {
    RtLightingFrameParams frame{};
    HdriLightingParams    hdri{};
    MaterialWeatherParams weather{};
    std::array<RtFloat4, RT_MAX_SMOKES> smokeVolumes{};

    // Optional pre-uploaded root CBV addresses; if 0, RtGlobalIllum uploads frame/hdri internally.
    D3D12_GPU_VIRTUAL_ADDRESS frameCbGpuVa = 0;
    D3D12_GPU_VIRTUAL_ADDRESS hdriCbGpuVa  = 0;

    // Acceleration structure & unified shader-visible CBV/SRV/UAV descriptor heap
    D3D12_GPU_VIRTUAL_ADDRESS   tlasGpuVa            = 0;
    ID3D12DescriptorHeap*       shaderVisibleHeap    = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE slotDescCpuBase      = {}; // kGiDescriptorsPerFrameSlot (204) contiguous descriptors
    D3D12_GPU_DESCRIPTOR_HANDLE slotDescGpuBase      = {};
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessTexTable     = {}; // space1 t0[]
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessVbTable      = {}; // space2 t0[]
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessIbTable      = {}; // space3 t0[]
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessTriMatTable  = {}; // space4 t0[]

    // RayScene & DirectLight GPU buffers (in NON_PIXEL_SHADER_RESOURCE)
    ID3D12Resource* instancesRes    = nullptr;
    uint32_t        instanceCount   = 0u;
    ID3D12Resource* materialsRes    = nullptr;
    uint32_t        materialCount   = 0u;
    ID3D12Resource* blendMetasRes   = nullptr;
    uint32_t        blendMetaCount  = 0u;
    ID3D12Resource* matOverridesRes = nullptr;
    uint32_t        matOverrideCount = RT_MAX_MATERIAL_OVERRIDES;
    ID3D12Resource* lightsRes       = nullptr;
    uint32_t        lightCount      = 0u;

    // HDRI Sky resources (in NON_PIXEL_SHADER_RESOURCE)
    ID3D12Resource* envMapLightingRes   = nullptr; // Texture2D (sun-subtracted EnvMap_Lighting)
    ID3D12Resource* envMarginalCdfRes   = nullptr; // Buffer<float> (R32_FLOAT, H+1 or H elements)
    ID3D12Resource* envConditionalCdfRes = nullptr;// Texture2D<float> (W x H R32_FLOAT)
    ID3D12Resource* envDiffuseSh9Res    = nullptr; // StructuredBuffer<float4>[7] (Sloan L2 SH9)

    // Current & previous G-Buffer textures (in NON_PIXEL_SHADER_RESOURCE)
    ID3D12Resource* gbufDepthRes        = nullptr;
    ID3D12Resource* gbufNormalRoughRes  = nullptr;
    ID3D12Resource* gbufDiffuseAoRes    = nullptr;
    ID3D12Resource* gbufMatMetaNgRes    = nullptr;
    ID3D12Resource* gbufMotionVecRes    = nullptr;
    ID3D12Resource* prevGbufDepthRes    = nullptr;
    ID3D12Resource* prevGbufNormRoughRes = nullptr;
    ID3D12Resource* prevGbufMatMetaRes  = nullptr;

    // Optional SRV format overrides (leave UNKNOWN to auto-resolve typeless -> typed formats)
    DXGI_FORMAT gbufDepthSrvFormat = DXGI_FORMAT_UNKNOWN;

    // Dynamic per-frame toggles
    bool windRefitActive = false;
    bool forceCacheClear = false;
    uint32_t livePathBounces = 6u;
    bool pathTraced      = false; // Live path tracing: full bounce paths instead of ReSTIR GI with the light cache
    bool skipAirAmbient  = false; // Per-frame 0-ms AirAmbient skip when Volumetrics/Smoke/Rain/Debris are inactive
};

struct RtGiOfflineBatch {
    uint32_t batchStart        = 0u;    // First spp index in this batch
    uint32_t batchCount        = 4u;    // TDR-safe 2-4 spp per submit
    uint32_t maxBounces        = 6u;    // Clamped to [2..8]
    bool     useTerminalSharc  = true;  // Close path at bounce >= 4 via SHaRC
    // Optional caller-owned RGBA32F output UAV (if null, writes to internal OfflineAccumResource())
    ID3D12Resource*       overrideOutputUav         = nullptr;
    D3D12_RESOURCE_STATES overrideOutputStateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES overrideOutputStateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
};

struct RtGiVramStats {
    uint64_t sharcBytes           = 0;
    uint64_t airAmbientBytes      = 0;
    uint64_t restirReservoirBytes = 0;
    uint64_t rtgiOutputBytes      = 0;
    uint64_t offlineAccumBytes    = 0;
    uint64_t cbUploadBytes        = 0;

    uint64_t TotalBytes() const noexcept {
        return sharcBytes + airAmbientBytes + restirReservoirBytes +
               rtgiOutputBytes + offlineAccumBytes + cbUploadBytes;
    }
};

// ----------------------------------------------------------------------------
// RtGlobalIllum — DXR 1.1 RTGI Subsystem
// ----------------------------------------------------------------------------
class RtGlobalIllum {
public:
    RtGlobalIllum() = default;
    ~RtGlobalIllum();

    RtGlobalIllum(const RtGlobalIllum&) = delete;
    RtGlobalIllum& operator=(const RtGlobalIllum&) = delete;

    // Initializes root signature, compute PSOs, persistent SHaRC buffers, Air Ambient 3D
    // ping-pong volumes, and optional Sync A 512x96 RGBA16F SHARED_NTHANDLE Texture2D.
    bool Initialize(
        ID3D12Device5* d3d12Device,
        ID3D11Device* d3d11Device,
        const RtGiConfig& config,
        const RtGiShaderBytecode* overrideBytecodes = nullptr,
        std::string* errorOut = nullptr);

    // Resizes / reconfigures resolution-dependent ReSTIR GI and offline accumulation targets.
    // Releases ReSTIR reservoir buffers (0 MiB) when qualityMode == RT_QUALITY_OFFLINE.
    bool EnsureResolution(
        uint32_t width,
        uint32_t height,
        uint32_t qualityMode,
        bool halfResInteractive,
        std::string* errorOut = nullptr);

    // Updates runtime tunable parameters without reallocating SHaRC or Air Ambient volumes.
    void UpdateConfig(const RtGiConfig& config);

    // Schedules full SHaRC clear and resets temporal history on map transitions.
    void OnMapChanged();

    // Manually triggers the 10-frame fast-converge ramp (also auto-triggered via frame.modeAndFlags.z).
    void NotifyLightingDirty(uint32_t dirtyFlags);

    // Releases all GPU and D3D11 interop resources (caller must drain GPU queue first).
    void Shutdown();

    // Records Sync A interactive RTGI pass sequence:
    //   [CacheClearCS] -> CacheUpdateCS -> CacheResolveCS ->
    //   AirAmbientUpdateCS -> AirAmbientFillAndPackCS -> CopyResource(airShared) ->
    //   RtgiInitialTraceCS -> RtgiTemporalReuseCS -> [RtgiSpatialReuseCS] -> RtgiResolveUpsampleCS
    bool ExecuteSyncA(
        ID3D12GraphicsCommandList4* cmd,
        uint32_t ringSlot,
        const RtGiInputs& inputs,
        std::string* errorOut = nullptr);

    // Warms up SHaRC & Air Ambient L1 SH volume before offline path-traced accumulation batches.
    bool ExecuteOfflineCacheWarmup(
        ID3D12GraphicsCommandList4* cmd,
        uint32_t ringSlot,
        const RtGiInputs& inputs,
        uint32_t warmupPasses = 1u,
        std::string* errorOut = nullptr);

    // Records one TDR-safe 2-4 spp batch of RtgiOfflinePathTraceCS into RGBA32F output.
    bool ExecuteOfflineBatch(
        ID3D12GraphicsCommandList4* cmd,
        uint32_t ringSlot,
        const RtGiInputs& inputs,
        const RtGiOfflineBatch& batch,
        std::string* errorOut = nullptr);

    // ------------------------------------------------------------------------
    // Consumer Getters (NRD RELAX / RtSvgf / RtReflections / RtVolumetrics / Stage D)
    // ------------------------------------------------------------------------
    ID3D12Resource* DiffuseRadianceHitDistResource() const { return m_rtgiOut.Get(); }     // Full-res RGBA16F (IN_DIFF_RADIANCE_HITDIST)
    ID3D12Resource* OfflineAccumResource() const           { return m_offlineAccum.Get(); }// Full-res RGBA32F

    ID3D12Resource* SharcKeysBuffer() const                { return m_sharcKeys.Get(); }
    ID3D12Resource* SharcResolvedBuffer() const            { return m_sharcResolved.Get(); }
    ID3D12Resource* SharcMetaBuffer() const                { return m_sharcMeta.Get(); }
    uint32_t        SharcSlotCount() const                 { return m_sharcSlotCount; }
    uint32_t        SharcSlotMask() const                  { return m_sharcSlotCount > 0u ? (m_sharcSlotCount - 1u) : 0u; }
    RtFloat4        CurrentSharcParams() const             { return m_lastSharcParams; }

    // Finalized 32x32x16 RGBA16F Air Ambient L1 SH volumes (in NON_PIXEL_SHADER_RESOURCE after Sync A)
    ID3D12Resource* AirAmbientShRResource() const          { return m_airSh[0][0].Get(); }
    ID3D12Resource* AirAmbientShGResource() const          { return m_airSh[0][1].Get(); }
    ID3D12Resource* AirAmbientShBResource() const          { return m_airSh[0][2].Get(); }
    ID3D12Resource* AirAmbientAtlasPrivateResource() const { return m_airAtlasPrivate.Get(); }
    ID3D12Resource* AirAmbientSharedD3D12Resource() const  { return m_airAtlasSharedD3D12.Get(); }
    ID3D11Texture2D* AirAmbientSharedD3D11Texture() const  { return m_airAtlasSharedD3D11.Get(); }
    ID3D11ShaderResourceView* AirAmbientSharedD3D11Srv() const { return m_airAtlasSharedSrv.Get(); }

    // Volume transform helpers matching RtAirAmbientVolumeDesc in RtVolumetrics.h
    RtFloat4 AirAmbientOriginAndPitch() const;
    RtFloat4 AirAmbientOriginAndInvPitch() const;
    RtFloat4 AirAmbientExtentAndValid() const;

    RtGiVramStats VramStats() const { return m_vramStats; }
    static RtGiVramStats EstimateVram(
        uint32_t width,
        uint32_t height,
        uint32_t qualityMode,
        bool halfResInteractive,
        uint32_t sharcSlotCount = kSharcDefaultSlotCount);

    bool     IsInitialized() const      { return m_initialized; }
    bool     HasOfflinePso() const      { return m_offlinePathTracePso != nullptr; }
    bool     HasValidAirAmbient() const { return m_airHistoryValid; }
    bool     IsOfflineMode() const      { return m_qualityMode == RT_QUALITY_OFFLINE; }
    uint32_t Width() const              { return m_width; }
    uint32_t Height() const             { return m_height; }
    uint32_t GiWidth() const            { return m_giWidth; }
    uint32_t GiHeight() const           { return m_giHeight; }
    const RtGiConfig& Config() const    { return m_config; }

private:
    struct RingUploadSlot {
        Microsoft::WRL::ComPtr<ID3D12Resource> frameCbUpload; // 768 B (256-aligned for 560 B RtLightingFrameParams)
        Microsoft::WRL::ComPtr<ID3D12Resource> hdriCbUpload;  // 256 B (256-aligned for 160 B HdriLightingParams)
        Microsoft::WRL::ComPtr<ID3D12Resource> passCbUpload;  // kGiMaxPassCbsPerFrame * 512 B
        uint8_t* frameCbMapped = nullptr;
        uint8_t* hdriCbMapped  = nullptr;
        uint8_t* passCbMapped  = nullptr;
        uint32_t nextPassCbIdx = 0u;
    };

    bool CreateRootSignature(std::string* errorOut);
    bool CreatePipelines(const RtGiShaderBytecode& codes, std::string* errorOut);
    bool CreatePersistentResources(ID3D11Device* d3d11Device, std::string* errorOut);
    bool CreateSharedAirAtlas(ID3D11Device* d3d11Device, std::string* errorOut);
    bool CreateUploadRings(std::string* errorOut);
    void RecomputeVramStats();

    void BindCommonRootAndTables(
        ID3D12GraphicsCommandList4* cmd,
        const RtGiInputs& inputs,
        D3D12_GPU_VIRTUAL_ADDRESS frameCbVa,
        D3D12_GPU_VIRTUAL_ADDRESS hdriCbVa,
        D3D12_GPU_VIRTUAL_ADDRESS passCbVa,
        uint32_t subSliceIndex) const;

    void WriteSubSliceDescriptors(
        const RtGiInputs& inputs,
        uint32_t subSliceIndex,
        bool bindSharcSrvs,
        bool bindSharcUavs,
        int airSrvSet,
        int airUavSet,
        bool bindAirAtlasUav,
        int reservoirSrvSlot,
        int reservoirUavSlot,
        ID3D12Resource* rtgiOutUavRes,
        DXGI_FORMAT rtgiOutUavFmt) const;

    void ResolveCbAddresses(
        uint32_t ringSlot,
        const RtGiInputs& inputs,
        const RtGiPassParams& passParams,
        D3D12_GPU_VIRTUAL_ADDRESS& outFrameVa,
        D3D12_GPU_VIRTUAL_ADDRESS& outHdriVa,
        D3D12_GPU_VIRTUAL_ADDRESS& outPassVa);

    D3D12_GPU_VIRTUAL_ADDRESS UploadPassParams(uint32_t ringSlot, const RtGiPassParams& passParams);

    RtGiPassParams BuildPassParams(
        const RtGiInputs& inputs,
        uint32_t spatialPassIdx,
        uint32_t offlineBatchStart,
        uint32_t offlineBatchCount,
        uint32_t offlineMaxBounces,
        bool offlineUseTermCache) const;

    void AdvanceDirtyRamp(uint32_t dirtyFlags);
    void UpdateAirOriginForCamera(const RtFloat3& camPos, bool cameraCut);

    bool RecordSharcAndAirPasses(
        ID3D12GraphicsCommandList4* cmd,
        uint32_t ringSlot,
        const RtGiInputs& inputs,
        bool runCacheClear,
        bool runAirAmbient,
        D3D12_GPU_VIRTUAL_ADDRESS frameVa,
        D3D12_GPU_VIRTUAL_ADDRESS hdriVa,
        D3D12_GPU_VIRTUAL_ADDRESS passVa);

    Microsoft::WRL::ComPtr<ID3D12Device5>       m_device;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;

    // 10 Compute PSOs (RtSharcCache: 3, RtAirAmbient: 2, RtRestirGi: 5)
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_sharcClearPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_sharcUpdatePso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_sharcResolvePso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_airUpdatePso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_airFillAndPackPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_restirInitialPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_restirTemporalPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_restirSpatialPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_restirResolvePso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_offlinePathTracePso;

    // Persistent SHaRC spatial hash buffers (default 2M slots = 72.0 MiB)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sharcKeys;     // uint2[N]     (16 MiB)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sharcAccum;    // uint[4*N]    (32 MiB)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sharcResolved; // uint2[N]     (16 MiB)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sharcMeta;     // uint[N]      ( 8 MiB)

    // Mid-Air L1 SH Ambient 32x32x16 RGBA16F ping-pong sets (0 = finalized, 1 = raw scratch)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_airSh[2][3];
    Microsoft::WRL::ComPtr<ID3D12Resource> m_airAtlasPrivate;     // 512x96 RGBA16F UAV
    Microsoft::WRL::ComPtr<ID3D12Resource> m_airAtlasSharedD3D12; // 512x96 RGBA16F SHARED_NTHANDLE
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_airAtlasSharedD3D11;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_airAtlasSharedSrv;

    // Resolution-dependent ReSTIR GI (2-buffer ping-pong) & output targets
    Microsoft::WRL::ComPtr<ID3D12Resource> m_reservoirs[2]; // 32 B/px * giW * giH * 2 (released in Offline)
    Microsoft::WRL::ComPtr<ID3D12Resource> m_rtgiOut;       // Full-res RGBA16F IN_DIFF_RADIANCE_HITDIST
    Microsoft::WRL::ComPtr<ID3D12Resource> m_offlineAccum;  // Full-res RGBA32F (allocated in Offline)

    RingUploadSlot m_ringSlots[RT_FRAME_RING_SLOTS]{};

    // Tracked D3D12 resource states (guarantees zero mismatched transitions)
    D3D12_RESOURCE_STATES m_sharcState            = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES m_airState[2]           = {D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    D3D12_RESOURCE_STATES m_airAtlasPrivateState  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES m_reservoirState[2]     = {D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    D3D12_RESOURCE_STATES m_rtgiOutState          = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES m_offlineAccumState     = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    RtGiConfig    m_config{};
    RtGiVramStats m_vramStats{};
    RtFloat4      m_lastSharcParams{};
    RtFloat3      m_airOrigin{};
    RtFloat3      m_prevAirOrigin{};

    uint32_t m_descSize             = 0u;
    uint32_t m_sharcSlotCount       = kSharcDefaultSlotCount;
    uint32_t m_width                = 0u;
    uint32_t m_height               = 0u;
    uint32_t m_giWidth              = 0u;
    uint32_t m_giHeight             = 0u;
    uint32_t m_qualityMode          = RT_QUALITY_BALANCED;
    uint32_t m_reservoirHistorySlot = 0u;
    uint32_t m_dirtyRampRemaining   = 0u;
    bool     m_halfResActive        = true;
    bool     m_initialized          = false;
    bool     m_pendingCacheClear    = true;
    bool     m_pendingTemporalReset = true;
    bool     m_reservoirsStale      = false; // Path tracing skipped the reservoirs since they were last written
    bool     m_airHistoryValid      = false;
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_GLOBAL_ILLUM_H
