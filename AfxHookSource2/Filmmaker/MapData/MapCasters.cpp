// Ported from ValveResourceFormat 21.1+ (MIT, commit 8d9f7d9): GltfModelExporter (world nodes, models, draw
// calls, materials), plus the caster rules of the former VisualShadowConverter and MVMCAST8 RT PBR export.
#include "MapCasters.h"
#include "MapCasterLimits.h"
#include "MapGeometry.h"
#include "MapMeshes.h"
#include "MapTextures.h"
#include "../RtLighting/RtLightingAbi.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <deque>
#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace Filmmaker::MapData {
namespace {

using Vec4 = std::array<float, 4>;

std::string FileStem(const std::string &path) {
    const size_t slash = path.find_last_of("/\\");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    const size_t dot = name.find_last_of('.');
    return dot == std::string::npos ? name : name.substr(0, dot);
}

std::string_view FileNameView(std::string_view path) {
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

bool ContainsNoCase(std::string_view text, std::string_view needle) {
    if (needle.empty()) return true;
    if (text.size() < needle.size()) return false;
    auto low = [](char c) { return (c >= 'A' && c <= 'Z') ? char(c | 0x20) : c; };
    for (size_t i = 0; i + needle.size() <= text.size(); ++i) {
        size_t j = 0;
        while (j < needle.size() && low(text[i + j]) == low(needle[j])) ++j;
        if (j == needle.size()) return true;
    }
    return false;
}

float SrgbToLinear(float c) {
    if (c <= 0.04045f) return c / 12.92f;
    return std::exp(2.4f * std::log(std::fma(c, 1.f / 1.055f, 0.055f / 1.055f))) - 0.0000001f;
}

// 3x4 row-major placement: out_i = row_i . (x, y, z, 1).
struct Placement {
    float m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    Float3 Apply(const Float3 &p) const {
        const double x = p[0], y = p[1], z = p[2];
        return {float(m[0] * x + m[1] * y + m[2] * z + m[3]), float(m[4] * x + m[5] * y + m[6] * z + m[7]),
                float(m[8] * x + m[9] * y + m[10] * z + m[11])};
    }
    float Determinant() const {
        return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
    }
    Float3 ApplyNormal(const Float3 &n) const {
        // Inverse-transpose = cofactor(M) / det(M); sign of det handles mirrored placements cleanly.
        const double c00 = double(m[5]) * m[10] - double(m[6]) * m[9];
        const double c01 = double(m[6]) * m[8] - double(m[4]) * m[10];
        const double c02 = double(m[4]) * m[9] - double(m[5]) * m[8];
        const double c10 = double(m[2]) * m[9] - double(m[1]) * m[10];
        const double c11 = double(m[0]) * m[10] - double(m[2]) * m[8];
        const double c12 = double(m[1]) * m[8] - double(m[0]) * m[9];
        const double c20 = double(m[1]) * m[6] - double(m[2]) * m[5];
        const double c21 = double(m[2]) * m[4] - double(m[0]) * m[6];
        const double c22 = double(m[0]) * m[5] - double(m[1]) * m[4];
        const double sign = Determinant() < 0.f ? -1.0 : 1.0;
        const double nx = (c00 * n[0] + c01 * n[1] + c02 * n[2]) * sign;
        const double ny = (c10 * n[0] + c11 * n[1] + c12 * n[2]) * sign;
        const double nz = (c20 * n[0] + c21 * n[1] + c22 * n[2]) * sign;
        const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (!std::isfinite(len) || len < 1e-12) return {0.f, 0.f, 1.f};
        return {float(nx / len), float(ny / len), float(nz / len)};
    }
};

// Scene-object transforms are three float4 rows; fragment transforms are twelve flat floats.
Placement ToPlacement(const Kv3 &v) {
    Placement p;
    if (v.type == Kv3::Type::Array && !v.arr.empty() && v.arr[0].type == Kv3::Type::Array) {
        for (size_t r = 0; r < 3; ++r)
            for (size_t c = 0; c < 4; ++c) p.m[r * 4 + c] = float(v.At(r).At(c).Number());
    } else if (v.type == Kv3::Type::Blob && v.blob.size() >= 48) {
        std::memcpy(p.m, v.blob.data(), 48);
    } else {
        for (size_t k = 0; k < 12; ++k) p.m[k] = float(v.At(k).Number());
    }
    return p;
}

Vec4 ToVec4(const Kv3 &v, Vec4 fallback) {
    if (v.type != Kv3::Type::Array) return fallback;
    Vec4 out{0, 0, 0, 0};
    for (size_t k = 0; k < 4 && k < v.arr.size(); ++k) out[k] = float(v.arr[k].Number());
    return out;
}

// ---------------------------------------------------------------------------------------
// Materials as the exporter writes them (non-adapted textures, fallback shader inputs).

struct Material {
    std::string name, shader;
    std::map<std::string, int64_t> ints;
    std::map<std::string, float> floats;
    std::map<std::string, std::string> stringAttrs;
    std::vector<std::pair<std::string, std::string>> textures; // param -> resource path, material order
    bool blend = false, overlay = false;
    bool selfIllum = false, doubleSided = false, noShadow = false;
    bool isWater = false, isClearGlass = false, isTwoWayBlend = false, isThreeWayBlend = false;
    bool hasAuthoredRoughness = false;
    float cutoff = 0.5f;
    float roughness = 0.7f, metalness = 0.0f;
    std::array<float, 3> factor{1, 1, 1};
    std::array<float, 3> emissiveHdr{0, 0, 0};
    std::string baseTexture, baseTexture2, baseTexture3;
    std::string normalTexture, roughMetalTexture, emissiveTexture, noiseTexture;
    std::string surfaceProp, surfaceProp2, surfaceProp3;

    int64_t Int(const char *k) const {
        const auto it = ints.find(k);
        return it == ints.end() ? 0 : it->second;
    }
    float Float(const char *k, float fallback) const {
        const auto it = floats.find(k);
        return (it == floats.end() || !std::isfinite(it->second)) ? fallback : it->second;
    }
    std::string StrAttr(const char *k) const {
        const auto it = stringAttrs.find(k);
        return it == stringAttrs.end() ? std::string() : it->second;
    }
};

struct SurfaceClassification {
    uint32_t materialClass = RtLighting::RT_MAT_CLASS_DEFAULT;
    float porosity = 0.5f;
    float anisotropy = 0.0f;
};

SurfaceClassification ClassifySurface(std::string_view shader, std::string_view name, std::string_view surfaceProp,
                                      bool selfIllum = false, float emissivePeak = 0.0f, bool allowGlassClass = true) {
    using namespace RtLighting;
    auto matchAny = [](std::string_view s, std::initializer_list<const char *> needles) {
        if (s.empty()) return false;
        for (const char *n : needles)
            if (ContainsNoCase(s, n)) return true;
        return false;
    };
    if (ContainsNoCase(shader, "water") || matchAny(surfaceProp, {"water", "slime"}))
        return {RT_MAT_CLASS_WATER, 0.0f, 0.0f};
    if (allowGlassClass &&
        (ContainsNoCase(shader, "glass") || matchAny(surfaceProp, {"glass"}) || matchAny(name, {"glass", "window"})))
        return {RT_MAT_CLASS_GLASS, 0.0f, 0.0f};
    if (shader == "csgo_foliage.vfx" || matchAny(surfaceProp, {"foliage", "leaves"}) ||
        matchAny(name, {"foliage", "leaves", "leaf", "ivy", "bush", "hedge", "tree_branch", "palm"}))
        return {RT_MAT_CLASS_FOLIAGE_LEAF, 0.25f, 0.0f};
    if (selfIllum && emissivePeak > 0.25f)
        return {RT_MAT_CLASS_EMISSIVE, 0.0f, 0.0f};

    auto classifyToken = [&](std::string_view s) -> SurfaceClassification {
        if (matchAny(s, {"wood", "plank", "timber", "crate", "plywood", "lumber", "deck", "parquet"}))
            return {RT_MAT_CLASS_WOOD, 0.75f, 0.45f};
        if (matchAny(s, {"cobble", "brick", "stone", "rock", "marble", "granite", "paver", "masonry"}))
            return {RT_MAT_CLASS_STONE_COBBLE, 0.65f, 0.0f};
        if (matchAny(s, {"asphalt", "tarmac", "road", "bitumen"}))
            return {RT_MAT_CLASS_ASPHALT, 0.70f, 0.0f};
        if (matchAny(s, {"concrete", "plaster", "stucco", "cement", "drywall", "mortar"}))
            return {RT_MAT_CLASS_CONCRETE, 0.60f, 0.0f};
        if (matchAny(s, {"dirt", "sand", "gravel", "soil", "dust"}))
            return {RT_MAT_CLASS_DIRT_SAND, 0.85f, 0.0f};
        if (matchAny(s, {"grass", "mud", "moss", "turf", "snow"}))
            return {RT_MAT_CLASS_GRASS_MUD, 0.80f, 0.0f};
        if (matchAny(s, {"metal", "steel", "iron", "alu", "copper", "brass", "grate", "vent", "chainlink", "barrel", "shutter"}))
            return {RT_MAT_CLASS_METAL, 0.0f, 0.25f};
        if (matchAny(s, {"cloth", "carpet", "fabric", "tarp", "canvas", "upholstery", "rug", "awning"}))
            return {RT_MAT_CLASS_CLOTH_FABRIC, 0.90f, 0.0f};
        if (matchAny(s, {"tile", "ceramic", "plastic", "rubber", "linoleum", "porcelain", "vinyl"}))
            return {RT_MAT_CLASS_PLASTIC_TILE, 0.15f, 0.0f};
        if (matchAny(s, {"flesh", "skin"}))
            return {RT_MAT_CLASS_SKIN, 0.0f, 0.0f};
        return {RT_MAT_CLASS_DEFAULT, 0.50f, 0.0f};
    };

    if (!surfaceProp.empty()) {
        const auto c = classifyToken(surfaceProp);
        if (c.materialClass != RT_MAT_CLASS_DEFAULT) return c;
    }
    const auto c = classifyToken(name);
    if (c.materialClass != RT_MAT_CLASS_DEFAULT) return c;
    // Opaque fake-interior parallax windows & opaque glass-named surfaces (e.g.
    // csgo_simple_3layer_parallax.vfx ch2_sheet_glass_02, bus_01_glass_off_glow_off) must NEVER
    // be tagged RT_MAT_CLASS_GLASS (which darkens diffuse 0.16x & forces 0.022 mirror coat);
    // treat them as glazed non-porous dielectric PLASTIC_TILE instead.
    if (shader == "csgo_simple_3layer_parallax.vfx" ||
        matchAny(surfaceProp, {"glass"}) || matchAny(name, {"glass"}))
        return {RT_MAT_CLASS_PLASTIC_TILE, 0.15f, 0.0f};
    if (ContainsNoCase(shader, "environment")) return {RT_MAT_CLASS_CONCRETE, 0.60f, 0.0f};
    return {RT_MAT_CLASS_DEFAULT, 0.50f, 0.0f};
}

// Match multi-layer color texture parameters (Layer 2 / B, Layer 3 / C).
int BlendLayerColorChannel(std::string_view param) {
    std::string_view tail = param;
    if (tail.size() >= 3 && tail.compare(0, 3, "g_t") == 0) tail.remove_prefix(3);
    else if (tail.size() >= 7 && tail.compare(0, 7, "Texture") == 0) tail.remove_prefix(7);
    else return -1;
    if (tail == "ColorB" || tail == "Color2" || tail == "Layer2Color") return 2;
    if (tail == "ColorC" || tail == "Color3" || tail == "Layer3Color") return 3;
    return -1;
}

// The glTF channel the exporter ties a texture parameter to: g_tX -> TextureX, matched exactly
// or as a layered name (TextureXA, TextureX1, TextureX0, TextureLayer1X). -1 when none.
int FirstGltfChannel(std::string_view param) {
    std::string_view tail = param;
    if (tail.size() >= 3 && tail.compare(0, 3, "g_t") == 0) tail.remove_prefix(3);
    else if (tail.size() >= 7 && tail.compare(0, 7, "Texture") == 0) tail.remove_prefix(7);
    else return -1;
    auto matchBase = [&](std::string_view base) {
        if (tail == base) return true;
        if (tail.size() == base.size() + 1 && tail.compare(0, base.size(), base) == 0) {
            const char s = tail.back();
            if (s == 'A' || s == '1' || s == '0') return true;
        }
        if (tail.size() == 6 + base.size() && tail.compare(0, 6, "Layer1") == 0 &&
            tail.compare(6, base.size(), base) == 0)
            return true;
        return false;
    };
    // Sorted by ascending channel so first match equals minimum channel.
    static constexpr std::pair<const char *, int> kOrder[] = {
        {"Color", 0}, {"Translucency", 0}, {"Normal", 1}, {"Roughness", 2},
        {"Metalness", 2}, {"SpecularMask", 3}, {"AmbientOcclusion", 4}, {"SelfIllumMask", 5},
    };
    for (const auto &[base, channel] : kOrder)
        if (matchBase(base)) return channel;
    return -1;
}

std::shared_ptr<Material> LoadMaterial(const PackageSet &resources, const std::string &path, const Vec4 &tint) {
    std::vector<uint8_t> bytes;
    if (path.empty() || !resources.Read(path, bytes)) return nullptr;
    const Kv3 data = ResourceView(bytes.data(), bytes.size()).Kv3Block("DATA");
    auto m = std::make_shared<Material>();
    m->name = FileStem(path);
    m->shader = data["m_shaderName"].Str();
    std::map<std::string, Vec4> vectors;
    for (const Kv3 &p : data["m_intParams"].arr) m->ints[p["m_name"].Str()] = p["m_nValue"].Integer();
    for (const Kv3 &p : data["m_floatParams"].arr) m->floats[p["m_name"].Str()] = float(p["m_flValue"].Number());
    for (const Kv3 &p : data["m_vectorParams"].arr) vectors[p["m_name"].Str()] = ToVec4(p["m_value"], {0, 0, 0, 0});
    for (const Kv3 &p : data["m_stringAttributes"].arr) m->stringAttrs[p["m_name"].Str()] = p["m_value"].Str();
    for (const Kv3 &p : data["m_textureParams"].arr) {
        const std::string &key = p["m_name"].Str(), &value = p["m_pValue"].Str();
        auto it = std::find_if(m->textures.begin(), m->textures.end(), [&](const auto &t) { return t.first == key; });
        if (it != m->textures.end()) it->second = value;
        else m->textures.emplace_back(key, value);
    }
    m->surfaceProp = m->StrAttr("PhysicsSurfaceProperties");
    if (m->surfaceProp.empty()) m->surfaceProp = m->StrAttr("PhysicsSurfaceProperties1");
    m->surfaceProp2 = m->StrAttr("PhysicsSurfaceProperties2");
    m->surfaceProp3 = m->StrAttr("PhysicsSurfaceProperties3");
    const bool translucent = m->Int("F_TRANSLUCENT") > 0 || (m->shader.size() >= 10 && m->shader.compare(m->shader.size() - 10, 10, "_glass.vfx") == 0);
    m->blend = translucent;
    const auto endsWith = [&](const char *suffix) {
        const size_t n = strlen(suffix);
        return m->shader.size() >= n && m->shader.compare(m->shader.size() - n, n, suffix) == 0;
    };
    m->overlay = m->Int("F_OVERLAY") == 1 || m->Int("F_DEPTHBIAS") == 1 || m->Int("F_DEPTH_BIAS") == 1 || endsWith("static_overlay.vfx") ||
                 m->shader == "citadel_overlay.vfx";
    m->isWater = ContainsNoCase(m->shader, "water");
    const bool stainedName = ContainsNoCase(m->name, "stained") && ContainsNoCase(m->name, "glass");
    m->isClearGlass = !m->isWater && !stainedName && !m->overlay &&
                      (endsWith("_glass.vfx") || ContainsNoCase(m->shader, "glass") ||
                       (m->Int("F_TRANSLUCENT") > 0 && (ContainsNoCase(m->name, "glass") || ContainsNoCase(m->surfaceProp, "glass"))));
    m->noShadow = m->Int("F_DO_NOT_CAST_SHADOWS") != 0;
    m->doubleSided = m->Int("F_RENDER_BACKFACES") != 0 || m->Int("F_TWO_SIDED") != 0 || m->shader == "csgo_foliage.vfx";
    if (!translucent && m->Int("F_ALPHA_TEST") > 0) {
        const auto it = m->floats.find("g_flAlphaTestReference");
        if (it != m->floats.end()) m->cutoff = it->second;
    }
    Vec4 base = tint;
    if (const auto it = m->floats.find("g_flModelTintAmount"); it != m->floats.end())
        for (int k = 0; k < 4; ++k) base[k] = 1.f + (base[k] - 1.f) * it->second;
    if (const auto it = vectors.find("g_vColorTint"); it != vectors.end()) {
        for (int k = 0; k < 4; ++k) base[k] *= it->second[k];
        base[3] = 1;
    } else if (m->isClearGlass) {
        if (const auto git = vectors.find("GlassTintColor"); git != vectors.end()) {
            for (int k = 0; k < 3; ++k) base[k] *= git->second[k];
            base[3] = 1;
        }
    }
    for (int k = 0; k < 3; ++k) m->factor[k] = std::clamp(SrgbToLinear(base[k]), 0.f, 1.f);
    for (const auto &[key, value] : m->textures) {
        const int channel = FirstGltfChannel(key);
        if (channel == 0) m->baseTexture = value;
        else if (channel == 1 && m->normalTexture.empty()) m->normalTexture = value;
        else if (channel == 2 && m->roughMetalTexture.empty()) m->roughMetalTexture = value;
        else if (channel == 5) m->emissiveTexture = value;
        if (m->normalTexture.empty() && (key == "g_tNormalRoughness" || key == "g_tLayer1NormalRoughness"))
            m->normalTexture = value;
        if (m->baseTexture.empty() && m->isClearGlass && key == "g_tGlassTintColor")
            m->baseTexture = value;
        if (key == "g_tNoiseMap" && m->noiseTexture.empty()) m->noiseTexture = value;
        const int blendLayer = BlendLayerColorChannel(key);
        if (blendLayer == 2 && m->baseTexture2.empty()) m->baseTexture2 = value;
        else if (blendLayer == 3 && m->baseTexture3.empty()) m->baseTexture3 = value;
    }
    // csgo_simple_3layer_parallax.vfx is a fake-interior parallax shader (glass/blinds/room), NOT a
    // vertex-color terrain blend — keep it out of two-way / three-way blend metadata & flags.
    const bool isParallax3 = (m->shader == "csgo_simple_3layer_parallax.vfx");
    m->isThreeWayBlend = !isParallax3 && !m->baseTexture3.empty();
    m->isTwoWayBlend = !isParallax3 && !m->isThreeWayBlend &&
                       (m->shader == "csgo_environment_blend.vfx" || m->shader == "csgo_simple_2way_blend.vfx" || !m->baseTexture2.empty());
    // Scalar PBR defaults & authored factors (float params + CS2 vector param fallbacks).
    float defaultRough = m->isWater ? 0.04f : m->isClearGlass ? 0.05f : 0.70f;
    bool hasVecRough = false;
    if (const auto rit = vectors.find("TextureRoughness"); rit != vectors.end() && rit->second[0] > 0.f) {
        defaultRough = rit->second[0];
        hasVecRough = true;
    }
    m->hasAuthoredRoughness = hasVecRough ||
                              m->floats.find("g_flRoughnessScaleFactor") != m->floats.end() ||
                              m->floats.find("g_flRoughness") != m->floats.end();
    float defaultMetal = 0.0f;
    if (const auto mit = vectors.find("TextureMetalness1"); mit != vectors.end() && mit->second[0] > 0.f)
        defaultMetal = mit->second[0];
    else if (const auto mit0 = vectors.find("TextureMetalness"); mit0 != vectors.end() && mit0->second[0] > 0.f)
        defaultMetal = mit0->second[0];
    m->roughness = std::clamp(m->Float("g_flRoughnessScaleFactor", m->Float("g_flRoughness", defaultRough)), 0.04f, 1.0f);
    m->metalness = std::clamp(m->Float("g_flMetalness", m->Float("g_flMetalnessScaleFactor", m->Float("g_flMetalnessA", defaultMetal))), 0.0f, 1.0f);
    m->selfIllum = m->Int("F_SELF_ILLUM") > 0;
    if (m->selfIllum) {
        Vec4 illumTint{1.f, 1.f, 1.f, 1.f};
        if (const auto it = vectors.find("g_vSelfIllumTint"); it != vectors.end()) illumTint = it->second;
        const float ev = std::clamp(m->Float("g_flSelfIllumBrightness", 0.0f), -6.0f, 8.0f);
        const float scale = std::clamp(m->Float("g_flSelfIllumScale", 1.0f), 0.0f, 64.0f);
        const float gain = std::clamp(scale * std::pow(2.0f, ev), 0.0f, 256.0f);
        for (int k = 0; k < 3; ++k) m->emissiveHdr[size_t(k)] = std::clamp(SrgbToLinear(std::clamp(illumTint[k], 0.f, 1.f)) * gain, 0.f, 256.f);
    }
    return m;
}

// ---------------------------------------------------------------------------------------
// Texture-derived caster inputs.

std::array<double, 3> AverageColor(const Image &image) {
    double r = 0, g = 0, b = 0, w = 0;
    const int stepX = std::max(1, image.width / 256), stepY = std::max(1, image.height / 256);
    static const auto table = [] {
        std::array<double, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const double c = i / 255.0;
            t[size_t(i)] = c <= .04045 ? c / 12.92 : std::pow((c + .055) / 1.055, 2.4);
        }
        return t;
    }();
    for (int y = 0; y < image.height; y += stepY)
        for (int x = 0; x < image.width; x += stepX) {
            const uint8_t *p = image.rgba.data() + (size_t(y) * image.width + x) * 4;
            const double a = p[3] / 255.0;
            r += table[p[0]] * a;
            g += table[p[1]] * a;
            b += table[p[2]] * a;
            w += a;
        }
    return w > 0 ? std::array<double, 3>{r / w, g / w, b / w} : std::array<double, 3>{.5, .5, .5};
}

struct TextureCache {
    const PackageSet &resources;
    std::vector<std::string> &warnings;
    std::unordered_map<std::string, std::shared_ptr<Image>> images;
    // Opaque materials only ever need the 24-byte average linear color: keep it in a tiny dedicated
    // map computed via selective mip-0 BC block decoding so opaque textures never touch the 256 MiB
    // RGBA cache or evict cutout/stained-glass textures.
    std::unordered_map<std::string, std::array<double, 3>> avgColors;
    static constexpr size_t kBudgetBytes = size_t(256) << 20;
    std::deque<std::string> order;
    size_t bytesHeld = 0;

