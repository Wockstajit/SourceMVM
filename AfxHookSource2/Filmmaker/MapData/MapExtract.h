#pragma once

// One map's lighting cache: authored lights/environment (.lights.json), opaque collision
// (.mvmocclusion), visual casters (.mvmcasters) and the 3D-skybox casters, written as
// digest-named payloads plus <map>.json. The binary payloads are compressed (MapCacheCodec.h);
// a payload's digest is the SHA-256 of the file as stored. The manifest lists every game file the extraction
// read with its size and write time; the cache stays valid while all of them are unchanged.

#include "MapCasters.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Filmmaker::MapData {

// 4: binary payloads compressed (MapCacheCodec.h).
constexpr int kManifestFormat = 4;
// Bump whenever extraction output changes so existing caches are rebuilt.
// 5: readers follow ValveResourceFormat 21.1 (KV3 node types 22, 23, 26, 27; entity attributes
//    dropped; world-node skins and material overrides on casters).
// 6: casters MVMCAST7 keep the triangles of water surfaces.
// 7: casters MVMCAST8 add full RT PBR materials, FP32 UVs, blend metadata, and mip-capped BC7/BC4 textures.
// 8: ClassifySurface honors surfaceProp over name, stops marking opaque parallax windows as GLASS, and sets RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA.
// 9: window panes let light rays through (RT_MAT_CUTOFF_LIGHT_PANE).
constexpr int kExtractorVersion = 9;

struct ExtractOptions {
    std::function<void(const std::string &)> progress;
    const std::atomic<bool> *cancel = nullptr;
    std::string addon; // read the map from this Workshop item only (OpenMapSources)
};

struct ExtractSummary {
    std::filesystem::path manifest;
    size_t lights = 0, environment = 0, collisionTriangles = 0;
    CasterStats visual;
    bool skybox = false;
    std::vector<std::string> warnings;
};

// Extracts `map` from the CS2 install into `outDir`. Throws MapDataError on failure; nothing is
// published unless every payload was produced.
ExtractSummary ExtractMap(const std::filesystem::path &cs2Root, const std::string &map, const std::filesystem::path &outDir,
                          const ExtractOptions &options = {});

// The manifest path for `map` (and optional Workshop `addon`). Incorporating the sanitized addon
// ID prevents same-named maps (e.g., official `de_overpass` vs Workshop `de_overpass`) from
// colliding on disk.
std::filesystem::path CacheManifestPath(const std::filesystem::path &outDir, const std::string &map,
                                        const std::string &addon = {});

// True when `manifest` is a current-format manifest whose recorded source files
// all still have their recorded size and write time. With `addon`, the cache must also have been
// read from that Workshop item.
bool CacheCurrent(const std::filesystem::path &manifest, const std::string &map, const std::string &addon = {});

// Removes digest-named payloads in `outDir` that no manifest references, and manifests of an
// older format or extractor version.
void PruneCache(const std::filesystem::path &outDir);

} // namespace Filmmaker::MapData
