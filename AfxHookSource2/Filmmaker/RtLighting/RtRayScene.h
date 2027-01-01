#pragma once

// Phase 0 DXR 1.1 RayScene Manager:
//   - Loads static map geometry (MVMCAST8-native RtStaticSceneDesc or OcclusionMesh fallback)
//     into compacted static BLASes per canonical 8-bit InstanceMask (#48):
//       * staticOpaqueBlas    (RT_MASK_STATIC_OPAQUE     = 0x01)
//       * staticCutoutBlas    (RT_MASK_CUTOUT_FOLIAGE    = 0x02)
//       * stainedGlassBlas    (RT_MASK_STAINED_GLASS     = 0x20)
//       * clearGlassWaterBlas (RT_MASK_CLEAR_GLASS_WATER = 0x40)
//       * emissiveBlas        (RT_MASK_EMISSIVE_AND_FX   = 0x80)
//   - Uploads mip-capped BC1/BC3/BC4/BC5/BC7/RGBA8/BGRA8/R8 textures into the SM 6.5 bindless
//     descriptor heap (Texture2D g_tex[] : register(t0, space1)).
//   - Runs RtDeformFoliage.hlsl + in-place ALLOW_UPDATE refit for wind-animated foliage.
//   - Rebuilds the per-frame TLAS + 80 B RayInstanceInfo table + 64 B RayMaterial table.
//   - Renders Phase 0 live diagnostic views (RtDebugView.hlsl) into a SHARED_NTHANDLE RGBA16F
//     Texture2D for live CS2 capture & verification.

#include "RtDxrContext.h"
#include "RtLightingAbi.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker::Environment {
struct OcclusionMesh;
struct RtVisualScene;
}

namespace Filmmaker::RtLighting {

enum class RtTextureFormat : uint32_t {
    RGBA8_UNORM = 0,
    RGBA8_SRGB = 1,
    BGRA8_UNORM = 2,
    BGRA8_SRGB = 3,
    R8_UNORM = 4,
    BC1_UNORM = 5,
    BC1_SRGB = 6,
    BC3_UNORM = 7,
    BC3_SRGB = 8,
    BC4_UNORM = 9,
    BC5_UNORM = 10,
    BC7_UNORM = 11,
    BC7_SRGB = 12,
};

struct RtTextureMipDesc {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t rowPitch = 0; // Computed automatically from format + width if 0
    const uint8_t *data = nullptr;
    size_t byteSize = 0;
};

struct RtTextureAssetDesc {
    RtTextureFormat format = RtTextureFormat::RGBA8_SRGB;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t maxDim = RT_VPK_OPAQUE_TEX_MAX_DIM; // 256 opaque, 512 cutout/stained glass, 128 normal
    bool alphaOnlySwizzle = false;               // For R8/BC4 cutout masks: maps SRV to (1, 1, 1, R)
    std::vector<RtTextureMipDesc> mips;          // [0] is full-res; uploader skips mips > maxDim
    std::vector<uint8_t> singleMipBytes;         // Optional owned single-mip data if mips is empty
};

struct RtFoliageNoise3DDesc {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 0;
    std::vector<uint8_t> rgba8; // width * height * depth * 4
};

struct RtStaticMeshDesc {
    std::vector<RayVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<uint16_t> triMaterialIds; // 1 per triangle (indices.size()/3), or empty -> uniformMaterialId
    uint32_t uniformMaterialId = 0;

    bool Empty() const { return vertices.size() < 3 || indices.size() < 3 || (indices.size() % 3u) != 0u; }
};

struct RtStaticSceneDesc {
    std::string contentKey;
    RtStaticMeshDesc staticOpaque;
    RtStaticMeshDesc staticCutout;
    RtStaticMeshDesc animFoliage;
    std::vector<FoliageAnimBatchParams> animFoliageBatches;
    std::vector<uint32_t> animFoliageVertBatchMap; // Optional; auto-filled from animFoliageBatches if empty
    RtStaticMeshDesc stainedGlass;
    RtStaticMeshDesc clearGlassWater;
    RtStaticMeshDesc emissiveOnly;

