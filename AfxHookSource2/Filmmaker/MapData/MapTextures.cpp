// Ported from ValveResourceFormat 20.0 (MIT): ResourceTypes/Texture.cs, TextureDecoders/*.
#include "MapTextures.h"

#define BCDEC_IMPLEMENTATION
#include "../../../Deps/release/bcdec/bcdec.h"
#include "../../../Deps/release/lz4/lz4.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Filmmaker::MapData {
namespace {

enum Format : uint8_t {
    DXT1 = 1, DXT5 = 2, I8 = 3, RGBA8888 = 4, BC6H = 19, BC7 = 20, ATI2N = 21, IA88 = 22, ATI1N = 27, BGRA8888 = 28,
};
constexpr uint16_t kCube = 1 << 4, kVolume = 1 << 5;

int BlockSize(uint8_t format) {
    switch (format) {
    case DXT1: case ATI1N: case 23 /*ETC2*/: return 8;
    case DXT5: case BC6H: case BC7: case 24 /*ETC2_EAC*/: case 14: return 16;
    case RGBA8888: case BGRA8888: case 6: case 9: case 11: return 4;
    case 5: case 8: case IA88: return 2;
    case 7: case 10: case 12: return 8;
    case 13: return 12;
    default: return 1; // includes ATI2N, as the reference implementation does
    }
}

bool BlockCompressed(uint8_t f) { return f == DXT1 || f == DXT5 || f == BC6H || f == BC7 || f == 23 || f == 24 || f == ATI1N; }

int MipSize(int size, int level) { return std::max(size >> level, 1); }

struct Header {
    uint16_t flags = 0;
    int width = 0, height = 0, depth = 0, displayWidth = 0, displayHeight = 0;
    uint8_t format = 0, mips = 0;
    bool compressedMips = false;
    std::vector<int32_t> compressedMipSizes;

    int BufferSize(int level) const {
        int w = MipSize(width, level), h = MipSize(height, level);
        int d = (flags & kVolume) ? MipSize(depth, level) : depth;
        if (flags & kCube) d *= 6;
        if (BlockCompressed(format)) {
            if (w % 4) w += 4 - w % 4;
            if (h % 4) h += 4 - h % 4;
            if (d < 4 && d > 1) d = 4;
            return ((w * h) >> 4) * d * BlockSize(format);
        }
        return w * h * d * BlockSize(format);
    }
    int ActualWidth() const { return displayWidth > 0 && (displayWidth != 1 || width == 4) ? displayWidth : width; }
    int ActualHeight() const { return displayHeight > 0 && (displayHeight != 1 || height == 4) ? displayHeight : height; }
};

template <class T> T Read(const std::vector<uint8_t> &b, size_t at) {
    if (at > b.size() || sizeof(T) > b.size() - at) throw MapDataError("truncated texture");
    T v;
    std::memcpy(&v, b.data() + at, sizeof(T));
    return v;
}

Header ParseHeader(const std::vector<uint8_t> &b, size_t at) {
    Header h;
    if (Read<uint16_t>(b, at) != 1) throw MapDataError("unknown texture version");
    h.flags = Read<uint16_t>(b, at + 2);
    h.width = Read<uint16_t>(b, at + 20);
    h.height = Read<uint16_t>(b, at + 22);
    h.depth = Read<uint16_t>(b, at + 24);
    h.format = Read<uint8_t>(b, at + 26);
    h.mips = Read<uint8_t>(b, at + 27);
    const size_t extraField = at + 32;
    const uint32_t extraOffset = Read<uint32_t>(b, extraField), extraCount = Read<uint32_t>(b, extraField + 4);
    size_t entry = extraField + extraOffset;
    for (uint32_t k = 0; k < extraCount && k < 64; ++k, entry += 12) {
        const uint32_t type = Read<uint32_t>(b, entry);
        const size_t data = entry + 4 + Read<uint32_t>(b, entry + 4);
        if (type == 3) { // METADATA
            const int w = Read<uint16_t>(b, data + 2), hh = Read<uint16_t>(b, data + 4);
            if (w > 0 && hh > 0 && h.width >= w && h.height >= hh) {
                h.displayWidth = w;
                h.displayHeight = hh;
            }
        } else if (type == 4) { // COMPRESSED_MIP_SIZE
            const uint32_t flag = Read<uint32_t>(b, data);
            const size_t mipsField = data + 4;
            const uint32_t count = Read<uint32_t>(b, data + 8);
            if (flag > 1 || count > 32) throw MapDataError("invalid compressed mip table");
            h.compressedMips = flag == 1;
            for (uint32_t m = 0; m < count; ++m) h.compressedMipSizes.push_back(Read<int32_t>(b, mipsField + Read<uint32_t>(b, mipsField) + m * 4));
        }
    }
    return h;
}

// Decodes one 4x4 block into 64 RGBA bytes.
void DecodeBcBlock(uint8_t format, const uint8_t *src, uint8_t block[4 * 4 * 4]) {
    std::memset(block, 0, 4 * 4 * 4);
    switch (format) {
    case DXT1:
        bcdec_bc1(src, block, 16);
        for (int p = 0; p < 16; ++p) block[p * 4 + 3] = 255;
        break;
    case DXT5: bcdec_bc3(src, block, 16); break;
    case BC7: bcdec_bc7(src, block, 16); break;
    case ATI1N: {
        uint8_t r[16];
        bcdec_bc4(src, r, 4);
        for (int p = 0; p < 16; ++p) { block[p * 4] = r[p]; block[p * 4 + 3] = 255; }
        break;
    }
    default: {
        uint8_t rg[32];
        bcdec_bc5(src, rg, 8);
        for (int p = 0; p < 16; ++p) { block[p * 4] = rg[p * 2]; block[p * 4 + 1] = rg[p * 2 + 1]; block[p * 4 + 3] = 255; }
        break;
    }
    }
}

// Locates or LZ4-decompresses mip 0; returns pointer + size (zero-copy when uncompressed).
const uint8_t *LoadMip0(const std::vector<uint8_t> &bytes, const ResourceBlock &data, const Header &h,
                        std::vector<uint8_t> &scratch, size_t &mipSize) {
    size_t at = size_t(data.offset) + data.size;
    for (int level = h.mips - 1; level > 0; --level) {
        int size = h.BufferSize(level);
        if (!h.compressedMipSizes.empty() && size_t(level) < h.compressedMipSizes.size()) size = std::min(size, h.compressedMipSizes[size_t(level)]);
        at += size_t(size);
    }
    const int size = h.BufferSize(0);
    const int stored = h.compressedMips && !h.compressedMipSizes.empty() ? h.compressedMipSizes[0] : size;
    if (size < 0 || at > bytes.size() || size_t(std::min(stored, size)) > bytes.size() - at)
        throw MapDataError("truncated texture data");
    mipSize = size_t(size);
    if (stored >= size) return bytes.data() + at;
    scratch.resize(size_t(size));
    const int written = LZ4_decompress_safe(reinterpret_cast<const char *>(bytes.data() + at),
                                            reinterpret_cast<char *>(scratch.data()), stored, size);
    if (written != size) throw MapDataError("texture LZ4 decompression failed");
    return scratch.data();
}

const std::array<double, 256> &SrgbToLinearLut() {
    static const std::array<double, 256> table = [] {
        std::array<double, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const double c = i / 255.0;
            t[size_t(i)] = c <= .04045 ? c / 12.92 : std::pow((c + .055) / 1.055, 2.4);
        }
        return t;
    }();
    return table;
}

} // namespace

