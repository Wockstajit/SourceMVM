#pragma once

// Config › Look: what the Look section reads (the Environment's climate and scene, weather, the CS2
// sun and exposure, the skybox and clouds, Event FX). Filled by Host/ModelLook.cpp in the game and by
// UiMockupNative/standins/LookStandin.cpp in the mockup. The scene cards (Scene objects, Round heat
// map, Map) read SceneObjectsModel instead.
//
// The climate is one table of named floats, the same keys the Environment's `climate` command takes
// (Environment/EnvironmentClimateMath.h), so a row, its range and its command share one name.
//
// Engine-free.

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

// X(EnumName, "climate key")
#define UI_LOOK_CLIMATE_KEYS(X) \
	X(Enabled, "enabled") X(Sky, "sky") X(Clouds, "clouds") X(HideMapClouds, "hideMapClouds") \
	X(Storm, "storm") X(StormInterval, "stormInterval") X(StormStrength, "stormStrength") X(StormRadius, "stormRadius") \
	X(StormHold, "stormHold") \
	X(Coverage, "coverage") X(Density, "density") X(CloudBase, "cloudBase") X(WindSpeed, "windSpeed") X(CloudRain, "cloudRain") \
	X(SunElevation, "sunElevation") X(MoonElevation, "moonElevation") \
	X(TimeOfDay, "timeOfDay") X(SunPath, "sunPath") X(SunHeight, "sunHeight") X(SunPower, "sunPower") X(Haze, "haze") \
	X(Stars, "stars") X(SunColorR, "sunColorR") X(SunColorG, "sunColorG") X(SunColorB, "sunColorB") \
	X(Moon, "moon") X(MoonPhase, "moonPhase") X(MoonSize, "moonSize") \
	X(MoonColorR, "moonColorR") X(MoonColorG, "moonColorG") X(MoonColorB, "moonColorB") \
	X(Relighting, "relighting") X(WorldGi, "worldGi") X(BakedSuppressed, "bakedSuppressed") \
	X(AutoExposure, "autoExposure") X(ExposureBias, "exposureBias") X(MapLightPower, "mapLightPower") X(Ambient, "ambient") \
	X(PlayerFill, "playerFill") X(FillLights, "fillLights") X(Bounce, "bounce") X(BounceSteps, "bounceSteps") \
	X(ContactShadows, "contactShadows") X(Ao, "ao") X(SkyOcclusion, "skyOcclusion") X(SunAngle, "sunAngle") \
	X(LampAngle, "lampAngle") X(ShadowSoftness, "shadowSoftness") \
	X(FogDensity, "fogDensity") X(FogStart, "fogStart") X(FogRange, "fogRange") X(FogHeight, "fogHeight") \
	X(FogNoise, "fogNoise") X(FogLightIntensity, "fogLightIntensity") X(Scatter, "scatter") X(LightShafts, "lightShafts") \
	X(AlyxFog, "alyxFog") \
	X(GroundFog, "groundFog") X(GroundFogCoverage, "groundFogCoverage") X(GroundFogHeight, "groundFogHeight") \
	X(GroundFogSoftness, "groundFogSoftness") X(GroundFogWisps, "groundFogWisps") X(GroundFogWispSize, "groundFogWispSize") \
	X(GroundFogStreak, "groundFogStreak") X(GroundFogDetail, "groundFogDetail") X(GroundFogBillowSize, "groundFogBillowSize") \
	X(GroundFogColorR, "groundFogColorR") X(GroundFogColorG, "groundFogColorG") X(GroundFogColorB, "groundFogColorB") \
	X(GroundFogSun, "groundFogSun") X(GroundFogShade, "groundFogShade") X(GroundFogShadows, "groundFogShadows") \
	X(GroundFogShadeR, "groundFogShadeR") X(GroundFogShadeG, "groundFogShadeG") X(GroundFogShadeB, "groundFogShadeB") \
	X(GroundFogFlow, "groundFogFlow") X(GroundFogPushSize, "groundFogPushSize") X(GroundFogRecovery, "groundFogRecovery") \
	X(GroundFogSwirl, "groundFogSwirl") X(GroundFogWind, "groundFogWind") X(GroundFogWindAngle, "groundFogWindAngle") \
	X(GroundFogChurn, "groundFogChurn") \
	X(Bloom, "bloom") X(Saturation, "saturation") X(Contrast, "contrast") X(Vignette, "vignette") X(Grain, "grain") \
	X(Chromatic, "chromatic") \
	X(Snow, "snow") X(SnowDepth, "snowDepth") X(SnowProps, "snowProps") X(Sand, "sand") X(SandDepth, "sandDepth") \
	X(SandProps, "sandProps") X(SandStyle, "sandStyle") X(SandHarmonize, "sandHarmonize") X(Tumbleweeds, "tumbleweeds") \
	X(Wet, "wet") X(Puddles, "puddles") X(Ripple, "ripple") X(ReflectionRoughness, "reflectionRoughness") \
	X(RainTexture, "rainTexture") X(ParticleDetail, "particleDetail") X(Turbulence, "turbulence") X(Gusts, "gusts") \
	X(GustDensity, "gustDensity") X(GustHeight, "gustHeight") X(GustWisps, "gustWisps") X(GustFloor, "gustFloor") \
	X(ParticleOpacity, "particleOpacity") X(Softness, "softness") X(Streak, "streak") X(ParticleLight, "particleLight") \
	X(MaskScale, "maskScale") X(SurfaceRadius, "surfaceRadius")

