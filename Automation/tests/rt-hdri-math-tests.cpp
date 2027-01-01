#include "../../AfxHookSource2/Filmmaker/RtLighting/RtHdriMath.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace Filmmaker::RtLighting;

namespace {

int g_failures = 0;

void Check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

bool Near(float a, float b, float eps) {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

float Halton(uint32_t idx, uint32_t base) {
    float f = 1.0f;
    float r = 0.0f;
    while (idx > 0u) {
        f /= float(base);
        r += f * float(idx % base);
        idx /= base;
    }
    return r;
}

// Helper to append little-endian scalars/strings when synthesizing binary OpenEXR v2 test files.
void PushU8(std::vector<uint8_t>& b, uint8_t v) { b.push_back(v); }
void PushU16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(uint8_t(v & 0xFFu));
    b.push_back(uint8_t((v >> 8u) & 0xFFu));
}
void PushU32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(uint8_t((v >> (i * 8)) & 0xFFu));
}
void PushU64(std::vector<uint8_t>& b, uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(uint8_t((v >> (i * 8)) & 0xFFu));
}
void PushI32(std::vector<uint8_t>& b, int32_t v) { PushU32(b, uint32_t(v)); }
void PushF32(std::vector<uint8_t>& b, float v) {
    uint32_t u = 0u;
    std::memcpy(&u, &v, 4u);
    PushU32(b, u);
}
void PushCStr(std::vector<uint8_t>& b, const char* s) {
    while (*s) b.push_back(uint8_t(*s++));
    b.push_back(0u);
}