TextureSize ReadTextureSize(const std::vector<uint8_t> &bytes) {
    const ResourceView resource(bytes.data(), bytes.size());
    const ResourceBlock *data = resource.Block("DATA");
    if (!data) throw MapDataError("texture has no DATA block");
    const Header h = ParseHeader(bytes, data->offset);
    return {h.width, h.height, h.depth};
}

Image DecodeTexture(const std::vector<uint8_t> &bytes) {
    const ResourceView resource(bytes.data(), bytes.size());
    const ResourceBlock *data = resource.Block("DATA");
    if (!data) throw MapDataError("texture has no DATA block");
    const Header h = ParseHeader(bytes, data->offset);
    if (h.width <= 0 || h.height <= 0 || h.width > 16384 || h.height > 16384 || h.mips == 0) throw MapDataError("invalid texture size");

    Image image;
    image.width = h.ActualWidth();
    image.height = h.ActualHeight();
    image.rgba.assign(size_t(image.width) * image.height * 4, 0);

    std::vector<uint8_t> scratch;
    size_t mipSize = 0;
    const uint8_t *mip = LoadMip0(bytes, *data, h, scratch, mipSize);

    const int w = image.width, hgt = image.height, bw = h.width, bh = h.height;
    uint8_t *out = image.rgba.data();
    const size_t pixels = size_t(w) * hgt;
    switch (h.format) {
    case DXT1: case DXT5: case BC7: case ATI1N: case ATI2N: {
        const int blockBytes = h.format == DXT1 || h.format == ATI1N ? 8 : 16;
        const int bx = (bw + 3) / 4, by = (bh + 3) / 4;
        if (size_t(bx) * by * blockBytes > mipSize) throw MapDataError("truncated texture blocks");
        uint8_t block[4 * 4 * 4];
        for (int y = 0; y < by; ++y)
            for (int x = 0; x < bx; ++x) {
                const uint8_t *src = mip + (size_t(y) * bx + x) * blockBytes;
                DecodeBcBlock(h.format, src, block);
                for (int py = 0; py < 4; ++py)
                    for (int px = 0; px < 4; ++px) {
                        const int ox = x * 4 + px, oy = y * 4 + py;
                        if (ox >= w || oy >= hgt || ox >= bw || oy >= bh) continue;
                        std::memcpy(out + (size_t(oy) * w + ox) * 4, block + (py * 4 + px) * 4, 4);
                    }
            }
        break;
    }
    case RGBA8888: case BGRA8888:
        if (mipSize < pixels * 4) throw MapDataError("truncated texture pixels");
        if (h.format == RGBA8888) {
            std::memcpy(out, mip, pixels * 4);
        } else {
            for (size_t p = 0; p < pixels; ++p) {
                const uint8_t *s = mip + p * 4;
                uint8_t *d = out + p * 4;
                d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
            }
        }
        break;
    case I8: case IA88: {
        const size_t stride = h.format == I8 ? 1 : 2;
        if (mipSize < pixels * stride) throw MapDataError("truncated texture pixels");
        for (size_t p = 0; p < pixels; ++p) {
            const uint8_t i = mip[p * stride];
            out[p * 4] = out[p * 4 + 1] = out[p * 4 + 2] = i;
            out[p * 4 + 3] = h.format == I8 ? 255 : mip[p * stride + 1];
        }
        break;
    }
    default:
        throw MapDataError("unsupported texture format " + std::to_string(h.format));
    }
    return image;
}

