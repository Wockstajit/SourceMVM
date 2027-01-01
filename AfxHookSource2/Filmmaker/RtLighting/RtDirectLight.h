#pragma once
#ifndef AFX_RT_DIRECT_LIGHT_H
#define AFX_RT_DIRECT_LIGHT_H

// ============================================================================
// RtDirectLight.h — Independent Direct Lighting, DXR Sun Shadows & ReSTIR DI
//
// Bridges:
//   - Map light entities (Relight::Scene::lights: omni/omni2/spot/rect/barn/hooded)
//   - RelightLightEditor on/off & per-light artist overrides
//   - Studio lights (Environment::Scene::objects: point/spot/area as true rect area!)
//   - Artist-authored emissive doorway portals & bounce cards
//   - Transient gameplay VFX emitters (muzzle flash, molotov, explosion, C4)
//
// Executes in DX12 Pass 1 (Sync A, post-opaque+viewmodel, pre-MBOIT/glass):
//   1. Uploads UnifiedLight[<=2048] + LightAuxData + prevToCurr temporal remap
//   2. Builds Screen-Space Cluster Grid (64x64px x 32 Z) + World Light Grid (32x32x16) + VM Nearby List
//   3. Dispatches RtDirectSun.hlsl (TraceDirectSun + optional FilterDirectSunFallback)
//      -> NRD SIGMA IN_PENUMBRA (R16F), IN_TRANSLUCENCY (RGBA8), Sync A sunVisOut (R16F)
//   4. Dispatches RtRestirDi.hlsl (RestirDiInitial -> RestirDiTemporalSpatial -> RestirDiFinalShade)
//      -> Full-res demodulated DirectDiffuse (RGBA16F) + DirectSpecular (RGBA16F)
//
// CMake DXC bytecode header conventions (auto-detected via __has_include):
//   - RtDirectSunTraceBytecode.h          -> g_RtDirectSunTrace          (-E TraceDirectSun)
//   - RtDirectSunFilterFallbackBytecode.h -> g_RtDirectSunFilterFallback (-E FilterDirectSunFallback)
//   - RtRestirDiClearGridsBytecode.h      -> g_RtRestirDiClearGrids      (-E ClearLightGrids)
//   - RtRestirDiBinLightsBytecode.h       -> g_RtRestirDiBinLights       (-E BinLightsToGrids)
//   - RtRestirDiInitialBytecode.h         -> g_RtRestirDiInitial         (-E RestirDiInitial)
//   - RtRestirDiTemporalSpatialBytecode.h -> g_RtRestirDiTemporalSpatial (-E RestirDiTemporalSpatial)
//   - RtRestirDiFinalShadeBytecode.h      -> g_RtRestirDiFinalShade      (-E RestirDiFinalShade)
// ============================================================================

#include "RtLightingAbi.h"
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4458) // legacy EnvironmentFootprintMath.h member shadowing
#endif
#include "../Environment/EnvironmentScene.h"
#include "../Relight/RelightMath.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <d3d12.h>
#include <wrl/client.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker::RtLighting {

inline constexpr uint32_t kRtMaxUnifiedLights      = 2048u;
inline constexpr uint32_t kRtScreenTileSize        = 64u;
inline constexpr uint32_t kRtScreenZSlices         = 32u;
inline constexpr uint32_t kRtClusterStrideU32      = 32u; // 31 lights + 1 count per screen cluster (prevents InterlockedAdd overflow flicker)
inline constexpr uint32_t kRtWorldGridX            = 32u;
inline constexpr uint32_t kRtWorldGridY            = 32u;
inline constexpr uint32_t kRtWorldGridZ            = 16u;
inline constexpr uint32_t kRtWorldCellStrideU32    = 16u;
inline constexpr uint32_t kRtVmNearbyStrideU32     = 64u;
inline constexpr uint32_t kRtDirectDescPerSlot     = 72u; // Contiguous descriptors required per ring slot in unified heap (66 used)
inline constexpr float    kRtDefaultWorldCellSize  = 128.0f;

// 16 B auxiliary light metadata matching LightAuxData in RtRestirDi.hlsl
struct RtLightAuxData {
    float    housingClearance = 1.0f;
    float    softX            = 0.0f;
    float    softY            = 0.0f;
    uint32_t stableHash16Pad  = 0u;
};
static_assert(sizeof(RtLightAuxData) == 16, "RtLightAuxData ABI must match HLSL");