// Wraps raw bytes in a valid RFC 1950 zlib stream using uncompressed DEFLATE stored blocks (BTYPE=00),
// exercising our zlib header, Adler-32 / block parser, predictor, and byte de-interleave end-to-end.
std::vector<uint8_t> WrapZlibStored(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> z;
    z.push_back(0x78u); // CMF: DEFLATE, 32K window
    z.push_back(0x01u); // FLG: no dict, check bits valid (0x7801 % 31 == 0)

    size_t pos = 0u;
    while (pos < raw.size() || raw.empty()) {
        const size_t chunk = std::min<size_t>(raw.size() - pos, 65535u);
        const bool isFinal = (pos + chunk >= raw.size());
        z.push_back(isFinal ? 0x01u : 0x00u); // BFINAL + BTYPE=00 (stored)
        const uint16_t len = uint16_t(chunk);
        const uint16_t nlen = uint16_t(~len);
        PushU16(z, len);
        PushU16(z, nlen);
        z.insert(z.end(), raw.begin() + ptrdiff_t(pos), raw.begin() + ptrdiff_t(pos + chunk));
        pos += chunk;
        if (isFinal) break;
    }

    // Adler-32 trailer (big-endian)
    uint32_t s1 = 1u, s2 = 0u;
    for (uint8_t v : raw) {
        s1 = (s1 + v) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    const uint32_t adler = (s2 << 16u) | s1;
    z.push_back(uint8_t((adler >> 24u) & 0xFFu));
    z.push_back(uint8_t((adler >> 16u) & 0xFFu));
    z.push_back(uint8_t((adler >> 8u) & 0xFFu));
    z.push_back(uint8_t(adler & 0xFFu));
    return z;
}

// Forward EXR byte-interleave + delta predictor (exact inverse of RtExrUnpredictAndInterleave).
std::vector<uint8_t> ExrForwardInterleavePredict(const std::vector<uint8_t>& raw) {
    const size_t n = raw.size();
    std::vector<uint8_t> tmp(n, 0u);
    const size_t half = (n + 1u) / 2u;
    size_t t1 = 0u, t2 = half;
    for (size_t i = 0u; i < n; ++i) {
        if ((i & 1u) == 0u) tmp[t1++] = raw[i];
        else tmp[t2++] = raw[i];
    }
    std::vector<uint8_t> pred(n, 0u);
    if (n > 0u) {
        pred[0] = tmp[0];
        for (size_t i = 1u; i < n; ++i) {
            const int d = int(tmp[i]) - int(tmp[i - 1u]) + 128;
            pred[i] = uint8_t(d & 0xFF);
        }
    }
    return pred;
}

// Synthesizes a valid OpenEXR v2 scanline image (BGR channel order, NONE / ZIPS / PIZ header).
std::vector<uint8_t> BuildSyntheticExr(
    uint32_t width, uint32_t height, uint8_t compression, uint32_t pixelType,
    const std::vector<float>& rgba)
{
    std::vector<uint8_t> buf;
    PushU32(buf, 20000630u); // OpenEXR magic
    PushU32(buf, 2u);        // Version 2, single-part scanline

    // Attribute: channels ("chlist") - sorted alphabetically: B, G, R
    {
        PushCStr(buf, "channels");
        PushCStr(buf, "chlist");
        std::vector<uint8_t> ch;
        const char* names[3] = {"B", "G", "R"};
        for (int c = 0; c < 3; ++c) {
            PushCStr(ch, names[c]);
            PushU32(ch, pixelType); // 1=HALF, 2=FLOAT
            PushU8(ch, 0u); PushU8(ch, 0u); PushU8(ch, 0u); PushU8(ch, 0u);
            PushI32(ch, 1); // xSampling
            PushI32(ch, 1); // ySampling
        }
        PushU8(ch, 0u); // list terminator
        PushU32(buf, uint32_t(ch.size()));
        buf.insert(buf.end(), ch.begin(), ch.end());
    }

    // Attribute: compression
    PushCStr(buf, "compression");
    PushCStr(buf, "compression");
    PushU32(buf, 1u);
    PushU8(buf, compression);

    // Attribute: dataWindow (box2i)
    PushCStr(buf, "dataWindow");
    PushCStr(buf, "box2i");
    PushU32(buf, 16u);
    PushI32(buf, 0);
    PushI32(buf, 0);
    PushI32(buf, int32_t(width) - 1);
    PushI32(buf, int32_t(height) - 1);

    // Attribute: lineOrder (0 = INCREASING_Y)
    PushCStr(buf, "lineOrder");
    PushCStr(buf, "lineOrder");
    PushU32(buf, 1u);
    PushU8(buf, 0u);

    // End of header
    PushU8(buf, 0u);

    // Offset table placeholder (1 chunk per scanline for NONE/ZIPS)
    const size_t offsetTablePos = buf.size();
    for (uint32_t y = 0u; y < height; ++y) PushU64(buf, 0u);

    const uint32_t chOrder[3] = {2u, 1u, 0u}; // B, G, R
    for (uint32_t y = 0u; y < height; ++y) {
        const uint64_t chunkOff = uint64_t(buf.size());
        std::memcpy(buf.data() + offsetTablePos + size_t(y) * 8u, &chunkOff, 8u);

        std::vector<uint8_t> rawLine;
        for (int c = 0; c < 3; ++c) {
            const uint32_t srcC = chOrder[c];
            for (uint32_t x = 0u; x < width; ++x) {
                const float val = rgba[(size_t(y) * size_t(width) + size_t(x)) * 4u + srcC];
                if (pixelType == 1u) PushU16(rawLine, RtFloatToHalf(val));
                else PushF32(rawLine, val);
            }
        }

        std::vector<uint8_t> payload;
        if (compression == 2u) { // ZIPS
            payload = WrapZlibStored(ExrForwardInterleavePredict(rawLine));
        } else {
            payload = rawLine;
        }

        PushI32(buf, int32_t(y));
        PushU32(buf, uint32_t(payload.size()));
        buf.insert(buf.end(), payload.begin(), payload.end());
    }

    return buf;
}

void TestAbiAndTransform() {
    CHECK(sizeof(HdriLightingParams) == 160u);
    CHECK(sizeof(RtLightingFrameParams) == 560u);

    const RtFloat3 dirs[] = {
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {-1.0f, 0.0f, 0.0f},
        {0.0f, -1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, -1.0f},
        RtNormalize3({0.6f, -0.5f, 0.62f}),
        RtNormalize3({-0.3f, 0.8f, -0.5f}),
    };
    for (const RtFloat3& d : dirs) {
        const RtFloat2 uv = RtDirToEquirectUv(d);
        const RtFloat3 d2 = RtEquirectUvToDir(uv.x, uv.y);
        CHECK(Near(d.x, d2.x, 1e-4f));
        CHECK(Near(d.y, d2.y, 1e-4f));
        CHECK(Near(d.z, d2.z, 1e-4f));
    }

    // Orthonormality & exact yaw/mirror transforms
    RtFloat4x4 w2l{}, l2w{};
    RtBuildHdriTransform(90.0f, 0.0f, false, w2l, l2w);
    const RtFloat3 rotX = RtTransformDir(l2w, {1.0f, 0.0f, 0.0f});
    CHECK(Near(rotX.x, 0.0f, 1e-5f) && Near(rotX.y, 1.0f, 1e-5f) && Near(rotX.z, 0.0f, 1e-5f));

    RtBuildHdriTransform(37.5f, 12.0f, true, w2l, l2w);
    const RtFloat3 probe = RtNormalize3({0.4f, -0.7f, 0.58f});
    const RtFloat3 rt = RtTransformDir(l2w, RtTransformDir(w2l, probe));
    CHECK(Near(rt.x, probe.x, 1e-5f) && Near(rt.y, probe.y, 1e-5f) && Near(rt.z, probe.z, 1e-5f));
}

void TestRadianceHdrCodec() {
    RtHdriImageFp32 src;
    src.width = 64u;
    src.height = 32u;
    src.rgba.resize(size_t(src.width) * size_t(src.height) * 4u, 0.0f);
    for (uint32_t y = 0u; y < src.height; ++y) {
        for (uint32_t x = 0u; x < src.width; ++x) {
            const size_t i = (size_t(y) * size_t(src.width) + size_t(x)) * 4u;
            src.rgba[i + 0u] = 0.5f + float(x) * 0.1f;
            src.rgba[i + 1u] = 0.25f + float(y) * 0.05f;
            src.rgba[i + 2u] = 1.25f;
            src.rgba[i + 3u] = 1.0f;
        }
    }
    // Plant a 500,000.0 linear solar spike (way above FP16 max 65504!) + invalid pixels
    const size_t sunIdx = (size_t(8u) * src.width + 20u) * 4u;
    src.rgba[sunIdx + 0u] = 500000.0f;
    src.rgba[sunIdx + 1u] = 420000.0f;
    src.rgba[sunIdx + 2u] = 310000.0f;

    const size_t nanIdx = (size_t(2u) * src.width + 3u) * 4u;
    src.rgba[nanIdx + 0u] = std::numeric_limits<float>::quiet_NaN();
    src.rgba[nanIdx + 1u] = -42.0f;
    src.rgba[nanIdx + 2u] = std::numeric_limits<float>::infinity();

    std::vector<uint8_t> encoded;
    CHECK(RtEncodeRadianceHdr(src, encoded));
    CHECK(!encoded.empty());

    RtHdriImageFp32 dec;
    std::string err;
    CHECK(RtDecodeRadianceHdr(encoded.data(), encoded.size(), dec, err));
    CHECK(dec.width == src.width && dec.height == src.height);

    // 500,000 sun spike survives RGBE decode in FP32 without FP16 overflow!
    CHECK(Near(dec.rgba[sunIdx + 0u], 500000.0f, 10000.0f));
    CHECK(Near(dec.rgba[sunIdx + 1u], 420000.0f, 10000.0f));
    CHECK(Near(dec.rgba[sunIdx + 2u], 310000.0f, 10000.0f));

    // NaN / negative / Inf sanitized cleanly to 0
    CHECK(dec.rgba[nanIdx + 0u] == 0.0f);
    CHECK(dec.rgba[nanIdx + 1u] == 0.0f);
    CHECK(dec.rgba[nanIdx + 2u] == 0.0f);
}

void TestOpenExrDecoder() {
    const uint32_t w = 32u, h = 16u;
    std::vector<float> rgba(size_t(w) * size_t(h) * 4u, 0.0f);
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            const size_t i = (size_t(y) * w + x) * 4u;
            rgba[i + 0u] = 0.2f + float(x) * 0.25f;
            rgba[i + 1u] = 0.5f + float(y) * 0.1f;
            rgba[i + 2u] = 1.5f;
            rgba[i + 3u] = 1.0f;
        }
    }
    const size_t sunI = (size_t(4u) * w + 10u) * 4u;
    rgba[sunI + 0u] = 500000.0f;
    rgba[sunI + 1u] = 410000.0f;
    rgba[sunI + 2u] = 290000.0f;

    const size_t badI = (size_t(1u) * w + 1u) * 4u;
    rgba[badI + 0u] = std::numeric_limits<float>::quiet_NaN();
    rgba[badI + 1u] = -10.0f;
    rgba[badI + 2u] = -std::numeric_limits<float>::infinity();

    // Case A: NONE + FLOAT
    {
        auto exr = BuildSyntheticExr(w, h, 0u, 2u, rgba);
        RtHdriImageFp32 out;
        std::string err;
        bool unsup = false;
        CHECK(RtDecodeOpenExrMemory(exr.data(), exr.size(), out, err, &unsup));
        CHECK(!unsup && out.width == w && out.height == h);
        CHECK(Near(out.rgba[sunI + 0u], 500000.0f, 1.0f));
        CHECK(Near(out.rgba[sunI + 1u], 410000.0f, 1.0f));
        CHECK(Near(out.rgba[sunI + 2u], 290000.0f, 1.0f));
        CHECK(out.rgba[badI + 0u] == 0.0f && out.rgba[badI + 1u] == 0.0f && out.rgba[badI + 2u] == 0.0f);
    }

    // Case B: ZIPS (RFC 1950/1951 DEFLATE + predictor + de-interleave) + FLOAT
    {
        auto exr = BuildSyntheticExr(w, h, 2u, 2u, rgba);
        RtHdriImageFp32 out;
        std::string err;
        bool unsup = false;
        CHECK(RtDecodeOpenExrMemory(exr.data(), exr.size(), out, err, &unsup));
        CHECK(!unsup && out.width == w && out.height == h);
        CHECK(Near(out.rgba[sunI + 0u], 500000.0f, 1.0f));
        CHECK(Near(out.rgba[(size_t(10u) * w + 15u) * 4u + 0u], rgba[(size_t(10u) * w + 15u) * 4u + 0u], 1e-4f));
    }

    // Case C: NONE + HALF (clamped to valid FP16 range)
    {
        std::vector<float> halfRgba = rgba;
        halfRgba[sunI + 0u] = 12000.0f;
        halfRgba[sunI + 1u] = 9500.0f;
        halfRgba[sunI + 2u] = 6000.0f;
        auto exr = BuildSyntheticExr(w, h, 0u, 1u, halfRgba);
        RtHdriImageFp32 out;
        std::string err;
        CHECK(RtDecodeOpenExrMemory(exr.data(), exr.size(), out, err));
        CHECK(Near(out.rgba[sunI + 0u], 12000.0f, 16.0f));
        CHECK(Near(out.rgba[sunI + 1u], 9500.0f, 16.0f));
    }

    // Case D: PIZ compression triggers unsupportedCompression flag cleanly
    {
        auto exr = BuildSyntheticExr(w, h, 4u, 2u, rgba);
        RtHdriImageFp32 out;
        std::string err;
        bool unsup = false;
        CHECK(!RtDecodeOpenExrMemory(exr.data(), exr.size(), out, err, &unsup));
        CHECK(unsup);
    }
}

