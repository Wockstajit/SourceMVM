#pragma once
#ifndef AFX_RT_GUI_SYNC_H
#define AFX_RT_GUI_SYNC_H

// ============================================================================
// RtGuiSync.h — Pure Change-Triggered GUI -> RtLightingPipeline Bridge (#252)
//
// Translates SourceMVM's Native ImGui Look / Environment / World controls
// (`Environment::Scene`, `SkyOrient`, `SkyboxLibrary`, `NightMode`,
// `AutoExposure`, `LightFx`, `CloudFx`) into minimal per-group deltas for
// `RtLightingPipeline` WITHOUT circular includes on `RtLightingPipeline::Impl`.
//
// Core invariants:
//   1. Change-triggered per-group diffing: untouched groups NEVER emit deltas,
//      so explicit `mirv_rt` console/automation commands are never clobbered.
//   2. 0 ms transform vs. content split: dragging SkyOrient yaw/pitch/mirror,
//      Exposure, Saturation, Contrast, Bloom, or Vignette NEVER sets
//      `skyContentDirty`, avoiding unnecessary HDRI/Hillaire GPU table rebuilds.
//   3. Clean Clear-weather transition: switching Weather > Clear (or turning
//      Weather off) sets `clearRainRequested = true` so `AfxRtSetRequestedRainStrength(0)`
//      and `volSettings.rainEnabled = false` stop rain immediately.
//   4. Header hygiene: 100% <windows.h> (no NOMINMAX) & /std:c++17 /W4 /WX safe.
// ============================================================================

#include "RtLightingAbi.h"
#include "RtHdriMath.h"
#include "../Environment/EnvironmentClimateMath.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>

namespace Filmmaker::Environment {
struct Frame;
}

namespace Filmmaker::RtLighting {

inline constexpr int kRtGuiPrecipitationRain = 1; // Matches Environment::kPrecipitationRain

// Minimal engine-free weather slice (avoids pulling EnvironmentScene.h / FootprintMath into RtGuiSync.h).
struct RtGuiWeather {
    int   type = 0;
    int   count = 1800;
    float speed = 600.0f;
    float windX = 40.0f;
    float windY = 0.0f;
};

// Per-group change bitmask in RtGuiDelta::changedMask
enum RtGuiDeltaFlags : uint32_t {
    RT_GUI_DELTA_NONE          = 0u,
    RT_GUI_DELTA_COLOR_LENS    = 1u << 0,  // exposure, saturation, contrast, scene tint, bloom, vignette
    RT_GUI_DELTA_EXPOSURE      = 1u << 3,  // NightMode pinned exposure, Eye adaptation on/speed/comp
    RT_GUI_DELTA_FOG           = 1u << 4,  // FogDensity, FogStart, FogRange, FogHeight, FogNoise, FogColor, LightShafts, FogLightIntensity, Scatter
    RT_GUI_DELTA_WET_PUDDLES   = 1u << 5,  // Wet, Puddles, Ripple, ReflectionRoughness, MaskScale, WindDir
    RT_GUI_DELTA_WEATHER_RAIN  = 1u << 6,  // Weather precipitation count/speed/wind & Clear-weather transition
    RT_GUI_DELTA_SKYBOX_SOURCE = 1u << 8,  // SkyboxLibrary custom .hdr/.exr path OR Map default -> procedural
    RT_GUI_DELTA_SKY_ORIENT    = 1u << 9,  // SkyOrient yaw/pitch/mirror (0 ms RT_DIRTY_SKY_TRANSFORM ONLY)
    RT_GUI_DELTA_WORLD_SUN     = 1u << 10, // LightFx sun yaw/pitch
    RT_GUI_DELTA_SKY_TINT      = 1u << 11, // `mirv_sky color` sky tint & brightness (0 ms ONLY, never skyContentDirty)
    RT_GUI_DELTA_WORLD_TINT    = 1u << 12, // LightFx light tint/amount
    RT_GUI_DELTA_WORLD_CLOUDS  = 1u << 13, // CloudFx density
};

// Which Color & lens values changed. Only those are written, so dragging one never resets another
// that was set through `mirv_rt`.
enum RtGuiPostFlags : uint32_t {
    RT_GUI_POST_EXPOSURE   = 1u << 0,
    RT_GUI_POST_SATURATION = 1u << 1,
    RT_GUI_POST_CONTRAST   = 1u << 2,
    RT_GUI_POST_TINT       = 1u << 3,
    RT_GUI_POST_BLOOM      = 1u << 4,
    RT_GUI_POST_VIGNETTE   = 1u << 5,
};

// Engine-free snapshot of all user-facing Look / Environment / World settings.
// Populated live on the main thread by CaptureLiveGuiSnapshot(envFrame),
// or constructed directly in unit tests.
struct RtGuiSnapshot {
    // Environment scene (pre-zeroed climate, weather, finishing)
    bool                 envActive = false;
    uint64_t             envGeneration = 0u;
    bool                 hasKeyedTransient = false;
    Environment::Climate climate{};
    RtGuiWeather         weather{};
    float                envExposure = 1.0f;
    RtFloat3             envTint = {1.0f, 1.0f, 1.0f};
    RtFloat3             envFogColor = {0.45f, 0.5f, 0.6f};

