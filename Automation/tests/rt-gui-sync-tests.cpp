// ============================================================================
// rt-gui-sync-tests.cpp — Standalone Unit Tests for RtGuiSync.h (#252 / #271)
//
// Proves every change-triggered GUI -> RtLightingPipeline sync invariant:
//   1. <windows.h> without NOMINMAX compiles cleanly at /std:c++17 /W4 /WX.
//   2. Headless `mirv_rt` non-clobber when Environment is inactive.
//   3. Per-group isolation (untouched groups never emit deltas or clobber CLI).
//   4. 0 ms transform/post edits (SkyOrient, Color & Lens) NEVER set skyContentDirty.
//   5. Custom .hdr/.exr SkyboxLibrary tiles vs. Map default -> procedural fallback.
//   6. World sun/tint/clouds separation, Exposure precedence, Fog, Wet/Puddles,
//      Clear-weather rain reset, and Wind Debris transitions.
//   7. ApplyRtGuiDeltaToHdriSettings preserves all untouched RtHdriSettings fields.
// ============================================================================

#ifdef _WIN32
// Intentionally omit NOMINMAX to prove RtGuiSync.h is 100% <windows.h> safe.
#include <windows.h>
#endif

#include "../../AfxHookSource2/Filmmaker/RtLighting/RtGuiSync.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

namespace {

int g_passed = 0;
int g_failed = 0;

void Check(bool cond, const char* expr, int line) {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
    }
}

