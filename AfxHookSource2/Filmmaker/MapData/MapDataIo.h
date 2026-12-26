#pragma once

// Engine-free readers for Source 2 game data: VPK packages, compiled resource containers and
// binary KeyValues3. Format handling is ported from ValveResourceFormat (MIT,
// https://github.com/ValveResourceFormat/ValveResourceFormat), version 21.1 at commit 8d9f7d9
// (physics and textures: 20.0). Its license, which
// covers every MapData file marked as ported from it, is LICENSE-ValveResourceFormat.txt here.
// Every reader throws MapDataError on malformed input; callers treat that as "map data
// unavailable", never as a crash.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace Filmmaker::MapData {

struct MapDataError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// ------------------------------------------------------------------------------------------
// VPK packages

class Vpk {
public:
    // Reads the directory tree of a VPK v1/v2 file (a `_dir.vpk` or a single-file package).
    explicit Vpk(const std::filesystem::path &path);
    // A package that lives inside another package's bytes (workshop addons nest the map as
    // a `maps/<name>.vpk` entry). Multi-archive entries cannot appear here.
    Vpk(std::vector<uint8_t> bytes, std::string name);
    const std::filesystem::path &Path() const { return m_path; }
    // Lower-case, forward-slash resource path -> present.
    bool Contains(const std::string &path) const;
    bool ContainsLower(std::string_view lowerPath) const;
    // Reads one entry's bytes. False when the entry does not exist.
    bool Read(const std::string &path, std::vector<uint8_t> &out) const;
    bool ReadLower(std::string_view lowerPath, std::vector<uint8_t> &out) const;
    // An entry's size in bytes without reading it; 0 when it does not exist.
    uint64_t Size(const std::string &path) const;
    // Opens a nested single-file VPK entry directly backed by this package's file slice when
    // contiguous on disk (avoiding loading a 100-500 MiB nested Workshop VPK into RAM).
    std::shared_ptr<Vpk> OpenNestedVpk(const std::string &path) const;
    // Streaming SHA-256 of an entry without materializing it in memory. Empty if absent.
    std::string Sha256Entry(const std::string &path) const;
    // Every entry whose extension matches (`"vwnod_c"`), sorted ordinally.
    std::vector<std::string> List(const std::string &extension) const;
    // Every entry path, sorted ordinally.
    std::vector<std::string> ListAll() const;
    // Invoked for every physical file the package opens (directory file and archives), for
    // the manifest's source list.
    void SetFileReadCallback(std::function<void(const std::filesystem::path &)> cb) { m_onFileRead = std::move(cb); }

private:
    struct Entry {
        uint32_t pathOffset = 0, pathLen = 0;
        uint32_t crc = 0;
        uint16_t archive = 0;
        uint16_t preloadBytes = 0;
        uint32_t offset = 0, length = 0;
        uint64_t preloadOffset = 0;
    };
    struct FileHandles;
    // Slice-backed nested package living inside an on-disk outer VPK file.
    Vpk(std::shared_ptr<FileHandles> files, std::filesystem::path backingFile, uint64_t sliceOffset, uint64_t sliceSize,
        std::string name);
    std::filesystem::path m_path;
    std::filesystem::path m_backingFile; // non-empty for slice-backed nested VPKs
    uint64_t m_sliceOffset = 0, m_sliceSize = 0;
    std::vector<uint8_t> m_bytes; // in-memory package bytes (empty for on-disk/slice-backed packages)
    uint64_t m_dataStart = 0;
    std::string m_pathArena;      // flat contiguous storage of all lowercased paths
    std::vector<Entry> m_entries; // dense entry records
    std::vector<uint32_t> m_buckets; // open-addressing hash table: entryIndex + 1 (0 = empty)
    std::function<void(const std::filesystem::path &)> m_onFileRead;
    // Open read handles to the directory file and its archives, kept for the package's lifetime.
    // Extraction reads thousands of entries; opening a stream per entry was the cost.
    std::shared_ptr<FileHandles> m_files;
    const Entry *FindEntry(std::string_view path, bool alreadyLower) const;
    std::string_view EntryPath(const Entry &e) const { return std::string_view(m_pathArena.data() + e.pathOffset, e.pathLen); }
    bool ReadRange(uint16_t archive, const std::filesystem::path &file, uint64_t offset, uint64_t size, uint8_t *out) const;
    bool ReadEntry(const Entry &e, std::string_view pathForErr, std::vector<uint8_t> &out) const;
    std::filesystem::path ArchivePath(uint16_t index) const;
    void Parse(const uint8_t *tree, size_t treeSize, size_t headerSize);
    void BuildIndex();
};

