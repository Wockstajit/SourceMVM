#include "MapCacheCodec.h"
#include "MapDataIo.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <compressapi.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <mutex>
#include <streambuf>
#include <string>
#include <thread>
#include <vector>

namespace Filmmaker::MapData {
namespace {

constexpr DWORD kAlgorithm = COMPRESS_ALGORITHM_XPRESS_HUFF | COMPRESS_RAW;
constexpr uint32_t kStored = 0x80000000u;
constexpr size_t kHeaderSize = 8 + 8 + 4 + 4;

unsigned CodecWorkerCount(size_t jobs) {
    const unsigned hw = std::thread::hardware_concurrency();
    const unsigned maxWorkers = std::clamp(hw ? hw / 2 : 2u, 1u, 6u);
    return unsigned(std::min<size_t>(jobs, maxWorkers));
}

template <typename T> void Put(std::vector<uint8_t> &out, T value) {
    const auto at = out.size();
    out.resize(at + sizeof(T));
    std::memcpy(out.data() + at, &value, sizeof(T));
}

struct Compressor {
    COMPRESSOR_HANDLE handle = nullptr;
    Compressor() {
        if (!CreateCompressor(kAlgorithm, nullptr, &handle)) throw MapDataError("cannot create the cache compressor");
    }
    ~Compressor() { if (handle) CloseCompressor(handle); }
};

struct Decompressor {
    DECOMPRESSOR_HANDLE handle = nullptr;
    Decompressor() { CreateDecompressor(kAlgorithm, nullptr, &handle); }
    ~Decompressor() { if (handle) CloseDecompressor(handle); }
};

// Reads compressed blocks sequentially (feeding an optional single-pass SHA-256 hasher) and
// decodes batches of independent 4 MiB blocks in parallel using persistent worker threads.
class PayloadBuffer : public std::streambuf {
public:
    PayloadBuffer(std::ifstream file, uint64_t rawSize, uint32_t blockSize, std::vector<uint32_t> stored,
                  std::unique_ptr<Sha256Hasher> hasher, std::string expectedDigest)
        : file_(std::move(file)), rawSize_(rawSize), blockSize_(blockSize), stored_(std::move(stored)),
          hasher_(std::move(hasher)), expectedDigest_(std::move(expectedDigest)) {
        const unsigned totalWorkers = stored_.size() >= 2 ? CodecWorkerCount(stored_.size()) : 1u;
        batchCap_ = totalWorkers;
        if (totalWorkers > 1) {
            workers_.reserve(totalWorkers - 1);
            for (unsigned i = 1; i < totalWorkers; ++i)
                workers_.emplace_back([this, slot = size_t(i)] { WorkerLoop(slot); });
        }
    }

    ~PayloadBuffer() override {
        if (!workers_.empty()) {
            {
                std::lock_guard<std::mutex> lock(poolMutex_);
                stop_ = true;
            }
            poolWake_.notify_all();
            for (auto &t : workers_)
                if (t.joinable()) t.join();
        }
    }

    bool Ready() const { return decoder_.handle != nullptr; }

protected:
    int_type underflow() override {
        if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
        if (failed_) return traits_type::eof();
        if (batchPos_ >= batchCount_) {
            if (next_ >= stored_.size()) return traits_type::eof();
            if (!FillBatch()) {
                failed_ = true;
                return traits_type::eof();
            }
        }
        auto &slot = batchRaw_[batchPos_++];
        char *begin = reinterpret_cast<char *>(slot.data());
        setg(begin, begin, begin + slot.size());
        return traits_type::to_int_type(*gptr());
    }

private:
    bool DecodeSlot(size_t idx, DECOMPRESSOR_HANDLE handle) {
        if (batchEntries_[idx] & kStored) return true;
        if (!handle) return false;
        SIZE_T got = 0;
        return Decompress(handle, batchPacked_[idx].data(), batchPacked_[idx].size(),
                          batchRaw_[idx].data(), batchWants_[idx], &got) && got == batchWants_[idx];
    }

