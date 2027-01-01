#pragma once
#ifndef AFX_RT_HDRI_MATH_H
#define AFX_RT_HDRI_MATH_H

// ============================================================================
// Pure C++17 HDRI IBL, Physical Sky, Sun Extraction, 2D CDF, L2 SH9,
// Physical Exposure & Filmic Tone Mapping Math for SourceMVM Replacement RT.
//
// Zero D3D dependencies (shared by RtHdriSky.cpp and standalone unit tests).
// Coordinate convention: Source 2 right-handed Z-up (+Z zenith).
// Radiometric convention: Scene-referred linear Rec.709 / sRGB.
// ============================================================================

#include "RtLightingAbi.h"
#include "../Environment/EnvironmentClimateMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace Filmmaker::RtLighting {

inline constexpr float kRtPi = 3.14159265358979323846f;
inline constexpr float kRtTwoPi = 6.28318530717958647692f;
inline constexpr float kRtDegToRad = 0.01745329251994329577f;
inline constexpr float kRtRadToDeg = 57.2957795130823208768f;
inline constexpr float kRtFp16SafeMax = 65000.0f;
inline constexpr float kRtLightingEnvMax = 4096.0f;
inline constexpr float kRtRawFp32Max = 1.0e7f;

inline constexpr uint32_t kRtCdfWidth = 512u;
inline constexpr uint32_t kRtCdfHeight = 256u;
inline constexpr uint32_t kRtLightingWidth = 1024u;
inline constexpr uint32_t kRtLightingHeight = 512u;
inline constexpr uint32_t kRtSpecularCubeSize = 256u;
inline constexpr uint32_t kRtSpecularCubeMips = 7u;

enum class RtHdriGroundMode : uint32_t {
    InfiniteSphere = 0u,
    GroundDomeProjection = 1u,
    BounceFloorBlend = 2u,
};

struct RtHdriImageFp32 {
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<float> rgba; // 4 * width * height linear FP32, sanitized finite [0, kRtRawFp32Max]

    bool Valid() const {
        return width > 0u && height > 0u && rgba.size() == size_t(width) * size_t(height) * 4u;
    }
};

struct RtHdriSettings {
    // Source mode (procedural Hillaire golden-hour sky is active out-of-the-box with zero external files).
    bool useProcedural = true;

    // Live 0 ms transforms (update uniform transformGen only; zero GPU table rebuilds).
    float yawDeg = 0.0f;
    float tiltPitchDeg = 0.0f;
    bool mirror = false;
    float exposureEv = 0.0f;
    RtFloat3 tint = {1.0f, 1.0f, 1.0f};
    float saturation = 1.0f;

    // Horizon / lower-hemisphere projection (triggers contentGen rebuild).
    float horizonOffset = 0.0f;     // [-0.25, +0.25]
    float horizonSoftness = 0.08f;  // [0.01, 0.5]
    float domeRadius = 2048.0f;     // Source units
    RtHdriGroundMode groundMode = RtHdriGroundMode::BounceFloorBlend;
    RtFloat3 groundAlbedo = {0.28f, 0.24f, 0.20f};

    // Procedural Hillaire 2020 asymmetric storm-to-gold physical sky defaults (Raid reference #18).
    float procSunAzimuthDeg = 42.0f;
    float procSunElevationDeg = 18.0f;
    float procSunAngularDiamDeg = 1.15f; // slightly soft golden-hour disc for natural canopy penumbras
    float procSunIlluminance = 15.0f;
    float procTurbidity = 2.05f;         // warm golden aerosol Mie haze near sun break
    float procOzoneScale = 0.90f;        // restrained Chappuis ozone (moody slate opposite sky, zero neon violet)

    // Weather layer (RtSkyClouds.hlsli): cumulus, cirrus wisps and contrails.
    float skyCloudAmount = 0.52f;        // 0 clear .. 1 overcast
    float skyStormDarkness = 0.15f;      // darker, taller cells and a veiled sun
    float skyCloudDensity = 1.0f;        // optical thickness multiplier [0.2, 2]
    float skyCloudHeightM = 1500.0f;     // cumulus base above the map
    float skyWindSpeedMs = 8.0f;
    float skyWindDirDeg = 30.0f;
    float skyWisps = 0.40f;
    float skyContrails = 0.30f;

    // Time of day (mirv_rt time): the day arc the sun goes round. RtFollowSun re-derives it whenever
    // something else placed the sun.
    float timeOfDayHours = 15.0f;
    float sunPathDeg = 68.0f;            // compass direction of the noon sun
    float sunNoonHeightDeg = 60.0f;

    // Night sky. The moon goes round opposite the sun.
    float skyStars = 0.60f;
    float moonBrightness = 1.0f;         // 0 hides the moon
    float moonPhase = 0.5f;              // 0.5 = full
    float moonSizeDeg = 1.6f;            // apparent diameter (the real moon is 0.52)

    // Dominant sun extraction / artist overrides.
    bool autoExtractSun = true;
    float sunIntensityScale = 1.0f;
    float sunAngleOverrideDeg = 0.0f; // 0 = use extracted solid angle
    RtFloat3 sunTintOverride = {1.0f, 1.0f, 1.0f};

    // Physical camera exposure & GPU auto-exposure.
    bool autoExposure = true;
    float manualApertureF = 2.8f;
    float manualShutterSec = 1.0f / 180.0f;
    float manualIso = 100.0f;
    float exposureCompensationEv = 0.0f;
    float autoExpLowPct = 0.15f;
    float autoExpHighPct = 0.90f;
    float autoExpPartialRefLog2 = -0.95f;
    float autoExpPartialStrength = 0.72f;
    float autoExpBrightSpeed = 3.0f;
    float autoExpDarkSpeed = 1.2f;
    float autoExpMinScale = 0.05f;
    float autoExpMaxScale = 8.0f;

    // Tone mapping, bloom & halation.
    uint32_t tonemapOperator = RT_TONEMAP_AGX_PUNCHY;
    float contrast = 1.0f;
    float postSaturation = 1.0f;
    // Look > Color & lens exposure and tint: a grade over the finished image. The sky has its own
    // `tint`, and `exposureCompensationEv` belongs to Ray Tracing > Exposure & Tone.
    float gradeExposureEv = 0.0f;
    RtFloat3 gradeTint = {1.0f, 1.0f, 1.0f};
    float vignette = 0.12f;
    float bloomMix = 0.068f;
    float bloomThreshold = 1.35f;
    float bloomKnee = 0.35f;
    float halationStrength = 0.030f;
    bool preserveGameplayGrading = false;
    float rcasSharpness = 0.20f;
};

struct RtExtractedSun {
    RtFloat3 directionLocal = {0.0f, 0.0f, 1.0f};
    float angularRadiusRad = 0.00465f;
    RtFloat3 illuminance = {0.0f, 0.0f, 0.0f};
    float solidAngleSr = 6.79e-5f;
    RtFloat3 colorNormalized = {1.0f, 1.0f, 1.0f};
    float confidence = 0.0f;
    RtFloat3 bgRadiance = {0.0f, 0.0f, 0.0f};
    float peakLuminance = 0.0f;
    float sky90Luminance = 0.0f;
};

struct RtEnvCdf2D {
    uint32_t width = 0u;
    uint32_t height = 0u;
    float totalWeight = 0.0f;
    float meanLuminance = 0.0f;
    std::vector<float> marginal;    // height entries in (0, 1]
    std::vector<float> conditional; // width * height entries per row in (0, 1]
    std::vector<float> lumGrid;     // width * height luminance + floor for exact O(1) PDF eval
};

struct RtDiffuseSh9 {
    std::array<RtFloat3, 9> coeffs{};
    std::array<RtFloat4, 7> packed{}; // Sloan optimal polynomial form
};