    std::vector<RayMaterial> materials;
    std::vector<BlendMaterialMeta> blendMetas;
    std::vector<RtTextureAssetDesc> textures;
    RtFoliageNoise3DDesc foliageNoise3D;
};

struct RtDynamicInstanceDesc {
    D3D12_GPU_VIRTUAL_ADDRESS blasGpuVa = 0;
    uint8_t instanceMask = RT_MASK_DYNAMIC_ACTORS;
    uint8_t instanceFlags = 0; // D3D12_RAYTRACING_INSTANCE_FLAGS
    RtFloat3x4 transform{};
    RayInstanceInfo info{};
};

struct RtRaySceneStats {
    uint32_t staticOpaqueTris = 0;
    uint32_t staticCutoutTris = 0;
    uint32_t animFoliageTris = 0;
    uint32_t stainedGlassTris = 0;
    uint32_t clearGlassWaterTris = 0;
    uint32_t emissiveTris = 0;
    uint32_t materialCount = 0;
    uint32_t blendMetaCount = 0;
    uint32_t uploadedTextureCount = 0;
    uint32_t activeTlasInstances = 0;
    uint64_t blasUncompactedBytes = 0;
    uint64_t blasCompactedBytes = 0;
    uint64_t textureVramBytes = 0;
};

class RtRayScene {
public:
    RtRayScene() = default;
    ~RtRayScene();

    RtRayScene(const RtRayScene &) = delete;
    RtRayScene &operator=(const RtRayScene &) = delete;

    // Optional runtime DXIL bytecode overrides (default: build-time dxc headers when compiled in).
    void SetDeformFoliageBytecode(const void *bytes, size_t byteSize);
    void SetDebugViewBytecode(const void *bytes, size_t byteSize);
    // Live shader hot-reload: reads RtDeformFoliage.cso/.dxil and RtDebugView.cso/.dxil from dxilDir,
    // builds fresh PSOs, drains GPU, and swaps atomically (<50 ms, zero CS2 restart).
    bool ReloadShadersFromDisk(const wchar_t *dxilDir);
    uint64_t ShaderReloadGeneration() const { return shaderReloadGeneration_; }

    // Lifecycle
    bool Initialize(RtDxrContext *context);
    void Shutdown();
    void UnloadMap();
    bool OnResize(UINT width, UINT height);

    // Map loading (MVMCAST8 RtVisualScene, generic RtStaticSceneDesc, or OcclusionMesh bridge)
    bool OnMapLoaded(const RtStaticSceneDesc &scene);
    bool OnMapLoaded(const Environment::RtVisualScene &rtScene, const std::string &contentKey = {});
    bool OnMapLoaded(const Environment::OcclusionMesh &mesh);

    // Live material overrides (Phase 2 MaterialOverrideTable[256] upload, zero BLAS rebuild)
    bool UpdateMaterialOverrides(const MaterialOverrideEntry *entries, uint32_t count);

    // Dynamic instances (Phase 2 Tier 1 skinned actors, viewmodel, Tier 2 SO, Phase 4 debris)
    void ClearDynamicInstances();
    bool AddDynamicInstance(const RtDynamicInstanceDesc &desc);

    // Per-frame DX12 Scene Update (call inside SyncA command list before RT passes):
    //   1. Dispatches RtDeformFoliage.hlsl + in-place ALLOW_UPDATE refit on animFoliageBlas
    //   2. Uploads RayInstanceInfo[] and rebuilds the unified TLAS with canonical 8-bit masks
    bool UpdateFoliageAndTlas(ID3D12GraphicsCommandList4 *cmdList, const RtLightingFrameParams &frameParams);

    // Phase 0 Live Diagnostic Renderer:
    //   - RecordDebugView: records RtDebugView.hlsl + copy to shared RGBA16F inside an open cmd list.
    //   - RenderDebugView: standalone all-in-one SyncA_Begin -> UpdateFoliageAndTlas -> RecordDebugView -> SyncA_End,
    //     returning the D3D11 SRV of the shared RGBA16F diagnostic output for immediate display.
    bool RecordDebugView(ID3D12GraphicsCommandList4 *cmdList,
                         const RtLightingFrameParams &frameParams,
                         uint32_t debugMode,
                         uint32_t traceMask = RT_TRACE_REFLECTION_OPAQUE);

    ID3D11ShaderResourceView *RenderDebugView(ID3D11DeviceContext *immediate,
                                              const RtLightingFrameParams &frameParams,
                                              uint32_t debugMode,
                                              uint32_t traceMask = RT_TRACE_REFLECTION_OPAQUE);

    // Public DX12 Getters for Phase 1-4 RT Passes & build-integrator
    bool IsInitialized() const { return initialized_; }
    bool HasScene() const { return hasScene_; }
    const RtRaySceneStats &Stats() const { return stats_; }
    std::string LastError() const { return lastError_; }
    std::string StatusSummary() const;