std::array<double, 3> ComputeTextureAverageColor(const std::vector<uint8_t> &bytes) {
    const ResourceView resource(bytes.data(), bytes.size());
    const ResourceBlock *data = resource.Block("DATA");
    if (!data) throw MapDataError("texture has no DATA block");
    const Header h = ParseHeader(bytes, data->offset);
    if (h.width <= 0 || h.height <= 0 || h.width > 16384 || h.height > 16384 || h.mips == 0) throw MapDataError("invalid texture size");

    std::vector<uint8_t> scratch;
    size_t mipSize = 0;
    const uint8_t *mip = LoadMip0(bytes, *data, h, scratch, mipSize);

    const int w = h.ActualWidth(), hgt = h.ActualHeight(), bw = h.width, bh = h.height;
    const int stepX = std::max(1, w / 256), stepY = std::max(1, hgt / 256);
    const auto &table = SrgbToLinearLut();
    double r = 0, g = 0, b = 0, alphaSum = 0;
    const auto accum = [&](uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
        const double a = ca / 255.0;
        r += table[cr] * a;
        g += table[cg] * a;
        b += table[cb] * a;
        alphaSum += a;
    };

    switch (h.format) {
    case DXT1: case DXT5: case BC7: case ATI1N: case ATI2N: {
        const int blockBytes = h.format == DXT1 || h.format == ATI1N ? 8 : 16;
        const int bx = (bw + 3) / 4, by = (bh + 3) / 4;
        if (size_t(bx) * by * blockBytes > mipSize) throw MapDataError("truncated texture blocks");
        uint8_t block[4 * 4 * 4];
        int lastBx = -1, lastBy = -1;
        // Walk sampled (y, x) in the exact same order as AverageColor(DecodeTexture(...)),
        // decoding each touched 4x4 block lazily (4x-16x fewer BC7 decodes on 2K-4K textures,
        // 0 bytes of full-res RGBA allocation, bit-exact accumulation order).
        for (int y = 0; y < hgt; y += stepY) {
            const int curBy = y >> 2, py = y & 3;
            for (int x = 0; x < w; x += stepX) {
                if (x >= bw || y >= bh) continue; // zero-initialized pixel -> alpha 0 contributes nothing
                const int curBx = x >> 2, px = x & 3;
                if (curBx != lastBx || curBy != lastBy) {
                    DecodeBcBlock(h.format, mip + (size_t(curBy) * bx + curBx) * blockBytes, block);
                    lastBx = curBx;
                    lastBy = curBy;
                }
                const uint8_t *p = block + (py * 4 + px) * 4;
                accum(p[0], p[1], p[2], p[3]);
            }
        }
        break;
    }
    case RGBA8888: case BGRA8888: {
        const size_t pixels = size_t(w) * hgt;
        if (mipSize < pixels * 4) throw MapDataError("truncated texture pixels");
        for (int y = 0; y < hgt; y += stepY)
            for (int x = 0; x < w; x += stepX) {
                const uint8_t *p = mip + (size_t(y) * w + x) * 4;
                if (h.format == RGBA8888) accum(p[0], p[1], p[2], p[3]);
                else accum(p[2], p[1], p[0], p[3]);
            }
        break;
    }
    case I8: case IA88: {
        const size_t stride = h.format == I8 ? 1 : 2;
        const size_t pixels = size_t(w) * hgt;
        if (mipSize < pixels * stride) throw MapDataError("truncated texture pixels");
        for (int y = 0; y < hgt; y += stepY)
            for (int x = 0; x < w; x += stepX) {
                const size_t idx = (size_t(y) * w + x) * stride;
                const uint8_t i = mip[idx];
                accum(i, i, i, h.format == I8 ? 255 : mip[idx + 1]);
            }
        break;
    }
    default:
        throw MapDataError("unsupported texture format " + std::to_string(h.format));
    }
    return alphaSum > 0 ? std::array<double, 3>{r / alphaSum, g / alphaSum, b / alphaSum} : std::array<double, 3>{.5, .5, .5};
}

int TextureMips::RowPitch(int level) const {
    const int w = MipSize(width, level);
    switch (format) {
    case Format::BC1: case Format::BC4: return std::max(1, (w + 3) / 4) * 8;
    case Format::BC3: case Format::BC5: case Format::BC7: return std::max(1, (w + 3) / 4) * 16;
    default: return w * 4;
    }
}

