// Fills Ui::LookModel for Config › Look: the Environment scene (climate, weather, presets, status), the
// placed CS2 assets, CS2's own sun, exposure, shadows, skybox and clouds, and Event FX.
//
// Each of those modules already publishes its state as JSON for the Panorama LOOK tab
// (AppendStateJson), and that JSON is the one description of what each control reads. This reads the
// same text rather than reaching into the modules a second time, so the native section and the tab
// cannot disagree. The text is parsed only when it changed since the last frame. Exposure, eye
// adaptation, foliage wind and the Keep switch have plain getters and are read directly.

#include "UiModelFill.h"

#include "../../Config/EffectsPersistence.h"
#include "../../Environment/EnvironmentScene.h"
#include "../../EventFx/EventFx.h"
#include "../../Platform/JsonParser.h"
#include "../../Props/Props.h"
#include "../../RtLighting/RtLightingPipeline.h"
#include "../../World/AutoExposure.h"
#include "../../World/CloudFx.h"
#include "../../World/LightFx.h"
#include "../../World/NightMode.h"
#include "../../World/ShadowFx.h"
#include "../../World/SkyOrient.h"
#include "../../World/SkyboxBuilder.h"
#include "../../World/SkyboxLibrary.h"
#include "../../World/SunFx.h"

#include <cmath>
#include <sstream>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

// Typed reads of one JSON object; a missing key leaves the fallback.
struct Reader {
	const JsonValue* o = nullptr;

	const JsonValue* Get(const char* key) const { return o ? o->Find(key) : nullptr; }
	bool Bool(const char* key, bool def = false) const { const JsonValue* v = Get(key); return v ? v->AsBool(def) : def; }
	float Num(const char* key, float def = 0.0f) const { const JsonValue* v = Get(key); return v ? (float)v->AsNumber(def) : def; }
	int Int(const char* key, int def = 0) const { const JsonValue* v = Get(key); return v ? (int)std::lround(v->AsNumber(def)) : def; }
	std::string Str(const char* key) const { const JsonValue* v = Get(key); return v ? v->AsString() : std::string(); }
	// Element i of an array member, the fallback when the array is shorter.
	float At(const char* key, size_t i, float def = 0.0f) const {
		const JsonValue* v = Get(key);
		return v && v->type == JsonValue::Type::Array && i < v->arr.size() ? (float)v->arr[i].AsNumber(def) : def;
	}
};

