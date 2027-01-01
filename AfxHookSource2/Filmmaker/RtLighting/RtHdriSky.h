#pragma once
#ifndef AFX_RT_HDRI_SKY_H
#define AFX_RT_HDRI_SKY_H

// ============================================================================
// RtHdriSky — DX12 HDRI IBL, Hillaire 2020 Physical Sky, GPU Auto-Exposure,
// 6-Mip Karis Bloom + Warm Film Halation, and Cinematic Filmic Tone Mapping.
//
// Decoupled interface: accepts plain ID3D12Device* / ID3D12GraphicsCommandList*
// so RtDxrContext / build-integrator can wire Sync A & Sync B without circular
// header dependencies.
//
// Key invariants enforced (#30, #46, #53):
//   - Transient FP32 HDRI upload/work buffers (EnvRawFp32, EnvWorkFp32) are
//     released immediately once the contentGen fence completes -> 0 MiB
//     steady-state FP32 VRAM.
//   - Sun peak/cluster/subtraction executes strictly in FP32 before clamping
//     EnvMap_Backdrop <= 65000 and EnvMap_Lighting <= 4096 into RGBA16F.
//   - Live yaw/tilt/mirror/exposure/tint edits update only transformGen (0 ms,
//     zero GPU table rebuilds).
//   - Sync B outputs post-tonemapped LINEAR [0, 1] into R10G10B10A2_UNORM and
//     transitions it to D3D12_RESOURCE_STATE_COMMON for D3D11 DisplayBlitPS.
// ============================================================================

#include "RtHdriMath.h"
#include "RtLightingAbi.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Filmmaker::RtLighting {

struct RtShaderBlobView {
    const void* data = nullptr;
    size_t size = 0u;

    bool Valid() const { return data != nullptr && size > 0u; }
};

// All 24 SM 6.5 compute shader bytecodes (compiled via dxc -T cs_6_5 -O3).
struct RtHdriShaderBytecode {
    // RtHdriCompute.hlsl (16 entrypoints)
    RtShaderBlobView hillaireTransmittance;
    RtShaderBlobView hillaireMultiScatter;
    RtShaderBlobView hillaireSkyView;
    RtShaderBlobView hillaireBakeEquirect;
    RtShaderBlobView hdriDownsampleFp32;
    RtShaderBlobView sunPeakReduce;
    RtShaderBlobView sunCluster;
    RtShaderBlobView sunSubtractAndQuantize;
    RtShaderBlobView hdriBuildCdfRow;
    RtShaderBlobView hdriBuildCdfMarginal;
    RtShaderBlobView hdriPrefilterGgx;
    RtShaderBlobView hdriBrdfLut;
    RtShaderBlobView hdriIrradianceSh;
    RtShaderBlobView hillaireAerialLut;
    RtShaderBlobView cloudNoiseShape;
    RtShaderBlobView cloudNoiseDetail;

    // RtSkyBackdrop.hlsl (2 entrypoints)
    RtShaderBlobView skyBackdrop;
    RtShaderBlobView cloudLayer;

    // RtPostProcess.hlsl (6 entrypoints)
    RtShaderBlobView luminanceHistogram;
    RtShaderBlobView exposureAdapt;
    RtShaderBlobView bloomPrefilterKaris;
    RtShaderBlobView bloomDownsample;
    RtShaderBlobView bloomUpsampleTent;
    RtShaderBlobView tonemapAndGrade;
};

// Descriptor bundle layout for external consumers (RTGI / Reflections / Froxels).
// Calling WriteExternalIblSrvs writes all 8 SRVs into 8 consecutive CPU descriptors:
//   [0] EnvMap_Lighting      (Texture2D RGBA16F, 1024x512, sun-subtracted <= 4096)
//   [1] EnvMap_Backdrop      (Texture2D RGBA16F, 2048x1024, clamped <= 65000)
//   [2] EnvConditionalCdf    (Texture2D R32_FLOAT, 512x256)
//   [3] EnvMarginalCdf       (Buffer<float> R32_FLOAT, 257 elements; [256] = totalWeight)
//   [4] EnvSpecularCube      (TextureCube RGBA16F, 256x256x6, 7 mips)
//   [5] BrdfLut              (Texture2D RG16F, 256x256)
//   [6] DiffuseSh9           (StructuredBuffer<float4>, 7 elements)
//   [7] AerialPerspectiveLut (Texture3D RGBA16F, 32x32x32)
inline constexpr uint32_t kRtExternalIblSrvCount = 8u;

