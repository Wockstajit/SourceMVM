#pragma once

// Compiled texture (.vtex_c) decoding to 8-bit RGBA, top mip only. Ported from
// ValveResourceFormat 20.0 (MIT) ResourceTypes/Texture.cs and TextureDecoders.

#include "MapDataIo.h"

#include <array>
#include <functional>
#include <string>
#include <vector>

namespace Filmmaker::MapData {

struct Image {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba; // width * height * 4, unpremultiplied
};

// Decodes the first face/slice of mip 0 at the texture's display size. Throws MapDataError
// for unsupported formats or malformed data.
Image DecodeTexture(const std::vector<uint8_t> &compiledTexture);

// Computes the exact alpha-weighted linear average color of mip 0 at stride max(1, w/256) x
// max(1, h/256), decoding only the sampled 4x4 BC blocks (zero full-res RGBA allocation,
// bit-identical to AverageColor(DecodeTexture(...))). Throws MapDataError on malformed data.
std::array<double, 3> ComputeTextureAverageColor(const std::vector<uint8_t> &compiledTexture);

// Stored size of a compiled texture without decoding it.
struct TextureSize {
    int width = 0, height = 0, depth = 0;
};
TextureSize ReadTextureSize(const std::vector<uint8_t> &compiledTexture);

// Every mip of a plain 2D texture as stored, largest first, with block-compressed formats left
// compressed: for uploading straight to the GPU. Only DXT1, DXT5, BC7, ATI1N (BC4), ATI2N (BC5),
// RGBA8888 and BGRA8888; anything else, a cube, a volume or an array throws MapDataError.
struct TextureMips {
    enum class Format { BC1, BC3, BC4, BC5, BC7, RGBA8, BGRA8 };
    Format format = Format::RGBA8;
    int width = 0, height = 0;
    std::vector<std::vector<uint8_t>> mips; // [0] is the full size
    // Bytes of one row of 4 x 4 blocks (or of pixels, for the uncompressed formats) of a mip.
    int RowPitch(int level) const;
};
TextureMips ReadTextureMips(const std::vector<uint8_t> &compiledTexture);

// Reads a plain 2D texture's mip chain starting at the largest mip whose max(width, height) <= maxDimension
// (or the smallest mip if all exceed maxDimension; maxDimension <= 0 reads all mips). Supports BC1, BC3,
// BC4, BC5 (ATI2N), BC7, RGBA8, BGRA8 (and unpacks I8/IA88 to RGBA8). Skips decompressing oversized top mips.
TextureMips ReadTextureMipsCapped(const std::vector<uint8_t> &compiledTexture, int maxDimension);

// Decoded mip-0 of a 3D volume texture (e.g. CS2 foliage perlin_a_z000_tga_8c53a467.vtex_c).
struct VolumeTexture3D {
    int width = 0, height = 0, depth = 0;
    std::vector<uint8_t> rgba; // width * height * depth * 4
};
bool ReadVolumeTexture3D(const std::vector<uint8_t> &compiledTexture, VolumeTexture3D &out);

// CS2's own surface textures the Environment coatings can draw with, read from an install's shared
// packages (never shipped): the Cobblestone winter snow, found through its material so a texture
// renamed by an update is still found, and the beads of water CS2's wet surfaces use.
struct GameSurfaceTextures {
    TextureMips snowColor, snowNormal, snowHeight, droplets;
    bool snow = false, drops = false;
    std::string status; // one line: what was found, or why not
};
GameSurfaceTextures ReadGameSurfaceTextures(const std::filesystem::path &cs2Root);

// The Panorama econ pictures (the Customize grid's thumbnails), read out of an install's csgo
// pak01. `img` is the catalog's path under panorama/images/ without its suffix, such as
// "econ/default_generated/weapon_ak47_cu_ak47_cobra_light"; the package holds it as
// "panorama/images/<img>_png.vtex_c". `square` prefers the square head-and-shoulders crop CS2 keeps
// beside an agent's picture ("<img>_square_png"). The picture is shrunk (area average) to at most
// maxW pixels wide. False when the package has no such picture or it does not decode.
std::filesystem::path EconPackagePath(const std::filesystem::path &cs2Root);
bool ReadEconImage(const Vpk &pak, const std::string &img, bool square, int maxW, Image &out);

// A sky material's thumbnail (the Skybox picker's tiles): the material's sky texture, a cube decoded at
// a small mip (BC6H HDR included) and unwrapped into the horizon band all the way round, width x
// width/2, exposed from its own average and tone-mapped to sRGB. `read` fetches a compiled resource by
// its path ("materials/skybox/x.vmat_c"), from a package or from loose files. False when either file is
// missing or the texture's format is not one this reads.
bool ReadSkyThumbnail(const std::function<bool(const std::string &, std::vector<uint8_t> &)> &read, const std::string &material, int width,
    Image &out);

} // namespace Filmmaker::MapData
