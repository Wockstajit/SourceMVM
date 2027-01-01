#pragma once
#ifndef AFX_RT_REFLECTIONS_H
#define AFX_RT_REFLECTIONS_H

// ============================================================================
// RtReflections.h — Ray-Traced Opaque, Dual-Lobe Wet & Sparse Glass Reflections
//                   + D3D11->D3D12 LRU Econ-Skin Shared Texture Atlas Bridge
//
// Implements #22 / #33 / #48 / #67 against RtLightingAbi.h:
//   - Sync A (Opaque/Wet Reflections):
//       BuildHiZCS -> ClassifyAndSsrCS -> PrepareIndirectCS ->
//       ExecuteIndirect(TraceReflectionsCS, RT_TRACE_REFLECTION_OPAQUE 0xEF) ->
//       [Denoiser: NRD ReBLUR / SVGF] -> ResolveReflectionsCS
//   - Sync B (Sparse Architectural Glass Reflections & Refraction):
//       ScanGlassTilesCS -> PrepareGlassIndirectCS ->
//       ExecuteIndirect(TraceAndCompositeGlassCS, 0xAF bounce-0 / 0xEF past pane)
//       (0 threadgroups / 0 ms early-out when zero glass tiles are present)
//   - g_dynTexAtlas:
//       2048x2048 RGBA8_UNORM_SRGB SHARED_NTHANDLE (16 MiB) + 256x256 private
//       D3D11 downsample UAV (0.25 MiB) LRU econ-skin texture bridge.
// ============================================================================

#include "RtLightingAbi.h"
#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Filmmaker::RtLighting {

// ----------------------------------------------------------------------------
// GPU-Shared Structs (Mirror RtReflections.hlsl & RtGlassPass.hlsl)
// ----------------------------------------------------------------------------
static constexpr uint32_t RT_REFL_FLAG_USE_SSR            = 1u << 0;
static constexpr uint32_t RT_REFL_FLAG_HALF_RES           = 1u << 1;
static constexpr uint32_t RT_REFL_FLAG_SHARC_ENABLED      = 1u << 2;
static constexpr uint32_t RT_REFL_FLAG_WRITE_VIRTUAL_MV   = 1u << 3;
static constexpr uint32_t RT_REFL_FLAG_WIND_REFIT_ACTIVE  = 1u << 4;
static constexpr uint32_t RT_REFL_FLAG_ALLOW_MIRROR_B2    = 1u << 5;
static constexpr uint32_t RT_REFL_FLAG_PARTICLE_SHADOWS   = 1u << 6;
static constexpr uint32_t RT_REFL_FLAG_USE_DENOISED_INPUT = 1u << 7;
static constexpr uint32_t RT_REFL_FLAG_WORLD_LIGHT_GRID   = 1u << 8;
static constexpr uint32_t RT_REFL_FLAG_IBL_ONLY           = 1u << 9;
static constexpr uint32_t RT_REFL_FLAG_PATH_TRACED        = 1u << 10;

static constexpr uint32_t RT_GLASS_FLAG_SHARC_ENABLED      = 1u << 0;
static constexpr uint32_t RT_GLASS_FLAG_WIND_REFIT_ACTIVE  = 1u << 1;
static constexpr uint32_t RT_GLASS_FLAG_ALLOW_GLASS_BOUNCE = 1u << 2;
static constexpr uint32_t RT_GLASS_FLAG_PARTICLE_SHADOWS   = 1u << 3;
static constexpr uint32_t RT_GLASS_FLAG_WRITE_DENOISE_BUF  = 1u << 4;
static constexpr uint32_t RT_GLASS_FLAG_DIRECT_COMPOSITE   = 1u << 5;
static constexpr uint32_t RT_GLASS_FLAG_WORLD_LIGHT_GRID   = 1u << 6;

struct RtReflectionRayItem {
    uint32_t word0 = 0u;
    uint32_t word1 = 0u;
};
static_assert(sizeof(RtReflectionRayItem) == 8, "RtReflectionRayItem must be 8 bytes");