enum class RtHdriLoadState : uint32_t {
    Idle = 0u,
    Loading = 1u,
    Ready = 2u,
    Failed = 3u,
};

class RtHdriSky {
public:
    static constexpr uint32_t kBackdropWidth = 2048u;
    static constexpr uint32_t kBackdropHeight = 1024u;
    static constexpr uint32_t kBloomMipCount = 6u;
    static constexpr uint32_t kMaxRawHdriWidth = 4096u;
    static constexpr uint32_t kMaxRawHdriHeight = 2048u;
    static constexpr uint32_t kRequiredDescriptorCount = 328u;

    RtHdriSky() = default;
    ~RtHdriSky();

    RtHdriSky(const RtHdriSky&) = delete;
    RtHdriSky& operator=(const RtHdriSky&) = delete;

    // Lifecycle.
    // Pass externalSharedHeap (e.g. RtDxrContext::BindlessHeap()) + externalDescBase
    // (kRequiredDescriptorCount contiguous slots) to stay inside the unified DX12 bindless
    // descriptor heap without switching SetDescriptorHeaps mid-command-list.
    // Leaving externalSharedHeap == nullptr creates a standalone internal heap.
    bool Initialize(
        ID3D12Device* device,
        const RtHdriShaderBytecode& shaders,
        ID3D12DescriptorHeap* externalSharedHeap = nullptr,
        uint32_t externalDescBase = 0u);
    bool OnResize(uint32_t renderWidth, uint32_t renderHeight);
    void Shutdown();

    // Source management (async file decode + instant procedural switch)
    bool LoadHdriFileAsync(const std::wstring& path);
    bool SetHdriFromMemoryFp32(RtHdriImageFp32&& image, const std::string& label = "memory");
    void SetProceduralSky();

    // Seeds procedural sky/sun balance from map light_environment when no custom HDRI is active (#335).
    // Safe to call on map load; leaves sun-dominant maps (de_inferno/de_mirage) unchanged and balances
    // high-sky-fill maps (de_cache) so shadowed actors keep natural sky fill.
    void SeedMapDefaultSkySunBalance(
        float mapSunBrightness,
        float mapSkyIntensity,
        RtFloat3 mapSkyColor = {1.0f, 1.0f, 1.0f},
        float mapSunAzimuthDeg = std::numeric_limits<float>::quiet_NaN(),
        float mapSunElevationDeg = std::numeric_limits<float>::quiet_NaN());

    // Settings & dirty tracking (splits 0 ms transformGen vs GPU contentGen)
    void SetSettings(const RtHdriSettings& settings);
    const RtHdriSettings& Settings() const { return settings_; }
    // Demo clock the clouds drift by; set each frame before UpdateIfDirty / RecordSkyBackdrop.
    void SetSkyTime(double seconds) { skyTimeSec_ = seconds; }
    uint32_t ConsumeDirtyFlags();
    uint32_t ContentGeneration() const { return contentGen_; }
    uint32_t TransformGeneration() const { return transformGen_; }

    // Optional artist 33x33x33 3D LUT upload (RGBA8_UNORM, 33*33*33*4 bytes)
    bool SetGradeLut3D(const uint8_t* rgba8Data, size_t byteSize);
    void ClearGradeLut3D();

    // Shared GPU params & authoritative extracted sun (world-space, immediately valid Frame 0)
    HdriLightingParams BuildLightingParams() const;
    RtExtractedSun ExtractedSunWorld() const;

    // GPU execution passes (record onto caller's active DX12 command list)
    //   pendingFenceValue: fence value that will be signaled after this submission, used
    //                      to release transient FP32 HDRI buffers once completed.
    void UpdateIfDirty(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot, uint64_t pendingFenceValue);
    void ReleaseCompletedTransients(uint64_t completedFenceValue);

    // Optional per-frame / camera-cut Aerial Perspective 32x32x32 LUT update (Sync A)
    void UpdateAerialPerspective(
        ID3D12GraphicsCommandList* cmdList,
        const RtLightingFrameParams& frameParams,
        uint32_t frameSlot,
        float farDistSourceUnits = 16384.0f);

