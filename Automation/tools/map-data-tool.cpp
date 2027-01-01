// MapDataTool: runs the hook's native map extractor outside the game, for checking a change
// against an earlier extraction and for preparing maps ahead of time.
//
//   MapDataTool extract <map> [--out <dir>] [--cs2 <root>]   write the lighting cache (default:
//                                                           %APPDATA%\HLAE\source_mvm\environment\occlusion)
//   MapDataTool entities <map> [--cs2 <root>]               print the authored lights document
//   MapDataTool skybox <map> [--cs2 <root>]                 print the referenced 3D skybox transform
//   MapDataTool model <path.vmdl> [--cs2 <root>]            load a player or weapon model as the
//                                                           renderer does and print its size
//   MapDataTool lightmap-uv|skybox-lightmap-uv <map> --out <file> [--cs2 <root>] export triangle UVs
//   MapDataTool scene-entities <map> [--cs2 <root>]         print the cables and sound entities, with the
//                                                           sound events they start and their sound files
//   MapDataTool lightmap <map> --out <file> [--cs2 <root>]  write the lightmap layout (MVMLMAP2)
//                                                           for `mirv_relight lightmap <file>`
//   MapDataTool thumbs <list> --out <dir> [--cs2 <root>]    the Customize grid's econ pictures for the
//                                                           native UI mockup: one key a line ("<img>", or
//                                                           "agent:<img>" for the square crop), each
//                                                           written as <key with / and : as _>.rgba
//                                                           (uint32 width, uint32 height, RGBA8 rows)
//   MapDataTool skythumbs <list> --out <dir> [--cs2 <root>] the Skybox picker's thumbnails: one sky material
//                                                           a line (from pak01 or the loose game files),
//                                                           written the same way
#include "../../AfxHookSource2/Filmmaker/MapData/MapEntities.h"
#include "../../AfxHookSource2/Filmmaker/MapData/MapTextures.h"
#include "../../AfxHookSource2/Filmmaker/MapData/MapExtract.h"
#include "../../AfxHookSource2/Filmmaker/MapData/MapLightmap.h"
#include "../../AfxHookSource2/Filmmaker/MapData/MapSceneEntities.h"
#include "../../AfxHookSource2/Filmmaker/MapData/MapSources.h"
#include "../../AfxHookSource2/Filmmaker/MapData/MapSkinnedModel.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

