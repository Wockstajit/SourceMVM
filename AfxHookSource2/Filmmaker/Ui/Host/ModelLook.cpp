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

	static std::string s_text;
	static LookModel s_parsed;
	static const LookModel* s_lastOut = nullptr;
	std::string text = members.str();
	const bool changed = (text != s_text);
	if (changed) {
		s_text.swap(text);
		s_parsed = LookModel();
		JsonValue root;
		if (s_text.size() >= 2 && s_text[0] == ',' && JsonParse("{" + s_text.substr(1) + "}", root)) {
			const Reader r{ &root };
			ReadEnvironment(r, s_parsed);
			ReadWorld(r, s_parsed);
			ReadEventFx(r, s_parsed);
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