void SeedClimateDefaults(LookModel& out) {
	// Neutral / shipped climate defaults when environment JSON is absent (pre-map load), so cards
	// never show fake 0.00 saturation/contrast/ambient before a demo or map initializes.
	using K = LookModel::Key;
	out.v[K::StormInterval] = 9.0f; out.v[K::StormStrength] = 2.0f; out.v[K::StormRadius] = 1600.0f;
	out.v[K::Coverage] = 0.55f; out.v[K::Density] = 0.65f; out.v[K::CloudBase] = 1800.0f;
	out.v[K::WindSpeed] = 25.0f; out.v[K::CloudRain] = 1.0f;
	out.v[K::SunElevation] = 34.82f; out.v[K::MoonElevation] = -30.0f;
	out.v[K::TimeOfDay] = 15.25f; out.v[K::SunPath] = 68.68f; out.v[K::SunHeight] = 60.0f;
	out.v[K::SunPower] = 1.0f; out.v[K::Haze] = 0.4f; out.v[K::Stars] = 0.3f;
	out.v[K::SunColorR] = 1.0f; out.v[K::SunColorG] = 1.0f; out.v[K::SunColorB] = 1.0f;
	out.v[K::Moon] = 1.0f; out.v[K::MoonPhase] = 0.5f; out.v[K::MoonSize] = 1.5f;
	out.v[K::MoonColorR] = 0.75f; out.v[K::MoonColorG] = 0.85f; out.v[K::MoonColorB] = 1.0f;
	out.v[K::AutoExposure] = 1.0f; out.v[K::MapLightPower] = 1.0f; out.v[K::Ambient] = 1.0f;
	out.v[K::PlayerFill] = 1.8f; out.v[K::FillLights] = 1.0f; out.v[K::Bounce] = 1.0f;
	out.v[K::BounceSteps] = 1.0f; out.v[K::ContactShadows] = 1.0f; out.v[K::Ao] = 1.0f;
	out.v[K::SkyOcclusion] = 1.0f; out.v[K::SunAngle] = 0.53f; out.v[K::LampAngle] = 1.0f;
	out.v[K::ShadowSoftness] = 1.0f;
	out.v[K::FogHeight] = 320.0f; out.v[K::FogNoise] = 0.4f; out.v[K::FogRange] = 4000.0f;
	out.v[K::FogLightIntensity] = 1.0f; out.v[K::Scatter] = 0.45f; out.v[K::LightShafts] = 1.0f;
	out.v[K::GroundFogCoverage] = 0.85f; out.v[K::GroundFogHeight] = 56.0f;
	out.v[K::GroundFogSoftness] = 0.35f; out.v[K::GroundFogWispSize] = 36.0f;
	out.v[K::GroundFogStreak] = 0.2f; out.v[K::GroundFogDetail] = 0.6f; out.v[K::GroundFogBillowSize] = 220.0f;
	out.v[K::GroundFogColorR] = 0.93f; out.v[K::GroundFogColorG] = 0.91f; out.v[K::GroundFogColorB] = 0.87f;
	out.v[K::GroundFogSun] = 1.0f; out.v[K::GroundFogShade] = 1.0f; out.v[K::GroundFogShadows] = 1.0f;
	out.v[K::GroundFogShadeR] = 1.0f; out.v[K::GroundFogShadeG] = 1.0f; out.v[K::GroundFogShadeB] = 1.0f;
	out.v[K::GroundFogFlow] = 1.0f; out.v[K::GroundFogPushSize] = 0.55f; out.v[K::GroundFogRecovery] = 8.0f;
	out.v[K::GroundFogSwirl] = 0.8f; out.v[K::GroundFogWind] = 12.0f; out.v[K::GroundFogWindAngle] = 30.0f;
	out.v[K::GroundFogChurn] = 1.0f;
	out.v[K::Saturation] = 1.0f; out.v[K::Contrast] = 1.0f;
	out.v[K::SnowDepth] = 0.5f; out.v[K::SnowProps] = 1.0f; out.v[K::SandDepth] = 0.5f;
	out.v[K::SandProps] = 1.0f; out.v[K::SandHarmonize] = 1.0f;
	out.v[K::Ripple] = 0.35f; out.v[K::ReflectionRoughness] = 0.35f; out.v[K::RainTexture] = 1.0f;
	out.v[K::ParticleDetail] = 1.0f; out.v[K::Turbulence] = 1.0f;
	out.v[K::GustDensity] = 1.0f; out.v[K::GustHeight] = 1.0f; out.v[K::GustWisps] = 1.0f; out.v[K::GustFloor] = 1.0f;
	out.v[K::ParticleOpacity] = 0.65f; out.v[K::Softness] = 8.0f; out.v[K::Streak] = 12.0f;
	out.v[K::ParticleLight] = 0.4f; out.v[K::MaskScale] = 0.02f;
}