// ----------------------------------------------------------------------------
// Basic Scalar / Vector / Color Helpers
// ----------------------------------------------------------------------------
inline float RtClamp(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline float RtSaturate(float v) { return RtClamp(v, 0.0f, 1.0f); }

inline float RtSmoothstep(float edge0, float edge1, float x) {
    if (edge1 <= edge0) return x >= edge1 ? 1.0f : 0.0f;
    const float t = RtSaturate((x - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

inline float RtSanitizeRadiance(float v, float maxVal = kRtRawFp32Max) {
    if (!std::isfinite(v) || v <= 0.0f) return 0.0f;
    return v > maxVal ? maxVal : v;
}

inline float RtLuminance(RtFloat3 c) {
    return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
}

inline RtFloat3 RtNormalize3(RtFloat3 v) {
    const float lenSq = v.x * v.x + v.y * v.y + v.z * v.z;
    if (!std::isfinite(lenSq) || lenSq < 1e-16f) return {0.0f, 0.0f, 1.0f};
    const float inv = 1.0f / std::sqrt(lenSq);
    return {v.x * inv, v.y * inv, v.z * inv};
}

inline float RtDot3(RtFloat3 a, RtFloat3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline float RtLinearToSrgb(float c) {
    c = RtSaturate(c);
    return c <= 0.0031308f ? (12.92f * c) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
}

inline float RtSrgbToLinear(float c) {
    c = RtSaturate(c);
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

inline float RtHalfToFloat(uint16_t h) {
    const uint32_t sign = uint32_t(h & 0x8000u) << 16u;
    uint32_t exp = (h >> 10u) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            exp = 113u;
            while ((mant & 0x0400u) == 0u) {
                mant <<= 1u;
                --exp;
            }
            mant &= 0x03FFu;
            bits = sign | (exp << 23u) | (mant << 13u);
        }
    } else if (exp == 31u) {
        bits = sign | 0x7F800000u | (mant << 13u);
    } else {
        bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

inline uint16_t RtFloatToHalf(float f) {
    uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof(bits));
    const uint32_t sign = (bits >> 16u) & 0x8000u;
    int32_t exp = int32_t((bits >> 23u) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return uint16_t(sign);
        mant = (mant | 0x00800000u) >> uint32_t(1 - exp);
        return uint16_t(sign | ((mant + 0x00001000u) >> 13u));
    }
    if (exp >= 31) {
        if (exp == 143 && mant != 0u) return uint16_t(sign | 0x7E00u); // NaN
        return uint16_t(sign | 0x7C00u); // Inf
    }
    mant += 0x00001000u;
    if (mant & 0x00800000u) {
        mant = 0u;
        ++exp;
        if (exp >= 31) return uint16_t(sign | 0x7C00u);
    }
    return uint16_t(sign | (uint32_t(exp) << 10u) | (mant >> 13u));
}

// ----------------------------------------------------------------------------
// Z-Up Equirectangular Mapping & Zero-Cost Live Rotation Transform
// ----------------------------------------------------------------------------
inline RtFloat2 RtDirToEquirectUv(RtFloat3 d) {
    d = RtNormalize3(d);
    float u = std::atan2(d.y, d.x) / kRtTwoPi + 0.5f;
    u -= std::floor(u);
    const float v = std::acos(RtClamp(d.z, -1.0f, 1.0f)) / kRtPi;
    return {u, RtClamp(v, 0.0f, 1.0f)};
}

inline RtFloat3 RtEquirectUvToDir(float u, float v) {
    const float phi = (u - 0.5f) * kRtTwoPi;
    const float theta = RtClamp(v, 0.0f, 1.0f) * kRtPi;
    const float sinT = std::sin(theta);
    return {sinT * std::cos(phi), sinT * std::sin(phi), std::cos(theta)};
}

inline float RtTexelSolidAngle(uint32_t width, uint32_t height, uint32_t y) {
    if (width == 0u || height == 0u) return 0.0f;
    const float theta = (float(y) + 0.5f) / float(height) * kRtPi;
    return (kRtTwoPi / float(width)) * (kRtPi / float(height)) * std::sin(theta);
}

inline RtFloat3 RtAzimuthElevationToDir(float azimuthDeg, float elevationDeg) {
    const float az = azimuthDeg * kRtDegToRad;
    const float el = elevationDeg * kRtDegToRad;
    const float ce = std::cos(el);
    return {ce * std::cos(az), ce * std::sin(az), std::sin(el)};
}

// ----------------------------------------------------------------------------
// Weather layer and night sky (RtSkyClouds.hlsli)
// ----------------------------------------------------------------------------
// Illuminance of a full moon at brightness 1, against the sun's 15: dim enough to read as night
// once auto exposure has opened up.
inline constexpr float kRtMoonIlluminance = 0.45f;

// Sun and moon share one arc half a day apart, so the moon stands exactly opposite the sun.
inline RtFloat3 RtMoonDirection(const RtHdriSettings& s) {
    const RtFloat3 sun = RtAzimuthElevationToDir(s.procSunAzimuthDeg, s.procSunElevationDeg);
    return {-sun.x, -sun.y, -sun.z};
}

// Places the sun where its day arc has it at the current time. Unlike the weather climate it goes
// all the way under the horizon, so the moon can climb as high as the sun did.
inline void RtPlaceSunOnDayArc(RtHdriSettings& s) {
    const Environment::Vec3 d =
        Environment::DayArcDirection(s.timeOfDayHours, s.sunPathDeg, s.sunNoonHeightDeg);
    float azimuth = 0.0f, elevation = 0.0f;
    Environment::DirectionAngles(d, azimuth, elevation);
    s.procSunAzimuthDeg = azimuth;
    s.procSunElevationDeg = RtClamp(elevation, -89.0f, 89.0f);
}

// The map, a preset or the weather controls place the sun by its angles. When the day arc no longer
// puts it there, finds the time and path that do, keeping the noon height unless the sun stands higher.
inline void RtFollowSun(RtHdriSettings& s) {
    RtHdriSettings arc = s;
    RtPlaceSunOnDayArc(arc);
    const RtFloat3 was = RtAzimuthElevationToDir(s.procSunAzimuthDeg, s.procSunElevationDeg);
    const RtFloat3 is = RtAzimuthElevationToDir(arc.procSunAzimuthDeg, arc.procSunElevationDeg);
    if (was.x * is.x + was.y * is.y + was.z * is.z > 0.99999f) return;
    Environment::DayArcFromAngles(s.procSunAzimuthDeg, s.procSunElevationDeg, s.timeOfDayHours,
                                  s.sunPathDeg, s.sunNoonHeightDeg);
}

inline void RtSetTimeOfDay(RtHdriSettings& s, float hours) {
    RtFollowSun(s);
    s.timeOfDayHours = RtClamp(hours, 0.0f, 24.0f);
    RtPlaceSunOnDayArc(s);
}

// Turns the whole path, keeping the time.
inline void RtSetSunPath(RtHdriSettings& s, float pathDeg) {
    RtFollowSun(s);
    const float turned = std::fmod(pathDeg, 360.0f);
    s.sunPathDeg = turned < 0.0f ? turned + 360.0f : turned;
    RtPlaceSunOnDayArc(s);
}

// The moon lights the scene once the sun is well down.
inline bool RtMoonIsKeyLight(const RtHdriSettings& s) {
    return s.moonBrightness > 0.0f && s.procSunElevationDeg < -3.0f;
}

// 0 in daylight, 1 at night: fades the moon and stars in through dusk.
inline float RtNightWeight(float sunElevationDeg) {
    return 1.0f - RtSmoothstep(-6.0f, 6.0f, sunElevationDeg);
}

// Illuminance the atmosphere and clouds are lit with: the sun's, or the moon's by its phase.
inline float RtKeyIlluminance(const RtHdriSettings& s) {
    if (!RtMoonIsKeyLight(s)) return s.procSunIlluminance;
    const float lit = 0.5f - 0.5f * std::cos(s.moonPhase * kRtTwoPi);
    return kRtMoonIlluminance * s.moonBrightness * (0.15f + 0.85f * lit);
}

// How much a storm or a closed overcast veils the sun, 0..1.
inline float RtSunVeil(const RtHdriSettings& s) {
    return (std::max)(RtSmoothstep(0.35f, 0.95f, s.skyStormDarkness),
                      0.9f * RtSmoothstep(0.75f, 1.0f, s.skyCloudAmount));
}

// The weather and night-sky settings `mirv_rt <name> <value>` edits; status reports each as jsonKey.
struct RtSkyKey {
    const char* name;
    const char* jsonKey;
    float RtHdriSettings::*field;
    float lo;
    float hi;
    bool seededByMap; // SeedMapDefaultSkySunBalance rewrites it on map load
};

inline constexpr RtSkyKey kRtSkyKeys[] = {
    {"sky_clouds",    "rtSkyClouds",    &RtHdriSettings::skyCloudAmount,    0.0f,   1.0f,    true},
    {"sky_storm",     "rtSkyStorm",     &RtHdriSettings::skyStormDarkness,  0.0f,   1.0f,    true},
    {"sky_density",   "rtSkyDensity",   &RtHdriSettings::skyCloudDensity,   0.2f,   2.0f,    false},
    {"sky_height",    "rtSkyHeight",    &RtHdriSettings::skyCloudHeightM,   500.0f, 4000.0f, false},
    {"sky_wind",      "rtSkyWind",      &RtHdriSettings::skyWindSpeedMs,    0.0f,   60.0f,   false},
    {"sky_wind_dir",  "rtSkyWindDir",   &RtHdriSettings::skyWindDirDeg,     0.0f,   360.0f,  false},
    {"sky_wisps",     "rtSkyWisps",     &RtHdriSettings::skyWisps,          0.0f,   1.0f,    false},
    {"sky_contrails", "rtSkyContrails", &RtHdriSettings::skyContrails,      0.0f,   1.0f,    false},
    {"stars",         "rtStars",        &RtHdriSettings::skyStars,          0.0f,   1.0f,    false},
    {"moon",          "rtMoon",         &RtHdriSettings::moonBrightness,    0.0f,   4.0f,    false},
    {"moon_phase",    "rtMoonPhase",    &RtHdriSettings::moonPhase,         0.0f,   1.0f,    false},
    {"moon_size",     "rtMoonSize",     &RtHdriSettings::moonSizeDeg,       0.25f,  10.0f,   false},
};

inline const RtSkyKey* RtFindSkyKey(const std::string& name) {
    for (const RtSkyKey& key : kRtSkyKeys) {
        if (name == key.name) return &key;
    }
    return nullptr;
}

inline RtCloudParams RtBuildCloudParams(const RtHdriSettings& s, double timeSec) {
    const float windRad = s.skyWindDirDeg * kRtDegToRad;
    const float wx = std::cos(windRad), wy = std::sin(windRad);
    // Drift follows the clock of the demo, so the same moment always shows the same sky.
    const double driftKm = double(RtClamp(s.skyWindSpeedMs, 0.0f, 100.0f)) * timeSec * 0.001;
    const RtFloat3 moon = RtMoonDirection(s);
    const bool moonShown = s.moonBrightness > 0.0f && s.procSunElevationDeg < 1.0f;

    RtCloudParams c{};
    c.shape = {RtClamp(s.skyCloudAmount, 0.0f, 1.0f), RtClamp(s.skyCloudDensity, 0.0f, 2.0f),
               RtClamp(s.skyCloudHeightM, 300.0f, 6000.0f) * 0.001f, RtClamp(s.skyStormDarkness, 0.0f, 1.0f)};
    c.wind = {float(double(wx) * driftKm), float(double(wy) * driftKm), RtClamp(s.skyWisps, 0.0f, 1.0f),
              RtClamp(s.skyContrails, 0.0f, 1.0f)};
    c.moon = {moon.x, moon.y, moon.z, RtClamp(s.moonPhase, 0.0f, 1.0f)};
    c.night = {RtClamp(s.skyStars, 0.0f, 1.0f), RtNightWeight(s.procSunElevationDeg),
               moonShown ? RtClamp(s.moonSizeDeg, 0.25f, 10.0f) * 0.5f * kRtDegToRad : 0.0f,
               RtMoonIsKeyLight(s) ? 1.0f : 0.0f};
    c.windDir = {wx, wy, RtClamp(s.moonBrightness, 0.0f, 4.0f), float(timeSec)};
    return c;
}

// Builds orthonormal world->local and local->world 3x3 rotations embedded in RtFloat4x4.
// Yaw rotates around Z-up (+yaw spins sky counter-clockwise from above); tiltPitch tilts
// about local Y; mirror flips local X.
inline void RtBuildHdriTransform(float yawDeg, float tiltPitchDeg, bool mirror,
                                 RtFloat4x4& outWorldToLocal, RtFloat4x4& outLocalToWorld) {
    const float yaw = yawDeg * kRtDegToRad;
    const float pitch = RtClamp(tiltPitchDeg, -30.0f, 30.0f) * kRtDegToRad;
    const float cy = std::cos(yaw), sy = std::sin(yaw);
    const float cp = std::cos(pitch), sp = std::sin(pitch);

    // Local->World: R_z(yaw) * R_y(pitch) * MirrorX
    const float mx = mirror ? -1.0f : 1.0f;
    const float l2w[3][3] = {
        {cy * cp * mx, -sy,  cy * sp},
        {sy * cp * mx,  cy,  sy * sp},
        {    -sp * mx, 0.0f,      cp},
    };

    outLocalToWorld = {};
    outWorldToLocal = {};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            outLocalToWorld.m[r][c] = l2w[r][c];
            outWorldToLocal.m[r][c] = l2w[c][r]; // orthogonal (and involutory mirror): inverse == transpose
        }
        outLocalToWorld.m[r][3] = 0.0f;
        outWorldToLocal.m[r][3] = 0.0f;
    }
    outLocalToWorld.m[3][3] = 1.0f;
    outWorldToLocal.m[3][3] = 1.0f;
}

inline RtFloat3 RtTransformDir(const RtFloat4x4& m, RtFloat3 d) {
    return {
        m.m[0][0] * d.x + m.m[0][1] * d.y + m.m[0][2] * d.z,
        m.m[1][0] * d.x + m.m[1][1] * d.y + m.m[1][2] * d.z,
        m.m[2][0] * d.x + m.m[2][1] * d.y + m.m[2][2] * d.z,
    };
}

// ----------------------------------------------------------------------------
// In-Process Radiance .hdr (RGBE & XYZE) Decoder / Encoder (Strict FP32)
// ----------------------------------------------------------------------------
inline bool RtDecodeRadianceHdr(const uint8_t* data, size_t size, RtHdriImageFp32& out, std::string& error) {
    out = {};
    error.clear();
    if (!data || size < 16u) {
        error = "HDR buffer is empty or truncated";
        return false;
    }

    size_t pos = 0u;
    auto readLine = [&](std::string& line) -> bool {
        if (pos >= size) return false;
        line.clear();
        while (pos < size && data[pos] != '\n') {
            if (data[pos] != '\r') line.push_back(char(data[pos]));
            ++pos;
        }
        if (pos < size && data[pos] == '\n') ++pos;
        return true;
    };

    std::string line;
    if (!readLine(line) || line.size() < 2u || line[0] != '#' || line[1] != '?') {
        error = "Not a Radiance .hdr file (missing #? header)";
        return false;
    }

    bool isXyze = false;
    float headerExposure = 1.0f;
    while (readLine(line) && !line.empty()) {
        if (line.rfind("FORMAT=", 0) == 0) {
            if (line.find("xyze") != std::string::npos || line.find("XYZE") != std::string::npos)
                isXyze = true;
        } else if (line.rfind("EXPOSURE=", 0) == 0) {
            const float ex = std::strtof(line.c_str() + 9, nullptr);
            if (std::isfinite(ex) && ex > 1e-6f && ex < 1e6f)
                headerExposure *= ex;
        }
    }

    if (!readLine(line)) {
        error = "Truncated .hdr: missing resolution line";
        return false;
    }

    // Parse Radiance resolution line: e.g. "-Y 1024 +X 2048" without CRT sscanf deprecation warnings.
    std::string yAxis, xAxis;
    int hRaw = 0, wRaw = 0;
    {
        std::vector<std::string> toks;
        size_t i = 0u;
        while (i < line.size() && toks.size() < 4u) {
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
            const size_t start = i;
            while (i < line.size() && line[i] != ' ' && line[i] != '\t') ++i;
            if (i > start) toks.push_back(line.substr(start, i - start));
        }
        bool ok = (toks.size() == 4u && toks[0].size() == 2u && toks[2].size() == 2u);
        if (ok) {
            yAxis = toks[0];
            xAxis = toks[2];
            char* e1 = nullptr;
            char* e2 = nullptr;
            hRaw = int(std::strtol(toks[1].c_str(), &e1, 10));
            wRaw = int(std::strtol(toks[3].c_str(), &e2, 10));
            ok = (e1 && *e1 == '\0' && e2 && *e2 == '\0');
        }
        if (!ok || wRaw <= 0 || hRaw <= 0 || wRaw > 16384 || hRaw > 8192) {
            error = "Unsupported or invalid .hdr resolution line: " + line;
            return false;
        }
    }

    const bool flipY = (yAxis[0] == '+');
    const bool flipX = (xAxis[0] == '-');
    const uint32_t width = uint32_t(wRaw);
    const uint32_t height = uint32_t(hRaw);
    out.width = width;
    out.height = height;
    out.rgba.assign(size_t(width) * size_t(height) * 4u, 0.0f);

    const float invExposure = (headerExposure > 1e-6f) ? (1.0f / headerExposure) : 1.0f;
    std::vector<uint8_t> scan(size_t(width) * 4u);

    auto storePixel = [&](uint32_t dstY, uint32_t dstX, uint8_t r, uint8_t g, uint8_t b, uint8_t e) {
        const uint32_t fy = flipY ? (height - 1u - dstY) : dstY;
        const uint32_t fx = flipX ? (width - 1u - dstX) : dstX;
        float* p = &out.rgba[(size_t(fy) * size_t(width) + size_t(fx)) * 4u];
        if (e == 0u) {
            p[0] = p[1] = p[2] = 0.0f;
            p[3] = 1.0f;
            return;
        }
        const float scale = std::ldexp(1.0f, int(e) - 136) * invExposure;
        float c0 = float(r) * scale;
        float c1 = float(g) * scale;
        float c2 = float(b) * scale;
        if (isXyze) {
            // CIE XYZ -> linear Rec.709 / sRGB
            const float rr =  3.2404542f * c0 - 1.5371385f * c1 - 0.4985314f * c2;
            const float gg = -0.9692660f * c0 + 1.8760108f * c1 + 0.0415560f * c2;
            const float bb =  0.0556434f * c0 - 0.2040259f * c1 + 1.0572252f * c2;
            c0 = rr; c1 = gg; c2 = bb;
        }
        p[0] = RtSanitizeRadiance(c0);
        p[1] = RtSanitizeRadiance(c1);
        p[2] = RtSanitizeRadiance(c2);
        p[3] = 1.0f;
    };

    for (uint32_t y = 0u; y < height; ++y) {
        if (pos + 4u > size) {
            error = "Truncated .hdr scanline";
            out = {};
            return false;
        }
        const uint8_t b0 = data[pos], b1 = data[pos + 1u], b2 = data[pos + 2u], b3 = data[pos + 3u];
        if (b0 == 2u && b1 == 2u && ((uint32_t(b2) << 8u) | uint32_t(b3)) == width && width >= 8u && width < 32768u) {
            pos += 4u;
            for (uint32_t c = 0u; c < 4u; ++c) {
                uint32_t x = 0u;
                while (x < width) {
                    if (pos >= size) { error = "Truncated .hdr RLE"; out = {}; return false; }
                    uint32_t count = data[pos++];
                    if (count > 128u) {
                        count -= 128u;
                        if (pos >= size || x + count > width) { error = "Invalid .hdr RLE run"; out = {}; return false; }
                        const uint8_t val = data[pos++];
                        for (uint32_t k = 0u; k < count; ++k) scan[size_t(c) * width + x++] = val;
                    } else {
                        if (count == 0u || pos + count > size || x + count > width) { error = "Invalid .hdr RLE literal"; out = {}; return false; }
                        for (uint32_t k = 0u; k < count; ++k) scan[size_t(c) * width + x++] = data[pos++];
                    }
                }
            }
            for (uint32_t x = 0u; x < width; ++x)
                storePixel(y, x, scan[x], scan[width + x], scan[2u * width + x], scan[3u * width + x]);
        } else {
            uint8_t pr = 0u, pg = 0u, pb = 0u, pe = 0u;
            uint32_t shift = 0u;
            for (uint32_t x = 0u; x < width;) {
                if (pos + 4u > size) { error = "Truncated flat .hdr scanline"; out = {}; return false; }
                const uint8_t r = data[pos], g = data[pos + 1u], b = data[pos + 2u], e = data[pos + 3u];
                pos += 4u;
                if (r == 1u && g == 1u && b == 1u && x > 0u) {
                    const uint32_t rep = uint32_t(e) << (shift * 8u);
                    ++shift;
                    for (uint32_t k = 0u; k < rep && x < width; ++k)
                        storePixel(y, x++, pr, pg, pb, pe);
                } else {
                    pr = r; pg = g; pb = b; pe = e; shift = 0u;
                    storePixel(y, x++, r, g, b, e);
                }
            }
        }
    }
    return true;
}

inline bool RtEncodeRadianceHdr(const RtHdriImageFp32& img, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    if (!img.Valid()) return false;
    char hdr[128]{};
    const int n = std::snprintf(hdr, sizeof(hdr),
        "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %u +X %u\n", img.height, img.width);
    if (n <= 0) return false;
    outBytes.insert(outBytes.end(), hdr, hdr + n);
    outBytes.reserve(outBytes.size() + size_t(img.width) * size_t(img.height) * 4u);
    for (uint32_t y = 0u; y < img.height; ++y) {
        for (uint32_t x = 0u; x < img.width; ++x) {
            const float* p = &img.rgba[(size_t(y) * img.width + x) * 4u];
            const float r = RtSanitizeRadiance(p[0]);
            const float g = RtSanitizeRadiance(p[1]);
            const float b = RtSanitizeRadiance(p[2]);
            const float m = (std::max)(r, (std::max)(g, b));
            if (m < 1e-32f) {
                outBytes.push_back(0u); outBytes.push_back(0u); outBytes.push_back(0u); outBytes.push_back(0u);
            } else {
                int exp = 0;
                const float frac = std::frexp(m, &exp);
                const float scale = frac * 256.0f / m;
                outBytes.push_back(uint8_t(RtClamp(r * scale, 0.0f, 255.0f)));
                outBytes.push_back(uint8_t(RtClamp(g * scale, 0.0f, 255.0f)));
                outBytes.push_back(uint8_t(RtClamp(b * scale, 0.0f, 255.0f)));
                outBytes.push_back(uint8_t(std::clamp(exp + 128, 1, 255)));
            }
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// Minimal Self-Contained RFC 1950 / 1951 Zlib/Deflate Inflater (for EXR ZIP/ZIPS)
// ----------------------------------------------------------------------------
namespace Detail {

struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0u;
    size_t bytePos = 0u;
    uint32_t bitBuf = 0u;
    int bitCount = 0;

    bool Ensure(int n) {
        while (bitCount < n) {
            if (bytePos >= size) return false;
            bitBuf |= uint32_t(data[bytePos++]) << uint32_t(bitCount);
            bitCount += 8;
        }
        return true;
    }
    bool ReadBits(int n, uint32_t& out) {
        if (n == 0) { out = 0u; return true; }
        if (!Ensure(n)) return false;
        out = bitBuf & ((1u << uint32_t(n)) - 1u);
        bitBuf >>= uint32_t(n);
        bitCount -= n;
        return true;
    }
    void AlignByte() {
        const int drop = bitCount & 7;
        bitBuf >>= uint32_t(drop);
        bitCount -= drop;
    }
    bool ReadAlignedU16(uint16_t& out) {
        AlignByte();
        uint32_t lo = 0u, hi = 0u;
        if (!ReadBits(8, lo) || !ReadBits(8, hi)) return false;
        out = uint16_t(lo | (hi << 8u));
        return true;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::array<int, kMaxBits + 1> firstCode{};
    std::array<int, kMaxBits + 1> firstSym{};
    std::vector<uint16_t> symbols;

    bool Build(const uint8_t* lengths, size_t numSyms) {
        count.fill(0);
        for (size_t i = 0u; i < numSyms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            if (lengths[i] > 0u) ++count[lengths[i]];
        }
        int code = 0;
        int idx = 0;
        for (int b = 1; b <= kMaxBits; ++b) {
            code = (code + count[b - 1]) << 1;
            firstCode[b] = code;
            firstSym[b] = idx;
            idx += count[b];
        }
        symbols.assign(size_t(idx), 0u);
        std::array<int, kMaxBits + 1> next = firstSym;
        for (size_t i = 0u; i < numSyms; ++i) {
            const uint8_t len = lengths[i];
            if (len > 0u) symbols[size_t(next[len]++)] = uint16_t(i);
        }
        return true;
    }

    bool Decode(BitReader& br, uint16_t& outSym) const {
        int code = 0;
        for (int b = 1; b <= kMaxBits; ++b) {
            uint32_t bit = 0u;
            if (!br.ReadBits(1, bit)) return false;
            code = (code << 1) | int(bit);
            const int diff = code - firstCode[b];
            if (diff >= 0 && diff < count[b]) {
                outSym = symbols[size_t(firstSym[b] + diff)];
                return true;
            }
        }
        return false;
    }
};

inline bool ZlibInflate(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& dst, size_t expectedSize) {
    dst.clear();
    if (!src || srcSize < 6u) return false;
    const uint8_t cmf = src[0], flg = src[1];
    if ((cmf & 0x0Fu) != 8u || (((uint32_t(cmf) << 8u) | uint32_t(flg)) % 31u) != 0u || (flg & 0x20u) != 0u)
        return false;
    dst.reserve(expectedSize);
    BitReader br{src + 2u, srcSize - 2u, 0u, 0u, 0};

    static constexpr uint16_t kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static constexpr uint8_t kLenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static constexpr uint16_t kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static constexpr uint8_t kDistExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    static constexpr uint8_t kCodeOrder[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};

    uint32_t bfinal = 0u;
    do {
        uint32_t btype = 0u;
        if (!br.ReadBits(1, bfinal) || !br.ReadBits(2, btype)) return false;
        if (btype == 0u) {
            uint16_t len = 0u, nlen = 0u;
            if (!br.ReadAlignedU16(len) || !br.ReadAlignedU16(nlen) || uint16_t(len ^ nlen) != 0xFFFFu)
                return false;
            if (dst.size() + len > expectedSize + 64u) return false;
            for (uint16_t i = 0u; i < len; ++i) {
                uint32_t byteVal = 0u;
                if (!br.ReadBits(8, byteVal)) return false;
                dst.push_back(uint8_t(byteVal));
            }
        } else if (btype == 1u || btype == 2u) {
            HuffTable litLen, dist;
            if (btype == 1u) {
                std::array<uint8_t, 288> ll{};
                for (int i = 0; i <= 143; ++i) ll[i] = 8u;
                for (int i = 144; i <= 255; ++i) ll[i] = 9u;
                for (int i = 256; i <= 279; ++i) ll[i] = 7u;
                for (int i = 280; i <= 287; ++i) ll[i] = 8u;
                std::array<uint8_t, 32> dl{};
                dl.fill(5u);
                if (!litLen.Build(ll.data(), ll.size()) || !dist.Build(dl.data(), dl.size())) return false;
            } else {
                uint32_t hlit = 0u, hdist = 0u, hclen = 0u;
                if (!br.ReadBits(5, hlit) || !br.ReadBits(5, hdist) || !br.ReadBits(4, hclen)) return false;
                hlit += 257u; hdist += 1u; hclen += 4u;
                if (hlit > 286u || hdist > 30u) return false;
                std::array<uint8_t, 19> clLens{};
                for (uint32_t i = 0u; i < hclen; ++i) {
                    uint32_t v = 0u;
                    if (!br.ReadBits(3, v)) return false;
                    clLens[kCodeOrder[i]] = uint8_t(v);
                }
                HuffTable clTable;
                if (!clTable.Build(clLens.data(), clLens.size())) return false;
                std::vector<uint8_t> lengths(hlit + hdist, 0u);
                size_t idx = 0u;
                while (idx < lengths.size()) {
                    uint16_t sym = 0u;
                    if (!clTable.Decode(br, sym)) return false;
                    if (sym < 16u) {
                        lengths[idx++] = uint8_t(sym);
                    } else if (sym == 16u) {
                        uint32_t rep = 0u;
                        if (idx == 0u || !br.ReadBits(2, rep)) return false;
                        rep += 3u;
                        const uint8_t prev = lengths[idx - 1u];
                        if (idx + rep > lengths.size()) return false;
                        for (uint32_t k = 0u; k < rep; ++k) lengths[idx++] = prev;
                    } else if (sym == 17u) {
                        uint32_t rep = 0u;
                        if (!br.ReadBits(3, rep)) return false;
                        rep += 3u;
                        if (idx + rep > lengths.size()) return false;
                        idx += rep;
                    } else if (sym == 18u) {
                        uint32_t rep = 0u;
                        if (!br.ReadBits(7, rep)) return false;
                        rep += 11u;
                        if (idx + rep > lengths.size()) return false;
                        idx += rep;
                    } else {
                        return false;
                    }
                }
                if (!litLen.Build(lengths.data(), hlit) || !dist.Build(lengths.data() + hlit, hdist))
                    return false;
            }

            for (;;) {
                uint16_t sym = 0u;
                if (!litLen.Decode(br, sym)) return false;
                if (sym < 256u) {
                    if (dst.size() >= expectedSize + 64u) return false;
                    dst.push_back(uint8_t(sym));
                } else if (sym == 256u) {
                    break;
                } else {
                    const uint32_t lidx = uint32_t(sym) - 257u;
                    if (lidx >= 29u) return false;
                    uint32_t extra = 0u;
                    if (!br.ReadBits(kLenExtra[lidx], extra)) return false;
                    const uint32_t matchLen = kLenBase[lidx] + extra;
                    uint16_t dsym = 0u;
                    if (!dist.Decode(br, dsym) || dsym >= 30u) return false;
                    uint32_t dextra = 0u;
                    if (!br.ReadBits(kDistExtra[dsym], dextra)) return false;
                    const uint32_t matchDist = kDistBase[dsym] + dextra;
                    if (matchDist == 0u || matchDist > dst.size() || dst.size() + matchLen > expectedSize + 64u)
                        return false;
                    for (uint32_t k = 0u; k < matchLen; ++k)
                        dst.push_back(dst[dst.size() - matchDist]);
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);
    return true;
}

inline bool ExrRleDecompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& dst, size_t expectedSize) {
    dst.clear();
    dst.reserve(expectedSize);
    size_t p = 0u;
    while (p < srcSize) {
        const int8_t count = int8_t(src[p++]);
        if (count < 0) {
            const size_t lit = size_t(-int(count));
            if (p + lit > srcSize || dst.size() + lit > expectedSize) return false;
            dst.insert(dst.end(), src + p, src + p + lit);
            p += lit;
        } else {
            const size_t run = size_t(count) + 1u;
            if (p >= srcSize || dst.size() + run > expectedSize) return false;
            const uint8_t val = src[p++];
            dst.insert(dst.end(), run, val);
        }
    }
    return dst.size() == expectedSize;
}

inline void ExrReconstructAndDeinterleave(std::vector<uint8_t>& buf) {
    // OpenEXR predictor reconstruction + even/odd byte de-interleaving.
    for (size_t i = 1u; i < buf.size(); ++i) {
        const int d = int(buf[i - 1u]) + int(buf[i]) - 128;
        buf[i] = uint8_t(d & 0xFF);
    }
    std::vector<uint8_t> out(buf.size());
    const size_t half = (buf.size() + 1u) / 2u;
    size_t t1 = 0u, t2 = half;
    for (size_t i = 0u; i < buf.size(); ++i)
        out[i] = ((i & 1u) == 0u) ? buf[t1++] : buf[t2++];
    buf.swap(out);
}

} // namespace Detail

// ----------------------------------------------------------------------------
// In-Process OpenEXR Scanline Decoder (NONE, RLE, ZIPS, ZIP; HALF & FLOAT)
// Returns false with outUnsupportedCompression=true for PIZ/DWAA/DWAB/PXR24/tiled
// so RtHdriSky.cpp can delegate to linked OpenEXR Imf::RgbaInputFile.
// ----------------------------------------------------------------------------
inline bool RtDecodeOpenExrMemory(const uint8_t* data, size_t size, RtHdriImageFp32& out,
                                  std::string& error, bool* outUnsupportedCompression = nullptr) {
    out = {};
    error.clear();
    if (outUnsupportedCompression) *outUnsupportedCompression = false;
    if (!data || size < 16u) { error = "EXR buffer too small"; return false; }

    auto rdU32 = [&](size_t at) -> uint32_t {
        uint32_t v = 0u;
        std::memcpy(&v, data + at, 4u);
        return v;
    };
    auto rdI32 = [&](size_t at) -> int32_t {
        int32_t v = 0;
        std::memcpy(&v, data + at, 4u);
        return v;
    };
    auto rdU64 = [&](size_t at) -> uint64_t {
        uint64_t v = 0u;
        std::memcpy(&v, data + at, 8u);
        return v;
    };

    if (rdU32(0u) != 20000630u) { error = "Invalid OpenEXR magic"; return false; }
    const uint32_t verFlags = rdU32(4u);
    if ((verFlags & 0xFFu) != 2u || (verFlags & 0x1E00u) != 0u) {
        if (outUnsupportedCompression) *outUnsupportedCompression = true;
        error = "Tiled/deep/multipart OpenEXR requires full OpenEXR library";
        return false;
    }

    struct ExrChannel {
        std::string name;
        int32_t pixelType = 1; // 1 = HALF, 2 = FLOAT
        int32_t xSampling = 1, ySampling = 1;
        int targetComp = -1;   // 0=R, 1=G, 2=B, 3=A, 4=Y(luma)
    };

    std::vector<ExrChannel> channels;
    uint8_t compression = 0u;
    uint8_t lineOrder = 0u;
    int32_t xMin = 0, yMin = 0, xMax = -1, yMax = -1;
    bool hasDataWindow = false;

    size_t pos = 8u;
    while (pos < size) {
        if (data[pos] == 0u) { ++pos; break; }
        const size_t nameStart = pos;
        while (pos < size && data[pos] != 0u) ++pos;
        if (pos >= size) { error = "Truncated EXR header attribute name"; return false; }
        const std::string attrName(reinterpret_cast<const char*>(data + nameStart), pos - nameStart);
        ++pos;
        const size_t typeStart = pos;
        while (pos < size && data[pos] != 0u) ++pos;
        if (pos + 5u > size) { error = "Truncated EXR header attribute type"; return false; }
        const std::string attrType(reinterpret_cast<const char*>(data + typeStart), pos - typeStart);
        ++pos;
        const uint32_t attrSize = rdU32(pos);
        pos += 4u;
        if (pos + attrSize > size) { error = "Truncated EXR attribute payload"; return false; }

        if (attrName == "channels" && attrType == "chlist") {
            size_t cp = pos;
            const size_t cend = pos + attrSize;
            while (cp < cend && data[cp] != 0u) {
                const size_t cnStart = cp;
                while (cp < cend && data[cp] != 0u) ++cp;
                if (cp + 17u > cend) { error = "Malformed EXR chlist"; return false; }
                ExrChannel ch;
                ch.name.assign(reinterpret_cast<const char*>(data + cnStart), cp - cnStart);
                ++cp;
                ch.pixelType = rdI32(cp);
                // skip pLinear(1) + reserved(3)
                ch.xSampling = rdI32(cp + 8u);
                ch.ySampling = rdI32(cp + 12u);
                cp += 16u;
                if (ch.name == "R" || ch.name == "r") ch.targetComp = 0;
                else if (ch.name == "G" || ch.name == "g") ch.targetComp = 1;
                else if (ch.name == "B" || ch.name == "b") ch.targetComp = 2;
                else if (ch.name == "A" || ch.name == "a") ch.targetComp = 3;
                else if (ch.name == "Y" || ch.name == "y") ch.targetComp = 4;
                channels.push_back(std::move(ch));
            }
        } else if (attrName == "compression" && attrSize >= 1u) {
            compression = data[pos];
        } else if (attrName == "lineOrder" && attrSize >= 1u) {
            lineOrder = data[pos];
        } else if (attrName == "dataWindow" && attrSize == 16u) {
            xMin = rdI32(pos);
            yMin = rdI32(pos + 4u);
            xMax = rdI32(pos + 8u);
            yMax = rdI32(pos + 12u);
            hasDataWindow = true;
        }
        pos += attrSize;
    }

    if (!hasDataWindow || xMax < xMin || yMax < yMin || channels.empty()) {
        error = "Incomplete OpenEXR header";
        return false;
    }
    const uint32_t width = uint32_t(xMax - xMin + 1);
    const uint32_t height = uint32_t(yMax - yMin + 1);
    if (width == 0u || height == 0u || width > 16384u || height > 8192u) {
        error = "Unsupported OpenEXR dimensions";
        return false;
    }

    uint32_t linesPerBlock = 1u;
    if (compression == 0u || compression == 1u || compression == 2u) {
        linesPerBlock = 1u;
    } else if (compression == 3u) {
        linesPerBlock = 16u;
    } else {
        if (outUnsupportedCompression) *outUnsupportedCompression = true;
        error = "OpenEXR compression mode requires full OpenEXR library";
        return false;
    }

    size_t bytesPerLine = 0u;
    for (const auto& ch : channels) {
        if (ch.xSampling != 1 || ch.ySampling != 1) {
            if (outUnsupportedCompression) *outUnsupportedCompression = true;
            error = "Subsampled OpenEXR channels require full OpenEXR library";
            return false;
        }
        const size_t bpp = (ch.pixelType == 1) ? 2u : (ch.pixelType == 2 || ch.pixelType == 0) ? 4u : 0u;
        if (bpp == 0u) { error = "Unknown OpenEXR channel pixelType"; return false; }
        bytesPerLine += size_t(width) * bpp;
    }

    const uint32_t numBlocks = (height + linesPerBlock - 1u) / linesPerBlock;
    if (pos + size_t(numBlocks) * 8u > size) { error = "Truncated OpenEXR offset table"; return false; }
    std::vector<uint64_t> offsets(numBlocks);
    for (uint32_t b = 0u; b < numBlocks; ++b) offsets[b] = rdU64(pos + size_t(b) * 8u);

    out.width = width;
    out.height = height;
    out.rgba.assign(size_t(width) * size_t(height) * 4u, 0.0f);
    for (size_t i = 0u; i < size_t(width) * size_t(height); ++i) out.rgba[i * 4u + 3u] = 1.0f;

    std::vector<uint8_t> rawBlock;
    for (uint32_t b = 0u; b < numBlocks; ++b) {
        const size_t blkAt = size_t(offsets[b]);
        if (blkAt + 8u > size) { error = "OpenEXR block offset out of range"; out = {}; return false; }
        const int32_t yCoord = rdI32(blkAt);
        const uint32_t packedBytes = rdU32(blkAt + 4u);
        if (blkAt + 8u + packedBytes > size) { error = "Truncated OpenEXR block"; out = {}; return false; }
        const int32_t relY = yCoord - yMin;
        if (relY < 0 || uint32_t(relY) >= height) continue;
        const uint32_t blkLines = (std::min)(linesPerBlock, height - uint32_t(relY));
        const size_t expectedBytes = size_t(blkLines) * bytesPerLine;
        const uint8_t* payload = data + blkAt + 8u;

        const uint8_t* decoded = payload;
        if (compression == 0u || packedBytes == expectedBytes) {
            if (packedBytes < expectedBytes) { error = "Short uncompressed EXR block"; out = {}; return false; }
            decoded = payload;
        } else if (compression == 1u) {
            if (!Detail::ExrRleDecompress(payload, packedBytes, rawBlock, expectedBytes)) {
                error = "EXR RLE decompression failed"; out = {}; return false;
            }
            Detail::ExrReconstructAndDeinterleave(rawBlock);
            decoded = rawBlock.data();
        } else if (compression == 2u || compression == 3u) {
            if (!Detail::ZlibInflate(payload, packedBytes, rawBlock, expectedBytes) || rawBlock.size() != expectedBytes) {
                error = "EXR ZIP decompression failed"; out = {}; return false;
            }
            Detail::ExrReconstructAndDeinterleave(rawBlock);
            decoded = rawBlock.data();
        }

        size_t cursor = 0u;
        for (uint32_t ly = 0u; ly < blkLines; ++ly) {
            const uint32_t dstY = (lineOrder == 1u) ? (height - 1u - (uint32_t(relY) + ly)) : (uint32_t(relY) + ly);
            for (const auto& ch : channels) {
                const size_t bpp = (ch.pixelType == 1) ? 2u : 4u;
                if (ch.targetComp >= 0) {
                    for (uint32_t x = 0u; x < width; ++x) {
                        float val = 0.0f;
                        if (ch.pixelType == 1) {
                            uint16_t h = 0u;
                            std::memcpy(&h, decoded + cursor + size_t(x) * 2u, 2u);
                            val = RtHalfToFloat(h);
                        } else if (ch.pixelType == 2) {
                            std::memcpy(&val, decoded + cursor + size_t(x) * 4u, 4u);
                        }
                        float* dstPx = &out.rgba[(size_t(dstY) * width + x) * 4u];
                        if (ch.targetComp == 4) {
                            const float s = RtSanitizeRadiance(val);
                            dstPx[0] = dstPx[1] = dstPx[2] = s;
                        } else if (ch.targetComp == 3) {
                            dstPx[3] = std::isfinite(val) ? RtSaturate(val) : 1.0f;
                        } else {
                            dstPx[ch.targetComp] = RtSanitizeRadiance(val);
                        }
                    }
                }
                cursor += size_t(width) * bpp;
            }
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// FP32 Box Downsample, Dominant Sun Extraction & Energy-Conserving Separation
// (Prevents FP16 +INF solar-disc overflow before quantization to RGBA16F!)
// ----------------------------------------------------------------------------
inline RtHdriImageFp32 RtDownsampleFp32(const RtHdriImageFp32& src, uint32_t dstW, uint32_t dstH) {
    RtHdriImageFp32 dst;
    if (!src.Valid() || dstW == 0u || dstH == 0u) return dst;
    dst.width = dstW;
    dst.height = dstH;
    dst.rgba.assign(size_t(dstW) * size_t(dstH) * 4u, 0.0f);

    const float scaleX = float(src.width) / float(dstW);
    const float scaleY = float(src.height) / float(dstH);
    for (uint32_t y = 0u; y < dstH; ++y) {
        const uint32_t y0 = uint32_t(std::floor(float(y) * scaleY));
        const uint32_t y1 = (std::min)(src.height, (std::max)(y0 + 1u, uint32_t(std::ceil(float(y + 1u) * scaleY))));
        for (uint32_t x = 0u; x < dstW; ++x) {
            const uint32_t x0 = uint32_t(std::floor(float(x) * scaleX));
            const uint32_t x1 = (std::min)(src.width, (std::max)(x0 + 1u, uint32_t(std::ceil(float(x + 1u) * scaleX))));
            double sr = 0.0, sg = 0.0, sb = 0.0;
            uint32_t count = 0u;
            for (uint32_t sy = y0; sy < y1; ++sy) {
                for (uint32_t sx = x0; sx < x1; ++sx) {
                    const float* p = &src.rgba[(size_t(sy) * src.width + sx) * 4u];
                    sr += RtSanitizeRadiance(p[0]);
                    sg += RtSanitizeRadiance(p[1]);
                    sb += RtSanitizeRadiance(p[2]);
                    ++count;
                }
            }
            const float inv = count > 0u ? (1.0f / float(count)) : 0.0f;
            float* outP = &dst.rgba[(size_t(y) * dstW + x) * 4u];
            outP[0] = float(sr) * inv;
            outP[1] = float(sg) * inv;
            outP[2] = float(sb) * inv;
            outP[3] = 1.0f;
        }
    }
    return dst;
}

inline RtExtractedSun RtExtractSunAndSeparateFp32(
    const RtHdriImageFp32& rawFp32,
    const RtHdriSettings& settings,
    RtHdriImageFp32* outBackdropClamped = nullptr,
    RtHdriImageFp32* outLightingSubtracted = nullptr)
{
    RtExtractedSun sun{};
    if (!rawFp32.Valid()) return sun;

    const RtHdriImageFp32 work = (rawFp32.width == kRtCdfWidth && rawFp32.height == kRtCdfHeight)
        ? rawFp32
        : RtDownsampleFp32(rawFp32, kRtCdfWidth, kRtCdfHeight);

    const uint32_t W = work.width;
    const uint32_t H = work.height;
    const float minSinZ = -std::sin(5.0f * kRtDegToRad); // allow low sunset peaks down to -5 deg

    // 1. Upper-hemisphere luminance + 3x3 median prefilter for robust peak detection.
    std::vector<float> upperLums;
    upperLums.reserve(size_t(W) * size_t(H / 2u + 8u));
    float bestMed = -1.0f;
    uint32_t peakX = 0u, peakY = 0u;

    auto readLum = [&](int x, int y) -> float {
        const uint32_t wx = uint32_t((x % int(W) + int(W)) % int(W));
        const uint32_t wy = uint32_t(std::clamp(y, 0, int(H) - 1));
        const float* p = &work.rgba[(size_t(wy) * W + wx) * 4u];
        return RtLuminance({p[0], p[1], p[2]});
    };

    for (uint32_t y = 0u; y < H; ++y) {
        const float v = (float(y) + 0.5f) / float(H);
        const float cosTheta = std::cos(v * kRtPi);
        if (cosTheta < minSinZ) continue;
        for (uint32_t x = 0u; x < W; ++x) {
            const float lCenter = readLum(int(x), int(y));
            upperLums.push_back(lCenter);
            // 3x3 median prevents single-pixel firefly artifacts from hijacking peak direction.
            std::array<float, 9> nb{};
            int ni = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    nb[size_t(ni++)] = readLum(int(x) + dx, int(y) + dy);
            std::nth_element(nb.begin(), nb.begin() + 4, nb.end());
            const float med = nb[4];
            if (med > bestMed) {
                bestMed = med;
                peakX = x;
                peakY = y;
            }
        }
    }

    float sky90 = 0.0f;
    if (!upperLums.empty()) {
        const size_t idx90 = size_t(double(upperLums.size() - 1u) * 0.90);
        std::nth_element(upperLums.begin(), upperLums.begin() + idx90, upperLums.end());
        sky90 = upperLums[idx90];
    }

    const RtFloat3 peakDir = RtEquirectUvToDir(
        (float(peakX) + 0.5f) / float(W), (float(peakY) + 0.5f) / float(H));
    sun.peakLuminance = (std::max)(bestMed, 0.0f);
    sun.sky90Luminance = sky90;

    // 2. Annulus background radiance (8..12 degrees around peakDir) + sun lobe threshold.
    const float cosCone8 = std::cos(8.0f * kRtDegToRad);
    const float cosCone12 = std::cos(12.0f * kRtDegToRad);
    double bgR = 0.0, bgG = 0.0, bgB = 0.0, bgW = 0.0;
    for (uint32_t y = 0u; y < H; ++y) {
        const float v = (float(y) + 0.5f) / float(H);
        const float dOmega = RtTexelSolidAngle(W, H, y);
        for (uint32_t x = 0u; x < W; ++x) {
            const RtFloat3 d = RtEquirectUvToDir((float(x) + 0.5f) / float(W), v);
            const float cd = RtDot3(d, peakDir);
            if (cd < cosCone8 && cd >= cosCone12) {
                const float* p = &work.rgba[(size_t(y) * W + x) * 4u];
                bgR += double(p[0]) * dOmega;
                bgG += double(p[1]) * dOmega;
                bgB += double(p[2]) * dOmega;
                bgW += double(dOmega);
            }
        }
    }
    if (bgW > 1e-10) {
        sun.bgRadiance = {float(bgR / bgW), float(bgG / bgW), float(bgB / bgW)};
    }

    const float contrastRatio = sun.peakLuminance / (std::max)(sky90, 1e-4f);
    sun.confidence = RtSmoothstep(3.0f, 6.0f, contrastRatio);
    const float thresh = (std::max)(5.0f * sky90, 0.15f * sun.peakLuminance);

    // 3. Connected lobe integration in FP32 inside 8 deg cone.
    double eR = 0.0, eG = 0.0, eB = 0.0;
    double cX = 0.0, cY = 0.0, cZ = 0.0, wSum = 0.0;
    struct LobeSample { RtFloat3 dir; double weight; };
    std::vector<LobeSample> lobeSamples;
    if (sun.confidence > 1e-4f) {
        for (uint32_t y = 0u; y < H; ++y) {
            const float v = (float(y) + 0.5f) / float(H);
            const float dOmega = RtTexelSolidAngle(W, H, y);
            for (uint32_t x = 0u; x < W; ++x) {
                const RtFloat3 d = RtEquirectUvToDir((float(x) + 0.5f) / float(W), v);
                if (RtDot3(d, peakDir) < cosCone8) continue;
                const float* p = &work.rgba[(size_t(y) * W + x) * 4u];
                const float l = RtLuminance({p[0], p[1], p[2]});
                if (l <= thresh) continue;
                const float dR = (std::max)(0.0f, p[0] - sun.bgRadiance.x);
                const float dG = (std::max)(0.0f, p[1] - sun.bgRadiance.y);
                const float dB = (std::max)(0.0f, p[2] - sun.bgRadiance.z);
                const double w = double(RtLuminance({dR, dG, dB})) * double(dOmega);
                if (w <= 0.0) continue;
                eR += double(dR) * dOmega;
                eG += double(dG) * dOmega;
                eB += double(dB) * dOmega;
                cX += double(d.x) * w;
                cY += double(d.y) * w;
                cZ += double(d.z) * w;
                wSum += w;
                lobeSamples.push_back({d, w});
            }
        }
    }

    if (wSum > 1e-12 && sun.confidence > 1e-4f) {
        sun.directionLocal = RtNormalize3({float(cX / wSum), float(cY / wSum), float(cZ / wSum)});
        sun.illuminance = {float(eR * sun.confidence), float(eG * sun.confidence), float(eB * sun.confidence)};
        double varAngle = 0.0;
        for (const auto& s : lobeSamples) {
            const float a = std::acos(RtClamp(RtDot3(s.dir, sun.directionLocal), -1.0f, 1.0f));
            varAngle += s.weight * double(a) * double(a);
        }
        const float sigma = std::sqrt(float(varAngle / wSum));
        sun.angularRadiusRad = RtClamp(1.41421356f * sigma, 0.265f * kRtDegToRad, 6.0f * kRtDegToRad);
        sun.solidAngleSr = kRtTwoPi * (1.0f - std::cos(sun.angularRadiusRad));
        const float ilum = (std::max)(RtLuminance(sun.illuminance), 1e-6f);
        sun.colorNormalized = {sun.illuminance.x / ilum, sun.illuminance.y / ilum, sun.illuminance.z / ilum};
    } else {
        sun.directionLocal = peakDir;
        sun.illuminance = {0.0f, 0.0f, 0.0f};
        sun.angularRadiusRad = 0.2665f * kRtDegToRad;
        sun.solidAngleSr = kRtTwoPi * (1.0f - std::cos(sun.angularRadiusRad));
        sun.colorNormalized = {1.0f, 1.0f, 1.0f};
        sun.confidence = 0.0f;
    }

    // 4. Produce FP16-safe Backdrop (<= 65000) and Sun-Subtracted Lighting (<= 4096) maps.
    if (outBackdropClamped) {
        outBackdropClamped->width = rawFp32.width;
        outBackdropClamped->height = rawFp32.height;
        outBackdropClamped->rgba.resize(rawFp32.rgba.size());
        for (size_t i = 0u; i < rawFp32.rgba.size(); i += 4u) {
            outBackdropClamped->rgba[i + 0u] = RtSanitizeRadiance(rawFp32.rgba[i + 0u], kRtFp16SafeMax);
            outBackdropClamped->rgba[i + 1u] = RtSanitizeRadiance(rawFp32.rgba[i + 1u], kRtFp16SafeMax);
            outBackdropClamped->rgba[i + 2u] = RtSanitizeRadiance(rawFp32.rgba[i + 2u], kRtFp16SafeMax);
            outBackdropClamped->rgba[i + 3u] = 1.0f;
        }
    }

    if (outLightingSubtracted) {
        const RtHdriImageFp32 base = (rawFp32.width <= kRtLightingWidth && rawFp32.height <= kRtLightingHeight)
            ? rawFp32
            : RtDownsampleFp32(rawFp32, kRtLightingWidth, kRtLightingHeight);
        outLightingSubtracted->width = base.width;
        outLightingSubtracted->height = base.height;
        outLightingSubtracted->rgba.resize(base.rgba.size());

        // Upper-hemisphere mean for BounceFloorBlend lower hemisphere.
        double uhR = 0.0, uhG = 0.0, uhB = 0.0, uhW = 0.0;
        for (uint32_t y = 0u; y < base.height; ++y) {
            const float v = (float(y) + 0.5f) / float(base.height);
            const float cosT = std::cos(v * kRtPi);
            if (cosT <= 0.0f) continue;
            const float w = RtTexelSolidAngle(base.width, base.height, y) * cosT;
            for (uint32_t x = 0u; x < base.width; ++x) {
                const float* p = &base.rgba[(size_t(y) * base.width + x) * 4u];
                uhR += double((std::min)(p[0], kRtLightingEnvMax)) * w;
                uhG += double((std::min)(p[1], kRtLightingEnvMax)) * w;
                uhB += double((std::min)(p[2], kRtLightingEnvMax)) * w;
                uhW += double(w);
            }
        }
        const RtFloat3 bounceFloor = {
            float(uhR / (std::max)(uhW, 1e-6)) * settings.groundAlbedo.x,
            float(uhG / (std::max)(uhW, 1e-6)) * settings.groundAlbedo.y,
            float(uhB / (std::max)(uhW, 1e-6)) * settings.groundAlbedo.z,
        };

        for (uint32_t y = 0u; y < base.height; ++y) {
            const float v = (float(y) + 0.5f) / float(base.height);
            for (uint32_t x = 0u; x < base.width; ++x) {
                const float u = (float(x) + 0.5f) / float(base.width);
                const RtFloat3 d = RtEquirectUvToDir(u, v);
                const float* sp = &base.rgba[(size_t(y) * base.width + x) * 4u];
                float r = RtSanitizeRadiance(sp[0]);
                float g = RtSanitizeRadiance(sp[1]);
                float b = RtSanitizeRadiance(sp[2]);

                // Energy-conserving sun subtraction inside 8-degree lobe.
                if (settings.autoExtractSun && sun.confidence > 1e-4f && RtDot3(d, peakDir) >= cosCone8) {
                    const float l = RtLuminance({r, g, b});
                    if (l > thresh) {
                        r -= (std::max)(0.0f, r - sun.bgRadiance.x) * sun.confidence;
                        g -= (std::max)(0.0f, g - sun.bgRadiance.y) * sun.confidence;
                        b -= (std::max)(0.0f, b - sun.bgRadiance.z) * sun.confidence;
                    }
                }

                // Horizon / lower-hemisphere ground projection.
                if (settings.groundMode == RtHdriGroundMode::BounceFloorBlend) {
                    const float zShift = d.z - settings.horizonOffset;
                    const float t = RtSmoothstep(-settings.horizonSoftness, settings.horizonSoftness, zShift);
                    r = bounceFloor.x * (1.0f - t) + r * t;
                    g = bounceFloor.y * (1.0f - t) + g * t;
                    b = bounceFloor.z * (1.0f - t) + b * t;
                }

                float* dp = &outLightingSubtracted->rgba[(size_t(y) * base.width + x) * 4u];
                dp[0] = RtSanitizeRadiance(r, kRtLightingEnvMax);
                dp[1] = RtSanitizeRadiance(g, kRtLightingEnvMax);
                dp[2] = RtSanitizeRadiance(b, kRtLightingEnvMax);
                dp[3] = 1.0f;
            }
        }
    }

    return sun;
}

// ----------------------------------------------------------------------------
// 2D Marginal + Conditional CDF Importance Sampling (Exact Solid-Angle PDF)
// ----------------------------------------------------------------------------
inline RtEnvCdf2D RtBuildEnvCdf2D(const RtHdriImageFp32& lightingEnv) {
    RtEnvCdf2D cdf;
    if (!lightingEnv.Valid()) return cdf;
    const RtHdriImageFp32 grid = (lightingEnv.width == kRtCdfWidth && lightingEnv.height == kRtCdfHeight)
        ? lightingEnv
        : RtDownsampleFp32(lightingEnv, kRtCdfWidth, kRtCdfHeight);

    const uint32_t W = grid.width;
    const uint32_t H = grid.height;
    cdf.width = W;
    cdf.height = H;
    cdf.marginal.assign(H, 0.0f);
    cdf.conditional.assign(size_t(W) * size_t(H), 0.0f);
    cdf.lumGrid.assign(size_t(W) * size_t(H), 0.0f);

    double lumSum = 0.0;
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            const float* p = &grid.rgba[(size_t(y) * W + x) * 4u];
            const float l = RtLuminance({p[0], p[1], p[2]});
            cdf.lumGrid[size_t(y) * W + x] = l;
            lumSum += double(l);
        }
    }
    cdf.meanLuminance = float(lumSum / double(size_t(W) * size_t(H)));
    const float floorEps = (std::max)(0.02f * cdf.meanLuminance, 1e-5f);

    double totalW = 0.0;
    std::vector<double> rowSums(H, 0.0);
    for (uint32_t y = 0u; y < H; ++y) {
        const float sinT = std::sin((float(y) + 0.5f) / float(H) * kRtPi);
        double rowAcc = 0.0;
        for (uint32_t x = 0u; x < W; ++x) {
            const float lAdj = cdf.lumGrid[size_t(y) * W + x] + floorEps;
            cdf.lumGrid[size_t(y) * W + x] = lAdj;
            rowAcc += double(lAdj) * double(sinT);
            cdf.conditional[size_t(y) * W + x] = float(rowAcc);
        }
        rowSums[y] = rowAcc;
        const float invRow = (rowAcc > 1e-20) ? float(1.0 / rowAcc) : 0.0f;
        for (uint32_t x = 0u; x < W; ++x)
            cdf.conditional[size_t(y) * W + x] = (x + 1u == W) ? 1.0f : RtSaturate(cdf.conditional[size_t(y) * W + x] * invRow);
        totalW += rowAcc;
    }

    cdf.totalWeight = float(totalW);
    double margAcc = 0.0;
    const double invTotal = (totalW > 1e-20) ? (1.0 / totalW) : 0.0;
    for (uint32_t y = 0u; y < H; ++y) {
        margAcc += rowSums[y];
        cdf.marginal[y] = (y + 1u == H) ? 1.0f : RtSaturate(float(margAcc * invTotal));
    }
    return cdf;
}

inline float RtEvalEnvPdf2D(const RtEnvCdf2D& cdf, RtFloat3 dirLocal) {
    if (cdf.width == 0u || cdf.height == 0u || cdf.totalWeight <= 1e-20f)
        return 1.0f / (4.0f * kRtPi);
    const RtFloat2 uv = RtDirToEquirectUv(dirLocal);
    const uint32_t x = (std::min)(uint32_t(uv.x * float(cdf.width)), cdf.width - 1u);
    const uint32_t y = (std::min)(uint32_t(uv.y * float(cdf.height)), cdf.height - 1u);
    const float lAdj = cdf.lumGrid[size_t(y) * cdf.width + x];
    // sin(theta) cancels cleanly between weight = lAdj * sin(theta) and dOmega = (2*pi/W)*(pi/H)*sin(theta).
    return (float(cdf.width) * float(cdf.height) / (2.0f * kRtPi * kRtPi)) * (lAdj / cdf.totalWeight);
}

inline RtFloat3 RtSampleEnvCdf2D(const RtEnvCdf2D& cdf, float u1, float u2, float& outPdf) {
    if (cdf.width == 0u || cdf.height == 0u || cdf.totalWeight <= 1e-20f) {
        outPdf = 1.0f / (4.0f * kRtPi);
        return RtEquirectUvToDir(u1, u2);
    }
    u1 = RtClamp(u1, 0.0f, 0.9999999f);
    u2 = RtClamp(u2, 0.0f, 0.9999999f);

    // Binary search marginal CDF for row y.
    uint32_t lo = 0u, hi = cdf.height - 1u;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) >> 1u;
        if (cdf.marginal[mid] < u1) lo = mid + 1u;
        else hi = mid;
    }
    const uint32_t y = lo;
    const float prevM = (y > 0u) ? cdf.marginal[y - 1u] : 0.0f;
    const float dv = (cdf.marginal[y] > prevM) ? ((u1 - prevM) / (cdf.marginal[y] - prevM)) : 0.5f;

    // Binary search conditional CDF row y for column x.
    const float* row = &cdf.conditional[size_t(y) * cdf.width];
    lo = 0u; hi = cdf.width - 1u;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) >> 1u;
        if (row[mid] < u2) lo = mid + 1u;
        else hi = mid;
    }
    const uint32_t x = lo;
    const float prevC = (x > 0u) ? row[x - 1u] : 0.0f;
    const float du = (row[x] > prevC) ? ((u2 - prevC) / (row[x] - prevC)) : 0.5f;

    const float u = (float(x) + du) / float(cdf.width);
    const float v = (float(y) + dv) / float(cdf.height);
    const RtFloat3 dir = RtEquirectUvToDir(u, v);
    const float lAdj = cdf.lumGrid[size_t(y) * cdf.width + x];
    outPdf = (float(cdf.width) * float(cdf.height) / (2.0f * kRtPi * kRtPi)) * (lAdj / cdf.totalWeight);
    return dir;
}

// ----------------------------------------------------------------------------
// Diffuse Irradiance L2 Spherical Harmonics (Sloan Optimal Polynomial Packing)
// ----------------------------------------------------------------------------
inline RtDiffuseSh9 RtComputeDiffuseSh9(const RtHdriImageFp32& lightingEnv) {
    RtDiffuseSh9 sh{};
    if (!lightingEnv.Valid()) return sh;
    const uint32_t W = lightingEnv.width;
    const uint32_t H = lightingEnv.height;

    double c[9][3]{};
    // Orthonormal real SH basis constants:
    // Y00 = 0.282095, Y1 = 0.488603 * (y, z, x)
    // Y2,-2 = 1.092548 * xy, Y2,-1 = 1.092548 * yz, Y2,0 = 0.315392 * (3z^2 - 1)
    // Y2,1 = 1.092548 * xz, Y2,2 = 0.546274 * (x^2 - y^2)
    for (uint32_t y = 0u; y < H; ++y) {
        const float v = (float(y) + 0.5f) / float(H);
        const float dOmega = RtTexelSolidAngle(W, H, y);
        for (uint32_t x = 0u; x < W; ++x) {
            const RtFloat3 d = RtEquirectUvToDir((float(x) + 0.5f) / float(W), v);
            const float* p = &lightingEnv.rgba[(size_t(y) * W + x) * 4u];
            const float b[9] = {
                0.28209479f,
                0.48860251f * d.y,
                0.48860251f * d.z,
                0.48860251f * d.x,
                1.09254843f * d.x * d.y,
                1.09254843f * d.y * d.z,
                0.31539157f * (3.0f * d.z * d.z - 1.0f),
                1.09254843f * d.x * d.z,
                0.54627422f * (d.x * d.x - d.y * d.y),
            };
            for (int k = 0; k < 9; ++k) {
                const double w = double(b[k]) * double(dOmega);
                c[k][0] += double(p[0]) * w;
                c[k][1] += double(p[1]) * w;
                c[k][2] += double(p[2]) * w;
            }
        }
    }

    // Cosine lobe convolution (Ramamoorthi & Hanrahan 2001): A0 = pi, A1 = 2*pi/3, A2 = pi/4.
    const float A[9] = {
        kRtPi,
        2.0f * kRtPi / 3.0f, 2.0f * kRtPi / 3.0f, 2.0f * kRtPi / 3.0f,
        kRtPi * 0.25f, kRtPi * 0.25f, kRtPi * 0.25f, kRtPi * 0.25f, kRtPi * 0.25f
    };
    for (int k = 0; k < 9; ++k)
        sh.coeffs[size_t(k)] = {float(c[k][0]) * A[k], float(c[k][1]) * A[k], float(c[k][2]) * A[k]};

    // Sloan 7xfloat4 polynomial packing for fast 3-dot GPU evaluation.
    const float c0 = 0.28209479f;
    const float c1 = 0.48860251f;
    const float c2 = 1.09254843f;
    const float c3 = 0.31539157f;
    const float c4 = 0.54627422f;
    auto comp = [&](int k, int ch) -> float {
        return ch == 0 ? sh.coeffs[size_t(k)].x : (ch == 1 ? sh.coeffs[size_t(k)].y : sh.coeffs[size_t(k)].z);
    };
    for (int ch = 0; ch < 3; ++ch) {
        sh.packed[size_t(ch)] = {
            c1 * comp(3, ch),
            c1 * comp(1, ch),
            c1 * comp(2, ch),
            c0 * comp(0, ch) - c3 * comp(6, ch),
        };
        sh.packed[size_t(3 + ch)] = {
            c2 * comp(4, ch),
            c2 * comp(5, ch),
            3.0f * c3 * comp(6, ch),
            c2 * comp(7, ch),
        };
    }
    sh.packed[6] = {c4 * comp(8, 0), c4 * comp(8, 1), c4 * comp(8, 2), 0.0f};
    return sh;
}

inline RtFloat3 RtEvalDiffuseSh9(const RtDiffuseSh9& sh, RtFloat3 n) {
    n = RtNormalize3(n);
    const float vB[4] = {n.x * n.y, n.y * n.z, n.z * n.z, n.z * n.x};
    const float vC = n.x * n.x - n.y * n.y;
    auto dot4 = [](RtFloat4 a, float x, float y, float z, float w) {
        return a.x * x + a.y * y + a.z * z + a.w * w;
    };
    const float r = dot4(sh.packed[0], n.x, n.y, n.z, 1.0f) + dot4(sh.packed[3], vB[0], vB[1], vB[2], vB[3]) + sh.packed[6].x * vC;
    const float g = dot4(sh.packed[1], n.x, n.y, n.z, 1.0f) + dot4(sh.packed[4], vB[0], vB[1], vB[2], vB[3]) + sh.packed[6].y * vC;
    const float b = dot4(sh.packed[2], n.x, n.y, n.z, 1.0f) + dot4(sh.packed[5], vB[0], vB[1], vB[2], vB[3]) + sh.packed[6].z * vC;
    return {(std::max)(0.0f, r), (std::max)(0.0f, g), (std::max)(0.0f, b)};
}

// ----------------------------------------------------------------------------
// Physical Camera Exposure & Auto-Exposure Adaptation (Frostbite + Krawczyk + UE)
// ----------------------------------------------------------------------------
inline float RtComputeEv100(float apertureF, float shutterSec, float iso) {
    const float n = (std::max)(apertureF, 0.7f);
    const float t = (std::max)(shutterSec, 1e-6f);
    const float s = (std::max)(iso, 10.0f);
    return std::log2((n * n / t) * (100.0f / s));
}

inline float RtPhysicalCameraExposure(float apertureF, float shutterSec, float iso, float compensationEv = 0.0f) {
    const float ev100 = RtComputeEv100(apertureF, shutterSec, iso);
    const float maxLum = 1.2f * std::exp2(ev100);
    return std::exp2(compensationEv) / (std::max)(maxLum, 1e-6f);
}

inline float RtPartialMeter(float meteredLog2, float referenceLog2, float strength) {
    if (!std::isfinite(meteredLog2) || !std::isfinite(referenceLog2)) return meteredLog2;
    return referenceLog2 + (meteredLog2 - referenceLog2) * RtSaturate(strength);
}

// Asymmetric Unreal eye adaptation: faster stepping into bright sun, slower into dark shadows.
inline float RtAutoExposureAdapt(float currentLog2, float targetLog2, float dt,
                                 float brightSpeed, float darkSpeed, float transitionStops = 1.5f) {
    if (!(dt > 0.0f) || !std::isfinite(targetLog2)) return currentLog2;
    if (!std::isfinite(currentLog2)) return targetLog2;
    const float diff = targetLog2 - currentLog2;
    // Decreasing exposure (target < current) means the scene got brighter -> brightSpeed.
    const float speed = (diff < 0.0f) ? (std::max)(brightSpeed, 0.05f) : (std::max)(darkSpeed, 0.05f);
    const float dist = std::fabs(diff);
    if (dist > transitionStops) {
        const float step = dt * speed;
        return diff > 0.0f ? (std::min)(targetLog2, currentLog2 + step) : (std::max)(targetLog2, currentLog2 - step);
    }
    constexpr float refDt = 1.0f / 60.0f;
    const float startTime = transitionStops / speed;
    const float m = refDt / ((1.0f - std::exp2(-refDt * speed)) * startTime);
    const float factor = (std::min)(1.0f, (1.0f - std::exp2(-dt * speed)) * m);
    return currentLog2 + diff * factor;
}

// ----------------------------------------------------------------------------
// Filmic Tone Mapping Operators (CPU Reference Mirroring RtPostProcess.hlsl)
// ----------------------------------------------------------------------------
inline RtFloat3 RtMul3x3(const float m[3][3], RtFloat3 v) {
    return {
        m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
        m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
        m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z,
    };
}

// AgX (Troy Sobotka / Blender 4.0+, 6th-order analytical sigmoid approximation, 16.5-stop dynamic range).
inline RtFloat3 RtTonemapAgx(RtFloat3 linearRgb, bool punchy) {
    static constexpr float kAgxInset[3][3] = {
        {0.842479062253094f, 0.0784335999999992f, 0.0792237451477643f},
        {0.0423282422610123f, 0.878468636469772f, 0.0791661274605434f},
        {0.0423756549057051f, 0.0784336f,         0.879142973793104f},
    };
    static constexpr float kAgxOutset[3][3] = {
        { 1.19687900512017f,  -0.0980208811401368f, -0.0990297440797205f},
        {-0.0528968517574562f, 1.15190312990417f,   -0.0989611768448433f},
        {-0.0529716355144438f, -0.0980434501171241f, 1.15107367264116f},
    };
    static constexpr float kMinEv = -12.47393f;
    static constexpr float kMaxEv = 4.026069f;

    RtFloat3 v = {
        RtSanitizeRadiance(linearRgb.x, kRtFp16SafeMax),
        RtSanitizeRadiance(linearRgb.y, kRtFp16SafeMax),
        RtSanitizeRadiance(linearRgb.z, kRtFp16SafeMax),
    };
    v = RtMul3x3(kAgxInset, v);
    auto toLog = [&](float c) {
        c = (std::max)(c, 1e-10f);
        return RtSaturate((std::log2(c) - kMinEv) / (kMaxEv - kMinEv));
    };
    auto poly = [](float x) {
        const float x2 = x * x;
        const float x4 = x2 * x2;
        return +15.5f * x4 * x2
               - 40.14f * x4 * x
               + 31.96f * x4
               - 6.868f * x2 * x
               + 0.4298f * x2
               + 0.1191f * x
               - 0.00232f;
    };
    v = {
        (std::max)(poly(toLog(v.x)), 0.0f),
        (std::max)(poly(toLog(v.y)), 0.0f),
        (std::max)(poly(toLog(v.z)), 0.0f),
    };
    // Apply Outset BEFORE optional Punchy look so negative off-diagonals never crush shadowed reds into violet.
    v = RtMul3x3(kAgxOutset, v);
    v = {RtSaturate(v.x), RtSaturate(v.y), RtSaturate(v.z)};
    if (punchy) {
        // Toe-protected filmic Punchy CDL look in Rec.709 display space:
        // keeps AgX Base shadow legibility below ~0.06 (zero black-crushed shadowed actors)
        // while preserving crisp Punchy midtone/highlight contrast and 18% grey balance.
        const float luma0 = RtLuminance(v);
        const float punchyPow = 1.0f + 0.10f * RtSmoothstep(0.06f, 0.30f, luma0);
        auto p = [punchyPow](float c) { return std::pow((std::max)(c, 0.0f), punchyPow); };
        v = {p(v.x), p(v.y), p(v.z)};
        const float luma = RtLuminance(v);
        const float sat = 1.0f + 0.08f * RtSmoothstep(0.06f, 0.35f, luma);
        v = {
            RtSaturate(luma + sat * (v.x - luma)),
            RtSaturate(luma + sat * (v.y - luma)),
            RtSaturate(luma + sat * (v.z - luma)),
        };
    }
    // Exact IEC sRGB EOTF inverse -> DisplayBlitPS / _SRGB RTV round-trips with zero dark-toe crush.
    return {
        RtSrgbToLinear(v.x),
        RtSrgbToLinear(v.y),
        RtSrgbToLinear(v.z),
    };
}

// ACES 1.3 (Rec.709 -> AP1 + ACES Reference Gamut Compression + Stephen Hill RRT+ODT fit).
inline RtFloat3 RtTonemapAces(RtFloat3 linearRgb) {
    static constexpr float kRec709ToAp1[3][3] = {
        {0.613097f, 0.339523f, 0.047379f},
        {0.070194f, 0.916354f, 0.013452f},
        {0.020616f, 0.109570f, 0.869815f},
    };
    static constexpr float kAcesInput[3][3] = {
        {0.59719f, 0.35458f, 0.04823f},
        {0.07600f, 0.90834f, 0.01566f},
        {0.02840f, 0.13383f, 0.83777f},
    };
    static constexpr float kAcesOutput[3][3] = {
        { 1.60475f, -0.53108f, -0.07367f},
        {-0.10208f,  1.10813f, -0.00605f},
        {-0.00327f, -0.07276f,  1.07602f},
    };
    static constexpr float kAp1ToRec709[3][3] = {
        { 1.705051f, -0.621792f, -0.083259f},
        {-0.130256f,  1.140805f, -0.010548f},
        {-0.024003f, -0.128969f,  1.152972f},
    };

    RtFloat3 c = {
        RtSanitizeRadiance(linearRgb.x, kRtFp16SafeMax),
        RtSanitizeRadiance(linearRgb.y, kRtFp16SafeMax),
        RtSanitizeRadiance(linearRgb.z, kRtFp16SafeMax),
    };
    // ACES Reference Gamut Compression in AP1 prevents neon blue/cyan clipping.
    RtFloat3 ap1 = RtMul3x3(kRec709ToAp1, c);
    const float ach = (std::max)(ap1.x, (std::max)(ap1.y, ap1.z));
    if (ach > 1e-6f) {
        auto compress = [&](float d, float lim, float thr) {
            if (d <= thr) return d;
            const float s = (lim - thr) / std::pow(std::pow((1.0f - thr) / (lim - thr), -1.2f) - 1.0f, 1.0f / 1.2f);
            return thr + s * ((d - thr) / s) / std::pow(1.0f + std::pow((d - thr) / s, 1.2f), 1.0f / 1.2f);
        };
        const float dr = compress((ach - ap1.x) / ach, 1.147f, 0.815f);
        const float dg = compress((ach - ap1.y) / ach, 1.264f, 0.803f);
        const float db = compress((ach - ap1.z) / ach, 1.312f, 0.880f);
        ap1 = {ach - dr * ach, ach - dg * ach, ach - db * ach};
        c = RtMul3x3(kAp1ToRec709, ap1);
        c = {(std::max)(c.x, 0.0f), (std::max)(c.y, 0.0f), (std::max)(c.z, 0.0f)};
    }

    RtFloat3 v = RtMul3x3(kAcesInput, c);
    auto rrtOdt = [](float x) {
        const float a = x * (x + 0.0245786f) - 0.000090537f;
        const float b = x * (0.983729f * x + 0.4329510f) + 0.238081f;
        return a / b;
    };
    v = {rrtOdt(v.x), rrtOdt(v.y), rrtOdt(v.z)};
    v = RtMul3x3(kAcesOutput, v);
    return {RtSaturate(v.x), RtSaturate(v.y), RtSaturate(v.z)};
}

// Khronos PBR Neutral (Exact 2024 specification: 1:1 color fidelity below 0.76).
inline RtFloat3 RtTonemapPbrNeutral(RtFloat3 linearRgb) {
    RtFloat3 color = {
        RtSanitizeRadiance(linearRgb.x, kRtFp16SafeMax),
        RtSanitizeRadiance(linearRgb.y, kRtFp16SafeMax),
        RtSanitizeRadiance(linearRgb.z, kRtFp16SafeMax),
    };
    const float startCompression = 0.8f - 0.04f; // 0.76
    const float desaturation = 0.15f;
    const float x = (std::min)(color.x, (std::min)(color.y, color.z));
    const float offset = (x < 0.08f) ? (x - 6.25f * x * x) : 0.04f;
    color.x -= offset;
    color.y -= offset;
    color.z -= offset;
    const float peak = (std::max)(color.x, (std::max)(color.y, color.z));
    if (peak < startCompression) return color;
    const float d = 1.0f - startCompression;
    const float newPeak = 1.0f - d * d / (peak + d - startCompression);
    const float scale = newPeak / peak;
    color.x *= scale;
    color.y *= scale;
    color.z *= scale;
    const float g = 1.0f - 1.0f / (desaturation * (peak - newPeak) + 1.0f);
    return {
        color.x * (1.0f - g) + newPeak * g,
        color.y * (1.0f - g) + newPeak * g,
        color.z * (1.0f - g) + newPeak * g,
    };
}

inline RtFloat3 RtApplyTonemap(RtFloat3 linearRgb, uint32_t op) {
    switch (op) {
    case RT_TONEMAP_AGX_BASE:    return RtTonemapAgx(linearRgb, false);
    case RT_TONEMAP_AGX_PUNCHY:  return RtTonemapAgx(linearRgb, true);
    case RT_TONEMAP_ACES:        return RtTonemapAces(linearRgb);
    case RT_TONEMAP_PBR_NEUTRAL: return RtTonemapPbrNeutral(linearRgb);
    default:                     return RtTonemapAgx(linearRgb, true);
    }
}

// ----------------------------------------------------------------------------
// Pack Locked 160 B HdriLightingParams (RtLightingAbi.h)
// ----------------------------------------------------------------------------
inline HdriLightingParams RtBuildHdriLightingParams(
    const RtHdriSettings& s,
    const RtExtractedSun& extractedLocal,
    uint32_t backdropW,
    uint32_t backdropH,
    uint32_t contentGen,
    bool hasLoadedHdri)
{
    HdriLightingParams p{};
    RtFloat4x4 worldToLocal{}, localToWorld{};
    RtBuildHdriTransform(s.yawDeg, s.tiltPitchDeg, s.mirror, worldToLocal, localToWorld);
    p.hdriWorldToLocal = worldToLocal;

    const float expScale = std::exp2(RtClamp(s.exposureEv, -10.0f, 10.0f));
    const RtFloat3 sunDirWorld = RtNormalize3(RtTransformDir(localToWorld, extractedLocal.directionLocal));
    const float halfAngleRad = (s.sunAngleOverrideDeg > 0.01f)
        ? (RtClamp(s.sunAngleOverrideDeg, 0.1f, 15.0f) * 0.5f * kRtDegToRad)
        : extractedLocal.angularRadiusRad;
    const float solidAngle = kRtTwoPi * (1.0f - std::cos(halfAngleRad));
    const float sunGain = expScale * (std::max)(0.0f, s.sunIntensityScale);

    p.sunDirAndRadius = {sunDirWorld.x, sunDirWorld.y, sunDirWorld.z, std::tan(halfAngleRad)};
    p.sunColorAndSolidAngle = {
        extractedLocal.illuminance.x * s.tint.x * s.sunTintOverride.x * sunGain,
        extractedLocal.illuminance.y * s.tint.y * s.sunTintOverride.y * sunGain,
        extractedLocal.illuminance.z * s.tint.z * s.sunTintOverride.z * sunGain,
        solidAngle,
    };
    p.skyTintAndExposure = {s.tint.x, s.tint.y, s.tint.z, expScale};
    p.horizonAndGround = {s.groundAlbedo.x, s.groundAlbedo.y, s.groundAlbedo.z, s.horizonOffset};

    uint32_t tmOpBits = s.tonemapOperator;
    float tmOpAsFloat = 0.0f;
    std::memcpy(&tmOpAsFloat, &tmOpBits, sizeof(tmOpAsFloat));
    p.tonemapParams = {tmOpAsFloat, s.exposureCompensationEv, s.bloomMix, s.halationStrength};

    uint32_t flags = 0u;
    if (hasLoadedHdri && !s.useProcedural) flags |= RT_SKY_FLAG_HDRI_LOADED;
    else flags |= RT_SKY_FLAG_PROCEDURAL;
    if (extractedLocal.confidence > 0.05f || s.useProcedural) flags |= RT_SKY_FLAG_SUN_EXTRACTED;
    if (s.preserveGameplayGrading) flags |= RT_SKY_FLAG_PRESERVE_GRADING;
    p.skyFlagsAndDims = {flags, backdropW, backdropH, contentGen};
    return p;
}

// ----------------------------------------------------------------------------
// Map-Authored light_environment Sky/Sun Ratio Seeding (#335)
// ----------------------------------------------------------------------------
// Adapts default procedural Hillaire sky/sun balance from a map's authored
// light_environment (sunBrightness, skyIntensity, skyColor) when no custom
// HDRI or artist sun override is active:
//   - Sun-dominant maps (de_inferno: 0.875/3.0=0.29, de_mirage: 1.0/3.0=0.33)
//     produce fillT == 0 -> exact cinematic golden-hour/storm defaults untouched.
//   - High-sky-fill maps (de_cache: 8.25/1.9=4.34) soften direct sun contrast,
//     lift atmospheric haze + lower-hemisphere bounce albedo, and gently adopt
//     the map's sky hue so backlit shadowed characters remain naturally readable.
inline void RtApplyMapDefaultSkySunBalance(
    RtHdriSettings& settings,
    float mapSunBrightness,
    float mapSkyIntensity,
    RtFloat3 mapSkyColor = {1.0f, 1.0f, 1.0f},
    float mapSunAzimuthDeg = std::numeric_limits<float>::quiet_NaN(),
    float mapSunElevationDeg = std::numeric_limits<float>::quiet_NaN())
{
    if (!std::isfinite(mapSunBrightness) || !std::isfinite(mapSkyIntensity)) return;
    if (mapSunBrightness <= 1e-4f && mapSkyIntensity <= 1e-4f) return;

    const float ratio = (mapSunBrightness > 1e-3f)
        ? (mapSkyIntensity / mapSunBrightness)
        : 6.0f;
    const float fillT = RtSmoothstep(0.45f, 5.5f, ratio);

    settings.procSunIlluminance = 15.0f * (1.0f - 0.55f * fillT);
    settings.procTurbidity = 2.05f + 0.85f * fillT;
    settings.skyCloudAmount = 0.52f * (1.0f - 0.40f * fillT);
    settings.skyStormDarkness = 0.15f * (1.0f - fillT);
    settings.groundAlbedo = {
        0.28f + 0.14f * fillT,
        0.24f + 0.15f * fillT,
        0.20f + 0.16f * fillT,
    };

    const float cLum = RtLuminance(mapSkyColor);
    if (std::isfinite(cLum) && cLum > 1e-3f && fillT > 0.05f) {
        const RtFloat3 normSky = {
            RtClamp(mapSkyColor.x / cLum, 0.75f, 1.30f),
            RtClamp(mapSkyColor.y / cLum, 0.75f, 1.30f),
            RtClamp(mapSkyColor.z / cLum, 0.75f, 1.30f),
        };
        const float tintW = 0.35f * fillT;
        settings.tint = {
            1.0f + (normSky.x - 1.0f) * tintW,
            1.0f + (normSky.y - 1.0f) * tintW,
            1.0f + (normSky.z - 1.0f) * tintW,
        };
    }

    if (std::isfinite(mapSunAzimuthDeg)) {
        settings.procSunAzimuthDeg = mapSunAzimuthDeg;
    }
    if (std::isfinite(mapSunElevationDeg)) {
        settings.procSunElevationDeg = RtClamp(mapSunElevationDeg, -18.0f, 89.0f);
        settings.sunNoonHeightDeg = RtHdriSettings{}.sunNoonHeightDeg; // not the last map's
    }
}

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_HDRI_MATH_H
