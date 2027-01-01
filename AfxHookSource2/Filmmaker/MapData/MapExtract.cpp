#include "MapExtract.h"
#include "MapCacheCodec.h"
#include "MapEntities.h"
#include "MapPhysics.h"
#include "MapSources.h"
#include "../Platform/JsonParser.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <cctype>
#include <cmath>
#include <fstream>
#include <set>
#include <sstream>

namespace Filmmaker::MapData {
namespace {

namespace fs = std::filesystem;

bool FileStamp(const fs::path &file, uint64_t &size, uint64_t &writeTime) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data)) return false;
    size = uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow;
    writeTime = uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32 | data.ftLastWriteTime.dwLowDateTime;
    return true;
}

void WriteAtomic(const fs::path &path, const void *data, size_t size) {
    const fs::path tmp = path.wstring() + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(static_cast<const char *>(data), std::streamsize(size));
        if (!out) throw MapDataError("cannot write " + tmp.u8string());
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) // a rebuildable cache: no disk sync on the extraction thread
        throw MapDataError("cannot publish " + path.u8string());
}

std::string PublishBytes(const fs::path &dir, const void *data, size_t size, const char *extension) {
    const std::string digest = Sha256Bytes(data, size);
    const fs::path path = dir / (digest + extension);
    std::error_code ec;
    if (!fs::exists(path, ec) || fs::file_size(path, ec) != size) WriteAtomic(path, data, size);
    return digest;
}

std::string Publish(const fs::path &dir, const std::vector<uint8_t> &bytes, const char *extension) {
    return PublishBytes(dir, bytes.data(), bytes.size(), extension);
}

std::string Bounds(const std::array<float, 3> &low, const std::array<float, 3> &high) {
    return "[[" + JsonNumber(low[0]) + "," + JsonNumber(low[1]) + "," + JsonNumber(low[2]) + "],[" + JsonNumber(high[0]) + "," +
           JsonNumber(high[1]) + "," + JsonNumber(high[2]) + "]]";
}

std::string VisualJson(const CasterStats &s) {
    std::ostringstream o;
    o << "{\"batches\":" << s.batches << ",\"cutoutBatches\":" << s.cutoutBatches << ",\"stainedGlassBatches\":" << s.stainedGlassBatches << ",\"waterTriangles\":" << s.waterTriangles
      << ",\"rigidVertices\":" << s.rigidVertices << ",\"rigidTriangles\":" << s.rigidTriangles << ",\"triangles\":" << s.triangles
      << ",\"bytes\":" << s.bytes << ",\"bounds\":" << Bounds(s.low, s.high) << "}";
    return o.str();
}

bool ReadManifest(const fs::path &path, JsonValue &doc) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size == 0 || size > 4 * 1024 * 1024) return false;
    std::ifstream in(path, std::ios::binary);
    std::string text(size_t(size), '\0');
    in.read(text.data(), std::streamsize(text.size()));
    return in && JsonParse(text, doc) && doc.type == JsonValue::Type::Object;
}

bool CurrentVersion(const JsonValue &doc) {
    const JsonValue *f = doc.Find("format"), *v = doc.Find("extractor");
    return f && v && f->AsInt() == kManifestFormat && v->AsInt() == kExtractorVersion;
}

} // namespace