    void Clear() {
        images.clear();
        avgColors.clear();
        order.clear();
        bytesHeld = 0;
    }

    void Remember(const std::string &path, const std::shared_ptr<Image> &image) {
        images[path] = image;
        order.push_back(path);
        if (image) bytesHeld += image->rgba.size();
        while (bytesHeld > kBudgetBytes && order.size() > 1) {
            auto old = images.find(order.front());
            order.pop_front();
            if (old == images.end()) continue;
            if (old->second) bytesHeld -= std::min(bytesHeld, old->second->rgba.size());
            images.erase(old);
        }
    }

    std::shared_ptr<Image> Get(const std::string &path) {
        auto it = images.find(path);
        if (it != images.end()) return it->second;
        auto image = std::make_shared<Image>();
        std::vector<uint8_t> bytes;
        if (!resources.Read(path, bytes)) {
            image->width = image->height = 1;
            image->rgba.assign(4, 0);
        } else {
            try {
                *image = DecodeTexture(bytes);
            } catch (const std::exception &e) {
                warnings.push_back("texture " + path + ": " + e.what());
                image = nullptr;
            }
        }
        Remember(path, image);
        return image;
    }

    std::array<double, 3> GetAverageColor(const std::string &path) {
        if (const auto it = avgColors.find(path); it != avgColors.end()) return it->second;
        if (const auto it = images.find(path); it != images.end()) {
            const std::array<double, 3> avg = it->second ? AverageColor(*it->second) : std::array<double, 3>{.5, .5, .5};
            avgColors[path] = avg;
            return avg;
        }
        std::array<double, 3> avg{.5, .5, .5};
        std::vector<uint8_t> bytes;
        if (resources.Read(path, bytes)) {
            try {
                avg = ComputeTextureAverageColor(bytes);
            } catch (const std::exception &e) {
                warnings.push_back("texture " + path + ": " + e.what());
            }
        }
        avgColors[path] = avg;
        return avg;
    }
};

// Stained-glass transmission image: at most 512 on the long side, resampled with GDI+
// high-quality bicubic exactly as the runtime cache has always been produced.
std::vector<uint8_t> ResizeColor(const Image &in, int &width, int &height) {
    const double scale = std::min(1.0, 512.0 / std::max(in.width, in.height));
    width = std::max(1, int(std::lround(in.width * scale)));
    height = std::max(1, int(std::lround(in.height * scale)));
    static ULONG_PTR token = [] {
        ULONG_PTR t = 0;
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&t, &input, nullptr);
        return t;
    }();
    (void)token;
    std::vector<uint8_t> bgra(in.rgba.size());
    for (size_t p = 0; p < in.rgba.size(); p += 4) {
        bgra[p] = in.rgba[p + 2];
        bgra[p + 1] = in.rgba[p + 1];
        bgra[p + 2] = in.rgba[p];
        bgra[p + 3] = in.rgba[p + 3];
    }
    Gdiplus::Bitmap source(in.width, in.height, in.width * 4, PixelFormat32bppARGB, bgra.data());
    Gdiplus::Bitmap target(width, height, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(&target);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.DrawImage(&source, 0, 0, width, height);
    }
    Gdiplus::BitmapData locked{};
    Gdiplus::Rect rect(0, 0, width, height);
    std::vector<uint8_t> out(size_t(width) * height * 4);
    if (target.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &locked) != Gdiplus::Ok)
        throw MapDataError("stained glass resample failed");
    for (int y = 0; y < height; ++y) {
        const uint8_t *row = static_cast<const uint8_t *>(locked.Scan0) + ptrdiff_t(y) * locked.Stride;
        for (int x = 0; x < width; ++x) {
            uint8_t *o = out.data() + (size_t(y) * width + x) * 4;
            o[0] = row[x * 4 + 2];
            o[1] = row[x * 4 + 1];
            o[2] = row[x * 4];
            o[3] = row[x * 4 + 3];
        }
    }
    target.UnlockBits(&locked);
    return out;
}