// Resource lookup across packages: the map package first, then the game's shared packages in
// gameinfo.gi search-path order.
class PackageSet {
public:
    void Add(std::shared_ptr<Vpk> vpk) { m_packages.push_back(std::move(vpk)); }
    // Loose files on disk under these folders are searched last, in order.
    void AddDiskPath(std::filesystem::path folder) { m_diskPaths.push_back(std::move(folder)); }
    // Accepts compiled (`x.vmdl_c`) or source (`x.vmdl`) names; looks up the compiled one.
    bool Read(const std::string &resourcePath, std::vector<uint8_t> &out) const;
    bool Contains(const std::string &resourcePath) const;
    const std::vector<std::shared_ptr<Vpk>> &Packages() const { return m_packages; }
    void SetFileReadCallback(std::function<void(const std::filesystem::path &)> cb) { m_onFileRead = std::move(cb); }

private:
    std::vector<std::shared_ptr<Vpk>> m_packages;
    std::vector<std::filesystem::path> m_diskPaths;
    std::function<void(const std::filesystem::path &)> m_onFileRead;
};

// Normalises a resource reference to the lower-case, forward-slash compiled path.
std::string CompiledResourcePath(std::string path);

// The `Game` search paths of game/csgo/gameinfo.gi, in order, as folder names (`csgo`, ...).
std::vector<std::string> GameInfoSearchPaths(const std::filesystem::path &gameInfo);

// ------------------------------------------------------------------------------------------
// KeyValues3

// Lazy 8-byte owning slot so scalar Kv3 nodes stay 48 bytes (vs 136 B with inline containers)
// while preserving direct member syntax (`v.s`, `v.blob`, `v.arr`, `v.obj`) for callers and tests.
template <class T> class LazyBox {
public:
    LazyBox() noexcept = default;
    LazyBox(const LazyBox &other) : m_ptr(other.m_ptr ? std::make_unique<T>(*other.m_ptr) : nullptr) {}
    LazyBox(LazyBox &&) noexcept = default;
    LazyBox &operator=(const LazyBox &other) {
        if (this != &other) {
            if (other.m_ptr) Mut() = *other.m_ptr;
            else m_ptr.reset();
        }
        return *this;
    }
    LazyBox &operator=(LazyBox &&) noexcept = default;
    LazyBox &operator=(const T &v) { Mut() = v; return *this; }
    LazyBox &operator=(T &&v) { Mut() = std::move(v); return *this; }
    template <class U, std::enable_if_t<std::is_assignable_v<T &, U &&> && !std::is_same_v<std::decay_t<U>, LazyBox> &&
                                        !std::is_same_v<std::decay_t<U>, T>, int> = 0>
    LazyBox &operator=(U &&v) { Mut() = std::forward<U>(v); return *this; }

    static const T &Empty() {
        static const T kEmpty{};
        return kEmpty;
    }
    const T &Ref() const { return m_ptr ? *m_ptr : Empty(); }
    T &Mut() {
        if (!m_ptr) m_ptr = std::make_unique<T>();
        return *m_ptr;
    }
    operator const T &() const { return Ref(); }

    bool empty() const { return !m_ptr || m_ptr->empty(); }
    size_t size() const { return m_ptr ? m_ptr->size() : 0; }
    auto data() const { return m_ptr ? m_ptr->data() : Empty().data(); }
    auto data() { return m_ptr ? m_ptr->data() : nullptr; }
    const char *c_str() const { return Ref().c_str(); }
    auto begin() const { return m_ptr ? m_ptr->data() : nullptr; }
    auto end() const { return m_ptr ? m_ptr->data() + m_ptr->size() : nullptr; }
    auto begin() { return m_ptr ? m_ptr->data() : nullptr; }
    auto end() { return m_ptr ? m_ptr->data() + m_ptr->size() : nullptr; }
    decltype(auto) operator[](size_t i) const { return (*m_ptr)[i]; }
    decltype(auto) operator[](size_t i) { return (*m_ptr)[i]; }
    void reserve(size_t n) { if (n) Mut().reserve(n); }
    void clear() { if (m_ptr) m_ptr->clear(); }
    template <class... Args> decltype(auto) emplace_back(Args &&...args) { return Mut().emplace_back(std::forward<Args>(args)...); }
    template <class U> void push_back(U &&v) { Mut().push_back(std::forward<U>(v)); }
    template <class... Args> void assign(Args &&...args) { Mut().assign(std::forward<Args>(args)...); }

    template <class U> bool operator==(const U &other) const { return Ref() == other; }
    template <class U> bool operator!=(const U &other) const { return Ref() != other; }
    friend bool operator==(const T &a, const LazyBox &b) { return a == b.Ref(); }
    friend bool operator!=(const T &a, const LazyBox &b) { return a != b.Ref(); }

private:
    std::unique_ptr<T> m_ptr;
};

