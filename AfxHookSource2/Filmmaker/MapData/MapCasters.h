#pragma once

// Placed props, world fragments and foliage of a map's world nodes -> the runtime's visual
// shadow casters and RT PBR scene pack (MVMCAST8): legacy MVMCAST7 payload (opaque render
// geometry with surface albedo, alpha-tested cutouts, stained-glass transmitters, water
// surfaces) PLUS the MVM8RT01 RT PBR extension (welded RayVertex with FP32 UVs & octahedral
// normals, semantic MaterialMetaTable, BlendMaterialMeta, per-triangle uint16 materialId,
// architectural glass/water, non-shadow-casting emissives, animated foliage batches, and
// mip-capped BC1-BC7/RGBA8 GPU-compressed textures).
// Scene traversal, LOD choice, material/tint keying and texture selection follow
// ValveResourceFormat 21.1 (MIT, commit 8d9f7d9) world-node glTF export; the caster rules are the ones the
// map-lighting cache has always applied.

#include "MapDataIo.h"

#include <array>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace Filmmaker::MapData {

struct CasterStats {
    size_t batches = 0, cutoutBatches = 0, stainedGlassBatches = 0, rigidVertices = 0, rigidTriangles = 0, triangles = 0,
           waterTriangles = 0;
    size_t rtMaterials = 0, rtBlendMaterials = 0, rtTextures = 0, rtGlassTriangles = 0, rtEmissiveTriangles = 0;
    uint64_t bytes = 0;
    std::array<float, 3> low{}, high{};
};

struct CasterProgress {
    std::function<void(const std::string &)> report;
    const std::atomic<bool> *cancel = nullptr;
};

// Every .vwnod_c of `package` (ordinal path order), resolving models/materials/textures through
// `resources`. Per-asset problems become `warnings` entries; the asset is left out or kept static.
std::vector<uint8_t> BuildVisualCasters(const Vpk &package, const PackageSet &resources, CasterStats &stats,
                                        std::vector<std::string> &warnings, const CasterProgress &progress = {});

} // namespace Filmmaker::MapData