uint32_t PackAlbedo(const std::array<double, 3> &c) {
    uint32_t packed = 0;
    for (int i = 0; i < 3; ++i) packed |= uint32_t(std::lround(std::clamp(c[i], 0.0, 1.0) * 255)) << (i * 8);
    return packed;
}

// ---------------------------------------------------------------------------------------
// Batches (VisualShadowConverter).

struct Batch {
    bool fullVertices = false;     // true for cutout, animated, or stained batches (8 floats/vert)
    std::vector<Float3> rigidVerts; // compact x y z (12 B/vert) for plain opaque batches
    std::vector<float> vertices;   // x y z u v w0 w1 w2 (32 B/vert) when fullVertices == true
    std::vector<uint32_t> indices;
    std::vector<uint8_t> alpha{255};
    int width = 1, height = 1;
    float cutoff = 0;
    int addressU = 0, addressV = 0;
    bool missingWeights = false, stained = false, dropped = false, invalidValue = false;
    bool transmissive = false; // the material lets light through to its back face (kRigidTransmissive)
    std::string material;
    float animation[8] = {0, 0, 1, 1, 0, 0, 1, 1};
    uint32_t albedo = 0x808080;
    std::vector<uint8_t> color;
    int colorWidth = 0, colorHeight = 0;

    size_t VertexCount() const { return fullVertices ? vertices.size() / 8 : rigidVerts.size(); }
};

bool AllowedShader(const std::string &shader, bool &foliage, bool &blockerShader) {
    foliage = shader == "csgo_foliage.vfx";
    blockerShader = shader == "generic.vfx";
    return foliage || shader == "csgo_vertexlitgeneric.vfx" || shader == "csgo_complex.vfx" || shader == "csgo_lightmappedgeneric.vfx" ||
           shader == "csgo_simple.vfx" || shader == "csgo_simple_2way_blend.vfx" || shader == "csgo_environment.vfx" ||
           shader == "csgo_environment_blend.vfx" || shader == "csgo_simple_3layer_parallax.vfx" || shader == "csgo_black_unlit.vfx" ||
           shader == "cables.vfx" || blockerShader;
}

// World node MaterialOverride_t (VRF WorldNode.MaterialOverride): replaces the material of one
// draw call of a scene object's model, or of every draw call when drawCall is kAllDrawCalls, and
// multiplies its linear tint into that draw call. An empty material keeps the draw call's own
// material and applies only the tint.
struct MaterialOverride {
    static constexpr uint32_t kAllDrawCalls = 0xFFFFFFFFu;
    uint32_t subSceneObject = 0, drawCall = 0;
    std::string material;
    Vec4 tint{1, 1, 1, 1};
    bool Applies(int meshIndex, size_t dc) const {
        return drawCall == kAllDrawCalls || (int64_t(subSceneObject) == meshIndex && drawCall == dc);
    }
};

struct OverrideHit {
    const std::string *material = nullptr;
    Vec4 tint{1, 1, 1, 1};
};

// The first whole-model override with a material wins, as in VRF. Otherwise the last override
// that applies to this draw call gives the tint, and the last one with a material the material.
OverrideHit FindOverride(const std::vector<MaterialOverride> &overrides, int meshIndex, size_t drawCall) {
    OverrideHit hit;
    for (const MaterialOverride &o : overrides) {
        if (!o.Applies(meshIndex, drawCall)) continue;
        if (o.drawCall == MaterialOverride::kAllDrawCalls && !o.material.empty()) return {&o.material, o.tint};
        if (!o.material.empty()) hit.material = &o.material;
        hit.tint = o.tint;
    }
    return hit;
}

struct DrawCallStreams {
    const GpuBuffer *position = nullptr, *normal = nullptr, *uv = nullptr, *color = nullptr;
    const VertexAttribute *positionAttr = nullptr, *normalAttr = nullptr, *uvAttr = nullptr, *colorAttr = nullptr;
    bool canPos = false, canNormal = false, canUv = false, canColor = false;
    bool isTriangles = false;
    int64_t ibIndex = -1, baseVertex = 0, startIndex = 0, indexCount = 0;
};

struct CachedMeshMeta {
    std::vector<const Kv3 *> drawCalls;
    std::vector<DrawCallStreams> streams;
};

struct Primitive {
    std::shared_ptr<MeshData> mesh;
    size_t drawCall = 0;
    int material = -1;
};

// ---------------------------------------------------------------------------------------
// MVMCAST8 RT PBR Scene Builder (welded RayVertex, material table, mip-capped textures).

enum RtCat : uint32_t {
    kRtStaticOpaque = 0,
    kRtStaticCutout = 1,
    kRtAnimFoliage = 2,
    kRtStainedGlass = 3,
    kRtClearGlassWater = 4,
    kRtEmissiveOnly = 5,
    kRtCatCount = 6,
};

struct RtVertexHash {
    size_t operator()(const RtLighting::RayVertex &v) const {
        uint32_t w[7];
        std::memcpy(w, &v, sizeof(w));
        // Normalize -0.0f to +0.0f for positions and UVs.
        for (int k = 0; k < 5; ++k)
            if (w[k] == 0x80000000u) w[k] = 0u;
        uint64_t h = 14695981039346656037ull;
        for (uint32_t x : w) {
            h ^= x;
            h *= 1099511628211ull;
        }
        return size_t(h ^ (h >> 33));
    }
};

inline bool RtVertexEqual(const RtLighting::RayVertex &a, const RtLighting::RayVertex &b) {
    return a.pos.x == b.pos.x && a.pos.y == b.pos.y && a.pos.z == b.pos.z &&
           a.uv.x == b.uv.x && a.uv.y == b.uv.y &&
           a.octNormal == b.octNormal && a.colorBlend == b.colorBlend;
}

struct RtPartitionBuilder {
    std::vector<RtLighting::RayVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<uint16_t> triMaterialIds;
    std::vector<uint32_t> table; // open-addressing: vertexIndex + 1

    uint32_t FindOrInsert(const RtLighting::RayVertex &v) {
        if ((vertices.size() + 1) * 2 > table.size()) Grow();
        const size_t mask = table.size() - 1;
        size_t slot = RtVertexHash{}(v) & mask;
        while (true) {
            const uint32_t entry = table[slot];
            if (entry == 0) {
                const uint32_t idx = uint32_t(vertices.size());
                vertices.push_back(v);
                table[slot] = idx + 1;
                return idx;
            }
            if (RtVertexEqual(vertices[entry - 1], v)) return entry - 1;
            slot = (slot + 1) & mask;
        }
    }

    void AddTriangle(const RtLighting::RayVertex &a, const RtLighting::RayVertex &b, const RtLighting::RayVertex &c,
                     uint16_t matId) {
        const double ux = double(b.pos.x) - a.pos.x, uy = double(b.pos.y) - a.pos.y, uz = double(b.pos.z) - a.pos.z;
        const double vx = double(c.pos.x) - a.pos.x, vy = double(c.pos.y) - a.pos.y, vz = double(c.pos.z) - a.pos.z;
        const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        if (nx * nx + ny * ny + nz * nz <= 1e-10) return;
        if (vertices.size() + 3 > kVisualCasterMaxVertices || indices.size() + 3 > kVisualCasterMaxIndices) return;
        const uint32_t ia = FindOrInsert(a);
        const uint32_t ib = FindOrInsert(b);
        const uint32_t ic = FindOrInsert(c);
        indices.push_back(ia);
        indices.push_back(ib);
        indices.push_back(ic);
        triMaterialIds.push_back(matId);
    }

    void ClearLookup() {
        table.clear();
        table.shrink_to_fit();
    }

private:
    void Grow() {
        const size_t newCap = table.empty() ? 1024 : table.size() * 2;
        table.assign(newCap, 0);
        const size_t mask = newCap - 1;
        for (uint32_t idx = 0; idx < uint32_t(vertices.size()); ++idx) {
            size_t slot = RtVertexHash{}(vertices[idx]) & mask;
            while (table[slot] != 0) slot = (slot + 1) & mask;
            table[slot] = idx + 1;
        }
    }
};

struct RtPackedTex {
    uint32_t format = 5; // RtTextureFormat (0=BC1,1=BC3,2=BC4,3=BC5,4=BC7,5=RGBA8,6=BGRA8)
    uint32_t width = 0, height = 0, srgb = 1;
    std::vector<std::vector<uint8_t>> mips;
};

struct RtMatMeta {
    std::string name, shader, surfaceProp;
    uint32_t materialClass = RtLighting::RT_MAT_CLASS_DEFAULT;
    float porosity = 0.5f, anisotropy = 0.0f;
};

struct RtAnimGroup {
    RtPartitionBuilder mesh;
    float animation[8]{0, 0, 1, 1, 0, 0, 1, 1};
    uint32_t matId = RtLighting::RT_INVALID_INDEX;
};

bool CutoutTriangleHasOpaqueTexel(const std::vector<uint8_t> &alpha, int width, int height, float cutoff,
                                  int addrU, int addrV, float u0, float v0, float u1, float v1, float u2, float v2) {
    if (width <= 0 || height <= 0 || cutoff <= 0.f || alpha.size() < size_t(width) * size_t(height)) return true;
    const float minU = std::min({u0, u1, u2}), maxU = std::max({u0, u1, u2});
    const float minV = std::min({v0, v1, v2}), maxV = std::max({v0, v1, v2});
    if (!std::isfinite(minU) || !std::isfinite(maxU) || !std::isfinite(minV) || !std::isfinite(maxV)) return true;
    if (addrU == 3 && (maxU < 0.f || minU > 1.f)) return false;
    if (addrV == 3 && (maxV < 0.f || minV > 1.f)) return false;
    if (maxU - minU >= 0.95f || maxV - minV >= 0.95f) return true;
    auto mapRange = [](float lo, float hi, int mode, float &outLo, float &outHi) -> bool {
        if (mode == 2 || mode == 3) {
            outLo = std::clamp(lo, 0.f, 1.f);
            outHi = std::clamp(hi, 0.f, 1.f);
            return true;
        }
        if (mode == 0) {
            if (std::floor(lo) != std::floor(hi)) return false; // crosses wrap seam
            outLo = lo - std::floor(lo);
            outHi = hi - std::floor(hi);
            return true;
        }
        return false; // mirror/mirrorOnce: keep conservatively
    };
    float lu0 = 0.f, lu1 = 1.f, lv0 = 0.f, lv1 = 1.f;
    if (!mapRange(minU, maxU, addrU, lu0, lu1) || !mapRange(minV, maxV, addrV, lv0, lv1)) return true;
    const int x0 = std::clamp(int(std::floor(lu0 * width)) - 1, 0, width - 1);
    const int x1 = std::clamp(int(std::ceil(lu1 * width)) + 1, 0, width - 1);
    const int y0 = std::clamp(int(std::floor(lv0 * height)) - 1, 0, height - 1);
    const int y1 = std::clamp(int(std::ceil(lv1 * height)) + 1, 0, height - 1);
    if (int64_t(x1 - x0 + 1) * int64_t(y1 - y0 + 1) > 4096) return true;
    const uint8_t thresh = uint8_t(std::clamp(int(std::floor(cutoff * 255.0f)), 0, 255));
    for (int y = y0; y <= y1; ++y) {
        const uint8_t *row = alpha.data() + size_t(y) * size_t(width);
        for (int x = x0; x <= x1; ++x)
            if (row[x] >= thresh) return true;
    }
    return false;
}

struct RtSceneBuilder {
    static constexpr size_t kMaxMaterials = 8192;
    static constexpr size_t kMaxTextures = 4096;
    static constexpr uint64_t kMaxTextureBytes = 256ull * 1024 * 1024;

    const PackageSet &resources;
    TextureCache &texCache;
    std::vector<std::string> &warnings;

    std::array<RtPartitionBuilder, kRtCatCount> partitions;
    std::vector<RtLighting::RayMaterial> materials;
    std::vector<RtMatMeta> materialMeta;
    std::vector<RtLighting::BlendMaterialMeta> blendMeta;
    std::vector<RtLighting::FoliageAnimBatchParams> foliageBatches;
    std::vector<RtPackedTex> textures;
    VolumeTexture3D foliageNoise;

    std::unordered_map<uint64_t, uint16_t> matKeyToId;
    std::unordered_map<std::string, uint16_t> texKeyToId;
    std::unordered_map<uint16_t, RtAnimGroup> animGroups;
    uint64_t textureBytes = 0;
    bool noiseAttempted = false;

    RtSceneBuilder(const PackageSet &r, TextureCache &tc, std::vector<std::string> &w)
        : resources(r), texCache(tc), warnings(w) {}