void TestFp32SunExtractionAndSeparation() {
    const uint32_t w = 512u, h = 256u;
    RtHdriImageFp32 img;
    img.width = w;
    img.height = h;
    img.rgba.resize(size_t(w) * size_t(h) * 4u, 0.0f);

    const RtFloat3 trueSunDir = RtNormalize3(RtAzimuthElevationToDir(37.0f, 24.0f));
    const float sunRadiusRad = 1.2f * kRtDegToRad;
    const float cosSunRad = std::cos(sunRadiusRad);
    const RtFloat3 skyBg = {1.8f, 2.1f, 2.8f};
    const RtFloat3 sunExcessRad = {500000.0f, 400000.0f, 260000.0f};

    RtFloat3 expectedIllum = {0.0f, 0.0f, 0.0f};
    for (uint32_t y = 0u; y < h; ++y) {
        const float v = (float(y) + 0.5f) / float(h);
        const float dOmega = RtTexelSolidAngle(w, h, y);
        for (uint32_t x = 0u; x < w; ++x) {
            const float u = (float(x) + 0.5f) / float(w);
            const RtFloat3 d = RtEquirectUvToDir(u, v);
            RtFloat3 col = (d.z >= 0.0f) ? skyBg : RtFloat3{0.25f, 0.22f, 0.20f};
            if (RtDot3(d, trueSunDir) >= cosSunRad) {
                col.x += sunExcessRad.x;
                col.y += sunExcessRad.y;
                col.z += sunExcessRad.z;
                expectedIllum.x += sunExcessRad.x * dOmega;
                expectedIllum.y += sunExcessRad.y * dOmega;
                expectedIllum.z += sunExcessRad.z * dOmega;
            }
            const size_t i = (size_t(y) * w + x) * 4u;
            img.rgba[i + 0u] = col.x;
            img.rgba[i + 1u] = col.y;
            img.rgba[i + 2u] = col.z;
            img.rgba[i + 3u] = 1.0f;
        }
    }

    // Plant a single-pixel 2,000,000.0 hot-pixel artifact far away to prove 3x3 median prefilter rejects it!
    const RtFloat2 badUv = RtDirToEquirectUv(RtNormalize3(RtAzimuthElevationToDir(210.0f, 60.0f)));
    const uint32_t bx = std::min(uint32_t(badUv.x * float(w)), w - 1u);
    const uint32_t by = std::min(uint32_t(badUv.y * float(h)), h - 1u);
    const size_t badIdx = (size_t(by) * w + bx) * 4u;
    img.rgba[badIdx + 0u] = 2000000.0f;
    img.rgba[badIdx + 1u] = 2000000.0f;
    img.rgba[badIdx + 2u] = 2000000.0f;

    RtHdriSettings settings{};
    settings.useProcedural = false;
    settings.autoExtractSun = true;
    settings.groundMode = RtHdriGroundMode::InfiniteSphere;

    RtHdriImageFp32 backdrop, lighting;
    const RtExtractedSun sun = RtExtractSunAndSeparateFp32(img, settings, &backdrop, &lighting);

    const float angleErrDeg = std::acos(RtClamp(RtDot3(sun.directionLocal, trueSunDir), -1.0f, 1.0f)) * kRtRadToDeg;
    CHECK(sun.confidence > 0.95f);
    CHECK(angleErrDeg < 0.5f);
    CHECK(std::fabs(sun.illuminance.x - expectedIllum.x) / expectedIllum.x < 0.05f);
    CHECK(std::fabs(sun.illuminance.y - expectedIllum.y) / expectedIllum.y < 0.05f);
    CHECK(std::fabs(sun.illuminance.z - expectedIllum.z) / expectedIllum.z < 0.05f);

    // Strictly finite FP16-safe bounds: backdrop <= 65000, lighting <= 4096, and sun removed from lighting!
    float maxBackdrop = 0.0f, maxLighting = 0.0f;
    for (size_t i = 0u; i < backdrop.rgba.size(); i += 4u) {
        for (int c = 0; c < 3; ++c) {
            CHECK(std::isfinite(backdrop.rgba[i + c]));
            maxBackdrop = std::max(maxBackdrop, backdrop.rgba[i + c]);
        }
    }
    for (size_t i = 0u; i < lighting.rgba.size(); i += 4u) {
        for (int c = 0; c < 3; ++c) {
            CHECK(std::isfinite(lighting.rgba[i + c]));
            maxLighting = std::max(maxLighting, lighting.rgba[i + c]);
        }
    }
    CHECK(maxBackdrop <= kRtFp16SafeMax + 1e-2f);
    CHECK(maxLighting <= kRtLightingEnvMax + 1e-2f);

    // Verify sun texel in sun-subtracted lighting map was reduced down near sky background (zero double counting)
    const RtFloat2 sunUv = RtDirToEquirectUv(trueSunDir);
    const uint32_t lx = std::min(uint32_t(sunUv.x * float(lighting.width)), lighting.width - 1u);
    const uint32_t ly = std::min(uint32_t(sunUv.y * float(lighting.height)), lighting.height - 1u);
    const size_t lIdx = (size_t(ly) * lighting.width + lx) * 4u;
    CHECK(lighting.rgba[lIdx + 0u] < 10.0f);

    // Overcast guard: diffuse cloudy sky produces confidence == 0 and zero directional sun
    RtHdriImageFp32 overcast;
    overcast.width = 256u;
    overcast.height = 128u;
    overcast.rgba.resize(size_t(256u * 128u) * 4u, 0.0f);
    for (uint32_t y = 0u; y < overcast.height; ++y) {
        for (uint32_t x = 0u; x < overcast.width; ++x) {
            const float ripple = 1.0f + 0.15f * std::sin(float(x) * 0.1f) * std::cos(float(y) * 0.1f);
            const size_t i = (size_t(y) * overcast.width + x) * 4u;
            overcast.rgba[i + 0u] = 3.0f * ripple;
            overcast.rgba[i + 1u] = 3.2f * ripple;
            overcast.rgba[i + 2u] = 3.5f * ripple;
            overcast.rgba[i + 3u] = 1.0f;
        }
    }
    const RtExtractedSun ovSun = RtExtractSunAndSeparateFp32(overcast, settings, nullptr, nullptr);
    CHECK(ovSun.confidence == 0.0f);
    CHECK(ovSun.illuminance.x == 0.0f && ovSun.illuminance.y == 0.0f && ovSun.illuminance.z == 0.0f);
}

