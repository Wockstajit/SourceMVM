#define NOMINMAX
#include "RtGpuProfiler.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace Filmmaker::RtLighting {
namespace {

constexpr float kEmaAlpha = 0.125f; // 8-frame EMA

float UpdateEma(float prev, float sample) noexcept {
    return (prev <= 0.0f) ? sample : (prev * (1.0f - kEmaAlpha) + sample * kEmaAlpha);
}

} // namespace

float RtGpuProfileSnapshot::ScopeMs(RtGpuScope scope) const noexcept {
    switch (scope) {
    case RtGpuScope::GbufSkinTlas: return gbufSkinTlas;
    case RtGpuScope::MatOverride:  return matOverride;
    case RtGpuScope::DirectSun:    return directSun;
    case RtGpuScope::DirectLocal:  return directLocal;
    case RtGpuScope::GiSharcAir:   return giSharcAir;
    case RtGpuScope::GiRestir:     return giRestir;
    case RtGpuScope::ReflPre:      return reflPre;
    case RtGpuScope::Denoiser:     return denoiser;
    case RtGpuScope::ReflPostSky:  return reflPostSky;
    case RtGpuScope::Froxels:      return froxels;
    case RtGpuScope::Glass:        return glass;
    case RtGpuScope::RainDebris:   return rainDebris;
    case RtGpuScope::PostProcess:  return postProcess;
    case RtGpuScope::Sky:          return sky;
    case RtGpuScope::TotalGpu:     return totalGpuMs;
    default:                       return 0.0f;
    }
}

RtGpuProfiler::~RtGpuProfiler() {
    Shutdown();
}

bool RtGpuProfiler::Initialize(ID3D12Device *device, ID3D12CommandQueue *queue) {
    Shutdown();
    if (!device || !queue) {
        return false;
    }

    UINT64 freq = 0u;
    if (FAILED(queue->GetTimestampFrequency(&freq)) || freq == 0u) {
        return false;
    }

    D3D12_QUERY_HEAP_DESC qhd{};
    qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qhd.Count = kTotalQueries;
    qhd.NodeMask = 0u;
    if (FAILED(device->CreateQueryHeap(&qhd, IID_PPV_ARGS(&queryHeap_)))) {
        Shutdown();
        return false;
    }
    queryHeap_->SetName(L"RtGpuProfilerQueryHeap");

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = kReadbackBytes;
    rd.Height = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = 1u;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_NONE;

    if (FAILED(device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
            IID_PPV_ARGS(&readbackBuf_)))) {
        Shutdown();
        return false;
    }
    readbackBuf_->SetName(L"RtGpuProfilerReadback");

    void *mapped = nullptr;
    D3D12_RANGE fullRead{0u, static_cast<SIZE_T>(kReadbackBytes)};
    if (FAILED(readbackBuf_->Map(0u, &fullRead, &mapped)) || !mapped) {
        Shutdown();
        return false;
    }

    readbackMapped_ = static_cast<const uint64_t *>(mapped);
    timestampFreq_ = freq;
    ready_ = true;
    ResetHistory();
    return true;
}

void RtGpuProfiler::Shutdown() {
    if (readbackBuf_ && readbackMapped_) {
        D3D12_RANGE writeNone{0u, 0u};
        readbackBuf_->Unmap(0u, &writeNone);
    }
    readbackMapped_ = nullptr;
    readbackBuf_.Reset();
    queryHeap_.Reset();
    timestampFreq_ = 0u;
    ready_ = false;
    ResetHistory();
}

void RtGpuProfiler::ResetHistory() {
    for (auto &s : slots_) {
        s.Reset();
    }
    std::lock_guard<std::mutex> lock(statsMutex_);
    lastMs_.fill(0.0f);
    emaMs_.fill(0.0f);
    lastSyncAMs_ = 0.0f;
    lastSyncBMs_ = 0.0f;
    emaSyncAMs_ = 0.0f;
    emaSyncBMs_ = 0.0f;
    completedFrames_ = 0u;
}