    uint16_t InternTexture(const std::string &path, int maxDim, bool srgb) {
        using namespace RtLighting;
        if (path.empty()) return uint16_t(RT_INVALID_TEX16);
        const std::string key = path + "|" + std::to_string(maxDim) + "|" + (srgb ? "1" : "0");
        if (const auto it = texKeyToId.find(key); it != texKeyToId.end()) return it->second;
        if (textures.size() >= kMaxTextures || textureBytes >= kMaxTextureBytes) {
            texKeyToId[key] = uint16_t(RT_INVALID_TEX16);
            return uint16_t(RT_INVALID_TEX16);
        }
        std::vector<uint8_t> bytes;
        if (!resources.Read(path, bytes)) {
            texKeyToId[key] = uint16_t(RT_INVALID_TEX16);
            return uint16_t(RT_INVALID_TEX16);
        }
        try {
            TextureMips mips = ReadTextureMipsCapped(bytes, maxDim);
            uint64_t mipBytes = 0;
            for (const auto &m : mips.mips) mipBytes += m.size();
            if (mipBytes == 0 || textureBytes + mipBytes > kMaxTextureBytes || mips.width <= 0 || mips.height <= 0 || mips.mips.empty()) {
                texKeyToId[key] = uint16_t(RT_INVALID_TEX16);
                return uint16_t(RT_INVALID_TEX16);
            }
            RtPackedTex pt;
            pt.format = uint32_t(mips.format);
            pt.width = uint32_t(mips.width);
            pt.height = uint32_t(mips.height);
            pt.srgb = srgb ? 1u : 0u;
            pt.mips = std::move(mips.mips);
            const uint16_t id = uint16_t(textures.size());
            textures.push_back(std::move(pt));
            textureBytes += mipBytes;
            texKeyToId[key] = id;
            return id;
        } catch (const std::exception &) {
            texKeyToId[key] = uint16_t(RT_INVALID_TEX16);
            return uint16_t(RT_INVALID_TEX16);
        }
    }

    void TryLoadFoliageNoise(const std::string &noisePath) {
        if (noiseAttempted || noisePath.empty()) return;
        noiseAttempted = true;
        std::vector<uint8_t> bytes;
        if (resources.Read(noisePath, bytes)) ReadVolumeTexture3D(bytes, foliageNoise);
    }

    uint16_t InternMaterial(int sourceMatIndex, const Material &m, RtCat cat, float cutoff, int addrU, int addrV,
                            bool blocker, bool transmissive, const float *animParams) {
        using namespace RtLighting;
        const uint64_t key = (uint64_t(uint32_t(sourceMatIndex)) << 4u) | uint64_t(cat);
        if (const auto it = matKeyToId.find(key); it != matKeyToId.end()) return it->second;
        if (materials.size() >= kMaxMaterials) return 0u;

        const bool lightPane = cutoff >= RT_MAT_CUTOFF_LIGHT_PANE;
        const bool isCutoutOrGlass = !lightPane && (cat == kRtStaticCutout || cat == kRtAnimFoliage || cat == kRtStainedGlass);
        const int colorCap = isCutoutOrGlass ? int(RT_VPK_CUTOUT_TEX_MAX_DIM) : int(RT_VPK_OPAQUE_TEX_MAX_DIM);
        const uint16_t albedoTex = blocker ? uint16_t(RT_INVALID_TEX16) : InternTexture(m.baseTexture, colorCap, true);
        const uint16_t normalTex = blocker ? uint16_t(RT_INVALID_TEX16) : InternTexture(m.normalTexture, int(RT_VPK_NORMAL_TEX_MAX_DIM), false);
        const uint16_t roughTex = blocker ? uint16_t(RT_INVALID_TEX16) : InternTexture(m.roughMetalTexture, int(RT_VPK_OPAQUE_TEX_MAX_DIM), false);
        const std::string &emPath = (cat == kRtStainedGlass && m.emissiveTexture.empty()) ? m.baseTexture : m.emissiveTexture;
        const uint16_t emissiveTex = (!emPath.empty() && (m.selfIllum || cat == kRtStainedGlass))
                                         ? InternTexture(emPath, cat == kRtStainedGlass ? int(RT_VPK_CUTOUT_TEX_MAX_DIM) : int(RT_VPK_OPAQUE_TEX_MAX_DIM), true)
                                         : uint16_t(RT_INVALID_TEX16);
        const uint16_t albedo2Tex = (m.isTwoWayBlend || m.isThreeWayBlend) ? InternTexture(m.baseTexture2, int(RT_VPK_OPAQUE_TEX_MAX_DIM), true)
                                                                           : uint16_t(RT_INVALID_TEX16);

        const float emissivePeak = std::max({m.emissiveHdr[0], m.emissiveHdr[1], m.emissiveHdr[2]});
        const bool allowGlassClass = (cat == kRtStainedGlass || cat == kRtClearGlassWater || m.isClearGlass || m.blend);
        const SurfaceClassification cls = ClassifySurface(m.shader, m.name, m.surfaceProp, m.selfIllum, emissivePeak, allowGlassClass);

        uint32_t flags = 0u;
        if (cat == kRtStaticOpaque || lightPane) flags |= RT_MAT_FLAG_OPAQUE;
        if (!lightPane && (cat == kRtStaticCutout || cat == kRtAnimFoliage || cutoff > 0.f)) flags |= RT_MAT_FLAG_ALPHA_TEST;
        if (cat == kRtAnimFoliage) flags |= RT_MAT_FLAG_FOLIAGE_ANIM;
        if (cat == kRtStainedGlass) flags |= RT_MAT_FLAG_GLASS_STAINED;
        if (cat == kRtClearGlassWater) flags |= m.isWater ? RT_MAT_FLAG_WATER : RT_MAT_FLAG_GLASS_CLEAR;
        if (transmissive || cls.materialClass == RT_MAT_CLASS_FOLIAGE_LEAF) flags |= RT_MAT_FLAG_TRANSMISSIVE;
        if (m.isTwoWayBlend) flags |= RT_MAT_FLAG_TWO_WAY_BLEND;
        if (m.isThreeWayBlend) flags |= RT_MAT_FLAG_THREE_WAY_BLEND;
        if (m.selfIllum && emissivePeak > 0.001f) flags |= RT_MAT_FLAG_EMISSIVE;
        if (m.doubleSided) flags |= RT_MAT_FLAG_DOUBLE_SIDED;
        if (m.noShadow || cat == kRtEmissiveOnly) flags |= RT_MAT_FLAG_NO_SHADOW;
        if (blocker) flags |= RT_MAT_FLAG_BLOCKLIGHT;
        // Source 2 PBR shaders (csgo_environment*, csgo_complex, csgo_simple*, csgo_foliage) pack
        // roughness in the normal map's alpha channel when no standalone roughness texture exists.
        // Guard strictly on alpha-bearing formats (BC7/BC3/RGBA8/BGRA8) and non-placeholder dims
        // (>4x4) so BC5/BC1 normals and 4x4 default_normal_tga never read flat alpha=1.0.
        bool roughInNormalAlpha = false;
        if (roughTex == uint16_t(RT_INVALID_TEX16) && normalTex != uint16_t(RT_INVALID_TEX16) &&
            normalTex < textures.size() && !m.isClearGlass && !m.isWater) {
            const bool shaderPacksRough =
                m.shader == "csgo_environment.vfx" ||
                m.shader == "csgo_environment_blend.vfx" ||
                m.shader == "csgo_complex.vfx" ||
                m.shader == "csgo_simple.vfx" ||
                m.shader == "csgo_simple_2way_blend.vfx" ||
                m.shader == "csgo_simple_3layer_parallax.vfx" ||
                m.shader == "csgo_foliage.vfx";
            if (shaderPacksRough) {
                const RtPackedTex &nt = textures[normalTex];
                const bool hasAlphaFmt =
                    nt.format == uint32_t(TextureMips::Format::BC7) ||
                    nt.format == uint32_t(TextureMips::Format::BC3) ||
                    nt.format == uint32_t(TextureMips::Format::RGBA8) ||
                    nt.format == uint32_t(TextureMips::Format::BGRA8);
                if (hasAlphaFmt && (nt.width > 4u || nt.height > 4u)) {
                    flags |= RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA;
                    roughInNormalAlpha = true;
                }
            }
        }

        uint32_t blendIdx = RT_INVALID_INDEX;
        if ((m.isTwoWayBlend || m.isThreeWayBlend) && blendMeta.size() < 4096) {
            BlendMaterialMeta bm{};
            const auto c0 = cls;
            const auto c1 = ClassifySurface(m.shader, m.baseTexture2, m.surfaceProp2, false, 0.0f, false);
            const auto c2 = ClassifySurface(m.shader, m.baseTexture3, m.surfaceProp3, false, 0.0f, false);
            bm.layerClasses = {c0.materialClass, c1.materialClass, c2.materialClass, m.isThreeWayBlend ? 3u : 2u};
            bm.layerPorosity = {c0.porosity, c1.porosity, c2.porosity, 1.0f};
            bm.layerAnisotropy = {c0.anisotropy, c1.anisotropy, c2.anisotropy, 0.0f};
            auto avgOrDefault = [&](const std::string &texPath) -> std::array<double, 3> {
                return texPath.empty() ? std::array<double, 3>{0.5, 0.5, 0.5} : texCache.GetAverageColor(texPath);
            };
            const auto a0 = avgOrDefault(m.baseTexture);
            const auto a1 = avgOrDefault(m.baseTexture2);
            const auto a2 = avgOrDefault(m.baseTexture3);
            bm.layerAvgAlbedo0 = {float(a0[0] * m.factor[0]), float(a0[1] * m.factor[1]), float(a0[2] * m.factor[2]), m.roughness};
            bm.layerAvgAlbedo1 = {float(a1[0] * m.factor[0]), float(a1[1] * m.factor[1]), float(a1[2] * m.factor[2]), m.roughness};
            bm.layerAvgAlbedo2 = {float(a2[0] * m.factor[0]), float(a2[1] * m.factor[1]), float(a2[2] * m.factor[2]), m.roughness};
            blendIdx = uint32_t(blendMeta.size());
            blendMeta.push_back(bm);
        }

        RayMaterial rm{};
        rm.albedo_normalTex = RtPackU16Pair(albedoTex, normalTex);
        rm.roughMetal_emissiveTex = RtPackU16Pair(roughTex, emissiveTex);
        rm.albedo2_overrideIdx = RtPackU16Pair(albedo2Tex, RT_INVALID_TEX16);
        rm.flagsAndClass = RtPackMatFlagsAndClass(flags, cls.materialClass);
        if (blocker) {
            rm.albedoTint = {0.25f, 0.25f, 0.25f, 0.0f};
        } else if (albedoTex == uint16_t(RT_INVALID_TEX16)) {
            const auto avg = m.baseTexture.empty() ? std::array<double, 3>{0.5, 0.5, 0.5} : texCache.GetAverageColor(m.baseTexture);
            rm.albedoTint = {float(avg[0] * m.factor[0]), float(avg[1] * m.factor[1]), float(avg[2] * m.factor[2]), cutoff};
        } else {
            rm.albedoTint = {m.factor[0], m.factor[1], m.factor[2], cutoff};
        }
        rm.emissiveHdr = {m.emissiveHdr[0], m.emissiveHdr[1], m.emissiveHdr[2]};
        rm.roughnessScale = (roughInNormalAlpha && !m.hasAuthoredRoughness) ? 1.0f : m.roughness;
        rm.metallicScale = m.metalness;
        rm.translucency = (cat == kRtStainedGlass) ? 0.85f : (cat == kRtClearGlassWater ? 0.90f : (transmissive || cls.materialClass == RT_MAT_CLASS_FOLIAGE_LEAF ? 0.55f : 0.0f));
        rm.addressModes = (uint32_t(std::clamp(addrU, 0, 4)) & 0xFu) | ((uint32_t(std::clamp(addrV, 0, 4)) & 0xFu) << 4u);
        rm.blendMetaIdx = blendIdx;

        const uint16_t id = uint16_t(materials.size());
        materials.push_back(rm);
        materialMeta.push_back({m.name, m.shader, m.surfaceProp, cls.materialClass, cls.porosity, cls.anisotropy});
        matKeyToId[key] = id;

        if (cat == kRtAnimFoliage && animParams) {
            auto &grp = animGroups[id];
            grp.matId = id;
            std::memcpy(grp.animation, animParams, sizeof(grp.animation));
            TryLoadFoliageNoise(m.noiseTexture);
        }
        return id;
    }