void TestEnvCdf2DImportanceSampling() {
    RtHdriImageFp32 env;
    env.width = 128u;
    env.height = 64u;
    env.rgba.resize(size_t(env.width) * size_t(env.height) * 4u, 0.0f);

    const RtFloat3 hotSpot = RtNormalize3({0.7f, 0.4f, 0.58f});
    double exactLumIntegral = 0.0;
    for (uint32_t y = 0u; y < env.height; ++y) {
        const float v = (float(y) + 0.5f) / float(env.height);
        const float dOmega = RtTexelSolidAngle(env.width, env.height, y);
        for (uint32_t x = 0u; x < env.width; ++x) {
            const float u = (float(x) + 0.5f) / float(env.width);
            const RtFloat3 d = RtEquirectUvToDir(u, v);
            const float glow = std::pow(std::max(RtDot3(d, hotSpot), 0.0f), 16.0f) * 25.0f;
            const float base = (d.z > 0.0f) ? (1.0f + 2.0f * (1.0f - d.z)) : 0.2f;
            const float lum = base + glow;
            const size_t i = (size_t(y) * env.width + x) * 4u;
            env.rgba[i + 0u] = lum * 1.1f;
            env.rgba[i + 1u] = lum * 0.95f;
            env.rgba[i + 2u] = lum * 0.85f;
            env.rgba[i + 3u] = 1.0f;
            exactLumIntegral += double(RtLuminance({env.rgba[i], env.rgba[i + 1], env.rgba[i + 2]})) * double(dOmega);
        }
    }

    const RtEnvCdf2D cdf = RtBuildEnvCdf2D(env);
    CHECK(cdf.width == kRtCdfWidth && cdf.height == kRtCdfHeight);
    CHECK(cdf.totalWeight > 0.0f);
    CHECK(Near(cdf.marginal.back(), 1.0f, 1e-6f));
    for (uint32_t y = 1u; y < cdf.height; ++y) {
        CHECK(cdf.marginal[y] >= cdf.marginal[y - 1u]);
    }
    for (uint32_t y = 0u; y < cdf.height; ++y) {
        CHECK(Near(cdf.conditional[size_t(y) * cdf.width + (cdf.width - 1u)], 1.0f, 1e-6f));
        for (uint32_t x = 1u; x < cdf.width; ++x) {
            CHECK(cdf.conditional[size_t(y) * cdf.width + x] >= cdf.conditional[size_t(y) * cdf.width + x - 1u]);
        }
    }

    // Monte Carlo integral checks: E[1/pdf] == 4*pi and E[L/pdf] == exactLumIntegral
    constexpr uint32_t kSamples = 16384u;
    double sphereEst = 0.0;
    double lumEst = 0.0;
    for (uint32_t s = 1u; s <= kSamples; ++s) {
        const float u1 = Halton(s, 2u);
        const float u2 = Halton(s, 3u);
        float pdf = 0.0f;
        const RtFloat3 dir = RtSampleEnvCdf2D(cdf, u1, u2, pdf);
        const RtFloat2 uv = RtDirToEquirectUv(dir);
        CHECK(pdf > 0.0f && std::isfinite(pdf));

        const float evalPdf = RtEvalEnvPdf2D(cdf, dir);
        CHECK(evalPdf > 0.0f && std::isfinite(evalPdf));
        CHECK(Near(evalPdf, pdf, pdf * 0.05f + 1e-4f));

        const uint32_t x = std::min(uint32_t(uv.x * float(env.width)), env.width - 1u);
        const uint32_t y = std::min(uint32_t(uv.y * float(env.height)), env.height - 1u);
        const size_t i = (size_t(y) * env.width + x) * 4u;
        const float lum = RtLuminance({env.rgba[i], env.rgba[i + 1], env.rgba[i + 2]});

        sphereEst += 1.0 / double(pdf);
        lumEst += double(lum) / double(pdf);
    }
    sphereEst /= double(kSamples);
    lumEst /= double(kSamples);

    const double exactSphere = 4.0 * double(kRtPi);
    CHECK(std::fabs(sphereEst - exactSphere) / exactSphere < 0.025);
    CHECK(std::fabs(lumEst - exactLumIntegral) / exactLumIntegral < 0.025);
}