    // Sync A Sky Backdrop pass: fills true 2D sky pixels in litOpaqueHdr (RGBA16F) from
    // EnvMap_Backdrop, and relights CS2 3D skybox pixels (distant buildings/cranes/mountains/trees
    // in [0.95, 1.0) fwd-Z / (0, 0.05] rev-Z) using live HDRI/Hillaire sun + L2 SH9 + aerial haze.
    // Caller ensures sceneDepth and optional resolved G-Buffer SRVs are in NON_PIXEL_SHADER_RESOURCE
    // and litOpaqueHdr is in UNORDERED_ACCESS. Pass raw resolved gbufDiffuseAo12/gbufNormalRough12/
    // gbufEmissive12 so MaterialOverrideCS never zeroes viewZ==1e6 3D skybox geometry.
    void RecordSkyBackdrop(
        ID3D12GraphicsCommandList* cmdList,
        D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbv,
        ID3D12Resource* sceneDepth,
        DXGI_FORMAT sceneDepthSrvFormat,
        ID3D12Resource* litOpaqueHdr,
        uint32_t renderWidth,
        uint32_t renderHeight,
        uint32_t frameSlot,
        ID3D12Resource* matMetaNg = nullptr,
        ID3D12Resource* gbufDiffuseAo = nullptr,
        ID3D12Resource* gbufNormalRough = nullptr,
        ID3D12Resource* gbufEmissive = nullptr);

    // Sync B Post-Process chain: Histogram -> ExposureAdapt -> 6-Mip Karis Bloom + Halation ->
    // TonemapAndGradeCS -> postOutputShared (R10G10B10A2_UNORM, transitioned to COMMON).
    // Caller ensures hdrInput is in NON_PIXEL_SHADER_RESOURCE and postOutputShared starts in
    // COMMON or UNORDERED_ACCESS (pass postOutputInitialState).
    void RecordPostProcess(
        ID3D12GraphicsCommandList* cmdList,
        D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbv,
        const RtLightingFrameParams& frameParams,
        ID3D12Resource* hdrInput,
        ID3D12Resource* postOutputShared,
        D3D12_RESOURCE_STATES postOutputInitialState,
        uint32_t renderWidth,
        uint32_t renderHeight,
        uint32_t frameSlot);

    // Write 8 consecutive SRV descriptors for external RTGI / Reflections / Volumetrics shaders.
    void WriteExternalIblSrvs(D3D12_CPU_DESCRIPTOR_HANDLE firstCpuHandle, UINT descriptorSize) const;

    // Resource getters
    ID3D12Resource* EnvMapLighting() const { return envMapLighting_.Get(); }
    ID3D12Resource* EnvMapBackdrop() const { return envMapBackdrop_.Get(); }
    ID3D12Resource* EnvConditionalCdf() const { return envCondCdf_.Get(); }
    ID3D12Resource* EnvMarginalCdf() const { return envMarginalCdf_.Get(); }
    ID3D12Resource* EnvSpecularCube() const { return envSpecularCube_.Get(); }
    ID3D12Resource* BrdfLut() const { return brdfLut_.Get(); }
    ID3D12Resource* DiffuseSh9Buffer() const { return diffuseSh9Buf_.Get(); }
    ID3D12Resource* AerialPerspectiveLut() const { return aerialLut_.Get(); }
    ID3D12Resource* ExposureStateBuffer() const { return exposureStateBuf_.Get(); }
    ID3D12Resource* SunExtractBuffer() const { return sunExtractBuf_.Get(); }
    D3D12_GPU_VIRTUAL_ADDRESS HdriParamsCbv(uint32_t frameSlot) const;

    // Status & diagnostics
    bool IsInitialized() const { return initialized_; }
    bool HasLoadedHdri() const { return hasLoadedHdri_; }
    bool HasActiveTransientFp32() const { return envRawFp32_ != nullptr || envWorkFp32_ != nullptr || rawUploadBuf_ != nullptr; }
    RtHdriLoadState LoadState() const { return loadState_.load(std::memory_order_acquire); }
    std::string LoadedPathUtf8() const;
    std::string LastError() const;

private:
    struct PendingHdriLoad {
        uint64_t requestGen = 0u;
        RtHdriImageFp32 image;
        RtExtractedSun cpuSun;
        std::string sourceLabel;
    };

    struct PendingLutUpload {
        std::vector<uint8_t> rgba8;
    };

    bool CreateRootSignatures();
    bool CreatePipelines(const RtHdriShaderBytecode& shaders);
    bool CreatePersistentResources();
    bool CreateBloomResources(uint32_t renderWidth, uint32_t renderHeight);
    void ReleaseBloomResources();
    void RefreshStaticDescriptors();
    void ComputeProceduralSunLocal();
    void UploadPendingRawFp32(ID3D12GraphicsCommandList* cmdList, const RtHdriImageFp32& img);
    void RecordProceduralRebuild(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot);
    void RecordHdriRebuild(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot);
    void RecordCommonIblBuild(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot);
    void RecordCloudNoise(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot);
    D3D12_GPU_VIRTUAL_ADDRESS UploadComputeCb(uint32_t frameSlot, uint32_t subPassIdx, const void* data, size_t bytes);
    void BindHeapIfOwned(ID3D12GraphicsCommandList* cmdList) const;

