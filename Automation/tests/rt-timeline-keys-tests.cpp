// Ray tracing timeline keys (RtLighting/RtTimelineKeys.h): reading a keyed frame, applying it to a
// copy of the authored settings, and reading a resting value back in the key's own units.
#include "../../AfxHookSource2/Filmmaker/RtLighting/RtTimelineKeys.h"

#include <cmath>
#include <iostream>
#include <set>

using namespace Filmmaker::RtLighting;

static int g_failed = 0;
static void Check(bool ok, const std::string& what) {
    if (ok) return;
    ++g_failed;
    std::cerr << "FAILED: " << what << "\n";
}
static bool Near(double a, double b, double tolerance = 1e-3) { return std::fabs(a - b) <= tolerance; }

int main() {
    // Every key puts back exactly what it reads: keying a value at its resting place changes nothing.
    {
        RtHdriSettings sky;
        RtLightTuning light;
        light.mapLights = 1.7f;
        light.lampAngle = 2.5f;
        sky.moonPhase = 0.3f;
        sky.sunTintOverride = {1.0f, 0.9f, 0.4f};
        std::set<std::string> ids;
        for (const RtTimelineKey& key : kRtTimelineKeys) {
            Check(ids.insert(key.id).second, std::string("one entry per id: ") + key.id);
            const auto rest = RtTimelineValue(key, sky, light);
            Check(rest.size() == (key.kind == RtTimelineKind::Colour ? 3u : 1u), std::string("component count: ") + key.id);
            for (double v : rest) Check(v >= key.lo && v <= key.hi, std::string("resting value in range: ") + key.id);
            std::map<std::string, std::vector<double>> fields{{key.id, rest}};
            RtHdriSettings keyed = sky;
            RtLightTuning keyedLight = light;
            RtApplyTimeline(RtReadTimeline(fields), keyed, keyedLight);
            const auto again = RtTimelineValue(key, keyed, keyedLight);
            for (size_t i = 0; i < rest.size(); ++i)
                Check(Near(again[i], rest[i], 0.02), std::string("reads back what it wrote: ") + key.id);
        }
    }
    // A key moves its own value and leaves the others alone.
    {
        RtHdriSettings sky;
        const RtHdriSettings authored = sky;
        RtLightTuning light;
        RtApplyTimeline(RtReadTimeline({{"rt.sky_clouds", {0.9}}, {"rt.gi_bounce", {2.0}}}), sky, light);
        Check(Near(sky.skyCloudAmount, 0.9) && Near(light.giBounce, 2.0), "keyed clouds and bounce");
        Check(sky.procSunElevationDeg == authored.procSunElevationDeg && sky.procTurbidity == authored.procTurbidity &&
              light.mapLights == 1.0f && light.giSky == 1.0f, "nothing else moved");
    }
    // Time of day carries the sun; the path turns it without changing the time.
    {
        RtHdriSettings noon, night;
        RtLightTuning light;
        RtApplyTimeline(RtReadTimeline({{"rt.time", {12.0}}}), noon, light);
        RtApplyTimeline(RtReadTimeline({{"rt.time", {0.0}}}), night, light);
        Check(noon.procSunElevationDeg > 40.0f && night.procSunElevationDeg < 0.0f, "noon is high, midnight is below the horizon");
        RtHdriSettings turned = noon;
        RtApplyTimeline(RtReadTimeline({{"rt.sun_path", {200.0}}}), turned, light);
        Check(Near(turned.procSunElevationDeg, noon.procSunElevationDeg, 0.1) &&
              std::fabs(turned.procSunAzimuthDeg - noon.procSunAzimuthDeg) > 10.0f, "the path turns the sun at the same height");
        Check(Near(turned.timeOfDayHours, 12.0, 0.02), "turning the path keeps the time");
    }
    // Out-of-range numbers are held in range, and other modules' keys are not ours.
    {
        RtHdriSettings sky;
        RtLightTuning light;
        RtApplyTimeline(RtReadTimeline({{"rt.sun_power", {99.0}}, {"rt.sun_color", {255.0, 0.0, 500.0}}}), sky, light);
        Check(sky.sunIntensityScale == 8.0f, "sun power clamps");
        Check(sky.sunTintOverride.x == 1.0f && sky.sunTintOverride.y == 0.0f && sky.sunTintOverride.z == 1.0f, "255 is the natural colour");
        Check(RtReadTimeline({{"env.fogDensity", {1.0}}, {"skyTint", {1.0}}}).empty(), "only rt.* keys");
        Check(RtReadTimeline({{"rt.sun_color", {1.0}}}).empty(), "a short colour is ignored");
        Check(RtReadTimeline({{"rt.time", {3.0}}}) == RtReadTimeline({{"rt.time", {3.0}}}) &&
              RtReadTimeline({{"rt.time", {3.0}}}) != RtReadTimeline({{"rt.time", {3.1}}}), "a held key compares equal");
    }
    if (g_failed) {
        std::cerr << g_failed << " checks failed\n";
        return 1;
    }
    std::cout << "RtTimelineKeysTests passed\n";
    return 0;
}