    D3D12_GPU_VIRTUAL_ADDRESS TlasGpuVa() const;
    ID3D12Resource *TlasBuffer() const { return tlasBuf_.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE TlasSrvCpuHandle() const;
    D3D12_GPU_DESCRIPTOR_HANDLE TlasSrvGpuHandle() const;
    uint32_t TlasSrvHeapIndex() const { return tlasSrvHeapIdx_; }

    D3D12_GPU_VIRTUAL_ADDRESS RayMaterialsGpuVa() const;
    ID3D12Resource *RayMaterialsBuffer() const { return materialsBuf_.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE RayMaterialsSrvCpuHandle() const;
    D3D12_GPU_DESCRIPTOR_HANDLE RayMaterialsSrvGpuHandle() const;
    uint32_t RayMaterialsSrvHeapIndex() const { return materialsSrvHeapIdx_; }

    D3D12_GPU_VIRTUAL_ADDRESS RayInstancesGpuVa() const;
    ID3D12Resource *RayInstancesBuffer() const { return rayInstancesBuf_.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE RayInstancesSrvCpuHandle() const;
    D3D12_GPU_DESCRIPTOR_HANDLE RayInstancesSrvGpuHandle() const;
    uint32_t RayInstancesSrvHeapIndex() const { return instancesSrvHeapIdx_; }

    D3D12_GPU_VIRTUAL_ADDRESS BlendMetasGpuVa() const;
    ID3D12Resource *BlendMetasBuffer() const { return blendMetasBuf_.Get(); }
    D3D12_GPU_DESCRIPTOR_HANDLE BlendMetasSrvGpuHandle() const;
    uint32_t BlendMetasSrvHeapIndex() const { return blendMetasSrvHeapIdx_; }

    D3D12_GPU_VIRTUAL_ADDRESS MaterialOverridesGpuVa() const;
    ID3D12Resource *MaterialOverridesBuffer() const { return overridesBuf_.Get(); }
    D3D12_GPU_DESCRIPTOR_HANDLE MaterialOverridesSrvGpuHandle() const;
    uint32_t MaterialOverridesSrvHeapIndex() const { return overridesSrvHeapIdx_; }

    ID3D11ShaderResourceView *DebugViewD3D11Srv() const { return debugSharedOut_.d3d11Srv.Get(); }
    const SharedTexture2D &DebugViewSharedTexture() const { return debugSharedOut_; }

private:
    struct StaticBlasBundle {
        Microsoft::WRL::ComPtr<ID3D12Resource> vb;
        Microsoft::WRL::ComPtr<ID3D12Resource> ib;
        Microsoft::WRL::ComPtr<ID3D12Resource> triMat;
        Microsoft::WRL::ComPtr<ID3D12Resource> blas;
        uint32_t vbGeoIdx = RT_INVALID_INDEX;
        uint32_t ibGeoIdx = RT_INVALID_INDEX;
        uint32_t triMatGeoIdx = RT_INVALID_INDEX;
        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        uint32_t uniformMatId = 0;
        uint64_t uncompactedBytes = 0;
        uint64_t compactedBytes = 0;

        bool IsValid() const { return blas && vb && ib && vertexCount >= 3 && indexCount >= 3; }
    };

    struct AnimFoliageBundle {
        Microsoft::WRL::ComPtr<ID3D12Resource> restVb;
        Microsoft::WRL::ComPtr<ID3D12Resource> deformedVb[2];
        D3D12_RESOURCE_STATES deformedState[2] = {
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        };
        Microsoft::WRL::ComPtr<ID3D12Resource> ib;
        Microsoft::WRL::ComPtr<ID3D12Resource> triMat;
        Microsoft::WRL::ComPtr<ID3D12Resource> batchesBuf;
        Microsoft::WRL::ComPtr<ID3D12Resource> vertBatchMapBuf;
        Microsoft::WRL::ComPtr<ID3D12Resource> blas;
        Microsoft::WRL::ComPtr<ID3D12Resource> blasScratch;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS buildFlags =
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        uint32_t deformedGeoIdx[2] = {RT_INVALID_INDEX, RT_INVALID_INDEX};
        uint32_t ibGeoIdx = RT_INVALID_INDEX;
        uint32_t triMatGeoIdx = RT_INVALID_INDEX;
        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        uint32_t batchCount = 0;
        uint32_t uniformMatId = 0;
        uint32_t ping = 0;

        bool IsValid() const { return blas && restVb && deformedVb[0] && deformedVb[1] && ib && vertexCount >= 3; }
    };

    struct UploadedTexture {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource;
        uint32_t texIdx = RT_INVALID_INDEX;
        uint64_t bytes = 0;
    };

    bool CreatePipelines();
    bool EnsureDefaultFoliageNoise();
    bool UploadFoliageNoise3D(const RtFoliageNoise3DDesc &desc);
    bool EnsureDebugTargets(UINT width, UINT height);
    bool BuildStaticBlasCompacted(const RtStaticMeshDesc &mesh, bool opaque, StaticBlasBundle &out, const char *name);
    bool BuildAnimFoliageBlas(const RtStaticSceneDesc &scene);
    bool UploadBindlessTextures(const std::vector<RtTextureAssetDesc> &textures);
    void ReleaseStaticBundle(StaticBlasBundle &bundle);
    void ReleaseAnimFoliage();
    void ReleaseBindlessTextures();
    void UnloadMapInternal(bool clearTlasOnGpu);
    void BuildEmptyTlasOnGpu();
    void RefreshTableSrvs(uint32_t materialCount, uint32_t blendMetaCount);

    RtDxrContext *ctx_ = nullptr;
    bool initialized_ = false;
    bool hasScene_ = false;
    std::string loadedContentKey_;
    std::string lastError_;
    RtRaySceneStats stats_{};

    // Optional caller-provided shader bytecode overrides
    std::vector<uint8_t> customDeformBytecode_;
    std::vector<uint8_t> customDebugBytecode_;
    uint64_t shaderReloadGeneration_ = 0;

    // Compute pipelines & root signatures
    Microsoft::WRL::ComPtr<ID3D12RootSignature> deformRootSig_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> deformPso_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> debugRootSig_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> debugPso_;

    // Static compacted BLASes (one per canonical geometry class)
    StaticBlasBundle staticOpaque_;
    StaticBlasBundle staticCutout_;
    StaticBlasBundle stainedGlass_;
    StaticBlasBundle clearGlassWater_;
    StaticBlasBundle emissiveOnly_;

    // Wind-animated foliage (ALLOW_UPDATE refit) + 3D Perlin wind noise
    AnimFoliageBundle animFoliage_;
    Microsoft::WRL::ComPtr<ID3D12Resource> foliageNoiseTex_;
    uint32_t foliageNoiseSrvHeapIdx_ = RT_INVALID_INDEX;

    // Bindless VPK PBR material textures (space1)
    std::vector<UploadedTexture> bindlessTextures_;

    // Material, blend meta, override & TLAS instance tables
    Microsoft::WRL::ComPtr<ID3D12Resource> materialsBuf_;
    Microsoft::WRL::ComPtr<ID3D12Resource> blendMetasBuf_;
    Microsoft::WRL::ComPtr<ID3D12Resource> overridesBuf_;
    Microsoft::WRL::ComPtr<ID3D12Resource> rayInstancesBuf_;
    D3D12_RESOURCE_STATES rayInstancesState_ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    // Per-frame-slot upload rings for TLAS InstanceDescs & RayInstanceInfo[]
    Microsoft::WRL::ComPtr<ID3D12Resource> tlasInstDescUpload_[RtDxrContext::kFrameSlots];
    void *tlasInstDescMapped_[RtDxrContext::kFrameSlots]{};
    Microsoft::WRL::ComPtr<ID3D12Resource> rayInstInfoUpload_[RtDxrContext::kFrameSlots];
    void *rayInstInfoMapped_[RtDxrContext::kFrameSlots]{};

    // Unified TLAS
    Microsoft::WRL::ComPtr<ID3D12Resource> tlasBuf_;
    Microsoft::WRL::ComPtr<ID3D12Resource> tlasScratchBuf_;

    // General descriptor heap SRV indices
    uint32_t tlasSrvHeapIdx_ = RT_INVALID_INDEX;
    uint32_t materialsSrvHeapIdx_ = RT_INVALID_INDEX;
    uint32_t instancesSrvHeapIdx_ = RT_INVALID_INDEX;
    uint32_t blendMetasSrvHeapIdx_ = RT_INVALID_INDEX;
    uint32_t overridesSrvHeapIdx_ = RT_INVALID_INDEX;

    // Dynamic instances registered for the current frame
    std::vector<RtDynamicInstanceDesc> dynamicInstances_;

    // Phase 0 DebugView targets (private DX12 RGBA16F UAV -> SHARED_NTHANDLE RGBA16F output)
    PrivateTexture2D debugPrivateOut_;
    SharedTexture2D debugSharedOut_;
};

} // namespace Filmmaker::RtLighting
