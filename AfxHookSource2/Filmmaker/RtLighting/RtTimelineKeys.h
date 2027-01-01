#pragma once
// RtTimelineKeys.h -- the ray tracing values a timeline key can drive: the sky and lighting keys of
// Look > Ray Tracing. One table, used by the key catalog (SceneKeyframeCatalog.cpp), the inspector's
// resting values (SceneKeys.cpp) and the renderer (RtLightingPipeline.cpp).
//
// The renderer applies keyed values to a COPY of the authored settings, so the Ray Tracing card, its
// saved values and `mirv_rt status` never see them, and the authored look comes back when the keys end.
// Engine-free; tested by Automation/tests/rt-timeline-keys-tests.cpp.
#include "RtHdriMath.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Filmmaker::RtLighting {

struct RtLightTuning {
    float mapLights = 1.0f;
    float playerFill = 1.0f;
    float giBounce = 1.0f;
    float giSky = 1.0f;
    float lampAngle = 1.0f;
    float shadowSoftness = 1.0f;
};

enum class RtTimelineKind { Number, Angle, Colour };

// Exactly one of `sky` and `light` is set for a plain number; the three that need more than a plain
// write (time of day, sun path, haze, sun size, sun colour) have both null and are handled by id.
struct RtTimelineKey {
    const char* id;
    RtTimelineKind kind;
    float lo;
    float hi;
    float RtHdriSettings::*sky;
    float RtLightTuning::*light;
};

// In the order the Ray Tracing card shows them. Ids are "rt." + the mirv_rt command of the same value.
inline constexpr RtTimelineKey kRtTimelineKeys[] = {
    {"rt.time",            RtTimelineKind::Number, 0.0f, 24.0f,  nullptr, nullptr},
    {"rt.sun_path",        RtTimelineKind::Angle,  0.0f, 360.0f, nullptr, nullptr},
    {"rt.sun_power",       RtTimelineKind::Number, 0.0f, 8.0f,   &RtHdriSettings::sunIntensityScale, nullptr},
    {"rt.sun_angle",       RtTimelineKind::Number, 0.0f, 5.0f,   nullptr, nullptr},
    {"rt.sun_color",       RtTimelineKind::Colour, 0.0f, 255.0f, nullptr, nullptr},
    {"rt.sky_haze",        RtTimelineKind::Number, 0.0f, 2.0f,   nullptr, nullptr},
    {"rt.sky_clouds",      RtTimelineKind::Number, 0.0f, 1.0f,   &RtHdriSettings::skyCloudAmount, nullptr},
    {"rt.sky_storm",       RtTimelineKind::Number, 0.0f, 1.0f,   &RtHdriSettings::skyStormDarkness, nullptr},
    {"rt.sky_density",     RtTimelineKind::Number, 0.2f, 2.0f,   &RtHdriSettings::skyCloudDensity, nullptr},
    {"rt.sky_height",      RtTimelineKind::Number, 500.0f, 4000.0f, &RtHdriSettings::skyCloudHeightM, nullptr},
    {"rt.sky_wisps",       RtTimelineKind::Number, 0.0f, 1.0f,   &RtHdriSettings::skyWisps, nullptr},
    {"rt.sky_contrails",   RtTimelineKind::Number, 0.0f, 1.0f,   &RtHdriSettings::skyContrails, nullptr},
    {"rt.stars",           RtTimelineKind::Number, 0.0f, 1.0f,   &RtHdriSettings::skyStars, nullptr},
    {"rt.moon",            RtTimelineKind::Number, 0.0f, 4.0f,   &RtHdriSettings::moonBrightness, nullptr},
    {"rt.moon_phase",      RtTimelineKind::Number, 0.0f, 1.0f,   &RtHdriSettings::moonPhase, nullptr},
    {"rt.moon_size",       RtTimelineKind::Number, 0.25f, 10.0f, &RtHdriSettings::moonSizeDeg, nullptr},
    {"rt.gi_bounce",       RtTimelineKind::Number, 0.0f, 4.0f,   nullptr, &RtLightTuning::giBounce},
    {"rt.gi_sky",          RtTimelineKind::Number, 0.0f, 2.0f,   nullptr, &RtLightTuning::giSky},
    {"rt.player_fill",     RtTimelineKind::Number, 0.0f, 2.0f,   nullptr, &RtLightTuning::playerFill},
    {"rt.map_lights",      RtTimelineKind::Number, 0.0f, 8.0f,   nullptr, &RtLightTuning::mapLights},
    {"rt.lamp_angle",      RtTimelineKind::Number, 0.0f, 5.0f,   nullptr, &RtLightTuning::lampAngle},
    {"rt.shadow_softness", RtTimelineKind::Number, 0.0f, 4.0f,   nullptr, &RtLightTuning::shadowSoftness},
    {"rt.exposure_bias",   RtTimelineKind::Number, -6.0f, 6.0f,  &RtHdriSettings::exposureCompensationEv, nullptr},
};