bool Near(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

using namespace Filmmaker::RtLighting;
using namespace Filmmaker::Environment;

void TestHdriExtensionFilter() {
    CHECK(IsSupportedHdriFilePath("C:/skies/golden_hour.hdr"));
    CHECK(IsSupportedHdriFilePath("D:\\HDRI\\STORM_01.HDR"));
    CHECK(IsSupportedHdriFilePath("C:/skies/overcast_4k.exr"));
    CHECK(IsSupportedHdriFilePath("E:/assets/Night.ExR"));
    CHECK(!IsSupportedHdriFilePath(""));
    CHECK(!IsSupportedHdriFilePath(".hd"));
    CHECK(!IsSupportedHdriFilePath("materials/skybox/sky_de_inferno.vmat"));
    CHECK(!IsSupportedHdriFilePath("C:/skies/panorama.png"));
    CHECK(!IsSupportedHdriFilePath("C:/skies/panorama.jpg"));
}

void TestHeadlessCliNonClobber() {
    RtGuiSyncTracker tracker;
    CHECK(!tracker.HasBaseline());

    // Untouched CS2 session: envActive == false, LightFx default amount == 1.0f, white tint.
    RtGuiSnapshot snap{};
    const RtGuiDelta d0 = tracker.Update(snap, /*rtJustActivated=*/true);
    CHECK(tracker.HasBaseline());
    CHECK(!d0.Any());
    CHECK(d0.changedMask == RT_GUI_DELTA_NONE);
    CHECK(!d0.skyContentDirty);

    // Even if inactive Environment holds stale prior edits, headless activation must not clobber mirv_rt.
    tracker.Reset();
    CHECK(!tracker.HasBaseline());
    RtGuiSnapshot staleEnv{};
    staleEnv.envActive = false;
    staleEnv.envExposure = 2.0f;
    staleEnv.climate[CL_fogDensity] = 1.5f;
    staleEnv.climate[CL_wet] = 0.8f;
    const RtGuiDelta d1 = tracker.Update(staleEnv, /*rtJustActivated=*/true);
    CHECK(d1.changedMask == RT_GUI_DELTA_NONE);

    // Steady-state identical next frame emits nothing.
    const RtGuiDelta d2 = tracker.Update(staleEnv, /*rtJustActivated=*/false);
    CHECK(!d2.Any());
}

void TestActiveLookSyncsOnlyNonDefaultGroups() {
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    snap.envActive = true;
    snap.climate[CL_enabled] = 1.0f;
    snap.climate[CL_fogDensity] = 0.5f;
    // The scene's sun lights the fog and the snow. It never moves the ray traced sun or sky.
    snap.climate[CL_sunAzimuth] = 210.0f;
    snap.climate[CL_sunElevation] = 14.0f;

    const RtGuiDelta d = tracker.Update(snap, /*rtJustActivated=*/true);
    CHECK(d.changedMask == RT_GUI_DELTA_FOG);
    CHECK(!d.skyContentDirty);
    CHECK(d.fogEnabled);
    CHECK(Near(d.fogBaseDensity, 0.5f * 0.0014f));

    // Untouched groups MUST NOT fire on activation (never clobber mirv_rt defaults/CLI).
    CHECK((d.changedMask & RT_GUI_DELTA_COLOR_LENS) == 0u);
    CHECK((d.changedMask & RT_GUI_DELTA_WET_PUDDLES) == 0u);
    CHECK((d.changedMask & RT_GUI_DELTA_WEATHER_RAIN) == 0u);
    CHECK((d.changedMask & RT_GUI_DELTA_EXPOSURE) == 0u);
    CHECK((d.changedMask & RT_GUI_DELTA_SKY_ORIENT) == 0u);
    CHECK((d.changedMask & RT_GUI_DELTA_WORLD_SUN) == 0u);
}

void TestColorLensDirectAndZeroMsPost() {
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    tracker.Update(snap, /*rtJustActivated=*/true);

    // Look > Color & lens > Exposure writes `environment set exposure` WITHOUT enabling g_scene.enabled.
    snap.envExposure = 2.0f;
    snap.envTint = {1.1f, 0.95f, 0.85f};
    const RtGuiDelta d0 = tracker.Update(snap, false);
    CHECK(d0.changedMask == RT_GUI_DELTA_COLOR_LENS);
    CHECK(!d0.skyContentDirty);
    CHECK(Near(d0.postExposureEv, 1.0f)); // log2(2.0) == +1.0 EV
    CHECK(Near(d0.postTint.x, 1.1f));
    CHECK(Near(d0.postTint.y, 0.95f));
    CHECK(Near(d0.postTint.z, 0.85f));
    CHECK(Near(d0.postSaturation, 1.0f));
    CHECK(Near(d0.postBloomMix, 0.0f));

    // Now enable climate sliders (Saturation/Contrast/Bloom/Vignette).
    snap.envActive = true;
    snap.climate[CL_enabled] = 1.0f;
    snap.climate[CL_saturation] = 1.25f;
    snap.climate[CL_contrast] = 1.15f;
    snap.climate[CL_bloom] = 1.0f;
    snap.climate[CL_vignette] = 0.35f;
    const RtGuiDelta d1 = tracker.Update(snap, false);
    CHECK(d1.changedMask == RT_GUI_DELTA_COLOR_LENS);
    CHECK(!d1.skyContentDirty);
    CHECK(Near(d1.postSaturation, 1.25f));
    CHECK(Near(d1.postContrast, 1.15f));
    CHECK(Near(d1.postBloomMix, 0.068f));
    CHECK(Near(d1.postVignette, 0.35f));

    // Applying COLOR_LENS to RtHdriSettings must preserve custom HDRI & tonemapOperator.
    RtHdriSettings hdri{};
    hdri.useProcedural = false;
    hdri.tonemapOperator = RT_TONEMAP_ACES;
    hdri.yawDeg = 123.0f;
    CHECK(ApplyRtGuiDeltaToHdriSettings(d1, hdri));
    CHECK(!hdri.useProcedural);
    CHECK(hdri.tonemapOperator == RT_TONEMAP_ACES);
    CHECK(Near(hdri.yawDeg, 123.0f));
    CHECK(Near(hdri.postSaturation, 1.25f));
    CHECK(Near(hdri.contrast, 1.15f));
    CHECK(Near(hdri.bloomMix, 0.068f));
    CHECK(Near(hdri.vignette, 0.35f));
    // Only what moved is written: an exposure bias set through `mirv_rt` survives a saturation drag.
    CHECK(Near(hdri.exposureCompensationEv, RtHdriSettings{}.exposureCompensationEv));
    CHECK(ApplyRtGuiDeltaToHdriSettings(d0, hdri));
    // Color & lens exposure and tint are a grade of their own: the metered exposure and the sky stay put.
    CHECK(Near(hdri.gradeExposureEv, 1.0f));
    CHECK(Near(hdri.gradeTint.x, 1.1f));
    CHECK(Near(hdri.exposureCompensationEv, RtHdriSettings{}.exposureCompensationEv));
    CHECK(Near(hdri.tint.x, RtHdriSettings{}.tint.x));
    CHECK(Near(hdri.postSaturation, 1.25f));
    CHECK(Near(hdri.bloomMix, 0.068f));

    // Dragging saturation alone leaves the bloom and vignette alone.
    hdri.bloomMix = 0.11f;
    hdri.vignette = 0.2f;
    snap.climate[CL_saturation] = 1.4f;
    CHECK(ApplyRtGuiDeltaToHdriSettings(tracker.Update(snap, false), hdri));
    CHECK(Near(hdri.postSaturation, 1.4f));
    CHECK(Near(hdri.bloomMix, 0.11f));
    CHECK(Near(hdri.vignette, 0.2f));
}

void TestSkyOrientZeroMsAndCustomHdriLifecycle() {
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    tracker.Update(snap, true);

    // 1. Pick custom .hdr tile in Look > Skybox & clouds
    snap.skyboxName = "belfast_sunset";
    snap.skyboxSourcePath = "C:/Users/test/HDRI/belfast_sunset_4k.hdr";
    const RtGuiDelta dLoad = tracker.Update(snap, false);
    CHECK(dLoad.changedMask == RT_GUI_DELTA_SKYBOX_SOURCE);
    CHECK(dLoad.loadCustomHdri);
    CHECK(!dLoad.switchToProceduralSky);
    CHECK(dLoad.skyContentDirty);
    CHECK(dLoad.customHdriPath == snap.skyboxSourcePath);

    RtHdriSettings hdri{};
    hdri.useProcedural = true;
    hdri.tonemapOperator = RT_TONEMAP_AGX_PUNCHY;
    CHECK(ApplyRtGuiDeltaToHdriSettings(dLoad, hdri));
    CHECK(!hdri.useProcedural);

    // 2. Drag SkyOrient yaw/pitch/mirror -> 0 ms transform ONLY, NEVER sets skyContentDirty!
    snap.skyOrientYaw = 145.0f;
    snap.skyOrientPitch = 12.0f;
    snap.skyOrientMirror = true;
    const RtGuiDelta dRot = tracker.Update(snap, false);
    CHECK(dRot.changedMask == RT_GUI_DELTA_SKY_ORIENT);
    CHECK(!dRot.skyContentDirty);
    CHECK(!dRot.loadCustomHdri);
    CHECK(Near(dRot.skyYawDeg, 145.0f));
    CHECK(Near(dRot.skyTiltPitchDeg, 12.0f));
    CHECK(dRot.skyMirror);

    CHECK(ApplyRtGuiDeltaToHdriSettings(dRot, hdri));
    CHECK(!hdri.useProcedural); // custom HDRI preserved!
    CHECK(Near(hdri.yawDeg, 145.0f));
    CHECK(Near(hdri.tiltPitchDeg, 12.0f));
    CHECK(hdri.mirror);
    CHECK(hdri.tonemapOperator == RT_TONEMAP_AGX_PUNCHY);

    // 3. Switching to a stock CS2 sky (no .hdr/.exr sourcePath) must NOT queue invalid HDRI load
    snap.skyboxName = "sky_de_inferno";
    snap.skyboxSourcePath.clear();
    const RtGuiDelta dStock = tracker.Update(snap, false);
    CHECK(dStock.changedMask == RT_GUI_DELTA_NONE);
    CHECK(!dStock.loadCustomHdri);

    // 4. Clicking "Map default" switches back to procedural sky
    snap.skyboxName.clear();
    snap.skyboxSourcePath.clear();
    const RtGuiDelta dDefault = tracker.Update(snap, false);
    CHECK(dDefault.changedMask == RT_GUI_DELTA_SKYBOX_SOURCE);
    CHECK(dDefault.switchToProceduralSky);
    CHECK(!dDefault.loadCustomHdri);
    CHECK(dDefault.skyContentDirty);
    CHECK(ApplyRtGuiDeltaToHdriSettings(dDefault, hdri));
    CHECK(hdri.useProcedural);
}

void TestWorldSunTintAndCloudsAreSeparate() {
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    tracker.Update(snap, true);

    snap.worldSunYaw = 90.0f;
    snap.worldSunPitch = 10.0f;
    const RtGuiDelta dSun = tracker.Update(snap, false);
    CHECK(dSun.changedMask == RT_GUI_DELTA_WORLD_SUN);
    CHECK(dSun.skyContentDirty);
    CHECK(Near(dSun.procSunAzimuthDeg, 132.0f)); // (42 + 90) % 360
    CHECK(Near(dSun.procSunElevationDeg, 28.0f)); // 18 + 10

    // Moving the sun leaves the clouds and the sun colour set through `mirv_rt` alone.
    RtHdriSettings hdri{};
    hdri.skyCloudAmount = 0.9f;
    hdri.sunTintOverride = {1.3f, 1.0f, 0.8f};
    CHECK(ApplyRtGuiDeltaToHdriSettings(dSun, hdri));
    CHECK(Near(hdri.procSunAzimuthDeg, 132.0f));
    CHECK(Near(hdri.skyCloudAmount, 0.9f));
    CHECK(Near(hdri.sunTintOverride.x, 1.3f));

    snap.worldLightTint = {1.0f, 0.7f, 0.4f};
    snap.worldLightAmount = 0.5f;
    const RtGuiDelta dTint = tracker.Update(snap, false);
    CHECK(dTint.changedMask == RT_GUI_DELTA_WORLD_TINT);
    CHECK(ApplyRtGuiDeltaToHdriSettings(dTint, hdri));
    CHECK(Near(hdri.sunTintOverride.x, 1.0f));
    CHECK(Near(hdri.sunTintOverride.y, 0.85f));
    CHECK(Near(hdri.sunTintOverride.z, 0.70f));
    CHECK(Near(hdri.skyCloudAmount, 0.9f));

    snap.worldCloudDensity = 1.5f;
    const RtGuiDelta dClouds = tracker.Update(snap, false);
    CHECK(dClouds.changedMask == RT_GUI_DELTA_WORLD_CLOUDS);
    CHECK(ApplyRtGuiDeltaToHdriSettings(dClouds, hdri));
    CHECK(Near(hdri.skyCloudAmount, 1.5f * 0.52f));
    CHECK(Near(hdri.procSunAzimuthDeg, 132.0f));
}

void TestWeatherLeavesTheSkyAlone() {
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    snap.envActive = true;
    tracker.Update(snap, false);

    RtHdriSettings sky{};
    sky.skyCloudAmount = 0.30f;
    sky.skyWindSpeedMs = 3.0f;

    // Rain, a downpour, snow, ash, sand and clear: the clouds stay where the user put them.
    const int weathers[][2] = {{kRtGuiPrecipitationRain, 3600}, {kRtGuiPrecipitationRain, 5200},
                               {2, 1200}, {3, 1500}, {7, 2400}, {0, 2400}};
    for (const auto& w : weathers) {
        snap.weather.type = w[0];
        snap.weather.count = w[1];
        const RtGuiDelta d = tracker.Update(snap, false);
        CHECK(!d.skyContentDirty);
        CHECK(!ApplyRtGuiDeltaToHdriSettings(d, sky));
    }
    CHECK(Near(sky.skyCloudAmount, 0.30f));
    CHECK(Near(sky.skyStormDarkness, RtHdriSettings{}.skyStormDarkness));
    CHECK(Near(sky.skyWindSpeedMs, 3.0f));
}

void TestExposurePrecedence() {
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    tracker.Update(snap, true);

    // 1. World Eye Adaptation
    snap.worldAutoExpOn = true;
    snap.worldAutoExpSpeed = 4.0f;
    snap.worldAutoExpComp = 0.75f;
    const RtGuiDelta dWorldExp = tracker.Update(snap, false);
    CHECK(dWorldExp.changedMask == RT_GUI_DELTA_EXPOSURE);
    CHECK(dWorldExp.autoExposure);
    CHECK(Near(dWorldExp.exposureCompensationEv, 0.75f));
    CHECK(Near(dWorldExp.autoExpBrightSpeed, 4.0f));
    CHECK(Near(dWorldExp.autoExpDarkSpeed, 2.4f));

    // 2. Pinned exposure ALWAYS wins over eye adaptation!
    snap.pinnedExposure = 0.25f; // log2(0.25) == -2.0 EV
    const RtGuiDelta dPinned = tracker.Update(snap, false);
    CHECK(dPinned.changedMask == RT_GUI_DELTA_EXPOSURE);
    CHECK(!dPinned.autoExposure);
    CHECK(Near(dPinned.exposureCompensationEv, -2.0f));

    // Both exposures changing in one frame: each keeps its own value.
    snap.envExposure = 4.0f; // +2.0 EV
    snap.pinnedExposure = 0.5f; // -1.0 EV
    const RtGuiDelta dBoth = tracker.Update(snap, false);
    CHECK((dBoth.changedMask & RT_GUI_DELTA_COLOR_LENS) != 0u);
    CHECK((dBoth.changedMask & RT_GUI_DELTA_EXPOSURE) != 0u);
    RtHdriSettings hdri{};
    CHECK(ApplyRtGuiDeltaToHdriSettings(dBoth, hdri));
    CHECK(!hdri.autoExposure);
    CHECK(Near(hdri.exposureCompensationEv, -1.0f));
    CHECK(Near(hdri.gradeExposureEv, 2.0f));
}

void TestFogWetPuddlesAndDebrisIsolation() {
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    snap.envActive = true;
    snap.climate[CL_enabled] = 1.0f;
    tracker.Update(snap, true);

    // 1. Fog only (Half-Life: Alyx light-interacting RT volumetric fog)
    snap.climate[CL_fogDensity] = 2.0f;
    snap.climate[CL_fogStart] = 150.0f;
    snap.climate[CL_fogRange] = 5000.0f;
    snap.climate[CL_fogHeight] = 500.0f;
    snap.climate[CL_fogNoise] = 0.7f;
    snap.climate[CL_lightShafts] = 1.0f;
    snap.climate[CL_fogLightIntensity] = 1.5f;
    snap.climate[CL_scatter] = 0.75f;
    snap.climate[CL_alyxFog] = 1.0f;
    snap.envFogColor = {0.8f, 0.85f, 0.9f};
    const RtGuiDelta dFog = tracker.Update(snap, false);
    CHECK(dFog.changedMask == RT_GUI_DELTA_FOG);
    CHECK(!dFog.skyContentDirty);
    CHECK(dFog.fogEnabled);
    CHECK(Near(dFog.fogBaseDensity, 0.0028f));
    CHECK(Near(dFog.fogStartFadeDist, 150.0f));
    CHECK(Near(dFog.fogFarDist, 5000.0f));
    CHECK(Near(dFog.fogHeightFalloff, 1.0f / 500.0f));
    CHECK(Near(dFog.fogMieForwardG, 0.75f));
    CHECK(Near(dFog.fogLightIntensity, 1.5f));
    CHECK(dFog.fogLightShafts);
    CHECK(dFog.fogAlyxStyle);
    CHECK(Near(dFog.fogDoorwayBoost, 3.3f));

    // Toggle Half-Life: Alyx fog style off cleanly
    snap.climate[CL_alyxFog] = 0.0f;
    const RtGuiDelta dFogStd = tracker.Update(snap, false);
    CHECK(dFogStd.changedMask == RT_GUI_DELTA_FOG);
    CHECK(!dFogStd.fogAlyxStyle);
    CHECK(dFogStd.fogLightShafts);
    CHECK(Near(dFogStd.fogLightIntensity, 1.5f));

    // Disable LightShafts -> fogLightShafts becomes false and fogDoorwayBoost becomes 0
    snap.climate[CL_lightShafts] = 0.0f;
    const RtGuiDelta dFogNoShaft = tracker.Update(snap, false);
    CHECK(dFogNoShaft.changedMask == RT_GUI_DELTA_FOG);
    CHECK(!dFogNoShaft.fogLightShafts);
    CHECK(Near(dFogNoShaft.fogDoorwayBoost, 0.0f));

    // 2D sim GroundFog MUST NEVER trigger RT_GUI_DELTA_FOG (100% untouched & isolated!)
    snap.climate[CL_groundFog] = 1.0f;
    snap.climate[CL_groundFogCoverage] = 0.9f;
    snap.climate[CL_groundFogHeight] = 80.0f;
    const RtGuiDelta dGroundOnly = tracker.Update(snap, false);
    CHECK(dGroundOnly.changedMask == RT_GUI_DELTA_NONE);
    CHECK(!dGroundOnly.Any());

    // 2. Wetness & Puddles only
    snap.climate[CL_wet] = 0.8f;
    snap.climate[CL_puddles] = 0.6f;
    snap.climate[CL_ripple] = 1.2f;
    snap.climate[CL_reflectionRoughness] = 0.0f;
    snap.climate[CL_maskScale] = 0.05f;
    snap.weather.windX = 30.0f;
    snap.weather.windY = 40.0f;
    const RtGuiDelta dWet = tracker.Update(snap, false);
    CHECK(dWet.changedMask == RT_GUI_DELTA_WET_PUDDLES);
    CHECK(!dWet.skyContentDirty);
    CHECK(Near(dWet.wetness, 0.8f));
    CHECK(Near(dWet.puddleCoverage, 0.6f));
    CHECK(Near(dWet.rainRippleStrength, 0.6f));
    CHECK(Near(dWet.wallStreakStrength, 0.8f * 0.85f));
    CHECK(Near(dWet.wetRoughnessFloor, 0.015f));
    CHECK(Near(dWet.puddleScale, 0.05f));
    CHECK(Near(dWet.windDir.x, 0.6f));
    CHECK(Near(dWet.windDir.y, 0.8f));

    // 3. Gusts and tumbleweeds never touch Ray Tracing: wind debris has its own row.
    snap.climate[CL_gusts] = 0.4f;
    snap.climate[CL_tumbleweeds] = 12.0f;
    CHECK(tracker.Update(snap, false).changedMask == RT_GUI_DELTA_NONE);
}

void TestWeatherRainAndClearTransitions() {
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    snap.envActive = true;
    snap.climate[CL_enabled] = 1.0f;
    tracker.Update(snap, true);

    // 1. Weather > Rain (count 1800 -> strength 0.5)
    snap.weather.type = kRtGuiPrecipitationRain;
    snap.weather.count = 1800;
    const RtGuiDelta dRain = tracker.Update(snap, false);
    CHECK(dRain.changedMask == RT_GUI_DELTA_WEATHER_RAIN);
    CHECK(dRain.rainActive);
    CHECK(!dRain.clearRainRequested);
    CHECK(Near(dRain.rainStrength, 0.5f));

    // 2. Weather > Clear -> MUST set clearRainRequested = true and rainStrength = 0!
    snap.weather.type = 0;
    const RtGuiDelta dClear = tracker.Update(snap, false);
    CHECK(dClear.changedMask == RT_GUI_DELTA_WEATHER_RAIN);
    CHECK(dClear.clearRainRequested);
    CHECK(!dClear.rainActive);
    CHECK(Near(dClear.rainStrength, 0.0f));

    // 3. Rain -> Snow transition MUST also clear stale rain overlay!
    snap.weather.type = kRtGuiPrecipitationRain;
    snap.weather.count = 3600;
    const RtGuiDelta dHeavy = tracker.Update(snap, false);
    CHECK(dHeavy.rainActive);
    CHECK(Near(dHeavy.rainStrength, 1.0f));

    snap.weather.type = 2; // Snow
    const RtGuiDelta dSnow = tracker.Update(snap, false);
    CHECK(dSnow.changedMask == RT_GUI_DELTA_WEATHER_RAIN);
    CHECK(dSnow.clearRainRequested);
    CHECK(!dSnow.rainActive);
    CHECK(Near(dSnow.rainStrength, 0.0f));

    // 4. Rain -> Environment OFF MUST also request clearRainRequested!
    snap.weather.type = kRtGuiPrecipitationRain;
    snap.weather.count = 1800;
    tracker.Update(snap, false);

    snap.envActive = false;
    const RtGuiDelta dEnvOff = tracker.Update(snap, false);
    CHECK((dEnvOff.changedMask & RT_GUI_DELTA_WEATHER_RAIN) != 0u);
    CHECK(dEnvOff.clearRainRequested);
    CHECK(!dEnvOff.rainActive);
    CHECK(Near(dEnvOff.rainStrength, 0.0f));
}

void TestSkyTintZeroMsSync() {
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    tracker.Update(snap, true);

    // Selecting a sky tint + brightness in Ray Tracing > Sky & HDRI is 0 ms (never skyContentDirty).
    snap.skyColorTinted = true;
    snap.skyColorRgb = {1.0f, 0.7f, 0.4f};
    snap.skyColorBrightness = 0.5f;
    const RtGuiDelta dTint = tracker.Update(snap, false);
    CHECK(dTint.changedMask == RT_GUI_DELTA_SKY_TINT);
    CHECK(!dTint.skyContentDirty);
    CHECK(Near(dTint.skyTint.x, 0.5f));
    CHECK(Near(dTint.skyTint.y, 0.35f));
    CHECK(Near(dTint.skyTint.z, 0.2f));

    RtHdriSettings hdri{};
    hdri.useProcedural = false;
    hdri.yawDeg = 90.0f;
    CHECK(ApplyRtGuiDeltaToHdriSettings(dTint, hdri));
    CHECK(!hdri.useProcedural);
    CHECK(Near(hdri.yawDeg, 90.0f));
    CHECK(Near(hdri.tint.x, 0.5f));
    CHECK(Near(hdri.tint.y, 0.35f));
    CHECK(Near(hdri.tint.z, 0.2f));

    // Dragging Saturation/Bloom in Color & lens MUST NOT clobber an active Sky tint!
    snap.envActive = true;
    snap.climate[CL_enabled] = 1.0f;
    snap.climate[CL_saturation] = 1.3f;
    snap.climate[CL_bloom] = 0.5f;
    const RtGuiDelta dSat = tracker.Update(snap, false);
    CHECK(dSat.changedMask == RT_GUI_DELTA_COLOR_LENS);
    CHECK((dSat.postChanged & RT_GUI_POST_TINT) == 0u);
    CHECK(ApplyRtGuiDeltaToHdriSettings(dSat, hdri));
    CHECK(Near(hdri.postSaturation, 1.3f));
    CHECK(Near(hdri.tint.x, 0.5f));
    CHECK(Near(hdri.tint.y, 0.35f));
    CHECK(Near(hdri.tint.z, 0.2f));

    // Resetting Sky tint to Default restores neutral white at 0 ms.
    snap.skyColorTinted = false;
    const RtGuiDelta dDefault = tracker.Update(snap, false);
    CHECK(dDefault.changedMask == RT_GUI_DELTA_SKY_TINT);
    CHECK(!dDefault.skyContentDirty);
    CHECK(Near(dDefault.skyTint.x, 1.0f));
    CHECK(Near(dDefault.skyTint.y, 1.0f));
    CHECK(Near(dDefault.skyTint.z, 1.0f));
    CHECK(ApplyRtGuiDeltaToHdriSettings(dDefault, hdri));
    CHECK(Near(hdri.tint.x, 1.0f));
    CHECK(Near(hdri.tint.y, 1.0f));
    CHECK(Near(hdri.tint.z, 1.0f));

    // Scene tint and Sky tint changing on the same frame: each keeps its own colour.
    snap.skyColorTinted = true;
    snap.skyColorRgb = {0.2f, 0.3f, 0.4f};
    snap.skyColorBrightness = 1.0f;
    snap.envTint = {1.2f, 0.9f, 0.8f};
    const RtGuiDelta dBoth = tracker.Update(snap, false);
    CHECK((dBoth.changedMask & RT_GUI_DELTA_SKY_TINT) != 0u);
    CHECK((dBoth.changedMask & RT_GUI_DELTA_COLOR_LENS) != 0u);
    CHECK(!dBoth.skyContentDirty);
    CHECK(ApplyRtGuiDeltaToHdriSettings(dBoth, hdri));
    CHECK(Near(hdri.gradeTint.x, 1.2f));
    CHECK(Near(hdri.gradeTint.y, 0.9f));
    CHECK(Near(hdri.gradeTint.z, 0.8f));
    CHECK(Near(hdri.tint.x, 0.2f));
    CHECK(Near(hdri.tint.y, 0.3f));
    CHECK(Near(hdri.tint.z, 0.4f));
}

void TestClearedWhileRtOffTearsDownOnReenable() {
    // Repro of #440: Fog/Wet/Rain/Debris pushed while RT is active, then RT turned Off (`Reset()`),
    // user clears them while RT is Off (e.g. `fogDensity 1.2 -> 0` + `groundFog 0.35`), then RT turns
    // back On (`rtJustActivated=true`). RtGuiSync MUST emit clean 0-ms teardown deltas!
    RtGuiSyncTracker tracker;
    RtGuiSnapshot snap{};
    snap.envActive = true;
    snap.climate[CL_enabled] = 1.0f;
    snap.climate[CL_fogDensity] = 1.2f;
    snap.climate[CL_wet] = 0.7f;
    snap.weather.type = kRtGuiPrecipitationRain;
    snap.weather.count = 1800;
    snap.climate[CL_gusts] = 0.6f;

    const RtGuiDelta dOn = tracker.Update(snap, /*rtJustActivated=*/true);
    CHECK((dOn.changedMask & RT_GUI_DELTA_FOG) != 0u);
    CHECK((dOn.changedMask & RT_GUI_DELTA_WET_PUDDLES) != 0u);
    CHECK((dOn.changedMask & RT_GUI_DELTA_WEATHER_RAIN) != 0u);
    CHECK(dOn.fogEnabled);

    // RT goes Off -> RunMainThreadFrame calls tracker.Reset().
    tracker.Reset();

    // While RT is Off, user clears height fog, wetness, rain, gusts (leaving 2D GroundFog active).
    snap.climate[CL_fogDensity] = 0.0f;
    snap.climate[CL_groundFog] = 0.35f;
    snap.climate[CL_wet] = 0.0f;
    snap.weather.type = 0;
    snap.climate[CL_gusts] = 0.0f;

    // RT re-enables -> MUST emit clean teardown for all 4 previously pushed passes!
    const RtGuiDelta dReOn = tracker.Update(snap, /*rtJustActivated=*/true);
    CHECK((dReOn.changedMask & RT_GUI_DELTA_FOG) != 0u);
    CHECK(!dReOn.fogEnabled);
    CHECK(Near(dReOn.fogBaseDensity, 0.0f));
    CHECK((dReOn.changedMask & RT_GUI_DELTA_WET_PUDDLES) != 0u);
    CHECK(Near(dReOn.wetness, 0.0f));
    CHECK((dReOn.changedMask & RT_GUI_DELTA_WEATHER_RAIN) != 0u);
    CHECK(dReOn.clearRainRequested);
    CHECK(!dReOn.rainActive);

    // Next cycle (Off -> On with nothing pushed) must emit NOTHING (headless CLI non-clobber preserved!).
    tracker.Reset();
    const RtGuiDelta dClean = tracker.Update(snap, /*rtJustActivated=*/true);
    CHECK(dClean.changedMask == RT_GUI_DELTA_NONE);
}

void TestNanAndBoundsResilience() {
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    CHECK(Near(detail::SafeClamp(qnan, 0.0f, 1.0f), 0.0f));
    CHECK(Near(detail::SafeClamp(inf, 0.0f, 1.0f), 0.0f));
    CHECK(Near(detail::ExposureScaleToEv(0.0f), -12.0f));
    CHECK(Near(detail::ExposureScaleToEv(-5.0f), -12.0f));
    CHECK(Near(detail::ExposureScaleToEv(qnan), -12.0f));
    CHECK(Near(detail::ExposureScaleToEv(1.0f), 0.0f));
    CHECK(Near(detail::ExposureScaleToEv(8.0f), 3.0f));
}

} // namespace

int main() {
    TestHdriExtensionFilter();
    TestHeadlessCliNonClobber();
    TestActiveLookSyncsOnlyNonDefaultGroups();
    TestColorLensDirectAndZeroMsPost();
    TestSkyOrientZeroMsAndCustomHdriLifecycle();
    TestWorldSunTintAndCloudsAreSeparate();
    TestWeatherLeavesTheSkyAlone();
    TestExposurePrecedence();
    TestFogWetPuddlesAndDebrisIsolation();
    TestWeatherRainAndClearTransitions();
    TestSkyTintZeroMsSync();
    TestClearedWhileRtOffTearsDownOnReenable();
    TestNanAndBoundsResilience();

    std::printf("RtGuiSyncTests: %d passed, %d failed\n", g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