double RtGpuProfiler::ReadPairMs(uint32_t slot, uint32_t pairIdx) const noexcept {
    if (!readbackMapped_ || timestampFreq_ == 0u || slot >= RT_FRAME_RING_SLOTS || pairIdx >= kPairsPerSlot) {
        return 0.0;
    }
    const uint32_t base = slot * kQueriesPerSlot + pairIdx * 2u;
    const uint64_t t0 = readbackMapped_[base];
    const uint64_t t1 = readbackMapped_[base + 1u];
    if (t1 <= t0) {
        return 0.0;
    }
    const double ms = (static_cast<double>(t1 - t0) * 1000.0) / static_cast<double>(timestampFreq_);
    // Clamp absurd driver clock discontinuities (e.g. sleep/resume) cleanly.
    return (ms > 0.0 && ms < 60000.0) ? ms : 0.0;
}

void RtGpuProfiler::ResolvePairMask(ID3D12GraphicsCommandList *cmdList, uint32_t slot, uint32_t pairMask) {
    if (!ready_ || !cmdList || !queryHeap_ || !readbackBuf_ || slot >= RT_FRAME_RING_SLOTS || pairMask == 0u) {
        return;
    }
    const uint32_t slotQueryBase = slot * kQueriesPerSlot;
    // Coalesce contiguous active pair bits into minimal ResolveQueryData calls while strictly
    // resolving ONLY pairs whose Begin AND End timestamps were both written on this command list.
    uint32_t pair = 0u;
    while (pair < kPairsPerSlot) {
        if ((pairMask & (1u << pair)) == 0u) {
            ++pair;
            continue;
        }
        const uint32_t runStart = pair;
        while (pair < kPairsPerSlot && (pairMask & (1u << pair)) != 0u) {
            ++pair;
        }
        const uint32_t runPairs = pair - runStart;
        const uint32_t startQuery = slotQueryBase + runStart * 2u;
        const uint32_t numQueries = runPairs * 2u;
        cmdList->ResolveQueryData(
            queryHeap_.Get(),
            D3D12_QUERY_TYPE_TIMESTAMP,
            startQuery,
            numQueries,
            readbackBuf_.Get(),
            static_cast<UINT64>(startQuery) * sizeof(uint64_t));
    }
}

void RtGpuProfiler::CollectCompletedSlot(uint32_t slot) {
    if (!ready_ || slot >= RT_FRAME_RING_SLOTS) {
        return;
    }
    SlotState &st = slots_[slot];
    if (!st.hasSubmittedData) {
        st.Reset();
        return;
    }

    std::array<double, kScopeCount> scopeMs = st.accumScopeMs;
    uint32_t recordedScopes = st.chunkRecordedScopes;
    double syncAMs = st.accumSyncAMs;
    double syncBMs = st.accumSyncBMs;
    bool hasSyncA = st.chunkRecordedSyncA;
    bool hasSyncB = st.chunkRecordedSyncB;

    // Collect remaining resolved Sync A pairs [0..15] and Sync B pairs [16..31].
    for (uint32_t i = 0u; i < kScopeCount; ++i) {
        const uint32_t pairA = i;
        const uint32_t pairB = kPairsPerPhase + i;
        if ((st.pendingPairs & (1u << pairA)) != 0u) {
            scopeMs[i] += ReadPairMs(slot, pairA);
            recordedScopes |= (1u << i);
        }
        if ((st.pendingPairs & (1u << pairB)) != 0u) {
            scopeMs[i] += ReadPairMs(slot, pairB);
            recordedScopes |= (1u << i);
        }
    }

    const uint32_t spanPairA = kPhaseSpanPair;
    const uint32_t spanPairB = kPairsPerPhase + kPhaseSpanPair;
    if ((st.pendingPairs & (1u << spanPairA)) != 0u) {
        syncAMs += ReadPairMs(slot, spanPairA);
        hasSyncA = true;
    }
    if ((st.pendingPairs & (1u << spanPairB)) != 0u) {
        syncBMs += ReadPairMs(slot, spanPairB);
        hasSyncB = true;
    }

    // If caller did not explicitly bracket TotalGpu, derive it from Sync A + Sync B GPU spans
    // (excluding CS2 D3D11 work between Sync A and Sync B), falling back to pass sum if standalone.
    const uint32_t totalIdx = static_cast<uint32_t>(RtGpuScope::TotalGpu);
    if ((recordedScopes & (1u << totalIdx)) == 0u) {
        if (hasSyncA || hasSyncB) {
            scopeMs[totalIdx] = syncAMs + syncBMs;
            recordedScopes |= (1u << totalIdx);
        } else if (recordedScopes != 0u) {
            double sum = 0.0;
            for (uint32_t i = 0u; i < totalIdx; ++i) {
                sum += scopeMs[i];
            }
            scopeMs[totalIdx] = sum;
            recordedScopes |= (1u << totalIdx);
        }
    }

    st.Reset();

    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        for (uint32_t i = 0u; i < kScopeCount; ++i) {
            if ((recordedScopes & (1u << i)) != 0u) {
                const float ms = static_cast<float>(scopeMs[i]);
                lastMs_[i] = ms;
                emaMs_[i] = UpdateEma(emaMs_[i], ms);
            } else {
                // Disabled/skipped passes immediately report exact 0.00 ms (#321 §4).
                lastMs_[i] = 0.0f;
                emaMs_[i] = 0.0f;
            }
        }
        if (hasSyncA) {
            const float msA = static_cast<float>(syncAMs);
            lastSyncAMs_ = msA;
            emaSyncAMs_ = UpdateEma(emaSyncAMs_, msA);
        } else {
            lastSyncAMs_ = 0.0f;
            emaSyncAMs_ = 0.0f;
        }
        if (hasSyncB) {
            const float msB = static_cast<float>(syncBMs);
            lastSyncBMs_ = msB;
            emaSyncBMs_ = UpdateEma(emaSyncBMs_, msB);
        } else {
            lastSyncBMs_ = 0.0f;
            emaSyncBMs_ = 0.0f;
        }
        ++completedFrames_;
    }
}