TextureMips ReadTextureMips(const std::vector<uint8_t> &bytes) {
    const ResourceView resource(bytes.data(), bytes.size());
    const ResourceBlock *data = resource.Block("DATA");
    if (!data) throw MapDataError("texture has no DATA block");
    const Header h = ParseHeader(bytes, data->offset);
    if (h.width <= 0 || h.height <= 0 || h.width > 16384 || h.height > 16384 || h.mips == 0) throw MapDataError("invalid texture size");
    if ((h.flags & (kCube | kVolume)) || h.depth > 1) throw MapDataError("not a plain 2D texture");
    TextureMips out;
    switch (h.format) {
    case DXT1: out.format = TextureMips::Format::BC1; break;
    case DXT5: out.format = TextureMips::Format::BC3; break;
    case ATI1N: out.format = TextureMips::Format::BC4; break;
    case BC7: out.format = TextureMips::Format::BC7; break;
    case RGBA8888: out.format = TextureMips::Format::RGBA8; break;
    case BGRA8888: out.format = TextureMips::Format::BGRA8; break;
    default: throw MapDataError("unsupported texture format " + std::to_string(h.format));
    }
    out.width = h.width;
    out.height = h.height;
    out.mips.resize(h.mips);
    // Stored smallest first after the resource blocks; each mip is LZ4 compressed when its stored
    // size is under its full size.
    size_t at = size_t(data->offset) + data->size;
    for (int level = h.mips - 1; level >= 0; --level) {
        const int size = h.BufferSize(level);
        int stored = size;
        if (!h.compressedMipSizes.empty() && size_t(level) < h.compressedMipSizes.size()) stored = std::min(size, h.compressedMipSizes[size_t(level)]);
        if (at > bytes.size() || size_t(stored) > bytes.size() - at) throw MapDataError("truncated texture data");
        auto &mip = out.mips[size_t(level)];
        mip.resize(size_t(size));
        if (stored >= size) {
            std::memcpy(mip.data(), bytes.data() + at, size_t(size));
        } else if (LZ4_decompress_safe(reinterpret_cast<const char *>(bytes.data() + at), reinterpret_cast<char *>(mip.data()), stored, size) != size) {
            throw MapDataError("texture LZ4 decompression failed");
        }
        at += size_t(stored);
    }
    return out;
}

TextureMips ReadTextureMipsCapped(const std::vector<uint8_t> &bytes, int maxDimension) {
    const ResourceView resource(bytes.data(), bytes.size());
    const ResourceBlock *data = resource.Block("DATA");
    if (!data) throw MapDataError("texture has no DATA block");
    const Header h = ParseHeader(bytes, data->offset);
    if (h.width <= 0 || h.height <= 0 || h.width > 16384 || h.height > 16384 || h.mips == 0)
        throw MapDataError("invalid texture size");
    if ((h.flags & (kCube | kVolume)) || h.depth > 1)
        throw MapDataError("not a plain 2D texture");

    TextureMips out;
    bool expandGray = false;
    switch (h.format) {
    case DXT1: out.format = TextureMips::Format::BC1; break;
    case DXT5: out.format = TextureMips::Format::BC3; break;
    case ATI1N: out.format = TextureMips::Format::BC4; break;
    case ATI2N: out.format = TextureMips::Format::BC5; break;
    case BC7: out.format = TextureMips::Format::BC7; break;
    case RGBA8888: out.format = TextureMips::Format::RGBA8; break;
    case BGRA8888: out.format = TextureMips::Format::BGRA8; break;
    case I8: case IA88: out.format = TextureMips::Format::RGBA8; expandGray = true; break;
    default: throw MapDataError("unsupported texture format " + std::to_string(h.format));
    }

    int firstLevel = 0;
    if (maxDimension > 0) {
        while (firstLevel + 1 < h.mips &&
               std::max(MipSize(h.width, firstLevel), MipSize(h.height, firstLevel)) > maxDimension) {
            ++firstLevel;
        }
    }

    // For ATI2N (BC5), mips smaller than 4x4 can be stored unpadded in legacy VRF size calculations
    // while DX12 requires 16-byte 4x4 blocks; truncate BC5 tail at the last mip >= 4x4 when possible.
    int lastLevel = h.mips - 1;
    if (h.format == ATI2N) {
        int lastValid = firstLevel;
        for (int l = firstLevel; l < h.mips; ++l) {
            if (MipSize(h.width, l) >= 4 && MipSize(h.height, l) >= 4) lastValid = l;
        }
        lastLevel = lastValid;
    }

    out.width = MipSize(h.width, firstLevel);
    out.height = MipSize(h.height, firstLevel);
    const int keepCount = lastLevel - firstLevel + 1;
    out.mips.resize(size_t(keepCount));

    // Stored smallest first after the resource blocks; stop reading as soon as we reach firstLevel.
    size_t at = size_t(data->offset) + data->size;
    std::vector<uint8_t> rawScratch;
    for (int level = h.mips - 1; level >= firstLevel; --level) {
        int size = h.BufferSize(level);
        if (h.format == ATI2N) {
            const int mw = MipSize(h.width, level), mh = MipSize(h.height, level);
            const int blockBytes = ((std::max(mw, 4) + 3) / 4) * ((std::max(mh, 4) + 3) / 4) * 16;
            if (mw >= 4 && mh >= 4) size = blockBytes;
        }
        int stored = size;
        if (!h.compressedMipSizes.empty() && size_t(level) < h.compressedMipSizes.size())
            stored = std::min(size, h.compressedMipSizes[size_t(level)]);
        if (at > bytes.size() || size_t(stored) > bytes.size() - at)
            throw MapDataError("truncated texture data");

        if (level <= lastLevel) {
            const size_t dstIdx = size_t(level - firstLevel);
            if (!expandGray) {
                auto &mip = out.mips[dstIdx];
                mip.resize(size_t(size));
                if (stored >= size) {
                    std::memcpy(mip.data(), bytes.data() + at, size_t(size));
                } else if (LZ4_decompress_safe(reinterpret_cast<const char *>(bytes.data() + at),
                                               reinterpret_cast<char *>(mip.data()), stored, size) != size) {
                    throw MapDataError("texture LZ4 decompression failed");
                }
            } else {
                const uint8_t *srcPtr = bytes.data() + at;
                if (stored < size) {
                    rawScratch.resize(size_t(size));
                    if (LZ4_decompress_safe(reinterpret_cast<const char *>(srcPtr),
                                            reinterpret_cast<char *>(rawScratch.data()), stored, size) != size) {
                        throw MapDataError("texture LZ4 decompression failed");
                    }
                    srcPtr = rawScratch.data();
                }
                const int mw = MipSize(h.width, level), mh = MipSize(h.height, level);
                const size_t pixels = size_t(mw) * mh;
                const size_t stride = h.format == I8 ? 1 : 2;
                if (size_t(size) < pixels * stride) throw MapDataError("truncated gray mip");
                auto &mip = out.mips[dstIdx];
                mip.resize(pixels * 4);
                for (size_t p = 0; p < pixels; ++p) {
                    const uint8_t g = srcPtr[p * stride];
                    mip[p * 4 + 0] = g;
                    mip[p * 4 + 1] = g;
                    mip[p * 4 + 2] = g;
                    mip[p * 4 + 3] = h.format == I8 ? 255 : srcPtr[p * stride + 1];
                }
            }
        }
        at += size_t(stored);
    }
    return out;
}

