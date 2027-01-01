#pragma once

// Unified same-adapter DXR 1.1 (ID3D12Device5) + D3D11<->D3D12 shared NT-fence /
// shared NT-handle Texture2D interop context for the SourceMVM replacement RT renderer.
//
// Invariants enforced (#48, #49, #53):
//   - Same IDXGIAdapter as CS2's ID3D11Device (D3D12_RAYTRACING_TIER_1_1, SM 6.5).
//   - kFrameSlots = 3 (RT_FRAME_RING_SLOTS) with dual allocators (allocA / allocB) per slot.
//   - Two GPU-only shared fence hops per frame (Sync A & Sync B): zero CPU waits on frame N;
//     CPU only waits on slot (N - 3) fence completion.
//   - Strict Texture2D-only SHARED_NTHANDLE rule: NEVER shares depth-stencil, ID3D11Buffer,
//     Texture3D, or MSAA surfaces.
//   - Safe Drain() on teardown/resize, PollRelease() on disable, and failedSubmission latch.

#include "RtLightingAbi.h"
#include "RtGpuProfiler.h"

#include <d3d11.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace Filmmaker::RtLighting {

struct SharedTexture2D {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> d3d11Tex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> d3d11Srv;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> d3d11Rtv;
    Microsoft::WRL::ComPtr<ID3D12Resource> d3d12Res;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    UINT width = 0;
    UINT height = 0;
    uint32_t srvHeapIndex = RT_INVALID_INDEX;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;

    bool IsValid() const {
        return d3d11Tex && d3d11Srv && d3d12Res && width > 0 && height > 0 && srvHeapIndex != RT_INVALID_INDEX;
    }
};

struct PrivateTexture2D {
    Microsoft::WRL::ComPtr<ID3D12Resource> res;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    UINT width = 0;
    UINT height = 0;
    uint32_t srvHeapIndex = RT_INVALID_INDEX;
    uint32_t uavHeapIndex = RT_INVALID_INDEX;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;

    bool IsValid() const { return res && width > 0 && height > 0; }
};

enum class SyncPhase : uint32_t {
    Idle = 0,
    SyncA = 1,
    BetweenAAndB = 2,
    SyncB = 3,
};

class RtDxrContext {
public:
    // Unified shader-visible CBV/SRV/UAV descriptor heap layout (26,624 total descriptors):
    //   [0     ..  6143] : General SRV/UAV/CBV pool (shared textures, UAV outputs, TLAS, tables)
    //   [6144  .. 10239] : Bindless geometry buffer SRVs (space2 VBs, space3 IBs, space4 TriMats)
    //   [10240 .. 26623] : Bindless Texture2D SRVs (space1 g_tex[], 16,384 slots)
    static constexpr uint32_t kGeneralDescBase     = 0u;
    static constexpr uint32_t kGeneralDescCapacity = 6144u;
    static constexpr uint32_t kBindlessGeoBase     = kGeneralDescBase + kGeneralDescCapacity;
    static constexpr uint32_t kBindlessGeoCapacity = 4096u;
    static constexpr uint32_t kBindlessTexBase     = kBindlessGeoBase + kBindlessGeoCapacity;
    static constexpr uint32_t kBindlessTexCapacity = 16384u;
    static constexpr uint32_t kTotalDescCount      = kBindlessTexBase + kBindlessTexCapacity;

    static constexpr UINT kFrameSlots = RT_FRAME_RING_SLOTS;
    static constexpr UINT64 kFrameParamsSliceBytes = (UINT64(sizeof(RtLightingFrameParams)) + 255ull) & ~255ull;

    RtDxrContext() = default;
    ~RtDxrContext();

    RtDxrContext(const RtDxrContext &) = delete;
    RtDxrContext &operator=(const RtDxrContext &) = delete;

    // Lifecycle
    bool Initialize(ID3D11Device *d3d11Device);
    void Shutdown();
    void RequestRelease();
    bool PollRelease();
    void Drain() noexcept;
    void WaitIdle();
    bool OnResize(UINT width, UINT height);