    void WorkerLoop(size_t slot) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        Decompressor local;
        uint64_t seenEpoch = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(poolMutex_);
                poolWake_.wait(lock, [&] { return stop_ || batchEpoch_ != seenEpoch; });
                if (stop_) return;
                seenEpoch = batchEpoch_;
            }
            if (slot < activeBatchCount_ && !DecodeSlot(slot, local.handle))
                batchOk_.store(false, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lock(poolMutex_);
            if (--pendingWorkers_ == 0) poolDone_.notify_one();
        }
    }

    bool FillBatch() {
        const size_t remaining = stored_.size() - next_;
        const size_t count = std::min<size_t>(remaining, batchCap_);
        if (batchRaw_.size() < count) batchRaw_.resize(count);
        if (batchPacked_.size() < count) batchPacked_.resize(count);
        batchEntries_.resize(count);
        batchWants_.resize(count);

        // Sequential read + exact-order SHA-256 update on the calling thread.
        for (size_t i = 0; i < count; ++i) {
            const size_t blockIdx = next_ + i;
            const uint64_t done = uint64_t(blockIdx) * blockSize_;
            const size_t want = size_t(std::min<uint64_t>(blockSize_, rawSize_ - done));
            const uint32_t entry = stored_[blockIdx];
            const size_t size = entry & ~kStored;
            batchEntries_[i] = entry;
            batchWants_[i] = want;
            batchRaw_[i].resize(want);
            if (entry & kStored) {
                if (size != want || !file_.read(reinterpret_cast<char *>(batchRaw_[i].data()), std::streamsize(size)))
                    return false;
                if (hasher_) hasher_->Update(batchRaw_[i].data(), size);
            } else {
                batchPacked_[i].resize(size);
                if (!file_.read(reinterpret_cast<char *>(batchPacked_[i].data()), std::streamsize(size))) return false;
                if (hasher_) hasher_->Update(batchPacked_[i].data(), size);
            }
        }
        next_ += count;

        // Verify SHA-256 and exact EOF before releasing the final batch of bytes to the caller.
        if (next_ == stored_.size() && hasher_) {
            char extra = 0;
            if (file_.read(&extra, 1)) return false; // trailing bytes invalidate container
            if (hasher_->FinishHex() != expectedDigest_) return false;
            hasher_.reset();
        }

        // Parallel XPRESS-Huffman decompression across independent blocks via persistent workers.
        if (count == 1 || workers_.empty()) {
            for (size_t i = 0; i < count; ++i)
                if (!DecodeSlot(i, decoder_.handle)) return false;
        } else {
            batchOk_.store(true, std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lock(poolMutex_);
                activeBatchCount_ = count;
                pendingWorkers_ = workers_.size();
                ++batchEpoch_;
            }
            poolWake_.notify_all();
            if (!DecodeSlot(0, decoder_.handle)) batchOk_.store(false, std::memory_order_relaxed);
            {
                std::unique_lock<std::mutex> lock(poolMutex_);
                poolDone_.wait(lock, [&] { return pendingWorkers_ == 0; });
            }
            if (!batchOk_.load(std::memory_order_relaxed)) return false;
        }
        batchCount_ = count;
        batchPos_ = 0;
        return true;
    }

    std::ifstream file_;
    uint64_t rawSize_;
    uint32_t blockSize_;
    std::vector<uint32_t> stored_;
    size_t next_ = 0;
    size_t batchCap_ = 1;
    bool failed_ = false;
    std::unique_ptr<Sha256Hasher> hasher_;
    std::string expectedDigest_;
    std::vector<std::vector<uint8_t>> batchRaw_, batchPacked_;
    std::vector<uint32_t> batchEntries_;
    std::vector<size_t> batchWants_;
    size_t batchCount_ = 0, batchPos_ = 0;
    Decompressor decoder_;
    std::mutex poolMutex_;
    std::condition_variable poolWake_, poolDone_;
    std::vector<std::thread> workers_;
    uint64_t batchEpoch_ = 0;
    size_t activeBatchCount_ = 0;
    size_t pendingWorkers_ = 0;
    bool stop_ = false;
    std::atomic<bool> batchOk_{true};
};