    // Look > Sun & exposure (NightMode, AutoExposure, LightFx)
    float    pinnedExposure = -1.0f; // <= 0 means Auto
    bool     worldAutoExpOn = false;
    float    worldAutoExpSpeed = 2.0f;
    float    worldAutoExpComp = 0.0f;
    float    worldSunYaw = 0.0f;
    float    worldSunPitch = 0.0f;
    RtFloat3 worldLightTint = {1.0f, 1.0f, 1.0f};
    float    worldLightAmount = 1.0f; // Matches LightFx.cpp g_amount{1.0f} default

    // Look > Skybox & clouds (SkyboxLibrary, SkyOrient, SceneSystem sky color, CloudFx)
    std::string skyboxName;       // "" = Map default
    std::string skyboxSourcePath; // Original .hdr / .exr file recorded by build-skybox.ps1
    float    skyOrientYaw = 0.0f;
    float    skyOrientPitch = 0.0f;
    bool     skyOrientMirror = false;
    bool     skyColorTinted = false;
    RtFloat3 skyColorRgb = {1.0f, 1.0f, 1.0f};
    float    skyColorBrightness = 1.0f;
    float    worldCloudDensity = 1.0f;
};

// Exact minimal per-group delta produced by RtGuiSyncTracker::Update().
// Callers apply ONLY fields whose corresponding bit in `changedMask` is set.
struct RtGuiDelta {
    uint32_t changedMask = RT_GUI_DELTA_NONE;

    // RT_GUI_DELTA_COLOR_LENS (post-only, 0 ms; NEVER sets skyContentDirty)
    uint32_t postChanged = 0u;      // RtGuiPostFlags
    float    postExposureEv = 0.0f; // log2(envExposure)
    float    postSaturation = 1.0f;
    float    postContrast = 1.0f;
    RtFloat3 postTint = {1.0f, 1.0f, 1.0f};
    float    postBloomMix = 0.068f;
    float    postVignette = 0.12f;

    // RT_GUI_DELTA_WORLD_SUN / RT_GUI_DELTA_WORLD_TINT / RT_GUI_DELTA_WORLD_CLOUDS
    bool     skyContentDirty = false;
    bool     switchToProceduralSky = false;
    float    procSunAzimuthDeg = 42.0f;
    float    procSunElevationDeg = 18.0f;
    RtFloat3 sunTintOverride = {1.0f, 1.0f, 1.0f};
    float    skyCloudAmount = 0.52f;

    // RT_GUI_DELTA_SKYBOX_SOURCE
    bool        loadCustomHdri = false;
    std::string customHdriPath;

    // RT_GUI_DELTA_SKY_ORIENT (0 ms RT_DIRTY_SKY_TRANSFORM ONLY)
    float    skyYawDeg = 0.0f;
    float    skyTiltPitchDeg = 0.0f;
    bool     skyMirror = false;

    // RT_GUI_DELTA_SKY_TINT (0 ms ONLY; never sets skyContentDirty)
    RtFloat3 skyTint = {1.0f, 1.0f, 1.0f};

    // RT_GUI_DELTA_EXPOSURE
    bool     autoExposure = true;
    float    exposureCompensationEv = 0.0f;
    float    autoExpBrightSpeed = 3.0f;
    float    autoExpDarkSpeed = 1.2f;