void ReadEnvironment(const Reader& r, LookModel& out) {
	const Reader env{ r.Get("environment") };
	if (env.o) {
		const Reader climate{ env.Get("climate") };
		const Reader held{ env.Get("held") };
		for (int k = 0; k < LookModel::Count; ++k) {
			out.v[k] = climate.Num(LookModel::KeyName(k), out.v[k]);
			const JsonValue* h = held.Get(LookModel::KeyName(k));
			out.hasHeld[k] = h && h->type == JsonValue::Type::Number;
			out.held[k] = out.hasHeld[k] ? (float)h->number : 0.0f;
		}
		out.heldWeatherType = held.Int("weatherType");
		out.sceneOn = env.Bool("enabled");
		out.sceneMap = env.Str("map");
		out.exposure = env.Num("exposure", 1.0f);
		for (int i = 0; i < 3; ++i) {
			out.tint[i] = env.At("tint", i, 1.0f);
			out.fogColor[i] = env.At("fogColor", i, out.fogColor[i]);
		}
		const Reader w{ env.Get("weather") };
		out.weather.type = w.Int("type");
		out.weather.count = w.Int("count");
		out.weather.speed = w.Num("speed", 600.0f);
		out.weather.windX = w.Num("windX");
		out.weather.windY = w.Num("windY");
		out.weather.size = w.Num("size", 1.0f);
		out.weather.radius = w.Num("radius", 900.0f);
		out.weather.height = w.Num("height", 900.0f);
		if (const JsonValue* objects = env.Get("objects")) {
			out.objectCount = (int)objects->arr.size();
			for (const JsonValue& o : objects->arr)
				if (Reader{ &o }.Bool("enabled", true)) ++out.objectsEnabled;
		}
		// The sky and cloud colours CS2 draws with (environment.world).
		const Reader world{ env.Get("world") };
		if (world.Get("skyColor") && world.Get("cloudColor")) {
			out.hasWorld = true;
			for (int i = 0; i < 4; ++i) out.skyColor[i] = (int)std::lround(world.At("skyColor", i, 255.0f));
			for (int i = 0; i < 3; ++i) out.cloudColor[i] = (int)std::lround(world.At("cloudColor", i, 255.0f));
			out.skyTinted = world.At("skyTint", 0) != 0.0f;
			out.cloudTinted = world.At("cloudTint", 0) != 0.0f;
		}
	}
	out.presetSaved = r.Str("envSaved");
	out.presetDirty = r.Bool("envDirty");
	if (const JsonValue* list = r.Get("envPresets"))
		for (const JsonValue& p : list->arr) out.presets.push_back(p.AsString());
	out.message = r.Str("envMessage");
	out.renderStatus = r.Str("envRender");
	out.envMap = r.Str("envMap");
	out.prepBusy = r.Bool("envBuildBusy");
	out.prepText = r.Str("envBuildStatus");
	out.occlusionReady = r.Bool("envOcclusionReady");
	out.occlusionStatus = r.Str("envOcclusionStatus");
	out.groundFogView = r.Bool("groundFogView");
	out.lightsOff = r.Int("lightsOff");
	out.lightEditor = r.Bool("lightEditor");

	const Reader props{ r.Get("props") };
	if (const JsonValue* placed = props.Get("placed")) out.placedCount = (int)placed->arr.size();
}

void ReadWorld(const Reader& r, LookModel& out) {
	// Sun & exposure: LightFx, SunFx, ShadowFx (with the baked and dynamic layers).
	out.lightAmount = r.Num("lightAmount", 1.0f);
	out.lightRgb[0] = r.Int("lightR", 255);
	out.lightRgb[1] = r.Int("lightG", 255);
	out.lightRgb[2] = r.Int("lightB", 255);
	out.lightUniform = r.Bool("lightUniform", true);
	out.lightOk = r.Bool("lightOk", true);
	out.lightRotationOk = r.Bool("lightRotationOk", true);
	out.sunYaw = r.Num("sunYaw");
	out.sunPitch = r.Num("sunPitch");
	out.engineLights = r.Bool("engineLights", true);
	out.sunGlowSize = r.Num("sunGlowSize", 1.0f);
	out.sunVisible = r.Bool("sunVisible", true);
	out.shadowsOk = r.Bool("shadowsOk", true);
	out.bakedShadows = r.Bool("bakedShadows", true);
	out.dynamicShadows = r.Bool("dynamicShadows", true);

	// Skybox & clouds: SkyOrient, SkyboxLibrary, SkyboxBuilder, CloudFx.
	out.skyYaw = r.Num("skyYaw");
	out.skyPitch = r.Num("skyPitch");
	out.skyMirror = r.Bool("skyMirror");
	out.skyMoveSky = r.Bool("skyMoveSky", true);
	out.skyMoveFog = r.Bool("skyMoveFog", true);
	out.skyOrientOk = r.Bool("skyOrientOk", true);
	out.skyEnts = r.Int("skyEnts", 1);
	if (const JsonValue* list = r.Get("skyList"))
		for (const JsonValue& e : list->arr) {
			const Reader s{ &e };
			LookModel::Skybox sky;
			sky.name = s.Str("name");
			sky.label = s.Str("label");
			sky.material = s.Str("material");
			sky.builtin = s.Bool("builtin");
			if (!sky.name.empty()) out.skies.push_back(sky);
		}
	out.skyCurrent = r.Str("skyCurrent");
	out.skyBuildBusy = r.Bool("skyBuildBusy");
	out.skyBuildCan = r.Bool("skyBuildCan", true);
	out.skyBuildFailed = r.Str("skyBuildState") == "failed";
	out.skyBuildMsg = r.Str("skyBuildMsg");
	out.cloudDensity = r.Num("cloudDensity", 1.0f);
	out.cloudSize = r.Num("cloudSize", 1.0f);
	out.cloudDrift = r.Num("cloudDrift", 1.0f);
	out.cloudBright = r.Num("cloudBright", 1.0f);
	out.cloudMats = r.Int("cloudMats");
}

