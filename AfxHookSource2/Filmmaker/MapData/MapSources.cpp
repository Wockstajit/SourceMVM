#include "MapSources.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <algorithm>
#include <fstream>
#include <mutex>

namespace Filmmaker::MapData {
namespace {

namespace fs = std::filesystem;

fs::path SteamRoot() {
    wchar_t value[MAX_PATH * 2] = {};
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS)
        return fs::path(value);
    size = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS)
        return fs::path(value);
    return {};
}

// Package files that belong to one VPK: the directory/single file plus its numbered archives.
std::vector<fs::path> PackageFiles(const fs::path &vpk) {
    std::vector<fs::path> files{vpk};
    std::wstring stem = vpk.stem().wstring();
    if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, L"_dir") == 0) {
        stem.resize(stem.size() - 4);
        std::error_code ec;
        for (int k = 0; k < 1000; ++k) {
            wchar_t suffix[16];
            swprintf_s(suffix, L"_%03d.vpk", k);
            const fs::path archive = vpk.parent_path() / (stem + suffix);
            if (!fs::exists(archive, ec)) break;
            files.push_back(archive);
        }
    }
    return files;
}

void AddShared(MapSources &s) {
    for (const fs::path &dir : MountGamePackages(s.resources, s.cs2Root)) s.files.push_back(dir);
}

// Lightweight parser for `"path" "<value>"` lines in libraryfolders.vdf (avoids std::regex overhead).
void ParseLibraryFoldersVdf(const std::string &text, std::vector<fs::path> &libraries) {
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t q1 = text.find('"', pos);
        if (q1 == std::string::npos) break;
        const size_t q2 = text.find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        pos = q2 + 1;
        if (q2 - q1 - 1 != 4) continue;
        const char *k = text.data() + q1 + 1;
        if ((k[0] | 0x20) != 'p' || (k[1] | 0x20) != 'a' || (k[2] | 0x20) != 't' || (k[3] | 0x20) != 'h') continue;
        size_t ws = pos;
        while (ws < text.size() && (text[ws] == ' ' || text[ws] == '\t')) ++ws;
        if (ws >= text.size() || text[ws] != '"') continue;
        const size_t vEnd = text.find('"', ws + 1);
        if (vEnd == std::string::npos) break;
        pos = vEnd + 1;
        std::string value = text.substr(ws + 1, vEnd - ws - 1);
        for (size_t at = value.find("\\\\"); at != std::string::npos; at = value.find("\\\\", at + 1)) value.erase(at, 1);
        libraries.push_back(fs::u8path(value));
    }
}

} // namespace

bool ValidMapName(const std::string &map) {
    return !map.empty() && map.size() < 100 &&
           map.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
}

std::vector<fs::path> MountGamePackages(PackageSet &resources, const fs::path &cs2Root) {
    std::vector<fs::path> mounted;
    const fs::path game = cs2Root / "game";
    for (const std::string &folder : GameInfoSearchPaths(game / "csgo" / "gameinfo.gi")) {
        const fs::path dir = game / fs::u8path(folder) / "pak01_dir.vpk";
        std::error_code ec;
        if (!fs::is_regular_file(dir, ec)) continue;
        resources.Add(std::make_shared<Vpk>(dir));
        mounted.push_back(dir);
    }
    return mounted;
}

fs::path ResolveCs2Root() {
    static std::mutex cacheMutex;
    static fs::path cachedRoot;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (!cachedRoot.empty()) {
            std::error_code ec;
            if (fs::is_regular_file(cachedRoot / "game" / "csgo" / "gameinfo.gi", ec)) return cachedRoot;
            cachedRoot.clear();
        }
    }
    const fs::path steam = SteamRoot();
    if (steam.empty()) return {};
    std::vector<fs::path> libraries{steam};
    if (std::ifstream in(steam / "steamapps" / "libraryfolders.vdf", std::ios::binary | std::ios::ate); in) {
        const auto len = in.tellg();
        if (len > 0 && len < 4 * 1024 * 1024) {
            std::string text(size_t(len), '\0');
            in.seekg(0);
            in.read(text.data(), std::streamsize(text.size()));
            ParseLibraryFoldersVdf(text, libraries);
        }
    }
    for (const fs::path &library : libraries) {
        const fs::path root = library / "steamapps" / "common" / "Counter-Strike Global Offensive";
        std::error_code ec;
        if (fs::is_regular_file(root / "game" / "csgo" / "gameinfo.gi", ec)) {
            std::lock_guard<std::mutex> lock(cacheMutex);
            cachedRoot = root;
            return root;
        }
    }
    return {};
}

