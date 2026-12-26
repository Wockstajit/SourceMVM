// Ported from ValveResourceFormat 21.1+ (MIT, commit 8d9f7d9): ValvePak, Resource.cs, BinaryKV3*.cs.
#include "MapDataIo.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <bcrypt.h>

#include "../../../Deps/release/lz4/lz4.h"
#define ZSTD_STATIC_LINKING_ONLY
#include "../../../Deps/release/zstd/lib/zstd.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>

#pragma comment(lib, "bcrypt.lib")

namespace Filmmaker::MapData {
namespace {

[[noreturn]] void Fail(const std::string &what) { throw MapDataError(what); }

struct Cursor {
    const uint8_t *p = nullptr;
    size_t n = 0, at = 0;
    void Need(size_t k) const {
        if (k > n || at > n - k) Fail("truncated data");
    }
    template <class T> T Get() {
        Need(sizeof(T));
        T v;
        std::memcpy(&v, p + at, sizeof(T));
        at += sizeof(T);
        return v;
    }
    std::string_view CStrView() {
        const size_t start = at;
        const uint8_t *zero = static_cast<const uint8_t *>(std::memchr(p + at, 0, n - at));
        if (!zero) Fail("truncated data");
        at = size_t(zero - p) + 1;
        return std::string_view(reinterpret_cast<const char *>(p + start), size_t(zero - (p + start)));
    }
    std::string CStr() {
        const auto sv = CStrView();
        return std::string(sv.data(), sv.size());
    }
    const uint8_t *Take(size_t k) {
        Need(k);
        const uint8_t *r = p + at;
        at += k;
        return r;
    }
};

inline char AsciiLower(char c) { return (c >= 'A' && c <= 'Z') ? char(c | 0x20) : c; }

std::string Lower(std::string s) {
    for (char &c : s) c = AsciiLower(c);
    return s;
}

uint64_t HashPathLower(std::string_view s) {
    uint64_t h = 14695981039346656037ull;
    for (char c : s) {
        h ^= uint8_t(c);
        h *= 1099511628211ull;
    }
    return h;
}

uint64_t HashPathNoCase(std::string_view s) {
    uint64_t h = 14695981039346656037ull;
    for (char c : s) {
        h ^= uint8_t(AsciiLower(c));
        h *= 1099511628211ull;
    }
    return h;
}

bool EqualPathNoCase(std::string_view lowerStored, std::string_view query) {
    if (lowerStored.size() != query.size()) return false;
    for (size_t i = 0; i < query.size(); ++i)
        if (lowerStored[i] != AsciiLower(query[i])) return false;
    return true;
}

bool ReadFileRange(const std::filesystem::path &path, uint64_t offset, uint64_t size, uint8_t *out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    in.seekg(std::streamoff(offset));
    in.read(reinterpret_cast<char *>(out), std::streamsize(size));
    return bool(in) && uint64_t(in.gcount()) == size;
}

bool ReadHandleRange(HANDLE handle, uint64_t offset, uint64_t size, uint8_t *out) {
    if (handle == INVALID_HANDLE_VALUE) return false;
    while (size > 0) {
        const DWORD chunk = DWORD(std::min<uint64_t>(size, 1u << 30));
        OVERLAPPED at{};
        at.Offset = DWORD(offset & 0xFFFFFFFFull);
        at.OffsetHigh = DWORD(offset >> 32);
        DWORD got = 0;
        if (!ReadFile(handle, out, chunk, &got, &at) || got != chunk) return false;
        offset += chunk;
        out += chunk;
        size -= chunk;
    }
    return true;
}

const Kv3 &NullValue() {
    static const Kv3 value;
    return value;
}

struct ZstdContextGuard {
    ZSTD_DCtx *ctx = nullptr;
    ZstdContextGuard() : ctx(ZSTD_createDCtx()) {}
    ~ZstdContextGuard() {
        if (ctx) ZSTD_freeDCtx(ctx);
    }
};

} // namespace

size_t ZstdDecompress(const uint8_t *src, size_t srcSize, uint8_t *dst, size_t dstSize) {
    thread_local ZstdContextGuard guard;
    const size_t written = guard.ctx ? ZSTD_decompressDCtx(guard.ctx, dst, dstSize, src, srcSize)
                                     : ZSTD_decompress(dst, dstSize, src, srcSize);
    if (ZSTD_isError(written)) Fail("ZSTD decompression failed");
    return written;
}

// ==========================================================================================
// VPK

struct Vpk::FileHandles {
    std::mutex mutex;
    HANDLE dirHandle = INVALID_HANDLE_VALUE;
    bool dirTried = false;
    // Fast flat cache indexed by VPK archive index (0..999) avoids formatting wstrings on every read.
    std::vector<HANDLE> archives;
    std::vector<uint8_t> archiveTried;
    std::unordered_map<std::wstring, HANDLE> extra;
    ~FileHandles() {
        if (dirHandle != INVALID_HANDLE_VALUE) CloseHandle(dirHandle);
        for (HANDLE h : archives)
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        for (auto &entry : extra)
            if (entry.second != INVALID_HANDLE_VALUE) CloseHandle(entry.second);
    }
};

Vpk::Vpk(const std::filesystem::path &path) : m_path(path), m_files(std::make_shared<FileHandles>()) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (h == INVALID_HANDLE_VALUE) Fail("cannot open package " + path.u8string());
    m_files->dirHandle = h;
    m_files->dirTried = true;
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li) || li.QuadPart < 12) Fail("not a VPK: " + path.u8string());
    const uint64_t fileSize = uint64_t(li.QuadPart);
    uint32_t header[7] = {};
    if (!ReadHandleRange(h, 0, 12, reinterpret_cast<uint8_t *>(header)) || header[0] != 0x55AA1234u)
        Fail("not a VPK: " + path.u8string());
    const uint32_t version = header[1], treeSize = header[2];
    size_t headerSize = 12;
    if (version == 2) {
        if (fileSize < 28 || !ReadHandleRange(h, 12, 16, reinterpret_cast<uint8_t *>(header + 3)))
            Fail("truncated VPK header");
        headerSize = 28;
    } else if (version != 1) {
        Fail("unsupported VPK version");
    }
    if (treeSize > fileSize - headerSize) Fail("VPK tree larger than file");
    std::vector<uint8_t> tree(treeSize);
    if (treeSize && !ReadHandleRange(h, headerSize, treeSize, tree.data())) Fail("truncated VPK tree");
    m_dataStart = headerSize + treeSize;
    Parse(tree.data(), tree.size(), headerSize);
}

Vpk::Vpk(std::vector<uint8_t> bytes, std::string name) : m_path(std::move(name)), m_bytes(std::move(bytes)) {
    if (m_bytes.size() < 12) Fail("not a VPK: " + m_path.u8string());
    uint32_t header[7] = {};
    std::memcpy(header, m_bytes.data(), 12);
    if (header[0] != 0x55AA1234u) Fail("not a VPK: " + m_path.u8string());
    const uint32_t version = header[1], treeSize = header[2];
    size_t headerSize = 12;
    if (version == 2) {
        if (m_bytes.size() < 28) Fail("truncated VPK header");
        std::memcpy(header + 3, m_bytes.data() + 12, 16);
        headerSize = 28;
    } else if (version != 1) {
        Fail("unsupported VPK version");
    }
    if (treeSize > m_bytes.size() - headerSize) Fail("VPK tree larger than package");
    m_dataStart = headerSize + treeSize;
    Parse(m_bytes.data() + headerSize, treeSize, headerSize);
}