ExtractSummary ExtractMap(const fs::path &cs2Root, const std::string &map, const fs::path &outDir, const ExtractOptions &options) {
    const auto progress = [&](const std::string &text) { if (options.progress) options.progress(text); };
    const auto checkCancel = [&] { if (options.cancel && options.cancel->load()) throw MapDataError("cancelled"); };
    ExtractSummary summary;
    progress("Locating map packages");
    MapSources sources = OpenMapSources(cs2Root, map, options.addon);
    fs::create_directories(outDir);

    // Stage 1: Authored lights & environment -> publish and free immediately (keeping only skybox ref).
    progress("Reading authored lights and environment");
    std::string lightsDigest;
    std::vector<std::string> skyboxTargets;
    {
        const auto entities = ReadMapEntities(*sources.package, false);
        const std::string lights = BuildLightsJson(map, entities, &summary.lights, &summary.environment);
        for (const MapEntity &e : entities)
            if (e.String("classname") == "skybox_reference") skyboxTargets.push_back(e.String("targetmapname"));
        checkCancel();
        lightsDigest = PublishBytes(outDir, lights.data(), lights.size(), ".lights.json");
    }
    checkCancel();

    // Stage 2: World collision -> compress, publish, and release mesh before heavy caster build.
    progress("Reading world collision");
    std::string physicsDigest;
    size_t collisionVertices = 0;
    std::array<float, 3> collisionLow{}, collisionHigh{};
    std::vector<std::string> collisionExcluded;
    {
        const OcclusionMesh collision = BuildOcclusionMesh(*sources.package, map);
        collisionVertices = collision.vertices.size();
        summary.collisionTriangles = collision.indices.size() / 3;
        collisionLow = collision.low;
        collisionHigh = collision.high;
        collisionExcluded = collision.excluded;
        checkCancel();
        std::vector<uint8_t> raw = SerializeOcclusion(collision);
        const std::vector<uint8_t> packed = CompressCachePayload(raw);
        raw.clear();
        raw.shrink_to_fit();
        physicsDigest = Publish(outDir, packed, ".mvmocclusion");
    }
    checkCancel();

    // Stage 3: Visual casters -> compress, publish, and release 400-700 MiB buffer BEFORE skybox.
    progress("Reading world nodes");
    CasterProgress casterProgress{options.progress, options.cancel};
    std::string visualDigest;
    {
        std::vector<uint8_t> casters = BuildVisualCasters(*sources.package, sources.resources, summary.visual, summary.warnings, casterProgress);
        checkCancel();
        progress("Writing map data cache");
        const std::vector<uint8_t> packed = CompressCachePayload(casters);
        casters.clear();
        casters.shrink_to_fit();
        visualDigest = Publish(outDir, packed, ".mvmcasters");
    }
    checkCancel();

    // Stage 4: The 3D skybox lives in its own package; follow the authored reference, never a guess.
    std::string skyboxJson;
    if (skyboxTargets.size() > 1) summary.warnings.push_back("several skybox world groups; 3D skybox left out");
    if (skyboxTargets.size() == 1) {
        std::string target = skyboxTargets[0];
        for (char &c : target) if (c == '\\') c = '/';
        const bool valid = target.size() > 10 && target.compare(0, 5, "maps/") == 0 && target.compare(target.size() - 5, 5, ".vmap") == 0 &&
                           target.find("..") == std::string::npos &&
                           target.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-/.") == std::string::npos;
        std::string skyPackage;
        std::shared_ptr<Vpk> sky;
        if (valid) {
            skyPackage = target.substr(0, target.size() - 5) + ".vpk";
            sky = OpenReferencedPackage(sources, skyPackage);
        }
        if (!sky) {
            summary.warnings.push_back("3D skybox package not shipped (" + target + "); skybox casters skipped");
        } else {
            std::vector<const MapEntity *> cameras;
            const auto skyEntities = ReadMapEntities(*sky, false);
            for (const MapEntity &e : skyEntities)
                if (e.String("classname") == "sky_camera") cameras.push_back(&e);
            const double skyScale = cameras.size() == 1 ? cameras[0]->Float("scale", 0) : 0;
            if (cameras.size() != 1 || !(skyScale >= 1 && skyScale <= 1024)) {
                summary.warnings.push_back("skybox needs exactly one sky_camera with scale 1-1024; 3D skybox left out");
            } else {
                const auto origin = cameras[0]->Vector("origin");
                const std::string skyCameraJson = "[" + JsonNumber(origin[0]) + "," + JsonNumber(origin[1]) + "," + JsonNumber(origin[2]) + "]";
                PackageSet skyResources;
                skyResources.Add(sky);
                if (sources.addon) skyResources.Add(sources.addon);
                for (size_t k = sources.addon ? 2 : 1; k < sources.resources.Packages().size(); ++k) skyResources.Add(sources.resources.Packages()[k]);
                progress("Reading 3D skybox");
                CasterStats skyStats;
                std::vector<uint8_t> skyCasters;
                try {
                    skyCasters = BuildVisualCasters(*sky, skyResources, skyStats, summary.warnings, casterProgress);
                } catch (const MapDataError &e) {
                    if (options.cancel && options.cancel->load()) throw;
                    summary.warnings.push_back(std::string("3D skybox left out: ") + e.what());
                }
                if (!skyCasters.empty()) {
                    checkCancel();
                    const std::vector<uint8_t> packedSky = CompressCachePayload(skyCasters);
                    skyCasters.clear();
                    skyCasters.shrink_to_fit();
                    summary.skybox = true;
                    skyboxJson = "{\"package\":\"" + JsonEscape(skyPackage) + "\",\"visualDigest\":\"" +
                                 Publish(outDir, packedSky, ".mvmcasters") + "\",\"cameraScale\":" + JsonNumber(skyScale) +
                                 ",\"cameraOrigin\":" + skyCameraJson + ",\"visual\":" + VisualJson(skyStats) + "}";
                }
            }
        }
    }
    checkCancel();

    // Sources must not have changed while extracting.
    std::ostringstream sourceJson;
    sourceJson << "[";
    for (size_t k = 0; k < sources.files.size(); ++k) {
        uint64_t size = 0, time = 0;
        if (!FileStamp(sources.files[k], size, time)) throw MapDataError("source file vanished: " + sources.files[k].u8string());
        sourceJson << (k ? "," : "") << "{\"path\":\"" << JsonEscape(sources.files[k].u8string()) << "\",\"size\":" << size
                   << ",\"writeTime\":\"" << time << "\"}";
    }
    sourceJson << "]";

    std::ostringstream excluded, warnings;
    for (size_t k = 0; k < collisionExcluded.size(); ++k) excluded << (k ? "," : "") << "\"" << JsonEscape(collisionExcluded[k]) << "\"";
    for (size_t k = 0; k < summary.warnings.size(); ++k) warnings << (k ? "," : "") << "\"" << JsonEscape(summary.warnings[k]) << "\"";
    std::ostringstream manifest;
    manifest << "{\"format\":" << kManifestFormat << ",\"extractor\":" << kExtractorVersion << ",\"map\":\"" << JsonEscape(map)
             << "\",\"mapDigest\":\"" << sources.mapDigest << "\",\"sources\":" << sourceJson.str() << ",\"lightsDigest\":\"" << lightsDigest
             << "\",\"physicsDigest\":\"" << physicsDigest << "\",\"visualDigest\":\"" << visualDigest << "\",\"geometry\":{\"vertices\":"
             << collisionVertices << ",\"triangles\":" << summary.collisionTriangles << ",\"bounds\":" << Bounds(collisionLow, collisionHigh)
             << ",\"excluded\":[" << excluded.str() << "]},\"visual\":" << VisualJson(summary.visual) << ",\"skyboxes\":["
             << skyboxJson << "],\"warnings\":[" << warnings.str() << "]}";
    const std::string text = manifest.str();
    summary.manifest = CacheManifestPath(outDir, map, options.addon);
    WriteAtomic(summary.manifest, text.data(), text.size());
    return summary;
}

