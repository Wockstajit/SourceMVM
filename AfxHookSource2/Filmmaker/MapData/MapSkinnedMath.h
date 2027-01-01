#pragma once

// Bone maths for skinned models: a bone's parent-relative position and rotation to model space,
// the inverse that turns a live bone transform into a skinning matrix, and the vertex weights the
// skinning shader reads. Matrices are row major 3x4 with the translation in [3], [7] and [11].

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Filmmaker::MapData {

using BoneMatrix = std::array<float, 12>;

inline BoneMatrix IdentityBone() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}; }

// `rotation` is a quaternion (x, y, z, w). A zero quaternion counts as no rotation.
inline BoneMatrix BoneFromPositionRotation(const std::array<float, 3> &position, const std::array<float, 4> &rotation) {
    float x = rotation[0], y = rotation[1], z = rotation[2], w = rotation[3];
    const float length = std::sqrt(x * x + y * y + z * z + w * w);
    if (length < 1e-8f) {
        x = y = z = 0.f;
        w = 1.f;
    } else {
        x /= length;
        y /= length;
        z /= length;
        w /= length;
    }
    return {1.f - 2.f * (y * y + z * z), 2.f * (x * y - w * z),       2.f * (x * z + w * y),       position[0],
            2.f * (x * y + w * z),       1.f - 2.f * (x * x + z * z), 2.f * (y * z - w * x),       position[1],
            2.f * (x * z - w * y),       2.f * (y * z + w * x),       1.f - 2.f * (x * x + y * y), position[2]};
}

// a * b: a point goes through b first, then a.
inline BoneMatrix ConcatBones(const BoneMatrix &a, const BoneMatrix &b) {
    BoneMatrix out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c];
        out[r * 4 + 3] += a[r * 4 + 3];
    }
    return out;
}

// Inverse of a rotation plus translation.
inline BoneMatrix InvertBone(const BoneMatrix &m) {
    BoneMatrix out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) out[r * 4 + c] = m[c * 4 + r];
        out[r * 4 + 3] = -(m[r] * m[3] + m[4 + r] * m[7] + m[8 + r] * m[11]);
    }
    return out;
}

// Model space transforms from parent-relative ones. A parent may come after its child in the
// table. A bone whose parent index is out of range, or that is part of a cycle, counts as a root.
inline std::vector<BoneMatrix> ModelSpaceBones(const std::vector<int32_t> &parents, const std::vector<BoneMatrix> &local) {
    const size_t count = local.size();
    std::vector<BoneMatrix> world(count, IdentityBone());
    std::vector<uint8_t> state(count, 0); // 0 untouched, 1 on the current chain, 2 done
    std::vector<size_t> chain;
    for (size_t start = 0; start < count; ++start) {
        size_t bone = start;
        chain.clear();
        while (state[bone] == 0) {
            state[bone] = 1;
            chain.push_back(bone);
            const int32_t parent = bone < parents.size() ? parents[bone] : -1;
            if (parent < 0 || size_t(parent) >= count) break;
            bone = size_t(parent);
        }
        for (size_t i = chain.size(); i-- > 0;) {
            const size_t b = chain[i];
            const int32_t parent = b < parents.size() ? parents[b] : -1;
            const bool hasParent = parent >= 0 && size_t(parent) < count && state[size_t(parent)] == 2;
            world[b] = hasParent ? ConcatBones(world[size_t(parent)], local[b]) : local[b];
            state[b] = 2;
        }
    }
    return world;
}

// Four weights as 8 bit values that add up to exactly 255, so the shader's weighted sum keeps
// the vertex in place. All zero means the first bone alone.
inline std::array<uint8_t, 4> PackBoneWeights(const std::array<float, 4> &weights) {
    float total = 0.f;
    for (float w : weights) total += (std::max)(w, 0.f);
    if (total <= 1e-6f) return {255, 0, 0, 0};
    std::array<uint8_t, 4> out{};
    int sum = 0, largest = 0;
    for (int k = 0; k < 4; ++k) {
        out[k] = uint8_t((std::max)(weights[k], 0.f) / total * 255.f + 0.5f);
        sum += out[k];
        if (out[k] > out[largest]) largest = k;
    }
    out[largest] = uint8_t(out[largest] + (255 - sum));
    return out;
}

} // namespace Filmmaker::MapData