    void EmitDraw(const Primitive &p, const Placement &placement, const DrawCallStreams &s,
                  RtCat cat, uint16_t rtMatId, bool useOverlay, const std::vector<uint8_t> *cutoutAlpha = nullptr,
                  int alphaW = 0, int alphaH = 0, float cutoff = 0.f, int addrU = 0, int addrV = 0) {
        if (!s.canPos || !s.position || s.ibIndex < 0 || size_t(s.ibIndex) >= p.mesh->indexBuffers.size()) return;
        const uint32_t posCount = s.position->count;
        const GpuBuffer &ib = p.mesh->indexBuffers[size_t(s.ibIndex)];
        const int64_t baseVertex = s.baseVertex, start = s.startIndex, count = s.indexCount;
        if (start < 0 || count < 3 || (count % 3) != 0 || (ib.stride != 2 && ib.stride != 4) ||
            size_t(start + count) * ib.stride > ib.data.size())
            return;
        const bool hasNormals = s.canNormal && s.normal && s.normal->count == posCount;
        const bool hasUvs = s.canUv && s.uv && s.uv->count == posCount;
        const bool hasColors = s.canColor && s.color && s.color->count == posCount;
        const bool flipWinding = placement.Determinant() < 0.f;
        const uint8_t *ibData = ib.data.data();
        const bool stride4 = ib.stride == 4;
        constexpr double overlayOffset = double(0.01f / 0.0254f) / 0.0254;
        RtPartitionBuilder &dst = (cat == kRtAnimFoliage) ? animGroups[rtMatId].mesh : partitions[size_t(cat)];

        auto readIndex = [&](int64_t idx) -> int64_t {
            if (stride4) {
                int32_t v;
                std::memcpy(&v, ibData + size_t(start + idx) * 4, 4);
                return int64_t(int32_t(uint32_t(v) + uint32_t(baseVertex)));
            }
            uint16_t v;
            std::memcpy(&v, ibData + size_t(start + idx) * 2, 2);
            return baseVertex + v;
        };

        auto loadVert = [&](uint32_t vi, Float3 &outPos, std::array<float, 2> &outUv, Float3 &outNorm,
                            uint32_t &outColorBlend, bool &validNorm) -> bool {
            Float3 pos = ReadFloat3At(*s.position, *s.positionAttr, vi);
            validNorm = false;
            outNorm = {0.f, 0.f, 1.f};
            if (hasNormals) {
                const Float3 ln = ReadNormalAt(*s.normal, *s.normalAttr, vi, true);
                if (useOverlay)
                    for (int c = 0; c < 3; ++c) pos[size_t(c)] = float(pos[size_t(c)] + ln[size_t(c)] * overlayOffset);
                outNorm = placement.ApplyNormal(ln);
                validNorm = true;
            }
            outPos = placement.Apply(pos);
            for (float f : outPos)
                if (!std::isfinite(f) || std::fabs(f) > 100000.f) return false;
            outUv = hasUvs ? ReadFloat2At(*s.uv, *s.uvAttr, vi) : std::array<float, 2>{0.f, 0.f};
            if (!std::isfinite(outUv[0]) || std::fabs(outUv[0]) > 100000.f ||
                !std::isfinite(outUv[1]) || std::fabs(outUv[1]) > 100000.f)
                outUv = {0.f, 0.f};
            if (hasColors) {
                const auto col = ReadFloat4At(*s.color, *s.colorAttr, vi);
                outColorBlend = RtLighting::RtPackRgba8(col[0], col[1], col[2], col[3]);
            } else {
                outColorBlend = 0x00000000u;
            }
            return true;
        };

        for (int64_t i = 0; i + 2 < count; i += 3) {
            const int64_t i0 = readIndex(i);
            const int64_t i1 = readIndex(flipWinding ? (i + 2) : (i + 1));
            const int64_t i2 = readIndex(flipWinding ? (i + 1) : (i + 2));
            if (i0 < 0 || i1 < 0 || i2 < 0 || size_t(i0) >= posCount || size_t(i1) >= posCount || size_t(i2) >= posCount)
                continue;
            Float3 p0, p1, p2, n0, n1, n2;
            std::array<float, 2> uv0, uv1, uv2;
            uint32_t cb0 = 0, cb1 = 0, cb2 = 0;
            bool vn0 = false, vn1 = false, vn2 = false;
            if (!loadVert(uint32_t(i0), p0, uv0, n0, cb0, vn0) ||
                !loadVert(uint32_t(i1), p1, uv1, n1, cb1, vn1) ||
                !loadVert(uint32_t(i2), p2, uv2, n2, cb2, vn2))
                continue;
            if (cutoutAlpha && cutoff > 0.f &&
                !CutoutTriangleHasOpaqueTexel(*cutoutAlpha, alphaW, alphaH, cutoff, addrU, addrV,
                                              uv0[0], uv0[1], uv1[0], uv1[1], uv2[0], uv2[1])) {
                continue;
            }
            if (!vn0 || !vn1 || !vn2) {
                const double ux = double(p1[0]) - p0[0], uy = double(p1[1]) - p0[1], uz = double(p1[2]) - p0[2];
                const double vx = double(p2[0]) - p0[0], vy = double(p2[1]) - p0[1], vz = double(p2[2]) - p0[2];
                const double fx = uy * vz - uz * vy, fy = uz * vx - ux * vz, fz = ux * vy - uy * vx;
                const double fl = std::sqrt(fx * fx + fy * fy + fz * fz);
                const Float3 fn = fl > 1e-10 ? Float3{float(fx / fl), float(fy / fl), float(fz / fl)} : Float3{0.f, 0.f, 1.f};
                if (!vn0) n0 = fn;
                if (!vn1) n1 = fn;
                if (!vn2) n2 = fn;
            }
            RtLighting::RayVertex v0{{p0[0], p0[1], p0[2]}, {uv0[0], uv0[1]}, RtLighting::RtPackOctNormal(n0[0], n0[1], n0[2]), cb0};
            RtLighting::RayVertex v1{{p1[0], p1[1], p1[2]}, {uv1[0], uv1[1]}, RtLighting::RtPackOctNormal(n1[0], n1[1], n1[2]), cb1};
            RtLighting::RayVertex v2{{p2[0], p2[1], p2[2]}, {uv2[0], uv2[1]}, RtLighting::RtPackOctNormal(n2[0], n2[1], n2[2]), cb2};
            dst.AddTriangle(v0, v1, v2, rtMatId);
        }
    }

    void Finalize() {
        auto &animPart = partitions[kRtAnimFoliage];
        animPart.ClearLookup();
        animPart.vertices.clear();
        animPart.indices.clear();
        animPart.triMaterialIds.clear();
        foliageBatches.clear();
        // Flatten animated foliage groups in deterministic materialId order so each material gets
        // one contiguous vertex range in FoliageAnimBatchParams.
        std::vector<uint16_t> keys;
        keys.reserve(animGroups.size());
        for (const auto &[k, g] : animGroups)
            if (!g.mesh.indices.empty()) keys.push_back(k);
        std::sort(keys.begin(), keys.end());
        for (uint16_t k : keys) {
            auto &g = animGroups[k];
            const uint32_t baseVert = uint32_t(animPart.vertices.size());
            const uint32_t vertCount = uint32_t(g.mesh.vertices.size());
            if (baseVert + vertCount > kVisualCasterMaxVertices ||
                animPart.indices.size() + g.mesh.indices.size() > kVisualCasterMaxIndices)
                continue;
            animPart.vertices.insert(animPart.vertices.end(), g.mesh.vertices.begin(), g.mesh.vertices.end());
            for (uint32_t idx : g.mesh.indices) animPart.indices.push_back(baseVert + idx);
            animPart.triMaterialIds.insert(animPart.triMaterialIds.end(), g.mesh.triMaterialIds.begin(), g.mesh.triMaterialIds.end());
            RtLighting::FoliageAnimBatchParams fb{};
            fb.sway = {g.animation[0], g.animation[1], g.animation[2], g.animation[3]};
            fb.flutter = {g.animation[4], g.animation[5], g.animation[6], g.animation[7]};
            fb.vertRange = {baseVert, vertCount, g.matId, 0u};
            foliageBatches.push_back(fb);
            g.mesh = RtPartitionBuilder{};
        }
        animGroups.clear();
        for (auto &part : partitions) part.ClearLookup();
    }

    uint64_t PayloadBytes() const {
        uint64_t total = 8 + 16; // MVM8RT01 + 4 counts
        for (const auto &part : partitions) {
            total += 8 + uint64_t(part.vertices.size()) * sizeof(RtLighting::RayVertex) +
                     uint64_t(part.indices.size()) * 4 + uint64_t(part.triMaterialIds.size()) * 2;
        }
        total += uint64_t(materials.size()) * sizeof(RtLighting::RayMaterial);
        for (const auto &mm : materialMeta)
            total += 12 + mm.name.size() + mm.shader.size() + mm.surfaceProp.size() + 12;
        total += uint64_t(blendMeta.size()) * sizeof(RtLighting::BlendMaterialMeta);
        total += uint64_t(foliageBatches.size()) * sizeof(RtLighting::FoliageAnimBatchParams);
        for (const auto &t : textures) {
            total += 20;
            for (const auto &mip : t.mips) total += 4 + mip.size();
        }
        total += 12 + foliageNoise.rgba.size();
        return total;
    }

    void DropTexturesToFit(uint64_t budgetBytes) {
        if (PayloadBytes() <= budgetBytes) return;
        // First clear normal maps, then drop all textures cleanly if a huge map nears the 1 GiB cap.
        textures.clear();
        textures.shrink_to_fit();
        textureBytes = 0;
        for (auto &rm : materials) {
            rm.albedo_normalTex = RtLighting::RtPackU16Pair(RtLighting::RT_INVALID_TEX16, RtLighting::RT_INVALID_TEX16);
            rm.roughMetal_emissiveTex = RtLighting::RtPackU16Pair(RtLighting::RT_INVALID_TEX16, RtLighting::RT_INVALID_TEX16);
            rm.albedo2_overrideIdx = RtLighting::RtPackU16Pair(RtLighting::RT_INVALID_TEX16, RtLighting::RT_INVALID_TEX16);
            rm.flagsAndClass &= ~RtLighting::RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA;
        }
        if (PayloadBytes() > budgetBytes) {
            foliageNoise = VolumeTexture3D{};
        }
    }

    void WriteTo(ByteWriter &w) const {
        w.Bytes("MVM8RT01", 8);
        w.Put(uint32_t(materials.size()));
        w.Put(uint32_t(blendMeta.size()));
        w.Put(uint32_t(foliageBatches.size()));
        w.Put(uint32_t(textures.size()));
        for (const auto &part : partitions) {
            w.Put(uint32_t(part.vertices.size()));
            w.Put(uint32_t(part.indices.size()));
            if (!part.vertices.empty()) {
                w.Bytes(part.vertices.data(), part.vertices.size() * sizeof(RtLighting::RayVertex));
                w.Bytes(part.indices.data(), part.indices.size() * 4);
                w.Bytes(part.triMaterialIds.data(), part.triMaterialIds.size() * 2);
            }
        }
        if (!materials.empty()) w.Bytes(materials.data(), materials.size() * sizeof(RtLighting::RayMaterial));
        auto putStr = [&](const std::string &s) {
            w.Put(uint32_t(s.size()));
            if (!s.empty()) w.Bytes(s.data(), s.size());
        };
        for (const auto &mm : materialMeta) {
            putStr(mm.name);
            putStr(mm.shader);
            putStr(mm.surfaceProp);
            w.Put(mm.materialClass);
            w.Put(mm.porosity);
            w.Put(mm.anisotropy);
        }
        if (!blendMeta.empty()) w.Bytes(blendMeta.data(), blendMeta.size() * sizeof(RtLighting::BlendMaterialMeta));
        if (!foliageBatches.empty()) w.Bytes(foliageBatches.data(), foliageBatches.size() * sizeof(RtLighting::FoliageAnimBatchParams));
        for (const auto &t : textures) {
            w.Put(t.format);
            w.Put(t.width);
            w.Put(t.height);
            w.Put(t.srgb);
            w.Put(uint32_t(t.mips.size()));
            for (const auto &mip : t.mips) {
                w.Put(uint32_t(mip.size()));
                w.Bytes(mip.data(), mip.size());
            }
        }
        w.Put(uint32_t(foliageNoise.width));
        w.Put(uint32_t(foliageNoise.height));
        w.Put(uint32_t(foliageNoise.depth));
        if (!foliageNoise.rgba.empty()) w.Bytes(foliageNoise.rgba.data(), foliageNoise.rgba.size());
    }
};

class NodeExporter {
public:
    NodeExporter(const PackageSet &r, TextureCache &t, std::vector<Batch> &b, std::vector<Float3> &wa,
                 RtSceneBuilder &rtb, std::vector<std::string> &w)
        : resources(r), textures(t), batches(b), water(wa), rtBuilder(rtb), warnings(w) {}

    void Export(const Kv3 &node) {
        // Keep exact per-node batching & mesh-tint grouping for 100% parity with compare-map-data.py,
        // while preserving loaded models/meshes/materials/meshMeta across all world nodes.
        exportedMeshes.clear();
        grouped.clear();

        std::map<uint32_t, std::vector<MaterialOverride>> overrides;
        for (const Kv3 &o : node["m_materialOverrides"].arr) {
            MaterialOverride m;
            m.subSceneObject = uint32_t(o["m_nSubSceneObject"].Integer());
            m.drawCall = uint32_t(o["m_nDrawCallIndex"].Integer());
            m.material = o["m_pMaterial"].Str();
            if (const Kv3 *t = o.Find("m_vLinearTintColor"))
                m.tint = {float(t->At(0).Number(1)), float(t->At(1).Number(1)), float(t->At(2).Number(1)), 1.f};
            if (m.material.empty() && m.tint == Vec4{1, 1, 1, 1}) continue; // changes nothing
            overrides[uint32_t(o["m_nSceneObjectIndex"].Integer())].push_back(std::move(m));
        }
        static const std::vector<MaterialOverride> none;
        const auto &sceneObjects = node["m_sceneObjects"].arr;
        for (size_t index = 0; index < sceneObjects.size(); ++index) {
            const Kv3 &so = sceneObjects[index];
            const std::string &model = so["m_renderableModel"].Str();
            if (model.empty()) continue;
            auto data = Model(model);
            if (!data) continue;
            Vec4 tint = ToVec4(so["m_vTintColor"], {0, 0, 0, 0});
            if (tint == Vec4{0, 0, 0, 0}) tint = {1, 1, 1, 1};
            std::string skin = so["m_skin"].Str();
            if (skin == "0" || skin == "default") skin.clear();
            const auto it = overrides.find(uint32_t(index));
            LoadModelNodes(*data, FileStem(model), ToPlacement(so["m_vTransform"]), tint, skin, it == overrides.end() ? none : it->second);
        }
        for (const Kv3 &so : node["m_aggregateSceneObjects"].arr) {
            const std::string &model = so["m_renderableModel"].Str();
            if (model.empty()) continue;
            auto data = Model(model);
            if (!data) continue;
            if (!AggregateFragments(*data, so)) LoadModelNodes(*data, FileStem(model), Placement{}, {1, 1, 1, 1});
        }
    }