struct RtDynMaterialMeta {
    RtFloat4 atlasUvRect{}; // xy = uv offset, zw = uv scale (zw == 0 => use meanAlbedo)
    RtFloat3 meanAlbedo{0.5f, 0.5f, 0.5f};
    uint32_t flags = 0u;    // bit0 = valid atlas tile, bit1 = emissive
};
static_assert(sizeof(RtDynMaterialMeta) == 32, "RtDynMaterialMeta must be 32 bytes");

struct RtSmokeVolume {
    RtFloat4 centerAndRadius{}; // xyz = world center, w = radius
    RtFloat4 colorAndDensity{}; // rgb = linear tint, w = extinction sigma_t
};
static_assert(sizeof(RtSmokeVolume) == 32, "RtSmokeVolume must be 32 bytes");

struct RtReflectionsPassParams {
    RtFloat4 roughnessParams{0.42f, 0.56f, 0.20f, 4096.0f}; // rFadeStart, rFadeEnd, vndfTrim, maxRayDist
    RtFloat4 environmentParams{1.0f, 0.0f, 0.0f, 0.0f}; // x = sky illumination gain
    RtFloat4 sharcParams{0.0f, 0.0f, 0.0f, 8.0f};           // xyz = sharcCameraPos, w = sharcBaseCellSize (s_0 = 8.0 HU, #50)
    RtFloat4 glassParams{1.52f, 1.5f, 0.04f, 1.0f};         // ior, thinSlabThickness, sharcBaseDist, specularIntensity
    RtUint4  hizAndQueue{0u, 0u, 0u, 0u};                   // srcW, srcH, dstW, dstH
    RtUint4  passFlags{0u, 1u, 0u, 0u};                     // RT_REFL_FLAG_*, maxBounces, sharcHashMask, dynMatCount
    RtUint4  dispatchMeta{1u, 0u, 28u, 1u};                 // hizMipCount, rayQueueCapacity, ssrMaxSteps, maxHitLocalShadows
    RtFloat4 sharcExtra{0.001f, 0.025f, 0.015f, 6.0f};      // pixelSpreadAngle, ssrThicknessScale, coatRoughFloor, envCubeMaxMip
    RtFloat4 worldGridOriginAndSize{0.0f, 0.0f, 0.0f, 0.0f}; // xyz = origin, w = cellSize (128 HU; <=0 disables grid)
};
static_assert(sizeof(RtReflectionsPassParams) == 144, "RtReflectionsPassParams must be 144 bytes");

struct RtGlassPassParams {
    RtFloat4 roughnessParams{0.40f, 0.60f, 0.10f, 4096.0f}; // rFadeStart, rFadeEnd, vndfTrim, maxRayDist
    RtFloat4 environmentParams{1.0f, 0.0f, 0.0f, 0.0f}; // x = sky illumination gain
    RtFloat4 sharcParams{0.0f, 0.0f, 0.0f, 8.0f};           // xyz = sharcCameraPos, w = sharcBaseCellSize (s_0 = 8.0 HU, #50)
    RtFloat4 glassParams{1.52f, 1.5f, 0.05f, 1.0f};         // ior, thinSlabThickness, glassF0, reflGain
    RtUint4  tileDims{0u, 0u, 0u, 0u};                      // tilesX, tilesY, maxTiles, asuint(sharcBaseDist)
    RtUint4  passFlags{0u, 1u, 0u, 0u};                     // RT_GLASS_FLAG_*, maxBounces, sharcHashMask, dynMatCount
    RtUint4  dispatchMeta{1u, 0u, 0u, 1u};                  // offlineSpp, passStage (0/1/2), histFlags (bit0=hasPrev), maxHitLocalShadows
    RtFloat4 sharcExtra{0.001f, 0.03f, 0.015f, 6.0f};       // pixelSpreadAngle, dustDiffuseGain, minGlassRough, envCubeMaxMip
    RtFloat4 worldGridOriginAndSize{0.0f, 0.0f, 0.0f, 0.0f}; // xyz = origin, w = cellSize (128 HU; <=0 disables grid)
};
static_assert(sizeof(RtGlassPassParams) == 144, "RtGlassPassParams must be 144 bytes");

