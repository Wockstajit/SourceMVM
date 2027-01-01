#pragma once

// The shape of a player or weapon model (.vmdl_c) with what is needed to pose it: the meshes of
// its default body group at the most detailed level, their bone weights and the inverse bind pose.
// Ported from ValveResourceFormat (MIT) ResourceTypes/Model.cs remapping. Engine-free.

#include "MapDataIo.h"
#include "MapSkinnedMath.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker::MapData {

struct SkinnedVertex {
    std::array<float, 3> position{}, normal{0.f, 0.f, 1.f};
    std::array<float, 2> uv{};
    std::array<uint8_t, 4> bones{}, weights{255, 0, 0, 0}; // bones index SkinnedModel::boneNames
};

struct SkinnedModel {
    std::vector<SkinnedVertex> vertices;
    std::vector<uint32_t> indices;       // triangle list
    std::vector<std::string> boneNames;  // only the bones the vertices use, at most 256
    std::vector<BoneMatrix> invBind;     // parallel to boneNames
};

// Throws MapDataError when the model is missing, cannot be decoded or has no triangles.
SkinnedModel LoadSkinnedModel(const PackageSet &resources, const std::string &path);

} // namespace Filmmaker::MapData