void RtGpuProfiler::BeginSyncPass(ID3D12GraphicsCommandList *cmdList, uint32_t slot, bool isSyncB) {
    if (!ready_ || !cmdList || !queryHeap_ || slot >= RT_FRAME_RING_SLOTS) {
        return;
    }
    SlotState &st = slots_[slot];
    st.inSyncB = isSyncB;
    st.openScopeMask = 0u;
    st.cmdCompletedPairs = 0u;

    const uint32_t phaseBasePair = isSyncB ? kPairsPerPhase : 0u;
    const uint32_t spanPair = phaseBasePair + kPhaseSpanPair;
    const uint32_t beginQuery = slot * kQueriesPerSlot + spanPair * 2u;
    cmdList->EndQuery(queryHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, beginQuery);

    // Re-open any user scopes that spanned an offline SubmitOfflineChunkAndReset() boundary.
    if (st.reopenScopeMask != 0u) {
        const uint32_t mask = st.reopenScopeMask;
        st.reopenScopeMask = 0u;
        for (uint32_t i = 0u; i < kScopeCount; ++i) {
            if ((mask & (1u << i)) != 0u) {
                BeginScope(cmdList, slot, static_cast<RtGpuScope>(i));
            }
        }
    }
}

void RtGpuProfiler::EndAndResolveSyncPass(ID3D12GraphicsCommandList *cmdList, uint32_t slot, bool isSyncB,
                                          bool preserveOpenScopesForNextChunk) {
    if (!ready_ || !cmdList || !queryHeap_ || slot >= RT_FRAME_RING_SLOTS) {
        return;
    }
    SlotState &st = slots_[slot];
    const uint32_t phaseBasePair = isSyncB ? kPairsPerPhase : 0u;

    // Gracefully close any still-open user scopes so every BeginQuery has a matching EndQuery.
    const uint32_t stillOpen = st.openScopeMask;
    if (stillOpen != 0u) {
        for (uint32_t i = 0u; i < kScopeCount; ++i) {
            if ((stillOpen & (1u << i)) != 0u) {
                EndScope(cmdList, slot, static_cast<RtGpuScope>(i));
            }
        }
    }
    st.reopenScopeMask = preserveOpenScopesForNextChunk ? stillOpen : 0u;

    // Close the phase outer span timestamp.
    const uint32_t spanPair = phaseBasePair + kPhaseSpanPair;
    const uint32_t endQuery = slot * kQueriesPerSlot + spanPair * 2u + 1u;
    cmdList->EndQuery(queryHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, endQuery);
    st.cmdCompletedPairs |= (1u << spanPair);

    ResolvePairMask(cmdList, slot, st.cmdCompletedPairs);
    st.pendingPairs |= st.cmdCompletedPairs;
    st.hasSubmittedData = true;
}