    void ClearCaches() {
        exportedMeshes.clear();
        grouped.clear();
        meshMeta.clear();
        materialKeys.clear();
        materials.clear();
        models.clear();
        meshes.clear();
        remapStamp.clear();
        remapStamp.shrink_to_fit();
        remapValue.clear();
        remapValue.shrink_to_fit();
    }

private:
    const PackageSet &resources;
    TextureCache &textures;
    std::vector<Batch> &batches;
    std::vector<Float3> &water;
    RtSceneBuilder &rtBuilder;
    std::vector<std::string> &warnings;
    std::map<std::string, std::vector<Primitive>> exportedMeshes;
    std::map<std::pair<std::string, Vec4>, int> materialKeys;
    std::vector<std::shared_ptr<Material>> materials;
    std::map<int64_t, size_t> grouped; // materialId*2+missingWeights -> batch index
    std::unordered_map<std::string, std::shared_ptr<ModelData>> models;
    std::unordered_map<std::string, std::shared_ptr<MeshData>> meshes;
    std::unordered_map<const MeshData *, CachedMeshMeta> meshMeta;
    // Flat generation-stamped vertex remap reused across every Emit() call (zero heap allocs).
    std::vector<uint32_t> remapStamp;
    std::vector<uint32_t> remapValue;
    uint32_t remapGen = 0;

    std::shared_ptr<ModelData> Model(const std::string &path) {
        auto it = models.find(path);
        if (it != models.end()) return it->second;
        std::shared_ptr<ModelData> m;
        std::vector<uint8_t> bytes;
        if (resources.Read(path, bytes)) {
            try {
                // Only decompress the lowest LOD embedded meshes (what MapCasters actually uses).
                m = std::make_shared<ModelData>(LoadModel(std::move(bytes), -2));
            } catch (const std::exception &e) {
                warnings.push_back("model " + path + ": " + e.what());
            }
        }
        models[path] = m;
        return m;
    }

    std::shared_ptr<MeshData> Mesh(const std::string &path) {
        auto it = meshes.find(path);
        if (it != meshes.end()) return it->second;
        std::shared_ptr<MeshData> m;
        std::vector<uint8_t> bytes;
        if (resources.Read(path, bytes)) {
            try {
                m = LoadMesh(std::move(bytes));
            } catch (const std::exception &e) {
                warnings.push_back("mesh " + path + ": " + e.what());
            }
        }
        meshes[path] = m;
        return m;
    }

    const CachedMeshMeta &MetaFor(const MeshData &mesh) {
        auto it = meshMeta.find(&mesh);
        if (it != meshMeta.end()) return it->second;
        CachedMeshMeta meta;
        for (const Kv3 &so : mesh.data["m_sceneObjects"].arr)
            for (const Kv3 &dc : so["m_drawCalls"].arr) meta.drawCalls.push_back(&dc);
        meta.streams.reserve(meta.drawCalls.size());
        std::vector<const VertexAttribute *> attrs;
        for (const Kv3 *dcPtr : meta.drawCalls) {
            const Kv3 &dc = *dcPtr;
            DrawCallStreams s;
            const Kv3 &prim = dc["m_nPrimitiveType"];
            s.isTriangles = prim.type == Kv3::Type::String ? prim.s == "RENDER_PRIM_TRIANGLES" : prim.Integer() == 5;
            s.ibIndex = dc["m_indexBuffer"]["m_hBuffer"].Integer(-1);
            s.baseVertex = dc["m_nBaseVertex"].Integer();
            s.startIndex = dc["m_nStartIndex"].Integer();
            s.indexCount = dc["m_nIndexCount"].Integer();
            for (const Kv3 &vbInfo : dc["m_vertexBuffers"].arr) {
                const int64_t index = vbInfo["m_hBuffer"].Integer(-1);
                if (index < 0 || size_t(index) >= mesh.vertexBuffers.size()) continue;
                const GpuBuffer &vb = mesh.vertexBuffers[size_t(index)];
                if (vb.count == 0) continue;
                attrs.clear();
                attrs.reserve(vb.attributes.size());
                for (const auto &a : vb.attributes) attrs.push_back(&a);
                std::stable_sort(attrs.begin(), attrs.end(), [](const VertexAttribute *a, const VertexAttribute *b) {
                    return a->semanticIndex != b->semanticIndex ? a->semanticIndex < b->semanticIndex : a->offset < b->offset;
                });
                for (const VertexAttribute *a : attrs) {
                    const int components = FormatComponents(a->format);
                    if (a->semantic == "POSITION") { s.position = &vb; s.positionAttr = a; }
                    else if (a->semantic == "NORMAL") { s.normal = &vb; s.normalAttr = a; }
                    else if (a->semantic == "TEXCOORD" && components == 2 && !s.uv) { s.uv = &vb; s.uvAttr = a; }
                    else if (a->semantic == "COLOR" && a->semanticIndex == 0 && components > 1 && !s.color) { s.color = &vb; s.colorAttr = a; }
                }
            }
            s.canPos = s.position && CanReadFloat3(*s.position, *s.positionAttr);
            s.canNormal = s.normal && CanReadNormals(*s.normal, *s.normalAttr);
            s.canUv = s.uv && CanReadFloat2(*s.uv, *s.uvAttr);
            s.canColor = s.color && CanReadFloat4(*s.color, *s.colorAttr);
            meta.streams.push_back(s);
        }
        return meshMeta.emplace(&mesh, std::move(meta)).first->second;
    }

    // Embedded meshes pair positionally with the LOD mask list (shorter list wins).
    size_t EmbeddedCount(const ModelData &m) const { return std::min(m.embedded.size(), m.lodMasks.size()); }

    static std::string OwnMaterial(const Kv3 &drawCall) {
        std::string path = drawCall["m_material"].Str();
        if (path.empty()) path = drawCall["m_pMaterial"].Str();
        return path;
    }

    int MaterialFor(const Kv3 &drawCall, const Vec4 &parentTint, const std::string *replacement = nullptr) {
        const std::string path = replacement ? *replacement : OwnMaterial(drawCall);
        Vec4 tint = parentTint;
        if (const Kv3 *dcTint = drawCall.Find("m_vTintColor")) {
            Vec4 t{float(dcTint->At(0).Number()), float(dcTint->At(1).Number()), float(dcTint->At(2).Number()), 1.f};
            if (const Kv3 *alpha = drawCall.Find("m_flAlpha")) t[3] = float(alpha->Number());
            for (int k = 0; k < 4; ++k) tint[k] *= t[k];
        }
        const auto key = std::make_pair(path, tint);
        if (const auto it = materialKeys.find(key); it != materialKeys.end()) return it->second;
        std::shared_ptr<Material> m;
        try {
            m = LoadMaterial(resources, path, tint);
        } catch (const std::exception &e) {
            warnings.push_back("material " + path + ": " + e.what());
        }
        if (!m) {
            warnings.push_back("missing caster material: " + path);
            materialKeys[key] = -1;
            return -1;
        }
        materials.push_back(m);
        const int id = int(materials.size() - 1);
        materialKeys[key] = id;
        return id;
    }

    // VRF GetSkinMaterialTable: each material of the default group maps to the one at the same
    // index in the named group. Empty when the group is missing or is the default one.
    static std::map<std::string, std::string> SkinTable(const ModelData &model, const std::string &skin) {
        std::map<std::string, std::string> table;
        if (skin.empty()) return table;
        const auto &groups = model.data["m_materialGroups"].arr;
        size_t index = 0;
        while (index < groups.size() && groups[index]["m_name"].Str() != skin) ++index;
        if (index == 0 || index >= groups.size()) return table;
        const auto &from = groups[0]["m_materials"].arr, &to = groups[index]["m_materials"].arr;
        for (size_t k = 0; k < std::min(from.size(), to.size()); ++k) table[from[k].Str()] = to[k].Str();
        return table;
    }

    void LoadModelNodes(const ModelData &model, const std::string &name, const Placement &placement, const Vec4 &tint,
                        const std::string &skin = {}, const std::vector<MaterialOverride> &overrides = {}) {
        const int lod = model.LowestLod();
        const auto skinTable = SkinTable(model, skin);
        struct Entry {
            std::shared_ptr<MeshData> mesh;
            std::string name;
            int meshIndex;
        };
        std::vector<Entry> list;
        for (size_t k = 0; k < EmbeddedCount(model); ++k)
            if (model.InLod(model.embedded[k].meshIndex, lod) && model.embedded[k].mesh)
                list.push_back({model.embedded[k].mesh, name + "." + model.embedded[k].name, model.embedded[k].meshIndex});
        for (size_t k = 0; k < model.refMeshes.size(); ++k) {
            if (model.refMeshes[k].empty() || !model.InLod(int(k), lod)) continue;
            auto mesh = Mesh(model.refMeshes[k]);
            if (mesh) list.push_back({mesh, FileStem(model.refMeshes[k]), int(k)});
        }
        for (const Entry &entry : list) {
            if (entry.mesh->data["m_sceneObjects"].arr.empty()) continue;
            const auto &drawCalls = MetaFor(*entry.mesh).drawCalls;
            // A skinned or overridden mesh is cached under its own key. The key holds the materials
            // the skin resolves to (two models can share a mesh and a skin name but map it to
            // different materials) and the full override paths and tints, so nothing collides.
            std::string meshName = entry.name;
            if (!skinTable.empty())
                for (size_t d = 0; d < drawCalls.size(); ++d) {
                    const auto skinned = skinTable.find(OwnMaterial(*drawCalls[d]));
                    if (skinned != skinTable.end()) meshName += "|" + std::to_string(d) + "~" + skinned->second;
                }
            for (const MaterialOverride &o : overrides) {
                if (o.drawCall != MaterialOverride::kAllDrawCalls && int64_t(o.subSceneObject) != entry.meshIndex) continue;
                meshName += "|" + (o.drawCall == MaterialOverride::kAllDrawCalls ? std::string("*") : std::to_string(o.drawCall)) + "=" +
                            o.material + "*" + std::to_string(o.tint[0]) + "," + std::to_string(o.tint[1]) + "," + std::to_string(o.tint[2]);
            }
            auto it = exportedMeshes.find(meshName);
            if (it == exportedMeshes.end()) {
                std::vector<Primitive> prims;
                prims.reserve(drawCalls.size());
                for (size_t d = 0; d < drawCalls.size(); ++d) {
                    const OverrideHit hit = FindOverride(overrides, entry.meshIndex, d);
                    const std::string *replacement = hit.material;
                    if (!replacement && !skinTable.empty()) {
                        const auto skinned = skinTable.find(OwnMaterial(*drawCalls[d]));
                        if (skinned != skinTable.end()) replacement = &skinned->second;
                    }
                    Vec4 drawTint = tint;
                    for (int k = 0; k < 3; ++k) drawTint[k] *= hit.tint[k];
                    prims.push_back({entry.mesh, d, MaterialFor(*drawCalls[d], drawTint, replacement)});
                }
                it = exportedMeshes.emplace(meshName, std::move(prims)).first;
            }
            for (const Primitive &p : it->second) Emit(p, placement);
        }
    }

    bool AggregateFragments(const ModelData &model, const Kv3 &so) {
        std::shared_ptr<MeshData> mesh;
        if (EmbeddedCount(model) > 0) {
            if (EmbeddedCount(model) > 1) {
                warnings.push_back("aggregate model with several embedded meshes left out");
                return true;
            }
            mesh = model.embedded[0].mesh;
        } else {
            std::vector<std::string> refs;
            for (size_t k = 0; k < model.refMeshes.size(); ++k)
                if (!model.refMeshes[k].empty() && model.InLod(int(k), model.LowestLod())) refs.push_back(model.refMeshes[k]);
            if (refs.empty()) return true;
            if (refs.size() > 1) {
                warnings.push_back("aggregate model with several referenced meshes left out");
                return true;
            }
            mesh = Mesh(refs[0]);
            if (!mesh) return false;
        }
        if (!mesh) return false;
        const auto &fragments = so["m_aggregateMeshes"].arr;
        if (!fragments.empty() && !fragments[0].Find("m_nDrawCallIndex")) return false;
        const auto &drawCalls = MetaFor(*mesh).drawCalls;
        const auto &transforms = so["m_fragmentTransforms"].arr;
        size_t transformIndex = 0;
        for (const Kv3 &f : fragments) {
            const int64_t dc = f["m_nDrawCallIndex"].Integer(-1);
            Placement placement;
            if (f["m_bHasTransform"].type == Kv3::Type::Bool ? f["m_bHasTransform"].b : f["m_bHasTransform"].Integer() != 0) {
                if (transformIndex >= transforms.size()) throw MapDataError("missing fragment transform");
                placement = ToPlacement(transforms[transformIndex++]);
                if (placement.Determinant() == 0.f) continue;
            }
            if (dc < 0 || size_t(dc) >= drawCalls.size()) throw MapDataError("invalid fragment draw call");
            Vec4 tint{1, 1, 1, 1};
            if (const Kv3 *t = f.Find("m_vTintColor"))
                tint = {float(t->At(0).Number()) / 255.f, float(t->At(1).Number()) / 255.f, float(t->At(2).Number()) / 255.f, 1.f};
            Emit({mesh, size_t(dc), MaterialFor(*drawCalls[size_t(dc)], tint)}, placement);
        }
        return true;
    }