    // 2-Sync-Point GPU-only D3D11 <-> D3D12 frame boundaries (zero CPU stalls in steady state).
    bool SyncA_Begin(ID3D11DeviceContext *immediate, const RtLightingFrameParams &frameParams);
    // Updates the active unsubmitted Sync A (slice 0 + cachedFrameParamsA) or Sync B (slice 1) CBV
    // in place before SyncA_End / SyncB_End (e.g., to stamp activeTlasInstances after TLAS rebuild).
    bool UpdateActiveFrameParams(const RtLightingFrameParams &frameParams);
    // Phase 6 TDR-safe offline chunk boundary: closes & executes the active DX12 command list,
    // signals and waits on the internal DX12 fence (keeping each <=4-spp chunk well under the 2s
    // Windows TDR limit without touching D3D11), resets the allocator & command list, rebinds
    // BindlessHeap(), and optionally updates the active FrameParams CBV slice for the next chunk.
    bool SubmitOfflineChunkAndReset(const RtLightingFrameParams *nextChunkFrameParams = nullptr);
    bool SyncA_End(ID3D11DeviceContext *immediate);
    bool SyncB_Begin(ID3D11DeviceContext *immediate, const RtLightingFrameParams *optionalFrameParams = nullptr);
    bool SyncB_End(ID3D11DeviceContext *immediate);

    // Strict Texture2D-only SHARED_NTHANDLE interop manager.
    // Rejects depth-stencil formats/bindings, buffers, Texture3D, and MSAA (SampleDesc.Count > 1).
    static bool IsAllowedSharedTextureFormat(DXGI_FORMAT format) noexcept;
    bool CreateSharedTexture2D(UINT width, UINT height, DXGI_FORMAT format, bool createD3D11Rtv,
                               SharedTexture2D &out, const char *debugName = nullptr);
    bool ImportSharedTexture2D(ID3D11Texture2D *existingSharedD3D11Tex, SharedTexture2D &out,
                               const char *debugName = nullptr);
    void ReleaseSharedTexture2D(SharedTexture2D &tex);

    // Private DX12 Texture2D (internal UAV/SRV targets) + safe CopyResource to shared NT-handle output.
    bool CreatePrivateTexture2D(UINT width, UINT height, DXGI_FORMAT format, bool allowUav,
                                PrivateTexture2D &out, const char *debugName = nullptr);
    void ReleasePrivateTexture2D(PrivateTexture2D &tex);
    void CopyPrivateToShared(ID3D12GraphicsCommandList4 *cmdList, PrivateTexture2D &src, SharedTexture2D &dst);

    // Synchronous one-shot upload/BLAS-build helper (drains ring slots safely before running).
    bool ExecuteUploadAndWait(const std::function<void(ID3D12GraphicsCommandList4 *)> &recordFn);

    // D3D12 buffer & barrier helpers
    Microsoft::WRL::ComPtr<ID3D12Resource> CreateBuffer(
        UINT64 bytes,
        D3D12_HEAP_TYPE heapType,
        D3D12_RESOURCE_STATES initialState,
        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE,
        const void *initialData = nullptr);

