#pragma once

// Zero-stall per-pass DX12 GPU timestamp profiler (`#321` §4):
//   - Single ID3D12QueryHeap (D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 64 * RT_FRAME_RING_SLOTS = 192 queries)
//   - Single persistently mapped 1.5 KiB D3D12_HEAP_TYPE_READBACK buffer (192 * sizeof(uint64_t))
//   - Disjoint Sync A pairs [0..15] & Sync B pairs [16..31] per ring slot so Sync A & Sync B never
//     collide even if the same pass scope is profiled in both phases.
//   - Reads back frame N - 3 right after SyncA_Begin's existing WaitForFence(slot.fenceValue) -> 0 ms stall.
//   - Computes exact 8-frame EMA per active pass and snaps disabled/skipped passes immediately to 0.00 ms.
//   - Seamless multi-chunk accumulation across RtDxrContext::SubmitOfflineChunkAndReset().

#include "RtLightingAbi.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <mutex>
#include <string>

namespace Filmmaker::RtLighting {

enum class RtGpuScope : uint32_t {
    GbufSkinTlas = 0u,
    MatOverride  = 1u,
    DirectSun    = 2u,
    DirectLocal  = 3u,
    GiSharcAir   = 4u,
    GiRestir     = 5u,
    ReflPre      = 6u,
    Denoiser     = 7u,
    ReflPostSky  = 8u,
    Froxels      = 9u,
    Glass        = 10u,
    RainDebris   = 11u,
    PostProcess  = 12u,
    Sky          = 13u, // sky backdrop + live cloud layer
    TotalGpu     = 14u,
    Count        = 15u,
};

struct RtGpuProfileSnapshot {
    float gbufSkinTlas = 0.0f;
    float matOverride  = 0.0f;
    float directSun    = 0.0f;
    float directLocal  = 0.0f;
    float giSharcAir   = 0.0f;
    float giRestir     = 0.0f;
    float reflPre      = 0.0f;
    float denoiser     = 0.0f;
    float reflPostSky  = 0.0f;
    float froxels      = 0.0f;
    float glass        = 0.0f;
    float rainDebris   = 0.0f;
    float postProcess  = 0.0f;
    float sky          = 0.0f;
    float totalGpuMs   = 0.0f;
    float syncAGpuMs   = 0.0f;
    float syncBGpuMs   = 0.0f;
    uint64_t completedFrames = 0u;
    bool valid = false;

    float ScopeMs(RtGpuScope scope) const noexcept;
};

class RtGpuProfiler {
public:
    static constexpr uint32_t kScopeCount      = static_cast<uint32_t>(RtGpuScope::Count);
    static constexpr uint32_t kPairsPerPhase   = 16u; // [0..14] user scopes, [15] phase outer span
    static constexpr uint32_t kPhaseSpanPair   = 15u;
    static_assert(kScopeCount <= kPhaseSpanPair, "GPU scopes would overlap the phase span pair");
    static constexpr uint32_t kPairsPerSlot    = kPairsPerPhase * 2u; // 32 begin/end pairs per ring slot
    static constexpr uint32_t kQueriesPerSlot  = kPairsPerSlot * 2u;  // 64 timestamp queries per ring slot
    static constexpr uint32_t kTotalQueries    = kQueriesPerSlot * RT_FRAME_RING_SLOTS; // 192 queries
    static constexpr uint64_t kReadbackBytes   = static_cast<uint64_t>(kTotalQueries) * sizeof(uint64_t); // 1536 B (1.5 KiB)

    RtGpuProfiler() = default;
    ~RtGpuProfiler();

    RtGpuProfiler(const RtGpuProfiler &) = delete;
    RtGpuProfiler &operator=(const RtGpuProfiler &) = delete;

    // Lifecycle (non-fatal if adapter reports 0 timestamp frequency)
    bool Initialize(ID3D12Device *device, ID3D12CommandQueue *queue);
    void Shutdown();
    void ResetHistory();

    bool IsReady() const noexcept { return ready_; }
    uint64_t TimestampFrequencyHz() const noexcept { return timestampFreq_; }

    // Frame ring lifecycle (invoked automatically by RtDxrContext, or directly for standalone use)
    void CollectCompletedSlot(uint32_t slot);
    void BeginSyncPass(ID3D12GraphicsCommandList *cmdList, uint32_t slot, bool isSyncB);
    void EndAndResolveSyncPass(ID3D12GraphicsCommandList *cmdList, uint32_t slot, bool isSyncB,
                               bool preserveOpenScopesForNextChunk = false);
    void AccumulateOfflineChunk(uint32_t slot);

    // Per-pass timestamp markers (safe no-ops when profiler is not ready or cmdList is null)
    void BeginScope(ID3D12GraphicsCommandList *cmdList, uint32_t slot, RtGpuScope scope);
    void EndScope(ID3D12GraphicsCommandList *cmdList, uint32_t slot, RtGpuScope scope);