    void Emit(const Primitive &p, const Placement &placement) {
        if (p.material < 0) return;
        const Material &m = *materials[size_t(p.material)];
        const CachedMeshMeta &meta = MetaFor(*p.mesh);
        const DrawCallStreams &s = meta.streams[p.drawCall];
        if (!s.isTriangles) {
            warnings.push_back("non-triangle draw call left out: " + m.name);
            return;
        }
        if (ContainsNoCase(m.shader, "water")) {
            EmitWater(p, placement, s);
            const uint16_t rtMat = rtBuilder.InternMaterial(p.material, m, kRtClearGlassWater, 0.f, 0, 0, false, false, nullptr);
            rtBuilder.EmitDraw(p, placement, s, kRtClearGlassWater, rtMat, false);
            return;
        }
        if (m.isClearGlass) {
            const uint16_t rtMat = rtBuilder.InternMaterial(p.material, m, kRtClearGlassWater, 0.f,
                                                            int(m.Int("g_nTextureAddressModeU")), int(m.Int("g_nTextureAddressModeV")),
                                                            false, false, nullptr);
            rtBuilder.EmitDraw(p, placement, s, kRtClearGlassWater, rtMat, false);
            return;
        }
        bool foliage = false, blockerShader = false;
        const bool shaderAllowed = AllowedShader(m.shader, foliage, blockerShader);
        const float emissivePeak = std::max({m.emissiveHdr[0], m.emissiveHdr[1], m.emissiveHdr[2]});
        if (m.noShadow && m.selfIllum && emissivePeak > 0.01f && !m.overlay) {
            const uint16_t rtMat = rtBuilder.InternMaterial(p.material, m, kRtEmissiveOnly, 0.f,
                                                            int(m.Int("g_nTextureAddressModeU")), int(m.Int("g_nTextureAddressModeV")),
                                                            false, false, nullptr);
            rtBuilder.EmitDraw(p, placement, s, kRtEmissiveOnly, rtMat, false);
            return;
        }
        if (!shaderAllowed) return;
        const bool blocker = blockerShader && ContainsNoCase(m.name, "blocklight");
        if (blockerShader && !blocker) return;
        const bool cutout = m.Int("F_ALPHA_TEST") == 1;
        const bool stained = !cutout && ContainsNoCase(m.name, "stained") && ContainsNoCase(m.name, "glass");
        if (m.Int("F_DO_NOT_CAST_SHADOWS") != 0) return;
        if (m.Int("F_OVERLAY") != 0 || m.Int("F_TRANSLUCENT") != 0 || m.Int("F_ADDITIVE_BLEND") != 0 || m.blend) return;

        const bool missingWeights = m.Int("F_VERTEX_ANIMATION") != 0 && !s.color;
        const int64_t key = int64_t(p.material) * 2 + (missingWeights ? 1 : 0);
        auto found = grouped.find(key);
        if (found == grouped.end()) {
            batches.push_back(CreateBatch(m, foliage, blocker, cutout, stained, missingWeights));
            found = grouped.emplace(key, batches.size() - 1).first;
        }
        Batch &b = batches[found->second];
        if (b.dropped) return;
        // Valve's own flag for a thin sheet that light passes through (cloth tarps, awnings).
        b.transmissive = m.Int("F_TRANSMISSIVE_BACKFACE_NDOTL") != 0;

        if (!s.position) { warnings.push_back("draw call without positions: " + m.name); return; }
        if (!s.canPos) { warnings.push_back("unsupported position format: " + m.name); return; }
        const uint32_t posCount = s.position->count;
        const bool useOverlay = m.overlay && s.canNormal && s.normal->count == posCount;
        const bool textured = b.cutoff > 0 || b.stained || cutout;
        if (textured && (!s.canUv || s.uv->count != posCount)) {
            warnings.push_back("textured caster without usable UVs left out: " + m.name);
            return;
        }
        const bool hasColors = s.canColor && s.color->count == posCount;
        if ((b.animation[0] > 0 || b.animation[4] > 0) && !hasColors) {
            warnings.push_back("animated foliage without weights kept static: " + m.name);
            b.animation[0] = b.animation[4] = 0;
        }

        // Emit into the MVMCAST8 RT PBR partition alongside the legacy MVMCAST7 batch.
        const bool isAnimFoliage = (b.animation[0] > 0.f || b.animation[4] > 0.f);
        // Window panes (parallax glass and backlit glass sheets) are drawn opaque, but the rooms
        // behind them are lit through them.
        const bool glassSurface = ContainsNoCase(m.surfaceProp, "glass") || ContainsNoCase(m.name, "glass") ||
                                  ContainsNoCase(m.name, "window");
        const bool lightPane = !b.stained && !blocker && !isAnimFoliage && b.cutoff <= 0.f && glassSurface &&
                               (m.shader == "csgo_simple_3layer_parallax.vfx" || b.transmissive);
        const RtCat rtCat = b.stained ? kRtStainedGlass
                          : isAnimFoliage ? kRtAnimFoliage
                          : (b.cutoff > 0.f || lightPane ? kRtStaticCutout : kRtStaticOpaque);
        const uint16_t rtMat = rtBuilder.InternMaterial(p.material, m, rtCat,
                                                        lightPane ? RtLighting::RT_MAT_CUTOFF_LIGHT_PANE : b.cutoff,
                                                        b.addressU, b.addressV, blocker, b.transmissive,
                                                        isAnimFoliage ? b.animation : nullptr);
        const std::vector<uint8_t> *trimAlpha = (b.cutoff > 0.f && b.width > 0 && b.height > 0) ? &b.alpha : nullptr;
        rtBuilder.EmitDraw(p, placement, s, rtCat, rtMat, useOverlay, trimAlpha, b.width, b.height, b.cutoff, b.addressU, b.addressV);

        if (s.ibIndex < 0 || size_t(s.ibIndex) >= p.mesh->indexBuffers.size()) throw MapDataError("invalid index buffer");
        const GpuBuffer &ib = p.mesh->indexBuffers[size_t(s.ibIndex)];
        const int64_t baseVertex = s.baseVertex, start = s.startIndex, count = s.indexCount;
        if (start < 0 || count < 0 || (ib.stride != 2 && ib.stride != 4) || size_t(start + count) * ib.stride > ib.data.size())
            throw MapDataError("invalid index range");
        if (count % 3) throw MapDataError("invalid index count");

        // Flat generation-stamped remap avoids per-draw-call unordered_map and decodes ONLY
        // vertices referenced by this draw call (O(indexCount) instead of O(vb.count)).
        if (remapStamp.size() < posCount) {
            remapStamp.resize(posCount, 0);
            remapValue.resize(posCount, 0);
        }
        if (++remapGen == 0) {
            std::fill(remapStamp.begin(), remapStamp.end(), 0);
            remapGen = 1;
        }
        b.indices.reserve(b.indices.size() + size_t(count));
        const bool fullVerts = b.fullVertices;
        const bool readColors = fullVerts && hasColors;
        const uint8_t *ibData = ib.data.data();
        const bool stride4 = ib.stride == 4;
        constexpr double overlayOffset = double(0.01f / 0.0254f) / 0.0254;
        for (int64_t i = 0; i < count; ++i) {
            int64_t vertex;
            if (stride4) {
                int32_t v;
                std::memcpy(&v, ibData + size_t(start + i) * 4, 4);
                vertex = int64_t(int32_t(uint32_t(v) + uint32_t(baseVertex)));
            } else {
                uint16_t v;
                std::memcpy(&v, ibData + size_t(start + i) * 2, 2);
                vertex = baseVertex + v;
            }
            if (vertex < 0 || size_t(vertex) >= posCount) throw MapDataError("invalid visual index");
            const uint32_t vi = uint32_t(vertex);
            if (remapStamp[vi] != remapGen) {
                remapStamp[vi] = remapGen;
                Float3 pos = ReadFloat3At(*s.position, *s.positionAttr, vi);
                if (useOverlay) {
                    const Float3 n = ReadNormalAt(*s.normal, *s.normalAttr, vi, true);
                    for (int c = 0; c < 3; ++c) pos[size_t(c)] = float(pos[size_t(c)] + n[size_t(c)] * overlayOffset);
                }
                const Float3 w = placement.Apply(pos);
                if (fullVerts) {
                    remapValue[vi] = uint32_t(b.vertices.size() / 8);
                    const std::array<float, 2> uvVal = textured ? ReadFloat2At(*s.uv, *s.uvAttr, vi) : std::array<float, 2>{0.f, 0.f};
                    float w0 = 0.f, w1 = 0.f, w2 = 0.f;
                    if (readColors) {
                        const std::array<float, 4> col = ReadFloat4At(*s.color, *s.colorAttr, vi);
                        w0 = std::isnan(col[0]) ? 0.f : std::clamp(col[0], 0.f, 1.f);
                        w1 = std::isnan(col[1]) ? 0.f : std::clamp(col[1], 0.f, 1.f);
                        w2 = std::isnan(col[2]) ? 0.f : std::clamp(col[2], 0.f, 1.f);
                    }
                    const float packed[8] = {w[0], w[1], w[2], uvVal[0], uvVal[1], w0, w1, w2};
                    b.vertices.insert(b.vertices.end(), packed, packed + 8);
                } else {
                    remapValue[vi] = uint32_t(b.rigidVerts.size());
                    b.rigidVerts.push_back(w);
                    if (textured) {
                        const std::array<float, 2> uvVal = ReadFloat2At(*s.uv, *s.uvAttr, vi);
                        if (!std::isfinite(uvVal[0]) || std::fabs(uvVal[0]) > 100000 ||
                            !std::isfinite(uvVal[1]) || std::fabs(uvVal[1]) > 100000)
                            b.invalidValue = true;
                    }
                }
            }
            b.indices.push_back(remapValue[vi]);
        }
    }

    // WATER SURFACES (CS2's water shaders) cast nothing, but the coatings and the relighting must know
    // where water lies: snow and sand are not laid over it, and it keeps the game's own shading. Only
    // the triangles' world positions are kept.
    void EmitWater(const Primitive &p, const Placement &placement, const DrawCallStreams &s) {
        if (!s.canPos) return;
        const uint32_t posCount = s.position->count;
        if (s.ibIndex < 0 || size_t(s.ibIndex) >= p.mesh->indexBuffers.size()) return;
        const GpuBuffer &ib = p.mesh->indexBuffers[size_t(s.ibIndex)];
        const int64_t baseVertex = s.baseVertex, start = s.startIndex, count = s.indexCount;
        if (start < 0 || count < 0 || count % 3 || (ib.stride != 2 && ib.stride != 4) || size_t(start + count) * ib.stride > ib.data.size()) return;
        std::vector<Float3> tris;
        tris.reserve(size_t(count));
        for (int64_t i = 0; i < count; ++i) {
            int64_t vertex;
            if (ib.stride == 4) {
                int32_t v;
                std::memcpy(&v, ib.data.data() + size_t(start + i) * 4, 4);
                vertex = int64_t(int32_t(uint32_t(v) + uint32_t(baseVertex)));
            } else {
                uint16_t v;
                std::memcpy(&v, ib.data.data() + size_t(start + i) * 2, 2);
                vertex = baseVertex + v;
            }
            if (vertex < 0 || size_t(vertex) >= posCount) return;
            const Float3 w = placement.Apply(ReadFloat3At(*s.position, *s.positionAttr, uint32_t(vertex)));
            if (!std::isfinite(w[0]) || !std::isfinite(w[1]) || !std::isfinite(w[2]) ||
                std::fabs(w[0]) > 100000 || std::fabs(w[1]) > 100000 || std::fabs(w[2]) > 100000) return;
            tris.push_back(w);
        }
        if (water.size() + tris.size() > size_t(kWaterTrianglesMax) * 3) {
            warnings.push_back("water surfaces beyond the limit left out");
            return;
        }
        water.insert(water.end(), tris.begin(), tris.end());
    }