void TestDiffuseSh9() {
    // Uniform white radiance L=1 -> cosine-convolved irradiance == pi everywhere
    RtHdriImageFp32 white;
    white.width = 64u;
    white.height = 32u;
    white.rgba.assign(size_t(64u * 32u) * 4u, 1.0f);

    const RtDiffuseSh9 sh = RtComputeDiffuseSh9(white);
    const RtFloat3 testNormals[] = {
        {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, -1.0f},
        {1.0f, 0.0f, 0.0f},
        RtNormalize3({0.5f, -0.6f, 0.62f}),
    };
    for (const RtFloat3& n : testNormals) {
        const RtFloat3 irr = RtEvalDiffuseSh9(sh, n);
        CHECK(Near(irr.x, kRtPi, 0.05f));
        CHECK(Near(irr.y, kRtPi, 0.05f));
        CHECK(Near(irr.z, kRtPi, 0.05f));
    }

    // Upper-hemisphere-only sky -> +Z receives far more irradiance than -Z
    RtHdriImageFp32 upper;
    upper.width = 64u;
    upper.height = 32u;
    upper.rgba.resize(size_t(64u * 32u) * 4u, 0.0f);
    for (uint32_t y = 0u; y < 32u; ++y) {
        const float v = (float(y) + 0.5f) / 32.0f;
        const float val = (v < 0.5f) ? 2.0f : 0.0f;
        for (uint32_t x = 0u; x < 64u; ++x) {
            const size_t i = (size_t(y) * 64u + x) * 4u;
            upper.rgba[i + 0u] = val;
            upper.rgba[i + 1u] = val;
            upper.rgba[i + 2u] = val;
            upper.rgba[i + 3u] = 1.0f;
        }
    }
    const RtDiffuseSh9 shUpper = RtComputeDiffuseSh9(upper);
    const RtFloat3 irrUp = RtEvalDiffuseSh9(shUpper, {0.0f, 0.0f, 1.0f});
    const RtFloat3 irrDown = RtEvalDiffuseSh9(shUpper, {0.0f, 0.0f, -1.0f});
    CHECK(irrUp.x > 5.0f && irrDown.x < 0.25f);
}