void RtGpuProfiler::AccumulateOfflineChunk(uint32_t slot) {
    if (!ready_ || slot >= RT_FRAME_RING_SLOTS) {
        return;
    }
    SlotState &st = slots_[slot];
    const uint32_t phaseBasePair = st.inSyncB ? kPairsPerPhase : 0u;
    const uint32_t resolved = st.cmdCompletedPairs;

    for (uint32_t i = 0u; i < kScopeCount; ++i) {
        const uint32_t pairIdx = phaseBasePair + i;
        if ((resolved & (1u << pairIdx)) != 0u) {
            st.accumScopeMs[i] += ReadPairMs(slot, pairIdx);
            st.chunkRecordedScopes |= (1u << i);
            st.pendingPairs &= ~(1u << pairIdx);
        }
    }

    const uint32_t spanPair = phaseBasePair + kPhaseSpanPair;
    if ((resolved & (1u << spanPair)) != 0u) {
        if (st.inSyncB) {
            st.accumSyncBMs += ReadPairMs(slot, spanPair);
            st.chunkRecordedSyncB = true;
        } else {
            st.accumSyncAMs += ReadPairMs(slot, spanPair);
            st.chunkRecordedSyncA = true;
        }
        st.pendingPairs &= ~(1u << spanPair);
    }

    st.cmdCompletedPairs = 0u;
    st.openScopeMask = 0u;
    st.hasSubmittedData = true;
}

void RtGpuProfiler::BeginScope(ID3D12GraphicsCommandList *cmdList, uint32_t slot, RtGpuScope scope) {
    if (!ready_ || !cmdList || !queryHeap_ || slot >= RT_FRAME_RING_SLOTS) {
        return;
    }
    const uint32_t idx = static_cast<uint32_t>(scope);
    if (idx >= kScopeCount) {
        return;
    }
    SlotState &st = slots_[slot];
    const uint32_t phaseBasePair = st.inSyncB ? kPairsPerPhase : 0u;
    const uint32_t pairIdx = phaseBasePair + idx;
    const uint32_t beginQuery = slot * kQueriesPerSlot + pairIdx * 2u;

    cmdList->EndQuery(queryHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, beginQuery);
    st.openScopeMask |= (1u << idx);
}

void RtGpuProfiler::EndScope(ID3D12GraphicsCommandList *cmdList, uint32_t slot, RtGpuScope scope) {
    if (!ready_ || !cmdList || !queryHeap_ || slot >= RT_FRAME_RING_SLOTS) {
        return;
    }
    const uint32_t idx = static_cast<uint32_t>(scope);
    if (idx >= kScopeCount) {
        return;
    }
    SlotState &st = slots_[slot];
    if ((st.openScopeMask & (1u << idx)) == 0u) {
        return;
    }
    const uint32_t phaseBasePair = st.inSyncB ? kPairsPerPhase : 0u;
    const uint32_t pairIdx = phaseBasePair + idx;
    const uint32_t endQuery = slot * kQueriesPerSlot + pairIdx * 2u + 1u;

    cmdList->EndQuery(queryHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, endQuery);
    st.openScopeMask &= ~(1u << idx);
    st.cmdCompletedPairs |= (1u << pairIdx);
}

RtGpuProfileSnapshot RtGpuProfiler::BuildSnapshot(const std::array<float, kScopeCount> &scopes,
                                                  float syncAMs, float syncBMs,
                                                  uint64_t frames, bool valid) noexcept {
    RtGpuProfileSnapshot s{};
    s.gbufSkinTlas = scopes[static_cast<uint32_t>(RtGpuScope::GbufSkinTlas)];
    s.matOverride  = scopes[static_cast<uint32_t>(RtGpuScope::MatOverride)];
    s.directSun    = scopes[static_cast<uint32_t>(RtGpuScope::DirectSun)];
    s.directLocal  = scopes[static_cast<uint32_t>(RtGpuScope::DirectLocal)];
    s.giSharcAir   = scopes[static_cast<uint32_t>(RtGpuScope::GiSharcAir)];
    s.giRestir     = scopes[static_cast<uint32_t>(RtGpuScope::GiRestir)];
    s.reflPre      = scopes[static_cast<uint32_t>(RtGpuScope::ReflPre)];
    s.denoiser     = scopes[static_cast<uint32_t>(RtGpuScope::Denoiser)];
    s.reflPostSky  = scopes[static_cast<uint32_t>(RtGpuScope::ReflPostSky)];
    s.froxels      = scopes[static_cast<uint32_t>(RtGpuScope::Froxels)];
    s.glass        = scopes[static_cast<uint32_t>(RtGpuScope::Glass)];
    s.rainDebris   = scopes[static_cast<uint32_t>(RtGpuScope::RainDebris)];
    s.postProcess  = scopes[static_cast<uint32_t>(RtGpuScope::PostProcess)];
    s.sky          = scopes[static_cast<uint32_t>(RtGpuScope::Sky)];
    s.totalGpuMs  = scopes[static_cast<uint32_t>(RtGpuScope::TotalGpu)];
    s.syncAGpuMs   = syncAMs;
    s.syncBGpuMs   = syncBMs;
    s.completedFrames = frames;
    s.valid = valid;
    return s;
}

