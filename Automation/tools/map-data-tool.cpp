// MapDataTool: runs the hook's native map extractor outside the game, for checking a change
// against an earlier extraction and for preparing maps ahead of time.
//
//   MapDataTool extract <map> [--out <dir>] [--cs2 <root>]   write the lighting cache (default:
//                                                           %APPDATA%\HLAE\source_mvm\environment\occlusion)
//   MapDataTool entities <map> [--cs2 <root>]               print the authored lights document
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
#include "../../AfxHookSource2/Filmmaker/MapData/MapSources.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

using namespace Filmmaker::MapData;

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: MapDataTool extract <map> [--out <dir>] [--cs2 <root>]\n       MapDataTool entities <map> [--cs2 <root>]\n"
                             "       MapDataTool lightmap <map> --out <file> [--cs2 <root>]\n");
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
        } else if (command == "lightmap") {
            if (out.empty()) throw MapDataError("lightmap needs --out <file>");
            MapSources sources = OpenMapSources(cs2, map);
            LightmapStats stats;
            const auto bytes = BuildLightmapLayout(*sources.package, sources.resources, map, stats);
            std::ofstream file(out, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
            if (!file) throw MapDataError("cannot write " + out.u8string());
            std::printf("%s: %zu triangles (%zu vertices) and %zu texel points, atlas %dx%dx%d -> %s\n", map.c_str(), stats.triangles,
                        stats.vertices, stats.points, stats.atlasWidth, stats.atlasHeight, stats.atlasPages, out.u8string().c_str());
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