void TestPhysicalExposureAndAutoExposure() {
    // Sunny-16: f/16, 1/100s, ISO 100 -> EV100 = log2(25600) ~= 14.643856
    const float evSunny = RtComputeEv100(16.0f, 1.0f / 100.0f, 100.0f);
    CHECK(Near(evSunny, std::log2(25600.0f), 1e-4f));

    const float exp0 = RtPhysicalCameraExposure(2.8f, 1.0f / 180.0f, 100.0f, 0.0f);
    const float expPlus1 = RtPhysicalCameraExposure(2.8f, 1.0f / 180.0f, 100.0f, 1.0f);
    CHECK(exp0 > 0.0f && Near(expPlus1, exp0 * 2.0f, 1e-6f));

    // Krawczyk partial metering
    CHECK(Near(RtPartialMeter(2.0f, -1.0f, 0.6f), -1.0f + 3.0f * 0.6f, 1e-5f));

    // Paused demo (dt == 0) MUST freeze adaptation identically
    CHECK(RtAutoExposureAdapt(-1.25f, 3.0f, 0.0f, 3.0f, 1.2f) == -1.25f);
    CHECK(RtAutoExposureAdapt(-1.25f, 3.0f, -0.016f, 3.0f, 1.2f) == -1.25f);

    // Asymmetric Unreal eye adaptation: bright step moves strictly faster than dark step
    const float brightStep = std::fabs(RtAutoExposureAdapt(0.0f, -4.0f, 0.1f, 3.0f, 1.2f) - 0.0f);
    const float darkStep = std::fabs(RtAutoExposureAdapt(0.0f, +4.0f, 0.1f, 3.0f, 1.2f) - 0.0f);
    CHECK(brightStep > darkStep * 1.5f);
}

