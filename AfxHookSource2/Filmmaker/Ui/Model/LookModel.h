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

	// ---- Ray Tracing replacement lighting renderer (`mirv_rt`, RtLightingPipeline)
	struct RtLighting {
		// Mirror of RtLightingAbi.h RT_FEAT_* bitmask (engine-free for UiMockupNative WASM).
		static constexpr unsigned int kFeatDirectSun     = 1u << 0;
		static constexpr unsigned int kFeatLocalLights   = 1u << 1;
		static constexpr unsigned int kFeatRtgi          = 1u << 2;
		static constexpr unsigned int kFeatReflections   = 1u << 3;
		static constexpr unsigned int kFeatGlass         = 1u << 4;
		static constexpr unsigned int kFeatVolumetrics   = 1u << 5;
		static constexpr unsigned int kFeatSky           = 1u << 6;
		static constexpr unsigned int kFeatPost          = 1u << 7;
		static constexpr unsigned int kFeatDirectShadows = kFeatDirectSun | kFeatLocalLights;
		static constexpr unsigned int kFeatEeveeDefault  = kFeatRtgi;
		static constexpr unsigned int kFeatHybridDefault = kFeatDirectShadows | kFeatRtgi | kFeatReflections | kFeatSky | kFeatPost;
		static constexpr unsigned int kFeatFullMask      = kFeatDirectShadows | kFeatRtgi | kFeatReflections | kFeatGlass | kFeatVolumetrics | kFeatSky | kFeatPost;

		std::string mode = "off";           // off|debug_albedo|debug_normal|debug_mat|gbuffer|direct|rtgi|reflections|full
		std::string engine = "off";         // off|raster_gi|hybrid|full|offline
		std::string preset = "balanced";    // perf|balanced|high|offline
		unsigned int featureMask = 0u;      // bitmask of kFeat*
		std::string tonemap = "agx_punchy"; // agx|agx_punchy|aces|neutral
		std::string hdriPreset = "storm";   // golden|storm|overcast|custom
		std::string hdriPath;               // custom .hdr/.exr path, "" when procedural
		bool hdriProcedural = true;
		float skyYaw = 0.0f;
		float skyTilt = 0.0f;
		bool skyMirror = false;
		float skyClouds = 0.52f;
		float skyHaze = 0.50f;
		// Weather layer and night sky (`mirv_rt sky_storm` ... `moon_size`).
		float skyStorm = 0.15f, skyDensity = 1.0f, skyHeight = 1500.0f, skyWind = 8.0f, skyWindDir = 30.0f;
		float skyWisps = 0.40f, skyContrails = 0.30f;
		float stars = 0.60f, moon = 1.0f, moonPhase = 0.5f, moonSize = 1.6f;
		float timeOfDay = 15.0f, sunPath = 68.0f;
		float sunPower = 1.0f;
		float sunAngle = 1.15f;
		float sunColor[3] = { 1.0f, 1.0f, 1.0f };
		float mapLightPower = 1.0f;
		bool fillLights = true;
		float giBounce = 1.0f;
		float giSky = 1.0f;
		float playerFill = 1.0f;
		float shadowSoftness = 1.0f;
		float lampAngle = 1.0f;
		float sharpness = 0.20f;            // FidelityFX CAS sharpness (0..1)
		float detailPreserve = 0.55f;       // Crisp SVGF v2 detail preservation (0..1)
		std::string denoiserMode = "auto";      // auto|dlss_rr|fsr_rr|svgf_v2
		std::string denoiserActive = "svgf_v2"; // dlss_rr|fsr_rr|svgf_v2
		std::string denoiserQuality = "dlaa";   // dlaa|quality|balanced|performance|ultra_performance
		std::string denoiserStatus;             // truthful live denoiser status text
		std::string denoiserGpuArch;            // detected GPU architecture name
		bool dlssMissing = false;               // an RTX card, but NVIDIA's library is not on this PC
		std::string dlssDownload = "idle";      // idle|running|done|failed
		std::string dlssDownloadError;
		bool denoiserDlssAvail = false;
		bool denoiserFsrAvail = false;
		int giSpp = 2;                          // interactive GI rays / pixel (1..4)
		unsigned int pathMask = 0u;             // path traced live: 1 shadows, 2 gi, 4 reflections (mirv_rt path)
		float wetness = 0.0f;
		float puddles = 0.0f;
		float rain = 0.0f;
		float fog = 0.0f;
		float debris = 0.0f;
		bool useEngineRain = true;          // true = existing engine rain overlay, false = DXR rain
		bool autoExposure = true;
		float exposureEv = 0.0f;
		int offlineSpp = 32;
		bool progressive = false;
		int shutterSubframes = 1;
		float shutterAngle = 180.0f;
		std::string shutterKernel = "tent"; // box|tent|trapezoid
		float frameMs = 0.0f;
		float gpuMs = 0.0f;
		float vramMiB = 0.0f;
		unsigned int readyMask = 0u;
		bool initialized = false;

		bool Active() const {
			return (!engine.empty() && engine != "off") || (!mode.empty() && mode != "off");
		}
		bool HasFeat(unsigned int bits) const { return (featureMask & bits) == bits; }
		bool AnyFeat(unsigned int bits) const { return (featureMask & bits) != 0u; }
		float DisplayMs() const { return gpuMs > 0.01f ? gpuMs : frameMs; }
	} rt;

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
