#pragma once

// ============================================================================
// RtActorSkin.h — Tier 1 GPU Actor Skinning, Bone-Merged Wearables/Weapons,
// Off-Frustum INST_STALE_REANCHOR Guard, Ping-Pong actorVerts[frame&1],
// ALLOW_UPDATE Per-Entity BLAS Refits, Viewmodel BLAS Rebuild, and Exact
// Per-Vertex Tier 1 Motion Vector Rasterization.
// ============================================================================

#include "RtLightingAbi.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Filmmaker::RtLighting {

// 36 B immutable bind-pose vertex matching RestSkinVertex in RtActorSkinMv.hlsl.
struct RestSkinVertex {
    RtFloat3 pos;
    RtFloat2 uv;
    uint32_t octNormal = 0u;
    uint32_t colorBlend = 0xFFFFFFFFu;
    uint32_t packedBoneIndices = 0u; // 4 x uint8
    uint32_t packedBoneWeights = 0x000000FFu; // 4 x uint8 UNORM
};
static_assert(sizeof(RestSkinVertex) == 36, "RestSkinVertex ABI must match HLSL");

// 80 B root constant layout matching SkinDispatchCB (b0) in RtActorSkinMv.hlsl.
struct SkinDispatchCB {
    uint32_t   restVertOffset = 0u;
    uint32_t   dstVertOffset = 0u;
    uint32_t   vertCount = 0u;
    uint32_t   boneOffset = 0u;
    uint32_t   boneCount = 1u;
    uint32_t   actorFlags = 0u;
    uint32_t   unpackMode = 0u;
    uint32_t   uniformMatId = 0u;
    RtFloat3x4 reanchorDelta;
};
static_assert(sizeof(SkinDispatchCB) == 80, "SkinDispatchCB ABI must match HLSL");

// 208 B per-draw constant layout matching VelocityDrawCB (b2) in RtActorSkinMv.hlsl.
struct VelocityDrawCB {
    uint32_t   currVertOffset = 0u;
    uint32_t   prevVertOffset = 0u;
    uint32_t   indexOffset = 0u;
    uint32_t   drawFlags = 0u; // bit0=indexed, bit1=hasPrevPose, bit2=isViewmodel, bit3=disoccluded
    RtFloat4x4 currViewProj;
    RtFloat4x4 prevViewProj;
    RtFloat3x4 currToPrev;
    RtFloat4   depthEps = {1.5f, 0.004f, 0.1f, 0.0f};
};
static_assert(sizeof(VelocityDrawCB) == 208, "VelocityDrawCB ABI must match HLSL");

struct RtShaderBytecodeSpan {
    const void* data = nullptr;
    size_t      size = 0;
};

struct RtActorSkinShaders {
    RtShaderBytecodeSpan skinActorsCs;
    RtShaderBytecodeSpan copyPrevVertsCs;
    RtShaderBytecodeSpan unpackViewmodelCs;
    RtShaderBytecodeSpan velocityVs;
    RtShaderBytecodeSpan velocityPs;
};

// CPU-side rest-pose model registration payload (sourced from VPK .vmdl_c via MapData
// or built-in procedural humanoid/weapon fallback).
struct RtActorRestModelDesc {
    std::string                  modelKey;       // normalized .vmdl path or fallback token
    std::vector<RestSkinVertex>  vertices;
    std::vector<uint32_t>        indices;
    std::vector<uint16_t>        triMaterialIds; // optional per-triangle RayMaterial index
    std::vector<std::string>     boneNames;      // skeleton bone names in bind-pose order
    std::vector<RtFloat3x4>      invBindPoses;   // optional inverse bind matrices (identity if empty)
    uint32_t                     defaultMatId = 0u;
    bool                         isWeapon = false;
};

