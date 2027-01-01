#define NOMINMAX
#include "EnvironmentOcclusion.h"
#include "EnvironmentCacheMath.h"
#include "EnvironmentGroundFogMath.h"
#include "../Debug/MvmDebugLog.h"
#include "../MapData/MapCacheCodec.h"
#include "../MapData/MapExtract.h"
#include "../MapData/MapCasterLimits.h"
#include "../MapData/MapSources.h"
#include "../Platform/JsonParser.h"
#include <atomic>
#include <future>
#include <fstream>
#include <mutex>
#include <Windows.h>
namespace Filmmaker::Environment {
namespace {
struct Result {
    std::string map, error;
    uint64_t generation=0;
    std::shared_ptr<OcclusionMesh> mesh;
};
std::future<Result> pending;
std::atomic<bool> cancel{false};
uint64_t generation=1;
std::shared_ptr<const OcclusionMesh> current;
std::string requested, attempted;
std::mutex statusLock;
std::string status = "Map data not loaded";
void SetStatus(std::string text) {
    std::lock_guard<std::mutex> lock(statusLock);
    status = std::move(text);
}
// The Steam install, where Workshop maps sit beside the game (steamapps/workshop/content/730). Not the
// running cs2.exe's folder: the launcher runs CS2 from its own copy under %APPDATA%, which has no Workshop
// folder beside it, so every Workshop map went without map data (no lighting data, collision or floor map).
// The running folder stays the fallback for a machine where Steam's library list cannot be read.
std::filesystem::path Cs2Root() {
    if (auto steam = MapData::ResolveCs2Root(); !steam.empty()) return steam;
    wchar_t executable[32768];
    const auto length = GetModuleFileNameW(nullptr, executable, 32768);
    if (!length || length >= 32768) return {};
    return std::filesystem::path(executable).parent_path().parent_path().parent_path().parent_path();
}
// Extraction is background work: never compete with the game's frame threads.
struct BackgroundPriority {
    HANDLE thread = GetCurrentThread();
    int previous = GetThreadPriority(thread);
    BackgroundPriority() { SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL); }
    ~BackgroundPriority() { SetThreadPriority(thread, previous); }
};
// One extraction at a time: the live loader and ReadMapCollision share the cache folder, and two
// writers would publish and prune each other's payloads.
std::mutex extractLock;

// Brings `map`'s cache up to date. Throws MapDataError like ExtractMap. With `addon`, a cache read
// from another source counts as stale (the live loader asks for none and takes whichever is there).
void ExtractIfStale(const std::string &map, const std::filesystem::path &folder, const std::atomic<bool> *stop,
                    const std::function<void(const std::string &)> &progress, const std::string &addon = {}) {
    const auto manifestPath = MapData::CacheManifestPath(folder, map, addon);
    if (MapData::CacheCurrent(manifestPath, map, addon)) return;
    std::lock_guard<std::mutex> lock(extractLock);
    if (MapData::CacheCurrent(manifestPath, map, addon)) return; // the other reader just built it
    BackgroundPriority background;
    const auto root = Cs2Root();
    MvmDebugLog_LinefAlways("environment.occlusion", "extract map=%s addon=%s root=%s", map.c_str(), addon.empty() ? "-" : addon.c_str(),
                            root.u8string().c_str());
    MapData::ExtractOptions options;
    options.cancel = stop;
    options.progress = progress;
    options.addon = addon;
    const auto start = GetTickCount64();
    const auto summary = MapData::ExtractMap(root, map, folder, options);
    MapData::PruneCache(folder);
    MvmDebugLog_LinefAlways("environment.occlusion",
        "extracted map=%s ms=%llu lights=%zu environment=%zu collision=%zu render=%zu batches=%zu cutout=%zu glass=%zu skybox=%d warnings=%zu",
        map.c_str(), GetTickCount64() - start, summary.lights, summary.environment, summary.collisionTriangles, summary.visual.triangles,
        summary.visual.batches, summary.visual.cutoutBatches, summary.visual.stainedGlassBatches, summary.skybox ? 1 : 0, summary.warnings.size());
    for (const auto &warning : summary.warnings) MvmDebugLog_LinefAlways("environment.occlusion", "extract warning: %s", warning.c_str());
}

bool ReadManifest(const std::filesystem::path &folder, const std::string &map, const std::string &addon, JsonValue &metadata, std::string &error) {
    std::string json;
    if (!ReadCacheManifest(MapData::CacheManifestPath(folder, map, addon), json) || !JsonParse(json, metadata)) {
        error = "map data manifest missing or invalid";
        return false;
    }
    return true;
}

// The map's nav mesh, read straight from its package: uses the official VPK or the manifest's
// recorded Workshop VPK without mounting shared pak01_dir.vpk or hashing the map package.
void ReadMapNav(const std::string &map, const JsonValue &metadata, OcclusionMesh &mesh) {
    std::vector<uint8_t> bytes;
    std::string source = "none";
    try {
        std::vector<std::filesystem::path> manifestSources;
        if (const auto *sources = metadata.Find("sources"); sources && sources->type == JsonValue::Type::Array) {
            manifestSources.reserve(sources->arr.size());
            for (const auto &entry : sources->arr) {
                if (const auto *p = entry.Find("path"); p && p->type == JsonValue::Type::String && !p->str.empty())
                    manifestSources.push_back(std::filesystem::u8path(p->str));
            }
        }
        MapData::ReadMapNavFromSource(Cs2Root(), map, manifestSources, bytes, source);
    } catch (const std::exception &e) {
        MvmDebugLog_LinefAlways("environment.occlusion", "nav map=%s unreadable: %s", map.c_str(), e.what());
    }
    const bool parsed = ParseGroundFogNav(bytes.data(), bytes.size(), mesh.navPositions, mesh.navIndices);
    MvmDebugLog_LinefAlways("environment.occlusion", "nav map=%s source=%s bytes=%zu parsed=%d vertices=%zu triangles=%zu", map.c_str(),
                            source.c_str(), bytes.size(), int(parsed), mesh.navPositions.size(), mesh.navIndices.size() / 3);
}

Result Load(const std::string &map, const std::filesystem::path &folder, uint64_t requestGeneration) {
    Result r;
    r.map = map;
    r.generation = requestGeneration;
    ExtractIfStale(map, folder, &cancel, [](const std::string &text) { SetStatus("Preparing map data: " + text); });
    SetStatus("Loading map data");
    JsonValue metadata;
    if (!ReadManifest(folder, map, {}, metadata, r.error)) return r;
    auto value = [&](const char *key) { auto v = metadata.Find(key); return v ? v->AsString() : std::string(); };
    const std::string physicsDigest = value("physicsDigest");
    const std::string visualDigest = value("visualDigest");
    const std::string lightsDigest = value("lightsDigest");
    std::filesystem::path physicsPath, visualPath, lightPath;
    if (!CachePayloadPath(folder, physicsDigest, ".mvmocclusion", 512ull * 1024 * 1024, physicsPath) ||
        !CachePayloadPath(folder, visualDigest, ".mvmcasters", MapData::kVisualCasterFileLimit, visualPath) ||
        !CachePayloadValid(folder, lightsDigest, ".lights.json", 32ull * 1024 * 1024, lightPath)) {
        r.error = "corrupt or interrupted map data payload";
        return r;
    }
    auto mesh = std::make_shared<OcclusionMesh>();
    {
        const auto file = MapData::OpenVerifiedCachePayload(physicsPath, physicsDigest, 512ull * 1024 * 1024, r.error);
        if (!file || !ReadOcclusionMesh(*file, *mesh, r.error)) return r;
    }
    auto visual = std::make_shared<VisualCasters>();
    {
        const auto visualFile =
            MapData::OpenVerifiedCachePayload(visualPath, visualDigest, MapData::kVisualCasterFileLimit, r.error);
        if (!visualFile || !ReadVisualCasters(*visualFile, *visual, r.error)) return r;
    }
    mesh->visual = visual;
    mesh->contentKey = value("mapDigest") + physicsDigest + visualDigest;
    ReadMapNav(map, metadata, *mesh);
    mesh->lightMetadataPath = lightPath.u8string();
    if (const auto skyboxes = metadata.Find("skyboxes"); skyboxes && skyboxes->type == JsonValue::Type::Array && !skyboxes->arr.empty()) {
        const auto &sky = skyboxes->arr[0];
        auto skyValue = [&](const char *key) { const auto v = sky.Find(key); return v ? v->AsString() : std::string(); };
        const std::string skyDigest = skyValue("visualDigest");
        std::filesystem::path skyPath;
        if (!CachePayloadPath(folder, skyDigest, ".mvmcasters", MapData::kVisualCasterFileLimit, skyPath)) {
            r.error = "corrupt skybox map data payload";
            return r;
        }
        auto casters = std::make_shared<VisualCasters>();
        {
            const auto skyFile =
                MapData::OpenVerifiedCachePayload(skyPath, skyDigest, MapData::kVisualCasterFileLimit, r.error);
            if (!skyFile || !ReadVisualCasters(*skyFile, *casters, r.error)) return r;
        }
        const auto scale = sky.Find("cameraScale");
        const auto origin = sky.Find("cameraOrigin");
        const float skyScale = scale ? float(scale->AsNumber()) : 0.f;
        if (!std::isfinite(skyScale) || skyScale < 1 || skyScale > 1024 || !origin || origin->type != JsonValue::Type::Array || origin->arr.size() != 3) {
            r.error = "invalid skybox camera";
            return r;
        }
        Vec3 p{float(origin->arr[0].AsNumber(NAN)), float(origin->arr[1].AsNumber(NAN)), float(origin->arr[2].AsNumber(NAN))};
        if (!Finite(p)) {
            r.error = "invalid skybox camera origin";
            return r;
        }
        auto world = std::make_shared<OcclusionMesh>();
        world->visual = casters;
        world->low = casters->low;
        world->high = casters->high;
        world->contentKey = skyDigest;
        world->skyboxScale = skyScale;
        world->skyboxOrigin = p;
        mesh->skybox = world;
        mesh->contentKey += world->contentKey;
    }
    r.mesh = mesh;
    return r;
}
} // namespace
void UpdateMapOcclusion(const std::string &map, const std::filesystem::path &folder) {
    if (map != requested) {
        requested = map;
        ++generation;
        attempted.clear();
        current.reset();
        SetStatus("Map data not loaded");
        if (pending.valid()) cancel = true;
    }
    if (pending.valid()) {
        if (pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        auto result = pending.get();
        cancel = false;
        if (result.map == requested && result.generation == generation) {
            if (result.mesh) current = result.mesh;
            std::string text = result.mesh ? "Map data ready: geometry, foliage and authored lights" : "Map data unavailable: " + result.error;
            if (current && !result.mesh) text += "; retaining previous geometry";
            SetStatus(text);
            MvmDebugLog_LinefAlways("environment.occlusion", "map=%s triangles=%zu status=%s", map.c_str(),
                                    current ? current->indices.size() / 3 : 0, text.c_str());
        }
    }
    if (attempted == map || !MapData::ValidMapName(map) || map.rfind("ui_", 0) == 0)
        return;
    attempted = map;
    SetStatus("Loading map data");
    MvmDebugLog_LinefAlways("environment.occlusion", "request map=%s folder=%s", map.c_str(), folder.u8string().c_str());
    const auto requestGeneration = generation;
    pending = std::async(std::launch::async, [map, folder, requestGeneration]() {
        try {
            return Load(map, folder, requestGeneration);
        } catch (const std::exception &e) {
            Result r;
            r.map = map;
            r.generation = requestGeneration;
            r.error = e.what();
            return r;
        }
    });
}
void HoldMapOcclusion(const std::string &reason) {
    if (pending.valid() && pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        (void)pending.get();
        cancel = false;
    }
    if (requested.empty() && !current) {
        SetStatus(reason);
        return;
    }
    requested.clear();
    attempted.clear();
    ++generation;
    current.reset();
    if (pending.valid()) cancel = true;
    SetStatus(reason);
    MvmDebugLog_LinefAlways("environment.occlusion", "held: %s", reason.c_str());
}
void ReloadMapOcclusion() {
    ++generation;
    attempted.clear();
    // Publish only a successfully loaded replacement; keep current resources usable.
}
bool ReadMapCollision(const std::string &map, const std::filesystem::path &folder, OcclusionMesh &out, std::string &error,
                      const std::atomic<bool> *stop, const std::function<void(const std::string &)> &progress,
                      const std::string &addon) {
    try {
        if (!MapData::ValidMapName(map)) {
            error = "not a map name";
            return false;
        }
        ExtractIfStale(map, folder, stop, progress, addon);
        JsonValue metadata;
        if (!ReadManifest(folder, map, addon, metadata, error)) return false;
        const auto digest = metadata.Find("physicsDigest");
        const std::string physicsDigest = digest ? digest->AsString() : std::string();
        std::filesystem::path physicsPath;
        if (!CachePayloadPath(folder, physicsDigest, ".mvmocclusion", 512ull * 1024 * 1024, physicsPath)) {
            error = "corrupt or interrupted map data payload";
            return false;
        }
        const auto file = MapData::OpenVerifiedCachePayload(physicsPath, physicsDigest, 512ull * 1024 * 1024, error);
        return file && ReadOcclusionMesh(*file, out, error);
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
std::shared_ptr<const OcclusionMesh> MapOcclusion() { return current; }
std::string MapOcclusionStatus() {
    std::lock_guard<std::mutex> lock(statusLock);
    return status;
}
bool MapOcclusionPreparing() { return pending.valid(); }
} // namespace Filmmaker::Environment