class PayloadStream : public std::istream {
public:
    explicit PayloadStream(std::unique_ptr<PayloadBuffer> buffer) : std::istream(buffer.get()), buffer_(std::move(buffer)) {}

private:
    std::unique_ptr<PayloadBuffer> buffer_;
};

std::unique_ptr<std::istream> OpenCachePayloadImpl(const std::filesystem::path &path, const std::string *expectedDigest,
                                                   uint64_t sizeLimit, std::string &error) {
    if (sizeLimit) {
        std::error_code ec;
        const auto fileSize = std::filesystem::file_size(path, ec);
        if (ec || fileSize > sizeLimit) {
            error = "corrupt or oversized map data payload";
            return nullptr;
        }
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) { error = "cannot open " + path.u8string(); return nullptr; }
    uint8_t headerBytes[kHeaderSize]{};
    if (!file.read(reinterpret_cast<char *>(headerBytes), std::streamsize(kHeaderSize))) {
        error = "not a compressed map data payload";
        return nullptr;
    }
    if (std::memcmp(headerBytes, kCacheCodecMagic, 8) != 0) {
        error = "not a compressed map data payload";
        return nullptr;
    }
    uint64_t rawSize = 0;
    uint32_t blockSize = 0, blocks = 0;
    std::memcpy(&rawSize, headerBytes + 8, 8);
    std::memcpy(&blockSize, headerBytes + 16, 4);
    std::memcpy(&blocks, headerBytes + 20, 4);
    if (blockSize == 0 || blockSize > (64u << 20) || blocks != (rawSize + blockSize - 1) / blockSize) {
        error = "invalid compressed map data payload header";
        return nullptr;
    }
    std::vector<uint32_t> stored(blocks);
    if (blocks && !file.read(reinterpret_cast<char *>(stored.data()), std::streamsize(size_t(blocks) * 4))) {
        error = "truncated compressed map data payload";
        return nullptr;
    }
    for (const uint32_t entry : stored)
        if ((entry & ~kStored) > blockSize) { error = "invalid compressed map data block"; return nullptr; }

    std::unique_ptr<Sha256Hasher> hasher;
    std::string digestCopy;
    if (expectedDigest) {
        hasher = std::make_unique<Sha256Hasher>();
        hasher->Update(headerBytes, kHeaderSize);
        if (blocks) hasher->Update(stored.data(), size_t(blocks) * 4);
        if (blocks == 0) {
            char extra = 0;
            if (file.read(&extra, 1) || hasher->FinishHex() != *expectedDigest) {
                error = "corrupt or interrupted map data payload";
                return nullptr;
            }
            hasher.reset();
        } else {
            digestCopy = *expectedDigest;
        }
    }
    auto buffer = std::make_unique<PayloadBuffer>(std::move(file), rawSize, blockSize, std::move(stored),
                                                  std::move(hasher), std::move(digestCopy));
    if (!buffer->Ready()) { error = "cannot create the cache decompressor"; return nullptr; }
    return std::make_unique<PayloadStream>(std::move(buffer));
}

} // namespace