Vpk::Vpk(std::shared_ptr<FileHandles> files, std::filesystem::path backingFile, uint64_t sliceOffset, uint64_t sliceSize,
         std::string name)
    : m_path(std::move(name)), m_backingFile(std::move(backingFile)), m_sliceOffset(sliceOffset), m_sliceSize(sliceSize),
      m_files(std::move(files)) {
    if (m_sliceSize < 12) Fail("not a VPK: " + m_path.u8string());
    uint32_t header[7] = {};
    if (!ReadRange(0x7FFEu, m_backingFile, m_sliceOffset, 12, reinterpret_cast<uint8_t *>(header)) || header[0] != 0x55AA1234u)
        Fail("not a VPK: " + m_path.u8string());
    const uint32_t version = header[1], treeSize = header[2];
    size_t headerSize = 12;
    if (version == 2) {
        if (m_sliceSize < 28 || !ReadRange(0x7FFEu, m_backingFile, m_sliceOffset + 12, 16, reinterpret_cast<uint8_t *>(header + 3)))
            Fail("truncated VPK header");
        headerSize = 28;
    } else if (version != 1) {
        Fail("unsupported VPK version");
    }
    if (treeSize > m_sliceSize - headerSize) Fail("VPK tree larger than package");
    std::vector<uint8_t> tree(treeSize);
    if (treeSize && !ReadRange(0x7FFEu, m_backingFile, m_sliceOffset + headerSize, treeSize, tree.data()))
        Fail("truncated VPK tree");
    m_dataStart = headerSize + treeSize;
    Parse(tree.data(), tree.size(), headerSize);
}

void Vpk::Parse(const uint8_t *data, size_t treeSize, size_t headerSize) {
    // Pre-size flat arena & dense entry vector from tree size to avoid 15-20 rehashes on pak01_dir.vpk.
    m_entries.reserve(std::max<size_t>(64, treeSize / 40));
    m_pathArena.reserve(treeSize + treeSize / 2);
    Cursor c{data, treeSize};
    std::string lowerExt, lowerDir;
    while (true) {
        const std::string_view ext = c.CStrView();
        if (ext.empty()) break;
        const bool hasExt = ext != " ";
        lowerExt.clear();
        if (hasExt) {
            lowerExt.reserve(ext.size() + 1);
            lowerExt.push_back('.');
            for (char ch : ext) lowerExt.push_back(AsciiLower(ch));
        }
        while (true) {
            const std::string_view dir = c.CStrView();
            if (dir.empty()) break;
            const bool hasDir = dir != " ";
            lowerDir.clear();
            if (hasDir) {
                lowerDir.reserve(dir.size() + 1);
                for (char ch : dir) lowerDir.push_back(AsciiLower(ch));
                lowerDir.push_back('/');
            }
            while (true) {
                const std::string_view name = c.CStrView();
                if (name.empty()) break;
                Entry e;
                e.crc = c.Get<uint32_t>();
                e.preloadBytes = c.Get<uint16_t>();
                e.archive = c.Get<uint16_t>();
                e.offset = c.Get<uint32_t>();
                e.length = c.Get<uint32_t>();
                if (c.Get<uint16_t>() != 0xFFFF) Fail("bad VPK entry terminator");
                e.preloadOffset = headerSize + c.at;
                c.Take(e.preloadBytes);
                e.pathOffset = uint32_t(m_pathArena.size());
                if (hasDir) m_pathArena.append(lowerDir);
                for (char ch : name) m_pathArena.push_back(AsciiLower(ch));
                if (hasExt) m_pathArena.append(lowerExt);
                e.pathLen = uint32_t(m_pathArena.size()) - e.pathOffset;
                m_entries.push_back(e);
            }
        }
    }
    BuildIndex();
}

void Vpk::BuildIndex() {
    if (m_entries.empty()) return;
    size_t cap = 16;
    while (cap * 2 < m_entries.size() * 3) cap <<= 1; // <= 0.67 load factor
    m_buckets.assign(cap, 0);
    const size_t mask = cap - 1;
    for (uint32_t idx = 0; idx < uint32_t(m_entries.size()); ++idx) {
        const std::string_view key = EntryPath(m_entries[idx]);
        size_t slot = size_t(HashPathLower(key)) & mask;
        while (m_buckets[slot] != 0) {
            if (EntryPath(m_entries[m_buckets[slot] - 1]) == key) break; // keep first entry matching emplace semantics
            slot = (slot + 1) & mask;
        }
        if (m_buckets[slot] == 0) m_buckets[slot] = idx + 1;
    }
}

const Vpk::Entry *Vpk::FindEntry(std::string_view path, bool alreadyLower) const {
    if (m_buckets.empty()) return nullptr;
    const size_t mask = m_buckets.size() - 1;
    size_t slot = size_t(alreadyLower ? HashPathLower(path) : HashPathNoCase(path)) & mask;
    while (true) {
        const uint32_t stored = m_buckets[slot];
        if (stored == 0) return nullptr;
        const Entry &e = m_entries[stored - 1];
        const std::string_view key = EntryPath(e);
        if (alreadyLower ? (key == path) : EqualPathNoCase(key, path)) return &e;
        slot = (slot + 1) & mask;
    }
}

std::filesystem::path Vpk::ArchivePath(uint16_t index) const {
    std::wstring stem = m_path.stem().wstring();
    if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, L"_dir") == 0) stem.resize(stem.size() - 4);
    wchar_t suffix[16];
    swprintf_s(suffix, L"_%03u.vpk", unsigned(index));
    return m_path.parent_path() / (stem + suffix);
}

bool Vpk::Contains(const std::string &path) const { return FindEntry(path, false) != nullptr; }
bool Vpk::ContainsLower(std::string_view lowerPath) const { return FindEntry(lowerPath, true) != nullptr; }

uint64_t Vpk::Size(const std::string &path) const {
    const Entry *e = FindEntry(path, false);
    return !e ? 0 : uint64_t(e->preloadBytes) + e->length;
}