    Microsoft::WRL::ComPtr<ID3D12Resource> CreateDefaultTex2D(
        uint32_t w, uint32_t h, uint16_t arraySize, uint16_t mipLevels,
        DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState);
    Microsoft::WRL::ComPtr<ID3D12Resource> CreateDefaultTex3D(
        uint32_t w, uint32_t h, uint16_t d,
        DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState);
    Microsoft::WRL::ComPtr<ID3D12Resource> CreateBuffer(
        uint64_t bytes, D3D12_HEAP_TYPE heapType, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState);

    bool CreateComputePso(ID3D12RootSignature* rootSig, RtShaderBlobView blob,
                          Microsoft::WRL::ComPtr<ID3D12PipelineState>& outPso, const char* name);

    D3D12_CPU_DESCRIPTOR_HANDLE DescCpu(uint32_t idx) const;
    D3D12_GPU_DESCRIPTOR_HANDLE DescGpu(uint32_t idx) const;

    ID3D12Device* device_ = nullptr; // non-owning (owned by RtDxrContext)
    bool initialized_ = false;

    // Root signatures
    Microsoft::WRL::ComPtr<ID3D12RootSignature> computeRootSig_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> skyBackdropRootSig_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> postProcessRootSig_;

    // Compute PSOs (24 total)
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoHillaireTrans_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoHillaireMultiScat_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoHillaireSkyView_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoHillaireBake_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoDownsampleFp32_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoSunPeakReduce_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoSunCluster_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoSunSubtract_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoBuildCdfRow_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoBuildCdfMarginal_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoPrefilterGgx_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoBrdfLut_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoIrradianceSh_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoAerialLut_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoSkyBackdrop_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoCloudLayer_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoCloudNoiseShape_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoCloudNoiseDetail_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoLumHistogram_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoExposureAdapt_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoBloomPrefilter_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoBloomDownsample_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoBloomUpsample_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> psoTonemapGrade_;

    // Shader-visible CBV/SRV/UAV descriptor heap (external unified slice or standalone owned)
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> ownedDescHeap_;
    ID3D12DescriptorHeap* activeDescHeap_ = nullptr;
    uint32_t descBase_ = 0u;
    uint32_t descSize_ = 0u;
    bool ownsDescHeap_ = false;

    // Explicit state tracking for DEFAULT-heap buffers (created in COMMON -> zero D3D12 warnings)
    D3D12_RESOURCE_STATES envRowSumsState_ = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES envMarginalCdfState_ = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES diffuseSh9State_ = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES sunExtractState_ = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES histogramState_ = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES exposureState_ = D3D12_RESOURCE_STATE_COMMON;

    // Persistent IBL & Hillaire LUT GPU resources (0 MiB FP32 in steady state!)
    Microsoft::WRL::ComPtr<ID3D12Resource> transLut_;        // 256x64 RGBA16F
    Microsoft::WRL::ComPtr<ID3D12Resource> multiScatLut_;    // 32x32 RGBA16F
    Microsoft::WRL::ComPtr<ID3D12Resource> skyViewLut_;      // 256x128 RGBA16F
    Microsoft::WRL::ComPtr<ID3D12Resource> envMapLighting_;  // 1024x512 RGBA16F
    Microsoft::WRL::ComPtr<ID3D12Resource> envMapBackdrop_;  // 2048x1024 RGBA16F
    Microsoft::WRL::ComPtr<ID3D12Resource> envCondCdf_;      // 512x256 R32_FLOAT
    Microsoft::WRL::ComPtr<ID3D12Resource> envRowSums_;      // 257 R32_FLOAT
    Microsoft::WRL::ComPtr<ID3D12Resource> envMarginalCdf_;  // 257 R32_FLOAT
    Microsoft::WRL::ComPtr<ID3D12Resource> envSpecularCube_; // 256x256x6 7 mips RGBA16F
    Microsoft::WRL::ComPtr<ID3D12Resource> brdfLut_;         // 256x256 RG16F
    Microsoft::WRL::ComPtr<ID3D12Resource> diffuseSh9Buf_;   // 7 * float4
    Microsoft::WRL::ComPtr<ID3D12Resource> sunExtractBuf_;   // 4 * float4
    Microsoft::WRL::ComPtr<ID3D12Resource> aerialLut_;       // 32x32x32 RGBA16F