void ReadEventFx(const Reader& r, LookModel& out) {
	const Reader fx{ r.Get("eventFx") };
	if (!fx.o) return;
	LookModel::EventFx& m = out.eventFx;
	m.on = fx.Bool("on");
	m.selected = fx.Int("selected");
	if (const JsonValue* presets = fx.Get("presets"))
		for (const JsonValue& e : presets->arr) {
			const Reader p{ &e };
			LookModel::EventFx::Preset x;
			x.id = p.Int("id");
			x.name = p.Str("name");
			x.trigger = p.Str("trigger");
			x.where = p.Str("where");
			x.enabled = p.Bool("enabled", true);
			x.lightBurst = p.Bool("lightBurst");
			x.lightFlash = p.Bool("lightFlash");
			x.played = p.Bool("played");
			if (const JsonValue* effects = p.Get("effects"))
				for (size_t i = 0; i < effects->arr.size() && i < 3; ++i) x.effects[i] = effects->arr[i].AsString();
			x.lift = p.Num("lift");
			x.delay = p.Num("delay");
			x.spread = p.Num("spread");
			x.life = p.Num("life");
			x.shake = p.Num("shake");
			x.shakeSpeed = p.Num("shakeSpeed");
			x.shakeLength = p.Num("shakeLength");
			x.copies = p.Int("copies", 1);
			m.presets.push_back(x);
		}
	if (const JsonValue* templates = fx.Get("templates"))
		for (const JsonValue& e : templates->arr) {
			const Reader t{ &e };
			LookModel::EventFx::Template x;
			x.id = t.Int("id");
			x.name = t.Str("name");
			x.trigger = t.Str("trigger");
			m.templates.push_back(x);
		}
}