// Positional reads (OVERLAPPED offset) on a cached handle: no seek state, so concurrent readers of
// one package do not need to serialize anything but the handle lookup.
bool Vpk::ReadRange(uint16_t archive, const std::filesystem::path &file, uint64_t offset, uint64_t size, uint8_t *out) const {
    if (!m_files) return ReadFileRange(file, offset, size, out);
    HANDLE handle = INVALID_HANDLE_VALUE;
    {
        std::lock_guard<std::mutex> lock(m_files->mutex);
        if (archive == 0x7FFF && m_backingFile.empty()) {
            if (!m_files->dirTried) {
                m_files->dirHandle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
                m_files->dirTried = true;
            }
            handle = m_files->dirHandle;
        } else if (archive < 1024 && m_backingFile.empty()) {
            if (archive >= m_files->archives.size()) {
                m_files->archives.resize(size_t(archive) + 1, INVALID_HANDLE_VALUE);
                m_files->archiveTried.resize(size_t(archive) + 1, 0);
            }
            if (!m_files->archiveTried[archive]) {
                const auto archiveFile = file.empty() ? ArchivePath(archive) : file;
                m_files->archives[archive] = CreateFileW(archiveFile.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS,
                                                         nullptr);
                m_files->archiveTried[archive] = 1;
            }
            handle = m_files->archives[archive];
        } else {
            const auto actualFile = file.empty() ? ArchivePath(archive) : file;
            auto it = m_files->extra.find(actualFile.native());
            if (it == m_files->extra.end()) {
                HANDLE opened = CreateFileW(actualFile.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
                it = m_files->extra.emplace(actualFile.native(), opened).first;
            }
            handle = it->second;
        }
    }
    return ReadHandleRange(handle, offset, size, out);
}

bool Vpk::ReadEntry(const Entry &e, std::string_view pathForErr, std::vector<uint8_t> &out) const {
    const auto readSlice = [&](uint16_t archive, const std::filesystem::path &file, uint64_t offset, uint64_t size, uint8_t *dst) {
        if (!m_bytes.empty()) {
            if (offset > m_bytes.size() || size > m_bytes.size() - offset)
                Fail("VPK entry out of range: " + std::string(pathForErr));
            std::memcpy(dst, m_bytes.data() + offset, size_t(size));
            return;
        }
        if (!m_backingFile.empty()) {
            if (offset > m_sliceSize || size > m_sliceSize - offset)
                Fail("VPK entry out of range: " + std::string(pathForErr));
            if (m_onFileRead) m_onFileRead(m_backingFile);
            if (!ReadRange(0x7FFEu, m_backingFile, m_sliceOffset + offset, size, dst))
                Fail("cannot read VPK entry " + std::string(pathForErr));
            return;
        }
        if (m_onFileRead) m_onFileRead(file.empty() ? ArchivePath(archive) : file);
        if (!ReadRange(archive, file, offset, size, dst)) Fail("cannot read VPK entry " + std::string(pathForErr));
    };
    out.resize(size_t(e.preloadBytes) + e.length);
    // Preload bytes always live in the directory file itself, right after the entry record.
    if (e.preloadBytes) readSlice(0x7FFF, m_path, e.preloadOffset, e.preloadBytes, out.data());
    if (e.length) {
        if (e.archive != 0x7FFF && (!m_bytes.empty() || !m_backingFile.empty()))
            Fail("nested VPK references an archive file");
        const std::filesystem::path emptyPath;
        const std::filesystem::path &file = e.archive == 0x7FFF ? m_path : emptyPath;
        readSlice(e.archive, file, e.archive == 0x7FFF ? m_dataStart + e.offset : e.offset, e.length,
                  out.data() + e.preloadBytes);
    }
    return true;
}

bool Vpk::Read(const std::string &path, std::vector<uint8_t> &out) const {
    const Entry *e = FindEntry(path, false);
    if (!e) return false;
    return ReadEntry(*e, path, out);
}

bool Vpk::ReadLower(std::string_view lowerPath, std::vector<uint8_t> &out) const {
    const Entry *e = FindEntry(lowerPath, true);
    if (!e) return false;
    return ReadEntry(*e, lowerPath, out);
}

std::shared_ptr<Vpk> Vpk::OpenNestedVpk(const std::string &path) const {
    const Entry *e = FindEntry(path, false);
    if (!e) return nullptr;
    // Slice-backed when the nested VPK sits contiguously on disk (no preload split, not in-memory).
    if (m_bytes.empty() && m_backingFile.empty() && e->preloadBytes == 0 && e->length >= 12 && m_files) {
        const std::filesystem::path container = e->archive == 0x7FFF ? m_path : ArchivePath(e->archive);
        const uint64_t baseOffset = e->archive == 0x7FFF ? m_dataStart + e->offset : e->offset;
        return std::shared_ptr<Vpk>(new Vpk(m_files, container, baseOffset, e->length, path));
    }
    std::vector<uint8_t> bytes;
    if (!ReadEntry(*e, path, bytes)) return nullptr;
    return std::make_shared<Vpk>(std::move(bytes), path);
}

std::string Vpk::Sha256Entry(const std::string &path) const {
    const Entry *e = FindEntry(path, false);
    if (!e) return {};
    if (!m_bytes.empty()) {
        std::vector<uint8_t> tmp;
        ReadEntry(*e, path, tmp);
        return Sha256Bytes(tmp.data(), tmp.size());
    }
    Sha256Hasher sha;
    if (e->preloadBytes) {
        std::vector<uint8_t> preload(e->preloadBytes);
        if (!m_backingFile.empty()) {
            if (!ReadRange(0x7FFEu, m_backingFile, m_sliceOffset + e->preloadOffset, e->preloadBytes, preload.data()))
                Fail("cannot read VPK entry " + path);
        } else if (!ReadRange(0x7FFF, m_path, e->preloadOffset, e->preloadBytes, preload.data())) {
            Fail("cannot read VPK entry " + path);
        }
        sha.Update(preload.data(), preload.size());
    }
    if (e->length) {
        const uint64_t total = e->length;
        const size_t chunkMax = size_t(std::min<uint64_t>(total, 4u << 20));
        std::vector<uint8_t> buf(chunkMax);
        const std::filesystem::path emptyPath;
        const std::filesystem::path &file = !m_backingFile.empty() ? m_backingFile : (e->archive == 0x7FFF ? m_path : emptyPath);
        const uint16_t arch = !m_backingFile.empty() ? 0x7FFEu : e->archive;
        uint64_t base = !m_backingFile.empty() ? m_sliceOffset + m_dataStart + e->offset
                                                : (e->archive == 0x7FFF ? m_dataStart + e->offset : e->offset);
        uint64_t done = 0;
        while (done < total) {
            const size_t n = size_t(std::min<uint64_t>(chunkMax, total - done));
            if (!ReadRange(arch, file, base + done, n, buf.data())) Fail("cannot read VPK entry " + path);
            sha.Update(buf.data(), n);
            done += n;
        }
    }
    return sha.FinishHex();
}

std::vector<std::string> Vpk::List(const std::string &extension) const {
    std::vector<std::string> out;
    const std::string suffix = "." + Lower(extension);
    for (const Entry &e : m_entries) {
        const std::string_view name = EntryPath(e);
        if (name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
            out.emplace_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> Vpk::ListAll() const {
    std::vector<std::string> out;
    out.reserve(m_entries.size());
    for (const Entry &e : m_entries) out.emplace_back(EntryPath(e));
    std::sort(out.begin(), out.end());
    return out;
}

std::string CompiledResourcePath(std::string path) {
    path = Lower(std::move(path));
    std::replace(path.begin(), path.end(), '\\', '/');
    size_t lead = 0;
    while (lead < path.size() && path[lead] == '/') ++lead;
    if (lead) path.erase(0, lead);
    if (path.size() < 2 || path.compare(path.size() - 2, 2, "_c") != 0) path += "_c";
    return path;
}

bool PackageSet::Read(const std::string &resourcePath, std::vector<uint8_t> &out) const {
    const std::string compiled = CompiledResourcePath(resourcePath);
    for (const auto &vpk : m_packages)
        if (vpk->ReadLower(compiled, out)) return true;
    for (const auto &folder : m_diskPaths) {
        const auto file = folder / std::filesystem::u8path(compiled);
        if (!std::filesystem::is_regular_file(file)) continue;
        if (m_onFileRead) m_onFileRead(file);
        std::ifstream in(file, std::ios::binary | std::ios::ate);
        if (!in) continue;
        out.resize(size_t(in.tellg()));
        in.seekg(0);
        in.read(reinterpret_cast<char *>(out.data()), std::streamsize(out.size()));
        if (!in && !out.empty()) continue;
        return true;
    }
    return false;
}

bool PackageSet::Contains(const std::string &resourcePath) const {
    const std::string compiled = CompiledResourcePath(resourcePath);
    for (const auto &vpk : m_packages)
        if (vpk->ContainsLower(compiled)) return true;
    for (const auto &folder : m_diskPaths)
        if (std::filesystem::is_regular_file(folder / std::filesystem::u8path(compiled))) return true;
    return false;
}

std::vector<std::string> GameInfoSearchPaths(const std::filesystem::path &gameInfo) {
    std::ifstream in(gameInfo, std::ios::binary | std::ios::ate);
    if (!in) Fail("cannot open " + gameInfo.u8string());
    const auto len = in.tellg();
    std::string text(len > 0 ? size_t(len) : 0, '\0');
    in.seekg(0);
    if (!text.empty()) in.read(text.data(), std::streamsize(text.size()));
    // Tokenise the KeyValues1 text, then walk FileSystem { SearchPaths { Game <path> ... } }.
    std::vector<std::string> tokens;
    for (size_t i = 0; i < text.size();) {
        const char ch = text[i];
        if (ch == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n') ++i;
        } else if (isspace(static_cast<unsigned char>(ch))) {
            ++i;
        } else if (ch == '{' || ch == '}') {
            tokens.emplace_back(1, ch);
            ++i;
        } else if (ch == '"') {
            const size_t end = text.find('"', i + 1);
            if (end == std::string::npos) break;
            tokens.push_back(text.substr(i + 1, end - i - 1));
            i = end + 1;
        } else {
            size_t end = i;
            while (end < text.size() && !isspace(static_cast<unsigned char>(text[end])) && text[end] != '{' && text[end] != '}') ++end;
            tokens.push_back(text.substr(i, end - i));
            i = end;
        }
    }
    std::vector<std::string> out;
    std::vector<std::string> stack;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i] == "}") {
            if (!stack.empty()) stack.pop_back();
            continue;
        }
        if (i + 1 < tokens.size() && tokens[i + 1] == "{") {
            stack.push_back(Lower(tokens[i]));
            ++i;
            continue;
        }
        if (i + 1 >= tokens.size()) break;
        const bool inSearchPaths = stack.size() >= 2 && stack.back() == "searchpaths" && stack[stack.size() - 2] == "filesystem";
        if (inSearchPaths) {
            std::string key = Lower(tokens[i]);
            // Keys can combine path IDs with '+' (e.g. "Game_LowViolence", "Game+Mod").
            bool game = false;
            size_t start = 0;
            while (start <= key.size()) {
                const size_t plus = key.find('+', start);
                if (key.substr(start, plus - start) == "game") game = true;
                if (plus == std::string::npos) break;
                start = plus + 1;
            }
            const std::string value = tokens[i + 1];
            if (game && value.find('|') == std::string::npos &&
                std::find(out.begin(), out.end(), Lower(value)) == out.end())
                out.push_back(Lower(value));
        }
        ++i;
    }
    if (out.empty()) Fail("gameinfo.gi lists no Game search paths");
    return out;
}

// ==========================================================================================
// KV3

const Kv3 *Kv3::Find(const char *key) const {
    if (type != Type::Object) return nullptr;
    for (const auto &[k, v] : obj)
        if (k == key) return &v;
    return nullptr;
}

const Kv3 &Kv3::operator[](const char *key) const {
    const Kv3 *v = Find(key);
    return v ? *v : NullValue();
}

double Kv3::Number(double fallback) const {
    switch (type) {
    case Type::Bool: return b ? 1 : 0;
    case Type::Int: return double(i);
    case Type::UInt: return double(u);
    case Type::Double: return d;
    default: return fallback;
    }
}

int64_t Kv3::Integer(int64_t fallback) const {
    switch (type) {
    case Type::Bool: return b ? 1 : 0;
    case Type::Int: return i;
    case Type::UInt: return int64_t(u);
    case Type::Double: return int64_t(d);
    default: return fallback;
    }
}

const std::string &Kv3::Str() const {
    static const std::string empty;
    return type == Type::String ? s.Ref() : empty;
}

const Kv3 &Kv3::At(size_t index) const { return type == Type::Array && index < arr.size() ? arr[index] : NullValue(); }

bool IsKv3Magic(const uint8_t *data, size_t size) {
    if (size < 4) return false;
    uint32_t magic;
    std::memcpy(&magic, data, 4);
    return magic == 0x03564B56u || (magic & 0xFFFFFF00u) == 0x4B563300u && (magic & 0xFF) >= 1 && (magic & 0xFF) <= 5;
}

namespace {

enum NodeType : uint8_t {
    KV_NULL = 1, KV_BOOLEAN = 2, KV_INT64 = 3, KV_UINT64 = 4, KV_DOUBLE = 5, KV_STRING = 6, KV_BLOB = 7,
    KV_ARRAY = 8, KV_OBJECT = 9, KV_ARRAY_TYPED = 10, KV_INT32 = 11, KV_UINT32 = 12, KV_TRUE = 13,
    KV_FALSE = 14, KV_INT64_ZERO = 15, KV_INT64_ONE = 16, KV_DOUBLE_ZERO = 17, KV_DOUBLE_ONE = 18,
    KV_FLOAT = 19, KV_INT16 = 20, KV_UINT16 = 21, KV_INT8 = 22, KV_UINT8 = 23,
    KV_ARRAY_BYTE_LENGTH = 24, KV_ARRAY_AUX = 25, KV_UINT32_ZERO = 26, KV_UINT32_ONE = 27,
};

struct Span {
    const uint8_t *p = nullptr;
    size_t n = 0;
    template <class T> T Pop() {
        if (n < sizeof(T)) Fail("KV3 buffer underrun");
        T v;
        std::memcpy(&v, p, sizeof(T));
        p += sizeof(T);
        n -= sizeof(T);
        return v;
    }
    Span Slice(size_t from, size_t to) const {
        if (from > to || to > n) Fail("KV3 slice out of range");
        return Span{p + from, to - from};
    }
};

struct Buffers {
    Span b1, b2, b4, b8;
};

struct Context {
    int version = 0;
    Span types, objectLengths, blobs, blobLengths;
    std::vector<std::string_view> strings; // zero-copy views into buffer1
    Buffers buffer, aux;
};

void Align(size_t &offset, size_t alignment) { offset = (offset + alignment - 1) & ~(alignment - 1); }

// Negative and out-of-range ids, including -1 for an empty string, resolve to an empty string.
std::string_view ReadStringView(const Context &ctx, int32_t id) {
    return id >= 0 && size_t(id) < ctx.strings.size() ? ctx.strings[size_t(id)] : std::string_view();
}

// Flag byte -> ValveKeyValue KVFlag (resource=1, resource_name=2, panorama=3, soundevent=4,
// subclass=5, entity_name=6). Versions before 3 store it as a bit position instead.
uint8_t NormalizeFlag(uint8_t raw, int version) {
    if (version >= 3) {
        if (raw > 6) Fail("unexpected KV3 flag " + std::to_string(raw));
        return raw;
    }
    if (raw & 4) raw ^= 4; // multiline-string marker, not a real flag
    switch (raw) {
    case 0: return 0;
    case 1: return 1;
    case 2: return 2;
    case 8: return 3;
    case 16: return 4;
    case 32: return 5;
    default: Fail("unexpected KV3 flag " + std::to_string(raw));
    }
}

std::pair<uint8_t, uint8_t> ReadType(Context &ctx) {
    uint8_t type = ctx.types.Pop<uint8_t>();
    uint8_t flag = 0;
    if (ctx.version >= 3) {
        if (type & 0x80) flag = NormalizeFlag(ctx.types.Pop<uint8_t>(), ctx.version);
        if (type & 0x40) ctx.types.Pop<uint8_t>(); // no known writer sets this bit
        type &= 0x3F;
    } else if (type & 0x80) {
        type &= 0x7F;
        flag = NormalizeFlag(ctx.types.Pop<uint8_t>(), ctx.version);
    }
    return {type, flag};
}

Kv3 ReadValue(Context &ctx, uint8_t type, uint8_t flag);

// A repeated member name replaces the earlier value, keeping its position.
// For objects with >16 members, callers pass an O(1) index map keyed by string_view into ctx.strings.
void AddMember(Kv3 &parent, std::string_view name, Kv3 value, std::unordered_map<std::string_view, size_t> *index = nullptr) {
    if (index) {
        const auto [it, inserted] = index->emplace(name, parent.obj.size());
        if (!inserted) {
            parent.obj[it->second].second = std::move(value);
            return;
        }
        parent.obj.emplace_back(std::string(name), std::move(value));
        return;
    }
    for (auto &[k, v] : parent.obj)
        if (k == name) {
            v = std::move(value);
            return;
        }
    parent.obj.emplace_back(std::string(name), std::move(value));
}

void ParseMember(Context &ctx, Kv3 &parent, std::unordered_map<std::string_view, size_t> *index = nullptr) {
    const auto [type, flag] = ReadType(ctx);
    if (parent.type == Kv3::Type::Array) {
        parent.arr.push_back(ReadValue(ctx, type, flag));
        return;
    }
    const int32_t id = ctx.buffer.b4.Pop<int32_t>();
    const std::string_view name = ReadStringView(ctx, id);
    AddMember(parent, name, ReadValue(ctx, type, flag), index);
}

Kv3 ReadValue(Context &ctx, uint8_t type, uint8_t flag) {
    Kv3 v;
    v.flag = flag;
    Buffers &buf = ctx.buffer;
    switch (type) {
    case KV_NULL: v.type = Kv3::Type::Null; break;
    case KV_TRUE: v.type = Kv3::Type::Bool; v.b = true; break;
    case KV_FALSE: v.type = Kv3::Type::Bool; v.b = false; break;
    case KV_INT64_ZERO: v.type = Kv3::Type::Int; v.i = 0; break;
    case KV_INT64_ONE: v.type = Kv3::Type::Int; v.i = 1; break;
    case KV_DOUBLE_ZERO: v.type = Kv3::Type::Double; v.d = 0; break;
    case KV_DOUBLE_ONE: v.type = Kv3::Type::Double; v.d = 1; break;
    // Constant uint32 nodes, written by CS2 resources since the 2026-11-20 update (VRF "UINT32_ZERO/ONE").
    case KV_UINT32_ZERO: v.type = Kv3::Type::UInt; v.width = Kv3::Width::UInt32; v.u = 0; break;
    case KV_UINT32_ONE: v.type = Kv3::Type::UInt; v.width = Kv3::Width::UInt32; v.u = 1; break;
    case KV_BOOLEAN: v.type = Kv3::Type::Bool; v.b = buf.b1.Pop<uint8_t>() == 1; break;
    case KV_INT8: v.type = Kv3::Type::Int; v.width = Kv3::Width::Int32; v.i = buf.b1.Pop<int8_t>(); break;
    case KV_UINT8: v.type = Kv3::Type::UInt; v.width = Kv3::Width::UInt32; v.u = buf.b1.Pop<uint8_t>(); break;
    case KV_INT16: v.type = Kv3::Type::Int; v.width = Kv3::Width::Int16; v.i = buf.b2.Pop<int16_t>(); break;
    case KV_UINT16: v.type = Kv3::Type::UInt; v.width = Kv3::Width::UInt16; v.u = buf.b2.Pop<uint16_t>(); break;
    case KV_INT32: v.type = Kv3::Type::Int; v.width = Kv3::Width::Int32; v.i = buf.b4.Pop<int32_t>(); break;
    case KV_UINT32: v.type = Kv3::Type::UInt; v.width = Kv3::Width::UInt32; v.u = buf.b4.Pop<uint32_t>(); break;
    case KV_FLOAT: v.type = Kv3::Type::Double; v.width = Kv3::Width::Float; v.d = buf.b4.Pop<float>(); break;
    case KV_INT64: v.type = Kv3::Type::Int; v.i = buf.b8.Pop<int64_t>(); break;
    case KV_UINT64: v.type = Kv3::Type::UInt; v.u = buf.b8.Pop<uint64_t>(); break;
    case KV_DOUBLE: v.type = Kv3::Type::Double; v.d = buf.b8.Pop<double>(); break;
    case KV_STRING: {
        v.type = Kv3::Type::String;
        const std::string_view sv = ReadStringView(ctx, buf.b4.Pop<int32_t>());
        if (!sv.empty()) v.s = std::string(sv);
        break;
    }
    case KV_BLOB: {
        v.type = Kv3::Type::Blob;
        if (ctx.version < 2) {
            const int32_t length = buf.b4.Pop<int32_t>();
            if (length < 0 || size_t(length) > buf.b1.n) Fail("KV3 blob out of range");
            if (length > 0) v.blob.assign(buf.b1.p, buf.b1.p + length);
            buf.b1 = buf.b1.Slice(size_t(length), buf.b1.n);
        } else {
            const int32_t length = ctx.blobLengths.Pop<int32_t>();
            if (length < 0 || size_t(length) > ctx.blobs.n) Fail("KV3 blob out of range");
            if (length > 0) v.blob.assign(ctx.blobs.p, ctx.blobs.p + length);
            ctx.blobs = ctx.blobs.Slice(size_t(length), ctx.blobs.n);
        }
        break;
    }
    case KV_ARRAY: {
        v.type = Kv3::Type::Array;
        const int32_t length = buf.b4.Pop<int32_t>();
        if (length < 0) Fail("negative KV3 array length");
        v.arr.reserve(size_t(length));
        for (int32_t k = 0; k < length; ++k) ParseMember(ctx, v);
        break;
    }
    case KV_ARRAY_TYPED:
    case KV_ARRAY_BYTE_LENGTH: {
        v.type = Kv3::Type::Array;
        const int32_t length = type == KV_ARRAY_BYTE_LENGTH ? int32_t(buf.b1.Pop<uint8_t>()) : buf.b4.Pop<int32_t>();
        if (length < 0) Fail("negative KV3 array length");
        const auto [sub, subFlag] = ReadType(ctx);
        v.arr.reserve(size_t(length));
        for (int32_t k = 0; k < length; ++k) v.arr.push_back(ReadValue(ctx, sub, subFlag));
        break;
    }
    case KV_ARRAY_AUX: {
        v.type = Kv3::Type::Array;
        const int32_t length = buf.b1.Pop<uint8_t>();
        const auto [sub, subFlag] = ReadType(ctx);
        std::swap(ctx.buffer, ctx.aux);
        v.arr.reserve(size_t(length));
        for (int32_t k = 0; k < length; ++k) v.arr.push_back(ReadValue(ctx, sub, subFlag));
        std::swap(ctx.buffer, ctx.aux);
        break;
    }
    case KV_OBJECT: {
        v.type = Kv3::Type::Object;
        const int32_t length = ctx.version >= 5 ? ctx.objectLengths.Pop<int32_t>() : buf.b4.Pop<int32_t>();
        if (length < 0) Fail("negative KV3 object length");
        v.obj.reserve(size_t(length));
        if (length > 16) {
            std::unordered_map<std::string_view, size_t> index;
            index.reserve(size_t(length));
            for (int32_t k = 0; k < length; ++k) ParseMember(ctx, v, &index);
        } else {
            for (int32_t k = 0; k < length; ++k) ParseMember(ctx, v);
        }
        break;
    }
    default: Fail("unknown KV3 node type " + std::to_string(type));
    }
    return v;
}

void Lz4Exact(const uint8_t *src, size_t srcSize, uint8_t *dst, size_t dstSize) {
    const int written = LZ4_decompress_safe(reinterpret_cast<const char *>(src), reinterpret_cast<char *>(dst), int(srcSize), int(dstSize));
    if (written < 0 || size_t(written) != dstSize) Fail("LZ4 decompression failed");
}

void ZstdExact(const uint8_t *src, size_t srcSize, uint8_t *dst, size_t dstSize) {
    if (ZstdDecompress(src, srcSize, dst, dstSize) != dstSize) Fail("ZSTD decompression failed");
}

std::vector<std::string_view> ReadStrings(Span &s, int count) {
    std::vector<std::string_view> out;
    out.reserve(size_t(count));
    for (int k = 0; k < count; ++k) {
        const uint8_t *end = static_cast<const uint8_t *>(std::memchr(s.p, 0, s.n));
        if (!end) Fail("unterminated KV3 string");
        out.emplace_back(reinterpret_cast<const char *>(s.p), size_t(end - s.p));
        s = s.Slice(size_t(end - s.p) + 1, s.n);
    }
    return out;
}

// Legacy (VKV3) reader.
struct LegacyReader {
    Cursor c;
    std::vector<std::string_view> strings;
    std::pair<uint8_t, uint8_t> Type() {
        uint8_t t = c.Get<uint8_t>(), f = 0;
        if (t & 0x80) {
            t &= 0x7F;
            f = NormalizeFlag(c.Get<uint8_t>(), 0);
        }
        return {t, f};
    }
    std::string_view Str(int32_t id) const { return id >= 0 && size_t(id) < strings.size() ? strings[size_t(id)] : std::string_view(); }
    void Member(Kv3 &parent, std::unordered_map<std::string_view, size_t> *index = nullptr) {
        std::string_view name;
        const bool object = parent.type == Kv3::Type::Object;
        if (object) name = Str(c.Get<int32_t>());
        const auto [t, f] = Type();
        Kv3 v = Value(t, f);
        if (object) AddMember(parent, name, std::move(v), index);
        else parent.arr.push_back(std::move(v));
    }
    Kv3 Value(uint8_t t, uint8_t f) {
        Kv3 v;
        v.flag = f;
        switch (t) {
        case KV_NULL: break;
        case KV_BOOLEAN: v.type = Kv3::Type::Bool; v.b = c.Get<uint8_t>() != 0; break;
        case KV_TRUE: v.type = Kv3::Type::Bool; v.b = true; break;
        case KV_FALSE: v.type = Kv3::Type::Bool; break;
        case KV_INT64_ZERO: v.type = Kv3::Type::Int; break;
        case KV_INT64_ONE: v.type = Kv3::Type::Int; v.i = 1; break;
        case KV_INT64: v.type = Kv3::Type::Int; v.i = c.Get<int64_t>(); break;
        case KV_UINT64: v.type = Kv3::Type::UInt; v.u = c.Get<uint64_t>(); break;
        case KV_INT32: v.type = Kv3::Type::Int; v.width = Kv3::Width::Int32; v.i = c.Get<int32_t>(); break;
        case KV_UINT32: v.type = Kv3::Type::UInt; v.width = Kv3::Width::UInt32; v.u = c.Get<uint32_t>(); break;
        case KV_DOUBLE: v.type = Kv3::Type::Double; v.d = c.Get<double>(); break;
        case KV_DOUBLE_ZERO: v.type = Kv3::Type::Double; break;
        case KV_DOUBLE_ONE: v.type = Kv3::Type::Double; v.d = 1; break;
        case KV_STRING: {
            v.type = Kv3::Type::String;
            const std::string_view sv = Str(c.Get<int32_t>());
            if (!sv.empty()) v.s = std::string(sv);
            break;
        }
        case KV_BLOB: {
            v.type = Kv3::Type::Blob;
            const int32_t length = c.Get<int32_t>();
            if (length < 0) Fail("negative KV3 blob");
            const uint8_t *p = c.Take(size_t(length));
            if (length > 0) v.blob.assign(p, p + length);
            break;
        }
        case KV_ARRAY: {
            v.type = Kv3::Type::Array;
            const int32_t length = c.Get<int32_t>();
            if (length < 0 || size_t(length) > c.n - c.at) Fail("bad legacy KV3 array length");
            v.arr.reserve(size_t(length));
            for (int32_t k = 0; k < length; ++k) Member(v);
            break;
        }
        case KV_ARRAY_TYPED: {
            v.type = Kv3::Type::Array;
            const int32_t length = c.Get<int32_t>();
            if (length < 0 || size_t(length) > c.n - c.at) Fail("bad legacy KV3 array length");
            const auto [st, sf] = Type();
            v.arr.reserve(size_t(length));
            for (int32_t k = 0; k < length; ++k) v.arr.push_back(Value(st, sf));
            break;
        }
        case KV_OBJECT: {
            v.type = Kv3::Type::Object;
            const int32_t length = c.Get<int32_t>();
            if (length < 0 || size_t(length) > c.n - c.at) Fail("bad legacy KV3 object length");
            v.obj.reserve(size_t(length));
            if (length > 16) {
                std::unordered_map<std::string_view, size_t> index;
                index.reserve(size_t(length));
                for (int32_t k = 0; k < length; ++k) Member(v, &index);
            } else {
                for (int32_t k = 0; k < length; ++k) Member(v);
            }
            break;
        }
        default: Fail("unknown legacy KV3 node type");
        }
        return v;
    }
};

const uint8_t kEncodingBinary[16] = {0x00, 0x05, 0x86, 0x1B, 0xD8, 0xF7, 0xC1, 0x40, 0xAD, 0x82, 0x75, 0xA4, 0x82, 0x67, 0xE7, 0x14};
const uint8_t kEncodingLz4[16] = {0x8A, 0x34, 0x47, 0x68, 0xA1, 0x63, 0x5C, 0x4F, 0xA1, 0x97, 0x53, 0x80, 0x6F, 0xD9, 0xB1, 0x19};

Kv3 DecodeLegacy(Cursor c) {
    const uint8_t *encoding = c.Take(16);
    c.Take(16); // format
    std::vector<uint8_t> raw;
    const uint8_t *bufPtr = nullptr;
    size_t bufSize = 0;
    if (!std::memcmp(encoding, kEncodingLz4, 16)) {
        const int32_t outSize = c.Get<int32_t>();
        if (outSize < 0 || outSize > 1024 * 1024 * 1024) Fail("bad legacy KV3 size");
        raw.resize(size_t(outSize));
        Lz4Exact(c.p + c.at, c.n - c.at, raw.data(), raw.size());
        bufPtr = raw.data();
        bufSize = raw.size();
    } else if (!std::memcmp(encoding, kEncodingBinary, 16)) {
        bufPtr = c.p + c.at;
        bufSize = c.n - c.at;
    } else {
        Fail("unsupported legacy KV3 encoding");
    }
    LegacyReader r{Cursor{bufPtr, bufSize}};
    const uint32_t count = r.c.Get<uint32_t>();
    r.strings.reserve(count);
    for (uint32_t k = 0; k < count; ++k) r.strings.push_back(r.c.CStrView());
    const auto [t, f] = r.Type();
    Kv3 root = r.Value(t, f);
    if (r.c.Get<uint32_t>() != 0xFFFFFFFFu) Fail("bad legacy KV3 trailer");
    return root;
}

} // namespace

Kv3 DecodeKv3(const uint8_t *data, size_t size) {
    Cursor c{data, size};
    const uint32_t magic = c.Get<uint32_t>();
    if (magic == 0x03564B56u) return DecodeLegacy(c);
    const int version = int(magic & 0xFF);
    if ((magic & 0xFFFFFF00u) != 0x4B563300u || version < 1 || version > 5) Fail("not binary KV3");
    Context ctx;
    ctx.version = version;
    c.Take(16); // format GUID
    const uint32_t compression = c.Get<uint32_t>();
    if (compression == 4) Fail(version < 5 ? "z3 KV3 compression requires version 5" : "z3 compressed KV3 is not supported yet");
    if (compression > 2) Fail("unknown KV3 compression");
    uint16_t frameSize = 0;
    int32_t countBytes1 = 0, countBytes4 = 0, countBytes8 = 0, countTypes = 0, sizeUncompressedTotal = 0,
            sizeCompressedTotal = 0, countBlocks = 0, sizeBlobs = 0, countBytes2 = 0;
    if (version == 1) {
        countBytes1 = c.Get<int32_t>();
        countBytes4 = c.Get<int32_t>();
        countBytes8 = c.Get<int32_t>();
        sizeUncompressedTotal = c.Get<int32_t>();
        sizeCompressedTotal = int32_t(size - c.at);
    } else {
        if (c.Get<uint16_t>() != 0) Fail("KV3 compression dictionaries unsupported");
        frameSize = c.Get<uint16_t>();
        countBytes1 = c.Get<int32_t>();
        countBytes4 = c.Get<int32_t>();
        countBytes8 = c.Get<int32_t>();
        countTypes = c.Get<int32_t>();
        c.Get<uint16_t>(); // object count
        c.Get<uint16_t>(); // array count
        sizeUncompressedTotal = c.Get<int32_t>();
        sizeCompressedTotal = c.Get<int32_t>();
        countBlocks = c.Get<int32_t>();
        sizeBlobs = c.Get<int32_t>();
    }
    if (version >= 4) {
        countBytes2 = c.Get<int32_t>();
        c.Get<int32_t>(); // block compressed sizes bytes
    }
    int32_t sizeU1 = sizeUncompressedTotal, sizeC1 = sizeCompressedTotal, sizeU2 = 0, sizeC2 = 0;
    int32_t b2c1 = 0, b2c2 = 0, b2c4 = 0, b2c8 = 0, b2objects = 0;
    if (version >= 5) {
        sizeU1 = c.Get<int32_t>();
        sizeC1 = c.Get<int32_t>();
        sizeU2 = c.Get<int32_t>();
        sizeC2 = c.Get<int32_t>();
        b2c1 = c.Get<int32_t>();
        b2c2 = c.Get<int32_t>();
        b2c4 = c.Get<int32_t>();
        b2c8 = c.Get<int32_t>();
        c.Get<int32_t>();
        b2objects = c.Get<int32_t>();
        c.Get<int32_t>(); // arrays
        c.Get<int32_t>();
    }
    const auto sane = [](int32_t v) { return v >= 0 && v <= 1024 * 1024 * 1024; };
    if (!sane(sizeU1) || !sane(sizeC1) || !sane(sizeU2) || !sane(sizeC2) || !sane(sizeBlobs) || countBlocks < 0)
        Fail("KV3 sizes out of range");

    // Buffer 1 (zero-copy slice when uncompressed)
    const bool zstdWithBlobs = version < 5 && compression == 2;
    std::vector<uint8_t> buffer1;
    const uint8_t *b1Ptr = nullptr;
    if (compression == 0) {
        b1Ptr = c.Take(size_t(sizeU1));
    } else if (compression == 1) {
        buffer1.resize(size_t(sizeU1));
        Lz4Exact(c.Take(size_t(sizeC1)), size_t(sizeC1), buffer1.data(), size_t(sizeU1));
        b1Ptr = buffer1.data();
    } else {
        buffer1.resize(size_t(sizeU1) + (zstdWithBlobs ? size_t(sizeBlobs) : 0));
        ZstdExact(c.Take(size_t(sizeC1)), size_t(sizeC1), buffer1.data(), buffer1.size());
        b1Ptr = buffer1.data();
    }
    Span s1{b1Ptr, size_t(sizeU1)};
    Buffers b1;
    size_t offset = 0;
    if (countBytes1 > 0) { b1.b1 = s1.Slice(offset, offset + size_t(countBytes1)); offset += size_t(countBytes1); }
    if (countBytes2 > 0) { Align(offset, 2); b1.b2 = s1.Slice(offset, offset + size_t(countBytes2) * 2); offset += size_t(countBytes2) * 2; }
    if (countBytes4 > 0) { Align(offset, 4); b1.b4 = s1.Slice(offset, offset + size_t(countBytes4) * 4); offset += size_t(countBytes4) * 4; }
    if (countBytes8 > 0) { Align(offset, 8); b1.b8 = s1.Slice(offset, offset + size_t(countBytes8) * 8); offset += size_t(countBytes8) * 8; }
    else if (version < 5) Align(offset, 8);
    const int32_t countStrings = b1.b4.Pop<int32_t>();
    if (countStrings < 0) Fail("negative KV3 string count");
    Span blobSizes;
    if (version >= 5) {
        ctx.aux = b1;
        ctx.strings = ReadStrings(ctx.aux.b1, countStrings);
    } else {
        ctx.buffer = b1;
        ctx.aux = b1; // one buffer before version 5; ARRAY_AUX reads it too
        Span strings = s1.Slice(offset, s1.n);
        const size_t before = strings.n;
        ctx.strings = ReadStrings(strings, countStrings);
        const size_t stringsStart = offset;
        offset += before - strings.n;
        const size_t typesLength = version == 1 ? size_t(sizeUncompressedTotal) - offset - 4
                                                : size_t(countTypes) - offset + stringsStart;
        ctx.types = s1.Slice(offset, offset + typesLength);
        offset += typesLength;
        if (countBlocks == 0) {
            Span trailer = s1.Slice(offset, s1.n);
            if (trailer.Pop<uint32_t>() != 0xFFEEDD00u) Fail("bad KV3 trailer");
        } else {
            blobSizes = s1.Slice(offset, s1.n);
        }
    }

    // Buffer 2 (zero-copy slice when uncompressed)
    std::vector<uint8_t> buffer2;
    if (version >= 5) {
        const uint8_t *b2Ptr = nullptr;
        if (compression == 0) {
            b2Ptr = c.Take(size_t(sizeU2));
        } else {
            buffer2.resize(size_t(sizeU2));
            if (compression == 1) Lz4Exact(c.Take(size_t(sizeC2)), size_t(sizeC2), buffer2.data(), size_t(sizeU2));
            else ZstdExact(c.Take(size_t(sizeC2)), size_t(sizeC2), buffer2.data(), size_t(sizeU2));
            b2Ptr = buffer2.data();
        }
        Span s2{b2Ptr, size_t(sizeU2)};
        size_t o = size_t(b2objects) * 4;
        ctx.objectLengths = s2.Slice(0, o);
        Buffers b;
        if (b2c1 > 0) { b.b1 = s2.Slice(o, o + size_t(b2c1)); o += size_t(b2c1); }
        if (b2c2 > 0) { Align(o, 2); b.b2 = s2.Slice(o, o + size_t(b2c2) * 2); o += size_t(b2c2) * 2; }
        if (b2c4 > 0) { Align(o, 4); b.b4 = s2.Slice(o, o + size_t(b2c4) * 4); o += size_t(b2c4) * 4; }
        if (b2c8 > 0) { Align(o, 8); b.b8 = s2.Slice(o, o + size_t(b2c8) * 8); o += size_t(b2c8) * 8; }
        ctx.buffer = b;
        ctx.types = s2.Slice(o, o + size_t(countTypes));
        o += size_t(countTypes);
        if (countBlocks == 0) {
            Span trailer = s2.Slice(o, s2.n);
            if (trailer.Pop<uint32_t>() != 0xFFEEDD00u) Fail("bad KV3 trailer");
        } else {
            blobSizes = s2.Slice(o, s2.n);
        }
    }

    // Binary blobs (avoid triple copy for uncompressed and version<5 zstdWithBlobs)
    std::vector<uint8_t> blobs;
    if (countBlocks > 0) {
        ctx.blobLengths = blobSizes.Slice(0, size_t(countBlocks) * 4);
        blobSizes = blobSizes.Slice(size_t(countBlocks) * 4, blobSizes.n);
        if (blobSizes.Pop<uint32_t>() != 0xFFEEDD00u) Fail("bad KV3 blob trailer");
        if (compression == 0) {
            ctx.blobs = Span{c.Take(size_t(sizeBlobs)), size_t(sizeBlobs)};
        } else if (compression == 1) {
            blobs.resize(size_t(sizeBlobs));
            // Chained LZ4 frames: each frame may reference the previously decoded output.
            LZ4_streamDecode_t *stream = LZ4_createStreamDecode();
            size_t written = 0;
            try {
                Span lengths = ctx.blobLengths;
                while (lengths.n > 0) {
                    const int32_t length = lengths.Pop<int32_t>();
                    if (length < 0 || size_t(length) > blobs.size() - written) Fail("KV3 blob out of range");
                    const size_t blobEnd = written + size_t(length);
                    while (written < blobEnd) {
                        const uint16_t compressed = blobSizes.Pop<uint16_t>();
                        const size_t frame = std::min<size_t>(frameSize, blobEnd - written);
                        const int got = LZ4_decompress_safe_continue(stream, reinterpret_cast<const char *>(c.Take(compressed)),
                                                                     reinterpret_cast<char *>(blobs.data() + written), compressed, int(frame));
                        if (got < 1) Fail("LZ4 blob decompression failed");
                        written += size_t(got);
                    }
                }
                if (blobSizes.n != 0) Fail("LZ4 blob frame count mismatch");
            } catch (...) {
                LZ4_freeStreamDecode(stream);
                throw;
            }
            LZ4_freeStreamDecode(stream);
            if (written != blobs.size()) Fail("LZ4 blob size mismatch");
            ctx.blobs = Span{blobs.data(), blobs.size()};
        } else if (version >= 5) {
            blobs.resize(size_t(sizeBlobs));
            const int32_t compressedBlobs = sizeCompressedTotal - sizeC1 - sizeC2;
            if (compressedBlobs < 0) Fail("bad KV3 blob size");
            ZstdExact(c.Take(size_t(compressedBlobs)), size_t(compressedBlobs), blobs.data(), blobs.size());
            ctx.blobs = Span{blobs.data(), blobs.size()};
        } else {
            // Blobs are already decoded inline at buffer1 + sizeU1; slice directly without copying.
            ctx.blobs = Span{buffer1.data() + sizeU1, size_t(sizeBlobs)};
        }
        if (c.Get<uint32_t>() != 0xFFEEDD00u) Fail("bad KV3 blob trailer");
    }

    const auto [rootType, rootFlag] = ReadType(ctx);
    return ReadValue(ctx, rootType, rootFlag);
}

// ==========================================================================================
// Resource

namespace {
uint32_t FourCC(const char f[4]) {
    return uint32_t(uint8_t(f[0])) | uint32_t(uint8_t(f[1])) << 8 | uint32_t(uint8_t(f[2])) << 16 | uint32_t(uint8_t(f[3])) << 24;
}

void ParseResourceTable(const uint8_t *data, size_t size, std::vector<ResourceBlock> &blocks, uint32_t &declaredSize) {
    Cursor c{data, size};
    declaredSize = c.Get<uint32_t>();
    if (c.Get<uint16_t>() != 12) Fail("not a compiled resource");
    c.Get<uint16_t>(); // version
    const size_t blockOffsetField = c.at;
    const uint32_t blockOffset = c.Get<uint32_t>();
    const uint32_t blockCount = c.Get<uint32_t>();
    if (blockCount > 256) Fail("too many resource blocks");
    c.at = blockOffsetField + blockOffset;
    blocks.reserve(blockCount);
    for (uint32_t k = 0; k < blockCount; ++k) {
        ResourceBlock b;
        b.type = c.Get<uint32_t>();
        const size_t field = c.at;
        b.offset = uint32_t(field + c.Get<uint32_t>());
        b.size = c.Get<uint32_t>();
        // Empty blocks stay, so block indices (m_nBlockIndex, data_block, vbib_block) match the file.
        if (b.size && (b.offset > size || b.size > size - b.offset)) Fail("resource block out of range");
        if (!b.size) b.offset = 0;
        blocks.push_back(b);
    }
}
} // namespace

ResourceView::ResourceView(const uint8_t *data, size_t size) : m_data(data), m_size(size) {
    ParseResourceTable(m_data, m_size, m_blocks, m_declaredSize);
}

const ResourceBlock *ResourceView::Block(const char fourcc[4]) const {
    const uint32_t type = FourCC(fourcc);
    for (const auto &b : m_blocks)
        if (b.type == type && b.size) return &b;
    return nullptr;
}

std::vector<const ResourceBlock *> ResourceView::BlocksOfType(const char fourcc[4]) const {
    std::vector<const ResourceBlock *> out;
    const uint32_t type = FourCC(fourcc);
    for (const auto &b : m_blocks)
        if (b.type == type && b.size) out.push_back(&b);
    return out;
}

Kv3 ResourceView::Kv3Block(const char fourcc[4]) const {
    const ResourceBlock *b = Block(fourcc);
    if (!b) Fail(std::string("resource has no ") + std::string(fourcc, 4) + " block");
    return Kv3Block(*b);
}

Kv3 ResourceView::Kv3Block(const ResourceBlock &block) const {
    if (!IsKv3Magic(Data(block), block.size)) Fail("resource block is not KV3");
    return DecodeKv3(Data(block), block.size);
}

Resource::Resource(std::vector<uint8_t> bytes) : m_bytes(std::move(bytes)) {
    ParseResourceTable(m_bytes.data(), m_bytes.size(), m_blocks, m_declaredSize);
}

const ResourceBlock *Resource::Block(const char fourcc[4]) const {
    const uint32_t type = FourCC(fourcc);
    for (const auto &b : m_blocks)
        if (b.type == type && b.size) return &b;
    return nullptr;
}

std::vector<const ResourceBlock *> Resource::BlocksOfType(const char fourcc[4]) const {
    std::vector<const ResourceBlock *> out;
    const uint32_t type = FourCC(fourcc);
    for (const auto &b : m_blocks)
        if (b.type == type && b.size) out.push_back(&b);
    return out;
}

Kv3 Resource::Kv3Block(const char fourcc[4]) const {
    const ResourceBlock *b = Block(fourcc);
    if (!b) Fail(std::string("resource has no ") + std::string(fourcc, 4) + " block");
    return Kv3Block(*b);
}

Kv3 Resource::Kv3Block(const ResourceBlock &block) const {
    if (!IsKv3Magic(Data(block), block.size)) Fail("resource block is not KV3");
    return DecodeKv3(Data(block), block.size);
}

// ==========================================================================================
// Hashing

uint32_t StringToken(std::string_view text) {
    const uint32_t m = 0x5bd1e995u;
    const size_t length = text.size();
    if (!length) return 0;
    uint32_t h = 0x31415926u ^ uint32_t(length);
    size_t at = 0, left = length;
    const auto byte = [&](size_t k) { return uint32_t(uint8_t(AsciiLower(text[k]))); };
    while (left >= 4) {
        uint32_t k = byte(at) | byte(at + 1) << 8 | byte(at + 2) << 16 | byte(at + 3) << 24;
        at += 4;
        k *= m;
        k ^= k >> 24;
        k *= m;
        h *= m;
        h ^= k;
        left -= 4;
    }
    switch (left) {
    case 3: h ^= byte(at) | byte(at + 1) << 8; h ^= byte(at + 2) << 16; h *= m; break;
    case 2: h ^= byte(at) | byte(at + 1) << 8; h *= m; break;
    case 1: h ^= byte(at); h *= m; break;
    default: break;
    }
    h ^= h >> 13;
    h *= m;
    h ^= h >> 15;
    return h;
}

Sha256Hasher::Sha256Hasher() {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 ||
        BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) != 0) {
        if (hash) BCryptDestroyHash(hash);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
        Fail("SHA-256 unavailable");
    }
    m_alg = alg;
    m_hash = hash;
}