// 24 B ReSTIR DI reservoir matching DiReservoir in RtRestirDi.hlsl
struct RtDiReservoirGpu {
    uint32_t lightIdAndHash = 0xFFFFu;
    uint32_t sampleUvPacked = 0u;
    float    weightSum      = 0.0f;
    float    targetPdf      = 0.0f;
    uint32_t mAndFlags      = 0u;
    float    sampleDist     = 0.0f;
};
static_assert(sizeof(RtDiReservoirGpu) == 24, "RtDiReservoirGpu ABI must match HLSL");

// Per-light artist override extending RelightLightEditor beyond boolean on/off
struct RtLightOverride {
    std::string identity;
    bool     hasEnabled      = false;
    bool     enabled         = true;
    bool     hasColor        = false;
    RtFloat3 color           = {1.0f, 1.0f, 1.0f}; // sRGB 0..1
    float    intensityScale  = 1.0f;
    float    rangeScale      = 1.0f;
    float    radiusOverride  = -1.0f; // >= 0 overrides sourceRadius
    float    sizeXOverride   = -1.0f; // >= 0 overrides rect half-width
    float    sizeYOverride   = -1.0f; // >= 0 overrides rect half-height
    bool     hasCastShadows  = false;
    bool     castShadows     = true;
    bool     doorwayPortal   = false;
    bool     twoSided        = false;
};

// Artist-placed emissive doorway portal / bounce card / strip emitter
struct RtEmissiveCard {
    std::string identity;
    bool     enabled       = true;
    RtFloat3 position      = {0.0f, 0.0f, 0.0f};
    RtFloat3 angles        = {0.0f, 0.0f, 0.0f}; // Source pitch/yaw/roll
    RtFloat3 color         = {1.0f, 0.9f, 0.75f}; // sRGB 0..1
    float    intensity     = 10.0f;
    float    range         = 512.0f;
    float    halfWidth     = 32.0f;
    float    halfHeight    = 48.0f;
    float    softX         = 0.2f;
    float    softY         = 0.2f;
    bool     castsShadows  = true;
    bool     doorwayPortal = true;
    bool     twoSided      = false;
};

// CPU-side compiled light batch ready for GPU upload
struct RtUnifiedLightBatch {
    std::vector<UnifiedLight>   lights;
    std::vector<RtLightAuxData> aux;
    std::vector<uint32_t>       stableIds;
};

// Deterministic stable light ID hash (FNV-1a 32-bit, low 16 bits packed in RtLightAuxData)
uint32_t RtComputeStableLightId(const std::string& identity, const RtFloat3& pos, uint32_t type);

// Translates & merges map lights, RelightLightEditor overrides, Environment studio lights,
// emissive doorway/bounce cards, and transient VFX emitters into a unified GPU batch.
// includeBounceOnly: preserves CS2 directlight=0 GI fill portals tagged RT_LIGHT_FLAG_INDIRECT_ONLY
//   (skipped by direct DI, consumed by SHaRC/RTGI for interior bounce fill).
// mapLightPowerScale: global intensity multiplier for authored map lights (default 1.0).
void BuildUnifiedLightBatch(
    const Relight::Scene& relightScene,
    const Environment::Scene& envScene,
    double demoTime,
    const std::vector<RtLightOverride>& overrides,
    const std::vector<RtEmissiveCard>& emissiveCards,
    RtUnifiedLightBatch& outBatch,
    bool includeBounceOnly = true,
    float mapLightPowerScale = 1.0f);

// Builds previous-frame light index -> current-frame light index remap for ReSTIR DI temporal reuse.
void BuildPrevToCurrLightRemap(
    const std::vector<uint32_t>& prevStableIds,
    const std::vector<uint32_t>& currStableIds,
    std::vector<uint32_t>& outRemap);

// Memory budget helper matching #49 §6A master table (returns bytes)
struct RtDirectLightVramEstimate {
    uint64_t lightAndGridBytes = 0;
    uint64_t sunSigmaBytes     = 0;
    uint64_t restirDiBytes     = 0;
    uint64_t totalBytes        = 0;
};
RtDirectLightVramEstimate EstimateDirectLightVram(uint32_t width, uint32_t height, bool fullResDi);

// Shader bytecode override spans (optional; auto-filled from DXC headers when compiled via CMake)
struct RtBytecodeSpan {
    const void* data = nullptr;
    size_t      size = 0;
};