    // RT_GUI_DELTA_FOG
    bool     fogEnabled = false;
    float    fogBaseDensity = 0.0f;
    float    fogStartFadeDist = 110.0f;
    float    fogFarDist = 6400.0f;
    float    fogHeightFalloff = 0.0011f;
    float    fogNoiseStrength = 0.38f;
    RtFloat3 fogAlbedo = {0.98f, 0.90f, 0.74f};
    float    fogMieForwardG = 0.84f;
    float    fogDoorwayBoost = 2.60f;
    float    fogLightIntensity = 1.0f;
    bool     fogLightShafts = true;
    bool     fogAlyxStyle = false;

    // RT_GUI_DELTA_WET_PUDDLES
    float    wetness = 0.0f;
    float    puddleCoverage = 0.0f;
    float    rainRippleStrength = 0.45f;
    float    wallStreakStrength = 0.0f;
    float    wetRoughnessFloor = 0.03f;
    float    puddleScale = 0.02f;
    RtFloat3 windDir = {1.0f, 0.0f, 0.0f};

    // RT_GUI_DELTA_WEATHER_RAIN
    bool     clearRainRequested = false; // true when Weather transitions >0 -> Clear/Off
    bool     rainActive = false;
    float    rainStrength = 0.0f;        // normalized [0..1]