fs::path CacheManifestPath(const fs::path &outDir, const std::string &map, const std::string &addon) {
    std::string safeAddon;
    safeAddon.reserve(addon.size());
    for (char c : addon) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') safeAddon += c;
    }
    if (safeAddon.empty()) return outDir / (map + ".json");
    return outDir / (map + "_" + safeAddon + ".json");
}

bool CacheCurrent(const fs::path &manifest, const std::string &map, const std::string &addon) {
    JsonValue doc;
    if (!ReadManifest(manifest, doc) || !CurrentVersion(doc)) return false;
    const JsonValue *name = doc.Find("map"), *files = doc.Find("sources");
    if (!name || name->AsString() != map || !files || files->type != JsonValue::Type::Array || files->arr.empty()) return false;
    bool fromAddon = addon.empty();
    for (const JsonValue &f : files->arr) {
        const JsonValue *path = f.Find("path"), *size = f.Find("size"), *time = f.Find("writeTime");
        if (!path || !size || !time) return false;
        const fs::path source = fs::u8path(path->AsString());
        uint64_t actualSize = 0, actualTime = 0;
        if (!FileStamp(source, actualSize, actualTime)) return false;
        if (double(actualSize) != size->AsNumber(-1) || std::to_string(actualTime) != time->AsString()) return false;
        // A Workshop item's package sits in workshop/content/730/<item>/.
        if (!fromAddon)
            fromAddon = source.parent_path().filename() == fs::u8path(addon) && source.parent_path().parent_path().filename() == L"730";
    }
    return fromAddon;
}

void PruneCache(const fs::path &outDir) {
    std::error_code ec;
    if (!fs::is_directory(outDir, ec)) return;
    std::set<std::string> referenced;
    std::vector<fs::path> payloads;
    for (const auto &item : fs::directory_iterator(outDir, ec)) {
        if (!item.is_regular_file()) continue;
        const std::string name = item.path().filename().u8string();
        const size_t dot = name.find('.');
        if (dot == 64 && name.find_first_not_of("0123456789abcdef") == 64) {
            payloads.push_back(item.path());
            continue;
        }
        if (item.path().extension() == L".tmp" || name == "prepare.log") {
            fs::remove(item.path(), ec);
            continue;
        }
        if (item.path().extension() != L".json") continue;
        JsonValue doc;
        if (!ReadManifest(item.path(), doc) || !CurrentVersion(doc)) {
            fs::remove(item.path(), ec);
            continue;
        }
        for (const char *key : {"lightsDigest", "physicsDigest", "visualDigest"})
            if (const JsonValue *v = doc.Find(key)) referenced.insert(v->AsString());
        if (const JsonValue *sky = doc.Find("skyboxes"))
            for (const JsonValue &s : sky->arr)
                if (const JsonValue *v = s.Find("visualDigest")) referenced.insert(v->AsString());
    }
    for (const fs::path &p : payloads)
        if (!referenced.count(p.filename().u8string().substr(0, 64))) fs::remove(p, ec);
}

} // namespace Filmmaker::MapData
