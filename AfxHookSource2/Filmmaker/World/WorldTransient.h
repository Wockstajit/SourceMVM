#pragma once
// Immutable transient values read by render backends. Authored module globals,
// CONFIG getters and persistence never see this layer.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

namespace Filmmaker::WorldTransient {
struct State {
    std::map<std::string, std::vector<double>> fields;
    bool hasSky = false;
    std::string skyMaterial;
    bool operator==(const State& b) const { return fields == b.fields && hasSky == b.hasSky && skyMaterial == b.skyMaterial; }
};

namespace detail {
constexpr size_t kMaxFlatEntries = 64;
constexpr size_t kMaxFlatKeyWords = 6;   // 48 bytes (keys up to 47 chars + NUL)
constexpr size_t kMaxFlatKeyBytes = kMaxFlatKeyWords * sizeof(uint64_t);
constexpr size_t kMaxFlatComponents = 16;

struct FlatEntry {
    std::atomic<uint64_t> keyHash;
    std::atomic<uint64_t> keyWords[kMaxFlatKeyWords];
    std::atomic<uint32_t> compCount;
    std::atomic<uint64_t> valBits[kMaxFlatComponents];
};

// Seqlock-protected wait-free flat snapshot for render-worker Number()/Has() lookups.
// Every field in the snapshot is atomic<uint64_t/uint32_t> (relaxed load/store inside the
// sequence bracket) so concurrent reads during Publish() are strictly UB-free under C++17
// while compiling to plain loads with zero locks, zero refcount bouncing, and zero heap allocs.
struct FlatTable {
    alignas(64) std::atomic<uint64_t> seq;
    std::atomic<uint32_t> count;
    std::atomic<bool> overflow;
    FlatEntry entries[kMaxFlatEntries];
};

inline uint64_t HashKeyAndPack(const char* id, uint64_t (&outWords)[kMaxFlatKeyWords], bool& outFits) {
    outFits = false;
    for (size_t i = 0; i < kMaxFlatKeyWords; ++i) outWords[i] = 0;
    if (!id) return 0;
    uint64_t h = 14695981039346656037ull;
    size_t len = 0;
    unsigned char buf[kMaxFlatKeyBytes] = {};
    for (; id[len]; ++len) {
        const unsigned char c = static_cast<unsigned char>(id[len]);
        h ^= c;
        h *= 1099511628211ull;
        if (len + 1 < kMaxFlatKeyBytes) buf[len] = c;
    }
    if (len + 1 < kMaxFlatKeyBytes) {
        std::memcpy(outWords, buf, kMaxFlatKeyBytes);
        outFits = true;
    }
    return h ? h : 1;
}

inline FlatTable flatTable; // static storage duration: zero-initialized in .bss
inline std::shared_mutex stateMutex;
inline std::atomic<bool> hasAnyFields{ false };
inline std::atomic<int> cloudsVisibleOverride{ -1 }; // -1 unset, 0 hidden, 1 visible
} // namespace detail

inline std::shared_ptr<const State> published = std::make_shared<const State>();

inline std::shared_ptr<const State> Read() {
    std::shared_lock<std::shared_mutex> lock(detail::stateMutex);
    return published;
}

inline bool Publish(State state) {
    std::unique_lock<std::shared_mutex> lock(detail::stateMutex);
    if (*published == state) return false;
    auto next = std::make_shared<const State>(std::move(state));
    published = next;

    int cloudsVis = -1;
    if (auto it = next->fields.find("cloudsVisible"); it != next->fields.end() && !it->second.empty())
        cloudsVis = (it->second[0] != 0.0) ? 1 : 0;
    detail::cloudsVisibleOverride.store(cloudsVis, std::memory_order_release);

    auto& tbl = detail::flatTable;
    const uint64_t s = tbl.seq.load(std::memory_order_relaxed);
    tbl.seq.store(s + 1, std::memory_order_relaxed); // odd: writer active
    std::atomic_thread_fence(std::memory_order_release);

    bool overflow = next->fields.size() > detail::kMaxFlatEntries;
    uint32_t written = 0;
    if (!overflow) {
        for (const auto& kv : next->fields) {
            uint64_t kw[detail::kMaxFlatKeyWords];
            bool fits = false;
            const uint64_t hash = detail::HashKeyAndPack(kv.first.c_str(), kw, fits);
            if (!fits || kv.second.size() > detail::kMaxFlatComponents) {
                overflow = true;
                break;
            }
            detail::FlatEntry& e = tbl.entries[written++];
            e.keyHash.store(hash, std::memory_order_relaxed);
            for (size_t w = 0; w < detail::kMaxFlatKeyWords; ++w)
                e.keyWords[w].store(kw[w], std::memory_order_relaxed);
            e.compCount.store(static_cast<uint32_t>(kv.second.size()), std::memory_order_relaxed);
            for (size_t c = 0; c < kv.second.size(); ++c) {
                uint64_t bits = 0;
                std::memcpy(&bits, &kv.second[c], sizeof(bits));
                e.valBits[c].store(bits, std::memory_order_relaxed);
            }
        }
    }
    tbl.count.store(overflow ? 0u : written, std::memory_order_relaxed);
    tbl.overflow.store(overflow, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    tbl.seq.store(s + 2, std::memory_order_relaxed); // even: stable
    detail::hasAnyFields.store(!next->fields.empty(), std::memory_order_release);
    return true;
}

inline int CloudsVisibleOverride() {
    return detail::cloudsVisibleOverride.load(std::memory_order_relaxed);
}

inline double Number(const char* id, double baseline, size_t component = 0) {
    if (!id || !detail::hasAnyFields.load(std::memory_order_acquire)) return baseline;
    uint64_t kw[detail::kMaxFlatKeyWords];
    bool fits = false;
    const uint64_t hash = detail::HashKeyAndPack(id, kw, fits);
    if (fits && component < detail::kMaxFlatComponents) {
        const auto& tbl = detail::flatTable;
        for (int attempt = 0; attempt < 8; ++attempt) {
            const uint64_t s1 = tbl.seq.load(std::memory_order_acquire);
            if (s1 & 1ull) continue;
            const bool overflow = tbl.overflow.load(std::memory_order_relaxed);
            const uint32_t count = tbl.count.load(std::memory_order_relaxed);
            bool found = false;
            uint64_t bits = 0;
            if (!overflow) {
                for (uint32_t i = 0; i < count && i < detail::kMaxFlatEntries; ++i) {
                    const detail::FlatEntry& e = tbl.entries[i];
                    if (e.keyHash.load(std::memory_order_relaxed) != hash) continue;
                    bool eq = true;
                    for (size_t w = 0; w < detail::kMaxFlatKeyWords; ++w) {
                        if (e.keyWords[w].load(std::memory_order_relaxed) != kw[w]) { eq = false; break; }
                    }
                    if (!eq) continue;
                    const uint32_t comps = e.compCount.load(std::memory_order_relaxed);
                    if (component < comps) {
                        bits = e.valBits[component].load(std::memory_order_relaxed);
                        found = true;
                    }
                    break;
                }
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint64_t s2 = tbl.seq.load(std::memory_order_relaxed);
            if (s1 == s2) {
                if (overflow) break; // fallback below
                if (!found) return baseline;
                double val = baseline;
                std::memcpy(&val, &bits, sizeof(val));
                return val;
            }
        }
    }
    const auto state = Read();
    const auto f = state->fields.find(id);
    return f != state->fields.end() && component < f->second.size() ? f->second[component] : baseline;
}

inline bool Has(const char* id) {
    if (!id || !detail::hasAnyFields.load(std::memory_order_acquire)) return false;
    uint64_t kw[detail::kMaxFlatKeyWords];
    bool fits = false;
    const uint64_t hash = detail::HashKeyAndPack(id, kw, fits);
    if (fits) {
        const auto& tbl = detail::flatTable;
        for (int attempt = 0; attempt < 8; ++attempt) {
            const uint64_t s1 = tbl.seq.load(std::memory_order_acquire);
            if (s1 & 1ull) continue;
            const bool overflow = tbl.overflow.load(std::memory_order_relaxed);
            const uint32_t count = tbl.count.load(std::memory_order_relaxed);
            bool found = false;
            if (!overflow) {
                for (uint32_t i = 0; i < count && i < detail::kMaxFlatEntries; ++i) {
                    const detail::FlatEntry& e = tbl.entries[i];
                    if (e.keyHash.load(std::memory_order_relaxed) != hash) continue;
                    bool eq = true;
                    for (size_t w = 0; w < detail::kMaxFlatKeyWords; ++w) {
                        if (e.keyWords[w].load(std::memory_order_relaxed) != kw[w]) { eq = false; break; }
                    }
                    if (eq) { found = true; break; }
                }
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint64_t s2 = tbl.seq.load(std::memory_order_relaxed);
            if (s1 == s2) {
                if (overflow) break;
                return found;
            }
        }
    }
    return Read()->fields.count(id) != 0;
}
}