// ----------------------------------------------------------------------------
// Precompiled DXIL Bytecode Input Contract (Generated by dxc.exe -T cs_6_5 -O3)
// ----------------------------------------------------------------------------
struct RtShaderBytecodeView {
    const void* data = nullptr;
    size_t size = 0;
    bool Valid() const { return data != nullptr && size > 0; }
};

struct RtReflectionsShaders {
    // From RtReflections.hlsl:
    RtShaderBytecodeView buildHiZCs;        // BuildHiZCS
    RtShaderBytecodeView classifyAndSsrCs;  // ClassifyAndSsrCS
    RtShaderBytecodeView prepareIndirectCs; // PrepareIndirectCS
    RtShaderBytecodeView traceReflCs;       // TraceReflectionsCS
    RtShaderBytecodeView resolveReflCs;     // ResolveReflectionsCS
    // From RtGlassPass.hlsl:
    RtShaderBytecodeView scanGlassTilesCs;     // ScanGlassTilesCS
    RtShaderBytecodeView prepareGlassIndirect; // PrepareGlassIndirectCS
    RtShaderBytecodeView traceCompositeGlass;  // TraceAndCompositeGlassCS
};

// ----------------------------------------------------------------------------
// D3D11 -> D3D12 LRU Econ-Skin Shared Texture Atlas Bridge (g_dynTexAtlas)
// 2048x2048 RGBA8_UNORM_SRGB SHARED_NTHANDLE (16 MiB) + 256x256 private UAV (0.25 MiB)
// ----------------------------------------------------------------------------
class RtDynTexAtlas {
public:
    static constexpr uint32_t kAtlasDim          = 2048u;
    static constexpr uint32_t kDownsampleUavDim  = 256u;
    static constexpr uint32_t kDefaultTileDim    = 128u; // 16x16 = 256 concurrent skin tiles
    static constexpr uint32_t kMaxUploadsPerFrame = 4u;  // Amortized first-encounter budget
    static constexpr uint32_t kMaxMaterialMeta   = 512u;

    RtDynTexAtlas();
    ~RtDynTexAtlas();
    RtDynTexAtlas(const RtDynTexAtlas&) = delete;
    RtDynTexAtlas& operator=(const RtDynTexAtlas&) = delete;

    bool Initialize(ID3D11Device* d3d11Device, ID3D12Device5* d3d12Device,
                    uint32_t tileDim, std::string& error);
    void Shutdown();
    void BeginFrame(uint64_t frameIndex);

    // Registers or touches a CS2 color-pass diffuse SRV on the D3D11 render thread.
    // On first encounter (up to kMaxUploadsPerFrame/frame), downsamples into the
    // 256x256 private UAV and copies into the allocated tile of g_dynTexAtlas.
    // Returns the material-meta index for RayInstanceInfo::uniformMatId (or RT_INVALID_INDEX).
    uint32_t RegisterOrAcquireDrawTexture(ID3D11DeviceContext* d3d11Ctx,
                                          ID3D11ShaderResourceView* diffuseSrv,
                                          const RtFloat3& fallbackMeanAlbedo,
                                          bool isEmissive);

    // Syncs dirty RtDynMaterialMeta entries into the DX12 UPLOAD ring slot before Sync A.
    void UploadMetaToD3D12(uint32_t ringSlot);