struct Kv3 {
    enum class Type : uint8_t { Null, Bool, Int, UInt, Double, String, Blob, Array, Object };
    // The width the value was stored with, kept for entity property type names (Int16 etc.).
    enum class Width : uint8_t { Default, Int16, Int32, UInt16, UInt32, Float };
    Type type = Type::Null;
    Width width = Width::Default;
    uint8_t flag = 0;
    union {
        bool b;
        int64_t i = 0;
        uint64_t u;
        double d;
    };
    LazyBox<std::string> s;
    LazyBox<std::vector<uint8_t>> blob;
    LazyBox<std::vector<Kv3>> arr;
    LazyBox<std::vector<std::pair<std::string, Kv3>>> obj;

    const Kv3 *Find(const char *key) const;
    const Kv3 &operator[](const char *key) const; // Null value when absent
    bool IsNull() const { return type == Type::Null; }
    double Number(double fallback = 0) const;
    int64_t Integer(int64_t fallback = 0) const;
    const std::string &Str() const;
    size_t Size() const { return type == Type::Array ? arr.size() : type == Type::Object ? obj.size() : 0; }
    const Kv3 &At(size_t index) const;
};

// Decodes a binary KV3 block (legacy VKV3 binary/LZ4, and KV3 versions 1-5 with LZ4/ZSTD).
Kv3 DecodeKv3(const uint8_t *data, size_t size);

// Thread-local ZSTD_DCtx decompressor shared by KV3 and mesh buffer decoding.
size_t ZstdDecompress(const uint8_t *src, size_t srcSize, uint8_t *dst, size_t dstSize);

// ------------------------------------------------------------------------------------------
// Compiled resources (`*_c`)

struct ResourceBlock {
    uint32_t type = 0; // FourCC, e.g. 'DATA'
    uint32_t offset = 0, size = 0;
};

// Non-owning view over compiled resource bytes (avoids copying multi-MiB textures/models).
class ResourceView {
public:
    ResourceView(const uint8_t *data, size_t size);
    const uint8_t *RawData() const { return m_data; }
    size_t RawSize() const { return m_size; }
    const std::vector<ResourceBlock> &Blocks() const { return m_blocks; }
    const ResourceBlock *Block(const char fourcc[4]) const;
    std::vector<const ResourceBlock *> BlocksOfType(const char fourcc[4]) const;
    Kv3 Kv3Block(const char fourcc[4]) const;
    Kv3 Kv3Block(const ResourceBlock &block) const;
    const uint8_t *Data(const ResourceBlock &block) const { return m_data + block.offset; }
    uint32_t DeclaredSize() const { return m_declaredSize; }

private:
    const uint8_t *m_data = nullptr;
    size_t m_size = 0;
    std::vector<ResourceBlock> m_blocks;
    uint32_t m_declaredSize = 0;
};

class Resource {
public:
    explicit Resource(std::vector<uint8_t> bytes);
    const std::vector<uint8_t> &Bytes() const { return m_bytes; }
    const std::vector<ResourceBlock> &Blocks() const { return m_blocks; }
    const ResourceBlock *Block(const char fourcc[4]) const;
    // Every block of that type in file order (meshes may carry several MBUF/VBIB blocks).
    std::vector<const ResourceBlock *> BlocksOfType(const char fourcc[4]) const;
    // The block decoded as KV3. Throws when it is not KV3.
    Kv3 Kv3Block(const char fourcc[4]) const;
    Kv3 Kv3Block(const ResourceBlock &block) const;
    const uint8_t *Data(const ResourceBlock &block) const { return m_bytes.data() + block.offset; }
    // Byte position where the declared resource ends (texture pixel data follows it).
    uint32_t DeclaredSize() const { return m_declaredSize; }

private:
    std::vector<uint8_t> m_bytes;
    std::vector<ResourceBlock> m_blocks;
    uint32_t m_declaredSize = 0;
};

bool IsKv3Magic(const uint8_t *data, size_t size);

// ------------------------------------------------------------------------------------------
// Hashing

// MurmurHash2 as Source 2 uses it for string tokens (lower-cased input, seed 0x31415926).
uint32_t StringToken(std::string_view text);

// Incremental BCrypt SHA-256 hasher (lower-case hex).
class Sha256Hasher {
public:
    Sha256Hasher();
    ~Sha256Hasher();
    Sha256Hasher(const Sha256Hasher &) = delete;
    Sha256Hasher &operator=(const Sha256Hasher &) = delete;
    void Update(const void *data, size_t size);
    std::string FinishHex();

private:
    void *m_alg = nullptr;
    void *m_hash = nullptr;
};

// Lower-case hex SHA-256 of a file or buffer (BCrypt).
std::string Sha256File(const std::filesystem::path &path);
std::string Sha256Bytes(const void *data, size_t size);

} // namespace Filmmaker::MapData