// Main-thread captured pose for one live entity (player pawn, ragdoll, weapon,
// or bone-merged wearable). Contains ZERO raw engine pointers (safe across threads).
struct RtActorPoseSnapshot {
    uint32_t                entityHandle = 0u;      // CBaseHandle::ToInt() (unique per live actor)
    uint32_t                parentHandle = 0u;      // nonzero for bone-merged wearables / held weapons
    std::string             modelKey;               // resolved model name from CModelState::m_ModelName
    RtFloat3                origin = {0, 0, 0};     // live C_BaseEntity / CGameSceneNode abs origin
    std::vector<RtFloat3x4> worldBones;             // world-space bone transforms (quaternion+pos -> 3x4)
    std::vector<std::string> boneNames;             // populated when model bone table changes
    uint32_t                instanceMask = RT_MASK_DYNAMIC_ACTORS;
    uint32_t                instanceFlags = RT_INST_FLAG_SKINNED | RT_INST_FLAG_DYNAMIC_ACTOR;
    uint32_t                overrideMatId = RT_INVALID_INDEX;
    bool                    poseFresh = true;       // false when off-frustum pelvis-vs-origin gate trips
    bool                    isFirstPersonBody = false;
    bool                    isRagdoll = false;
    bool                    isWeapon = false;
};

// Complete per-frame snapshot published by main thread and consumed on render thread.
struct RtActorFrameSnapshot {
    uint64_t                         generation = 0;
    float                            dt = 1.0f / 64.0f;
    std::vector<RtActorPoseSnapshot> actors;
};

// Viewmodel / Tier-2 SO transport description passed from D3D11 -> DX12 Sync A.
struct RtViewmodelStreamDesc {
    ID3D12Resource* packedSharedTex = nullptr; // D3D12 opened SHARED_NTHANDLE Texture2D
    uint32_t        vertexCount = 0u;          // triangle list vertex count (multiple of 3)
    uint32_t        unpackMode = 0u;           // 0 = 12B float4 pos-only, 1 = 24B uint4 packed
    uint32_t        uniformMatId = 0u;
    RtFloat4x4      currVmViewProj;
    RtFloat4x4      prevVmViewProj;
    RtFloat3        cameraPos = {0, 0, 0};     // anchor for camera-relative viewmodel TLAS placement
    bool            active = false;
};

// Diagnostic / health metrics for `mirv_filmmaker health`.
struct RtActorSkinStats {
    uint32_t registeredModels = 0u;
    uint32_t activeTier1Actors = 0u;
    uint32_t refittedBlasCount = 0u;
    uint32_t rebuiltBlasCount = 0u;
    uint32_t staleReanchoredCount = 0u;
    uint32_t disoccludedActors = 0u;
    uint32_t totalSkinnedVerts = 0u;
    uint32_t viewmodelTris = 0u;
};

// Main-thread CS2 entity & skeleton collector.
// Reads AfxEntityRegistry_{PlayerPawns,Ragdolls,Weapons} + ModelPoseAccess (SEH-guarded),
// walks bone-merged wearables/weapons via CGameSceneNode children, and applies the
// pelvis-vs-origin off-frustum staleness check. Safe to call when no demo is active.
void CollectActorSnapshots_MainThread(float dt, RtActorFrameSnapshot& outSnapshot);

// Builds a compact procedural humanoid fallback model (~280 verts, 16-bone skeleton)
// so Tier 1 skinning/BLAS/MVs function seamlessly for uncached .vmdl_c models.
RtActorRestModelDesc BuildProceduralHumanoidFallbackModel(uint32_t defaultMatId = 0u);

// Quaternion + translation -> row-major 3x4 world transform helper.
RtFloat3x4 RtQuatPosToMatrix3x4(const float pos[3], const float quatXYZW[4]);
RtFloat3x4 RtMultiply3x4(const RtFloat3x4& a, const RtFloat3x4& b);
RtFloat3x4 RtInvertRigid3x4(const RtFloat3x4& m);

// Optional caller-owned descriptor slice inside RtDxrContext::BindlessHeap() so
// RtActorSkinSystem never switches ID3D12DescriptorHeap away from the unified Sync A/B heap.
struct RtActorDescriptorSlice {
    ID3D12DescriptorHeap* heap = nullptr;      // e.g. RtDxrContext::BindlessHeap()
    uint32_t              baseIndex = 0u;      // e.g. ctx.AllocateGeneralRange(RequiredDescriptorCount())
    uint32_t              capacity = 0u;       // total descriptors reserved at [baseIndex .. baseIndex+capacity)
    uint32_t              descriptorSize = 0u; // optional (queried from device if 0)
};