    // Thread-safe readouts (EMA snaps to 0.00 ms immediately for any skipped/disabled pass)
    RtGpuProfileSnapshot Snapshot() const;
    RtGpuProfileSnapshot LastFrameSnapshot() const;

    static const char *ScopeName(RtGpuScope scope) noexcept;
    std::string FormatStatusBreakdown() const;
    std::string FormatPassMsJson() const;

private:
    struct SlotState {
        bool inSyncB = false;
        bool hasSubmittedData = false;
        uint32_t openScopeMask = 0u;      // User scopes [0..13] currently open on active cmdList
        uint32_t reopenScopeMask = 0u;    // User scopes auto-closed across offline chunk boundary
        uint32_t cmdCompletedPairs = 0u;  // Pair bits [0..31] completed in current cmdList
        uint32_t pendingPairs = 0u;       // Pair bits [0..31] resolved to readback, awaiting slot completion
        uint32_t chunkRecordedScopes = 0u;// User scope bits [0..13] accumulated from finished offline chunks
        bool chunkRecordedSyncA = false;
        bool chunkRecordedSyncB = false;
        std::array<double, kScopeCount> accumScopeMs{};
        double accumSyncAMs = 0.0;
        double accumSyncBMs = 0.0;

        void Reset() {
            inSyncB = false;
            hasSubmittedData = false;
            openScopeMask = 0u;
            reopenScopeMask = 0u;
            cmdCompletedPairs = 0u;
            pendingPairs = 0u;
            chunkRecordedScopes = 0u;
            chunkRecordedSyncA = false;
            chunkRecordedSyncB = false;
            accumScopeMs.fill(0.0);
            accumSyncAMs = 0.0;
            accumSyncBMs = 0.0;
        }
    };

    double ReadPairMs(uint32_t slot, uint32_t pairIdx) const noexcept;
    void ResolvePairMask(ID3D12GraphicsCommandList *cmdList, uint32_t slot, uint32_t pairMask);
    static RtGpuProfileSnapshot BuildSnapshot(const std::array<float, kScopeCount> &scopes,
                                              float syncAMs, float syncBMs,
                                              uint64_t frames, bool valid) noexcept;

    Microsoft::WRL::ComPtr<ID3D12QueryHeap> queryHeap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> readbackBuf_;
    const uint64_t *readbackMapped_ = nullptr;
    uint64_t timestampFreq_ = 0u;
    bool ready_ = false;

    std::array<SlotState, RT_FRAME_RING_SLOTS> slots_{};

    mutable std::mutex statsMutex_;
    std::array<float, kScopeCount> lastMs_{};
    std::array<float, kScopeCount> emaMs_{};
    float lastSyncAMs_ = 0.0f;
    float lastSyncBMs_ = 0.0f;
    float emaSyncAMs_ = 0.0f;
    float emaSyncBMs_ = 0.0f;
    uint64_t completedFrames_ = 0u;
};

class ScopedRtGpuProfile {
public:
    ScopedRtGpuProfile() = default;
    ScopedRtGpuProfile(RtGpuProfiler *profiler, ID3D12GraphicsCommandList *cmdList, uint32_t slot, RtGpuScope scope)
        : profiler_(profiler), cmdList_(cmdList), slot_(slot), scope_(scope) {
        if (profiler_ && cmdList_) {
            profiler_->BeginScope(cmdList_, slot_, scope_);
        }
    }
    ~ScopedRtGpuProfile() {
        EndNow();
    }

    ScopedRtGpuProfile(const ScopedRtGpuProfile &) = delete;
    ScopedRtGpuProfile &operator=(const ScopedRtGpuProfile &) = delete;

    ScopedRtGpuProfile(ScopedRtGpuProfile &&other) noexcept
        : profiler_(other.profiler_), cmdList_(other.cmdList_), slot_(other.slot_), scope_(other.scope_) {
        other.profiler_ = nullptr;
        other.cmdList_ = nullptr;
    }

    ScopedRtGpuProfile &operator=(ScopedRtGpuProfile &&other) noexcept {
        if (this != &other) {
            EndNow();
            profiler_ = other.profiler_;
            cmdList_ = other.cmdList_;
            slot_ = other.slot_;
            scope_ = other.scope_;
            other.profiler_ = nullptr;
            other.cmdList_ = nullptr;
        }
        return *this;
    }

    void EndNow() {
        if (profiler_ && cmdList_) {
            profiler_->EndScope(cmdList_, slot_, scope_);
        }
        profiler_ = nullptr;
        cmdList_ = nullptr;
    }

private:
    RtGpuProfiler *profiler_ = nullptr;
    ID3D12GraphicsCommandList *cmdList_ = nullptr;
    uint32_t slot_ = 0u;
    RtGpuScope scope_ = RtGpuScope::TotalGpu;
};

} // namespace Filmmaker::RtLighting