    // Weather layer: tileable noise (built once) and the half-resolution cumulus drawn each frame.
    Microsoft::WRL::ComPtr<ID3D12Resource> cloudShapeTex_;   // 128^3 RGBA8
    Microsoft::WRL::ComPtr<ID3D12Resource> cloudDetailTex_;  // 32^3 RGBA8
    Microsoft::WRL::ComPtr<ID3D12Resource> cloudLayerTex_;   // half render size RGBA16F
    uint32_t cloudLayerWidth_ = 0u;
    uint32_t cloudLayerHeight_ = 0u;
    bool cloudNoiseBuilt_ = false;
    double skyTimeSec_ = 0.0;

    // Transient FP32 HDRI buffers (allocated only on HDRI upload, freed once fence completes!)
    Microsoft::WRL::ComPtr<ID3D12Resource> envRawFp32_;
    Microsoft::WRL::ComPtr<ID3D12Resource> envWorkFp32_; // 512x256 RGBA32F
    Microsoft::WRL::ComPtr<ID3D12Resource> rawUploadBuf_;
    D3D12_RESOURCE_STATES envWorkFp32State_ = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    uint32_t rawFp32Width_ = 0u;
    uint32_t rawFp32Height_ = 0u;
    uint64_t transientReleaseFence_ = 0u;

    // Post-process persistent GPU resources
    Microsoft::WRL::ComPtr<ID3D12Resource> histogramBuf_;     // 256 * uint32
    Microsoft::WRL::ComPtr<ID3D12Resource> exposureStateBuf_; // 1 * float4
    Microsoft::WRL::ComPtr<ID3D12Resource> bloomMips_[kBloomMipCount];
    uint32_t bloomWidths_[kBloomMipCount]{};
    uint32_t bloomHeights_[kBloomMipCount]{};
    uint32_t renderWidth_ = 0u;
    uint32_t renderHeight_ = 0u;

    // Optional 33^3 artist 3D LUT + transient upload buffer
    Microsoft::WRL::ComPtr<ID3D12Resource> gradeLut3D_;
    Microsoft::WRL::ComPtr<ID3D12Resource> lutUploadBuf_;
    uint64_t lutUploadReleaseFence_ = 0u;
    bool hasGradeLut3D_ = false;

    // Upload CB pools (256-byte aligned slots)
    Microsoft::WRL::ComPtr<ID3D12Resource> computeCbUpload_; // 32 * 256 B
    uint8_t* computeCbMapped_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource> hdriParamsCbUpload_; // RT_FRAME_RING_SLOTS * 256 B
    uint8_t* hdriParamsCbMapped_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource> skyExtraCbUpload_; // RT_FRAME_RING_SLOTS * 256 B
    uint8_t* skyExtraCbMapped_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource> postCbUpload_; // RT_FRAME_RING_SLOTS * 16 * 256 B
    uint8_t* postCbMapped_ = nullptr;

    // CPU state & synchronization
    RtHdriSettings settings_{};
    RtExtractedSun extractedSunLocal_{};
    bool hasLoadedHdri_ = false;
    bool brdfLutBuilt_ = false;
    bool contentDirty_ = true;
    bool exposureNeedsReset_ = true;
    bool hasPrevPostCamera_ = false;
    RtFloat3 prevPostCamPos_{};
    RtFloat3 prevPostCamFwd_{};
    std::chrono::steady_clock::time_point lastPostTime_{};
    uint32_t contentGen_ = 1u;
    uint32_t transformGen_ = 1u;
    uint32_t dirtyFlags_ = RT_DIRTY_SKY_CONTENT | RT_DIRTY_SKY_TRANSFORM | RT_DIRTY_SUN;

    mutable std::mutex stateMutex_;
    std::wstring loadedPathW_;
    std::string loadedPathUtf8_;
    std::string lastError_;
    std::atomic<RtHdriLoadState> loadState_{RtHdriLoadState::Idle};
    std::atomic<uint64_t> loadRequestGen_{0u};
    std::unique_ptr<PendingHdriLoad> pendingLoad_;
    std::unique_ptr<PendingLutUpload> pendingLut_;
    std::thread loadThread_;
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_HDRI_SKY_H