bool ReadVolumeTexture3D(const std::vector<uint8_t> &bytes, VolumeTexture3D &out) {
    out = VolumeTexture3D{};
    try {
        const ResourceView resource(bytes.data(), bytes.size());
        const ResourceBlock *data = resource.Block("DATA");
        if (!data) return false;
        const Header h = ParseHeader(bytes, data->offset);
        if ((h.flags & kCube) || !(h.flags & kVolume) || h.width <= 0 || h.height <= 0 || h.depth <= 0 ||
            h.width > 256 || h.height > 256 || h.depth > 256 || h.mips == 0)
            return false;
        std::vector<uint8_t> scratch;
        size_t mipSize = 0;
        const uint8_t *mip = LoadMip0(bytes, *data, h, scratch, mipSize);
        const int w = h.width, hgt = h.height, d = h.depth;
        out.width = w;
        out.height = hgt;
        out.depth = d;
        out.rgba.assign(size_t(w) * hgt * d * 4, 0);
        const size_t slicePixels = size_t(w) * hgt;
        switch (h.format) {
        case RGBA8888: case BGRA8888:
            if (mipSize < slicePixels * d * 4) return false;
            if (h.format == RGBA8888) {
                std::memcpy(out.rgba.data(), mip, slicePixels * d * 4);
            } else {
                for (size_t p = 0; p < slicePixels * d; ++p) {
                    const uint8_t *s = mip + p * 4;
                    uint8_t *dst = out.rgba.data() + p * 4;
                    dst[0] = s[2]; dst[1] = s[1]; dst[2] = s[0]; dst[3] = s[3];
                }
            }
            return true;
        case I8: case IA88: {
            const size_t stride = h.format == I8 ? 1 : 2;
            if (mipSize < slicePixels * d * stride) return false;
            for (size_t p = 0; p < slicePixels * d; ++p) {
                const uint8_t v = mip[p * stride];
                uint8_t *dst = out.rgba.data() + p * 4;
                dst[0] = dst[1] = dst[2] = v;
                dst[3] = h.format == I8 ? 255 : mip[p * stride + 1];
            }
            return true;
        }
        case DXT1: case DXT5: case BC7: case ATI1N: case ATI2N: {
            const int blockBytes = (h.format == DXT1 || h.format == ATI1N) ? 8 : 16;
            const int bx = (w + 3) / 4, by = (hgt + 3) / 4;
            const size_t sliceBytes = size_t(bx) * by * blockBytes;
            if (sliceBytes * d > mipSize) return false;
            uint8_t block[4 * 4 * 4];
            for (int z = 0; z < d; ++z) {
                const uint8_t *sliceSrc = mip + sliceBytes * z;
                uint8_t *sliceDst = out.rgba.data() + slicePixels * z * 4;
                for (int y = 0; y < by; ++y)
                    for (int x = 0; x < bx; ++x) {
                        DecodeBcBlock(h.format, sliceSrc + (size_t(y) * bx + x) * blockBytes, block);
                        for (int py = 0; py < 4; ++py)
                            for (int px = 0; px < 4; ++px) {
                                const int ox = x * 4 + px, oy = y * 4 + py;
                                if (ox >= w || oy >= hgt) continue;
                                std::memcpy(sliceDst + (size_t(oy) * w + ox) * 4, block + (py * 4 + px) * 4, 4);
                            }
                    }
            }
            return true;
        }
        default:
            return false;
        }
    } catch (...) {
        out = VolumeTexture3D{};
        return false;
    }
}