    bool Any() const noexcept { return changedMask != RT_GUI_DELTA_NONE; }
};

namespace detail {

inline bool FloatDiff(float a, float b, float eps = 1e-5f) noexcept {
    if (!std::isfinite(a) && !std::isfinite(b)) return false;
    if (!std::isfinite(a) || !std::isfinite(b)) return true;
    return std::fabs(a - b) > eps;
}

inline bool Float3Diff(const RtFloat3& a, const RtFloat3& b, float eps = 1e-5f) noexcept {
    return FloatDiff(a.x, b.x, eps) || FloatDiff(a.y, b.y, eps) || FloatDiff(a.z, b.z, eps);
}

inline float SafeClamp(float v, float lo, float hi) noexcept {
    if (!std::isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline float ExposureScaleToEv(float scale) noexcept {
    if (!std::isfinite(scale) || scale <= 1e-4f) return -12.0f;
    return SafeClamp(std::log2(scale), -12.0f, 12.0f);
}

} // namespace detail

// True if `path` ends with `.hdr` or `.exr` (case-insensitive), supported by RtHdriSky::LoadHdriFileAsync.
inline bool IsSupportedHdriFilePath(const std::string& path) {
    if (path.size() < 4u) return false;
    std::string ext = path.substr(path.size() - 4u);
    for (char& ch : ext) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return ext == ".hdr" || ext == ".exr";
}

// ============================================================================
// Pure Change-Triggered Tracker (Zero Engine/D3D Dependencies — Unit-Tested)
// ============================================================================
class RtGuiSyncTracker {
public:
    void Reset() {
        m_hasPrev = false;
        m_prev = RtGuiSnapshot{};
        // Intentionally preserve m_lastPushedActiveMask: if GUI previously pushed Fog/Wet/Rain
        // into RT and the user clears it while RT is Off, re-enabling RT cleanly tears it down to 0 ms
        // without ever clobbering untouched CLI `mirv_rt` commands.
    }

    void ResetAll() {
        m_hasPrev = false;
        m_prev = RtGuiSnapshot{};
        m_lastPushedActiveMask = RT_GUI_DELTA_NONE;
    }

    bool HasBaseline() const noexcept { return m_hasPrev; }
    const RtGuiSnapshot& LastSnapshot() const noexcept { return m_prev; }

    // Computes minimal per-group delta from `m_prev` -> `curr`.
    // When `rtJustActivated` is true on the first call (Off -> Active):
    //   - If `curr.envActive` is true (user already configured Look cards), diffs against
    //     shipped neutral defaults so active Look passes immediately transfer into RT.
    //   - If `curr.envActive` is false (headless `mirv_rt` CLI/automation), only non-default
    //     SkyboxLibrary custom HDRIs or SkyOrient transforms sync — CLI defaults stay untouched!
    RtGuiDelta Update(const RtGuiSnapshot& curr, bool rtJustActivated) {
        RtGuiDelta out{};
        if (!m_hasPrev) {
            m_hasPrev = true;
            if (!rtJustActivated) {
                m_prev = curr;
                return out;
            }
            // Compare against shipped defaults ONLY for active user state.
            RtGuiSnapshot baseline{};
            if (!curr.envActive) {
                // Keep Environment fields equal to `curr` so inactive default env never clobbers `mirv_rt`.
                baseline.envActive = curr.envActive;
                baseline.climate = curr.climate;
                baseline.weather = curr.weather;
                baseline.envExposure = curr.envExposure;
                baseline.envTint = curr.envTint;
                baseline.envFogColor = curr.envFogColor;
            }
            m_prev = baseline;
        }

        const RtGuiSnapshot& p = m_prev;
        using namespace Environment;
        using namespace detail;

        const bool envActivated = (!p.envActive && curr.envActive);
        const bool envOn = curr.envActive;

        // 1. Color & Lens (Look > Color & lens) — post-only, 0 ms, NEVER sets skyContentDirty
        // Note: LookCards.cpp writes `environment set exposure / tintR/G/B` without enabling
        // `g_scene.enabled`, so direct exposure/tint changes sync even while `envOn == false`.
        // A climate value counts as changed when it moved, or when the scene was just switched on
        // with it away from its shipped default.
        const auto climateChanged = [&](ClimateField field, float shipped) {
            return envOn && (FloatDiff(p.climate[field], curr.climate[field]) ||
                             (envActivated && FloatDiff(curr.climate[field], shipped)));
        };
        if (FloatDiff(p.envExposure, curr.envExposure)) out.postChanged |= RT_GUI_POST_EXPOSURE;
        if (Float3Diff(p.envTint, curr.envTint))        out.postChanged |= RT_GUI_POST_TINT;
        if (climateChanged(CL_saturation, 1.0f))        out.postChanged |= RT_GUI_POST_SATURATION;
        if (climateChanged(CL_contrast, 1.0f))          out.postChanged |= RT_GUI_POST_CONTRAST;
        if (climateChanged(CL_bloom, 0.0f))             out.postChanged |= RT_GUI_POST_BLOOM;
        if (climateChanged(CL_vignette, 0.0f))          out.postChanged |= RT_GUI_POST_VIGNETTE;
        if (out.postChanged != 0u) {
            out.changedMask |= RT_GUI_DELTA_COLOR_LENS;
            out.postExposureEv = ExposureScaleToEv(curr.envExposure);
            out.postSaturation = envOn ? SafeClamp(curr.climate[CL_saturation], 0.0f, 2.0f) : 1.0f;
            out.postContrast = envOn ? SafeClamp(curr.climate[CL_contrast], 0.25f, 2.0f) : 1.0f;
            out.postTint = {
                SafeClamp(curr.envTint.x, 0.0f, 4.0f),
                SafeClamp(curr.envTint.y, 0.0f, 4.0f),
                SafeClamp(curr.envTint.z, 0.0f, 4.0f),
            };
            out.postBloomMix = envOn ? SafeClamp(curr.climate[CL_bloom] * 0.068f, 0.0f, 0.25f) : 0.0f;
            out.postVignette = envOn ? SafeClamp(curr.climate[CL_vignette], 0.0f, 1.0f) : 0.0f;
        }

        // 2. Skybox Library Source (Look > Skybox & clouds) — custom .hdr/.exr OR Map default
        if (p.skyboxName != curr.skyboxName || p.skyboxSourcePath != curr.skyboxSourcePath) {
            if (!curr.skyboxSourcePath.empty() && IsSupportedHdriFilePath(curr.skyboxSourcePath)) {
                out.changedMask |= RT_GUI_DELTA_SKYBOX_SOURCE;
                out.loadCustomHdri = true;
                out.customHdriPath = curr.skyboxSourcePath;
                out.skyContentDirty = true;
            } else if (!p.skyboxName.empty() && curr.skyboxName.empty()) {
                out.changedMask |= RT_GUI_DELTA_SKYBOX_SOURCE;
                out.switchToProceduralSky = true;
                out.skyContentDirty = true;
            }
        }

        // 3. Sky Orientation (Look > Ray Tracing > Sky & HDRI) — 0 ms transform ONLY!
        if (FloatDiff(p.skyOrientYaw, curr.skyOrientYaw) ||
            FloatDiff(p.skyOrientPitch, curr.skyOrientPitch) ||
            p.skyOrientMirror != curr.skyOrientMirror) {
            out.changedMask |= RT_GUI_DELTA_SKY_ORIENT;
            out.skyYawDeg = curr.skyOrientYaw;
            out.skyTiltPitchDeg = SafeClamp(curr.skyOrientPitch, -89.0f, 89.0f);
            out.skyMirror = curr.skyOrientMirror;
            // Deliberately does NOT touch out.skyContentDirty (0 ms live GPU rotation).
        }

        // 3b. Sky Tint & Brightness (`mirv_sky color` in Ray Tracing > Sky & HDRI) — 0 ms ONLY!
        if (p.skyColorTinted != curr.skyColorTinted ||
            (curr.skyColorTinted && (Float3Diff(p.skyColorRgb, curr.skyColorRgb) ||
                                     FloatDiff(p.skyColorBrightness, curr.skyColorBrightness)))) {
            out.changedMask |= RT_GUI_DELTA_SKY_TINT;
            if (curr.skyColorTinted) {
                const float b = SafeClamp(curr.skyColorBrightness, 0.0f, 2.0f);
                out.skyTint = {
                    SafeClamp(curr.skyColorRgb.x * b, 0.0f, 4.0f),
                    SafeClamp(curr.skyColorRgb.y * b, 0.0f, 4.0f),
                    SafeClamp(curr.skyColorRgb.z * b, 0.0f, 4.0f),
                };
            } else {
                out.skyTint = {1.0f, 1.0f, 1.0f};
            }
            // Deliberately does NOT touch out.skyContentDirty (0 ms live GPU tint).
        }

        // 4. World sun angle, light tint and cloud density: three separate changes, so moving the
        // sun leaves the clouds and the sun colour alone.
        if (FloatDiff(p.worldSunYaw, curr.worldSunYaw) || FloatDiff(p.worldSunPitch, curr.worldSunPitch)) {
            out.changedMask |= RT_GUI_DELTA_WORLD_SUN;
            out.skyContentDirty = true;
            out.procSunAzimuthDeg = std::fmod(42.0f + curr.worldSunYaw + 360.0f, 360.0f);
            out.procSunElevationDeg = SafeClamp(18.0f + curr.worldSunPitch, -18.0f, 89.0f);
        }
        if (FloatDiff(p.worldLightAmount, curr.worldLightAmount) ||
            Float3Diff(p.worldLightTint, curr.worldLightTint)) {
            out.changedMask |= RT_GUI_DELTA_WORLD_TINT;
            out.skyContentDirty = true;
            const float amt = SafeClamp(curr.worldLightAmount, 0.0f, 1.0f);
            out.sunTintOverride = {
                1.0f + (SafeClamp(curr.worldLightTint.x, 0.0f, 2.0f) - 1.0f) * amt,
                1.0f + (SafeClamp(curr.worldLightTint.y, 0.0f, 2.0f) - 1.0f) * amt,
                1.0f + (SafeClamp(curr.worldLightTint.z, 0.0f, 2.0f) - 1.0f) * amt,
            };
        }
        if (FloatDiff(p.worldCloudDensity, curr.worldCloudDensity)) {
            out.changedMask |= RT_GUI_DELTA_WORLD_CLOUDS;
            out.skyContentDirty = true;
            out.skyCloudAmount = SafeClamp(curr.worldCloudDensity * 0.52f, 0.0f, 1.0f);
        }

        // 7. Exposure & Eye Adaptation (NightMode pinned exposure, AutoExposure)
        const bool worldExpChanged =
            FloatDiff(p.pinnedExposure, curr.pinnedExposure) ||
            p.worldAutoExpOn != curr.worldAutoExpOn ||
            FloatDiff(p.worldAutoExpSpeed, curr.worldAutoExpSpeed) ||
            FloatDiff(p.worldAutoExpComp, curr.worldAutoExpComp);
        if (worldExpChanged) {
            out.changedMask |= RT_GUI_DELTA_EXPOSURE;
            if (curr.pinnedExposure > 0.0f) {
                // A pinned exposure always wins over eye adaptation.
                out.autoExposure = false;
                out.exposureCompensationEv = ExposureScaleToEv(curr.pinnedExposure);
                out.autoExpBrightSpeed = 3.0f;
                out.autoExpDarkSpeed = 1.2f;
            } else {
                out.autoExposure = curr.worldAutoExpOn;
                out.exposureCompensationEv = SafeClamp(curr.worldAutoExpComp, -6.0f, 6.0f);
                const float spd = SafeClamp(curr.worldAutoExpSpeed, 0.1f, 20.0f);
                out.autoExpBrightSpeed = spd;
                out.autoExpDarkSpeed = (std::max)(0.2f, spd * 0.6f);
            }
        }

        // 8. Froxel Volumetrics / Fog (Look > Fog — strictly height fog; NEVER touches 2D sim GroundFog!)
        const bool fogOnNow = envOn && (curr.climate[CL_fogDensity] > 1e-4f);
        const bool fogOnPrev = (p.envActive && (p.climate[CL_fogDensity] > 1e-4f))
            || (rtJustActivated && (m_lastPushedActiveMask & RT_GUI_DELTA_FOG) != 0u);
        if ((fogOnNow || fogOnPrev) &&
            (fogOnNow != fogOnPrev ||
             FloatDiff(p.climate[CL_fogDensity], curr.climate[CL_fogDensity]) ||
             FloatDiff(p.climate[CL_fogStart], curr.climate[CL_fogStart]) ||
             FloatDiff(p.climate[CL_fogRange], curr.climate[CL_fogRange]) ||
             FloatDiff(p.climate[CL_fogHeight], curr.climate[CL_fogHeight]) ||
             FloatDiff(p.climate[CL_fogNoise], curr.climate[CL_fogNoise]) ||
             FloatDiff(p.climate[CL_lightShafts], curr.climate[CL_lightShafts]) ||
             FloatDiff(p.climate[CL_fogLightIntensity], curr.climate[CL_fogLightIntensity]) ||
             FloatDiff(p.climate[CL_scatter], curr.climate[CL_scatter]) ||
             FloatDiff(p.climate[CL_alyxFog], curr.climate[CL_alyxFog]) ||
             Float3Diff(p.envFogColor, curr.envFogColor))) {
            out.changedMask |= RT_GUI_DELTA_FOG;
            out.fogEnabled = fogOnNow;
            out.fogBaseDensity = fogOnNow ? SafeClamp(curr.climate[CL_fogDensity] * 0.0014f, 0.0f, 0.012f) : 0.0f;
            out.fogStartFadeDist = SafeClamp(curr.climate[CL_fogStart], 24.0f, 12000.0f);
            out.fogFarDist = SafeClamp(curr.climate[CL_fogRange], 512.0f, 12000.0f);
            out.fogHeightFalloff = 1.0f / (std::max)(20.0f, curr.climate[CL_fogHeight]);
            out.fogNoiseStrength = SafeClamp(curr.climate[CL_fogNoise], 0.0f, 1.0f);
            out.fogAlbedo = {
                SafeClamp(curr.envFogColor.x, 0.0f, 2.0f),
                SafeClamp(curr.envFogColor.y, 0.0f, 2.0f),
                SafeClamp(curr.envFogColor.z, 0.0f, 2.0f),
            };
            out.fogMieForwardG = SafeClamp(curr.climate[CL_scatter], 0.05f, 0.92f);
            out.fogLightIntensity = SafeClamp(curr.climate[CL_fogLightIntensity], 0.0f, 4.0f);
            out.fogLightShafts = (curr.climate[CL_lightShafts] > 0.5f);
            out.fogAlyxStyle = (curr.climate[CL_alyxFog] > 0.5f);
            out.fogDoorwayBoost = out.fogLightShafts
                ? SafeClamp(out.fogLightIntensity * 2.2f, 0.0f, 8.0f)
                : 0.0f;
            if (fogOnNow) m_lastPushedActiveMask |= RT_GUI_DELTA_FOG;
            else m_lastPushedActiveMask &= ~RT_GUI_DELTA_FOG;
        }

        // 9. Surface PBR Wetness, Puddles, Ripples & Wind (Look > Weather > Rain)
        const bool wetOnNow = envOn && (curr.climate[CL_wet] > 1e-4f || curr.climate[CL_puddles] > 1e-4f);
        const bool wetOnPrev = (p.envActive && (p.climate[CL_wet] > 1e-4f || p.climate[CL_puddles] > 1e-4f))
            || (rtJustActivated && (m_lastPushedActiveMask & RT_GUI_DELTA_WET_PUDDLES) != 0u);
        if ((wetOnNow || wetOnPrev) &&
            (wetOnNow != wetOnPrev ||
             FloatDiff(p.climate[CL_wet], curr.climate[CL_wet]) ||
             FloatDiff(p.climate[CL_puddles], curr.climate[CL_puddles]) ||
             FloatDiff(p.climate[CL_ripple], curr.climate[CL_ripple]) ||
             FloatDiff(p.climate[CL_reflectionRoughness], curr.climate[CL_reflectionRoughness]) ||
             FloatDiff(p.climate[CL_maskScale], curr.climate[CL_maskScale]) ||
             FloatDiff(p.weather.windX, curr.weather.windX) ||
             FloatDiff(p.weather.windY, curr.weather.windY))) {
            out.changedMask |= RT_GUI_DELTA_WET_PUDDLES;
            out.wetness = envOn ? SafeClamp(curr.climate[CL_wet], 0.0f, 1.0f) : 0.0f;
            out.puddleCoverage = envOn ? SafeClamp(curr.climate[CL_puddles], 0.0f, 1.0f) : 0.0f;
            out.rainRippleStrength = envOn ? SafeClamp(curr.climate[CL_ripple] * 0.5f, 0.0f, 1.0f) : 0.0f;
            out.wallStreakStrength = out.wetness * 0.85f;
            const float rr = SafeClamp(curr.climate[CL_reflectionRoughness], 0.0f, 1.0f);
            out.wetRoughnessFloor = 0.015f + rr * (0.12f - 0.015f);
            out.puddleScale = SafeClamp(curr.climate[CL_maskScale], 0.002f, 0.1f);
            const float wx = curr.weather.windX;
            const float wy = curr.weather.windY;
            const float wlen = std::sqrt(wx * wx + wy * wy);
            if (wlen > 1e-3f) {
                out.windDir = {wx / wlen, wy / wlen, 0.0f};
            } else {
                out.windDir = {1.0f, 0.0f, 0.0f};
            }
            if (wetOnNow) m_lastPushedActiveMask |= RT_GUI_DELTA_WET_PUDDLES;
            else m_lastPushedActiveMask &= ~RT_GUI_DELTA_WET_PUDDLES;
        }

        // 10. Weather Precipitation & Clear-Weather Transition (Look > Weather)
        const bool wxActiveNow = envOn && curr.weather.type > 0 && curr.weather.count > 0;
        const bool wxActivePrev = (p.envActive && p.weather.type > 0 && p.weather.count > 0)
            || (rtJustActivated && (m_lastPushedActiveMask & RT_GUI_DELTA_WEATHER_RAIN) != 0u);
        if (wxActiveNow != wxActivePrev ||
            (wxActiveNow && (p.weather.type != curr.weather.type ||
                             p.weather.count != curr.weather.count ||
                             FloatDiff(p.weather.speed, curr.weather.speed)))) {
            out.changedMask |= RT_GUI_DELTA_WEATHER_RAIN;
            if (!wxActiveNow && wxActivePrev) {
                // Weather > Clear or Weather card switch turned OFF -> clear any stale rain overlay!
                out.clearRainRequested = true;
                out.rainActive = false;
                out.rainStrength = 0.0f;
                m_lastPushedActiveMask &= ~RT_GUI_DELTA_WEATHER_RAIN;
            } else if (wxActiveNow && curr.weather.type == kRtGuiPrecipitationRain) {
                out.clearRainRequested = false;
                out.rainActive = true;
                out.rainStrength = SafeClamp(float(curr.weather.count) / 3600.0f, 0.05f, 1.0f);
                m_lastPushedActiveMask |= RT_GUI_DELTA_WEATHER_RAIN;
            } else {
                // Non-rain weather (Snow/Ash/Sand): clear RT rain strength while Environment overlay draws snow/sand.
                out.clearRainRequested = (p.weather.type == kRtGuiPrecipitationRain)
                    || ((m_lastPushedActiveMask & RT_GUI_DELTA_WEATHER_RAIN) != 0u);
                out.rainActive = false;
                out.rainStrength = 0.0f;
                m_lastPushedActiveMask &= ~RT_GUI_DELTA_WEATHER_RAIN;
            }
        }

        // Wind debris is not mirrored: it has its own row (`mirv_rt debris`), so Gusts and
        // Tumbleweeds never move it.

        m_prev = curr;
        return out;
    }

private:
    bool          m_hasPrev = false;
    RtGuiSnapshot m_prev{};
    uint32_t      m_lastPushedActiveMask = RT_GUI_DELTA_NONE;
};

// ============================================================================
// Pure In-Place Applicator for RtHdriSettings (Never Clobbers Untouched Fields!)
// Returns true if any RtHdriSettings field was updated.
// ============================================================================
inline bool ApplyRtGuiDeltaToHdriSettings(const RtGuiDelta& d, RtHdriSettings& s) {
    bool touched = false;
    if ((d.changedMask & RT_GUI_DELTA_COLOR_LENS) != 0u) {
        if ((d.postChanged & RT_GUI_POST_SATURATION) != 0u) s.postSaturation = d.postSaturation;
        if ((d.postChanged & RT_GUI_POST_CONTRAST) != 0u)   s.contrast = d.postContrast;
        if ((d.postChanged & RT_GUI_POST_TINT) != 0u)       s.gradeTint = d.postTint;
        if ((d.postChanged & RT_GUI_POST_BLOOM) != 0u)      s.bloomMix = d.postBloomMix;
        if ((d.postChanged & RT_GUI_POST_VIGNETTE) != 0u)   s.vignette = d.postVignette;
        if ((d.postChanged & RT_GUI_POST_EXPOSURE) != 0u)
            s.gradeExposureEv = detail::SafeClamp(d.postExposureEv, -12.0f, 12.0f);
        touched = true;
    }
    if ((d.changedMask & RT_GUI_DELTA_SKY_ORIENT) != 0u) {
        s.yawDeg = d.skyYawDeg;
        s.tiltPitchDeg = d.skyTiltPitchDeg;
        s.mirror = d.skyMirror;
        touched = true;
    }
    if ((d.changedMask & RT_GUI_DELTA_SKY_TINT) != 0u) {
        s.tint = d.skyTint;
        touched = true;
    }
    if ((d.changedMask & RT_GUI_DELTA_SKYBOX_SOURCE) != 0u) {
        if (d.loadCustomHdri) {
            s.useProcedural = false;
        } else if (d.switchToProceduralSky) {
            s.useProcedural = true;
        }
        touched = true;
    }
    if ((d.changedMask & RT_GUI_DELTA_WORLD_SUN) != 0u) {
        s.procSunAzimuthDeg = d.procSunAzimuthDeg;
        s.procSunElevationDeg = d.procSunElevationDeg;
        touched = true;
    }
    if ((d.changedMask & RT_GUI_DELTA_WORLD_TINT) != 0u) {
        s.sunTintOverride = d.sunTintOverride;
        touched = true;
    }
    if ((d.changedMask & RT_GUI_DELTA_WORLD_CLOUDS) != 0u) {
        s.skyCloudAmount = d.skyCloudAmount;
        touched = true;
    }
    if ((d.changedMask & RT_GUI_DELTA_EXPOSURE) != 0u) {
        s.autoExposure = d.autoExposure;
        s.exposureCompensationEv = d.exposureCompensationEv;
        s.autoExpBrightSpeed = d.autoExpBrightSpeed;
        s.autoExpDarkSpeed = d.autoExpDarkSpeed;
        touched = true;
    }
    return touched;
}

// ============================================================================
// Engine-Side Main-Thread Capture (Implemented in RtGuiSync.cpp)
// ============================================================================
RtGuiSnapshot CaptureLiveGuiSnapshot(const Environment::Frame* envFrame);

// Notifies RenderSystemDX11Hooks' unified weather overlay (e.g. Clear-weather -> 0.0f).
void SyncEngineRainOverlayStrength(float strength);

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_GUI_SYNC_H