struct RtDirectLightBytecodes {
    RtBytecodeSpan directSunTrace;
    RtBytecodeSpan directSunFilterFallback;
    RtBytecodeSpan clearLightGrids;
    RtBytecodeSpan binLightsToGrids;
    RtBytecodeSpan restirDiInitial;
    RtBytecodeSpan restirDiTemporalSpatial;
    RtBytecodeSpan restirDiFinalShade;
};

// Per-frame DX12 inputs supplied by RtDxrContext / RtRayScene / RtGBuffer / RtMaterialOverride
struct RtDirectLightDispatchDesc {
    RtLightingFrameParams frame{};
    HdriLightingParams    hdri{};

    // Acceleration structure & bindless descriptor tables (from RtRayScene)
    D3D12_GPU_VIRTUAL_ADDRESS    tlasGpuVa            = 0;
    ID3D12DescriptorHeap*        shaderVisibleHeap    = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE  passDescCpuBase      = {}; // kRtDirectDescPerSlot contiguous descriptors in shaderVisibleHeap
    D3D12_GPU_DESCRIPTOR_HANDLE  passDescGpuBase      = {}; // matching GPU handle in shaderVisibleHeap
    D3D12_GPU_DESCRIPTOR_HANDLE  bindlessTexTable     = {}; // space1 t0[]
    D3D12_GPU_DESCRIPTOR_HANDLE  bindlessVbTable      = {}; // space2 t0[]
    D3D12_GPU_DESCRIPTOR_HANDLE  bindlessIbTable      = {}; // space3 t0[]
    D3D12_GPU_DESCRIPTOR_HANDLE  bindlessTriMatTable  = {}; // space4 t0[]

    // Per-frame G-Buffer & RayScene GPU resources (in NON_PIXEL_SHADER_RESOURCE state)
    ID3D12Resource* depthRes           = nullptr;
    ID3D12Resource* normalRoughnessRes = nullptr;
    ID3D12Resource* matMetaNgRes       = nullptr;
    ID3D12Resource* diffuseAoRes        = nullptr;
    ID3D12Resource* specF0MetalRes      = nullptr;
    ID3D12Resource* coatNormalWeightRes = nullptr; // RtMaterialOverride u3: float4(coatNormal.xyz, coatWeight)
    ID3D12Resource* coatRoughF0AnisoRes = nullptr; // RtMaterialOverride u4: float4(coatRough, coatF0, modAniso, puddleMask)
    ID3D12Resource* sssParamsRes        = nullptr;
    ID3D12Resource* motionVectorsRes   = nullptr;
    ID3D12Resource* prevDepthRes       = nullptr;
    ID3D12Resource* prevMatMetaNgRes   = nullptr;
    ID3D12Resource* instancesRes       = nullptr;
    ID3D12Resource* materialsRes       = nullptr;
    uint32_t        instanceCount      = 0u;
    uint32_t        materialCount      = 0u;

    // Quality & mode controls
    bool     enableSunTrace            = true;   // false -> 0.00 ms sun trace/filter (Hybrid / Eevee)
    bool     enableLocalLights         = true;   // false -> 0.00 ms local DI shade (still bins WorldLightGrid)
    bool     previewLamps              = false;  // Select two strongest lamps and importance-sample the rest
    bool     pathTracedLamps           = false;  // Live: sample every nearby lamp over its full size (offline light loop)
    uint32_t sunSamples                = 1u;     // 1 interactive (when SVGF active / Perf), 4-16 offline
    float    sunSoftnessScale          = 1.0f;
    float    sunMaxRayDist             = 16384.0f;
    float    biasScale                 = 1.0f;
    float    backlitSssStrength        = 1.0f;
    bool     fullResDi                 = false;  // false = Half-Res Balanced default (#49)
    bool     enableParticleShadows     = false;
    bool     enableStainedGlass        = true;
    bool     nrdOctNormalEncoding      = false;  // false = RGBA16F (xyz=signed N, w=rough) from RtGBuffer/RtMaterialOverride; true = R10G10B10A2_UNORM NRD oct
    bool     enableDiTemporal          = true;
    bool     enableDiSpatial           = true;
    bool     useFractionalSunVisibility = false; // DLSS consumes averaged RGB transmittance
    bool     useExternalSigmaDenoiser  = false;  // true -> skip internal fallback filter, NRD SIGMA denoises
    uint32_t diInitialCandidates       = 8u;
    uint32_t diSpatialNeighbors        = 4u;
    float    diSpatialRadiusPx         = 16.0f;
    uint32_t diMaxTemporalM            = 20u;
    uint32_t interactiveHeroLights     = 0u;     // 0 = auto from qualityPreset (Perf=1, Balanced=2, High=4); 1..4 explicit
    uint32_t offlineHeroLights         = 4u;
    float    lampSoftnessScale         = 1.0f;   // scales local point/spot bulb shadow-disk radius (0..5)
    float    clusterZNear              = 4.0f;
    float    clusterZFar               = 8192.0f;
};