// Sky haze is the atmosphere's turbidity on a 0..2 scale (mirv_rt sky_haze).
inline float RtHazeToTurbidity(float haze) { return 1.10f + haze * 1.90f; }
inline float RtTurbidityToHaze(float turbidity) { return RtClamp((turbidity - 1.10f) / 1.90f, 0.0f, 2.0f); }

// The sun's width on screen and for its shadows (mirv_rt sun_angle): 0 is the sky's own.
inline void RtSetSunAngle(RtHdriSettings& s, float deg) {
    s.sunAngleOverrideDeg = deg;
    s.procSunAngularDiamDeg = deg > 0.01f ? RtClamp(deg, 0.1f, 5.0f) : 1.15f;
}

// A colour key is a colour bar: white (255) is the natural colour, as on the card.
inline constexpr double kRtColourKeyScale = 255.0;

// The authored value of one key, in the key's own units.
inline std::vector<double> RtTimelineValue(const RtTimelineKey& key, const RtHdriSettings& sky, const RtLightTuning& light) {
    if (key.sky) return {double(sky.*(key.sky))};
    if (key.light) return {double(light.*(key.light))};
    const std::string id = key.id;
    if (id == "rt.sky_haze") return {double(RtTurbidityToHaze(sky.procTurbidity))};
    if (id == "rt.sun_angle")
        return {double(sky.sunAngleOverrideDeg > 0.001f ? sky.sunAngleOverrideDeg : sky.procSunAngularDiamDeg)};
    if (id == "rt.sun_color")
        return {RtClamp(sky.sunTintOverride.x, 0.0f, 1.0f) * kRtColourKeyScale,
                RtClamp(sky.sunTintOverride.y, 0.0f, 1.0f) * kRtColourKeyScale,
                RtClamp(sky.sunTintOverride.z, 0.0f, 1.0f) * kRtColourKeyScale};
    RtHdriSettings day = sky; // the time and path the sun stands at, however it got there
    RtFollowSun(day);
    return {double(id == "rt.time" ? day.timeOfDayHours : day.sunPathDeg)};
}

// The keyed ray tracing values of one frame, in table order. Compared between frames, so a held key
// costs nothing and the sky is rebuilt only when a value moves.
using RtTimelineValues = std::vector<std::pair<const RtTimelineKey*, std::vector<double>>>;

inline RtTimelineValues RtReadTimeline(const std::map<std::string, std::vector<double>>& fields) {
    RtTimelineValues out;
    const auto first = fields.lower_bound("rt.");
    if (first == fields.end() || first->first.rfind("rt.", 0) != 0) return out;
    for (const RtTimelineKey& key : kRtTimelineKeys) {
        const auto f = fields.find(key.id);
        if (f != fields.end() && f->second.size() >= (key.kind == RtTimelineKind::Colour ? 3u : 1u))
            out.emplace_back(&key, f->second);
    }
    return out;
}

inline void RtApplyTimeline(const RtTimelineValues& values, RtHdriSettings& sky, RtLightTuning& light) {
    for (const auto& [key, numbers] : values) {
        const float v = RtClamp(float(numbers[0]), key->lo, key->hi);
        const std::string id = key->id;
        if (key->sky) sky.*(key->sky) = v;
        else if (key->light) light.*(key->light) = v;
        else if (id == "rt.time") RtSetTimeOfDay(sky, v);
        else if (id == "rt.sun_path") RtSetSunPath(sky, float(numbers[0])); // an angle wraps
        else if (id == "rt.sky_haze") sky.procTurbidity = RtHazeToTurbidity(v);
        else if (id == "rt.sun_angle") RtSetSunAngle(sky, v);
        else if (id == "rt.sun_color")
            sky.sunTintOverride = {RtClamp(float(numbers[0] / kRtColourKeyScale), 0.0f, 1.0f),
                                   RtClamp(float(numbers[1] / kRtColourKeyScale), 0.0f, 1.0f),
                                   RtClamp(float(numbers[2] / kRtColourKeyScale), 0.0f, 1.0f)};
    }
}

} // namespace Filmmaker::RtLighting