Sha256Hasher::~Sha256Hasher() {
    if (m_hash) BCryptDestroyHash(static_cast<BCRYPT_HASH_HANDLE>(m_hash));
    if (m_alg) BCryptCloseAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(m_alg), 0);
}

void Sha256Hasher::Update(const void *data, size_t size) {
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    while (size) {
        const ULONG chunk = ULONG(std::min<size_t>(size, 1u << 30));
        if (BCryptHashData(static_cast<BCRYPT_HASH_HANDLE>(m_hash), const_cast<PUCHAR>(bytes), chunk, 0) != 0)
            Fail("SHA-256 failed");
        bytes += chunk;
        size -= chunk;
    }
}

std::string Sha256Hasher::FinishHex() {
    uint8_t digest[32];
    if (BCryptFinishHash(static_cast<BCRYPT_HASH_HANDLE>(m_hash), digest, 32, 0) != 0) Fail("SHA-256 failed");
    static const char *digits = "0123456789abcdef";
    std::string out(64, '0');
    for (int k = 0; k < 32; ++k) {
        out[size_t(k) * 2] = digits[digest[k] >> 4];
        out[size_t(k) * 2 + 1] = digits[digest[k] & 15];
    }
    return out;
}

std::string Sha256Bytes(const void *data, size_t size) {
    Sha256Hasher sha;
    sha.Update(data, size);
    return sha.FinishHex();
}

std::string Sha256File(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) Fail("cannot open " + path.u8string());
    Sha256Hasher sha;
    std::vector<char> chunk(4 * 1024 * 1024);
    while (in) {
        in.read(chunk.data(), std::streamsize(chunk.size()));
        if (in.gcount() > 0) sha.Update(chunk.data(), size_t(in.gcount()));
    }
    return sha.FinishHex();
}

} // namespace Filmmaker::MapData