using namespace Filmmaker::MapData;

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: MapDataTool extract <map> [--out <dir>] [--cs2 <root>]\n       MapDataTool entities <map> [--cs2 <root>]\n"
                             "       MapDataTool scene-entities <map> [--cs2 <root>]\n"
                             "       MapDataTool skybox <map> [--cs2 <root>]\n"
                             "       MapDataTool model <path.vmdl> [--cs2 <root>]\n"
                             "       MapDataTool lightmap|lightmap-uv|skybox-lightmap-uv <map> --out <file> [--cs2 <root>]\n");
        return 2;
    }
    const std::string command = argv[1], map = argv[2];
    std::filesystem::path cs2, out;
    for (int i = 3; i + 1 < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--cs2") cs2 = std::filesystem::u8path(argv[++i]);
        else if (option == "--out") out = std::filesystem::u8path(argv[++i]);
    }
    try {
        if (cs2.empty()) cs2 = ResolveCs2Root();
        if (cs2.empty()) throw MapDataError("Counter-Strike 2 not found; pass --cs2 <root>");
        const auto start = std::chrono::steady_clock::now();
        if (command == "thumbs") {
            if (out.empty()) throw MapDataError("thumbs needs --out <dir>");
            std::filesystem::create_directories(out);
            const Vpk pak(EconPackagePath(cs2));
            std::ifstream list(std::filesystem::u8path(map));
            if (!list) throw MapDataError("cannot read the key list " + map);
            int written = 0, missing = 0;
            for (std::string key; std::getline(list, key);) {
                while (!key.empty() && (key.back() == '\r' || key.back() == ' ')) key.pop_back();
                if (key.empty()) continue;
                const bool agent = key.rfind("agent:", 0) == 0;
                Image img;
                if (!ReadEconImage(pak, agent ? key.substr(6) : key, agent, 192, img)) {
                    std::fprintf(stderr, "  missing: %s\n", key.c_str());
                    ++missing;
                    continue;
                }
                std::string name = key;
                for (char &ch : name)
                    if (ch == '/' || ch == ':') ch = '_';
                std::ofstream f(out / std::filesystem::u8path(name + ".rgba"), std::ios::binary);
                const uint32_t wh[2] = { (uint32_t)img.width, (uint32_t)img.height };
                f.write((const char *)wh, sizeof(wh));
                f.write((const char *)img.rgba.data(), (std::streamsize)img.rgba.size());
                ++written;
            }
            std::printf("thumbs: %d written, %d missing\n", written, missing);
        } else if (command == "skythumbs") {
            if (out.empty()) throw MapDataError("skythumbs needs --out <dir>");
            std::filesystem::create_directories(out);
            const Vpk pak(EconPackagePath(cs2));
            const auto loose = cs2 / "game" / "csgo";
            const auto read = [&](const std::string &path, std::vector<uint8_t> &bytes) {
                if (pak.Read(path, bytes)) return true;
                std::ifstream f(loose / std::filesystem::u8path(path), std::ios::binary);
                if (!f) return false;
                bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
                return !bytes.empty();
            };
            std::ifstream list(std::filesystem::u8path(map));
            if (!list) throw MapDataError("cannot read the material list " + map);
            int written = 0, missing = 0;
            for (std::string material; std::getline(list, material);) {
                while (!material.empty() && (material.back() == '\r' || material.back() == ' ')) material.pop_back();
                if (material.empty()) continue;
                Image img;
                if (!ReadSkyThumbnail(read, material, 192, img)) {
                    std::fprintf(stderr, "  missing: %s\n", material.c_str());
                    ++missing;
                    continue;
                }
                std::string name = material;
                for (char &ch : name)
                    if (ch == '/' || ch == ':') ch = '_';
                std::ofstream f(out / std::filesystem::u8path(name + ".rgba"), std::ios::binary);
                const uint32_t wh[2] = { (uint32_t)img.width, (uint32_t)img.height };
                f.write((const char *)wh, sizeof(wh));
                f.write((const char *)img.rgba.data(), (std::streamsize)img.rgba.size());
                ++written;
            }
            std::printf("skythumbs: %d written, %d missing\n", written, missing);
        } else if (command == "entities") {
            MapSources sources = OpenMapSources(cs2, map);
            const std::string json = BuildLightsJson(map, ReadMapEntities(*sources.package));
            std::fwrite(json.data(), 1, json.size(), stdout);
        } else if (command == "scene-entities") {
            MapSources sources = OpenMapSources(cs2, map);
            const std::string json = BuildSceneJson(map, ReadMapEntities(*sources.package), sources);
            std::fwrite(json.data(), 1, json.size(), stdout);
        } else if (command == "skybox") {
            MapSources sources = OpenMapSources(cs2, map);
            const auto entities = ReadMapEntities(*sources.package);
            const std::string resource = FindSkyboxWorld(entities);
            if (resource.empty()) return 0;
            const auto package = OpenReferencedPackage(sources, resource + ".vpk");
            if (!package) throw MapDataError("3D skybox package is unavailable");
            const auto skyEntities = ReadMapEntities(*package);
            const MapEntity* skyCamera = nullptr;
            const MapEntity* reference = nullptr;
            for (const auto& entity : entities) {
                if (entity.String("classname") != "skybox_reference") continue;
                if (reference) throw MapDataError("map has multiple 3D skybox references");
                reference = &entity;
            }
            for (const auto& entity : skyEntities) {
                if (entity.String("classname") != "sky_camera") continue;
                if (skyCamera) throw MapDataError("3D skybox has multiple sky cameras");
                skyCamera = &entity;
            }
            if (!skyCamera || !reference) throw MapDataError("3D skybox has no camera or world reference");
            const auto origin = skyCamera->Vector("origin");
            const auto placement = reference->Vector("origin");
            const double scale = skyCamera->Float("scale", 0);
            if (!std::isfinite(scale) || scale < 1 || scale > 1024)
                throw MapDataError("3D skybox has an invalid camera scale");
            std::printf("{\"world\":\"%s\",\"camera\":[%.9g,%.9g,%.9g],"
                        "\"origin\":[%.9g,%.9g,%.9g],\"scale\":%.9g}\n", resource.c_str(),
                        double(origin[0]), double(origin[1]), double(origin[2]),
                        double(placement[0]), double(placement[1]), double(placement[2]), scale);
        } else if (command == "extract") {
            if (out.empty()) {
                const char *appData = std::getenv("APPDATA");
                if (!appData) throw MapDataError("APPDATA not set; pass --out <dir>");
                out = std::filesystem::u8path(appData) / "HLAE" / "source_mvm" / "environment" / "occlusion";
            }
            ExtractOptions options;
            options.progress = [](const std::string &text) { std::fprintf(stderr, "  %s\n", text.c_str()); };
            const ExtractSummary s = ExtractMap(cs2, map, out, options);
            std::printf("%s: %zu lights, %zu environment entities, %zu collision triangles, %zu render triangles in %zu batches "
                        "(%zu cutout, %zu stained glass), skybox %s\n",
                        map.c_str(), s.lights, s.environment, s.collisionTriangles, s.visual.triangles, s.visual.batches,
                        s.visual.cutoutBatches, s.visual.stainedGlassBatches, s.skybox ? "yes" : "no");
            for (const auto &w : s.warnings) std::printf("  warning: %s\n", w.c_str());
            std::printf("  manifest: %s\n", s.manifest.u8string().c_str());
        } else if (command == "lightmap" || command == "lightmap-uv") {
            if (out.empty()) throw MapDataError(command + " needs --out <file>");
            MapSources sources = OpenMapSources(cs2, map);
            LightmapStats stats;
            const auto bytes = command == "lightmap-uv"
                ? BuildLightmapCoordinates(*sources.package, sources.resources, map, stats)
                : BuildLightmapLayout(*sources.package, sources.resources, map, stats);
            std::ofstream file(out, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
            if (!file) throw MapDataError("cannot write " + out.u8string());
            std::printf("%s: %zu triangles (%zu vertices) and %zu texel points, atlas %dx%dx%d -> %s\n", map.c_str(), stats.triangles,
                        stats.vertices, stats.points, stats.atlasWidth, stats.atlasHeight, stats.atlasPages, out.u8string().c_str());
        } else if (command == "skybox-lightmap-uv") {
            if (out.empty()) throw MapDataError(command + " needs --out <file>");
            MapSources sources = OpenMapSources(cs2, map);
            const std::string resource = FindSkyboxWorld(ReadMapEntities(*sources.package));
            if (resource.rfind("maps/", 0) != 0) throw MapDataError("map has no 3D skybox");
            const auto package = OpenReferencedPackage(sources, resource + ".vpk");
            if (!package) throw MapDataError("3D skybox package is unavailable");
            sources.resources.Add(package);
            LightmapStats stats;
            const auto bytes = BuildLightmapCoordinates(*package, sources.resources, resource.substr(5), stats);
            std::ofstream file(out, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
            if (!file) throw MapDataError("cannot write " + out.u8string());
            std::printf("%s: %zu triangles, atlas %dx%dx%d -> %s\n", resource.c_str(), stats.triangles,
                        stats.atlasWidth, stats.atlasHeight, stats.atlasPages, out.u8string().c_str());
        } else if (command == "model") {
            PackageSet packages;
            MountGamePackages(packages, cs2);
            const SkinnedModel skinned = LoadSkinnedModel(packages, map);
            std::array<float, 3> lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
            for (const SkinnedVertex &v : skinned.vertices) {
                // Bind pose: each vertex stays where the file put it.
                for (int k = 0; k < 3; ++k) {
                    lo[k] = (std::min)(lo[k], v.position[k]);
                    hi[k] = (std::max)(hi[k], v.position[k]);
                }
            }
            std::printf("%s: %zu vertices, %zu triangles, %zu bones, bounds %.1f %.1f %.1f .. %.1f %.1f %.1f\n", map.c_str(),
                        skinned.vertices.size(), skinned.indices.size() / 3, skinned.boneNames.size(), lo[0], lo[1], lo[2],
                        hi[0], hi[1], hi[2]);
        } else {
            throw MapDataError("unknown command: " + command);
        }
        std::fprintf(stderr, "%s: %.1f s\n", map.c_str(), std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