    bool Initialized() const;
    ID3D12Resource* AtlasResourceD3D12() const;
    ID3D12Resource* MaterialMetaBufferD3D12(uint32_t ringSlot) const;
    uint32_t MaterialMetaCount() const;
    uint32_t ActiveTileCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ----------------------------------------------------------------------------
// Descriptor Heap Slice Owned by RtDxrContext (Zero Mid-Command-List Heap Switches)
// ----------------------------------------------------------------------------
struct RtReflectionsHeapSlice {
    ID3D12DescriptorHeap* shaderVisibleHeap = nullptr;
    uint32_t baseSlot       = 0u; // Reserved contiguous slots inside shaderVisibleHeap
    uint32_t slotCount      = 0u; // Must be >= RtReflections::kRequiredDescriptorsPerFrame * RT_FRAME_RING_SLOTS
    uint32_t descriptorSize = 0u;
    // Unbounded SM 6.5 Tier 3 bindless table starts (spaces 1..4) in the same heap:
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessTexSpace1{};    // t0, space1
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessVbSpace2{};     // t0, space2
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessIbSpace3{};     // t0, space3
    D3D12_GPU_DESCRIPTOR_HANDLE bindlessTriMatSpace4{}; // t0, space4
};

// ----------------------------------------------------------------------------
// Sync A & Sync B Pass Inputs (Strongly Typed, Decoupled From Peer Headers)
// ----------------------------------------------------------------------------
struct RtReflectionsCommonInputs {
    uint32_t ringSlot = 0u;                     // 0 .. RT_FRAME_RING_SLOTS - 1
    uint32_t qualityPreset = RT_QUALITY_BALANCED;
    D3D12_GPU_VIRTUAL_ADDRESS frameParamsCb = 0;  // b0: RtLightingFrameParams
    D3D12_GPU_VIRTUAL_ADDRESS hdriParamsCb  = 0;  // b1: HdriLightingParams
    D3D12_GPU_VIRTUAL_ADDRESS weatherCb     = 0;  // b2: MaterialWeatherParams
    D3D12_GPU_VIRTUAL_ADDRESS tlasGpuVa     = 0;  // t0: TLAS