MapSources OpenMapSources(const fs::path &cs2Root, const std::string &map, const std::string &addon,
                          bool sharedPackages, bool computeDigest) {
    if (!ValidMapName(map)) throw MapDataError("invalid map name");
    if (!addon.empty() && addon.find_first_not_of("0123456789") != std::string::npos) throw MapDataError("invalid Workshop item id");
    MapSources s;
    s.cs2Root = cs2Root;
    s.map = map;
    const std::string entry = "maps/" + map + ".vpk";
    std::error_code ec;
    const fs::path official = cs2Root / "game" / "csgo" / fs::u8path(entry);
    if (addon.empty() && fs::is_regular_file(official, ec)) {
        s.package = std::make_shared<Vpk>(official);
        s.files.push_back(official);
        if (computeDigest) s.mapDigest = Sha256File(official);
    } else {
        // Workshop addons live in the same Steam library as the game.
        const fs::path workshop = cs2Root.parent_path().parent_path() / "workshop" / "content" / "730";
        fs::path best;
        fs::file_time_type bestTime{};
        std::shared_ptr<Vpk> bestAddon;
        if (fs::is_directory(workshop, ec)) {
            for (const auto &item : fs::directory_iterator(workshop, ec)) {
                if (!item.is_directory()) continue;
                if (!addon.empty() && item.path().filename() != fs::u8path(addon)) continue;
                for (const auto &file : fs::directory_iterator(item.path(), ec)) {
                    if (file.path().extension() != L".vpk") continue;
                    const std::wstring stem = file.path().stem().wstring();
                    const bool archive = stem.size() > 4 && stem[stem.size() - 4] == L'_' && stem.substr(stem.size() - 3) != L"dir" &&
                                         iswdigit(stem.back());
                    if (archive) continue;
                    try {
                        auto candidate = std::make_shared<Vpk>(file.path());
                        if (!candidate->Contains(entry)) continue;
                        const auto time = fs::last_write_time(file.path(), ec);
                        if (!bestAddon || time > bestTime) {
                            best = file.path();
                            bestTime = time;
                            bestAddon = std::move(candidate);
                        }
                    } catch (const MapDataError &) {
                    }
                }
            }
        }
        if (!bestAddon)
            throw MapDataError(addon.empty() ? "map package not found: " + map : "map package not found in Workshop item " + addon + ": " + map);
        // Slice-backed nested VPK + streaming SHA-256 avoids loading 100-500 MiB nested VPK into RAM.
        if (computeDigest) s.mapDigest = bestAddon->Sha256Entry(entry);
        s.package = bestAddon->OpenNestedVpk(entry);
        if (!s.package) throw MapDataError("cannot open nested map package: " + entry);
        s.addon = bestAddon;
        for (const fs::path &file : PackageFiles(best)) s.files.push_back(file);
    }
    s.resources.Add(s.package);
    if (s.addon) s.resources.Add(s.addon);
    if (sharedPackages) {
        // Shipped community maps keep their custom materials/models in a separate mount.
        // The map VPK alone contains world geometry but cannot resolve these resources.
        const fs::path community = cs2Root / "game" / "csgo_community_addons" / fs::u8path(map) / fs::u8path(map + "_dir.vpk");
        if (fs::is_regular_file(community, ec)) {
            s.resources.Add(std::make_shared<Vpk>(community));
            for (const fs::path &file : PackageFiles(community)) s.files.push_back(file);
        }
        AddShared(s);
    }
    return s;
}

bool ReadMapNavFromSource(const fs::path &cs2Root, const std::string &map,
                          const std::vector<fs::path> &manifestSources, std::vector<uint8_t> &out,
                          std::string &sourceKind) {
    out.clear();
    sourceKind = "none";
    if (!ValidMapName(map) || cs2Root.empty()) return false;
    const std::string navEntry = "maps/" + map + ".nav";
    const std::string mapEntry = "maps/" + map + ".vpk";
    std::error_code ec;
    const fs::path official = cs2Root / "game" / "csgo" / fs::u8path(mapEntry);
    if (fs::is_regular_file(official, ec)) {
        if (Vpk(official).Read(navEntry, out)) {
            sourceKind = "official";
            return true;
        }
        return false;
    }
    // Fast path: manifest already recorded the exact Workshop VPK that owns this map, so open only
    // that one file via a zero-copy nested slice instead of scanning all Workshop folders & pak01.
    for (const fs::path &src : manifestSources) {
        if (src.extension() != L".vpk") continue;
        const std::wstring stem = src.stem().wstring();
        const bool numberedArchive = stem.size() > 4 && stem[stem.size() - 4] == L'_' &&
                                     stem.substr(stem.size() - 3) != L"dir" && iswdigit(stem.back());
        if (numberedArchive) continue;
        const std::wstring lowerName = src.filename().wstring();
        if (lowerName == L"pak01_dir.vpk") continue;
        if (!fs::is_regular_file(src, ec)) continue;
        try {
            Vpk container(src);
            if (container.Read(navEntry, out)) {
                sourceKind = "workshop";
                return true;
            }
            if (auto nested = container.OpenNestedVpk(mapEntry)) {
                if (nested->Read(navEntry, out)) {
                    sourceKind = "workshop";
                    return true;
                }
                return false;
            }
        } catch (const MapDataError &) {
        }
    }
    // Fallback when manifest lacked a Workshop source path: package-only scan (no pak01, no SHA-256).
    if (const auto sources = OpenMapSources(cs2Root, map, {}, false, false);
        sources.package && sources.package->Read(navEntry, out)) {
        sourceKind = "workshop";
        return true;
    }
    return false;
}

std::shared_ptr<Vpk> OpenReferencedPackage(MapSources &s, const std::string &package) {
    // Nested in mounted resource packages (map, addon, community assets), then a loose game file.
    for (const auto &container : s.resources.Packages()) {
        if (!container || !container->Contains(package)) continue;
        if (auto nested = container->OpenNestedVpk(package)) return nested;
    }
    const fs::path file = s.cs2Root / "game" / "csgo" / fs::u8path(package);
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return nullptr;
    if (std::find(s.files.begin(), s.files.end(), file) == s.files.end()) s.files.push_back(file);
    return std::make_shared<Vpk>(file);
}

} // namespace Filmmaker::MapData