void TestFilmicTonemappersAndSrgb() {
    // Monotonicity & finite bounds across [0, 65000] for all 4 operators
    const uint32_t ops[4] = {
        RT_TONEMAP_AGX_BASE, RT_TONEMAP_AGX_PUNCHY, RT_TONEMAP_ACES, RT_TONEMAP_PBR_NEUTRAL
    };
    for (uint32_t op : ops) {
        float prevY = -1.0f;
        const float levels[] = {0.0f, 0.02f, 0.18f, 0.5f, 1.0f, 4.0f, 16.0f, 128.0f, 65000.0f};
        for (float v : levels) {
            const RtFloat3 out = RtApplyTonemap({v, v, v}, op);
            CHECK(std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z));
            CHECK(out.x >= 0.0f && out.x <= 1.0001f);
            const float y = RtLuminance(out);
            CHECK(y >= prevY - 1e-4f);
            prevY = y;
        }
    }

    // AgX golden-hour highlight roll-off: warm sunlight preserves hue ordering in bright highlights
    // and smoothly desaturates intense +5 EV sun highlights toward creamy warm white (no neon yellow clip!).
    const RtFloat3 agxGoldMid = RtTonemapAgx({8.0f, 4.0f, 0.4f}, true);
    CHECK(agxGoldMid.x > agxGoldMid.y && agxGoldMid.y > agxGoldMid.z && agxGoldMid.z > 0.08f);
    const RtFloat3 agxGoldPeak = RtTonemapAgx({40.0f, 20.0f, 2.0f}, true);
    CHECK(agxGoldPeak.x >= agxGoldPeak.y && agxGoldPeak.y > agxGoldPeak.z);
    CHECK(agxGoldPeak.z > 0.40f); // Creamy desaturation, NOT clipped neon yellow!

    // AgX Punchy middle-grey & shadow-hue preservation (zero dark-toe crush, zero blue-violet shadow distortion)
    const RtFloat3 agxMidGrey = RtTonemapAgx({0.18f, 0.18f, 0.18f}, true);
    CHECK(agxMidGrey.x >= 0.14f && agxMidGrey.x <= 0.23f);
    const RtFloat3 agxCoolShadow = RtTonemapAgx({0.03f, 0.05f, 0.12f}, true);
    CHECK(agxCoolShadow.x > 0.015f && (agxCoolShadow.x / agxCoolShadow.z) > 0.12f);

    // Toe-protected Punchy vs Base: deep shadows (dark CT gear ~0.004 linear) must NOT suffer >10% toe crush
    const RtFloat3 agxDarkBase = RtTonemapAgx({0.004f, 0.004f, 0.004f}, false);
    const RtFloat3 agxDarkPunchy = RtTonemapAgx({0.004f, 0.004f, 0.004f}, true);
    CHECK(agxDarkBase.x > 0.0f && agxDarkPunchy.x >= agxDarkBase.x * 0.90f);

    // Fine-grained monotonicity check across the toe-protection smoothstep transition [0, 1]
    float finePrev = -1.0f;
    for (int k = 0; k <= 100; ++k) {
        const float lin = float(k) * 0.01f;
        const float y = RtLuminance(RtTonemapAgx({lin, lin, lin}, true));
        CHECK(y >= finePrev - 1e-6f);
        finePrev = y;
    }

    // ACES 1.3 AP1 Gamut Compression: extreme saturated blue (0, 0, 50) stays clean and finite
    const RtFloat3 acesBlue = RtTonemapAces({0.0f, 0.0f, 50.0f});
    CHECK(acesBlue.z > acesBlue.x && acesBlue.x >= 0.0f && acesBlue.y >= 0.0f && acesBlue.z <= 1.0f);

    // Khronos PBR Neutral: exact 1:1 linear slope below 0.76 compression threshold (offset = 0.04 for min >= 0.08)
    const RtFloat3 pbrIn = {0.50f, 0.35f, 0.20f};
    const RtFloat3 pbrOut = RtTonemapPbrNeutral(pbrIn);
    CHECK(Near(pbrOut.x, 0.46f, 1e-5f));
    CHECK(Near(pbrOut.y, 0.31f, 1e-5f));
    CHECK(Near(pbrOut.z, 0.16f, 1e-5f));

    // Exact piecewise sRGB round-trip
    for (int i = 0; i <= 100; ++i) {
        const float lin = float(i) * 0.01f;
        const float rt = RtSrgbToLinear(RtLinearToSrgb(lin));
        CHECK(Near(rt, lin, 1e-5f));
    }

    // Packing HdriLightingParams ABI
    RtHdriSettings s{};
    s.useProcedural = false;
    s.yawDeg = 90.0f;
    s.tonemapOperator = RT_TONEMAP_ACES;
    RtExtractedSun sunLocal{};
    sunLocal.directionLocal = {1.0f, 0.0f, 0.0f};
    sunLocal.illuminance = {10.0f, 8.0f, 6.0f};
    sunLocal.confidence = 1.0f;

    const HdriLightingParams p = RtBuildHdriLightingParams(s, sunLocal, 2048u, 1024u, 7u, true);
    CHECK(Near(p.sunDirAndRadius.x, 0.0f, 1e-5f) && Near(p.sunDirAndRadius.y, 1.0f, 1e-5f));
    uint32_t unpackedOp = 0u;
    std::memcpy(&unpackedOp, &p.tonemapParams.x, 4u);
    CHECK(unpackedOp == RT_TONEMAP_ACES);
    CHECK((p.skyFlagsAndDims.x & RT_SKY_FLAG_HDRI_LOADED) != 0u);
    CHECK((p.skyFlagsAndDims.x & RT_SKY_FLAG_SUN_EXTRACTED) != 0u);
    CHECK(p.skyFlagsAndDims.y == 2048u && p.skyFlagsAndDims.z == 1024u && p.skyFlagsAndDims.w == 7u);
}