void ReadRtLighting(const Reader& r, LookModel& out) {
	LookModel::RtLighting& rt = out.rt;
	using R = LookModel::RtLighting;
	const std::string mode = r.Str("rtMode");
	if (!mode.empty()) rt.mode = mode;
	const std::string preset = r.Str("rtPreset");
	if (!preset.empty()) rt.preset = preset;
	const std::string engine = r.Str("rtEngine");
	if (!engine.empty()) {
		rt.engine = engine;
	} else if (rt.mode == "off" || rt.mode.empty()) {
		rt.engine = "off";
	} else if (rt.preset == "offline") {
		rt.engine = "offline";
	} else {
		rt.engine = "full";
	}
	if (r.Get("rtFeatureMask")) {
		const int fm = r.Int("rtFeatureMask", 0);
		rt.featureMask = fm > 0 ? static_cast<unsigned int>(fm) : 0u;
	} else {
		unsigned int fm = 0u;
		const bool hasInd = r.Get("rtFeatGi") || r.Get("rtFeatShadows") || r.Get("rtFeatSun");
		if (hasInd) {
			if (r.Bool("rtFeatSun", r.Bool("rtFeatShadows", false))) fm |= R::kFeatDirectSun;
			if (r.Bool("rtFeatLocalLights", r.Bool("rtFeatShadows", false))) fm |= R::kFeatLocalLights;
			if (r.Bool("rtFeatGi", false)) fm |= R::kFeatRtgi;
			if (r.Bool("rtFeatReflections", false)) fm |= R::kFeatReflections;
			if (r.Bool("rtFeatGlass", false)) fm |= R::kFeatGlass;
			if (r.Bool("rtFeatVolumetrics", false)) fm |= R::kFeatVolumetrics;
			if (r.Bool("rtFeatSky", false)) fm |= R::kFeatSky;
			if (r.Bool("rtFeatPost", false)) fm |= R::kFeatPost;
		} else if (rt.engine == "raster_gi") {
			fm = R::kFeatEeveeDefault;
		} else if (rt.engine == "hybrid") {
			fm = R::kFeatHybridDefault;
		} else if (rt.Active()) {
			fm = R::kFeatFullMask;
		}
		rt.featureMask = fm;
	}
	const std::string tonemap = r.Str("rtTonemap");
	if (!tonemap.empty()) rt.tonemap = tonemap;
	const std::string hdriPreset = r.Str("rtHdriPreset");
	if (!hdriPreset.empty()) rt.hdriPreset = hdriPreset;
	rt.hdriPath = r.Str("rtHdriPath");
	rt.hdriProcedural = r.Bool("rtHdriProcedural", true);
	rt.skyYaw = r.Num("rtSkyYaw", 0.0f);
	rt.skyTilt = r.Num("rtSkyTilt", 0.0f);
	rt.skyMirror = r.Bool("rtSkyMirror", false);
	rt.skyClouds = r.Num("rtSkyClouds", 0.52f);
	rt.skyHaze = r.Num("rtSkyHaze", 0.50f);
	rt.skyStorm = r.Num("rtSkyStorm", 0.15f);
	rt.skyDensity = r.Num("rtSkyDensity", 1.0f);
	rt.skyHeight = r.Num("rtSkyHeight", 1500.0f);
	rt.skyWind = r.Num("rtSkyWind", 8.0f);
	rt.skyWindDir = r.Num("rtSkyWindDir", 30.0f);
	rt.skyWisps = r.Num("rtSkyWisps", 0.40f);
	rt.skyContrails = r.Num("rtSkyContrails", 0.30f);
	rt.stars = r.Num("rtStars", 0.60f);
	rt.moon = r.Num("rtMoon", 1.0f);
	rt.moonPhase = r.Num("rtMoonPhase", 0.5f);
	rt.moonSize = r.Num("rtMoonSize", 1.6f);
	rt.timeOfDay = r.Num("rtTimeOfDay", 15.0f);
	rt.sunPath = r.Num("rtSunPath", 68.0f);
	rt.sunPower = r.Num("rtSunPower", 1.0f);
	rt.sunAngle = r.Num("rtSunAngle", 1.15f);
	for (int i = 0; i < 3; ++i) rt.sunColor[i] = r.At("rtSunColor", i, 1.0f);
	rt.mapLightPower = r.Num("rtMapLightPower", 1.0f);
	rt.fillLights = r.Bool("rtFillLights", true);
	rt.giBounce = r.Num("rtGiBounce", 1.0f);
	rt.giSky = r.Num("rtGiSky", 1.0f);
	rt.playerFill = r.Num("rtPlayerFill", 1.0f);
	rt.shadowSoftness = r.Num("rtShadowSoftness", 1.0f);
	rt.lampAngle = r.Num("rtLampAngle", 1.0f);
	rt.sharpness = r.Num("rtSharpness", 0.20f);
	rt.detailPreserve = r.Num("rtDetailPreserve", 0.55f);
	const std::string denMode = r.Str("rtDenoiserMode");
	if (!denMode.empty()) rt.denoiserMode = denMode;
	const std::string denActive = r.Str("rtDenoiserActive");
	if (!denActive.empty()) rt.denoiserActive = denActive;
	const std::string denQual = r.Str("rtDenoiserQuality");
	if (!denQual.empty()) rt.denoiserQuality = denQual;
	rt.denoiserStatus = r.Str("rtDenoiserStatus");
	rt.denoiserGpuArch = r.Str("rtDenoiserGpuArch");
	rt.dlssMissing = r.Bool("rtDlssMissing", false);
	rt.dlssDownload = r.Str("rtDlssDownload");
	rt.dlssDownloadError = r.Str("rtDlssDownloadError");
	rt.denoiserDlssAvail = r.Bool("rtDenoiserDlssAvail", false);
	rt.denoiserFsrAvail = r.Bool("rtDenoiserFsrAvail", false);
	rt.giSpp = r.Int("rtGiSpp", 2);
	rt.pathMask = (unsigned int)r.Int("rtPathMask", 0);
	rt.wetness = r.Num("rtWetness", 0.0f);
	rt.puddles = r.Num("rtPuddles", 0.0f);
	rt.rain = r.Num("rtRain", 0.0f);
	rt.fog = r.Num("rtFog", 0.0f);
	rt.debris = r.Num("rtDebris", 0.0f);
	rt.useEngineRain = r.Bool("rtUseEngineRain", true);
	rt.autoExposure = r.Bool("rtAutoExp", true);
	rt.exposureEv = r.Num("rtExposureEv", 0.0f);
	rt.offlineSpp = r.Int("rtOfflineSpp", 32);
	rt.progressive = r.Bool("rtProgressive", false);
	rt.shutterSubframes = r.Int("rtShutterSubframes", 1);
	rt.shutterAngle = r.Num("rtShutterAngle", 180.0f);
	const std::string kernel = r.Str("rtShutterKernel");
	if (!kernel.empty()) rt.shutterKernel = kernel;
	rt.frameMs = r.Num("rtFrameMs", 0.0f);
	rt.gpuMs = r.Num("rtGpuMs", 0.0f);
	rt.vramMiB = r.Num("rtVramMiB", 0.0f);
	const int mask = r.Int("rtReadyMask", 0);
	rt.readyMask = mask > 0 ? static_cast<unsigned int>(mask) : 0u;
	rt.initialized = r.Bool("rtInitialized", false);
}

} // namespace