struct LookModel {
	enum Key : int {
#define UI_LOOK_ENUM(name, key) name,
		UI_LOOK_CLIMATE_KEYS(UI_LOOK_ENUM)
#undef UI_LOOK_ENUM
		Count
	};
	static const char* KeyName(int k) {
		static const char* const names[] = {
#define UI_LOOK_NAME(name, key) key,
			UI_LOOK_CLIMATE_KEYS(UI_LOOK_NAME)
#undef UI_LOOK_NAME
		};
		return (k >= 0 && k < Count) ? names[k] : "";
	}

	// ---- the Environment scene (environment.climate and the values beside it)
	float v[Count] = {};                 // climate, by Key
	float held[Count] = {};              // what a switched-off pass had (environment.held)
	bool hasHeld[Count] = {};
	float operator[](int k) const { return v[k]; }
	bool On(int k) const { return v[k] > 0.5f; }

	bool sceneOn = false;                // the Environment scene is switched on
	std::string sceneMap;                // the map the scene belongs to
	float exposure = 1.0f;               // scene exposure (finishing)
	float tint[3] = { 1.0f, 1.0f, 1.0f };
	float fogColor[3] = { 0.45f, 0.5f, 0.6f };
	int objectsEnabled = 0;              // placed Environment objects that are on
	int objectCount = 0;                 // placed Environment objects (lights and meshes)
	int placedCount = 0;                 // placed CS2 assets
	float foliageWind = 0.0f;            // `props wind`

	struct Weather {
		int type = 0;                    // 0 clear, 1 rain, 2 snow, 3 ash, 4 embers, 5 motes, 6 smoke, 7 sand
		int count = 0;                   // particles (60 per percent)
		float speed = 600.0f, windX = 0.0f, windY = 0.0f, size = 1.0f, radius = 900.0f, height = 900.0f;
	} weather;
	int heldWeatherType = 0;

	// ---- scene presets and the status lines
	std::string presetSaved;             // the preset the scene was saved or loaded as
	bool presetDirty = false;
	std::vector<std::string> presets;
	std::string message;                 // the backend's last message
	std::string renderStatus;
	std::string envMap;                  // the map the engine runs
	bool prepBusy = false;               // map and environment cache being prepared
	std::string prepText;
	bool occlusionReady = false;
	std::string occlusionStatus;
	bool groundFogView = false;
	int lightsOff = 0;                   // map lights switched off
	bool lightEditor = false;

	// ---- CS2's own sun and exposure (Sun & exposure)
	float exposurePinned = -1.0f;        // the pinned exposure; <= 0 is auto
	bool exposureAdapt = false;
	float exposureSpeed = 2.0f;
	float exposureComp = 0.0f;
	float exposureAdapted = 0.0f;        // last applied auto-exposure scale
	float lightAmount = 1.0f;
	int lightRgb[3] = { 255, 255, 255 };
	bool lightUniform = true, lightOk = true, lightRotationOk = true, shadowsOk = true;
	float sunYaw = 0.0f, sunPitch = 0.0f, sunGlowSize = 1.0f;
	bool sunVisible = true;
	bool engineLights = true, bakedShadows = true, dynamicShadows = true;

	// ---- the skybox and clouds
	struct Skybox {                      // not Sky: the climate key enum has a Sky
		std::string name, label;
		std::string material;            // the .vmat the tile's thumbnail is read from ("sky:<material>")
		bool builtin = false;
	};
	std::vector<Skybox> skies;
	std::string skyCurrent;              // "" is the map's own
	float skyYaw = 0.0f, skyPitch = 0.0f;
	bool skyMirror = false, skyMoveSky = true, skyMoveFog = true, skyOrientOk = true;
	int skyEnts = 1;
	bool skyBuildBusy = false, skyBuildCan = true, skyBuildFailed = false;
	std::string skyBuildMsg;
	bool hasWorld = false;               // the sky and cloud colours below are known
	int skyColor[4] = { 255, 255, 255, 255 };   // r g b brightness
	bool skyTinted = false;
	int cloudColor[3] = { 255, 255, 255 };
	bool cloudTinted = false;
	float cloudDensity = 1.0f, cloudSize = 1.0f, cloudDrift = 1.0f, cloudBright = 1.0f;
	int cloudMats = 0;

	// ---- Event FX
	struct EventFx {
		struct Preset {
			int id = 0;
			std::string name, trigger, where;
			bool enabled = true, lightBurst = false, lightFlash = false, played = false;
			std::string effects[3];      // catalog keys; "" none
			float lift = 0.0f, delay = 0.0f, spread = 0.0f, life = 0.0f, shake = 0.0f, shakeSpeed = 0.0f, shakeLength = 0.0f;
			int copies = 1;
		};
		struct Template {
			int id = 0;
			std::string name, trigger;
		};
		bool on = false;
		int selected = 0;
		std::vector<Preset> presets;
		std::vector<Template> templates;
	} eventFx;

	// ---- the tab footer
	bool keepEffects = true;             // "Keep between demos"

	// The selected Event FX preset, nullptr when none.
	const EventFx::Preset* SelectedEvent() const {
		for (const EventFx::Preset& p : eventFx.presets)
			if (p.id == eventFx.selected) return &p;
		return nullptr;
	}
};

} // namespace Ui
} // namespace Filmmaker