GameSurfaceTextures ReadGameSurfaceTextures(const std::filesystem::path &root) {
    static const char *const kSnowMaterial = "materials/cbble/snow/snow_mix_2.vmat_c";
    static const char *const kDroplets = "materials/dev/water_droplets.vtex_c";
    GameSurfaceTextures out;
    try {
        namespace fs = std::filesystem;
        if (root.empty()) {
            out.status = "Counter-Strike 2 not found";
            return out;
        }
        PackageSet packages;
        const fs::path game = root / "game";
        for (const std::string &folder : GameInfoSearchPaths(game / "csgo" / "gameinfo.gi")) {
            const fs::path dir = game / fs::u8path(folder) / "pak01_dir.vpk";
            std::error_code ec;
            if (fs::is_regular_file(dir, ec)) packages.Add(std::make_shared<Vpk>(dir));
        }
        std::vector<uint8_t> bytes;
        std::string snowStatus = "snow: material missing";
        if (packages.Read(kSnowMaterial, bytes)) {
            const Kv3 data = ResourceView(bytes.data(), bytes.size()).Kv3Block("DATA");
            std::string color, normal, height;
            for (const Kv3 &p : data["m_textureParams"].arr) {
                const std::string &value = p["m_pValue"].Str();
                if (value.find("_color") != std::string::npos) color = value;
                else if (value.find("_normal") != std::string::npos) normal = value;
                else if (value.find("_height") != std::string::npos) height = value;
            }
            const auto read = [&](const std::string &path, TextureMips &mips) {
                std::vector<uint8_t> texture;
                if (path.empty() || !packages.Read(path, texture)) return false;
                mips = ReadTextureMips(texture);
                return true;
            };
            if (read(color, out.snowColor) && read(normal, out.snowNormal) && read(height, out.snowHeight)) {
                out.snow = true;
                snowStatus = "snow: " + color.substr(color.find_last_of('/') + 1) + " " + std::to_string(out.snowColor.width) + "x" +
                             std::to_string(out.snowColor.height) + " mips=" + std::to_string(out.snowColor.mips.size());
            } else {
                snowStatus = "snow: textures missing (color='" + color + "' normal='" + normal + "' height='" + height + "')";
            }
        }
        std::string dropStatus = "droplets: missing";
        bytes.clear();
        if (packages.Read(kDroplets, bytes)) {
            out.droplets = ReadTextureMips(bytes);
            out.drops = true;
            dropStatus = "droplets: " + std::to_string(out.droplets.width) + "x" + std::to_string(out.droplets.height);
        }
        out.status = snowStatus + "; " + dropStatus;
    } catch (const std::exception &e) {
        out.snow = out.drops = false;
        out.status = std::string("failed: ") + e.what();
    }
    return out;
}

std::filesystem::path EconPackagePath(const std::filesystem::path &cs2Root) {
    return cs2Root.empty() ? std::filesystem::path() : cs2Root / "game" / "csgo" / "pak01_dir.vpk";
}

bool ReadEconImage(const Vpk &pak, const std::string &img, bool square, int maxW, Image &out) {
    out = Image();
    if (img.empty()) return false;
    std::vector<uint8_t> bytes;
    const std::string base = "panorama/images/" + img;
    if (!(square && pak.Read(base + "_square_png.vtex_c", bytes)) && !pak.Read(base + "_png.vtex_c", bytes)) return false;
    Image full;
    try {
        full = DecodeTexture(bytes);
    } catch (...) {
        return false;
    }
    if (full.width <= 0 || full.height <= 0) return false;
    if (maxW <= 0 || full.width <= maxW) {
        out = std::move(full);
        return true;
    }
    // Area average: each output pixel is the mean of the source pixels it covers (whole and partial),
    // with colour weighted by alpha so the transparent edge of a cut-out does not darken it.
    const int w = maxW, h = std::max(1, (int)std::lround((double)full.height * maxW / full.width));
    out.width = w;
    out.height = h;
    out.rgba.assign((size_t)w * h * 4, 0);
    const double sx = (double)full.width / w, sy = (double)full.height / h;
    for (int y = 0; y < h; ++y) {
        const double y0 = y * sy, y1 = y0 + sy;
        for (int x = 0; x < w; ++x) {
            const double x0 = x * sx, x1 = x0 + sx;
            double acc[4] = {}, area = 0.0;
            for (int py = (int)y0; py < (int)std::ceil(y1) && py < full.height; ++py) {
                const double wy = std::min(y1, py + 1.0) - std::max(y0, (double)py);
                for (int px = (int)x0; px < (int)std::ceil(x1) && px < full.width; ++px) {
                    const double wgt = wy * (std::min(x1, px + 1.0) - std::max(x0, (double)px));
                    const uint8_t *p = &full.rgba[((size_t)py * full.width + px) * 4];
                    const double a = p[3] / 255.0;
                    acc[0] += p[0] * a * wgt;
                    acc[1] += p[1] * a * wgt;
                    acc[2] += p[2] * a * wgt;
                    acc[3] += a * wgt;
                    area += wgt;
                }
            }
            uint8_t *q = &out.rgba[((size_t)y * w + x) * 4];
            if (acc[3] > 1e-6) {
                q[0] = (uint8_t)std::clamp(acc[0] / acc[3], 0.0, 255.0);
                q[1] = (uint8_t)std::clamp(acc[1] / acc[3], 0.0, 255.0);
                q[2] = (uint8_t)std::clamp(acc[2] / acc[3], 0.0, 255.0);
            }
            q[3] = (uint8_t)std::clamp(area > 0.0 ? acc[3] / area * 255.0 : 0.0, 0.0, 255.0);
        }
    }
    return true;
}