    Batch CreateBatch(const Material &m, bool foliage, bool blocker, bool cutout, bool stained, bool missingWeights) {
        Batch b;
        b.material = m.name;
        b.addressU = int(m.Int("g_nTextureAddressModeU"));
        b.addressV = int(m.Int("g_nTextureAddressModeV"));
        if (b.addressU < 0 || b.addressU > 4 || b.addressV < 0 || b.addressV > 4) {
            warnings.push_back("invalid texture addressing, using wrap: " + m.name);
            b.addressU = b.addressV = 0;
        }
        // Only decode full RGBA when cutout/stained needs the pixel buffer; opaque materials use
        // selective mip-0 BC block AverageColor (0 bytes RGBA, bit-identical).
        std::shared_ptr<Image> base;
        if (cutout || (stained && (m.emissiveTexture.empty() || m.Int("F_SELF_ILLUM") != 1))) {
            base = m.baseTexture.empty() ? nullptr : textures.Get(m.baseTexture);
        }
        if (blocker) {
            b.albedo = 0x404040;
        } else {
            std::array<double, 3> c{m.factor[0], m.factor[1], m.factor[2]};
            if (base) {
                const auto avg = AverageColor(*base);
                textures.avgColors.emplace(m.baseTexture, avg);
                for (int i = 0; i < 3; ++i) c[size_t(i)] *= avg[size_t(i)];
            } else if (!m.baseTexture.empty() && !cutout) {
                const auto avg = textures.GetAverageColor(m.baseTexture);
                for (int i = 0; i < 3; ++i) c[size_t(i)] *= avg[size_t(i)];
            } else {
                for (double &v : c) v *= .5;
            }
            b.albedo = PackAlbedo(c);
        }
        const int64_t variant = m.Int("F_VERTEX_ANIMATION");
        if (variant == 1 && !foliage) {
            warnings.push_back("vertex animation on non-foliage shader kept static: " + m.name);
        } else if (variant == 1) {
            static const char *names[8] = {"g_flSwayAmount", "g_flSwaySpeed", "g_flSwayNoiseScale", "g_flSwayFalloff",
                                           "g_flFlutterAmount", "g_flFlutterSpeed", "g_flFlutterNoiseScale", "g_flFlutterFalloff"};
            bool valid = true;
            float values[8];
            for (int i = 0; i < 8; ++i) {
                const auto it = m.floats.find(names[i]);
                valid &= it != m.floats.end() && !std::isnan(it->second) && it->second >= 0 && it->second <= 100;
                values[i] = valid ? it->second : 0;
            }
            const auto noise = std::find_if(m.textures.begin(), m.textures.end(), [](const auto &t) { return t.first == "g_tNoiseMap"; });
            valid &= noise != m.textures.end() && FileNameView(noise->second) == "perlin_a_z000_tga_8c53a467.vtex";
            if (!valid) warnings.push_back("foliage sway parameters unsupported, kept static: " + m.name);
            else std::copy(values, values + 8, b.animation);
            b.missingWeights = missingWeights;
            if (missingWeights) b.animation[0] = b.animation[4] = 0;
        }
        // Other animation variants (cloth, flags) stay static casters, as they always have.
        if (cutout) {
            if (!base) {
                warnings.push_back("cutout without colour texture treated as opaque: " + m.name);
            } else if (base->width > 8192 || base->height > 8192) {
                warnings.push_back("oversized cutout texture treated as opaque: " + m.name);
            } else {
                b.cutoff = m.cutoff;
                b.width = base->width;
                b.height = base->height;
                b.alpha.resize(size_t(b.width) * b.height);
                bool solid = true;
                for (size_t i = 0; i < b.alpha.size(); ++i) {
                    b.alpha[i] = base->rgba[i * 4 + 3];
                    solid &= b.alpha[i] == 255;
                }
                if (solid) {
                    b.cutoff = 0;
                    b.width = b.height = 1;
                    b.alpha.assign(1, 255);
                }
            }
        }
        if (stained) {
            const std::string &path = !m.emissiveTexture.empty() && m.Int("F_SELF_ILLUM") == 1 ? m.emissiveTexture : m.baseTexture;
            std::shared_ptr<Image> image = (path == m.baseTexture && base) ? base : (path.empty() ? nullptr : textures.Get(path));
            if (!image) {
                warnings.push_back("stained glass without a colour texture left opaque: " + m.name);
            } else {
                b.stained = true;
                b.color = ResizeColor(*image, b.colorWidth, b.colorHeight);
            }
        }
        b.fullVertices = b.cutoff > 0 || b.animation[0] > 0 || b.animation[4] > 0 || b.stained;
        return b;
    }
};

} // namespace

std::vector<uint8_t> BuildVisualCasters(const Vpk &package, const PackageSet &resources, CasterStats &stats,
                                        std::vector<std::string> &warnings, const CasterProgress &progress) {
    static_assert(sizeof(Float3) == 12, "Float3 layout");
    std::vector<Batch> batches;
    std::vector<Float3> water;
    TextureCache textures{resources, warnings, {}, {}};
    RtSceneBuilder rtBuilder(resources, textures, warnings);
    const auto nodes = package.List("vwnod_c");
    if (nodes.empty()) throw MapDataError("no world nodes in map package");
    {
        NodeExporter exporter(resources, textures, batches, water, rtBuilder, warnings);
        for (size_t n = 0; n < nodes.size(); ++n) {
            if (progress.cancel && progress.cancel->load()) throw MapDataError("cancelled");
            if (progress.report) progress.report("Reading world nodes " + std::to_string(n + 1) + "/" + std::to_string(nodes.size()));
            std::vector<uint8_t> bytes;
            package.ReadLower(nodes[n], bytes);
            const Kv3 node = ResourceView(bytes.data(), bytes.size()).Kv3Block("DATA");
            exporter.Export(node);
        }
        exporter.ClearCaches();
    }
    // Release up to 256 MiB RGBA texture cache immediately before rigid deduplication & serialization.
    textures.Clear();
    rtBuilder.Finalize();

    // Validation (former converter bounds); offending batches are left out, not the map.
    for (Batch &b : batches) {
        const size_t vc = b.VertexCount();
        const bool separate = b.cutoff > 0 || b.animation[0] > 0 || b.animation[4] > 0 || b.stained;
        // Opaque materials merge into one rigid mesh, so use its global limits here.
        // Applying the smaller cutout-batch limit drops entire walls on community maps.
        bool bad = b.invalidValue || vc < 3 || vc > (separate ? 2000000 : kVisualCasterMaxVertices) ||
                   b.indices.size() > (separate ? 6000000 : kVisualCasterMaxIndices) ||
                   std::isnan(b.cutoff) || b.cutoff < 0 || b.cutoff > 1;
        if (!bad) {
            if (b.fullVertices) {
                for (float v : b.vertices)
                    if (!std::isfinite(v) || std::fabs(v) > 100000) { bad = true; break; }
            } else {
                for (const Float3 &p : b.rigidVerts)
                    if (!std::isfinite(p[0]) || std::fabs(p[0]) > 100000 ||
                        !std::isfinite(p[1]) || std::fabs(p[1]) > 100000 ||
                        !std::isfinite(p[2]) || std::fabs(p[2]) > 100000) { bad = true; break; }
            }
        }
        if (bad && vc > 0) warnings.push_back("caster batch outside runtime bounds left out: " + b.material);
        b.dropped = bad;
    }
    batches.erase(std::remove_if(batches.begin(), batches.end(), [](const Batch &b) { return b.dropped; }), batches.end());
    if (batches.size() > 4096) throw MapDataError("too many visual materials");

    size_t estRigidVerts = 0, estRigidIndices = 0;
    for (const Batch &b : batches) {
        if (b.cutoff > 0 || b.animation[0] > 0 || b.animation[4] > 0) continue;
        estRigidVerts += b.VertexCount();
        estRigidIndices += b.indices.size();
    }

    OccluderBuilder rigid;
    rigid.Reserve(std::min<size_t>(estRigidVerts, kVisualCasterMaxVertices), estRigidIndices);
    std::vector<uint32_t> rigidAlbedo;
    rigidAlbedo.reserve(estRigidIndices / 3);
    std::vector<Batch *> cutouts, stained;
    std::vector<uint32_t> remap;
    uint64_t bytes = 0;
    for (Batch &b : batches) {
        stats.triangles += b.indices.size() / 3;
        if (b.cutoff > 0 || b.animation[0] > 0 || b.animation[4] > 0) {
            cutouts.push_back(&b);
            bytes += b.vertices.size() * 4 + b.indices.size() * 4 + b.alpha.size();
            continue;
        }
        const size_t vc = b.VertexCount();
        remap.resize(vc);
        if (b.fullVertices) {
            for (size_t v = 0; v < vc; ++v)
                remap[v] = rigid.FindOrInsert({b.vertices[v * 8], b.vertices[v * 8 + 1], b.vertices[v * 8 + 2]});
        } else {
            for (size_t v = 0; v < vc; ++v) remap[v] = rigid.FindOrInsert(b.rigidVerts[v]);
        }
        for (uint32_t i : b.indices) rigid.indices.push_back(remap[i]);
        rigidAlbedo.insert(rigidAlbedo.end(), b.indices.size() / 3, b.albedo | (b.transmissive ? kRigidTransmissive : 0u));
        if (b.stained) {
            stained.push_back(&b);
            bytes += vc * 20 + b.indices.size() * 4 + b.color.size();
        } else {
            // Free merged opaque batch geometry immediately to keep extraction peak RAM low.
            b.rigidVerts.clear(); b.rigidVerts.shrink_to_fit();
            b.vertices.clear(); b.vertices.shrink_to_fit();
            b.indices.clear(); b.indices.shrink_to_fit();
        }
    }
    remap.clear();
    remap.shrink_to_fit();
    rigid.ClearLookup(); // Free open-addressing vertex hash table before allocating output buffer.

    bytes += rigid.vertices.size() * 12 + rigid.indices.size() * 4 + rigidAlbedo.size() * 4;
    if (rigid.vertices.size() < 3 || rigid.vertices.size() > kVisualCasterMaxVertices || rigid.indices.size() > kVisualCasterMaxIndices || bytes > kVisualCasterMemoryLimit)
        throw MapDataError("render geometry exceeds runtime bounds: " + std::to_string(bytes) + " bytes, " +
                           std::to_string(rigid.vertices.size()) + " vertices, " + std::to_string(rigid.indices.size()) + " indices");

    // Trim RT textures if combined V7 + RT payload would exceed kVisualCasterMemoryLimit.
    if (bytes < kVisualCasterMemoryLimit) rtBuilder.DropTexturesToFit(kVisualCasterMemoryLimit - bytes);
    const uint64_t rtBytes = rtBuilder.PayloadBytes();
    const bool writeV8 = (bytes + rtBytes <= kVisualCasterMemoryLimit);
    if (!writeV8) warnings.push_back("MVMCAST8 RT extension exceeded 1 GiB budget; falling back to MVMCAST7");

    // Pre-compute exact serialized byte count to eliminate ByteWriter reallocation doubling.
    size_t outBytes = 8 + 4 * 4 + rigid.vertices.size() * 12 + rigid.indices.size() * 4 + rigidAlbedo.size() * 4;
    for (const Batch *b : cutouts)
        outBytes += 16 + 4 + sizeof(b->animation) + 12 + b->vertices.size() * 4 + b->indices.size() * 4 + b->alpha.size();
    outBytes += 4;
    for (const Batch *b : stained)
        outBytes += 16 + (b->vertices.size() / 8) * 20 + b->indices.size() * 4 + b->color.size();
    outBytes += 4 + water.size() * 12;
    if (writeV8) outBytes += size_t(rtBytes);

    ByteWriter w;
    w.Reserve(outBytes);
    w.Bytes(writeV8 ? "MVMCAST8" : "MVMCAST7", 8);
    w.Put(int32_t(cutouts.size()));
    w.Put(int32_t(1));
    w.Put(int32_t(rigid.vertices.size()));
    w.Put(int32_t(rigid.indices.size()));
    w.Bytes(rigid.vertices.data(), rigid.vertices.size() * 12);
    w.Bytes(rigid.indices.data(), rigid.indices.size() * 4);
    w.Bytes(rigidAlbedo.data(), rigidAlbedo.size() * 4);
    for (Batch *b : cutouts) {
        w.Put(int32_t(b->vertices.size() / 8));
        w.Put(int32_t(b->indices.size()));
        w.Put(int32_t(b->width));
        w.Put(int32_t(b->height));
        w.Put(b->cutoff);
        w.Bytes(b->animation, sizeof b->animation);
        w.Put(int32_t(b->addressU));
        w.Put(int32_t(b->addressV));
        w.Put(b->albedo);
        w.Bytes(b->vertices.data(), b->vertices.size() * 4);
        w.Bytes(b->indices.data(), b->indices.size() * 4);
        w.Bytes(b->alpha.data(), b->alpha.size());
        b->vertices.clear(); b->vertices.shrink_to_fit();
        b->indices.clear(); b->indices.shrink_to_fit();
        b->alpha.clear(); b->alpha.shrink_to_fit();
    }
    w.Put(int32_t(stained.size()));
    for (Batch *b : stained) {
        w.Put(int32_t(b->vertices.size() / 8));
        w.Put(int32_t(b->indices.size()));
        w.Put(int32_t(b->colorWidth));
        w.Put(int32_t(b->colorHeight));
        for (size_t v = 0; v < b->vertices.size() / 8; ++v) w.Bytes(&b->vertices[v * 8], 20);
        w.Bytes(b->indices.data(), b->indices.size() * 4);
        w.Bytes(b->color.data(), b->color.size());
        b->vertices.clear(); b->vertices.shrink_to_fit();
        b->indices.clear(); b->indices.shrink_to_fit();
        b->color.clear(); b->color.shrink_to_fit();
    }
    w.Put(int32_t(water.size() / 3));
    w.Bytes(water.data(), water.size() * 12);
    if (writeV8) rtBuilder.WriteTo(w);

    stats.batches = batches.size();
    stats.cutoutBatches = cutouts.size();
    stats.stainedGlassBatches = stained.size();
    stats.waterTriangles = water.size() / 3;
    stats.rigidVertices = rigid.vertices.size();
    stats.rigidTriangles = rigid.indices.size() / 3;
    stats.rtMaterials = writeV8 ? rtBuilder.materials.size() : 0;
    stats.rtBlendMaterials = writeV8 ? rtBuilder.blendMeta.size() : 0;
    stats.rtTextures = writeV8 ? rtBuilder.textures.size() : 0;
    stats.rtGlassTriangles = writeV8 ? (rtBuilder.partitions[kRtStainedGlass].triMaterialIds.size() +
                                        rtBuilder.partitions[kRtClearGlassWater].triMaterialIds.size()) : 0;
    stats.rtEmissiveTriangles = writeV8 ? rtBuilder.partitions[kRtEmissiveOnly].triMaterialIds.size() : 0;
    stats.bytes = bytes + (writeV8 ? rtBytes : 0);
    BoundsOf(rigid.vertices, stats.low, stats.high);
    return std::move(w.out);
}

} // namespace Filmmaker::MapData