RtGpuProfileSnapshot RtGpuProfiler::Snapshot() const {
    std::lock_guard<std::mutex> lock(statsMutex_);
    return BuildSnapshot(emaMs_, emaSyncAMs_, emaSyncBMs_, completedFrames_, ready_ && completedFrames_ > 0u);
}

RtGpuProfileSnapshot RtGpuProfiler::LastFrameSnapshot() const {
    std::lock_guard<std::mutex> lock(statsMutex_);
    return BuildSnapshot(lastMs_, lastSyncAMs_, lastSyncBMs_, completedFrames_, ready_ && completedFrames_ > 0u);
}

const char *RtGpuProfiler::ScopeName(RtGpuScope scope) noexcept {
    switch (scope) {
    case RtGpuScope::GbufSkinTlas: return "gbufSkinTlas";
    case RtGpuScope::MatOverride:  return "matOverride";
    case RtGpuScope::DirectSun:    return "directSun";
    case RtGpuScope::DirectLocal:  return "directLocal";
    case RtGpuScope::GiSharcAir:   return "giSharcAir";
    case RtGpuScope::GiRestir:     return "giRestir";
    case RtGpuScope::ReflPre:      return "reflPre";
    case RtGpuScope::Denoiser:     return "denoiser";
    case RtGpuScope::ReflPostSky:  return "reflPostSky";
    case RtGpuScope::Froxels:      return "froxels";
    case RtGpuScope::Glass:        return "glass";
    case RtGpuScope::RainDebris:   return "rainDebris";
    case RtGpuScope::PostProcess:  return "postProcess";
    case RtGpuScope::Sky:          return "sky";
    case RtGpuScope::TotalGpu:     return "totalGpuMs";
    default:                       return "unknown";
    }
}

std::string RtGpuProfiler::FormatStatusBreakdown() const {
    const RtGpuProfileSnapshot s = Snapshot();
    char buf[384]{};
    std::snprintf(
        buf, sizeof(buf),
        "gpuMs=%.2f [gbuf=%.2f mat=%.2f sun=%.2f di=%.2f gi=%.2f refl=%.2f den=%.2f vol=%.2f glass=%.2f rain=%.2f sky=%.2f post=%.2f]",
        s.totalGpuMs,
        s.gbufSkinTlas,
        s.matOverride,
        s.directSun,
        s.directLocal,
        s.giSharcAir + s.giRestir,
        s.reflPre + s.reflPostSky,
        s.denoiser,
        s.froxels,
        s.glass,
        s.rainDebris,
        s.sky,
        s.postProcess);
    return std::string(buf);
}

std::string RtGpuProfiler::FormatPassMsJson() const {
    const RtGpuProfileSnapshot s = Snapshot();
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2)
        << "{"
        << "\"gbufSkinTlas\":" << s.gbufSkinTlas << ","
        << "\"matOverride\":" << s.matOverride << ","
        << "\"directSun\":" << s.directSun << ","
        << "\"directLocal\":" << s.directLocal << ","
        << "\"giSharcAir\":" << s.giSharcAir << ","
        << "\"giRestir\":" << s.giRestir << ","
        << "\"reflPre\":" << s.reflPre << ","
        << "\"denoiser\":" << s.denoiser << ","
        << "\"reflPostSky\":" << s.reflPostSky << ","
        << "\"froxels\":" << s.froxels << ","
        << "\"glass\":" << s.glass << ","
        << "\"rainDebris\":" << s.rainDebris << ","
        << "\"postProcess\":" << s.postProcess << ","
        << "\"sky\":" << s.sky << ","
        << "\"totalGpuMs\":" << s.totalGpuMs
        << "}";
    return oss.str();
}

} // namespace Filmmaker::RtLighting