namespace {

// The first "<...>.vtex" path in a compiled material that names a sky texture (the external
// reference list holds them as plain text), preferring one with "sky" in it.
std::string SkyTexturePath(const std::vector<uint8_t> &vmat) {
    std::string best;
    const char *b = reinterpret_cast<const char *>(vmat.data());
    const size_t n = vmat.size();
    for (size_t i = 0; i + 5 <= n; ++i) {
        if (std::memcmp(b + i, ".vtex", 5) != 0 || (i + 5 < n && b[i + 5] != 0 && b[i + 5] != '"')) continue;
        size_t s = i;
        while (s > 0 && b[s - 1] >= 0x20 && b[s - 1] < 0x7f && b[s - 1] != '"' && b[s - 1] != ':') --s;
        std::string path(b + s, i + 5 - s);
        if (path.find("materials/") != 0) continue;
        if (path.find("sky") != std::string::npos) return path;
        if (best.empty()) best = path;
    }
    return best;
}

float LinearToSrgb(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

} // namespace

bool ReadSkyThumbnail(const std::function<bool(const std::string &, std::vector<uint8_t> &)> &read, const std::string &material, int width,
    Image &out) {
    out = Image();
    if (material.empty() || width < 8) return false;
    std::vector<uint8_t> bytes;
    std::string vmat = material;
    if (vmat.size() < 2 || vmat.compare(vmat.size() - 2, 2, "_c") != 0) vmat += "_c";
    if (!read(vmat, bytes)) return false;
    const std::string tex = SkyTexturePath(bytes);
    if (tex.empty() || !read(tex + "_c", bytes)) return false;
    try {
        const ResourceView resource(bytes.data(), bytes.size());
        const ResourceBlock *data = resource.Block("DATA");
        if (!data) return false;
        const Header h = ParseHeader(bytes, data->offset);
        const bool cube = (h.flags & kCube) != 0;
        if (h.width <= 0 || h.height <= 0 || h.mips == 0) return false;
        if (h.format != BC6H && h.format != BC7 && h.format != DXT1 && h.format != DXT5 && h.format != RGBA8888 && h.format != BGRA8888)
            return false;
        // The smallest mip with faces at least 64 px (or the top one): plenty for a thumbnail.
        int level = 0;
        while (level + 1 < h.mips && MipSize(h.width, level + 1) >= 64) ++level;
        size_t at = size_t(data->offset) + data->size;
        auto stored = [&](int l) {
            int size = h.BufferSize(l);
            if (h.compressedMips && size_t(l) < h.compressedMipSizes.size()) size = std::min(size, h.compressedMipSizes[size_t(l)]);
            return size;
        };
        for (int l = h.mips - 1; l > level; --l) at += size_t(stored(l));
        const int size = h.BufferSize(level), packed = stored(level);
        if (at > bytes.size() || size_t(packed) > bytes.size() - at) return false;
        std::vector<uint8_t> mipScratch;
        const uint8_t *mipPtr = nullptr;
        if (packed >= size) {
            mipPtr = bytes.data() + at;
        } else {
            mipScratch.resize(static_cast<size_t>(size));
            if (LZ4_decompress_safe(reinterpret_cast<const char *>(bytes.data() + at),
                                    reinterpret_cast<char *>(mipScratch.data()), packed, size) != size)
                return false;
            mipPtr = mipScratch.data();
        }

        // Every face (one for a plain 2D sky) to linear RGB floats.
        const int fw = MipSize(h.width, level), fh = MipSize(h.height, level), faces = cube ? 6 : 1;
        const bool blocks = BlockCompressed(h.format);
        const int bx = (fw + 3) / 4, by = (fh + 3) / 4, blockBytes = BlockSize(h.format);
        const size_t faceBytes = blocks ? size_t(bx) * by * blockBytes : size_t(fw) * fh * 4;
        if (faceBytes * faces > size_t(size)) return false;
        const auto &lut = SrgbToLinearLut();
        std::vector<float> px(size_t(fw) * fh * 3 * faces, 0.0f);
        for (int f = 0; f < faces; ++f) {
            const uint8_t *face = mipPtr + faceBytes * f;
            float *dst = px.data() + size_t(fw) * fh * 3 * f;
            if (!blocks) {
                for (int p = 0; p < fw * fh; ++p) {
                    const uint8_t *s = face + p * 4;
                    const bool bgra = h.format == BGRA8888;
                    for (int ch = 0; ch < 3; ++ch)
                        dst[p * 3 + ch] = float(lut[s[bgra ? 2 - ch : ch]]);
                }
                continue;
            }
            for (int y = 0; y < by; ++y)
                for (int x = 0; x < bx; ++x) {
                    const uint8_t *src = face + (size_t(y) * bx + x) * blockBytes;
                    float blockF[16 * 3];
                    if (h.format == BC6H) bcdec_bc6h_float(src, blockF, 4 * 3, 0);
                    else {
                        uint8_t block[16 * 4] = {};
                        if (h.format == DXT1) bcdec_bc1(src, block, 16);
                        else if (h.format == DXT5) bcdec_bc3(src, block, 16);
                        else bcdec_bc7(src, block, 16);
                        for (int p = 0; p < 16; ++p)
                            for (int ch = 0; ch < 3; ++ch)
                                blockF[p * 3 + ch] = float(lut[block[p * 4 + ch]]);
                    }
                    for (int py = 0; py < 4; ++py)
                        for (int pxx = 0; pxx < 4; ++pxx) {
                            const int ox = x * 4 + pxx, oy = y * 4 + py;
                            if (ox >= fw || oy >= fh) continue;
                            std::memcpy(dst + (size_t(oy) * fw + ox) * 3, blockF + (py * 4 + pxx) * 3, sizeof(float) * 3);
                        }
                }
        }

        // The view a thumbnail wants: the horizon band of the panorama, all the way round, from a bit under
        // the horizon to high up the sky (a cube sky is sampled by direction; a 2D sky is taken as it is).
        const int w = width, hgt = std::max(4, width / 2);
        std::vector<float> lin(size_t(w) * hgt * 3, 0.0f);
        for (int y = 0; y < hgt; ++y) {
            const float lat = (75.0f - 90.0f * (y + 0.5f) / hgt) * 3.14159265f / 180.0f; // +75 deg .. -15 deg
            for (int x = 0; x < w; ++x) {
                float *o = &lin[(size_t(y) * w + x) * 3];
                if (!cube) {
                    const int sx = std::clamp(int((x + 0.5f) / w * fw), 0, fw - 1);
                    const int sy = std::clamp(int((y + 0.5f) / hgt * fh), 0, fh - 1);
                    std::memcpy(o, &px[(size_t(sy) * fw + sx) * 3], sizeof(float) * 3);
                    continue;
                }
                const float lon = (0.5f - (x + 0.5f) / w) * 2.0f * 3.14159265f;
                const float wx = std::cos(lat) * std::cos(lon), wy = std::cos(lat) * std::sin(lon), wz = std::sin(lat);
                const float dx = wx, dy = wy, dz = wz;
                const float ax = std::fabs(dx), ay = std::fabs(dy), az = std::fabs(dz);
                int f;
                float sc, tc, ma;
                if (ax >= ay && ax >= az) { ma = ax; f = dx > 0 ? 0 : 1; sc = dx > 0 ? -dz : dz; tc = -dy; }
                else if (ay >= az) { ma = ay; f = dy > 0 ? 2 : 3; sc = dx; tc = dy > 0 ? dz : -dz; }
                else { ma = az; f = dz > 0 ? 4 : 5; sc = dz > 0 ? dx : -dx; tc = -dy; }
                const int sx = std::clamp(int((sc / ma + 1.0f) * 0.5f * fw), 0, fw - 1);
                const int sy = std::clamp(int((tc / ma + 1.0f) * 0.5f * fh), 0, fh - 1);
                std::memcpy(o, &px[(size_t(f) * fh * fw + size_t(sy) * fw + sx) * 3], sizeof(float) * 3);
            }
        }
        // Exposure from the band's own average brightness, then a soft shoulder, so a dim night sky and a
        // blazing noon one both read.
        double sum = 0.0;
        for (size_t i = 0; i < lin.size(); i += 3) sum += 0.2126 * lin[i] + 0.7152 * lin[i + 1] + 0.0722 * lin[i + 2];
        const float avg = float(sum / (lin.size() / 3));
        const float k = avg > 1e-6f ? 0.35f / avg : 1.0f;
        out.width = w;
        out.height = hgt;
        out.rgba.resize(size_t(w) * hgt * 4);
        for (size_t p = 0; p < size_t(w) * hgt; ++p) {
            for (int ch = 0; ch < 3; ++ch) {
                const float v = std::max(0.0f, lin[p * 3 + ch]) * k;
                out.rgba[p * 4 + ch] = (uint8_t)std::lround(LinearToSrgb(v / (1.0f + v * 0.5f)) * 255.0f);
            }
            out.rgba[p * 4 + 3] = 255;
        }
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace Filmmaker::MapData