    static D3D12_RESOURCE_BARRIER Transition(
        ID3D12Resource *res,
        D3D12_RESOURCE_STATES before,
        D3D12_RESOURCE_STATES after,
        UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
    static D3D12_RESOURCE_BARRIER UavBarrier(ID3D12Resource *res = nullptr);

    // Descriptor heap allocation & handle lookup
    uint32_t AllocateGeneralDescriptor();
    uint32_t AllocateGeneralRange(uint32_t count);
    void FreeGeneralDescriptor(uint32_t heapIdx);
    void FreeGeneralRange(uint32_t heapBase, uint32_t count);

    uint32_t AllocateGeoDescriptor(); // Returns local index [0 .. kBindlessGeoCapacity - 1]
    void FreeGeoDescriptor(uint32_t localIdx);
    void ResetGeoDescriptors();

    uint32_t AllocateTexDescriptor(); // Returns local index [0 .. kBindlessTexCapacity - 1]
    void FreeTexDescriptor(uint32_t localIdx);
    void ResetTexDescriptors();

    D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle(uint32_t heapIndex) const;
    D3D12_GPU_DESCRIPTOR_HANDLE GpuHandle(uint32_t heapIndex) const;
    D3D12_CPU_DESCRIPTOR_HANDLE GeoCpuHandle(uint32_t localIdx) const;
    D3D12_CPU_DESCRIPTOR_HANDLE TexCpuHandle(uint32_t localIdx) const;
    D3D12_GPU_DESCRIPTOR_HANDLE BindlessGeoTableGpuHandle() const;
    D3D12_GPU_DESCRIPTOR_HANDLE BindlessTexTableGpuHandle() const;

    // Zero-stall per-pass DX12 GPU timestamp profiler (#321 §4, 1.5 KiB readback ring).
    RtGpuProfiler &Profiler() { return profiler_; }
    const RtGpuProfiler &Profiler() const { return profiler_; }
    void BeginProfileScope(RtGpuScope scope);
    void EndProfileScope(RtGpuScope scope);
    ScopedRtGpuProfile ScopeProfile(RtGpuScope scope);

    // Public DX12 & D3D11 getters for RtRayScene and Phase 1-4 modules
    ID3D11Device *D3D11Device() const { return d3d11Device_.Get(); }
    ID3D11Device5 *D3D11Device5() const { return d3d11Device5_.Get(); }
    IDXGIAdapter1 *Adapter() const noexcept { return adapter_.Get(); }
    ID3D12Device5 *Device5() const { return d3d12Device_.Get(); }
    ID3D12CommandQueue *CommandQueue() const { return queue_.Get(); }
    ID3D12GraphicsCommandList4 *CmdList() const { return activeList_; }
    ID3D12GraphicsCommandList4 *CmdListA() const { return listA_.Get(); }
    ID3D12GraphicsCommandList4 *CmdListB() const { return listB_.Get(); }
    ID3D12DescriptorHeap *BindlessHeap() const { return srvUavHeap_.Get(); }
    ID3D11Fence *SharedFenceD3D11() const { return sharedFenceD3D11_.Get(); }
    ID3D12Fence *SharedFenceD3D12() const { return sharedFenceD3D12_.Get(); }
    D3D12_GPU_VIRTUAL_ADDRESS FrameParamsGpuAddress() const;
    UINT DescriptorSize() const { return descriptorSize_; }
    UINT CurrentSlotIndex() const { return nextSlot_; }
    UINT Width() const { return width_; }
    UINT Height() const { return height_; }
    uint64_t ResizeGeneration() const { return resizeGeneration_; }
    SyncPhase ActiveSyncPhase() const { return activePhase_; }

    bool IsReady() const { return d3d12Ready_ && !failedSubmission_; }
    bool FailedSubmission() const { return failedSubmission_; }
    bool DredEnabled() const { return dredEnabled_; }
    bool DebugLayerEnabled() const { return debugLayerEnabled_; }
    void LatchSubmissionFailure(const std::string &reason);
    std::string CaptureDredReport() const;
    std::string AdapterName() const;
    std::string LastError() const;
    std::string StatusSummary() const;

private:
    struct FrameSlot {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocA;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocB;
        // 2x kFrameParamsSliceBytes: slice 0 = Sync A CBV, slice 1 = Sync B CBV (zero CPU/GPU race).
        Microsoft::WRL::ComPtr<ID3D12Resource> frameParamsUpload;
        uint8_t *frameParamsMapped = nullptr;
        RtLightingFrameParams cachedFrameParamsA{};
        UINT64 fenceValueA = 0;
        UINT64 fenceValueB = 0;
        UINT64 fenceValue = 0;
    };

    void WaitForFence(UINT64 target);
    void ReleaseD3D12Objects(bool keepD3D11Device);
    void SetLastError(const std::string &msg);
    void LogDebugErrorsIfEnabled() const;
    void InitDescriptorAllocators();

    mutable std::recursive_mutex mutex_;

    Microsoft::WRL::ComPtr<ID3D11Device> d3d11Device_;
    Microsoft::WRL::ComPtr<ID3D11Device5> d3d11Device5_;
    Microsoft::WRL::ComPtr<ID3D11Fence> sharedFenceD3D11_;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter_;

    Microsoft::WRL::ComPtr<ID3D12Device5> d3d12Device_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    FrameSlot slots_[kFrameSlots]{};
    UINT nextSlot_ = 0;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> listA_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> listB_;
    ID3D12GraphicsCommandList4 *activeList_ = nullptr;

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> uploadAllocator_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> uploadList_;
    RtGpuProfiler profiler_;

    Microsoft::WRL::ComPtr<ID3D12Fence> sharedFenceD3D12_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srvUavHeap_;
    UINT descriptorSize_ = 0;

    // Simple deterministic descriptor pool state
    std::vector<uint8_t> generalUsed_;
    std::vector<uint8_t> geoUsed_;
    std::vector<uint8_t> texUsed_;
    uint32_t geoCursor_ = 0;
    uint32_t texCursor_ = 0;

    HANDLE fenceEvent_ = nullptr;
    UINT64 fenceValue_ = 0;
    UINT64 lastD3D12Submitted_ = 0;
    UINT width_ = 0;
    UINT height_ = 0;
    uint64_t resizeGeneration_ = 0;
    SyncPhase activePhase_ = SyncPhase::Idle;

    bool d3d12Ready_ = false;
    bool failedSubmission_ = false;
    bool supportsTier3Bindless_ = false;
    bool dredEnabled_ = false;
    bool debugLayerEnabled_ = false;
    std::atomic<bool> releaseRequested_{false};

    std::string adapterName_;
    std::string lastError_;
};

} // namespace Filmmaker::RtLighting