    // Shared scene & lighting resources (all resident on D3D12 device)
    ID3D12Resource* envMapLighting    = nullptr; // RGBA16F 2D (t11)
    ID3D12Resource* envMapBackdrop    = nullptr; // RGBA16F 2D (t12)
    ID3D12Resource* envSpecularCube   = nullptr; // RGBA16F Cube (t13)
    ID3D12Resource* brdfLut           = nullptr; // RG16F 2D (t14)
    ID3D12Resource* instancesBuf      = nullptr; // RayInstanceInfo[] (t15)
    uint32_t        instanceCount     = 0u;
    ID3D12Resource* materialsBuf      = nullptr; // RayMaterial[] (t16)
    uint32_t        materialCount     = 0u;
    ID3D12Resource* matOverridesBuf   = nullptr; // MaterialOverrideEntry[256] (t17)
    ID3D12Resource* lightsBuf         = nullptr; // UnifiedLight[] (t18)
    uint32_t        lightCount        = 0u;
    ID3D12Resource* smokesBuf         = nullptr; // RtSmokeVolume[8] (t19)
    uint32_t        smokeCount        = 0u;
    ID3D12Resource* sharcHashKeysBuf  = nullptr; // StructuredBuffer<uint2> (t20, RtSharcCache.hlsl)
    ID3D12Resource* sharcRadSkyBuf    = nullptr; // StructuredBuffer<uint2> FP16-packed (t21, RtSharcCache.hlsl)
    ID3D12Resource* sharcMetaBuf      = nullptr; // StructuredBuffer<uint> sample count/LRU (t29, RtSharcCache.hlsl)
    uint32_t        sharcSlotCount    = 0u;      // Power of 2 (default 2,097,152 = 2M)
    RtFloat3        sharcCameraPos{};
    float           sharcBaseCellSize = 8.0f;    // s_0 = 8.0 HU (#50 / RtSharcCache.hlsl)
    float           sharcBaseDist     = 256.0f;  // d_0 = 256.0 HU (#50 / RtSharcCache.hlsl)
    ID3D12Resource* envDiffuseSh9Buf  = nullptr; // float4[7] (t28)
    uint32_t        envCubeMipCount   = 7u;
    bool            windRefitActive   = true;
    bool            particleShadows   = false;
    bool            pathTraced        = false;   // Live path tracing on every surface
    uint32_t        livePathBounces   = 4u;
    bool            writeVirtualMv   = false;   // true for custom SVGF; false when NRD computes virtual MV internally
    float           pixelSpreadAngle  = 0.001f;
    float           specularIntensity = 1.0f;
    float           skyGain = 1.0f;
    // Optional World-Space Uniform Light Grid (RtDirectLight::WorldLightGridBuffer, 32x32x16 x 16 uints, t27)
    ID3D12Resource* worldLightGridBuf = nullptr;
    RtFloat4        worldGridOriginAndSize{0.0f, 0.0f, 0.0f, 0.0f};
};

struct RtReflectionsSyncAInputs {
    RtReflectionsCommonInputs common;
    // Resolved single-sample G-Buffer SRVs (in NON_PIXEL_SHADER_RESOURCE state)
    ID3D12Resource* gbufDepth            = nullptr; // R32_FLOAT (t1)
    ID3D12Resource* gbufNormalRoughness  = nullptr; // RGBA16F (t2)
    ID3D12Resource* gbufDiffuseAo        = nullptr; // RGBA16F / RGBA8_SRGB (t3)
    ID3D12Resource* gbufSpecularF0Metal  = nullptr; // RGBA16F / RGBA8 (t4)
    ID3D12Resource* gbufCoatAniso        = nullptr; // RGBA16F (t5) <- RtMaterialOverride u4 CoatRoughF0Aniso (coatRough, coatF0, signedAniso, puddleMask)
    ID3D12Resource* gbufCoatNormal       = nullptr; // RGBA16F (t6) <- RtMaterialOverride u3 CoatNormalWeight (coatNormal.xyz, coatWeight)
    ID3D12Resource* gbufMatMetaNg        = nullptr; // R32_UINT (t7)
    ID3D12Resource* gbufMotionVec        = nullptr; // RG16F (t8)
    ID3D12Resource* prevLitHdr           = nullptr; // RGBA16F (t9)
};

struct RtReflectionsResolveInputs {
    RtReflectionsSyncAInputs syncA;
    // Optional denoised specular SRV (NRD ReBLUR / SVGF output). If nullptr, uses raw rtSpecRadianceHitDist.
    ID3D12Resource* denoisedSpecSrv = nullptr;
    // Unfogged linear HDR opaque target (in UNORDERED_ACCESS state) to composite specular onto.
    ID3D12Resource* litOpaqueHdrUav = nullptr;
    // When true (e.g. Full Perf with RT_FEAT_REFLECTIONS==0), runs zero-ray, zero-VRAM metallic EnvMap_Prefiltered
    // IBL fallback so M=1 metals (brass kickplates/knobs) never collapse to #000000 black (~0.08 ms).
    bool iblOnlyFallback = false;
};

struct RtGlassSyncBInputs {
    RtReflectionsCommonInputs common;
    // Sync B sparse glass G-Buffer + unfogged litOpaqueHdr + MBOIT smoke absorbance (all NON_PIXEL_SHADER_RESOURCE)
    ID3D12Resource* opaqueDepth          = nullptr; // R32_FLOAT (t1)
    ID3D12Resource* glassDepth           = nullptr; // R32_FLOAT (t2)
    ID3D12Resource* glassNormalRoughness = nullptr; // RGBA16F (t3)
    ID3D12Resource* glassTintTrans       = nullptr; // RGBA16F (t4)
    ID3D12Resource* glassMotionVec       = nullptr; // RG16F (t5)
    ID3D12Resource* smokeAbsorbance      = nullptr; // R32_FLOAT MBOIT b0 (t6)
    ID3D12Resource* litOpaqueHdrSrv      = nullptr; // RGBA16F strictly unfogged (t7)
    // Stage D Linear HDR scene buffer (in UNORDERED_ACCESS state) for direct glass composite
    ID3D12Resource* sceneHdrUav          = nullptr; // RGBA16F (u7)
    float           ior                  = 1.52f;
    float           thinSlabThickness    = 1.5f;
    float           glassF0              = 0.05f;
    float           dustDiffuseGain      = 0.03f;
    bool            allowGlassBounce     = false;   // false => 0xAF bounce-0; true => 0xEF past pane
    bool            writeDenoiseOutputs  = true;
    bool            directComposite      = true;
    uint32_t        offlineSppPerPass    = 4u;
};

// ----------------------------------------------------------------------------
// RtReflections — Unified Sync A + Sync B DX12 Reflection Subsystem
// ----------------------------------------------------------------------------
class RtReflections {
public:
    // Descriptors consumed per frame-ring slot inside RtReflectionsHeapSlice (written at most once/frame):
    //   - 12 Hi-Z mip build pairs (2 slots each = 24)
    //   - Sync A SRV table (29) + UAV table (9) = 38
    //   - Resolve SRV table (29) + UAV table (9) = 38
    //   - Sync B SRV table (29) + UAV table (9) = 38
    //   Total = 138 -> padded to 144 slots/ring (432 total for 3-frame ring).
    static constexpr uint32_t kRequiredDescriptorsPerFrame = 144u;
    static constexpr uint32_t kIdleReleaseFrames           = 120u;