void TestV18MapBalanceAndDefaults() {
    // Verify v18 anti-fuzz / anti-shadow-crush defaults
    const RtHdriSettings def{};
    CHECK(Near(def.autoExpPartialRefLog2, -0.95f, 1e-5f));
    CHECK(Near(def.autoExpPartialStrength, 0.72f, 1e-5f));
    CHECK(Near(def.bloomThreshold, 1.35f, 1e-5f));
    CHECK(Near(def.bloomKnee, 0.35f, 1e-5f));
    CHECK(Near(def.rcasSharpness, 0.20f, 1e-5f));

    // Sun-dominant map (de_inferno: sun=3.0, sky=0.875 -> ratio=0.29) leaves defaults untouched!
    RtHdriSettings inferno = def;
    RtApplyMapDefaultSkySunBalance(inferno, 3.0f, 0.875f, {0.85f, 0.92f, 1.0f});
    CHECK(Near(inferno.procSunIlluminance, 15.0f, 1e-4f));
    CHECK(Near(inferno.skyCloudAmount, 0.52f, 1e-4f));
    CHECK(Near(inferno.skyStormDarkness, 0.15f, 1e-4f));
    CHECK(Near(inferno.groundAlbedo.x, 0.28f, 1e-4f));
    CHECK(Near(inferno.tint.x, 1.0f, 1e-4f));

    // High-sky-fill map (de_cache: sun=1.9, sky=8.25 -> ratio=4.34) softens sun contrast & lifts sky/ground fill!
    RtHdriSettings cache = def;
    RtApplyMapDefaultSkySunBalance(cache, 1.9f, 8.25f, {0.90f, 0.95f, 1.05f}, 125.0f, 34.0f);
    CHECK(cache.procSunIlluminance >= 6.5f && cache.procSunIlluminance <= 9.5f);
    CHECK(cache.procTurbidity > 2.6f && cache.procTurbidity < 3.0f);
    CHECK(cache.skyCloudAmount < 0.42f);
    CHECK(cache.skyStormDarkness < 0.05f);

    CHECK(cache.groundAlbedo.x > 0.38f && cache.groundAlbedo.z > 0.32f);
    CHECK(Near(cache.procSunAzimuthDeg, 125.0f, 1e-4f));
    CHECK(Near(cache.procSunElevationDeg, 34.0f, 1e-4f));
    // Energy-normalized subtle sky tint (never neon, preserves luminance ~1.0)
    CHECK(Near(RtLuminance(cache.tint), 1.0f, 0.05f));

    // Invalid / zero inputs are safely ignored
    RtHdriSettings bad = def;
    RtApplyMapDefaultSkySunBalance(bad, 0.0f, 0.0f, {0.0f, 0.0f, 0.0f});
    CHECK(Near(bad.procSunIlluminance, def.procSunIlluminance, 1e-5f));
    RtApplyMapDefaultSkySunBalance(bad, std::numeric_limits<float>::quiet_NaN(), 5.0f);
    CHECK(Near(bad.procSunIlluminance, def.procSunIlluminance, 1e-5f));
}

void TestTimeOfDay() {
    // The sun placed by its angles (a map's) reads as a time, and setting that time leaves it there.
    RtHdriSettings s{};
    s.procSunAzimuthDeg = 125.0f;
    s.procSunElevationDeg = 34.0f;
    RtFollowSun(s);
    CHECK(s.timeOfDayHours > 6.0f && s.timeOfDayHours < 18.0f);
    const float mapTime = s.timeOfDayHours;
    RtSetTimeOfDay(s, mapTime);
    CHECK(Near(s.procSunAzimuthDeg, 125.0f, 0.05f));
    CHECK(Near(s.procSunElevationDeg, 34.0f, 0.05f));

    RtSetTimeOfDay(s, 12.0f);
    CHECK(Near(s.procSunElevationDeg, s.sunNoonHeightDeg, 0.05f));
    CHECK(Near(s.procSunAzimuthDeg, s.sunPathDeg, 0.05f));
    CHECK(!RtMoonIsKeyLight(s));
    CHECK(RtBuildCloudParams(s, 0.0).night.z == 0.0f); // no moon in the noon sky

    // Midnight: the sun as far down as it was up, the moon exactly there instead.
    RtSetTimeOfDay(s, 0.0f);
    CHECK(Near(s.procSunElevationDeg, -s.sunNoonHeightDeg, 0.05f));
    CHECK(RtMoonIsKeyLight(s));
    CHECK(Near(RtMoonDirection(s).z, std::sin(s.sunNoonHeightDeg * kRtDegToRad), 1e-3f));
    CHECK(RtBuildCloudParams(s, 0.0).night.z > 0.0f);
    s.moonBrightness = 0.0f;
    CHECK(!RtMoonIsKeyLight(s));

    // A sun moved by something else is followed before the next change: the path turns, the time holds.
    s.procSunAzimuthDeg = 10.0f;
    s.procSunElevationDeg = 70.0f;
    RtSetSunPath(s, 200.0f);
    CHECK(Near(s.sunPathDeg, 200.0f, 1e-3f));
    CHECK(s.sunNoonHeightDeg >= 70.0f - 0.05f);
    CHECK(Near(s.procSunElevationDeg, 70.0f, 0.1f));
}

} // namespace

int main() {
    TestAbiAndTransform();
    TestRadianceHdrCodec();
    TestOpenExrDecoder();
    TestFp32SunExtractionAndSeparation();
    TestEnvCdf2DImportanceSampling();
    TestDiffuseSh9();
    TestPhysicalExposureAndAutoExposure();
    TestFilmicTonemappersAndSrgb();
    TestV18MapBalanceAndDefaults();
    TestTimeOfDay();

    if (g_failures > 0) {
        std::cerr << "rt-hdri-math-tests FAILED (" << g_failures << " failures)\n";
        return 1;
    }
    std::cout << "rt-hdri-math-tests PASSED (all 10 test suites, 0 failures)\n";
    return 0;
}
