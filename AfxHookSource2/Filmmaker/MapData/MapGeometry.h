#pragma once

// Small engine-free geometry helpers shared by the map cache writers.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace Filmmaker::MapData {

using Float3 = std::array<float, 3>;

// Exact-position key (== semantics: +0 and -0 are the same position).
struct Float3Hash {
    size_t operator()(const Float3 &p) const {
        uint32_t b[3];
        for (int k = 0; k < 3; ++k) {
            const float f = p[k] == 0.f ? 0.f : p[k];
            std::memcpy(&b[k], &f, 4);
        }
        uint64_t h = uint64_t(b[0]) * 0x9E3779B185EBCA87ull ^ uint64_t(b[1]) * 0xC2B2AE3D27D4EB4Full ^
                     uint64_t(b[2]) * 0x165667B19E3779F9ull;
        h ^= h >> 33;
        h *= 0xFF51AFD7ED558CCDull;
        h ^= h >> 33;
        return size_t(h);
    }
};

// Indexed opaque mesh: drops degenerate triangles and shares exactly coincident positions.
// Uses a flat open-addressing index table backed directly by `vertices` (~8 B/vertex vs ~64 B/vertex
// for std::unordered_map<Float3, uint32_t> heap nodes).
struct OccluderBuilder {
    // MVMOCC01 limits the runtime reader accepts (EnvironmentShadowMath.h ReadOcclusionMesh).
    static constexpr size_t kMaxVertices = 16000000, kMaxIndices = 48000000;
    std::vector<Float3> vertices;
    std::vector<uint32_t> indices;
    std::vector<uint32_t> table; // open-addressing slots: vertexIndex + 1 (0 = empty)

    void Reserve(size_t expectedVertices, size_t expectedIndices) {
        if (expectedVertices > vertices.capacity()) vertices.reserve(expectedVertices);
        if (expectedIndices > indices.capacity()) indices.reserve(expectedIndices);
        if (expectedVertices > 0) EnsureCapacity(expectedVertices);
    }

    void ClearLookup() {
        table.clear();
        table.shrink_to_fit();
    }

    uint32_t FindOrInsert(const Float3 &p) {
        if ((vertices.size() + 1) * 2 > table.size()) Grow();
        const size_t mask = table.size() - 1;
        size_t slot = Float3Hash{}(p) & mask;
        while (true) {
            const uint32_t entry = table[slot];
            if (entry == 0) {
                const uint32_t idx = uint32_t(vertices.size());
                vertices.push_back(p);
                table[slot] = idx + 1;
                return idx;
            }
            const Float3 &existing = vertices[entry - 1];
            if (existing[0] == p[0] && existing[1] == p[1] && existing[2] == p[2]) return entry - 1;
            slot = (slot + 1) & mask;
        }
    }

    void Add(const Float3 &p) {
        for (float f : p)
            if (std::isnan(f) || std::fabs(f) > 100000.f) throw std::runtime_error("geometry outside runtime bounds");
        indices.push_back(FindOrInsert(p));
    }
    void AddTriangle(const Float3 &a, const Float3 &b, const Float3 &c) {
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        if (nx * nx + ny * ny + nz * nz <= 1e-8) return;
        Add(a);
        Add(b);
        Add(c);
    }

private:
    void EnsureCapacity(size_t count) {
        size_t cap = table.empty() ? 1024 : table.size();
        while (cap < count * 2) cap <<= 1;
        if (cap > table.size()) Rehash(cap);
    }
    void Grow() { Rehash(table.empty() ? 1024 : table.size() * 2); }
    void Rehash(size_t newCap) {
        table.assign(newCap, 0);
        const size_t mask = newCap - 1;
        for (uint32_t idx = 0; idx < uint32_t(vertices.size()); ++idx) {
            size_t slot = Float3Hash{}(vertices[idx]) & mask;
            while (table[slot] != 0) slot = (slot + 1) & mask;
            table[slot] = idx + 1;
        }
    }
};

inline void BoundsOf(const std::vector<Float3> &points, Float3 &low, Float3 &high) {
    low = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    high = {std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
    for (const Float3 &p : points)
        for (int k = 0; k < 3; ++k) {
            low[k] = std::fmin(low[k], p[k]);
            high[k] = std::fmax(high[k], p[k]);
        }
}

struct ByteWriter {
    std::vector<uint8_t> out;
    void Reserve(size_t bytes) { out.reserve(bytes); }
    void Bytes(const void *data, size_t size) {
        if (!size) return;
        const size_t at = out.size();
        out.resize(at + size);
        std::memcpy(out.data() + at, data, size);
    }
    template <class T> void Put(T value) { Bytes(&value, sizeof value); }
};

} // namespace Filmmaker::MapData
