// ============================================================================
// RtGuiSync.cpp — Live Main-Thread GUI Snapshot & Engine Rain Bridge (#252)
//
// Captures all user-facing Look / Environment / World controls on the main
// thread into an engine-free `RtGuiSnapshot` for `RtGuiSyncTracker::Update()`,
// and bridges Clear-weather / rain strength changes back to CS2's unified
// engine rain overlay (`AfxRtSetRequestedRainStrength`).
// ============================================================================

#include "RtGuiSync.h"

#include "../Environment/EnvironmentClimateMath.h"
#include "../Environment/EnvironmentScene.h"
#include "../World/AutoExposure.h"
#include "../World/CloudFx.h"
#include "../World/LightFx.h"
#include "../World/NightMode.h"
#include "../World/SkyOrient.h"
#include "../World/SkyboxLibrary.h"
#include "../World/WorldTransient.h"
#include "../../SceneSystem.h"

#include <cmath>

// External linkage in AfxHookSource2/RenderSystemDX11Hooks.cpp
void AfxRtSetRequestedRainStrength(float strength);

namespace Filmmaker::RtLighting {

RtGuiSnapshot CaptureLiveGuiSnapshot(const Environment::Frame* envFrame) {
    RtGuiSnapshot out{};

    const auto transient = WorldTransient::Read();
    out.hasKeyedTransient = (transient && !transient->fields.empty());

    static_assert(kRtGuiPrecipitationRain == Environment::kPrecipitationRain,
        "kRtGuiPrecipitationRain must match Environment::kPrecipitationRain");

    // 1. Environment scene (Color & lens, Sky, Lighting, Fog, Weather)
    if (envFrame) {
        out.envActive = envFrame->active && envFrame->scene.enabled;
        out.envGeneration = envFrame->generation;
        out.climate = envFrame->scene.climate;
        out.weather.type = envFrame->scene.weather.type;
        out.weather.count = envFrame->scene.weather.count;
        out.weather.speed = envFrame->scene.weather.speed;
        out.weather.windX = envFrame->scene.weather.windX;
        out.weather.windY = envFrame->scene.weather.windY;
        out.envExposure = envFrame->scene.exposure;
        out.envTint = {
            envFrame->scene.tint.x,
            envFrame->scene.tint.y,
            envFrame->scene.tint.z,
        };
        out.envFogColor = {
            envFrame->scene.fogColor.x,
            envFrame->scene.fogColor.y,
            envFrame->scene.fogColor.z,
        };
    }

    // 2. Look > Sun & exposure (NightMode, AutoExposure, LightFx)
    out.pinnedExposure = NightMode_Exposure();
    out.worldAutoExpOn = AutoExposure_Enabled();
    out.worldAutoExpSpeed = AutoExposure_Speed();
    out.worldAutoExpComp = AutoExposure_Compensation();
    out.worldSunYaw = LightFx_SunYaw();
    out.worldSunPitch = LightFx_SunPitch();

    int tintR = 255;
    int tintG = 255;
    int tintB = 255;
    LightFx_GetTint(&tintR, &tintG, &tintB);
    out.worldLightTint = {
        detail::SafeClamp(static_cast<float>(tintR) / 255.0f, 0.0f, 2.0f),
        detail::SafeClamp(static_cast<float>(tintG) / 255.0f, 0.0f, 2.0f),
        detail::SafeClamp(static_cast<float>(tintB) / 255.0f, 0.0f, 2.0f),
    };
    out.worldLightAmount = LightFx_Amount();

    // 3. Look > Skybox & clouds (SkyboxLibrary, SkyOrient, SceneSystem sky color, CloudFx)
    const std::string& skyCur = SkyboxLibrary_Current();
    out.skyboxName = skyCur;
    out.skyboxSourcePath.clear();
    if (!skyCur.empty()) {
        const auto& entries = SkyboxLibrary_Entries();
        for (const SkyboxEntry& entry : entries) {
            if (entry.name == skyCur) {
                out.skyboxSourcePath = entry.sourcePath;
                break;
            }
        }
    }

    out.skyOrientYaw = SkyOrient_Yaw();
    out.skyOrientPitch = SkyOrient_Pitch();
    out.skyOrientMirror = SkyOrient_Mirror();

    int skyRgba[4] = {255, 255, 255, 255};
    out.skyColorTinted = SceneSystem_GetSkyColor(false, skyRgba);
    out.skyColorRgb = {
        detail::SafeClamp(static_cast<float>(skyRgba[0]) / 255.0f, 0.0f, 2.0f),
        detail::SafeClamp(static_cast<float>(skyRgba[1]) / 255.0f, 0.0f, 2.0f),
        detail::SafeClamp(static_cast<float>(skyRgba[2]) / 255.0f, 0.0f, 2.0f),
    };
    out.skyColorBrightness = detail::SafeClamp(static_cast<float>(skyRgba[3]) / 255.0f, 0.0f, 2.0f);
    out.worldCloudDensity = CloudFx_Density();

    return out;
}

void SyncEngineRainOverlayStrength(float strength) {
    const float clamped = detail::SafeClamp(strength, 0.0f, 1.0f);
    AfxRtSetRequestedRainStrength(clamped);
}

} // namespace Filmmaker::RtLighting