class RtActorSkinSystem {
public:
    static constexpr uint32_t kMaxActiveActors   = 64u;
    static constexpr uint32_t kMaxBonesPerFrame  = 16384u; // 64 actors * up to 256 bones
    static constexpr uint32_t kMaxViewmodelVerts = 131072u; // 43,690 triangles
    static constexpr uint32_t kIdleEvictFrames   = 120u;
    static constexpr uint32_t kDescsPerActorSlot = 11u; // 6 skinning + 5 velocity

    static constexpr uint32_t RequiredDescriptorCount(uint32_t maxActors = 32u) {
        return RT_FRAME_RING_SLOTS * (maxActors + 2u) * kDescsPerActorSlot;
    }

    RtActorSkinSystem();
    ~RtActorSkinSystem();

    RtActorSkinSystem(const RtActorSkinSystem&) = delete;
    RtActorSkinSystem& operator=(const RtActorSkinSystem&) = delete;

    // Render-thread lifecycle (Guardrail #5: all D3D12 create/destroy on render thread).
    // Pass `externalDescSlice` from RtDxrContext::BindlessHeap() to share the unified Sync A/B heap;
    // omit (nullptr) only for standalone tests to allocate a private fallback heap.
    bool Initialize(ID3D12Device5* device,
                    const RtActorSkinShaders& shaders,
                    std::string& outError,
                    const RtActorDescriptorSlice* externalDescSlice = nullptr);
    void Shutdown();
    void OnMapUnloaded(); // Releases per-entity slots while keeping PSOs and device alive.

    // Thread-safe main->render snapshot handoff.
    void PublishSnapshot(RtActorFrameSnapshot&& snapshot);

    // Registers an immutable rest-pose model onto GPU DEFAULT heap (upload recorded on cmdList).
    bool RegisterModel(ID3D12GraphicsCommandList4* uploadCmdList,
                       const RtActorRestModelDesc& desc,
                       std::string& outError);
    bool HasModel(const std::string& modelKey) const;

    // Sync A Stage 1: Uploads bone palettes into slot ring, dispatches SkinActorsCS +
    // CopyPrevVertsCS (on spawn) + UnpackViewmodelCS, runs batched ALLOW_UPDATE BLAS
    // refits for all Tier 1 actors and PREFER_FAST_BUILD rebuild for viewmodelBlas.
    bool RecordSkinAndBlasUpdate(ID3D12GraphicsCommandList4* cmdList,
                                 uint32_t frameSlot,
                                 const RtLightingFrameParams& frameParams,
                                 D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                 const RtViewmodelStreamDesc& viewmodel,
                                 bool advanceHistory);

    // Sync A Stage 2: Rasterizes exact per-vertex skinned motion vectors into IN_MV
    // (RGBA16F) for all active Tier 1 actors and viewmodel with DepthBias + linear-Z guard.
    // Pass `depthDsv = {0}` when using D3D11-shared linear `sceneViewZRes` only (no DX12 DSV).
    void RecordTier1VelocityPass(ID3D12GraphicsCommandList4* cmdList,
                                 uint32_t frameSlot,
                                 const RtLightingFrameParams& frameParams,
                                 D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbGpuVa,
                                 D3D12_CPU_DESCRIPTOR_HANDLE mvRtv,
                                 D3D12_CPU_DESCRIPTOR_HANDLE depthDsv,
                                 ID3D12Resource* sceneViewZRes,
                                 ID3D12Resource* matMetaFlagsRes,
                                 const RtViewmodelStreamDesc& viewmodel);

    // Populates TLAS instance descriptors and 80 B RayInstanceInfo entries for RtRayScene.
    // Writes geometry SRVs into `bindlessHeap` at `bindlessGeoHeapBase + localIdx` (default
    // `RtDxrContext::kBindlessGeoBase = 6144`) and stores 0-based `localIdx` in `RayInstanceInfo`.
    void AppendTlasInstances(std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& outDescs,
                             std::vector<RayInstanceInfo>& outInfos,
                             uint32_t& inOutGeoLocalSlot,
                             ID3D12DescriptorHeap* bindlessHeap = nullptr,
                             uint32_t descriptorIncrement = 0u,
                             uint32_t bindlessGeoHeapBase = 4608u,
                             uint32_t bindlessGeoCapacity = 4096u) const;

    RtActorSkinStats GetStats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Filmmaker::RtLighting