std::vector<uint8_t> CompressCachePayload(const std::vector<uint8_t> &raw) {
    const uint64_t blocks64 = (raw.size() + kCacheCodecBlockSize - 1) / kCacheCodecBlockSize;
    if (blocks64 > 0xffffffffu) throw MapDataError("cache payload too large");
    const uint32_t blocks = uint32_t(blocks64);
    if (blocks <= 2) {
        Compressor compressor;
        std::vector<uint8_t> out;
        out.reserve(raw.size() / 3 + kHeaderSize + size_t(blocks) * 4);
        out.insert(out.end(), kCacheCodecMagic, kCacheCodecMagic + 8);
        Put<uint64_t>(out, raw.size());
        Put<uint32_t>(out, kCacheCodecBlockSize);
        Put<uint32_t>(out, blocks);
        const size_t table = out.size();
        out.resize(table + size_t(blocks) * 4);
        std::vector<uint8_t> packed(blocks ? std::min<size_t>(kCacheCodecBlockSize, raw.size()) : 0);
        for (uint32_t b = 0; b < blocks; ++b) {
            const size_t at = size_t(b) * kCacheCodecBlockSize;
            const size_t size = std::min<size_t>(kCacheCodecBlockSize, raw.size() - at);
            SIZE_T written = 0;
            uint32_t entry;
            if (Compress(compressor.handle, raw.data() + at, size, packed.data(), size, &written) && written > 0 && written < size) {
                out.insert(out.end(), packed.begin(), packed.begin() + written);
                entry = uint32_t(written);
            } else {
                out.insert(out.end(), raw.begin() + at, raw.begin() + at + size);
                entry = uint32_t(size) | kStored;
            }
            std::memcpy(out.data() + table + size_t(b) * 4, &entry, 4);
        }
        return out;
    }

    // Parallel block compression (COMPRESS_RAW blocks are independent -> 100% deterministic output).
    std::vector<uint32_t> entries(blocks, 0);
    std::vector<std::vector<uint8_t>> chunks(blocks);
    std::atomic<uint32_t> nextBlock{0};
    std::atomic<bool> failed{false};
    const unsigned workers = CodecWorkerCount(blocks);
    auto workerFn = [&](bool backgroundThread) {
        if (backgroundThread) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        COMPRESSOR_HANDLE handle = nullptr;
        if (!CreateCompressor(kAlgorithm, nullptr, &handle)) {
            failed.store(true, std::memory_order_relaxed);
            return;
        }
        std::vector<uint8_t> scratch(kCacheCodecBlockSize);
        while (!failed.load(std::memory_order_relaxed)) {
            const uint32_t b = nextBlock.fetch_add(1, std::memory_order_relaxed);
            if (b >= blocks) break;
            const size_t at = size_t(b) * kCacheCodecBlockSize;
            const size_t size = std::min<size_t>(kCacheCodecBlockSize, raw.size() - at);
            SIZE_T written = 0;
            if (Compress(handle, raw.data() + at, size, scratch.data(), size, &written) && written > 0 && written < size) {
                chunks[b].assign(scratch.begin(), scratch.begin() + written);
                entries[b] = uint32_t(written);
            } else {
                entries[b] = uint32_t(size) | kStored; // emit directly from `raw` on assembly
            }
        }
        CloseCompressor(handle);
    };
    std::vector<std::thread> pool;
    pool.reserve(workers - 1);
    for (unsigned i = 1; i < workers; ++i) pool.emplace_back(workerFn, true);
    workerFn(false);
    for (auto &t : pool) t.join();
    if (failed.load(std::memory_order_relaxed)) throw MapDataError("cannot create the cache compressor");

    size_t totalBytes = kHeaderSize + size_t(blocks) * 4;
    for (uint32_t e : entries) totalBytes += (e & ~kStored);
    std::vector<uint8_t> out;
    out.reserve(totalBytes);
    out.insert(out.end(), kCacheCodecMagic, kCacheCodecMagic + 8);
    Put<uint64_t>(out, raw.size());
    Put<uint32_t>(out, kCacheCodecBlockSize);
    Put<uint32_t>(out, blocks);
    const size_t tableAt = out.size();
    out.resize(tableAt + size_t(blocks) * 4);
    std::memcpy(out.data() + tableAt, entries.data(), size_t(blocks) * 4);
    for (uint32_t b = 0; b < blocks; ++b) {
        if (entries[b] & kStored) {
            const size_t at = size_t(b) * kCacheCodecBlockSize;
            const size_t size = entries[b] & ~kStored;
            out.insert(out.end(), raw.begin() + at, raw.begin() + at + size);
        } else {
            out.insert(out.end(), chunks[b].begin(), chunks[b].end());
            chunks[b].clear();
            chunks[b].shrink_to_fit();
        }
    }
    return out;
}

std::unique_ptr<std::istream> OpenCachePayload(const std::filesystem::path &path, std::string &error) {
    return OpenCachePayloadImpl(path, nullptr, 0, error);
}

std::unique_ptr<std::istream> OpenVerifiedCachePayload(const std::filesystem::path &path, const std::string &expectedDigest,
                                                       uint64_t sizeLimit, std::string &error) {
    return OpenCachePayloadImpl(path, &expectedDigest, sizeLimit, error);
}

} // namespace Filmmaker::MapData