    RtReflections();
    ~RtReflections();
    RtReflections(const RtReflections&) = delete;
    RtReflections& operator=(const RtReflections&) = delete;

    bool Initialize(ID3D12Device5* d3d12Device,
                    ID3D11Device* d3d11Device,
                    const RtReflectionsShaders& shaders,
                    const RtReflectionsHeapSlice& heapSlice,
                    std::string& error);
    bool Resize(uint32_t width, uint32_t height, std::string& error);
    void Shutdown();
    void PollIdleRelease(bool activeThisFrame);

    // Preset builder (usable in unit tests & UI tuning)
    static RtReflectionsPassParams BuildSyncAPassParams(const RtReflectionsCommonInputs& common,
                                                        uint32_t width, uint32_t height,
                                                        uint32_t hizMipCount, uint32_t rayCapacity,
                                                        uint32_t dynMatCount);
    static RtGlassPassParams BuildSyncBPassParams(const RtGlassSyncBInputs& in,
                                                  uint32_t width, uint32_t height,
                                                  uint32_t dynMatCount);

    // Sync A: Builds Hi-Z -> Classify/SSR -> Compacted DXR Trace (outputs ready for NRD/SVGF)
    bool RecordSyncA_PreDenoise(ID3D12GraphicsCommandList4* cmd, const RtReflectionsSyncAInputs& in);

    // Sync A: Post-denoiser re-modulation + rough IBL blend + clearcoat substrate add-back onto litOpaqueHdr
    bool RecordSyncA_PostDenoise(ID3D12GraphicsCommandList4* cmd, const RtReflectionsResolveInputs& in);

    // Sync B: Sparse glass tile scan -> ExecuteIndirect DXR glass reflection + thin-slab refraction (0 ms if 0 glass)
    bool RecordSyncB_Glass(ID3D12GraphicsCommandList4* cmd, const RtGlassSyncBInputs& in);

    // Accessors for downstream denoiser (#49 RtDenoiser) & debug views
    RtDynTexAtlas& DynTexAtlas();
    const RtDynTexAtlas& DynTexAtlas() const;

    ID3D12Resource* SpecRadianceHitDist() const;      // RGBA16F (IN_SPEC_RADIANCE_HITDIST)
    ID3D12Resource* DenoiseSpecNormalRough() const;   // R10G10B10A2_UNORM (NRD packed active lobe)
    ID3D12Resource* SpecValidationMask() const;       // R8_UINT (isViewmodel | isCoatLobe | isGlass | isDynHit)
    ID3D12Resource* SpecVirtualMv() const;            // RG16F (optional, non-null when writeVirtualMv enabled)
    ID3D12Resource* HiZDepth() const;                 // R32_FLOAT mip chain
    ID3D12Resource* GlassSpecRadianceHitDist() const; // RGBA16F sparse glass reflection output
    ID3D12Resource* GlassNormalRough() const;         // R10G10B10A2_UNORM
    ID3D12Resource* GlassValidationMask() const;      // R8_UINT

    uint32_t Width() const;
    uint32_t Height() const;
    uint32_t HiZMipCount() const;
    bool Initialized() const;
    std::string StatusSummary() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_REFLECTIONS_H