// Direct Lighting DX12 Pass Manager (Sync A)
class RtDirectLightPass {
public:
    RtDirectLightPass() = default;
    ~RtDirectLightPass();

    RtDirectLightPass(const RtDirectLightPass&) = delete;
    RtDirectLightPass& operator=(const RtDirectLightPass&) = delete;

    bool Initialize(ID3D12Device5* device, const RtDirectLightBytecodes* overrides = nullptr, std::string* errorOut = nullptr);
    void Shutdown();

    bool EnsureResolution(uint32_t width, uint32_t height, bool fullResDi, std::string* errorOut = nullptr);

    // Uploads current-frame unified light batch into ring slot [0..RT_FRAME_RING_SLOTS-1].
    bool UploadLightBatch(uint32_t ringSlot, const RtUnifiedLightBatch& batch, std::string* errorOut = nullptr);

    // Lightweight upload-only path for Raster + GI (Eevee) & Hybrid modes where direct sun/local
    // shading is disabled (0.00 ms rays) while SHaRC/RTGI (and optionally Reflections/Volumetrics
    // via binWorldGrid=true) still consume live UnifiedLights (+ WorldLightGrid).
    // Resource state contract: UnifiedLightsBuffer, LightAuxBuffer, WorldLightGridBuffer,
    // ScreenClusterBuffer, VmNearbyLightsBuffer start and end in D3D12_RESOURCE_STATE_COMMON.
    bool RecordUploadLightsOnly(
        ID3D12GraphicsCommandList4* cmd,
        uint32_t ringSlot,
        bool binWorldGrid = false,
        const RtDirectLightDispatchDesc* gridDesc = nullptr,
        std::string* errorOut = nullptr);

    // Records light-grid binning, DXR direct sun, and ReSTIR DI into DX12 Pass 1 (Sync A).
    //
    // DX12 Resource State Contract (entry & exit of RecordSyncA):
    //   - Input G-Buffer & RayScene SRVs (desc.*Res): D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
    //   - Shared light/grid buffers (UnifiedLightsBuffer, LightAuxBuffer, WorldLightGridBuffer,
    //     ScreenClusterBuffer, VmNearbyLightsBuffer): D3D12_RESOURCE_STATE_COMMON on entry & exit
    //     (implicit promotion to NON_PIXEL_SHADER_RESOURCE for downstream compute passes).
    //   - Output 2D textures (InPenumbraTexture, InTranslucencyTexture, SunVisOutTexture,
    //     DirectDiffuseTexture, DirectSpecularTexture): D3D12_RESOURCE_STATE_UNORDERED_ACCESS on entry & exit.
    bool RecordSyncA(
        ID3D12GraphicsCommandList4* cmd,
        uint32_t ringSlot,
        const RtDirectLightDispatchDesc& desc,
        std::string* errorOut = nullptr);

    // Output & shared-grid getters (for NRD/SVGF, RTGI, Reflections, Volumetrics, Sync A export)
    ID3D12Resource* UnifiedLightsBuffer() const { return m_lightsGpu.Get(); }
    ID3D12Resource* LightAuxBuffer() const { return m_auxGpu.Get(); }
    ID3D12Resource* WorldLightGridBuffer() const { return m_worldGridGpu.Get(); }
    ID3D12Resource* ScreenClusterBuffer() const { return m_screenClustersGpu.Get(); }
    ID3D12Resource* VmNearbyLightsBuffer() const { return m_vmNearbyGpu.Get(); }

