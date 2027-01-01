// Bind-pose maths for skinned player models (MapData/MapSkinnedMath.h).
#include "../../AfxHookSource2/Filmmaker/MapData/MapSkinnedMath.h"

#include <cmath>
#include <cstdio>

using namespace Filmmaker::MapData;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

std::array<float, 3> Apply(const BoneMatrix &m, const std::array<float, 3> &p) {
    return {m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3], m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7],
            m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11]};
}

bool Near(const std::array<float, 3> &a, const std::array<float, 3> &b) {
    return std::fabs(a[0] - b[0]) < 1e-4f && std::fabs(a[1] - b[1]) < 1e-4f && std::fabs(a[2] - b[2]) < 1e-4f;
}

} // namespace

int main() {
    const float h = std::sqrt(0.5f); // a quarter turn about Z

    const BoneMatrix turned = BoneFromPositionRotation({10, 20, 30}, {0, 0, h, h});
    Check(Near(Apply(turned, {1, 0, 0}), {10, 21, 30}), "a quarter turn about Z maps X onto Y, then moves");
    Check(Near(Apply(BoneFromPositionRotation({1, 2, 3}, {0, 0, 0, 0}), {0, 0, 0}), {1, 2, 3}), "a zero quaternion is no rotation");

    const BoneMatrix child = BoneFromPositionRotation({1, 0, 0}, {0, 0, 0, 1});
    Check(Near(Apply(ConcatBones(turned, child), {0, 0, 0}), {10, 21, 30}), "the child is placed in the parent's frame");

    const BoneMatrix skewed = BoneFromPositionRotation({4, -5, 6}, {0.3f, -0.2f, 0.5f, 0.8f});
    Check(Near(Apply(InvertBone(skewed), Apply(skewed, {7, 8, 9})), {7, 8, 9}), "the inverse bind undoes the bind");

    // The child comes before its parent in the table.
    const auto world = ModelSpaceBones({1, -1}, {child, BoneFromPositionRotation({0, 0, 5}, {0, 0, h, h})});
    Check(Near(Apply(world[0], {0, 0, 0}), {0, 1, 5}), "a later parent is resolved first");
    Check(Near(Apply(world[1], {0, 0, 0}), {0, 0, 5}), "the root keeps its own transform");

    const auto loop = ModelSpaceBones({1, 0}, {child, child});
    Check(loop.size() == 2 && std::isfinite(loop[0][3]) && std::isfinite(loop[1][3]), "a cycle still ends");
    const auto stray = ModelSpaceBones({42}, {child});
    Check(Near(Apply(stray[0], {0, 0, 0}), {1, 0, 0}), "a parent out of range is a root");

    const auto thirds = PackBoneWeights({1.f, 1.f, 1.f, 0.f});
    Check(int(thirds[0]) + thirds[1] + thirds[2] + thirds[3] == 255 && thirds[3] == 0, "packed weights add up to 255");
    const auto none = PackBoneWeights({0.f, 0.f, 0.f, 0.f});
    Check(none[0] == 255 && none[1] == 0, "no weights means the first bone");

    if (failures) return 1;
    std::printf("map skinned math tests passed\n");
    return 0;
}