void FillLookModel(LookModel& out) {
	// Every AppendStateJson writes members with a leading comma; together they make one object.
	std::ostringstream members;
	members << SceneStateJson(); // the Environment and Props members, shared with Scene objects
	EventFx_AppendStateJson(members);
	LightFx_AppendStateJson(members);
	SunFx_AppendStateJson(members);
	ShadowFx_AppendStateJson(members);
	SkyOrient_AppendStateJson(members);
	SkyboxLibrary_AppendStateJson(members);
	SkyboxBuilder_AppendStateJson(members);
	CloudFx_AppendStateJson(members);
	Filmmaker::RtLighting::RtLightingPipeline::Instance().AppendStateJson(members);

	static std::string s_text;
	static LookModel s_parsed;
	static const LookModel* s_lastOut = nullptr;
	std::string text = members.str();
	const bool changed = (text != s_text);
	if (changed) {
		s_text.swap(text);
		s_parsed = LookModel();
		SeedClimateDefaults(s_parsed);
		JsonValue root;
		if (s_text.size() >= 2 && s_text[0] == ',' && JsonParse("{" + s_text.substr(1) + "}", root)) {
			const Reader r{ &root };
			ReadEnvironment(r, s_parsed);
			ReadWorld(r, s_parsed);
			ReadEventFx(r, s_parsed);
			ReadRtLighting(r, s_parsed);
		}
	}
	if (changed || s_lastOut != &out) {
		out = s_parsed;
		s_lastOut = &out;
	}

	// Plain getters.
	out.foliageWind = Props_WindStrength();
	out.exposurePinned = NightMode_Exposure();
	out.exposureAdapt = AutoExposure_Enabled();
	out.exposureSpeed = AutoExposure_Speed();
	out.exposureComp = AutoExposure_Compensation();
	out.exposureAdapted = AutoExposure_CurrentScale();
	out.keepEffects = EffectsPersistence_Keep("effects");
}

} // namespace Ui
} // namespace Filmmaker