    ID3D12Resource* InPenumbraTexture() const { return m_inPenumbra.Get(); }       // R16_FLOAT (SVGF/SIGMA)
    ID3D12Resource* InTranslucencyTexture() const { return m_inTranslucency.Get(); } // R8G8B8A8_UNORM (SVGF/SIGMA)
    ID3D12Resource* SunVisOutTexture() const { return m_sunVisOut.Get(); }         // R16_FLOAT (Sync A smoke/particles)
    ID3D12Resource* DirectDiffuseTexture() const { return m_directDiffuse.Get(); } // RGBA16F (demodulated diffuse + SSS)
    ID3D12Resource* DirectSpecularTexture() const { return m_directSpecular.Get(); } // RGBA16F (GGX + clearcoat)
    ID3D12Resource* SunUnshadowedHdrTexture() const { return m_sunUnshadowedHdr.Get(); } // RGBA16F (unshadowed linear sun HDR for post-SVGF modulation)
    bool            DeferredSunShadowModulation() const { return m_deferSunShadowMod; }

    uint32_t ActiveLightCount() const { return m_activeLightCount; }
    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }
    bool     FullResDi() const { return m_fullResDi; }
    bool     Ready() const { return m_initialized; }
    uint64_t AllocatedVramBytes() const { return m_allocatedVramBytes; }

    RtFloat4 WorldGridOriginAndSize() const { return m_lastWorldGridOriginAndSize; }

private:
    struct RingSlot {
        Microsoft::WRL::ComPtr<ID3D12Resource> lightsUpload;
        Microsoft::WRL::ComPtr<ID3D12Resource> auxUpload;
        Microsoft::WRL::ComPtr<ID3D12Resource> remapUpload;
        Microsoft::WRL::ComPtr<ID3D12Resource> sunCbUpload;
        Microsoft::WRL::ComPtr<ID3D12Resource> diCbUpload;
        uint32_t lightCount = 0u;
    };

    bool CreateRootSignatures(std::string* errorOut);
    bool CreatePipelines(const RtDirectLightBytecodes& codes, std::string* errorOut);
    bool CreateStaticLightBuffers(std::string* errorOut);
    bool CreateBuffer(uint64_t bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES initialState,
                      D3D12_RESOURCE_FLAGS flags, Microsoft::WRL::ComPtr<ID3D12Resource>& out,
                      std::string* errorOut);
    bool CreateTexture2D(uint32_t w, uint32_t h, DXGI_FORMAT fmt, D3D12_RESOURCE_STATES initialState,
                         D3D12_RESOURCE_FLAGS flags, Microsoft::WRL::ComPtr<ID3D12Resource>& out,
                         std::string* errorOut);

    Microsoft::WRL::ComPtr<ID3D12Device5>        m_device;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  m_sunRootSig;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  m_diRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  m_sunTracePso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  m_sunFilterPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  m_clearGridsPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  m_binLightsPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  m_diInitialPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  m_diTempSpatialPso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  m_diFinalShadePso;

    // Pass-local descriptor heap (CPU staging copied or directly bound when external bindless isn't merged)
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_localHeap;
    uint32_t m_descSize = 0u;

    RingSlot m_slots[RT_FRAME_RING_SLOTS]{};

    // GPU default light & grid buffers
    Microsoft::WRL::ComPtr<ID3D12Resource> m_lightsGpu;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_auxGpu;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_remapGpu;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_worldGridGpu;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_vmNearbyGpu;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_screenClustersGpu;

    // Resolution-dependent targets
    Microsoft::WRL::ComPtr<ID3D12Resource> m_inPenumbra;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_inTranslucency;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sunVisRaw;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sunVisOut;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_directDiffuse;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_directSpecular;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sunUnshadowedHdr;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_reservoirs[2]; // Ping-pong temporal reservoirs
    Microsoft::WRL::ComPtr<ID3D12Resource> m_reservoirTemp; // Intermediate RIS -> Temporal/Spatial

    std::vector<uint32_t> m_prevStableIds;
    std::vector<uint32_t> m_remapScratch;

    uint32_t m_width              = 0u;
    uint32_t m_height             = 0u;
    uint32_t m_diWidth            = 0u;
    uint32_t m_diHeight           = 0u;
    uint32_t m_screenTilesX       = 0u;
    uint32_t m_screenTilesY       = 0u;
    uint32_t m_activeLightCount   = 0u;
    uint32_t m_reservoirHistory   = 0u;
    bool     m_fullResDi          = false;
    bool     m_initialized        = false;
    bool     m_hasHistory         = false;
    bool     m_deferSunShadowMod  = false;
    uint64_t m_allocatedVramBytes = 0u;
    RtFloat4 m_lastWorldGridOriginAndSize = {0.0f, 0.0f, 0.0f, kRtDefaultWorldCellSize};
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_DIRECT_LIGHT_H
